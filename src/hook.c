// hoi4-shim zlib layer: redirect the game's statically linked zlib 1.2.8
// entry points to zlib-ng (ZLIB_COMPAT) at runtime.
//
// Design notes
// ------------
// * Every zlib entry point the game calls directly is patched with a 5-byte
//   relative JMP to a thunk (near-5 hook).  Runs of code that call zlib only
//   through these entries keep working.
// * z_stream state must never be shared between implementations, so we track
//   which streams were initialised by zlib-ng.  Process/end/reset thunks route
//   tracked streams to zlib-ng and untracked ones to the native function via a
//   relocated trampoline.
// * Hooks are installed in a constructor, before the game's own threads exist.
//   Other Mach threads (if any) are suspended while the 5 bytes are written.
// * If any byte signature does not match (a different game build), the whole
//   stream-state group is skipped so native zlib stays intact everywhere.
//
// Env knobs:
//   HOI4_SHIM_ZLIB=0|1        enable/disable the zlib layer (default 1)
//   HOI4_SHIM_ZLIB_STATS=1   print per-hook call counters at exit

#define _DARWIN_C_SOURCE

#include "hook.h"

#include "log.h"
#include "report.h"

#include <zlib.h>

#include <crt_externs.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_prot.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// The game and zlib-ng must agree on the x86_64 z_stream layout.
_Static_assert(sizeof(z_stream) == 112, "z_stream ABI is not the x86_64 zlib ABI");

// ---------------------------------------------------------------------------
// function signatures (native zlib 1.2.8 and zlib-ng compat are identical)
// ---------------------------------------------------------------------------

typedef int (*fn_inflate_init2)(z_streamp, int, const char *, int);
typedef int (*fn_inflate)(z_streamp, int);
typedef int (*fn_inflate_end)(z_streamp);
typedef int (*fn_deflate_init2)(z_streamp, int, int, int, int, int, const char *, int);
typedef int (*fn_deflate)(z_streamp, int);
typedef int (*fn_deflate_end)(z_streamp);
typedef unsigned long (*fn_crc32)(unsigned long, const unsigned char *, unsigned int);
typedef unsigned long (*fn_adler32)(unsigned long, const unsigned char *, unsigned int);
typedef int (*fn_deflate_reset_keep)(z_streamp);
typedef int (*fn_inflate_reset)(z_streamp);

// ---------------------------------------------------------------------------
// per-site runtime state (the static description is in sites.c)
// ---------------------------------------------------------------------------

typedef struct {
    int state;                 // 0 = untouched, 1 = hooked, -1 = skipped
    void *target;
    unsigned char saved[8];    // original first 5 bytes (for a possible unhook)
    void *trampoline;
    _Atomic uint64_t calls;
    _Atomic uint64_t native_fallbacks;
} zhook;

static zhook g_hooks[SITE_COUNT];
// One hook slot for a target derived from a resolved site (no table entry).
static zhook g_raw_hook;

// Native entry points reached through the trampolines (untracked streams).
static fn_inflate native_inflate;
static fn_inflate_end native_inflate_end;
static fn_deflate native_deflate;
static fn_deflate_end native_deflate_end;
static fn_deflate_reset_keep native_deflate_reset_keep;
static fn_inflate_reset native_inflate_reset;

static int g_zlib_enabled = 1;
static int g_stats_enabled = 0;

// ---------------------------------------------------------------------------
// stream ownership tracking
// ---------------------------------------------------------------------------

enum { KIND_INFLATE = 1, KIND_DEFLATE = 2 };

typedef struct stream_rec {
    z_streamp strm;
    int kind;
    struct stream_rec *next;
} stream_rec;

#define STREAM_BUCKETS 256
static stream_rec *g_streams[STREAM_BUCKETS];
static pthread_mutex_t g_stream_lock = PTHREAD_MUTEX_INITIALIZER;

static size_t stream_bucket(z_streamp s) {
    return ((uintptr_t)s >> 4) % STREAM_BUCKETS;
}

