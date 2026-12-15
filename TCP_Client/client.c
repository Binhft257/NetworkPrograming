#include "cJSON.h"

#include <arpa/inet.h>
#include <errno.h>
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

/* Print one response line from the server. */
static void print_response(int socket_fd)
{
    char ch;
    while (recv(socket_fd, &ch, 1, 0) == 1) {
        if (ch != '\r') {
            putchar(ch);
        }
        if (ch == '\n') {
            break;
        }
    }
}

/* Type account or event commands and print the server response. */
int main(int argc, char *argv[])
{
    (void)argc;
    signal(SIGPIPE, SIG_IGN);
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)atoi(argv[2]));
    inet_pton(AF_INET, argv[1], &server.sin_addr);

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    connect(socket_fd, (struct sockaddr *)&server, sizeof(server));

    char *input = NULL;
    size_t capacity = 0;
    while (read_input("Command> ", &input, &capacity) == 0) {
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
        print_response(socket_fd);
    }
    free(input);
    close(socket_fd);
    return 0;
}
