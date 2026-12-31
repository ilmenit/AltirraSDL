//	AltirraSDL - Mobile UI (hamburger menu, settings, file browser)
//	Streamlined touch-first UI for Android phones and tablets.

#pragma once

#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <functional>
#include <string>
#include "touch_layout.h"

struct ATUIState;
class ATSimulator;
struct SDL_Window;

enum class ATMobileUIScreen {
	None,            // Normal emulation (controls visible)
	HamburgerMenu,   // Slide-in menu panel
	FileBrowser,     // Full-screen file browser
	Settings,        // Full-screen settings panel
	FirstRunWizard,  // First-boot firmware setup
	About,           // Full-screen About panel
	DiskManager,     // Full-screen Disk Drive manager
	GameBrowser,     // Full-screen Game Library browser
	GameDetails,     // Full-screen per-game details sheet
	SetupWizard      // Full-screen First Time Setup wizard (gaming-mode renderer)
};

struct ATMobileUIState {
	ATMobileUIScreen currentScreen = ATMobileUIScreen::None;

	bool IsPauseMenuScreen() const {
		return currentScreen == ATMobileUIScreen::HamburgerMenu
			|| currentScreen == ATMobileUIScreen::Settings;
	}

	// Touch layout
	ATTouchLayout layout;
	ATTouchLayoutConfig layoutConfig;

	// File browser state
	VDStringW currentDir;
	int selectedFileIdx = -1;

	// Settings modified flag
	bool settingsDirty = false;

	// Audio muted state (independent of emulator volume)
	bool audioMuted = false;

	// Whether a game is loaded (affects idle screen)
	bool gameLoaded = false;

	// WASM hosts may override this for the page lifetime only.
	bool escapeOpensMenu = true;

	// Top bar auto-hide timer (seconds of inactivity)
	float topBarTimer = 0.0f;
	bool topBarVisible = true;
	bool topBarEnabled = true;
	float touchOverlayIdleSeconds = 0.0f;
	bool autoHideTouchOverlay = true;

	// Automatic checkpoints and cold startup are independent preferences.
	bool autoSaveOnSuspend = true;
	bool autoSaveOnGameSwitch = true;
	enum class GameLaunch { Ask, Fresh, Continue };
	GameLaunch gameLaunch = GameLaunch::Ask;
	bool saveStateOnExit = false;
	bool autoRestoreOnStart = false;
	// This start restores an activity that Android closed in the background.
	// Not a preference: reopen the game whatever autoRestoreOnStart says.
	bool recoverSession = false;

	// --- Visual effects (CRT look) ---
	// Scanlines work in SDL_GPU, OpenGL, and SDL_Renderer. Bloom and
	// distortion require a GPU-effects backend (SDL_GPU or OpenGL) and are
	// silently no-op on the SDL_Renderer fallback. The toggles stay
	// exposed regardless so the user can enable them ahead of a
	// future GL build without losing their preference.
	bool fxScanlines = false;
	bool fxBloom     = false;
	bool fxDistortion = false;
	bool fxApertureGrille = false;
	bool fxVignette = true;

	// --- Performance preset ---
	// 0 = Efficient, 1 = Balanced (default), 2 = Quality, 3 = Custom.
	// Changing the preset drives the three fx* toggles + filter mode;
	// manually flipping one of those fields switches the preset to
	// Custom so the user can see they've left the bundle.
	int performancePreset = 1;
	enum class Scrolling { Auto, BatterySaving, Smooth };
	Scrolling scrolling = Scrolling::Auto;

	bool UsesBatterySavingScroll() const {
		return scrolling == Scrolling::BatterySaving
			|| (scrolling == Scrolling::Auto && performancePreset == 0);
	}

	// --- Interface scale ---
	// 0 = Small (0.75×), 1 = Standard (1.0×), 2 = Large (1.25×).
	// Multiplies the DPI-based content scale so the user can shrink
	// UI chrome on devices where headers and shortcut bars eat too
	// much screen in landscape, or enlarge it for accessibility.
	int interfaceScale = 1;

