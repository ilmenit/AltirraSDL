//	AltirraSDL - Debug menu
//	Split out of ui_menus.cpp (Phase 2c).

#include <stdafx.h>
#include <at/atui/uicommandmanager.h>
#include <imgui.h>
#include <vd2/system/vdtypes.h>

#include <SDL3/SDL.h>

#include "ui_main.h"
#include "ui_debugger.h"
#include "ui_menus_internal.h"
#include "simulator.h"
#include "debugger.h"
#include "console.h"
#include "uitypes.h"
#include "uiaccessors.h"
#include "accel_sdl3.h"

extern ATSimulator g_sim;
extern SDL_Window *g_pWindow;

// --- body extracted from ui_menus.cpp -------------------------------------
void ATUIRenderDebugMenu(ATSimulator &sim) {
	IATDebugger *dbg = ATGetDebugger();
	bool dbgEnabled = ATUIDebuggerIsOpen();

	if (ImGui::MenuItem("Enable Debugger", nullptr, dbgEnabled)) {
		if (dbgEnabled)
			ATUIDebuggerClose();
		else
			ATUIDebuggerOpen();
	}
	if (ImGui::MenuItem("Open Source File...", ATUIGetShortcutStringForCommand("Debug.OpenSourceFile"))) {
		if (!dbgEnabled)
			ATUIDebuggerOpen();
		ATUIShowOpenSourceFileDialog(g_pWindow);
	}
	if (ImGui::MenuItem("Source File List...")) {
		if (!dbgEnabled)
			ATUIDebuggerOpen();
		ATUIDebuggerShowSourceListDialog();
	}

	if (ImGui::BeginMenu("Window", dbgEnabled)) {
		if (ImGui::MenuItem("Console"))
			ATActivateUIPane(kATUIPaneId_Console, true);
		if (ImGui::MenuItem("Registers"))
			ATActivateUIPane(kATUIPaneId_Registers, true);
		if (ImGui::MenuItem("Disassembly"))
			ATActivateUIPane(kATUIPaneId_Disassembly, true);
		if (ImGui::MenuItem("Call Stack"))
			ATActivateUIPane(kATUIPaneId_CallStack, true);
		if (ImGui::MenuItem("History"))
			ATActivateUIPane(kATUIPaneId_History, true);
		if (ImGui::BeginMenu("Memory")) {
			for (int i = 0; i < 4; ++i) {
				char label[16];
				snprintf(label, sizeof(label), "Memory %d", i + 1);
				if (ImGui::MenuItem(label))
					ATActivateUIPane(kATUIPaneId_MemoryN + i, true);
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Watch")) {
			for (int i = 0; i < 4; ++i) {
				char label[16];
				snprintf(label, sizeof(label), "Watch %d", i + 1);
				if (ImGui::MenuItem(label))
					ATActivateUIPane(kATUIPaneId_WatchN + i, true);
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Breakpoints"))
			ATActivateUIPane(kATUIPaneId_Breakpoints, true);
		if (ImGui::MenuItem("Targets"))
			ATActivateUIPane(kATUIPaneId_Targets, true);
		if (ImGui::MenuItem("Debug Display"))
			ATActivateUIPane(kATUIPaneId_DebugDisplay, true);
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Visualization")) {
		ATGTIAEmulator& gtia = sim.GetGTIA();
		auto am = gtia.GetAnalysisMode();

		if (ImGui::MenuItem("Cycle GTIA Visualization")) {
			int next = ((int)am + 1) % ATGTIAEmulator::kAnalyzeCount;
			gtia.SetAnalysisMode((ATGTIAEmulator::AnalysisMode)next);
		}
		if (ImGui::MenuItem("Cycle ANTIC Visualization")) {
			ATAnticEmulator& antic = sim.GetAntic();
			int next = ((int)antic.GetAnalysisMode() + 1) % ATAnticEmulator::kAnalyzeModeCount;
			antic.SetAnalysisMode((ATAnticEmulator::AnalysisMode)next);
		}

		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Options")) {
		{
			bool autoReload = sim.IsROMAutoReloadEnabled();
			if (ImGui::MenuItem("Auto-Reload ROMs on Cold Reset", nullptr, autoReload))
				sim.SetROMAutoReloadEnabled(!autoReload);
		}
		{
			bool randomEXE = sim.IsRandomFillEXEEnabled();
			if (ImGui::MenuItem("Randomize Memory On EXE Load", nullptr, randomEXE))
				sim.SetRandomFillEXEEnabled(!randomEXE);
		}
		if (dbg) {
			bool breakAtExe = dbg->IsBreakOnEXERunAddrEnabled();
			if (ImGui::MenuItem("Break at EXE Run Address", nullptr, breakAtExe))
				dbg->SetBreakOnEXERunAddrEnabled(!breakAtExe);
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Change Font..."))
			ATUIOpenSystemConfigFonts();
		ImGui::EndMenu();
	}

	ImGui::Separator();

	// Use the same command predicates and actions as keyboard shortcuts.
	// In particular, pausing a game alone does not enable stepping.
	auto commandItem = [](const char *label, const char *name) {
		const auto *cmd = ATUIGetCommandManager().GetCommand(name);
		const bool enabled = cmd && (!cmd->mpTestFn || cmd->mpTestFn());
		if (ImGui::MenuItem(label, ATUIGetShortcutStringForCommand(name),
				false, enabled))
			ATUIExecuteCommandStringAndShowErrors(name, nullptr);
	};

	commandItem("Run/Break", "Debug.RunStop");
	commandItem("Break", "Debug.Break");
	ImGui::Separator();
	commandItem("Step Into", "Debug.StepInto");
	commandItem("Step Over", "Debug.StepOver");
	commandItem("Step Out", "Debug.StepOut");
	commandItem("Toggle Breakpoint", "Debug.ToggleBreakpoint");
	commandItem("New Breakpoint...", "Debug.NewBreakpoint");

	ImGui::Separator();

	if (ImGui::BeginMenu("Profile")) {
		if (ImGui::MenuItem("Profile View"))
			ATActivateUIPane(kATUIPaneId_Profiler, true);
		ImGui::EndMenu();
	}
	if (ImGui::MenuItem("Verifier...", nullptr, g_sim.IsVerifierEnabled()))
		ATUIShowDialogVerifier();
	if (ImGui::MenuItem("Performance Analyzer..."))
		ATActivateUIPane(kATUIPaneId_PerformanceAnalyzerSDL, true);
}
