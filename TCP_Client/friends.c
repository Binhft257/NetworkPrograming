#include "friends.h"

static const struct {
    const char *type, *label, *id, *command;
} requests[] = {
    {"FRIEND", "Friend requests", "friendRequestId", "RESPOND_FRIEND_REQUEST"},
    {"EVENT_INVITE", "Event invitations", "invitationId", "RESPOND_EVENT_INVITE"},
    {"JOIN_REQUEST", "Requests to join my events", "joinRequestId", "RESPOND_JOIN_REQUEST"}
};

void notify_user(App *app, const cJSON *message)
{
    const char *event = get_text(message, "event");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(message, "data");
    const char *name = get_text(data, "username");
    const char *title = get_text(data, "title");
    const char *action = "has an update";
    if (!strcmp(event, "FRIEND_REQUEST_RECEIVED")) action = "sent you a friend request";
    if (!strcmp(event, "FRIEND_REQUEST_ACCEPTED")) action = "accepted your friend request";
    if (!strcmp(event, "FRIEND_REQUEST_REJECTED")) action = "declined your friend request";
    if (!strcmp(event, "EVENT_INVITE_RECEIVED")) action = "invited you to";
    if (!strcmp(event, "EVENT_INVITE_ACCEPTED")) action = "accepted your invitation to";
    if (!strcmp(event, "EVENT_INVITE_REJECTED")) action = "declined your invitation to";
    if (!strcmp(event, "JOIN_REQUEST_RECEIVED")) action = "asked to join";
    if (!strcmp(event, "JOIN_REQUEST_ACCEPTED")) action = "approved your request to join";
    if (!strcmp(event, "JOIN_REQUEST_REJECTED")) action = "declined your request to join";
    gchar *line = g_strdup_printf("Notification  -  %s %s %s", name, action, title);
    gtk_label_set_text(GTK_LABEL(app->notification), line);
    gtk_widget_set_tooltip_text(app->notification, line);
    g_free(line);

    app->notice_id = 0;
    if (g_str_has_suffix(event, "_RECEIVED")) {
        for (size_t i = 0; i < G_N_ELEMENTS(requests); i++) {
            if (g_str_has_prefix(event, requests[i].type)) {
                app->notice_type = i;
                app->notice_id = get_id(data, requests[i].id);
                break;
            }
        }
    }
    int tab = gtk_notebook_get_current_page(GTK_NOTEBOOK(app->notebook));
    int type = gtk_combo_box_get_active(GTK_COMBO_BOX(app->pending_type));
    if ((tab == FRIENDS && !strcmp(event, "FRIEND_REQUEST_ACCEPTED")) ||
        (tab == PENDING && app->notice_id && type == app->notice_type)) {
        refresh(app);
    }
}

static void confirm_remove(GtkWidget *dialog, int choice, App *app)
{
    gtk_widget_destroy(dialog);
    if (choice == GTK_RESPONSE_ACCEPT) {
        cJSON *data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "friendId", app->remove_id);
        send_request(app, "REMOVE_FRIEND", data);
    }
}

static void friend_action(GtkWidget *button, App *app)
{
    const char *command = gtk_widget_get_name(button);
    if (!strcmp(command, "SEND_FRIEND_REQUEST")) {
        const char *name = gtk_entry_get_text(GTK_ENTRY(app->friend_name));
        if (!name[strspn(name, " \r\n\t")]) {
            status(app, "Enter the username of the person you want to add.");
            return;
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "username", name);
        send_request(app, command, data);
        return;
    }
    GtkTreeIter iter;
    GtkTreeModel *model;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->trees[FRIENDS]));
    if (!gtk_tree_selection_get_selected(selection, &model, &iter)) {
        status(app, "Select a friend from the list.");
        return;
    }
    /* The list can refresh while the confirmation dialog is open. */
    gchar *name;
    gtk_tree_model_get(model, &iter, 0, &app->remove_id, 1, &name, -1);
    GtkWidget *grid = form(app, "Remove friend", "Remove friend", G_CALLBACK(confirm_remove));
    gtk_container_set_border_width(GTK_CONTAINER(app->dialog), 10);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 6);
    gtk_widget_set_halign(grid, GTK_ALIGN_CENTER);
    gtk_widget_set_no_show_all(app->form_error, TRUE);
    gchar *text = g_strdup_printf("Remove %s from your friends list?", name);
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
    gtk_container_add(GTK_CONTAINER(grid), label);
    gtk_widget_show_all(app->dialog);
    g_free(text);
    g_free(name);
}

