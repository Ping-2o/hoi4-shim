// hoi4-shim: minimal, safe first-stage shim for HOI4 (x86_64, Rosetta 2).
//
// Layers in this file:
//   1. stat / lstat / access cache (read-only probe paths only)
//   2. CPU-count clamp for TBB (sysctlbyname interpose -> P-core count)
//   3. telemetry counters, printed at exit when HOI4_SHIM_STATS=1
//
// Env knobs:
//   HOI4_SHIM_STAT=0|1     enable stat cache (default 1)
//   HOI4_SHIM_CPUS=N       clamp hw.logicalcpu/hw.ncpu to N (default: P cores)
//   HOI4_SHIM_STATS=1      print hit/miss counters at exit
//   HOI4_SHIM_CACHE_ANY=1  test-only: cache every path, not just game dirs
//
// Rules:
//   - never cache fstat (fd based, cheap, fd reuse)
//   - never cache paths under ~/Documents/Paradox Interactive/Hearts of Iron IV
//   - cache successful lookups and ENOENT/ENOTDIR failures, nothing else
//   - entries live for the whole process; a file created after a negative
//     lookup stays invisible through the cache until the process exits

#define _DARWIN_C_SOURCE

#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "report.h"

typedef struct {
    const void *replacement;
    const void *replacee;
} interpose_t;

// ---------------------------------------------------------------------------
// originals
// ---------------------------------------------------------------------------

extern int stat_inode64(const char *, struct stat *) __asm("_stat$INODE64");
extern int lstat_inode64(const char *, struct stat *) __asm("_lstat$INODE64");
extern int access_inode64(const char *, int) __asm("_access");
extern int sysctlbyname_orig(const char *, void *, size_t *, void *, size_t)
    __asm("_sysctlbyname");
extern int sysctl_orig(int *, u_int, void *, size_t *, void *, size_t) __asm("_sysctl");
extern long sysconf_orig(int) __asm("_sysconf");

static int (*orig_stat)(const char *, struct stat *);
static int (*orig_lstat)(const char *, struct stat *);
static int (*orig_access)(const char *, int);
static int (*orig_sysctlbyname)(const char *, void *, size_t *, void *, size_t);
static int (*orig_sysctl)(int *, u_int, void *, size_t *, void *, size_t);
static long (*orig_sysconf)(int);

// Forward declarations so the interpose table can live above its users.
static int shim_stat(const char *, struct stat *);
static int shim_lstat(const char *, struct stat *);
static int shim_access(const char *, int);
static int shim_sysctlbyname(const char *, void *, size_t *, void *, size_t);
static int shim_sysctl(int *, u_int, void *, size_t *, void *, size_t);
static long shim_sysconf(int);

// Non-const on purpose: dyld binds the replacee slots at load time.
static interpose_t stat_interposers[]
    __attribute__((section("__DATA,__interpose"))) = {
#ifndef ONLY_SYSCTL
        {(const void *)shim_stat, (const void *)stat_inode64},
        {(const void *)shim_lstat, (const void *)lstat_inode64},
        {(const void *)shim_access, (const void *)access_inode64},
#endif
#ifndef ONLY_STAT
        {(const void *)shim_sysctlbyname, (const void *)sysctlbyname_orig},
        {(const void *)shim_sysctl, (const void *)sysctl_orig},
        {(const void *)shim_sysconf, (const void *)sysconf_orig},
#endif
};

// Return the real implementation for `replacement`, or NULL.
//
// ROOT-CAUSE NOTE (Rosetta 2): dlsym() must not be used to find originals
// here. Under Rosetta the process-wide interposition is applied to dlsym's
// own lookup, so dlsym(RTLD_NEXT, "sysctlbyname") (and even dlsym on an
// explicit dlopen handle) returns *this* shim's replacement, not libSystem's
// function; assigning that to orig_* makes the replacement call itself until
// the stack overflows. Worse, libSystem calls stat/sysctlbyname from its own
// initializer, before our constructor runs, and dlsym at that point deadlocks
// on dyld's lock. The interpose table's replacee slot is bound by dyld to the
// real implementation before any initializer runs, so read it from there
// instead. The volatile read keeps the compiler from constant-folding the
// slot back to the (interposed) symbol reference.
static void *interpose_original(const void *replacement) {
    volatile interpose_t *tab = stat_interposers;
    size_t n = sizeof stat_interposers / sizeof stat_interposers[0];
    for (size_t i = 0; i < n; i++) {
        if (tab[i].replacement == replacement) {
            void *orig = (void *)tab[i].replacee;
            return orig == replacement ? NULL : orig;
        }
    }
    return NULL;
}

