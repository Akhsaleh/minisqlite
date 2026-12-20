#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "db.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#define IS_TTY(fp) _isatty(_fileno(fp))
#else
#include <unistd.h>
#define IS_TTY(fp) isatty(fileno(fp))
#endif

static bool buffer_has_statement_end(const char *buf) {
    bool in_str = false;
    bool in_comment = false;
    for (const char *p = buf; *p != '\0'; p++) {
        if (in_comment) {
            if (*p == '\n') {
                in_comment = false;
            }
            continue;
        }
        if (in_str) {
            if (*p == '\'') {
                if (p[1] == '\'') {
                    p++;
                } else {
                    in_str = false;
                }
            }
            continue;
        }
        if (*p == '-' && p[1] == '-') {
            in_comment = true;
            p++;
            continue;
        }
        if (*p == '\'') {
            in_str = true;
            continue;
        }
        if (*p == ';') {
            return true;
        }
    }
    return false;
}

static bool is_blank(const char *s) {
    while (*s) {
        if (!isspace((unsigned char)*s)) {
            return false;
        }
        s++;
    }
    return true;
}

int main(int argc, char **argv) {
    const char *db_file = (argc >= 2) ? argv[1] : "minisqlite.db";
    bool interactive = IS_TTY(stdin) != 0;

    Database *db = NULL;
    DbStatus st = db_open(db_file, &db);
    if (st != DB_OK) {
        fprintf(stderr, "Failed to open database '%s': %s\n",
                db_file, db_status_str(st));
        return 1;
    }

    if (interactive) {
        printf("MiniSQLite v%s (embedded file: %s)\n",
               MINISQLITE_VERSION, db_file);
        printf("Type '.help' for commands, '.exit' to quit.\n");
    }

    char line[1024];
    char *accum = NULL;
    size_t accum_len = 0;
    size_t accum_cap = 0;
    bool should_exit = false;

    while (!should_exit) {
        if (interactive) {
            printf("%s", (accum_len == 0) ? "db > " : "  .. ");
            fflush(stdout);
        }
        if (!fgets(line, sizeof(line), stdin)) {
            break;
        }

        /* Execute dot-commands immediately when starting a fresh buffer */
        if (accum_len == 0) {
            const char *p = line;
            while (*p && isspace((unsigned char)*p)) {
                p++;
            }
            if (*p == '.') {
                (void)db_exec_with_exit(db, p, stdout, &should_exit);
                continue;
            }
            if (is_blank(line)) {
                continue;
            }
        }

        size_t llen = strlen(line);
        if (accum_len + llen + 1 > accum_cap) {
            size_t new_cap = (accum_cap == 0) ? 2048U : (accum_cap * 2U);
            while (new_cap < accum_len + llen + 1) {
                new_cap *= 2U;
            }
            char *tmp = (char *)realloc(accum, new_cap);
            if (!tmp) {
                fprintf(stderr, "Out of memory\n");
                break;
            }
            accum = tmp;
            accum_cap = new_cap;
        }
        memcpy(accum + accum_len, line, llen);
        accum_len += llen;
        accum[accum_len] = '\0';

        if (buffer_has_statement_end(accum)) {
            (void)db_exec_with_exit(db, accum, stdout, &should_exit);
            accum_len = 0;
            accum[0] = '\0';
        }
    }

    if (!should_exit && accum_len > 0 && !is_blank(accum)) {
        (void)db_exec_with_exit(db, accum, stdout, &should_exit);
    }

    free(accum);
    st = db_close(db);
    if (st != DB_OK) {
        fprintf(stderr, "Warning: error closing database: %s\n",
                db_status_str(st));
        return 1;
    }
    return 0;
}
