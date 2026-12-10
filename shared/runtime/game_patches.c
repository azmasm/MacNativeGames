#if defined(GAME_BY3)
#include "game_patches.h"
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bayonetta 3: the player's 1.2.0 exefs patches (60 fps, 900p, LOD, film grain), applied to main after relocation and
   before its text is sealed. scripts/prepare_patches.py turns each .pchtxt into patches/<slug>.tsv ("offset new orig",
   hex), already checked against the original image and the rewrite; here every site is checked again against the loaded
   bytes, and a mismatch stops the start (a wrong version or a rewritten word must never be patched).
   BY3_PATCHES=<slug>,<slug>,... picks them (the launcher sets it from the settings; unset or empty: none). */
static int hexbytes(const char *s, uint8_t *out, size_t cap, size_t *n) {
    size_t k = 0;
    for (; s[0] && s[1] && s[0] != '\t' && s[0] != '\n'; s += 2) {
        unsigned v; if (k == cap || sscanf(s, "%2x", &v) != 1) return 0;
        out[k++] = (uint8_t)v;
    }
    *n = k; return k > 0;
}
static void apply_file(Module *m, const char *slug) {
    char path[512]; snprintf(path, sizeof path, "patches/%s.tsv", slug);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "[by3] patch %s: %s missing (scripts/prepare_patches.py)\n", slug, path); runtime_fail("game patch table missing"); }
    char line[4096]; unsigned applied = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        uint64_t off = strtoull(line, NULL, 0); char *a = strchr(line, '\t'), *b = a ? strchr(a + 1, '\t') : NULL;
        uint8_t now[1024], was[1024]; size_t nn, nw;
        if (!a || !b || !hexbytes(a + 1, now, sizeof now, &nn) || !hexbytes(b + 1, was, sizeof was, &nw) || nn != nw)
            runtime_fail("malformed game patch table");
        if (off + nn > m->text_end && off < m->ro_off) runtime_fail("game patch in the rewrite area");
        if (off + nn > m->file_size) runtime_fail("game patch beyond main");
        if (memcmp(m->base + off, was, nw)) { fprintf(stderr, "[by3] patch %s at main+%#llx: original bytes differ\n", slug, (unsigned long long)off); runtime_fail("game patch does not match this game version"); }
        memcpy(m->base + off, now, nn); sys_icache_invalidate(m->base + off, nn); applied++;
    }
    fclose(f);
    fprintf(stderr, "[by3] game patch %s: %u sites\n", slug, applied);
}
void runtime_game_patches(Module *main_module) {
    const char *list = getenv("BY3_PATCHES");
    if (!list || !*list) { fprintf(stderr, "[by3] game patches: none (BY3_PATCHES)\n"); return; }
    char buf[1024]; snprintf(buf, sizeof buf, "%s", list);
    for (char *save = NULL, *s = strtok_r(buf, ",", &save); s; s = strtok_r(NULL, ",", &save)) {
        for (const char *c = s; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) runtime_fail("BY3_PATCHES: bad patch name");
        apply_file(main_module, s);
    }
}

/* The TotK host hooks the shared graphics layer and the input keys call keep their names and answer "off". */
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_output_res_toggle(void) { return 0; }
int runtime_output_mode_cycle(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
#elif defined(GAME_ALC)
#include "game_patches.h"
#include <libkern/OSCacheControl.h>
#include <mach/mach_init.h>
#include <mach/mach_vm.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Astral Chain: the player's 1.0.1 exefs patches (60 fps, 900p, LOD, film grain), applied to main after relocation and
   before its text is sealed. scripts/prepare_patches.py turns each .pchtxt into patches/<slug>.tsv ("offset new orig",
   hex), already checked against the original image and the rewrite; here every site is checked again against the loaded
   bytes, and a mismatch stops the start (a wrong version or a rewritten word must never be patched).
   ALC_PATCHES=<slug>,<slug>,... picks them (the launcher sets it from the settings; unset or empty: none). */
/* The logic-step floor of the 60 FPS patch adapts to the actual present pace. The floor exists so the logic
   advances a whole 30-fps step when a frame's work is less than one: at a 60 fps pace that is 0.5 (half a step
   per 16.7 ms frame — the whole point of the patch), but the pace can legitimately be 30 fps — the interp "30+30"
   mode paces presents at exactly 1/30 s, and an interval of 2 does the same without the patch — while a frame's
   measured work stays ~17 ms (present waits are not counted). A constant 0.5 floor then halves the game speed
   (the "slow motion" a player gets when dropping to 30). The graphics layer reports each present's gap; the floor
   is rewritten in place (the loader's text is RX, so it takes an mprotect round trip) to gap/16.7*0.5, quantized
   to a quarter step. At every pace this equals the stock behaviour: 0.5 at 60, 1.0 at 30, 1.5 at 20. */
static const struct { float floor; uint32_t fmov, movw; } STEP_FLOORS[] = {
    {0.50f, 0x1E2C1001u, 0x52A7E008u},   // fmov s1, #0.5        | mov w8, #0x3f000000
    {0.75f, 0x1E2D1001u, 0x52A7E808u},   // fmov s1, #0.75       | mov w8, #0x3f400000
    {1.00f, 0x1E2E1001u, 0x52A7F008u},   // fmov s1, #1.0        | mov w8, #0x3f800000
    {1.25f, 0x1E2E9001u, 0x52A7F408u},   // fmov s1, #1.25       | mov w8, #0x3fa00000
    {1.50f, 0x1E2F1001u, 0x52A7F808u},   // fmov s1, #1.5        | mov w8, #0x3fc00000
    {1.75f, 0x1E2F9001u, 0x52A7FC08u},   // fmov s1, #1.75       | mov w8, #0x3fe00000
    {2.00f, 0x1E201001u, 0x52A80008u},   // fmov s1, #2.0        | mov w8, #0x40000000
};
#define STEP_FLOOR_SITES 3
static const uint32_t STEP_FLOOR_AT[STEP_FLOOR_SITES] = {0x91dc94, 0x91dca0, 0x91dcac};
static const uint32_t STEP_FLOOR_WAS[STEP_FLOOR_SITES] = {0x1e2c1001u, 0x1e2c1001u, 0x52a7e008u};   // the patch's 0.5
static int step_floor_live;              // the 60 fps patch applied and the sites still read the patch words
static float step_floor_now = 0.5f;
static Module *patched_main;
static int floor_index(float floor) {
    for (int i = 0; i < (int)(sizeof STEP_FLOORS / sizeof *STEP_FLOORS); i++) if (STEP_FLOORS[i].floor == floor) return i;
    return -1;
}
static void set_step_floor(float floor) {
    if (!patched_main || !step_floor_live) return;
    int best = floor_index(floor), ci = floor_index(step_floor_now);
    if (best < 0 || best == ci) return;
    uintptr_t lo = (uintptr_t)patched_main->base + (STEP_FLOOR_AT[0] & ~0xfffull);
    for (int i = 0; i < STEP_FLOOR_SITES; i++) {
        uint32_t w = *(uint32_t *)((uintptr_t)patched_main->base + STEP_FLOOR_AT[i]);
        uint32_t cur = i == 2 ? STEP_FLOORS[ci].movw : STEP_FLOORS[ci].fmov;
        uint32_t neww = i == 2 ? STEP_FLOORS[best].movw : STEP_FLOORS[best].fmov;
        if (w != cur && w != neww && w != STEP_FLOOR_WAS[i])
            { fprintf(stderr, "[alc] step floor main+%#x reads %08x, not a known floor word; leaving it\n", STEP_FLOOR_AT[i], w); return; }
    }
    /* mprotect reports EINVAL across the loader's sub-mappings; the Mach call handles the same range fine. Keep EXECUTE:
       the game's own timer thread runs inside this page every frame, and a page without execute faults on its next
       instruction fetch (a real crash seen as an instruction abort at main+0x91dbb0). The stores are aligned 32-bit
       writes, so a thread running between them only ever sees one of the two floors, never a torn instruction. */
    if (mach_vm_protect(mach_task_self(), (mach_vm_address_t)lo, 0x2000, FALSE, VM_PROT_READ | VM_PROT_WRITE | 0x04)) {
        fprintf(stderr, "[alc] step floor: raising the text to RW failed\n");
        return;
    }
    for (int i = 0; i < STEP_FLOOR_SITES; i++) {
        uint32_t w = i == 2 ? STEP_FLOORS[best].movw : STEP_FLOORS[best].fmov;
        *(uint32_t *)((uintptr_t)patched_main->base + STEP_FLOOR_AT[i]) = w;
        sys_icache_invalidate((void *)((uintptr_t)patched_main->base + STEP_FLOOR_AT[i]), 4);
    }
    mach_vm_protect(mach_task_self(), (mach_vm_address_t)lo, 0x2000, FALSE, VM_PROT_READ | 0x04);   // VM_PROT_EXEC
    step_floor_now = STEP_FLOORS[best].floor;
    fprintf(stderr, "[alc] step floor -> %.2f (present pace changed; logic speed follows the pace, not the work time)\n", step_floor_now);
}
void runtime_game_patches_note_present_gap(float ms) {
    if (!step_floor_live) return;
    static float hist[32]; static int n, at;   // the pace is the median gap: one loading hitch must not move it
    if (ms > 60.0f) return;                    // loading frames are not a pace
    hist[at % 32] = ms; at++; if (n < 32) n++;
    if (n < 12) return;
    float v[32];
    for (int i = 0; i < n; i++) v[i] = hist[(at - n + i) % 32];
    for (int i = 1; i < n; i++) { float x = v[i]; int j = i - 1; while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
    float med = n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
    float floor = med / 16.667f * 0.5f;
    floor = floor < 0.5f ? 0.5f : floor > 2.0f ? 2.0f : floor;
    float q = roundf(floor * 4.0f) / 4.0f;
    if (fabsf(q - step_floor_now) >= 0.125f) set_step_floor(q);
}

static int hexbytes(const char *s, uint8_t *out, size_t cap, size_t *n) {
    size_t k = 0;
    for (; s[0] && s[1] && s[0] != '\t' && s[0] != '\n'; s += 2) {
        unsigned v; if (k == cap || sscanf(s, "%2x", &v) != 1) return 0;
        out[k++] = (uint8_t)v;
    }
    *n = k; return k > 0;
}
static void apply_file(Module *m, const char *slug) {
    char path[512]; snprintf(path, sizeof path, "patches/%s.tsv", slug);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "[alc] patch %s: %s missing (scripts/prepare_patches.py)\n", slug, path); runtime_fail("game patch table missing"); }
    char line[4096]; unsigned applied = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        uint64_t off = strtoull(line, NULL, 0); char *a = strchr(line, '\t'), *b = a ? strchr(a + 1, '\t') : NULL;
        uint8_t now[1024], was[1024]; size_t nn, nw;
        if (!a || !b || !hexbytes(a + 1, now, sizeof now, &nn) || !hexbytes(b + 1, was, sizeof was, &nw) || nn != nw)
            runtime_fail("malformed game patch table");
        /* Patches live in .text, or entirely inside the assembler padding between .text and .rodata —
           original dead bytes, mapped r-x with the text (the 60 FPS whole-tick cave lives there). */
        if (off + nn > m->text_end && !(off >= m->text_end && off + nn <= m->ro_off))
            runtime_fail("game patch in the rewrite area");
        if (off + nn > m->file_size) runtime_fail("game patch beyond main");
        if (memcmp(m->base + off, was, nw)) { fprintf(stderr, "[alc] patch %s at main+%#llx: original bytes differ\n", slug, (unsigned long long)off); runtime_fail("game patch does not match this game version"); }
        memcpy(m->base + off, now, nn); sys_icache_invalidate(m->base + off, nn); applied++;
    }
    fclose(f);
    fprintf(stderr, "[alc] game patch %s: %u sites\n", slug, applied);
}
void runtime_game_patches(Module *main_module) {
    patched_main = main_module;
    const char *list = getenv("ALC_PATCHES");
    if (!list || !*list) { fprintf(stderr, "[alc] game patches: none (ALC_PATCHES)\n"); return; }
    char buf[1024]; snprintf(buf, sizeof buf, "%s", list);
    for (char *save = NULL, *s = strtok_r(buf, ",", &save); s; s = strtok_r(NULL, ",", &save)) {
        for (const char *c = s; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) runtime_fail("ALC_PATCHES: bad patch name");
        apply_file(main_module, s);
    }
    /* the step-floor sites exist only with the 60 fps patch: all three still read the patch words? */
    step_floor_live = 1;
    for (int i = 0; i < STEP_FLOOR_SITES; i++)
        if (*(uint32_t *)((uintptr_t)main_module->base + STEP_FLOOR_AT[i]) != STEP_FLOOR_WAS[i]) step_floor_live = 0;
    if (step_floor_live) fprintf(stderr, "[alc] adaptive step floor armed (0.5 at a 60 fps pace, 1.0 at 30, 1.5 at 20)\n");
}

