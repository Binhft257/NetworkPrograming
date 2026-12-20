#include "app.h"
#include "events.h"
#include "friends.h"
#include <stdlib.h>

GtkWidget *row(GtkWidget *parent)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(parent), box, FALSE, FALSE, 0);
    return box;
}

GtkWidget *button(GtkWidget *box, const char *label, const char *name,
                  GCallback callback, App *app)
{
    GtkWidget *widget = gtk_button_new_with_label(label);
    gtk_widget_set_name(widget, name);
    g_signal_connect(widget, "clicked", callback, app);
    gtk_box_pack_start(GTK_BOX(box), widget, FALSE, FALSE, 0);
    return widget;
}

GtkWidget *field(GtkWidget *grid, int index, const char *label, GtkWidget *widget)
{
    GtkWidget *caption = gtk_label_new(label);
    gtk_widget_set_halign(caption, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), caption, 0, index, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), widget, 1, index, 1, 1);
    return widget;
}

static GtkWidget *new_grid(void)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    return grid;
}

static void close_form(GtkWidget *widget, App *app)
{
    (void)widget;
    cJSON_Delete(app->original);
    app->original = NULL;
    app->event_id = 0;
    app->dialog = NULL;
}

/* Dialogs stay in the GTK main loop so notifications can still arrive. */
GtkWidget *form(App *app, const char *title, const char *action, GCallback callback)
{
    app->dialog = gtk_dialog_new_with_buttons(title, GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Close", GTK_RESPONSE_CANCEL, NULL);
    if (action) {
        gtk_dialog_add_button(GTK_DIALOG(app->dialog), action, GTK_RESPONSE_ACCEPT);
    }
    g_signal_connect(app->dialog, "response", callback, app);
    g_signal_connect(app->dialog, "destroy", G_CALLBACK(close_form), app);
    GtkWidget *grid = new_grid();
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(app->dialog));
    gtk_container_add(GTK_CONTAINER(content), grid);
    app->form_error = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->form_error), "error");
    gtk_label_set_line_wrap(GTK_LABEL(app->form_error), TRUE);
    gtk_container_add(GTK_CONTAINER(content), app->form_error);
    return grid;
}

GtkWidget *page(App *app, const char *title)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook), box, gtk_label_new(title));
    return box;
}

GtkListStore *list_store(App *app, int tab)
{
    return GTK_LIST_STORE(gtk_tree_view_get_model(GTK_TREE_VIEW(app->trees[tab])));
}

void make_list(App *app, int tab, GtkWidget *box, const char *heading)
{
    GtkListStore *store = gtk_list_store_new(3, G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    g_object_unref(store);
    app->trees[tab] = tree;
    const char *titles[] = {"ID", heading, "Visibility"};
    for (int i = 0; i < (tab == EVENTS ? 3 : 2); i++) {
        GtkCellRenderer *cell = gtk_cell_renderer_text_new();
        GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(titles[i], cell, "text", i, NULL);
        if (i == 1) {
            gtk_tree_view_column_set_expand(col, TRUE);
            g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        }
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree), col);
    }
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), tree);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
}

void add_row(App *app, int tab, gint64 id, const char *text, const char *kind, gint64 selected)
{
    GtkTreeIter iter;
    GtkListStore *store = list_store(app, tab);
    gtk_list_store_insert_with_values(store, &iter, -1, 0, id, 1, text, 2, kind, -1);
    if (id == selected) {
        GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(store), &iter);
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(app->trees[tab]), path, NULL, FALSE);
        gtk_tree_path_free(path);
    }
}

gint64 selected_id(App *app, int tab)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->trees[tab]));
    GtkTreeIter iter;
    GtkTreeModel *model;
    gint64 id = 0;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gtk_tree_model_get(model, &iter, 0, &id, -1);
    }
    return id;
}

const char *get_text(const cJSON *item, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, key));
    return s ? s : "";
}

gint64 get_id(const cJSON *item, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(item, key);
    return cJSON_IsNumber(v) && v->valuedouble >= 1 && v->valuedouble < (double)G_MAXINT64
        ? (gint64)v->valuedouble : 0;
}

void status(App *app, const char *text)
{
    gtk_label_set_text(GTK_LABEL(app->status_label), text);
}

