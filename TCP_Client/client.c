#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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

/* Type PING, send it to the server, and print the response. */
int main(int argc, char *argv[])
{
    (void)argc;
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)atoi(argv[2]));
    inet_pton(AF_INET, argv[1], &server.sin_addr);

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    connect(socket_fd, (struct sockaddr *)&server, sizeof(server));

    char command[64];
    while (1) {
        printf("Command> ");
        fflush(stdout);
        if (fgets(command, sizeof(command), stdin) == NULL) {
            break;
        }
        command[strcspn(command, "\n")] = '\0';
        if (command[0] == '\0') {
            break;
        }

        char request[128];
        snprintf(request, sizeof(request),
                 "{\"command\":\"%s\",\"data\":{}}\r\n", command);
        send(socket_fd, request, strlen(request), 0);
        print_response(socket_fd);
    }
    close(socket_fd);
    return 0;
}