/* The TotK tree's settings panel and its picture controls: Astral Chain offers the MetalFX output upscale (key 3) and
   the HUD, not TotK's aspect / output-mode / render-resolution modes, so those answer "not offered" here. The panel's
   rows are built from what exists (the launcher's presets remain the place for resolution). */
int runtime_render_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_output_mode(void) { return 0; }   /* OUTPUT_MODE_OFF: the launcher owns resolution */
int runtime_output_modes(void) { return 0; }
int runtime_output_mode_set(int mode) { (void)mode; return 0; }
int runtime_output_native(int mode, unsigned *w, unsigned *h) { (void)mode; (void)w; (void)h; return 0; }
int runtime_aspect_set_ratio(float r) { (void)r; return 0; }
float runtime_aspect_ratio(void) { return 0; }
float runtime_aspect_start(void) { return 0; }
void runtime_aspect_view(double w, double h) { (void)w; (void)h; }
void runtime_audio_hold(int on) { (void)on; }
void runtime_audio_output_restart(int recreate) { (void)recreate; }
int runtime_phone_fps(void) { return 60; }
void runtime_phone_fps_set(int fps) { (void)fps; }

/* The TotK host hooks the shared graphics layer and the input keys call keep their names and answer "off". */
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_output_res_toggle(void) { return 0; }
/* Key 3 cycles the MetalFX output upscale (the present stage that sharpens into windows and full-screen draws larger
   than the game's 1600x900 canvas). Astral Chain has no TotK 2K modes behind it; in a 1:1 window both states look the
   same, the switch shows once the window or the full-screen draw exceeds the canvas. */
extern int mfxup_enabled(void);
extern void mfxup_set(int on);
extern int mfxup_output_enabled(void);
extern void mfxup_output_set(int on);
int runtime_output_mode_cycle(void) {
    /* The scaler has a master switch (TOTK_MFX_UPSCALE) AND an output-stage switch; without the master the key
       would flip the second one against a closed first and nothing would change. Flip both. */
    int on = !mfxup_output_enabled();
    mfxup_set(on);
    mfxup_output_set(on);
    fprintf(stderr, "[alc] key 3: MetalFX output upscale %s\n", on ? "on" : "off");
    return 1;
}
int runtime_aspect_toggle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
#elif defined(GAME_DREAD)
#include "game_patches.h"
#include <stdint.h>

/* Metroid Dread 2.1.0 has no game-code patches yet. One would be checked against the original instruction words before
   it is written, as TotK's and Bayonetta 3's are. */
void runtime_game_patches(Module *main_module) { (void)main_module; }

/* The TotK host hooks the shared graphics layer and the input keys call keep their names and answer "off". */
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_output_res_toggle(void) { return 0; }
int runtime_output_mode_cycle(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
#elif defined(GAME_EOW)
#include "game_patches.h"
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Echoes of Wisdom: the player's 1.1.0 exefs patches (none prepared yet; mechanism from games/by3), applied to main after relocation and
   before its text is sealed. scripts/prepare_patches.py turns each .pchtxt into patches/<slug>.tsv ("offset new orig",
   hex), already checked against the original image and the rewrite; here every site is checked again against the loaded
   bytes, and a mismatch stops the start (a wrong version or a rewritten word must never be patched).
   EOW_PATCHES=<slug>,<slug>,... picks them (the launcher sets it from the settings; unset or empty: none). */
static int hexbytes(const char *s, uint8_t *out, size_t cap, size_t *n) {
    size_t k = 0;
    for (; s[0] && s[1] && s[0] != '\t' && s[0] != '\n'; s += 2) {
        unsigned v; if (k == cap || sscanf(s, "%2x", &v) != 1) return 0;
        out[k++] = (uint8_t)v;
    }
    *n = k; return k > 0;
}
static void apply_file(Module *m, const char *slug) {
    char path[512]; snprintf(path, sizeof path, "patches/%s.tsv", slug);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "[eow] patch %s: %s missing (scripts/prepare_patches.py)\n", slug, path); runtime_fail("game patch table missing"); }
    char line[4096]; unsigned applied = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        uint64_t off = strtoull(line, NULL, 0); char *a = strchr(line, '\t'), *b = a ? strchr(a + 1, '\t') : NULL;
        uint8_t now[1024], was[1024]; size_t nn, nw;
        if (!a || !b || !hexbytes(a + 1, now, sizeof now, &nn) || !hexbytes(b + 1, was, sizeof was, &nw) || nn != nw)
            runtime_fail("malformed game patch table");
        if (off + nn > m->text_end && off < m->ro_off) runtime_fail("game patch in the rewrite area");
        if (off + nn > m->file_size) runtime_fail("game patch beyond main");
        if (memcmp(m->base + off, was, nw)) { fprintf(stderr, "[eow] patch %s at main+%#llx: original bytes differ\n", slug, (unsigned long long)off); runtime_fail("game patch does not match this game version"); }
        memcpy(m->base + off, now, nn); sys_icache_invalidate(m->base + off, nn); applied++;
    }
    fclose(f);
    fprintf(stderr, "[eow] game patch %s: %u sites\n", slug, applied);
}
void runtime_game_patches(Module *main_module) {
    const char *list = getenv("EOW_PATCHES");
    if (!list || !*list) { fprintf(stderr, "[eow] game patches: none (EOW_PATCHES)\n"); return; }
    char buf[1024]; snprintf(buf, sizeof buf, "%s", list);
    for (char *save = NULL, *s = strtok_r(buf, ",", &save); s; s = strtok_r(NULL, ",", &save)) {
        for (const char *c = s; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) runtime_fail("EOW_PATCHES: bad patch name");
        apply_file(main_module, s);
    }
}

/* The TotK host hooks the shared graphics layer calls keep their names and answer "off" (keys 2-4, which called the
   output and aspect ones, are gone: the settings panel replaced them). */
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
int runtime_output_res_toggle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
#elif defined(GAME_XCX)
#include "game_patches.h"
#include "game_version.h"
#include "movie_host.h"
#include <TargetConditionals.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Independent native adaptation of jmars125/xcx-recomp (MIT),
   feb125c975924331da8ca5365f39d7a6548d6eed: recomp/patches-upd.txt and
   runtime/frame_rate.c. See third_party/COPIES.md. These are 2.0.0 sites,
   checked against the already hash-verified loaded image before ANY write.
   No generated image on disk is modified. The unsafe getter/mode patches
   from the reference are deliberately excluded. */
typedef struct { uint32_t offset, original; unsigned count; uint32_t words[4]; } Site;
/* A word below 32 encodes ADRP xN to the private timing page. */
static const Site sites[] = {
 {0x13db540,0x52800040,1,{0x52800020}},
 {0x13baa34,0x72a79108,2,{8,0xb9404108}},
 {0x13a9af4,0x1e210800,2,{8,0xbd404900}},
 {0xa1f05c,0x1e27d001,2,{9,0xbd404521}},
 {0x56d40,0x72a7a108,2,{8,0xb9404108}},
 {0x1e28e0,0x1e204100,3,{9,0xbd404d20,0x1e200900}},
 {0x1e291c,0x1e204100,3,{9,0xbd404d20,0x1e200900}},
 {0xeb408,0x1e204100,3,{9,0xbd404d20,0x1e200900}},
 {0x5c6284,0x1e213800,4,{8,0xbd404d02,0x1e220821,0x1e213800}},
 {0xab700,0xbd40b6a8,4,{8,0xbd40b6a8,0xbd404d10,0x1e300908}},
 {0xe5e8c,0x1e280800,4,{0,0xbd404c01,0x1e280800,0x1e210800}},
 {0xe5860,0x1e214000,4,{8,0xbd404d01,0x1e214000,0x1e210800}},
 {0xe5eec,0x1e3e1001,2,{8,0xbd404d01}},
 {0xe5ef0,0x1e212800,1,{0x1e213800}},
 {0x23efe8,0x5286f7a8,1,{8}},
 {0x23efec,0x72b6b0c8,1,{0xd503201f}},
 {0x23eff8,0x1e270101,1,{0xbd404101}},
 {0x23effc,0x1e212800,1,{0x1e213800}},
 {0x927e4c,0x1e201821,4,{9,0xbd404121,0x1e220003,0x1e230821}},
 {0x927e50,0x1e201840,1,{0x1e210840}},
 {0xa1116c,0xbd489501,4,{0xbd489501,11,0xbd404d65,0x1e250821}},
 {0xa11180,0xbd489501,4,{0xbd489501,11,0xbd404d65,0x1e250821}},
 {0xa1126c,0xbd489500,4,{0xbd489500,8,0xbd404d02,0x1e220800}}
};
static _Atomic uint32_t *timing;
static uint8_t *game;
static unsigned limit, sample_count, sample_next;
static int was_cut, trace;
static uint64_t last_ns, trace_start, trace_frames;
static double samples[5], trace_steps;

static uint32_t branch(uint64_t from, uint64_t to) {
 int64_t delta=(int64_t)to-(int64_t)from;
 if((delta&3)||delta<-(1LL<<27)||delta>=(1LL<<27))runtime_fail("XCX timing branch range");
 return 0x14000000|((uint32_t)(delta>>2)&0x3ffffff);
}
static uint32_t page(unsigned reg, uint64_t from, uint64_t to) {
 int64_t delta=(int64_t)(to>>12)-(int64_t)(from>>12);
 if(delta<-(1LL<<20)||delta>=(1LL<<20))runtime_fail("XCX timing page range");
 uint32_t imm=(uint32_t)delta&0x1fffff;
 return 0x90000000|((imm&3)<<29)|((imm>>2)<<5)|reg;
}
static void store_float(unsigned i, float f) {
 uint32_t bits;memcpy(&bits,&f,4);atomic_store_explicit(timing+i,bits,memory_order_release);
}
static void clock_store(double seconds, int cut) {
 store_float(0,(float)(cut?1.0/60:seconds));
 store_float(1,(float)(cut?60:1/seconds));
 store_float(2,(float)(cut?1.0/30:1.0/limit));
 store_float(3,(float)(cut?1:30*seconds));
}
void runtime_game_patches(Module *main_module) {
 const char *e=getenv("XCX_FPS_LIMIT");
 if(!e||!strcmp(e,"30")) { fprintf(stderr,"[xcx] timing: original 30 FPS\n");return; }
 if(strcmp(e,"60")&&strcmp(e,"120"))runtime_fail("XCX_FPS_LIMIT: use 30, 60 or 120");
#if TARGET_OS_IPHONE
 runtime_fail("XCX timing experiment needs macOS");
#endif
 if(strcmp(TOTK_GAME_VERSION,"2.0.0"))runtime_fail("XCX timing experiment needs verified 2.0.0");
 const char *hz=getenv("DM_PRESENT_HZ"),*itv=getenv("DM_PRESENT_INTERVAL"),*mfx=getenv("TOTK_MFX");
 if((hz&&strcmp(hz,e))||(itv&&strcmp(itv,"game"))||(mfx&&strcmp(mfx,"0")))
  runtime_fail("XCX timing experiment conflicts with present pacing or interpolation");
 Module *m=main_module;
 if(strcmp(m->name,"main")||m->text_end!=0x1735050||m->ro_off!=0x1736000||
    m->file_size>SIZE_MAX-0x7fff)runtime_fail("XCX timing image layout");
 size_t data=(m->file_size+0x3fff)&~(size_t)0x3fff;
 if(m->file_size<m->ro_off||m->size<data+0x4000||((uintptr_t)m->base&0x3fff))runtime_fail("XCX timing private page");
 size_t cave=(m->text_end+15)&~(size_t)15,used=0;
 /* Prepare every word and branch in a local plan first. A late mismatch must
    leave all earlier sites, the cave and the timing page untouched. */
 uint32_t replacement[sizeof sites/sizeof *sites], cave_words[128];
 for(size_t i=m->text_end;i<m->ro_off;i++)if(m->base[i])runtime_fail("XCX timing cave is occupied");
 for(size_t i=0;i<sizeof sites/sizeof *sites;i++) {
  const Site *s=sites+i;uint32_t original;memcpy(&original,m->base+s->offset,4);
  if(original!=s->original)runtime_fail("XCX timing original instruction mismatch");
  int trampoline=s->count>1;
  uint64_t pc=(uintptr_t)m->base+(trampoline?cave+used*4:s->offset);
  replacement[i]=trampoline?branch((uintptr_t)m->base+s->offset,pc):s->words[0];
  for(unsigned j=0;j<s->count;j++) {
   uint32_t w=s->words[j];if(w<32)w=page(w,pc+j*4,(uintptr_t)m->base+data);
   if(trampoline) { if(used>=127)runtime_fail("XCX timing cave plan full");cave_words[used++]=w; }
   else replacement[i]=w;
  }
  if(trampoline)cave_words[used++]=branch(pc+s->count*4,(uintptr_t)m->base+s->offset+4);
 }
 if(cave+used*4>m->ro_off)runtime_fail("XCX timing cave too small");
 if(setenv("DM_PRESENT_HZ",e,1)||setenv("TOTK_UNCAPPED","0",1))runtime_fail("XCX timing pacing environment");
 memcpy(m->base+cave,cave_words,used*4);
 for(size_t i=0;i<sizeof sites/sizeof *sites;i++)memcpy(m->base+sites[i].offset,replacement+i,4);
 limit=(unsigned)strtoul(e,NULL,10);game=m->base;
 timing=(_Atomic uint32_t *)(m->base+data+0x40);clock_store(1.0/limit,0);
 const char *t=getenv("XCX_FPS_TRACE");trace=t&&!strcmp(t,"1");
 fprintf(stderr,"[xcx] experimental %u FPS: 23 checked timing sites, camera/battle/menu/sky steps, cutscenes 30 FPS\n",limit);
}