static void controls(App *app)
{
    gboolean connected = network_is_connected(app->network);
    gboolean busy = network_is_busy(app->network);
    gboolean logged = app->user_id > 0;
    gtk_widget_set_visible(app->connection_inputs, !logged);
    gtk_widget_set_sensitive(app->connection_inputs, !connected && !busy);
    gtk_button_set_label(GTK_BUTTON(app->connect_button), connected ? "Disconnect" :
                         busy ? "Cancel connection" : "Connect");
    gtk_widget_set_visible(app->auth_form, !logged);
    gtk_widget_set_sensitive(app->auth_form, connected && !busy);
    gtk_widget_set_visible(app->account, logged);
    gtk_widget_set_sensitive(app->account, !busy);
    gtk_widget_set_visible(app->notebook, logged);
    gtk_widget_set_sensitive(app->notebook, !busy);
    if (app->dialog) {
        gtk_dialog_set_response_sensitive(GTK_DIALOG(app->dialog), GTK_RESPONSE_ACCEPT, !busy);
    }
    gtk_widget_set_visible(app->notification, logged);
}

/* Takes ownership of data. Network keeps its own copy. */
gboolean send_request(App *app, const char *command, cJSON *data)
{
    gboolean sent = network_send(app->network, command, data);
    cJSON_Delete(data);
    controls(app);
    return sent;
}

void refresh(App *app)
{
    if (app->user_id <= 0) return;
    if (network_is_busy(app->network)) {
        app->refresh_needed = TRUE;
        return;
    }
    app->refresh_needed = FALSE;
    switch (gtk_notebook_get_current_page(GTK_NOTEBOOK(app->notebook))) {
    case EVENTS: load_events(app); break;
    case FRIENDS: send_request(app, "LIST_FRIENDS", cJSON_CreateObject()); break;
    case PENDING: load_pending(app); break;
    }
}

void on_refresh(GtkWidget *widget, App *app)
{
    (void)widget;
    if (!app->reset_filter && app->user_id > 0) status(app, "");
    refresh(app);
}

static void switch_tab(GtkNotebook *notebook, GtkWidget *child, guint index, App *app)
{
    (void)notebook;
    (void)child;
    (void)index;
    if (app->user_id > 0) status(app, "");
    refresh(app);
}

static void reset_account(App *app)
{
    app->user_id = -1;
    app->notice_id = 0;
    app->event_id = 0;
    app->reset_filter = FALSE;
    gtk_widget_set_tooltip_text(app->notification, NULL);
    app->editing = app->inviting = app->refresh_needed = FALSE;
    if (app->dialog) gtk_widget_destroy(app->dialog);
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    gtk_entry_set_text(GTK_ENTRY(app->friend_name), "");
    gtk_label_set_text(GTK_LABEL(app->notification), "");
    for (int i = 0; i < PAGE_COUNT; i++) gtk_list_store_clear(list_store(app, i));
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->filter), 0);
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->pending_type), 0);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(app->notebook), EVENTS);
}

static void on_network_state(Network *network, gboolean connected, const char *message, void *user)
{
    (void)network;
    App *app = user;
    if (!connected) reset_account(app);
    status(app, message);
    controls(app);
}

static const char *error_message(int code)
{
    switch (code) {
    case 400: return "Invalid request. Check your input.";
    case 411: return "Log in first.";
    case 412: return "Incorrect username or password.";
    case 434: return "You are already logged in. Log out first.";
    case 431: return "You do not own this event.";
    case 432: return "This friend request is for someone else.";
    case 433: return "This event invitation is for someone else.";
    case 441: return "Event not found. Refresh the list.";
    case 442: return "User not found.";
    case 443: return "Friend request not found. Refresh the list.";
    case 444: return "Event invitation not found. Refresh the list.";
    case 445: return "Join request not found. Refresh the list.";
    case 490: return "Username already taken. Choose another one.";
    case 491: return "You are already friends.";
    case 492: return "A friend request is already pending between you.";
    case 493: return "You cannot send yourself a friend request.";
    case 494: return "This request has already been handled. Refresh the list.";
    case 495: return "You are not friends.";
    case 496: return "This user already has a pending invitation.";
    case 497: return "The event owner and existing participants cannot join again.";
    case 498: return "This invitation has already been handled. Refresh the list.";
    case 499: return "Your request to join this event is still pending.";
    case 500: return "Server error. Please try again.";
    default:  return "The server could not process the request.";
    }
}

