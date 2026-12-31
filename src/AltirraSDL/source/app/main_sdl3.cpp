//	Altirra SDL3 frontend - main entry point
//	Integrates SDL3 window, emulator core, and Dear ImGui UI.
//
//	Frame pacing:
//	  The Windows version uses a waitable timer + error accumulator to
//	  sleep between frames and hit the exact Atari frame rate (~59.92 Hz
//	  NTSC, ~49.86 Hz PAL).  We replicate this with SDL_DelayPrecise()
//	  and SDL_GetPerformanceCounter().  Vsync is still enabled but only
//	  as a secondary backstop; the primary rate limiter is our own timer.

#include <stdafx.h>
#include <SDL3/SDL.h>

// Cooperative lazy-timer scheduler drain (src/system/source/time_sdl3.cpp).
// VDLazyTimer callbacks — disk auto-flush, IDE flush, virtual-folder file
// close — are only dispatched from here, so this must run on every tick of
// the main loop on every platform, not just the browser build.
extern "C" void VDLazyTimerTick();

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

// Forward declaration of the per-tick drain added for the browser build:
// the JS upload/boot bridge (wasm_bridge.cpp).  Main-thread only; invoked
// from the tick lambda inside main().
extern void ATWasmBridgeTick();
extern "C" void ATWasmSyncFSOut();
extern "C" void ATWasmPersistSettings();

// Read by the wizard gate below.  Defined in wasm_bridge.cpp with
// extern "C" linkage so the WASM linker can bind the call site to the
// unmangled symbol the bridge emits — a plain C++ extern declaration
// would be name-mangled and the link would fail.  This declaration must
// live at namespace scope: a function-body-local `extern "C"` is
// ill-formed in C++ and rejected by emcc (and clang/gcc).
extern "C" bool ATWasmBrokerIsActive();
#endif
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <cstring>
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
#  include <strings.h>  // strcasecmp for the first-run silent-defaults pre-scan
#endif
#include <string>
#include <deque>
#include "app/nightly_update.h"
#include "instance_reuse.h"
#include "browser_frame_scheduler.h"
#include "video_output.h"
#include "ramcart_settings.h"
#include "antonia2_device.h"
#include "ui_fujinet.h"
#include "devicemanager.h"
#include <at/atcore/devicevideo.h>

#include <vd2/system/vdtypes.h>
#include <vd2/system/vdalloc.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/registry.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <exception>
#include <at/atcore/media.h>
#include <at/atio/image.h>
#include "uiqueue.h"

#include "crash_report.h"
#include "macos_leak_debug.h"
#include "../os/macos_autorelease_pool.h"
#include <imgui.h>
#include "display_sdl3_impl.h"
#include <vd2/VDDisplay/internal/screenfx.h>
#include "display_backend.h"
#include "display_recovery.h"
#include "display_advisor.h"

#if ALTIRRA_HAS_BAKED_ICON
#include "altirra_icon_data.h"
#endif
// The GL display backend compiles on every platform, including WASM
// (Emscripten routes glXxx calls to its WebGL2 binding via -sUSE_WEBGL2=1
// -sFULL_ES3=1).  See src/AltirraSDL/CMakeLists.txt.
#include "display_backend_gl33.h"
#include "display_backend_sdlgpu.h"
#include "display_backend_sdl.h"
#include "gl_funcs.h"
#include "input_sdl3.h"
#include "input_capture.h"
#include "ui_guided_input.h"
#include "input_selection.h"
#include "touch_controls.h"
#include "touch_widgets.h"
#include "ui_mobile.h"
#include "mobile_gamepad.h"
#include "mobile_internal.h"
#include "ui_confirm_dialog.h"
#include "../ui/gamelibrary/game_library.h"
#include "ui_mode.h"
#include "options.h"
#include "ui_main.h"
#include "input_pointer_sdl3.h"
#include "ui_accessibility.h"
#include "ui_file_dialog_sdl3.h"
#include "ui_autosuggest.h"
#include "ui_debugger.h"
#include "debugger.h"   // IATDebugger + ATDebuggerSymbolLoadMode (used in the __EMSCRIPTEN__ startup block below)
#include "ui_testmode.h"
#ifdef ALTIRRA_CPU_TESTS_ENABLED
#include "cputest_runner.h"
#endif
#ifdef ALTIRRA_BRIDGE_ENABLED
#include "bridge_server.h"
#endif
#ifdef _WIN32
#include "console_win32.h"
#endif
#ifdef ALTIRRA_MCP_ENABLED
#include "mcp/mcp_server.h"
#endif

// Netplay and emote headers are included unconditionally.  When their
// modules are compiled in, the real namespace / functions are visible;
// when they are disabled (e.g. WASM build), each header exposes inline
// no-op stubs under `#ifndef ALTIRRA_NETPLAY_ENABLED` that satisfy the
// call sites in this file without `#ifdef` clutter.  See netplay_glue.h
// for the rationale.
#include "netplay/netplay_glue.h"
#include "netplay/netplay_input.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "netplay/netplay_profile.h"
#endif
#include "ui/emotes/emote_picker.h"
#include "ui/emotes/emote_assets.h"
#include "ui/emotes/emote_netplay.h"
#include "ui/emotes/emote_overlay.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
// ui_netplay.h has no stubs; its only call site
// (ATNetplayUI_Poll, below) is already inside an
// `#ifdef ALTIRRA_NETPLAY_ENABLED` block.
#include "ui/netplay/ui_netplay.h"
#endif
#include "ui_textselection.h"
#include "ui_progress.h"
#include "ui_emuerror.h"
#include "ui_virtual_keyboard.h"

#include "simulator.h"
#include "cassette.h"
#include "diskinterface.h"
#include "uikeyboard.h"
#include <at/ataudio/audiooutput.h>
#include "uiaccessors.h"
#include "inputmanager.h"
#include "inputmap.h"
#include "inputdefs.h"
#include "accel_sdl3.h"
#include "antic.h"
#include "gtia.h"
#include <at/ataudio/pokey.h>
#include "joystick.h"
#include "joystick_sdl3.h"
#include "firmwaremanager.h"
#include "settings.h"
#include "uitypes.h"
#include "uirender.h"

#include <at/atcore/constants.h>
#include <at/atcore/configvar.h>
#include <algorithm>
#include <cmath>
#include "logging.h"
#include <at/atcore/logging.h>
#include "app_internal.h"
#include "frame_delay.h"
#include "frame_timing.h"
#include "presentation_skip.h"
#include "run_ahead.h"
#include "macos_menubar.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#endif

// Header is safe to include on all platforms — the .cpp provides
// no-op stubs for non-Android targets so the call sites don't need
// to be guarded.
#include "android_platform.h"

ATSimulator g_sim;
extern ATUIKeyboardOptions g_kbdOpts;
VDVideoDisplaySDL3 *g_pDisplay = nullptr;
SDL_Window   *g_pWindow   = nullptr;  // non-static: accessed by console_stubs.cpp for fullscreen exit
static SDL_Renderer *g_pRenderer = nullptr;
static IDisplayBackend *g_pBackend = nullptr;
static IATJoystickManager *g_pJoystickMgr = nullptr;
static bool g_running = true;
#ifdef __EMSCRIPTEN__
static ATBrowserFrameScheduler s_browserFrameScheduler;
#endif

static void SuspendBrowserFrameSchedule() {
#ifdef __EMSCRIPTEN__
	s_browserFrameScheduler.Suspend(SDL_GetTicksNS() * 1e-9);
#endif
}
static bool g_winActive = true;
static bool g_headless = false;
enum class ATPacingMode {
	Auto,
	Unlimited,
	Realtime
};
static ATPacingMode g_pacingMode = ATPacingMode::Auto;
// Android/mobile lifecycle: true while the app is backgrounded or the
// window is minimized/hidden.  When set, RenderAndPresent() and the
// simulator tick are both skipped so we do not touch a dead EGL surface
// and do not burn battery while the user cannot see us.
static bool g_appSuspended = false;
static bool g_waitForStartup = false;

enum class StartupGameHandoff { None, AwaitingFrame, FrameReady };
static StartupGameHandoff g_startupGameHandoff = StartupGameHandoff::None;

static void FinishStartupGameHandoff() {
	if (g_startupGameHandoff == StartupGameHandoff::None)
		return;
	g_startupGameHandoff = StartupGameHandoff::None;
	if (auto *audio = g_sim.GetAudioOutput())
		audio->Resume();
}

bool ATIsAppSuspendedSDL3() {
	return g_appSuspended;
}
// MACLEAK DEBUG: true only between PrepareFrame consuming a new emulator
// frame and the next RenderAndPresent upload decision. See MAC_OS_LEAK_DEBUG.md.
static bool g_macLeakNewFrame = false;
uint64_t g_skippedPresentations = 0;
ATUIState g_uiState;

static bool ATParsePacingMode(const char *value, ATPacingMode& out) {
	if (!SDL_strcasecmp(value, "auto")) {
		out = ATPacingMode::Auto;
		return true;
	}

	if (!SDL_strcasecmp(value, "unlimited") || !SDL_strcasecmp(value, "full")
		|| !SDL_strcasecmp(value, "warp") || !SDL_strcasecmp(value, "max")) {
		out = ATPacingMode::Unlimited;
		return true;
	}

	if (!SDL_strcasecmp(value, "realtime") || !SDL_strcasecmp(value, "real")
		|| !SDL_strcasecmp(value, "palntsc") || !SDL_strcasecmp(value, "pal-ntsc")) {
		out = ATPacingMode::Realtime;
		return true;
	}

	return false;
}

static bool ATIsFramePacingDisabled() {
	return g_pacingMode == ATPacingMode::Unlimited
		|| (g_pacingMode == ATPacingMode::Auto && g_headless);
}

#ifdef __EMSCRIPTEN__
extern "C" EMSCRIPTEN_KEEPALIVE
int ATWasmSyncCanvasSize(int logicalW, int logicalH) {
	if (!g_pWindow || logicalW <= 0 || logicalH <= 0)
		return 0;

	// Browser fullscreen/orientation changes can update the canvas CSS box
	// while SDL's fullscreen resize path refuses to resize the drawing
	// buffer. Route the measured CSS size back through SDL so ImGui, GL,
	// input hit testing, and the browser backing store share one basis.
	SDL_SetWindowSize(g_pWindow, logicalW, logicalH);

	if (g_pBackend) {
		int pixelW = 0;
		int pixelH = 0;
		SDL_GetWindowSizeInPixels(g_pWindow, &pixelW, &pixelH);
		if (pixelW > 0 && pixelH > 0)
			g_pBackend->OnResize(pixelW, pixelH);
	}

	extern bool g_wasmSimReady;
	if (g_wasmSimReady) {
		ATTouchControls_ReleaseAll();
		ATUIVirtualKeyboard_ReleaseAll(g_sim);
	}

	return 1;
}
#endif

// Turbo-mode frame drop divisor. In turbo mode we render only 1 of every N
// frames at the GTIA framebuffer-allocation level, which lets the simulator
// run much faster than realtime without paying the per-frame artifacting /
// palette / upload cost. Matches the CVar name and default used by the
// Windows frontend (src/Altirra/source/main.cpp), so an "engine.turbo_fps_
// divisor" entry in settings behaves identically across platforms.
static ATConfigVarInt32 g_ATCVEngineTurboFPSDivisor("engine.turbo_fps_divisor", 16);

// =========================================================================
// Fatal error reporting
// =========================================================================
// Shows a modal message box and logs the failure phase.  SDL_LogError
// routes to logcat on Android (tag "SDL") and stderr everywhere else, so
// the next test cycle can diagnose startup failures without any native
// debugger.  Called from the top-level try/catch in main().
static void ATReportFatal(const char *phase, const char *message) {
	// Layer 1: logcat / stderr.  Works even if everything else is broken.
	SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
		"Altirra: FATAL at phase=%s: %s", phase ? phase : "?", message ? message : "?");

	// Layer 2: persistent crash file.  Read & shown by the next launch via
	// the ImGui crash viewer.  Best-effort; never throws.
	ATCrashReportWrite(phase, message);

	// Layer 3: SDL message box.  Works on desktop and (usually) on Android
	// as long as SDL is up enough to talk to the system.  If SDL video is
	// the thing that failed, this is a silent no-op, which is why layers
	// 1 and 2 exist.
	char buf[1024];
	SDL_snprintf(buf, sizeof buf,
		"Altirra failed to start.\n\nPhase: %s\n\n%s",
		phase ? phase : "?", message ? message : "?");
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
		"Altirra failed to start", buf, g_pWindow);
}

// Android stderr → logcat bridge lives in main_android_bridge.cpp.
#ifdef __ANDROID__
void ATAndroidInstallStderrBridge();
#endif

ATMobileUIState g_mobileState;

// Forward declaration — defined in window placement section below
void ATUpdateWindowedGeometry(SDL_Window *window);

// =========================================================================
// Pan/Zoom tool state
// =========================================================================

static bool g_panZoomActive = false;
static bool g_panZoomDragging = false;
static bool g_panZoomZooming = false;  // Ctrl+LMB zoom mode
static float g_panZoomLastX = 0, g_panZoomLastY = 0;

bool ATUIIsPanZoomToolActive() { return g_panZoomActive; }

void ATUISetPanZoomToolActive(bool active) {
	g_panZoomActive = active;
	g_panZoomDragging = false;
	g_panZoomZooming = false;
	IATUIRenderer *r = g_sim.GetUIRenderer();
	if (r) {
		if (active)
			r->SetStatusMessage(L"Pan/Zoom: LMB to pan, Ctrl+LMB or wheel to zoom, Esc to exit");
		else
			r->SetStatusMessage(nullptr);
	}
}

// =========================================================================
// Event handling
// =========================================================================

static bool g_prevImGuiCapture = false;
static bool g_prevImGuiMouseCapture = false;

// Display destination rectangle — computed each frame by ComputeDisplayRect().
// Declared here (before UpdateMousePosition) so mouse mapping can use it.
// Non-static so ui_main.cpp can read it via ATGetMainDisplayRect().
SDL_FRect g_displayRect = {0, 0, 0, 0};

// Accessor used by the ImGui UI layer to draw the text selection overlay
// and process mouse events over the main display (when the debugger is
// closed and the Atari frame is drawn directly to the SDL framebuffer).
bool ATGetMainDisplayRect(float& x, float& y, float& w, float& h) {
	if (g_displayRect.w <= 0.0f || g_displayRect.h <= 0.0f)
		return false;
	x = g_displayRect.x;
	y = g_displayRect.y;
	w = g_displayRect.w;
	h = g_displayRect.h;
	return true;
}

// Menu bar height from the previous frame.  ComputeDisplayRect() uses this to
// offset the display area below the ImGui menu bar.  Updated each frame after
// ATUIRenderMainMenu() runs.  In fullscreen the menu is hidden and this is 0.
float g_menuBarHeight = 0.0f;

bool ATInputSDL3_GetBeamDistortion(VDDisplayDistortionMapping& mapping) {
	if (ATUIDebuggerIsOpen() || !g_pBackend || !g_pBackend->SupportsScreenFX()
		|| !g_pDisplay || !g_pDisplay->HasScreenFX()
		|| g_displayRect.w <= 0 || g_displayRect.h <= 0
		|| !ATDisplayAdvisor::EffectiveEffects(
			g_uiState.screenEffectsMode != ATUIState::kSFXMode_None))
		return false;

	const auto& fx = g_pDisplay->GetLastScreenFX();
	if (fx.mDistortionX <= 0)
		return false;
	mapping.Init(fx.mDistortionX, fx.mDistortionYRatio,
		g_displayRect.w / g_displayRect.h);
	return true;
}

// Update all mouse position inputs (pad, beam, virtual stick) from pixel coords.
// Matches Windows ATUIVideoDisplayWindow::UpdateMousePosition().
// Mouse coordinates are remapped relative to the display destination rectangle
// so that scaling/aspect ratio correction doesn't break light pen or paddle input.
static void UpdateMousePosition(ATInputManager *im, float mx, float my) {
	// Map mouse position relative to the display rect.
	float dx = 0, dy = 0, dw = 0, dh = 0;
	if (!ATInputSDL3_GetDisplayRect(dx, dy, dw, dh)
		|| dw < 1.0f || dh < 1.0f)
		return;

	// The first and last pixel of the pad represent its full travel. Keep
	// this inverse consistent with the normalized overlay in UpdatePointer.
	const float x = mx - dx, y = my - dy;
	const float sx = dw - 1, sy = dh - 1;
	auto normalize = [](float pos, float span) {
		return span > 0 ? std::clamp(pos / span, 0.0f, 1.0f) * 2 - 1 : 0.0f;
	};
	const float nx = normalize(x, sx), ny = normalize(y, sy);
	im->SetMousePadPos(VDRoundToInt(nx * 65536), VDRoundToInt(ny * 65536));

	// Native MapPixelToBeamPosition samples pixel centers and ignores
	// letterbox motion instead of dragging the pen to the nearest edge.
	if (x >= 0 && y >= 0 && x < dw && y < dh) {
		vdfloat2 pt {(x + 0.5f) / dw, (y + 0.5f) / dh};
		VDDisplayDistortionMapping mapping;
		if (!ATInputSDL3_GetBeamDistortion(mapping) || mapping.MapScreenToImage(pt)) {
			const vdrect32 scan = g_sim.GetGTIA().GetFrameScanArea();
			const float h = scan.left + pt.x * scan.width() - 0.5f;
			const float v = scan.top + pt.y * scan.height() - 0.5f;
			im->SetMouseBeamPos(
				VDRoundToInt((h - 128) * (65536.0f / 94)),
				VDRoundToInt((v - 128) * (65536.0f / 188)));
		}
	}

	// Virtual stick movement occupies the central half of the inscribed square.
	const float span = std::min(sx, sy);
	if (span > 0)
		im->SetMouseVirtualStickPos(VDRoundToInt(nx * (sx / span) * 131072),
			VDRoundToInt(ny * (sy / span) * 131072));
	else
		im->SetMouseVirtualStickPos(0, 0);
}

// Persist every piece of mutable state that lives only in memory:
//   * ATSaveSettings — converts simulator + UI state (HardwareMode,
//     VideoStandard, MemoryMode, BASIC enabled, SIO patch, display
//     filter mode, mounted media, etc.) into registry values.  Without
//     this step the final ATRegistryFlushToDisk only persists what was
//     already in the registry, dropping every runtime-only change.
//   * Game library cache — scan results and play history that are
//     normally written by RecordPlay/scan completion but not on a
//     mid-session background.
//   * VDSaveFilespecSystemData — per-dialog "last used directory" map
//     written separately from the main registry, matched to clean exit.
//   * ATRegistryFlushToDisk — finally serialise the registry-backed
//     settings store (settings.ini on non-Windows SDL3 builds) so a
//     process kill preserves everything above.
//
// Each step has its own try/catch so a failure in any one does not skip
// the others — the final flush always attempts to run.  Mirrors the
// clean-exit save sequence at the bottom of main().  Called from both
// Android suspend (WILL_ENTER_BACKGROUND / TERMINATING) and desktop
// TERMINATING so a forced OS shutdown doesn't lose the user's mounted
// cart/disk or other runtime state.
bool ATPersistAllForSuspend() {
	GameBrowser_UpdatePlayTime(false);
	bool saved = true;
	try {
		ATSaveSettings((ATSettingsCategory)(
			kATSettingsCategory_All & ~kATSettingsCategory_FullScreen
		));
	} catch (...) {
		saved = false;
		SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: ATSaveSettings failed during suspend");
	}
	try {
		if (ATGameLibrary *lib = GetGameLibrary())
			lib->SaveCache();
	} catch (...) {
		SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: game library SaveCache failed during suspend");
	}
	try {
		extern void VDSaveFilespecSystemData();
		VDSaveFilespecSystemData();
	} catch (...) {
		// Best-effort; failure here only loses the file-dialog history.
	}
	try {
		extern bool ATRegistryFlushToDiskChecked();
		return ATRegistryFlushToDiskChecked() && saved;
	} catch (...) {
		SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: registry flush failed during suspend");
		return false;
	}
}

static void ReleaseEmulatorInputsForUI() {
	g_panZoomDragging = false;
	g_panZoomZooming = false;
	ATInputSDL3_ReleaseAllKeys();
	// AppKit may consume the release of a held warp accelerator. Preserve
	// sticky turbo, but always release the temporary key-held pulse.
	ATUISetTurboPulse(false);
	ATUIReleaseMouse();
	ATTouchControls_ReleaseAll();
	ATMobileGamepad_ReleaseAll(g_sim);
	ATUIVirtualKeyboard_ReleaseAll(g_sim);
}

void ATUIReleaseGameplayInputsSDL3() {
	ReleaseEmulatorInputsForUI();
}

#ifdef __ANDROID__
static bool SDLCALL QueueAndroidLifecycleEvent(void *, SDL_Event *event) {
	switch (event->type) {
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
		case SDL_EVENT_DID_ENTER_BACKGROUND:
		case SDL_EVENT_WILL_ENTER_FOREGROUND:
		case SDL_EVENT_DID_ENTER_FOREGROUND:
		case SDL_EVENT_TERMINATING:
		case SDL_EVENT_LOW_MEMORY: {
			// SDL delivers these only to watchers. Queue a copy without
			// invoking the watchers again so the simulator handles it
			// on its own thread.
			SDL_Event queued = *event;
			SDL_PeepEvents(&queued, 1, SDL_ADDEVENT, 0, 0);
			break;
		}
	}
	return true;
}
#endif

