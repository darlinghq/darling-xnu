// An arm64 process gets no memory below 4 GiB, also when it asks for it with a hint.
// Passes on macOS (arm64). Prints PASS.
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define LOWEST 0x100000000ull

static int failures;

static void check(int condition, const char *what, uint64_t hint, uint64_t size, uint64_t address) {
    if (!condition) {
        printf("FAIL %s: hint %#llx, size %#llx, address %#llx\n", what, (unsigned long long)hint,
            (unsigned long long)size, (unsigned long long)address);
        failures++;
    }
}

int main(void) {
    const uint64_t page = (uint64_t)getpagesize();
    const uint64_t hints[] = {page, 0x5e000000, 0x80000000, 0xe0000000, LOWEST - page};
    const uint64_t sizes[] = {page, 0x100000, 0x800000};

    FILE *file = tmpfile();
    if (file == NULL || ftruncate(fileno(file), 0x800000) != 0) {
        perror("temporary file");
        return 1;
    }

    for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); i++) {
        for (size_t j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
            const uint64_t hint = hints[i], size = sizes[j];

            const struct { const char *what; int flags, fd; } kinds[] = {
                {"mmap", MAP_ANON | MAP_PRIVATE, -1},
                {"shared mmap", MAP_ANON | MAP_SHARED, -1},
                {"mmap of a file", MAP_PRIVATE, fileno(file)},
            };
            for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
                char *p = mmap((void *)hint, size, PROT_READ | PROT_WRITE, kinds[k].flags, kinds[k].fd, 0);
                check(p != MAP_FAILED && (uint64_t)p >= LOWEST, kinds[k].what, hint, size, (uint64_t)p);
                if (p != MAP_FAILED) {
                    p[0] = p[size - 1] = 1;
                    munmap(p, size);
                }
            }

            for (int aligned = 0; aligned < 2; aligned++) {
                const mach_vm_offset_t mask = aligned ? 0x7fffff : 0;
                mach_vm_address_t address = hint;
                kern_return_t result = mach_vm_map(mach_task_self(), &address, size, mask, VM_FLAGS_ANYWHERE,
                    MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_DEFAULT, VM_PROT_ALL, VM_INHERIT_DEFAULT);
                check(result == KERN_SUCCESS && address >= LOWEST && (address & mask) == 0, "mach_vm_map",
                    hint, size, result == KERN_SUCCESS ? address : (uint64_t)result);
                if (result == KERN_SUCCESS) {
                    ((char *)address)[size - 1] = 1;
                    mach_vm_deallocate(mach_task_self(), address, size);
                }
            }
        }
    }

    // malloc chooses hints itself, at random for each process.
    for (size_t size = 16; size <= 0x100000; size *= 4) {
        for (int i = 0; i < 200; i++) {
            const uint64_t address = (uint64_t)malloc(size);
            if (address < LOWEST) {
                check(0, "malloc", 0, size, address);
                break;
            }
        }
    }

    puts(failures ? "FAILED" : "PASS");
    return failures != 0;
}
