// hoi4-shim site table, signature resolver and config loading.
//
// See sites.h for the resolution order.  This file owns the only table of
// addresses/signatures the shim knows about; hook.c and patch.c consume it.

#define _DARWIN_C_SOURCE

#include "sites.h"

#include "log.h"
#include "report.h"

#include <ctype.h>
#include <errno.h>
#include <crt_externs.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/vm_prot.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// ---------------------------------------------------------------------------
// prologue signatures (byte copies of the 1.17 x86_64 build)
//
// Most signatures are exact.  inflate/deflate are 40 bytes with a mask that
// wildcards the stack-frame size and the relative branch displacements: those
// are the bytes a small rebuild changes, while the surrounding opcodes and
// register/offset structure stay stable.  Length plus masked bytes keep them
// unique even though the image carries a second static zlib copy.
// ---------------------------------------------------------------------------

// clang-format off
static const unsigned char sig_inflate_init2[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x50,0x41,0xbe,
    0xfa,0xff,0xff,0xff,0x48,0x85,0xd2,0x0f,0x84,0x67,0x01,0x00};
static const unsigned char sig_inflate[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,
    0x53,0x48,0x81,0xec,0x88,0x00,0x00,0x00,0x48,0x89,0x75,0x88,
    0xb8,0xfe,0xff,0xff,0xff,0x48,0x85,0xff,0x0f,0x84,0x47,0x24,
    0x00,0x00,0x49,0x89};
// 0x00 = wildcard: stack-size immediate (16..19), rbp offset (23) and the
// rel32 of the first branch (34..37).
static const unsigned char mask_inflate[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0x00,
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x00,
    0x00,0x00,0xff,0xff};
static const unsigned char sig_inflate_end[] = {
    0x55,0x48,0x89,0xe5,0x53,0x50,0xb8,0xfe,0xff,0xff,0xff,0x48,
    0x85,0xff,0x74,0x3f,0x48,0x89,0xfb,0x48,0x8b,0x77,0x38,0x48};
static const unsigned char sig_deflate_init2[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,
    0x53,0x48,0x83,0xec,0x18,0x48,0x8b,0x45,0x10,0xbb,0xfa,0xff};
static const unsigned char sig_deflate[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,
    0x53,0x48,0x83,0xec,0x18,0xb8,0xfe,0xff,0xff,0xff,0x48,0x85,
    0xff,0x0f,0x84,0x53,0x02,0x00,0x00,0x83,0xfe,0x05,0x0f,0x87,
    0x4a,0x02,0x00,0x00};
// 0x00 = wildcard: stack-size immediate (16) and both rel32 branches
// (27..30, 36..39).
static const unsigned char mask_deflate[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0xff,0xff,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,
    0x00,0x00,0x00,0x00};
static const unsigned char sig_deflate_end[] = {
    0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0xb8,0xfe,0xff,0xff,0xff,
    0x48,0x85,0xff,0x0f,0x84,0xab,0x00,0x00,0x00,0x48,0x89,0xfb};
static const unsigned char sig_crc32[] = {
    0x48,0x85,0xf6,0x0f,0x84,0xb5,0x00,0x00,0x00,0x55,0x48,0x89,
    0xe5,0x53,0x48,0x89,0xf9,0xf7,0xd1,0x85,0xd2,0x0f,0x84,0xac};
static const unsigned char sig_adler32[] = {
    0x55,0x48,0x89,0xe5,0x48,0x89,0xf9,0x0f,0xb7,0xf9,0xc1,0xe9,
    0x10,0x83,0xfa,0x01,0x75,0x47,0x0f,0xb6,0x06,0x48,0x8d,0x14};
static const unsigned char sig_deflate_reset_keep[] = {
    0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0xb8,0xfe,0xff,0xff,0xff,
    0x48,0x85,0xff,0x0f,0x84,0x3e,0x01,0x00,0x00,0x48,0x89,0xfb};
static const unsigned char sig_inflate_reset[] = {
    0x55,0x48,0x89,0xe5,0xb8,0xfe,0xff,0xff,0xff,0x48,0x85,0xff,
    0x0f,0x84,0x97,0x00,0x00,0x00,0x48,0x8b,0x4f,0x38,0x48,0x85};

// Render-throttle anchors (1.17 x86_64 build, all verified unique in __TEXT).
//
//   RENDER_FRAME  CInGameIdler::Render (vtable slot 31, called once per frame
//                 from CInGameIdler::Idle at 0x100746083).  Above the 2D tree
//                 render and every GL submit; the Cocoa event pump and the
//                 SDL audio callback are outside it.
//   TICK_HOURLY   the hourly simulation tick (the function that logs
//                 "Hourly tick on ").  A recent entry means time is running.
//   INPUT_MOUSE   SDL's Cocoa mouse-event translation.
//   INPUT_KEY     SDL's Cocoa keycode translation (virtual key code message).
//
// Wildcards are the stack-frame size immediates, rip-relative displacements
// and branch/call rel32 fields: the bytes a rebuild changes.
static const unsigned char sig_render_frame[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,
    0x83,0xec,0x58,0x48,0x89,0xfb,0x48,0x8b,0x05,0x00,0x00,0x00,0x00,0x48,
    0x8b,0x00,0x48,0x89,0x45,0xd0,0x4c,0x8b,0xb7,0xb8,0x04,0x00,0x00,0x0f,
    0xb6,0x35,0x00,0x00,0x00,0x00};
static const unsigned char mask_render_frame[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0x00,0x00,0x00,0x00};
static const unsigned char sig_tick_hourly[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,
    0x81,0xec,0x00,0x00,0x00,0x00,0x48,0x89,0x75,0xb8,0x49,0x89,0xfd,0xe8,
    0x00,0x00,0x00,0x00,0x48,0x8d,0x1d,0x00,0x00,0x00,0x00,0x48,0x8b,0x3b,
    0x48,0x8b,0x07};
static const unsigned char mask_tick_hourly[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0x00,0x00,0x00,0x00,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,
    0xff,0xff,0xff};
static const unsigned char sig_input_mouse[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,
    0x81,0xec,0x00,0x00,0x00,0x00,0x48,0x89,0xf3,0x49,0x89,0xff,0x4c,0x8b,
    0x35,0x00,0x00,0x00,0x00,0x48,0x89,0xf7,0x4c,0x89,0xf6,0xff,0x15,0x00,
    0x00,0x00,0x00};
static const unsigned char mask_input_mouse[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,
    0x00,0x00,0x00};
static const unsigned char sig_input_key[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,
    0x83,0xec,0x00,0x48,0x85,0xff,0x0f,0x84,0x00,0x00,0x00,0x00,0x49,0x89,
    0xfc,0x4c,0x8b,0xb7,0xa8,0x05,0x00,0x00,0x4d,0x85,0xf6};
