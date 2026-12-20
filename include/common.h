#ifndef MINISQLITE_COMMON_H
#define MINISQLITE_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Engine limits and on-disk geometry */
#define MINISQLITE_VERSION   "1.0.0"
#define DB_MAGIC             "MSQLDB01"
#define DB_FORMAT_VERSION    1U

#define PAGE_SIZE            4096U
#define CACHE_CAPACITY       64U     /* 64 * 4096 = 256 KB LRU buffer pool */
#define MAX_TABLES           12U
#define MAX_COLS             8U
#define MAX_NAME_LEN         24U
#define MAX_TEXT_LEN         64U
#define MAX_WHERE_CONDS      4U
#define MAX_UPDATE_SETS      8U
#define MAX_PATH_LEN         512U

/* B-Tree minimum degree t (max keys = 2t - 1, max children = 2t) */
#define BTREE_T              16U
#define BTREE_MAX_KEYS       (2U * BTREE_T - 1U)   /* 31 */
#define BTREE_MAX_CHILDREN   (2U * BTREE_T)        /* 32 */

/* Page type identifiers stored in byte 0 of data and B-Tree pages */
#define PAGE_TYPE_CATALOG    0U
#define PAGE_TYPE_DATA       1U
#define PAGE_TYPE_BTREE      2U

/* Invalid page sentinel (Page 0 is always the catalog page) */
#define INVALID_PAGE_ID      0U

typedef enum {
    DB_OK = 0,
    DB_ERR_IO,
    DB_ERR_CORRUPT,
    DB_ERR_NOMEM,
    DB_ERR_SYNTAX,
    DB_ERR_NOT_FOUND,
    DB_ERR_EXISTS,
    DB_ERR_DUPLICATE_KEY,
    DB_ERR_TYPE_MISMATCH,
    DB_ERR_LIMIT,
    DB_ERR_INVALID
} DbStatus;

typedef enum {
    COL_INT   = 1,
    COL_FLOAT = 2,
    COL_TEXT  = 3
} ColType;

typedef struct {
    ColType type;
    int64_t int_val;
    double  float_val;
    char    text_val[MAX_TEXT_LEN];
} Value;

typedef struct {
    uint32_t page_id;   /* 0 indicates invalid / deleted tombstone */
    uint32_t slot_idx;
} RowLoc;

/* Public status formatter (implemented in src/db.c) */
const char *db_status_str(DbStatus status);

/* Portable C11 helpers (implemented in src/catalog.c) */
int  msql_stricmp(const char *a, const char *b);
void msql_copy_str(char *dst, size_t dst_sz, const char *src);
const char *col_type_name(ColType type);

#endif /* MINISQLITE_COMMON_H */
