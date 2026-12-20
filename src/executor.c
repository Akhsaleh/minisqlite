#include "executor.h"
#include "btree.h"
#include "table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Row    *data;
    size_t  len;
    size_t  cap;
} RowVec;

static DbStatus rowvec_push(RowVec *v, const Row *r) {
    if (v->len == v->cap) {
        size_t new_cap = (v->cap == 0) ? 16U : (v->cap * 2U);
        Row *tmp = (Row *)realloc(v->data, new_cap * sizeof(Row));
        if (!tmp) {
            return DB_ERR_NOMEM;
        }
        v->data = tmp;
        v->cap  = new_cap;
    }
    v->data[v->len++] = *r;
    return DB_OK;
}

static void rowvec_free(RowVec *v) {
    free(v->data);
    v->data = NULL;
    v->len  = 0;
    v->cap  = 0;
}

static bool value_compatible(ColType col_type, ColType val_type) {
    if (col_type == val_type) {
        return true;
    }
    /* Allow INT literal coercion to FLOAT column */
    if (col_type == COL_FLOAT && val_type == COL_INT) {
        return true;
    }
    return false;
}

static Value coerce_value(ColType col_type, const Value *in) {
    Value out = *in;
    if (col_type == COL_FLOAT && in->type == COL_INT) {
        out.type = COL_FLOAT;
        out.float_val = (double)in->int_val;
    }
    return out;
}

static int compare_values(const Value *a, const Value *b) {
    if (a->type == COL_INT && b->type == COL_INT) {
        return (a->int_val < b->int_val) ? -1 : (a->int_val > b->int_val);
    }
    if ((a->type == COL_INT || a->type == COL_FLOAT) &&
        (b->type == COL_INT || b->type == COL_FLOAT)) {
        double da = (a->type == COL_INT) ? (double)a->int_val : a->float_val;
        double db = (b->type == COL_INT) ? (double)b->int_val : b->float_val;
        return (da < db) ? -1 : (da > db);
    }
    return strcmp(a->text_val, b->text_val);
}

static bool eval_cmp(int cmp, CmpOp op) {
    switch (op) {
        case OP_EQ: return cmp == 0;
        case OP_NE: return cmp != 0;
        case OP_LT: return cmp < 0;
        case OP_LE: return cmp <= 0;
        case OP_GT: return cmp > 0;
        case OP_GE: return cmp >= 0;
        default:    return false;
    }
}

static DbStatus validate_where(const TableSchema *schema,
                               const WhereClause *where,
                               int *col_indices, FILE *out) {
    for (int i = 0; i < where->count; i++) {
        int cidx = catalog_find_col(schema, where->conds[i].col_name);
        if (cidx < 0) {
            if (out) {
                fprintf(out, "Error: Unknown column '%s' in table '%s'\n",
                        where->conds[i].col_name, schema->name);
            }
            return DB_ERR_NOT_FOUND;
        }
        ColType ct = (ColType)schema->cols[cidx].type;
        ColType vt = where->conds[i].value.type;
        bool numeric_ok = ((ct == COL_INT || ct == COL_FLOAT) &&
                           (vt == COL_INT || vt == COL_FLOAT));
        if (!numeric_ok && ct != vt) {
            if (out) {
                fprintf(out, "Error: Type mismatch in WHERE for column '%s'\n",
                        schema->cols[cidx].name);
            }
            return DB_ERR_TYPE_MISMATCH;
        }
        col_indices[i] = cidx;
    }
    return DB_OK;
}

/* Evaluates WHERE with standard SQL precedence (AND binds tighter than OR). */
static bool row_matches_where(const Row *row, const WhereClause *where,
                              const int *col_indices) {
    if (where->count == 0) {
        return true;
    }
    bool or_result = false;
    bool and_term = eval_cmp(
        compare_values(&row->values[col_indices[0]], &where->conds[0].value),
        where->conds[0].op);

    for (int i = 1; i < where->count; i++) {
        bool cur = eval_cmp(
            compare_values(&row->values[col_indices[i]], &where->conds[i].value),
            where->conds[i].op);
        if (where->ops[i] == LOGIC_AND) {
            and_term = and_term && cur;
        } else {
            or_result = or_result || and_term;
            and_term = cur;
        }
    }
    return or_result || and_term;
}

