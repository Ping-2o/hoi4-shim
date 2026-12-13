// Offline test for the near-5 zlib hook machinery.
//
// The stubs in test_stubs.S pretend to be zlib entry points.  After the shim
// patches them, the same calls must execute zlib-ng and complete a real
// deflate -> inflate round trip.  The fake bodies return sentinels, so any
// call that was not redirected is caught.

#include "hook.h"
#include "render.h"

#include <stdio.h>
#include <string.h>
#include <zlib.h>

// test_stubs.S
int test_inflate_init2(z_stream *, int, const char *, int);
int test_inflate(z_stream *, int);
int test_inflate_end(z_stream *);
int test_deflate_init2(z_stream *, int, int, int, int, int, const char *, int);
int test_deflate(z_stream *, int);
int test_deflate_end(z_stream *);
unsigned long test_crc32(unsigned long, const unsigned char *, unsigned int);
unsigned long test_adler32(unsigned long, const unsigned char *, unsigned int);
int test_deflate_reset_keep(z_stream *);
int test_inflate_reset(z_stream *);
// render-hook target with a sentinel body (test_stubs.S)
int test_render_stub(void);

static int fake_calls[HZ_HOOK_COUNT];

// fake bodies: never supposed to run once the hooks are installed
int fake_inflate_init2(z_stream *s, int wb, const char *v, int ss) {
    (void)s; (void)wb; (void)v; (void)ss;
    fake_calls[HZ_INFLATE_INIT2]++;
    return -900;
}
int fake_inflate(z_stream *s, int f) {
    (void)s; (void)f;
    fake_calls[HZ_INFLATE]++;
    return -901;
}
int fake_inflate_end(z_stream *s) {
    (void)s;
    fake_calls[HZ_INFLATE_END]++;
    return -902;
}
int fake_deflate_init2(z_stream *s, int l, int m, int wb, int ml, int st,
                       const char *v, int ss) {
    (void)s; (void)l; (void)m; (void)wb; (void)ml; (void)st; (void)v; (void)ss;
    fake_calls[HZ_DEFLATE_INIT2]++;
    return -903;
}
int fake_deflate(z_stream *s, int f) {
    (void)s; (void)f;
    fake_calls[HZ_DEFLATE]++;
    return -904;
}
int fake_deflate_end(z_stream *s) {
    (void)s;
    fake_calls[HZ_DEFLATE_END]++;
    return -905;
}
unsigned long fake_crc32(unsigned long c, const unsigned char *b, unsigned int n) {
    (void)c; (void)b; (void)n;
    fake_calls[HZ_CRC32]++;
    return 0xDEADBEEFUL;
}
unsigned long fake_adler32(unsigned long a, const unsigned char *b, unsigned int n) {
    (void)a; (void)b; (void)n;
    fake_calls[HZ_ADLER32]++;
    return 0xFEEDFACEUL;
}
int fake_deflate_reset_keep(z_stream *s) {
    (void)s;
    fake_calls[HZ_DEFLATE_RESET_KEEP]++;
    return -906;
}
int fake_inflate_reset(z_stream *s) {
    (void)s;
    fake_calls[HZ_INFLATE_RESET]++;
    return -907;
}

static void *stub_for(int which) {
    switch (which) {
    case HZ_INFLATE_INIT2: return (void *)test_inflate_init2;
    case HZ_INFLATE: return (void *)test_inflate;
    case HZ_INFLATE_END: return (void *)test_inflate_end;
    case HZ_DEFLATE_INIT2: return (void *)test_deflate_init2;
    case HZ_DEFLATE: return (void *)test_deflate;
    case HZ_DEFLATE_END: return (void *)test_deflate_end;
    case HZ_CRC32: return (void *)test_crc32;
    case HZ_ADLER32: return (void *)test_adler32;
    case HZ_DEFLATE_RESET_KEEP: return (void *)test_deflate_reset_keep;
    case HZ_INFLATE_RESET: return (void *)test_inflate_reset;
    default: return NULL;
    }
}

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

