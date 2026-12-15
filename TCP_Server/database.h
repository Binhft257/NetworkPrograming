#ifndef DATABASE_H
#define DATABASE_H

#include <sqlite3.h>
#include "cJSON.h"

/* Open an existing database and enable its foreign key rules. */
sqlite3 *database_open(const char *path);

/* Returns SQLITE_OK, SQLITE_CONSTRAINT_UNIQUE for a duplicate username,
 * or another SQLite error code.
 * The caller validates input and hashes the password before calling. */
int database_create_user(sqlite3 *db, const char *username,
                         const char *password_hash);

/* Returns SQLITE_ROW when found, SQLITE_DONE when absent, or a SQLite error.
 * Outputs are valid only on SQLITE_ROW.
 * password_hash must have at least crypto_pwhash_STRBYTES bytes. */
int database_find_user(sqlite3 *db, const char *username, sqlite3_int64 *user_id,
                       char *password_hash);

/* Same result codes and hash buffer size as database_find_user. */
int database_get_password_hash(sqlite3 *db, sqlite3_int64 user_id, char *password_hash);

/* SQLITE_OK on update, SQLITE_DONE if the verified hash no longer matches. */
int database_update_password(sqlite3 *db, sqlite3_int64 user_id,
                             const char *old_hash, const char *new_hash);

/* Insert a validated event. event_id receives SQLite's generated ID on SQLITE_OK. */
int database_create_event(sqlite3 *db, sqlite3_int64 owner_id, const char *title,
                          const char *start_at, const char *location,
                          const char *visibility, const char *description,
                          sqlite3_int64 *event_id);

/* NULL visibility selects all events. On SQLITE_OK, caller deletes the JSON array. */
int database_list_events(sqlite3 *db, const char *visibility, cJSON **events);

/* SQLITE_ROW: caller deletes the JSON object. SQLITE_DONE: event does not exist. */
int database_get_event(sqlite3 *db, sqlite3_int64 event_id, cJSON **event);

#endif
