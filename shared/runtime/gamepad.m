#if defined(GAME_KIRBY)
/* Native macOS controllers feed the same FullKey state as the keyboard. */
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
/* Native macOS controllers feed the same FullKey state as the keyboard, for one player or two (Mario and Cappy): this
   game's own seats, layout per seat and stick reach. The plumbing every game shares is runtime/gamepad_core.h
   (shared/README.md); this game's hooks are in runtime/gamepad_game.h. */
#else
/* Native macOS controllers feed the same FullKey state as the keyboard: one player, every controller, generic HID pad,
   DSU pad, the mouse's buttons and the iPhone's touch controls together (shared/README.md). The plumbing is in
   runtime/gamepad_core.h; what one game adds is in its runtime/gamepad_game.h (Tears of the Kingdom's live button prompts,
   ability wheel and zeldaVR; Ocarina of Time's input trace; which games have mouse mode). Linked by games/totk (also Breath
   of the Wild, Donkey Kong Bananza and Pokopia), games/oot, games/acnh and games/eow; games/odyssey keeps its own, with two
   seats for Mario and Cappy. */
#endif
#endif
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#if defined(GAME_KIRBY)
#else
#include <TargetConditionals.h>
#endif
#include <math.h>
#include <pthread.h>
#if defined(GAME_KIRBY)
#else
#include <stdatomic.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#if defined(GAME_KIRBY)
#else
#include <strings.h>
#include <unistd.h>
#endif
#include "runtime.h"
#include "gamepad_layout.h"   // face buttons by position (PlayStation, Xbox) or label (Nintendo)
#if defined(GAME_KIRBY)
#include "controller_map.h"   // the player's button layout (controls.txt)
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#include "controller_map.h"   // the player's button layout (controls.txt), with this game's stick reach lines
#else
#include "controller_map.h"   // the player's button layout (controls.txt)
#endif
#endif

static pthread_mutex_t gamepadLock = PTHREAD_MUTEX_INITIALIZER;
#if defined(GAME_KIRBY)
static RuntimeGamepadState gamepadState;
static uint64_t pressedEdges;
static BOOL started;
static uint16_t controllerMap[CONTROLLER_BUTTONS];
static uint8_t controllerModes[CONTROLLER_BUTTONS];
static uint64_t physicalPrev;
static uint64_t tapUntil[CONTROLLER_BUTTONS];   /* ns, for tap */
static int toggleOn[CONTROLLER_BUTTONS];        /* for toggle */
static int toggleMoved[CONTROLLER_BUTTONS];     /* the stick moved since the toggle went on */
static void refresh_gamepads(void);
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
/* Two physical seats remain stable through hotplug. The shared sample also includes any extra pads,
   for single-player and for the settings panel's physical (unmapped) controls. */
enum { EXTRA_PADS = 2 };
typedef struct {
    RuntimeGamepadState native;
    int32_t lx, ly, rx, ry;                 /* Switch HID fallback, while its report is fresh */
    uint64_t leftAt, rightAt;
} PadSample;
typedef struct {
    uint64_t physicalPrev, buttons, pressedEdges;
    uint64_t tapUntil[CONTROLLER_BUTTONS];
    int toggleOn[CONTROLLER_BUTTONS], toggleMoved[CONTROLLER_BUTTONS];
} PadMapping;
static PadSample samples[3], shared;        /* gamepadLock: two seats, extra pads, and their combined physical state */
static PadMapping mappings[2];              /* gamepadLock */
static int twoPlayers;                      /* only the guest's controller support applet selects 2P */
static NSMutableArray<GCController *> *controllers;    /* main queue, in connection order */
static GCController *seats[2];
static NSArray<GCController *> *feedbackControllers;   /* main queue */
static int hidSeat = -1;
#else
static RuntimeGamepadState gamepadState;
static uint64_t pressedEdges;
/* The settings panel (key 1, runtime/settings_panel.h) and the text entry bar read the controller here instead of the
   game: textPad and textEdges are the physical buttons (controller_map.h order, the controller's own, not the mouse's) and
   the sticks. */
static RuntimeGamepadState textPad;
#endif
static uint64_t textEdges;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
static uint64_t physicalPrev;
static uint64_t tapUntil[CONTROLLER_BUTTONS];   /* ns, for tap */
static int toggleOn[CONTROLLER_BUTTONS];        /* for toggle */
static int toggleMoved[CONTROLLER_BUTTONS];     /* the stick moved since the toggle went on */
static uint64_t gamepadRawLeftAt, gamepadRawRightAt;
static int32_t gamepadNativeLx, gamepadNativeLy, gamepadNativeRx, gamepadNativeRy;   /* the sticks as GameController reads them */
#endif
static RuntimeGamepadState touchState;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
static void update_feedback_controllers(void);
#else
enum { CONTROLLER_OWN_BUTTONS = 0x1ffff };   /* physical buttons 0-16: the controller's, not the mouse's */
#endif
#endif

#if defined(GAME_KIRBY)
/* The player's button layout (controller_map.h): TOTK_CONTROLS names the file (the launcher: <data>/controls.txt and
   checks it first). No file: the default layout. */
