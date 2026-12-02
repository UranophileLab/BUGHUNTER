#include "bughunt.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} FileVec;

static bool ends_with_ci(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (slen < suflen) return false;
    const char *p = str + slen - suflen;
    for (size_t i = 0; i < suflen; i++) {
        char a = p[i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static const char *base_name(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

SourceKind detect_source_kind(const char *path) {
    if (!path) return FILE_UNKNOWN;
    const char *name = base_name(path);

    if (strcmp(name, "AndroidManifest.xml") == 0) {
        return FILE_MANIFEST;
    }
    if (ends_with_ci(name, ".gradle") || ends_with_ci(name, ".gradle.kts")) {
        return FILE_GRADLE;
    }
    if (ends_with_ci(name, ".java")) {
        return FILE_JAVA;
    }
    if (ends_with_ci(name, ".kt")) {
        return FILE_KOTLIN;
    }
    if (ends_with_ci(name, ".c") ||
        ends_with_ci(name, ".h") ||
        ends_with_ci(name, ".cpp") ||
        ends_with_ci(name, ".cc") ||
        ends_with_ci(name, ".cxx") ||
        ends_with_ci(name, ".hpp") ||
        ends_with_ci(name, ".hh") ||
        ends_with_ci(name, ".hxx")) {
        return FILE_C_CPP;
    }
    return FILE_UNKNOWN;
}

bool is_cpp_file(const char *path) {
    if (!path) return false;
    return ends_with_ci(path, ".cpp") ||
           ends_with_ci(path, ".cc") ||
           ends_with_ci(path, ".cxx") ||
           ends_with_ci(path, ".hpp") ||
           ends_with_ci(path, ".hh") ||
           ends_with_ci(path, ".hxx");
}

static bool should_skip_dir(const char *name) {
    return strcmp(name, ".git") == 0 ||
           strcmp(name, ".svn") == 0 ||
           strcmp(name, ".hg") == 0 ||
           strcmp(name, ".gradle") == 0 ||
           strcmp(name, "build") == 0 ||
           strcmp(name, "node_modules") == 0 ||
           strcmp(name, "cmake-build-debug") == 0 ||
           strcmp(name, "cmake-build-release") == 0 ||
           strcmp(name, ".idea") == 0 ||
           strcmp(name, ".vscode") == 0;
}

static int file_vec_push(FileVec *vec, const char *path) {
    if (vec->count == vec->capacity) {
        size_t new_cap = vec->capacity == 0 ? 64 : vec->capacity * 2;
        char **new_items = realloc(vec->items, new_cap * sizeof(char *));
        if (!new_items) return -1;
        vec->items = new_items;
        vec->capacity = new_cap;
    }
    size_t len = strlen(path);
    char *copy = malloc(len + 1);
    if (!copy) return -1;
    memcpy(copy, path, len + 1);
    vec->items[vec->count++] = copy;
    return 0;
}

static int walk_dir(const char *dir_path, FileVec *vec) {
    DIR *dir = opendir(dir_path);
    if (!dir) return -1;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        size_t len = strlen(dir_path) + 1 + strlen(entry->d_name) + 1;
        char *full = malloc(len);
        if (!full) {
            closedir(dir);
            return -1;
        }
        snprintf(full, len, "%s/%s", dir_path, entry->d_name);

        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                if (!should_skip_dir(entry->d_name)) {
                    walk_dir(full, vec);
                }
            } else if (S_ISREG(st.st_mode)) {
                if (detect_source_kind(entry->d_name) != FILE_UNKNOWN) {
                    file_vec_push(vec, full);
                }
            }
        }
        free(full);
    }

    closedir(dir);
    return 0;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

int walk_repo_files(const char *root_dir, char ***out_files, size_t *out_count) {
    FileVec vec = {0};
    if (walk_dir(root_dir, &vec) != 0) {
        free_file_list(vec.items, vec.count);
        return -1;
    }
    if (vec.count > 1) {
        qsort(vec.items, vec.count, sizeof(char *), cmp_str_ptr);
    }
    *out_files = vec.items;
    *out_count = vec.count;
    return 0;
}

void free_file_list(char **files, size_t count) {
    if (!files) return;
    for (size_t i = 0; i < count; i++) {
        free(files[i]);
    }
    free(files);
}
