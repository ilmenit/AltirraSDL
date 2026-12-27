//	AltirraSDL - Virtual touch controls for Android
//	Handles multi-touch finger tracking, joystick/dpad computation,
//	button hit testing, and ImGui overlay rendering.
//	Routes gameplay through ATInputManager and dispatches the top bar
//	to the computer's console switches or the 5200 controller keypad.

#include <stdafx.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <imgui.h>
#include <SDL3/SDL.h>
#include "touch_controls.h"
#include "joy2b.h"
#include "inputmanager.h"
#include "inputdefs.h"
#include "gtia.h"
#include "simulator.h"
#include "android_platform.h"
#include "netplay/netplay_glue.h"
#include "netplay/netplay_input.h"
#include "ui_fonts.h"
#include "ui_virtual_keyboard.h"
#include "ui/emotes/emote_picker.h"
#include "ui/emotes/emote_netplay.h"

extern ATSimulator g_sim;

// Warp/fast-forward toggle — same entry point as the F1 key binding
// in input_sdl3.cpp and the "System.PulseWarpOn/Off" command handlers.
// Forward-declared here to avoid pulling in the Windows-side
// uiaccessors.h which carries unrelated HWND types.
extern void ATUISetTurboPulse(bool v);

static bool s_hapticEnabled = true;

void ATTouchControls_SetHapticEnabled(bool enabled) {
	s_hapticEnabled = enabled;
}

// Fire a short Android vibration pulse if haptic is enabled.  No-op
// on desktop (ATAndroid_Vibrate is a stub).
static void HapticPulse(int ms) {
	if (!s_hapticEnabled) return;
	ATAndroid_Vibrate(ms);
}

static bool Is5200() {
	return g_sim.GetHardwareMode() == kATHardwareMode_5200;
}

// -------------------------------------------------------------------------
// State
// -------------------------------------------------------------------------

static ATInputManager *s_pInputManager = nullptr;
static ATGTIAEmulator *s_pGTIA = nullptr;

// Joystick finger tracking
static SDL_FingerID s_joyFinger = 0;
static bool s_joyActive = false;
static float s_joyBaseX = 0, s_joyBaseY = 0;  // Touch-down position (pixels)
static float s_joyCurX = 0, s_joyCurY = 0;    // Current position (pixels)
static uint8 s_joyDirMask = 0;                // Active directions (bit 0=L,1=R,2=U,3=D)
static int s_touchX = 0, s_touchY = 0;
static bool s_touch5200Active = false;
static uint8 s_effectiveJoyDirMask = 0;
static bool s_effectiveJoyUses5200Codes = false;

// External joystick state (embedder hook: JS tilt/gamepad).  Tracked
// separately from the touch stick, then combined before events are sent.
static uint8 s_extJoyDirMask = 0;
static bool s_extTrigHeld = false;

// Track contacts separately so sliding onto a held button, then lifting
// either finger, leaves the other finger's press intact.
struct FireContact {
	SDL_FingerID id;
	bool active;
	int button; // 0 when dragged outside the fire zone
};
static FireContact s_fireContacts[3]{};
static int s_computerFireButtons = 1;
static bool s_fireHeld[4]{};
static bool s_effective5200FireB = false;
static bool s_effectiveFireAHeld = false;

// Auto-fire (embedder hook — see touch_controls.h).  When enabled, a
// held fire A — the touch fire button or the external trigger from
// ATTouchControls_SetExternalJoystick — is chopped into ~10 Hz down/up
// pulses instead of a continuous hold.  The pulse timer is advanced
// once per main-loop tick from ATTouchControls_Tick; the phase itself
// lives in UpdateEffectiveJoystick so touch events, the external trigger,
// and the timer all share one edge-forwarding code path.
static bool s_autoFireEnabled = false;
static bool s_autoFirePulsing = false;    // A held fire A is currently being pulsed
static bool s_autoFirePhaseDown = false;  // Current phase of the pulse square wave
static Uint64 s_autoFireNextFlip = 0;     // SDL_GetTicks() time of the next phase flip

// Half-period of the auto-fire square wave: 50 ms down + 50 ms up
// = 10 Hz, comfortably above the ~6 Hz a human sustains by tapping
// but slow enough that every pulse spans several frames at 50/60 Hz.
static const Uint64 kAutoFireHalfPeriodMs = 50;

// Keep each position's label and input together. The same row geometry
// represents the computer's console switches or the 5200's keypad keys.
struct TouchConsoleButton {
	ATTouchRect ATTouchLayout::* mpRect;
	const char *mpComputerLabel;
	const char *mp5200Label;
	uint8 mConsoleSwitch;
	uint32 m5200Trigger;
};

static constexpr TouchConsoleButton kConsoleButtons[] {
	{ &ATTouchLayout::btnStart, "START", "START",
		0x01, kATInputTrigger_5200_Start },
	{ &ATTouchLayout::btnSelect, "SELECT", "PAUSE",
		0x02, kATInputTrigger_5200_Pause },
	{ &ATTouchLayout::btnOption, "OPTION", "RESET",
		0x04, kATInputTrigger_5200_Reset },
	{ &ATTouchLayout::btnWarp, ">>", ">>", 0, 0 }
};

static const TouchConsoleButton *s_consoleButton = nullptr;
static SDL_FingerID s_consoleFinger = 0;
static bool s_consoleButtonUses5200 = false;

