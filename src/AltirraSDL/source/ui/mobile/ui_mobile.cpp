//	AltirraSDL - Mobile UI (hamburger menu, settings, file browser)
//	Touch-first UI for Android phones and tablets.
//	Provides hamburger slide-in menu, streamlined settings, and file browser.
//	All sizing uses density-independent pixels (dp) scaled by contentScale.

#include <stdafx.h>
#include "display_recovery.h"
#include "display_advisor.h"
#include <cwctype>
#include <vector>
#include <algorithm>
#include <SDL3/SDL.h>
#include <imgui.h>
#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <vd2/system/registry.h>
#include <vd2/system/error.h>
#include <vd2/system/zip.h>
#include <vd2/system/hash.h>
#include <at/atcore/media.h>
#include <at/atcore/vfs.h>
#include <at/atio/image.h>

#include "ui_mobile.h"
#include "ui_main.h"
#include "ui_confirm_dialog.h"
#include "touch_controls.h"
#include "touch_widgets.h"
#include "simulator.h"
#include "gtia.h"
#include <at/ataudio/pokey.h>
#include "cartridge.h"
#include "cassette.h"
#include "diskinterface.h"
#include "disk.h"
#include <at/atio/diskimage.h>
#include "mediamanager.h"
#include "firmwaremanager.h"
#include "uiaccessors.h"
#include "uitypes.h"
#include "constants.h"
#include "display_backend.h"
#include "android_platform.h"
#include <at/ataudio/audiooutput.h>

#include "mobile_internal.h"
#include "app/ui_file_dialog_sdl3.h"
#include "mobile_gamepad.h"
#include "ui_virtual_keyboard.h"
#include "../app/disk_state.h"
#include "../gamelibrary/game_library.h"
#include "ui/emotes/emote_picker.h"
#include "ui_emuerror.h"

extern ATSimulator g_sim;
extern ATUIState g_uiState;
extern VDStringA ATGetConfigDir();

#ifdef ALTIRRA_NETPLAY_ENABLED
#include "../netplay/ui_netplay.h"
#include "../netplay/ui_netplay_widgets.h"
#endif
extern void ATRegistryFlushToDisk();
extern IDisplayBackend *ATUIGetDisplayBackend();

// -------------------------------------------------------------------------
// Persistence (registry-backed) for mobile-only UI settings.
// Desktop settings live in the existing Settings branch; mobile settings
// get their own namespace so they can't collide.
// -------------------------------------------------------------------------

namespace {
constexpr const char *kMobileKey = "Mobile";
}

void ATMobileUI_MarkGraphicsCustom(ATMobileUIState &mobileState) {
	if (mobileState.performancePreset == 3) return;
	mobileState.performancePreset = 3;
	VDRegistryAppKey key(kMobileKey, true);
	key.setInt("PerformancePreset", mobileState.performancePreset);
	// The accepted-edit caller flushes this with the profile settings.
}

static void LoadMobileConfig(ATMobileUIState &mobileState) {
	VDRegistryAppKey key(kMobileKey, false);
	if (!key.isReady())
		return;
	int sz = key.getEnumInt("ControlSize", 3, (int)ATTouchControlSize::Medium);
	mobileState.layoutConfig.controlSize = (ATTouchControlSize)sz;
	int opacityPct = key.getInt("ControlOpacity", 50);
	if (opacityPct < 10) opacityPct = 10;
	if (opacityPct > 100) opacityPct = 100;
	mobileState.layoutConfig.controlOpacity = opacityPct / 100.0f;
	mobileState.layoutConfig.hapticEnabled = key.getBool("HapticEnabled", true);
	mobileState.autoSaveOnSuspend   = key.getBool("AutoSaveOnSuspend", true);
	mobileState.autoSaveOnGameSwitch = key.getBool("AutoSaveOnGameSwitch", true);
	mobileState.gameLaunch = static_cast<ATMobileUIState::GameLaunch>(
		key.getEnumInt("GameLaunch", 3, 0));
	mobileState.saveStateOnExit     = key.getBool("SaveStateOnExit", false);
	// Do not infer this from FirstRunComplete: first run sets that without
	// saving a choice, so new installs would auto-load from the second start.
	mobileState.autoRestoreOnStart  = key.getBool("AutoRestoreOnStart", false);
	mobileState.fxScanlines         = key.getBool("FxScanlines", false);
	mobileState.fxBloom             = key.getBool("FxBloom", false);
	mobileState.fxDistortion        = key.getBool("FxDistortion", false);
	mobileState.fxApertureGrille    = key.getBool("FxApertureGrille", false);
	mobileState.fxVignette          = key.getBool("FxVignette", true);
	mobileState.performancePreset   = key.getInt("PerformancePreset", 1);
	if (mobileState.performancePreset < 0 || mobileState.performancePreset > 3)
		mobileState.performancePreset = 1;
	mobileState.scrolling = static_cast<ATMobileUIState::Scrolling>(
		key.getEnumInt("Scrolling", 3, 0));
	int js = key.getInt("JoystickStyle", (int)ATTouchJoystickStyle::Analog);
	if (js < 0 || js > 2) js = 0;
	mobileState.layoutConfig.joystickStyle = (ATTouchJoystickStyle)js;
	const int buttons = key.getInt("FireButtons", 1);
	mobileState.layoutConfig.fireButtons = buttons >= 1 && buttons <= 3 ? buttons : 1;
	mobileState.interfaceScale = key.getInt("InterfaceScale", 1);
	if (mobileState.interfaceScale < 0 || mobileState.interfaceScale > 2)
		mobileState.interfaceScale = 1;
#ifdef __ANDROID__
	mobileState.showTouchControls = key.getBool("ShowTouchControls", true);
#else
	mobileState.showTouchControls = key.getBool("ShowTouchControls", false);
#endif
	mobileState.joystickWithKeyboard = key.getBool("JoystickWithKeyboard", false);
	mobileState.showHamburgerMenu = key.getBool("ShowHamburgerMenu", true);
	mobileState.autoHideTouchOverlay = key.getBool("AutoHideTouchOverlay", true);
	mobileState.fullScreenImmersive = key.getBool("FullScreenImmersive", false);
}

