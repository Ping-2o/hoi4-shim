// Test-only stand-in for TBB's thread pool.
//
// The shim classifies a pthread_create caller by dladdr() on the return
// address and checks whether the image path contains "libtbb".  This dylib is
// built as libtbb-fake.dylib, so threads spawned from here exercise the same
// promotion/cap path as real TBB workers without linking TBB.

#include <pthread.h>

int fake_tbb_spawn(pthread_t *tid, void *(*fn)(void *), void *arg) {
    return pthread_create(tid, NULL, fn, arg);
}