// Console-key row visibility (embedder hook — see touch_controls.h).
// When false the console and fast-forward buttons are neither drawn nor
// hit-tested. The hamburger menu button is unaffected.  Default on so
// nothing changes unless an embedder asks.
static bool s_consoleKeysVisible = true;

// Menu button tap detection — not static, accessed by ui_mobile.cpp.
// Set when the user has completed a press-and-release on btnMenu so the
// menu opens on FINGER_UP (matching every other button on screen) and
// the release event itself can never fall through onto an ImGui widget.
bool s_menuTapped = false;
static SDL_FingerID s_menuFinger = 0;
static bool s_menuFingerActive = false;

// Mouse-click tracking for the hamburger icon — lets desktop users
// without a touchscreen open the menu by clicking the icon.  Separate
// from the finger tracking so a mouse click and a stray touch can't
// interfere with each other.  Only the hamburger has a mouse binding;
// the gameplay controls (joystick / fire / console) remain touch-only.
static bool s_menuMouseActive = false;

// -------------------------------------------------------------------------
// Direction conversion
// -------------------------------------------------------------------------

// Convert joystick displacement to 4-bit direction mask.
// bit 0 = left, bit 1 = right, bit 2 = up, bit 3 = down
static uint8 ComputeDirectionMask(float dx, float dy, float deadZone) {
	float len = sqrtf(dx * dx + dy * dy);
	if (len < deadZone)
		return 0;

	// Normalize
	float nx = dx / len;
	float ny = dy / len;

	uint8 mask = 0;

	// Use 45-degree sectors for 8-way input
	// tan(22.5) ~= 0.4142
	static const float kThreshold = 0.4142f;

	if (nx < -kThreshold) mask |= 0x01;  // left
	if (nx >  kThreshold) mask |= 0x02;  // right
	if (ny < -kThreshold) mask |= 0x04;  // up
	if (ny >  kThreshold) mask |= 0x08;  // down

	return mask;
}

// Apply direction mask change to ATInputManager
static void ApplyDirectionMask(uint8 newMask, uint8 oldMask, bool is5200) {
	if (!s_pInputManager)
		return;

	// Use stick-direction codes for computer mode, matching the generic
	// Gamepad -> Joystick map.  The stock 5200 game-controller map binds
	// the digital pad as POV directions instead, so use those in 5200 mode.
	struct DirEntry {
		uint8 bit;
		uint32 stickCode;
		uint32 povCode;
	};

	static const DirEntry kDirs[] = {
		{ 0x01, kATInputCode_JoyStick1Left,  kATInputCode_JoyPOVLeft  },
		{ 0x02, kATInputCode_JoyStick1Right, kATInputCode_JoyPOVRight },
		{ 0x04, kATInputCode_JoyStick1Up,    kATInputCode_JoyPOVUp    },
		{ 0x08, kATInputCode_JoyStick1Down,  kATInputCode_JoyPOVDown  },
	};
	for (const auto &d : kDirs) {
		const uint32 code = is5200 ? d.povCode : d.stickCode;
		if ((newMask ^ oldMask) & d.bit)
			s_pInputManager->OnVirtualButtonChanged(code, (newMask & d.bit) != 0);
	}
}

// Scale the travel outside the radial dead zone to Altirra's ±1.0
// fixed-point axis range. D-pad wedges snap each axis to full travel.
static void SetTouchAxes(float dx, float dy, const ATTouchLayout& layout,
	bool isDPad)
{
	constexpr int full = 65536;
	if (isDPad) {
		s_touchX = (s_joyDirMask & 1) ? -full : (s_joyDirMask & 2) ? full : 0;
		s_touchY = (s_joyDirMask & 4) ? -full : (s_joyDirMask & 8) ? full : 0;
		return;
	}

	const float length = sqrtf(dx * dx + dy * dy);
	const float range = layout.joyMaxRadius - layout.joyDeadZone;
	if (length <= layout.joyDeadZone || range <= 0) {
		s_touchX = s_touchY = 0;
		return;
	}

	const float scale = full * std::min(1.0f,
		(length - layout.joyDeadZone) / range) / length;
	s_touchX = (int)lroundf(dx * scale);
	s_touchY = (int)lroundf(dy * scale);
}

