// Peace-conference batching layer (see docs/peace-conference.md).
//
// Wraps CPeaceConference::vFunc_5 and the theatre rebuild bundle begin/end so
// the refcounted rebuild runs once per peace round instead of once per
// treaty/state flip.  Off by default until the replay test proves the deferral
// safe.

#ifndef HOI4_SHIM_PEACE_H
#define HOI4_SHIM_PEACE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Append this layer's counters to the end-of-run summary.
void hoi4_shim_report_peace(FILE *f);

// Offline test helper (exported): decode the theatre begin/end targets from
// the known caller anchor inside a mapped game text segment.
int hoi4_shim_test_peace_rel32(const unsigned char *text, size_t len,
                               uintptr_t text_vmaddr, uintptr_t *begin,
                               uintptr_t *end);

#endif // HOI4_SHIM_PEACE_H
