//	AltirraSDL - UI Test Automation Framework
//	Implementation of cross-platform IPC, ImGui test engine hooks,
//	item registry, and command dispatcher.

#include <stdafx.h>
#include "display_recovery.h"
#include "run_ahead.h"
#include "app/frame_timing.h"
#include "display_advisor.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <algorithm>
#include <map>
#include <vd2/system/error.h>
#include <vd2/system/text.h>
#include <at/atui/uicommandmanager.h>

#include "testmode_ipc.h"
#include "ui_testmode.h"
#include "ui_main.h"
#include "ui_profile_services.h"
#include "ui/dialogs/ui_media_url.h"
#include "ui/dialogs/ui_library_url.h"
#include "ui/gamelibrary/game_library.h"
#include "ui_main_internal.h"

extern ATGameLibrary* GetGameLibrary();
#include "ui/dialogs/ui_fujinet.h"
#include "media/fujinet_directory.h"
#include "ui_search.h"
#include "ui_fonts.h"
#include "macos_menubar.h"
#include "ui_file_dialog_sdl3.h"
#include "uiaccessors.h"
#include <at/atui/uimanager.h>
extern ATUIManager g_ATUIManager;
#include "ui_frame_capture.h"
#include "ui_mode.h"
#include "ui/mobile/ui_mobile.h"
#include "ui/mobile/mobile_internal.h"
#include "ui/tools/setup_wizard_shared.h"
#include "media/metadata_settings.h"
#include "simulator.h"
#include "settings.h"
#include "options.h"
#include "cpu.h"
#include "diskinterface.h"
#include <at/atio/diskimage.h>
#include "devicemanager.h"
#include <at/atcore/scheduler.h>
#include "gtia.h"
#include "oshelper.h"
#include "inputmanager.h"
#include "input_pointer_sdl3.h"
#include "inputdefs.h"
#include "inputmap.h"
#include "input_capture.h"
#include "input/input_sdl3.h"
#include "ui/debugger/ui_debugger.h"
#include "netplay/netplay_input.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "ui/netplay/ui_netplay_state.h"
#include "ui/netplay/ui_netplay.h"
#include "netplay/netplay_checkpoint.h"
#include "netplay/netplay_savestate.h"
#include "netplay/netplay_disk.h"
#include "netplay/netplay_profile.h"
#include "cartridge.h"
#include "cassette.h"
#include <at/atio/cartridgeimage.h>
#include "netplay/netplay_simhash.h"
#include "netplay/netplay_glue.h"
#include <chrono>
#endif
#include "logging.h"
#include "video_output.h"
#include "display_sdl3_impl.h"
#include "display_backend.h"
#include "display_custom_effect.h"
#include "ui_accessibility.h"
#include <at/atdebugger/target.h>
extern VDVideoDisplaySDL3 *g_pDisplay;
#include <at/atcore/devicevideo.h>
#include <cmath>

bool g_testModeEnabled = false;
bool g_testLibraryExitOnBack = false;
extern ATMobileUIState g_mobileState;
extern ATUICommandManager& ATUIGetCommandManager();
extern SDL_Window *g_pWindow;
extern void ATConsoleExecuteCommand(const char *s, bool echo);

// =========================================================================
// IPC transport (cross-platform wrapper)
// =========================================================================

static TestModeIPC g_ipc;
static std::vector<SDL_Joystick *> g_virtualTestControllers;
static SDL_Keymod g_physicalTestMods = SDL_KMOD_NONE;
static std::string g_ipcAddress;   // socket path or pipe name (for display)
static std::string g_recvBuf;      // accumulates partial reads
static std::string g_sendBuf;      // accumulates responses to flush
static std::vector<std::string> g_scriptLines;
static size_t g_scriptLineNext = 0;
static FILE *g_scriptOutput = nullptr;
static bool g_hasMouseOverride = false;
static bool g_hasFocusOverride = false, g_focusOverride = false;
bool ATTestModeWindowFocused(bool nativeFocus) {
	return g_testModeEnabled && g_hasFocusOverride ? g_focusOverride : nativeFocus;
}
static ImVec2 g_mouseOverride {};
static uint32 g_lastMessageBoxSeq = 0;
static std::string g_lastMessageBoxKind;
static std::string g_lastMessageBoxTitle;
static std::string g_lastMessageBoxMessage;

bool ATTestModeRecordMessageBox(const char *kind,
	const wchar_t *title,
	const wchar_t *message)
{
	if (!g_testModeEnabled)
		return false;

	++g_lastMessageBoxSeq;
	g_lastMessageBoxKind = kind ? kind : "";
	g_lastMessageBoxTitle = VDTextWToU8(VDStringW(title ? title : L"")).c_str();
	g_lastMessageBoxMessage = VDTextWToU8(VDStringW(message ? message : L"")).c_str();
	return true;
}

static void SendResponse(const std::string &json) {
	if (g_scriptOutput) {
		fputs(json.c_str(), g_scriptOutput);
		fputc('\n', g_scriptOutput);
		fflush(g_scriptOutput);
	}

	if (g_ipc.HasClient()) {
		g_sendBuf += json;
		g_sendBuf += '\n';
	}
}

// Forward declarations for cleanup (defined further down)
static void ResetClientState();

static void FlushSendBuffer() {
	if (!g_ipc.HasClient() || g_sendBuf.empty())
		return;

	int sent = g_ipc.Send(g_sendBuf.data(), g_sendBuf.size());
	if (sent < 0) {
		LOG_ERROR("TestMode", "Client disconnected (send error)");
		g_ipc.DisconnectClient();
		ResetClientState();
		return;
	}
	if (sent == 0)
		return;  // would block, try again next frame
	g_sendBuf.erase(0, (size_t)sent);
}

// =========================================================================
// Item Registry — populated by ImGui test engine hooks each frame
// =========================================================================

struct TestItem {
	ImGuiID id;
	ImRect rect;
	std::string label;
	std::string windowName;
	ImGuiItemStatusFlags flags;
	ImGuiItemFlags itemFlags;
};

static std::vector<TestItem> g_items;

// Track the current window name for item context.
// During hooks, we read it from ImGui's CurrentWindow.
static const char* GetCurrentWindowName(ImGuiContext *ctx) {
	if (ctx->CurrentWindow)
		return ctx->CurrentWindow->Name;
	return "";
}

// =========================================================================
// Pending interactions — queued by commands, executed via synthetic input
// =========================================================================

enum class PendingActionType {
	None,
	Click,          // click at a position (mouse down + up)
	MouseMove,      // move pointer to a fixed position
	KeyPress,       // key down + up
	WaitFrames,     // wait N frames before responding
};

struct PendingAction {
	PendingActionType type = PendingActionType::None;
	ImGuiID targetId = 0;           // item to click (looked up from registry)
	std::string targetWindow;       // window name filter
	std::string targetLabel;        // label filter
	ImVec2 clickPos = {0, 0};       // resolved screen position
	int mouseButton = 0;            // 0=left, 1=right, etc.
	ImGuiKey key = ImGuiKey_None;
	bool ctrl = false;
	bool shift = false;
	bool alt = false;
	int framesRemaining = 0;        // for WaitFrames
	bool posResolved = false;       // true once we found the item and set clickPos
	int clickPhase = 0;             // 0=move, 1=press, 2=release+done
};

static std::vector<PendingAction> g_pendingActions;
static bool g_commandsBlocked = false;  // true while wait_frames is pending
static std::deque<std::string> g_syntheticTextEvents;

// Reset all per-client state (called on disconnect from any path)
static void ResetClientState() {
	g_hasFocusOverride = false;
	g_recvBuf.clear();
	g_sendBuf.clear();
	g_pendingActions.clear();
	g_hasMouseOverride = false;
	g_commandsBlocked = false;
}

static bool LoadScriptFile(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		LOG_ERROR("TestMode", "failed to open script '%s'", path);
		return false;
	}

	char buf[4096];
	while (fgets(buf, sizeof buf, f)) {
		std::string line(buf);
		while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
			line.pop_back();
		g_scriptLines.push_back(std::move(line));
	}

	fclose(f);
	g_scriptLineNext = 0;
	return true;
}

// =========================================================================
// JSON helpers
// =========================================================================

static std::string JsonEscape(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 8);
	for (char c : s) {
		switch (c) {
			case '"':  out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if ((unsigned char)c < 0x20) {
					constexpr char hex[] = "0123456789abcdef";
					out += "\\u00";
					out += hex[(unsigned char)c >> 4];
					out += hex[(unsigned char)c & 15];
				} else out += c;
				break;
		}
	}
	return out;
}

static std::string JsonOk() {
	return "{\"ok\":true}";
}

static std::string JsonError(const std::string &msg) {
	return "{\"ok\":false,\"error\":\"" + JsonEscape(msg) + "\"}";
}

static const char *CommandStateToString(ATUICmdState state) {
	switch(state) {
		case kATUICmdState_Checked:
			return "checked";
		case kATUICmdState_RadioChecked:
			return "radio";
		default:
			return "none";
	}
}

static std::string BuildCommandJson(const std::string& command) {
	const ATUICommand *cmd = ATUIGetCommandManager().GetCommand(command.c_str());

	if (!cmd)
		return "{\"ok\":true,\"exists\":false}";

	const bool enabled = !cmd->mpTestFn || cmd->mpTestFn();
	const ATUICmdState state = cmd->mpStateFn ? cmd->mpStateFn() : kATUICmdState_None;

	std::string json = "{\"ok\":true,\"exists\":true";
	json += ",\"enabled\":";
	json += enabled ? "true" : "false";
	json += ",\"state\":\"";
	json += CommandStateToString(state);
	json += "\"}";
	return json;
}

// =========================================================================
// Command Dispatcher
// =========================================================================

// Parse the first whitespace-delimited token from cmd, advance cmd past it.
static std::string NextToken(std::string &cmd) {
	// skip leading whitespace
	size_t start = cmd.find_first_not_of(" \t");
	if (start == std::string::npos) {
		cmd.clear();
		return {};
	}

	// Check for quoted string
	if (cmd[start] == '"') {
		size_t end = cmd.find('"', start + 1);
		if (end == std::string::npos) {
			std::string tok = cmd.substr(start + 1);
			cmd.clear();
			return tok;
		}
		std::string tok = cmd.substr(start + 1, end - start - 1);
		cmd.erase(0, end + 1);
		return tok;
	}

	size_t end = cmd.find_first_of(" \t", start);
	if (end == std::string::npos) {
		std::string tok = cmd.substr(start);
		cmd.clear();
		return tok;
	}
	std::string tok = cmd.substr(start, end - start);
	cmd.erase(0, end);
	return tok;
}

// Rest of string after stripping leading whitespace
static std::string RestOfLine(std::string &cmd) {
	size_t start = cmd.find_first_not_of(" \t");
	if (start == std::string::npos)
		return {};
	return cmd.substr(start);
}

static std::map<std::string, std::string> ParseKeyValueArgs(std::string cmd) {
	std::map<std::string, std::string> args;

	for (;;) {
		std::string token = NextToken(cmd);
		if (token.empty())
			break;

		size_t eq = token.find('=');
		if (eq == std::string::npos)
			args[token] = "1";
		else
			args[token.substr(0, eq)] = token.substr(eq + 1);
	}

	return args;
}

static bool GetBoolArg(const std::map<std::string, std::string>& args,
	const char *key,
	bool defaultValue)
{
	auto it = args.find(key);
	if (it == args.end())
		return defaultValue;

	const std::string& v = it->second;
	return v == "1" || v == "true" || v == "yes" || v == "on";
}

static int GetIntArg(const std::map<std::string, std::string>& args,
	const char *key,
	int defaultValue)
{
	auto it = args.find(key);
	if (it == args.end())
		return defaultValue;

	return atoi(it->second.c_str());
}

static const char *GetCStringArg(const std::map<std::string, std::string>& args,
	const char *key,
	const char *defaultValue)
{
	auto it = args.find(key);
	if (it == args.end())
		return defaultValue;

	return it->second.c_str();
}

// Dialog name -> ATUIState bool field mapping
struct DialogMapping {
	const char *name;
	bool ATUIState::*field;
};

static const DialogMapping kDialogMap[] = {
	{ "SystemConfig",      &ATUIState::showSystemConfig },
	{ "GameLibrary",       &ATUIState::showGameLibrary },
	{ "DiskManager",       &ATUIState::showDiskManager },
	{ "CassetteControl",   &ATUIState::showCassetteControl },
	{ "About",             &ATUIState::showAboutDialog },
	{ "AdjustColors",      &ATUIState::showAdjustColors },
	{ "DisplaySettings",   &ATUIState::showDisplaySettings },
	{ "CartridgeMapper",   &ATUIState::showCartridgeMapper },
	{ "AudioOptions",      &ATUIState::showAudioOptions },
	{ "InputMappings",     &ATUIState::showInputMappings },
	{ "InputSetup",        &ATUIState::showInputSetup },
	{ "Profiles",          &ATUIState::showProfiles },
	{ "GlobalSearch",      &ATUIState::showGlobalSearch },
	{ "CommandLineHelp",   &ATUIState::showCommandLineHelp },
	{ "ChangeLog",         &ATUIState::showChangeLog },
	{ "CompatWarning",     &ATUIState::showCompatWarning },
	{ "DiskExplorer",      &ATUIState::showDiskExplorer },
	{ "CartridgeExplorer", &ATUIState::showCartridgeExplorer },
	{ "XEXExplorer",       &ATUIState::showXEXExplorer },
	{ "SetupWizard",       &ATUIState::showSetupWizard },
	{ "KeyboardShortcuts", &ATUIState::showKeyboardShortcuts },
	{ "KeyboardCustomize", &ATUIState::showKeyboardCustomize },
	{ "CompatDB",          &ATUIState::showCompatDB },
	{ "AdvancedConfig",    &ATUIState::showAdvancedConfig },
	{ "Cheater",           &ATUIState::showCheater },
	{ "LightPen",          &ATUIState::showLightPen },
	{ "Rewind",            &ATUIState::showRewind },
	{ "ScreenEffects",     &ATUIState::showScreenEffects },
};

static bool* FindDialogField(ATUIState &state, const std::string &name) {
	for (auto &m : kDialogMap) {
		if (name == m.name)
			return &(state.*(m.field));
	}
	return nullptr;
}

// Build the query_state JSON response
extern bool ATIsAppSuspendedSDL3();
extern bool ATInputSDL3_IsHoldingKeys();
extern void ATSyncCPUHistoryState();

static std::string BuildStateJson(ATSimulator &sim, ATUIState &state) {
	std::string json = "{\"ok\":true,\"state\":{";

	extern uint64_t g_skippedPresentations;
	json += "\"timing\":{\"runAhead\":";
	json += state.runAheadFrames ? "true" : "false";
	json += ",\"runAheadFrames\":" + std::to_string(state.runAheadFrames);
	json += ",\"effectiveRunAhead\":" + std::to_string(
		*ATSDLRunAheadStatus() ? 0 : g_runAheadBudget.Depth());
	json += ",\"workNs\":" + std::to_string(g_runAheadBudget.WorkNS());
	json += ",\"previewNs\":" + std::to_string(g_runAheadBudget.PreviewNS());
	json += ",\"runAheadStatus\":\"";
	json += JsonEscape(ATSDLRunAheadStatus());
	json += "\",\"frameDelayMs\":" + std::to_string(state.frameDelayMs);
	json += ",\"framesInFlight\":" + std::to_string(state.framesInFlight);
	const auto *activeBackend = ATUIGetDisplayBackend();
	json += ",\"effectiveFramesInFlight\":" + std::to_string(
		activeBackend ? activeBackend->GetFramesInFlight() : 0);
	json += ",\"skipMode\":" + std::to_string(state.presentationSkip);
	json += ",\"skipped\":" + std::to_string(g_skippedPresentations) + "},";

	json += "\"graphicsAdvisor\":{\"active\":";
	json += ATDisplayAdvisor::Active() ? "true" : "false";
	json += ",\"trial\":";
	json += ATDisplayAdvisor::TrialActive() ? "true" : "false";
	json += ",\"effectiveEffects\":";
	json += ATDisplayAdvisor::EffectiveEffects(state.screenEffectsMode != ATUIState::kSFXMode_None) ? "true" : "false";
	json += ",\"effectiveFilter\":" + std::to_string((unsigned)ATDisplayAdvisor::EffectiveFilter(ATUIGetDisplayFilterMode()));
	json += ",\"storedFilter\":" + std::to_string((unsigned)ATUIGetDisplayFilterMode());
	const auto advisor = ATDisplayAdvisor::GetDiagnostics();
	json += ",\"workMs\":" + std::to_string(advisor.work);
	json += ",\"presentMs\":" + std::to_string(advisor.present);
	json += ",\"waitAllowanceMs\":" + std::to_string(advisor.allowance);
	json += ",\"warmup\":" + std::to_string(advisor.warmup);
	json += ",\"slowFrames\":" + std::to_string(advisor.slow);
	json += ",\"eligible\":" + std::string(advisor.eligible ? "true" : "false");
	json += ",\"keyboardCapture\":" + std::string(ImGui::GetIO().WantCaptureKeyboard ? "true" : "false");
	json += ",\"focused\":" + std::string(g_pWindow && (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_INPUT_FOCUS) ? "true" : "false");
	json += "},";
	json += "\"graphicsRecovery\":{\"active\":";
	json += ATDisplayRecovery::Active() ? "true" : "false";
	json += ",\"preferred\":\"";
	json += ATDisplayBackendPreferenceName(ATDisplayBackendPreferenceLoad());
	json += "\",\"actual\":\"";
	json += ATDisplayRecovery::ActualRenderer();
	json += "\"},";
	json += "\"appSuspended\":";
	json += ATIsAppSuspendedSDL3() ? "true" : "false";
	json += ",\"mobile\":{\"gameLoaded\":";
	json += g_mobileState.gameLoaded ? "true" : "false";
	json += ",\"currentScreen\":" + std::to_string((int)g_mobileState.currentScreen);
	json += ",\"navFocusId\":" + std::to_string(ImGui::GetCurrentContext()->NavId);
	json += ",\"navCursorVisible\":";
	json += ImGui::GetCurrentContext()->NavCursorVisible ? "true" : "false";
	const auto& layout = g_mobileState.layout;
	json += ",\"fireButtons\":" + std::to_string(layout.fireButtons);
	json += ",\"fireRects\":[";
	for (const auto *rect : { &layout.btnFireA, &layout.btnFireB, &layout.btnFireC }) {
		if (rect != &layout.btnFireA)
			json += ',';
		json += "[" + std::to_string(rect->x0) + "," + std::to_string(rect->y0)
			+ "," + std::to_string(rect->x1) + "," + std::to_string(rect->y1) + "]";
	}
	json += "]";
	const auto touch = ATMobileUI_GetTouchOverlayVisibility(state, g_mobileState);
	json += ",\"touchOverlay\":{\"gameplay\":";
	json += touch.gameplay ? "true" : "false";
	json += ",\"console\":";
	json += touch.console ? "true" : "false";
	json += ",\"menu\":";
	json += touch.menu ? "true" : "false";
	json += "}},";

	// Dialog flags
	json += "\"dialogs\":{";
	bool first = true;
	for (auto &m : kDialogMap) {
		if (!first) json += ',';
		json += "\"";
		json += m.name;
		json += "\":";
		json += (state.*(m.field)) ? "true" : "false";
		first = false;
	}
	json += "}";

	json += ",\"videoOutput\":{\"name\":\"";
	json += JsonEscape(ATUIGetCurrentAltOutputName());
	json += "\",\"index\":" + std::to_string(ATUIGetCurrentAltViewIndex());
	json += ",\"active\":";
	json += ATSDLGetActiveVideoOutput() ? "true" : "false";
	int outputWidth = 0, outputHeight = 0;
	double outputPAR = 1;
	bool exactOutput = false;
	ATSDLGetVideoOutputGeometry(outputWidth, outputHeight, outputPAR, exactOutput);
	json += ",\"width\":" + std::to_string(outputWidth);
	json += ",\"height\":" + std::to_string(outputHeight);
	json += ",\"frameWidth\":" + std::to_string(g_pDisplay->GetFramePixelWidth());
	json += ",\"frameHeight\":" + std::to_string(g_pDisplay->GetFramePixelHeight());
	if (auto *backend = ATUIGetDisplayBackend()) {
		json += ",\"backend\":\"" + std::string(ATDisplayBackendTypeName(backend->GetType())) + "\"";
		json += ",\"textureWidth\":" + std::to_string(backend->GetTextureWidth());
		json += ",\"textureHeight\":" + std::to_string(backend->GetTextureHeight());
	}
	json += ",\"available\":[";
	if (auto *manager = ATSDLGetVideoOutputManager()) {
		for (uint32 i = 0; i < manager->GetOutputCount(); ++i) {
			if (i) json += ',';
			auto *output = manager->GetOutput(i);
			json += "{\"name\":\"" + JsonEscape(output->GetName());
			json += "\",\"displayName\":\"";
			json += JsonEscape(VDTextWToU8(output->GetDisplayName(), -1).c_str());
			json += "\"}";
		}
	}
	json += "]}";

	// Simulator state
	json += ",\"sim\":{";
	json += "\"running\":";
	json += sim.IsRunning() ? "true" : "false";
	json += ",\"paused\":";
	json += sim.IsPaused() ? "true" : "false";
	json += ",\"holdKeys\":";
	json += ATInputSDL3_IsHoldingKeys() ? "true" : "false";
	json += ",\"pendingHeldKey\":" + std::to_string(sim.GetPendingHeldKey());
	json += ",\"pendingHeldSwitches\":" + std::to_string(sim.GetPendingHeldSwitches());
	json += ",\"deviceHistory\":[";
	bool firstHistory = true;
	for (auto* device : sim.GetDeviceManager()->GetInterfaces<IATDeviceDebugTarget>(false, false, false)) {
		for (uint32 index = 0; auto* target = device->GetDebugTarget(index++); ) {
			if (auto* history = vdpoly_cast<IATDebugTargetHistory*>(target)) {
				if (!firstHistory) json += ',';
				firstHistory = false;
				json += history->GetHistoryEnabled() ? "true" : "false";
			}
		}
	}
	json += "]";
	json += ",\"turbo\":";
	json += sim.IsTurboModeEnabled() ? "true" : "false";

	json += ",\"speedPercent\":" + std::to_string(
		(ATUIGetSpeedModifier() + 1.0f) * (ATUIGetSlowMotion() ? 50.0f : 100.0f));
	json += ",\"menuOpen\":";
	json += ATUIIsMenuOpen() ? "true" : "false";
	json += ",\"menuPaused\":";
	json += ATUIShouldPauseForMenus() ? "true" : "false";
	json += ",\"fileDialogPaused\":";
	json += ATUIIsFileDialogPaused() ? "true" : "false";
	json += ",\"emulationTick\":";
	json += std::to_string(sim.GetScheduler()->GetTick64());

	json += ",\"cpuMode\":" + std::to_string((int)sim.GetCPUMode());
	json += ",\"cpuMultiplier\":" + std::to_string(sim.GetCPUSubCycles());
	json += ",\"memoryMode\":" + std::to_string((int)sim.GetMemoryMode());
	VDStringW devices;
	sim.GetDeviceManager()->SerializeDevice(nullptr, devices, true, true);
	json += ",\"devices\":\"" + JsonEscape(VDTextWToU8(devices).c_str()) + "\"";

	// Hardware type
	auto hwMode = sim.GetHardwareMode();
	json += ",\"hardwareMode\":";
	json += std::to_string((int)hwMode);

	json += "}";

	json += ",\"toolResult\":\"" + JsonEscape(ATUIGetToolsResultMessage()) + "\"";
	json += ",\"disks\":[";
	for (int i = 0; i < 15; ++i) {
		if (i) json += ',';
		const auto& disk = sim.GetDiskInterface(i);
		const auto *image = disk.GetDiskImage();
		const auto path = VDTextWToU8(disk.GetPath(), -1);
		json += "{\"path\":\"" + JsonEscape(path.c_str()) + "\"";
		json += ",\"sectorSize\":" + std::to_string(image ? image->GetSectorSize() : 0);
		json += ",\"sectors\":" + std::to_string(image ? image->GetVirtualSectorCount() : 0) + "}";
	}
	json += "]";

	json += ",\"configurationPage\":" + std::to_string(state.systemConfigCategory);
	json += ",\"profiles\":{\"current\":" + std::to_string(ATSettingsGetCurrentProfileId());
	json += ",\"defaults\":[";
	for (int i = 0; i < kATDefaultProfileCount; ++i) {
		if (i) json += ",";
		json += std::to_string(ATGetDefaultProfileId((ATDefaultProfile)i));
	}
	json += "]";
	json += ",\"temporary\":";
	json += ATSettingsGetTemporaryProfileMode() ? "true" : "false";
	json += ",\"items\":[";
	vdfastvector<uint32> profileIds;
	ATSettingsProfileEnum(profileIds);
	for (size_t i = 0; i < profileIds.size(); ++i) {
		const uint32 id = profileIds[i];
		if (i) json += ",";
		json += "{\"id\":" + std::to_string(id);
		json += ",\"name\":\"" + JsonEscape(VDTextWToU8(ATSettingsProfileGetName(id)).c_str()) + "\"";
		json += ",\"parent\":" + std::to_string(ATSettingsProfileGetParent(id));
		json += ",\"categories\":" + std::to_string((uint32)ATSettingsProfileGetCategoryMask(id));
		json += ",\"savedCategories\":" + std::to_string((uint32)ATSettingsProfileGetSavedCategoryMask(id));
		json += "}";
	}
	json += "]}";

	json += ",\"setupWizard\":{";
	json += "\"page\":";
	json += std::to_string(g_setupWiz.page);
	json += ",\"metadataConsentRecorded\":";
	json += ATMetadataGetSettings().mbConsentRecorded ? "true" : "false";
	json += "}";

	// Display state used by live-preview tests. The render loop consumes
	// screenEffectsMode every frame, so a change observed here is the same
	// change used for the next presented frame.
	json += ",\"display\":{";
	json += "\"screenEffectsMode\":";
	json += std::to_string((int)state.screenEffectsMode);
	json += "}";

	// Outbound-service gates. These are deliberately observable in test
	// mode so startup regressions can be caught without relying on timing
	// or an external packet sniffer.
	json += ",\"network\":{";
#ifdef ALTIRRA_NETPLAY_ENABLED
	json += "\"lobbyAccessActivated\":";
	json += ATNetplayUI::IsLobbyAccessActivated() ? "true" : "false";
#else
	json += "\"lobbyAccessActivated\":false";
#endif
	json += "}";

	// Visible windows
	json += ",\"windows\":[";
	ImGuiContext &g = *ImGui::GetCurrentContext();
	first = true;
	for (ImGuiWindow *win : g.Windows) {
		if (!win->Active || win->Hidden)
			continue;
		if (!first) json += ',';
		json += "{\"name\":\"";
		json += JsonEscape(win->Name);
		json += "\",\"x\":";
		json += std::to_string((int)win->Pos.x);
		json += ",\"y\":";
		json += std::to_string((int)win->Pos.y);
		json += ",\"w\":";
		json += std::to_string((int)win->Size.x);
		json += ",\"h\":";
		json += std::to_string((int)win->Size.y);
		json += ",\"focused\":";
		json += (g.NavWindow == win) ? "true" : "false";
		json += "}";
		first = false;
	}
	json += "]";

	json += "}}";
	return json;
}