void SaveMobileConfig(const ATMobileUIState &mobileState) {  // shared via mobile_internal.h
	{
		VDRegistryAppKey key(kMobileKey, true);
		if (!key.isReady())
			return;
		key.setInt("ControlSize", (int)mobileState.layoutConfig.controlSize);
		int pct = (int)(mobileState.layoutConfig.controlOpacity * 100.0f + 0.5f);
		if (pct < 10) pct = 10;
		if (pct > 100) pct = 100;
		key.setInt("ControlOpacity", pct);
		key.setBool("HapticEnabled", mobileState.layoutConfig.hapticEnabled);
		key.setBool("AutoSaveOnSuspend",  mobileState.autoSaveOnSuspend);
		key.setBool("AutoSaveOnGameSwitch", mobileState.autoSaveOnGameSwitch);
		key.setInt("GameLaunch", static_cast<int>(mobileState.gameLaunch));
		key.setBool("SaveStateOnExit",    mobileState.saveStateOnExit);
		key.setBool("AutoRestoreOnStart", mobileState.autoRestoreOnStart);
		key.setBool("FxScanlines",      mobileState.fxScanlines);
		key.setBool("FxBloom",          mobileState.fxBloom);
		key.setBool("FxDistortion",     mobileState.fxDistortion);
		key.setBool("FxApertureGrille", mobileState.fxApertureGrille);
		key.setBool("FxVignette",       mobileState.fxVignette);
		key.setInt("PerformancePreset", mobileState.performancePreset);
		key.setInt("Scrolling", static_cast<int>(mobileState.scrolling));
		key.setInt("FireButtons", mobileState.layoutConfig.fireButtons);
		key.setInt("JoystickStyle", (int)mobileState.layoutConfig.joystickStyle);
		key.setInt("InterfaceScale", mobileState.interfaceScale);
		key.setBool("ShowTouchControls", mobileState.showTouchControls);
		key.setBool("JoystickWithKeyboard", mobileState.joystickWithKeyboard);
		key.setBool("ShowHamburgerMenu", mobileState.showHamburgerMenu);
		key.setBool("AutoHideTouchOverlay", mobileState.autoHideTouchOverlay);
		key.setBool("FullScreenImmersive", mobileState.fullScreenImmersive);
	}
	// Persist immediately — registry-only writes are lost if the user
	// swipes the app away from recents before it backgrounds properly.
	ATRegistryFlushToDisk();
}

static VDStringW LegacyQuickSaveStatePath() {
	VDStringA dirU8 = ATGetConfigDir();
	dirU8 += "/quicksave.atstate2";
	return VDTextU8ToW(dirU8);
}

static VDStringW CurrentMediaIdentityPath() {
	const auto &bootPath = ATGetLastBootMediaPathSDL3();
	if (!bootPath.empty())
		return bootPath;
	for (int i = 0; i < 2; ++i) {
		ATCartridgeEmulator *cart = g_sim.GetCartridge((uint32)i);
		if (cart) {
			const wchar_t *path = cart->GetPath();
			if (path && *path)
				return VDStringW(path);
		}
	}

	for (int i = 0; i < 15; ++i) {
		ATDiskInterface& diskIf = g_sim.GetDiskInterface(i);
		if (diskIf.IsDiskLoaded()) {
			const wchar_t *path = diskIf.GetPath();
			if (path && *path)
				return ATResolveDiskCanonical(path);
		}
	}

	{
		const wchar_t *path = g_sim.GetCassette().GetPath();
		if (path && *path)
			return VDStringW(path);
	}


	return VDStringW();
}

