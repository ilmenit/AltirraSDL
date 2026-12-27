#pragma once

#include <cstdint>

struct SDL_Window;
class ATInputManager;
struct VDDisplayDistortionMapping;

// Main display only. The debugger pane shows the unprocessed texture.
bool ATInputSDL3_GetBeamDistortion(VDDisplayDistortionMapping& mapping);

uint32_t ATInputSDL3_MouseButtonCode(int button);
void ATInputSDL3_RelativeMotion(ATInputManager& im, float x, float y);
void ATInputSDL3_ReleaseMouseInputs();

// Call on the main thread after building the UI, before presenting it.
void ATInputSDL3_UpdatePointer(SDL_Window *window);
// Reuse the current visible image geometry for both overlays and mouse input.
bool ATInputSDL3_GetDisplayRect(float& x, float& y, float& w, float& h);
// ImGui owns debugger panes, but the emulator image itself accepts mouse input.
bool ATInputSDL3_CanRouteMouseToDisplay();
