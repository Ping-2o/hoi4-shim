ARCH    ?= x86_64
CC      := clang
CFLAGS  := -O2 -fPIC -Wall -Wextra -Wno-unused-parameter -mmacosx-version-min=10.13
LDFLAGS := -dynamiclib
GAME    ?= /Applications/hoi4.app

ZNG_VER   := 2.2.2
ZNG_DIR   := third_party/zlib-ng
ZNG_BUILD := third_party/zlib-ng-build
ZNG_LIB   := $(ZNG_BUILD)/libz.a
ZNG_INC   := -I$(ZNG_BUILD) -I$(ZNG_DIR)

# mimalloc 2.x, static, x86_64, malloc-zone override (MI_OSX_ZONE=1).
# MI_OSX_INTERPOSE stays off: the shim installs the zone itself and wraps its
# entry points so foreign pointers are forwarded to their owning zone.
MIM_VER   := 2.1.9
MIM_DIR   := third_party/mimalloc
MIM_BUILD := third_party/mimalloc-build
MIM_LIB   := $(MIM_BUILD)/libmimalloc.a
MIM_INC   := -I$(MIM_DIR)/include

OBJ       := build
DIST      := dist
APP       := $(DIST)/HOI4 Shim.app
DOCTOR    := hoi4-shim-doctor

SETTINGS      := $(DIST)/HOI4 Shim Settings.app
SETTINGS_BIN  := $(SETTINGS)/Contents/MacOS/HOI4 Shim Settings
SETTINGS_TEST := $(OBJ)/test_settings_config
SETTINGS_FLAGS := -fobjc-arc -O2 -Wall -Wextra -Wno-unused-parameter -mmacosx-version-min=10.13

.PHONY: all test dist doctor clean fmt zlib-ng mimalloc settings test_settings

all: shim.dylib $(DOCTOR) test_prog test_hook test_alloc test_patch test_sites test_peace test_render test_swizzle test_render_init test_render_init_guard.dylib test_qos libtbb-fake.dylib

# Fetch zlib-ng only if it is not already vendored under third_party/.
$(ZNG_DIR)/CMakeLists.txt:
	@mkdir -p third_party
	curl -sL -o third_party/zlib-ng.tar.gz \
	  https://github.com/zlib-ng/zlib-ng/archive/refs/tags/$(ZNG_VER).tar.gz
	tar xzf third_party/zlib-ng.tar.gz -C third_party
	mv third_party/zlib-ng-$(ZNG_VER) $(ZNG_DIR)
	rm -f third_party/zlib-ng.tar.gz

$(ZNG_LIB): $(ZNG_DIR)/CMakeLists.txt
	cmake -S $(ZNG_DIR) -B $(ZNG_BUILD) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_OSX_ARCHITECTURES=$(ARCH) \
	  -DCMAKE_OSX_DEPLOYMENT_TARGET=10.13 \
	  -DZLIB_COMPAT=ON \
	  -DBUILD_SHARED_LIBS=OFF \
	  -DZLIB_ENABLE_TESTS=OFF \
	  -DZLIBNG_ENABLE_TESTS=OFF \
	  -DWITH_GTEST=OFF \
	  -DWITH_FUZZERS=OFF \
	  -DWITH_BENCHMARKS=OFF
	cmake --build $(ZNG_BUILD) -j

zlib-ng: $(ZNG_LIB)

# Fetch mimalloc only if it is not already vendored under third_party/.
$(MIM_DIR)/CMakeLists.txt:
	@mkdir -p third_party
	curl -sL -o third_party/mimalloc.tar.gz \
	  https://github.com/microsoft/mimalloc/archive/refs/tags/v$(MIM_VER).tar.gz
	tar xzf third_party/mimalloc.tar.gz -C third_party
	mv third_party/mimalloc-$(MIM_VER) $(MIM_DIR)
	rm -f third_party/mimalloc.tar.gz
	patch -p1 -d $(MIM_DIR) < third_party/mimalloc-hoi4-shim.patch

$(MIM_LIB): $(MIM_DIR)/CMakeLists.txt
	cmake -S $(MIM_DIR) -B $(MIM_BUILD) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_OSX_ARCHITECTURES=$(ARCH) \
	  -DCMAKE_OSX_DEPLOYMENT_TARGET=10.13 \
	  -DMI_BUILD_SHARED=OFF \
	  -DMI_BUILD_STATIC=ON \
	  -DMI_BUILD_OBJECT=OFF \
	  -DMI_BUILD_TESTS=OFF \
	  -DMI_OVERRIDE=ON \
	  -DMI_OSX_ZONE=ON \
	  -DMI_OSX_INTERPOSE=OFF \
	  -DMI_USE_CXX=OFF \
	  -DMI_OPT_ARCH=OFF
	cmake --build $(MIM_BUILD) -j

mimalloc: $(MIM_LIB)

$(OBJ):
	mkdir -p $(OBJ)

$(OBJ)/shim.o: src/shim.c src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/hook.o: src/hook.c src/hook.h src/sites.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) $(ZNG_INC) -c -o $@ $<

