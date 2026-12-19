#include "app.h"
#include "events.h"
#include "friends.h"

#include <stdlib.h>
#include <string.h>

static void update_controls(App *app)
{
    gboolean connected = network_is_connected(app->network);
    gboolean busy = network_is_busy(app->network);
    gboolean logged_in = app->user_id != -1;
    gtk_widget_set_sensitive(app->connection_inputs, !connected && !busy);
    gtk_widget_set_sensitive(app->auth_form, connected && !busy);
    gtk_widget_set_sensitive(app->notebook, connected && logged_in && !busy);
    gtk_widget_set_sensitive(app->change_password_button, connected && logged_in && !busy);
    gtk_widget_set_visible(app->change_password_button, logged_in);
    gtk_widget_set_sensitive(app->logout_button, connected && logged_in && !busy);
    gtk_widget_set_visible(app->logout_button, logged_in);
    gtk_button_set_label(GTK_BUTTON(app->connect_button), connected ? "Ngắt kết nối" :
                         busy ? "Huỷ kết nối" : "Kết nối");
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), logged_in ? "main" : "auth");
}

void app_set_status(App *app, const char *message, gboolean error)
{
    gtk_label_set_text(GTK_LABEL(app->status_label), message);
    GtkStyleContext *style = gtk_widget_get_style_context(app->status_label);
    if (error) {
        gtk_style_context_add_class(style, "error");
    } else {
        gtk_style_context_remove_class(style, "error");
    }
}

gboolean app_send_request(App *app, const char *command, const cJSON *data)
{
    gboolean sent = network_send(app->network, command, data);
    if (sent) {
        app_set_status(app, "Đang chờ máy chủ xử lý…", FALSE);
    }
    update_controls(app);
    return sent;
}

static void reset_account(App *app)
{
    app->user_id = -1;
    gtk_label_set_text(GTK_LABEL(app->account_label), "Chưa đăng nhập");
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->notification_view)), "", -1);
    events_reset(app);
    friends_reset(app);
}

static void on_network_state(Network *network, gboolean connected,
                              const char *message, void *user_data)
{
    (void)network;
    App *app = user_data;
    if (!connected) {
        reset_account(app);
    }
    app_set_status(app, message, FALSE);
    update_controls(app);
}

static const char *notification_field(const cJSON *data, const char *name)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(data, name);
    return cJSON_IsString(field) ? field->valuestring : "?";
}

/* Turn a NOTIFICATION into a sentence. The caller frees the result. */
static gchar *notification_text(const cJSON *message)
{
    const cJSON *event = cJSON_GetObjectItemCaseSensitive(message, "event");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(message, "data");
    const char *name = notification_field(data, "username");
    const char *title = notification_field(data, "title");
    const char *kind = cJSON_IsString(event) ? event->valuestring : "";

    if (strcmp(kind, "FRIEND_REQUEST_RECEIVED") == 0) {
        return g_strdup_printf("%s gửi cho bạn lời mời kết bạn. Xem ở tab Lời mời & yêu cầu.", name);
    } else if (strcmp(kind, "FRIEND_REQUEST_ACCEPTED") == 0) {
        return g_strdup_printf("%s đã chấp nhận lời mời kết bạn của bạn.", name);
    } else if (strcmp(kind, "FRIEND_REQUEST_REJECTED") == 0) {
        return g_strdup_printf("%s đã từ chối lời mời kết bạn của bạn.", name);
    } else if (strcmp(kind, "EVENT_INVITE_RECEIVED") == 0) {
        return g_strdup_printf("%s mời bạn tham gia \"%s\". Xem ở tab Lời mời & yêu cầu.", name, title);
    } else if (strcmp(kind, "EVENT_INVITE_ACCEPTED") == 0) {
        return g_strdup_printf("%s đã nhận lời tham gia \"%s\".", name, title);
    } else if (strcmp(kind, "EVENT_INVITE_REJECTED") == 0) {
        return g_strdup_printf("%s đã từ chối lời mời tham gia \"%s\".", name, title);
    } else if (strcmp(kind, "JOIN_REQUEST_RECEIVED") == 0) {
        return g_strdup_printf("%s xin tham gia \"%s\". Xem ở tab Lời mời & yêu cầu.", name, title);
    } else if (strcmp(kind, "JOIN_REQUEST_ACCEPTED") == 0) {
        return g_strdup_printf("%s đã cho bạn tham gia \"%s\".", name, title);
    } else if (strcmp(kind, "JOIN_REQUEST_REJECTED") == 0) {
        return g_strdup_printf("%s đã từ chối yêu cầu tham gia \"%s\" của bạn.", name, title);
    }
    return g_strdup("Có thông báo mới từ máy chủ.");
}

