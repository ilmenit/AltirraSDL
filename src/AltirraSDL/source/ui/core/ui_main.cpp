//	AltirraSDL - Dear ImGui UI core
//	Init/shutdown, deferred action queue, status overlay, frame rendering,
//	compatibility warning, exit confirmation, and small dialogs.
//	Menu bar is in ui_menus.cpp, recording in ui_recording.cpp,
//	other dialogs in their own files (ui_system.cpp, ui_disk.cpp, etc.)

#include <stdafx.h>
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include "app/nightly_update.h"
#include "macos_menubar.h"
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include "display_recovery.h"
#include "display_advisor.h"
// imgui_impl_opengl3 + DisplayBackendGL are now used on every platform,
// including WASM.  The runtime `if (s_usingGLBackend)` checks below
// pick the right path per active backend.
#include <imgui_impl_opengl3.h>
#include "display_backend_gl33.h"
#include "display_backend.h"
#include "ui_search.h"
#include "ui_profile_services.h"
#include "../../input/touch_widgets.h"
#include "../../app/ui_file_dialog_sdl3.h"

#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/registry.h>
#include <at/atcore/media.h>
#include <at/atcore/device.h>
#include <at/atcore/vfs.h>
#include <at/atio/image.h>
#include <at/atio/blobimage.h>
#include <at/atio/programimage.h>
#include <at/atio/cartridgeimage.h>
#include <at/atio/cartridgetypes.h>

#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <vd2/Kasumi/pixmapops.h>
#include <at/atio/cassetteimage.h>

#include <at/atcore/serializable.h>

#include "ui_main.h"
#include "ui_media_session.h"
#include "../dialogs/ui_media_url.h"
#include "../dialogs/ui_fujinet.h"
#include "../../media/media_url.h"
#include "ui_guided_input.h"
#include "ui/dialogs/ui_game_metadata.h"
#include "ui/gamelibrary/game_library.h"

extern ATGameLibrary *GetGameLibrary();
extern void GameBrowser_Invalidate();
extern void GameBrowser_OnBootedGame(const VDStringW &variantPath);
#include "ui_autosuggest.h"
#include "../../app/disk_state.h"  // ATResolveDiskMount / Canonical
#include "ui/emotes/emote_netplay.h"
#include "ui/emotes/emote_overlay.h"
#include "ui/emotes/emote_picker.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "../netplay/ui_netplay.h"
#include "../netplay/ui_netplay_state.h"
#include "../netplay/ui_netplay_actions.h"
#include "netplay/netplay_input.h"
#include "netplay/netplay_simhash.h"
#include "netplay/netplay_glue.h"
#include "netplay/netplay_profile.h"
#include "netplay/packets.h"
#endif
#include "../dialogs/ui_library_url.h"
#include "ui_main_internal.h"
#include "ui_mobile.h"
#include "ui/mobile/mobile_internal.h"
#include "ui/mobile/mobile_gamepad.h"
#include "ui/mobile/mobile_popup_screen.h"
#include "ui_mode.h"
#include "ui_debugger.h"
#include "ui_textselection.h"
#include "uiaccessors.h"
#include <at/atui/uimanager.h>
extern ATUIManager g_ATUIManager;
#include "accel_sdl3.h"
#include "inputmanager.h"
#include "input_pointer_sdl3.h"
#include "ui_testmode.h"
#include "ui_progress.h"
#include "ui_emuerror.h"
#include "ui_confirm_dialog.h"
#include "ui_virtual_keyboard.h"
#include "ui_frame_capture.h"
#include "ui_command_icons.h"
#include "display_sdl3_impl.h"
#include "simulator.h"
#include "hleprogramloader.h"
#include "cpu.h"
#include "simeventmanager.h"
#include "mediamanager.h"
#include "gtia.h"
#include "cartridge.h"
#include "cassette.h"
#include "disk.h"
#include "diskinterface.h"
#include <at/atio/diskimage.h>
#include <at/atui/uicommandmanager.h>
#include "debugger.h"
#include <algorithm>
#include <memory>
#include "videowriter.h"
#include "oshelper.h"
#include <at/ataudio/pokey.h>
#include "uiconfirm.h"
#include "uicommondialogs.h"
#include "uikeyboard.h"
#include "uitypes.h"
#include "options.h"
#include "sapconverter.h"
#include "firmwaremanager.h"
#include "oshelper.h"
#include "resource.h"
#include "compatengine.h"
#include "compatdb.h"
#include "uicompat.h"
#include "logging.h"
#include <at/atcore/logging.h>
#include "ui_fonts.h"
#include "../gamelibrary/game_library.h"

// Configuration dialogs open within the visible canvas, including when
// their preferred desktop size exceeds the current window dimensions.
ImVec2 ATUIFitDialogSize(ImVec2 preferred) {
	const ImVec2 available = ImGui::GetMainViewport()->WorkSize;
	return ImVec2(
		std::min(preferred.x, std::max(1.0f, available.x - 32.0f)),
		std::min(preferred.y, std::max(1.0f, available.y - 32.0f)));
}

// Keep open search/profile dialogs reachable after leaving fullscreen or
// shrinking the main window. Call constraints before Begin, clamp after.
void ATUIConstrainDialogSize() {
	const ImVec2 maximum = ATUIFitDialogSize(ImVec2(100000, 100000));
	ImGui::SetNextWindowSizeConstraints(
		ImVec2(std::min(300.0f, maximum.x), std::min(180.0f, maximum.y)), maximum);
}

void ATUIClampDialogPosition() {
	const ImGuiViewport *viewport = ImGui::GetMainViewport();
	const ImVec2 size = ImGui::GetWindowSize();
	const ImVec2 pos = ImGui::GetWindowPos();
	const ImVec2 minimum(viewport->WorkPos.x + 16, viewport->WorkPos.y + 16);
	const ImVec2 maximum(std::max(minimum.x, viewport->WorkPos.x + viewport->WorkSize.x - size.x - 16),
		std::max(minimum.y, viewport->WorkPos.y + viewport->WorkSize.y - size.y - 16));
	ImGui::SetWindowPos(ImVec2(std::clamp(pos.x, minimum.x, maximum.x),
		std::clamp(pos.y, minimum.y, maximum.y)));
}

extern ATSimulator g_sim;
extern ATUIKeyboardOptions g_kbdOpts;

// Clipboard availability check — defined in win32_stubs.cpp (SDL3 bridge
// using SDL_HasClipboardText).  Used by the main-display right-click
// context menu to enable/disable the Paste item.
bool ATUIClipIsTextAvailable();

// Display backend accessor — ui_rewind.cpp and ui_screenfx.cpp use this
// to create preview textures.  Returns nullptr until the backend is wired.
static IDisplayBackend *s_pDisplayBackend = nullptr;
IDisplayBackend *ATUIGetDisplayBackend() { return s_pDisplayBackend; }
void ATUISetDisplayBackend(IDisplayBackend *backend) { s_pDisplayBackend = backend; }

// Recording functions (defined in ui_recording.cpp)
void ATUIStartAudioRecording(const wchar_t *path, bool raw);
void ATUIStartSAPRecording(const wchar_t *path);
void ATUIStartVideoRecording(const wchar_t *path, ATVideoEncoding encoding);
void ATUIStartVGMRecording(const wchar_t *path);

// =========================================================================
// Deferred action queue — thread-safe handoff from file dialog callbacks
//
// SDL3 file dialog callbacks may run on a background thread (platform-
// dependent).  All simulator mutations must happen on the main thread.
// Callbacks push VDStringW paths here; the main loop drains the queue
// each frame via ATUIPollDeferredActions().
// =========================================================================

#include <mutex>
#include <vector>

#if defined(__EMSCRIPTEN__)
// Read by the broker-mode "Starting…" overlay below.  Defined in
// wasm_bridge.cpp with extern "C" linkage so the WASM linker can bind
// the call site to the unmangled symbol the bridge emits — a plain C++
// extern declaration would be name-mangled.  These declarations must
// live at namespace scope: a function-body-local `extern "C"` is
// ill-formed in C++ and rejected by emcc.
extern "C" int  ATWasmIsStartingOverlayActive();
extern "C" void ATWasmSetStartingOverlay(int);
#endif

// ATDeferredActionType enum is now in ui_main.h

struct ATDeferredLoad;

struct ATDeferredAction {
	ATDeferredActionType type;
	VDStringW path;
	VDStringW path2;   // second path for two-file operations (SAP->EXE, tape analysis)
	vdfastvector<uint8> payload;
	int mInt = 0;
	uint32 mProfile = kATProfileId_Invalid;
	bool discardConfirmed = false;
	bool switchCheckpointHandled = false;
	bool profileApplied = false;
	bool closeGameLibrary = false;
	std::shared_ptr<ATDeferredLoad> load;
	// Explicit write mode for bridge mounts and Android Open with.
	// Other callers use the configured default.
	bool mbWriteModeOverride = false;
	ATMediaWriteMode mWriteMode = kATMediaWriteMode_RO;
};

// Own all parser/retry state across asynchronous confirmation dialogs. The
// image validated before a prompt is the exact image installed afterwards.
struct ATDeferredLoad {
	vdfastvector<uint8> captureBuffer;
	ATCartLoadContext cartCtx {};
	ATStateLoadContext stateCtx {};
	ATImageLoadContext ctx {};
	ATMediaLoadContext media;
	bool initialized = false;
	bool storageUnloaded = false;
	bool disableBasic = false;
	bool mapperSelected = false;
	bool awaitingDecision = false;
	int safetyCounter = 10;
	bool cancelled = false;
	std::unique_ptr<ATUIMediaSessionBackup> backup;
};

static std::vector<std::weak_ptr<ATDeferredLoad>> g_mediaLoads;

extern void ATUIReleaseGameplayInputsSDL3();

static bool RestoreMediaLoad(const std::shared_ptr<ATDeferredLoad>& load) {
	if (!load || !load->backup) return true;
	std::string error;
	const bool restored = load->backup->Restore(error);
	if (!restored) {
		LOG_ERROR("UI", "Cannot restore cancelled media load: %s", error.c_str());
		ATUIShowWarning(nullptr, L"Cannot restore previous session", VDTextU8ToW(error.c_str(), -1).c_str());
	}
	if (restored) ATUIReleaseGameplayInputsSDL3();
	load->backup.reset();
	return restored;
}

static void PreserveMediaLoad(const std::shared_ptr<ATDeferredLoad>& load) {
	if (load->backup) return;
	load->backup = std::make_unique<ATUIMediaSessionBackup>();
	std::string error;
	extern ATUIState g_uiState;
	if (!load->backup->Capture(g_sim, g_uiState, error)) {
		load->backup.reset();
		throw MyError("Cannot preserve current session: %s", error.c_str());
	}
	ATSettingsSetTemporaryProfileMode(true);
}

static std::mutex g_deferredMutex;
static std::vector<ATDeferredAction> g_deferredActions;