static void UpdateEffectiveJoystick(bool touchMoved = false) {
	const bool is5200 = Is5200();
	// The stock 5200 POV bindings are relative. Keep them for embedders,
	// but give the touchscreen its own absolute axes. Send neutral once
	// on release so idle overlay ticks never overwrite physical input.
	const uint8 newMask = (is5200 ? 0 : s_joyDirMask) | s_extJoyDirMask;
	const bool touch5200 = is5200 && s_joyActive;
	if (s_pInputManager && (touch5200 != s_touch5200Active
		|| (touch5200 && touchMoved))) {
		ATUISet5200Stick(*s_pInputManager, touch5200 ? s_touchX : 0,
			touch5200 ? s_touchY : 0);
	}
	s_touch5200Active = touch5200;
	const bool hardwareChanged = is5200 != s_effectiveJoyUses5200Codes;
	// A secondary contact must never cross between a POT line and
	// the 5200 trigger when changing machines.
	for (auto& contact : s_fireContacts) {
		if (contact.button > 1 && (hardwareChanged
			|| contact.button > ATTouchControls_GetFireButtonCount()))
			contact = {};
	}
	if (hardwareChanged) {
		// A hardware switch can happen while a finger or embedder direction
		// is held. Release the old code family before pressing the new one.
		ApplyDirectionMask(0, s_effectiveJoyDirMask,
			s_effectiveJoyUses5200Codes);
		ApplyDirectionMask(newMask, 0, is5200);
		s_effectiveJoyDirMask = newMask;
		s_effectiveJoyUses5200Codes = is5200;
	} else if (newMask != s_effectiveJoyDirMask) {
		ApplyDirectionMask(newMask, s_effectiveJoyDirMask, is5200);
		s_effectiveJoyDirMask = newMask;
	}

	for (bool& held : s_fireHeld)
		held = false;
	for (const auto& contact : s_fireContacts) {
		if (contact.active && contact.button)
			s_fireHeld[contact.button] = true;
	}

	const bool fireB = is5200 && s_fireHeld[2];
	if (fireB != s_effective5200FireB) {
		if (s_pInputManager)
			s_pInputManager->OnVirtualButtonChanged(kATInputCode_JoyButton0 + 1, fireB);
		s_effective5200FireB = fireB;
	}
	ATTouchJoy2B_Update(is5200 ? 1 : s_computerFireButtons,
		s_fireHeld[2], s_fireHeld[3]);

	const bool fireHeld = s_fireHeld[1] || s_extTrigHeld;
	bool fireA = fireHeld;
	if (hardwareChanged && s_effectiveFireAHeld) {
		// RebuildMappings() creates a new controller but intentionally does
		// not replay already-held input codes. Cycle fire so the new mapping
		// receives the held state too.
		if (s_pInputManager)
			s_pInputManager->OnVirtualButtonChanged(kATInputCode_JoyButton0, false);
		s_effectiveFireAHeld = false;
	}

	if (s_autoFireEnabled && fireHeld) {
		// Auto-fire: replace the continuous hold with a square wave.
		// Start (or restart) in the DOWN phase so the first shot is
		// instant, then flip every half-period.  Releasing takes the
		// `else` branch below, so a release always ends with the
		// button up regardless of phase; disabling auto-fire mid-hold
		// falls through with fireA = fireHeld = true, restoring the
		// normal continuous hold.
		const Uint64 now = SDL_GetTicks();
		if (!s_autoFirePulsing) {
			s_autoFirePulsing = true;
			s_autoFirePhaseDown = true;
			s_autoFireNextFlip = now + kAutoFireHalfPeriodMs;
		} else if (now >= s_autoFireNextFlip) {
			s_autoFirePhaseDown = !s_autoFirePhaseDown;
			s_autoFireNextFlip = now + kAutoFireHalfPeriodMs;
		}
		fireA = s_autoFirePhaseDown;
	} else {
		s_autoFirePulsing = false;
	}

	if (fireA != s_effectiveFireAHeld) {
		if (s_pInputManager)
			s_pInputManager->OnVirtualButtonChanged(kATInputCode_JoyButton0, fireA);
		s_effectiveFireAHeld = fireA;
	}
}

// Embedder hook — see touch_controls.h.
void ATTouchControls_SetExternalJoystick(uint8 dirMask, bool trigger) {
	dirMask &= 0x0F;
	if (dirMask == s_extJoyDirMask && trigger == s_extTrigHeld)
		return;

	s_extJoyDirMask = dirMask;
	s_extTrigHeld = trigger;
	UpdateEffectiveJoystick();
}

// -------------------------------------------------------------------------
// Console switch helpers
// -------------------------------------------------------------------------

static void SetConsoleButton(bool down) {
	if (!s_consoleButton->mConsoleSwitch) {
		ATUISetTurboPulse(down);
	} else if (s_consoleButtonUses5200) {
		ATUISet5200Key(g_sim, s_consoleButton->m5200Trigger, down, true);
	} else {
		ATNetplayInput::RouteConsoleSwitch(s_pGTIA,
			s_consoleButton->mConsoleSwitch, down);
	}
}

static void ReleaseConsoleButton() {
	if (s_consoleButton) {
		SetConsoleButton(false);
		s_consoleButton = nullptr;
	}
}

// -------------------------------------------------------------------------
// Public API
// -------------------------------------------------------------------------

void ATTouchControls_Init(ATInputManager *inputMgr, ATGTIAEmulator *gtia) {
	s_pInputManager = inputMgr;
	s_pGTIA = gtia;
	ATTouchControls_ReleaseAll();
}

void ATTouchControls_Shutdown() {
	s_computerFireButtons = 1;
	ATTouchControls_ReleaseAll();
	s_pInputManager = nullptr;
	s_pGTIA = nullptr;
}

void ATTouchControls_ReleaseAll() {
	// Release joystick
	if (s_joyActive) {
		s_joyDirMask = 0;
		s_joyActive = false;
	}

	for (auto& contact : s_fireContacts)
		contact = {};

	ReleaseConsoleButton();

	// Release external (embedder) joystick + trigger
	if (s_extJoyDirMask)
		s_extJoyDirMask = 0;
	if (s_extTrigHeld)
		s_extTrigHeld = false;
	UpdateEffectiveJoystick();

	s_menuTapped = false;
	s_menuFingerActive = false;
	s_menuFinger = 0;
	s_menuMouseActive = false;
}

