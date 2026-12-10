#if defined(GAME_SSBU) || defined(GAME_TMNT)
/* Live map survey for the selected TOTK version. No arbitrary memory writes and no raw position pokes.
   Offset leads: aquacluck/totk-lotuskit 59dcfcc; independently checked against our main in
   analysis/continuous-survey-entry-named.c. forceSetMatrix routes through the physics component,
   or queues a next transform, unlike merely changing the actor's displayed position.
   Only called after the actual game frame-end GPU wait, never from the input file thread. */
#endif
#include "world_survey.h"
#if defined(GAME_SSBU) || defined(GAME_TMNT)
#include "game_version.h"
#include <ctype.h>
#include <limits.h>
#include <mach/mach.h>
#include "mach_vm_compat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#else
#if defined(GAME_ALC) || defined(GAME_DREAD)
#else
#if defined(GAME_ACNH)
#include <stdio.h>
#include <string.h>
#elif defined(GAME_KIRBY)
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <mach/mach.h>
#endif
#endif
#endif

#if defined(GAME_SSBU) || defined(GAME_TMNT)
/* Breath of the Wild 1.6.0: no frame-end hook (the survey sync object is never found, see runtime_survey_sync), so
   "survey pos" reads and "survey move" writes the player's position from the command thread. The pointer chains from
   main's data segment are the ones Bloom (Swiffy22) found for 1.6.0 (the botw-save-state tool uses them); the code is
   our own. Chains: Havok position = [[[main+0x2d37af0]+0xf0]+0xd28]+0x5e0 (float xyz);
                    world matrix   = [[main+0x2ca1140]+0x60]+0x398 (3x4 row-major, translation at [3], [7], [11]);
                    camera         = [[main+0x2ce1090]+0x60]+0x20 {position, look-at, up, fovy, ?, aspect}.
   Writing those two is not enough: the actor and the Havok object keep a dozen more copies of the position (feet,
   previous positions, swept transforms), so a move shifts every copy near the player by the same offset ("survey scan"
   lists them). A far place is not loaded, and the player freezes there; the move is therefore a flight at a speed the
   streaming keeps up with (2 m per frame worked, 8 m did not): survey move <tag> X Y Z <frames>, 1200 frames for 2.3 km.
   Verified on the Mac 2026-10-21 (5 m step: walks, camera follows; Hebra to Oman Au shrine: lands, in control). */
#else
#if defined(GAME_ALC)
/* The TotK world survey reads TotK's actor and scene structures; Astral Chain has none of them. Commands are refused. */
#elif defined(GAME_DREAD)
/* The TotK world survey reads TotK's actor and scene structures; Metroid Dread has none of them. Commands are refused. */
#else
#if defined(GAME_ACNH) || defined(GAME_KIRBY)
/* The TotK world survey reads TotK's actor and scene structures; Kirby has none of them. One Kirby diagnostic instead:
   "memdump <path>" writes main's writable data and bss (main+data_off .. main+size) to <path>, so two dumps can be
   compared to find the game state that changed between them. */
#else
/* The TotK world survey reads TotK's actor and scene structures; Bayonetta 3 has none of them. Commands are refused. */
#endif
#endif
#endif
_Atomic int runtime_survey_pending;
#if defined(GAME_SSBU) || defined(GAME_TMNT)
const int32_t runtime_survey_sync[2] = {0, -1};   /* read by hle_nvn.c only once the survey found the system object, which it never does here */
void runtime_survey_tick(uint64_t frame) { (void)frame; }
void runtime_survey_cancel_user(void) { }
void runtime_survey_init(Module *m) {
    (void)m;
    if (getenv("TOTK_SURVEY")) runtime_fail("survey: only Breath of the Wild 1.6.0 has the player position chains");
}
int runtime_survey_command(const char *line) { (void)line; return 0; }
#else
const int32_t runtime_survey_sync[2] = {0, -1};   /* read by hle_nvn.c only while a survey is pending, which never happens here */
#if defined(GAME_ALC) || defined(GAME_DREAD)
void runtime_survey_init(Module *main_module) { (void)main_module; }
int runtime_survey_command(const char *line) { (void)line; return 0; }
#else
#if defined(GAME_ACNH)
static Module *survey_main;
uint64_t dm_nvn_frame_count(void);
void runtime_survey_init(Module *main_module) { survey_main = main_module; }
/* "pin32 <value> <main offset> <offset>...": resolve the address as memchain does and keep writing the 32-bit value
   there every 2 ms (an A/B test of one game variable). */
