#include <stdafx.h>

#include "nightly_update.h"
#include "nightly_install.h"
#include "android_platform.h"
#include "buildinfo.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <locale>
#include <sstream>
#include <string_view>
#include <utility>
#ifndef __EMSCRIPTEN__
#include <future>
#endif

#include <at/atcore/checksum.h>
#include <vd2/system/registry.h>
#include <vd2/system/text.h>

#include "media/http_client.h"
#include "netplay/netplay_glue.h"
#include "simulator.h"
#include "debugger.h"
#include "cassette.h"
#include "diskinterface.h"
#include "ui_main.h"
#include "ui_mode.h"
#include "ui_confirm_dialog.h"
#include "ui/mobile/ui_mobile.h"
#include "touch_widgets.h"
#include "altirra_icons.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

extern VDStringA ATGetConfigDir();
extern void ATRegistryFlushToDisk();
extern const VDStringW& ATGetLastBootMediaPathSDL3();
extern void ATUIRequestExitSDL3(bool forceNoConfirm);
extern bool ATPersistAllForSuspend();
extern ATMobileUIState g_mobileState;
#ifdef __EMSCRIPTEN__
extern "C" void ATWasmPersistSettings();
extern "C" bool ATWasmBrokerIsActive();
#endif

namespace fs = std::filesystem;