// Build list_items JSON for items in a specific window
static std::string BuildItemListJson(const std::string &windowFilter) {
	std::string json = "{\"ok\":true,\"items\":[";
	bool first = true;

	for (auto &item : g_items) {
		// Skip items without labels (resize grips, borders, internal decorations)
		if (item.label.empty())
			continue;
		if (!windowFilter.empty() && item.windowName.find(windowFilter) == std::string::npos)
			continue;

		if (!first) json += ',';
		json += "{\"label\":\"";
		json += JsonEscape(item.label);
		json += "\",\"window\":\"";
		json += JsonEscape(item.windowName);
		json += "\",\"id\":";
		json += std::to_string(item.id);

		// Item type from status flags
		if (item.flags & ImGuiItemStatusFlags_Checkable) {
			json += ",\"type\":\"checkbox\"";
			json += ",\"checked\":";
			json += (item.flags & ImGuiItemStatusFlags_Checked) ? "true" : "false";
		} else if (item.flags & ImGuiItemStatusFlags_Openable) {
			json += ",\"type\":\"treenode\"";
			json += ",\"opened\":";
			json += (item.flags & ImGuiItemStatusFlags_Opened) ? "true" : "false";
		} else if (item.flags & ImGuiItemStatusFlags_Inputable) {
			json += ",\"type\":\"input\"";
		} else {
			json += ",\"type\":\"button\"";
		}

		json += ",\"disabled\":";
		json += (item.itemFlags & ImGuiItemFlags_Disabled) ? "true" : "false";

		json += ",\"x\":";
		json += std::to_string((int)item.rect.Min.x);
		json += ",\"y\":";
		json += std::to_string((int)item.rect.Min.y);
		json += ",\"w\":";
		json += std::to_string((int)(item.rect.Max.x - item.rect.Min.x));
		json += ",\"h\":";
		json += std::to_string((int)(item.rect.Max.y - item.rect.Min.y));

		json += "}";
		first = false;
	}

	json += "]}";
	return json;
}

// Find an item by window name substring and label
static const TestItem* FindItem(const std::string &windowFilter, const std::string &label) {
	if (label.empty())
		return nullptr;
	for (auto &item : g_items) {
		if (item.label.empty())
			continue;
		if (!windowFilter.empty() && item.windowName.find(windowFilter) == std::string::npos)
			continue;
		if (item.label == label)
			return &item;
	}
	return nullptr;
}

static ImGuiKey ParseTestKey(const std::string& keyName) {
	if (keyName == "delete" || keyName == "Delete" || keyName == "del")
		return ImGuiKey_Delete;
	if (keyName == "escape" || keyName == "Escape" || keyName == "esc")
		return ImGuiKey_Escape;
	if (keyName == "enter" || keyName == "Enter" || keyName == "return" || keyName == "Return")
		return ImGuiKey_Enter;
	if (keyName == "tab" || keyName == "Tab")
		return ImGuiKey_Tab;
	if (keyName == "f2" || keyName == "F2")
		return ImGuiKey_F2;
	if (keyName == "f9" || keyName == "F9")
		return ImGuiKey_F9;
	if (keyName == "pageup" || keyName == "PageUp" || keyName == "page_up")
		return ImGuiKey_PageUp;
	if (keyName == "pagedown" || keyName == "PageDown" || keyName == "page_down")
		return ImGuiKey_PageDown;
	if (keyName == "home" || keyName == "Home")
		return ImGuiKey_Home;
	if (keyName == "end" || keyName == "End")
		return ImGuiKey_End;
	if (keyName == "up" || keyName == "Up")
		return ImGuiKey_UpArrow;
	if (keyName == "down" || keyName == "Down")
		return ImGuiKey_DownArrow;
	if (keyName == "left" || keyName == "Left")
		return ImGuiKey_LeftArrow;
	if (keyName == "right" || keyName == "Right")
		return ImGuiKey_RightArrow;
	if (keyName.size() == 1) {
		const char key = (char)std::tolower((unsigned char)keyName[0]);
		if (key >= 'a' && key <= 'z') return (ImGuiKey)(ImGuiKey_A + key - 'a');
	}

	return ImGuiKey_None;
}

static bool ParseTestKeyChord(const std::string& text, PendingAction& action) {
	std::string keyName;
	size_t start = 0;

	for (;;) {
		const size_t plus = text.find('+', start);
		std::string part = text.substr(start,
			plus == std::string::npos ? std::string::npos : plus - start);

		if (part == "ctrl" || part == "Ctrl" || part == "control" || part == "Control") {
			action.ctrl = true;
		} else if (part == "shift" || part == "Shift") {
			action.shift = true;
		} else if (part == "alt" || part == "Alt") {
			action.alt = true;
		} else {
			keyName = part;
		}

		if (plus == std::string::npos)
			break;

		start = plus + 1;
	}

	action.key = ParseTestKey(keyName);
	return action.key != ImGuiKey_None;
}