/* The existing present hook runs on the guest's presenting thread. Aligned
   whole-word stores match the game's scalar loads; the private page remains
   writable after text is sealed. Long loading gaps restart the average. */
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) {
 if(!timing)return;
 uint32_t event=__atomic_load_n((uint32_t *)(game+0x1fefaf4),__ATOMIC_ACQUIRE);
 int cut=event>=2||movie_host_playing();
 double seconds=1.0/limit;
 if(last_ns&&now_ns>last_ns) {
  double delta=(now_ns-last_ns)/1e9;
  if(delta<0.25&&cut==was_cut) {
   if(delta>1.0/15)delta=1.0/15;
   if(delta<0.001)delta=0.001;
   samples[sample_next]=delta;sample_next=(sample_next+1)%5;
   if(sample_count<5)sample_count++;
   seconds=0;for(unsigned i=0;i<sample_count;i++)seconds+=samples[i];seconds/=sample_count;
  } else sample_count=sample_next=0;
 }
 __atomic_store_n((uint32_t *)(game+0x1d943a0),cut?2:1,__ATOMIC_RELEASE);
 clock_store(seconds,cut);was_cut=cut;last_ns=now_ns;
 if(trace) {
  if(!trace_start)trace_start=now_ns;
  else { trace_frames++;trace_steps+=cut?1.0/30:seconds; }
  if(trace_frames>=120) {
   double wall=(now_ns-trace_start)/1e9;
   fprintf(stderr,"[xcx-fps] cap=%u rendered=%.2f step/wall=%.3f cut=%d\n",limit,trace_frames/wall,trace_steps/wall,cut);
   trace_start=now_ns;trace_frames=0;trace_steps=0;
  }
 }
}
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_output_res_toggle(void) { return 0; }
int runtime_output_mode_cycle(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
#else
#if defined(GAME_ACNH) || defined(GAME_KIRBY)
#else
#if defined(GAME_ODYSSEY)
#elif defined(GAME_MK8DX)
/* Mario Kart 8 Deluxe 4.0.1: game-code patches and the picture keys' game side.

   The bring-up runs the game as shipped: no patch is applied to main until one is verified (each site checked against the
   original instruction word first, as CONTRIBUTING.md asks, and recorded in CHANGELOG.md). Odyssey's render size (key 3)
   and camera aspect ratio (key 4) patches are that game's own addresses, so they are not carried over: key 3 is MetalFX on /
   off for the output, key 4 is unavailable, the docked picture is the game's own 1920x1080. */
#else
/* Persona 5 Royal 1.0.2: game-code patches and the picture keys' game side (games/rdr's, with no patch).

   The bring-up runs the game as shipped: no patch is applied to main until one is verified (each site checked against the
   original instruction word first, as CONTRIBUTING.md asks, and recorded in CHANGELOG.md). Odyssey's render size (key 3)
   and camera aspect ratio (key 4) patches are that game's own addresses, so they are not carried over: key 3 is MetalFX on /
   off for the output, key 4 is unavailable, the docked picture is the game's own 1920x1080. */
#endif
#endif
#include "game_patches.h"
#if defined(GAME_ACNH)
#define ASPECT_CHANGED_HOOK   /* runtime_aspect_changed below: cameras here take their ratio only when made */
#include "aspect_patch.h"   /* shared/runtime: the picture in the screen's shape, as the Zelda ports' */
#include "game_version.h"
#include "world_survey.h"
#include <math.h>
#elif defined(GAME_KIRBY)
#include "world_survey.h"
#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>
#else
#if defined(GAME_ODYSSEY)
#include "../third_party/d2r_gfx/gfx/nvn/odyssey_graphics.h"
#endif
#include "game_version.h"
#if defined(GAME_ODYSSEY)
#include "totk_ui_lang.h"
#include <TargetConditionals.h>
#include <stdatomic.h>
#include <stdint.h>
#endif
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(GAME_ACNH)
#include <stdatomic.h>
#include <TargetConditionals.h>
#include <unistd.h>
#elif defined(GAME_KIRBY)
#include <sys/mman.h>
#endif

#if defined(GAME_ACNH)
/* ACNH 1.2.1 game-code hooks: one thread per context in main+0x1be5b30 (acnh_ctx_lock.c; ACNH_CTX_LOCK=0 leaves it out),
   diagnostics-only draw hook (acnh_draw_hook.c, ACNH_DRAWHOOK=1), and LocationAdjuster NULL guards (acnh_ui_patch.c). */
void acnh_ctx_lock_install(Module *m);
void acnh_draw_hook_install(Module *m);
void acnh_ui_patch_install(Module *m);
/* The screen's shape (user 2026-11-20: "动森 全屏支持 iphone 不要黑边 真正全屏"; shared/runtime/aspect_patch.h, as Tears of the
   Kingdom's): the three places 3.0.3's sead::PerspectiveProjection takes its aspect ratio, the viewport's width over its
   height into +0xb0 (the projection made, main+0x3db3654; its fovy set, main+0x3db3830; the field camera's own, main+0x1513cc0,
   which NXNative's notes on this game call the views that follow the field camera), each the fdiv that leaves the ratio
   in s0. While a ratio sits on the data page after main the stub puts it instead: the camera sees the wider view (more
   at the sides, shapes in proportion), the 16:9 canvas holds it squeezed across and the present widens it over the
   screen (nvn_mtl.m present_stretch), the HUD squeezed back (uw_ui_squeeze). iPhone / iPad: always the screen's shape
   (TOTK_ASPECT=0 for 16:9); Mac: TOTK_ASPECT. The stubs sit in main's text padding (from text_end, 3 x 32 bytes); the
   iOS export runs this on the Mac, so the embedded text carries them. */
#if ACNH_VERSION_RAW == 2228224
static uint8_t *acnh_main;   /* main's base, for runtime_aspect_changed */
static void acnh_aspect_install(Module *m) {
    static const uint64_t sites[] = {0x1513cc0, 0x3db3654, 0x3db3830};
    uint64_t data_off = (m->file_size + 0x3fff) & ~0x3fffULL;   /* main's extra page (loader.c map_module) */
    aspect_install(m, "3.0.3", sites, sizeof sites / sizeof *sites, 0, (m->text_end + 15) & ~15ULL, 0, data_off);
    acnh_main = m->base;
}

/* The field's bands follow the ratio (user 2026-12-10: "做 改游戏自己的地面绘制范围"; at 3440x474 the ground and
   trees at the sides were missing, the houses drawn; then "地面加载正常了 但是 物品 还是 没有加载"). Every frame the
   game sets two tile ranges the field unit drawer walks, both sized for the 16:9 view, while the field's view volume
   already has the window's ratio (run ud6: side planes (-0.578, 0, 0.816), tan 1.411 = 7.257 x tan 11 deg):
     ground: main+0x11fdecc, x from (player x - 142.5) / 10 to that + 28.5 (14.25 tiles each side; run ud6: x 73..101),
             stored by main+0x11fe014 (stp w8, w10, [x19, #0xe0]; w8 the least x, w9 the most, stored next), walked by
             main+0x11fcb0c;
     items:  main+0x14686bc, x from (camera x - 87.5) / 10 to that + 17.5 (8.75 tiles each side; run it1: x 78..96),
             stored by main+0x14688a4 (str w10, [x19, #0x1a38], the most x; w13, the least, stored next), walked by
             main+0x11fc610 from the drawer's +0x1a28..+0x1a3c.
   Each store branches to a stub that first widens x by the tiles on the data page, which runtime_aspect_changed sets to
   the band's half width x (ratio / (16/9) - 1), the band at most 4.5 times as wide: the drawer's items (one per unit
   drawn, capacity 10000 at drawer+0x510) were 1,094 to 1,755 a frame at 16:9. The stubs use only loads, stores, add and
   sub, so the flags the game's next csel reads stay. The view volume still culls what is out of sight.
   A third limit is the model area (user 2026-12-10: "人物走动的时候 游戏物品才渲染"): the things the model renderer
   draws, not the drawer, stayed at x 735..985 at 16:9 and 3440x474 alike (runs pd3, pd4, fl1; vertex shaders
   281adecf98d2cbf9, b5574d00cea61756 and 8 more), and came in only as the player walked toward them. The game puts
   them into its model table (up to 1000, main+0x10c74a0) tile by tile (5 units) inside tile trapezoids it sets every
   frame (main+0x10d7454: tiles x27+0x130..+0x204; run ar2 at 3440x474: x 142..207, z 126..214). main+0x1125ddc, called
   only there, makes each from the player's position minus / plus the left and right reaches, two of the game's own
   parameters summed into s8 and s9; s3 = position - s8 at main+0x1125fec or main+0x112614c (one per branch). Each of
   those two instructions branches to a stub that first multiplies s8 and s9 by the same factor as the bands
   (ACNH_REACH_SLOT, float bits). Asking the game for its full pass (bit 0 of the halfword at main+0x4fdfb34) did not
   widen them (run fl1): the reach, not a missed refresh, is the limit. With the reach widened the things came in only
   once the player walked (run vf1: standing x 735..985, after walking 385..1145): the game redoes the trapezoids and
   the table when the player moves, or when that bit is set (main+0x10d982c reads it, main+0x10d9a3c clears it; the
   game sets it itself at main+0x10d3098, 0x10d640c, 0x10d7c28, 0x10d7d24). Setting it with the reach widened brought
   them in standing (run fl2: x 355..1145, 192 draws of 281adecf98d2cbf9 against 120), so a new factor sets it too.
   The game's own writers of that halfword read, change and store it, so a request can be lost if one runs at the same
   instant; then the things come in on the next step, as before. */
#define ACNH_BAND_SLOT 0x90           /* two int32 on the data page (aspect_math.h uses 56..80, the resolution table 0x100) */
#define ACNH_BAND_MAX 4.5             /* the widest band, in times the game's */
#define ACNH_REACH_SLOT 0x98          /* float bits on the data page, after the bands' two int32: the model area's factor */
#define ACNH_REACH_FSUB 0x1e283803u   /* fsub s3, s0, s8 */
static const struct { uint64_t site; unsigned scratch; } acnh_reach[] = {
    {0x1125fec, 5},   /* s5: next written by fcvtzs s5, s3 at +0x1126000 before any read */
    {0x112614c, 4},   /* s4: next written by fcvtzs s4, s3 at +0x1126160 before any read */
};
#define ACNH_REACHES (sizeof acnh_reach / sizeof *acnh_reach)
static _Atomic(uint32_t) *acnh_reach_slot;
#define ACNH_REFRESH_FLAGS 0x4fdfb34  /* main: the field's halfword of requests; bit 0 = put every tile in again */
static const struct {
    const char *name; uint64_t site; uint32_t store; double half; unsigned lo, hi;   /* the registers of the least and most x */
} acnh_bands[] = {
    {"ground", 0x11fe014, 0x291c2a68u /* stp w8, w10, [x19, #0xe0] */, 14.25, 8, 9},
    {"items", 0x14688a4, 0xb91a3a6au /* str w10, [x19, #0x1a38] */, 8.75, 13, 10},
};
#define ACNH_BANDS (sizeof acnh_bands / sizeof *acnh_bands)
static _Atomic(int32_t) *acnh_band_slot;   /* one per band */
static void acnh_band_install(Module *m) {
    uint64_t data_off = (m->file_size + 0x3fff) & ~0x3fffULL, stubs = (m->text_end + 15) & ~15ULL;
    uint64_t at = stubs + 3 * ASPECT_STUB + 3 * 48, page_end = (m->text_end + 0x3fff) & ~0x3fffULL;   /* after the aspect and trace stubs */
    uint64_t reach_at = at + 32 * ACNH_BANDS;   /* the model area's stubs, 32 bytes each */
    if (reach_at + 32 * ACNH_REACHES > page_end || data_off + ACNH_REACH_SLOT + 4 > m->size) { fprintf(stderr, "[acnh] field bands: no room, the game's 16:9 bands\n"); return; }
    for (unsigned b = 0; b < ACNH_BANDS; b++) {
        uint64_t site = acnh_bands[b].site, t = at + 32 * b;
        uint32_t got; memcpy(&got, m->base + site, 4);
#if TARGET_OS_IPHONE
        if (got != aspect_b(site, t)) { fprintf(stderr, "[acnh] field bands: +%#llx is not the export's branch (%08x), the game's bands\n", (unsigned long long)site, got); return; }
#else
        if (got != acnh_bands[b].store) { fprintf(stderr, "[acnh] field bands: +%#llx is %08x, not %08x; the game's bands\n", (unsigned long long)site, got, acnh_bands[b].store); return; }
        for (unsigned i = 0; i < 32; i++) if (m->base[t + i]) { fprintf(stderr, "[acnh] field bands: text padding in use\n"); return; }
#endif
    }
    for (unsigned r = 0; r < ACNH_REACHES; r++) {
        uint64_t site = acnh_reach[r].site, t = reach_at + 32 * r;
        uint32_t got; memcpy(&got, m->base + site, 4);
#if TARGET_OS_IPHONE
        if (got != aspect_b(site, t)) { fprintf(stderr, "[acnh] field bands: +%#llx is not the export's branch (%08x), the game's bands\n", (unsigned long long)site, got); return; }
#else
        if (got != ACNH_REACH_FSUB) { fprintf(stderr, "[acnh] field bands: +%#llx is %08x, not %08x; the game's bands\n", (unsigned long long)site, got, ACNH_REACH_FSUB); return; }
        for (unsigned i = 0; i < 32; i++) if (m->base[t + i]) { fprintf(stderr, "[acnh] field bands: text padding in use\n"); return; }
#endif
    }
    acnh_reach_slot = (_Atomic(uint32_t) *)(void *)(m->base + data_off + ACNH_REACH_SLOT);
    atomic_store(acnh_reach_slot, aspect_float_bits(1.0f));   /* the game's own until a ratio comes */
#if !TARGET_OS_IPHONE
    for (unsigned r = 0; r < ACNH_REACHES; r++) {
        uint64_t site = acnh_reach[r].site, t = reach_at + 32 * r;
        unsigned v = acnh_reach[r].scratch;
        uint32_t code[8] = {
            0xf81f0ff0,                                                    /* str x16, [sp, #-16]! */
            aspect_adrp(16, t + 4, data_off),                              /* adrp x16, <data page> */
            0xbd400000u | (ACNH_REACH_SLOT / 4) << 10 | 16 << 5 | v,       /* ldr s<v>, [x16, #slot]: the factor */
            0xf84107f0,                                                    /* ldr x16, [sp], #16 */
            0x1e200800u | v << 16 | 8 << 5 | 8,                            /* fmul s8, s8, s<v>: the left reach */
            0x1e200800u | v << 16 | 9 << 5 | 9,                            /* fmul s9, s9, s<v>: the right reach */
            ACNH_REACH_FSUB,                                               /* the game's fsub s3, s0, s8 */
            aspect_b(t + 28, site + 4)};                                   /* b <after it> */
        uint32_t jump = aspect_b(site, t);
        if (!code[1] || !code[7] || !jump) { fprintf(stderr, "[acnh] field bands: out of range\n"); return; }
        memcpy(m->base + t, code, sizeof code);
        memcpy(m->base + site, &jump, 4);
    }
    for (unsigned b = 0; b < ACNH_BANDS; b++) {
        uint64_t site = acnh_bands[b].site, t = at + 32 * b, slot = ACNH_BAND_SLOT + 4 * b;
        unsigned lo = acnh_bands[b].lo, hi = acnh_bands[b].hi;
        uint32_t code[8] = {
            0xf81f0fec,                                                    /* str x12, [sp, #-16]!: kept (the items site reads w12 next) */
            aspect_adrp(12, t + 4, data_off),                              /* adrp x12, <data page> */
            0xb9400000u | (uint32_t)(slot / 4) << 10 | 12 << 5 | 12,       /* ldr w12, [x12, #slot] */
            0x4b0c0000u | lo << 5 | lo,                                    /* sub w<lo>, w<lo>, w12: the least x */
            0x0b0c0000u | hi << 5 | hi,                                    /* add w<hi>, w<hi>, w12: the most x */
            0xf84107ec,                                                    /* ldr x12, [sp], #16 */
            acnh_bands[b].store,                                           /* the game's store */
            aspect_b(t + 28, site + 4)};                                   /* b <after it> */
        uint32_t jump = aspect_b(site, t);
        if (!code[1] || !code[7] || !jump) { fprintf(stderr, "[acnh] field bands: out of range\n"); return; }
        memcpy(m->base + t, code, sizeof code);
        memcpy(m->base + site, &jump, 4);
    }
#endif
    acnh_band_slot = (_Atomic(int32_t) *)(void *)(m->base + data_off + ACNH_BAND_SLOT);
    fprintf(stderr, "[acnh] field bands (ground, items, model area): follow the picture's ratio (stubs +%#llx)\n", (unsigned long long)at);
}
static void acnh_band_set(float a) {
    if (!acnh_band_slot) return;
    double f = a > 0 ? a / (16.0 / 9.0) : 1;
    if (f > ACNH_BAND_MAX) f = ACNH_BAND_MAX;
    for (unsigned b = 0; b < ACNH_BANDS; b++) {
        int32_t extra = f > 1 ? (int32_t)ceil(acnh_bands[b].half * (f - 1)) : 0;
        if (atomic_exchange(&acnh_band_slot[b], extra) != extra)
            fprintf(stderr, "[acnh] field band %s: %d more tiles each side (ratio %.4f)\n", acnh_bands[b].name, extra, a);
    }
    float reach = (float)(f > 1 ? f : 1);
    if (acnh_reach_slot && atomic_exchange(acnh_reach_slot, aspect_float_bits(reach)) != aspect_float_bits(reach)) {
        if (acnh_main) atomic_fetch_or((_Atomic(uint16_t) *)(void *)(acnh_main + ACNH_REFRESH_FLAGS), 1);   /* the game's own full pass */
        fprintf(stderr, "[acnh] model area: the left and right reach x %.3f (ratio %.4f), the game asked to put every tile in again\n", reach, a);
    }
}

/* The live cameras follow the ratio (2026-12-09: with 自适应 on, the window 4.88:1, the 3D stayed 16:9 and the picture
   was stretched). The three sites run only when a scene makes its views (ACNH_ASPECT_TRACE: 5 at start, 1 + 2 + 3 when
   a scene loads, none while playing or when the window changes; the operation mode message remakes the title's views
   but not the island's), so a ratio picked later never reached a camera already made. The views are the game's own
   list: agl's layer renderer (the global at main+0x4abdb78, which every site reads: main+0x1513a74, +0x1513bfc), its
   layer count at +0x20 and layers at +0x28; a layer holds its viewport (+0x30..+0x3c) and its projection (+0x80). On a
   change each layer's perspective projection (vtable [main+0x4abd858] + 0x10, as main+0x3db3600 makes it) gets the
   ratio at +0xb0, or its own viewport's width / height for the game's own 16:9, and its dirty flag (+0x8) set, so the
   game builds the matrix again before its next use (main+0x37e5654). */
void runtime_aspect_changed(float a) {
    acnh_band_set(a);
    if (!acnh_main) return;
    uint64_t global, renderer, layers, vt;
    memcpy(&global, acnh_main + 0x4abdb78, 8); memcpy(&vt, acnh_main + 0x4abd858, 8);
    if (!global || !vt) return;
    memcpy(&renderer, (void *)(uintptr_t)global, 8);
    if (!renderer) return;
    uint32_t n; memcpy(&n, (void *)(uintptr_t)(renderer + 0x20), 4); memcpy(&layers, (void *)(uintptr_t)(renderer + 0x28), 8);
    if (!layers || n > 64) { fprintf(stderr, "[acnh] aspect to the cameras: %u layers, not read\n", n); return; }
    unsigned done = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t layer, proj, pvt; memcpy(&layer, (void *)(uintptr_t)(layers + 8ull * i), 8);
        if (!layer) continue;
        memcpy(&proj, (void *)(uintptr_t)(layer + 0x80), 8);
        if (!proj) continue;
        memcpy(&pvt, (void *)(uintptr_t)proj, 8);
        if (pvt != vt + 0x10) continue;
        float r[4]; memcpy(r, (void *)(uintptr_t)(layer + 0x30), sizeof r);
        float want = a > 0 ? a : (r[3] - r[1] > 0 ? (r[2] - r[0]) / (r[3] - r[1]) : 0);
        if (!(want > 0)) continue;
        _Atomic(uint32_t) *aspect = (_Atomic(uint32_t) *)(uintptr_t)(proj + 0xb0);
        _Atomic(uint8_t) *dirty = (_Atomic(uint8_t) *)(uintptr_t)(proj + 0x8);
        atomic_store_explicit(aspect, aspect_float_bits(want), memory_order_relaxed);
        atomic_store_explicit(dirty, 1, memory_order_release);
        done++;
    }
    static unsigned last_n = ~0u, last_done = ~0u;
    if (n != last_n || done != last_done) fprintf(stderr, "[acnh] aspect %.4f to the cameras: %u of %u layers' perspective projections\n", a, done, n);
    last_n = n; last_done = done;
}

