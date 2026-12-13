// Tiny x86_64 probe used to verify the shim without launching HOI4.
//   ./test_prog <path>
// Prints logicalcpu (should be clamped to P cores with the shim) and
// exercises stat()/access() on <path> (cached only when the path is under
// the game prefix or HOI4_SHIM_CACHE_ANY=1).
//
//   ./test_prog --negcache
// Offline check of the stat cache's negative entries, read back through the
// shim's test-only counter accessor.  Run without HOI4_SHIM_CACHE_ANY so the
// "outside the prefix" case really is outside.

#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

static void print_mib(const char *label, int mib1) {
    int mib[2] = { CTL_HW, mib1 };
    int v = 0;
    size_t len = sizeof v;
    if (sysctl(mib, 2, &v, &len, NULL, 0) == 0)
        printf("sysctl(%s) = %d\n", label, v);
    else
        printf("sysctl(%s) failed\n", label);
}

static void print_mib_name(const char *name) {
    int mib[2] = { CTL_HW, 0 };
    size_t miblen = 2;
    if (sysctlnametomib(name, mib, &miblen) == 0 && miblen >= 2)
        print_mib(name, mib[1]);
    else
        printf("sysctlnametomib(%s) failed\n", name);
}

typedef void (*counters_fn)(uint64_t *, uint64_t *, uint64_t *, uint64_t *,
                            uint64_t *);

static int stat_loop(const char *path, int n, int want_errno) {
    struct stat sb;
    int bad = 0;
    for (int i = 0; i < n; i++) {
        errno = 0;
        if (stat(path, &sb) != -1 || errno != want_errno)
            bad++;
    }
    return bad;
}

static int negcache_test(void) {
    counters_fn cf = (counters_fn)dlsym(RTLD_DEFAULT,
                                        "hoi4_shim_test_stat_counters");
    if (!cf) {
        printf("negcache test: SKIP (shim not loaded)\n");
        return 0;
    }

    char exe[1024];
    uint32_t sz = sizeof exe;
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        printf("negcache test: FAIL (cannot get executable path)\n");
        return 1;
    }

    int failures = 0;
    uint64_t calls, hits, neg, stores, skipped;
    cf(&calls, &hits, &neg, &stores, &skipped);

    // 1. ENOENT under the cached prefix: first stat stores the failure, the
    //    rest must hit it (neg_hits grows by n-1, no syscall).
    char p1[1200];
    snprintf(p1, sizeof p1, "%s.hoi4-neg-missing-%d", exe, (int)getpid());
    unlink(p1);
    failures += stat_loop(p1, 50, ENOENT);
    uint64_t neg1 = neg, stores1 = stores, skipped1 = skipped;
    cf(&calls, &hits, &neg, &stores, &skipped);
    if (neg - neg1 != 49) {
        printf("negcache test: FAIL enoent hits %llu (want 49)\n",
               (unsigned long long)(neg - neg1));
        failures++;
    }
    if (stores - stores1 != 1) {
        printf("negcache test: FAIL enoent stores %llu (want 1)\n",
               (unsigned long long)(stores - stores1));
        failures++;
    }
    if (skipped != skipped1) {
        printf("negcache test: FAIL enoent path was skipped\n");
        failures++;
    }

    // 2. ENOTDIR under the prefix (the executable is a regular file) is
    //    cached too.
    char p2[1300];
    snprintf(p2, sizeof p2, "%s/hoi4-neg-child", exe);
    failures += stat_loop(p2, 50, ENOTDIR);
    uint64_t neg2 = neg, stores2 = stores;
    cf(&calls, &hits, &neg, &stores, &skipped);
    if (neg - neg2 != 49 || stores - stores2 != 1) {
        printf("negcache test: FAIL enotdir hits %llu stores %llu\n",
               (unsigned long long)(neg - neg2),
               (unsigned long long)(stores - stores2));
        failures++;
    }

    // 3. A missing path outside the prefix is never cached: every call is
    //    skipped, neg_hits does not move.
    char p3[1200];
    snprintf(p3, sizeof p3, "/tmp/hoi4-shim-neg-missing-%d", (int)getpid());
    unlink(p3);
    failures += stat_loop(p3, 50, ENOENT);
    uint64_t neg3 = neg, skipped3 = skipped;
    cf(&calls, &hits, &neg, &stores, &skipped);
    if (neg != neg3) {
        printf("negcache test: FAIL outside path was cached\n");
        failures++;
    }
    if (skipped - skipped3 != 50) {
        printf("negcache test: FAIL outside skips %llu (want 50)\n",
               (unsigned long long)(skipped - skipped3));
        failures++;
    }

    // 4. EACCES under the prefix is not cached (only ENOENT/ENOTDIR are).
    char d[1300];
    snprintf(d, sizeof d, "%s.hoi4-neg-dir-%d", exe, (int)getpid());
    if (mkdir(d, 0700) == 0) {
        chmod(d, 0000);
        char p4[1400];
        snprintf(p4, sizeof p4, "%s/child", d);
        struct stat sb;
        if (stat(p4, &sb) != 0 && errno == EACCES) {
            uint64_t neg4 = neg, stores4 = stores;
            failures += stat_loop(p4, 10, EACCES);
            cf(&calls, &hits, &neg, &stores, &skipped);
            if (neg != neg4 || stores != stores4) {
                printf("negcache test: FAIL eacces was cached\n");
                failures++;
            }
        }
        chmod(d, 0700);
        rmdir(d);
    }

    // No invalidation test: cache entries live for the whole process, so a
    // file created after a negative miss stays invisible until exit.  That is
    // documented in src/shim.c rather than exercised here.
    unlink(p1);

    printf("negcache test: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--negcache") == 0)
        return negcache_test();

    int v = 0;
    size_t len = sizeof v;
    if (sysctlbyname("hw.logicalcpu", &v, &len, NULL, 0) == 0)
        printf("hw.logicalcpu = %d\n", v);
    len = sizeof v;
    if (sysctlbyname("hw.perflevel0.logicalcpu", &v, &len, NULL, 0) == 0)
        printf("hw.perflevel0.logicalcpu = %d\n", v);

    print_mib("hw.ncpu", HW_NCPU);
    print_mib_name("hw.logicalcpu");

    printf("sysconf(_SC_NPROCESSORS_ONLN) = %ld\n", sysconf(_SC_NPROCESSORS_ONLN));
    printf("sysconf(_SC_NPROCESSORS_CONF) = %ld\n", sysconf(_SC_NPROCESSORS_CONF));

    const char *path = argc > 1 ? argv[1] : "/etc/hosts";
    struct stat sb;
    int ok = 0;
    for (int i = 0; i < 1000; i++) {
        if (stat(path, &sb) == 0)
            ok++;
        access(path, R_OK);
    }
    printf("path=%s stat_ok=%d\n", path, ok);
    return 0;
}