static const unsigned char mask_input_key[] = {
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
    0xff,0xff,0x00,0xff,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,
    0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};

// mov eax,1 ; xchg [rbx+0x48],eax   (window starts 5 bytes before the opcode)
static const unsigned char sig_xchg_state_1[] = {0xb8,0x01,0x00,0x00,0x00,0x87,0x43,0x48};
static const unsigned char sig_xchg_state_2[] = {0xb8,0x02,0x00,0x00,0x00,0x87,0x43,0x48};

// CTaskThread::Run pop path (1.17).  The queue slot owns one reference to the
// task; the pop does `lock inc [item+8]` (consumer copy) followed by
// `lock dec [item+8]` (queue release).  Both are under the queue mutex, so the
// pair is a pure ownership transfer at net zero: the consumer can take the
// queue's reference directly.  Removing both is a two-site patch:
//   INC: testq rbx,rbx ; je +0x38 ; lock incl [rbx+8]
//   DEC: lock decl [rdi+8] ; jne +7 ; mov (%rdi),%rax ; call *8(%rax) ; nop
// The DEC window is rewritten to `jmp +0xb` so the now-unreachable destroy path
// is skipped as well (at pop time the transferred reference is still alive).
static const unsigned char sig_worker_inc[] = {0x48,0x85,0xdb,0x74,0x38,0xf0,0xff,0x43,0x08};
static const unsigned char sig_worker_dec[] = {0xf0,0xff,0x4f,0x08,0x75,0x07,0x48,0x8b,0x07,0xff,0x50,0x08,0x90};
static const unsigned char patch_worker_inc[] = {0x90,0x90,0x90,0x90};
// jmp 0x102a16e70 (from 0x102a16e65), then four NOPs over the old dec bytes.
static const unsigned char patch_worker_dec[] = {0xeb,0x0b,0x90,0x90,0x90,0x90};

// Peace-conference batching (see docs/peace-conference.md).  The prologues are
// copied verbatim from 1.17; each window extends past the relocated prologue
// so the signature is unique in __TEXT even without the address hint.
//
//   vFunc_5: push rbp; mov rbp,rsp; push r15; push r14; ...   copy_len 6
//   begin:   push rbp; mov rbp,rsp; sub rsp,0x10; ...         copy_len 8
//   end:     push rbp; mov rbp,rsp; push rbx; sub rsp,0x18    copy_len 5
static const unsigned char sig_peace_vfunc5[] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,
    0x53,0x48,0x81,0xec,0xc8,0x00,0x00,0x00,0x49,0x89,0xf7,0x49,
    0x89,0xfc,0x81,0xfa,0x07,0x31,0x00,0x00};
static const unsigned char sig_theatre_begin[] = {
    0x55,0x48,0x89,0xe5,0x48,0x83,0xec,0x10,0x48,0x8d,0x05,0xe2,
    0x15,0xa9,0x02,0x80,0x38,0x00,0x74,0x54,0x80,0x3d,0xe1};
static const unsigned char sig_theatre_end[] = {
    0x55,0x48,0x89,0xe5,0x53,0x48,0x83,0xec,0x18,0x8b,0x15,0x21,
    0xa5,0x9c,0x02};
// clang-format on

// ---------------------------------------------------------------------------
// the table
// ---------------------------------------------------------------------------

// Non-const: NEAR_HOOK thunks are assigned at startup.
static site_desc g_table[SITE_COUNT] = {
    [SITE_INFLATE_INIT2] = {
        "inflateInit2_", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x102992090, sig_inflate_init2, NULL,
        sizeof sig_inflate_init2, 0, 0, 0, 6, 0, NULL, NULL, 0},
    [SITE_INFLATE] = {
        "inflate", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x1029922d0, sig_inflate, mask_inflate,
        sizeof sig_inflate, 0, 0, 0, 6, 1, NULL, NULL, 0},
    [SITE_INFLATE_END] = {
        "inflateEnd", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x102994910, sig_inflate_end, NULL,
        sizeof sig_inflate_end, 0, 0, 0, 5, 1, NULL, NULL, 0},
    [SITE_DEFLATE_INIT2] = {
        "deflateInit2_", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x10298d7f0, sig_deflate_init2, NULL,
        sizeof sig_deflate_init2, 0, 0, 0, 6, 0, NULL, NULL, 0},
    [SITE_DEFLATE] = {
        "deflate", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x10298e5f0, sig_deflate, mask_deflate,
        sizeof sig_deflate, 0, 0, 0, 6, 1, NULL, NULL, 0},
    [SITE_DEFLATE_END] = {
        "deflateEnd", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x10298daa0, sig_deflate_end, NULL,
        sizeof sig_deflate_end, 0, 0, 0, 6, 1, NULL, NULL, 0},
    [SITE_CRC32] = {
        "crc32", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STATELESS, 0x10298d060, sig_crc32, NULL,
        sizeof sig_crc32, 0, 0, 0, 9, 0, NULL, NULL, 0},
    [SITE_ADLER32] = {
        "adler32", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STATELESS, 0x10298ca30, sig_adler32, NULL,
        sizeof sig_adler32, 0, 0, 0, 7, 0, NULL, NULL, 0},
    [SITE_DEFLATE_RESET_KEEP] = {
        "deflateResetKeep", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x10298db80, sig_deflate_reset_keep, NULL,
        sizeof sig_deflate_reset_keep, 0, 0, 0, 6, 1, NULL, NULL, 0},
    [SITE_INFLATE_RESET] = {
        "inflateReset", SITE_LAYER_ZLIB, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_STREAM, 0x102991e70, sig_inflate_reset, NULL,
        sizeof sig_inflate_reset, 0, 0, 0, 9, 1, NULL, NULL, 0},
    [SITE_XCHG_STATE_1] = {
        "XCHG_STATE_1", SITE_LAYER_XCHG, SITE_KIND_BYTE_PATCH,
        SITE_GROUP_NONE, 0x102a16eb9, sig_xchg_state_1, NULL,
        sizeof sig_xchg_state_1, 5, 0x87, 0x89, 0, 0, NULL, NULL, 0},
    [SITE_XCHG_STATE_2] = {
        "XCHG_STATE_2", SITE_LAYER_XCHG, SITE_KIND_BYTE_PATCH,
        SITE_GROUP_NONE, 0x102a16edd, sig_xchg_state_2, NULL,
        sizeof sig_xchg_state_2, 5, 0x87, 0x89, 0, 0, NULL, NULL, 0},
    // DEC is listed before INC on purpose: if only one of the pair were ever
    // applied, skipping the release first leaks a reference, while removing
    // the acquire first could destroy the task before it runs.
    [SITE_WORKER_DEC] = {
        "WORKER_DEC", SITE_LAYER_WORKER, SITE_KIND_BYTE_PATCH,
        SITE_GROUP_NONE, 0x102a16e63, sig_worker_dec, NULL,
        sizeof sig_worker_dec, 0, 0, 0, 0, 0, NULL,
        patch_worker_dec, sizeof patch_worker_dec},
    [SITE_WORKER_INC] = {
        "WORKER_INC", SITE_LAYER_WORKER, SITE_KIND_BYTE_PATCH,
        SITE_GROUP_NONE, 0x102a16e33, sig_worker_inc, NULL,
        sizeof sig_worker_inc, 5, 0, 0, 0, 0, NULL,
        patch_worker_inc, sizeof patch_worker_inc},
    // Peace batching: all three hooks are required together (one could not
    // defer without the other two), so they form an all-or-nothing group.
    [SITE_PEACE_VFUNC5] = {
        "PEACE_VFUNC5", SITE_LAYER_PEACE, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_PEACE, 0x101248200, sig_peace_vfunc5, NULL,
        sizeof sig_peace_vfunc5, 0, 0, 0, 6, 1, NULL, NULL, 0},
    [SITE_THEATRE_BEGIN] = {
        "THEATRE_BEGIN", SITE_LAYER_PEACE, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_PEACE, 0x100a674b0, sig_theatre_begin, NULL,
        sizeof sig_theatre_begin, 0, 0, 0, 8, 1, NULL, NULL, 0},
    [SITE_THEATRE_END] = {
        "THEATRE_END", SITE_LAYER_PEACE, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_PEACE, 0x100a67540, sig_theatre_end, NULL,
        sizeof sig_theatre_end, 0, 0, 0, 5, 1, NULL, NULL, 0},

    [SITE_RENDER_FRAME] = {
        "RENDER_FRAME", SITE_LAYER_RENDER, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_NONE, 0x100678f00, sig_render_frame, mask_render_frame,
        sizeof sig_render_frame, 0, 0, 0, 8, 1, NULL, NULL, 0},
    [SITE_TICK_HOURLY] = {
        "TICK_HOURLY", SITE_LAYER_RENDER, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_NONE, 0x1006b8740, sig_tick_hourly, mask_tick_hourly,
        sizeof sig_tick_hourly, 0, 0, 0, 8, 1, NULL, NULL, 0},
    [SITE_INPUT_MOUSE] = {
        "INPUT_MOUSE", SITE_LAYER_RENDER, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_NONE, 0x102517d40, sig_input_mouse, mask_input_mouse,
        sizeof sig_input_mouse, 0, 0, 0, 8, 1, NULL, NULL, 0},
    [SITE_INPUT_KEY] = {
        "INPUT_KEY", SITE_LAYER_RENDER, SITE_KIND_NEAR_HOOK,
        SITE_GROUP_NONE, 0x102514c70, sig_input_key, mask_input_key,
        sizeof sig_input_key, 0, 0, 0, 8, 1, NULL, NULL, 0},
};

