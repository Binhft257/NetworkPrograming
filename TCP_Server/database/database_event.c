#include "database.h"

#include <stdio.h>
#include <string.h>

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
    const char *sql = "DELETE FROM events WHERE eventId = ? AND ownerId = ?;";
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
        if (result == SQLITE_DONE && sqlite3_changes(db) == 1) {
            result = SQLITE_OK;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&database_mutex);
    return result;
}

int database_get_event_owner(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 *owner_id)
{
    const char *sql = "SELECT ownerId FROM events WHERE eventId = ?;";
    return query_id(db, sql, event_id, owner_id);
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

/* Called inside the transaction that adds participants. */
static int accept_pending(sqlite3 *db, const char *sql, sqlite3_int64 id, sqlite3_int64 user_id)
{
    sqlite3_stmt *statement = NULL;
    int result = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (result == SQLITE_OK) {
        result = sqlite3_bind_int64(statement, 1, id);
    }
    if (result == SQLITE_OK && sqlite3_bind_parameter_count(statement) == 2) {
        result = sqlite3_bind_int64(statement, 2, user_id);
    }
    if (result == SQLITE_OK) {
        result = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    return result == SQLITE_DONE ? SQLITE_OK : result;
}

/* A zero user_id means all participants of this newly public event. */
static int accept_pending_of_members(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id)
{
    const char *invitations =
        "UPDATE event_invitations SET status = 'ACCEPTED' "
        "WHERE eventId = ?1 AND status = 'PENDING' AND (?2 = 0 OR receiverId = ?2) "
        "AND receiverId IN (SELECT userId FROM event_participants WHERE eventId = ?1);";
    const char *requests =
        "UPDATE join_requests SET status = 'ACCEPTED' "
        "WHERE eventId = ?1 AND status = 'PENDING' AND (?2 = 0 OR userId = ?2) "
        "AND userId IN (SELECT userId FROM event_participants WHERE eventId = ?1);";
    int result = accept_pending(db, invitations, event_id, user_id);
    if (result == SQLITE_OK) {
        result = accept_pending(db, requests, event_id, user_id);
    }
    return result;
}

/* Change a pending invitation's status. The caller holds database_mutex. */
static int set_invitation_status(sqlite3 *db, sqlite3_int64 invitation_id,
                                 sqlite3_int64 user_id, const char *status)
{
    const char *sql = "UPDATE event_invitations SET status = ? "
                      "WHERE invitationId = ? AND receiverId = ? AND status = 'PENDING';";
    return update_request_status(db, sql, invitation_id, user_id, status);
}

/* Add the invitee to the event. The caller holds database_mutex. */
static int add_invited_participant(sqlite3 *db, sqlite3_int64 invitation_id)
{
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, receiverId "
                      "FROM event_invitations WHERE invitationId = ?;";
    return insert_from_id(db, sql, invitation_id);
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
            const char *sql = "UPDATE join_requests SET status = 'ACCEPTED' "
                              "WHERE status = 'PENDING' AND userId = ?2 AND eventId = "
                              "(SELECT eventId FROM event_invitations WHERE invitationId = ?1);";
            result = accept_pending(db, sql, invitation_id, user_id);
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
    return query_id(db, sql, invitation_id, receiver_id);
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
        result = accept_pending_of_members(db, event_id, user_id);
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
    return update_request_status(db, sql, request_id, owner_id, status);
}

/* Add the user who asked to join to the event. The caller holds database_mutex. */
static int add_requesting_participant(sqlite3 *db, sqlite3_int64 request_id)
{
    const char *sql = "INSERT OR IGNORE INTO event_participants (eventId, userId) "
                      "SELECT eventId, userId "
                      "FROM join_requests WHERE joinRequestId = ?;";
    return insert_from_id(db, sql, request_id);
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
            const char *sql = "UPDATE event_invitations SET status = 'ACCEPTED' "
                              "WHERE status = 'PENDING' AND (eventId, receiverId) = "
                              "(SELECT eventId, userId FROM join_requests WHERE joinRequestId = ?);";
            result = accept_pending(db, sql, request_id, 0);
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
    return query_id(db, sql, request_id, owner_id);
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
    return insert_from_id(db, sql, event_id);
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
            result = accept_pending_of_members(db, event_id, 0);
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
