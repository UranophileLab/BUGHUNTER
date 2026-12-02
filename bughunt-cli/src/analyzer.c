#include "bughunt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_VARS 256
#define MAX_CALL_ARGS 32
#define MAX_DEPTH 128

typedef enum {
    ALLOC_NONE = 0,
    ALLOC_MALLOC,
    ALLOC_NEW,
    ALLOC_NEW_ARRAY,
    ALLOC_FREED,
    ALLOC_ESCAPED
} AllocState;

typedef struct {
    char name[64];
    int decl_depth;
    int decl_line;
    size_t decl_tok_idx;
    bool is_pointer;
    bool is_array;
    long array_size;
    bool is_static;
    bool is_unsigned;
    bool is_param;

    AllocState alloc_state;
    int alloc_line;
    int alloc_col;
    int free_line;
    int free_depth;
    bool freed_in_early_exit;
    bool null_checked;
    int null_check_guard_depth; /* >0 while inside `if (!p)` / `if (p == NULL)` */
    bool null_deref_reported;
    bool uaf_reported;
    bool leak_reported;
} VarInfo;

typedef struct {
    bool in_func;
    int func_depth;
    VarInfo vars[MAX_VARS];
    size_t var_count;
} FuncCtx;

static bool tok_is(const Token *t, const char *s) {
    return t && t->text && strcmp(t->text, s) == 0;
}

static bool tok_is_ident_or_kw(const Token *t) {
    return t && (t->type == TOK_IDENT || t->type == TOK_KEYWORD);
}

static const char *get_snippet(char **lines, size_t line_count, int line) {
    if (!lines || line <= 0 || (size_t)line > line_count) return "";
    return lines[line - 1];
}

static size_t find_matching_paren(const Token *toks, size_t count, size_t open_idx) {
    if (open_idx >= count || !tok_is(&toks[open_idx], "(")) return count;
    int depth = 1;
    for (size_t i = open_idx + 1; i < count; i++) {
        if (tok_is(&toks[i], "(")) depth++;
        else if (tok_is(&toks[i], ")")) {
            depth--;
            if (depth == 0) return i;
        }
    }
    return count;
}

static size_t split_call_args(const Token *toks,
                              size_t open_paren,
                              size_t close_paren,
                              size_t arg_starts[MAX_CALL_ARGS],
                              size_t arg_ends[MAX_CALL_ARGS]) {
    if (open_paren + 1 >= close_paren) return 0;
    size_t argc = 0;
    size_t cur_start = open_paren + 1;
    int paren = 0;
    int bracket = 0;
    int brace = 0;

    for (size_t i = open_paren + 1; i < close_paren; i++) {
        if (tok_is(&toks[i], "(")) paren++;
        else if (tok_is(&toks[i], ")")) paren--;
        else if (tok_is(&toks[i], "[")) bracket++;
        else if (tok_is(&toks[i], "]")) bracket--;
        else if (tok_is(&toks[i], "{")) brace++;
        else if (tok_is(&toks[i], "}")) brace--;
        else if (tok_is(&toks[i], ",") && paren == 0 && bracket == 0 && brace == 0) {
            if (argc < MAX_CALL_ARGS) {
                arg_starts[argc] = cur_start;
                arg_ends[argc] = i;
                argc++;
            }
            cur_start = i + 1;
        }
    }
    if (argc < MAX_CALL_ARGS) {
        arg_starts[argc] = cur_start;
        arg_ends[argc] = close_paren;
        argc++;
    }
    return argc;
}

static bool is_string_literal_range(const Token *toks, size_t start, size_t end) {
    if (start >= end) return false;
    for (size_t i = start; i < end; i++) {
        if (toks[i].type != TOK_STRING) return false;
    }
    return true;
}

static bool parse_int_literal(const char *s, long *out_val) {
    if (!s || !isdigit((unsigned char)s[0])) return false;
    char *endp = NULL;
    long v = strtol(s, &endp, 0);
    if (endp == s) return false;
    while (*endp == 'u' || *endp == 'U' || *endp == 'l' || *endp == 'L') endp++;
    if (*endp != '\0') return false;
    *out_val = v;
    return true;
}

static bool format_has_unbounded_s(const char *lit) {
    if (!lit || lit[0] != '"') return false;
    size_t len = strlen(lit);
    for (size_t i = 1; i + 1 < len; i++) {
        if (lit[i] == '\\' && i + 2 < len) {
            i++;
            continue;
        }
        if (lit[i] != '%') continue;
        i++;
        if (i < len && lit[i] == '%') continue; /* %% */

        bool suppressed = false;
        bool has_width = false;
        if (i < len && lit[i] == '*') {
            suppressed = true;
            i++;
        }
        while (i < len && isdigit((unsigned char)lit[i])) {
            has_width = true;
            i++;
        }
        /* Skip length modifiers */
        while (i < len && (lit[i] == 'h' || lit[i] == 'l' || lit[i] == 'j' ||
                           lit[i] == 'z' || lit[i] == 't' || lit[i] == 'L')) {
            i++;
        }
        if (i < len && (lit[i] == 's' || lit[i] == '[')) {
            if (!suppressed && !has_width) {
                return true;
            }
        }
    }
    return false;
}

static VarInfo *find_var(FuncCtx *ctx, const char *name) {
    if (!ctx || !name) return NULL;
    for (size_t i = ctx->var_count; i > 0; i--) {
        if (strcmp(ctx->vars[i - 1].name, name) == 0) {
            return &ctx->vars[i - 1];
        }
    }
    return NULL;
}

static VarInfo *add_var(FuncCtx *ctx, const char *name, int depth, int line) {
    if (!ctx || !name || !name[0]) return NULL;
    /* Update existing in same scope or add new */
    for (size_t i = ctx->var_count; i > 0; i--) {
        VarInfo *v = &ctx->vars[i - 1];
        if (strcmp(v->name, name) == 0 && v->decl_depth == depth) {
            return v;
        }
    }
    if (ctx->var_count >= MAX_VARS) return NULL;
    VarInfo *v = &ctx->vars[ctx->var_count++];
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "%s", name);
    v->decl_depth = depth;
    v->decl_line = line;
    v->array_size = -1;
    return v;
}

static void pop_scope_vars(FuncCtx *ctx,
                           int closing_depth,
                           const char *rel_path,
                           char **lines,
                           size_t line_count,
                           FindingList *findings) {
    if (!ctx) return;
    while (ctx->var_count > 0) {
        VarInfo *v = &ctx->vars[ctx->var_count - 1];
        if (v->decl_depth < closing_depth) break;

        if (!v->leak_reported &&
            (v->alloc_state == ALLOC_MALLOC ||
             v->alloc_state == ALLOC_NEW ||
             v->alloc_state == ALLOC_NEW_ARRAY)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "Variable '%s' allocated on line %d goes out of scope without being freed or returned.",
                     v->name, v->alloc_line);
            finding_list_add(findings, rel_path, v->alloc_line, v->alloc_col,
                             SEV_HIGH, "BH-MEM-001", "CWE-401",
                             "Potential memory leak", msg,
                             get_snippet(lines, line_count, v->alloc_line));
            v->leak_reported = true;
        }
        ctx->var_count--;
    }

    /* Reset null_check_guard_depth when exiting the guard block */
    for (size_t i = 0; i < ctx->var_count; i++) {
        VarInfo *v = &ctx->vars[i];
        if (v->null_check_guard_depth == closing_depth) {
            v->null_check_guard_depth = 0;
        }
        /* If variable was freed inside a nested early-exit branch, clear FREED state when exiting */
        if (v->alloc_state == ALLOC_FREED && v->free_depth == closing_depth && v->freed_in_early_exit) {
            v->alloc_state = ALLOC_NONE;
            v->freed_in_early_exit = false;
        }
    }
}

