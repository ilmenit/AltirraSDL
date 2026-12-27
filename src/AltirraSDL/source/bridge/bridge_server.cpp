// AltirraBridge - server core
//
// Owns the listening socket, the per-session token, the frame gate,
// and Phase 1 command dispatch. All work happens on the SDL3 main
// thread inside Poll(); see bridge_server.h for the model.

#include <stdafx.h>

#include "bridge_server.h"
#include "bridge_context.h"
#include "bridge_run.h"
#include "bridge_commands_state.h"
#include "bridge_commands_timing.h"
#include "bridge_commands_write.h"
#include "bridge_commands_render.h"
#include "bridge_commands_debug.h"
#include "bridge_commands_debug2.h"
#include "bridge_protocol.h"
#include "bridge_transport.h"

#include "bridge_logging.h"
#include "simulator.h"

// Defined in main_sdl3.cpp; flips g_running to false so the SDL3 main
// loop exits cleanly. Declared at file scope (NOT inside the ATBridge
// namespace) so the linker resolves it to the file-scope definition
// over in main_sdl3.cpp.
void ATBridgeRequestAppQuit();

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#if defined(_WIN32)
#  include <process.h>
#  include <io.h>
#  define BR_GETPID()        _getpid()
#  define BR_TMPDIR_DEFAULT  "."
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <unistd.h>
#  define BR_GETPID()        getpid()
#  define BR_TMPDIR_DEFAULT  "/tmp"
#endif

namespace ATBridge {

#ifdef ALTIRRA_BRIDGE_AUDIO_REC
// Defined in bridge_commands_audio.cpp (GUI AltirraSDL target only).
std::string CmdAudioRecord(ATSimulator& sim, const std::vector<std::string>& tokens);
#endif

// Bumped on any wire-format change. Clients echo this back via the
// HELLO response and may refuse to operate against a higher major
// version than they understand. See AltirraBridge/docs/PROTOCOL.md.
constexpr int kProtocolVersion = 1;

namespace {

// ---------------------------------------------------------------------------
// Module state. Single instance — there is only one bridge server per
// AltirraSDL process.
// ---------------------------------------------------------------------------

struct ServerState {
	bool        enabled = false;       // --bridge was passed and Init succeeded
	Transport   transport;
	std::string token;                 // 32 hex chars (128 bits)
	std::string tokenFilePath;         // path on disk; written by Init
	std::string boundDescription;      // e.g. "tcp:127.0.0.1:54321"

	// The socket client's execution context: HELLO authentication, its
	// frame gate and its injected input (see bridge_context.h).
	//
	// Frame gate: while ctx.framesRemaining > 0, the simulator is
	// running through queued frames and the bridge does NOT dispatch
	// any commands. Bytes continue to accumulate in recvBuf so that
	// they're ready to process the moment the gate releases. This gives
	// the documented `frame(60); peek(...)` synchronisation contract:
	// the peek waits in the buffer for ~60 frames, then dispatches
	// against a paused simulator at exactly the right cycle.
	ClientContext ctx { "bridge" };

	// Recv assembly buffer for line-delimited commands.
	std::string recvBuf;

	// Hard cap on inbound buffer size. Phase 1 commands are <100
	// bytes; even Phase 5+ commands sent by the client (not the
	// large RESPONSES from the server) stay tiny. 1 MB is generous
	// and protects against buggy or malicious clients sending junk
	// without ever sending '\n' until OOM.
	static constexpr size_t kMaxRecvBuf = 1024 * 1024;