static int stream_has(z_streamp s, int kind) {
    if (!s)
        return 0;
    int found = 0;
    pthread_mutex_lock(&g_stream_lock);
    for (stream_rec *r = g_streams[stream_bucket(s)]; r; r = r->next) {
        if (r->strm == s && r->kind == kind) {
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_stream_lock);
    return found;
}

static void stream_add(z_streamp s, int kind) {
    if (!s)
        return;
    pthread_mutex_lock(&g_stream_lock);
    stream_rec *r = g_streams[stream_bucket(s)];
    for (; r; r = r->next) {
        if (r->strm == s) {
            r->kind = kind;
            goto done;
        }
    }
    r = (stream_rec *)malloc(sizeof *r);
    if (r) {
        r->strm = s;
        r->kind = kind;
        r->next = g_streams[stream_bucket(s)];
        g_streams[stream_bucket(s)] = r;
    }
done:
    pthread_mutex_unlock(&g_stream_lock);
}

static int stream_remove(z_streamp s, int kind) {
    if (!s)
        return 0;
    int removed = 0;
    pthread_mutex_lock(&g_stream_lock);
    stream_rec **pp = &g_streams[stream_bucket(s)];
    while (*pp) {
        stream_rec *r = *pp;
        if (r->strm == s && r->kind == kind) {
            *pp = r->next;
            free(r);
            removed = 1;
            break;
        }
        pp = &r->next;
    }
    pthread_mutex_unlock(&g_stream_lock);
    return removed;
}

// ---------------------------------------------------------------------------
// thunks
// ---------------------------------------------------------------------------

static void count_call(int id) {
    atomic_fetch_add(&g_hooks[id].calls, 1);
}

static void count_native(int id) {
    atomic_fetch_add(&g_hooks[id].native_fallbacks, 1);
}

static int hz_inflate_init2(z_streamp strm, int windowBits, const char *version,
                            int stream_size) {
    (void)version;
    (void)stream_size;
    count_call(HZ_INFLATE_INIT2);
    // zlib-ng compat only compares version[0] and stream_size, but force both
    // so the game's "1.2.3"/112 arguments can never matter.
    int r = inflateInit2_(strm, windowBits, ZLIB_VERSION, (int)sizeof(z_stream));
    if (r == Z_OK)
        stream_add(strm, KIND_INFLATE);
    return r;
}

static int hz_inflate(z_streamp strm, int flush) {
    count_call(HZ_INFLATE);
    if (stream_has(strm, KIND_INFLATE))
        return inflate(strm, flush);
    count_native(HZ_INFLATE);
    return native_inflate ? native_inflate(strm, flush) : Z_STREAM_ERROR;
}

static int hz_inflate_end(z_streamp strm) {
    count_call(HZ_INFLATE_END);
    if (stream_remove(strm, KIND_INFLATE))
        return inflateEnd(strm);
    count_native(HZ_INFLATE_END);
    return native_inflate_end ? native_inflate_end(strm) : Z_STREAM_ERROR;
}

static int hz_deflate_init2(z_streamp strm, int level, int method, int windowBits,
                            int memLevel, int strategy, const char *version,
                            int stream_size) {
    (void)version;
    (void)stream_size;
    count_call(HZ_DEFLATE_INIT2);
    int r = deflateInit2_(strm, level, method, windowBits, memLevel, strategy,
                          ZLIB_VERSION, (int)sizeof(z_stream));
    if (r == Z_OK)
        stream_add(strm, KIND_DEFLATE);
    return r;
}

static int hz_deflate(z_streamp strm, int flush) {
    count_call(HZ_DEFLATE);
    if (stream_has(strm, KIND_DEFLATE))
        return deflate(strm, flush);
    count_native(HZ_DEFLATE);
    return native_deflate ? native_deflate(strm, flush) : Z_STREAM_ERROR;
}

static int hz_deflate_end(z_streamp strm) {
    count_call(HZ_DEFLATE_END);
    if (stream_remove(strm, KIND_DEFLATE))
        return deflateEnd(strm);
    count_native(HZ_DEFLATE_END);
    return native_deflate_end ? native_deflate_end(strm) : Z_STREAM_ERROR;
}

static unsigned long hz_crc32(unsigned long crc, const unsigned char *buf,
                              unsigned int len) {
    count_call(HZ_CRC32);
    return crc32(crc, buf, len);
}

static unsigned long hz_adler32(unsigned long adler, const unsigned char *buf,
                                unsigned int len) {
    count_call(HZ_ADLER32);
    return adler32(adler, buf, len);
}

static int hz_deflate_reset_keep(z_streamp strm) {
    count_call(HZ_DEFLATE_RESET_KEEP);
    if (stream_has(strm, KIND_DEFLATE))
        return deflateResetKeep(strm);
    count_native(HZ_DEFLATE_RESET_KEEP);
    return native_deflate_reset_keep ? native_deflate_reset_keep(strm) : Z_STREAM_ERROR;
}

static int hz_inflate_reset(z_streamp strm) {
    count_call(HZ_INFLATE_RESET);
    if (stream_has(strm, KIND_INFLATE))
        return inflateReset(strm);
    count_native(HZ_INFLATE_RESET);
    return native_inflate_reset ? native_inflate_reset(strm) : Z_STREAM_ERROR;
}

static void assign_thunks(void) {
    hoi4_shim_sites_set_thunk(HZ_INFLATE_INIT2, (void *)hz_inflate_init2);
    hoi4_shim_sites_set_thunk(HZ_INFLATE, (void *)hz_inflate);
    hoi4_shim_sites_set_thunk(HZ_INFLATE_END, (void *)hz_inflate_end);
    hoi4_shim_sites_set_thunk(HZ_DEFLATE_INIT2, (void *)hz_deflate_init2);
    hoi4_shim_sites_set_thunk(HZ_DEFLATE, (void *)hz_deflate);
    hoi4_shim_sites_set_thunk(HZ_DEFLATE_END, (void *)hz_deflate_end);
    hoi4_shim_sites_set_thunk(HZ_CRC32, (void *)hz_crc32);
    hoi4_shim_sites_set_thunk(HZ_ADLER32, (void *)hz_adler32);
    hoi4_shim_sites_set_thunk(HZ_DEFLATE_RESET_KEEP, (void *)hz_deflate_reset_keep);
    hoi4_shim_sites_set_thunk(HZ_INFLATE_RESET, (void *)hz_inflate_reset);
}

// ---------------------------------------------------------------------------
// Mach-O / patching helpers
// ---------------------------------------------------------------------------

static int patch_bytes_locked(void *target, const unsigned char *code, size_t n) {
    size_t page = (size_t)getpagesize();
    mach_vm_address_t addr = (mach_vm_address_t)target & ~(mach_vm_address_t)(page - 1);
    mach_vm_size_t len = page;

    kern_return_t kr = mach_vm_protect(mach_task_self(), addr, len, FALSE,
                                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        hoi4_log(HOI4_LOG_ERROR, "zlib: mach_vm_protect(RW) failed at %p: %d",
                 target, kr);
        return -3;
    }
    memcpy(target, code, n);
    sys_icache_invalidate(target, n);
    kr = mach_vm_protect(mach_task_self(), addr, len, FALSE,
                        VM_PROT_READ | VM_PROT_EXECUTE);
    if (kr != KERN_SUCCESS) {
        hoi4_log(HOI4_LOG_ERROR, "zlib: mach_vm_protect(RX) failed at %p: %d",
                 target, kr);
        return -3;
    }
    return 0;
}

// Non-suspending concurrency check.  We deliberately do NOT thread_suspend():
// under Rosetta 2, suspending the runtime's helper threads can deadlock the
// process.  Instead we read every other thread's PC and refuse to patch if one
// is currently executing inside the main image's executable text.  Combined
// with installing hooks from a constructor (before the game starts its own
// threads) this makes torn execution of the 5-byte patch impossible in the
// intended context.
static const struct mach_header_64 *main_header(void) {
    // Image index 0 is not reliable under Rosetta with an inserted dylib.
    const struct mach_header_64 *mh =
        (const struct mach_header_64 *)_NSGetMachExecuteHeader();
    if (!mh || mh->magic != MH_MAGIC_64)
        return NULL;
    return mh;
}

static int other_thread_in_main_text(void) {
    const struct mach_header_64 *mh = main_header();
    if (!mh)
        return 0;
    uintptr_t text_start = 0, text_end = 0;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg =
                (const struct segment_command_64 *)lc;
            if ((seg->initprot & VM_PROT_EXECUTE) &&
                strncmp(seg->segname, "__TEXT", 6) == 0) {
                // The header lives at the start of __TEXT, so the slid range
                // starts at mh itself.
                text_start = (uintptr_t)mh;
                text_end = text_start + (uintptr_t)seg->vmsize;
            }
        }
        p += lc->cmdsize;
    }
    if (!text_start)
        return 0;

    thread_act_array_t threads = NULL;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS)
        return 0;
    mach_port_t self = mach_thread_self();
    int busy = 0;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        if (threads[i] == self)
            continue;
        x86_thread_state64_t st;
        mach_msg_type_number_t st_count = x86_THREAD_STATE64_COUNT;
        if (thread_get_state(threads[i], x86_THREAD_STATE64,
                             (thread_state_t)&st, &st_count) == KERN_SUCCESS) {
            uintptr_t pc = (uintptr_t)st.__rip;
            if (pc >= text_start && pc < text_end) {
                busy = 1;
                break;
            }
        }
    }
    mach_port_deallocate(mach_task_self(), self);
    vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(thread_t));
    return busy;
}

