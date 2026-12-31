//	AltirraSDL - Mobile UI (split from ui_mobile.cpp Phase 3b)
//	Verbatim move; helpers/state shared via mobile_internal.h.

#include <stdafx.h>
#include <ctime>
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

#include "ui_virtual_keyboard.h"
#include "app/nightly_update.h"
#ifdef __ANDROID__
#include "app/ui_file_dialog_sdl3.h"
#endif
#include "ui_mobile.h"
#include "ui_main.h"
#include "app/frame_timing.h"
#include "touch_controls.h"
#include "netplay/netplay_input.h"
#include "touch_widgets.h"
#include "simulator.h"
#include "gtia.h"
#include <at/ataudio/pokey.h>
#include "diskinterface.h"
#include "disk.h"
#include <at/atio/diskimage.h>
#include "mediamanager.h"
#include "firmwaremanager.h"
#include "devicemanager.h"
#include <at/atcore/propertyset.h>
#include "uiaccessors.h"
#include "uitypes.h"
#include "constants.h"
#include "display_backend.h"
#include "android_platform.h"
#include <at/ataudio/audiooutput.h>

#include "mobile_internal.h"
#include "ui/dialogs/ui_game_metadata.h"
#include "ui/dialogs/ui_library_url.h"
#include "media/metadata_scraper.h"
#include "altirra_icons.h"
#include "ui_fonts.h"
#include "../gamelibrary/game_library.h"
#include "settings.h"
#include "options.h"
#include "../../app/wipe_data.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "../netplay/ui_netplay_state.h"
#include "../emotes/emote_netplay.h"
#endif

#ifndef ALTIRRA_NO_SDL3_IMAGE
#include <SDL3_image/SDL_image.h>
#endif
#include <at/atcore/md5.h>

#ifdef __ANDROID__
extern SDL_Window *g_pWindow;

static void AddAndroidLibraryFile(void *, const char *const *files, int) {
	auto *library = GetGameLibrary();
	if (!library || !files || !files[0])
		return;

	const VDStringW path = VDTextU8ToW(ATUISelectedMediaPath(files[0]));
	GameSource source;
	if (path.empty() || !ATClassifyGameLibrarySource(path, source)) {
		ATTouchPushToast("Choose a supported Atari game or archive.",
			ATTouchToastSeverity::Warning);
		return;
	}

	auto sources = library->GetSources();
	if (std::any_of(sources.begin(), sources.end(), [&](const GameSource& existing) {
		return existing.mPath == path;
	})) {
		// Picking the same document can renew its access grant.
		library->StartScan();
		return;
	}

	library->CancelScan();
	sources.push_back(std::move(source));
	library->SetSources(std::move(sources));
	library->SaveSettingsToRegistry();
	library->StartScan();
	GameBrowser_Invalidate();
	extern void ATRegistryFlushToDisk();
	ATRegistryFlushToDisk();
}
#endif

extern ATSimulator g_sim;
extern VDStringA ATGetConfigDir();
extern void ATRegistryFlushToDisk();
extern IDisplayBackend *ATUIGetDisplayBackend();

// Write-through helper for mobile setting pages that mutate simulator
// or UI state (HardwareMode, VideoStandard, MemoryMode, BASIC, SIO,
// randomization, display filter mode, ...).  These categories are
// otherwise only serialised by the clean-exit ATSaveSettings call,
// which the OS rarely lets a backgrounded mobile app reach — so each
// edit must persist immediately.
//
// We deliberately save the full registered category set (every
// category in kHandlers, see settings.cpp:1668) on every mobile edit
// rather than letting each call site name "its" category.  The
// alternative — a category-mask argument — relies on the caller
// matching the toggle to the `ATSettingsExchange*` function that owns
// the key, and that map is non-obvious (e.g. "Randomize memory on EXE
// load" lives in `Debugging`, not `Boot`).  A wrong category writes
// nothing visible and the user's choice is silently lost on the next
// process kill.  Saving every category is sub-millisecond and the
// suspend path already does the same with the same exclusion set, so
// there's no regression risk and the entire class of "wrong category"
// bug becomes structurally impossible.  Excluded:
//   - kATSettingsCategory_FullScreen: would re-assert fullscreen state
//     on every UI tap (matches the suspend path exclusion at
//     main_sdl3.cpp:341 — same reason).
//   - kATSettingsCategory_MountedImages: rewriting the entire mount
//     list on every tap is wasteful and the per-edit handler can't
//     produce changes to mounted media anyway.
static void ATPersistMobileEdit() {
	constexpr uint32 kMobileEditMask =
		kATSettingsCategory_AllCategories
		& ~kATSettingsCategory_FullScreen
		& ~kATSettingsCategory_MountedImages;
	try {
		ATSaveSettings((ATSettingsCategory)kMobileEditMask);
	} catch (...) {
		// Best effort; lifecycle handler will retry at suspend.
	}
	try {
		ATRegistryFlushToDisk();
	} catch (...) {
	}
}

