#ifndef DATABASE_H
#define DATABASE_H

#include <sqlite3.h>

/* Open an existing database and enable its foreign key rules. */
sqlite3 *database_open(const char *path);

#endif