static void QueueDeferred(ATDeferredAction action) {
	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

namespace {
unsigned g_mediaConfirmationCount = 0;
struct MediaConfirmationLifetime {
	MediaConfirmationLifetime() { ++g_mediaConfirmationCount; }
	~MediaConfirmationLifetime() { --g_mediaConfirmationCount; }
};
void ShowMediaConfirmation(ATUIConfirmOptions opts) {
	auto lifetime = std::make_shared<MediaConfirmationLifetime>();
	auto wrap = [lifetime](std::function<void()> fn) {
		return [lifetime, fn = std::move(fn)] { if (fn) fn(); };
	};
	opts.group = 1;
	opts.onConfirm = wrap(std::move(opts.onConfirm));
	opts.onCancel = wrap(std::move(opts.onCancel));
	opts.onAlternate = wrap(std::move(opts.onAlternate));
	ATUIShowConfirm(std::move(opts));
}
}
bool ATUIIsMediaConfirmationActive() { return g_mediaConfirmationCount != 0; }

bool ATUICancelPendingMediaLoads() {
	bool restored = true;
	for (auto& entry : g_mediaLoads) {
		if (auto load = entry.lock()) {
			load->cancelled = true;
			restored = RestoreMediaLoad(load) && restored;
		}
	}
	g_mediaLoads.clear();
	ATUICancelCartridgeMapper();
	extern ATUIState g_uiState;
	g_uiState.showCartridgeMapper = false;
	g_cartMapperPending = false;
	ATUICancelConfirmations(1);
	return restored;
}

static vdfastvector<ATStorageId> GetDirtyStorageForLoad(uint32 mask, int unitFilter) {
	vdfastvector<ATStorageId> dirty;
	g_sim.GetDirtyStorage(dirty, mask);
	if (unitFilter >= 0) {
		dirty.erase(std::remove_if(dirty.begin(), dirty.end(), [unitFilter](ATStorageId id) {
			return (id & kATStorageId_UnitMask) != (uint32)unitFilter;
		}), dirty.end());
	}
	return dirty;
}

void ATUIConfirmDiscardStorage(uint32 mask, std::function<void()> proceed, int unitFilter,
	std::function<void()> cancelled) {
	auto dirty = GetDirtyStorageForLoad(mask, unitFilter);
	if (dirty.empty()) {
		proceed();
		return;
	}
	VDStringA message("The following modified items have not been saved:\n\n");
	for (const auto id : dirty) {
		const uint32 unit = id & kATStorageId_UnitMask;
		switch (id & kATStorageId_TypeMask) {
			case kATStorageId_Disk: message.append_sprintf("  Disk (D%u:)\n", unit + 1); break;
			case kATStorageId_Cartridge: message.append_sprintf("  Cartridge %u\n", unit + 1); break;
			case kATStorageId_Tape: message += "  Tape\n"; break;
			default: message += "  Device firmware\n"; break;
		}
	}
	message += "\nOK to discard?";
	ATUIConfirmOptions opts;
	opts.title = "Unsaved Items";
	opts.message = message.c_str();
	opts.destructive = true;
	opts.onConfirm = std::move(proceed);
	opts.onCancel = std::move(cancelled);
	ShowMediaConfirmation(std::move(opts));
}

// Tools result popup state
static bool g_showToolsResult = false;
static VDStringA g_toolsResultMessage;

const char *ATUIGetToolsResultMessage() {
	return g_showToolsResult ? g_toolsResultMessage.c_str() : "";
}

// Export ROM Set confirmation state
static bool g_showExportROMOverwrite = false;
static VDStringW g_exportROMPath;

// Forward declarations for tools
static void ATUIDoExportROMSet(const VDStringW &targetDir);

void ATUIPushDeferred(ATDeferredActionType type, const char *utf8path, int extra) {
	ATDeferredAction action;
	action.type = type;
	action.path = VDTextU8ToW(utf8path, -1);
	action.mInt = extra;

	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

void ATUIPushDeferredMount(const char *utf8path, int drive, const ATMediaWriteMode *writeMode) {
	ATDeferredAction action;
	action.type = kATDeferred_AttachDisk;
	action.path = VDTextU8ToW(utf8path, -1);
	action.mInt = drive;
	if (writeMode) {
		action.mbWriteModeOverride = true;
		action.mWriteMode = *writeMode;
	}

	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

#ifdef __ANDROID__
void ATUIBootAndroidMedia(const char *path) {
	extern ATOptions g_ATOptions;
	ATDeferredAction action;
	action.type = kATDeferred_BootImage;
	action.path = VDTextU8ToW(path, -1);
	action.mbWriteModeOverride = true;
	// Open with is a read of the original. Disk writes can be virtual or
	// explicitly saved, without a persistent working copy of the input.
	action.mWriteMode = static_cast<ATMediaWriteMode>(
		g_ATOptions.mDefaultWriteMode & ~kATMediaWriteMode_AutoFlush);
	QueueDeferred(std::move(action));
}
#endif

bool ATUIConfirmUnavailableGame(const VDStringW& path) {
	auto *library = GetGameLibrary();
	const int entry = library ? library->FindEntryByVariantPath(path) : -1;
	if (entry < 0 || ATGameMediaSourceAvailable(path.c_str()))
		return false;

	VDStringA message = VDTextWToU8(library->GetEntries()[entry].mDisplayName);
	message += "\n\n";
	message += ATGameMediaSourceLabel(path);
	message += "\n\nThe game file is unavailable. "
		"If it was moved or access changed, reopen it from its current location.";
	ATUIConfirmOptions options;
	options.title = "Game file unavailable";
	options.message = message.c_str();
	options.confirmLabel = "Remove from Library";
	options.cancelLabel = "Keep in Library";
	options.destructive = true;
	options.stackedButtons = true;
	if (ATUIIsGamingMode())
		options.buttonHeight = ATTouchDp(40.0f);
	options.onConfirm = [path] {
		if (ATMobileUI_GetStartupGame() == path && !ATMobileUI_ClearSuspendState()) {
			ATTouchPushFeedback("Could not remove from Library",
				"Altirra could not update the startup checkpoint selection.",
				ATTouchToastSeverity::Warning);
			return;
		}
		if (auto *library = GetGameLibrary(); library && library->RemoveVariant(path))
			GameBrowser_Invalidate();
	};
	ShowMediaConfirmation(std::move(options));
	return true;
}

void ATUIBootWithProfile(const char *utf8path, uint32 profile,
	bool closeGameLibrary)
{
	ATDeferredAction action;
	action.type = kATDeferred_BootImage;
	action.path = VDTextU8ToW(utf8path, -1);
	action.mProfile = profile;
	action.closeGameLibrary = closeGameLibrary;
	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

void ATUIAttachDiskImage(const char *utf8path, int drive, bool discardConfirmed) {
	ATDeferredAction action;
	action.type = kATDeferred_AttachDisk;
	action.path = VDTextU8ToW(utf8path, -1);
	action.mInt = drive;
	action.discardConfirmed = discardConfirmed;
	QueueDeferred(std::move(action));
}

void ATUIBootProgramData(const char *utf8origin, const void *data, size_t size) {
	if (!data || !size || size > UINT32_MAX)
		return;
	ATDeferredAction action;
	action.type = kATDeferred_BootProgramData;
	action.path = VDTextU8ToW(utf8origin, -1);
	const uint8 *src = static_cast<const uint8 *>(data);
	action.payload.assign(src, src + size);
	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

void ATUIPushDeferred2(ATDeferredActionType type, const char *utf8path1, const char *utf8path2) {
	ATDeferredAction action;
	action.type = type;
	action.path = VDTextU8ToW(utf8path1, -1);
	action.path2 = VDTextU8ToW(utf8path2, -1);

	std::lock_guard<std::mutex> lock(g_deferredMutex);
	g_deferredActions.push_back(std::move(action));
}

// Export ROM Set implementation — writes internal ROMs to a user-selected folder.
static void ATUIDoExportROMSet(const VDStringW &targetDir) {
	static const struct {
		ATFirmwareId mId;
		const wchar_t *mpFilename;
	} kOutputs[] = {
		{ kATFirmwareId_Invalid,       L"readme.html" },
		{ kATFirmwareId_Basic_ATBasic, L"atbasic.rom" },
		{ kATFirmwareId_Kernel_LLE,    L"altirraos-800.rom" },
		{ kATFirmwareId_Kernel_LLEXL,  L"altirraos-xl.rom" },
		{ kATFirmwareId_Kernel_816,    L"altirraos-816.rom" },
		{ kATFirmwareId_5200_LLE,      L"altirraos-5200.rom" },
	};

	vdfastvector<uint8> buf;

	try {
		for (auto &&out : kOutputs) {
			if (out.mId == kATFirmwareId_Invalid)
				ATLoadMiscResource(IDR_ROMSETREADME, buf);
			else
				ATLoadInternalFirmware(out.mId, nullptr, 0, 0, nullptr, nullptr, &buf);

			VDFile f(VDMakePath(targetDir, VDStringSpanW(out.mpFilename)).c_str(),
				nsVDFile::kWrite | nsVDFile::kCreateAlways | nsVDFile::kSequential);
			f.write(buf.data(), (long)buf.size());
		}

		g_toolsResultMessage = "ROM set successfully exported.";
		g_showToolsResult = true;
	} catch (const MyError &e) {
		g_toolsResultMessage = VDStringA("Export failed: ") + e.c_str();
		g_showToolsResult = true;
	}
}

// Called from main loop each frame — processes deferred file dialog results.
void ATUIPollDeferredActions();

// g_cartMapperPending and cartridge mapper dialog are in ui_cartmapper.cpp

// =========================================================================
// Save Frame state — file path set by dialog callback, consumed by render
// =========================================================================
std::mutex g_saveFrameMutex;
VDStringA g_saveFramePath;

bool g_copyFrameRequested = false;
static bool g_copyFrameTrueAspect = false;
bool g_saveFrameTrueAspect = false;
// Deferred clipboard capture: set when g_copyFrameRequested is consumed,
// cleared and captured at the start of the NEXT frame before ImGui renders.
static bool g_copyFramePending = false;
ATUIDragDropState g_dragDropState;

static bool ATUIPathFilenameHasExtension(const char *path) {
	if (!path)
		return false;

	const char *lastSep = path;
	for (const char *p = path; *p; ++p) {
		if (*p == '/' || *p == '\\')
			lastSep = p + 1;
	}

	return strchr(lastSep, '.') != nullptr;
}

void ATUISaveFrameCallback(void *, const char * const *filelist, int) {
	if (!filelist || !filelist[0]) return;
	std::lock_guard<std::mutex> lock(g_saveFrameMutex);
	g_saveFramePath = filelist[0];
	if (!ATUIPathFilenameHasExtension(g_saveFramePath.c_str()))
		g_saveFramePath += ".png";
}

void ATUIRequestCopyFrame(bool trueAspect) {
	g_copyFrameTrueAspect = trueAspect;
	g_copyFrameRequested = true;
}
// =========================================================================
// Deferred action execution (main thread only)
// =========================================================================

static bool CheckpointBeforeGameSwitch(ATDeferredAction &action) {
	extern ATMobileUIState g_mobileState;
	if (action.switchCheckpointHandled || !ATUIIsGamingMode()
		|| !g_mobileState.autoSaveOnGameSwitch || !g_mobileState.gameLoaded)
		return true;
	const bool continuing = action.type == kATDeferred_ContinueGame;
	if (!continuing && action.type != kATDeferred_BootImage
		&& action.type != kATDeferred_BootProgramData) {
		return true;
	}

	const auto &currentGame = ATGetLastBootMediaPathSDL3();
	if (currentGame.empty() || currentGame == action.path)
		return true;
	if (continuing && (!ATMobileUI_HasCheckpoint(action.path)
		|| !ATGameMediaSourceAvailable(action.path.c_str())))
		return true;
	// A direct boot of a ZIP may resolve to the already active member.
	// Explicit member paths still distinguish separate games in the archive.
	VDStringW archivePath;
	if (action.type == kATDeferred_BootImage
		&& !wcsncmp(currentGame.c_str(), L"zip://", 6)
		&& ATVFSExtractFilePath(currentGame.c_str(), &archivePath)
		&& action.path == archivePath)
		return true;

	action.switchCheckpointHandled = true;
	std::string error;
	if (ATMobileUI_SaveSwitchCheckpoint(g_sim, g_mobileState, error)) {
		ATTouchPushFeedback("Checkpoint saved",
			"Continue will pick up from here in the previous game.",
			ATTouchToastSeverity::Success);
		return true;
	}

	error += "\n\nSwitch games without saving the current progress?";
	ATUIConfirmOptions options;
	options.title = "Could not save checkpoint";
	options.message = error.c_str();
	options.confirmLabel = "Switch without saving";
	options.destructive = true;
	options.stackedButtons = true;
	options.buttonHeight = ATTouchDp(40.0f);
	options.onConfirm = [action] { QueueDeferred(action); };
	ShowMediaConfirmation(std::move(options));
	return false;
}

void ATUIPollDeferredActions() {
	ATUIPollFileDialogCompletions();
	ATUIPollMediaURLDownload();
	ATUIPollLibraryURLImport();
	ATUIPollFujiNet();
	std::vector<ATDeferredAction> actions;
	{
		std::lock_guard<std::mutex> lock(g_deferredMutex);
		actions.swap(g_deferredActions);
	}

	for (auto& a : actions) {
		if (a.load && a.load->cancelled) continue;
		if (ATUIIsMediaConfirmationActive()
			&& a.type < kATDeferred_NetplayHostSnapshot) {
			QueueDeferred(a);
			continue;
		}
#ifdef ALTIRRA_NETPLAY_ENABLED
		const bool changesMedia = a.type == kATDeferred_BootImage
			|| a.type == kATDeferred_BootProgramData || a.type == kATDeferred_OpenImage
			|| a.type == kATDeferred_LoadState || a.type == kATDeferred_ContinueGame
			|| a.type == kATDeferred_AttachCartridge
			|| a.type == kATDeferred_AttachSecondaryCartridge || a.type == kATDeferred_DetachCartridge
			|| a.type == kATDeferred_NewCartridge || a.type == kATDeferred_BasicCartridge
			|| a.type == kATDeferred_AttachDisk || a.type == kATDeferred_MountFolder
			|| a.type == kATDeferred_NewCassette || a.type == kATDeferred_LoadCassette
			|| a.type == kATDeferred_UnloadCassette;
		if (changesMedia && ATNetplayGlue::IsSessionEngaged()) continue;
#endif
		try {
			// Download before selecting a profile or acquiring a media transaction.
			// Failed/cancelled downloads must leave the live session untouched;
			// the completed file re-enters this loader with its selected profile.
			if ((a.type == kATDeferred_BootImage || a.type == kATDeferred_OpenImage)
				&& ATMediaURL::IsURL(VDTextWToU8(a.path).c_str())) {
				ATUIStartMediaURLDownload(VDTextWToU8(a.path).c_str(),
					a.type == kATDeferred_BootImage, a.mProfile);
				continue;
			}
			if (((a.type == kATDeferred_BootImage && !a.load)
				|| a.type == kATDeferred_ContinueGame) && ATUIConfirmUnavailableGame(a.path))
				continue;
			if (!CheckpointBeforeGameSwitch(a))
				continue;

			uint32 discardMask = 0;
			int discardUnit = -1;
			if (a.type == kATDeferred_ContinueGame)
				discardMask = kATStorageTypeMask_All;
			else if (a.type == kATDeferred_BootImage || a.type == kATDeferred_BootProgramData)
				discardMask = ATUIGetBootUnloadStorageMask();
			else if (a.type == kATDeferred_AttachCartridge
				|| a.type == kATDeferred_AttachSecondaryCartridge
				|| a.type == kATDeferred_DetachCartridge
				|| a.type == kATDeferred_NewCartridge || a.type == kATDeferred_BasicCartridge) {
				discardMask = kATStorageTypeMask_Cartridge;
				discardUnit = a.type == kATDeferred_AttachSecondaryCartridge ? 1
					: a.type == kATDeferred_DetachCartridge ? a.mInt : 0;
			}
			else if (a.type == kATDeferred_AttachDisk && a.mInt >= 0 && a.mInt < 15) {
				discardMask = kATStorageTypeMask_Disk;
				discardUnit = a.mInt;
			}
			else if (a.type == kATDeferred_NewCassette || a.type == kATDeferred_UnloadCassette || a.type == kATDeferred_LoadCassette)
				discardMask = kATStorageTypeMask_Tape;
			if (discardMask && !a.discardConfirmed) {
				a.discardConfirmed = true;
				if (!GetDirtyStorageForLoad(discardMask, discardUnit).empty()) {
					ATUIConfirmDiscardStorage(discardMask,
						[a] { QueueDeferred(a); }, discardUnit);
					continue;
				}
			}
			switch (a.type) {
			case kATDeferred_ContinueGame: {
				extern ATMobileUIState g_mobileState;
				std::string error;
				if (!ATMobileUI_ContinueGame(g_sim, g_mobileState, a.path, false, error))
					ATMobileUI_ShowInfoModal("Could not continue", error.c_str());
				break;
			}

			case kATDeferred_BootImage:
			case kATDeferred_BootProgramData:
			case kATDeferred_OpenImage:
			case kATDeferred_LoadState: {
				// Windows DoLoadStream retry flow (main.cpp:1186-1369).
				// Fork safety extension: parse before unloading current media.
				// 1. Parse the image before unloading storage for boot
				// 2. Load with retry loop for hardware mode switching, BASIC conflicts
				// 3. Cold reset (boot only)
				// 4. Check compatibility
				// 5. Resume

				extern ATOptions g_ATOptions;

#ifdef ALTIRRA_NETPLAY_ENABLED
				// Block File→Boot Image / File→Open Image (and the
				// underlying drag-and-drop / mobile file-browser
				// paths that fire the same deferred actions) once a
				// peer is actively engaging — Handshaking onward —
				// because loading a new image then would UnloadAll +
				// Load + ColdReset on this peer only, instantly
				// desyncing.  The netplay-internal boot path uses
				// kATDeferred_NetplayHostBoot / NetplayJoinerApply so
				// it is unaffected.
				//
				// We deliberately do NOT block while a host coord is
				// still in WaitingForJoiner — at that stage no peer
				// is involved, so the user can keep playing or
				// switch games freely until somebody connects.  Once
				// a peer arrives, the host's deferred chain re-loads
				// the offer's gamePath via kATDeferred_NetplayHostBoot,
				// so any locally-swapped image is harmlessly replaced.
				if (ATNetplayGlue::IsSessionEngaged()) {
					extern ATLogChannel g_ATLCNetplay;
					g_ATLCNetplay("blocked Boot/Open Image during "
						"netplay session");
					break;
				}
#endif

				if (!a.load) {
					a.load = std::make_shared<ATDeferredLoad>();
					g_mediaLoads.erase(std::remove_if(g_mediaLoads.begin(),
						g_mediaLoads.end(), [](const auto& weak) {
							return weak.expired();
						}), g_mediaLoads.end());
					g_mediaLoads.push_back(a.load);
				}
				if (a.mProfile != kATProfileId_Invalid && !a.profileApplied) {
					PreserveMediaLoad(a.load);
					ATUIActivateGameProfile(a.mProfile);
					a.profileApplied = true;
				}


				const bool boot = a.type == kATDeferred_BootImage ||
					a.type == kATDeferred_BootProgramData;
				const bool memoryProgram = a.type == kATDeferred_BootProgramData;

				if (!a.load) a.load = std::make_shared<ATDeferredLoad>();
				auto& captureBuffer = a.load->captureBuffer;
				auto& cartCtx = a.load->cartCtx;
				auto& stateCtx = a.load->stateCtx;
				auto& ctx = a.load->ctx;
				auto& mctx = a.load->media;
				auto& storageUnloaded = a.load->storageUnloaded;
				if (!a.load->initialized) {


					cartCtx.mbReturnOnUnknownMapper = true;
					cartCtx.mpCaptureBuffer = &captureBuffer;

					if (a.mInt > 0) {
						// Re-load with user-selected mapper (from mapper dialog)
						cartCtx.mbReturnOnUnknownMapper = false;
						cartCtx.mCartMapper = a.mInt;
						cartCtx.mpCaptureBuffer = nullptr;
					}



					ctx.mpCartLoadContext = &cartCtx;
					ctx.mpStateLoadContext = &stateCtx;
					if (memoryProgram)
						ctx.mLoadType = kATImageType_Program;
					else if (a.type == kATDeferred_LoadState)
						ctx.mLoadType = kATImageType_SaveState;

					// Build full ATMediaLoadContext with stop flags (matches Windows).
					//
					// Disk-state interception:  when the user's default write mode
					// is Real R/W, route the mount path through ATResolveDiskMount.
					// That helper substitutes a per-image working copy under
					// {configDir}/disk_state/<SHA256>/disk{ext} (lazily created on
					// first launch), so writes from games that save progress or
					// high scores persist across sessions WITHOUT touching the
					// source .atr.  The pristine source bytes are mirrored under
					// the same dir, keeping Game Library CRC32 / netplay handshake
					// / custom art keying stable forever.
					//
					// For all other write modes (RO, VRWSafe, VRW) and for non-disk
					// extensions (cart, tape, EXE), ATResolveDiskMount returns the
					// original path unchanged — no behavioural change there.
					//
					// We update `mOriginalPath` AND `mImageName` so the simulator's
					// downstream "where did this come from" reporting reflects the
					// path actually being read.  See disk_state.h for the full
					// rationale.

					mctx.mWriteMode = a.mbWriteModeOverride
						? a.mWriteMode : g_ATOptions.mDefaultWriteMode;
					VDStringW resolvedPath = memoryProgram ? a.path :
						ATResolveDiskMount(a.path.c_str(), mctx.mWriteMode);

					mctx.mOriginalPath = resolvedPath;
					mctx.mImageName = resolvedPath;
					mctx.mpStream = nullptr;
					mctx.mbStopOnModeIncompatibility = true;
					mctx.mbStopAfterImageLoaded = true;
					mctx.mbStopOnMemoryConflictBasic = true;
					mctx.mbStopOnIncompatibleDiskFormat = true;
					mctx.mpImageLoadContext = &ctx;
					a.load->initialized = true;
				}
				const uint8 emptyStreamByte = 0;
				const bool capturedCartridge = a.load->mapperSelected && !captureBuffer.empty();
				VDMemoryStream memoryStream(capturedCartridge ? captureBuffer.data()
					: memoryProgram ? a.payload.data() : &emptyStreamByte,
					capturedCartridge ? (uint32)captureBuffer.size() : memoryProgram ? (uint32)a.payload.size() : 0);
				mctx.mpStream = (memoryProgram || capturedCartridge) && !mctx.mpImage ? &memoryStream : nullptr;
				a.load->awaitingDecision = false;
				if (a.load->disableBasic) {
					PreserveMediaLoad(a.load);
					g_sim.SetBASICEnabled(false);
				}

				bool loadSuccess = false;
				bool suppressColdReset = false;

				// Retry loop matching Windows DoLoadStream (up to 10 retries)
				int& safetyCounter = a.load->safetyCounter;
				for (;;) {
					bool preflightConflict = false;
					if (mctx.mpImage && !mctx.mbStopAfterImageLoaded) {
						const auto type = mctx.mpImage->GetImageType();
						if (type == kATImageType_SaveState || type == kATImageType_SaveState2) PreserveMediaLoad(a.load);
						if (!a.discardConfirmed && (type == kATImageType_Cartridge
							|| type == kATImageType_Disk || type == kATImageType_VDisk || type == kATImageType_Tape)) {
							a.discardConfirmed = true;
							const uint32 mask = type == kATImageType_Cartridge ? kATStorageTypeMask_Cartridge
								: type == kATImageType_Tape ? kATStorageTypeMask_Tape : kATStorageTypeMask_Disk;
							ATUIConfirmDiscardStorage(mask, [a] { QueueDeferred(a); }, std::max(0, ctx.mLoadIndex), [a] { RestoreMediaLoad(a.load); });
							a.load->awaitingDecision = true;
							break;
						}
						mctx.mbMemoryConflictBasic = false;
						mctx.mbIncompatibleDiskFormat = false;
						if (type == kATImageType_Program && mctx.mbStopOnMemoryConflictBasic
							&& g_sim.IsBASICEnabled() && g_sim.SupportsInternalBasic()) {
							auto* image = vdpoly_cast<IATBlobImage*>(mctx.mpImage.get());
							vdfastvector<ATProgramBlock> blocks;
							ATParseProgramImage(image->GetBuffer(), image->GetSize(), blocks);
							preflightConflict = mctx.mbMemoryConflictBasic =
								ATCheckProgramOverlap(0xA000, 0x2000, blocks);
						} else if (type == kATImageType_Disk && mctx.mbStopOnIncompatibleDiskFormat) {
							auto* image = vdpoly_cast<IATDiskImage*>(mctx.mpImage.get());
							preflightConflict = mctx.mbIncompatibleDiskFormat =
								!g_sim.GetDiskInterface(std::max(0, ctx.mLoadIndex)).IsImageSupported(*image);
						}
						if (preflightConflict) {
							mctx.mbMode5200Required = mctx.mbModeComputerRequired = false;
						} else if (boot && !storageUnloaded
							&& type != kATImageType_SaveState && type != kATImageType_SaveState2) {
							// Do not destroy the old media until validation and
							// every user decision have completed. State loaders
							// restore their own media and must validate ROMs first.
							g_sim.UnloadAll(ATUIGetBootUnloadStorageMask());
							storageUnloaded = true;
						}
					}
					if (!preflightConflict && g_sim.Load(mctx)) {
						if (mctx.mpImage) ctx.mLoadType = mctx.mpImage->GetImageType();
						loadSuccess = true;
						break;
					}


					if (!--safetyCounter)
						break;

					const bool parsedOnly = mctx.mbStopAfterImageLoaded;
					if (parsedOnly) mctx.mbStopAfterImageLoaded = false;

					if (mctx.mbMode5200Required) {
						// Auto-switch to 5200 mode
						mctx.mbMode5200Required = false;
						if (g_sim.GetHardwareMode() != kATHardwareMode_5200) {
							PreserveMediaLoad(a.load);
							if (!ATUISwitchHardwareMode(nullptr, kATHardwareMode_5200, true))
								break;
							ATSettingsSetTemporaryProfileMode(true);
						}
						continue;
					} else if (mctx.mbModeComputerRequired) {
						// Auto-switch to computer mode (or just clear the flag and retry
						// if already in computer mode — Load() sets this flag whenever
						// mbStopAfterImageLoaded is true for non-cart images)
						mctx.mbModeComputerRequired = false;
						if (g_sim.GetHardwareMode() == kATHardwareMode_5200) {
							PreserveMediaLoad(a.load);
							if (!ATUISwitchHardwareMode(nullptr, kATHardwareMode_800XL, true))
								break;
							ATSettingsSetTemporaryProfileMode(true);
						}
						continue;
					} else if (mctx.mbMemoryConflictBasic) {
						ATUIConfirmOptions opts;
						opts.onCancel = [a] { RestoreMediaLoad(a.load); };
						opts.title = "Memory Conflict";
						opts.message = "The program being loaded overlaps internal BASIC and may not work with it enabled. Disable internal BASIC?";
						opts.confirmLabel = "Yes";
						opts.alternateLabel = "No";
						opts.destructive = true;
						opts.onConfirm = [a] {
							a.load->disableBasic = true;
							a.load->media.mbStopOnMemoryConflictBasic = false;
							QueueDeferred(a);
						};
						opts.onAlternate = [a] {
							a.load->media.mbStopOnMemoryConflictBasic = false;
							QueueDeferred(a);
						};
						a.load->awaitingDecision = true;
						ShowMediaConfirmation(std::move(opts));
						break;
					} else if (mctx.mbIncompatibleDiskFormat) {
						ATUIConfirmOptions opts;
						opts.onCancel = [a] { RestoreMediaLoad(a.load); };
						opts.title = "Incompatible Disk Format";
						opts.message = "The current disk drive model can't read the type of disk being inserted into it. Mount the disk anyway?";
						opts.destructive = true;
						opts.onConfirm = [a] {
							a.load->media.mbStopOnIncompatibleDiskFormat = false;
							QueueDeferred(a);
						};
						a.load->awaitingDecision = true;
						ShowMediaConfirmation(std::move(opts));
						break;
					} else if (stateCtx.mbKernelMismatchDetected && !stateCtx.mbAllowKernelMismatch) {
						ATUIConfirmOptions opts;
						opts.onCancel = [a] { RestoreMediaLoad(a.load); };
						opts.title = "Kernel ROM Mismatch";
						opts.message = "The currently loaded kernel ROM image doesn't match the one referenced by the saved state. This may cause the simulated program to fail when resumed. Proceed anyway?";
						opts.destructive = true;
						opts.onConfirm = [a] {
							a.load->stateCtx.mbAllowKernelMismatch = true;
							QueueDeferred(a);
						};
						a.load->awaitingDecision = true;
						ShowMediaConfirmation(std::move(opts));
						break;
					}

					// Preserve this transaction, parsed bytes and profile on mapper selection.
					if (ctx.mLoadType == kATImageType_Cartridge) {
						if (const int mapper = ATUIFindBootCartridgeMapper(cartCtx);
							mapper >= 0)
						{
							cartCtx.mbReturnOnUnknownMapper = false;
							cartCtx.mCartMapper = mapper;
							cartCtx.mpCaptureBuffer = nullptr;
							a.load->mapperSelected = true;
							mctx.mbStopAfterImageLoaded = true;
							continue;
						}

						auto lifetime = std::make_shared<MediaConfirmationLifetime>();
						a.load->awaitingDecision = true;
						ATUIOpenCartridgeMapperDialog(a.type, a.path, 0,
							boot, captureBuffer, cartCtx.mCartSize,
							[a, lifetime](int mode) mutable {
								a.load->cartCtx.mbReturnOnUnknownMapper = false;
								a.load->cartCtx.mCartMapper = mode;
								a.load->cartCtx.mpCaptureBuffer = nullptr;
								a.load->mapperSelected = true;
								// The unknown-mapper parse produced no image.
								// Parse the captured bytes with this mapper first,
								// then apply normal boot-unload/validation policy.
								a.load->media.mbStopAfterImageLoaded = true;
								QueueDeferred(a);
							}, [a, lifetime] { RestoreMediaLoad(a.load); });
						break;
					}

					if (parsedOnly && mctx.mpImage) continue;
					break;  // unknown failure
				}

				if (loadSuccess) {
					if (a.load->backup) {
						a.load->backup->Commit(a.mProfile != kATProfileId_Invalid
							&& ATUIIsGameProfileSession());
						a.load->backup.reset();
					}
					// Executables have no mounted-media object retaining their
					// path. Keep UI loads consistent with command-line loads so
					// per-game checkpoints can identify this session too.
					// Keep the selected member when the load resolved a ZIP.
					// For writable disks the library still uses the source,
					// never the disk_state working path.
					const VDStringW& bootSource = !wcsncmp(
						mctx.mOriginalPath.c_str(), L"zip://", 6)
						? mctx.mOriginalPath : a.path;
					if (ctx.mLoadType != kATImageType_SaveState
						&& ctx.mLoadType != kATImageType_SaveState2)
						ATSetLastBootMediaPathSDL3(bootSource);
					// URL downloads finish asynchronously while a gaming file
					// browser may still be open. Return to the emulated display
					// only after the image has actually loaded successfully.
					if (ATUIIsGamingMode()) {
						if (boot && ctx.mLoadType != kATImageType_SaveState
							&& ctx.mLoadType != kATImageType_SaveState2
							&& !ATMobileUI_ClearSuspendState())
							ATMobileUI_ShowInfoModal("Could not update recovery",
								"The previous startup checkpoint could not be retired.");
						extern ATMobileUIState g_mobileState;
						extern ATUIState g_uiState;
						if (g_mobileState.IsPauseMenuScreen())
							g_uiState.showVirtualKeyboard = false;
						g_mobileState.gameLoaded = true;
						g_mobileState.currentScreen = ATMobileUIScreen::None;
					}
					if (!memoryProgram && a.type != kATDeferred_LoadState)
						ATAddMRU(a.path.c_str());

					// Register the boot with the Game Library: record it
					// as the currently-playing file, bump its play
					// history, and — when the user has opted in — add it
					// to the library.
					//
					// Here rather than at each call site.  It used to be
					// invoked from exactly one place, the Gaming Mode file
					// browser, which meant "Add booted games to library
					// automatically" quietly did nothing for Desktop's
					// Boot Image, the command line, drag-and-drop or the
					// MRU list.  This is the one point every boot passes
					// through, and it runs only after the load actually
					// succeeded, so a file that failed to load no longer
					// gets an entry.
					if (a.type == kATDeferred_BootImage && !a.path.empty())
						GameBrowser_OnBootedGame(bootSource);
					if (a.closeGameLibrary) {
						extern ATUIState g_uiState;
						g_uiState.showGameLibrary = false;
					}

					// Save state loads suppress cold reset (matches Windows)
					if (ctx.mLoadType == kATImageType_SaveState || ctx.mLoadType == kATImageType_SaveState2)
						suppressColdReset = true;

					if (boot && !suppressColdReset)
						g_sim.ColdReset();

					// Check compatibility before resuming (matches Windows
					// modal dialog behavior — emulation stays paused while
					// the user decides what to do).
					bool compatIssue = false;
					try {
						vdvector<ATCompatFoundIssue> issues;
						auto *compatTitle = ATCompatCheck(issues);
						if (compatTitle) {
							g_compatWarningState.pTitle = compatTitle;
							g_compatWarningState.issues = std::move(issues);
							g_compatWarningState.ignoreThistitle = ATCompatIsTitleMuted(compatTitle);
							g_compatWarningState.ignoreAll = ATCompatIsAllMuted();
							g_compatCheckPending = true;
							compatIssue = true;
						}
					} catch (...) {
						// Compat check failure should not block boot
					}
					// Only resume for Boot Image (matches Windows — Open Image
					// does not resume; user may be paused to inspect media)
					if (!compatIssue && (boot || a.type == kATDeferred_LoadState))
						g_sim.Resume();
					if (ctx.mLoadType == kATImageType_SaveState && !stateCtx.mbPrivateStateLoaded) {
						ATUIShowWarning(nullptr, L"Altirra Warning", L"Detailed emulation state could not be loaded because it was produced by a different program version. Some glitches may appear in the simulation.");
					}
				}
				if (!loadSuccess && !a.load->awaitingDecision) RestoreMediaLoad(a.load);
				break;
			}
			case kATDeferred_NewCartridge:
			case kATDeferred_BasicCartridge:
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (ATNetplayGlue::IsSessionEngaged()) break;
#endif
				if (a.type == kATDeferred_BasicCartridge) g_sim.LoadCartridgeBASIC();
				else g_sim.LoadNewCartridge((ATCartridgeMode)a.mInt);
				if (ATUIIsResetNeeded(kATUIResetFlag_CartridgeChange)) g_sim.ColdReset();
				g_sim.Resume();
				break;
			case kATDeferred_NewCassette:
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (ATNetplayGlue::IsSessionEngaged()) break;
#endif
				g_sim.GetCassette().LoadNew();
				break;
			case kATDeferred_DetachCartridge:
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (ATNetplayGlue::IsSessionEngaged()) break;
#endif
				if (a.mInt == 0 && g_sim.GetHardwareMode() == kATHardwareMode_5200)
					g_sim.LoadCartridge5200Default();
				else
					g_sim.UnloadCartridge(a.mInt);
				if (ATUIIsResetNeeded(kATUIResetFlag_CartridgeChange)) g_sim.ColdReset();
				g_sim.Resume();
				break;
			case kATDeferred_UnloadCassette:
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (ATNetplayGlue::IsSessionEngaged()) break;
#endif
				g_sim.GetCassette().Unload();
				break;
			case kATDeferred_AttachCartridge:
			case kATDeferred_AttachSecondaryCartridge: {
				int slot = (a.type == kATDeferred_AttachSecondaryCartridge) ? 1 : 0;
				vdfastvector<uint8> captureBuffer;
				ATCartLoadContext ctx {};
				ctx.mbReturnOnUnknownMapper = true;
				ctx.mpCaptureBuffer = &captureBuffer;

				if (a.mInt > 0) {
					// Re-load with user-selected mapper (from mapper dialog)
					ctx.mbReturnOnUnknownMapper = false;
					ctx.mCartMapper = a.mInt;
					ctx.mpCaptureBuffer = nullptr;
				}

				bool loaded = g_sim.LoadCartridge(slot, a.path.c_str(), &ctx);
				if (!loaded && ctx.mLoadStatus == kATCartLoadStatus_UnknownMapper
					&& ctx.mFileSHA256) {
					const int mapper = ATCompatFindCartridgeMapper(*ctx.mFileSHA256);
					if (mapper >= 0) {
						ctx.mbReturnOnUnknownMapper = false;
						ctx.mCartMapper = mapper;
						ctx.mpCaptureBuffer = nullptr;
						loaded = g_sim.LoadCartridge(slot, a.path.c_str(), &ctx);
					}
				}

				if (loaded) {
					if (ATUIIsResetNeeded(kATUIResetFlag_CartridgeChange))
						g_sim.ColdReset();

					// Check compatibility before resuming
					bool compatIssue = false;
					try {
						vdvector<ATCompatFoundIssue> issues;
						auto *compatTitle = ATCompatCheck(issues);
						if (compatTitle) {
							g_compatWarningState.pTitle = compatTitle;
							g_compatWarningState.issues = std::move(issues);
							g_compatWarningState.ignoreThistitle = ATCompatIsTitleMuted(compatTitle);
							g_compatWarningState.ignoreAll = ATCompatIsAllMuted();
							g_compatCheckPending = true;
							compatIssue = true;
						}
					} catch (...) {
					}
					if (!compatIssue)
						g_sim.Resume();
				} else if (ctx.mLoadStatus == kATCartLoadStatus_UnknownMapper) {
					// Unknown mapper — show selection dialog
					ATUIOpenCartridgeMapperDialog(a.type, a.path, slot, true,
						captureBuffer, ctx.mCartSize);
				}
				break;
			}
			case kATDeferred_AttachDisk: {
				int idx = a.mInt;
				if (idx >= 0 && idx < 15) {
					ATDiskInterface& diskIf = g_sim.GetDiskInterface(idx);
					ATDiskEmulator& disk = g_sim.GetDiskDrive(idx);
					ATMediaWriteMode wm = a.mbWriteModeOverride
						? a.mWriteMode
						: (disk.IsEnabled() || diskIf.GetClientCount() > 1
							? diskIf.GetWriteMode() : g_ATOptions.mDefaultWriteMode);

					// Disk-state interception (see disk_state.h):  this
					// is the deferred "attach disk to D<N>" path that
					// the Disk Drives dialog and `kATDeferred_AttachDisk`
					// producers use.  For Real R/W mounts, route the
					// path through the helper so writes land in a
					// per-image working copy instead of the source .atr.
					// No-op for RO / VRWSafe / VRW.  MRU below records
					// the original path so the user sees what they
					// picked, not an internal disk_state path.
					VDStringW mountPath = ATResolveDiskMount(a.path.c_str(), wm);

					// Route through ATSimulator::Load to match Windows
					// (uidisk.cpp:1060-1065).  The 1-arg
					// ATDiskInterface::LoadDisk(path) path forwards
					// view->GetFileName() — a basename — as imagePath to
					// ATDiskImage::Load, which then trips diskimage.cpp:547
					// (`wcscmp(origPath, imagePath)` non-zero → mImageFormat
					// = None → IsUpdatable() false → every Flush falls back
					// to VRW and shows "remounted virtual read/write due to
					// write error").  ATSimulator::Load leaves mImageName
					// empty so ATLoadDiskImage receives imagePath = nullptr
					// and the check doesn't fire.  Load also applies the
					// IsUpdatable → AutoFlush mask, SetWriteMode, and drive
					// SetEnabled internally (simulator.cpp:2980-2998).
					ATImageLoadContext ctx;
					ctx.mLoadType  = kATImageType_Disk;
					ctx.mLoadIndex = idx;
					g_sim.Load(mountPath.c_str(), wm, &ctx);

					ATAddMRU(a.path.c_str());
				}
				break;
			}
			case kATDeferred_MountFolder: {
				const int idx = a.mInt & 0xff;


				if (idx >= 0 && idx < 15) {
					ATDiskInterface& diskIf = g_sim.GetDiskInterface(idx);
					diskIf.LoadDisk(a.path.c_str());

					ATDiskEmulator& disk = g_sim.GetDiskDrive(idx);
					if (diskIf.GetClientCount() < 2)
						disk.SetEnabled(true);

					VDStringA path8 = VDTextWToU8(a.path);
					LOG_INFO("UI", "Mounted folder on D%d: %s (%s)",
						idx + 1, path8.c_str(), "virtual disk");
				}
				break;
			}
			case kATDeferred_SelectVirtualFolder:
				ATUISetVirtualFolderPath(a.path.c_str(), a.mInt);
				break;
			case kATDeferred_SetCustomEffectPath:
				g_ATUIManager.SetCustomEffectPath(a.path.c_str(), false);
				break;
			case kATDeferred_SaveState:
				g_sim.SaveState(a.path.c_str());
				break;
			case kATDeferred_SaveCassette: {
				IATCassetteImage *image = g_sim.GetCassette().GetImage();
				if (image) {
					VDFileStream fs(a.path.c_str(), nsVDFile::kWrite | nsVDFile::kDenyAll | nsVDFile::kCreateAlways);
					ATSaveCassetteImageCAS(fs, image);
					g_sim.GetCassette().SetImagePersistent(a.path.c_str());
					g_sim.GetCassette().SetImageClean();
				}
				break;
			}
			case kATDeferred_ExportCassetteAudio: {
				IATCassetteImage *image = g_sim.GetCassette().GetImage();
				if (image) {
					VDFileStream f(a.path.c_str(), nsVDFile::kWrite | nsVDFile::kDenyAll | nsVDFile::kCreateAlways);
					ATSaveCassetteImageWAV(f, image);
					g_sim.GetCassette().SetImageClean();
				}
				break;
			}
			case kATDeferred_SaveCartridge: {
				ATCartridgeEmulator *cart = g_sim.GetCartridge(0);
				if (cart && cart->GetMode()) {
					VDStringA u8 = VDTextWToU8(a.path);
					const char *ext = strrchr(u8.c_str(), '.');
					bool includeHeader = true;
					if (ext && (strcasecmp(ext, ".bin") == 0 || strcasecmp(ext, ".rom") == 0))
						includeHeader = false;
					cart->Save(a.path.c_str(), includeHeader);
				}
				break;
			}
			case kATDeferred_SaveFirmware:
				g_sim.SaveStorage((ATStorageId)(kATStorageId_Firmware + a.mInt), a.path.c_str());
				break;
			case kATDeferred_LoadCassette:
				g_sim.GetCassette().Load(a.path.c_str());
				g_sim.GetCassette().Play();
				break;
			case kATDeferred_StartRecordRaw:
				ATUIStartAudioRecording(a.path.c_str(), true);
				break;
			case kATDeferred_StartRecordWAV:
				ATUIStartAudioRecording(a.path.c_str(), false);
				break;
			case kATDeferred_StartRecordSAP:
				ATUIStartSAPRecording(a.path.c_str());
				break;
			case kATDeferred_StartRecordVideo:
				ATUIStartVideoRecording(a.path.c_str(), (ATVideoEncoding)a.mInt);
				break;
			case kATDeferred_StartRecordVGM:
				ATUIStartVGMRecording(a.path.c_str());
				break;
			case kATDeferred_SetCompatDBPath: {
				extern ATOptions g_ATOptions;
				ATOptions prev(g_ATOptions);
				g_ATOptions.mCompatExternalDBPath = a.path;
				if (g_ATOptions != prev) {
					g_ATOptions.mbDirty = true;
					ATOptionsRunUpdateCallbacks(&prev);
					ATOptionsSave();
				}
				break;
			}
			case kATDeferred_ConvertSAPToEXE:
				ATConvertSAPToPlayer(a.path2.c_str(), a.path.c_str());
				g_toolsResultMessage = "SAP file successfully converted to executable.";
				g_showToolsResult = true;
				break;
			case kATDeferred_ExportROMSet: {
				// Check if any target files exist — show overwrite confirm if so
				static const wchar_t *kROMNames[] = {
					L"readme.html", L"atbasic.rom", L"altirraos-800.rom",
					L"altirraos-xl.rom", L"altirraos-816.rom", L"altirraos-5200.rom",
				};
				bool needConfirm = false;
				for (auto *name : kROMNames) {
					if (VDDoesPathExist(VDMakePath(a.path, VDStringSpanW(name)).c_str())) {
						needConfirm = true;
						break;
					}
				}
				if (needConfirm) {
					g_exportROMPath = a.path;
					g_showExportROMOverwrite = true;
				} else {
					ATUIDoExportROMSet(a.path);
				}
				break;
			}
			case kATDeferred_AnalyzeTapeDecode: {
				if (VDFileIsPathEqual(a.path.c_str(), a.path2.c_str()))
					throw MyError("The analysis file needs to be different from the source tape file.");

				VDFileStream f2(a.path2.c_str(), nsVDFile::kWrite | nsVDFile::kDenyAll | nsVDFile::kSequential | nsVDFile::kCreateAlways);
				ATCassetteLoadContext ctx;
				g_sim.GetCassette().GetLoadOptions(ctx);
				(void)ATLoadCassetteImage(a.path.c_str(), &f2, ctx);
				g_toolsResultMessage = "Tape analysis complete.";
				g_showToolsResult = true;
				break;
			}
#ifdef ALTIRRA_NETPLAY_ENABLED
			case kATDeferred_NetplayHostSnapshot: {
				// a.path carries the offer id.  Reads the game-file
				// bytes off disk and ships them via the existing
				// snapshot-chunk channel.  Name kept for history —
				// there is no savestate involved in v3.
				VDStringA u8OfferId = VDTextWToU8(a.path);
				ATNetplayUI::SubmitHostGameFileForGame(u8OfferId.c_str());
				break;
			}
			case kATDeferred_NetplayHostBoot: {
				// Netplay-only boot path.  v4 (canonical Session
				// Profile): we hand the per-game overrides to
				// ATNetplayProfile::BeginSession, which snapshots the
				// user's pre-session profile to disk, force-applies
				// the canonical fixed configuration (no devices, no
				// FP patch, etc.), sets the locked random seed, and
				// ColdResets.  The user's Altirra config on disk is
				// preserved across the session and restored on every
				// session-end path (clean Bye, peer disconnect, app
				// shutdown, even process crash via the lock-file
				// recovery in ATNetplayProfile::RecoverFromCrash).
				//
				// Unlike kATDeferred_BootImage, we carry two strings:
				//   a.path  = offer id (UTF-16 encoded UTF-8)
				//   a.path2 = game image path
				// so failures can be routed back to the specific offer
				// row via ATNetplayUI_HostBootFailed().
				extern ATOptions g_ATOptions;
				extern void ATNetplayUI_HostBootFailed(const char *,
					const char *);

				VDStringA gameIdU8 = VDTextWToU8(a.path);
				const VDStringW &imagePath = a.path2;

				if (imagePath.empty()) {
					ATNetplayUI_HostBootFailed(gameIdU8.c_str(),
						"internal: empty image path");
					break;
				}

				ATNetplayUI::HostedGame *hg =
					ATNetplayUI::FindHostedGame(std::string(gameIdU8.c_str()));
				if (!hg) {
					ATNetplayUI_HostBootFailed(gameIdU8.c_str(),
						"internal: hosted game vanished");
					break;
				}

				ATNetplayProfile::PerGameOverrides ov{};
				ov.hardwareMode  = (uint8_t)hg->config.hardwareMode;
				ov.memoryMode    = (uint8_t)hg->config.memoryMode;
				ov.videoStandard = (uint8_t)hg->config.videoStandard;
				ov.basicEnabled  = hg->config.basicEnabled ? 1 : 0;
				ov.kernelCRC32   = hg->config.kernelCRC32;
				ov.basicCRC32    = hg->config.basicCRC32;

				// Resolve "(default)" markers (CRC32 == 0) to the host's
				// actual installed default-kernel CRC32 — same call the
				// wire-builder (BuildBootConfig) made when the offer was
				// first opened.  Both calls are deterministic on the
				// same machine, so host's local sim ends up with the
				// same kernel as the wire's CRC, and the joiner's
				// BeginSession (which receives the resolved wire CRC)
				// also runs the explicit-CRC path.  Built-in kernels
				// shift CRC between Altirra releases, so re-resolving
				// here is also defensive against a firmware install /
				// upgrade that happened between offer-open and boot.
				ATNetplayProfile::ResolveDefaultFirmwareCRCs(ov);

				if (!ATNetplayProfile::BeginSession(ov)) {
					ATNetplayUI_HostBootFailed(gameIdU8.c_str(),
						"could not establish Online Play profile "
						"(missing firmware or settings flush failed)");
					break;
				}

				// Force-unload ALL pre-session media (disks, carts,
				// tape) before loading the netplay image.  The
				// canonical session profile guarantees deterministic
				// configuration but does NOT touch mounted media —
				// leaving the user's pre-session disk/cart/tape
				// loaded alongside the netplay image is a silent
				// desync source (each peer has different pre-session
				// media → different SIO traffic / cart-bus state /
				// hashing).  ATUIGetBootUnloadStorageMask() defaults
				// to 0 (= unload nothing) for normal Boot Image; for
				// netplay we need a clean slate every time.
				g_sim.UnloadAll(kATStorageTypeMask_All);

				ATCartLoadContext cartCtx {};
				cartCtx.mbReturnOnUnknownMapper = true;

				ATImageLoadContext imgCtx {};
				imgCtx.mpCartLoadContext = &cartCtx;

				ATMediaLoadContext mctx;
				// Route through ATResolveDiskCanonical so a host who has
				// previously played this game in Solo with Real R/W loads
				// the pristine bytes (`disk_state/<sha>/pristine{ext}`)
				// instead of their modified working copy.  Joiners always
				// load pristine via the canonical CRC32 lookup; the host
				// did NOT before this change — host's saved high scores
				// would silently desync the session because Lockstep
				// compares simulator state at frame 0 against bytes that
				// only existed on the host's side.
				//
				// For images that have never been RW-mounted there is no
				// pristine and the helper returns the original path
				// unchanged, so existing behaviour is preserved.
				VDStringW netplayPath = ATResolveDiskCanonical(
					imagePath.c_str());
				mctx.mOriginalPath = netplayPath;
				mctx.mImageName    = netplayPath;
				// Hardcode VRWSafe (= AllowWrite, no AutoFlush, no
				// AllowFormat) for netplay so host and joiner agree on
				// the write mode regardless of each user's per-machine
				// default.  Mismatch in write mode propagates straight
				// into the disk emulator's Get Status reply (DVSTAT[0]
				// bit 0x08 = write-protected) and desyncs lockstep on
				// the very first frame the OS reads it.  We deliberately
				// DON'T use RO (=0): on the host's load path RO breaks
				// boot trajectory at frame 0 while the joiner's load
				// path with the same RO value boots normally — root
				// cause of that asymmetry is still TBD, but VRWSafe
				// matches the historic g_ATOptions default and works
				// reliably on both sides.
				mctx.mWriteMode    = kATMediaWriteMode_VRWSafe;
				mctx.mbStopOnModeIncompatibility   = true;
				mctx.mbStopAfterImageLoaded        = true;
				mctx.mbStopOnMemoryConflictBasic   = true;
				mctx.mbStopOnIncompatibleDiskFormat = false;
				mctx.mpImageLoadContext            = &imgCtx;

				// v4: we no longer auto-switch hardware mode on
				// 5200/computer mismatch.  The canonical session
				// profile pins the hardware to the host's per-game
				// override; if the cart needs 5200, the host should
				// have set hardwareMode=5200 in the offer.  Mismatch
				// surfaces as a clean error so the host fixes the
				// offer before retrying.  We keep the BASIC-conflict
				// auto-disable because BASIC enable IS a per-game
				// override, so it's safe to flip the canonical input
				// for this session.
				bool loadSuccess = false;
				VDStringA failReason;
				int safety = 5;
				for (;;) {
					try {
						if (g_sim.Load(mctx)) {
							loadSuccess = true;
							break;
						}
					} catch (const MyError &e) {
						failReason = e.c_str();
						break;
					}

					if (!--safety) { failReason = "retry budget exhausted"; break; }

					if (mctx.mbStopAfterImageLoaded)
						mctx.mbStopAfterImageLoaded = false;

					// CAREFUL: simulator.cpp:2887 sets mbModeComputerRequired
					// = true whenever mbStopAfterImageLoaded fired, even when
					// the hardware mode is ALREADY computer mode (the flag is
					// overloaded with the early-stop signal).  Same kind of
					// false-positive can happen for cartridges via :2902.
					// Treat the flag as a real mismatch ONLY when the live
					// hardware mode disagrees; otherwise it's a spurious
					// flag from the early-stop checkpoint and we should just
					// continue retrying with mbStopAfterImageLoaded cleared.
					const ATHardwareMode liveHw = g_sim.GetHardwareMode();
					const bool liveIs5200 = (liveHw == kATHardwareMode_5200);

					if (mctx.mbMode5200Required && !liveIs5200) {
						failReason = "this game requires 5200 mode — set "
							"Hardware to 5200 in the hosted game and retry";
						break;
					} else if (mctx.mbModeComputerRequired && liveIs5200) {
						failReason = "this game requires computer mode — set "
							"Hardware to 800/800XL/130XE in the hosted game and retry";
						break;
					} else if (mctx.mbMode5200Required || mctx.mbModeComputerRequired) {
						// False positive — flag was set but hardware mode is
						// already correct.  Loop iterates again with
						// mbStopAfterImageLoaded cleared; the next Load goes
						// past the early-stop checkpoint and succeeds.
						continue;
					} else if (mctx.mbMemoryConflictBasic) {
						mctx.mbStopOnMemoryConflictBasic = false;
						mctx.mbMemoryConflictBasic       = false;
						g_sim.SetBASICEnabled(false);
						continue;
					} else if (mctx.mbIncompatibleDiskFormat) {
						mctx.mbIncompatibleDiskFormat       = false;
						mctx.mbStopOnIncompatibleDiskFormat = false;
						continue;
					}

					if (imgCtx.mLoadType == kATImageType_Cartridge)
						failReason = "cartridge mapper not recognised";
					else if (failReason.empty())
						failReason = "image could not be loaded";
					break;
				}

				if (!loadSuccess) {
					ATNetplayGlue::DisconnectActive();
					ATNetplayUI_HostBootFailed(gameIdU8.c_str(),
						failReason.empty()
						    ? "image could not be loaded"
						    : failReason.c_str());
					break;
				}

				// Register the loaded path with the netplay profile
				// system so EndSession can scrub it from the live
				// sim AND the user's saved MountedImages — preventing
				// the netplay image from auto-loading on next launch.
				ATNetplayProfile::RegisterSessionImage(imagePath.c_str());

				ATAddMRU(imagePath.c_str());
				g_sim.ColdReset();

				// v4 cold-boot: stay paused until lockstep engages.
				// The joiner does Load + ColdReset + Pause symmetrically,
				// so both peers are at "frame 0 post-ColdReset" when
				// lockstep entry Resumes them together in netplay_glue.
				// The HLE program loader's CPU trap at $01FE (if any)
				// fires inside lockstep on both peers at the same
				// emulated tick because the locked random seed
				// (kLockedRandomSeed) seeds mProgramLaunchDelay
				// deterministically.
				{
					extern ATLogChannel g_ATLCNetplay;
					VDStringA imgU8 = VDTextWToU8(imagePath);
					g_ATLCNetplay("host boot: \"%s\" loaded "
						"(hw=%d mem=%d vid=%d), paused at cold-reset "
						"for lockstep entry",
						imgU8.c_str(),
						(int)g_sim.GetHardwareMode(),
						(int)g_sim.GetMemoryMode(),
						(int)g_sim.GetVideoStandard());
				}
				g_sim.Pause();
				// Gaming Mode: mark the mobile state as "game loaded"
				// so that once Online Play's overlay dismisses on
				// Lockstepping, the emulator view shows up (mobile
				// router treats None+!gameLoaded as "redirect to the
				// Game Library").
				if (ATUIIsGamingMode()) {
					extern ATMobileUIState g_mobileState;
					g_mobileState.gameLoaded = true;
					g_mobileState.currentScreen = ATMobileUIScreen::None;
				}
				break;
			}
			case kATDeferred_NetplayJoinerApply: {
				// a.path is a local cache file containing the host's
				// game bytes.  v4 cold-boot path: hand the host's
				// per-game overrides to ATNetplayProfile::BeginSession
				// (which snapshots the user's profile + applies the
				// canonical fixed configuration), then UnloadAll +
				// Load + ColdReset + Pause + ack the coordinator.
				extern void ATNetplayUI_JoinerSnapshotApplied();
				extern void ATNetplayUI_JoinerSnapshotFailed(const char *);
				extern ATLogChannel g_ATLCNetplay;

				ATNetplayInput::AttachEventLogger();

				g_ATLCNetplay("joiner cold-boot: pre-state "
					"running=%d paused=%d hw=%d mem=%d vid=%d",
					g_sim.IsRunning() ? 1 : 0,
					g_sim.IsPaused()  ? 1 : 0,
					(int)g_sim.GetHardwareMode(),
					(int)g_sim.GetMemoryMode(),
					(int)g_sim.GetVideoStandard());

				auto netBoot = ATNetplayGlue::JoinBootConfig();

				// Backstop check for the canonical-profile mismatch
				// (the coordinator should already have rejected the
				// Welcome and we shouldn't even be here, but defend
				// against future flow changes).
				if (netBoot.canonicalProfileVersion !=
				    ATNetplayProfile::kCanonicalProfileVersion) {
					ATNetplayUI_JoinerSnapshotFailed(
						"Host is running a different Online Play "
						"profile version. Both peers must run a "
						"compatible Altirra release.");
					break;
				}

				ATNetplayProfile::PerGameOverrides ov{};
				ov.hardwareMode  = netBoot.hardwareMode;
				ov.memoryMode    = netBoot.memoryMode;
				ov.videoStandard = netBoot.videoStandard;
				ov.basicEnabled  = netBoot.basicEnabled;
				ov.kernelCRC32   = netBoot.kernelCRC32;
				ov.basicCRC32    = netBoot.basicCRC32;

				if (!ATNetplayProfile::BeginSession(ov)) {
					ATNetplayUI_JoinerSnapshotFailed(
						"could not establish Online Play profile "
						"(missing firmware or settings flush failed)");
					break;
				}

				// Force-unload ALL pre-session media (disks, carts,
				// tape).  ATUIGetBootUnloadStorageMask() defaults to
				// 0 (= unload nothing); for netplay we MUST wipe
				// every storage type so peer simulators are bit-
				// identical on first frame.  ATNetplayProfile::
				// EndSession brings the user's pre-session media +
				// devices back via the saved profile reload.
				g_sim.UnloadAll(kATStorageTypeMask_All);

				VDStringA reason;
				bool ok = false;
				try {
					ATImageLoadContext ctx {};
					// Match the host's hardcoded VRWSafe mount mode —
					// see ui_main.cpp host-boot block above for the
					// rationale.  Both peers MUST mount with the same
					// write mode or DVSTAT[0] diverges at frame 0–13.
					if (g_sim.Load(a.path.c_str(),
					        kATMediaWriteMode_VRWSafe, &ctx)) {
						// Register loaded path so EndSession scrubs
						// it from the user's saved MountedImages —
						// no auto-load on next launch.
						ATNetplayProfile::RegisterSessionImage(
							a.path.c_str());
						g_sim.ColdReset();
						// Stay paused — lockstep entry in netplay_glue
						// Resumes both peers together, preventing any
						// free-run drift between ColdReset and the
						// first gated frame.
						g_sim.Pause();
						ATCPUEmulator &cpu = g_sim.GetCPU();
						g_ATLCNetplay("joiner cold-boot: OK "
							"hw=%d mem=%d vid=%d "
							"PC=%04X A=%02X X=%02X Y=%02X S=%02X P=%02X",
							(int)g_sim.GetHardwareMode(),
							(int)g_sim.GetMemoryMode(),
							(int)g_sim.GetVideoStandard(),
							(unsigned)cpu.GetInsnPC(),
							(unsigned)cpu.GetA(),
							(unsigned)cpu.GetX(),
							(unsigned)cpu.GetY(),
							(unsigned)cpu.GetS(),
							(unsigned)cpu.GetP());
						ok = true;
					} else {
						reason = "could not load the game file";
					}
				} catch (const MyError &e) {
					reason = e.c_str();
				} catch (...) {
					reason = "unknown error during cold-boot load";
				}

				if (ok) {
					// Gaming Mode: same as the host side — mark
					// mobile state as game-loaded so the emulator
					// view takes over once the Online Play overlay
					// dismisses on Lockstepping.
					if (ATUIIsGamingMode()) {
						extern ATMobileUIState g_mobileState;
						g_mobileState.gameLoaded = true;
						g_mobileState.currentScreen =
							ATMobileUIScreen::None;
					}
					ATNetplayUI_JoinerSnapshotApplied();
				} else {
					ATNetplayGlue::DisconnectActive();
					ATNetplayUI_JoinerSnapshotFailed(
						reason.empty() ? "cold-boot failed"
						               : reason.c_str());
				}
				break;
			}
#endif
			}
		} catch (const MyError& e) {
			RestoreMediaLoad(a.load);
			if (a.type == kATDeferred_BootImage
				&& ATUIConfirmUnavailableGame(a.path))
				continue;
			g_toolsResultMessage = VDStringA("Error: ") + e.c_str();
			g_showToolsResult = true;
		} catch (...) {
			RestoreMediaLoad(a.load);
			VDStringA u8 = VDTextWToU8(a.path);
			LOG_ERROR("UI", "Deferred action %d failed for: %s", a.type, u8.c_str());
		}
	}
}

// =========================================================================
// Theme / Style
// =========================================================================

static bool s_systemThemeIsDark = false;

static bool ResolveIsDark(ATUIThemeMode mode) {
	switch (mode) {
	case ATUIThemeMode::Light:  return false;
	case ATUIThemeMode::Dark:   return true;
	case ATUIThemeMode::System:
	default:                    return s_systemThemeIsDark;
	}
}

void ATUIApplyTheme() {
	bool dark = ResolveIsDark(g_ATOptions.mThemeMode);
	if (dark)
		ImGui::StyleColorsDark();
	else
		ImGui::StyleColorsLight();

	ImGuiStyle& style = ImGui::GetStyle();
	style.FrameRounding = 2.0f;
	// Empty fields and unchecked boxes must remain visibly interactive,
	// including on the nearly white surfaces in the light theme.
	style.FrameBorderSize = 1.0f;
	style.Colors[ImGuiCol_Border] = dark
		? ImVec4(0.38f, 0.42f, 0.48f, 1.0f)
		: ImVec4(0.55f, 0.59f, 0.65f, 1.0f);
	style.Colors[ImGuiCol_TextDisabled] = dark
		? ImVec4(0.64f, 0.68f, 0.74f, 1.0f)
		: ImVec4(0.40f, 0.44f, 0.50f, 1.0f);
	style.Colors[ImGuiCol_Button] = dark
		? ImVec4(0.20f, 0.24f, 0.29f, 1.0f)
		: ImVec4(0.88f, 0.90f, 0.93f, 1.0f);
	style.Colors[ImGuiCol_ButtonHovered] = dark
		? ImVec4(0.27f, 0.36f, 0.47f, 1.0f)
		: ImVec4(0.76f, 0.85f, 0.96f, 1.0f);
	style.Colors[ImGuiCol_ButtonActive] = dark
		? ImVec4(0.31f, 0.45f, 0.61f, 1.0f)
		: ImVec4(0.58f, 0.75f, 0.95f, 1.0f);
	style.WindowRounding = 4.0f;
	style.GrabRounding = 2.0f;

	float alpha = std::clamp(g_ATOptions.mUIAlpha, 0.2f, 1.0f);

	// ImGui's dark/light themes set WindowBg and PopupBg to alpha 0.94
	// so the desktop or content behind can bleed through slightly.  Most
	// other semi-transparent colors (FrameBg 0.54, TableRowBgAlt 0.06,
	// Button 0.40, Header 0.31, etc.) are intentionally designed as
	// overlay tints that blend with the surface beneath them inside the
	// window — forcing those to 1.0 breaks the look (e.g. alternating
	// table rows become solid white).
	//
	// At 100% opacity: override only the surface/container backgrounds
	// to alpha 1.0 so windows are fully opaque, but leave overlay tints
	// untouched.  Below 100%: use style.Alpha as a global multiplier.
	if (alpha >= 1.0f) {
		style.Alpha = 1.0f;
		style.Colors[ImGuiCol_WindowBg].w = 1.0f;
		style.Colors[ImGuiCol_PopupBg].w = 1.0f;
	} else {
		style.Alpha = alpha;
	}

	// Light theme tweaks: give a subtle grey tint to the window
	// background so it doesn't look flat-white and sterile.
	if (!dark) {
		style.Colors[ImGuiCol_WindowBg] = ImVec4(0.94f, 0.94f, 0.94f, alpha >= 1.0f ? 1.0f : 0.94f);
		style.Colors[ImGuiCol_MenuBarBg] = ImVec4(0.86f, 0.86f, 0.86f, 1.0f);
	}

	// Gamepad / keyboard focus ring.  ImGui's default NavHighlight is
	// barely visible against the Gaming-Mode palette on either theme, so
	// paint it with the palette's accent — this keeps the ring readable
	// and re-tunes automatically whenever the theme changes.  The ring
	// only appears after the first gamepad/keyboard nav event, so touch
	// users never see it.
	{
		uint32 nav = dark
			? IM_COL32(102, 180, 255, 255)   // cyan-blue on dark
			: IM_COL32( 28,  98, 196, 255);  // deep blue on light
		style.Colors[ImGuiCol_NavHighlight] = ImVec4(
			((nav >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f,
			((nav >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
			((nav >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f,
			1.0f);
	}
}

void ATUIUpdateSystemTheme() {
	SDL_SystemTheme sysTheme = SDL_GetSystemTheme();
	s_systemThemeIsDark = (sysTheme == SDL_SYSTEM_THEME_DARK);
}

bool ATUIIsDarkTheme() {
	return ResolveIsDark(g_ATOptions.mThemeMode);
}

// =========================================================================
// Init / Shutdown
// =========================================================================

static bool s_usingGLBackend = false;

#ifndef __ANDROID__
static SDL_Window *s_mainTextInputWindow = nullptr;
static SDL_Window *s_activeTextInputWindow = nullptr;

static void ATUIPlatformSetImeData(ImGuiContext *,
	ImGuiViewport *viewport,
	ImGuiPlatformImeData *data)
{
	SDL_Window *targetWindow = s_mainTextInputWindow;

	if (data->WantVisible && viewport->PlatformHandle) {
		const SDL_WindowID windowId =
			(SDL_WindowID)(intptr_t)viewport->PlatformHandle;
		if (SDL_Window *window = SDL_GetWindowFromID(windowId))
			targetWindow = window;
	}

	if (s_activeTextInputWindow != targetWindow) {
		if (s_activeTextInputWindow)
			SDL_StopTextInput(s_activeTextInputWindow);

		s_activeTextInputWindow = targetWindow;
	}

	if (!targetWindow)
		return;

	if (data->WantVisible) {
		SDL_Rect area;
		area.x = (int)(data->InputPos.x - viewport->Pos.x);
		area.y = (int)(data->InputPos.y - viewport->Pos.y
			+ data->InputLineHeight);
		area.w = 1;
		area.h = (int)data->InputLineHeight;
		SDL_SetTextInputArea(targetWindow, &area, 0);
	} else {
		// SDL_StopTextInput() used to cancel composition as a side effect.
		// Since desktop text input must remain active for the emulator,
		// explicitly dismiss any unfinished UI composition and discard its
		// stale candidate-window position when the ImGui field loses focus.
		SDL_ClearComposition(targetWindow);
		SDL_SetTextInputArea(targetWindow, nullptr, 0);
	}

	// Printable emulator keys use SDL_EVENT_TEXT_INPUT so keyboard-layout,
	// dead-key, AltGr, and IME translation stays identical to normal SDL
	// text entry. ImGui's stock SDL3 callback stops text input when its last
	// InputText loses focus, which otherwise leaves only raw keys such as
	// Enter working after leaving the debugger Console.
	if (!SDL_TextInputActive(targetWindow))
		SDL_StartTextInput(targetWindow);
}
#endif

bool ATUIInit(SDL_Window *window, IDisplayBackend *backend) {
	ATUIInitFileDialogs();
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();

	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

	// Store imgui.ini in user config directory alongside settings.ini
	{
		extern VDStringA ATGetConfigDir();
		static VDStringA s_imguiIniPath;
		s_imguiIniPath = ATGetConfigDir();
		s_imguiIniPath += "/altirrasdl_imgui.ini";
		io.IniFilename = s_imguiIniPath.c_str();
	}

	ATUIUpdateSystemTheme();
	ATUIApplyTheme();

	// Per-display content scale.  On mobile this is normally 2.0-3.0x for
	// finger-friendly text; on desktop it is 1.0 unless the user runs at a
	// scaled HiDPI resolution.  Used both for font pixel sizing and (on
	// mobile) for widget padding via ScaleAllSizes().
	float contentScale = 1.0f;
	{
		SDL_DisplayID displayID = SDL_GetDisplayForWindow(window);
		float cs = SDL_GetDisplayContentScale(displayID);
		if (cs >= 1.0f && cs <= 4.0f)
			contentScale = cs;
	}

	ATUIApplyModeStyle(contentScale);

	// Discover bundled TTFs, load persisted choices, and build the initial
	// font atlas.  Must run BEFORE the renderer backend is initialised so
	// the backend picks up our atlas on its first NewFrame instead of
	// shipping ProggyClean.
	// Fonts are rasterised at contentScale × logical-pt-size for crisp
	// glyphs on HiDPI, then scaled back to logical coordinates so they
	// appear at the intended point size.
	io.FontGlobalScale = 1.0f / contentScale;
	ATUIFontsInit(contentScale);

	s_pDisplayBackend = backend;

	if (backend->GetType() == DisplayBackendType::OpenGL) {
		s_usingGLBackend = true;
		auto *glBackend = static_cast<DisplayBackendGL *>(backend);
		if (!ImGui_ImplSDL3_InitForOpenGL(window, glBackend->GetGLContext())) {
			LOG_ERROR("UI", "ImGui SDL3/OpenGL init failed");
			return false;
		}
		// Pass the GLSL version that matches the active GL profile.
		// ImGui uses this string verbatim as the shader header, so it
		// must agree with the context — otherwise the ImGui draw shaders
		// either fail to compile or fall back to the wrong feature set.
		const char *imguiGlslVersion = (GLGetActiveProfile() == GLProfile::ES30)
			? "#version 300 es" : "#version 330 core";
		if (!ImGui_ImplOpenGL3_Init(imguiGlslVersion)) {
			LOG_ERROR("UI", "ImGui OpenGL3 init failed");
			return false;
		}
		LOG_INFO("UI", "ImGui initialized (%s, docking enabled)",
			GLGetActiveProfile() == GLProfile::ES30
				? "OpenGL ES 3.0" : "OpenGL 3.3 Core");
	} else {
		s_usingGLBackend = false;
		SDL_Renderer *renderer = backend->GetSDLRenderer();
		if (!ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) {
			LOG_ERROR("UI", "ImGui SDL3 init failed");
			return false;
		}
		if (!ImGui_ImplSDLRenderer3_Init(renderer)) {
			LOG_ERROR("UI", "ImGui SDLRenderer3 init failed");
			return false;
		}
		LOG_INFO("UI", "ImGui initialized (%s, docking enabled)",
			backend->GetType() == DisplayBackendType::SDLGPU
				? "SDL_GPU renderer" : "SDL_Renderer");
	}

#ifndef __ANDROID__
	// Desktop Altirra keeps cooked text input active for the emulated
	// keyboard even when no ImGui text widget is active. Take ownership of
	// the IME callback so ImGui can still move the candidate window without
	// disabling SDL_EVENT_TEXT_INPUT when focus returns to Display.
	// Android is intentionally excluded: persistent text input there can
	// show or re-show the system keyboard at startup and after rotation. Its
	// ABC virtual-keyboard control explicitly owns SDL text-input state.
	s_mainTextInputWindow = window;
	s_activeTextInputWindow = window;
	ImGui::GetPlatformIO().Platform_SetImeDataFn = ATUIPlatformSetImeData;
	if (!SDL_StartTextInput(window))
		LOG_WARN("UI", "SDL_StartTextInput failed: %s", SDL_GetError());
#endif

#ifdef ALTIRRA_NETPLAY_ENABLED
	ATNetplayUI_Initialize(window);
#endif

#if defined(__EMSCRIPTEN__)
	// Override ImGui's clipboard hook on WASM so ImGui::SetClipboardText
	// (used by Debug Log "Copy to clipboard", debugger console, trace
	// viewer, etc.) reaches the browser's real clipboard API.  SDL3's
	// WASM implementation is gated on a deprecated execCommand path
	// that no modern browser honours outside an <input> selection.
	// ATCopyTextToClipboard already does the right thing — wrap it.
	ImGui::GetPlatformIO().Platform_SetClipboardTextFn =
		[](ImGuiContext * /*ctx*/, const char *text) {
			ATCopyTextToClipboard(nullptr, text);
		};
	ImGui::GetPlatformIO().Platform_GetClipboardTextFn =
		[](ImGuiContext * /*ctx*/) -> const char * {
			// SDL still drives reads correctly on WASM (read uses the
			// async navigator API which works for in-tab selection
			// state); preserve the SDL backend's getter so paste keeps
			// working in InputText fields.
			static thread_local std::string s_buf;
			char *p = SDL_GetClipboardText();
			if (!p) { s_buf.clear(); return s_buf.c_str(); }
			s_buf.assign(p);
			SDL_free(p);
			return s_buf.c_str();
		};
#endif

	return true;
}

void ATUIShutdown() {
	ATUIShutdownFileDialogs();
	ATUICancelPendingMediaLoads();
	{ std::lock_guard<std::mutex> lock(g_deferredMutex); g_deferredActions.clear(); }
	ATUIShutdownMediaURLDownload();
	ATUIShutdownLibraryURLImport();
	ATUIShutdownFujiNet();
	ATUIShutdownDiskExplorers();
	ATUIShutdownDiskEditor();
	ATUIShutdownCartridgeExplorers();
	ATUIShutdownXEXExplorers();
#ifdef ALTIRRA_NETPLAY_ENABLED
	ATNetplayUI_Shutdown();
#endif
	ATCommandIcons::Shutdown();
	ATUIVirtualKeyboard_Shutdown();
	ATUIShutdownPaletteSolver();
	ATUIStopRecording();
	ATUIHelpShutdown();
#ifndef __ANDROID__
	if (s_activeTextInputWindow)
		SDL_StopTextInput(s_activeTextInputWindow);
	s_activeTextInputWindow = nullptr;
	s_mainTextInputWindow = nullptr;
#endif
	if (s_usingGLBackend) {
		ImGui_ImplOpenGL3_Shutdown();
	} else {
		ImGui_ImplSDLRenderer3_Shutdown();
	}
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
}

static bool IsMenuPopup(const ImGuiWindow *window) {
	if (!window || (window->Flags & ImGuiWindowFlags_Modal))
		return false;
	// BeginMenu windows have ChildMenu; root context popups acquire
	// menu columns when MenuItem renders. Combos do not acquire them.
	return (window->Flags & ImGuiWindowFlags_ChildMenu)
		|| window->DC.MenuColumns.TotalWidth > 0
		|| window->DC.MenuColumns.NextTotalWidth > 0;
}

bool ATUIProcessEvent(const SDL_Event *event) {
	if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST) {
		// Native menus dismiss on deactivation. Release ImGui menu pausing
		// too, without closing modal dialogs or unrelated combo popups.
		if (auto *context = ImGui::GetCurrentContext()) {
			for (int i = 0; i < context->OpenPopupStack.Size; ++i) {
				if (IsMenuPopup(context->OpenPopupStack[i].Window)) {
					ImGui::ClosePopupToLevel(i, false);
					break;
				}
			}
		}
	}
	// React to OS dark/light theme changes in real time
	if (event->type == SDL_EVENT_SYSTEM_THEME_CHANGED) {
		ATUIUpdateSystemTheme();
		if (g_ATOptions.mThemeMode == ATUIThemeMode::System)
			ATUIApplyTheme();
	}
	return ImGui_ImplSDL3_ProcessEvent(event);
}

bool ATUIIsMenuOpen() {
	if (ATMacMenuBarIsTracking())
		return true;
	ImGuiContext *context = ImGui::GetCurrentContext();
	if (!context)
		return false;
	for (const ImGuiPopupData& popup : context->OpenPopupStack) {
		if (IsMenuPopup(popup.Window))
			return true;
	}
	return false;
}

bool ATUIShouldPauseForMenus() {
#ifdef ALTIRRA_NETPLAY_ENABLED
	if (ATNetplayGlue::IsSessionEngaged())
		return false;
#endif
	return g_ATOptions.mbPauseDuringMenu && ATUIIsMenuOpen();
}

bool ATUIWantCaptureKeyboard() { return ImGui::GetIO().WantCaptureKeyboard; }
bool ATUIWantCaptureMouse() { return ImGui::GetIO().WantCaptureMouse; }
// =========================================================================
// Copy Frame to Clipboard (SDL3)
// =========================================================================

// Clipboard callbacks receive the SDL_Surface* via userdata, so each
// clipboard operation owns its own surface independently.  When SDL
// replaces the clipboard (e.g. a second Copy Frame), it calls the OLD
// cleanup callback with the OLD userdata, correctly freeing only the
// old surface.

static const void *ClipboardDataCallback(void *userdata, const char *mime_type, size_t *size) {
	// SDL3 does not free the returned data, so we cache it and free the
	// previous allocation on each call to avoid leaking.
	static void *s_cachedBmp = nullptr;

	SDL_Surface *surface = static_cast<SDL_Surface *>(userdata);

	// Callback with NULL mime_type means clipboard cleared — free cache.
	if (!mime_type) {
		SDL_free(s_cachedBmp);
		s_cachedBmp = nullptr;
		*size = 0;
		return nullptr;
	}

	if (!surface || strcmp(mime_type, "image/bmp") != 0) {
		*size = 0;
		return nullptr;
	}

	// Encode the surface as BMP into a dynamic memory stream
	SDL_IOStream *mem = SDL_IOFromDynamicMem();
	if (!mem) {
		*size = 0;
		return nullptr;
	}

	if (!SDL_SaveBMP_IO(surface, mem, false)) {
		SDL_CloseIO(mem);
		*size = 0;
		return nullptr;
	}

	Sint64 bmpSize = SDL_TellIO(mem);
	if (bmpSize <= 0) {
		SDL_CloseIO(mem);
		*size = 0;
		return nullptr;
	}

	SDL_SeekIO(mem, 0, SDL_IO_SEEK_SET);
	void *bmpData = SDL_malloc((size_t)bmpSize);
	if (!bmpData) {
		SDL_CloseIO(mem);
		*size = 0;
		return nullptr;
	}

	SDL_ReadIO(mem, bmpData, (size_t)bmpSize);
	SDL_CloseIO(mem);

	SDL_free(s_cachedBmp);
	s_cachedBmp = bmpData;

	*size = (size_t)bmpSize;
	return bmpData;
}

static void ClipboardCleanupCallback(void *userdata) {
	SDL_Surface *surface = static_cast<SDL_Surface *>(userdata);
	if (surface)
		SDL_DestroySurface(surface);
}

// Read the current framebuffer into an SDL_Surface (works for both backends).
static SDL_Surface *ReadFramebufferToSurface(IDisplayBackend *backend) {
	if (!backend)
		return nullptr;

	if (backend->GetType() != DisplayBackendType::OpenGL) {
		return SDL_RenderReadPixels(backend->GetSDLRenderer(), nullptr);
	}

	// GL path: read via IDisplayBackend::ReadPixels into an RGBA surface
	int w, h;
	SDL_GetWindowSizeInPixels(backend->GetWindow(), &w, &h);
	if (w <= 0 || h <= 0)
		return nullptr;

	// glReadPixels(GL_RGBA, GL_UNSIGNED_BYTE) writes bytes R,G,B,A in memory.
	// SDL_PIXELFORMAT_RGBA8888 on little-endian stores them A,B,G,R — wrong.
	// SDL_PIXELFORMAT_ABGR8888 stores them R,G,B,A — matches glReadPixels.
	SDL_Surface *surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ABGR8888);
	if (!surface)
		return nullptr;

	if (!backend->ReadPixels(surface->pixels, surface->pitch, 0, 0, w, h)) {
		SDL_DestroySurface(surface);
		return nullptr;
	}

	return surface;
}

SDL_Surface *ATUIReadFramebuffer() {
	return ReadFramebufferToSurface(ATUIGetDisplayBackend());
}

static SDL_Surface *CreateSurfaceFromFrame(const VDPixmap& px) {
	SDL_Surface *surface = SDL_CreateSurface(px.w, px.h, SDL_PIXELFORMAT_BGR24);
	if (!surface)
		return nullptr;

	VDPixmap dst {};
	dst.data = surface->pixels;
	dst.palette = nullptr;
	dst.w = surface->w;
	dst.h = surface->h;
	dst.pitch = surface->pitch;
	dst.format = nsVDPixmap::kPixFormat_RGB888;
	dst.data2 = nullptr;
	dst.pitch2 = 0;
	dst.data3 = nullptr;
	dst.pitch3 = 0;

	VDPixmapBlt(dst, px);
	return surface;
}

static void CopyFrameToClipboard(ATSimulator& sim, bool trueAspect) {
	VDPixmapBuffer frame;
	if (!ATUICaptureEmulatorFrame(sim,
		trueAspect ? ATUIFrameCaptureMode::TrueAspect : ATUIFrameCaptureMode::Display,
		frame))
	{
		LOG_ERROR("UI", "Copy frame: no emulator frame is available");
		return;
	}

	SDL_Surface *surface = CreateSurfaceFromFrame(frame);
	if (!surface) {
		LOG_ERROR("UI", "Copy frame: failed to create surface: %s", SDL_GetError());
		return;
	}

	// Pass surface as userdata — SDL owns its lifetime via the cleanup callback.
	// When SDL_SetClipboardData is called again, SDL calls the OLD cleanup
	// with the OLD userdata (old surface), then installs the new callbacks.
	const char *mimeTypes[] = { "image/bmp" };
	if (SDL_SetClipboardData(ClipboardDataCallback, ClipboardCleanupCallback, surface, mimeTypes, 1)) {
		LOG_INFO("UI", "Frame copied to clipboard");
	} else {
		LOG_ERROR("UI", "Failed to copy frame to clipboard: %s", SDL_GetError());
		SDL_DestroySurface(surface);
	}
}

// =========================================================================
// Status overlay
// =========================================================================

static void RenderStatusOverlay(ATSimulator &sim) {
	// Gaming Mode menus fill the screen. Status belongs to the running game.
	extern ATMobileUIState g_mobileState;
	if (ATUIIsGamingMode() && g_mobileState.currentScreen != ATMobileUIScreen::None)
		return;

	bool showFPS = ATUIGetShowFPS();
	bool showIndicators = ATUIGetDisplayIndicators();
	bool paused = sim.IsPaused() || ATUIIsFileDialogPaused();
	bool recording = ATUIIsRecording();

	// Check for any active drive or cassette activity
	bool hasDriveActivity = false;
	bool hasCassetteActivity = false;
	if (showIndicators) {
		for (int i = 0; i < 15; ++i) {
			auto& di = sim.GetDiskInterface(i);
			if (di.GetClientCount() > 0 && di.IsDiskLoaded()) {
				hasDriveActivity = true;
				break;
			}
		}
		hasCassetteActivity = (sim.GetCassette().GetImage() != nullptr);
	}

	if (!showFPS && !paused && !recording && !hasDriveActivity && !hasCassetteActivity)
		return;

	const ImGuiIO& io = ImGui::GetIO();
	ImGui::SetNextWindowPos(
		ImVec2(io.DisplaySize.x - 10.0f, io.DisplaySize.y - 10.0f),
		ImGuiCond_Always, ImVec2(1.0f, 1.0f));
	ImGui::SetNextWindowBgAlpha(0.5f);

	ImGuiWindowFlags flags =
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;

	if (ImGui::Begin("##StatusOverlay", nullptr, flags)) {
		bool needSep = false;

		if (showFPS) {
			float fps = ATUIGetMeasuredFPS();
			if (fps > 0.0f)
				ImGui::Text("%.0f FPS", fps);
			else
				ImGui::Text("%.0f FPS", io.Framerate);
			needSep = true;
		}
		if (paused) {
			if (needSep) ImGui::SameLine();
			ImGui::TextColored(ATUIColorWarningText(), "PAUSED");
			needSep = true;
		}
		if (recording) {
			if (needSep) ImGui::SameLine();
			bool recPaused = ATUIIsRecordingPaused();
			if (recPaused)
				ImGui::TextColored(ATUIColorWarningText(), "REC PAUSED");
			else
				ImGui::TextColored(ATUIColorDangerText(), "REC");
			needSep = true;
		}

		// Drive and cassette indicators
		if (showIndicators) {
			for (int i = 0; i < 15; ++i) {
				auto& di = sim.GetDiskInterface(i);
				if (di.GetClientCount() == 0 || !di.IsDiskLoaded())
					continue;

				if (needSep) ImGui::SameLine();
				ImGui::TextColored(ImVec4(0.5f, 0.8f, 0.5f, 1.0f), "D%d", i + 1);
				needSep = true;
			}

			// Cassette position indicator
			ATCassetteEmulator& cas = sim.GetCassette();
			if (cas.GetImage()) {
				if (needSep) ImGui::SameLine();

				float posSec = cas.GetPosition();
				int posMin = (int)(posSec / 60.0f);
				int posFrac = (int)fmodf(posSec, 60.0f);

				bool casActive = cas.IsPlayEnabled() || cas.IsRecordEnabled();
				ImVec4 casColor = casActive
					? ImVec4(0.2f, 1.0f, 0.2f, 1.0f)
					: ImVec4(0.5f, 0.5f, 0.5f, 1.0f);

				ImGui::TextColored(casColor, "C: %d:%02d", posMin, posFrac);
				needSep = true;
			}
		}
	}
	ImGui::End();
}

static bool ATUIQuickBarCommandAvailable(const char *command);

static bool ATUIQuickBarButton(const char *label, const char *iconName,
	const char *tooltip, const char *command, bool active = false)
{
	bool clicked = false;
	const bool available = ATUIQuickBarCommandAvailable(command);
	ATCommandIcons::Icon icon;
	const bool hasIcon = ATCommandIcons::Get(iconName, icon);

	if (active) {
		const ImVec4 activeColor = ATUIIsDarkTheme()
			? ImVec4(0.18f, 0.48f, 0.26f, 1.0f)
			: ImVec4(0.40f, 0.75f, 0.48f, 1.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, activeColor);
	}

	if (!available)
		ImGui::BeginDisabled();

	if (hasIcon) {
		const float buttonSize = floorf(ImGui::GetFrameHeight() * 1.22f);
		const ImVec4 buttonColor = active
			? ImVec4(0.07f, 0.24f, 0.12f, 1.0f)
			: ImVec4(0.045f, 0.050f, 0.055f, 1.0f);
		const ImVec4 hoverColor = active
			? ImVec4(0.10f, 0.32f, 0.17f, 1.0f)
			: ImVec4(0.10f, 0.11f, 0.12f, 1.0f);
		const ImVec4 pressedColor = active
			? ImVec4(0.13f, 0.40f, 0.21f, 1.0f)
			: ImVec4(0.15f, 0.16f, 0.17f, 1.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, buttonColor);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hoverColor);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, pressedColor);
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0, 0, 0, 0));
		if (ImGui::Button(label, ImVec2(buttonSize, buttonSize)))
			clicked = true;
		ImGui::PopStyleColor(5);

		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const ImVec2 itemMax = ImGui::GetItemRectMax();
		const float pad = floorf(buttonSize * 0.18f);
		ImGui::GetWindowDrawList()->AddImage(icon.mTexID,
			ImVec2(itemMin.x + pad, itemMin.y + pad),
			ImVec2(itemMax.x - pad, itemMax.y - pad),
			icon.mUV0, icon.mUV1,
			available ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110));
	} else {
		if (ImGui::Button(label))
			clicked = true;
	}

	if (!available)
		ImGui::EndDisabled();

	if (active)
		ImGui::PopStyleColor();

	if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
		if (command && *command)
			ImGui::SetTooltip("%s\nCommand: %s", tooltip, command);
		else
			ImGui::SetTooltip("%s", tooltip);
	}

	if (clicked && available) {
		if (command && *command)
			ATUIExecuteCommandStringAndShowErrors(command, nullptr);
	}

	return clicked;
}

static bool ATUIQuickBarCommandActive(const char *command) {
	const ATUICommand *cmd = ATUIGetCommandManager().GetCommand(command);
	if (!cmd || !cmd->mpStateFn)
		return false;

	return cmd->mpStateFn() != kATUICmdState_None;
}

static bool ATUIQuickBarCommandAvailable(const char *command) {
	if (!command || !*command)
		return true;

	const ATUICommand *cmd = ATUIGetCommandManager().GetCommand(command);
	return cmd && (!cmd->mpTestFn || cmd->mpTestFn());
}

static void ATUIQuickBarMenuCommand(const char *label, const char *command) {
	const bool available = ATUIQuickBarCommandAvailable(command);
	const bool active = ATUIQuickBarCommandActive(command);

	if (!available)
		ImGui::BeginDisabled();

	if (ImGui::MenuItem(label, nullptr, active) && available)
		ATUIExecuteCommandStringAndShowErrors(command, nullptr);

	if (!available)
		ImGui::EndDisabled();
}

static void ATUIQuickBarQuickMapButton() {
	const char *label = "QMap";
	const char *iconName = "controller_none";
	const char *tooltip = "Cycle Quick Map";
	const char *command = "Input.CycleQuickMaps";
	const bool joystickAvailable = ATUIQuickBarCommandAvailable("Input.SelectQuickMapJoystick");
	const bool paddleAvailable = ATUIQuickBarCommandAvailable("Input.SelectQuickMapPaddle");
	bool active = false;

	if (ATUIQuickBarCommandActive("Input.SelectQuickMapJoystick")) {
		label = "Joy";
		iconName = "controller_joystick";
		tooltip = "Quick Map: Joystick";
		command = paddleAvailable ? "Input.SelectQuickMapPaddle" : "Input.SelectQuickMapNone";
		active = true;
	} else if (ATUIQuickBarCommandActive("Input.SelectQuickMapPaddle")) {
		label = "Pdl";
		iconName = "controller_paddles";
		tooltip = "Quick Map: Paddle";
		command = "Input.SelectQuickMapNone";
		active = true;
	} else if (ATUIQuickBarCommandActive("Input.SelectQuickMapNone")) {
		label = "None";
		iconName = "controller_none";
		tooltip = "Quick Map: None";
		command = joystickAvailable ? "Input.SelectQuickMapJoystick" :
			paddleAvailable ? "Input.SelectQuickMapPaddle" :
			"Input.SelectQuickMapNone";
		active = true;
	}

	ATUIQuickBarButton(label, iconName, tooltip, command, active);
}

static void ATUIQuickBarVideoStandardButton() {
	const bool ntscActive = ATUIQuickBarCommandActive("Video.StandardNTSC");
	const bool palActive = ATUIQuickBarCommandActive("Video.StandardPAL");
	const char *label = ntscActive ? "NTSC" :
		palActive ? "PAL" :
		"Std";
	const char *iconName = ntscActive ? "60hz" :
		palActive ? "50hz" :
		"60hz";
	const char *tooltip = ntscActive ? "Video Standard: NTSC" :
		palActive ? "Video Standard: PAL" :
		"Video Standard: switch to NTSC";
	const char *command = ntscActive ?
		"Video.StandardPAL" :
		palActive ?
			"Video.StandardNTSC" :
			"Video.StandardNTSC";

	ATUIQuickBarButton(label, iconName, tooltip, command, ntscActive || palActive);
}

static void ATUIQuickBarViewButton(bool& viewPopupOpen) {
	const bool hasVBXE = g_sim.GetVBXE() != nullptr;
	const bool active =
		ATUIQuickBarCommandActive("Video.ArtifactingAuto") ||
		ATUIQuickBarCommandActive("Video.ArtifactingAutoHi") ||
		ATUIQuickBarCommandActive("Video.ToggleFrameBlending") ||
		ATUIQuickBarCommandActive("Video.ToggleScanlines") ||
		ATUIQuickBarCommandActive("View.ToggleFullScreen");

	if (ATUIQuickBarButton("View", "view", "View Options", nullptr, active))
		ImGui::OpenPopup("##QuickBarView");

	bool popupOpenThisFrame = false;
	if (ImGui::BeginPopup("##QuickBarView")) {
		popupOpenThisFrame = true;

		ATUIQuickBarMenuCommand("Artifacting Off", "Video.ArtifactingNone");
		ATUIQuickBarMenuCommand("Artifacting Low", "Video.ArtifactingAuto");
		ATUIQuickBarMenuCommand("Artifacting High", "Video.ArtifactingAutoHi");
		if (hasVBXE) {
			ImGui::PushTextWrapPos(ImGui::GetFontSize() * 18.0f);
			ImGui::TextDisabled("VBXE supports PAL standard artifacting only; high/NTSC modes are downgraded or unavailable.");
			ImGui::PopTextWrapPos();
		}

		ImGui::Separator();
		ATUIQuickBarMenuCommand("Frame Blending", "Video.ToggleFrameBlending");
		ATUIQuickBarMenuCommand("Scanlines", "Video.ToggleScanlines");

		ImGui::Separator();
		ATUIQuickBarMenuCommand("Overscan: OS Screen Only", "View.OverscanOSScreen");
		ATUIQuickBarMenuCommand("Overscan: Normal", "View.OverscanNormal");
		ATUIQuickBarMenuCommand("Overscan: Widescreen", "View.OverscanWidescreen");
		ATUIQuickBarMenuCommand("Overscan: Extended", "View.OverscanExtended");
		ATUIQuickBarMenuCommand("Overscan: Full", "View.OverscanFull");

		ImGui::Separator();
		ATUIQuickBarMenuCommand("Full Screen", "View.ToggleFullScreen");
		ImGui::EndPopup();
	}

	viewPopupOpen = popupOpenThisFrame;
}

static void ATUIQuickBarSameLine() {
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.55f);
}

bool ATUIIsDialogVisible(const ATUIState& state) {
	return ATUIIsGuidedJoystickSetupOpen() ||
		ATUIIsFileDialogPaused() || state.fileDialogPending ||
		state.showExitConfirm ||
		state.showSystemConfig ||
		state.showDiskManager ||
		state.showCassetteControl ||
		state.showAboutDialog ||
		state.showDebugLog ||
		state.showAdjustColors ||
		state.showDisplaySettings ||
		state.showCartridgeMapper ||
		state.showAudioOptions ||
		state.showInputMappings ||
		state.showInputSetup ||
		state.showProfiles ||
		state.showGlobalSearch ||
		state.showCommandLineHelp ||
		state.showChangeLog ||
		state.showCompatWarning ||
		state.showHelpContents ||
		state.showDiskExplorer ||
		state.showCartridgeExplorer ||
		state.showXEXExplorer ||
		state.showSetupWizard ||
		state.showKeyboardShortcuts ||
		state.showKeyboardCustomize ||
		state.showCompatDB ||
		state.showAdvancedConfig ||
		state.showCheater ||
		state.showLightPen ||
		state.showGameLibrary ||
		state.showRewind ||
		state.showTapeEditor ||
		state.showScreenEffects ||
		state.showCalibrate ||
		state.showCustomizeHud ||
		state.showVirtualKeyboard ||
		g_showFirmwareManager;
}

// Questions asked while a game loads own the whole Gaming Mode screen and
// all input, as their desktop windows would otherwise sit under the touch
// controls. Message sheets go first.
bool ATUIIsGamingLoadScreenActive() {
	extern ATUIState g_uiState;
	return ATUIIsGamingMode() && !ATMobileUI_HasDialog()
		&& (g_uiState.showCartridgeMapper || g_cartMapperPending
			|| g_uiState.showCompatWarning || g_compatCheckPending);
}

// Pick up dialogs requested by deferred actions.
static void OpenPendingLoadDialogs(ATSimulator &sim, ATUIState &state) {
	if (g_cartMapperPending) {
		state.showCartridgeMapper = true;
		g_cartMapperPending = false;
	}
	if (g_compatCheckPending) {
		g_compatCheckPending = false;
		ATUICheckCompatibility(sim, state);
	}
}

// Keep desktop windows that have a Gaming Mode screen out of Gaming Mode.
static void RouteDesktopWindowsToGamingMode(ATSimulator &sim, ATUIState &state) {
	extern ATMobileUIState g_mobileState;
	static bool s_wasGaming = ATUIIsGamingMode();
	const bool gaming = ATUIIsGamingMode();
	const bool entered = gaming && !s_wasGaming;
	s_wasGaming = gaming;
	if (!gaming)
		return;

	if (entered) {
		// Windows left open in Desktop Mode. Only those that apply changes
		// immediately are closed; editors with unsaved input stay.
		state.showSystemConfig = false;
		state.showDiskManager = false;
		state.showGameLibrary = false;
		state.showCassetteControl = false;
		state.showAboutDialog = false;
		state.showAdjustColors = false;
		state.showDisplaySettings = false;
		state.showAudioOptions = false;
		state.showGlobalSearch = false;
		state.showCommandLineHelp = false;
		state.showChangeLog = false;
		state.showHelpContents = false;
		state.showScreenEffects = false;
		state.showCalibrate = false;
		state.showCustomizeHud = false;
		return;
	}

	// Keyboard shortcuts and action search open the Gaming Mode screen.
	ATMobileUIScreen screen = ATMobileUIScreen::None;
	if (state.showDiskManager)
		screen = ATMobileUIScreen::DiskManager;
	else if (state.showGameLibrary)
		screen = ATMobileUIScreen::GameBrowser;
	else if (state.showAboutDialog) {
		screen = ATMobileUIScreen::About;
		s_aboutReturnScreen = ATMobileUIScreen::HamburgerMenu;
	}
	if (screen == ATMobileUIScreen::None)
		return;
	state.showDiskManager = false;
	state.showGameLibrary = false;
	state.showAboutDialog = false;
	// Enter through the menu, which pauses the game and restores its state.
	if (g_mobileState.currentScreen == ATMobileUIScreen::None)
		ATMobileUI_OpenMenu(sim, g_mobileState);
	g_mobileState.currentScreen = screen;
}

static void RenderDesktopQuickBar(const ATUIState& state) {
	static bool s_viewPopupOpen = false;

	if (!ATUIGetQuickBarEnabled()) {
		s_viewPopupOpen = false;
		return;
	}
	if (ATUIIsDialogVisible(state)) {
		s_viewPopupOpen = false;
		return;
	}
	if (ATUIDebuggerHasVisiblePanes()) {
		s_viewPopupOpen = false;
		return;
	}

	const ImGuiViewport *vp = ImGui::GetMainViewport();
	ImVec2 mouse;
	if (!ATTestModeGetMousePosOverride(mouse))
		mouse = ImGui::GetMousePos();
	const float triggerW = 180.0f;
	const float triggerH = 96.0f;

	static ImVec2 s_lastPos(0, 0);
	static ImVec2 s_lastSize(0, 0);

	const bool inTrigger =
		mouse.x >= vp->WorkPos.x + vp->WorkSize.x - triggerW &&
		mouse.y >= vp->WorkPos.y + vp->WorkSize.y - triggerH;
	const bool inLast =
		s_lastSize.x > 0.0f &&
		mouse.x >= s_lastPos.x - 8.0f &&
		mouse.y >= s_lastPos.y - 8.0f &&
		mouse.x <= s_lastPos.x + s_lastSize.x + 8.0f &&
		mouse.y <= s_lastPos.y + s_lastSize.y + 8.0f;

	if (!inTrigger && !inLast && !s_viewPopupOpen)
		return;

	const float statusClearance = 42.0f;
	ImGui::SetNextWindowPos(
		ImVec2(vp->WorkPos.x + vp->WorkSize.x - 10.0f,
			vp->WorkPos.y + vp->WorkSize.y - 10.0f - statusClearance),
		ImGuiCond_Always, ImVec2(1.0f, 1.0f));

	ImGuiWindowFlags flags =
		ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_AlwaysAutoResize |
		ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoScrollbar |
		ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_NoNav;

	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.010f, 0.012f, 0.014f, 0.94f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.004f, 0.005f, 0.006f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_BorderShadow, ImVec4(0, 0, 0, 0));

	if (ImGui::Begin("##DesktopQuickBar", nullptr, flags)) {
		// Matches the Windows quick-bar order, adapted to the SDL
		// command names and using tooltips as the accessible labels.
		ATUIQuickBarButton("Config", "configure", "Configure System", "System.Configure");
		ATUIQuickBarSameLine();
		// Keep the auto-hidden quick bar alive while the View popup is open.
		// Otherwise moving from the bar into the popup stops submitting the
		// popup's parent window, which makes ImGui close the popup.
		ATUIQuickBarViewButton(s_viewPopupOpen);
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Boot", "image_boot", "Boot Image", "File.BootImage");
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Open", "image_open", "Open Image", "File.OpenImage");
		ATUIQuickBarSameLine();
		const bool warpActive = ATUIQuickBarCommandActive("System.ToggleWarpSpeed");
		ATUIQuickBarButton("Warp", warpActive ? "speed_warp" : "speed_normal",
			"Warp Speed", "System.ToggleWarpSpeed", warpActive);
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Pause", "speed_pause", "Pause", "System.TogglePause", ATUIQuickBarCommandActive("System.TogglePause"));
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Slow", "speed_slow", "Slow Motion", "System.ToggleSlowMotion", ATUIQuickBarCommandActive("System.ToggleSlowMotion"));
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Cold", "cold_reset", "Cold Reset", "System.ColdReset");
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("Warm", "warm_reset", "Warm Reset", "System.WarmReset");
		ATUIQuickBarSameLine();
		ATUIQuickBarQuickMapButton();
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("C SIO", "sio_c_patch", "Cassette SIO Patch", "Cassette.ToggleSIOPatch", ATUIQuickBarCommandActive("Cassette.ToggleSIOPatch"));
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("D SIO", "sio_d_patch", "Disk SIO Patch", "Disk.ToggleSIOPatch", ATUIQuickBarCommandActive("Disk.ToggleSIOPatch"));
		ATUIQuickBarSameLine();
		ATUIQuickBarButton("BASIC", "basic", "Internal BASIC", "System.ToggleBASIC", ATUIQuickBarCommandActive("System.ToggleBASIC"));
		ATUIQuickBarSameLine();
		ATUIQuickBarVideoStandardButton();

		s_lastPos = ImGui::GetWindowPos();
		s_lastSize = ImGui::GetWindowSize();
	}
	ImGui::End();
	ImGui::PopStyleColor(3);
}

// =========================================================================
// Main display text selection — Windows parity for mouse-drag selection and
// right-click context menu on the Atari frame.
// =========================================================================
//
// Unlike the debugger Display pane (which hosts the Atari texture inside an
// ImGui window and handles selection there), the main display is drawn
// directly to the SDL framebuffer by the backend.  Mouse events still flow
// through ImGui (SDL events are forwarded to ImGui by ATUIProcessEvent()),
// so we can piggy-back on ImGui::IsMouseClicked()/IsMouseDown() for the
// drag and on OpenPopup()/BeginPopup() for the context menu.  The highlight
// overlay is drawn into the viewport background draw list so it appears
// above the Atari frame but below any ImGui window that opens on top.
//
// Mirrors Windows ATDisplayPane::OnDisplayContextMenu() (uidisplay.cpp:1949)
// and IDR_DISPLAY_CONTEXT_MENU (Altirra.rc:239).

void ATUIRenderMainDisplayTextSelection() {
	// When the debugger is open the main display is not drawn; the debugger
	// Display pane renders its own Atari texture and runs its own selection
	// handler inside that window.  Skip here to avoid double-handling.
	if (ATUIDebuggerIsOpen())
		return;

	float rx, ry, rw, rh;
	if (!ATGetMainDisplayRect(rx, ry, rw, rh))
		return;

	const ImVec2 imagePos(rx, ry);
	const ImVec2 imageSize(rw, rh);

	ATInputManager *im = g_sim.GetInputManager();
	const bool mouseRoutedToInput = im && im->IsMouseMapped()
		&& (ATUIIsMouseCaptured() || im->IsMouseAbsoluteMode());

	const bool uiConsumesMouse = ImGui::GetIO().WantCaptureMouse;

	// Pan/Zoom tool owns LMB drag and Ctrl+LMB (zoom).  SDL events are
	// forwarded to ImGui unconditionally, so IsMouseClicked(LMB) still
	// fires when pan/zoom is consuming the click — without this guard
	// the tool and text selection would race on the same drag.
	const bool panZoomActive = ATUIIsPanZoomToolActive();

	// Drag handling — only when the click wouldn't otherwise be consumed by
	// the input manager, pan/zoom, or an ImGui window.  The handler itself
	// gates on the mouse being inside the display rect, so we don't
	// duplicate that.  Always call through when a drag is already in
	// progress so that a mouse-up (even on an ImGui window that popped
	// open mid-drag) still finalizes the selection and clears mbDragActive.
	ATTextSelectionState& sel = ATUIGetTextSelection();
	if (sel.mbDragActive || (!uiConsumesMouse && !mouseRoutedToInput && !panZoomActive))
		ATUITextSelectionHandleMouse(imagePos, imageSize);

	// Right-click context menu — opens at the cursor when the click is
	// inside the display rect and not consumed elsewhere.  Matches Windows
	// ATDisplayPane which shows the menu on WM_CONTEXTMENU over the display.
	const ImVec2 mouse = ImGui::GetMousePos();
	const bool inDisplay = mouse.x >= imagePos.x && mouse.x < imagePos.x + imageSize.x
	                    && mouse.y >= imagePos.y && mouse.y < imagePos.y + imageSize.y;

	if (!uiConsumesMouse && !mouseRoutedToInput && !panZoomActive && inDisplay
		&& ImGui::IsMouseClicked(ImGuiMouseButton_Right))
	{
		ImGui::OpenPopup("##DisplayContextMenu");
	}

	if (ImGui::BeginPopup("##DisplayContextMenu")) {
		const bool hasSelection = ATUIIsTextSelected();
		const bool hasClipText  = ATUIClipIsTextAvailable();

		// Items match IDR_DISPLAY_CONTEXT_MENU in Altirra.rc:239-247.
		if (ImGui::MenuItem("Copy Text",
				ATUIGetShortcutStringForCommand("Edit.CopyText"), false, hasSelection))
			ATUITextCopy(ATTextCopyMode::ASCII);
		if (ImGui::MenuItem("Copy Escaped Text", nullptr, false, hasSelection))
			ATUITextCopy(ATTextCopyMode::Escaped);
		if (ImGui::MenuItem("Copy Hex", nullptr, false, hasSelection))
			ATUITextCopy(ATTextCopyMode::Hex);
		if (ImGui::MenuItem("Copy Unicode", nullptr, false, hasSelection))
			ATUITextCopy(ATTextCopyMode::Unicode);
		ImGui::Separator();
		if (ImGui::MenuItem("Paste",
				ATUIGetShortcutStringForCommand("Edit.PasteText"), false, hasClipText))
			ATUIPasteText();
		ImGui::EndPopup();
	}

	// Highlight overlay — drawn into the viewport background so it appears
	// above the Atari frame but below any open ImGui window/dialog.
	ATUITextSelectionDrawOverlay(imagePos, imageSize, ImGui::GetBackgroundDrawList());
}

// =========================================================================
// Top-level frame render
// =========================================================================

void ATUIRenderFrame(ATSimulator &sim, VDVideoDisplaySDL3 &display,
	IDisplayBackend *backend, ATUIState &state, const char *startupStatus)
{
	// Clipboard capture — must happen BEFORE ImGui::NewFrame() so the
	// framebuffer contains only the Atari frame, not the ImGui overlay.
	// g_copyFramePending was set at the end of the previous frame when
	// the menu item was clicked (ImGui had already rendered that frame).
	if (g_copyFramePending) {
		g_copyFramePending = false;
		CopyFrameToClipboard(sim, g_copyFrameTrueAspect);
	}

	// If the user changed any font setting last frame, rebuild the atlas
	// (and tear down the backend texture so the next NewFrame re-uploads).
	ATUIFontsRebuildIfDirty();

	if (s_usingGLBackend) {
		ImGui_ImplOpenGL3_NewFrame();
	} else {
		ImGui_ImplSDLRenderer3_NewFrame();
	}
	extern void ATImGuiSDL3NewFrame(bool enabled);
	extern ATMobileUIState g_mobileState;
	const bool gamingUpdate = ATUIIsGamingMode() && ATNightlyOwnsInput();
	const bool gamingConfirm = ATUIIsGamingMode() && ATUIIsConfirmDialogActive();
	const bool programError = ATUIIsEmuErrorDialogOpen();
	RouteDesktopWindowsToGamingMode(sim, state);
	const bool gamingLoadScreen = ATUIIsGamingLoadScreenActive();
	ATImGuiSDL3NewFrame(programError || (ATUIIsGamingMode()
		&& (gamingUpdate || gamingConfirm || gamingLoadScreen || ATMobileUI_HasDialog()
			|| ATMobileUI_DialogScreenOwnsInput()
			|| GameBrowser_IsVariantPickerOpen() || ATDisplayRecovery::Active()
			|| ATDisplayAdvisor::Active()
			|| g_mobileState.currentScreen != ATMobileUIScreen::None)));
	if (ATUIIsGamingMode())
		ATMobileUI_UpdateLayout(g_mobileState, backend->GetWindow());
	ImGui::NewFrame();
	const auto submitUI = [&] {
		const ImGuiContext& gui = *ImGui::GetCurrentContext();
		// Update dialogs set a safe default before the first pad move.
		if (ATUIIsGamingMode() || gui.NavInputSource == ImGuiInputSource_Gamepad
			|| ((ATNightlyOwnsInput() || programError)
				&& (gui.IO.BackendFlags & ImGuiBackendFlags_HasGamepad)))
			ATTouchRenderNavigationFocus();
		ImGui::Render();
		if (s_usingGLBackend)
			ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
		else
			ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), backend->GetSDLRenderer());
		ATTestModePostRender(sim, state);
	};
	if (ATNightlyStartupPending() || gamingUpdate) {
		ATNightlyRender(sim, state);
		if (startupStatus && ATUIIsGamingMode() && !ATNightlyOwnsInput())
			ATMobileUI_RenderStartupStatus(g_mobileState, startupStatus);
		submitUI();
		return;
	}
	if (gamingConfirm) {
		ATUIRenderConfirmDialogs();
		submitUI();
		return;
	}
	if (startupStatus && ATUIIsGamingMode() && !ATMobileUI_HasDialog()) {
		ATMobileUI_RenderStartupStatus(g_mobileState, startupStatus);
		submitUI();
		return;
	}

	if (programError && ATUIIsGamingMode()) {
		SuspendMobilePopupScreens();
		ATUIRenderEmuErrorDialog(sim);
		submitUI();
		return;
	}

	if (gamingLoadScreen) {
		SuspendMobilePopupScreens();
		ATMobileGamepad_SetUIOwning(true);
		OpenPendingLoadDialogs(sim, state);
		if (state.showCartridgeMapper)
			ATUIRenderCartridgeMapper(state);
		else
			ATUIRenderCompatWarning(sim, state);
		submitUI();
		return;
	}

	// Drain background game-library scan results once per frame so
	// `IsScanning()` flips back to false anywhere in the UI as soon as
	// the worker thread finishes — not just on the screens that happen
	// to call ConsumeScanResults() themselves.  Otherwise a scan
	// triggered from Settings (or from the lobby flow) leaves the
	// "Scanning..." indicator stuck because mScanning is only cleared
	// inside ConsumeScanResults.  The call early-exits when no results
	// are pending, so it costs nothing on idle frames.
	{
		extern ATGameLibrary *GetGameLibrary();
		if (ATGameLibrary *lib = GetGameLibrary())
			lib->ConsumeScanResults();
	}

	// Crash report viewer — no-op if no report is pending.  Rendered
	// early so it is on top and usable even if something later in the
	// frame disables parts of the UI.
	{
		extern void ATCrashReportRender();
		ATCrashReportRender();
	}

	SDL_Window *window = backend->GetWindow();

	if (ATUIIsGamingMode()) {
		ATMobileUI_Render(sim, state, g_mobileState, window);
	} else {
		ATUIRenderMainMenu(sim, window, backend, state);
	}
	if (!ATUIIsGamingMode()
		|| (g_mobileState.currentScreen != ATMobileUIScreen::GameBrowser
			&& g_mobileState.currentScreen != ATMobileUIScreen::GameDetails))
		RenderStatusOverlay(sim);
	if (!ATUIIsGamingMode())
		RenderDesktopQuickBar(state);

	// Autosuggest popup (test10).  Update reads the BASIC editor line via
	// DebugReadByte and runs the regex/symbol engine; Render draws the
	// ImGui overlay near the cursor when there are suggestions.  Both
	// are no-ops in gaming mode and on netplay guests (the engine is
	// read-only with respect to simulator state).
	ATUIAutoSuggest::Update();
	ATUIAutoSuggest::Render();
	ATUIAutoSuggest::RenderConfigDialog();

	// Auto-line-numbering watcher.  Polls SAVMSC/ROWCRS/COLCRS each frame
	// and injects "next-number + space" after Enter on a numbered BASIC
	// line.  Gated by ATUIGetAutoLineNumberingEnabled() inside Update().
	ATUIBasicLineNumbering::Update();

	// Passive "Replaces line N" badge when the user is editing/typing
	// a line whose number is already stored in STMTAB.  Read-only,
	// purely cosmetic — its own toggle inside the helper.
	ATUIBasicLineNumbering::RenderReplaceWarning();

