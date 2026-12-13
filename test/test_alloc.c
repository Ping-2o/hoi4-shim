// Offline test for the mimalloc zone installed by the shim.
//
// Run through the shim (DYLD_INSERT_LIBRARIES=shim.dylib), so
// malloc_default_zone() is the mimalloc zone.  Exercises:
//   * allocate/free in our zone with content checks
//   * a pointer from our zone released by system free()
//   * a pointer from a foreign zone released through our zone
//   * size/realloc of foreign pointers through our zone
//   * concurrent allocation from several pthreads
//   * an alloc/free-heavy loop

#define _DARWIN_C_SOURCE

#include <mach/mach.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static void fill(unsigned char *p, size_t n, unsigned seed) {
    for (size_t i = 0; i < n; i++)
        p[i] = (unsigned char)(seed + i * 31u);
}

static int verify(const unsigned char *p, size_t n, unsigned seed) {
    for (size_t i = 0; i < n; i++)
        if (p[i] != (unsigned char)(seed + i * 31u))
            return 0;
    return 1;
}

// ---------------------------------------------------------------------------
// threads
// ---------------------------------------------------------------------------

#define THREADS 4
#define THREAD_ITERS 3000

static void *thread_worker(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    unsigned r = seed;
    for (int i = 0; i < THREAD_ITERS; i++) {
        r = r * 1103515245u + 12345u;
        size_t n = 1 + (r % 2048);
        unsigned char *p = (unsigned char *)malloc(n);
        if (!p) {
            failures++;
            return NULL;
        }
        fill(p, n, seed + (unsigned)i);
        if (!verify(p, n, seed + (unsigned)i))
            failures++;
        free(p);
    }
    return NULL;
}

// ---------------------------------------------------------------------------

int main(void) {
    malloc_zone_t *def = malloc_default_zone();
    printf("default zone = %s\n", def && def->zone_name ? def->zone_name : "?");
    CHECK(def != NULL);
    if (!def || !def->zone_name || strcmp(def->zone_name, "mimalloc") != 0) {
        // HOI4_SHIM_MIMALLOC=0: nothing to test, the system zone is in charge.
        printf("alloc test: SKIP (mimalloc zone not installed)\n");
        return 0;
    }

    // 1. allocate / free in our zone, checking contents.
    static const size_t sizes[] = { 1, 15, 16, 17, 100, 255, 256, 257,
                                    1000, 4096, 65536, 1 << 20 };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        unsigned char *p = (unsigned char *)malloc(sizes[i]);
        CHECK(p != NULL);
        if (!p)
            continue;
        fill(p, sizes[i], (unsigned)i);
        CHECK(verify(p, sizes[i], (unsigned)i));
        CHECK(malloc_size(p) >= sizes[i]);
        free(p);
    }

    // 2. our pointer released through plain system free() (zone routed).
    {
        size_t n = 128;
        unsigned char *p = (unsigned char *)malloc(n);
        CHECK(p != NULL);
        fill(p, n, 7);
        CHECK(verify(p, n, 7));
        free(p);
    }

    // 3. our pointer resized through our zone.
    {
        unsigned char *p = (unsigned char *)malloc(64);
        CHECK(p != NULL);
        fill(p, 64, 9);
        p = (unsigned char *)malloc_zone_realloc(def, p, 4096);
        CHECK(p != NULL);
        CHECK(verify(p, 64, 9));
        free(p);
    }

    // A foreign zone: the system allocator, not ours.  A freshly created zone
    // is not discoverable by malloc_zone_from_ptr() (no claimed_address), so
    // use the registered DefaultMallocZone instead.
    malloc_zone_t *foreign = NULL;
    {
        vm_address_t *zones = NULL;
        unsigned count = 0;
        if (malloc_get_all_zones(mach_task_self(), NULL, &zones, &count) ==
                KERN_SUCCESS && zones) {
            for (unsigned i = 0; i < count; i++) {
                malloc_zone_t *z = (malloc_zone_t *)zones[i];
                if (z && z != def && z->zone_name &&
                    strcmp(z->zone_name, "DefaultMallocZone") == 0) {
                    foreign = z;
                    break;
                }
            }
        }
    }
    CHECK(foreign != NULL);
    CHECK(foreign != def);

    // 4. pointer from system malloc freed through our zone.
    {
        size_t n = 256;
        unsigned char *p = (unsigned char *)malloc_zone_malloc(foreign, n);
        CHECK(p != NULL);
        // The pointer must not be attributed to our zone.  (The owner a
        // libmalloc sub-zone reports is not necessarily the zone we asked.)
        CHECK(malloc_zone_from_ptr(p) != def);
        fill(p, n, 11);
        CHECK(verify(p, n, 11));
        CHECK(malloc_size(p) >= n);          // system size
        malloc_zone_free(def, p);           // foreign free through our zone
    }

    // 5. foreign pointer resized through our zone.
    {
        unsigned char *p = (unsigned char *)malloc_zone_malloc(foreign, 64);
        CHECK(p != NULL);
        fill(p, 64, 13);
        void *q = malloc_zone_realloc(def, p, 1024);
        CHECK(q != NULL);
        if (q) {
            CHECK(verify((unsigned char *)q, 64, 13));
            malloc_zone_free(malloc_zone_from_ptr(q), q);
        } else {
            malloc_zone_free(foreign, p);
        }
    }

    // 6. batch free mixing our pointers and foreign pointers through our zone.
    {
        void *batch[4];
        batch[0] = malloc(32);
        batch[1] = malloc_zone_malloc(foreign, 32);
        batch[2] = malloc(64);
        batch[3] = malloc_zone_malloc(foreign, 64);
        for (int i = 0; i < 4; i++)
            CHECK(batch[i] != NULL);
        malloc_zone_batch_free(def, batch, 4);
        for (int i = 0; i < 4; i++)
            CHECK(batch[i] == NULL);
    }

    // 7. concurrent allocation from several pthreads.
    {
        pthread_t th[THREADS];
        for (int i = 0; i < THREADS; i++)
            CHECK(pthread_create(&th[i], NULL, thread_worker,
                                 (void *)(uintptr_t)(i + 1)) == 0);
        for (int i = 0; i < THREADS; i++)
            pthread_join(th[i], NULL);
    }

    // 8. alloc/free-heavy loop.
    {
        enum { SLOTS = 64 };
        unsigned char *slots[SLOTS] = { 0 };
        size_t lens[SLOTS] = { 0 };
        unsigned seeds[SLOTS] = { 0 };
        unsigned r = 12345;
        for (int i = 0; i < 200000; i++) {
            r = r * 1664525u + 1013904223u;
            int k = (int)(r % SLOTS);
            if (slots[k]) {
                CHECK(verify(slots[k], lens[k], seeds[k]));
                free(slots[k]);
            }
            size_t n = 1 + (r % 4096);
            slots[k] = (unsigned char *)malloc(n);
            CHECK(slots[k] != NULL);
            if (!slots[k])
                continue;
            lens[k] = n;
            seeds[k] = (unsigned)k + (unsigned)i;
            fill(slots[k], n, seeds[k]);
        }
        for (int k = 0; k < SLOTS; k++)
            free(slots[k]);
    }


    if (failures) {
        fprintf(stderr, "alloc test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("alloc test: PASS\n");
    return 0;
}
