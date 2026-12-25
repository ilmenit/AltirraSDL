// AltirraSDL - optional Joy2B / Joy2B+ touch joystick buttons
#pragma once

// Pass one button to disconnect both paddle lines. Fire 1 always uses
// the ordinary joystick input map.
void ATTouchJoy2B_Update(int buttonCount, bool fire2, bool fire3);
