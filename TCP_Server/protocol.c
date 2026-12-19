#include "protocol.h"
#include "database.h"
#include "online.h"
#include "cJSON.h"

#include <pthread.h>
#include <sodium.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t parse_mutex = PTHREAD_MUTEX_INITIALIZER;

/**
 * @function protocol_reply: Build a RESPONSE message followed by CRLF.
 * @param response: Response to fill; its request_command field is kept.
 * @param code: Numeric result code.
 * @param message: Fixed protocol message, without quotes or control characters.
 * @param data_json: Trusted server-produced JSON, or "null" for no data.
 * @return: 0 on success, or -1 if the response cannot be allocated/formatted.
 */
int protocol_reply(Response *response, int code, const char *message,
                   const char *data_json)
{
    response->code = code;
    response->message = message;
    const char *format = "{\"type\":\"RESPONSE\",\"code\":%d,"
                         "\"message\":\"%s\",\"data\":%s}\r\n";
    int count = snprintf(NULL, 0, format, code, message, data_json);
    if (count < 0) {
        return -1;
    }
    response->text = malloc((size_t)count + 1);
    if (response->text == NULL) {
        return -1;
    }
    snprintf(response->text, (size_t)count + 1, format, code, message, data_json);
    response->length = (size_t)count;
    return 0;
}

//return 1 if valid, otherwise 0
static int read_id(const cJSON *data, const char *name, sqlite3_int64 *id)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(data,name);
    if (cJSON_IsNumber(item) == 0 || item->valuedouble < 1 || item->valuedouble >= (double)INT64_MAX)
    {
        return 0;
    }
    *id = (sqlite3_int64)item->valuedouble;
    return (double)*id == item->valuedouble;
}

/* REGISTER and LOGIN use the same username/password input format. */
static int valid_credentials_format(const cJSON *data, const cJSON *username,
                                    const cJSON *password)
{
    if (cJSON_GetArraySize(data) != 2 || cJSON_IsString(username) == 0 ||
        cJSON_IsString(password) == 0) {
        return 0;
    }
    /* Reject empty/whitespace-only usernames without trimming stored names. */
    if (username->valuestring[strspn(username->valuestring, " \t\r\n")] == '\0' ||
        password->valuestring[0] == '\0') {
        return 0;
    }
    return 1;
}

/* Validate the YYYY-MM-DDTHH:MM:SS+HH:MM (or -HH:MM) format used in the spec. */
static int valid_event_time(const char *text)
{
    if (strlen(text) != 25 || text[4] != '-' || text[7] != '-' ||
        text[10] != 'T' || text[13] != ':' || text[16] != ':' ||
        (text[19] != '+' && text[19] != '-') || text[22] != ':') {
        return 0;
    }
    for (size_t i = 0; i < 25; ++i) {
        if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16 ||
            i == 19 || i == 22) {
            continue;
        }
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
    }

    int year, month, day, hour, minute, second, offset_hour, offset_minute;
    sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%*c%2d:%2d",
           &year, &month, &day, &hour, &minute, &second,
           &offset_hour, &offset_minute);
    if (year == 0 || month < 1 || month > 12 || day < 1 ||
        hour > 23 || minute > 59 || second > 59 ||
        offset_hour > 23 || offset_minute > 59) {
        return 0;
    }
    const int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int max_day = days_in_month[month - 1];
    if (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) {
        ++max_day;
    }
    return day <= max_day;
}

static int hash_password(const char *password, char *password_hash)
{
    return crypto_pwhash_str(password_hash, password, strlen(password),
                             crypto_pwhash_OPSLIMIT_INTERACTIVE,
                             crypto_pwhash_MEMLIMIT_INTERACTIVE);
}