static site_resolution g_res[SITE_COUNT];
static site_override g_overrides[SITE_MAX_OVERRIDES];
static int g_override_count;
static int g_initialized;
static int g_stream_group_off;
static int g_peace_group_off;

// sites.ini is kept in memory so a rescan can merge the rewrite with the
// user's own lines instead of replacing the file.
#define CONFIG_MAX 65536
static char g_config_text[CONFIG_MAX];
static char g_config_path[1024];
static int g_config_have_path;
static int g_config_regular;

static char g_stored_uuid[40];
static int g_force_scan;

static unsigned g_tel_uuid_match;
static unsigned g_tel_uuid_mismatch;
static unsigned g_tel_rescanned;
static unsigned g_tel_ini_rewritten;

// ---------------------------------------------------------------------------
// accessors
// ---------------------------------------------------------------------------

const site_desc *hoi4_shim_site(int id) {
    if (id < 0 || id >= SITE_COUNT)
        return NULL;
    return &g_table[id];
}

int hoi4_shim_site_count(void) {
    return SITE_COUNT;
}

site_resolution *hoi4_shim_site_resolution(int id) {
    if (id < 0 || id >= SITE_COUNT)
        return NULL;
    return &g_res[id];
}

void hoi4_shim_sites_set_thunk(int id, void *thunk) {
    if (id >= 0 && id < SITE_COUNT)
        g_table[id].thunk = thunk;
}

int hoi4_shim_site_is_resolved(int id) {
    if (id < 0 || id >= SITE_COUNT)
        return 0;
    return g_res[id].status == SITE_RES_HINT || g_res[id].status == SITE_RES_SCAN;
}

int hoi4_shim_any_site_resolved(void) {
    for (int i = 0; i < SITE_COUNT; i++) {
        if (g_res[i].status == SITE_RES_HINT || g_res[i].status == SITE_RES_SCAN)
            return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// masked signature matching / scanning
// ---------------------------------------------------------------------------

int hoi4_shim_sig_match(const unsigned char *p, const unsigned char *sig,
                       const unsigned char *mask, size_t len) {
    if (!p || !sig || !len)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char m = mask ? mask[i] : 0xFF;
        if ((p[i] & m) != (sig[i] & m))
            return 0;
    }
    return 1;
}

size_t hoi4_shim_scan_masked(const unsigned char *base, size_t len,
                            const unsigned char *sig, const unsigned char *mask,
                            size_t sig_len, uintptr_t *out_off) {
    if (!base || !sig || !sig_len || len < sig_len)
        return 0;

    // Anchor on the first exact byte so the common case is a memchr pass
    // instead of a full compare at every offset.
    size_t anchor = 0;
    while (anchor < sig_len && mask && mask[anchor] == 0x00)
        anchor++;
    if (anchor >= sig_len)
        anchor = 0; // all-wildcard signature: no useful anchor

    size_t count = 0;
    size_t pos = 0;
    while (pos + sig_len <= len) {
        const unsigned char *hit =
            (const unsigned char *)memchr(base + pos + anchor, sig[anchor],
                                          len - (pos + anchor) - (sig_len - anchor) + 1);
        if (!hit)
            break;
        size_t off = (size_t)(hit - base) - anchor;
        if (hoi4_shim_sig_match(base + off, sig, mask, sig_len)) {
            if (count == 0 && out_off)
                *out_off = (uintptr_t)off;
            count++;
            if (count >= 2)
                break;
        }
        pos = off + 1;
    }
    return count;
}

int hoi4_shim_decode_call_rel32(const unsigned char *call, uintptr_t *target) {
    if (!call || !target || call[0] != 0xE8)
        return 0;
    int32_t rel;
    memcpy(&rel, call + 1, sizeof rel);
    *target = (uintptr_t)((intptr_t)call + 5 + rel);
    return 1;
}

// ---------------------------------------------------------------------------
// Mach-O helpers
// ---------------------------------------------------------------------------

static const struct mach_header_64 *main_header(void) {
    // Under Rosetta 2 with DYLD_INSERT_LIBRARIES, image index 0 can be the
    // inserted dylib rather than the main executable.  This API always returns
    // the real main image.
    const struct mach_header_64 *mh =
        (const struct mach_header_64 *)_NSGetMachExecuteHeader();
    if (!mh || mh->magic != MH_MAGIC_64)
        return NULL;
    return mh;
}

static intptr_t main_slide(void) {
    const struct mach_header_64 *mh = main_header();
    if (!mh)
        return 0;
    // The mach header sits at the start of __TEXT, so its slid address minus
    // the segment's unslid vmaddr is the image slide.
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg =
                (const struct segment_command_64 *)lc;
            if (strncmp(seg->segname, "__TEXT", 6) == 0)
                return (intptr_t)((uintptr_t)mh - (uintptr_t)seg->vmaddr);
        }
        p += lc->cmdsize;
    }
    return 0;
}