static bool is_type_keyword(const Token *t) {
    if (!t || t->type != TOK_KEYWORD) return false;
    const char *kw = t->text;
    return strcmp(kw, "void") == 0 || strcmp(kw, "char") == 0 ||
           strcmp(kw, "short") == 0 || strcmp(kw, "int") == 0 ||
           strcmp(kw, "long") == 0 || strcmp(kw, "float") == 0 ||
           strcmp(kw, "double") == 0 || strcmp(kw, "signed") == 0 ||
           strcmp(kw, "unsigned") == 0 || strcmp(kw, "const") == 0 ||
           strcmp(kw, "volatile") == 0 || strcmp(kw, "static") == 0 ||
           strcmp(kw, "register") == 0 || strcmp(kw, "struct") == 0 ||
           strcmp(kw, "union") == 0 || strcmp(kw, "enum") == 0 ||
           strcmp(kw, "bool") == 0 || strcmp(kw, "_Bool") == 0 ||
           strcmp(kw, "size_t") == 0 || strcmp(kw, "ssize_t") == 0 ||
           strcmp(kw, "int8_t") == 0 || strcmp(kw, "int16_t") == 0 ||
           strcmp(kw, "int32_t") == 0 || strcmp(kw, "int64_t") == 0 ||
           strcmp(kw, "uint8_t") == 0 || strcmp(kw, "uint16_t") == 0 ||
           strcmp(kw, "uint32_t") == 0 || strcmp(kw, "uint64_t") == 0 ||
           strcmp(kw, "auto") == 0;
}

static bool is_unsigned_type_kw(const char *kw) {
    return strcmp(kw, "unsigned") == 0 || strcmp(kw, "size_t") == 0 ||
           strcmp(kw, "uint8_t") == 0 || strcmp(kw, "uint16_t") == 0 ||
           strcmp(kw, "uint32_t") == 0 || strcmp(kw, "uint64_t") == 0;
}

static bool is_alloc_func(const char *name) {
    return strcmp(name, "malloc") == 0 ||
           strcmp(name, "calloc") == 0 ||
           strcmp(name, "realloc") == 0 ||
           strcmp(name, "strdup") == 0 ||
           strcmp(name, "strndup") == 0;
}

static bool is_control_kw(const char *s) {
    return strcmp(s, "if") == 0 || strcmp(s, "for") == 0 ||
           strcmp(s, "while") == 0 || strcmp(s, "switch") == 0 ||
           strcmp(s, "catch") == 0;
}

/* Check if `{` at brace_idx opens a function definition */
static bool looks_like_func_open(const Token *toks, size_t brace_idx, size_t *out_param_open) {
    if (brace_idx == 0) return false;
    size_t i = brace_idx - 1;

    /* Skip trailing qualifiers like const, noexcept, override, final, -> Type, : init(...) */
    int scan_guard = 0;
    while (i > 0 && scan_guard < 32) {
        if (tok_is(&toks[i], ")")) {
            /* Find matching '(' */
            int d = 1;
            size_t j = i;
            while (j > 0) {
                j--;
                if (tok_is(&toks[j], ")")) d++;
                else if (tok_is(&toks[j], "(")) {
                    d--;
                    if (d == 0) break;
                }
            }
            if (d == 0) {
                /* Check if preceded by control keyword or ':' (constructor init list) */
                if (j > 0 && is_control_kw(toks[j - 1].text)) return false;
                if (j > 0 && tok_is(&toks[j - 1], ":")) {
                    /* Constructor member initializer; continue scanning left */
                    i = j - 1;
                    scan_guard++;
                    continue;
                }
                if (j >= 2 && tok_is_ident_or_kw(&toks[j - 1]) &&
                    (tok_is(&toks[j - 2], ",") || tok_is(&toks[j - 2], ":"))) {
                    i = j - 2;
                    scan_guard++;
                    continue;
                }
                if (j > 0 && (toks[j - 1].type == TOK_IDENT || toks[j - 1].type == TOK_KEYWORD)) {
                    *out_param_open = j;
                    return true;
                }
            }
            return false;
        }
        if (tok_is(&toks[i], "const") || tok_is(&toks[i], "override") ||
            tok_is(&toks[i], "final") || tok_is(&toks[i], "noexcept") ||
            tok_is(&toks[i], "volatile")) {
            i--;
            scan_guard++;
            continue;
        }
        break;
    }
    return false;
}

static void extract_func_params(const Token *toks, size_t open_p, size_t close_p, FuncCtx *ctx, int depth) {
    /* Simple scan inside parameter list: find identifiers immediately before `,` or `)` or `[` */
    for (size_t i = open_p + 1; i < close_p; i++) {
        if (tok_is(&toks[i], ",") || i + 1 == close_p) {
            size_t end = tok_is(&toks[i], ",") ? i : close_p;
            if (end <= open_p + 1) continue;
            size_t p = end - 1;
            /* Skip array brackets e.g. char buf[] */
            while (p > open_p && tok_is(&toks[p], "]")) {
                while (p > open_p && !tok_is(&toks[p], "[")) p--;
                if (p > open_p) p--;
            }
            if (p > open_p && toks[p].type == TOK_IDENT) {
                bool has_star = false;
                bool is_uns = false;
                for (size_t k = open_p + 1; k < p; k++) {
                    if (tok_is(&toks[k], "*")) has_star = true;
                    if (is_unsigned_type_kw(toks[k].text)) is_uns = true;
                    if (tok_is(&toks[k], ",")) {
                        has_star = false;
                        is_uns = false;
                    }
                }
                VarInfo *v = add_var(ctx, toks[p].text, depth, toks[p].line);
                if (v) {
                    v->is_pointer = has_star;
                    v->is_unsigned = is_uns;
                    v->is_param = true;
                }
            }
        }
    }
}

