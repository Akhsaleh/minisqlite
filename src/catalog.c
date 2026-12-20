#include "catalog.h"
#include "btree.h"
#include "table.h"

#include <ctype.h>
#include <string.h>

int msql_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

void msql_copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_sz) {
        len = dst_sz - 1;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

const char *col_type_name(ColType type) {
    switch (type) {
        case COL_INT:   return "INT";
        case COL_FLOAT: return "FLOAT";
        case COL_TEXT:  return "TEXT";
        default:        return "UNKNOWN";
    }
}

static uint16_t col_type_size(ColType type) {
    switch (type) {
        case COL_INT:   return (uint16_t)sizeof(int64_t);
        case COL_FLOAT: return (uint16_t)sizeof(double);
        case COL_TEXT:  return (uint16_t)MAX_TEXT_LEN;
        default:        return 0U;
    }
}

void catalog_init(CatalogPage *cat) {
    memset(cat, 0, sizeof(*cat));
    memcpy(cat->magic, DB_MAGIC, 8);
    cat->version   = DB_FORMAT_VERSION;
    cat->page_size = PAGE_SIZE;
    cat->num_pages = 1U;
    cat->table_count = 0U;
}

DbStatus catalog_load(Pager *pager, CatalogPage *cat) {
    if (!pager || !cat) {
        return DB_ERR_INVALID;
    }
    uint8_t buf[PAGE_SIZE];
    DbStatus st = pager_read_page(pager, 0U, buf);
    if (st != DB_OK) {
        return st;
    }
    memcpy(cat, buf, sizeof(*cat));
    if (memcmp(cat->magic, DB_MAGIC, 8) != 0 ||
        cat->version != DB_FORMAT_VERSION ||
        cat->page_size != PAGE_SIZE) {
        return DB_ERR_CORRUPT;
    }
    if (cat->num_pages != pager->num_pages) {
        cat->num_pages = pager->num_pages;
    }
    return DB_OK;
}

DbStatus catalog_save(Pager *pager, CatalogPage *cat) {
    if (!pager || !cat) {
        return DB_ERR_INVALID;
    }
    cat->num_pages = pager->num_pages;
    uint8_t buf[PAGE_SIZE];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, cat, sizeof(*cat));
    return pager_write_page(pager, 0U, buf);
}

TableSchema *catalog_find_table(CatalogPage *cat, const char *name) {
    if (!cat || !name) {
        return NULL;
    }
    for (uint32_t i = 0; i < MAX_TABLES; i++) {
        if (cat->tables[i].in_use &&
            msql_stricmp(cat->tables[i].name, name) == 0) {
            return &cat->tables[i];
        }
    }
    return NULL;
}

int catalog_find_col(const TableSchema *schema, const char *name) {
    if (!schema || !name) {
        return -1;
    }
    for (uint8_t i = 0; i < schema->col_count; i++) {
        if (msql_stricmp(schema->cols[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

DbStatus catalog_create_table(Pager *pager, CatalogPage *cat,
                              const char *name,
                              const ColumnSpec *cols, uint8_t col_count,
                              TableSchema **out_schema) {
    if (!pager || !cat || !name || !cols || col_count == 0 ||
        col_count > MAX_COLS) {
        return DB_ERR_INVALID;
    }
    if (name[0] == '\0' || strlen(name) >= MAX_NAME_LEN) {
        return DB_ERR_INVALID;
    }
    if (catalog_find_table(cat, name) != NULL) {
        return DB_ERR_EXISTS;
    }

    int slot = -1;
    for (uint32_t i = 0; i < MAX_TABLES; i++) {
        if (!cat->tables[i].in_use) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        return DB_ERR_LIMIT;
    }

    /* Validate column names, types, and primary key rules */
    int pk_idx = -1;
    for (uint8_t i = 0; i < col_count; i++) {
        if (cols[i].name[0] == '\0' || strlen(cols[i].name) >= MAX_NAME_LEN) {
            return DB_ERR_INVALID;
        }
        if (col_type_size(cols[i].type) == 0) {
            return DB_ERR_TYPE_MISMATCH;
        }
        for (uint8_t j = 0; j < i; j++) {
            if (msql_stricmp(cols[i].name, cols[j].name) == 0) {
                return DB_ERR_EXISTS;
            }
        }
        if (cols[i].is_pk) {
            if (pk_idx >= 0) {
                return DB_ERR_INVALID;
            }
            if (cols[i].type != COL_INT) {
                return DB_ERR_TYPE_MISMATCH;
            }
            pk_idx = (int)i;
        }
    }

    TableSchema *schema = &cat->tables[slot];
    memset(schema, 0, sizeof(*schema));
    schema->in_use     = 1U;
    schema->col_count  = col_count;
    schema->pk_col_idx = (int8_t)pk_idx;
    msql_copy_str(schema->name, sizeof(schema->name), name);

    uint16_t offset = 0;
    for (uint8_t i = 0; i < col_count; i++) {
        msql_copy_str(schema->cols[i].name, sizeof(schema->cols[i].name),
                      cols[i].name);
        schema->cols[i].type   = (uint8_t)cols[i].type;
        schema->cols[i].is_pk  = cols[i].is_pk ? 1U : 0U;
        schema->cols[i].offset = offset;
        offset = (uint16_t)(offset + col_type_size(cols[i].type));
    }
    schema->row_size = offset;
    schema->row_count = 0U;
    schema->btree_root_page = INVALID_PAGE_ID;

    uint32_t first_page = INVALID_PAGE_ID;
    DbStatus st = table_init_data_page(pager, &first_page);
    if (st != DB_OK) {
        memset(schema, 0, sizeof(*schema));
        return st;
    }
    schema->first_data_page = first_page;
    schema->last_data_page  = first_page;

    if (pk_idx >= 0) {
        uint32_t root_page = INVALID_PAGE_ID;
        st = btree_create(pager, &root_page);
        if (st != DB_OK) {
            memset(schema, 0, sizeof(*schema));
            return st;
        }
        schema->btree_root_page = root_page;
    }

    cat->table_count++;
    st = catalog_save(pager, cat);
    if (st != DB_OK) {
        return st;
    }
    if (out_schema) {
        *out_schema = schema;
    }
    return DB_OK;
}

DbStatus catalog_drop_table(Pager *pager, CatalogPage *cat, const char *name) {
    if (!pager || !cat || !name) {
        return DB_ERR_INVALID;
    }
    TableSchema *schema = catalog_find_table(cat, name);
    if (!schema) {
        return DB_ERR_NOT_FOUND;
    }
    memset(schema, 0, sizeof(*schema));
    if (cat->table_count > 0) {
        cat->table_count--;
    }
    return catalog_save(pager, cat);
}
