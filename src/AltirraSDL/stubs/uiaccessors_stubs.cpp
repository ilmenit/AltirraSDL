//	Altirra SDL3 frontend - UI accessor stubs
//
//	Provides implementations of all ATUIGetXxx/ATUISetXxx functions,
//	g_kbdOpts, g_ATUIManager, and related symbols that settings.cpp
//	and other emulation code reference.
//
//	State-storage functions use static variables so that settings.cpp
//	can read/write them through the normal VDRegistryKey path.  UI
//	action functions are no-ops until the ImGui UI implements them.

#include <stdafx.h>
#include <algorithm>
#include <cmath>
#include <SDL3/SDL.h>
#include <vd2/system/vdtypes.h>
#include <vd2/system/vectors.h>
#include <vd2/system/VDString.h>
#include <vd2/system/vdstl.h>
#include "uiaccessors.h"
#include "uiconfirm.h"
#include "uikeyboard.h"
#include "uimenu.h"
#include "uitypes.h"
#include "simulator.h"
#include "diskinterface.h"
#include "devicemanager.h"
#include "gtia.h"
#include "firmwaremanager.h"
#include <at/ataudio/pokey.h>
#include <at/atcore/device.h>
#include <at/atdebugger/target.h>
#include "cpu.h"
#include "debugger.h"
#include "uirender.h"
#include <vd2/system/text.h>
#include "constants.h"
#include "settings.h"
#include "ui_main.h"
#include "uidisplay.h"

#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
#include "input_selection.h"
#include "input_pointer_sdl3.h"
#endif

extern ATSimulator g_sim;
#include <at/atui/uimanager.h>

#ifdef ALTIRRA_NETPLAY_ENABLED
#include "netplay/netplay_glue.h"
#include "netplay/netplay_input.h"
namespace { bool ATUINetplayBlocksWarp() { return ATNetplayGlue::IsActive(); } }
#else
namespace { bool ATUINetplayBlocksWarp() { return false; } }
#endif

// Forward declarations for types used in stub signatures
class ATInputManager;
class IATAsyncDispatcher;
enum ATHardwareMode : uint32;
enum ATMemoryMode : uint32;
enum ATVideoStandard : uint32;

// =========================================================================
// Globals expected by settings.cpp
// =========================================================================

ATUIKeyboardOptions g_kbdOpts = {};
ATUIManager g_ATUIManager;

// ATUIManager stub methods
#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
#include "display/display_custom_effect.h"

const wchar_t *ATUIManager::GetCustomEffectPath() const {
	return ATDisplayCustomEffectGetPath().c_str();
}

void ATUIManager::SetCustomEffectPath(const wchar_t *s, bool reload) {
	ATDisplayCustomEffectSetPath(s, reload);
}
#else
// Libretro and the headless bridge do not own a display pipeline. Keep the
// profile's native path intact without linking a frontend shader loader.
static VDStringW s_customEffectPath;
const wchar_t *ATUIManager::GetCustomEffectPath() const {
	return s_customEffectPath.c_str();
}
void ATUIManager::SetCustomEffectPath(const wchar_t *s, bool) {
	s_customEffectPath = s ? s : L"";
}
#endif

// =========================================================================
// Display filter / stretch
// =========================================================================

static ATDisplayFilterMode s_displayFilterMode = kATDisplayFilterMode_AnySuitable;
ATDisplayFilterMode ATUIGetDisplayFilterMode() { return s_displayFilterMode; }
void ATUISetDisplayFilterMode(ATDisplayFilterMode mode) { s_displayFilterMode = mode; }

static int s_viewFilterSharpness = 0;
int ATUIGetViewFilterSharpness() { return s_viewFilterSharpness; }
void ATUISetViewFilterSharpness(int v) { s_viewFilterSharpness = v; }

static ATDisplayStretchMode s_displayStretchMode = kATDisplayStretchMode_PreserveAspectRatio;
ATDisplayStretchMode ATUIGetDisplayStretchMode() { return s_displayStretchMode; }
void ATUISetDisplayStretchMode(ATDisplayStretchMode mode) { s_displayStretchMode = mode; }

// =========================================================================
// Display indicators
// =========================================================================

static bool s_displayIndicators = true;
bool ATUIGetDisplayIndicators() { return s_displayIndicators; }
void ATUISetDisplayIndicators(bool v) { s_displayIndicators = v; }

static bool s_displayPadIndicators = false;
bool ATUIGetDisplayPadIndicators() { return s_displayPadIndicators; }
void ATUISetDisplayPadIndicators(bool v) { s_displayPadIndicators = v; }

static bool s_drawPadBounds = false;
bool ATUIGetDrawPadBoundsEnabled() { return s_drawPadBounds; }
void ATUISetDrawPadBoundsEnabled(bool v) { s_drawPadBounds = v; }

static bool s_drawPadPointers = true;
bool ATUIGetDrawPadPointersEnabled() { return s_drawPadPointers; }
void ATUISetDrawPadPointersEnabled(bool v) { s_drawPadPointers = v; }

