//	AltirraSDL - Online Play action helpers (impl)

#include <stdafx.h>

#include "ui_netplay_actions.h"
#include "ui_netplay_state.h"
#include "ui_netplay_lobby_worker.h"
#include "ui_netplay.h"
#include "ui_netplay_widgets.h"

#include <SDL3/SDL.h>

#include "netplay/netplay_glue.h"
#include "netplay/netplay_profile.h"
#include "netplay/lobby_client.h"
#include "netplay/lobby_config.h"
#include "netplay/lobby_protocol.h"
#include "netplay/nat_discovery.h"
#include "netplay/netplay_simhash.h"
#include "netplay/packets.h"
#include "netplay/nat_discovery.h"
#include "netplay/port_mapping.h"
#include "netplay/transport.h"

#include "ui/gamelibrary/game_library.h"
#include "ui/core/ui_main.h"
#include "ui/mobile/mobile_internal.h"   // GetGameLibrary, GameBrowser_Init
#include "ui/mobile/ui_mobile.h"        // ATMobileUIState, ATMobileUIScreen

#include "simulator.h"
#include "firmwaremanager.h"
#include "constants.h"
#include "cpu.h"
#include "uiaccessors.h"  // ATUISwitchHardwareMode

#include <at/atio/image.h>       // ATStateLoadContext
#include <at/atcore/serializable.h>
#include <at/atcore/media.h>     // kATMediaWriteMode_RO
#include <at/atcore/vfs.h>       // ATVFSOpenFileView for zip:// paths

#include "savestateio.h"

#include <at/atcore/logging.h>
#include <at/atcore/checksum.h>
#include <random>

extern ATLogChannel g_ATLCNetplay;

// Forward decl for accessor defined in ui_system_pages_b.cpp / etc —
// no shared header, but the signature is consistent across uses.
extern void ATUIUpdateSpeedTiming();

#include <vd2/system/file.h>
#include <vd2/system/registry.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/refcount.h>
#include <vd2/system/zip.h>
#include <vd2/system/date.h>

extern ATSimulator g_sim;
extern VDStringA ATGetConfigDir();
extern ATMobileUIState g_mobileState;

