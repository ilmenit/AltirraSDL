// One emulation timeline shared by the socket and MCP front ends.
#include <stdafx.h>

#include "bridge_run.h"
#include "bridge_commands_debug.h"
#include "bridge_commands_state.h"
#include "bridge_protocol.h"
#include "simulator.h"
#include "cpu.h"
#include "bkptmanager.h"
#include "simeventmanager.h"
#include <at/atcore/scheduler.h>
#include <algorithm>
#include <cstdio>
#include <set>

extern ATBreakpointManager *ATGetBridgeBreakpointManager();

namespace ATBridge {
namespace {

struct Probe {
	uint32_t address;
	std::vector<uint8_t> before;
};

struct Options {
	uint32_t frames = 0;
	uint32_t pc = 0x10000;
	uint32_t history = 0;
	bool cpu = true;
	bool changedOnly = true;
	std::vector<Probe> probes;
};

// Only one frame gate may advance the simulator. The temporary trap lives
// below the user breakpoint table so it cannot replace or remove a user's
// conditional breakpoint, even if both use the same address.
struct Run final : IATSimulatorCallback {
	ClientContext *owner = nullptr;
	ATSimulator *sim = nullptr;
	Options options;
	bool compound = false;
	bool temporaryHistory = false;
	uint32_t historyStart = 0;
	uint64_t start = 0;
	uint32_t trap = 0;
	VDDelegate trapDelegate;
	int64_t breakpoint = -1;
	const char *stop = nullptr;

	void OnTrap(ATBreakpointManager *, ATBreakpointEvent *event) {
		if (event->mIndex == trap) {
			stop = "pc";
			event->mbBreak = event->mbSilentBreak = true;
			sim->Suspend();
		}
	}

	void OnSimulatorEvent(ATSimulatorEvent event) override {
		switch (event) {
			case kATSimEvent_CPUPCBreakpoint:
			case kATSimEvent_CPUStackBreakpoint:
			case kATSimEvent_ReadBreakpoint:
			case kATSimEvent_WriteBreakpoint:
			case kATSimEvent_DiskSectorBreakpoint:
			case kATSimEvent_ScanlineBreakpoint:
				stop = "breakpoint";
				break;
			case kATSimEvent_CPUIllegalInsn: stop = "illegal_instruction"; break;
			case kATSimEvent_VerifierFailure: stop = "verifier"; break;
			case kATSimEvent_CPUNewPath: stop = "new_path"; break;
			default: break;
		}
	}

