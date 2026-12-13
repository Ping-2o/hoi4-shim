// Hybrid P/E-core pinning for hoi4-shim.
//
// The main thread runs at QOS_CLASS_USER_INTERACTIVE and up to
// (P-core budget - 1) live TBB workers at QOS_CLASS_USER_INITIATED, so at most
// p_budget compute threads are biased onto the P cluster at any time.  A
// worker holds a slot only while it is alive; the slot is returned when the
// thread exits, so TBB's create/retire churn across game phases reuses the
// same budget instead of spending it once at startup.  Every other created
// thread (audio, network, Steam overlay, background I/O, engine background
// tasks, and TBB workers that find no free slot) runs at QOS_CLASS_UTILITY,
// which macOS prefers to schedule on the E cluster.
//
// See src/qos.c for the interposer, the slot pool and the counters.

#ifndef HOI4_SHIM_QOS_H
#define HOI4_SHIM_QOS_H

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

// Where a thread creation came from.  MAIN is not passed to pthread_create;
// it exists so the offline test can drive the same decision table.
typedef enum {
    HOI4_QOS_SOURCE_MAIN = 0,
    HOI4_QOS_SOURCE_TBB,
    HOI4_QOS_SOURCE_BACKGROUND
} hoi4_qos_source;

// Portable names for the three classes the shim assigns.  qos.c maps them to
// the real QOS_CLASS_* constants.
typedef enum {
    HOI4_QOS_CLASS_USER_INTERACTIVE = 0,
    HOI4_QOS_CLASS_USER_INITIATED,
    HOI4_QOS_CLASS_UTILITY
} hoi4_qos_class;

typedef struct {
    hoi4_qos_class qos_class;
    int promoted; // TBB worker that took a P slot
    int capped;   // TBB worker that found no free P slot (UTILITY)
} hoi4_qos_decision;

// Pure decision table, shared by the live wrapper and the offline test.
// `has_slot` says whether this TBB worker holds a P slot (ignored for the
// other sources).  The live path obtains it from the slot pool; a worker
// without a slot is capped and cannot promote later.
hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int has_slot);

// Per-layer run-summary section (last-run.txt / HOI4_SHIM_STATS).
void hoi4_shim_report_qos(FILE *f);

// Snapshot of the QoS counters, used by the offline test.
typedef struct {
    int p_budget;
    int main_qos; // raw QOS_CLASS_* value, or -1 when unavailable
    unsigned long long live_promoted;
    unsigned long long peak_promoted;
    unsigned long long promotions_total;
    unsigned long long capped_total;
    unsigned long long tbb_workers_created;
    unsigned long long background_demoted;
} hoi4_qos_counters;

// Offline test glue (exported from shim.dylib).
void hoi4_shim_test_qos_counters(hoi4_qos_counters *out);

#ifdef __cplusplus
}
#endif

#endif // HOI4_SHIM_QOS_H
