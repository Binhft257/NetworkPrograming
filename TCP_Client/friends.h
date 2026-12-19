#ifndef FRIENDS_H
#define FRIENDS_H

#include "app.h"

/* Pages for friends, invitations and join requests, and the buttons that act
 * on the event selected in the event list. Build after events_build_pages. */
void friends_build_pages(App *app);
/* gui.c passes only 200 responses. Returns FALSE for commands of other pages. */
gboolean friends_handle_response(App *app, const char *command, const cJSON *response);
void friends_reset(App *app);
void friends_free(App *app);

#endif
