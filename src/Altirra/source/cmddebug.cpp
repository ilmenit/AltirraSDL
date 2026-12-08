//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2009-2015 Avery Lee
//
//	This program is free software; you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation; either version 2 of the License, or
//	(at your option) any later version.
//
//	This program is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License
//	along with this program; if not, write to the Free Software
//	Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

#include <stdafx.h>
#include <vd2/system/constexpr.h>
#include <vd2/system/error.h>
#include <vd2/Dita/services.h>
#include "console.h"
#include "debugger.h"
#include "simulator.h"
#include "trace.h"
#include "uiaccessors.h"
#include "cmdhelpers.h"

extern ATSimulator g_sim;

void ATUIShowDialogDebugFont(VDGUIHandle hParent);
void ATUIShowDialogVerifier(VDGUIHandle h, ATSimulator& sim);
void ATUIShowDialogNewBreakpoint();

void OnCommandDebuggerOpenSourceFile() {
	VDStringW fn(VDGetLoadFileName("src "_vdfcctypeid, ATUIGetNewPopupOwner(), L"Load source file", L"All files (*.*)\0*.*\0", NULL));

	if (!fn.empty()) {
		ATOpenSourceWindow(fn.c_str());
	}
}

void OnCommandDebuggerOpenSourceFileList() {
	ATUIShowSourceListDialog();
}

void OnCommandDebuggerToggleBreakAtExeRun() {
	IATDebugger *dbg = ATGetDebugger();

	dbg->SetBreakOnEXERunAddrEnabled(!dbg->IsBreakOnEXERunAddrEnabled());
}

void OnCommandDebugToggleAutoReloadRoms() {
	g_sim.SetROMAutoReloadEnabled(!g_sim.IsROMAutoReloadEnabled());
}

void OnCommandDebugToggleAutoLoadKernelSymbols() {
	g_sim.SetAutoLoadKernelSymbolsEnabled(!g_sim.IsAutoLoadKernelSymbolsEnabled());
}

void OnCommandDebugToggleAutoLoadSystemSymbols() {
	IATDebugger *dbg = ATGetDebugger();

	dbg->SetAutoLoadSystemSymbols(!dbg->IsAutoLoadSystemSymbolsEnabled());
}

void OnCommandDebugChangeFontDialog() {
	ATUIShowDialogDebugFont(ATUIGetNewPopupOwner());
}

void OnCommandDebugToggleDebugger() {
	if (ATIsDebugConsoleActive()) {
		ATCloseConsole();
	} else
		ATOpenConsole();
}

void OnCommandDebugRun() {
	ATGetDebugger()->Run(kATDebugSrcMode_Same);
}

void OnCommandDebugBreak() {
	ATOpenConsole();
	ATGetDebugger()->Break();
}

void OnCommandDebugRunStop() {
	if (g_sim.IsRunning() || ATGetDebugger()->AreCommandsQueued())
		OnCommandDebugBreak();
	else
		OnCommandDebugRun();
}

ATDebugSrcMode ATUIGetDebugSrcMode() {
	ATDebugSrcMode mode = kATDebugSrcMode_Same;

	const uint32 activePaneId = ATUIGetActivePaneId();

	if (activePaneId == kATUIPaneId_Disassembly)
		mode = kATDebugSrcMode_Disasm;

	if (activePaneId >= kATUIPaneId_Source)
		mode = kATDebugSrcMode_Source;

	return mode;
}

void OnCommandDebugStepInto() {
	IATUIDebuggerPane *dbgp = ATUIGetActivePaneAs<IATUIDebuggerPane>();

	if (!dbgp || !dbgp->OnPaneCommand(kATUIPaneCommandId_DebugStepInto)) {
		try {
			ATGetDebugger()->StepInto(ATUIGetDebugSrcMode());
		} catch(const MyError& e) {
			ATConsolePrintf("%s\n", e.c_str());
		}
	}
}

void OnCommandDebugStepOut() {
	IATUIDebuggerPane *dbgp = ATUIGetActivePaneAs<IATUIDebuggerPane>();

	if (!dbgp || !dbgp->OnPaneCommand(kATUIPaneCommandId_DebugStepOut)) {
		try {
			ATGetDebugger()->StepOut(ATUIGetDebugSrcMode());
		} catch(const MyError& e) {
			ATConsolePrintf("%s\n", e.c_str());
		}
	}
}

