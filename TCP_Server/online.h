#ifndef ONLINE_H
#define ONLINE_H

#include "session.h"

#include <sqlite3.h>

/* Log the session in as user_id and add it to the online list. */
void online_add(Session *session, sqlite3_int64 user_id);

/* Log the session out and take it off the online list. Safe to call twice. */
void online_remove(Session *session);

/* Send a NOTIFICATION about one row (id) to every session of the user it concerns. */
void online_notify(sqlite3 *db, const char *event, sqlite3_int64 id);

#endif
