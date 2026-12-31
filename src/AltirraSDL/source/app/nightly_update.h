// AltirraSDL Nightly updater. Calls are on the emulator thread.
#pragma once

#include <string>

struct ATUIState;
class ATSimulator;

void ATNightlyStart(bool testMode, bool gateStartup, bool skipStartupCheck);
bool ATNightlyStartupPending();
void ATNightlyDeferStartup();
// Gaming Mode's Settings > App Updates page and its one-line summary.
void ATNightlyRenderSettings();
std::string ATNightlyGetSettingsSummary();
void ATNightlyShow();
void ATNightlyNoteInteraction();
bool ATNightlyOwnsInput();
void ATNightlyRender(ATSimulator& sim, ATUIState& state);
void ATNightlyShutdown();

bool ATNightlyReadRestartArgument(int& argc, char** argv);
void ATNightlyAcknowledgeRestart();