// Is [vmaddr, vmaddr+span) inside a segment carrying `prot`?  `prot` is
// VM_PROT_READ for "mapped" and VM_PROT_EXECUTE for "code".
//
// The load-command pointer advances before any `continue`: a skipped command
// (__PAGEZERO is always first and never readable) must not stall the walk, or
// every later segment is invisible.
static int segment_contains(const struct mach_header_64 *mh, uintptr_t vmaddr,
                            size_t span, uint32_t prot) {
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmdsize < sizeof *lc)
            return 0;
        p += lc->cmdsize;
        if (lc->cmd != LC_SEGMENT_64)
            continue;
        const struct segment_command_64 *seg =
            (const struct segment_command_64 *)lc;
        // __PAGEZERO spans the low 4 GB but is not mapped: never treat it as
        // readable, or a bad hint/override would fault on read.
        if (!(seg->initprot & prot))
            continue;
        uintptr_t start = (uintptr_t)seg->vmaddr;
        uintptr_t end = start + (uintptr_t)seg->vmsize;
        if (vmaddr >= start && vmaddr + span <= end)
            return 1;
    }
    return 0;
}

int hoi4_shim_unslid_in_main_image(uintptr_t vmaddr, size_t span) {
    const struct mach_header_64 *mh = main_header();
    return mh ? segment_contains(mh, vmaddr, span, VM_PROT_READ) : 0;
}

// A hook/patch target must be executable code, not merely mapped data.
static int unslid_executable(uintptr_t vmaddr, size_t span) {
    const struct mach_header_64 *mh = main_header();
    return mh ? segment_contains(mh, vmaddr, span, VM_PROT_EXECUTE) : 0;
}

// Test-only: resolve a hint in a synthetic flat Mach-O image where a buffer
// offset equals its vmaddr.  The shim's hint path is exactly "executable
// segment contains hint AND the signature matches at hint", so this exercises
// the segment walk and the matcher together without a real game image.
int hoi4_shim_test_hint(const void *image, size_t len, uintptr_t hint,
                        const unsigned char *sig, const unsigned char *mask,
                        size_t sig_len) {
    if (!image || !sig || !sig_len || len < sizeof(struct mach_header_64))
        return 0;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)image;
    if (mh->magic != MH_MAGIC_64)
        return 0;
    if (hint > len || sig_len > len - hint)
        return 0;
    if (!segment_contains(mh, hint, sig_len, VM_PROT_EXECUTE))
        return 0;
    return hoi4_shim_sig_match((const unsigned char *)image + hint, sig, mask,
                               sig_len);
}

// Slid [base, base+len) of the main image's executable __TEXT segment.
static int exec_text_range(uintptr_t *base, size_t *len) {
    const struct mach_header_64 *mh = main_header();
    if (!mh)
        return 0;
    intptr_t slide = main_slide();
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg =
                (const struct segment_command_64 *)lc;
            if ((seg->initprot & VM_PROT_EXECUTE) &&
                strncmp(seg->segname, "__TEXT", 6) == 0) {
                *base = (uintptr_t)seg->vmaddr + (uintptr_t)slide;
                *len = (size_t)seg->vmsize;
                return 1;
            }
        }
        p += lc->cmdsize;
    }
    return 0;
}

size_t hoi4_shim_scan_main_text(const unsigned char *sig,
                                const unsigned char *mask, size_t sig_len,
                                uintptr_t *vmaddr, void **target) {
    uintptr_t base = 0;
    size_t len = 0;
    if (vmaddr)
        *vmaddr = 0;
    if (target)
        *target = NULL;
    if (!exec_text_range(&base, &len))
        return 0;
    uintptr_t off = 0;
    size_t n = hoi4_shim_scan_masked((const unsigned char *)base, len, sig, mask,
                                     sig_len, &off);
    if (n == 1) {
        intptr_t slide = main_slide();
        if (target)
            *target = (void *)(base + off);
        if (vmaddr)
            *vmaddr = (uintptr_t)((intptr_t)(base + off) - slide);
    }
    return n;
}

void hoi4_shim_sites_force_resolve(int id, void *target) {
    if (id < 0 || id >= SITE_COUNT || !target)
        return;
    intptr_t slide = main_slide();
    g_res[id].status = SITE_RES_SCAN;
    g_res[id].target = target;
    g_res[id].vmaddr = (uintptr_t)((intptr_t)target - slide);
    g_res[id].matches = 1;
}

static int image_uuid(unsigned char out[16]) {
    const struct mach_header_64 *mh = main_header();
    if (!mh)
        return 0;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_UUID) {
            memcpy(out, ((const struct uuid_command *)lc)->uuid, 16);
            return 1;
        }
        p += lc->cmdsize;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// version fingerprint (LC_UUID + Info.plist version/build, when present)
// ---------------------------------------------------------------------------

static char g_uuid[40];
static char g_version[64];
static char g_build[64];

