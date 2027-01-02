//	AltirraSDL - SDL3 command handler registration
//	Registers ATUICommand entries for all accelerator-table-driven commands.
//	This replaces the Windows cmd*.cpp files which depend on Win32 UI.

#include <stdafx.h>
#include <SDL3/SDL.h>
#include <at/atui/uicommandmanager.h>
#include <at/ataudio/pokey.h>
#include <at/ataudio/audiooutput.h>
#include <at/atcore/constants.h>
#include <at/atcore/devicevideo.h>
#include "video_output.h"

#include "simulator.h"
#include "uiaccessors.h"
#include "inputmanager.h"
#include "inputmap.h"
#include "input/input_selection.h"
#include "inputdefs.h"
#include "inputcontroller.h"
#include "antic.h"
#include "gtia.h"
#include "uikeyboard.h"
#include "uitypes.h"
#include "cassette.h"
#include "options.h"
#include "uirender.h"
#include "devicemanager.h"
#include "ui_main.h"
#include "ui_search.h"
#include "ui_autosuggest.h"
#include "ui_debugger.h"
#include "ui_textselection.h"
#include "uiclipboard.h"
#include "ui/emotes/emote_picker.h"
#include "ui/netplay/ui_netplay.h"
#include "netplay/netplay_glue.h"

extern ATSimulator g_sim;
extern SDL_Window *g_pWindow;
extern ATUIKeyboardOptions g_kbdOpts;

ATUICommandManager g_ATUICommandMgr;

ATUICommandManager& ATUIGetCommandManager() {
	return g_ATUICommandMgr;
}

// =========================================================================
// Display context commands
// =========================================================================

static void CmdPulseWarpOn() {
	// During a netplay lockstep session, warp is force-blocked by
	// ATUINetplayBlocksWarp() (see uiaccessors_stubs.cpp).  Repurpose
	// the bare F1 press to open the communication-icon picker instead,
	// so the key isn't a silent no-op while online.
	if (ATNetplayGlue::IsLockstepping()) {
		ATEmotePicker::Open();
		return;
	}
	ATUISetTurboPulse(true);
}

static void CmdPulseWarpOff() {
	// Symmetric to CmdPulseWarpOn: during lockstep the key-up never
	// needs to clear a warp state because warp never engaged.  The
	// picker closes via its own cancel paths (Esc, click-outside,
	// gamepad B), so nothing to do here.
	if (ATNetplayGlue::IsLockstepping())
		return;
	ATUISetTurboPulse(false);
}

static void CmdCycleQuickMaps() {
	ATInputManager *pIM = g_sim.GetInputManager();
	if (!pIM)
		return;

	ATInputMap *pMap = pIM->CycleQuickMaps();
	ATInputSelection::CommitSelections();
	IATUIRenderer *pUIR = g_sim.GetUIRenderer();

	if (pUIR) {
		if (pMap)
			pUIR->SetStatusMessage((VDStringW(L"Quick map: ") + pMap->GetName()).c_str());
		else
			pUIR->SetStatusMessage(L"Quick maps disabled");
	}
}

static void CmdSelectQuickMap(ATInputControllerType type) {
	ATInputManager *pIM = g_sim.GetInputManager();
	if (!pIM)
		return;

	ATInputMap *pMap = pIM->CycleQuickMaps(&type);
	ATInputSelection::CommitSelections();
	IATUIRenderer *pUIR = g_sim.GetUIRenderer();

	if (pUIR) {
		if (pMap)
			pUIR->SetStatusMessage((VDStringW(L"Quick map: ") + pMap->GetName()).c_str());
		else
			pUIR->SetStatusMessage(L"Quick maps disabled");
	}
}

static bool TestSelectQuickMapNone() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->HasQuickMapWithType(kATInputControllerType_None);
}

static bool TestInputManagerAvailable() {
	return g_sim.GetInputManager() != nullptr;
}

static bool TestSelectQuickMapJoystick() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->HasQuickMapWithType(kATInputControllerType_Joystick);
}

static bool TestSelectQuickMapPaddle() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->HasQuickMapWithType(kATInputControllerType_Paddle);
}

static ATUICmdState QuerySelectQuickMapNone() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->IsQuickMapActiveWithType(kATInputControllerType_None)
		? kATUICmdState_RadioChecked
		: kATUICmdState_None;
}

static ATUICmdState QuerySelectQuickMapJoystick() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->IsQuickMapActiveWithType(kATInputControllerType_Joystick)
		? kATUICmdState_RadioChecked
		: kATUICmdState_None;
}

static ATUICmdState QuerySelectQuickMapPaddle() {
	ATInputManager *pIM = g_sim.GetInputManager();
	return pIM && pIM->IsQuickMapActiveWithType(kATInputControllerType_Paddle)
		? kATUICmdState_RadioChecked
		: kATUICmdState_None;
}

static void CmdHoldKeys() {
	ATUIToggleHoldKeys();
}

// All three of these mutate hashed simulator state (RAM via reset,
// video standard) and would silently desync a netplay session.
// F5 (Warm Reset) and Shift+F5 (Cold Reset) are common-enough
// keypresses that the user could trigger them by accident; Ctrl+F7
// (Toggle NTSC/PAL) is rarer but equally fatal.  All ATNetplay
// session reset paths run via the canonical-profile boot sequence
// in kATDeferred_NetplayHostBoot / NetplayJoinerApply, so the
// keyboard shortcut is purely a user action that would break sync.
// When any session is active (advertising OR engaged) we route the
// keypress through ATNetplayUI_TryConfirmResetEndsSession, which
// queues a confirm dialog and on confirm tears down the session
// before executing the reset.  This both fixes the silent-desync
// risk (engaged path) and the bug where a host could reset under a
// live broker advertisement and end up in a state where their own
// session was visible-and-joinable in the lobby (advertising path).
static void CmdWarmReset() {
	auto doReset = []{
		g_sim.WarmReset();
		g_sim.Resume();
	};
	if (ATNetplayUI_TryConfirmResetEndsSession("Warm Reset", doReset))
		return;
	doReset();
}

static void CmdColdReset() {
	auto doReset = []{
		if (!g_kbdOpts.mbAllowShiftOnColdReset)
			g_sim.GetPokey().SetShiftKeyState(false, true);
		g_sim.ColdReset();
		g_sim.Resume();
	};
	if (ATNetplayUI_TryConfirmResetEndsSession("Cold Reset", doReset))
		return;
	doReset();
}

static void CmdSetVideoStandard(ATVideoStandard standard) {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATSetVideoStandard(standard);
}

static void CmdToggleNTSCPAL() {
	CmdSetVideoStandard(g_sim.GetVideoStandard() == kATVideoStandard_NTSC
		? kATVideoStandard_PAL : kATVideoStandard_NTSC);
}

static ATUICmdState QueryVideoStandard(ATVideoStandard standard) {
	return g_sim.GetVideoStandard() == standard
		? kATUICmdState_RadioChecked
		: kATUICmdState_None;
}

static void CmdNextANTICVisMode() {
	ATAnticEmulator& antic = g_sim.GetAntic();
	antic.SetAnalysisMode((ATAnticEmulator::AnalysisMode)
		(((int)antic.GetAnalysisMode() + 1) % ATAnticEmulator::kAnalyzeModeCount));
}

static void CmdNextGTIAVisMode() {
	ATGTIAEmulator& gtia = g_sim.GetGTIA();
	gtia.SetAnalysisMode((ATGTIAEmulator::AnalysisMode)
		(((int)gtia.GetAnalysisMode() + 1) % ATGTIAEmulator::kAnalyzeCount));
}

static void CmdTogglePause() {
	// Pausing during a netplay lockstep session desyncs the peers —
	// our simulator stops advancing while the remote peer continues,
	// and the lockstep frame counter diverges.  Suppress the toggle
	// entirely while online; the user can Disconnect first if they
	// actually want to stop.
	if (ATNetplayGlue::IsLockstepping())
		return;
	if (g_sim.IsPaused()) g_sim.Resume();
	else g_sim.Pause();
}

static bool IsMouseMapped() {
	auto *im = g_sim.GetInputManager();
	return im && im->IsMouseMapped();
}

static void CmdCaptureMouse() {
	if (ATUIIsMouseCaptured())
		ATUIReleaseMouse();
	else
		ATUICaptureMouse();
}

static void CmdToggleFullScreen() {
	extern void ATSetFullscreen(bool fs);
	bool fs = (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) != 0;
	ATSetFullscreen(!fs);
}

static void CmdToggleSlowMotion() {
	if (ATNetplayGlue::IsSessionEngaged())
		return;
	ATUISetSlowMotion(!ATUIGetSlowMotion());
}

