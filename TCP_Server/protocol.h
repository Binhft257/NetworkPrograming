#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "session.h"

#include <stddef.h>
#include <sqlite3.h>

#define COMMAND_CAPACITY 64

/* General */
#define CODE_OK 200
#define CODE_SYNTAX_ERROR 400
#define CODE_INTERNAL_ERROR 500

/* Authentication */
#define CODE_NOT_LOGGED_IN 411
#define CODE_INVALID_CREDENTIALS 412
#define CODE_ALREADY_LOGGED_IN 434

/* Permissions */
#define CODE_NOT_EVENT_OWNER 431
#define CODE_NOT_REQUEST_RECIPIENT 432
#define CODE_NOT_INVITEE 433

/* Missing resources */
#define CODE_EVENT_NOT_FOUND 441
#define CODE_USER_NOT_FOUND 442
#define CODE_FRIEND_REQUEST_NOT_FOUND 443
#define CODE_INVITATION_NOT_FOUND 444
#define CODE_JOIN_REQUEST_NOT_FOUND 445

/* Accounts */
#define CODE_USERNAME_ALREADY_EXISTS 490

/* Friendships */
#define CODE_ALREADY_FRIENDS 491
#define CODE_REQUEST_ALREADY_EXISTS 492
#define CODE_CANNOT_FRIEND_SELF 493
#define CODE_REQUEST_ALREADY_HANDLED 494
#define CODE_NOT_FRIENDS 495

/* Event participation */
#define CODE_ALREADY_INVITED 496
#define CODE_ALREADY_JOINED 497
#define CODE_INVITATION_ALREADY_HANDLED 498
#define CODE_JOIN_REQUEST_ALREADY_EXISTS 499

typedef struct Response {
    int code;
    char request_command[COMMAND_CAPACITY];
    const char *message;
    char *text;                       /* allocated by protocol_reply; caller frees */
    size_t length;
    const char *notify_event;         /* NOTIFICATION to send after the response, or NULL */
    sqlite3_int64 notify_id;          /* ID of the request, invitation or join request */
} Response;

int protocol_reply(Response *response, int code, const char *message,
                   const char *data_json);
int protocol_process(Session *session, sqlite3 *db, const char *request,
                     size_t length, Response *response);

#endif
