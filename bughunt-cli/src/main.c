#include "bughunt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [OPTIONS] <gitlink|local_dir>\n\n"
            "BugHunt - C/C++ & Android (Java/Kotlin/Manifest) Static Bug & Security Scanner\n\n"
            "Options:\n"
            "  -b, --branch <name>       Clone a specific branch/tag\n"
            "  -s, --severity <level>    Minimum severity: low, medium, high, critical (default: low)\n"
            "  -j, --json                Output report in JSON format\n"
            "  -k, --keep                Keep temporary cloned directory after scanning\n"
            "      --no-color            Disable ANSI color output\n"
            "  -v, --verbose             Verbose output (show git clone progress & files)\n"
            "  -h, --help                Show this help message\n\n"
            "Examples:\n"
            "  %s https://github.com/user/repo.git\n"
            "  %s -s high --json https://github.com/user/repo.git\n"
            "  %s ./path/to/local/c-project\n",
            prog, prog, prog, prog);
}

static bool parse_severity(const char *s, Severity *out) {
    if (!s) return false;
    if (strcmp(s, "low") == 0 || strcmp(s, "LOW") == 0) {
        *out = SEV_LOW;
        return true;
    }
    if (strcmp(s, "medium") == 0 || strcmp(s, "MEDIUM") == 0 || strcmp(s, "med") == 0) {
        *out = SEV_MEDIUM;
        return true;
    }
    if (strcmp(s, "high") == 0 || strcmp(s, "HIGH") == 0) {
        *out = SEV_HIGH;
        return true;
    }
    if (strcmp(s, "critical") == 0 || strcmp(s, "CRITICAL") == 0 || strcmp(s, "crit") == 0) {
        *out = SEV_CRITICAL;
        return true;
    }
    return false;
}

static const char *make_rel_path(const char *root_dir, const char *abs_path) {
    size_t rlen = strlen(root_dir);
    if (strncmp(abs_path, root_dir, rlen) == 0) {
        const char *p = abs_path + rlen;
        while (*p == '/') p++;
        return *p ? p : abs_path;
    }
    return abs_path;
}

int main(int argc, char *argv[]) {
    Options opts;
    memset(&opts, 0, sizeof(opts));
    opts.min_severity = SEV_LOW;
    if (!isatty(STDOUT_FILENO)) {
        opts.no_color = true;
    }

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(arg, "-j") == 0 || strcmp(arg, "--json") == 0) {
            opts.json_output = true;
        } else if (strcmp(arg, "-k") == 0 || strcmp(arg, "--keep") == 0) {
            opts.keep_clone = true;
        } else if (strcmp(arg, "--no-color") == 0) {
            opts.no_color = true;
        } else if (strcmp(arg, "-v") == 0 || strcmp(arg, "--verbose") == 0) {
            opts.verbose = true;
        } else if (strcmp(arg, "-b") == 0 || strcmp(arg, "--branch") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: %s requires an argument\n", arg);
                return 2;
            }
            opts.branch = argv[++i];
        } else if (strcmp(arg, "-s") == 0 || strcmp(arg, "--severity") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: %s requires an argument\n", arg);
                return 2;
            }
            if (!parse_severity(argv[++i], &opts.min_severity)) {
                fprintf(stderr, "Error: Invalid severity '%s' (use low|medium|high|critical)\n", argv[i]);
                return 2;
            }
        } else if (arg[0] == '-') {
            fprintf(stderr, "Error: Unknown option '%s'\n", arg);
            print_usage(argv[0]);
            return 2;
        } else if (!opts.target) {
            opts.target = arg;
        } else {
            fprintf(stderr, "Error: Unexpected extra argument '%s'\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (!opts.target) {
        print_usage(argv[0]);
        return 2;
    }

    char tmp_template[] = "/tmp/bughunt_XXXXXX";
    const char *scan_dir = NULL;
    bool cloned = false;

    if (is_local_directory(opts.target)) {
        scan_dir = opts.target;
        if (opts.verbose && !opts.json_output) {
            fprintf(stderr, "Scanning local directory: %s\n", scan_dir);
        }
    } else {
        if (!mkdtemp(tmp_template)) {
            perror("mkdtemp");
            return 1;
        }
        if (!opts.json_output) {
            fprintf(stderr, "Cloning %s ...\n", opts.target);
        }
        if (git_clone_repo(opts.target, tmp_template, opts.branch, opts.verbose) != 0) {
            remove_dir_recursive(tmp_template);
            return 1;
        }
        scan_dir = tmp_template;
        cloned = true;
    }

    char **files = NULL;
    size_t file_count = 0;
    if (walk_repo_files(scan_dir, &files, &file_count) != 0) {
        fprintf(stderr, "Error: Failed to walk directory '%s'\n", scan_dir);
        if (cloned && !opts.keep_clone) remove_dir_recursive(tmp_template);
        return 1;
    }

    FindingList findings;
    finding_list_init(&findings);

    for (size_t i = 0; i < file_count; i++) {
        const char *rel = make_rel_path(scan_dir, files[i]);
        SourceKind kind = detect_source_kind(files[i]);
        if (opts.verbose && !opts.json_output) {
            fprintf(stderr, "  Analyzing %s\n", rel);
        }
        if (kind == FILE_C_CPP) {
            analyze_file(files[i], rel, &findings);
        } else if (kind != FILE_UNKNOWN) {
            analyze_android_file(files[i], rel, kind, &findings);
        }
    }

    if (opts.json_output) {
        print_report_json(&findings, &opts, opts.target);
    } else {
        print_report_text(&findings, &opts, opts.target);
    }

    if (cloned) {
        if (opts.keep_clone) {
            if (!opts.json_output) {
                fprintf(stderr, "Kept cloned repository at: %s\n", tmp_template);
            }
        } else {
            remove_dir_recursive(tmp_template);
        }
    }

    size_t total_matching = 0;
    for (size_t i = 0; i < findings.count; i++) {
        if (findings.items[i].severity >= opts.min_severity) {
            total_matching++;
        }
    }

    finding_list_free(&findings);
    free_file_list(files, file_count);

    /* Exit 10 if findings found (useful for CI), 0 if clean */
    return total_matching > 0 ? 10 : 0;
}
