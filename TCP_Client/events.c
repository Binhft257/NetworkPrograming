#include "events.h"

#include <stdio.h>
#include <string.h>

enum { EVENT_ID, EVENT_TITLE, EVENT_VISIBILITY, EVENT_COLUMNS };

struct EventsView {
    GtkListStore *store;
    GtkWidget *tree;
    GtkWidget *filter;
    GtkWidget *count_label;
    GtkWidget *feedback_label;
    GtkWidget *details;
    GtkWidget *list_page;
    GtkWidget *title;
    GtkWidget *calendar;
    GtkWidget *hour;
    GtkWidget *minute;
    GtkWidget *location;
    GtkWidget *visibility;
    GtkWidget *description;
};

static const char *event_string(const cJSON *event, const char *name)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(event, name);
    return cJSON_IsString(field) ? field->valuestring : "";
}

static void reset_create_form(EventsView *view)
{
    gtk_entry_set_text(GTK_ENTRY(view->title), "");
    gtk_entry_set_text(GTK_ENTRY(view->location), "");
    gtk_combo_box_set_active(GTK_COMBO_BOX(view->visibility), 0);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->description)), "", -1);

    GTimeZone *zone = g_time_zone_new_offset(7 * 60 * 60);
    GDateTime *now = g_date_time_new_now(zone);
    gtk_calendar_select_month(GTK_CALENDAR(view->calendar),
                              g_date_time_get_month(now) - 1, g_date_time_get_year(now));
    gtk_calendar_select_day(GTK_CALENDAR(view->calendar), g_date_time_get_day_of_month(now));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(view->hour), g_date_time_get_hour(now));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(view->minute), g_date_time_get_minute(now));
    g_date_time_unref(now);
    g_time_zone_unref(zone);
}

static void request_list(App *app)
{
    const char *filter = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->events->filter));
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || (strcmp(filter, "ALL") != 0 &&
        cJSON_AddStringToObject(data, "visibility", filter) == NULL)) {
        cJSON_Delete(data);
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
        return;
    }
    app_send_request(app, "LIST_EVENTS", data);
    cJSON_Delete(data);
}

static void on_refresh_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    gtk_label_set_text(GTK_LABEL(app->events->feedback_label), "");
    request_list(app);
}

static void request_details(App *app)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->events->tree));
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(selection, &model, &iter)) {
        app_set_status(app, "Hãy chọn một sự kiện trong danh sách.", TRUE);
        return;
    }

    gchar *id_text;
    gtk_tree_model_get(model, &iter, EVENT_ID, &id_text, -1);
    cJSON *data = cJSON_CreateObject();
    cJSON *id = cJSON_AddNumberToObject(data, "eventId", g_ascii_strtod(id_text, NULL));
    g_free(id_text);
    if (data == NULL || id == NULL) {
        cJSON_Delete(data);
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
        return;
    }
    app_send_request(app, "GET_EVENT", data);
    cJSON_Delete(data);
}

static void on_details_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    request_details(user_data);
}

static void on_row_activated(GtkTreeView *tree, GtkTreePath *path,
                              GtkTreeViewColumn *column, gpointer user_data)
{
    (void)tree;
    (void)path;
    (void)column;
    request_details(user_data);
}