static bool can_use_pk_index(const TableSchema *schema,
                             const WhereClause *where,
                             const int *col_indices,
                             int64_t *out_key) {
    if (schema->pk_col_idx < 0 || schema->btree_root_page == INVALID_PAGE_ID) {
        return false;
    }
    if (where->count == 1 &&
        col_indices[0] == (int)schema->pk_col_idx &&
        where->conds[0].op == OP_EQ &&
        where->conds[0].value.type == COL_INT) {
        *out_key = where->conds[0].value.int_val;
        return true;
    }
    return false;
}

static DbStatus collect_matching_rows(Database *db, const TableSchema *schema,
                                      const WhereClause *where,
                                      const int *col_indices,
                                      RowVec *out_rows) {
    int64_t pk_key = 0;
    if (can_use_pk_index(schema, where, col_indices, &pk_key)) {
        db->index_lookups++;
        RowLoc loc = {0, 0};
        bool found = false;
        DbStatus st = btree_search(db->pager, schema->btree_root_page, pk_key,
                                   &loc, &found);
        if (st != DB_OK) {
            return st;
        }
        if (found) {
            Row r;
            bool active = false;
            st = table_read_row_at(db->pager, schema, loc, &r, &active);
            if (st != DB_OK) {
                return st;
            }
            if (active && row_matches_where(&r, where, col_indices)) {
                return rowvec_push(out_rows, &r);
            }
        }
        return DB_OK;
    }

    db->full_scans++;
    uint32_t page_id = schema->first_data_page;
    uint32_t stride  = 1U + schema->row_size;
    uint8_t buf[PAGE_SIZE];

    while (page_id != INVALID_PAGE_ID) {
        DbStatus st = pager_read_page(db->pager, page_id, buf);
        if (st != DB_OK) {
            return st;
        }
        DataPageHeader hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (hdr.page_type != PAGE_TYPE_DATA) {
            return DB_ERR_CORRUPT;
        }
        for (uint32_t s = 0; s < hdr.slot_count; s++) {
            size_t off = sizeof(DataPageHeader) + (size_t)s * stride;
            if (buf[off] == 0U) {
                continue;
            }
            Row r;
            row_deserialize(schema, buf + off + 1U, &r);
            r.loc.page_id  = page_id;
            r.loc.slot_idx = s;
            if (row_matches_where(&r, where, col_indices)) {
                st = rowvec_push(out_rows, &r);
                if (st != DB_OK) {
                    return st;
                }
            }
        }
        page_id = hdr.next_page_id;
    }
    return DB_OK;
}

/* Portable merge sort for ORDER BY (avoids platform-specific qsort_r/s). */
static void merge_sort_rows(Row *arr, Row *tmp, size_t n,
                            int order_col, bool desc) {
    if (n <= 1) {
        return;
    }
    size_t mid = n / 2;
    merge_sort_rows(arr, tmp, mid, order_col, desc);
    merge_sort_rows(arr + mid, tmp + mid, n - mid, order_col, desc);

    size_t i = 0, j = mid, k = 0;
    while (i < mid && j < n) {
        int cmp = compare_values(&arr[i].values[order_col],
                                 &arr[j].values[order_col]);
        bool take_left = desc ? (cmp >= 0) : (cmp <= 0);
        if (take_left) {
            tmp[k++] = arr[i++];
        } else {
            tmp[k++] = arr[j++];
        }
    }
    while (i < mid) {
        tmp[k++] = arr[i++];
    }
    while (j < n) {
        tmp[k++] = arr[j++];
    }
    memcpy(arr, tmp, n * sizeof(Row));
}

static void format_value(const Value *val, char *buf, size_t buf_sz) {
    switch (val->type) {
        case COL_INT:
            snprintf(buf, buf_sz, "%lld", (long long)val->int_val);
            break;
        case COL_FLOAT:
            snprintf(buf, buf_sz, "%.6g", val->float_val);
            break;
        case COL_TEXT:
            snprintf(buf, buf_sz, "%s", val->text_val);
            break;
    }
}

static void print_border(FILE *out, const size_t *widths, int ncols) {
    fputc('+', out);
    for (int c = 0; c < ncols; c++) {
        for (size_t i = 0; i < widths[c] + 2; i++) {
            fputc('-', out);
        }
        fputc('+', out);
    }
    fputc('\n', out);
}

