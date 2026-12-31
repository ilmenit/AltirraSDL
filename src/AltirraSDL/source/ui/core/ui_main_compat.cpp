//	AltirraSDL - Compatibility Warning (split from ui_main.cpp Phase 3g)

#include <stdafx.h>
#include <SDL3/SDL.h>
#include <imgui.h>
#include <algorithm>
#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include "ui_main.h"
#include "ui_main_internal.h"
#include "simulator.h"
#include "uitypes.h"
#include "compatengine.h"
#include "compatdb.h"
#include "uicompat.h"
#include "logging.h"
#include "ui_mode.h"
#include "ui_mobile.h"
#include "ui/mobile/mobile_internal.h"
#include "../../input/touch_widgets.h"

extern ATSimulator g_sim;

// =========================================================================
// Compatibility Warning — SDL3 replacement for Windows IDD_COMPATIBILITY
// =========================================================================

// Pending compat check flag — set after boot, consumed by render loop.
// Declared in ui_main_internal.h so the deferred-action queue in
// ui_main.cpp can push this flag.
bool g_compatCheckPending = false;

// Compat warning dialog state.  Type promoted out of an anonymous
// struct in the original ui_main.cpp so it can be extern'd via the
// internal header (Phase 3g).
ATUICompatWarningState g_compatWarningState;

// SDL3 implementation of ATUICompatGetKnownTagDisplayName
// (Windows version is in uicompat.cpp which is excluded from SDL3 build)
const wchar_t *ATUICompatGetKnownTagDisplayName(ATCompatKnownTag knownTag) {
	static constexpr const wchar_t *kKnownTagNames[] = {
		L"Requires BASIC",
		L"Requires Atari BASIC revision A",
		L"Requires Atari BASIC revision B",
		L"Requires Atari BASIC revision C",
		L"Requires BASIC disabled",
		L"Requires OS-A",
		L"Requires OS-B",
		L"Requires XL/XE OS",
		L"Requires accurate disk timing",
		L"Requires no additional CIO devices",
		L"Requires no expanded memory",
		L"Requires CTIA",
		L"Incompatible with Ultimate1MB",
		L"Requires 6502 undocumented opcodes",
		L"Incompatible with 65C816 24-bit addressing",
		L"Requires writable disk",
		L"Incompatible with floating data bus",
		L"Cart: Use 5200 8K mapper",
		L"Cart: Use 5200 two-chip 16K mapper",
		L"Cart: Use 5200 one-chip 16K mapper",
		L"Cart: Use 5200 32K mapper",
		L"Cart: Use OSS 034M mapper",
		L"Cart: Use OSS 043M mapper",
		L"Cart: Use OSS M091 mapper",
		L"Requires 60Hz (NTSC ANTIC)",
		L"Requires 50Hz (PAL ANTIC)",
		L"Program has a known serious bug",
		L"Bad dump",
	};

	const size_t index = (size_t)knownTag - 1;
	if (index < sizeof(kKnownTagNames) / sizeof(kKnownTagNames[0]))
		return kKnownTagNames[index];

	return L"<Unknown tag>";
}

// SDL3 linker symbol for ATUIShowDialogCompatWarning.
// In the SDL3 build, compat checking is done directly in ATUIPollDeferredActions
// rather than through this function, but we provide it as a symbol since
// uicompat.h declares it and compatengine.cpp may reference it.
ATUICompatAction ATUIShowDialogCompatWarning(VDGUIHandle, const ATCompatDBTitle *title,
	const ATCompatFoundIssue *issues, size_t numIssues)
{
	g_compatWarningState.pTitle = title;
	g_compatWarningState.issues.assign(issues, issues + numIssues);
	g_compatWarningState.ignoreThistitle = ATCompatIsTitleMuted(title);
	g_compatWarningState.ignoreAll = ATCompatIsAllMuted();
	g_compatCheckPending = true;
	return kATUICompatAction_Ignore;
}

void ATUICheckCompatibility(ATSimulator &, ATUIState &state) {
	// Compat check already happened in ATUIPollDeferredActions.
	// This just picks up the pending flag and shows the dialog.
	state.showCompatWarning = true;
}

static void ApplyCompatMuteSettings() {
	auto &s = g_compatWarningState;
	if (s.ignoreAll)
		ATCompatSetAllMuted(true);
	else if (s.ignoreThistitle)
		ATCompatSetTitleMuted(s.pTitle, true);
}

static bool CanAdjustCompatIssues() {
	const auto &issues = g_compatWarningState.issues;
	return std::any_of(issues.begin(), issues.end(),
		[](const ATCompatFoundIssue& issue) {
			return ATCompatIsKnownTagFixableByConfig(issue.mKnownTag);
		});
}

