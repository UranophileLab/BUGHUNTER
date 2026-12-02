#include "bughunt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ARGS 32
#define MAX_TRACKED 128

static bool tok_is(const Token *t, const char *s) {
    return t && t->text && strcmp(t->text, s) == 0;
}

static const char *get_snippet(char **lines, size_t line_count, int line) {
    if (!lines || line <= 0 || (size_t)line > line_count) return "";
    return lines[line - 1];
}

static bool ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t hlen = strlen(hay);
    size_t nlen = strlen(needle);
    if (nlen > hlen) return false;
    for (size_t i = 0; i <= hlen - nlen; i++) {
        size_t j = 0;
        while (j < nlen) {
            char a = (char)tolower((unsigned char)hay[i + j]);
            char b = (char)tolower((unsigned char)needle[j]);
            if (a != b) break;
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool ci_equals(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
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

static size_t find_matching_brace(const Token *toks, size_t count, size_t open_idx) {
    if (open_idx >= count || !tok_is(&toks[open_idx], "{")) return count;
    int depth = 1;
    for (size_t i = open_idx + 1; i < count; i++) {
        if (tok_is(&toks[i], "{")) depth++;
        else if (tok_is(&toks[i], "}")) {
            depth--;
            if (depth == 0) return i;
        }
    }
    return count;
}

static size_t split_call_args(const Token *toks,
                              size_t open_paren,
                              size_t close_paren,
                              size_t arg_starts[MAX_ARGS],
                              size_t arg_ends[MAX_ARGS]) {
    if (open_paren + 1 >= close_paren) return 0;
    size_t argc = 0;
    size_t cur_start = open_paren + 1;
    int paren = 0, bracket = 0, brace = 0;

    for (size_t i = open_paren + 1; i < close_paren; i++) {
        if (tok_is(&toks[i], "(")) paren++;
        else if (tok_is(&toks[i], ")")) paren--;
        else if (tok_is(&toks[i], "[")) bracket++;
        else if (tok_is(&toks[i], "]")) bracket--;
        else if (tok_is(&toks[i], "{")) brace++;
        else if (tok_is(&toks[i], "}")) brace--;
        else if (tok_is(&toks[i], ",") && paren == 0 && bracket == 0 && brace == 0) {
            if (argc < MAX_ARGS) {
                arg_starts[argc] = cur_start;
                arg_ends[argc] = i;
                argc++;
            }
            cur_start = i + 1;
        }
    }
    if (argc < MAX_ARGS) {
        arg_starts[argc] = cur_start;
        arg_ends[argc] = close_paren;
        argc++;
    }
    return argc;
}

/* ======================== AndroidManifest.xml Analyzer ======================== */

static char *strip_xml_comments_preserve_lines(const char *buf, size_t len) {
    char *out = malloc(len + 1);
    if (!out) return NULL;
    size_t i = 0;
    while (i < len) {
        if (i + 3 < len && memcmp(buf + i, "<!--", 4) == 0) {
            out[i++] = ' ';
            out[i++] = ' ';
            out[i++] = ' ';
            out[i++] = ' ';
            while (i < len) {
                if (i + 2 < len && memcmp(buf + i, "-->", 3) == 0) {
                    out[i++] = ' ';
                    out[i++] = ' ';
                    out[i++] = ' ';
                    break;
                }
                out[i] = (buf[i] == '\n') ? '\n' : ' ';
                i++;
            }
        } else {
            out[i] = buf[i];
            i++;
        }
    }
    out[len] = '\0';
    return out;
}

static bool extract_xml_attr(const char *tag, const char *attr, char *out, size_t out_sz) {
    const char *p = strstr(tag, attr);
    if (!p) return false;
    p += strlen(attr);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '=') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"' && *p != '\'') return false;
    char quote = *p++;
    size_t idx = 0;
    while (*p && *p != quote && idx + 1 < out_sz) {
        out[idx++] = *p++;
    }
    out[idx] = '\0';
    return true;
}

static int line_at_offset(const char *buf, size_t offset) {
    int line = 1;
    for (size_t i = 0; i < offset; i++) {
        if (buf[i] == '\n') line++;
    }
    return line;
}

static int analyze_manifest(const char *abs_path, const char *rel_path, FindingList *findings) {
    char *raw = NULL;
    size_t len = 0;
    char **lines = NULL;
    size_t line_count = 0;

    if (read_source_lines(abs_path, &raw, &len, &lines, &line_count) != 0) {
        return -1;
    }

    findings->files_scanned++;
    findings->lines_scanned += line_count;

    char *clean = strip_xml_comments_preserve_lines(raw, len);
    if (!clean) {
        free(raw);
        free_source_lines(lines, line_count);
        return -1;
    }

    size_t i = 0;
    while (i < len) {
        if (clean[i] != '<') {
            i++;
            continue;
        }
        if (i + 1 < len && (clean[i + 1] == '/' || clean[i + 1] == '?' || clean[i + 1] == '!')) {
            i++;
            continue;
        }

        size_t tag_start = i;
        bool in_sq = false, in_dq = false;
        size_t tag_end = i + 1;
        while (tag_end < len) {
            char c = clean[tag_end];
            if (c == '"' && !in_sq) in_dq = !in_dq;
            else if (c == '\'' && !in_dq) in_sq = !in_sq;
            else if (c == '>' && !in_sq && !in_dq) break;
            tag_end++;
        }
        if (tag_end >= len) break;

        size_t tag_len = tag_end - tag_start + 1;
        char *tag = malloc(tag_len + 1);
        if (!tag) break;
        memcpy(tag, clean + tag_start, tag_len);
        tag[tag_len] = '\0';

        /* Extract tag name */
        char tag_name[64] = {0};
        size_t tn = 0;
        for (size_t k = 1; k < tag_len && tn + 1 < sizeof(tag_name); k++) {
            char c = tag[k];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '>' || c == '/') break;
            tag_name[tn++] = c;
        }
        tag_name[tn] = '\0';

        int line = line_at_offset(clean, tag_start);
        const char *snip = get_snippet(lines, line_count, line);
        bool self_closing = (tag_len >= 2 && tag[tag_len - 2] == '/');

        if (strcmp(tag_name, "application") == 0) {
            char val[64];
            if (extract_xml_attr(tag, "android:usesCleartextTraffic", val, sizeof(val)) &&
                ci_equals(val, "true")) {
                finding_list_add(findings, rel_path, line, 1, SEV_HIGH,
                                 "BH-AND-003", "CWE-319",
                                 "Cleartext HTTP traffic enabled in AndroidManifest",
                                 "android:usesCleartextTraffic=\"true\" permits unencrypted HTTP connections vulnerable to MITM.",
                                 snip);
            }
            if (extract_xml_attr(tag, "android:debuggable", val, sizeof(val)) &&
                ci_equals(val, "true")) {
                finding_list_add(findings, rel_path, line, 1, SEV_HIGH,
                                 "BH-AND-004", "CWE-489",
                                 "App explicitly marked debuggable in AndroidManifest",
                                 "android:debuggable=\"true\" allows arbitrary debugger attachment if shipped in release builds.",
                                 snip);
            }
            if (extract_xml_attr(tag, "android:allowBackup", val, sizeof(val)) &&
                ci_equals(val, "true")) {
                finding_list_add(findings, rel_path, line, 1, SEV_MEDIUM,
                                 "BH-AND-005", "CWE-530",
                                 "App data backup enabled (android:allowBackup=\"true\")",
                                 "allowBackup=\"true\" can allow extraction of private app data via adb backup unless fullBackupContent/dataExtractionRules restrict it.",
                                 snip);
            }
        } else if (strcmp(tag_name, "activity") == 0 ||
                   strcmp(tag_name, "activity-alias") == 0 ||
                   strcmp(tag_name, "service") == 0 ||
                   strcmp(tag_name, "receiver") == 0 ||
                   strcmp(tag_name, "provider") == 0) {
            char exported[32] = {0};
            char comp_name[128] = {0};
            char perm[128] = {0};
            char rperm[128] = {0};
            char wperm[128] = {0};
            char grant_uri[32] = {0};

            bool has_exported = extract_xml_attr(tag, "android:exported", exported, sizeof(exported));
            extract_xml_attr(tag, "android:name", comp_name, sizeof(comp_name));
            bool has_perm = extract_xml_attr(tag, "android:permission", perm, sizeof(perm)) && perm[0];
            if (strcmp(tag_name, "provider") == 0) {
                if (extract_xml_attr(tag, "android:readPermission", rperm, sizeof(rperm)) && rperm[0]) has_perm = true;
                if (extract_xml_attr(tag, "android:writePermission", wperm, sizeof(wperm)) && wperm[0]) has_perm = true;
            }
            bool is_grant_uri = extract_xml_attr(tag, "android:grantUriPermissions", grant_uri, sizeof(grant_uri)) &&
                                ci_equals(grant_uri, "true");

            /* Inspect inner block up to </tag_name> for <intent-filter> / MAIN+LAUNCHER */
            bool has_intent_filter = false;
            bool is_launcher = false;
            if (!self_closing) {
                char close_seq[80];
                snprintf(close_seq, sizeof(close_seq), "</%s>", tag_name);
                const char *close_pos = strstr(clean + tag_end + 1, close_seq);
                if (close_pos) {
                    size_t inner_len = (size_t)(close_pos - (clean + tag_end + 1));
                    char *inner = malloc(inner_len + 1);
                    if (inner) {
                        memcpy(inner, clean + tag_end + 1, inner_len);
                        inner[inner_len] = '\0';
                        if (strstr(inner, "<intent-filter") != NULL) {
                            has_intent_filter = true;
                        }
                        if (strstr(inner, "android.intent.action.MAIN") != NULL &&
                            strstr(inner, "android.intent.category.LAUNCHER") != NULL) {
                            is_launcher = true;
                        }
                        free(inner);
                    }
                }
            }

            bool is_exported_true = has_exported && ci_equals(exported, "true");
            if (!has_exported && has_intent_filter) {
                /* Pre-API 31 default was exported=true when intent-filter is present */
                is_exported_true = true;
            }

            if (is_exported_true && !has_perm) {
                if (strcmp(tag_name, "service") == 0 ||
                    strcmp(tag_name, "receiver") == 0 ||
                    strcmp(tag_name, "provider") == 0) {
                    char msg[384];
                    snprintf(msg, sizeof(msg),
                             "Exported <%s> '%s' has no android:permission, allowing any third-party app to invoke or query it.",
                             tag_name, comp_name[0] ? comp_name : "(unnamed)");
                    finding_list_add(findings, rel_path, line, 1, SEV_HIGH,
                                     "BH-AND-001", "CWE-926",
                                     "Exported Android component without permission",
                                     msg, snip);
                    if (strcmp(tag_name, "provider") == 0 && is_grant_uri) {
                        finding_list_add(findings, rel_path, line, 1, SEV_HIGH,
                                         "BH-AND-006", "CWE-284",
                                         "Exported ContentProvider grants URI permissions",
                                         "Exported <provider> with android:grantUriPermissions=\"true\" and no permission can expose arbitrary URIs.",
                                         snip);
                    }
                } else if (!is_launcher) {
                    char msg[384];
                    snprintf(msg, sizeof(msg),
                             "Exported <%s> '%s' (non-launcher) has no android:permission; verify incoming Intent extras are validated.",
                             tag_name, comp_name[0] ? comp_name : "(unnamed)");
                    finding_list_add(findings, rel_path, line, 1, SEV_MEDIUM,
                                     "BH-AND-002", "CWE-926",
                                     "Exported Activity without permission guard",
                                     msg, snip);
                }
            }
        }

        free(tag);
        i = tag_end + 1;
    }

    free(clean);
    free(raw);
    free_source_lines(lines, line_count);
    return 0;
}

/* ======================== Gradle Build Analyzer ======================== */

static int analyze_gradle(const char *abs_path, const char *rel_path, FindingList *findings) {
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

    bool in_release = false;
    int release_depth = 0;
    int depth = 0;

    for (size_t i = 0; i < count && toks[i].type != TOK_EOF; i++) {
        if (tok_is(&toks[i], "{")) {
            depth++;
            if (i > 0 && tok_is(&toks[i - 1], "release")) {
                in_release = true;
                release_depth = depth;
            } else if (i >= 3 && tok_is(&toks[i - 1], ")") &&
                       toks[i - 2].type == TOK_STRING &&
                       ci_contains(toks[i - 2].text, "release")) {
                in_release = true;
                release_depth = depth;
            }
            continue;
        }
        if (tok_is(&toks[i], "}")) {
            if (in_release && depth == release_depth) {
                in_release = false;
            }
            if (depth > 0) depth--;
            continue;
        }

        if (in_release) {
            if ((tok_is(&toks[i], "minifyEnabled") && i + 1 < count && tok_is(&toks[i + 1], "false")) ||
                (tok_is(&toks[i], "isMinifyEnabled") && i + 2 < count &&
                 tok_is(&toks[i + 1], "=") && tok_is(&toks[i + 2], "false"))) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_LOW, "BH-AND-010", "CWE-489",
                                 "Code minification disabled in release build",
                                 "minifyEnabled/isMinifyEnabled is false in release configuration, leaving symbols unobfuscated.",
                                 get_snippet(lines, line_count, toks[i].line));
            }
        }
    }

    token_list_free(&tlist);
    free_source_lines(lines, line_count);
    return 0;
}

