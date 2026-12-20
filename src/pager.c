#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "pager.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

static int pager_seek_offset(FILE *fp, uint64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64(fp, (long long)offset, origin);
#else
    return fseeko(fp, (off_t)offset, origin);
#endif
}

static int64_t pager_tell_offset(FILE *fp) {
#ifdef _WIN32
    return (int64_t)_ftelli64(fp);
#else
    return (int64_t)ftello(fp);
#endif
}

static void pager_sync_fd(FILE *fp) {
    fflush(fp);
#ifdef _WIN32
    (void)_commit(_fileno(fp));
#else
    (void)fsync(fileno(fp));
#endif
}

static DbStatus disk_write_page(Pager *pager, uint32_t page_id,
                                const uint8_t *buf) {
    uint64_t offset = (uint64_t)page_id * PAGE_SIZE;
    if (pager_seek_offset(pager->fp, offset, SEEK_SET) != 0) {
        return DB_ERR_IO;
    }
    if (fwrite(buf, 1, PAGE_SIZE, pager->fp) != PAGE_SIZE) {
        return DB_ERR_IO;
    }
    pager->stats.disk_writes++;
    return DB_OK;
}

static DbStatus disk_read_page(Pager *pager, uint32_t page_id,
                               uint8_t *buf) {
    uint64_t offset = (uint64_t)page_id * PAGE_SIZE;
    if (pager_seek_offset(pager->fp, offset, SEEK_SET) != 0) {
        return DB_ERR_IO;
    }
    if (fread(buf, 1, PAGE_SIZE, pager->fp) != PAGE_SIZE) {
        return DB_ERR_IO;
    }
    pager->stats.disk_reads++;
    return DB_OK;
}

static int cache_find_frame(const Pager *pager, uint32_t page_id) {
    for (uint32_t i = 0; i < CACHE_CAPACITY; i++) {
        if (pager->frames[i].valid && pager->frames[i].page_id == page_id) {
            return (int)i;
        }
    }
    return -1;
}

static DbStatus cache_acquire_frame(Pager *pager, uint32_t page_id,
                                    bool load_from_disk, int *out_idx) {
    int idx = cache_find_frame(pager, page_id);
    if (idx >= 0) {
        pager->stats.cache_hits++;
        pager->frames[idx].last_used = ++pager->lru_clock;
        *out_idx = idx;
        return DB_OK;
    }

    pager->stats.cache_misses++;

    /* Look for an unused frame first; otherwise pick the least recently used */
    int victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < CACHE_CAPACITY; i++) {
        if (!pager->frames[i].valid) {
            victim = (int)i;
            break;
        }
        if (pager->frames[i].last_used < oldest) {
            oldest = pager->frames[i].last_used;
            victim = (int)i;
        }
    }

    if (victim < 0) {
        return DB_ERR_NOMEM;
    }

    CacheFrame *frame = &pager->frames[victim];
    if (frame->valid) {
        if (frame->dirty) {
            DbStatus st = disk_write_page(pager, frame->page_id, frame->data);
            if (st != DB_OK) {
                return st;
            }
            frame->dirty = false;
        }
        pager->stats.evictions++;
    }

    if (load_from_disk) {
        DbStatus st = disk_read_page(pager, page_id, frame->data);
        if (st != DB_OK) {
            frame->valid = false;
            return st;
        }
    } else {
        memset(frame->data, 0, PAGE_SIZE);
    }

    frame->page_id   = page_id;
    frame->valid     = true;
    frame->dirty     = false;
    frame->last_used = ++pager->lru_clock;
    *out_idx = victim;
    return DB_OK;
}

