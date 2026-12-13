// Central, data-driven site table for hoi4-shim.
//
// Every place the shim touches in the game image is described once here:
// the zlib entry points (near-5 hooks) and the state-release xchg stores
// (single-byte patches).  Each descriptor carries a masked byte signature so
// a new game build only needs a new signature or a config override, never a
// code change.
//
// Resolution order for a site:
//   1. vmaddr_hint (or a configured override) if the masked signature matches
//      at that address;
//   2. otherwise a scan of the main image's executable __TEXT range for a
//      unique masked-signature match;
//   3. otherwise the site stays unresolved and the shim stays fail-open.
//
// Config / env:
//   ~/Library/Application Support/hoi4-shim/sites.ini
//                            per-site enabled/vmaddr overrides (created on first run)
//   HOI4_SHIM_SITES_INI      use this ini path instead
//   HOI4_SHIM_SITES_STATS=1  log the resolution summary even for a non-game image
//   HOI4_SHIM_FORCE_RESCAN=1 ignore every hint/override and rescan __TEXT
//   HOI4_SHIM_NO_HINTS=1     never use a hint; always scan
//   HOI4_SHIM_ZLIB,
//   HOI4_SHIM_PATCH_XCHG     layer-wide 0|1; when set they win over 'enabled'
//
// sites.ini is versioned by the main executable's LC_UUID:
//   uuid = D7EC9213-B425-327C-BE2A-2DCF08F369E4
// When it matches the running image the hints are used (cheap).  On a mismatch
// (the game updated) every hint/override is ignored, __TEXT is scanned, and the
// file is atomically rewritten with the new uuid and resolved addresses while
// the user's 'enabled' flags and manual vmaddr overrides are preserved.

#ifndef HOI4_SHIM_SITES_H
#define HOI4_SHIM_SITES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Stable site ids.  The zlib ids are the ABI of the offline hook test, so
// their order must not change.
enum site_id {
    SITE_INFLATE_INIT2 = 0,
    SITE_INFLATE,
    SITE_INFLATE_END,
    SITE_DEFLATE_INIT2,
    SITE_DEFLATE,
    SITE_DEFLATE_END,
    SITE_CRC32,
    SITE_ADLER32,
    SITE_DEFLATE_RESET_KEEP,
    SITE_INFLATE_RESET,
    SITE_XCHG_STATE_1,
    SITE_XCHG_STATE_2,
    SITE_WORKER_DEC,
    SITE_WORKER_INC,
    // Peace batching (near-5 hooks; all three or none).
    SITE_PEACE_VFUNC5,
    SITE_THEATRE_BEGIN,
    SITE_THEATRE_END,
    // Render-throttle layer (near-5 hooks into the per-frame draw path).
    SITE_RENDER_FRAME,
    SITE_TICK_HOURLY,
    SITE_INPUT_MOUSE,
    SITE_INPUT_KEY,
    SITE_COUNT
};

typedef enum {
    SITE_LAYER_ZLIB = 1,
    SITE_LAYER_XCHG = 2,
    SITE_LAYER_WORKER = 3,
    SITE_LAYER_PEACE = 4,
    SITE_LAYER_RENDER = 5
} site_layer;

typedef enum {
    SITE_KIND_NEAR_HOOK = 1, // 5-byte relative JMP to a thunk
    SITE_KIND_BYTE_PATCH = 2 // one opcode byte rewritten in a verified window
} site_kind;

typedef enum {
    SITE_GROUP_NONE = 0,
    SITE_GROUP_STREAM = 1,   // z_stream state: all-or-nothing
    SITE_GROUP_STATELESS = 2, // crc32/adler32: independent
    SITE_GROUP_PEACE = 3     // peace batching: all three hooks or none
} site_group;

// Static description of one site.  The array lives in sites.c.
typedef struct {
    const char *name;
    uint8_t layer;          // site_layer
    uint8_t kind;           // site_kind
    uint8_t group;          // site_group
    uintptr_t vmaddr_hint;  // unslid address of the signature window
    const unsigned char *sig;
    const unsigned char *mask; // NULL means every byte is exact
    size_t window_len;      // signature length == verified window length
    size_t patch_off;       // BYTE_PATCH: patched byte inside the window
    unsigned char from_byte;
    unsigned char to_byte;
    size_t copy_len;        // NEAR_HOOK: whole instructions relocated
    uint8_t need_trampoline;
    void *thunk;            // NEAR_HOOK target, assigned at runtime
    // BYTE_PATCH only: when non-NULL, replace patch_len bytes at patch_off
    // with this sequence instead of rewriting the single from_byte/to_byte.
    const unsigned char *patch_bytes;
    size_t patch_len;
} site_desc;

typedef enum {
    SITE_RES_NONE = 0,
    SITE_RES_HINT,     // verified at the hint / configured address
    SITE_RES_SCAN,     // unique masked-signature match in __TEXT
    SITE_RES_MISS,     // no match
    SITE_RES_AMBIGUOUS,// more than one match
    SITE_RES_DISABLED, // disabled by env or config
    SITE_RES_GROUP_OFF // resolved, but its safety group was disabled
} site_status;

typedef struct {
    site_status status;
    uintptr_t vmaddr; // unslid address of the window; 0 when unresolved
    void *target;     // slid address of the window; NULL when unresolved
    unsigned matches; // scan match count (capped at 2)
} site_resolution;