#if defined(__EMSCRIPTEN__)
// Read by the M3.4 broker-session adoption short-circuit in
// StartCoordForHostedGame and the auto-accept gate in
// ReconcileHostedGames.  Defined in wasm_bridge.cpp with extern "C"
// linkage; matching declarations MUST also be extern "C" or the WASM
// linker can't bind the unmangled symbol the bridge emits.  These
// declarations live at namespace scope — function-body-local
// `extern "C"` is ill-formed in C++ and rejected by emcc (same trap
// as the M3 audit-3 fix in commit b9c7773).
extern "C" bool        ATWasmBrokerIsActive();
extern "C" const char* ATWasmBrokerSessionId();
extern "C" const char* ATWasmBrokerToken();
extern "C" const char* ATWasmBrokerIntentId();
extern "C" const char* ATWasmBrokerJoinerHandle();
extern "C" int         ATWasmBrokerRole();
extern "C" void        ATWasmBrokerClearAdoption();
extern "C" void        ATWasmBrokerSessionEnded(int reasonCode);
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ATNetplayUI {

// Defined in ui_netplay.cpp.
LobbyWorker& GetWorker();

// Shared Game Library singleton for Add-Offer pickers.
//
// Prefer the mobile Game Browser's instance (created by
// GameBrowser_Init) — it's the one that's been populated by a
// background scan and is the authoritative source for cover art,
// variants, and play history.  If the mobile browser hasn't been
// initialised yet (e.g. Desktop mode at first launch; the Online Play
// picker is opened before the user ever visits the Game Library),
// kick GameBrowser_Init so the library scans and seeds the shared
// instance.  Only fall back to a local LoadCache-only singleton if
// that initialisation fails — this fallback exists purely as a
// belt-and-braces safety net; in practice GameBrowser_Init is
// reliable.
ATGameLibrary& LibrarySingleton() {
	if (ATGameLibrary *existing = GetGameLibrary())
		return *existing;
	GameBrowser_Init();
	if (ATGameLibrary *lib = GetGameLibrary())
		return *lib;

	// Fallback — cache-only, no background scan.  Reached only when
	// GameBrowser_Init refused to allocate (OOM on a very constrained
	// device); keeps the UI from crashing even when the library is
	// degenerate.
	static ATGameLibrary fallback;
	static bool initialised = false;
	if (!initialised) {
		fallback.SetConfigDir(ATGetConfigDir());
		fallback.LoadSettingsFromRegistry();
		fallback.LoadCache();
		initialised = true;
	}
	return fallback;
}

namespace {

// Parse "http://host:port[/...]" into a LobbyEndpoint.  Returns empty
// host on malformed input.
ATNetplay::LobbyEndpoint EndpointFromUrl(const std::string& url) {
	ATNetplay::LobbyEndpoint endpoint;
	if (!ATNetplay::ParseLobbyEndpoint(url, endpoint)) endpoint.host.clear();
	return endpoint;
}

} // namespace anonymous (close so AllEnabledHttpLobbies has the
  // public linkage matching its declaration in ui_netplay_actions.h)

// Every enabled HTTP lobby from the user's lobby.ini.  Hosting fans
// out Create / Heartbeat / Delete across all of them so a game shows
// up on every lobby the user has configured.  Public so the
// deep-link join path in ui_netplay_deeplink.cpp can target the
// first lobby for its single-shot GET /v1/session/<id> fetch.
std::vector<EnabledHttpLobby> AllEnabledHttpLobbies() {
	std::vector<EnabledHttpLobby> out;
	// Keep configuration loading behind the same explicit-use gate as
	// network requests. This also prevents shutdown of an untouched process
	// from creating lobby.ini merely while looking for registrations to
	// delete.
	if (!IsLobbyAccessActivated()) return out;
	for (const auto& e : GetConfiguredLobbies()) {
		if (!e.enabled) continue;
		if (e.kind != ATNetplay::LobbyKind::Http) continue;
		ATNetplay::LobbyEndpoint ep = EndpointFromUrl(e.url);
		if (ep.host.empty()) continue;
		out.push_back({e.section, ep});
	}
	return out;
}

namespace {

// Pick the first enabled HTTP lobby — used by paths that inherently
// target one lobby (e.g. Browse's per-lobby List is already fanned
// out by the worker; this is for single-shot callers).  Returns an
// endpoint with host="" on failure.
ATNetplay::LobbyEndpoint FirstHttpLobby(std::string& sectionOut) {
	auto all = AllEnabledHttpLobbies();
	if (all.empty()) return ATNetplay::LobbyEndpoint{};
	sectionOut = all.front().section;
	return all.front().endpoint;
}

// 16-byte SDBM/FNV-style fold of the cleartext entry code.  Matches
// the previous single-session code.  Returns nullptr (and leaves hash
// buffer untouched) if the string is empty or the offer isn't private.
const uint8_t* FoldEntryCode(const HostedGame& o, uint8_t (&hash)[16]) {
	if (!o.isPrivate || o.entryCode.empty()) return nullptr;
	const auto digest = ATComputeChecksumSHA256(o.entryCode.data(), o.entryCode.size());
	std::copy_n(digest.mDigest, 16, hash);
	return hash;
}

// Translate glue Phase → HostedGameState for the UI.
HostedGameState PhaseToHostedGameState(ATNetplayGlue::Phase p, bool enabled,
                             HostedGameState current) {
	using P = ATNetplayGlue::Phase;
	switch (p) {
		case P::None:              return enabled ? current : HostedGameState::Off;
		case P::Idle:              return HostedGameState::Off;
		case P::WaitingForJoiner:  return HostedGameState::Open;
		case P::Handshaking:
		case P::SendingSnapshot:
		case P::ReceivingSnapshot:
		case P::SnapshotReady:     return HostedGameState::Handshaking;
		case P::Lockstepping:      return HostedGameState::Playing;
		case P::Resyncing:         return HostedGameState::Playing;
		case P::Ended:             return enabled ? HostedGameState::Open : HostedGameState::Off;
		case P::Desynced:
		case P::Failed:            return HostedGameState::Failed;
	}
	return current;
}

// Shared by PostLobbyCreate: build the offer-stable tag that
// ATNetplayUI_Poll uses to route Create results back to the offer.
uint32_t OfferTag(const HostedGame& o) {
	uint32_t t = 0;
	for (unsigned char c : o.id) t = t * 31u + c;
	return t ? t : 1;
}

// Post a Create request for this offer to EVERY enabled HTTP lobby.
// Each Create result lands in ATNetplayUI_Poll, which appends a
// LobbyRegistration keyed by the sourceLobby (section name).  A
// lobby that fails (network error, 5xx) simply yields no
// registration — the other lobbies still accept the game.
void PostLobbyCreate(HostedGame& o, const std::string& onlySection = {}) {
	auto lobbies = AllEnabledHttpLobbies();
	if (lobbies.empty()) {
		g_ATLCNetplay("lobby Create skipped for \"%s\": "
			"no HTTP lobbies configured in lobby.ini",
			o.gameName.c_str());
		return;
	}

#if defined(__EMSCRIPTEN__)
	// A browser host owns one WSS connection. Publish only where that
	// transport is reachable; independent directories would require one
	// transport each. Failed registration rotates to the next directory.
	if (onlySection.empty() && lobbies.size() > 1) {
		const auto selected = lobbies[o.lobbyCandidateIndex % lobbies.size()];
		lobbies.assign(1, selected);
	}
#endif

	ATNetplay::LobbyCreateRequest cr;
	cr.cartName        = o.gameName;
	cr.hostHandle      = ResolvedNickname();
#if defined(__EMSCRIPTEN__)
	// Browser hosts have no UDP path of any kind — the lobby's WS
	// bridge is the only ingress.  Tag the session so v3+ joiners
	// skip candidate spray and go relay-from-T=0; pre-v3 native
	// joiners simply fail their Hello timeout (graceful degradation).
	cr.wssRelayOnly = true;
#endif

	// Build the candidate list: every usable LAN interface + loopback.
	// Server-reflexive (public) and router-mapped (NAT-PMP) endpoints
	// are added later by the lobby_worker against the target lobby's
	// reflector.
	//
	// We enumerate EVERY non-loopback, non-link-local IPv4 interface
	// rather than picking just the default-route one.  This matters
	// because:
	//   - A host with a VPN active has the VPN IP as the default
	//     route, but same-LAN joiners on the real WiFi can only
	//     reach the WiFi IP.  Publishing both gets everyone.
	//   - Tethered / dual-NIC setups (e.g. mobile hotspot + ethernet)
	//     similarly benefit from advertising all interfaces.
	//   - Android devices often have cellular + WiFi simultaneously;
	//     publishing both lets the joiner pick whichever is routable.
#if defined(__EMSCRIPTEN__)
	// WASM host: no UDP candidates of any kind.  Server validates the
	// (wssRelayOnly=true ⟹ empty hostEndpoint + empty candidates)
	// combination — empty hostEndpoint signals "WSS only, no direct
	// path" to native v3 joiners.
	cr.candidates.clear();
	cr.hostEndpoint = "";
#else
	std::vector<std::string> lanIps;
	ATNetplay::Transport::EnumerateLocalIPv4s(lanIps);

	cr.candidates.clear();

	// First candidate doubles as the legacy `hostEndpoint`.  Prefer
	// the default-route interface (what DiscoverLocalIPv4 returns)
	// as the primary — it's the most likely to work for random
	// internet joiners on the same ISP.
	char primaryLan[32] = {};
	bool havePrimary = ATNetplay::Transport::DiscoverLocalIPv4(
		primaryLan, sizeof primaryLan);

	char epb[64];
	if (havePrimary) {
		std::snprintf(epb, sizeof epb, "%s:%u", primaryLan,
			(unsigned)o.boundPort);
		cr.candidates.push_back(epb);
	} else if (!lanIps.empty()) {
		// Enumeration found something but default-route path didn't
		// — still publish what we found.
		std::snprintf(epb, sizeof epb, "%s:%u", lanIps.front().c_str(),
			(unsigned)o.boundPort);
		cr.candidates.push_back(epb);
	} else {
		// Completely offline — loopback only.  Session is
		// unreachable from off-box; UI should flag this.
		std::snprintf(epb, sizeof epb, "127.0.0.1:%u",
			(unsigned)o.boundPort);
		cr.candidates.push_back(epb);
	}
	cr.hostEndpoint = epb;   // v2 clients see this single best guess

	// Add every OTHER interface we found (skipping the primary
	// we already published).
	for (const auto& ip : lanIps) {
		char cand[64];
		std::snprintf(cand, sizeof cand, "%s:%u", ip.c_str(),
			(unsigned)o.boundPort);
		bool dup = false;
		for (const auto& existing : cr.candidates) {
			if (existing == cand) { dup = true; break; }
		}
		if (!dup) cr.candidates.push_back(cand);
	}

	// Loopback as the final fallback for same-box testing.
	{
		char loop[32];
		std::snprintf(loop, sizeof loop, "127.0.0.1:%u",
			(unsigned)o.boundPort);
		cr.candidates.push_back(loop);
	}

	{
		std::string joined;
		for (size_t i = 0; i < cr.candidates.size(); ++i) {
			if (i) joined += ", ";
			joined += cr.candidates[i];
		}
		g_ATLCNetplay("host candidates (pre-srflx / pre-NAT-PMP): [%s]",
			joined.c_str());
	}
#endif // __EMSCRIPTEN__
	cr.region          = "global";
	cr.playerCount     = 1;
	cr.maxPlayers      = 2;
	// v3: clients announce protocolVersion=3 so the lobby's
	// `wssRelayOnly` validator accepts the (true, empty hostEndpoint,
	// empty candidates) combination from browser hosts.
	cr.protocolVersion = ATNetplay::kProtocolVersion;
	cr.visibility      = o.isPrivate ? "private" : "public";
	cr.requiresCode    = o.isPrivate;
	cr.cartArtHash     = o.cartArtHash;

	// v2: pre-flight firmware fields so joiners can colour-code the
	// Browser without round-tripping a handshake.  CRCs are 8-char
	// uppercase hex; empty means "no constraint" (joiner accepts any).
	//
	// Resolve the "(default)" picker (kernelCRC32 == 0) to the host's
	// actual installed default-kernel CRC32 BEFORE publishing — so the
	// lobby advertises the same CRC that the wire will carry, and
	// browsers can pre-flight the firmware-availability check.
	// Without this, a default-kernel offer publishes "" (no
	// constraint), browsers cheerfully greenlight the join, and the
	// joiner only discovers the missing-firmware mismatch after
	// committing to the connect.  Same logic that BuildBootConfig
	// runs for the wire side.
	uint32_t advertiseKernelCRC = o.config.kernelCRC32;
	uint32_t advertiseBasicCRC  = o.config.basicCRC32;
	{
		ATNetplayProfile::PerGameOverrides ovTmp{};
		ovTmp.hardwareMode = (uint8_t)o.config.hardwareMode;
		ovTmp.basicEnabled = o.config.basicEnabled ? 1 : 0;
		ovTmp.kernelCRC32  = advertiseKernelCRC;
		ovTmp.basicCRC32   = advertiseBasicCRC;
		ATNetplayProfile::ResolveDefaultFirmwareCRCs(ovTmp);
		advertiseKernelCRC = ovTmp.kernelCRC32;
		advertiseBasicCRC  = ovTmp.basicCRC32;
	}

	auto hexCRC = [](uint32_t c, std::string& out) {
		if (!c) { out.clear(); return; }
		char buf[12];
		std::snprintf(buf, sizeof buf, "%08X", c);
		out = buf;
	};
	hexCRC(advertiseKernelCRC, cr.kernelCRC32);
	hexCRC(advertiseBasicCRC,  cr.basicCRC32);
	cr.hardwareMode  = HardwareModeShort(o.config.hardwareMode);
	cr.videoStandard = VideoStandardShort(o.config.videoStandard);
	cr.memoryMode    = MemoryModeShort(o.config.memoryMode);

	const uint32_t tag = OfferTag(o);

	// Bump the coord generation BEFORE posting so the responses we're
	// about to receive carry the new value.  The response handler
	// compares this against the offer's then-current coordGen and
	// treats any mismatch as orphan (immediate Delete + skip
	// register).  Pre-increment matters: posting then bumping would
	// race with a torn-down coord whose late Create response carried
	// the new (post-bump) value and would falsely match.
	if (onlySection.empty()) ++o.coordGen;
	const uint32_t coordGenAtPost = o.coordGen;

	for (const auto& L : lobbies) {
		if (!onlySection.empty() && L.section != onlySection) continue;
		g_ATLCNetplay("lobby Create posting for \"%s\" -> %s:%u "
			"(section \"%s\", gen=%u)",
			o.gameName.c_str(),
			L.endpoint.host.c_str(), (unsigned)L.endpoint.port,
			L.section.c_str(), (unsigned)coordGenAtPost);

		LobbyRequest req{};
		req.op        = LobbyOp::Create;
		req.endpoint  = L.endpoint;
		req.createReq = cr;
		if (!onlySection.empty()) req.state = "registration-recovery";
		req.tag       = tag;
		req.coordGen  = coordGenAtPost;
		GetWorker().Post(std::move(req), L.section);
	}
	o.lastHeartbeatMs = 0;    // arm first heartbeat
	// Mark Create as in-flight so the reconcile loop skips
	// StartCoordForHostedGame until the response lands.  The flag is
	// cleared by the Create handler in ATNetplayUI_Poll on every
	// outcome (success, per-lobby failure, transport error).
	o.createInFlight = true;
	// Wipe stale registrations from a previous session; Create
	// responses will repopulate as they arrive.
	if (onlySection.empty()) o.lobbyRegistrations.clear();
}

void PostLobbyDelete(HostedGame& o) {
	auto lobbies = AllEnabledHttpLobbies();

	for (const auto& reg : o.lobbyRegistrations) {
		if (reg.sessionId.empty() || reg.token.empty()) continue;
		// Find the matching endpoint for this registration's section.
		// If the user removed the lobby from lobby.ini between
		// Create and Delete, we skip cleanly — the TTL handles it.
		const ATNetplay::LobbyEndpoint *ep = nullptr;
		for (const auto& L : lobbies) {
			if (L.section == reg.section) { ep = &L.endpoint; break; }
		}
		if (!ep) continue;

		LobbyRequest req{};
		req.op        = LobbyOp::Delete;
		req.endpoint  = *ep;
		req.sessionId = reg.sessionId;
		req.token     = reg.token;
		GetWorker().Post(std::move(req), reg.section);
	}
	o.lobbyRegistrations.clear();

	// Release the NAT-PMP / PCP mapping we acquired at Create time.
	// The router would drop it when the lease expires (up to 1 h)
	// but being polite avoids leaving orphan mappings when the user
	// cycles sessions quickly — useful both for the router's NAT
	// table pressure and for re-using the same external port on the
	// next session.  Release is a fire-and-forget single UDP packet
	// to the gateway, so we can do it from the main thread without
	// any latency concern.
	if (!o.natPmpProtocol.empty() && o.natPmpInternalPort != 0) {
		ATNetplay::PortMapping m;
		m.protocol     = o.natPmpProtocol;
		m.externalIp   = o.natPmpExternalIp;
		m.externalPort = o.natPmpExternalPort;
		m.internalPort = o.natPmpInternalPort;
		m.lifetimeSec  = 0;    // request release
		ATNetplay::ReleaseUdpPortMapping(m);
		g_ATLCNetplay("NAT-PMP: released mapping %u -> %s:%u",
			(unsigned)o.natPmpInternalPort,
			o.natPmpExternalIp.c_str(),
			(unsigned)o.natPmpExternalPort);
		o.natPmpProtocol.clear();
		o.natPmpExternalIp.clear();
		o.natPmpExternalPort = 0;
		o.natPmpInternalPort = 0;
		o.natPmpLifetimeSec  = 0;
		o.natPmpAcquiredMs   = 0;
	}
}

// Kick off an actual host coordinator for this offer, binding an
// ephemeral port and posting Create afterwards.  Idempotent relative
// to an already-running coordinator.

// Extract the file extension from a UTF-8 path into a NUL-padded
// 8-byte field (with the leading dot kept for ATSimulator::Load's
// content-sniff via path extension).
void ExtractExtensionInto(const std::string& path, char out[8]) {
	std::memset(out, 0, 8);
	size_t dot = path.find_last_of('.');
	if (dot == std::string::npos) return;
	std::string ext = path.substr(dot);
	size_t n = ext.size();
	if (n > 7) n = 7;
	std::memcpy(out, ext.data(), n);
}

// mtime stamp of the outer OS file behind a VFS path.  For plain
// paths this is the file itself; for zip:// and similar it's the
// outer archive.  Zero on failure (treated as "uncacheable").
static uint64_t OuterFileStamp(const std::string& vfsPath) {
	if (vfsPath.empty()) return 0;
	VDStringW wpath = VDTextU8ToW(vfsPath.c_str(), -1);
	VDStringW basePath, subPath;
	ATVFSProtocol proto = ATParseVFSPath(wpath.c_str(), basePath, subPath);
	const wchar_t *osPath = (proto == kATVFSProtocol_File)
		? wpath.c_str() : basePath.c_str();
	if (!osPath || !*osPath) return 0;
	try {
		VDFile f(osPath, nsVDFile::kRead | nsVDFile::kOpenExisting
			| nsVDFile::kDenyNone);
		return f.getLastWriteTime().mTicks;
	} catch (...) {
		return 0;
	}
}

// Compute CRC32 over the bytes of a hosted game file.  Uses the
// persisted CRC cache on HostedGame when the outer-file mtime stamp
// still matches, so relaunching or re-enabling a hosted ZIP entry
// doesn't re-decompress multi-MB archives.  Returns 0 on I/O failure
// or if the file is empty / implausibly large.
static uint32_t CRC32OfHostedGame(const HostedGame& o) {
	if (o.gamePath.empty()) return 0;

	uint64_t stamp = OuterFileStamp(o.gamePath);
	if (stamp != 0 && o.gameFileStamp == stamp && o.gameFileCRC32 != 0)
		return o.gameFileCRC32;

	try {
		vdrefptr<ATVFSFileView> view;
		ATVFSOpenFileView(VDTextU8ToW(o.gamePath.c_str(), -1).c_str(),
			false, ~view);
		if (!view) return 0;
		IVDRandomAccessStream& fs = view->GetStream();
		sint64 sz = fs.Length();
		if (sz <= 0 || sz > 32 * 1024 * 1024) return 0;
		fs.Seek(0);
		std::vector<uint8_t> buf((size_t)sz);
		fs.Read(buf.data(), (sint32)buf.size());
		uint32_t crc = VDCRCTable::CRC32.CRC(buf.data(), buf.size());
		if (stamp != 0) {
			o.gameFileCRC32 = crc;
			o.gameFileStamp = stamp;
		}
		return crc;
	} catch (...) {
		return 0;
	}
}

// Build a NetBootConfig from a HostedGame's MachineConfig.  v4 only
// carries the 6 per-game variables — everything else (CPU mode, SIO
// patch, master seed, etc.) is pinned by the canonical Netplay
// Session Profile (see ATNetplayProfile in
// netplay/netplay_profile.h).
ATNetplay::NetBootConfig BuildBootConfig(const HostedGame& o) {
	ATNetplay::NetBootConfig bc{};
	bc.canonicalProfileVersion = ATNetplayProfile::kCanonicalProfileVersion;
	bc.hardwareMode    = (uint8_t)o.config.hardwareMode;
	bc.memoryMode      = (uint8_t)o.config.memoryMode;
	bc.videoStandard   = (uint8_t)o.config.videoStandard;
	bc.basicEnabled    = o.config.basicEnabled ? 1 : 0;
	bc.controllerLayout = NormalizedControllerLayout(o.config);
	bc.kernelCRC32     = o.config.kernelCRC32;
	bc.basicCRC32      = o.config.basicCRC32;

	// Resolve "(Altirra default for hardware)" — the picker option that
	// stores CRC32 = 0 — to the host's actual installed default-kernel
	// CRC32 BEFORE the wire encode.  Built-in Altirra kernels routinely
	// change CRC32 between releases, and "default kernel" is each
	// peer's local firmwaremanager preference, so two peers passing 0
	// would silently cold-boot with different ROMs.  Resolving here
	// puts an explicit CRC on the wire — the joiner then runs the
	// CRC-lookup path (FindKernelByCRC) and either finds a matching
	// installed firmware or fails clean with "kernel not installed",
	// surfaced as a snapshot-apply failure.  Same for BASIC.
	{
		ATNetplayProfile::PerGameOverrides ovTmp{};
		ovTmp.hardwareMode = bc.hardwareMode;
		ovTmp.memoryMode   = bc.memoryMode;
		ovTmp.videoStandard = bc.videoStandard;
		ovTmp.basicEnabled = bc.basicEnabled;
		ovTmp.kernelCRC32  = bc.kernelCRC32;
		ovTmp.basicCRC32   = bc.basicCRC32;
		ATNetplayProfile::ResolveDefaultFirmwareCRCs(ovTmp);
		bc.kernelCRC32 = ovTmp.kernelCRC32;
		bc.basicCRC32  = ovTmp.basicCRC32;
	}

	bc.gameFileCRC32   = CRC32OfHostedGame(o);
	ExtractExtensionInto(o.gamePath, bc.gameExtension);
	return bc;
}

void StartCoordForHostedGame(HostedGame& o) {
	if (ATNetplayGlue::HostExists(o.id.c_str())) return;
	if (!o.gamePath.empty()
		&& !ATGameMediaSourceAvailable(VDTextU8ToW(o.gamePath.c_str(), -1).c_str())) {
		DisableHostedGame(o.id);
		o.state = HostedGameState::Failed;
		o.lastError = "Game file unavailable. Reopen the original file and try again.";
		return;
	}

#if defined(__EMSCRIPTEN__)
	// M3.4 — broker session adoption.  When the broker page pre-
	// created a /v1/sessions entry and supplied (sessionId, token)
	// via ?broker=1&session=&token=&intent=&handle=&role=host, skip
	// PostLobbyCreate and adopt the broker-supplied identity in
	// place.  This avoids orphaning the broker-created session
	// (which would force the joiner page to poll the public listing
	// for the new (handle, cart) match before navigating).  The
	// adoption populates the same HostedGame state that a successful
	// Create response would, then calls OnLobbyCreateSucceeded to
	// drive the WSS handshake.
	//
	// The accessors below are defined in wasm_bridge.cpp and forward-
	// declared at file scope at the top of this file (function-body-
	// local `extern "C"` is ill-formed in C++ and rejected by emcc —
	// same trap fixed by commit b9c7773).  Active is gated by
	// ATWasmBrokerIsActive so a broker page that called the chrome-
	// suppression-only ATWasmSetBrokerActive (transition build) does
	// NOT trip adoption — only ATWasmAdoptBrokerSession populates
	// the session strings.
	{
		const bool brokerHost =
			ATWasmBrokerIsActive() && ATWasmBrokerRole() == 1;
		const char* sid = brokerHost ? ATWasmBrokerSessionId() : "";
		const char* tok = brokerHost ? ATWasmBrokerToken()     : "";
		if (brokerHost && *sid && *tok) {
			const uint64_t nowMs = (uint64_t)SDL_GetTicks();
			// Mirror the Create-success state set in ATNetplayUI_Poll
			// (ui_netplay.cpp:182, :246, :305).  Without these, the
			// reconcile loop would re-fire StartCoord and a stale
			// retry/inflight gate could block adoption from completing.
			o.createInFlight     = false;
			o.createRetryAfterMs = 0;
			o.boundPort          = 0;
			o.lastError.clear();
			o.state              = HostedGameState::Open;
			o.lastHeartbeatMs    = nowMs;   // arms next heartbeat
			++o.coordGen;                   // matches post-Create state

			// Determine the lobby section: WASM uses a single
			// configured lobby — pick the first enabled one.  Empty
			// lobbies list means lobby.ini is misconfigured; fall
			// through to legacy Create which will fail loudly.
			auto lobbiesNow = AllEnabledHttpLobbies();
			if (!lobbiesNow.empty()) {
				HostedGame::LobbyRegistration reg;
				reg.section   = lobbiesNow.front().section;
				reg.sessionId = sid;
				reg.token     = tok;
				o.lobbyRegistrations.clear();
				o.lobbyRegistrations.push_back(reg);

				// Drive the WSS handshake against the adopted
				// (sessionId, token).  This is exactly what the
				// Create-success branch in ATNetplayUI_Poll does at
				// ui_netplay.cpp:242 — refactor extracted to keep
				// the adoption path lockstep with the Create path.
				OnLobbyCreateSucceeded(o, reg.section,
				                       reg.sessionId, reg.token);
				g_ATLCNetplay("WASM host (%s): adopted broker "
					"session %s (no Create posted)",
					o.gameName.c_str(), reg.sessionId.c_str());
				// Adoption is one-shot.  Clear (sessionId, token)
				// from the broker context so a Disable→Enable cycle
				// of this HostedGame falls through to PostLobbyCreate
				// and publishes a fresh session — the broker record
				// will already be gone from the lobby (the host's WS
				// closed when the Disable ran StopCoord, and 3 s
				// later the lobby's WS-presence sweep deleted it).
				// The joiner handle/intent stay set for this approved
				// in-flight session. A later directory loss returns to
				// the broker instead of recreating an unapproved offer.
				ATWasmBrokerClearAdoption();
				return;
			}
		}
	}

	// An auto-accepting broker host must keep the exact directory
	// identity whose owner approved the join. Recreating a plain session
	// here (after a disconnect/retry) would lose that approval boundary.
	if (ATWasmBrokerIsActive() && ATWasmBrokerRole() == 1) {
		o.lastError = "The approved browser session ended. Start again from the lobby.";
		ATNetplayUI_EndSession();
		return;
	}

	// WASM (browser) host: WS handshake requires the lobby's host
	// token, which is only obtained from a successful Create.  Defer
	// StartHost until the Create response arrives in ATNetplayUI_Poll
	// (which then calls StartHostWss with sid+token).  Until then the
	// HostedGame sits in `Open` with no coordinator — joiners can't
	// see it yet because no lobby Create has succeeded.
	//
	// Two gates prevent flooding the lobby:
	//   1. createInFlight — set by PostLobbyCreate, cleared on
	//      response.  Blocks reconcile from re-firing while the
	//      previous Create's HTTP response is still in flight (would
	//      otherwise issue ~8 requests in 60 ms before round-trip).
	//   2. createRetryAfterMs — armed on Create failure to a fixed
	//      backoff so a misconfigured offer / down lobby doesn't
	//      trigger one Create per frame indefinitely.
	if (o.createInFlight) return;
	{
		const uint64_t nowMs = (uint64_t)SDL_GetTicks();
		if (o.createRetryAfterMs && nowMs < o.createRetryAfterMs) return;
	}
	o.boundPort = 0;
	o.lastError.clear();
	o.state = HostedGameState::Open;
	PostLobbyCreate(o);
	return;
#else
	uint8_t codeHash[16];
	const uint8_t* codePtr = FoldEntryCode(o, codeHash);

	ATNetplay::NetBootConfig bc = BuildBootConfig(o);

	bool ok = ATNetplayGlue::StartHost(
		o.id.c_str(),
		/*localPort*/        0,
		/*playerHandle*/     ResolvedNickname().c_str(),
		/*cartName*/         o.gameName.c_str(),
		/*osRomHash*/        0,
		/*basicRomHash*/     0,
		/*settingsHash*/     0,
		/*inputDelayFrames*/ (uint16_t)GetState().prefs.defaultInputDelayInternet,
		/*entryCodeHash*/    codePtr,
		/*bootConfig*/       bc);
	if (!ok) {
		const char* err = ATNetplayGlue::HostLastError(o.id.c_str());
		o.lastError = (err && *err) ? err : "Failed to start host";
		o.state     = HostedGameState::Failed;
		return;
	}
	o.boundPort = ATNetplayGlue::HostBoundPort(o.id.c_str());
	o.lastError.clear();
	o.state = HostedGameState::Open;

	// Always prompt the host on incoming joins — the coordinator holds
	// every arriving Hello until the host clicks Allow / Deny in the
	// modal that ReconcileHostedGames raises.  Auto-accept was removed
	// because a peer should never be able to slip onto the user's
	// machine without an explicit confirmation.
	ATNetplayGlue::HostSetPromptAccept(o.id.c_str(), true);

	PostLobbyCreate(o);
#endif
}

void StopCoordForHostedGame(HostedGame& o) {
	// Bump the coord generation BEFORE PostLobbyDelete so any Create
	// requests that are still in flight when this teardown runs
	// (their HTTP responses haven't landed yet) get invalidated when
	// they eventually return.  Without this bump, a late Create
	// response would register a session pointing at a torn-down
	// port; the next StartCoord would post a fresh Create, the
	// dedup-on-replace logic would Delete the old one, but in the
	// gap the joiner could see the stale row in the lobby's session
	// list and target the dead port.  Bumping invalidates the
	// in-flight Create's gen so its response goes straight to
	// orphan-Delete.
	++o.coordGen;
	PostLobbyDelete(o);
	ATNetplayGlue::StopHost(o.id.c_str());
	o.boundPort = 0;
}

// -------------------------------------------------------------------
// Activity state machine — derived each frame.
// -------------------------------------------------------------------

// True iff any of our hostedGames is in a live-play coordinator phase.
//
// Resyncing and Desynced are mid-flight states from which the
// coordinator is expected to recover into Lockstepping (or surface a
// real terminal phase like Ended/Failed).  They MUST be treated as
// "in session" so the activity edge in ReconcileHostedGames doesn't
// fire ATNetplayProfile::EndSession mid-resync — that would tear
// down the canonical session profile while the resync transfer is
// still in flight.
bool IsSessionPhase(ATNetplayGlue::Phase phase) {
	using P = ATNetplayGlue::Phase;
	return phase == P::Handshaking || phase == P::SendingSnapshot
		|| phase == P::ReceivingSnapshot || phase == P::SnapshotReady
		|| phase == P::Lockstepping || phase == P::Resyncing
		|| phase == P::Desynced;
}

bool AnyHostedGameInSession() {
	for (auto& o : GetState().hostedGames) {
		using P = ATNetplayGlue::Phase;
		P p = ATNetplayGlue::HostPhase(o.id.c_str());
		if (IsSessionPhase(p)) return true;
	}
	return false;
}

// True iff we joined someone's session.  See AnyHostedGameInSession
// for why Resyncing and Desynced count as "in session".
bool JoinerInSession() {
	using P = ATNetplayGlue::Phase;
	P p = ATNetplayGlue::JoinPhase();
	return IsSessionPhase(p);
}

} // anonymous

// -------------------------------------------------------------------
// Public
// -------------------------------------------------------------------

// Public counterpart to the anon-namespace PostLobbyDelete that takes
// an entire HostedGame.  Used by the lobby Create response handler
// in ui_netplay.cpp to clean up a session that got displaced by a
// later Create response (Enable/Disable/Enable race) — the displaced
// session is no longer in any HostedGame's lobbyRegistrations, so
// the standard PostLobbyDelete can't reach it.  Without this, the
// orphan stays listed for the lobby's TTL window, advertising a UDP
// port no coord listens on, and joiners that pick it up never reach
// the live host.
void PostLobbyDeleteForSession(const std::string& section,
                               const std::string& sessionId,
                               const std::string& token) {
	if (section.empty() || sessionId.empty() || token.empty()) return;

	for (const auto& L : AllEnabledHttpLobbies()) {
		if (L.section != section) continue;
		LobbyRequest req{};
		req.op        = LobbyOp::Delete;
		req.endpoint  = L.endpoint;
		req.sessionId = sessionId;
		req.token     = token;
		GetWorker().Post(std::move(req), section);
		g_ATLCNetplay("lobby: posted Delete for orphan session %s "
			"(section \"%s\")", sessionId.c_str(), section.c_str());
		return;
	}
	// Section was removed from lobby.ini between Create and the
	// orphan-detection: nothing we can do; the lobby's TTL will
	// eventually evict the session.
	g_ATLCNetplay("lobby: cannot Delete orphan session %s — "
		"section \"%s\" no longer in lobby.ini",
		sessionId.c_str(), section.c_str());
}

void SyncDeleteAllRegistrationsForShutdown() {
	// Race we are closing: ATNetplayUI_Shutdown() previously called
	// PostLobbyDelete (async) and then immediately stopped the
	// worker.  LobbyWorker::Stop() joins the thread and clears the
	// in-queue, so any Delete that hadn't been dequeued yet was
	// silently dropped — leaving the session listed in the lobby
	// for up to its TTL (60 s).  This helper bypasses the worker
	// and calls LobbyClient::Delete inline, with a tight per-call
	// timeout, so app exit completes the deletes when reachable
	// and isn't held up when not.  Total worst case: N×timeoutMs
	// (typically << 100 ms total against the live lobby).
	auto lobbies = AllEnabledHttpLobbies();
	if (lobbies.empty()) return;

	constexpr uint32_t kShutdownDeleteTimeoutMs = 1500;

	for (auto& o : GetState().hostedGames) {
		for (const auto& reg : o.lobbyRegistrations) {
			if (reg.sessionId.empty() || reg.token.empty()) continue;

			ATNetplay::LobbyEndpoint epCopy;
			bool epFound = false;
			for (const auto& L : lobbies) {
				if (L.section == reg.section) {
					epCopy = L.endpoint;
					epFound = true;
					break;
				}
			}
			if (!epFound) continue;

			// Override the endpoint's normal 2 s timeout with our
			// tighter shutdown budget so app exit isn't held up
			// when the lobby is unreachable.
			epCopy.timeoutMs = kShutdownDeleteTimeoutMs;

			ATNetplay::LobbyClient client(epCopy);
			bool ok = client.Delete(reg.sessionId, reg.token);
			g_ATLCNetplay(
				"shutdown: sync DELETE session %s @ %s — %s (status=%d)",
				reg.sessionId.c_str(), reg.section.c_str(),
				ok ? "ok" : "failed", client.LastStatus());
		}
		// Clear so the subsequent DisableHostedGame loop in
		// ATNetplayUI_Shutdown sees nothing to delete and skips
		// the async PostLobbyDelete branch (PostLobbyDelete
		// iterates an empty vector cleanly; coord-stop and
		// NAT-PMP release still run).
		o.lobbyRegistrations.clear();
	}
}

void RecoverLobbyRegistration(HostedGame& offer, const std::string& section) {
	if (!offer.enabled) return;
#if defined(__EMSCRIPTEN__)
	if (ATWasmBrokerIsActive() && ATWasmBrokerRole() == 1) {
		// A broker approval belongs to its original directory identity.
		// Recreating a plain waiting session would drop that authority
		// while this browser host still auto-accepts incoming handshakes.
		offer.lastError = "The approved browser session is no longer available.";
		ATNetplayUI_EndSession();
		return;
	}
	if (ATNetplayGlue::HostPhase(offer.id.c_str()) != ATNetplayGlue::Phase::WaitingForJoiner) {
		offer.lastError = "Lobby registration was lost; the current match will not migrate.";
		return;
	}
#endif
	auto& registrations = offer.lobbyRegistrations;
	const auto entry = std::find_if(registrations.begin(), registrations.end(),
		[&](const auto& reg) { return reg.section == section; });
	if (entry == registrations.end()) return; // another failed heartbeat already recovered
	registrations.erase(entry);
	#if defined(__EMSCRIPTEN__)
	ATNetplayGlue::StopHost(offer.id.c_str());
	++offer.lobbyCandidateIndex;
	PostLobbyCreate(offer);
#else
	PostLobbyCreate(offer, section);
#endif
}

void OnLobbyCreateSucceeded(HostedGame& o,
                            const std::string& section,
                            const std::string& sessionId,
                            const std::string& token) {
#if defined(__EMSCRIPTEN__)
	// First successful Create per offer triggers the WSS handshake.
	// Subsequent multi-lobby Creates (different `section`) just add a
	// LobbyRegistration; the WS is already open against ONE lobby
	// (the bridge keys on sid+role and there's only one host slot).
	if (ATNetplayGlue::HostExists(o.id.c_str())) return;
	if (sessionId.empty() || token.empty()) return;

	auto lobbiesNow = AllEnabledHttpLobbies();
	const ATNetplay::LobbyEndpoint* ep = nullptr;
	for (const auto& L : lobbiesNow) {
		if (L.section == section) { ep = &L.endpoint; break; }
	}
	if (!ep) return;

	uint8_t codeHash[16];
	const uint8_t* codePtr = FoldEntryCode(o, codeHash);
	ATNetplay::NetBootConfig bc = BuildBootConfig(o);

	std::string advertised;
	for (const auto& reg : o.lobbyRegistrations)
		if (reg.section == section) { advertised = reg.webSocketUrl; break; }
	const std::string webSocketUrl = ATNetplay::LobbyWebSocketUrl(*ep, advertised);
	bool ok = ATNetplayGlue::StartHostWss(
		o.id.c_str(),
		webSocketUrl.c_str(),
		sessionId.c_str(),
		token.c_str(),
		ResolvedNickname().c_str(),
		o.gameName.c_str(),
		/*osRomHash*/    0,
		/*basicRomHash*/ 0,
		/*settingsHash*/ 0,
		(uint16_t)GetState().prefs.defaultInputDelayInternet,
		codePtr,
		bc);
	if (ok) {
		ATNetplayGlue::HostSetPromptAccept(o.id.c_str(), true);
		g_ATLCNetplay("WASM host (%s): WSS opened on lobby=%s sid=%s",
			o.gameName.c_str(), ep->host.c_str(), sessionId.c_str());
	} else {
		const char* err = ATNetplayGlue::HostLastError(o.id.c_str());
		o.lastError = (err && *err) ? err : "Failed to open WSS to lobby";
		o.state = HostedGameState::Failed;
	}
#else
	(void)o; (void)section; (void)sessionId; (void)token;
#endif
}

void EnableHostedGame(const std::string& gameId) {
	HostedGame* o = FindHostedGame(gameId);
	if (!o) return;
	if (o->enabled) return;   // already enabled; nothing to do
	ActivateLobbyAccess();

	// Enforce the parallel-enabled cap (matches the server-side
	// kMaxHostedGamesPerHost gate).  Counting peers explicitly here —
	// rather than relying on size() — lets the saved list grow without
	// bound while still capping how many are advertised at once.  The
	// list view shows a "5/5 active" hint when the cap is reached so
	// the user knows to disable one before enabling another.
	State& st = GetState();
	size_t enabledCount = 0;
	for (const auto& g : st.hostedGames) if (g.enabled) ++enabledCount;
	if (enabledCount >= State::kMaxEnabledHostedGames) {
		o->lastError = "Already running the maximum number of "
			"simultaneous hosted games.  Disable one first.";
		return;
	}

	o->enabled = true;
	SaveToRegistry();
	// The reconcile loop will actually start the coordinator on the
	// next tick (or immediately via below path if caller polls now).
}

void DisableHostedGame(const std::string& gameId) {
	HostedGame* o = FindHostedGame(gameId);
	if (!o) return;
	o->enabled = false;
	StopCoordForHostedGame(*o);
	o->state = HostedGameState::Off;
	// Clear liveness fields so the list no longer claims "up Xm" for a
	// disabled row.  Re-armed on the next heartbeat when re-enabled.
	o->currentPlayers  = 0;
	o->hostStartedAtMs = 0;
	SaveToRegistry();
}

void RemoveHostedGame(const std::string& gameId) {
	HostedGame* o = FindHostedGame(gameId);
	if (!o) return;
	StopCoordForHostedGame(*o);
	auto& v = GetState().hostedGames;
	v.erase(std::remove_if(v.begin(), v.end(),
		[&](const HostedGame& x){ return x.id == gameId; }),
		v.end());
	SaveToRegistry();
}

void ReconcileHostedGames(uint64_t nowMs) {
	State& st = GetState();
	// This driver can open coordinators, perform NAT discovery, and post
	// lobby requests. It must remain completely dormant until an explicit
	// Online Play action activates network access for this process.
	if (!IsLobbyAccessActivated())
		return;

	// 1. Compute UserActivity from coordinator phases.
	UserActivity prev = st.activity;
	if (AnyHostedGameInSession() || JoinerInSession()) {
		st.activity = UserActivity::InSession;
	} else if (st.activity == UserActivity::InSession) {
		// Session just ended.  Drop back to Idle (or PlayingLocal if
		// a local-play event fires separately via
		// ActivityTrack_OnLocalPlayStart).
		st.activity = UserActivity::Idle;
	}

	// Session-end edge: if we were InSession last tick and aren't
	// now, tear down the canonical netplay profile and switch back
	// to the user's pre-session profile.  Idempotent — safe even if
	// EndSession was already invoked synchronously by the explicit
	// Leave path or by the glue cleanup hook on app shutdown.
	if (prev == UserActivity::InSession &&
	    st.activity != UserActivity::InSession &&
	    ATNetplayProfile::IsActive()) {
		ATNetplayProfile::EndSession();
		// In-app feedback so the user knows their normal config
		// came back.  Platform notifications don't cover this
		// since nothing "arrived" — the session simply ended.
		PushToast(ATNetplayProfile::WasGameRestored()
			? "Session ended — your previous game and settings were restored."
			: "Session ended — your settings and media were restored, but the running game could not be resumed.",
			ATNetplayProfile::WasGameRestored() ? ToastSeverity::Info : ToastSeverity::Warning, 5000);
	}

	// Stamp the joiner-side "waiting since" clock on the None → non-None
	// edge; clear it when the joiner returns to None (or reaches a
	// terminal phase) so a retry starts fresh.
	{
		using P = ATNetplayGlue::Phase;
		const P jp = ATNetplayGlue::JoinPhase();
		const bool active = (jp != P::None && jp != P::Idle);
		if (active && st.session.joinStartedMs == 0) {
			st.session.joinStartedMs = nowMs;
		} else if (!active && st.session.joinStartedMs != 0) {
			st.session.joinStartedMs = 0;
		}
	}

	// 1b. Pending-accept queue — every tick we pull the full coord
	//     queue across all hosted games and mirror it into
	//     st.session.pendingRequests.  The UI renders one row per
	//     entry, each with its own arrival time for the "Requested Xs
	//     ago" counter.  Auto-decline, Allow, Deny are driven by the
	//     AcceptJoinPrompt screen; this loop only does mirroring.
	{
#if defined(__EMSCRIPTEN__)
		// M3.4 — broker auto-accept pre-pass.  When the user came in
		// via ?broker=1&role=host, the broker page is the gatekeeper:
		// the host already clicked "Allow" there, the lobby auto-
		// accepted the broker-approved intent, and the joiner's WSS
		// upgrade against this session id was authorised by the
		// lobby.  Any pending Hello that reaches us is therefore a
		// connection the broker has already vetted — showing the
		// in-emulator AcceptJoinPrompt would be a duplicate approval
		// step from the user's perspective, and (since the broker
		// host is on the lobby page in another tab) one they cannot
		// see, so the prompt's 20-s auto-decline fires and the
		// joiner gets reason code 8 (HostRejected).
		//
		// We auto-accept the pending request unconditionally for any
		// HostedGame in broker host mode.  We prefer matching the
		// broker-supplied joiner handle when one was passed
		// (?join_handle=) so the log line and any future per-joiner
		// gating remains accurate, but we DO NOT make handle match a
		// hard requirement — URL handle and NetHello handle have
		// historically diverged (URL trim vs registry-stored prefs
		// vs NetHello fixed-length pad), and a missed match leaves
		// the host stuck on the prompt modal indefinitely.  The
		// lobby's approved-intent-bound ticket is the authority for
		// "is this joiner allowed in"; the in-emulator prompt is for
		// the non-broker public-listing scenario, not this one.
		//
		// HostAcceptPending clears the entire pending queue for a
		// HostedGame on the first match (the joiner is now adopted;
		// the host's phase advances to SendingSnapshot).  So one
		// accept per game per pre-pass is the most we'll ever fire.
		if (ATWasmBrokerIsActive() && ATWasmBrokerRole() == 1) {
			const char* expectedHandlePtr = ATWasmBrokerJoinerHandle();
			const std::string expectedHandle =
				expectedHandlePtr ? expectedHandlePtr : "";
			for (auto& o : st.hostedGames) {
				const size_t n = ATNetplayGlue::HostPendingCount(o.id.c_str());
				if (n == 0) continue;
				size_t pickIdx = n;   // n == "no pick yet"
				char pickHandle[40] = {};
				bool matchedByHandle = false;
				if (!expectedHandle.empty()) {
					for (size_t i = 0; i < n; ++i) {
						char handle[40] = {};
						if (!ATNetplayGlue::HostPendingAt(o.id.c_str(), i,
								handle, sizeof handle, nullptr)) continue;
						if (expectedHandle == handle) {
							pickIdx = i;
							std::memcpy(pickHandle, handle, sizeof pickHandle);
							matchedByHandle = true;
							break;
						}
					}
				}
				if (pickIdx == n) {
					if (!ATNetplayGlue::HostPendingAt(o.id.c_str(), 0,
							pickHandle, sizeof pickHandle, nullptr))
						continue;
					pickIdx = 0;
				}
				ATNetplayGlue::HostAcceptPending(o.id.c_str(), pickIdx);
				g_ATLCNetplay("broker host: auto-accepted joiner '%s' "
					"(intent=%s, handle-match=%s, expected='%s')",
					pickHandle,
					ATWasmBrokerIntentId(),
					matchedByHandle ? "yes" : "no (broker authority)",
					expectedHandle.c_str());
			}
		}
#endif

		std::vector<Session::PendingJoinRequest> next;
		for (auto& o : st.hostedGames) {
			const size_t n = ATNetplayGlue::HostPendingCount(o.id.c_str());
			for (size_t i = 0; i < n; ++i) {
				char handle[40] = {};
				uint64_t arrivedMs = 0;
				if (!ATNetplayGlue::HostPendingAt(o.id.c_str(), i,
						handle, sizeof handle, &arrivedMs)) continue;
				Session::PendingJoinRequest r;
				r.hostedGameId = o.id;
				r.gameName     = o.gameName;
				r.handle       = handle;
				r.arrivedMs    = arrivedMs;
				next.push_back(std::move(r));
			}
		}

		const bool wasEmpty = st.session.pendingRequests.empty();
		const bool isEmpty  = next.empty();

		// On any new entry (wasn't there last tick), fire a
		// per-request notification so an AFK host sees each arrival.
		if (!isEmpty) {
			for (const auto& r : next) {
				bool already = false;
				for (const auto& p : st.session.pendingRequests) {
					if (p.hostedGameId == r.hostedGameId
					    && p.handle       == r.handle
					    && p.arrivedMs    == r.arrivedMs) {
						already = true; break;
					}
				}
				if (already) continue;
				char msg[160];
				std::snprintf(msg, sizeof msg,
					"%s wants to join %s",
					r.handle.empty() ? "Someone" : r.handle.c_str(),
					r.gameName.c_str());
				ATNetplayUI_Notify("Join request", msg);
			}
		}

		st.session.pendingRequests = std::move(next);

		if (wasEmpty && !isEmpty) {
			// 0 → N: save the user's current context so a full reject
			// can put them back exactly where they were, pause the sim
			// so nothing else steals attention, and navigate to the
			// prompt screen (the Gaming-Mode overlay also renders on
			// top, but flipping screen here covers the Desktop build
			// and keeps the back-stack consistent).
			st.session.promptSavedScreen = st.screen;
			st.session.promptSavedMobile = (int)g_mobileState.currentScreen;
			st.session.promptSavedValid  = true;
			if (!g_sim.IsPaused()) {
				g_sim.Pause();
				st.session.promptPausedSim = true;
			} else {
				st.session.promptPausedSim = false;
			}
			Navigate(Screen::AcceptJoinPrompt);
		} else if (!wasEmpty && isEmpty) {
			// Last entry resolved — reject-all, joiner-cancel, accept,
			// or auto-decline timeout.  Routing depends on WHY the
			// queue emptied:
			//
			//   Accept   → the host is now playing the online game,
			//              so close every netplay overlay and any
			//              full-screen mobile sheet that was open
			//              before the prompt fired.  Anything else
			//              (Settings, Hosted Games, etc) leaves the
			//              user staring at a stale UI on top of the
			//              live game until they manually dismiss it,
			//              which is the bug the host-side reported as
			//              "I approved the join, the game is running,
			//              but Settings is still showing."  The
			//              promptSavedValid clear that the screens.cpp
			//              Accept handler does is what gets us here:
			//              we treat "no saved context" as "Accept
			//              path — go to the bare emulator."
			//
			//   Reject / RejectAll / auto-decline / joiner-cancel →
			//              the host did NOT change emulators, so
			//              restore whatever screen was open before
			//              the prompt fired.  promptSavedValid is
			//              still true on these paths (only Accept
			//              clears it) so we hit the restore branch.
			if (st.screen == Screen::AcceptJoinPrompt) {
				if (st.session.promptSavedValid) {
					st.screen = st.session.promptSavedScreen;
					g_mobileState.currentScreen =
						(ATMobileUIScreen)st.session.promptSavedMobile;
				} else {
					// Accept path: close the netplay overlay AND the
					// mobile UI sheet so the host sees the running
					// game immediately.  Navigate(Closed) drives the
					// netplay dispatcher's early-out
					// (ATNetplayUI_IsActive returns false) and
					// ATMobileUIScreen::None is the in-game state
					// (ui_mobile.cpp:696).
					Navigate(Screen::Closed);
					g_mobileState.currentScreen =
						ATMobileUIScreen::None;
				}
			}
			if (st.session.promptPausedSim && g_sim.IsPaused()) {
				g_sim.Resume();
			}
			st.session.promptPausedSim = false;
			st.session.promptSavedValid = false;
		}
		// N → M with both non-empty: nothing to do; the prompt just
		// re-renders the refreshed list on its next frame.
	}

	// 2. Per-offer reconciliation: sync coordinator / lobby to the
	//    (activity, enabled) tuple.
	for (auto& o : st.hostedGames) {
		using P = ATNetplayGlue::Phase;
		P p = ATNetplayGlue::HostPhase(o.id.c_str());
		bool coordRunning = (p != P::None);

		// Mirror phase → offer state.
		o.state = PhaseToHostedGameState(p, o.enabled, o.state);

		// If this offer is *in* a session, it MUST stay listed.
		const bool thisInSession = IsSessionPhase(p);

		// Edge detection on lastPhase → current phase.  First time we
		// see a non-Waiting non-None phase, a peer has connected:
		// queue up the boot+snapshot chain, fire a notification, and
		// remove the offer from the lobby (so third-party browsers
		// don't see it as joinable).
		uint8_t newPhase = (uint8_t)p;
		// Capture pre-update phase so the heartbeat block below can
		// detect "we just changed state" — without this, lastPhase
		// gets updated in this if-block and the later edge test
		// would always evaluate false.
		const uint8_t prevPhase = o.lastPhase;
		if (newPhase != o.lastPhase) {
			bool nowHandshake =
				newPhase == (uint8_t)P::Handshaking ||
				newPhase == (uint8_t)P::SendingSnapshot;
			// Edge: coord just transitioned into a session phase.  The
			// snapshotQueued flag is our idempotency guard — we only
			// want to boot+serialise ONCE per session.  We used to also
			// gate on `lastPhase == WaitingForJoiner`, but that missed
			// fast transitions where Poll() drains multiple packets
			// before ReconcileHostedGames sees the coord, skipping straight
			// to SendingSnapshot.
			if (nowHandshake && !o.snapshotQueued) {
				o.snapshotQueued = true;
				// Boot the offer's image first so CreateSnapshot
				// captures a running session.  The activity hook
				// sees InSession and suppresses the PlayingLocal
				// flip on the resulting EXELoad.
				if (!o.gamePath.empty()) {
					// Use the netplay-specific boot path (no compat
					// dialog gate; always Resume).  Leaving the sim
					// paused would capture a paused state into the
					// snapshot and both sides would show a frozen
					// screen after Lockstepping.  path1 = gameId,
					// path2 = gamePath so the handler can surface
					// failures back to the offer row.
					ATUIPushDeferred2(kATDeferred_NetplayHostBoot,
						o.id.c_str(), o.gamePath.c_str());
				}
				// Then serialise + submit to the coordinator.  The
				// path slot carries the offer id (UTF-8).
				ATUIPushDeferred(kATDeferred_NetplayHostSnapshot,
					o.id.c_str(), 0);

				// v2: don't delete the listing — flip its state to
				// "playing" on the next heartbeat instead.  That keeps
				// the lobby visibly active (Browser greys it as
				// "In session" rather than hiding it) while still
				// preventing third parties from trying to connect.
				// The state transition is sent below in the heartbeat
				// fan-out.

				char msg[160];
				std::snprintf(msg, sizeof msg,
					"A peer is connecting to %s…",
					o.gameName.c_str());
				ATNetplayUI_Notify("Peer connecting", msg);

				// In-app toast so the host sees the event even when
				// no platform-notify backend is available (Android
				// foreground, Wayland without libnotify, etc.) and
				// even when they're buried in Settings / Game Library
				// and would otherwise miss the window-flash cue.
				char toast[192];
				std::snprintf(toast, sizeof toast,
					"Peer joined — switching to %s.",
					o.gameName.c_str());
				PushToast(toast, ToastSeverity::Success, 4000);
			}

			// Edge: host coord just entered Lockstepping.  The host
			// sim has been paused since ColdReset inside
			// kATDeferred_NetplayHostBoot so that the snapshot
			// captured for the joiner represents the same frame
			// the host is currently on.  Resume now — from here
			// on the lockstep gate in main_sdl3.cpp drives the
			// sim in lockstep with the peer.
			if (newPhase == (uint8_t)P::Lockstepping &&
			    o.lastPhase != (uint8_t)P::Lockstepping) {
				g_sim.Resume();
			}

			// Clear the queue flag when returning to a pre-session
			// phase so the next session fires boot+snapshot again.
			if (!thisInSession) {
				o.snapshotQueued = false;
			}
			o.lastPhase = newPhase;
		}

		// Decide desired state.
		bool wantRunning = o.enabled &&
			(st.activity == UserActivity::Idle || thisInSession);

		// Coords in Ended/Desynced/Failed are *technically* alive (the
		// FindHost/HostExists check returns true) but the protocol is
		// terminal and the socket no longer accepts handshakes.  If we
		// still want this offer listed, recycle: tear the dead one
		// down and start a fresh coord.  Without this the lobby would
		// keep showing the row as "waiting" after a session ended,
		// but joiners hitting it would time out.
		const bool coordTerminal = coordRunning &&
			(p == P::Ended || p == P::Failed);

		if (wantRunning && !coordRunning) {
			StartCoordForHostedGame(o);
		} else if (wantRunning && coordTerminal) {
			StopCoordForHostedGame(o);
			StartCoordForHostedGame(o);
		} else if (!wantRunning && coordRunning && !thisInSession) {
			StopCoordForHostedGame(o);
			o.state = HostedGameState::Paused;
		}

		// Always prompt on incoming joins — idempotent per-frame sync so
		// a coord that was started before the user flipped some future
		// setting still picks up the correct gate.
		if (coordRunning) {
			ATNetplayGlue::HostSetPromptAccept(o.id.c_str(), true);
		}

		// Push the relay context to the coordinator EVERY tick (not
		// only when the heartbeat is due).  Reason: the Create-result
		// handler in ui_netplay.cpp stamps `lastHeartbeatMs = nowMs`
		// the moment the lobby registration is received, which makes
		// the heartbeat-due block below skip its first iteration for
		// up to 30 s.  Hoisting the SetRelayContext call out of that
		// block lets MaybePrearmRelay see mLobbyRelayKnown=true on
		// the very first Poll tick after Create returns — that is
		// what makes "relay-first" actually relay-first instead of
		// waiting another 30 s for the next heartbeat.  The call is
		// idempotent (it just memcpy's sessionId + resolves the
		// lobby endpoint), so per-tick frequency is harmless.
		if (coordRunning && !o.lobbyRegistrations.empty()) {
			auto lobbiesNow = AllEnabledHttpLobbies();
			for (const auto& reg : o.lobbyRegistrations) {
				if (reg.sessionId.empty() || reg.token.empty())
					continue;
				const ATNetplay::LobbyEndpoint *ep = nullptr;
				for (const auto& L : lobbiesNow) {
					if (L.section == reg.section) { ep = &L.endpoint; break; }
				}
				if (!ep) continue;
				char lobbyHostPort[128];
				std::snprintf(lobbyHostPort, sizeof lobbyHostPort,
					"%s:%u", ep->host.c_str(),
					(unsigned)reg.relayPort);
				ATNetplayGlue::HostSetRelayContext(
					o.id.c_str(),
					reg.sessionId.c_str(),
					lobbyHostPort, reg.token.c_str());
			}
		}

		// Periodic heartbeat to every lobby this offer is registered
		// with.  A slow/dead lobby here doesn't block the others
		// because each Heartbeat request is independent.
		if (coordRunning && !o.lobbyRegistrations.empty()) {
			// Pre-Lockstepping the heartbeat is the only path that
			// carries the joiner's peer-hint to the host, and a
			// joiner's handshake timeout is kRelayFailTimeoutMs (25 s).
			// A 30 s heartbeat interval can therefore lose the race
			// outright — the joiner times out before the host's next
			// poll arrives.  Drop to 5 s while the offer is still
			// waiting for / accepting a join so peer-hints land
			// well inside the joiner's budget; bump back to 30 s once
			// Lockstepping starts since the live session no longer
			// depends on heartbeat-delivered hints (relay traffic
			// keeps everything refreshed) and we want to minimize
			// lobby HTTP load.  The lobby session TTL is 60 s, so
			// either interval keeps the listing alive.
			// Host phases only — joiner phases (ReceivingSnapshot,
			// SnapshotReady) cannot appear here because this loop runs
			// over the host's HostedGames.
			const bool preLockstep =
				(p == P::WaitingForJoiner ||
				 p == P::Handshaking ||
				 p == P::SendingSnapshot);
			// Heartbeat cadence (paired with the 15 s lobby TTL): 3 s
			// while waiting for / handshaking a join (peer-hint must
			// land before the joiner's 25 s relay timeout) and 5 s
			// once Lockstepping is live (relay traffic carries hints,
			// so we just need to keep the lobby listing alive).
			const uint64_t kHeartbeatMs = preLockstep ? 3000 : 5000;
			// Edge: as soon as we transition into / out of a session
			// phase, send an immediate heartbeat with the new state so
			// the lobby's "in play" indicator updates promptly instead
			// of waiting up to 30 s for the next periodic tick.
			// Compare against prevPhase (lastPhase has already been
			// updated above to newPhase by the time we reach here).
			const bool stateEdge = (newPhase != prevPhase) &&
				(o.lastHeartbeatMs != 0);
			if (o.lastHeartbeatMs == 0
			    || nowMs - o.lastHeartbeatMs >= kHeartbeatMs
			    || stateEdge) {
				auto lobbies = AllEnabledHttpLobbies();
				const int playerCount = thisInSession ? 2 : 1;
				const char *state = thisInSession
					? ATLobby::kStatePlaying : ATLobby::kStateWaiting;
				// Mirror into the HostedGame so the UI can render a
				// live "N/M players · up 5m" subtitle without reaching
				// into the lobby worker.  maxPlayers mirrors the
				// CreateRequest default of 2 (same constant used at
				// BuildCreateRequest).
				o.currentPlayers = (uint32_t)playerCount;
				o.maxPlayers     = 2;
				if (o.hostStartedAtMs == 0)
					o.hostStartedAtMs = nowMs;
				for (const auto& reg : o.lobbyRegistrations) {
					if (reg.sessionId.empty() || reg.token.empty())
						continue;
					const ATNetplay::LobbyEndpoint *ep = nullptr;
					for (const auto& L : lobbies) {
						if (L.section == reg.section) { ep = &L.endpoint; break; }
					}
					if (!ep) continue;

					// v4 two-sided punch: relay context is now
					// pushed every tick from the hoisted block
					// above, so we don't need to refresh it here.
					LobbyRequest req{};
					req.op          = LobbyOp::Heartbeat;
					req.endpoint    = *ep;
					req.sessionId   = reg.sessionId;
					req.token       = reg.token;
					req.playerCount = playerCount;
					req.state       = state;
					// Tag so the result handler can route peer-hints
					// carried in the heartbeat response back to this
					// HostedGame's coordinator (via HostIngestPeerHint).
					req.tag         = OfferTag(o);
					GetWorker().Post(std::move(req), reg.section);
				}
				o.lastHeartbeatMs = nowMs;
			}
		}

		// NAT-PMP / PCP lease refresh.  The router granted a mapping
		// with `natPmpLifetimeSec` at Create time; after that elapses
		// the external→internal forward disappears and any joiner
		// attempting to reach the mapped srflx gets no response.
		// RFC 6886 §3.7 recommends renewing at half-lifetime, which
		// gives the renew a full second half-lifetime to land before
		// the mapping would actually drop.  Only fire once per
		// half-lifetime per HostedGame — natPmpRefreshInFlight is
		// cleared when the worker result arrives (ok or error).
		if (!o.natPmpProtocol.empty() &&
		    o.natPmpInternalPort != 0 &&
		    o.natPmpLifetimeSec  != 0 &&
		    o.natPmpAcquiredMs   != 0 &&
		    !o.natPmpRefreshInFlight) {
			const uint64_t halfLifeMs =
				(uint64_t)o.natPmpLifetimeSec * 500ull;  // /2 * 1000
			const uint64_t dueAt =
				std::max<uint64_t>(
					o.natPmpAcquiredMs + halfLifeMs,
					o.natPmpRetryAfterMs);
			if (nowMs >= dueAt) {
				LobbyRequest req{};
				req.op                      = LobbyOp::PortMapRefresh;
				req.portRefreshInternalPort = o.natPmpInternalPort;
				req.portRefreshLifetimeSec  = o.natPmpLifetimeSec;
				req.tag                     = OfferTag(o);
				o.natPmpRefreshInFlight = true;
				g_ATLCNetplay("NAT-PMP: refreshing mapping for \"%s\" "
					"(port %u, %us into %us lease)",
					o.gameName.c_str(),
					(unsigned)o.natPmpInternalPort,
					(unsigned)((nowMs - o.natPmpAcquiredMs) / 1000),
					(unsigned)o.natPmpLifetimeSec);
				GetWorker().Post(std::move(req), "");
			}
		}
	}
}

void ActivityTrack_OnLocalPlayStart() {
	State& st = GetState();
	if (st.activity == UserActivity::InSession) return;
	st.activity = UserActivity::PlayingLocal;
}

void ActivityTrack_OnLocalPlayStop() {
	State& st = GetState();
	if (st.activity == UserActivity::PlayingLocal)
		st.activity = UserActivity::Idle;
}

// -------------------------------------------------------------------
// Join (unchanged single-session semantics)
// -------------------------------------------------------------------

void StartHostingAction() {
	// This function is also called by WASM/CLI deep links that may not have
	// navigated through an in-emulator Netplay screen first.
	ActivateLobbyAccess();
	State& st = GetState();
	if (st.session.pendingCartName.empty()) {
		st.session.lastError =
			"No game selected.  Open Host Games to add one.";
#if defined(__EMSCRIPTEN__)
		if (ATWasmBrokerIsActive()) {
			ATWasmBrokerSessionEnded(0);
			return;
		}
#endif
		Navigate(Screen::Error);
		return;
	}

	// Find or create an offer for this cart.  We de-dup by
	// (gamePath, isPrivate, entryCode) so the same cart added twice
	// doesn't produce duplicate lobby listings.
	HostedGame* existing = nullptr;
	for (auto& o : st.hostedGames) {
		if (o.gamePath == st.session.pendingCartPath
		    && o.isPrivate == st.session.hostingPrivate
		    && o.entryCode == st.session.hostingEntryCode
		    && o.config.controllerLayout == st.session.hostingControllerLayout) {
			existing = &o; break;
		}
	}

	std::string id;
	if (existing) {
		id = existing->id;
		// Don't pre-flip enabled here; let EnableHostedGame's
		// at-cap check decide whether the row goes live now.
	} else {
		if (st.hostedGames.size() >= State::kMaxHostedGames) {
			// Soft cap on the saved-list size (kMaxHostedGames=256).
			// You'd have to add hundreds of games to ever hit this.
			st.session.lastError =
				"Saved hosted-games list is full — remove some "
				"unused entries before adding new ones.";
#if defined(__EMSCRIPTEN__)
			if (ATWasmBrokerIsActive()) {
				ATWasmBrokerSessionEnded(0);
				return;
			}
#endif
			Navigate(Screen::Error);
			return;
		}
		HostedGame o;
		o.id           = GenerateHostedGameId();
		o.gamePath     = st.session.pendingCartPath;
		o.gameName     = st.session.pendingCartName;
		o.cartArtHash  = st.session.pendingCartArtHash;
		o.isPrivate    = st.session.hostingPrivate;
		o.entryCode    = st.session.hostingEntryCode;
		o.config.controllerLayout = st.session.hostingControllerLayout;
		NormalizeControllerLayout(o.config);
		// Start disabled; EnableHostedGame below applies the
		// kMaxEnabledHostedGames cap and only flips it live if there's
		// a free slot.  The user can rotate which 5 of their library
		// are live without resizing the list.
		o.enabled      = false;
		o.state        = HostedGameState::Off;
		st.hostedGames.push_back(std::move(o));
		id = st.hostedGames.back().id;
	}
	SaveToRegistry();
	EnableHostedGame(id);
#if defined(__EMSCRIPTEN__)
	// In broker mode the user reached this code path through the
	// browser-driven AutoHost flow (?host=1&broker=1 → DriveAutoHost
	// → StartHostingAction).  The browser is the UX surface for the
	// broker session; the emulator window must show only the running
	// Atari, never the in-emulator Online Play UI.  Returning here
	// without touching the screen stack leaves the user on
	// Screen::Closed, which is what the broker contract requires.
	if (ATWasmBrokerIsActive()) return;
#endif
	// PopTo, not Navigate — MyHostedGames is on the stack from the
	// Hub → MyHostedGames → AddGame → HostSetup chain.  Navigating
	// here would push HostSetup onto the stack and a subsequent
	// Back from MyHostedGames would resurface a stale HostSetup
	// with the just-confirmed values.
	PopTo(Screen::MyHostedGames);
}

void StopHostingAction() {
	// Stop the joiner if any.
	ATNetplayGlue::StopJoin();
	// Disable every offer (user can re-enable from My Hosted Games).
	for (auto& o : GetState().hostedGames) {
		DisableHostedGame(o.id);
	}
}

void SubmitHostGameFileForGame(const char *gameId) {
	if (!gameId || !*gameId) return;
	HostedGame* o = FindHostedGame(gameId);
	if (!o) return;
	if (!ATNetplayGlue::HostExists(gameId)) return;

	// Read the game file bytes straight off disk (no savestate).  The
	// joiner will cold-boot from these bytes + our BootConfig.
	// Use ATVFSOpenFileView so zip://outer!inner virtual paths from the
	// Game Library ZIP scan resolve to the inner file, not a raw open.
	try {
		vdrefptr<ATVFSFileView> view;
		ATVFSOpenFileView(VDTextU8ToW(o->gamePath.c_str(), -1).c_str(),
			false, ~view);
		if (!view) {
			ATNetplayUI_HostBootFailed(gameId, "Cannot open the game file.");
			return;
		}
		IVDRandomAccessStream& fs = view->GetStream();
		sint64 sz = fs.Length();
		if (sz <= 0 || sz > 32 * 1024 * 1024) {
			ATNetplayUI_HostBootFailed(gameId, "Game file is empty or too large.");
			return;
		}
		fs.Seek(0);
		std::vector<uint8_t> bytes((size_t)sz);
		fs.Read(bytes.data(), (sint32)bytes.size());

		uint32_t crc = VDCRCTable::CRC32.CRC(bytes.data(), bytes.size());

		// Refresh the CRC cache while we have the bytes in hand — this
		// is the one path that always reads the file end-to-end.
		uint64_t stamp = OuterFileStamp(o->gamePath);
		if (stamp != 0) {
			o->gameFileCRC32 = crc;
			o->gameFileStamp = stamp;
		}

		g_ATLCNetplay("host: shipping game file \"%s\" (%zu bytes, "
			"CRC32=%08X) for \"%s\"",
			o->gamePath.c_str(), bytes.size(), crc, gameId);

		ATNetplayGlue::SubmitHostSnapshot(gameId,
			bytes.data(), bytes.size());
	} catch (const MyError& e) {
		ATNetplayUI_HostBootFailed(gameId, e.c_str());
	} catch (...) {
		ATNetplayUI_HostBootFailed(gameId, "Cannot read the game file.");
	}
}

// -------------------------------------------------------------------
// v4 broker join flow — joiner-side state machine.
// -------------------------------------------------------------------
//
// When a joiner picks a session whose lobby state is
// "awaiting_approval" (a browser-hosted Play Together listing with
// no live coordinator yet), the regular StartJoiningAction connect
// path would run NetHello against an empty hostEndpoint and time out.
// Instead the join is wrapped in a three-step dance, mirroring what
// the lobby web page's broker.js does for browser joiners:
//
//   1. POST /v1/session/{id}/intents     (BrokerAsking)
//   2. Poll  /v1/intent/{iid}            until decided
//        - accepted=false → friendly error, back to Browser
//        - accepted=true  → continue
//   3. Poll  /v1/session/{id}            (BrokerSpawning)
//        - state still awaiting_approval → keep polling
//        - state == "waiting"            → host's WASM emulator is up;
//                                          re-enter StartJoiningAction
//                                          which falls into the
//                                          existing wssRelayOnly path
//                                          (StartJoinRelay on native,
//                                          StartJoinWss on WASM)
//        - state == "playing"            → host took someone else,
//                                          friendly error
//        - lobby 404                     → host abandoned, error
//
// Cancellation (any stage) clears the per-session intent state and
// navigates back to Browser.  The lobby's intent TTL (60 s) handles
// server-side cleanup; the host-side modal collapses on its own.
//
// Tag scheme: a 32-bit cookie carried through Post/Result so a stale
// response from a cancelled flow can't drive the new flow's state
// machine.  CancelBrokerJoinFlow zeroes the tag, which OnBrokerLobby
// Result rejects.

namespace {

// Polling cadences.  1 s is a sweet spot: fast enough that a host's
// Allow click feels instant, slow enough not to thrash the lobby
// (which has a per-IP token bucket with burst 120).  Spawn poll runs
// at the same cadence — host-side WASM cold boot is ~3–10 s; we want
// to detect the state flip within one tick of it happening.
constexpr uint64_t kBrokerIntentPollIntervalMs = 1000;
constexpr uint64_t kBrokerSpawnPollIntervalMs  = 1000;

// Hard cap on host's WASM-spawn time after Allow.  The browser tab
// has to download/decompress the WASM (cached after first run),
// initialise SDL, adopt the session, and start heartbeating.  30 s is
// generous for the cold path; the expected steady-state is < 5 s.
constexpr uint64_t kBrokerSpawnDeadlineMs = 30000;

// Distinct tag base so OnDeepLinkLobbyResult (kDeepLinkTagBase) and
// any future per-tag dispatch don't collide with broker traffic.
// 16-bit counter gives 64K unique tags before wraparound — far past
// the lobby's intent TTL window where a stale response could collide.
constexpr uint32_t kBrokerTagBase = 0xB704E000u;
constexpr uint32_t kBrokerTagMask = 0x0000FFFFu;

uint32_t NextBrokerTag() {
	static uint32_t s_next = 0;
	++s_next;
	return kBrokerTagBase | (s_next & kBrokerTagMask);
}

// Broker pages already collected approval and hide the in-emulator UI.
// Their joiner can still be waiting for the host's WASM startup.
bool IsExternalBrokerSpawn() {
#if defined(__EMSCRIPTEN__)
	const auto& session = GetState().session;
	return ATWasmBrokerIsActive() && ATWasmBrokerRole() == 0
		&& session.brokerAccepted && !session.brokerSessionId.empty()
		&& session.brokerTag != 0;
#else
	return false;
#endif
}

// Post a CreateIntent against the resolved sourceLobby.  Falls back
// to the first enabled lobby if the source isn't configured (e.g.
// the user added the lobby, browsed, removed it, then clicked Join
// from a stale list — extremely rare, but cheap to handle).
bool PostBrokerCreateIntent(const ATNetplay::LobbySession& target,
                            const std::string& joinerHandle,
                            const std::string& codeHashHex,
                            uint32_t tag) {
	auto lobbies = AllEnabledHttpLobbies();
	if (lobbies.empty()) return false;
	const ATNetplay::LobbyEndpoint* ep = nullptr;
	std::string section;
	for (const auto& L : lobbies) {
		if (L.section == target.sourceLobby) {
			ep      = &L.endpoint;
			section = L.section;
			break;
		}
	}
	if (!ep) {
		ep      = &lobbies.front().endpoint;
		section = lobbies.front().section;
	}
	LobbyRequest req;
	req.op         = LobbyOp::CreateIntent;
	req.endpoint   = *ep;
	req.sessionId  = target.sessionId;
	req.state      = joinerHandle;   // body.joinerHandle
	req.token      = codeHashHex;    // body.codeHash (empty for public)
	req.tag        = tag;
	return GetWorker().Post(std::move(req), section);
}

bool PostBrokerGetIntent(const ATNetplay::LobbySession& target,
                         const std::string& intentId,
                         uint32_t tag) {
	auto lobbies = AllEnabledHttpLobbies();
	if (lobbies.empty()) return false;
	const ATNetplay::LobbyEndpoint* ep = nullptr;
	std::string section;
	for (const auto& L : lobbies) {
		if (L.section == target.sourceLobby) {
			ep      = &L.endpoint;
			section = L.section;
			break;
		}
	}
	if (!ep) {
		ep      = &lobbies.front().endpoint;
		section = lobbies.front().section;
	}
	LobbyRequest req;
	req.op         = LobbyOp::GetIntent;
	req.endpoint   = *ep;
	// LobbyOp::GetIntent overloads sessionId to mean intentId — see
	// the LobbyOp enum comment in ui_netplay_lobby_worker.h.
	req.sessionId  = intentId;
	req.tag        = tag;
	return GetWorker().Post(std::move(req), section);
}

bool PostBrokerSessionPoll(const ATNetplay::LobbySession& target,
                           uint32_t tag) {
	auto lobbies = AllEnabledHttpLobbies();
	if (lobbies.empty()) return false;
	const ATNetplay::LobbyEndpoint* ep = nullptr;
	std::string section;
	for (const auto& L : lobbies) {
		if (L.section == target.sourceLobby) {
			ep      = &L.endpoint;
			section = L.section;
			break;
		}
	}
	if (!ep) {
		ep      = &lobbies.front().endpoint;
		section = lobbies.front().section;
	}
	LobbyRequest req;
	req.op         = LobbyOp::GetById;
	req.endpoint   = *ep;
	req.sessionId  = target.sessionId;
	req.tag        = tag;
	return GetWorker().Post(std::move(req), section);
}

void EnterBrokerError(const char* msg) {
	State& st = GetState();
	st.session.lastError = msg;
	st.session.brokerIntentId.clear();
	st.session.brokerSessionId.clear();
	st.session.brokerInFlight = false;
	st.session.brokerAccepted = false;
	st.session.brokerSpawnDeadlineMs = 0;
	st.session.brokerLast404Streak   = 0;
	st.session.brokerTag = 0;
#if defined(__EMSCRIPTEN__)
	if (ATWasmBrokerIsActive()) {
		ATNetplayUI_EndSession();
		return;
	}
#endif
	Navigate(Screen::Error);
}

// Runs at the top of StartJoiningAction.  Returns true iff the
// target requires the broker dance and the dance has been kicked off
// (or we're already mid-flow on the same target).
bool BeginBrokerJoinFlow(const ATNetplay::LobbySession& target,
                         const std::string& codeHashHex) {
	if (target.state != ATLobby::kStateAwaitingApproval) return false;

	State& st = GetState();

	// Resume in-progress: same target on an existing flow → user
	// pressed Join again (rapid double-tap, gamepad bounce, navigate
	// back-and-forward).  Re-attach to whichever stage the state
	// machine is in instead of double-posting an intent.  Stage
	// chosen by the same pair of fields the renderer uses.
	if (st.session.brokerSessionId == target.sessionId &&
	    st.session.brokerTag != 0) {
		Navigate(st.session.brokerAccepted ? Screen::BrokerSpawning
		                                   : Screen::BrokerAsking);
		return true;
	}

#if defined(__EMSCRIPTEN__)
	if (ATWasmBrokerIsActive() && ATWasmBrokerRole() == 0) {
		const char* approved = ATWasmBrokerIntentId();
		if (approved && *approved) {
			// Host and joiner load separate WASM instances concurrently.
			// Reuse the page's approval if the joiner starts first;
			// posting another intent would ask an absent broker page.
			st.session.brokerIntentId = approved;
			st.session.brokerSessionId = target.sessionId;
			st.session.brokerAccepted = true;
			st.session.brokerInFlight = false;
			st.session.brokerStartedMs = SDL_GetTicks();
			st.session.brokerLastPollMs = 0;
			st.session.brokerLast404Streak = 0;
			st.session.brokerSpawnDeadlineMs = SDL_GetTicks() + kBrokerSpawnDeadlineMs;
			st.session.brokerTag = NextBrokerTag();
			return true;
		}
	}
#endif

	// Fresh start — clear any stale state and post the intent.
	st.session.brokerIntentId.clear();
	st.session.brokerSessionId  = target.sessionId;
	st.session.brokerStartedMs  = (uint64_t)SDL_GetTicks();
	st.session.brokerLastPollMs = 0;
	st.session.brokerSpawnDeadlineMs = 0;
	st.session.brokerAccepted   = false;
	st.session.brokerLast404Streak = 0;
	st.session.brokerTag = NextBrokerTag();
	st.session.brokerInFlight   = true;

	const std::string handle = ResolvedNickname();
	if (handle.empty()) {
		EnterBrokerError("Pick a nickname before joining (Online "
		                 "\xE2\x86\x92 Preferences \xE2\x86\x92 "
		                 "Nickname).");
		return true;
	}

	g_ATLCNetplay("broker: POST intent sid=%s handle=%s code=%s tag=%08X",
		target.sessionId.c_str(), handle.c_str(),
		codeHashHex.empty() ? "(public)" : "(private)",
		(unsigned)st.session.brokerTag);

	if (!PostBrokerCreateIntent(target, handle, codeHashHex,
	                            st.session.brokerTag)) {
		EnterBrokerError("No HTTP lobby is configured to host the "
		                 "approval handshake.");
		return true;
	}

	Navigate(Screen::BrokerAsking);
	return true;
}

}  // namespace

void CancelBrokerJoinFlow() {
	State& st = GetState();
	if (st.session.brokerSessionId.empty() &&
	    st.session.brokerIntentId.empty()) {
		return;
	}
	g_ATLCNetplay("broker: cancel sid=%s iid=%s tag=%08X",
		st.session.brokerSessionId.c_str(),
		st.session.brokerIntentId.c_str(),
		(unsigned)st.session.brokerTag);
	st.session.brokerIntentId.clear();
	st.session.brokerSessionId.clear();
	st.session.brokerInFlight = false;
	st.session.brokerAccepted = false;
	st.session.brokerSpawnDeadlineMs = 0;
	st.session.brokerLast404Streak   = 0;
	st.session.brokerTag = 0;
	Navigate(Screen::Browser);
}

void Tick_BrokerWait(uint64_t nowMs) {
	State& st = GetState();
	const Screen scr = st.screen;
	if (scr != Screen::BrokerAsking && scr != Screen::BrokerSpawning
		&& !IsExternalBrokerSpawn()) {
		// User navigated away from the broker UI without an explicit
		// Cancel (Esc / Back / menu close on Desktop, where the
		// global Esc handler bypasses ScreenHeader's Cancel hook).
		// Stop polling and reset state so a future Join click on the
		// same session starts fresh.  If a poll is in flight, leave
		// the cleanup to OnBrokerLobbyResult's late-arrival branch
		// (it would otherwise overwrite our just-cleared brokerTag).
		if (st.session.brokerTag != 0 && !st.session.brokerInFlight) {
			g_ATLCNetplay("broker: navigated away — clearing state");
			st.session.brokerTag = 0;
			st.session.brokerIntentId.clear();
			st.session.brokerSessionId.clear();
			st.session.brokerAccepted = false;
			st.session.brokerSpawnDeadlineMs = 0;
			st.session.brokerLast404Streak   = 0;
		}
		return;
	}
	if (st.session.brokerInFlight) return;       // a poll is already queued
	if (st.session.brokerTag == 0)  return;      // cancelled mid-flow

	if (scr == Screen::BrokerAsking) {
		if (st.session.brokerIntentId.empty()) return;  // CreateIntent in flight
		if (st.session.brokerLastPollMs != 0 &&
		    nowMs - st.session.brokerLastPollMs <
		    kBrokerIntentPollIntervalMs) {
			return;
		}
		st.session.brokerLastPollMs = nowMs;
		st.session.brokerInFlight = true;
		if (!PostBrokerGetIntent(st.session.joinTarget,
		                         st.session.brokerIntentId,
		                         st.session.brokerTag)) {
			// AllEnabledHttpLobbies became empty mid-flow (user
			// disabled the lobby in Preferences).  No poll will
			// ever succeed — surface the dead-end now instead of
			// waiting out the intent's 60 s TTL with a stuck
			// brokerInFlight gate.
			st.session.brokerInFlight = false;
			EnterBrokerError("No HTTP lobby is configured to wait "
			                 "for the host's approval.");
		}
		return;
	}

	// BrokerSpawning — host accepted; poll the session record until
	// state flips out of awaiting_approval.
	if (st.session.brokerSpawnDeadlineMs != 0 &&
	    nowMs > st.session.brokerSpawnDeadlineMs) {
		EnterBrokerError("The host accepted but their browser tab "
		                 "never finished loading the emulator.  Try "
		                 "another session.");
		return;
	}
	if (st.session.brokerLastPollMs != 0 &&
	    nowMs - st.session.brokerLastPollMs <
	    kBrokerSpawnPollIntervalMs) {
		return;
	}
	st.session.brokerLastPollMs = nowMs;
	st.session.brokerInFlight = true;
	if (!PostBrokerSessionPoll(st.session.joinTarget,
	                           st.session.brokerTag)) {
		st.session.brokerInFlight = false;
		EnterBrokerError("No HTTP lobby is configured to wait for "
		                 "the host's emulator to start.");
	}
}

bool OnBrokerLobbyResult(LobbyResult& r) {
	State& st = GetState();
	if (st.session.brokerTag == 0) return false;
	if (r.tag != st.session.brokerTag) return false;
	if (r.op != LobbyOp::CreateIntent &&
	    r.op != LobbyOp::GetIntent    &&
	    r.op != LobbyOp::GetById) {
		return false;
	}

	st.session.brokerInFlight = false;

	// If the user navigated away from the broker UI (Esc / Back /
	// menu close) without explicit Cancel, treat the in-flight
	// response as cancelled-by-navigation: drop it, wipe the tag so
	// no further results drive the state machine, and let the lobby
	// intent expire on its own (60 s TTL).  Without this hook a late
	// Allow click would yank the user back into BrokerSpawning.
	if (st.screen != Screen::BrokerAsking &&
	    st.screen != Screen::BrokerSpawning && !IsExternalBrokerSpawn()) {
		g_ATLCNetplay("broker: late result on screen=%d — dropping",
			(int)st.screen);
		st.session.brokerTag = 0;
		st.session.brokerIntentId.clear();
		st.session.brokerSessionId.clear();
		st.session.brokerAccepted = false;
		st.session.brokerSpawnDeadlineMs = 0;
		st.session.brokerLast404Streak = 0;
		return true;  // consumed, do not run state machine
	}

	switch (r.op) {
		case LobbyOp::CreateIntent: {
			if (!r.ok) {
				g_ATLCNetplay("broker: CreateIntent FAILED status=%d "
					"error=\"%s\"", r.httpStatus, r.error.c_str());
				if (r.httpStatus == 404) {
					EnterBrokerError("That session went away before "
					                 "the host could approve you.");
				} else if (r.httpStatus == 410) {
					EnterBrokerError("That session is no longer "
					                 "joinable (the host may have "
					                 "ended it or it filled up).");
				} else if (r.httpStatus == 429) {
					EnterBrokerError("The lobby is rate-limiting "
					                 "your IP.  Wait a moment and "
					                 "try again.");
				} else {
					EnterBrokerError(r.error.empty()
						? "Could not ask the host for approval."
						: r.error.c_str());
				}
				return true;
			}
			st.session.brokerIntentId = r.intentResp.intentId;
			st.session.brokerLastPollMs = 0;  // arm the first poll tick
			g_ATLCNetplay("broker: intent posted iid=%s ttl=%ds",
				r.intentResp.intentId.c_str(), r.intentResp.ttlSeconds);
			return true;
		}

		case LobbyOp::GetIntent: {
			if (!r.ok) {
				if (r.httpStatus == 404) {
					// Two interpretations:
					//   - intent never existed (we just posted it; the
					//     lobby returned the iid; this can't happen
					//     unless the lobby restarted between posts)
					//   - intent expired (TTL fired before the host
					//     replied)
					// We treat the first 404 as "host never replied"
					// because we can't distinguish without a longer
					// streak — and at our 1 s cadence one 404 is
					// already > kIntentTtlMs after post.
					EnterBrokerError("The host didn't respond to your "
					                 "request in time.  Try another "
					                 "session.");
					return true;
				}
				// Other transports failures are retried on the next
				// tick; brokerInFlight is already cleared.  Don't
				// surface intermittent network blips to the user.
				g_ATLCNetplay("broker: GetIntent transient fail "
					"status=%d error=\"%s\"",
					r.httpStatus, r.error.c_str());
				return true;
			}
			if (!r.intentStatus.decided) return true;  // still pending
			if (!r.intentStatus.accepted) {
				// Map the SessionTermination reason codes back to the
				// user-facing copy.  Broker hosts post their own
				// reason in /v1/session/{id}/intents/{iid}/decision;
				// the ones we expect to see here are HostRejected,
				// HostFull, BrokerHostCanceled, BadEntryCode.
				const int reason = r.intentStatus.reason;
				const char* msg;
				switch (reason) {
				case ATNetplay::kRejectHostRejected:
					msg = "The host declined your join request.";
					break;
				case ATNetplay::kRejectHostFull:
					msg = "The host's session is full.";
					break;
				case ATNetplay::kRejectBadEntryCode:
					msg = "The join code didn't match.  Re-enter "
					      "the code and try again.";
					break;
				case (int)ATNetplay::SessionTermination::BrokerHostCanceled:
					msg = "The host closed their lobby tab before "
					      "accepting you.";
					break;
				case (int)ATNetplay::SessionTermination::BrokerSessionExpired:
					msg = "That session expired before the host "
					      "could accept you.";
					break;
				default:
					msg = "The host declined your join request.";
					break;
				}
				g_ATLCNetplay("broker: rejected reason=%d", reason);
				EnterBrokerError(msg);
				return true;
			}
			// Accepted — flip into spawn-wait.
			st.session.brokerAccepted = true;
			st.session.brokerSpawnDeadlineMs =
				(uint64_t)SDL_GetTicks() + kBrokerSpawnDeadlineMs;
			st.session.brokerLastPollMs = 0;  // arm spawn poll
			g_ATLCNetplay("broker: accepted — entering spawn-wait "
				"deadline=%llums",
				(unsigned long long)st.session.brokerSpawnDeadlineMs);
			Navigate(Screen::BrokerSpawning);
			return true;
		}

		case LobbyOp::GetById: {
			if (!r.ok) {
				if (r.httpStatus == 404) {
					if (++st.session.brokerLast404Streak >= 3) {
						EnterBrokerError("The host's session "
						                 "vanished before their "
						                 "emulator could connect.");
					}
					return true;
				}
				g_ATLCNetplay("broker: spawn-poll transient fail "
					"status=%d error=\"%s\"",
					r.httpStatus, r.error.c_str());
				return true;
			}
			st.session.brokerLast404Streak = 0;
			if (r.sessions.empty()) return true;
			const ATNetplay::LobbySession& s = r.sessions.front();
			if (s.state == ATLobby::kStatePlaying) {
				EnterBrokerError("The host accepted you but another "
				                 "player slipped in first.  Try "
				                 "another session.");
				return true;
			}
			if (s.state == ATLobby::kStateAwaitingApproval) {
				return true;  // host's WASM still booting
			}
			// state == "waiting" (or anything else non-terminal that
			// indicates a live coordinator) — refresh joinTarget with
			// the live record so the wssRelayOnly + sessionId fields
			// are current, then re-enter StartJoiningAction.  The
			// awaiting_approval check at the top of StartJoiningAction
			// is now false, so it falls into the legacy connect path.
			g_ATLCNetplay("broker: spawn detected (state=%s) — "
				"falling into wssRelayOnly join", s.state.c_str());
			ATNetplay::LobbySession refreshed = s;
			refreshed.sourceLobby = st.session.joinTarget.sourceLobby;
			st.session.joinTarget = std::move(refreshed);

			// Clear the polling latch before re-entering the live join
			// path. Retain the approved intent as authority for the
			// private relay-ticket request; public state is now waiting.
			st.session.brokerSessionId.clear();
			st.session.brokerAccepted = false;
			st.session.brokerSpawnDeadlineMs = 0;
			st.session.brokerLast404Streak   = 0;
			st.session.brokerTag = 0;

			StartJoiningAction();
			return true;
		}
		default: return false;
	}
}

void StartJoiningAction() {
	// Treat all callers, including direct-link and broker paths, as an
	// explicit Join action before any transport can be opened.
	ActivateLobbyAccess();
	State& st = GetState();
	if (ATNetplayGlue::IsActive()) {
#if defined(__EMSCRIPTEN__)
		if (ATWasmBrokerIsActive()) return;
#endif
		Navigate(Screen::Waiting);
		return;
	}

	// Self-join guard.  The browser tile filters most cases (see
	// SessionTile click in ui_netplay_screens.cpp), but this entry
	// point is also reached from the deep-link / private-code paths
	// which bypass the tile.  Match on sessionId against any of our
	// own live registrations and on hostHandle against the local
	// nickname so a stale broker row that survived our Stop Hosting
	// is also caught.
	{
		const auto& target = st.session.joinTarget;
		bool isOwn = false;
		for (const auto& own : st.hostedGames) {
			for (const auto& reg : own.lobbyRegistrations) {
				if (!target.sessionId.empty()
				 && reg.sessionId == target.sessionId) {
					isOwn = true; break;
				}
			}
			if (isOwn) break;
		}

		if (isOwn) {
			st.session.lastError =
				"That session is the one you're hosting — "
				"you can't join your own game.  Open My Hosted "
				"Games to manage it.";
#if defined(__EMSCRIPTEN__)
			if (ATWasmBrokerIsActive()) {
				ATWasmBrokerSessionEnded(0);
				return;
			}
#endif
			Navigate(Screen::Error);
			return;
		}
	}

	uint8_t codeHash[16] = {};
	const uint8_t* codePtr = nullptr;
	if (!st.session.joinEntryCode.empty()) {
		const auto digest = ATComputeChecksumSHA256(st.session.joinEntryCode.data(), st.session.joinEntryCode.size());
		std::copy_n(digest.mDigest, 16, codeHash);
		codePtr = codeHash;
	}

	// v4 broker dance.  awaiting_approval targets are browser hosts
	// whose WASM emulator hasn't spawned yet — running NetHello now
	// would silently time out.  BeginBrokerJoinFlow posts the intent
	// and routes the user through BrokerAsking/BrokerSpawning; once
	// the host's emulator publishes itself with state="waiting" the
	// state machine refreshes joinTarget and re-invokes us, so this
	// branch is taken at most once per join.
	if (BeginBrokerJoinFlow(st.session.joinTarget,
	                        codePtr ? [&](){
		// 16-byte raw → 32-char lowercase hex.  The lobby validates
		// the shape only (kIntentCodeHashHexLen=32); the actual code
		// comparison happens at NetHello time on the host.  See
		// server.cpp's CreateIntent codeHash branch.
		static const char hex[] = "0123456789abcdef";
		std::string out;
		out.reserve(32);
		for (uint8_t b : codeHash) {
			out.push_back(hex[(b >> 4) & 0xF]);
			out.push_back(hex[b & 0xF]);
		}
		return out;
	}() : std::string())) {
		return;
	}

	// Acquire a private, per-attempt relay credential before opening transport.
	// A public session ID never authorizes endpoint ownership.
	if (!st.session.joinTarget.sessionId.empty() && !st.session.relayAuthReady) {
		if (st.session.relayAuthPending) return;
		auto lobbies = AllEnabledHttpLobbies();
		const EnabledHttpLobby* selected = nullptr;
		for (const auto& lobby : lobbies)
			if (lobby.section == st.session.joinTarget.sourceLobby) { selected = &lobby; break; }
		if (!selected && !lobbies.empty()) selected = &lobbies.front();
		if (!selected) { st.session.lastError = "No lobby is configured for this game."; Navigate(Screen::Error); return; }
		std::random_device random;
		static constexpr char hex[] = "0123456789abcdef";
		std::string nonce;
		for (int i = 0; i < 16; ++i) { const unsigned byte = random() & 255; nonce += hex[byte >> 4]; nonce += hex[byte & 15]; }
		st.session.relayAuth = ATNetplay::LobbyRelayTicket();
		st.session.relayAuth.sessionNonce = nonce;
		st.session.relayAuthSessionId = st.session.joinTarget.sessionId;
		LobbyRequest request;
		request.op = LobbyOp::AcquireRelayTicket; request.endpoint = selected->endpoint;
		request.sessionId = st.session.relayAuthSessionId; request.token = nonce;
		request.intentId = st.session.brokerIntentId;
#if defined(__EMSCRIPTEN__)
		if (ATWasmBrokerIsActive() && request.intentId.empty())
			request.intentId = ATWasmBrokerIntentId();
#endif
		request.tag = ++st.session.relayAuthTag;
		st.session.relayAuthPending = GetWorker().Post(std::move(request), selected->section);
		if (!st.session.relayAuthPending) { st.session.lastError = "Could not start the connection."; Navigate(Screen::Error); return; }
		Navigate(Screen::Waiting);
		return;
	}
	st.session.relayAuthReady = false; // each subsequent attempt obtains a fresh route

	bool ok = false;
#if defined(__EMSCRIPTEN__)
	// Helper: in broker mode, route an in-emulator error back to the
	// lobby instead of showing the unreachable Error screen.
	auto BrokerErrorOrNavigate = [&]() {
		if (ATWasmBrokerIsActive()) {
			ATWasmBrokerSessionEnded(0);
			return;
		}
		Navigate(Screen::Error);
	};
	// WASM browser build: no UDP path of any kind.  Always go via the
	// lobby's WS bridge using the session id from the lobby listing.
	// The bridge translates to/from UDP for native hosts.
	if (st.session.joinTarget.sessionId.empty()) {
		st.session.lastError =
			"Cannot join: this lobby session has no id (browser builds "
			"require a v3+ lobby).";
		BrokerErrorOrNavigate();
		return;
	}
	{
		// Resolve the lobby's WSS host.  The user's lobby.ini stores
		// `url = http://lobby.atari.org.pl[:8080]`; for the WS upgrade
		// we strip the scheme/port and let the transport go straight to
		// wss://<host>:443/netplay.  Caddy on the lobby box terminates
		// TLS and reverse-proxies /netplay to the bridge on
		// localhost:8090.
		auto lobbies = AllEnabledHttpLobbies();
		const ATNetplay::LobbyEndpoint *ep = nullptr;
		for (const auto& L : lobbies) {
			if (L.section == st.session.joinTarget.sourceLobby) {
				ep = &L.endpoint; break;
			}
		}
		if (!ep && !lobbies.empty()) ep = &lobbies.front().endpoint;
		if (!ep) {
			st.session.lastError =
				"No HTTP lobby is configured to host the WSS bridge.";
			BrokerErrorOrNavigate();
			return;
		}
		g_ATLCNetplay("joiner (WASM): StartJoinWss host=%s sid=%s",
			ep->host.c_str(),
			st.session.joinTarget.sessionId.c_str());
		const std::string webSocketUrl = ATNetplay::LobbyWebSocketUrl(*ep, st.session.relayAuth.webSocketUrl);
		ok = ATNetplayGlue::StartJoinWss(
			webSocketUrl.c_str(),
			st.session.joinTarget.sessionId.c_str(),
			ResolvedNickname().c_str(),
			/*osRomHash*/    0,
			/*basicRomHash*/ 0,
			/*acceptTos*/    true,
			codePtr, st.session.relayAuth.ticket.c_str(),
			st.session.relayAuth.sessionNonce.c_str());
	}
#else
	// Native v3 joiner targeting a wssRelayOnly host: skip candidate
	// spray (the host has no UDP path) and register with the lobby
	// relay immediately.  The host (a browser) receives our wrapped
	// Hello as a WS frame from the lobby's bridge.
	if (st.session.joinTarget.wssRelayOnly) {
		if (st.session.joinTarget.sessionId.empty()) {
			st.session.lastError =
				"This browser-only host has no session id — "
				"cannot relay-join.";
			Navigate(Screen::Error);
			return;
		}
		auto lobbies = AllEnabledHttpLobbies();
		const ATNetplay::LobbyEndpoint* ep = nullptr;
		for (const auto& L : lobbies) {
			if (L.section == st.session.joinTarget.sourceLobby) {
				ep = &L.endpoint; break;
			}
		}
		if (!ep && !lobbies.empty()) ep = &lobbies.front().endpoint;
		if (!ep) {
			st.session.lastError =
				"No HTTP lobby is configured for this browser host.";
			Navigate(Screen::Error);
			return;
		}
		char lobbyHostPort[128];
		std::snprintf(lobbyHostPort, sizeof lobbyHostPort,
			"%s:%u", ep->host.c_str(),
			(unsigned)st.session.relayAuth.relayPort);
		g_ATLCNetplay(
			"joiner: WSS-only host — StartJoinRelay sid=%s lobby=%s",
			st.session.joinTarget.sessionId.c_str(), lobbyHostPort);
		ok = ATNetplayGlue::StartJoinRelay(
			lobbyHostPort,
			st.session.joinTarget.sessionId.c_str(),
			ResolvedNickname().c_str(),
			/*osRomHash*/    0,
			/*basicRomHash*/ 0,
			/*acceptTos*/    true,
			codePtr, st.session.relayAuth.ticket.c_str(),
			st.session.relayAuth.sessionNonce.c_str());
	} else {
		// v3 NAT traversal: prefer the candidates list (LAN;srflx;loopback)
		// over the single hostEndpoint when the host published one.  The
		// coordinator sprays NetHello to each candidate in parallel and
		// locks onto the first responder.  Fall back to hostEndpoint
		// when candidates is empty (old hosts / v2 lobby entries).
		const std::string& cand = st.session.joinTarget.candidates;
		const char* target = cand.empty()
			? st.session.joinTarget.hostEndpoint.c_str()
			: cand.c_str();
		g_ATLCNetplay("joiner: StartJoin target = \"%s\" (%s)",
			target,
			cand.empty() ? "legacy hostEndpoint" : "v3 candidates");
		ok = ATNetplayGlue::StartJoin(
			target,
			ResolvedNickname().c_str(),
			/*osRomHash*/    0,
			/*basicRomHash*/ 0,
			/*acceptTos*/    true,
			codePtr, st.session.relayAuth.ticket.c_str(),
			st.session.relayAuth.sessionNonce.c_str());
	}
#endif
	if (!ok) {
		const char *err = ATNetplayGlue::JoinLastError();
		st.session.lastError = (err && *err) ? err
			: "Failed to join the session.";
#if defined(__EMSCRIPTEN__)
		if (ATWasmBrokerIsActive()) {
			ATWasmBrokerSessionEnded(0);
			return;
		}
#endif
		Navigate(Screen::Error);
		return;
	}

	// Reset the joiner-side waiting clock for THIS attempt.  The
	// per-tick reset in the actions loop only fires on the
	// non-active → active edge, which doesn't happen on a "Try
	// Again" because the previous attempt may still be sitting in a
	// terminal-but-non-None phase (Failed) when the user clicks
	// retry.  Stamping here unconditionally guarantees the on-screen
	// "(Ns)" elapsed counter starts from zero on every fresh Start.
	st.session.joinStartedMs = (uint64_t)SDL_GetTicks();

	// v4 two-sided punch: arm the relay context and POST our own
	// candidates to the lobby so the host can fire outbound NetPunch
	// probes before our Hello spray arrives.  Routed by the session's
	// sourceLobby so we hit the same lobby that surfaced the session.
	//
	// Skipped under WASM: the browser has no UDP path, no LAN
	// candidates to advertise, and no reflector to probe.  The lobby
	// WS bridge is the only path and `StartJoinWss` already armed it.
	// Skipped for native wssRelayOnly hosts: BeginJoinRelay already
	// armed the relay context; peer-hint candidates would be useless
	// (the browser host can't UDP-punch anything).
#if !defined(__EMSCRIPTEN__)
	if (!st.session.joinTarget.sessionId.empty() &&
	    !st.session.joinTarget.wssRelayOnly) {
		auto lobbies = AllEnabledHttpLobbies();
		const ATNetplay::LobbyEndpoint *ep = nullptr;
		for (const auto& L : lobbies) {
			if (L.section == st.session.joinTarget.sourceLobby) {
				ep = &L.endpoint; break;
			}
		}
		if (!ep && !lobbies.empty()) ep = &lobbies.front().endpoint;
		if (ep) {
			char lobbyHostPort[128];
			std::snprintf(lobbyHostPort, sizeof lobbyHostPort,
				"%s:%u", ep->host.c_str(),
				(unsigned)st.session.relayAuth.relayPort);

			// Build the joiner's candidate list BEFORE arming the
			// relay context so the SRFLX probe doesn't race with
			// inbound relay forwarding.  Reasoning:
			//   - The lobby's UDP relay and the reflector both listen
			//     on the same port (kReflectorPortDefault, 8081), so
			//     a probe socket connect()'d to lobby:8081 has the
			//     same 4-tuple as forwarded ASDF frames.
			//   - On Linux with SO_REUSEPORT, the connect()'d socket
			//     wins for matching 4-tuples — meaning ASDF frames
			//     would land on the probe socket and be dropped
			//     (magic mismatch) for the duration of the probe.
			//   - The joiner's relay registration only fires on the
			//     next Poll tick after JoinerSetRelayContext is set,
			//     so doing the probe FIRST guarantees the lobby has
			//     no entry for us yet — no ASDF can be in flight to
			//     our game port — and the probe runs without
			//     interference.
			// The probe blocks the main thread for up to 1.5 s; that
			// time also lets BeginJoinMulti's direct Hello sprays go
			// out in parallel (BeginJoinMulti already returned).
			char cands[512] = "";
			ATNetplayGlue::JoinerBuildLocalCandidates(cands, sizeof cands);

			const uint16_t joinerPort =
				ATNetplayGlue::JoinerBoundPort();
			std::string srflx;
			if (joinerPort != 0) {
				ATNetplay::ReflectorProbe probe;
				std::string probeErr;
				bool probeOk = probe.Run(
					ep->host.c_str(),
					st.session.relayAuth.relayPort,
					joinerPort,
					/*timeoutMs=*/1500,
					srflx, probeErr);
				if (probeOk && !srflx.empty()) {
					// Prepend srflx to the candidates string if not
					// already present (host on the same public network
					// as the lobby would observe its own LAN IP, which
					// would already be in `cands`).
					std::string scan = std::string(";") + cands + ";";
					std::string needle = std::string(";") + srflx + ";";
					if (scan.find(needle) == std::string::npos) {
						std::string augmented = srflx;
						if (cands[0]) {
							augmented.push_back(';');
							augmented += cands;
						}
						std::snprintf(cands, sizeof cands, "%s",
							augmented.c_str());
					}
					g_ATLCNetplay(
						"joiner: reflector srflx %s (probe ok)",
						srflx.c_str());
				} else {
					g_ATLCNetplay(
						"joiner: reflector probe failed (%s) — "
						"falling back to lobby-side source-IP capture",
						probeErr.empty() ? "timeout" : probeErr.c_str());
				}
			}

			// Now arm the relay context.  The next Poll tick will fire
			// SendRelayRegister; from this moment on the lobby may
			// start forwarding ASDF to our game socket.
			ATNetplayGlue::JoinerSetRelayContext(
				st.session.joinTarget.sessionId.c_str(),
				lobbyHostPort, st.session.relayAuth.ticket.c_str());

			char nonceHex[33] = "";
			ATNetplayGlue::JoinerGetSessionNonceHex(nonceHex);
			if (cands[0]) {
				LobbyRequest req{};
				req.op        = LobbyOp::PeerHint;
				req.endpoint  = *ep;
				req.sessionId = st.session.joinTarget.sessionId;
				req.token     = nonceHex;               // nonce hex
				req.state     = ResolvedNickname();     // joiner handle
				req.createReq.candidates.clear();
				req.createReq.candidates.push_back(cands);
				GetWorker().Post(std::move(req), ep->host);
				g_ATLCNetplay("joiner: posting peer-hint to %s:%u "
					"(nonce=%s cands=\"%s\")",
					ep->host.c_str(), (unsigned)ep->port,
					nonceHex, cands);
			}
		}
	}
#endif // !__EMSCRIPTEN__

#if defined(__EMSCRIPTEN__)
	// In broker mode the user reached this code path through the
	// browser-driven Join flow.  Showing the in-emulator Waiting
	// screen would obscure the running emulator (post-snapshot) or
	// leak through as a flash of "Connecting to host…" UI before the
	// snapshot arrives.  Stay on Screen::Closed; the snapshot apply +
	// resume path renders the actual game directly.  If the join
	// fails, the engaged-edge auto-detect in ATNetplayUI_Poll fires
	// ATWasmBrokerSessionEnded, which routes the user back to the
	// lobby — no in-emulator error UI ever surfaces.
	if (ATWasmBrokerIsActive()) return;
#endif
	Navigate(Screen::Waiting);
}

// -------------------------------------------------------------------
// Join compatibility — firmware CRC32 lookup helpers.
//
// (The pre-session restore-point + ApplyMachineConfig paths from the
// v3 protocol have been replaced by the canonical Netplay Session
// Profile in netplay/netplay_profile.cpp.  Session begin/end now go
// through ATNetplayProfile::BeginSession / EndSession.)
// -------------------------------------------------------------------

namespace {

// Look up a firmware by CRC32 under a type filter.  Returns 0 if no
// match.  The ATFirmwareManager "[XXXXXXXX]" ref-string path
// (firmwaremanager.cpp:605-626) would do this too but internally
// calls LoadFirmware + CRC32 on every filter-matching firmware with
// no cache — at 60 Hz per tile that hammered the disk on Android.
// Iterating the in-memory fwList ourselves and routing the CRC
// through ComputeFirmwareCRC32 (cached by firmware ID) collapses
// the repeated scan into one-shot-per-firmware-per-session work.
using TypeFilter = bool (*)(ATFirmwareType);
uint64 FindFirmwareByCRC(ATFirmwareManager& fwm, uint32_t crc32,
                         TypeFilter typeOk) {
	if (crc32 == 0) return 0;
	vdvector<ATFirmwareInfo> list;
	fwm.GetFirmwareList(list);
	for (const auto& fw : list) {
		if (!fw.mbVisible) continue;
		if (!typeOk(fw.mType)) continue;
		if (ComputeFirmwareCRC32(fw.mId) == crc32) return fw.mId;
	}
	return 0;
}

uint64 FindKernelByCRC(ATFirmwareManager& fwm, uint32_t crc32) {
	return FindFirmwareByCRC(fwm, crc32,
		+[](ATFirmwareType t) { return ATIsKernelFirmwareType(t); });
}

uint64 FindBasicByCRC(ATFirmwareManager& fwm, uint32_t crc32) {
	return FindFirmwareByCRC(fwm, crc32,
		+[](ATFirmwareType t) { return t == kATFirmwareType_Basic; });
}

} // anonymous

JoinCompat CheckJoinCompat(const std::string& kernelHex,
                           const std::string& basicHex,
                           char *outMissingCRCHex) {
	if (outMissingCRCHex) outMissingCRCHex[0] = 0;

	auto parseHex = [](const std::string& s, uint32_t& out) -> bool {
		if (s.size() != 8) return false;
		uint32_t v = 0;
		for (char c : s) {
			v <<= 4;
			if      (c >= '0' && c <= '9') v |= (c - '0');
			else if (c >= 'a' && c <= 'f') v |= (c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') v |= (c - 'A' + 10);
			else return false;
		}
		out = v;
		return true;
	};

	uint32_t kCrc = 0, bCrc = 0;
	const bool haveK = parseHex(kernelHex, kCrc);
	const bool haveB = parseHex(basicHex,  bCrc);

	// No constraint at all → host pre-dates v2 schema; we don't know.
	if (!haveK && basicHex.empty()) return JoinCompat::Unknown;

	ATFirmwareManager *fwm = g_sim.GetFirmwareManager();
	if (!fwm) return JoinCompat::Unknown;

	bool missK = false, missB = false;
	if (haveK) missK = (FindKernelByCRC(*fwm, kCrc) == 0);
	if (haveB) missB = (FindBasicByCRC (*fwm, bCrc) == 0);

	// outMissingCRCHex carries a single "offending" CRC for callers
	// that render a one-liner toast ("install ROM [xxxx]").  When
	// both slots are missing, report the kernel CRC — the OS is the
	// more-fundamental requirement and tends to be the first thing
	// the user installs anyway.  The Browser row's per-token red
	// flag still shows both names because it consumes the enum
	// directly (see BuildSpecLineFromSession).
	if (outMissingCRCHex) {
		if      (missK) std::snprintf(outMissingCRCHex, 9, "%08X", kCrc);
		else if (missB) std::snprintf(outMissingCRCHex, 9, "%08X", bCrc);
	}

	if (missK && missB) return JoinCompat::MissingBoth;
	if (missK)          return JoinCompat::MissingKernel;
	if (missB)          return JoinCompat::MissingBasic;
	return JoinCompat::Compatible;
}

} // namespace ATNetplayUI
