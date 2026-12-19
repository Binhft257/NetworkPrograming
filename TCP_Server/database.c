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

int database_delete_event(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id)
{
    // Code database to delete an event if the owner match with the user_id. Returns SQLITE_OK on success, SQLITE_DONE if not found or not owner, or another SQLite error code.
    const char *sql = "DELETE FROM events WHERE eventId = ? AND ownerId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    // sqlite3_prepare_v2 is use to translate the sql statement into a bytecode that can be executed by the SQLite engine.
    // The third parameter is auto read to the end of the string, the fourth parameter is a pointer to a parameter which can be used to understood as the SQLite code after translatation.
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        //sqlite3_step return SQLITE_DONE if the statement has been executed successfully and no more rows are available. 
        //SQLITE_ROW if there is a row available. SQLITE_BUSY if the database is locked. SQLITE_ERROR if there is an error.
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Build {"userId":...,"username":...} from the current row. */
static cJSON *friend_from_row(sqlite3_stmt *statement)
{
    cJSON *item = cJSON_CreateObject();
    char id_json[32];
    snprintf(id_json, sizeof(id_json), "%lld",
             (long long)sqlite3_column_int64(statement, 0));
    if (cJSON_AddRawToObject(item, "userId", id_json) == NULL ||
        cJSON_AddStringToObject(item, "username",
            (const char *)sqlite3_column_text(statement, 1)) == NULL) {
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

int database_list_friends(sqlite3 *db, sqlite3_int64 user_id, cJSON **friends)
{
    /* The user may be in either column; select the person in the other one. */
    const char *sql = "SELECT u.userId, u.username "
                      "FROM users AS u JOIN friendships AS f "
                      "ON (f.userId1 = ? AND f.userId2 = u.userId) "
                      "OR (f.userId2 = ? AND f.userId1 = u.userId) "
                      "ORDER BY u.username;";
    sqlite3_stmt *statement = NULL;
    *friends = cJSON_CreateArray();
    if (*friends == NULL) {
        return SQLITE_NOMEM;
    }

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
            cJSON *item = friend_from_row(statement);
            if (item == NULL || cJSON_AddItemToArray(*friends, item) == 0) {
                cJSON_Delete(item);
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
        cJSON_Delete(*friends);
        *friends = NULL;
    }
    return result;
}

/* Build one JSON object from the current row, starting at first_column.
 * Each column name becomes a key. */
static cJSON *object_from_row(sqlite3_stmt *statement, int first_column)
{
    cJSON *item = cJSON_CreateObject();
    if (item == NULL) {
        return NULL;
    }
    for (int i = first_column; i < sqlite3_column_count(statement); i++) {
        const char *name = sqlite3_column_name(statement, i);
        cJSON *added;
        if (sqlite3_column_type(statement, i) == SQLITE_INTEGER) {
            char number[32];
            snprintf(number, sizeof(number), "%lld",
                     (long long)sqlite3_column_int64(statement, i));
            added = cJSON_AddRawToObject(item, name, number);
        } else {
            added = cJSON_AddStringToObject(item, name,
                        (const char *)sqlite3_column_text(statement, i));
        }
        if (added == NULL) {
            cJSON_Delete(item);
            return NULL;
        }
    }
    return item;
}

int database_list_pending(sqlite3 *db, sqlite3_int64 user_id, const char *type,
                          cJSON **items)
{
    /* Each query has one ? for the current user. */
    const char *sql;
    if (strcmp(type, "FRIEND") == 0) {
        /* Friend requests sent to me. */
        sql = "SELECT r.friendRequestId AS friendRequestId, r.senderId AS senderId, "
              "u.username AS username, r.status AS status "
              "FROM friend_requests AS r JOIN users AS u ON u.userId = r.senderId "
              "WHERE r.receiverId = ? AND r.status = 'PENDING' "
              "ORDER BY r.friendRequestId;";
    } else if (strcmp(type, "EVENT_INVITE") == 0) {
        /* Event invitations sent to me. */
        sql = "SELECT i.invitationId AS invitationId, i.eventId AS eventId, "
              "e.title AS title, i.senderId AS senderId, "
              "u.username AS username, i.status AS status "
              "FROM event_invitations AS i "
              "JOIN events AS e ON e.eventId = i.eventId "
              "JOIN users AS u ON u.userId = i.senderId "
              "WHERE i.receiverId = ? AND i.status = 'PENDING' "
              "ORDER BY i.invitationId;";
    } else if (strcmp(type, "JOIN_REQUEST") == 0) {
        /* Requests to join the events I own. */
        sql = "SELECT r.joinRequestId AS joinRequestId, r.eventId AS eventId, "
              "e.title AS title, r.userId AS userId, "
              "u.username AS username, r.status AS status "
              "FROM join_requests AS r "
              "JOIN events AS e ON e.eventId = r.eventId "
              "JOIN users AS u ON u.userId = r.userId "
              "WHERE e.ownerId = ? AND r.status = 'PENDING' "
              "ORDER BY r.joinRequestId;";
    } else {
        return SQLITE_MISUSE;
    }

    sqlite3_stmt *statement = NULL;
    *items = cJSON_CreateArray();
    if (*items == NULL) {
        return SQLITE_NOMEM;
    }

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, user_id);
    }
    if (result == SQLITE_OK) {
        while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
            cJSON *item = object_from_row(statement, 0);
            if (item == NULL || cJSON_AddItemToArray(*items, item) == 0) {
                cJSON_Delete(item);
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
        cJSON_Delete(*items);
        *items = NULL;
    }
    return result;
}

int database_get_notification(sqlite3 *db, const char *event, sqlite3_int64 id,
                              sqlite3_int64 *recipient_id, cJSON **data)
{
    /* Column 0 is who receives the notification; the other columns are its data. */
    const char *sql;
    if (strcmp(event, "FRIEND_REQUEST_RECEIVED") == 0) {
        /* To the receiver: who sent the request. */
        sql = "SELECT r.receiverId, r.friendRequestId AS friendRequestId, "
              "r.senderId AS senderId, u.username AS username "
              "FROM friend_requests AS r JOIN users AS u ON u.userId = r.senderId "
              "WHERE r.friendRequestId = ?;";
    } else if (strcmp(event, "FRIEND_REQUEST_ACCEPTED") == 0 ||
               strcmp(event, "FRIEND_REQUEST_REJECTED") == 0) {
        /* To the sender: who answered. */
        sql = "SELECT r.senderId, r.friendRequestId AS friendRequestId, "
              "r.receiverId AS receiverId, u.username AS username "
              "FROM friend_requests AS r JOIN users AS u ON u.userId = r.receiverId "
              "WHERE r.friendRequestId = ?;";
    } else if (strcmp(event, "EVENT_INVITE_RECEIVED") == 0) {
        /* To the invitee: which event, and who invited them. */
        sql = "SELECT i.receiverId, i.invitationId AS invitationId, i.eventId AS eventId, "
              "e.title AS title, i.senderId AS senderId, u.username AS username "
              "FROM event_invitations AS i "
              "JOIN events AS e ON e.eventId = i.eventId "
              "JOIN users AS u ON u.userId = i.senderId "
              "WHERE i.invitationId = ?;";
    } else if (strcmp(event, "EVENT_INVITE_ACCEPTED") == 0 ||
               strcmp(event, "EVENT_INVITE_REJECTED") == 0) {
        /* To the event owner: who answered. */
        sql = "SELECT e.ownerId, i.invitationId AS invitationId, i.eventId AS eventId, "
              "e.title AS title, i.receiverId AS receiverId, u.username AS username "
              "FROM event_invitations AS i "
              "JOIN events AS e ON e.eventId = i.eventId "
              "JOIN users AS u ON u.userId = i.receiverId "
              "WHERE i.invitationId = ?;";
    } else if (strcmp(event, "JOIN_REQUEST_RECEIVED") == 0) {
        /* To the event owner: who wants to join. */
        sql = "SELECT e.ownerId, r.joinRequestId AS joinRequestId, r.eventId AS eventId, "
              "e.title AS title, r.userId AS userId, u.username AS username "
              "FROM join_requests AS r "
              "JOIN events AS e ON e.eventId = r.eventId "
              "JOIN users AS u ON u.userId = r.userId "
              "WHERE r.joinRequestId = ?;";
    } else if (strcmp(event, "JOIN_REQUEST_ACCEPTED") == 0 ||
               strcmp(event, "JOIN_REQUEST_REJECTED") == 0) {
        /* To the user who asked: which event, and its owner. */
        sql = "SELECT r.userId, r.joinRequestId AS joinRequestId, r.eventId AS eventId, "
              "e.title AS title, e.ownerId AS ownerId, u.username AS username "
              "FROM join_requests AS r "
              "JOIN events AS e ON e.eventId = r.eventId "
              "JOIN users AS u ON u.userId = e.ownerId "
              "WHERE r.joinRequestId = ?;";
    } else {
        return SQLITE_MISUSE;
    }

    sqlite3_stmt *statement = NULL;
    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *recipient_id = sqlite3_column_int64(statement, 0);
            *data = object_from_row(statement, 1);
            if (*data == NULL) {
                result = SQLITE_NOMEM;
            }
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

/* Delete one friendship. The caller holds database_mutex. */
static int delete_friendship(sqlite3 *db, sqlite3_int64 user_id, sqlite3_int64 friend_id)
{
    const char *sql = "DELETE FROM friendships WHERE userId1 = ? AND userId2 = ?;";
    sqlite3_stmt *statement = NULL;
    /* friendships always stores the smaller ID first. */
    sqlite3_int64 smaller_id = user_id < friend_id ? user_id : friend_id;
    sqlite3_int64 larger_id = user_id < friend_id ? friend_id : user_id;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, smaller_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, larger_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Reject the event invitations still pending between two users.
 * The caller holds database_mutex. */
static int reject_invitations_between(sqlite3 *db, sqlite3_int64 user_id,
                                      sqlite3_int64 friend_id)
{
    const char *sql = "UPDATE event_invitations SET status = 'REJECTED' "
                      "WHERE status = 'PENDING' "
                      "AND ((senderId = ?1 AND receiverId = ?2) "
                      "OR (senderId = ?2 AND receiverId = ?1));";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, friend_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_remove_friend(sqlite3 *db, sqlite3_int64 user_id, sqlite3_int64 friend_id)
{
    pthread_mutex_lock(&database_mutex);
    /* Both tables change together, or neither of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = delete_friendship(db, user_id, friend_id);
    if (result == SQLITE_OK) {
        result = reject_invitations_between(db, user_id, friend_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_create_friend_request(sqlite3 *db, sqlite3_int64 sender_id,
                                   sqlite3_int64 receiver_id, sqlite3_int64 *request_id)
{
    /* Insert nothing when the two users are already friends. */
    const char *sql = "INSERT INTO friend_requests (senderId, receiverId) "
                      "SELECT ?, ? WHERE NOT EXISTS "
                      "(SELECT 1 FROM friendships WHERE userId1 = ? AND userId2 = ?);";
    sqlite3_stmt *statement = NULL;
    sqlite3_int64 smaller_id = sender_id < receiver_id ? sender_id : receiver_id;
    sqlite3_int64 larger_id = sender_id < receiver_id ? receiver_id : sender_id;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, sender_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, receiver_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 3, smaller_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 4, larger_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            if (sqlite3_changes(db) == 1) {
                *request_id = sqlite3_last_insert_rowid(db);
                result = SQLITE_OK;
            }
        } else {
            /* Distinguish a duplicate pending request from other errors. */
            result = sqlite3_extended_errcode(db);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Change a pending request's status. The caller holds database_mutex. */
static int set_friend_request_status(sqlite3 *db, sqlite3_int64 request_id,
                                     sqlite3_int64 user_id, const char *status)
{
    const char *sql = "UPDATE friend_requests SET status = ? "
                      "WHERE friendRequestId = ? AND receiverId = ? AND status = 'PENDING';";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, status, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 3, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Make the two users of a request friends. The caller holds database_mutex. */
static int add_friendship(sqlite3 *db, sqlite3_int64 request_id)
{
    const char *sql = "INSERT OR IGNORE INTO friendships (userId1, userId2) "
                      "SELECT min(senderId, receiverId), max(senderId, receiverId) "
                      "FROM friend_requests WHERE friendRequestId = ?;";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_respond_friend_request(sqlite3 *db, sqlite3_int64 request_id,
                                    sqlite3_int64 user_id, const char *status)
{
    pthread_mutex_lock(&database_mutex);
    /* Both tables change together, or neither of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = set_friend_request_status(db, request_id, user_id, status);
    if (result == SQLITE_OK && strcmp(status, "ACCEPTED") == 0) {
        result = add_friendship(db, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_friend_request_receiver(sqlite3 *db, sqlite3_int64 request_id,
                                         sqlite3_int64 *receiver_id)
{
    const char *sql = "SELECT receiverId FROM friend_requests WHERE friendRequestId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *receiver_id = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_event_owner(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 *owner_id)
{
    const char *sql = "SELECT ownerId FROM events WHERE eventId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *owner_id = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_is_participant(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id)
{
    const char *sql = "SELECT userId FROM event_participants WHERE eventId = ? AND userId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_create_invitation(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 sender_id,
                               sqlite3_int64 receiver_id, sqlite3_int64 *invitation_id)
{
    /* ?1 = event, ?2 = sender, ?3 = receiver. Insert only when the sender owns
     * the event, the two users are friends, and the receiver has not joined. */
    const char *sql = "INSERT INTO event_invitations (eventId, senderId, receiverId) "
                      "SELECT ?1, ?2, ?3 "
                      "WHERE EXISTS (SELECT 1 FROM events "
                      "WHERE eventId = ?1 AND ownerId = ?2) "
                      "AND EXISTS (SELECT 1 FROM friendships "
                      "WHERE userId1 = min(?2, ?3) AND userId2 = max(?2, ?3)) "
                      "AND NOT EXISTS (SELECT 1 FROM event_participants "
                      "WHERE eventId = ?1 AND userId = ?3);";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, sender_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 3, receiver_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            if (sqlite3_changes(db) == 1) {
                *invitation_id = sqlite3_last_insert_rowid(db);
                result = SQLITE_OK;
            }
        } else {
            /* Distinguish a duplicate pending invitation from other errors. */
            result = sqlite3_extended_errcode(db);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* A user who has joined an event has nothing left to wait for: accept their
 * pending invitations and join requests. The caller holds database_mutex. */
static int accept_pending_of_members(sqlite3 *db)
{
    const char *sql = "UPDATE event_invitations SET status = 'ACCEPTED' "
                      "WHERE status = 'PENDING' AND EXISTS "
                      "(SELECT 1 FROM event_participants AS p "
                      "WHERE p.eventId = event_invitations.eventId "
                      "AND p.userId = event_invitations.receiverId);"
                      "UPDATE join_requests SET status = 'ACCEPTED' "
                      "WHERE status = 'PENDING' AND EXISTS "
                      "(SELECT 1 FROM event_participants AS p "
                      "WHERE p.eventId = join_requests.eventId "
                      "AND p.userId = join_requests.userId);";
    return sqlite3_exec(db, sql, NULL, NULL, NULL);
}

/* Change a pending invitation's status. The caller holds database_mutex. */
static int set_invitation_status(sqlite3 *db, sqlite3_int64 invitation_id,
                                 sqlite3_int64 user_id, const char *status)
{
    const char *sql = "UPDATE event_invitations SET status = ? "
                      "WHERE invitationId = ? AND receiverId = ? AND status = 'PENDING';";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, status, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, invitation_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 3, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Add the invitee to the event. The caller holds database_mutex. */
static int add_invited_participant(sqlite3 *db, sqlite3_int64 invitation_id)
{
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, receiverId "
                      "FROM event_invitations WHERE invitationId = ?;";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, invitation_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_respond_invitation(sqlite3 *db, sqlite3_int64 invitation_id,
                                sqlite3_int64 user_id, const char *status)
{
    pthread_mutex_lock(&database_mutex);
    /* Both tables change together, or neither of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = set_invitation_status(db, invitation_id, user_id, status);
    if (result == SQLITE_OK && strcmp(status, "ACCEPTED") == 0) {
        result = add_invited_participant(db, invitation_id);
        if (result == SQLITE_OK) {
            result = accept_pending_of_members(db);
        }
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_invitation_receiver(sqlite3 *db, sqlite3_int64 invitation_id,
                                     sqlite3_int64 *receiver_id)
{
    const char *sql = "SELECT receiverId FROM event_invitations WHERE invitationId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, invitation_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *receiver_id = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Join a PUBLIC event immediately. The caller holds database_mutex. */
static int join_public_event(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id)
{
    /* ?1 = event, ?2 = user. The owner cannot join their own event. */
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, ?2 FROM events "
                      "WHERE eventId = ?1 AND visibility = 'PUBLIC' AND ownerId <> ?2;";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Ask to join a PRIVATE event. The caller holds database_mutex. */
static int create_join_request(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                               sqlite3_int64 *request_id)
{
    /* ?1 = event, ?2 = user. Skip the owner and users who have already joined. */
    const char *sql = "INSERT INTO join_requests (eventId, userId) "
                      "SELECT eventId, ?2 FROM events "
                      "WHERE eventId = ?1 AND visibility = 'PRIVATE' AND ownerId <> ?2 "
                      "AND NOT EXISTS (SELECT 1 FROM event_participants "
                      "WHERE eventId = ?1 AND userId = ?2);";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            if (sqlite3_changes(db) == 1) {
                *request_id = sqlite3_last_insert_rowid(db);
                result = SQLITE_OK;
            }
        } else {
            /* Distinguish a duplicate pending request from other errors. */
            result = sqlite3_extended_errcode(db);
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_request_join(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                          sqlite3_int64 *request_id)
{
    *request_id = 0;

    pthread_mutex_lock(&database_mutex);
    /* All tables change together, or none of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = join_public_event(db, event_id, user_id);
    if (result == SQLITE_OK) {
        result = accept_pending_of_members(db);
    } else if (result == SQLITE_DONE) {
        /* Not joined directly; the event may be PRIVATE. */
        result = create_join_request(db, event_id, user_id, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Change a pending join request's status. The caller holds database_mutex. */
static int set_join_request_status(sqlite3 *db, sqlite3_int64 request_id,
                                   sqlite3_int64 owner_id, const char *status)
{
    const char *sql = "UPDATE join_requests SET status = ? "
                      "WHERE joinRequestId = ? AND status = 'PENDING' "
                      "AND EXISTS (SELECT 1 FROM events "
                      "WHERE events.eventId = join_requests.eventId AND ownerId = ?);";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, status, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 2, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 3, owner_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Add the user who asked to join to the event. The caller holds database_mutex. */
static int add_requesting_participant(sqlite3 *db, sqlite3_int64 request_id)
{
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, userId "
                      "FROM join_requests WHERE joinRequestId = ?;";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_respond_join_request(sqlite3 *db, sqlite3_int64 request_id,
                                  sqlite3_int64 owner_id, const char *status)
{
    pthread_mutex_lock(&database_mutex);
    /* All tables change together, or none of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = set_join_request_status(db, request_id, owner_id, status);
    if (result == SQLITE_OK && strcmp(status, "ACCEPTED") == 0) {
        result = add_requesting_participant(db, request_id);
        if (result == SQLITE_OK) {
            result = accept_pending_of_members(db);
        }
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_join_request_owner(sqlite3 *db, sqlite3_int64 request_id,
                                    sqlite3_int64 *owner_id)
{
    const char *sql = "SELECT e.ownerId "
                      "FROM join_requests AS r JOIN events AS e ON e.eventId = r.eventId "
                      "WHERE r.joinRequestId = ?;";
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, request_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *owner_id = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

/* Update the fields of one event. The caller holds database_mutex. */
static int update_event_fields(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                               const char *title, const char *start_at, const char *location,
                               const char *visibility, const char *description)
{
    /* COALESCE keeps the old value when the new one is NULL. */
    const char *sql = "UPDATE events SET "
                      "title = COALESCE(?, title), "
                      "startAt = COALESCE(?, startAt), "
                      "location = COALESCE(?, location), "
                      "visibility = COALESCE(?, visibility), "
                      "description = COALESCE(?, description) "
                      "WHERE eventId = ? AND ownerId = ?;";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    /* sqlite3_bind_text stores SQL NULL when the text pointer is NULL. */
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 1, title, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 2, start_at, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 3, location, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 4, visibility, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_text(statement, 5, description, -1, SQLITE_TRANSIENT);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 6, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 7, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

/* Add everyone waiting for approval to the event. The caller holds database_mutex. */
static int add_waiting_users(sqlite3 *db, sqlite3_int64 event_id)
{
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, userId FROM join_requests "
                      "WHERE eventId = ? AND status = 'PENDING';";
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, event_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_DONE) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    return result;
}

int database_update_event(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                          const char *title, const char *start_at, const char *location,
                          const char *visibility, const char *description)
{
    pthread_mutex_lock(&database_mutex);
    /* All tables change together, or none of them does. */
    int result = sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL);
    if (result != SQLITE_OK) {
        pthread_mutex_unlock(&database_mutex);
        return result;
    }

    result = update_event_fields(db, event_id, user_id, title, start_at,
                                 location, visibility, description);
    /* A PUBLIC event needs no approval, so nobody should keep waiting. */
    if (result == SQLITE_OK && visibility != NULL && strcmp(visibility, "PUBLIC") == 0) {
        result = add_waiting_users(db, event_id);
        if (result == SQLITE_OK) {
            result = accept_pending_of_members(db);
        }
    }
    if (result == SQLITE_OK) {
        result = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    }
    if (result != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&database_mutex);
    return result;
}