int hoi4_shim_site_count(void);
const site_desc *hoi4_shim_site(int id);
site_resolution *hoi4_shim_site_resolution(int id);
void hoi4_shim_sites_set_thunk(int id, void *thunk);
int hoi4_shim_site_is_resolved(int id);

// 1 when at least one site resolved (hint or scan) in the main image.  Used by
// the run-summary writer to tell a real game run from an offline test.
int hoi4_shim_any_site_resolved(void);

// Masked byte compare.  mask[i] == 0xFF is exact, 0x00 is a wildcard.
int hoi4_shim_sig_match(const unsigned char *p, const unsigned char *sig,
                       const unsigned char *mask, size_t len);

// Scan [base, base+len) for the masked signature.  Returns the number of
// matches, capped at 2 (enough to detect ambiguity), and stores the first
// match offset in *out_off.
size_t hoi4_shim_scan_masked(const unsigned char *base, size_t len,
                            const unsigned char *sig, const unsigned char *mask,
                            size_t sig_len, uintptr_t *out_off);

// One parsed sites.ini section.
#define SITE_MAX_OVERRIDES 32
typedef struct {
    char name[64];
    int enabled; // -1 unspecified, 0 disabled, 1 enabled
    int has_vmaddr;
    uintptr_t vmaddr;
} site_override;

// Parse sites.ini text.  Returns the number of sections stored (>= 0), or -1
// on bad arguments.  Unknown keys are ignored; a duplicate section is merged.
int hoi4_shim_parse_sites_ini(const char *text, site_override *out, int max);

// ---------------------------------------------------------------------------
// LC_UUID-versioned sites.ini
// ---------------------------------------------------------------------------

// Compare two uuid strings as 128-bit values: dashes, spaces and case are
// ignored.  Returns 0 unless both hold exactly 32 hex digits.
int hoi4_shim_uuid_equal(const char *a, const char *b);

// Extract the top-level `uuid = ...` value from sites.ini text into `out`.
// Returns 1 when found, 0 when absent, -1 on bad arguments.
int hoi4_shim_parse_sites_ini_uuid(const char *text, char *out, size_t cap);

// 1 when stored/image disagree (or a knob forces it), i.e. every hint and
// vmaddr override must be ignored and __TEXT rescanned.
int hoi4_shim_need_rescan(const char *stored_uuid, const char *image_uuid,
                          int force, int no_hints);

// Merge a rewritten sites.ini: the new `uuid` replaces any old one, known
// sections keep every line (comments, 'enabled', unknown keys) and a manual
// vmaddr override is preserved, while a `vmaddr = ... # auto` line is
// regenerated from `resolved` (or dropped when the site no longer resolves).
// Sections missing from the old text are appended when they have an address.
// Returns 0 on success, -1 on bad arguments or when `out` is too small.
int hoi4_shim_merge_sites_ini(const char *old_text, const char *uuid,
                              const site_override *resolved, int resolved_count,
                              char *out, size_t cap);

// Atomically write the merged file (temp file + rename), keeping the previous
// content in `<path>.bak`.  Returns 0 on success, negative on failure.
int hoi4_shim_rewrite_sites_ini(const char *path, const char *uuid,
                               const site_override *resolved,
                               int resolved_count);

// Resolution telemetry: uuid matches/mismatches, sites rescanned and whether
// sites.ini was rewritten this run.  Any pointer may be NULL.
void hoi4_shim_sites_telemetry(unsigned *uuid_match, unsigned *uuid_mismatch,
                               unsigned *rescanned, unsigned *ini_rewritten);

// Load config, resolve every site and log the result.  Idempotent; safe to
// call from any constructor.
void hoi4_shim_sites_init(void);

// Is [vmaddr, vmaddr+span) inside a segment of the main image?  Addresses are
// unslid, as stored in the site table.
int hoi4_shim_unslid_in_main_image(uintptr_t vmaddr, size_t span);

// Decode `call rel32` (E8 xx xx xx xx) at `call`: target = call + 5 + rel32.
// Returns 1 on success (stored in *target), 0 when the opcode is not E8.
int hoi4_shim_decode_call_rel32(const unsigned char *call, uintptr_t *target);

// Scan the main image's executable __TEXT for a masked signature.  Returns the
// match count capped at 2; on exactly one match *vmaddr (unslid) and *target
// (slid) are filled.
size_t hoi4_shim_scan_main_text(const unsigned char *sig,
                                const unsigned char *mask, size_t sig_len,
                                uintptr_t *vmaddr, void **target);

// Replace a site's resolution with a verified target (used by the peace
// rel32 mode after decoding a call instead of scanning for the callee).
void hoi4_shim_sites_force_resolve(int id, void *target);

// Test-only (exported for test_sites): resolve `hint` in a synthetic flat
// Mach-O image where a buffer offset equals its vmaddr.  Returns 1 when `hint`
// lies in an executable segment and the masked signature matches exactly there.
int hoi4_shim_test_hint(const void *image, size_t len, uintptr_t hint,
                        const unsigned char *sig, const unsigned char *mask,
                        size_t sig_len);

#ifdef __cplusplus
}
#endif

#endif // HOI4_SHIM_SITES_H