// =========================================================================
// Pointer / mouse
// =========================================================================

static bool s_pointerAutoHide = true;
bool ATUIGetPointerAutoHide() { return s_pointerAutoHide; }
void ATUISetPointerAutoHide(bool v) { s_pointerAutoHide = v; }

static bool s_constrainMouseFS = false;
bool ATUIGetConstrainMouseFullScreen() { return s_constrainMouseFS; }
void ATUISetConstrainMouseFullScreen(bool v) { s_constrainMouseFS = v; }

static bool s_targetPointerVisible = true;
bool ATUIGetTargetPointerVisible() { return s_targetPointerVisible; }
void ATUISetTargetPointerVisible(bool v) { s_targetPointerVisible = v; }

static bool s_mouseAutoCapture = true;
bool ATUIGetMouseAutoCapture() { return s_mouseAutoCapture; }
void ATUISetMouseAutoCapture(bool v) { s_mouseAutoCapture = v; }

static bool s_rawInput = false;
bool ATUIGetRawInputEnabled() { return s_rawInput; }
void ATUISetRawInputEnabled(bool v) { s_rawInput = v; }

// =========================================================================
// Display zoom / pan
// =========================================================================

static float s_displayZoom = 1.0f;
float ATUIGetDisplayZoom() { return s_displayZoom; }
void ATUISetDisplayZoom(float v) { s_displayZoom = v; }

static vdfloat2 s_displayPan = {0, 0};
vdfloat2 ATUIGetDisplayPanOffset() { return s_displayPan; }
void ATUISetDisplayPanOffset(const vdfloat2& v) { s_displayPan = v; }

// =========================================================================
// Menu
// =========================================================================

static bool s_menuAutoHide = false;
bool ATUIIsMenuAutoHideEnabled() { return s_menuAutoHide; }
bool ATUIIsMenuAutoHideActive() { return false; }
void ATUISetMenuAutoHideEnabled(bool v) { s_menuAutoHide = v; }
bool ATUIIsMenuAutoHidden() { return false; }
void ATUISetMenuAutoHidden(bool) {}
void ATUISetMenuHidden(bool) {}
void ATUISetMenuFullScreenHidden(bool) {}

// =========================================================================
// View / output
// =========================================================================

static bool s_showFPS = false;
bool ATUIGetShowFPS() { return s_showFPS; }
void ATUISetShowFPS(bool v) { s_showFPS = v; }

static bool s_quickBarEnabled = true;
bool ATUIGetQuickBarEnabled() { return s_quickBarEnabled; }
void ATUISetQuickBarEnabled(bool v) { s_quickBarEnabled = v; }

// Master Auto-Suggest gate.  When off, every auto-suggest subsystem
// (popup, line numbering, replace-warning) is dormant.  Default on:
// the catalogue is BASIC-only and the engine self-gates on
// ATIsBasicMemoryLayoutValid(), so users running non-BASIC software
// see nothing — turning the master switch on by default costs them
// nothing while making the feature discoverable for BASIC users.
static bool s_autoSuggestMaster = true;
bool ATUIGetAutoSuggestMasterEnabled() { return s_autoSuggestMaster; }
void ATUISetAutoSuggestMasterEnabled(bool v) { s_autoSuggestMaster = v; }

// Autosuggest auto-show-on-edit toggle (test10).  The state lives here
// so AltirraBridgeServer (headless) can also persist it through
// settings.cpp without pulling in ImGui.  The AltirraSDL frontend's
// ATUIAutoSuggest::Is/SetAutoSuggestEnabled thin-wraps this accessor.
static bool s_autoSuggestEnabled = false;
bool ATUIGetAutoSuggestEnabled() { return s_autoSuggestEnabled; }
void ATUISetAutoSuggestEnabled(bool v) { s_autoSuggestEnabled = v; }

// Autosuggest category toggles (all default-on).  These gate the
// engine's BASIC keyword / function / variable handlers; the address
// and CIO-path patterns are always on, matching the engine's
// pre-existing always-available behaviour.
static bool s_autoSuggestStatements = true;
static bool s_autoSuggestFunctions  = true;
static bool s_autoSuggestVariables  = true;
bool ATUIGetAutoSuggestStatementsEnabled() { return s_autoSuggestStatements; }
void ATUISetAutoSuggestStatementsEnabled(bool v) { s_autoSuggestStatements = v; }
bool ATUIGetAutoSuggestFunctionsEnabled()  { return s_autoSuggestFunctions; }
void ATUISetAutoSuggestFunctionsEnabled(bool v)  { s_autoSuggestFunctions = v; }
bool ATUIGetAutoSuggestVariablesEnabled()  { return s_autoSuggestVariables; }
void ATUISetAutoSuggestVariablesEnabled(bool v)  { s_autoSuggestVariables = v; }

