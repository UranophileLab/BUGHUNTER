#include "bughunt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len + 1);
    return copy;
}

static char *trim_snippet(const char *s) {
    if (!s) return dup_str("");
    while (*s == ' ' || *s == '\t') s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' ' || s[len - 1] == '\t')) {
        len--;
    }
    if (len > 140) len = 140;
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

void finding_list_init(FindingList *list) {
    memset(list, 0, sizeof(*list));
}

void finding_list_add(FindingList *list,
                      const char *file,
                      int line,
                      int col,
                      Severity sev,
                      const char *rule_id,
                      const char *cwe,
                      const char *title,
                      const char *message,
                      const char *snippet) {
    if (!list) return;
    if (list->count == list->capacity) {
        size_t new_cap = list->capacity == 0 ? 32 : list->capacity * 2;
        Finding *new_items = realloc(list->items, new_cap * sizeof(Finding));
        if (!new_items) return;
        list->items = new_items;
        list->capacity = new_cap;
    }

    Finding *f = &list->items[list->count++];
    f->file = dup_str(file ? file : "<unknown>");
    f->line = line;
    f->col = col;
    f->severity = sev;
    f->rule_id = dup_str(rule_id ? rule_id : "BH-000");
    f->cwe = dup_str(cwe ? cwe : "");
    f->title = dup_str(title ? title : "Issue");
    f->message = dup_str(message ? message : "");
    f->snippet = trim_snippet(snippet);

    if ((int)sev >= 0 && (int)sev <= 3) {
        list->counts_by_sev[sev]++;
    }
}

void finding_list_free(FindingList *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].file);
        free(list->items[i].rule_id);
        free(list->items[i].cwe);
        free(list->items[i].title);
        free(list->items[i].message);
        free(list->items[i].snippet);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

const char *severity_to_str(Severity sev) {
    switch (sev) {
        case SEV_CRITICAL: return "CRITICAL";
        case SEV_HIGH:     return "HIGH";
        case SEV_MEDIUM:   return "MEDIUM";
        case SEV_LOW:      return "LOW";
        default:           return "UNKNOWN";
    }
}

static const char *sev_color(Severity sev, bool use_color) {
    if (!use_color) return "";
    switch (sev) {
        case SEV_CRITICAL: return "\033[1;31m";
        case SEV_HIGH:     return "\033[0;31m";
        case SEV_MEDIUM:   return "\033[0;33m";
        case SEV_LOW:      return "\033[0;36m";
        default:           return "";
    }
}

void print_report_text(const FindingList *list, const Options *opts, const char *target) {
    bool color = opts && !opts->no_color;
    const char *rst = color ? "\033[0m" : "";
    const char *bold = color ? "\033[1m" : "";
    const char *dim = color ? "\033[2m" : "";

    printf("\n%s=== BugHunt Static Analysis Report ===%s\n", bold, rst);
    printf("Target        : %s\n", target ? target : "(unknown)");
    printf("Files scanned : %zu\n", list->files_scanned);
    printf("Lines scanned : %zu\n\n", list->lines_scanned);

    size_t shown = 0;
    for (size_t i = 0; i < list->count; i++) {
        const Finding *f = &list->items[i];
        if (opts && f->severity < opts->min_severity) continue;
        shown++;

        printf("%s[%s]%s %s%s%s (%s%s%s) %s:%d:%d\n",
               sev_color(f->severity, color),
               severity_to_str(f->severity),
               rst,
               bold, f->title, rst,
               f->rule_id,
               (f->cwe && f->cwe[0]) ? ", " : "",
               (f->cwe && f->cwe[0]) ? f->cwe : "",
               f->file, f->line, f->col);
        printf("  %s\n", f->message);
        if (f->snippet && f->snippet[0]) {
            printf("  %s> %s%s\n", dim, f->snippet, rst);
        }
        printf("\n");
    }

    if (shown == 0) {
        printf("No bugs found matching severity >= %s.\n\n",
               severity_to_str(opts ? opts->min_severity : SEV_LOW));
    }

    printf("%sSummary:%s %zu total findings "
           "(CRITICAL: %zu, HIGH: %zu, MEDIUM: %zu, LOW: %zu)\n",
           bold, rst,
           list->count,
           list->counts_by_sev[SEV_CRITICAL],
           list->counts_by_sev[SEV_HIGH],
           list->counts_by_sev[SEV_MEDIUM],
           list->counts_by_sev[SEV_LOW]);
}

static void print_json_escaped(const char *s) {
    putchar('"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
                case '"':  printf("\\\""); break;
                case '\\': printf("\\\\"); break;
                case '\b': printf("\\b"); break;
                case '\f': printf("\\f"); break;
                case '\n': printf("\\n"); break;
                case '\r': printf("\\r"); break;
                case '\t': printf("\\t"); break;
                default:
                    if (*p < 0x20) {
                        printf("\\u%04x", *p);
                    } else {
                        putchar(*p);
                    }
                    break;
            }
        }
    }
    putchar('"');
}

void print_report_json(const FindingList *list, const Options *opts, const char *target) {
    printf("{\n");
    printf("  \"target\": ");
    print_json_escaped(target ? target : "");
    printf(",\n");
    printf("  \"files_scanned\": %zu,\n", list->files_scanned);
    printf("  \"lines_scanned\": %zu,\n", list->lines_scanned);
    printf("  \"summary\": {\n");
    printf("    \"total\": %zu,\n", list->count);
    printf("    \"critical\": %zu,\n", list->counts_by_sev[SEV_CRITICAL]);
    printf("    \"high\": %zu,\n", list->counts_by_sev[SEV_HIGH]);
    printf("    \"medium\": %zu,\n", list->counts_by_sev[SEV_MEDIUM]);
    printf("    \"low\": %zu\n", list->counts_by_sev[SEV_LOW]);
    printf("  },\n");
    printf("  \"findings\": [\n");

    bool first = true;
    for (size_t i = 0; i < list->count; i++) {
        const Finding *f = &list->items[i];
        if (opts && f->severity < opts->min_severity) continue;
        if (!first) printf(",\n");
        first = false;

        printf("    {\n");
        printf("      \"severity\": ");
        print_json_escaped(severity_to_str(f->severity));
        printf(",\n      \"rule_id\": ");
        print_json_escaped(f->rule_id);
        printf(",\n      \"cwe\": ");
        print_json_escaped(f->cwe);
        printf(",\n      \"title\": ");
        print_json_escaped(f->title);
        printf(",\n      \"file\": ");
        print_json_escaped(f->file);
        printf(",\n      \"line\": %d,\n", f->line);
        printf("      \"col\": %d,\n", f->col);
        printf("      \"message\": ");
        print_json_escaped(f->message);
        printf(",\n      \"snippet\": ");
        print_json_escaped(f->snippet);
        printf("\n    }");
    }
    printf("\n  ]\n}\n");
}