/* Diagnostic, off unless ACNH_ASPECT_TRACE=1 (2026-12-09: with 自适应 on the title's 3D kept 16:9 while the window was
   4.88:1, so the picture was stretched): each aspect site first goes through a counter that adds 1 and keeps the
   projection the site writes (data page +0x200 + 16 i: count, projection), then on to its stub. A thread logs, once a
   second, each site's count and its last projection's aspect (+0xb0) and dirty flag (+0x8), to find out when the game
   hands a projection its ratio. */
#define ACNH_TRACE_SLOT 0x200
static uint8_t *acnh_trace_page;
static void *acnh_aspect_trace_loop(void *arg) {
    (void)arg;
    uint64_t last[3] = {0};
    for (unsigned tick = 0;; tick++) {
        sleep(1);
        char line[400]; int n = snprintf(line, sizeof line, "[acnh] aspect trace: ratio slot %.4f;", runtime_aspect_now());
        int changed = 0;
        for (int i = 0; i < 3; i++) {
            uint64_t c, p; memcpy(&c, acnh_trace_page + ACNH_TRACE_SLOT + 16 * i, 8); memcpy(&p, acnh_trace_page + ACNH_TRACE_SLOT + 16 * i + 8, 8);
            float a = 0; uint8_t d = 0;
            if (p && !(p & 7)) { memcpy(&a, (void *)(uintptr_t)(p + 0xb0), 4); d = *(uint8_t *)(uintptr_t)(p + 8); }
            n += snprintf(line + n, sizeof line - n, " site %d: %llu calls (+%llu), projection %#llx aspect %.4f dirty %u;",
                          i, (unsigned long long)c, (unsigned long long)(c - last[i]), (unsigned long long)p, a, d);
            changed |= c != last[i]; last[i] = c;
        }
        if (changed || tick % 10 == 0) fprintf(stderr, "%s\n", line);
    }
    return NULL;
}
static void acnh_aspect_trace_install(Module *m) {
    const char *e = getenv("ACNH_ASPECT_TRACE");
    if (!e || strcmp(e, "1")) return;
    static const uint64_t sites[] = {0x1513cc0, 0x3db3654, 0x3db3830};
    static const unsigned proj[] = {21, 0, 20};   /* the register holding the projection at each site (main.dis) */
    uint64_t data_off = (m->file_size + 0x3fff) & ~0x3fffULL, stubs = (m->text_end + 15) & ~15ULL, at = stubs + 3 * ASPECT_STUB;
    uint64_t page_end = (m->text_end + 0x3fff) & ~0x3fffULL;
    if (at + 3 * 48 > page_end || data_off + ACNH_TRACE_SLOT + 48 > m->size) { fprintf(stderr, "[acnh] aspect trace: no room\n"); return; }
    for (unsigned i = 0; i < 3 * 48; i++) if (m->base[at + i]) { fprintf(stderr, "[acnh] aspect trace: padding in use\n"); return; }
    for (unsigned i = 0; i < 3; i++) {
        uint32_t got; memcpy(&got, m->base + sites[i], 4);
        if (got != aspect_b(sites[i], stubs + ASPECT_STUB * i)) { fprintf(stderr, "[acnh] aspect trace: site +%#llx has no stub\n", (unsigned long long)sites[i]); return; }
    }
    for (unsigned i = 0; i < 3; i++) {
        uint64_t t = at + 48 * i, c = ACNH_TRACE_SLOT + 16 * i, p = c + 8;
        uint32_t code[12] = {
            0xf81f0fea,                                   /* str x10, [sp, #-16]! */
            0xf90007eb,                                   /* str x11, [sp, #8] */
            aspect_adrp(10, t + 8, data_off),             /* adrp x10, <data page> */
            0xf9400000u | (uint32_t)(c / 8) << 10 | 10 << 5 | 11,   /* ldr x11, [x10, #count] */
            0x9100056b,                                   /* add x11, x11, #1 */
            0xf9000000u | (uint32_t)(c / 8) << 10 | 10 << 5 | 11,   /* str x11, [x10, #count] */
            0xf9000000u | (uint32_t)(p / 8) << 10 | 10 << 5 | proj[i],   /* str x<proj>, [x10, #projection] */
            0xf94007eb,                                   /* ldr x11, [sp, #8] */
            0xf84107ea,                                   /* ldr x10, [sp], #16 */
            aspect_b(t + 36, stubs + ASPECT_STUB * i),    /* b <the site's stub> */
            0, 0};
        uint32_t jump = aspect_b(sites[i], t);
        if (!code[2] || !code[9] || !jump) { fprintf(stderr, "[acnh] aspect trace: out of range\n"); return; }
        memcpy(m->base + t, code, sizeof code);
        memcpy(m->base + sites[i], &jump, 4);
    }
    acnh_trace_page = m->base + data_off;
    pthread_t th; pthread_create(&th, NULL, acnh_aspect_trace_loop, NULL); pthread_detach(th);
    fprintf(stderr, "[acnh] aspect trace on: 3 sites counted (counters at +%#llx)\n", (unsigned long long)at);
}
#endif
/* The game's own resolution table (3.0.3): main+0x4076728 holds 960x540, 1280x720, 1600x900, 1920x1080, 2560x1440 and
   3840x2160 as float pairs. Every frame main+0x1527ebc picks entry 3 (console) or 1 (handheld) for the 3D views' render
   scale (the entry over the framebuffer's size) and the display buffer's crop; the framebuffer itself is made at start from
   the platform config's sizes, fixed 1920x1080 immediates. A resolution is one entry everywhere: the create arg's display
   size (main+0x5c9b78), the platform config's static display size (slot 7, +0x5cdd14) and slot 3's size (+0x5cdcc0), the
   layouts' DrawInfo framebuffer size as floats and integers (+0x31cee58, +0x31cee98), and the console mode's entry 3 of the
   table copy below (its index is left alone), so the framebuffer is made at that size and the 3D draws it at scale 1. Read at start: graphics-resolution.txt (the
   settings panel, the next launch) or ACNH_RESOLUTION=<entry 0..5> first. The sites are the ones NXNative's notes on this
   game list for its screen shape (dm/games/01006F8002326000/patches.py, MIT; none of its code is used); each word is checked
   to be the original before it is changed. */
