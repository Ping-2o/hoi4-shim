// Offline ObjC test for the method swizzle used to detect input:
// -[NSApplication sendEvent:] is swapped with method_exchangeImplementations
// and the replacement must run once while still reaching the original.
//
// A dummy root class stands in for NSApplication; the generic swizzle helpers
// come from shim.dylib at run time (no link-time dependency).

#include "render.h"

#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static int original_calls;
static int replacement_calls;
static int (*saved_original)(id, SEL, int);

// A root class gets +initialize from the runtime; give it an empty one.
static void dummy_initialize(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
}

static int dummy_sendEvent(id self, SEL _cmd, int value) {
    (void)self;
    (void)_cmd;
    original_calls++;
    return value + 1;
}

static int dummy_replacement(id self, SEL _cmd, int value) {
    replacement_calls++;
    return saved_original ? saved_original(self, _cmd, value) : -1;
}

typedef int (*send_fn)(id, SEL, int);

int main(void) {
    Class dummy = objc_allocateClassPair(Nil, "Hoi4SwizzleDummy", 0);
    CHECK(dummy != Nil);
    SEL sel = sel_registerName("sendEvent:");
    CHECK(class_addMethod(dummy, sel, (IMP)dummy_sendEvent, "i@:i"));
    CHECK(class_addMethod(object_getClass(dummy), sel_registerName("initialize"),
                          (IMP)dummy_initialize, "v@:"));
    objc_registerClassPair(dummy);

    id obj = class_createInstance(dummy, 0);
    CHECK(obj != nil);
    send_fn send = (send_fn)objc_msgSend;

    CHECK(send(obj, sel, 41) == 42);
    CHECK(original_calls == 1);
    CHECK(replacement_calls == 0);

    int r = hoi4_shim_swizzle_exchange(dummy, "sendEvent:",
                                      (void *)dummy_replacement,
                                      (void **)&saved_original);
    CHECK(r == 0);
    CHECK(send(obj, sel, 10) == 11);
    CHECK(replacement_calls == 1);
    CHECK(original_calls == 2); // the replacement still called the original

    // A second exchange without restore is refused.
    CHECK(hoi4_shim_swizzle_exchange(dummy, "sendEvent:",
                                     (void *)dummy_replacement, NULL) == -3);

    CHECK(hoi4_shim_swizzle_restore(dummy, "sendEvent:") == 0);
    CHECK(send(obj, sel, 5) == 6);
    CHECK(original_calls == 3);
    CHECK(replacement_calls == 1);

    if (failures) {
        fprintf(stderr, "swizzle test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("swizzle test: PASS\n");
    return 0;
}
