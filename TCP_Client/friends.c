#include "friends.h"
#include "events.h"

#include <stdio.h>
#include <string.h>

/* Both lists show an ID and one line of text. */
enum { COLUMN_ID, COLUMN_TEXT, COLUMNS };

struct FriendsView {
    GtkListStore *friend_store;     /* userId, username */
    GtkWidget *friend_tree;
    GtkWidget *friend_label;
    GtkWidget *username;            /* who to send a friend request to */
    GtkWidget *friends_page;
    GtkListStore *pending_store;    /* request or invitation ID, description */
    GtkWidget *pending_tree;
    GtkWidget *pending_label;
    GtkWidget *pending_type;        /* FRIEND, EVENT_INVITE or JOIN_REQUEST */
    GtkWidget *pending_page;
    char shown_type[16];            /* type of the rows in pending_store */
    const char *notice;             /* result of the last action, shown with the next list */
    gint64 invite_event_id;         /* open the invite dialog for this event after LIST_FRIENDS */
};

/* ---------- Small helpers ---------- */

static const char *text_field(const cJSON *object, const char *name)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(field) ? field->valuestring : "";
}

static gint64 number_field(const cJSON *object, const char *name)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsNumber(field) ? (gint64)field->valuedouble : 0;
}

/* The ID in the selected row of a list, or 0 when no row is selected. */
static gint64 selected_id(GtkWidget *tree)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
    GtkTreeModel *model;
    GtkTreeIter iter;
    gint64 id = 0;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gtk_tree_model_get(model, &iter, COLUMN_ID, &id, -1);
    }
    return id;
}

/* Send a command whose data is {"<name>": id}. */
static void send_id(App *app, const char *command, const char *name, gint64 id)
{
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddNumberToObject(data, name, (double)id) == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
    } else {
        app_send_request(app, command, data);
    }
    cJSON_Delete(data);
}

/* Send a command whose data is {} . */
static void send_empty(App *app, const char *command)
{
    cJSON *data = cJSON_CreateObject();
    if (data == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
        return;
    }
    app_send_request(app, command, data);
    cJSON_Delete(data);
}

/* A list with two columns: ID and text. */
static GtkWidget *new_list(GtkListStore *store, const char *id_heading,
                           const char *text_heading)
{
    GtkWidget *tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    const char *headings[] = {id_heading, text_heading};
    for (int i = 0; i < COLUMNS; ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            headings[i], renderer, "text", i, NULL);
        if (i == COLUMN_TEXT) {
            gtk_tree_view_column_set_expand(column, TRUE);
        }
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
    }
    return tree;
}

static GtkWidget *scrolled(GtkWidget *child)
{
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), child);
    return scroll;
}

static GtkWidget *add_button(GtkWidget *box, const char *label, GCallback on_clicked, App *app)
{
    GtkWidget *button = gtk_button_new_with_label(label);
    g_signal_connect(button, "clicked", on_clicked, app);
    gtk_box_pack_start(GTK_BOX(box), button, FALSE, FALSE, 0);
    return button;
}

/* A dialog with OK and Cancel, and a grid for its fields. */
static GtkWidget *new_dialog(App *app, const char *title, const char *ok_label,
                             GtkWidget **grid)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(title, GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Hủy", GTK_RESPONSE_CANCEL, ok_label, GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(*grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(*grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(*grid), 16);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), *grid);
    return dialog;
}

static void attach_row(GtkWidget *grid, int row, const char *name, GtkWidget *field)
{
    GtkWidget *label = gtk_label_new(name);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
    gtk_widget_set_hexpand(field, TRUE);
    gtk_grid_attach(GTK_GRID(grid), field, 1, row, 1, 1);
}

/* ---------- Tab "Bạn bè" ---------- */

static void on_load_friends(GtkButton *button, gpointer user_data)
{
    (void)button;
    send_empty(user_data, "LIST_FRIENDS");
}