#include <pthread.h>
#include <unistd.h>
static struct { volatile uint32_t *at; uint32_t v; } pins[8]; static int npins;
static void *pin_thread(void *arg) { (void)arg; for (;;) { for (int i = 0; i < npins; i++) *pins[i].at = pins[i].v; usleep(2000); } return NULL; }
static uint64_t chain_addr(const unsigned long long *off, int n) {
    uint64_t p = (uint64_t)(uintptr_t)survey_main->base + off[0];
    for (int i = 1; i < n; i++) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)p, 8); if (!v) return 0; p = v + off[i]; }
    return p;
}
int runtime_survey_command(const char *line) {
    if (!strncmp(line, "pin32 ", 6) && survey_main && npins < 8) {
        unsigned long long v, off[8]; int n = 0, used = 0, u;
        if (sscanf(line + 6, "%llx%n", &v, &used) != 1) return 1;
        const char *q = line + 6 + used;
        while (n < 8 && sscanf(q, " %llx%n", &off[n], &u) == 1) { q += u; n++; }
        uint64_t a = n ? chain_addr(off, n) : 0; if (!a) return 1;
        pins[npins].at = (volatile uint32_t *)(uintptr_t)a; pins[npins].v = (uint32_t)v;
        if (npins++ == 0) { pthread_t t; pthread_create(&t, NULL, pin_thread, NULL); pthread_detach(t); }
        fprintf(stderr, "[kirby] pin32 F%llu %#llx at %#llx\n", (unsigned long long)dm_nvn_frame_count(), v, (unsigned long long)a);
        return 1;
    }
    /* "memchain <path> <len> <main offset> <offset>...": p = main+<main offset>; each further offset is p = *(u64 *)p + offset;
       then <len> bytes at p go to <path>. */
    if (!strncmp(line, "memchain ", 9) && survey_main) {
        char path[1024]; unsigned long long len, off[8]; int n = 0, used = 0;
        if (sscanf(line + 9, "%1023s %llx%n", path, &len, &used) != 2) return 1;
        const char *q = line + 9 + used; int u;
        while (n < 8 && sscanf(q, " %llx%n", &off[n], &u) == 1) { q += u; n++; }
        if (!n || len > (64u << 20)) return 1;
        uint64_t p = (uint64_t)(uintptr_t)survey_main->base + off[0];
        for (int i = 1; i < n; i++) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)p, 8); if (!v) { fprintf(stderr, "[kirby] memchain: null at step %d\n", i); return 1; } p = v + off[i]; }
        FILE *f = fopen(path, "wb"); if (!f) return 1;
        fwrite((const void *)(uintptr_t)p, 1, len, f); fclose(f);
        fprintf(stderr, "[kirby] memchain F%llu %#llx bytes at %#llx -> %s\n", (unsigned long long)dm_nvn_frame_count(), len, (unsigned long long)p, path);
        return 1;
    }
    if (strncmp(line, "memdump ", 8) || !survey_main) return 0;
    char path[1024]; snprintf(path, sizeof path, "%s", line + 8); path[strcspn(path, "\r\n")] = 0;
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[kirby] memdump: cannot open %s\n", path); return 1; }
    size_t n = survey_main->size - survey_main->data_off;
    fwrite(survey_main->base + survey_main->data_off, 1, n, f); fclose(f);
    fprintf(stderr, "[kirby] memdump F%llu main+%#llx..+%#zx -> %s\n", (unsigned long long)dm_nvn_frame_count(), (unsigned long long)survey_main->data_off, survey_main->size, path);
    return 1;
}
#elif defined(GAME_KIRBY)
static Module *survey_main;
uint64_t dm_nvn_frame_count(void);
void runtime_survey_init(Module *main_module) { survey_main = main_module; }
/* "pin32 <value> <main offset> <offset>...": resolve the address as memchain does and keep writing the 32-bit value
   there every 2 ms (an A/B test of one game variable). */