/* Validate credentials, hash the password, then store the account. */
static int register_user(const Session *session, sqlite3 *db, const cJSON *data,
                         Response *response)
{
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(data, "username");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(data, "password");
    if (valid_credentials_format(data, username, password) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }

    if (session->user_id != -1) {
        return protocol_reply(response, CODE_ALREADY_LOGGED_IN, "ALREADY_LOGGED_IN", "null");
    }

    char password_hash[crypto_pwhash_STRBYTES];
    if (hash_password(password->valuestring, password_hash) != 0) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    int result = database_create_user(db, username->valuestring, password_hash);
    if (result == SQLITE_CONSTRAINT_UNIQUE) {
        return protocol_reply(response, CODE_USERNAME_ALREADY_EXISTS,
                              "USERNAME_ALREADY_EXISTS", "null");
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    return protocol_reply(response, CODE_OK, "USER_CREATED", "null");
}

/* Authenticate this connection; another connection may use the same account. */
static int login_user(Session *session, sqlite3 *db, const cJSON *data,
                       Response *response)
{
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(data, "username");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(data, "password");
    if (valid_credentials_format(data, username, password) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id != -1) {
        return protocol_reply(response, CODE_ALREADY_LOGGED_IN, "ALREADY_LOGGED_IN", "null");
    }

    sqlite3_int64 user_id;
    char password_hash[crypto_pwhash_STRBYTES];
    int result = database_find_user(db, username->valuestring, &user_id,
                                    password_hash);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS", "null");
    }
    if (result != SQLITE_ROW) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    /* Verify outside the DB lock using the copied hash and its stored salt. */
    int verified = crypto_pwhash_str_verify(password_hash, password->valuestring,
                                           strlen(password->valuestring));
    if (verified != 0) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS", "null");
    }

    char data_json[64];
    snprintf(data_json, sizeof(data_json), "{\"userId\":%lld}", (long long)user_id);
    result = protocol_reply(response, CODE_OK, "LOGIN_SUCCESS", data_json);
    if (result == 0) {
        online_add(session, user_id);
    }
    return result;
}

/* Clear this connection's login state while keeping its TCP socket open. */
static int logout_user(Session *session, const cJSON *data, Response *response)
{
    if (cJSON_GetArraySize(data) != 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int result = protocol_reply(response, CODE_OK, "LOGOUT_SUCCESS", "null");
    if (result == 0) {
        online_remove(session);
    }
    return result;
}

/* Use the account on this connection and keep all existing sessions signed in. */
static int change_password(const Session *session, sqlite3 *db, const cJSON *data,
                           Response *response)
{
    const cJSON *old_password = cJSON_GetObjectItemCaseSensitive(data, "oldPassword");
    const cJSON *new_password = cJSON_GetObjectItemCaseSensitive(data, "newPassword");
    if (cJSON_GetArraySize(data) != 2 ||
        !cJSON_IsString(old_password) || old_password->valuestring[0] == '\0' ||
        !cJSON_IsString(new_password) || new_password->valuestring[0] == '\0') {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    char old_hash[crypto_pwhash_STRBYTES];
    int result = database_get_password_hash(db, session->user_id, old_hash);
    if (result != SQLITE_ROW) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    if (crypto_pwhash_str_verify(old_hash, old_password->valuestring,
                                 strlen(old_password->valuestring)) != 0) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS", "null");
    }

    char new_hash[crypto_pwhash_STRBYTES];
    if (hash_password(new_password->valuestring, new_hash) != 0) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    result = database_update_password(db, session->user_id, old_hash, new_hash);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS", "null");
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "PASSWORD_CHANGED", "null");
}

