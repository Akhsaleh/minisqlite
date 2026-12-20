#ifndef MINISQLITE_EXECUTOR_H
#define MINISQLITE_EXECUTOR_H

#include "db.h"
#include "sql.h"

DbStatus execute_statement(Database *db, const Statement *stmt,
                           FILE *out, bool *out_should_exit);

#endif /* MINISQLITE_EXECUTOR_H */
