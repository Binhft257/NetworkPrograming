#ifndef EVENTS_H
#define EVENTS_H

#include "app.h"

/* The event pages share App's connection and request handling. */
void events_build_pages(App *app);
gboolean events_handle_response(App *app, const char *command, const cJSON *response);
void events_reset(App *app);
/* ID of the event selected in the list, or 0 when no row is selected. */
gint64 events_selected_id(App *app);
/* Put a row of extra buttons under the event list. */
void events_add_actions(App *app, GtkWidget *actions);
/* Ask the server for the event list again. */
void events_refresh(App *app);
/* Show the result of an action above the event list. */
void events_show_feedback(App *app, const char *text);
void events_free(App *app);

#endif