void RenderSettings(ATSimulator &sim, ATUIState &uiState,
	ATMobileUIState &mobileState, SDL_Window *window)
{
	ImGuiIO &io = ImGui::GetIO();

	// Full-screen palette-aware background — matches mobile_about /
	// mobile_disk so Gaming Mode screens share one window tint.  Using
	// NoBackground here and painting pal.windowBg manually lets the
	// palette stay the single source of truth for the window colour
	// across themes.
	{
		const ATMobilePalette &bgPal = ATMobileGetPalette();
		ImGui::GetBackgroundDrawList()->AddRectFilled(
			ImVec2(0, 0), io.DisplaySize, bgPal.windowBg);
	}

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

	if (ImGui::Begin("##MobileSettings", nullptr, flags)) {
		static ATMobileSettingsPage s_renderedPage = ATMobileSettingsPage::Home;
		const ATMobileSettingsPage previousPage = s_renderedPage;
		// ESC / B-button / Backspace navigates back, same as "<" arrow.
		// Skip when a modal dialog is on top (see mobile_hamburger.cpp).
		// The Metadata page's option pickers own Back while they are up.
		// Scoped to that page as well as the flag, so a stale flag can
		// never disable Back on an unrelated settings page.
		if (!s_confirmActive && !s_infoModalOpen
			&& !(s_settingsPage == ATMobileSettingsPage::Metadata
				&& ATMobileMetadataPickerOpen()))
		{
			bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
			if (!ImGui::IsAnyItemActive()) {
				back = back
					|| ImGui::IsKeyPressed(ImGuiKey_Escape, false)
					|| ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
			}
			if (back) {
				if (s_settingsPage == ATMobileSettingsPage::Firmware
					&& s_fwPicker != kATFirmwareType_Unknown)
				{
					s_fwPicker = kATFirmwareType_Unknown;
				} else if (s_settingsPage == ATMobileSettingsPage::Home) {
					mobileState.currentScreen = s_settingsReturnScreen;
#ifdef ALTIRRA_NETPLAY_ENABLED
					if (s_settingsReturnToNetplayHub) {
						s_settingsReturnToNetplayHub = false;
						ATNetplayUI::SaveToRegistry();
						ATNetplayUI::Navigate(
							ATNetplayUI::Screen::OnlinePlayHub);
					}
#endif
				} else {
					s_settingsPage = ATMobileSettingsPage::Home;
				}
			}
		}

		// Header — back arrow, title reflects current sub-page.
		float headerH = dp(48.0f);
		if (!ImGui::IsWindowAppearing() && s_settingsPage != previousPage
			&& s_settingsPage != ATMobileSettingsPage::Home)
			ImGui::SetKeyboardFocusHere();
		if (ATTouchButton("<", ImVec2(dp(48.0f), headerH),
			ATTouchButtonStyle::Subtle))
		{
			if (s_settingsPage == ATMobileSettingsPage::Firmware
				&& s_fwPicker != kATFirmwareType_Unknown)
			{
				s_fwPicker = kATFirmwareType_Unknown;
			} else if (s_settingsPage == ATMobileSettingsPage::Home) {
				mobileState.currentScreen = s_settingsReturnScreen;
#ifdef ALTIRRA_NETPLAY_ENABLED
				if (s_settingsReturnToNetplayHub) {
					s_settingsReturnToNetplayHub = false;
					ATNetplayUI::SaveToRegistry();
					ATNetplayUI::Navigate(
						ATNetplayUI::Screen::OnlinePlayHub);
				}
#endif
			} else {
				s_settingsPage = ATMobileSettingsPage::Home;
			}
		}
		ImGui::SameLine();
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (headerH - ImGui::GetTextLineHeight()) * 0.5f);
		const char *pageTitle = "Settings";
		switch (s_settingsPage) {
		case ATMobileSettingsPage::Home:        pageTitle = "Settings"; break;
		case ATMobileSettingsPage::Machine:     pageTitle = "Machine"; break;
		case ATMobileSettingsPage::Display:     pageTitle = "Display"; break;
		case ATMobileSettingsPage::Audio:       pageTitle = "Audio"; break;
		case ATMobileSettingsPage::Performance: pageTitle = "Performance"; break;
		case ATMobileSettingsPage::Controls:    pageTitle = "Controls"; break;
		case ATMobileSettingsPage::SaveState:   pageTitle = "Saves & Startup"; break;
		case ATMobileSettingsPage::Firmware:    pageTitle = "Firmware"; break;
		case ATMobileSettingsPage::GameLibrary: pageTitle = "Game Library"; break;
		case ATMobileSettingsPage::Metadata:    pageTitle = "Metadata"; break;
		case ATMobileSettingsPage::OnlinePlay:  pageTitle = "Online Play"; break;
		case ATMobileSettingsPage::AppUpdates:  pageTitle = "App Updates"; break;
		case ATMobileSettingsPage::Advanced:    pageTitle = "Advanced"; break;
		}
		ImGui::Text("%s", pageTitle);

		ImGui::Separator();
		ImGui::Spacing();

		// NavFlattened lets gamepad nav cross into the list without an
		// explicit "enter child" press — see mobile_hamburger.cpp.
		s_renderedPage = s_settingsPage;
		// Each page has its own scroll position. A position from a long
		// category list can put every item in a shorter page off-screen.
		ImGui::PushID(static_cast<int>(s_renderedPage));
		ImGui::BeginChild("SettingsScroll", ImVec2(0, 0),
			ImGuiChildFlags_NavFlattened);
		ATTouchDragScroll();

		// --- Settings home: category list with subtitle previews ---
		if (s_settingsPage == ATMobileSettingsPage::Home) {
			auto hwLabel = [&](){
				switch (sim.GetHardwareMode()) {
				case kATHardwareMode_800:   return "400/800";
				case kATHardwareMode_800XL: return "800XL";
				case kATHardwareMode_130XE: return "130XE";
				case kATHardwareMode_5200:  return "5200";
				default: return "?";
				}
			};
			const char *vsLabel = (sim.GetVideoStandard() == kATVideoStandard_PAL) ? "PAL" : "NTSC";
			const char *presetLabel = "Balanced";
			switch (mobileState.performancePreset) {
			case 0: presetLabel = "Efficient"; break;
			case 1: presetLabel = "Balanced"; break;
			case 2: presetLabel = "Quality"; break;
			case 3: presetLabel = "Custom"; break;
			}

			struct CatRow {
				const char *title;
				VDStringA subtitle;
				ATMobileSettingsPage target;
				const char *icon; // Material Icons codepoint (UTF-8)
				bool about = false; // Opens the About screen, not a page.
			};
			CatRow cats[12];
			static bool s_returnFromAbout = false;
			int n = 0;

			cats[n++] = { "Machine",
				VDStringA().sprintf("%s  \xC2\xB7  %s",
					hwLabel(), vsLabel),
				ATMobileSettingsPage::Machine,
				ICON_MD_MEMORY };

			{
				const char *scaleLabel =
					mobileState.interfaceScale == 0 ? "Small" :
					mobileState.interfaceScale == 2 ? "Large" : "Standard";
				cats[n++] = { "Display",
					VDStringA().sprintf("Size: %s  \xC2\xB7  Filter, effects", scaleLabel),
					ATMobileSettingsPage::Display,
					ICON_MD_DESKTOP_WINDOWS };
			}

			{
				const bool dualPokey = sim.IsDualPokeysEnabled();
				const bool driveSounds = ATUIGetDriveSoundsEnabled();
				cats[n++] = { "Audio",
					VDStringA().sprintf("Stereo: %s  \xC2\xB7  Drive sounds: %s",
						dualPokey ? "on" : "off",
						driveSounds ? "on" : "off"),
					ATMobileSettingsPage::Audio,
					ICON_MD_VOLUME_UP };
			}

			cats[n++] = { "Performance",
				VDStringA().sprintf("Preset: %s", presetLabel),
				ATMobileSettingsPage::Performance,
				ICON_MD_TUNE };

			cats[n++] = { "Controls",
				mobileState.showTouchControls
					? VDStringA().sprintf("Touch: on  \xC2\xB7  Menu: %s  \xC2\xB7  Size: %s",
						mobileState.showHamburgerMenu ? "on" : "off",
						mobileState.layoutConfig.controlSize == ATTouchControlSize::Small  ? "Small"  :
						mobileState.layoutConfig.controlSize == ATTouchControlSize::Large  ? "Large"  : "Medium")
					: VDStringA().sprintf("Touch: off  \xC2\xB7  Menu: %s",
						mobileState.showHamburgerMenu ? "on" : "off"),
				ATMobileSettingsPage::Controls,
				ICON_MD_VIDEOGAME_ASSET };

			cats[n++] = { "Saves & Startup",
				VDStringA("Startup choice, checkpoints, quick saves"),
				ATMobileSettingsPage::SaveState,
				ICON_MD_SAVE };

			{
				ATFirmwareManager *fwm = g_sim.GetFirmwareManager();
				ATFirmwareType kernelType = kATFirmwareType_KernelXL;
				switch (g_sim.GetHardwareMode()) {
				case kATHardwareMode_800:
					kernelType = kATFirmwareType_Kernel800_OSB;
					break;
				case kATHardwareMode_5200:
					kernelType = kATFirmwareType_Kernel5200;
					break;
				case kATHardwareMode_XEGS:
					kernelType = kATFirmwareType_KernelXEGS;
					break;
				default:
					kernelType = kATFirmwareType_KernelXL;
					break;
				}

				auto shortName = [&](uint64 id) -> VDStringA {
					if (!id)
						return VDStringA("Built-in HLE");
					ATFirmwareInfo info;
					if (fwm && fwm->GetFirmwareInfo(id, info))
						return VDTextWToU8(info.mName);
					return VDStringA("(unknown)");
				};

				uint64 kId = fwm ? fwm->GetDefaultFirmware(kernelType) : 0;
				VDStringA sub = shortName(kId);
				if (kernelType != kATFirmwareType_Kernel5200) {
					uint64 bId = fwm ? fwm->GetDefaultFirmware(kATFirmwareType_Basic) : 0;
					sub.append_sprintf("  \xC2\xB7  BASIC: %s",
						shortName(bId).c_str());
				}
				cats[n++] = { "Firmware", sub,
					ATMobileSettingsPage::Firmware,
					ICON_MD_FONT_DOWNLOAD };
			}

			{
				ATGameLibrary *lib = GetGameLibrary();
				int gameCount = lib ? (int)lib->GetEntryCount() : 0;
				int sourceCount = lib ? (int)lib->GetSources().size() : 0;
				cats[n++] = { "Game Library",
					sourceCount > 0
						? VDStringA().sprintf("%d game%s  \xC2\xB7  %d source%s",
							gameCount, gameCount == 1 ? "" : "s", sourceCount,
							sourceCount == 1 ? "" : "s")
						: VDStringA("(no sources)"),
					ATMobileSettingsPage::GameLibrary,
					ICON_MD_SPORTS_ESPORTS };
			}

#ifdef ALTIRRA_NETPLAY_ENABLED
			{
				const auto &prefs = ATNetplayUI::GetState().prefs;
				VDStringA sub;
				if (!prefs.nickname.empty()) {
					sub.sprintf("%s  \xC2\xB7  LAN %d / Net %d frames",
						prefs.nickname.c_str(),
						prefs.defaultInputDelayLan,
						prefs.defaultInputDelayInternet);
				} else if (prefs.isAnonymous) {
					sub.sprintf("Anonymous  \xC2\xB7  LAN %d / Net %d frames",
						prefs.defaultInputDelayLan,
						prefs.defaultInputDelayInternet);
				} else {
					sub = "Nickname, notifications, input delay";
				}
				cats[n++] = { "Online Play", sub,
					ATMobileSettingsPage::OnlinePlay,
					ICON_MD_PUBLIC };
			}
#endif

			cats[n++] = { "App Updates",
				VDStringA(ATNightlyGetSettingsSummary().c_str()),
				ATMobileSettingsPage::AppUpdates,
				ICON_MD_CLOUD_DOWNLOAD };

			// Advanced — Debug Log viewer, settings management,
			// and the destructive "Reset Altirra (delete all data)"
			// action.  Placed below the day-to-day pages; only the
			// read-only About row follows it.
			{
				VDStringA sub;
				if (ATSettingsIsResetPending())
					sub = "Reset scheduled for next launch";
				else
					sub = "Debug log, reset settings, wipe all data";
				cats[n++] = { "Advanced", sub,
					ATMobileSettingsPage::Advanced,
					ICON_MD_TROUBLESHOOT };
			}

			cats[n++] = { "About",
				VDStringA("Credits, licenses, current configuration"),
				ATMobileSettingsPage::Home,
				ICON_MD_INFO, true };

			float rowH = dp(76.0f);
			float rowGap = dp(10.0f);
			const ATMobilePalette &pal = ATMobileGetPalette();
			for (int i = 0; i < n; ++i) {
				ImGui::PushID(i);
				ImVec2 cursor = ImGui::GetCursorScreenPos();
				float availW = ImGui::GetContentRegionAvail().x;
				ImDrawList *dl = ImGui::GetWindowDrawList();

				ImGui::PushStyleColor(ImGuiCol_Header,        ImVec4(0, 0, 0, 0));
				ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
				ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(0, 0, 0, 0));
				if (cats[i].about ? s_returnFromAbout
					: cats[i].target == previousPage)
					ImGui::SetKeyboardFocusHere();
				if (ImGui::Selectable("##cat",  false,
					ImGuiSelectableFlags_None,
					ImVec2(availW, rowH)))
				{
					if (cats[i].about) {
						s_aboutReturnScreen = ATMobileUIScreen::Settings;
						mobileState.currentScreen = ATMobileUIScreen::About;
					} else {
						s_settingsPage = cats[i].target;
					}
				}
				if (cats[i].about)
					s_returnFromAbout = mobileState.currentScreen
						== ATMobileUIScreen::About;
				ImGui::PopStyleColor(3);

				bool itemHovered = ImGui::IsItemHovered();
				bool itemFocused = ImGui::IsItemFocused();
				uint32 bgTop    = (itemHovered || itemFocused)
					? pal.cardBgHoverTop : pal.cardBgTop;
				uint32 bgBottom = (itemHovered || itemFocused)
					? pal.cardBgHover   : pal.cardBg;

				ImVec2 cardTL = cursor;
				ImVec2 cardBR(cursor.x + availW, cursor.y + rowH);
				// Gradient card — uses the shared helper so the
				// rounded corners stay solid bottomCol (no corner
				// bleed).  Hairline border on top for definition.
				ATMobileDrawGradientRect(cardTL, cardBR,
					bgTop, bgBottom, dp(10.0f));
				dl->AddRect(cardTL, cardBR, pal.cardBorder,
					dp(10.0f), 0, 1.0f);
				if (itemFocused) {
					dl->AddRect(cardTL, cardBR, pal.rowFocus,
						dp(10.0f), 0, dp(2.0f));
				}

				// Optional leading icon — left-aligned at padLR with a
				// 16dp gap before the title (Material 3 list-row spec).
				// Reserving the slot unconditionally would mis-align
				// rows when iconFont is null, so leave it 0-wide on the
				// no-icon path and the title takes the full leading
				// area instead.
				ImFont *iconFont = cats[i].icon ? ATUIGetFontIcon() : nullptr;
				const float iconSize = iconFont ? iconFont->LegacySize : 0.0f;
				const float iconGap  = iconFont ? dp(16.0f)          : 0.0f;
				const float iconSlot = iconSize + iconGap;
				if (iconFont) {
					ImVec2 iconPos(
						cursor.x + dp(16.0f),
						cursor.y + (rowH - iconSize) * 0.5f);
					dl->AddText(iconFont, iconSize, iconPos,
						pal.text, cats[i].icon);
				}

				const float textLeft = cursor.x + dp(16.0f) + iconSlot;
				ImVec2 tcur(textLeft, cursor.y + dp(12.0f));
				dl->AddText(tcur, pal.text, cats[i].title);
				ImVec2 scur(textLeft, cursor.y + dp(44.0f));
				dl->AddText(scur, pal.textMuted,
					cats[i].subtitle.c_str());

				// Right-side chevron
				ImVec2 chev(cursor.x + availW - dp(28.0f),
					cursor.y + rowH * 0.5f - dp(8.0f));
				dl->AddText(chev, pal.textMuted, ">");

				ImGui::Dummy(ImVec2(0, rowGap));
				ImGui::PopID();
			}

			ImGui::Dummy(ImVec2(0, dp(32.0f)));
			ATTouchEndDragScroll();
			ImGui::EndChild();
			ImGui::PopID();
			ImGui::End();
			return;
		}

		if (s_settingsPage == ATMobileSettingsPage::AppUpdates)
			ATNightlyRenderSettings();

		// --- Sub-page: Machine ---
		if (s_settingsPage == ATMobileSettingsPage::Machine) {
		ATTouchSection("Machine");

		// Hardware type.  All four modes work with the built-in HLE
		// kernel — no user-supplied ROMs required.  Changing the
		// mode triggers a cold reset inside the simulator.
		{
			static const struct {
				const char *label;
				ATHardwareMode mode;
			} kHw[] = {
				{ "400/800",    kATHardwareMode_800    },
				{ "600/800XL",  kATHardwareMode_800XL  },
				{ "130XE",      kATHardwareMode_130XE  },
				{ "5200",       kATHardwareMode_5200   },
			};
			constexpr int kNumHw = (int)(sizeof(kHw) / sizeof(kHw[0]));

			ATHardwareMode curMode = sim.GetHardwareMode();
			int curIdx = 1; // default 800XL
			for (int i = 0; i < kNumHw; ++i)
				if (kHw[i].mode == curMode) { curIdx = i; break; }

			static const char *labels[kNumHw] = {
				kHw[0].label, kHw[1].label, kHw[2].label, kHw[3].label,
			};
			if (ATTouchSegmented("Hardware", &curIdx, labels, kNumHw)) {
				sim.SetHardwareMode(kHw[curIdx].mode);
				sim.ColdReset();
				// Hardware mode change can also reset memory mode in
				// the simulator (e.g. switching to 5200 forces 16K).
				// Save Hardware so all coupled defaults stick.
				ATPersistMobileEdit();
			}
		}

		// Video Standard — PAL / NTSC
		{
			int current = (sim.GetVideoStandard() == kATVideoStandard_PAL) ? 0 : 1;
			static const char *items[] = { "PAL", "NTSC" };
			ImGui::BeginDisabled(sim.GetHardwareMode() == kATHardwareMode_5200);
			if (ATTouchSegmented("Video Standard", &current, items, 2)) {
				ATSetVideoStandard(current == 0
					? kATVideoStandard_PAL : kATVideoStandard_NTSC);
				ATPersistMobileEdit();
			}
			ImGui::EndDisabled();
		}

		// Memory Size
		{
			static const struct {
				const char *label;
				ATMemoryMode mode;
			} kMemModes[] = {
				{ "16K",   kATMemoryMode_16K   },
				{ "48K",   kATMemoryMode_48K   },
				{ "64K",   kATMemoryMode_64K   },
				{ "128K",  kATMemoryMode_128K  },
				{ "320K",  kATMemoryMode_320K  },
				{ "1088K", kATMemoryMode_1088K },
			};
			ATMemoryMode curMode = sim.GetMemoryMode();
			int curIdx = 4; // default 320K
			int count = (int)(sizeof(kMemModes)/sizeof(kMemModes[0]));
			for (int i = 0; i < count; i++) {
				if (kMemModes[i].mode == curMode) { curIdx = i; break; }
			}
			static const char *labels[6] = {
				kMemModes[0].label, kMemModes[1].label, kMemModes[2].label,
				kMemModes[3].label, kMemModes[4].label, kMemModes[5].label,
			};
			if (ATTouchSegmented("Memory Size", &curIdx, labels, count)) {
				sim.SetMemoryMode(kMemModes[curIdx].mode);
				ATPersistMobileEdit();
			}
		}

		// BASIC toggle
		{
			bool basicEnabled = sim.IsBASICEnabled();
			if (ATTouchToggle("BASIC Enabled", &basicEnabled)) {
				sim.SetBASICEnabled(basicEnabled);
				ATPersistMobileEdit();
			}
		}

		// SIO Patch toggle
		{
			bool sioEnabled = sim.IsSIOPatchEnabled();
			if (ATTouchToggle("SIO Patch", &sioEnabled)) {
				sim.SetSIOPatchEnabled(sioEnabled);
				ATPersistMobileEdit();
			}
		}

		// ---- DEVICES (still on Machine page) ----
		// Quick on/off toggles for the most-requested internal expansion
		// devices.  Each toggle adds the device with the same defaults the
		// Desktop UI's "Configure System -> Devices -> Add Device" dialog
		// proposes (see RenderVBXEConfig / RenderCovoxConfig /
		// RenderSoundBoardConfig in ui_devconfig_devices.cpp), so a Gaming
		// Mode user gets exactly the same hardware as a Desktop user who
		// accepted the defaults.  Removal is a plain RemoveDevice() — the
		// user can still customise advanced parameters from Desktop Mode.
		ATTouchSection("Devices");

		{
			ATDeviceManager *devMgr = sim.GetDeviceManager();
			if (devMgr) {
				auto toggleDevice = [&](const char *tag, const char *label,
					std::function<void(ATPropertySet&)> setDefaults)
				{
					IATDevice *existing = devMgr->GetDeviceByTag(tag);
					bool present = (existing != nullptr);
					const bool wasPresent = present;
					if (ATTouchToggle(label, &present)) {
						bool changed = false;
						bool needsReboot = false;

						// Devices flagged kATDeviceDefFlag_RebootOnPlug
						// (Rapidus, BlackBox, MIO, SIDE, KMK/JZ IDE, MyIDE-II,
						// WarpOS) rewire the CPU/ROM map at plug time and
						// must trigger a cold reset; the simulator does not
						// auto-reset on AddDevice/RemoveDevice.  See
						// uidevices.cpp:1077,1162 for the Windows path.
						const ATDeviceDefinition *def =
							devMgr->GetDeviceDefinition(tag);
						if (def && (def->mFlags & kATDeviceDefFlag_RebootOnPlug))
							needsReboot = true;

						if (present && !wasPresent) {
							ATPropertySet pset;
							if (setDefaults)
								setDefaults(pset);
							try {
								if (devMgr->AddDevice(tag, pset, false))
									changed = true;
							} catch (...) {
								// AddDevice failed (bad firmware, conflict,
								// etc.).  Suppress — next frame's
								// GetDeviceByTag will resync the toggle.
							}
						} else if (!present && wasPresent) {
							ATUICloseDeviceConfigFor(existing);
							devMgr->RemoveDevice(existing);
							changed = true;
						}

						if (changed) {
							if (needsReboot)
								sim.ColdReset();
							ATPersistMobileEdit();
						}
					}
				};

				// VBXE — defaults match RenderVBXEConfig: FX 1.27, $D600,
				// no shared memory.  Only "version" needs to be written;
				// "alt_page" and "shared_mem" are absent for defaults.
				toggleDevice("vbxe", "VideoBoard XE (VBXE)",
					[](ATPropertySet &p) {
						p.SetUint32("version", 127);
					});

				// Covox — defaults match RenderCovoxConfig: $D600-D6FF,
				// 4 channels (stereo).
				toggleDevice("covox", "Covox",
					[](ATPropertySet &p) {
						p.SetUint32("base", 0xD600);
						p.SetUint32("size", 0x100);
						p.SetUint32("channels", 4);
					});

				// SoundBoard — defaults match RenderSoundBoardConfig:
				// version 1.2, base $D2C0.
				toggleDevice("soundboard", "SoundBoard",
					[](ATPropertySet &p) {
						p.SetUint32("version", 120);
						p.SetUint32("base", 0xD2C0);
					});

				// Rapidus Accelerator — no configurable parameters.
				toggleDevice("rapidus", "Rapidus Accelerator", nullptr);
			}
		}

		// ---- CPU (still on Machine page) ----
		// Mirrors Configure System -> CPU but exposes only the four chip
		// selections most users actually toggle in gameplay.  Other
		// 65C816 clock multipliers and the secondary CPU options
		// (Shadow ROM, NMI blocking, BRK/IRQ trapping, etc.) remain
		// reachable via Desktop Mode.
		ATTouchSection("CPU");

		{
			static const struct {
				ATCPUMode mode;
				uint32 subCycles;
				const char *label;
			} kCpu[] = {
				{ kATCPUMode_6502,    1, "6502C"        },
				{ kATCPUMode_65C02,   1, "65C02"        },
				{ kATCPUMode_65C816,  4, "65C816 7MHz"  },
				{ kATCPUMode_65C816, 12, "65C816 21MHz" },
			};
			constexpr int kNumCpu = (int)(sizeof(kCpu) / sizeof(kCpu[0]));

			ATCPUMode curMode = sim.GetCPU().GetCPUMode();
			uint32 curSub = sim.GetCPU().GetSubCycles();
			int curIdx = 0; // default 6502C if no exact match
			for (int i = 0; i < kNumCpu; ++i) {
				if (kCpu[i].mode == curMode && kCpu[i].subCycles == curSub) {
					curIdx = i;
					break;
				}
			}

			static const char *labels[kNumCpu] = {
				kCpu[0].label, kCpu[1].label, kCpu[2].label, kCpu[3].label,
			};
			if (ATTouchSegmented("CPU", &curIdx, labels, kNumCpu)) {
				// Cold reset only when chip type changes (not on a pure
				// speed change); matches Windows OnCommandSystemCPUMode
				// and ui_system_pages_computer.cpp:492.
				bool needReset =
					(!sim.IsCPUModeOverridden() && kCpu[curIdx].mode != curMode);
				sim.SetCPUMode(kCpu[curIdx].mode, kCpu[curIdx].subCycles);
				if (needReset)
					sim.ColdReset();
				ATPersistMobileEdit();
			}
		}

		{
			bool illegals = sim.GetCPU().AreIllegalInsnsEnabled();
			if (ATTouchToggle("Enable Illegal Instructions", &illegals)) {
				sim.GetCPU().SetIllegalInsnsEnabled(illegals);
				ATPersistMobileEdit();
			}
		}

		// ---- RANDOMIZATION (still on Machine page) ----
		ATTouchSection("Randomization");

		{
			bool randomLaunch = sim.IsRandomProgramLaunchDelayEnabled();
			if (ATTouchToggle("Randomize launch delay", &randomLaunch)) {
				sim.SetRandomProgramLaunchDelayEnabled(randomLaunch);
				ATPersistMobileEdit();
			}
		}
		ATTouchMutedText(
			"Delays program boot by a random number of cycles so "
			"POKEY's RNG seed varies between runs.  Default: on.");

		{
			bool randomFill = sim.IsRandomFillEXEEnabled();
			if (ATTouchToggle("Randomize memory on EXE load", &randomFill)) {
				sim.SetRandomFillEXEEnabled(randomFill);
				ATPersistMobileEdit();
			}
		}
		ATTouchMutedText(
			"Fills uninitialised RAM with random bytes before a .xex "
			"program loads.  Helps flush out games that relied on "
			"specific power-on RAM patterns.  Default: off.");
		} // end Machine page

		// --- Sub-page: Controls ---
		if (s_settingsPage == ATMobileSettingsPage::Controls) {
		ATTouchSection("Controls");

#ifdef __ANDROID__
		if (ATUIVirtualKeyboard_IsSecondaryDisplayAvailable()) {
			bool secondScreen = uiState.oskPlacement == kOSKPlacement_SecondScreen;
			if (ATTouchToggle("Keyboard on Second Screen", &secondScreen)) {
				uiState.oskPlacement = secondScreen
					? kOSKPlacement_SecondScreen : kOSKPlacement_Auto;
				ATPersistMobileEdit();
			}
		}
#endif

		// Show on-screen touch controls (joystick, fire, console keys)
		if (ATTouchToggle("Show Touch Controls", &mobileState.showTouchControls)) {
			SaveMobileConfig(mobileState);
		}

		ImGui::BeginDisabled(!mobileState.showTouchControls);
		if (ATTouchToggle("Keep Joystick with Keyboard",
				&mobileState.joystickWithKeyboard))
			SaveMobileConfig(mobileState);
		ImGui::EndDisabled();
		ATTouchMutedText("Keep the joystick and fire buttons available "
			"when you open the keyboard or 5200 keypad.");

		// Show hamburger menu button — independent of the gameplay
		// touch controls so the user can leave the menu visible while
		// watching a demo with a gamepad or just the keyboard.
		if (ATTouchToggle("Show Menu Button", &mobileState.showHamburgerMenu)) {
			SaveMobileConfig(mobileState);
		}

		if (ATTouchToggle("Hide On-Screen Controls When Idle",
				&mobileState.autoHideTouchOverlay))
			SaveMobileConfig(mobileState);
		if (mobileState.autoHideTouchOverlay)
			ATTouchMutedText("Touch the game to show the controls. "
				"Tap above the controls to show the menu and console buttons.");

#ifdef ALTIRRA_NETPLAY_ENABLED
		// Online Play emoticons — when on, the user can send icons
		// during a netplay session via F1 / R3 / on-screen button.
		// The on-screen speech-bubble button only appears when "Show
		// Touch Controls" above is also on (the button piggybacks on
		// the touch chrome — see touch_controls.cpp).  Always
		// togglable so the user can disable sending entirely even
		// when playing with a gamepad and touch controls hidden.
		{
			bool showEmotes = ATEmoteNetplay::GetSendEnabled();
			if (ATTouchToggle("Show Emoticons", &showEmotes)) {
				ATEmoteNetplay::SetSendEnabled(showEmotes);
				ATPersistMobileEdit();
			}
			if (!mobileState.showTouchControls) {
				ATTouchMutedText(
					"On-screen emoticon button needs \"Show Touch "
					"Controls\" enabled to appear.  F1 / R3 still "
					"open the picker when this option is on.");
			}
		}
#endif

		// Dependent controls — only meaningful when touch controls are visible
		if (!mobileState.showTouchControls)
			ImGui::BeginDisabled();

		// Joystick style
		{
			int js = (int)mobileState.layoutConfig.joystickStyle;
			static const char *styles[] = { "Analog", "D-Pad 8", "D-Pad 4" };
			if (ATTouchSegmented("Joystick Style", &js, styles, 3)) {
				mobileState.layoutConfig.joystickStyle = (ATTouchJoystickStyle)js;
				SaveMobileConfig(mobileState);
			}
		}

		// Computer joystick extension. The 5200 has its own A/B pair.
		if (sim.GetHardwareMode() != kATHardwareMode_5200) {
			int mode = mobileState.layoutConfig.fireButtons - 1;
			static const char *modes[] = { "Standard", "Joy2B", "Joy2B+" };
			ImGui::BeginDisabled(ATNetplayInput::IsActive());
			if (ATTouchSegmented("Fire Buttons", &mode, modes, 3)) {
				mobileState.layoutConfig.fireButtons = mode + 1;
				SaveMobileConfig(mobileState);
			}
			ImGui::EndDisabled();
			ATTouchMutedText(ATNetplayInput::IsActive()
				? "Online Play uses one fire button."
				: "Joy2B adds Fire 2. Joy2B+ also adds Fire 3.");
		}

		// Control size
		{
			int sz = (int)mobileState.layoutConfig.controlSize;
			static const char *sizes[] = { "Small", "Medium", "Large" };
			if (ATTouchSegmented("Control Size", &sz, sizes, 3)) {
				mobileState.layoutConfig.controlSize = (ATTouchControlSize)sz;
				SaveMobileConfig(mobileState);
			}
		}

		// Control opacity — 10%-100%
		{
			int pct = (int)(mobileState.layoutConfig.controlOpacity * 100.0f + 0.5f);
			if (ATTouchSlider("Opacity", &pct, 10, 100, "%d%%")) {
				mobileState.layoutConfig.controlOpacity = pct / 100.0f;
				SaveMobileConfig(mobileState);
			}
		}

		// Haptic feedback
		if (ATTouchToggle("Haptic Feedback", &mobileState.layoutConfig.hapticEnabled)) {
			SaveMobileConfig(mobileState);
			ATTouchControls_SetHapticEnabled(mobileState.layoutConfig.hapticEnabled);
		}

		if (!mobileState.showTouchControls)
			ImGui::EndDisabled();
		} // end Controls page

		// --- Sub-page: Save State ---
		if (s_settingsPage == ATMobileSettingsPage::SaveState) {
		ATTouchSection("Startup");
		const char *startupOptions[] = {"Game Library", "Last game"};
		int startup = mobileState.autoRestoreOnStart ? 1 : 0;
		if (ATTouchSegmented("When Altirra starts, open", &startup, startupOptions, 2)) {
			mobileState.autoRestoreOnStart = startup == 1;
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText(
			"Last game continues from its latest checkpoint. If you exited "
			"without saving one, the library opens instead.");
#ifdef __ANDROID__
		ATTouchMutedText(mobileState.autoSaveOnSuspend
			? "If Android closes Altirra in the background while a game is open, "
				"returning from recent apps continues that game with either choice."
			: "Auto-save on background is off. If Android closes Altirra in the "
				"background, you can only return to the last checkpoint you saved.");
#endif

		ATTouchSection("Continue checkpoints");
		const char *launchOptions[] = {"Ask", "Start fresh", "Continue"};
		int launch = static_cast<int>(mobileState.gameLaunch);
		if (ATTouchSegmented("When opening a game", &launch, launchOptions, 3)) {
			mobileState.gameLaunch = static_cast<ATMobileUIState::GameLaunch>(launch);
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText("This applies when opening games from the library. "
			"Games without a checkpoint start fresh.");
		ATTouchMutedText(
			"Continue loads the latest checkpoint for that game version. "
			"Start fresh boots the game normally and keeps the earlier "
			"checkpoint until you save a new one.");

		if (ATTouchToggle("Save when switching games",
			&mobileState.autoSaveOnGameSwitch))
		{
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText(
			"Save the current game before opening a different game. "
			"Resume current session returns to your live progress from the library.");

#ifdef __ANDROID__
		// Other platforms keep running in the background.
		if (ATTouchToggle("Auto-save on background",
			&mobileState.autoSaveOnSuspend))
		{
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText(
			"Save a checkpoint for the current game when the app goes to the background.");
#endif

		if (ATTouchToggle("Save on quick exit",
			&mobileState.saveStateOnExit))
		{
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText(
			"Save a checkpoint when exiting with the exit confirmation disabled. "
			"With confirmation enabled, choose Save & exit.");

		ImGui::BeginDisabled(!mobileState.gameLoaded
			|| ATGetLastBootMediaPathSDL3().empty());
		if (ATTouchButton("Save checkpoint now", ImVec2(-1, dp(48.0f)),
			ATTouchButtonStyle::Accent, ICON_MD_SAVE)) {
			std::string error;
			if (ATMobileUI_SaveSuspendState(sim, mobileState, &error))
				ATTouchPushFeedback("Checkpoint saved",
					"Continue will pick up from here.", ATTouchToastSeverity::Success);
			else
				ShowInfoModal("Could not save checkpoint", error.c_str());
		}
		ImGui::EndDisabled();

		ATTouchSection("Quick saves");
		ATTouchMutedText("Use Quick Load to restore your manual quick save.");
		float halfW = (ImGui::GetContentRegionAvail().x - dp(8.0f)) * 0.5f;
		if (ATTouchButton("Quick Save", ImVec2(halfW, dp(56.0f)),
			ATTouchButtonStyle::Accent, ICON_MD_SAVE))
		{
			try {
				VDStringW path = QuickSaveStatePath();
				SaveMobileStateAtomically(sim, path, path + L".tmp");
				ATTouchPushFeedback("Saved", "Emulator state saved.",
					ATTouchToastSeverity::Success);
			} catch (const MyError &e) {
				ShowInfoModal("Save Failed", e.c_str());
			}
		}
		ImGui::SameLine();
		if (ATTouchButton("Quick Load", ImVec2(halfW, dp(56.0f)),
			ATTouchButtonStyle::Neutral, ICON_MD_RESTORE)) {
			VDStringW path = QuickSaveStatePath();
			if (!VDDoesPathExist(path.c_str())) {
				ShowInfoModal("No State", "No saved state available to load.");
			} else {
				try {
					ATImageLoadContext ctx{};
					if (sim.Load(path.c_str(), kATMediaWriteMode_RO, &ctx)) {
						sim.Resume();
						mobileState.gameLoaded = true;
						ATTouchPushFeedback("Loaded",
							"Emulator state restored.",
							ATTouchToastSeverity::Success);
					}
				} catch (const MyError &e) {
					ShowInfoModal("Load Failed", e.c_str());
				}
			}
		}

		} // end Save State page

		// --- Sub-page: Display (Filter + Visual Effects) ---
		if (s_settingsPage == ATMobileSettingsPage::Display) {
		ATTouchSection("Visual Effects");

		// Backends without GPU shader effects (WASM's SDL_Renderer,
		// the desktop SDL_Renderer fallback) can't render bloom,
		// distortion, aperture grille, or vignette — those toggles
		// are hidden entirely so the user can't pick something the
		// pipeline will silently drop.  Scanlines stay because they
		// run in the CPU artifacting path on every backend.
		IDisplayBackend *fxBackend = ATUIGetDisplayBackend();
		bool hwScreenFX = fxBackend && fxBackend->SupportsScreenFX();

		// Manually toggling any visual effect moves the performance
		// preset to Custom so the user can see they've left the
		// bundle.
		auto markCustom = [&](){ mobileState.performancePreset = 3; };

		// PAL/NTSC Artifacting — shares state with the desktop UI's
		// Configure System > Outputs > Artifacting combo.  Persisted
		// by settings.cpp under "GTIA: Artifacting mode"
		// (kATSettingsCategory_View).
		//
		// First-enable from a None state seeds AutoHi (the Setup
		// Wizard "Authentic" default at ui_tools_setup_wizard.cpp:616).
		// Subsequent toggles cache the last non-None mode and restore
		// it on re-enable, so a user who picked NTSCHi/PALHi/Auto from
		// the desktop dialog doesn't silently lose that choice the
		// moment they flip this toggle off and back on.
		{
			ATGTIAEmulator &gtia = sim.GetGTIA();
			static ATArtifactMode sSavedArtifactMode = ATArtifactMode::AutoHi;
			ATArtifactMode curMode = gtia.GetArtifactingMode();
			bool artifactingOn = (curMode != ATArtifactMode::None);
			if (ATTouchToggle("PAL/NTSC Artifacting", &artifactingOn)) {
				if (artifactingOn) {
					gtia.SetArtifactingMode(sSavedArtifactMode);
				} else {
					if (curMode != ATArtifactMode::None)
						sSavedArtifactMode = curMode;
					gtia.SetArtifactingMode(ATArtifactMode::None);
				}
				ATPersistMobileEdit();
			} else if (curMode != ATArtifactMode::None) {
				// Keep the cache in sync when the user changes the
				// mode from elsewhere (Configure System combo, etc.)
				// so a later off→on round trip restores their newest
				// choice rather than a stale one.
				sSavedArtifactMode = curMode;
			}
		}

		if (ATTouchToggle("Scanlines", &mobileState.fxScanlines)) {
			markCustom();
			SaveMobileConfig(mobileState);
			try { ATMobileUI_ApplyVisualEffects(mobileState); } catch (...) {}
		}

		if (hwScreenFX) {
			if (ATTouchToggle("Bloom", &mobileState.fxBloom)) {
				markCustom();
				SaveMobileConfig(mobileState);
				try { ATMobileUI_ApplyVisualEffects(mobileState); } catch (...) {}
			}

			if (ATTouchToggle("CRT Distortion", &mobileState.fxDistortion)) {
				markCustom();
				SaveMobileConfig(mobileState);
				try { ATMobileUI_ApplyVisualEffects(mobileState); } catch (...) {}
			}

			if (ATTouchToggle("Aperture Grille", &mobileState.fxApertureGrille)) {
				markCustom();
				SaveMobileConfig(mobileState);
				try { ATMobileUI_ApplyVisualEffects(mobileState); } catch (...) {}
			}

			if (ATTouchToggle("Vignette", &mobileState.fxVignette)) {
				markCustom();
				SaveMobileConfig(mobileState);
				try { ATMobileUI_ApplyVisualEffects(mobileState); } catch (...) {}
			}
		}

		ATTouchSection("Interface");

		// Interface scale — lets the user shrink the chrome on
		// small-screen landscape where headers + shortcut bar
		// consume most of the display, or enlarge for accessibility.
		{
			int sc = mobileState.interfaceScale;
			static const char *sizes[] = { "Small", "Standard", "Large" };
			if (ATTouchSegmented("Interface Size", &sc, sizes, 3)) {
				mobileState.interfaceScale = sc;
				SaveMobileConfig(mobileState);
			}
		}

		// Theme selector.  Mirrors the Appearance page in the Desktop
		// Settings dialog (see ui_system_pages_b.cpp / Theme combo).
		// The switch takes effect immediately via ATUIApplyTheme(); we
		// then flush Settings to the in-memory registry AND to disk
		// synchronously so the choice survives an OS-side process kill,
		// swipe-away, or crash — no dependency on clean-exit code.
		{
			int th = (int)g_ATOptions.mThemeMode;
			static const char *themes[] = { "System", "Light", "Dark" };
			if (ATTouchSegmented("Theme", &th, themes, 3)) {
				ATOptions prev(g_ATOptions);
				g_ATOptions.mThemeMode = (ATUIThemeMode)th;
				if (g_ATOptions != prev) {
					g_ATOptions.mbDirty = true;
					ATOptionsRunUpdateCallbacks(&prev);
					ATOptionsSave();                 // write in-memory registry
					try { ATRegistryFlushToDisk(); } // flush to settings.ini
					catch (...) {}
					ATUIApplyTheme();                // live restyle
				}
			}
			ATTouchMutedText(
				"System follows your desktop's dark/light preference.  "
				"Light and Dark override it.  Changes are saved "
				"immediately.");
		}

		ATTouchSection("Display");

#ifndef __EMSCRIPTEN__
		// SDL3 extension shared with the Desktop Display Settings dialog.
		// Backend resources cannot be replaced safely while the app is running,
		// so this selection is persisted for the next launch.
		{
			ATDisplayBackendPreference preference =
				ATDisplayBackendPreferenceLoad();
			int rendererIndex = (int)preference;
			static const char *renderers[] = {
				"SDL GPU", "OpenGL", "Compatible", "Auto"
			};
			static const char *compact[] = { "GPU", "GL", "SDL", "Auto" };
			const bool narrow = ImGui::GetContentRegionAvail().x
				< (ImGui::CalcTextSize("Compatible").x + ImGui::GetFontSize()) * 4;
			if (ATTouchSegmented("Renderer", &rendererIndex,
				narrow ? compact : renderers, IM_ARRAYSIZE(renderers))) {
				ATDisplayBackendPreferenceSave(
					(ATDisplayBackendPreference)rendererIndex);
			}

			IDisplayBackend *activeBackend = ATUIGetDisplayBackend();
			char rendererStatus[160];
			snprintf(rendererStatus, sizeof rendererStatus,
				"Active: %s. Changes apply after restart. Auto checks GPU "
				"and OpenGL before using SDL compatibility mode.",
				activeBackend
					? ATDisplayBackendTypeName(activeBackend->GetType())
					: "Unknown");
			ATTouchMutedText(rendererStatus);
		}
#endif

#ifdef __ANDROID__
		// Full Screen — hides the OS status bar and navigation bar so
		// the emulator canvas occupies the entire physical screen,
		// like a video player going fullscreen.  Swipe from the top or
		// bottom edge to transiently reveal them; they auto-hide on
		// idle.  Persisted and re-applied at startup.
		if (ATTouchToggle("Full Screen", &mobileState.fullScreenImmersive)) {
			ATAndroid_SetImmersiveMode(mobileState.fullScreenImmersive);
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText(
			"Hide the system status bar and navigation bar so the "
			"emulator fills the whole screen.  Swipe from the top or "
			"bottom edge to bring them back temporarily.");
#endif

		// Filter mode
		{
			ATDisplayFilterMode curFM = ATUIGetDisplayFilterMode();
			int idx = 0;
			switch (curFM) {
			case kATDisplayFilterMode_Point:        idx = 0; break;
			case kATDisplayFilterMode_Bilinear:     idx = 1; break;
			case kATDisplayFilterMode_SharpBilinear:idx = 2; break;
			default: idx = 1; break;
			}
			static const char *filters[] = { "Sharp", "Bilinear", "Sharp Bi" };
			if (ATTouchSegmented("Filter Mode", &idx, filters, 3)) {
				static const ATDisplayFilterMode kModes[] = {
					kATDisplayFilterMode_Point,
					kATDisplayFilterMode_Bilinear,
					kATDisplayFilterMode_SharpBilinear,
				};
				ATUISetDisplayFilterMode(kModes[idx]);
				mobileState.performancePreset = 3;  // Custom
				SaveMobileConfig(mobileState);
				// Filter mode is owned by ATSettingsExchangeView, not
				// the mobile-only registry — persist that too so the
				// choice survives a process kill.
				ATPersistMobileEdit();
			}
		}
#ifdef __ANDROID__
		ATTouchSection("Scrolling");
		static const char *scrollingModes[] = { "Auto", "Battery saving", "Smooth" };
		int scrolling = static_cast<int>(mobileState.scrolling);
		if (ATTouchSegmented("Menu refresh", &scrolling, scrollingModes, 3)) {
			mobileState.scrolling = static_cast<ATMobileUIState::Scrolling>(scrolling);
			SaveMobileConfig(mobileState);
		}
		ATTouchMutedText("Auto saves power with Efficient and uses the display refresh rate "
			"with the other presets. This setting applies to menus and the Game Library.");
#endif
		} // end Display page

		// --- Sub-page: Audio ---
		// Simplified mirror of Desktop's Audio category page
		// (ui_system_pages_outputs.cpp RenderAudioCategory).  Only the
		// most-used toggles plus output latency are exposed here;
		// advanced POKEY channel enables, non-linear mixing and the
		// audio monitor/scope live in the desktop Configure System
		// dialog.
		if (s_settingsPage == ATMobileSettingsPage::Audio) {
			ATTouchSection("Audio");

			// Stereo — enables a second POKEY so software that
			// programs both chips (a few demos, a handful of games)
			// outputs independent left/right channels.  Mono software
			// sounds identical either way; keeping this OFF by default
			// matches Desktop / Windows Altirra and saves a little
			// CPU on the POKEY + filter path.
			//
			// "Audio: Dual POKEYs enabled" is actually persisted by
			// ATSettingsExchangeHardware, not ATSettingsExchangeSound —
			// Windows groups it with the rest of the hardware-config
			// keys.  ATPersistMobileEdit() now saves every relevant
			// category, so callers no longer need to match key →
			// category by hand.
			{
				bool dualPokey = sim.IsDualPokeysEnabled();
				if (ATTouchToggle("Stereo (Dual POKEY)", &dualPokey)) {
					sim.SetDualPokeysEnabled(dualPokey);
					ATPersistMobileEdit();
				}
			}
			ATTouchMutedText(
				"Enable a second POKEY for software that outputs "
				"independent left/right audio.  Mono software sounds "
				"the same either way.  Default: off.");

			ATPokeyEmulator &pokey = sim.GetPokey();

			// Downmix stereo to mono — keeps dual POKEY emulation
			// active but mixes both channels into a single mono
			// output.  Useful on devices with only one speaker or
			// when the user prefers a centred mix.
			{
				bool stereoMono = pokey.IsStereoAsMonoEnabled();
				if (ATTouchToggle("Downmix stereo to mono", &stereoMono)) {
					pokey.SetStereoAsMonoEnabled(stereoMono);
					ATPersistMobileEdit();
				}
			}

			// Drive sounds — reproduces the mechanical clicks and
			// head-stepping noise of a real 810/1050 drive.  Purely
			// cosmetic; some users find it adds to the experience,
			// others consider it noise pollution.
			{
				bool driveSounds = ATUIGetDriveSoundsEnabled();
				if (ATTouchToggle("Drive Sounds", &driveSounds)) {
					ATUISetDriveSoundsEnabled(driveSounds);
					ATPersistMobileEdit();
				}
			}
			ATTouchMutedText(
				"Simulate the mechanical clicks and head-stepping of a "
				"real disk drive.  Default: off.");

			// Output latency — same setting as Desktop's Audio Options
			// dialog (ui_recording.cpp:571).  Backed by
			// IATAudioOutput::SetLatency, persisted under
			// "Audio: Latency" in kATSettingsCategory_Sound, so the
			// value round-trips with the Windows / Desktop UI.  Ticks
			// 1..50 → 10..500 ms in 10 ms steps; "%d0 ms" format
			// renders the tick followed by literal "0 ms".
			if (IATAudioOutput *audioOut = sim.GetAudioOutput()) {
				int latency = audioOut->GetLatency();
				int tick = (latency + 5) / 10;
				tick = std::clamp(tick, 1, 50);
				if (ATTouchSlider("Latency", &tick, 1, 50, "%d0 ms")) {
					audioOut->SetLatency(tick * 10);
					ATPersistMobileEdit();
				}
			}
			ATTouchMutedText(
				"Audio buffer length.  Lower values reduce delay between "
				"emulator events and sound but may cause crackling on "
				"slower devices.  Default: 30 ms.");
		} // end Audio page

		// --- Sub-page: Performance (bundled preset) ---
		if (s_settingsPage == ATMobileSettingsPage::Performance) {
		ATTouchSection("Visual preset");

		ATTouchMutedText(
			"Choose a preset that bundles visual effects and the "
			"display filter for a consistent trade-off.  Pick "
			"Efficient on older devices, Quality on flagships.");
		ImGui::Spacing();

		{
			// When preset == 3 (Custom) we pass it through unchanged:
			// ATTouchSegmented highlights the matching index or none
			// if out of range, so Custom correctly shows no segment
			// active while the Custom label below explains why.
			int p = mobileState.performancePreset;
			static const char *items[] = { "Efficient", "Balanced", "Quality" };
			if (ATTouchSegmented("Preset", &p, items, 3)) {
				mobileState.performancePreset = p;
				SaveMobileConfig(mobileState);
				ATMobileUI_ApplyPerformancePreset(mobileState);
			}
			if (mobileState.performancePreset == 3) {
				const ATMobilePalette &warnPal = ATMobileGetPalette();
				ImGui::PushStyleColor(ImGuiCol_Text,
					ATMobileCol(warnPal.warning));
				ImGui::TextUnformatted(
					"Preset: Custom (you've manually changed a visual "
					"setting — pick a preset above to revert).");
				ImGui::PopStyleColor();
			}
		}

		ATUIRenderFrameTiming(uiState, true);
		} // end Performance page

		// --- Sub-page: Firmware (extracted to mobile_settings_firmware.cpp) ---
		if (s_settingsPage == ATMobileSettingsPage::Firmware) {
			RenderSettingsPage_Firmware(mobileState);
		}

		// --- Sub-page: Metadata (mobile_settings_metadata.cpp) ---
		if (s_settingsPage == ATMobileSettingsPage::Metadata) {
			RenderSettingsPage_Metadata(mobileState);
		}

		// --- Sub-page: Game Library ---
		if (s_settingsPage == ATMobileSettingsPage::GameLibrary) {
			ATGameLibrary *lib = GetGameLibrary();
			if (!lib) {
				GameBrowser_Init();
				lib = GetGameLibrary();
			}

			// Metadata sits at the top of the Game Library page: it is
			// the thing a user with a freshly-scanned library wants
			// next, and burying it under the folder list would hide it.
			ATTouchSection("Metadata");
			{
				char sub[96];
				const int missing = lib
					? ATMetadataCountEntries(*lib, true) : 0;
				if (ATMetadataGetScraper().IsRunning()) {
					std::snprintf(sub, sizeof sub, "Downloading %d / %d...",
						ATMetadataGetScraper().GetDone(),
						ATMetadataGetScraper().GetTotal());
				} else if (missing > 0) {
					std::snprintf(sub, sizeof sub,
						"%d game%s without covers or descriptions",
						missing, missing == 1 ? "" : "s");
				} else {
					std::snprintf(sub, sizeof sub,
						"Covers, descriptions and screenshots");
				}
				if (ATTouchListItem("Game metadata", sub, false, true,
					ICON_MD_CLOUD_DOWNLOAD))
				{
					s_settingsPage = ATMobileSettingsPage::Metadata;
				}
			}

			ATTouchSection("Game Folders");

			if (lib) {
				auto sources = lib->GetSources();
				for (int i = 0; i < (int)sources.size(); ++i) {
					if (sources[i].mbIsArchive || sources[i].mbIsFile)
						continue;

					ImGui::PushID(i);
					VDStringA pathU8 = ATGameLibrarySourceLabel(sources[i]);
					float rowH = dp(44.0f);
					ImVec2 cursor = ImGui::GetCursorScreenPos();
					float availW = ImGui::GetContentRegionAvail().x;
					float removeW = dp(40.0f);

					ImGui::PushClipRect(ImVec2(cursor.x, cursor.y),
						ImVec2(cursor.x + availW - removeW - dp(4.0f),
							cursor.y + rowH), true);
					ImGui::SetCursorPosY(ImGui::GetCursorPosY()
						+ (rowH - ImGui::GetTextLineHeight()) * 0.5f);
					ImGui::TextUnformatted(pathU8.c_str());
					ImGui::PopClipRect();

					ImGui::SameLine(availW - removeW);
					float btnY = cursor.y + (rowH - dp(32.0f)) * 0.5f
						- ImGui::GetCursorScreenPos().y + ImGui::GetCursorPosY();
					ImGui::SetCursorPosY(btnY);
					if (ATTouchButton("X##rm", ImVec2(dp(32.0f), dp(32.0f)),
						ATTouchButtonStyle::Subtle))
					{
						sources.erase(sources.begin() + i);
						lib->SetSources(sources);
						lib->PurgeRemovedSourceEntries();
						lib->SaveSettingsToRegistry();
						lib->StartScan();
						extern void GameBrowser_Invalidate();
						GameBrowser_Invalidate();
						extern void ATRegistryFlushToDisk();
						ATRegistryFlushToDisk();
						ImGui::PopID();
						break;
					}

					ImGui::SetCursorPosY(cursor.y - ImGui::GetWindowPos().y
						+ ImGui::GetScrollY() + rowH);
					ImGui::PopID();
				}
			}

			if (ATTouchButton("Add Folder", ImVec2(-1, dp(44.0f)),
				ATTouchButtonStyle::Accent, ICON_MD_CREATE_NEW_FOLDER))
			{
				// Drop any sticky zip-browsing state so the folder
				// picker opens on the real filesystem, and make sure
				// no other picker mode is still armed.
				s_zipArchivePath.clear();
				s_zipInternalDir.clear();
				s_archiveFilePickerMode = false;
				s_archiveFilePickerCallback = nullptr;
				s_folderPickerMode = true;
				s_folderPickerReturnScreen = ATMobileUIScreen::Settings;
				s_folderPickerCallback = [](const VDStringW &path) {
					ATGameLibrary *lib = GetGameLibrary();
					if (!lib) return;
					auto sources = lib->GetSources();
					GameSource src;
					src.mPath = path;
					src.mbIsArchive = false;
					sources.push_back(std::move(src));
					lib->SetSources(std::move(sources));
					lib->SaveSettingsToRegistry();
					lib->StartScan();
					GameBrowser_Invalidate();
					extern void ATRegistryFlushToDisk();
					ATRegistryFlushToDisk();
				};
				s_settingsPage = ATMobileSettingsPage::GameLibrary;
				s_fileBrowserNeedsRefresh = true;
				mobileState.currentScreen = ATMobileUIScreen::FileBrowser;
			}

			ImGui::Spacing();
			ATTouchSection("Game Archives");

			if (lib) {
				auto sources = lib->GetSources();
				for (int i = 0; i < (int)sources.size(); ++i) {
					if (!sources[i].mbIsArchive)
						continue;

					ImGui::PushID(1000 + i);
					VDStringA pathU8 = ATGameLibrarySourceLabel(sources[i]);
					float rowH = dp(44.0f);
					ImVec2 cursor = ImGui::GetCursorScreenPos();
					float availW = ImGui::GetContentRegionAvail().x;
					float removeW = dp(40.0f);

					ImGui::PushClipRect(ImVec2(cursor.x, cursor.y),
						ImVec2(cursor.x + availW - removeW - dp(4.0f),
							cursor.y + rowH), true);
					ImGui::SetCursorPosY(ImGui::GetCursorPosY()
						+ (rowH - ImGui::GetTextLineHeight()) * 0.5f);
					ImGui::TextUnformatted(pathU8.c_str());
					ImGui::PopClipRect();

					ImGui::SameLine(availW - removeW);
					float btnY = cursor.y + (rowH - dp(32.0f)) * 0.5f
						- ImGui::GetCursorScreenPos().y + ImGui::GetCursorPosY();
					ImGui::SetCursorPosY(btnY);
					if (ATTouchButton("X##rm", ImVec2(dp(32.0f), dp(32.0f)),
						ATTouchButtonStyle::Subtle))
					{
						sources.erase(sources.begin() + i);
						lib->SetSources(sources);
						lib->PurgeRemovedSourceEntries();
						lib->SaveSettingsToRegistry();
						lib->StartScan();
						extern void GameBrowser_Invalidate();
						GameBrowser_Invalidate();
						extern void ATRegistryFlushToDisk();
						ATRegistryFlushToDisk();
						ImGui::PopID();
						break;
					}

					ImGui::SetCursorPosY(cursor.y - ImGui::GetWindowPos().y
						+ ImGui::GetScrollY() + rowH);
					ImGui::PopID();
				}
			}

			if (ATTouchButton(ATUIGetLibraryURLStatus().pending
				? "Import progress" : "Add from URL",
				ImVec2(-1, dp(44.0f)), ATTouchButtonStyle::Accent,
				ICON_MD_ARCHIVE))
				ATUIShowLibraryURLDialog();

			if (ATTouchButton("Add Archive (ZIP)",
				ImVec2(-1, dp(44.0f)), ATTouchButtonStyle::Accent,
				ICON_MD_ARCHIVE))
			{
				// Archive-file-picker mode — the user selects a single
				// archive file (.zip/.atz/.gz/.arc).  Tapping the archive
				// does NOT enter it; the callback receives the ZIP's path.
				// Clear any leftover zip-browsing state so the picker
				// opens on the real filesystem, not a zip the user had
				// drilled into during a prior Load Game session, and
				// make sure no other picker mode is still armed.
				s_zipArchivePath.clear();
				s_zipInternalDir.clear();
				s_folderPickerMode = false;
				s_folderPickerCallback = nullptr;
				s_archiveFilePickerMode = true;
				s_archiveFilePickerReturnScreen =
					ATMobileUIScreen::Settings;
				s_archiveFilePickerCallback =
					[](const VDStringW &archivePath)
				{
					ATGameLibrary *lib = GetGameLibrary();
					if (!lib) return;

					// Skip if this archive is already in the list.
					auto sources = lib->GetSources();
					for (const auto &s : sources) {
						if (s.mbIsArchive && s.mPath == archivePath)
							return;
					}

					GameSource src;
					src.mPath = archivePath;
					src.mbIsArchive = true;
					sources.push_back(std::move(src));
					lib->SetSources(std::move(sources));
					lib->SaveSettingsToRegistry();
					lib->StartScan();
					GameBrowser_Invalidate();
					extern void ATRegistryFlushToDisk();
					ATRegistryFlushToDisk();
				};
				s_settingsPage = ATMobileSettingsPage::GameLibrary;
				s_fileBrowserNeedsRefresh = true;
				mobileState.currentScreen = ATMobileUIScreen::FileBrowser;
			}

			ImGui::Spacing();
			ATTouchSection("Game Files");

#ifdef __ANDROID__
			if (ATTouchButton("Add Game File", ImVec2(-1, dp(44.0f)),
				ATTouchButtonStyle::Accent, ICON_MD_FOLDER_OPEN)) {
				const SDL_DialogFileFilter filter{"Game file or archive", "*"};
				ATUIShowOpenFileDialog('glig', AddAndroidLibraryFile,
					nullptr, g_pWindow, &filter, 1, false);
			}
#endif

			if (lib) {
				auto sources = lib->GetSources();
				for (int i = 0; i < (int)sources.size(); ++i) {
					if (!sources[i].mbIsFile)
						continue;

					ImGui::PushID(2000 + i);
					VDStringA pathU8 = ATGameLibrarySourceLabel(sources[i]);
					float rowH = dp(44.0f);
					ImVec2 cursor = ImGui::GetCursorScreenPos();
					float availW = ImGui::GetContentRegionAvail().x;
					float removeW = dp(40.0f);

					ImGui::PushClipRect(ImVec2(cursor.x, cursor.y),
						ImVec2(cursor.x + availW - removeW - dp(4.0f),
							cursor.y + rowH), true);
					ImGui::SetCursorPosY(ImGui::GetCursorPosY()
						+ (rowH - ImGui::GetTextLineHeight()) * 0.5f);
					ImGui::TextUnformatted(pathU8.c_str());
					ImGui::PopClipRect();

					ImGui::SameLine(availW - removeW);
					float btnY = cursor.y + (rowH - dp(32.0f)) * 0.5f
						- ImGui::GetCursorScreenPos().y + ImGui::GetCursorPosY();
					ImGui::SetCursorPosY(btnY);
					if (ATTouchButton("X##rm", ImVec2(dp(32.0f), dp(32.0f)),
						ATTouchButtonStyle::Subtle))
					{
						sources.erase(sources.begin() + i);
						lib->SetSources(sources);
						lib->PurgeRemovedSourceEntries();
						lib->SaveSettingsToRegistry();
						lib->StartScan();
						extern void GameBrowser_Invalidate();
						GameBrowser_Invalidate();
						extern void ATRegistryFlushToDisk();
						ATRegistryFlushToDisk();
						ImGui::PopID();
						break;
					}

					ImGui::SetCursorPosY(cursor.y - ImGui::GetWindowPos().y
						+ ImGui::GetScrollY() + rowH);
					ImGui::PopID();
				}
			}

			ImGui::Spacing();
			ImGui::Spacing();
			ATTouchSection("Options");

			if (lib) {
				GameLibrarySettings settings = lib->GetSettings();
				bool changed = false;

				if (ATTouchToggle("Scan subfolders recursively",
					&settings.mbRecursive))
					changed = true;

				if (ATTouchToggle("Match game-art from other folders",
					&settings.mbCrossFolderArt))
					changed = true;

				if (ATTouchToggle("Add booted games to library",
					&settings.mbAddBootedToLibrary))
					changed = true;

				{
					static const char *sizes[] = { "Small", "Medium", "Large" };
					if (ATTouchSegmented("Grid tile size",
						&settings.mGridSize, sizes, 3))
						changed = true;
				}

				{
					static const char *sizes[] = { "Compact", "Medium", "Large" };
					if (ATTouchSegmented("List row size",
						&settings.mListSize, sizes, 3))
						changed = true;
				}

				if (changed) {
					lib->SetSettings(settings);
					lib->SaveSettingsToRegistry();
					extern void ATRegistryFlushToDisk();
					ATRegistryFlushToDisk();
				}
			}

			ImGui::Spacing();
			ImGui::Spacing();
			ATTouchSection("Library");

			if (lib) {
				ImGui::Text("Games found: %d",
					(int)lib->GetEntryCount());

				if (lib->GetLastScanTime() > 0) {
					uint64_t ago = (uint64_t)std::time(nullptr)
						- lib->GetLastScanTime();
					if (ago < 60)
						ImGui::Text("Last scan: just now");
					else if (ago < 3600)
						ImGui::Text("Last scan: %d min ago",
							(int)(ago / 60));
					else
						ImGui::Text("Last scan: %d hours ago",
							(int)(ago / 3600));
				}

				ImGui::Spacing();

				if (lib->IsScanning()) {
					ImGui::BeginDisabled();
					ATTouchButton("Scanning...",
						ImVec2(-1, dp(44.0f)));
					ImGui::EndDisabled();
				} else {
					if (ATTouchButton("Rescan Now",
						ImVec2(-1, dp(44.0f)),
						ATTouchButtonStyle::Accent, ICON_MD_REFRESH))
					{
						lib->StartScan();
						GameBrowser_Invalidate();
					}
				}

				ImGui::Spacing();
				{
					bool canSet = mobileState.gameLoaded
						&& GameBrowser_HasCurrentGame();
					if (!canSet)
						ImGui::BeginDisabled();
					if (ATTouchButton("Save Screenshot as Game Art",
						ImVec2(-1, dp(44.0f)),
						ATTouchButtonStyle::Neutral, ICON_MD_PHOTO_CAMERA))
					{
						VDStringA err = GameBrowser_SetCurrentFrameAsArt();
						if (!err.empty())
							ShowInfoModal("Save Game Art Failed",
								err.c_str());
						else
							ATTouchPushFeedback("Game Art Saved",
								"The current screenshot is now the "
								"cover art for this game.",
								ATTouchToastSeverity::Success);
					}
					if (!canSet)
						ImGui::EndDisabled();
				}

				ImGui::Spacing();
				if (ATTouchButton("Clear Play History",
					ImVec2(-1, dp(44.0f)),
					ATTouchButtonStyle::Neutral, ICON_MD_DELETE_SWEEP))
				{
					lib->ClearHistory();
					GameBrowser_Invalidate();
				}

				ImGui::Spacing();
				// Destructive action — danger variant so it clearly
				// reads as different from the other neutral buttons
				// on the page.
				if (ATTouchButton("Clear Entire Library",
					ImVec2(-1, dp(44.0f)),
					ATTouchButtonStyle::Danger, ICON_MD_DELETE_FOREVER))
				{
					ShowConfirmDialog(
						"Clear Library",
						"Remove all game sources and cached data?  "
						"This does not delete your game files.",
						[&mobileState]() {
							ATGameLibrary *lib = GetGameLibrary();
							if (!lib) return;
							lib->SetSources({});
							lib->GetEntries().clear();
							lib->SaveSettingsToRegistry();
							lib->SaveCache();
							// Scrub the rotated backup and any stale
							// crash-recovery tempfile.  Without this the
							// previous cache (with the full library) stays
							// on disk as <cache>.bak and could be recovered
							// by a future LoadCache fallback, resurrecting
							// the library the user just chose to clear.
							VDStringA cacheDir = ATGetConfigDir();
							if (!cacheDir.empty() && cacheDir.back() != '/')
								cacheDir += '/';
							VDStringA bakPath = cacheDir + "gamelibrary.json.bak";
							VDStringA tmpPath = cacheDir + "gamelibrary.json.tmp";
							SDL_RemovePath(bakPath.c_str());
							SDL_RemovePath(tmpPath.c_str());
							extern void GameBrowser_Invalidate();
							GameBrowser_Invalidate();
							extern void ATRegistryFlushToDisk();
							ATRegistryFlushToDisk();
						});
				}
			}
		}

#ifdef ALTIRRA_NETPLAY_ENABLED
		// --- Sub-page: Online Play (shortcut from the hub, plus a card
		// in the Home grid).  Renders the same option body used by the
		// old netplay Preferences sheet so both entry points stay in
		// sync.  SaveToRegistry() fires on every back path: pressing
		// Back bubbles up through the handler at the top of this
		// function, which resolves to either HamburgerMenu or the
		// Online Play hub depending on s_settingsReturnToNetplayHub.
		// We persist on every frame that the page is open rather than
		// only on exit so that gamepad users who background the app
		// from this page don't lose their edit.
		if (s_settingsPage == ATMobileSettingsPage::OnlinePlay) {
			ATNetplayUI::RenderOnlinePlayPrefsBody();
			ATNetplayUI::SaveToRegistry();
		}
#endif

		// --- Sub-page: Advanced ---
		// Mirrors Configure System > Settings in the desktop UI:
		//   - "Reset all settings" (soft, deferred to next launch —
		//     ATSettingsScheduleReset; settings only, library / saves
		//     / custom art / firmware survive)
		//   - "Reset Altirra (delete all data)" (destructive,
		//     immediate — ATWipeAndExit wipes the whole config dir
		//     and exits).  Primary audience is Android, where the
		//     user cannot reach app-private storage with a file
		//     manager.
		//
		// The Windows "switch portable/registry" toggle is omitted
		// here because mobile always stores settings in INI form in
		// the app's private directory — there's nothing to migrate.
		if (s_settingsPage == ATMobileSettingsPage::Advanced) {
			ATTouchSection("Diagnostics");
			ATTouchMutedText(
				"Viewer for ATLogChannel output (netplay, disk, "
				"audio, cassette, video, ...).  The only path to "
				"read this stream on Android, where stderr is "
				"unreachable.");
			ImGui::Dummy(ImVec2(0, dp(8.0f)));
			if (ATTouchButton("Debug Log", ImVec2(-1, dp(48.0f)),
					ATTouchButtonStyle::Neutral, ICON_MD_BUG_REPORT)) {
				uiState.showDebugLog = true;
			}

			ImGui::Dummy(ImVec2(0, dp(20.0f)));
			ATTouchSection("Settings");

			const bool resetPending = ATSettingsIsResetPending();
			if (resetPending) {
				ImGui::TextColored(ATMobileCol(ATMobileGetPalette().warning),
					"Settings reset scheduled for next launch.");
				ImGui::Dummy(ImVec2(0, dp(8.0f)));
			}

			ImGui::BeginDisabled(resetPending);
			if (ATTouchButton("Reset all settings",
				ImVec2(-1, dp(48.0f)),
				ATTouchButtonStyle::Neutral, ICON_MD_RESTORE))
			{
				ShowConfirmDialog("Reset all settings?",
					"This resets all program settings to first-time "
					"defaults on the next launch.\n\n"
					"Your game library, save states, custom box art, "
					"and installed firmware ROMs are not affected.",
					[]() { ATSettingsScheduleReset(); });
			}
			ImGui::EndDisabled();
			ImGui::Dummy(ImVec2(0, dp(8.0f)));
			ATTouchMutedText(
				"Soft reset.  Library, save states, custom art, and "
				"firmware survive.  Takes effect on next launch.");

			ImGui::Dummy(ImVec2(0, dp(20.0f)));
			ATTouchSection("Reset Altirra (delete all data)");

			ATTouchMutedText(
				"Deletes every file Altirra has saved on this "
				"device: all settings and key bindings, quick save "
				"state, game library and thumbnails, custom box "
				"art, lobby cache and netplay downloads, crash "
				"logs.  Altirra will close immediately and the "
				"next launch starts the first-time setup again.  "
				"This cannot be undone.");
			ImGui::Dummy(ImVec2(0, dp(12.0f)));

			if (ATTouchButton("Reset Altirra (delete all data)",
				ImVec2(-1, dp(56.0f)),
				ATTouchButtonStyle::Danger, ICON_MD_DELETE_FOREVER))
			{
				ShowConfirmDialog("Reset Altirra?",
					"This deletes every file Altirra has saved on "
					"this device and exits immediately.  Reopening "
					"the app starts the first-time setup again.  "
					"This cannot be undone.",
					[]() { ATWipeAndExit(); });
			}

#ifdef __ANDROID__
			ImGui::Dummy(ImVec2(0, dp(16.0f)));
			ATTouchMutedText(
				"Android: this wipes LOCAL data only.  Your cloud "
				"snapshot in Google Drive Auto Backup is unaffected "
				"and may be restored on next launch.  For a fully "
				"clean slate, clear the cloud copy from Settings > "
				"System > Backup > Manage backup > Altirra.");
#endif
		}

		// Bottom padding so the last row isn't flush against the nav bar
		ImGui::Dummy(ImVec2(0, dp(32.0f)));

		ATTouchEndDragScroll();
		ImGui::EndChild();
	ImGui::PopID();
	}
	ImGui::End();
}
