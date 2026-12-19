#include "cJSON.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Read a whole line; field validation is done by the server. */
static int read_input(const char *prompt, char **input, size_t *capacity)
{
    printf("%s", prompt);
    fflush(stdout);
    if (getline(input, capacity, stdin) < 0) {
        return -1;
    }
    (*input)[strcspn(*input, "\r\n")] = '\0';
    return 0;
}

/* Read one string field; the server checks its value. */
static int read_field(cJSON *data, const char *name, const char *prompt,
                       char **input, size_t *capacity)
{
    if (read_input(prompt, input, capacity) < 0) {
        return -1;
    }
    if (cJSON_AddStringToObject(data, name, *input) == NULL) {
        return -1;
    }
    return 0;
}

/* Read an optional string field; Enter leaves it out of the request. */
static int read_optional_field(cJSON *data, const char *name, const char *prompt,
                               char **input, size_t *capacity)
{
    if (read_input(prompt, input, capacity) < 0) {
        return -1;
    }
    if ((*input)[0] != '\0' && cJSON_AddStringToObject(data, name, *input) == NULL) {
        return -1;
    }
    return 0;
}

/* Read an integer ID; ask again until the input is an integer. */
static int read_id_field(cJSON *data, const char *name, const char *prompt,
                         char **input, size_t *capacity)
{
    for (;;) {
        if (read_input(prompt, input, capacity) < 0) {
            return -1;
        }
        char *end;
        errno = 0;
        long long id = strtoll(*input, &end, 10);
        if (errno != 0 || end == *input || *end != '\0') {
            fprintf(stderr, "%s must be an integer\n", name);
            continue;
        }
        char id_json[32];
        snprintf(id_json, sizeof(id_json), "%lld", id);
        return cJSON_AddRawToObject(data, name, id_json) == NULL ? -1 : 0;
    }
}

static int send_all(int socket_fd, const char *text)
{
    size_t length = strlen(text);
    size_t sent = 0;
    while (sent < length) {
        ssize_t count = send(socket_fd, text + sent, length - sent, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return -1;
        }
        sent += (size_t)count;
    }
    return 0;
}

/* Read one line from the server without CRLF. Returns NULL when the server closes. */
static char *receive_line(int socket_fd)
{
    size_t length = 0;
    size_t capacity = 256;
    char *line = malloc(capacity);
    char ch;
    while (line != NULL && recv(socket_fd, &ch, 1, 0) == 1) {
        if (ch == '\n') {
            line[length] = '\0';
            return line;
        }
        if (ch == '\r') {
            continue;
        }
        if (length + 1 == capacity) {
            capacity *= 2;
            char *bigger = realloc(line, capacity);
            if (bigger == NULL) {
                break;
            }
            line = bigger;
        }
        line[length++] = ch;
    }
    free(line);
    return NULL;
}

/* The server always writes "type" first, so the start of the line is enough. */
static int is_notification(const char *line)
{
    return strncmp(line, "{\"type\":\"NOTIFICATION\"", 22) == 0;
}

/* Print lines until the RESPONSE; notifications may arrive before it. */
static int print_response(int socket_fd)
{
    for (;;) {
        char *line = receive_line(socket_fd);
        if (line == NULL) {
            return -1;
        }
        int notification = is_notification(line);
        printf("%s%s\n", notification ? "[NOTIFICATION] " : "", line);
        free(line);
        if (notification == 0) {
            return 0;
        }
    }
}