static VDStringW SanitizeSaveStem(VDStringW stem) {
	if (stem.empty())
		stem = L"game";

	for (wchar_t& c : stem) {
		if (c < 32 || c == L'<' || c == L'>' || c == L':' || c == L'"'
			|| c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*')
		{
			c = L'_';
		}
	}

	if (stem.size() > 48)
		stem.resize(48);

	while (!stem.empty() && (stem.back() == L'.' || stem.back() == L' '))
		stem.pop_back();

	return stem.empty() ? VDStringW(L"game") : stem;
}

// Path to the quick save-state file under the config dir.  When a game
// identity is available, use a per-game slot; otherwise keep the legacy
// global fallback for no-media emulator sessions.
VDStringW MobileGameSavePath(const VDStringW &identity) {
	if (identity.empty())
		return {};

	const uint32 hash = VDHashString32I(identity.c_str());
	VDStringW name(VDFileSplitPathRight(identity));
	name = VDFileSplitExtLeft(name);
	name = SanitizeSaveStem(name);
	name.append_sprintf(L"-%08x.atstate2", hash);

	VDStringW dir = VDTextU8ToW(ATGetConfigDir());
	dir = VDMakePath(dir.c_str(), L"saves");
	if (!VDDoesPathExist(dir.c_str())) {
		try {
			VDCreateDirectory(dir.c_str());
		} catch (...) {
			return {};
		}
	}

	return VDMakePath(dir.c_str(), name.c_str());
}

VDStringW QuickSaveStatePath() {
	VDStringW path = MobileGameSavePath(CurrentMediaIdentityPath());
	return path.empty() ? LegacyQuickSaveStatePath() : path;
}

void SaveFileBrowserDir(const VDStringW &dir) {
	{
		VDRegistryAppKey key(kMobileKey, true);
		if (!key.isReady())
			return;
		key.setString("FileBrowserDir", dir.c_str());
	}
	ATRegistryFlushToDisk();
}

static VDStringW LoadFileBrowserDir() {
	VDRegistryAppKey key(kMobileKey, false);
	VDStringW s;
	if (key.isReady())
		key.getString("FileBrowserDir", s);
	return s;
}

void SaveFileBrowserSortPrefs() {
	{
		VDRegistryAppKey key(kMobileKey, true);
		if (!key.isReady())
			return;
		key.setInt("FileBrowserSortKey", (int)s_fileBrowserSortKey);
		key.setBool("FileBrowserSortAsc", s_fileBrowserSortAscending);
	}
	ATRegistryFlushToDisk();
}

static void LoadFileBrowserSortPrefs() {
	VDRegistryAppKey key(kMobileKey, false);
	if (!key.isReady())
		return;
	int k = key.getInt("FileBrowserSortKey", (int)FileBrowserSortKey::Name);
	if (k < (int)FileBrowserSortKey::Name || k > (int)FileBrowserSortKey::Date)
		k = (int)FileBrowserSortKey::Name;
	s_fileBrowserSortKey = (FileBrowserSortKey)k;
	s_fileBrowserSortAscending = key.getBool("FileBrowserSortAsc", true);
}

bool IsFirstRunComplete() {
	VDRegistryAppKey key(kMobileKey, false);
	if (!key.isReady()) return false;
	return key.getBool("FirstRunComplete", false);
}

void SetFirstRunComplete() {
	{
		VDRegistryAppKey key(kMobileKey, true);
		if (!key.isReady()) return;
		key.setBool("FirstRunComplete", true);
	}
	// Flush IMMEDIATELY.  The user may close the app before it ever
	// gets a proper WILL_ENTER_BACKGROUND event, and without flushing
	// here the flag would be lost and the wizard would re-appear on
	// every launch.
	ATRegistryFlushToDisk();
}

bool IsPermissionAsked() {
	VDRegistryAppKey key(kMobileKey, false);
	if (!key.isReady()) return false;
	return key.getBool("PermissionAsked", false);
}

void SetPermissionAsked() {
	{
		VDRegistryAppKey key(kMobileKey, true);
		if (!key.isReady()) return;
		key.setBool("PermissionAsked", true);
	}
	ATRegistryFlushToDisk();
}

void ATMobileUI_SetConsoleKeysEnabled(ATMobileUIState &mobileState,
	bool enabled)
{
	mobileState.topBarEnabled = enabled;
	if (enabled) {
		mobileState.topBarVisible = true;
		mobileState.topBarTimer = 0.0f;
		mobileState.touchOverlayIdleSeconds = 0.0f;
	}
	ATTouchControls_SetConsoleKeysVisible(enabled);
}

// -------------------------------------------------------------------------
// dp helper / shared state — declarations live in mobile_internal.h
// -------------------------------------------------------------------------

float s_contentScale = 1.0f;

std::vector<FileBrowserEntry> s_fileBrowserEntries;
VDStringW s_fileBrowserDir;
bool s_fileBrowserNeedsRefresh = true;
FileBrowserSortKey s_fileBrowserSortKey = FileBrowserSortKey::Name;
bool s_fileBrowserSortAscending = true;

// Quick-filter state (definitions; declared in mobile_internal.h).
bool      s_fileBrowserSearchActive = false;
char      s_fileBrowserSearchBuf[128] = {};
VDStringA s_fileBrowserSearchFilter;

void ClearFileBrowserSearch() {
	s_fileBrowserSearchActive = false;
	s_fileBrowserSearchBuf[0] = '\0';
	s_fileBrowserSearchFilter.clear();
}

// ROM folder browser mode — when true, selecting a folder triggers firmware scan
bool s_romFolderMode = false;
VDStringW s_romDir;
int s_romScanResult = -1;  // -1 = no scan yet, 0+ = number of ROMs found

// Folder-picker mode — used by Game Library settings to select source folders
bool s_folderPickerMode = false;
std::function<void(const VDStringW &)> s_folderPickerCallback;
ATMobileUIScreen s_folderPickerReturnScreen = ATMobileUIScreen::Settings;
const char *s_folderPickerTitle = nullptr;

// Archive-file-picker mode — used by Game Library settings to select a
// single archive file (ZIP/ATZ/GZ/ARC) as a game source.  Tapping a ZIP
// selects it rather than entering it.
bool s_archiveFilePickerMode = false;
std::function<void(const VDStringW &)> s_archiveFilePickerCallback;
ATMobileUIScreen s_archiveFilePickerReturnScreen = ATMobileUIScreen::Settings;

// Zip-as-folder browsing — when s_zipArchivePath is non-empty, the file
// browser shows contents of that zip archive instead of the filesystem.
// s_zipInternalDir is the current subdirectory within the zip (empty = root).
VDStringW s_zipArchivePath;
VDStringW s_zipInternalDir;

// Disk-mount browser mode — when >= 0, picking a file in the browser
// mounts it into the specified drive index instead of booting.
// -1 means normal Load Game mode.
int s_diskMountTargetDrive = -1;

void ResetFileBrowserModes() {
	if (s_romFolderMode || s_folderPickerMode || s_archiveFilePickerMode)
		s_fileBrowserNeedsRefresh = true;	// the modes filter the listing
	s_romFolderMode = false;
	s_folderPickerMode = false;
	s_folderPickerCallback = nullptr;
	s_folderPickerTitle = nullptr;
	s_archiveFilePickerMode = false;
	s_archiveFilePickerCallback = nullptr;
	s_diskMountTargetDrive = -1;
}

bool s_mobileShowAllDrives = false;
bool s_showAllFiles = false;

// Generic modal info popup — every destructive / long-running action
// in the mobile UI should give the user explicit feedback.  This is a
// tiny system: set s_infoModalTitle/Body, the main render pass shows
// the modal, OK dismisses it.
VDStringA s_infoModalTitle;
VDStringA s_infoModalBody;
bool      s_infoModalOpen = false;
int       s_infoModalOpenedFrame = -1;

void ShowInfoModal(const char *title, const char *body) {
	s_infoModalTitle = title ? title : "";
	s_infoModalBody  = body ? body : "";
	s_infoModalOpen  = true;
	s_infoModalOpenedFrame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
}

// Confirm dialog — reuses the same mobile sheet renderer as the
// info modal but shows Cancel + Confirm buttons and fires a
// std::function on confirm.  Used by destructive hamburger actions
// (Cold/Warm Reset, Quick Save/Load).
VDStringA s_confirmTitle;
VDStringA s_confirmBody;
std::function<void()> s_confirmAction;
std::function<void()> s_confirmAlternateAction;
const char *s_confirmActionLabel = "Confirm";
const char *s_confirmAlternateLabel = nullptr;
bool      s_confirmActive = false;
int       s_confirmOpenedFrame = -1;

bool ATMobileUI_HasDialog() {
	return s_confirmActive || s_infoModalOpen;
}

bool MobileDialogOwnsInput() {
	return ATMobileUI_HasDialog() || ATUIIsConfirmDialogActive()
		|| g_uiState.showHelpContents
		|| ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
}

void ShowConfirmDialog(const char *title, const char *body,
	std::function<void()> onConfirm)
{
	s_confirmTitle  = title ? title : "";
	s_confirmBody   = body  ? body  : "";
	s_confirmAction = std::move(onConfirm);
	s_confirmActionLabel = "Confirm";
	s_confirmAlternateAction = nullptr;
	s_confirmAlternateLabel = nullptr;
	s_confirmActive = true;
	s_confirmOpenedFrame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
}

// Public forwarders — give non-mobile translation units (ui_main.cpp
// tool/confirm popups) a way to drive the mobile sheet without
// touching the file-local statics.
void ATMobileUI_ShowInfoModal(const char *title, const char *body) {
	ShowInfoModal(title, body);
}
void ATMobileUI_ShowConfirmDialog(const char *title, const char *body,
	std::function<void()> onConfirm)
{
	ShowConfirmDialog(title, body, std::move(onConfirm));
}

void ATMobileUI_ShowExitEmulatorConfirm(ATSimulator &sim,
	ATUIState &uiState, ATMobileUIState &mobileState)
{
	auto quit = [&uiState]() {
		uiState.exitConfirmed = true;
		ATAndroid_RequestQuitAndRemoveTask();
		SDL_Event event{};
		event.type = SDL_EVENT_QUIT;
		SDL_PushEvent(&event);
	};

	const bool hasGame = mobileState.gameLoaded
		&& !ATGetLastBootMediaPathSDL3().empty();
	if (!hasGame) {
		if (ATUIGetConfirmOnExit())
			ShowConfirmDialog("Exit Emulator", "Quit Altirra?", quit);
		else
			quit();
		return;
	}

	auto discardAndQuit = [quit]() {
		if (ATMobileUI_ClearSuspendState())
			quit();
		else
			ShowInfoModal("Could not update recovery",
				"The startup checkpoint could not be retired. Altirra is still open.");
	};
	auto saveAndQuit = [&sim, &mobileState, quit]() {
		std::string error;
		if (ATMobileUI_SaveSuspendState(sim, mobileState, &error))
			quit();
		else
			ShowInfoModal("Could not save", error.c_str());
	};
	if (!ATUIGetConfirmOnExit()) {
		if (mobileState.saveStateOnExit)
			saveAndQuit();
		else
			discardAndQuit();
		return;
	}
	ShowConfirmDialog("Exit Emulator",
		"Save a checkpoint for Continue before exiting? "
		"Exit without saving keeps any earlier checkpoint.", saveAndQuit);
	s_confirmActionLabel = "Save & exit";
	s_confirmAlternateAction = discardAndQuit;
	s_confirmAlternateLabel = "Exit without saving";
}

// Hierarchical settings — definition lives in mobile_internal.h.
ATMobileSettingsPage s_settingsPage = ATMobileSettingsPage::Home;
ATMobileUIScreen s_settingsReturnScreen = ATMobileUIScreen::GameBrowser;
bool s_settingsReturnToNetplayHub = false;

// Firmware slot currently being picked within the Firmware sub-page.
// File scope so the header back button can close the picker.
ATFirmwareType s_fwPicker = kATFirmwareType_Unknown;

// Supported file extensions for Atari images
static bool IsSupportedExtension(const wchar_t *name) {
	const wchar_t *ext = wcsrchr(name, L'.');
	if (!ext) return false;
	ext++;

	VDStringW extLower;
	for (const wchar_t *p = ext; *p; ++p)
		extLower += (wchar_t)towlower(*p);

	static const wchar_t *kExtensions[] = {
		L"xex", L"atr", L"car", L"bin", L"rom", L"cas",
		L"dcm", L"atz", L"zip", L"gz", L"xfd", L"atx",
		L"obx", L"com", L"exe", L"pro", L"wav", L"a52", L"hyb",
		nullptr
	};

	for (const wchar_t **p = kExtensions; *p; ++p) {
		if (extLower == *p)
			return true;
	}
	return false;
}

static int CompareFileBrowserName(const VDStringW& a, const VDStringW& b) {
	const wchar_t *as = a.c_str();
	const wchar_t *bs = b.c_str();
	const size_t alen = a.size();
	const size_t blen = b.size();
	const size_t n = std::min(alen, blen);

	for (size_t i = 0; i < n; ++i) {
		wchar_t ca = as[i];
		wchar_t cb = bs[i];
		wchar_t la = std::towlower(ca);
		wchar_t lb = std::towlower(cb);
		if (la != lb)
			return la < lb ? -1 : 1;
	}

	if (alen != blen)
		return alen < blen ? -1 : 1;

	for (size_t i = 0; i < n; ++i) {
		if (as[i] != bs[i])
			return as[i] < bs[i] ? -1 : 1;
	}

	return 0;
}

static void SortFileBrowserEntries() {
	std::sort(s_fileBrowserEntries.begin(), s_fileBrowserEntries.end(),
		[](const FileBrowserEntry& a, const FileBrowserEntry& b) {
			if (a.isDirectory != b.isDirectory)
				return a.isDirectory > b.isDirectory;

			int cmp = 0;
			switch (s_fileBrowserSortKey) {
				case FileBrowserSortKey::Date:
					if (a.modifiedTime < b.modifiedTime)
						cmp = -1;
					else if (a.modifiedTime > b.modifiedTime)
						cmp = 1;
					break;
				case FileBrowserSortKey::Size:
					if (a.size < b.size)
						cmp = -1;
					else if (a.size > b.size)
						cmp = 1;
					break;
				case FileBrowserSortKey::Name:
					break;  // fall through to name tiebreak below
			}
			// Always tiebreak by name so equal sizes/dates stay stable
			// and the Name key sorts purely alphabetically.
			if (!cmp)
				cmp = CompareFileBrowserName(a.name, b.name);
			return s_fileBrowserSortAscending ? cmp < 0 : cmp > 0;
		});
}

static void RefreshFileBrowserFromZip() {
	s_fileBrowserEntries.clear();

	try {
		VDFileStream fs(s_zipArchivePath.c_str());
		VDZipArchive zip;
		zip.Init(&fs);

		VDStringW prefix = s_zipInternalDir;
		if (!prefix.empty() && prefix.back() != L'/')
			prefix += L'/';

		std::vector<VDStringW> seenDirs;
		sint32 n = zip.GetFileCount();
		for (sint32 i = 0; i < n; i++) {
			const VDZipArchive::FileInfo &info = zip.GetFileInfo(i);
			const VDStringW &rawName = info.mDecodedFileName;

			if (rawName.length() <= prefix.length())
				continue;
			if (!prefix.empty() &&
				wcsncmp(rawName.c_str(), prefix.c_str(), prefix.length()) != 0)
				continue;

			const wchar_t *remainder = rawName.c_str() + prefix.length();
			const wchar_t *slash = wcschr(remainder, L'/');

			if (slash) {
				VDStringW dirName(remainder, (size_t)(slash - remainder));
				bool already = false;
				for (const auto &d : seenDirs) {
					if (d == dirName) { already = true; break; }
				}
				if (!already) {
					seenDirs.push_back(dirName);
					FileBrowserEntry entry;
					entry.name = dirName;
					entry.fullPath = prefix + dirName;
					entry.isDirectory = true;
					s_fileBrowserEntries.push_back(std::move(entry));
				}
			} else {
				if (*remainder == 0)
					continue;
				VDStringW fileName(remainder);
				if (s_romFolderMode)
					continue;
				if (!s_showAllFiles && !IsSupportedExtension(fileName.c_str()))
					continue;
				FileBrowserEntry entry;
				entry.name = fileName;
				entry.fullPath = ATMakeVFSPathForZipFile(
					s_zipArchivePath.c_str(), rawName.c_str());
				entry.isDirectory = false;
				s_fileBrowserEntries.push_back(std::move(entry));
			}
		}
	} catch (...) {
		s_zipArchivePath.clear();
		s_zipInternalDir.clear();
	}

	SortFileBrowserEntries();
	s_fileBrowserNeedsRefresh = false;
}

void RefreshFileBrowser(const VDStringW &dir) {
	if (!s_zipArchivePath.empty()) {
		RefreshFileBrowserFromZip();
		return;
	}

	s_fileBrowserEntries.clear();
	s_fileBrowserDir = dir;

	VDStringA dirU8 = VDTextWToU8(VDStringW(dir));

	struct EnumCtx {
		VDStringW baseDir;
		std::vector<FileBrowserEntry> *entries;
		bool romMode;
	};

	EnumCtx ctx;
	ctx.baseDir = dir;
	if (!ctx.baseDir.empty() && ctx.baseDir.back() != L'/')
		ctx.baseDir += L'/';
	ctx.entries = &s_fileBrowserEntries;
	ctx.romMode = s_romFolderMode;

	auto callback = [](void *userdata, const char *dirname, const char *fname) -> SDL_EnumerationResult {
		EnumCtx *ctx = (EnumCtx *)userdata;

		if (fname[0] == '.')
			return SDL_ENUM_CONTINUE;

		VDStringW wname = VDTextU8ToW(VDStringA(fname));
		VDStringW fullPath = ctx->baseDir + wname;
		VDStringA fullPathU8 = VDTextWToU8(fullPath);

		FileBrowserEntry entry;
		entry.name = std::move(wname);
		entry.fullPath = std::move(fullPath);

		SDL_PathInfo info;
		if (SDL_GetPathInfo(fullPathU8.c_str(), &info)) {
			entry.isDirectory = (info.type == SDL_PATHTYPE_DIRECTORY);
			entry.modifiedTime = (uint64)info.modify_time;
			entry.size = (sint64)info.size;
		} else {
			entry.isDirectory = false;
		}

		if (ctx->romMode) {
			if (entry.isDirectory)
				ctx->entries->push_back(std::move(entry));
		} else if (s_archiveFilePickerMode) {
			// Only directories and archive files are selectable/visible
			// when the user is picking a ZIP archive — hide stray games
			// so the list is focused on the task.
			if (entry.isDirectory
				|| IsArchiveExtension(entry.name.c_str()))
			{
				ctx->entries->push_back(std::move(entry));
			}
		} else {
			if (entry.isDirectory || s_showAllFiles || IsSupportedExtension(entry.name.c_str()))
				ctx->entries->push_back(std::move(entry));
		}

		return SDL_ENUM_CONTINUE;
	};

	SDL_EnumerateDirectory(dirU8.c_str(), callback, &ctx);
	SortFileBrowserEntries();
	s_fileBrowserNeedsRefresh = false;
}

// -------------------------------------------------------------------------
// Init
// -------------------------------------------------------------------------

void ATMobileUI_Init() {
	// Enable ImGui gamepad nav once at startup.  Idempotent.
	ATMobileGamepad_Init();

	// 0) Restore file-browser sort preference (key + direction).
	LoadFileBrowserSortPrefs();

	// 1) Restore last-used browser dir from registry, if any.
	VDStringW saved = LoadFileBrowserDir();
	if (!saved.empty()) {
		s_fileBrowserDir = saved;
	} else {
#ifdef __ANDROID__
		// Prefer the public Downloads dir via Environment — this is the
		// same path users see when they drop files onto the phone via
		// ADB, Files app, or a file manager.  Chain through
		// SDL_GetUserFolder as an API-33+ fallback (SAF URIs), then
		// the app-private external dir, then config.
		const char *dl = ATAndroid_GetPublicDownloadsDir();
		if (dl && *dl) {
			s_fileBrowserDir = VDTextU8ToW(VDStringA(dl));
		} else {
			const char *dl2 = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
			if (dl2 && *dl2) {
				s_fileBrowserDir = VDTextU8ToW(VDStringA(dl2));
			} else {
				const char *ext = SDL_GetAndroidExternalStoragePath();
				if (ext && *ext)
					s_fileBrowserDir = VDTextU8ToW(VDStringA(ext));
				else
					s_fileBrowserDir = VDTextU8ToW(ATGetConfigDir());
			}
		}
#else
		const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME);
		if (home)
			s_fileBrowserDir = VDTextU8ToW(VDStringA(home));
		else
			s_fileBrowserDir = L"/";
#endif
	}
	s_fileBrowserNeedsRefresh = true;
}

