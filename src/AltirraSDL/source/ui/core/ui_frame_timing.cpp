// SDL extension shared by first-time setup, Configure System and Gaming Mode.
#include <stdafx.h>
#include "ui_main.h"
#include "app/frame_timing.h"
#include "app/run_ahead.h"
#include "display_backend.h"
#include "touch_widgets.h"
#include "simulator.h"
#include "gtia.h"
#include "settings.h"
#include "netplay/netplay_glue.h"
#include "netplay/netplay_input.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "netplay/netplay_profile.h"
#endif

extern ATSimulator g_sim;
extern void ATRegistryFlushToDisk();

bool ATTimingOnline() {
#ifdef ALTIRRA_NETPLAY_ENABLED
	// Profile and controller ownership can outlive the peer during teardown.
	return ATNetplayGlue::IsSessionEngaged() || ATNetplayInput::IsActive()
		|| ATNetplayProfile::IsActive();
#else
	return false;
#endif
}

namespace {
void SaveTiming() {
	g_runAheadBudget.Reset();
	try {
		ATSaveSettings(kATSettingsCategory_View);
		ATRegistryFlushToDisk();
	} catch (...) {
		// Profile save on suspend or exit will retry.
	}
}

void Note(bool touch, const char *text) {
	if (touch)
		ATTouchMutedText(text);
	else
		ImGui::TextWrapped("%s", text);
}

constexpr int kResponsiveDelay =
#ifdef __EMSCRIPTEN__
	0;
#else
	4;
#endif

constexpr const char *labels[] = {"Standard", "Responsive", "Efficient"};

int Preset(const ATUIState& state) {
	if (state.framesInFlight == 1) {
		if (!state.runAheadFrames && !state.frameDelayMs) {
			if (!state.presentationSkip) return 0;
			if (state.presentationSkip == 1) return 2;
		}
		if (!state.presentationSkip && state.runAheadFrames == 1
			&& state.frameDelayMs == kResponsiveDelay)
			return 1;
	}
	return -1;
}
}

const char *ATTimingPresetLabel(const ATUIState& state) {
	const int preset = Preset(state);
	return preset < 0 ? "Custom" : labels[preset];
}

