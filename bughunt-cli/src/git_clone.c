#include "bughunt.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

bool is_local_directory(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return S_ISDIR(st.st_mode);
}

static bool is_safe_git_url(const char *url) {
    if (!url || !url[0]) return false;
    /* Prevent git argument injection (e.g., --upload-pack=...) */
    if (url[0] == '-') return false;

    /* Reject control characters or whitespace */
    for (const unsigned char *p = (const unsigned char *)url; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return false;
    }

    if (strncmp(url, "https://", 8) == 0 ||
        strncmp(url, "http://", 7) == 0 ||
        strncmp(url, "git://", 6) == 0 ||
        strncmp(url, "ssh://", 6) == 0 ||
        strncmp(url, "file://", 7) == 0 ||
        strncmp(url, "git@", 4) == 0) {
        return true;
    }

    /* Also allow SCP-style user@host:repo.git or local git repo path */
    if (is_local_directory(url)) return true;

    const char *at = strchr(url, '@');
    const char *colon = strchr(url, ':');
    if (at && colon && colon > at) return true;

    return false;
}

int git_clone_repo(const char *url, const char *dest_dir, const char *branch, bool verbose) {
    if (!is_safe_git_url(url)) {
        fprintf(stderr, "Error: Invalid or unsafe git URL/path: '%s'\n", url ? url : "(null)");
        return -1;
    }
    if (branch && branch[0] == '-') {
        fprintf(stderr, "Error: Invalid branch name: '%s'\n", branch);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }

    if (pid == 0) {
        /* Child process */
        if (!verbose) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDOUT_FILENO);
                close(devnull);
            }
        }

        const char *argv[12];
        int idx = 0;
        argv[idx++] = "git";
        argv[idx++] = "clone";
        argv[idx++] = "--depth";
        argv[idx++] = "1";
        if (!verbose) {
            argv[idx++] = "--quiet";
        }
        if (branch && branch[0]) {
            argv[idx++] = "--branch";
            argv[idx++] = branch;
        }
        argv[idx++] = "--";
        argv[idx++] = url;
        argv[idx++] = dest_dir;
        argv[idx] = NULL;

        execvp("git", (char *const *)argv);
        perror("execvp(git)");
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            perror("waitpid");
            return -1;
        }
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "Error: git clone failed (exit code %d)\n",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

int remove_dir_recursive(const char *path) {
    if (!path || !path[0]) return -1;

    struct stat st;
    if (lstat(path, &st) != 0) {
        return -1;
    }

    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }

    DIR *dir = opendir(path);
    if (!dir) return -1;

    struct dirent *entry;
    int rc = 0;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        size_t len = strlen(path) + 1 + strlen(entry->d_name) + 1;
        char *child = malloc(len);
        if (!child) {
            rc = -1;
            break;
        }
        snprintf(child, len, "%s/%s", path, entry->d_name);
        if (remove_dir_recursive(child) != 0) {
            rc = -1;
        }
        free(child);
    }
    closedir(dir);

    if (rmdir(path) != 0) rc = -1;
    return rc;
}