DbStatus pager_open(const char *path, Pager **out_pager) {
    if (!path || !out_pager || path[0] == '\0') {
        return DB_ERR_INVALID;
    }

    Pager *pager = (Pager *)calloc(1, sizeof(Pager));
    if (!pager) {
        return DB_ERR_NOMEM;
    }
    msql_copy_str(pager->path, sizeof(pager->path), path);

    pager->fp = fopen(path, "r+b");
    if (!pager->fp) {
        pager->fp = fopen(path, "w+b");
        if (!pager->fp) {
            free(pager);
            return DB_ERR_IO;
        }
        pager->is_new_file = true;
        pager->num_pages = 0;
    } else {
        if (pager_seek_offset(pager->fp, 0, SEEK_END) != 0) {
            fclose(pager->fp);
            free(pager);
            return DB_ERR_IO;
        }
        int64_t fsize = pager_tell_offset(pager->fp);
        if (fsize < 0) {
            fclose(pager->fp);
            free(pager);
            return DB_ERR_IO;
        }
        if (fsize == 0) {
            pager->is_new_file = true;
            pager->num_pages = 0;
        } else {
            if ((fsize % (int64_t)PAGE_SIZE) != 0) {
                fclose(pager->fp);
                free(pager);
                return DB_ERR_CORRUPT;
            }
            pager->is_new_file = false;
            pager->num_pages = (uint32_t)(fsize / (int64_t)PAGE_SIZE);
        }
    }

    *out_pager = pager;
    return DB_OK;
}

DbStatus pager_read_page(Pager *pager, uint32_t page_id, void *out_buf) {
    if (!pager || !out_buf) {
        return DB_ERR_INVALID;
    }
    if (page_id >= pager->num_pages) {
        return DB_ERR_IO;
    }

    int idx = -1;
    DbStatus st = cache_acquire_frame(pager, page_id, true, &idx);
    if (st != DB_OK) {
        return st;
    }
    memcpy(out_buf, pager->frames[idx].data, PAGE_SIZE);
    return DB_OK;
}

DbStatus pager_write_page(Pager *pager, uint32_t page_id, const void *in_buf) {
    if (!pager || !in_buf) {
        return DB_ERR_INVALID;
    }
    if (page_id >= pager->num_pages) {
        return DB_ERR_IO;
    }

    int idx = -1;
    DbStatus st = cache_acquire_frame(pager, page_id, false, &idx);
    if (st != DB_OK) {
        return st;
    }
    memcpy(pager->frames[idx].data, in_buf, PAGE_SIZE);
    pager->frames[idx].dirty = true;
    return DB_OK;
}

DbStatus pager_alloc_page(Pager *pager, uint32_t *out_page_id) {
    if (!pager || !out_page_id) {
        return DB_ERR_INVALID;
    }

    uint32_t new_id = pager->num_pages;
    uint8_t zero[PAGE_SIZE];
    memset(zero, 0, sizeof(zero));

    DbStatus st = disk_write_page(pager, new_id, zero);
    if (st != DB_OK) {
        return st;
    }
    pager->num_pages++;

    int idx = -1;
    st = cache_acquire_frame(pager, new_id, false, &idx);
    if (st != DB_OK) {
        return st;
    }
    pager->frames[idx].dirty = false;
    *out_page_id = new_id;
    return DB_OK;
}

DbStatus pager_flush_all(Pager *pager) {
    if (!pager || !pager->fp) {
        return DB_ERR_INVALID;
    }

    for (uint32_t i = 0; i < CACHE_CAPACITY; i++) {
        CacheFrame *frame = &pager->frames[i];
        if (frame->valid && frame->dirty) {
            DbStatus st = disk_write_page(pager, frame->page_id, frame->data);
            if (st != DB_OK) {
                return st;
            }
            frame->dirty = false;
        }
    }
    pager_sync_fd(pager->fp);
    pager->stats.flushes++;
    return DB_OK;
}

DbStatus pager_close(Pager *pager) {
    if (!pager) {
        return DB_ERR_INVALID;
    }
    DbStatus st = pager_flush_all(pager);
    if (pager->fp) {
        if (fclose(pager->fp) != 0 && st == DB_OK) {
            st = DB_ERR_IO;
        }
        pager->fp = NULL;
    }
    free(pager);
    return st;
}