void OnCommandDebugStepOver() {
	IATUIDebuggerPane *dbgp = ATUIGetActivePaneAs<IATUIDebuggerPane>();

	if (!dbgp || !dbgp->OnPaneCommand(kATUIPaneCommandId_DebugStepOver)) {
		try {
			ATGetDebugger()->StepOver(ATUIGetDebugSrcMode());
		} catch(const MyError& e) {
			ATConsolePrintf("%s\n", e.c_str());
		}
	}
}

void ATUIOnCommandDebugRunToEndOfFrame() {
	try {
		ATGetDebugger()->RunToEndOfFrame();
	} catch(const MyError& e) {
		ATConsolePrintf("%s\n", e.c_str());
	}
}

void ATUIOnCommandDebugRunToVBlank() {
	try {
		ATGetDebugger()->RunToVBI();
	} catch(const MyError& e) {
		ATConsolePrintf("%s\n", e.c_str());
	}
}

void OnCommandDebugNewBreakpoint() {
	ATUIShowDialogNewBreakpoint();
}

void OnCommandDebugToggleBreakpoint() {
	IATUIDebuggerPane *dbgp = ATUIGetActivePaneAs<IATUIDebuggerPane>();

	if (dbgp) {
		try {
			dbgp->OnPaneCommand(kATUIPaneCommandId_DebugToggleBreakpoint);
		} catch(const MyError& e) {
			ATConsolePrintf("%s\n", e.c_str());
		}
	}
}

void OnCommandDebugVerifierDialog() {
	ATUIShowDialogVerifier(ATUIGetNewPopupOwner(), g_sim);
}

class ATTraceCollection;
extern void ATUIOpenTraceViewer(VDGUIHandle h, ATTraceCollection *collection);

void OnCommandDebugShowTraceViewer() {
	ATUIOpenTraceViewer(nullptr, g_sim.GetTraceCollection());
}

void ATUIOnCommandDebugCustomCommand(const char *cmd) {
	try {
		ATGetDebugger()->QueueCommand(cmd, false);
	} catch(const MyError& e) {
		ATConsolePrintf("%s\n", e.c_str());
	}
}

template<VDCxLiteralString T_Cmd>
void ATUIOnCommandDebugCustomCommand() {
	ATUIOnCommandDebugCustomCommand(T_Cmd.c_str());
}

namespace ATCommands {
	bool IsNotRunning() {
		return !g_sim.IsRunning();
	}

	bool IsDebuggerEnabledNotRunning() {
		return IsDebuggerEnabled() && IsNotRunning();
	}

	bool IsBreakAtExeRunAddrEnabled() {
		return ATGetDebugger()->IsBreakOnEXERunAddrEnabled();
	}

	template<bool T_PreStart, ATDebuggerSymbolLoadMode T_Mode>
	constexpr ATUICommand MakeSymbolLoadCommand(const char *name) {
		return ATUICommand {
			name,
			[] {
				ATGetDebugger()->SetSymbolLoadMode(T_PreStart, T_Mode);
			},
			nullptr,
			[] {
				return ToRadio(ATGetDebugger()->GetSymbolLoadMode(T_PreStart) == T_Mode);
			},
			nullptr
		};
	}

	template<ATDebuggerScriptAutoLoadMode T_Mode>
	constexpr ATUICommand MakeScriptLoadCommand(const char *name) {
		return ATUICommand {
			name,
			[] {
				ATGetDebugger()->SetScriptAutoLoadMode(T_Mode);
			},
			nullptr,
			[] {
				return ToRadio(ATGetDebugger()->GetScriptAutoLoadMode() == T_Mode);
			},
			nullptr
		};
	}

