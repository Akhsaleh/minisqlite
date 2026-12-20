#include "sql.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_INT,
    TOK_FLOAT,
    TOK_STRING,
    TOK_STAR,
    TOK_COMMA,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_SEMI,
    TOK_EQ,
    TOK_NE,
    TOK_LT,
    TOK_LE,
    TOK_GT,
    TOK_GE,
    TOK_ERR
} TokKind;

typedef struct {
    TokKind kind;
    char    text[MAX_TEXT_LEN];
    int64_t int_val;
    double  float_val;
} Token;

typedef struct {
    const char *src;
    size_t      pos;
    Token       cur;
    char       *err_buf;
    size_t      err_buf_sz;
    bool        failed;
} Parser;

static void set_error(Parser *p, const char *fmt, ...) {
    if (p->failed) {
        return;
    }
    p->failed = true;
    if (!p->err_buf || p->err_buf_sz == 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    vsnprintf(p->err_buf, p->err_buf_sz, fmt, args);
    va_end(args);
}

static void skip_ws_and_comments(Parser *p) {
    while (p->src[p->pos] != '\0') {
        if (isspace((unsigned char)p->src[p->pos])) {
            p->pos++;
        } else if (p->src[p->pos] == '-' && p->src[p->pos + 1] == '-') {
            p->pos += 2;
            while (p->src[p->pos] != '\0' && p->src[p->pos] != '\n') {
                p->pos++;
            }
        } else {
            break;
        }
    }
}

static void next_token(Parser *p) {
    skip_ws_and_comments(p);
    memset(&p->cur, 0, sizeof(p->cur));

    char c = p->src[p->pos];
    if (c == '\0') {
        p->cur.kind = TOK_EOF;
        return;
    }

    /* Single-character punctuation */
    switch (c) {
        case '*': p->pos++; p->cur.kind = TOK_STAR;   return;
        case ',': p->pos++; p->cur.kind = TOK_COMMA;  return;
        case '(': p->pos++; p->cur.kind = TOK_LPAREN; return;
        case ')': p->pos++; p->cur.kind = TOK_RPAREN; return;
        case ';': p->pos++; p->cur.kind = TOK_SEMI;   return;
        case '=': p->pos++; p->cur.kind = TOK_EQ;     return;
        default: break;
    }

    /* Comparison operators */
    if (c == '!') {
        if (p->src[p->pos + 1] == '=') {
            p->pos += 2;
            p->cur.kind = TOK_NE;
            return;
        }
        set_error(p, "Unexpected character '!'");
        p->cur.kind = TOK_ERR;
        return;
    }
    if (c == '<') {
        if (p->src[p->pos + 1] == '=') {
            p->pos += 2;
            p->cur.kind = TOK_LE;
        } else if (p->src[p->pos + 1] == '>') {
            p->pos += 2;
            p->cur.kind = TOK_NE;
        } else {
            p->pos++;
            p->cur.kind = TOK_LT;
        }
        return;
    }
    if (c == '>') {
        if (p->src[p->pos + 1] == '=') {
            p->pos += 2;
            p->cur.kind = TOK_GE;
        } else {
            p->pos++;
            p->cur.kind = TOK_GT;
        }
        return;
    }

    /* Single-quoted string literal with '' escape */
    if (c == '\'') {
        p->pos++;
        size_t len = 0;
        while (p->src[p->pos] != '\0') {
            if (p->src[p->pos] == '\'') {
                if (p->src[p->pos + 1] == '\'') {
                    if (len + 1 >= MAX_TEXT_LEN) {
                        set_error(p, "String literal exceeds max length (%u)",
                                  MAX_TEXT_LEN - 1U);
                        p->cur.kind = TOK_ERR;
                        return;
                    }
                    p->cur.text[len++] = '\'';
                    p->pos += 2;
                } else {
                    p->pos++;
                    p->cur.text[len] = '\0';
                    p->cur.kind = TOK_STRING;
                    return;
                }
            } else {
                if (len + 1 >= MAX_TEXT_LEN) {
                    set_error(p, "String literal exceeds max length (%u)",
                              MAX_TEXT_LEN - 1U);
                    p->cur.kind = TOK_ERR;
                    return;
                }
                p->cur.text[len++] = p->src[p->pos++];
            }
        }
        set_error(p, "Unterminated string literal");
        p->cur.kind = TOK_ERR;
        return;
    }

    /* Signed or unsigned integer / float literal */
    if (isdigit((unsigned char)c) ||
        ((c == '-' || c == '+') && isdigit((unsigned char)p->src[p->pos + 1]))) {
        size_t start = p->pos;
        if (c == '-' || c == '+') {
            p->pos++;
        }
        while (isdigit((unsigned char)p->src[p->pos])) {
            p->pos++;
        }
        bool is_float = false;
        if (p->src[p->pos] == '.') {
            is_float = true;
            p->pos++;
            if (!isdigit((unsigned char)p->src[p->pos])) {
                set_error(p, "Malformed numeric literal");
                p->cur.kind = TOK_ERR;
                return;
            }
            while (isdigit((unsigned char)p->src[p->pos])) {
                p->pos++;
            }
        }
        size_t nlen = p->pos - start;
        if (nlen >= MAX_TEXT_LEN) {
            set_error(p, "Numeric literal too long");
            p->cur.kind = TOK_ERR;
            return;
        }
        memcpy(p->cur.text, p->src + start, nlen);
        p->cur.text[nlen] = '\0';

        errno = 0;
        char *endp = NULL;
        if (is_float) {
            double d = strtod(p->cur.text, &endp);
            if (errno == ERANGE || endp != p->cur.text + nlen) {
                set_error(p, "Invalid float literal '%s'", p->cur.text);
                p->cur.kind = TOK_ERR;
                return;
            }
            p->cur.float_val = d;
            p->cur.kind = TOK_FLOAT;
        } else {
            long long v = strtoll(p->cur.text, &endp, 10);
            if (errno == ERANGE || endp != p->cur.text + nlen) {
                set_error(p, "Invalid integer literal '%s'", p->cur.text);
                p->cur.kind = TOK_ERR;
                return;
            }
            p->cur.int_val = (int64_t)v;
            p->cur.kind = TOK_INT;
        }
        return;
    }

    /* Identifier or keyword */
    if (isalpha((unsigned char)c) || c == '_') {
        size_t start = p->pos;
        while (isalnum((unsigned char)p->src[p->pos]) ||
               p->src[p->pos] == '_') {
            p->pos++;
        }
        size_t ilen = p->pos - start;
        if (ilen >= MAX_NAME_LEN) {
            set_error(p, "Identifier too long (max %u chars)",
                      MAX_NAME_LEN - 1U);
            p->cur.kind = TOK_ERR;
            return;
        }
        memcpy(p->cur.text, p->src + start, ilen);
        p->cur.text[ilen] = '\0';
        p->cur.kind = TOK_IDENT;
        return;
    }

    set_error(p, "Unexpected character '%c'", c);
    p->cur.kind = TOK_ERR;
}

static bool tok_is_kw(const Parser *p, const char *kw) {
    return p->cur.kind == TOK_IDENT && msql_stricmp(p->cur.text, kw) == 0;
}

static bool expect_kw(Parser *p, const char *kw) {
    if (!tok_is_kw(p, kw)) {
        set_error(p, "Expected keyword '%s'", kw);
        return false;
    }
    next_token(p);
    return true;
}

static bool expect_kind(Parser *p, TokKind kind, const char *desc) {
    if (p->cur.kind != kind) {
        set_error(p, "Expected %s", desc);
        return false;
    }
    next_token(p);
    return true;
}

static bool parse_ident_into(Parser *p, char *dst, size_t dst_sz,
                             const char *what) {
    if (p->cur.kind != TOK_IDENT) {
        set_error(p, "Expected %s", what);
        return false;
    }
    msql_copy_str(dst, dst_sz, p->cur.text);
    next_token(p);
    return true;
}

static bool parse_value(Parser *p, Value *out_val) {
    memset(out_val, 0, sizeof(*out_val));
    if (p->cur.kind == TOK_INT) {
        out_val->type = COL_INT;
        out_val->int_val = p->cur.int_val;
        next_token(p);
        return true;
    }
    if (p->cur.kind == TOK_FLOAT) {
        out_val->type = COL_FLOAT;
        out_val->float_val = p->cur.float_val;
        next_token(p);
        return true;
    }
    if (p->cur.kind == TOK_STRING) {
        out_val->type = COL_TEXT;
        msql_copy_str(out_val->text_val, sizeof(out_val->text_val),
                      p->cur.text);
        next_token(p);
        return true;
    }
    set_error(p, "Expected literal value (INT, FLOAT, or 'TEXT')");
    return false;
}

static bool parse_cmp_op(Parser *p, CmpOp *out_op) {
    switch (p->cur.kind) {
        case TOK_EQ: *out_op = OP_EQ; break;
        case TOK_NE: *out_op = OP_NE; break;
        case TOK_LT: *out_op = OP_LT; break;
        case TOK_LE: *out_op = OP_LE; break;
        case TOK_GT: *out_op = OP_GT; break;
        case TOK_GE: *out_op = OP_GE; break;
        default:
            set_error(p, "Expected comparison operator (=, !=, <, <=, >, >=)");
            return false;
    }
    next_token(p);
    return true;
}

static bool parse_where_clause(Parser *p, WhereClause *where) {
    where->count = 0;
    if (!tok_is_kw(p, "WHERE")) {
        return true;
    }
    next_token(p);

    while (true) {
        if (where->count >= (int)MAX_WHERE_CONDS) {
            set_error(p, "Too many WHERE conditions (max %u)", MAX_WHERE_CONDS);
            return false;
        }
        int idx = where->count;
        if (idx == 0) {
            where->ops[idx] = LOGIC_NONE;
        }
        if (!parse_ident_into(p, where->conds[idx].col_name, MAX_NAME_LEN,
                              "column name in WHERE clause")) {
            return false;
        }
        if (!parse_cmp_op(p, &where->conds[idx].op)) {
            return false;
        }
        if (!parse_value(p, &where->conds[idx].value)) {
            return false;
        }
        where->count++;

        if (tok_is_kw(p, "AND")) {
            if (where->count >= (int)MAX_WHERE_CONDS) {
                set_error(p, "Too many WHERE conditions (max %u)",
                          MAX_WHERE_CONDS);
                return false;
            }
            where->ops[where->count] = LOGIC_AND;
            next_token(p);
        } else if (tok_is_kw(p, "OR")) {
            if (where->count >= (int)MAX_WHERE_CONDS) {
                set_error(p, "Too many WHERE conditions (max %u)",
                          MAX_WHERE_CONDS);
                return false;
            }
            where->ops[where->count] = LOGIC_OR;
            next_token(p);
        } else {
            break;
        }
    }
    return true;
}

static bool finish_stmt(Parser *p) {
    if (p->cur.kind == TOK_SEMI) {
        next_token(p);
    }
    if (p->cur.kind != TOK_EOF) {
        set_error(p, "Unexpected trailing token '%s'", p->cur.text);
        return false;
    }
    return true;
}

static bool parse_create_table(Parser *p, Statement *stmt) {
    stmt->type = STMT_CREATE_TABLE;
    if (!expect_kw(p, "TABLE")) {
        return false;
    }
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    if (!expect_kind(p, TOK_LPAREN, "'('")) {
        return false;
    }

    while (true) {
        if (stmt->col_count >= MAX_COLS) {
            set_error(p, "Too many columns (max %u)", MAX_COLS);
            return false;
        }
        ColumnSpec *col = &stmt->cols[stmt->col_count];
        memset(col, 0, sizeof(*col));
        if (!parse_ident_into(p, col->name, MAX_NAME_LEN, "column name")) {
            return false;
        }
        if (tok_is_kw(p, "INT") || tok_is_kw(p, "INTEGER")) {
            col->type = COL_INT;
            next_token(p);
        } else if (tok_is_kw(p, "FLOAT") || tok_is_kw(p, "REAL") ||
                   tok_is_kw(p, "DOUBLE")) {
            col->type = COL_FLOAT;
            next_token(p);
        } else if (tok_is_kw(p, "TEXT") || tok_is_kw(p, "STRING") ||
                   tok_is_kw(p, "VARCHAR")) {
            col->type = COL_TEXT;
            next_token(p);
        } else {
            set_error(p, "Expected column type (INT, FLOAT, or TEXT)");
            return false;
        }
        if (tok_is_kw(p, "PRIMARY")) {
            next_token(p);
            if (!expect_kw(p, "KEY")) {
                return false;
            }
            col->is_pk = true;
        }
        stmt->col_count++;

        if (p->cur.kind == TOK_COMMA) {
            next_token(p);
        } else {
            break;
        }
    }

    if (!expect_kind(p, TOK_RPAREN, "')'")) {
        return false;
    }
    return finish_stmt(p);
}

static bool parse_drop_table(Parser *p, Statement *stmt) {
    stmt->type = STMT_DROP_TABLE;
    if (!expect_kw(p, "TABLE")) {
        return false;
    }
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    return finish_stmt(p);
}

static bool parse_insert(Parser *p, Statement *stmt) {
    stmt->type = STMT_INSERT;
    if (!expect_kw(p, "INTO")) {
        return false;
    }
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    if (!expect_kw(p, "VALUES")) {
        return false;
    }
    if (!expect_kind(p, TOK_LPAREN, "'('")) {
        return false;
    }
    while (true) {
        if (stmt->value_count >= MAX_COLS) {
            set_error(p, "Too many values in INSERT (max %u)", MAX_COLS);
            return false;
        }
        if (!parse_value(p, &stmt->values[stmt->value_count])) {
            return false;
        }
        stmt->value_count++;
        if (p->cur.kind == TOK_COMMA) {
            next_token(p);
        } else {
            break;
        }
    }
    if (!expect_kind(p, TOK_RPAREN, "')'")) {
        return false;
    }
    return finish_stmt(p);
}

static bool parse_select(Parser *p, Statement *stmt) {
    stmt->type = STMT_SELECT;
    if (p->cur.kind == TOK_STAR) {
        stmt->select_all = true;
        next_token(p);
    } else {
        stmt->select_all = false;
        while (true) {
            if (stmt->select_col_count >= MAX_COLS) {
                set_error(p, "Too many selected columns (max %u)", MAX_COLS);
                return false;
            }
            if (!parse_ident_into(p, stmt->select_cols[stmt->select_col_count],
                                  MAX_NAME_LEN, "column name or '*'")) {
                return false;
            }
            stmt->select_col_count++;
            if (p->cur.kind == TOK_COMMA) {
                next_token(p);
            } else {
                break;
            }
        }
    }

    if (!expect_kw(p, "FROM")) {
        return false;
    }
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    if (!parse_where_clause(p, &stmt->where)) {
        return false;
    }

    if (tok_is_kw(p, "ORDER")) {
        next_token(p);
        if (!expect_kw(p, "BY")) {
            return false;
        }
        stmt->has_order_by = true;
        if (!parse_ident_into(p, stmt->order_col, MAX_NAME_LEN,
                              "column name after ORDER BY")) {
            return false;
        }
        if (tok_is_kw(p, "ASC")) {
            stmt->order_desc = false;
            next_token(p);
        } else if (tok_is_kw(p, "DESC")) {
            stmt->order_desc = true;
            next_token(p);
        }
    }

    if (tok_is_kw(p, "LIMIT")) {
        next_token(p);
        if (p->cur.kind != TOK_INT || p->cur.int_val < 0) {
            set_error(p, "LIMIT requires a non-negative integer");
            return false;
        }
        stmt->has_limit = true;
        stmt->limit_count = (uint32_t)p->cur.int_val;
        next_token(p);
    }

    return finish_stmt(p);
}

static bool parse_update(Parser *p, Statement *stmt) {
    stmt->type = STMT_UPDATE;
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    if (!expect_kw(p, "SET")) {
        return false;
    }
    while (true) {
        if (stmt->set_count >= MAX_UPDATE_SETS) {
            set_error(p, "Too many assignments in SET (max %u)",
                      MAX_UPDATE_SETS);
            return false;
        }
        if (!parse_ident_into(p, stmt->set_cols[stmt->set_count], MAX_NAME_LEN,
                              "column name in SET")) {
            return false;
        }
        if (!expect_kind(p, TOK_EQ, "'='")) {
            return false;
        }
        if (!parse_value(p, &stmt->set_vals[stmt->set_count])) {
            return false;
        }
        stmt->set_count++;
        if (p->cur.kind == TOK_COMMA) {
            next_token(p);
        } else {
            break;
        }
    }
    if (!parse_where_clause(p, &stmt->where)) {
        return false;
    }
    return finish_stmt(p);
}

static bool parse_delete(Parser *p, Statement *stmt) {
    stmt->type = STMT_DELETE;
    if (!expect_kw(p, "FROM")) {
        return false;
    }
    if (!parse_ident_into(p, stmt->table_name, MAX_NAME_LEN, "table name")) {
        return false;
    }
    if (!parse_where_clause(p, &stmt->where)) {
        return false;
    }
    return finish_stmt(p);
}

static DbStatus parse_meta(const char *s, Statement *stmt,
                           char *err_buf, size_t err_buf_sz) {
    char cmd[MAX_NAME_LEN] = {0};
    char arg[MAX_NAME_LEN] = {0};
    const char *p = s;
    size_t i = 0;

    while (*p && !isspace((unsigned char)*p) && *p != ';') {
        if (i + 1 >= sizeof(cmd)) {
            if (err_buf && err_buf_sz > 0) {
                snprintf(err_buf, err_buf_sz, "Unknown dot command");
            }
            return DB_ERR_SYNTAX;
        }
        cmd[i++] = *p++;
    }
    cmd[i] = '\0';

    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    i = 0;
    while (*p && !isspace((unsigned char)*p) && *p != ';') {
        if (i + 1 < sizeof(arg)) {
            arg[i++] = *p;
        }
        p++;
    }
    arg[i] = '\0';

    stmt->type = STMT_META;
    msql_copy_str(stmt->meta_arg, sizeof(stmt->meta_arg), arg);

    if (msql_stricmp(cmd, ".help") == 0) {
        stmt->meta_type = META_HELP;
    } else if (msql_stricmp(cmd, ".tables") == 0) {
        stmt->meta_type = META_TABLES;
    } else if (msql_stricmp(cmd, ".schema") == 0) {
        stmt->meta_type = META_SCHEMA;
    } else if (msql_stricmp(cmd, ".stats") == 0) {
        stmt->meta_type = META_STATS;
    } else if (msql_stricmp(cmd, ".exit") == 0 ||
               msql_stricmp(cmd, ".quit") == 0) {
        stmt->meta_type = META_EXIT;
    } else {
        if (err_buf && err_buf_sz > 0) {
            snprintf(err_buf, err_buf_sz,
                     "Unknown command '%s' (try .help)", cmd);
        }
        return DB_ERR_SYNTAX;
    }
    return DB_OK;
}

DbStatus sql_parse(const char *input, Statement *out_stmt,
                   char *err_buf, size_t err_buf_sz) {
    if (!input || !out_stmt) {
        return DB_ERR_INVALID;
    }
    memset(out_stmt, 0, sizeof(*out_stmt));
    if (err_buf && err_buf_sz > 0) {
        err_buf[0] = '\0';
    }

    const char *s = input;
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    if (*s == '\0') {
        return DB_ERR_INVALID;
    }
    if (*s == '.') {
        return parse_meta(s, out_stmt, err_buf, err_buf_sz);
    }

    Parser p;
    memset(&p, 0, sizeof(p));
    p.src = s;
    p.pos = 0;
    p.err_buf = err_buf;
    p.err_buf_sz = err_buf_sz;

    next_token(&p);
    if (p.failed || p.cur.kind == TOK_EOF) {
        return DB_ERR_SYNTAX;
    }

    bool ok = false;
    if (tok_is_kw(&p, "CREATE")) {
        next_token(&p);
        ok = parse_create_table(&p, out_stmt);
    } else if (tok_is_kw(&p, "DROP")) {
        next_token(&p);
        ok = parse_drop_table(&p, out_stmt);
    } else if (tok_is_kw(&p, "INSERT")) {
        next_token(&p);
        ok = parse_insert(&p, out_stmt);
    } else if (tok_is_kw(&p, "SELECT")) {
        next_token(&p);
        ok = parse_select(&p, out_stmt);
    } else if (tok_is_kw(&p, "UPDATE")) {
        next_token(&p);
        ok = parse_update(&p, out_stmt);
    } else if (tok_is_kw(&p, "DELETE")) {
        next_token(&p);
        ok = parse_delete(&p, out_stmt);
    } else {
        set_error(&p, "Unknown SQL keyword '%s'", p.cur.text);
        ok = false;
    }

    return (ok && !p.failed) ? DB_OK : DB_ERR_SYNTAX;
}
