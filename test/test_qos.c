// Offline test for the QoS layer.
//
// Two halves:
//   * the pure classification/budget state machine, driven with injected
//     sources (main/tbb/background) and P budgets 1, 2, 4, 8;
//   * real pthreads created through the injected shim interposer, whose QoS
//     class is read back with pthread_get_qos_class_np.  A fake libtbb-named
//     dylib makes the TBB classification path observable without real TBB.
//
// The shim exports hoi4_shim_qos_decide and hoi4_shim_test_qos_counters, so
// this binary has no link-time dependency on shim.dylib.

#include "qos.h"

#include <dlfcn.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Resolved from shim.dylib at run time.
hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int p_budget,
                                      int tbb_index);
void hoi4_shim_test_qos_counters(int *p_budget, int *main_qos,
                                 unsigned long long *workers_promoted,
                                 unsigned long long *workers_capped,
                                 unsigned long long *background_demoted,
                                 unsigned long long *tbb_workers);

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
    static const int budgets[] = {1, 2, 4, 8};
    for (size_t b = 0; b < sizeof budgets / sizeof budgets[0]; b++) {
        int budget = budgets[b];
        int promoted = 0, capped = 0;

        hoi4_qos_decision m =
            hoi4_shim_qos_decide(HOI4_QOS_SOURCE_MAIN, budget, -1);
        CHECK(m.qos_class == HOI4_QOS_CLASS_USER_INTERACTIVE);
        CHECK(!m.promoted && !m.capped);

        // budget - 1 workers fit; every later worker is capped.
        for (int i = 0; i < budget + 3; i++) {
            hoi4_qos_decision d =
                hoi4_shim_qos_decide(HOI4_QOS_SOURCE_TBB, budget, i);
            if (i < budget - 1) {
                CHECK(d.qos_class == HOI4_QOS_CLASS_USER_INITIATED);
                CHECK(d.promoted && !d.capped);
                promoted++;
            } else {
                CHECK(d.qos_class == HOI4_QOS_CLASS_UTILITY);
                CHECK(!d.promoted && d.capped);
                capped++;
            }
        }
        CHECK(1 + promoted == budget);
        CHECK(capped == 4); // (budget + 3) - (budget - 1)

        hoi4_qos_decision bg =
            hoi4_shim_qos_decide(HOI4_QOS_SOURCE_BACKGROUND, budget, 0);
        CHECK(bg.qos_class == HOI4_QOS_CLASS_UTILITY);
        CHECK(!bg.promoted && !bg.capped);
    }
}

// ---------------------------------------------------------------------------
// live threads
// ---------------------------------------------------------------------------

typedef struct {
    int qos;
    int rc;
} thread_result;

static void *record_qos(void *p) {
    thread_result *r = p;
    qos_class_t qc = 0;
    int rel = 0;
    r->rc = pthread_get_qos_class_np(pthread_self(), &qc, &rel);
    r->qos = (int)qc;
    return NULL;
}

static thread_result spawn_plain(void) {
    thread_result r = {-1, -1};
    pthread_t t;
    if (pthread_create(&t, NULL, record_qos, &r) == 0)
        pthread_join(t, NULL);
    return r;
}

typedef int (*spawn_fn)(pthread_t *, void *(*)(void *), void *);

static thread_result spawn_tbb(spawn_fn spawn) {
    thread_result r = {-1, -1};
    pthread_t t;
    if (spawn(&t, record_qos, &r) == 0)
        pthread_join(t, NULL);
    return r;
}

static void test_live(const char *tbb_path, int expected_budget) {
    int budget = -1, main_qos = 0;
    unsigned long long promoted = 0, capped = 0, bg = 0, tbb_workers = 0;
    hoi4_shim_test_qos_counters(&budget, &main_qos, &promoted, &capped, &bg,
                                &tbb_workers);

    const char *e = getenv("HOI4_SHIM_QOS");
    int disabled = e && atoi(e) == 0;

    qos_class_t main_class = 0;
    int rel = 0;
    int main_rc = pthread_get_qos_class_np(pthread_self(), &main_class, &rel);

    fprintf(stderr,
            "live: disabled=%d budget=%d main_qos=0x%x (read 0x%x rc=%d) "
            "promoted=%llu capped=%llu bg=%llu tbb=%llu\n",
            disabled, budget, main_qos, (unsigned)main_class, main_rc, promoted,
            capped, bg, tbb_workers);

    if (expected_budget > 0)
        CHECK(budget == expected_budget);

    if (disabled) {
        CHECK(main_qos == -1);
        CHECK(promoted == 0 && capped == 0 && bg == 0 && tbb_workers == 0);
        // Threads are passed through untouched: no QoS promotion happens.
        thread_result plain = spawn_plain();
        CHECK(plain.qos != QOS_CLASS_USER_INTERACTIVE);
        return;
    }

    CHECK(main_qos == QOS_CLASS_USER_INTERACTIVE);
    if (main_rc == 0)
        CHECK((int)main_class == QOS_CLASS_USER_INTERACTIVE);

    // A thread created from this non-TBB image is background -> UTILITY.
    thread_result plain = spawn_plain();
    CHECK(plain.rc == 0);
    CHECK(plain.qos == QOS_CLASS_UTILITY);

    // TBB-named caller: budget - 1 promoted, the next two capped.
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

    int n = (budget - 1) + 2;
    for (int i = 0; i < n; i++) {
        thread_result r = spawn_tbb(spawn);
        CHECK(r.rc == 0);
        if (i < budget - 1)
            CHECK(r.qos == QOS_CLASS_USER_INITIATED);
        else
            CHECK(r.qos == QOS_CLASS_UTILITY);
    }
    dlclose(h);

    hoi4_shim_test_qos_counters(&budget, &main_qos, &promoted, &capped, &bg,
                                &tbb_workers);
    CHECK(tbb_workers == (unsigned long long)n);
    CHECK(promoted == (unsigned long long)(budget - 1));
    CHECK(capped == 2u);
    CHECK(bg >= 1u);
    CHECK(1 + promoted == (unsigned long long)budget);

    fprintf(stderr,
            "live: after tbb budget=%d promoted=%llu capped=%llu bg=%llu "
            "tbb=%llu (1+promoted=%llu)\n",
            budget, promoted, capped, bg, tbb_workers, 1 + promoted);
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