bool ATMobileUI_IsFirstRun() {
	return !IsFirstRunComplete();
}

// Load persisted mobile config into a state object.  Exposed for
// main_sdl3.cpp to call right after creating g_mobileState so the
// settings are in place before the first layout computation.
void ATMobileUI_LoadConfig(ATMobileUIState &mobileState) {
	LoadMobileConfig(mobileState);
}

// Save persisted mobile config.  Called from the Settings panel on
// change and on explicit shutdown.
void ATMobileUI_SaveConfig(const ATMobileUIState &mobileState) {
	SaveMobileConfig(mobileState);
}

// ATMobileUI_ApplyVisualEffects + ATMobileUI_ApplyPerformancePreset
// have moved to mobile_visual_effects.cpp.

// Force the file browser to re-enumerate next frame.  Used after
// returning from the Android Settings app so any newly-granted
// "All files access" permission is reflected immediately.
void ATMobileUI_InvalidateFileBrowser() {
	s_fileBrowserNeedsRefresh = true;
}

// Suspend save-state: see mobile_suspend.cpp.

// -------------------------------------------------------------------------
// Menu button polling
// -------------------------------------------------------------------------

extern bool s_menuTapped;
static constexpr float kTouchOverlayTimeout = 4.0f;

static bool TouchOverlayAvailable() {
#ifdef ALTIRRA_NETPLAY_ENABLED
	if (ATNetplayUI_IsActive())
		return false;
#endif
	return !ATUIIsEmuErrorDialogOpen()
		&& !s_infoModalOpen && !s_confirmActive
		&& !ATEmotePicker::IsOpen()
		&& !ATDisplayRecovery::Active() && !ATDisplayAdvisor::Active();
}

