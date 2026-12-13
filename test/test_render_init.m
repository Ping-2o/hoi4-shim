// Constructor-path regression for the render layer.
//
// Loading shim.dylib with HOI4_SHIM_PATCH_RENDER=1 must not touch
// NSApplication from a constructor: AppKit may not have a run loop yet, and
// +[NSApplication initialize] inside the mimalloc zone recurses in malloc.
//
// This process links no AppKit and defines no NSApplication.  While the shim's
// constructors run, test_render_init_guard.dylib (inserted first) hooks
// objc_getClass and aborts on an NSApplication lookup.  The shim is expected to
// defer the sendEvent: swizzle to the first main-thread render frame, so the
// guard must not fire during load.

#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>

static int appkit_loaded(void) {
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *name = _dyld_get_image_name(i);
        if (name && strstr(name, "AppKit.framework"))
            return 1;
    }
    return 0;
}

int main(void) {
    if (appkit_loaded()) {
        fprintf(stderr, "render init test: AppKit is loaded in this process\n");
        return 1;
    }
    printf("render init test: PASS (no AppKit, NSApplication untouched)\n");
    return 0;
}