// POKEY channel toggles affect POKEY internal state which is
// netplay-hashed (see netplay_simhash.cpp:pokeyRegs).  Toggling
// during an *engaged* session would diverge the next frame's hash;
// during WaitingForJoiner there's no peer to diverge from yet.
static void CmdToggleChannel1() {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATPokeyEmulator& pokey = g_sim.GetPokey();
	pokey.SetChannelEnabled(0, !pokey.IsChannelEnabled(0));
}

static void CmdToggleChannel2() {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATPokeyEmulator& pokey = g_sim.GetPokey();
	pokey.SetChannelEnabled(1, !pokey.IsChannelEnabled(1));
}

static void CmdToggleChannel3() {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATPokeyEmulator& pokey = g_sim.GetPokey();
	pokey.SetChannelEnabled(2, !pokey.IsChannelEnabled(2));
}

static void CmdToggleChannel4() {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATPokeyEmulator& pokey = g_sim.GetPokey();
	pokey.SetChannelEnabled(3, !pokey.IsChannelEnabled(3));
}

static void CmdPasteText() {
	ATUIPasteText();
}

static void CmdSaveFrame() {
	ATUIShowSaveFrameDialog(g_pWindow, false);
}

static void CmdSaveFrameTrueAspect() {
	ATUIShowSaveFrameDialog(g_pWindow, true);
}

static void CmdCopyText() {
	ATUITextCopy(ATTextCopyMode::ASCII);
}

static void CmdCopyFrame() {
	ATUIRequestCopyFrame(false);
}

static void CmdCopyFrameTrueAspect() {
	ATUIRequestCopyFrame(true);
}

static void CmdSelectAll() {
	ATUITextSelectAll();
}

static void CmdDeselect() {
	ATUITextDeselect();
}

static void CmdShowSuggestions() {
	ATUIAutoSuggest::ShowSuggestionsOnce();
}

static void CmdToggleAutoShowSuggestions() {
	ATUIAutoSuggest::SetAutoSuggestEnabled(!ATUIAutoSuggest::IsAutoSuggestEnabled());
}

static ATUICmdState TestAutoShowSuggestionsChecked() {
	return ATUIAutoSuggest::IsAutoSuggestEnabled()
		? kATUICmdState_Checked
		: kATUICmdState_None;
}

// =========================================================================
// Global context commands
// =========================================================================

static void CmdBootImage() {
	// Loading a new game during an engaged netplay session would
	// UnloadAll + Load + ColdReset on this peer only, instantly
	// desyncing.  Use IsSessionEngaged() — NOT IsActive() — so a
	// host that's still merely advertising the offer (no peer
	// connecting yet) can keep swapping games freely.  The
	// deferred-action handler (ui_main.cpp kATDeferred_BootImage)
	// has the same backstop for paths that bypass this command
	// (drag-and-drop, mobile file browser).
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATUIShowBootImageDialog(g_pWindow);
}

static void CmdOpenImage() {
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATUIShowOpenImageDialog(g_pWindow);
}

static void CmdOpenSourceFile() {
	if (!ATUIDebuggerIsOpen())
		ATUIDebuggerOpen();

	ATUIShowOpenSourceFileDialog(g_pWindow);
}

// These access g_uiState which is in main_sdl3.cpp — use extern accessors
extern void ATUISetShowDiskManager(bool v);
extern void ATUISetShowSystemConfig(bool v);
extern void ATUISetShowCheater(bool v);

static void CmdDrivesDialog() {
	// Same rationale as CmdConfigure: mounting/unmounting disks
	// during an *engaged* netplay session would mutate MountedImages
	// on this peer only and instantly desync.  While merely hosting
	// (WaitingForJoiner) the host is free to swap disks.
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATUISetShowDiskManager(true);
}

static void CmdConfigure() {
	// Configure System edits settings the canonical Online Play
	// profile pins.  Suppress the shortcut once a peer is engaged so
	// the user can't desync mid-session.  Pre-engagement (just hosting)
	// is fine.
	if (ATNetplayGlue::IsSessionEngaged()) return;
	ATUISetShowSystemConfig(true);
}

static void CmdCheatDialog() {
	ATUISetShowCheater(true);
}

// The debugger halts the simulator on a breakpoint / RunStop / Step and
// expects to single-step at user pace.  That's incompatible with
// lockstep netplay: the remote peer keeps advancing while we're halted
// and the session desyncs within a frame.  Every debug-entry keypress
// is suppressed while lockstepping; the user must Disconnect first.
static void CmdDebugRunStop() {
	if (ATNetplayGlue::IsLockstepping()) return;
	ATUIDebuggerRunStop();
}

static void CmdDebugStepInto() {
	if (ATNetplayGlue::IsLockstepping()) return;
	ATUIDebuggerStepInto();
}

static void CmdDebugStepOver() {
	if (ATNetplayGlue::IsLockstepping()) return;
	ATUIDebuggerStepOver();
}

static void CmdDebugStepOut() {
	if (ATNetplayGlue::IsLockstepping()) return;
	ATUIDebuggerStepOut();
}

static bool TestDebuggerPaused() {
	return ATUIDebuggerIsOpen() && !g_sim.IsRunning()
		&& !ATNetplayGlue::IsLockstepping();
}

static void CmdDebugRunToEndOfFrame() {
	if (TestDebuggerPaused())
		ATGetDebugger()->RunToEndOfFrame();
}

static void CmdDebugRunToVBlank() {
	if (TestDebuggerPaused())
		ATGetDebugger()->RunToVBI();
}

template<char T_Number>
static void CmdDebugCustomCommand() {
	if (TestDebuggerPaused()) {
		char command[] = ".customcmd1";
		command[sizeof command - 2] = T_Number;
		ATGetDebugger()->QueueCommand(command, false);
	}
}

static void CmdDebugBreak() {
	if (ATNetplayGlue::IsLockstepping()) return;
	ATUIDebuggerBreak();
}

// Pane commands — only active when debugger is open.
// mpTestFn returns false when debugger is closed, so the key is NOT consumed
// and falls through to the emulator (matching old if-chain behavior).
static bool TestDebuggerOpen() {
	return ATUIDebuggerIsOpen();
}

static bool TestDebuggerRunning() {
	IATDebugger *dbg = ATGetDebugger();

	return dbg && (dbg->IsRunning() || dbg->AreCommandsQueued())
		&& !ATNetplayGlue::IsLockstepping();
}

static bool TestDebuggerNotRunning() {
	return !g_sim.IsRunning() && !ATNetplayGlue::IsLockstepping();
}

static void CmdPaneDisplay() {
	ATUIDebuggerFocusDisplay();
}

static void CmdPaneConsole() {
	ATActivateUIPane(kATUIPaneId_Console, true, true);
}

static void CmdPaneRegisters() {
	ATActivateUIPane(kATUIPaneId_Registers, true, true);
}

static void CmdPaneDisassembly() {
	ATActivateUIPane(kATUIPaneId_Disassembly, true, true);
}

static void CmdPaneCallStack() {
	ATActivateUIPane(kATUIPaneId_CallStack, true, true);
}

static void CmdPaneHistory() {
	ATActivateUIPane(kATUIPaneId_History, true, true);
}

static void CmdPaneMemory1() {
	ATActivateUIPane(kATUIPaneId_MemoryN, true, true);
}

static void CmdPaneMemory2() {
	ATActivateUIPane(kATUIPaneId_MemoryN + 1, true, true);
}

static void CmdPaneMemory3() {
	ATActivateUIPane(kATUIPaneId_MemoryN + 2, true, true);
}

static void CmdPaneMemory4() {
	ATActivateUIPane(kATUIPaneId_MemoryN + 3, true, true);
}

static void CmdPaneWatch1() {
	ATActivateUIPane(kATUIPaneId_WatchN, true, true);
}

static void CmdPaneWatch2() {
	ATActivateUIPane(kATUIPaneId_WatchN + 1, true, true);
}

static void CmdPaneWatch3() {
	ATActivateUIPane(kATUIPaneId_WatchN + 2, true, true);
}

static void CmdPaneWatch4() {
	ATActivateUIPane(kATUIPaneId_WatchN + 3, true, true);
}

static void CmdPaneBreakpoints() {
	ATActivateUIPane(kATUIPaneId_Breakpoints, true, true);
}

static void CmdPaneTargets() {
	ATActivateUIPane(kATUIPaneId_Targets, true, true);
}

static void CmdPaneDebugDisplay() {
	ATActivateUIPane(kATUIPaneId_DebugDisplay, true, true);
}