static void on_create_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    App *app = user_data;
    EventsView *view = app->events;
    const char *title = gtk_entry_get_text(GTK_ENTRY(view->title));
    const char *location = gtk_entry_get_text(GTK_ENTRY(view->location));
    if (title[strspn(title, " \t\r\n")] == '\0' ||
        location[strspn(location, " \t\r\n")] == '\0') {
        app_set_status(app, "Hãy nhập tên sự kiện và địa điểm.", TRUE);
        return;
    }

    guint year, month, day;
    gtk_calendar_get_date(GTK_CALENDAR(view->calendar), &year, &month, &day);
    char start_at[32];
    /* GtkCalendar months start at zero; the wire format uses months 1 through 12. */
    snprintf(start_at, sizeof(start_at), "%04u-%02u-%02uT%02d:%02d:00+07:00",
             year, month + 1, day,
             gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(view->hour)),
             gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(view->minute)));

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->description));
    GtkTextIter first, last;
    gtk_text_buffer_get_bounds(buffer, &first, &last);
    gchar *description = gtk_text_buffer_get_text(buffer, &first, &last, FALSE);
    const char *visibility = gtk_combo_box_get_active_id(GTK_COMBO_BOX(view->visibility));
    cJSON *data = cJSON_CreateObject();
    if (data == NULL || cJSON_AddStringToObject(data, "title", title) == NULL ||
        cJSON_AddStringToObject(data, "startAt", start_at) == NULL ||
        cJSON_AddStringToObject(data, "location", location) == NULL ||
        cJSON_AddStringToObject(data, "visibility", visibility) == NULL ||
        cJSON_AddStringToObject(data, "description", description) == NULL) {
        app_set_status(app, "Không đủ bộ nhớ để tạo yêu cầu.", TRUE);
    } else {
        app_send_request(app, "CREATE_EVENT", data);
    }
    cJSON_Delete(data);
    g_free(description);
}

static void attach_field(GtkWidget *grid, int row, const char *name, GtkWidget *field)
{
    GtkWidget *label = gtk_label_new(name);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_widget_set_valign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), field, 1, row, 1, 1);
}

