//	AltirraSDL - Mobile UI (split from ui_mobile.cpp Phase 3b)
//	Verbatim move; helpers/state shared via mobile_internal.h.

#include <stdafx.h>
#include "../dialogs/ui_media_url.h"
#include <cwctype>
#include <cctype>
#include <vector>
#include <algorithm>
#include <functional>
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
#include <at/atcore/media.h>
#include <at/atcore/vfs.h>
#include <at/atio/image.h>

#include "ui_mobile.h"
#include "ui_main.h"
#include "../../app/disk_state.h"   // ATResolveDiskMount
#include "touch_controls.h"
#include "touch_widgets.h"
#include "simulator.h"
#include "gtia.h"
#include <at/ataudio/pokey.h>
#include "diskinterface.h"
#include "disk.h"
#include <at/atio/diskimage.h>
#include "options.h"
#include "mediamanager.h"
#include "firmwaremanager.h"
#include "uiaccessors.h"
#include "uitypes.h"
#include "constants.h"
#include "display_backend.h"
#include "android_platform.h"
#include <at/ataudio/audiooutput.h>
#include "altirra_icons.h"

#include "mobile_internal.h"
#include "options.h"
#include "../gamelibrary/game_library.h"

extern ATSimulator g_sim;
extern ATOptions g_ATOptions;
extern VDStringA ATGetConfigDir();
extern void ATRegistryFlushToDisk();
extern IDisplayBackend *ATUIGetDisplayBackend();

// -------------------------------------------------------------------------
// Quick-filter helpers (mirror the Game Library search UX)
// -------------------------------------------------------------------------
namespace {
	// Set true the frame the search bar should grab keyboard focus.
	bool s_fbFocusSearchInput = false;
	// Set true when search is opened pre-filled (letter key) so the
	// InputText callback parks the caret at the end of the text.
	bool s_fbSearchCursorToEnd = false;

	int FileBrowserSearchCallback(ImGuiInputTextCallbackData *data) {
		if (s_fbSearchCursorToEnd) {
			data->CursorPos = data->BufTextLen;
			data->SelectionStart = data->SelectionEnd = data->BufTextLen;
			s_fbSearchCursorToEnd = false;
		}
		return 0;
	}
}

void NavigateUp() {
	if (!s_zipArchivePath.empty()) {
		if (s_zipInternalDir.empty()) {
			s_zipArchivePath.clear();
		} else {
			VDStringW d = s_zipInternalDir;
			while (!d.empty() && d.back() == L'/')
				d.pop_back();
			const wchar_t *base = d.c_str();
			const wchar_t *lastSlash = wcsrchr(base, L'/');
			if (lastSlash)
				s_zipInternalDir.assign(base, (size_t)(lastSlash - base));
			else
				s_zipInternalDir.clear();
		}
		s_fileBrowserNeedsRefresh = true;
		return;
	}

	if (s_fileBrowserDir.empty() || s_fileBrowserDir == L"/")
		return;

	VDStringW parent = s_fileBrowserDir;
	while (!parent.empty() && parent.back() == L'/')
		parent.pop_back();
	for (size_t i = parent.size(); i > 0; --i) {
		if (parent[i - 1] == L'/') {
			if (i > 1)
				parent.resize(i - 1);
			else
				parent.resize(1);
			s_fileBrowserDir = parent;
			s_fileBrowserNeedsRefresh = true;
			SaveFileBrowserDir(s_fileBrowserDir);
			return;
		}
	}
	s_fileBrowserDir = L"/";
	s_fileBrowserNeedsRefresh = true;
	SaveFileBrowserDir(s_fileBrowserDir);
}

// Jump to a well-known directory.  Used by the shortcut buttons so a
// user who has navigated into an empty/dead folder can always get back
// to somewhere useful.
void JumpToDirectory(const char *u8path) {
	s_zipArchivePath.clear();
	s_zipInternalDir.clear();
	s_fileBrowserDir = VDTextU8ToW(VDStringA(u8path));
	s_fileBrowserNeedsRefresh = true;
	SaveFileBrowserDir(s_fileBrowserDir);
}