static void print_result_table(FILE *out, const TableSchema *schema,
                               const int *proj_cols, int proj_count,
                               const Row *rows, size_t row_count) {
    if (!out) {
        return;
    }
    size_t widths[MAX_COLS] = {0};
    for (int c = 0; c < proj_count; c++) {
        widths[c] = strlen(schema->cols[proj_cols[c]].name);
    }

    char cell[MAX_TEXT_LEN];
    for (size_t r = 0; r < row_count; r++) {
        for (int c = 0; c < proj_count; c++) {
            format_value(&rows[r].values[proj_cols[c]], cell, sizeof(cell));
            size_t len = strlen(cell);
            if (len > widths[c]) {
                widths[c] = len;
            }
        }
    }

    print_border(out, widths, proj_count);
    fputc('|', out);
    for (int c = 0; c < proj_count; c++) {
        fprintf(out, " %-*s |", (int)widths[c],
                schema->cols[proj_cols[c]].name);
    }
    fputc('\n', out);
    print_border(out, widths, proj_count);

    for (size_t r = 0; r < row_count; r++) {
        fputc('|', out);
        for (int c = 0; c < proj_count; c++) {
            format_value(&rows[r].values[proj_cols[c]], cell, sizeof(cell));
            fprintf(out, " %-*s |", (int)widths[c], cell);
        }
        fputc('\n', out);
    }
    print_border(out, widths, proj_count);
    fprintf(out, "(%zu row%s)\n", row_count, (row_count == 1) ? "" : "s");
}

static DbStatus persist_changes(Database *db) {
    DbStatus st = catalog_save(db->pager, &db->catalog);
    if (st != DB_OK) {
        return st;
    }
    return pager_flush_all(db->pager);
}

static void print_schema(FILE *out, const TableSchema *s) {
    fprintf(out, "CREATE TABLE %s (\n", s->name);
    for (uint8_t i = 0; i < s->col_count; i++) {
        fprintf(out, "  %s %s%s%s\n",
                s->cols[i].name,
                col_type_name((ColType)s->cols[i].type),
                s->cols[i].is_pk ? " PRIMARY KEY" : "",
                (i + 1 < s->col_count) ? "," : "");
    }
    fprintf(out, "); -- rows=%u, row_size=%u B, slots/page=%u, btree_root=%u\n",
            s->row_count, s->row_size, table_slots_per_page(s),
            s->btree_root_page);
}