#if defined(__EMSCRIPTEN__)
	// Broker-mode "Starting…" overlay (M3).  When the page broker has
	// just spawned this WASM emulator and the netplay handshake is
	// still running, draw a centred hint over the canvas so the user
	// sees that something is happening — the firmware fetch + cold
	// boot + Hello/Welcome handshake takes 5–15 s on a cold cache.
	// Auto-clears on Phase::Lockstepping (ATNetplayGlue::IsLockstepping
	// returns true).  Input is NOT blocked: the user could click
	// through to the canvas if they wanted, but in practice the wait
	// is short and the overlay is purely informational.
	{
		// ATWasmIsStartingOverlayActive / ATWasmSetStartingOverlay are
		// forward-declared at file scope above (function-body-local
		// `extern "C"` is ill-formed in C++ and rejected by emcc).
		if (ATWasmIsStartingOverlayActive()) {
			if (ATNetplayGlue::IsLockstepping()) {
				// Self-clear on lockstep — no separate hook needed.
				ATWasmSetStartingOverlay(0);
			} else {
				const ImGuiViewport *vp = ImGui::GetMainViewport();
				ImGui::SetNextWindowPos(vp->WorkPos);
				ImGui::SetNextWindowSize(vp->WorkSize);
				ImGui::SetNextWindowBgAlpha(0.45f);
				ImGuiWindowFlags flags =
					ImGuiWindowFlags_NoTitleBar |
					ImGuiWindowFlags_NoResize |
					ImGuiWindowFlags_NoMove |
					ImGuiWindowFlags_NoScrollbar |
					ImGuiWindowFlags_NoSavedSettings |
					ImGuiWindowFlags_NoFocusOnAppearing |
					ImGuiWindowFlags_NoBringToFrontOnFocus |
					ImGuiWindowFlags_NoNavInputs |
					ImGuiWindowFlags_NoInputs;
				if (ImGui::Begin("##broker-starting", nullptr, flags)) {
					// Animated dot count: 0..3, ticking at ~3 Hz.
					int dots = (int)(ImGui::GetTime() * 3.0) & 3;
					char msg[24];
					std::snprintf(msg, sizeof msg,
						"Starting%s%s%s",
						(dots > 0 ? "." : " "),
						(dots > 1 ? "." : " "),
						(dots > 2 ? "." : " "));
					ImVec2 sz   = ImGui::CalcTextSize(msg);
					ImVec2 wsz  = ImGui::GetWindowSize();
					ImGui::SetCursorPos(
						ImVec2((wsz.x - sz.x) * 0.5f,
						       (wsz.y - sz.y) * 0.5f));
					ImGui::TextUnformatted(msg);
				}
				ImGui::End();
			}
		}
	}