/* Create an event owned by the account logged into this connection. */
static int create_event(Session *session, sqlite3 *db, const cJSON *data,
                         Response *response)
{
    const cJSON *title = cJSON_GetObjectItemCaseSensitive(data, "title");
    const cJSON *start_at = cJSON_GetObjectItemCaseSensitive(data, "startAt");
    const cJSON *location = cJSON_GetObjectItemCaseSensitive(data, "location");
    const cJSON *visibility = cJSON_GetObjectItemCaseSensitive(data, "visibility");
    const cJSON *description = cJSON_GetObjectItemCaseSensitive(data, "description");
    if (cJSON_GetArraySize(data) != (description == NULL ? 4 : 5) ||
        cJSON_IsString(title) == 0 || cJSON_IsString(start_at) == 0 ||
        cJSON_IsString(location) == 0 || cJSON_IsString(visibility) == 0 ||
        (description != NULL && cJSON_IsString(description) == 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (title->valuestring[strspn(title->valuestring, " \t\r\n")] == '\0' ||
        location->valuestring[strspn(location->valuestring, " \t\r\n")] == '\0' ||
        valid_event_time(start_at->valuestring) == 0 ||
        (strcmp(visibility->valuestring, "PUBLIC") != 0 &&
         strcmp(visibility->valuestring, "PRIVATE") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    sqlite3_int64 event_id;
    const char *description_text = description == NULL ? "" : description->valuestring;
    int result = database_create_event(db, session->user_id, title->valuestring,
                                       start_at->valuestring, location->valuestring,
                                       visibility->valuestring, description_text, &event_id);
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    char data_json[64];
    snprintf(data_json, sizeof(data_json), "{\"eventId\":%lld}", (long long)event_id);
    return protocol_reply(response, CODE_OK, "EVENT_CREATED", data_json);
}

/* List all events, or only events with the requested visibility. */
static int list_events(Session *session, sqlite3 *db, const cJSON *data,
                       Response *response)
{
    const cJSON *visibility = cJSON_GetObjectItemCaseSensitive(data, "visibility");
    if (cJSON_GetArraySize(data) != (visibility == NULL ? 0 : 1) ||
        (visibility != NULL && cJSON_IsString(visibility) == 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (visibility != NULL && strcmp(visibility->valuestring, "PUBLIC") != 0 &&
        strcmp(visibility->valuestring, "PRIVATE") != 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    cJSON *events = NULL;
    const char *filter = visibility == NULL ? NULL : visibility->valuestring;
    if (database_list_events(db, filter, &events) != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    char *data_json = cJSON_PrintUnformatted(events);
    cJSON_Delete(events);
    if (data_json == NULL) {
        return -1;
    }
    int result = protocol_reply(response, CODE_OK, "EVENT_LIST", data_json);
    free(data_json);
    return result;
}

/* Viewing an event does not require being its owner. */
static int get_event(Session *session, sqlite3 *db, const cJSON *data,
                     Response *response)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "eventId");
    if (cJSON_GetArraySize(data) != 1 || cJSON_IsNumber(id) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    /* Check the range before converting cJSON's number to SQLite's integer ID. */
    if (id->valuedouble < 1 || id->valuedouble >= (double)INT64_MAX) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    sqlite3_int64 event_id = (sqlite3_int64)id->valuedouble;
    if ((double)event_id != id->valuedouble) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    cJSON *event = NULL;
    int result = database_get_event(db, event_id, &event);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
    }
    if (result != SQLITE_ROW) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    char *data_json = cJSON_PrintUnformatted(event);
    cJSON_Delete(event);
    if (data_json == NULL) {
        return -1;
    }
    result = protocol_reply(response, CODE_OK, "EVENT_FOUND", data_json);
    free(data_json);
    return result;
}

static int delete_event(const Session *session, sqlite3 *db, const cJSON *data, Response *response)
{
    sqlite3_int64 event_id;
    if(cJSON_GetArraySize(data) != 1 || read_id(data,"eventId",&event_id) == 0)
    {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if(session->user_id == -1)
    {
        return protocol_reply(response,CODE_NOT_LOGGED_IN,"NOT_LOGGED_IN", "null");
    }
    int result = database_delete_event(db,event_id,session->user_id);
    if(result == SQLITE_DONE)
    {
        cJSON *event = NULL;
        result = database_get_event(db,event_id,&event);
        cJSON_Delete(event);
        if(result == SQLITE_DONE)
        {
            return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
        }else if (result == SQLITE_ROW)
        {
            return protocol_reply(response, CODE_NOT_EVENT_OWNER, "NOT_EVENT_OWNER", "null");
        }
    }
    if(result != SQLITE_OK)
    {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "EVENT_DELETED", "null");
}

/* List the friends of the account logged into this connection. */
static int list_friends(const Session *session, sqlite3 *db, const cJSON *data,
                        Response *response)
{
    if (cJSON_GetArraySize(data) != 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    cJSON *friends = NULL;
    if (database_list_friends(db, session->user_id, &friends) != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    char *data_json = cJSON_PrintUnformatted(friends);
    cJSON_Delete(friends);
    if (data_json == NULL) {
        return -1;
    }
    int result = protocol_reply(response, CODE_OK, "FRIEND_LIST", data_json);
    free(data_json);
    return result;
}

/* List what is waiting for the current user to answer. */
static int get_pending(const Session *session, sqlite3 *db, const cJSON *data,
                       Response *response)
{
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(data, "type");
    if (cJSON_GetArraySize(data) != 1 ||
        cJSON_IsString(type) == 0 ||
        (strcmp(type->valuestring, "FRIEND") != 0 &&
         strcmp(type->valuestring, "EVENT_INVITE") != 0 &&
         strcmp(type->valuestring, "JOIN_REQUEST") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    cJSON *items = NULL;
    if (database_list_pending(db, session->user_id, type->valuestring, &items) != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    char *data_json = cJSON_PrintUnformatted(items);
    cJSON_Delete(items);
    if (data_json == NULL) {
        return -1;
    }
    int result = protocol_reply(response, CODE_OK, "PENDING_LIST", data_json);
    free(data_json);
    return result;
}

/* Either of the two friends can remove the friendship. */
static int remove_friend(const Session *session, sqlite3 *db, const cJSON *data,
                         Response *response)
{
    sqlite3_int64 friend_id;
    if (cJSON_GetArraySize(data) != 1 || read_id(data, "friendId", &friend_id) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int result = database_remove_friend(db, session->user_id, friend_id);
    if (result == SQLITE_DONE) {
        /* Nothing was deleted; find out why. */
        result = database_user_exists(db, friend_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_USER_NOT_FOUND, "USER_NOT_FOUND", "null");
        }
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_NOT_FRIENDS, "NOT_FRIENDS", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "FRIEND_REMOVED", "null");
}

/* Send a friend request to the account with the given username. */
static int send_friend_request(const Session *session, sqlite3 *db, const cJSON *data,
                               Response *response)
{
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(data, "username");
    if (cJSON_GetArraySize(data) != 1 || cJSON_IsString(username) == 0 ||
        username->valuestring[strspn(username->valuestring, " \t\r\n")] == '\0') {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    sqlite3_int64 receiver_id;
    char password_hash[crypto_pwhash_STRBYTES];     /* required by the function, not used */
    int result = database_find_user(db, username->valuestring, &receiver_id, password_hash);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_USER_NOT_FOUND, "USER_NOT_FOUND", "null");
    }
    if (result != SQLITE_ROW) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    if (receiver_id == session->user_id) {
        return protocol_reply(response, CODE_CANNOT_FRIEND_SELF, "CANNOT_FRIEND_SELF", "null");
    }

    sqlite3_int64 request_id;
    result = database_create_friend_request(db, session->user_id, receiver_id, &request_id);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_ALREADY_FRIENDS, "ALREADY_FRIENDS", "null");
    }
    if (result == SQLITE_CONSTRAINT_UNIQUE) {
        return protocol_reply(response, CODE_REQUEST_ALREADY_EXISTS,
                              "REQUEST_ALREADY_EXISTS", "null");
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    char data_json[80];
    snprintf(data_json, sizeof(data_json), "{\"friendRequestId\":%lld,\"status\":\"PENDING\"}",
             (long long)request_id);
    response->notify_event = "FRIEND_REQUEST_RECEIVED";
    response->notify_id = request_id;
    return protocol_reply(response, CODE_OK, "FRIEND_REQUEST_SENT", data_json);
}

/* Only the recipient can accept or reject a pending friend request. */
static int respond_friend_request(const Session *session, sqlite3 *db, const cJSON *data,
                                  Response *response)
{
    sqlite3_int64 request_id;
    const cJSON *decision = cJSON_GetObjectItemCaseSensitive(data, "decision");
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "friendRequestId", &request_id) == 0 ||
        cJSON_IsString(decision) == 0 ||
        (strcmp(decision->valuestring, "ACCEPT") != 0 &&
         strcmp(decision->valuestring, "REJECT") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int accepted = strcmp(decision->valuestring, "ACCEPT") == 0;
    int result = database_respond_friend_request(db, request_id, session->user_id,
                                                 accepted ? "ACCEPTED" : "REJECTED");
    if (result == SQLITE_DONE) {
        /* Nothing was changed; find out why. */
        sqlite3_int64 receiver_id;
        result = database_get_friend_request_receiver(db, request_id, &receiver_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_FRIEND_REQUEST_NOT_FOUND,
                                  "FRIEND_REQUEST_NOT_FOUND", "null");
        }
        if (result == SQLITE_ROW && receiver_id != session->user_id) {
            return protocol_reply(response, CODE_NOT_REQUEST_RECIPIENT,
                                  "NOT_REQUEST_RECIPIENT", "null");
        }
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_REQUEST_ALREADY_HANDLED,
                                  "REQUEST_ALREADY_HANDLED", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    response->notify_event = accepted ? "FRIEND_REQUEST_ACCEPTED" : "FRIEND_REQUEST_REJECTED";
    response->notify_id = request_id;
    if (accepted) {
        return protocol_reply(response, CODE_OK, "FRIEND_REQUEST_ACCEPTED",
                              "{\"status\":\"ACCEPTED\"}");
    }
    return protocol_reply(response, CODE_OK, "FRIEND_REQUEST_REJECTED",
                          "{\"status\":\"REJECTED\"}");
}

/* Only the owner can invite, and only their friends can be invited. */
static int invite_to_event(const Session *session, sqlite3 *db, const cJSON *data,
                           Response *response)
{
    sqlite3_int64 event_id, friend_id;
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "eventId", &event_id) == 0 ||
        read_id(data, "friendId", &friend_id) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    sqlite3_int64 invitation_id;
    int result = database_create_invitation(db, event_id, session->user_id, friend_id,
                                            &invitation_id);
    if (result == SQLITE_CONSTRAINT_UNIQUE) {
        return protocol_reply(response, CODE_ALREADY_INVITED, "ALREADY_INVITED", "null");
    }
    if (result == SQLITE_DONE) {
        /* Nothing was inserted; find out why. First, check the event and its owner. */
        sqlite3_int64 owner_id;
        result = database_get_event_owner(db, event_id, &owner_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
        }
        if (result != SQLITE_ROW) {
            return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
        }
        if (owner_id != session->user_id) {
            return protocol_reply(response, CODE_NOT_EVENT_OWNER, "NOT_EVENT_OWNER", "null");
        }

        /* Second, check the invited account. */
        result = database_user_exists(db, friend_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_USER_NOT_FOUND, "USER_NOT_FOUND", "null");
        }
        if (result != SQLITE_ROW) {
            return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
        }

        /* Third, the owner and the participants are already in the event. */
        if (friend_id == owner_id) {
            return protocol_reply(response, CODE_ALREADY_JOINED, "ALREADY_JOINED", "null");
        }
        result = database_is_participant(db, event_id, friend_id);
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_ALREADY_JOINED, "ALREADY_JOINED", "null");
        }
        /* The only condition left is the friendship. */
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_NOT_FRIENDS, "NOT_FRIENDS", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    char data_json[80];
    snprintf(data_json, sizeof(data_json), "{\"invitationId\":%lld,\"status\":\"PENDING\"}",
             (long long)invitation_id);
    response->notify_event = "EVENT_INVITE_RECEIVED";
    response->notify_id = invitation_id;
    return protocol_reply(response, CODE_OK, "EVENT_INVITE_SENT", data_json);
}

/* Only the invitee can accept or reject a pending event invitation. */
static int respond_event_invite(const Session *session, sqlite3 *db, const cJSON *data,
                                Response *response)
{
    sqlite3_int64 invitation_id;
    const cJSON *decision = cJSON_GetObjectItemCaseSensitive(data, "decision");
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "invitationId", &invitation_id) == 0 ||
        cJSON_IsString(decision) == 0 ||
        (strcmp(decision->valuestring, "ACCEPT") != 0 &&
         strcmp(decision->valuestring, "REJECT") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int accepted = strcmp(decision->valuestring, "ACCEPT") == 0;
    int result = database_respond_invitation(db, invitation_id, session->user_id,
                                             accepted ? "ACCEPTED" : "REJECTED");
    if (result == SQLITE_DONE) {
        /* Nothing was changed; find out why. */
        sqlite3_int64 receiver_id;
        result = database_get_invitation_receiver(db, invitation_id, &receiver_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_INVITATION_NOT_FOUND,
                                  "INVITATION_NOT_FOUND", "null");
        }
        if (result == SQLITE_ROW && receiver_id != session->user_id) {
            return protocol_reply(response, CODE_NOT_INVITEE, "NOT_INVITEE", "null");
        }
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_INVITATION_ALREADY_HANDLED,
                                  "INVITATION_ALREADY_HANDLED", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    response->notify_event = accepted ? "EVENT_INVITE_ACCEPTED" : "EVENT_INVITE_REJECTED";
    response->notify_id = invitation_id;
    if (accepted) {
        return protocol_reply(response, CODE_OK, "EVENT_INVITE_ACCEPTED",
                              "{\"status\":\"JOINED\"}");
    }
    return protocol_reply(response, CODE_OK, "EVENT_INVITE_REJECTED",
                          "{\"status\":\"REJECTED\"}");
}

/* Join a PUBLIC event immediately, or ask the owner of a PRIVATE event. */
static int request_join_event(const Session *session, sqlite3 *db, const cJSON *data,
                              Response *response)
{
    sqlite3_int64 event_id;
    if (cJSON_GetArraySize(data) != 1 || read_id(data, "eventId", &event_id) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    sqlite3_int64 request_id;
    int result = database_request_join(db, event_id, session->user_id, &request_id);
    if (result == SQLITE_CONSTRAINT_UNIQUE) {
        return protocol_reply(response, CODE_JOIN_REQUEST_ALREADY_EXISTS,
                              "JOIN_REQUEST_ALREADY_EXISTS", "null");
    }
    if (result == SQLITE_DONE) {
        /* Nothing was inserted; find out why. */
        sqlite3_int64 owner_id;
        result = database_get_event_owner(db, event_id, &owner_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
        }
        /* The event exists, so the user owns it or has already joined. */
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_ALREADY_JOINED, "ALREADY_JOINED", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }

    char data_json[80];
    if (request_id == 0) {
        snprintf(data_json, sizeof(data_json), "{\"eventId\":%lld,\"status\":\"JOINED\"}",
                 (long long)event_id);
        return protocol_reply(response, CODE_OK, "JOINED", data_json);
    }
    response->notify_event = "JOIN_REQUEST_RECEIVED";
    response->notify_id = request_id;
    snprintf(data_json, sizeof(data_json), "{\"joinRequestId\":%lld,\"status\":\"PENDING\"}",
             (long long)request_id);
    return protocol_reply(response, CODE_OK, "JOIN_REQUEST_CREATED", data_json);
}

/* Only the event owner can accept or reject a pending join request. */
static int respond_join_request(const Session *session, sqlite3 *db, const cJSON *data,
                                Response *response)
{
    sqlite3_int64 request_id;
    const cJSON *decision = cJSON_GetObjectItemCaseSensitive(data, "decision");
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "joinRequestId", &request_id) == 0 ||
        cJSON_IsString(decision) == 0 ||
        (strcmp(decision->valuestring, "ACCEPT") != 0 &&
         strcmp(decision->valuestring, "REJECT") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int accepted = strcmp(decision->valuestring, "ACCEPT") == 0;
    int result = database_respond_join_request(db, request_id, session->user_id,
                                               accepted ? "ACCEPTED" : "REJECTED");
    if (result == SQLITE_DONE) {
        /* Nothing was changed; find out why. */
        sqlite3_int64 owner_id;
        result = database_get_join_request_owner(db, request_id, &owner_id);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_JOIN_REQUEST_NOT_FOUND,
                                  "JOIN_REQUEST_NOT_FOUND", "null");
        }
        if (result == SQLITE_ROW && owner_id != session->user_id) {
            return protocol_reply(response, CODE_NOT_EVENT_OWNER, "NOT_EVENT_OWNER", "null");
        }
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_REQUEST_ALREADY_HANDLED,
                                  "REQUEST_ALREADY_HANDLED", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    response->notify_event = accepted ? "JOIN_REQUEST_ACCEPTED" : "JOIN_REQUEST_REJECTED";
    response->notify_id = request_id;
    if (accepted) {
        return protocol_reply(response, CODE_OK, "JOIN_REQUEST_ACCEPTED",
                              "{\"status\":\"ACCEPTED\"}");
    }
    return protocol_reply(response, CODE_OK, "JOIN_REQUEST_REJECTED",
                          "{\"status\":\"REJECTED\"}");
}

/* Only the owner can update an event; fields that are not sent keep their value. */
static int update_event(const Session *session, sqlite3 *db, const cJSON *data,
                        Response *response)
{
    const char *names[] = {"title", "startAt", "location", "visibility", "description"};
    const char *values[5];
    int count = 0;
    for (int i = 0; i < 5; ++i) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(data, names[i]);
        values[i] = NULL;
        if (item != NULL) {
            if (cJSON_IsString(item) == 0) {
                return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
            }
            values[i] = item->valuestring;
            ++count;
        }
    }
    const char *title = values[0];
    const char *start_at = values[1];
    const char *location = values[2];
    const char *visibility = values[3];
    const char *description = values[4];

    /* Require eventId, at least one new value, and no unknown field. */
    sqlite3_int64 event_id;
    if (read_id(data, "eventId", &event_id) == 0 || count == 0 ||
        cJSON_GetArraySize(data) != count + 1) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if ((title != NULL && title[strspn(title, " \t\r\n")] == '\0') ||
        (location != NULL && location[strspn(location, " \t\r\n")] == '\0') ||
        (start_at != NULL && valid_event_time(start_at) == 0) ||
        (visibility != NULL && strcmp(visibility, "PUBLIC") != 0 &&
         strcmp(visibility, "PRIVATE") != 0)) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int result = database_update_event(db, event_id, session->user_id, title, start_at,
                                       location, visibility, description);
    if (result == SQLITE_DONE) {
        /* Nothing was updated; find out why. */
        cJSON *event = NULL;
        result = database_get_event(db, event_id, &event);
        cJSON_Delete(event);
        if (result == SQLITE_DONE) {
            return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
        }
        if (result == SQLITE_ROW) {
            return protocol_reply(response, CODE_NOT_EVENT_OWNER, "NOT_EVENT_OWNER", "null");
        }
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "EVENT_UPDATED", "null");
}

/**
 * @function protocol_process: Validate a JSON request and dispatch its command.
 * @param session: Connection whose login state is checked or updated.
 * @param db: Shared database connection; libsodium is initialized at startup.
 * @param request: Complete JSON message without CRLF.
 * @param length: Number of bytes in the message.
 * @param response: Result; caller initializes request_command to "-" for the log.
 * @return: 0 when a success/error response is ready, or -1 on an internal error.
 */
int protocol_process(Session *session, sqlite3 *db, const char *request,
                     size_t length, Response *response)
{
    /* Reject NUL characters that could truncate command names or JSON strings. */
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)request[i];
        if (c < 32 && c != '\t' && c != '\r' && c != '\n') {
            return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
        }
        if (c == '\\') {
            if (length - i >= 6 && memcmp(request + i, "\\u0000", 6) == 0) {
                return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
            }
            ++i;
        }
    }

    const char *end = NULL;
    /* Only parsing writes cJSON's shared error state. Hashing runs outside this lock. */
    pthread_mutex_lock(&parse_mutex);
    cJSON *root = cJSON_ParseWithLengthOpts(request, length, &end, 0);
    pthread_mutex_unlock(&parse_mutex);
    if (root == NULL) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    while (end < request + length &&
           (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
        ++end;
    }
    if (end != request + length) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }

    cJSON *command = cJSON_GetObjectItemCaseSensitive(root, "command");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(root) == 0 || cJSON_GetArraySize(root) != 2 ||
        cJSON_IsString(command) == 0 || cJSON_IsObject(data) == 0) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }

    size_t command_length = strlen(command->valuestring);
    if (command_length == 0 || command_length >= COMMAND_CAPACITY) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }

    strcpy(response->request_command, command->valuestring);

    int result;
    if (strcmp(response->request_command, "REGISTER") == 0) {
        result = register_user(session, db, data, response);
    } else if (strcmp(response->request_command, "LOGIN") == 0) {
        result = login_user(session, db, data, response);
    } else if (strcmp(response->request_command, "LOGOUT") == 0) {
        result = logout_user(session, data, response);
    } else if (strcmp(response->request_command, "CHANGE_PASSWORD") == 0) {
        result = change_password(session, db, data, response);
    } else if (strcmp(response->request_command, "CREATE_EVENT") == 0) {
        result = create_event(session, db, data, response);
    } else if (strcmp(response->request_command, "LIST_EVENTS") == 0) {
        result = list_events(session, db, data, response);
    } else if (strcmp(response->request_command, "GET_EVENT") == 0) {
        result = get_event(session, db, data, response);
    } else if (strcmp(response->request_command, "DELETE_EVENT") == 0) {
        result = delete_event(session, db, data, response);
    } else if (strcmp(response->request_command, "UPDATE_EVENT") == 0) {
        result = update_event(session, db, data, response);
    } else if (strcmp(response->request_command, "LIST_FRIENDS") == 0) {
        result = list_friends(session, db, data, response);
    } else if (strcmp(response->request_command, "REMOVE_FRIEND") == 0) {
        result = remove_friend(session, db, data, response);
    } else if (strcmp(response->request_command, "SEND_FRIEND_REQUEST") == 0) {
        result = send_friend_request(session, db, data, response);
    } else if (strcmp(response->request_command, "RESPOND_FRIEND_REQUEST") == 0) {
        result = respond_friend_request(session, db, data, response);
    } else if (strcmp(response->request_command, "INVITE_TO_EVENT") == 0) {
        result = invite_to_event(session, db, data, response);
    } else if (strcmp(response->request_command, "RESPOND_EVENT_INVITE") == 0) {
        result = respond_event_invite(session, db, data, response);
    } else if (strcmp(response->request_command, "REQUEST_JOIN_EVENT") == 0) {
        result = request_join_event(session, db, data, response);
    } else if (strcmp(response->request_command, "RESPOND_JOIN_REQUEST") == 0) {
        result = respond_join_request(session, db, data, response);
    } else if (strcmp(response->request_command, "GET_PENDING") == 0) {
        result = get_pending(session, db, data, response);
    } else {
        strcpy(response->request_command, "-");
        result = protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    cJSON_Delete(root);
    return result;
}
