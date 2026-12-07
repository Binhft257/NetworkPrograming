#include "protocol.h"
#include "database.h"
#include "cJSON.h"

#include <pthread.h>
#include <sodium.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t parse_mutex = PTHREAD_MUTEX_INITIALIZER;

/* data_json is trusted JSON produced by this server, never raw user input. */
static int reply_with_data(Response *response, int code, const char *message,
                           const char *data_json)
{
    response->code = code;
    response->message = message;
    int count = snprintf(response->text, sizeof(response->text),
                         "{\"type\":\"RESPONSE\",\"code\":%d,"
                         "\"message\":\"%s\",\"data\":%s}\r\n", code, message, data_json);
    if (count < 0 || (size_t)count >= sizeof(response->text)) {
        response->length = 0;
        return -1;
    }
    response->length = (size_t)count;
    return 0;
}

/**
 * @function protocol_reply: Build a RESPONSE message with null data and CRLF.
 * @param response: Response to fill; its command field is kept.
 * @param code: Numeric result code.
 * @param message: Fixed protocol message, without quotes or control characters.
 * @return: 0 on success, or -1 if the response does not fit.
 */
int protocol_reply(Response *response, int code, const char *message)
{
    return reply_with_data(response, code, message, "null");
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

/* Validate credentials, hash the password, then store the account. */
static int register_user(sqlite3 *db, const cJSON *data, Response *response)
{
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(data, "username");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(data, "password");
    if (valid_credentials_format(data, username, password) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }

    char password_hash[crypto_pwhash_STRBYTES];
    if (crypto_pwhash_str(password_hash, password->valuestring,
                         strlen(password->valuestring),
                         crypto_pwhash_OPSLIMIT_INTERACTIVE,
                         crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR");
    }

    int result = database_create_user(db, username->valuestring, password_hash);
    if (result == SQLITE_CONSTRAINT_UNIQUE) {
        return protocol_reply(response, CODE_USERNAME_ALREADY_EXISTS, "USERNAME_ALREADY_EXISTS");
    }
    if (result != SQLITE_OK) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR");
    }

    return protocol_reply(response, CODE_OK, "USER_CREATED");
}

/* Authenticate this connection; another connection may use the same account. */
static int login_user(Session *session, sqlite3 *db, const cJSON *data,
                       Response *response)
{
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(data, "username");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(data, "password");
    if (valid_credentials_format(data, username, password) == 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }
    if (session->user_id != -1) {
        return protocol_reply(response, CODE_ALREADY_LOGGED_IN, "ALREADY_LOGGED_IN");
    }

    sqlite3_int64 user_id;
    char password_hash[crypto_pwhash_STRBYTES];
    int result = database_find_user(db, username->valuestring, &user_id,
                                    password_hash, sizeof(password_hash));
    if (result == SQLITE_DONE) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS");
    }
    if (result != SQLITE_ROW) {
        return protocol_reply(response, CODE_INTERNAL_ERROR, "INTERNAL_SERVER_ERROR");
    }

    /* Verify outside the DB lock using the copied hash and its stored salt. */
    int verified = crypto_pwhash_str_verify(password_hash, password->valuestring,
                                           strlen(password->valuestring));
    if (verified != 0) {
        return protocol_reply(response, CODE_INVALID_CREDENTIALS, "INVALID_CREDENTIALS");
    }

    char data_json[64];
    snprintf(data_json, sizeof(data_json), "{\"userId\":%lld}", (long long)user_id);
    result = reply_with_data(response, CODE_OK, "LOGIN_SUCCESS", data_json);
    if (result == 0) {
        session->user_id = user_id;
    }
    return result;
}

/* Clear this connection's login state while keeping its TCP socket open. */
static int logout_user(Session *session, const cJSON *data, Response *response)
{
    if (cJSON_GetArraySize(data) != 0) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }
    if (session->user_id == -1) {
        return protocol_reply(response, CODE_NOT_LOGGED_IN, "NOT_LOGGED_IN");
    }

    int result = protocol_reply(response, CODE_OK, "LOGOUT_SUCCESS");
    if (result == 0) {
        session->user_id = -1;
    }
    return result;
}

/**
 * @function protocol_process: Validate a JSON request and dispatch its command.
 * @param session: Connection whose login state is checked or updated.
 * @param db: Shared database connection; libsodium is initialized at startup.
 * @param request: Complete JSON message without CRLF.
 * @param length: Number of bytes in the message.
 * @param response: Result; caller initializes command to "-" for the log.
 * @return: 0 when a success/error response is ready, or -1 on an internal error.
 */
int protocol_process(Session *session, sqlite3 *db, const char *request,
                     size_t length, Response *response)
{
    const char *end = NULL;

    /* Reject NUL characters that could truncate command names or JSON strings. */
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)request[i];
        if (c < 32 && c != '\t' && c != '\r' && c != '\n') {
            return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
        }
        if (c == '\\' && i + 1 < length) {
            if (length - i >= 6 && memcmp(request + i, "\\u0000", 6) == 0) {
                return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
            }
            ++i;
        }
    }

    /* Only parsing writes cJSON's shared error state. Hashing runs outside this lock. */
    pthread_mutex_lock(&parse_mutex);
    cJSON *root = cJSON_ParseWithLengthOpts(request, length, &end, 0);
    pthread_mutex_unlock(&parse_mutex);
    if (root == NULL) {
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }
    while (end < request + length &&
           (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
        ++end;
    }
    if (end != request + length) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }

    cJSON *command = cJSON_GetObjectItemCaseSensitive(root, "command");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(root) == 0 || cJSON_GetArraySize(root) != 2 ||
        cJSON_IsString(command) == 0 || cJSON_IsObject(data) == 0) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }

    size_t command_length = strlen(command->valuestring);
    if (command_length == 0 || command_length >= COMMAND_CAPACITY) {
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }

    for (size_t i = 0; i < command_length; ++i) {
        char c = command->valuestring[i];
        if (c >= 'A' && c <= 'Z') {
            continue;
        }
        if (c >= '0' && c <= '9') {
            continue;
        }
        if (c == '_') {
            continue;
        }
        cJSON_Delete(root);
        return protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }
    strcpy(response->command, command->valuestring);

    int result;
    if (strcmp(response->command, "REGISTER") == 0) {
        result = register_user(db, data, response);
    } else if (strcmp(response->command, "LOGIN") == 0) {
        result = login_user(session, db, data, response);
    } else if (strcmp(response->command, "LOGOUT") == 0) {
        result = logout_user(session, data, response);
    } else {
        strcpy(response->command, "-");
        result = protocol_reply(response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR");
    }
    cJSON_Delete(root);
    return result;
}