void events_build_pages(App *app)
{
    EventsView *view = g_new0(EventsView, 1);
    app->events = view;

    view->list_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(view->list_page), 12);
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(toolbar), gtk_label_new("Hiển thị:"), FALSE, FALSE, 0);
    view->filter = gtk_combo_box_text_new();
    gtk_widget_set_name(view->filter, "event-filter");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->filter), "ALL", "Tất cả sự kiện");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->filter), "PUBLIC", "Công khai");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->filter), "PRIVATE", "Riêng tư");
    gtk_combo_box_set_active(GTK_COMBO_BOX(view->filter), 0);
    gtk_box_pack_start(GTK_BOX(toolbar), view->filter, FALSE, FALSE, 0);
    GtkWidget *refresh = gtk_button_new_with_label("Tải danh sách");
    gtk_widget_set_name(refresh, "event-refresh");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_refresh_clicked), app);
    gtk_box_pack_start(GTK_BOX(toolbar), refresh, FALSE, FALSE, 0);
    GtkWidget *details_button = gtk_button_new_with_label("Xem chi tiết");
    g_signal_connect(details_button, "clicked", G_CALLBACK(on_details_clicked), app);
    gtk_box_pack_start(GTK_BOX(toolbar), details_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(view->list_page), toolbar, FALSE, FALSE, 0);

    view->feedback_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(view->feedback_label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(view->feedback_label), TRUE);
    gtk_box_pack_start(GTK_BOX(view->list_page), view->feedback_label, FALSE, FALSE, 0);
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(view->list_page), paned, TRUE, TRUE, 0);

    view->store = gtk_list_store_new(EVENT_COLUMNS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    view->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(view->store));
    gtk_widget_set_name(view->tree, "event-list");
    const char *headings[] = {"ID", "Tên sự kiện", "Loại"};
    for (int i = 0; i < EVENT_COLUMNS; ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            headings[i], renderer, "text", i, NULL);
        gtk_tree_view_column_set_resizable(column, TRUE);
        if (i == EVENT_TITLE) {
            gtk_tree_view_column_set_expand(column, TRUE);
            g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        }
        gtk_tree_view_append_column(GTK_TREE_VIEW(view->tree), column);
    }
    g_signal_connect(view->tree, "row-activated", G_CALLBACK(on_row_activated), app);
    GtkWidget *list_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(list_scroll), GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(list_scroll), view->tree);
    gtk_widget_set_size_request(list_scroll, 350, 240);
    gtk_paned_pack1(GTK_PANED(paned), list_scroll, TRUE, FALSE);

    view->details = gtk_text_view_new();
    gtk_widget_set_name(view->details, "event-detail-text");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view->details), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view->details), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view->details), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view->details), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view->details), 10);
    GtkWidget *detail_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(detail_scroll), view->details);
    gtk_widget_set_size_request(detail_scroll, 260, 240);
    gtk_paned_pack2(GTK_PANED(paned), detail_scroll, TRUE, FALSE);
    view->count_label = gtk_label_new("Chưa tải danh sách.");
    gtk_label_set_xalign(GTK_LABEL(view->count_label), 0);
    gtk_box_pack_start(GTK_BOX(view->list_page), view->count_label, FALSE, FALSE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook), view->list_page,
                             gtk_label_new("Danh sách sự kiện"));

    GtkWidget *create_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(create_scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(create_scroll), grid);
    view->title = gtk_entry_new();
    gtk_widget_set_name(view->title, "event-title");
    gtk_widget_set_hexpand(view->title, TRUE);
    attach_field(grid, 0, "Tên sự kiện", view->title);
    view->calendar = gtk_calendar_new();
    gtk_widget_set_name(view->calendar, "event-date");
    gtk_widget_set_halign(view->calendar, GTK_ALIGN_START);
    GtkWidget *date_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_valign(date_box, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(date_box), gtk_label_new("Ngày diễn ra"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(date_box), view->calendar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(date_box), gtk_label_new("Việt Nam (UTC+07:00)"), FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), date_box, 2, 0, 1, 4);
    GtkWidget *time_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    view->hour = gtk_spin_button_new_with_range(0, 23, 1);
    view->minute = gtk_spin_button_new_with_range(0, 59, 1);
    gtk_widget_set_name(view->hour, "event-hour");
    gtk_widget_set_name(view->minute, "event-minute");
    gtk_box_pack_start(GTK_BOX(time_box), view->hour, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(time_box), gtk_label_new("giờ"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(time_box), view->minute, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(time_box), gtk_label_new("phút"), FALSE, FALSE, 0);
    attach_field(grid, 3, "Giờ diễn ra", time_box);
    view->location = gtk_entry_new();
    gtk_widget_set_name(view->location, "event-location");
    attach_field(grid, 1, "Địa điểm", view->location);
    view->visibility = gtk_combo_box_text_new();
    gtk_widget_set_name(view->visibility, "event-visibility");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->visibility), "PUBLIC", "Công khai (PUBLIC)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view->visibility), "PRIVATE", "Riêng tư (PRIVATE)");
    attach_field(grid, 2, "Loại sự kiện", view->visibility);
    view->description = gtk_text_view_new();
    gtk_widget_set_name(view->description, "event-description");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view->description), GTK_WRAP_WORD_CHAR);
    GtkWidget *description_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_size_request(description_scroll, -1, 90);
    gtk_container_add(GTK_CONTAINER(description_scroll), view->description);
    attach_field(grid, 4, "Mô tả (không bắt buộc)", description_scroll);
    GtkWidget *create_button = gtk_button_new_with_label("Tạo sự kiện");
    gtk_widget_set_name(create_button, "event-create");
    gtk_widget_set_halign(create_button, GTK_ALIGN_START);
    g_signal_connect(create_button, "clicked", G_CALLBACK(on_create_clicked), app);
    gtk_grid_attach(GTK_GRID(grid), create_button, 1, 5, 1, 1);
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook), create_scroll,
                             gtk_label_new("Tạo sự kiện"));
    reset_create_form(view);
}

