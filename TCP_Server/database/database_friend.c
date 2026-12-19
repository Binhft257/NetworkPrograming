#include "database.h"

#include <string.h>

int database_list_friends(sqlite3 *db, sqlite3_int64 user_id, cJSON **friends)
{
    /* The user may be in either column; select the person in the other one. */
    const char *sql = "SELECT u.userId AS userId, u.username AS username "
                      "FROM users AS u JOIN friendships AS f "
                      "ON (f.userId1 = ?1 AND f.userId2 = u.userId) "
                      "OR (f.userId2 = ?1 AND f.userId1 = u.userId) "
                      "ORDER BY u.username;";
    return query_user_list(db, sql, user_id, friends);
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
    return update_request_status(db, sql, request_id, user_id, status);
}

/* Make the two users of a request friends. The caller holds database_mutex. */
static int add_friendship(sqlite3 *db, sqlite3_int64 request_id)
{
    const char *sql = "INSERT OR IGNORE INTO friendships (userId1, userId2) "
                      "SELECT min(senderId, receiverId), max(senderId, receiverId) "
                      "FROM friend_requests WHERE friendRequestId = ?;";
    return insert_from_id(db, sql, request_id);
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
    return query_id(db, sql, request_id, receiver_id);
}