int ATTouchControls_GetFireButtonCount() {
	return Is5200() ? 2 : s_computerFireButtons;
}

void ATTouchControls_Tick(int fireButtons) {
	const bool is5200 = Is5200();
	if (s_consoleButton && s_consoleButton->mConsoleSwitch
		&& s_consoleButtonUses5200 != is5200)
		ReleaseConsoleButton();
	s_computerFireButtons = ATNetplayInput::IsActive() ? 1 : fireButtons;

	// Also detects hardware-mode changes while a direction or fire button
	// is held, independently of touch movement and autofire.
	UpdateEffectiveJoystick();
}

// Embedder hook — see touch_controls.h.  Hiding mid-press releases any
// held console switch so a key can't stay latched while invisible.
void ATTouchControls_SetConsoleKeysVisible(bool visible) {
	if (s_consoleKeysVisible == visible)
		return;
	s_consoleKeysVisible = visible;

	if (!visible)
		ReleaseConsoleButton();
}

bool ATTouchControls_GetConsoleKeysVisible() {
	return s_consoleKeysVisible;
}

// Embedder hook — see touch_controls.h.  Toggling mid-hold re-runs the
// effective-state update immediately: enabling starts pulsing from a
// fresh DOWN phase, disabling restores the normal continuous hold
// without dropping the press.
void ATTouchControls_SetAutoFire(bool enabled) {
	if (s_autoFireEnabled == enabled)
		return;
	s_autoFireEnabled = enabled;
	UpdateEffectiveJoystick();
}

bool ATTouchControls_GetAutoFire() {
	return s_autoFireEnabled;
}

bool ATTouchControls_IsActive() {
	for (const auto& contact : s_fireContacts) {
		if (contact.active)
			return true;
	}
	return s_joyActive || ATTouchControls_IsTopBarActive();
}

bool ATTouchControls_IsTopBarActive() {
	return s_consoleButton || s_menuFingerActive || s_menuMouseActive;
}

// -------------------------------------------------------------------------
// Event handling
// -------------------------------------------------------------------------

// Compute the fixed anchor point for D-Pad styles.  Matches the
// inactive Analog hint position so users' thumb memory carries over.
static void GetDPadAnchor(const ATTouchLayout &layout,
	const ATTouchLayoutConfig &config, float &ax, float &ay)
{
	ATTouchRect joyPx = ATTouchLayout_ToPixels(layout.joystickZone, layout.screenW, layout.screenH);
	float cs = (config.contentScale < 1.0f) ? 1.0f : config.contentScale;
	float margin = 80.0f * cs;
	float r = layout.joyMaxRadius;
	ax = joyPx.x0 + margin;
	ay = joyPx.y1 - margin;
	if (ax < joyPx.x0 + r) ax = joyPx.x0 + r;
	if (ay > joyPx.y1 - r) ay = joyPx.y1 - r;
	if (ay < joyPx.y0 + r) ay = joyPx.y0 + r;
	if (layout.keyboardVisible && ax > joyPx.x1 - r)
		ax = joyPx.x1 - r;
}

// 4-way direction mask — picks a single dominant cardinal.  |dx|>|dy|
// ⇒ L/R, else U/D.  Sub-deadzone returns 0.
static uint8 ComputeDirectionMask4(float dx, float dy, float deadZone) {
	float len = sqrtf(dx * dx + dy * dy);
	if (len < deadZone)
		return 0;
	if (fabsf(dx) > fabsf(dy))
		return (dx < 0.0f) ? 0x01 : 0x02;
	else
		return (dy < 0.0f) ? 0x04 : 0x08;
}

static int FireButtonAt(const ATTouchLayout &layout, float px, float py) {
	if (layout.fireButtons >= 3 && layout.btnFireC.Contains(px, py))
		return 3;
	if (layout.fireButtons >= 2 && layout.btnFireB.Contains(px, py))
		return 2;
	// Keep the full right-thumb area as the primary fire target.
	if (layout.btnFireA.Contains(px, py)
		|| layout.fireZone.Contains(px / layout.screenW, py / layout.screenH))
		return 1;
	return 0;
}

bool ATTouchControls_IsGameplayZone(const ATTouchLayout &layout, float x, float y) {
	return layout.screenW > 0 && layout.screenH > 0
		&& (layout.joystickZone.Contains(x, y)
			|| FireButtonAt(layout, x * layout.screenW, y * layout.screenH));
}

// The keyboard takes over the top bar, including the emote button's
// location. Keep hit testing and rendering in sync.
static bool ShowEmoteButton(const ATTouchLayout& layout, bool showControls) {
	return showControls && !layout.keyboardVisible
		&& ATNetplayGlue::IsLockstepping() && ATEmoteNetplay::GetSendEnabled();
}

