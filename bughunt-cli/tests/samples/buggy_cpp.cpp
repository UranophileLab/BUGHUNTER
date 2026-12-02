#include <cstdlib>

void cpp_mismatches() {
    int *arr = new int[10];
    delete arr; /* should be delete[] */

    int *c_mem = (int *)std::malloc(sizeof(int));
    if (!c_mem) return;
    delete c_mem; /* malloc with delete */

    int *cpp_mem = new int;
    free(cpp_mem); /* new with free */
}
