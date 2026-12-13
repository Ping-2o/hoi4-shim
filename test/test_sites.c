// Offline test for the central site machinery: the masked-signature scanner
// and the sites.ini parser.  Both are pure functions exported from shim.dylib,
// so this binary has no link-time dependency on the shim.

#include "peace.h"
#include "sites.h"

#include <fcntl.h>
#include <mach-o/loader.h>
#include <mach/vm_prot.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static void test_scan(void) {
    // DE ?? BE EF: the second byte is a wildcard.
    static const unsigned char sig[] = {0xDE, 0xAD, 0xBE, 0xEF};
    static const unsigned char mask[] = {0xFF, 0x00, 0xFF, 0xFF};

    // Unique match at offset 3.
    static const unsigned char one[] = {0x00, 0x01, 0x02, 0xDE, 0x99, 0xBE,
                                        0xEF, 0x03, 0x04};
    uintptr_t off = 0;
    CHECK(hoi4_shim_scan_masked(one, sizeof one, sig, mask, sizeof sig, &off) == 1);
    CHECK(off == 3);

    // The wildcard byte must not matter.
    static const unsigned char other_wild[] = {0xDE, 0x42, 0xBE, 0xEF};
    CHECK(hoi4_shim_scan_masked(other_wild, sizeof other_wild, sig, mask,
                                sizeof sig, &off) == 1);
    CHECK(off == 0);

    // No match.
    static const unsigned char none[] = {0xDE, 0x00, 0xBE, 0x00, 0xDE, 0x00};
    CHECK(hoi4_shim_scan_masked(none, sizeof none, sig, mask, sizeof sig, &off) == 0);

    // Ambiguous: two matches, capped at 2.
    static const unsigned char two[] = {0xDE, 0x11, 0xBE, 0xEF, 0x00, 0xDE,
                                        0x22, 0xBE, 0xEF};
    CHECK(hoi4_shim_scan_masked(two, sizeof two, sig, mask, sizeof sig, &off) == 2);
    CHECK(off == 0);

    // Exact mask (NULL) still works.
    static const unsigned char exact[] = {0x01, 0x02, 0x03, 0x04};
    static const unsigned char esig[] = {0x02, 0x03};
    CHECK(hoi4_shim_scan_masked(exact, sizeof exact, esig, NULL, sizeof esig,
                                &off) == 1);
    CHECK(off == 1);

    // A signature longer than the buffer cannot match.
    CHECK(hoi4_shim_scan_masked(exact, 2, esig, NULL, sizeof esig, &off) == 0);
}

static void test_hint(void) {
    // Same synthetic signature/buffer shape as test_scan: DE ?? BE EF.
    static const unsigned char sig[] = {0xDE, 0xAD, 0xBE, 0xEF};
    static const unsigned char mask[] = {0xFF, 0x00, 0xFF, 0xFF};
    enum { TEXT_OFF = 0x100, IMAGE_LEN = 0x200 };
    static unsigned char image[IMAGE_LEN] __attribute__((aligned(8)));

    memset(image, 0, sizeof image);
    struct mach_header_64 *mh = (struct mach_header_64 *)image;
    mh->magic = MH_MAGIC_64;
    mh->ncmds = 2;
    mh->sizeofcmds = 2 * sizeof(struct segment_command_64);

    struct segment_command_64 *seg = (struct segment_command_64 *)(mh + 1);

    // __PAGEZERO is first and not readable: the segment walk must advance past
    // it instead of stalling on the same load command.
    seg[0].cmd = LC_SEGMENT_64;
    seg[0].cmdsize = sizeof(struct segment_command_64);
    snprintf(seg[0].segname, sizeof seg[0].segname, "__PAGEZERO");
    seg[0].vmaddr = 0;
    seg[0].vmsize = TEXT_OFF;
    seg[0].initprot = 0;

    // __TEXT maps buffer offset == vmaddr, so a hint is a buffer offset.
    seg[1].cmd = LC_SEGMENT_64;
    seg[1].cmdsize = sizeof(struct segment_command_64);
    snprintf(seg[1].segname, sizeof seg[1].segname, "__TEXT");
    seg[1].vmaddr = TEXT_OFF;
    seg[1].vmsize = IMAGE_LEN - TEXT_OFF;
    seg[1].initprot = VM_PROT_READ | VM_PROT_EXECUTE;

    unsigned char *at = image + TEXT_OFF + 3;
    at[0] = sig[0];
    at[1] = 0x42; // wildcard byte: must not matter
    at[2] = sig[2];
    at[3] = sig[3];

    // The signature is exactly at the hint: it must resolve as a hint.
    CHECK(hoi4_shim_test_hint(image, sizeof image, TEXT_OFF + 3, sig, mask,
                              sizeof sig) == 1);
    // One byte off is not a match.
    CHECK(hoi4_shim_test_hint(image, sizeof image, TEXT_OFF + 2, sig, mask,
                              sizeof sig) == 0);
    // Inside non-executable __PAGEZERO: never a hint target.
    CHECK(hoi4_shim_test_hint(image, sizeof image, 0x10, sig, mask,
                              sizeof sig) == 0);
}

