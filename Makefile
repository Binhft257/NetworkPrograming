CC = gcc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L -DCJSON_NESTING_LIMIT=64 -Ithird_party/cjson
CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic
LDLIBS = -lsqlite3 -lsodium -lm

SOURCES = TCP_Server/server.c TCP_Server/session.c TCP_Server/online.c \
          $(wildcard TCP_Server/protocol/*.c TCP_Server/database/*.c) third_party/cjson/cJSON.c
HEADERS = TCP_Server/session.h TCP_Server/online.h \
          TCP_Server/protocol/protocol.h TCP_Server/database/database.h third_party/cjson/cJSON.h

GUI_SOURCES = TCP_Client/gui.c TCP_Client/network.c TCP_Client/events.c TCP_Client/friends.c third_party/cjson/cJSON.c
GUI_HEADERS = TCP_Client/app.h TCP_Client/network.h TCP_Client/events.h TCP_Client/friends.h third_party/cjson/cJSON.h

all: server client client_gui

# Install missing development libraries on Ubuntu before building the server.
dependencies:
	@if [ ! -f /usr/include/sqlite3.h ] || [ ! -f /usr/include/sodium.h ]; then \
		sudo apt-get update && \
		sudo apt-get install -y libsqlite3-dev libsodium-dev; \
	fi

server: $(SOURCES) $(HEADERS) | dependencies
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread -o $@ $(SOURCES) $(LDLIBS)

client: TCP_Client/client.c third_party/cjson/cJSON.c third_party/cjson/cJSON.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ TCP_Client/client.c third_party/cjson/cJSON.c -lm

gui-dependencies:
	@if ! pkg-config --exists gtk+-3.0 2>/dev/null; then \
		sudo apt-get update && \
		sudo apt-get install -y pkg-config libgtk-3-dev; \
	fi

client_gui: $(GUI_SOURCES) $(GUI_HEADERS) | gui-dependencies
	$(CC) $(CPPFLAGS) $(CFLAGS) $$(pkg-config --cflags gtk+-3.0) -o $@ $(GUI_SOURCES) $$(pkg-config --libs gtk+-3.0) -lm

clean:
	rm -f server client client_gui

.PHONY: all dependencies gui-dependencies clean