static void on_message(Network *network, const char *command, const cJSON *message, void *user)
{
    (void)network;
    App *app = user;
    if (!command) {
        notify_user(app, message);
        return;
    }
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(message, "data");
    int code = (int)get_id(message, "code");
    const char *result = get_text(message, "message");
    if (code != 200) {
        if (code == 411) reset_account(app);
        const char *reason = code == 412 && !strcmp(command, "CHANGE_PASSWORD")
            ? "Incorrect current password." : error_message(code);
        gchar *line = g_strdup_printf("%d %s  -  %s", code, result, reason);
        status(app, line);
        g_free(line);
    } else if (!strcmp(command, "LIST_EVENTS")) {
        show_events(app, data);
    } else if (!strcmp(command, "LIST_FRIENDS")) {
        show_friends(app, data);
        if (app->inviting) {
            status(app, "");
            show_invite(app);
        }
    } else if (!strcmp(command, "GET_PENDING")) {
        show_pending(app, data);
    } else if (!strcmp(command, "GET_EVENT")) {
        status(app, "");
        show_event(app, data);
    } else {
        gchar *line = g_strdup_printf("200 %s", result);
        status(app, line);
        g_free(line);
        if (!strcmp(command, "LOGIN")) {
            app->user_id = get_id(data, "userId");
            gtk_label_set_text(GTK_LABEL(app->account_label),
                               gtk_entry_get_text(GTK_ENTRY(app->username_entry)));
            gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
            refresh(app);
        } else if (!strcmp(command, "REGISTER")) {
            gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
            status(app, "200 USER_CREATED  -  Enter your password again to log in.");
        } else if (!strcmp(command, "LOGOUT")) {
            reset_account(app);
        } else if (!strcmp(command, "SEND_FRIEND_REQUEST")) {
            gtk_entry_set_text(GTK_ENTRY(app->friend_name), "");
        } else if (!strcmp(command, "CREATE_EVENT") || !strcmp(command, "UPDATE_EVENT") ||
                   !strcmp(command, "DELETE_EVENT") || !strcmp(command, "REMOVE_FRIEND") ||
                   g_str_has_prefix(command, "RESPOND_")) {
            if (!strcmp(command, "CREATE_EVENT")) {
                app->event_id = get_id(data, "eventId");
            }
            if (app->reset_filter) {
                gtk_combo_box_set_active(GTK_COMBO_BOX(app->filter), 0);
            } else {
                refresh(app);
            }
        }
    }
    app->reset_filter = FALSE;
    app->inviting = app->editing = FALSE;
    if (app->refresh_needed) refresh(app);
    controls(app);
}

static void on_auth(GtkWidget *button, App *app)
{
    const char *name = gtk_entry_get_text(GTK_ENTRY(app->username_entry));
    const char *pass = gtk_entry_get_text(GTK_ENTRY(app->password_entry));
    if (!name[strspn(name, " \t\r\n")] || !*pass) {
        status(app, "Enter your username and password.");
        return;
    }
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "username", name);
    cJSON_AddStringToObject(data, "password", pass);
    send_request(app, gtk_widget_get_name(button), data);
}

static void save_password(GtkWidget *dialog, int choice, App *app)
{
    if (choice == GTK_RESPONSE_ACCEPT) {
        const char *old = gtk_entry_get_text(GTK_ENTRY(app->old_password));
        const char *next = gtk_entry_get_text(GTK_ENTRY(app->new_password));
        if (!*old || !*next) {
            gtk_label_set_text(GTK_LABEL(app->form_error), "Enter both your current and new passwords.");
            gtk_widget_grab_focus(*old ? app->new_password : app->old_password);
            return;
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "oldPassword", old);
        cJSON_AddStringToObject(data, "newPassword", next);
        send_request(app, "CHANGE_PASSWORD", data);
    }
    if (app->dialog) gtk_widget_destroy(dialog);
}

static void account_action(GtkWidget *widget, App *app)
{
    if (!strcmp(gtk_widget_get_name(widget), "LOGOUT")) {
        send_request(app, "LOGOUT", cJSON_CreateObject());
        return;
    }
    GtkWidget *grid = form(app, "Change password", "Save", G_CALLBACK(save_password));
    app->old_password = field(grid, 0, "Current password", gtk_entry_new());
    app->new_password = field(grid, 1, "New password", gtk_entry_new());
    gtk_entry_set_visibility(GTK_ENTRY(app->old_password), FALSE);
    gtk_entry_set_visibility(GTK_ENTRY(app->new_password), FALSE);
    gtk_widget_show_all(app->dialog);
}

