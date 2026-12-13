// Offline test for the QoS layer.
//
// Two halves:
//   * the pure classification state machine;
//   * real pthreads created through the injected shim interposer, whose QoS
//     class is read back with pthread_get_qos_class_np.  A fake libtbb-named
//     dylib makes the TBB classification path observable without real TBB.
//
// The live half exercises the slot pool: TBB churn (a wave of workers exits
// and a later wave must still be promoted), concurrent oversubscription (only
// p_budget - 1 live workers are promoted, the rest are capped) and the
// HOI4_SHIM_QOS=0 pass-through.
//
// The shim exports hoi4_shim_qos_decide and hoi4_shim_test_qos_counters, so
// this binary has no link-time dependency on shim.dylib.

#include "qos.h"

#include <dlfcn.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Resolved from shim.dylib at run time.
hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int has_slot);
void hoi4_shim_test_qos_counters(hoi4_qos_counters *out);

static int failures;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                        \
        }                                                                      \
    } while (0)

// ---------------------------------------------------------------------------
// pure state machine
// ---------------------------------------------------------------------------

static void test_state_machine(void) {
    hoi4_qos_decision m = hoi4_shim_qos_decide(HOI4_QOS_SOURCE_MAIN, 0);
    CHECK(m.qos_class == HOI4_QOS_CLASS_USER_INTERACTIVE);
    CHECK(!m.promoted && !m.capped);

    hoi4_qos_decision p = hoi4_shim_qos_decide(HOI4_QOS_SOURCE_TBB, 1);
    CHECK(p.qos_class == HOI4_QOS_CLASS_USER_INITIATED);
    CHECK(p.promoted && !p.capped);

    hoi4_qos_decision c = hoi4_shim_qos_decide(HOI4_QOS_SOURCE_TBB, 0);
    CHECK(c.qos_class == HOI4_QOS_CLASS_UTILITY);
    CHECK(!c.promoted && c.capped);

    hoi4_qos_decision bg =
        hoi4_shim_qos_decide(HOI4_QOS_SOURCE_BACKGROUND, 0);
    CHECK(bg.qos_class == HOI4_QOS_CLASS_UTILITY);
    CHECK(!bg.promoted && !bg.capped);
}

// ---------------------------------------------------------------------------
// live threads
// ---------------------------------------------------------------------------

typedef struct {
    int qos;
    int rc;
    _Atomic int *started; // optional: incremented after the QoS read
    _Atomic int *release; // optional: spin here until set
} thread_result;

static void *record_qos(void *p) {
    thread_result *r = p;
    qos_class_t qc = 0;
    int rel = 0;
    r->rc = pthread_get_qos_class_np(pthread_self(), &qc, &rel);
    r->qos = (int)qc;
    if (r->started)
        atomic_fetch_add(r->started, 1);
    if (r->release)
        while (!atomic_load(r->release))
            sched_yield();
    return NULL;
}

static hoi4_qos_counters snapshot(void) {
    hoi4_qos_counters c;
    memset(&c, 0, sizeof c);
    hoi4_shim_test_qos_counters(&c);
    return c;
}

static thread_result spawn_plain(void) {
    thread_result r = {-1, -1, NULL, NULL};
    pthread_t t;
    if (pthread_create(&t, NULL, record_qos, &r) == 0)
        pthread_join(t, NULL);
    return r;
}

typedef int (*spawn_fn)(pthread_t *, void *(*)(void *), void *);

static int spawn_tbb(spawn_fn spawn, pthread_t *t, thread_result *r) {
    r->qos = -1;
    r->rc = -1;
    return spawn(t, record_qos, r);
}

// Wave 1: three TBB workers are promoted, then exit.  Wave 2: three more must
// be promoted too - the slots are live, not a one-shot startup budget.
static void test_churn(spawn_fn spawn, int budget) {
    enum { wave = 3 };
    if (budget - 1 < wave) {
        fprintf(stderr, "churn: skipped (budget %d < %d)\n", budget, wave + 1);
        return;
    }

    hoi4_qos_counters before = snapshot();
    for (int w = 0; w < 2; w++) {
        pthread_t t[wave];
        thread_result r[wave] = {{0}};
        for (int i = 0; i < wave; i++)
            CHECK(spawn_tbb(spawn, &t[i], &r[i]) == 0);
        for (int i = 0; i < wave; i++) {
            pthread_join(t[i], NULL);
            CHECK(r[i].rc == 0);
            CHECK(r[i].qos == QOS_CLASS_USER_INITIATED);
        }
        hoi4_qos_counters mid = snapshot();
        CHECK(mid.live_promoted == 0);
    }

    hoi4_qos_counters after = snapshot();
    CHECK(after.promotions_total - before.promotions_total == 2 * wave);
    CHECK(after.capped_total == before.capped_total);
    CHECK(after.live_promoted == 0);
    CHECK(after.peak_promoted <= (unsigned long long)(budget - 1));
    fprintf(stderr,
            "churn: promotions=%llu capped=%llu live=%llu peak=%llu\n",
            after.promotions_total - before.promotions_total,
            after.capped_total - before.capped_total, after.live_promoted,
            after.peak_promoted);
}

