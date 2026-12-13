// Offline tests for the peace batching layer.
//
//  1. the header-only TLS scope bookkeeping (plain, nested, exceptional)
//  2. patch-byte correctness on the exact 1.17 prologues (assembly stubs)
//  3. the embedded signature windows against a real 1.17 binary when one is
//     passed as argv[1] or HOI4_SHIM_TEST_GAME
//
// The patch helper is resolved from the injected shim at run time, like
// test_hook/test_patch.

#include "peace_scope.h"
#include "hook.h"

#include <fcntl.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern char test_peace_vfunc5_seq[];
extern char test_peace_begin_seq[];
extern char test_peace_end_seq[];

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

// ---------------------------------------------------------------------------
// 1. TLS depth bookkeeping
// ---------------------------------------------------------------------------

static void test_scope_basic(void) {
    peace_scope s;
    peace_scope_init(&s);

    // Outside any scope there is no held bundle.
    CHECK(peace_note_inner_end(&s, 3) == PEACE_END_OUTSIDE);

    CHECK(peace_enter(&s) == 1); // outermost: begin here
    CHECK(s.rounds == 1);
    peace_hold(&s, 5);
    CHECK(s.entry_depth == 5);

    CHECK(peace_enter(&s) == 0); // re-entrant call: no second begin
    CHECK(peace_leave(&s) == 0); // inner leave: still in scope
    CHECK(peace_leave(&s) == 1); // outermost: end here
    CHECK(s.batch == 0);
}

static void test_scope_nested(void) {
    peace_scope s;
    peace_scope_init(&s);

    CHECK(peace_enter(&s) == 1);
    peace_hold(&s, 0);
    CHECK(peace_enter(&s) == 0);
    CHECK(peace_leave(&s) == 0);
    CHECK(peace_leave(&s) == 1);

    // A second round starts clean; hold() records the new depth.
    CHECK(peace_enter(&s) == 1);
    CHECK(s.entry_depth == 0);
    peace_hold(&s, 2);
    CHECK(s.entry_depth == 2);
    CHECK(peace_leave(&s) == 1);
    CHECK(s.rounds == 2);
}

static void test_scope_inner_ends(void) {
    peace_scope s;
    peace_scope_init(&s);

    CHECK(peace_enter(&s) == 1);
    peace_hold(&s, 0);

    // An inner pair ends while our reference is held: no zero transition.
    CHECK(peace_note_inner_end(&s, 1) == PEACE_END_SUPPRESSED);
    CHECK(s.inner_ends == 1);
    CHECK(s.suppressed == 1);

    // An unbalanced end reaches zero and consumes the reference we hold.
    CHECK(peace_note_inner_end(&s, 0) == PEACE_END_REARM);
    CHECK(s.rearmed == 1);
    CHECK(peace_leave(&s) == 1); // our end still runs and is balanced
}

static void test_scope_exception(void) {
    peace_scope s;
    peace_scope_init(&s);

    // Unwinding out of vFunc_5: no inner ends, but the cleanup still leaves
    // and must issue the matching end.
    CHECK(peace_enter(&s) == 1);
    peace_hold(&s, 1);
    CHECK(peace_leave(&s) == 1);
    CHECK(s.batch == 0);

    // The next round is unaffected.
    CHECK(peace_enter(&s) == 1);
    CHECK(s.entry_depth == 0);
    CHECK(peace_leave(&s) == 1);
    CHECK(s.rounds == 2);
}

static void test_scope_stale_leave(void) {
    peace_scope s;
    peace_scope_init(&s);
    CHECK(peace_leave(&s) == 0);
    CHECK(s.batch == 0);
}

// ---------------------------------------------------------------------------
// 2. patch-byte correctness on the 1.17 prologues
// ---------------------------------------------------------------------------

static void check_patch(char *stub, const unsigned char *window, size_t copy_len) {
    static const unsigned char jmp[5] = {0xE9, 0, 0, 0, 0};
    CHECK(memcmp(stub, window, copy_len) == 0);

    int r = hoi4_shim_patch_text_seq(stub, window, copy_len, 0, jmp, sizeof jmp);
    CHECK(r == 0);
    CHECK(memcmp(stub, jmp, sizeof jmp) == 0);

    unsigned char patched[8];
    memcpy(patched, window, copy_len);
    memcpy(patched, jmp, sizeof jmp);
    r = hoi4_shim_patch_text_seq(stub, patched, copy_len, 0, window,
                                 sizeof jmp);
    CHECK(r == 0);
    CHECK(memcmp(stub, window, copy_len) == 0);
}