gboolean events_handle_response(App *app, const char *command, const cJSON *response)
{
    gboolean is_list = strcmp(command, "LIST_EVENTS") == 0;
    gboolean is_get = strcmp(command, "GET_EVENT") == 0;
    gboolean is_create = strcmp(command, "CREATE_EVENT") == 0;
    if (!is_list && !is_get && !is_create) {
        return FALSE;
    }
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(response, "code");
    if (!cJSON_IsNumber(code) || code->valueint != 200) {
        return TRUE;
    }
    EventsView *view = app->events;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "data");
    if ((is_list && !cJSON_IsArray(data)) || (!is_list && !cJSON_IsObject(data))) {
        app_set_status(app, "Dữ liệu sự kiện từ server không hợp lệ.", TRUE);
        return TRUE;
    }

    if (is_list) {
        gtk_list_store_clear(view->store);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->details)), "", -1);
        const cJSON *event;
        cJSON_ArrayForEach(event, data) {
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(event, "eventId");
            if (!cJSON_IsNumber(id)) {
                continue;
            }
            char id_text[32];
            snprintf(id_text, sizeof(id_text), "%.0f", id->valuedouble);
            const char *visibility = event_string(event, "visibility");
            GtkTreeIter iter;
            gtk_list_store_append(view->store, &iter);
            gtk_list_store_set(view->store, &iter,
                EVENT_ID, id_text, EVENT_TITLE, event_string(event, "title"),
                EVENT_VISIBILITY, strcmp(visibility, "PUBLIC") == 0 ? "Công khai" : "Riêng tư", -1);
        }
        gchar *count = g_strdup_printf("%d sự kiện. Chọn một dòng rồi bấm Xem chi tiết.",
                                       gtk_tree_model_iter_n_children(GTK_TREE_MODEL(view->store), NULL));
        gtk_label_set_text(GTK_LABEL(view->count_label), count);
        g_free(count);
    } else if (is_get) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "eventId");
        const cJSON *owner = cJSON_GetObjectItemCaseSensitive(data, "ownerId");
        if (!cJSON_IsNumber(id) || !cJSON_IsNumber(owner)) {
            app_set_status(app, "Thông tin chi tiết từ server không hợp lệ.", TRUE);
            return TRUE;
        }
        gchar *text = g_strdup_printf(
            "Sự kiện #%.0f\n\nTên: %s\nNgười tạo: %s (ID: %.0f)\nThời gian: %s\n"
            "Địa điểm: %s\nLoại: %s\n\nMô tả:\n%s",
            id->valuedouble, event_string(data, "title"),
            event_string(data, "ownerUsername"), owner->valuedouble,
            event_string(data, "startAt"), event_string(data, "location"),
            strcmp(event_string(data, "visibility"), "PUBLIC") == 0 ? "Công khai" : "Riêng tư",
            event_string(data, "description"));
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->details)), text, -1);
        g_free(text);
    } else {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "eventId");
        if (!cJSON_IsNumber(id)) {
            app_set_status(app, "Server chưa trả ID sự kiện vừa tạo.", TRUE);
            return TRUE;
        }
        gchar *message = g_strdup_printf("Đã tạo sự kiện #%.0f.", id->valuedouble);
        gtk_label_set_text(GTK_LABEL(view->feedback_label), message);
        app_set_status(app, message, FALSE);
        g_free(message);
        reset_create_form(view);
        gtk_notebook_set_current_page(GTK_NOTEBOOK(app->notebook),
            gtk_notebook_page_num(GTK_NOTEBOOK(app->notebook), view->list_page));
        request_list(app);
    }
    return TRUE;
}

gint64 events_selected_id(App *app)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(app->events->tree));
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(selection, &model, &iter)) {
        return 0;
    }
    gchar *id_text;
    gtk_tree_model_get(model, &iter, EVENT_ID, &id_text, -1);
    gint64 id = g_ascii_strtoll(id_text, NULL, 10);
    g_free(id_text);
    return id;
}

void events_add_actions(App *app, GtkWidget *actions)
{
    gtk_box_pack_start(GTK_BOX(app->events->list_page), actions, FALSE, FALSE, 0);
}

void events_refresh(App *app)
{
    request_list(app);
}

void events_show_feedback(App *app, const char *text)
{
    gtk_label_set_text(GTK_LABEL(app->events->feedback_label), text);
}

void events_reset(App *app)
{
    EventsView *view = app->events;
    gtk_list_store_clear(view->store);
    gtk_combo_box_set_active(GTK_COMBO_BOX(view->filter), 0);
    gtk_label_set_text(GTK_LABEL(view->count_label), "Chưa tải danh sách.");
    gtk_label_set_text(GTK_LABEL(view->feedback_label), "");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view->details)), "", -1);
    reset_create_form(view);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(app->notebook),
        gtk_notebook_page_num(GTK_NOTEBOOK(app->notebook), view->list_page));
}

void events_free(App *app)
{
    if (app->events != NULL) {
        g_object_unref(app->events->store);
        g_free(app->events);
        app->events = NULL;
    }
}