void load_pending(App *app)
{
    cJSON *data = cJSON_CreateObject();
    const char *type = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->pending_type));
    cJSON_AddStringToObject(data, "type", type);
    send_request(app, "GET_PENDING", data);
}

static void answer(GtkWidget *button, App *app)
{
    gint64 id = selected_id(app, PENDING);
    if (!id) {
        status(app, "Select an invitation or request first.");
        return;
    }
    int index = gtk_combo_box_get_active(GTK_COMBO_BOX(app->pending_type));
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, requests[index].id, id);
    cJSON_AddStringToObject(data, "decision", gtk_widget_get_name(button));
    send_request(app, requests[index].command, data);
}

void show_friends(App *app, const cJSON *friends)
{
    gint64 selected = selected_id(app, FRIENDS);
    gtk_list_store_clear(list_store(app, FRIENDS));
    const cJSON *item;
    cJSON_ArrayForEach(item, friends) {
        add_row(app, FRIENDS, get_id(item, "userId"), get_text(item, "username"), NULL, selected);
    }
}

void show_pending(App *app, const cJSON *items)
{
    gint64 selected = selected_id(app, PENDING);
    gtk_list_store_clear(list_store(app, PENDING));
    int index = gtk_combo_box_get_active(GTK_COMBO_BOX(app->pending_type));
    gboolean notice_pending = FALSE;
    const cJSON *item;
    cJSON_ArrayForEach(item, items) {
        const char *name = get_text(item, "username");
        const char *title = get_text(item, "title");
        gchar *text;
        if (index == 0) {
            text = g_strdup_printf("%s sent you a friend request", name);
        } else {
            text = g_strdup_printf("%s %s %s (#%lld)", name,
                index == 1 ? "invited you to" : "asked to join", title,
                (long long)get_id(item, "eventId"));
        }
        gint64 id = get_id(item, requests[index].id);
        if (id == app->notice_id) notice_pending = TRUE;
        add_row(app, PENDING, id, text, NULL, selected);
        g_free(text);
    }
    if (!app->refresh_needed && app->notice_id && index == app->notice_type && !notice_pending) {
        gtk_label_set_text(GTK_LABEL(app->notification), "");
        gtk_widget_set_tooltip_text(app->notification, NULL);
        app->notice_id = 0;
    }
}

static void change_type(GtkComboBox *combo, App *app)
{
    gtk_list_store_clear(list_store(app, PENDING));
    on_refresh(GTK_WIDGET(combo), app);
}

void build_friends(App *app)
{
    GtkWidget *friends = page(app, "Friends");
    GtkWidget *bar = row(friends);
    app->friend_name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->friend_name), "Username");
    gtk_container_add(GTK_CONTAINER(bar), app->friend_name);
    button(bar, "Send friend request", "SEND_FRIEND_REQUEST", G_CALLBACK(friend_action), app);
    button(bar, "Refresh", "LIST_FRIENDS", G_CALLBACK(on_refresh), app);
    make_list(app, FRIENDS, friends, "Username");
    button(row(friends), "Remove friend", "REMOVE_FRIEND", G_CALLBACK(friend_action), app);

    GtkWidget *pending = page(app, "Invitations and requests");
    bar = row(pending);
    app->pending_type = gtk_combo_box_text_new();
    for (size_t i = 0; i < G_N_ELEMENTS(requests); i++) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->pending_type), requests[i].type, requests[i].label);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->pending_type), 0);
    gtk_container_add(GTK_CONTAINER(bar), app->pending_type);
    button(bar, "Refresh", "GET_PENDING", G_CALLBACK(on_refresh), app);
    make_list(app, PENDING, pending, "Details");
    g_signal_connect(app->pending_type, "changed", G_CALLBACK(change_type), app);
    bar = row(pending);
    button(bar, "Accept", "ACCEPT", G_CALLBACK(answer), app);
    button(bar, "Decline", "REJECT", G_CALLBACK(answer), app);
}
