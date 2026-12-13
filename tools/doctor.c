// hoi4-shim-doctor: offline health check for an installed hoi4-shim.
//
// It never launches the game.  It checks
//   * the game bundle / binary path and architecture,
//   * the game version fingerprint (Info.plist + LC_UUID),
//   * the shim's architecture,
//   * the sites.ini config,
//   * every site signature against the hoi4 binary on disk, reusing the
//     shim's own site table and masked-signature matcher.
//
// Exit codes: 0 = all checks passed, 1 = a check failed, 2 = usage/path error.

#define _DARWIN_C_SOURCE

#include "sites.h"

#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach/machine.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

static int g_failures;

static void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("  FAIL  ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    g_failures++;
}

static void ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ok(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("  ok    ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("        ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

static uint32_t be32(uint32_t v) {
    return __builtin_bswap32(v);
}

static const char *cpu_name(uint32_t cputype) {
    switch (cputype) {
    case CPU_TYPE_X86_64: return "x86_64";
    case CPU_TYPE_ARM64: return "arm64";
    case CPU_TYPE_X86: return "i386";
    case CPU_TYPE_ARM: return "arm";
    default: return "unknown";
    }
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

// ---------------------------------------------------------------------------
// Mach-O reading (on disk; no slide)
// ---------------------------------------------------------------------------

typedef struct {
    const uint8_t *base; // start of the selected thin image
    size_t size;
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t filetype;
    int has_uuid;
    unsigned char uuid[16];
    uint32_t minos; // from LC_BUILD_VERSION, 0 when absent
    int has_text;
    uint64_t text_vmaddr;
    uint64_t text_fileoff;
    uint64_t text_filesize;
} image_info;

static int parse_thin(const uint8_t *p, size_t size, image_info *out) {
    if (size < sizeof(struct mach_header_64))
        return -1;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)p;
    if (mh->magic != MH_MAGIC_64 || mh->cputype == 0)
        return -1;
    memset(out, 0, sizeof *out);
    out->base = p;
    out->size = size;
    out->cputype = mh->cputype;
    out->cpusubtype = mh->cpusubtype;
    out->filetype = mh->filetype;

    const uint8_t *lc = p + sizeof *mh;
    const uint8_t *end = p + size;
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        if (lc + sizeof(struct load_command) > end)
            return -1;
        const struct load_command *cmd = (const struct load_command *)lc;
        if (cmd->cmdsize < sizeof *cmd || lc + cmd->cmdsize > end)
            return -1;
        if (cmd->cmd == LC_UUID && cmd->cmdsize >= sizeof(struct uuid_command)) {
            memcpy(out->uuid, ((const struct uuid_command *)cmd)->uuid, 16);
            out->has_uuid = 1;
        } else if (cmd->cmd == LC_BUILD_VERSION &&
                   cmd->cmdsize >= sizeof(struct build_version_command)) {
            out->minos = ((const struct build_version_command *)cmd)->minos;
        } else if (cmd->cmd == LC_SEGMENT_64 &&
                   cmd->cmdsize >= sizeof(struct segment_command_64)) {
            const struct segment_command_64 *seg =
                (const struct segment_command_64 *)cmd;
            if (strncmp(seg->segname, "__TEXT", sizeof seg->segname) == 0) {
                out->has_text = 1;
                out->text_vmaddr = seg->vmaddr;
                out->text_fileoff = seg->fileoff;
                out->text_filesize = seg->filesize;
            }
        }
        lc += cmd->cmdsize;
    }
    return 0;
}

// Parse `file`, selecting the x86_64 slice when one exists (else the first).
static int parse_image(const uint8_t *file, size_t size, image_info *out) {
    if (size < 4)
        return -1;
    uint32_t magic;
    memcpy(&magic, file, sizeof magic);

    if (magic == MH_MAGIC_64)
        return parse_thin(file, size, out);

    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        if (size < sizeof(struct fat_header))
            return -1;
        const struct fat_header *fh = (const struct fat_header *)file;
        uint32_t n = be32(fh->nfat_arch);
        if (n == 0 || n > 32 || size < sizeof *fh + (size_t)n * sizeof(struct fat_arch))
            return -1;
        const struct fat_arch *arch =
            (const struct fat_arch *)(file + sizeof *fh);
        int chosen = -1;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t off = be32(arch[i].offset);
            uint32_t len = be32(arch[i].size);
            if (off > size || len > size - off)
                continue;
            if (chosen < 0)
                chosen = (int)i;
            if (be32(arch[i].cputype) == CPU_TYPE_X86_64) {
                chosen = (int)i;
                break;
            }
        }
        if (chosen < 0)
            return -1;
        uint32_t off = be32(arch[chosen].offset);
        uint32_t len = be32(arch[chosen].size);
        return parse_thin(file + off, len, out);
    }
    return -1;
}

