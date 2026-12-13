// Hybrid P/E-core pinning for hoi4-shim.
//
// The main thread runs at QOS_CLASS_USER_INTERACTIVE and the first
// (P-core budget - 1) TBB workers at QOS_CLASS_USER_INITIATED, so exactly
// p_budget compute threads are biased onto the P cluster.  Every other
// created thread (audio, network, Steam overlay, background I/O, engine
// background tasks, and TBB workers beyond the budget) runs at
// QOS_CLASS_UTILITY, which macOS prefers to schedule on the E cluster.
//
// See src/qos.c for the interposer and the counters.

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
    int promoted; // TBB worker inside the P budget
    int capped;   // TBB worker beyond the P budget (demoted to UTILITY)
} hoi4_qos_decision;

// Pure decision table, shared by the live interposer and the offline test.
// `tbb_index` is the worker's ordinal among TBB threads (ignored for the
// other sources).  A budget below 1 is treated as 1.
hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int p_budget,
                                      int tbb_index);

// Per-layer run-summary section (last-run.txt / HOI4_SHIM_STATS).
void hoi4_shim_report_qos(FILE *f);

// Offline test glue (exported from shim.dylib).  Any pointer may be NULL.
// `main_qos` is the raw QOS_CLASS_* value or -1 when unavailable; `tbb_workers`
// is the number of TBB threads classified so far.
void hoi4_shim_test_qos_counters(int *p_budget, int *main_qos,
                                 unsigned long long *workers_promoted,
                                 unsigned long long *workers_capped,
                                 unsigned long long *background_demoted,
                                 unsigned long long *tbb_workers);

#ifdef __cplusplus
}
#endif

#endif // HOI4_SHIM_QOS_H
