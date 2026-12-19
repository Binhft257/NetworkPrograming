#include "protocol.h"
#include "../database/database.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* Create an event owned by the account logged into this connection. */
int create_event(Session *session, sqlite3 *db, const cJSON *data,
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
int list_events(Session *session, sqlite3 *db, const cJSON *data,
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
int get_event(Session *session, sqlite3 *db, const cJSON *data,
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

/* A guarded UPDATE or DELETE did not match an event owned by this user. */
static int event_owner_error(sqlite3 *db, sqlite3_int64 event_id, Response *response)
{
    sqlite3_int64 owner_id;
    int result = database_get_event_owner(db, event_id, &owner_id);
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_EVENT_NOT_FOUND, "EVENT_NOT_FOUND", "null");
    }
    if (result == SQLITE_ROW) {
        return protocol_reply(response, CODE_NOT_EVENT_OWNER, "NOT_EVENT_OWNER", "null");
    }
    return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
}

int delete_event(const Session *session, sqlite3 *db, const cJSON *data,
                 Response *response)
{
    sqlite3_int64 event_id;
    if (cJSON_GetArraySize(data) != 1 || read_id(data, "eventId", &event_id) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

    int result = database_delete_event(db, event_id, session->user_id);
    if (result == SQLITE_DONE) {
        return event_owner_error(db, event_id, response);
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "EVENT_DELETED", "null");
}

/* Only the owner can update an event; fields that are not sent keep their value. */
int update_event(const Session *session, sqlite3 *db, const cJSON *data,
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
        return event_owner_error(db, event_id, response);
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR", "null");
    }
    return protocol_reply(response, CODE_OK, "EVENT_UPDATED", "null");
}

/* Only the owner can invite, and only their friends can be invited. */
int invite_to_event(const Session *session, sqlite3 *db, const cJSON *data,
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
int respond_event_invite(const Session *session, sqlite3 *db, const cJSON *data,
                         Response *response)
{
    sqlite3_int64 invitation_id;
    int accepted;
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "invitationId", &invitation_id) == 0 ||
        read_decision(data, &accepted) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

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
int request_join_event(const Session *session, sqlite3 *db, const cJSON *data,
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
int respond_join_request(const Session *session, sqlite3 *db, const cJSON *data,
                         Response *response)
{
    sqlite3_int64 request_id;
    int accepted;
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "joinRequestId", &request_id) == 0 ||
        read_decision(data, &accepted) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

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
