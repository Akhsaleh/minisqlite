#ifndef MINISQLITE_CATALOG_H
#define MINISQLITE_CATALOG_H

#include "common.h"
#include "pager.h"

typedef struct {
    char     name[MAX_NAME_LEN];
    uint8_t  type;     /* ColType */
    uint8_t  is_pk;    /* 1 if INT PRIMARY KEY, else 0 */
    uint16_t offset;   /* Byte offset within serialized row payload */
} ColumnDef;

typedef struct {
    uint8_t   in_use;
    uint8_t   col_count;
    int8_t    pk_col_idx;      /* -1 if no primary key */
    uint8_t   pad;
    char      name[MAX_NAME_LEN];
    uint32_t  first_data_page;
    uint32_t  last_data_page;
    uint32_t  btree_root_page; /* INVALID_PAGE_ID if no index */
    uint32_t  row_count;
    uint32_t  row_size;
    ColumnDef cols[MAX_COLS];
} TableSchema;

typedef struct {
    char        magic[8];
    uint32_t    version;
    uint32_t    page_size;
    uint32_t    num_pages;
    uint32_t    table_count;
    uint32_t    reserved[2];
    TableSchema tables[MAX_TABLES];
} CatalogPage;

_Static_assert(sizeof(ColumnDef) == 28U, "Unexpected ColumnDef size");
_Static_assert(sizeof(TableSchema) == 272U, "Unexpected TableSchema size");
_Static_assert(sizeof(CatalogPage) <= PAGE_SIZE,
               "CatalogPage must fit inside a single 4096-byte page");

typedef struct {
    char    name[MAX_NAME_LEN];
    ColType type;
    bool    is_pk;
} ColumnSpec;

void         catalog_init(CatalogPage *cat);
DbStatus     catalog_load(Pager *pager, CatalogPage *cat);
DbStatus     catalog_save(Pager *pager, CatalogPage *cat);
TableSchema *catalog_find_table(CatalogPage *cat, const char *name);
int          catalog_find_col(const TableSchema *schema, const char *name);
DbStatus     catalog_create_table(Pager *pager, CatalogPage *cat,
                                  const char *name,
                                  const ColumnSpec *cols, uint8_t col_count,
                                  TableSchema **out_schema);
DbStatus     catalog_drop_table(Pager *pager, CatalogPage *cat,
                                const char *name);

#endif /* MINISQLITE_CATALOG_H */
