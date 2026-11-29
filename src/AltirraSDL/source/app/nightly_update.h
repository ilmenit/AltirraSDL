// AltirraSDL Nightly updater. Calls are on the emulator thread.
#pragma once

struct ATUIState;
class ATSimulator;

void ATNightlyStart(bool testMode);
void ATNightlyShow();
void ATNightlyNoteInteraction();
bool ATNightlyOwnsInput();
void ATNightlyRender(ATSimulator& sim, ATUIState& state);
void ATNightlyShutdown();

bool ATNightlyReadRestartArgument(int& argc, char** argv);
void ATNightlyAcknowledgeRestart();