// Auto-line-numbering.  Step is clamped to [1, 1000] on read so a
// corrupted settings.ini cannot wedge the feature.
static bool s_autoLineNumberingEnabled = false;
static int  s_autoLineNumberingStep    = 10;
static bool s_autoLineNumberingWarn    = true;   // replace-warning default ON
bool ATUIGetAutoLineNumberingEnabled() { return s_autoLineNumberingEnabled; }
void ATUISetAutoLineNumberingEnabled(bool v) { s_autoLineNumberingEnabled = v; }
int  ATUIGetAutoLineNumberingStep() {
	int s = s_autoLineNumberingStep;
	if (s < 1)    s = 1;
	if (s > 1000) s = 1000;
	return s;
}
void ATUISetAutoLineNumberingStep(int v) {
	if (v < 1)    v = 1;
	if (v > 1000) v = 1000;
	s_autoLineNumberingStep = v;
}
bool ATUIGetAutoLineNumberingShowReplaceWarning() { return s_autoLineNumberingWarn; }
void ATUISetAutoLineNumberingShowReplaceWarning(bool v) { s_autoLineNumberingWarn = v; }

static bool s_autoSuggestTabAccept = true;
bool ATUIGetAutoSuggestTabAcceptEnabled() { return s_autoSuggestTabAccept; }
void ATUISetAutoSuggestTabAcceptEnabled(bool v) { s_autoSuggestTabAccept = v; }

static bool s_autoSuggestShowSyntax = true;
bool ATUIGetAutoSuggestShowSyntaxEnabled() { return s_autoSuggestShowSyntax; }
void ATUISetAutoSuggestShowSyntaxEnabled(bool v) { s_autoSuggestShowSyntax = v; }

// =========================================================================
// Speed control
// =========================================================================

static float s_speedModifier = 0.0f;
float ATUIGetSpeedModifier() { return s_speedModifier; }
void ATUISetSpeedModifier(float v) {
	// Netplay: clamp to the canonical 1x (modifier==0.0 in Altirra's
	// convention) so one peer can't run faster than the other and desync
	// the lockstep ring.
	if (ATUINetplayBlocksWarp()) v = 0.0f;
	s_speedModifier = std::isfinite(v) ? std::clamp(v, -0.99f, 99.0f) : 0.0f;
}

static ATFrameRateMode s_frameRateMode = kATFrameRateMode_Hardware;
ATFrameRateMode ATUIGetFrameRateMode() { return s_frameRateMode; }
void ATUISetFrameRateMode(ATFrameRateMode mode) { s_frameRateMode = mode; }

// Default ON in the SDL3 build: locks the frame pacer to the display refresh
// when it is within 2% of the target NTSC/PAL rate, eliminating the periodic
// ~12s scroll hitch caused by 60.000 Hz vs 59.9227 Hz beat.  See
// main_pacer.cpp:160-168 for the lock logic.  Windows defaults this off
// because the Windows engine has its own clock recovery; SDL3 needs the lock
// to avoid visible stutter on standard 60 Hz displays.
//
// The setter must also push the flag into GTIA — gtia.cpp:1953 reads
// mbVsyncAdaptiveEnabled directly. Mirrors Windows main.cpp:591-599.
static bool s_vsyncAdaptive = true;
bool ATUIGetFrameRateVSyncAdaptive() { return s_vsyncAdaptive; }
void ATUISetFrameRateVSyncAdaptive(bool v) {
	s_vsyncAdaptive = v;
	g_sim.GetGTIA().SetVsyncAdaptiveEnabled(v);
}

static bool s_turbo = false;
static bool s_turboPulse = false;

bool ATUIGetTurbo() { return s_turbo; }
void ATUISetTurbo(bool v) {
	// Refuse to enable warp during an online session — it would run the
	// simulator faster than real time on one peer and instantly diverge
	// the lockstep hash.  Disable requests always go through so the
	// force-clear at session entry still works.
	if (v && ATUINetplayBlocksWarp()) v = false;
	s_turbo = v;
	g_sim.SetTurboModeEnabled(v || s_turboPulse);
}

bool ATUIGetTurboPulse() { return s_turboPulse; }
void ATUISetTurboPulse(bool v) {
	if (v && ATUINetplayBlocksWarp()) v = false;
	s_turboPulse = v;
	g_sim.SetTurboModeEnabled(s_turbo || v);
}

static bool s_slowMotion = false;
bool ATUIGetSlowMotion() { return s_slowMotion; }
void ATUISetSlowMotion(bool v) {
	if (v && ATUINetplayBlocksWarp()) v = false;
	s_slowMotion = v;
}

// =========================================================================
// Fullscreen
// =========================================================================

// ATSetFullscreen(bool) is implemented in main_sdl3.cpp (queries SDL window state).
// ATUIGetFullscreen/ATUIGetDisplayFullscreen query SDL directly.
extern SDL_Window *g_pWindow;
bool ATUIGetFullscreen() {
	return g_pWindow && (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) != 0;
}
bool ATUIGetDisplayFullscreen() { return ATUIGetFullscreen(); }
// ATSetFullscreen(bool) defined in main_sdl3.cpp

// =========================================================================
// System state
// =========================================================================

