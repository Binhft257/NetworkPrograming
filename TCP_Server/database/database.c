#include "database.h"

#include <stdio.h>
#include <string.h>

/* Use this lock for queries and their results on the shared connection. */
pthread_mutex_t database_mutex = PTHREAD_MUTEX_INITIALIZER;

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

int query_id(sqlite3 *db, const char *sql, sqlite3_int64 id, sqlite3_int64 *value)
{
    sqlite3_stmt *statement = NULL;

    pthread_mutex_lock(&database_mutex);
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
        if (result == SQLITE_ROW) {
            *value = sqlite3_column_int64(statement, 0);
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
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

int query_user_list(sqlite3 *db, const char *sql, sqlite3_int64 user_id, cJSON **items)
{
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

int update_request_status(sqlite3 *db, const char *sql, sqlite3_int64 request_id,
                          sqlite3_int64 user_id, const char *status)
{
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

int insert_from_id(sqlite3 *db, const char *sql, sqlite3_int64 id)
{
    sqlite3_stmt *statement = NULL;

    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, id);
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

    return query_user_list(db, sql, user_id, items);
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
