// hoi4-shim allocation layer: install the mimalloc malloc zone as the process
// default zone and make it safe to mix with the system allocator in both
// directions.
//
// Foreign-pointer strategy
// ------------------------
// The zone's free/size/realloc/free_definite_size/batch_free entry points are
// wrapped:
//   * pointer inside the mimalloc heap  (mi_is_in_heap_region) -> mimalloc
//   * anything else                     -> the zone that owns the pointer
//                                          (registry scan + claimed_address),
//                                          else the default zone saved before
//                                          install
// Allocating entry points go to mimalloc.  malloc/calloc/realloc/free (and
// malloc_default_zone) are interposed as well, since on current macOS
// registering a zone does not redirect malloc() (see below).
//
// That makes
//   free(mimalloc_ptr)                 safe (libmalloc routes by pointer/zone)
//   malloc_zone_free(our_zone, foreign) safe (wrapper forwards to owner)
//   malloc_size(foreign)               safe (wrapper forwards to owner)
//   realloc(foreign)                   safe (owner reallocs, or copy + free)
//
// Env knobs:
//   HOI4_SHIM_MIMALLOC=0|1         install the zone (default 1)
//   HOI4_SHIM_MIMALLOC_STATS=1     print allocation counters / heap stats at exit

#define _DARWIN_C_SOURCE

#include <mach/mach.h>
#include <malloc/malloc.h>
#include <mimalloc.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "report.h"

// Provided by the vendored mimalloc (alloc-override-zone.c).  The vendored
// copy has the constructor attribute removed so this file decides when to
// install the zone.
extern void _mi_macos_override_malloc(void);

// ---------------------------------------------------------------------------
// interposition
// ---------------------------------------------------------------------------
//
// On current macOS, registering a zone no longer changes malloc_default_zone()
// or where malloc() allocates (verified on this machine), so the allocation
// entry points are interposed as well.  free()/realloc() stay pointer-safe: a
// mimalloc pointer goes to mimalloc, anything else is dispatched to the zone
// that owns it (or the saved default zone), never to mimalloc.  MI_OSX_INTERPOSE
// itself stays off because its stock table sends free() straight to mi_free().

typedef struct {
    const void *replacement;
    const void *replacee;
} interpose_t;

extern void *malloc_orig(size_t) __asm("_malloc");
extern void *calloc_orig(size_t, size_t) __asm("_calloc");
extern void *realloc_orig(void *, size_t) __asm("_realloc");
extern void free_orig(void *) __asm("_free");
extern malloc_zone_t *malloc_default_zone_orig(void) __asm("_malloc_default_zone");

static malloc_zone_t *(*orig_default_zone)(void);

static void *a_malloc(size_t);
static void *a_calloc(size_t, size_t);
static void *a_realloc(void *, size_t);
static void a_free(void *);
static malloc_zone_t *a_default_zone(void);
static size_t a_malloc_size(const void *);

// Non-const: dyld binds the replacee slots at load time.  `used` keeps the
// linker from dropping the table (nothing in this file references it).
static interpose_t alloc_interposers[]
    __attribute__((used, section("__DATA,__interpose"))) = {
        {(const void *)a_malloc, (const void *)malloc_orig},
        {(const void *)a_calloc, (const void *)calloc_orig},
        {(const void *)a_realloc, (const void *)realloc_orig},
        {(const void *)a_free, (const void *)free_orig},
        {(const void *)a_default_zone, (const void *)malloc_default_zone_orig},
};

static void *alloc_interpose_original(const void *replacement) {
    volatile interpose_t *tab = alloc_interposers;
    size_t n = sizeof alloc_interposers / sizeof alloc_interposers[0];
    for (size_t i = 0; i < n; i++) {
        if (tab[i].replacement == replacement) {
            void *orig = (void *)tab[i].replacee;
            return orig == replacement ? NULL : orig;
        }
    }
    return NULL;
}

static malloc_zone_t *g_zone;         // the mimalloc zone
static malloc_zone_t *g_prev_default; // default zone before we installed
static malloc_zone_t g_orig;          // mimalloc's own entry points
static int g_enabled = 1;
static int g_stats = 0;
static int g_ready = 0; // constructor finished; the zone registry is usable

