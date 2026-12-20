#include "btree.h"
#include "db.h"
#include "table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg) do {                                           \
    if (cond) {                                                         \
        g_passed++;                                                     \
    } else {                                                            \
        g_failed++;                                                     \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
    }                                                                   \
} while (0)

static DbStatus exec_capture(Database *db, const char *sql,
                             char *buf, size_t buf_sz) {
    FILE *tmp = tmpfile();
    if (!tmp) {
        return db_exec(db, sql, NULL);
    }
    DbStatus st = db_exec(db, sql, tmp);
    fflush(tmp);
    rewind(tmp);
    size_t n = fread(buf, 1, buf_sz - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);
    return st;
}

static void test_crud_and_queries(void) {
    const char *path = "test_crud.db";
    (void)remove(path);

    Database *db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "open new crud db");

    char out[4096];

    /* 1. CREATE TABLE (with and without PK), .tables, .schema */
    CHECK(exec_capture(db,
        "CREATE TABLE users (id INT PRIMARY KEY, name TEXT, score FLOAT);",
        out, sizeof(out)) == DB_OK, "create users table");
    CHECK(exec_capture(db,
        "CREATE TABLE logs (code INT, msg TEXT);",
        out, sizeof(out)) == DB_OK, "create logs table without PK");
    CHECK(exec_capture(db, ".tables", out, sizeof(out)) == DB_OK &&
          strstr(out, "users") && strstr(out, "logs"), ".tables lists both");
    CHECK(exec_capture(db, ".schema users", out, sizeof(out)) == DB_OK &&
          strstr(out, "PRIMARY KEY"), ".schema shows PRIMARY KEY");

    /* 2. INSERT & SELECT including negative ints, floats, quotes, semicolons */
    CHECK(exec_capture(db,
        "INSERT INTO users VALUES (10, 'Ali''s Note; ok', 91.5);"
        "INSERT INTO users VALUES (-5, 'Sara', 88);"
        "INSERT INTO users VALUES (20, 'Omar', 95.25);"
        "INSERT INTO users VALUES (15, 'Nour', 79.0);",
        out, sizeof(out)) == DB_OK, "insert 4 rows incl. escapes & semicolons");

    CHECK(exec_capture(db, "SELECT * FROM users;", out, sizeof(out)) == DB_OK &&
          strstr(out, "Ali's Note; ok") && strstr(out, "-5") &&
          strstr(out, "(4 rows)"), "SELECT * returns all 4 rows");

    CHECK(exec_capture(db, "SELECT name FROM users WHERE id = 10;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Ali's Note; ok") && !strstr(out, "Sara"),
        "projection + PK WHERE");

    /* 3. Duplicate primary key rejected */
    CHECK(exec_capture(db, "INSERT INTO users VALUES (10, 'Dup', 1.0);",
        out, sizeof(out)) == DB_ERR_DUPLICATE_KEY,
        "duplicate PK insert rejected");

    /* 4. WHERE operators: =, !=, <, <=, >, >=, AND, OR, int-vs-float */
    CHECK(exec_capture(db, "SELECT name FROM users WHERE score >= 90;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Ali's Note; ok") && strstr(out, "Omar") &&
        !strstr(out, "Sara") && !strstr(out, "Nour"),
        "WHERE float >= int coercion");
    CHECK(exec_capture(db, "SELECT name FROM users WHERE id != 10 AND score < 90;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Sara") && strstr(out, "Nour") && !strstr(out, "Omar"),
        "WHERE != AND <");
    CHECK(exec_capture(db, "SELECT name FROM users WHERE id = -5 OR id = 20;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Sara") && strstr(out, "Omar") && !strstr(out, "Nour"),
        "WHERE OR");
    CHECK(exec_capture(db, "SELECT name FROM users WHERE name > 'O';",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Sara") && strstr(out, "Omar") && !strstr(out, "Nour"),
        "WHERE TEXT >");
    CHECK(exec_capture(db, "SELECT id FROM users WHERE id <= 10 AND id > -5;",
        out, sizeof(out)) == DB_OK && strstr(out, "(1 row)"),
        "WHERE <= AND >");

    /* 5. ORDER BY ASC/DESC on INT, FLOAT, TEXT and LIMIT */
    CHECK(exec_capture(db,
        "SELECT name FROM users ORDER BY score DESC LIMIT 2;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Omar") && strstr(out, "Ali's Note; ok") &&
        !strstr(out, "Sara") && strstr(out, "(2 rows)"),
        "ORDER BY score DESC LIMIT 2");
    CHECK(exec_capture(db,
        "SELECT id FROM users ORDER BY id ASC;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "-5") < strstr(out, "10") &&
        strstr(out, "10") < strstr(out, "15") &&
        strstr(out, "15") < strstr(out, "20"),
        "ORDER BY id ASC ordering");
    CHECK(exec_capture(db,
        "SELECT name FROM users ORDER BY name DESC;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Sara") < strstr(out, "Omar") &&
        strstr(out, "Omar") < strstr(out, "Nour"),
        "ORDER BY name DESC ordering");

    /* 6. UPDATE (non-PK, PK change, duplicate PK rejection) */
    CHECK(exec_capture(db,
        "UPDATE users SET score = 99.5, name = 'Sara K' WHERE id = -5;",
        out, sizeof(out)) == DB_OK && strstr(out, "1 row updated"),
        "UPDATE non-PK columns");
    CHECK(exec_capture(db,
        "UPDATE users SET id = 20 WHERE id = 15;",
        out, sizeof(out)) == DB_ERR_DUPLICATE_KEY,
        "UPDATE to existing PK rejected");
    CHECK(exec_capture(db,
        "UPDATE users SET id = 25 WHERE id = 15;",
        out, sizeof(out)) == DB_OK,
        "UPDATE PK value to unused key");
    CHECK(exec_capture(db,
        "SELECT name FROM users WHERE id = 15;",
        out, sizeof(out)) == DB_OK && strstr(out, "(0 rows)"),
        "old PK removed from index");
    CHECK(exec_capture(db,
        "SELECT name FROM users WHERE id = 25;",
        out, sizeof(out)) == DB_OK && strstr(out, "Nour"),
        "new PK found in index");

    /* 7. DELETE, slot reuse, and re-inserting deleted PK */
    uint32_t pages_before = db->pager->num_pages;
    CHECK(exec_capture(db, "DELETE FROM users WHERE id = 25;",
        out, sizeof(out)) == DB_OK && strstr(out, "1 row deleted"),
        "DELETE single row by PK");
    CHECK(exec_capture(db, "INSERT INTO users VALUES (25, 'Nour Reborn', 85.0);",
        out, sizeof(out)) == DB_OK,
        "re-insert previously deleted PK");
    CHECK(db->pager->num_pages == pages_before,
        "deleted slot reused without growing file");

    /* 8. Persistence across close + reopen */
    CHECK(db_close(db) == DB_OK, "close crud db");
    db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "reopen crud db");
    CHECK(exec_capture(db, "SELECT * FROM users WHERE id = 25;",
        out, sizeof(out)) == DB_OK && strstr(out, "Nour Reborn"),
        "B-Tree index and row survive close/reopen");
    CHECK(exec_capture(db, "SELECT * FROM users;",
        out, sizeof(out)) == DB_OK &&
        strstr(out, "Sara K") && strstr(out, "(4 rows)"),
        "all updated rows survive close/reopen");

    /* Delete all rows from logs + insert to ensure full table delete works */
    CHECK(exec_capture(db,
        "INSERT INTO logs VALUES (1, 'boot'); INSERT INTO logs VALUES (2, 'ok');"
        "DELETE FROM logs;",
        out, sizeof(out)) == DB_OK, "DELETE all rows from unindexed table");
    CHECK(exec_capture(db, "SELECT * FROM logs;",
        out, sizeof(out)) == DB_OK && strstr(out, "(0 rows)"),
        "logs table empty after DELETE");

    /* Error handling & DROP TABLE */
    CHECK(exec_capture(db, "SELEC * FROM users;", out, sizeof(out)) == DB_ERR_SYNTAX,
        "invalid SQL syntax error");
    CHECK(exec_capture(db, "SELECT * FROM nope;", out, sizeof(out)) == DB_ERR_NOT_FOUND,
        "missing table error");
    CHECK(exec_capture(db, "INSERT INTO users VALUES (99, 'short');",
        out, sizeof(out)) == DB_ERR_TYPE_MISMATCH,
        "wrong column count error");
    CHECK(exec_capture(db, "INSERT INTO users VALUES ('bad', 'x', 1.0);",
        out, sizeof(out)) == DB_ERR_TYPE_MISMATCH,
        "type mismatch error");
    CHECK(exec_capture(db, "DROP TABLE logs;", out, sizeof(out)) == DB_OK,
        "DROP TABLE logs");
    CHECK(exec_capture(db, "SELECT * FROM logs;", out, sizeof(out)) == DB_ERR_NOT_FOUND,
        "dropped table no longer found");

    CHECK(db_close(db) == DB_OK, "final close crud db");
    (void)remove(path);
}