static void handle_notification(App *app, const cJSON *message)
{
    gchar *text = notification_text(message);
    GDateTime *now = g_date_time_new_now_local();
    gchar *time = g_date_time_format(now, "%H:%M:%S");
    gchar *line = g_strdup_printf("[%s] %s\n", time, text);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->notification_view));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert(buffer, &end, line, -1);
    g_free(line);
    g_free(time);
    g_free(text);
    g_date_time_unref(now);
}

static const char *error_message(int code)
{
    switch (code) {
    case 400: return "Dữ liệu yêu cầu chưa hợp lệ. Hãy kiểm tra thông tin đã nhập.";
    case 411: return "Bạn cần đăng nhập trước khi thực hiện thao tác này.";
    case 412: return "Tên tài khoản hoặc mật khẩu không đúng.";
    case 434: return "Kết nối này đã đăng nhập. Hãy đăng xuất trước.";
    case 431: return "Bạn không phải chủ sự kiện này.";
    case 432: return "Lời mời kết bạn này không gửi cho bạn.";
    case 433: return "Lời mời tham gia này không gửi cho bạn.";
    case 441: return "Không tìm thấy sự kiện này. Hãy tải lại danh sách.";
    case 442: return "Không tìm thấy tài khoản này.";
    case 443: return "Không tìm thấy lời mời kết bạn. Hãy tải lại danh sách.";
    case 444: return "Không tìm thấy lời mời tham gia. Hãy tải lại danh sách.";
    case 445: return "Không tìm thấy yêu cầu tham gia. Hãy tải lại danh sách.";
    case 490: return "Tên tài khoản đã được sử dụng. Hãy chọn tên khác.";
    case 491: return "Hai người đã là bạn bè.";
    case 492: return "Đã có lời mời kết bạn đang chờ giữa hai người.";
    case 493: return "Không thể kết bạn với chính mình.";
    case 494: return "Yêu cầu này đã được xử lý rồi. Hãy tải lại danh sách.";
    case 495: return "Hai người chưa là bạn bè.";
    case 496: return "Người này đã được mời và đang chờ trả lời.";
    case 497: return "Đã tham gia sự kiện này (hoặc là chủ sự kiện).";
    case 498: return "Lời mời này đã được xử lý rồi. Hãy tải lại danh sách.";
    case 499: return "Bạn đã xin tham gia và đang chờ chủ sự kiện duyệt.";
    case 500: return "Máy chủ gặp lỗi khi xử lý yêu cầu. Hãy thử lại.";
    default:  return "Máy chủ không thực hiện được yêu cầu.";
    }
}

static void on_message(Network *network, const char *command,
                        const cJSON *message, void *user_data)
{
    (void)network;
    App *app = user_data;
    if (command == NULL) {
        handle_notification(app, message);
        return;
    }
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(message, "code");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(message, "data");
    if (!cJSON_IsNumber(code)) {
        app_set_status(app, "Phản hồi từ máy chủ thiếu mã kết quả.", TRUE);
    } else if (code->valueint == 412 && strcmp(command, "CHANGE_PASSWORD") == 0) {
        app_set_status(app, "Mật khẩu hiện tại không đúng.", TRUE);
    } else if (code->valueint != 200) {
        if (code->valueint == 411) {
            reset_account(app);
        }
        app_set_status(app, error_message(code->valueint), TRUE);
    } else if (strcmp(command, "REGISTER") == 0) {
        gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
        app_set_status(app, "Đăng ký thành công. Nhập mật khẩu để đăng nhập.", FALSE);
    } else if (strcmp(command, "LOGIN") == 0) {
        const cJSON *user_id = cJSON_GetObjectItemCaseSensitive(data, "userId");
        if (!cJSON_IsNumber(user_id) || !(user_id->valuedouble >= 1 &&
                                        user_id->valuedouble < 9223372036854775808.0)) {
            app_set_status(app, "Máy chủ chưa trả thông tin tài khoản.", TRUE);
        } else {
            app->user_id = (gint64)user_id->valuedouble;
            gtk_label_set_text(GTK_LABEL(app->account_label),
                               gtk_entry_get_text(GTK_ENTRY(app->username_entry)));
            gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
            cJSON *filter = cJSON_CreateObject();
            app_send_request(app, "LIST_EVENTS", filter);
            cJSON_Delete(filter);
        }
    } else if (strcmp(command, "CHANGE_PASSWORD") == 0) {
        app_set_status(app, "Đổi mật khẩu thành công.", FALSE);
    } else if (strcmp(command, "LOGOUT") == 0) {
        reset_account(app);
        app_set_status(app, "Đã đăng xuất. Bạn có thể đăng nhập tài khoản khác.", FALSE);
    } else {
        app_set_status(app, "Đã xử lý yêu cầu.", FALSE);
        if (!events_handle_response(app, command, message)) {
            friends_handle_response(app, command, message);
        }
    }
    update_controls(app);
}