static void read_fingerprint(void) {
    unsigned char uuid[16];
    if (image_uuid(uuid)) {
        snprintf(g_uuid, sizeof g_uuid,
                 "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-"
                 "%02X%02X%02X%02X%02X%02X",
                 uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6],
                 uuid[7], uuid[8], uuid[9], uuid[10], uuid[11], uuid[12],
                 uuid[13], uuid[14], uuid[15]);
    } else {
        snprintf(g_uuid, sizeof g_uuid, "unknown");
    }

    char exe[1024];
    uint32_t sz = sizeof exe;
    char plist[1200];
    plist[0] = 0;
    if (_NSGetExecutablePath(exe, &sz) == 0) {
        char *app = strstr(exe, ".app/");
        if (app) {
            size_t n = (size_t)(app - exe) + 4;
            snprintf(plist, sizeof plist, "%.*s/Contents/Info.plist", (int)n, exe);
        }
    }

    g_version[0] = 0;
    g_build[0] = 0;
    if (plist[0]) {
        FILE *f = fopen(plist, "rb");
        if (f) {
            char buf[16384];
            size_t n = fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
            buf[n] = 0;
            const char *keys[2] = {"<key>CFBundleShortVersionString</key>",
                                  "<key>CFBundleVersion</key>"};
            char *dsts[2] = {g_version, g_build};
            size_t caps[2] = {sizeof g_version, sizeof g_build};
            for (int i = 0; i < 2; i++) {
                const char *k = strstr(buf, keys[i]);
                if (!k)
                    continue;
                const char *s = strstr(k, "<string>");
                const char *e = s ? strstr(s, "</string>") : NULL;
                if (!s || !e)
                    continue;
                s += 8;
                size_t len = (size_t)(e - s);
                if (len >= caps[i])
                    len = caps[i] - 1;
                memcpy(dsts[i], s, len);
                dsts[i][len] = 0;
            }
        }
    }
    if (!g_version[0])
        snprintf(g_version, sizeof g_version, "unknown");
    if (!g_build[0])
        snprintf(g_build, sizeof g_build, "unknown");
}

// ---------------------------------------------------------------------------
// sites.ini
// ---------------------------------------------------------------------------

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = 0;
    return s;
}

int hoi4_shim_parse_sites_ini(const char *text, site_override *out, int max) {
    if (!text || !out || max <= 0)
        return -1;

    int count = 0;
    site_override *cur = NULL;
    const char *p = text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (n >= sizeof line)
            n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        p = eol ? eol + 1 : p + strlen(p);

        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';')
            continue;

        if (*s == '[') {
            char *close = strchr(s, ']');
            if (!close)
                continue;
            *close = 0;
            char *name = trim(s + 1);
            if (!*name)
                continue;
            cur = NULL;
            for (int i = 0; i < count; i++) {
                if (strcmp(out[i].name, name) == 0) {
                    cur = &out[i];
                    break;
                }
            }
            if (!cur && count < max) {
                cur = &out[count++];
                memset(cur, 0, sizeof *cur);
                snprintf(cur->name, sizeof cur->name, "%s", name);
                cur->enabled = -1;
            }
            continue;
        }

        if (!cur)
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        if (strcasecmp(key, "enabled") == 0) {
            if (strcasecmp(val, "0") == 0 || strcasecmp(val, "false") == 0 ||
                strcasecmp(val, "no") == 0)
                cur->enabled = 0;
            else if (strcasecmp(val, "1") == 0 || strcasecmp(val, "true") == 0 ||
                     strcasecmp(val, "yes") == 0)
                cur->enabled = 1;
        } else if (strcasecmp(key, "vmaddr") == 0) {
            char *end = NULL;
            unsigned long long v = strtoull(val, &end, 0);
            if (end && end != val) {
                cur->vmaddr = (uintptr_t)v;
                cur->has_vmaddr = 1;
            }
        }
    }
    return count;
}

// ---------------------------------------------------------------------------
// LC_UUID versioning + atomic sites.ini rewrite
// ---------------------------------------------------------------------------

static int normalize_uuid(const char *s, char out[33]) {
    if (!s)
        return 0;
    size_t n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '-' || isspace(c))
            continue;
        if (!isxdigit(c) || n >= 32)
            return 0;
        out[n++] = (char)tolower(c);
    }
    if (n != 32)
        return 0;
    out[32] = 0;
    return 1;
}

int hoi4_shim_uuid_equal(const char *a, const char *b) {
    char x[33], y[33];
    return normalize_uuid(a, x) && normalize_uuid(b, y) && strcmp(x, y) == 0;
}

int hoi4_shim_parse_sites_ini_uuid(const char *text, char *out, size_t cap) {
    if (!text || !out || cap == 0)
        return -1;
    out[0] = 0;
    int in_section = 0;
    const char *p = text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (n >= sizeof line)
            n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        p = eol ? eol + 1 : p + strlen(p);

        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';')
            continue;
        if (*s == '[') {
            in_section = 1;
            continue;
        }
        if (in_section)
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = 0;
        if (strcasecmp(trim(s), "uuid") != 0)
            continue;
        char *val = trim(eq + 1);
        if (!*val)
            continue;
        snprintf(out, cap, "%s", val);
        return 1;
    }
    return 0;
}

int hoi4_shim_need_rescan(const char *stored_uuid, const char *image_uuid,
                          int force, int no_hints) {
    if (force || no_hints)
        return 1;
    if (!image_uuid || !*image_uuid || strcasecmp(image_uuid, "unknown") == 0)
        return 0; // no LC_UUID: keep the old hint behaviour
    return !(stored_uuid && *stored_uuid &&
             hoi4_shim_uuid_equal(stored_uuid, image_uuid));
}

typedef struct {
    char *p;
    size_t left;
    int failed;
} outbuf;

static void ob_printf(outbuf *o, const char *fmt, ...) {
    if (o->failed || o->left == 0) {
        o->failed = 1;
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->p, o->left, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->left) {
        o->failed = 1;
        return;
    }
    o->p += n;
    o->left -= (size_t)n;
}