static void HandleEvents() {
	ATUIVirtualKeyboard_UpdateHardwareMode(g_sim);
	static bool recoveryOwnedInput = false;
	extern bool ATUIIsGamingLoadScreenActive();
	const bool recoveryActive = ATDisplayRecovery::Active() || ATDisplayAdvisor::Active()
		|| ATNightlyOwnsInput() || ATUIIsEmuErrorDialogOpen()
		|| ATUIIsGamingLoadScreenActive()
		|| (ATUIIsGamingMode() && (ATMobileUI_HasDialog()
			|| ATMobileUI_DialogScreenOwnsInput()
			|| GameBrowser_IsVariantPickerOpen() || ATUIIsConfirmDialogActive()));
	if (recoveryActive && !recoveryOwnedInput)
		ReleaseEmulatorInputsForUI();
	recoveryOwnedInput = recoveryActive;
	ATInputCapture::Update(static_cast<ATJoystickManagerSDL3 *>(
		g_sim.GetJoystickManager()));
	// ImGui reports keyboard capture for every focused debugger window,
	// including the Display pane's invisible interaction surface. Match the
	// native UI: keyboard input belongs to the emulator when Display has
	// focus, and to the debugger when another debugger pane has focus.
	const uint32 debuggerKeyboardPane =
		ATUIDebuggerGetKeyboardFocusPaneId();
	const bool routeKeyboardToEmulator = !ATUIIsGuidedJoystickSetupOpen()
		&& !recoveryActive
		&& (debuggerKeyboardPane
			? debuggerKeyboardPane == kATUIPaneId_Display
			: !ATUIWantCaptureKeyboard());
	const bool uiOwnsKeyboard = !routeKeyboardToEmulator;

	// Detect when the UI starts owning the keyboard (e.g. a menu or debugger
	// text pane is focused) and release all held emulator keys.
	if (uiOwnsKeyboard && !g_prevImGuiCapture)
		ATInputSDL3_ReleaseAllKeys();
	g_prevImGuiCapture = uiOwnsKeyboard;

	// Release mouse capture when ImGui wants the mouse (menu/dialog open)
	bool imguiMouseCapture = !ATInputSDL3_CanRouteMouseToDisplay();
	if (imguiMouseCapture && !g_prevImGuiMouseCapture)
		ATUIReleaseMouse();
	g_prevImGuiMouseCapture = imguiMouseCapture;

	SDL_Event ev;
	while (SDL_PollEvent(&ev)) {
		if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN
			|| ev.type == SDL_EVENT_FINGER_DOWN || ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
			|| ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN || ev.type == SDL_EVENT_DROP_FILE
			|| (ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && abs((int)ev.gaxis.value) > 16000)
			|| (ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION && abs((int)ev.jaxis.value) > 16000))
			ATNightlyNoteInteraction();
		// Android hardware Back button arrives as SDL_SCANCODE_AC_BACK
		// / SDLK_AC_BACK.  Every "back arrow" handler in the UI
		// (ATTouchScreenHeader, mobile dialogs, hamburger, file
		// browser, netplay screens, etc.) listens for ImGuiKey_Escape.
		// Rewrite the event in place so AC_BACK is treated identically
		// to a physical Escape press without having to teach every
		// call-site about a second key.  Physical Escape never
		// surfaces as AC_BACK, so this rewrite is one-way and safe.
		if ((ev.type == SDL_EVENT_KEY_DOWN
		  || ev.type == SDL_EVENT_KEY_UP)
			&& ev.key.scancode == SDL_SCANCODE_AC_BACK)
		{
			ev.key.scancode = SDL_SCANCODE_ESCAPE;
			ev.key.key      = SDLK_ESCAPE;
		}

		// Binding capture owns physical input before shortcuts or UI handlers.
		if (ATInputCapture::HandleEvent(ev))
			continue;

		// Recovery owns controller/touch input, including reserved console
		// buttons. All gameplay acquisitions were released when it opened.
		if (recoveryActive && (ev.type == SDL_EVENT_KEY_DOWN
			|| ev.type == SDL_EVENT_KEY_UP || ev.type == SDL_EVENT_TEXT_INPUT
			|| ev.type == SDL_EVENT_MOUSE_MOTION || ev.type == SDL_EVENT_MOUSE_WHEEL
			|| ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_UP
			|| ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
			|| ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP
			|| ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION
			|| ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN
			|| ev.type == SDL_EVENT_JOYSTICK_BUTTON_UP
			|| ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION
			|| ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION
			|| ev.type == SDL_EVENT_FINGER_DOWN
			|| ev.type == SDL_EVENT_FINGER_UP
			|| ev.type == SDL_EVENT_FINGER_MOTION
			|| ev.type == SDL_EVENT_FINGER_CANCELED)) {
			ATUIProcessEvent(&ev);
			continue;
		}

		// Emote picker open-shortcut: R3 (right stick click) while a
		// netplay lockstep session is live.  Runs before any other
		// gamepad dispatch so the UI opens even in Gaming Mode.
		if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
			&& ev.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK
			&& !ATUIIsGuidedJoystickSetupOpen()
			&& ATNetplayGlue::IsLockstepping())
		{
			ATEmotePicker::Open();
			continue;
		}
		const bool keyboardIs5200 =
			g_sim.GetHardwareMode() == kATHardwareMode_5200;
		const auto keyboardToggle = keyboardIs5200
			? SDL_GAMEPAD_BUTTON_WEST : SDL_GAMEPAD_BUTTON_NORTH;

		// A visible virtual keyboard owns its controller controls before the
		// Gaming Mode global bindings. In particular, LB/RB are Shift/Control
		// here; allowing ATMobileGamepad_HandleEvent() to see them first would
		// open the hamburger or toggle pause instead.
		if (!ATUIIsGuidedJoystickSetupOpen() && g_uiState.showVirtualKeyboard
			&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay()
			&& (!ATUIIsGamingMode()
				|| g_mobileState.currentScreen == ATMobileUIScreen::None))
		{
			if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
				&& (ev.gbutton.button == keyboardToggle
					|| ev.gbutton.button == SDL_GAMEPAD_BUTTON_EAST))
			{
				g_uiState.showVirtualKeyboard = false;
				ATUIVirtualKeyboard_ReleaseAll(g_sim);
				continue;
			}
			// Gaming Mode tracks each finger across both input surfaces.
			const bool mobileTouch = ATUIIsGamingMode() && (
				ev.type == SDL_EVENT_FINGER_DOWN || ev.type == SDL_EVENT_FINGER_UP
				|| ev.type == SDL_EVENT_FINGER_MOTION || ev.type == SDL_EVENT_FINGER_CANCELED);
			if (!mobileTouch && ATUIVirtualKeyboard_HandleEvent(ev, g_sim, true))
				continue;
		}

		// Route touch/gamepad events to Gaming Mode UI before ImGui
		if (ATUIIsGamingMode() && !ATUIIsGuidedJoystickSetupOpen()) {
			if (ATMobileGamepad_HandleEvent(ev, g_sim, g_mobileState))
				continue;
			if (ATMobileUI_HandleEvent(ev, g_mobileState))
				continue;

			// ESC on the emulation screen has a layered meaning that
			// matches the Android Back idiom of "dismiss the topmost
			// transient overlay first":
			//
			//   1. Virtual on-screen Atari keyboard visible → close it.
			//      (Standard Android pattern: Back closes the soft
			//      keyboard before navigating.  Without this branch,
			//      pressing Back with the VKB up would open the
			//      hamburger and leave the keyboard stranded behind it.)
			//   2. A game is running → open the hamburger pause menu,
			//      unless the host wants normal Atari key routing.
			//   3. No game and somehow on None → return to the library.
			if (ev.type == SDL_EVENT_KEY_DOWN
				&& ev.key.key == SDLK_ESCAPE
				&& g_mobileState.currentScreen == ATMobileUIScreen::None)
			{
				if (g_uiState.showVirtualKeyboard) {
					g_uiState.showVirtualKeyboard = false;
					ATUIVirtualKeyboard_ReleaseAll(g_sim);
					continue;
				}
				if (!g_mobileState.gameLoaded) {
					g_mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
					continue;
				}
				if (g_mobileState.escapeOpensMenu) {
					ATMobileUI_OpenMenu(g_sim, g_mobileState);
					continue;
				}
			}
		}

		// Computers use the north face button to avoid adapters that
		// mirror fire onto West. The 5200 preset uses North for PAUSE,
		// so West opens its keypad. The secondary display is touch-only.
		// Skip when a mobile UI screen (hamburger, file browser, etc.)
		// is open — ImGui needs gamepad events for dialog navigation.
		{
			bool mobileUIActive = ATUIIsGamingMode()
				&& (g_mobileState.currentScreen != ATMobileUIScreen::None);
			if (!mobileUIActive && !ATUIIsGuidedJoystickSetupOpen()) {
				if ((!g_uiState.showVirtualKeyboard
						|| ATUIVirtualKeyboard_IsOnSecondaryDisplay())
					&& ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
					&& ev.gbutton.button == keyboardToggle) {
					g_uiState.showVirtualKeyboard = !g_uiState.showVirtualKeyboard;
					if (!g_uiState.showVirtualKeyboard)
						ATUIVirtualKeyboard_ReleaseAll(g_sim);
					else {
						// Gaming Mode and 5200 gamepad polling send physical
						// release deltas. A blanket release would also drop
						// virtual buttons still held on the touch surface.
						const bool keepTouch = ATUIIsGamingMode()
							&& g_mobileState.UseJoystickWithKeyboard();
						bool releaseJoystick = !keyboardIs5200 && !keepTouch;
#ifdef __ANDROID__
						releaseJoystick &= ATUIVirtualKeyboard_GetEffectivePlacement(
								g_uiState.oskPlacement) != kOSKPlacement_SecondScreen;
#endif
						if (releaseJoystick) {
							if (ATInputManager *im = g_sim.GetInputManager())
								im->ReleaseButtons(kATInputCode_JoyClass, 0xFFFF);
						}
						if (!keepTouch)
							ATTouchControls_ReleaseAll();
						else
							ATTouchControls_SetConsoleKeysVisible(false);
					}
					continue;
				}
			}
		}

		ATUIProcessEvent(&ev);

		switch (ev.type) {
		case SDL_EVENT_QUIT:
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			// Test-mode runs are non-interactive: a SIGTERM/SIGINT or a
			// programmatic SDL_EVENT_QUIT (e.g. from the test-mode `quit`
			// command) means "exit now".  Skip the Confirm Exit modal —
			// there is no human to dismiss it, and leaving the dialog up
			// would wedge the process and also pollute any screenshot
			// the test driver takes around shutdown time.
			if (g_uiState.exitConfirmed || g_testModeEnabled)
				g_running = false;
			else if (!g_uiState.showExitConfirm)
				g_uiState.showExitConfirm = true;  // Render loop will open the popup
			break;

		case SDL_EVENT_KEY_DOWN:
			// Cmd+Return toggles fullscreen (macOS green-button equivalent)
			if (ev.key.scancode == SDL_SCANCODE_RETURN && (ev.key.mod & SDL_KMOD_GUI)) {
				bool isFS = (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) != 0;
				ATSetFullscreen(!isFS);
				break;
			}

			// Right-Alt releases mouse capture (matches Windows behavior)
			if (ATUIIsMouseCaptured() && ev.key.scancode == SDL_SCANCODE_RALT) {
				ATUIReleaseMouse();
				break;
			}

			// ESC exits Pan/Zoom tool
			if (g_panZoomActive && ev.key.key == SDLK_ESCAPE && !ATUIWantCaptureKeyboard()) {
				ATUISetPanZoomToolActive(false);
				break;
			}

			// Shortcut capture mode (rebinding UI)
			if (g_shortcutCaptureActive) {
				ATUIHandleShortcutCapture(ev.key);
				break;
			}

			{
				// When a gaming mode screen is open, ImGui owns all
				// keyboard input for navigation (arrows, enter, etc.).
				// Skip accelerator dispatch and game input so keys
				// don't double-fire.
				bool gamingScreenOpen = ATUIIsGamingMode()
					&& g_mobileState.currentScreen != ATMobileUIScreen::None;

				// Accelerator table dispatch (matches Windows ATUIActivateVirtKeyMapping)
				// Priority: Global → Debugger → Display
				bool handled = false;
				if (!gamingScreenOpen && !ATUIIsGuidedJoystickSetupOpen() && !ev.key.repeat) {
					handled = ATUISDLActivateAccelKey(ev.key, false, kATUIAccelContext_Global);

					if (!handled
						&& debuggerKeyboardPane
						&& debuggerKeyboardPane != kATUIPaneId_Display)
						handled = ATUISDLActivateAccelKey(ev.key, false, kATUIAccelContext_Debugger);

					if (!handled && routeKeyboardToEmulator)
						handled = ATUISDLActivateAccelKey(ev.key, false, kATUIAccelContext_Display);
				}

				// Autosuggest popup (test10) consumes Up/Down/PgUp/PgDn/Esc
				// while open, and Enter once an item has been selected by
				// arrow navigation.  Must run AFTER the accel table (so
				// the user's bound Alt+, hotkey still triggers the popup
				// itself) but BEFORE forwarding to the emulator (so the
				// keys don't double-fire as both popup navigation and
				// Atari editor input).  Skip when ImGui owns the
				// keyboard (e.g. the debugger console input field is
				// focused) — Up/Down should navigate that history, not
				// the popup.
				if (!handled
					&& routeKeyboardToEmulator
					&& ATUIAutoSuggest::IsPopupOpen()
					&& ATUIAutoSuggest::HandleKeyDown(ev.key))
				{
					handled = true;
				}

				if (!handled && routeKeyboardToEmulator)
					ATInputSDL3_HandleKeyDown(ev.key);
			}
			break;

		case SDL_EVENT_KEY_UP: {
			// Dispatch key-up through accel tables (handles PulseWarpOff on F1 release).
			// Check all contexts symmetrically with key-down dispatch.
			// Skip when a gaming mode screen owns the keyboard (matches KEY_DOWN guard).
			bool gamingScreenOpenUp = ATUIIsGamingMode()
				&& g_mobileState.currentScreen != ATMobileUIScreen::None;
			if (!gamingScreenOpenUp && !ATUIIsGuidedJoystickSetupOpen()) {
				ATUISDLActivateAccelKey(ev.key, true, kATUIAccelContext_Global);
				if (debuggerKeyboardPane
					&& debuggerKeyboardPane != kATUIPaneId_Display)
					ATUISDLActivateAccelKey(ev.key, true, kATUIAccelContext_Debugger);
				if (routeKeyboardToEmulator)
					ATUISDLActivateAccelKey(ev.key, true, kATUIAccelContext_Display);
			}

			if (routeKeyboardToEmulator && !ATUIIsGuidedJoystickSetupOpen()) {
				// Suppress emulator key-up for keys bound in accel tables
				// (replaces hardcoded F1/F5/F7/.../F12 list)
				uint32 upVk = SDLScancodeToVK(ev.key.scancode);
				if (upVk == kATInputCode_None || !ATUIFindBoundKey(upVk, ev.key.mod, ev.key.scancode))
					ATInputSDL3_HandleKeyUp(ev.key);
			}
			break;
		}

		case SDL_EVENT_TEXT_INPUT:
			if (ATUIDebuggerHandleTextInput(ev.text.text))
				break;
			if (routeKeyboardToEmulator && !ATUIIsGuidedJoystickSetupOpen())
				ATInputSDL3_HandleTextInput(ev.text.text);
			break;

		case SDL_EVENT_MOUSE_MOTION:
			// Pan/Zoom tool: handle drag
			if (g_panZoomActive && ATInputSDL3_CanRouteMouseToDisplay() && (g_panZoomDragging || g_panZoomZooming)) {
				float dx = ev.motion.x - g_panZoomLastX;
				float dy = ev.motion.y - g_panZoomLastY;
				g_panZoomLastX = ev.motion.x;
				g_panZoomLastY = ev.motion.y;

				if (g_panZoomZooming) {
					// Ctrl+LMB drag: vertical motion zooms
					float oldZoom = ATUIGetDisplayZoom();
					float newZoom = oldZoom * powf(2.0f, -dy / 100.0f);
					newZoom = std::clamp(newZoom, 0.01f, 100.0f);
					ATUISetDisplayZoom(newZoom);
				} else {
					// LMB drag: pan (use display rect size for consistent feel,
					// matching Windows ATUIDisplayToolPanAndZoom which uses outputRect)
					float dw = g_displayRect.w;
					float dh = g_displayRect.h;
					if (dw > 0 && dh > 0) {
						vdfloat2 pan = ATUIGetDisplayPanOffset();
						pan.x -= dx / dw;
						pan.y -= dy / dh;
						pan.x = std::clamp(pan.x, -10.0f, 10.0f);
						pan.y = std::clamp(pan.y, -10.0f, 10.0f);
						ATUISetDisplayPanOffset(pan);
					}
				}
				break;
			}
			if (ATInputSDL3_CanRouteMouseToDisplay()) {
				ATInputManager *im = g_sim.GetInputManager();
				// Forward motion when captured, or in absolute mode without
				// auto-capture (matches Windows OnMouseMove line 1400).
				if (im && (ATUIIsMouseCaptured() ||
					(!ATUIGetMouseAutoCapture() && im->IsMouseAbsoluteMode())))
				{
					if (im->IsMouseAbsoluteMode()) {
						UpdateMousePosition(im, ev.motion.x, ev.motion.y);
					} else {
						// Relative mode: forward deltas for paddle/trackball
						ATInputSDL3_RelativeMotion(*im, ev.motion.xrel, ev.motion.yrel);
					}
				}
			}
			break;

		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			// Pan/Zoom tool: start drag
			if (g_panZoomActive && ATInputSDL3_CanRouteMouseToDisplay() &&
				ev.button.button == SDL_BUTTON_LEFT) {
				g_panZoomLastX = ev.button.x;
				g_panZoomLastY = ev.button.y;
				SDL_Keymod mod = SDL_GetModState();
				if (mod & SDL_KMOD_CTRL) {
					g_panZoomZooming = true;
					g_panZoomDragging = false;
				} else {
					g_panZoomDragging = true;
					g_panZoomZooming = false;
				}
				break;
			}
			if (ATInputSDL3_CanRouteMouseToDisplay()) {
				auto *im = g_sim.GetInputManager();
				if (!im || !im->IsMouseMapped() || (SDL_GetModState() & SDL_KMOD_ALT))
					break;

				if (im->HasNonBeamPointer()) {
					float x, y, w, h;
					if (!ATInputSDL3_GetDisplayRect(x, y, w, h)
						|| ev.button.x < x || ev.button.x >= x + w
						|| ev.button.y < y || ev.button.y >= y + h)
						break;
				}

				// An unmapped middle button releases capture even while
				// paused. A mapped one is a normal controller button.
				if (ev.button.button == SDL_BUTTON_MIDDLE
					&& !im->IsInputMapped(0, kATInputCode_MouseMMB)) {
					if (ATUIIsMouseCaptured())
						ATUIReleaseMouse();
					break;
				}

				if (!g_sim.IsRunning())
					break;
				if (!ATUIIsMouseCaptured() && ATUIGetMouseAutoCapture()) {
					if (ev.button.button == SDL_BUTTON_LEFT)
						ATUICaptureMouse();
					break;
				}

				if (ATUIIsMouseCaptured() || im->IsMouseAbsoluteMode()) {
					if (im->IsMouseAbsoluteMode())
						UpdateMousePosition(im, ev.button.x, ev.button.y);
					if (const uint32 code = ATInputSDL3_MouseButtonCode(ev.button.button))
						im->OnButtonDown(0, code);
				}
			}
			break;

		case SDL_EVENT_MOUSE_BUTTON_UP:
			// Pan/Zoom tool: end drag
			if (g_panZoomActive && ev.button.button == SDL_BUTTON_LEFT) {
				g_panZoomDragging = false;
				g_panZoomZooming = false;
				break;
			}
			// A menu or another pane can take ownership between down and
			// up, even within a single SDL event batch.
			if (auto *im = g_sim.GetInputManager()) {
				if (const uint32 code = ATInputSDL3_MouseButtonCode(ev.button.button))
					im->OnButtonUp(0, code);
			}
			break;

		case SDL_EVENT_MOUSE_WHEEL:
			// Pan/Zoom tool: wheel to zoom (pinned to cursor)
			if (g_panZoomActive && ATInputSDL3_CanRouteMouseToDisplay() && ev.wheel.y != 0) {
				float oldZoom = ATUIGetDisplayZoom();
				float newZoom = oldZoom * powf(2.0f, ev.wheel.y / 4.0f);
				newZoom = std::clamp(newZoom, 0.01f, 100.0f);

				// Pinned zoom: keep the point under cursor stationary.
				// The display rect uses: left = w*(relOrigin.x - 1) + vW/2
				// where relOrigin = {0.5,0.5} - pan, w = baseW*zoom.
				// For cursor at (sx,sy), its fractional position in the display:
				//   frac = (sx - left) / w = (sx - vW/2)/w - relOrigin.x + 1
				//        = (sx - vW/2)/w + 0.5 + pan.x
				// After zoom change we need: same frac at same sx, so:
				//   newPan.x = pan.x + (sx - vW/2)*(1/oldW - 1/newW)
				// Since oldW = g_displayRect.w and newW = oldW * (newZoom/oldZoom):
				float mx, my;
				SDL_GetMouseState(&mx, &my);
				int winW, winH;
				SDL_GetWindowSize(g_pWindow, &winW, &winH);
				float dw = g_displayRect.w;
				float dh = g_displayRect.h;
				if (dw > 0 && dh > 0 && winW > 0 && winH > 0) {
					float zoomRatio = newZoom / oldZoom;
					float cxOff = mx - winW * 0.5f;  // cursor offset from viewport center
					float cyOff = my - winH * 0.5f;

					vdfloat2 pan = ATUIGetDisplayPanOffset();
					pan.x += (cxOff / dw) * (1.0f - 1.0f / zoomRatio);
					pan.y += (cyOff / dh) * (1.0f - 1.0f / zoomRatio);
					pan.x = std::clamp(pan.x, -10.0f, 10.0f);
					pan.y = std::clamp(pan.y, -10.0f, 10.0f);
					ATUISetDisplayPanOffset(pan);
				}

				ATUISetDisplayZoom(newZoom);
				break;
			}
			// Mouse wheel is always forwarded to input manager (matches
			// Windows which doesn't require capture for wheel events).
			if (ATInputSDL3_CanRouteMouseToDisplay()) {
				ATInputManager *im = g_sim.GetInputManager();
				if (im) {
					if (ev.wheel.y != 0)
						im->OnMouseWheel(0, ev.wheel.y);
					if (ev.wheel.x != 0)
						im->OnMouseHWheel(0, ev.wheel.x);
				}
			}
			break;

		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			// Release pan/zoom drag on mouse leave
			g_panZoomDragging = false;
			g_panZoomZooming = false;
			// Reset virtual stick to center when mouse leaves window
			// (matches Windows OnMouseLeave)
			{
				ATInputManager *im = g_sim.GetInputManager();
				if (im)
					im->SetMouseVirtualStickPos(0, 0);
			}
			break;

		case SDL_EVENT_GAMEPAD_ADDED:
		case SDL_EVENT_JOYSTICK_ADDED:
			// Devices without an SDL gamepad mapping (rare arcade
			// sticks, generic HID pads) only fire JOYSTICK_ADDED.
			// RescanForDevices() filters via SDL_IsGamepad internally.
			if (g_pJoystickMgr)
				g_pJoystickMgr->RescanForDevices();
			break;

		case SDL_EVENT_GAMEPAD_REMOVED:
		case SDL_EVENT_JOYSTICK_REMOVED:
			ATMobileGamepad_ReleaseAll(g_sim);
			if (g_uiState.showVirtualKeyboard
				&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay())
				ATUIVirtualKeyboard_ReleaseAll(g_sim);
			// RescanForDevices only adds new devices.  For removal,
			// the SDL3-specific manager exposes CloseGamepad(), which
			// despite its historical name handles both gamepads and
			// raw-HID joysticks. Devices without an SDL gamepad mapping
			// only fire JOYSTICK_REMOVED; mapped gamepads fire both.
			// Use the correct union member for each event type to keep
			// strict-aliasing rules happy.
			if (g_pJoystickMgr) {
				const SDL_JoystickID which =
					(ev.type == SDL_EVENT_GAMEPAD_REMOVED)
						? ev.gdevice.which
						: ev.jdevice.which;
				static_cast<ATJoystickManagerSDL3 *>(g_pJoystickMgr)->CloseGamepad(which);
			}
			break;

		case SDL_EVENT_DROP_BEGIN:
			g_dragDropState.active = true;
			g_dragDropState.hasPosition = false;
			g_dragDropState.x = ev.drop.x;
			g_dragDropState.y = ev.drop.y;
			break;
		case SDL_EVENT_DROP_POSITION:
			g_dragDropState.hasPosition = true;
			g_dragDropState.x = ev.drop.x;
			g_dragDropState.y = ev.drop.y;
			break;
		case SDL_EVENT_DROP_COMPLETE:
			g_dragDropState.active = false;
			g_dragDropState.hasPosition = false;
			break;
		case SDL_EVENT_DROP_FILE: {
			g_dragDropState.active = false;
			const char *file = ev.drop.data;
			if (file) {
				// Some SDL platform backends provide the final file event without
				// coordinates even though DROP_POSITION was delivered.  Prefer the
				// last valid position in that case, otherwise a file dropped onto an
				// explorer can incorrectly fall through to the boot handler.
				float dx = g_dragDropState.hasPosition ? g_dragDropState.x : ev.drop.x;
				float dy = g_dragDropState.hasPosition ? g_dragDropState.y : ev.drop.y;
				if (!g_dragDropState.hasPosition && dx == 0.0f && dy == 0.0f)
					SDL_GetMouseState(&dx, &dy);
				// Each Explorer checks the actual ImGui window stack, so the
				// visible destination owns the drop regardless of render order.
				if (!ATUIXEXExplorerHandleDrop(file, dx, dy)
					&& !ATUICartridgeExplorerHandleDrop(file, dx, dy)
					&& !ATUIDiskExplorerHandleDrop(file, dx, dy)
					&& !ATUIFirmwareManagerHandleDrop(file, dx, dy)) {
					ATUIPushDeferred(kATDeferred_BootImage, file);
				}
			}
			break;
		}

		case SDL_EVENT_WINDOW_RESIZED:
			ATUpdateWindowedGeometry(g_pWindow);
#ifdef __EMSCRIPTEN__
			// Browser-initiated fullscreen (our HTML "Full Screen" button
			// calls document.documentElement.requestFullscreen) updates
			// SDL's idea of the window size to the desktop-mode dimensions
			// — SDL3 catches the document fullscreenchange and synthesises
			// a RESIZED event with display->desktop_mode.w/h — but it does
			// NOT resize the canvas drawing buffer to match.  SDL's
			// Emscripten_HandleResize bails out as soon as
			// SDL_WINDOW_FULLSCREEN is set, on the assumption that SDL's
			// own fullscreen path owns the canvas size; that path is only
			// used when the C side calls SDL_SetWindowFullscreen, not
			// when the page-level fullscreen API is invoked from JS.
			//
			// The result: window->w/h and mWinW/mWinH jump to 1920×1080
			// while canvas.width/.height stay at the pre-fullscreen size
			// (e.g. 1920×1030).  glViewport then renders past the top
			// edge of the framebuffer; rows beyond the actual buffer are
			// silently discarded and the user sees the top of the Atari
			// display clipped.
			//
			// Force-sync the drawing buffer to window->w/h here.
			// SDL_SetWindowSize routes through Emscripten_SetWindowSize,
			// which calls emscripten_set_canvas_element_size with the
			// matching pixel size.  When the size already matches
			// (the common case — a normal CSS-driven resize where SDL
			// already updated the canvas), SDL_SendWindowEvent's
			// equality check short-circuits the redundant RESIZED event,
			// so there's no recursion or duplicated work.
			if (g_pWindow) {
				int logW, logH;
				SDL_GetWindowSize(g_pWindow, &logW, &logH);
				if (logW > 0 && logH > 0)
					SDL_SetWindowSize(g_pWindow, logW, logH);
			}
#endif
			if (g_pBackend) {
				int w, h;
				SDL_GetWindowSizeInPixels(g_pWindow, &w, &h);
				g_pBackend->OnResize(w, h);
			}
#ifdef __ANDROID__
			// Orientation change / rotation → safe insets change too.
			ATAndroid_InvalidateSafeInsets();
#endif
			// A resize/orientation change can move every virtual touch
			// target while fingers are still down.  Release acquired
			// emulator-side state so directions/buttons do not survive
			// into the new layout if the matching finger-up is lost or
			// lands in a different coordinate basis.
			ATTouchControls_ReleaseAll();
			ATUIVirtualKeyboard_ReleaseAll(g_sim);
			break;
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
			if (g_pBackend) {
				int w, h;
				SDL_GetWindowSizeInPixels(g_pWindow, &w, &h);
				g_pBackend->OnResize(w, h);
			}
#ifdef __ANDROID__
			ATAndroid_InvalidateSafeInsets();
#endif
			ATTouchControls_ReleaseAll();
			ATUIVirtualKeyboard_ReleaseAll(g_sim);
			break;
		case SDL_EVENT_WINDOW_MOVED:
			ATUpdateWindowedGeometry(g_pWindow);
			break;

		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			g_winActive = true;
			// Match Windows uivideodisplaywindow.cpp:1693 (OnSetFocus) —
			// re-enable input mapping when the window regains focus.
			if (ATInputManager *im = g_sim.GetInputManager()) {
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (!ATNetplayInput::IsActive())
#endif
					im->SetRestrictedMode(false);
			}
			break;

		// -------- Android / mobile lifecycle --------
		// On Android SDL3 sends these when the activity is paused/resumed
		// or the OS is about to kill the process.  While suspended, the
		// EGL surface may be destroyed — we MUST NOT call into the display
		// backend (glViewport / SDL_GL_SwapWindow) until we are resumed,
		// or the app will SIGSEGV. Desktop minimize/restore events are
		// handled independently and must not suspend emulation.
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
			GameBrowser_UpdatePlayTime(false);
			ATDisplayRecovery::Suspend();
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: WILL_ENTER_BACKGROUND — releasing input");
			ReleaseEmulatorInputsForUI();
			ATUICancelPendingMediaLoads();
#ifdef __ANDROID__
#ifdef ALTIRRA_NETPLAY_ENABLED
			// Stop gameplay and release session inputs before restoring the
			// user's game. Save the restored game, never the online session.
			ATNetplayGlue::DisconnectActive();
#endif
			if (g_mobileState.autoSaveOnSuspend && !g_uiState.exitConfirmed)
				ATMobileUI_SaveSuspendState(g_sim, g_mobileState);
			// Persist Machine/Display/Acceleration/Boot/View state plus
			// the game library cache — they are not held in the registry
			// until ATSaveSettings runs, and the OS will likely kill the
			// process without ever returning to the clean-exit path.
			ATPersistAllForSuspend();
#endif
			ATMobileUI_NoteBackgroundSession(g_mobileState);
			ATMobileUI_SettleStartupRestore(true);
			break;

		case SDL_EVENT_DID_ENTER_BACKGROUND:
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: DID_ENTER_BACKGROUND — suspending render/sim");
			g_appSuspended = true;
			if (g_pBackend)
				g_pBackend->ReleaseWindowSurface();
#ifdef __ANDROID__
			if (IATAudioOutput *ao = g_sim.GetAudioOutput())
				ao->SetMute(true);
#endif
			break;

		case SDL_EVENT_WILL_ENTER_FOREGROUND:
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: WILL_ENTER_FOREGROUND");
			break;

		case SDL_EVENT_DID_ENTER_FOREGROUND:
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: DID_ENTER_FOREGROUND — resuming");
			g_appSuspended = false;
#ifdef __ANDROID__
			if (IATAudioOutput *ao = g_sim.GetAudioOutput())
				ao->SetMute(g_mobileState.audioMuted);
			ATAndroid_InvalidateSafeInsets();
			ATAndroid_InvalidateStorageVolumes();
			ATMobileUI_InvalidateFileBrowser();
			// Re-apply immersive mode — Android can reset the system UI
			// flags when the activity is recreated (e.g. coming back
			// from a permission dialog or another fullscreen app), so
			// the bars would reappear without this re-call.
			ATAndroid_SetImmersiveMode(g_mobileState.fullScreenImmersive);
#endif
			break;

		case SDL_EVENT_TERMINATING:
			ATUICancelPendingMediaLoads();
			// Last chance before the OS kills the process.  Snapshot
			// the emulator state (mobile only) and persist every piece
			// of mutable settings + cache state to disk.  Without the
			// full ATSaveSettings pass, runtime-only state (mounted
			// cart/disk, machine settings changed this session) would
			// be dropped because the registry snapshot was never
			// refreshed from the live simulator.
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: TERMINATING — flushing settings");
#ifdef ALTIRRA_NETPLAY_ENABLED
			ATNetplayGlue::DisconnectActive();
#endif
#ifdef __ANDROID__
			if (g_mobileState.autoSaveOnSuspend && !g_uiState.exitConfirmed)
				ATMobileUI_SaveSuspendState(g_sim, g_mobileState);
			ATMobileUI_NoteBackgroundSession(g_mobileState);
#endif
			ATPersistAllForSuspend();
			g_running = false;
			break;

		case SDL_EVENT_LOW_MEMORY:
			// No caches to drop yet, but keep the handler so the hook exists
			// when we add the library/scraper/thumbnail cache later.
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: LOW_MEMORY");
			break;

		// NOTE: intentionally not hooking SDL_EVENT_WINDOW_MINIMIZED /
		// HIDDEN / RESTORED / SHOWN into g_appSuspended.  On desktop,
		// minimize is already governed by the user's "Pause when
		// inactive" setting via FOCUS_LOST, and some users rely on
		// background-run behavior.  On Android, the authoritative EGL-
		// surface-loss signal is DID_ENTER_BACKGROUND (handled above),
		// not WINDOW_HIDDEN, so those handlers would only muddle things.

		case SDL_EVENT_WINDOW_FOCUS_LOST:
			ATSDLAccessibilityFocusLost();
			g_winActive = false;
			// Absolute neutral events (virtual stick and touch axes) must
			// reach the controller before restricted mode filters them.
			ReleaseEmulatorInputsForUI();
			if (ATInputManager *im = g_sim.GetInputManager())
				im->SetRestrictedMode(true);
			break;

		default:
			break;
		}
	}
}

