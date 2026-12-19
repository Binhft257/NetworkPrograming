#include "protocol.h"
#include "../database/database.h"
#include "../online.h"
#include <sodium.h>
#include <stdio.h>
#include <string.h>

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

static int hash_password(const char *password, char *password_hash)
{
    return crypto_pwhash_str(password_hash, password, strlen(password),
                             crypto_pwhash_OPSLIMIT_INTERACTIVE,
                             crypto_pwhash_MEMLIMIT_INTERACTIVE);
}

/* Validate credentials, hash the password, then store the account. */
int register_user(const Session *session, sqlite3 *db, const cJSON *data,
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
int login_user(Session *session, sqlite3 *db, const cJSON *data,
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
int logout_user(Session *session, const cJSON *data, Response *response)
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
int change_password(const Session *session, sqlite3 *db, const cJSON *data,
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
