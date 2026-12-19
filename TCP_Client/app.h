#ifndef APP_H
#define APP_H

#include <gtk/gtk.h>
#include "network.h"

typedef struct EventsView EventsView;
typedef struct FriendsView FriendsView;

/* One App belongs to one window and one TCP connection. */
typedef struct App {
    Network *network;
    GtkWidget *window;
    GtkWidget *stack;
    GtkWidget *notebook;
    GtkWidget *status_label;
    GtkWidget *account_label;
    GtkWidget *connection_inputs;
    GtkWidget *ip_entry;
    GtkWidget *port_spin;
    GtkWidget *connect_button;
    GtkWidget *auth_form;
    GtkWidget *username_entry;
    GtkWidget *password_entry;
    GtkWidget *change_password_button;
    GtkWidget *logout_button;
    GtkWidget *notification_view;
    EventsView *events;
    FriendsView *friends;
    gint64 user_id;                 /* -1 means not logged in */
} App;

void app_set_status(App *app, const char *message, gboolean error);
/* Borrows data; the caller deletes it after this call. */
gboolean app_send_request(App *app, const char *command, const cJSON *data);

#endif