// Hold every worker alive at the same time: exactly p_budget - 1 get a slot,
// the extra two are capped to UTILITY.
static void test_oversubscription(spawn_fn spawn, int budget) {
    int promoted_target = budget > 1 ? budget - 1 : 0;
    int n = promoted_target + 2;

    pthread_t *t = calloc((size_t)n, sizeof *t);
    thread_result *r = calloc((size_t)n, sizeof *r);
    if (!t || !r) {
        free(t);
        free(r);
        CHECK(!"calloc");
        return;
    }

    _Atomic int started = 0;
    _Atomic int release = 0;
    int created = 0;
    for (int i = 0; i < n; i++) {
        r[i].started = &started;
        r[i].release = &release;
        if (spawn_tbb(spawn, &t[i], &r[i]) != 0)
            break;
        created++;
    }

    // Every created worker holds its slot before we let any of them exit.
    while (atomic_load(&started) < created)
        sched_yield();
    atomic_store(&release, 1);

    int promoted = 0, capped = 0;
    for (int i = 0; i < created; i++) {
        pthread_join(t[i], NULL);
        CHECK(r[i].rc == 0);
        if (r[i].qos == QOS_CLASS_USER_INITIATED)
            promoted++;
        else if (r[i].qos == QOS_CLASS_UTILITY)
            capped++;
    }

    CHECK(created == n);
    CHECK(promoted == promoted_target);
    CHECK(capped == 2);

    hoi4_qos_counters after = snapshot();
    CHECK(after.live_promoted == 0);
    CHECK(after.peak_promoted <= (unsigned long long)(budget - 1));
    fprintf(stderr, "oversub: created=%d promoted=%d capped=%d\n", created,
            promoted, capped);

    free(t);
    free(r);
}

static void test_live(const char *tbb_path, int expected_budget) {
    hoi4_qos_counters c = snapshot();

    const char *e = getenv("HOI4_SHIM_QOS");
    int disabled = e && atoi(e) == 0;

    qos_class_t main_class = 0;
    int rel = 0;
    int main_rc = pthread_get_qos_class_np(pthread_self(), &main_class, &rel);

    fprintf(stderr,
            "live: disabled=%d budget=%d main_qos=0x%x (read 0x%x rc=%d) "
            "live=%llu peak=%llu promotions=%llu capped=%llu tbb=%llu bg=%llu\n",
            disabled, c.p_budget, c.main_qos, (unsigned)main_class, main_rc,
            c.live_promoted, c.peak_promoted, c.promotions_total, c.capped_total,
            c.tbb_workers_created, c.background_demoted);

    if (expected_budget > 0)
        CHECK(c.p_budget == expected_budget);

    if (disabled) {
        CHECK(c.main_qos == -1);
        CHECK(c.live_promoted == 0 && c.peak_promoted == 0 &&
              c.promotions_total == 0 && c.capped_total == 0 &&
              c.tbb_workers_created == 0 && c.background_demoted == 0);
        // Threads are passed through untouched: no QoS promotion happens.
        thread_result plain = spawn_plain();
        CHECK(plain.qos != QOS_CLASS_USER_INTERACTIVE);
        return;
    }

    CHECK(c.main_qos == QOS_CLASS_USER_INTERACTIVE);
    if (main_rc == 0)
        CHECK((int)main_class == QOS_CLASS_USER_INTERACTIVE);

    // A thread created from this non-TBB image is background -> UTILITY.
    hoi4_qos_counters before_bg = snapshot();
    thread_result plain = spawn_plain();
    CHECK(plain.rc == 0);
    CHECK(plain.qos == QOS_CLASS_UTILITY);
    CHECK(snapshot().background_demoted > before_bg.background_demoted);

    void *h = dlopen(tbb_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "FAIL dlopen(%s): %s\n", tbb_path, dlerror());
        failures++;
        return;
    }
    spawn_fn spawn = (spawn_fn)dlsym(h, "fake_tbb_spawn");
    if (!spawn) {
        fprintf(stderr, "FAIL dlsym(fake_tbb_spawn)\n");
        failures++;
        dlclose(h);
        return;
    }

    test_churn(spawn, c.p_budget);
    test_oversubscription(spawn, c.p_budget);
    dlclose(h);

    hoi4_qos_counters after = snapshot();
    CHECK(after.live_promoted == 0);
    CHECK(after.peak_promoted <=
          (unsigned long long)(c.p_budget > 1 ? c.p_budget - 1 : 0));
    fprintf(stderr,
            "live: after tbb budget=%d live=%llu peak=%llu promotions=%llu "
            "capped=%llu tbb=%llu bg=%llu\n",
            after.p_budget, after.live_promoted, after.peak_promoted,
            after.promotions_total, after.capped_total,
            after.tbb_workers_created, after.background_demoted);
}

int main(int argc, char **argv) {
    test_state_machine();

    const char *tbb_path = argc > 1 ? argv[1] : "./libtbb-fake.dylib";
    int expected_budget = argc > 2 ? atoi(argv[2]) : -1;
    test_live(tbb_path, expected_budget);

    if (failures) {
        fprintf(stderr, "qos: %d failure(s)\n", failures);
        return 1;
    }
    fprintf(stderr, "qos: ok\n");
    return 0;
}