int main(void) {
    static const unsigned char src[] =
        "hoi4-shim zlib hook test: the quick brown fox jumps over the lazy dog "
        "0123456789 abcdefghijklmnopqrstuvwxyz";
    const size_t srclen = sizeof src - 1;
    unsigned char comp1[4096], comp2[4096], out1[4096], out2[4096];

    // 1. A wrong signature must be rejected and leave the stub native.
    unsigned char bad[8] = {0};
    int r = hoi4_shim_test_hook(HZ_CRC32, (void *)test_crc32, bad, sizeof bad, 8);
    CHECK(r != 0);
    CHECK(test_crc32(0, (const unsigned char *)"x", 1) == 0xDEADBEEFUL);
    CHECK(fake_calls[HZ_CRC32] == 1);

    // 2. Install every hook using each stub's real 8-byte prologue.
    for (int i = 0; i < HZ_HOOK_COUNT; i++) {
        void *fn = stub_for(i);
        unsigned char prologue[8];
        memcpy(prologue, fn, sizeof prologue);
        r = hoi4_shim_test_hook(i, fn, prologue, sizeof prologue, 8);
        if (r != 0)
            fprintf(stderr, "hook %d install returned %d\n", i, r);
        CHECK(r == 0);
    }

    int snapshot[HZ_HOOK_COUNT];

    // 3. Untracked streams must reach the native function through the
    //    relocated trampoline (the fake bodies are the "native" code here).
    z_stream raw;
    memset(&raw, 0, sizeof raw);
    CHECK(test_inflate(&raw, 0) == -901);
    CHECK(test_inflate_end(&raw) == -902);
    CHECK(test_deflate(&raw, 0) == -904);
    CHECK(test_deflate_end(&raw) == -905);
    CHECK(test_deflate_reset_keep(&raw) == -906);
    CHECK(test_inflate_reset(&raw) == -907);

    memcpy(snapshot, fake_calls, sizeof snapshot);

    // 4. Stateless entry points go to zlib-ng and give standard results.
    CHECK(test_crc32(0, (const unsigned char *)"123456789", 9) == 0xCBF43926UL);
    CHECK(test_adler32(1, (const unsigned char *)"123456789", 9) == 0x091E01DEUL);

    // 4. deflate (then resetKeep on a fresh stream), all through zlib-ng.
    z_stream ds;
    memset(&ds, 0, sizeof ds);
    CHECK(test_deflate_init2(&ds, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY,
                             "1.2.3", 112) == Z_OK);
    ds.next_in = (unsigned char *)src;
    ds.avail_in = (unsigned int)srclen;
    ds.next_out = comp1;
    ds.avail_out = sizeof comp1;
    CHECK(test_deflate(&ds, Z_FINISH) == Z_STREAM_END);
    size_t clen1 = sizeof comp1 - ds.avail_out;
    CHECK(clen1 > 0);
    CHECK(test_deflate_end(&ds) == Z_OK);

    memset(&ds, 0, sizeof ds);
    CHECK(test_deflate_init2(&ds, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY,
                             "1.2.3", 112) == Z_OK);
    CHECK(test_deflate_reset_keep(&ds) == Z_OK);
    ds.next_in = (unsigned char *)src;
    ds.avail_in = (unsigned int)srclen;
    ds.next_out = comp2;
    ds.avail_out = sizeof comp2;
    CHECK(test_deflate(&ds, Z_FINISH) == Z_STREAM_END);
    size_t clen2 = sizeof comp2 - ds.avail_out;
    CHECK(clen2 > 0);
    CHECK(test_deflate_end(&ds) == Z_OK);

    // 5. inflate -> reset -> inflate the same self-contained stream again.
    z_stream is;
    memset(&is, 0, sizeof is);
    CHECK(test_inflate_init2(&is, -15, "1.2.3", 112) == Z_OK);
    is.next_in = comp1;
    is.avail_in = (unsigned int)clen1;
    is.next_out = out1;
    is.avail_out = sizeof out1;
    CHECK(test_inflate(&is, Z_FINISH) == Z_STREAM_END);
    CHECK(is.total_out == srclen);
    CHECK(memcmp(out1, src, srclen) == 0);
    CHECK(test_inflate_reset(&is) == Z_OK);
    is.next_in = comp1;
    is.avail_in = (unsigned int)clen1;
    is.next_out = out2;
    is.avail_out = sizeof out2;
    CHECK(test_inflate(&is, Z_FINISH) == Z_STREAM_END);
    CHECK(is.total_out == srclen);
    CHECK(memcmp(out2, src, srclen) == 0);
    CHECK(test_inflate_end(&is) == Z_OK);

    // comp2 came from a resetKeep stream; decode it in a fresh zlib-ng stream.
    memset(&is, 0, sizeof is);
    CHECK(test_inflate_init2(&is, -15, "1.2.3", 112) == Z_OK);
    is.next_in = comp2;
    is.avail_in = (unsigned int)clen2;
    is.next_out = out2;
    is.avail_out = sizeof out2;
    CHECK(test_inflate(&is, Z_FINISH) == Z_STREAM_END);
    CHECK(is.total_out == srclen);
    CHECK(memcmp(out2, src, srclen) == 0);
    CHECK(test_inflate_end(&is) == Z_OK);

    // 6. No fake body may have run after the hooks were installed.
    for (int i = 0; i < HZ_HOOK_COUNT; i++)
        CHECK(fake_calls[i] == snapshot[i]);

    // 7. Render hook: a synthetic CInGameIdler::Render target.  The draw path
    //    must run the relocated prologue and the body; the skip path (recent
    //    tick + just drew) must return early without entering the body.
    hoi4_shim_test_render_force(0);
    unsigned char rpro[8];
    memcpy(rpro, (void *)test_render_stub, sizeof rpro);
    r = hoi4_shim_test_hook(SITE_RENDER_FRAME, (void *)test_render_stub, rpro,
                            sizeof rpro, 8);
    CHECK(r == 0);
    hoi4_shim_test_render_bind();
    CHECK(test_render_stub() == 0x1234); // full rate: body runs
    hoi4_shim_test_render_force(1);
    CHECK(test_render_stub() == 0); // active cap, drew 0 ms ago: skipped
    hoi4_shim_test_render_force(2);
    CHECK(test_render_stub() == 0x1234); // input boost: body runs

    if (failures) {
        fprintf(stderr, "hook test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("hook test: PASS\n");
    return 0;
}