#include <pthread.h>
#include <unistd.h>
static struct { volatile uint32_t *at; uint32_t v; } pins[8]; static int npins;
static void *pin_thread(void *arg) { (void)arg; for (;;) { for (int i = 0; i < npins; i++) *pins[i].at = pins[i].v; usleep(2000); } return NULL; }
static uint64_t chain_addr(const unsigned long long *off, int n) {
    uint64_t p = (uint64_t)(uintptr_t)survey_main->base + off[0];
    for (int i = 1; i < n; i++) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)p, 8); if (!v) return 0; p = v + off[i]; }
    return p;
}
int runtime_survey_command(const char *line) {
    /* "watch <len> <main offset> <offset>...": arm the host write watchpoint (gfx_bridge.c) on that resolved address */
    if (!strncmp(line, "watch ", 6) && survey_main) {
        unsigned long long len, off[8]; int n = 0, used = 0, u;
        if (sscanf(line + 6, "%llx%n", &len, &used) != 1) return 1;
        const char *q = line + 6 + used;
        while (n < 8 && sscanf(q, " %llx%n", &off[n], &u) == 1) { q += u; n++; }
        uint64_t a = n ? chain_addr(off, n) : 0; if (!a) return 1;
        extern void runtime_watch_set(uintptr_t addr, size_t len); runtime_watch_set((uintptr_t)a, (size_t)len);
        fprintf(stderr, "[kirby] watch %#llx bytes at %#llx\n", len, (unsigned long long)a);
        return 1;
    }
    if (!strncmp(line, "pin32 ", 6) && survey_main && npins < 8) {
        unsigned long long v, off[8]; int n = 0, used = 0, u;
        if (sscanf(line + 6, "%llx%n", &v, &used) != 1) return 1;
        const char *q = line + 6 + used;
        while (n < 8 && sscanf(q, " %llx%n", &off[n], &u) == 1) { q += u; n++; }
        uint64_t a = n ? chain_addr(off, n) : 0; if (!a) return 1;
        pins[npins].at = (volatile uint32_t *)(uintptr_t)a; pins[npins].v = (uint32_t)v;
        if (npins++ == 0) { pthread_t t; pthread_create(&t, NULL, pin_thread, NULL); pthread_detach(t); }
        fprintf(stderr, "[kirby] pin32 F%llu %#llx at %#llx\n", (unsigned long long)dm_nvn_frame_count(), v, (unsigned long long)a);
        return 1;
    }
    /* "memchain <path> <len> <main offset> <offset>...": p = main+<main offset>; each further offset is p = *(u64 *)p + offset;
       then <len> bytes at p go to <path>. */
    if (!strncmp(line, "memchain ", 9) && survey_main) {
        char path[1024]; unsigned long long len, off[8]; int n = 0, used = 0;
        if (sscanf(line + 9, "%1023s %llx%n", path, &len, &used) != 2) return 1;
        const char *q = line + 9 + used; int u;
        while (n < 8 && sscanf(q, " %llx%n", &off[n], &u) == 1) { q += u; n++; }
        if (!n || len > (64u << 20)) return 1;
        uint64_t p = (uint64_t)(uintptr_t)survey_main->base + off[0];
        for (int i = 1; i < n; i++) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)p, 8); if (!v) { fprintf(stderr, "[kirby] memchain: null at step %d\n", i); return 1; } p = v + off[i]; }
        FILE *f = fopen(path, "wb"); if (!f) return 1;
        fwrite((const void *)(uintptr_t)p, 1, len, f); fclose(f);
        fprintf(stderr, "[kirby] memchain F%llu %#llx bytes at %#llx -> %s\n", (unsigned long long)dm_nvn_frame_count(), len, (unsigned long long)p, path);
        return 1;
    }
    if (strncmp(line, "memdump ", 8) || !survey_main) return 0;
    char path[1024]; snprintf(path, sizeof path, "%s", line + 8); path[strcspn(path, "\r\n")] = 0;
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[kirby] memdump: cannot open %s\n", path); return 1; }
    size_t n = survey_main->size - survey_main->data_off;
    fwrite(survey_main->base + survey_main->data_off, 1, n, f); fclose(f);
    fprintf(stderr, "[kirby] memdump F%llu main+%#llx..+%#zx -> %s\n", (unsigned long long)dm_nvn_frame_count(), (unsigned long long)survey_main->data_off, survey_main->size, path);
    return 1;
}
#else
void runtime_survey_init(Module *main_module) { (void)main_module; }
int runtime_survey_command(const char *line) { (void)line; return 0; }
#endif
#endif
void runtime_survey_tick(uint64_t frame) { (void)frame; }
#if defined(GAME_ALC) || defined(GAME_DREAD)
#else
#if defined(GAME_KIRBY)
/* Diagnostic KIRBY_SNAP=<lo>-<hi>:<dir>: at each present of frames lo..hi, dump 0xa0000 bytes of the render system
   object ([[[main+0xa61e58]+8]+8]+0xac8) to <dir>/s<frame>.bin, frame-synchronous. */