static void on_send_friend_request(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    const char *username = gtk_entry_get_text(GTK_ENTRY(app->friends->username));
    if (username[strspn(username, " \t\r\n")] == '\0') {
        app_set_status(app, "Hãy nhập tên tài khoản muốn kết bạn.", TRUE);
        return;
    }
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddStringToObject(data, "username", username) == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
    } else {
        app_send_request(app, "SEND_FRIEND_REQUEST", data);
    }
    cJSON_Delete(data);
}

static void on_remove_friend(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gint64 friend_id = selected_id(app->friends->friend_tree);
    if (friend_id == 0) {
        app_set_status(app, "Hãy chọn một người trong danh sách bạn bè.", TRUE);
        return;
    }
    send_id(app, "REMOVE_FRIEND", "friendId", friend_id);
}

static void build_friends_page(App *app)
{
    FriendsView *view = app->friends;
    view->friends_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(view->friends_page), 12);

    GtkWidget *request_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(request_row), gtk_label_new("Tên tài khoản:"), FALSE, FALSE, 0);
    view->username = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(view->username), 24);
    gtk_box_pack_start(GTK_BOX(request_row), view->username, FALSE, FALSE, 0);
    add_button(request_row, "Gửi lời mời kết bạn", G_CALLBACK(on_send_friend_request), app);
    gtk_box_pack_start(GTK_BOX(view->friends_page), request_row, FALSE, FALSE, 0);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    add_button(toolbar, "Tải danh sách", G_CALLBACK(on_load_friends), app);
    add_button(toolbar, "Hủy kết bạn", G_CALLBACK(on_remove_friend), app);
    gtk_box_pack_start(GTK_BOX(view->friends_page), toolbar, FALSE, FALSE, 0);

    view->friend_store = gtk_list_store_new(COLUMNS, G_TYPE_INT64, G_TYPE_STRING);
    view->friend_tree = new_list(view->friend_store, "ID", "Tên tài khoản");
    gtk_box_pack_start(GTK_BOX(view->friends_page), scrolled(view->friend_tree), TRUE, TRUE, 0);
    view->friend_label = gtk_label_new("Chưa tải danh sách.");
    gtk_label_set_xalign(GTK_LABEL(view->friend_label), 0);
    gtk_box_pack_start(GTK_BOX(view->friends_page), view->friend_label, FALSE, FALSE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook), view->friends_page,
                             gtk_label_new("Bạn bè"));
}

/* ---------- Tab "Lời mời & yêu cầu" ---------- */

static void load_pending(App *app)
{
    FriendsView *view = app->friends;
    const char *type = gtk_combo_box_get_active_id(GTK_COMBO_BOX(view->pending_type));
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddStringToObject(data, "type", type) == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
    } else if (app_send_request(app, "GET_PENDING", data)) {
        /* Remember what was asked for: the response does not say it. */
        snprintf(view->shown_type, sizeof(view->shown_type), "%s", type);
    }
    cJSON_Delete(data);
}

static void on_load_pending(GtkButton *button, gpointer user_data)
{
    (void)button;
    load_pending(user_data);
}

static void on_pending_type_changed(GtkComboBox *combo, gpointer user_data)
{
    (void)combo;
    App *app = user_data;
    gtk_list_store_clear(app->friends->pending_store);
    if (app->user_id != -1) {
        load_pending(app);
    }
}

/* Accept or reject the selected row, with the command that matches its type. */
static void answer_pending(App *app, const char *decision)
{
    FriendsView *view = app->friends;
    gint64 id = selected_id(view->pending_tree);
    if (id == 0) {
        app_set_status(app, "Hãy chọn một dòng trong danh sách.", TRUE);
        return;
    }
    const char *command;
    const char *id_name;
    if (strcmp(view->shown_type, "FRIEND") == 0) {
        command = "RESPOND_FRIEND_REQUEST";
        id_name = "friendRequestId";
    } else if (strcmp(view->shown_type, "EVENT_INVITE") == 0) {
        command = "RESPOND_EVENT_INVITE";
        id_name = "invitationId";
    } else {
        command = "RESPOND_JOIN_REQUEST";
        id_name = "joinRequestId";
    }
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddNumberToObject(data, id_name, (double)id) == NULL ||
        cJSON_AddStringToObject(data, "decision", decision) == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
    } else {
        app_send_request(app, command, data);
    }
    cJSON_Delete(data);
}