// ---------------------------------------------------------------------------
// signature/window match against the real 1.17 game binary
//
// The binary is optional: the test skips when it is not installed.  It reuses
// the shim's own site table and masked matcher, so a stale signature or a
// duplicated window fails here (and in the doctor) long before the game runs.
// ---------------------------------------------------------------------------

static const char *find_game_binary(void) {
    const char *env = getenv("HOI4_TEST_GAME");
    if (env && *env)
        return env;
    static const char *candidates[] = {
        "/Applications/hoi4.app/Contents/MacOS/hoi4",
        "/Applications/Hearts of Iron IV.app/Contents/MacOS/hoi4",
    };
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
        struct stat st;
        if (stat(candidates[i], &st) == 0)
            return candidates[i];
    }
    const char *home = getenv("HOME");
    static char doc[1024];
    if (home) {
        snprintf(doc, sizeof doc, "%s/Documents/hoi4.app/Contents/MacOS/hoi4",
                 home);
        struct stat st;
        if (stat(doc, &st) == 0)
            return doc;
    }
    return NULL;
}

static void test_game_signatures(void) {
    const char *path = find_game_binary();
    if (!path) {
        printf("sites/game test: SKIP (no game binary; set HOI4_TEST_GAME)\n");
        return;
    }

    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) {
        if (fd >= 0)
            close(fd);
        CHECK(0 && "game binary not readable");
        return;
    }
    const unsigned char *file =
        mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED) {
        CHECK(0 && "game binary not mappable");
        return;
    }

    const struct mach_header_64 *mh = (const struct mach_header_64 *)file;
    CHECK(mh->magic == MH_MAGIC_64);
    uintptr_t text_vmaddr = 0, text_fileoff = 0, text_filesize = 0;
    if (mh->magic == MH_MAGIC_64) {
        const unsigned char *p = (const unsigned char *)(mh + 1);
        for (uint32_t i = 0; i < mh->ncmds; i++) {
            const struct load_command *lc = (const struct load_command *)p;
            if (lc->cmd == LC_SEGMENT_64) {
                const struct segment_command_64 *seg =
                    (const struct segment_command_64 *)lc;
                if (strncmp(seg->segname, "__TEXT", sizeof seg->segname) == 0) {
                    text_vmaddr = (uintptr_t)seg->vmaddr;
                    text_fileoff = (uintptr_t)seg->fileoff;
                    text_filesize = (uintptr_t)seg->filesize;
                }
            }
            p += lc->cmdsize;
        }
    }
    CHECK(text_vmaddr != 0 && text_filesize != 0);

    if (text_vmaddr && text_filesize) {
        const unsigned char *text = file + text_fileoff;
        int checked = 0;
        for (int i = 0; i < hoi4_shim_site_count(); i++) {
            const site_desc *d = hoi4_shim_site(i);
            if (!d || !d->sig || !d->window_len)
                continue;
            CHECK(d->vmaddr_hint >= text_vmaddr);
            CHECK(d->vmaddr_hint + d->window_len <= text_vmaddr + text_filesize);
            if (d->vmaddr_hint < text_vmaddr ||
                d->vmaddr_hint + d->window_len > text_vmaddr + text_filesize)
                continue;
            uintptr_t want = d->vmaddr_hint - text_vmaddr;
            CHECK(hoi4_shim_sig_match(text + want, d->sig, d->mask,
                                      d->window_len));
            uintptr_t off = 0;
            size_t n = hoi4_shim_scan_masked(text, text_filesize, d->sig,
                                            d->mask, d->window_len, &off);
            if (n != 1 || off != want) {
                fprintf(stderr,
                        "FAIL site %s: scan matches=%zu off=0x%lx want=0x%lx\n",
                        d->name, n, (unsigned long)off, (unsigned long)want);
                failures++;
            }
            checked++;
        }
        CHECK(checked == hoi4_shim_site_count());

        // Feature 3: CTaskThread::Run is derived from WORKER_INC without its
        // own signature.  Keep the delta and the 15-byte copied prologue in
        // sync with render.c (WORKER_ENTRY_DELTA / worker_entry_prologue).
        const site_desc *wi = hoi4_shim_site(SITE_WORKER_INC);
        enum { WORKER_ENTRY_DELTA = 0x83, WORKER_ENTRY_COPY = 15 };
        static const unsigned char worker_prologue[WORKER_ENTRY_COPY] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
            0x54, 0x53, 0x48, 0x83, 0xec, 0x10};
        CHECK(wi != NULL);
        if (wi) {
            CHECK(wi->vmaddr_hint == 0x102a16e33);
            uintptr_t entry = wi->vmaddr_hint - WORKER_ENTRY_DELTA;
            CHECK(entry == 0x102a16db0);
            CHECK(entry >= text_vmaddr);
            CHECK(entry + WORKER_ENTRY_COPY <= text_vmaddr + text_filesize);
            if (entry >= text_vmaddr &&
                entry + WORKER_ENTRY_COPY <= text_vmaddr + text_filesize)
                CHECK(hoi4_shim_sig_match(text + (entry - text_vmaddr),
                                          worker_prologue, NULL,
                                          WORKER_ENTRY_COPY));
        }

        // Feature 4: the caller anchor decodes the same begin/end addresses
        // as the two callee signatures.
        uintptr_t rb = 0, re = 0;
        CHECK(hoi4_shim_test_peace_rel32(text, text_filesize, text_vmaddr, &rb,
                                         &re) == 1);
        CHECK(rb == hoi4_shim_site(SITE_THEATRE_BEGIN)->vmaddr_hint);
        CHECK(re == hoi4_shim_site(SITE_THEATRE_END)->vmaddr_hint);

        printf("sites/game test: PASS (%d sites against %s)\n", checked, path);
    }

    munmap((void *)file, (size_t)st.st_size);
}