namespace {

constexpr char kRelease[] = "https://github.com/ilmenit/AltirraSDL/releases/tag/nightly";
constexpr char kDownload[] = "https://github.com/ilmenit/AltirraSDL/releases/download/nightly/";
constexpr char kPopup[] = "Nightly Updates";
constexpr uint32_t kStartupCheckTimeoutMs = 5000;
constexpr uint64_t kMaximumPackage = 256u * 1024 * 1024;
enum class Preference { Ask, Automatic, Never };
enum class State { Idle, Checking, Current, Available, Downloading, Ready, Installing, Error };

struct Manifest {
	std::string commit;
	int64_t epoch = 0;
	std::string version;
	uint64_t size = 0;
	std::string digest;
};

bool IsHex(const std::string& value, size_t length) {
	return value.size() == length && std::all_of(value.begin(), value.end(),
		[](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool ParseManifest(const std::string& text, Manifest& manifest) {
	std::istringstream input(text);
	input.imbue(std::locale::classic());
	std::string header;
	std::string extra;
	if (!std::getline(input, header) || header != "AltirraSDL-Nightly-1" ||
		!(input >> manifest.commit >> manifest.epoch >> manifest.version
			>> manifest.size >> manifest.digest) || (input >> extra))
		return false;

	return IsHex(manifest.commit, 40) && manifest.epoch > 0
		&& !manifest.version.empty() && manifest.version.size() <= 24
		&& manifest.version.find_first_not_of("0123456789.") == std::string::npos
#ifdef __EMSCRIPTEN__
		&& !manifest.size && manifest.digest == "-";
#else
		&& manifest.size && manifest.size <= kMaximumPackage && IsHex(manifest.digest, 64);
#endif
}

struct Result {
	std::string data;
	std::string error;
	fs::path file;
};

ATNightlyTarget g_target;
Preference g_preference = Preference::Ask;
State g_state = State::Idle;
Manifest g_manifest;
fs::path g_statusFile;
fs::path g_downloaded;
std::string g_error;
std::string g_skipped;
#ifndef __EMSCRIPTEN__
std::future<Result> g_job;
bool g_discardCheckResult = false;
#endif
std::atomic<bool> g_cancel;
std::atomic<uint64_t> g_received;
bool g_open = false;
bool g_requested = false;
bool g_show = false;
bool g_inline = false; // The settings page shows the result of this check.
bool g_interacted = false;
bool g_dispatched = false;
bool g_testMode = false;
bool g_testInstall = false;
bool g_later = false;
bool g_startup = false;
bool g_startupCheckFailed = false;
uint64_t g_startupCheckDeadline = 0;
std::string g_testManifest;
uint64_t g_testCheckReady = 0;
uint64_t g_testDownloadReady = 0;
int g_testCheckDelay = 0;

void SetPreference(Preference preference) {
	g_preference = preference;
	VDRegistryAppKey key("Nightly Updates", true);
	key.setInt("Preference", static_cast<int>(preference));
	ATRegistryFlushToDisk();
}

bool IsNewer(const Manifest& manifest) {
	return manifest.commit != ALTIRRA_BUILD_COMMIT_FULL
		&& manifest.epoch > ALTIRRA_BUILD_COMMIT_EPOCH;
}

// Skipping, or a startup check that finds a skipped version, ends in Current.
bool IsSkippedUpdate() {
	return g_state == State::Current && !g_skipped.empty()
		&& g_manifest.commit == g_skipped && IsNewer(g_manifest);
}

bool CanInstall() {
	if (g_testMode)
		return g_testInstall;
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
	return g_target.asset != nullptr;
#else
	return !g_target.installPath.empty();
#endif
}

void Fail(std::string error, bool show = true) {
	g_error = std::move(error);
	g_state = State::Error;
	if (show && !g_later && !g_inline) {
		g_requested = true;
		if (g_startup)
			g_show = true;
	}
}

#ifndef __EMSCRIPTEN__
Result FetchManifest(const char* asset, bool startup) {
	ATHttp::Request request;
	request.url = std::string(kDownload) + asset + ".update.txt";
	request.httpsOnly = true;
	request.userAgent = "AltirraSDL Nightly";
	request.cancel = &g_cancel;
	if (startup)
		request.timeoutMs = kStartupCheckTimeoutMs;
	request.maxBodyBytes = 1024;
	ATHttp::Response response;
	ATHttp::Get(request, response);
	Result result;
	if (response.status == 200 && response.error.empty())
		result.data.assign(response.body.begin(), response.body.end());
	else if (response.status == 404)
		result.error = "No Nightly update record is published for this platform yet.";
	else
		result.error = "Could not reach the Nightly update service.";
	return result;
}

void StartManifestRequest() {
	g_cancel = false;
	g_job = std::async(std::launch::async, FetchManifest, g_target.asset, g_startup);
}

Result Download(Manifest manifest, ATNightlyTarget target, fs::path dir) {
	Result result;
	std::error_code ec;
#ifdef __ANDROID__
	// A cancelled system installer may leave a verified APK behind.
	// Keep a single staging directory per candidate across app launches.
	auto stage = dir / (".altirrasdl-update-" + manifest.commit);
	fs::remove_all(stage, ec);
	if (ec) {
		result.error = "Could not replace the earlier Android download.";
		return result;
	}
#else
	auto stage = dir / (".altirrasdl-update-" + std::to_string(SDL_GetTicksNS()));
#endif
	if (!fs::create_directories(dir, ec) && ec) {
		result.error = "Could not create the update directory.";
		return result;
	}
	if (!fs::create_directory(stage, ec)) {
		result.error = "Could not write beside AltirraSDL. Install this update manually.";
		return result;
	}

	struct StagingGuard {
		fs::path path;
		bool keep = false;
		~StagingGuard() {
			std::error_code error;
			if (!keep) fs::remove_all(path, error);
		}
	} staging{stage};
#ifndef _WIN32
	fs::permissions(stage, fs::perms::owner_all, fs::perm_options::replace, ec);
	if (ec) {
		result.error = "Could not protect the update directory.";
		return result;
	}
#endif

	const auto file = stage / target.asset;
	std::ofstream output(file, std::ios::binary | std::ios::trunc);
	if (!output) {
		result.error = "Could not create the update file.";
		return result;
	}

	ATChecksumEngineSHA256 hash;
	ATHttp::Request request;
	request.url = std::string(kDownload) + target.asset;
	request.httpsOnly = true;
	request.userAgent = "AltirraSDL Nightly";
	request.cancel = &g_cancel;
	request.timeoutMs = 180000;
	request.maxBodyBytes = manifest.size;
	request.bytesReceived = &g_received;
	request.bodySink = [&](const void* data, size_t size) {
		output.write(static_cast<const char*>(data), size);
		hash.Process(data, size);
		return output.good();
	};
	ATHttp::Response response;
	ATHttp::Get(request, response);
	output.close();
	if (g_cancel.load()) {
		result.error = "Download cancelled.";
		return result;
	}
	if (!output || response.status != 200 || !response.error.empty()) {
		result.error = "Could not download the update. Check again for the latest Nightly.";
		return result;
	}

	const auto digest = hash.Finalize();
	std::string hex;
	for (const auto value : digest.mDigest) {
		const char* digits = "0123456789abcdef";
		hex += digits[value >> 4];
		hex += digits[value & 15];
	}
	if (fs::file_size(file, ec) != manifest.size || hex != manifest.digest) {
		result.error = "The release changed or the download did not match its checksum. Check again.";
		return result;
	}
	result.file = file;
	staging.keep = true;
	return result;
}
#else
EM_JS(void, BrowserCheck, (), {
	const url = new URL('nightly-update.txt', location.href);
	const controller = new AbortController();
	const timeout = setTimeout(() => controller.abort(), 15000);
	fetch(url, {cache:'no-store', credentials:'same-origin', signal: controller.signal})
		.then(r => {
			if (!r.ok) throw new Error('Update record unavailable');
			return r.text();
		})
		.then(text => Module.ccall("ATNightlyBrowserManifest", null, ["string"],
			[text.length <= 1024 ? text : ""]))
		.catch(() => Module.ccall("ATNightlyBrowserManifest", null, ["string"], [""]))
		.finally(() => clearTimeout(timeout));
});

EM_JS(int, BrowserCanAutoInstall, (const char* commit), {
	return new URL(location.href).searchParams.get("_nightly") !== UTF8ToString(commit);
});

EM_JS(void, BrowserInstall, (const char* commit), {
	if (typeof window.altirraReloadForUpdate !== 'function') {
		Module.ccall('ATNightlyBrowserInstallFailed', null, [], []);
		return;
	}
	window.altirraReloadForUpdate(UTF8ToString(commit)).catch(() =>
		Module.ccall('ATNightlyBrowserInstallFailed', null, [], []));
});
#endif

void FinishCheck(Result result) {
	g_startupCheckDeadline = 0;
	if (g_startup && !g_show)
		g_requested = false;
	if (result.error.empty() && !ParseManifest(result.data, g_manifest))
		result.error = "Could not read the Nightly update record.";
	if (!result.error.empty()) {
		g_startupCheckFailed = g_startup && ATUIIsGamingMode() && !g_later;
		Fail(std::move(result.error), g_show || g_startupCheckFailed);
		return;
	}
	if (!IsNewer(g_manifest) || (!g_show && g_manifest.commit == g_skipped)) {
		g_state = State::Current;
		return;
	}
	g_state = State::Available;
	if (g_later || g_inline)
		return;
	if (g_show || g_startup || g_preference == Preference::Ask)
		g_requested = true;
	else if (g_preference == Preference::Automatic && !CanInstall())
		g_requested = true;
}

void Check(bool show, bool inlineResult = false) {
	if (g_state == State::Checking || g_state == State::Downloading)
		return;
	g_show = show;
	g_inline = inlineResult;
	g_later = false;
	g_requested = show && !inlineResult;
	g_startupCheckFailed = false;
	if (g_startup && ATUIIsGamingMode())
		g_startupCheckDeadline = SDL_GetTicks() + kStartupCheckTimeoutMs;
	if (g_testMode) {
		if (g_testCheckDelay) {
			g_state = State::Checking;
			g_testCheckReady = SDL_GetTicks() + g_testCheckDelay;
		} else {
			FinishCheck(Result{g_testManifest});
		}
		return;
	}
	if (!g_target.asset) {
		Fail("No Nightly package is published for this platform.");
		return;
	}
	if (!IsHex(ALTIRRA_BUILD_COMMIT_FULL, 40) || !ALTIRRA_BUILD_COMMIT_EPOCH) {
		Fail("This build does not have a Git commit to compare with Nightly.", show);
		return;
	}
	g_state = State::Checking;
#ifdef __EMSCRIPTEN__
	BrowserCheck();
#else
	// A timed-out request can still be unwinding in the HTTP backend.
	// Start the retry only after draining it on a later frame.
	if (!g_job.valid())
		StartManifestRequest();
#endif
}

void BeginDownload() {
	if (g_testInstall) {
		g_cancel = false;
		g_state = State::Downloading;
		g_testDownloadReady = SDL_GetTicks() + 2000;
		return;
	}
#ifdef __EMSCRIPTEN__
	g_state = State::Ready;
#else
	g_cancel = false;
	g_received = 0;
	auto dir = g_target.installPath.empty() ? g_statusFile.parent_path()
		: g_target.installPath.parent_path();
	g_state = State::Downloading;
	g_job = std::async(std::launch::async, Download, g_manifest, g_target, std::move(dir));
#endif
}

void ClearDownloaded() {
	if (!g_downloaded.empty() && !g_dispatched) {
		std::error_code error;
		fs::remove_all(g_downloaded.parent_path(), error);
		g_downloaded.clear();
	}
}

bool SafeToRestart(ATSimulator& sim, const ATUIState& state) {
	if (ATNetplayGlue::IsSessionEngaged() || state.showExitConfirm
		|| ATUIIsMediaConfirmationActive() || ATUIIsConfirmDialogActive()
		|| ATUIDiskExplorerHasUnsavedChanges())
		return false;
	vdfastvector<ATStorageId> dirty;
	sim.GetDirtyStorage(dirty, ~(uint32)0);
	vdfastvector<ATDebuggerStorageId> debuggerDirty;
	if (auto* debugger = ATGetDebugger())
		debugger->GetDirtyStorage(debuggerDirty);
	return dirty.empty() && debuggerDirty.empty();
}

bool IsIdle(ATSimulator& sim, const ATUIState& state) {
#ifdef __EMSCRIPTEN__
	if (ATWasmBrokerIsActive() || !BrowserCanAutoInstall(g_manifest.commit.c_str()))
		return false;
#endif
	if (g_interacted || state.showSetupWizard || !SafeToRestart(sim, state)
		|| g_mobileState.gameLoaded || !ATGetLastBootMediaPathSDL3().empty()
		|| sim.GetCartridge(0) || sim.GetCartridge(1) || sim.GetCassette().IsLoaded())
		return false;
	for (int i = 0; i < 15; ++i) {
		if (sim.GetDiskInterface(i).IsDiskLoaded())
			return false;
	}
	return true;
}

void Install(ATSimulator& sim, ATUIState& state) {
	if (!SafeToRestart(sim, state))
		return;
	if (g_testInstall) {
		g_state = State::Installing;
		return;
	}
	std::error_code ec;
	fs::create_directories(g_statusFile.parent_path(), ec);
	if (ec) {
		g_error = "Could not create the update status directory.";
		g_show = true;
		g_requested = true;
		return;
	}
	if (!ATPersistAllForSuspend()
		|| (ATUIIsGamingMode() && !ATMobileUI_PrepareUpdateRecovery(sim, g_mobileState))) {
		g_error = "Could not save settings or the current game. The update was not applied.";
		g_show = true;
		g_requested = true;
		return;
	}
#ifdef __EMSCRIPTEN__
	g_state = State::Installing;
	BrowserInstall(g_manifest.commit.c_str());
#else
	const auto error = ATNightlyInstall(g_target, g_downloaded, g_statusFile,
		g_manifest.commit.c_str());
	if (!error.empty()) {
		g_error = error;
		g_show = true;
		g_requested = true;
		return;
	}
	g_dispatched = true;
	#ifdef __ANDROID__
		g_state = State::Installing;
		g_requested = true;
	#else
		g_state = State::Installing;
		ATUIRequestExitSDL3(true);
	#endif
#endif
}

bool Button(const char* label, bool primary = false, float width = -1) {
	const auto size = ImVec2(width, ATUIIsGamingMode() ? ATTouchDp(48.0f) : 0.0f);
	return ATUIIsGamingMode()
		? ATTouchButton(label, size, primary ? ATTouchButtonStyle::Accent : ATTouchButtonStyle::Neutral)
		: ImGui::Button(label, size);
}

void FocusSafeUpdateAction(bool refreshed) {
	const ImGuiContext& nav = *ImGui::GetCurrentContext();
	const auto *root = ImGui::GetCurrentWindow()->RootWindowForNav;
	const bool hasFocus = nav.NavWindow
		&& nav.NavWindow->RootWindowForNav == root && nav.NavId
		&& nav.NavIdIsAlive && !(nav.NavIdItemFlags & ImGuiItemFlags_Disabled);
	// Keep an existing choice during a status refresh. If it disappears
	// or becomes disabled, focus the non-destructive action. FocusItem
	// never activates the button, and gamepad A requires a visible cursor.
	const bool focusDefault = ImGui::IsWindowAppearing() || !hasFocus;
	if (focusDefault)
		ImGui::FocusItem();
	if (focusDefault || refreshed)
		ImGui::SetNavCursorVisible(true);
}

bool BeginGamingUpdateScreen(const char *id, float padding = 0.0f) {
	const auto *viewport = ImGui::GetMainViewport();
	const auto &insets = g_mobileState.layout.insets;
	const ImVec2 origin(viewport->Pos.x + insets.left, viewport->Pos.y + insets.top);
	const ImVec2 size(
		std::max(1.0f, viewport->Size.x - insets.left - insets.right),
		std::max(1.0f, viewport->Size.y - insets.top - insets.bottom));
	ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->Pos,
		ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
		ATMobileGetPalette().windowBg);
	ImGui::SetNextWindowPos(origin);
	ImGui::SetNextWindowSize(size);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ATMobileCol(ATMobileGetPalette().windowBg));
	const bool visible = ImGui::Begin(id, nullptr,
		ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(3);
	return visible;
}

void RenderStartupCheck() {
	const bool visible = BeginGamingUpdateScreen("##NightlyStartupCheck");
	const ImVec2 size = ImGui::GetWindowSize();
	if (visible) {
		const bool failed = g_startupCheckFailed;
		static bool previousFailure = false;
		const bool refreshed = std::exchange(previousFailure, failed) != failed;
		const char *message = failed ? "Could not check for updates" : "Checking for updates...";
		const float buttonH = ATTouchDp(48.0f);
		const float progressH = ATTouchDp(4.0f);
		const float gap = ATTouchDp(14.0f);
		const float textH = ImGui::GetTextLineHeight();
		const float width = std::clamp(size.x - ATTouchDp(32.0f), 1.0f, ATTouchDp(320.0f));
		const float left = (size.x - width) * 0.5f;
		const float detailH = failed
			? ImGui::CalcTextSize(g_error.c_str(), nullptr, false, width).y : progressH;
		const float totalH = textH + detailH + buttonH + gap * 2
			+ (failed ? buttonH + gap : 0.0f);
		const float top = std::max(0.0f, (size.y - totalH) * 0.5f);
		const float textW = ImGui::CalcTextSize(message).x;
		ImGui::SetCursorPos(ImVec2(std::max(0.0f, (size.x - textW) * 0.5f), top));
		ImGui::TextUnformatted(message);
		ImGui::SetCursorPos(ImVec2(left, top + textH + gap));
		float buttonY = top + textH + detailH + gap * 2;
		bool retry = false;
		if (failed) {
			ImGui::PushTextWrapPos(left + width);
			ImGui::TextUnformatted(g_error.c_str());
			ImGui::PopTextWrapPos();
			ImGui::SetCursorPos(ImVec2(left, buttonY));
			retry = ATTouchButton("Try again", ImVec2(width, buttonH));
			buttonY += buttonH + gap;
		} else {
			ImGui::ProgressBar(-(float)ImGui::GetTime(), ImVec2(width, progressH), "");
		}
		ImGui::SetCursorPos(ImVec2(left, buttonY));
		if (ImGui::IsWindowAppearing())
			ImGui::SetWindowFocus();
		// Keep the same ID when the status changes so controller focus stays on Continue.
		const bool skip = ATTouchButton(failed ? "Continue without updating###continue"
			: "Continue without checking###continue", ImVec2(width, buttonH));
		FocusSafeUpdateAction(refreshed);
		if (skip
			|| ImGui::IsKeyPressed(ImGuiKey_Escape, false)
			|| ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
			ATNightlyDeferStartup();
		else if (retry)
			Check(false);
	}
	ImGui::End();
}

void RenderOptions() {
	const char* labels[] = {"Ask always", "Always auto-update", "Never auto-update"};
	for (int i = 0; i < 3; ++i) {
		const bool selected = static_cast<int>(g_preference) == i;
		if (ATUIIsGamingMode()) {
			if (ATTouchButton(labels[i], ImVec2(-1, ATTouchDp(38.0f)),
				selected ? ATTouchButtonStyle::Accent : ATTouchButtonStyle::Neutral))
				SetPreference(static_cast<Preference>(i));
		} else if (ImGui::RadioButton(labels[i], selected)) {
			SetPreference(static_cast<Preference>(i));
		}
	}
}

bool RenderUpdateBody(ATSimulator& sim, ATUIState& state) {
	switch (g_state) {
		case State::Checking: ImGui::TextUnformatted("Checking GitHub Nightly..."); break;
		case State::Current: ImGui::TextUnformatted("You're up to date."); break;
		case State::Available:
			ImGui::TextWrapped("Nightly %s (%s) is available.", g_manifest.version.c_str(),
				g_manifest.commit.substr(0, 8).c_str());
			if (!CanInstall())
				ImGui::TextWrapped("Download this update from GitHub for your installation.");
			// Update is explicit in this dialog, even when the preference changes.
			if (Button(CanInstall() ? "Download update" : "Open Nightly downloads", true)) {
				g_show = true;
				if (CanInstall()) BeginDownload();
				else SDL_OpenURL(kRelease);
			}
			break;
		case State::Downloading: {
			ImGui::TextUnformatted("Downloading and verifying the update...");
			const float progress = g_manifest.size ? (float)g_received.load() / g_manifest.size : 0;
			ImGui::ProgressBar(std::clamp(progress, 0.0f, 1.0f), ImVec2(-1, 0));
			if (Button("Cancel download")) g_cancel = true;
			break;
		}
		case State::Ready:
			ImGui::TextUnformatted("The update is ready.");
			if (!g_error.empty()) ImGui::TextWrapped("%s", g_error.c_str());
			ImGui::TextWrapped("Save your work before restarting.");
			{
				const bool canRestart = SafeToRestart(sim, state);
				ImGui::BeginDisabled(!canRestart);
				if (Button("Install and restart", true))
					Install(sim, state);
				ImGui::EndDisabled();
				if (!canRestart)
					ImGui::TextWrapped("Finish the active session and save changed media first.");
			}
			if (Button("Open Nightly downloads")) SDL_OpenURL(kRelease);
			break;
		case State::Installing:
#ifdef __ANDROID__
			ImGui::TextWrapped("Confirm the update in Android, then choose Open to restart Altirra.");
#else
			ImGui::TextUnformatted("Restarting AltirraSDL...");
#endif
			break;
		case State::Error:
			ImGui::TextWrapped("%s", g_error.c_str());
			if (Button("Check again")) Check(true);
			if (Button("Open Nightly downloads")) SDL_OpenURL(kRelease);
			break;
		case State::Idle: break;
	}
	if ((g_state == State::Available || g_state == State::Ready)
		&& Button("Skip this version")) {
		g_skipped = g_manifest.commit;
		VDRegistryAppKey key("Nightly Updates", true);
		key.setString("Skipped commit", g_skipped.c_str());
		ATRegistryFlushToDisk();
		ClearDownloaded();
		g_state = State::Current;
		return true;
	}
	ImGui::Spacing();
	if (ATUIIsGamingMode() && g_state == State::Installing)
		return false;
	if (ATUIIsGamingMode())
		ATTouchSection("On startup");
	else
		ImGui::TextUnformatted("On startup");
	ImGui::BeginDisabled(g_state == State::Installing);
	RenderOptions();
	ImGui::EndDisabled();
	return false;
}

void CloseUpdateScreen() {
	g_open = g_requested = false;
	g_later = true;
	if (g_startup && g_state == State::Checking)
		g_cancel = true;
}

bool RenderUpdateFooter(bool canClose, float width = -1) {
	static State previousState = State::Idle;
	const bool refreshed = std::exchange(previousState, g_state) != g_state;
	ImGui::BeginDisabled(!canClose);
	const char *closeLabel = g_startup && g_state == State::Checking ? "Continue without checking"
		: g_state == State::Current ? "Done"
		: g_state == State::Error ? "Close" : "Later";
	const bool later = Button(closeLabel, false, width);
	ImGui::EndDisabled();
	if (canClose)
		FocusSafeUpdateAction(refreshed);
	const bool back = ImGui::IsKeyPressed(ImGuiKey_Escape, false)
		|| (ATUIIsGamingMode() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false));
	return canClose && (later || back);
}

void RenderGamingUpdateScreen(ATSimulator& sim, ATUIState& state, bool canClose) {
	const bool visible = BeginGamingUpdateScreen("##NightlyUpdateScreen", ATTouchDp(16.0f));
	if (visible) {
		if (ImGui::IsWindowAppearing())
			ImGui::SetWindowFocus();
		const float width = std::min(ImGui::GetContentRegionAvail().x, ATTouchDp(440.0f));
		const float left = ImGui::GetCursorPosX()
			+ (ImGui::GetContentRegionAvail().x - width) * 0.5f;
		ImGui::SetCursorPosX(left);
		ImGui::PushStyleColor(ImGuiCol_Text, ATMobileCol(ATMobileGetPalette().textTitle));
		ImGui::TextUnformatted("Nightly Updates");
		ImGui::PopStyleColor();
		ImGui::Spacing();
		bool close = false;
		const float footerH = ATTouchDp(48.0f) + ImGui::GetStyle().ItemSpacing.y;
		ImGui::SetCursorPosX(left);
		if (ImGui::BeginChild("##nightlyBody", ImVec2(width, canClose ? -footerH : 0.0f),
			ImGuiChildFlags_NavFlattened)) {
			ATTouchDragScroll();
			if (GImGui->NavWindow == ImGui::GetCurrentWindow()->ParentWindow) {
				const float scroll = ImGui::GetKeyData(ImGuiKey_GamepadLStickDown)->AnalogValue
					- ImGui::GetKeyData(ImGuiKey_GamepadLStickUp)->AnalogValue;
				if (scroll != 0.0f)
					ImGui::SetScrollY(ImGui::GetScrollY() + scroll
						* ImGui::GetFontSize() * 100.0f * ImGui::GetIO().DeltaTime);
			}
			close = RenderUpdateBody(sim, state);
			ATTouchEndDragScroll();
		}
		ImGui::EndChild();
		ImGui::SetCursorPosX(left);
		if (close || (canClose && RenderUpdateFooter(true, width)))
			CloseUpdateScreen();
	}
	ImGui::End();
}

} // namespace

namespace {
fs::path g_restartAcknowledgment;
}

bool ATNightlyReadRestartArgument(int& argc, char** argv) {
	constexpr std::string_view prefix = "--nightly-ready=";
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg(argv[i]);
		if (!arg.starts_with(prefix))
			continue;
		auto path = fs::path(reinterpret_cast<const char8_t*>(argv[i] + prefix.size()));
		if (path.is_absolute() && path.filename() == "ready"
			&& path.parent_path().filename().string().starts_with(".altirrasdl-update-"))
			g_restartAcknowledgment = std::move(path);
		for (int j = i; j < argc; ++j)
			argv[j] = argv[j + 1];
		--argc;
		--i;
	}
	return !g_restartAcknowledgment.empty();
}

void ATNightlyAcknowledgeRestart() {
	if (g_restartAcknowledgment.empty())
		return;
	auto temporary = g_restartAcknowledgment;
	temporary += ".tmp";
	std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
	file << ALTIRRA_BUILD_COMMIT_FULL;
	file.close();
	if (file) {
		std::error_code error;
		fs::rename(temporary, g_restartAcknowledgment, error);
		if (!error)
			g_restartAcknowledgment.clear();
	}
}

void ATNightlyStart(bool testMode, bool gateStartup, bool skipStartupCheck) {
	g_testMode = testMode;
	VDRegistryAppKey key("Nightly Updates", false);
	g_preference = static_cast<Preference>(std::clamp(key.getInt("Preference", 0), 0, 2));
	VDStringA skipped;
	if (key.getString("Skipped commit", skipped))
		g_skipped = skipped.c_str();
	if (testMode) {
		const char* fixture = SDL_getenv("ALTIRRA_NIGHTLY_TEST_MANIFEST");
		if (!fixture || strlen(fixture) > 1024)
			return;
		g_testManifest = fixture;
		g_testInstall = SDL_getenv("ALTIRRA_NIGHTLY_TEST_INSTALL") != nullptr;
		if (const char *delay = SDL_getenv("ALTIRRA_NIGHTLY_TEST_CHECK_DELAY_MS"))
			g_testCheckDelay = std::clamp(SDL_atoi(delay), 0, 10000);
	}
	g_target = ATNightlyFindTarget();
	const auto config = ATGetConfigDir();
	g_statusFile = fs::path(reinterpret_cast<const char8_t*>(config.c_str()))
		/ "updates" / "result.txt";
#ifdef __ANDROID__
	if (!g_testMode && IsHex(ALTIRRA_BUILD_COMMIT_FULL, 40)) {
		std::error_code error;
		const auto expire = fs::file_time_type::clock::now() - std::chrono::hours(24 * 7);
		constexpr std::string_view prefix = ".altirrasdl-update-";
		for (fs::directory_iterator it(g_statusFile.parent_path(), error), end;
			!error && it != end; it.increment(error)) {
			const auto name = it->path().filename().string();
			if (!name.starts_with(prefix))
				continue;
			const auto commit = name.substr(prefix.size());
			if (!IsHex(commit, 40))
				continue;
			std::error_code entryError;
			if (commit == ALTIRRA_BUILD_COMMIT_FULL
				|| (it->last_write_time(entryError) < expire && !entryError))
				fs::remove_all(it->path(), entryError);
		}
	}
#endif
	if (skipStartupCheck)
		return;
	std::ifstream status(g_statusFile);
	std::string message;
	if (std::getline(status, message) && !message.empty()) {
		status.close();
		std::error_code error;
		fs::remove(g_statusFile, error);
		g_startup = gateStartup;
		Fail(std::move(message));
	} else if (g_preference != Preference::Never && g_target.asset
		&& IsHex(ALTIRRA_BUILD_COMMIT_FULL, 40) && ALTIRRA_BUILD_COMMIT_EPOCH) {
		g_startup = gateStartup;
		Check(false);
		if (g_startup && g_state == State::Checking)
			g_requested = true;
	}
}

bool ATNightlyStartupPending() { return g_startup; }

void ATNightlyDeferStartup() {
	if (g_startup) {
		g_later = true;
		g_requested = false;
		g_cancel = true;
#ifndef __EMSCRIPTEN__
		if (g_state == State::Checking && g_job.valid())
			g_discardCheckResult = true;
#endif
		if (g_state == State::Checking) {
			g_state = State::Idle;
			g_startupCheckDeadline = g_testCheckReady = 0;
		}
	}
}

std::string ATNightlyGetSettingsSummary() {
	const char *preference = g_preference == Preference::Ask ? "Ask on launch"
		: g_preference == Preference::Automatic ? "Automatic" : "Manual checks only";
	const char *status = nullptr;
	switch (g_state) {
		case State::Checking: status = "Checking..."; break;
		case State::Current: status = IsSkippedUpdate() ? "Update skipped" : "Up to date"; break;
		case State::Available: status = "Update available"; break;
		case State::Downloading: status = "Downloading..."; break;
		case State::Ready: status = "Ready to install"; break;
		case State::Installing: status = "Installing..."; break;
		case State::Error: status = "Check failed"; break;
		case State::Idle: break;
	}
	return status ? std::string(status) + "  \xC2\xB7  " + preference : preference;
}

void ATNightlyRenderSettings() {
	const float buttonH = ATTouchDp(56.0f);

	ATTouchSection("Installed version");
	ImGui::TextWrapped("AltirraSDL %s", ALTIRRA_BUILD_VERSION);
	ATTouchMutedText("Build " ALTIRRA_BUILD_COMMIT ", " ALTIRRA_BUILD_DATETIME);

	ATTouchSection("Updates");
	const char *open = nullptr;
	switch (g_state) {
		case State::Idle:
			ImGui::TextWrapped("Not checked since Altirra started.");
			break;
		case State::Checking:
			ImGui::TextWrapped("Checking for updates...");
			break;
		case State::Current:
			if (IsSkippedUpdate())
				ImGui::TextWrapped("You skipped version %s (%s). Check now to see it again.",
					g_manifest.version.c_str(), g_manifest.commit.substr(0, 8).c_str());
			else
				ImGui::TextWrapped("You're up to date.");
			break;
		case State::Available:
			ImGui::TextWrapped("Version %s (%s) is available.",
				g_manifest.version.c_str(), g_manifest.commit.substr(0, 8).c_str());
			open = "View update";
			break;
		case State::Downloading:
			ImGui::TextWrapped("Downloading version %s...", g_manifest.version.c_str());
			open = "View download";
			break;
		case State::Ready:
			ImGui::TextWrapped("Version %s is ready to install.", g_manifest.version.c_str());
			open = "Install update";
			break;
		case State::Installing:
			ImGui::TextWrapped("Installing the update...");
			open = "View update";
			break;
		case State::Error:
			ImGui::TextWrapped("%s", g_error.c_str());
			break;
	}
	ImGui::Dummy(ImVec2(0, ATTouchDp(8.0f)));

	// The update screen owns download, install and skip.
	if (open) {
		if (ATTouchButton((std::string(open) + "###viewUpdate").c_str(), ImVec2(-1, buttonH),
			ATTouchButtonStyle::Accent, ICON_MD_CLOUD_DOWNLOAD))
			ATNightlyShow();
		ImGui::Dummy(ImVec2(0, ATTouchDp(8.0f)));
	}
	// A new check would discard a download or installation in progress.
	if (g_state != State::Downloading && g_state != State::Ready
		&& g_state != State::Installing) {
		// Keep one enabled item while checking so controller focus stays here.
		// Check() ignores presses until the current check finishes.
		if (ATTouchButton(g_state == State::Checking
				? "Checking...###checkUpdates" : "Check for updates now###checkUpdates",
			ImVec2(-1, buttonH), open ? ATTouchButtonStyle::Neutral : ATTouchButtonStyle::Accent,
			ICON_MD_REFRESH))
			Check(true, true);
	}
	if (g_state == State::Error) {
		ImGui::Dummy(ImVec2(0, ATTouchDp(8.0f)));
		if (ATTouchButton("Open Nightly downloads", ImVec2(-1, buttonH)))
			SDL_OpenURL(kRelease);
	}

	ATTouchSection("When Altirra starts");
	const char *options[] = {"Ask", "Automatic", "Never"};
	int preference = static_cast<int>(g_preference);
	if (ATTouchSegmented("Check for updates", &preference, options, 3))
		SetPreference(static_cast<Preference>(preference));
	switch (g_preference) {
		case Preference::Ask:
			ATTouchMutedText("Look for a new version and ask before downloading it.");
			break;
		case Preference::Automatic:
			if (!CanInstall())
				ATTouchMutedText("Look for a new version. This installation cannot "
					"update itself, so Altirra shows the download page.");
			else
#ifdef __ANDROID__
				ATTouchMutedText("Download new versions, then open the Android installer "
					"for you to confirm. This waits while a game is loaded.");
#else
				ATTouchMutedText("Download and install new versions. "
					"This waits while a game is loaded.");
#endif
			break;
		case Preference::Never:
			ATTouchMutedText("Do not look for new versions. You can still check here.");
			break;
	}
	ATTouchMutedText("Updates come from the AltirraSDL Nightly builds.");
}

void ATNightlyShow() {
	g_inline = false;
	g_later = false;
	g_requested = true;
	g_show = true;
	if (g_state == State::Idle || g_state == State::Current || g_state == State::Error)
		Check(true);
}

void ATNightlyNoteInteraction() { g_interacted = true; }
bool ATNightlyOwnsInput() { return g_open || g_startup; }

void ATNightlyRender(ATSimulator& sim, ATUIState& state) {
	if (g_testMode && g_testManifest.empty())
		return;
	if (g_testCheckReady && SDL_GetTicks() >= g_testCheckReady) {
		g_testCheckReady = 0;
		FinishCheck(Result{g_testManifest});
	}
	if (g_testDownloadReady && (g_cancel || SDL_GetTicks() >= g_testDownloadReady)) {
		g_testDownloadReady = 0;
		if (g_cancel)
			Fail("Download cancelled.");
		else
			g_state = State::Ready;
	}

#ifndef __EMSCRIPTEN__
	if (g_job.valid() && g_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		const State pending = g_state;
		const bool discard = std::exchange(g_discardCheckResult, false);
		try {
			auto result = g_job.get();
			if (discard) {
				if (pending == State::Checking && !g_later)
					StartManifestRequest();
			} else if (pending == State::Checking) {
				FinishCheck(std::move(result));
			} else if (!result.error.empty()) {
				Fail(std::move(result.error));
			} else {
				g_downloaded = std::move(result.file);
				g_state = State::Ready;
				if (g_show && !g_later) g_requested = true;
			}
		} catch (const std::exception&) {
			if (pending == State::Checking && !discard)
				FinishCheck(Result{"", "Could not check for updates."});
			else if (!discard)
				Fail("The update could not be prepared.");
		}
	}
#endif
	if (g_startupCheckDeadline && SDL_GetTicks() >= g_startupCheckDeadline) {
		g_cancel = true;
		g_testCheckReady = 0;
#ifndef __EMSCRIPTEN__
		g_discardCheckResult = g_job.valid();
#endif
		FinishCheck(Result{"", "The update check timed out."});
	}

#ifdef __ANDROID__
	if (g_state == State::Installing) {
		const int result = ATAndroid_TakeNightlyInstallerResult();
		if (result) {
			g_dispatched = false;
			g_state = State::Ready;
			g_error = result < 0
				? "Android could not open the package installer."
				: "The Android installer closed. You can try again.";
			g_show = true;
			g_requested = !g_later;
		}
	}
#endif
	const bool startupFinished = g_startup && (g_later || g_state == State::Current
		|| (g_state == State::Error && !g_requested && !g_show));
	if (startupFinished && !g_open) {
		g_startup = g_requested = false;
		return;
	}
	const bool gaming = ATUIIsGamingMode();
	if (gaming && g_startup && !g_open
		&& (g_state == State::Checking || g_startupCheckFailed)) {
		RenderStartupCheck();
		return;
	}
	const bool canPrompt = g_startup || (!ATNetplayGlue::IsSessionEngaged()
		&& !ATUIIsConfirmDialogActive() && !ATUIIsMediaConfirmationActive()
		&& !state.showSetupWizard && !state.showExitConfirm
		&& !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
	if (g_state == State::Available && !g_later && !g_show
		&& g_preference == Preference::Automatic && CanInstall()
		&& canPrompt && (g_startup || IsIdle(sim, state)))
		BeginDownload();
	if (g_state == State::Ready && !g_later && !g_show
		&& g_preference == Preference::Automatic && canPrompt
		&& (g_startup || IsIdle(sim, state)))
		Install(sim, state);
	if (g_requested && !g_open && canPrompt) {
		g_open = true;
		g_requested = false;
		if (!gaming)
			ImGui::OpenPopup(kPopup);
	}
	if (!g_open)
		return;

#ifdef __ANDROID__
	const bool canClose = true;
#else
	const bool canClose = g_state != State::Installing;
#endif
	if (gaming) {
		if (startupFinished)
			g_startup = g_open = g_requested = false;
		else
			RenderGamingUpdateScreen(sim, state, canClose);
		return;
	}
	const auto viewport = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(.5f, .5f));
	const auto width = std::min(ATTouchDp(450.0f), viewport->WorkSize.x - ATTouchDp(24.0f));
	const auto height = std::min(ATTouchDp(286.0f),
		viewport->WorkSize.y - ATTouchDp(24.0f));
	ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
	if (!ImGui::BeginPopupModal(kPopup, canClose ? &g_open : nullptr,
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize
			| ImGuiWindowFlags_NoMove)) {
		g_later = true;
		g_requested = false;
		g_open = false;
		g_startup = false;
		return;
	}
	if (startupFinished) {
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		g_startup = g_open = g_requested = false;
		return;
	}

	const float footer = ImGui::GetFrameHeightWithSpacing();
	bool close = false;
	if (ImGui::BeginChild("##nightlyBody", ImVec2(0, -footer),
		ImGuiChildFlags_NavFlattened)) {
		close = RenderUpdateBody(sim, state);
	}
	ImGui::EndChild();
	if (close || RenderUpdateFooter(canClose)) {
		ImGui::CloseCurrentPopup();
		CloseUpdateScreen();
	}
	ImGui::EndPopup();
}

void ATNightlyShutdown() {
#ifndef __EMSCRIPTEN__
	g_cancel = true;
	if (g_job.valid()) {
		try {
			auto result = g_job.get();
			if (!result.file.empty()) g_downloaded = std::move(result.file);
		} catch (...) {
		}
	}
	ClearDownloaded();
#endif
}

#ifdef __EMSCRIPTEN__
extern "C" EMSCRIPTEN_KEEPALIVE void ATNightlyBrowserManifest(const char* text) {
	if (g_state == State::Checking)
		FinishCheck(Result{text, *text ? "" : "No Nightly update record is available on this site."});
}

extern "C" EMSCRIPTEN_KEEPALIVE void ATNightlyBrowserInstallFailed() {
	Fail("Altirra could not save browser data before reloading. Try again.");
}
#endif