// Constructor-time resolution with a dlsym fallback (safe: initializers have
// finished running by then). Rejects a self-resolution as under Rosetta.
static void *resolve_original(const void *replacement, const char *name) {
    void *orig = interpose_original(replacement);
    if (orig)
        return orig;
    orig = dlsym(RTLD_NEXT, name);
    return orig == replacement ? NULL : orig;
}

// ---------------------------------------------------------------------------
// config
// ---------------------------------------------------------------------------

static int g_stat_enabled = 1;
static int g_cache_any = 0;
static int g_cpu_limit = 0;
// MIB number of hw.logicalcpu, resolved with sysctlnametomib at init (the
// public SDK does not define HW_LOGICALCPU).
static int g_mib_logicalcpu = -1;
static char g_game_prefix[1024];
static size_t g_game_prefix_len = 0;
static const char *g_pdx_user_dir = "/Paradox Interactive/Hearts of Iron IV/";

// ---------------------------------------------------------------------------
// telemetry
// ---------------------------------------------------------------------------

static _Atomic uint64_t t_stat_calls;
static _Atomic uint64_t t_stat_hits;
static _Atomic uint64_t t_stat_misses;
static _Atomic uint64_t t_stat_neg_hits;
static _Atomic uint64_t t_stat_neg_stores;
static _Atomic uint64_t t_stat_skipped;
static _Atomic uint64_t t_access_calls;
static _Atomic uint64_t t_access_hits;
static _Atomic uint64_t t_sysctl_calls;
static _Atomic uint64_t t_sysctl_clamped;
static _Atomic uint64_t t_sysctl_mib_calls;
static _Atomic uint64_t t_sysctl_mib_clamped;
static _Atomic uint64_t t_sysconf_calls;
static _Atomic uint64_t t_sysconf_clamped;
static _Atomic uint64_t t_stat_ns;

// ---------------------------------------------------------------------------
// stat cache: 64 shards, direct-mapped slots, path-keyed
// ---------------------------------------------------------------------------

#define SHARDS 64
#define SLOTS_PER_SHARD 256

typedef struct {
    char *key; // "s:<path>", "l:<path>", "a:<path>:<mode>"
    struct stat sb;
    int err; // 0 on success
} cache_slot;

typedef struct {
    pthread_mutex_t lock;
    cache_slot slots[SLOTS_PER_SHARD];
} cache_shard;

static cache_shard g_shards[SHARDS];