	// --- On-screen touch controls ---
	// When false the joystick, fire buttons, and console keys drawn by
	// ATTouchControls_Render are hidden.  The hamburger icon has its
	// own toggle (showHamburgerMenu) so a user watching a demo can
	// leave only the menu button visible.
	// Default true on Android (primary input), false on desktop
	// (keyboard/mouse/gamepad are the primary input).
#ifdef __ANDROID__
	bool showTouchControls = true;
#else
	bool showTouchControls = false;
#endif

	// Gaming Mode can keep the touch stick and fire controls alongside
	// the virtual keyboard. Desktop keyboard placement is independent.
	bool joystickWithKeyboard = false;
	bool UseJoystickWithKeyboard() const {
		return showTouchControls && joystickWithKeyboard;
	}

	// --- On-screen hamburger menu button ---
	// Independent of showTouchControls so the user can hide the joystick
	// / fire / console controls while keeping the menu icon visible
	// (e.g. demoscene viewing).  Default: visible.
	bool showHamburgerMenu = true;

	// --- Full-screen immersive mode (mobile) ---
	// When true, the OS status bar and navigation bar are hidden so the
	// emulator canvas occupies the entire physical screen — same UX as
	// a video player going fullscreen.  Swiping from the top or bottom
	// edge transiently reveals them; they auto-hide on idle.
	// Implemented via JNI to AltirraActivity.setImmersiveMode() — no-op
	// on non-Android builds (where windowed mode is already handled by
	// the platform).
	bool fullScreenImmersive = false;
};

struct ATMobileTouchOverlayVisibility {
	bool gameplay = false;
	bool console = false;
	bool menu = false;
};

ATMobileTouchOverlayVisibility ATMobileUI_GetTouchOverlayVisibility(
	const ATUIState &uiState, const ATMobileUIState &mobileState);

// Initialize mobile UI (call once at startup, after ImGui init)
void ATMobileUI_Init();

// Load/save mobile-only settings (control size, opacity, haptic)
// from the persistent registry under the "Mobile" key.
void ATMobileUI_LoadConfig(ATMobileUIState &mobileState);
void ATMobileUI_SaveConfig(const ATMobileUIState &mobileState);

// Push the user's visual-effects toggles (scanlines / bloom /
// distortion) into the GTIA.  Safe on every backend — effects
// that the backend doesn't support are silently no-op.  Call on
// startup after settings load, and whenever a toggle changes.
void ATMobileUI_ApplyVisualEffects(const ATMobileUIState &mobileState);

// Apply a performance preset — updates the fx* toggles and filter
// mode according to the selected preset (Efficient / Balanced /
// Quality).  Called on preset change and at startup after
// LoadConfig.  Preset = 3 (Custom) is a no-op.
void ATMobileUI_ApplyPerformancePreset(ATMobileUIState &mobileState);
// Accepted graphics edits must survive a later Gaming Mode startup.
// The caller persists the profile and flushes this registry edit together.
void ATMobileUI_MarkGraphicsCustom(ATMobileUIState &mobileState);

// Force the mobile file browser to re-enumerate its current
// directory on the next render pass.  Called from the SDL3 event
// loop when the app returns from background (user may have
// granted storage access in the Settings app while we were gone).
void ATMobileUI_InvalidateFileBrowser();

// Auto save-state hooks — called from the SDL3 event loop in
// response to Android lifecycle events.  Safe no-ops if the feature
// is disabled in the user's settings, or if no game is loaded.
//
// SaveSuspendState: atomically replaces the per-game checkpoint and records
//   its identity under the machine-global Mobile key. Called from
//   SDL_EVENT_WILL_ENTER_BACKGROUND and SDL_EVENT_TERMINATING.
// RestoreSuspendState: at startup, loads the last recorded checkpoint
//   and restores the emulator and explicit pause state. Returns true
//   if a state was restored.  The file is kept so a subsequent
//   crash can still recover.  A game whose automatic restore crashed is
//   not opened automatically on the next start.
bool ATMobileUI_SaveSuspendState(class ATSimulator &sim,
	const ATMobileUIState &mobileState, std::string *error = nullptr);