	void Release() {
		sim->GetEventManager()->RemoveCallback(this);
		if (trap) {
			auto *manager = ATGetBridgeBreakpointManager();
			manager->OnBreakpointHit() -= trapDelegate;
			manager->Clear(trap);
			trap = 0;
		}
		if (temporaryHistory)
			sim->GetCPU().SetHistoryEnabled(false);
		options = {};
		owner = nullptr;
		sim = nullptr;
	}
} g_run;

bool ParseProbes(const std::string& value, Options& options) {
	size_t pos = 0;
	uint32_t remaining = 4096;
	for (;;) {
		const auto comma = value.find(',', pos);
		const std::string range = value.substr(pos, comma - pos);
		const auto sep = range.find(':');
		uint32_t address, length;
		if (sep == std::string::npos
			|| !ParseUint(range.substr(0, sep), address) || address >= 65536
			|| !ParseUint(range.substr(sep + 1), length) || !length
			|| length > remaining || length > 65536 - address)
			return false;
		remaining -= length;
		options.probes.push_back(Probe{address, std::vector<uint8_t>(length)});
		if (comma == std::string::npos)
			return true;
		pos = comma + 1;
	}
}

std::string HexPC(uint32_t addr) {
	char buf[12];
	std::snprintf(buf, sizeof buf, "\"$%04x\"", addr);
	return buf;
}

std::string MemorySnapshot(ATSimulator& sim, const Options& options) {
	std::string result = "[";
	const char digits[] = "0123456789abcdef";
	for (const auto& probe : options.probes) {
		std::string before, after;
		auto flush = [&](size_t end) {
			if (before.empty())
				return;
			if (result.size() > 1)
				result += ',';
			result += "{\"addr\":" + HexPC(probe.address + end - before.size()/2)
				+ ",\"before\":\"" + before + "\",\"after\":\"" + after + "\"}";
			before.clear();
			after.clear();
		};
		for (size_t i = 0; i < probe.before.size(); ++i) {
			const auto a = probe.before[i];
			const auto b = sim.DebugReadByte(probe.address + i);
			if (options.changedOnly && a == b) {
				flush(i);
				continue;
			}
			before += digits[a >> 4];
			before += digits[a & 15];
			after += digits[b >> 4];
			after += digits[b & 15];
		}
		flush(probe.before.size());
	}
	return result + ']';
}

// Nest existing command payloads without duplicating ok or embedding a
// line break in the single-line wire response.
std::string Nested(std::string reply) {
	constexpr char prefix[] = "{\"ok\":true,";
	if (reply.compare(0, sizeof(prefix)-1, prefix) == 0)
		reply.erase(1, sizeof(prefix)-2);
	if (!reply.empty() && reply.back() == '\n')
		reply.pop_back();
	return reply;
}

void Begin(ClientContext& ctx, ATSimulator& sim, Options options, bool compound) {
	auto& cpu = sim.GetCPU();
	g_run.sim = &sim;
	g_run.owner = &ctx;
	g_run.options = std::move(options);
	g_run.compound = compound;
	g_run.start = sim.GetScheduler()->GetTick64();
	g_run.stop = nullptr;
	g_run.breakpoint = -1;
	g_run.historyStart = cpu.GetHistoryCounter();
	g_run.temporaryHistory = g_run.options.history && !cpu.IsHistoryEnabled();
	ctx.framesRemaining = g_run.options.frames;
	ctx.framesInterrupted = 0;
	ctx.frameStatus.clear();
	ctx.runReply.clear();
	sim.GetEventManager()->AddCallback(&g_run);
	for (auto& probe : g_run.options.probes) {
		for (size_t i = 0; i < probe.before.size(); ++i)
			probe.before[i] = sim.DebugReadByte(probe.address + i);
	}
	if (g_run.temporaryHistory)
		cpu.SetHistoryEnabled(true);
	if (g_run.options.pc < 65536) {
		// The operand-fetch PC can pass through the requested address.
		// Only an actual instruction boundary satisfies run-to-PC.
		if (!cpu.IsInstructionInProgress() && cpu.GetPC() == g_run.options.pc
			&& (cpu.GetCPUMode() != kATCPUMode_65C816 || !cpu.GetK())) {
			g_run.stop = "pc";
			sim.Pause();
			FinishFrameRun(ctx, sim);
			return;
		}
		auto *manager = ATGetBridgeBreakpointManager();
		g_run.trap = manager->SetAtPC(0, g_run.options.pc);
		manager->OnBreakpointHit() += g_run.trapDelegate.Bind(&g_run, &Run::OnTrap);
	}
	sim.Resume();
}

} // namespace

// Called only for debugger breakpoints that actually request a stop.
void RecordDebuggerBreakpoint(uint32 useridx) {
	if (g_run.owner)
		g_run.breakpoint = useridx;
}

std::string StartRunUntil(ClientContext& ctx, ATSimulator& sim,
	const std::vector<std::string>& tokens) {
	Options options;
	std::set<std::string> seen;
	for (size_t i = 1; i < tokens.size(); ++i) {
		const auto eq = tokens[i].find('=');
		const auto key = tokens[i].substr(0, eq);
		if (eq == std::string::npos || !seen.insert(key).second)
			return JsonError("RUN_UNTIL: expected unique key=value options");
		const auto value = tokens[i].substr(eq + 1);
		if (key == "frames") {
			if (!ParseUint(value, options.frames) || options.frames > 1000000)
				return JsonError("RUN_UNTIL: expected frames=1..1000000");
		} else if (key == "pc") {
			if (!ParseUint(value, options.pc) || options.pc > 65535)
				return JsonError("RUN_UNTIL: expected 16-bit PC");
		} else if (key == "history") {
			if (!ParseUint(value, options.history) || options.history > 4096)
				return JsonError("RUN_UNTIL: expected history=0..4096");
		} else if (key == "memory") {
			if (!ParseProbes(value, options))
				return JsonError("RUN_UNTIL: expected addr:length ranges within 64K, 4096 bytes total");
		} else if (key == "cpu" || key == "changed_only") {
			if (value != "1" && value != "0")
				return JsonError("RUN_UNTIL: expected 0 or 1 for " + key);
			(key == "cpu" ? options.cpu : options.changedOnly) = value == "1";
		} else {
			return JsonError("RUN_UNTIL: unknown option " + key);
		}
	}
	if (!options.frames)
		return JsonError("RUN_UNTIL: required frames=1..1000000");
	if (options.pc < 65536 && !ATGetBridgeBreakpointManager())
		return JsonError("RUN_UNTIL: debugger unavailable");
	Begin(ctx, sim, std::move(options), true);
	return {};
}

void StartFrameRun(ClientContext& ctx, ATSimulator& sim, uint32_t frames) {
	Options options;
	options.frames = frames;
	Begin(ctx, sim, std::move(options), false);
}

void CancelFrameRun(ClientContext& ctx, ATSimulator& sim) {
	if (g_run.owner == &ctx) {
		if (g_run.compound)
			sim.Pause();
		g_run.Release();
	}
	ctx.framesRemaining = 0;
	ctx.runReply.clear();
}

std::string FrameStatus(const ClientContext& ctx, ATSimulator& sim) {
	if (!ctx.frameStatus.empty())
		return JsonOk(ctx.frameStatus);
	return JsonOk("\"frames\":0,\"frames_run\":0,\"stopped_early\":false,"
		"\"reason\":\"idle\",\"cycles_run\":0,\"pc\":" + HexPC(sim.GetCPU().GetPC())
		+ ",\"paused\":" + (sim.IsPaused() ? "true" : "false"));
}

void FinishFrameRun(ClientContext& ctx, ATSimulator& sim) {
	if (g_run.owner != &ctx)
		return;
	const Options& options = g_run.options;
	ctx.framesInterrupted = ctx.framesRemaining;
	ctx.framesRemaining = 0;
	if (g_run.compound)
		sim.Pause();

	const auto elapsed = sim.GetScheduler()->GetTick64() - g_run.start;
	const char *reason = g_run.stop;
	if (g_run.breakpoint >= 0)
		reason = "breakpoint";
	if (!reason)
		reason = ctx.framesInterrupted ? "paused"
			: g_run.compound ? "frame_limit" : "completed";
	ctx.frameStatus = "\"frames\":" + std::to_string(options.frames)
		+ ",\"frames_run\":" + std::to_string(options.frames - ctx.framesInterrupted)
		+ ",\"stopped_early\":" + (ctx.framesInterrupted ? "true" : "false")
		+ ",\"reason\":\"" + reason + "\""
		+ ",\"pc\":" + HexPC(sim.GetCPU().GetPC())
		+ ",\"cycles_run\":" + std::to_string(elapsed)
		+ ",\"paused\":" + (sim.IsPaused() ? "true" : "false");
	if (g_run.breakpoint >= 0)
		ctx.frameStatus += ",\"breakpoint_id\":" + std::to_string(g_run.breakpoint);

	if (g_run.compound) {
		std::string payload = ctx.frameStatus;
		if (options.cpu)
			payload += ",\"cpu\":" + Nested(CmdRegs(sim, {}));
		if (!options.probes.empty())
			payload += ",\"memory\":" + MemorySnapshot(sim, options);
		if (options.history) {
			const uint32_t recorded = sim.GetCPU().GetHistoryCounter() - g_run.historyStart;
			const uint32_t n = std::min(recorded, options.history);
			payload += ",\"history\":";
			if (n)
				payload += Nested(CmdHistory(sim, {"HISTORY", std::to_string(n), "format=compact"}));
			else
				payload += "{\"count\":0,\"columns\":[],\"rows\":[]}";
		}
		ctx.runReply = JsonOk(payload);
	}
	g_run.Release();
}

} // namespace ATBridge