$(OBJ)/sites.o: src/sites.c src/sites.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/alloc.o: src/alloc.c $(MIM_DIR)/include/mimalloc.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) $(MIM_INC) -c -o $@ $<

$(OBJ)/patch.o: src/patch.c src/patch.h src/hook.h src/sites.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

# -fexceptions so the cleanup attribute around Apply runs while a game
# exception unwinds through the thunk.
$(OBJ)/peace.o: src/peace.c src/peace.h src/peace_scope.h src/hook.h src/sites.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -fexceptions -c -o $@ $<

$(OBJ)/render.o: src/render.c src/render.h src/hook.h src/sites.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/log.o: src/log.c src/log.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/report.o: src/report.c src/report.h src/sites.h src/version.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/qos.o: src/qos.c src/qos.h src/log.h src/report.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -c -o $@ $<

$(OBJ)/doctor.o: tools/doctor.c src/sites.h | $(OBJ)
	$(CC) -arch $(ARCH) $(CFLAGS) -Isrc -c -o $@ $<

shim.dylib: $(OBJ)/shim.o $(OBJ)/hook.o $(OBJ)/sites.o $(OBJ)/alloc.o $(OBJ)/patch.o $(OBJ)/peace.o $(OBJ)/render.o $(OBJ)/log.o $(OBJ)/report.o $(OBJ)/qos.o $(ZNG_LIB) $(MIM_LIB) src/exports.txt
	$(CC) -arch $(ARCH) $(LDFLAGS) -mmacosx-version-min=10.13 \
	  -Wl,-exported_symbols_list,src/exports.txt \
	  -o $@ $(OBJ)/shim.o $(OBJ)/hook.o $(OBJ)/sites.o $(OBJ)/alloc.o $(OBJ)/patch.o $(OBJ)/peace.o $(OBJ)/render.o $(OBJ)/log.o $(OBJ)/report.o $(OBJ)/qos.o $(ZNG_LIB) $(MIM_LIB) -lobjc

# Offline support tool: links only the site table, the masked matcher and the
# logger (no zlib-ng/mimalloc, no runtime hooks).
$(DOCTOR): $(OBJ)/doctor.o $(OBJ)/sites.o $(OBJ)/log.o
	$(CC) -arch $(ARCH) -mmacosx-version-min=10.13 -o $@ $(OBJ)/doctor.o $(OBJ)/sites.o $(OBJ)/log.o

doctor: $(DOCTOR)
	./$(DOCTOR) --game "$(GAME)"

# --- settings app -----------------------------------------------------------
# Native AppKit app for the launcher config.  It runs on the user's Mac, not
# inside Rosetta, so it is built for the host architecture (no -arch flag).
# The bundle path contains spaces, so this is a phony recipe rather than a
# file target (make splits spaces in target names).
settings:
	mkdir -p "$(SETTINGS)/Contents/MacOS" "$(SETTINGS)/Contents/Resources"
	$(CC) $(SETTINGS_FLAGS) -Itools/settings -framework Cocoa \
	  -o "$(SETTINGS_BIN)" tools/settings/main.m tools/settings/HOI4Config.m
	cp tools/settings/Info.plist "$(SETTINGS)/Contents/Info.plist"
	cp packaging/config "$(SETTINGS)/Contents/Resources/config.template"

$(SETTINGS_TEST): tools/settings/test_config.m tools/settings/HOI4Config.m \
                  tools/settings/HOI4Config.h packaging/config | $(OBJ)
	$(CC) $(SETTINGS_FLAGS) -Itools/settings -framework Foundation \
	  -o $@ tools/settings/test_config.m tools/settings/HOI4Config.m

test_settings: $(SETTINGS_TEST)
	./$(SETTINGS_TEST)

test_prog: test/test_prog.c
	$(CC) -arch $(ARCH) -O1 -Wall -o $@ $<

test_alloc: test/test_alloc.c
	$(CC) -arch $(ARCH) -O1 -Wall -o $@ $<

# The test binary has no link-time dependency on the shim: the exported test
# entry point is resolved from DYLD_INSERT_LIBRARIES at run time.
test_hook: test/test_hook.c test/test_stubs.S src/hook.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc $(ZNG_INC) \
	  -o $@ test/test_hook.c test/test_stubs.S -Wl,-undefined,dynamic_lookup

# Same runtime resolution as test_hook: hoi4_shim_test_patch lives in the shim.
test_patch: test/test_patch.c test/test_patch_stubs.S src/patch.h src/hook.h src/sites.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_patch.c test/test_patch_stubs.S -Wl,-undefined,dynamic_lookup

# Same runtime resolution as test_hook: hoi4_shim_scan_masked and
# hoi4_shim_parse_sites_ini live in the shim.
test_sites: test/test_sites.c src/sites.h src/peace.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_sites.c -Wl,-undefined,dynamic_lookup

