#include "database.h"

#include <sodium.h>
#include <string.h>

/**
 * @function database_create_user: Insert one account with an already hashed password.
 * @param db: Shared connection returned by database_open.
 * @param username: Validated, NUL-terminated username.
 * @param password_hash: Encoded password hash, including its salt and parameters.
 * @return: SQLITE_OK, SQLITE_CONSTRAINT_UNIQUE, or another SQLite error code.
 */
int database_create_user(sqlite3 *db, const char *username,
                         const char *password_hash)
{
    const char *sql = "INSERT INTO users (username, password) VALUES (?, ?);";
    sqlite3_stmt *statement = NULL;

    /* Keep INSERT and its error code together on the shared connection. */
    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 2, password_hash, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        } else {
            /* Distinguish a duplicate username from other constraint failures. */
            result = sqlite3_extended_errcode(db);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Copy the hash before sqlite3_finalize invalidates SQLite's text pointer. */
static int copy_password_hash(sqlite3_stmt *statement, int column, char *password_hash)
{
    const unsigned char *stored_hash = sqlite3_column_text(statement, column);
    if (stored_hash == NULL) {
        return SQLITE_NOMEM;
    }
    size_t length = (size_t)sqlite3_column_bytes(statement, column);
    if (length >= crypto_pwhash_STRBYTES) {
        return SQLITE_TOOBIG;
    }
    memcpy(password_hash, stored_hash, length + 1);
    return SQLITE_ROW;
}

/**
 * @function database_find_user: Look up an account by its exact username.
 * @param db: Shared connection returned by database_open.
 * @param username: Validated, NUL-terminated username.
 * @param user_id: Receives the account ID when found.
 * @param password_hash: Buffer of at least crypto_pwhash_STRBYTES bytes.
 * @return: SQLITE_ROW when found, SQLITE_DONE when absent, or a SQLite error code.
 */
int database_find_user(sqlite3 *db, const char *username, sqlite3_int64 *user_id,
                       char *password_hash)
{
    const char *sql = "SELECT userId, password FROM users WHERE username = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *user_id = sqlite3_column_int64(statement, 0);
            result = copy_password_hash(statement, 1, password_hash);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_password_hash(sqlite3 *db, sqlite3_int64 user_id, char *password_hash)
{
    const char *sql = "SELECT password FROM users WHERE userId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            result = copy_password_hash(statement, 0, password_hash);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_update_password(sqlite3 *db, sqlite3_int64 user_id,
                             const char *old_hash, const char *new_hash)
{
    /* Another session may have changed the password since verification. */
    const char *sql = "UPDATE users SET password = ? WHERE userId = ? AND password = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, new_hash, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 3, old_hash, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_user_id(sqlite3 *db, const char *username, sqlite3_int64 *user_id)
{
    const char *sql = "SELECT userId FROM users WHERE username = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *user_id = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_user_exists(sqlite3 *db, sqlite3_int64 user_id)
{
    const char *sql = "SELECT userId FROM users WHERE userId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}
