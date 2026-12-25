// AltirraSDL — video prediction, local play only.
#pragma once

class VDVideoDisplaySDL3;

// Call after consuming a committed frame, before presenting it.
// Returns true only if the requested prediction was prepared for display.
bool ATSDLRunAhead(VDVideoDisplaySDL3& display, bool eligible, int frames = 1);
const char *ATSDLRunAheadStatus();