// Save the outgoing game without changing which game is selected at startup.
bool ATMobileUI_SaveSwitchCheckpoint(class ATSimulator &sim,
	const ATMobileUIState &mobileState, std::string &error);
bool ATMobileUI_RestoreSuspendState(class ATSimulator &sim,
	ATMobileUIState &mobileState, bool force = false);
void ATMobileUI_PrepareStartupCheckpoint(const ATMobileUIState &mobileState, bool force);
void ATMobileUI_DiscardStartupPreparation(bool wait);
bool ATMobileUI_ClearSuspendState();
// Accept an automatic restore after it has run for a few seconds, or now.
void ATMobileUI_SettleStartupRestore(bool now);
// Record whether a game is open when the app enters the background, so that
// recovery does not open an older game over the library.
void ATMobileUI_NoteBackgroundSession(const ATMobileUIState &mobileState);
bool ATMobileUI_WasPlayingInBackground();
bool ATMobileUI_UpdateWasInstalled();
bool ATMobileUI_PrepareUpdateRecovery(class ATSimulator &sim,
	const ATMobileUIState &mobileState);
VDStringW ATMobileUI_GetSuspendStatePath();
VDStringW ATMobileUI_GetStartupGame();
struct ATMobileCheckpointInfo {
	VDStringW path;
	sint64 modifiedTime = 0; // Nanoseconds since the Unix epoch.
};
bool ATMobileUI_HasCheckpoint(const VDStringW &game,
	ATMobileCheckpointInfo *checkpoint = nullptr);
bool ATMobileUI_ContinueGame(class ATSimulator &sim, ATMobileUIState &mobileState,
	const VDStringW &game, bool startup, std::string &error);

// Check if this is a first run (no firmware configured or wizard
// not yet completed).  True until ATMobileUI_FinishFirstRun is called.
bool ATMobileUI_IsFirstRun();

// Main render entry point — call from ATUIRenderFrame() when in Gaming Mode
void ATMobileUI_UpdateLayout(ATMobileUIState &mobileState, SDL_Window *window);
bool ATMobileUI_HasDialog();
// A full-screen dialog was drawn in the last frame. It may be over a running
// game, so touch, keyboard and gamepad input belong to it.
bool ATMobileUI_DialogScreenOwnsInput();
void ATMobileUI_Render(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window);

// Process SDL events for mobile UI. Returns true if consumed.
bool ATMobileUI_HandleEvent(const SDL_Event &ev, ATMobileUIState &mobileState);

// Open the hamburger menu (pauses emulation)
void ATMobileUI_OpenMenu(ATSimulator &sim, ATMobileUIState &mobileState);

// Navigate the global Gaming-Mode screen stack to the Game Library
// browser.  Exposed so external flows — netplay "Pick from Library",
// share-sheet handlers, etc. — can hand control to the browser
// without touching `g_mobileState` directly.  Does nothing if not in
// Gaming Mode.
void ATMobileUI_SwitchToGameBrowser();

// Close the hamburger menu (resumes emulation if not explicitly paused)
void ATMobileUI_CloseMenu(ATSimulator &sim, ATMobileUIState &mobileState);

// Open file browser
void ATMobileUI_OpenFileBrowser(ATMobileUIState &mobileState);

// Open settings
void ATMobileUI_OpenSettings(ATMobileUIState &mobileState);

// Open Settings directly on the Online Play preferences page with
// Back wired to return to the Online Play hub overlay.  Called by
// the Online Play hub's "Preferences" shortcut so the gaming-mode
// config tree stays the single place for every settings category.
void ATMobileUI_OpenOnlinePlaySettings();

// Public entry points to the mobile-style info and confirm sheet.
// Any non-mobile code path that would normally open a desktop modal
// can call these to get the full-screen mobile card renderer
// instead.  Safe to call from ui_main.cpp when ATUIIsGamingMode().
void ATMobileUI_ShowInfoModal(const char *title, const char *body);
void ATMobileUI_ShowConfirmDialog(const char *title, const char *body,
	std::function<void()> onConfirm);
void ATMobileUI_ShowExitEmulatorConfirm(ATSimulator &sim,
	ATUIState &uiState, ATMobileUIState &mobileState);