static void load_controller_map(void) {
    controller_map_default(controllerMap, controllerModes);
    const char *path = getenv("TOTK_CONTROLS");
    FILE *f = path && *path ? fopen(path, "rb") : NULL;
    if (!f) { fprintf(stderr, "[totk-input] controller layout: default\n"); return; }
    char text[16384]; size_t n = fread(text, 1, sizeof text - 1, f); int whole = feof(f); fclose(f);
    if (!whole) runtime_fail("controller layout file too large");
    text[n] = 0;
    const char *error = NULL; int line = controller_map_parse(text, controllerMap, controllerModes, &error);
    if (line) { fprintf(stderr, "[totk-input] %s line %d: %s\n", path, line, error); runtime_fail("controller layout file"); }
    uint16_t defaults[CONTROLLER_BUTTONS]; uint8_t defaultModes[CONTROLLER_BUTTONS]; controller_map_default(defaults, defaultModes);
    int changed = 0; for (int i = 0; i < CONTROLLER_BUTTONS; i++) changed += controllerMap[i] != defaults[i];
    fprintf(stderr, "[totk-input] controller layout: %s (%d buttons changed)\n", path, changed);
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#include "gamepad_game.h"   /* this game's hooks: mouse mode, the stick reach */
#else
#include "gamepad_game.h"   /* this game's hooks and switches */
#endif
#include "gamepad_core.h"   /* the shared plumbing (shared/runtime) */

#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
static int settings_chord_held(void) {    /* gamepadLock held */
    uint64_t trigger = settings_trigger();
    if (!twoPlayers) return (shared.native.buttons & trigger) == trigger;
    return (samples[0].native.buttons & trigger) == trigger || (samples[1].native.buttons & trigger) == trigger;
#else
static int settings_chord_held(void) { return (textPad.buttons & settings_trigger()) == settings_trigger(); }   /* gamepadLock */

static void gamepad_mapping_reset(void) {   /* main thread */
    physicalPrev = 0;
    memset(tapUntil, 0, sizeof tapUntil); memset(toggleOn, 0, sizeof toggleOn); memset(toggleMoved, 0, sizeof toggleMoved);
#endif
#endif
}

#if defined(GAME_KIRBY)
static int32_t stick_axis(float value) {
    const float deadzone = 0.12f;
    float magnitude = fabsf(value);
    if (magnitude <= deadzone) return 0;
    if (magnitude > 1.0f) magnitude = 1.0f;
    int32_t result = (int32_t)((magnitude - deadzone) / (1.0f - deadzone) * 32767.0f);
    return value < 0 ? -result : result;
}

static int32_t stronger_axis(int32_t a, int32_t b) {
    return abs(b) > abs(a) ? b : a;
}

static int face_by_position(GCController *controller) {
    return gamepad_face_by_position(controller.productCategory.UTF8String, controller.vendorName.UTF8String);
}

/* The physical buttons held, bit i = controller_physical_names[i]; the face buttons by where they sit
   (gamepad_face_positions), so one layout file means the same buttons on every controller. */
static uint64_t gamepad_buttons(GCExtendedGamepad *pad, int by_position) {
    uint64_t buttons = gamepad_face_positions(pad.buttonA.isPressed, pad.buttonB.isPressed, pad.buttonX.isPressed, pad.buttonY.isPressed, by_position);
    if (pad.leftThumbstickButton.isPressed) buttons |= 1ULL << 4;
    if (pad.rightThumbstickButton.isPressed) buttons |= 1ULL << 5;
    if (pad.leftShoulder.isPressed) buttons |= 1ULL << 6;
    if (pad.rightShoulder.isPressed) buttons |= 1ULL << 7;
    if (pad.leftTrigger.isPressed) buttons |= 1ULL << 8;
    if (pad.rightTrigger.isPressed) buttons |= 1ULL << 9;
    if (pad.buttonMenu.isPressed) buttons |= 1ULL << 10;
    if (pad.buttonOptions.isPressed) buttons |= 1ULL << 11;
    if (pad.dpad.left.isPressed) buttons |= 1ULL << 12;
    if (pad.dpad.up.isPressed) buttons |= 1ULL << 13;
    if (pad.dpad.right.isPressed) buttons |= 1ULL << 14;
    if (pad.dpad.down.isPressed) buttons |= 1ULL << 15;
    if ([pad isKindOfClass:GCDualSenseGamepad.class] && ((GCDualSenseGamepad *)pad).touchpadButton.isPressed) buttons |= 1ULL << 16;
    if ([pad isKindOfClass:GCDualShockGamepad.class] && ((GCDualShockGamepad *)pad).touchpadButton.isPressed) buttons |= 1ULL << 16;
    return buttons;
}

static void refresh_gamepads(void) {
    RuntimeGamepadState next = {0};
    uint64_t physical = 0;
    for (GCController *controller in GCController.controllers) {
        GCExtendedGamepad *pad = controller.extendedGamepad;
        if (!pad) continue;
        next.connected = 1;
        physical |= gamepad_buttons(pad, face_by_position(controller));
        next.lx = stronger_axis(next.lx, stick_axis(pad.leftThumbstick.xAxis.value));
        next.ly = stronger_axis(next.ly, stick_axis(pad.leftThumbstick.yAxis.value));
        next.rx = stronger_axis(next.rx, stick_axis(pad.rightThumbstick.xAxis.value));
        next.ry = stronger_axis(next.ry, stick_axis(pad.rightThumbstick.yAxis.value));
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
static void gamepad_mapping_reset(void) {   /* main thread: every seat's taps and toggles */
    pthread_mutex_lock(&gamepadLock);
    memset(mappings, 0, sizeof mappings);
    pthread_mutex_unlock(&gamepadLock);
}

static void forget_seat(int seat) {      /* physical disconnect: discard the pad's pulses, keep other input sources */
    if (seat < 0) return;
    pthread_mutex_lock(&gamepadLock);
    if (twoPlayers) mappings[seat] = (PadMapping){0};
    pthread_mutex_unlock(&gamepadLock);
}

/* A stick axis (0 lx, 1 ly, 2 rx, 3 ry) through the worn stick's reach (gamepad_game.h), then the dead zone. */
static int32_t reach_axis(int axis, float value) { return stick_axis(gamepad_game_stick(axis, value)); }

static void merge_pad(RuntimeGamepadState *out, const RuntimeGamepadState *pad) {
    out->connected |= pad->connected;
    out->buttons |= pad->buttons;
    out->lx = stronger_axis(out->lx, pad->lx); out->ly = stronger_axis(out->ly, pad->ly);
    out->rx = stronger_axis(out->rx, pad->rx); out->ry = stronger_axis(out->ry, pad->ry);
}

static void merge_sample(PadSample *out, const PadSample *pad) {
    merge_pad(&out->native, &pad->native);
    if (pad->leftAt) { out->leftAt = pad->leftAt; out->lx = pad->lx; out->ly = pad->ly; }
    if (pad->rightAt) { out->rightAt = pad->rightAt; out->rx = pad->rx; out->ry = pad->ry; }
}

static PadSample combined_sample(const PadSample pads[3]) {
    PadSample combined = pads[0];
    merge_sample(&combined, &pads[1]);
    merge_sample(&combined, &pads[EXTRA_PADS]);
    return combined;
}

static PadSample sample_controller(GCController *controller) {
    GCExtendedGamepad *pad = controller.extendedGamepad;
    float lx = pad.leftThumbstick.xAxis.value, ly = pad.leftThumbstick.yAxis.value;
    float rx = pad.rightThumbstick.xAxis.value, ry = pad.rightThumbstick.yAxis.value;
    PadSample s = {.native = {.connected = 1, .buttons = gamepad_buttons(pad, face_by_position(controller)),
        .lx = reach_axis(0, lx), .ly = reach_axis(1, ly), .rx = reach_axis(2, rx), .ry = reach_axis(3, ry)}};
    int wasActive = rawLeft.active;
    if (controller == rawLeftController && switch_left_get(&rawLeft, lx, ly, runtime_now_ns(), &lx, &ly)) {
        s.leftAt = rawLeft.at;   /* the stick's reach first (#2417, gamepad_core.h rawLeftReach) */
        s.lx = reach_axis(0, gamepad_hid_reach(&rawLeftReach[0], lx)); s.ly = reach_axis(1, gamepad_hid_reach(&rawLeftReach[1], ly));
        if (!wasActive) fprintf(stderr, "[totk-input] Switch left stick: native axes stuck at zero; using live HID input\n");
    }
    wasActive = rawRight.active;
    if (controller == rawRightController && switch_left_get(&rawRight, rx, ry, runtime_now_ns(), &rx, &ry)) {
        s.rightAt = rawRight.at;
        s.rx = reach_axis(2, gamepad_hid_reach(&rawRightReach[0], rx)); s.ry = reach_axis(3, gamepad_hid_reach(&rawRightReach[1], ry));
        if (!wasActive) fprintf(stderr, "[totk-input] Switch right stick: native axes stuck at zero; using live HID input\n");
#else
static void refresh_gamepads(void) {
#if TARGET_OS_OSX
    /* The raw HID fallback must obey the same focus policy as GameController. Do not latch background presses. */
    if (!atomic_load(&gamepadFocused) && !runtime_gamepad_background_enabled()) {
        uint64_t trace = gamepad_game_trace_row();
        if (trace) fprintf(stderr, GAMEPAD_TRACE_TAG " %llu t=%llu refresh blocked: focused=0 background=0\n",
                           (unsigned long long)trace, (unsigned long long)runtime_now_ns());
        return;
    }
#endif
    RuntimeGamepadState next = {0};
    uint64_t physical = mouse_physical();
    int32_t nativeLx = 0, nativeLy = 0, nativeRx = 0, nativeRy = 0;
    uint64_t rawAt = 0, rawRightAt = 0;
    int capture = captureDown;
    for (GCController *controller in GCController.controllers) {
        GCExtendedGamepad *pad = controller.extendedGamepad;
        if (!pad) continue;
        uint64_t padPhysical = gamepad_buttons(pad, face_by_position(controller));
        float lx = pad.leftThumbstick.xAxis.value, ly = pad.leftThumbstick.yAxis.value;
        float rx = pad.rightThumbstick.xAxis.value, ry = pad.rightThumbstick.yAxis.value;
        const float axes[] = {lx, ly, rx, ry};
        gamepad_game_pad_input(controller, padPhysical, axes, atomic_load(&controllerType));
        next.connected = 1;
        physical |= padPhysical;
        if (!capture && pad.buttons[GCInputButtonShare].isPressed) capture = 1;   /* the capture button (see runtime_capture_set_hook) */
        nativeLx = stronger_axis(nativeLx, stick_axis(lx));
        nativeLy = stronger_axis(nativeLy, stick_axis(ly));
        int wasActive = rawLeft.active;
        float rawX, rawY;
        if (controller == rawLeftController && switch_left_get(&rawLeft, lx, ly, runtime_now_ns(), &rawX, &rawY)) {
            lx = gamepad_hid_reach(&rawLeftReach[0], rawX); ly = gamepad_hid_reach(&rawLeftReach[1], rawY);   /* the stick's reach (#2417) */
            rawAt = rawLeft.at;
            if (!wasActive) fprintf(stderr, "[totk-input] Switch left stick: native axes stuck at zero or pointing elsewhere; using live HID input\n");
        }
        next.lx = stronger_axis(next.lx, stick_axis(lx));
        next.ly = stronger_axis(next.ly, stick_axis(ly));
        nativeRx = stronger_axis(nativeRx, stick_axis(rx));
        nativeRy = stronger_axis(nativeRy, stick_axis(ry));
        int rightWasActive = rawRight.active;
        float rawRX, rawRY;
        if (controller == rawRightController && switch_left_get(&rawRight, rx, ry, runtime_now_ns(), &rawRX, &rawRY)) {
            rx = gamepad_hid_reach(&rawRightReach[0], rawRX); ry = gamepad_hid_reach(&rawRightReach[1], rawRY);
            rawRightAt = rawRight.at;
            if (!rightWasActive) fprintf(stderr, "[totk-input] Switch right stick: native axes stuck at zero or pointing elsewhere; using live HID input\n");
        }
        next.rx = stronger_axis(next.rx, stick_axis(rx));
        next.ry = stronger_axis(next.ry, stick_axis(ry));
#endif
#endif
    }
#if defined(GAME_KIRBY)
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    return s;
}

static RuntimeGamepadState pad_state(const PadSample *s) {
    RuntimeGamepadState out = s->native;
    uint64_t now = runtime_now_ns();
    if (s->leftAt && now - s->leftAt <= 250000000ULL) {
        out.lx = stronger_axis(out.lx, s->lx); out.ly = stronger_axis(out.ly, s->ly);
#else
    if (hidPad.present) {
        const float axes[] = {hidPad.lx / 32767.f, hidPad.ly / 32767.f, hidPad.rx / 32767.f, hidPad.ry / 32767.f};
        gamepad_game_hid_input(hidPad.buttons, axes);
        next.connected = 1;
        physical |= hidPad.buttons;
        next.lx = stronger_axis(next.lx, hidPad.lx);
        next.ly = stronger_axis(next.ly, hidPad.ly);
        next.rx = stronger_axis(next.rx, hidPad.rx);
        next.ry = stronger_axis(next.ry, hidPad.ry);
#endif
    }
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    if (s->rightAt && now - s->rightAt <= 250000000ULL) {
        out.rx = stronger_axis(out.rx, s->rx); out.ry = stronger_axis(out.ry, s->ry);
    }
    return out;
}

/* gamepadLock held. In single-player the physical inputs are combined before applying the layout,
   just as for one controller. In two-player mode each seat has its own edges, taps and toggles. */
static void map_buttons(PadMapping *map, const PadSample *source) {
    RuntimeGamepadState next = pad_state(source);
    uint64_t physical = next.buttons;
#else
#if TARGET_OS_OSX
    /* A DSU server's pad (dsu_client.h): its buttons (the physical order, controller_map.h) and sticks join the controllers'. */
    if (dsuInput.connected && dsuAt && runtime_now_ns() - dsuAt < 500000000ull) {
        next.connected = 1; physical |= dsuInput.buttons & CONTROLLER_OWN_BUTTONS;   /* never the mouse's buttons (games/acnh) */
        float axes[4];
        for (int i = 0; i < 4; i++) axes[i] = (dsuInput.axes[i] - 128) / (dsuInput.axes[i] >= 128 ? 127.f : 128.f);
        next.lx = stronger_axis(next.lx, stick_axis(axes[0])); next.ly = stronger_axis(next.ly, stick_axis(axes[1]));
        next.rx = stronger_axis(next.rx, stick_axis(axes[2])); next.ry = stronger_axis(next.ry, stick_axis(axes[3]));
        gamepad_game_dsu_input(dsuInput.buttons || stick_axis(axes[0]) || stick_axis(axes[1]) || stick_axis(axes[2]) || stick_axis(axes[3]));
    }
#endif
#endif
#endif
    /* Modes work on the physical buttons, not on the mapped ones: two physical buttons may share a Switch button
       (X and L3 both running), and a mapped edge would be lost while the other one is held. */
#if defined(GAME_KIRBY)
    uint64_t now = runtime_now_ns(), edges = physical & ~physicalPrev, synthetic = 0, suppressed = 0;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    uint64_t now = runtime_now_ns(), edges = physical & ~map->physicalPrev, synthetic = 0, suppressed = 0, trigger = settings_trigger();
#else
    if (capture && !captureSeen && captureHook) captureHook();
    captureSeen = capture;
    uint64_t now = runtime_now_ns(), edges = physical & ~physicalPrev, synthetic = 0, suppressed = 0, trigger = settings_trigger();
    int shotButton = atomic_load(&screenshotButton), shotHeld = shotButton >= 0 && (physical >> shotButton & 1), shotFire = 0;
#endif
    if (atomic_load(&settingsButton) >= 0) suppressed |= trigger;   /* a picked button is the panel's only */
#endif
    int moving = next.lx || next.ly;
#if defined(GAME_KIRBY)
    physicalPrev = physical;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    map->physicalPrev = physical;
#else
    physicalPrev = physical;
#endif
#endif
    for (int i = 0; i < CONTROLLER_BUTTONS; i++) {
        uint64_t bit = 1ULL << i;
        int kind = controller_mode_kind(controllerModes[i]);
#if defined(GAME_KIRBY)
        if (kind == CONTROLLER_TAP && (edges & bit)) {
            tapUntil[i] = now + 400000000ULL;
#else
        if (!textCapture && !(settingsShortcutEnabled && (physical & trigger) == trigger) && kind == CONTROLLER_TAP && (edges & bit)) {
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
            map->tapUntil[i] = now + 400000000ULL;
#else
            tapUntil[i] = now + 400000000ULL;
#endif
#endif
            /* Release the pulse even if the controller sends no further event. */
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(400 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{ refresh_gamepads(); });
        }
        if (kind == CONTROLLER_TOGGLE) {
#if defined(GAME_KIRBY)
            if (edges & bit) { toggleOn[i] = !toggleOn[i]; toggleMoved[i] = moving; }
            if (toggleOn[i] && moving) toggleMoved[i] = 1;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
            if (!textCapture && !(settingsShortcutEnabled && (physical & trigger) == trigger) && (edges & bit)) { map->toggleOn[i] = !map->toggleOn[i]; map->toggleMoved[i] = moving; }
            if (map->toggleOn[i] && moving) map->toggleMoved[i] = 1;
#else
            if (!textCapture && !(settingsShortcutEnabled && (physical & trigger) == trigger) && (edges & bit)) { toggleOn[i] = !toggleOn[i]; toggleMoved[i] = moving; }
            if (toggleOn[i] && moving) toggleMoved[i] = 1;
#endif
#endif
            /* A toggle ends when the stick returns to center after moving, or the controller goes away; clicking at rest
               waits for the first move, and attacking while running does not stop it. */
#if defined(GAME_KIRBY)
            if (toggleOn[i] && ((toggleMoved[i] && !moving) || !next.connected)) toggleOn[i] = 0;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
            if (map->toggleOn[i] && ((map->toggleMoved[i] && !moving) || !next.connected)) map->toggleOn[i] = 0;
#else
            if (toggleOn[i] && ((toggleMoved[i] && !moving) || !next.connected)) toggleOn[i] = 0;
#endif
#endif
        }
        if (kind == CONTROLLER_AIM && (physical & bit)) {
            /* Aim: the Switch button is held while drawing, released while the fire button is down (the shot), and its
               fire button does nothing else meanwhile. */
            uint64_t fire = 1ULL << controller_mode_fire(controllerModes[i]);
            suppressed |= fire;
            if (!(physical & fire)) synthetic |= controllerMap[i];
        }
#if defined(GAME_KIRBY)
        int active = kind == CONTROLLER_TAP ? now < tapUntil[i] : kind == CONTROLLER_TOGGLE ? toggleOn[i] : 0;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
        int active = kind == CONTROLLER_TAP ? now < map->tapUntil[i] : kind == CONTROLLER_TOGGLE ? map->toggleOn[i] : 0;
#else
        int active = kind == CONTROLLER_TAP ? now < tapUntil[i] : kind == CONTROLLER_TOGGLE ? toggleOn[i] : 0;
#endif
#endif
        if (active) synthetic |= controllerMap[i];
    }
    uint64_t held = physical & ~suppressed;
    for (int i = 0; i < CONTROLLER_BUTTONS; i++) if (controllerModes[i] != CONTROLLER_HOLD) held &= ~(1ULL << i);
#if defined(GAME_KIRBY)
    next.buttons |= controller_map_apply(controllerMap, held) | synthetic;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    uint64_t buttons = controller_map_apply(controllerMap, held) | synthetic;
    map->pressedEdges |= buttons & ~map->buttons;
    map->buttons = buttons;
}

static int free_seat(void) {
    for (int i = 0; i < 2; i++) if (!seats[i] && hidSeat != i) return i;
    return -1;
}

static void refresh_gamepads(void) {
    PadSample next[3] = {0};
    int capture = captureDown;
    if (!hidPad.present && hidSeat >= 0) { forget_seat(hidSeat); hidSeat = -1; }   /* the HID pad went away (gamepad_hid_pad.h) */
    for (GCController *controller in controllers) {
        int seat = controller == seats[0] ? 0 : controller == seats[1] ? 1 : free_seat();
        PadSample pad = sample_controller(controller);
        if (!capture && controller.extendedGamepad.buttons[GCInputButtonShare].isPressed) capture = 1;   /* the capture button (see runtime_capture_set_hook) */
        if (seat >= 0) {
            if (!seats[seat] && getenv("TOTK_INPUT_LOG"))
                fprintf(stderr, "[odyssey-input] seat %d: %s\n", seat + 1, (controller.vendorName ?: @"controller").UTF8String);
            seats[seat] = controller;
            next[seat] = pad;
        } else merge_sample(&next[EXTRA_PADS], &pad);
    }
    if (hidPad.present) {
        if (hidSeat < 0) hidSeat = free_seat();
        RuntimeGamepadState pad = {.connected = 1, .buttons = hidPad.buttons, .lx = hidPad.lx, .ly = hidPad.ly, .rx = hidPad.rx, .ry = hidPad.ry};
        merge_pad(&next[hidSeat >= 0 ? hidSeat : EXTRA_PADS].native, &pad);
    }
#if TARGET_OS_OSX
    /* A DSU server's pad (dsu_client.h): its buttons and sticks join the other pads that have no seat of their own. */
    if (dsuInput.connected && dsuAt && runtime_now_ns() - dsuAt < 500000000ull) {
        float axes[4];
        for (int i = 0; i < 4; i++) axes[i] = (dsuInput.axes[i] - 128) / (dsuInput.axes[i] >= 128 ? 127.f : 128.f);
        RuntimeGamepadState pad = {.connected = 1, .buttons = dsuInput.buttons,
            .lx = stick_axis(axes[0]), .ly = stick_axis(axes[1]), .rx = stick_axis(axes[2]), .ry = stick_axis(axes[3])};
        merge_pad(&next[EXTRA_PADS].native, &pad);
    }
#endif
    next[0].native.buttons |= mouse_physical();
    PadSample combined = combined_sample(next);
    if (capture && !captureSeen && captureHook) captureHook();
    captureSeen = capture;
    uint64_t now = runtime_now_ns();
    int shotButton = atomic_load(&screenshotButton), shotHeld = shotButton >= 0 && (combined.native.buttons >> shotButton & 1), shotFire = 0;
#else
    next.buttons |= controller_map_apply(controllerMap, held) | synthetic;
#endif
#endif
    pthread_mutex_lock(&gamepadLock);
#if defined(GAME_KIRBY)
    pressedEdges |= next.buttons & ~gamepadState.buttons;
    gamepadState = next;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    const RuntimeGamepadState *was = &shared.native, *is = &combined.native;
    int changed = is->buttons != was->buttons || is->lx != was->lx || is->ly != was->ly || is->rx != was->rx || is->ry != was->ry;
    textEdges |= (combined.native.buttons & 0x1ffffu) & ~shared.native.buttons;
    shared = combined;
    memcpy(samples, next, sizeof samples);
    int chord = settingsShortcutEnabled && settings_chord_held();
    if (chord && !settingsShortcutDown) {
#else
    int chord = settingsShortcutEnabled && (physical & trigger) == trigger;
    void (*tap)(void) = gamepad_game_chord_tap();
    if (tap) {
        /* The game gives the chord a tap of its own (zeldaVR running: "同时 按下 l3 r3 就自动 “对准正前方”", user
           2026-10-30): tapped it does that, held 0.8 s it opens the settings. The game gets nothing from the press either way. */
        static uint64_t chordAt; static int chordLong;
        if (chord && !settingsShortcutDown) {
            chordAt = now; chordLong = 0;
            if (!textCapture) textCapture = 2;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(850 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{ refresh_gamepads(); });
        }
        if (chord && !chordLong && now - chordAt >= 800000000ULL) { chordLong = 1; settingsShortcutPending = 1; }
        if (!chord && settingsShortcutDown && !chordLong) tap();
    } else if (chord && !settingsShortcutDown) {
#endif
        settingsShortcutPending = 1;
        if (!textCapture) textCapture = 2;   /* from here the game no longer gets the controller, until it is released */
    }
    settingsShortcutDown = chord;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    map_buttons(&mappings[0], twoPlayers ? &samples[0] : &shared);
    if (twoPlayers) map_buttons(&mappings[1], &samples[1]);
#endif
    /* The screenshot button held CONTROLLER_SCREENSHOT_HOLD_MS: one picture per hold. A button held still sends no report,
       so the refresh comes again when the time is up. What else the button does is untouched. */
    int shotStarted = shotHeld && !screenshotHold.down;
    screenshotHold = controller_hold_next(screenshotHold, shotHeld, now, CONTROLLER_SCREENSHOT_HOLD_MS * 1000000ull, &shotFire);
    uint64_t shotWait = shotStarted ? controller_hold_wait(screenshotHold, now, CONTROLLER_SCREENSHOT_HOLD_MS * 1000000ull) : UINT64_MAX;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    textEdges |= (physical & CONTROLLER_OWN_BUTTONS) & ~textPad.buttons;
    textPad = next; textPad.buttons = physical & CONTROLLER_OWN_BUTTONS;
    pressedEdges |= next.buttons & ~gamepadState.buttons;
    int changed = next.buttons != gamepadState.buttons || next.lx != gamepadState.lx || next.ly != gamepadState.ly ||
                  next.rx != gamepadState.rx || next.ry != gamepadState.ry;
    gamepadState = next;
    gamepadRawLeftAt = rawAt; gamepadRawRightAt = rawRightAt;
    gamepadNativeLx = nativeLx; gamepadNativeLy = nativeLy; gamepadNativeRx = nativeRx; gamepadNativeRy = nativeRy;
#endif
#endif
    pthread_mutex_unlock(&gamepadLock);
#if defined(GAME_KIRBY)
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    if (changed) {
        uint64_t trace = gamepad_game_trace_row();
        if (trace) fprintf(stderr, GAMEPAD_TRACE_TAG " %llu t=%llu mapped connected=%d physical=%#llx buttons=%#llx axes=%d,%d,%d,%d text_capture=%d\n",
                           (unsigned long long)trace, (unsigned long long)now, next.connected, (unsigned long long)physical,
                           (unsigned long long)next.buttons, next.lx, next.ly, next.rx, next.ry, atomic_load(&textCapture));
    }
#endif
    if (shotWait != UINT64_MAX)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(shotWait + 20 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{ refresh_gamepads(); });
    if (shotFire) {
        fprintf(stderr, "[totk-input] screenshot: %s held %d s\n", controller_physical_names[shotButton], CONTROLLER_SCREENSHOT_HOLD_MS / 1000);
        if (captureHook) captureHook();   /* the capture button's own path (screenshot.h screenshot_request) */
    }
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    if (changed && combined.native.connected) awake_note_input();   /* the display stays awake while a controller is used */
}

/* Single-player offers controllers in connection order: a later pad can supply a sensor an
   earlier one lacks. In 2P only Mario's controller may drive the shared feedback backend. */
static void update_feedback_controllers(void) {
    pthread_mutex_lock(&gamepadLock);
    int split = twoPlayers;
    pthread_mutex_unlock(&gamepadLock);
    NSArray<GCController *> *targets = controllers;
    if (split) targets = seats[0] ? @[seats[0]] : @[];
    if ([targets isEqualToArray:feedbackControllers]) return;
    BOOL rebind = NO;
    for (GCController *pad in feedbackControllers) if (![targets containsObject:pad]) {
        runtime_feedback_detach(pad);
        rebind = YES;
    }
    for (GCController *pad in targets) {
        if (![feedbackControllers containsObject:pad]) rebind = YES;
        if (rebind) runtime_feedback_attach(pad);   /* restore later devices in their original order */
    }
    feedbackControllers = [targets copy];
#else
    if (changed && next.connected) awake_note_input();
#endif
#endif
}

static void attach_gamepad(GCController *controller) {
    GCExtendedGamepad *pad = controller.extendedGamepad;
#if defined(GAME_KIRBY)
    if (!pad) return;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    if (!pad || [controllers containsObject:controller]) return;
    if (!controllers) controllers = [NSMutableArray array];
    [controllers addObject:controller];
#else
    if (!pad) return;
    __weak GCController *source = controller;
#endif
#endif
    pad.valueChangedHandler = ^(GCExtendedGamepad *changed, GCControllerElement *element) {
#if defined(GAME_KIRBY)
        (void)changed; (void)element;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
        (void)changed; (void)element;
#else
        uint64_t trace = gamepad_game_trace_row();
        if (trace) {
            GCController *device = source;
            fprintf(stderr, GAMEPAD_TRACE_TAG " %llu t=%llu callback device=%p vendor=%s element=%s physical=%#llx axes=%g,%g,%g,%g background=%d\n",
                    (unsigned long long)trace, (unsigned long long)runtime_now_ns(), (__bridge void *)device,
                    (device.vendorName ?: @"unknown").UTF8String, (element.localizedName ?: @"unknown").UTF8String,
                    (unsigned long long)gamepad_buttons(changed, face_by_position(device)),
                    changed.leftThumbstick.xAxis.value, changed.leftThumbstick.yAxis.value,
                    changed.rightThumbstick.xAxis.value, changed.rightThumbstick.yAxis.value, runtime_gamepad_background_enabled());
        }
#endif
#endif
        refresh_gamepads();
    };
#if defined(GAME_KIRBY)
    fprintf(stderr, "[totk-input] native gamepad connected: %s (%s), face buttons by %s\n",
            (controller.vendorName ?: @"unknown").UTF8String,
            (controller.productCategory ?: @"unknown").UTF8String, face_by_position(controller) ? "position" : "label");
    runtime_feedback_attach(controller);
#else
    gamepad_attach_note(controller);
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    runtime_feedback_attach(controller);
#endif
#endif
    refresh_gamepads();
#if defined(GAME_KIRBY)
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    update_feedback_controllers();
#endif
#endif
}

#if defined(GAME_KIRBY)
void runtime_gamepad_start(void) {
    if (started) return;
    started = YES;
    load_controller_map();
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue
                   usingBlock:^(NSNotification *notification) { attach_gamepad(notification.object); }];
    [center addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue
                   usingBlock:^(NSNotification *notification) {
                       GCController *controller = notification.object;
                       fprintf(stderr, "[totk-input] native gamepad disconnected: %s\n",
                               (controller.vendorName ?: @"unknown").UTF8String);
                       runtime_feedback_detach(controller);
                       refresh_gamepads();
                   }];
    for (GCController *controller in GCController.controllers) attach_gamepad(controller);
    [GCController startWirelessControllerDiscoveryWithCompletionHandler:nil];
#else
static void detach_gamepad(GCController *controller) {
    controller.extendedGamepad.valueChangedHandler = nil;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    [controllers removeObjectIdenticalTo:controller];
    for (int i = 0; i < 2; i++) if (seats[i] == controller) {
        forget_seat(i);
        seats[i] = nil;
    }
#endif
    gamepad_forget_raw(controller);
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    runtime_feedback_detach(controller);
#endif
    refresh_gamepads();
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    update_feedback_controllers();
#endif
#endif
}

#if defined(GAME_KIRBY)
void runtime_gamepad_clear(void) {
    runtime_feedback_quiet();
    physicalPrev = 0;
    memset(tapUntil, 0, sizeof tapUntil);
    memset(toggleOn, 0, sizeof toggleOn);
    memset(toggleMoved, 0, sizeof toggleMoved);
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
int runtime_gamepad_set_players(int count) {
#else
void runtime_gamepad_clear(void) {
    runtime_feedback_quiet();
    gamepad_mapping_reset();
#endif
#endif
    pthread_mutex_lock(&gamepadLock);
#if defined(GAME_KIRBY)
    gamepadState = (RuntimeGamepadState){0};
    pressedEdges = 0;
    pthread_mutex_unlock(&gamepadLock);
}

/* On-screen touch controls (iPhone, ios/app/Sources/touch_controls.m) feed a second state merged with the physical
   controllers: buttons are OR-ed (a tap shorter than one game frame is latched like a controller press), each stick
   axis takes the stronger value. */
static RuntimeGamepadState touchState;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    int split = count == 2 && samples[0].native.connected && samples[1].native.connected;
    if (split != twoPlayers) {
        twoPlayers = split;
        if (!split) shared = combined_sample(samples);   /* omit any input the guest cleared while split */
        memset(mappings, 0, sizeof mappings);
        for (int i = 0; i < 1 + split; i++) {
            const PadSample *src = split ? &samples[i] : &shared;
            mappings[i].physicalPrev = src->native.buttons;   /* held across the change is not a new tap/toggle */
            map_buttons(&mappings[i], src);
        }
        dispatch_async(dispatch_get_main_queue(), ^{ update_feedback_controllers(); });
    }
    pthread_mutex_unlock(&gamepadLock);
    return 1 + split;
}

int runtime_gamepad_second_connected(void) {
    pthread_mutex_lock(&gamepadLock);
    int connected = twoPlayers && samples[1].native.connected;
    pthread_mutex_unlock(&gamepadLock);
    return connected;
}

void runtime_gamepad_clear_player(int player) {     /* -1: focus loss or shared 1P input */
    if (player != 1) runtime_feedback_quiet();
    pthread_mutex_lock(&gamepadLock);
    for (int i = 0; i < 2; i++) if (player < 0 || player == i) {
        mappings[i] = (PadMapping){0};
        samples[i] = (PadSample){.native.connected = samples[i].native.connected};
    }
    /* A single guest Npad release does not cancel physical input pending in the host settings panel. */
    if (player < 0) {
        samples[EXTRA_PADS] = (PadSample){.native.connected = samples[EXTRA_PADS].native.connected};
        shared = (PadSample){.native.connected = shared.native.connected};
        textEdges = 0;
        settingsShortcutDown = settingsShortcutPending = 0;
    }
    if (player != 1) {
        touchState = (RuntimeGamepadState){0};
        mouse_reset_locked();
    }
#else
    gamepadState = (RuntimeGamepadState){0};
    gamepadRawLeftAt = 0; gamepadRawRightAt = 0;
    gamepadNativeLx = gamepadNativeLy = 0;
    pressedEdges = 0; textEdges = 0; textPad = (RuntimeGamepadState){0};
    settingsShortcutDown = settingsShortcutPending = 0;
    captureDown = captureSeen = 0;   /* a button held at focus loss must not shoot on the way back */
    screenshotHold = (ControllerHold){0};   /* nor finish a screenshot hold */
    mouse_reset_locked();
#endif
    pthread_mutex_unlock(&gamepadLock);
}
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
void runtime_gamepad_clear(void) { runtime_gamepad_clear_player(-1); }
#endif

#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
/* On-screen touch controls (iPhone, ios/app/Sources/touch_controls.m) feed a second state merged with the physical
   controllers: buttons are OR-ed (a tap shorter than one game frame is latched like a controller press), each stick
   axis takes the stronger value. */
#endif
#endif
void runtime_touch_pad_set(const RuntimeGamepadState *s) {
    pthread_mutex_lock(&gamepadLock);
#if defined(GAME_KIRBY)
    pressedEdges |= s->buttons & ~touchState.buttons;
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    mappings[0].pressedEdges |= s->buttons & ~touchState.buttons;
#else
    pressedEdges |= s->buttons & ~touchState.buttons;
#endif
#endif
    touchState = *s;
    pthread_mutex_unlock(&gamepadLock);
}

#if defined(GAME_KIRBY)
void runtime_gamepad_read(RuntimeGamepadState *out) {
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
/* 1: the panel or the text entry bar owns the controller (the game reads a released one); 0: back to the game once
   everything is released. */
#endif
void runtime_gamepad_text_capture(int on) {
#endif
    pthread_mutex_lock(&gamepadLock);
#if defined(GAME_KIRBY)
    *out = gamepadState;
    out->buttons |= touchState.buttons | pressedEdges;
    out->lx = stronger_axis(out->lx, touchState.lx); out->ly = stronger_axis(out->ly, touchState.ly);
    out->rx = stronger_axis(out->rx, touchState.rx); out->ry = stronger_axis(out->ry, touchState.ry);
    if (touchState.connected) out->connected = 1;
    pressedEdges = 0;
#else
    textCapture = on ? 1 : 2;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    textEdges = 0;
    memset(mappings, 0, sizeof mappings);
#else
    textEdges = pressedEdges = 0;
#endif
    pthread_mutex_unlock(&gamepadLock);
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    /* UI actions must not start persistent gameplay tap/toggle bindings. */
    memset(tapUntil, 0, sizeof tapUntil); memset(toggleOn, 0, sizeof toggleOn); memset(toggleMoved, 0, sizeof toggleMoved);
#endif
    refresh_gamepads();
}
/* Keep the Switch HID fallback's expiry identical for the UI and the game. gamepadLock held. */
static RuntimeGamepadState text_state_locked(void) {
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    RuntimeGamepadState state = pad_state(&shared);
    state.buttons &= 0x1ffffu;
#else
    RuntimeGamepadState state = textPad;
    if (gamepadRawLeftAt && runtime_now_ns() - gamepadRawLeftAt > 250000000ULL) {
        state.lx = gamepadNativeLx; state.ly = gamepadNativeLy;
    }
    if (gamepadRawRightAt && runtime_now_ns() - gamepadRawRightAt > 250000000ULL) {   /* the right stick's HID fallback too (after PR #844) */
        state.rx = gamepadNativeRx; state.ry = gamepadNativeRy;
    }
#endif
    return state;
}
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
/* The physical buttons (controller_map.h order) held or pressed since the last read, and the sticks, for the panel. */
#endif
void runtime_gamepad_text_read(RuntimeGamepadState *out) {
    pthread_mutex_lock(&gamepadLock);
    *out = text_state_locked(); out->buttons |= textEdges; textEdges = 0;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    gamepad_game_merge(out, 1);   /* the settings panel and the text keyboard: the game's other pads by name (zeldaVR's Quest) */
#endif
    pthread_mutex_unlock(&gamepadLock);
}
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
void runtime_gamepad_read_player(int player, RuntimeGamepadState *out) {
#else
void runtime_gamepad_read(RuntimeGamepadState *out) {
#endif
    pthread_mutex_lock(&gamepadLock);
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
    *out = pad_state(twoPlayers ? &samples[player] : &shared);
    out->buttons = mappings[player].buttons | mappings[player].pressedEdges;
    mappings[player].pressedEdges = 0;
    if (player == 0) {
        merge_pad(out, &touchState);
        mouse_stick_merge_locked(out);
#else
    *out = gamepadState;
    if (gamepadRawLeftAt && runtime_now_ns() - gamepadRawLeftAt > 250000000ULL) {
        out->lx = gamepadNativeLx; out->ly = gamepadNativeLy;
#endif
    }
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    if (gamepadRawRightAt && runtime_now_ns() - gamepadRawRightAt > 250000000ULL) {   /* the HID reports stopped: GameController's right stick */
        out->rx = gamepadNativeRx; out->ry = gamepadNativeRy;
    }
    out->buttons |= touchState.buttons | pressedEdges;
    out->lx = stronger_axis(out->lx, touchState.lx); out->ly = stronger_axis(out->ly, touchState.ly);
    out->rx = stronger_axis(out->rx, touchState.rx); out->ry = stronger_axis(out->ry, touchState.ry);
    mouse_stick_merge_locked(out);
    if (touchState.connected) out->connected = 1;
    gamepad_game_merge(out, 0);   /* the game's other pads, merged like the touch screen (zeldaVR's Quest 3 controllers) */
    pressedEdges = 0;
#endif
    if (textCapture) {
        RuntimeGamepadState held = text_state_locked();
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
        if (textCapture == 2 && !held.buttons && !held.lx && !held.ly && !held.rx && !held.ry) {
#else
        if (textCapture == 2 && !held.buttons && !held.lx && !held.ly && !held.rx && !held.ry)
#endif
            textCapture = 0;
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
            mappings[0].pressedEdges = mappings[1].pressedEdges = 0;
        }
#endif
        *out = (RuntimeGamepadState){.connected = out->connected};
    }
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
#else
    uint64_t trace = gamepad_game_trace_row();
    if (trace) fprintf(stderr, GAMEPAD_TRACE_TAG " %llu t=%llu read connected=%d buttons=%#llx axes=%d,%d,%d,%d text_capture=%d\n",
                       (unsigned long long)trace, (unsigned long long)runtime_now_ns(), out->connected, (unsigned long long)out->buttons,
                       out->lx, out->ly, out->rx, out->ry, atomic_load(&textCapture));
#endif
#endif
    pthread_mutex_unlock(&gamepadLock);
}
#if defined(GAME_KIRBY)
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)

void runtime_gamepad_read(RuntimeGamepadState *out) { runtime_gamepad_read_player(0, out); }
#endif
#endif
