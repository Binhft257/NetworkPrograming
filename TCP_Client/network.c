#include "network.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define REQUEST_CAPACITY 4096

struct Network {
    int socket_fd;
    gboolean connected;
    gboolean connecting;
    guint read_source;
    guint write_source;
    guint connect_timeout;
    guint generation;             /* Changes when callbacks replace the connection. */
    GString *input;
    GString *output;
    size_t sent;
    char *pending_command;
    NetworkStateHandler state_handler;
    NetworkMessageHandler message_handler;
    void *user_data;
};

static gboolean on_readable(gint fd, GIOCondition condition, gpointer user_data);
static gboolean on_writable(gint fd, GIOCondition condition, gpointer user_data);

static void remove_source(guint *source)
{
    if (*source != 0) {
        guint id = *source;
        *source = 0;
        g_source_remove(id);
    }
}

static void report_state(Network *network, const char *message)
{
    if (network->state_handler != NULL) {
        network->state_handler(network, network->connected, message, network->user_data);
    }
}

static void reset_connection(Network *network)
{
    ++network->generation;
    remove_source(&network->read_source);
    remove_source(&network->write_source);
    remove_source(&network->connect_timeout);
    if (network->socket_fd >= 0) {
        close(network->socket_fd);
        network->socket_fd = -1;
    }
    network->connected = FALSE;
    network->connecting = FALSE;
    g_string_truncate(network->input, 0);
    g_string_truncate(network->output, 0);
    network->sent = 0;
    g_clear_pointer(&network->pending_command, g_free);
}

static void connection_error(Network *network, const char *message)
{
    reset_connection(network);
    report_state(network, message);
}

static void watch_writable(Network *network)
{
    if (network->write_source == 0) {
        network->write_source = g_unix_fd_add(network->socket_fd,
            G_IO_OUT | G_IO_ERR | G_IO_HUP | G_IO_NVAL, on_writable, network);
    }
}

static void connected(Network *network)
{
    remove_source(&network->connect_timeout);
    network->connecting = FALSE;
    network->connected = TRUE;
    network->read_source = g_unix_fd_add(network->socket_fd,
        G_IO_IN | G_IO_ERR | G_IO_HUP | G_IO_NVAL, on_readable, network);
    report_state(network, "Connected to the server.");
}

/* Nonblocking send may stop halfway; the writable watch resumes it later. */
static gboolean flush_output(Network *network)
{
    while (network->sent < network->output->len) {
        ssize_t count = send(network->socket_fd,
            network->output->str + network->sent,
            network->output->len - network->sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return TRUE;
        }
        if (count <= 0) {
            connection_error(network, "Could not send the request. Connection closed.");
            return FALSE;
        }
        network->sent += (size_t)count;
    }
    g_string_truncate(network->output, 0);
    network->sent = 0;
    return TRUE;
}

static gboolean on_writable(gint fd, GIOCondition condition, gpointer user_data)
{
    Network *network = user_data;
    guint generation = network->generation;
    /* This watch runs once. Add another only if there are still bytes to send. */
    network->write_source = 0;
    if (network->connecting) {
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error != 0 ||
            (condition & G_IO_NVAL) != 0) {
            connection_error(network, "Could not connect. Check the IP address, port and server.");
            return G_SOURCE_REMOVE;
        }
        connected(network);
    }
    if (generation != network->generation) {
        return G_SOURCE_REMOVE;
    }

    if (!network->connected) {
        return G_SOURCE_REMOVE;
    }

    if (!flush_output(network)) {
        return G_SOURCE_REMOVE;
    }

    if (network->output->len > 0) {
        watch_writable(network);
    }
    return G_SOURCE_REMOVE;
}

/* A message callback may reconnect, so the caller checks generation afterward. */
static gboolean dispatch_message(Network *network, cJSON *message)
{
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(message, "type");
    if (cJSON_IsObject(message) == 0 || cJSON_IsString(type) == 0) {
        connection_error(network, "Invalid server response format.");
        return FALSE;
    }
    if (strcmp(type->valuestring, "NOTIFICATION") == 0) {
        if (network->message_handler != NULL) {
            network->message_handler(network, NULL, message, network->user_data);
        }
    } else if (strcmp(type->valuestring, "RESPONSE") == 0 &&
               network->pending_command != NULL) {
        char *command = network->pending_command;
        network->pending_command = NULL;
        if (network->message_handler != NULL) {
            network->message_handler(network, command, message, network->user_data);
        }
        g_free(command);
    } else {
        connection_error(network, "The response did not match the pending request.");
        return FALSE;
    }
    return TRUE;
}