void RenderFileBrowser(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window)
{
#ifdef __ANDROID__
	// Lazy permission request — only fires the pre-API-30 runtime
	// dialog.  On API 30+ this is a no-op because we rely on
	// MANAGE_EXTERNAL_STORAGE, which requires a Settings page visit,
	// handled via a dedicated banner below.
	if (!IsPermissionAsked()) {
		ATAndroid_RequestStoragePermission();
		SetPermissionAsked();
	}

	// Detect "permission just granted" transitions every frame.  Relying
	// on SDL_EVENT_DID_ENTER_FOREGROUND is unreliable for the
	// MANAGE_EXTERNAL_STORAGE flow: some OEM skins/overlays grant access
	// without fully backgrounding the app, or fire the foreground event
	// before the user has actually returned.  Polling the JNI call each
	// frame (it is cheap) catches every grant scenario.  When the state
	// flips from denied → granted, force a re-enumeration so the
	// previously-hidden files in /sdcard/Download (and other user
	// folders) show up without the user having to navigate away and
	// back or re-open the browser.
	{
		static bool s_prevStoragePermission = true;
		bool curPerm = ATAndroid_HasStoragePermission();
		if (curPerm && !s_prevStoragePermission)
			s_fileBrowserNeedsRefresh = true;
		s_prevStoragePermission = curPerm;
	}
#endif
	if (s_fileBrowserNeedsRefresh)
		RefreshFileBrowser(s_fileBrowserDir);

	// Auto-clear the quick filter whenever the displayed location changes
	// (navigate up/into a folder, shortcut jump, ZIP enter/exit).  Handled
	// in one place here so every navigation path is covered, while sort /
	// "All files" toggles keep the same location and thus keep the filter.
	bool locationChanged = false;
	{
		static VDStringW s_lastBrowseLoc;
		VDStringW loc = s_fileBrowserDir;
		loc += L'\n';
		loc += s_zipArchivePath;
		loc += L'\n';
		loc += s_zipInternalDir;
		if (loc != s_lastBrowseLoc) {
			ClearFileBrowserSearch();
			s_lastBrowseLoc = loc;
			locationChanged = true;
		}
	}

	ImGuiIO &io = ImGui::GetIO();

	// Full-screen palette-aware background so the browser stays the same
	// tint as About / Disk Manager / Settings.
	{
		const ATMobilePalette &bgPal = ATMobileGetPalette();
		ImGui::GetBackgroundDrawList()->AddRectFilled(
			ImVec2(0, 0), io.DisplaySize, bgPal.windowBg);
	}

	// Inset inside the safe area so the header and list don't clash
	// with the Android status bar or gesture nav.
	float insetT = (float)mobileState.layout.insets.top;
	float insetB = (float)mobileState.layout.insets.bottom;
	float insetL = (float)mobileState.layout.insets.left;
	float insetR = (float)mobileState.layout.insets.right;
	ImGui::SetNextWindowPos(ImVec2(insetL, insetT));
	ImGui::SetNextWindowSize(ImVec2(
		io.DisplaySize.x - insetL - insetR,
		io.DisplaySize.y - insetT - insetB));

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoBackground;

	if (ImGui::Begin("##FileBrowser", nullptr, flags)) {
		const bool focusDestination = locationChanged && !ImGui::IsWindowAppearing()
			&& !s_confirmActive && !s_infoModalOpen;
		// ESC / B-button / Backspace navigates back (same as "<" arrow).
		if (!MobileDialogOwnsInput()) {
			bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
			if (!ImGui::IsAnyItemActive()) {
				back = back
					|| ImGui::IsKeyPressed(ImGuiKey_Escape, false)
					|| ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
			}
			if (back) {
				s_zipArchivePath.clear();
				s_zipInternalDir.clear();
				if (s_diskMountTargetDrive >= 0) {
					s_diskMountTargetDrive = -1;
					mobileState.currentScreen = ATMobileUIScreen::DiskManager;
				} else if (s_folderPickerMode) {
					s_folderPickerMode = false;
					s_folderPickerCallback = nullptr;
					mobileState.currentScreen = s_folderPickerReturnScreen;
				} else if (s_archiveFilePickerMode) {
					s_archiveFilePickerMode = false;
					s_archiveFilePickerCallback = nullptr;
					s_fileBrowserNeedsRefresh = true;
					mobileState.currentScreen = s_archiveFilePickerReturnScreen;
				} else if (s_romFolderMode) {
					s_romFolderMode = false;
					mobileState.currentScreen = ATMobileUIScreen::Settings;
				} else {
					mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
				}
			}
		}

		// Header bar
		float headerH = dp(48.0f);
		ImVec2 backBtnSize(dp(48.0f), headerH);

		if (focusDestination && s_fileBrowserEntries.empty())
			ImGui::SetKeyboardFocusHere();
		if (ATTouchButton("<", backBtnSize, ATTouchButtonStyle::Subtle)) {
			s_zipArchivePath.clear();
			s_zipInternalDir.clear();
			if (s_diskMountTargetDrive >= 0) {
				s_diskMountTargetDrive = -1;
				mobileState.currentScreen = ATMobileUIScreen::DiskManager;
			} else if (s_folderPickerMode) {
				s_folderPickerMode = false;
				s_folderPickerCallback = nullptr;
				mobileState.currentScreen = s_folderPickerReturnScreen;
			} else if (s_archiveFilePickerMode) {
				s_archiveFilePickerMode = false;
				s_archiveFilePickerCallback = nullptr;
				s_fileBrowserNeedsRefresh = true;
				mobileState.currentScreen = s_archiveFilePickerReturnScreen;
			} else if (s_romFolderMode) {
				s_romFolderMode = false;
				mobileState.currentScreen = ATMobileUIScreen::Settings;
			} else {
				mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
			}
		}
		ImGui::SameLine();

		const char *title;
		if (s_diskMountTargetDrive >= 0) {
			static char mountTitle[32];
			snprintf(mountTitle, sizeof(mountTitle),
				"Mount into D%d:", s_diskMountTargetDrive + 1);
			title = mountTitle;
		} else if (s_folderPickerMode) {
			title = s_folderPickerTitle ? s_folderPickerTitle : "Select Folder";
		} else if (s_archiveFilePickerMode) {
			title = "Select ZIP Archive";
		} else if (s_romFolderMode) {
			title = "Select Firmware Folder";
		} else {
			title = "Load Game";
		}
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (headerH - ImGui::GetTextLineHeight()) * 0.5f);
		ImGui::Text("%s", title);

		ImGui::Separator();

		{
			VDStringA dirU8;
			if (!s_zipArchivePath.empty()) {
				VDStringA zipName = VDTextWToU8(
					VDStringW(VDFileSplitPath(s_zipArchivePath.c_str())));
				VDStringA intDir = VDTextWToU8(s_zipInternalDir);
				if (intDir.empty())
					dirU8.sprintf("%s/", zipName.c_str());
				else
					dirU8.sprintf("%s/%s/", zipName.c_str(), intDir.c_str());
			} else {
				dirU8 = VDTextWToU8(s_fileBrowserDir);
			}
			const char *display = dirU8.c_str();

			const char *p = dirU8.c_str() + dirU8.length();
			int slashes = 0;
			while (p > dirU8.c_str()) {
				--p;
				if (*p == '/' && ++slashes == 2) break;
			}
			char shortPath[256];
			if (slashes >= 2 && p > dirU8.c_str()) {
				snprintf(shortPath, sizeof(shortPath), "...%s", p);
				display = shortPath;
			}

			{
				const ATMobilePalette &palFB = ATMobileGetPalette();
				ImGui::PushStyleColor(ImGuiCol_Text,
					ATMobileCol(palFB.textMuted));
				ImGui::TextUnformatted(display);
				ImGui::PopStyleColor();
			}
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
				ImGui::SetTooltip("%s", dirU8.c_str());
		}

#ifdef __ANDROID__
		// Storage permission banner — if the user hasn't granted
		// "All files access" yet, show a prominent prompt explaining
		// the situation and offering a button that jumps straight to
		// the system Settings page.  This is the ONLY way to read
		// arbitrary .xex/.atr files outside the app-private directory
		// on Android 11+ (scoped storage) without going through SAF.
		if (!ATAndroid_HasStoragePermission()) {
			// Palette-aware danger banner.  Build a ~25%-alpha overlay
			// from the palette's semantic red so the banner reads as
			// "warning" on both Dark (tinted near-black) and Light
			// (rose on off-white) themes.
			const ATMobilePalette &bPal = ATMobileGetPalette();
			ImVec4 bannerBg = ATMobileCol(bPal.danger);
			bannerBg.w = bPal.dark ? 0.30f : 0.16f;
			ImGui::PushStyleColor(ImGuiCol_ChildBg, bannerBg);
			ImGui::PushStyleColor(ImGuiCol_Border,
				ATMobileCol(bPal.danger));
			ImGui::BeginChild("PermBanner",
				ImVec2(0, 0),
				ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY
					| ImGuiChildFlags_NavFlattened);
			ImGui::Spacing();
			// Title uses the danger colour directly so the red reads
			// against *either* the dark or the light banner fill.
			ImGui::TextColored(ATMobileCol(bPal.danger),
				"Storage access required");
			ImGui::PushStyleColor(ImGuiCol_Text, ATMobileCol(bPal.text));
			ImGui::TextWrapped(
				"To see ROM and disk image files in /sdcard/Download "
				"and other user folders, Altirra needs the system "
				"\"All files access\" permission.  This is a special "
				"permission you grant from Android Settings.");
			ImGui::PopStyleColor();
			ImGui::Spacing();
			if (ATTouchButton("Open Settings to Grant Access",
				ImVec2(-1, dp(48.0f)),
				ATTouchButtonStyle::Danger, ICON_MD_SETTINGS))
			{
				ATAndroid_OpenManageStorageSettings();
				ShowInfoModal("Grant Access",
					"Find \"Altirra\" in the \"All files access\" "
					"list in Settings and enable it, then return "
					"to the app and the file list will refresh.");
			}
			ImGui::EndChild();
			ImGui::PopStyleColor(2);
			ImGui::Spacing();
		}
#endif

		// Shortcut + navigation bar — a single row (with wrapping)
		// that contains ".." (up), location shortcuts, and "/".
		// Merging Up into the shortcut row eliminates a whole row of
		// chrome, giving more space to the file list in landscape.
		//
		// The active shortcut (whose path is a prefix of the current
		// directory) is highlighted so the user can orient at a glance.
		// When multiple shortcuts match (e.g. Downloads is inside
		// Internal), the longest prefix wins.
		{
			float shortcutH = dp(44.0f);
			const ImGuiStyle &style = ImGui::GetStyle();
			float availRight = ImGui::GetCursorScreenPos().x
				+ ImGui::GetContentRegionAvail().x;

			auto sameLineIfFits = [&](float nextW) {
				float afterPrev = ImGui::GetItemRectMax().x
					+ style.ItemSpacing.x;
				if (afterPrev + nextW <= availRight)
					ImGui::SameLine();
			};

			// --- Determine which shortcut is "active" (longest
			// prefix match against the current directory) ---
			VDStringA dirU8 = VDTextWToU8(s_fileBrowserDir);
			const char *activePath = nullptr;
			size_t activeLen = 0;

			auto checkActive = [&](const char *path) {
				if (!path || !*path) return;
				size_t len = strlen(path);
				// Strip trailing slash for comparison.
				while (len > 1 && path[len - 1] == '/') --len;
				if (len <= activeLen) return;
				if (dirU8.length() < len) return;
				if (strncmp(dirU8.c_str(), path, len) != 0) return;
				// Must match at a path boundary.
				if (dirU8.length() > len && dirU8[len] != '/') return;
				activePath = path;
				activeLen = len;
			};

			// Check Downloads.
#ifdef __ANDROID__
			const char *dlPath = ATAndroid_GetPublicDownloadsDir();
			if (!dlPath || !*dlPath) dlPath = "/storage/emulated/0/Download";
			checkActive(dlPath);
#else
			// Copy SDL strings — SDL_GetUserFolder may use a shared
			// internal buffer that a second call could overwrite.
			VDStringA dlPathStr, homePathStr;
			{
				const char *p = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
				if (p) dlPathStr = p;
			}
			{
				const char *p = SDL_GetUserFolder(SDL_FOLDER_HOME);
				if (p) homePathStr = p;
			}
			const char *dlPath = dlPathStr.empty()
				? nullptr : dlPathStr.c_str();
			const char *homePath = homePathStr.empty()
				? nullptr : homePathStr.c_str();
			if (dlPath) checkActive(dlPath);
			if (homePath) checkActive(homePath);
#endif

			// "/" is the fallback — only active if nothing else matched.
			if (!activePath)
				checkActive("/");

			// Helper: ATTouchButton variant for a shortcut chip.  Active
			// = Accent (palette-coloured fill), inactive = Neutral card
			// gradient — both are theme-aware without manual push/pop.
			auto chipStyle = [](bool active) {
				return active ? ATTouchButtonStyle::Accent
				              : ATTouchButtonStyle::Neutral;
			};

			// --- ".." (Up) — first in the row for easy reach ---
			// Minimum width so the button is a comfortable touch target
			// even though the label is only two characters.
			{
				bool atRoot = s_zipArchivePath.empty()
					&& (s_fileBrowserDir.empty()
						|| s_fileBrowserDir == L"/");
				if (atRoot) {
					ImGui::BeginDisabled();
				}
				float upW = dp(64.0f);
				if (ATTouchButton("..##up", ImVec2(upW, shortcutH)))
					NavigateUp();
				if (atRoot) {
					ImGui::EndDisabled();
				}
			}

			// --- Downloads ---
			{
				bool active = dlPath && activePath
					&& activeLen == strlen(dlPath)
					&& strncmp(activePath, dlPath, activeLen) == 0;
				float btnW = ImGui::CalcTextSize("Downloads").x
					+ dp(16.0f) * 2.0f;
				sameLineIfFits(btnW);
				if (ATTouchButton("Downloads", ImVec2(0, shortcutH),
					chipStyle(active)))
				{
#ifdef __ANDROID__
					JumpToDirectory(dlPath);
#else
					if (dlPath && *dlPath) JumpToDirectory(dlPath);
#endif
				}
			}

#ifdef __ANDROID__
			const auto& volumes = ATAndroid_GetStorageVolumes();
			for (size_t vi = 0; vi < volumes.size(); vi++) {
				const ATAndroidVolume &vol = volumes[vi];

				char btnLabel[64];
				if (vol.removable)
					snprintf(btnLabel, sizeof(btnLabel), "%.59s",
						vol.label.c_str());
				else
					snprintf(btnLabel, sizeof(btnLabel), "Internal");

				bool active = activePath
					&& activeLen == vol.path.size()
					&& strncmp(activePath, vol.path.c_str(),
						activeLen) == 0;

				float btnW = ImGui::CalcTextSize(btnLabel).x
					+ dp(16.0f) * 2.0f;
				sameLineIfFits(btnW);

				ImGui::PushID((int)(0x1000 + vi));
				if (ATTouchButton(btnLabel, ImVec2(0, shortcutH),
					chipStyle(active)))
				{
					JumpToDirectory(vol.path.c_str());
				}
				ImGui::PopID();
			}
#else
			{
				bool active = activePath && homePath
					&& activeLen == strlen(homePath)
					&& strncmp(activePath, homePath, activeLen) == 0;
				float btnW = ImGui::CalcTextSize("Home").x
					+ dp(16.0f) * 2.0f;
				sameLineIfFits(btnW);
				if (ATTouchButton("Home", ImVec2(0, shortcutH),
					chipStyle(active)))
				{
					if (homePath && *homePath) JumpToDirectory(homePath);
					else JumpToDirectory("/");
				}
			}
#endif

			// --- "/" (root) ---
			{
				bool active = activePath
					&& activeLen == 1 && activePath[0] == '/';
				sameLineIfFits(dp(40.0f));
				if (ATTouchButton("/", ImVec2(dp(40.0f), shortcutH),
					chipStyle(active)))
				{
					JumpToDirectory("/");
				}
			}

			// --- "All" toggle (show all files vs. supported only) ---
			if (!s_romFolderMode && !s_folderPickerMode
				&& !s_archiveFilePickerMode)
			{
				float allW = ImGui::CalcTextSize("All (*)").x
					+ dp(16.0f) * 2.0f;
				sameLineIfFits(allW);
				if (ATTouchButton("All (*)", ImVec2(0, shortcutH),
					chipStyle(s_showAllFiles)))
				{
					s_showAllFiles = !s_showAllFiles;
					s_fileBrowserNeedsRefresh = true;
				}
			}

			// --- Sort: segmented Name / Size / Date chips ---
			// The active key is highlighted (Accent) and shows a ^/v
			// direction arrow.  Tapping the active key flips direction;
			// tapping a different key switches the key (keeping direction).
			// Each chip uses a fixed width (room reserved for the arrow)
			// so the row doesn't reflow when the arrow appears.
			{
				struct SortChip { FileBrowserSortKey key; const char *name; };
				static const SortChip kSortChips[] = {
					{ FileBrowserSortKey::Name, "Name" },
					{ FileBrowserSortKey::Size, "Size" },
					{ FileBrowserSortKey::Date, "Date" },
				};
				for (const SortChip &sc : kSortChips) {
					bool active = (s_fileBrowserSortKey == sc.key);

					// Stable ID via "###" so the arrow changing the visible
					// label doesn't change the widget identity.
					char label[40];
					if (active)
						snprintf(label, sizeof(label), "%s %s###fbsort%s",
							sc.name,
							s_fileBrowserSortAscending ? "^" : "v",
							sc.name);
					else
						snprintf(label, sizeof(label), "%s###fbsort%s",
							sc.name, sc.name);

					float w = ImGui::CalcTextSize(sc.name).x
						+ dp(16.0f) * 2.0f + dp(14.0f);  // +arrow room
					sameLineIfFits(w);
					if (ATTouchButton(label, ImVec2(w, shortcutH),
						chipStyle(active)))
					{
						if (active)
							s_fileBrowserSortAscending =
								!s_fileBrowserSortAscending;
						else
							s_fileBrowserSortKey = sc.key;
						s_fileBrowserNeedsRefresh = true;
						SaveFileBrowserSortPrefs();
					}
				}
			}
		}

#ifndef __EMSCRIPTEN__
		// Authorized fork extension: remote game images use the same
		// importer on touch devices. Other picker modes select local
		// folders, firmware or a specific disk drive and keep their scope.
		if (!s_folderPickerMode && !s_romFolderMode &&
			!s_archiveFilePickerMode && s_diskMountTargetDrive < 0) {
			if (ATTouchButton("From URL...", ImVec2(0, dp(44.0f))))
				ATUIShowMediaURLDialog();
		}
#endif

		// --- Quick filter (type-to-filter) — mirrors the Game Library
		// search.  A "Search" chip morphs into a full-width filter input
		// with a trailing clear button.  Filtering itself happens at
		// render time (see the list loop below), so changing the text
		// never re-enumerates the directory. ---
		{
			float searchH = dp(40.0f);
			if (s_fileBrowserSearchActive) {
				if (s_fbFocusSearchInput) {
					ImGui::SetKeyboardFocusHere(0);
					s_fbFocusSearchInput = false;
				}

				float clearW = dp(44.0f);
				float inputW = ImGui::GetContentRegionAvail().x - clearW
					- ImGui::GetStyle().ItemSpacing.x;
				if (inputW < dp(80.0f))
					inputW = dp(80.0f);
				ImGui::SetNextItemWidth(inputW);
				if (ImGui::InputTextWithHint("##fbsearch",
					"Filter files...",
					s_fileBrowserSearchBuf,
					sizeof(s_fileBrowserSearchBuf),
					ImGuiInputTextFlags_CallbackAlways,
					FileBrowserSearchCallback))
				{
					s_fileBrowserSearchFilter = s_fileBrowserSearchBuf;
				}

				// ESC clears + closes; emptying then defocusing closes too.
				if (!s_confirmActive && !s_infoModalOpen
					&& ImGui::IsKeyPressed(ImGuiKey_Escape, false))
				{
					ClearFileBrowserSearch();
				} else if (ImGui::IsItemDeactivatedAfterEdit()
					&& s_fileBrowserSearchBuf[0] == '\0')
				{
					s_fileBrowserSearchActive = false;
				}

				ImGui::SameLine();
				if (ATTouchButton("##fbsearchclear",
					ImVec2(clearW, searchH),
					ATTouchButtonStyle::Subtle, ICON_MD_CLOSE))
				{
					ClearFileBrowserSearch();
				}
			} else {
				if (ATTouchButton("Search##fbsearchopen",
					ImVec2(0, searchH)))
				{
					s_fileBrowserSearchActive = true;
					s_fbFocusSearchInput = true;
					s_fileBrowserSearchBuf[0] = '\0';
					s_fileBrowserSearchFilter.clear();
				}

				// Desktop niceties (no effect on touch): Ctrl+F opens the
				// filter; an unmodified A-Z key opens it pre-filled with
				// that letter.  Guarded so it doesn't fire while another
				// widget is focused or a modal is up.
				if (!s_confirmActive && !s_infoModalOpen
					&& !ImGui::IsAnyItemActive())
				{
					if (io.KeyCtrl
						&& ImGui::IsKeyPressed(ImGuiKey_F, false))
					{
						s_fileBrowserSearchActive = true;
						s_fbFocusSearchInput = true;
						s_fileBrowserSearchBuf[0] = '\0';
						s_fileBrowserSearchFilter.clear();
					} else {
						for (int k = ImGuiKey_A; k <= ImGuiKey_Z; ++k) {
							if (ImGui::IsKeyPressed((ImGuiKey)k, false)
								&& !io.KeyCtrl && !io.KeyAlt
								&& !io.KeySuper)
							{
								s_fileBrowserSearchActive = true;
								s_fbFocusSearchInput = true;
								s_fbSearchCursorToEnd = true;
								s_fileBrowserSearchBuf[0] =
									(char)('a' + (k - ImGuiKey_A));
								s_fileBrowserSearchBuf[1] = '\0';
								s_fileBrowserSearchFilter =
									s_fileBrowserSearchBuf;
								break;
							}
						}
					}
				}
			}
		}

		// In ROM-folder mode, the user picks a directory instead of a
		// file — show a full-width "Use This Folder" action button.
		if (s_romFolderMode) {
			float rowBtnH = dp(48.0f);
			if (ATTouchButton("Use This Folder", ImVec2(-1, rowBtnH),
				ATTouchButtonStyle::Accent, ICON_MD_CHECK))
			{
				// Trigger firmware scan on current directory
				s_romDir = s_fileBrowserDir;
				ATFirmwareManager *fwm = g_sim.GetFirmwareManager();
				ExecuteFirmwareScan(fwm, s_romDir);

				// Count detected firmware
				vdvector<ATFirmwareInfo> fwList;
				fwm->GetFirmwareList(fwList);
				s_romScanResult = (int)fwList.size();

				// Reload ROMs after scan so new firmware is active
				g_sim.LoadROMs();

				// Return to settings and show an info popup so the
				// user gets explicit feedback about the scan result.
				s_romFolderMode = false;
				mobileState.currentScreen = ATMobileUIScreen::Settings;

				VDStringA dirU8 = VDTextWToU8(s_romDir);
				char msg[1024];
				if (s_romScanResult > 0) {
					snprintf(msg, sizeof(msg),
						"Found %d ROM file%s in:\n\n%s\n\n"
						"These firmware images are now available.",
						s_romScanResult,
						s_romScanResult == 1 ? "" : "s",
						dirU8.c_str());
					ShowInfoModal("ROMs Imported", msg);
				} else {
					snprintf(msg, sizeof(msg),
						"No recognized Atari ROM files were found in:\n\n%s\n\n"
						"Altirra identifies firmware by content hash, so\n"
						"unmodified ROMs are detected automatically.\n"
						"The built-in replacement kernel is still available.",
						dirU8.c_str());
					ShowInfoModal("No ROMs Found", msg);
				}
			}
		}

		// Folder-picker mode: let user select the current directory
		if (s_folderPickerMode) {
			float rowBtnH = dp(48.0f);
			if (ATTouchButton("Select This Folder", ImVec2(-1, rowBtnH),
				ATTouchButtonStyle::Accent, ICON_MD_CHECK))
			{
				VDStringW selectedDir = s_fileBrowserDir;
				s_folderPickerMode = false;
				mobileState.currentScreen = s_folderPickerReturnScreen;
				if (s_folderPickerCallback)
					s_folderPickerCallback(selectedDir);
				s_folderPickerCallback = nullptr;
			}
		}

		ImGui::Separator();

		// Banner: when browsing inside a ZIP the rows look like a
		// normal folder listing, which can mislead the user into
		// thinking they're still on disk.  Render a distinctive
		// accent-tinted strip naming the archive so the context is
		// unmistakable, and hint that "..//back" exits the archive.
		if (!s_zipArchivePath.empty()) {
			const ATMobilePalette &zbPal = ATMobileGetPalette();
			ImVec4 bannerBg = ATMobileCol(zbPal.accent);
			bannerBg.w = zbPal.dark ? 0.25f : 0.14f;
			ImGui::PushStyleColor(ImGuiCol_ChildBg, bannerBg);
			ImGui::PushStyleColor(ImGuiCol_Border,
				ATMobileCol(zbPal.accent));
			ImGui::BeginChild("ZipBanner", ImVec2(0, 0),
				ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY
					| ImGuiChildFlags_NavFlattened);
			VDStringA zipName = VDTextWToU8(
				VDStringW(VDFileSplitPath(s_zipArchivePath.c_str())));
			VDStringA intDir = VDTextWToU8(s_zipInternalDir);
			ImGui::Spacing();
			ImGui::TextColored(ATMobileCol(zbPal.accent),
				"Inside archive: %s", zipName.c_str());
			if (!intDir.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text,
					ATMobileCol(zbPal.textMuted));
				ImGui::Text("  /%s", intDir.c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PushStyleColor(ImGuiCol_Text,
				ATMobileCol(zbPal.textMuted));
			const char *hint;
			if (s_diskMountTargetDrive >= 0)
				hint = "Tap a disk image to mount it, or use "
					"\"<\" / \"..\" to leave the archive.";
			else
				hint = "Tap a game to boot it, or use \"<\" / "
					"\"..\" to leave the archive.";
			ImGui::TextWrapped("%s", hint);
			ImGui::PopStyleColor();
			ImGui::Spacing();
			ImGui::EndChild();
			ImGui::PopStyleColor(2);
			ImGui::Spacing();
		}

		// File/directory list
		// Touch scrolling: ImGui's default Selectable + child-scroll
		// interaction swallows the first press and highlights the row,
		// then a drag doesn't scroll because the child window only
		// scrolls when dragged in empty space.  We do two things:
		//   1) Manually scroll the list when the user drags anywhere
		//      inside the child, matching finger delta to scroll delta.
		//   2) Only treat a Selectable's "click" as an activation if
		//      the total drag distance stayed below a small threshold.
		// This gives natural touch-scroll behaviour while still letting
		// a tap select an item.
		float itemH = dp(56.0f);
		// NavFlattened lets gamepad nav cross into the list without an
		// explicit "enter child" press — see mobile_hamburger.cpp.
		if (locationChanged)
			ImGui::SetNextWindowScroll(ImVec2(0, 0));
		ImGui::BeginChild("FileList", ImVec2(0, 0),
			ImGuiChildFlags_NavFlattened);

		// Install touch drag-scroll for this child window.  Shared
		// helper from touch_widgets.cpp — identical behaviour across
		// every scrollable surface in the mobile UI.
		ATTouchDragScroll();

		bool insideZip = !s_zipArchivePath.empty();

		// Pre-lower the active filter once per frame (cheap ASCII fold;
		// good enough for a substring filter, matching the Game Library).
		VDStringA searchLower;
		for (size_t si = 0; si < s_fileBrowserSearchFilter.size(); ++si)
			searchLower += (char)std::tolower(
				(unsigned char)s_fileBrowserSearchFilter[si]);

		int visibleCount = 0;

		for (size_t i = 0; i < s_fileBrowserEntries.size(); i++) {
			const FileBrowserEntry &entry = s_fileBrowserEntries[i];
			VDStringA nameU8 = VDTextWToU8(VDStringW(entry.name));

			// Quick-filter: hide entries (files and folders) whose name
			// doesn't contain the search text.  Indices into
			// s_fileBrowserEntries stay valid since we only skip drawing.
			if (!searchLower.empty()) {
				VDStringA nameLower;
				for (size_t si = 0; si < nameU8.size(); ++si)
					nameLower += (char)std::tolower(
						(unsigned char)nameU8[si]);
				if (nameLower.find(searchLower.c_str()) == VDStringA::npos)
					continue;
			}
			++visibleCount;

			// A ZIP behaves as a *container* (tap = drill into it) only in
			// the modes where drilling actually makes sense: normal Load
			// Game and Disk-Mount both browse the archive to pick an
			// entry inside.  In archive-file-picker mode a ZIP is a leaf
			// selection.  In folder-picker and ROM-folder modes the user
			// is picking a filesystem folder, so a ZIP is not a valid
			// target at all — don't signal it as navigable with [ZIP] /
			// chevron / drill-in tap.
			bool zipAsContainer = !insideZip
				&& !s_archiveFilePickerMode
				&& !s_folderPickerMode
				&& !s_romFolderMode
				&& IsZipFile(entry.name.c_str());

			char label[512];
			if (entry.isDirectory)
				snprintf(label, sizeof(label), "[DIR] %s", nameU8.c_str());
			else if (zipAsContainer)
				snprintf(label, sizeof(label), "[ZIP] %s", nameU8.c_str());
			else
				snprintf(label, sizeof(label), "      %s", nameU8.c_str());

			// Make the "tap opens the archive" contract explicit so the
			// user doesn't expect a direct boot.  Only shown outside of
			// an already-opened ZIP and only in modes that actually
			// drill into the archive on tap.
			const char *subtitle = nullptr;
			if (zipAsContainer) {
				subtitle = (s_diskMountTargetDrive >= 0)
					? "Archive — tap to browse contents"
					: "Archive — tap to open contents";
			}

			ImGui::PushID((int)i);
			// The previously focused row belongs to the old directory.
			if (focusDestination && visibleCount == 1)
				ImGui::SetKeyboardFocusHere();
			bool activated = ATTouchListItem(
				label,
				subtitle,
				(int)i == mobileState.selectedFileIdx,
				entry.isDirectory || zipAsContainer);
			// ATTouchListItem already suppresses activation during
			// a drag-scroll beyond the tap-slop, so no extra check
			// is required here.

			if (activated) {
				if (entry.isDirectory) {
					if (insideZip) {
						s_zipInternalDir = entry.fullPath;
					} else {
						s_fileBrowserDir = entry.fullPath;
						SaveFileBrowserDir(s_fileBrowserDir);
					}
					s_fileBrowserNeedsRefresh = true;
					mobileState.selectedFileIdx = -1;
				} else if (s_archiveFilePickerMode
					&& IsArchiveExtension(entry.name.c_str()))
				{
					// User is picking a single archive file as a library
					// source.  Invoke the callback with the archive's
					// full path and return to the caller screen.
					VDStringW selectedPath = entry.fullPath;
					auto cb = std::move(s_archiveFilePickerCallback);
					s_archiveFilePickerMode = false;
					s_archiveFilePickerCallback = nullptr;
					s_fileBrowserNeedsRefresh = true;
					mobileState.currentScreen =
						s_archiveFilePickerReturnScreen;
					if (cb)
						cb(selectedPath);
					mobileState.selectedFileIdx = -1;
				} else if (!insideZip && !s_romFolderMode
					&& !s_archiveFilePickerMode
					&& !s_folderPickerMode
					&& IsZipFile(entry.name.c_str()))
				{
					// Drill into the archive in Load Game and Disk-Mount
					// flows; other modes don't reach this branch.
					s_zipArchivePath = entry.fullPath;
					s_zipInternalDir.clear();
					s_fileBrowserNeedsRefresh = true;
					mobileState.selectedFileIdx = -1;
				} else if (s_diskMountTargetDrive >= 0) {
					int drive = s_diskMountTargetDrive;
					s_diskMountTargetDrive = -1;
					try {
						ATDiskInterface& diskIf = sim.GetDiskInterface(drive);
						ATDiskEmulator& disk = sim.GetDiskDrive(drive);
						ATMediaWriteMode wm = disk.IsEnabled() || diskIf.GetClientCount() > 1
							? diskIf.GetWriteMode() : g_ATOptions.mDefaultWriteMode;

						// Disk-state interception (see disk_state.h): when
						// the resolved write mode is Real R/W, the helper
						// returns the path to a per-image working copy
						// under {configDir}/disk_state/<SHA256>/disk{ext}
						// so writes (high scores etc.) persist across
						// sessions without mutating the user's source
						// .atr.  No-op for non-RW modes.
						VDStringW mountPath = ATResolveDiskMount(
							entry.fullPath.c_str(), wm);

						// Route through ATSimulator::Load to match Windows
						// (uidisk.cpp:1060-1065).  See ui_main.cpp
						// kATDeferred_AttachDisk for why the 1-arg
						// ATDiskInterface::LoadDisk path mis-flags images
						// as non-updatable.
						ATImageLoadContext ctx;
						ctx.mLoadType  = kATImageType_Disk;
						ctx.mLoadIndex = drive;
						sim.Load(mountPath.c_str(), wm, &ctx);

						ATAddMRU(entry.fullPath.c_str());
						VDStringA u8 = VDTextWToU8(entry.fullPath);
						char msg[1024];
						snprintf(msg, sizeof(msg),
							"Mounted into D%d:\n\n%s",
							drive + 1, u8.c_str());
						ATTouchPushFeedback("Disk Mounted", msg,
							ATTouchToastSeverity::Success);
					} catch (const MyError &e) {
						ShowInfoModal("Mount Failed", e.c_str());
					}
					mobileState.currentScreen = ATMobileUIScreen::DiskManager;
				} else if (!s_romFolderMode && !s_archiveFilePickerMode
					&& !s_folderPickerMode)
				{
					mobileState.selectedFileIdx = (int)i;
					VDStringA pathU8 = VDTextWToU8(VDStringW(entry.fullPath));
					ATUIPushDeferred(kATDeferred_BootImage, pathU8.c_str());
					mobileState.gameLoaded = true;
					// Library registration (currently-playing marker, play
					// history, auto-add) is handled centrally when the
					// deferred boot completes — see ui_main.cpp.  Doing it
					// here as well would double-count the play, and would
					// add files that then failed to load.
					// Close the browser and drop back to the emulator so
					// the user lands directly on the booted game (they can
					// still reopen the library via the menu button).
					mobileState.currentScreen = ATMobileUIScreen::None;
					sim.Resume();
				}
			}
			ImGui::PopID();
		}

		// Friendly empty state so a filtered-out or genuinely empty
		// folder never looks like a broken blank pane.
		if (visibleCount == 0) {
			const ATMobilePalette &emPal = ATMobileGetPalette();
			ImGui::PushStyleColor(ImGuiCol_Text,
				ATMobileCol(emPal.textMuted));
			ImGui::Spacing();
			if (!searchLower.empty()) {
				ImGui::TextWrapped("No files match \"%s\"",
					s_fileBrowserSearchFilter.c_str());
			} else {
				ImGui::TextWrapped("This folder is empty.");
			}
			ImGui::PopStyleColor();
		}

		ATTouchEndDragScroll();
		ImGui::EndChild();
	}
	ImGui::End();
}