// =========================================================================
// Display destination rectangle
// =========================================================================
// Ported from ATDisplayPane::ResizeDisplay() in uidisplay.cpp (lines 1992-2103).
// Computes where the emulator frame should be rendered within the SDL window,
// accounting for stretch mode, pixel aspect ratio, integer scaling, zoom, and pan.

static SDL_FRect ComputeDisplayRect() {
	int winW, winH;
	SDL_GetWindowSize(g_pWindow, &winW, &winH);

	// Reserve space for the menu bar at the top.  g_menuBarHeight is updated
	// each frame after the menu bar is rendered (we use the previous frame's
	// value which is stable).  In fullscreen the menu is hidden and this is 0.
	float menuH = g_menuBarHeight;

	float viewportW = (float)winW;
	float viewportH = (float)winH - menuH;

	// Reserve space for the virtual keyboard panel if visible
	{
		float kbdTop, kbdBottom, kbdRight;
		ATUIVirtualKeyboard_GetDisplayInset(
			g_uiState.showVirtualKeyboard && (!ATUIIsGamingMode()
				|| g_mobileState.currentScreen == ATMobileUIScreen::None),
			g_uiState.oskPlacement, kbdTop, kbdBottom, kbdRight);
		menuH += kbdTop;
		viewportW -= kbdRight;
		viewportH -= kbdTop + kbdBottom;
	}

	float w = viewportW;
	float h = viewportH;

	if (w < 1.0f) w = 1.0f;
	if (h < 1.0f) h = 1.0f;

	const auto& gtia = g_sim.GetGTIA();
	int sourceW = 1, sourceH = 1;
	bool rgb32 = false;
	gtia.GetRawFrameFormat(sourceW, sourceH, rgb32);
	double sourcePAR = gtia.GetPixelAspectRatio();
	bool exactPixels = false;
	const bool alternate = ATSDLGetVideoOutputGeometry(
		sourceW, sourceH, sourcePAR, exactPixels);
	const ATDisplayStretchMode stretchMode = ATUIGetDisplayStretchMode();

	if (alternate) {
		const auto size = ATSDLComputeVideoOutputSize(sourceW, sourceH,
			sourcePAR, exactPixels, w, h, stretchMode,
			SDL_GetWindowPixelDensity(g_pWindow));
		w = size.x;
		h = size.y;
	} else if (stretchMode == kATDisplayStretchMode_PreserveAspectRatio
		|| stretchMode == kATDisplayStretchMode_IntegralPreserveAspectRatio)
	{
		const float fsw = (float)((double)sourceW * sourcePAR);
		const float fsh = (float)sourceH;
		float zoom = std::min(w / fsw, h / fsh);

		if (stretchMode == kATDisplayStretchMode_IntegralPreserveAspectRatio && zoom > 1.0f) {
			// Small leeway for rounding errors (matches Windows).
			zoom = std::floor(zoom * 1.0001f);
		}

		w = fsw * zoom;
		h = fsh * zoom;
	} else if (stretchMode == kATDisplayStretchMode_SquarePixels
		|| stretchMode == kATDisplayStretchMode_Integral)
	{
		int sw = 1, sh = 1;
		gtia.GetFrameSize(sw, sh);

		const float fsw = (float)sw;
		const float fsh = (float)sh;

		const float continuousRatio = std::min(w / fsw, h / fsh);
		const float integerRatio    = std::floor(continuousRatio);

		// Integral mode wants pixel-perfect integer scaling, but
		// snapping the continuous ratio down to the next integer can
		// leave the display very small relative to the viewport — for
		// PAL Normal overscan (~336x240) in a viewport tall enough
		// for ~1.5x but not 2x, the integer ratio collapses to 1 and
		// the user sees a tiny image with huge black borders.  Windows
		// Altirra has the same code but the WASM build's iframe-style
		// viewports (where the embedder controls the height) hit the
		// "too small for 2x" zone constantly.
		//
		// Fall back to continuous (PAR-respecting) scaling when:
		//   1. integer < 1 (source bigger than viewport — same as
		//      before; integer scaling is meaningless),
		//   2. SquarePixels was explicitly requested (continuous by
		//      definition — same as before),
		//   3. Integral mode AND integer scaling would discard >= 25 %
		//      of one viewport dimension vs. the continuous fit.  The
		//      threshold is the largest "snap waste" that still feels
		//      pixel-clean; below it we keep integer scaling so a 2.05
		//      continuous ratio still snaps to 2 (only 2.5 % waste).
		const bool wasteTooMuch =
			(stretchMode == kATDisplayStretchMode_Integral)
			&& (integerRatio >= 1.0f)
			&& (continuousRatio - integerRatio >= 0.25f * integerRatio);

		if (integerRatio < 1.0f
			|| stretchMode == kATDisplayStretchMode_SquarePixels
			|| wasteTooMuch)
		{
			// Continuous scaling maintaining source aspect ratio.
			if (w * fsh < h * fsw) {
				// Width is the constraining axis.
				h = (fsh * w) / fsw;
			} else {
				// Height is the constraining axis.
				w = (fsw * h) / fsh;
			}
		} else {
			w = fsw * integerRatio;
			h = fsh * integerRatio;
		}
	}
	// kATDisplayStretchMode_Unconstrained: w, h stay as viewport size.

	// Apply zoom / pan (matches uidisplay.cpp lines 2063-2075).
	const float displayZoom = exactPixels ? 1.0f : ATUIGetDisplayZoom();
	w *= displayZoom;
	h *= displayZoom;

	const vdfloat2 pan = exactPixels ? vdfloat2{0, 0} : ATUIGetDisplayPanOffset();
	const vdfloat2 relOrigin = vdfloat2{0.5f, 0.5f} - pan;

	float left   = w * (relOrigin.x - 1.0f) + viewportW * 0.5f;
	float top    = h * (relOrigin.y - 1.0f) + viewportH * 0.5f + menuH;
	float right  = w * relOrigin.x           + viewportW * 0.5f;
	float bottom = h * relOrigin.y           + viewportH * 0.5f + menuH;

	// Pixel-snap: distribute rounding error evenly across opposite edges
	// to minimize sub-pixel shimmer (matches uidisplay.cpp lines 2077-2085).
	float errL = left   - std::round(left);
	float errR = right  - std::round(right);
	float errT = top    - std::round(top);
	float errB = bottom - std::round(bottom);

	left   -= 0.5f * (errL + errR);
	right  -= 0.5f * (errL + errR);
	top    -= 0.5f * (errT + errB);
	bottom -= 0.5f * (errT + errB);

	SDL_FRect rect;
	rect.x = left;
	rect.y = top;
	rect.w = right - left;
	rect.h = bottom - top;

	return rect;
}

// =========================================================================
// Rendering
// =========================================================================

static ATDisplayFilterMode s_lastAppliedFilter = (ATDisplayFilterMode)0xFF;
static int s_lastAppliedSharpness = 0x7FFFFFFF;

// Sync screen FX from GTIA → GL backend.  Called every frame.
static void SyncScreenFXToBackend() {
	if (!g_pBackend || !g_pBackend->SupportsScreenFX())
		return;

	// Push filter mode and sharpness changes
	ATDisplayFilterMode curFilter = ATDisplayAdvisor::EffectiveFilter(ATUIGetDisplayFilterMode());
	if (curFilter != s_lastAppliedFilter) {
		g_pBackend->SetFilterMode(curFilter);
		s_lastAppliedFilter = curFilter;
	}

	int curSharpness = ATUIGetViewFilterSharpness();
	if (curSharpness != s_lastAppliedSharpness) {
		g_pBackend->SetFilterSharpness((float)curSharpness);
		s_lastAppliedSharpness = curSharpness;
	}

	// Read screen FX info produced by GTIA (set via SetSourcePersistent
	// or PostBuffer).  When GTIA has accel post-processing active, the
	// frame carries a non-null mpScreenFX with the current effect state.
	// When all accel effects are disabled, mpScreenFX is null and
	// HasScreenFX() returns false — we must still push a default (all-off)
	// state to the backend so it stops rendering stale effects.
	//
	// When the user picks View > Screen Effects > (None), bypass optional
	// GTIA screen effects while preserving mandatory display passes. VBXE
	// PAL artifacting is implemented as an accelerated PAL blend in the
	// backend, so clearing all screen FX here would silently disable PAL
	// artifacting only for VBXE.
	const bool effectsDisabled =
		!ATDisplayAdvisor::EffectiveEffects(
			g_uiState.screenEffectsMode != ATUIState::kSFXMode_None);

	if (!effectsDisabled && g_pDisplay->HasScreenFX()) {
		g_pBackend->UpdateScreenFX(g_pDisplay->GetLastScreenFX());
	} else {
		// Push an all-off state so the backend stops rendering stale optional
		// effects, but keep PAL artifacting if GTIA requested it.
		// Note: mGamma must be 1.0 (identity), not 0 (the struct default) —
		// a gamma of 0 triggers the screen FX shader path and produces black.
		VDVideoDisplayScreenFXInfo offFX {};
		offFX.mGamma = 1.0f;

		if (g_pDisplay->HasScreenFX()) {
			const VDVideoDisplayScreenFXInfo& requestedFX = g_pDisplay->GetLastScreenFX();
			offFX.mPALBlendingOffset = requestedFX.mPALBlendingOffset;
			offFX.mbSignedRGBEncoding = requestedFX.mbSignedRGBEncoding;
		}

		g_pBackend->UpdateScreenFX(offFX);
	}
}

static int s_diagFrameCount = 0;

#ifdef __ANDROID__
static void OpenAndroidGameShortcut() {
	std::string path;
	bool resume = false;
	if (ATAndroid_PollGameShortcut(path, resume)) {
		ATNightlyNoteInteraction();
		const VDStringW game = VDTextU8ToW(path.c_str(), -1);
#ifdef ALTIRRA_NETPLAY_ENABLED
		if (ATNetplayGlue::IsSessionEngaged()) {
			ATTouchPushToast("End the Online Play session to open another game.",
				ATTouchToastSeverity::Warning);
		} else
#endif
		if (!ATGameMediaSourceAvailable(game.c_str())) {
			ATMobileUI_ShowInfoModal("Game file unavailable",
				"Open the game from its new location and add a new shortcut.");
		} else if (resume && ATMobileUI_HasCheckpoint(game)) {
			GameBrowser_ContinueVariant(game);
		} else {
			auto *library = GetGameLibrary();
			const int entry = library ? library->FindEntryByVariantPath(game) : -1;
			ATUIBootWithProfile(path.c_str(), entry >= 0
				? library->GetEntries()[entry].mLaunchProfileId : kATProfileId_Invalid);
		}
	}
}
#endif