static void check_unsafe_function_call(const Token *toks,
                                       size_t count,
                                       size_t fn_idx,
                                       size_t open_p,
                                       size_t close_p,
                                       const char *rel_path,
                                       char **lines,
                                       size_t line_count,
                                       FuncCtx *ctx,
                                       FindingList *findings) {
    (void)count;
    const char *fn = toks[fn_idx].text;
    int line = toks[fn_idx].line;
    int col = toks[fn_idx].col;
    const char *snip = get_snippet(lines, line_count, line);

    size_t arg_starts[MAX_CALL_ARGS];
    size_t arg_ends[MAX_CALL_ARGS];
    size_t argc = split_call_args(toks, open_p, close_p, arg_starts, arg_ends);

    /* Ignore member access calls like obj.strcpy(...) or obj->free(...) for C stdlib checks */
    bool is_member_call = fn_idx > 0 && (tok_is(&toks[fn_idx - 1], ".") || tok_is(&toks[fn_idx - 1], "->"));
    if (is_member_call) return;

    if (strcmp(fn, "gets") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                         "BH-SEC-001", "CWE-242",
                         "Use of gets() (guaranteed buffer overflow)",
                         "gets() does not check buffer bounds and was removed from C11. Use fgets() instead.",
                         snip);
    } else if (strcmp(fn, "strcpy") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                         "BH-SEC-002", "CWE-120",
                         "Unsafe unbounded string copy: strcpy()",
                         "strcpy() does not verify destination buffer size and can cause buffer overflow. Use snprintf() or strlcpy()/bounded copy.",
                         snip);
    } else if (strcmp(fn, "strcat") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                         "BH-SEC-002", "CWE-120",
                         "Unsafe unbounded string concatenation: strcat()",
                         "strcat() does not verify destination buffer capacity. Use snprintf() or bounded concatenation.",
                         snip);
    } else if (strcmp(fn, "sprintf") == 0 || strcmp(fn, "vsprintf") == 0) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "%s() writes without a buffer size limit and can overflow the destination. Use %s() instead.",
                 fn, strcmp(fn, "sprintf") == 0 ? "snprintf" : "vsnprintf");
        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                         "BH-SEC-003", "CWE-120",
                         "Unbounded formatted string write", msg, snip);
    } else if (strcmp(fn, "strncat") == 0 && argc >= 3) {
        /* Detect strncat(dst, src, sizeof(dst)) mistake */
        size_t s0 = arg_starts[0], e0 = arg_ends[0];
        size_t s2 = arg_starts[2], e2 = arg_ends[2];
        if (e0 - s0 == 1 && e2 - s2 >= 4 &&
            tok_is(&toks[s2], "sizeof") && tok_is(&toks[s2 + 1], "(") &&
            tok_is(&toks[s2 + 2], toks[s0].text) && tok_is(&toks[s2 + 3], ")")) {
            finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                             "BH-BUF-002", "CWE-120",
                             "Incorrect size argument in strncat()",
                             "Passing sizeof(dst) to strncat() does not account for existing string length or NUL terminator and can overflow.",
                             snip);
        }
    } else if ((strcmp(fn, "scanf") == 0 || strcmp(fn, "sscanf") == 0 ||
                strcmp(fn, "fscanf") == 0 || strcmp(fn, "vscanf") == 0 ||
                strcmp(fn, "vsscanf") == 0 || strcmp(fn, "vfscanf") == 0)) {
        size_t fmt_idx = (strcmp(fn, "scanf") == 0 || strcmp(fn, "vscanf") == 0) ? 0 : 1;
        if (argc > fmt_idx && arg_ends[fmt_idx] - arg_starts[fmt_idx] == 1 &&
            toks[arg_starts[fmt_idx]].type == TOK_STRING) {
            if (format_has_unbounded_s(toks[arg_starts[fmt_idx]].text)) {
                finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                 "BH-SEC-004", "CWE-120",
                                 "Unbounded %s/%[...] specifier in scanf family",
                                 "scanf-family format string uses %s or %[...] without a maximum field width, allowing buffer overflow.",
                                 snip);
            }
        }
    } else if (strcmp(fn, "system") == 0 || strcmp(fn, "popen") == 0) {
        bool is_lit = (argc >= 1 && is_string_literal_range(toks, arg_starts[0], arg_ends[0]));
        finding_list_add(findings, rel_path, line, col,
                         is_lit ? SEV_MEDIUM : SEV_HIGH,
                         "BH-SEC-005", "CWE-78",
                         is_lit ? "Shell command execution via system()/popen()"
                                : "Potential command injection via non-literal system()/popen()",
                         is_lit ? "Invoking a shell increases attack surface (PATH/environment). Prefer execve/posix_spawn."
                                : "Passing a variable/constructed string to system()/popen() risks OS command injection. Use execvp/posix_spawn without a shell.",
                         snip);
    } else if (strcmp(fn, "mktemp") == 0 || strcmp(fn, "tmpnam") == 0 || strcmp(fn, "tempnam") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                         "BH-SEC-006", "CWE-377",
                         "Insecure temporary file function",
                         "mktemp/tmpnam/tempnam have a race condition (TOCTOU) between name generation and file creation. Use mkstemp().",
                         snip);
    } else if (strcmp(fn, "strtok") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_LOW,
                         "BH-SEC-007", "CWE-362",
                         "Non-reentrant function strtok()",
                         "strtok() uses global static state and is not thread-safe. Prefer strtok_r().",
                         snip);
    } else if (strcmp(fn, "atoi") == 0 || strcmp(fn, "atol") == 0 || strcmp(fn, "atof") == 0) {
        finding_list_add(findings, rel_path, line, col, SEV_LOW,
                         "BH-INT-003", "CWE-190",
                         "Unchecked string-to-number conversion",
                         "atoi/atol/atof cannot distinguish '0' from parse errors and invoke undefined behavior on overflow. Prefer strtol/strtod.",
                         snip);
    }

    /* Format string vulnerability checks (CWE-134) */
    int fmt_arg = -1;
    if (strcmp(fn, "printf") == 0 || strcmp(fn, "vprintf") == 0) fmt_arg = 0;
    else if (strcmp(fn, "fprintf") == 0 || strcmp(fn, "dprintf") == 0 ||
             strcmp(fn, "sprintf") == 0 || strcmp(fn, "syslog") == 0) fmt_arg = 1;
    else if (strcmp(fn, "snprintf") == 0 || strcmp(fn, "vsnprintf") == 0) fmt_arg = 2;

    if (fmt_arg >= 0 && argc > (size_t)fmt_arg) {
        size_t fs = arg_starts[fmt_arg], fe = arg_ends[fmt_arg];
        if (!is_string_literal_range(toks, fs, fe)) {
            /* Exclude simple ternary of two string literals e.g. cond ? "a" : "b" */
            bool is_ternary_lits = false;
            for (size_t k = fs; k < fe; k++) {
                if (tok_is(&toks[k], "?") && k + 2 < fe &&
                    toks[k + 1].type == TOK_STRING && tok_is(&toks[k + 2], ":") &&
                    k + 3 < fe && toks[k + 3].type == TOK_STRING) {
                    is_ternary_lits = true;
                }
            }
            if (!is_ternary_lits) {
                finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                                 "BH-SEC-010", "CWE-134",
                                 "Potential format string vulnerability",
                                 "Format argument is not a string literal; attacker-controlled input can read/write arbitrary memory. Pass \"%s\" as format.",
                                 snip);
            }
        }
    }

    /* sizeof(pointer) check in malloc/calloc/memset/memcpy/memmove/snprintf */
    if ((strcmp(fn, "malloc") == 0 && argc == 1) ||
        (strcmp(fn, "calloc") == 0 && argc == 2) ||
        ((strcmp(fn, "memset") == 0 || strcmp(fn, "memcpy") == 0 ||
          strcmp(fn, "memmove") == 0) && argc >= 3) ||
        (strcmp(fn, "snprintf") == 0 && argc >= 2)) {
        size_t sz_idx = 0;
        if (strcmp(fn, "calloc") == 0 || strcmp(fn, "snprintf") == 0) sz_idx = 1;
        else if (strcmp(fn, "memset") == 0 || strcmp(fn, "memcpy") == 0 || strcmp(fn, "memmove") == 0) sz_idx = 2;

        size_t ss = arg_starts[sz_idx], se = arg_ends[sz_idx];
        for (size_t k = ss; k + 3 < se; k++) {
            if (tok_is(&toks[k], "sizeof") && tok_is(&toks[k + 1], "(") &&
                toks[k + 2].type == TOK_IDENT && tok_is(&toks[k + 3], ")")) {
                VarInfo *v = find_var(ctx, toks[k + 2].text);
                if (v && v->is_pointer && !v->is_array) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "sizeof(%s) evaluates to pointer size (%zu bytes on 64-bit), not the pointed-to object or buffer size.",
                             v->name, sizeof(void *));
                    finding_list_add(findings, rel_path, toks[k].line, toks[k].col,
                                     SEV_HIGH, "BH-MEM-007", "CWE-467",
                                     "sizeof() applied to pointer instead of buffer/object",
                                     msg, get_snippet(lines, line_count, toks[k].line));
                }
            }
        }
    }

    /* Integer overflow in malloc(a * b) where neither side is sizeof */
    if (strcmp(fn, "malloc") == 0 && argc == 1) {
        size_t ss = arg_starts[0], se = arg_ends[0];
        bool has_mul = false;
        bool has_sizeof = false;
        for (size_t k = ss; k < se; k++) {
            if (tok_is(&toks[k], "*")) has_mul = true;
            if (tok_is(&toks[k], "sizeof")) has_sizeof = true;
        }
        if (has_mul && !has_sizeof) {
            finding_list_add(findings, rel_path, line, col, SEV_MEDIUM,
                             "BH-INT-001", "CWE-190",
                             "Unchecked multiplication in malloc() size",
                             "Integer multiplication inside malloc() can wrap around and allocate a tiny buffer. Check for overflow or use calloc().",
                             snip);
        }
    }
}

