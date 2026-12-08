CC = gcc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L -DCJSON_NESTING_LIMIT=64 -Ithird_party/cjson
CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic
LDLIBS = -lsqlite3 -lsodium -lm

SOURCES = TCP_Server/server.c TCP_Server/session.c TCP_Server/protocol.c TCP_Server/database.c third_party/cjson/cJSON.c
HEADERS = TCP_Server/session.h TCP_Server/protocol.h TCP_Server/database.h third_party/cjson/cJSON.h

all: server client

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

clean:
	rm -f server client

.PHONY: all dependencies clean
