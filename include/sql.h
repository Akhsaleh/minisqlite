#ifndef MINISQLITE_SQL_H
#define MINISQLITE_SQL_H

#include "catalog.h"
#include "common.h"

typedef enum {
    STMT_CREATE_TABLE = 1,
    STMT_DROP_TABLE,
    STMT_INSERT,
    STMT_SELECT,
    STMT_UPDATE,
    STMT_DELETE,
    STMT_META
} StmtType;

typedef enum {
    META_HELP = 1,
    META_TABLES,
    META_SCHEMA,
    META_STATS,
    META_EXIT
} MetaType;

typedef enum {
    OP_EQ = 1,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE
} CmpOp;

typedef enum {
    LOGIC_NONE = 0,
    LOGIC_AND,
    LOGIC_OR
} LogicOp;

typedef struct {
    char  col_name[MAX_NAME_LEN];
    CmpOp op;
    Value value;
} WhereCond;

typedef struct {
    WhereCond conds[MAX_WHERE_CONDS];
    LogicOp   ops[MAX_WHERE_CONDS]; /* ops[i] joins conds[i-1] and conds[i] */
    int       count;
} WhereClause;

typedef struct {
    StmtType type;
    char     table_name[MAX_NAME_LEN];

    /* CREATE TABLE */
    ColumnSpec cols[MAX_COLS];
    uint8_t    col_count;

    /* INSERT */
    Value   values[MAX_COLS];
    uint8_t value_count;

    /* SELECT */
    bool        select_all;
    char        select_cols[MAX_COLS][MAX_NAME_LEN];
    uint8_t     select_col_count;
    bool        has_order_by;
    char        order_col[MAX_NAME_LEN];
    bool        order_desc;
    bool        has_limit;
    uint32_t    limit_count;

    /* UPDATE */
    char    set_cols[MAX_UPDATE_SETS][MAX_NAME_LEN];
    Value   set_vals[MAX_UPDATE_SETS];
    uint8_t set_count;

    /* SELECT / UPDATE / DELETE */
    WhereClause where;

    /* Dot meta-commands */
    MetaType meta_type;
    char     meta_arg[MAX_NAME_LEN];
} Statement;

DbStatus sql_parse(const char *input, Statement *out_stmt,
                   char *err_buf, size_t err_buf_sz);

#endif /* MINISQLITE_SQL_H */
