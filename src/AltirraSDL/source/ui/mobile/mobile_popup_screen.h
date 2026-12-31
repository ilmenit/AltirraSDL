// Full-screen Gaming Mode versions of dialogs that Desktop Mode draws as
// ordinary windows. They are modal popups, so the screen below ignores Back.
#pragma once

#include <imgui.h>
#include <imgui_internal.h>
#include "mobile_internal.h"
#include "touch_widgets.h"
#include "ui_main.h"
#include "ui_main_internal.h"
#include "ui_mobile.h"

extern ATUIState g_uiState;
extern ATMobileUIState g_mobileState;

// Call every frame, also when `open` is false. Returns true when the caller
// must draw the contents and call ImGui::EndPopup().
//
// To close, the caller only clears its flag. The popup goes away on the next
// frame, so the key that closed it cannot also act on the screen below.
inline bool BeginMobilePopupScreen(const char *id, const char *title, bool open) {
	const bool showing = ImGui::IsPopupOpen(id);
	// These draw as ordinary windows, which a modal popup would block.
	if (ATMobileUI_HasDialog() || g_uiState.showHelpContents || ATUIHelpHasPendingTopic())
		open = false;
	if (!open) {
		if (showing)
			ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->BeginPopupStack.Size, true);
		return false;
	}
	if (!showing) {
		// Wait for a file picker or confirmation. Opening would close it.
		if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
			return false;
		ImGui::OpenPopup(id);
	}
	return BeginMobileDialogScreen(g_mobileState, id, title, true);
}

// For a frame that draws only one screen and skips the dialogs above. A modal
// popup left open there would block that screen. The dialog returns afterwards.
inline void SuspendMobilePopupScreens() {
	if (ImGui::GetCurrentContext()->OpenPopupStack.Size > 0)
		ImGui::ClosePopupToLevel(0, true);
}

// Call before the widgets: Escape and B first leave a text field.
inline bool MobilePopupScreenBack() {
	return !ImGui::IsWindowAppearing() && !ImGui::IsAnyItemActive()
		&& MobileDialogBackPressed();
}

// Scrolling body above `footerRows` full-width buttons.
inline void BeginMobilePopupBody(int footerRows) {
	const float row = dp(48.0f) + ImGui::GetStyle().ItemSpacing.y;
	ImGui::BeginChild("##body", ImVec2(0, -row * footerRows),
		ImGuiChildFlags_NavFlattened);
	ATTouchDragScroll();
}

inline void EndMobilePopupBody() {
	ATTouchEndDragScroll();
	ImGui::EndChild();
}

// Two buttons side by side, so logs keep most of a low landscape screen.
inline ImVec2 MobilePopupHalfButton() {
	return ImVec2((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f,
		dp(48.0f));
}

// Read-only log. It scrolls by dragging, or with the right stick and Page
// Up/Down, and follows new lines while at the end. `select` switches to a text
// field in which part of the text can be selected and copied.
inline void MobileTextView(const char *text, size_t length, bool select,
	int footerRows)
{
	const float row = dp(48.0f) + ImGui::GetStyle().ItemSpacing.y;
	const ImVec2 size(-1, -row * footerRows);
	if (select) {
		ImGui::InputTextMultiline("##text", const_cast<char *>(text), length + 1,
			size, ImGuiInputTextFlags_ReadOnly);
		return;
	}
	if (ImGui::BeginChild("##log", size, ImGuiChildFlags_Borders)) {
		ATTouchDragScroll();
		const bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(text, text + length);
		ImGui::PopTextWrapPos();

		const ImGuiIO &io = ImGui::GetIO();
		const float page = ImGui::GetWindowHeight();
		const float stick = ImGui::GetKeyData(ImGuiKey_GamepadRStickDown)->AnalogValue
			- ImGui::GetKeyData(ImGuiKey_GamepadRStickUp)->AnalogValue;
		float scroll = stick * page * 2.0f * io.DeltaTime;
		if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) scroll += page * 0.9f;
		if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) scroll -= page * 0.9f;
		if (ImGui::IsWindowAppearing()
			|| (atEnd && scroll >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)))
			ImGui::SetScrollHereY(1.0f);
		else if (scroll != 0)
			ImGui::SetScrollY(ImGui::GetScrollY() + scroll);
		ATTouchEndDragScroll();
	}
	ImGui::EndChild();
}
