#ifndef EVENTS_H
#define EVENTS_H

#include "app.h"

/* The event pages share App's connection and request handling. */
void events_build_pages(App *app);
gboolean events_handle_response(App *app, const char *command, const cJSON *response);
void events_reset(App *app);
void events_free(App *app);

#endif