bool ATTouchControls_HandleEvent(const SDL_Event &ev, const ATTouchLayout &layout,
	const ATTouchLayoutConfig &config,
	bool showControls, bool showMenu)
{
	// When the emote picker is open it captures the whole screen as a
	// modal popup.  Don't let touch-controls claim taps on the
	// underlying joystick / fire / hamburger zones — those would trigger
	// sim input underneath the picker.  Returning false lets ImGui
	// consume the event normally so the picker's buttons receive taps.
	const bool fingerRelease = ev.type == SDL_EVENT_FINGER_UP
		|| ev.type == SDL_EVENT_FINGER_CANCELED;
	if (ATEmotePicker::IsOpen() && !fingerRelease)
		return false;

	// --- Mouse-click fallback for the hamburger icon ---
	// Only the menu button has a mouse binding.  Gameplay controls
	// stay touch-only — desktop users drive the game with keyboard /
	// gamepad.  Synthetic mouse events that SDL emits from a touch
	// (SDL_TOUCH_MOUSEID) are ignored so the finger path below is the
	// sole owner of touches.
	if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
		ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
	{
		if (ev.button.which == SDL_TOUCH_MOUSEID)
			return false;
		if (ev.button.button != SDL_BUTTON_LEFT)
			return false;
		if (!showMenu)
			return false;

		float mx = ev.button.x;
		float my = ev.button.y;

		if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
			if (layout.btnMenu.Contains(mx, my) && !s_menuMouseActive) {
				s_menuMouseActive = true;
				return true;
			}
			if (ShowEmoteButton(layout, showControls)
				&& layout.btnEmote.Contains(mx, my))
			{
				ATEmotePicker::Open();
				return true;
			}
			return false;
		}

		// MOUSE_BUTTON_UP
		if (s_menuMouseActive) {
			if (layout.btnMenu.Contains(mx, my))
				s_menuTapped = true;
			s_menuMouseActive = false;
			return true;
		}
		return false;
	}

	const ATTouchJoystickStyle style = config.joystickStyle;
	const bool isDPad = (style != ATTouchJoystickStyle::Analog);
	if (layout.screenW <= 0 || layout.screenH <= 0)
		return false;
	if (ev.type != SDL_EVENT_FINGER_DOWN &&
		ev.type != SDL_EVENT_FINGER_MOTION &&
		!fingerRelease)
		return false;

	// Convert normalized touch coords to pixels
	float px = ev.tfinger.x * layout.screenW;
	float py = ev.tfinger.y * layout.screenH;
	SDL_FingerID fid = ev.tfinger.fingerID;

	// Build pixel-space zone rects for hit testing
	ATTouchRect joyZonePx = ATTouchLayout_ToPixels(layout.joystickZone, layout.screenW, layout.screenH);
	ATTouchRect topBarPx = ATTouchLayout_ToPixels(layout.topBar, layout.screenW, layout.screenH);

	if (ev.type == SDL_EVENT_FINGER_DOWN) {
		// --- MENU BUTTON ---
		// Claim the finger now but defer the actual menu-open action
		// until FINGER_UP — that way the release event is delivered
		// through this same handler (game-owned finger swallow) and
		// can never reach ImGui.  Without the deferral, opening the
		// menu on DOWN means the same touch's eventual UP arrives at
		// ImGui as a click on whatever menu Button has scrolled
		// under the finger.
		if (showMenu && layout.btnMenu.Contains(px, py) && !s_menuFingerActive) {
			s_menuFinger = fid;
			s_menuFingerActive = true;
			HapticPulse(10);
			return true;
		}

		// --- EMOTE BUTTON ---
		// Only active during netplay lockstep with Send Emotes enabled
		// AND the touch chrome visible — same gate as the renderer
		// above, so a hidden button can never receive a phantom tap.
		if (ShowEmoteButton(layout, showControls)
			&& layout.btnEmote.Contains(px, py))
		{
			ATEmotePicker::Open();
			HapticPulse(10);
			return true;
		}

		if (!showControls)
			return false;

		// --- CONSOLE KEYS (top bar) ---
		if (s_consoleKeysVisible && topBarPx.Contains(px, py)
			&& !s_consoleButton) {
			for (const auto& button : kConsoleButtons) {
				if (!(layout.*button.mpRect).Contains(px, py))
					continue;

				s_consoleFinger = fid;
				s_consoleButton = &button;
				s_consoleButtonUses5200 = Is5200();
				SetConsoleButton(true);
				HapticPulse(10);
				return true;
			}
		}

		// --- JOYSTICK ZONE (left side) ---
		if (joyZonePx.Contains(px, py) && !s_joyActive) {
			s_joyFinger = fid;
			s_joyActive = true;
			if (isDPad) {
				// Fixed anchor at the inactive hint position so
				// the wedge layout never moves under the finger.
				float ax, ay;
				GetDPadAnchor(layout, config, ax, ay);
				s_joyBaseX = ax;
				s_joyBaseY = ay;
			} else {
				s_joyBaseX = px;
				s_joyBaseY = py;
			}
			s_joyCurX = px;
			s_joyCurY = py;

			uint8 newMask = 0;
			float dx = px - s_joyBaseX;
			float dy = py - s_joyBaseY;
			if (style == ATTouchJoystickStyle::DPad4)
				newMask = ComputeDirectionMask4(dx, dy, layout.joyDeadZone);
			else if (style == ATTouchJoystickStyle::DPad8)
				newMask = ComputeDirectionMask(dx, dy, layout.joyDeadZone);
			s_joyDirMask = newMask;
			SetTouchAxes(dx, dy, layout, isDPad);
			UpdateEffectiveJoystick(true);
			HapticPulse(5);
			return true;
		}

		// --- FIRE BUTTON ZONE (right side) ---
		if (const int button = FireButtonAt(layout, px, py)) {
			for (auto& contact : s_fireContacts) {
				if (contact.active)
					continue;

				contact = {fid, true, button};
				UpdateEffectiveJoystick();
				HapticPulse(15);
				return true;
			}
		}

		return false;
	}

	if (ev.type == SDL_EVENT_FINGER_MOTION) {
		// --- JOYSTICK MOTION ---
		if (s_joyActive && fid == s_joyFinger) {
			s_joyCurX = px;
			s_joyCurY = py;

			float dx = s_joyCurX - s_joyBaseX;
			float dy = s_joyCurY - s_joyBaseY;

			if (!isDPad) {
				// Analog: clamp to max radius and move knob with
				// the finger.
				float len = sqrtf(dx * dx + dy * dy);
				if (len > layout.joyMaxRadius) {
					dx = dx / len * layout.joyMaxRadius;
					dy = dy / len * layout.joyMaxRadius;
					s_joyCurX = s_joyBaseX + dx;
					s_joyCurY = s_joyBaseY + dy;
				}
			}

			uint8 newMask;
			if (style == ATTouchJoystickStyle::DPad4)
				newMask = ComputeDirectionMask4(dx, dy, layout.joyDeadZone);
			else
				newMask = ComputeDirectionMask(dx, dy, layout.joyDeadZone);

			const bool changed = newMask != s_joyDirMask;
			s_joyDirMask = newMask;
			SetTouchAxes(dx, dy, layout, isDPad);
			if (changed || Is5200())
				UpdateEffectiveJoystick(true);
			if (changed)
				HapticPulse(3);
			return true;
		}

		for (auto& contact : s_fireContacts) {
			if (contact.active && contact.id == fid) {
				contact.button = FireButtonAt(layout, px, py);
				UpdateEffectiveJoystick();
				return true;
			}
		}

		return false;
	}

	if (fingerRelease) {
		// --- JOYSTICK RELEASE ---
		if (s_joyActive && fid == s_joyFinger) {
			s_joyDirMask = 0;
			s_joyActive = false;
			UpdateEffectiveJoystick();
			return true;
		}

		for (auto& contact : s_fireContacts) {
			if (contact.active && contact.id == fid) {
				contact = {};
				UpdateEffectiveJoystick();
				return true;
			}
		}

		// --- MENU BUTTON RELEASE ---
		// Fire the menu open only if the finger ends inside the
		// hamburger rect (slop-cancel: drag-off behaves like a touch
		// cancel, just like every other button on the platform).
		if (s_menuFingerActive && fid == s_menuFinger) {
			if (ev.type == SDL_EVENT_FINGER_UP && !ATEmotePicker::IsOpen()
				&& layout.btnMenu.Contains(px, py))
				s_menuTapped = true;
			s_menuFingerActive = false;
			s_menuFinger = 0;
			return true;
		}

		// --- CONSOLE KEY RELEASE ---
		if (s_consoleButton && fid == s_consoleFinger) {
			ReleaseConsoleButton();
			return true;
		}

		return false;
	}

	return false;
}