// ---------------------------------------------------------------------------
// LC_UUID versioning, merge and atomic rewrite
// ---------------------------------------------------------------------------

static void test_uuid(void) {
    CHECK(hoi4_shim_uuid_equal("D7EC9213-B425-327C-BE2A-2DCF08F369E4",
                               "d7ec9213b425327cbe2a2dcf08f369e4"));
    CHECK(hoi4_shim_uuid_equal("D7EC9213-B425-327C-BE2A-2DCF08F369E4",
                               "D7EC9213-B425-327C-BE2A-2DCF08F369E5") == 0);
    CHECK(hoi4_shim_uuid_equal(NULL, "D7EC9213-B425-327C-BE2A-2DCF08F369E4") == 0);
    CHECK(hoi4_shim_uuid_equal("unknown", "unknown") == 0);

    static const char ini[] = "# c\n"
                              "uuid = D7EC9213-B425-327C-BE2A-2DCF08F369E4\n"
                              "[inflate]\n"
                              "uuid = AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
                              "enabled = 1\n";
    char out[40];
    CHECK(hoi4_shim_parse_sites_ini_uuid(ini, out, sizeof out) == 1);
    CHECK(strcmp(out, "D7EC9213-B425-327C-BE2A-2DCF08F369E4") == 0);
    CHECK(hoi4_shim_parse_sites_ini_uuid("[a]\nuuid = x\n", out, sizeof out) == 0);
    CHECK(hoi4_shim_parse_sites_ini_uuid(NULL, out, sizeof out) == -1);

    const char *img = "D7EC9213-B425-327C-BE2A-2DCF08F369E4";
    CHECK(hoi4_shim_need_rescan(img, img, 0, 0) == 0);
    CHECK(hoi4_shim_need_rescan("AAAA9213-B425-327C-BE2A-2DCF08F369E4", img, 0,
                               0) == 1);
    CHECK(hoi4_shim_need_rescan(img, img, 1, 0) == 1); // forced
    CHECK(hoi4_shim_need_rescan(img, img, 0, 1) == 1); // hints disabled
    CHECK(hoi4_shim_need_rescan(NULL, img, 0, 0) == 1); // fresh file
    CHECK(hoi4_shim_need_rescan(NULL, "unknown", 0, 0) == 0);
}