static void CmdPanePrinterOutput() {
	if (!ATUIDebuggerIsOpen())
		ATUIDebuggerOpen();

	ATActivateUIPane(kATUIPaneId_PrinterOutput, true, true);
}

static void CmdPaneProfileView() {
	ATActivateUIPane(kATUIPaneId_Profiler, true, true);
}

// =========================================================================
// Debugger context commands
// =========================================================================

static void CmdDebugRun() {
	ATUIDebuggerRun();
}

static void CmdDebugToggleDebugger() {
	if (ATUIDebuggerIsOpen())
		ATUIDebuggerClose();
	else
		ATUIDebuggerOpen();
}

static void CmdDebugToggleBreakpoint() {
	ATUIDebuggerToggleBreakpoint();
}

static void CmdDebugNewBreakpoint() {
	ATActivateUIPane(kATUIPaneId_Breakpoints, true, true);
	ATUIDebuggerShowBreakpointDialog(-1);
}

static void CmdDebugOpenSourceFileList() {
	if (!ATUIDebuggerIsOpen())
		ATUIDebuggerOpen();

	ATUIDebuggerShowSourceListDialog();
}

static void CmdDebugVerifierDialog() {
	ATUIShowDialogVerifier();
}

static void CmdDebugShowTraceViewer() {
	ATActivateUIPane(kATUIPaneId_PerformanceAnalyzerSDL, true, true);
}

static void CmdDebugChangeFontDialog() {
	ATUIOpenSystemConfigFonts();
}

static void CmdOpenEmotePicker() {
	ATEmotePicker::Open();
}

// =========================================================================
// Bulk command port from Windows cmd*.cpp
// =========================================================================
//
// These commands map 1:1 onto Windows ATUICommand entries from
// src/Altirra/source/cmd*.cpp. They are needed so accelerator-table
// bindings, command-palette dispatch, and Custom Device VM
// `run_command "..."` calls have the same vocabulary as the Windows
// build. Many SDL3 ImGui menus query engine state directly each frame,
// but commands still expose state/test callbacks where shared command
// surfaces need authoritative checked/radio state.
//
// Test/State callbacks are included where they prevent invalid dispatch
// or where shared command surfaces need authoritative checked/radio state.

namespace {
	ATUICmdState ToChecked(bool checked) {
		return checked ? kATUICmdState_Checked : kATUICmdState_None;
	}

	ATUICmdState ToRadioChecked(bool checked) {
		return checked ? kATUICmdState_RadioChecked : kATUICmdState_None;
	}

	bool IsCart0Attached() { return g_sim.IsCartridgeAttached(0); }
	bool IsCart1Attached() { return g_sim.IsCartridgeAttached(1); }
	bool IsNot5200() { return g_sim.GetHardwareMode() != kATHardwareMode_5200; }
	bool IsNetplaySessionNotEngaged() { return !ATNetplayGlue::IsSessionEngaged(); }
	bool IsNetplayNotLockstepping() { return !ATNetplayGlue::IsLockstepping(); }
	bool CanChangeVideoStandard() { return IsNetplaySessionNotEngaged() && IsNot5200(); }
	bool IsFullscreen() { return (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) != 0; }

	void SetOverscanMode(ATGTIAEmulator::OverscanMode mode) {
		g_sim.GetGTIA().SetOverscanMode(mode);
	}

	ATUICmdState QueryOverscanMode(ATGTIAEmulator::OverscanMode mode) {
		return ToRadioChecked(g_sim.GetGTIA().GetOverscanMode() == mode);
	}

	void SetArtifactingMode(ATArtifactMode mode) {
		g_sim.GetGTIA().SetArtifactingMode(mode);
	}

	ATUICmdState QueryArtifactingMode(ATArtifactMode mode) {
		return ToRadioChecked(g_sim.GetGTIA().GetArtifactingMode() == mode);
	}
}

// Match test28's device-button commands, retaining netplay guards.
static void PressDeviceButton(ATDeviceButton button) {
	ATUIActivateDeviceButton(button, true);
}

template<ATDeviceButton Button, void (*Action)(ATDeviceButton)>
static ATUICommand DeviceButtonCommand(const char *name) {
	return ATUICommand {
		name,
		[] { if (IsNetplaySessionNotEngaged()) Action(Button); },
		[] { return IsNetplaySessionNotEngaged() && ATUIGetDeviceButtonSupported(Button); },
		[] { return ToChecked(ATUIGetDeviceButtonDepressed(Button)); }
	};
}

