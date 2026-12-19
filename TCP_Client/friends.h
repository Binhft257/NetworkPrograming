#ifndef FRIENDS_H
#define FRIENDS_H

#include "app.h"

void build_friends(App *app);
void load_pending(App *app);
void show_friends(App *app, const cJSON *friends);
void show_pending(App *app, const cJSON *items);
void notify_user(App *app, const cJSON *message);

#endif
