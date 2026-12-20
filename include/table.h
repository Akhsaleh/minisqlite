#ifndef MINISQLITE_TABLE_H
#define MINISQLITE_TABLE_H

#include "catalog.h"
#include "common.h"
#include "pager.h"

typedef struct {
    uint8_t  page_type;    /* PAGE_TYPE_DATA */
    uint8_t  reserved[3];
    uint32_t next_page_id; /* INVALID_PAGE_ID if last page in table */
    uint32_t slot_count;   /* Number of allocated slots (active + deleted) */
    uint32_t active_rows;  /* Number of live (non-deleted) slots on this page */
} DataPageHeader;

_Static_assert(sizeof(DataPageHeader) == 16U, "Unexpected DataPageHeader size");

typedef struct {
    Value   values[MAX_COLS];
    uint8_t col_count;
    RowLoc  loc;
} Row;

uint32_t table_slots_per_page(const TableSchema *schema);
void     row_serialize(const TableSchema *schema, const Row *row, uint8_t *dst);
void     row_deserialize(const TableSchema *schema, const uint8_t *src,
                         Row *out_row);

DbStatus table_init_data_page(Pager *pager, uint32_t *out_page_id);
DbStatus table_insert_row(Pager *pager, TableSchema *schema, const Row *row);
DbStatus table_read_row_at(Pager *pager, const TableSchema *schema,
                           RowLoc loc, Row *out_row, bool *out_active);
DbStatus table_update_row_at(Pager *pager, TableSchema *schema, RowLoc loc,
                             const Row *old_row, const Row *new_row);
DbStatus table_delete_row_at(Pager *pager, TableSchema *schema, RowLoc loc,
                             const Row *row);

#endif /* MINISQLITE_TABLE_H */