void ATUIRenderTimingPreset(ATUIState& state, bool touch) {
	if (ATTimingOnline()) {
		Note(touch, "Local timing controls are suspended during online play.");
		return;
	}

	int preset = Preset(state);
	bool changed = false;
	bool narrow = false;
	if (touch) {
		static const char *const compact[] = {"Normal", "Fast", "Eco"};
		narrow = ImGui::GetContentRegionAvail().x
			< (ImGui::CalcTextSize("Responsive").x + ImGui::GetFontSize()) * 3;
		changed = ATTouchSegmented("Timing preset", &preset, narrow ? compact : labels, 3);
	} else {
		ImGui::TextUnformatted("Timing preset");
		for (int i = 0; i < 3; ++i) {
			const auto& style = ImGui::GetStyle();
			const float width = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x
				+ ImGui::CalcTextSize(labels[i]).x;
			if (i && ImGui::GetItemRectMax().x + style.ItemSpacing.x + width
				<= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
				ImGui::SameLine();
			if (ImGui::RadioButton(labels[i], &preset, i))
				changed = true;
		}
	}
	if (changed) {
		state.runAheadFrames = preset == 1 ? 1 : 0;
		state.frameDelayMs = preset == 1 ? kResponsiveDelay : 0;
		state.presentationSkip = preset == 2 ? 1 : 0;
		state.framesInFlight = 1;
		SaveTiming();
	}

	switch (preset) {
		case 0:
			Note(touch, narrow ? "Fast reduces input lag. Eco helps slower devices."
				: "Full frame rate. Choose Responsive for lower input lag or Efficient for slower devices.");
			break;
		case 1:
#ifdef __EMSCRIPTEN__
			Note(touch, "Predict one frame in compatible games. Prediction adapts to available CPU time.");
#else
			Note(touch, "Predict one frame in compatible games and sample input up to 4 ms later with VSync.");
#endif
			break;
		case 2:
			Note(touch, "Skip display updates only when falling behind. Audio and emulation continue.");
			break;
		default:
			Note(touch, "Custom timing. Choose a preset to replace your adjustments.");
			break;
	}
}

void ATUIRenderFrameTiming(ATUIState& state, bool touch) {
	if (touch)
		ATTouchSection("Latency and performance");
	else
		ImGui::SeparatorText("Latency and performance");
	ATUIRenderTimingPreset(state, touch);
	if (ATTimingOnline())
		return;

	static const char *const depths[] = {"Off", "1 frame", "2 frames", "3 frames"};
	static const char *const shortDepths[] = {"Off", "1", "2", "3"};
	static const char *const skips[] = {"Off", "Automatic", "Half rate", "One-third rate"};
	static const char *const shortSkips[] = {"Off", "Auto", "1/2", "1/3"};
	bool changed = false;
	if (touch ? ATTouchSegmented("Run-ahead limit (frames)", &state.runAheadFrames, shortDepths, 4)
		: ImGui::Combo("Run-ahead limit", &state.runAheadFrames, depths, 4)) {
		if (state.runAheadFrames)
			state.presentationSkip = 0;
		changed = true;
	}

	if (state.runAheadFrames) {
		Note(touch, "Start at one. Reduce the limit if motion jumps. Prediction backs off automatically under load.");
		const auto& budget = g_runAheadBudget;
		if (budget.Limit() == state.runAheadFrames) {
			char status[180];
			if (!budget.Depth())
				Note(touch, "Prediction paused to maintain speed. It will retry automatically.");
			else if (*ATSDLRunAheadStatus()) {
				snprintf(status, sizeof status, "Run-ahead unavailable. %s", ATSDLRunAheadStatus());
				Note(touch, status);
			} else if (budget.WorkNS()) {
				snprintf(status, sizeof status,
					"Last game used %d of %d frames. Work %.1f / %.1f ms, including %.1f ms for prediction.",
					budget.Depth(), budget.Limit(), budget.WorkNS() / 1e6,
					budget.PeriodNS() / 1e6, budget.PreviewNS() / 1e6);
				Note(touch, status);
			}
		} else {
			Note(touch, "Play a game to check compatibility and timing.");
		}
	}

	if (touch ? ATTouchSegmented("Frame skipping", &state.presentationSkip, shortSkips, 4)
		: ImGui::Combo("Frame skipping", &state.presentationSkip, skips, 4)) {
		if (state.presentationSkip)
			state.runAheadFrames = 0;
		changed = true;
	}
	if (state.presentationSkip)
		Note(touch, "Selecting run-ahead turns off frame skipping and vice versa.");
#ifndef __EMSCRIPTEN__
	bool vsync = g_sim.GetGTIA().IsVsyncEnabled();
	if (touch ? ATTouchToggle("Vertical Sync", &vsync) : ImGui::Checkbox("Vertical Sync", &vsync)) {
		g_sim.GetGTIA().SetVsyncEnabled(vsync);
		changed = true;
	}
	if (vsync && !state.presentationSkip) {
		changed |= touch ? ATTouchSlider("Max frame delay", &state.frameDelayMs, 0, 15, "%d ms")
			: ImGui::SliderInt("Max frame delay", &state.frameDelayMs, 0, 15,
				"%d ms", ImGuiSliderFlags_AlwaysClamp);
		if (touch)
			ATTouchMutedText("Sample input later when VSync has time to spare. Zero disables delay.");
		else
			ImGui::SetItemTooltip("Uses spare time at matching refresh rates. Zero disables delay.");
	}

	auto *backend = ATUIGetDisplayBackend();
	if (backend && backend->GetFramesInFlight()) {
		changed |= touch ? ATTouchSlider("GPU frames in flight", &state.framesInFlight, 1, 3, "%d")
			: ImGui::SliderInt("GPU frames in flight", &state.framesInFlight,
				1, 3, "%d", ImGuiSliderFlags_AlwaysClamp);
		if (touch)
			ATTouchMutedText("One minimizes latency. More may improve throughput.");
		else
			ImGui::SetItemTooltip("One minimizes latency. More may improve throughput.");
		if (backend->GetFramesInFlight() != state.framesInFlight) {
			char status[80];
			snprintf(status, sizeof status, "Active GPU limit: %d", backend->GetFramesInFlight());
			Note(touch, status);
		}
	}
#endif
	if (changed)
		SaveTiming();
}
