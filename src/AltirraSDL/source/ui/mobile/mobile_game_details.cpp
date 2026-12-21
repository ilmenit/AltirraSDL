//	AltirraSDL - Gaming Mode: game details sheet
//
//	Opened by long-press, Gamepad-Y, or the info badge on a tile.  A
//	plain tap still boots the game — that muscle memory is not worth
//	trading away for a details screen.
//
//	Navigation shape, deliberately the same as every other Gaming Mode
//	screen (netplay's BeginScreenBody / mobile_settings.cpp):
//
//	    ATTouchScreenHeader(...)                 <- owns Back / Escape / B
//	    BeginChild(..., ImGuiChildFlags_NavFlattened)
//	    ATTouchDragScroll()
//	        ...content...
//	    ATTouchEndDragScroll(); EndChild()
//	    ...footer buttons...
//
//	NavFlattened is the important part: it merges the scrolling child's
//	items into the parent's nav scope, so the D-pad walks header ->
//	content -> footer in one continuous run with no "enter the child"
//	press and no dead stop at the child boundary.  The Game Library
//	browser cannot do this (it needs PgUp/PgDown confined to the list and
//	uses a clipper), which is exactly why it has to hand-roll focus
//	transfer — see the two-frame Up-at-top detection in
//	mobile_game_browser.cpp.  A simple screen like this one should not
//	inherit that complexity.

#include <stdafx.h>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>

#include <vd2/system/text.h>

#include "ui_mobile.h"
#include "mobile_internal.h"
#include "simulator.h"
#include "ui_main.h"
#include "touch_widgets.h"
#include "altirra_icons.h"
#include "android_platform.h"
#include "ui/gamelibrary/game_library.h"
#include "ui/gamelibrary/game_library_art.h"
#include "ui/dialogs/ui_game_metadata.h"
#include "media/metadata_scraper.h"
#include "media/metadata_settings.h"

extern ATGameLibrary *GetGameLibrary();
extern GameArtCache *GetGameArtCache();
extern void GameBrowser_Invalidate();
extern ATMobileUIState g_mobileState;

namespace {

// Index of the entry the sheet is showing.  -1 closes it.
int  s_detailsEntry = -1;
VDStringW s_detailsPath;
// One-shot: put initial gamepad focus on the primary action so a user
// arriving with a controller can press A immediately rather than
// D-padding down past the artwork first.
bool s_focusPlay = false;

#ifdef __ANDROID__
bool s_shortcutOpen = false;
VDStringW s_shortcutVariant;

void RenderGameShortcut(const GameEntry &entry, const ATMobileUIState &state) {
	const auto chosen = std::find_if(entry.mVariants.begin(), entry.mVariants.end(),
		[](const GameVariant &variant) { return variant.mPath == s_shortcutVariant; });
	const bool selecting = entry.mVariants.size() > 1 && chosen == entry.mVariants.end();
	const auto &variant = chosen != entry.mVariants.end() ? *chosen : entry.mVariants.front();
	const float buttonH = dp(48.0f);
	static bool wasSelecting = false;
	bool back = false;
	bool resume = false;
	bool fresh = false;
	if (BeginMobileDialogScreen(state, "##MobileGameShortcut", "Add to home screen")) {
		const bool appearing = ImGui::IsWindowAppearing();
		const bool focusFirst = appearing || selecting != wasSelecting;
		wasSelecting = selecting;
		back = !appearing && MobileDialogBackPressed();
		if (ImGui::BeginChild("##shortcutOptions",
			ImVec2(0, -buttonH - ImGui::GetStyle().ItemSpacing.y),
			ImGuiChildFlags_NavFlattened)) {
			ATTouchDragScroll();
			const auto name = VDTextWToU8(entry.mDisplayName);
			ImGui::TextWrapped("%s", name.c_str());
			if (selecting) {
				ATTouchMutedText("Choose a game variant.");
				for (size_t i = 0; i < entry.mVariants.size(); ++i) {
					const auto &item = entry.mVariants[i];
					const auto label = VDTextWToU8(item.mLabel);
					ImGui::PushID(static_cast<int>(i));
					if (i == 0 && focusFirst)
						ImGui::SetKeyboardFocusHere();
					if (ATTouchListItem(label.c_str(), nullptr, false, false))
						s_shortcutVariant = item.mPath;
					ImGui::PopID();
				}
			} else {
				if (entry.mVariants.size() > 1)
					ATTouchMutedText(VDTextWToU8(variant.mLabel).c_str());
				ATTouchMutedText("Continue uses the latest checkpoint, or starts fresh if there is none.");
				ATTouchMutedText("Confirm the shortcut in your Android launcher.");
				if (focusFirst)
					ImGui::SetKeyboardFocusHere();
				resume = ATTouchButton("Add Continue shortcut", ImVec2(-1, buttonH),
					ATTouchButtonStyle::Accent);
				fresh = ATTouchButton("Add Start fresh shortcut", ImVec2(-1, buttonH));
			}
			ATTouchEndDragScroll();
		}
		ImGui::EndChild();
		back |= ATTouchButton(selecting || entry.mVariants.size() == 1 ? "Cancel" : "Back",
			ImVec2(-1, buttonH));
	}
	ImGui::End();

	if (back) {
		if (!selecting && entry.mVariants.size() > 1)
			s_shortcutVariant.clear();
		else
			s_shortcutOpen = false;
	}
	if (!resume && !fresh)
		return;
	if (!ATGameMediaSourceAvailable(variant.mPath.c_str())) {
		ATMobileUI_ShowInfoModal("Game file unavailable",
			"Open the game from its current location before adding a shortcut.");
		return;
	}
	VDStringW title = entry.mDisplayName;
	if (entry.mVariants.size() > 1) {
		title += L" · ";
		title += variant.mLabel;
	}
	if (ATAndroid_PinGameShortcut(VDTextWToU8(variant.mPath).c_str(),
		VDTextWToU8(title).c_str(), resume)) {
		s_shortcutOpen = false;
	} else {
		ATMobileUI_ShowInfoModal("Could not add shortcut", "Android did not receive the request.");
	}
}
#endif

}  // namespace

