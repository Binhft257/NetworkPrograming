#include "protocol.h"
#include "../database/database.h"
#include <ctype.h>
#include <pthread.h>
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

int read_id(const cJSON *data, const char *name, sqlite3_int64 *id)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(data, name);
    if (cJSON_IsNumber(item) == 0 || item->valuedouble < 1 ||
        item->valuedouble >= (double)INT64_MAX) {
        return 0;
    }
    *id = (sqlite3_int64)item->valuedouble;
    return (double)*id == item->valuedouble;
}

int read_decision(const cJSON *data, int *accepted)
{
    const cJSON *decision = cJSON_GetObjectItemCaseSensitive(data, "decision");
    if (cJSON_IsString(decision) == 0) {
        return 0;
    }
    if (strcmp(decision->valuestring, "ACCEPT") == 0) {
        *accepted = 1;
    } else if (strcmp(decision->valuestring, "REJECT") == 0) {
        *accepted = 0;
    } else {
        return 0;
    }
    return 1;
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
    /* Check JSON syntax that cJSON accepts too loosely. */
    int in_string = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)request[i];
        if (c < 32 && (in_string || (c != '\t' && c != '\r' && c != '\n'))) {
            return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
        }
        if (c == '"') {
            in_string = !in_string;
        } else if (in_string && c == '\\') {
            /* Reject embedded NUL and skip escaped quotes and backslashes. */
            if (length - i >= 6 && memcmp(request + i, "\\u0000", 6) == 0) {
                return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
            }
            ++i;
        } else if (!in_string && isdigit(c)) {
            /* Only the integer part forbids leading zeros. */
            if (c == '0' && i + 1 < length && isdigit((unsigned char)request[i + 1])) {
                return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
            }
            while (i + 1 < length) {
                unsigned char next = (unsigned char)request[i + 1];
                if (next == '.') {
                    if (i + 2 >= length || !isdigit((unsigned char)request[i + 2])) {
                        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
                    }
                } else if (!isdigit(next) && next != 'e' && next != 'E' &&
                           next != '+' && next != '-') {
                    break;
                }
                ++i;
            }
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