/* ======================== Java & Kotlin Analyzer ======================== */

static bool is_secret_var_name(const char *name) {
    if (!name) return false;
    return ci_contains(name, "password") ||
           ci_contains(name, "passwd") ||
           ci_contains(name, "api_key") ||
           ci_contains(name, "apikey") ||
           ci_contains(name, "secret") ||
           ci_contains(name, "auth_token") ||
           ci_contains(name, "authtoken") ||
           ci_contains(name, "access_token") ||
           ci_contains(name, "accesstoken") ||
           ci_contains(name, "private_key") ||
           ci_contains(name, "privatekey") ||
           ci_contains(name, "client_secret");
}

static bool is_sensitive_log_var(const char *name) {
    if (!name) return false;
    return is_secret_var_name(name) ||
           ci_equals(name, "token") ||
           ci_equals(name, "pwd") ||
           ci_equals(name, "pin") ||
           ci_equals(name, "otp") ||
           ci_equals(name, "ssn");
}

static bool is_placeholder_secret(const char *lit) {
    if (!lit || lit[0] != '"') return true;
    size_t len = strlen(lit);
    if (len < 10) return true; /* < 8 chars inside quotes */
    if (ci_contains(lit, "example") ||
        ci_contains(lit, "placeholder") ||
        ci_contains(lit, "changeme") ||
        ci_contains(lit, "your_") ||
        ci_contains(lit, "dummy") ||
        ci_contains(lit, "test") ||
        ci_contains(lit, "xxxx") ||
        strchr(lit, '%') != NULL ||
        strchr(lit, '$') != NULL ||
        strchr(lit, ' ') != NULL) {
        return true;
    }
    return false;
}