/* Detect control condition bugs: if (a = b), if (...);, x & MASK == VAL, unsigned < 0 */
static void check_control_statement(const Token *toks,
                                    size_t count,
                                    size_t kw_idx,
                                    const char *rel_path,
                                    char **lines,
                                    size_t line_count,
                                    FuncCtx *ctx,
                                    FindingList *findings) {
    const char *kw = toks[kw_idx].text;
    if (kw_idx + 1 >= count || !tok_is(&toks[kw_idx + 1], "(")) return;

    size_t open_p = kw_idx + 1;
    size_t close_p = find_matching_paren(toks, count, open_p);
    if (close_p >= count) return;

    /* 1. Suspicious empty semicolon: if (...); / while (...); / for (...); */
    if (close_p + 1 < count && tok_is(&toks[close_p + 1], ";")) {
        bool is_do_while = false;
        if (strcmp(kw, "while") == 0) {
            /* Check if preceded by '}' of a do { ... } while (...) */
            if (kw_idx > 0 && tok_is(&toks[kw_idx - 1], "}")) {
                is_do_while = true;
            }
        }
        if (!is_do_while) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "Semicolon immediately after '%s (...)' creates an empty body; the following block executes unconditionally.",
                     kw);
            finding_list_add(findings, rel_path, toks[close_p + 1].line, toks[close_p + 1].col,
                             SEV_HIGH, "BH-LOG-002", "CWE-483",
                             "Suspicious empty statement after control condition",
                             msg, get_snippet(lines, line_count, toks[kw_idx].line));
        }
    }

    /* 2. Assignment in if/while condition without double parens: if (x = y) */
    if (strcmp(kw, "if") == 0 || strcmp(kw, "while") == 0) {
        int paren = 0;
        for (size_t i = open_p + 1; i < close_p; i++) {
            if (tok_is(&toks[i], "(")) paren++;
            else if (tok_is(&toks[i], ")")) paren--;
            else if (paren == 0 && tok_is(&toks[i], "=")) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_HIGH, "BH-LOG-001", "CWE-481",
                                 "Assignment in condition instead of comparison",
                                 "Single '=' used inside condition; did you mean '=='? Wrap in extra parentheses ((x = y)) if intentional.",
                                 get_snippet(lines, line_count, toks[i].line));
                break;
            }
        }
    }

    /* 3. Operator precedence trap: x & MASK == VAL (at same paren level) */
    {
        int paren = 0;
        bool seen_bitwise = false;
        size_t bw_idx = 0;
        bool seen_cmp = false;
        for (size_t i = open_p + 1; i < close_p; i++) {
            if (tok_is(&toks[i], "(")) paren++;
            else if (tok_is(&toks[i], ")")) paren--;
            else if (paren == 0) {
                if (tok_is(&toks[i], "&") || tok_is(&toks[i], "|")) {
                    /* Distinguish unary &x from binary x & y */
                    if (i > open_p + 1 &&
                        (toks[i - 1].type == TOK_IDENT || toks[i - 1].type == TOK_NUMBER ||
                         tok_is(&toks[i - 1], ")"))) {
                        seen_bitwise = true;
                        bw_idx = i;
                    }
                } else if (tok_is(&toks[i], "==") || tok_is(&toks[i], "!=")) {
                    seen_cmp = true;
                } else if (tok_is(&toks[i], "&&") || tok_is(&toks[i], "||") || tok_is(&toks[i], ";")) {
                    if (seen_bitwise && seen_cmp) {
                        finding_list_add(findings, rel_path, toks[bw_idx].line, toks[bw_idx].col,
                                         SEV_MEDIUM, "BH-LOG-004", "CWE-783",
                                         "Operator precedence bug: bitwise &/| with ==/!=",
                                         "== and != bind tighter than & and |. Parenthesize (x & MASK) == VAL.",
                                         get_snippet(lines, line_count, toks[bw_idx].line));
                    }
                    seen_bitwise = false;
                    seen_cmp = false;
                }
            }
        }
        if (seen_bitwise && seen_cmp) {
            finding_list_add(findings, rel_path, toks[bw_idx].line, toks[bw_idx].col,
                             SEV_MEDIUM, "BH-LOG-004", "CWE-783",
                             "Operator precedence bug: bitwise &/| with ==/!=",
                             "== and != bind tighter than & and |. Parenthesize (x & MASK) == VAL.",
                             get_snippet(lines, line_count, toks[bw_idx].line));
        }
    }

    /* 4. Unsigned variable < 0 or >= 0 */
    for (size_t i = open_p + 1; i + 2 < close_p; i++) {
        if (toks[i].type == TOK_IDENT &&
            (tok_is(&toks[i + 1], "<") || tok_is(&toks[i + 1], ">=")) &&
            tok_is(&toks[i + 2], "0")) {
            VarInfo *v = find_var(ctx, toks[i].text);
            if (v && v->is_unsigned) {
                bool is_lt = tok_is(&toks[i + 1], "<");
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_MEDIUM, "BH-INT-002", is_lt ? "CWE-570" : "CWE-571",
                                 is_lt ? "Unsigned comparison '< 0' is always false"
                                       : "Unsigned comparison '>= 0' is always true",
                                 "Variable has an unsigned type and can never be negative.",
                                 get_snippet(lines, line_count, toks[i].line));
            }
        }
    }

    /* 5. Mark null-checked pointers in if (!p), if (p == NULL), if (p != NULL), if (p) */
    if (strcmp(kw, "if") == 0) {
        size_t len = close_p - (open_p + 1);
        if (len == 2 && tok_is(&toks[open_p + 1], "!") && toks[open_p + 2].type == TOK_IDENT) {
            VarInfo *v = find_var(ctx, toks[open_p + 2].text);
            if (v && v->is_pointer) {
                v->null_checked = true;
            }
        } else if (len == 1 && toks[open_p + 1].type == TOK_IDENT) {
            VarInfo *v = find_var(ctx, toks[open_p + 1].text);
            if (v && v->is_pointer) {
                v->null_checked = true;
            }
        }
        for (size_t i = open_p + 1; i + 2 < close_p; i++) {
            if (toks[i].type == TOK_IDENT &&
                (tok_is(&toks[i + 1], "==") || tok_is(&toks[i + 1], "!=")) &&
                (tok_is(&toks[i + 2], "NULL") || tok_is(&toks[i + 2], "nullptr") || tok_is(&toks[i + 2], "0"))) {
                VarInfo *v = find_var(ctx, toks[i].text);
                if (v && v->is_pointer) v->null_checked = true;
            } else if ((tok_is(&toks[i], "NULL") || tok_is(&toks[i], "nullptr") || tok_is(&toks[i], "0")) &&
                       (tok_is(&toks[i + 1], "==") || tok_is(&toks[i + 1], "!=")) &&
                       toks[i + 2].type == TOK_IDENT) {
                VarInfo *v = find_var(ctx, toks[i + 2].text);
                if (v && v->is_pointer) v->null_checked = true;
            }
        }
    }
}