static void test_btree_stress_and_fastpath(void) {
    const char *path = "test_btree.db";
    (void)remove(path);

    const int N = 600;
    int keys[600];
    for (int i = 0; i < N; i++) {
        keys[i] = i + 1;
    }
    /* Deterministic Fisher-Yates shuffle */
    uint32_t seed = 424242U;
    for (int i = N - 1; i > 0; i--) {
        seed = seed * 1664525U + 1013904223U;
        int j = (int)(seed % (uint32_t)(i + 1));
        int tmp = keys[i];
        keys[i] = keys[j];
        keys[j] = tmp;
    }

    Database *db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "open btree stress db");
    CHECK(db_exec(db,
        "CREATE TABLE items (id INT PRIMARY KEY, label TEXT, val FLOAT);",
        NULL) == DB_OK, "create items table");

    char sql[128];
    char out[2048];
    bool all_inserted = true;
    for (int i = 0; i < N; i++) {
        snprintf(sql, sizeof(sql),
                 "INSERT INTO items VALUES (%d, 'item_%d', %.2f);",
                 keys[i], keys[i], (double)keys[i] * 1.5);
        if (db_exec(db, sql, NULL) != DB_OK) {
            all_inserted = false;
            break;
        }
    }
    CHECK(all_inserted, "insert 600 shuffled rows into B-Tree table");

    TableSchema *s = catalog_find_table(&db->catalog, "items");
    CHECK(s != NULL && s->row_count == (uint32_t)N, "row_count == 600");
    uint32_t h = btree_height(db->pager, s->btree_root_page);
    CHECK(h >= 2U, "B-Tree height >= 2 after 600 inserts");

    uint64_t look_before = db->index_lookups;
    uint64_t scan_before = db->full_scans;
    int probes[] = {1, 47, 150, 301, 499, 600};
    int nprobes = (int)(sizeof(probes) / sizeof(probes[0]));
    for (int p = 0; p < nprobes; p++) {
        snprintf(sql, sizeof(sql), "SELECT * FROM items WHERE id = %d;", probes[p]);
        char expected[32];
        snprintf(expected, sizeof(expected), "item_%d", probes[p]);
        CHECK(exec_capture(db, sql, out, sizeof(out)) == DB_OK &&
              strstr(out, expected) != NULL, "index lookup finds row");
    }
    CHECK(db->index_lookups == look_before + (uint64_t)nprobes,
        "all 6 PK lookups used B-Tree fast path");
    CHECK(db->full_scans == scan_before,
        "PK lookups triggered zero full scans");

    /* Verify persistence across reopen */
    CHECK(db_close(db) == DB_OK, "close btree db");
    db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "reopen btree db");

    s = catalog_find_table(&db->catalog, "items");
    uint32_t h_reopen = s ? btree_height(db->pager, s->btree_root_page) : 0U;
    CHECK(h_reopen == h, "B-Tree height preserved after reopen");

    int ok_count = 0;
    for (int k = 1; k <= N; k += 25) {
        snprintf(sql, sizeof(sql), "SELECT label FROM items WHERE id = %d;", k);
        char expected[32];
        snprintf(expected, sizeof(expected), "item_%d", k);
        if (exec_capture(db, sql, out, sizeof(out)) == DB_OK &&
            strstr(out, expected) != NULL) {
            ok_count++;
        }
    }
    CHECK(ok_count == (N / 25), "sampled PK lookups succeed after reopen");

    printf("  [B-Tree Stress] rows=%d, pages=%u, btree_height=%u, "
           "index_lookups=%llu, full_scans=%llu\n",
           N, db->pager->num_pages, h_reopen,
           (unsigned long long)db->index_lookups,
           (unsigned long long)db->full_scans);

    CHECK(db_close(db) == DB_OK, "final close btree db");
    (void)remove(path);
}