static _Atomic uint64_t c_alloc;
static _Atomic uint64_t c_free_own;
static _Atomic uint64_t c_free_foreign;
static _Atomic uint64_t c_size_foreign;
static _Atomic uint64_t c_realloc_foreign;
static _Atomic uint64_t c_unowned;

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

// The zone that owns a pointer we did not allocate, or NULL.
//
// Deliberately does not call malloc_zone_from_ptr(): libmalloc's lookup can
// invoke zone->size(), which is our wrapper, which would call the lookup again
// (unbounded recursion, fatal under Rosetta).  Walk the registry ourselves and
// only use claimed_address(), which never allocates.
static malloc_zone_t *foreign_owner(const void *p, malloc_zone_t *self) {
    // Very early calls (before our constructor) may see an uninitialised
    // registry; leaking a rare pre-main foreign block is safer than probing it.
    if (!g_ready)
        return NULL;
    vm_address_t *zones = NULL;
    unsigned count = 0;
    if (malloc_get_all_zones(mach_task_self(), NULL, &zones, &count) ==
            KERN_SUCCESS &&
        zones) {
        for (unsigned i = 0; i < count; i++) {
            malloc_zone_t *z = (malloc_zone_t *)zones[i];
            if (!z || z == self || z == g_zone)
                continue;
            if (z->version >= 10 && z->claimed_address &&
                z->claimed_address(z, p))
                return z;
        }
    }
    if (g_prev_default && g_prev_default != self && g_prev_default != g_zone) {
        if (g_prev_default->version < 10 || !g_prev_default->claimed_address ||
            g_prev_default->claimed_address(g_prev_default, p))
            return g_prev_default;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// interposed allocation entry points
// ---------------------------------------------------------------------------

// Note: the "originals" of malloc/free/etc. are not usable through the
// interpose table here.  The mimalloc static library linked into this dylib
// defines those same symbols (its non-interpose forwarding wrappers), so the
// replacee slots point at mimalloc, not libSystem.  Foreign pointers are
// therefore routed through the zone registry (foreign_owner) or the saved
// default zone instead.

static void *a_malloc(size_t size) {
    if (!g_enabled && g_prev_default && g_prev_default->malloc)
        return g_prev_default->malloc(g_prev_default, size);
    return mi_malloc(size);
}

static void *a_calloc(size_t n, size_t size) {
    if (!g_enabled && g_prev_default && g_prev_default->calloc)
        return g_prev_default->calloc(g_prev_default, n, size);
    return mi_calloc(n, size);
}

static void *a_realloc(void *p, size_t size) {
    if (!p)
        return a_malloc(size);
    if (mi_is_in_heap_region(p))
        return mi_realloc(p, size);
    atomic_fetch_add(&c_realloc_foreign, 1);
    malloc_zone_t *o = foreign_owner(p, g_zone);
    if (o && o->realloc)
        return o->realloc(o, p, size);
    size_t old = a_malloc_size(p);
    void *q = a_malloc(size);
    if (q) {
        memcpy(q, p, old < size ? old : size);
        a_free(p);
    }
    return q;
}

static void a_free(void *p) {
    if (!p)
        return;
    if (mi_is_in_heap_region(p)) {
        mi_free(p);
        return;
    }
    atomic_fetch_add(&c_free_foreign, 1);
    malloc_zone_t *o = foreign_owner(p, g_zone);
    if (o && o->free) {
        o->free(o, p);
        return;
    }
    if (g_prev_default && g_prev_default->free) {
        g_prev_default->free(g_prev_default, p);
        return;
    }
    atomic_fetch_add(&c_unowned, 1);
}

static size_t a_malloc_size(const void *p) {
    if (!p)
        return 0;
    if (mi_is_in_heap_region(p))
        return mi_usable_size(p);
    malloc_zone_t *o = foreign_owner(p, g_zone);
    if (o && o->size)
        return o->size(o, p);
    return 0;
}

// Report the mimalloc zone as the default for zone-based APIs.  libSystem's
// malloc() does not consult this (that is why malloc is interposed above), but
// CF and other clients that call malloc_default_zone() do.
static malloc_zone_t *a_default_zone(void) {
    if (!orig_default_zone)
        orig_default_zone = (malloc_zone_t * (*)(void))
            alloc_interpose_original((const void *)a_default_zone);
    if (g_zone)
        return g_zone;
    return orig_default_zone ? orig_default_zone() : NULL;
}

// ---------------------------------------------------------------------------
// wrapped zone entry points
// ---------------------------------------------------------------------------

static size_t z_size(malloc_zone_t *zone, const void *p) {
    if (!p)
        return 0;
    if (mi_is_in_heap_region(p))
        return g_orig.size ? g_orig.size(zone, p) : mi_usable_size(p);
    // Not ours: report 0 so libmalloc's lookup moves on to the real owner.
    // Asking another zone here would recurse (its size() may call
    // malloc_zone_from_ptr(), which asks this zone again).
    atomic_fetch_add(&c_size_foreign, 1);
    return 0;
}

static void *z_malloc(malloc_zone_t *zone, size_t size) {
    atomic_fetch_add(&c_alloc, 1);
    return g_orig.malloc ? g_orig.malloc(zone, size) : mi_malloc(size);
}

static void *z_calloc(malloc_zone_t *zone, size_t n, size_t size) {
    atomic_fetch_add(&c_alloc, 1);
    return g_orig.calloc ? g_orig.calloc(zone, n, size) : mi_calloc(n, size);
}

static void *z_valloc(malloc_zone_t *zone, size_t size) {
    atomic_fetch_add(&c_alloc, 1);
    return g_orig.valloc ? g_orig.valloc(zone, size) : mi_valloc(size);
}

static void *z_memalign(malloc_zone_t *zone, size_t alignment, size_t size) {
    atomic_fetch_add(&c_alloc, 1);
    if (g_orig.memalign)
        return g_orig.memalign(zone, alignment, size);
    return mi_malloc_aligned(size, alignment);
}

static unsigned z_batch_malloc(malloc_zone_t *zone, size_t size, void **ps,
                               unsigned count) {
    if (g_orig.batch_malloc)
        return g_orig.batch_malloc(zone, size, ps, count);
    unsigned i = 0;
    for (; i < count; i++) {
        ps[i] = mi_malloc(size);
        if (!ps[i])
            break;
    }
    return i;
}

static void z_free(malloc_zone_t *zone, void *p) {
    if (!p)
        return;
    if (mi_is_in_heap_region(p)) {
        atomic_fetch_add(&c_free_own, 1);
        if (g_orig.free)
            g_orig.free(zone, p);
        else
            mi_free(p);
        return;
    }
    atomic_fetch_add(&c_free_foreign, 1);
    malloc_zone_t *o = foreign_owner(p, zone);
    if (o && o->free) {
        o->free(o, p);
        return;
    }
    if (g_prev_default && g_prev_default->free) {
        g_prev_default->free(g_prev_default, p);
        return;
    }
    atomic_fetch_add(&c_unowned, 1);
}

static void z_free_definite_size(malloc_zone_t *zone, void *p, size_t size) {
    if (!p)
        return;
    if (mi_is_in_heap_region(p)) {
        atomic_fetch_add(&c_free_own, 1);
        if (g_orig.free_definite_size)
            g_orig.free_definite_size(zone, p, size);
        else if (g_orig.free)
            g_orig.free(zone, p);
        else
            mi_free(p);
        return;
    }
    atomic_fetch_add(&c_free_foreign, 1);
    malloc_zone_t *o = foreign_owner(p, zone);
    if (o && o->free_definite_size) {
        o->free_definite_size(o, p, size);
        return;
    }
    if (o && o->free) {
        o->free(o, p);
        return;
    }
    if (g_prev_default && g_prev_default->free) {
        g_prev_default->free(g_prev_default, p);
        return;
    }
    atomic_fetch_add(&c_unowned, 1);
}

static void z_batch_free(malloc_zone_t *zone, void **ps, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        z_free(zone, ps[i]);
        ps[i] = NULL;
    }
}

static void *z_realloc(malloc_zone_t *zone, void *p, size_t newsize) {
    if (!p)
        return z_malloc(zone, newsize);
    if (mi_is_in_heap_region(p)) {
        if (g_orig.realloc)
            return g_orig.realloc(zone, p, newsize);
        void *q = mi_malloc(newsize);
        if (q) {
            size_t old = mi_usable_size(p);
            memcpy(q, p, old < newsize ? old : newsize);
            mi_free(p);
        }
        return q;
    }
    atomic_fetch_add(&c_realloc_foreign, 1);
    malloc_zone_t *o = foreign_owner(p, zone);
    if (o && o->realloc)
        return o->realloc(o, p, newsize);
    // Generic fallback: copy into our zone, release through the owner.
    size_t old = z_size(zone, p);
    void *q = z_malloc(zone, newsize);
    if (q) {
        memcpy(q, p, old < newsize ? old : newsize);
        z_free(zone, p);
    }
    return q;
}

// ---------------------------------------------------------------------------
// install
// ---------------------------------------------------------------------------

static malloc_zone_t *find_mimalloc_zone(void) {
    vm_address_t *zones = NULL;
    unsigned count = 0;
    if (malloc_get_all_zones(mach_task_self(), NULL, &zones, &count) !=
            KERN_SUCCESS ||
        !zones)
        return NULL;
    for (unsigned i = 0; i < count; i++) {
        malloc_zone_t *z = (malloc_zone_t *)zones[i];
        if (z && z->zone_name && strcmp(z->zone_name, "mimalloc") == 0)
            return z;
    }
    return NULL;
}

static void install_zone(void) {
    _mi_macos_override_malloc();

    malloc_zone_t *z = find_mimalloc_zone();
    if (!z)
        return;

    g_zone = z;
    g_orig = *z;

    z->size = z_size;
    z->malloc = z_malloc;
    z->calloc = z_calloc;
    z->valloc = z_valloc;
    z->free = z_free;
    z->realloc = z_realloc;
    z->batch_malloc = z_batch_malloc;
    z->batch_free = z_batch_free;
    if (z->version >= 6) {
        z->memalign = z_memalign;
        z->free_definite_size = z_free_definite_size;
    }
}

// ---------------------------------------------------------------------------
// lifecycle
// ---------------------------------------------------------------------------

__attribute__((constructor)) static void alloc_init(void) {
    const char *e;
    if ((e = getenv("HOI4_SHIM_MIMALLOC")))
        g_enabled = atoi(e) != 0;
    if ((e = getenv("HOI4_SHIM_MIMALLOC_STATS")))
        g_stats = atoi(e) != 0;

    // Keep the system zone even when mimalloc is disabled: early allocations
    // (before this constructor) already went to mimalloc, and the interposed
    // entry points need a real zone to forward foreign work to.
    g_prev_default = malloc_default_zone();
    if (g_enabled)
        install_zone();
    g_ready = 1;
}

__attribute__((destructor)) static void alloc_fini(void) {
    if (!g_stats || !g_enabled || !g_zone)
        return;
    fprintf(stderr,
            "[hoi4-shim] mimalloc: zone=%s alloc=%llu free_own=%llu "
            "free_foreign=%llu size_foreign=%llu realloc_foreign=%llu unowned=%llu\n",
            g_zone->zone_name ? g_zone->zone_name : "?",
            (unsigned long long)c_alloc, (unsigned long long)c_free_own,
            (unsigned long long)c_free_foreign,
            (unsigned long long)c_size_foreign,
            (unsigned long long)c_realloc_foreign,
            (unsigned long long)c_unowned);
    mi_stats_print(NULL);
}

void hoi4_shim_report_alloc(FILE *f) {
    if (!g_enabled || !g_zone) {
        fprintf(f, "alloc:   mimalloc disabled\n");
        return;
    }
    fprintf(f,
            "alloc:   zone=%s alloc=%llu free_own=%llu free_foreign=%llu "
            "size_foreign=%llu realloc_foreign=%llu unowned=%llu\n",
            g_zone->zone_name ? g_zone->zone_name : "?",
            (unsigned long long)c_alloc, (unsigned long long)c_free_own,
            (unsigned long long)c_free_foreign,
            (unsigned long long)c_size_foreign,
            (unsigned long long)c_realloc_foreign,
            (unsigned long long)c_unowned);
}
