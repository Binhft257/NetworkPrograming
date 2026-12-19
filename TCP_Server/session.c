#include "session.h"
#include "protocol.h"
#include "online.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

/**
 * @function write_log: Append one result without recording request data.
 * @param log_file: Server log opened in append mode.
 * @param session: Client address and current login state.
 * @param response: Validated request command, result code, and fixed message.
 * @return: No return value; a log error does not stop other clients.
 */
static void write_log(FILE *log_file, const Session *session,
                      const Response *response)
{
    char timestamp[20];
    char ip[INET_ADDRSTRLEN];
    struct tm local_time;
    time_t now = time(NULL);
    static int error_reported = 0;

    if (localtime_r(&now, &local_time) == NULL ||
        strftime(timestamp, sizeof(timestamp), "%d/%m/%Y %H:%M:%S", &local_time) == 0) {
        strcpy(timestamp, "00/00/0000 00:00:00");
    }
    if (inet_ntop(AF_INET, &session->address.sin_addr, ip, sizeof(ip)) == NULL) {
        strcpy(ip, "unknown");
    }
    /* Keep each log entry together when several Client threads finish at once. */
    pthread_mutex_lock(&log_mutex);
    int result = fprintf(log_file, "[%s]$%s:%u$%lld$%s$%d$%s\n",
                         timestamp, ip, (unsigned int)ntohs(session->address.sin_port),
                         (long long)session->user_id, response->request_command, response->code,
                         response->message);
    int flushed = fflush(log_file);
    if (result < 0 || flushed != 0) {
        if (error_reported == 0) {
            fprintf(stderr, "Cannot write server.log\n");
            error_reported = 1;
        }
        clearerr(log_file);
    }
    pthread_mutex_unlock(&log_mutex);
}

/**
 * @function session_init: Initialize the state of a newly accepted client.
 * @param session: Session to initialize.
 * @param socket_fd: Connected client socket.
 * @param address: Address returned by accept.
 * @return: No return value.
 */
void session_init(Session *session, int socket_fd,
                  const struct sockaddr_in *address)
{
    memset(session, 0, sizeof(*session));
    session->socket_fd = socket_fd;
    session->address = *address;
    session->user_id = -1;
    pthread_mutex_init(&session->send_mutex, NULL);
}

/**
 * @function session_receive: Read bytes from one Client socket.
 * @param session: Client with input space available.
 * @return: 0 on data, EOF, or an interrupted call; -1 on a socket error.
 */
int session_receive(Session *session)
{
    size_t available = sizeof(session->input) - session->input_length;
    if (available == 0 || session->read_closed != 0) {
        return 0;
    }
    ssize_t count = recv(session->socket_fd, session->input + session->input_length,
                         available, 0);
    if (count < 0) {
        /* EINTR: recv() was interrupted by a signal; retry on the next iteration. */
        if (errno == EINTR) {
            return 0;
        } else {
            return -1;
        }
    }
    if (count == 0) {
        session->read_closed = 1;
    } else {
        session->input_length += (size_t)count;
    }
    return 0;
}

/**
 * @function session_send: Send a complete message, handling partial sends.
 * @param session: Destination client.
 * @param message: Message bytes, including CRLF.
 * @param length: Number of bytes to send.
 * @return: 0 when sent, or -1 on a socket error.
 */
int session_send(Session *session, const char *message, size_t length)
{
    size_t sent = 0;
    int result = 0;
    /* A RESPONSE and a NOTIFICATION must not be mixed on the same socket. */
    pthread_mutex_lock(&session->send_mutex);
    while (sent < length) {
        ssize_t count = send(session->socket_fd, message + sent, length - sent, 0);
        /* EINTR: send() was interrupted by a signal; retry the unsent bytes. */
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            result = -1;
            break;
        }
        sent += (size_t)count;
    }
    pthread_mutex_unlock(&session->send_mutex);
    return result;
}

/**
 * @function session_process: Process complete frames and keep unfinished input.
 * @param session: Client whose input buffer may contain JSON messages.
 * @param log_file: Append log for the processing results.
 * @param db: Shared database connection for account and event commands.
 * @return: 0 on success, or -1 if a response cannot be prepared or sent.
 */
int session_process(Session *session, FILE *log_file, sqlite3 *db)
{
    size_t start = 0;
    for (size_t i = 0; i < session->input_length; ++i) {
        if (session->input[i] != '\n') {
            continue;
        }
        Response response = {0};
        strcpy(response.request_command, "-");
        size_t length = i - start;
        int result;

        if (session->discarding != 0) {
            result = protocol_reply(&response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
        } else if (length == 0 || session->input[i - 1] != '\r') {
            result = protocol_reply(&response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null");
        } else {
            result = protocol_process(session, db, session->input + start,
                                      length - 1, &response);
        }
        if (result < 0) {
            result = protocol_reply(&response, CODE_INTERNAL_ERROR,
                                    "INTERNAL_SERVER_ERROR", "null");
        }
        if (result < 0) {
            return -1;
        }
        write_log(log_file, session, &response);
        int sent = session_send(session, response.text, response.length);
        free(response.text);
        /* The RESPONSE goes first; then tell the other user, if there is one. */
        if (response.notify_event != NULL) {
            online_notify(db, response.notify_event, response.notify_id);
        }
        if (sent < 0) {
            return -1;
        }
        session->discarding = 0;
        start = i + 1;
    }
    session->input_length -= start;
    memmove(session->input, session->input + start, session->input_length);

    if (session->input_length == sizeof(session->input)) {
        session->input_length = 0;
        session->discarding = 1;
    }

    /* A half-closed client may still read an error for its unfinished frame. */
    if (session->read_closed != 0 &&
        (session->input_length > 0 || session->discarding != 0)) {
        Response response = {0};
        strcpy(response.request_command, "-");
        if (protocol_reply(&response, CODE_SYNTAX_ERROR, "SYNTAX_ERROR", "null") < 0) {
            return -1;
        }
        write_log(log_file, session, &response);
        int sent = session_send(session, response.text, response.length);
        free(response.text);
        if (sent < 0) {
            return -1;
        }
        session->input_length = 0;
        session->discarding = 0;
    }
    return 0;
}

/**
 * @function session_finished: Check whether EOF and remaining input are handled.
 * @param session: Client state to inspect.
 * @return: 1 when the socket can be closed, otherwise 0.
 */
int session_finished(const Session *session)
{
    if (session->read_closed == 0) {
        return 0;
    }
    if (session->input_length > 0) {
        return 0;
    }
    if (session->discarding != 0) {
        return 0;
    }
    return 1;
}
