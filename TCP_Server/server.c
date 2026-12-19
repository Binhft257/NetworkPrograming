#include "session.h"
#include "online.h"
#include "database/database.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define BACKLOG 4096
#define LOG_FILE "server.log"
#define DATABASE_FILE "database/events.db"

typedef struct Client {
    Session session;
    FILE *log_file;
    sqlite3 *db;
} Client;

/**
 * @function serve_client: Receive requests and send responses for one Client.
 * @param argument: Client state allocated by the accepting thread.
 * @return: NULL after closing the connection.
 */
static void *serve_client(void *argument)
{
    Client *client = argument;
    Session *session = &client->session;

    for (;;) {
        if (session_receive(session) < 0 ||
            session_process(session, client->log_file, client->db) < 0) {
            break;
        }

        if (session_finished(session) != 0) {
            break;
        }
    }

    /* Leave the online list first, so no one sends to a closed socket. */
    online_remove(session);
    close(session->socket_fd);
    pthread_mutex_destroy(&session->send_mutex);
    free(client);
    return NULL;
}

/**
 * @function open_listener: Bind an IPv4 TCP socket and start listening.
 * @param port: Local port in host byte order.
 * @return: Listening socket, or -1 on error.
 */
static int open_listener(int port)
{
    struct sockaddr_in address = {0};
    int reuse = 1;
    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) {
        return -1;
    }
    if (setsockopt(socket_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        close(socket_fd);
        return -1;
    }
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(socket_fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(socket_fd, BACKLOG) < 0) {
        close(socket_fd);
        return -1;
    }
    return socket_fd;
}

/**
 * @function main: Accept Clients and create one detached thread for each.
 * @param argc: Number of command-line arguments.
 * @param argv: Program name and port number.
 * @return: EXIT_FAILURE on a startup or listening socket error.
 */
int main(int argc, char *argv[])
{
    if (argc != 2 || argv[1][0] == '\0') {
        fprintf(stderr, "Usage: %s Port_Number\n", argv[0]);
        return EXIT_FAILURE;
    }
    for (const char *p = argv[1]; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            fprintf(stderr, "Invalid port\n");
            return EXIT_FAILURE;
        }
    }
    char *end;
    /* Clear any old error before converting the port. */
    errno = 0;
    unsigned long port = strtoul(argv[1], &end, 10);
    if (errno != 0 || *end != '\0' || port == 0 || port > 65535) {
        fprintf(stderr, "Invalid port\n");
        return EXIT_FAILURE;
    }
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("signal");
        return EXIT_FAILURE;
    }

    /* Allow many open sockets when the operating system permits it. */
    struct rlimit limit;
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < limit.rlim_max) {
        limit.rlim_cur = limit.rlim_max;
        if (setrlimit(RLIMIT_NOFILE, &limit) < 0) {
            perror("setrlimit");
        }
    }

    if (sodium_init() < 0) {
        fprintf(stderr, "Cannot initialize password hashing\n");
        return EXIT_FAILURE;
    }

    sqlite3 *db = database_open(DATABASE_FILE);
    if (db == NULL) {
        return EXIT_FAILURE;
    }
    printf("Database ready: %s\n", DATABASE_FILE);
    fflush(stdout);

    FILE *log_file = fopen(LOG_FILE, "a");
    if (log_file == NULL) {
        perror(LOG_FILE);
        sqlite3_close(db);
        return EXIT_FAILURE;
    }
    int listen_fd = open_listener(port);
    if (listen_fd < 0) {
        perror("server startup");
        fclose(log_file);
        sqlite3_close(db);
        return EXIT_FAILURE;
    }

    pthread_attr_t thread_attributes;
    if (pthread_attr_init(&thread_attributes) != 0 ||
        pthread_attr_setdetachstate(&thread_attributes, PTHREAD_CREATE_DETACHED) != 0) {
        fprintf(stderr, "Cannot set thread attributes\n");
        close(listen_fd);
        fclose(log_file);
        sqlite3_close(db);
        return EXIT_FAILURE;
    }

    for (;;) {
        struct sockaddr_in address;
        socklen_t address_length = sizeof(address);
        int client_fd = accept(listen_fd, (struct sockaddr *)&address, &address_length);
        if (client_fd < 0) {
            int error = errno;
            /* EINTR: interrupted by a signal; ECONNABORTED: pending connection aborted. */
            if (error == EINTR || error == ECONNABORTED) {
                continue;
            }
            /* EMFILE: process FD limit reached; ENFILE: system open-file limit reached. */
            if (error == EMFILE || error == ENFILE) {
                /* Wait before retrying when no file descriptors are available. */
                sleep(1);
                continue;
            }
            errno = error;
            perror("accept");
            /* EBADF: invalid FD; EINVAL: socket not listening or invalid arguments. */
            if (error == EBADF || error == EINVAL) {
                break;
            }
            continue;
        }

        /* A client that stops reading must not block other threads forever. */
        struct timeval send_timeout = {5, 0};
        setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));

        Client *client = malloc(sizeof(*client));
        if (client == NULL) {
            close(client_fd);
            continue;
        }
        session_init(&client->session, client_fd, &address);
        int result = pthread_mutex_init(&client->session.send_mutex, NULL);
        if (result != 0) {
            fprintf(stderr, "pthread_mutex_init: %s\n", strerror(result));
            close(client_fd);
            free(client);
            continue;
        }
        client->log_file = log_file;
        client->db = db;

        pthread_t thread;
        result = pthread_create(&thread, &thread_attributes, serve_client, client);
        if (result != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(result));
            pthread_mutex_destroy(&client->session.send_mutex);
            close(client_fd);
            free(client);
        }
    }

    pthread_attr_destroy(&thread_attributes);
    close(listen_fd);
    /* Detached workers may still use db and log_file; process exit closes them. */
    return EXIT_FAILURE;
}