static gboolean process_input(Network *network)
{
    guint generation = network->generation;
    char *newline;
    while ((newline = memchr(network->input->str, '\n', network->input->len)) != NULL) {
        size_t length = (size_t)(newline - network->input->str);
        if (length == 0 || network->input->str[length - 1] != '\r') {
            connection_error(network, "The server message is missing its CRLF terminator.");
            return FALSE;
        }
        const char *end = NULL;
        cJSON *message = cJSON_ParseWithLengthOpts(network->input->str, length - 1, &end, 0);
        const char *limit = network->input->str + length - 1;
        while (end != NULL && end < limit && g_ascii_isspace(*end)) {
            ++end;
        }
        gboolean valid = message != NULL && end == limit;
        /* Erase before callbacks: a response handler may send its next request. */
        g_string_erase(network->input, 0, (gssize)length + 1);
        if (!valid) {
            cJSON_Delete(message);
            connection_error(network, "The server returned invalid JSON.");
            return FALSE;
        }
        gboolean handled = dispatch_message(network, message);
        cJSON_Delete(message);
        if (!handled || generation != network->generation) {
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean on_readable(gint fd, GIOCondition condition, gpointer user_data)
{
    Network *network = user_data;
    char buffer[4096];
    /* Drain readable data before handling HUP, which may arrive with the last response. */
    for (;;) {
        ssize_t count = recv(fd, buffer, sizeof(buffer), 0);
        if (count > 0) {
            g_string_append_len(network->input, buffer, count);
            if (!process_input(network)) {
                return G_SOURCE_REMOVE;
            }
        } else if (count < 0 && errno == EINTR) {
            continue;
        } else if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if ((condition & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) == 0) {
                return G_SOURCE_CONTINUE;
            }
            break;
        } else {
            break;
        }
    }
    connection_error(network, network->input->len == 0 ?
        "The server closed the connection." : "The connection closed before the full response arrived.");
    return G_SOURCE_REMOVE;
}

static gboolean on_connect_timeout(gpointer user_data)
{
    Network *network = user_data;
    network->connect_timeout = 0;
    connection_error(network, "Connection timed out after 10 seconds. Check the IP address, port and server.");
    return G_SOURCE_REMOVE;
}

Network *network_new(NetworkStateHandler state_handler,
                     NetworkMessageHandler message_handler, void *user_data)
{
    Network *network = g_new0(Network, 1);
    network->socket_fd = -1;
    network->input = g_string_new(NULL);
    network->output = g_string_new(NULL);
    network->state_handler = state_handler;
    network->message_handler = message_handler;
    network->user_data = user_data;
    return network;
}

void network_free(Network *network)
{
    reset_connection(network);
    g_string_free(network->input, TRUE);
    g_string_free(network->output, TRUE);
    g_free(network);
}

void network_connect(Network *network, const char *ipv4, int port)
{
    reset_connection(network);
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    if (port < 1 || port > 65535 || inet_pton(AF_INET, ipv4, &address.sin_addr) != 1) {
        report_state(network, "Invalid IPv4 address or port.");
        return;
    }
    address.sin_port = htons((unsigned short)port);
    network->socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    int flags = network->socket_fd < 0 ? -1 : fcntl(network->socket_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(network->socket_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        connection_error(network, "Could not create the TCP socket.");
        return;
    }
    network->connecting = TRUE;
    guint generation = network->generation;
    report_state(network, "Connecting to the server...");
    if (generation != network->generation) {
        return;
    }
    int result = connect(network->socket_fd, (struct sockaddr *)&address, sizeof(address));
    if (result == 0) {
        connected(network);
    } else if (errno == EINPROGRESS) {
        watch_writable(network);
        network->connect_timeout = g_timeout_add_seconds(10, on_connect_timeout, network);
    } else {
        connection_error(network, "Could not connect. Check the IP address, port and server.");
    }
}

void network_disconnect(Network *network)
{
    reset_connection(network);
    report_state(network, "Disconnected from the server.");
}

gboolean network_is_connected(const Network *network)
{
    return network->connected;
}

gboolean network_is_busy(const Network *network)
{
    return network->connecting || network->pending_command != NULL;
}

gboolean network_send(Network *network, const char *command, const cJSON *data)
{
    if (!network->connected || network_is_busy(network)) {
        report_state(network, network->connected ?
            "Waiting for the server to respond." : "Not connected to the server.");
        return FALSE;
    }
    cJSON *request = cJSON_CreateObject();
    cJSON *data_copy = cJSON_Duplicate(data, 1);
    if (request == NULL || data_copy == NULL ||
        cJSON_AddStringToObject(request, "command", command) == NULL ||
        cJSON_AddItemToObject(request, "data", data_copy) == 0) {
        cJSON_Delete(data_copy);
        cJSON_Delete(request);
        report_state(network, "Could not create the request.");
        return FALSE;
    }
    char *text = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    if (text == NULL) {
        report_state(network, "Could not create the request.");
        return FALSE;
    }
    if (strlen(text) + 2 > REQUEST_CAPACITY) {
        free(text);
        report_state(network, "Request exceeds 4096 bytes. Shorten your input.");
        return FALSE;
    }
    network->pending_command = g_strdup(command);
    g_string_assign(network->output, text);
    g_string_append(network->output, "\r\n");
    free(text);
    if (!flush_output(network)) {
        return FALSE;
    }
    if (network->output->len > 0) {
        watch_writable(network);
    }
    return TRUE;
}