static bool s_pauseWhenInactive = true;
bool ATUIGetPauseWhenInactive() { return s_pauseWhenInactive; }
void ATUISetPauseWhenInactive(bool v) { s_pauseWhenInactive = v; }

static uint32 s_bootUnloadMask = 0;
uint32 ATUIGetBootUnloadStorageMask() { return s_bootUnloadMask; }
void ATUISetBootUnloadStorageMask(uint32 v) { s_bootUnloadMask = v; }

static VDStringA s_windowCaption;
const char *ATUIGetWindowCaptionTemplate() { return s_windowCaption.c_str(); }
void ATUISetWindowCaptionTemplate(const char *s) { s_windowCaption = s ? s : ""; }

// =========================================================================
// Enhanced text mode
// =========================================================================

// Mirrors Windows main.cpp:2662-2681. Without dispatching into the simulator,
// the System Config "Enhanced Text Mode" radio (ui_system_pages_b.cpp:541)
// silently fails: VirtualScreenHandler is never enabled and POKEY is never
// kicked out of the OS get-byte loop, so Software-mode text never appears.
static ATUIEnhancedTextMode s_enhTextMode = kATUIEnhancedTextMode_None;
ATUIEnhancedTextMode ATUIGetEnhancedTextMode() { return s_enhTextMode; }
void ATUISetEnhancedTextMode(ATUIEnhancedTextMode mode) {
	if (s_enhTextMode == mode)
		return;

	s_enhTextMode = mode;

	switch (mode) {
		case kATUIEnhancedTextMode_None:
		case kATUIEnhancedTextMode_Hardware:
			g_sim.SetVirtualScreenEnabled(false);
			break;

		case kATUIEnhancedTextMode_Software:
			g_sim.SetVirtualScreenEnabled(true);
			g_sim.GetPokey().PushBreak();
			break;
	}
}

// =========================================================================
// Reset flags (uiconfirm.h)
// =========================================================================

static uint32 s_resetFlags = kATUIResetFlag_Default;
uint32 ATUIGetResetFlags() { return s_resetFlags; }
void ATUISetResetFlags(uint32 v) { s_resetFlags = v; }
bool ATUIIsResetNeeded(uint32 flag) { return (s_resetFlags & flag) != 0; }
void ATUIModifyResetFlag(uint32 flag, bool state) {
	if (state) s_resetFlags |= flag; else s_resetFlags &= ~flag;
}

// =========================================================================
// Recording status
// =========================================================================

ATUIRecordingStatus ATUIGetRecordingStatus() { return kATUIRecordingStatus_None; }

// =========================================================================
// Keyboard (uikeyboard.h) — implementations live in
// source/input/keyboard_keymap_sdl3.cpp (port of uikeyboard.cpp lines 1-681).
// =========================================================================

// =========================================================================
// Port menus — SDL3 ImGui port menus are rendered inline in ui_main.cpp.
// These stubs satisfy the linker for code that calls the Win32 port menu
// functions (e.g. settings.cpp after profile switch).  The SDL3 UI
// re-queries ATInputManager directly each frame.
// =========================================================================

void ATInitPortMenus(ATInputManager *) {}
void ATUpdatePortMenus() {}
void ATShutdownPortMenus() {}
void ATReloadPortMenus() {
#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
	ATInputSelection::InvalidateHardwareDefaults();
#endif
}
bool ATUIHandlePortMenuCommand(uint32) { return false; }

// =========================================================================
// Functions forward-declared in settings.cpp
// =========================================================================

void ATSyncCPUHistoryState() {
	const bool enabled = g_sim.GetCPU().IsHistoryEnabled();
	for (auto *device : g_sim.GetDeviceManager()
		->GetInterfaces<IATDeviceDebugTarget>(false, false, false)) {
		uint32 index = 0;
		while (IATDebugTarget *target = device->GetDebugTarget(index++)) {
			if (auto *history = vdpoly_cast<IATDebugTargetHistory *>(target))
				history->SetHistoryEnabled(enabled);
		}
	}
}

// No-op by design. Windows main.cpp:491-553 recomputes frame timing
// constants and pushes audioOutput->SetCyclesPerSecond on every speed/
// framerate setter. The SDL3 frame loop calls UpdatePacerRate() every
// rendered frame (main_sdl3.cpp:2501), which polls
// ATUIGetFrameRateMode/SpeedModifier/SlowMotion/FrameRateVSyncAdaptive and
// pushes audio->SetCyclesPerSecond itself (main_pacer.cpp:481-483). The
// imperative push from setters is therefore redundant on SDL3.
void ATUIUpdateSpeedTiming() {}

// No-op by design. Windows main.cpp:2023-2027 calls pane->OnSize() to
// recompute stretch/aspect on the Win32 HWND display pane. SDL3 re-reads
// ATUIGetDisplayStretchMode/Zoom/Pan every frame in main_sdl3.cpp:960 and
// display_sdl3.cpp, so an explicit relayout call is unnecessary.
void ATUIResizeDisplay() {}

// =========================================================================
// Mouse capture — real SDL3 implementation
// =========================================================================

#include <SDL3/SDL.h>
#include "inputmanager.h"