static bool TouchMenuVisible(const ATMobileUIState &state) {
	return state.showHamburgerMenu
		&& (!state.autoHideTouchOverlay || state.topBarVisible);
}

static void UpdateTouchConsoleKeys(const ATMobileUIState &state) {
	ATTouchControls_SetConsoleKeysVisible(state.showTouchControls
		&& state.topBarEnabled && state.topBarVisible);
}

ATMobileTouchOverlayVisibility ATMobileUI_GetTouchOverlayVisibility(
	const ATUIState &uiState, const ATMobileUIState &state)
{
	if (!state.gameLoaded || state.currentScreen != ATMobileUIScreen::None
		|| !TouchOverlayAvailable())
		return {};

	const bool keyboardHere = uiState.showVirtualKeyboard
		&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay();
	const bool gameplay = (!uiState.showVirtualKeyboard || state.joystickWithKeyboard)
		&& state.showTouchControls
		&& (!state.autoHideTouchOverlay
			|| state.touchOverlayIdleSeconds < kTouchOverlayTimeout);
	// The keyboard already has its own console keys and Menu button.
	return { gameplay, gameplay && !keyboardHere && state.topBarEnabled
		&& state.topBarVisible, !keyboardHere && TouchMenuVisible(state) };
}

static bool ConsumeMenuTap() {
	if (s_menuTapped) {
		s_menuTapped = false;
		return true;
	}
	return false;
}

// -------------------------------------------------------------------------
// Hamburger menu
// -------------------------------------------------------------------------

static bool s_wasPausedBeforeMenu = false;
static bool s_menuPauseActive = false;

bool MobileSessionWasPaused(const ATSimulator& sim,
	const ATMobileUIState& mobileState)
{
	return s_menuPauseActive
		&& mobileState.currentScreen != ATMobileUIScreen::None
		? s_wasPausedBeforeMenu : sim.IsPaused();
}

void ATMobileUI_OpenMenu(ATSimulator &sim, ATMobileUIState &mobileState) {
	s_wasPausedBeforeMenu = sim.IsPaused();
	s_menuPauseActive = true;
	sim.Pause();
	ATUIVirtualKeyboard_ReleaseAll(sim);
	ATTouchControls_ReleaseAll();
	mobileState.currentScreen = ATMobileUIScreen::HamburgerMenu;
}

