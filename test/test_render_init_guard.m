// Guard inserted before shim.dylib by the test_render_init run.
//
// objc_setHook_getClass() is installed from a constructor, so it is active
// while the shim's own constructors run.  Any lookup of NSApplication during
// that window aborts: the render layer must defer it until AppKit is up.
// Non-NSApplication lookups are forwarded to the previous hook.

#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static objc_hook_getClass g_previous;

static BOOL guard_get_class(const char *name, Class *out_class) {
    if (name && strcmp(name, "NSApplication") == 0) {
        fprintf(stderr,
                "render init test: NSApplication was looked up during load\n");
        abort();
    }
    return g_previous ? g_previous(name, out_class) : NO;
}

__attribute__((constructor)) static void guard_init(void) {
    // The test runs on a current macOS; keep the source 10.13-compatible.
    if (__builtin_available(macOS 10.14.4, *))
        objc_setHook_getClass(guard_get_class, &g_previous);
}