// -------------------------------------------------------------------------
// Rendering
// -------------------------------------------------------------------------

// Draw a rounded-rect button with label
static void DrawControlLabel(ImDrawList *dl, ImVec2 center, float size,
	const char *label, ImU32 color)
{
	if (!*label || size <= 0.0f)
		return;

	// Foreground controls have no ImGui window of their own. Size
	// them from the touch layout, including on the first frame.
	ImFont *font = ATUIGetFontUI();
	const ImVec2 textSize = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
	dl->AddText(font, size,
		ImVec2(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f),
		color, label);
}

static void DrawButton(ImDrawList *dl, const ATTouchRect &r, const char *label,
	float labelSize, ImU32 color, ImU32 textColor, bool pressed)
{
	ImU32 fillColor = pressed
		? IM_COL32(
			(color >> IM_COL32_R_SHIFT & 0xFF),
			(color >> IM_COL32_G_SHIFT & 0xFF),
			(color >> IM_COL32_B_SHIFT & 0xFF),
			200)
		: color;

	float rounding = (r.x1 - r.x0) * 0.15f;
	dl->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), fillColor, rounding);
	dl->AddRect(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1),
		IM_COL32(255, 255, 255, 100), rounding, 0, 2.0f);

	DrawControlLabel(dl, ImVec2(r.CenterX(), r.CenterY()), labelSize,
		label, textColor);
}

// Wedge index → 4-bit direction mask (bit0=L,1=R,2=U,3=D).
// For 8 segments with startAngle=22.5° + k·45° the wedge centres
// fall at 45° + k·45°, i.e. NE, N, NW, W, SW, S, SE, E.
static uint8 SectorToMask8(int k) {
	static const uint8 kTbl[8] = {
		0x02 | 0x04,   // 0: NE = right+up
		0x04,          // 1: N  = up
		0x01 | 0x04,   // 2: NW = left+up
		0x01,          // 3: W  = left
		0x01 | 0x08,   // 4: SW = left+down
		0x08,          // 5: S  = down
		0x02 | 0x08,   // 6: SE = right+down
		0x02,          // 7: E  = right
	};
	return kTbl[k & 7];
}