void GameDetails_Open(int entryIndex) {
	auto *library = GetGameLibrary();
	if (!library || entryIndex < 0
		|| (size_t)entryIndex >= library->GetEntries().size())
		return;
	const auto& variants = library->GetEntries()[entryIndex].mVariants;
	if (variants.empty())
		return;
	s_detailsEntry = entryIndex;
	s_detailsPath = variants.front().mPath;
	s_focusPlay = true;
#ifdef __ANDROID__
	s_shortcutOpen = false;
#endif
}

int GameDetails_GetEntry() {
	return s_detailsEntry;
}

void GameDetails_Close() {
	s_detailsEntry = -1;
	s_detailsPath.clear();
#ifdef __ANDROID__
	s_shortcutOpen = false;
#endif
}

void RenderGameDetails(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window)
{
	(void)uiState;
	(void)window;

	ATGameLibrary *libp = GetGameLibrary();
	if (!libp) {
		mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
		return;
	}
	ATGameLibrary &lib = *libp;

	auto &entries = lib.GetEntries();
	if (s_detailsEntry >= 0 && ((size_t)s_detailsEntry >= entries.size()
		|| entries[s_detailsEntry].mVariants.empty()
		|| entries[s_detailsEntry].mVariants.front().mPath != s_detailsPath))
		s_detailsEntry = lib.FindEntryByVariantPath(s_detailsPath);

	if (s_detailsEntry < 0 || (size_t)s_detailsEntry >= entries.size()) {
		GameDetails_Close();
		mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
		return;
	}

	if (GameArtCache *cache = GetGameArtCache())
		cache->ProcessPending();

	GameEntry &entry = entries[s_detailsEntry];
#ifdef __ANDROID__
	if (s_shortcutOpen && !entry.mVariants.empty()) {
		RenderGameShortcut(entry, mobileState);
		return;
	}
#endif
	const GameMetadata &meta = entry.mMeta;

	ImGuiIO &io = ImGui::GetIO();
	const ATMobilePalette &pal = ATMobileGetPalette();

	const float insetT = (float)mobileState.layout.insets.top;
	const float insetB = (float)mobileState.layout.insets.bottom;
	const float insetL = (float)mobileState.layout.insets.left;
	const float insetR = (float)mobileState.layout.insets.right;

	ImGui::GetBackgroundDrawList()->AddRectFilled(
		ImVec2(0, 0), io.DisplaySize, pal.windowBg);

	ImGui::SetNextWindowPos(ImVec2(insetL, insetT));
	ImGui::SetNextWindowSize(ImVec2(
		io.DisplaySize.x - insetL - insetR,
		io.DisplaySize.y - insetT - insetB));

	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoBackground;

	if (ImGui::Begin("##GameDetails", nullptr, flags)) {
		// ATTouchScreenHeader owns Escape and Gamepad-B for this screen,
		// so we must NOT also handle them here — a single Back press
		// would otherwise pop two levels at once.
		const VDStringA displayName = VDTextWToU8(entry.mDisplayName);
		if (ATTouchScreenHeader(displayName.c_str()) && !MobileDialogOwnsInput()) {
			GameDetails_Close();
			mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
			ImGui::End();
			return;
		}

		const float btnH = dp(ATTouch::kButtonHeightNormal);
		const float gap = dp(8.0f);
		const float spacingY = ImGui::GetStyle().ItemSpacing.y;
		const float footerW = ImGui::GetContentRegionAvail().x;
		const float dismissH = dp(ATTouch::kButtonHeightSmall);

		// Reserve only the height of the primary actions and visible
		// metadata feedback. Leave the remaining space for the synopsis.
		VDStringA status;
		const bool canDownload = ATUIMetadataCanDownloadNow(status);
		const ATMetadataScraper &scraper = ATMetadataGetScraper();
		const auto &report = ATUIMetadataGetLastRunText();
		const bool hasReport = !scraper.IsRunning() && !report.empty();
		uint32 statusColor = pal.textMuted;
		if (scraper.IsRunning()) {
			const VDStringA current = scraper.GetCurrentName();
			status.sprintf("Looking up %s\xE2\x80\xA6",
				current.empty() ? "this game" : current.c_str());
			statusColor = pal.textSection;
		} else if (hasReport) {
			status = report;
			const int kind = ATUIMetadataGetLastRunKind();
			statusColor = kind == 2 ? pal.warning : kind == 3 ? pal.danger : pal.success;
		}

		ATMobileCheckpointInfo checkpoint;
		const bool canContinue = entry.mVariants.size() == 1
			&& ATMobileUI_HasCheckpoint(entry.mVariants.front().mPath, &checkpoint);
		const VDStringA checkpointCaption = GameBrowser_CheckpointCaption(checkpoint.modifiedTime);
		float footerH = (canContinue ? 2 : 1) * (btnH + spacingY);
		if (!checkpointCaption.empty())
			footerH += ImGui::CalcTextSize(checkpointCaption.c_str(), nullptr,
				false, footerW).y + spacingY;
		if (!status.empty())
			footerH += ImGui::CalcTextSize(status.c_str(), nullptr, false, footerW).y + spacingY;
		if (hasReport)
			footerH += dismissH + spacingY;
		if (s_focusPlay)
			ImGui::SetNextWindowScroll(ImVec2(0, 0));
		ImGui::BeginChild("##detailsBody", ImVec2(0, -footerH),
			ImGuiChildFlags_NavFlattened);
		ATTouchDragScroll();

		// Keep right-stick scrolling available while Play or another
		// footer action has focus. ImGui scrolls the focused child itself.
		if (GImGui->NavWindow == ImGui::GetCurrentWindow()->RootWindow
			&& ImGui::GetScrollMaxY() > 0.0f)
		{
			// The backend maps the physical right stick to ImGui's
			// proportional scroll inputs in Gaming Mode.
			const float dy = ImGui::GetKeyData(ImGuiKey_GamepadLStickDown)->AnalogValue
				- ImGui::GetKeyData(ImGuiKey_GamepadLStickUp)->AnalogValue;
			if (dy != 0.0f) {
				const float speed = std::round(ImGui::GetFontSize() * 100.0f * io.DeltaTime);
				ImGui::SetScrollY(std::trunc(ImGui::GetScrollY() + dy * speed));
			}
		}

		const float availW = ImGui::GetContentRegionAvail().x;

		// --- Artwork -------------------------------------------------
		// GetTileArtPath already applies the precedence rules and
		// returns an absolute path, so draw it directly rather than
		// re-resolving a relative slot.
		{
			GameArtCache *cache = GetGameArtCache();
			const VDStringW art = lib.GetTileArtPath(entry);
			if (cache && !art.empty()) {
				int w = 0, h = 0;
				ImTextureID tex = cache->GetTexture(art, &w, &h);
				if (tex && w > 0 && h > 0) {
					float scale = availW / (float)w;
					const float scaleH = dp(220.0f) / (float)h;
					if (scaleH < scale)
						scale = scaleH;
					if (scale > 1.0f)
						scale = 1.0f;
					const float drawW = (float)w * scale;
					// Centre the artwork; a left-aligned cover on a wide
					// landscape screen looks like a layout bug.
					ImGui::SetCursorPosX(ImGui::GetCursorPosX()
						+ (availW - drawW) * 0.5f);
					ImGui::Image(tex, ImVec2(drawW, (float)h * scale));
					ImGui::Spacing();
				}
			}

			// Artwork switch, under the picture it controls.  Same
			// global preference the browser panel and the settings page
			// drive — one answer to "which artwork do I want", not three.
			ATMobileDrawArtSwitch(entry, availW);
			ImGui::Spacing();
		}

		// --- Title + facts -------------------------------------------
		// Built by the shared helpers in ui_game_metadata.cpp, which the
		// Desktop pane and the docked preview panel also use — three
		// presentations of the same handful of facts, one place that
		// decides how they read.
		{
			const VDStringA title = ATUIMetadataDisplayTitle(entry);
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(ATMobileCol(pal.textTitle), "%s",
				title.c_str());
			ImGui::PopTextWrapPos();
		}

		{
			const VDStringA facts = ATUIMetadataFactsLine(entry);
			if (!facts.empty())
				ATTouchMutedText(facts.c_str());

			const VDStringA genre = ATUIMetadataGenreLine(entry);
			if (!genre.empty())
				ATTouchMutedText(genre.c_str());
		}

		// --- Description ---------------------------------------------
		if (!meta.mDescription.empty()) {
			ImGui::Spacing();
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(VDTextWToU8(meta.mDescription).c_str());
			ImGui::PopTextWrapPos();
		}

		// --- Library facts -------------------------------------------
		ImGui::Spacing();
		ATTouchSection("This copy");
		{
			const VDStringA copyLine = ATUIMetadataCopyLine(entry);
			if (!copyLine.empty())
				ATTouchMutedText(copyLine.c_str());

			// The path is what tells the user *which* file this entry
			// stands for — the one fact the preview panel has no room
			// for, so the full sheet is where it belongs.
			if (!entry.mVariants.empty()) {
				ImGui::PushTextWrapPos(0.0f);
				ATTouchMutedText(
					VDTextWToU8(entry.mVariants[0].mPath).c_str());
				ImGui::PopTextWrapPos();
			}
		}

		// --- Metadata state ------------------------------------------
		{
			const char *reason = ATUIMetadataEmptyReason(entry);
			if (*reason) {
				ImGui::Spacing();
				ATTouchMutedText(reason);
			}
		}

		ImGui::Spacing();
		const float actionW = (availW - gap) * 0.5f;
		const bool hasVariants = entry.mVariants.size() > 1;
		if (hasVariants) {
			if (ATTouchButton("Choose variant", ImVec2(actionW, btnH),
				ATTouchButtonStyle::Neutral, ICON_MD_LAYERS))
			{
				GameBrowser_ShowVariantPickerForBoot(s_detailsEntry, true);
				ATTouchEndDragScroll();
				ImGui::EndChild();
				ImGui::End();
				return;
			}
		}

		// Remove from library.  Behind a confirmation, because "Remove"
		// beside a game name reads as "delete the file" to plenty of
		// people and being wrong about that is unrecoverable — the
		// confirmation says plainly that the file is left alone.
		if (hasVariants)
			ImGui::SameLine(0, gap);
		if (ATTouchButton("Remove from library", ImVec2(actionW, btnH),
			ATTouchButtonStyle::Neutral, ICON_MD_DELETE))
		{
			const int entryIdx = s_detailsEntry;
			VDStringA body;
			body.sprintf("Remove \"%s\" from your library?\n\n"
				"The file stays on your device. Only the library entry "
				"goes.", displayName.c_str());
			// Be straight about how long "removed" lasts for this game:
			// one that lives in a scanned folder is still in that folder.
			if (lib.WillRescanRestore((size_t)entryIdx)) {
				body += "\n\nIt sits inside a folder you scan, so a later "
					"rescan will find it again. Remove that folder under "
					"Settings > Game Library to keep it out for good.";
			}
			const VDStringW variantPath = entry.mVariants.front().mPath;
			ShowConfirmDialog("Remove from library", body.c_str(),
				[variantPath]() {
					ATGameLibrary *l = GetGameLibrary();
					if (!l)
						return;
					const int index = l->FindEntryByVariantPath(variantPath);
					if (index < 0 || !l->RemoveEntry((size_t)index))
						return;
					GameBrowser_Invalidate();
					// The sheet was showing that entry; there is nothing
					// left to show, so fall back to the browser.
					GameDetails_Close();
					g_mobileState.currentScreen =
						ATMobileUIScreen::GameBrowser;
					ATTouchPushToast("Removed from library",
						ATTouchToastSeverity::Success);
				});
		}

		// "Use current screen as art" acts on the RUNNING game, not on
		// whichever entry the sheet happens to be showing.  Offering it
		// while looking at a different game would silently retitle the
		// wrong entry, so it only appears when the two coincide.
		if (GameBrowser_FindCurrentEntry() == s_detailsEntry) {
			if (!hasVariants)
				ImGui::SameLine(0, gap);
			if (ATTouchButton("Use current screen as art",
				ImVec2(actionW, btnH), ATTouchButtonStyle::Neutral,
				ICON_MD_IMAGE))
			{
				const VDStringA error = GameBrowser_SetCurrentFrameAsArt();
				if (!error.empty()) {
					ATMobileUI_ShowInfoModal("Could not set art",
						error.c_str());
				} else {
					ATTouchPushToast("Art updated",
						ATTouchToastSeverity::Success);
				}
			}
		}

#ifdef __ANDROID__
		if (ATTouchButton("Add to home screen##shortcut", ImVec2(-1, btnH))) {
			s_shortcutVariant.clear();
			s_shortcutOpen = true;
		}
#endif
		ImGui::Dummy(ImVec2(0, dp(16.0f)));
		ATTouchEndDragScroll();
		ImGui::EndChild();

		// --- Footer actions ------------------------------------------
		// Outside the child, but the child is NavFlattened, so D-pad
		// still walks in and out of it without an extra press.
		const float halfW = (footerW - gap) * 0.5f;

		// Initial focus goes on Play: with a controller in hand the
		// user has already chosen the game, so one A press should start
		// it.  SetKeyboardFocusHere must be issued immediately before
		// the widget it targets.
		if (s_focusPlay) {
			// SetWindowFocus first: on the frame this screen appears the
			// previous screen's window may still own nav focus, and
			// SetKeyboardFocusHere only steers focus *within* the
			// focused window.  Same pairing the browser uses when it
			// hands focus back to the letter pill.
			ImGui::SetWindowFocus();
			ImGui::SetKeyboardFocusHere(0);
			s_focusPlay = false;
		}
		if (canContinue) {
			if (ATTouchButton("Continue", ImVec2(-1, btnH),
				ATTouchButtonStyle::Accent, ICON_MD_PLAY_ARROW))
				GameBrowser_ContinueVariant(entry.mVariants.front().mPath);
			if (!checkpointCaption.empty())
				ATTouchMutedText(checkpointCaption.c_str());
		}
		if (ATTouchButton(canContinue ? "Start fresh" : "Play", ImVec2(halfW, btnH),
			ATTouchButtonStyle::Accent, ICON_MD_PLAY_ARROW))
		{
			const int entryIdx = s_detailsEntry;
			if (entry.mVariants.size() > 1) {
				GameBrowser_ShowVariantPickerForBoot(entryIdx);
			} else {
				GameBrowser_LaunchEntry(sim, mobileState, (size_t)entryIdx, 0);
			}
			ImGui::End();
			return;
		}

		ImGui::SameLine(0, gap);

		ImGui::BeginDisabled(!canDownload);
		if (ATTouchButton(meta.mStatus == GameMetaStatus::None
			? "Get metadata" : "Update metadata",
			ImVec2(halfW, btnH), ATTouchButtonStyle::Neutral,
			ICON_MD_CLOUD_DOWNLOAD))
		{
			ATUIMetadataStartDownloadForEntry(lib, s_detailsEntry);
		}
		ImGui::EndDisabled();

		if (!status.empty()) {
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(ATMobileCol(statusColor), "%s", status.c_str());
			ImGui::PopTextWrapPos();
			if (hasReport && ATTouchButton("Dismiss##runreport",
				ImVec2(0, dismissH), ATTouchButtonStyle::Subtle))
			{
				ATUIMetadataClearLastRun();
			}
		}
	}
	ImGui::End();
}