static void on_accept(GtkButton *button, gpointer user_data)
{
    (void)button;
    answer_pending(user_data, "ACCEPT");
}

static void on_reject(GtkButton *button, gpointer user_data)
{
    (void)button;
    answer_pending(user_data, "REJECT");
}

static void build_pending_page(App *app)
{
    FriendsView *view = app->friends;
    view->pending_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(view->pending_page), 12);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(toolbar), gtk_label_new("Xem:"), FALSE, FALSE, 0);
    view->pending_type = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->pending_type), "FRIEND",
                              "Lời mời kết bạn gửi cho tôi");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->pending_type), "EVENT_INVITE",
                              "Lời mời tham gia sự kiện gửi cho tôi");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->pending_type), "JOIN_REQUEST",
                              "Yêu cầu xin vào sự kiện của tôi");
    gtk_combo_box_set_active(GTK_COMBO_BOX(view->pending_type), 0);
    g_signal_connect(view->pending_type, "changed", G_CALLBACK(on_pending_type_changed), app);
    gtk_box_pack_start(GTK_BOX(toolbar), view->pending_type, FALSE, FALSE, 0);
    add_button(toolbar, "Tải danh sách", G_CALLBACK(on_load_pending), app);
    gtk_box_pack_start(GTK_BOX(view->pending_page), toolbar, FALSE, FALSE, 0);

    view->pending_store = gtk_list_store_new(COLUMNS, G_TYPE_INT64, G_TYPE_STRING);
    view->pending_tree = new_list(view->pending_store, "ID", "Nội dung");
    gtk_box_pack_start(GTK_BOX(view->pending_page), scrolled(view->pending_tree), TRUE, TRUE, 0);

    GtkWidget *answers = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    add_button(answers, "Chấp nhận", G_CALLBACK(on_accept), app);
    add_button(answers, "Từ chối", G_CALLBACK(on_reject), app);
    gtk_box_pack_start(GTK_BOX(view->pending_page), answers, FALSE, FALSE, 0);
    view->pending_label = gtk_label_new("Chưa tải danh sách.");
    gtk_label_set_xalign(GTK_LABEL(view->pending_label), 0);
    gtk_box_pack_start(GTK_BOX(view->pending_page), view->pending_label, FALSE, FALSE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook), view->pending_page,
                             gtk_label_new("Lời mời & yêu cầu"));
}

/* ---------- Buttons under the event list ---------- */

/* The selected event, or 0 after telling the user to select one. */
static gint64 chosen_event(App *app)
{
    gint64 event_id = events_selected_id(app);
    if (event_id == 0) {
        app_set_status(app, "Hãy chọn một sự kiện trong danh sách.", TRUE);
    }
    return event_id;
}

static void on_join_event(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gint64 event_id = chosen_event(app);
    if (event_id != 0) {
        send_id(app, "REQUEST_JOIN_EVENT", "eventId", event_id);
    }
}

static void on_delete_event(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gint64 event_id = chosen_event(app);
    if (event_id == 0) {
        return;
    }
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(app->window), GTK_DIALOG_MODAL,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
        "Xóa sự kiện #%" G_GINT64_FORMAT "? Không thể hoàn tác.", event_id);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "Hủy", GTK_RESPONSE_CANCEL,
                           "Xóa", GTK_RESPONSE_ACCEPT, NULL);
    int choice = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (choice == GTK_RESPONSE_ACCEPT) {
        send_id(app, "DELETE_EVENT", "eventId", event_id);
    }
}