static bool is_cleartext_url_literal(const char *lit) {
    if (!lit) return false;
    if (strncmp(lit, "\"http://", 8) != 0) return false;
    if (ci_contains(lit, "localhost") ||
        ci_contains(lit, "127.0.0.1") ||
        ci_contains(lit, "10.0.2.2") ||
        ci_contains(lit, "0.0.0.0") ||
        ci_contains(lit, "schemas.android.com") ||
        ci_contains(lit, "www.w3.org") ||
        ci_contains(lit, "xml.org") ||
        ci_contains(lit, "apache.org") ||
        ci_contains(lit, "ns.adobe.com") ||
        ci_contains(lit, "example.com") ||
        ci_contains(lit, "example.org")) {
        return false;
    }
    /* Must have at least one host char after http:// */
    return strlen(lit) > 10 && lit[8] != '"';
}

static bool has_known_key_prefix(const char *lit) {
    if (!lit) return false;
    if (strstr(lit, "AKIA") != NULL && strlen(lit) >= 20) {
        const char *p = strstr(lit, "AKIA");
        int alnum = 0;
        for (int k = 0; k < 20 && p[k]; k++) {
            if (isupper((unsigned char)p[k]) || isdigit((unsigned char)p[k])) alnum++;
        }
        if (alnum == 20) return true;
    }
    if (strstr(lit, "AIza") != NULL && strlen(lit) >= 39) return true;
    if (strstr(lit, "ghp_") != NULL && strlen(lit) >= 30) return true;
    if (strstr(lit, "-----BEGIN ") != NULL && strstr(lit, "PRIVATE KEY-----") != NULL) return true;
    return false;
}

