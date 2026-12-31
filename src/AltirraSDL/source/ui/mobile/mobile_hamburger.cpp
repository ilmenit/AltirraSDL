//	AltirraSDL - Mobile UI (split from ui_mobile.cpp Phase 3b)
//	Verbatim move; helpers/state shared via mobile_internal.h.

#include <stdafx.h>
#include <cwctype>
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
#include <at/atcore/media.h>
#include <at/atio/image.h>

#include "ui_mobile.h"
#include "ui_main.h"
#include "touch_controls.h"
#include "touch_widgets.h"
#include "simulator.h"
#include "gtia.h"
#include <at/ataudio/pokey.h>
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
#include "ui_mode.h"
#include "altirra_icons.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "../netplay/ui_netplay.h"
#include "netplay/netplay_glue.h"
#endif

extern ATSimulator g_sim;
extern VDStringA ATGetConfigDir();
extern void ATRegistryFlushToDisk();
extern IDisplayBackend *ATUIGetDisplayBackend();

void RenderHamburgerMenu(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window)
{
	ImGuiIO &io = ImGui::GetIO();
	float menuW = io.DisplaySize.x * 0.65f;
	float minW = dp(280.0f);
	float maxW = dp(400.0f);
	if (menuW < minW) menuW = minW;
	if (menuW > maxW) menuW = maxW;

	// Dim background
	const ATMobilePalette &pal = ATMobileGetPalette();
	ImGui::GetBackgroundDrawList()->AddRectFilled(
		ImVec2(0, 0), io.DisplaySize,
		pal.backdropDim);

	// Menu panel (slides from right), inset inside safe area so the
	// title bar isn't eaten by the status bar and the last item isn't
	// hidden by the nav bar.
	float insetT = (float)mobileState.layout.insets.top;
	float insetB = (float)mobileState.layout.insets.bottom;
	float insetR = (float)mobileState.layout.insets.right;
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - insetR - menuW, insetT));
	ImGui::SetNextWindowSize(ImVec2(menuW, io.DisplaySize.y - insetT - insetB));

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

	// ESC / B-button / Backspace closes the hamburger menu, matching
	// the cancel action and the "<" header arrow.  Gamepad Back/Select
	// is reserved for the Atari SELECT console switch in Gaming Mode.
	// Skip when a modal dialog is showing on top — ESC should dismiss
	// the modal first (handled by mobile_dialogs.cpp), not the menu.
	bool closeFromBack = false;
	if (!MobileDialogOwnsInput()) {
		bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
		if (!ImGui::IsAnyItemActive()) {
			back = back
				|| ImGui::IsKeyPressed(ImGuiKey_Escape, false)
				|| ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
		}
		if (back) closeFromBack = true;
	}

	bool closeFromHeader = false;
	if (ImGui::Begin("##MobileMenu", nullptr, flags)) {
		// Material-style app-bar header: a full-width 56dp row with a
		// large back-arrow on the left and the app title next to it.
		// The whole row is the close affordance — much bigger than
		// the previous 32dp "X" in the corner and consistent with the
		// back arrow used by every sub-screen (file browser, disk
		// manager, settings, about).
		const float headerH = dp(56.0f);
		const float backW   = dp(56.0f);
		const float headerTopY = ImGui::GetCursorPosY();
		// Use ASCII "<" to match the back-arrow on every other mobile
		// sub-screen (disk manager, file browser, settings).  The
		// loaded UI font only carries Latin / Cyrillic / Greek glyph
		// ranges, so a Unicode arrow (U+2190) would render as tofu.
		if (ATTouchButton("<", ImVec2(backW, headerH),
			ATTouchButtonStyle::Subtle))
		{
			closeFromHeader = true;
		}
		ImGui::SameLine();
		// Vertically centre the title text inside the 56dp header row.
		ImGui::SetCursorPosY(headerTopY
			+ (headerH - ImGui::GetTextLineHeight()) * 0.5f);
		ImGui::Text("Altirra");
		ImGui::SetCursorPosY(headerTopY + headerH);
		ImGui::Separator();
		ImGui::Spacing();

		// Install touch-drag scrolling for the menu items area so a
		// short phone or landscape orientation can still reach every
		// option.  Scoped to a child window so the header bar stays
		// pinned at the top.
		// NavFlattened so that gamepad/keyboard nav crosses the parent
		// → child border without an explicit "enter the list" press.
		// Without it the user has to press A on the child window itself
		// to focus its first item; with it, D-pad down from the back
		// arrow lands directly on Resume.
		ImGui::BeginChild("##MobileMenuItems", ImVec2(0, 0),
			ImGuiChildFlags_NavFlattened);
		ATTouchDragScroll();

		// Menu button height scaled for touch
		float btnH = dp(56.0f);
		ImVec2 btnSize(-1, btnH);

		// Resume — also serves as the default gamepad focus target so
		// a controller user can press A immediately to dismiss the
		// menu without D-padding first.  Accent-gradient for the hero
		// action; every other item is neutral.
		if (ATTouchButton("Resume", btnSize, ATTouchButtonStyle::Accent,
				ICON_MD_PLAY_ARROW))
			ATMobileUI_CloseMenu(sim, mobileState);
		ImGui::SetItemDefaultFocus();
		ImGui::Spacing();

		// Game Library — returns to the library home screen
		if (ATTouchButton("Game Library", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_SPORTS_ESPORTS)) {
			sim.Pause();
			mobileState.currentScreen = ATMobileUIScreen::GameBrowser;
		}
		ImGui::Spacing();

		// Save Screenshot as Game Art — quick-action shortcut, shown
		// only when the booted game is in the library and has no cover
		// art yet.  Same label and behaviour as the "Save Screenshot
		// as Game Art" button on the Game Library settings page, which
		// is the authoritative path for replacing art that's already
		// set.
		//
		// We deliberately do NOT auto-close the menu on success — the
		// user opened the hamburger on purpose (which paused the game)
		// and resuming behind their back breaks that intent.  Since
		// GameBrowser_CurrentEntryNeedsArt() re-evaluates every frame,
		// the button disappears from the menu on the next render once
		// the entry has art, and the user can dismiss the info modal
		// and tap Resume (or back) when they're ready.
		if (mobileState.gameLoaded
			&& GameBrowser_CurrentEntryNeedsArt())
		{
			if (ATTouchButton("Save Screenshot as Game Art", btnSize,
					ATTouchButtonStyle::Neutral, ICON_MD_PHOTO_CAMERA)) {
				VDStringA err = GameBrowser_SetCurrentFrameAsArt();
				if (!err.empty())
					ShowInfoModal("Save Game Art Failed", err.c_str());
				else
					ATTouchPushFeedback("Game Art Saved",
						"The current screenshot is now the cover "
						"art for this game.",
						ATTouchToastSeverity::Success);
			}
			ImGui::Spacing();
		}

		// Disk Drives — mobile-friendly full-screen manager. Disk changes
		// are local-only and would diverge a lockstep peer, so mirror the
		// Desktop dialog's session gate here.
#ifdef ALTIRRA_NETPLAY_ENABLED
		const bool diskDrivesLocked = ATNetplayGlue::IsSessionEngaged();
		ImGui::BeginDisabled(diskDrivesLocked);
#endif
		if (ATTouchButton("Disk Drives", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_ALBUM)) {
			mobileState.currentScreen = ATMobileUIScreen::DiskManager;
		}
#ifdef ALTIRRA_NETPLAY_ENABLED
		ImGui::EndDisabled();
		if (diskDrivesLocked)
			ATTouchMutedText(
				"Disk changes are locked during an online session.");
#endif
		ImGui::Spacing();

		// Virtual Keyboard toggle
		{
			const bool is5200 = sim.GetHardwareMode() == kATHardwareMode_5200;
			const char *kbdLabel = is5200
				? (uiState.showVirtualKeyboard ? "5200 Keypad: ON" : "5200 Keypad: OFF")
				: (uiState.showVirtualKeyboard ? "Keyboard: ON" : "Keyboard: OFF");
			if (ATTouchButton(kbdLabel, btnSize,
					ATTouchButtonStyle::Neutral, ICON_MD_KEYBOARD)) {
				uiState.showVirtualKeyboard = !uiState.showVirtualKeyboard;
				ATMobileUI_CloseMenu(sim, mobileState);
				sim.Resume();
			}
		}
		ImGui::Spacing();

		// Audio toggle
		{
			const char *audioLabel = mobileState.audioMuted ? "Audio: OFF" : "Audio: ON";
			if (ATTouchButton(audioLabel, btnSize,
					ATTouchButtonStyle::Neutral, ICON_MD_VOLUME_UP)) {
				mobileState.audioMuted = !mobileState.audioMuted;
				IATAudioOutput *audioOut = g_sim.GetAudioOutput();
				if (audioOut)
					audioOut->SetMute(mobileState.audioMuted);
			}
		}
		ImGui::Spacing();

		ImGui::Separator();
		ImGui::Spacing();

		// Quick Save State — with confirmation to prevent accidental
		// overwrite of an earlier checkpoint.
		if (ATTouchButton("Quick Save State", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_SAVE)) {
			ShowConfirmDialog("Quick Save State",
				"Overwrite the current quick save with the "
				"emulator's state right now?",
				[]() {
					try {
						VDStringW path = QuickSaveStatePath();
						SaveMobileStateAtomically(g_sim, path, path + L".tmp");
						ATTouchPushFeedback("Saved",
							"Emulator state saved.",
							ATTouchToastSeverity::Success);
					} catch (const MyError &e) {
						ShowInfoModal("Save Failed", e.c_str());
					}
				});
		}
		ImGui::Spacing();

		// Quick Load State — confirmation, with a distinct info
		// dialog if no save is available.
		if (ATTouchButton("Quick Load State", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_RESTORE)) {
			VDStringW path = QuickSaveStatePath();
			if (!VDDoesPathExist(path.c_str())) {
				ShowInfoModal("No Quick Save",
					"There is no quick save available to load.");
			} else {
				ShowConfirmDialog("Quick Load State",
					"Replace the current emulator state with the "
					"quick save?  Any unsaved progress will be lost.",
					[&sim, &mobileState]() {
						VDStringW p = QuickSaveStatePath();
						try {
							ATImageLoadContext ctx{};
							if (sim.Load(p.c_str(),
								kATMediaWriteMode_RO, &ctx))
							{
								sim.Resume();
								mobileState.gameLoaded = true;
								ATTouchPushFeedback("Loaded",
									"Emulator state restored.",
									ATTouchToastSeverity::Success);
							}
						} catch (const MyError &e) {
							ShowInfoModal("Load Failed", e.c_str());
						}
					});
			}
		}
		ImGui::Spacing();

		ImGui::Separator();
		ImGui::Spacing();

		// Warm Reset — with confirmation.  When a netplay session is
		// active, the helper queues its own ("End online session and
		// reset?") confirm via ATUIShowConfirm and we skip the local
		// hamburger one to avoid stacking two dialogs.  The local
		// confirm is still shown for the offline case so users who
		// fat-finger the button don't lose state.
		if (ATTouchButton("Warm Reset", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_REFRESH)) {
			auto doReset = [&sim, &mobileState]() {
				sim.WarmReset();
				ATMobileUI_CloseMenu(sim, mobileState);
				sim.Resume();
			};
#ifdef ALTIRRA_NETPLAY_ENABLED
			if (!ATNetplayUI_TryConfirmResetEndsSession("Warm Reset", doReset))
#endif
			{
				ShowConfirmDialog("Warm Reset",
					"Reset the emulator without clearing memory?",
					doReset);
			}
		}
		ImGui::Spacing();

		// Cold Reset — same dual-confirm pattern as Warm Reset above.
		if (ATTouchButton("Cold Reset", btnSize, ATTouchButtonStyle::Danger,
				ICON_MD_POWER_SETTINGS_NEW)) {
			auto doReset = [&sim, &mobileState]() {
				sim.ColdReset();
				ATMobileUI_CloseMenu(sim, mobileState);
				sim.Resume();
			};
#ifdef ALTIRRA_NETPLAY_ENABLED
			if (!ATNetplayUI_TryConfirmResetEndsSession("Cold Reset", doReset))
#endif
			{
				ShowConfirmDialog("Cold Reset",
					"Power-cycle the emulator?  This clears RAM and "
					"reboots, just like unplugging the machine.",
					doReset);
			}
		}
		ImGui::Spacing();

		ImGui::Separator();
		ImGui::Spacing();

		// Settings
		if (ATTouchButton("Settings", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_SETTINGS)) {
			s_settingsPage = ATMobileSettingsPage::Home;
			s_settingsReturnScreen = ATMobileUIScreen::HamburgerMenu;
			mobileState.currentScreen = ATMobileUIScreen::Settings;
		}
		ImGui::Spacing();

		ImGui::Separator();
		ImGui::Spacing();

		// About — mobile-friendly full-screen panel
		if (ATTouchButton("About", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_INFO)) {
			s_aboutReturnScreen = ATMobileUIScreen::HamburgerMenu;
			mobileState.currentScreen = ATMobileUIScreen::About;
		}
		ImGui::Spacing();

		// First Time Setup — same wizard available in Desktop's Tools
		// menu, rendered with the touch chrome here.  Useful for users
		// who want to revisit the joystick / firmware / mode choices
		// without going through Desktop Mode.
		if (ATTouchButton("First Time Setup", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_TUNE)) {
			extern void Wiz_Open(ATUIState &);
			Wiz_Open(uiState);
		}
		ImGui::Spacing();

#ifdef ALTIRRA_NETPLAY_ENABLED
		ImGui::Separator();
		ImGui::Spacing();
		if (ATTouchButton("Online — Browse", btnSize,
		                  ATTouchButtonStyle::Accent, ICON_MD_PUBLIC)) {
			ATNetplayUI_OpenBrowser();
			uiState.showVirtualKeyboard = false;
			ATMobileUI_CloseMenu(sim, mobileState);
		}
		ImGui::Spacing();
		if (ATTouchButton("Online — Host Games", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_GROUP_ADD)) {
			ATNetplayUI_OpenMyHostedGames();
			uiState.showVirtualKeyboard = false;
			ATMobileUI_CloseMenu(sim, mobileState);
		}
		ImGui::Spacing();
#endif

#ifndef __ANDROID__
		ImGui::Separator();
		ImGui::Spacing();

		if (ATTouchButton("Switch to Desktop Mode", btnSize,
				ATTouchButtonStyle::Neutral, ICON_MD_DESKTOP_WINDOWS)) {
			uiState.showVirtualKeyboard = false;
			ATUISetMode(ATUIMode::Desktop);
			ATUISaveMode();
			ATMobileUI_CloseMenu(sim, mobileState);
			float cs = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window));
			if (cs < 1.0f) cs = 1.0f;
			if (cs > 4.0f) cs = 4.0f;
			ATUIApplyModeStyle(cs);
		}
