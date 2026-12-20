#include "events.h"
#include <stdio.h>

static const char *visibility(const cJSON *event)
{
    return !strcmp(get_text(event, "visibility"), "PUBLIC") ? "Public" : "Private";
}

void load_events(App *app)
{
    const char *kind = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->filter));
    cJSON *data = cJSON_CreateObject();
    if (strcmp(kind, "ALL")) cJSON_AddStringToObject(data, "visibility", kind);
    send_request(app, "LIST_EVENTS", data);
}

void show_events(App *app, const cJSON *events)
{
    gint64 selected = app->event_id ? app->event_id : selected_id(app, EVENTS);
    app->event_id = 0;
    gtk_list_store_clear(list_store(app, EVENTS));
    const cJSON *event;
    cJSON_ArrayForEach(event, events) {
        gint64 id = get_id(event, "eventId");
        add_row(app, EVENTS, id, get_text(event, "title"), visibility(event), selected);
    }
}

static void save_event(GtkWidget *dialog, int choice, App *app)
{
    if (choice != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(dialog);
        return;
    }
    const char *title = gtk_entry_get_text(GTK_ENTRY(app->title));
    const char *place = gtk_entry_get_text(GTK_ENTRY(app->location));
    if (!title[strspn(title, " \t\r\n")] || !place[strspn(place, " \t\r\n")]) {
        gtk_label_set_text(GTK_LABEL(app->form_error), "Enter an event name and location.");
        return;
    }

    guint year, month, day;
    gtk_calendar_get_date(GTK_CALENDAR(app->calendar), &year, &month, &day);
    char time[32];
    /* Keep seconds and the original time zone when editing. */
    const char *suffix = app->original ? get_text(app->original, "startAt") + 16 : ":00+07:00";
    snprintf(time, sizeof(time), "%04u-%02u-%02uT%02d:%02d%s", year, month + 1, day,
             gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->hour)),
             gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->minute)), suffix);

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->description));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gchar *description = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    const char *kind = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->visibility));
    const char *keys[] = {"title", "location", "startAt", "visibility", "description"};
    const char *values[] = {title, place, time, kind, description};
    cJSON *data = cJSON_CreateObject();
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (!app->original || strcmp(get_text(app->original, keys[i]), values[i])) {
            cJSON_AddStringToObject(data, keys[i], values[i]);
        }
    }
    g_free(description);
    if (!cJSON_GetArraySize(data)) {
        cJSON_Delete(data);
        gtk_label_set_text(GTK_LABEL(app->form_error), "No changes to save.");
        return;
    }
    if (app->original) cJSON_AddNumberToObject(data, "eventId", get_id(app->original, "eventId"));
    const char *filter = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->filter));
    gboolean hidden = strcmp(filter, "ALL") && strcmp(filter, kind);
    if (send_request(app, app->original ? "UPDATE_EVENT" : "CREATE_EVENT", data)) {
        app->reset_filter = hidden;
        gtk_widget_destroy(dialog);
    } else if (app->dialog) {
        gtk_label_set_text(GTK_LABEL(app->form_error), gtk_label_get_text(GTK_LABEL(app->status_label)));
    }
}

static void event_form(App *app, const cJSON *event)
{
    GTimeZone *zone = g_time_zone_new_offset(7 * 3600);
    GDateTime *now = g_date_time_new_now(zone);
    gchar *time = event ? g_strdup(get_text(event, "startAt")) :
                          g_date_time_format(now, "%Y-%m-%dT%H:%M:00+07:00");
    g_date_time_unref(now);
    g_time_zone_unref(zone);
    unsigned year, month, day, hour, minute;
    if (strlen(time) != 25 || sscanf(time, "%4u-%2u-%2uT%2u:%2u",
        &year, &month, &day, &hour, &minute) != 5) {
        status(app, "Invalid event time.");
        g_free(time);
        return;
    }
    if (event) {
        app->original = cJSON_Duplicate(event, TRUE);
        if (!app->original) {
            g_free(time);
            status(app, "Not enough memory to edit the event.");
            return;
        }
    }
    GtkWidget *grid = form(app, event ? "Edit event" : "Create event", "Save", G_CALLBACK(save_event));
    app->title = field(grid, 0, "Event name", gtk_entry_new());
    app->location = field(grid, 1, "Location", gtk_entry_new());
    gtk_entry_set_text(GTK_ENTRY(app->title), get_text(event, "title"));
    gtk_entry_set_text(GTK_ENTRY(app->location), get_text(event, "location"));
    app->calendar = field(grid, 2, "Date", gtk_calendar_new());
    gtk_calendar_select_month(GTK_CALENDAR(app->calendar), month - 1, year);
    gtk_calendar_select_day(GTK_CALENDAR(app->calendar), day);
    GtkWidget *clock = field(grid, 3, "Time", gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    app->hour = gtk_spin_button_new_with_range(0, 23, 1);
    app->minute = gtk_spin_button_new_with_range(0, 59, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->hour), hour);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(app->minute), minute);
    gtk_container_add(GTK_CONTAINER(clock), app->hour);
    gtk_container_add(GTK_CONTAINER(clock), gtk_label_new(":"));
    gtk_container_add(GTK_CONTAINER(clock), app->minute);
    gtk_container_add(GTK_CONTAINER(clock), gtk_label_new(time + 19));
    g_free(time);
    app->visibility = field(grid, 4, "Visibility", gtk_combo_box_text_new());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->visibility), "PUBLIC", "Public");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->visibility), "PRIVATE", "Private");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app->visibility), event ? get_text(event, "visibility") : "PUBLIC");
    GtkWidget *scroll = field(grid, 5, "Description", gtk_scrolled_window_new(NULL, NULL));
    gtk_widget_set_size_request(scroll, 300, 70);
    app->description = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->description), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), app->description);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->description)),
                             get_text(event, "description"), -1);
    gtk_widget_show_all(app->dialog);
}

