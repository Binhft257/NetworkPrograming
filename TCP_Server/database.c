#include "database.h"

#include <pthread.h>
#include <stdio.h>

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
    int result = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL);
    if (result != SQLITE_OK) {
        fprintf(stderr, "Cannot open database %s: %s\n", path, sqlite3_errstr(result));
        sqlite3_close(db);
        return NULL;
    }

    /* Enable the foreign key rules already declared in schema.sql. */
    if (sqlite3_exec(db, "PRAGMA foreign_keys = ON;", NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "Cannot enable foreign keys: %s\n", sqlite3_errmsg(db));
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