static int site_id_by_name(const char *name) {
    for (int i = 0; i < SITE_COUNT; i++) {
        if (strcmp(g_table[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int resolved_lookup(const site_override *res, int n, const char *name,
                           uintptr_t *out) {
    for (int i = 0; i < n; i++) {
        if (res[i].has_vmaddr && strcmp(res[i].name, name) == 0) {
            *out = res[i].vmaddr;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    char name[64];
    int id;
    int had_vmaddr;
} merge_section;

static void merge_flush(outbuf *o, merge_section *s, const site_override *res,
                        int n) {
    if (s->id < 0 || s->had_vmaddr || !s->name[0])
        return;
    uintptr_t v = 0;
    if (resolved_lookup(res, n, s->name, &v))
        ob_printf(o, "vmaddr = 0x%lx # auto\n", (unsigned long)v);
}

int hoi4_shim_merge_sites_ini(const char *old_text, const char *uuid,
                              const site_override *resolved, int resolved_count,
                              char *out, size_t cap) {
    if (!uuid || !out || cap == 0 || resolved_count < 0)
        return -1;

    outbuf o = {out, cap, 0};
    ob_printf(&o,
              "# hoi4-shim site table\n"
              "#\n"
              "# uuid identifies the game build; vmaddr lines marked '# auto'\n"
              "# are regenerated after a game update.  A vmaddr without the\n"
              "# marker is a manual override and is always kept.\n"
              "uuid = %s\n\n",
              uuid);

    int seen[SITE_COUNT];
    memset(seen, 0, sizeof seen);
    merge_section cur;
    memset(&cur, 0, sizeof cur);
    cur.id = -1;

    const char *p = old_text ? old_text : "";
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (n >= sizeof line)
            n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        p = eol ? eol + 1 : p + strlen(p);

        char work[512];
        snprintf(work, sizeof work, "%s", line);
        char *s = trim(work);

        if (*s == '[') {
            merge_flush(&o, &cur, resolved, resolved_count);
            char *close = strchr(s, ']');
            if (close)
                *close = 0;
            char *name = trim(s + 1);
            memset(&cur, 0, sizeof cur);
            cur.id = -1;
            snprintf(cur.name, sizeof cur.name, "%s", name);
            int id = site_id_by_name(name);
            if (id >= 0 && !seen[id]) {
                seen[id] = 1;
                cur.id = id;
            }
            ob_printf(&o, "%s\n", line);
            continue;
        }

        if (!cur.name[0]) {
            // Top level: drop the old uuid line, keep everything else.
            int is_uuid = 0;
            if (*s && *s != '#' && *s != ';') {
                char kv[512];
                snprintf(kv, sizeof kv, "%s", s);
                char *eq = strchr(kv, '=');
                if (eq) {
                    *eq = 0;
                    is_uuid = strcasecmp(trim(kv), "uuid") == 0;
                }
            }
            if (!is_uuid)
                ob_printf(&o, "%s\n", line);
            continue;
        }

        // Inside a section: an auto vmaddr is regenerated, a manual one kept.
        if (*s && *s != '#' && *s != ';') {
            char kv[512];
            snprintf(kv, sizeof kv, "%s", s);
            char *eq = strchr(kv, '=');
            if (eq) {
                *eq = 0;
                char *key = trim(kv);
                char *val = trim(eq + 1);
                if (strcasecmp(key, "vmaddr") == 0) {
                    char *hash = strchr(val, '#');
                    if (hash) {
                        char *mark = trim(hash + 1);
                        if (strcasecmp(mark, "auto") == 0)
                            continue; // stale auto address: regenerate
                    }
                    cur.had_vmaddr = 1;
                }
            }
        }
        ob_printf(&o, "%s\n", line);
    }
    merge_flush(&o, &cur, resolved, resolved_count);

    for (int id = 0; id < SITE_COUNT; id++) {
        if (seen[id])
            continue;
        uintptr_t v = 0;
        if (!resolved_lookup(resolved, resolved_count, g_table[id].name, &v))
            continue;
        ob_printf(&o, "[%s]\nvmaddr = 0x%lx # auto\n\n", g_table[id].name,
                  (unsigned long)v);
    }

    return o.failed ? -1 : 0;
}

static int write_full(int fd, const char *buf, size_t len) {
    while (len) {
        ssize_t w = write(fd, buf, len);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

static int write_file(const char *path, const char *buf, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    int r = write_full(fd, buf, len);
    if (close(fd) != 0 && r == 0)
        r = -1;
    return r;
}

int hoi4_shim_rewrite_sites_ini(const char *path, const char *uuid,
                               const site_override *resolved,
                               int resolved_count) {
    if (!path || !*path || !uuid)
        return -1;

    char old[CONFIG_MAX];
    old[0] = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t n = fread(old, 1, sizeof old - 1, f);
        fclose(f);
        old[n] = 0;
    }

    char merged[CONFIG_MAX * 2];
    if (hoi4_shim_merge_sites_ini(old, uuid, resolved, resolved_count, merged,
                                 sizeof merged) != 0)
        return -2;

    if (old[0]) {
        char bak[1200];
        snprintf(bak, sizeof bak, "%s.bak", path);
        // A failed backup must not stop the rewrite: the new file is still
        // complete, and the caller only ever loses the previous copy.
        (void)write_file(bak, old, strlen(old));
    }

    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -3;
    if (write_full(fd, merged, strlen(merged)) != 0 || fsync(fd) != 0) {
        close(fd);
        unlink(tmp);
        return -4;
    }
    if (close(fd) != 0) {
        unlink(tmp);
        return -5;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -6;
    }
    return 0;
}

void hoi4_shim_sites_telemetry(unsigned *uuid_match, unsigned *uuid_mismatch,
                               unsigned *rescanned, unsigned *ini_rewritten) {
    if (uuid_match)
        *uuid_match = g_tel_uuid_match;
    if (uuid_mismatch)
        *uuid_mismatch = g_tel_uuid_mismatch;
    if (rescanned)
        *rescanned = g_tel_rescanned;
    if (ini_rewritten)
        *ini_rewritten = g_tel_ini_rewritten;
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

static void write_template(const char *path) {
    mkdir_parents(path);
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fputs(
        "# hoi4-shim site table overrides\n"
        "#\n"
        "# uuid identifies the game build.  On a mismatch every hint and\n"
        "# vmaddr override is ignored, the sites are rescanned and this file is\n"
        "# rewritten.  'enabled' and manual vmaddr lines are preserved; vmaddr\n"
        "# lines marked '# auto' are regenerated.\n"
        "#\n"
        "# One section per site.  Unknown sites and keys are ignored.\n"
        "# Values here are defaults: HOI4_SHIM_ZLIB, HOI4_SHIM_PATCH_XCHG and\n"
        "# HOI4_SHIM_PATCH_WORKER (when set) take precedence over 'enabled'.\n"
        "#\n"
        "# enabled = 0|1     disable/enable one site\n"
        "# vmaddr  = 0x...   try this unslid address before scanning\n"
        "#\n"
        "# zlib (near-5 hooks):\n"
        "#   inflateInit2_ inflate inflateEnd deflateInit2_ deflate deflateEnd\n"
        "#   crc32 adler32 deflateResetKeep inflateReset\n"
        "# byte patches:\n"
        "#   XCHG_STATE_1 XCHG_STATE_2 WORKER_DEC WORKER_INC\n"
        "# peace batching (near-5 hooks, all three or none):\n"
        "#   PEACE_VFUNC5 THEATRE_BEGIN THEATRE_END\n"
        "# render throttle (near-5 hooks):\n"
        "#   RENDER_FRAME TICK_HOURLY INPUT_MOUSE INPUT_KEY\n"
        "#\n"
        "# [inflateInit2_]\n"
        "# enabled = 1\n"
        "# vmaddr = 0x102992090\n",
        f);
    fclose(f);
}

static void load_config(void) {
    const char *override_path = getenv("HOI4_SHIM_SITES_INI");
    const char *home = getenv("HOME");

    g_config_path[0] = 0;
    g_config_text[0] = 0;
    g_config_have_path = 0;
    g_config_regular = 0;

    if (override_path && *override_path) {
        snprintf(g_config_path, sizeof g_config_path, "%s", override_path);
    } else if (home && *home) {
        snprintf(g_config_path, sizeof g_config_path,
                 "%s/Library/Application Support/hoi4-shim/sites.ini", home);
    } else {
        return;
    }
    g_config_have_path = 1;

    FILE *f = fopen(g_config_path, "rb");
    if (!f) {
        // Only create the default config, never a caller-supplied path.
        if (!override_path || !*override_path)
            write_template(g_config_path);
        f = fopen(g_config_path, "rb");
        if (!f) {
            // A caller-supplied path that does not exist is read-only for us:
            // never create or rewrite it.
            struct stat st;
            g_config_regular = stat(g_config_path, &st) == 0 &&
                               S_ISREG(st.st_mode);
            return;
        }
    }
    size_t n = fread(g_config_text, 1, sizeof g_config_text - 1, f);
    fclose(f);
    g_config_text[n] = 0;

    struct stat st;
    g_config_regular = stat(g_config_path, &st) == 0 && S_ISREG(st.st_mode);

    g_override_count = hoi4_shim_parse_sites_ini(g_config_text, g_overrides,
                                                 SITE_MAX_OVERRIDES);
    if (g_override_count < 0)
        g_override_count = 0;
}

static site_override *find_override(const char *name) {
    for (int i = 0; i < g_override_count; i++) {
        if (strcmp(g_overrides[i].name, name) == 0)
            return &g_overrides[i];
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// resolution
// ---------------------------------------------------------------------------

static int layer_env(int layer) {
    const char *name = "HOI4_SHIM_PATCH_XCHG";
    if (layer == SITE_LAYER_ZLIB)
        name = "HOI4_SHIM_ZLIB";
    else if (layer == SITE_LAYER_WORKER)
        name = "HOI4_SHIM_PATCH_WORKER";
    else if (layer == SITE_LAYER_PEACE)
        name = "HOI4_SHIM_PATCH_PEACE";
    else if (layer == SITE_LAYER_RENDER)
        name = "HOI4_SHIM_PATCH_RENDER";
    const char *e = getenv(name);
    if (!e)
        return -1;
    return atoi(e) != 0;
}

static int effective_enabled(const site_desc *d, site_override *ov) {
    int enabled = 1;
    if (ov && ov->enabled >= 0)
        enabled = ov->enabled;
    int env = layer_env(d->layer);
    if (env >= 0)
        enabled = env; // env takes precedence
    return enabled;
}

static int g_any_hint_in_image;

static void resolve_site(int id, site_override *ov, int enabled,
                         int force_scan) {
    const site_desc *d = &g_table[id];
    site_resolution *r = &g_res[id];
    memset(r, 0, sizeof *r);
    if (!enabled) {
        r->status = SITE_RES_DISABLED;
        return;
    }

    // On a uuid mismatch every hint and vmaddr override is ignored: the game
    // moved, so a stale address is worse than no address.
    uintptr_t hint =
        (!force_scan && ov && ov->has_vmaddr) ? ov->vmaddr : d->vmaddr_hint;
    intptr_t slide = main_slide();
    if (!force_scan && hint && unslid_executable(hint, d->window_len)) {
        g_any_hint_in_image = 1;
        const unsigned char *p = (const unsigned char *)(slide + (intptr_t)hint);
        if (hoi4_shim_sig_match(p, d->sig, d->mask, d->window_len)) {
            r->status = SITE_RES_HINT;
            r->vmaddr = hint;
            r->target = (void *)p;
            return;
        }
    }

    uintptr_t base = 0;
    size_t len = 0;
    if (!exec_text_range(&base, &len)) {
        r->status = SITE_RES_MISS;
        return;
    }
    if (force_scan)
        g_tel_rescanned++;
    uintptr_t off = 0;
    size_t n = hoi4_shim_scan_masked((const unsigned char *)base, len, d->sig,
                                    d->mask, d->window_len, &off);
    r->matches = (unsigned)n;
    if (n == 1) {
        r->status = SITE_RES_SCAN;
        r->target = (void *)(base + off);
        r->vmaddr = (uintptr_t)((intptr_t)(base + off) - slide);
    } else if (n == 0) {
        r->status = SITE_RES_MISS;
    } else {
        r->status = SITE_RES_AMBIGUOUS;
    }
}

// All-or-nothing groups.  A partial stream-state group would let native init
// meet zlib-ng process (or the reverse), and the peace batching hooks are only
// safe together (a scope hook without the begin/end pair would defer forever),
// so one unresolved member disables the whole group.
static void apply_one_group(int group, int *off_flag) {
    int ok = 1;
    int any_enabled = 0;
    for (int i = 0; i < SITE_COUNT; i++) {
        if (g_table[i].group != group)
            continue;
        site_status s = g_res[i].status;
        if (s != SITE_RES_DISABLED)
            any_enabled = 1;
        if (s != SITE_RES_HINT && s != SITE_RES_SCAN)
            ok = 0;
    }
    if (ok || !any_enabled)
        return;
    *off_flag = 1;
    for (int i = 0; i < SITE_COUNT; i++) {
        if (g_table[i].group == group &&
            (g_res[i].status == SITE_RES_HINT || g_res[i].status == SITE_RES_SCAN))
            g_res[i].status = SITE_RES_GROUP_OFF;
    }
}

static void apply_group_rule(void) {
    apply_one_group(SITE_GROUP_STREAM, &g_stream_group_off);
    apply_one_group(SITE_GROUP_PEACE, &g_peace_group_off);
}

// ---------------------------------------------------------------------------
// logging
// ---------------------------------------------------------------------------

static void log_resolution(void) {
    const char *stats = getenv("HOI4_SHIM_SITES_STATS");
    int verbose = stats && atoi(stats) != 0;
    int interesting = verbose || g_any_hint_in_image || g_force_scan;
    for (int i = 0; i < SITE_COUNT && !interesting; i++) {
        site_status s = g_res[i].status;
        if (s == SITE_RES_SCAN || s == SITE_RES_AMBIGUOUS ||
            s == SITE_RES_GROUP_OFF)
            interesting = 1;
    }
    if (!interesting)
        return;

    hoi4_log(HOI4_LOG_DEBUG, "sites: uuid=%s version=%s build=%s\n", g_uuid,
             g_version, g_build);
    if (g_stored_uuid[0])
        hoi4_log(HOI4_LOG_DEBUG, "sites: ini uuid=%s%s\n", g_stored_uuid,
                 g_force_scan ? " (rescan)" : " (match)");

    int hint = 0, scan = 0, miss = 0, disabled = 0, group_off = 0;
    for (int i = 0; i < SITE_COUNT; i++) {
        const site_desc *d = &g_table[i];
        const site_resolution *r = &g_res[i];
        switch (r->status) {
        case SITE_RES_HINT:
            hint++;
            if (verbose)
                hoi4_log(HOI4_LOG_DEBUG, "sites: %s: hint 0x%lx\n", d->name,
                         (unsigned long)r->vmaddr);
            break;
        case SITE_RES_SCAN:
            scan++;
            hoi4_log(HOI4_LOG_INFO, "sites: %s: scan 0x%lx\n", d->name,
                     (unsigned long)r->vmaddr);
            break;
        case SITE_RES_MISS:
            miss++;
            hoi4_log(HOI4_LOG_INFO, "sites: %s: miss (no match)\n", d->name);
            break;
        case SITE_RES_AMBIGUOUS:
            miss++;
            hoi4_log(HOI4_LOG_WARN, "sites: %s: miss (%u matches)\n", d->name,
                     r->matches);
            break;
        case SITE_RES_DISABLED:
            disabled++;
            break;
        case SITE_RES_GROUP_OFF:
            group_off++;
            break;
        default:
            break;
        }
    }
    if (g_stream_group_off)
        hoi4_log(HOI4_LOG_WARN,
                 "sites: stream group off (one member unresolved)\n");
    if (g_peace_group_off)
        hoi4_log(HOI4_LOG_WARN,
                 "sites: peace group off (one member unresolved)\n");
    hoi4_log(HOI4_LOG_INFO,
             "sites: %d sites hint=%d scan=%d miss=%d disabled=%d group_off=%d\n",
             SITE_COUNT, hint, scan, miss, disabled, group_off);
}

// ---------------------------------------------------------------------------
// run summary
// ---------------------------------------------------------------------------

void hoi4_shim_report_sites(FILE *f) {
    fprintf(f, "game:    uuid=%s version=%s build=%s\n", g_uuid, g_version,
            g_build);
    int hint = 0, scan = 0, miss = 0, disabled = 0, group_off = 0;
    for (int i = 0; i < SITE_COUNT; i++) {
        switch (g_res[i].status) {
        case SITE_RES_HINT: hint++; break;
        case SITE_RES_SCAN: scan++; break;
        case SITE_RES_MISS:
        case SITE_RES_AMBIGUOUS: miss++; break;
        case SITE_RES_DISABLED: disabled++; break;
        case SITE_RES_GROUP_OFF: group_off++; break;
        default: break;
        }
    }
    fprintf(f, "sites:   hint=%d scan=%d miss=%d disabled=%d group_off=%d\n",
            hint, scan, miss, disabled, group_off);
    fprintf(f,
            "sites:   uuid_match=%u uuid_mismatch=%u rescanned=%u "
            "ini_rewritten=%u\n",
            g_tel_uuid_match, g_tel_uuid_mismatch, g_tel_rescanned,
            g_tel_ini_rewritten);
    for (int i = 0; i < SITE_COUNT; i++) {
        const site_resolution *r = &g_res[i];
        const char *s = "none";
        switch (r->status) {
        case SITE_RES_HINT: s = "hint"; break;
        case SITE_RES_SCAN: s = "scan"; break;
        case SITE_RES_MISS: s = "miss"; break;
        case SITE_RES_AMBIGUOUS: s = "ambiguous"; break;
        case SITE_RES_DISABLED: s = "disabled"; break;
        case SITE_RES_GROUP_OFF: s = "group_off"; break;
        default: break;
        }
        fprintf(f, "         %-18s %-9s 0x%lx\n", g_table[i].name, s,
                (unsigned long)r->vmaddr);
    }
}

// After a uuid mismatch the freshly scanned addresses are written back.  A
// read-only home (or a caller-supplied config) must never crash the shim: the
// in-memory resolution is already applied, so a failed rewrite is only logged.
static void rewrite_config_after_rescan(void) {
    if (!g_config_have_path || !g_config_regular) {
        hoi4_log(HOI4_LOG_DEBUG,
                 "sites: rescan done; %s is not a writable regular file, not "
                 "rewriting",
                 g_config_have_path ? g_config_path : "(no path)");
        return;
    }

    site_override resolved[SITE_MAX_OVERRIDES];
    int n = 0;
    for (int i = 0; i < SITE_COUNT && n < SITE_MAX_OVERRIDES; i++) {
        site_status s = g_res[i].status;
        if (s != SITE_RES_HINT && s != SITE_RES_SCAN)
            continue;
        memset(&resolved[n], 0, sizeof resolved[n]);
        snprintf(resolved[n].name, sizeof resolved[n].name, "%s",
                 g_table[i].name);
        resolved[n].vmaddr = g_res[i].vmaddr;
        resolved[n].has_vmaddr = 1;
        n++;
    }
    if (n == 0) {
        // Not the game image (or nothing matched): keep the user's file.
        hoi4_log(HOI4_LOG_DEBUG,
                 "sites: rescan done; no site resolved, not rewriting");
        return;
    }

    int r = hoi4_shim_rewrite_sites_ini(g_config_path, g_uuid, resolved, n);
    if (r == 0) {
        g_tel_ini_rewritten = 1;
        hoi4_log(HOI4_LOG_INFO, "sites: rescan resolved %d sites, rewrote %s",
                 n, g_config_path);
    } else {
        hoi4_log(HOI4_LOG_WARN,
                 "sites: rescan resolved %d sites, could not rewrite %s (%d); "
                 "continuing in memory",
                 n, g_config_path, r);
    }
}

void hoi4_shim_sites_init(void) {
    if (g_initialized)
        return;
    g_initialized = 1;

    load_config();
    read_fingerprint();

    const char *e = getenv("HOI4_SHIM_FORCE_RESCAN");
    int force = e && *e && atoi(e) != 0;
    e = getenv("HOI4_SHIM_NO_HINTS");
    int no_hints = e && *e && atoi(e) != 0;

    g_stored_uuid[0] = 0;
    (void)hoi4_shim_parse_sites_ini_uuid(g_config_text, g_stored_uuid,
                                        sizeof g_stored_uuid);
    int image_known = strcasecmp(g_uuid, "unknown") != 0;
    int uuid_match = image_known && g_stored_uuid[0] &&
                     hoi4_shim_uuid_equal(g_stored_uuid, g_uuid);
    if (uuid_match)
        g_tel_uuid_match++;
    else if (image_known)
        g_tel_uuid_mismatch++;

    g_force_scan = hoi4_shim_need_rescan(g_stored_uuid, g_uuid, force, no_hints);
    for (int i = 0; i < SITE_COUNT; i++) {
        site_override *ov = find_override(g_table[i].name);
        resolve_site(i, ov, effective_enabled(&g_table[i], ov), g_force_scan);
    }
    apply_group_rule();
    // no_hints alone only changes how we resolve; a mismatch (or an explicit
    // forced rescan) is what persists fresh addresses.
    if (image_known && (force || !uuid_match))
        rewrite_config_after_rescan();
    log_resolution();
}