struct PresentTiming {
	Uint64 start = 0;
	Uint64 end = 0;
};

static void RenderAndPresent(PresentTiming *timing = nullptr) {
	// Lifecycle guard: on Android the EGL surface is destroyed while the
	// app is backgrounded, and any GL/SDL_Renderer call against it will
	// crash.  On desktop, a minimized window hits the same path harmlessly.
	// Must also be defensive if the window was never created (very early
	// error paths).
	if (g_appSuspended || !g_pWindow || !g_pBackend
		|| ATDisplayRecovery::ContextLost()
		|| !g_pBackend->PrepareWindowSurface())
		return;
	ATDisplayAdvisor::Update();
	ATMacLeakDebugOnRender();

	const bool observeGraphics = !(SDL_GetWindowFlags(g_pWindow)
		& (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
	if (observeGraphics)
		ATDisplayRecovery::BeforeFrame(g_pDisplay->GetFramePixels() != nullptr);
	else
		ATDisplayRecovery::Suspend();
	const bool newAdvisorFrame = g_macLeakNewFrame;
	const bool advisorFocused = g_testModeEnabled
		? ATTestModeWindowFocused(SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_INPUT_FOCUS)
		: (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_INPUT_FOCUS);
	const bool advisorEligible = observeGraphics
		&& advisorFocused
		&& !g_sim.IsPaused() && !g_sim.IsTurboModeEnabled()
		&& ATUIGetSpeedModifier() == 0 && !ATUIGetSlowMotion()
		&& !ATUIWantCaptureKeyboard() && !ATUIIsMenuOpen()
		&& !ATUIDebuggerIsOpen()
		&& !ATDisplayRecovery::Active() && !ATDisplayAdvisor::Active()
		&& (!ATUIIsGamingMode() || g_mobileState.currentScreen == ATMobileUIScreen::None);
	const bool observeAdvisor = g_pBackend->SupportsScreenFX()
		&& ATDisplayAdvisor::NeedsObservation();
	const Uint64 advisorStart = observeAdvisor ? SDL_GetTicksNS() : 0;
	g_pBackend->BeginFrame();
	ATSDLVideoOutputUpdate();
	static uint64 lastOutputRevision = 0;
	const uint64 outputRevision = ATSDLGetVideoOutputRevision();
	if (outputRevision != lastOutputRevision) {
		lastOutputRevision = outputRevision;
		g_macLeakNewFrame = true;
	}

	// Upload frame pixels to the backend
	const void *pixels = g_pDisplay->GetFramePixels();
	if (pixels && ATMacLeakDebugShouldUpload(g_macLeakNewFrame)) {
		int pw = g_pDisplay->GetFramePixelWidth();
		int ph = g_pDisplay->GetFramePixelHeight();
		int pp = g_pDisplay->GetFramePixelPitch();
		g_pBackend->UploadFrame(pixels, pw, ph, pp);
		ATMacLeakDebugOnUpload((size_t)pp * ph);
	}
	g_macLeakNewFrame = false;

	// Update filter mode on texture if setting changed.
	ATDisplayFilterMode curFilter = ATDisplayAdvisor::EffectiveFilter(ATUIGetDisplayFilterMode());
	if (curFilter != s_lastAppliedFilter) {
		g_pBackend->SetFilterMode(curFilter);
		s_lastAppliedFilter = curFilter;
	}

	// Sync screen effects from GTIA to GL backend
	SyncScreenFXToBackend();

	// Draw emulator frame with proper scaling and aspect ratio.
	// When the debugger is open, the Display pane renders it inside an
	// ImGui dockable window instead.
	bool dbgOpen = ATUIDebuggerIsOpen();
	bool hasTex = g_pBackend->HasTexture();
	if (s_diagFrameCount < 5)
		LOG_INFO("Main", "RenderAndPresent: debuggerOpen=%d hasTex=%d", dbgOpen, hasTex);
	if (!dbgOpen) {
		if (hasTex) {
			g_displayRect = ComputeDisplayRect();
			if (s_diagFrameCount < 5)
				LOG_INFO("Main", "RenderFrame: rect=(%.1f,%.1f,%.1f,%.1f) tex=(%d,%d)", g_displayRect.x, g_displayRect.y, g_displayRect.w, g_displayRect.h,
					g_pBackend->GetTextureWidth(), g_pBackend->GetTextureHeight());
			g_pBackend->RenderFrame(
				g_displayRect.x, g_displayRect.y,
				g_displayRect.w, g_displayRect.h,
				g_pBackend->GetTextureWidth(),
				g_pBackend->GetTextureHeight());
		}
	}
	++s_diagFrameCount;

	// Keep a startup screen visible until a restored game can actually
	// be drawn. Selecting the checkpoint alone does not produce video.
	const bool presentingStartupGame = g_startupGameHandoff == StartupGameHandoff::FrameReady
		&& !dbgOpen && hasTex && observeGraphics
		&& !ATNightlyOwnsInput() && !ATUIIsConfirmDialogActive()
		&& !ATMobileUI_HasDialog();
	const char *startupStatus = nullptr;
	if (g_waitForStartup)
		startupStatus = "Starting Altirra...";
	else if (g_startupGameHandoff != StartupGameHandoff::None && !presentingStartupGame)
		startupStatus = "Resuming game...";
	ATUIRenderFrame(g_sim, *g_pDisplay, g_pBackend, g_uiState, startupStatus);
	float accessibilityX = g_displayRect.x, accessibilityY = g_displayRect.y;
	float accessibilityW = g_displayRect.w, accessibilityH = g_displayRect.h;
	bool accessibilityFocused = (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_INPUT_FOCUS) != 0;
	if (dbgOpen) {
		bool paneFocused = false;
		if (!ATUIDebuggerGetDisplayRect(accessibilityX, accessibilityY,
			accessibilityW, accessibilityH, paneFocused)) accessibilityW = accessibilityH = 0;
		accessibilityFocused = accessibilityFocused && paneFocused;
	}
	ATSDLAccessibilityUpdate(g_pWindow, g_sim, g_ATOptions.mbAccEnabled,
		accessibilityFocused, accessibilityX, accessibilityY, accessibilityW, accessibilityH);

	if (ATMacLeakDebugShouldPresent()) {
		const Uint64 presentStart = (observeAdvisor || timing) ? SDL_GetTicksNS() : 0;
		g_pBackend->Present();
		if (timing && g_pBackend->IsPresentationHealthy())
			*timing = {presentStart, SDL_GetTicksNS()};
		if (g_pBackend->IsPresentationHealthy()) {
			if (presentingStartupGame) {
				FinishStartupGameHandoff();
				SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
					"Altirra: presented the first restored game frame and resumed audio");
			}
			ATNightlyAcknowledgeRestart();
		}
		const Uint64 presentEnd = observeAdvisor ? SDL_GetTicksNS() : 0;
		if (observeAdvisor && (newAdvisorFrame || !advisorEligible))
			ATDisplayAdvisor::Observe(g_pWindow, g_pBackend,
			(presentStart - advisorStart) / 1e6, (presentEnd - presentStart) / 1e6,
			g_pacer.targetSecsPerFrame * 1000,
			advisorEligible && newAdvisorFrame && g_pBackend->IsPresentationHealthy());
		if (observeGraphics)
			ATDisplayRecovery::AfterFrame(g_pBackend->IsPresentationHealthy());
	}
	ATMacLeakDebugTick();
}

static void RenderIdleUI([[maybe_unused]] Uint64 tickStarted) {
	RenderAndPresent();
#ifndef __EMSCRIPTEN__
	if (g_appSuspended) {
		SDL_Delay(100);
		return;
	}
#ifdef __ANDROID__
	if (ATUIIsGamingMode()) {
		float refresh = 30.0f;
		if (!g_mobileState.UsesBatterySavingScroll()) {
			const SDL_DisplayID displayID = SDL_GetDisplayForWindow(g_pWindow);
			const auto *mode = SDL_GetCurrentDisplayMode(displayID);
			refresh = mode && mode->refresh_rate > 0
				? mode->refresh_rate : 60.0f;
		}
		// Present and input handling can already consume most of a refresh.
		// Budget the whole UI tick so waiting for presentation and waiting
		// here cannot each add a full frame.
		const Uint64 period = static_cast<Uint64>(SDL_NS_PER_SECOND / refresh);
		const Uint64 elapsed = SDL_GetTicksNS() - tickStarted;
		if (elapsed < period)
			SDL_DelayNS(period - elapsed);
		return;
	}
#endif
	SDL_Delay(16);
#endif
}

// Same main-thread quit policy for native commands and automation.
void ATUIRequestExitSDL3(bool forceNoConfirm) {
	if (forceNoConfirm) g_uiState.exitConfirmed = true;
	SDL_Event event {};
	event.type = SDL_EVENT_QUIT;
	SDL_PushEvent(&event);
}

#ifdef ALTIRRA_BRIDGE_ENABLED
// Bridge → main loop coupling. The bridge's QUIT command needs to ask
// the SDL3 main loop to exit cleanly. We define the function here, in
// the file that owns g_running, so the bridge module stays decoupled
// from main_sdl3 internals.
void ATBridgeRequestAppQuit() {
	g_running = false;
}
#endif

// =========================================================================
// Main
// =========================================================================

int main(int argc, char *argv[]) {
	// SDL's Cocoa/Metal paths return autoreleased Objective-C objects during
	// startup and shutdown. Keep an outer pool for those phases; each main-loop
	// tick has a nested pool below so temporary objects are reclaimed promptly.
	ATMacAutoreleasePool appAutoreleasePool;

#ifdef _WIN32
	// GUI-subsystem build: no console window of its own. Reuse the parent's
	// console (if any) so command-line output still shows up there.
	ATAttachParentConsoleIfNeeded();
#endif

#ifdef __ANDROID__
	// Must be installed before ANY fprintf(stderr, ...) / LOG_* macro call
	// or SDL logging call, so every startup diagnostic reaches logcat.
	ATAndroidInstallStderrBridge();
#endif

	struct InstanceLifetime {
		~InstanceLifetime() { ATInstanceReuseShutdown(); }
	} instanceLifetime;

	// Phase tracker for the top-level try/catch below: any uncaught
	// exception during init is reported with the phase name that was
	// current when it threw, so logcat / message box show exactly
	// where we died.  Without this, Android shows a bare "app has
	// stopped" dialog with no diagnostic information.
	const char *phase = "startup";

	try {
	const bool nightlyRestart = ATNightlyReadRestartArgument(argc, argv);


	SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Altirra: starting...");

	// Check for --test-mode flag (must be before SDL_Init so it's stripped from argv)
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--test-mode") == 0) {
			g_testModeEnabled = true;
			// Remove from argv so it's not treated as a boot image path
			for (int j = i; j < argc - 1; ++j)
				argv[j] = argv[j + 1];
			--argc;
			--i;
		}
	}

#ifdef ALTIRRA_CPU_TESTS_ENABLED
	// Check for --cpu-test flag (must be before SDL_Init).
	//
	// --cpu-test runs a headless 65C816 conformance harness that drives
	// Altirra's real CPU emulator (ATCPUEmulator) against the Tom Harte
	// "SingleStepTests/65816" JSON corpus, prints a pass/fail summary,
	// and exits with the harness result code without ever opening a
	// window or starting the emulator proper.  This is the AltirraSDL
	// counterpart of sim816's coretest mode.  See cputest_runner.cpp.
	//
	//   --cpu-test <path>            directory of hh.e.json / hh.n.json,
	//                                or a single .json file
	//   --cpu-test-opcode <hh>       only run this opcode (hex)
	//   --cpu-test-mode e|n|both     emulation / native / both (default both)
	//   --cpu-test-limit <n>         max tests per file (0 = all)
	//   --cpu-test-stop-on-fail      stop the whole run on first failure
	//   --cpu-test-verbose           print per-register / per-RAM diffs
	//   --cpu-test-cycles            also verify per-cycle bus activity
	{
		ATCPUTestOptions cpuTestOpts;
		bool cpuTestRequested = false;

		for (int i = 1; i < argc; ++i) {
			if (strcmp(argv[i], "--cpu-test") == 0 && i + 1 < argc) {
				cpuTestRequested = true;
				cpuTestOpts.mPath = argv[++i];
			} else if (strcmp(argv[i], "--cpu-test-opcode") == 0 && i + 1 < argc) {
				cpuTestOpts.mOpcodeFilter = (int)(strtol(argv[++i], nullptr, 16) & 0xFF);
			} else if (strcmp(argv[i], "--cpu-test-mode") == 0 && i + 1 < argc) {
				const char *m = argv[++i];
				if (strcmp(m, "e") == 0)
					cpuTestOpts.mMode = ATCPUTestMode::Emulation;
				else if (strcmp(m, "n") == 0)
					cpuTestOpts.mMode = ATCPUTestMode::Native;
				else
					cpuTestOpts.mMode = ATCPUTestMode::Both;
			} else if (strcmp(argv[i], "--cpu-test-limit") == 0 && i + 1 < argc) {
				cpuTestOpts.mLimit = atoi(argv[++i]);
			} else if (strcmp(argv[i], "--cpu-test-stop-on-fail") == 0) {
				cpuTestOpts.mStopOnFail = true;
			} else if (strcmp(argv[i], "--cpu-test-verbose") == 0) {
				cpuTestOpts.mVerbose = true;
			} else if (strcmp(argv[i], "--cpu-test-cycles") == 0) {
				cpuTestOpts.mCheckCycles = true;
			}
		}

		if (cpuTestRequested)
			return ATRunCPUTests(cpuTestOpts);
	}
#endif	// ALTIRRA_CPU_TESTS_ENABLED

	// Check for --headless flag (must be before SDL_Init).
	//
	// --headless tells SDL3 to use the offscreen video driver and
	// the dummy audio driver, so AltirraSDL runs without opening a
	// window or playing audio. Use this for automated testing, CI,
	// RL training pipelines, or any context where you want the
	// emulator running but no UI on screen. Same binary and same
	// dependencies as the GUI build, but with headless SDL3 backends
	// and frame-pacer sleeps disabled by default. Use --pacing=realtime
	// to keep PAL/NTSC wall-clock speed.
	//
	// We use SDL_SetHint() with SDL3's canonical hint names
	// (SDL_HINT_VIDEO_DRIVER / SDL_HINT_AUDIO_DRIVER) — calling
	// libc setenv() after main() has started is too late, because
	// SDL3 imports its hint store from the environment at startup
	// and won't see late env-var modifications. SDL_SetHint pokes
	// directly into SDL3's internal hint store, which is read by
	// SDL_Init.
	//
	// We respect any pre-existing SDL3 hint set by the user (so
	// --headless plus SDL_VIDEO_DRIVER=foo in the shell still uses
	// foo, not offscreen).
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--headless") == 0) {
			g_headless = true;
			if (SDL_GetHint(SDL_HINT_VIDEO_DRIVER) == nullptr)
				SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
			if (SDL_GetHint(SDL_HINT_AUDIO_DRIVER) == nullptr)
				SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: --headless: SDL_HINT_VIDEO_DRIVER=offscreen SDL_HINT_AUDIO_DRIVER=dummy");
			for (int j = i; j < argc - 1; ++j)
				argv[j] = argv[j + 1];
			--argc;
			--i;
		}
	}

	// Optional frame-pacing override. Defaults are automatic:
	// visible GUI runs at realtime PAL/NTSC speed, while headless /
	// offscreen runs as fast as the host CPU allows.
	for (int i = 1; i < argc; ++i) {
		if (strncmp(argv[i], "--pacing=", 9) == 0) {
			if (!ATParsePacingMode(argv[i] + 9, g_pacingMode)) {
				SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
					"Altirra: unknown --pacing mode: %s", argv[i] + 9);
				return 2;
			}
			for (int j = i; j < argc - 1; ++j)
				argv[j] = argv[j + 1];
			--argc;
			--i;
		}
	}

#ifdef ALTIRRA_BRIDGE_ENABLED
	// Check for --bridge / --bridge=<spec> (must be stripped before SDL_Init
	// for the same reason as --test-mode: otherwise the argv parser later
	// in startup would mistake it for a boot image path).
	//
	// Spec forms:
	//   --bridge                       tcp:127.0.0.1:0 (OS picks port)
	//   --bridge=tcp:127.0.0.1:6502    explicit TCP port
	//   --bridge=unix:/path/to/sock    POSIX UDS (POSIX only)
	//   --bridge=unix-abstract:NAME    Linux abstract UDS (Linux/Android only)
	bool bridgeRequested = false;
	std::string bridgeAddrSpec;
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--bridge") == 0) {
			bridgeRequested = true;
		} else if (strncmp(argv[i], "--bridge=", 9) == 0) {
			bridgeRequested = true;
			bridgeAddrSpec = argv[i] + 9;
		} else {
			continue;
		}
		for (int j = i; j < argc - 1; ++j)
			argv[j] = argv[j + 1];
		--argc;
		--i;
	}
#endif

#if defined(__APPLE__) && !defined(__IPHONEOS__) && !defined(__ANDROID__)
	// macOS dev convenience: when the .app/Contents/MacOS/AltirraSDL
	// binary is launched directly from a terminal, GameController.framework
	// (gamecontrollerd) attributes permissions to the *responsible* process
	// — i.e. the parent shell / Terminal.app — not to AltirraSDL.  The
	// terminal's bundle has no NSGameControllerUsageDescription, so
	// gamecontrollerd silently refuses to enumerate USB / Bluetooth / MFi /
	// Xbox / DualShock / DualSense controllers.  SDL3's MFi driver
	// (SDL_mfijoystick.m) sees zero gamepads, no SDL_EVENT_GAMEPAD_ADDED
	// is delivered, and joystick port mapping has nothing to bind.
	//
	// Launching the .app via `open -a` / Finder / drag-and-drop fixes this
	// because LaunchServices makes AltirraSDL itself the responsible
	// process — but that is awkward for development iteration.
	//
	// Setting ALTIRRA_MACOS_FORCE_IOKIT=1 disables the MFi driver entirely
	// and falls back to SDL3's IOKit HID driver, which does not go through
	// gamecontrollerd and works regardless of the responsible-process
	// chain.  The trade-off is that controllers which advertise themselves
	// only via GameController.framework (rare on macOS, typically MFi-only
	// peripherals) become invisible — for the joystick-port use case
	// (digital direction + button) IOKit is sufficient on every common
	// pad.  See issue #62.
	if (const char *v = SDL_getenv("ALTIRRA_MACOS_FORCE_IOKIT");
		v && *v == '1') {
		SDL_SetHint(SDL_HINT_JOYSTICK_MFI, "0");
		SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: ALTIRRA_MACOS_FORCE_IOKIT=1: SDL_JOYSTICK_MFI=0 "
			"(using IOKit HID instead of GameController.framework)");
	}
#endif

#ifdef __ANDROID__
	// Trap the Android hardware Back button so it surfaces as a key
	// event (SDL_SCANCODE_AC_BACK) instead of SDL's default behaviour
	// of calling Activity.onBackPressed() which finishes/minimizes the
	// app.  The same value is also baked into the AndroidManifest as
	// SDL_ENV.SDL_ANDROID_TRAP_BACK_BUTTON=1 (which is the path the
	// Java side actually reads first); this SDL_SetHint() is the
	// belt-and-suspenders C-side equivalent so the trap stays on even
	// if the manifest meta-data ever drops out.  See main_sdl3.cpp
	// SDL_SCANCODE_AC_BACK rewrite below for the rest of the chain.
	SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
	// Deliver background events before SDL blocks, so the main thread can
	// save progress before Android kills a background process. Our suspended
	// tick path owns the render/simulation guard and low-CPU wait.
	SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
#endif

	phase = "SDL_Init";
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
		ATReportFatal(phase, SDL_GetError());
		return 1;
	}

#ifdef __ANDROID__
	if (!SDL_AddEventWatch(QueueAndroidLifecycleEvent, nullptr))
		SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
			"Could not watch Android lifecycle events: %s", SDL_GetError());
#endif

	if (const char *videoDriver = SDL_GetCurrentVideoDriver()) {
		if (!strcmp(videoDriver, "offscreen") || !strcmp(videoDriver, "dummy"))
			g_headless = true;
	}

	// Route ATLogChannel output (atcore/logging.h) to stderr AND into
	// the in-app ring buffer so netplay and other subsystem traces are
	// visible in the terminal *and* readable from the in-app Debug Log
	// viewer (Help > About > Debug Log) — essential on Android where
	// stderr is unreachable.  ATDebugLogInstall() registers chained
	// callbacks that fan out to both sinks.
	{
		extern void ATDebugLogInstall();
		ATDebugLogInstall();
	}

	// On Android, always keep the screen on.  On desktop, this is handled
	// by ATUIApplyModeStyle() when entering Gaming Mode.
#ifdef __ANDROID__
	SDL_DisableScreenSaver();
#endif

	VDRegistryAppKey::setDefaultKey("AltirraSDL");

	phase = "registry load";
	{
		extern VDStringA ATGetConfigDir();
		SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: config dir = %s", ATGetConfigDir().c_str());
	}
	// If the previous session died, load the persisted crash report so
	// the viewer can show it on the first frame.  Safe to call before
	// any UI is up — the actual viewer render happens later.
	ATCrashReportLoadPrevious();

	// Load persisted settings from the platform registry provider.
	// Windows builds use the Windows registry; non-Windows SDL3 builds
	// use settings.ini in the SDL3 config directory.
	extern void ATRegistryLoadFromDisk();
	ATRegistryLoadFromDisk();
	// Read the global reuse option before creating a second SDL window.
	ATOptionsLoad();
