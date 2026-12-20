#include "btree.h"

#include <string.h>

static DbStatus btree_read_node(Pager *pager, uint32_t page_id,
                                BTreeNode *node) {
    uint8_t buf[PAGE_SIZE];
    DbStatus st = pager_read_page(pager, page_id, buf);
    if (st != DB_OK) {
        return st;
    }
    memcpy(node, buf, sizeof(*node));
    if (node->page_type != PAGE_TYPE_BTREE || node->num_keys > BTREE_MAX_KEYS) {
        return DB_ERR_CORRUPT;
    }
    return DB_OK;
}

static DbStatus btree_write_node(Pager *pager, uint32_t page_id,
                                 const BTreeNode *node) {
    uint8_t buf[PAGE_SIZE];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, node, sizeof(*node));
    return pager_write_page(pager, page_id, buf);
}

static DbStatus btree_alloc_node(Pager *pager, bool is_leaf,
                                 uint32_t *out_page_id) {
    uint32_t page_id = INVALID_PAGE_ID;
    DbStatus st = pager_alloc_page(pager, &page_id);
    if (st != DB_OK) {
        return st;
    }
    BTreeNode node;
    memset(&node, 0, sizeof(node));
    node.page_type = PAGE_TYPE_BTREE;
    node.is_leaf   = is_leaf ? 1U : 0U;
    node.num_keys  = 0U;
    st = btree_write_node(pager, page_id, &node);
    if (st != DB_OK) {
        return st;
    }
    *out_page_id = page_id;
    return DB_OK;
}

/* Finds an exact key match (including tombstones where vals[i].page_id == 0). */
static DbStatus btree_search_raw(Pager *pager, uint32_t root_page, int64_t key,
                                 uint32_t *out_page_id, uint16_t *out_idx,
                                 BTreeNode *out_node, bool *out_found) {
    *out_found = false;
    if (root_page == INVALID_PAGE_ID) {
        return DB_OK;
    }

    uint32_t cur = root_page;
    for (int depth = 0; depth < 64; depth++) {
        BTreeNode node;
        DbStatus st = btree_read_node(pager, cur, &node);
        if (st != DB_OK) {
            return st;
        }

        uint16_t i = 0;
        while (i < node.num_keys && key > node.keys[i]) {
            i++;
        }
        if (i < node.num_keys && key == node.keys[i]) {
            *out_page_id = cur;
            *out_idx     = i;
            *out_node    = node;
            *out_found   = true;
            return DB_OK;
        }
        if (node.is_leaf) {
            return DB_OK;
        }
        cur = node.children[i];
    }
    return DB_ERR_CORRUPT;
}

/* CLRS split: splits full child parent->children[child_idx] (2t-1 keys). */
static DbStatus btree_split_child(Pager *pager, uint32_t parent_page,
                                  BTreeNode *parent, uint16_t child_idx) {
    uint32_t left_page = parent->children[child_idx];
    BTreeNode left;
    DbStatus st = btree_read_node(pager, left_page, &left);
    if (st != DB_OK) {
        return st;
    }

    uint32_t right_page = INVALID_PAGE_ID;
    st = btree_alloc_node(pager, left.is_leaf != 0, &right_page);
    if (st != DB_OK) {
        return st;
    }

    BTreeNode right;
    memset(&right, 0, sizeof(right));
    right.page_type = PAGE_TYPE_BTREE;
    right.is_leaf   = left.is_leaf;
    right.num_keys  = (uint16_t)(BTREE_T - 1U);

    /* Copy upper (t - 1) keys and values to right sibling */
    for (uint16_t j = 0; j < BTREE_T - 1U; j++) {
        right.keys[j] = left.keys[j + BTREE_T];
        right.vals[j] = left.vals[j + BTREE_T];
    }
    if (!left.is_leaf) {
        for (uint16_t j = 0; j < BTREE_T; j++) {
            right.children[j] = left.children[j + BTREE_T];
        }
    }

    int64_t mid_key = left.keys[BTREE_T - 1U];
    RowLoc  mid_val = left.vals[BTREE_T - 1U];
    left.num_keys = (uint16_t)(BTREE_T - 1U);

    /* Shift parent children and keys right to insert median */
    for (int j = (int)parent->num_keys; j >= (int)child_idx + 1; j--) {
        parent->children[j + 1] = parent->children[j];
    }
    parent->children[child_idx + 1] = right_page;

    for (int j = (int)parent->num_keys - 1; j >= (int)child_idx; j--) {
        parent->keys[j + 1] = parent->keys[j];
        parent->vals[j + 1] = parent->vals[j];
    }
    parent->keys[child_idx] = mid_key;
    parent->vals[child_idx] = mid_val;
    parent->num_keys++;

    st = btree_write_node(pager, left_page, &left);
    if (st != DB_OK) {
        return st;
    }
    st = btree_write_node(pager, right_page, &right);
    if (st != DB_OK) {
        return st;
    }
    return btree_write_node(pager, parent_page, parent);
}