// Draw a pizza-sliced dpad.  The centre vertex of every wedge is
// `(cx, cy)` so there is no dead square in the middle.
//   segments = 8 → wedge boundaries at 22.5° + k·45° (cardinals lie
//               at 0°/90°/... which is *inside* a wedge).
//   segments = 4 → wedge boundaries at 45° + k·90° (cardinals lie at
//               the centre of each wedge).
static void DrawDPad(ImDrawList *dl, float cx, float cy, float radius,
	uint8 mask, float opacity, int segments)
{
	ImU32 ringColor = IM_COL32(255, 255, 255, (int)(140 * opacity));
	ImU32 edgeColor = IM_COL32(255, 255, 255, (int)(110 * opacity));
	ImU32 idleFill  = IM_COL32(255, 255, 255, (int)( 35 * opacity));
	ImU32 hotFill   = IM_COL32(255, 255, 255, (int)(170 * opacity));
	ImU32 glyphColor= IM_COL32(255, 255, 255, (int)(220 * opacity));

	const float kPi = 3.14159265358979323846f;
	float step = (2.0f * kPi) / (float)segments;
	// SDL / ImGui y axis is screen-down.  Use math angles but negate y
	// when converting to screen coords so 0° points to the right (+x),
	// 90° points up (−screen y), etc.
	float startAngle = (segments == 8)
		? (kPi / 8.0f)        // 22.5°
		: (kPi / 4.0f);       // 45°

	for (int k = 0; k < segments; ++k) {
		float a0 = startAngle + step * (float)k;
		float a1 = a0 + step;

		ImVec2 p0(cx, cy);
		ImVec2 p1(cx + radius * cosf(a0), cy - radius * sinf(a0));
		ImVec2 p2(cx + radius * cosf(a1), cy - radius * sinf(a1));

		// Is this wedge lit?
		bool lit = false;
		if (segments == 8) {
			uint8 wantMask = SectorToMask8(k);
			// Light wedge if the *exact* cardinal or diagonal is
			// set.  Single-axis presses light the cardinal wedge;
			// two-axis presses light the diagonal wedge only.
			lit = (mask == wantMask);
		} else {
			// 4-way: wedge k spans [45° + k·90°, 135° + k·90°].
			// Centres lie at 90° + k·90° = N, W, S, E.
			static const uint8 k4[4] = {
				0x04, // 0: N (up)
				0x01, // 1: W (left)
				0x08, // 2: S (down)
				0x02, // 3: E (right)
			};
			lit = (mask == k4[k]);
		}

		dl->AddTriangleFilled(p0, p1, p2, lit ? hotFill : idleFill);
		dl->AddLine(p0, p1, edgeColor, 1.5f);
	}

	// Outer ring on top.
	dl->AddCircle(ImVec2(cx, cy), radius, ringColor, 48, 2.0f);

	// Cardinal glyphs using ASCII (default ImGui font does not
	// include Unicode arrows).
	float gr = radius * 0.68f;
	struct Glyph { const char *s; float dx, dy; };
	const Glyph glyphs[4] = {
		{ ">",  gr, 0 },
		{ "<", -gr, 0 },
		{ "^",  0, -gr },
		{ "v",  0,  gr },
	};
	for (const auto &glyph : glyphs)
		DrawControlLabel(dl, ImVec2(cx + glyph.dx, cy + glyph.dy),
			radius * 0.23f, glyph.s, glyphColor);
}

// Draw circular joystick base and knob
static void DrawJoystick(ImDrawList *dl, float baseX, float baseY,
	float curX, float curY, float maxRadius, float opacity)
{
	ImU32 baseColor = IM_COL32(255, 255, 255, (int)(50 * opacity));
	ImU32 knobColor = IM_COL32(255, 255, 255, (int)(120 * opacity));
	ImU32 ringColor = IM_COL32(255, 255, 255, (int)(80 * opacity));

	// Outer ring (max extent)
	dl->AddCircle(ImVec2(baseX, baseY), maxRadius, ringColor, 48, 2.0f);

	// Base circle
	dl->AddCircleFilled(ImVec2(baseX, baseY), maxRadius * 0.85f, baseColor, 48);

	// Knob (follows finger)
	float knobRadius = maxRadius * 0.35f;
	dl->AddCircleFilled(ImVec2(curX, curY), knobRadius, knobColor, 32);
}