static void RenderCompatIssues(bool canAdjust) {
	auto &s = g_compatWarningState;
	if (s.pTitle) {
		ImGui::TextWrapped(canAdjust
			? "The title \"%s\" being booted has compatibility issues with current settings:"
			: "The title \"%s\" being booted has compatibility issues:",
			s.pTitle->mName.c_str());
	}

	ImGui::Spacing();
	for (const auto& issue : s.issues) {
		const auto description = VDTextWToU8(issue.mExtendedDescription.empty()
			? VDStringSpanW(ATUICompatGetKnownTagDisplayName(issue.mKnownTag))
			: VDStringSpanW(issue.mExtendedDescription));
		ImGui::Bullet();
		ImGui::TextWrapped("%s", description.c_str());
	}

	if (canAdjust) {
		ImGui::Spacing();
		ImGui::TextWrapped("Do you want to automatically adjust emulation settings "
			"for better compatibility?");
	}
}

static void AdjustCompatAndReboot(ATSimulator &sim) {
	auto &s = g_compatWarningState;
	ATCompatAdjust(nullptr, s.issues.data(), s.issues.size());
	sim.ColdReset();
	sim.Resume();
}

extern ATMobileUIState g_mobileState;

// AltirraSDL extension: full-screen Gaming Mode version with the same choices.
// Back boots anyway, like closing the desktop window.
static void RenderCompatWarningGaming(ATSimulator &sim, ATUIState &state) {
	enum class Choice { None, Adjust, Pause, Boot } choice = Choice::None;
	auto &s = g_compatWarningState;

	if (BeginMobileDialogScreen(g_mobileState, "##MobileCompatWarning",
		"Compatibility Warning"))
	{
		const bool appearing = ImGui::IsWindowAppearing();
		if (appearing && (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad))
			ImGui::SetNavCursorVisible(true);
		if (ImGui::BeginChild("##message", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) {
			ATTouchDragScroll();
			const bool canAdjust = CanAdjustCompatIssues();
			RenderCompatIssues(canAdjust);
			ImGui::Spacing();

			const ImVec2 size(-1, ATTouchDp(48.0f));
			if (appearing)
				ImGui::SetKeyboardFocusHere();
			if (canAdjust && ATTouchButton("Auto-adjust settings and reboot", size,
				ATTouchButtonStyle::Accent))
				choice = Choice::Adjust;
			if (ATTouchButton("Boot anyway", size, canAdjust
				? ATTouchButtonStyle::Neutral : ATTouchButtonStyle::Accent))
				choice = Choice::Boot;
			if (ATTouchButton("Pause emulation to adjust manually", size))
				choice = Choice::Pause;

			ImGui::Spacing();
			ATTouchToggle("Turn off checks for this title", &s.ignoreThistitle);
			ATTouchToggle("Turn off all compatibility warnings", &s.ignoreAll);
			ATTouchEndDragScroll();
		}
		ImGui::EndChild();
		if (choice == Choice::None && !appearing && MobileDialogBackPressed())
			choice = Choice::Boot;
	}
	ImGui::End();

	if (choice == Choice::None)
		return;
	ApplyCompatMuteSettings();
	if (choice == Choice::Adjust)
		AdjustCompatAndReboot(sim);
	else if (choice == Choice::Boot)
		sim.Resume();
	state.showCompatWarning = false;
}

void ATUIRenderCompatWarning(ATSimulator &sim, ATUIState &state) {
	if (!state.showCompatWarning)
		return;

	if (ATUIIsGamingMode()) {
		RenderCompatWarningGaming(sim, state);
		return;
	}

	ImGui::SetNextWindowSize(ImVec2(480, 320), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

	bool wasOpen = state.showCompatWarning;
	if (!ImGui::Begin("Compatibility Warning", &state.showCompatWarning,
			ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
		// Window collapsed — if user closed via X, resume emulation
		if (wasOpen && !state.showCompatWarning) {
			ApplyCompatMuteSettings();
			sim.Resume();
		}
		ImGui::End();
		return;
	}

	// Detect X-button or ESC close (showCompatWarning toggled to false by ImGui)
	if (!state.showCompatWarning || ATUICheckEscClose()) {
		state.showCompatWarning = false;
		ApplyCompatMuteSettings();
		sim.Resume();
		ImGui::End();
		return;
	}

	auto &s = g_compatWarningState;

	const bool canAdjust = CanAdjustCompatIssues();
	RenderCompatIssues(canAdjust);

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	if (canAdjust && ImGui::Button("Auto-adjust settings and reboot", ImVec2(-1, 0))) {
		ApplyCompatMuteSettings();
		AdjustCompatAndReboot(sim);
		state.showCompatWarning = false;
	}

	if (ImGui::Button("Pause emulation to adjust manually", ImVec2(-1, 0))) {
		ApplyCompatMuteSettings();
		// Leave paused — user wants to manually adjust settings
		state.showCompatWarning = false;
	}

	if (ImGui::Button("Boot anyway", ImVec2(-1, 0))) {
		ApplyCompatMuteSettings();
		sim.Resume();
		state.showCompatWarning = false;
	}

	ImGui::Spacing();

	// Mute options
	ImGui::Checkbox("Turn off compatibility checks for this title", &s.ignoreThistitle);
	ImGui::Checkbox("Turn off all compatibility warnings", &s.ignoreAll);

	ImGui::End();
}

