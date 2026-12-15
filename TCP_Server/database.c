#include "database.h"

#include <pthread.h>
#include <sodium.h>
#include <stdio.h>
#include <string.h>

/* Use this lock for queries and their results on the shared connection. */
static pthread_mutex_t database_mutex = PTHREAD_MUTEX_INITIALIZER;

/**
 * @function database_open: Open SQLite and enable foreign key enforcement.
 * @param path: Existing database created from database/schema.sql.
 * @return: Open connection on success, or NULL after reporting an error.
 *          The caller closes a successful connection with sqlite3_close().
 */
sqlite3 *database_open(const char *path)
{
    sqlite3 *db = NULL;
    /* READWRITE opens an existing file; it does not create an empty database. */
    /* NULL selects SQLite's default file-access implementation. */
    int result = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL);
    if (result != SQLITE_OK) {
        fprintf(stderr, "Cannot open database\n");
        sqlite3_close(db);
        return NULL;
    }

    /* Enable the foreign key rules already declared in schema.sql.
     * NULL means we do not need the resulting on/off state returned. */
    if (sqlite3_db_config(db, SQLITE_DBCONFIG_ENABLE_FKEY, 1, NULL) != SQLITE_OK) {
        fprintf(stderr, "Cannot enable foreign keys\n");
        sqlite3_close(db);
        return NULL;
    }
    return db;
}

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

/* Keep INSERT and last_insert_rowid together so another client cannot replace the ID. */
int database_create_event(sqlite3 *db, sqlite3_int64 owner_id, const char *title,
                          const char *start_at, const char *location,
                          const char *visibility, const char *description,
                          sqlite3_int64 *event_id)
{
    const char *sql = "INSERT INTO events "
                      "(ownerId, title, startAt, location, visibility, description) "
                      "VALUES (?, ?, ?, ?, ?, ?);";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, owner_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 2, title, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 3, start_at, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 4, location, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 5, visibility, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 6, description, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            *event_id = sqlite3_last_insert_rowid(db);
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Copy the current row before finalizing its statement. cJSON escapes text fields. */
static cJSON *event_from_row(sqlite3_stmt *statement, int include_details)
{
    cJSON *event = cJSON_CreateObject();
    char id_json[32];
    /* Raw JSON numbers preserve SQLite's 64-bit IDs without rounding to double. */
    snprintf(id_json, sizeof(id_json), "%lld",
             (long long)sqlite3_column_int64(statement, 0));
    if (cJSON_AddRawToObject(event, "eventId", id_json) == NULL ||
        cJSON_AddStringToObject(event, "title",
            (const char *)sqlite3_column_text(statement, 1)) == NULL ||
        cJSON_AddStringToObject(event, "visibility",
            (const char *)sqlite3_column_text(statement, 2)) == NULL) {
        cJSON_Delete(event);
        return NULL;
    }
    if (include_details != 0) {
        snprintf(id_json, sizeof(id_json), "%lld",
                 (long long)sqlite3_column_int64(statement, 3));
        if (cJSON_AddRawToObject(event, "ownerId", id_json) == NULL ||
            cJSON_AddStringToObject(event, "ownerUsername",
                (const char *)sqlite3_column_text(statement, 4)) == NULL ||
            cJSON_AddStringToObject(event, "startAt",
                (const char *)sqlite3_column_text(statement, 5)) == NULL ||
            cJSON_AddStringToObject(event, "location",
                (const char *)sqlite3_column_text(statement, 6)) == NULL ||
            cJSON_AddStringToObject(event, "description",
                (const char *)sqlite3_column_text(statement, 7)) == NULL) {
            cJSON_Delete(event);
            return NULL;
        }
    }
    return event;
}

int database_list_events(sqlite3 *db, const char *visibility, cJSON **events)
{
    const char *sql = visibility == NULL
        ? "SELECT eventId, title, visibility FROM events ORDER BY eventId;"
        : "SELECT eventId, title, visibility FROM events WHERE visibility = ? ORDER BY eventId;";
    sqlite3_stmt *statement = NULL;
    *events = cJSON_CreateArray();
    if (*events == NULL) {
        return SQLITE_NOMEM;
    }

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK && visibility != NULL) {
        result = sqlite3_bind_text(statement, 1, visibility, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
            cJSON *event = event_from_row(statement, 0);
            if (event == NULL || cJSON_AddItemToArray(*events, event) == 0) {
                cJSON_Delete(event);
                result = SQLITE_NOMEM;
                break;
            }
        }
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    if (result != SQLITE_OK) {
        cJSON_Delete(*events);
        *events = NULL;
    }
    return result;
}

int database_get_event(sqlite3 *db, sqlite3_int64 event_id, cJSON **event)
{
    const char *sql = "SELECT e.eventId, e.title, e.visibility, e.ownerId, u.username, "
                      "e.startAt, e.location, e.description "
                      "FROM events AS e JOIN users AS u ON u.userId = e.ownerId "
                      "WHERE e.eventId = ?;";
    sqlite3_stmt *statement = NULL;
    *event = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *event = event_from_row(statement, 1);
            if (*event == NULL) {
                result = SQLITE_NOMEM;
            }
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}