void ATMobileUI_CloseMenu(ATSimulator &sim, ATMobileUIState &mobileState) {
	const bool wasPaused = MobileSessionWasPaused(sim, mobileState);
	mobileState.currentScreen = ATMobileUIScreen::None;
	mobileState.touchOverlayIdleSeconds = 0.0f;
	s_menuPauseActive = false;
	if (!wasPaused)
		sim.Resume();
}

extern ATMobileUIState g_mobileState;

void ATMobileUI_SwitchToGameBrowser() {
	// Safe to set unconditionally — outside Gaming Mode the mobile
	// render path isn't invoked so currentScreen is inert.  Callers
	// that need the gating use ATUIIsGamingMode() themselves.
	g_mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
}


// -------------------------------------------------------------------------
// File browser
// -------------------------------------------------------------------------


// -------------------------------------------------------------------------
// Settings
// -------------------------------------------------------------------------


// -------------------------------------------------------------------------
// Mobile Disk Drive Manager — full-screen touch-first replacement for
// the desktop ATUIRenderDiskManager dialog.  Large 96dp rows per
// drive with clear Mount/Eject buttons, shows D1:-D4: by default and
// reveals D5:-D15: behind a disclosure.
// -------------------------------------------------------------------------


// -------------------------------------------------------------------------
// Mobile About panel — full-screen replacement for the desktop
// `About AltirraSDL` dialog (which is sized 420×220 px and looks
// tiny on a phone).  Centered title/subtitle, scrollable credits,
// and a big Close button that returns to the hamburger menu.
// -------------------------------------------------------------------------


// -------------------------------------------------------------------------
// Main render entry point
// -------------------------------------------------------------------------

void ATMobileUI_UpdateLayout(ATMobileUIState &mobileState, SDL_Window *window) {
	// Cache content scale for dp() helper, applying user's interface
	// scale preference on top of the physical DPI factor. Re-query the
	// physical scale each frame: mobile browsers and OS shells can
	// change DPR/content scale during rotation or when moving between
	// displays, and the touch layout must follow without an app restart.
	static constexpr float kInterfaceScaleFactors[] = { 0.75f, 1.0f, 1.25f };
	int scaleIdx = mobileState.interfaceScale;
	if (scaleIdx < 0 || scaleIdx > 2) scaleIdx = 1;
	float userScale = kInterfaceScaleFactors[scaleIdx];
	if (window) {
		SDL_DisplayID displayID = SDL_GetDisplayForWindow(window);
		float cs = SDL_GetDisplayContentScale(displayID);
		if (cs >= 1.0f && cs <= 4.0f)
			mobileState.layoutConfig.contentScale = cs;
	}
	s_contentScale = mobileState.layoutConfig.contentScale * userScale;

	ImGuiIO &io = ImGui::GetIO();
	io.FontGlobalScale = userScale;

	// Use ImGui's current frame size as the touch-layout source of
	// truth.  On WASM, CSS viewport/canvas changes during rotation can
	// update ImGui's DisplaySize before SDL_GetWindowSize() reflects the
	// same basis, which leaves the on-screen pad stretched while the
	// rest of the Gaming Mode UI has already adapted.
	int w = (int)(io.DisplaySize.x + 0.5f);
	int h = (int)(io.DisplaySize.y + 0.5f);
	if (w <= 0 || h <= 0)
		SDL_GetWindowSize(window, &w, &h);

	// Query Android safe-area insets (status bar, nav bar, cutout).
	// Zero on desktop.  Cached — only re-queried when the window was
	// resized (insets cache is invalidated from main_sdl3.cpp).
#ifdef __ANDROID__
	ATSafeInsets androidInsets = ATAndroid_GetSafeInsets();
	ATTouchLayoutInsets insets;
	insets.top    = androidInsets.top;
	insets.bottom = androidInsets.bottom;
	insets.left   = androidInsets.left;
	insets.right  = androidInsets.right;
#else
	ATTouchLayoutInsets insets;
#endif

	// Update layout if screen size, config, or insets changed
	const int fireButtons = ATTouchControls_GetFireButtonCount();
	const bool keyboardVisible = g_uiState.showVirtualKeyboard
		&& mobileState.UseJoystickWithKeyboard()
		&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay();
	if (w != mobileState.layout.screenW || h != mobileState.layout.screenH
		|| keyboardVisible != mobileState.layout.keyboardVisible
		|| fireButtons != mobileState.layout.fireButtons
		|| mobileState.layoutConfig.controlSize != mobileState.layout.lastControlSize
		|| mobileState.layoutConfig.contentScale != mobileState.layout.lastContentScale
		|| insets.top    != mobileState.layout.lastInsets.top
		|| insets.bottom != mobileState.layout.lastInsets.bottom
		|| insets.left   != mobileState.layout.lastInsets.left
		|| insets.right  != mobileState.layout.lastInsets.right)
	{
		auto config = mobileState.layoutConfig;
		config.fireButtons = fireButtons;
		config.keyboardVisible = keyboardVisible;
		ATTouchLayout_Update(mobileState.layout, w, h, config, insets);
	}
}