static const ATUICommand kSDL3CommandsExtra[] = {
	// =====================================================================
	// Audio (cmdaudio.cpp)
	// =====================================================================
	{ "Audio.ToggleStereo",
		[] { g_sim.SetDualPokeysEnabled(!g_sim.IsDualPokeysEnabled()); } },
	{ "Audio.ToggleStereoAsMono",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetStereoAsMonoEnabled(!p.IsStereoAsMonoEnabled());
		} },
	{ "Audio.ToggleMonitor",
		[] { g_sim.SetAudioMonitorEnabled(!g_sim.IsAudioMonitorEnabled()); } },
	{ "Audio.ToggleScope",
		[] { g_sim.SetAudioScopeEnabled(!g_sim.IsAudioScopeEnabled()); } },
	{ "Audio.ToggleMute",
		[] { if (auto *out = g_sim.GetAudioOutput()) out->SetMute(!out->GetMute()); } },
	{ "Audio.ToggleNonlinearMixing",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetNonlinearMixingEnabled(!p.IsNonlinearMixingEnabled());
		} },
	{ "Audio.ToggleSpeakerFilter",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSpeakerFilterEnabled(!p.IsSpeakerFilterEnabled());
		} },
	{ "Audio.ToggleSerialNoise",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSerialNoiseEnabled(!p.IsSerialNoiseEnabled());
		} },
	{ "Audio.ToggleSecondaryChannel1",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSecondaryChannelEnabled(0, !p.IsSecondaryChannelEnabled(0));
		} },
	{ "Audio.ToggleSecondaryChannel2",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSecondaryChannelEnabled(1, !p.IsSecondaryChannelEnabled(1));
		} },
	{ "Audio.ToggleSecondaryChannel3",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSecondaryChannelEnabled(2, !p.IsSecondaryChannelEnabled(2));
		} },
	{ "Audio.ToggleSecondaryChannel4",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetSecondaryChannelEnabled(3, !p.IsSecondaryChannelEnabled(3));
		} },
	{ "Audio.ToggleSlightSid",
		[] { g_sim.GetDeviceManager()->ToggleDevice("slightsid"); } },
	{ "Audio.ToggleCovox",
		[] { g_sim.GetDeviceManager()->ToggleDevice("covox"); } },

	// =====================================================================
	// Cassette (cmdcassette.cpp) — settings half. Load/Unload/Save
	// dialogs remain UI-driven and live in their respective ImGui
	// panels.
	// =====================================================================
	{ "Cassette.Unload",
		[] {
			if (!ATNetplayGlue::IsSessionEngaged())
				ATUIPushDeferred(kATDeferred_UnloadCassette, "");
		} },
	{ "Cassette.ToggleSIOPatch",
		[] {
			if (ATNetplayGlue::IsSessionEngaged()) return;
			g_sim.SetCassetteSIOPatchEnabled(!g_sim.IsCassetteSIOPatchEnabled());
		}, IsNetplaySessionNotEngaged, [] { return ToChecked(g_sim.IsCassetteSIOPatchEnabled()); } },
	{ "Cassette.ToggleAutoBoot",
		[] { g_sim.SetCassetteAutoBootEnabled(!g_sim.IsCassetteAutoBootEnabled()); } },
	{ "Cassette.ToggleAutoBasicBoot",
		[] { g_sim.SetCassetteAutoBasicBootEnabled(!g_sim.IsCassetteAutoBasicBootEnabled()); } },
	{ "Cassette.ToggleAutoRewind",
		[] { g_sim.SetCassetteAutoRewindEnabled(!g_sim.IsCassetteAutoRewindEnabled()); } },
	{ "Cassette.ToggleLoadDataAsAudio",
		[] {
			ATCassetteEmulator& cas = g_sim.GetCassette();
			cas.SetLoadDataAsAudioEnable(!cas.IsLoadDataAsAudioEnabled());
		} },
	{ "Cassette.ToggleRandomizeStartPosition",
		[] { g_sim.SetCassetteRandomizedStartEnabled(!g_sim.IsCassetteRandomizedStartEnabled()); } },
	{ "Cassette.TurboModeNone",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_None); } },
	{ "Cassette.TurboModeCommandControl",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_CommandControl); } },
	{ "Cassette.TurboModeDataControl",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_DataControl); } },
	{ "Cassette.TurboModeProceedSense",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_ProceedSense); } },
	{ "Cassette.TurboModeInterruptSense",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_InterruptSense); } },
	{ "Cassette.TurboModeKSOTurbo2000",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_KSOTurbo2000); } },
	{ "Cassette.TurboModeTurboD",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_TurboD); } },
	{ "Cassette.TurboModeAlways",
		[] { g_sim.GetCassette().SetTurboMode(kATCassetteTurboMode_Always); } },
	{ "Cassette.TogglePolarity",
		[] {
			auto& cas = g_sim.GetCassette();
			cas.SetPolarityMode(cas.GetPolarityMode() == kATCassettePolarityMode_Normal
				? kATCassettePolarityMode_Inverted
				: kATCassettePolarityMode_Normal);
		} },
	{ "Cassette.PolarityModeNormal",
		[] { g_sim.GetCassette().SetPolarityMode(kATCassettePolarityMode_Normal); } },
	{ "Cassette.PolarityModeInverted",
		[] { g_sim.GetCassette().SetPolarityMode(kATCassettePolarityMode_Inverted); } },
	{ "Cassette.DirectSenseNormal",
		[] { g_sim.GetCassette().SetDirectSenseMode(ATCassetteDirectSenseMode::Normal); } },
	{ "Cassette.DirectSenseLowSpeed",
		[] { g_sim.GetCassette().SetDirectSenseMode(ATCassetteDirectSenseMode::LowSpeed); } },
	{ "Cassette.DirectSenseHighSpeed",
		[] { g_sim.GetCassette().SetDirectSenseMode(ATCassetteDirectSenseMode::HighSpeed); } },
	{ "Cassette.DirectSenseMaxSpeed",
		[] { g_sim.GetCassette().SetDirectSenseMode(ATCassetteDirectSenseMode::MaxSpeed); } },
	{ "Cassette.ToggleTurboPrefilter",
		[] {
			auto& cas = g_sim.GetCassette();
			cas.SetTurboDecodeAlgorithm(
				cas.GetTurboDecodeAlgorithm() == ATCassetteTurboDecodeAlgorithm::SlopeNoFilter
					? ATCassetteTurboDecodeAlgorithm::SlopeFilter
					: ATCassetteTurboDecodeAlgorithm::SlopeNoFilter);
		} },
	{ "Cassette.TurboDecoderSlopeNoFilter",
		[] { g_sim.GetCassette().SetTurboDecodeAlgorithm(ATCassetteTurboDecodeAlgorithm::SlopeNoFilter); } },
	{ "Cassette.TurboDecoderSlopeFilter",
		[] { g_sim.GetCassette().SetTurboDecodeAlgorithm(ATCassetteTurboDecodeAlgorithm::SlopeFilter); } },
	{ "Cassette.TurboDecoderPeakFilter",
		[] { g_sim.GetCassette().SetTurboDecodeAlgorithm(ATCassetteTurboDecodeAlgorithm::PeakFilter); } },

	// =====================================================================
	// Disk (cmds.cpp) — quick access toggles also used by the Windows
	// quick bar. Keep the mutation behind the command manager so menu,
	// shortcut, custom-device, and overlay dispatch all share one path.
	// =====================================================================
	{ "Disk.ToggleSIOPatch",
		[] {
			if (ATNetplayGlue::IsSessionEngaged()) return;
			g_sim.SetDiskSIOPatchEnabled(!g_sim.IsDiskSIOPatchEnabled());
		}, IsNetplaySessionNotEngaged, [] { return ToChecked(g_sim.IsDiskSIOPatchEnabled()); } },

	// =====================================================================
	// View (cmdview.cpp) — display/filter/stretch/overscan toggles.
	// =====================================================================
	{ "View.NextFilterMode",
		[] {
			switch (ATUIGetDisplayFilterMode()) {
			case kATDisplayFilterMode_Point:        ATUISetDisplayFilterMode(kATDisplayFilterMode_Bilinear); break;
			case kATDisplayFilterMode_Bilinear:     ATUISetDisplayFilterMode(kATDisplayFilterMode_SharpBilinear); break;
			case kATDisplayFilterMode_SharpBilinear:ATUISetDisplayFilterMode(kATDisplayFilterMode_Bicubic); break;
			case kATDisplayFilterMode_Bicubic:      ATUISetDisplayFilterMode(kATDisplayFilterMode_AnySuitable); break;
			case kATDisplayFilterMode_AnySuitable:  ATUISetDisplayFilterMode(kATDisplayFilterMode_Point); break;
			}
		} },
	{ "View.FilterModePoint",         [] { ATUISetDisplayFilterMode(kATDisplayFilterMode_Point); } },
	{ "View.FilterModeBilinear",      [] { ATUISetDisplayFilterMode(kATDisplayFilterMode_Bilinear); } },
	{ "View.FilterModeSharpBilinear", [] { ATUISetDisplayFilterMode(kATDisplayFilterMode_SharpBilinear); } },
	{ "View.FilterModeBicubic",       [] { ATUISetDisplayFilterMode(kATDisplayFilterMode_Bicubic); } },
	{ "View.FilterModeDefault",       [] { ATUISetDisplayFilterMode(kATDisplayFilterMode_AnySuitable); } },
	{ "View.FilterSharpnessSofter",   [] { ATUISetViewFilterSharpness(-2); } },
	{ "View.FilterSharpnessSoft",     [] { ATUISetViewFilterSharpness(-1); } },
	{ "View.FilterSharpnessNormal",   [] { ATUISetViewFilterSharpness(0); } },
	{ "View.FilterSharpnessSharp",    [] { ATUISetViewFilterSharpness(+1); } },
	{ "View.FilterSharpnessSharper",  [] { ATUISetViewFilterSharpness(+2); } },
	{ "View.StretchFitToWindow",
		[] { ATUISetDisplayStretchMode(kATDisplayStretchMode_Unconstrained); } },
	{ "View.StretchPreserveAspectRatio",
		[] { ATUISetDisplayStretchMode(kATDisplayStretchMode_PreserveAspectRatio); } },
	{ "View.StretchSquarePixels",
		[] { ATUISetDisplayStretchMode(kATDisplayStretchMode_SquarePixels); } },
	{ "View.StretchSquarePixelsInt",
		[] { ATUISetDisplayStretchMode(kATDisplayStretchMode_Integral); } },
	{ "View.StretchPreserveAspectRatioInt",
		[] { ATUISetDisplayStretchMode(kATDisplayStretchMode_IntegralPreserveAspectRatio); } },
	{ "View.ToggleFPS",
		[] { ATUISetShowFPS(!ATUIGetShowFPS()); } },
	{ "View.ToggleIndicators",
		[] { ATUISetDisplayIndicators(!ATUIGetDisplayIndicators()); } },
	{ "View.ToggleIndicatorMargin",
		[] { ATUISetDisplayPadIndicators(!ATUIGetDisplayPadIndicators()); } },
	{ "View.ToggleAutoHidePointer",
		[] { ATUISetPointerAutoHide(!ATUIGetPointerAutoHide()); } },
	{ "View.ToggleConstrainPointerFullScreen",
		[] { ATUISetConstrainMouseFullScreen(!ATUIGetConstrainMouseFullScreen()); } },
	{ "View.ToggleTargetPointer",
		[] { ATUISetTargetPointerVisible(!ATUIGetTargetPointerVisible()); } },
	{ "View.TogglePadBounds",
		[] { ATUISetDrawPadBoundsEnabled(!ATUIGetDrawPadBoundsEnabled()); } },
	{ "View.TogglePadPointers",
		[] { ATUISetDrawPadPointersEnabled(!ATUIGetDrawPadPointersEnabled()); } },
	{ "View.ToggleQuickBar",
		[] { ATUISetQuickBarEnabled(!ATUIGetQuickBarEnabled()); }, nullptr, [] { return ToChecked(ATUIGetQuickBarEnabled()); } },
	{ "View.OverscanOSScreen",
		[] { SetOverscanMode(ATGTIAEmulator::kOverscanOSScreen); }, nullptr, [] { return QueryOverscanMode(ATGTIAEmulator::kOverscanOSScreen); } },
	{ "View.OverscanNormal",
		[] { SetOverscanMode(ATGTIAEmulator::kOverscanNormal); }, nullptr, [] { return QueryOverscanMode(ATGTIAEmulator::kOverscanNormal); } },
	{ "View.OverscanWidescreen",
		[] { SetOverscanMode(ATGTIAEmulator::kOverscanWidescreen); }, nullptr, [] { return QueryOverscanMode(ATGTIAEmulator::kOverscanWidescreen); } },
	{ "View.OverscanExtended",
		[] { SetOverscanMode(ATGTIAEmulator::kOverscanExtended); }, nullptr, [] { return QueryOverscanMode(ATGTIAEmulator::kOverscanExtended); } },
	{ "View.OverscanFull",
		[] { SetOverscanMode(ATGTIAEmulator::kOverscanFull); }, nullptr, [] { return QueryOverscanMode(ATGTIAEmulator::kOverscanFull); } },
	{ "View.ResetPan",
		[] { ATUISetDisplayPanOffset(vdfloat2{0.0f, 0.0f}); } },
	{ "View.ResetZoom",
		[] { ATUISetDisplayZoom(1.0f); } },
	{ "View.ResetViewFrame",
		[] { ATUISetDisplayPanOffset(vdfloat2{0.0f, 0.0f}); ATUISetDisplayZoom(1.0f); } },
	{ "View.PanZoomTool",
		[] { ATUIActivatePanZoomTool(); } },
	{ "View.VideoOutputNormal",
		[] { ATUISetAltViewEnabled(false); }, nullptr,
		[] { return ToRadioChecked(!ATUIGetAltViewEnabled()); } },
	{ "View.VideoOutputPrev", ATUISelectPrevAltOutput,
		ATUIIsAltOutputAvailable },
	{ "View.VideoOutputNext", ATUISelectNextAltOutput,
		ATUIIsAltOutputAvailable },
	{ "View.ToggleVideoOutputAutoswitching",
		[] { ATUISetAltViewAutoswitchingEnabled(
			!ATUIGetAltViewAutoswitchingEnabled()); },
		ATUIIsAltOutputAvailable,
		[] { return ToChecked(ATUIGetAltViewAutoswitchingEnabled()); } },
	{ "View.ToggleXEP80ViewAutoswitching",
		[] { ATUISetAltViewAutoswitchingEnabled(
			!ATUIGetAltViewAutoswitchingEnabled()); },
		ATUIIsAltOutputAvailable,
		[] { return ToChecked(ATUIGetAltViewAutoswitchingEnabled()); } },
	{ "View.ToggleXEP80View",
		[] { ATUIToggleAltOutput("xep80"); },
		[] {
			auto *manager = ATSDLGetVideoOutputManager();
			return manager && manager->GetOutputByName("xep80");
		},
		[] { return ToChecked(ATUIIsXEPViewEnabled()); } },

	// =====================================================================
	// Video (cmdsystem.cpp) — quick-bar and command-palette display modes.
	// =====================================================================
	{ "Video.ToggleFrameBlending",
		[] {
			auto& gtia = g_sim.GetGTIA();
			gtia.SetBlendModeEnabled(!gtia.IsBlendModeEnabled());
		}, nullptr, [] { return ToChecked(g_sim.GetGTIA().IsBlendModeEnabled()); } },
	{ "Video.ToggleScanlines",
		[] {
			auto& gtia = g_sim.GetGTIA();
			gtia.SetScanlinesEnabled(!gtia.AreScanlinesEnabled());
		}, nullptr, [] { return ToChecked(g_sim.GetGTIA().AreScanlinesEnabled()); } },
	{ "Video.ArtifactingNone",
		[] { SetArtifactingMode(ATArtifactMode::None); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::None); } },
	{ "Video.ArtifactingNTSC",
		[] { SetArtifactingMode(ATArtifactMode::NTSC); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::NTSC); } },
	{ "Video.ArtifactingNTSCHi",
		[] { SetArtifactingMode(ATArtifactMode::NTSCHi); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::NTSCHi); } },
	{ "Video.ArtifactingPAL",
		[] { SetArtifactingMode(ATArtifactMode::PAL); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::PAL); } },
	{ "Video.ArtifactingPALHi",
		[] { SetArtifactingMode(ATArtifactMode::PALHi); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::PALHi); } },
	{ "Video.ArtifactingAuto",
		[] { SetArtifactingMode(ATArtifactMode::Auto); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::Auto); } },
	{ "Video.ArtifactingAutoHi",
		[] { SetArtifactingMode(ATArtifactMode::AutoHi); }, nullptr, [] { return QueryArtifactingMode(ATArtifactMode::AutoHi); } },

	// =====================================================================
	// Input (cmdinput.cpp) — keyboard layout/mode commands.
	// =====================================================================
	{ "Input.KeyboardLayoutNatural",
		[] {
			if (g_kbdOpts.mLayoutMode != ATUIKeyboardOptions::kLM_Natural) {
				g_kbdOpts.mLayoutMode = ATUIKeyboardOptions::kLM_Natural;
				ATUIInitVirtualKeyMap(g_kbdOpts);
			}
		} },
	{ "Input.KeyboardLayoutDirect",
		[] {
			if (g_kbdOpts.mLayoutMode != ATUIKeyboardOptions::kLM_Raw) {
				g_kbdOpts.mLayoutMode = ATUIKeyboardOptions::kLM_Raw;
				ATUIInitVirtualKeyMap(g_kbdOpts);
			}
		} },
	{ "Input.KeyboardLayoutCustom",
		[] {
			if (g_kbdOpts.mLayoutMode != ATUIKeyboardOptions::kLM_Custom) {
				g_kbdOpts.mLayoutMode = ATUIKeyboardOptions::kLM_Custom;
				ATUIInitVirtualKeyMap(g_kbdOpts);
			}
		} },
	{ "Input.KeyboardModeCooked",
		[] { g_kbdOpts.mbRawKeys = false; g_kbdOpts.mbFullRawKeys = false; } },
	{ "Input.KeyboardModeRaw",
		[] { g_kbdOpts.mbRawKeys = true; g_kbdOpts.mbFullRawKeys = false; } },
	{ "Input.KeyboardModeFullScan",
		[] { g_kbdOpts.mbRawKeys = true; g_kbdOpts.mbFullRawKeys = true; } },
	{ "Input.KeyboardArrowModeDefault",
		[] {
			g_kbdOpts.mArrowKeyMode = ATUIKeyboardOptions::kAKM_InvertCtrl;
			ATUIInitVirtualKeyMap(g_kbdOpts);
		} },
	{ "Input.KeyboardArrowModeAutoCtrl",
		[] {
			g_kbdOpts.mArrowKeyMode = ATUIKeyboardOptions::kAKM_AutoCtrl;
			ATUIInitVirtualKeyMap(g_kbdOpts);
		} },
	{ "Input.KeyboardArrowModeRaw",
		[] {
			g_kbdOpts.mArrowKeyMode = ATUIKeyboardOptions::kAKM_DefaultCtrl;
			ATUIInitVirtualKeyMap(g_kbdOpts);
		} },
	{ "Input.ToggleAllowShiftOnReset",
		[] { g_kbdOpts.mbAllowShiftOnColdReset = !g_kbdOpts.mbAllowShiftOnColdReset; } },
	{ "Input.Toggle1200XLFunctionKeys",
		[] {
			g_kbdOpts.mbEnableFunctionKeys = !g_kbdOpts.mbEnableFunctionKeys;
			ATUIInitVirtualKeyMap(g_kbdOpts);
		} },
	{ "Input.ToggleAllowInputMapKeyboardOverlap",
		[] { g_kbdOpts.mbAllowInputMapOverlap = !g_kbdOpts.mbAllowInputMapOverlap; } },
	{ "Input.ToggleAllowInputMapKeyboardModifierOverlap",
		[] { g_kbdOpts.mbAllowInputMapModifierOverlap = !g_kbdOpts.mbAllowInputMapModifierOverlap; } },
	{ "Input.ToggleRawInputEnabled",
		[] { ATUISetRawInputEnabled(!ATUIGetRawInputEnabled()); } },
	{ "Input.ToggleImmediatePotUpdate",
		[] {
			ATPokeyEmulator& p = g_sim.GetPokey();
			p.SetImmediatePotUpdateEnabled(!p.IsImmediatePotUpdateEnabled());
		} },
	{ "Input.ToggleImmediateLightPenUpdate",
		[] {
			auto *lpp = g_sim.GetLightPenPort();
			lpp->SetImmediateUpdateEnabled(!lpp->GetImmediateUpdateEnabled());
		} },
	{ "Input.RecalibrateLightPen", ATUIRecalibrateLightPen },
	{ "Input.TogglePotNoise",
		[] { g_sim.SetPotNoiseEnabled(!g_sim.GetPotNoiseEnabled()); } },

	// =====================================================================
	// System (cmdsystem.cpp) — high-traffic toggles. Hardware/memory
	// mode switchers go through ATUISwitchHardwareMode/MemoryMode/
	// Kernel/Basic which already exist as real implementations in
	// stubs/uiaccessors_stubs.cpp.
	// =====================================================================
	{ "System.ColdResetComputerOnly",
		[] {
			auto doReset = []{
				if (!g_kbdOpts.mbAllowShiftOnColdReset)
					g_sim.GetPokey().SetShiftKeyState(false, true);
				g_sim.ColdResetComputerOnly();
				g_sim.Resume();
			};
			if (ATNetplayUI_TryConfirmResetEndsSession(
					"Cold Reset (Computer Only)", doReset))
				return;
			doReset();
		} },
	{ "System.TogglePauseWhenInactive",
		[] { ATUISetPauseWhenInactive(!ATUIGetPauseWhenInactive()); } },
	{ "System.ToggleWarpSpeed",
		[] {
			if (!IsNetplaySessionNotEngaged()) return;
			ATUISetTurbo(!ATUIGetTurbo());
		}, IsNetplaySessionNotEngaged, [] { return ToChecked(ATUIGetTurbo()); } },
	{ "System.ToggleFPPatch",
		[] { g_sim.SetFPPatchEnabled(!g_sim.IsFPPatchEnabled()); } },
	{ "System.ToggleKeyboardPresent",
		[] { g_sim.SetKeyboardPresent(!g_sim.IsKeyboardPresent()); } },
	{ "System.ToggleForcedSelfTest",
		[] { g_sim.SetForcedSelfTest(!g_sim.IsForcedSelfTest()); } },
	{ "System.ToggleMapRAM",
		[] { g_sim.SetMapRAMEnabled(!g_sim.IsMapRAMEnabled()); } },
	{ "System.ToggleUltimate1MB",
		[] { g_sim.SetUltimate1MBEnabled(!g_sim.IsUltimate1MBEnabled()); } },
	{ "System.ToggleFloatingIoBus",
		[] { g_sim.SetFloatingIoBusEnabled(!g_sim.IsFloatingIoBusEnabled()); } },
	{ "System.TogglePreserveExtRAM",
		[] { g_sim.SetPreserveExtRAMEnabled(!g_sim.IsPreserveExtRAMEnabled()); } },
	{ "System.ToggleMemoryRandomizationEXE",
		[] { g_sim.SetRandomFillEXEEnabled(!g_sim.IsRandomFillEXEEnabled()); } },
	{ "System.ToggleBASIC",
		[] {
			if (!g_sim.SupportsInternalBasic() || !IsNetplaySessionNotEngaged()) return;
			g_sim.SetBASICEnabled(!g_sim.IsBASICEnabled());
		},
		[] { return g_sim.SupportsInternalBasic() && IsNetplaySessionNotEngaged(); },
		[] { return ToChecked(g_sim.SupportsInternalBasic() && g_sim.IsBASICEnabled()); } },
	{ "System.ToggleFastBoot",
		[] { g_sim.SetFastBootEnabled(!g_sim.IsFastBootEnabled()); } },
	{ "System.ToggleRTime8",
		[] { g_sim.GetDeviceManager()->ToggleDevice("rtime8"); } },
	{ "System.SpeedMatchHardware",
		[] { ATUISetFrameRateMode(kATFrameRateMode_Hardware); } },
	{ "System.SpeedMatchBroadcast",
		[] { ATUISetFrameRateMode(kATFrameRateMode_Broadcast); } },
	{ "System.SpeedInteger",
		[] { ATUISetFrameRateMode(kATFrameRateMode_Integral); } },
	{ "System.SpeedToggleVSyncAdaptive",
		[] { ATUISetFrameRateVSyncAdaptive(!ATUIGetFrameRateVSyncAdaptive()); } },

	// Memory clear modes
	{ "System.MemoryClearModeZero",
		[] { g_sim.SetMemoryClearMode(kATMemoryClearMode_Zero); } },
	{ "System.MemoryClearModeRandom",
		[] { g_sim.SetMemoryClearMode(kATMemoryClearMode_Random); } },
	{ "System.MemoryClearModeDRAM1",
		[] { g_sim.SetMemoryClearMode(kATMemoryClearMode_DRAM1); } },
	{ "System.MemoryClearModeDRAM2",
		[] { g_sim.SetMemoryClearMode(kATMemoryClearMode_DRAM2); } },
	{ "System.MemoryClearModeDRAM3",
		[] { g_sim.SetMemoryClearMode(kATMemoryClearMode_DRAM3); } },

	// Hardware mode shortcuts (the ATUISwitchHardwareMode in
	// uiaccessors_stubs.cpp does the heavy lifting, including
	// auto-profile switching).
	{ "System.HardwareMode800",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_800, false); } },
	{ "System.HardwareMode800XL",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_800XL, false); } },
	{ "System.HardwareMode1200XL",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_1200XL, false); } },
	{ "System.HardwareModeXEGS",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_XEGS, false); } },
	{ "System.HardwareMode130XE",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_130XE, false); } },
	{ "System.HardwareMode5200",
		[] { ATUISwitchHardwareMode(nullptr, kATHardwareMode_5200, false); } },

	// Memory mode shortcuts
	{ "System.MemoryMode8K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_8K); } },
	{ "System.MemoryMode16K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_16K); } },
	{ "System.MemoryMode24K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_24K); } },
	{ "System.MemoryMode32K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_32K); } },
	{ "System.MemoryMode40K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_40K); } },
	{ "System.MemoryMode48K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_48K); } },
	{ "System.MemoryMode52K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_52K); } },
	{ "System.MemoryMode64K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_64K); } },
	{ "System.MemoryMode128K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_128K); } },
	{ "System.MemoryMode320K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_320K); } },
	{ "System.MemoryMode576K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_576K); } },
	{ "System.MemoryMode1088K",
		[] { ATUISwitchMemoryMode(nullptr, kATMemoryMode_1088K); } },

	// Video standard shortcuts
	{ "System.VideoStandardNTSC",
		[] { CmdSetVideoStandard(kATVideoStandard_NTSC); }, IsNetplaySessionNotEngaged, [] { return QueryVideoStandard(kATVideoStandard_NTSC); } },
	{ "System.VideoStandardPAL",
		[] { CmdSetVideoStandard(kATVideoStandard_PAL); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_PAL); } },
	{ "System.VideoStandardSECAM",
		[] { CmdSetVideoStandard(kATVideoStandard_SECAM); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_SECAM); } },
	{ "System.VideoStandardNTSC50",
		[] { CmdSetVideoStandard(kATVideoStandard_NTSC50); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_NTSC50); } },
	{ "System.VideoStandardPAL60",
		[] { CmdSetVideoStandard(kATVideoStandard_PAL60); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_PAL60); } },
	{ "Video.StandardNTSC",
		[] { CmdSetVideoStandard(kATVideoStandard_NTSC); }, IsNetplaySessionNotEngaged, [] { return QueryVideoStandard(kATVideoStandard_NTSC); } },
	{ "Video.StandardPAL",
		[] { CmdSetVideoStandard(kATVideoStandard_PAL); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_PAL); } },
	{ "Video.StandardSECAM",
		[] { CmdSetVideoStandard(kATVideoStandard_SECAM); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_SECAM); } },
	{ "Video.StandardNTSC50",
		[] { CmdSetVideoStandard(kATVideoStandard_NTSC50); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_NTSC50); } },
	{ "Video.StandardPAL60",
		[] { CmdSetVideoStandard(kATVideoStandard_PAL60); }, CanChangeVideoStandard, [] { return QueryVideoStandard(kATVideoStandard_PAL60); } },

	// =====================================================================
	// Debug (cmddebug.cpp) — debugger option/mode commands that map
	// directly to portable debugger or simulator state.
	// =====================================================================
	{ "Debug.ToggleBreakAtExeRun",
		[] {
			if (IATDebugger *dbg = ATGetDebugger())
				dbg->SetBreakOnEXERunAddrEnabled(!dbg->IsBreakOnEXERunAddrEnabled());
		}, nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToChecked(dbg && dbg->IsBreakOnEXERunAddrEnabled());
		} },
	{ "Debug.ToggleAutoReloadRoms",
		[] { g_sim.SetROMAutoReloadEnabled(!g_sim.IsROMAutoReloadEnabled()); },
		nullptr, [] { return ToChecked(g_sim.IsROMAutoReloadEnabled()); } },
	{ "Debug.ToggleAutoLoadKernelSymbols",
		[] { g_sim.SetAutoLoadKernelSymbolsEnabled(!g_sim.IsAutoLoadKernelSymbolsEnabled()); },
		nullptr, [] { return ToChecked(g_sim.IsAutoLoadKernelSymbolsEnabled()); } },
	{ "Debug.ToggleAutoLoadSystemSymbols",
		[] {
			if (IATDebugger *dbg = ATGetDebugger())
				dbg->SetAutoLoadSystemSymbols(!dbg->IsAutoLoadSystemSymbolsEnabled());
		}, nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToChecked(dbg && dbg->IsAutoLoadSystemSymbolsEnabled());
		} },
	{ "Debug.ToggleDebugLink",
		[] {
			if (IATDebugger *dbg = ATGetDebugger())
				dbg->SetDebugLinkEnabled(!dbg->GetDebugLinkEnabled());
		}, nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToChecked(dbg && dbg->GetDebugLinkEnabled());
		} },
	{ "Debug.PreStartSymbolLoadDisabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(false, ATDebuggerSymbolLoadMode::Disabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(false) == ATDebuggerSymbolLoadMode::Disabled);
		} },
	{ "Debug.PreStartSymbolLoadDeferred",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(false, ATDebuggerSymbolLoadMode::Deferred); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(false) == ATDebuggerSymbolLoadMode::Deferred);
		} },
	{ "Debug.PreStartSymbolLoadEnabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(false, ATDebuggerSymbolLoadMode::Enabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(false) == ATDebuggerSymbolLoadMode::Enabled);
		} },
	{ "Debug.PostStartSymbolLoadDisabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(true, ATDebuggerSymbolLoadMode::Disabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(true) == ATDebuggerSymbolLoadMode::Disabled);
		} },
	{ "Debug.PostStartSymbolLoadDeferred",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(true, ATDebuggerSymbolLoadMode::Deferred); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(true) == ATDebuggerSymbolLoadMode::Deferred);
		} },
	{ "Debug.PostStartSymbolLoadEnabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetSymbolLoadMode(true, ATDebuggerSymbolLoadMode::Enabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetSymbolLoadMode(true) == ATDebuggerSymbolLoadMode::Enabled);
		} },
	{ "Debug.ScriptAutoLoadDisabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetScriptAutoLoadMode(ATDebuggerScriptAutoLoadMode::Disabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetScriptAutoLoadMode() == ATDebuggerScriptAutoLoadMode::Disabled);
		} },
	{ "Debug.ScriptAutoLoadAskToLoad",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetScriptAutoLoadMode(ATDebuggerScriptAutoLoadMode::AskToLoad); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetScriptAutoLoadMode() == ATDebuggerScriptAutoLoadMode::AskToLoad);
		} },
	{ "Debug.ScriptAutoLoadEnabled",
		[] { if (IATDebugger *dbg = ATGetDebugger()) dbg->SetScriptAutoLoadMode(ATDebuggerScriptAutoLoadMode::Enabled); },
		nullptr, [] {
			IATDebugger *dbg = ATGetDebugger();
			return ToRadioChecked(dbg && dbg->GetScriptAutoLoadMode() == ATDebuggerScriptAutoLoadMode::Enabled);
		} },

	// =====================================================================
	// Cart (cmdcart.cpp) — detach. Attach commands route to the ImGui
	// cart picker which is opened from the File menu; this only needs
	// to expose the detach so VM scripts and accelerators can drop the
	// current cart without UI interaction.
	// =====================================================================
	{ "Cart.Detach",
		[] { g_sim.LoadCartridge(0, nullptr, (ATCartLoadContext *)nullptr); },
		IsCart0Attached },
	{ "Cart.DetachSecond",
		[] { g_sim.LoadCartridge(1, nullptr, (ATCartLoadContext *)nullptr); },
		IsCart1Attached },

	// =====================================================================
	// Help (cmds.cpp) — URL launchers via SDL_OpenURL.
	// =====================================================================
	{ "Help.Online",
		[] { SDL_OpenURL("http://www.virtualdub.org/altirra.html"); } },
};