// The SDL3 window pointer, set by ATUISetMouseCaptureWindow() from main.
static SDL_Window *s_pMouseCaptureWindow = nullptr;
static bool s_mouseCaptured = false;

void ATUISetMouseCaptureWindow(SDL_Window *window) {
	s_pMouseCaptureWindow = window;
}

bool ATUIIsMouseCaptured() {
	return s_mouseCaptured;
}

void ATUICaptureMouse() {
	if (s_mouseCaptured || !s_pMouseCaptureWindow)
		return;

	ATInputManager *im = g_sim.GetInputManager();
	if (!im || !im->IsMouseMapped() || !g_sim.IsRunning())
		return;

	if (im->IsMouseAbsoluteMode()) {
		// Absolute mode (light pen): confine cursor to window
		s_mouseCaptured = SDL_SetWindowMouseGrab(s_pMouseCaptureWindow, true);
	} else {
		// Relative mode (paddle/mouse): hide cursor and use relative motion
		s_mouseCaptured = SDL_SetWindowRelativeMouseMode(s_pMouseCaptureWindow, true);
	}
}

void ATUIReleaseMouse() {
	s_mouseCaptured = false;
#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
	// Includes manual releases via F12, right Alt and the middle button.
	ATInputSDL3_ReleaseMouseInputs();
#endif
	if (!s_pMouseCaptureWindow)
		return;

	// Full-screen confinement also acquires a grab without mouse-input
	// capture. Release it on every focus/UI/suspend exit path as well.
	SDL_SetWindowRelativeMouseMode(s_pMouseCaptureWindow, false);
	SDL_SetWindowMouseGrab(s_pMouseCaptureWindow, false);
#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
	SDL_ShowCursor();
#endif
}

// =========================================================================
// Misc UI functions — no-ops / simple stubs
// =========================================================================

#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
extern IATDisplayPane *ATUIDebuggerGetDisplayPaneInterface();
#endif
IATDisplayPane *ATUIGetDisplayPane() {
#if defined(ALTIRRA_LIBRETRO) || defined(ALTIRRA_BRIDGE_HEADLESS)
	return nullptr;
#else
	return ATUIDebuggerGetDisplayPaneInterface();
#endif
}

// ---------------------------------------------------------------------------
// ATUISwitchHardwareMode — real implementation matching Windows main.cpp
//
// Handles: 5200 mode switching (unload all, default cart, 16K memory),
// profile switching, incompatible kernel reset, NTSC enforcement for 5200,
// and cold reset.
// ---------------------------------------------------------------------------
bool ATUISwitchHardwareMode(VDGUIHandle h, ATHardwareMode mode, bool switchProfiles) {
	ATHardwareMode prevMode = g_sim.GetHardwareMode();
	if (prevMode == mode)
		return true;

	ATDefaultProfile defaultProfile;
	switch (mode) {
		case kATHardwareMode_800:
			defaultProfile = kATDefaultProfile_800;
			break;
		case kATHardwareMode_800XL:
		case kATHardwareMode_130XE:
		default:
			defaultProfile = kATDefaultProfile_XL;
			break;
		case kATHardwareMode_5200:
			defaultProfile = kATDefaultProfile_5200;
			break;
		case kATHardwareMode_XEGS:
			defaultProfile = kATDefaultProfile_XEGS;
			break;
		case kATHardwareMode_1200XL:
			defaultProfile = kATDefaultProfile_1200XL;
			break;
	}

	const uint32 oldProfileId = ATSettingsGetCurrentProfileId();
	const uint32 newProfileId = ATGetDefaultProfileId(defaultProfile);
	const bool switchingProfile = switchProfiles && (newProfileId != kATProfileId_Invalid && newProfileId != oldProfileId);

	// Switch profile if necessary
	if (switchingProfile)
		ATSettingsSwitchProfile(newProfileId);

	// Check if we are switching to or from 5200 mode
	const bool switching5200 = (mode == kATHardwareMode_5200 || prevMode == kATHardwareMode_5200);
	if (switching5200) {
		g_sim.UnloadAll();

		// 5200 mode needs the default cart and 16K memory
		if (mode == kATHardwareMode_5200) {
			g_sim.LoadCartridge5200Default();
			g_sim.SetMemoryMode(kATMemoryMode_16K);
		}
	}

	g_sim.SetHardwareMode(mode);

	// Check for incompatible kernel
	switch (g_sim.GetKernelMode()) {
		case kATKernelMode_Default:
			break;
		case kATKernelMode_XL:
			if (!kATHardwareModeTraits[mode].mbRunsXLOS)
				g_sim.SetKernel(0);
			break;
		case kATKernelMode_5200:
			if (mode != kATHardwareMode_5200)
				g_sim.SetKernel(0);
			break;
		default:
			if (mode == kATHardwareMode_5200)
				g_sim.SetKernel(0);
			break;
	}

	// If we are in 5200 mode, we must be in NTSC
	if (mode == kATHardwareMode_5200 && g_sim.GetVideoStandard() != kATVideoStandard_NTSC) {
		g_sim.SetVideoStandard(kATVideoStandard_NTSC);
		ATUIUpdateSpeedTiming();
	}

	g_sim.ColdReset();

	return true;
}