void ATMobileUI_Render(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window)
{
	ImGuiIO &io = ImGui::GetIO();
	// First run: show the shortened FirstRunWizard for Gaming-Mode
	// visitors who haven't completed it yet.  Two key gates:
	//
	//   1. We're in Gaming Mode and on the gameplay screen (None) —
	//      the wizard takes the whole canvas, so it must not race
	//      with another full-screen mobile screen (file browser,
	//      settings, etc.).
	//   2. !IsFirstRunComplete() — registry "Mobile/FirstRunComplete".
	//
	// We INTENTIONALLY no longer short-circuit on the Desktop wizard's
	// "ShownSetupWizard" flag: that flag is set unconditionally by
	// main_sdl3.cpp on the very first run (line ~2372) before the loop
	// starts, so checking it here would cause this branch to fire on
	// every fresh install except the first frame — i.e. NEVER show the
	// shortened wizard for any Gaming-Mode user.  The two flags now
	// track independent first-run UXes:
	//   ShownSetupWizard          → Desktop multi-page Wiz_Open path
	//   Mobile/FirstRunComplete   → Gaming-Mode shortened FirstRunWizard
	//
	// Explicit media launches skip the wizard. The
	// startup gate in main_sdl3.cpp covers their defaults
	// before any frame renders, AND those visitors mark
	// FirstRunComplete via the silent-apply path so this branch
	// stays dormant.  See main_sdl3.cpp's first-run silent-defaults
	// block.
	if (mobileState.currentScreen == ATMobileUIScreen::None
		&& !IsFirstRunComplete())
	{
		mobileState.currentScreen = ATMobileUIScreen::FirstRunWizard;
	}

	// Park the Atari keyboard during a trip through the pause menu or
	// Settings. A different screen (for example Game Library) ends that trip.
	if (mobileState.currentScreen != ATMobileUIScreen::None
		&& !mobileState.IsPauseMenuScreen()
		&& uiState.showVirtualKeyboard)
	{
		ATUIVirtualKeyboard_ReleaseAll(sim);
		uiState.showVirtualKeyboard = false;
	}

	// Check for menu button tap
	if (ConsumeMenuTap() && mobileState.currentScreen == ATMobileUIScreen::None)
		ATMobileUI_OpenMenu(sim, mobileState);

	// Something other than the browser's own buttons can leave it, such as
	// opening the library or a shortcut. Its mode must not outlive it.
	if (mobileState.currentScreen != ATMobileUIScreen::FileBrowser)
		ResetFileBrowserModes();

	// Tell the joystick layer whether the gamepad belongs to the UI
	// this frame.  Also factors in the modal sheet so dialogs that
	// pop up over the emulator (e.g. confirm/error) capture the gamepad.
	bool uiOwns = (mobileState.currentScreen != ATMobileUIScreen::None)
		|| s_infoModalOpen || s_confirmActive || GameBrowser_IsVariantPickerOpen()
		|| ATUIIsFileDialogPaused() || ATMobileUI_DialogScreenOwnsInput()
		|| ATUIIsEmuErrorDialogOpen() || ATDisplayRecovery::Active() || ATDisplayAdvisor::Active();
#ifdef ALTIRRA_NETPLAY_ENABLED
	if (ATNetplayUI_IsActive()) uiOwns = true;
#endif
	ATMobileGamepad_SetUIOwning(uiOwns);

	// ImGui can assign a default item while leaving navigation hidden
	// after touch input. A gamepad then cannot activate that item until
	// the user moves the cursor. Reveal it on screen entry or connection.
	static ATMobileUIScreen previousScreen = ATMobileUIScreen::None;
	static bool previousUIOwns = false;
	static bool previousHasGamepad = false;
	const bool hasGamepad = (io.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
	if (uiOwns && hasGamepad && (!previousUIOwns || !previousHasGamepad
		|| previousScreen != mobileState.currentScreen))
		ImGui::SetNavCursorVisible(true);
	previousScreen = mobileState.currentScreen;
	previousUIOwns = uiOwns;
	previousHasGamepad = hasGamepad;

	if (ATMobileUI_HasDialog()) {
		RenderMobileModalSheet(mobileState);
		return;
	}
	if (GameBrowser_IsVariantPickerOpen()) {
		GameBrowser_RenderOverlays(sim, mobileState);
		return;
	}

#ifdef ALTIRRA_NETPLAY_ENABLED
	// Netplay overlay renders on top of any mobile screen when active.
	// We set the SDL3 safe-area insets so the sheet body respects
	// display cutouts / gesture nav on Android.
	//
	// Exception: when the main Game Browser is running in picker mode
	// (netplay's "Pick from Library" handoff), we still render netplay
	// for its toasts + HUD, but fall through to the mobile screen
	// switch so the browser is visible underneath.  Without this the
	// early-return below would skip the switch(currentScreen) block
	// entirely and the user would see the bare emulator canvas instead
	// of the library picker.
	if (ATNetplayUI_IsActive()) {
		const auto &insets = mobileState.layout.insets;
		ATNetplayUI::ATNetplayUI_SetSafeAreaInsets(
			insets.top, insets.bottom, insets.left, insets.right);
		ATNetplayUI_RenderMobile(sim, uiState, mobileState, window);
		if (!GameBrowser_IsPickerActive()) return;
	}
	// Even when the Online Play overlay is closed, the in-session
	// HUD ("LIVE / Frame / Peer / Disconnect") needs to render during
	// Lockstepping so the user can see connection health and end the
	// session.  RenderMobile early-returns on Closed for the dispatch
	// half, and the HUD is cheap to call every frame (internal no-op
	// when not Lockstepping).
	ATNetplayUI_RenderMobile(sim, uiState, mobileState, window);
#endif

	const bool touchOverlayAvailable =
		mobileState.currentScreen == ATMobileUIScreen::None
		&& mobileState.gameLoaded && TouchOverlayAvailable();
	if (!touchOverlayAvailable)
		ATTouchControls_SetConsoleKeysVisible(false);

	// External UI commands can hide the controls without going through
	// OpenMenu. Release any fingers whose controls just disappeared.
	const bool keyboardOnly = uiState.showVirtualKeyboard
		&& !mobileState.UseJoystickWithKeyboard()
		&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay();
	if ((!touchOverlayAvailable || keyboardOnly) && ATTouchControls_IsActive())
		ATTouchControls_ReleaseAll();

	switch (mobileState.currentScreen) {
	case ATMobileUIScreen::None:
		// In gaming mode, None means "emulation active". If somehow
		// we land here with no game loaded, redirect to the library.
		if (!mobileState.gameLoaded) {
			mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
			break;
		}

		if (keyboardOnly) {
			ATTouchControls_SetConsoleKeysVisible(false);
			break;
		}
		if (touchOverlayAvailable) {
			const bool held = ATTouchControls_IsActive();
			const bool holdTopBar = mobileState.autoHideTouchOverlay
				? ATTouchControls_IsTopBarActive() : held;
			if (held)
				mobileState.touchOverlayIdleSeconds = 0.0f;
			else if (mobileState.touchOverlayIdleSeconds < kTouchOverlayTimeout)
				mobileState.touchOverlayIdleSeconds += io.DeltaTime;

			if (mobileState.topBarVisible) {
				if (holdTopBar)
					mobileState.topBarTimer = 0.0f;
				else
					mobileState.topBarTimer += io.DeltaTime;
				if (mobileState.topBarTimer >= kTouchOverlayTimeout)
					mobileState.topBarVisible = false;
			}

			const auto visible = ATMobileUI_GetTouchOverlayVisibility(uiState, mobileState);
			ATTouchControls_SetConsoleKeysVisible(visible.console);
			ATTouchControls_Render(mobileState.layout, mobileState.layoutConfig,
				visible.gameplay, visible.menu);
		}
		break;

	case ATMobileUIScreen::HamburgerMenu:
		RenderHamburgerMenu(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::FileBrowser:
		RenderFileBrowser(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::Settings:
		RenderSettings(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::FirstRunWizard:
		RenderFirstRunWizard(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::About:
		RenderMobileAbout(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::DiskManager:
		RenderMobileDiskManager(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::GameBrowser:
		RenderGameBrowser(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::GameDetails:
		RenderGameDetails(sim, uiState, mobileState, window);
		break;

	case ATMobileUIScreen::SetupWizard:
		RenderMobileSetupWizard(sim, uiState, mobileState, window);
		break;
	}

	// Global overlays: variant picker can be opened from both the
	// Game Browser (boot mode) and the Disk Drives "Select" button
	// (swap mode), so it has to render on every screen.
	if (!ATMobileUI_HasDialog())
		GameBrowser_RenderOverlays(sim, mobileState);

	// Global mobile dialog sheet — implementation in mobile_dialogs.cpp.
	RenderMobileModalSheet(mobileState);
}

// -------------------------------------------------------------------------
// Event handling
// -------------------------------------------------------------------------

// Fingers that began their touch sequence on the in-game overlay (touch
// controls, console buttons, hamburger button).  We must continue to
// swallow MOTION/UP events for these fingers even after a screen
// transition (e.g. menu opens), otherwise ImGui sees the synthetic
// FINGER_UP and treats it as a click on whatever item happens to be
// under the finger — typically the close button or the first menu row.
namespace {
	struct GameFinger {
		SDL_FingerID id;
		bool keyboard;
	};
	std::vector<GameFinger> s_gameOwnedFingers;
}

bool ATMobileUI_HandleEvent(const SDL_Event &ev, ATMobileUIState &mobileState) {
	const bool fingerRelease = ev.type == SDL_EVENT_FINGER_UP
		|| ev.type == SDL_EVENT_FINGER_CANCELED;
	const bool fingerDown = ev.type == SDL_EVENT_FINGER_DOWN;
	const bool isFinger = fingerDown || fingerRelease
		|| ev.type == SDL_EVENT_FINGER_MOTION;
	const bool inGame = mobileState.currentScreen == ATMobileUIScreen::None
		&& mobileState.gameLoaded;
	const bool overlayAvailable = inGame && TouchOverlayAvailable();

	if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST
		|| ev.type == SDL_EVENT_WILL_ENTER_BACKGROUND
		|| ev.type == SDL_EVENT_DID_ENTER_BACKGROUND)
		s_gameOwnedFingers.clear();

	if (isFinger) {
		if (overlayAvailable)
			mobileState.touchOverlayIdleSeconds = 0.0f;

		const auto owned = std::find_if(s_gameOwnedFingers.begin(),
			s_gameOwnedFingers.end(), [&](const GameFinger &finger) {
				return finger.id == ev.tfinger.fingerID;
			});
		if (owned != s_gameOwnedFingers.end()) {
			// A reused ID must first cancel its previous owner, even
			// when the new press lands on a different input surface.
			SDL_Event routed = ev;
			if (fingerDown)
				routed.type = SDL_EVENT_FINGER_CANCELED;
			if (owned->keyboard)
				ATUIVirtualKeyboard_HandleEvent(routed, g_sim, true);
			else
				ATTouchControls_HandleEvent(routed, mobileState.layout,
					mobileState.layoutConfig, true, true);
			if (fingerDown || fingerRelease)
				s_gameOwnedFingers.erase(owned);
			if (!fingerDown)
				return true;
		}

		if (!overlayAvailable)
			return false;

		const bool keyboardHere = g_uiState.showVirtualKeyboard
			&& !ATUIVirtualKeyboard_IsOnSecondaryDisplay();
		if (keyboardHere) {
			if (!fingerDown)
				return true;
			// Keyboard gaps must not activate hidden top-bar controls.
			if (ATUIVirtualKeyboard_HandleEvent(ev, g_sim, true)
				|| !mobileState.UseJoystickWithKeyboard()
				|| !ATTouchControls_IsGameplayZone(mobileState.layout,
					ev.tfinger.x, ev.tfinger.y))
			{
				s_gameOwnedFingers.push_back({ev.tfinger.fingerID, true});
				return true;
			}
			ATTouchControls_SetConsoleKeysVisible(false);
		}

		const float x = ev.tfinger.x;
		const float y = ev.tfinger.y;
		const bool inTopBar = mobileState.layout.topBar.Contains(x, y);
		const bool gameplayControls = mobileState.showTouchControls
			&& (!g_uiState.showVirtualKeyboard || mobileState.joystickWithKeyboard);
		const bool inPlayZone = gameplayControls && !inTopBar
			&& ATTouchControls_IsGameplayZone(mobileState.layout, x, y);
		if (!keyboardHere && fingerDown && (mobileState.autoHideTouchOverlay ? !inPlayZone : inTopBar)) {
			const bool wakingTopBar = !mobileState.topBarVisible
				&& ((gameplayControls && mobileState.topBarEnabled)
					|| (mobileState.autoHideTouchOverlay && mobileState.showHamburgerMenu));
			mobileState.topBarTimer = 0.0f;
			mobileState.topBarVisible = true;
			UpdateTouchConsoleKeys(mobileState);
			if (wakingTopBar) {
				// The reveal gesture must finish before a newly visible
				// Start, Fast Forward or Menu button can fire.
				s_gameOwnedFingers.push_back({ev.tfinger.fingerID, false});
				return true;
			}
		}

		const bool consumed = ATTouchControls_HandleEvent(ev, mobileState.layout,
			mobileState.layoutConfig, gameplayControls,
			!keyboardHere && TouchMenuVisible(mobileState));
		if (consumed && fingerDown)
			s_gameOwnedFingers.push_back({ev.tfinger.fingerID, false});
		return consumed;
	}

	// Desktop mouse fallback for the menu. Ignore SDL's synthetic mouse
	// events because their finger events have already been routed above.
	const bool mouseDown = ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
	if (overlayAvailable
		&& (!g_uiState.showVirtualKeyboard || ATUIVirtualKeyboard_IsOnSecondaryDisplay())
		&& (mouseDown || ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
		&& ev.button.which != SDL_TOUCH_MOUSEID
		&& ev.button.button == SDL_BUTTON_LEFT)
	{
		if (mouseDown && mobileState.autoHideTouchOverlay) {
			mobileState.touchOverlayIdleSeconds = 0.0f;
			mobileState.topBarTimer = 0.0f;
			const bool wakingMenu = mobileState.showHamburgerMenu
				&& !mobileState.topBarVisible
				&& mobileState.layout.btnMenu.Contains(ev.button.x, ev.button.y);
			mobileState.topBarVisible = true;
			UpdateTouchConsoleKeys(mobileState);
			if (wakingMenu)
				return true;
		}

		return ATTouchControls_HandleEvent(ev, mobileState.layout,
			mobileState.layoutConfig, mobileState.showTouchControls,
			TouchMenuVisible(mobileState));
	}

	return false;
}

void ATMobileUI_OpenFileBrowser(ATMobileUIState &mobileState) {
	ResetFileBrowserModes();
	mobileState.currentScreen = ATMobileUIScreen::FileBrowser;
	s_fileBrowserNeedsRefresh = true;
#ifdef __ANDROID__
	// Lazy permission request — only the first time the user actually
	// needs storage access.
	if (!IsPermissionAsked()) {
		ATAndroid_RequestStoragePermission();
		SetPermissionAsked();
	}
#endif
}

void ATMobileUI_OpenSettings(ATMobileUIState &mobileState) {
	mobileState.currentScreen = ATMobileUIScreen::Settings;
}

void ATMobileUI_OpenOnlinePlaySettings() {
	// Remember whichever mobile screen the user was on before the
	// netplay overlay opened, so back from Settings returns them to
	// it (usually None = emulator, HamburgerMenu, or GameBrowser).
	s_settingsReturnScreen = g_mobileState.currentScreen;
	s_settingsReturnToNetplayHub = true;
	s_settingsPage = ATMobileSettingsPage::OnlinePlay;
	g_mobileState.currentScreen = ATMobileUIScreen::Settings;
}