static DbStatus exec_meta(Database *db, const Statement *stmt,
                          FILE *out, bool *out_should_exit) {
    switch (stmt->meta_type) {
        case META_HELP:
            if (out) {
                fprintf(out,
                    "MiniSQLite v%s - Embedded SQL Database Engine in C\n"
                    "Dot commands:\n"
                    "  .help               Show this help message\n"
                    "  .tables             List all tables\n"
                    "  .schema [table]     Show table schema(s)\n"
                    "  .stats              Show pager cache, I/O, and B-Tree stats\n"
                    "  .exit / .quit       Flush and exit\n"
                    "Supported SQL:\n"
                    "  CREATE TABLE t (c1 INT PRIMARY KEY, c2 TEXT, c3 FLOAT);\n"
                    "  DROP TABLE t;\n"
                    "  INSERT INTO t VALUES (1, 'Alice', 3.9);\n"
                    "  SELECT * | c1, c2 FROM t [WHERE ...] [ORDER BY c [ASC|DESC]] [LIMIT n];\n"
                    "  UPDATE t SET c1 = v1 [, ...] [WHERE ...];\n"
                    "  DELETE FROM t [WHERE ...];\n",
                    MINISQLITE_VERSION);
            }
            return DB_OK;

        case META_TABLES:
            if (out) {
                uint32_t shown = 0;
                for (uint32_t i = 0; i < MAX_TABLES; i++) {
                    if (db->catalog.tables[i].in_use) {
                        fprintf(out, "%s\n", db->catalog.tables[i].name);
                        shown++;
                    }
                }
                if (shown == 0) {
                    fprintf(out, "(no tables)\n");
                }
            }
            return DB_OK;

        case META_SCHEMA:
            if (stmt->meta_arg[0] != '\0') {
                TableSchema *s = catalog_find_table(&db->catalog, stmt->meta_arg);
                if (!s) {
                    if (out) {
                        fprintf(out, "Error: Table '%s' not found\n",
                                stmt->meta_arg);
                    }
                    return DB_ERR_NOT_FOUND;
                }
                if (out) {
                    print_schema(out, s);
                }
            } else if (out) {
                uint32_t shown = 0;
                for (uint32_t i = 0; i < MAX_TABLES; i++) {
                    if (db->catalog.tables[i].in_use) {
                        print_schema(out, &db->catalog.tables[i]);
                        shown++;
                    }
                }
                if (shown == 0) {
                    fprintf(out, "(no tables)\n");
                }
            }
            return DB_OK;

        case META_STATS:
            if (out) {
                const PagerStats *ps = &db->pager->stats;
                uint64_t total_acc = ps->cache_hits + ps->cache_misses;
                double hit_rate = (total_acc > 0)
                    ? (100.0 * (double)ps->cache_hits / (double)total_acc)
                    : 0.0;
                fprintf(out,
                    "Database Statistics\n"
                    "  File            : %s\n"
                    "  Page Size       : %u bytes\n"
                    "  Total Pages     : %u (%llu bytes)\n"
                    "  Tables          : %u\n"
                    "  Cache Capacity  : %u frames (%u KB)\n"
                    "  Cache Hits      : %llu\n"
                    "  Cache Misses    : %llu\n"
                    "  Cache Hit Rate  : %.2f%%\n"
                    "  Disk Reads      : %llu\n"
                    "  Disk Writes     : %llu\n"
                    "  Cache Evictions : %llu\n"
                    "  Flushes/Commits : %llu\n"
                    "  Index Lookups   : %llu\n"
                    "  Full Table Scans: %llu\n",
                    db->pager->path,
                    PAGE_SIZE,
                    db->pager->num_pages,
                    (unsigned long long)db->pager->num_pages * PAGE_SIZE,
                    db->catalog.table_count,
                    CACHE_CAPACITY,
                    (CACHE_CAPACITY * PAGE_SIZE) / 1024U,
                    (unsigned long long)ps->cache_hits,
                    (unsigned long long)ps->cache_misses,
                    hit_rate,
                    (unsigned long long)ps->disk_reads,
                    (unsigned long long)ps->disk_writes,
                    (unsigned long long)ps->evictions,
                    (unsigned long long)ps->flushes,
                    (unsigned long long)db->index_lookups,
                    (unsigned long long)db->full_scans);
                for (uint32_t i = 0; i < MAX_TABLES; i++) {
                    const TableSchema *s = &db->catalog.tables[i];
                    if (!s->in_use) {
                        continue;
                    }
                    uint32_t h = (s->pk_col_idx >= 0)
                        ? btree_height(db->pager, s->btree_root_page)
                        : 0U;
                    fprintf(out, "  Table %-12s: rows=%u, pk=%s, btree_height=%u\n",
                            s->name, s->row_count,
                            (s->pk_col_idx >= 0)
                                ? s->cols[s->pk_col_idx].name
                                : "none",
                            h);
                }
            }
            return DB_OK;

        case META_EXIT:
            if (out_should_exit) {
                *out_should_exit = true;
            }
            return DB_OK;
    }
    return DB_ERR_INVALID;
}

static DbStatus exec_create_table(Database *db, const Statement *stmt,
                                  FILE *out) {
    TableSchema *schema = NULL;
    DbStatus st = catalog_create_table(db->pager, &db->catalog,
                                       stmt->table_name,
                                       stmt->cols, stmt->col_count, &schema);
    if (st != DB_OK) {
        if (out) {
            fprintf(out, "Error creating table '%s': %s\n",
                    stmt->table_name, db_status_str(st));
        }
        return st;
    }
    st = persist_changes(db);
    if (st == DB_OK && out) {
        fprintf(out, "Table '%s' created.\n", schema->name);
    }
    return st;
}

static DbStatus exec_drop_table(Database *db, const Statement *stmt,
                                FILE *out) {
    DbStatus st = catalog_drop_table(db->pager, &db->catalog, stmt->table_name);
    if (st != DB_OK) {
        if (out) {
            fprintf(out, "Error dropping table '%s': %s\n",
                    stmt->table_name, db_status_str(st));
        }
        return st;
    }
    st = persist_changes(db);
    if (st == DB_OK && out) {
        fprintf(out, "Table '%s' dropped.\n", stmt->table_name);
    }
    return st;
}

