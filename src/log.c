// Leveled logging: stderr plus an optional rotating file.
//
// Written to be safe from inside constructors and from allocator-adjacent code:
// it uses only stack buffers, write(2) and a statically initialised mutex, so
// it never allocates (and therefore never re-enters the malloc interposers).

#define _DARWIN_C_SOURCE

#include "log.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOG_LINE_MAX 8192
#define LOG_ROTATE_BYTES (2 * 1024 * 1024)

static const char *const g_level_names[] = {"ERROR", "WARN", "INFO", "DEBUG",
                                            "TRACE"};

static hoi4_log_level g_level = HOI4_LOG_INFO;
static int g_fd = -1;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static hoi4_log_level parse_level(const char *s) {
    if (!s)
        return HOI4_LOG_INFO;
    if (!strcasecmp(s, "error"))
        return HOI4_LOG_ERROR;
    if (!strcasecmp(s, "warn") || !strcasecmp(s, "warning"))
        return HOI4_LOG_WARN;
    if (!strcasecmp(s, "debug"))
        return HOI4_LOG_DEBUG;
    if (!strcasecmp(s, "trace"))
        return HOI4_LOG_TRACE;
    return HOI4_LOG_INFO;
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

static void log_open(void) {
    g_level = parse_level(getenv("HOI4_SHIM_LOG_LEVEL"));

    char path[1024];
    const char *e = getenv("HOI4_SHIM_LOG");
    if (e && (!*e || !strcmp(e, "0") || !strcasecmp(e, "off"))) {
        g_fd = -1;
        return;
    }
    if (e) {
        if (e[0] == '~' && e[1] == '/') {
            const char *home = getenv("HOME");
            if (!home)
                return;
            snprintf(path, sizeof path, "%s%s", home, e + 1);
        } else {
            snprintf(path, sizeof path, "%s", e);
        }
    } else {
        const char *home = getenv("HOME");
        if (!home)
            return;
        snprintf(path, sizeof path, "%s/Library/Logs/hoi4-shim.log", home);
    }

    mkdir_parents(path);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= LOG_ROTATE_BYTES) {
        char backup[1100];
        snprintf(backup, sizeof backup, "%s.1", path);
        rename(path, backup); // replaces the previous backup
    }
    g_fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
}

void hoi4_log(hoi4_log_level level, const char *fmt, ...) {
    pthread_once(&g_once, log_open);
    if (level > g_level)
        return;

    char msg[LOG_LINE_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t msg_len = strlen(msg);
    if (msg_len && msg[msg_len - 1] == '\n')
        msg[--msg_len] = 0; // exactly one newline is added below

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);

    char line[LOG_LINE_MAX + 64];
    int n = snprintf(line, sizeof line,
                    "%04d-%02d-%02d %02d:%02d:%02d [%s] %s\n", tm.tm_year + 1900,
                    tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                    g_level_names[level], msg);

    char err[LOG_LINE_MAX + 96];
    int m = snprintf(err, sizeof err, "[hoi4-shim] [%s] %s\n",
                     g_level_names[level], msg);

    pthread_mutex_lock(&g_lock);
    if (g_fd >= 0 && n > 0)
        (void)write(g_fd, line, (size_t)n < sizeof line ? (size_t)n : sizeof line);
    if (m > 0)
        (void)write(STDERR_FILENO, err, (size_t)m < sizeof err ? (size_t)m : sizeof err);
    pthread_mutex_unlock(&g_lock);
}