static int patch_bytes(void *target, const unsigned char *code, size_t n) {
    if (other_thread_in_main_text()) {
        hoi4_log(HOI4_LOG_WARN,
                 "zlib: another thread is executing main-image text; not patching");
        return -3;
    }
    return patch_bytes_locked(target, code, n);
}

static void *make_trampoline(void *target, size_t copy_len) {
    size_t page = (size_t)getpagesize();
    unsigned char *mem = (unsigned char *)mmap(NULL, page, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED)
        return NULL;
    memcpy(mem, target, copy_len);
    intptr_t rel = (intptr_t)((unsigned char *)target + copy_len) -
                   (intptr_t)(mem + copy_len + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        munmap(mem, page);
        return NULL;
    }
    mem[copy_len] = 0xE9;
    int32_t rel32 = (int32_t)rel;
    memcpy(mem + copy_len + 1, &rel32, 4);
    if (mprotect(mem, page, PROT_READ | PROT_EXEC) != 0) {
        munmap(mem, page);
        return NULL;
    }
    return mem;
}

static int verify_bytes(const void *target, const unsigned char *expect, size_t len) {
    return target && expect && len && memcmp(target, expect, len) == 0;
}

// Generic single-byte text rewrite shared with the patch layer (patch.c).
int hoi4_shim_patch_text_byte(void *target, const unsigned char *expect,
                             size_t expect_len, size_t patch_off,
                             unsigned char from, unsigned char to) {
    if (!target || !expect || patch_off >= expect_len)
        return -1;
    if (!verify_bytes(target, expect, expect_len))
        return -2;
    if (((const unsigned char *)target)[patch_off] != from)
        return -3;
    unsigned char code = to;
    return patch_bytes((unsigned char *)target + patch_off, &code, 1) == 0 ? 0 : -4;
}