static bool is_weak_hash_lit(const char *lit) {
    if (!lit) return false;
    return ci_equals(lit, "\"MD5\"") ||
           ci_equals(lit, "\"MD4\"") ||
           ci_equals(lit, "\"SHA-1\"") ||
           ci_equals(lit, "\"SHA1\"");
}

static bool is_weak_cipher_lit(const char *lit) {
    if (!lit) return false;
    return ci_equals(lit, "\"AES\"") ||
           ci_contains(lit, "/ECB/") ||
           ci_contains(lit, "\"DES") ||
           ci_contains(lit, "\"RC4") ||
           ci_contains(lit, "\"RC2") ||
           ci_contains(lit, "\"Blowfish");
}

typedef struct {
    char name[64];
    int depth;
} TypedVar;

static void add_typed_var(TypedVar arr[MAX_TRACKED], size_t *cnt, const char *name, int depth) {
    if (!name || !name[0]) return;
    for (size_t i = *cnt; i > 0; i--) {
        if (strcmp(arr[i - 1].name, name) == 0 && arr[i - 1].depth == depth) return;
    }
    if (*cnt < MAX_TRACKED) {
        snprintf(arr[*cnt].name, 64, "%s", name);
        arr[*cnt].depth = depth;
        (*cnt)++;
    }
}

static bool has_typed_var(const TypedVar arr[MAX_TRACKED], size_t cnt, const char *name) {
    if (!name) return false;
    for (size_t i = cnt; i > 0; i--) {
        if (strcmp(arr[i - 1].name, name) == 0) return true;
    }
    return false;
}

static void pop_typed_vars(TypedVar arr[MAX_TRACKED], size_t *cnt, int depth) {
    while (*cnt > 0 && arr[*cnt - 1].depth >= depth) {
        (*cnt)--;
    }
}

typedef struct {
    char name[64];
    int line;
    int col;
    int depth;
    bool closed;
    bool reported;
} ResourceVar;

