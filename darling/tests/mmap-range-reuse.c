// Address space that was unmapped can be used again: maps 1 TiB many times, more than there is in total.
// Passes on macOS (arm64). Prints PASS.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

int main(void) {
    const size_t size = (size_t)1 << 40;

    for (int i = 0; i < 1000; i++) {
        void *p = mmap(NULL, size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (p == MAP_FAILED) {
            printf("FAIL mapping %d: %s\n", i, strerror(errno));
            return 1;
        }
        if (munmap(p, size) != 0) {
            printf("FAIL unmapping %d: %s\n", i, strerror(errno));
            return 1;
        }
    }
    puts("PASS");
    return 0;
}