// Multi-byte sequence rewrite shared with the patch layer (patch.c).
int hoi4_shim_patch_text_seq(void *target, const unsigned char *expect,
                            size_t expect_len, size_t patch_off,
                            const unsigned char *bytes, size_t len) {
    if (!target || !expect || !bytes || !len || patch_off > expect_len ||
        len > expect_len - patch_off)
        return -1;
    if (!verify_bytes(target, expect, expect_len))
        return -2;
    return patch_bytes((unsigned char *)target + patch_off, bytes, len) == 0
               ? 0
               : -4;
}

// Install one hook.  Returns 0 on success, negative on failure.
static int install_hook(int id, void *target, const unsigned char *expect,
                        const unsigned char *mask, size_t expect_len,
                        size_t copy_len, int need_trampoline) {
    if (id < 0 || id >= SITE_COUNT)
        return -1;
    zhook *h = &g_hooks[id];
    const site_desc *d = hoi4_shim_site(id);
    if (!target || !expect || expect_len < 5 || copy_len < 5 || !d || !d->thunk)
        return -1;
    if (!hoi4_shim_sig_match(target, expect, mask, expect_len))
        return -1;
    if (h->state == 1)
        return -2;

    void *tramp = NULL;
    if (need_trampoline) {
        tramp = make_trampoline(target, copy_len);
        if (!tramp)
            return -3;
    }

    intptr_t rel = (intptr_t)d->thunk - ((intptr_t)target + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        if (tramp)
            munmap(tramp, (size_t)getpagesize());
        return -3;
    }
    unsigned char code[5];
    code[0] = 0xE9;
    int32_t rel32 = (int32_t)rel;
    memcpy(code + 1, &rel32, 4);

    memcpy(h->saved, target, 5);
    int r = patch_bytes(target, code, 5);
    if (r != 0) {
        if (tramp)
            munmap(tramp, (size_t)getpagesize());
        return r;
    }
    h->target = target;
    h->trampoline = tramp;
    h->state = 1;

    switch (id) {
    case HZ_INFLATE:
        native_inflate = (fn_inflate)tramp;
        break;
    case HZ_INFLATE_END:
        native_inflate_end = (fn_inflate_end)tramp;
        break;
    case HZ_DEFLATE:
        native_deflate = (fn_deflate)tramp;
        break;
    case HZ_DEFLATE_END:
        native_deflate_end = (fn_deflate_end)tramp;
        break;
    case HZ_DEFLATE_RESET_KEEP:
        native_deflate_reset_keep = (fn_deflate_reset_keep)tramp;
        break;
    case HZ_INFLATE_RESET:
        native_inflate_reset = (fn_inflate_reset)tramp;
        break;
    default:
        break;
    }
    return 0;
}