/* Runs from the main loop after LIST_FRIENDS has arrived, so the list is fresh. */
static gboolean open_invite_dialog(gpointer user_data)
{
    App *app = user_data;
    gint64 event_id = app->friends->invite_event_id;
    app->friends->invite_event_id = 0;
    GtkTreeModel *friends = GTK_TREE_MODEL(app->friends->friend_store);
    if (event_id == 0 || app->user_id == -1) {
        return G_SOURCE_REMOVE;
    }
    if (gtk_tree_model_iter_n_children(friends, NULL) == 0) {
        app_set_status(app, "Bạn chưa có bạn bè nào để mời.", TRUE);
        return G_SOURCE_REMOVE;
    }

    GtkWidget *grid;
    GtkWidget *dialog = new_dialog(app, "Mời bạn bè", "Gửi lời mời", &grid);
    /* The combo box shows the same rows as the friend list. */
    GtkWidget *combo = gtk_combo_box_new_with_model(friends);
    GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(combo), renderer, TRUE);
    gtk_cell_layout_set_attributes(GTK_CELL_LAYOUT(combo), renderer, "text", COLUMN_TEXT, NULL);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    attach_row(grid, 0, "Bạn bè", combo);
    gtk_widget_show_all(grid);

    GtkTreeIter iter;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT &&
        gtk_combo_box_get_active_iter(GTK_COMBO_BOX(combo), &iter)) {
        gint64 friend_id;
        gtk_tree_model_get(friends, &iter, COLUMN_ID, &friend_id, -1);
        cJSON *data = cJSON_CreateObject();
        if (data == NULL ||
            cJSON_AddNumberToObject(data, "eventId", (double)event_id) == NULL ||
            cJSON_AddNumberToObject(data, "friendId", (double)friend_id) == NULL) {
            app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
        } else {
            app_send_request(app, "INVITE_TO_EVENT", data);
        }
        cJSON_Delete(data);
    }
    gtk_widget_destroy(dialog);
    return G_SOURCE_REMOVE;
}

static void on_invite_friend(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gint64 event_id = chosen_event(app);
    if (event_id == 0) {
        return;
    }
    /* Load the friend list first; its response opens the dialog. */
    app->friends->invite_event_id = event_id;
    send_empty(app, "LIST_FRIENDS");
}

/* Add the entry's text to data only when the user typed something. */
static gboolean add_if_typed(cJSON *data, const char *name, GtkWidget *entry)
{
    const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
    return text[0] == '\0' || cJSON_AddStringToObject(data, name, text) != NULL;
}

static void on_update_event(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gint64 event_id = chosen_event(app);
    if (event_id == 0) {
        return;
    }

    GtkWidget *grid;
    GtkWidget *dialog = new_dialog(app, "Sửa sự kiện", "Lưu", &grid);
    GtkWidget *hint = gtk_label_new("Chỉ nhập những thông tin muốn đổi; ô để trống giữ nguyên.");
    gtk_grid_attach(GTK_GRID(grid), hint, 0, 0, 2, 1);
    GtkWidget *title = gtk_entry_new();
    GtkWidget *start_at = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(start_at), "2026-11-20T18:00:00+07:00");
    GtkWidget *location = gtk_entry_new();
    GtkWidget *visibility = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(visibility), "KEEP", "Giữ nguyên");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(visibility), "PUBLIC", "Công khai (PUBLIC)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(visibility), "PRIVATE", "Riêng tư (PRIVATE)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(visibility), 0);
    GtkWidget *description = gtk_entry_new();
    attach_row(grid, 1, "Tên sự kiện", title);
    attach_row(grid, 2, "Thời gian", start_at);
    attach_row(grid, 3, "Địa điểm", location);
    attach_row(grid, 4, "Loại sự kiện", visibility);
    attach_row(grid, 5, "Mô tả", description);
    gtk_widget_show_all(grid);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        const char *chosen = gtk_combo_box_get_active_id(GTK_COMBO_BOX(visibility));
        cJSON *data = cJSON_CreateObject();
        if (data == NULL ||
            cJSON_AddNumberToObject(data, "eventId", (double)event_id) == NULL ||
            !add_if_typed(data, "title", title) ||
            !add_if_typed(data, "startAt", start_at) ||
            !add_if_typed(data, "location", location) ||
            !add_if_typed(data, "description", description) ||
            (strcmp(chosen, "KEEP") != 0 &&
             cJSON_AddStringToObject(data, "visibility", chosen) == NULL)) {
            app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
        } else if (cJSON_GetArraySize(data) == 1) {
            app_set_status(app, "Hãy nhập ít nhất một thông tin cần sửa.", TRUE);
        } else {
            app_send_request(app, "UPDATE_EVENT", data);
        }
        cJSON_Delete(data);
    }
    gtk_widget_destroy(dialog);
}

