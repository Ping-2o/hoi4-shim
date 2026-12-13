// Peace-conference batching layer (see docs/peace-conference.md).
//
// Wraps CPeaceConference::vFunc_5 and the theatre rebuild bundle begin/end so
// the refcounted rebuild runs once per peace round instead of once per
// treaty/state flip.  Off by default until the replay test proves the deferral
// safe.

#ifndef HOI4_SHIM_PEACE_H
#define HOI4_SHIM_PEACE_H

#include <stdio.h>

// Append this layer's counters to the end-of-run summary.
void hoi4_shim_report_peace(FILE *f);

#endif // HOI4_SHIM_PEACE_H
