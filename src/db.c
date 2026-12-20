#include "db.h"
#include "executor.h"
#include "sql.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

const char *db_status_str(DbStatus status) {
    switch (status) {
        case DB_OK:                return "OK";
        case DB_ERR_IO:            return "I/O error";
        case DB_ERR_CORRUPT:       return "Corrupt database file";
        case DB_ERR_NOMEM:         return "Out of memory";
        case DB_ERR_SYNTAX:        return "SQL syntax error";
        case DB_ERR_NOT_FOUND:     return "Not found";
        case DB_ERR_EXISTS:        return "Already exists";
        case DB_ERR_DUPLICATE_KEY: return "Duplicate primary key";
        case DB_ERR_TYPE_MISMATCH: return "Type mismatch";
        case DB_ERR_LIMIT:         return "Engine limit reached";
        case DB_ERR_INVALID:       return "Invalid argument";
        default:                   return "Unknown error";
    }
}

DbStatus db_open(const char *filename, Database **out_db) {
    if (!filename || !out_db) {
        return DB_ERR_INVALID;
    }

    Database *db = (Database *)calloc(1, sizeof(Database));
    if (!db) {
        return DB_ERR_NOMEM;
    }

    DbStatus st = pager_open(filename, &db->pager);
    if (st != DB_OK) {
        free(db);
        return st;
    }

    if (db->pager->is_new_file) {
        uint32_t cat_page_id = INVALID_PAGE_ID;
        st = pager_alloc_page(db->pager, &cat_page_id);
        if (st != DB_OK || cat_page_id != 0U) {
            (void)pager_close(db->pager);
            free(db);
            return (st != DB_OK) ? st : DB_ERR_CORRUPT;
        }
        catalog_init(&db->catalog);
        st = catalog_save(db->pager, &db->catalog);
        if (st == DB_OK) {
            st = pager_flush_all(db->pager);
        }
    } else {
        st = catalog_load(db->pager, &db->catalog);
    }

    if (st != DB_OK) {
        (void)pager_close(db->pager);
        free(db);
        return st;
    }

    *out_db = db;
    return DB_OK;
}

static bool has_non_ws_or_comment(const char *start, const char *end) {
    const char *p = start;
    while (p < end) {
        if (isspace((unsigned char)*p)) {
            p++;
        } else if (p + 1 < end && p[0] == '-' && p[1] == '-') {
            while (p < end && *p != '\n') {
                p++;
            }
        } else {
            return true;
        }
    }
    return false;
}

static DbStatus exec_single_chunk(Database *db, const char *start,
                                  const char *end, FILE *out,
                                  bool *out_should_exit) {
    if (!has_non_ws_or_comment(start, end)) {
        return DB_OK;
    }
    size_t len = (size_t)(end - start);
    char *chunk = (char *)malloc(len + 1U);
    if (!chunk) {
        return DB_ERR_NOMEM;
    }
    memcpy(chunk, start, len);
    chunk[len] = '\0';

    Statement stmt;
    char err[256];
    DbStatus st = sql_parse(chunk, &stmt, err, sizeof(err));
    free(chunk);

    if (st != DB_OK) {
        if (out) {
            fprintf(out, "Syntax error: %s\n", err);
        }
        return st;
    }
    return execute_statement(db, &stmt, out, out_should_exit);
}

DbStatus db_exec_with_exit(Database *db, const char *sql, FILE *out,
                           bool *out_should_exit) {
    if (!db || !sql) {
        return DB_ERR_INVALID;
    }

    bool in_str = false;
    bool in_comment = false;
    const char *seg_start = sql;
    const char *p = sql;
    DbStatus last_status = DB_OK;

    while (*p != '\0') {
        if (in_comment) {
            if (*p == '\n') {
                in_comment = false;
            }
            p++;
            continue;
        }

        if (in_str) {
            if (*p == '\'') {
                if (p[1] == '\'') {
                    p += 2;
                    continue;
                }
                in_str = false;
            }
            p++;
            continue;
        }

        /* Handle dot-commands ending at newline or end-of-string */
        const char *trim = seg_start;
        while (trim < p && isspace((unsigned char)*trim)) {
            trim++;
        }
        if (trim == p && *p == '.') {
            const char *line_end = p;
            while (*line_end != '\0' && *line_end != '\n') {
                line_end++;
            }
            DbStatus st = exec_single_chunk(db, p, line_end, out,
                                            out_should_exit);
            if (st != DB_OK && last_status == DB_OK) {
                last_status = st;
            }
            if (out_should_exit && *out_should_exit) {
                return last_status;
            }
            p = (*line_end == '\n') ? (line_end + 1) : line_end;
            seg_start = p;
            continue;
        }

        if (*p == '-' && p[1] == '-') {
            in_comment = true;
            p += 2;
            continue;
        }
        if (*p == '\'') {
            in_str = true;
            p++;
            continue;
        }
        if (*p == ';') {
            DbStatus st = exec_single_chunk(db, seg_start, p + 1, out,
                                            out_should_exit);
            if (st != DB_OK && last_status == DB_OK) {
                last_status = st;
            }
            if (out_should_exit && *out_should_exit) {
                return last_status;
            }
            seg_start = p + 1;
        }
        p++;
    }

    if (seg_start < p && has_non_ws_or_comment(seg_start, p)) {
        DbStatus st = exec_single_chunk(db, seg_start, p, out, out_should_exit);
        if (st != DB_OK && last_status == DB_OK) {
            last_status = st;
        }
    }
    return last_status;
}

DbStatus db_exec(Database *db, const char *sql, FILE *out) {
    return db_exec_with_exit(db, sql, out, NULL);
}

DbStatus db_close(Database *db) {
    if (!db) {
        return DB_ERR_INVALID;
    }
    DbStatus st = DB_OK;
    if (db->pager) {
        st = catalog_save(db->pager, &db->catalog);
        DbStatus pst = pager_close(db->pager);
        db->pager = NULL;
        if (st == DB_OK) {
            st = pst;
        }
    }
    free(db);
    return st;
}