#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
	bool reuseEligible = !g_headless && !g_testModeEnabled;
#ifdef ALTIRRA_BRIDGE_ENABLED
	reuseEligible = reuseEligible && !bridgeRequested;
#endif
	if (reuseEligible) {
		std::string error;
		const auto result = ATInstanceReuseInit(
			g_ATOptions.mbSingleInstance, argc, argv, error);
		if (result != ATInstanceReuseResult::Continue) {
			if (result == ATInstanceReuseResult::Failed)
				ATReportFatal("instance reuse", error.c_str());
			SDL_Quit();
			return result == ATInstanceReuseResult::Forwarded ? 0 : 1;
		}
	}
#endif

	// Load the per-dialog "last used directory" map from the registry so
	// the file dialogs can remember where the user last navigated.  This
	// uses the same "Saved filespecs" key Windows Altirra writes.
	extern void VDLoadFilespecSystemData();
	VDLoadFilespecSystemData();

	// Capture whether the registry had any data before anything writes to it.
	// Used later for first-run detection (matches Windows main.cpp:3371).
	const bool registryHadAnything = VDRegistryAppKey("", false).isReady();

	phase = "window/display backend";

	const int kDefaultWidth = 1280;
	const int kDefaultHeight = 720;

	// Auto keeps the native GPU path first except on BSD, where the GL
	// stack may work even when Vulkan initializes but cannot present.
	// Both routes retain the SDL_Renderer compatibility fallback.
	// The stored preference can be overridden with --renderer or the
	// ALTIRRA_DISPLAY_BACKEND diagnostic environment variable. Capability
	// queries gate built-in screen effects so a fallback session simply hides
	// unavailable items.

	bool useGPU = false;
	bool useGL = false;
	DisplayBackendSDLGPU *gpuBackend = nullptr;
	DisplayBackendGL *glBackend = nullptr;
	GLProfile glProfile = GLProfile::Desktop33;
	ATDisplayBackendPreference backendPreference =
		ATDisplayBackendPreferenceLoad();
	bool commandLineRenderer = false;
	bool environmentRenderer = false;

	// Renderer selection must be consumed before the SDL window and ImGui
	// backend exist. The full command-line pass later consumes the same pair
	// so it cannot be mistaken for a boot image.
	for (int i = 1; i < argc; ++i) {
		if (SDL_strcasecmp(argv[i], "--renderer") || i + 1 >= argc)
			continue;
		if (argv[i + 1][0] == '-' && argv[i + 1][1] == '-')
			break;

		ATDisplayBackendPreference parsed;
		if (ATDisplayBackendPreferenceParse(argv[i + 1], parsed)) {
			backendPreference = parsed;
			commandLineRenderer = true;
			LOG_INFO("Main", "Command-line renderer requested: %s",
				ATDisplayBackendPreferenceName(parsed));
		} else {
			LOG_ERROR("Main", "Invalid --renderer value '%s'; expected "
				"auto, sdlgpu, opengl, or sdlrenderer", argv[i + 1]);
		}
		break;
	}

	// Retain the existing environment variable as a diagnostic override, but
	// give the documented command line precedence when both are present.
	if (!commandLineRenderer) {
		const char *backendOverride = SDL_getenv("ALTIRRA_DISPLAY_BACKEND");
		if (backendOverride && *backendOverride) {
			ATDisplayBackendPreference parsed;
			if (ATDisplayBackendPreferenceParse(backendOverride, parsed)) {
				backendPreference = parsed;
				environmentRenderer = true;
				LOG_INFO("Main", "Environment renderer requested: %s",
					ATDisplayBackendPreferenceName(parsed));
			} else {
				LOG_INFO("Main", "Ignoring unknown ALTIRRA_DISPLAY_BACKEND='%s'",
					backendOverride);
			}
		}
	}

	// Load the global UI preference before recovery so controller-only
	// Gaming Mode does not get trapped in a native message box.
	ATUILoadMode();
	bool gamingStartup = ATUIIsGamingMode();
	for (int i = 1; i + 1 < argc; ++i) {
		if (!SDL_strcasecmp(argv[i], "--ui-mode")) {
			if (!SDL_strcasecmp(argv[i + 1], "gaming")) gamingStartup = true;
			if (!SDL_strcasecmp(argv[i + 1], "desktop")) gamingStartup = false;
		}
	}
#ifdef __ANDROID__
	gamingStartup = true;
#endif
	ATDisplayRecovery::Begin(backendPreference,
		commandLineRenderer || environmentRenderer, gamingStartup);

#ifndef __EMSCRIPTEN__
	const bool automatic = backendPreference == ATDisplayBackendPreference::Auto;
	const bool glFirst = automatic && ATDisplayRecovery::PreferOpenGL(backendPreference);
#endif
	const bool tryGL =
		backendPreference != ATDisplayBackendPreference::SDLRenderer;
	auto createGraphicsWindow = [](SDL_WindowFlags flags) {
		ATDisplayRecovery::BeforeWindow();
		SDL_Window *window = SDL_CreateWindow("AltirraSDL",
			kDefaultWidth, kDefaultHeight, flags);
		ATDisplayRecovery::AfterWindow(window != nullptr);
		return window;
	};

#if !defined(__EMSCRIPTEN__)
	auto tryGPU = [&]() {
		g_pWindow = createGraphicsWindow(
			SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
		if (!g_pWindow)
			return;

		LOG_INFO("GraphicsRecovery", "Creating SDL_GPU renderer");
		g_pRenderer = DisplayBackendSDLGPU::CreateRenderer(g_pWindow);
		if (g_pRenderer) {
			gpuBackend = DisplayBackendSDLGPU::Create(g_pWindow, g_pRenderer);
			if (gpuBackend && automatic && !gpuBackend->ProbeDisplayShader()) {
				LOG_ERROR("Main", "SDL_GPU display probe failed: %s", SDL_GetError());
				delete gpuBackend;
				gpuBackend = nullptr;
			}
			if (gpuBackend) {
				useGPU = true;
				SDL_SetRenderVSync(g_pRenderer, 0);
				return;
			}
			SDL_DestroyRenderer(g_pRenderer);
			g_pRenderer = nullptr;
		} else {
			LOG_ERROR("Main", "SDL_GPU renderer creation failed: %s", SDL_GetError());
		}
		SDL_DestroyWindow(g_pWindow);
		g_pWindow = nullptr;
	};
	if ((automatic && !glFirst) || backendPreference == ATDisplayBackendPreference::SDLGPU)
		tryGPU();
#endif

	// Pick the preferred GL profile per platform.  Only ONE profile is
	// attempted: requesting Desktop Core on Android, or ES on a desktop
	// driver, would either fail outright or silently mislead.
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IOS) && TARGET_OS_IOS) || defined(__EMSCRIPTEN__)
	// WebGL2 maps to GLES 3.0 — use the same profile request Android and
	// iOS use; Emscripten's SDL3 honours SDL_GL_CONTEXT_PROFILE_ES and
	// produces a WebGL2 context.
	glProfile = GLProfile::ES30;
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
	glProfile = GLProfile::Desktop33;
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#endif
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

	if (!useGPU && tryGL)
		g_pWindow = createGraphicsWindow(
			SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL);
	if (!useGPU && tryGL && g_pWindow) {
		LOG_INFO("GraphicsRecovery", "Creating GL context");
		SDL_GLContext glContext = SDL_GL_CreateContext(g_pWindow);
		if (glContext && SDL_GL_MakeCurrent(g_pWindow, glContext)
			&& GLLoadFunctions(glProfile))
		{
			// GL function availability doesn't guarantee that the driver's
			// shader compiler can link our basic display program.
			glBackend = new DisplayBackendGL(g_pWindow, glContext);
			if (glBackend->IsReady()) {
				useGL = true;
				LOG_INFO("Main", "%s context created successfully",
					glProfile == GLProfile::ES30
						? "OpenGL ES 3.0" : "OpenGL 3.3 Core");
			} else {
				LOG_ERROR("Main", "OpenGL display shader initialization failed");
				delete glBackend; // owns the context
				glBackend = nullptr;
			}
		} else {
			LOG_ERROR("Main", "GL initialization failed: %s", SDL_GetError());
			if (glContext)
				SDL_GL_DestroyContext(glContext);
		}
		if (!useGL) {
			SDL_DestroyWindow(g_pWindow);
			g_pWindow = nullptr;
		}
	}
#ifndef __EMSCRIPTEN__
	if (glFirst && !useGL)
		tryGPU();
#endif

	// If GL failed, recreate window without OPENGL flag for SDL_Renderer.
	// SDL_Renderer is a true safety net: it picks the platform's best
	// 2D backend (D3D11/12 on Windows, Metal on macOS, GLES/Vulkan on
	// Android, WebGL2 on Emscripten) but cannot run our screen FX pipeline.
	if (!useGPU && !useGL) {
		if (g_pWindow) SDL_DestroyWindow(g_pWindow);
		g_pWindow = createGraphicsWindow(SDL_WINDOW_RESIZABLE);
		if (!g_pWindow) { LOG_INFO("Main", "CreateWindow: %s", SDL_GetError()); SDL_Quit(); return 1; }
		if (backendPreference == ATDisplayBackendPreference::SDLRenderer)
			LOG_INFO("Main", "SDL_Renderer compatibility backend selected "
				"(screen FX unavailable)");
		else
			LOG_INFO("Main", "Falling back to SDL_Renderer "
				"(screen FX unavailable)");
	}

	// Set the window/taskbar/dock icon from the baked RGBA data.
	// The largest image is the primary surface; smaller sizes are
	// attached as alternates so SDL can pick the right one for HiDPI
	// displays (matches how the Windows .ico multi-resolution picker
	// works).  On Windows the caption/ALT-TAB icon comes from here,
	// while the taskbar/Explorer icon still comes from the .ico
	// resource embedded via AltirraSDL_icon.rc — both paths are
	// required for full coverage.
#if ALTIRRA_HAS_BAKED_ICON
	if (g_pWindow && kAltirraIconCount > 0) {
		const ATBakedIcon& primary = kAltirraIcons[0];
		SDL_Surface* iconSurf = SDL_CreateSurfaceFrom(
			primary.size, primary.size,
			SDL_PIXELFORMAT_RGBA32,
			(void*)primary.rgba,
			primary.size * 4);
		if (iconSurf) {
			for (size_t i = 1; i < kAltirraIconCount; ++i) {
				const ATBakedIcon& alt = kAltirraIcons[i];
				SDL_Surface* altSurf = SDL_CreateSurfaceFrom(
					alt.size, alt.size,
					SDL_PIXELFORMAT_RGBA32,
					(void*)alt.rgba,
					alt.size * 4);
				if (altSurf) {
					SDL_AddSurfaceAlternateImage(iconSurf, altSurf);
					// SDL retains its own reference — release ours.
					SDL_DestroySurface(altSurf);
				}
			}
			if (!SDL_SetWindowIcon(g_pWindow, iconSurf)) {
				LOG_INFO("Main", "SDL_SetWindowIcon failed: %s",
					SDL_GetError());
			}
			SDL_DestroySurface(iconSurf);
		} else {
			LOG_INFO("Main", "SDL_CreateSurfaceFrom (icon) failed: %s",
				SDL_GetError());
		}
	}
#endif

	// Restore saved window size, position, and fullscreen state
	ATRestoreWindowPlacement(g_pWindow);

	// Create the display backend.
	if (useGPU || useGL) {
		if (useGPU)
			g_pBackend = gpuBackend;
		else {
			g_pBackend = glBackend;
			SDL_GL_SetSwapInterval(0);
		}
		// Both backends are created before saved window placement is restored
		// so initialization can still try another backend. Refresh output
		// geometry now; relying only on a queued resize event leaves the first
		// frames with the default 1280x720 scale on Retina/HiDPI displays.
		int pixelW = 0;
		int pixelH = 0;
		SDL_GetWindowSizeInPixels(g_pWindow, &pixelW, &pixelH);
		g_pBackend->OnResize(pixelW, pixelH);
	} else
	{
		LOG_INFO("GraphicsRecovery", "Creating compatibility renderer");
		g_pRenderer = SDL_CreateRenderer(g_pWindow, nullptr);
		if (!g_pRenderer) { LOG_INFO("Main", "CreateRenderer: %s", SDL_GetError()); SDL_DestroyWindow(g_pWindow); SDL_Quit(); return 1; }
		// Same as GL path: start with VSync off, main loop manages it.
		SDL_SetRenderVSync(g_pRenderer, 0);
		g_pBackend = new DisplayBackendSDLRenderer(g_pWindow, g_pRenderer);
	}
	ATDisplayRecovery::Created(g_pBackend->GetType());
	ATMacLeakDebugInit(g_pWindow,
		useGPU ? "SDL_GPU" : (useGL ? "OpenGL" : "SDL_Renderer"));

	// Load UI mode preference before ImGui init so ATUIApplyModeStyle()
	// inside ATUIInit() sees the correct mode.
	ATUILoadMode();
#ifdef __ANDROID__
	ATUISetMode(ATUIMode::Gaming);
#endif

	phase = "ImGui init";
	// Register the emote-preferences callbacks BEFORE settings load so
	// the "Netplay: Send emotes" / "Receive emotes" bools persist.
	ATEmoteNetplay::Initialize();
	if (!ATUIInit(g_pWindow, g_pBackend)) {
		delete g_pBackend; g_pBackend = nullptr;
		if (g_pRenderer) SDL_DestroyRenderer(g_pRenderer);
		SDL_DestroyWindow(g_pWindow);
		SDL_Quit();
		return 1;
	}

	// Register ImGui progress handler (replaces Windows ATUIInitProgressDialog)
	ATUIInitProgressSDL3();

	// Decode + upload the 16 baked emote PNGs now that the display
	// backend (GL or SDL renderer) is ready.  Textures live for the
	// entire process lifetime.
	ATEmotes::Initialize();

	// Initialize test mode automation (no-op if --test-mode not passed).
	// Skipped on Android: test mode binds a Unix socket under /tmp which
	// is not a useful path on Android and just produces confusing log noise.
#ifndef __ANDROID__
	if (!ATTestModeInit()) {
		LOG_ERROR("Main", "Failed to initialize test mode");
		// Non-fatal — continue without test mode
		g_testModeEnabled = false;
	}
#else
	g_testModeEnabled = false;
#endif

#ifdef ALTIRRA_BRIDGE_ENABLED
	// Initialise the AltirraBridge scripting/automation server. Runs on
	// every platform including Android (loopback TCP works inside the
	// app and is reachable via `adb forward tcp:N tcp:N`). Non-fatal:
	// if init fails (port in use, malformed addr spec) we log and
	// continue without the bridge.
	if (bridgeRequested) {
		if (!ATBridge::Init(bridgeAddrSpec)) {
			LOG_ERROR("Main", "Failed to initialise AltirraBridge");
		}
	}
#endif

#ifdef ALTIRRA_MCP_ENABLED
	// Embedded MCP server: follows Configure System > Emulator > MCP
	// Server. The listener starts on the first main-loop poll when
	// enabled; a bind failure is reported on that page, never fatal.
	ATMCPServerApply();
#endif

	// Give the mouse capture system access to the window
	ATUISetMouseCaptureWindow(g_pWindow);

	// Use the real backing-store pixel size, not the 1280x720 we asked
	// the OS for.  On Android SDL3 gives us the actual device resolution
	// regardless of the requested size, and on hi-DPI desktops the pixel
	// size differs from the logical size.
	{
		int pxW = kDefaultWidth, pxH = kDefaultHeight;
		SDL_GetWindowSizeInPixels(g_pWindow, &pxW, &pxH);
		if (pxW <= 0) pxW = kDefaultWidth;
		if (pxH <= 0) pxH = kDefaultHeight;
		const char *backendName = useGPU ? "SDL_GPU" : "SDL_Renderer";
		if (useGL)
			backendName = (glProfile == GLProfile::ES30)
				? "OpenGL ES 3.0" : "OpenGL 3.3 Core";
		SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
			"Altirra: display backend = %s, window pixel size = %dx%d",
			backendName, pxW, pxH);
		g_pDisplay = new VDVideoDisplaySDL3(g_pWindow, pxW, pxH);
	}

	// Tell the display whether the active GPU backend supports screen effects.
	// This makes GTIA's IsScreenFXPreferred() return true, which enables
	// accelerated screen effects (scanlines, bloom, color correction, etc.)
	if (useGPU || useGL)
		g_pDisplay->SetScreenFXPreferred(true);

	// Pre-simulator initialization matching Windows main.cpp:3559-3589.
	// Register save state format 2 reader (needed for loading save states).
	{
		extern void ATInitSaveStateDeserializer();
		ATInitSaveStateDeserializer();
	}

	// Install ATFS virtual file system handler (needed for atfs:// paths).
	{
		extern void ATVFSInstallAtfsHandler();
		ATVFSInstallAtfsHandler();
	}

	phase = "simulator init";
	SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Altirra: initializing simulator...");
	g_sim.Init();
	ATSDLVideoOutputInit(
		*g_sim.GetDeviceManager()->GetService<IATDeviceVideoManager>(),
		*g_sim.GetEventManager());

	// Seed the CRT rand() generator before sampling it for the simulator's
	// random seed. Without this, glibc/musl/MSVCRT all default to srand(1),
	// so every launch started the simulator in the same RNG state — POKEY
	// noise, uninitialized-memory fill patterns, and any other "randomized"
	// hardware state were bit-identical across runs. Parity with Windows
	// ATInitRand() in src/Altirra/source/main.cpp.
	//
	// Composed from SDL3's high-resolution counter plus a nanosecond
	// wall-clock sample — both are cross-platform (Windows/macOS/Linux/
	// Android), and the two sources jitter independently so the mixed
	// result is well-distributed even if either source alone has low
	// resolution on a given platform.
	{
		const Uint64 a = SDL_GetPerformanceCounter();
		const Uint64 b = SDL_GetTicksNS();
		const uint32 seed = (uint32)a ^ (uint32)(a >> 32)
		                  ^ (uint32)(b * 2654435761u)
		                  ^ (uint32)(b >> 32);
		srand(seed);
	}
	g_sim.SetRandomSeed(rand() ^ (rand() << 15));

	// SDL3-build default flip for power-on RAM contents: real Atari
	// hardware never gave you the same uninitialised RAM twice, and
	// games that sample low RAM as an RNG seed (random enemy paths,
	// dice rolls, music seed) feel scripted with a deterministic floor.
	// Set BEFORE the profile system loads — ATSettingsSwitchProfile /
	// ATLoadSettings reads the live value via Get*() as the fallback
	// default, so a saved user preference (registry key present) wins
	// over this default; only fresh-install / no-key visitors see the
	// new behaviour.  The netplay canonical profile
	// (netplay_profile.cpp) overrides MemoryClearMode for online
	// sessions explicitly with its own Random value, so this default
	// doesn't double-apply or fight the profile system.
	//
	// "Randomize memory on EXE load" is intentionally NOT flipped here.
	// Windows Altirra defaults that toggle to OFF, the Gaming-Mode UI
	// labels it "Default: off", and turning it on subtly changes how
	// .xex programs behave (regions the EXE doesn't load get random
	// bytes instead of leaving the existing OS-cleared pattern).  Keep
	// parity with Windows — users who want it can flip it in
	// Configure System > Memory or Gaming Mode Settings > Machine.
	g_sim.SetMemoryClearMode(kATMemoryClearMode_Random);

	phase = "firmware load";
#ifdef __EMSCRIPTEN__
	// On WASM the firmware lives in IDB-backed /home/web_user/firmware
	// and may legitimately be missing on first visit, after a private-mode
	// session, or when a previous run skipped firmware install (the
	// "marker present, files absent" branch in ATWasmFirstRunBootstrap).
	// Letting LoadROMs throw out of startup turns this expected first-run
	// state into an unhandled C++ exception that Emscripten reports as
	// `[onerror] Cannot open file '/home/web_user/firmware/ATARIXL.ROM'`
	// — the simulator never finishes initializing and the page is wedged.
	// Catch the throw, leave the OS image empty, and let the JS-side
	// first-run bootstrap (state machine in wasm_bridge.cpp) offer the
	// download or a manual upload.  ColdReset on an empty kernel is
	// harmless; the user just sees a black screen until firmware lands.
	try {
		g_sim.LoadROMs();
	} catch (const std::exception& e) {
		fprintf(stderr,
			"[Main] LoadROMs failed (firmware missing or unreadable): %s\n"
			"[Main] Continuing without firmware — first-run bootstrap "
			"will offer to download or accept an upload.\n",
			e.what());
	}
#else
	g_sim.LoadROMs();
#endif

#ifdef __EMSCRIPTEN__
	// Tell the WASM bridge that g_sim.Init()+LoadROMs() have been
	// reached.  ATWasmRescanFirmware reads this flag before calling
	// LoadROMs/ColdReset itself: the JS side fires a startup rescan
	// from onRuntimeInitialized BEFORE main() runs, and at that
	// point g_sim is statically constructed but not yet Initialized,
	// so a LoadROMs call there would crash.  See wasm_bridge.cpp.
	extern bool g_wasmSimReady;
	g_wasmSimReady = true;