static DbStatus exec_insert(Database *db, const Statement *stmt, FILE *out) {
    TableSchema *schema = catalog_find_table(&db->catalog, stmt->table_name);
    if (!schema) {
        if (out) {
            fprintf(out, "Error: Table '%s' not found\n", stmt->table_name);
        }
        return DB_ERR_NOT_FOUND;
    }
    if (stmt->value_count != schema->col_count) {
        if (out) {
            fprintf(out, "Error: Table '%s' expects %u value(s), got %u\n",
                    schema->name, schema->col_count, stmt->value_count);
        }
        return DB_ERR_TYPE_MISMATCH;
    }

    Row row;
    memset(&row, 0, sizeof(row));
    row.col_count = schema->col_count;
    for (uint8_t i = 0; i < schema->col_count; i++) {
        ColType ct = (ColType)schema->cols[i].type;
        if (!value_compatible(ct, stmt->values[i].type)) {
            if (out) {
                fprintf(out, "Error: Type mismatch for column '%s' (expected %s)\n",
                        schema->cols[i].name, col_type_name(ct));
            }
            return DB_ERR_TYPE_MISMATCH;
        }
        row.values[i] = coerce_value(ct, &stmt->values[i]);
    }

    DbStatus st = table_insert_row(db->pager, schema, &row);
    if (st != DB_OK) {
        if (out) {
            fprintf(out, "Error inserting into '%s': %s\n",
                    schema->name, db_status_str(st));
        }
        return st;
    }
    st = persist_changes(db);
    if (st == DB_OK && out) {
        fprintf(out, "1 row inserted.\n");
    }
    return st;
}

static DbStatus exec_select(Database *db, const Statement *stmt, FILE *out) {
    TableSchema *schema = catalog_find_table(&db->catalog, stmt->table_name);
    if (!schema) {
        if (out) {
            fprintf(out, "Error: Table '%s' not found\n", stmt->table_name);
        }
        return DB_ERR_NOT_FOUND;
    }

    int proj_cols[MAX_COLS];
    int proj_count = 0;
    if (stmt->select_all) {
        proj_count = (int)schema->col_count;
        for (int i = 0; i < proj_count; i++) {
            proj_cols[i] = i;
        }
    } else {
        proj_count = (int)stmt->select_col_count;
        for (int i = 0; i < proj_count; i++) {
            int cidx = catalog_find_col(schema, stmt->select_cols[i]);
            if (cidx < 0) {
                if (out) {
                    fprintf(out, "Error: Unknown column '%s' in table '%s'\n",
                            stmt->select_cols[i], schema->name);
                }
                return DB_ERR_NOT_FOUND;
            }
            proj_cols[i] = cidx;
        }
    }

    int where_cols[MAX_WHERE_CONDS] = {0};
    DbStatus st = validate_where(schema, &stmt->where, where_cols, out);
    if (st != DB_OK) {
        return st;
    }

    int order_col = -1;
    if (stmt->has_order_by) {
        order_col = catalog_find_col(schema, stmt->order_col);
        if (order_col < 0) {
            if (out) {
                fprintf(out, "Error: Unknown ORDER BY column '%s'\n",
                        stmt->order_col);
            }
            return DB_ERR_NOT_FOUND;
        }
    }

    RowVec rows = {0};
    st = collect_matching_rows(db, schema, &stmt->where, where_cols, &rows);
    if (st != DB_OK) {
        rowvec_free(&rows);
        if (out) {
            fprintf(out, "Error executing SELECT: %s\n", db_status_str(st));
        }
        return st;
    }

    if (order_col >= 0 && rows.len > 1) {
        Row *tmp = (Row *)malloc(rows.len * sizeof(Row));
        if (!tmp) {
            rowvec_free(&rows);
            return DB_ERR_NOMEM;
        }
        merge_sort_rows(rows.data, tmp, rows.len, order_col, stmt->order_desc);
        free(tmp);
    }

    size_t show_count = rows.len;
    if (stmt->has_limit && stmt->limit_count < show_count) {
        show_count = stmt->limit_count;
    }

    print_result_table(out, schema, proj_cols, proj_count,
                       rows.data, show_count);
    rowvec_free(&rows);
    return DB_OK;
}

