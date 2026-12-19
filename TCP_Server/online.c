#include "online.h"
#include "database/database.h"
#include "cJSON.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

/* Sessions that are logged in, linked by next_online. session_mutex guards the
 * list and every user_id change, so a session is never freed while in use here. */
static pthread_mutex_t session_mutex = PTHREAD_MUTEX_INITIALIZER;
static Session *online_sessions = NULL;

void online_add(Session *session, sqlite3_int64 user_id)
{
    pthread_mutex_lock(&session_mutex);
    session->user_id = user_id;
    session->next_online = online_sessions;
    online_sessions = session;
    pthread_mutex_unlock(&session_mutex);
}

void online_remove(Session *session)
{
    pthread_mutex_lock(&session_mutex);
    Session *previous = NULL;
    Session *current = online_sessions;
    while (current != NULL && current != session) {
        previous = current;
        current = current->next_online;
    }
    if (current != NULL) {
        if (previous == NULL) {
            online_sessions = current->next_online;
        } else {
            previous->next_online = current->next_online;
        }
    }
    session->next_online = NULL;
    session->user_id = -1;
    pthread_mutex_unlock(&session_mutex);
}

void online_notify(sqlite3 *db, const char *event, sqlite3_int64 id)
{
    sqlite3_int64 recipient_id;
    cJSON *data = NULL;
    if (database_get_notification(db, event, id, &recipient_id, &data) != SQLITE_ROW) {
        return;
    }
    char *data_json = cJSON_PrintUnformatted(data);
    cJSON_Delete(data);
    if (data_json == NULL) {
        return;
    }

    const char *format = "{\"type\":\"NOTIFICATION\",\"event\":\"%s\",\"data\":%s}\r\n";
    int count = snprintf(NULL, 0, format, event, data_json);
    char *text = count < 0 ? NULL : malloc((size_t)count + 1);
    if (text == NULL) {
        free(data_json);
        return;
    }
    snprintf(text, (size_t)count + 1, format, event, data_json);
    free(data_json);

    pthread_mutex_lock(&session_mutex);
    for (Session *session = online_sessions; session != NULL; session = session->next_online) {
        if (session->user_id == recipient_id &&
            session_send(session, text, (size_t)count) < 0) {
            /* The client stopped reading; its own thread will see the error and clean up. */
            shutdown(session->socket_fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&session_mutex);
    free(text);
}
