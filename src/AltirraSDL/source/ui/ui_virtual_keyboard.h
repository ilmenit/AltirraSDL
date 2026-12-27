//	AltirraSDL - Virtual on-screen keyboard
//	Displays a touch-friendly paged Atari XL/XE keyboard.
//	Supports mouse, touch, and controller-only D-pad navigation.

#pragma once

#include <cstdint>

class ATSimulator;
class ATInputManager;
struct ATUIState;
union SDL_Event;

// Placement modes for the virtual keyboard panel
enum ATOSKPlacement {
	kOSKPlacement_Auto   = 0,	// Pick bottom or right based on aspect ratio
	kOSKPlacement_Bottom = 1,	// Below the emulator display
	kOSKPlacement_Right  = 2,	// To the right of the emulator display
#ifdef __ANDROID__
	kOSKPlacement_SecondScreen = 3,
	kOSKPlacement_Last = kOSKPlacement_SecondScreen,
#else
	kOSKPlacement_Last = kOSKPlacement_Right,
#endif
};

void ATUIVirtualKeyboard_Init5200(ATInputManager& input);
// Absolute touch axes share the virtual keypad’s port 1 controller.
void ATUISet5200Stick(ATInputManager& input, int x, int y);
void ATUIVirtualKeyboard_UpdateHardwareMode(ATSimulator& sim);
void ATUIVirtualKeyboard_Shutdown();

// Route keypad keys to controller port 1 through the normal 5200 input
// matrix. The touch bar and the keypad have independent hold states.
void ATUISet5200Key(ATSimulator& sim, uint32_t trigger, bool down,
	bool fromTouchBar = false);

#ifdef __ANDROID__
// Sync the Android presentation and consume its queued input on the emulator
// thread. Returns true if its Close button was pressed.
bool ATUIVirtualKeyboard_UpdateSecondaryDisplay(ATSimulator &sim,
	bool requested);
bool ATUIVirtualKeyboard_IsOnSecondaryDisplay();
bool ATUIVirtualKeyboard_IsSecondaryDisplayAvailable();
#else
inline bool ATUIVirtualKeyboard_IsOnSecondaryDisplay() { return false; }
#endif

int ATUIVirtualKeyboard_GetEffectivePlacement(int placement);

// Main render function — call from ATUIRenderFrame().
// Returns true if the keyboard requested to be closed (close button pressed).
bool ATUIRenderVirtualKeyboard(ATSimulator &sim, bool visible, int& placement);

// Handle SDL events (gamepad D-pad/A for navigation, touch for mobile).
// Returns true if the event was consumed by the virtual keyboard.
bool ATUIVirtualKeyboard_HandleEvent(const SDL_Event &ev, ATSimulator &sim, bool visible);

// Release all held keys and console switches (call on focus loss, pause, menu open).
void ATUIVirtualKeyboard_ReleaseAll(ATSimulator &sim);

// Combine the Atari keyboard and Gaming Mode gamepad console switch holds.
void ATUIVirtualKeyboard_SetGamepadConsoleSwitch(ATSimulator& sim,
	uint8_t bits, bool down);

// Returns the pixel insets the keyboard panel needs from the emulator viewport.
void ATUIVirtualKeyboard_GetDisplayInset(bool visible, int placement,
	float &top, float &bottom, float &right);

// Returns true if the native text input mode (mobile phone keyboard) is active.
bool ATUIVirtualKeyboard_IsNativeTextInputActive();
