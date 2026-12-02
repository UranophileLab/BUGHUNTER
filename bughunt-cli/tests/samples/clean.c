#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Clean reference file:
 * Comments mentioning gets(), strcpy(), malloc(), x / 0 must NOT trigger findings.
 */
static int helper_val(void) {
    return 1;
}

char *clean_alloc_and_return(size_t n) {
    const char *msg = "gets(buf); strcpy(a, b); printf(user);";
    (void)msg;

    if (n == 0 || n > 1024) return NULL;
    char *p = malloc(n);
    if (!p) {
        return NULL;
    }
    memset(p, 0, n);
    return p;
}

int clean_early_exit_free(int err) {
    char *buf = malloc(128);
    if (!buf) return -1;

    if (err) {
        free(buf);
        return -1;
    }

    buf[0] = 'x';
    free(buf);
    buf = NULL;

    int x = 0;
    if ((x = helper_val()) != 0) {
        do {
            x--;
        } while (x > 0);
    }
    return 0;
}