static DbStatus btree_insert_nonfull(Pager *pager, uint32_t page_id,
                                     int64_t key, RowLoc loc) {
    BTreeNode node;
    DbStatus st = btree_read_node(pager, page_id, &node);
    if (st != DB_OK) {
        return st;
    }

    int i = (int)node.num_keys - 1;
    if (node.is_leaf) {
        while (i >= 0 && key < node.keys[i]) {
            node.keys[i + 1] = node.keys[i];
            node.vals[i + 1] = node.vals[i];
            i--;
        }
        node.keys[i + 1] = key;
        node.vals[i + 1] = loc;
        node.num_keys++;
        return btree_write_node(pager, page_id, &node);
    }

    while (i >= 0 && key < node.keys[i]) {
        i--;
    }
    uint16_t child_idx = (uint16_t)(i + 1);

    BTreeNode child;
    st = btree_read_node(pager, node.children[child_idx], &child);
    if (st != DB_OK) {
        return st;
    }
    if (child.num_keys == BTREE_MAX_KEYS) {
        st = btree_split_child(pager, page_id, &node, child_idx);
        if (st != DB_OK) {
            return st;
        }
        if (key > node.keys[child_idx]) {
            child_idx++;
        }
    }
    return btree_insert_nonfull(pager, node.children[child_idx], key, loc);
}

DbStatus btree_create(Pager *pager, uint32_t *out_root_page) {
    if (!pager || !out_root_page) {
        return DB_ERR_INVALID;
    }
    return btree_alloc_node(pager, true, out_root_page);
}

DbStatus btree_search(Pager *pager, uint32_t root_page, int64_t key,
                      RowLoc *out_loc, bool *out_found) {
    if (!pager || !out_found) {
        return DB_ERR_INVALID;
    }
    uint32_t page_id = INVALID_PAGE_ID;
    uint16_t idx = 0;
    BTreeNode node;
    bool raw_found = false;

    DbStatus st = btree_search_raw(pager, root_page, key,
                                   &page_id, &idx, &node, &raw_found);
    if (st != DB_OK) {
        return st;
    }
    if (raw_found && node.vals[idx].page_id != INVALID_PAGE_ID) {
        if (out_loc) {
            *out_loc = node.vals[idx];
        }
        *out_found = true;
    } else {
        *out_found = false;
    }
    return DB_OK;
}

