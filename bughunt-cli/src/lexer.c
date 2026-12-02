#include "bughunt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FILE_BYTES (16u * 1024u * 1024u)

static const char *KEYWORDS[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if",
    "inline", "int", "long", "register", "restrict", "return", "short",
    "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
    "unsigned", "void", "volatile", "while", "_Bool", "_Complex", "_Imaginary",
    "bool", "true", "false", "nullptr", "NULL", "class", "private", "protected",
    "public", "virtual", "override", "new", "delete", "this", "namespace",
    "using", "template", "typename", "try", "catch", "throw", "noexcept",
    "constexpr", "static_cast", "reinterpret_cast", "const_cast", "dynamic_cast",
    "size_t", "ssize_t", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t"
};

static bool is_keyword(const char *s, size_t len) {
    size_t n = sizeof(KEYWORDS) / sizeof(KEYWORDS[0]);
    for (size_t i = 0; i < n; i++) {
        if (strlen(KEYWORDS[i]) == len && memcmp(KEYWORDS[i], s, len) == 0) {
            return true;
        }
    }
    return false;
}

static bool token_push(TokenList *list, TokType type, const char *start, size_t len, int line, int col) {
    if (list->count == list->capacity) {
        size_t new_cap = list->capacity == 0 ? 256 : list->capacity * 2;
        Token *new_items = realloc(list->items, new_cap * sizeof(Token));
        if (!new_items) return false;
        list->items = new_items;
        list->capacity = new_cap;
    }
    char *text = malloc(len + 1);
    if (!text) return false;
    memcpy(text, start, len);
    text[len] = '\0';

    Token *t = &list->items[list->count++];
    t->type = type;
    t->text = text;
    t->line = line;
    t->col = col;
    return true;
}

static char *read_entire_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz < 0 || (size_t)sz > MAX_FILE_BYTES) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }

    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    *out_len = n;
    return buf;
}

static int split_lines(const char *buf, size_t len, char ***out_lines, size_t *out_count) {
    size_t cap = 64;
    size_t count = 0;
    char **lines = malloc(cap * sizeof(char *));
    if (!lines) return -1;

    size_t i = 0;
    while (i <= len) {
        size_t start = i;
        while (i < len && buf[i] != '\n') i++;
        size_t line_len = i - start;
        if (line_len > 0 && buf[start + line_len - 1] == '\r') {
            line_len--;
        }
        if (count == cap) {
            cap *= 2;
            char **tmp = realloc(lines, cap * sizeof(char *));
            if (!tmp) {
                free_source_lines(lines, count);
                return -1;
            }
            lines = tmp;
        }
        char *line = malloc(line_len + 1);
        if (!line) {
            free_source_lines(lines, count);
            return -1;
        }
        memcpy(line, buf + start, line_len);
        line[line_len] = '\0';
        lines[count++] = line;

        if (i >= len) break;
        i++; /* skip '\n' */
    }

    *out_lines = lines;
    *out_count = count;
    return 0;
}

int read_source_lines(const char *path,
                      char **out_buf,
                      size_t *out_buf_len,
                      char ***out_lines,
                      size_t *out_line_count) {
    *out_buf = NULL;
    *out_buf_len = 0;
    *out_lines = NULL;
    *out_line_count = 0;

    size_t len = 0;
    char *buf = read_entire_file(path, &len);
    if (!buf) return -1;

    if (split_lines(buf, len, out_lines, out_line_count) != 0) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_buf_len = len;
    return 0;
}

