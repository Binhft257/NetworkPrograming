#ifndef APP_H
#define APP_H

#include <gtk/gtk.h>
#include <string.h>
#include "network.h"

enum { EVENTS, FRIENDS, PENDING, PAGE_COUNT };

typedef struct {
    Network *network;
    GtkWidget *window, *connection_inputs, *ip_entry, *port_spin, *connect_button;
    GtkWidget *auth_form, *username_entry, *password_entry, *account, *account_label;
    GtkWidget *notebook, *trees[PAGE_COUNT], *status_label, *notification, *count;
    GtkWidget *filter, *friend_name, *pending_type;
    GtkWidget *form_error, *dialog, *old_password, *new_password, *invitee;
    GtkWidget *title, *location, *calendar, *hour, *minute, *visibility, *description;
    cJSON *original;
    gint64 user_id, event_id, remove_id;
    gint64 notice_id;
    int notice_type;
    gboolean editing, inviting, refresh_needed, reset_filter;
} App;

GtkWidget *row(GtkWidget *parent);
GtkWidget *button(GtkWidget *box, const char *label, const char *name,
                  GCallback callback, App *app);
GtkWidget *field(GtkWidget *grid, int index, const char *label, GtkWidget *widget);
GtkWidget *form(App *app, const char *title, const char *action, GCallback callback);
GtkWidget *page(App *app, const char *title);
GtkListStore *list_store(App *app, int tab);
void make_list(App *app, int tab, GtkWidget *box, const char *heading);
void add_row(App *app, int tab, gint64 id, const char *text, const char *kind, gint64 selected);
gint64 selected_id(App *app, int tab);
const char *get_text(const cJSON *item, const char *key);
gint64 get_id(const cJSON *item, const char *key);
void status(App *app, const char *text);
gboolean send_request(App *app, const char *command, cJSON *data);
void refresh(App *app);
void on_refresh(GtkWidget *widget, App *app);

#endif
