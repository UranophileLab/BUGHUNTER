#ifndef BUGHUNT_H
#define BUGHUNT_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    SEV_LOW = 0,
    SEV_MEDIUM = 1,
    SEV_HIGH = 2,
    SEV_CRITICAL = 3
} Severity;

typedef enum {
    FILE_UNKNOWN = 0,
    FILE_C_CPP,
    FILE_JAVA,
    FILE_KOTLIN,
    FILE_MANIFEST,
    FILE_GRADLE
} SourceKind;

typedef struct {
    char *file;
    int line;
    int col;
    Severity severity;
    char *rule_id;
    char *cwe;
    char *title;
    char *message;
    char *snippet;
} Finding;

typedef struct {
    Finding *items;
    size_t count;
    size_t capacity;
    size_t counts_by_sev[4];
    size_t files_scanned;
    size_t lines_scanned;
} FindingList;

typedef struct {
    const char *target;
    Severity min_severity;
    bool json_output;
    bool no_color;
    bool keep_clone;
    bool verbose;
    const char *branch;
} Options;

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_KEYWORD,
    TOK_NUMBER,
    TOK_STRING,
    TOK_CHAR,
    TOK_PUNCT,
    TOK_PREPROC
} TokType;

typedef struct {
    TokType type;
    char *text;
    int line;
    int col;
} Token;

typedef struct {
    Token *items;
    size_t count;
    size_t capacity;
} TokenList;

/* findings.c */
void finding_list_init(FindingList *list);
void finding_list_add(FindingList *list,
                      const char *file,
                      int line,
                      int col,
                      Severity sev,
                      const char *rule_id,
                      const char *cwe,
                      const char *title,
                      const char *message,
                      const char *snippet);
void finding_list_free(FindingList *list);
const char *severity_to_str(Severity sev);
void print_report_text(const FindingList *list, const Options *opts, const char *target);
void print_report_json(const FindingList *list, const Options *opts, const char *target);

/* git_clone.c */
bool is_local_directory(const char *path);
int git_clone_repo(const char *url, const char *dest_dir, const char *branch, bool verbose);
int remove_dir_recursive(const char *path);

/* fs_walk.c */
int walk_repo_files(const char *root_dir, char ***out_files, size_t *out_count);
void free_file_list(char **files, size_t count);
bool is_cpp_file(const char *path);
SourceKind detect_source_kind(const char *path);

/* lexer.c */
int tokenize_file(const char *path,
                  TokenList *out_tokens,
                  char ***out_lines,
                  size_t *out_line_count);
int read_source_lines(const char *path,
                      char **out_buf,
                      size_t *out_buf_len,
                      char ***out_lines,
                      size_t *out_line_count);
void token_list_free(TokenList *list);
void free_source_lines(char **lines, size_t count);

/* analyzer.c (C / C++) */
int analyze_file(const char *abs_path,
                 const char *rel_path,
                 FindingList *findings);

/* android_analyzer.c (Java / Kotlin / AndroidManifest.xml / Gradle) */
int analyze_android_file(const char *abs_path,
                         const char *rel_path,
                         SourceKind kind,
                         FindingList *findings);

#endif /* BUGHUNT_H */