static void test_patch_bytes(void) {
    static const unsigned char vfunc5[6] =
        {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57};
    static const unsigned char begin[8] =
        {0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10};
    static const unsigned char end[5] = {0x55, 0x48, 0x89, 0xe5, 0x53};

    check_patch(test_peace_vfunc5_seq, vfunc5, sizeof vfunc5);
    check_patch(test_peace_begin_seq, begin, sizeof begin);
    check_patch(test_peace_end_seq, end, sizeof end);
}

// ---------------------------------------------------------------------------
// 3. signature windows against the 1.17 binary (optional)
// ---------------------------------------------------------------------------

typedef struct {
    const char *name;
    uint64_t fileoff; // vmaddr - 0x100000000 for this thin x86_64 build
    const unsigned char *bytes;
    size_t len;
    size_t copy_len;
    size_t insn[3]; // whole-instruction lengths covering copy_len
} window_desc;

static const unsigned char win_vfunc5[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,
    0x81,0xec,0xc8,0x00,0x00,0x00,0x49,0x89,0xf7,0x49,0x89,0xfc,0x81,0xfa,
    0x07,0x31,0x00,0x00};
static const unsigned char win_begin[] = {
    0x55,0x48,0x89,0xe5,0x48,0x83,0xec,0x10,0x48,0x8d,0x05,0xe2,0x15,0xa9,
    0x02,0x80,0x38,0x00,0x74,0x54,0x80,0x3d,0xe1};
static const unsigned char win_end[] = {
    0x55,0x48,0x89,0xe5,0x53,0x48,0x83,0xec,0x18,0x8b,0x15,0x21,0xa5,0x9c,
    0x02};

static const window_desc g_windows[] = {
    {"PEACE_VFUNC5", 0x1248200, win_vfunc5, sizeof win_vfunc5, 6, {1, 3, 2}},
    {"THEATRE_BEGIN", 0xa674b0, win_begin, sizeof win_begin, 8, {1, 3, 4}},
    {"THEATRE_END", 0xa67540, win_end, sizeof win_end, 5, {1, 3, 1}},
};

static void test_windows_against_binary(const char *path) {
    if (!path || !*path) {
        printf("binary check: skipped (no game path)\n");
        return;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("binary check: skipped (%s not readable)\n", path);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        printf("binary check: skipped (stat failed)\n");
        return;
    }
    void *map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        printf("binary check: skipped (mmap failed)\n");
        return;
    }
    const unsigned char *base = (const unsigned char *)map;
    size_t size = (size_t)st.st_size;
    if (size < sizeof(struct mach_header_64) ||
        ((const struct mach_header_64 *)base)->magic != MH_MAGIC_64) {
        printf("binary check: skipped (not a thin 64-bit Mach-O)\n");
        munmap(map, size);
        return;
    }

    for (size_t i = 0; i < sizeof g_windows / sizeof g_windows[0]; i++) {
        const window_desc *w = &g_windows[i];
        size_t boundary = 0;
        for (size_t j = 0; j < sizeof w->insn / sizeof w->insn[0]; j++)
            boundary += w->insn[j];
        CHECK(boundary == w->copy_len);
        if (w->fileoff + w->len > size) {
            fprintf(stderr, "FAIL %s: window past EOF\n", w->name);
            failures++;
            continue;
        }
        if (memcmp(base + w->fileoff, w->bytes, w->len) != 0) {
            fprintf(stderr, "FAIL %s: signature mismatch at 0x%llx\n", w->name,
                    (unsigned long long)w->fileoff);
            failures++;
            continue;
        }
        printf("binary check: %s OK at 0x%llx (copy_len %zu)\n", w->name,
               (unsigned long long)w->fileoff, w->copy_len);
    }
    munmap(map, size);
}

// ---------------------------------------------------------------------------

int main(int argc, char **argv) {
    test_scope_basic();
    test_scope_nested();
    test_scope_inner_ends();
    test_scope_exception();
    test_scope_stale_leave();
    test_patch_bytes();

    const char *game = argc > 1 ? argv[1] : getenv("HOI4_SHIM_TEST_GAME");
    test_windows_against_binary(game);

    if (failures) {
        fprintf(stderr, "peace test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("peace test: PASS\n");
    return 0;
}
