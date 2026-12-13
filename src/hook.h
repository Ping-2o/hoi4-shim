// Runtime zlib redirect layer for hoi4-shim.
//
// The game statically links zlib 1.2.8.  We patch the entry of each zlib
// entry point with a 5-byte relative JMP to a thunk that calls zlib-ng
// (built with ZLIB_COMPAT=ON and linked into this dylib).

#ifndef HOI4_SHIM_HOOK_H
#define HOI4_SHIM_HOOK_H

#include <stddef.h>
#include <stdint.h>

#include "sites.h"

// One slot per redirected entry point.  The order is part of the offline
// test's ABI (test/test_hook.c uses the same enum).  The ids are the zlib
// entries of the central site table.
enum hz_hook_id {
    HZ_INFLATE_INIT2 = SITE_INFLATE_INIT2,
    HZ_INFLATE = SITE_INFLATE,
    HZ_INFLATE_END = SITE_INFLATE_END,
    HZ_DEFLATE_INIT2 = SITE_DEFLATE_INIT2,
    HZ_DEFLATE = SITE_DEFLATE,
    HZ_DEFLATE_END = SITE_DEFLATE_END,
    HZ_CRC32 = SITE_CRC32,
    HZ_ADLER32 = SITE_ADLER32,
    HZ_DEFLATE_RESET_KEEP = SITE_DEFLATE_RESET_KEEP,
    HZ_INFLATE_RESET = SITE_INFLATE_RESET,
    HZ_HOOK_COUNT = SITE_INFLATE_RESET + 1
};

// Offline test entry point, exported from shim.dylib.
//
// Installs the thunk for `which` at `target`.  The first `expect_len` bytes at
// target must equal `expect`; `copy_len` bytes (whole instructions, >= 5) are
// relocated into an executable trampoline so the native function stays
// callable for streams that were not initialised by zlib-ng.
//
// Returns 0 on success, -1 on bad arguments / byte mismatch, -2 if already
// hooked, -3 if the page could not be made writable or the trampoline could
// not be created.
int hoi4_shim_test_hook(int which, void *target, const unsigned char *expect,
                       size_t expect_len, size_t copy_len);

// Generic near-5 installation for the non-zlib layers.
//
// hoi4_shim_near_hook_install() installs the hook for site `id` using the
// signature, window and copy length from the central site table.  The thunk
// must already be assigned with hoi4_shim_sites_set_thunk().  It returns 0 on
// success, -1 when the site is unresolved / misconfigured, and the same
// negative codes as hoi4_shim_test_hook() otherwise (fail-open: the caller
// keeps native behaviour).
//
// hoi4_shim_near_hook_original() returns the trampoline (the original
// prologue followed by a jump back into the function) or NULL.  It is valid
// only while the hook is installed.
//
// hoi4_shim_near_hook_uninstall() restores the original bytes (rollback).
int hoi4_shim_near_hook_install(int id);
void *hoi4_shim_near_hook_original(int id);
int hoi4_shim_near_hook_uninstall(int id);

// Raw near-5 install for a target that is derived from an already-resolved
// site (e.g. CTaskThread::Run from WORKER_INC) instead of carrying its own
// table entry and signature scan.  `expect`/`mask`/`expect_len` verify the
// bytes, `copy_len` whole instructions are relocated into a trampoline.
// Returns 0 on success or the same negative codes as the hook install above.
int hoi4_shim_near_hook_install_raw(void *target, const unsigned char *expect,
                                    const unsigned char *mask,
                                    size_t expect_len, size_t copy_len,
                                    void *thunk, void **trampoline);
int hoi4_shim_near_hook_uninstall_raw(void);

// Rewrite one byte of executable text.
//
// The expect_len bytes at target must equal `expect` and target[patch_off] must
// equal `from`; only then is target[patch_off] set to `to`.  The page is made
// writable with VM_PROT_COPY exactly like the near-5 hooks, and restored to RX.
//
// Returns 0 on success, -1 on bad arguments, -2 on a window mismatch, -3 if the
// byte at patch_off is not `from`, -4 if the page could not be made writable
// (or another thread is executing main-image text).
int hoi4_shim_patch_text_byte(void *target, const unsigned char *expect,
                             size_t expect_len, size_t patch_off,
                             unsigned char from, unsigned char to);

// Rewrite a short instruction sequence in executable text (all-or-nothing).
//
// The expect_len bytes at target must equal `expect`; only then are the
// `len` bytes at target[patch_off] replaced by `bytes`.  Used for the worker
// loop where an atomic `lock inc/dec` pair is removed as a unit.
//
// Returns 0 on success, -1 on bad arguments, -2 on a window mismatch, -4 if
// the page could not be made writable (or another thread is executing
// main-image text).
int hoi4_shim_patch_text_seq(void *target, const unsigned char *expect,
                            size_t expect_len, size_t patch_off,
                            const unsigned char *bytes, size_t len);

// Generic near-5 hook install for a resolved NEAR_HOOK site in the central
// table (used by layers outside zlib, e.g. peace.c).
//
// The site's masked signature is verified at its resolved target, a
// trampoline is created when the descriptor asks for one, and the first five
// bytes are rewritten as a relative JMP to the descriptor's thunk.  On success
// *trampoline (when non-NULL) receives the relocated-prologue trampoline.
//
// Returns 0 on success, -1 on bad arguments/unresolved site/mismatch, -2 if
// already installed, -3 if the trampoline or jump range could not be made, or
// -4 if the page could not be made writable.
int hoi4_shim_install_site_hook(int id, void **trampoline);

// Restore the five saved bytes of a hook installed by
// hoi4_shim_install_site_hook() and mark it uninstalled.  The trampoline is
// intentionally not unmapped: a thread could still be executing it.
void hoi4_shim_remove_site_hook(int id);

#endif // HOI4_SHIM_HOOK_H