#endif

	g_sim.GetGTIA().SetVideoOutput(g_pDisplay);

	// Register all device definitions (Windows main.cpp:3904).
	// Must be called before ATLoadSettings so that device creation during
	// settings load can find device definitions.
	{
		extern void ATRegisterDevices(ATDeviceManager& dm);
		ATRegisterDevices(*g_sim.GetDeviceManager());
	}

	// Initialize joystick manager before loading settings — the Input
	// settings category needs GetJoystickManager() to read transforms.
	g_pJoystickMgr = ATCreateJoystickManager();
	if (g_pJoystickMgr->Init(nullptr, g_sim.GetInputManager()))
		g_sim.SetJoystickManager(g_pJoystickMgr);
	else {
		delete g_pJoystickMgr;
		g_pJoystickMgr = nullptr;
	}

	ATInputSDL3_Init(&g_sim.GetPokey(), g_sim.GetInputManager(), &g_sim.GetGTIA());
	ATUIVirtualKeyboard_Init5200(*g_sim.GetInputManager());

	// Initialize touch controls (active on Android, available for testing on desktop)
	ATTouchControls_Init(g_sim.GetInputManager(), &g_sim.GetGTIA());

	// Always initialize the Gaming Mode subsystem so switching at
	// runtime doesn't require deferred init.
	ATMobileUI_Init();
	ATMobileUI_LoadConfig(g_mobileState);
	ATTouchControls_SetHapticEnabled(g_mobileState.layoutConfig.hapticEnabled);

	{
		SDL_DisplayID displayID = SDL_GetDisplayForWindow(g_pWindow);
		float cs = SDL_GetDisplayContentScale(displayID);
		if (cs < 1.0f) cs = 1.0f;
		if (cs > 4.0f) cs = 4.0f;
		g_mobileState.layoutConfig.contentScale = cs;
		LOG_INFO("Main", "Touch controls content scale: %.2f", cs);
	}

	// Apply the persisted immersive-mode choice now so the user lands
	// in the same fullscreen state they had at last close.  Safe no-op
	// on non-Android builds.
	ATAndroid_SetImmersiveMode(g_mobileState.fullScreenImmersive);

	// Register device extended commands (copy/paste, explore disk, mount VHD, etc.)
	extern void ATRegisterDeviceXCmds(ATDeviceManager& dm);
	ATRegisterDeviceXCmds(*g_sim.GetDeviceManager());

	// Initialize network sockets (POSIX sockets, lookup worker, socket worker).
	// Must be called before ATLoadSettings as some device init may need sockets.
	extern bool ATSocketInit();
	ATSocketInit();

	// Load config variable overrides and options before loading settings
	// (matches Windows main.cpp:3654-3657).
	{
		extern void ATLoadConfigVars();
		ATLoadConfigVars();
	}

	// Re-apply the ImGui theme now that g_ATOptions.mThemeMode reflects
	// the user's saved choice.  ATUIInit() above already called
	// ATUIApplyTheme() once, but at that point the options were still at
	// their compile-time defaults (Light), so a persisted Dark selection
	// never took effect on startup — the options page would show "Dark"
	// while the UI rendered Light until the user toggled it manually.
	ATUIApplyTheme();

	// Register the fork-only UI-state settings callbacks (screen effects
	// mode, virtual keyboard placement) before the profile system runs its
	// initial ATLoadSettings pass below, so the saved values are restored.
	ATUIStateSettingsInit();
	ATUIRamCartSettingsInit();

	// Register the Antonia 2 device and migrate the former CPU setting
	// before any profile device lists are loaded.
	ATUIAntonia2DeviceInit();

	// Load default profiles and then restore the last active profile.
	// Windows does this at main.cpp:3941-3979.  ATSettingsLoadLastProfile()
	// calls ATLoadSettings() internally with the profile's settings,
	// replacing the direct ATLoadSettings() call we had before.
	ATLoadDefaultProfiles();

	// Online Play crash recovery — if the previous run died while a
	// netplay session was active (the canonical Session Profile was
	// in effect), the lock file at $configDir/netplay_session.lock
	// holds the user's pre-session profile id.  Recovery rewrites
	// Profiles\Current profile back to that id BEFORE the load
	// below, so the user comes up with their normal config and not
	// the canonical netplay-session config.  No-op if there's no
	// lock file.
#ifdef ALTIRRA_NETPLAY_ENABLED
	(void)ATNetplayProfile::RecoverFromCrash();
#endif

	// Match Windows main.cpp:3947 — load every registered category except
	// FullScreen (window placement is handled separately).  Using the
	// _All mask ensures Devices, MountedImages, and NVRAM round-trip across
	// restarts, and any future category added to settings.cpp is picked up
	// automatically.
	ATSettingsLoadLastProfile((ATSettingsCategory)(
		kATSettingsCategory_All & ~kATSettingsCategory_FullScreen
	));

	// SDL3-specific audio-latency default (deliberate divergence from
	// Windows Altirra).
	//
	// settings.cpp defaults "Audio: Latency" to 80 ms when the INI key
	// is absent — that's the Windows-appropriate value because the Win32
	// audio backends (WaveOut / DirectSound / WASAPI) provide exact
	// hardware-side buffer accounting plus blocking Write(), so 80 ms is
	// a reliable floor.  The SDL3 build has neither and instead uses
	// active clock recovery (see FramePacer::ComputeClockRecovery in
	// main_pacer.cpp) to pin the audio queue tight to whatever target
	// the user picks.  That feedback loop makes much smaller targets
	// reliable, so for SDL3 we override the absent-key default to 30 ms
	// (≈ 1.5 × a PipeWire quantum, ≈ 50 ms tighter A/V offset than
	// Windows out of the box).
	//
	// We ONLY apply this when the user has no explicit setting in their
	// INI.  If the key is present — even if the user wrote "80" on
	// purpose — we respect it.  This is why we check the registry type
	// directly instead of comparing the loaded value: getInt returns
	// the fallback default indistinguishably from a stored value, so we
	// would otherwise unable to tell "user chose 80" from "no setting
	// exists, fell back to 80".
	{
		const uint32 profileId = ATSettingsGetCurrentProfileId();
		VDStringA path;
		path.sprintf("Profiles\\%08X", profileId);
		VDRegistryAppKey profileKey(path.c_str(), false);
		if (profileKey.getValueType("Audio: Latency")
		    == VDRegistryKey::kTypeUnknown)
		{
			if (IATAudioOutput *ao = g_sim.GetAudioOutput())
				ao->SetLatency(30);
		}

		// SDL3-specific Basic Shaders defaults (deliberate divergence from
		// Windows Altirra).
		//
		// settings.cpp + GTIA initialisers default scanlines off and the
		// screen mask type to None, so a first-run user with the default
		// View > Screen Effects = "Basic" sees no actual CRT effect even
		// though Basic mode is supposed to produce one.  The Windows
		// Altirra UX has the user explicitly opt in via Tools > Display >
		// Effects controls — that surface doesn't exist in our SDL3
		// "Basic" toggle, so the right SDL3 default is to ship the Basic
		// look pre-configured.
		//
		// Aperture grille is the most "CRT-like" of the three masks for
		// 8-bit Atari art at typical desktop scale (DotTriad bands much
		// brighter, SlotMask is for high-DPI), and pairs with scanlines
		// at the GTIA layer to give the canonical RGB-monitor look.  All
		// the other ScreenMask params (mSourcePixelsPerDot=0.38,
		// mOpenness=0.90, mbScreenMaskIntensityCompensation=true) come
		// from ATGTIAEmulator::GetDefaultScreenMaskParams() unchanged —
		// only the type field is overridden.
		//
		// We ONLY apply this when the user has no explicit setting in
		// their INI, by the same getValueType-vs-getBool reasoning used
		// for audio latency above: getBool's fallback default is
		// indistinguishable from a stored "false", so we'd otherwise
		// flip a deliberate user choice to off back on.
		if (profileKey.getValueType("GTIA: Scanlines")
		    == VDRegistryKey::kTypeUnknown)
		{
			ATGTIAEmulator& gtia = g_sim.GetGTIA();
			gtia.SetScanlinesEnabled(true);
		}
		if (profileKey.getValueType("ScreenFX: Screen mask type")
		    == VDRegistryKey::kTypeUnknown)
		{
			ATGTIAEmulator& gtia = g_sim.GetGTIA();
			VDDScreenMaskParams sm = gtia.GetScreenMaskParams();
			sm.mType = VDDScreenMaskType::ApertureGrille;
			gtia.SetScreenMaskParams(sm);
		}
	}

	// First-run-only multi-source default.  Once a profile has an active-map
	// value (including an explicitly empty one for "None"), it is the sole
	// authority and is never changed by startup, UI-mode, or lobby code.
	if (ATInputManager *im = g_sim.GetInputManager())
		ATInputSelection::NormalizeMapNames(*im);
	ATInputSelection::SeedDefaultsIfNoSelection();

	// Register the options update callback for accelerated screen FX.
	// This mirrors Windows main.cpp — mbDisplayAccelScreenFX defaults to
	// true in ATOptions, and ATLoadSettings loads the persisted value.
	// The callback is invoked immediately (true = call now) to apply the
	// initial value, and again whenever g_ATOptions changes at runtime.
	ATOptionsAddUpdateCallback(true,
		[](ATOptions& opts, const ATOptions *prevOpts, void *) {
			g_sim.GetGTIA().SetAccelScreenFXEnabled(opts.mbDisplayAccelScreenFX);
		}
	);

	// LF-only text output toggle (test10): when the user enables this option,
	// every text file written via VDTextOutputStream (settings.ini, cheat
	// files, trace exports, H: writes, parallel-printer text output) emits
	// '\n' instead of '\r\n'.  The simulator state is unaffected; this is
	// purely host-side I/O so it is netplay-safe.
	ATOptionsAddUpdateCallback(true,
		[](ATOptions& opts, const ATOptions *prevOpts, void *) {
			if (!prevOpts || opts.mbTextOutputLFOnly != prevOpts->mbTextOutputLFOnly)
				VDTextOutputStream::SetDefaultLFOnly(opts.mbTextOutputLFOnly);
		}
	);

	// Re-apply fullscreen mode if settings change while already in fullscreen.
	// In the ImGui build the settings dialog is non-modal, so the user can
	// change fullscreen options while the emulator is fullscreen.
	ATOptionsAddUpdateCallback(false,
		[](ATOptions& opts, const ATOptions *prevOpts, void *) {
			if (!g_pWindow || !prevOpts)
				return;
			// Only act if a fullscreen-related option actually changed
			if (opts.mbFullScreenBorderless == prevOpts->mbFullScreenBorderless &&
				opts.mFullScreenWidth == prevOpts->mFullScreenWidth &&
				opts.mFullScreenHeight == prevOpts->mFullScreenHeight &&
				opts.mFullScreenRefreshRate == prevOpts->mFullScreenRefreshRate)
				return;
			// If currently in fullscreen, re-apply the mode immediately
			if (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) {
				ATApplyFullscreenMode(g_pWindow);
				// Force SDL3 to re-enter fullscreen with the new mode
				SDL_SetWindowFullscreen(g_pWindow, false);
				SDL_SetWindowFullscreen(g_pWindow, true);
			}
		}
	);

	// Initialize the virtual key map from loaded keyboard options
	// (matches Windows main.cpp:3857).
	ATUIInitVirtualKeyMap(g_kbdOpts);

	// Initialize command handlers and accelerator tables for keyboard shortcuts.
	// Must be called after settings are loaded so custom shortcuts are restored.
	{
		extern void ATUIInitSDL3Commands();
		ATUIInitSDL3Commands();
		ATUIInitDefaultAccelTables();
		ATUILoadAccelTables();
	}

	// macOS: install native NSMenu bar (replaces ImGui menu bar).
	// Must be called after SDL window creation and command/accel table init.
	// On non-Apple platforms ATMacMenuBarInit() is an inline no-op.
	ATMacMenuBarInit();

	// Create the native audio device now that settings have been loaded
	// (SetApi, SetLatency, etc. may have been called during ATLoadSettings).
	phase = "audio init";
	g_sim.GetAudioOutput()->InitNativeAudio();

	// Initialize debugger engine (breakpoint manager, event callbacks, debug targets).
	// Must be called after g_sim.Init() and ATLoadSettings() — the settings load
	// may create devices whose debug targets the debugger needs to enumerate.
	{
		extern void ATInitDebugger();
		extern void ATUIDebuggerInit();
		ATInitDebugger();
		ATUIDebuggerInit();
	}

#ifdef __EMSCRIPTEN__
	// WASM: silently skip the debugger's symbol + script auto-load
	// when the emulator cold-boots a game.
	//
	// By default Altirra looks for companion files next to the booted
	// image — for example, booting `foo.xex` triggers open() of
	// `foo.lst`, `foo.lab`, `foo.atdbg`, `foo.atdbg2` so that any
	// attached debug symbols become available automatically.  Those
	// files almost never exist in the browser's virtual filesystem
	// (users upload the game image alone), and the debugger's file
	// open call throws VDException("No such file or directory") which
	// propagates out of the deferred-boot handler and aborts the
	// emulator.
	//
	// Desktop users can still enable symbol auto-load from Configure
	// System → Debugger if they manually upload a .lst/.lab companion
	// alongside the game.
	{
		IATDebugger *dbg = ATGetDebugger();
		if (dbg) {
			dbg->SetSymbolLoadMode(false, ATDebuggerSymbolLoadMode::Disabled);
			dbg->SetSymbolLoadMode(true,  ATDebuggerSymbolLoadMode::Disabled);
			dbg->SetScriptAutoLoadMode(ATDebuggerScriptAutoLoadMode::Disabled);
		}
	}

	// WASM: the page-bar's [☰ Menu…] button is the canonical way to
	// open the Gaming-Mode hamburger menu, so the on-canvas hamburger
	// icon is redundant and would just steal canvas real estate.  Hide
	// the icon unconditionally; ATWasmOpenMenu() still navigates to
	// the menu screen when the page button is clicked.
	g_mobileState.showHamburgerMenu = false;
#endif

	// Register emulation error handler (matches Windows main.cpp:4007).
	// Must be after debugger init so OnDebuggerOpen event is available.
	ATInitEmuErrorHandlerSDL3(&g_sim);

	// Initialize the embedded compatibility database and any external override.
	{
		extern void ATCompatInit();
		ATCompatInit();
	}

	// Save options after initial load (matches Windows main.cpp:4002).
	ATOptionsSave();

	// =========================================================================
	// Choosing a UI alone is an ordinary first launch. Keep explicit
	// media and configuration launches free of setup prompts.
	const bool setupAllowed = argc <= 1 || (argc == 3
		&& !SDL_strcasecmp(argv[1], "--ui-mode")
		&& (!SDL_strcasecmp(argv[2], "gaming") || !SDL_strcasecmp(argv[2], "desktop")));

	// First-run silent defaults (WASM deep-link + Mobile Android)
	// =========================================================================
	//
	// Web deep links need usable defaults without an intervening wizard.
	// Android needs the same baseline before incoming media is handled.
	// A normal first launch on Android also offers the short setup below,
	// after native launch intents and shortcuts have been checked.
	//
	// Both surfaces resolve here.  We pre-scan argv for `--experience`
	// and `--addons` (defaults: convenient + on; matches what the
	// wizard's Convenient + add-ons path produces) and apply the two
	// orthogonal presets BEFORE ATProcessCommandLineSDL3 — so any
	// explicit CLI overrides (--memsize 128K, --hardware 130xe,
	// --stereo, etc.) win over the silent defaults.
	//
	// `deferReset=true` skips the helpers' trailing LoadROMs+ColdReset
	// because main's existing ColdReset+Resume below covers it in one
	// shot (and a duplicate ColdReset would risk wiping the --run
	// payload that ATProcessCommandLineSDL3 is about to load).
	//
	// Subsequent visits (registry has data → registryHadAnything=true)
	// skip this block — the persisted config wins.
	//
	// `?experience=convenient|authentic` and `?addons=on|off|0|1|...`
	// are documented in HOSTING.md and src/AltirraSDL/cmake/embed_kit/EMBED.md.
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
	{
		extern void Wiz_ApplyConvenientExperience(ATSimulator&, bool);
		extern void Wiz_ApplyAuthenticExperience (ATSimulator&, bool);
		extern void Wiz_ApplyHardwareAddons(ATSimulator&, bool, bool);
		extern void Wiz_FormatConfigSummaryLine(ATSimulator&, char*, size_t);

		const char *expChoice    = "convenient";
		const char *addonsChoice = "on";
		for (int i = 1; i + 1 < argc; ++i) {
			if (argv[i] && argv[i+1]) {
				if (std::strcmp(argv[i], "--experience") == 0)
					expChoice = argv[i + 1];
				else if (std::strcmp(argv[i], "--addons") == 0)
					addonsChoice = argv[i + 1];
			}
		}

		auto isFalsy = [](const char *v) {
			return v && (
				strcasecmp(v, "off")      == 0 ||
				strcasecmp(v, "0")        == 0 ||
				strcasecmp(v, "false")    == 0 ||
				strcasecmp(v, "disabled") == 0 ||
				strcasecmp(v, "no")       == 0);
		};
		const bool addonsOn = !isFalsy(addonsChoice);
		const bool authentic = (strcasecmp(expChoice, "authentic") == 0);

		// Android needs its disk and hardware defaults before processing
		// launch intents, even if the short wizard opens afterwards.
#  if defined(__EMSCRIPTEN__)
		const bool brokerActive = ATWasmBrokerIsActive();
		const bool wizardWillFire = setupAllowed && !brokerActive;
#  else  // __ANDROID__
		const bool brokerActive = false;
		const bool wizardWillFire = false;
#  endif

		if (!registryHadAnything && !brokerActive && !wizardWillFire) {
			if (authentic)
				Wiz_ApplyAuthenticExperience(g_sim, /*deferReset=*/true);
			else
				Wiz_ApplyConvenientExperience(g_sim, /*deferReset=*/true);
			Wiz_ApplyHardwareAddons(g_sim, addonsOn, /*deferReset=*/true);

#  if defined(__ANDROID__)
			// Android Gaming Mode default: persistent disk saves. Users
			// can change it in Disk Drives > Saving Type, or in Desktop
			// Mode through Configure System > Media > Defaults. The disk
			// write mode is read from g_ATOptions.mDefaultWriteMode at
			// mount time.
			g_ATOptions.mDefaultWriteMode = kATMediaWriteMode_RW;
			g_ATOptions.mbDirty = true;
			ATOptionsSave();

			// ATOptionsSave updates the registry provider only. Flush now
			// because Android may terminate a first-run app before a normal
			// suspend or clean exit.
			try {
				extern void ATRegistryFlushToDisk();
				ATRegistryFlushToDisk();
			} catch (...) {
				SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
					"Altirra: registry flush failed while saving Android "
					"disk defaults");
			}
#  endif

#  if defined(__EMSCRIPTEN__)
			extern void SetFirstRunComplete();
			SetFirstRunComplete();
#  endif

			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: first-run silent defaults applied "
				"(experience=%s, addons=%s)",
				authentic ? "authentic" : "convenient",
				addonsOn ? "on" : "off");

#  if defined(__EMSCRIPTEN__)
			// Deep links bypass the wizard's summary.
			char summary[256];
			Wiz_FormatConfigSummaryLine(g_sim, summary, sizeof(summary));
			ATTouchPushFeedback("Defaults applied", summary,
				ATTouchToastSeverity::Info);
#  endif
		} else if (registryHadAnything) {
			// Returning user — they have persisted settings from a
			// previous run.  Even if Mobile/FirstRunComplete was never
			// written (because they only used Desktop Mode previously),
			// they're NOT a first-run visitor.  Without this, switching
			// to Gaming Mode for the first time would fire the
			// shortened FirstRunWizard and a single tap on its action
			// buttons would silently overwrite their existing
			// VBXE/Covox/Stereo POKEY/Memory/Artifact/SIO/Filter
			// settings with the convenient+on defaults — destroying
			// the configuration they spent time on.
			extern void SetFirstRunComplete();
			SetFirstRunComplete();
		}
	}
#endif

	// Full command-line processing matching Windows uicommandline.cpp.
	// Handles all switches (--debug, --debugcmd, --hardware, --ntsc, etc.),
	// media loading (--cart, --disk, --run, positional args), startup.atdbg,
	// and debug suspend mode.  Returns true if any boot image was loaded.
	bool cmdLineHadBootImage = ATProcessCommandLineSDL3(argc, argv);
#ifdef __ANDROID__
	const bool androidLaunchMedia = ATAndroid_TakeMediaIntent();
	const bool androidLaunchShortcut = ATAndroid_HasGameShortcut();
	const bool resumeAfterUpdate = nightlyRestart || ATMobileUI_UpdateWasInstalled();
	const bool activityRestored = ATAndroid_WasActivityRestored();
#else
	constexpr bool androidLaunchMedia = false;
	constexpr bool androidLaunchShortcut = false;
	const bool resumeAfterUpdate = nightlyRestart;
	// Only Android closes a background app that the user expects to find
	// as they left it. UI tests can simulate that.
	const bool activityRestored = g_testModeEnabled
		&& SDL_getenv("ALTIRRA_TEST_ACTIVITY_RESTORED") != nullptr;
#endif
	g_mobileState.recoverSession = activityRestored
		&& ATMobileUI_WasPlayingInBackground();
	const bool explicitLaunch = cmdLineHadBootImage || androidLaunchMedia || androidLaunchShortcut;
#ifdef __EMSCRIPTEN__
	constexpr bool gateNightlyStartup = false;
#else
	const bool gateNightlyStartup = !explicitLaunch;