#endif

	OpenPendingLoadDialogs(sim, state);

	if (g_tapeEditorRequest.pending) {
		state.showTapeEditor = true;
		// Location is consumed by the tape editor on next render
		g_tapeEditorRequest.pending = false;
	}

	if (state.showSystemConfig)      ATUIRenderSystemConfig(sim, state);
	if (state.showDiskManager)       ATUIRenderDiskManager(sim, state, window);
	if (state.showGameLibrary)       ATUIRenderGameLibrary(sim, state, window);
	ATUIRenderMediaURLDialog();
	ATUIRenderLibraryURLDialog();
	ATUIRenderFujiNetDialog();
	if (state.showCassetteControl)   ATUIRenderCassetteControl(sim, state, window);
	if (state.showAdjustColors)      ATUIRenderAdjustColors(sim, state);
	if (state.showDisplaySettings)   ATUIRenderDisplaySettings(sim, state);
	// Gaming Mode shows these two on their own screen above.
	if (state.showCartridgeMapper && !ATUIIsGamingMode()) ATUIRenderCartridgeMapper(state);
	if (state.showAudioOptions)      ATUIRenderAudioOptionsDialog(state);
	if (state.showInputMappings)     ATUIRenderInputMappings(sim, state);
	if (state.showInputSetup)        ATUIRenderInputSetup(sim, state);
	ATUIRenderGuidedJoystickSetup(sim);
	if (state.showAboutDialog)       ATUIRenderAboutDialog(state);
	if (state.showDebugLog) {
		extern void ATUIRenderDebugLogDialog(ATUIState &state);
		ATUIRenderDebugLogDialog(state);
	}
	if (state.showProfiles)          ATUIRenderProfiles(sim, state);
	if (state.showCommandLineHelp)   ATUIRenderCommandLineHelpDialog(state);
	if (state.showChangeLog)         ATUIRenderChangeLogDialog(state);
	if (state.showCompatWarning && !ATUIIsGamingMode())
		ATUIRenderCompatWarning(sim, state);
	if (ATUIHelpHasPendingTopic()) state.showHelpContents = true;
	if (state.showHelpContents) ATUIRenderHelpContents(state);
	ATDisplayRecovery::RenderUI(ATUIIsGamingMode());
	ATDisplayAdvisor::RenderUI(ATUIIsGamingMode());
	if (state.showExitConfirm)       ATUIRenderExitConfirm(sim, state);
	ATUIRenderDiskExplorer(sim, state, window);
	ATUIRenderDiskEditor(sim, window);
	ATUIRenderCartridgeExplorer(state, window);
	ATUIRenderXEXExplorer(state, window);
	// Setup wizard: in Gaming Mode the wizard is rendered through
	// ATMobileUI_Render's screen dispatch (currentScreen ==
	// ATMobileUIScreen::SetupWizard) so it gets the same touch chrome
	// and uiOwns input ownership as other gaming-mode screens.  In
	// Desktop Mode the original ImGui-window renderer runs here.
	if (state.showSetupWizard && !ATUIIsGamingMode())
		ATUIRenderSetupWizard(sim, state, window);
	if (state.showKeyboardShortcuts) ATUIRenderKeyboardShortcuts(state);
	ATUIRenderGlobalSearch(state);
	if (state.showKeyboardCustomize) ATUIRenderKeyboardCustomize(state);
	if (state.showCompatDB)          ATUIRenderCompatDB(sim, state);
	if (state.showAdvancedConfig)    ATUIRenderAdvancedConfig(state);
	if (state.showCheater)          ATUIRenderCheater(sim, state);
	if (state.showRewind)           ATUIRenderRewindDialog(sim, state);
	if (state.showLightPen)         ATUIRenderLightPenDialog(sim, state);
	if (state.showTapeEditor)       ATUIRenderTapeEditor(sim, state, window);
	if (state.showScreenEffects)    ATUIRenderScreenEffects(sim, state);
	if (state.showCalibrate)        ATUIRenderCalibrationDialog(state);
	if (state.showCustomizeHud)     ATUIRenderCustomizeHudDialog(state);
