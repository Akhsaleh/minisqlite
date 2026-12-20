# MiniSQLite — Embedded SQL Database Engine in C

**MiniSQLite** is a lightweight, zero-dependency embedded SQL database engine written in standard **C11** for **CSC4041 — Systems Programming**. Like SQLite, it runs inside the same process as the application with no separate server, persisting tables, schemas, and B-Tree indexes inside a single binary `.db` file organized into fixed 4 KB pages.

---

## Key Features

- **Single-File Binary Storage (4 KB pages):** Catalog metadata (Page 0), linked data pages, and B-Tree index nodes stored inside one portable binary file.
- **LRU Page Cache (Buffer Pool):** 64-frame (256 KB) in-memory Least-Recently-Used page cache tracking hits, misses, disk I/O, evictions, and flushes.
- **Disk-Backed B-Tree Primary-Key Index:** CLRS top-down B-Tree (`t = 16`, up to 31 keys/node) for `INT PRIMARY KEY` columns with lazy-tombstone deletion and fast $O(\log n)$ lookups on `WHERE pk = value`.
- **SQL Subset & Recursive-Descent Parser:** Case-insensitive tokenizer and parser supporting:
  - `CREATE TABLE name (col TYPE [PRIMARY KEY], ...)` (`INT`, `FLOAT`, `TEXT`)
  - `DROP TABLE name`
  - `INSERT INTO name VALUES (...)`
  - `SELECT * | cols FROM name [WHERE ...] [ORDER BY col [ASC|DESC]] [LIMIT n]`
  - `UPDATE name SET col = val [, ...] [WHERE ...]`
  - `DELETE FROM name [WHERE ...]`
  - `WHERE` operators: `=`, `!=`, `<>`, `<`, `<=`, `>`, `>=`, `AND`, `OR` (with `AND` precedence)
  - `--` comments, single-quoted strings with `''` escaping, signed numbers, and `INT`-to-`FLOAT` coercion
- **Dual Interface:** Interactive CLI REPL (`minisqlite`) **and** embeddable C library API (`db.h`: `db_open`, `db_exec`, `db_close`).
- **Durability:** Every mutating statement flushes the catalog and dirty cache pages via `fflush` + `_commit` (Windows) / `fsync` (POSIX).

---

## Build & Run

### Option 1: Windows (`build.bat`)
```bat
cd project
build.bat
build\test_db.exe
build\embed_demo.exe
build\minisqlite.exe school.db
```

### Option 2: `mingw32-make` (Windows) / `make` (Linux/macOS)
```bash
cd project
mingw32-make
mingw32-make test
```

All targets compile strictly with `-std=c11 -Wall -Wextra -Werror -O2 -Iinclude`.

---

## Interactive CLI Dot Commands

| Command | Description |
| :--- | :--- |
| `.help` | Show available commands and SQL syntax |
| `.tables` | List all tables in the database |
| `.schema [table]` | Display schema, row count, row size, and B-Tree root page |
| `.stats` | Show file size, pager cache hit rate, I/O counts, evictions, and B-Tree heights |
| `.exit` / `.quit` | Flush all dirty pages and exit cleanly |

---

## Architecture

```text
  User / Host C App
     │           │
     ▼           ▼
  CLI REPL   C API (db.h)
     └─────┬─────┘
           ▼
      SQL Parser (sql.c)         ── Tokenizer + Recursive-Descent AST
           ▼
      Executor (executor.c)      ── B-Tree Fast Path / Full Scan / Merge Sort
           ├──► Table Engine (table.c)    ── Packed Row Serialization & Slot Reuse
           ├──► B-Tree Index (btree.c)    ── Top-Down Splits & Tombstones (t = 16)
           └──► Catalog (catalog.c)       ── Page 0 Schema Directory
           ▼
      Pager & LRU Cache (pager.c)── 4096-byte Pages, 64-Frame Cache, _commit/fsync
           ▼
      Single Binary File (*.db)
```

---

## Project Layout

| Path | Responsibility |
| :--- | :--- |
| `include/common.h` | Shared constants, limits, `DbStatus`, `ColType`, `Value`, `RowLoc` |
| `include/pager.h`, `src/pager.c` | 4 KB page I/O, 64-frame LRU buffer pool, durable flush/sync |
| `include/catalog.h`, `src/catalog.c` | Page 0 header (`MSQLDB01`), table schema directory |
| `include/btree.h`, `src/btree.c` | Disk-backed B-Tree (`t = 16`) with top-down splitting and tombstones |
| `include/table.h`, `src/table.c` | Linked data pages, `memcpy`-safe serialization, slot reuse |
| `include/sql.h`, `src/sql.c` | Tokenizer, recursive-descent SQL parser, dot-commands |
| `include/executor.h`, `src/executor.c` | Query planner/executor, `WHERE`, merge sort, ASCII table output |
| `include/db.h`, `src/db.c` | Public embedded API (`db_open`, `db_exec`, `db_close`) |
| `src/main.c` | Interactive and piped REPL front-end |
| `examples/embed_demo.c` | Minimal C program demonstrating direct library embedding |
| `tests/test_db.c` | Automated unit, persistence, B-Tree stress, and LRU eviction tests |
| `Makefile`, `build.bat` | Build scripts for GNU Make and Windows `gcc` |
