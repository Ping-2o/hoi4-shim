// Pure bookkeeping for the peace-conference batching scope.
//
// The game's theatre rebuild is refcounted: begin increments two counters,
// end decrements them and runs the rebuild only on the zero transition.  The
// shim holds one extra begin across a CPeaceConference::vFunc_5 call: the
// begin runs on the outermost entry, the matching end on every exit (normal
// return or unwinding), and the game's own inner begin/end pairs still run.
// Their zero transition cannot happen while our reference is held, so the
// rebuild runs once, at our end.
//
// This header is deliberately header-only and free of game/shim state so the
// unit test can drive every transition with stubs.

#ifndef HOI4_SHIM_PEACE_SCOPE_H
#define HOI4_SHIM_PEACE_SCOPE_H

typedef struct {
    unsigned batch;       // vFunc_5 nesting; 0 = outside any scope
    unsigned entry_depth; // shadow bundle depth before our held begin
    unsigned rounds;      // outermost vFunc_5 entries
    unsigned inner_ends;  // end calls seen while a scope is active
    unsigned suppressed;  // inner ends that did not reach depth zero
    unsigned rearmed;     // inner ends that consumed our held reference
} peace_scope;

enum {
    PEACE_END_OUTSIDE = 0,   // no scope active: the game's own end
    PEACE_END_SUPPRESSED = 1, // end while our reference was held
    PEACE_END_REARM = 2       // end reached zero: re-begin to keep the hold
};

static inline void peace_scope_init(peace_scope *s) {
    s->batch = 0;
    s->entry_depth = 0;
    s->rounds = 0;
    s->inner_ends = 0;
    s->suppressed = 0;
    s->rearmed = 0;
}

// Enter one vFunc_5 invocation.  Returns 1 for the outermost entry, the only
// one that must issue a begin.
static inline int peace_enter(peace_scope *s) {
    if (s->batch == 0) {
        s->entry_depth = 0;
        s->rounds++;
    }
    s->batch++;
    return s->batch == 1;
}

// Record the shadow depth seen just before the held begin.
static inline void peace_hold(peace_scope *s, unsigned depth) {
    s->entry_depth = depth;
}

// Leave one vFunc_5 invocation.  Returns 1 when the caller must issue the
// matching end (the outermost leave).
static inline int peace_leave(peace_scope *s) {
    if (s->batch == 0)
        return 0;
    return --s->batch == 0;
}

// An end call passed through the hook.  `new_depth` is the shadow depth after
// that end.  Returns PEACE_END_REARM when the end reached zero while our
// reference was held: the caller must begin again so its own end stays
// balanced (this only happens with an unbalanced inner pair).
static inline int peace_note_inner_end(peace_scope *s, unsigned new_depth) {
    if (s->batch == 0)
        return PEACE_END_OUTSIDE;
    s->inner_ends++;
    if (new_depth == 0) {
        s->rearmed++;
        return PEACE_END_REARM;
    }
    s->suppressed++;
    return PEACE_END_SUPPRESSED;
}

#endif // HOI4_SHIM_PEACE_SCOPE_H