void runtime_kirby_snapshot(uint64_t frame) {
    static int init; static uint64_t lo, hi; static char dir[512];
    if (!init) { init = 1; const char *e = getenv("KIRBY_SNAP"); unsigned long long a, b; int n = 0;
        if (e && sscanf(e, "%llu-%llu:%n", &a, &b, &n) == 2 && n) { lo = a; hi = b; snprintf(dir, sizeof dir, "%s", e + n); } }
    if (!hi || frame < lo || frame > hi || !survey_main) return;
    /* KIRBY_SNAP_CHAIN=loop: the frame controller [[main+0xa61e58]+8] instead of the render system */
    const char *which = getenv("KIRBY_SNAP_CHAIN");
    const unsigned long long off[] = {0xa61e58, 0x8, 0x8, 0xac8, 0x0}, loop[] = {0xa61e58, 0x8, 0x0};
    uint64_t p = which && !strcmp(which, "loop") ? chain_addr(loop, 3) : chain_addr(off, 5); if (!p) return;
    /* KIRBY_SNAP_SPAN=<before>,<size> (hex): a wider window around the object, readable pages only */
    static uint64_t before, size = 0xa0000; static int span_init;
    if (!span_init) { span_init = 1; const char *e = getenv("KIRBY_SNAP_SPAN"); unsigned long long a, b; if (e && sscanf(e, "%llx,%llx", &a, &b) == 2) { before = a; size = b; } }
    { static int said; if (!said++) fprintf(stderr, "[kirby] snapshot object at %#llx, file starts at %#llx\n", (unsigned long long)p, (unsigned long long)((p - before) & ~0x3fffull)); }
    char path[600]; snprintf(path, sizeof path, "%s/s%llu.bin", dir, (unsigned long long)frame);
    FILE *f = fopen(path, "wb"); if (!f) return;
    for (uint64_t q = (p - before) & ~0x3fffull; q < p - before + size; q += 0x4000) {
        static uint8_t zero[0x4000]; vm_size_t got = 0; uint8_t page[0x4000];
        if (vm_read_overwrite(mach_task_self(), (vm_address_t)q, 0x4000, (vm_address_t)page, &got) == KERN_SUCCESS && got == 0x4000) fwrite(page, 1, 0x4000, f);
        else fwrite(zero, 1, 0x4000, f);
    }
    fclose(f);
}
#endif
#endif
void runtime_survey_cancel_user(void) {}
#endif