static void on_auth_clicked(GtkButton *button, gpointer user_data)
{
    App *app = user_data;
    const char *command = g_object_get_data(G_OBJECT(button), "command");
    const char *username = gtk_entry_get_text(GTK_ENTRY(app->username_entry));
    const char *password = gtk_entry_get_text(GTK_ENTRY(app->password_entry));
    if (username[strspn(username, " \t\r\n")] == '\0' || password[0] == '\0') {
        app_set_status(app, "Hãy nhập tên tài khoản và mật khẩu.", TRUE);
        return;
    }
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddStringToObject(data, "username", username) == NULL ||
        cJSON_AddStringToObject(data, "password", password) == NULL) {
        app_set_status(app, "Không tạo được yêu cầu đăng nhập/đăng ký.", TRUE);
    } else {
        app_send_request(app, command, data);
    }
    cJSON_Delete(data);
}

static void on_change_password_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Đổi mật khẩu", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Hủy", GTK_RESPONSE_CANCEL, "Đổi mật khẩu", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid);

    GtkWidget *old_entry = gtk_entry_new();
    GtkWidget *new_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(old_entry), FALSE);
    gtk_entry_set_visibility(GTK_ENTRY(new_entry), FALSE);
    gtk_entry_set_activates_default(GTK_ENTRY(new_entry), TRUE);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Mật khẩu hiện tại"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), old_entry, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Mật khẩu mới"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), new_entry, 1, 1, 1, 1);
    gtk_widget_show_all(grid);

    int choice = gtk_dialog_run(GTK_DIALOG(dialog));
    if (choice == GTK_RESPONSE_ACCEPT && app->user_id != -1) {
        const char *old_password = gtk_entry_get_text(GTK_ENTRY(old_entry));
        const char *new_password = gtk_entry_get_text(GTK_ENTRY(new_entry));
        cJSON *data = cJSON_CreateObject();
        if (old_password[0] == '\0' || new_password[0] == '\0') {
            app_set_status(app, "Hãy nhập mật khẩu hiện tại và mật khẩu mới.", TRUE);
        } else if (data == NULL ||
                   cJSON_AddStringToObject(data, "oldPassword", old_password) == NULL ||
                   cJSON_AddStringToObject(data, "newPassword", new_password) == NULL) {
            app_set_status(app, "Không tạo được yêu cầu đổi mật khẩu.", TRUE);
        } else {
            app_send_request(app, "CHANGE_PASSWORD", data);
        }
        cJSON_Delete(data);
    }
    if (choice != GTK_RESPONSE_NONE) {
        gtk_widget_destroy(dialog);
    }
}

static void on_logout_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    cJSON *data = cJSON_CreateObject();
    app_send_request(app, "LOGOUT", data);
    cJSON_Delete(data);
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

static void on_window_destroy(GtkWidget *window, gpointer user_data)
{
    (void)window;
    (void)user_data;
    gtk_main_quit();
}