static void unhook(zhook *h) {
    if (h->state != 1 || !h->target)
        return;
    patch_bytes(h->target, h->saved, 5);
    h->state = 0;
}

// ---------------------------------------------------------------------------
// production installation
// ---------------------------------------------------------------------------

static const int stream_group[] = {
    HZ_INFLATE_INIT2, HZ_INFLATE, HZ_INFLATE_END,
    HZ_DEFLATE_INIT2, HZ_DEFLATE, HZ_DEFLATE_END,
    HZ_DEFLATE_RESET_KEEP, HZ_INFLATE_RESET,
};
static const int stateless_group[] = { HZ_CRC32, HZ_ADLER32 };

static void install_production(void) {
    // The resolver already applied the group rule: either every stream-state
    // site is resolved, or none of them may be installed.
    int group_ok = 1;
    for (size_t i = 0; i < sizeof stream_group / sizeof stream_group[0]; i++) {
        if (!hoi4_shim_site_is_resolved(stream_group[i]))
            group_ok = 0;
    }
    if (!group_ok) {
        for (size_t i = 0; i < sizeof stream_group / sizeof stream_group[0]; i++)
            g_hooks[stream_group[i]].state = -1;
        // Quiet when this is simply not the game image; the resolver already
        // logged anything interesting when stats are on.
        int interesting = g_stats_enabled;
        for (size_t i = 0; i < sizeof stream_group / sizeof stream_group[0]; i++) {
            site_status s = hoi4_shim_site_resolution(stream_group[i])->status;
            if (s != SITE_RES_MISS)
                interesting = 1;
        }
        if (interesting)
            hoi4_log(HOI4_LOG_WARN,
                     "zlib: stream hooks not installed; native zlib left intact");
    } else {
        int installed = 0;
        for (size_t i = 0; i < sizeof stream_group / sizeof stream_group[0]; i++) {
            int id = stream_group[i];
            const site_desc *d = hoi4_shim_site(id);
            const site_resolution *res = hoi4_shim_site_resolution(id);
            int r = install_hook(id, res->target, d->sig, d->mask, d->window_len,
                                 d->copy_len, d->need_trampoline);
            if (r != 0) {
                hoi4_log(HOI4_LOG_ERROR,
                         "zlib: %s: install failed (%d), rolling back", d->name,
                         r);
                for (size_t j = 0; j < i; j++)
                    unhook(&g_hooks[stream_group[j]]);
                installed = 0;
                break;
            }
            installed++;
        }
        if (installed)
            hoi4_log(HOI4_LOG_INFO,
                     "zlib: %d stream hooks installed (zlib-ng)", installed);
    }

    // crc32/adler32 are stateless: safe to redirect independently.
    for (size_t i = 0; i < sizeof stateless_group / sizeof stateless_group[0]; i++) {
        int id = stateless_group[i];
        const site_desc *d = hoi4_shim_site(id);
        const site_resolution *res = hoi4_shim_site_resolution(id);
        if (!hoi4_shim_site_is_resolved(id)) {
            g_hooks[id].state = -1;
            continue;
        }
        int r = install_hook(id, res->target, d->sig, d->mask, d->window_len,
                             d->copy_len, 0);
        if (r != 0) {
            hoi4_log(HOI4_LOG_ERROR,
                     "zlib: %s: install failed (%d), leaving native", d->name, r);
            g_hooks[id].state = -1;
        }
    }
}

// ---------------------------------------------------------------------------
// offline test entry point
// ---------------------------------------------------------------------------

int hoi4_shim_test_hook(int which, void *target, const unsigned char *expect,
                       size_t expect_len, size_t copy_len) {
    if (which < 0 || which >= SITE_COUNT)
        return -1;
    const site_desc *d = hoi4_shim_site(which);
    return install_hook(which, target, expect, NULL, expect_len, copy_len,
                        d ? d->need_trampoline : 0);
}

// ---------------------------------------------------------------------------
// generic near-5 installation for non-zlib layers (used by render.c)
// ---------------------------------------------------------------------------

int hoi4_shim_near_hook_install(int id) {
    const site_desc *d = hoi4_shim_site(id);
    const site_resolution *res = hoi4_shim_site_resolution(id);
    if (!d || !res || !hoi4_shim_site_is_resolved(id))
        return -1;
    return install_hook(id, res->target, d->sig, d->mask, d->window_len,
                        d->copy_len, d->need_trampoline);
}