static void build_event_actions(App *app)
{
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(actions), gtk_label_new("Sự kiện đang chọn:"), FALSE, FALSE, 0);
    add_button(actions, "Xin tham gia", G_CALLBACK(on_join_event), app);
    add_button(actions, "Mời bạn bè…", G_CALLBACK(on_invite_friend), app);
    add_button(actions, "Sửa…", G_CALLBACK(on_update_event), app);
    add_button(actions, "Xóa", G_CALLBACK(on_delete_event), app);
    events_add_actions(app, actions);
}

/* Load a list when its tab is opened. */
static void on_switch_page(GtkNotebook *notebook, GtkWidget *page, guint number,
                           gpointer user_data)
{
    (void)notebook;
    (void)number;
    App *app = user_data;
    if (app->user_id == -1) {
        return;
    }
    if (page == app->friends->friends_page) {
        send_empty(app, "LIST_FRIENDS");
    } else if (page == app->friends->pending_page) {
        load_pending(app);
    }
}

void friends_build_pages(App *app)
{
    app->friends = g_new0(FriendsView, 1);
    build_event_actions(app);
    build_friends_page(app);
    build_pending_page(app);
    g_signal_connect(app->notebook, "switch-page", G_CALLBACK(on_switch_page), app);
}

/* ---------- Responses ---------- */

static void show_friends(App *app, const cJSON *list)
{
    FriendsView *view = app->friends;
    gtk_list_store_clear(view->friend_store);
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        GtkTreeIter iter;
        gtk_list_store_append(view->friend_store, &iter);
        gtk_list_store_set(view->friend_store, &iter,
                           COLUMN_ID, number_field(item, "userId"),
                           COLUMN_TEXT, text_field(item, "username"), -1);
    }
    /* The list was reloaded after an action: keep that action's result visible. */
    gchar *count = g_strdup_printf("%s%d bạn bè.", view->notice != NULL ? view->notice : "",
                                   cJSON_GetArraySize(list));
    view->notice = NULL;
    gtk_label_set_text(GTK_LABEL(view->friend_label), count);
    g_free(count);
}

static void show_pending(App *app, const cJSON *list)
{
    FriendsView *view = app->friends;
    gtk_list_store_clear(view->pending_store);
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        gint64 id;
        gchar *text;
        if (strcmp(view->shown_type, "FRIEND") == 0) {
            id = number_field(item, "friendRequestId");
            text = g_strdup_printf("%s muốn kết bạn với bạn", text_field(item, "username"));
        } else if (strcmp(view->shown_type, "EVENT_INVITE") == 0) {
            id = number_field(item, "invitationId");
            text = g_strdup_printf("%s mời bạn tham gia \"%s\" (sự kiện #%" G_GINT64_FORMAT ")",
                                   text_field(item, "username"), text_field(item, "title"),
                                   number_field(item, "eventId"));
        } else {
            id = number_field(item, "joinRequestId");
            text = g_strdup_printf("%s xin tham gia \"%s\" (sự kiện #%" G_GINT64_FORMAT ")",
                                   text_field(item, "username"), text_field(item, "title"),
                                   number_field(item, "eventId"));
        }
        GtkTreeIter iter;
        gtk_list_store_append(view->pending_store, &iter);
        gtk_list_store_set(view->pending_store, &iter, COLUMN_ID, id, COLUMN_TEXT, text, -1);
        g_free(text);
    }
    gchar *count = g_strdup_printf("%s%d mục đang chờ. Chọn một dòng rồi bấm Chấp nhận hoặc Từ chối.",
                                   view->notice != NULL ? view->notice : "",
                                   cJSON_GetArraySize(list));
    view->notice = NULL;
    gtk_label_set_text(GTK_LABEL(view->pending_label), count);
    g_free(count);
}

