#include "table.h"
#include "btree.h"

#include <string.h>

static uint32_t slot_stride(const TableSchema *schema) {
    return 1U + schema->row_size;
}

static size_t slot_offset_bytes(const TableSchema *schema, uint32_t slot_idx) {
    return sizeof(DataPageHeader) + (size_t)slot_idx * slot_stride(schema);
}

uint32_t table_slots_per_page(const TableSchema *schema) {
    if (!schema || schema->row_size == 0) {
        return 0U;
    }
    return (uint32_t)((PAGE_SIZE - sizeof(DataPageHeader)) / slot_stride(schema));
}

void row_serialize(const TableSchema *schema, const Row *row, uint8_t *dst) {
    memset(dst, 0, schema->row_size);
    for (uint8_t i = 0; i < schema->col_count; i++) {
        const ColumnDef *col = &schema->cols[i];
        const Value *val = &row->values[i];
        uint8_t *field = dst + col->offset;

        switch ((ColType)col->type) {
            case COL_INT: {
                int64_t v = val->int_val;
                memcpy(field, &v, sizeof(v));
                break;
            }
            case COL_FLOAT: {
                double d = (val->type == COL_INT) ? (double)val->int_val
                                                  : val->float_val;
                memcpy(field, &d, sizeof(d));
                break;
            }
            case COL_TEXT: {
                size_t len = strlen(val->text_val);
                if (len >= MAX_TEXT_LEN) {
                    len = MAX_TEXT_LEN - 1;
                }
                memcpy(field, val->text_val, len);
                field[len] = '\0';
                break;
            }
        }
    }
}

void row_deserialize(const TableSchema *schema, const uint8_t *src,
                     Row *out_row) {
    memset(out_row, 0, sizeof(*out_row));
    out_row->col_count = schema->col_count;
    for (uint8_t i = 0; i < schema->col_count; i++) {
        const ColumnDef *col = &schema->cols[i];
        Value *val = &out_row->values[i];
        const uint8_t *field = src + col->offset;
        val->type = (ColType)col->type;

        switch ((ColType)col->type) {
            case COL_INT: {
                int64_t v = 0;
                memcpy(&v, field, sizeof(v));
                val->int_val = v;
                break;
            }
            case COL_FLOAT: {
                double d = 0.0;
                memcpy(&d, field, sizeof(d));
                val->float_val = d;
                break;
            }
            case COL_TEXT: {
                memcpy(val->text_val, field, MAX_TEXT_LEN);
                val->text_val[MAX_TEXT_LEN - 1] = '\0';
                break;
            }
        }
    }
}