static void build_window(App *app)
{
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app->window), "Quản lý sự kiện");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 920, 640);
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_window_destroy), app);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(root), 16);
    gtk_container_add(GTK_CONTAINER(app->window), root);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *title = gtk_label_new("QUẢN LÝ SỰ KIỆN");
    gtk_box_pack_start(GTK_BOX(header), title, FALSE, FALSE, 0);
    app->account_label = gtk_label_new("Chưa đăng nhập");
    gtk_box_pack_start(GTK_BOX(header), app->account_label, TRUE, TRUE, 0);
    app->logout_button = gtk_button_new_with_label("Đăng xuất");
    g_signal_connect(app->logout_button, "clicked", G_CALLBACK(on_logout_clicked), app);
    gtk_box_pack_end(GTK_BOX(header), app->logout_button, FALSE, FALSE, 0);
    app->change_password_button = gtk_button_new_with_label("Đổi mật khẩu");
    g_signal_connect(app->change_password_button, "clicked",
                     G_CALLBACK(on_change_password_clicked), app);
    gtk_box_pack_end(GTK_BOX(header), app->change_password_button, FALSE, FALSE, 0);
    app->connect_button = gtk_button_new_with_label("Kết nối");
    g_signal_connect(app->connect_button, "clicked", G_CALLBACK(on_connect_clicked), app);
    gtk_box_pack_end(GTK_BOX(header), app->connect_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), header, FALSE, FALSE, 0);

    GtkWidget *connection = gtk_expander_new("Máy chủ (mặc định 127.0.0.1:5500)");
    app->connection_inputs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_add(GTK_CONTAINER(connection), app->connection_inputs);
    gtk_box_pack_start(GTK_BOX(app->connection_inputs), gtk_label_new("IPv4"), FALSE, FALSE, 0);
    app->ip_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(app->ip_entry), "127.0.0.1");
    gtk_box_pack_start(GTK_BOX(app->connection_inputs), app->ip_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->connection_inputs), gtk_label_new("Cổng"), FALSE, FALSE, 0);
    app->port_spin = gtk_spin_button_new_with_range(1, 65535, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->port_spin), 5500);
    gtk_box_pack_start(GTK_BOX(app->connection_inputs), app->port_spin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), connection, FALSE, FALSE, 0);

    app->stack = gtk_stack_new();
    gtk_box_pack_start(GTK_BOX(root), app->stack, TRUE, TRUE, 0);
    GtkWidget *auth_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_halign(auth_page, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(auth_page, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(auth_page), gtk_label_new("Đăng nhập hoặc tạo tài khoản"), FALSE, FALSE, 0);
    app->auth_form = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(app->auth_form), 12);
    gtk_grid_set_column_spacing(GTK_GRID(app->auth_form), 12);
    gtk_grid_attach(GTK_GRID(app->auth_form), gtk_label_new("Tên tài khoản"), 0, 0, 1, 1);
    app->username_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(app->username_entry), 28);
    gtk_grid_attach(GTK_GRID(app->auth_form), app->username_entry, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(app->auth_form), gtk_label_new("Mật khẩu"), 0, 1, 1, 1);
    app->password_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(app->password_entry), FALSE);
    gtk_grid_attach(GTK_GRID(app->auth_form), app->password_entry, 1, 1, 1, 1);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    const char *labels[] = {"Đăng nhập", "Đăng ký"};
    const char *commands[] = {"LOGIN", "REGISTER"};
    for (int i = 0; i < 2; ++i) {
        GtkWidget *button = gtk_button_new_with_label(labels[i]);
        gtk_widget_set_name(button, commands[i]);
        g_object_set_data(G_OBJECT(button), "command", (gpointer)commands[i]);
        g_signal_connect(button, "clicked", G_CALLBACK(on_auth_clicked), app);
        gtk_box_pack_start(GTK_BOX(buttons), button, TRUE, TRUE, 0);
    }
    gtk_grid_attach(GTK_GRID(app->auth_form), buttons, 1, 2, 1, 1);
    gtk_box_pack_start(GTK_BOX(auth_page), app->auth_form, FALSE, FALSE, 0);
    gtk_stack_add_named(GTK_STACK(app->stack), auth_page, "auth");

    GtkWidget *main_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    app->notebook = gtk_notebook_new();
    events_build_pages(app);
    friends_build_pages(app);
    gtk_box_pack_start(GTK_BOX(main_page), app->notebook, TRUE, TRUE, 0);
    GtkWidget *notifications = gtk_expander_new("Thông báo từ máy chủ");
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_size_request(scroll, -1, 90);
    app->notification_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(app->notification_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(app->notification_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->notification_view), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), app->notification_view);
    gtk_container_add(GTK_CONTAINER(notifications), scroll);
    gtk_box_pack_start(GTK_BOX(main_page), notifications, FALSE, FALSE, 0);
    gtk_stack_add_named(GTK_STACK(app->stack), main_page, "main");

    app->status_label = gtk_label_new("Chưa kết nối máy chủ.");
    gtk_label_set_xalign(GTK_LABEL(app->status_label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(app->status_label), TRUE);
    gtk_box_pack_end(GTK_BOX(root), app->status_label, FALSE, FALSE, 0);
    gtk_widget_show_all(app->window);
    update_controls(app);
}

int main(int argc, char **argv)
{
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
    events_free(&app);
    friends_free(&app);
    return EXIT_SUCCESS;
}
