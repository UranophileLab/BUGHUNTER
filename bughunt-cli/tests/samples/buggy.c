#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void unsafe_funcs(char *user_input, char *dst_ptr) {
    char buf[10];
    gets(buf);
    strcpy(buf, user_input);
    sprintf(buf, "%s", user_input);
    scanf("%s", buf);
    system(user_input);
    mktemp("/tmp/bhXXXXXX");
    printf(user_input);
    memset(dst_ptr, 0, sizeof(dst_ptr));
}

void memory_bugs(int flag, size_t n) {
    char *p = malloc(64);
    p[0] = 'A'; /* unchecked malloc NULL deref */

    if (flag) {
        return; /* leaks p */
    }

    p = realloc(p, 128); /* direct realloc assignment */
    if (!p) return;

    free(p);
    p[1] = 'B'; /* use-after-free */
    free(p);    /* double free */

    char *leaked = malloc(n * 4); /* unchecked mul in malloc + leak at scope exit */
    (void)leaked;
}

int *dangling_stack(void) {
    int local = 42;
    return &local;
}

void bounds_and_logic(int x, size_t u) {
    int arr[10];
    for (int i = 0; i <= 10; i++) {
        arr[i] = i;
    }
    arr[10] = 99;

    if (u < 0) {
        return;
    }
    if (x = 5) {
        x = x / 0;
    }
    if (x > 1);
    if (x & 0x01 == 1) {
        return;
        x = 7; /* unreachable */
    }
}
