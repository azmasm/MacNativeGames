#if defined(GAME_AOCX) || defined(GAME_P5R) || defined(GAME_W3)
// Legacy mode values kept for the copied backend ABI. Odyssey maps nonzero requests
// to MFX_HALF (60+60 on a 120 Hz screen); the settings panel selects off/on. Guest logic stays 60 Hz.
#else
#if defined(GAME_ACNH)
// TOTK: MetalFX frame interpolation modes, shared by totk_mfx.m (Objective-C) and the pacing in hle_nvn.c (C).
// Animal Crossing: TOTK_MFX and "flag mfx_interp" pick a mode (diagnostics); the settings panel shows interpolation as not
// available, because its scene / depth / camera / UI hooks do not find this game's passes (runtime/settings_panel.h).
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
// Legacy mode values kept for the copied backend ABI. Odyssey maps nonzero requests
// to MFX_HALF (60+60 on a 120 Hz screen); the settings panel selects off/on. Guest logic stays 60 Hz.
#else
// TOTK: MetalFX frame interpolation modes, shared by totk_mfx.m (Objective-C) and the pacing in hle_nvn.c (C).
// Key 2 cycles off -> 30+30 -> half the refresh rate (50+50 at 100 Hz) -> uncapped -> off (user, 2026-10-16 night).
#endif
#endif
#endif
#pragma once
enum { MFX_OFF, MFX_30, MFX_HALF, MFX_MAX, MFX_NMODES };
int mfx_enabled(void);   // the mode of this game frame (0 = off)
#if defined(GAME_AOCX) || defined(GAME_P5R) || defined(GAME_W3)
int mfx_requested(void); // the panel's request, including when a display cannot generate frames

void mfx_set(int mode); // request; applied at the next game-frame boundary
#else
#if defined(GAME_ACNH)
int mfx_requested(void);   // the mode picked (the settings panel), taken over at the next game frame
#else
#if defined(GAME_MK8DX) || defined(GAME_ODYSSEY)
int mfx_requested(void); // the panel's request, including when a display cannot generate frames

void mfx_set(int mode); // request; applied at the next game-frame boundary
#endif
#endif
#endif