// Architecture summary for any Mach-O (no __TEXT requirement).
static void describe_arch(const image_info *img, char *buf, size_t cap) {
    snprintf(buf, cap, "%s (0x%x/0x%x, filetype %u)", cpu_name(img->cputype),
             img->cputype, img->cpusubtype, img->filetype);
}

static void format_uuid(const unsigned char u[16], char *buf, size_t cap) {
    snprintf(buf, cap,
             "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10],
             u[11], u[12], u[13], u[14], u[15]);
}

// ---------------------------------------------------------------------------
// file helpers
// ---------------------------------------------------------------------------

typedef struct {
    uint8_t *data;
    size_t size;
} mapped_file;

static int map_file(const char *path, mapped_file *out) {
    out->data = NULL;
    out->size = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return -1;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
        return -1;
    out->data = (uint8_t *)p;
    out->size = (size_t)st.st_size;
    return 0;
}

static void unmap_file(mapped_file *m) {
    if (m->data)
        munmap(m->data, m->size);
    m->data = NULL;
    m->size = 0;
}

// Read a small text file (NUL terminated).  Caller frees.
static char *read_text(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0 || n > 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    return buf;
}

// Minimal plist string lookup: first <key>...</key> then the next <string>.
static int plist_string(const char *text, const char *key, char *out, size_t cap) {
    out[0] = 0;
    char k[128];
    snprintf(k, sizeof k, "<key>%s</key>", key);
    const char *p = strstr(text, k);
    if (!p)
        return 0;
    const char *s = strstr(p, "<string>");
    const char *e = s ? strstr(s, "</string>") : NULL;
    if (!s || !e)
        return 0;
    s += 8;
    size_t n = (size_t)(e - s);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
    return 1;
}

// ---------------------------------------------------------------------------
// game bundle resolution
// ---------------------------------------------------------------------------

// Accepts a .app bundle or the executable itself.  On success `app` (may be
// empty) and `bin` are heap strings owned by the caller.
static int resolve_game(const char *arg, char **app_out, char **bin_out) {
    char *app = NULL;
    char *bin = NULL;
    struct stat st;

    if (stat(arg, &st) == 0 && S_ISDIR(st.st_mode)) {
        app = xstrdup(arg);
    } else {
        const char *dot = strstr(arg, ".app/");
        if (dot)
            app = strndup(arg, (size_t)(dot - arg) + 4);
    }

    if (app) {
        char plist_path[1200];
        snprintf(plist_path, sizeof plist_path, "%s/Contents/Info.plist", app);
        char *plist = read_text(plist_path);
        char exe[256] = "hoi4";
        if (plist) {
            plist_string(plist, "CFBundleExecutable", exe, sizeof exe);
            free(plist);
        }
        char p[1400];
        snprintf(p, sizeof p, "%s/Contents/MacOS/%s", app, exe);
        bin = xstrdup(p);
        if (stat(bin, &st) != 0) {
            free(bin);
            bin = NULL;
        }
    } else {
        bin = xstrdup(arg);
        if (stat(bin, &st) != 0) {
            free(bin);
            bin = NULL;
        }
    }

    if (!bin) {
        free(app);
        return -1;
    }
    *app_out = app;
    *bin_out = bin;
    return 0;
}

// ---------------------------------------------------------------------------
// sites
// ---------------------------------------------------------------------------

static int site_id_by_name(const char *name) {
    for (int i = 0; i < hoi4_shim_site_count(); i++) {
        const site_desc *d = hoi4_shim_site(i);
        if (d && strcmp(d->name, name) == 0)
            return i;
    }
    return -1;
}

static int override_enabled(int id, const site_override *ov, int n) {
    const site_desc *d = hoi4_shim_site(id);
    for (int i = 0; i < n; i++) {
        if (strcmp(ov[i].name, d->name) == 0)
            return ov[i].enabled; // -1 unspecified
    }
    return -1;
}