// ---------------------------------------------------------------------------
// ATUISwitchMemoryMode — real implementation matching Windows main.cpp
//
// Validates memory mode compatibility with hardware mode:
// - 5200: only 16K allowed
// - 800XL: no 48K/52K/8K/24K/32K/40K
// - 1200XL/XEGS/130XE/1400XL: no 48K/52K/8K-40K
// Cold resets after change.
// ---------------------------------------------------------------------------
void ATUISwitchMemoryMode(VDGUIHandle h, ATMemoryMode mode) {
	if (g_sim.GetMemoryMode() == mode)
		return;

	switch (g_sim.GetHardwareMode()) {
		case kATHardwareMode_5200:
			if (mode != kATMemoryMode_16K)
				return;
			break;
		case kATHardwareMode_800XL:
			if (mode == kATMemoryMode_48K ||
				mode == kATMemoryMode_52K ||
				mode == kATMemoryMode_8K ||
				mode == kATMemoryMode_24K ||
				mode == kATMemoryMode_32K ||
				mode == kATMemoryMode_40K)
				return;
			break;
		case kATHardwareMode_1200XL:
		case kATHardwareMode_XEGS:
		case kATHardwareMode_130XE:
		case kATHardwareMode_1400XL:
			if (mode == kATMemoryMode_48K ||
				mode == kATMemoryMode_52K ||
				mode == kATMemoryMode_8K ||
				mode == kATMemoryMode_16K ||
				mode == kATMemoryMode_24K ||
				mode == kATMemoryMode_32K ||
				mode == kATMemoryMode_40K)
				return;
			break;
	}

	g_sim.SetMemoryMode(mode);
	g_sim.ColdReset();
}

// ---------------------------------------------------------------------------
// ATUISwitchKernel — port of Windows main.cpp:1041-1115.
//
// Platform-agnostic: walks the firmware-type table and adjusts hardware
// mode + memory mode to be compatible with the requested kernel ROM.
// Used by compatengine.cpp (auto-switch when a program requires a specific
// kernel) and by the SDL3 ImGui Firmware menu. The previous stub at
// win32_stubs.cpp:230 returned false unconditionally, so compatibility-
// driven kernel switching silently failed.
// ---------------------------------------------------------------------------
static bool ATUISwitchHardwareMode5200_(VDGUIHandle h) {
	if (g_sim.GetHardwareMode() == kATHardwareMode_5200)
		return true;
	return ATUISwitchHardwareMode(h, kATHardwareMode_5200, true);
}

bool ATUISwitchKernel(VDGUIHandle h, uint64 kernelId) {
	if (g_sim.GetKernelId() == kernelId)
		return true;

	ATFirmwareManager& fwm = *g_sim.GetFirmwareManager();

	if (kernelId) {
		ATFirmwareInfo fwinfo;
		if (!fwm.GetFirmwareInfo(kernelId, fwinfo))
			return false;

		const auto hwmode = g_sim.GetHardwareMode();
		const bool canUseXLOS = kATHardwareModeTraits[hwmode].mbRunsXLOS;

		switch (fwinfo.mType) {
			case kATFirmwareType_Kernel1200XL:
				if (!canUseXLOS) {
					if (!ATUISwitchHardwareMode(h, kATHardwareMode_1200XL, true))
						return false;
				}
				break;

			case kATFirmwareType_KernelXL:
				if (!canUseXLOS) {
					if (!ATUISwitchHardwareMode(h, kATHardwareMode_800XL, true))
						return false;
				}
				break;

			case kATFirmwareType_KernelXEGS:
				if (!canUseXLOS) {
					if (!ATUISwitchHardwareMode(h, kATHardwareMode_XEGS, true))
						return false;
				}
				break;

			case kATFirmwareType_Kernel800_OSA:
			case kATFirmwareType_Kernel800_OSB:
				if (hwmode == kATHardwareMode_5200) {
					if (!ATUISwitchHardwareMode(h, kATHardwareMode_800, true))
						return false;
				}
				break;

			case kATFirmwareType_Kernel5200:
				if (!ATUISwitchHardwareMode5200_(h))
					return false;
				break;
		}

		// XL and 1200XL kernels can't run with 48K / 56K — bump to 64K.
		// 16K is OK (600XL configuration).
		switch (fwinfo.mType) {
			case kATFirmwareType_KernelXL:
			case kATFirmwareType_Kernel1200XL:
				switch (g_sim.GetMemoryMode()) {
					case kATMemoryMode_8K:
					case kATMemoryMode_24K:
					case kATMemoryMode_32K:
					case kATMemoryMode_40K:
					case kATMemoryMode_48K:
					case kATMemoryMode_52K:
						g_sim.SetMemoryMode(kATMemoryMode_64K);
						break;
				}
				break;
		}
	}

	g_sim.SetKernel(kernelId);
	g_sim.ColdReset();
	return true;
}

