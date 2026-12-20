// AltirraSDL Nightly updater. Calls are on the emulator thread.
#pragma once

struct ATUIState;
class ATSimulator;

void ATNightlyStart(bool testMode, bool gateStartup, bool skipStartupCheck);
bool ATNightlyStartupPending();
void ATNightlyDeferStartup();
void ATNightlyRenderSettings();
void ATNightlyShow();
void ATNightlyNoteInteraction();
bool ATNightlyOwnsInput();
void ATNightlyRender(ATSimulator& sim, ATUIState& state);
void ATNightlyShutdown();

bool ATNightlyReadRestartArgument(int& argc, char** argv);
void ATNightlyAcknowledgeRestart();