/* Check for off-by-one `for (...; i <= N; ...)` accessing `arr[i]` inside loop */
static void check_for_loop_bounds(const Token *toks,
                                  size_t count,
                                  size_t for_idx,
                                  const char *rel_path,
                                  char **lines,
                                  size_t line_count,
                                  FuncCtx *ctx,
                                  FindingList *findings) {
    if (for_idx + 1 >= count || !tok_is(&toks[for_idx + 1], "(")) return;
    size_t open_p = for_idx + 1;
    size_t close_p = find_matching_paren(toks, count, open_p);
    if (close_p >= count) return;

    /* Find middle clause between first `;` and second `;` */
    size_t semi1 = 0, semi2 = 0;
    for (size_t i = open_p + 1; i < close_p; i++) {
        if (tok_is(&toks[i], ";")) {
            if (!semi1) semi1 = i;
            else { semi2 = i; break; }
        }
    }
    if (!semi1 || !semi2) return;

    const char *idx_var = NULL;
    long bound = -1;
    for (size_t i = semi1 + 1; i + 2 < semi2; i++) {
        if (toks[i].type == TOK_IDENT && tok_is(&toks[i + 1], "<=") &&
            parse_int_literal(toks[i + 2].text, &bound) && bound > 0) {
            idx_var = toks[i].text;
            break;
        }
    }
    if (!idx_var || bound <= 0) return;

    /* Determine loop body range */
    size_t body_start = close_p + 1;
    size_t body_end = body_start;
    if (body_start < count && tok_is(&toks[body_start], "{")) {
        int d = 1;
        body_end = body_start + 1;
        while (body_end < count && d > 0) {
            if (tok_is(&toks[body_end], "{")) d++;
            else if (tok_is(&toks[body_end], "}")) d--;
            body_end++;
        }
    } else {
        while (body_end < count && !tok_is(&toks[body_end], ";")) body_end++;
    }

    for (size_t i = body_start; i + 3 < body_end; i++) {
        if (toks[i].type == TOK_IDENT &&
            tok_is(&toks[i + 1], "[") &&
            tok_is(&toks[i + 2], idx_var) &&
            tok_is(&toks[i + 3], "]")) {
            VarInfo *arr = find_var(ctx, toks[i].text);
            if (arr && arr->is_array && arr->array_size == bound) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Loop condition '%s <= %ld' reaches index %ld on array '%s[%ld]' (valid indices 0..%ld).",
                         idx_var, bound, bound, arr->name, arr->array_size, arr->array_size - 1);
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_HIGH, "BH-BUF-001", "CWE-193",
                                 "Off-by-one array out-of-bounds access",
                                 msg, get_snippet(lines, line_count, toks[i].line));
                break;
            }
        }
    }
}

/* Check if statement starting at i is a local variable declaration */
static size_t try_parse_local_decl(const Token *toks,
                                   size_t count,
                                   size_t i,
                                   int depth,
                                   FuncCtx *ctx) {
    /* Must start with a type keyword, or `struct/union/enum Name`, or `Type *var` */
    bool starts_with_type = is_type_keyword(&toks[i]);
    if (!starts_with_type) {
        /* Also handle custom typedef/struct types like `MyType *p = ...;` or `Node *n;` */
        if (toks[i].type == TOK_IDENT && i + 2 < count &&
            tok_is(&toks[i + 1], "*") && toks[i + 2].type == TOK_IDENT &&
            !tok_is(&toks[i + 2], "NULL")) {
            /* Exclude multiplication `a * b` by checking previous token */
            if (i > 0 && (tok_is(&toks[i - 1], "{") || tok_is(&toks[i - 1], ";") ||
                          tok_is(&toks[i - 1], "}") || toks[i - 1].type == TOK_PREPROC)) {
                starts_with_type = true;
            }
        }
    }
    if (!starts_with_type) return i;

    bool is_static = false;
    bool is_unsigned = false;
    size_t k = i;
    while (k < count && (is_type_keyword(&toks[k]) ||
                         (tok_is(&toks[k], "struct") || tok_is(&toks[k], "enum") || tok_is(&toks[k], "union")))) {
        if (tok_is(&toks[k], "static")) is_static = true;
        if (is_unsigned_type_kw(toks[k].text)) is_unsigned = true;
        if ((tok_is(&toks[k], "struct") || tok_is(&toks[k], "enum") || tok_is(&toks[k], "union")) &&
            k + 1 < count && toks[k + 1].type == TOK_IDENT) {
            k += 2;
        } else {
            k++;
        }
    }
    if (!is_type_keyword(&toks[i]) && toks[i].type == TOK_IDENT) {
        k = i + 1;
    }

    /* Parse declarators until `;` at top level */
    while (k < count && !tok_is(&toks[k], ";")) {
        bool is_ptr = false;
        while (k < count && (tok_is(&toks[k], "*") || tok_is(&toks[k], "const") ||
                             tok_is(&toks[k], "restrict") || tok_is(&toks[k], "volatile"))) {
            if (tok_is(&toks[k], "*")) is_ptr = true;
            k++;
        }
        if (k < count && toks[k].type == TOK_IDENT) {
            const char *vname = toks[k].text;
            int vline = toks[k].line;
            size_t vtok_idx = k;
            k++;

            /* Skip function pointer / function prototype declarations */
            if (k < count && tok_is(&toks[k], "(")) {
                break;
            }

            VarInfo *v = add_var(ctx, vname, depth, vline);
            if (v) {
                v->decl_tok_idx = vtok_idx;
                v->is_pointer = is_ptr;
                v->is_static = is_static;
                v->is_unsigned = is_unsigned;
                if (k + 2 < count && tok_is(&toks[k], "[")) {
                    v->is_array = true;
                    long arr_sz = -1;
                    if (parse_int_literal(toks[k + 1].text, &arr_sz) && tok_is(&toks[k + 2], "]")) {
                        v->array_size = arr_sz;
                    }
                }
            }

            /* Skip initializer/array bounds up to `,` or `;`, respecting (), [], {} */
            int p_d = 0, b_d = 0, c_d = 0;
            while (k < count) {
                if (tok_is(&toks[k], "(")) p_d++;
                else if (tok_is(&toks[k], ")") && p_d > 0) p_d--;
                else if (tok_is(&toks[k], "[")) b_d++;
                else if (tok_is(&toks[k], "]") && b_d > 0) b_d--;
                else if (tok_is(&toks[k], "{")) c_d++;
                else if (tok_is(&toks[k], "}") && c_d > 0) c_d--;
                else if (p_d == 0 && b_d == 0 && c_d == 0 &&
                         (tok_is(&toks[k], ",") || tok_is(&toks[k], ";"))) {
                    break;
                }
                k++;
            }
            if (k < count && tok_is(&toks[k], ",")) {
                k++;
                continue;
            }
            break;
        } else {
            break;
        }
    }
    return i;
}