#endif

		// Exit Emulator — explicit quit path requested by users who
		// want a deterministic shutdown (auto-save state on suspend,
		// flush settings, release file handles) instead of swiping the
		// task away.  Routed through the same exit-confirm flow as
		// SDL_EVENT_QUIT / window close so a user with unsaved progress
		// gets the standard "Exit Altirra?" prompt.  Danger style and
		// bottom placement so it isn't confused with Resume / Game
		// Library.
		ImGui::Separator();
		ImGui::Spacing();
		if (ATTouchButton("Exit Emulator", btnSize, ATTouchButtonStyle::Danger,
				ICON_MD_EXIT_TO_APP)) {
			ATMobileUI_ShowExitEmulatorConfirm(sim, uiState, mobileState);
		}
		ImGui::Spacing();

		ATTouchEndDragScroll();
		ImGui::EndChild();
	}
	ImGui::End();

	// Defer the header close-action until after End() so the click
	// animation on the back button completes for this frame and the
	// ImGui style stack is guaranteed balanced regardless of any
	// future edits to the header section.
	if (closeFromHeader || closeFromBack) {
		ATMobileUI_CloseMenu(sim, mobileState);
		return;
	}

	// Tap outside menu panel to close
	if (!MobileDialogOwnsInput() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		ImVec2 mousePos = ImGui::GetMousePos();
		if (mousePos.x < io.DisplaySize.x - insetR - menuW)
			ATMobileUI_CloseMenu(sim, mobileState);
	}
}