// =========================================================================
// Original SDL3 command table (display/global/debugger context)
// =========================================================================

extern void ATUIShowStateFileDialog(SDL_Window *window, bool save);
extern ATUIState g_uiState;

static const ATUICommand kSDL3Commands[] = {
	// User-requested search surface for existing menu-only actions.
	{ "File.SaveState", [] { ATUIShowStateFileDialog(g_pWindow, true); }, IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "File.LoadState", [] { ATUIShowStateFileDialog(g_pWindow, false); }, IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "File.QuickSaveState", ATUIQuickSaveState, IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "File.QuickLoadState", ATUIQuickLoadState, [] { return IsNetplaySessionNotEngaged() && ATUIHasQuickSaveState(); }, nullptr, nullptr },
	{ "File.GameLibrary", [] { g_uiState.showGameLibrary = true; }, nullptr, nullptr, nullptr },
	{ "System.Profiles", [] { g_uiState.showProfiles = true; }, IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "UI.GlobalSearch", ATUIOpenGlobalSearch, nullptr, nullptr, nullptr },
	{ "Record.RecordRawAudio", [] { ATUIRecordRawAudio(g_pWindow); }, [] { return !ATUIIsRecording(); }, nullptr, nullptr },
	{ "Record.RecordAudio", [] { ATUIRecordAudio(g_pWindow); }, [] { return !ATUIIsRecording(); }, nullptr, nullptr },
	{ "Record.RecordSAPTypeR", [] { ATUIRecordSAP(g_pWindow); }, [] { return !ATUIIsRecording(); }, nullptr, nullptr },
	{ "Record.RecordVGM", [] { ATUIRecordVGM(g_pWindow); }, [] { return !ATUIIsRecording(); }, nullptr, nullptr },
	{ "Record.RecordVideo", ATUIShowVideoRecordingDialog, [] { return !ATUIIsRecording(); }, nullptr, nullptr },
	{ "Record.StopRecording", ATUIStopRecording, ATUIIsRecording, nullptr, nullptr },
	{ "Record.PauseResumeRecording", ATUIToggleRecordingPause, ATUIIsVideoRecording, nullptr, nullptr },
	// Display context
	{ "System.PulseWarpOn",            CmdPulseWarpOn,          nullptr, nullptr, nullptr },
	{ "System.PulseWarpOff",           CmdPulseWarpOff,         nullptr, nullptr, nullptr },
	{ "Input.CycleQuickMaps",          CmdCycleQuickMaps,       TestInputManagerAvailable, nullptr, nullptr },
	{ "Input.SelectQuickMapNone",      [] { CmdSelectQuickMap(kATInputControllerType_None); },     TestSelectQuickMapNone,     QuerySelectQuickMapNone,     nullptr },
	{ "Input.SelectQuickMapJoystick",  [] { CmdSelectQuickMap(kATInputControllerType_Joystick); }, TestSelectQuickMapJoystick, QuerySelectQuickMapJoystick, nullptr },
	{ "Input.SelectQuickMapPaddle",    [] { CmdSelectQuickMap(kATInputControllerType_Paddle); },   TestSelectQuickMapPaddle,   QuerySelectQuickMapPaddle,   nullptr },
	DeviceButtonCommand<kATDeviceButton_BlackBoxDumpScreen, PressDeviceButton>("Console.BlackBoxDumpScreen"),
	DeviceButtonCommand<kATDeviceButton_BlackBoxMenu, PressDeviceButton>("Console.BlackBoxMenu"),
	DeviceButtonCommand<kATDeviceButton_IDEPlus2SwitchDisks, PressDeviceButton>("Console.IDEPlus2SwitchDisks"),
	DeviceButtonCommand<kATDeviceButton_IDEPlus2WriteProtect, PressDeviceButton>("Console.IDEPlus2WriteProtect"),
	DeviceButtonCommand<kATDeviceButton_IDEPlus2SDX, PressDeviceButton>("Console.IDEPlus2SDX"),
	DeviceButtonCommand<kATDeviceButton_IndusGTError, ATUIPressReleaseDeviceButton>("Console.IndusGTError"),
	DeviceButtonCommand<kATDeviceButton_IndusGTId, ATUIPressReleaseDeviceButton>("Console.IndusGTId"),
	DeviceButtonCommand<kATDeviceButton_IndusGTTrack, ATUIPressReleaseDeviceButton>("Console.IndusGTTrack"),
	DeviceButtonCommand<kATDeviceButton_IndusGTBootCPM, PressDeviceButton>("Console.IndusGTBootCPM"),
	DeviceButtonCommand<kATDeviceButton_IndusGTChangeDensity, PressDeviceButton>("Console.IndusGTChangeDensity"),
	DeviceButtonCommand<kATDeviceButton_HappySlow, ATUIToggleDeviceButton>("Console.HappyToggleFastSlow"),
	DeviceButtonCommand<kATDeviceButton_HappyWPEnable, ATUIToggleDeviceButton>("Console.HappyToggleWriteProtect"),
	DeviceButtonCommand<kATDeviceButton_HappyWPDisable, ATUIToggleDeviceButton>("Console.HappyToggleWriteEnable"),
	DeviceButtonCommand<kATDeviceButton_ATR8000Reset, ATUIPressReleaseDeviceButton>("Console.ATR8000Reset"),
	DeviceButtonCommand<kATDeviceButton_XELCFSwap, ATUIPressReleaseDeviceButton>("Console.XELCFSwap"),
	DeviceButtonCommand<kATDeviceButton_CloseFiles, ATUIPressReleaseDeviceButton>("Console.CloseFiles"),
	DeviceButtonCommand<kATDeviceButton_CloseNetworkConnections, ATUIPressReleaseDeviceButton>("Console.CloseNetworkConnections"),
	{ "Console.HoldKeys",              CmdHoldKeys,             nullptr, nullptr, nullptr },
	{ "System.WarmReset",              CmdWarmReset,             nullptr, nullptr, nullptr },
	{ "System.ColdReset",              CmdColdReset,             nullptr, nullptr, nullptr },
	{ "Video.ToggleStandardNTSCPAL",   CmdToggleNTSCPAL,       CanChangeVideoStandard, nullptr, nullptr },
	{ "View.NextANTICVisMode",         CmdNextANTICVisMode,     nullptr, nullptr, nullptr },
	{ "View.NextGTIAVisMode",          CmdNextGTIAVisMode,      nullptr, nullptr, nullptr },
	{ "System.TogglePause",            CmdTogglePause,          IsNetplayNotLockstepping, [] { return ToChecked(g_sim.IsPaused()); }, nullptr },
	{ "Netplay.OpenEmotePicker",       CmdOpenEmotePicker,      nullptr, nullptr, nullptr },
	{ "Input.CaptureMouse", CmdCaptureMouse, IsMouseMapped,
		[] { return ToChecked(ATUIIsMouseCaptured()); }, nullptr },
	{ "Input.ToggleAutoCaptureMouse",
		[] { ATUISetMouseAutoCapture(!ATUIGetMouseAutoCapture()); },
		IsMouseMapped, [] { return ToChecked(ATUIGetMouseAutoCapture()); }, nullptr },
	{ "View.ToggleFullScreen",         CmdToggleFullScreen,     nullptr, [] { return ToChecked(IsFullscreen()); }, nullptr },
	{ "System.ToggleSlowMotion",       CmdToggleSlowMotion,     IsNetplaySessionNotEngaged, [] { return ToChecked(ATUIGetSlowMotion()); }, nullptr },
	{ "Audio.ToggleChannel1",          CmdToggleChannel1,       nullptr, nullptr, nullptr },
	{ "Audio.ToggleChannel2",          CmdToggleChannel2,       nullptr, nullptr, nullptr },
	{ "Audio.ToggleChannel3",          CmdToggleChannel3,       nullptr, nullptr, nullptr },
	{ "Audio.ToggleChannel4",          CmdToggleChannel4,       nullptr, nullptr, nullptr },
	{ "Edit.PasteText",                CmdPasteText,            ATUIClipIsTextAvailable, nullptr, nullptr },
	{ "Edit.SaveFrame",                CmdSaveFrame,            nullptr, nullptr, nullptr },
	{ "Edit.SaveFrameTrueAspect",      CmdSaveFrameTrueAspect,  nullptr, nullptr, nullptr },
	{ "Edit.CopyText",                 CmdCopyText,             nullptr, nullptr, nullptr },
	{ "Edit.CopyFrame",                CmdCopyFrame,            nullptr, nullptr, nullptr },
	{ "Edit.CopyFrameTrueAspect",      CmdCopyFrameTrueAspect,  nullptr, nullptr, nullptr },
	{ "Edit.SelectAll",                CmdSelectAll,            nullptr, nullptr, nullptr },
	{ "Edit.Deselect",                 CmdDeselect,             nullptr, nullptr, nullptr },
	{ "Edit.ShowSuggestions",          CmdShowSuggestions,            nullptr, nullptr, nullptr },
	{ "Edit.ToggleAutoShowSuggestions", CmdToggleAutoShowSuggestions, nullptr, TestAutoShowSuggestionsChecked, nullptr },

	// Global context
	{ "File.BootImage",                CmdBootImage,            IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "File.OpenImage",                CmdOpenImage,            IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "Debug.OpenSourceFile",          CmdOpenSourceFile,       nullptr, nullptr, nullptr },
	{ "Debug.OpenSourceFileList",      CmdDebugOpenSourceFileList, nullptr, nullptr, nullptr },
	{ "Debug.ToggleDebugger",          CmdDebugToggleDebugger,  nullptr, [] { return ToChecked(ATUIDebuggerIsOpen()); }, nullptr },
	{ "Disk.DrivesDialog",             CmdDrivesDialog,         nullptr, nullptr, nullptr },
	{ "System.Configure",              CmdConfigure,            IsNetplaySessionNotEngaged, nullptr, nullptr },
	{ "Cheat.CheatDialog",             CmdCheatDialog,          nullptr, nullptr, nullptr },
	{ "Debug.RunStop",                 CmdDebugRunStop,         IsNetplayNotLockstepping, nullptr, nullptr },
	{ "Debug.StepInto",                CmdDebugStepInto,        TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.StepOver",                CmdDebugStepOver,        TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.StepOut",                 CmdDebugStepOut,         TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.RunToEndOfFrame",         CmdDebugRunToEndOfFrame, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.RunToVBlank",             CmdDebugRunToVBlank,     TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.CustomCommand1",          CmdDebugCustomCommand<'1'>, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.CustomCommand2",          CmdDebugCustomCommand<'2'>, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.CustomCommand3",          CmdDebugCustomCommand<'3'>, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.CustomCommand4",          CmdDebugCustomCommand<'4'>, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.CustomCommand5",          CmdDebugCustomCommand<'5'>, TestDebuggerPaused, nullptr, nullptr },
	{ "Debug.Break",                   CmdDebugBreak,           TestDebuggerRunning, nullptr, nullptr },
	{ "Pane.Display",                  CmdPaneDisplay,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Console",                  CmdPaneConsole,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Registers",                CmdPaneRegisters,        TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Disassembly",              CmdPaneDisassembly,      TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.CallStack",                CmdPaneCallStack,        TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.History",                  CmdPaneHistory,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Memory1",                  CmdPaneMemory1,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Memory2",                  CmdPaneMemory2,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Memory3",                  CmdPaneMemory3,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Memory4",                  CmdPaneMemory4,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Watch1",                   CmdPaneWatch1,           TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Watch2",                   CmdPaneWatch2,           TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Watch3",                   CmdPaneWatch3,           TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Watch4",                   CmdPaneWatch4,           TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Breakpoints",              CmdPaneBreakpoints,      TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.Targets",                  CmdPaneTargets,          TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.DebugDisplay",             CmdPaneDebugDisplay,     TestDebuggerOpen, nullptr, nullptr },
	{ "Pane.PrinterOutput",            CmdPanePrinterOutput,    nullptr, nullptr, nullptr },
	{ "Pane.ProfileView",              CmdPaneProfileView,      TestDebuggerOpen, nullptr, nullptr },

	// Debugger context
	{ "Debug.Run",                     CmdDebugRun,             TestDebuggerNotRunning, nullptr, nullptr },
	{ "Debug.ToggleBreakpoint",        CmdDebugToggleBreakpoint, TestDebuggerOpen, nullptr, nullptr },
	{ "Debug.NewBreakpoint",           CmdDebugNewBreakpoint,   TestDebuggerOpen, nullptr, nullptr },
	{ "Debug.VerifierDialog",          CmdDebugVerifierDialog,  nullptr, [] { return ToChecked(g_sim.IsVerifierEnabled()); }, nullptr },
	{ "Debug.ShowTraceViewer",         CmdDebugShowTraceViewer, nullptr, nullptr, nullptr },
	{ "Debug.ChangeFontDialog",        CmdDebugChangeFontDialog, nullptr, nullptr, nullptr },
	{ "Tools.DiskEditor",                ATUIRequestDiskEditor,   nullptr, nullptr, nullptr },
	{ "Help.ExportDebuggerHelp",       ATUIExportDebugHelp,     nullptr, nullptr, nullptr },
};

void ATUIInitSDL3Commands() {
	g_ATUICommandMgr.RegisterCommands(kSDL3Commands, vdcountof(kSDL3Commands));
	g_ATUICommandMgr.RegisterCommands(kSDL3CommandsExtra, vdcountof(kSDL3CommandsExtra));
}
