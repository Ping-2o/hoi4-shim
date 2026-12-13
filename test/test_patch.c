// Offline test for the runtime byte-patch layer.
//
// test_patch_stubs.S contains the same `mov eax,imm32; xchg [mem],eax` sequence
// as the HOI4 1.17 state-release site.  Rewriting 0x87 (xchg) to 0x89 (mov)
// must (a) leave the stored value identical, (b) really change the opcode in
// memory, and (c) refuse a wrong signature without touching the byte.

#include "patch.h"
#include "hook.h"

#include <stdio.h>
#include <string.h>

// test_patch_stubs.S
unsigned test_xchg_store(unsigned *item);
extern char test_xchg_seq[];
extern char test_worker_inc_seq[];
extern char test_worker_dec_seq[];

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

enum { ITEM_OFF = 0x48, ITEM_WORDS = ITEM_OFF / 4 + 4 };

int main(void) {
    // mov eax,1 ; xchg [rbx+0x48],eax
    static const unsigned char window[8] =
        { 0xb8, 0x01, 0x00, 0x00, 0x00, 0x87, 0x43, 0x48 };
    unsigned item[ITEM_WORDS];

    CHECK(memcmp(test_xchg_seq, window, sizeof window) == 0);

    // Before the patch: xchg stores 1.
    memset(item, 0, sizeof item);
    CHECK(test_xchg_store(item) == 1);
    CHECK(item[ITEM_OFF / 4] == 1);

    // (b) Apply: 0x87 (xchg) -> 0x89 (mov).
    int r = hoi4_shim_test_patch(test_xchg_seq, window, sizeof window, 5, 0x87,
                                 0x89);
    CHECK(r == 0);
    CHECK((unsigned char)test_xchg_seq[5] == 0x89);

    // (a) After the patch: the stored value is identical.  A non-zero previous
    // value only changes the xchg's discarded return, never the store.
    memset(item, 0, sizeof item);
    CHECK(test_xchg_store(item) == 1);
    CHECK(item[ITEM_OFF / 4] == 1);
    item[ITEM_OFF / 4] = 0xdeadbeef;
    CHECK(test_xchg_store(item) == 1);
    CHECK(item[ITEM_OFF / 4] == 1);

    // (c) Wrong signature (mov eax,2): refused, byte untouched.
    unsigned char bad[8];
    memcpy(bad, window, sizeof bad);
    bad[1] = 0x02;
    r = hoi4_shim_test_patch(test_xchg_seq, bad, sizeof bad, 5, 0x89, 0x87);
    CHECK(r != 0);
    CHECK((unsigned char)test_xchg_seq[5] == 0x89);

    // Matching window but wrong source opcode: refused, byte untouched.
    unsigned char cur[8];
    memcpy(cur, test_xchg_seq, sizeof cur);
    r = hoi4_shim_test_patch(test_xchg_seq, cur, sizeof cur, 5, 0x87, 0x89);
    CHECK(r != 0);
    CHECK((unsigned char)test_xchg_seq[5] == 0x89);

    // Rollback: 0x89 -> 0x87 restores the original xchg.
    memcpy(cur, test_xchg_seq, sizeof cur);
    r = hoi4_shim_test_patch(test_xchg_seq, cur, sizeof cur, 5, 0x89, 0x87);
    CHECK(r == 0);
    CHECK((unsigned char)test_xchg_seq[5] == 0x87);
    memset(item, 0, sizeof item);
    CHECK(test_xchg_store(item) == 1);
    CHECK(item[ITEM_OFF / 4] == 1);

    // Multi-byte worker-loop windows (byte copies of HOI4 1.17 at
    // 0x102a16e33 and 0x102a16e63): remove the `lock inc/dec` transfer pair.
    static const unsigned char win_inc[9] =
        { 0x48, 0x85, 0xdb, 0x74, 0x38, 0xf0, 0xff, 0x43, 0x08 };
    static const unsigned char patch_inc[4] = { 0x90, 0x90, 0x90, 0x90 };
    static const unsigned char win_dec[13] =
        { 0xf0, 0xff, 0x4f, 0x08, 0x75, 0x07,
          0x48, 0x8b, 0x07, 0xff, 0x50, 0x08, 0x90 };
    // jmp +0xb (to the ring advance) followed by four NOPs.
    static const unsigned char patch_dec[6] =
        { 0xeb, 0x0b, 0x90, 0x90, 0x90, 0x90 };

    CHECK(memcmp(test_worker_inc_seq, win_inc, sizeof win_inc) == 0);
    r = hoi4_shim_patch_text_seq(test_worker_inc_seq, win_inc, sizeof win_inc,
                                 5, patch_inc, sizeof patch_inc);
    CHECK(r == 0);
    CHECK(memcmp(test_worker_inc_seq + 5, patch_inc, sizeof patch_inc) == 0);
    // Rollback from the patched window.
    unsigned char inc_patched[9];
    memcpy(inc_patched, win_inc, sizeof inc_patched);
    memcpy(inc_patched + 5, patch_inc, sizeof patch_inc);
    r = hoi4_shim_patch_text_seq(test_worker_inc_seq, inc_patched,
                                 sizeof inc_patched, 5, win_inc + 5,
                                 sizeof patch_inc);
    CHECK(r == 0);
    CHECK(memcmp(test_worker_inc_seq, win_inc, sizeof win_inc) == 0);
    // A mismatching window is refused and leaves the text untouched.
    unsigned char bad_inc[9];
    memcpy(bad_inc, win_inc, sizeof bad_inc);
    bad_inc[0] ^= 0xff;
    r = hoi4_shim_patch_text_seq(test_worker_inc_seq, bad_inc, sizeof bad_inc,
                                 5, patch_inc, sizeof patch_inc);
    CHECK(r != 0);
    CHECK(memcmp(test_worker_inc_seq, win_inc, sizeof win_inc) == 0);

    CHECK(memcmp(test_worker_dec_seq, win_dec, sizeof win_dec) == 0);
    r = hoi4_shim_patch_text_seq(test_worker_dec_seq, win_dec, sizeof win_dec,
                                 0, patch_dec, sizeof patch_dec);
    CHECK(r == 0);
    CHECK(memcmp(test_worker_dec_seq, patch_dec, sizeof patch_dec) == 0);
    unsigned char dec_patched[13];
    memcpy(dec_patched, win_dec, sizeof dec_patched);
    memcpy(dec_patched, patch_dec, sizeof patch_dec);
    r = hoi4_shim_patch_text_seq(test_worker_dec_seq, dec_patched,
                                 sizeof dec_patched, 0, win_dec,
                                 sizeof patch_dec);
    CHECK(r == 0);
    CHECK(memcmp(test_worker_dec_seq, win_dec, sizeof win_dec) == 0);

    if (failures) {
        fprintf(stderr, "patch test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("patch test: PASS\n");
    return 0;
}