DbStatus btree_insert(Pager *pager, uint32_t *io_root_page, int64_t key,
                      RowLoc loc) {
    if (!pager || !io_root_page || *io_root_page == INVALID_PAGE_ID ||
        loc.page_id == INVALID_PAGE_ID) {
        return DB_ERR_INVALID;
    }

    /* Check for existing live key or reusable tombstone before splitting */
    uint32_t hit_page = INVALID_PAGE_ID;
    uint16_t hit_idx = 0;
    BTreeNode hit_node;
    bool raw_found = false;
    DbStatus st = btree_search_raw(pager, *io_root_page, key,
                                   &hit_page, &hit_idx, &hit_node, &raw_found);
    if (st != DB_OK) {
        return st;
    }
    if (raw_found) {
        if (hit_node.vals[hit_idx].page_id != INVALID_PAGE_ID) {
            return DB_ERR_DUPLICATE_KEY;
        }
        /* Reuse lazy-deleted tombstone slot in place */
        hit_node.vals[hit_idx] = loc;
        return btree_write_node(pager, hit_page, &hit_node);
    }

    uint32_t root_page = *io_root_page;
    BTreeNode root;
    st = btree_read_node(pager, root_page, &root);
    if (st != DB_OK) {
        return st;
    }

    if (root.num_keys == BTREE_MAX_KEYS) {
        uint32_t new_root_page = INVALID_PAGE_ID;
        st = btree_alloc_node(pager, false, &new_root_page);
        if (st != DB_OK) {
            return st;
        }
        BTreeNode new_root;
        memset(&new_root, 0, sizeof(new_root));
        new_root.page_type   = PAGE_TYPE_BTREE;
        new_root.is_leaf     = 0U;
        new_root.num_keys    = 0U;
        new_root.children[0] = root_page;

        st = btree_split_child(pager, new_root_page, &new_root, 0U);
        if (st != DB_OK) {
            return st;
        }
        *io_root_page = new_root_page;
        return btree_insert_nonfull(pager, new_root_page, key, loc);
    }

    return btree_insert_nonfull(pager, root_page, key, loc);
}

DbStatus btree_delete(Pager *pager, uint32_t root_page, int64_t key,
                      bool *out_deleted) {
    if (!pager) {
        return DB_ERR_INVALID;
    }
    if (out_deleted) {
        *out_deleted = false;
    }
    uint32_t hit_page = INVALID_PAGE_ID;
    uint16_t hit_idx = 0;
    BTreeNode hit_node;
    bool raw_found = false;

    DbStatus st = btree_search_raw(pager, root_page, key,
                                   &hit_page, &hit_idx, &hit_node, &raw_found);
    if (st != DB_OK) {
        return st;
    }
    if (!raw_found || hit_node.vals[hit_idx].page_id == INVALID_PAGE_ID) {
        return DB_OK;
    }
    hit_node.vals[hit_idx].page_id  = INVALID_PAGE_ID;
    hit_node.vals[hit_idx].slot_idx = 0U;
    st = btree_write_node(pager, hit_page, &hit_node);
    if (st == DB_OK && out_deleted) {
        *out_deleted = true;
    }
    return st;
}

DbStatus btree_update_loc(Pager *pager, uint32_t root_page, int64_t key,
                          RowLoc new_loc) {
    if (!pager || new_loc.page_id == INVALID_PAGE_ID) {
        return DB_ERR_INVALID;
    }
    uint32_t hit_page = INVALID_PAGE_ID;
    uint16_t hit_idx = 0;
    BTreeNode hit_node;
    bool raw_found = false;

    DbStatus st = btree_search_raw(pager, root_page, key,
                                   &hit_page, &hit_idx, &hit_node, &raw_found);
    if (st != DB_OK) {
        return st;
    }
    if (!raw_found || hit_node.vals[hit_idx].page_id == INVALID_PAGE_ID) {
        return DB_ERR_NOT_FOUND;
    }
    hit_node.vals[hit_idx] = new_loc;
    return btree_write_node(pager, hit_page, &hit_node);
}

uint32_t btree_height(Pager *pager, uint32_t root_page) {
    if (!pager || root_page == INVALID_PAGE_ID) {
        return 0U;
    }
    uint32_t cur = root_page;
    uint32_t height = 0U;
    for (int depth = 0; depth < 64; depth++) {
        BTreeNode node;
        if (btree_read_node(pager, cur, &node) != DB_OK) {
            return height;
        }
        height++;
        if (node.is_leaf) {
            return height;
        }
        cur = node.children[0];
    }
    return height;
}