int tokenize_file(const char *path,
                  TokenList *out_tokens,
                  char ***out_lines,
                  size_t *out_line_count) {
    memset(out_tokens, 0, sizeof(*out_tokens));
    *out_lines = NULL;
    *out_line_count = 0;

    size_t len = 0;
    char *buf = NULL;
    if (read_source_lines(path, &buf, &len, out_lines, out_line_count) != 0) {
        return -1;
    }

    size_t i = 0;
    int line = 1;
    int col = 1;
    bool at_line_start = true;

    while (i < len) {
        char c = buf[i];

        if (c == '\n') {
            line++;
            col = 1;
            at_line_start = true;
            i++;
            continue;
        }

        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
            col++;
            i++;
            continue;
        }

        /* Handle line continuation backslash outside strings */
        if (c == '\\' && i + 1 < len && (buf[i + 1] == '\n' || (buf[i + 1] == '\r' && i + 2 < len && buf[i + 2] == '\n'))) {
            if (buf[i + 1] == '\r') i += 3;
            else i += 2;
            line++;
            col = 1;
            continue;
        }

        /* Single-line comment */
        if (c == '/' && i + 1 < len && buf[i + 1] == '/') {
            i += 2;
            while (i < len) {
                if (buf[i] == '\\' && i + 1 < len && buf[i + 1] == '\n') {
                    i += 2;
                    line++;
                    col = 1;
                    continue;
                }
                if (buf[i] == '\n') break;
                i++;
            }
            continue;
        }

        /* Block comment */
        if (c == '/' && i + 1 < len && buf[i + 1] == '*') {
            i += 2;
            col += 2;
            while (i < len) {
                if (buf[i] == '*' && i + 1 < len && buf[i + 1] == '/') {
                    i += 2;
                    col += 2;
                    break;
                }
                if (buf[i] == '\n') {
                    line++;
                    col = 1;
                } else {
                    col++;
                }
                i++;
            }
            continue;
        }

        /* Preprocessor directive */
        if (c == '#' && at_line_start) {
            size_t start = i;
            int start_line = line;
            int start_col = col;
            while (i < len) {
                if (buf[i] == '\\' && i + 1 < len && buf[i + 1] == '\n') {
                    i += 2;
                    line++;
                    col = 1;
                    continue;
                }
                if (buf[i] == '\\' && i + 2 < len && buf[i + 1] == '\r' && buf[i + 2] == '\n') {
                    i += 3;
                    line++;
                    col = 1;
                    continue;
                }
                if (buf[i] == '\n') break;
                i++;
                col++;
            }
            token_push(out_tokens, TOK_PREPROC, buf + start, i - start, start_line, start_col);
            at_line_start = false;
            continue;
        }

        at_line_start = false;

        /* C++ raw string literal: R"delim(...)delim" */
        if (c == 'R' && i + 1 < len && buf[i + 1] == '"') {
            size_t start = i;
            int start_line = line;
            int start_col = col;
            i += 2;
            col += 2;
            size_t delim_start = i;
            while (i < len && buf[i] != '(' && buf[i] != '\n' && (i - delim_start) < 32) {
                i++;
                col++;
            }
            if (i < len && buf[i] == '(') {
                size_t delim_len = i - delim_start;
                i++;
                col++;
                while (i < len) {
                    if (buf[i] == ')') {
                        if (i + 1 + delim_len < len &&
                            memcmp(buf + i + 1, buf + delim_start, delim_len) == 0 &&
                            buf[i + 1 + delim_len] == '"') {
                            i += 1 + delim_len + 1;
                            col += (int)(1 + delim_len + 1);
                            break;
                        }
                    }
                    if (buf[i] == '\n') {
                        line++;
                        col = 1;
                    } else {
                        col++;
                    }
                    i++;
                }
                token_push(out_tokens, TOK_STRING, buf + start, i - start, start_line, start_col);
                continue;
            }
            /* Fallback if not valid raw string */
            i = start + 1;
            col = start_col + 1;
            token_push(out_tokens, TOK_IDENT, buf + start, 1, start_line, start_col);
            continue;
        }

        /* Triple-quoted string literal (Kotlin raw strings """...""") */
        if (c == '"' && i + 2 < len && buf[i + 1] == '"' && buf[i + 2] == '"') {
            size_t start = i;
            int start_line = line;
            int start_col = col;
            i += 3;
            col += 3;
            while (i < len) {
                if (buf[i] == '"' && i + 2 < len && buf[i + 1] == '"' && buf[i + 2] == '"') {
                    i += 3;
                    col += 3;
                    break;
                }
                if (buf[i] == '\n') {
                    line++;
                    col = 1;
                } else {
                    col++;
                }
                i++;
            }
            token_push(out_tokens, TOK_STRING, buf + start, i - start, start_line, start_col);
            continue;
        }

        /* String literal */
        if (c == '"') {
            size_t start = i;
            int start_line = line;
            int start_col = col;
            i++;
            col++;
            while (i < len) {
                if (buf[i] == '\\' && i + 1 < len) {
                    if (buf[i + 1] == '\n') {
                        line++;
                        col = 1;
                    } else {
                        col += 2;
                    }
                    i += 2;
                    continue;
                }
                if (buf[i] == '"') {
                    i++;
                    col++;
                    break;
                }
                if (buf[i] == '\n') {
                    line++;
                    col = 1;
                    i++;
                    break;
                }
                i++;
                col++;
            }
            token_push(out_tokens, TOK_STRING, buf + start, i - start, start_line, start_col);
            continue;
        }

        /* Char literal */
        if (c == '\'') {
            size_t start = i;
            int start_line = line;
            int start_col = col;
            i++;
            col++;
            while (i < len) {
                if (buf[i] == '\\' && i + 1 < len) {
                    i += 2;
                    col += 2;
                    continue;
                }
                if (buf[i] == '\'') {
                    i++;
                    col++;
                    break;
                }
                if (buf[i] == '\n') {
                    line++;
                    col = 1;
                    i++;
                    break;
                }
                i++;
                col++;
            }
            token_push(out_tokens, TOK_CHAR, buf + start, i - start, start_line, start_col);
            continue;
        }

        /* Identifier or keyword */
        if (isalpha((unsigned char)c) || c == '_') {
            size_t start = i;
            int start_col = col;
            while (i < len && (isalnum((unsigned char)buf[i]) || buf[i] == '_')) {
                i++;
                col++;
            }
            size_t tok_len = i - start;
            TokType t = is_keyword(buf + start, tok_len) ? TOK_KEYWORD : TOK_IDENT;
            token_push(out_tokens, t, buf + start, tok_len, line, start_col);
            continue;
        }

        /* Number literal */
        if (isdigit((unsigned char)c) || (c == '.' && i + 1 < len && isdigit((unsigned char)buf[i + 1]))) {
            size_t start = i;
            int start_col = col;
            while (i < len && (isalnum((unsigned char)buf[i]) || buf[i] == '.' || buf[i] == '\'')) {
                if ((buf[i] == 'e' || buf[i] == 'E' || buf[i] == 'p' || buf[i] == 'P') &&
                    i + 1 < len && (buf[i + 1] == '+' || buf[i + 1] == '-')) {
                    i += 2;
                    col += 2;
                    continue;
                }
                i++;
                col++;
            }
            token_push(out_tokens, TOK_NUMBER, buf + start, i - start, line, start_col);
            continue;
        }

        /* Multi-character operators & punctuation */
        int start_col = col;
        size_t oplen = 1;
        if (i + 2 < len) {
            if ((c == '<' && buf[i + 1] == '<' && buf[i + 2] == '=') ||
                (c == '>' && buf[i + 1] == '>' && buf[i + 2] == '=') ||
                (c == '.' && buf[i + 1] == '.' && buf[i + 2] == '.') ||
                (c == '-' && buf[i + 1] == '>' && buf[i + 2] == '*')) {
                oplen = 3;
            }
        }
        if (oplen == 1 && i + 1 < len) {
            char n = buf[i + 1];
            if ((c == '-' && n == '>') ||
                (c == '+' && (n == '+' || n == '=')) ||
                (c == '-' && (n == '-' || n == '=')) ||
                (c == '=' && n == '=') ||
                (c == '!' && n == '=') ||
                (c == '<' && (n == '=' || n == '<')) ||
                (c == '>' && (n == '=' || n == '>')) ||
                (c == '&' && (n == '&' || n == '=')) ||
                (c == '|' && (n == '|' || n == '=')) ||
                (c == '*' && n == '=') ||
                (c == '/' && n == '=') ||
                (c == '%' && n == '=') ||
                (c == '^' && n == '=') ||
                (c == ':' && n == ':') ||
                (c == '?' && (n == '.' || n == ':')) ||
                (c == '!' && n == '!') ||
                (c == '.' && n == '*')) {
                oplen = 2;
            }
        }
        token_push(out_tokens, TOK_PUNCT, buf + i, oplen, line, start_col);
        i += oplen;
        col += (int)oplen;
    }

    token_push(out_tokens, TOK_EOF, "", 0, line, col);
    free(buf);
    return 0;
}

void token_list_free(TokenList *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].text);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

void free_source_lines(char **lines, size_t count) {
    if (!lines) return;
    for (size_t i = 0; i < count; i++) {
        free(lines[i]);
    }
    free(lines);
}
