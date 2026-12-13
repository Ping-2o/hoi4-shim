// Tiny x86_64 probe used to verify the shim without launching HOI4.
//   ./test_prog <path>
// Prints logicalcpu (should be clamped to P cores with the shim) and
// exercises stat()/access() on <path> (cached only when the path is under
// the game prefix or HOI4_SHIM_CACHE_ANY=1).

#include <stdio.h>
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

int main(int argc, char **argv) {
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
