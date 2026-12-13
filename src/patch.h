// Runtime single-byte text patches for hoi4-shim.
//
// The HOI4 1.17 state-release sites use `xchg dword [item+0x48], eax` merely to
// store a constant (the returned old value is discarded immediately).  On
// x86_64 TSO a plain `mov` store is already a release store, so the xchg opcode
// 0x87 can be replaced by the mov opcode 0x89 in place: both encodings are
// `87|89 43 48`, 3 bytes.
//
// Every site is verified as a whole byte window (including the preceding
// `mov eax, imm32`) before anything is written; a mismatch refuses the site and
// leaves the text untouched.

#ifndef HOI4_SHIM_PATCH_H
#define HOI4_SHIM_PATCH_H

#include <stddef.h>

// Restore the original bytes of every site this layer patched.  Refused sites
// are a no-op.  Sites are patched again only if re-applied explicitly.
void hoi4_shim_patch_rollback_all(void);

// Offline test entry point, exported from shim.dylib.
//
// Rewrites target[patch_off] from `from` to `to` after verifying that the
// expect_len bytes at target equal `expect`.  Returns 0 on success, -1 on bad
// arguments, -2 on window mismatch, -3 if the byte at patch_off is not `from`,
// -4 if the page could not be made writable.
int hoi4_shim_test_patch(void *target, const unsigned char *expect,
                         size_t expect_len, size_t patch_off,
                         unsigned char from, unsigned char to);

#endif // HOI4_SHIM_PATCH_H