gboolean friends_handle_response(App *app, const char *command, const cJSON *response)
{
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "data");
    const char *message = text_field(response, "message");

    if (strcmp(command, "LIST_FRIENDS") == 0) {
        show_friends(app, data);
        if (app->friends->invite_event_id != 0) {
            /* Not inside this network callback: let the main loop open it. */
            g_idle_add(open_invite_dialog, app);
        }
    } else if (strcmp(command, "SEND_FRIEND_REQUEST") == 0) {
        gtk_entry_set_text(GTK_ENTRY(app->friends->username), "");
        app_set_status(app, "Đã gửi lời mời kết bạn.", FALSE);
    } else if (strcmp(command, "REMOVE_FRIEND") == 0) {
        app->friends->notice = "Đã hủy kết bạn. ";
        send_empty(app, "LIST_FRIENDS");
    } else if (strcmp(command, "GET_PENDING") == 0) {
        show_pending(app, data);
    } else if (strcmp(command, "RESPOND_FRIEND_REQUEST") == 0 ||
               strcmp(command, "RESPOND_EVENT_INVITE") == 0 ||
               strcmp(command, "RESPOND_JOIN_REQUEST") == 0) {
        /* Every ACCEPTED message ends with "_ACCEPTED". */
        gboolean accepted = g_str_has_suffix(message, "_ACCEPTED");
        app->friends->notice = accepted ? "Đã chấp nhận. " : "Đã từ chối. ";
        load_pending(app);
    } else if (strcmp(command, "REQUEST_JOIN_EVENT") == 0) {
        app_set_status(app, strcmp(message, "JOINED") == 0 ?
                       "Đã tham gia sự kiện." :
                       "Đã gửi yêu cầu tham gia. Hãy chờ chủ sự kiện duyệt.", FALSE);
    } else if (strcmp(command, "INVITE_TO_EVENT") == 0) {
        app_set_status(app, "Đã gửi lời mời tham gia sự kiện.", FALSE);
    } else if (strcmp(command, "UPDATE_EVENT") == 0) {
        events_show_feedback(app, "Đã sửa sự kiện.");
        events_refresh(app);
    } else if (strcmp(command, "DELETE_EVENT") == 0) {
        events_show_feedback(app, "Đã xóa sự kiện.");
        events_refresh(app);
    } else {
        return FALSE;
    }
    return TRUE;
}

void friends_reset(App *app)
{
    FriendsView *view = app->friends;
    gtk_list_store_clear(view->friend_store);
    gtk_list_store_clear(view->pending_store);
    gtk_entry_set_text(GTK_ENTRY(view->username), "");
    gtk_label_set_text(GTK_LABEL(view->friend_label), "Chưa tải danh sách.");
    gtk_label_set_text(GTK_LABEL(view->pending_label), "Chưa tải danh sách.");
    view->notice = NULL;
    view->invite_event_id = 0;
}

void friends_free(App *app)
{
    if (app->friends != NULL) {
        g_object_unref(app->friends->friend_store);
        g_object_unref(app->friends->pending_store);
        g_free(app->friends);
        app->friends = NULL;
    }
}