// Mirrors Windows main.cpp:2451-2461: state lives on the disk interfaces, not
// a side-channel static. Without this, settings.cpp save/load round-trips
// `false` because the engine never sees the UI toggle, and drive sounds
// (spindle hum + step clicks) silently never play.
bool ATUIGetDriveSoundsEnabled() {
	return g_sim.GetDiskInterface(0).AreDriveSoundsEnabled();
}
void ATUISetDriveSoundsEnabled(bool v) {
	for (int i = 0; i < 15; ++i)
		g_sim.GetDiskInterface(i).SetDriveSoundsEnabled(v);
}
// Light-pen recalibration: install a one-shot listener on the light
// pen port's trigger-correction event. State machine mirrors the Win32
// ATUIDisplayToolRecalibrateLightPen tool (uidisplaytool.cpp:106-137):
//   stage 0 — wait for any click; record reference (x, y), prompt to
//             click on where the running program drew the target.
//   stage 1/2 — on a click matching the recorded phase, apply
//             ApplyCorrection(refX-x, refY-y) and detach.
// Phases distinguish press (true) from release (false) so the user
// can't accidentally calibrate by completing a click started before
// the calibration tool was active.
//
// The trigger-correction event is fired by ATLightPenController on
// every digital trigger transition (inputcontroller.cpp:1386), which
// already covers SDL3 mouse-button input through the standard input
// manager pipeline — no extra wiring needed.

#include "uirender.h"
#include "inputcontroller.h"

namespace {
	struct ATSDL3LightPenRecal {
		int mState = 0;
		int mReferenceX = 0;
		int mReferenceY = 0;
		bool mActive = false;
		vdfunction<void(bool, int, int)> mFn;
	};

	ATSDL3LightPenRecal g_lightPenRecal;

	void EndLightPenRecal() {
		if (!g_lightPenRecal.mActive)
			return;
		ATLightPenPort *lpp = g_sim.GetLightPenPort();
		if (lpp)
			lpp->OnTriggerCorrectionEvent().Remove(&g_lightPenRecal.mFn);
		if (auto *r = g_sim.GetUIRenderer())
			r->ClearMessage(IATUIRenderer::StatusPriority::Prompt);
		g_lightPenRecal.mActive = false;
		g_lightPenRecal.mState = 0;
	}

	void OnLightPenRecalTrigger(bool state, int x, int y) {
		switch (g_lightPenRecal.mState) {
		case 0:
			if (auto *r = g_sim.GetUIRenderer())
				r->SetMessage(IATUIRenderer::StatusPriority::Prompt,
					L"Recalibrate light pen/gun: Click/fire where reference point was shown by running program");
			g_lightPenRecal.mState = state ? 1 : 2;
			g_lightPenRecal.mReferenceX = x;
			g_lightPenRecal.mReferenceY = y;
			break;

		case 1:
		case 2:
			if (g_lightPenRecal.mState == (state ? 1 : 2)) {
				ATLightPenPort *lpp = g_sim.GetLightPenPort();
				if (lpp)
					lpp->ApplyCorrection(g_lightPenRecal.mReferenceX - x,
						g_lightPenRecal.mReferenceY - y);
				EndLightPenRecal();
			}
			break;
		}
	}
}

void ATUIRecalibrateLightPen() {
	ATLightPenPort *lpp = g_sim.GetLightPenPort();
	if (!lpp)
		return;

	if (g_lightPenRecal.mActive)
		EndLightPenRecal();

	g_lightPenRecal.mState = 0;
	g_lightPenRecal.mFn = OnLightPenRecalTrigger;
	lpp->OnTriggerCorrectionEvent().Add(&g_lightPenRecal.mFn);

	if (auto *r = g_sim.GetUIRenderer())
		r->SetMessage(IATUIRenderer::StatusPriority::Prompt,
			L"Recalibrate light pen/gun: Click/fire on reference point");

	g_lightPenRecal.mActive = true;
}
void ATUIActivatePanZoomTool() { ATUISetPanZoomToolActive(true); }
void ATUIOpenOnScreenKeyboard() {}
// Pending reset input survives focus changes, independently of physical keys.
static bool s_holdKeysActive = false;
bool ATInputSDL3_IsHoldingKeys() { return s_holdKeysActive; }
void ATInputSDL3_SetHoldKeysMode(bool enabled) {
	// This mode is independent of the simulator's pending key selection.
	// A cancelled media load restores both state axes separately.
	s_holdKeysActive = enabled;
	if (auto *renderer = g_sim.GetUIRenderer())
		renderer->SetPendingHoldMode(enabled);
}
void ATInputSDL3_EndHoldKeys() {
	// WarmReset notifies before consuming pending input. Leave that input
	// intact for the simulator's subsequent SetupPendingHeldButtons().
	ATInputSDL3_SetHoldKeysMode(false);
}
void ATUIToggleHoldKeys() {
#ifdef ALTIRRA_NETPLAY_ENABLED
	if (ATNetplayInput::IsSuppressingLocalInput())
		return;
#endif
	if (ATUINetplayBlocksWarp())
		return;
	s_holdKeysActive = !s_holdKeysActive;
	if (!s_holdKeysActive) {
		g_sim.ClearPendingHeldKey();
		g_sim.SetPendingHeldSwitches(0);
	}
	if (auto *renderer = g_sim.GetUIRenderer())
		renderer->SetPendingHoldMode(s_holdKeysActive);
}
bool ATUICanManipulateWindows() { return false; }
bool ATUIIsModalActive() { return false; }

