#ifndef MINISQLITE_PAGER_H
#define MINISQLITE_PAGER_H

#include "common.h"

typedef struct {
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t disk_reads;
    uint64_t disk_writes;
    uint64_t evictions;
    uint64_t flushes;
} PagerStats;

typedef struct {
    uint32_t page_id;
    bool     valid;
    bool     dirty;
    uint64_t last_used;
    uint8_t  data[PAGE_SIZE];
} CacheFrame;

typedef struct {
    FILE       *fp;
    char        path[MAX_PATH_LEN];
    uint32_t    num_pages;
    bool        is_new_file;
    uint64_t    lru_clock;
    CacheFrame  frames[CACHE_CAPACITY];
    PagerStats  stats;
} Pager;

DbStatus pager_open(const char *path, Pager **out_pager);
DbStatus pager_close(Pager *pager);
DbStatus pager_read_page(Pager *pager, uint32_t page_id, void *out_buf);
DbStatus pager_write_page(Pager *pager, uint32_t page_id, const void *in_buf);
DbStatus pager_alloc_page(Pager *pager, uint32_t *out_page_id);
DbStatus pager_flush_all(Pager *pager);

#endif /* MINISQLITE_PAGER_H */