DbStatus table_init_data_page(Pager *pager, uint32_t *out_page_id) {
    if (!pager || !out_page_id) {
        return DB_ERR_INVALID;
    }
    uint32_t page_id = INVALID_PAGE_ID;
    DbStatus st = pager_alloc_page(pager, &page_id);
    if (st != DB_OK) {
        return st;
    }

    uint8_t buf[PAGE_SIZE];
    memset(buf, 0, sizeof(buf));
    DataPageHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.page_type    = PAGE_TYPE_DATA;
    hdr.next_page_id = INVALID_PAGE_ID;
    hdr.slot_count   = 0U;
    hdr.active_rows  = 0U;
    memcpy(buf, &hdr, sizeof(hdr));

    st = pager_write_page(pager, page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    *out_page_id = page_id;
    return DB_OK;
}

static DbStatus write_row_into_free_slot(Pager *pager,
                                         const TableSchema *schema,
                                         uint32_t page_id,
                                         uint8_t *buf,
                                         DataPageHeader *hdr,
                                         uint32_t max_slots,
                                         const Row *row,
                                         RowLoc *out_loc) {
    uint32_t target_slot = UINT32_MAX;
    if (hdr->active_rows < hdr->slot_count) {
        for (uint32_t s = 0; s < hdr->slot_count; s++) {
            if (buf[slot_offset_bytes(schema, s)] == 0U) {
                target_slot = s;
                break;
            }
        }
    }
    if (target_slot == UINT32_MAX) {
        if (hdr->slot_count >= max_slots) {
            return DB_ERR_LIMIT;
        }
        target_slot = hdr->slot_count;
        hdr->slot_count++;
    }

    size_t off = slot_offset_bytes(schema, target_slot);
    buf[off] = 1U;
    row_serialize(schema, row, buf + off + 1U);
    hdr->active_rows++;
    memcpy(buf, hdr, sizeof(*hdr));

    DbStatus st = pager_write_page(pager, page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    out_loc->page_id  = page_id;
    out_loc->slot_idx = target_slot;
    return DB_OK;
}

DbStatus table_insert_row(Pager *pager, TableSchema *schema, const Row *row) {
    if (!pager || !schema || !row) {
        return DB_ERR_INVALID;
    }

    /* Check primary-key uniqueness BEFORE allocating a slot or page */
    int64_t pk_key = 0;
    if (schema->pk_col_idx >= 0) {
        pk_key = row->values[schema->pk_col_idx].int_val;
        bool exists = false;
        DbStatus st = btree_search(pager, schema->btree_root_page, pk_key,
                                   NULL, &exists);
        if (st != DB_OK) {
            return st;
        }
        if (exists) {
            return DB_ERR_DUPLICATE_KEY;
        }
    }

    uint32_t max_slots = table_slots_per_page(schema);
    if (max_slots == 0U) {
        return DB_ERR_LIMIT;
    }

    uint8_t buf[PAGE_SIZE];
    DataPageHeader hdr;
    RowLoc loc = {0, 0};
    bool placed = false;

    /* Fast path: check tail page first (O(1) for sequential inserts) */
    DbStatus st = pager_read_page(pager, schema->last_data_page, buf);
    if (st != DB_OK) {
        return st;
    }
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.page_type != PAGE_TYPE_DATA) {
        return DB_ERR_CORRUPT;
    }

    if (hdr.active_rows < hdr.slot_count || hdr.slot_count < max_slots) {
        st = write_row_into_free_slot(pager, schema, schema->last_data_page,
                                      buf, &hdr, max_slots, row, &loc);
        if (st != DB_OK) {
            return st;
        }
        placed = true;
    }

    /* Tail page is full: scan earlier pages for reusable deleted slots */
    if (!placed) {
        uint32_t pid = schema->first_data_page;
        while (pid != INVALID_PAGE_ID && pid != schema->last_data_page) {
            st = pager_read_page(pager, pid, buf);
            if (st != DB_OK) {
                return st;
            }
            memcpy(&hdr, buf, sizeof(hdr));
            if (hdr.page_type != PAGE_TYPE_DATA) {
                return DB_ERR_CORRUPT;
            }
            if (hdr.active_rows < hdr.slot_count) {
                st = write_row_into_free_slot(pager, schema, pid, buf, &hdr,
                                              max_slots, row, &loc);
                if (st != DB_OK) {
                    return st;
                }
                placed = true;
                break;
            }
            pid = hdr.next_page_id;
        }
    }

    /* All existing pages are full: allocate a new linked data page */
    if (!placed) {
        uint32_t new_page = INVALID_PAGE_ID;
        st = table_init_data_page(pager, &new_page);
        if (st != DB_OK) {
            return st;
        }

        uint8_t prev_buf[PAGE_SIZE];
        st = pager_read_page(pager, schema->last_data_page, prev_buf);
        if (st != DB_OK) {
            return st;
        }
        DataPageHeader prev_hdr;
        memcpy(&prev_hdr, prev_buf, sizeof(prev_hdr));
        prev_hdr.next_page_id = new_page;
        memcpy(prev_buf, &prev_hdr, sizeof(prev_hdr));
        st = pager_write_page(pager, schema->last_data_page, prev_buf);
        if (st != DB_OK) {
            return st;
        }
        schema->last_data_page = new_page;

        st = pager_read_page(pager, new_page, buf);
        if (st != DB_OK) {
            return st;
        }
        memcpy(&hdr, buf, sizeof(hdr));
        st = write_row_into_free_slot(pager, schema, new_page, buf, &hdr,
                                      max_slots, row, &loc);
        if (st != DB_OK) {
            return st;
        }
    }

    if (schema->pk_col_idx >= 0) {
        st = btree_insert(pager, &schema->btree_root_page, pk_key, loc);
        if (st != DB_OK) {
            /* Roll back slot write if index update failed */
            if (pager_read_page(pager, loc.page_id, buf) == DB_OK) {
                memcpy(&hdr, buf, sizeof(hdr));
                buf[slot_offset_bytes(schema, loc.slot_idx)] = 0U;
                if (hdr.active_rows > 0) {
                    hdr.active_rows--;
                }
                memcpy(buf, &hdr, sizeof(hdr));
                (void)pager_write_page(pager, loc.page_id, buf);
            }
            return st;
        }
    }

    schema->row_count++;
    return DB_OK;
}

DbStatus table_read_row_at(Pager *pager, const TableSchema *schema,
                           RowLoc loc, Row *out_row, bool *out_active) {
    if (!pager || !schema || !out_row || !out_active ||
        loc.page_id == INVALID_PAGE_ID) {
        return DB_ERR_INVALID;
    }

    uint8_t buf[PAGE_SIZE];
    DbStatus st = pager_read_page(pager, loc.page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    DataPageHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.page_type != PAGE_TYPE_DATA) {
        return DB_ERR_CORRUPT;
    }
    if (loc.slot_idx >= hdr.slot_count) {
        *out_active = false;
        return DB_OK;
    }
    size_t off = slot_offset_bytes(schema, loc.slot_idx);
    if (buf[off] == 0U) {
        *out_active = false;
        return DB_OK;
    }

    row_deserialize(schema, buf + off + 1U, out_row);
    out_row->loc = loc;
    *out_active = true;
    return DB_OK;
}

DbStatus table_update_row_at(Pager *pager, TableSchema *schema, RowLoc loc,
                             const Row *old_row, const Row *new_row) {
    if (!pager || !schema || !old_row || !new_row ||
        loc.page_id == INVALID_PAGE_ID) {
        return DB_ERR_INVALID;
    }

    bool pk_changed = false;
    int64_t old_pk = 0;
    int64_t new_pk = 0;
    if (schema->pk_col_idx >= 0) {
        old_pk = old_row->values[schema->pk_col_idx].int_val;
        new_pk = new_row->values[schema->pk_col_idx].int_val;
        if (old_pk != new_pk) {
            pk_changed = true;
            bool exists = false;
            DbStatus st = btree_search(pager, schema->btree_root_page, new_pk,
                                       NULL, &exists);
            if (st != DB_OK) {
                return st;
            }
            if (exists) {
                return DB_ERR_DUPLICATE_KEY;
            }
        }
    }

    uint8_t buf[PAGE_SIZE];
    DbStatus st = pager_read_page(pager, loc.page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    DataPageHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.page_type != PAGE_TYPE_DATA || loc.slot_idx >= hdr.slot_count) {
        return DB_ERR_CORRUPT;
    }
    size_t off = slot_offset_bytes(schema, loc.slot_idx);
    if (buf[off] == 0U) {
        return DB_ERR_NOT_FOUND;
    }
    row_serialize(schema, new_row, buf + off + 1U);
    st = pager_write_page(pager, loc.page_id, buf);
    if (st != DB_OK) {
        return st;
    }

    if (pk_changed) {
        st = btree_delete(pager, schema->btree_root_page, old_pk, NULL);
        if (st != DB_OK) {
            return st;
        }
        st = btree_insert(pager, &schema->btree_root_page, new_pk, loc);
        if (st != DB_OK) {
            return st;
        }
    }
    return DB_OK;
}

DbStatus table_delete_row_at(Pager *pager, TableSchema *schema, RowLoc loc,
                             const Row *row) {
    if (!pager || !schema || !row || loc.page_id == INVALID_PAGE_ID) {
        return DB_ERR_INVALID;
    }

    uint8_t buf[PAGE_SIZE];
    DbStatus st = pager_read_page(pager, loc.page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    DataPageHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.page_type != PAGE_TYPE_DATA || loc.slot_idx >= hdr.slot_count) {
        return DB_ERR_CORRUPT;
    }
    size_t off = slot_offset_bytes(schema, loc.slot_idx);
    if (buf[off] == 0U) {
        return DB_ERR_NOT_FOUND;
    }

    buf[off] = 0U;
    if (hdr.active_rows > 0) {
        hdr.active_rows--;
    }
    memcpy(buf, &hdr, sizeof(hdr));
    st = pager_write_page(pager, loc.page_id, buf);
    if (st != DB_OK) {
        return st;
    }

    if (schema->pk_col_idx >= 0) {
        int64_t pk = row->values[schema->pk_col_idx].int_val;
        st = btree_delete(pager, schema->btree_root_page, pk, NULL);
        if (st != DB_OK) {
            return st;
        }
    }
    if (schema->row_count > 0) {
        schema->row_count--;
    }
    return DB_OK;
}