/* Wait for the next command, and print notifications that arrive meanwhile. */
static int wait_for_command(int socket_fd)
{
    struct pollfd watched[2] = {
        {STDIN_FILENO, POLLIN, 0},
        {socket_fd, POLLIN, 0},
    };
    for (;;) {
        if (poll(watched, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (watched[0].revents != 0) {
            return 0;                      /* the user typed something */
        }
        if (watched[1].revents != 0) {
            char *line = receive_line(socket_fd);
            if (line == NULL) {
                return -1;                 /* the server closed the connection */
            }
            printf("\n[NOTIFICATION] %s\nCommand> ", line);
            fflush(stdout);
            free(line);
        }
    }
}

/* Type account or event commands and print the server response. */
int main(int argc, char *argv[])
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s IPv4 port\n", argv[0]);
        return EXIT_FAILURE;
    }
    char *end;
    long port = strtol(argv[2], &end, 10);
    if (argv[2][0] < '0' || argv[2][0] > '9' || *end != '\0' || port < 1 || port > 65535) {
        fprintf(stderr, "Invalid port (expected 1-65535)\n");
        return EXIT_FAILURE;
    }

    signal(SIGPIPE, SIG_IGN);
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, argv[1], &server.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 address\n");
        return EXIT_FAILURE;
    }

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }
    if (connect(socket_fd, (struct sockaddr *)&server, sizeof(server)) < 0) {
        perror("connect");
        close(socket_fd);
        return EXIT_FAILURE;
    }

    char *input = NULL;
    size_t capacity = 0;
    for (;;) {
        printf("Command> ");
        fflush(stdout);
        if (wait_for_command(socket_fd) < 0 || read_input("", &input, &capacity) < 0) {
            break;
        }
        if (input[0] == '\0') {
            break;
        }

        /* cJSON escapes quotes and backslashes in the typed fields. */
        cJSON *request = cJSON_CreateObject();
        cJSON *data = cJSON_AddObjectToObject(request, "data");
        if (data == NULL || cJSON_AddStringToObject(request, "command", input) == NULL) {
            cJSON_Delete(request);
            break;
        }
        if (strcmp(input, "REGISTER") == 0 || strcmp(input, "LOGIN") == 0) {
            if (read_input("Username> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
            if (cJSON_AddStringToObject(data, "username", input) == NULL) {
                cJSON_Delete(request);
                break;
            }

            if (read_input("Password> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
            if (cJSON_AddStringToObject(data, "password", input) == NULL) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "CHANGE_PASSWORD") == 0) {
            if (read_field(data, "oldPassword", "Current password> ", &input, &capacity) < 0 ||
                read_field(data, "newPassword", "New password> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "CREATE_EVENT") == 0) {
            if (read_field(data, "title", "Title> ", &input, &capacity) < 0 ||
                read_field(data, "startAt", "StartAt (YYYY-MM-DDTHH:MM:SS+HH:MM)> ",
                           &input, &capacity) < 0 ||
                read_field(data, "location", "Location> ", &input, &capacity) < 0 ||
                read_field(data, "visibility", "Visibility (PUBLIC/PRIVATE)> ",
                           &input, &capacity) < 0 ||
                read_field(data, "description", "Description (optional)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "LIST_EVENTS") == 0) {
            if (read_input("Visibility (PUBLIC/PRIVATE, Enter for all)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
            if (input[0] != '\0' &&
                cJSON_AddStringToObject(data, "visibility", input) == NULL) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "GET_EVENT") == 0 || strcmp(input, "DELETE_EVENT") == 0) {
            if (read_input("EventId> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
            char *end;
            errno = 0;
            long long event_id = strtoll(input, &end, 10);
            if (errno != 0 || end == input || *end != '\0') {
                fprintf(stderr, "EventId must be an integer\n");
                cJSON_Delete(request);
                continue;
            }
            char id_json[32];
            snprintf(id_json, sizeof(id_json), "%lld", event_id);
            if (cJSON_AddRawToObject(data, "eventId", id_json) == NULL) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "UPDATE_EVENT") == 0) {
            if (read_id_field(data, "eventId", "EventId> ", &input, &capacity) < 0 ||
                read_optional_field(data, "title", "New title (Enter to keep)> ",
                                    &input, &capacity) < 0 ||
                read_optional_field(data, "startAt", "New startAt (Enter to keep)> ",
                                    &input, &capacity) < 0 ||
                read_optional_field(data, "location", "New location (Enter to keep)> ",
                                    &input, &capacity) < 0 ||
                read_optional_field(data, "visibility", "New visibility (Enter to keep)> ",
                                    &input, &capacity) < 0 ||
                read_optional_field(data, "description", "New description (Enter to keep)> ",
                                    &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "SEND_FRIEND_REQUEST") == 0) {
            if (read_field(data, "username", "Friend username> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "RESPOND_FRIEND_REQUEST") == 0) {
            if (read_id_field(data, "friendRequestId", "FriendRequestId> ",
                              &input, &capacity) < 0 ||
                read_field(data, "decision", "Decision (ACCEPT/REJECT)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "INVITE_TO_EVENT") == 0) {
            if (read_id_field(data, "eventId", "EventId> ", &input, &capacity) < 0 ||
                read_id_field(data, "friendId", "FriendId> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "RESPOND_EVENT_INVITE") == 0) {
            if (read_id_field(data, "invitationId", "InvitationId> ", &input, &capacity) < 0 ||
                read_field(data, "decision", "Decision (ACCEPT/REJECT)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "REQUEST_JOIN_EVENT") == 0) {
            if (read_id_field(data, "eventId", "EventId> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "RESPOND_JOIN_REQUEST") == 0) {
            if (read_id_field(data, "joinRequestId", "JoinRequestId> ", &input, &capacity) < 0 ||
                read_field(data, "decision", "Decision (ACCEPT/REJECT)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "GET_PENDING") == 0) {
            if (read_field(data, "type", "Type (FRIEND/EVENT_INVITE/JOIN_REQUEST)> ",
                           &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        } else if (strcmp(input, "REMOVE_FRIEND") == 0) {
            if (read_id_field(data, "friendId", "FriendId> ", &input, &capacity) < 0) {
                cJSON_Delete(request);
                break;
            }
        }

        char *text = cJSON_PrintUnformatted(request);
        cJSON_Delete(request);
        if (text == NULL) {
            break;
        }
        int result = send_all(socket_fd, text);
        free(text);
        if (result < 0 || send_all(socket_fd, "\r\n") < 0) {
            fprintf(stderr, "Cannot send request\n");
            break;
        }
        if (print_response(socket_fd) < 0) {
            fprintf(stderr, "Server closed the connection\n");
            break;
        }
    }
    free(input);
    close(socket_fd);
    return 0;
}
