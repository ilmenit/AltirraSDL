// AltirraSDL — video prediction, local play only.
#include <stdafx.h>
#include "run_ahead.h"
#include "display_sdl3_impl.h"
#include "simulator.h"
#include "autosavemanager.h"
#include "cartridge.h"
#include "cassette.h"
#include "debugger.h"
#include "devicemanager.h"
#include "diskinterface.h"
#include "hleprogramloader.h"
#include "inputdefs.h"
#include "inputmanager.h"
#include "inputmap.h"
#include <at/atio/cartridgetypes.h>

extern ATSimulator g_sim;

namespace {
const char *s_status = "Waiting for a frame";

// Save states restore emulated registers. Host I/O, writable media, input
// controller timers, debugger logs and temporal filters cannot be rewound.
// Allow only configurations whose side effects can be isolated.
const char *CheckConfiguration() {
	auto& sim = g_sim;
	if (!sim.IsRunning() || !sim.IsPowered() || sim.IsTurboModeEnabled())
		return "Requires normal playback";

	if (sim.GetCassette().IsLoaded() || sim.GetCassette().IsRecordEnabled())
		return "Cassette attached";

	for (int i = 0; i < 15; ++i)
		if (sim.GetDiskInterface(i).IsDiskLoaded())
			return "Disk attached";

	auto *cart = sim.GetCartridge(0);
	if (cart) {
		switch (cart->GetMode()) {
			case kATCartridgeMode_2K:
			case kATCartridgeMode_4K:
			case kATCartridgeMode_8K:
			case kATCartridgeMode_16K:
				break;
			default:
				return "Requires a plain ROM cartridge or executable";
		}
	}

	// Includes hidden devices and child devices, notably NetSIO, custom
	// devices, host filesystem bridges and writable cartridge expansions.
	for (auto *dev : sim.GetDeviceManager()->GetDevices(false, false, false))
		if (dev != cart)
			return "Peripheral attached";

	if (sim.GetHardwareMode() == kATHardwareMode_5200 || sim.IsUltimate1MBEnabled()
		|| sim.GetHighMemoryBanks() > 0 || sim.GetAxlonMemoryMode()
		|| sim.IsVirtualScreenEnabled() || sim.GetCPUMode() != kATCPUMode_6502
		|| sim.GetPokeyChannelMode() != ATPokeyChannelMode::Mono)
		return "Requires a standard Atari computer with mono POKEY";

	if (sim.GetProgramLoader() && sim.GetProgramLoader()->GetCurrentImage())
		return "Waiting for program launch";

	auto& gtia = sim.GetGTIA();
	if (gtia.IsBlendModeEnabled() || gtia.IsInterlaceEnabled()
		|| gtia.IsBlendMonoPersistenceEnabled())
		return "Temporal video effect enabled";

	auto& cpu = sim.GetCPU();
	auto *debugger = ATGetDebugger();
	if ((debugger && debugger->IsEnabled()) || sim.GetTracingEnabled()
		|| sim.GetAntic().GetAnalysisMode() != ATAnticEmulator::kAnalyzeOff
		|| gtia.GetAnalysisMode() != ATGTIAEmulator::kAnalyzeNone
		|| sim.IsProfilingEnabled() || sim.IsHeatMapEnabled()
		|| sim.IsVerifierEnabled() || cpu.IsHistoryEnabled()
		|| cpu.GetBreakpointCount() || cpu.IsPathfindingEnabled()
		|| cpu.IsPathBreakEnabled() || sim.GetCheatEngine()
		|| sim.IsAudioMonitorEnabled() || sim.IsAudioScopeEnabled())
		return "Debugging, cheats or monitoring enabled";

	if (sim.GetAutoSaveManager().GetRewindEnabled())
		return "Rewind recording enabled";

	auto *input = sim.GetInputManager();
	for (uint32 i = 0; i < input->GetInputMapCount(); ++i) {
		vdrefptr<ATInputMap> map;
		if (!input->GetInputMapByIndex(i, ~map) || !input->IsInputMapEnabled(map))
			continue;

		for (uint32 j = 0; j < map->GetControllerCount(); ++j) {
			switch (map->GetController(j).mType) {
				case kATInputControllerType_Joystick:
				case kATInputControllerType_Console:
				case kATInputControllerType_Keyboard:
				case kATInputControllerType_InputState:
					break;
				default:
					return "Requires digital joystick or keyboard input";
			}
		}
	}
	return nullptr;
}
}

bool ATSDLRunAhead(VDVideoDisplaySDL3& display, bool eligible, int frames) {
	if (!eligible) {
		s_status = "Suspended during this session or playback mode";
		return false;
	}

	if (const char *reason = CheckConfiguration()) {
		s_status = reason;
		return false;
	}

	s_status = g_sim.PreviewFrames(frames, [&] {
		display.DiscardPendingFrame();
	});
	if (*s_status)
		return false;

	if (!display.IsFramePending() || !display.PrepareFrame()) {
		s_status = "Waiting for video output";
		return false;
	}
	return true;
}

const char *ATSDLRunAheadStatus() {
	return s_status;
}
