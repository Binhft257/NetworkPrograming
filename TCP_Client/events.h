#ifndef EVENTS_H
#define EVENTS_H

#include "app.h"

void build_events(App *app);
void load_events(App *app);
void show_events(App *app, const cJSON *events);
void show_event(App *app, const cJSON *event);
void show_invite(App *app);

#endif
