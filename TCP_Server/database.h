#ifndef DATABASE_H
#define DATABASE_H

#include <sqlite3.h>

/* Open an existing database and enable its foreign key rules. */
sqlite3 *database_open(const char *path);

/* Returns SQLITE_OK, SQLITE_CONSTRAINT_UNIQUE for a duplicate username,
 * or another SQLite error code.
 * The caller validates input and hashes the password before calling. */
int database_create_user(sqlite3 *db, const char *username,
                         const char *password_hash);

#endif
