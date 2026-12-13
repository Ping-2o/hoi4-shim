// Run summary: gather per-layer counters at exit and write last-run.txt.
//
// See report.h for the file location and the opt-out knobs.

#define _DARWIN_C_SOURCE

#include "report.h"

#include "sites.h"
#include "version.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint64_t g_start_ns;

uint64_t hoi4_shim_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

__attribute__((constructor)) static void report_start(void) {
    g_start_ns = hoi4_shim_now_ns();
}

static void mkdir_parents(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    char *slash = strrchr(tmp, '/');
    if (!slash)
        return;
    *slash = 0;
    for (char *q = tmp + 1; *q; q++) {
        if (*q == '/') {
            *q = 0;
            mkdir(tmp, 0755);
            *q = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void write_summary(FILE *f) {
    uint64_t elapsed = hoi4_shim_now_ns() - g_start_ns;
    time_t now = time(NULL);
    char when[64];
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);

    fprintf(f, "hoi4-shim run summary\n");
    fprintf(f, "shim:    %s\n", HOI4_SHIM_VERSION);
    fprintf(f, "when:    %s\n", when);
    fprintf(f, "elapsed: %.3f s\n", (double)elapsed / 1e9);

    hoi4_shim_report_sites(f);
    hoi4_shim_report_stat(f);
    hoi4_shim_report_zlib(f);
    hoi4_shim_report_alloc(f);
    hoi4_shim_report_patch(f);
    hoi4_shim_report_peace(f);
    hoi4_shim_report_render(f);
    hoi4_shim_report_qos(f);
}

__attribute__((destructor)) static void report_finish(void) {
    const char *report = getenv("HOI4_SHIM_REPORT");
    int forced = report && atoi(report) != 0;
    int disabled = report && atoi(report) == 0;

    const char *stats = getenv("HOI4_SHIM_STATS");
    int to_stderr = stats && atoi(stats) != 0;

    if (to_stderr)
        write_summary(stderr);

    if (disabled || (!forced && !hoi4_shim_any_site_resolved()))
        return;

    const char *home = getenv("HOME");
    if (!home || !*home)
        return;
    char path[1024];
    snprintf(path, sizeof path,
             "%s/Library/Application Support/hoi4-shim/last-run.txt", home);
    mkdir_parents(path);
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    write_summary(f);
    fclose(f);
}