static void on_connect_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    if (network_is_connected(app->network) || network_is_busy(app->network)) {
        network_disconnect(app->network);
    } else {
        network_connect(app->network, gtk_entry_get_text(GTK_ENTRY(app->ip_entry)),
                        gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->port_spin)));
    }
}

static void build_window(App *app)
{
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app->window), "Event Manager");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 640, 460);
    g_signal_connect(app->window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(root), 12);
    gtk_container_add(GTK_CONTAINER(app->window), root);

    GtkWidget *top = row(root);
    app->connection_inputs = row(top);
    app->ip_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(app->ip_entry), 14);
    gtk_entry_set_text(GTK_ENTRY(app->ip_entry), "127.0.0.1");
    app->port_spin = gtk_spin_button_new_with_range(1, 65535, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->port_spin), 5500);
    gtk_container_add(GTK_CONTAINER(app->connection_inputs), app->ip_entry);
    gtk_container_add(GTK_CONTAINER(app->connection_inputs), app->port_spin);
    app->connect_button = button(top, "Connect", "connect", G_CALLBACK(on_connect_clicked), app);
    app->account = row(top);
    app->account_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->account_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(app->account_label), 14);
    gtk_container_add(GTK_CONTAINER(app->account), app->account_label);
    button(app->account, "Change password", "CHANGE_PASSWORD", G_CALLBACK(account_action), app);
    button(app->account, "Log out", "LOGOUT", G_CALLBACK(account_action), app);

    app->auth_form = new_grid();
    gtk_widget_set_halign(app->auth_form, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(app->auth_form, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(root), app->auth_form, TRUE, TRUE, 0);
    app->username_entry = field(app->auth_form, 0, "Username", gtk_entry_new());
    app->password_entry = field(app->auth_form, 1, "Password", gtk_entry_new());
    gtk_entry_set_visibility(GTK_ENTRY(app->password_entry), FALSE);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_grid_attach(GTK_GRID(app->auth_form), actions, 1, 2, 1, 1);
    button(actions, "Log in", "LOGIN", G_CALLBACK(on_auth), app);
    button(actions, "Register", "REGISTER", G_CALLBACK(on_auth), app);

    app->notebook = gtk_notebook_new();
    build_events(app);
    build_friends(app);
    gtk_box_pack_start(GTK_BOX(root), app->notebook, TRUE, TRUE, 0);
    g_signal_connect_after(app->notebook, "switch-page", G_CALLBACK(switch_tab), app);
    app->notification = gtk_label_new("");
    app->status_label = gtk_label_new("Not connected to the server.");
    gtk_label_set_xalign(GTK_LABEL(app->notification), 0);
    gtk_label_set_xalign(GTK_LABEL(app->status_label), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(app->notification), 45);
    gtk_label_set_ellipsize(GTK_LABEL(app->notification), PANGO_ELLIPSIZE_END);
    gtk_label_set_line_wrap(GTK_LABEL(app->status_label), TRUE);
    gtk_box_pack_start(GTK_BOX(root), app->notification, FALSE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), app->status_label, FALSE, FALSE, 0);
    gtk_widget_show_all(app->window);
    controls(app);
}

int main(int argc, char **argv)
{
    /* Keep GTK menus and calendar labels in English with UTF-8 input. */
    g_setenv("LC_ALL", "C.UTF-8", TRUE);
    g_setenv("LANGUAGE", "en", TRUE);
    gtk_init(&argc, &argv);
    int port = 5500;
    if (argc != 1 && argc != 3) {
        g_printerr("Usage: %s [IPv4 port]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc == 3) {
        char *end;
        long parsed = strtol(argv[2], &end, 10);
        if (*end != '\0' || parsed < 1 || parsed > 65535) {
            g_printerr("Invalid port\n");
            return EXIT_FAILURE;
        }
        port = (int)parsed;
    }
    App app = {.user_id = -1};
    app.network = network_new(on_network_state, on_message, &app);
    build_window(&app);
    if (argc == 3) {
        gtk_entry_set_text(GTK_ENTRY(app.ip_entry), argv[1]);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(app.port_spin), port);
    }
    on_connect_clicked(NULL, &app);
    gtk_main();
    network_free(app.network);
    cJSON_Delete(app.original);
    return EXIT_SUCCESS;
}
