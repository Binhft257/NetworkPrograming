#include "protocol.h"
#include "../database/database.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* List the friends of the account logged into this connection. */
int list_friends(const Session *session, sqlite3 *db, const cJSON *data,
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

/* Either of the two friends can remove the friendship. */
int remove_friend(const Session *session, sqlite3 *db, const cJSON *data,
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
int send_friend_request(const Session *session, sqlite3 *db, const cJSON *data,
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
    int result = database_get_user_id(db, username->valuestring, &receiver_id);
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
int respond_friend_request(const Session *session, sqlite3 *db, const cJSON *data,
                           Response *response)
{
    sqlite3_int64 request_id;
    int accepted;
    if (cJSON_GetArraySize(data) != 2 ||
        read_id(data, "friendRequestId", &request_id) == 0 ||
        read_decision(data, &accepted) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN", "null");
    }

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