void ATTouchControls_Render(const ATTouchLayout &layout, const ATTouchLayoutConfig &config,
	bool showControls, bool showMenu)
{
	if (!showControls && !showMenu)
		return;

	float alpha = config.controlOpacity;
	ImU32 btnNormal    = IM_COL32(80, 80, 80, (int)(140 * alpha));
	ImU32 btnConsole   = IM_COL32(60, 60, 80, (int)(140 * alpha));
	ImU32 btnFireA     = IM_COL32(180, 40, 40, (int)(160 * alpha));
	ImU32 btnFireB     = IM_COL32(40, 80, 180, (int)(160 * alpha));
	ImU32 textColor    = IM_COL32(255, 255, 255, (int)(220 * alpha));
	ImU32 menuColor    = IM_COL32(200, 200, 200, (int)(180 * alpha));

	// Get foreground draw list (renders on top of everything)
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	const float labelSize = (layout.btnStart.y1 - layout.btnStart.y0) * 0.32f;

	if (showControls && s_consoleKeysVisible) {
		const bool is5200 = Is5200();
		for (const auto& button : kConsoleButtons) {
			DrawButton(dl, layout.*button.mpRect,
				is5200 ? button.mp5200Label : button.mpComputerLabel,
				labelSize, btnConsole, textColor, s_consoleButton == &button);
		}
	}

	if (showMenu) {
		// --- Hamburger menu icon ---
		const ATTouchRect &m = layout.btnMenu;
		float cx = m.CenterX();
		float cy = m.CenterY();
		float hw = m.Width() * 0.3f;
		float lineSpacing = m.Height() * 0.18f;
		float thickness = 2.5f;

		for (int i = -1; i <= 1; i++) {
			float ly = cy + i * lineSpacing;
			dl->AddLine(ImVec2(cx - hw, ly), ImVec2(cx + hw, ly), menuColor, thickness);
		}
	}

	// --- Online Play emote button (only during active netplay + send
	//     toggle on + the rest of the touch chrome is visible) ---
	// Tied to `showControls` so the user toggling "Show Touch
	// Controls" off in mobile settings hides the emote button along
	// with the joystick / fire / console keys — matches the user's
	// expectation that "controls off" means a clean emulator canvas.
	if (ShowEmoteButton(layout, showControls)) {
		const ATTouchRect &e = layout.btnEmote;
		DrawButton(dl, e, "", labelSize, btnConsole, textColor, false);
		// Speech-bubble glyph drawn procedurally so we don't depend on
		// an emoji font being present.
		float cx = e.CenterX();
		float cy = e.CenterY();
		float w = e.Width() * 0.55f;
		float h = e.Height() * 0.45f;
		ImU32 glyph = IM_COL32(255, 255, 255, (int)(220 * alpha));
		dl->AddRect(ImVec2(cx - w * 0.5f, cy - h * 0.5f),
			ImVec2(cx + w * 0.5f, cy + h * 0.3f),
			glyph, 4.0f, 0, 2.0f);
		// Tail
		dl->AddTriangleFilled(
			ImVec2(cx - w * 0.15f, cy + h * 0.3f),
			ImVec2(cx + w * 0.15f, cy + h * 0.3f),
			ImVec2(cx - w * 0.05f, cy + h * 0.55f),
			glyph);
		// Three dots inside
		float dr = 1.5f;
		dl->AddCircleFilled(ImVec2(cx - w * 0.22f, cy - h * 0.1f), dr, glyph);
		dl->AddCircleFilled(ImVec2(cx,             cy - h * 0.1f), dr, glyph);
		dl->AddCircleFilled(ImVec2(cx + w * 0.22f, cy - h * 0.1f), dr, glyph);
	}

	if (!showControls)
		return;

	// --- Fire buttons ---
	const bool is5200 = Is5200();
	const bool multi = layout.fireButtons >= 2;
	const float fireLabel = multi && !is5200
		? layout.btnFireB.Width() * 0.21f : labelSize;
	DrawButton(dl, layout.btnFireA,
		is5200 ? "A" : multi ? "FIRE 1" : "FIRE", fireLabel,
		btnFireA, textColor, s_fireHeld[1]);
	if (multi)
		DrawButton(dl, layout.btnFireB, is5200 ? "B" : "FIRE 2", fireLabel,
			btnFireB, textColor, s_fireHeld[2]);
	if (layout.fireButtons == 3)
		DrawButton(dl, layout.btnFireC, "FIRE 3", fireLabel,
			IM_COL32(30, 140, 80, (int)(160 * alpha)), textColor, s_fireHeld[3]);

	// --- Joystick ---
	const ATTouchJoystickStyle style = config.joystickStyle;
	if (style == ATTouchJoystickStyle::DPad8 || style == ATTouchJoystickStyle::DPad4) {
		// Pizza-sliced dpad at the fixed anchor (matches the
		// inactive Analog hint position).  Always drawn, regardless
		// of whether a finger is down.
		float ax, ay;
		GetDPadAnchor(layout, config, ax, ay);
		int segs = (style == ATTouchJoystickStyle::DPad8) ? 8 : 4;
		DrawDPad(dl, ax, ay, layout.joyMaxRadius,
			s_joyActive ? s_joyDirMask : 0, alpha, segs);
	} else if (s_joyActive) {
		DrawJoystick(dl, s_joyBaseX, s_joyBaseY,
			s_joyCurX, s_joyCurY,
			layout.joyMaxRadius, alpha);
	} else {
		// When inactive, anchor a clearly-visible hint at the bottom-
		// left of the joystick zone so the user sees where to put
		// their thumb.  Bumped to 22% opacity with a 2dp stroke plus
		// a faint fill and crosshair.
		const float cs = std::max(1.0f, config.contentScale);
		const float r = layout.joyMaxRadius;
		float hintX, hintY;
		GetDPadAnchor(layout, config, hintX, hintY);

		ImU32 hintRing = IM_COL32(255, 255, 255, (int)(160 * alpha));
		ImU32 hintFill = IM_COL32(255, 255, 255, (int)(35  * alpha));
		ImU32 hintCross= IM_COL32(255, 255, 255, (int)(110 * alpha));
		dl->AddCircleFilled(ImVec2(hintX, hintY), r * 0.85f, hintFill, 48);
		dl->AddCircle(ImVec2(hintX, hintY), r, hintRing, 48, 2.0f * cs);
		// Small crosshair through the middle
		float cr = r * 0.18f;
		dl->AddLine(ImVec2(hintX - cr, hintY), ImVec2(hintX + cr, hintY), hintCross, 2.0f * cs);
		dl->AddLine(ImVec2(hintX, hintY - cr), ImVec2(hintX, hintY + cr), hintCross, 2.0f * cs);
	}
}
