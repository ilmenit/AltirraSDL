//	AltirraSDL - Virtual touch controls for Android
//	Renders joystick/d-pad, fire buttons, and console keys as ImGui overlay.
//	Routes touch input to the emulated controller and console switches.

#pragma once

#include <SDL3/SDL.h>
#include "touch_layout.h"

class ATInputManager;
class ATGTIAEmulator;
class ATSimulator;

// Initialize touch controls — must be called after ATInputSDL3_Init()
void ATTouchControls_Init(ATInputManager *inputMgr, ATGTIAEmulator *gtia);

// Shutdown and release all held inputs
void ATTouchControls_Shutdown();

// Process an SDL touch event. Returns true if the event was consumed
// (i.e. it landed in a control zone and should not be forwarded to ImGui).
// showControls gates the joystick / fire / console-key hit tests;
// showMenu gates the hamburger button hit test.  Either or both may be
// false (when both are false, nothing is hit-tested and the function
// never claims the event).
bool ATTouchControls_HandleEvent(const SDL_Event &ev, const ATTouchLayout &layout,
	const ATTouchLayoutConfig &config,
	bool showControls, bool showMenu);

// Release all held touch inputs (call on focus loss, pause, menu open)
void ATTouchControls_ReleaseAll();

// Advance time-dependent touch input state. Call once from the main loop,
// independently of whether the controls are currently being rendered.
void ATTouchControls_Tick(int fireButtons);
int ATTouchControls_GetFireButtonCount();

// True if a touch at normalized coordinates can start joystick or fire input.
bool ATTouchControls_IsGameplayZone(const ATTouchLayout &layout, float x, float y);

// Render touch controls as ImGui overlay.  showControls toggles the
// joystick / fire / console-key layer; showMenu toggles the hamburger
// icon.  The two are independent so a user watching a demo can leave
// the menu visible while hiding the gameplay controls.
void ATTouchControls_Render(const ATTouchLayout &layout, const ATTouchLayoutConfig &config,
	bool showControls, bool showMenu);

// Returns true if any touch control is currently active (finger down)
bool ATTouchControls_IsActive();
bool ATTouchControls_IsTopBarActive();

// Enable/disable haptic feedback pulses on button taps and direction
// changes.  When on, every actionable touch triggers an Android
// Vibrator pulse (via ATAndroid_Vibrate).  Default: on.
void ATTouchControls_SetHapticEnabled(bool enabled);

// External-input hook for embedders (e.g. a JS tilt/gamepad driver).
// Sets the joystick direction mask and trigger (fire A) state directly,
// bypassing the on-screen touch stick.
//   dirMask: bit0 = left, bit1 = right, bit2 = up, bit3 = down
//   trigger: fire A held
// State persists until the next call; pass (0, false) to centre the
// stick and release fire.  Only edges are forwarded to ATInputManager,
// using the same unit-0 game-controller codes as the touch stick and
// physical gamepads (stick directions in computer mode, POV directions
// in 5200 mode, and JoyButton0), so the default input map routes it with
// no extra binding. Independent of the touch-stick state;
// ATTouchControls_ReleaseAll() clears it too.
void ATTouchControls_SetExternalJoystick(uint8 dirMask, bool trigger);

// Show/hide the console or 5200 keypad keys and fast-forward independently
// of the rest of the touch controls.  Embedder hook (e.g. a JS shell
// that auto-hides the row after a few seconds of inactivity, or shows
// START only while a game is at its titlescreen).  The hamburger menu
// button is unaffected.  Hiding releases any currently-held console
// switch.  Default: visible.
void ATTouchControls_SetConsoleKeysVisible(bool visible);
bool ATTouchControls_GetConsoleKeysVisible();

// Enable/disable auto-fire for fire A.  Embedder hook (e.g. a JS
// shell offering an auto-fire toggle for shooters, sparing thumbs on
// glass with no tactile trigger).  When on, holding fire A — the
// on-screen fire button or the external trigger from
// ATTouchControls_SetExternalJoystick — pulses the button at ~10 Hz
// instead of a continuous hold.  Turning it off mid-hold restores the
// normal hold without dropping the press; releasing the finger always
// ends with the button up; ATTouchControls_ReleaseAll() clears any
// pulse in flight.  Fire B (5200 second trigger) is unaffected.
// Default: off.
void ATTouchControls_SetAutoFire(bool enabled);
bool ATTouchControls_GetAutoFire();