static void test_lru_cache_eviction(void) {
    const char *path = "test_lru.db";
    (void)remove(path);

    Database *db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "open lru test db");
    CHECK(db_exec(db,
        "CREATE TABLE wide ("
        "  id INT PRIMARY KEY,"
        "  c1 TEXT, c2 TEXT, c3 TEXT, c4 TEXT, c5 TEXT, c6 TEXT"
        ");", NULL) == DB_OK, "create wide table");

    /* 750 wide rows (~392 B each -> 10 rows/page -> 75+ data pages > 64 frames) */
    const int N = 750;
    char sql[512];
    bool ok = true;
    for (int i = 1; i <= N; i++) {
        snprintf(sql, sizeof(sql),
                 "INSERT INTO wide VALUES (%d,"
                 "'alpha_%04d', 'beta_%04d', 'gamma_%04d',"
                 "'delta_%04d', 'epsilon_%04d', 'zeta_%04d');",
                 i, i, i, i, i, i, i);
        if (db_exec(db, sql, NULL) != DB_OK) {
            ok = false;
            break;
        }
    }
    CHECK(ok, "insert 750 wide rows exceeding 64-frame LRU cache");
    CHECK(db->pager->num_pages > CACHE_CAPACITY,
        "database exceeds CACHE_CAPACITY (64 pages)");
    CHECK(db->pager->stats.evictions > 0,
        "LRU cache evictions triggered");

    uint64_t evictions = db->pager->stats.evictions;
    uint64_t hits = db->pager->stats.cache_hits;
    uint64_t misses = db->pager->stats.cache_misses;
    uint32_t pages = db->pager->num_pages;
    double hit_rate = (hits + misses > 0)
        ? (100.0 * (double)hits / (double)(hits + misses))
        : 0.0;

    /* Close and reopen to confirm zero corruption across evictions */
    CHECK(db_close(db) == DB_OK, "close lru db");
    db = NULL;
    CHECK(db_open(path, &db) == DB_OK, "reopen lru db");

    char out[2048];
    int verified = 0;
    for (int i = 1; i <= N; i += 37) {
        snprintf(sql, sizeof(sql), "SELECT * FROM wide WHERE id = %d;", i);
        char exp1[32], exp2[32];
        snprintf(exp1, sizeof(exp1), "alpha_%04d", i);
        snprintf(exp2, sizeof(exp2), "zeta_%04d", i);
        if (exec_capture(db, sql, out, sizeof(out)) == DB_OK &&
            strstr(out, exp1) && strstr(out, exp2)) {
            verified++;
        }
    }
    int expected_checks = ((N - 1) / 37) + 1;
    CHECK(verified == expected_checks,
        "zero corruption verified across evicted wide pages");

    CHECK(db_exec(db, "SELECT id FROM wide;", NULL) == DB_OK,
        "full table scan after eviction succeeds");
    TableSchema *s = catalog_find_table(&db->catalog, "wide");
    CHECK(s != NULL && s->row_count == (uint32_t)N, "wide row_count == 750");

    printf("  [LRU Eviction]  rows=%d, pages=%u, cache_cap=%u, "
           "hits=%llu, misses=%llu, hit_rate=%.2f%%, evictions=%llu\n",
           N, pages, CACHE_CAPACITY,
           (unsigned long long)hits, (unsigned long long)misses,
           hit_rate, (unsigned long long)evictions);

    CHECK(db_close(db) == DB_OK, "final close lru db");
    (void)remove(path);
}

int main(void) {
    clock_t t0 = clock();

    printf("Running MiniSQLite automated test suite...\n");
    test_crud_and_queries();
    test_btree_stress_and_fastpath();
    test_lru_cache_eviction();

    double elapsed_ms = 1000.0 * (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
    printf("\nSummary: %d passed, %d failed (%.1f ms)\n",
           g_passed, g_failed, elapsed_ms);
    return (g_failed == 0) ? 0 : 1;
}