int analyze_file(const char *abs_path,
                 const char *rel_path,
                 FindingList *findings) {
    TokenList tlist;
    char **lines = NULL;
    size_t line_count = 0;

    if (tokenize_file(abs_path, &tlist, &lines, &line_count) != 0) {
        return -1;
    }

    findings->files_scanned++;
    findings->lines_scanned += line_count;

    const Token *toks = tlist.items;
    size_t count = tlist.count;
    bool cpp = is_cpp_file(rel_path);

    FuncCtx ctx;
    memset(&ctx, 0, sizeof(ctx));

    int depth = 0;
    int null_guard_active_at_depth[MAX_DEPTH];
    char null_guard_var[MAX_DEPTH][64];
    memset(null_guard_active_at_depth, 0, sizeof(null_guard_active_at_depth));
    memset(null_guard_var, 0, sizeof(null_guard_var));

    bool unreachable_after_jump = false;
    bool pending_jump_stmt = false;
    int unreachable_depth = -1;

    for (size_t i = 0; i < count && toks[i].type != TOK_EOF; i++) {
        /* Activate unreachable_after_jump only after finishing the jump statement's ';' */
        if (pending_jump_stmt) {
            if (tok_is(&toks[i], ";")) {
                pending_jump_stmt = false;
                unreachable_after_jump = true;
            }
        } else if (unreachable_after_jump) {
            if (depth < unreachable_depth ||
                tok_is(&toks[i], "}") ||
                tok_is(&toks[i], "case") ||
                tok_is(&toks[i], "default") ||
                toks[i].type == TOK_PREPROC ||
                (i + 1 < count && tok_is(&toks[i + 1], ":") && toks[i].type == TOK_IDENT)) {
                unreachable_after_jump = false;
            } else if (!tok_is(&toks[i], ";")) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_LOW, "BH-LOG-005", "CWE-561",
                                 "Unreachable code",
                                 "Statement follows an unconditional return/break/continue/goto and will never execute.",
                                 get_snippet(lines, line_count, toks[i].line));
                unreachable_after_jump = false;
            }
        }

        if (toks[i].type == TOK_PREPROC) {
            continue;
        }

        /* Handle `{` and `}` */
        if (tok_is(&toks[i], "{")) {
            size_t param_open = 0;
            if (!ctx.in_func && looks_like_func_open(toks, i, &param_open)) {
                memset(&ctx, 0, sizeof(ctx));
                ctx.in_func = true;
                ctx.func_depth = depth + 1;
                size_t param_close = find_matching_paren(toks, count, param_open);
                if (param_close < count) {
                    extract_func_params(toks, param_open, param_close, &ctx, ctx.func_depth);
                }
            }
            depth++;
            continue;
        }

        if (tok_is(&toks[i], "}")) {
            if (ctx.in_func) {
                pop_scope_vars(&ctx, depth, rel_path, lines, line_count, findings);
                if (depth == ctx.func_depth) {
                    memset(&ctx, 0, sizeof(ctx));
                }
            }
            if (depth > 0 && depth < MAX_DEPTH) {
                null_guard_active_at_depth[depth] = 0;
                null_guard_var[depth][0] = '\0';
            }
            if (depth > 0) depth--;
            continue;
        }

        /* Division / modulo by literal 0 */
        if ((tok_is(&toks[i], "/") || tok_is(&toks[i], "%") ||
             tok_is(&toks[i], "/=") || tok_is(&toks[i], "%=")) &&
            i + 1 < count && tok_is(&toks[i + 1], "0")) {
            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                             SEV_CRITICAL, "BH-INT-004", "CWE-369",
                             "Division or modulo by zero",
                             "Dividing or taking modulo by literal 0 causes undefined behavior / crash.",
                             get_snippet(lines, line_count, toks[i].line));
        }

        if (!ctx.in_func) continue;

        /* Control statements */
        if (toks[i].type == TOK_KEYWORD && is_control_kw(toks[i].text)) {
            check_control_statement(toks, count, i, rel_path, lines, line_count, &ctx, findings);

            /* Record if this is `if (!p)` or `if (p == NULL)` guarding a single branch */
            if (tok_is(&toks[i], "if") && i + 1 < count && tok_is(&toks[i + 1], "(")) {
                size_t op = i + 1;
                size_t cp = find_matching_paren(toks, count, op);
                if (cp < count && depth + 1 < MAX_DEPTH) {
                    const char *gvar = NULL;
                    if (cp - op == 3 && tok_is(&toks[op + 1], "!") && toks[op + 2].type == TOK_IDENT) {
                        gvar = toks[op + 2].text;
                    } else if (cp - op == 4 && toks[op + 1].type == TOK_IDENT &&
                               tok_is(&toks[op + 2], "==") &&
                               (tok_is(&toks[op + 3], "NULL") || tok_is(&toks[op + 3], "nullptr") || tok_is(&toks[op + 3], "0"))) {
                        gvar = toks[op + 1].text;
                    }
                    if (gvar) {
                        VarInfo *gv = find_var(&ctx, gvar);
                        if (gv) {
                            gv->null_check_guard_depth = depth + 1;
                            null_guard_active_at_depth[depth + 1] = 1;
                            snprintf(null_guard_var[depth + 1], 64, "%s", gvar);
                        }
                    }
                }
            }

            if (tok_is(&toks[i], "for")) {
                check_for_loop_bounds(toks, count, i, rel_path, lines, line_count, &ctx, findings);
            }
            continue;
        }

        /* Try parsing local variable declaration */
        if (i == 0 || tok_is(&toks[i - 1], "{") || tok_is(&toks[i - 1], ";") ||
            tok_is(&toks[i - 1], "}") || toks[i - 1].type == TOK_PREPROC) {
            size_t next_i = try_parse_local_decl(toks, count, i, depth, &ctx);
            if (next_i > i) {
                i = next_i;
            }
        }

        /* Check `return` statement */
        if (tok_is(&toks[i], "return")) {
            /* 1. Returning address of local variable or local array */
            if (i + 2 < count && tok_is(&toks[i + 1], "&") && toks[i + 2].type == TOK_IDENT) {
                VarInfo *v = find_var(&ctx, toks[i + 2].text);
                if (v && !v->is_static && !v->is_param) {
                    finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                     SEV_CRITICAL, "BH-MEM-006", "CWE-562",
                                     "Returning pointer to local stack variable",
                                     "Returning the address of a non-static local variable results in a dangling pointer.",
                                     get_snippet(lines, line_count, toks[i].line));
                }
            } else if (i + 2 < count && toks[i + 1].type == TOK_IDENT && tok_is(&toks[i + 2], ";")) {
                VarInfo *v = find_var(&ctx, toks[i + 1].text);
                if (v) {
                    if (v->is_array && !v->is_static) {
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_CRITICAL, "BH-MEM-006", "CWE-562",
                                         "Returning pointer to local stack array",
                                         "Local array decays to a dangling pointer after function return.",
                                         get_snippet(lines, line_count, toks[i].line));
                    } else if (v->alloc_state == ALLOC_MALLOC ||
                               v->alloc_state == ALLOC_NEW ||
                               v->alloc_state == ALLOC_NEW_ARRAY) {
                        v->alloc_state = ALLOC_ESCAPED;
                    }
                }
            }

            /* Mark any variable in `return expr` as escaped */
            size_t r = i + 1;
            while (r < count && !tok_is(&toks[r], ";")) {
                if (toks[r].type == TOK_IDENT) {
                    VarInfo *v = find_var(&ctx, toks[r].text);
                    if (v && (v->alloc_state == ALLOC_MALLOC ||
                              v->alloc_state == ALLOC_NEW ||
                              v->alloc_state == ALLOC_NEW_ARRAY)) {
                        v->alloc_state = ALLOC_ESCAPED;
                    }
                }
                r++;
            }

            /* Check for leaked allocations on early return (unless inside that var's NULL guard!) */
            for (size_t vi = 0; vi < ctx.var_count; vi++) {
                VarInfo *v = &ctx.vars[vi];
                if ((v->alloc_state == ALLOC_MALLOC ||
                     v->alloc_state == ALLOC_NEW ||
                     v->alloc_state == ALLOC_NEW_ARRAY) &&
                    !v->leak_reported &&
                    v->null_check_guard_depth == 0) {
                    /* Only flag if not guarded by an inline `if (!p) return;` on same line/previous */
                    bool inline_null_guard = false;
                    for (size_t b = i; b > 0 && i - b <= 8; b--) {
                        if (tok_is(&toks[b], "if") && toks[b].line == toks[i].line) {
                            for (size_t k = b; k < i; k++) {
                                if (tok_is(&toks[k], v->name)) {
                                    inline_null_guard = true;
                                    break;
                                }
                            }
                            break;
                        }
                    }
                    if (!inline_null_guard) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "Early return on line %d may leak '%s' allocated on line %d.",
                                 toks[i].line, v->name, v->alloc_line);
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_HIGH, "BH-MEM-001", "CWE-401",
                                         "Potential memory leak on return path",
                                         msg, get_snippet(lines, line_count, toks[i].line));
                        v->leak_reported = true;
                    }
                }
            }

            /* Check if preceded by inline `if (...)` / `else` without `{` */
            bool is_inline_branch = false;
            if (i > 0 && tok_is(&toks[i - 1], ")")) {
                is_inline_branch = true;
            } else if (i > 0 && tok_is(&toks[i - 1], "else")) {
                is_inline_branch = true;
            }
            if (!is_inline_branch) {
                pending_jump_stmt = true;
                unreachable_depth = depth;
            }
            continue;
        }

        if (tok_is(&toks[i], "break") || tok_is(&toks[i], "continue") || tok_is(&toks[i], "goto")) {
            bool is_inline_branch = false;
            if (i > 0 && (tok_is(&toks[i - 1], ")") || tok_is(&toks[i - 1], "else"))) {
                is_inline_branch = true;
            }
            if (!is_inline_branch) {
                pending_jump_stmt = true;
                unreachable_depth = depth;
            }
            continue;
        }

        /* Function calls: unsafe funcs, free(), realloc(), escape via &p */
        if (toks[i].type == TOK_IDENT && i + 1 < count && tok_is(&toks[i + 1], "(")) {
            size_t open_p = i + 1;
            size_t close_p = find_matching_paren(toks, count, open_p);
            if (close_p < count) {
                check_unsafe_function_call(toks, count, i, open_p, close_p,
                                           rel_path, lines, line_count, &ctx, findings);

                /* Check free(p) */
                if (tok_is(&toks[i], "free") && close_p == open_p + 2 &&
                    toks[open_p + 1].type == TOK_IDENT) {
                    VarInfo *v = find_var(&ctx, toks[open_p + 1].text);
                    if (v) {
                        if (v->alloc_state == ALLOC_FREED) {
                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                     "Pointer '%s' was already freed on line %d and is freed again here without reassignment/NULLing.",
                                     v->name, v->free_line);
                            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                             SEV_CRITICAL, "BH-MEM-003", "CWE-415",
                                             "Potential double free",
                                             msg, get_snippet(lines, line_count, toks[i].line));
                        } else {
                            if (cpp && (v->alloc_state == ALLOC_NEW || v->alloc_state == ALLOC_NEW_ARRAY)) {
                                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                                 SEV_HIGH, "BH-MEM-005", "CWE-762",
                                                 "Mismatched deallocation: free() on new-allocated memory",
                                                 "Memory allocated with C++ 'new'/'new[]' must be freed with 'delete'/'delete[]', not free().",
                                                 get_snippet(lines, line_count, toks[i].line));
                            }
                            v->alloc_state = ALLOC_FREED;
                            v->free_line = toks[i].line;
                            v->free_depth = depth;
                            /* Detect if followed shortly by return/exit/goto inside nested block */
                            v->freed_in_early_exit = false;
                            if (depth > ctx.func_depth) {
                                for (size_t k = close_p + 1; k < count && k < close_p + 12; k++) {
                                    if (tok_is(&toks[k], "}")) break;
                                    if (tok_is(&toks[k], "return") || tok_is(&toks[k], "goto") ||
                                        tok_is(&toks[k], "exit") || tok_is(&toks[k], "abort")) {
                                        v->freed_in_early_exit = true;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }

                /* Passing pointer to memcpy/strcpy/memset/sprintf before null check */
                if ((tok_is(&toks[i], "memcpy") || tok_is(&toks[i], "memmove") ||
                     tok_is(&toks[i], "memset") || tok_is(&toks[i], "strcpy") ||
                     tok_is(&toks[i], "strncpy") || tok_is(&toks[i], "sprintf") ||
                     tok_is(&toks[i], "snprintf")) && close_p > open_p + 1) {
                    if (toks[open_p + 1].type == TOK_IDENT &&
                        (tok_is(&toks[open_p + 2], ",") || tok_is(&toks[open_p + 2], ")"))) {
                        VarInfo *v = find_var(&ctx, toks[open_p + 1].text);
                        if (v && v->alloc_state == ALLOC_MALLOC && !v->null_checked && !v->null_deref_reported) {
                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                     "Pointer '%s' allocated on line %d is passed to %s() without checking for NULL.",
                                     v->name, v->alloc_line, toks[i].text);
                            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                             SEV_HIGH, "BH-NULL-001", "CWE-476",
                                             "Unchecked allocation passed to memory/string function",
                                             msg, get_snippet(lines, line_count, toks[i].line));
                            v->null_deref_reported = true;
                        }
                    }
                }

                /* Passing &ptr or ptr to a non-trivial storage function conservatively marks escape?
                   Only &ptr escape, or container/push/register/insert/append/set functions */
                size_t as[MAX_CALL_ARGS], ae[MAX_CALL_ARGS];
                size_t ac = split_call_args(toks, open_p, close_p, as, ae);
                for (size_t a = 0; a < ac; a++) {
                    if (ae[a] - as[a] == 2 && tok_is(&toks[as[a]], "&") && toks[as[a] + 1].type == TOK_IDENT) {
                        VarInfo *v = find_var(&ctx, toks[as[a] + 1].text);
                        if (v && (v->alloc_state == ALLOC_MALLOC ||
                                  v->alloc_state == ALLOC_NEW ||
                                  v->alloc_state == ALLOC_NEW_ARRAY)) {
                            v->alloc_state = ALLOC_ESCAPED;
                        }
                    }
                    if (ae[a] - as[a] == 1 && toks[as[a]].type == TOK_IDENT) {
                        VarInfo *v = find_var(&ctx, toks[as[a]].text);
                        if (v && v->alloc_state == ALLOC_FREED && !v->uaf_reported &&
                            !tok_is(&toks[i], "free") && !tok_is(&toks[i], "sizeof")) {
                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                     "Pointer '%s' freed on line %d is passed to '%s()' here.",
                                     v->name, v->free_line, toks[i].text);
                            finding_list_add(findings, rel_path, toks[as[a]].line, toks[as[a]].col,
                                             SEV_CRITICAL, "BH-MEM-004", "CWE-416",
                                             "Potential Use-After-Free",
                                             msg, get_snippet(lines, line_count, toks[as[a]].line));
                            v->uaf_reported = true;
                        }
                    }
                }
            }
        }

        /* C++ delete / delete[] */
        if (cpp && tok_is(&toks[i], "delete")) {
            bool is_arr_del = (i + 2 < count && tok_is(&toks[i + 1], "[") && tok_is(&toks[i + 2], "]"));
            size_t vid = is_arr_del ? i + 3 : i + 1;
            if (vid < count && toks[vid].type == TOK_IDENT) {
                VarInfo *v = find_var(&ctx, toks[vid].text);
                if (v) {
                    if (v->alloc_state == ALLOC_FREED) {
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_CRITICAL, "BH-MEM-003", "CWE-415",
                                         "Potential double delete",
                                         "Pointer was already deleted and is deleted again.",
                                         get_snippet(lines, line_count, toks[i].line));
                    } else {
                        if (v->alloc_state == ALLOC_MALLOC) {
                            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                             SEV_HIGH, "BH-MEM-005", "CWE-762",
                                             "Mismatched deallocation: delete on malloc-allocated memory",
                                             "Memory allocated with malloc/calloc/realloc must be freed with free(), not delete.",
                                             get_snippet(lines, line_count, toks[i].line));
                        } else if (v->alloc_state == ALLOC_NEW_ARRAY && !is_arr_del) {
                            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                             SEV_HIGH, "BH-MEM-005", "CWE-762",
                                             "Mismatched delete on new[] allocation",
                                             "Array allocated with new[] must be freed with delete[], not scalar delete.",
                                             get_snippet(lines, line_count, toks[i].line));
                        } else if (v->alloc_state == ALLOC_NEW && is_arr_del) {
                            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                             SEV_HIGH, "BH-MEM-005", "CWE-762",
                                             "Mismatched delete[] on scalar new allocation",
                                             "Scalar object allocated with new must be freed with delete, not delete[].",
                                             get_snippet(lines, line_count, toks[i].line));
                        }
                        v->alloc_state = ALLOC_FREED;
                        v->free_line = toks[i].line;
                        v->free_depth = depth;
                    }
                }
            }
        }

        /* Array element store escaping: `arr[...] = p;` */
        if (tok_is(&toks[i], "]") && i + 2 < count && tok_is(&toks[i + 1], "=")) {
            size_t rhs = i + 2;
            while (rhs < count && tok_is(&toks[rhs], "(")) {
                size_t cp = find_matching_paren(toks, count, rhs);
                if (cp < count && cp + 1 < count &&
                    (toks[cp + 1].type == TOK_IDENT || toks[cp + 1].type == TOK_KEYWORD)) {
                    rhs = cp + 1;
                } else {
                    break;
                }
            }
            if (rhs < count && toks[rhs].type == TOK_IDENT) {
                VarInfo *rv = find_var(&ctx, toks[rhs].text);
                if (rv && (rv->alloc_state == ALLOC_MALLOC ||
                           rv->alloc_state == ALLOC_NEW ||
                           rv->alloc_state == ALLOC_NEW_ARRAY)) {
                    rv->alloc_state = ALLOC_ESCAPED;
                }
            }
        }

        /* Pointer assignment: p = ... */
        if (toks[i].type == TOK_IDENT && i + 2 < count && tok_is(&toks[i + 1], "=")) {
            VarInfo *lhs = find_var(&ctx, toks[i].text);
            size_t rhs = i + 2;

            /* Skip cast `(type *)` on RHS */
            while (rhs < count && tok_is(&toks[rhs], "(")) {
                size_t cp = find_matching_paren(toks, count, rhs);
                if (cp < count && cp + 1 < count &&
                    (toks[cp + 1].type == TOK_IDENT || toks[cp + 1].type == TOK_KEYWORD)) {
                    rhs = cp + 1;
                } else {
                    break;
                }
            }

            /* Check field/deref assignment escaping: `*out = p;`, `obj->f = p;`, `arr[i] = p;`,
               making sure we don't confuse a declaration `char *p = ...` with `*p = ...` */
            bool is_decl_init = (lhs && i == lhs->decl_tok_idx);
            bool lhs_is_store = (!is_decl_init && i > 0 &&
                                 (tok_is(&toks[i - 1], "*") ||
                                  tok_is(&toks[i - 1], "->") ||
                                  tok_is(&toks[i - 1], ".") ||
                                  tok_is(&toks[i - 1], "]")));
            if (lhs_is_store && toks[rhs].type == TOK_IDENT) {
                VarInfo *rv = find_var(&ctx, toks[rhs].text);
                if (rv && (rv->alloc_state == ALLOC_MALLOC ||
                           rv->alloc_state == ALLOC_NEW ||
                           rv->alloc_state == ALLOC_NEW_ARRAY)) {
                    rv->alloc_state = ALLOC_ESCAPED;
                }
            } else if (lhs) {
                if (toks[rhs].type == TOK_IDENT && is_alloc_func(toks[rhs].text) &&
                    rhs + 1 < count && tok_is(&toks[rhs + 1], "(")) {
                    /* Check p = realloc(p, ...) self-assignment leak */
                    if (tok_is(&toks[rhs], "realloc") && rhs + 2 < count &&
                        tok_is(&toks[rhs + 2], lhs->name)) {
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_HIGH, "BH-MEM-002", "CWE-401",
                                         "Direct realloc() assignment leaks memory on failure",
                                         "Assigning realloc(p, ...) directly back to 'p' loses the original pointer if realloc() returns NULL. Use a temporary pointer.",
                                         get_snippet(lines, line_count, toks[i].line));
                    }
                    lhs->alloc_state = ALLOC_MALLOC;
                    lhs->alloc_line = toks[i].line;
                    lhs->alloc_col = toks[i].col;
                    lhs->null_checked = false;
                    lhs->null_deref_reported = false;
                    lhs->leak_reported = false;
                } else if (cpp && tok_is(&toks[rhs], "new")) {
                    /* Detect `new T[...]` vs `new T` */
                    bool is_arr_new = false;
                    for (size_t k = rhs + 1; k < count && !tok_is(&toks[k], ";") && !tok_is(&toks[k], "("); k++) {
                        if (tok_is(&toks[k], "[")) {
                            is_arr_new = true;
                            break;
                        }
                    }
                    lhs->alloc_state = is_arr_new ? ALLOC_NEW_ARRAY : ALLOC_NEW;
                    lhs->alloc_line = toks[i].line;
                    lhs->alloc_col = toks[i].col;
                    lhs->null_checked = true; /* standard C++ new throws on OOM */
                    lhs->leak_reported = false;
                } else if (tok_is(&toks[rhs], "NULL") || tok_is(&toks[rhs], "nullptr") || tok_is(&toks[rhs], "0")) {
                    lhs->alloc_state = ALLOC_NONE;
                    lhs->null_checked = false;
                } else if (toks[rhs].type == TOK_IDENT) {
                    /* Aliasing e.g. q = p; conservatively mark p escaped if assigned */
                    VarInfo *rv = find_var(&ctx, toks[rhs].text);
                    if (rv && (rv->alloc_state == ALLOC_MALLOC ||
                               rv->alloc_state == ALLOC_NEW ||
                               rv->alloc_state == ALLOC_NEW_ARRAY)) {
                        rv->alloc_state = ALLOC_ESCAPED;
                    }
                    lhs->alloc_state = ALLOC_NONE;
                }
            } else {
                /* LHS is global/external variable: if RHS is tracked alloc, mark escaped */
                if (toks[rhs].type == TOK_IDENT) {
                    VarInfo *rv = find_var(&ctx, toks[rhs].text);
                    if (rv && (rv->alloc_state == ALLOC_MALLOC ||
                               rv->alloc_state == ALLOC_NEW ||
                               rv->alloc_state == ALLOC_NEW_ARRAY)) {
                        rv->alloc_state = ALLOC_ESCAPED;
                    }
                }
            }
        }

        /* Dereferences: `*p`, `p->field`, `p[idx]` (skip declaration token itself!) */
        if (toks[i].type == TOK_IDENT) {
            VarInfo *v = find_var(&ctx, toks[i].text);
            if (v && i != v->decl_tok_idx) {
                bool is_unary_deref = (i > 0 && tok_is(&toks[i - 1], "*") &&
                                       (i < 2 || (!toks[i - 2].type ||
                                        (!tok_is_ident_or_kw(&toks[i - 2]) &&
                                         toks[i - 2].type != TOK_NUMBER &&
                                         !tok_is(&toks[i - 2], ")") &&
                                         !tok_is(&toks[i - 2], "*")))));
                bool is_arrow = (i + 1 < count && tok_is(&toks[i + 1], "->"));
                bool is_subscript = (i + 1 < count && tok_is(&toks[i + 1], "["));

                /* Check constant out-of-bounds array index */
                if (is_subscript && v->is_array && v->array_size > 0 && i + 3 < count) {
                    long idx_val = 0;
                    if (tok_is(&toks[i + 2], "-") && toks[i + 3].type == TOK_NUMBER) {
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_CRITICAL, "BH-BUF-003", "CWE-124",
                                         "Negative array index",
                                         "Indexing array with a negative constant causes buffer underflow.",
                                         get_snippet(lines, line_count, toks[i].line));
                    } else if (parse_int_literal(toks[i + 2].text, &idx_val) &&
                               tok_is(&toks[i + 3], "]") && idx_val >= v->array_size) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "Index %ld is out of bounds for array '%s[%ld]' (valid 0..%ld).",
                                 idx_val, v->name, v->array_size, v->array_size - 1);
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_CRITICAL, "BH-BUF-003", "CWE-119",
                                         "Out-of-bounds array access",
                                         msg, get_snippet(lines, line_count, toks[i].line));
                    }
                }

                if (is_unary_deref || is_arrow || is_subscript) {
                    if (v->alloc_state == ALLOC_MALLOC && !v->null_checked && !v->null_deref_reported) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "Pointer '%s' allocated on line %d is dereferenced without checking for NULL.",
                                 v->name, v->alloc_line);
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_HIGH, "BH-NULL-001", "CWE-476",
                                         "Potential NULL pointer dereference (unchecked allocation)",
                                         msg, get_snippet(lines, line_count, toks[i].line));
                        v->null_deref_reported = true;
                    } else if (v->alloc_state == ALLOC_FREED && !v->uaf_reported) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "Pointer '%s' was freed on line %d and is dereferenced here.",
                                 v->name, v->free_line);
                        finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                         SEV_CRITICAL, "BH-MEM-004", "CWE-416",
                                         "Potential Use-After-Free",
                                         msg, get_snippet(lines, line_count, toks[i].line));
                        v->uaf_reported = true;
                    }
                }
            }
        }
    }

    token_list_free(&tlist);
    free_source_lines(lines, line_count);
    return 0;
}