#ifdef ALTIRRA_NETPLAY_ENABLED
	ATNetplayUI_RenderDesktop(sim, state, window);
#endif
	ATUIRenderVideoRecordingDialog(window);

	// Debugger dialogs (self-managed visibility)
	ATUIRenderVerifierDialog();
	ATUIDebuggerPollPendingSourceDialogs();
	ATUIDebuggerRenderSourceListDialog();

	// Virtual on-screen keyboard
	// The Game Library owns keyboard focus for filtering and metadata UI.
	// The Atari keyboard cannot type into ImGui fields, so close it instead
	// of allowing its panel to cover the library while sending keys to POKEY.
	if (state.showVirtualKeyboard && state.showGameLibrary) {
		ATUIVirtualKeyboard_ReleaseAll(sim);
		state.showVirtualKeyboard = false;
	}
	const bool keyboardVisible = state.showVirtualKeyboard
		&& (!ATUIIsGamingMode() || g_mobileState.currentScreen == ATMobileUIScreen::None);
	if (ATUIRenderVirtualKeyboard(sim, keyboardVisible, state.oskPlacement)) {
		ATUIVirtualKeyboard_ReleaseAll(sim);
		state.showVirtualKeyboard = false;
	}

	// Online Play emote pipeline: drain pending received emotes, render
	// the receive overlay, then the picker popup (popup last so it
	// draws on top of the overlay and the HUD).
	{
		uint64_t nowMs = SDL_GetTicks();
		ATEmoteNetplay::Process(nowMs);

		// In Gaming Mode the emulator canvas is wrapped by a custom
		// touch chrome (top bar with console buttons + bottom-right
		// fire / hamburger).  ImGui's WorkPos doesn't know about it,
		// so the inbound icon would land underneath the START button
		// and the outbound icon underneath FIRE A.  Push both anchors
		// in by the chrome height taken from the touch layout — the
		// layout has already been recomputed by ATMobileUI_Render
		// earlier in the frame.
		if (ATUIIsGamingMode()) {
			extern ATMobileUIState g_mobileState;
			const ATTouchLayout &lay = g_mobileState.layout;
			ATEmoteOverlay::SafeArea sa{};
			// Top-left inbound: drop below the lowest console-button
			// row (chromeTopBottomPx already accounts for both rows
			// in portrait when the layout had to spill over).  We
			// compare against vp->WorkPos so we only push if the
			// chrome actually pokes into the work area.
			const ImGuiViewport *vp = ImGui::GetMainViewport();
			float chromeBottom = lay.chromeTopBottomPx;
			if (chromeBottom > vp->WorkPos.y)
				sa.topPx = chromeBottom - vp->WorkPos.y + 8.0f;
			// Bottom-right outbound: lift above the fire buttons so
			// the confirmation icon doesn't sit on top of FIRE A.
			float fireTop = lay.btnFireA.y0;
			if (lay.btnFireB.y0 > 0.0f && lay.btnFireB.y0 < fireTop)
				fireTop = lay.btnFireB.y0;
			float vpBottom = vp->WorkPos.y + vp->WorkSize.y;
			if (fireTop > 0.0f && fireTop < vpBottom)
				sa.bottomPx = vpBottom - fireTop + 8.0f;
			// Right-side fire column also pushes the outbound icon
			// inward so it doesn't tuck under fire buttons.
			float fireLeft = lay.btnFireA.x0;
			if (lay.btnFireB.x0 > 0.0f && lay.btnFireB.x0 < fireLeft)
				fireLeft = lay.btnFireB.x0;
			float vpRight = vp->WorkPos.x + vp->WorkSize.x;
			if (fireLeft > 0.0f && fireLeft < vpRight)
				sa.rightPx = vpRight - fireLeft + 8.0f;
			ATEmoteOverlay::SetSafeArea(sa);
		}

		ATEmoteOverlay::Render(nowMs);
		ATEmotePicker::Render();
	}

	// HUD overlay (drive LEDs, status, FPS, pause, errors)
	if (!ATUIIsGamingMode() || !MobileDialogRenderedThisFrame())
		ATUIRenderHUDOverlay();

	// Fullscreen entry notification (fading hint)
	ATUIRenderFullscreenNotification();

	// Debugger panes (dockable windows)
	ATUIDebuggerRenderPanes(sim, state);

	// Tools result popup (success/error messages from deferred tool actions)
	if (ATUIIsGamingMode()) {
		if (g_showToolsResult) {
			ATMobileUI_ShowInfoModal("Tool Result", g_toolsResultMessage.c_str());
			g_showToolsResult = false;
		}
	} else {
		if (g_showToolsResult) {
			ImGui::OpenPopup("Tool Result");
			g_showToolsResult = false;
		}
		if (ImGui::BeginPopupModal("Tool Result", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
			ImGui::TextUnformatted(g_toolsResultMessage.c_str());
			ImGui::Spacing();
			if (ImGui::Button("OK", ImVec2(120, 0)))
				ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
	}

	// Export ROM overwrite confirmation popup
	if (ATUIIsGamingMode()) {
		if (g_showExportROMOverwrite) {
			VDStringW path = g_exportROMPath;
			ATMobileUI_ShowConfirmDialog("Overwrite Existing Files?",
				"There are existing files with the same names that will be overwritten.\nAre you sure?",
				[path]() { ATUIDoExportROMSet(path); });
			g_showExportROMOverwrite = false;
		}
	} else {
		if (g_showExportROMOverwrite) {
			ImGui::OpenPopup("Overwrite Existing Files?");
			g_showExportROMOverwrite = false;
		}
		if (ImGui::BeginPopupModal("Overwrite Existing Files?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
			ImGui::TextUnformatted("There are existing files with the same names that will be overwritten.\nAre you sure?");
			ImGui::Spacing();
			if (ImGui::Button("Yes", ImVec2(120, 0))) {
				ImGui::CloseCurrentPopup();
				ATUIDoExportROMSet(g_exportROMPath);
			}
			ImGui::SameLine();
			if (ImGui::Button("No", ImVec2(120, 0)))
				ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
	}

	// Progress dialog popup (firmware scan, background tasks)
	ATUIRenderProgress();

	// Emulation error dialog popup (program crash recovery)
	ATUIRenderEmuErrorDialog(sim);

	// Drag-and-drop visual feedback overlay
	ATUIRenderDragDropOverlay();

	// Reusable confirmation dialogs — drawn last so they sit above
	// every other window.  Also re-centers and captures keyboard focus.
	ATNightlyRender(sim, state);
	ATUIRenderConfirmDialogs();

	// Native SDL file/folder dialogs can fail asynchronously on Unix when
	// portal/Zenity integration is unavailable; this renders the queued
	// Desktop ImGui fallback in that case.
	ATUIRenderFileDialogFallback();

	// Main display text-mode selection: mouse drag, highlight overlay, and
	// right-click context menu.  Runs only when the debugger is closed;
	// the debugger Display pane already wires selection in ui_debugger.cpp.
	// Disabled in Gaming Mode where touch events drive on-screen controls.
	if (!ATUIIsGamingMode())
		ATUIRenderMainDisplayTextSelection();

	// Frame-level toast render.  Must fire after every UI path has
	// submitted its windows so toasts paint on the foreground draw
	// list above the overlay, the emulator canvas, and any modal —
	// and, critically, remain visible after the Online Play overlay
	// closes (e.g. "session ended — your previous game was restored").
	//
	// The metadata pump runs immediately before, so a run that finished
	// this frame is reported this frame.  It lives here rather than in
	// the Game Browser because the user may have started the download
	// from the details sheet and then navigated away, and the answer has
	// to find them wherever they went.  It is called in both UI modes:
	// Gaming Mode turns it into a toast, Desktop reads the same text
	// back out in the Game Library's progress strip.
	ATUIMetadataPumpRunFeedback();
	// Same once-per-frame slot: pick up games that have just appeared in
	// the library and fetch their metadata if the user left that on.
	if (ATGameLibrary *autoLib = GetGameLibrary()) {
		// Apply finished results first, so a fetch started from the
		// details sheet shows up on that sheet the moment it lands
		// rather than when the user next visits the browser.
		ATUIMetadataPumpResults(*autoLib);
		ATUIMetadataPumpAutoFetch(*autoLib);
	}
	ATTouchRenderToasts();

	ATInputSDL3_UpdatePointer(window);
	submitUI();

	// Save Frame / Copy Frame — readback after rendering, before present
	{
		VDStringA savePath;
		{
			std::lock_guard<std::mutex> lock(g_saveFrameMutex);
			savePath.swap(g_saveFramePath);
		}
		if (!savePath.empty()) {
			VDPixmapBuffer frame;
			if (ATUICaptureEmulatorFrame(sim,
				g_saveFrameTrueAspect ? ATUIFrameCaptureMode::TrueAspect : ATUIFrameCaptureMode::Display,
				frame))
			{
				try {
					const VDStringW savePathW = VDTextU8ToW(savePath.c_str(), -1);
					ATSaveFrame(frame, savePathW.c_str());
					LOG_INFO("UI", "Frame saved to %s", savePath.c_str());
				} catch (const MyError& e) {
					LOG_ERROR("UI", "Failed to save frame: %s", e.c_str());
				}
			} else {
				LOG_ERROR("UI", "Failed to save frame: no emulator frame is available");
			}
			g_saveFrameTrueAspect = false;
		}

		if (g_copyFrameRequested) {
			g_copyFrameRequested = false;
			g_copyFramePending = true;
		}
	}
}
