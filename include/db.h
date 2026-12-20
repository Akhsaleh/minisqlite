#ifndef MINISQLITE_DB_H
#define MINISQLITE_DB_H

#include "catalog.h"
#include "common.h"
#include "pager.h"

typedef struct {
    Pager       *pager;
    CatalogPage  catalog;
    uint64_t     index_lookups;
    uint64_t     full_scans;
} Database;

/* Public embedded SQL database API */
DbStatus db_open(const char *filename, Database **out_db);
DbStatus db_exec(Database *db, const char *sql, FILE *out);
DbStatus db_exec_with_exit(Database *db, const char *sql, FILE *out,
                           bool *out_should_exit);
DbStatus db_close(Database *db);

#endif /* MINISQLITE_DB_H */