static DbStatus exec_update(Database *db, const Statement *stmt, FILE *out) {
    TableSchema *schema = catalog_find_table(&db->catalog, stmt->table_name);
    if (!schema) {
        if (out) {
            fprintf(out, "Error: Table '%s' not found\n", stmt->table_name);
        }
        return DB_ERR_NOT_FOUND;
    }

    int set_idx[MAX_UPDATE_SETS];
    Value set_vals[MAX_UPDATE_SETS];
    for (uint8_t i = 0; i < stmt->set_count; i++) {
        int cidx = catalog_find_col(schema, stmt->set_cols[i]);
        if (cidx < 0) {
            if (out) {
                fprintf(out, "Error: Unknown column '%s' in SET clause\n",
                        stmt->set_cols[i]);
            }
            return DB_ERR_NOT_FOUND;
        }
        ColType ct = (ColType)schema->cols[cidx].type;
        if (!value_compatible(ct, stmt->set_vals[i].type)) {
            if (out) {
                fprintf(out, "Error: Type mismatch for column '%s'\n",
                        schema->cols[cidx].name);
            }
            return DB_ERR_TYPE_MISMATCH;
        }
        set_idx[i]  = cidx;
        set_vals[i] = coerce_value(ct, &stmt->set_vals[i]);
    }

    int where_cols[MAX_WHERE_CONDS] = {0};
    DbStatus st = validate_where(schema, &stmt->where, where_cols, out);
    if (st != DB_OK) {
        return st;
    }

    RowVec matches = {0};
    st = collect_matching_rows(db, schema, &stmt->where, where_cols, &matches);
    if (st != DB_OK) {
        rowvec_free(&matches);
        return st;
    }

    size_t updated = 0;
    for (size_t r = 0; r < matches.len; r++) {
        Row new_row = matches.data[r];
        for (uint8_t i = 0; i < stmt->set_count; i++) {
            new_row.values[set_idx[i]] = set_vals[i];
        }
        st = table_update_row_at(db->pager, schema, matches.data[r].loc,
                                 &matches.data[r], &new_row);
        if (st != DB_OK) {
            rowvec_free(&matches);
            (void)persist_changes(db);
            if (out) {
                fprintf(out, "Error updating table '%s': %s\n",
                        schema->name, db_status_str(st));
            }
            return st;
        }
        updated++;
    }
    rowvec_free(&matches);

    st = persist_changes(db);
    if (st == DB_OK && out) {
        fprintf(out, "%zu row%s updated.\n", updated, (updated == 1) ? "" : "s");
    }
    return st;
}

static DbStatus exec_delete(Database *db, const Statement *stmt, FILE *out) {
    TableSchema *schema = catalog_find_table(&db->catalog, stmt->table_name);
    if (!schema) {
        if (out) {
            fprintf(out, "Error: Table '%s' not found\n", stmt->table_name);
        }
        return DB_ERR_NOT_FOUND;
    }

    int where_cols[MAX_WHERE_CONDS] = {0};
    DbStatus st = validate_where(schema, &stmt->where, where_cols, out);
    if (st != DB_OK) {
        return st;
    }

    RowVec matches = {0};
    st = collect_matching_rows(db, schema, &stmt->where, where_cols, &matches);
    if (st != DB_OK) {
        rowvec_free(&matches);
        return st;
    }

    size_t deleted = 0;
    for (size_t r = 0; r < matches.len; r++) {
        st = table_delete_row_at(db->pager, schema, matches.data[r].loc,
                                 &matches.data[r]);
        if (st != DB_OK) {
            rowvec_free(&matches);
            (void)persist_changes(db);
            if (out) {
                fprintf(out, "Error deleting from '%s': %s\n",
                        schema->name, db_status_str(st));
            }
            return st;
        }
        deleted++;
    }
    rowvec_free(&matches);

    st = persist_changes(db);
    if (st == DB_OK && out) {
        fprintf(out, "%zu row%s deleted.\n", deleted, (deleted == 1) ? "" : "s");
    }
    return st;
}

DbStatus execute_statement(Database *db, const Statement *stmt,
                           FILE *out, bool *out_should_exit) {
    if (!db || !stmt) {
        return DB_ERR_INVALID;
    }
    switch (stmt->type) {
        case STMT_META:         return exec_meta(db, stmt, out, out_should_exit);
        case STMT_CREATE_TABLE: return exec_create_table(db, stmt, out);
        case STMT_DROP_TABLE:   return exec_drop_table(db, stmt, out);
        case STMT_INSERT:       return exec_insert(db, stmt, out);
        case STMT_SELECT:       return exec_select(db, stmt, out);
        case STMT_UPDATE:       return exec_update(db, stmt, out);
        case STMT_DELETE:       return exec_delete(db, stmt, out);
    }
    return DB_ERR_INVALID;
}
