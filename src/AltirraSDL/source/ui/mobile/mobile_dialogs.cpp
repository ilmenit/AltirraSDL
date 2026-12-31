//	AltirraSDL - Gaming Mode dialog screens
//	Split out of ui_mobile.cpp to keep it under 20KB.  The Show*
//	helpers and state still live in ui_mobile.cpp; this file owns the
//	per-frame rendering.

#include <stdafx.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL.h>

#include "ui_mobile.h"
#include "mobile_internal.h"
#include "touch_widgets.h"
#include "ui_confirm_dialog.h"
#include "ui_mode.h"
#include <algorithm>
#include <utility>

namespace {

int s_dialogFrame = -1;

void CloseMobileConfirmation() {
	s_confirmActive = false;
	s_confirmAction = nullptr;
	s_confirmAlternateAction = nullptr;
}

} // namespace

bool BeginMobileDialogScreen(const ATMobileUIState &state, const char *id,
	const char *title, bool popup) {
	const auto *viewport = ImGui::GetMainViewport();
	const auto &insets = state.layout.insets;
	const ImVec2 origin(viewport->Pos.x + insets.left, viewport->Pos.y + insets.top);
	const ImVec2 size(
		std::max(1.0f, viewport->Size.x - insets.left - insets.right),
		std::max(1.0f, viewport->Size.y - insets.top - insets.bottom));
	const auto &palette = ATMobileGetPalette();
	ImGui::SetNextWindowPos(origin);
	ImGui::SetNextWindowSize(size);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ATMobileCol(palette.windowBg));
	ImGui::PushStyleColor(ImGuiCol_PopupBg, ATMobileCol(palette.windowBg));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
		ImVec2(std::max(dp(12.0f), (size.x - dp(480.0f)) * 0.5f), dp(12.0f)));
	const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoSavedSettings;
	const bool visible = popup ? ImGui::BeginPopupModal(id, nullptr, flags)
		: ImGui::Begin(id, nullptr, flags);
	ImGui::PopStyleVar(5);
	ImGui::PopStyleColor(2);
	if (visible) {
		// Taking focus would close a popup that this screen opened.
		if ((popup || !ImGui::GetTopMostPopupModal())
			&& !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
			ImGui::SetWindowFocus();
		s_dialogFrame = ImGui::GetFrameCount();
		if (title) {
			ImGui::PushStyleColor(ImGuiCol_Text, ATMobileCol(palette.textTitle));
			ImGui::TextWrapped("%s", title);
			ImGui::PopStyleColor();
			ImGui::Separator();
		}
	}
	return visible;
}

void ATMobileUI_RenderStartupStatus(const ATMobileUIState &state, const char *text) {
	if (BeginMobileDialogScreen(state, "##MobileStartupStatus", nullptr)) {
		const ImVec2 window = ImGui::GetWindowSize();
		const ImVec2 textSize = ImGui::CalcTextSize(text);
		ImGui::SetCursorPos(ImVec2(std::max(0.0f, (window.x - textSize.x) * .5f),
			std::max(0.0f, (window.y - textSize.y) * .5f)));
		ImGui::TextUnformatted(text);
	}
	ImGui::End();
}

bool MobileDialogRenderedThisFrame() {
	return s_dialogFrame == ImGui::GetFrameCount();
}

bool ATMobileUI_DialogScreenOwnsInput() {
	return ATUIIsGamingMode() && s_dialogFrame >= 0
		&& s_dialogFrame + 1 >= ImGui::GetFrameCount();
}

bool MobileDialogBackPressed() {
	return ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)
		|| (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape, false)
			|| ImGui::IsKeyPressed(ImGuiKey_Backspace, false)));
}

MobileDialogChoice RenderMobileDialogChoices(const ATUIConfirmOptions &options,
	bool allowBack) {
	const float buttonH = dp(48.0f);
	const bool appearing = ImGui::IsWindowAppearing();
	if (appearing && (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad))
		ImGui::SetNavCursorVisible(true);
	const bool canCancel = options.cancelLabel != nullptr;
	auto choice = MobileDialogChoice::None;
	if (ImGui::BeginChild("##message", ImVec2(0, -buttonH - ImGui::GetStyle().ItemSpacing.y),
		ImGuiChildFlags_NavFlattened)) {
		ATTouchDragScroll();
		ImGui::TextWrapped("%s", options.message);
		if (canCancel) {
			ImGui::Spacing();
			if (appearing && !options.destructive)
				ImGui::SetKeyboardFocusHere();
			if (ATTouchButton(options.confirmLabel, ImVec2(-1, buttonH),
				options.destructive ? ATTouchButtonStyle::Danger : ATTouchButtonStyle::Accent))
				choice = MobileDialogChoice::Confirm;
			if (options.alternateLabel
				&& ATTouchButton(options.alternateLabel, ImVec2(-1, buttonH)))
				choice = MobileDialogChoice::Alternate;
		}
		ATTouchEndDragScroll();
	}
	ImGui::EndChild();
	if (appearing && (!canCancel || options.destructive))
		ImGui::SetKeyboardFocusHere();
	if (ATTouchButton(canCancel ? options.cancelLabel : options.confirmLabel,
		ImVec2(-1, buttonH), canCancel ? ATTouchButtonStyle::Neutral : ATTouchButtonStyle::Accent)
		|| (allowBack && MobileDialogBackPressed()))
		choice = canCancel ? MobileDialogChoice::Cancel : MobileDialogChoice::Confirm;
	return choice;
}

void RenderMobileModalSheet(const ATMobileUIState &mobileState) {
	const bool confirm = s_confirmActive;
	if (!confirm && !s_infoModalOpen)
		return;

	const int openedFrame = confirm ? s_confirmOpenedFrame : s_infoModalOpenedFrame;
	ATUIConfirmOptions options;
	options.title = confirm ? s_confirmTitle.c_str() : s_infoModalTitle.c_str();
	options.message = confirm ? s_confirmBody.c_str() : s_infoModalBody.c_str();
	options.confirmLabel = confirm ? s_confirmActionLabel : "OK";
	options.cancelLabel = confirm ? "Cancel" : nullptr;
	options.alternateLabel = confirm ? s_confirmAlternateLabel : nullptr;
	options.destructive = confirm;
	auto choice = MobileDialogChoice::None;
	if (BeginMobileDialogScreen(mobileState, confirm ? "##MobileConfirm" : "##MobileInfo",
		options.title))
		choice = RenderMobileDialogChoices(options, openedFrame != ImGui::GetFrameCount());
	ImGui::End();

	if (choice == MobileDialogChoice::None)
		return;
	if (!confirm) {
		s_infoModalOpen = false;
		return;
	}
	std::function<void()> action;
	if (choice == MobileDialogChoice::Confirm)
		action = std::move(s_confirmAction);
	else if (choice == MobileDialogChoice::Alternate)
		action = std::move(s_confirmAlternateAction);
	CloseMobileConfirmation();
	if (action)
		action();
}
