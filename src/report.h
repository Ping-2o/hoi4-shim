// End-of-run summary collected from every layer.
//
// At exit (destructor) the summary is written to
//   ~/Library/Application Support/hoi4-shim/last-run.txt
// and, when HOI4_SHIM_STATS=1, printed to stderr.
//
// The file is only written for a real game image (at least one site resolved)
// unless HOI4_SHIM_REPORT=1 forces it, so running the offline tests never
// touches the user's home directory.  HOI4_SHIM_REPORT=0 disables it entirely.
//
// Each layer implements its hoi4_shim_report_*() section next to its counters.

#ifndef HOI4_SHIM_REPORT_H
#define HOI4_SHIM_REPORT_H

#include <stdint.h>
#include <stdio.h>

// Monotonic nanoseconds; also used by the stat cache timing.
uint64_t hoi4_shim_now_ns(void);

// Per-layer sections, appended to `f` in the order report.c calls them.
void hoi4_shim_report_sites(FILE *f);
void hoi4_shim_report_stat(FILE *f);
void hoi4_shim_report_zlib(FILE *f);
void hoi4_shim_report_alloc(FILE *f);
void hoi4_shim_report_patch(FILE *f);
void hoi4_shim_report_peace(FILE *f);
void hoi4_shim_report_render(FILE *f);
void hoi4_shim_report_qos(FILE *f);

#endif // HOI4_SHIM_REPORT_H