static void close_details(GtkWidget *dialog, int choice, App *app)
{
    (void)choice;
    (void)app;
    gtk_widget_destroy(dialog);
}

void show_event(App *app, const cJSON *event)
{
    if (app->editing) {
        if (get_id(event, "ownerId") != app->user_id) {
            status(app, "Only the event owner can edit this event.");
            return;
        }
        event_form(app, event);
        return;
    }
    GtkWidget *grid = form(app, "Event details", NULL, G_CALLBACK(close_details));
    gchar *text = g_strdup_printf("#%lld  %s\nCreated by: %s (#%lld)\nTime: %s\n"
        "Location: %s\nVisibility: %s\n\n%s", (long long)get_id(event, "eventId"),
        get_text(event, "title"), get_text(event, "ownerUsername"), (long long)get_id(event, "ownerId"),
        get_text(event, "startAt"), get_text(event, "location"), visibility(event), get_text(event, "description"));
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_size_request(scroll, 410, 250);
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text, -1);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_container_add(GTK_CONTAINER(grid), scroll);
    g_free(text);
    gtk_widget_show_all(app->dialog);
}

static void confirm_action(GtkWidget *dialog, int choice, App *app)
{
    if (choice == GTK_RESPONSE_ACCEPT) {
        cJSON *data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "eventId", app->event_id);
        if (app->invitee) {
            GtkTreeIter iter;
            gint64 id;
            if (!gtk_combo_box_get_active_iter(GTK_COMBO_BOX(app->invitee), &iter)) {
                cJSON_Delete(data);
                return;
            }
            gtk_tree_model_get(GTK_TREE_MODEL(list_store(app, FRIENDS)), &iter, 0, &id, -1);
            cJSON_AddNumberToObject(data, "friendId", id);
            send_request(app, "INVITE_TO_EVENT", data);
        } else {
            send_request(app, "DELETE_EVENT", data);
        }
    }
    if (app->dialog) gtk_widget_destroy(dialog);
}

void show_invite(App *app)
{
    GtkTreeModel *friends = GTK_TREE_MODEL(list_store(app, FRIENDS));
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter_first(friends, &iter)) {
        status(app, "You have no friends to invite.");
        return;
    }
    GtkWidget *grid = form(app, "Invite a friend", "Send invitation", G_CALLBACK(confirm_action));
    app->invitee = field(grid, 0, "Friend", gtk_combo_box_new_with_model(friends));
    GtkCellRenderer *cell = gtk_cell_renderer_text_new();
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(app->invitee), cell, TRUE);
    gtk_cell_layout_set_attributes(GTK_CELL_LAYOUT(app->invitee), cell, "text", 1, NULL);
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->invitee), 0);
    gtk_widget_show_all(app->dialog);
}

static void event_action(GtkWidget *widget, App *app)
{
    const char *command = gtk_widget_get_name(widget);
    if (!strcmp(command, "CREATE_EVENT")) {
        event_form(app, NULL);
        return;
    }
    gint64 id = selected_id(app, EVENTS);
    if (!id) {
        status(app, "Select an event from the list.");
        return;
    }
    if (!strcmp(command, "INVITE_TO_EVENT")) {
        app->event_id = id;
        app->inviting = send_request(app, "LIST_FRIENDS", cJSON_CreateObject());
    } else if (!strcmp(command, "DELETE_EVENT")) {
        app->event_id = id;
        app->invitee = NULL;
        GtkWidget *grid = form(app, "Delete event", "Delete", G_CALLBACK(confirm_action));
        gchar *text = g_strdup_printf("Delete event #%lld? This cannot be undone.", (long long)app->event_id);
        gtk_container_add(GTK_CONTAINER(grid), gtk_label_new(text));
        g_free(text);
        gtk_widget_show_all(app->dialog);
    } else {
        cJSON *data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "eventId", id);
        app->editing = !strcmp(command, "UPDATE_EVENT");
        send_request(app, app->editing ? "GET_EVENT" : command, data);
    }
}

void build_events(App *app)
{
    GtkWidget *events = page(app, "Events");
    GtkWidget *bar = row(events);
    app->filter = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->filter), "ALL", "All events");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->filter), "PUBLIC", "Public");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->filter), "PRIVATE", "Private");
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->filter), 0);
    gtk_container_add(GTK_CONTAINER(bar), app->filter);
    g_signal_connect(app->filter, "changed", G_CALLBACK(on_refresh), app);
    button(bar, "Refresh", "LIST_EVENTS", G_CALLBACK(on_refresh), app);
    button(bar, "Create event", "CREATE_EVENT", G_CALLBACK(event_action), app);
    make_list(app, EVENTS, events, "Event name");
    bar = row(events);
    button(bar, "Details", "GET_EVENT", G_CALLBACK(event_action), app);
    button(bar, "Join", "REQUEST_JOIN_EVENT", G_CALLBACK(event_action), app);
    button(bar, "Invite friends", "INVITE_TO_EVENT", G_CALLBACK(event_action), app);
    button(bar, "Edit", "UPDATE_EVENT", G_CALLBACK(event_action), app);
    button(bar, "Delete", "DELETE_EVENT", G_CALLBACK(event_action), app);
}