static int override_vmaddr(int id, const site_override *ov, int n,
                           uintptr_t *out) {
    const site_desc *d = hoi4_shim_site(id);
    for (int i = 0; i < n; i++) {
        if (strcmp(ov[i].name, d->name) == 0 && ov[i].has_vmaddr) {
            *out = ov[i].vmaddr;
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s [--game PATH] [--shim PATH] [--config PATH]\n"
            "\n"
            "  --game    hoi4.app bundle or the hoi4 executable\n"
            "            (default: /Applications/hoi4.app)\n"
            "  --shim    shim.dylib to inspect (default: next to this tool)\n"
            "  --config  sites.ini (default: ~/Library/Application Support/"
            "hoi4-shim/sites.ini)\n",
            argv0);
}

int main(int argc, char **argv) {
    const char *game_arg = "/Applications/hoi4.app";
    const char *shim_arg = NULL;
    const char *config_arg = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
            game_arg = argv[++i];
        } else if (strcmp(argv[i], "--shim") == 0 && i + 1 < argc) {
            shim_arg = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_arg = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    printf("hoi4-shim-doctor\n\n");

    // -- shim path default: next to this executable -------------------------
    char shim_default[1200];
    if (!shim_arg) {
        char self[1024];
        uint32_t sz = sizeof self;
        if (_NSGetExecutablePath(self, &sz) == 0) {
            char *slash = strrchr(self, '/');
            if (slash)
                *slash = 0;
            snprintf(shim_default, sizeof shim_default, "%s/shim.dylib", self);
        } else {
            snprintf(shim_default, sizeof shim_default, "shim.dylib");
        }
        shim_arg = shim_default;
    }

    // -- game --------------------------------------------------------------
    char *app = NULL;
    char *bin = NULL;
    if (resolve_game(game_arg, &app, &bin) != 0) {
        fail("game not found at %s", game_arg);
        note("pass --game /path/to/hoi4.app (or the hoi4 executable)");
        return 2;
    }
    printf("game:    %s\n", app ? app : "(bundle path not given)");
    printf("binary:  %s\n", bin);

    mapped_file game = {0};
    if (map_file(bin, &game) != 0) {
        fail("cannot read %s", bin);
        free(app);
        free(bin);
        return 2;
    }

    image_info gi = {0};
    if (parse_image(game.data, game.size, &gi) != 0) {
        fail("not a readable Mach-O image");
        unmap_file(&game);
        free(app);
        free(bin);
        return 2;
    }

    char archbuf[128];
    describe_arch(&gi, archbuf, sizeof archbuf);
    if (gi.cputype == CPU_TYPE_X86_64)
        ok("game architecture: %s", archbuf);
    else
        fail("game architecture is %s; the shim is x86_64 only", archbuf);

    char uuidbuf[64] = "unknown";
    if (gi.has_uuid)
        format_uuid(gi.uuid, uuidbuf, sizeof uuidbuf);
    printf("uuid:    %s\n", uuidbuf);
    if (gi.minos)
        printf("minos:   %u.%u\n", gi.minos >> 16, (gi.minos >> 8) & 0xff);

    char version[128] = "";
    char build[128] = "";
    if (app) {
        char plist_path[1300];
        snprintf(plist_path, sizeof plist_path, "%s/Contents/Info.plist", app);
        char *plist = read_text(plist_path);
        if (plist) {
            plist_string(plist, "CFBundleShortVersionString", version,
                         sizeof version);
            plist_string(plist, "CFBundleVersion", build, sizeof build);
            free(plist);
        }
    }
    if (!version[0])
        snprintf(version, sizeof version, "unknown");
    if (!build[0])
        snprintf(build, sizeof build, "unknown");
    if (strcmp(version, "unknown") == 0)
        note("game version: %s (Info.plist has no CFBundleShortVersionString)",
             version);
    else
        printf("version: %s (%s)\n", version, build);

    // -- shim --------------------------------------------------------------
    mapped_file shim = {0};
    if (map_file(shim_arg, &shim) != 0) {
        fail("shim not found or unreadable at %s", shim_arg);
    } else {
        image_info si = {0};
        if (parse_image(shim.data, shim.size, &si) != 0) {
            fail("shim is not a readable Mach-O image: %s", shim_arg);
        } else {
            describe_arch(&si, archbuf, sizeof archbuf);
            if (si.cputype == CPU_TYPE_X86_64)
                ok("shim architecture: %s", archbuf);
            else
                fail("shim architecture is %s; expected x86_64", archbuf);
        }
        printf("shim:    %s\n", shim_arg);
    }

    // -- config ------------------------------------------------------------
    char config_default[1200];
    if (!config_arg) {
        const char *home = getenv("HOME");
        snprintf(config_default, sizeof config_default,
                 "%s/Library/Application Support/hoi4-shim/sites.ini",
                 home ? home : ".");
        config_arg = config_default;
    }
    site_override ov[SITE_MAX_OVERRIDES];
    memset(ov, 0, sizeof ov);
    int ov_count = 0;
    char *ini = read_text(config_arg);
    if (!ini) {
        note("config: %s not present (all sites enabled by default)", config_arg);
    } else {
        ov_count = hoi4_shim_parse_sites_ini(ini, ov, SITE_MAX_OVERRIDES);
        free(ini);
        if (ov_count < 0) {
            fail("config: %s could not be parsed", config_arg);
            ov_count = 0;
        } else {
            ok("config: %s (%d section%s)", config_arg, ov_count,
               ov_count == 1 ? "" : "s");
            for (int i = 0; i < ov_count; i++) {
                int id = site_id_by_name(ov[i].name);
                if (id < 0)
                    note("unknown site in config: [%s]", ov[i].name);
                else if (ov[i].has_vmaddr)
                    note("[%s] vmaddr=0x%lx enabled=%d", ov[i].name,
                         (unsigned long)ov[i].vmaddr, ov[i].enabled);
                else
                    note("[%s] enabled=%d", ov[i].name, ov[i].enabled);
            }
        }
    }

    // -- per-site signature verification -----------------------------------
    printf("\nsites:\n");
    int n_hint = 0, n_scan = 0, n_miss = 0, n_amb = 0, n_disabled = 0;
    if (!gi.has_text) {
        fail("game image has no __TEXT segment; cannot verify sites");
    } else if (gi.text_fileoff > game.size ||
               gi.text_filesize > game.size - gi.text_fileoff) {
        fail("__TEXT range lies outside the file");
    } else {
        const uint8_t *text = game.data + (size_t)gi.text_fileoff;
        size_t text_len = (size_t)gi.text_filesize;

        for (int i = 0; i < hoi4_shim_site_count(); i++) {
            const site_desc *d = hoi4_shim_site(i);
            int enabled = override_enabled(i, ov, ov_count);
            if (enabled == 0) {
                printf("  [--]   %-18s disabled by config\n", d->name);
                n_disabled++;
                continue;
            }

            uintptr_t hint = d->vmaddr_hint;
            override_vmaddr(i, ov, ov_count, &hint);

            int hint_ok = 0;
            if (hint >= gi.text_vmaddr &&
                hint + d->window_len <= gi.text_vmaddr + text_len) {
                size_t off = (size_t)(hint - gi.text_vmaddr);
                if (hoi4_shim_sig_match(text + off, d->sig, d->mask,
                                        d->window_len))
                    hint_ok = 1;
            }
            if (hint_ok) {
                printf("  [hint] %-18s 0x%lx\n", d->name, (unsigned long)hint);
                n_hint++;
                continue;
            }

            uintptr_t off = 0;
            size_t n = hoi4_shim_scan_masked(text, text_len, d->sig, d->mask,
                                            d->window_len, &off);
            if (n == 1) {
                printf("  [scan] %-18s 0x%llx (hint 0x%lx did not match)\n",
                       d->name, (unsigned long long)(gi.text_vmaddr + off),
                       (unsigned long)hint);
                n_scan++;
            } else if (n == 0) {
                printf("  [miss] %-18s no match in __TEXT\n", d->name);
                n_miss++;
            } else {
                printf("  [amb]  %-18s multiple matches\n", d->name);
                n_amb++;
            }
        }
    }

    printf("\nsummary: %d sites, hint=%d scan=%d miss=%d ambiguous=%d "
           "disabled=%d\n",
           hoi4_shim_site_count(), n_hint, n_scan, n_miss, n_amb, n_disabled);

    if (n_miss || n_amb)
        g_failures++;
    if (g_failures == 0) {
        printf("result: OK\n");
    } else {
        printf("result: FAIL (%d check%s)\n", g_failures,
               g_failures == 1 ? "" : "s");
    }

    unmap_file(&shim);
    unmap_file(&game);
    free(app);
    free(bin);
    return g_failures ? 1 : 0;
}