#endif
	if (explicitLaunch)
		ATNightlyNoteInteraction();
	if (cmdLineHadBootImage && ATUIIsGamingMode()) {
		// Command line booted a game (--run, --cart, --disk, --tape).
		// Without this, ui_mobile.cpp's None-screen handler sees
		// gameLoaded=false on the first frames and redirects to the
		// Game Library overlay — even though the cart/XEX is already
		// running.  Gaming Mode might be on either because the user
		// kept it from a previous session (registry-restored) or
		// because the WASM JS shell will toggle it via
		// ATWasmSetGamingMode shortly after this; in both cases the
		// flag must be true.
		GameBrowser_Init();
		ATMobileUI_ClearSuspendState();
		g_mobileState.currentScreen = ATMobileUIScreen::None;
		g_mobileState.gameLoaded    = true;
	}
	if (!cmdLineHadBootImage) {
		if (ATUIIsGamingMode()) {
			g_mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
			g_mobileState.gameLoaded = false;
			g_sim.Pause();
			g_sim.ColdReset();
		} else {
			g_sim.ColdReset();
			if (gateNightlyStartup)
				g_sim.Pause();
			else
				g_sim.Resume();
		}
	}

	// Auto-show setup wizard on first run (matches Windows uicommandline.cpp:824-840).
	// Skip if: already shown before, command line had arguments, or registry had data
	// (meaning the program has been run before).
	{
		VDRegistryAppKey key;
		if (!key.getBool("ShownSetupWizard")) {
			key.setBool("ShownSetupWizard", true);


#if defined(__EMSCRIPTEN__)
			// Broker mode (M3): the page broker has already taken the
			// user through a "publish session"-equivalent flow before
			// spawning this WASM emulator.  Showing the setup wizard
			// here would defeat the entire purpose of the broker
			// (instant gaming-mode landing).  ATWasmBrokerIsActive()
			// is forward-declared at file scope above (function-body
			// `extern "C"` is ill-formed in C++).
			const bool brokerActive = ATWasmBrokerIsActive();
#else
			constexpr bool brokerActive = false;
#endif

			const bool offerSetup = setupAllowed && !registryHadAnything
				&& !brokerActive && !explicitLaunch && !nightlyRestart;
			if (offerSetup && ATUIIsGamingMode()) {
				// The initial GameBrowser screen would otherwise suppress
				// the short wizard until the user booted their first game.
				g_mobileState.currentScreen = ATMobileUIScreen::FirstRunWizard;
			} else if (offerSetup) {
				extern void Wiz_Open(ATUIState &);
				Wiz_Open(g_uiState);
			} else if (ATUIIsGamingMode() && ATMobileUI_IsFirstRun()) {
				// Never interrupt a direct launch with setup on the first frame.
				extern void SetFirstRunComplete();
				SetFirstRunComplete();
			}
		}
	}

	phase = "main loop";
	g_pacer.Init();
	UpdatePacerRate();

	if (ATUIIsGamingMode()) {
		ATMobileUI_ApplyVisualEffects(g_mobileState);
		ATMobileUI_ApplyPerformancePreset(g_mobileState);
	}

	const auto finishStartup = [explicitLaunch, resumeAfterUpdate, gateNightlyStartup] {
		bool launchRequested = explicitLaunch;
#ifdef __ANDROID__
		launchRequested |= ATAndroid_HasGameShortcut();
#endif
		const bool gaming = ATUIIsGamingMode();
		if (gaming)
			GameBrowser_Init();
		else if (gateNightlyStartup)
			g_sim.Resume();
		ATUIFujiNetLaunchStartup(launchRequested);
		if (gaming && !launchRequested
			&& ATMobileUI_RestoreSuspendState(g_sim, g_mobileState, resumeAfterUpdate)) {
			// Restoring the profile can change video standard and vsync.
			// Select the new timing before submitting the first frame.
			UpdatePacerRate();
			if (g_sim.IsRunning()) {
				if (auto *audio = g_sim.GetAudioOutput())
					audio->Pause();
				g_startupGameHandoff = StartupGameHandoff::AwaitingFrame;
			}
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: restored previous session from checkpoint");
		}
		g_mobileState.recoverSession = false;
	};
	ATNightlyStart(g_testModeEnabled, gateNightlyStartup, androidLaunchShortcut);
	g_waitForStartup = ATNightlyStartupPending();
	if (!g_waitForStartup)
		finishStartup();
	else if (ATUIIsGamingMode() && !explicitLaunch)
		ATMobileUI_PrepareStartupCheckpoint(g_mobileState, resumeAfterUpdate);

#ifdef __ANDROID__
	if (androidLaunchShortcut) {
		OpenAndroidGameShortcut();
		ATUIPollDeferredActions();
	}
#endif

	// Present once immediately so compositors show the window.
	RenderAndPresent();

	SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Altirra: entering main loop");

	// Main loop.  Mirrors the Windows idle handler structure:
	//
	// 1. Advance() runs emulation for up to g_ATSimScanlinesPerAdvance
	//    scanlines (default 32).  A full NTSC frame is 262 scanlines,
	//    so ~9 Advance() calls per frame.
	//
	// 2. When Advance() returns kAdvanceResult_WaitingForFrame, GTIA
	//    has completed a frame.  We upload it, present, and then SLEEP
	//    until it's time for the next frame (frame pacing).
	//
	// 3. The Windows version sleeps via MsgWaitForMultipleObjects or a
	//    waitable timer.  We use SDL_DelayPrecise() for equivalent
	//    nanosecond-precision sleep.
	//
	// Without this sleep, the emulator runs Advance() as fast as the
	// CPU allows, producing frames far faster than 60 Hz.

	// --- Tick body ----------------------------------------------------
	// Extracted to a capture-free lambda so the browser target
	// (Emscripten) can drive it via `emscripten_set_main_loop` while
	// native targets keep the same code path inside an explicit while
	// loop.  Every `continue` inside the body became `return;`
	// (equivalent semantics — skip the rest of this iteration and come
	// back at the next tick) and the sole `break` (the
	// `if (!g_running) break;` right after HandleEvents) became
	// `if (!g_running) return;`.  `g_pacer.WaitForNextFrame()` calls
	// are skipped on WASM because the browser's requestAnimationFrame
	// already paces us at the display refresh rate — calling the pacer's
	// SDL_DelayPrecise on top would produce a long stall instead.
	//
	// Capture list is intentionally empty (`[]`): under WASM the
	// emscripten_set_main_loop path throws an unwind exception out of
	// main() that destroys its stack frame, so any captured reference
	// would dangle.  Every symbol the body references is either a
	// global, a file-static, a function, or a static-local inside
	// the lambda itself.
#ifdef ALTIRRA_NETPLAY_ENABLED
	ATNetplayGlue::SetReplayFrameCallback([]() -> bool {
		const bool paused = g_sim.IsPaused();
		auto* audio = g_sim.GetAudioOutput();
		struct ReplayGuard {
			IATAudioOutput* audio; bool paused;
			~ReplayGuard() {
				if (audio) audio->SetReplayMode(false);
				if (paused) g_sim.Pause();
			}
		} guard{audio, paused};
		if (audio) audio->SetReplayMode(true);
		g_sim.Resume();
		// Advance may be configured to yield after a single scanline.
		const uint32 maxParts = g_sim.GetAntic().GetScanlineCount() + 2;
		for (uint32 part = 0; part < maxParts; ++part) {
			const auto result = g_sim.Advance(false);
			if (g_pDisplay->IsFramePending()) {
				g_pDisplay->PrepareFrame();
				return true;
			}
			if (result == ATSimulator::kAdvanceResult_Stopped) return false;
		}
		return false;
	});
#endif
	auto tickBody = [finishStartup]() {
		bool emulating = false;
		const vdscopeexit updatePlayTime([&] {
			const bool showingGame = ATUIIsGamingMode()
				? g_mobileState.gameLoaded
					&& g_mobileState.currentScreen == ATMobileUIScreen::None
					&& !ATMobileUI_HasDialog() && !GameBrowser_IsVariantPickerOpen()
				: !g_uiState.showGameLibrary && !ATUIIsMenuOpen();
			const bool focused = g_testModeEnabled ? ATTestModeWindowFocused(g_winActive)
				: g_winActive && !g_headless;
			GameBrowser_UpdatePlayTime(emulating && showingGame && focused
				&& g_sim.IsRunning() && g_sim.IsPowered() && !g_appSuspended
				&& !ATUIIsConfirmDialogActive() && !ATNightlyOwnsInput()
				&& !ATNetplayGlue::IsSessionEngaged());
		});
#ifdef __ANDROID__
		const Uint64 uiTickStarted = SDL_GetTicksNS();
#else
		constexpr Uint64 uiTickStarted = 0;
#endif
		ATMacAutoreleasePool tickAutoreleasePool;

		static bool wasTrackingNativeMenu = false;
		const bool trackingNativeMenu = ATMacMenuBarIsTracking();
		if (trackingNativeMenu && !wasTrackingNativeMenu)
			ReleaseEmulatorInputsForUI();
		wasTrackingNativeMenu = trackingNativeMenu;
		if (!trackingNativeMenu)
			HandleEvents();
		if (!g_running) return;

		ATInputSelection::UpdateHardwareDefaults();

#ifdef __ANDROID__
		const bool useSecondScreen = g_uiState.showVirtualKeyboard
			&& g_uiState.oskPlacement == kOSKPlacement_SecondScreen
			&& !g_appSuspended && g_winActive && !g_uiState.showGameLibrary
			&& !ATUIIsMenuOpen() && !ATUIIsGuidedJoystickSetupOpen()
			&& !ATUIIsEmuErrorDialogOpen() && !ATUIIsConfirmDialogActive()
			&& !ATNightlyOwnsInput() && !ATDisplayRecovery::Active()
			&& !ATDisplayAdvisor::Active()
			&& (!ATUIIsGamingMode()
				|| (g_mobileState.currentScreen == ATMobileUIScreen::None
					&& !ATMobileUI_HasDialog()));
		if (ATUIVirtualKeyboard_UpdateSecondaryDisplay(g_sim, useSecondScreen))
			g_uiState.showVirtualKeyboard = false;
#endif

		// Requests are plain data until applied here on the emulation thread.
		static std::deque<ATInstanceReuseRequest> instanceRequests;
		ATInstanceReuseRequest request;
		while (instanceRequests.size() < 32 && ATInstanceReusePoll(request))
			instanceRequests.push_back(std::move(request));
		bool canApplyInstanceRequest = !ATMacMenuBarIsTracking();
#ifdef ALTIRRA_NETPLAY_ENABLED
		canApplyInstanceRequest &= !ATNetplayGlue::IsSessionEngaged();
#endif
		if (canApplyInstanceRequest && !instanceRequests.empty()) {
			auto incoming = std::move(instanceRequests.front());
			instanceRequests.pop_front();
			std::vector<char*> args;
			for (auto& arg : incoming.mArguments) args.push_back(arg.data());
			args.push_back(nullptr);
			ATProcessForwardedCommandLineSDL3((int)args.size() - 1,
				args.data(), incoming.mWorkingDirectory.c_str());
			SDL_RestoreWindow(g_pWindow);
			SDL_RaiseWindow(g_pWindow);
		}

		// Advance time-dependent touch input independently of UI rendering.
		// External WASM controls remain active when touch chrome is hidden,
		// and auto-fire must continue through alternate mobile screens.
		ATTouchControls_Tick(ATUIIsGamingMode() && g_mobileState.showTouchControls
			? g_mobileState.layoutConfig.fireButtons : 1);

		// Update SDL window title from current simulator config
		// (no-op unless config or active profile actually changed).
		extern void ATUpdateWindowCaption();
		ATUpdateWindowCaption();

		// Process test mode commands from external agent (no-op if not in test mode)
		ATTestModePollCommands(g_sim, g_uiState);

		if (g_waitForStartup) {
#ifdef __ANDROID__
			if (ATAndroid_HasGameShortcut())
				ATNightlyDeferStartup();
#endif
			if (ATNightlyStartupPending()) {
				RenderIdleUI(uiTickStarted);
				return;
			}
			g_waitForStartup = false;
			finishStartup();
		}
		ATMobileUI_DiscardStartupPreparation(false);
		ATMobileUI_SettleStartupRestore(false);

#ifdef ALTIRRA_BRIDGE_ENABLED
		// Process AltirraBridge commands from external scripting clients
		// (no-op if --bridge wasn't passed). Single-threaded: socket I/O
		// happens here on the main thread, capped at 64 commands/frame.
		ATBridge::Poll(g_sim, g_uiState);
#endif

#ifdef ALTIRRA_MCP_ENABLED
		// Embedded MCP server (no-op while disabled). Same single-threaded
		// model as the bridge: socket I/O and tool calls run here. Its
		// frame gate is driven by ATBridge::OnFrameCompleted().
		ATMCPServer::Poll(g_sim);
#endif

#ifdef ALTIRRA_NETPLAY_ENABLED
		// Drive the netplay coordinator (no-op when no session exists).
		// Drains the UDP socket, runs the handshake / snapshot transfer
		// state machine, and emits outgoing input packets.  Must run
		// BEFORE the pause-inactive check and the Advance() call so
		// that CanAdvanceThisTick() reflects the freshly-drained peer
		// input state for this tick.
		ATNetplayGlue::Poll(SDL_GetTicks());
		ATNetplayUI_Poll(SDL_GetTicks());
#endif

		// Drain the cooperative lazy-timer scheduler (see
		// src/system/source/time_sdl3.cpp).  Every VDLazyTimer callback
		// in the build — disk auto-flush, IDE flush, virtual-folder file
		// close — runs from here, on the main thread, matching the Win32
		// WM_TIMER contract documented in <vd2/system/time.h>.  Must be
		// called every tick, on every platform.
		VDLazyTimerTick();

#ifdef __EMSCRIPTEN__
		// Drain any pending upload / boot / library-refresh requests
		// posted by the JS shell via ATWasmOnFileUploaded (see
		// wasm_bridge.cpp).  Safe to call every tick; no-op when the
		// queue is empty.  Forward-declared at file scope above.
		ATWasmBridgeTick();

		// Periodically snapshot live settings and flush IDBFS so writes
		// (emulator settings, save states, registry updates, or uploaded
		// files that skipped the upload-time syncfs) persist to IndexedDB
		// within
		// a few seconds of happening.  pagehide is a best-effort
		// fire-and-forget safety net; this is the primary durability
		// mechanism and covers the common "user closes the tab"
		// case without relying on onbeforeunload / pagehide firing.
		//
		// Interval: every 600 ticks ≈ 10 s at 60 Hz.  Shorter wastes
		// IDB transactions on unchanged state, longer loses more
		// recent writes on ungraceful close.  Tuned by feel.
		static int s_wasmFlushTick = 0;
		if (++s_wasmFlushTick >= 600) {
			s_wasmFlushTick = 0;
			ATWasmPersistSettings();
			ATWasmSyncFSOut();
		}
#endif

		// Android can resolve an Open with request before SDL's event queue exists.
		// Transfer one request at a time to the regular boot handler.
#ifdef __ANDROID__
		if (!g_appSuspended) {
			const bool openingMedia = ATAndroid_TakeMediaIntent();
			if (openingMedia)
				ATNightlyNoteInteraction();
			if (g_mobileState.currentScreen == ATMobileUIScreen::FirstRunWizard
				&& (openingMedia || ATAndroid_HasGameShortcut())) {
				extern void SetFirstRunComplete();
				SetFirstRunComplete();
				g_mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
			}
			std::string path;
			OpenAndroidGameShortcut();
			if (ATAndroid_PollOpenedMedia(path)) {
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (ATNetplayGlue::IsSessionEngaged()) {
					ATTouchPushToast("End the Online Play session to open another game.",
						ATTouchToastSeverity::Warning);
				} else
#endif
					ATUIBootAndroidMedia(path.c_str());
			}
		}
#endif

		// Process deferred file dialog results on main thread
		ATUIPollDeferredActions();
		if (g_startupGameHandoff != StartupGameHandoff::None
			&& (!g_mobileState.gameLoaded || g_mobileState.currentScreen != ATMobileUIScreen::None
				|| !g_sim.IsRunning()))
			FinishStartupGameHandoff();

		// Surface any background I/O exceptions from active recording
		// writers (video/audio/SAP/VGM). Parity with Windows main.cpp:3098
		// ATUIFrontEnd::CheckRecordingExceptions(). No-op when nothing is
		// recording; when a writer reports an error it is torn down and a
		// modal error is shown to the user.
		ATUICheckRecordingExceptions();

		// Tick the debugger engine (process queued commands)
		ATUIDebuggerTick();

		// Android/mobile: while backgrounded, do not advance emulation
		// and do not render.  Just keep pumping events so we receive the
		// resume notification.  Longer sleep to stay off the CPU.  Must
		// be checked BEFORE pauseInactive so we take the cheap path and
		// avoid even the no-op RenderAndPresent call.
		if (g_appSuspended) {
			SuspendBrowserFrameSchedule();
#ifndef __EMSCRIPTEN__
			// On WASM the browser already throttles hidden-tab rAF to
			// ~1 Hz, so the equivalent of this sleep happens outside
			// our loop.  SDL_Delay would block the single JS thread
			// unnecessarily.
			SDL_Delay(100);
#endif
			return;
		}

#ifndef __EMSCRIPTEN__
		// Android can replace the window surface while the app is in the
		// background. Reattach before the queue limit or VSync recreates the
		// swapchain, and do not run without a surface to present to.
		if (!g_pBackend->PrepareWindowSurface()) {
			SDL_Delay(16);
			return;
		}

		// Update even when paused, before starting the next render pass.
		if (g_pBackend->GetFramesInFlight() && !ATDisplayRecovery::ContextLost()
			&& !ATTimingOnline())
			g_pBackend->SetFramesInFlight(g_uiState.framesInFlight);
#endif
		const bool mobileFileBrowserOpen = ATUIIsGamingMode()
			&& (g_mobileState.currentScreen == ATMobileUIScreen::FileBrowser
				|| g_mobileState.currentScreen == ATMobileUIScreen::GameBrowser);
		if (ATUIPollFileDialogPause(mobileFileBrowserOpen)) {
			SuspendBrowserFrameSchedule();
			for (int i = 0; i < 16; ++i) {
				if (!ATUIGetQueue().Run())
					break;
			}
			g_sim.FlushDeferredEvents();
			RenderIdleUI(uiTickStarted);
			return;
		}

		// Pause emulation when window loses focus (if enabled).
		// Suppressed during an active netplay session: if the joiner
		// stops advancing because their window is in the background
		// the host stalls on peer-silence, desyncs, and the joiner
		// sees a frozen black screen (no GTIA frames completed since
		// the snapshot apply).  Netplay MUST keep ticking while both
		// peers are connected.
		bool pauseInactive = ATUIGetPauseWhenInactive() && !g_winActive;
#ifdef ALTIRRA_BRIDGE_ENABLED
		// A bridge or MCP FRAME / CYCLES / SCANLINES / BOOT_BARE is an
		// explicit automation step. Let it complete even if the visible
		// window is inactive; otherwise the gate can remain armed forever
		// until the user focuses the window again. Free-running RESUME
		// still follows the user's pause-when-inactive preference.
		if (ATBridge::IsAutomationGateActive())
			pauseInactive = false;
#endif
#ifdef ALTIRRA_NETPLAY_ENABLED
		// Force pause-when-inactive off only once a peer is engaged —
		// merely hosting (no peer) doesn't suffer from a stalled sim,
		// and the user's preference should be honoured then.
		if (ATNetplayGlue::IsSessionEngaged()) pauseInactive = false;
#endif

		bool pauseMenu = ATUIShouldPauseForMenus();
#ifdef ALTIRRA_BRIDGE_ENABLED
		if (ATBridge::IsFrameGateActive()) pauseMenu = false;
#endif
		if (pauseInactive || pauseMenu || ATUIIsMediaConfirmationActive()) {
			SuspendBrowserFrameSchedule();
			// Window inactive — render for UI responsiveness, sleep.
			RenderIdleUI(uiTickStarted);
			return;
		}

		if (!g_sim.IsRunning()) {
			// A 1% frame deadline must not delay paused UI/deferred work.
			SuspendBrowserFrameSchedule();
			for (int i = 0; i < 16; ++i) {
				if (!ATUIGetQueue().Run())
					break;
			}
			g_sim.FlushDeferredEvents();
			g_macLeakNewFrame = g_pDisplay->IsFramePending();
			g_pDisplay->PrepareFrame();
			ATMacLeakDebugSetPaused(true);
			RenderIdleUI(uiTickStarted);
			return;
		}
		emulating = true;

		// Turbo frame-skip: in turbo mode, drop most frames at the GTIA
		// framebuffer-allocation level so GTIA skips artifacting / palette
		// correction / framebuffer writes for (divisor-1) of every divisor
		// frames. The divisor must be keyed to the emulated frame counter,
		// not to Advance() calls: a full Atari frame takes several Advance()
		// chunks, and a chunk-phase drop decision can randomly drop whole
		// visible frames for the duration of a short F1 warp press.
		const bool turbo = g_sim.IsTurboModeEnabled();
		const bool framePacingDisabled = ATIsFramePacingDisabled();
#ifndef __EMSCRIPTEN__
		// Changing present mode can recreate the Android swapchain.
		// Apply it before emulation can produce audio for this frame.
		const int wantInterval = (turbo || g_headless || framePacingDisabled)
			? 0 : g_desiredSwapInterval;
		static int s_lastInterval = 0;
		static bool vsyncActive = false;
		if (wantInterval != s_lastInterval) {
			s_lastInterval = wantInterval;
			const bool applied = g_pRenderer
				? SDL_SetRenderVSync(g_pRenderer, wantInterval)
				: SDL_GL_SetSwapInterval(wantInterval);
			vsyncActive = applied && wantInterval == 1;
			if (!applied)
				LOG_INFO("Main", "Could not set VSync interval %d: %s",
					wantInterval, SDL_GetError());
		}
#endif
#ifndef __EMSCRIPTEN__
		// Long frame periods must never sleep across event handling. Render
		// and pump the ordinary loop while a sub-20Hz frame is not due.
		static double slowPeriod = 0.0;
		static uint64_t nextSlowFrame = 0;
		const double userRate = (ATUIGetSpeedModifier() + 1.0)
			* (ATUIGetSlowMotion() ? 0.5 : 1.0);
		if (slowPeriod || userRate < 0.34) UpdatePacerRate();
		const bool cooperativeSlowPacing = !turbo && !framePacingDisabled
			&& g_pacer.targetSecsPerFrame > 0.05;
		const uint64_t now = SDL_GetPerformanceCounter();
		if (cooperativeSlowPacing) {
			if (slowPeriod != g_pacer.targetSecsPerFrame) {
				slowPeriod = g_pacer.targetSecsPerFrame;
				nextSlowFrame = now;
			}
			if (now < nextSlowFrame) {
				RenderAndPresent();
				SDL_Delay(16);
				return;
			}
		} else if (slowPeriod) {
			slowPeriod = 0;
			nextSlowFrame = 0;
			g_pacer.lastFrameTime = now;
			g_pacer.errorAccum = 0;
		}
#endif
		const uint32 turboDivisor =
			std::clamp<uint32>((uint32)(sint32)g_ATCVEngineTurboFPSDivisor, 1u, 100u);
#ifndef __EMSCRIPTEN__
		const uint32 presentedFrame = g_sim.GetAntic().GetPresentedFrameCounter();
		const bool dropFrame = turbo && (presentedFrame % turboDivisor) != 0;
#endif

#ifdef ALTIRRA_NETPLAY_ENABLED
		if (ATNetplayGlue::IsLockstepping()) {
			// Capture local SDL input state and push to the
			// coordinator (keyed D frames ahead per the lockstep
			// invariant).
			if (!ATNetplayGlue::ProcessRollback()) return;
			ATNetplayGlue::SubmitLocalInput();

			// If the peer hasn't delivered their input for the
			// current emu frame yet, do a bounded fast-poll
			// instead of going through the full RenderAndPresent
			// (which blocks on vsync for up to ~16.7 ms).  On
			// localhost the peer's packet arrives sub-ms; a
			// vsync block here would turn a 0.5 ms wait into a
			// 16.7 ms wait and halve aggregate throughput to
			// ~30 fps (both peers block symmetrically each
			// frame).  See docs/netplay-architecture.md §6.
			if (!ATNetplayGlue::CanAdvanceThisTick()) {
				const uint64_t stallStartMs = SDL_GetTicks();
				const uint64_t stallBudgetMs = 12;  // < 1 frame
				while (!ATNetplayGlue::CanAdvanceThisTick()
				       && SDL_GetTicks() - stallStartMs < stallBudgetMs) {
					SDL_Delay(0);  // yield to OS, no block
					ATNetplayGlue::Poll(SDL_GetTicks());
					if (!ATNetplayGlue::ProcessRollback()) return;
				}
				// Still closed after the budget — fall back to
				// render + vsync so the UI stays responsive and
				// the user can see the "Peer: N ms ago" HUD go
				// red.  Retry next iteration.
				if (!ATNetplayGlue::CanAdvanceThisTick()) {
					SuspendBrowserFrameSchedule();
					RenderAndPresent();
#ifndef __EMSCRIPTEN__
					if (!turbo && !ATIsFramePacingDisabled())
						g_pacer.WaitForNextFrame();
#endif
					return;
				}
				// Gate opened inside the fast-poll budget —
				// resubmit local input (currentFrame may have
				// shifted) and fall through to Advance.
				if (!ATNetplayGlue::ProcessRollback()) return;
				ATNetplayGlue::SubmitLocalInput();
			}

			// Both peers' inputs for the upcoming frame are
			// available — drive the netplay-owned controller
			// ports with them so the sim's joystick reads
			// reflect (host, joiner) in lockstep.
			ATNetplayGlue::ApplyFrameInputsToSim();
		}
#endif

		// ── Emulation advance (paced on WASM) ─────────────────────
		//
		// Each Advance() call runs at most g_ATSimScanlinesPerAdvance
		// (default 32) scanlines.  A full NTSC frame is 262 lines, so
		// producing one displayed frame takes ~9 Advance() calls.
		//
		// On NATIVE the outer while(g_running) loop + g_pacer handle
		// timing: the loop spins Advance() until hadFrame, then
		// g_pacer.WaitForNextFrame() sleeps until the next target
		// frame.  That gives cycle-accurate Hardware / Broadcast /
		// Integral pacing driven by g_pacer.targetSecsPerFrame.
		//
		// Browser animation ticks may owe several emulated frames (e.g.
		// 800% at 60Hz, or normal speed on a 30Hz display). Consume clock
		// credit only after each completed frame and keep a shared 14ms
		// execution budget so input/rendering remain responsive.
		ATSimulator::AdvanceResult result = ATSimulator::kAdvanceResult_Running;
		bool hadFrame = false;
		bool skipPresent = false;
		static ATPresentationSkip presentation;
		// Evaluate at completion, never once per Advance() chunk. Keep the
		// ordinary path for automation, lockstep, non-game UI and capture.
		auto canOptimize = [&]() {
			return !turbo && !framePacingDisabled && !ATTimingOnline()
#ifdef ALTIRRA_BRIDGE_ENABLED
				&& !ATBridge::IsEnabled() && !ATBridge::IsAutomationGateActive()
#endif
				&& g_sim.IsRunning() && ATUIGetSpeedModifier() == 0
				&& !ATUIGetSlowMotion() && !ATUIDebuggerIsOpen()
				&& !ATUIIsRecording() && !ATSDLGetActiveVideoOutput()
				&& !ATDisplayRecovery::Active() && !ATDisplayRecovery::ContextLost()
				&& !ATDisplayAdvisor::Active() && !g_waitForStartup
				&& g_startupGameHandoff == StartupGameHandoff::None
				&& !ATUIIsDialogVisible(g_uiState) && !ATUIIsMenuOpen()
				&& !ATUIWantCaptureKeyboard() && !ATUIIsConfirmDialogActive()
				&& !ATNightlyOwnsInput()
				&& (!ATUIIsGamingMode() || (g_mobileState.currentScreen
					== ATMobileUIScreen::None && !ATMobileUI_HasDialog()));
		};
		auto skipFrame = [&]() {
			const int mode = g_uiState.presentationSkip && canOptimize()
				? g_uiState.presentationSkip : 0;
			const bool omit = presentation.ShouldSkip(mode, mode ? SDL_GetTicksNS() : 0,
				g_pacer.targetSecsPerFrame);
			if (omit)
				++g_skippedPresentations;
			return omit;
		};
#ifdef __EMSCRIPTEN__
		UpdatePacerRate();
		s_browserFrameScheduler.BeginTick(SDL_GetTicksNS() * 1e-9,
			g_pacer.targetSecsPerFrame, turbo);
		const uint64_t advStartNS = SDL_GetTicksNS();
		constexpr uint64_t tickBudgetNS = 14000000;
		const uint64_t workStart = advStartNS;
		while (s_browserFrameScheduler.IsFrameDue()) {
			if (SDL_GetTicksNS() - advStartNS >= tickBudgetNS) {
				s_browserFrameScheduler.OnBudgetExhausted();
				break;
			}
#ifdef ALTIRRA_NETPLAY_ENABLED
			// Every completed frame changes the lockstep input index.
			// Never reuse the previous frame's inputs during catch-up.
			if (ATNetplayGlue::IsLockstepping()) {
				if (!ATNetplayGlue::ProcessRollback()) return;
				ATNetplayGlue::SubmitLocalInput();
				if (!ATNetplayGlue::CanAdvanceThisTick()) {
					SuspendBrowserFrameSchedule();
					break;
				}
				ATNetplayGlue::ApplyFrameInputsToSim();
			}
#endif
			const uint32 browserFrame = g_sim.GetAntic().GetPresentedFrameCounter();
			const bool browserDrop = turbo && (browserFrame % turboDivisor) != 0;
			result = g_sim.Advance(browserDrop);
			const bool completedThisAdvance = g_pDisplay->IsFramePending();
			if (completedThisAdvance) {
				const bool omit = skipFrame();
				skipPresent = (!hadFrame || skipPresent) && omit;
				hadFrame = true;
				// Keep the last visible frame in a browser catch-up tick.
				if (omit)
					g_pDisplay->DiscardPendingFrame();
				else
					g_pDisplay->PrepareFrame();
				s_browserFrameScheduler.OnFrameCompleted();
#ifdef ALTIRRA_NETPLAY_ENABLED
				ATNetplayGlue::OnFrameAdvanced();
#endif
			}
			if (result == ATSimulator::kAdvanceResult_Stopped) {
				SuspendBrowserFrameSchedule();
				break;
			}
			if (result == ATSimulator::kAdvanceResult_WaitingForFrame
				&& !completedThisAdvance)
				break;
		}
#else
		// Native Advance may return many times during a single frame.
		// Start at its first chunk, after the previous frame's waits.
		static uint64_t workStart = 0;
		if (g_uiState.runAheadFrames && !workStart)
			workStart = SDL_GetTicksNS();
		result = g_sim.Advance(dropFrame);
		hadFrame = g_pDisplay->IsFramePending();
		if (hadFrame && skipFrame()) {
			skipPresent = true;
			g_pDisplay->DiscardPendingFrame();
		}
#endif
		// Drain deferred UI queue steps (custom-device VM commands,
		// alert dialogs, etc.). Bounded to a handful per tick so a
		// runaway script can't stall the frame loop.
		for (int i = 0; i < 16; ++i) {
			if (!ATUIGetQueue().Run())
				break;
		}

		g_macLeakNewFrame = hadFrame || g_pDisplay->IsFramePending();
		const bool videoReady = g_pDisplay->PrepareFrame();
		bool measureWork = false;
		uint64_t predictionNS = 0;
		if (hadFrame && videoReady && g_uiState.runAheadFrames && !skipPresent
			// Keep the last gameplay measurement visible while navigating
			// to settings, including the menu that opens Configure System.
			&& !ATUIIsMenuOpen() && !ATUIIsDialogVisible(g_uiState)
			&& !g_uiState.showSystemConfig && (!ATUIIsGamingMode()
				|| g_mobileState.currentScreen == ATMobileUIScreen::None)) {
			const auto begin = SDL_GetTicksNS();
			auto period = (uint64_t)(g_pacer.targetSecsPerFrame * 1e9);
#ifdef __EMSCRIPTEN__
			period = std::min(period, tickBudgetNS);
#endif
			g_runAheadBudget.Configure(g_uiState.runAheadFrames,
				g_sim.GetColdStartId(), period);
			const int depth = g_runAheadBudget.Depth();
			const bool eligible = !g_uiState.presentationSkip && canOptimize();
#ifdef __EMSCRIPTEN__
			// A browser tick may have already spent its budget on normal
			// frames or stopped partway into a catch-up frame.
			if (eligible && (s_browserFrameScheduler.IsFrameDue()
				|| begin - workStart + g_runAheadBudget.PreviewNS() >= tickBudgetNS)) {
				g_runAheadBudget.Observe(tickBudgetNS, 0);
			} else
#endif
			if (!depth) {
				measureWork = eligible;
			} else if (ATSDLRunAhead(*g_pDisplay, eligible, depth)) {
				predictionNS = SDL_GetTicksNS() - begin;
				measureWork = true;
			}
		}
		if (g_startupGameHandoff == StartupGameHandoff::AwaitingFrame
			&& g_macLeakNewFrame && videoReady)
			g_startupGameHandoff = StartupGameHandoff::FrameReady;
		if (ATSDLGetActiveVideoOutput())
			g_macLeakNewFrame = true;
		if (g_macLeakNewFrame)
			ATMacLeakDebugOnEmulatedFrame();
		ATMacLeakDebugSetPaused(result == ATSimulator::kAdvanceResult_Stopped);

#ifdef ALTIRRA_NETPLAY_ENABLED
		// CRITICAL for lockstep determinism: advance the lockstep
		// frame counter ONLY when a full emulated frame completed
		// (GTIA produced output).
		//
		// ATSimulator::Advance runs up to g_ATSimScanlinesPerAdvance
		// (32) scanlines per call — so a full 262-line NTSC frame
		// takes ~9 Advance calls.  And Advance can return
		// kAdvanceResult_WaitingForFrame with ZERO work done when
		// GTIA::BeginFrame can't start (display-consumer busy).  If
		// we call OnFrameAdvanced per Advance call, peer A's extra
		// no-op due to a transient display block bumps its lockstep
		// counter but not its sim state, while peer B's counter bumps
		// WITH sim progress — both counters match, but sim states
		// diverge.  The input-hash check can't catch it (inputs are
		// still identical), so the desync detector stays silent while
		// the games drift apart on screen.
		//
		// Tying OnFrameAdvanced to hadFrame means one lockstep tick =
		// one emu frame on both peers, regardless of how Advance is
		// internally chunked or how many no-op WaitingForFrame calls
		// occurred.
#ifndef __EMSCRIPTEN__
		if (hadFrame) {
			ATNetplayGlue::OnFrameAdvanced();
		}
#endif
#endif

		bool didRender = false;
		if (hadFrame) {
#ifdef ALTIRRA_BRIDGE_ENABLED
			// Frame-gate hook for the bridge: decrements its counter
			// and re-pauses the simulator when the gate hits zero.
			// No-op if no FRAME command is currently active.
			ATBridge::OnFrameCompleted(g_sim);
#endif
			// Skipping presentation never skips an emulation or audio tick.
#ifndef __EMSCRIPTEN__
			const int delayMs = g_uiState.frameDelayMs && vsyncActive
				&& !g_uiState.presentationSkip && canOptimize()
				? g_uiState.frameDelayMs : 0;
#else
			constexpr int delayMs = 0;
#endif
			PresentTiming timing;
			if (!skipPresent)
				RenderAndPresent(delayMs || measureWork ? &timing : nullptr);
			if (measureWork && workStart && timing.start > workStart)
				g_runAheadBudget.Observe(timing.start - workStart, predictionNS);
#ifndef __EMSCRIPTEN__
			workStart = 0;
#endif
			didRender = true;

			// Sync pacer rate and audio rate with current speed settings.
			// Cheap — just reads a few values and updates if changed.
			UpdatePacerRate();

			// In turbo/headless mode, skip frame pacing to run as fast as
			// possible. The simulator still advances with normal internal
			// PAL/NTSC timing; only the wall-clock sleep is removed.
#ifndef __EMSCRIPTEN__
			if (cooperativeSlowPacing) {
				const uint64_t now = SDL_GetPerformanceCounter();
				const uint64_t period = (uint64_t)(slowPeriod * g_pacer.perfFreq);
				if (now > nextSlowFrame + period) nextSlowFrame = now;
				nextSlowFrame += period;
				g_pacer.ComputeClockRecovery();
			} else if (!turbo && !framePacingDisabled) {
				g_pacer.WaitForNextFrame();
				// Wait only for the remaining part of the post-vblank
				// delay, then sample fresh input at the next HandleEvents.
				static ATFrameDelay delay;
				const Uint64 ns = delay.AfterPresent(delayMs,
					(Uint64)(g_pacer.targetSecsPerFrame * 1e9),
					timing.start, timing.end);
				if (ns) {
					const Uint64 now = SDL_GetTicksNS();
					if (now < timing.end + ns)
						SDL_DelayPrecise(timing.end + ns - now);
				}
			}
#endif
		} else if (result == ATSimulator::kAdvanceResult_WaitingForFrame) {
			// GTIA is blocked but we had no frame to show.
			// Present anyway to keep UI responsive.
			RenderAndPresent();
			didRender = true;
#ifndef __EMSCRIPTEN__
			if (!turbo && !framePacingDisabled && !cooperativeSlowPacing)
				g_pacer.WaitForNextFrame();
#endif
		} else if (result == ATSimulator::kAdvanceResult_Stopped) {
			// Paused/stopped — render for UI, sleep to avoid busy-wait.
			// Parity with Windows main.cpp:3268 which drains pending
			// deferred simulator events on every idle pass while not
			// running. Normally a no-op because nothing produces deferred
			// events while Advance() isn't running, but any path that
			// enqueues one from a UI command handler during pause would
			// otherwise stall until the next Advance().
			g_sim.FlushDeferredEvents();
			RenderIdleUI(uiTickStarted);
			didRender = true;
		}

#ifdef __EMSCRIPTEN__
		// Paced-skip slots (the accumulator wasn't ready yet) leave
		// didRender == false because none of the three cases above
		// hit.  On native the outer while loop would just spin back
		// into Advance() — on WASM we only get one tick per rAF, so
		// we must still present something, otherwise dialogs, file
		// manager animation, touch controls, and the emulator HUD
		// all freeze during the "gap" rAFs.
		// Avoid redrawing identical gameplay on high-refresh screens
		// when reducing display work. Menus and overlays still update.
		if (!didRender && !(g_uiState.presentationSkip && canOptimize()))
			RenderAndPresent();
#endif
		(void)didRender;
		// kAdvanceResult_Running with no frame: loop immediately.
	};

	ATMacMenuBarSetTrackingCallback([tickBody] {
		tickBody();
		return g_running;
	});