static std::string DispatchCommand(std::string cmd, ATSimulator &sim, ATUIState &state) {
	std::string verb = NextToken(cmd);
	if (verb.empty())
		return JsonError("empty command");

	// --- Liveness ---
	if (verb == "ping") {
		return JsonOk();
	}

	// --- State queries ---
	if (verb == "graphics_advisor") {
		const std::string event = NextToken(cmd);
		if (event != "slow" && event != "vsync" && event != "cpu" && event != "paused")
			return JsonError("usage: graphics_advisor <slow|vsync|cpu|paused>");
		ATDisplayAdvisor::InjectTest(event.c_str());
		return JsonOk();
	}
	if (verb == "graphics_recovery") {
		const std::string event = NextToken(cmd);
		if (event != "slow" && event != "failed")
			return JsonError("usage: graphics_recovery <slow|failed>");
		ATDisplayRecovery::InjectTest(event.c_str());
		return "{\"ok\":true}";
	}

	if (verb == "query_state") {
		return BuildStateJson(sim, state);
	}

	if (verb == "list_items") {
		std::string windowFilter = NextToken(cmd);
		return BuildItemListJson(windowFilter);
	}

	if (verb == "query_window" || verb == "query_window_label") {
		std::string title = (verb == "query_window_label")
			? RestOfLine(cmd)
			: NextToken(cmd);
		if (title.empty())
			return JsonError(std::string("usage: ") + verb + " <title>");

		ImGuiWindow *win = ImGui::FindWindowByName(title.c_str());
		if (!win || !win->Active || win->Hidden)
			return "{\"ok\":true,\"visible\":false}";

		std::string json = "{\"ok\":true,\"visible\":true";
		json += ",\"x\":" + std::to_string((int)win->Pos.x);
		json += ",\"y\":" + std::to_string((int)win->Pos.y);
		json += ",\"w\":" + std::to_string((int)win->Size.x);
		json += ",\"h\":" + std::to_string((int)win->Size.y);
		json += "}";
		return json;
	}

	if (verb == "query_command") {
		std::string command = RestOfLine(cmd);
		if (command.empty())
			return JsonError("usage: query_command <command>");

		return BuildCommandJson(command);
	}

	if (verb == "query_console_input") {
		std::string json = "{\"ok\":true,\"text\":\"";
		json += JsonEscape(ATUIDebuggerGetConsoleInputTextForTest());
		json += "\"}";
		return json;
	}

	if (verb == "query_debugger_focus") {
		const uint32 paneId = ATUIDebuggerGetFocusedPaneId();
		const uint32 keyboardPaneId =
			ATUIDebuggerGetKeyboardFocusPaneId();
		std::string json = "{\"ok\":true,\"pane_id\":";
		json += std::to_string(paneId);
		json += ",\"keyboard_pane_id\":";
		json += std::to_string(keyboardPaneId);
		json += ",\"display_input\":";
		json += keyboardPaneId == kATUIPaneId_Display ? "true" : "false";
		json += ",\"text_input_active\":";
		json += g_pWindow && SDL_TextInputActive(g_pWindow)
			? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "query_message_box") {
		std::string json = "{\"ok\":true,\"seq\":";
		json += std::to_string(g_lastMessageBoxSeq);
		json += ",\"kind\":\"";
		json += JsonEscape(g_lastMessageBoxKind);
		json += "\",\"title\":\"";
		json += JsonEscape(g_lastMessageBoxTitle);
		json += "\",\"message\":\"";
		json += JsonEscape(g_lastMessageBoxMessage);
		json += "\"}";
		return json;
	}

	if (verb == "clear_message_box") {
		g_lastMessageBoxSeq = 0;
		g_lastMessageBoxKind.clear();
		g_lastMessageBoxTitle.clear();
		g_lastMessageBoxMessage.clear();
		return JsonOk();
	}

	if (verb == "debugger_request_file") {
		std::string mode = NextToken(cmd);
		if (mode != "open" && mode != "save")
			return JsonError("usage: debugger_request_file <open|save> [utf8_path]");

		VDStringW pathW;
		ATUIDebuggerRequestFileForTest(mode == "save", RestOfLine(cmd).c_str(), pathW);

		std::string json = "{\"ok\":true,\"save\":";
		json += (mode == "save") ? "true" : "false";
		json += ",\"path\":\"";
		json += JsonEscape(VDTextWToU8(pathW).c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_format_trace") {
		std::string traceText = RestOfLine(cmd);

		VDStringA command;
		VDStringA error;
		const bool ok = ATUIDebuggerFormatBreakpointTraceForTest(
			traceText.c_str(),
			command,
			error);

		std::string json = "{\"ok\":true,\"valid\":";
		json += ok ? "true" : "false";
		json += ",\"command\":\"";
		json += JsonEscape(command.c_str());
		json += "\",\"error\":\"";
		json += JsonEscape(error.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_submit") {
		auto args = ParseKeyValueArgs(RestOfLine(cmd));

		uint32 userIdx = (uint32)-1;
		VDStringA error;
		const bool ok = ATUIDebuggerSubmitBreakpointForTest(
			GetIntArg(args, "type", 0),
			GetCStringArg(args, "location", ""),
			GetBoolArg(args, "condition", false),
			GetCStringArg(args, "condition_text", ""),
			GetBoolArg(args, "stop", true),
			GetBoolArg(args, "command", false),
			GetCStringArg(args, "command_text", ""),
			GetBoolArg(args, "trace", false),
			GetCStringArg(args, "trace_text", ""),
			userIdx,
			error);

		std::string json = "{\"ok\":true,\"valid\":";
		json += ok ? "true" : "false";
		json += ",\"id\":";
		json += ok ? std::to_string(userIdx) : "-1";
		json += ",\"error\":\"";
		json += JsonEscape(error.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_describe") {
		std::string idStr = NextToken(cmd);
		if (idStr.empty())
			return JsonError("usage: breakpoint_describe <id>");

		const uint32 id = (uint32)strtoul(idStr.c_str(), nullptr, 0);
		VDStringA desc;
		const bool found = ATUIDebuggerDescribeBreakpointForTest(id, desc);

		std::string json = "{\"ok\":true,\"found\":";
		json += found ? "true" : "false";
		json += ",\"description\":\"";
		json += JsonEscape(desc.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_format_description") {
		auto args = ParseKeyValueArgs(RestOfLine(cmd));

		VDStringA desc;
		const bool ok = ATUIDebuggerFormatBreakpointDescriptionForTest(
			GetBoolArg(args, "oneshot", false),
			GetBoolArg(args, "clear", false),
			GetBoolArg(args, "trace", false),
			desc);

		std::string json = "{\"ok\":true,\"valid\":";
		json += ok ? "true" : "false";
		json += ",\"description\":\"";
		json += JsonEscape(desc.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_delete") {
		std::string idStr = NextToken(cmd);
		if (idStr.empty())
			return JsonError("usage: breakpoint_delete <id>");

		const uint32 id = (uint32)strtoul(idStr.c_str(), nullptr, 0);
		const bool deleted = ATUIDebuggerDeleteBreakpointForTest(id);

		std::string json = "{\"ok\":true,\"deleted\":";
		json += deleted ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "breakpoint_select") {
		std::string idStr = NextToken(cmd);
		if (idStr.empty())
			return JsonError("usage: breakpoint_select <id>");

		const uint32 id = (uint32)strtoul(idStr.c_str(), nullptr, 0);
		const bool selected = ATUIDebuggerSelectBreakpointForTest(id);

		std::string json = "{\"ok\":true,\"selected\":";
		json += selected ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "breakpoint_delete_selected") {
		std::string idStr = NextToken(cmd);
		if (idStr.empty())
			return JsonError("usage: breakpoint_delete_selected <id>");

		const uint32 id = (uint32)strtoul(idStr.c_str(), nullptr, 0);
		int remainingCount = -1;
		const bool deleted = ATUIDebuggerDeleteBreakpointViaPaneForTest(id, remainingCount);

		std::string json = "{\"ok\":true,\"deleted\":";
		json += deleted ? "true" : "false";
		json += ",\"remaining\":";
		json += std::to_string(remainingCount);
		json += "}";
		return json;
	}

	if (verb == "breakpoint_pane_order") {
		VDStringA rowOrder;
		if (!ATUIDebuggerGetBreakpointPaneOrderForTest(rowOrder))
			return JsonError("breakpoint pane is not available");

		std::string json = "{\"ok\":true,\"order\":\"";
		json += JsonEscape(rowOrder.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "breakpoint_count") {
		std::string json = "{\"ok\":true,\"count\":";
		json += std::to_string(ATUIDebuggerCountBreakpointsForTest());
		json += "}";
		return json;
	}

	if (verb == "watch_interface") {
		std::string expr = RestOfLine(cmd);

		ATUIDebuggerOpen();
		ATActivateUIPane(kATUIPaneId_WatchN, true, true);

		auto *watchPane = static_cast<IATUIDebuggerWatchPane *>(
			ATGetUIPaneAs(kATUIPaneId_WatchN, IATUIDebuggerWatchPane::kTypeID));

		const bool found = watchPane != nullptr;
		const bool added = found && !expr.empty();

		if (added)
			watchPane->AddWatch(expr.c_str());

		std::string json = "{\"ok\":true,\"found\":";
		json += found ? "true" : "false";
		json += ",\"added\":";
		json += added ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "watch_edit") {
		std::string expr = RestOfLine(cmd);

		VDStringA state;
		const bool edited = ATUIDebuggerEditWatchForTest(expr.c_str(), state);

		std::string json = "{\"ok\":true,\"edited\":";
		json += edited ? "true" : "false";
		json += ",\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "watch_printable_edit") {
		std::string first = NextToken(cmd);
		std::string suffix = RestOfLine(cmd);
		if (first.empty())
			return JsonError("usage: watch_printable_edit <char> [suffix]");

		VDStringA state;
		const bool edited = ATUIDebuggerPrintableEditWatchForTest(first[0],
			suffix.c_str(),
			state);

		std::string json = "{\"ok\":true,\"edited\":";
		json += edited ? "true" : "false";
		json += ",\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "watch_delete_selected") {
		VDStringA state;
		const bool deleted = ATUIDebuggerDeleteSelectedWatchForTest(state);

		std::string json = "{\"ok\":true,\"deleted\":";
		json += deleted ? "true" : "false";
		json += ",\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "watch_describe") {
		VDStringA state;
		if (!ATUIDebuggerDescribeWatchForTest(state))
			return JsonError("watch pane is not available");

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "watch_clear_all") {
		IATDebugger *dbg = ATGetDebugger();
		if (!dbg)
			return JsonError("debugger is not available");

		dbg->ClearAllWatches();
		return JsonOk();
	}

	if (verb == "watch_count") {
		IATDebugger *dbg = ATGetDebugger();
		if (!dbg)
			return JsonError("debugger is not available");

		int count = 0;
		for (int i = 0; i < 8; ++i) {
			ATDebuggerWatchInfo info {};
			if (dbg->GetWatchInfo(i, info))
				++count;
		}

		std::string json = "{\"ok\":true,\"count\":";
		json += std::to_string(count);
		json += "}";
		return json;
	}

	if (verb == "watch_fill") {
		IATDebugger *dbg = ATGetDebugger();
		if (!dbg)
			return JsonError("debugger is not available");

		dbg->ClearAllWatches();

		int added = 0;
		for (int i = 0; i < 8; ++i) {
			if (dbg->AddWatch(0x2000 + (uint32)i, 1) >= 0)
				++added;
		}

		std::string json = "{\"ok\":true,\"added\":";
		json += std::to_string(added);
		json += "}";
		return json;
	}

	if (verb == "memory_add_to_watch_expr") {
		std::string addrStr = NextToken(cmd);
		auto args = ParseKeyValueArgs(cmd);
		if (addrStr.empty())
			return JsonError("usage: memory_add_to_watch_expr <addr> [word=1]");

		const uint32 addr = (uint32)strtoul(addrStr.c_str(), nullptr, 0);
		const bool wordMode = GetBoolArg(args, "word", false);

		VDStringA expr;
		if (!ATUIDebuggerFormatMemoryAddToWatchForTest(addr, wordMode, expr))
			return JsonError("memory add-to-watch expression test failed");

		std::string json = "{\"ok\":true,\"expr\":\"";
		json += JsonEscape(expr.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "memory_track_on_screen") {
		std::string addrStr = NextToken(cmd);
		auto args = ParseKeyValueArgs(cmd);
		if (addrStr.empty())
			return JsonError("usage: memory_track_on_screen <addr> [len=1]");

		const uint32 addr = (uint32)strtoul(addrStr.c_str(), nullptr, 0);
		const int len = GetIntArg(args, "len", 1);

		int watchIndex = -1;
		const bool added = ATUIDebuggerTrackMemoryOnScreenForTest(addr,
			len,
			watchIndex);

		std::string json = "{\"ok\":true,\"added\":";
		json += added ? "true" : "false";
		json += ",\"watch_index\":";
		json += std::to_string(watchIndex);
		json += ",\"overflow\":";
		json += added ? "false" : "true";
		json += "}";
		return json;
	}

	if (verb == "memory_ensure_visible") {
		auto args = ParseKeyValueArgs(RestOfLine(cmd));
		const uint32 viewStart = (uint32)strtoul(
			args["view"].empty() ? "0" : args["view"].c_str(), nullptr, 0);
		const uint32 highlight = (uint32)strtoul(
			args["highlight"].empty() ? "0" : args["highlight"].c_str(), nullptr, 0);
		const uint32 columns = (uint32)GetIntArg(args, "columns", 16);
		const uint32 rows = (uint32)GetIntArg(args, "rows", 16);

		uint32 outViewStart = 0;
		if (!ATUIDebuggerEnsureMemoryHighlightVisibleForTest(viewStart,
			columns,
			rows,
			highlight,
			outViewStart))
			return JsonError("memory pane is not available");

		char viewBuf[32];
		snprintf(viewBuf, sizeof(viewBuf), "$%08X", outViewStart);

		std::string json = "{\"ok\":true,\"view_start\":\"";
		json += viewBuf;
		json += "\"}";
		return json;
	}

	if (verb == "memory_navigation") {
		std::string op = NextToken(cmd);
		auto args = ParseKeyValueArgs(cmd);
		if (op.empty()) {
			return JsonError(
				"usage: memory_navigation <left|right|up|down|ctrl_up|ctrl_down|page_up|page_down|enter|tab> view=<addr> highlight=<addr> [columns=16] [rows=16] [data=0]");
		}

		const uint32 viewStart = (uint32)strtoul(
			args["view"].empty() ? "0" : args["view"].c_str(), nullptr, 0);
		const uint32 highlight = (uint32)strtoul(
			args["highlight"].empty() ? "0" : args["highlight"].c_str(), nullptr, 0);
		const uint32 columns = (uint32)GetIntArg(args, "columns", 16);
		const uint32 rows = (uint32)GetIntArg(args, "rows", 16);
		const bool dataColumn = GetIntArg(args, "data", 0) != 0;

		uint32 outViewStart = 0;
		uint32 outHighlight = 0;
		bool outDataColumn = false;
		if (!ATUIDebuggerMemoryNavigationForTest(viewStart,
				columns,
				rows,
				highlight,
				dataColumn,
				op.c_str(),
				outViewStart,
				outHighlight,
				outDataColumn)) {
			return JsonError("memory navigation test failed");
		}

		char viewBuf[32];
		char highlightBuf[32];
		snprintf(viewBuf, sizeof(viewBuf), "$%08X", outViewStart);
		snprintf(highlightBuf, sizeof(highlightBuf), "$%08X", outHighlight);

		std::string json = "{\"ok\":true,\"view_start\":\"";
		json += viewBuf;
		json += "\",\"highlight\":\"";
		json += highlightBuf;
		json += "\",\"data\":";
		json += outDataColumn ? "true" : "false";
		json += "}";
		return json;
	}

		if (verb == "memory_hex_edit" || verb == "memory_hex_cancel") {
		std::string addrStr = NextToken(cmd);
		std::string valueStr = NextToken(cmd);
		if (addrStr.empty() || valueStr.empty()) {
			return JsonError(verb == "memory_hex_edit"
				? "usage: memory_hex_edit <addr> <byte>"
				: "usage: memory_hex_cancel <addr> <byte>");
		}

		const uint32 addr = (uint32)strtoul(addrStr.c_str(), nullptr, 0);
		const uint8 value = (uint8)strtoul(valueStr.c_str(), nullptr, 0);
		uint8 before = 0;
		uint8 after = 0;
		uint32 selectedAddr = 0;
		bool selectionEnabled = false;

		bool ok = false;
		if (verb == "memory_hex_edit") {
			ok = ATUIDebuggerEditMemoryHexByteForTest(addr,
				value,
				before,
				after);
		} else {
			ok = ATUIDebuggerCancelMemoryHexByteEditForTest(addr,
				value,
				before,
				after,
				selectedAddr,
				selectionEnabled);
		}

		if (!ok)
			return JsonError("memory hex edit test failed");

		char beforeBuf[8];
		char afterBuf[8];
		char selectedBuf[16];
		snprintf(beforeBuf, sizeof(beforeBuf), "$%02X", before);
		snprintf(afterBuf, sizeof(afterBuf), "$%02X", after);
		snprintf(selectedBuf, sizeof(selectedBuf), "$%04X", selectedAddr & 0xffff);

		std::string json = "{\"ok\":true,\"before\":\"";
		json += beforeBuf;
		json += "\",\"after\":\"";
		json += afterBuf;
		json += "\"";

		if (verb == "memory_hex_cancel") {
			json += ",\"selected\":\"";
			json += selectedBuf;
			json += "\",\"selection_enabled\":";
			json += selectionEnabled ? "true" : "false";
		}

		json += "}";
			return json;
		}

		if (verb == "memory_hex_auto_advance") {
			std::string modeStr = NextToken(cmd);
			std::string digits = NextToken(cmd);
			auto args = ParseKeyValueArgs(cmd);
			if (modeStr.empty() || digits.empty()) {
				return JsonError(
					"usage: memory_hex_auto_advance <hex_byte|hex_word> <digits> view=<addr> highlight=<addr> [columns=16] [rows=16]");
			}

			int mode = -1;
			if (modeStr == "hex_byte")
				mode = 0;
			else if (modeStr == "hex_word")
				mode = 1;
			else
				return JsonError("bad hex mode: " + modeStr);

			const uint32 viewStart = (uint32)strtoul(
				args["view"].empty() ? "0" : args["view"].c_str(), nullptr, 0);
			const uint32 highlight = (uint32)strtoul(
				args["highlight"].empty() ? "0" : args["highlight"].c_str(), nullptr, 0);
			const uint32 columns = (uint32)GetIntArg(args, "columns", 16);
			const uint32 rows = (uint32)GetIntArg(args, "rows", 16);

			uint16 value = 0;
			uint32 selectedAddr = 0;
			uint32 outViewStart = 0;
			if (!ATUIDebuggerMemoryHexAutoAdvanceForTest(mode,
					viewStart,
					columns,
					rows,
					highlight,
					digits.c_str(),
					value,
					selectedAddr,
					outViewStart)) {
				return JsonError("memory hex auto-advance test failed");
			}

			char valueBuf[16];
			char selectedBuf[32];
			char viewBuf[32];
			if (mode == 0)
				snprintf(valueBuf, sizeof(valueBuf), "$%02X", value & 0xff);
			else
				snprintf(valueBuf, sizeof(valueBuf), "$%04X", value);
			snprintf(selectedBuf, sizeof(selectedBuf), "$%08X", selectedAddr);
			snprintf(viewBuf, sizeof(viewBuf), "$%08X", outViewStart);

			std::string json = "{\"ok\":true,\"mode\":\"";
			json += JsonEscape(modeStr);
			json += "\",\"value\":\"";
			json += valueBuf;
			json += "\",\"selected\":\"";
			json += selectedBuf;
			json += "\",\"view_start\":\"";
			json += viewBuf;
			json += "\"}";
			return json;
		}

		if (verb == "memory_value_edit") {
		std::string modeStr = NextToken(cmd);
		std::string addrStr = NextToken(cmd);
		std::string valueStr = NextToken(cmd);
		if (modeStr.empty() || addrStr.empty() || valueStr.empty()) {
			return JsonError(
				"usage: memory_value_edit <hex_byte|hex_word|dec_byte|dec_word> <addr> <value>");
		}

		int mode = -1;
		if (modeStr == "hex_byte")
			mode = 0;
		else if (modeStr == "hex_word")
			mode = 1;
		else if (modeStr == "dec_byte")
			mode = 2;
		else if (modeStr == "dec_word")
			mode = 3;
		else
			return JsonError("bad value mode: " + modeStr);

		char *end = nullptr;
		uint32 addr = (uint32)strtoul(addrStr.c_str(), &end, 0);
		if (end == addrStr.c_str() || *end)
			return JsonError("bad address: " + addrStr);

		const uint32 value = (uint32)strtoul(valueStr.c_str(), &end, 0);
		if (end == valueStr.c_str() || *end || value > 0xFFFF)
			return JsonError("bad value: " + valueStr);

		uint16 before = 0;
		uint16 after = 0;
		if (!ATUIDebuggerEditMemoryValueForTest(mode,
				addr,
				(uint16)value,
				before,
				after)) {
			return JsonError("memory value edit test failed");
		}

		const bool wordMode = mode == 1 || mode == 3;
		char beforeBuf[16];
		char afterBuf[16];
		if (wordMode) {
			snprintf(beforeBuf, sizeof(beforeBuf), "$%04X", before);
			snprintf(afterBuf, sizeof(afterBuf), "$%04X", after);
		} else {
			snprintf(beforeBuf, sizeof(beforeBuf), "$%02X", before & 0xff);
			snprintf(afterBuf, sizeof(afterBuf), "$%02X", after & 0xff);
		}

		std::string json = "{\"ok\":true,\"mode\":\"";
		json += JsonEscape(modeStr);
		json += "\",\"before\":\"";
		json += beforeBuf;
		json += "\",\"after\":\"";
		json += afterBuf;
		json += "\"}";
			return json;
		}

		if (verb == "memory_text_auto_advance") {
			std::string modeStr = NextToken(cmd);
			std::string chStr = NextToken(cmd);
			auto args = ParseKeyValueArgs(cmd);
			if (modeStr.empty() || chStr.empty())
				return JsonError("usage: memory_text_auto_advance <atascii|internal> <char_code> view=<addr> highlight=<addr> [columns=16] [rows=16]");

			int mode = -1;
			if (modeStr == "atascii")
				mode = 0;
			else if (modeStr == "internal")
				mode = 1;
			else
				return JsonError("bad text mode: " + modeStr);

			char *end = nullptr;
			const uint32 ch = (uint32)strtoul(chStr.c_str(), &end, 0);
			if (end == chStr.c_str() || *end || ch > 0x7e || ch < 0x20)
				return JsonError("bad character code: " + chStr);

			const uint32 viewStart = (uint32)strtoul(
				args["view"].empty() ? "0" : args["view"].c_str(), nullptr, 0);
			const uint32 highlight = (uint32)strtoul(
				args["highlight"].empty() ? "0" : args["highlight"].c_str(), nullptr, 0);
			const uint32 columns = (uint32)GetIntArg(args, "columns", 16);
			const uint32 rows = (uint32)GetIntArg(args, "rows", 16);

			uint8 written = 0;
			uint32 selectedAddr = 0;
			uint32 outViewStart = 0;
			if (!ATUIDebuggerMemoryTextAutoAdvanceForTest(mode,
					viewStart,
					columns,
					rows,
					highlight,
					(uint8)ch,
					written,
					selectedAddr,
					outViewStart)) {
				return JsonError("memory text auto-advance test failed");
			}

			char writtenBuf[8];
			char selectedBuf[32];
			char viewBuf[32];
			snprintf(writtenBuf, sizeof(writtenBuf), "$%02X", written);
			snprintf(selectedBuf, sizeof(selectedBuf), "$%08X", selectedAddr);
			snprintf(viewBuf, sizeof(viewBuf), "$%08X", outViewStart);

			std::string json = "{\"ok\":true,\"mode\":\"";
			json += JsonEscape(modeStr);
			json += "\",\"written\":\"";
			json += writtenBuf;
			json += "\",\"selected\":\"";
			json += selectedBuf;
			json += "\",\"view_start\":\"";
			json += viewBuf;
			json += "\"}";
			return json;
		}

		if (verb == "memory_text_edit") {
		std::string modeStr = NextToken(cmd);
		std::string addrStr = NextToken(cmd);
		std::string chStr = NextToken(cmd);
		if (modeStr.empty() || addrStr.empty() || chStr.empty())
			return JsonError("usage: memory_text_edit <atascii|internal> <addr> <char_code>");

		int mode = -1;
		if (modeStr == "atascii")
			mode = 0;
		else if (modeStr == "internal")
			mode = 1;
		else
			return JsonError("bad text mode: " + modeStr);

		char *end = nullptr;
		uint32 addr = (uint32)strtoul(addrStr.c_str(), &end, 0);
		if (end == addrStr.c_str() || *end)
			return JsonError("bad address: " + addrStr);

		const uint32 ch = (uint32)strtoul(chStr.c_str(), &end, 0);
		if (end == chStr.c_str() || *end || ch > 0x7e || ch < 0x20)
			return JsonError("bad character code: " + chStr);

		uint8 before = 0;
		uint8 after = 0;
		uint8 written = 0;
		if (!ATUIDebuggerEditMemoryTextForTest(mode,
				addr,
				(uint8)ch,
				before,
				after,
				written)) {
			return JsonError("memory text edit test failed");
		}

		char beforeBuf[8];
		char afterBuf[8];
		char writtenBuf[8];
		snprintf(beforeBuf, sizeof(beforeBuf), "$%02X", before);
		snprintf(afterBuf, sizeof(afterBuf), "$%02X", after);
		snprintf(writtenBuf, sizeof(writtenBuf), "$%02X", written);

		std::string json = "{\"ok\":true,\"mode\":\"";
		json += JsonEscape(modeStr);
		json += "\",\"before\":\"";
		json += beforeBuf;
		json += "\",\"written\":\"";
		json += writtenBuf;
		json += "\",\"after\":\"";
		json += afterBuf;
		json += "\"}";
		return json;
	}

	if (verb == "disasm_selected_breakpoint") {
		std::string mode = NextToken(cmd);
		if (mode.empty())
			mode = "query";
		if (mode != "query" && mode != "toggle")
			return JsonError("usage: disasm_selected_breakpoint [query|toggle]");

		ATUIDebuggerOpen();
		ATActivateUIPane(kATUIPaneId_Disassembly, true, true);

		int line = -1;
		uint32 addr = 0;
		bool hasBreakpoint = false;
		const bool valid = mode == "toggle"
			? ATUIDebuggerToggleDisassemblySelectedBreakpointForTest(line, addr, hasBreakpoint)
			: ATUIDebuggerQueryDisassemblySelectedBreakpointForTest(line, addr, hasBreakpoint);

		char addrBuf[32];
		snprintf(addrBuf, sizeof(addrBuf), "$%04X", addr & 0xFFFF);

		std::string json = "{\"ok\":true,\"valid\":";
		json += valid ? "true" : "false";
		json += ",\"line\":";
		json += std::to_string(line);
		json += ",\"address\":\"";
		json += JsonEscape(addrBuf);
		json += "\",\"has_breakpoint\":";
		json += hasBreakpoint ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "disasm_context") {
		std::string action = NextToken(cmd);
		if (action != "go_source")
			return JsonError("usage: disasm_context <go_source>");

		int line = -1;
		uint32 addr = 0;
		bool applied = false;
		if (!ATUIDebuggerDisassemblyGoToSelectedSourceForTest(
				line,
				addr,
				applied)) {
			return JsonError("disassembly context action failed");
		}

		char addrBuf[32];
		snprintf(addrBuf, sizeof(addrBuf), "$%04X", addr & 0xFFFF);

		std::string json = "{\"ok\":true,\"applied\":";
		json += applied ? "true" : "false";
		json += ",\"line\":";
		json += std::to_string(line);
		json += ",\"address\":\"";
		json += JsonEscape(addrBuf);
		json += "\"}";
		return json;
	}

	if (verb == "disasm_target_nav") {
		VDStringA state;
		if (!ATUIDebuggerDisassemblyTargetNavigationForTest(state))
			return JsonError("disassembly target navigation test failed");

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "disasm_preview") {
		VDStringA state;
		if (!ATUIDebuggerDisassemblyCallPreviewForTest(state))
			return JsonError("disassembly call preview test failed");

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "disasm_breakpoint_runstop_regression") {
		ATUIDebuggerOpen();
		ATActivateUIPane(kATUIPaneId_Disassembly, true, true);

		int initialLine = -1;
		uint32 initialAddr = 0;
		bool initialHas = false;
		if (!ATUIDebuggerQueryDisassemblySelectedBreakpointForTest(
				initialLine,
				initialAddr,
				initialHas)) {
			return JsonError("disassembly selected-line query failed");
		}

		int line = initialLine;
		uint32 addr = initialAddr;
		bool hasBreakpoint = initialHas;

		if (initialHas
			&& !ATUIDebuggerToggleDisassemblySelectedBreakpointForTest(
				line,
				addr,
				hasBreakpoint)) {
			return JsonError("disassembly breakpoint baseline clear failed");
		}

		bool firstToggleHas = false;
		line = initialLine;
		addr = initialAddr;
		if (!ATUIDebuggerToggleDisassemblySelectedBreakpointForTest(
				line,
				addr,
				firstToggleHas)) {
			return JsonError("disassembly first breakpoint toggle failed");
		}

		int afterRunStopLine = -1;
		uint32 afterRunStopAddr = 0;
		bool afterRunStopHas = false;
		if (!ATUIDebuggerSimulateDisassemblyRunStopForTest(
				initialAddr,
				afterRunStopLine,
				afterRunStopAddr,
				afterRunStopHas)) {
			return JsonError("disassembly run/stop simulation failed");
		}

		int secondToggleLine = -1;
		uint32 secondToggleAddr = 0;
		bool secondToggleHas = true;
		if (!ATUIDebuggerToggleDisassemblySelectedBreakpointForTest(
				secondToggleLine,
				secondToggleAddr,
				secondToggleHas)) {
			return JsonError("disassembly second breakpoint toggle failed");
		}

		bool restoredHas = secondToggleHas;
		if (initialHas) {
			int restoreLine = -1;
			uint32 restoreAddr = 0;
			if (!ATUIDebuggerToggleDisassemblySelectedBreakpointForTest(
					restoreLine,
					restoreAddr,
					restoredHas)) {
				return JsonError("disassembly breakpoint restore failed");
			}
		}

		char initialAddrBuf[32];
		char afterAddrBuf[32];
		char secondAddrBuf[32];
		snprintf(initialAddrBuf, sizeof(initialAddrBuf), "$%04X", initialAddr & 0xFFFF);
		snprintf(afterAddrBuf, sizeof(afterAddrBuf), "$%04X", afterRunStopAddr & 0xFFFF);
		snprintf(secondAddrBuf, sizeof(secondAddrBuf), "$%04X", secondToggleAddr & 0xFFFF);

		const bool passed = firstToggleHas
			&& afterRunStopHas
			&& !secondToggleHas
			&& afterRunStopAddr == initialAddr
			&& secondToggleAddr == initialAddr
			&& restoredHas == initialHas;

		std::string json = "{\"ok\":true,\"passed\":";
		json += passed ? "true" : "false";
		json += ",\"initial_line\":";
		json += std::to_string(initialLine);
		json += ",\"initial_address\":\"";
		json += JsonEscape(initialAddrBuf);
		json += "\",\"initial_has_breakpoint\":";
		json += initialHas ? "true" : "false";
		json += ",\"after_first_toggle\":";
		json += firstToggleHas ? "true" : "false";
		json += ",\"after_runstop_line\":";
		json += std::to_string(afterRunStopLine);
		json += ",\"after_runstop_address\":\"";
		json += JsonEscape(afterAddrBuf);
		json += "\",\"after_runstop_has_breakpoint\":";
		json += afterRunStopHas ? "true" : "false";
		json += ",\"after_second_toggle_address\":\"";
		json += JsonEscape(secondAddrBuf);
		json += "\",\"after_second_toggle\":";
		json += secondToggleHas ? "true" : "false";
		json += ",\"restored_has_breakpoint\":";
		json += restoredHas ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "targets_activate") {
		std::string rowStr = NextToken(cmd);
		if (rowStr.empty())
			return JsonError("usage: targets_activate <row>");

		const int row = atoi(rowStr.c_str());
		uint32 currentTarget = 0;
		uint32 targetCount = 0;
		VDStringA error;
		const bool activated = ATUIDebuggerActivateTargetForTest(row,
			currentTarget,
			targetCount,
			error);

		std::string json = "{\"ok\":true,\"activated\":";
		json += activated ? "true" : "false";
		json += ",\"current\":";
		json += std::to_string(currentTarget);
		json += ",\"count\":";
		json += std::to_string(targetCount);
		json += ",\"error\":\"";
		json += JsonEscape(error.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "debug_display") {
		std::string subcmd = NextToken(cmd);
		VDStringA state;
		bool applied = true;

		if (subcmd == "describe") {
			if (!ATUIDebuggerDescribeDebugDisplayForTest(state))
				return JsonError("debug display pane is not available");
		} else if (subcmd == "dl") {
			applied = ATUIDebuggerApplyDebugDisplayDLForTest(
				RestOfLine(cmd).c_str(), state);
		} else if (subcmd == "pf") {
			applied = ATUIDebuggerApplyDebugDisplayPFForTest(
				RestOfLine(cmd).c_str(), state);
		} else if (subcmd == "filter") {
			std::string modeStr = NextToken(cmd);
			if (modeStr.empty())
				return JsonError("usage: debug_display filter <1|2|3>");
			applied = ATUIDebuggerSetDebugDisplayFilterForTest(
				atoi(modeStr.c_str()), state);
		} else if (subcmd == "palette") {
			std::string modeStr = NextToken(cmd);
			if (modeStr.empty())
				return JsonError("usage: debug_display palette <0|1>");
			applied = ATUIDebuggerSetDebugDisplayPaletteForTest(
				atoi(modeStr.c_str()), state);
		} else {
			return JsonError("usage: debug_display <describe|dl|pf|filter|palette> ...");
		}

		std::string json = "{\"ok\":true,\"applied\":";
		json += applied ? "true" : "false";
		json += ",\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "history_interface") {
		ATUIDebuggerOpen();
		ATActivateUIPane(kATUIPaneId_History, true, true);

		auto *historyPane = static_cast<IATUIDebuggerHistoryPane *>(
			ATGetUIPaneAs(kATUIPaneId_History, IATUIDebuggerHistoryPane::kTypeID));

		std::string json = "{\"ok\":true,\"found\":";
		json += historyPane ? "true" : "false";
		json += "}";
		return json;
	}

	if (verb == "history_describe") {
		VDStringA state;
		if (!ATUIDebuggerDescribeHistoryForTest(state))
			return JsonError("history pane is not available");

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "history_context") {
		std::string action = NextToken(cmd);
		if (action.empty()) {
			return JsonError(
				"usage: history_context <go_source|set_origin|reset_origin|mode_beam|mode_us|mode_cycles|mode_unhalted|mode_tape_samples|mode_tape_seconds>");
		}

		VDStringA state;
		bool applied = false;
		if (!ATUIDebuggerHistoryContextActionForTest(action.c_str(),
				state,
				applied)) {
			return JsonError("history context action failed");
		}

		std::string json = "{\"ok\":true,\"applied\":";
		json += applied ? "true" : "false";
		json += ",\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "history_select") {
		std::string which = NextToken(cmd);
		if (which != "first_insn" && which != "last_insn")
			return JsonError("usage: history_select <first_insn|last_insn>");

		VDStringA state;
		if (!ATUIDebuggerSelectHistoryInstructionForTest(
				which == "last_insn",
				state)) {
			return JsonError("history instruction selection failed");
		}

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "history_open_context") {
		VDStringA state;
		if (!ATUIDebuggerOpenHistoryContextMenuForTest(state))
			return JsonError("history context menu open failed");

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "history_hscroll") {
		std::string xText = NextToken(cmd);
		if (xText.empty())
			return JsonError("usage: history_hscroll <pixels>");

		VDStringA state;
		if (!ATUIDebuggerSetHistoryHorizontalScrollForTest(
				(float)atof(xText.c_str()),
				state)) {
			return JsonError("history horizontal scroll failed");
		}

		std::string json = "{\"ok\":true,\"state\":\"";
		json += JsonEscape(state.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "source_missing_file") {
		std::string symbolPath = NextToken(cmd);
		if (symbolPath.empty())
			return JsonError("usage: source_missing_file <symbol_path> [resolved_path]");

		VDStringW openedPathW;
		VDStringW aliasW;
		if (!ATUIDebuggerOpenMissingSourceForTest(
				symbolPath.c_str(),
				RestOfLine(cmd).c_str(),
				openedPathW,
				aliasW)) {
			return JsonError("source missing-file test failed");
		}

		std::string json = "{\"ok\":true,\"opened\":";
		json += openedPathW.empty() ? "false" : "true";
		json += ",\"path\":\"";
		json += JsonEscape(VDTextWToU8(openedPathW).c_str());
		json += "\",\"alias\":\"";
		json += JsonEscape(VDTextWToU8(aliasW).c_str());
		json += "\"}";
		return json;
	}

	if (verb == "source_open_file") {
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: source_open_file <utf8_path>");

		uint32 paneId = 0;
		int lineCount = 0;
		VDStringW openedPathW;
		if (!ATUIDebuggerOpenSourceForTest(path.c_str(), paneId, lineCount, openedPathW))
			return JsonError("source open-file test failed");

		std::string json = "{\"ok\":true,\"opened\":";
		json += paneId ? "true" : "false";
		json += ",\"pane_id\":";
		json += std::to_string(paneId);
		json += ",\"line_count\":";
		json += std::to_string(lineCount);
		json += ",\"path\":\"";
		json += JsonEscape(VDTextWToU8(openedPathW).c_str());
		json += "\"}";
		return json;
	}

	if (verb == "source_query_file") {
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: source_query_file <utf8_path>");

		uint32 paneId = 0;
		int lineCount = 0;
		int selectedLine = -1;
		VDStringW openedPathW;
		VDStringA firstLine;
		VDStringA lastLine;
		if (!ATUIDebuggerQuerySourceForTest(path.c_str(),
				paneId,
				lineCount,
				selectedLine,
				openedPathW,
				firstLine,
				lastLine)) {
			return JsonError("source query-file test failed");
		}

		std::string json = "{\"ok\":true,\"opened\":";
		json += paneId ? "true" : "false";
		json += ",\"pane_id\":";
		json += std::to_string(paneId);
		json += ",\"line_count\":";
		json += std::to_string(lineCount);
		json += ",\"selected_line\":";
		json += std::to_string(selectedLine);
		json += ",\"path\":\"";
		json += JsonEscape(VDTextWToU8(openedPathW).c_str());
		json += "\",\"first_line\":\"";
		json += JsonEscape(firstLine.c_str());
		json += "\",\"last_line\":\"";
		json += JsonEscape(lastLine.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "source_reload") {
		std::string lineStr = NextToken(cmd);
		std::string path = RestOfLine(cmd);
		if (lineStr.empty() || path.empty())
			return JsonError("usage: source_reload <selected_line|-1> <utf8_path>");

		char *end = nullptr;
		const long lineLong = strtol(lineStr.c_str(), &end, 10);
		if (end == lineStr.c_str() || *end || lineLong < -1)
			return JsonError("bad selected line: " + lineStr);

		uint32 paneId = 0;
		int beforeLineCount = 0;
		int afterLineCount = 0;
		int beforeSelectedLine = -1;
		int afterSelectedLine = -1;
		VDStringA beforeLastLine;
		VDStringA afterLastLine;
		if (!ATUIDebuggerReloadSourceForTest(path.c_str(),
				(int)lineLong,
				paneId,
				beforeLineCount,
				afterLineCount,
				beforeSelectedLine,
				afterSelectedLine,
				beforeLastLine,
				afterLastLine)) {
			return JsonError("source reload test failed");
		}

		std::string json = "{\"ok\":true,\"opened\":";
		json += paneId ? "true" : "false";
		json += ",\"pane_id\":";
		json += std::to_string(paneId);
		json += ",\"before_line_count\":";
		json += std::to_string(beforeLineCount);
		json += ",\"after_line_count\":";
		json += std::to_string(afterLineCount);
		json += ",\"before_selected_line\":";
		json += std::to_string(beforeSelectedLine);
		json += ",\"after_selected_line\":";
		json += std::to_string(afterSelectedLine);
		json += ",\"before_last_line\":\"";
		json += JsonEscape(beforeLastLine.c_str());
		json += "\",\"after_last_line\":\"";
		json += JsonEscape(afterLastLine.c_str());
		json += "\"}";
		return json;
	}

	if (verb == "source_query_mapping") {
		std::string addrStr = NextToken(cmd);
		std::string lineStr = NextToken(cmd);
		std::string path = RestOfLine(cmd);
		if (addrStr.empty() || lineStr.empty() || path.empty())
			return JsonError("usage: source_query_mapping <hex_addr> <line_index> <utf8_path>");

		char *end = nullptr;
		uint32 addr = (uint32)strtoul(addrStr.c_str(), &end, 16);
		if (end == addrStr.c_str() || *end)
			return JsonError("bad hex address: " + addrStr);

		const long lineLong = strtol(lineStr.c_str(), &end, 0);
		if (end == lineStr.c_str() || *end)
			return JsonError("bad line index: " + lineStr);

		int lineForAddress = -1;
		sint32 addressForLine = -1;
		if (!ATUIDebuggerQuerySourceMappingForTest(path.c_str(),
				addr,
				(int)lineLong,
				lineForAddress,
				addressForLine)) {
			return JsonError("source query-mapping test failed");
		}

		char addrBuf[32];
		if (addressForLine >= 0)
			snprintf(addrBuf, sizeof(addrBuf), "\"$%04X\"", (uint32)addressForLine & 0xFFFF);
		else
			snprintf(addrBuf, sizeof(addrBuf), "null");

		std::string json = "{\"ok\":true,\"line_for_address\":";
		json += std::to_string(lineForAddress);
		json += ",\"address_for_line\":";
		json += addrBuf;
		json += "}";
		return json;
	}

	if (verb == "source_query_step_range") {
		std::string pcStr = NextToken(cmd);
		std::string path = RestOfLine(cmd);
		if (pcStr.empty() || path.empty())
			return JsonError("usage: source_query_step_range <hex_pc> <utf8_path>");

		char *end = nullptr;
		uint32 pc = (uint32)strtoul(pcStr.c_str(), &end, 16);
		if (end == pcStr.c_str() || *end)
			return JsonError("bad hex pc: " + pcStr);

		bool hasRange = false;
		uint32 start = 0;
		uint32 length = 0;
		if (!ATUIDebuggerQuerySourceStepRangeForTest(path.c_str(),
				pc,
				hasRange,
				start,
				length)) {
			return JsonError("source query-step-range test failed");
		}

		std::string json = "{\"ok\":true,\"has_range\":";
		json += hasRange ? "true" : "false";
		json += ",\"start\":\"$";
		char buf[32];
		snprintf(buf, sizeof(buf), "%04X", start & 0xFFFF);
		json += buf;
		json += "\",\"length\":";
		json += std::to_string(length);
		json += "}";
		return json;
	}

		if (verb == "source_toggle_breakpoint") {
			std::string lineStr = NextToken(cmd);
			std::string path = RestOfLine(cmd);
		if (lineStr.empty() || path.empty())
			return JsonError("usage: source_toggle_breakpoint <line_index> <utf8_path>");

		char *end = nullptr;
		long lineLong = strtol(lineStr.c_str(), &end, 10);
		if (end == lineStr.c_str() || *end || lineLong < 0)
			return JsonError("bad line index: " + lineStr);

		int before = 0;
		int after = 0;
		sint32 address = -1;
		if (!ATUIDebuggerToggleSourceBreakpointForTest(path.c_str(),
				(int)lineLong,
				before,
				after,
				address)) {
			return JsonError("source toggle-breakpoint test failed");
		}

		char addrBuf[32];
		if (address >= 0)
			snprintf(addrBuf, sizeof(addrBuf), "\"$%04X\"", (uint32)address & 0xFFFF);
		else
			snprintf(addrBuf, sizeof(addrBuf), "null");

		std::string json = "{\"ok\":true,\"before\":";
		json += std::to_string(before);
		json += ",\"after\":";
		json += std::to_string(after);
		json += ",\"address\":";
		json += addrBuf;
			json += "}";
			return json;
		}

		if (verb == "source_command") {
			std::string command = NextToken(cmd);
			std::string pcToken = NextToken(cmd);
			std::string path = RestOfLine(cmd);
			if (command.empty() || pcToken.empty() || path.empty()) {
				return JsonError(
					"usage: source_command <run|step_into|step_over|step_out> <pc|-> <utf8_path>");
			}

			bool pcOverride = false;
			uint32 pcOverrideValue = 0;
			if (pcToken != "-") {
				char *end = nullptr;
				pcOverrideValue = (uint32)strtoul(pcToken.c_str(), &end, 0);
				if (end == pcToken.c_str() || *end)
					return JsonError("bad pc override: " + pcToken);
				pcOverride = true;
			}

			bool handled = false;
			uint32 pc = 0;
			bool hadRange = false;
			uint32 rangeStart = 0;
			uint32 rangeLength = 0;
			bool wasRunning = false;
			bool runningAfterCommand = false;
			bool runningAfterCleanup = false;
			if (!ATUIDebuggerExecuteSourceCommandForTest(path.c_str(),
					command.c_str(),
					pcOverride,
					pcOverrideValue,
					handled,
					pc,
					hadRange,
					rangeStart,
					rangeLength,
					wasRunning,
					runningAfterCommand,
					runningAfterCleanup)) {
				return JsonError("source command test failed");
			}

			char pcBuf[32];
			char rangeStartBuf[32];
			snprintf(pcBuf, sizeof(pcBuf), "$%04X", pc & 0xFFFF);
			snprintf(rangeStartBuf, sizeof(rangeStartBuf), "$%04X", rangeStart & 0xFFFF);

			std::string json = "{\"ok\":true,\"command\":\"";
			json += JsonEscape(command);
			json += "\",\"handled\":";
			json += handled ? "true" : "false";
			json += ",\"pc\":\"";
			json += pcBuf;
			json += "\",\"had_range\":";
			json += hadRange ? "true" : "false";
			json += ",\"range_start\":\"";
			json += rangeStartBuf;
			json += "\",\"range_length\":";
			json += std::to_string(rangeLength);
			json += ",\"was_running\":";
			json += wasRunning ? "true" : "false";
			json += ",\"running_after_command\":";
			json += runningAfterCommand ? "true" : "false";
			json += ",\"running_after_cleanup\":";
			json += runningAfterCleanup ? "true" : "false";
			json += "}";
			return json;
		}

		if (verb == "export_debugger_help") {
		std::string path = RestOfLine(cmd);

		VDStringW outPathW;
		if (!ATUIExportDebugHelpForTest(path.c_str(), outPathW))
			return JsonError("export debugger help failed");

		std::string json = "{\"ok\":true,\"exported\":";
		json += outPathW.empty() ? "false" : "true";
		json += ",\"path\":\"";
		json += JsonEscape(VDTextWToU8(outPathW).c_str());
		json += "\"}";
		return json;
	}

	// --- Dialog control ---
	if (verb == "open_dialog") {
		std::string name = NextToken(cmd);
		if (name == "DiskEditor") { ATUIRequestDiskEditor(); return JsonOk(); }
		if (name == "DiskExplorer") { ATUIRequestDiskExplorer(g_pWindow); return JsonOk(); }
		if (name == "CartridgeExplorer") { ATUIRequestCartridgeExplorer(g_pWindow); return JsonOk(); }
		if (name == "XEXExplorer") { ATUIRequestXEXExplorer(g_pWindow); return JsonOk(); }
		bool *field = FindDialogField(state, name);
		if (!field)
			return JsonError("unknown dialog: " + name);
		*field = true;
		return JsonOk();
	}

	if (verb == "close_dialog") {
		std::string name = NextToken(cmd);
		if (name == "DiskExplorer") { ATUICloseDiskExplorers(); return JsonOk(); }
		if (name == "CartridgeExplorer") { ATUICloseCartridgeExplorers(); return JsonOk(); }
		if (name == "XEXExplorer") { ATUICloseXEXExplorers(); return JsonOk(); }
		bool *field = FindDialogField(state, name);
		if (!field)
			return JsonError("unknown dialog: " + name);
		*field = false;
		return JsonOk();
	}

	if (verb == "system_config_category") {
		std::string categoryStr = NextToken(cmd);
		if (categoryStr.empty())
			return JsonError("usage: system_config_category <index>");

		state.showSystemConfig = true;
		state.systemConfigCategory = atoi(categoryStr.c_str());
		return JsonOk();
	}

	if (verb == "mobile_hamburger") {
		ATUISetMode(ATUIMode::Gaming);
		ATUIApplyModeStyle(1.0f);
		g_mobileState.gameLoaded = true;
		g_mobileState.currentScreen = ATMobileUIScreen::HamburgerMenu;
		return JsonOk();
	}

	// Switch to Gaming Mode and jump straight to one of its full-screen
	// screens.  mobile_hamburger above only reaches the hamburger menu,
	// which left the Game Browser — the screen with the tile grid, the
	// letter filter and the docked preview panel — unreachable from a
	// test.  `gameLoaded` is left false so Back on the browser behaves
	// as it does on a cold start rather than trying to resume a game
	// that was never booted.
	if (verb == "mobile_screen") {
		std::string name = NextToken(cmd);
		ATMobileUIScreen screen;
		if      (name == "browser")  screen = ATMobileUIScreen::GameBrowser;
		else if (name == "details")  screen = ATMobileUIScreen::GameDetails;
		else if (name == "settings") screen = ATMobileUIScreen::Settings;
		else if (name == "files")    screen = ATMobileUIScreen::FileBrowser;
		else if (name == "menu")     screen = ATMobileUIScreen::HamburgerMenu;
		else if (name == "about")    screen = ATMobileUIScreen::About;
		else if (name == "setup")    screen = ATMobileUIScreen::SetupWizard;
		else if (name == "none")     screen = ATMobileUIScreen::None;
		else
			return JsonError("usage: mobile_screen "
				"<browser|details|settings|files|menu|about|setup|none>");

		if (!ATUIIsGamingMode()) {
			ATUISetMode(ATUIMode::Gaming);
			ATUIApplyModeStyle(1.0f);
		}
		if (screen == ATMobileUIScreen::SetupWizard)
			state.showSetupWizard = true;
		g_mobileState.currentScreen = screen;
		return JsonOk();
	}

	// Resize the OS window.  Exists so a test can exercise what a device
	// rotation does — every layout decision that reads io.DisplaySize
	// (the Game Browser's preview dock, the touch control layout) has to
	// survive the screen changing shape underneath it while running, and
	// that cannot be checked by launching at a fixed size.
	if (verb == "set_window_size") {
		std::string wStr = NextToken(cmd);
		std::string hStr = NextToken(cmd);
		const int w = atoi(wStr.c_str());
		const int h = atoi(hStr.c_str());
		if (w < 160 || h < 160 || w > 8192 || h > 8192)
			return JsonError("usage: set_window_size <w> <h> (160..8192)");
		if (!g_pWindow)
			return JsonError("no window");
		// X11 WMs may maximize an initially screen-sized window. Size
		// requests then do nothing, and ordinary resizes are asynchronous.
		// Keep this barrier in automation only: subsequent clicks must use
		// the requested viewport rather than coordinates from mid-resize.
		if (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_FULLSCREEN) {
			if (!SDL_SetWindowFullscreen(g_pWindow, false)
				|| !SDL_SyncWindow(g_pWindow)) return JsonError(SDL_GetError());
		}
		if (SDL_GetWindowFlags(g_pWindow) & SDL_WINDOW_MAXIMIZED) {
			if (!SDL_RestoreWindow(g_pWindow)
				|| !SDL_SyncWindow(g_pWindow)) return JsonError(SDL_GetError());
		}
		if (!SDL_SetWindowSize(g_pWindow, w, h)
			|| !SDL_SyncWindow(g_pWindow)) return JsonError(SDL_GetError());
		return JsonOk();
	}

	if (verb == "mobile_exit_confirm") {
		const auto when = NextToken(cmd);
		if (when == "on_back") {
			g_testLibraryExitOnBack = true;
			return JsonOk();
		}
		if (!when.empty())
			return JsonError("usage: mobile_exit_confirm [on_back]");
		ATUISetMode(ATUIMode::Gaming);
		ATUIApplyModeStyle(1.0f);
		ATMobileUI_ShowExitEmulatorConfirm(sim, state, g_mobileState);
		return JsonOk();
	}

	if (verb == "list_dialogs") {
		std::string json = "{\"ok\":true,\"dialogs\":[";
		bool first = true;
		for (auto &m : kDialogMap) {
			if (!first) json += ',';
			json += "\"";
			json += m.name;
			json += "\"";
			first = false;
		}
		json += "]}";
		return json;
	}

	// Physical-event regression helpers exercise SDL routing, not just ImGui
	// navigation or direct emulated joystick injection.
	if (verb == "pointer_overlay") {
		const auto action = NextToken(cmd);
		auto *im = sim.GetInputManager();
		if (!im) return JsonError("no input manager");
		if (action == "setup") {
			for (uint32 i = 0; i < im->GetInputMapCount(); ++i) {
				vdrefptr<ATInputMap> map;
				if (im->GetInputMapByIndex(i, ~map)) im->ActivateInputMap(map, false);
			}
			const auto preset = RestOfLine(cmd);
			vdrefptr<ATInputMap> map;
			if (preset.empty()) {
				map = new ATInputMap;
				map->SetName(L"Pointer overlay regression tablet");
				const uint32 controller = map->AddController(kATInputControllerType_PowerPad, 0);
				map->AddMapping(kATInputCode_MousePadX, controller, kATInputTrigger_Axis0);
				map->AddMapping(kATInputCode_MousePadY, controller, kATInputTrigger_Axis0 + 1);
				map->AddMapping(kATInputCode_MouseLMB, controller, kATInputTrigger_Button0);
				map->AddMapping(kATInputCode_MouseMMB, controller, kATInputTrigger_Button0);
			} else {
				for (uint32 i = 0; i < im->GetPresetInputMapCount(); ++i) {
					vdrefptr<ATInputMap> candidate;
					if (im->GetPresetInputMapByIndex(i, ~candidate)
						&& preset == VDTextWToU8(candidate->GetName(), -1).c_str()) {
						map = candidate;
						break;
					}
				}
				if (!map) return JsonError("unknown pointer preset");
			}
			im->AddInputMap(map);
			im->ActivateInputMap(map, true);
			im->SetMousePadPos(0, 0);
			ATUISetDrawPadBoundsEnabled(false);
			ATUISetDrawPadPointersEnabled(false);
		} else if (action == "bounds" || action == "pointers") {
			const auto value = NextToken(cmd);
			if (value != "0" && value != "1") return JsonError("expected 0 or 1");
			if (action == "bounds") ATUISetDrawPadBoundsEnabled(value == "1");
			else ATUISetDrawPadPointersEnabled(value == "1");
		} else if (action != "query")
			return JsonError("usage: pointer_overlay <setup|bounds 0/1|pointers 0/1|query>");
		vdfastvector<ATInputPointerInfo> pointers;
		im->GetPointers(pointers);
		float x = 0, y = 0, w = 0, h = 0;
		ATInputSDL3_GetDisplayRect(x, y, w, h);
		const vdrect32 scan = sim.GetGTIA().GetFrameScanArea();
		return "{\"ok\":true,\"pointers\":" + std::to_string(pointers.size())
			+ ",\"captured\":" + (ATUIIsMouseCaptured() ? "true" : "false")
			+ ",\"autoCapture\":" + (ATUIGetMouseAutoCapture() ? "true" : "false")
			+ ",\"pressed\":" + (!pointers.empty() && pointers[0].mbPressed ? "true" : "false")
			+ ",\"position\":[" + std::to_string(pointers.empty() ? 0 : pointers[0].mPos.x)
			+ "," + std::to_string(pointers.empty() ? 0 : pointers[0].mPos.y) + "]"
			+ ",\"scan\":[" + std::to_string(scan.left) + "," + std::to_string(scan.top)
			+ "," + std::to_string(scan.width()) + "," + std::to_string(scan.height()) + "]"
			+ ",\"nonBeam\":" + (im->HasNonBeamPointer() ? "true" : "false")
			+ ",\"cursorVisible\":" + (SDL_CursorVisible() ? "true" : "false")
			+ ",\"mouseGrab\":" + ((g_pWindow && SDL_GetWindowMouseGrab(g_pWindow)) ? "true" : "false")
			+ ",\"displayRect\":[" + std::to_string(x) + "," + std::to_string(y)
			+ "," + std::to_string(w) + "," + std::to_string(h) + "]}";
	}
	if (verb == "hold_keys") {
		ATUIToggleHoldKeys();
		return JsonOk();
	}
	if (verb == "history_enabled") {
		const auto value = NextToken(cmd);
		if (value != "0" && value != "1") return JsonError("usage: history_enabled <0|1>");
		sim.GetCPU().SetHistoryEnabled(value == "1");
		ATSyncCPUHistoryState();
		return JsonOk();
	}
	if (verb == "accessibility") {
		const auto value = NextToken(cmd);
		if (value == "enabled" || value == "disabled") {
			extern ATOptions g_ATOptions;
			ATOptions previous(g_ATOptions);
			g_ATOptions.mbAccEnabled = value == "enabled";
			g_ATOptions.mbDirty = true;
			ATOptionsRunUpdateCallbacks(&previous);
			ATOptionsSave();
		} else if (value != "status") return JsonError("usage: accessibility <enabled|disabled|status>");
		const auto snapshot = ATSDLAccessibilityGetSnapshot();
		const auto status = ATSDLAccessibilityGetStatus();
		const char *provider = "disabled";
		switch (status.state) {
		case ATSDLAccessibilityState::Connecting: provider = "connecting"; break;
		case ATSDLAccessibilityState::Active: provider = "active"; break;
		case ATSDLAccessibilityState::Unavailable: provider = "unavailable"; break;
		case ATSDLAccessibilityState::Disabled: break;
		}
		return std::string("{\"ok\":true,\"text\":\"") + JsonEscape(snapshot
			? VDTextWToU8(snapshot->text.c_str(), -1).c_str() : "")
			+ "\",\"focused\":" + (snapshot && snapshot->focused ? "true" : "false")
			+ ",\"providerState\":\"" + provider + "\",\"providerMessage\":\""
			+ JsonEscape(status.message) + "\"}";
	}
	if (verb == "screen_effects") {
		const auto mode = NextToken(cmd);
		if (mode != "none" && mode != "basic") return JsonError("usage: screen_effects <none|basic>");
		state.screenEffectsMode = mode == "none" ? ATUIState::kSFXMode_None : ATUIState::kSFXMode_Basic;
		return JsonOk();
	}
	if (verb == "custom_effect") {
		const auto path = RestOfLine(cmd);
		if (path == "reload") g_ATUIManager.SetCustomEffectPath(g_ATUIManager.GetCustomEffectPath(), true);
		else if (path == "clear") g_ATUIManager.SetCustomEffectPath(L"", false);
		else if (!path.empty()) g_ATUIManager.SetCustomEffectPath(VDTextU8ToW(path.c_str(), -1).c_str(), false);
		return "{\"ok\":true,\"error\":\"" + JsonEscape(ATDisplayCustomEffectGetError())
			+ "\",\"active\":\"" + JsonEscape(VDTextWToU8(ATDisplayCustomEffectGetActivePath().c_str(), -1).c_str()) + "\"}";
	}
	if (verb == "app_lifecycle") {
		const auto direction = NextToken(cmd);
		if (direction != "background" && direction != "foreground")
			return JsonError("usage: app_lifecycle <background|foreground>");
		SDL_Event events[2] {};
		events[0].type = direction == "background"
			? SDL_EVENT_WILL_ENTER_BACKGROUND : SDL_EVENT_WILL_ENTER_FOREGROUND;
		events[1].type = direction == "background"
			? SDL_EVENT_DID_ENTER_BACKGROUND : SDL_EVENT_DID_ENTER_FOREGROUND;
		// Inject the pair directly, without passing through Android's
		// watcher that queues real lifecycle events.
		return SDL_PeepEvents(events, 2, SDL_ADDEVENT, 0, 0) == 2
			? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "suspend_state") {
		const auto action = NextToken(cmd);
		if (action == "save") {
			std::string error;
			if (!ATMobileUI_SaveSuspendState(sim, g_mobileState, &error))
				return JsonError(error.c_str());
		} else if (action == "clear") {
			if (!ATMobileUI_ClearSuspendState())
				return JsonError("Could not clear startup recovery");
		} else if (action == "restore") {
			const bool restored = ATMobileUI_RestoreSuspendState(sim, g_mobileState);
			return std::string("{\"ok\":true,\"restored\":")
				+ (restored ? "true}" : "false}");
		} else if (action == "continue") {
			const auto path = RestOfLine(cmd);
			ATUIPushDeferred(kATDeferred_ContinueGame, path.c_str());
		} else if (action == "path" || action == "manual_path") {
			const auto path = action == "path" ? ATMobileUI_GetSuspendStatePath()
				: QuickSaveStatePath();
			return "{\"ok\":true,\"path\":\"" + JsonEscape(
				VDTextWToU8(path).c_str()) + "\"}";
		} else return JsonError("usage: suspend_state <save|restore|continue path|clear|path|manual_path>");
		return JsonOk();
	}
	if (verb == "physical_focus") {
		const std::string direction = NextToken(cmd);
		if (direction != "lost" && direction != "gained")
			return JsonError("usage: physical_focus <lost|gained>");
		SDL_Event event {};
		event.type = direction == "lost"
			? SDL_EVENT_WINDOW_FOCUS_LOST : SDL_EVENT_WINDOW_FOCUS_GAINED;
		event.window.windowID = g_pWindow ? SDL_GetWindowID(g_pWindow) : 0;
		g_hasFocusOverride = true; g_focusOverride = direction == "gained";
		return SDL_PushEvent(&event) ? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "physical_key") {
		const std::string direction = NextToken(cmd);
		const std::string name = RestOfLine(cmd);
		const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
		if ((direction != "down" && direction != "up") || sc == SDL_SCANCODE_UNKNOWN)
			return JsonError("usage: physical_key <down|up> <SDL scancode name>");
		const bool down = direction == "down";
		SDL_Keymod bit = SDL_KMOD_NONE;
		if (sc == SDL_SCANCODE_LSHIFT) bit = SDL_KMOD_LSHIFT;
		if (sc == SDL_SCANCODE_RSHIFT) bit = SDL_KMOD_RSHIFT;
		if (sc == SDL_SCANCODE_LCTRL) bit = SDL_KMOD_LCTRL;
		if (sc == SDL_SCANCODE_RCTRL) bit = SDL_KMOD_RCTRL;
		g_physicalTestMods = down ? (SDL_Keymod)(g_physicalTestMods | bit)
			: (SDL_Keymod)(g_physicalTestMods & ~bit);
		SDL_Event event {};
		event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
		event.key.windowID = g_pWindow ? SDL_GetWindowID(g_pWindow) : 0;
		event.key.scancode = sc;
		event.key.key = SDL_GetKeyFromScancode(sc, g_physicalTestMods, false);
		event.key.mod = g_physicalTestMods;
		event.key.down = down;
		return SDL_PushEvent(&event) ? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "physical_mouse") {
		const auto action = NextToken(cmd);
		const auto x = NextToken(cmd), y = NextToken(cmd);
		if (x.empty() || y.empty() || !g_pWindow)
			return JsonError("usage: physical_mouse <move|down|up> <x> <y> [button|dx dy]");
		SDL_Event event {};
		if (action == "move") {
			event.type = SDL_EVENT_MOUSE_MOTION;
			event.motion.windowID = SDL_GetWindowID(g_pWindow);
			event.motion.x = std::strtof(x.c_str(), nullptr);
			event.motion.y = std::strtof(y.c_str(), nullptr);
			event.motion.xrel = std::strtof(NextToken(cmd).c_str(), nullptr);
			event.motion.yrel = std::strtof(NextToken(cmd).c_str(), nullptr);
		} else if (action == "down" || action == "up") {
			event.type = action == "down" ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
			event.button.windowID = SDL_GetWindowID(g_pWindow);
			event.button.x = std::strtof(x.c_str(), nullptr);
			event.button.y = std::strtof(y.c_str(), nullptr);
			event.button.button = (Uint8)atoi(NextToken(cmd).c_str());
			event.button.down = action == "down";
		} else return JsonError("invalid physical_mouse action");
		return SDL_PushEvent(&event) ? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "physical_touch") {
		const std::string action = NextToken(cmd);
		const std::string finger = NextToken(cmd);
		const std::string x = NextToken(cmd);
		const std::string y = NextToken(cmd);
		const std::string mode = NextToken(cmd);
		SDL_Event event {};
		if (action == "down") event.type = SDL_EVENT_FINGER_DOWN;
		else if (action == "move") event.type = SDL_EVENT_FINGER_MOTION;
		else if (action == "up") event.type = SDL_EVENT_FINGER_UP;
		else if (action == "cancel") event.type = SDL_EVENT_FINGER_CANCELED;
		if (!event.type || finger.empty() || x.empty() || y.empty()
			|| (!mode.empty() && mode != "ui"))
			return JsonError("usage: physical_touch <down|move|up|cancel> <finger> <x> <y> [ui]");

		int w = 0, h = 0;
		if (mode == "ui" && !SDL_GetWindowSize(g_pWindow, &w, &h))
			return JsonError(SDL_GetError());

		event.tfinger.touchID = 1;
		event.tfinger.fingerID = strtoull(finger.c_str(), nullptr, 10);
		event.tfinger.x = strtof(x.c_str(), nullptr);
		event.tfinger.y = strtof(y.c_str(), nullptr);
		event.tfinger.windowID = g_pWindow ? SDL_GetWindowID(g_pWindow) : 0;
		if (!SDL_PushEvent(&event))
			return JsonError(SDL_GetError());
		if (mode.empty())
			return JsonOk();

		// A pushed finger event skips SDL's platform touch-to-mouse
		// synthesis. Mirror the primary finger for ImGui UI tests.
		const float px = event.tfinger.x * w;
		const float py = event.tfinger.y * h;
		const SDL_WindowID windowID = event.tfinger.windowID;
		SDL_Event motion {};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.windowID = windowID;
		motion.motion.which = SDL_TOUCH_MOUSEID;
		motion.motion.x = px;
		motion.motion.y = py;
		if (!SDL_PushEvent(&motion))
			return JsonError(SDL_GetError());
		if (action == "move")
			return JsonOk();

		SDL_Event button {};
		button.type = action == "down" ? SDL_EVENT_MOUSE_BUTTON_DOWN
			: SDL_EVENT_MOUSE_BUTTON_UP;
		button.button.windowID = windowID;
		button.button.which = SDL_TOUCH_MOUSEID;
		button.button.button = SDL_BUTTON_LEFT;
		button.button.down = action == "down";
		button.button.clicks = 1;
		button.button.x = px;
		button.button.y = py;
		return SDL_PushEvent(&button) ? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "virtual_controller") {
		const std::string action = NextToken(cmd);
		if (action == "attach") {
			const bool gamepad = NextToken(cmd) == "gamepad";
			SDL_VirtualJoystickDesc desc;
			SDL_INIT_INTERFACE(&desc);
			desc.type = gamepad ? SDL_JOYSTICK_TYPE_GAMEPAD : SDL_JOYSTICK_TYPE_UNKNOWN;
			desc.naxes = gamepad ? SDL_GAMEPAD_AXIS_COUNT : 4;
			desc.nbuttons = gamepad ? SDL_GAMEPAD_BUTTON_COUNT : 11;
			desc.nhats = gamepad ? 0 : 1;
			desc.name = gamepad ? "Guided test gamepad" : "Guided test joystick";
			desc.axis_mask = (1u << desc.naxes) - 1;
			desc.button_mask = (1u << desc.nbuttons) - 1;
			const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
			if (!id) return JsonError(SDL_GetError());
			SDL_Joystick *joystick = SDL_OpenJoystick(id);
			if (!joystick) {
				SDL_DetachVirtualJoystick(id);
				return JsonError(SDL_GetError());
			}
			if (gamepad) {
				SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
				SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
			}
			g_virtualTestControllers.push_back(joystick);
			return "{\"ok\":true,\"index\":"
				+ std::to_string(g_virtualTestControllers.size() - 1) + "}";
		}
		const int device = atoi(NextToken(cmd).c_str());
		if (device < 0 || device >= (int)g_virtualTestControllers.size()
			|| !g_virtualTestControllers[device])
			return JsonError("virtual controller not found");
		SDL_Joystick *joystick = g_virtualTestControllers[device];
		if (action == "detach") {
			const SDL_JoystickID id = SDL_GetJoystickID(joystick);
			SDL_CloseJoystick(joystick);
			g_virtualTestControllers[device] = nullptr;
			return SDL_DetachVirtualJoystick(id) ? JsonOk() : JsonError(SDL_GetError());
		}
		const int index = atoi(NextToken(cmd).c_str());
		const int value = atoi(NextToken(cmd).c_str());
		bool ok = false;
		if (action == "axis") ok = SDL_SetJoystickVirtualAxis(joystick, index, (Sint16)value);
		if (action == "button") ok = SDL_SetJoystickVirtualButton(joystick, index, value != 0);
		if (action == "hat") ok = SDL_SetJoystickVirtualHat(joystick, index, (Uint8)value);
		return ok ? JsonOk() : JsonError(SDL_GetError());
	}
	if (verb == "input_map_add_binding") {
		const uint32 mapIndex = (uint32)atoi(NextToken(cmd).c_str());
		const uint32 controller = (uint32)atoi(NextToken(cmd).c_str());
		const uint32 source = (uint32)strtoul(NextToken(cmd).c_str(), nullptr, 0);
		const uint32 target = (uint32)strtoul(NextToken(cmd).c_str(), nullptr, 0);
		ATInputManager *im = sim.GetInputManager();
		vdrefptr<ATInputMap> map;
		if (!im || !im->GetInputMapByIndex(mapIndex, ~map)
			|| controller >= map->GetControllerCount())
			return JsonError("input map or controller not found");
		const bool enabled = im->IsInputMapEnabled(map);
		im->ActivateInputMap(map, false);
		map->AddMapping(source, controller, target);
		im->ActivateInputMap(map, enabled);
		return JsonOk();
	}
	if (verb == "input_maps") {
		ATInputManager *im = sim.GetInputManager();
		std::string json = std::string("{\"ok\":true,\"capturing\":")
			+ (ATInputCapture::IsActive() ? "true" : "false") + ",\"maps\":[";
		for (uint32 i = 0; im && i < im->GetInputMapCount(); ++i) {
			vdrefptr<ATInputMap> map;
			if (!im->GetInputMapByIndex(i, ~map)) continue;
			if (i) json += ',';
			json += "{\"name\":\"" + JsonEscape(VDTextWToU8(map->GetName(), -1).c_str())
				+ "\",\"enabled\":" + (im->IsInputMapEnabled(map) ? "true" : "false")
				+ ",\"unit\":" + std::to_string(map->GetSpecificInputUnit()) + ",\"bindings\":[";
			for (uint32 m = 0; m < map->GetMappingCount(); ++m) {
				const auto& binding = map->GetMapping(m);
				const auto& controller = map->GetController(binding.mControllerId);
				if (m) json += ',';
				json += "{\"input\":" + std::to_string(binding.mInputCode)
					+ ",\"target\":" + std::to_string(binding.mCode)
					+ ",\"port\":" + std::to_string(controller.mIndex) + "}";
			}
			json += "]}";
		}
		return json + "]}";
	}

	// --- Interactions ---
	if (verb == "send_text") {
		std::string text = RestOfLine(cmd);
		g_syntheticTextEvents.push_back(text);

		SDL_Event ev {};
		ev.type = SDL_EVENT_TEXT_INPUT;
		ev.text.windowID = g_pWindow ? SDL_GetWindowID(g_pWindow) : 0;
		ev.text.text = g_syntheticTextEvents.back().c_str();
		SDL_PushEvent(&ev);
		return JsonOk();
	}

	// click/right_click are fire-and-forget: the action is queued and executes over the
	// next 3 rendered frames (move → press → release).  Use wait_frames
	// after click if you need to wait for the UI to settle before querying.
	if (verb == "click" || verb == "right_click"
		|| verb == "click_label" || verb == "right_click_label") {
		const bool restLabel = (verb == "click_label" || verb == "right_click_label");
		std::string windowFilter = NextToken(cmd);
		std::string label = restLabel ? RestOfLine(cmd) : NextToken(cmd);
		if (label.empty())
			return JsonError(std::string("usage: ") + verb + " <window> <label>");

		const TestItem *item = FindItem(windowFilter, label);
		if (!item)
			return JsonError("item not found: " + label + " in " + windowFilter);

		PendingAction action;
		action.type = PendingActionType::Click;
		action.mouseButton = (verb == "right_click" || verb == "right_click_label") ? 1 : 0;
		action.targetWindow = windowFilter;
		action.targetLabel = label;
		action.targetId = item->id;
		action.clickPos = ImVec2(
			(item->rect.Min.x + item->rect.Max.x) * 0.5f,
			(item->rect.Min.y + item->rect.Max.y) * 0.5f
		);
		action.posResolved = true;
		action.clickPhase = 0;
		g_pendingActions.push_back(action);
		return JsonOk();
	}

	// Click at an absolute position.  Needed for widgets the test engine
	// records without a label — tab items are the notable case, since
	// ImGui never calls ItemInfo for them, so `click <window> <label>`
	// can never find a tab.
	if (verb == "click_at" || verb == "right_click_at") {
		std::string xStr = NextToken(cmd);
		std::string yStr = NextToken(cmd);
		if (xStr.empty() || yStr.empty())
			return JsonError(std::string("usage: ") + verb + " <x> <y>");

		PendingAction action;
		action.type = PendingActionType::Click;
		action.mouseButton = (verb == "right_click_at") ? 1 : 0;
		action.clickPos = ImVec2((float)atof(xStr.c_str()),
			(float)atof(yStr.c_str()));
		action.posResolved = true;
		action.clickPhase = 0;
		g_pendingActions.push_back(action);
		return JsonOk();
	}

	if (verb == "key") {
		std::string keyName = NextToken(cmd);
		PendingAction action;
		action.type = PendingActionType::KeyPress;
		if (!ParseTestKeyChord(keyName, action))
			return JsonError("usage: key <delete|escape|enter|tab|f2|f9|pageup|pagedown|home|end|up|down|left|right|ctrl+f>");

		action.clickPhase = 0;
		g_pendingActions.push_back(action);
		return JsonOk();
	}

	if (verb == "mouse_move") {
		std::string xStr = NextToken(cmd);
		std::string yStr = NextToken(cmd);
		if (xStr.empty() || yStr.empty())
			return JsonError("usage: mouse_move <x> <y>");

		PendingAction action;
		action.type = PendingActionType::MouseMove;
		action.clickPos = ImVec2((float)atof(xStr.c_str()), (float)atof(yStr.c_str()));
		g_pendingActions.push_back(action);
		return JsonOk();
	}

	if (verb == "wait_frames") {
		std::string countStr = NextToken(cmd);
		int count = countStr.empty() ? 1 : std::max(1, atoi(countStr.c_str()));

		PendingAction action;
		action.type = PendingActionType::WaitFrames;
		action.framesRemaining = count;
		g_pendingActions.push_back(action);

		// Block processing of further commands until wait completes.
		// This ensures response ordering is preserved.
		g_commandsBlocked = true;
		return {};  // response sent when frames elapse
	}

	if (verb == "query_fonts") {
		ImFont *font = ATUIGetFontUI();
		if (!font || font->Sources.empty()) return JsonError("font not loaded");
		const ImVec2 size = font->CalcTextSizeA(font->LegacySize, FLT_MAX, 0,
			"The quick brown fox jumps over the lazy dog. 0123456789");
		return "{\"ok\":true,\"loader\":\""
			+ JsonEscape(ImGui::GetIO().Fonts->FontLoaderName)
			+ "\",\"uiFaceIndex\":" + std::to_string(font->Sources[0]->FontNo)
			+ ",\"sampleWidth\":" + std::to_string(size.x) + "}";
	}

	if (verb == "native_search_menu") {
		const auto native = ATMacMenuBarGetSearchState();
		return std::string("{\"ok\":true,\"present\":")
			+ (native.present ? "true" : "false")
			+ ",\"key\":" + std::to_string(native.key)
			+ ",\"control\":" + (native.control ? "true" : "false")
			+ ",\"shift\":" + (native.shift ? "true" : "false")
			+ ",\"option\":" + (native.option ? "true" : "false") + "}";
	}

	if (verb == "native_search_activate") {
		return ATMacMenuBarInvokeSearch() ? JsonOk() : JsonError("native Search unavailable");
	}

	if (verb == "ui_screenshot") {
		const std::string path = RestOfLine(cmd);
		if (path.empty()) return JsonError("usage: ui_screenshot <path>");
		SDL_Surface *surface = ATUIReadFramebuffer();
		if (!surface) return JsonError("framebuffer is unavailable");
		const bool saved = SDL_SavePNG(surface, path.c_str());
		SDL_DestroySurface(surface);
		return saved ? JsonOk() : JsonError(SDL_GetError());
	}

	// --- Screenshot ---
	if (verb == "screenshot") {
		std::string path = NextToken(cmd);
		if (path.empty())
			return JsonError("usage: screenshot <path>");

		try {
			VDPixmapBuffer frame;
			if (!ATUICaptureEmulatorFrame(sim, ATUIFrameCaptureMode::Display, frame))
				return JsonError("no emulator frame is available");

			const VDStringW pathW = VDTextU8ToW(path.c_str(), -1);
			ATSaveFrame(frame, pathW.c_str());
		} catch (const MyError& e) {
			return JsonError(e.c_str());
		}

		return "{\"ok\":true,\"path\":\"" + JsonEscape(path) + "\"}";
	}

	// --- Memory inspection (read-only, side-effect-free) ---
	// Reads bytes via ATSimulator::DebugReadByte so I/O reads do not
	// trigger side effects (collision-clear, IRQ ack, etc).  Useful for
	// dynamic analysis of disassembled software: dump zero-page,
	// inspect object arrays, verify hypotheses about register usage.
	//
	// Format:  mem_read <hex_addr> [<count>]
	// Default count = 1.  Max count = 4096 (one response packet).
	// Response: {"ok":true,"addr":"$xxxx","bytes":[h0,h1,...]}
	if (verb == "mem_read") {
		std::string addrStr  = NextToken(cmd);
		std::string countStr = NextToken(cmd);
		if (addrStr.empty())
			return JsonError("usage: mem_read <hex_addr> [<count>]");

		// Reject unparseable input loudly.  A debugging verb that
		// silently falls back to reading $0000 on a typo would hand the
		// caller wrong-but-plausible data — worse than any error.
		char *end = nullptr;
		uint32 addr = (uint32)strtoul(addrStr.c_str(), &end, 16);
		if (end == addrStr.c_str() || *end)
			return JsonError("bad hex address: " + addrStr);

		uint32 count = 1;
		if (!countStr.empty()) {
			count = (uint32)strtoul(countStr.c_str(), &end, 0);
			if (end == countStr.c_str() || *end)
				return JsonError("bad count: " + countStr);
		}
		if (count == 0) count = 1;
		if (count > 4096) count = 4096;
		std::string body = "{\"ok\":true,\"addr\":\"$";
		char buf[32];
		snprintf(buf, sizeof(buf), "%04X", addr & 0xFFFF);
		body += buf;
		body += "\",\"bytes\":[";
		for (uint32 i = 0; i < count; ++i) {
			uint8 b = sim.DebugReadByte((uint16)((addr + i) & 0xFFFF));
			snprintf(buf, sizeof(buf), "%s%u", i ? "," : "", (unsigned)b);
			body += buf;
		}
		body += "]}";
		return body;
	}

	// --- Controller input ---
	//
	// Format:  input joy <unit> <action>
	//          input console <button> [up]
	//
	// joy actions:   left | right | up | down | fire | release_all
	// console btns:  start | select | option
	//                ("up" suffix releases the switch; default = press)
	//
	// <unit> is the input-map controller unit (0 = first/default
	// controller); which console port it drives is decided by the
	// active input map, exactly as for a physical game controller.
	//
	// Joystick state is sticky — a press is held until release_all.
	// Directions on one axis are exclusive: pressing left releases
	// right and vice versa (same for up/down), because a physical
	// stick cannot hold both and ATInputManager does no such
	// exclusion itself.  The caller (test script) owns press/release
	// scheduling so frame timing stays deterministic.
	if (verb == "input") {
		std::string sub = NextToken(cmd);

		if (sub == "joy") {
			std::string unitStr = NextToken(cmd);
			std::string action  = NextToken(cmd);
			if (unitStr.empty() || action.empty())
				return JsonError("usage: input joy <unit> <action>");
			int unit = atoi(unitStr.c_str());
			if (unit < 0 || unit > 3)
				return JsonError("unit must be 0..3");
			ATInputManager *im = sim.GetInputManager();
			if (!im)
				return JsonError("no input manager");

			if (action == "release_all") {
				im->OnButtonUp(unit, kATInputCode_JoyStick1Left);
				im->OnButtonUp(unit, kATInputCode_JoyStick1Right);
				im->OnButtonUp(unit, kATInputCode_JoyStick1Up);
				im->OnButtonUp(unit, kATInputCode_JoyStick1Down);
				im->OnButtonUp(unit, kATInputCode_JoyButton0);
				return JsonOk();
			}

			int code = -1;
			int opposite = -1;
			if (action == "left") {
				code = kATInputCode_JoyStick1Left;
				opposite = kATInputCode_JoyStick1Right;
			} else if (action == "right") {
				code = kATInputCode_JoyStick1Right;
				opposite = kATInputCode_JoyStick1Left;
			} else if (action == "up") {
				code = kATInputCode_JoyStick1Up;
				opposite = kATInputCode_JoyStick1Down;
			} else if (action == "down") {
				code = kATInputCode_JoyStick1Down;
				opposite = kATInputCode_JoyStick1Up;
			} else if (action == "fire") {
				code = kATInputCode_JoyButton0;
			} else
				return JsonError("unknown joy action: " + action);

			// Enforce per-axis exclusivity (see header comment): a
			// physical stick cannot hold left+right or up+down, and
			// some games misbehave on the impossible state.
			if (opposite >= 0)
				im->OnButtonUp(unit, opposite);
			im->OnButtonDown(unit, code);
			return JsonOk();
		}

		if (sub == "console") {
			std::string button = NextToken(cmd);
			std::string state  = NextToken(cmd);   // optional "up"
			if (button.empty())
				return JsonError("usage: input console <start|select|option> [up]");

			uint8 bit = 0;
			if      (button == "start")  bit = 0x01;
			else if (button == "select") bit = 0x02;
			else if (button == "option") bit = 0x04;
			else
				return JsonError("unknown console button: " + button);

			ATGTIAEmulator &gtia = sim.GetGTIA();
			ATNetplayInput::RouteConsoleSwitch(&gtia, bit, state != "up");
			return JsonOk();
		}

		return JsonError(
			"usage: input joy <unit> <left|right|up|down|fire|release_all>"
			" | input console <start|select|option> [up]"
		);
	}

	// --- Speed control ---
	//
	// Format:  set_speed <turbo|warp|normal|real|percent>
	//          get_speed
	//
	// `turbo` / `warp` enable the sticky turbo mode (== Tab key in
	// the GUI) so the simulator runs as fast as the host CPU allows.
	// `normal` / `real` clear it so the simulator runs at its native
	// ~60 Hz NTSC (or 50 Hz PAL) rate.
	//
	// Test-mode defaults to whatever the user's settings.ini specified
	// (typically normal speed); use this verb at the start of a
	// capture session if you need to override.
	//
	// Interaction with wait_frames: wait_frames counts RENDERED frames
	// (decremented in ATTestModePostRender), and the turbo frame-skip
	// renders only 1 of every engine.turbo_fps_divisor (default 16)
	// emulated frames — so `wait_frames N` under turbo spans roughly
	// N*divisor emulated frames.  Scripts that count emulated frames
	// should stay at normal speed or divide accordingly.
	if (verb == "set_speed") {
		std::string mode = NextToken(cmd);
		if (mode.empty())
			return JsonError("usage: set_speed <turbo|warp|normal|real|percent>");
		if (mode == "turbo" || mode == "warp") {
			ATUISetTurbo(true);
			return JsonOk();
		}
		if (mode == "normal" || mode == "real") {
			ATUISetTurbo(false);
			ATUISetSlowMotion(false);
			ATUISetSpeedModifier(0.0f);
			return JsonOk();
		}
		char *end = nullptr;
		const float percent = strtof(mode.c_str(), &end);
		if (end != mode.c_str() && !*end && std::isfinite(percent)
			&& percent >= 1.0f && percent <= 800.0f) {
			ATUISetTurbo(false);
			ATUISetSlowMotion(false);
			ATUISetSpeedModifier(percent / 100.0f - 1.0f);
			return JsonOk();
		}
		return JsonError("unknown speed mode or percentage outside 1..800: " + mode);
	}

	if (verb == "get_speed") {
		std::string body = "{\"ok\":true,\"turbo\":";
		body += ATUIGetTurbo() ? "true" : "false";
		body += ",\"percent\":" + std::to_string((ATUIGetSpeedModifier() + 1.0f)
			* (ATUIGetSlowMotion() ? 50.0f : 100.0f));
		body += "}";
		return body;
	}

	// --- Emulation control ---
	if (verb == "cold_reset") {
		sim.ColdReset();
		sim.Resume();
		return JsonOk();
	}

	if (verb == "warm_reset") {
		sim.WarmReset();
		sim.Resume();
		return JsonOk();
	}

	if (verb == "pause") {
		sim.Pause();
		return JsonOk();
	}

	if (verb == "resume") {
		sim.Resume();
		return JsonOk();
	}

	if (verb == "quit") {
		state.exitConfirmed = true;
		SDL_Event q {};
		q.type = SDL_EVENT_QUIT;
		SDL_PushEvent(&q);
		return JsonOk();
	}

	if (verb == "run_command") {
		std::string command = RestOfLine(cmd);
		if (command.empty())
			return JsonError("usage: run_command <command>");

		ATUIExecuteCommandStringAndShowErrors(command.c_str(), nullptr);
		return JsonOk();
	}

	if (verb == "debugger_console") {
		std::string command = RestOfLine(cmd);
		if (command.empty())
			return JsonError("usage: debugger_console <command>");

		try {
			ATConsoleExecuteCommand(command.c_str(), false);
		} catch (const MyError& e) {
			return JsonError(e.c_str());
		}
		return JsonOk();
	}


#if defined(IMGUI_ENABLE_TEST_ENGINE) && !defined(__EMSCRIPTEN__)
	if (verb == "file_dialog_worker") {
		struct WorkerResult {
			int count = 0, filter = -1;
			bool mainThread = false, paused = false, shouldThrow = false;
			std::vector<std::string> paths;
		};
		static WorkerResult result;
		const auto action = NextToken(cmd);
		if (action != "status") {
			if (action != "success" && action != "cancel" && action != "throw"
				&& action != "late" && action != "error")
				return JsonError("usage: file_dialog_worker <success|cancel|throw|late|error|status> [notify]");
			result = WorkerResult();
			result.shouldThrow = action == "throw";
			auto callback = [](void *userdata, const char *const *paths, int filter) {
				auto& result = *static_cast<WorkerResult *>(userdata);
				++result.count;
				result.mainThread = SDL_IsMainThread();
				result.paused = ATUIIsFileDialogPaused();
				result.filter = filter;
				for (const char *const *path = paths; path && *path; ++path)
					result.paths.emplace_back(*path);
				if (result.shouldThrow) throw MyError("Synthetic file dialog callback failure.");
			};
			ATUITestFileDialogWorkerCompletion(callback, &result, action.c_str(), NextToken(cmd) == "notify");
		}
		std::string json = "{\"ok\":true,\"callbacks\":" + std::to_string(result.count)
			+ ",\"mainThread\":" + (result.mainThread ? "true" : "false")
			+ ",\"leaseHeldInCallback\":" + (result.paused ? "true" : "false")
			+ ",\"pickerPaused\":" + (ATUIIsFileDialogPaused() ? "true" : "false")
			+ ",\"filter\":" + std::to_string(result.filter) + ",\"paths\":[";
		bool first = true;
		for (const auto& path : result.paths) {
			if (!first) json += ',';
			first = false;
			json += '"' + JsonEscape(path) + '"';
		}
		return json + "]}";
	}
#endif
	if (verb == "file_dialog_builtin") {
		ATUISetForceBuiltinFileDialog(NextToken(cmd) == "on");
		return JsonOk();
	}

	if (verb == "explorer_drop") {
		const float x = (float)atof(NextToken(cmd).c_str());
		const float y = (float)atof(NextToken(cmd).c_str());
		const std::string path = RestOfLine(cmd);
		if (path.empty()) return JsonError("usage: explorer_drop <x> <y> <path>");
		const bool handled = ATUIXEXExplorerHandleDrop(path.c_str(), x, y)
			|| ATUICartridgeExplorerHandleDrop(path.c_str(), x, y)
			|| ATUIDiskExplorerHandleDrop(path.c_str(), x, y);
		return handled ? "{\"ok\":true,\"handled\":true}" : "{\"ok\":true,\"handled\":false}";
	}

	if (verb == "explore_file") {
		const std::string type = NextToken(cmd);
		const std::string path = RestOfLine(cmd);
		if (path.empty()) return JsonError("usage: explore_file disk|xex|cartridge <path>");
		if (type == "disk") ATUIOpenDiskExplorerFile(path.c_str());
		else if (type == "xex") ATUIOpenXEXExplorerFile(path.c_str());
		else if (type == "cartridge") ATUIOpenCartridgeExplorerFile(path.c_str());
		else return JsonError("unknown explorer type");
		return JsonOk();
	}
	if (verb == "boot_profile") {
		const auto id = NextToken(cmd);
		const auto path = RestOfLine(cmd);
		if (id.empty() || path.empty()) return JsonError("usage: boot_profile <id> <path>");
		ATUIBootWithProfile(path.c_str(), (uint32)strtoul(id.c_str(), nullptr, 0));
		return JsonOk();
	}
	if (verb == "profile_test") {
		const auto action = NextToken(cmd);
		if (action == "create") return "{\"ok\":true,\"id\":" + std::to_string(ATUICreateProfileCopy(true)) + "}";
		const auto id = NextToken(cmd);
		if (id.empty()) return JsonError("usage: profile_test create|activate <id>|temporary <0|1>");
		if (action == "activate") ATUISwitchProfile((uint32)strtoul(id.c_str(), nullptr, 0));
		else if (action == "temporary" && (id == "0" || id == "1")) ATSettingsSetTemporaryProfileMode(id == "1");
		else return JsonError("unknown profile_test action");
		return JsonOk();
	}
	if (verb == "boot_image") {
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: boot_image <path>");
		ATUIPushDeferred(kATDeferred_BootImage, path.c_str());
		return JsonOk();
	}
	if (verb == "open_url") {
		const std::string mode = NextToken(cmd);
		const std::string url = RestOfLine(cmd);
		if ((mode != "open" && mode != "boot") || url.empty())
			return JsonError("usage: open_url open|boot <http(s)_url>");
		ATUIStartMediaURLDownload(url.c_str(), mode == "boot");
		return JsonOk();
	}
	if (verb == "library_url") {
		const auto action = NextToken(cmd);
		if (action == "show") ATUIShowLibraryURLDialog();
		else if (action == "import") {
			if (!ATUIStartLibraryURLImport(RestOfLine(cmd).c_str()))
				return JsonError(ATUIGetLibraryURLStatus().error);
		} else if (action == "destination") {
			if (!ATUISetLibraryURLDestination(RestOfLine(cmd).c_str()))
				return JsonError("Destination cannot change during an import");
		} else if (action == "cancel") ATUICancelLibraryURLImport();
		else if (action != "status") return JsonError("usage: library_url show|import <url>|destination <path>|cancel|status");
		const auto status = ATUIGetLibraryURLStatus();
		auto* lib = GetGameLibrary();
		return std::string("{\"ok\":true,\"pending\":") +
			(status.pending ? "true" : "false") + ",\"scanning\":" +
			(status.scanning ? "true" : "false") + ",\"open\":" +
			(status.open ? "true" : "false") + ",\"added\":" +
			(status.added ? "true" : "false") + ",\"received\":" +
			std::to_string(status.received) + ",\"total\":" + std::to_string(status.total) +
			",\"files\":" + std::to_string(status.files) + ",\"sources\":" +
			std::to_string(lib ? lib->GetSources().size() : 0) + ",\"games\":" +
			std::to_string(lib ? lib->GetEntryCount() : 0) + ",\"error\":\"" +
			JsonEscape(status.error.c_str()) + "\",\"path\":\"" + JsonEscape(status.path.c_str()) +
			"\",\"destination\":\"" + JsonEscape(status.destination.c_str()) + "\"}";
	}
#ifdef ALTIRRA_NETPLAY_ENABLED
	if (verb == "netplay_input") {
		static ATNetplay::NetInput frameInputs[2];
		static ATNetplay::NetInput polled;
		const auto action = NextToken(cmd);
		auto number = [&]() {
			const auto token = NextToken(cmd);
			return std::strtoull(token.c_str(), nullptr, 0);
		};
		if (action == "begin") {
			const auto layout = NextToken(cmd);
			if (!layout.empty() && layout != "separate" && layout != "shared")
				return JsonError("netplay_input begin [separate|shared]");
			ATNetplayInput::BeginTestSession(layout == "shared"
				? ATNetplay::ControllerLayout::SharedJoystick : ATNetplay::ControllerLayout::SeparateJoysticks);
			frameInputs[0] = frameInputs[1] = {};
		} else if (action == "end") ATNetplayInput::EndSession();
		else if (action == "physical") {
			if (ATNetplayInput::IsActive())
				return JsonError("physical input requires an inactive injector");
			const uint64 held = number();
			auto& pokey = sim.GetPokey();
			pokey.ReleaseAllRawKeys(true);
			for (unsigned key = 0; key < 64; ++key)
				if (held & (uint64{1} << key))
					pokey.PushRawKey((uint8)key, false);
			pokey.SetShiftKeyState(number() != 0, true);
			pokey.SetControlKeyState(number() != 0);
			sim.GetGTIA().SetConsoleSwitch(7, false);
			sim.GetGTIA().SetConsoleSwitch((uint8)number() & 7, true);
		}
		else if (action == "select5200") {
			const int index = (int)number();
			sim.GetInputManager()->Select5200Controller(index, number() != 0);
		}
		else if (action == "press") {
			const uint8_t scan = (uint8_t)number();
			const bool repeat = number() != 0;
			const bool raw = number() != 0;
			ATNetplayInput::OnLocalKeyDown(scan, repeat, raw);
		} else if (action == "up") ATNetplayInput::OnLocalKeyUp((uint8_t)number());
		else if (action == "modifiers") {
			const bool shift = number() != 0;
			ATNetplayInput::OnLocalShiftCtrlState(shift, number() != 0);
		} else if (action == "console") {
			const uint8_t mask = (uint8_t)number();
			ATNetplayInput::OnLocalConsoleSwitch(mask, number() != 0);
		} else if (action == "release") ATInputSDL3_ReleaseAllKeys();
		else if (action == "poll") polled = ATNetplayInput::PollLocal();
		else if (action == "apply_polled" || action == "apply") {
			const unsigned slot = (unsigned)number();
			if (slot > 1) return JsonError("slot must be 0 or 1");
			if (action == "apply_polled") frameInputs[slot] = polled;
			else {
				auto& input = frameInputs[slot];
				input = {};
				input.stickDir = (uint8_t)number();
				input.buttons = (uint8_t)number();
				input.keyScan = (uint8_t)number();
				input.keyFlags = (uint8_t)number();
				input.keyHeldMask = number();
				input.extFlags = (uint8_t)number();
				const auto firstPot = NextToken(cmd);
				if (!firstPot.empty()) {
					input.pot[0] = (uint32_t)std::strtoul(firstPot.c_str(), nullptr, 0);
					input.pot[1] = (uint32_t)number();
				}
			}
			ATNetplayInput::ApplyFrameInputs(frameInputs[0], frameInputs[1]);
		} else if (action != "status") return JsonError("netplay_input begin|end|press <scan> <repeat> <raw>|up <scan>|modifiers <shift> <ctrl>|console <mask> <down>|release|poll|apply_polled <slot>|apply <slot> <stick> <buttons> <scan> <flags> <held> <ext> [pot0 pot1]|status");
		const auto applied = ATNetplayInput::CaptureAppliedState();
		return std::string("{\"ok\":true,\"active\":")
			+ (ATNetplayInput::IsActive() ? "true" : "false")
			+ ",\"restricted\":" + (sim.GetInputManager()
				&& sim.GetInputManager()->IsRestrictedMode() ? "true" : "false")
			+ ",\"controllerLayout\":" + std::to_string((unsigned)applied.controllerLayout)
			+ ",\"keyScan\":" + std::to_string(polled.keyScan)
			+ ",\"keyFlags\":" + std::to_string(polled.keyFlags)
			+ ",\"keyHeldMask\":" + std::to_string(polled.keyHeldMask)
			+ ",\"extFlags\":" + std::to_string(polled.extFlags)
			+ ",\"buttons\":" + std::to_string(polled.buttons)
			+ ",\"stick\":" + std::to_string(polled.stickDir)
			+ ",\"rawMask\":" + std::to_string(sim.GetPokey().GetRawKeyMask())
			+ ",\"shift\":" + (sim.GetPokey().GetShiftKeyState() ? "true" : "false")
			+ ",\"ctrl\":" + (sim.GetPokey().GetControlKeyState() ? "true" : "false")
			+ ",\"console\":" + std::to_string(applied.consoleMask)
			+ ",\"capturedPot0\":" + std::to_string(polled.pot[0])
			+ ",\"capturedPot1\":" + std::to_string(polled.pot[1])
			+ ",\"selected5200\":" + std::to_string(applied.selected5200)
			+ ",\"pots5200Enabled\":" + (applied.pots5200Enabled ? "true" : "false")
			+ ",\"pot0\":" + std::to_string(applied.inputs[0].pot[0])
			+ ",\"pot1\":" + std::to_string(applied.inputs[0].pot[1]) + "}";
	}
	if (verb == "netplay_transfer") {
		static std::map<std::string, std::vector<uint8_t>> states;
		const auto action = NextToken(cmd);
		const auto name = NextToken(cmd);
		if (action == "wrap_disks") {
			for (unsigned i = 0; i < 15; ++i) {
				auto& disk = sim.GetDiskInterface(i);
				if (!disk.GetDiskImage()) continue;
				vdrefptr<IATDiskImage> wrapped;
				if (!ATNetplay::CreateRollbackDisk(disk.GetDiskImage(), ~wrapped))
					return JsonError("unsupported dynamic disk");
				const VDStringW path(disk.GetPath());
				const bool persistent = disk.IsDiskBacked();
				const auto mode = disk.GetWriteMode();
				disk.LoadDisk(persistent ? path.c_str() : nullptr, path.c_str(), wrapped);
				disk.SetWriteMode(mode);
			}
		} else if (action == "save") {
			if (name.empty() || states.size() >= 32
				|| !ATNetplay::CaptureSavestate(states[name]))
				return JsonError("serialized capture failed");
		} else if (action == "restore") {
			const auto found = states.find(name);
			if (found == states.end() || !ATNetplay::ApplySavestate(
				found->second.data(), found->second.size()))
				return JsonError("serialized restore failed");
		} else if (action == "clear") states.clear();
		else return JsonError("netplay_transfer wrap_disks|save name|restore name|clear");
		return JsonOk();
	}
	if (verb == "netplay_profile") {
		const auto action = NextToken(cmd);
		if (action == "cart_create") {
			vdrefptr<IATCartridgeImage> image;
			ATCreateCartridgeImage(kATCartridgeMode_RamCart_64K, ~image);
			sim.LoadCartridge(0, nullptr, image);
		} else if (action == "cart_write") {
			auto* cart = sim.GetCartridge(0);
			if (!cart || !cart->GetImage()) return JsonError("no cartridge image");
			const auto value = NextToken(cmd);
			static_cast<uint8*>(cart->GetImage()->GetBuffer())[0] =
				(uint8)std::strtoul(value.c_str(), nullptr, 0);
			cart->GetImage()->SetDirty();
		} else if (action == "tape_create") {
			sim.GetCassette().LoadNew();
			sim.GetCassette().SetImageDirty();
		} else if (action == "prefs") {
			ATNetplayUI::Navigate(ATNetplayUI::Screen::Prefs);
		} else if (action == "disk_create") {
			sim.GetDiskInterface(0).CreateDisk(720, 3, 128);
		} else if (action == "disk_write") {
			auto* image = sim.GetDiskInterface(0).GetDiskImage();
			if (!image) return JsonError("no D1 image");
			const auto value = NextToken(cmd);
			std::vector<uint8> sector(image->GetSectorSize(0),
				(uint8)std::strtoul(value.c_str(), nullptr, 0));
			if (!image->WriteVirtualSector(0, sector.data(), (uint32)sector.size()))
				return JsonError("write failed");
		} else if (action == "begin") {
			const auto machine = ATNetplayUI::CaptureCurrentMachineConfig();
			ATNetplayProfile::PerGameOverrides overrides;
			overrides.hardwareMode = machine.hardwareMode;
			overrides.memoryMode = machine.memoryMode;
			overrides.videoStandard = machine.videoStandard;
			overrides.basicEnabled = machine.basicEnabled;
			overrides.kernelCRC32 = machine.kernelCRC32;
			overrides.basicCRC32 = machine.basicCRC32;
			if (NextToken(cmd) == "xl") {
				overrides.hardwareMode = kATHardwareMode_800XL;
				overrides.memoryMode = kATMemoryMode_64K;
				overrides.kernelCRC32 = overrides.basicCRC32 = 0;
			}
			if (!ATNetplayProfile::BeginSession(overrides))
				return JsonError("cannot preserve game or apply session configuration");
		} else if (action == "end") {
			ATNetplayInput::EndSession();
			ATNetplayProfile::EndSession();
		} else if (action != "status") return JsonError("netplay_profile begin|end|status");
		auto& disk = sim.GetDiskInterface(0);
		uint8 firstSectorByte = 0;
		if (disk.GetDiskImage())
			disk.GetDiskImage()->ReadVirtualSector(0, &firstSectorByte, 1);
		auto* cart = sim.GetCartridge(0);
		auto* cartImage = cart ? cart->GetImage() : nullptr;
		return std::string("{\"ok\":true,\"active\":")
			+ (ATNetplayProfile::IsActive() ? "true" : "false")
			+ ",\"restored\":" + (ATNetplayProfile::WasGameRestored() ? "true" : "false")
			+ ",\"paused\":" + (sim.IsPaused() ? "true" : "false")
			+ ",\"diskObject\":" + std::to_string((uintptr_t)disk.GetDiskImage())
			+ ",\"diskByte\":" + std::to_string(firstSectorByte)
			+ ",\"diskDirty\":" + (disk.GetDiskImage() && disk.GetDiskImage()->IsDirty() ? "true" : "false")
			+ ",\"diskPath\":\"" + JsonEscape(VDTextWToU8(VDStringSpanW(disk.GetPath())).c_str())
			+ "\",\"writeMode\":" + std::to_string(disk.GetWriteMode())
			+ ",\"cartObject\":" + std::to_string((uintptr_t)cartImage)
			+ ",\"cartByte\":" + std::to_string(cartImage ? static_cast<uint8*>(cartImage->GetBuffer())[0] : 0)
			+ ",\"cartDirty\":" + (cartImage && cartImage->IsDirty() ? "true" : "false")
			+ ",\"tapeObject\":" + std::to_string((uintptr_t)sim.GetCassette().GetImage())
			+ ",\"tapeDirty\":" + (sim.GetCassette().IsImageDirty() ? "true" : "false") + "}";
	}
	if (verb == "netplay_disconnect") {
		// Exercise the same synchronous cleanup as the user's Leave action.
		ATNetplayUI_EndSession();
		return JsonOk();
	}
	if (verb == "netplay_status") {
		const auto stats = ATNetplayGlue::GetRollbackStats();
		int64_t desyncFrame = -1;
		const bool desynced = ATNetplayGlue::IsDesynced(&desyncFrame);
		return std::string("{\"ok\":true,\"active\":")
			+ (ATNetplayGlue::IsLockstepping() ? "true" : "false")
			+ ",\"resyncing\":" + (ATNetplayGlue::IsResyncing() ? "true" : "false")
			+ ",\"frame\":" + std::to_string(ATNetplayGlue::CurrentFrame())
			+ ",\"confirmedFrame\":" + std::to_string(stats.confirmedFrame)
			+ ",\"peerRttMs\":" + std::to_string(stats.peerRttMs)
			+ ",\"rttSamples\":" + std::to_string(stats.rttSamples)
			+ ",\"delay\":" + std::to_string(ATNetplayGlue::CurrentInputDelay())
			+ ",\"window\":" + std::to_string(stats.window)
			+ ",\"corrections\":" + std::to_string(stats.corrections)
			+ ",\"replayedFrames\":" + std::to_string(stats.replayedFrames)
			+ ",\"replayTimeUs\":" + std::to_string(stats.replayTimeUs)
			+ ",\"worstReplayUs\":" + std::to_string(stats.worstReplayUs)
			+ ",\"desynced\":" + (desynced ? "true" : "false")
			+ ",\"desyncFrame\":" + std::to_string(desyncFrame)
			+ ",\"joinPhase\":" + std::to_string((int)ATNetplayGlue::JoinPhase())
			+ ",\"joinError\":\"" + JsonEscape(ATNetplayGlue::JoinLastError()) + "\"}";
	}
	// A paused frame gate lets the regression tests compare a committed
	// trajectory with and without a preview at every boundary.
	if (verb == "run_ahead_probe") {
		if (!sim.IsPaused() || ATTimingOnline()
			|| ATUIIsRecording() || g_pDisplay->IsFramePending())
			return JsonError("requires paused, offline play with no pending frame");
		const auto depth = NextToken(cmd);
		if ((!depth.empty() && (depth.size() != 1 || depth[0] < '1' || depth[0] > '3'))
			|| !NextToken(cmd).empty())
			return JsonError("usage: run_ahead_probe [1|2|3]");
		sim.Resume();
		ATSDLRunAhead(*g_pDisplay, true, depth.empty() ? 1 : depth[0] - '0');
		sim.Pause();
		return std::string("{\"ok\":true,\"status\":\"")
			+ JsonEscape(ATSDLRunAheadStatus()) + "\"}";
	}
	if (verb == "netplay_checkpoint") {
		static std::map<std::string, std::unique_ptr<ATNetplay::Checkpoint>> checkpoints;
		const std::string action = NextToken(cmd);
		const std::string name = NextToken(cmd);
		if (action == "save") {
			if (name.empty() || (checkpoints.size() >= 64 && !checkpoints.count(name)))
				return JsonError("checkpoint name required (maximum 64)");
			if (!ATNetplay::CaptureCheckpoint(checkpoints[name]))
				return JsonError("checkpoint capture failed");
		} else if (action == "restore") {
			auto it = checkpoints.find(name);
			if (it == checkpoints.end() || !ATNetplay::RestoreCheckpoint(*it->second))
				return JsonError("checkpoint restore failed");
		} else if (action == "clear") {
			checkpoints.clear();
		} else if (action == "benchmark" || action == "benchmark_serialized") {
			if (!sim.IsPaused()) return JsonError("pause before benchmarking checkpoints");
			const int count = std::clamp(std::atoi(name.c_str()), 1, 1000);
			uint64_t captureNs = 0, restoreNs = 0, bytes = 0;
			for (int i = 0; i < count; ++i) {
				std::unique_ptr<ATNetplay::Checkpoint> checkpoint;
				std::vector<uint8_t> serialized;
				const bool wire = action == "benchmark_serialized";
				auto start = std::chrono::steady_clock::now();
				if (wire ? !ATNetplay::CaptureSavestate(serialized) : !ATNetplay::CaptureCheckpoint(checkpoint)) return JsonError("capture failed");
				bytes += serialized.size();
				auto captured = std::chrono::steady_clock::now();
				if (wire ? !ATNetplay::ApplySavestate(serialized.data(), serialized.size()) : !ATNetplay::RestoreCheckpoint(*checkpoint)) return JsonError("restore failed");
				auto restored = std::chrono::steady_clock::now();
				captureNs += std::chrono::duration_cast<std::chrono::nanoseconds>(captured - start).count();
				restoreNs += std::chrono::duration_cast<std::chrono::nanoseconds>(restored - captured).count();
			}
			return "{\"ok\":true,\"count\":" + std::to_string(count)
				+ ",\"bytes\":" + std::to_string(bytes / count)
				+ ",\"captureNs\":" + std::to_string(captureNs / count)
				+ ",\"restoreNs\":" + std::to_string(restoreNs / count) + "}";
		} else if (action != "hash") return JsonError("netplay_checkpoint save|restore|clear|benchmark|hash");
		ATNetplay::SimHashBreakdown br{};
		ATNetplay::ComputeSimStateHashBreakdown(sim, br);
		return "{\"ok\":true,\"hash\":" + std::to_string(br.total)
			+ ",\"cpu\":" + std::to_string(br.cpuRegs)
			+ ",\"pokey\":" + std::to_string(br.pokeyRegs)
			+ ",\"antic\":" + std::to_string(br.anticRegs)
			+ ",\"tick\":" + std::to_string(sim.GetScheduler()->GetTick64()) + "}";
	}
#endif
	if (verb == "help_status")
		return std::string("{\"ok\":true,\"topic\":\"") +
			JsonEscape(ATUIGetCurrentHelpTopic()) + "\"}";
	if (verb == "help_topic") {
		ATUIShowHelpTopic(RestOfLine(cmd).c_str(), nullptr);
		return JsonOk();
	}
	if (verb == "media_url_status") {
		return std::string("{\"ok\":true,\"pending\":") +
			(ATUIIsMediaURLDownloadPending() ? "true" : "false") +
			",\"error\":\"" + JsonEscape(ATUIGetMediaURLDownloadError()) + "\"}";
	}

	if (verb == "fujinet") {
		const std::string action = NextToken(cmd);
		if (action == "parse_directory") {
			using namespace ATFujiNetDirectory;
			const auto id = NextToken(cmd);
			if (id != "lobby" && id != "bbs")
				return JsonError("usage: fujinet parse_directory lobby|bbs <data>");
			const auto kind = id == "lobby" ? Kind::Games : Kind::Boards;
			auto data = RestOfLine(cmd);
			// The test socket is line-oriented. Preserve JSON escapes.
			if (kind == Kind::Boards)
				std::replace(data.begin(), data.end(), '\t', '\n');
			std::string result = "{\"ok\":true,\"entries\":[";
			for (const auto& entry : Parse(kind, data)) {
				if (result.back() != '[')
					result += ',';
				result += "[\"" + JsonEscape(entry.name) + "\",\""
					+ JsonEscape(entry.details) + "\"]";
			}
			return result + "]}";
		}
		bool success = true;
		if (action == "show") ATUIShowFujiNetDialog();
		else if (action == "runtime") {
			const auto port = NextToken(cmd);
			const auto path = RestOfLine(cmd);
			if (path.empty()) return JsonError("usage: fujinet runtime <web_port> <executable>");
			success = ATUIFujiNetSetRuntime(path.c_str(), (unsigned)atoi(port.c_str()));
		} else if (action == "listen") {
			const auto port = NextToken(cmd), lan = NextToken(cmd), timeout = NextToken(cmd);
			success = ATUIFujiNetConfigureListener(lan == "1", (unsigned)atoi(port.c_str()),
				timeout.empty() ? 100U : (unsigned)atoi(timeout.c_str()));
		} else if (action == "start") success = ATUIFujiNetStartRuntime();
		else if (action == "start_boot") success = ATUIFujiNetStartAndBoot();
		else if (action == "stop") ATUIFujiNetStopRuntime();
		else if (action == "run") success = ATUIFujiNetRunFile(RestOfLine(cmd).c_str());
		else if (action == "activity") {
			const auto id = NextToken(cmd), source = RestOfLine(cmd);
			success = ATUIFujiNetLaunchActivity(id.c_str(), source.empty() ? nullptr : source.c_str());
		}
		else if (action == "cancel_activity") ATUIFujiNetCancelActivity();
		else if (action == "cancel_file") ATUIFujiNetCancelFile();
		else if (action == "reconnect") success = ATUIFujiNetReconnect();
		else if (action == "disconnect") success = ATUIFujiNetDisconnect();
		else if (action == "boot") success = ATUIFujiNetBoot();
		else if (action == "local_d1") success = ATUIFujiNetEnableLocalD1();
		else if (action == "auto") success = ATUIFujiNetAutoSetup();
		else if (action == "repair") success = ATUIFujiNetRepairSetup();
		else if (action == "cancel_repair") ATUIFujiNetCancelRepair();
		else if (action == "install") success = ATUIFujiNetInstallRuntime(false);
		else if (action == "cancel_install") ATUIFujiNetCancelInstall();
		else if (action == "recheck") success = ATUIFujiNetRecheckLibraries();
		else if (action == "autostart") success = ATUIFujiNetSetAutoStart(NextToken(cmd) == "1");
		else if (action != "status") return JsonError("unknown fujinet action");
		const auto status = ATUIGetFujiNetStatus();
		if (!success) return JsonError(status.error);
		std::string result = "{\"ok\":true";
		const auto flag = [&](const char* name, bool value) {
			result += std::string(",\"") + name + "\":" + (value ? "true" : "false");
		};
		const auto number = [&](const char* name, uint64 value) {
			result += std::string(",\"") + name + "\":" + std::to_string(value);
		};
		const auto string = [&](const char* name, const std::string& value) {
			result += std::string(",\"") + name + "\":\"" + JsonEscape(value) + "\"";
		};
		flag("open", status.open);
		flag("present", status.present);
		flag("processAvailable", status.processAvailable);
		flag("running", status.running);
		flag("stopping", status.stopping);
		flag("bootPending", status.bootPending);
		flag("filePending", status.filePending);
		flag("installing", status.installing);
		flag("autoSetupPending", status.autoSetupPending);
		flag("repairPending", status.repairPending);
		string("notice", status.notice);
		flag("autoStart", status.autoStart);
		flag("activityPending", status.activityPending);
		string("activity", status.activity);
		string("activityMessage", status.activityMessage);
		number("installReceived", status.installReceived);
		number("installTotal", status.installTotal);
		string("runtimeVersion", status.runtimeVersion);
		number("missingLibraries", status.missingLibraries.size());
		number("fileReceived", status.fileReceived);
		number("fileTotal", status.fileTotal);
		flag("listening", status.listening);
		flag("connected", status.connected);
		flag("localD1Enabled", status.localD1Enabled);
		flag("fastBoot", status.fastBoot);
		number("port", status.port);
		number("webPort", status.webPort);
		number("restarts", status.restarts);
		result += ",\"exitCode\":" + std::to_string(status.exitCode);
		number("rxPackets", status.rxPackets);
		number("txPackets", status.txPackets);
		number("droppedPackets", status.droppedPackets);
		number("syncTimeouts", status.syncTimeouts);
		string("executable", status.executable);
		string("stateDirectory", status.stateDirectory);
		string("peer", status.peer);
		string("error", status.error);
		string("logTail", status.logTail);
		return result + "}";
	}

	if (verb == "attach_disk") {
		std::string driveStr = NextToken(cmd);
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: attach_disk <drive_index> <path>");
		int drive = atoi(driveStr.c_str());
		ATUIPushDeferred(kATDeferred_AttachDisk, path.c_str(), drive);
		return JsonOk();
	}

	if (verb == "load_state") {
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: load_state <path>");
		ATUIPushDeferred(kATDeferred_LoadState, path.c_str());
		return JsonOk();
	}

	if (verb == "save_state") {
		std::string path = RestOfLine(cmd);
		if (path.empty())
			return JsonError("usage: save_state <path>");
		ATUIPushDeferred(kATDeferred_SaveState, path.c_str());
		return JsonOk();
	}

	// --- Help ---
	if (verb == "help") {
		return "{\"ok\":true,\"commands\":["
			"\"ping\","
			"\"query_state\","
			"\"graphics_recovery <slow|failed>\","
			"\"graphics_advisor <slow|vsync|cpu|paused>\","
			"\"query_fonts\","
			"\"native_search_menu\","
			"\"native_search_activate\","
			"\"query_window <title>\","
			"\"query_window_label <title with spaces>\","
			"\"query_command <command>\","
			"\"query_console_input\","
			"\"query_debugger_focus\","
			"\"query_message_box\","
			"\"clear_message_box\","
			"\"debugger_request_file <open|save> [utf8_path]\","
			"\"breakpoint_format_trace <trace_text>\","
			"\"breakpoint_submit [type=0|1|2|3] [location=expr] [condition=1] [condition_text=expr] [stop=0|1] [command=1] [command_text=cmd] [trace=1] [trace_text=text]\","
			"\"breakpoint_describe <id>\","
			"\"breakpoint_format_description [oneshot=1] [clear=1] [trace=1]\","
			"\"breakpoint_delete <id>\","
			"\"breakpoint_select <id>\","
			"\"breakpoint_delete_selected <id>\","
			"\"breakpoint_pane_order\","
			"\"breakpoint_count\","
			"\"watch_interface [expr]\","
			"\"watch_edit <expr>\","
			"\"watch_printable_edit <char> [suffix]\","
			"\"watch_delete_selected\","
			"\"watch_describe\","
			"\"watch_clear_all\","
			"\"watch_count\","
			"\"watch_fill\","
			"\"memory_add_to_watch_expr <addr> [word=1]\","
				"\"memory_track_on_screen <addr> [len=1]\","
				"\"memory_ensure_visible view=<addr> highlight=<addr> [columns=16] [rows=16]\","
				"\"memory_navigation <op> view=<addr> highlight=<addr> [columns=16] [rows=16] [data=0]\","
				"\"memory_hex_edit <addr> <byte>\","
				"\"memory_hex_cancel <addr> <byte>\","
				"\"memory_hex_auto_advance <hex_byte|hex_word> <digits> view=<addr> highlight=<addr> [columns=16] [rows=16]\","
				"\"memory_value_edit <hex_byte|hex_word|dec_byte|dec_word> <addr> <value>\","
				"\"memory_text_edit <atascii|internal> <addr> <char_code>\","
				"\"memory_text_auto_advance <atascii|internal> <char_code> view=<addr> highlight=<addr> [columns=16] [rows=16]\","
				"\"disasm_selected_breakpoint [query|toggle]\","
				"\"disasm_context <go_source>\","
				"\"disasm_target_nav\","
				"\"disasm_preview\","
				"\"disasm_breakpoint_runstop_regression\","
				"\"targets_activate <row>\","
			"\"debug_display <describe|dl|pf|filter|palette> ...\","
			"\"history_interface\","
			"\"history_describe\","
			"\"history_context <go_source|set_origin|reset_origin|mode_beam|mode_us|mode_cycles|mode_unhalted|mode_tape_samples|mode_tape_seconds>\","
			"\"history_select <first_insn|last_insn>\","
			"\"history_open_context\","
			"\"history_hscroll <pixels>\","
			"\"source_missing_file <symbol_path> [resolved_path]\","
			"\"source_open_file <utf8_path>\","
			"\"source_query_file <utf8_path>\","
			"\"source_reload <selected_line|-1> <utf8_path>\","
			"\"source_query_mapping <hex_addr> <line_index> <utf8_path>\","
			"\"source_query_step_range <hex_pc> <utf8_path>\","
			"\"source_toggle_breakpoint <line_index> <utf8_path>\","
			"\"source_command <run|step_into|step_over|step_out> <pc|-> <utf8_path>\","
			"\"export_debugger_help [utf8_path]\","
			"\"list_items [window_filter]\","
			"\"input_maps\","
			"\"input_map_add_binding <map index> <controller index> <source code> <target code>\","
			"\"physical_key <down|up> <SDL scancode name>\","
			"\"physical_mouse <move|down|up> <x> <y> [button|dx dy]\","
			"\"physical_touch <down|move|up|cancel> <finger> <x> <y> [ui]\","
			"\"app_lifecycle <background|foreground>\","
			"\"suspend_state <save|restore|clear|path>\","
			"\"physical_focus <lost|gained>\","
			"\"virtual_controller <attach raw|attach gamepad|detach N|axis N I V|button N I V|hat N I V>\","
			"\"list_dialogs\","
			"\"open_dialog <name>\","
			"\"close_dialog <name>\","
			"\"system_config_category <index>\","
			"\"mobile_hamburger\","
			"\"mobile_screen <browser|details|settings|files|menu|about|setup|none>\","
			"\"set_window_size <w> <h>\","
			"\"mobile_exit_confirm [on_back]\","
			"\"send_text <utf8>\","
			"\"click <window> <label>\","
			"\"click_label <window> <label with spaces>\","
			"\"right_click <window> <label>\","
			"\"right_click_label <window> <label with spaces>\","
			"\"key <delete|escape|enter|tab|f2|f9|pageup|pagedown|home|end|up|down|left|right|ctrl+f>\","
			"\"mouse_move <x> <y>\","
			"\"wait_frames [n]\","
			"\"screenshot <path>\","
			"\"mem_read <hex_addr> [<count>]\","
			"\"input joy <unit> <left|right|up|down|fire|release_all>\","
			"\"input console <start|select|option> [up]\","
			"\"set_speed <turbo|warp|normal|real|percent>\","
			"\"get_speed\","
			"\"cold_reset\","
			"\"warm_reset\","
			"\"pause\","
			"\"resume\","
			"\"quit\","
			"\"run_command <command>\","
			"\"debugger_console <command>\","
			"\"ui_screenshot <path>\","
			"\"file_dialog_builtin on|off\","
			"\"explorer_drop <x> <y> <path>\","
			"\"explore_file disk|xex|cartridge <path>\","
			"\"boot_image <path>\","
			"\"attach_disk <drive> <path>\","
			"\"load_state <path>\","
			"\"save_state <path>\","
			"\"help\""
			"]}";
	}

	return JsonError("unknown command: " + verb);
}

// =========================================================================
// Pending action processing — runs during PostRender
// =========================================================================

static void ProcessPendingActions() {
	ImGuiIO &io = ImGui::GetIO();
	bool mouseUsedThisFrame = false;
	bool priorInteractionPending = false;

	for (size_t i = 0; i < g_pendingActions.size(); ) {
		PendingAction &action = g_pendingActions[i];

		if (action.type == PendingActionType::WaitFrames) {
			// A wait queued after an input action begins only after that action
			// has completed. Mouse release and key-up events are injected from
			// PostRender and are not consumed by ImGui until the next NewFrame;
			// counting those delivery frames made wait_frames(3) return before
			// release-driven widgets (checkboxes and buttons) activated.
			if (priorInteractionPending) {
				++i;
				continue;
			}
			if (--action.framesRemaining <= 0) {
				SendResponse(JsonOk());
				g_pendingActions.erase(g_pendingActions.begin() + i);
				g_commandsBlocked = false;  // unblock command processing
				continue;
			}
			++i;
			continue;
		}

		if (action.type == PendingActionType::MouseMove) {
			priorInteractionPending = true;
			if (mouseUsedThisFrame) {
				++i;
				continue;
			}

			mouseUsedThisFrame = true;
			g_hasMouseOverride = true;
			g_mouseOverride = action.clickPos;
			io.AddMousePosEvent(action.clickPos.x, action.clickPos.y);
			g_pendingActions.erase(g_pendingActions.begin() + i);
			continue;
		}

		if (action.type == PendingActionType::KeyPress) {
			priorInteractionPending = true;
			switch (action.clickPhase) {
				case 0:
					if (action.ctrl) {
						io.AddKeyEvent(ImGuiMod_Ctrl, true);
						io.AddKeyEvent(ImGuiKey_LeftCtrl, true);
					}
					if (action.shift) {
						io.AddKeyEvent(ImGuiMod_Shift, true);
						io.AddKeyEvent(ImGuiKey_LeftShift, true);
					}
					if (action.alt) {
						io.AddKeyEvent(ImGuiMod_Alt, true);
						io.AddKeyEvent(ImGuiKey_LeftAlt, true);
					}
					if (action.ctrl || action.shift || action.alt) {
						action.clickPhase = 1;
						++i;
						break;
					}
					io.AddKeyEvent(action.key, true);
					action.clickPhase = 2;
					++i;
					break;
				case 1:
					io.AddKeyEvent(action.key, true);
					action.clickPhase = 2;
					++i;
					break;
				case 2:
					io.AddKeyEvent(action.key, false);
					if (action.alt) {
						io.AddKeyEvent(ImGuiKey_LeftAlt, false);
						io.AddKeyEvent(ImGuiMod_Alt, false);
					}
					if (action.shift) {
						io.AddKeyEvent(ImGuiKey_LeftShift, false);
						io.AddKeyEvent(ImGuiMod_Shift, false);
					}
					if (action.ctrl) {
						io.AddKeyEvent(ImGuiKey_LeftCtrl, false);
						io.AddKeyEvent(ImGuiMod_Ctrl, false);
					}
					g_pendingActions.erase(g_pendingActions.begin() + i);
					break;
				default:
					g_pendingActions.erase(g_pendingActions.begin() + i);
					break;
			}
			continue;
		}

		if (action.type == PendingActionType::Click) {
			priorInteractionPending = true;
			// Only one click action may inject mouse events per frame to
			// avoid conflicting position/button state.
			if (mouseUsedThisFrame) {
				++i;
				continue;
			}

			if (!action.posResolved) {
				// Try to find item again (it may have appeared after a frame)
				const TestItem *item = FindItem(action.targetWindow, action.targetLabel);
				if (!item) {
					// Item still not found — give up silently (click was
					// already acknowledged with ok, so we can't error now)
					LOG_INFO("TestMode", "click: item '%s' in '%s' not found, dropping", action.targetLabel.c_str(), action.targetWindow.c_str());
					g_pendingActions.erase(g_pendingActions.begin() + i);
					continue;
				}
				action.clickPos = ImVec2(
					(item->rect.Min.x + item->rect.Max.x) * 0.5f,
					(item->rect.Min.y + item->rect.Max.y) * 0.5f
				);
				action.posResolved = true;
			}

			mouseUsedThisFrame = true;
			switch (action.clickPhase) {
				case 0:
					// Move mouse to target
					io.AddMousePosEvent(action.clickPos.x, action.clickPos.y);
					action.clickPhase = 1;
					++i;
					break;
				case 1:
					// Press
					io.AddMousePosEvent(action.clickPos.x, action.clickPos.y);
					io.AddMouseButtonEvent(action.mouseButton, true);
					action.clickPhase = 2;
					++i;
					break;
				case 2:
					// Release — click complete
					io.AddMousePosEvent(action.clickPos.x, action.clickPos.y);
					io.AddMouseButtonEvent(action.mouseButton, false);
					g_pendingActions.erase(g_pendingActions.begin() + i);
					break;
			}
			continue;
		}

		++i;
	}
}

// =========================================================================
// Frame boundary — clear item registry at start of each frame
// =========================================================================
// We hook into ImGui's NewFrame via a context hook to clear the registry.

static void TestModeNewFrameHook(ImGuiContext *ctx, ImGuiContextHook *hook) {
	if (hook->Type == ImGuiContextHookType_NewFramePre) {
		// clear() keeps allocated capacity — no reallocation on steady-state frames
		g_items.clear();
		return;
	}
}

static bool g_hookRegistered = false;

static void EnsureHookRegistered() {
	if (g_hookRegistered)
		return;

	ImGuiContextHook hook;
	hook.HookId = 0;
	hook.Type = ImGuiContextHookType_NewFramePre;
	hook.Callback = TestModeNewFrameHook;
	hook.UserData = nullptr;
	hook.Owner = 0;
	ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
	g_hookRegistered = true;
}

// =========================================================================
// Public API
// =========================================================================

bool ATTestModeInit() {
	if (!g_testModeEnabled)
		return true;

	const char *scriptPath = SDL_getenv("ALTIRRA_TESTMODE_SCRIPT");
	const char *outputPath = SDL_getenv("ALTIRRA_TESTMODE_OUTPUT");
	if (scriptPath && *scriptPath) {
		if (!LoadScriptFile(scriptPath))
			return false;

		if (outputPath && *outputPath) {
			g_scriptOutput = fopen(outputPath, "wb");
			if (!g_scriptOutput) {
				LOG_ERROR("TestMode", "failed to open script output '%s'", outputPath);
				return false;
			}
		}
	}

	if (g_scriptLines.empty()) {
		g_ipcAddress = g_ipc.Init();
		if (g_ipcAddress.empty())
			return false;
	} else {
		g_ipcAddress.clear();
	}

	// Enable ImGui test engine hooks
	ImGuiContext &g = *ImGui::GetCurrentContext();
	g.TestEngineHookItems = true;

	// Register NewFrame hook to clear item registry each frame
	EnsureHookRegistered();

	if (!g_ipcAddress.empty())
		LOG_INFO("TestMode", "Initialized (PID %lu)", (unsigned long)SDL_GetCurrentThreadID());
	else
		LOG_INFO("TestMode", "Initialized with script transport only");
	return true;
}

void ATTestModeShutdown() {
	if (!g_testModeEnabled)
		return;

	for (SDL_Joystick *joystick : g_virtualTestControllers) {
		if (!joystick) continue;
		const SDL_JoystickID id = SDL_GetJoystickID(joystick);
		SDL_CloseJoystick(joystick);
		SDL_DetachVirtualJoystick(id);
	}
	g_virtualTestControllers.clear();
	g_physicalTestMods = SDL_KMOD_NONE;

	// Disable hooks
	ImGuiContext *ctx = ImGui::GetCurrentContext();
	if (ctx)
		ctx->TestEngineHookItems = false;

	g_ipc.Shutdown();
	g_ipcAddress.clear();
	if (g_scriptOutput) {
		fclose(g_scriptOutput);
		g_scriptOutput = nullptr;
	}
	g_scriptLines.clear();
	g_scriptLineNext = 0;
	g_items.clear();
	ResetClientState();
	LOG_INFO("TestMode", "Shutdown");
}

void ATTestModePollCommands(ATSimulator &sim, ATUIState &state) {
	if (!g_testModeEnabled)
		return;

	if (!g_ipcAddress.empty())
		g_ipc.TryAccept();

	if (!g_ipc.HasClient() && g_scriptLineNext >= g_scriptLines.size())
		return;

	// Read available data
	if (g_ipc.HasClient()) {
		char buf[4096];
		int n = g_ipc.Recv(buf, sizeof(buf));
		if (n > 0) {
			g_recvBuf.append(buf, n);
		} else if (n < 0) {
			// Client disconnected or error
			LOG_INFO("TestMode", "Client disconnected");
			g_ipc.DisconnectClient();
			ResetClientState();
			return;
		}
		// n == 0: no data available (would block)
	}

	while (!g_commandsBlocked && g_scriptLineNext < g_scriptLines.size()) {
		std::string line = g_scriptLines[g_scriptLineNext++];
		if (line.empty() || line[0] == '#')
			continue;

		std::string response = DispatchCommand(line, sim, state);
		if (!response.empty())
			SendResponse(response);
	}

	// Process complete lines — stop if a blocking command (wait_frames) is active
	size_t pos;
	while (!g_commandsBlocked && (pos = g_recvBuf.find('\n')) != std::string::npos) {
		std::string line = g_recvBuf.substr(0, pos);
		g_recvBuf.erase(0, pos + 1);

		// Strip \r if present
		if (!line.empty() && line.back() == '\r')
			line.pop_back();

		if (line.empty())
			continue;

		std::string response = DispatchCommand(line, sim, state);
		if (!response.empty())
			SendResponse(response);
		// Empty response means it's a blocking command (wait_frames)
	}

	FlushSendBuffer();
}

void ATTestModePostRender(ATSimulator &sim, ATUIState &state) {
	if (!g_testModeEnabled)
		return;

	ProcessPendingActions();
	FlushSendBuffer();
}

bool ATTestModeGetMousePosOverride(ImVec2& pos) {
	if (!g_testModeEnabled || !g_hasMouseOverride)
		return false;

	pos = g_mouseOverride;
	return true;
}

// =========================================================================
// ImGui Test Engine Hook Implementations
// =========================================================================
// These are called by ImGui's internal widget code when IMGUI_ENABLE_TEST_ENGINE
// is defined and g.TestEngineHookItems is true.

void ImGuiTestEngineHook_ItemAdd(ImGuiContext *ctx, ImGuiID id, const ImRect &bb, const ImGuiLastItemData *item_data) {
	ATUISearchSettingAdd(ctx, id, bb.Min, bb.Max);
	// ItemAdd is called for every widget — we just record the bounding box.
	// The label comes later via ItemInfo.  We store a placeholder entry.
	if (!g_testModeEnabled || id == 0)
		return;

	TestItem item;
	item.id = id;
	if (const char *label = ATUISearchSettingLabel(ctx, id))
		item.label = label;
	item.rect = bb;
	item.windowName = GetCurrentWindowName(ctx);
	item.flags = item_data ? item_data->StatusFlags : ImGuiItemStatusFlags_None;
	item.itemFlags = item_data ? item_data->ItemFlags : ImGuiItemFlags_None;
	g_items.push_back(std::move(item));
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext *ctx, ImGuiID id, const char *label, ImGuiItemStatusFlags flags) {
	// Called after ItemAdd with the widget's label and semantic flags.
	// Walk backwards to find the matching item and fill in label + flags.
	if (!g_testModeEnabled || !label || !label[0])
		return;

	for (auto it = g_items.rbegin(); it != g_items.rend(); ++it) {
		if (it->id == id) {
			it->label = label;
			it->flags = flags;
			return;
		}
	}
}

void ImGuiTestEngineHook_Log(ImGuiContext *ctx, const char *fmt, ...) {
	if (!g_testModeEnabled)
		return;

	char buf[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof buf, fmt, args);
	va_end(args);
	LOG_INFO("TestMode", "%s", buf);
}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext *ctx, ImGuiID id) {
	if (!g_testModeEnabled)
		return nullptr;

	for (auto &item : g_items) {
		if (item.id == id && !item.label.empty())
			return item.label.c_str();
	}
	return nullptr;
}