#if ACNH_VERSION_RAW == 2228224
static const unsigned acnh_res_sizes[6][2] = {{960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
static int acnh_res_entry = 3;   /* the entry in force: 3, the game's 1920x1080, unless one was chosen */
static uint32_t movz_w(unsigned rd, unsigned imm) { return 0x52800000u | imm << 5 | rd; }
static uint32_t movz_x(unsigned rd, unsigned imm) { return 0xd2800000u | imm << 5 | rd; }
static uint32_t movz_x16(unsigned rd, unsigned imm) { return 0xd2a00000u | imm << 5 | rd; }   /* lsl #16 */
static uint32_t movk_x32(unsigned rd, unsigned imm) { return 0xf2c00000u | imm << 5 | rd; }
static uint32_t movk_x48(unsigned rd, unsigned imm) { return 0xf2e00000u | imm << 5 | rd; }
static unsigned float_hi(float v) { uint32_t b; memcpy(&b, &v, 4); return b >> 16; }   /* every entry's low half is 0 */
static int acnh_res_pick(void) {   /* the Resolution row's entry: ACNH_RESOLUTION, else graphics-resolution.txt, else 3 */
    const char *e = getenv("ACNH_RESOLUTION"); char word[16];
    if (!e && runtime_setting_word("graphics-resolution.txt", word, sizeof word)) e = word;
    if (!e || !*e) return 3;
    char *end; long v = strtol(e, &end, 10);
    if (end == e || v < 0 || v > 5) { fprintf(stderr, "[acnh] resolution: \"%s\" is not an entry 0..5, 1920x1080\n", e); return 3; }
    return (int)v;
}
/* The start's entry: the framebuffers are made at it and the canvas never goes above it. With 自适应窗口分辨率 on
   (graphics-window-res.txt, the settings panel; TOTK_ASPECT and ACNH_RESOLUTION decide first) it is the smallest entry
   whose 16:9 size covers the largest screen both ways once widened or narrowed to its shape (as the Zelda games' canvas
   covers the window's pixels both ways, up to their start's swapchain), and at least the Resolution row's pick, so
   turning it off goes back to that pick. 3440x1440: 3840x2160. Mac only. */
static int acnh_res_wanted(void) {
    int k = acnh_res_pick();
#if TARGET_OS_OSX
    char word[16]; unsigned sw, sh;
    if (!getenv("ACNH_RESOLUTION") && !getenv("TOTK_ASPECT") && runtime_setting_word("graphics-window-res.txt", word, sizeof word)
        && !strncmp(word, "on", 2) && runtime_display_max_px(&sw, &sh)) {
        double need = sh > sw * 9.0 / 16 ? sh : sw * 9.0 / 16; int c = 5;
        for (int i = 0; i < 6; i++) if (acnh_res_sizes[i][1] >= need) { c = i; break; }
        if (c > k) { fprintf(stderr, "[acnh] resolution: 自适应窗口分辨率 on, framebuffers %ux%u to cover the screen %ux%u\n", acnh_res_sizes[c][0], acnh_res_sizes[c][1], sw, sh); k = c; }
    }
#endif
    return k;
}
/* The framebuffer pool's growth over 1920x1080 for entry k (12.8 bytes a pixel), page-rounded; 0 at or below 1080p. */
static uint64_t acnh_res_grow(int k) {
    uint64_t px = (uint64_t)acnh_res_sizes[k][0] * acnh_res_sizes[k][1], base = 1920ull * 1080;
    return px > base ? ((px - base) * 64 / 5 + 0xfff) & ~0xfffull : 0;
}
static uint32_t acnh_res_rt_pool(int k) {   /* the render-target pool for entry k: 0x4c00000 x the pixels over 1920x1080, whole MiB */
    uint64_t px = (uint64_t)acnh_res_sizes[k][0] * acnh_res_sizes[k][1], base = 1920ull * 1080;
    uint64_t n = px > base ? (0x4c00000ull * px / base + 0xfffff) & ~0xfffffull : 0x4c00000;
    return (uint32_t)n;
}
/* The canvas changes while the game runs (自适应窗口分辨率, as the Zelda games' runtime_output_canvas_set): the three
   readers of the resolution table (the create arg's display size main+0x5c9b58, slot 7's +0x5cdcf4, and the per-frame pick
   +0x1527ecc) read a copy of it on main's extra data page instead, and the pick keeps the console mode's entry 3 (its
   index also picks the 2048 shadow map at +0x1527fa8; any other index gives the handheld 1536). Entry 3 is the start's
   size, so the framebuffers are made at it; afterwards only entry 3 changes, never above that size, and the pick sets the
   3D render scale (the entry over the framebuffer) and the display buffer's crop from it, as the Switch does for its
   720p handheld mode in the same buffers. */
#define ACNH_RES_TABLE_SLOT 0x100   /* the table copy on the data page after main (aspect_math.h uses 56..80) */
static float *acnh_res_table;   /* the copy: 6 width / height float pairs */
static unsigned acnh_res_max_w = 1920, acnh_res_max_h = 1080;   /* the framebuffers' size: the start's */
static uint32_t adrp_to(unsigned rd, uint64_t pc, uint64_t target) {
    int64_t pages = (int64_t)(target >> 12) - (int64_t)(pc >> 12);
    return 0x90000000u | ((uint32_t)pages & 3) << 29 | ((uint32_t)(pages >> 2) & 0x7ffff) << 5 | rd;
}
static uint32_t add_imm(unsigned rd, unsigned rn, unsigned imm) { return 0x91000000u | imm << 10 | rn << 5 | rd; }
static int acnh_res_table_install(Module *m, int k) {
    uint64_t data_off = (m->file_size + 0x3fff) & ~0x3fffULL, at = data_off + ACNH_RES_TABLE_SLOT;
    if (at + 48 > m->size) { fprintf(stderr, "[acnh] resolution: no data page after main; the canvas cannot change while running\n"); return 0; }
    const float *orig = (const float *)(void *)(m->base + 0x4076728);
    for (int i = 0; i < 6; i++)
        if (orig[2 * i] != (float)acnh_res_sizes[i][0] || orig[2 * i + 1] != (float)acnh_res_sizes[i][1]) {
            fprintf(stderr, "[acnh] resolution: the table's entry %d is %gx%g, not %ux%u\n", i, orig[2 * i], orig[2 * i + 1], acnh_res_sizes[i][0], acnh_res_sizes[i][1]);
            return 0;
        }
    const struct { uint64_t at; uint32_t was; unsigned rd; } readers[] = {{0x5c9b58, 0xb001d569, 9}, {0x5cdcf4, 0xb001d549, 9}, {0x1527ecc, 0xf0015a6b, 11}};
    for (unsigned i = 0; i < 3; i++) {
        uint32_t a, b; memcpy(&a, m->base + readers[i].at, 4); memcpy(&b, m->base + readers[i].at + 4, 4);
        uint32_t add_was = add_imm(readers[i].rd, readers[i].rd, 0x728);
        if (a != readers[i].was || b != add_was || adrp_to(readers[i].rd, readers[i].at, 0x4076728) != a) {   /* the encoder rebuilds the original */
            fprintf(stderr, "[acnh] resolution: +%#llx is %08x %08x, not %08x %08x\n", (unsigned long long)readers[i].at, a, b, readers[i].was, add_was); return 0; }
    }
    float *copy = (float *)(void *)(m->base + at);
    memcpy(copy, orig, 48);
    copy[6] = (float)acnh_res_sizes[k][0]; copy[7] = (float)acnh_res_sizes[k][1];   /* entry 3: the start's size */
    for (unsigned i = 0; i < 3; i++) {
        uint32_t w[2] = {adrp_to(readers[i].rd, readers[i].at, at), add_imm(readers[i].rd, readers[i].rd, (unsigned)(at & 0xfff))};
        memcpy(m->base + readers[i].at, w, 8);
    }
    acnh_res_table = copy; acnh_res_max_w = acnh_res_sizes[k][0]; acnh_res_max_h = acnh_res_sizes[k][1];
    return 1;
}
static void acnh_res_table_back(void) { acnh_res_table[6] = 1920; acnh_res_table[7] = 1080; acnh_res_max_w = 1920; acnh_res_max_h = 1080; }
static void acnh_resolution_install(Module *m) {
    int k = acnh_res_wanted();
    if (!acnh_res_table_install(m, k)) { fprintf(stderr, "[acnh] resolution: the game's 1920x1080 kept\n"); return; }
    if (k == 3) { fprintf(stderr, "[acnh] resolution 1920x1080 (the canvas can change while running, up to that size)\n"); return; }
    unsigned w = acnh_res_sizes[k][0], h = acnh_res_sizes[k][1];
    const struct { uint64_t at; uint32_t was, now; } sites[] = {
        {0x5c9b78, 0x52808708, movz_w(8, h)}, {0x5c9b7c, 0x5280f009, movz_w(9, w)},                  /* create arg +0x60 */
        {0x5cdd14, 0x52808709, movz_w(9, h)}, {0x5cdd18, 0x5280f008, movz_w(8, w)},                  /* slot 7 */
        {0x5cdcc0, 0xd280f008, movz_x(8, w)}, {0x5cdcc4, 0xf2c08708, movk_x32(8, h)},                /* slot 3 +0x14 */
        {0x31cee58, 0xd2a89e18, movz_x16(24, float_hi((float)w))}, {0x31cee60, 0xf2e890f8, movk_x48(24, float_hi((float)h))},   /* DrawInfo +0x108 */
        {0x31cee98, 0xd280f008, movz_x(8, w)}, {0x31cee9c, 0xf2c08708, movk_x32(8, h)},              /* DrawInfo +0x138 */
        /* The render targets' GPU pool: create arg +0xa8, 0x4c00000 at 1920x1080 (the physical and virtual pools of that
           size, TOTK_POOL_LOG / vpool), host memory. Its allocator (main+0x3867170, 64 KiB blocks) returned 0 at 2560x1440
           (main+0x3849414, then the fault at +0x38497e0), so it takes the pixels' ratio, in MiB. */
        {0x5c9b90, 0x52a0980a, 0x52a0000au | acnh_res_rt_pool(k) >> 16 << 5},
    };
    enum { N = sizeof sites / sizeof *sites };
    /* The framebuffers' memory pool (the second pool the game makes, inside FWGfxSystem) is 12.8 bytes a pixel: 0x1950000 at
       1920x1080, 0x2d00000 at 2560x1440 (TOTK_POOL_LOG, both runs). It comes out of cSys, whose size is the first entry of
       the game's heap size table (main+0x404d658: cSys 0xa8df000, cGfx, cRes, cSnd, cScene, cDbg); AppSysHeap takes what cSys
       has left (size 0, main+0x6ba760), so at 2K it kept 0x1d58 bytes and the next 0x2640-byte allocation returned 0
       (TOTK_CRASH_HEAPS at the crash, main+0x37c6a10). cSys grows by the pool's growth, and the memory reported to the game
       by the same (runtime_output_res_extra_bytes): no other heap gets less. */
    uint64_t grow = acnh_res_grow(k), rt_grow = acnh_res_rt_pool(k) - 0x4c00000ull;
    if (grow) {
        uint64_t was[2]; memcpy(was, m->base + 0x404d658, 16);
        if (was[0] != 0xa8df000 || was[1] != 0x9900000) { fprintf(stderr, "[acnh] resolution: the heap size table is %#llx %#llx, not cSys 0xa8df000 cGfx 0x9900000; the game's 1920x1080 kept\n", (unsigned long long)was[0], (unsigned long long)was[1]); acnh_res_table_back(); return; }
    }
    for (unsigned i = 0; i < N; i++) {
        uint32_t got; memcpy(&got, m->base + sites[i].at, 4);
        if (got != sites[i].was) { fprintf(stderr, "[acnh] resolution: +%#llx is %08x, not %08x; the game's 1920x1080 kept\n", (unsigned long long)sites[i].at, got, sites[i].was); acnh_res_table_back(); return; }
    }
    for (unsigned i = 0; i < N; i++) memcpy(m->base + sites[i].at, &sites[i].now, 4);
    if (grow) { uint64_t now[2] = {0xa8df000 + grow, 0x9900000 + rt_grow}; memcpy(m->base + 0x404d658, now, 16);
        fprintf(stderr, "[acnh] resolution: cSys heap %#llx (+%llu KiB for the framebuffers), cGfx heap %#llx (+%llu KiB for the render-target pool)\n",
                (unsigned long long)now[0], (unsigned long long)(grow >> 10), (unsigned long long)now[1], (unsigned long long)(rt_grow >> 10)); }
    acnh_res_entry = k;
    fprintf(stderr, "[acnh] resolution: render-target pool %#x\n", acnh_res_rt_pool(k));
    fprintf(stderr, "[acnh] resolution %ux%u: the game's own table entry %d (framebuffer, layouts and 3D at that size; %u sites)\n", w, h, k, N);
}
#endif
void runtime_game_patches(Module *m) {
    runtime_survey_init(m);
#if ACNH_VERSION_RAW == 2228224
    acnh_aspect_install(m);
    acnh_aspect_trace_install(m);
    acnh_band_install(m);
    acnh_band_set(runtime_aspect_now());
    acnh_resolution_install(m);
#endif
#if ACNH_VERSION_RAW == 458752
    acnh_ctx_lock_install(m);
    acnh_draw_hook_install(m);
    acnh_ui_patch_install(m);
#endif
    fprintf(stderr,"[acnh] verified main mapped at %p\n", (void *)m->base);
}
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
#if ACNH_VERSION_RAW == 2228224
uint64_t runtime_output_res_extra_bytes(void) { static int k = -1; if (k < 0) k = acnh_res_wanted(); return acnh_res_grow(k) + acnh_res_rt_pool(k) - 0x4c00000ull; }   /* services.c app_pool: cSys's and cGfx's growth */
#else
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
#endif
#if ACNH_VERSION_RAW == 2228224
uint64_t runtime_output_size_current(void) {   /* the canvas now: entry 3 of the table copy */
    if (!acnh_res_table) return (uint64_t)acnh_res_sizes[acnh_res_entry][1] << 32 | acnh_res_sizes[acnh_res_entry][0];
    uint64_t pair = atomic_load((_Atomic uint64_t *)(void *)(acnh_res_table + 6)); float f[2]; memcpy(f, &pair, 8);
    return (uint64_t)(unsigned)f[1] << 32 | (unsigned)f[0];
}
int runtime_acnh_resolution(void) { return acnh_res_entry; }
int runtime_acnh_canvas_max(unsigned *w, unsigned *h) { if (!acnh_res_table) return 0; *w = acnh_res_max_w; *h = acnh_res_max_h; return 1; }
int runtime_acnh_canvas_set(unsigned w, unsigned h, int message);
int runtime_acnh_canvas_reset(void) {
    if (!acnh_res_table) return 0;
    int k = acnh_res_pick(); unsigned w = acnh_res_sizes[k][0], h = acnh_res_sizes[k][1];
    if (w > acnh_res_max_w || h > acnh_res_max_h) { w = acnh_res_max_w; h = acnh_res_max_h; }
    return runtime_acnh_canvas_set(w, h, 0);
}
/* The canvas at w x h (at most the start's size): entry 3 of the table copy, which the game's per-frame pick reads.
   message: also push nn::oe "operation mode changed" (30), as the Zelda games do to have the game lay out again. */
int runtime_acnh_canvas_set(unsigned w, unsigned h, int message) {
    if (!acnh_res_table || w < 640 || h < 360 || w > acnh_res_max_w || h > acnh_res_max_h) return 0;
    float f[2] = {(float)w, (float)h}; uint64_t pair; memcpy(&pair, f, 8);
    atomic_store((_Atomic uint64_t *)(void *)(acnh_res_table + 6), pair);
    if (message) runtime_oe_push_message(30);
    fprintf(stderr, "[acnh] canvas %ux%u (framebuffers %ux%u)%s\n", w, h, acnh_res_max_w, acnh_res_max_h, message ? ", operation mode message pushed" : "");
    return 1;
}
#else
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_acnh_resolution(void) { return 3; }
int runtime_acnh_canvas_max(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_acnh_canvas_reset(void) { return 0; }
int runtime_acnh_canvas_set(unsigned w, unsigned h, int message) { (void)w; (void)h; (void)message; return 0; }
#endif
int runtime_output_res_toggle(void) { return 0; }
int runtime_output_mode_cycle(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }
#if ACNH_VERSION_RAW != 2228224   /* 1.2.1 / 3.0.1: no aspect sites found; the game's own 16:9 */
float runtime_aspect_now(void) { return 0; }
void runtime_aspect_view(double w, double h) { (void)w; (void)h; }
int runtime_aspect_fit(int on) { (void)on; return 0; }
float runtime_aspect_ratio(void) { return 0; }
int runtime_aspect_set_ratio(float r) { (void)r; return 0; }
void runtime_aspect_changed(float a) { (void)a; }
#endif
#elif defined(GAME_KIRBY)
/* Frame rate and resolution settings (main 1.0.0, build id D9BA7DB72FFAFECD07F5F5535DEC05734E59BCE1), switchable while
   the game runs (keys 3 and 4, the Settings menu) and kept in the app's preferences.

   Frame rate. Kirby's main loop (the function that returns to main+0x532e30 after a frame's render) paces itself in
   main+0x5330d0..0x5331c4: it reads a pacing mode ([x19+0x60], 0 / 1 / 2) and turns it into a frame length in 60 Hz
   periods, w22 = [x19+0x64] * [x19+0x10 / +0x24 / +0x3c]. All three paths meet at main+0x53311c, where a wait loop
   starts: nn::os::GetSystemTick, the time since the frame began ([x19+0x50]) in periods of 16,666,666 ns (0xfe502a),
   and nn::os::SleepThread(10 us) until w22 periods have passed. Shipping gameplay runs with w22 = 2, 30 fps.
   The loop's first instruction after that call (main+0x533120, ldr x8, [x19, #0x50]) now branches to a veneer in main's
   text padding that caps w22 at the host's frame-length word (1 = 60 fps; 0 = no cap, shipping), then runs the replaced
   load and returns, so every pacing mode is capped the same way and the game's own GetSystemTick call stays in place. Found by following the guest call chain of the frame's command-list calls (KIRBY_EVT_TRACE) to this
   function and its GetSystemTick / SleepThread imports. At 60 fps the game keeps real-time speed: measured by holding
   a direction for the same time at both settings (the Kirby port's pull request).

   Resolution. The render-target resize at main+0x744ba0 (x0 = the target set, w1 x w2 = the requested size, clamped to
   the set's maximum at +0x4c / +0x50) is entered through a second veneer: with the host's fixed-resolution word set,
   every request becomes the maximum, 1920x1080, so dynamic resolution never lowers it.

   Every replaced word is checked against the shipping instruction first. KIRBY_FPS60=0 installs nothing (shipping code
   only, no switching). KIRBY_FPS=30|60 and KIRBY_RES=dynamic|1080 override the saved choice at launch. */
typedef struct { uint64_t offset; uint32_t original, replacement; const char *what; } GamePatch;

enum { FPS_SITE = 0x533120, FPS_BACK = 0x533124,
       RES_SITE = 0x744bac, RES_BACK = 0x744bb0,
       TEXT_END = 0x808ac0, VENEER_FPS = 0x808b00, VENEER_RES = 0x808b40, PADDING_END = 0x809000 };

uint64_t dm_nvn_frame_count(void);
static volatile uint32_t *g_settings;   /* [0] frame length in 60 Hz units (0 = shipping), [1] fixed resolution */
static int g_installed;

static uint32_t a64_b(uint64_t pc, uint64_t to) { return 0x14000000u | (uint32_t)(((int64_t)(to - pc) >> 2) & 0x3ffffff); }
static uint32_t a64_cbz_w(unsigned rt, uint64_t pc, uint64_t to) { return 0x34000000u | (uint32_t)((((int64_t)(to - pc) >> 2) & 0x7ffff) << 5) | rt; }
static uint32_t a64_ldr_w(unsigned rt, unsigned rn, unsigned off) { return 0xb9400000u | (off / 4) << 10 | rn << 5 | rt; }
static int a64_adrp(unsigned rd, uint64_t pc, uint64_t to, uint32_t *out) {
    int64_t d = ((int64_t)(to & ~0xfffull) - (int64_t)(pc & ~0xfffull)) >> 12;
    if (d < -(1 << 20) || d >= (1 << 20)) return 0;
    *out = 0x90000000u | (uint32_t)(d & 3) << 29 | (uint32_t)((d >> 2) & 0x7ffff) << 5 | rd; return 1;
}

static void check(Module *m, uint64_t off, uint32_t want, const char *what) {
    uint32_t word; memcpy(&word, m->base + off, 4);
    if (word != want) {
        fprintf(stderr, "[kirby] main+%#llx: found %08x, expected %08x (%s)\n", (unsigned long long)off, word, want, what);
        runtime_fail("Kirby game patch: main is not the supported 1.0.0 build");
    }
}
static void put(Module *m, uint64_t off, uint32_t word) { memcpy(m->base + off, &word, 4); }

/* The settings words: a host page within ADRP range (+-4 GiB) of main's text, so the veneers can read it directly. */
static volatile uint32_t *settings_page(Module *m) {
    uint64_t text = (uint64_t)(uintptr_t)m->base;
    for (uint64_t step = 1; step <= 64; step++) {
        uint64_t hint = ((text + m->size + 0xffffff) & ~0xffffffull) + step * 0x4000000ull;
        void *p = mmap((void *)(uintptr_t)hint, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) continue;
        uint32_t probe;
        if (a64_adrp(9, text + VENEER_FPS, (uint64_t)(uintptr_t)p, &probe) && a64_adrp(9, text + VENEER_RES, (uint64_t)(uintptr_t)p, &probe)) return p;
        munmap(p, 0x4000);
    }
    return NULL;
}

static int pref_int(const char *key, int fallback) {
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8); Boolean ok = false;
    CFIndex v = CFPreferencesGetAppIntegerValue(k, kCFPreferencesCurrentApplication, &ok); CFRelease(k);
    return ok ? (int)v : fallback;
}
static void pref_set(const char *key, int value) {
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8); CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    CFPreferencesSetAppValue(k, n, kCFPreferencesCurrentApplication); CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
    CFRelease(n); CFRelease(k);
}

static void install(Module *m) {
    const uint64_t text = (uint64_t)(uintptr_t)m->base;
    if (m->text_end > TEXT_END || PADDING_END > m->ro_off) runtime_fail("Kirby game patch: no text padding for the veneers");
    for (uint64_t o = VENEER_FPS; o < VENEER_RES + 0x20; o += 4) check(m, o, 0, "text padding (veneer space)");
    check(m, FPS_SITE, 0xf9402a68, "limiter: ldr x8, [x19, #0x50] (wait loop, after GetSystemTick)");
    check(m, RES_SITE, 0x7100043f, "resize: cmp w1, #1");
    if (!(g_settings = settings_page(m))) runtime_fail("Kirby game patch: no settings page within reach of main");
    const uint64_t set = (uint64_t)(uintptr_t)g_settings; const unsigned lo = (unsigned)(set & 0xfff);
    uint32_t adrp;
    /* frame rate: w9 = units; if set, w22 = min(w22, w9); then the replaced load and back into the loop
       (x9 is free here: the GetSystemTick call before it clobbers it and the loop reloads it; x0 holds the tick) */
    a64_adrp(9, text + VENEER_FPS, set, &adrp);
    const uint32_t fps[] = {adrp, a64_ldr_w(9, 9, lo), a64_cbz_w(9, text + VENEER_FPS + 8, text + VENEER_FPS + 0x14),
                            0x6b0902df /* cmp w22, w9 */, 0x1a96c136 /* csel w22, w9, w22, gt */,
                            0xf9402a68 /* ldr x8, [x19, #0x50] */, a64_b(text + VENEER_FPS + 0x18, text + FPS_BACK)};
    for (unsigned i = 0; i < sizeof fps / 4; i++) put(m, VENEER_FPS + 4 * i, fps[i]);
    /* resolution: w9 = fixed; if set, w1 / w2 = the set's maximum width / height; then the original cmp w1, #1 */
    a64_adrp(9, text + VENEER_RES, set, &adrp);
    const uint32_t res[] = {adrp, a64_ldr_w(9, 9, lo + 4), a64_cbz_w(9, text + VENEER_RES + 8, text + VENEER_RES + 0x14),
                            a64_ldr_w(1, 0, 0x4c), a64_ldr_w(2, 0, 0x50), 0x7100043f /* cmp w1, #1 */,
                            a64_b(text + VENEER_RES + 0x18, text + RES_BACK)};
    for (unsigned i = 0; i < sizeof res / 4; i++) put(m, VENEER_RES + 4 * i, res[i]);
    put(m, FPS_SITE, a64_b(text + FPS_SITE, text + VENEER_FPS));
    put(m, RES_SITE, a64_b(text + RES_SITE, text + VENEER_RES));
    g_installed = 1;
}

int runtime_kirby_fps(void) { return g_installed && g_settings[0] == 1 ? 60 : 30; }
int runtime_kirby_min_interval(void) { return g_installed && runtime_kirby_fps() == 30 ? 2 : 0; }
int runtime_kirby_fixed_res(void) { return g_installed && g_settings[1]; }
int runtime_kirby_settings_available(void) { return g_installed; }
void runtime_kirby_set_fps(int fps) {
    if (!g_installed) return;
    g_settings[0] = fps == 60 ? 1 : 0; pref_set("KirbyFrameRate", fps == 60 ? 60 : 30);
    fprintf(stderr, "[kirby] F%llu frame rate %d fps\n", (unsigned long long)dm_nvn_frame_count(), fps == 60 ? 60 : 30);
}
void runtime_kirby_set_fixed_res(int on) {
    if (!g_installed) return;
    g_settings[1] = on != 0; pref_set("KirbyFixedResolution", on != 0);
    fprintf(stderr, "[kirby] F%llu resolution %s\n", (unsigned long long)dm_nvn_frame_count(), on ? "fixed 1920x1080" : "dynamic");
}

void runtime_game_patches(Module *m) {
    if (strcmp(m->name, "main")) runtime_fail("game patches expect the main module");
    fprintf(stderr, "[kirby] main mapped at %p\n", (void *)m->base);
    runtime_survey_init(m);
    const char *off = getenv("KIRBY_FPS60");
    if (off && !strcmp(off, "0")) { fprintf(stderr, "[kirby] game patches off (KIRBY_FPS60=0): shipping 30 fps, dynamic resolution\n"); return; }
    install(m);
    const char *f = getenv("KIRBY_FPS"), *r = getenv("KIRBY_RES");
    int fps = f && *f ? atoi(f) : pref_int("KirbyFrameRate", 60);
    int fixed = r && *r ? !strcmp(r, "1080") : pref_int("KirbyFixedResolution", 0);
    g_settings[0] = fps == 30 ? 0 : 1; g_settings[1] = fixed != 0;
    fprintf(stderr, "[kirby] frame rate %d fps, resolution %s (keys 3 / 4, Settings menu)\n", fps == 30 ? 30 : 60, fixed ? "fixed 1920x1080" : "dynamic");
}
void runtime_frame_step_pin(double ms) { (void)ms; }
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
/* Key 3: dynamic resolution <-> fixed 1920x1080. */
int runtime_output_mode_cycle(void) { runtime_kirby_set_fixed_res(!runtime_kirby_fixed_res()); return g_installed; }
/* Key 4: 60 <-> 30 fps (Kirby has no ultrawide sites). */
int runtime_aspect_toggle(void) { runtime_kirby_set_fps(runtime_kirby_fps() == 60 ? 30 : 60); return g_installed; }
float runtime_aspect_now(void) { return 0; }
#else
#if defined(GAME_ODYSSEY)
/* Odyssey 1.3.0 / 1.4.1 (the same executables): the render size patches below (key 3). Each site is checked against the
   original instruction before it is written, as CONTRIBUTING.md asks. Key 4 writes camera fields at the present instead
   (odyssey_aspect.c). */
void odyssey_aspect_install(const Module *main_module);
void odyssey_aspect_present(void);

/* Docked render size (TOTK_RENDER_RES=<w>x<h>; unset: render-res.txt of the overlay folder, else 1600x900 as shipped).
   Three places hold the docked size (disassembly 2026-10-22): main+0x4bf2a4 puts 1600 | 900 << 32 into the configuration
   of the object made at main+0x624460, from which the window and its three 1600x900 swapchain textures take their size
   (main+0x4bf32c -> main+0x94175c -> nvnTextureBuilderSetSize2D); main+0x4bf34c passes 1600 x 900 and 1280 x 720 to
   main+0x624ad0; main+0x4e27bc gives the window crop (main+0x94dfe0: 0, 0, w, h) 1600 x 900 when docked, 1280 x 720
   otherwise. Patching the last two alone laid the UI out for 1920x1080 on 1600x900 textures: the right of the picture was
   cut off. All docked values are replaced; each instruction is checked before any is written. */
static unsigned g_render_w, g_render_h;
/* Without TOTK_RENDER_RES the size comes from the overlay folder: scripts/make_render_res_overlay.py writes render-res.txt
   next to the scaled ProjectGraphicsQuality.szs, so the code sizes below and the data table always agree (the app carries
   both in its romfs-patches folder, TOTK_ROMFS_PATCHES; 0: neither). */
static const char *render_res_from_overlay(char *buf, size_t n, const char **from) {
    const char *dir = getenv("TOTK_ROMFS_PATCHES");
    if (dir && !strcmp(dir, "0")) return NULL;
    static char path[4096];
    snprintf(path, sizeof path, "%s/render-res.txt", dir && *dir ? dir : "extracted/" TOTK_GAME_DIR "/romfs-patches");
    FILE *f = fopen(path, "r"); if (!f) return NULL;
    char *r = fgets(buf, (int)n, f); fclose(f);
    if (!r) return NULL;
    buf[strcspn(buf, "\r\n")] = 0; *from = path;
    return buf;
}
/* The docked render size asked for, read once (0 = as shipped): patch_render_res and the memory sizes below use it, and
   services.c asks for the memory before the main module is patched. */
static int render_size(unsigned *w, unsigned *h, const char **from) {
    static int done; static unsigned sw, sh; static const char *src = "TOTK_RENDER_RES";
    if (!done) {
        done = 1;
        /* Not in the phone's code: the render size is a Mac setting (its settings window writes romfs-patches/
           render-res.txt), and the iOS export ran with the Mac's 2560x1440, so the iPad drew its 3D scene at that size
           once the key 3 cap was left out and froze at the menu (2026-11-21). As Zelda's game_patches_botw.c: Mac-only
           switches are ignored by the export, and the phone plays the game's own docked size. */
        if (TARGET_OS_IPHONE || getenv("TOTK_EXPORT_IOS")) { *w = 0; *h = 0; if (from) *from = "the game (phone)"; return 0; }
        const char *e = getenv("TOTK_RENDER_RES"); static char buf[32];
        if (!e) e = render_res_from_overlay(buf, sizeof buf, &src);
        if (e && *e && strcmp(e, "0") && strcmp(e, "1600x900")) {
            char tail;
            if (sscanf(e, "%ux%u%c", &sw, &sh, &tail) != 2 || sw < 640 || sh < 360 || sw > 3840 || sh > 2160)
                runtime_fail("TOTK_RENDER_RES must be <w>x<h> between 640x360 and 3840x2160");
        }
    }
    *w = sw; *h = sh; if (from) *from = src;
    return sw != 0;
}
/* Render targets come from a 100 MiB compressible pool (main+0x624b7c, inside a 170 MiB heap made at main+0x624b4c, both
   handed to main+0x983ab0). Its allocator (main+0x9a5440) returns NULL when no free block fits, and the frame buffer that
   wanted it then crashes reading +0x128 (main+0x9917f8). Measured on the title: a 3D scene of 2112x1188 fits, 2176x1224
   does not. Above 1920x1080 the pool grows with the scene area and the heap by the same amount; the application pool
   reported to the game grows with them (services.c). */
#define RT_POOL 0x6400000u
#define RT_HEAP 0xaa00000u
static uint32_t rt_pool_size(void) {
    unsigned w, h;
    if (!render_size(&w, &h, NULL) || (uint64_t)w * h <= 1920u * 1080u) return RT_POOL;
    /* 100 MiB holds a 2112x1188 scene and not 2176x1224, so the pool grows from that point with 8 % on top (2560x1440:
       160 MiB, which ran the Wooded Kingdom). The arena and memory heap below must grow by the same amount. */
    uint64_t pool = (uint64_t)RT_POOL * w * h * 108 / (2112u * 1188u * 100u);
    if (pool < RT_POOL) pool = RT_POOL;
    return (uint32_t)((pool + 0xffffff) & ~0xffffffULL);   /* 16 MiB steps; a movz with lsl 16 holds it */
}
uint64_t runtime_render_pool_extra(void) { return rt_pool_size() - RT_POOL; }
static void patch_rt_pool(Module *m) {
    uint32_t pool = rt_pool_size();
    if (pool == RT_POOL) return;
    uint32_t heap = RT_HEAP + (pool - RT_POOL);
    /* The game's whole memory heap is fixed too: nninitStartup asks for 0xc3000000 (main+0x4e321c, then
       nn::os::SetMemoryHeapSize), whatever the application pool is. Growing only the render target heap inside it left
       156 MiB less for the rest, and loading the Wooded Kingdom then failed an allocation (main+0x6af5dc) and stopped with
       an SDK Break; a bigger application pool alone did not change that. So it grows by the same amount, in the 2 MiB
       steps SetMemoryHeapSize takes. */
    uint32_t memheap = 0xc3000000u + ((pool - RT_POOL + 0x1fffffu) & ~0x1fffffu);
    /* nnMain also passes a fixed 0xc0c00000 to the root arena (main+0x4bf700 -> 0x941160 -> 0x9436d0 ->
       0x942da0 -> 0x955fa0 -> 0x9566a0). Growing SetMemoryHeapSize alone leaves this arena unchanged, so AglHeap
       takes the extra render memory from the rest of the game. Keep the original 36 MiB outside the arena. */
    uint32_t arena = 0xc0c00000u + (pool - RT_POOL);
    const struct { uint32_t off, shipped, value; } site[] = {
        {0x624b4c, 0x52a15400, 0x52a00000 | (heap >> 16) << 5 | 0},      /* mov w0, #heap */
        {0x624b7c, 0x52a0c808, 0x52a00000 | (pool >> 16) << 5 | 8},      /* mov w8, #pool */
        {0x4e321c, 0x52b86000, 0x52a00000 | (memheap >> 16) << 5 | 0},   /* mov w0, #memory heap size */
        {0x4bf714, 0x52b81808, 0x52a00000 | (arena >> 16) << 5 | 8},     /* mov w8, #root arena size */
    };
    for (size_t i = 0; i < sizeof site / sizeof *site; i++) {
        uint32_t word; memcpy(&word, m->base + site[i].off, 4);
        if (word != site[i].shipped) {
            fprintf(stderr, "[odyssey] render target pool main+%#x: found %08x expected %08x\n", site[i].off, word, site[i].shipped);
            runtime_fail("the render target pool size needs the instructions it replaces");
        }
    }
    for (size_t i = 0; i < sizeof site / sizeof *site; i++) memcpy(m->base + site[i].off, &site[i].value, 4);
    fprintf(stderr, "[odyssey] render target pool %u MiB (shipped 100), its heap %u MiB (shipped 170), memory heap %#x (shipped 0xc3000000), root arena %#x (shipped 0xc0c00000)\n",
            pool >> 20, heap >> 20, memheap, arena);
}
static void patch_render_res(Module *m) {
    const char *from; unsigned w, h;
    if (!render_size(&w, &h, &from)) return;
    enum { MOVZ_W, MOVZ_X, MOVK_X32 };
    static const struct { uint32_t off; unsigned rd, shipped, kind; int is_w; } site[] = {
        {0x4bf2a4, 9, 1600, MOVZ_X, 1}, {0x4bf2a8, 9, 900, MOVK_X32, 0},   // configuration: docked width | height << 32
        {0x4bf34c, 4, 1600, MOVZ_W, 1}, {0x4bf350, 5, 900, MOVZ_W, 0},     // main+0x624ad0: docked width, height
        {0x4e27bc, 3, 1600, MOVZ_W, 1}, {0x4e27c0, 4, 900, MOVZ_W, 0},     // window crop when docked
    };
    #define ENC(kind, rd, imm) ((kind) == MOVZ_W ? 0x52800000u : (kind) == MOVZ_X ? 0xd2800000u : 0xf2c00000u) | ((uint32_t)(imm) << 5) | (rd)
    for (size_t i = 0; i < sizeof site / sizeof *site; i++) {
        uint32_t word, want = ENC(site[i].kind, site[i].rd, site[i].shipped); memcpy(&word, m->base + site[i].off, 4);
        if (word != want) {
            fprintf(stderr, "[odyssey] render size main+%#x: found %08x expected %08x\n", site[i].off, word, want);
            runtime_fail("TOTK_RENDER_RES needs the instructions it replaces");
        }
    }
    /* The 3D scene is not set here: the game's dynamic resolution takes its largest docked size (1600x900) and its steps
       from SystemData/ProjectGraphicsQuality.szs, which scripts/make_render_res_overlay.py scales into a RomFS overlay.
       Setting the scene size in code instead (main+0x5efbb0 fixed, or main+0x5efc20 taking the requested side) drew light
       in blocks on the ground, because buffers sized for the largest step stayed 1600x900. */
    for (size_t i = 0; i < sizeof site / sizeof *site; i++) {
        uint32_t word = ENC(site[i].kind, site[i].rd, site[i].is_w ? w : h);
        memcpy(m->base + site[i].off, &word, 4);
    }
    #undef ENC
    g_render_w = w; g_render_h = h;
    fprintf(stderr, "[odyssey] docked render size %ux%u (shipped: 1600x900; from %s)\n", w, h, from);
#else
void runtime_game_patches(Module *main_module) {
    (void)main_module;
    fprintf(stderr, "[" GAME_LOG "] game patches: none (%s %s)\n", GAME_NAME, TOTK_GAME_VERSION);
#endif
}

#if defined(GAME_ODYSSEY)
/* Key 3 at a bigger render size: the 3D scene back to 1600x900 while playing, without a restart. The game's dynamic
   resolution picks the scene size each frame at main+0x5efc20 (called once, from main+0x6f144c): the smaller of the
   requested size (x2) and the limit (x0), written to x1, width then height. That leaf function is replaced by a call into
   odyssey_scene_pick, which does the same and then holds the result under a cap. A smaller scene inside the buffers
   sized for the largest step is how the game's own lower steps draw, so it stays clean. The window and the HUD stay at
   the patched size. */
static _Atomic uint32_t g_scene_cap, g_scene_pick;   /* width | height << 16; cap 0 = none */
/* Key 3's states: original 1600x900, the same with MetalFX, then native 1920x1080 and, at a bigger render size, native at
   that size. The game starts as shipped (3D 1600x900); window and HUD keep the patched size in every state, because they
   are only set when the game starts. */
enum { SCENE_ORIGINAL, SCENE_ORIGINAL_MFX, SCENE_1080, SCENE_MAX };
static int g_scene_mode = SCENE_ORIGINAL;
static int scene_states(void) { return g_render_w * g_render_h > 1920u * 1080u ? 4 : 3; }   /* SCENE_1080 is the max at 1080p */
static uint32_t scene_size(int mode) {
    return mode == SCENE_1080 && scene_states() == 4 ? 1920u | 1080u << 16 : mode >= SCENE_1080 ? g_render_w | g_render_h << 16 : 1600u | 900u << 16;
}
/* The shortcut box's key 3 line (frontend.m); NULL without a bigger render size (key 3 is then MetalFX on / off). */
const char *runtime_picture_name(void) {
    if (!g_render_w) return NULL;
    static char native[64];
    uint32_t s = scene_size(g_scene_mode);
    switch (g_scene_mode) {
    case SCENE_ORIGINAL: return TOTK_UI("原版 1600×900", "original 1600×900");
    case SCENE_ORIGINAL_MFX: return TOTK_UI("1600×900，MetalFX 放大到窗口", "1600×900, MetalFX to the window");
    default: snprintf(native, sizeof native, TOTK_UI("原生 %u×%u", "native %u×%u"), s & 0xffff, s >> 16); return native;
    }
}
static void odyssey_scene_pick(const int32_t *limit, int32_t *out, const int32_t *want) {
    int32_t w = want[0] < limit[0] ? want[0] : limit[0], h = want[1] < limit[1] ? want[1] : limit[1];
    uint32_t cap = atomic_load_explicit(&g_scene_cap, memory_order_relaxed);
    if (cap) { if (w > (int32_t)(cap & 0xffff)) w = (int32_t)(cap & 0xffff); if (h > (int32_t)(cap >> 16)) h = (int32_t)(cap >> 16); }
    out[0] = w; out[1] = h;
    atomic_store_explicit(&g_scene_pick, (uint32_t)w | (uint32_t)h << 16, memory_order_relaxed);
}
static void patch_scene_pick(Module *m) {
    static const uint32_t shipped[] = {   /* ldr w8,[x2]; ldr w9,[x0]; cmp; csel lt; str w8,[x1]; the same at +4; ret */
        0xb9400048, 0xb9400009, 0x6b09011f, 0x1a89b108, 0xb9000028, 0xb9400448, 0xb9400409, 0x6b09011f, 0x1a89b108, 0xb9000428, 0xd65f03c0};
    for (size_t i = 0; i < sizeof shipped / sizeof *shipped; i++) {
        uint32_t word; memcpy(&word, m->base + 0x5efc20 + 4 * i, 4);
        if (word != shipped[i]) {
            fprintf(stderr, "[odyssey] scene size pick main+%#zx: found %08x expected %08x\n", (size_t)(0x5efc20 + 4 * i), word, shipped[i]);
            runtime_fail("key 3 scene size needs the instructions it replaces");
        }
    }
    uint64_t target = (uint64_t)(uintptr_t)runtime_hle_wrap_named((void *)odyssey_scene_pick, "odyssey_scene_pick");
    const uint32_t veneer[2] = {0x58000051, 0xd61f0220};   /* ldr x17, #8; br x17 (the 8-byte target follows) */
    memcpy(m->base + 0x5efc20, veneer, sizeof veneer);
    memcpy(m->base + 0x5efc28, &target, sizeof target);
    /* SCENE_ORIGINAL until key 3; a render size picked in the settings window (the launcher sets ODYSSEY_SCENE_START=max,
       after PR #910) starts at that size instead */
    const char *start = getenv("ODYSSEY_SCENE_START");
    if (start && !strcmp(start, "max")) { g_scene_mode = scene_states() - 1; atomic_store(&g_scene_cap, 0); }
    else {
        static const unsigned sizes[][2] = {{1600,900},{1920,1080},{2240,1260},{2560,1440}};
        int choice = dm_gfx_opt_get(GX_RES);
        atomic_store(&g_scene_cap, 1600u | 900u << 16);
        if (choice >= 0 && choice < 4) runtime_scene_resolution_set(sizes[choice][0], sizes[choice][1]);
    }
}
int runtime_scene_resolution_max(unsigned *w, unsigned *h) {
    *w = g_render_w ? g_render_w : 1600; *h = g_render_h ? g_render_h : 900;
    return 1;
}
int runtime_scene_resolution(unsigned *w, unsigned *h) {
    uint32_t cap = atomic_load(&g_scene_cap);
    if (!cap) return runtime_scene_resolution_max(w, h);
    *w = cap & 0xffff; *h = cap >> 16; return 1;
}
int runtime_scene_resolution_set(unsigned w, unsigned h) {
    unsigned max_w, max_h; runtime_scene_resolution_max(&max_w, &max_h);
    if (w < 1600 || h < 900 || w > max_w || h > max_h || w * 9 != h * 16) {   /* said, not silent: the size stays as it was */
        fprintf(stderr, "[odyssey] settings: scene resolution %ux%u refused (canvas %ux%u%s)\n", w, h, max_w, max_h,
                w > max_w || h > max_h ? "; build_odyssey.py --render-res makes a bigger one" : "; 16:9 from 1600x900 up");
        return 0;
    }
    atomic_store(&g_scene_cap, w | h << 16);
    fprintf(stderr, "[odyssey] settings: scene resolution cap %ux%u (canvas %ux%u)\n", w,h,max_w,max_h);
    return 1;
}
/* Present thread: one line when the picked scene size changes (the first 40 changes, then every 500th), so a test log says
   which size the game draws after key 3. */
static void scene_log(void) {
    static uint32_t last; static unsigned changes;
    uint32_t now = atomic_load_explicit(&g_scene_pick, memory_order_relaxed);
    if (!now || now == last) return;
    last = now; changes++;
    if (changes <= 40 || changes % 500 == 0)
        fprintf(stderr, "[odyssey] 3D scene %ux%u (change %u)\n", now & 0xffff, now >> 16, changes);
}

void runtime_game_patches(Module *main_module) {
    patch_render_res(main_module);
    /* Not in the phone's code (TOTK_EXPORT_IOS, the iOS export, and the device itself): patch_scene_pick writes this
       process's address of odyssey_scene_pick into the game's text, and the export embeds that text, so the iPad jumped
       to a Mac address once a scene was built (about 20 s in; iPad 2026-11-21, x17 = 0x102bf92b0 in main+0x5efc28). Key 3
       is a Mac key anyway. As Zelda's game_patches_botw.c: the phone's code holds instructions, never host addresses. */
    int phone_code = TARGET_OS_IPHONE || getenv("TOTK_EXPORT_IOS") != NULL;
    if (g_render_w) { if (!phone_code) patch_scene_pick(main_module); patch_rt_pool(main_module); }
    fprintf(stderr, "[odyssey] game patches: %s\n", g_render_w ? phone_code ? "docked render size" : "docked render size, key 3 scene size" : "none");
    odyssey_aspect_install(main_module);
}
#endif
void runtime_frame_step_pin(double ms) { (void)ms; }
#if defined(GAME_ODYSSEY)
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; odyssey_aspect_present(); scene_log(); }   /* key 4, every present */
#else
void runtime_frame_step_update(uint64_t now_ns) { (void)now_ns; }
#endif
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
uint64_t runtime_output_size_current(void) { return (uint64_t)1080 << 32 | 1920; }
int runtime_output_res_toggle(void) { return 0; }
#if defined(GAME_ODYSSEY)
/* Key 3 (runtime/input.c). At a bigger render size: original 1600x900 -> with MetalFX -> native 1920x1080 -> native at that
   size. Without one: MetalFX upscaling of the picture to the window, on / off (the app starts it on, Odyssey Data/no-metalfx
   off). Odyssey draws its docked picture straight into the canvas the present shows: MetalFX works at the output stage
   (nvn_mtl.m output_upscale; nothing happens while the window is not bigger than the picture). */
#else
uint64_t runtime_render_pool_extra(void) { return 0; }
const char *runtime_picture_name(void) { return NULL; }
/* The scene is the game's own docked 1920x1080; the panel offers no other size. */
int runtime_scene_resolution_max(unsigned *w, unsigned *h) { *w = 1920; *h = 1080; return 1; }
int runtime_scene_resolution(unsigned *w, unsigned *h) { return runtime_scene_resolution_max(w, h); }
int runtime_scene_resolution_set(unsigned w, unsigned h) {
    if (w == 1920 && h == 1080) return 1;
    fprintf(stderr, "[" GAME_LOG "] settings: scene resolution %ux%u refused (the game's own 1920x1080 only)\n", w, h);
    return 0;
}
/* Key 3 (runtime/input.c): MetalFX upscaling of the picture to the window, on / off. */
#endif
int runtime_output_mode_cycle(void) {
    extern int mfxup_enabled(void);
    extern void dm_gfx_set_flag(const char *name, int value);
#if defined(GAME_ODYSSEY)
    if (g_render_w) {
        g_scene_mode = (g_scene_mode + 1) % scene_states();
        atomic_store(&g_scene_cap, g_scene_mode == scene_states() - 1 ? 0 : scene_size(g_scene_mode));   /* the largest: no cap */
        dm_gfx_set_flag("mfx_output", g_scene_mode == SCENE_ORIGINAL_MFX);
        dm_gfx_set_flag("mfx_upscale", g_scene_mode == SCENE_ORIGINAL_MFX);
        fprintf(stderr, "[odyssey] key 3: %s\n", runtime_picture_name());
        return 1;
    }
#endif
    int next = !mfxup_enabled();
    dm_gfx_set_flag("mfx_output", next);
    dm_gfx_set_flag("mfx_upscale", next);
#if defined(GAME_ODYSSEY)
    fprintf(stderr, "[odyssey] key 3: %s\n", next ? "MetalFX upscales the picture to the window" : "MetalFX off");
#else
    fprintf(stderr, "[" GAME_LOG "] key 3: %s\n", next ? "MetalFX upscales the picture to the window" : "MetalFX off");
#endif
    return 1;
}
#if defined(GAME_ODYSSEY)
#else

/* Key 4 (aspect ratio): not available until the game's camera projections are found and verified. */
float runtime_aspect_ratio(void) { return 0; }
float runtime_aspect_start(void) { return 0; }
int runtime_aspect_set_ratio(float ratio) { (void)ratio; return 0; }
float runtime_aspect_now(void) { return 0; }
int runtime_aspect_step(void) { return -1; }
void runtime_aspect_view(double w, double h) { (void)w; (void)h; }
int runtime_aspect_toggle(void) { return 0; }
#endif
#endif
#endif