#ifdef __EMSCRIPTEN__
	// WASM: hand the tick over to the browser's requestAnimationFrame
	// scheduler.  emscripten_set_main_loop_arg stashes the lambda
	// state pointer in a stable runtime slot, so `tickBody` is safe to
	// capture even though main() will formally return when the first
	// rAF dispatch schedules the next tick.  simulate_infinite_loop=1
	// throws an unwind exception that prevents the native shutdown
	// code below from executing — the browser owns the process until
	// the tab closes.
	static auto s_wasmTickFn = tickBody;
	emscripten_set_main_loop_arg(
		[](void* arg) {
			auto& fn = *static_cast<decltype(&s_wasmTickFn)>(arg);
			if (!g_running) {
				emscripten_cancel_main_loop();
				// File → Exit on WASM has nowhere useful to go — the
				// canvas would freeze with the last frame and the user
				// would be stranded on a dead page.  Navigate back to
				// the curated software library (lobby's welcome page) so
				// "Exit" feels like "back to where I came from".  The
				// path /AltirraSDL/ resolves on both the production
				// deploy (Caddy) and local-test.sh; outside the lobby
				// tree the host root still gives a useful landing.
				// Crashes follow a different path (window.onerror →
				// showLogOnError) so this navigation only fires for an
				// explicit user-confirmed exit, never on abort.
				EM_ASM({
					try { window.location.assign('/AltirraSDL/'); }
					catch (e) { window.location.href = '/AltirraSDL/'; }
				});
				return;
			}
			fn();
		},
		&s_wasmTickFn,
		0,    // fps=0 → sync to browser rAF (typically 60 Hz)
		1     // simulate_infinite_loop=1 → throw out of main
	);
#else
	while (g_running) {
		tickBody();
	}
#endif

#ifdef ALTIRRA_MCP_ENABLED
	// Stop the MCP listener, fail waiting calls and release its input
	// slot before the bridge core and the simulator go away.
	ATMCPServer::Shutdown(g_sim);
#endif

#ifdef ALTIRRA_BRIDGE_ENABLED
	// Drop any bridge client, release injected input, free the
	// joystick PIA input slot, and remove the token file before the
	// simulator goes away. Idempotent — safe even if --bridge wasn't
	// passed or Init() failed.
	ATBridge::Shutdown(g_sim);
#endif

	ATMobileUI_DiscardStartupPreparation(true);
	ATMobileUI_SettleStartupRestore(true);
	g_sim.GetGTIA().SetVideoOutput(nullptr);

	// Release mouse capture before shutdown
	ATUIReleaseMouse();

	// Save window placement before shutdown
	ATSaveWindowPlacement(g_pWindow);

#ifdef ALTIRRA_NETPLAY_ENABLED
	// Release session-owned input and pause state before restoring the
	// original game, then persist the user's profile and media.
	ATNetplayGlue::DisconnectActive();
#endif

	// Save settings before shutdown (must happen before joystick manager
	// is destroyed — ATSettingsExchangeInput reads joystick transforms
	// via g_sim.GetJoystickManager()).  ATPersistAllForSuspend wraps the
	// four-step save (ATSaveSettings → game library cache →
	// VDSaveFilespecSystemData → ATRegistryFlushToDisk) in per-step
	// try/catch, so a failure in one step does not skip the others.
	// Using the same helper as the TERMINATING path keeps clean exit
	// and forced-shutdown behaviour in lockstep.
	ATUIShutdownFileDialogs();
	ATUICancelPendingMediaLoads();
	ATDisplayAdvisor::Cancel();
	ATPersistAllForSuspend();

	// Detach and destroy joystick manager before simulator shutdown
	// (must be after ATSaveSettings which reads joystick transforms)
	ATUIShutdownGuidedJoystickSetup();
	ATInputCapture::Shutdown();
	if (g_pJoystickMgr) {
		g_sim.SetJoystickManager(nullptr);
		g_pJoystickMgr->Shutdown();
		delete g_pJoystickMgr;
		g_pJoystickMgr = nullptr;
	}

	// Shut down compatibility database (matches Windows main.cpp:4059)
	{
		extern void ATCompatShutdown();
		ATCompatShutdown();
	}

	// Shut down emulation error handler before debugger (must unsubscribe
	// from OnDebuggerOpen before debugger is destroyed).
	ATShutdownEmuErrorHandlerSDL3();

	// Shut down debugger before simulator (matches Windows cleanup order)
	extern void ATShutdownDebugger();
	ATShutdownDebugger();
	ATUIDebuggerShutdown();

	// Stop the managed peer while its SIO device and socket worker still
	// exist. The UI shutdown hook is idempotent for later UI teardown.
	ATUIShutdownFujiNet();

	// Shut down network sockets before simulator shutdown
	extern void ATSocketPreShutdown();
	ATSocketPreShutdown();

	// Release keyboard, fire buttons and paddle lines before simulator teardown.
	ATUIVirtualKeyboard_ReleaseAll(g_sim);
	ATTouchControls_Shutdown();
	ATInputSDL3_Shutdown();
	ATSDLVideoOutputShutdown();
	g_sim.Shutdown();

	// Final socket cleanup after simulator is gone
	extern void ATSocketShutdown();
	ATSocketShutdown();

	ATUIShutdownProgressSDL3();

#ifdef ALTIRRA_NETPLAY_ENABLED
	// Best-effort: send a clean Bye to the peer and free the
	// coordinator.  Safe to call with no active session.
	ATNetplayGlue::Shutdown();
#endif

	ATNightlyShutdown();
	GameBrowser_Shutdown();
	ATTestModeShutdown();
	ATMacMenuBarShutdown();
	ATSDLAccessibilityShutdown();
	ATUIShutdown();
	ATUIStateSettingsShutdown();
	ATUIRamCartSettingsShutdown();

	delete g_pDisplay;
	delete g_pBackend;  // destroys backend-owned textures, shaders, or GL context
	g_pBackend = nullptr;
	if (g_pRenderer) {
		SDL_DestroyRenderer(g_pRenderer);
		g_pRenderer = nullptr;
	}
	SDL_DestroyWindow(g_pWindow);
	g_pWindow = nullptr;  // avoid dangling pointer if anything below throws
	SDL_Quit();
	return 0;

	} catch (const MyError &e) {
		ATReportFatal(phase, e.c_str());
		return 1;
	} catch (const std::exception &e) {
		ATReportFatal(phase, e.what());
		return 1;
	} catch (...) {
		ATReportFatal(phase, "unknown exception");
		return 1;
	}
}