	static constexpr ATUICommand kATCommandsDebug[] = {
		{ "Debug.OpenSourceFile", OnCommandDebuggerOpenSourceFile, nullptr },
		{ "Debug.OpenSourceFileList", OnCommandDebuggerOpenSourceFileList, nullptr },
		{ "Debug.ToggleBreakAtExeRun", OnCommandDebuggerToggleBreakAtExeRun, nullptr, CheckedIf<IsBreakAtExeRunAddrEnabled> },

		{ "Debug.ToggleAutoReloadRoms", OnCommandDebugToggleAutoReloadRoms, nullptr, [] { return ToChecked(g_sim.IsROMAutoReloadEnabled()); } },
		{ "Debug.ToggleAutoLoadKernelSymbols", OnCommandDebugToggleAutoLoadKernelSymbols, nullptr, [] { return ToChecked(g_sim.IsAutoLoadKernelSymbolsEnabled()); } },
		{ "Debug.ToggleAutoLoadSystemSymbols", OnCommandDebugToggleAutoLoadSystemSymbols, nullptr, [] { return ToChecked(ATGetDebugger()->IsAutoLoadSystemSymbolsEnabled()); } },

		MakeSymbolLoadCommand<false, ATDebuggerSymbolLoadMode::Disabled>("Debug.PreStartSymbolLoadDisabled"),
		MakeSymbolLoadCommand<false, ATDebuggerSymbolLoadMode::Deferred>("Debug.PreStartSymbolLoadDeferred"),
		MakeSymbolLoadCommand<false, ATDebuggerSymbolLoadMode::Enabled>("Debug.PreStartSymbolLoadEnabled"),
		MakeSymbolLoadCommand<true, ATDebuggerSymbolLoadMode::Disabled>("Debug.PostStartSymbolLoadDisabled"),
		MakeSymbolLoadCommand<true, ATDebuggerSymbolLoadMode::Deferred>("Debug.PostStartSymbolLoadDeferred"),
		MakeSymbolLoadCommand<true, ATDebuggerSymbolLoadMode::Enabled>("Debug.PostStartSymbolLoadEnabled"),

		MakeScriptLoadCommand<ATDebuggerScriptAutoLoadMode::Disabled>("Debug.ScriptAutoLoadDisabled"),
		MakeScriptLoadCommand<ATDebuggerScriptAutoLoadMode::AskToLoad>("Debug.ScriptAutoLoadAskToLoad"),
		MakeScriptLoadCommand<ATDebuggerScriptAutoLoadMode::Enabled>("Debug.ScriptAutoLoadEnabled"),

		{ "Debug.ToggleDebugLink",
			[] { IATDebugger& d = *ATGetDebugger(); d.SetDebugLinkEnabled(!d.GetDebugLinkEnabled()); },
			nullptr,
			[] { return ToChecked(ATGetDebugger()->GetDebugLinkEnabled()); }
		},

		{ "Debug.ChangeFontDialog", OnCommandDebugChangeFontDialog },
		{ "Debug.ToggleDebugger", OnCommandDebugToggleDebugger, nullptr, CheckedIf<IsDebuggerEnabled> },
		{ "Debug.Run", OnCommandDebugRun, IsNotRunning },
		{ "Debug.Break", OnCommandDebugBreak, IsDebuggerRunning },
		{ "Debug.RunStop", OnCommandDebugRunStop },
		{ "Debug.StepInto", OnCommandDebugStepInto, IsDebuggerEnabledNotRunning },
		{ "Debug.StepOut", OnCommandDebugStepOut, IsDebuggerEnabledNotRunning },
		{ "Debug.StepOver", OnCommandDebugStepOver, IsDebuggerEnabledNotRunning },
		{ "Debug.RunToEndOfFrame", ATUIOnCommandDebugRunToEndOfFrame, IsDebuggerEnabledNotRunning },
		{ "Debug.RunToVBlank", ATUIOnCommandDebugRunToVBlank, IsDebuggerEnabledNotRunning },
		{ "Debug.NewBreakpoint", OnCommandDebugNewBreakpoint, IsDebuggerEnabled },
		{ "Debug.ToggleBreakpoint", OnCommandDebugToggleBreakpoint, IsDebuggerEnabled },
		{ "Debug.VerifierDialog", OnCommandDebugVerifierDialog, nullptr, [] { return ToChecked(g_sim.IsVerifierEnabled()); } },
		{ "Debug.ShowTraceViewer", OnCommandDebugShowTraceViewer },

		{ "Debug.CustomCommand1", ATUIOnCommandDebugCustomCommand<".customcmd1">, IsDebuggerEnabledNotRunning },
		{ "Debug.CustomCommand2", ATUIOnCommandDebugCustomCommand<".customcmd2">, IsDebuggerEnabledNotRunning },
		{ "Debug.CustomCommand3", ATUIOnCommandDebugCustomCommand<".customcmd3">, IsDebuggerEnabledNotRunning },
		{ "Debug.CustomCommand4", ATUIOnCommandDebugCustomCommand<".customcmd4">, IsDebuggerEnabledNotRunning },
		{ "Debug.CustomCommand5", ATUIOnCommandDebugCustomCommand<".customcmd5">, IsDebuggerEnabledNotRunning },
	};
}

void ATUIInitCommandMappingsDebug(ATUICommandManager& cmdMgr) {
	using namespace ATCommands;

	cmdMgr.RegisterCommands(kATCommandsDebug, vdcountof(kATCommandsDebug));
}