void *hoi4_shim_near_hook_original(int id) {
    if (id < 0 || id >= SITE_COUNT)
        return NULL;
    return g_hooks[id].trampoline;
}

int hoi4_shim_near_hook_uninstall(int id) {
    if (id < 0 || id >= SITE_COUNT)
        return -1;
    if (g_hooks[id].state != 1 || !g_hooks[id].target)
        return -1;
    unhook(&g_hooks[id]);
    return 0;
}

// Compatibility surface used by peace.c: the same shared hook slots as
// hoi4_shim_near_hook_*(), with the trampoline returned through *trampoline.
int hoi4_shim_install_site_hook(int id, void **trampoline) {
    if (trampoline)
        *trampoline = NULL;
    int r = hoi4_shim_near_hook_install(id);
    if (r == 0 && trampoline)
        *trampoline = hoi4_shim_near_hook_original(id);
    return r;
}

void hoi4_shim_remove_site_hook(int id) { hoi4_shim_near_hook_uninstall(id); }

int hoi4_shim_near_hook_install_raw(void *target, const unsigned char *expect,
                                    const unsigned char *mask,
                                    size_t expect_len, size_t copy_len,
                                    void *thunk, void **trampoline) {
    zhook *h = &g_raw_hook;
    if (trampoline)
        *trampoline = NULL;
    if (!target || !expect || !thunk || expect_len < 5 || copy_len < 5 ||
        copy_len > expect_len)
        return -1;
    if (!hoi4_shim_sig_match(target, expect, mask, expect_len))
        return -1;
    if (h->state == 1)
        return -2;

    void *tramp = make_trampoline(target, copy_len);
    if (!tramp)
        return -3;
    intptr_t rel = (intptr_t)thunk - ((intptr_t)target + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        munmap(tramp, (size_t)getpagesize());
        return -3;
    }
    unsigned char code[5];
    code[0] = 0xE9;
    int32_t rel32 = (int32_t)rel;
    memcpy(code + 1, &rel32, 4);

    memcpy(h->saved, target, 5);
    int r = patch_bytes(target, code, 5);
    if (r != 0) {
        munmap(tramp, (size_t)getpagesize());
        return r;
    }
    h->target = target;
    h->trampoline = tramp;
    h->state = 1;
    if (trampoline)
        *trampoline = tramp;
    return 0;
}

int hoi4_shim_near_hook_uninstall_raw(void) {
    if (g_raw_hook.state != 1 || !g_raw_hook.target)
        return -1;
    unhook(&g_raw_hook);
    return 0;
}

// ---------------------------------------------------------------------------
// lifecycle
// ---------------------------------------------------------------------------

static void print_stats(void) {
    fprintf(stderr, "[hoi4-shim] zlib:");
    for (int i = 0; i < HZ_HOOK_COUNT; i++) {
        zhook *h = &g_hooks[i];
        fprintf(stderr, " %s=%s calls=%llu native=%llu", hoi4_shim_site(i)->name,
                h->state == 1 ? "hooked" : (h->state == -1 ? "skipped" : "off"),
                (unsigned long long)h->calls,
                (unsigned long long)h->native_fallbacks);
    }
    fprintf(stderr, "\n");
}

__attribute__((constructor)) static void zlib_hook_init(void) {
    assign_thunks();
    const char *e;
    if ((e = getenv("HOI4_SHIM_ZLIB")))
        g_zlib_enabled = atoi(e) != 0;
    if ((e = getenv("HOI4_SHIM_ZLIB_STATS")))
        g_stats_enabled = atoi(e) != 0;
    hoi4_shim_sites_init();
    if (!g_zlib_enabled)
        return;
    install_production();
}

__attribute__((destructor)) static void zlib_hook_fini(void) {
    if (g_stats_enabled)
        print_stats();
}

void hoi4_shim_report_zlib(FILE *f) {
    fprintf(f, "zlib:");
    for (int i = 0; i < HZ_HOOK_COUNT; i++) {
        zhook *h = &g_hooks[i];
        fprintf(f, " %s=%s/%llu/%llu", hoi4_shim_site(i)->name,
                h->state == 1 ? "hooked" : (h->state == -1 ? "skipped" : "off"),
                (unsigned long long)h->calls,
                (unsigned long long)h->native_fallbacks);
    }
    fprintf(f, "\n");
}
