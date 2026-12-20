#ifndef MINISQLITE_BTREE_H
#define MINISQLITE_BTREE_H

#include "common.h"
#include "pager.h"

typedef struct {
    uint8_t  page_type;                    /* PAGE_TYPE_BTREE */
    uint8_t  is_leaf;                      /* 1 if leaf, 0 if internal */
    uint16_t num_keys;
    uint32_t reserved[3];
    int64_t  keys[BTREE_MAX_KEYS];
    RowLoc   vals[BTREE_MAX_KEYS];         /* page_id == 0 => tombstone */
    uint32_t children[BTREE_MAX_CHILDREN];
} BTreeNode;

_Static_assert(sizeof(BTreeNode) <= PAGE_SIZE,
               "BTreeNode must fit inside a single 4096-byte page");

DbStatus btree_create(Pager *pager, uint32_t *out_root_page);
DbStatus btree_search(Pager *pager, uint32_t root_page, int64_t key,
                      RowLoc *out_loc, bool *out_found);
DbStatus btree_insert(Pager *pager, uint32_t *io_root_page, int64_t key,
                      RowLoc loc);
DbStatus btree_delete(Pager *pager, uint32_t root_page, int64_t key,
                      bool *out_deleted);
DbStatus btree_update_loc(Pager *pager, uint32_t root_page, int64_t key,
                          RowLoc new_loc);
uint32_t btree_height(Pager *pager, uint32_t root_page);

#endif /* MINISQLITE_BTREE_H */
