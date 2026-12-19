#ifndef DATABASE_H
#define DATABASE_H

#include <pthread.h>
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

/* SQLITE_DONE if absent or owned by someone else. */
int database_delete_event(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id);

/* On SQLITE_OK, caller deletes the JSON array. */
int database_list_friends(sqlite3 *db, sqlite3_int64 user_id, cJSON **friends);

/* type is "FRIEND", "EVENT_INVITE" or "JOIN_REQUEST".
 * On SQLITE_OK, caller deletes the JSON array. */
int database_list_pending(sqlite3 *db, sqlite3_int64 user_id, const char *type,
                          cJSON **items);

/* event is a NOTIFICATION name and id the row it is about. SQLITE_ROW: recipient_id
 * is filled and the caller deletes data. SQLITE_DONE: the row no longer exists. */
int database_get_notification(sqlite3 *db, const char *event, sqlite3_int64 id,
                              sqlite3_int64 *recipient_id, cJSON **data);

int database_get_user_id(sqlite3 *db, const char *username, sqlite3_int64 *user_id);

/* SQLITE_ROW: the account exists. SQLITE_DONE: it does not. */
int database_user_exists(sqlite3 *db, sqlite3_int64 user_id);

/* Also rejects event invitations still pending between the two users.
 * SQLITE_OK: friendship removed. SQLITE_DONE: the two users are not friends. */
int database_remove_friend(sqlite3 *db, sqlite3_int64 user_id, sqlite3_int64 friend_id);

/* SQLITE_OK: request_id receives the new ID. SQLITE_DONE: already friends.
 * SQLITE_CONSTRAINT_UNIQUE: a request is already pending between the two users. */
int database_create_friend_request(sqlite3 *db, sqlite3_int64 sender_id,
                                   sqlite3_int64 receiver_id, sqlite3_int64 *request_id);

/* status is "ACCEPTED" or "REJECTED"; accepting also creates the friendship.
 * SQLITE_DONE: no pending request with this ID was sent to user_id. */
int database_respond_friend_request(sqlite3 *db, sqlite3_int64 request_id,
                                    sqlite3_int64 user_id, const char *status);

/* SQLITE_ROW: receiver_id is filled. SQLITE_DONE: the request does not exist. */
int database_get_friend_request_receiver(sqlite3 *db, sqlite3_int64 request_id,
                                         sqlite3_int64 *receiver_id);

/* SQLITE_ROW: owner_id is filled. SQLITE_DONE: the event does not exist. */
int database_get_event_owner(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 *owner_id);

/* SQLITE_ROW: the user has joined the event. SQLITE_DONE: the user has not. */
int database_is_participant(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id);

/* SQLITE_OK: invitation_id receives the new ID.
 * SQLITE_DONE: sender_id does not own the event, or the receiver is not a friend
 * or has already joined. SQLITE_CONSTRAINT_UNIQUE: an invitation is already pending. */
int database_create_invitation(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 sender_id,
                               sqlite3_int64 receiver_id, sqlite3_int64 *invitation_id);

/* status is "ACCEPTED" or "REJECTED"; accepting also adds the participant
 * and accepts that user's pending join request for the same event.
 * SQLITE_DONE: no pending invitation with this ID was sent to user_id. */
int database_respond_invitation(sqlite3 *db, sqlite3_int64 invitation_id,
                                sqlite3_int64 user_id, const char *status);

/* SQLITE_ROW: receiver_id is filled. SQLITE_DONE: the invitation does not exist. */
int database_get_invitation_receiver(sqlite3 *db, sqlite3_int64 invitation_id,
                                     sqlite3_int64 *receiver_id);

/* SQLITE_OK: request_id receives the new ID, or 0 if the event is PUBLIC and the
 * user has joined immediately. SQLITE_DONE: the event does not exist, or the user
 * owns it or has already joined. SQLITE_CONSTRAINT_UNIQUE: a request is already pending. */
int database_request_join(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                          sqlite3_int64 *request_id);

/* status is "ACCEPTED" or "REJECTED"; accepting also adds the participant
 * and accepts that user's pending invitation to the same event.
 * SQLITE_DONE: no pending request with this ID belongs to an event of owner_id. */
int database_respond_join_request(sqlite3 *db, sqlite3_int64 request_id,
                                  sqlite3_int64 owner_id, const char *status);

/* SQLITE_ROW: owner_id receives the event owner. SQLITE_DONE: the request does not exist. */
int database_get_join_request_owner(sqlite3 *db, sqlite3_int64 request_id,
                                    sqlite3_int64 *owner_id);

/* A NULL text keeps the old value. Changing visibility to PUBLIC also accepts
 * every pending join request of the event. SQLITE_OK: updated.
 * SQLITE_DONE: the event does not exist or user_id is not its owner. */
int database_update_event(sqlite3 *db, sqlite3_int64 event_id, sqlite3_int64 user_id,
                          const char *title, const char *start_at, const char *location,
                          const char *visibility, const char *description);

/* Shared by the database modules. */
extern pthread_mutex_t database_mutex;
int query_id(sqlite3 *db, const char *sql, sqlite3_int64 id, sqlite3_int64 *value);
int query_user_list(sqlite3 *db, const char *sql, sqlite3_int64 user_id, cJSON **items);

/* Both writes run inside the caller's transaction with database_mutex held. */
int update_request_status(sqlite3 *db, const char *sql, sqlite3_int64 request_id,
                          sqlite3_int64 user_id, const char *status);
int insert_from_id(sqlite3 *db, const char *sql, sqlite3_int64 id);

#endif