static int analyze_java_kotlin(const char *abs_path,
                               const char *rel_path,
                               SourceKind kind,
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
    bool is_java = (kind == FILE_JAVA);
    bool is_kotlin = (kind == FILE_KOTLIN);

    TypedVar string_vars[MAX_TRACKED];
    size_t string_var_count = 0;

    TypedVar parcel_intent_vars[MAX_TRACKED];
    size_t parcel_intent_count = 0;

    ResourceVar res_vars[MAX_TRACKED];
    size_t res_count = 0;

    int depth = 0;
    int try_with_res_depth = -1;

    for (size_t i = 0; i < count && toks[i].type != TOK_EOF; i++) {
        if (tok_is(&toks[i], "{")) {
            depth++;
            continue;
        }
        if (tok_is(&toks[i], "}")) {
            /* Report any unclosed local resources leaving this scope */
            while (res_count > 0 && res_vars[res_count - 1].depth >= depth) {
                ResourceVar *rv = &res_vars[res_count - 1];
                if (!rv->closed && !rv->reported) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "Resource/Cursor '%s' opened on line %d is not closed with .close() or try-with-resources / .use{} in this scope.",
                             rv->name, rv->line);
                    finding_list_add(findings, rel_path, rv->line, rv->col,
                                     SEV_MEDIUM, "BH-JKT-012", "CWE-404",
                                     "Potential unclosed resource or Cursor",
                                     msg, get_snippet(lines, line_count, rv->line));
                }
                res_count--;
            }
            pop_typed_vars(string_vars, &string_var_count, depth);
            pop_typed_vars(parcel_intent_vars, &parcel_intent_count, depth);
            if (try_with_res_depth == depth) try_with_res_depth = -1;
            if (depth > 0) depth--;
            continue;
        }

        /* Division/modulo by literal 0 */
        if ((tok_is(&toks[i], "/") || tok_is(&toks[i], "%") ||
             tok_is(&toks[i], "/=") || tok_is(&toks[i], "%=")) &&
            i + 1 < count && tok_is(&toks[i + 1], "0")) {
            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                             SEV_CRITICAL, "BH-JKT-016", "CWE-369",
                             "Division or modulo by zero",
                             "Dividing or taking modulo by literal 0 throws ArithmeticException.",
                             get_snippet(lines, line_count, toks[i].line));
        }

        /* Java try-with-resources `try ( ... ) {` */
        if (is_java && tok_is(&toks[i], "try") && i + 1 < count && tok_is(&toks[i + 1], "(")) {
            try_with_res_depth = depth + 1;
        }

        /* Track Java `String x` declarations */
        if (is_java && tok_is(&toks[i], "String") && i + 1 < count && toks[i + 1].type == TOK_IDENT) {
            if (i + 2 < count && !tok_is(&toks[i + 2], "(")) {
                add_typed_var(string_vars, &string_var_count, toks[i + 1].text, depth);
            }
        }

        /* String literals: hardcoded key prefixes, cleartext HTTP, secret variable assignment */
        if (toks[i].type == TOK_STRING) {
            if (has_known_key_prefix(toks[i].text)) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_CRITICAL, "BH-JKT-001", "CWE-798",
                                 "Hardcoded API key or private key literal",
                                 "Detected a credential/private key pattern embedded in source code.",
                                 get_snippet(lines, line_count, toks[i].line));
            } else if (is_cleartext_url_literal(toks[i].text)) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_MEDIUM, "BH-JKT-008", "CWE-319",
                                 "Cleartext HTTP URL literal",
                                 "Using plain http:// instead of https:// exposes network traffic to interception.",
                                 get_snippet(lines, line_count, toks[i].line));
            }

            /* Check `secretVar = "..."` */
            if (i >= 2 && tok_is(&toks[i - 1], "=") && toks[i - 2].type == TOK_IDENT &&
                is_secret_var_name(toks[i - 2].text) && !is_placeholder_secret(toks[i].text)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Sensitive variable '%s' is initialized with a hardcoded string literal.",
                         toks[i - 2].text);
                finding_list_add(findings, rel_path, toks[i - 2].line, toks[i - 2].col,
                                 SEV_HIGH, "BH-JKT-001", "CWE-798",
                                 "Potential hardcoded credential/secret",
                                 msg, get_snippet(lines, line_count, toks[i - 2].line));
            }
        }

        /* Java String `==` / `!=` comparison */
        if (is_java && (tok_is(&toks[i], "==") || tok_is(&toks[i], "!=")) &&
            i > 0 && i + 1 < count) {
            bool left_str = (toks[i - 1].type == TOK_STRING) ||
                            (toks[i - 1].type == TOK_IDENT && has_typed_var(string_vars, string_var_count, toks[i - 1].text));
            bool right_str = (toks[i + 1].type == TOK_STRING) ||
                             (toks[i + 1].type == TOK_IDENT && has_typed_var(string_vars, string_var_count, toks[i + 1].text));
            bool is_null_cmp = tok_is(&toks[i - 1], "null") || tok_is(&toks[i + 1], "null");
            if ((left_str || right_str) && !is_null_cmp) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_HIGH, "BH-JKT-010", "CWE-570",
                                 "Java String compared with '==' or '!=' instead of .equals()",
                                 "Using == or != compares object references rather than string contents in Java.",
                                 get_snippet(lines, line_count, toks[i].line));
            }
        }

        /* Kotlin unsafe `!!` non-null assertion */
        if (is_kotlin && tok_is(&toks[i], "!!")) {
            finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                             SEV_LOW, "BH-JKT-011", "CWE-476",
                             "Kotlin non-null assertion operator (!!)",
                             "The '!!' operator throws NullPointerException if the value is null; prefer safe calls (?.) or ?:.",
                             get_snippet(lines, line_count, toks[i].line));
        }

        /* Empty catch block: `catch (...) {}` */
        if (tok_is(&toks[i], "catch") && i + 1 < count && tok_is(&toks[i + 1], "(")) {
            size_t cp = find_matching_paren(toks, count, i + 1);
            if (cp + 2 < count && tok_is(&toks[cp + 1], "{") && tok_is(&toks[cp + 2], "}")) {
                finding_list_add(findings, rel_path, toks[i].line, toks[i].col,
                                 SEV_MEDIUM, "BH-JKT-009", "CWE-391",
                                 "Empty catch block swallows exception",
                                 "Silently ignoring exceptions can hide failures and corrupt state; log or handle the error.",
                                 get_snippet(lines, line_count, toks[i].line));
            }
        }

        /* Control statements: empty `;` and `if (x = true)` in Java */
        if (tok_is(&toks[i], "if") || tok_is(&toks[i], "while") || tok_is(&toks[i], "for")) {
            if (i + 1 < count && tok_is(&toks[i + 1], "(")) {
                size_t cp = find_matching_paren(toks, count, i + 1);
                if (cp + 1 < count && tok_is(&toks[cp + 1], ";")) {
                    bool is_do_while = (tok_is(&toks[i], "while") && i > 0 && tok_is(&toks[i - 1], "}"));
                    if (!is_do_while) {
                        finding_list_add(findings, rel_path, toks[cp + 1].line, toks[cp + 1].col,
                                         SEV_HIGH, "BH-JKT-016", "CWE-483",
                                         "Suspicious empty statement after control condition",
                                         "Semicolon after if/while/for creates an empty body.",
                                         get_snippet(lines, line_count, toks[i].line));
                    }
                }
                if (is_java && (tok_is(&toks[i], "if") || tok_is(&toks[i], "while"))) {
                    int pd = 0;
                    for (size_t k = i + 2; k < cp; k++) {
                        if (tok_is(&toks[k], "(")) pd++;
                        else if (tok_is(&toks[k], ")")) pd--;
                        else if (pd == 0 && tok_is(&toks[k], "=")) {
                            finding_list_add(findings, rel_path, toks[k].line, toks[k].col,
                                             SEV_HIGH, "BH-JKT-016", "CWE-481",
                                             "Assignment in boolean condition",
                                             "Single '=' used inside condition instead of '=='.",
                                             get_snippet(lines, line_count, toks[k].line));
                            break;
                        }
                    }
                }
            }
        }

        /* Track resource closing `.close()` or `.use {` */
        if ((tok_is(&toks[i], "close") || tok_is(&toks[i], "use")) &&
            i >= 2 && (tok_is(&toks[i - 1], ".") || tok_is(&toks[i - 1], "?.")) &&
            toks[i - 2].type == TOK_IDENT) {
            for (size_t r = 0; r < res_count; r++) {
                if (strcmp(res_vars[r].name, toks[i - 2].text) == 0) {
                    res_vars[r].closed = true;
                }
            }
        }

        /* Function / method calls */
        if (toks[i].type == TOK_IDENT && i + 1 < count && tok_is(&toks[i + 1], "(")) {
            const char *fn = toks[i].text;
            size_t open_p = i + 1;
            size_t close_p = find_matching_paren(toks, count, open_p);
            if (close_p >= count) continue;

            size_t as[MAX_ARGS], ae[MAX_ARGS];
            size_t argc = split_call_args(toks, open_p, close_p, as, ae);
            int line = toks[i].line;
            int col = toks[i].col;
            const char *snip = get_snippet(lines, line_count, line);

            /* Broken TrustManager: checkServerTrusted / checkClientTrusted with empty body */
            if ((strcmp(fn, "checkServerTrusted") == 0 || strcmp(fn, "checkClientTrusted") == 0) &&
                close_p + 2 < count && tok_is(&toks[close_p + 1], "{")) {
                size_t cb = find_matching_brace(toks, count, close_p + 1);
                if (cb == close_p + 2) {
                    finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                                     "BH-JKT-002", "CWE-295",
                                     "Empty X509TrustManager certificate check (trusts all certificates)",
                                     "An empty checkServerTrusted/checkClientTrusted disables TLS certificate verification and enables MITM attacks.",
                                     snip);
                }
            }

            /* Broken HostnameVerifier: verify(...) { return true; } */
            if (strcmp(fn, "verify") == 0 && argc == 2 &&
                close_p + 1 < count && tok_is(&toks[close_p + 1], "{")) {
                size_t cb = find_matching_brace(toks, count, close_p + 1);
                if (cb <= close_p + 5 &&
                    tok_is(&toks[close_p + 2], "return") &&
                    tok_is(&toks[close_p + 3], "true")) {
                    finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                                     "BH-JKT-002", "CWE-295",
                                     "HostnameVerifier unconditionally returns true",
                                     "Returning true without verifying the TLS hostname allows MITM attacks with any valid certificate.",
                                     snip);
                }
            }

            /* WebView onReceivedSslError -> handler.proceed() */
            if (strcmp(fn, "proceed") == 0 && i >= 2 &&
                (tok_is(&toks[i - 1], ".") || tok_is(&toks[i - 1], "?.")) &&
                ci_contains(toks[i - 2].text, "handler")) {
                finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                                 "BH-JKT-002", "CWE-295",
                                 "SslErrorHandler.proceed() bypasses TLS errors",
                                 "Calling handler.proceed() ignores SSL/TLS certificate errors in WebView.",
                                 snip);
            }

            /* Insecure WebView settings */
            if (strcmp(fn, "setJavaScriptEnabled") == 0 && argc == 1 &&
                tok_is(&toks[as[0]], "true")) {
                finding_list_add(findings, rel_path, line, col, SEV_MEDIUM,
                                 "BH-JKT-003", "CWE-79",
                                 "WebView JavaScript enabled",
                                 "setJavaScriptEnabled(true) can expose the app to XSS if untrusted or cleartext URLs are loaded.",
                                 snip);
            } else if ((strcmp(fn, "setAllowFileAccess") == 0 ||
                        strcmp(fn, "setAllowFileAccessFromFileURLs") == 0 ||
                        strcmp(fn, "setAllowUniversalAccessFromFileURLs") == 0) &&
                       argc == 1 && tok_is(&toks[as[0]], "true")) {
                finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                 "BH-JKT-003", "CWE-200",
                                 "Insecure WebView file access enabled",
                                 "Allowing file:// access in WebView can let malicious pages read local app files.",
                                 snip);
            } else if (strcmp(fn, "addJavascriptInterface") == 0) {
                finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                 "BH-JKT-003", "CWE-749",
                                 "WebView addJavascriptInterface() bridge exposed",
                                 "addJavascriptInterface() exposes Java/Kotlin methods to JavaScript; ensure only trusted HTTPS origins are loaded.",
                                 snip);
            } else if (strcmp(fn, "setMixedContentMode") == 0 && argc >= 1) {
                for (size_t k = as[0]; k < ae[0]; k++) {
                    if (tok_is(&toks[k], "MIXED_CONTENT_ALWAYS_ALLOW")) {
                        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                         "BH-JKT-003", "CWE-319",
                                         "WebView allows mixed HTTP/HTTPS content",
                                         "MIXED_CONTENT_ALWAYS_ALLOW lets HTTPS pages load insecure HTTP scripts/resources.",
                                         snip);
                        break;
                    }
                }
            }

            /* SQL Injection: rawQuery / execSQL / executeQuery / executeUpdate */
            if ((strcmp(fn, "rawQuery") == 0 || strcmp(fn, "execSQL") == 0 ||
                 strcmp(fn, "executeQuery") == 0 || strcmp(fn, "executeUpdate") == 0) && argc >= 1) {
                bool has_concat = false;
                for (size_t k = as[0]; k < ae[0]; k++) {
                    if (tok_is(&toks[k], "+")) {
                        has_concat = true;
                        break;
                    }
                    if (is_kotlin && toks[k].type == TOK_STRING && strchr(toks[k].text, '$') != NULL) {
                        has_concat = true;
                        break;
                    }
                }
                if (has_concat) {
                    finding_list_add(findings, rel_path, line, col, SEV_CRITICAL,
                                     "BH-JKT-004", "CWE-89",
                                     "Potential SQL injection via concatenated/interpolated query",
                                     "SQL query appears to concatenate or interpolate variables instead of using parameterized '?' bind arguments.",
                                     snip);
                }
            }

            /* Command injection: Runtime.getRuntime().exec(...) or ProcessBuilder(...) */
            if ((strcmp(fn, "exec") == 0 && i >= 4 && tok_is(&toks[i - 1], ".") &&
                 tok_is(&toks[i - 2], ")") && tok_is(&toks[i - 4], "getRuntime")) ||
                strcmp(fn, "ProcessBuilder") == 0) {
                if (argc >= 1) {
                    bool pure_literal = (ae[0] - as[0] == 1 && toks[as[0]].type == TOK_STRING);
                    if (!pure_literal) {
                        finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                         "BH-JKT-005", "CWE-78",
                                         "Potential OS command injection via Runtime.exec / ProcessBuilder",
                                         "Executing dynamic command arguments risks command injection; validate inputs or use fixed argument arrays.",
                                         snip);
                    }
                }
            }

            /* Weak Crypto */
            if (strcmp(fn, "getInstance") == 0 && argc >= 1 && i >= 2 &&
                tok_is(&toks[i - 1], ".")) {
                if (tok_is(&toks[i - 2], "MessageDigest") && toks[as[0]].type == TOK_STRING &&
                    is_weak_hash_lit(toks[as[0]].text)) {
                    finding_list_add(findings, rel_path, line, col, SEV_MEDIUM,
                                     "BH-JKT-007", "CWE-328",
                                     "Weak hash algorithm (MD5/SHA-1)",
                                     "MD5 and SHA-1 are collision-vulnerable; use SHA-256 or SHA-512.",
                                     snip);
                } else if (tok_is(&toks[i - 2], "Cipher") && toks[as[0]].type == TOK_STRING &&
                           is_weak_cipher_lit(toks[as[0]].text)) {
                    finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                     "BH-JKT-007", "CWE-327",
                                     "Weak or ECB-mode cipher algorithm",
                                     "DES/RC4/ECB mode (including bare \"AES\") is insecure; use \"AES/GCM/NoPadding\".",
                                     snip);
                }
            }

            /* PendingIntent FLAG_MUTABLE */
            if ((strcmp(fn, "getActivity") == 0 || strcmp(fn, "getBroadcast") == 0 ||
                 strcmp(fn, "getService") == 0 || strcmp(fn, "getActivities") == 0) &&
                i >= 2 && tok_is(&toks[i - 1], ".") && tok_is(&toks[i - 2], "PendingIntent")) {
                for (size_t a = 0; a < argc; a++) {
                    for (size_t k = as[a]; k < ae[a]; k++) {
                        if (tok_is(&toks[k], "FLAG_MUTABLE")) {
                            finding_list_add(findings, rel_path, line, col, SEV_MEDIUM,
                                             "BH-JKT-006", "CWE-927",
                                             "Mutable PendingIntent (FLAG_MUTABLE)",
                                             "PendingIntent with FLAG_MUTABLE can have its Intent modified if sent with an implicit Intent; prefer FLAG_IMMUTABLE.",
                                             snip);
                            break;
                        }
                    }
                }
            }

            /* Intent Redirection: track `x = ...getParcelableExtra(...)` & check `startActivity(x)` */
            if (strcmp(fn, "getParcelableExtra") == 0 || strcmp(fn, "getParcelableExtraCompat") == 0) {
                /* Find `var = ...` on same statement */
                for (size_t b = i; b > 0 && i - b <= 8; b--) {
                    if (tok_is(&toks[b], ";") || tok_is(&toks[b], "{") || tok_is(&toks[b], "}")) break;
                    if (tok_is(&toks[b], "=") && b > 0 && toks[b - 1].type == TOK_IDENT) {
                        add_typed_var(parcel_intent_vars, &parcel_intent_count, toks[b - 1].text, depth);
                        break;
                    }
                }
            }
            if ((strcmp(fn, "startActivity") == 0 || strcmp(fn, "startActivityForResult") == 0 ||
                 strcmp(fn, "startService") == 0 || strcmp(fn, "sendBroadcast") == 0) && argc >= 1) {
                bool redirects = false;
                for (size_t k = as[0]; k < ae[0]; k++) {
                    if (tok_is(&toks[k], "getParcelableExtra")) {
                        redirects = true;
                        break;
                    }
                    if (toks[k].type == TOK_IDENT &&
                        has_typed_var(parcel_intent_vars, parcel_intent_count, toks[k].text)) {
                        redirects = true;
                        break;
                    }
                }
                if (redirects) {
                    finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                     "BH-JKT-006", "CWE-926",
                                     "Potential Android Intent redirection",
                                     "Passing an Intent obtained from getParcelableExtra() directly to startActivity/startService/sendBroadcast without validating component/package can allow launching non-exported components.",
                                     snip);
                }
            }

            /* Sensitive data in Android Log.* */
            if ((strcmp(fn, "d") == 0 || strcmp(fn, "v") == 0 || strcmp(fn, "i") == 0 ||
                 strcmp(fn, "w") == 0 || strcmp(fn, "e") == 0) &&
                i >= 2 && tok_is(&toks[i - 1], ".") && tok_is(&toks[i - 2], "Log") && argc >= 2) {
                for (size_t k = as[1]; k < ae[1]; k++) {
                    if (toks[k].type == TOK_IDENT && is_sensitive_log_var(toks[k].text)) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "Sensitive identifier '%s' may be written to Android system logcat.",
                                 toks[k].text);
                        finding_list_add(findings, rel_path, line, col, SEV_MEDIUM,
                                         "BH-JKT-013", "CWE-532",
                                         "Potential sensitive data logged via Log.*",
                                         msg, snip);
                        break;
                    }
                }
            }

            /* Insecure deserialization / dynamic code loading */
            if (strcmp(fn, "readObject") == 0 || strcmp(fn, "DexClassLoader") == 0) {
                finding_list_add(findings, rel_path, line, col, SEV_HIGH,
                                 "BH-JKT-014", "CWE-502",
                                 strcmp(fn, "readObject") == 0
                                     ? "Unsafe Java deserialization via readObject()"
                                     : "Dynamic DEX code loading via DexClassLoader",
                                 strcmp(fn, "readObject") == 0
                                     ? "ObjectInputStream.readObject() on untrusted input can lead to remote code execution."
                                     : "Loading external DEX/APK code at runtime increases tampering and code-injection risk.",
                                 snip);
            }

            /* Track unclosed resources (`Cursor`, `FileInputStream`, `FileOutputStream`, `BufferedReader`) */
            if ((strcmp(fn, "rawQuery") == 0 || strcmp(fn, "query") == 0 ||
                 strcmp(fn, "FileInputStream") == 0 || strcmp(fn, "FileOutputStream") == 0 ||
                 strcmp(fn, "BufferedReader") == 0 ||
                 strcmp(fn, "openFileInput") == 0 || strcmp(fn, "openFileOutput") == 0) &&
                try_with_res_depth != depth) {
                /* Check if chained immediately with `.use {` (Kotlin) */
                bool chained_use = (close_p + 2 < count &&
                                    (tok_is(&toks[close_p + 1], ".") || tok_is(&toks[close_p + 1], "?.")) &&
                                    tok_is(&toks[close_p + 2], "use"));
                if (!chained_use) {
                    /* Find `var = ...` on same statement */
                    for (size_t b = i; b > 0 && i - b <= 8; b--) {
                        if (tok_is(&toks[b], ";") || tok_is(&toks[b], "{") || tok_is(&toks[b], "}")) break;
                        if (tok_is(&toks[b], "=") && b > 0 && toks[b - 1].type == TOK_IDENT) {
                            /* Check if `return var` exists later? Wait: ignore if variable is returned */
                            if (res_count < MAX_TRACKED) {
                                ResourceVar *rv = &res_vars[res_count++];
                                snprintf(rv->name, sizeof(rv->name), "%s", toks[b - 1].text);
                                rv->line = toks[b - 1].line;
                                rv->col = toks[b - 1].col;
                                rv->depth = depth;
                                rv->closed = false;
                                rv->reported = false;
                            }
                            break;
                        }
                    }
                }
            }
        }

        /* Mark resource closed/escaped if returned */
        if (tok_is(&toks[i], "return") && i + 1 < count) {
            for (size_t k = i + 1; k < count && !tok_is(&toks[k], ";") && !tok_is(&toks[k], "}"); k++) {
                if (toks[k].type == TOK_IDENT) {
                    for (size_t r = 0; r < res_count; r++) {
                        if (strcmp(res_vars[r].name, toks[k].text) == 0) {
                            res_vars[r].closed = true;
                        }
                    }
                }
            }
        }
    }

    token_list_free(&tlist);
    free_source_lines(lines, line_count);
    return 0;
}

int analyze_android_file(const char *abs_path,
                         const char *rel_path,
                         SourceKind kind,
                         FindingList *findings) {
    switch (kind) {
        case FILE_MANIFEST:
            return analyze_manifest(abs_path, rel_path, findings);
        case FILE_GRADLE:
            return analyze_gradle(abs_path, rel_path, findings);
        case FILE_JAVA:
        case FILE_KOTLIN:
            return analyze_java_kotlin(abs_path, rel_path, kind, findings);
        default:
            return 0;
    }
}
