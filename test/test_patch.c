// Offline test for the runtime byte-patch layer.
//
// test_patch_stubs.S contains the same `mov eax,imm32; xchg [mem],eax` sequence
// as the HOI4 1.17 state-release site.  Rewriting 0x87 (xchg) to 0x89 (mov)
// must (a) leave the stored value identical, (b) really change the opcode in
// memory, and (c) refuse a wrong signature without touching the byte.

#include "patch.h"

#include <stdio.h>
#include <string.h>

// test_patch_stubs.S
unsigned test_xchg_store(unsigned *item);
extern char test_xchg_seq[];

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

    if (failures) {
        fprintf(stderr, "patch test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("patch test: PASS\n");
    return 0;
}