static uint64_t fnv1a(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

static int should_cache(const char *path) {
    if (!g_stat_enabled || !path)
        return 0;
    if (g_cache_any)
        return 1;
    if (strstr(path, g_pdx_user_dir))
        return 0;
    if (g_game_prefix_len && strncmp(path, g_game_prefix, g_game_prefix_len) == 0)
        return 1;
    if (strstr(path, "/workshop/"))
        return 1;
    return 0;
}

static cache_slot *slot_for(cache_shard *sh, const char *key) {
    return &sh->slots[fnv1a(key) % SLOTS_PER_SHARD];
}

// Returns 1 on a hit and fills *err with the saved errno (0 for a cached
// success; *sb is only valid when *err == 0).  Returns 0 on a miss.
static int cache_lookup(const char *key, struct stat *sb, int *err) {
    cache_shard *sh = &g_shards[fnv1a(key) % SHARDS];
    int hit = 0;
    pthread_mutex_lock(&sh->lock);
    cache_slot *s = slot_for(sh, key);
    if (s->key && strcmp(s->key, key) == 0) {
        *err = s->err;
        if (s->err == 0)
            *sb = s->sb;
        hit = 1;
    }
    pthread_mutex_unlock(&sh->lock);
    return hit;
}

// Store a result: err == 0 caches the stat buffer, err != 0 caches a failure.
static void cache_store(const char *key, const struct stat *sb, int err) {
    cache_shard *sh = &g_shards[fnv1a(key) % SHARDS];
    pthread_mutex_lock(&sh->lock);
    cache_slot *s = slot_for(sh, key);
    if (!s->key || strcmp(s->key, key) != 0) {
        free(s->key);
        s->key = strdup(key);
    }
    if (s->key) {
        s->err = err;
        if (err == 0)
            s->sb = *sb;
    }
    pthread_mutex_unlock(&sh->lock);
}

// ---------------------------------------------------------------------------
// stat / lstat / access replacements
// ---------------------------------------------------------------------------

static int cached_stat_like(char kind, const char *path, struct stat *sb,
                            int (*fn)(const char *, struct stat *)) {
    atomic_fetch_add(&t_stat_calls, 1);
    if (!should_cache(path)) {
        atomic_fetch_add(&t_stat_skipped, 1);
        return fn(path, sb);
    }

    char key[2048];
    snprintf(key, sizeof key, "%c:%s", kind, path);

    int saved = 0;
    if (cache_lookup(key, sb, &saved)) {
        if (saved != 0) {
            // Negative entry: repeat the original failure without a syscall.
            atomic_fetch_add(&t_stat_neg_hits, 1);
            errno = saved;
            return -1;
        }
        atomic_fetch_add(&t_stat_hits, 1);
        return 0;
    }

    atomic_fetch_add(&t_stat_misses, 1);
    uint64_t t0 = hoi4_shim_now_ns();
    int r = fn(path, sb);
    saved = errno;
    atomic_fetch_add(&t_stat_ns, hoi4_shim_now_ns() - t0);
    if (r == 0) {
        cache_store(key, sb, 0);
    } else if (saved == ENOENT || saved == ENOTDIR) {
        // Only "does not exist" failures are stable enough to cache; the path
        // already passed should_cache(), so never the Paradox user dir.
        cache_store(key, sb, saved);
        atomic_fetch_add(&t_stat_neg_stores, 1);
    }
    // cache_store() may call malloc/free, which can clobber errno.
    errno = saved;
    return r;
}

// Originals are resolved lazily from the interpose table (see
// interpose_original): interposition is active from process start, before our
// constructor runs, and libSystem paths call stat/sysctlbyname early.
static int shim_stat(const char *path, struct stat *sb) {
    if (!orig_stat)
        orig_stat = (int (*)(const char *, struct stat *))interpose_original(
            (const void *)shim_stat);
    if (!orig_stat)
        return -1;
    return cached_stat_like('s', path, sb, orig_stat);
}

static int shim_lstat(const char *path, struct stat *sb) {
    if (!orig_lstat)
        orig_lstat = (int (*)(const char *, struct stat *))interpose_original(
            (const void *)shim_lstat);
    if (!orig_lstat)
        return -1;
    return cached_stat_like('l', path, sb, orig_lstat);
}

static int shim_access(const char *path, int mode) {
    if (!orig_access)
        orig_access = (int (*)(const char *, int))interpose_original((const void *)shim_access);
    if (!orig_access)
        return -1;
    atomic_fetch_add(&t_access_calls, 1);
    if (!should_cache(path))
        return orig_access(path, mode);

    char key[2048];
    snprintf(key, sizeof key, "a:%s:%d", path, mode);

    // access() has no result struct: cache "allowed" as a zeroed stat slot.
    // Only successes are stored here, but honour a negative entry if one is
    // ever present under this key.
    struct stat dummy;
    int saved = 0;
    if (cache_lookup(key, &dummy, &saved)) {
        if (saved != 0) {
            errno = saved;
            return -1;
        }
        atomic_fetch_add(&t_access_hits, 1);
        return 0;
    }
    int r = orig_access(path, mode);
    if (r == 0) {
        memset(&dummy, 0, sizeof dummy);
        cache_store(key, &dummy, 0);
    }
    return r;
}

// ---------------------------------------------------------------------------
// sysctlbyname: clamp CPU counts for TBB's thread pool sizing
// ---------------------------------------------------------------------------

static int shim_sysctlbyname(const char *name, void *oldp, size_t *oldlenp,
                             void *newp, size_t newlen) {
    if (!orig_sysctlbyname)
        orig_sysctlbyname = (int (*)(const char *, void *, size_t *, void *, size_t))
            interpose_original((const void *)shim_sysctlbyname);
    if (!orig_sysctlbyname)
        return -1;
    atomic_fetch_add(&t_sysctl_calls, 1);
    int r = orig_sysctlbyname(name, oldp, oldlenp, newp, newlen);
    if (r != 0 || !oldp || !oldlenp || *oldlenp < sizeof(int) || g_cpu_limit <= 0)
        return r;
    if (strcmp(name, "hw.logicalcpu") != 0 && strcmp(name, "hw.logicalcpu_max") != 0 &&
        strcmp(name, "hw.ncpu") != 0 && strcmp(name, "hw.physicalcpu") != 0 &&
        strcmp(name, "hw.physicalcpu_max") != 0)
        return r;
    int v = *(int *)oldp;
    if (v > g_cpu_limit) {
        *(int *)oldp = g_cpu_limit;
        atomic_fetch_add(&t_sysctl_clamped, 1);
    }
    return r;
}

// sysctl(3) MIB form: the binary imports _sysctl as well as _sysctlbyname, so
// TBB could read the CPU count either way.  Only hw.ncpu / hw.logicalcpu are
// clamped; hw.perflevel0.logicalcpu (our source of the limit) is untouched.
static int shim_sysctl(int *name, u_int namelen, void *oldp, size_t *oldlenp,
                       void *newp, size_t newlen) {
    if (!orig_sysctl)
        orig_sysctl = (int (*)(int *, u_int, void *, size_t *, void *, size_t))
            interpose_original((const void *)shim_sysctl);
    if (!orig_sysctl)
        return -1;
    atomic_fetch_add(&t_sysctl_mib_calls, 1);
    int r = orig_sysctl(name, namelen, oldp, oldlenp, newp, newlen);
    if (r != 0 || !name || namelen < 2 || !oldp || !oldlenp ||
        *oldlenp < sizeof(int) || g_cpu_limit <= 0)
        return r;
    if (name[0] != CTL_HW || (name[1] != HW_NCPU && name[1] != g_mib_logicalcpu))
        return r;
    int v = *(int *)oldp;
    if (v > g_cpu_limit) {
        *(int *)oldp = g_cpu_limit;
        atomic_fetch_add(&t_sysctl_mib_clamped, 1);
    }
    return r;
}

// sysconf(3): the binary imports _sysconf, so clamp the processor-count
// queries too (TBB and friends may use _SC_NPROCESSORS_ONLN instead of sysctl).
static long shim_sysconf(int name) {
    if (!orig_sysconf)
        orig_sysconf = (long (*)(int))interpose_original((const void *)shim_sysconf);
    if (!orig_sysconf)
        return -1;
    atomic_fetch_add(&t_sysconf_calls, 1);
    long v = orig_sysconf(name);
    if (g_cpu_limit > 0 && v > g_cpu_limit &&
        (name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF)) {
        v = g_cpu_limit;
        atomic_fetch_add(&t_sysconf_clamped, 1);
    }
    return v;
}

// ---------------------------------------------------------------------------
// lifecycle
// ---------------------------------------------------------------------------

__attribute__((constructor)) static void shim_init(void) {
    const char *e;
    if ((e = getenv("HOI4_SHIM_STAT")))
        g_stat_enabled = atoi(e) != 0;
    if ((e = getenv("HOI4_SHIM_CACHE_ANY")))
        g_cache_any = atoi(e) != 0;

    for (int i = 0; i < SHARDS; i++)
        pthread_mutex_init(&g_shards[i].lock, NULL);

    orig_stat = (int (*)(const char *, struct stat *))resolve_original(
        (const void *)shim_stat, "stat$INODE64");
    orig_lstat = (int (*)(const char *, struct stat *))resolve_original(
        (const void *)shim_lstat, "lstat$INODE64");
    orig_access = (int (*)(const char *, int))resolve_original((const void *)shim_access, "access");
    orig_sysctlbyname = (int (*)(const char *, void *, size_t *, void *, size_t))resolve_original(
        (const void *)shim_sysctlbyname, "sysctlbyname");
    orig_sysctl = (int (*)(int *, u_int, void *, size_t *, void *, size_t))resolve_original(
        (const void *)shim_sysctl, "sysctl");
    orig_sysconf = (long (*)(int))resolve_original((const void *)shim_sysconf, "sysconf");

    // Game prefix = the .app bundle root of the running executable.
    char exe[1024];
    uint32_t sz = sizeof exe;
    if (_NSGetExecutablePath(exe, &sz) == 0) {
        char *app = strstr(exe, ".app/");
        size_t n = app ? (size_t)(app - exe) + 4 : strlen(exe);
        if (n >= sizeof g_game_prefix)
            n = sizeof g_game_prefix - 1;
        memcpy(g_game_prefix, exe, n);
        g_game_prefix[n] = 0;
        g_game_prefix_len = n;
    }

    // Resolve the numeric MIB for hw.logicalcpu (no public SDK constant).
    {
        int mib[2] = { CTL_HW, 0 };
        size_t miblen = 2;
        if (sysctlnametomib("hw.logicalcpu", mib, &miblen) == 0 &&
            miblen >= 2 && mib[0] == CTL_HW)
            g_mib_logicalcpu = mib[1];
    }

    int pcores = 0;
    if (orig_sysctlbyname) {
        size_t plen = sizeof pcores;
        if (orig_sysctlbyname("hw.perflevel0.logicalcpu", &pcores, &plen, NULL, 0) != 0 ||
            pcores <= 0)
            pcores = 0;
    }
    g_cpu_limit = pcores;
    if ((e = getenv("HOI4_SHIM_CPUS")))
        g_cpu_limit = atoi(e);

    hoi4_log(HOI4_LOG_DEBUG, "stat: game prefix=%s cpu_limit=%d",
             g_game_prefix, g_cpu_limit);
}

void hoi4_shim_report_stat(FILE *f) {
    fprintf(f,
            "stat:    calls=%llu hits=%llu misses=%llu neg_hits=%llu "
            "neg_stores=%llu skipped=%llu "
            "syscall_time=%.1fms access_calls=%llu access_hits=%llu\n",
            (unsigned long long)t_stat_calls, (unsigned long long)t_stat_hits,
            (unsigned long long)t_stat_misses,
            (unsigned long long)t_stat_neg_hits,
            (unsigned long long)t_stat_neg_stores,
            (unsigned long long)t_stat_skipped, (double)t_stat_ns / 1e6,
            (unsigned long long)t_access_calls,
            (unsigned long long)t_access_hits);
    fprintf(f,
            "cpu:     limit=%d sysctl_clamped=%llu mib_clamped=%llu "
            "sysconf_clamped=%llu\n",
            g_cpu_limit, (unsigned long long)t_sysctl_clamped,
            (unsigned long long)t_sysctl_mib_clamped,
            (unsigned long long)t_sysconf_clamped);
}

// Test-only (exported for test_prog): snapshot the stat-cache counters.
// Any pointer may be NULL.
void hoi4_shim_test_stat_counters(uint64_t *calls, uint64_t *hits,
                                  uint64_t *neg_hits, uint64_t *neg_stores,
                                  uint64_t *skipped) {
    if (calls)
        *calls = t_stat_calls;
    if (hits)
        *hits = t_stat_hits;
    if (neg_hits)
        *neg_hits = t_stat_neg_hits;
    if (neg_stores)
        *neg_stores = t_stat_neg_stores;
    if (skipped)
        *skipped = t_stat_skipped;
}
