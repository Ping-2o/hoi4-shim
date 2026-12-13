// hoi4-shim byte-patch layer: turn the two 1.17 state-release `xchg` stores
// into plain `mov` stores at runtime.
//
// The sites themselves (address hints, byte windows, opcodes) live in the
// central table in sites.c; this file only applies and rolls them back.
// Both sites are in the main image's __TEXT, so the page is made writable with
// VM_PROT_COPY (exactly like the zlib near-5 hooks in hook.c) and restored to
// RX afterwards.  Runs from a constructor, before the game starts its threads.
//
// Env knobs:
//   HOI4_SHIM_PATCH_XCHG=0|1   enable the xchg->mov patches (default 1)
//   HOI4_SHIM_PATCH_STATS=1   print per-site applied/refused counters at exit

#define _DARWIN_C_SOURCE

#include "patch.h"

#include "hook.h"

#include "log.h"
#include "report.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PATCH_SITE_COUNT = 2 };

static const int g_ids[PATCH_SITE_COUNT] = {SITE_XCHG_STATE_1, SITE_XCHG_STATE_2};

typedef struct {
    int state;   // 0 untouched, 1 applied, -1 refused, -2 disabled
    int applied;
    int refused;
    void *target; // window start, valid while state == 1
} patch_runtime;

static patch_runtime g_sites[PATCH_SITE_COUNT];

static int g_patch_xchg = 1;
static int g_stats_enabled = 0;

static const char *state_name(int state) {
    switch (state) {
    case 1: return "applied";
    case -1: return "refused";
    case -2: return "disabled";
    default: return "off";
    }
}

static void refuse(int idx, const char *why, int code) {
    const site_desc *d = hoi4_shim_site(g_ids[idx]);
    const site_resolution *res = hoi4_shim_site_resolution(g_ids[idx]);
    hoi4_log(HOI4_LOG_WARN, "patch: %s: %s (0x%lx, %d), refusing", d->name, why,
             (unsigned long)(res ? res->vmaddr : 0), code);
    g_sites[idx].state = -1;
    g_sites[idx].refused++;
}

static void apply_site(int idx) {
    int id = g_ids[idx];
    const site_desc *d = hoi4_shim_site(id);
    const site_resolution *res = hoi4_shim_site_resolution(id);
    if (!hoi4_shim_site_is_resolved(id)) {
        // Not this build (or disabled): the resolver already logged why.
        g_sites[idx].state = -1;
        g_sites[idx].refused++;
        return;
    }
    int r = hoi4_shim_patch_text_byte(res->target, d->sig, d->window_len,
                                      d->patch_off, d->from_byte, d->to_byte);
    if (r != 0) {
        refuse(idx, "byte window mismatch or page not writable", r);
        return;
    }
    g_sites[idx].target = res->target;
    g_sites[idx].state = 1;
    g_sites[idx].applied++;
}

void hoi4_shim_patch_rollback_all(void) {
    for (int i = 0; i < PATCH_SITE_COUNT; i++) {
        patch_runtime *s = &g_sites[i];
        const site_desc *d = hoi4_shim_site(g_ids[i]);
        if (s->state != 1 || !s->target)
            continue;
        unsigned char window[32];
        if (d->window_len > sizeof window)
            continue;
        memcpy(window, d->sig, d->window_len);
        window[d->patch_off] = d->to_byte;
        int r = hoi4_shim_patch_text_byte(s->target, window, d->window_len,
                                         d->patch_off, d->to_byte, d->from_byte);
        if (r != 0) {
            hoi4_log(HOI4_LOG_ERROR, "patch: %s: rollback failed (%d)", d->name,
                     r);
            continue;
        }
        s->target = NULL;
        s->state = 0;
    }
}

int hoi4_shim_test_patch(void *target, const unsigned char *expect,
                         size_t expect_len, size_t patch_off,
                         unsigned char from, unsigned char to) {
    return hoi4_shim_patch_text_byte(target, expect, expect_len, patch_off, from,
                                     to);
}

__attribute__((constructor)) static void patch_init(void) {
    const char *e;
    if ((e = getenv("HOI4_SHIM_PATCH_XCHG")))
        g_patch_xchg = atoi(e) != 0;
    if ((e = getenv("HOI4_SHIM_PATCH_STATS")))
        g_stats_enabled = atoi(e) != 0;

    hoi4_shim_sites_init();

    if (!g_patch_xchg) {
        for (int i = 0; i < PATCH_SITE_COUNT; i++)
            g_sites[i].state = -2;
        return;
    }

    for (int i = 0; i < PATCH_SITE_COUNT; i++)
        apply_site(i);
}

__attribute__((destructor)) static void patch_fini(void) {
    if (!g_stats_enabled)
        return;
    fprintf(stderr, "[hoi4-shim] patch:");
    for (int i = 0; i < PATCH_SITE_COUNT; i++) {
        patch_runtime *s = &g_sites[i];
        fprintf(stderr, " %s=%s applied=%d refused=%d",
                hoi4_shim_site(g_ids[i])->name, state_name(s->state), s->applied,
                s->refused);
    }
    fprintf(stderr, "\n");
}

void hoi4_shim_report_patch(FILE *f) {
    fprintf(f, "patch:");
    for (int i = 0; i < PATCH_SITE_COUNT; i++) {
        patch_runtime *s = &g_sites[i];
        fprintf(f, " %s=%s/%d/%d", hoi4_shim_site(g_ids[i])->name,
                state_name(s->state), s->applied, s->refused);
    }
    fprintf(f, "\n");
}