	// Cap commands per Poll() to bound work and prevent emulation
	// starvation by a chatty client.
	static constexpr int kMaxCommandsPerPoll = 64;
};

ServerState g_state;

// Every attached client context (bridge socket, MCP server). Used to
// drive the per-context frame gates from OnFrameCompleted().
std::vector<ClientContext *> g_contexts;

// Context that started the in-flight CYCLES/SCANLINES step or BOOT_BARE
// (the timing and bare-boot modules hold a single global gate each).
ClientContext *g_asyncOwner = nullptr;
// A compound run keeps the timeline until its snapshot is delivered.
ClientContext *g_runOwner = nullptr;

// ---------------------------------------------------------------------------
// Token generation and token file
// ---------------------------------------------------------------------------

std::string GenerateToken() {
	// 128 bits of randomness, hex-encoded. We pull directly from
	// std::random_device — no PRNG stretching. On POSIX
	// random_device reads /dev/urandom; on modern MSVC it uses
	// RtlGenRandom. Both are appropriate for a local-only, single-
	// session shared secret. The threat model is unprivileged local
	// processes (file-perms gate the token file at 0600), not
	// remote attackers, so the entropy quality required is modest;
	// 128 bits direct from the OS RNG is comfortably more than
	// enough.
	std::random_device rd;
	auto rd64 = [&rd]() {
		uint64_t hi = (uint64_t)rd();
		uint64_t lo = (uint64_t)rd();
		return (hi << 32) | lo;
	};
	uint64_t a = rd64();
	uint64_t b = rd64();

	char buf[33];
	std::snprintf(buf, sizeof buf, "%016llx%016llx",
		(unsigned long long)a, (unsigned long long)b);
	return std::string(buf);
}

// Choose a directory for the token file. Honors $TMPDIR / $TEMP if set,
// otherwise /tmp on POSIX, current dir on Windows. Best-effort: failure
// to write the token file is logged but not fatal — the user can still
// see the token in the stderr log line.
std::string TmpDir() {
	const char* env = std::getenv("TMPDIR");
	if (!env || !*env) env = std::getenv("TEMP");
	if (!env || !*env) env = std::getenv("TMP");
	if (!env || !*env) env = BR_TMPDIR_DEFAULT;
	return std::string(env);
}

void WriteTokenFile(const std::string& path,
                    const std::string& token,
                    const std::string& boundDescription) {
	FILE* fp = std::fopen(path.c_str(), "w");
	if (!fp) {
		BRIDGE_LOG_ERROR("Bridge", "Could not write token file %s", path.c_str());
		return;
	}
	std::fprintf(fp, "%s\n%s\n", boundDescription.c_str(), token.c_str());
	std::fclose(fp);
#if !defined(_WIN32)
	::chmod(path.c_str(), 0600);
#endif
}

void RemoveTokenFile() {
	if (g_state.tokenFilePath.empty()) return;
#if defined(_WIN32)
	::_unlink(g_state.tokenFilePath.c_str());
#else
	::unlink(g_state.tokenFilePath.c_str());
#endif
	g_state.tokenFilePath.clear();
}

// ---------------------------------------------------------------------------
// Disconnect cleanup
//
// Per CLAUDE.md: every acquired state must have a release path. The
// disconnected client may have left state behind that the next client
// would otherwise inherit. We release everything the bridge owns and
// leave everything else (running/paused state, loaded media,
// configuration) untouched — the new client should see the simulator
// in whatever state it was in, just without any debris from the
// previous session.
//
// Phase 3 will extend this with joystick / key / CONSOL releases.
// ---------------------------------------------------------------------------

void OnClientDisconnected(ATSimulator& sim) {
	// The timing module (steps, POKEY trace) and BOOT_BARE are reset for
	// the next socket client -- unless another front end owns the step or
	// bare boot in flight.
	if (!g_asyncOwner || g_asyncOwner == &g_state.ctx) {
		CleanupTimingCommands(sim);
		CancelBareBoot();
		g_asyncOwner = nullptr;
	}
	g_state.ctx.authenticated = false;
	g_state.recvBuf.clear();
	// Cancel the client's frame gate and release every input it may
	// have left asserted: joystick directions/fire for all 4 ports,
	// console switches, and its held raw keys. Without the gate reset
	// a client that crashes mid-FRAME-loop would leave the next client
	// connecting to a sim that's still counting down through queued
	// frames. A cancelled RUN_UNTIL pauses for recovery. Legacy FRAME
	// leaves the simulator running as before.
	// The context owns its own PIA input slot, so
	// this never stomps on real-gamepad, real-keyboard or MCP input.
	ReleaseContext(g_state.ctx, sim);
}

// ---------------------------------------------------------------------------
// Phase 1 command dispatch
// ---------------------------------------------------------------------------

bool ShouldLogCommand(const std::string& verb) {
	return verb == "PAUSE" || verb == "RESUME" || verb == "FRAME" || verb == "RUN_UNTIL"
		|| verb == "CYCLES" || verb == "SCANLINES" || verb == "POKEY_TRACE"
		|| verb == "WARP"
		|| verb == "QUIT" || verb == "POKE" || verb == "POKE16"
		|| verb == "HWPOKE" || verb == "VBXE_WRITE" || verb == "MEMLOAD" || verb == "JOY"
		|| verb == "KEY" || verb == "KEYRAW" || verb == "TYPE" || verb == "CONSOL" || verb == "BOOT"
		|| verb == "BOOT_BARE" || verb == "MOUNT" || verb == "EJECT"
		|| verb == "CART_EJECT" || verb == "COLD_RESET"
		|| verb == "WARM_RESET" || verb == "FRESH"
		|| verb == "STATE_SAVE" || verb == "STATE_LOAD"
		|| verb == "STATE_DROP" || verb == "CONFIG"
		|| verb == "DEVICE_ADD" || verb == "DEVICE_SET" || verb == "DEVICE_REMOVE"
		|| verb == "DEVICE_CLEAR"
		|| verb == "SCREENSHOT" || verb == "RAWSCREEN"
		|| verb == "RENDER_FRAME" || verb == "PALETTE_LOAD_ACT"
		|| verb == "PALETTE_RESET" || verb == "BP_SET"
		|| verb == "BP_CLEAR" || verb == "BP_CLEAR_ALL"
		|| verb == "WATCH_SET" || verb == "SYM_LOAD"
		|| verb == "SYM_UNLOAD" || verb == "SYM_CLEAR_ALL"
		|| verb == "PROFILE_START" || verb == "PROFILE_STOP"
#ifdef ALTIRRA_BRIDGE_AUDIO_REC
		|| verb == "AUDIO_RECORD"
#endif
		|| verb == "VERIFIER_SET";
}

void LogCommandStart(const std::vector<std::string>& tokens) {
	if (tokens.empty() || !ShouldLogCommand(tokens[0]))
		return;

	std::string summary = tokens[0];
	const size_t maxTokens = tokens[0] == "MEMLOAD" ? 3 : 5;
	for (size_t i = 1; i < tokens.size() && i < maxTokens; ++i) {
		summary += ' ';
		if (tokens[0] == "MEMLOAD" && i == 2) {
			summary += "<base64:";
			summary += std::to_string(tokens[i].size());
			summary += " chars>";
		} else {
			summary += tokens[i];
		}
	}
	if (tokens.size() > maxTokens)
		summary += " ...";

	BRIDGE_LOG_INFO("Bridge", "command: %s", summary.c_str());
}

std::string DispatchCommand(const std::string& line, ATSimulator& sim) {
	std::vector<std::string> tokens;
	std::string tokenError;
	if (!TokenizeCommand(line, tokens, tokenError))
		return JsonError("invalid command syntax: " + tokenError);
	if (tokens.empty())
		return JsonError("empty command");

	const std::string& verb = tokens[0];

	// HELLO must always be processable, even before authentication.
	if (verb == "HELLO") {
		if (tokens.size() < 2)
			return JsonError("HELLO requires <token>");
		if (tokens[1] != g_state.token) {
			BRIDGE_LOG_INFO("Bridge", "HELLO with wrong token from client (rejecting)");
			return JsonError("bad token");
		}
		g_state.ctx.authenticated = true;
		BRIDGE_LOG_INFO("Bridge", "HELLO accepted");
		// Echo a small payload so the client can confirm and pin the
		// protocol version it's talking to.
		return JsonOk(
			"\"protocol\":" + std::to_string(kProtocolVersion) + ","
			"\"server\":\"AltirraSDL\","
			"\"paused\":" + std::string(sim.IsPaused() ? "true" : "false"));
	}

	// Everything else requires authentication.
	if (!g_state.ctx.authenticated)
		return JsonError("auth required");

	return Execute(tokens, sim, g_state.ctx);
}

}  // namespace

// ---------------------------------------------------------------------------
// Client contexts and shared command execution (see bridge_context.h)
// ---------------------------------------------------------------------------

void AttachContext(ClientContext& ctx, ATSimulator& sim) {
	SelectInputState(&ctx.input);
	if (ctx.attached)
		return;
	InitWriteCommands(sim);
	g_contexts.push_back(&ctx);
	ctx.attached = true;
}

void ReleaseContext(ClientContext& ctx, ATSimulator& sim) {
	ctx.completionPending = false;
	CancelAsync(ctx, sim);
	CancelFrameRun(ctx, sim);
	ctx.frameStatus.clear();
	if (!ctx.attached)
		return;
	SelectInputState(&ctx.input);
	CleanupInjectedInput(sim);
}

void DetachContext(ClientContext& ctx, ATSimulator& sim) {
	ctx.completionPending = false;
	CancelAsync(ctx, sim);
	CancelFrameRun(ctx, sim);
	ctx.frameStatus.clear();
	if (!ctx.attached)
		return;
	SelectInputState(&ctx.input);
	ShutdownWriteCommands(sim);
	SelectInputState(nullptr);
	for (auto it = g_contexts.begin(); it != g_contexts.end(); ++it) {
		if (*it == &ctx) {
			g_contexts.erase(it);
			break;
		}
	}
	ctx.attached = false;
}

bool IsAsyncBusy() {
	return g_runOwner || IsTimingGateActive() || IsBareBootGateActive();
}

bool IsAsyncOwnedBy(const ClientContext& ctx) {
	return g_runOwner == &ctx
		|| (g_asyncOwner == &ctx && (IsTimingGateActive() || IsBareBootGateActive()));
}

bool PollAsync(ClientContext& ctx, ATSimulator& sim, std::string& reply) {
	reply.clear();
	if (g_runOwner == &ctx) {
		if (ctx.runReply.empty())
			return false;
		reply.swap(ctx.runReply);
		g_runOwner = nullptr;
		return true;
	}
	if (g_asyncOwner != &ctx)
		return true;

	if (IsBareBootGateActive()) {
		reply = PollBareBoot(sim);
		if (reply.empty())
			return false;
		g_asyncOwner = nullptr;
		return true;
	}

	// A breakpoint or pause ends a step early (CLOCK then reports
	// step_completed=false).
	UpdateTimingCommands(sim);
	if (IsTimingGateActive())
		return false;

	g_asyncOwner = nullptr;
	return true;
}

void CancelAsync(ClientContext& ctx, ATSimulator& sim) {
	if (g_runOwner == &ctx) {
		CancelFrameRun(ctx, sim);
		g_runOwner = nullptr;
	}
	if (g_asyncOwner != &ctx)
		return;
	CancelTimingStep(sim);
	CancelBareBoot();
	g_asyncOwner = nullptr;
}

bool IsContextGated(const ClientContext& /*ctx*/) {
	// Every frontend shares one simulator timeline. Queue commands behind
	// any run so its owner observes a paused, exact frame boundary.
	return IsAutomationGateActive();
}

std::string Execute(const std::vector<std::string>& tokens, ATSimulator& sim,
	ClientContext& ctx)
{
	if (tokens.empty())
		return JsonError("empty command");

	const std::string& verb = tokens[0];

	// Direct callers must not overlap independent runs on the shared
	// simulator timeline. Socket and MCP dispatch normally queue these.
	if (verb == "FRAME" || verb == "RUN_UNTIL" || verb == "CYCLES"
		|| verb == "SCANLINES" || verb == "BOOT_BARE") {
		if (IsAutomationGateActive())
			return JsonError("a client is already advancing the simulator");
	}

	// Input commands act on this context's InputState.
	AttachContext(ctx, sim);

	LogCommandStart(tokens);

	if (verb == "PING") {
		return JsonOk();
	}

	if (verb == "FRAME_STATUS")
		return FrameStatus(ctx, sim);

	if (verb == "RUN_UNTIL") {
		std::string reply = StartRunUntil(ctx, sim, tokens);
		if (reply.empty())
			g_runOwner = &ctx;
		return reply;
	}

	if (verb == "PAUSE") {
		sim.Pause();
		CancelFrameRun(ctx, sim);
		return JsonOk();
	}

	if (verb == "RESUME") {
		sim.Resume();
		CancelFrameRun(ctx, sim);
		return JsonOk();
	}

	if (verb == "FRAME") {
		uint32_t n = 1;
		if (tokens.size() >= 2) {
			if (!ParseUint(tokens[1], n))
				return JsonError("FRAME: bad count");
			if (n == 0)
				return JsonError("FRAME: count must be >= 1");
			if (n > 1000000u)
				return JsonError("FRAME: count too large");
		}
		// Resume the simulator if it's paused and arm the gate. The
		// main loop's per-frame OnFrameCompleted() hook decrements
		// the counter once per produced frame and re-pauses when it
		// hits zero. The FRAME response is sent immediately; the
		// client's NEXT command will sit in the recv buffer
		// (un-dispatched) until the gate releases — see the gate
		// check at the top of TryDispatchOneLine().
		StartFrameRun(ctx, sim, n);
		std::string payload = "\"frames\":" + std::to_string(n);
		return JsonOk(payload);
	}

	if (verb == "CYCLES" || verb == "SCANLINES") {
		std::string reply = CmdTiming(sim, tokens);
		if (IsTimingGateActive())
			g_asyncOwner = &ctx;
		return reply;
	}

	if (verb == "CLOCK" || verb == "POKEY_TRACE" || verb == "WARP")
		return CmdTiming(sim, tokens);

	if (verb == "QUIT") {
		// Asks main_sdl3.cpp to flip g_running to false. The simulator
		// finishes its current frame, the main loop exits, the bridge
		// is Shutdown()'d in the teardown path, and AltirraSDL exits.
		ATBridgeRequestAppQuit();
		return JsonOk();
	}

	// ----- Phase 2: state-read commands. Pure reads, no side effects.
	// All implemented in bridge_commands_state.cpp.
	if (verb == "REGS")    return CmdRegs(sim, tokens);
	if (verb == "PEEK")    return CmdPeek(sim, tokens);
	if (verb == "PEEK16")  return CmdPeek16(sim, tokens);
	if (verb == "ANTIC")   return CmdAntic(sim, tokens);
	if (verb == "GTIA")    return CmdGtia(sim, tokens);
	if (verb == "POKEY")   return CmdPokey(sim, tokens);
	if (verb == "VBXE") return CmdVbxe(sim, tokens);
	if (verb == "VBXE_READ" || verb == "VBXE_WRITE") return CmdVbxeMemory(sim, tokens);
	if (verb == "PIA")     return CmdPia(sim, tokens);
	if (verb == "DLIST")   return CmdDlist(sim, tokens);
	if (verb == "HWSTATE") return CmdHwstate(sim, tokens);
	if (verb == "PALETTE")          return CmdPalette(sim, tokens);
	if (verb == "PALETTE_LOAD_ACT") return CmdPaletteLoadAct(sim, tokens);
	if (verb == "PALETTE_RESET")    return CmdPaletteReset(sim, tokens);
	if (verb == "SCREEN_TEXT")      return CmdScreenText(sim, tokens);

	// ----- Phase 3: state-write and input-injection commands.
	// All implemented in bridge_commands_write.cpp.
	if (verb == "POKE")       return CmdPoke(sim, tokens);
	if (verb == "POKE16")     return CmdPoke16(sim, tokens);
	if (verb == "HWPOKE")     return CmdHwPoke(sim, tokens);
	if (verb == "MEMDUMP")    return CmdMemDump(sim, tokens);
	if (verb == "MEMLOAD")    return CmdMemLoad(sim, tokens);
	if (verb == "JOY")        return CmdJoy(sim, tokens);
	if (verb == "KEY")        return CmdKey(sim, tokens);
	if (verb == "KEYRAW")     return CmdKeyRaw(sim, tokens);
	if (verb == "TYPE")       return CmdType(sim, tokens);
	if (verb == "CONSOL")     return CmdConsol(sim, tokens);
	if (verb == "BOOT")       return CmdBoot(sim, tokens);
	if (verb == "BOOT_BARE") {
		std::string reply = CmdBootBare(sim, tokens);
		if (IsBareBootGateActive())
			g_asyncOwner = &ctx;
		return reply;
	}
	if (verb == "MOUNT")      return CmdMount(sim, tokens);
	if (verb == "EJECT")      return CmdEject(sim, tokens);
	if (verb == "CART_EJECT") return CmdCartEject(sim, tokens);
	if (verb == "COLD_RESET") return CmdColdReset(sim, tokens);
	if (verb == "WARM_RESET") return CmdWarmReset(sim, tokens);
	if (verb == "FRESH")      return CmdFresh(sim, tokens);
	if (verb == "STATE_SAVE") return CmdStateSave(sim, tokens);
	if (verb == "STATE_LOAD") return CmdStateLoad(sim, tokens);
	if (verb == "STATE_LIST") return CmdStateList(sim, tokens);
	if (verb == "STATE_DROP") return CmdStateDrop(sim, tokens);
	if (verb == "CONFIG")     return CmdConfig(sim, tokens);
	if (verb == "DEVICE_LIST")   return CmdDeviceList(sim, tokens);
	if (verb == "DEVICE_GET")    return CmdDeviceGet(sim, tokens);
	if (verb == "DEVICE_ADD")    return CmdDeviceAdd(sim, tokens);
	if (verb == "DEVICE_SET")    return CmdDeviceSet(sim, tokens);
	if (verb == "DEVICE_REMOVE") return CmdDeviceRemove(sim, tokens);
	if (verb == "DEVICE_CLEAR")  return CmdDeviceClear(sim, tokens);

	// Phase 4: rendering commands
	if (verb == "SCREENSHOT")   return CmdScreenshot (sim, tokens);
	if (verb == "RAWSCREEN")    return CmdRawScreen  (sim, tokens);
	if (verb == "RENDER_FRAME") return CmdRenderFrame(sim, tokens);

	// Phase 5a: debugger/profiler commands
	if (verb == "DISASM")      return CmdDisasm    (sim, tokens);
	if (verb == "HISTORY")     return CmdHistory   (sim, tokens);
	if (verb == "EVAL")        return CmdEval      (sim, tokens);
	if (verb == "CALLSTACK")   return CmdCallStack (sim, tokens);
	if (verb == "MEMMAP")      return CmdMemMap    (sim, tokens);
	if (verb == "BANK_INFO")   return CmdBankInfo  (sim, tokens);
	if (verb == "CART_INFO")   return CmdCartInfo  (sim, tokens);
	if (verb == "PMG")         return CmdPmg       (sim, tokens);
	if (verb == "AUDIO_STATE") return CmdAudioState(sim, tokens);

#ifdef ALTIRRA_BRIDGE_AUDIO_REC
	// Audio capture (GUI target only — links ATAudioWriter; see
	// bridge_commands_audio.cpp). The headless AltirraBridgeServer target
	// does not define ALTIRRA_BRIDGE_AUDIO_REC, so this compiles out cleanly.
	if (verb == "AUDIO_RECORD") return CmdAudioRecord(sim, tokens);
#endif

	// Phase 5b: breakpoints, symbols, memsearch, profiler, verifier
	if (verb == "BP_SET")            return CmdBpSet         (sim, tokens);
	if (verb == "BP_CLEAR")          return CmdBpClear       (sim, tokens);
	if (verb == "BP_CLEAR_ALL")      return CmdBpClearAll    (sim, tokens);
	if (verb == "BP_LIST")           return CmdBpList        (sim, tokens);
	if (verb == "WATCH_SET")         return CmdWatchSet      (sim, tokens);
	if (verb == "SYM_LOAD")          return CmdSymLoad       (sim, tokens);
	if (verb == "SYM_UNLOAD")        return CmdSymUnload     (sim, tokens);
	if (verb == "SYM_CLEAR_ALL")     return CmdSymClearAll   (sim, tokens);
	if (verb == "SYM_RESOLVE")       return CmdSymResolve    (sim, tokens);
	if (verb == "SYM_LOOKUP")        return CmdSymLookup     (sim, tokens);
	if (verb == "MEMSEARCH")         return CmdMemSearch     (sim, tokens);
	if (verb == "PROFILE_START")     return CmdProfileStart  (sim, tokens);
	if (verb == "PROFILE_STOP")      return CmdProfileStop   (sim, tokens);
	if (verb == "PROFILE_STATUS")    return CmdProfileStatus (sim, tokens);
	if (verb == "PROFILE_DUMP")      return CmdProfileDump   (sim, tokens);
	if (verb == "PROFILE_DUMP_TREE") return CmdProfileDumpTree(sim, tokens);
	if (verb == "VERIFIER_STATUS")   return CmdVerifierStatus(sim, tokens);
	if (verb == "VERIFIER_SET")      return CmdVerifierSet   (sim, tokens);

	return JsonError(std::string("unknown command: ") + verb);
}

namespace {

// Append received bytes to recvBuf, enforcing the per-connection
// inbound cap. Returns false (and drops the client) if the cap would
// be exceeded — protects against a misbehaving client sending bytes
// without ever sending '\n' until OOM.
bool AppendRecvBytes(ATSimulator& sim, const char* buf, size_t got) {
	if (g_state.recvBuf.size() + got > ServerState::kMaxRecvBuf) {
		BRIDGE_LOG_ERROR("Bridge", "client exceeded inbound buffer cap (%zu bytes); dropping",
			ServerState::kMaxRecvBuf);
		g_state.transport.DropClient();
		OnClientDisconnected(sim);
		return false;
	}
	g_state.recvBuf.append(buf, got);
	return true;
}

// Try to pull one complete (newline-terminated) line out of the recv
// buffer and dispatch it.
//
// Returns true if work was done (a line was consumed and either
// dispatched or skipped as empty), false otherwise. "False" can mean
// either "no complete line in buffer yet" or "the next line is gated
// behind an active FRAME counter and we are deferring it" — either
// way the caller should stop trying to dispatch and either read more
// bytes or return.
bool TryDispatchOneLine(ATSimulator& sim) {
	auto nl = g_state.recvBuf.find('\n');
	if (nl == std::string::npos)
		return false;

	// While an emulation gate is active, leave the line untouched in
	// the buffer. We'll dispatch it on a future Poll() once the gate
	// releases. This implements the documented synchronisation
	// contract: a client that sends `frame(60); peek(...)` sees the
	// peek dispatched against a paused simulator at exactly the
	// right cycle, not at the start of the frame run.
	//
	// Note: this means PAUSE / RESUME / QUIT also wait their turn.
	// Interrupting an in-flight FRAME run requires closing the
	// socket (which clears the gate via OnClientDisconnected) and
	// reconnecting.
	if (IsContextGated(g_state.ctx))
		return false;

	std::string line = g_state.recvBuf.substr(0, nl);
	g_state.recvBuf.erase(0, nl + 1);
	// Strip trailing CR for clients that send CRLF.
	if (!line.empty() && line.back() == '\r')
		line.pop_back();

	if (line.empty()) {
		// Empty line is a no-op; don't even respond. Lets clients
		// send a bare \n as a keepalive.
		return true;
	}

	std::string response = DispatchCommand(line, sim);
	if (response.empty() && IsAsyncOwnedBy(g_state.ctx))
		return true; // BOOT_BARE and RUN_UNTIL reply from the main loop.
	if (response.rfind("{\"ok\":false", 0) == 0) {
		std::string logLine = line;
		if (logLine.size() > 256) {
			logLine.resize(256);
			logLine += "...";
		}
		BRIDGE_LOG_ERROR("Bridge", "command failed: %s -> %s",
			logLine.c_str(), response.c_str());
	}
	IoResult sr = g_state.transport.SendAll(response.data(), response.size());
	if (sr == IoResult::Error) {
		g_state.transport.DropClient();
		OnClientDisconnected(sim);
	}
	return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool Init(const std::string& addrSpec) {
	ATBridgeLog::Init();

	if (g_state.enabled) {
		BRIDGE_LOG_INFO("Bridge", "Init called twice; ignoring");
		return true;
	}

	if (!g_state.transport.Listen(addrSpec, g_state.boundDescription)) {
		BRIDGE_LOG_ERROR("Bridge", "Listen() failed for spec '%s'", addrSpec.c_str());
		ATBridgeLog::Shutdown();
		return false;
	}

	g_state.token = GenerateToken();

	// Token file path: <tmpdir>/altirra-bridge-<pid>.token
	{
		char buf[64];
		std::snprintf(buf, sizeof buf, "altirra-bridge-%d.token",
			(int)BR_GETPID());
		g_state.tokenFilePath = TmpDir() + "/" + buf;
	}
	WriteTokenFile(g_state.tokenFilePath, g_state.token, g_state.boundDescription);

	// Banner lines on stderr. Stdout is reserved for any future
	// emulator output that a client might want to capture. The token
	// itself is intentionally not written to the persistent log.
	BRIDGE_LOG_INFO("Bridge", "listening on %s", g_state.boundDescription.c_str());
	BRIDGE_LOG_INFO("Bridge", "token-file: %s", g_state.tokenFilePath.c_str());
	BRIDGE_LOG_INFO("Bridge", "log-file: %s", ATBridgeLog::GetPath());
	std::fprintf(stderr, "[Bridge] token: %s\n", g_state.token.c_str());

	g_state.enabled = true;
	g_state.ctx.authenticated = false;
	g_state.ctx.framesRemaining = 0;
	g_state.recvBuf.clear();
	return true;
}

void Shutdown(ATSimulator& sim) {
	CleanupTimingCommands(sim);
	CancelBareBoot();
	g_asyncOwner = nullptr;
	if (g_runOwner)
		CancelAsync(*g_runOwner, sim);
	if (!g_state.enabled && !g_state.transport.IsListening() && !g_state.ctx.attached)
		return;
	DetachContext(g_state.ctx, sim);
	g_state.transport.Shutdown();
	RemoveTokenFile();
	g_state.enabled = false;
	g_state.ctx.authenticated = false;
	g_state.recvBuf.clear();
	BRIDGE_LOG_INFO("Bridge", "shutdown");
	ATBridgeLog::Shutdown();
}

void Poll(ATSimulator& sim, ATUIState& /*ui*/) {
	// A breakpoint or external pause ends a run early. Never leave queued
	// commands blocked waiting for frames that cannot now elapse. This
	// covers every attached context (bridge socket and MCP server).
	if (!sim.IsRunning()) {
		for (ClientContext *ctx : g_contexts) {
			if (ctx->framesRemaining)
				FinishFrameRun(*ctx, sim);
		}
	}

	if (!g_state.enabled)
		return;

	// Allocate the socket context's PIA input slot on the first Poll
	// after Init(). The bridge module deliberately does not store a
	// long-lived simulator reference, so we wait until we have one in
	// hand here.
	AttachContext(g_state.ctx, sim);

	// Same rule for CYCLES/SCANLINES steps.
	UpdateTimingCommands(sim);

	// Only the owning frontend may collect a deferred reply.
	std::string response;
	PollAsync(g_state.ctx, sim, response);
	if (!response.empty()
		&& g_state.transport.SendAll(response.data(), response.size())
			== IoResult::Error) {
		g_state.transport.DropClient();
		OnClientDisconnected(sim);
		return;
	}

	// Step 1. If we already have a client, probe it for data (or for
	// a peer-close) BEFORE trying to accept a new connection. This
	// matters: if a client cleanly disconnects and a new one connects
	// in the same frame, we need to reap the dead one first so the
	// single-client slot is free for the new connection. Without this
	// the second client races into TryAccept() and gets rejected by
	// the "we already have a client" branch.
	bool receivedData = false;
	if (g_state.transport.HasClient()) {
		// A reply that did not fit the kernel buffer goes out first:
		// the client is waiting for the rest of it, not typing.
		if (g_state.transport.HasPendingSend()) {
			if (g_state.transport.FlushPending() == IoResult::Error) {
				g_state.transport.DropClient();
				OnClientDisconnected(sim);
				return;
			}
		}
		char buf[4096];
		size_t got = 0;
		IoResult rr = g_state.transport.Recv(buf, sizeof buf, &got);
		if (rr == IoResult::Ok && got > 0) {
			receivedData = true;
			if (!AppendRecvBytes(sim, buf, got))
				return;  // dropped on cap exceeded
		} else if (rr == IoResult::PeerClosed || rr == IoResult::Error) {
			g_state.transport.DropClient();
			OnClientDisconnected(sim);
		}
		// WouldBlock = client still alive, just nothing to read.
	}

	// Step 2. The last command and FIN may arrive together. A successful
	// read only returns the command, so let step 3 consume the pending
	// EOF before accepting (or rejecting) a reconnect on the next poll.
	if (!receivedData)
		g_state.transport.TryAccept();

	if (!g_state.transport.HasClient())
		return;

	// Step 3. Drain any pending bytes and dispatch up to N commands
	// per Poll() to bound work and prevent emulation starvation.
	for (int i = 0; i < ServerState::kMaxCommandsPerPoll; ++i) {
		char buf[4096];
		size_t got = 0;
		IoResult rr = g_state.transport.Recv(buf, sizeof buf, &got);
		if (rr == IoResult::Ok && got > 0) {
			if (!AppendRecvBytes(sim, buf, got))
				return;
		} else if (rr == IoResult::WouldBlock) {
			// Nothing more to read right now. Dispatch whatever
			// complete lines we already have (subject to the gate),
			// then return.
			while (TryDispatchOneLine(sim)) {}
			return;
		} else if (rr == IoResult::PeerClosed || rr == IoResult::Error) {
			// Drain any complete lines we already have first, so a
			// client that sends "QUIT\n" then immediately closes
			// still gets the QUIT processed (unless gated).
			while (TryDispatchOneLine(sim)) {}
			g_state.transport.DropClient();
			OnClientDisconnected(sim);
			return;
		}

		// Dispatch one line per outer iteration so the cap is
		// command-based, not byte-based.
		TryDispatchOneLine(sim);
	}
}

void OnFrameCompleted(ATSimulator& sim) {
	// A single owner advances the shared timeline. Freeze its result
	// immediately, before any other frontend can change the simulator.
	for (ClientContext *ctx : g_contexts) {
		if (ctx->framesRemaining && --ctx->framesRemaining == 0) {
			sim.Pause();
			FinishFrameRun(*ctx, sim);
		}
	}
}

bool IsFrameGateActive() {
	for (const ClientContext *ctx : g_contexts) {
		if (ctx->framesRemaining != 0)
			return true;
	}
	return false;
}

bool IsAutomationGateActive() {
	for (const ClientContext *ctx : g_contexts) {
		if (ctx->completionPending)
			return true;
	}
	return IsFrameGateActive() || IsAsyncBusy();
}

bool IsEnabled() {
	return g_state.enabled;
}

}  // namespace ATBridge

// ---------------------------------------------------------------------------
// QUIT plumbing
//
// The bridge needs a way to ask the SDL3 main loop to exit cleanly
// without depending directly on main_sdl3.cpp internals (g_running).
// We forward-declare a small extern function here and define it inside
// main_sdl3.cpp where g_running lives. This is the only coupling
// between the two files beyond the integration points listed in the
// plan.
// ---------------------------------------------------------------------------
