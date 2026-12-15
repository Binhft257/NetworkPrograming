#ifndef CLIENT_NETWORK_H
#define CLIENT_NETWORK_H

#include <glib.h>
#include "cJSON.h"

typedef struct Network Network;

typedef void (*NetworkStateHandler)(Network *network, gboolean connected,
                                    const char *message, void *user_data);
typedef void (*NetworkMessageHandler)(Network *network, const char *command,
                                      const cJSON *message, void *user_data);

Network *network_new(NetworkStateHandler state_handler,
                     NetworkMessageHandler message_handler, void *user_data);
/* Free after gtk_main() returns, never inside a network callback. */
void network_free(Network *network);
void network_connect(Network *network, const char *ipv4, int port);
void network_disconnect(Network *network);
gboolean network_is_connected(const Network *network);
gboolean network_is_busy(const Network *network);
/* Borrows data until return; only one request may wait for a response. */
gboolean network_send(Network *network, const char *command, const cJSON *data);

/* Message callbacks borrow their JSON until return. command is NULL for a
 * NOTIFICATION, or the original request command for a RESPONSE. All callbacks
 * run in the GTK main loop and may send, disconnect, or reconnect. */

#endif