VDGUIHandle ATUIGetMainWindow() { return nullptr; }
VDGUIHandle ATUIGetNewPopupOwner() { return nullptr; }
static bool s_appActive = true;
bool ATUIGetAppActive() { return s_appActive; }
void ATUISetAppActive(bool v) { s_appActive = v; }
void ATUIExit(bool forceNoConfirm) {
#if !defined(ALTIRRA_LIBRETRO) && !defined(ALTIRRA_BRIDGE_HEADLESS)
	extern void ATUIRequestExitSDL3(bool);
	ATUIRequestExitSDL3(forceNoConfirm);
#endif
}

// Device button support — real implementation matching Windows main.cpp.
static uint32 g_devBtnMask = 0;
static uint32 g_devBtnCC = 0;
static void UpdateDevBtnMask() {
	ATDeviceManager& dm = *g_sim.GetDeviceManager();
	uint32 cc = dm.GetChangeCounter();
	if (g_devBtnCC != cc) { g_devBtnCC = cc; uint32 m = 0;
		for (IATDeviceButtons *db : dm.GetInterfaces<IATDeviceButtons>(false, false, false)) m |= db->GetSupportedButtons();
		g_devBtnMask = m; }
}
bool ATUIGetDeviceButtonSupported(uint32 idx) { UpdateDevBtnMask(); return (g_devBtnMask & (1 << idx)) != 0; }
bool ATUIGetDeviceButtonDepressed(uint32 idx) { ATDeviceManager& dm = *g_sim.GetDeviceManager();
	for (IATDeviceButtons *db : dm.GetInterfaces<IATDeviceButtons>(false, false, false))
		if (db->GetSupportedButtons() & (1 << idx)) return db->IsButtonDepressed((ATDeviceButton)idx);
	return false; }
void ATUIActivateDeviceButton(uint32 idx, bool state) { UpdateDevBtnMask();
	if (!(g_devBtnMask & (1 << idx))) return; ATDeviceManager& dm = *g_sim.GetDeviceManager();
	for (IATDeviceButtons *db : dm.GetInterfaces<IATDeviceButtons>(false, false, false)) db->ActivateButton((ATDeviceButton)idx, state); }

void ATUIToggleDeviceButton(ATDeviceButton button) {
	if (!ATUIGetDeviceButtonSupported(button))
		return;
	for (IATDeviceButtons *db : g_sim.GetDeviceManager()->GetInterfaces<IATDeviceButtons>(false, false, false))
		db->ActivateButton(button, !db->IsButtonDepressed(button));
}

void ATUIPressReleaseDeviceButton(ATDeviceButton button) {
	if (!ATUIGetDeviceButtonSupported(button))
		return;
	for (IATDeviceButtons *db : g_sim.GetDeviceManager()->GetInterfaces<IATDeviceButtons>(false, false, false)) {
		db->ActivateButton(button, true);
		db->ActivateButton(button, false);
	}
}

// ATUIGetDefaultScanCodeForCharacter is provided by
// source/input/keyboard_keymap_sdl3.cpp.

void ATUIBootImage(const wchar_t *path) {
	if (path && *path) { VDStringA u8 = VDTextWToU8(VDStringW(path)); ATUIPushDeferred(kATDeferred_BootImage, u8.c_str()); }
}

static IATAsyncDispatcher *s_dispatcher = nullptr;
IATAsyncDispatcher *ATUIGetDispatcher() { return s_dispatcher; }
void ATUISetDispatcher(IATAsyncDispatcher *d) { s_dispatcher = d; }

void ATSetVideoStandard(ATVideoStandard vs) {
	// Matches Windows main.cpp:2644 — set standard + update timing, NO cold reset.
	// Cold reset is handled separately by the caller via ATUIConfirmResetComplete()
	// only if kATUIResetFlag_VideoStandardChange is set.
	if (g_sim.GetHardwareMode() == kATHardwareMode_5200)
		return;
	g_sim.SetVideoStandard(vs);
	ATUIUpdateSpeedTiming();
}

// ATUIGetManager — return our stub global
ATUIManager& ATUIGetManager() { return g_ATUIManager; }

// Enum tables for ATDebuggerSymbolLoadMode and ATDebuggerScriptAutoLoadMode
// are now provided by debugger.cpp (no longer excluded from SDL3 build).

// ATUIGetCommandManager — needed by debuggerautotest.cpp.
// The real global instance (g_ATUICommandMgr) and ATUIGetCommandManager()
// are defined in commands_sdl3.cpp.