static void test_merge(void) {
    static const char old[] =
        "uuid = AAAA9213-B425-327C-BE2A-2DCF08F369E4\n"
        "# keep this comment\n"
        "\n"
        "[inflate]\n"
        "enabled = 0\n"
        "vmaddr = 0x1234\n"
        "\n"
        "[deflate]\n"
        "enabled = 1\n"
        "vmaddr = 0x9999 # auto\n"
        "custom = kept\n"
        "\n"
        "[my custom site]\n"
        "foo = bar\n";

    site_override res[3];
    memset(res, 0, sizeof res);
    snprintf(res[0].name, sizeof res[0].name, "inflate");
    res[0].vmaddr = 0x1111;
    res[0].has_vmaddr = 1;
    snprintf(res[1].name, sizeof res[1].name, "deflate");
    res[1].vmaddr = 0x2222;
    res[1].has_vmaddr = 1;
    snprintf(res[2].name, sizeof res[2].name, "crc32");
    res[2].vmaddr = 0x3333;
    res[2].has_vmaddr = 1;

    char out[4096];
    CHECK(hoi4_shim_merge_sites_ini(old, "NEW-UUID", res, 3, out, sizeof out) ==
          0);
    CHECK(strstr(out, "uuid = NEW-UUID") != NULL);
    CHECK(strstr(out, "AAAA9213") == NULL);
    CHECK(strstr(out, "# keep this comment") != NULL);
    // enabled flags survive
    CHECK(strstr(out, "[inflate]\nenabled = 0") != NULL);
    CHECK(strstr(out, "[deflate]\nenabled = 1") != NULL);
    // a manual vmaddr is preserved, an auto one is regenerated
    CHECK(strstr(out, "vmaddr = 0x1234") != NULL);
    CHECK(strstr(out, "vmaddr = 0x1111") == NULL);
    CHECK(strstr(out, "vmaddr = 0x2222 # auto") != NULL);
    CHECK(strstr(out, "0x9999") == NULL);
    CHECK(strstr(out, "custom = kept") != NULL);
    CHECK(strstr(out, "[my custom site]\nfoo = bar") != NULL);
    // a missing resolved site is appended
    CHECK(strstr(out, "[crc32]\nvmaddr = 0x3333 # auto") != NULL);

    // Too small a buffer is an error, not a truncated file.
    CHECK(hoi4_shim_merge_sites_ini(old, "NEW-UUID", res, 3, out, 8) == -1);
}