# Peace bookkeeping is header-only; the patch-byte check resolves
# hoi4_shim_patch_text_seq from the injected shim at run time.
test_peace: test/test_peace.c test/test_peace_stubs.S src/peace_scope.h src/hook.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_peace.c test/test_peace_stubs.S -Wl,-undefined,dynamic_lookup

# Limiter logic with a fake clock; resolved from the shim at run time.
test_render: test/test_render.c src/render.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_render.c -Wl,-undefined,dynamic_lookup

# ObjC runtime swizzle of a dummy class; helpers resolved from the shim.
test_swizzle: test/test_swizzle.m src/render.h
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_swizzle.m -lobjc -Wl,-undefined,dynamic_lookup

# Constructor-path regression: no AppKit, render layer enabled at load.
test_render_init: test/test_render_init.m
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_render_init.m -lobjc

# Inserted before shim.dylib: hooks objc_getClass so a constructor-time
# NSApplication lookup aborts.
test_render_init_guard.dylib: test/test_render_init_guard.m
	$(CC) -arch $(ARCH) -O1 -Wall -dynamiclib -mmacosx-version-min=10.13 \
	  -o $@ test/test_render_init_guard.m -lobjc

# QoS classification/budget state machine (pure, resolved from the shim) plus
# real pthreads created through the injected interposer.
test_qos: test/test_qos.c src/qos.h libtbb-fake.dylib
	$(CC) -arch $(ARCH) -O1 -Wall -Isrc \
	  -o $@ test/test_qos.c -Wl,-undefined,dynamic_lookup

# A dylib whose image path contains "libtbb", so dladdr classifies threads it
# creates as TBB workers without the real TBB library.
libtbb-fake.dylib: test/libtbb_fake.c
	$(CC) -arch $(ARCH) -O1 -Wall -fno-optimize-sibling-calls -dynamiclib \
	  -mmacosx-version-min=10.13 \
	  -install_name @rpath/libtbb-fake.dylib -o $@ test/libtbb_fake.c

testfile:
	@echo hello > $@

test: all testfile test_settings
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_STATS=1 HOI4_SHIM_CACHE_ANY=1 ./test_prog testfile
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_prog --negcache
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_ZLIB_STATS=1 HOI4_SHIM_PATCH_RENDER=1 ./test_hook
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_MIMALLOC_STATS=1 ./test_alloc
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_patch
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_sites
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_peace
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_PATCH_RENDER=0 ./test_render
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_swizzle
	DYLD_INSERT_LIBRARIES=$(PWD)/test_render_init_guard.dylib:$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_PATCH_RENDER=1 ./test_render_init
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 ./test_qos ./libtbb-fake.dylib
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_P_CORES=4 ./test_qos ./libtbb-fake.dylib 4
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_P_CORES=2 ./test_qos ./libtbb-fake.dylib 2
	DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib HOI4_SHIM_LOG=0 HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=0 HOI4_SHIM_QOS=0 ./test_qos ./libtbb-fake.dylib
	@tmp=$$(mktemp -d); \
	HOME=$$tmp HOI4_SHIM_SITES_INI=/dev/null HOI4_SHIM_REPORT=1 HOI4_SHIM_STATS=1 \
	  HOI4_SHIM_LOG_LEVEL=debug \
	  DYLD_INSERT_LIBRARIES=$(PWD)/shim.dylib ./test_prog testfile >/dev/null 2>&1; \
	if test -s "$$tmp/Library/Logs/hoi4-shim.log" && \
	   test -s "$$tmp/Library/Application Support/hoi4-shim/last-run.txt"; then \
	  echo "log/report test: PASS"; rm -rf "$$tmp"; \
	else \
	  echo "log/report test: FAIL"; rm -rf "$$tmp"; exit 1; \
	fi

# End-user package: the launcher app, installer scripts and the doctor.
dist: shim.dylib $(DOCTOR)
	rm -rf $(DIST)
	mkdir -p "$(APP)/Contents/MacOS"
	cp packaging/Info.plist "$(APP)/Contents/Info.plist"
	cp packaging/launcher.sh "$(APP)/Contents/MacOS/hoi4-shim"
	chmod +x "$(APP)/Contents/MacOS/hoi4-shim"
	cp shim.dylib $(DOCTOR) packaging/install.sh packaging/uninstall.sh \
	  packaging/QUICKSTART.md packaging/config packaging/sites.ini $(DIST)/
	chmod +x $(DIST)/install.sh $(DIST)/uninstall.sh $(DIST)/$(DOCTOR)
	$(MAKE) settings
	@echo "dist: $(DIST)/ ready"

fmt:
	@if command -v clang-format >/dev/null 2>&1; then \
	  clang-format -i src/*.c src/*.h tools/*.c; \
	  echo "fmt: clang-format applied"; \
	else \
	  echo "fmt: clang-format not found; nothing to do"; \
	fi

clean:
	rm -f shim.dylib $(DOCTOR) test_prog test_hook test_alloc test_patch test_sites test_peace test_render test_swizzle test_render_init test_render_init_guard.dylib test_qos libtbb-fake.dylib testfile
	rm -rf $(OBJ) $(DIST)