static void test_rewrite(void) {
    char dir[] = "/tmp/hoi4-shim-sites-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[1024];
    snprintf(path, sizeof path, "%s/sites.ini", dir);

    static const char old[] = "[inflate]\nenabled = 0\n";
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs(old, f);
        fclose(f);
    }

    site_override res[1];
    memset(res, 0, sizeof res);
    snprintf(res[0].name, sizeof res[0].name, "inflate");
    res[0].vmaddr = 0x4242;
    res[0].has_vmaddr = 1;

    CHECK(hoi4_shim_rewrite_sites_ini(path, "UUID-1", res, 1) == 0);

    char buf[4096];
    buf[0] = 0;
    f = fopen(path, "rb");
    CHECK(f != NULL);
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f)
        fclose(f);
    buf[n] = 0;
    CHECK(strstr(buf, "uuid = UUID-1") != NULL);
    CHECK(strstr(buf, "enabled = 0") != NULL);
    CHECK(strstr(buf, "vmaddr = 0x4242 # auto") != NULL);

    char bak[1024];
    snprintf(bak, sizeof bak, "%s.bak", path);
    f = fopen(bak, "rb");
    CHECK(f != NULL);
    n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f)
        fclose(f);
    buf[n] = 0;
    CHECK(strcmp(buf, old) == 0);

    // A bad path fails cleanly.
    CHECK(hoi4_shim_rewrite_sites_ini("/nonexistent-dir/x/sites.ini", "U",
                                      res, 1) != 0);
}

// call rel32: target = next_rip + rel32.
static void test_rel32(void) {
    unsigned char call[5] = {0xE8, 0x05, 0x00, 0x00, 0x00};
    uintptr_t t = 0;
    CHECK(hoi4_shim_decode_call_rel32(call, &t) == 1);
    CHECK(t == (uintptr_t)call + 10);

    unsigned char not_call[5] = {0x90, 0, 0, 0, 0};
    CHECK(hoi4_shim_decode_call_rel32(not_call, &t) == 0);
    CHECK(hoi4_shim_decode_call_rel32(NULL, &t) == 0);
}

static site_override *find(site_override *ov, int n, const char *name) {
    for (int i = 0; i < n; i++) {
        if (strcmp(ov[i].name, name) == 0)
            return &ov[i];
    }
    return NULL;
}

static void test_config(void) {
    static const char ini[] =
        "# comment\n"
        "; another comment\n"
        "\n"
        "[inflate]\n"
        "enabled = 0\n"
        "vmaddr = 0x1029922d0\n"
        "\n"
        "[crc32]\n"
        "enabled = true\n"
        "bogus = 1\n"
        "\n"
        "[inflate]\n"
        "enabled = 1\n"
        "[not a real site]\n"
        "enabled = 0\n";

    site_override ov[8];
    memset(ov, 0, sizeof ov);
    int n = hoi4_shim_parse_sites_ini(ini, ov, 8);
    CHECK(n == 3);

    site_override *inf = find(ov, n, "inflate");
    CHECK(inf != NULL);
    if (inf) {
        CHECK(inf->enabled == 1); // duplicate section merged, last value wins
        CHECK(inf->has_vmaddr == 1);
        CHECK(inf->vmaddr == 0x1029922d0);
    }

    site_override *crc = find(ov, n, "crc32");
    CHECK(crc != NULL);
    if (crc) {
        CHECK(crc->enabled == 1);
        CHECK(crc->has_vmaddr == 0);
    }

    // Unknown keys are ignored, unknown sections are still stored.
    CHECK(find(ov, n, "not a real site") != NULL);

    // A key before any section is ignored.
    site_override ov2[4];
    memset(ov2, 0, sizeof ov2);
    CHECK(hoi4_shim_parse_sites_ini("enabled = 0\n", ov2, 4) == 0);

    // Capacity is respected.
    site_override ov3[1];
    memset(ov3, 0, sizeof ov3);
    CHECK(hoi4_shim_parse_sites_ini("[a]\n[b]\n[c]\n", ov3, 1) == 1);
    CHECK(strcmp(ov3[0].name, "a") == 0);

    // Bad arguments.
    CHECK(hoi4_shim_parse_sites_ini(NULL, ov, 8) == -1);
    CHECK(hoi4_shim_parse_sites_ini(ini, NULL, 8) == -1);
}

int main(void) {
    test_scan();
    test_hint();
    test_config();
    test_uuid();
    test_merge();
    test_rewrite();
    test_rel32();
    test_game_signatures();

    if (failures) {
        fprintf(stderr, "sites test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("sites test: PASS\n");
    return 0;
}
