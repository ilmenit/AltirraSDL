#include <stdafx.h>
#include "ui_file_dialog_sdl3.h"
#include "ui_main.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <memory>
#include <set>
#include <string>
#include <vector>
#if defined(IMGUI_ENABLE_TEST_ENGINE) && !defined(__EMSCRIPTEN__)
#include <thread>
#endif
#include <imgui.h>
#include <vd2/system/filesys.h>
#include <vd2/system/text.h>
#include <vd2/system/VDString.h>
#include <vd2/Dita/services.h>
#include <at/atcore/configvar.h>
#include "simulator.h"

#include "touch_widgets.h"
#include "ui_confirm_dialog.h"
#include "ui_mode.h"
#include "../ui/mobile/mobile_internal.h"
#include "../ui/mobile/ui_mobile.h"

#ifdef __ANDROID__
#include <vd2/system/androiddocument.h>
#include "android_platform.h"
#include "altirra_icons.h"
#endif

VDStringA ATUISelectedMediaPath(const char *path) {
#ifdef __ANDROID__
	if (!strncmp(path, "content://", 10))
		return VDAndroidDocumentReference(path);
#endif
	return VDStringA(path);
}

extern ATSimulator g_sim;
extern ATMobileUIState g_mobileState;

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace {
	ATConfigVarBool g_ATCVForceNonNativeDialogs(
		"ui.force_non_native_dialogs", false);

	enum class DialogMode {
		OpenFile,
		SaveFile,
		OpenFolder
	};

	struct FallbackEntry {
		std::string name;
		std::string path;
		SDL_PathInfo info {};
		bool selected = false;
	};

	// For each semicolon-separated extension, add an uppercase variant so
	// that native file dialogs on Linux/macOS (which are case-sensitive)
	// also show files with uppercase extensions like .ATR or .XFD.
	// The "*" wildcard is passed through unchanged.
	std::string ExpandExtensionsCaseInsensitive(const char *pattern) {
		if (!pattern || !*pattern)
			return {};
		if (pattern[0] == '*' && pattern[1] == '\0')
			return "*";

		std::string result;
		const char *p = pattern;
		while (*p) {
			const char *semi = p;
			while (*semi && *semi != ';')
				++semi;

			std::string ext(p, semi);

			if (!result.empty())
				result += ';';
			result += ext;

			std::string upper = ext;
			bool different = false;
			for (char &c : upper) {
				if (c >= 'a' && c <= 'z') {
					c = (char)(c - 'a' + 'A');
					different = true;
				}
			}
			if (different) {
				result += ';';
				result += upper;
			}

			p = *semi ? semi + 1 : semi;
		}
		return result;
	}

	// Only the main thread touches simulator state. A completion retains its
	// pause lease until the main thread has invoked the client's callback.
	std::atomic<unsigned> g_dialogCount {0};
	bool g_dialogSuspended = false;
	bool g_dialogWasRunning = false;
	bool g_dialogCompletionSeen = false;
	struct DialogContext;
	std::mutex g_contextMutex;
	std::set<DialogContext *> g_contexts;
	std::mutex g_completionMutex;
	DialogContext *g_completionHead = nullptr;
	DialogContext *g_completionTail = nullptr;
	std::atomic<uint64_t> g_dialogEpoch {1};
	std::atomic<bool> g_dialogShutdown {false};

	struct DialogContext {
		DialogContext() : epoch(g_dialogEpoch.load()) {
			std::lock_guard lock(g_contextMutex);
			g_contexts.insert(this);
			++g_dialogCount;
		}
		~DialogContext() {
			std::lock_guard lock(g_contextMutex);
			ReleaseLeaseLocked();
			g_contexts.erase(this);
		}
		void ReleaseLeaseLocked() {
			if (leaseHeld) {
				leaseHeld = false;
				--g_dialogCount;
			}
		}
		const uint64_t epoch;
		bool leaseHeld = true; // protected by g_contextMutex
		DialogContext *completionNext = nullptr;
		std::vector<std::string> completedPaths;
		std::string completionError;
		int completedFilter = 0;
		bool nativeError = false;
		long					nKey;
		SDL_DialogFileCallback	userCb;
		void *					userUd;
		VDStringA				defaultLocationUtf8;	// keeps the c_str alive until SDL returns
		DialogMode				mode = DialogMode::OpenFile;
		bool					allowMany = false;
		bool					notifyCancellation = false;
		int						selectedFilter = 0;

		// Expanded filter storage — keeps strings alive until callback fires
		std::vector<std::string>         expandedPatterns;
		std::vector<SDL_DialogFileFilter> expandedFilters;

		std::string				currentDir;
		std::string				editDir;
		std::string				fileName;
		std::string				fileError;
		std::string				directoryError;
		std::string				replacePath;
		std::string				search;
		bool					showHidden = false;
		int						sortColumn = 0;	// 0=Name, 1=Modified, 2=Size
		bool					sortAscending = true;
		bool					needsRefresh = true;
		bool					focusEntries = false;	// Gaming Mode: move to the new folder's list
#ifdef __ANDROID__
		bool					storageAllowed = true;
#endif
		std::vector<FallbackEntry> entries;
	};

	void SDLCALL DialogTrampoline(void *ud, const char * const *filelist, int filter);

	std::mutex g_fallbackMutex;
	DialogContext *g_fallbackCtx = nullptr;
	bool g_fallbackOpenNextFrame = false;
#if defined(__EMSCRIPTEN__)
	DialogContext *g_pPendingWasmDialog = nullptr;
#endif

	std::string ParentPath(std::string path) {
		auto isSeparator = [](char c) { return c == '/' || c == '\\'; };
		auto isDriveRoot = [&]() {
			return path.size() == 3 && path[1] == ':'
				&& isSeparator(path[2]);
		};

		while (path.size() > 1 && isSeparator(path.back()) && !isDriveRoot())
			path.pop_back();

		VDStringA parent = VDFileSplitPathLeft(VDStringA(path.c_str()));
		if (parent.empty())
			return "/";
		return std::string(parent.c_str());
	}

	std::string JoinPath(const std::string& dir, const std::string& name) {
		if (dir.empty() || dir == "/")
			return "/" + name;
		if (dir.back() == '/' || dir.back() == '\\')
			return dir + name;
		return dir + "/" + name;
	}

	bool StringContainsI(const std::string& text, const std::string& needle) {
		if (needle.empty())
			return true;
		auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
			[](char a, char b) {
				return std::tolower((unsigned char)a)
					== std::tolower((unsigned char)b);
			});
		return it != text.end();
	}

	bool HasExtensionI(const std::string& name, std::string ext) {
		if (ext.empty() || ext == "*")
			return true;
		while (!ext.empty() && (ext[0] == '*' || ext[0] == '.'))
			ext.erase(ext.begin());
		if (ext.empty())
			return true;
		const size_t dot = name.find_last_of('.');
		if (dot == std::string::npos)
			return false;
		const std::string fileExt = name.substr(dot + 1);
		if (fileExt.size() != ext.size())
			return false;
		for (size_t i = 0; i < ext.size(); ++i) {
			if (std::tolower((unsigned char)fileExt[i])
				!= std::tolower((unsigned char)ext[i]))
				return false;
		}
		return true;
	}

	bool MatchesFilter(const DialogContext& ctx, const std::string& name) {
		if (ctx.mode == DialogMode::OpenFolder || ctx.expandedFilters.empty())
			return true;

		int idx = ctx.selectedFilter;
		if (idx < 0 || idx >= (int)ctx.expandedFilters.size())
			idx = 0;

		const char *pattern = ctx.expandedFilters[idx].pattern;
		if (!pattern || !*pattern || !strcmp(pattern, "*"))
			return true;

		const char *p = pattern;
		while (*p) {
			const char *semi = p;
			while (*semi && *semi != ';')
				++semi;
			if (HasExtensionI(name, std::string(p, semi)))
				return true;
			p = *semi ? semi + 1 : semi;
		}
		return false;
	}

	std::string FirstFilterExtension(const DialogContext& ctx) {
		if (ctx.expandedFilters.empty())
			return {};

		int idx = ctx.selectedFilter;
		if (idx < 0 || idx >= (int)ctx.expandedFilters.size())
			idx = 0;

		const char *pattern = ctx.expandedFilters[idx].pattern;
		if (!pattern || !*pattern || !strcmp(pattern, "*"))
			return {};

		const char *semi = strchr(pattern, ';');
		std::string ext(pattern, semi ? semi : pattern + strlen(pattern));
		while (!ext.empty() && (ext[0] == '*' || ext[0] == '.'))
			ext.erase(ext.begin());
		return ext == "*" ? std::string() : ext;
	}

	void SetFallbackDirectory(DialogContext& ctx, const std::string& path) {
		ctx.currentDir = path.empty() ? "/" : path;
		ctx.editDir = ctx.currentDir;
		// Browsing to the destination must not discard a typed save name.
		if (ctx.mode != DialogMode::SaveFile)
			ctx.fileName.clear();
		ctx.fileError.clear();
		ctx.directoryError.clear();
		ctx.replacePath.clear();
		ctx.needsRefresh = true;
		ctx.focusEntries = true;
		for (FallbackEntry& entry : ctx.entries)
			entry.selected = false;
	}

	void QueueFallback(std::unique_ptr<DialogContext> owned) {
		DialogContext *ctx = owned.get();
		if (ctx->currentDir.empty()) {
			if (!ctx->defaultLocationUtf8.empty())
				SetFallbackDirectory(*ctx, ctx->defaultLocationUtf8.c_str());
#ifdef __ANDROID__
			// Android has no home folder, and apps cannot list "/".
			else if (const char *dir = ATAndroid_GetPublicDownloadsDir(); dir && *dir)
				SetFallbackDirectory(*ctx, dir);
#endif
			else if (const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME))
				SetFallbackDirectory(*ctx, home);
			else
				SetFallbackDirectory(*ctx, "/");
		}

		DialogContext *old;
		{
			std::lock_guard<std::mutex> lock(g_fallbackMutex);
			old = g_fallbackCtx;
			g_fallbackCtx = ctx;
			g_fallbackOpenNextFrame = true;
			owned.release();
		}
		// Cancellation callbacks can open another picker. Never invoke one
		// while holding the fallback mutex; both contexts retain pause leases.
		if (old) {
			const char *noList[1] = { nullptr };
			DialogTrampoline(old, noList, 0);
		}
	}

	void SDLCALL DialogTrampoline(void *ud, const char * const *filelist, int filter) {
		DialogContext *ctx = static_cast<DialogContext *>(ud);
		std::unique_ptr<DialogContext> completed(ctx);
		try {
			ctx->completedFilter = filter;
			ctx->nativeError = !filelist;
			if (!filelist) {
				// SDL error strings are thread-local: copy on this thread.
				const char *error = SDL_GetError();
				ctx->completionError = error && *error ? error : "unknown error";
			} else if (filelist[0] && *filelist[0]) {
				for (const char *const *path = filelist; *path; ++path)
					ctx->completedPaths.emplace_back(*path);
			}
		} catch (...) {
			// Never unwind through an SDL C callback. If copying fails,
			// deliver cancellation on the main thread and release the lease.
			ctx->nativeError = false;
			ctx->completedPaths.clear();
			ctx->completionError.clear();
			fputs("[AltirraSDL] Could not copy file dialog result.\n", stderr);
		}
		{
			std::lock_guard lock(g_completionMutex);
			if (g_dialogShutdown || ctx->epoch != g_dialogEpoch.load())
				return;
			// Intrusive ownership transfer cannot allocate or fail after the
			// result has been copied. SDL's temporary strings may now expire.
			if (g_completionTail) g_completionTail->completionNext = ctx;
			else g_completionHead = ctx;
			g_completionTail = completed.release();
		}
	}

	DialogContext *MakeContext(long nKey, SDL_DialogFileCallback cb, void *ud, const char *fallback) {
		if (g_dialogShutdown) return nullptr;
		auto ctx = std::make_unique<DialogContext>();
		if (!g_dialogSuspended) {
			g_dialogWasRunning = g_sim.IsRunning();
			g_dialogSuspended = true;
		}
		g_dialogCompletionSeen = false;
		g_sim.Suspend();
		ctx->nKey   = nKey;
		ctx->userCb = cb;
		ctx->userUd = ud;

		const VDStringW lastPath = VDGetLastLoadSavePath(nKey);
		if (!lastPath.empty()) {
			uint32 attrs = VDFileGetAttributes(lastPath.c_str());

			bool isDirectory = (attrs != kVDFileAttr_Invalid && (attrs & kVDFileAttr_Directory));

			VDStringW dir;
			if (isDirectory) {
				dir = lastPath;
			} else {
				dir = VDFileSplitPathLeft(lastPath);

				if (dir.empty()) {
					dir = lastPath;
				}
			}

			ctx->defaultLocationUtf8 = VDTextWToU8(VDStringSpanW(dir));
		} else if (fallback && *fallback) {
			ctx->defaultLocationUtf8 = fallback;
		}

		return ctx.release();
	}
}

void ATUIPollFileDialogCompletions() {
	DialogContext *head;
	{
		std::lock_guard lock(g_completionMutex);
		head = g_completionHead;
		g_completionHead = g_completionTail = nullptr;
	}
	while (head) {
		std::unique_ptr<DialogContext> ctx(head);
		head = ctx->completionNext;
		ctx->completionNext = nullptr;
		if (g_dialogShutdown || ctx->epoch != g_dialogEpoch.load())
			continue;
		try {
			if (ctx->nativeError) {
				fprintf(stderr, "[AltirraSDL] Native SDL file dialog failed: %s; using ImGui fallback.\n",
					ctx->completionError.c_str());
				QueueFallback(std::move(ctx));
				continue;
			}
			std::vector<const char *> paths;
			paths.reserve(ctx->completedPaths.size() + 1);
			for (const auto& path : ctx->completedPaths)
				paths.push_back(path.c_str());
			paths.push_back(nullptr);
			if (!ctx->completedPaths.empty()) {
				const VDStringW selected = VDTextU8ToW(VDStringSpanA(paths[0]));
				VDSetLastLoadSavePath(ctx->nKey, selected.c_str());
			}
			if (ctx->userCb && (!ctx->completedPaths.empty() || ctx->notifyCancellation))
				ctx->userCb(ctx->userUd, paths.data(), ctx->completedFilter);
		} catch (const std::exception& error) {
			fprintf(stderr, "[AltirraSDL] File dialog completion failed: %s\n", error.what());
		} catch (...) {
			fputs("[AltirraSDL] File dialog completion failed.\n", stderr);
		}
		// Destruction releases this lease after the callback and any new
		// picker it opened have acquired their own lease. No callback runs
		// under either queue/context mutex.
	}
}

void ATUIShutdownFileDialogs() {
	if (g_dialogShutdown.exchange(true))
		return;
	++g_dialogEpoch;
	{
		std::lock_guard lock(g_contextMutex);
		for (auto *ctx : g_contexts)
			ctx->ReleaseLeaseLocked();
	}
	DialogContext *head;
	{
		std::lock_guard lock(g_completionMutex);
		head = g_completionHead;
		g_completionHead = g_completionTail = nullptr;
	}
	while (head) {
		std::unique_ptr<DialogContext> ctx(head);
		head = ctx->completionNext;
	}
	DialogContext *fallback;
	{
		std::lock_guard lock(g_fallbackMutex);
		fallback = g_fallbackCtx;
		g_fallbackCtx = nullptr;
		g_fallbackOpenNextFrame = false;
	}
	delete fallback;
#if defined(__EMSCRIPTEN__)
	delete g_pPendingWasmDialog;
	g_pPendingWasmDialog = nullptr;
#endif
	// No simulator access: this also runs after the core has shut down.
	g_dialogSuspended = false;
	g_dialogWasRunning = false;
	g_dialogCompletionSeen = false;
}

void ATUIInitFileDialogs() {
	ATUIShutdownFileDialogs();
	g_dialogShutdown = false;
}

#if defined(IMGUI_ENABLE_TEST_ENGINE) && !defined(__EMSCRIPTEN__)
void ATUITestFileDialogWorkerCompletion(SDL_DialogFileCallback callback,
	void *userdata, const char *mode, bool notifyCancellation) {
	std::unique_ptr<DialogContext> owned(MakeContext('tDlg', callback, userdata, nullptr));
	if (!owned) return;
	owned->notifyCancellation = notifyCancellation;
	const bool late = !strcmp(mode, "late");
	const bool error = !strcmp(mode, "error");
	const bool cancelled = !strcmp(mode, "cancel");
	if (late) ATUIShutdownFileDialogs();
	std::string first = "/tmp/dialog selection one.atr";
	std::string second = "/tmp/dialog selection two.atr";
	const char *paths[] {first.c_str(), second.c_str(), nullptr};
	const char *empty[] {nullptr};
	std::thread worker([&] {
		if (error) SDL_SetError("Synthetic worker dialog error");
		DialogTrampoline(owned.get(), error ? nullptr : cancelled ? empty : paths, 7);
	});
	worker.join();
	owned.release(); // completion queue (or stale callback) owns the context
	if (late) ATUIInitFileDialogs();
}
#endif

static void ExpandFilters(DialogContext *ctx, const SDL_DialogFileFilter *filters, int nfilters) {
	ctx->expandedPatterns.reserve(nfilters);
	ctx->expandedFilters.reserve(nfilters);
	for (int i = 0; i < nfilters; i++) {
		ctx->expandedPatterns.push_back(
			ExpandExtensionsCaseInsensitive(filters[i].pattern));
		ctx->expandedFilters.push_back({
			filters[i].name,
			ctx->expandedPatterns.back().c_str()
		});
	}
}

static void RefreshFallbackEntries(DialogContext& ctx) {
	std::vector<std::string> selectedPaths;
	for (const FallbackEntry& entry : ctx.entries) {
		if (entry.selected)
			selectedPaths.push_back(entry.path);
	}
	ctx.entries.clear();

	auto cb = [](void *ud, const char *dirname, const char *fname)
		-> SDL_EnumerationResult {
		DialogContext *ctx = (DialogContext *)ud;
		if (!fname || !*fname)
			return SDL_ENUM_CONTINUE;
		if (!ctx->showHidden && fname[0] == '.')
			return SDL_ENUM_CONTINUE;
		if (!StringContainsI(fname, ctx->search))
			return SDL_ENUM_CONTINUE;

		FallbackEntry entry;
		entry.name = fname;
		entry.path = JoinPath(ctx->currentDir, fname);
		if (!SDL_GetPathInfo(entry.path.c_str(), &entry.info))
			return SDL_ENUM_CONTINUE;

		const bool isDir = entry.info.type == SDL_PATHTYPE_DIRECTORY;
		if (ctx->mode == DialogMode::OpenFolder) {
			if (!isDir)
				return SDL_ENUM_CONTINUE;
		} else if (!isDir && !MatchesFilter(*ctx, entry.name)) {
			return SDL_ENUM_CONTINUE;
		}

		ctx->entries.push_back(std::move(entry));
		return SDL_ENUM_CONTINUE;
	};

	ctx.directoryError.clear();
	if (!SDL_EnumerateDirectory(ctx.currentDir.c_str(), cb, &ctx)) {
		ctx.directoryError = "Unable to read this folder: ";
		ctx.directoryError += SDL_GetError();
	}
	for (FallbackEntry& entry : ctx.entries) {
		entry.selected = std::find(selectedPaths.begin(), selectedPaths.end(),
			entry.path) != selectedPaths.end();
	}
	std::sort(ctx.entries.begin(), ctx.entries.end(),
		[&](const FallbackEntry& a, const FallbackEntry& b) {
			const bool ad = a.info.type == SDL_PATHTYPE_DIRECTORY;
			const bool bd = b.info.type == SDL_PATHTYPE_DIRECTORY;
			if (ad != bd)
				return ad > bd;
			int cmp = 0;
			if (ctx.sortColumn == 1) {
				if (a.info.modify_time < b.info.modify_time)
					cmp = -1;
				else if (a.info.modify_time > b.info.modify_time)
					cmp = 1;
			} else if (ctx.sortColumn == 2) {
				if (a.info.size < b.info.size)
					cmp = -1;
				else if (a.info.size > b.info.size)
					cmp = 1;
			}
			if (!cmp) {
				cmp = SDL_strcasecmp(a.name.c_str(), b.name.c_str());
				if (!cmp)
					cmp = strcmp(a.name.c_str(), b.name.c_str());
			}
			return ctx.sortAscending ? cmp < 0 : cmp > 0;
		});
	ctx.needsRefresh = false;
}

static std::string FormatSize(uint64_t size) {
	char buf[64];
	if (size >= 1024ULL * 1024ULL * 1024ULL)
		snprintf(buf, sizeof buf, "%.1f GB",
			(double)size / (1024.0 * 1024.0 * 1024.0));
	else if (size >= 1024ULL * 1024ULL)
		snprintf(buf, sizeof buf, "%.1f MB",
			(double)size / (1024.0 * 1024.0));
	else if (size >= 1024ULL)
		snprintf(buf, sizeof buf, "%.1f KB", (double)size / 1024.0);
	else
		snprintf(buf, sizeof buf, "%llu B", (unsigned long long)size);
	return buf;
}

static std::string FormatTime(SDL_Time t) {
	if (!t)
		return {};

	time_t sec = (time_t)(t / 1000000000LL);
	struct tm tmv;
#if defined(_WIN32)
	localtime_s(&tmv, &sec);
#else
	localtime_r(&sec, &tmv);
#endif
	char buf[32];
	strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
	return buf;
}

static void CompleteFallback(DialogContext *ctx, std::vector<std::string> paths) {
	std::vector<const char *> list;
	list.reserve(paths.size() + 1);
	for (const std::string& p : paths)
		list.push_back(p.c_str());
	list.push_back(nullptr);

	{
		std::lock_guard<std::mutex> lock(g_fallbackMutex);
		if (g_fallbackCtx == ctx)
			g_fallbackCtx = nullptr;
	}

	DialogTrampoline(ctx, list.data(), ctx->selectedFilter);
}

static void CancelFallback(DialogContext *ctx) {
	const char *noList[1] = { nullptr };
	{
		std::lock_guard<std::mutex> lock(g_fallbackMutex);
		if (g_fallbackCtx == ctx)
			g_fallbackCtx = nullptr;
	}
	DialogTrampoline(ctx, noList, ctx->selectedFilter);
}

static void RenderShortcutButton(const char *label, const char *path,
	DialogContext& ctx)
{
	if (!path || !*path)
		return;

	if (ImGui::Button(label)) {
		SetFallbackDirectory(ctx, path);
	}
	ImGui::SameLine();
}

// Check the current choice. Returns the paths to complete with, or none after
// recording an error, asking to replace a file or entering a typed folder.
static std::vector<std::string> SubmitFallback(DialogContext *ctx) {
	std::vector<std::string> paths;
	if (ctx->mode == DialogMode::SaveFile) {
		std::string name = ctx->fileName;
		if (!name.empty()) {
			if (name.find_first_of("/\\") != std::string::npos
				|| name == "." || name == "..") {
				ctx->fileError = "Enter a file name without a path.";
			} else {
				if (name.find_last_of('.') == std::string::npos) {
					std::string ext = FirstFilterExtension(*ctx);
					if (!ext.empty())
						name += "." + ext;
				}
				const std::string path = JoinPath(ctx->currentDir, name);
				SDL_PathInfo info;
				if (SDL_GetPathInfo(path.c_str(), &info)) {
					if (info.type == SDL_PATHTYPE_FILE) {
						ctx->replacePath = path;
					} else {
						ctx->fileError = "Choose a file name, not a folder.";
					}
				} else {
					paths.push_back(path);
				}
			}
		}
	} else if (ctx->mode == DialogMode::OpenFile && !ctx->fileName.empty()) {
		const std::string path = JoinPath(ctx->currentDir, ctx->fileName);
		SDL_PathInfo info;
		if (SDL_GetPathInfo(path.c_str(), &info)) {
			if (info.type == SDL_PATHTYPE_DIRECTORY)
				SetFallbackDirectory(*ctx, path);
			else if (info.type == SDL_PATHTYPE_FILE)
				paths.push_back(path);
			else
				ctx->fileError = "Choose a regular file.";
		} else {
			ctx->fileError = "File not found in this folder.";
		}
	} else {
		for (const FallbackEntry& e : ctx->entries) {
			if (e.selected)
				paths.push_back(e.path);
		}
	}
	return paths;
}

// Gaming Mode version of the picker: full-screen, sized for touch and
// navigable with a gamepad.
static void RenderGamingFallback(DialogContext *ctx, const char *popupName,
	const char *title)
{
	if (!BeginMobileDialogScreen(g_mobileState, popupName, title, true))
		return;

	const bool appearing = ImGui::IsWindowAppearing();
	const float buttonH = ATTouchDp(ATTouch::kButtonHeightNormal);
	const float chipH = ATTouchDp(44.0f);
	const ImGuiStyle& style = ImGui::GetStyle();

	auto finish = [&](std::vector<std::string> paths) {
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		if (paths.empty())
			CancelFallback(ctx);
		else
			CompleteFallback(ctx, std::move(paths));
	};

	if (!ctx->replacePath.empty()) {
		ATUIConfirmOptions options;
		options.message = "This file already exists. Replace it?";
		options.confirmLabel = "Replace";
		options.cancelLabel = "Keep editing";
		options.destructive = true;
		switch (RenderMobileDialogChoices(options, !appearing)) {
		case MobileDialogChoice::Confirm:
			finish({ ctx->replacePath });
			return;
		case MobileDialogChoice::Cancel:
			ctx->replacePath.clear();
			break;
		default:
			break;
		}
		ImGui::EndPopup();
		return;
	}

	if (!appearing && MobileDialogBackPressed()) {
		finish({});
		return;
	}

#ifdef __ANDROID__
	// Files appear as soon as access is granted, without reopening.
	const bool storageAllowed = ATAndroid_HasStoragePermission();
	if (storageAllowed != ctx->storageAllowed) {
		ctx->storageAllowed = storageAllowed;
		ctx->needsRefresh = true;
	}
#endif
	if (ctx->needsRefresh)
		RefreshFallbackEntries(*ctx);

	const bool focusEntries = ctx->focusEntries && !appearing;
	if (ctx->focusEntries)
		ImGui::SetNextWindowScroll(ImVec2(0, 0));
	ctx->focusEntries = false;

	bool submit = false;
	std::string openPath;
	std::string enterPath;

	// Everything but the title and the buttons scrolls, so the list stays
	// usable in landscape.
	ImGui::BeginChild("##content",
		ImVec2(0, -buttonH - style.ItemSpacing.y), ImGuiChildFlags_NavFlattened);
	ATTouchDragScroll();

	// Text fields tall enough to tap.
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
		ImVec2(ATTouchDp(12.0f), ATTouchDp(12.0f)));
	const float right = ImGui::GetCursorScreenPos().x
		+ ImGui::GetContentRegionAvail().x;
	auto wrapFor = [&](float width) {
		if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
			ImGui::SameLine();
	};
	auto chip = [&](const char *label, bool active = false) {
		const float width = ImGui::CalcTextSize(label, nullptr, true).x
			+ ATTouchDp(32.0f);
		wrapFor(width);
		return ATTouchButton(label, ImVec2(width, chipH),
			active ? ATTouchButtonStyle::Accent : ATTouchButtonStyle::Neutral);
	};

#ifdef __ANDROID__
	if (!storageAllowed) {
		ImGui::TextWrapped("To list files in shared folders, Altirra needs "
			"the \"All files access\" permission.");
		if (ATTouchButton("Open Settings to Grant Access",
			ImVec2(-1, buttonH), ATTouchButtonStyle::Danger, ICON_MD_SETTINGS))
			ATAndroid_OpenManageStorageSettings();
	}
#endif

	if (ctx->mode != DialogMode::OpenFolder) {
		char nameBuf[1024];
		snprintf(nameBuf, sizeof nameBuf, "%s", ctx->fileName.c_str());
		ImGui::TextUnformatted("File name");
		ImGui::SetNextItemWidth(-1);
		submit = ATTouchInputTextWithHintScrollAware("##filename",
			ctx->mode == DialogMode::SaveFile ? "Enter a file name"
				: "Select a file or enter its name",
			nameBuf, sizeof nameBuf, ImGuiInputTextFlags_EnterReturnsTrue);
		if (ImGui::IsItemEdited()) {
			ctx->fileName = nameBuf;
			ctx->fileError.clear();
			if (ctx->mode == DialogMode::OpenFile) {
				for (FallbackEntry& entry : ctx->entries)
					entry.selected = false;
			}
		}
		if (!ctx->fileError.empty()) {
			ImGui::PushStyleColor(ImGuiCol_Text,
				ATMobileCol(ATMobileGetPalette().danger));
			ImGui::TextWrapped("%s", ctx->fileError.c_str());
			ImGui::PopStyleColor();
		}
	}

	char pathBuf[4096];
	snprintf(pathBuf, sizeof pathBuf, "%s", ctx->editDir.c_str());
	ImGui::TextUnformatted("Folder");
	ImGui::SetNextItemWidth(-1);
	if (ATTouchInputTextWithHintScrollAware("##path", "Folder path", pathBuf,
		sizeof pathBuf, ImGuiInputTextFlags_EnterReturnsTrue))
	{
		SDL_PathInfo info;
		if (SDL_GetPathInfo(pathBuf, &info)
			&& info.type == SDL_PATHTYPE_DIRECTORY)
			enterPath = pathBuf;
		else
			ctx->directoryError = "Folder not found. Check the path and try again.";
	} else if (ImGui::IsItemEdited()) {
		ctx->editDir = pathBuf;
		ctx->directoryError.clear();
	}
	if (!ctx->directoryError.empty()) {
		ImGui::PushStyleColor(ImGuiCol_Text,
			ATMobileCol(ATMobileGetPalette().danger));
		ImGui::TextWrapped("%s", ctx->directoryError.c_str());
		ImGui::PopStyleColor();
	}

	if (focusEntries && ctx->entries.empty())
		ImGui::SetKeyboardFocusHere();
	if (ATTouchButton("Up", ImVec2(ATTouchDp(64.0f), chipH)))
		enterPath = ParentPath(ctx->currentDir);
#ifdef __ANDROID__
	const VDStringA downloads(ATAndroid_GetPublicDownloadsDir());
	if (!downloads.empty() && chip("Downloads"))
		enterPath = downloads.c_str();
	const auto& volumes = ATAndroid_GetStorageVolumes();
	for (size_t i = 0; i < volumes.size(); ++i) {
		ImGui::PushID((int)i);
		if (chip(volumes[i].removable ? volumes[i].label.c_str() : "Internal"))
			enterPath = volumes[i].path;
		ImGui::PopID();
	}
#else
	static constexpr struct { const char *label; SDL_Folder folder; } kFolders[] {
		{ "Home", SDL_FOLDER_HOME },
		{ "Downloads", SDL_FOLDER_DOWNLOADS },
		{ "Desktop", SDL_FOLDER_DESKTOP },
	};
	for (const auto& item : kFolders) {
		const char *path = SDL_GetUserFolder(item.folder);
		if (path && *path && chip(item.label))
			enterPath = path;
	}
#endif
#ifdef _WIN32
	// SDL lists the drives for an empty path.
	std::vector<std::string> drives;
	SDL_EnumerateDirectory("", [](void *ud, const char *, const char *name) {
		static_cast<std::vector<std::string> *>(ud)->emplace_back(name);
		return SDL_ENUM_CONTINUE;
	}, &drives);
	for (const std::string& drive : drives) {
		if (chip(drive.c_str()))
			enterPath = drive;
	}
#else
	if (chip("/"))
		enterPath = "/";
#endif
	if (chip("Refresh"))
		ctx->needsRefresh = true;
	if (chip("Hidden", ctx->showHidden)) {
		ctx->showHidden = !ctx->showHidden;
		ctx->needsRefresh = true;
	}

	static constexpr const char *kSortNames[] { "Name", "Modified", "Size" };
	for (int i = 0; i < 3; ++i) {
		const bool active = ctx->sortColumn == i;
		char label[48];
		snprintf(label, sizeof label, "%s%s###sort%d", kSortNames[i],
			!active ? "" : ctx->sortAscending ? " ^" : " v", i);
		if (chip(label, active)) {
			// As in the desktop table, dates and sizes start descending.
			ctx->sortAscending = active ? !ctx->sortAscending : i == 0;
			ctx->sortColumn = i;
			ctx->needsRefresh = true;
		}
	}

	// A popup list would take focus from this screen, so show every type.
	if (ctx->expandedFilters.size() > 1) {
		for (int i = 0; i < (int)ctx->expandedFilters.size(); ++i) {
			ImGui::PushID(0x100 + i);
			const char *name = ctx->expandedFilters[i].name;
			if (chip(name ? name : "Filter", ctx->selectedFilter == i)) {
				ctx->selectedFilter = i;
				ctx->needsRefresh = true;
			}
			ImGui::PopID();
		}
	}

	char searchBuf[256];
	snprintf(searchBuf, sizeof searchBuf, "%s", ctx->search.c_str());
	ImGui::SetNextItemWidth(-1);
	if (ATTouchInputTextWithHintScrollAware("##search", "Search this folder",
		searchBuf, sizeof searchBuf))
	{
		ctx->search = searchBuf;
		ctx->needsRefresh = true;
	}
	ImGui::PopStyleVar();
	ImGui::Separator();

	if (ctx->entries.empty() && ctx->directoryError.empty())
		ATTouchMutedText(!ctx->search.empty() ? "No names match your search."
			: ctx->mode == DialogMode::OpenFolder ? "No folders here."
			: "No files to show in this folder.");

	const bool chooseFolders = ctx->mode == DialogMode::OpenFolder && ctx->allowMany;
	bool first = true;
	for (FallbackEntry& entry : ctx->entries) {
		const bool isDir = entry.info.type == SDL_PATHTYPE_DIRECTORY;
		ImGui::PushID(entry.path.c_str());
		if (focusEntries && first)
			ImGui::SetKeyboardFocusHere();
		first = false;

		// Opening a folder and choosing it are separate actions here: touch
		// has no double-click.
		if (chooseFolders) {
			if (ATTouchButton(entry.selected ? "Selected###choose" : "Select###choose",
				ImVec2(-1, chipH), entry.selected ? ATTouchButtonStyle::Accent
					: ATTouchButtonStyle::Neutral))
				entry.selected = !entry.selected;
		}

		std::string detail = FormatTime(entry.info.modify_time);
		if (!isDir) {
			if (!detail.empty())
				detail += "   ";
			detail += FormatSize((uint64_t)entry.info.size);
		}
		const std::string label = isDir ? "[DIR] " + entry.name : entry.name;
		if (ATTouchListItem(label.c_str(), detail.empty() ? nullptr : detail.c_str(),
			entry.selected, isDir))
		{
			if (isDir) {
				enterPath = entry.path;
			} else if (ctx->mode == DialogMode::SaveFile) {
				ctx->fileName = entry.name;
				ctx->fileError.clear();
			} else if (ctx->allowMany) {
				entry.selected = !entry.selected;
				ctx->fileName.clear();
				ctx->fileError.clear();
			} else {
				openPath = entry.path;
			}
		}
		ImGui::PopID();
	}
	ATTouchEndDragScroll();
	ImGui::EndChild();

	const bool hasSelection = std::any_of(ctx->entries.begin(),
		ctx->entries.end(), [](const FallbackEntry& entry) {
			return entry.selected;
		});
	const float buttonW = (ImGui::GetContentRegionAvail().x
		- style.ItemSpacing.x) * 0.5f;
	const bool cancel = ATTouchButton("Cancel", ImVec2(buttonW, buttonH));
	ImGui::SameLine();
	const bool currentFolder = ctx->mode == DialogMode::OpenFolder && !hasSelection;
	ImGui::BeginDisabled(ctx->mode != DialogMode::OpenFolder
		&& ctx->fileName.empty() && !hasSelection);
	submit |= ATTouchButton(currentFolder ? "Select This Folder"
		: ctx->mode == DialogMode::OpenFolder ? "Select Folders"
		: ctx->mode == DialogMode::SaveFile ? "Save" : "Open",
		ImVec2(buttonW, buttonH), ATTouchButtonStyle::Accent);
	ImGui::EndDisabled();

	if (cancel) {
		finish({});
		return;
	}
	if (!openPath.empty()) {
		finish({ openPath });
		return;
	}
	if (!enterPath.empty()) {
		SetFallbackDirectory(*ctx, enterPath);
	} else if (submit) {
		std::vector<std::string> paths;
		if (currentFolder)
			paths.push_back(ctx->currentDir);
		else
			paths = SubmitFallback(ctx);
		if (!paths.empty()) {
			finish(std::move(paths));
			return;
		}
	}
	ImGui::EndPopup();
}

void ATUIRenderFileDialogFallback() {
	DialogContext *ctx = nullptr;
	bool openNext = false;
	{
		std::lock_guard<std::mutex> lock(g_fallbackMutex);
		ctx = g_fallbackCtx;
		openNext = g_fallbackOpenNextFrame;
		g_fallbackOpenNextFrame = false;
	}

	if (!ctx)
		return;

	const char *title = ctx->mode == DialogMode::SaveFile ? "Save File"
		: ctx->mode == DialogMode::OpenFolder ? "Select Folder"
		: "Open File";
	char popupName[64];
	snprintf(popupName, sizeof popupName, "%s##ATFileDialogFallback",
		title);

	const bool gaming = ATUIIsGamingMode();
	// Focusing a Gaming Mode screen below closes popups above it. Reopen the
	// picker so that its request cannot be left waiting out of sight.
	if (openNext || (gaming && !ImGui::IsPopupOpen(popupName)))
		ImGui::OpenPopup(popupName);
	if (gaming) {
		RenderGamingFallback(ctx, popupName, title);
		return;
	}

	const ImGuiViewport *vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(
		std::min(880.0f, vp->WorkSize.x - 32.0f),
		std::min(620.0f, vp->WorkSize.y - 32.0f)),
		ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing,
		ImVec2(0.5f, 0.5f));

	bool popupOpen = true;
	if (!ImGui::BeginPopupModal(popupName,
		&popupOpen, ImGuiWindowFlags_NoSavedSettings))
		return;

	if (!popupOpen) {
		ImGui::EndPopup();
		CancelFallback(ctx);
		return;
	}
	if (ATUICheckEscClose()) {
		if (!ctx->replacePath.empty()) {
			ctx->replacePath.clear();
		} else {
			ImGui::EndPopup();
			CancelFallback(ctx);
			return;
		}
	}

	if (ctx->needsRefresh)
		RefreshFallbackEntries(*ctx);

	ImGui::TextUnformatted("Folder");
	if (ImGui::Button("Up")) {
		SetFallbackDirectory(*ctx, ParentPath(ctx->currentDir));
	}
	ImGui::SameLine();
	if (ImGui::Button("Refresh"))
		ctx->needsRefresh = true;
	ImGui::SameLine();

	ImGui::SetNextItemWidth(-1);
	char pathBuf[4096];
	snprintf(pathBuf, sizeof pathBuf, "%s", ctx->editDir.c_str());
	ImGuiInputTextFlags pathFlags = ImGuiInputTextFlags_EnterReturnsTrue;
	if (ImGui::InputText("##path", pathBuf, sizeof pathBuf,
		pathFlags))
	{
		ctx->editDir = pathBuf;
		SDL_PathInfo info;
		if (SDL_GetPathInfo(pathBuf, &info)
			&& info.type == SDL_PATHTYPE_DIRECTORY)
		{
			SetFallbackDirectory(*ctx, pathBuf);
		} else {
			ctx->directoryError = "Folder not found. Check the path and try again.";
		}
	} else if (ImGui::IsItemEdited()) {
		ctx->editDir = pathBuf;
		ctx->directoryError.clear();
	}
	if (!ctx->directoryError.empty()) {
		ImGui::PushStyleColor(ImGuiCol_Text, ATUIColorDangerText());
		ImGui::TextWrapped("%s", ctx->directoryError.c_str());
		ImGui::PopStyleColor();
	}

	const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME);
	const char *downloads = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
	const char *desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
	RenderShortcutButton("Home", home, *ctx);
	RenderShortcutButton("Downloads", downloads, *ctx);
	RenderShortcutButton("Desktop", desktop, *ctx);
	if (ImGui::Button("/")) {
		SetFallbackDirectory(*ctx, "/");
	}
	ImGui::SameLine();
	if (ImGui::Checkbox("Hidden", &ctx->showHidden))
		ctx->needsRefresh = true;

	// Search and file type get their own row, sized to the available
	// width so both remain accessible in a smaller window.
	const float searchWidth = ctx->expandedFilters.empty()
		? ImGui::GetContentRegionAvail().x
		: (ImGui::GetContentRegionAvail().x
			- ImGui::GetStyle().ItemSpacing.x) * 0.55f;
	ImGui::SetNextItemWidth(searchWidth);
	char searchBuf[256];
	snprintf(searchBuf, sizeof searchBuf, "%s", ctx->search.c_str());
	if (ImGui::InputTextWithHint("##search", "Search this folder", searchBuf,
		sizeof searchBuf))
	{
		ctx->search = searchBuf;
		ctx->needsRefresh = true;
	}

	if (!ctx->expandedFilters.empty()) {
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-1);
		const char *preview =
			ctx->expandedFilters[ctx->selectedFilter].name;
		if (ImGui::BeginCombo("##filter", preview ? preview : "Filter")) {
			for (int i = 0; i < (int)ctx->expandedFilters.size(); ++i) {
				bool selected = i == ctx->selectedFilter;
				if (ImGui::Selectable(ctx->expandedFilters[i].name,
					selected))
				{
					ctx->selectedFilter = i;
					ctx->needsRefresh = true;
				}
				if (selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
	}

	if (ctx->mode == DialogMode::OpenFolder) {
		if (ImGui::Button("Select This Folder")) {
			CompleteFallback(ctx, { ctx->currentDir });
			ImGui::EndPopup();
			return;
		}
	}

	const float footerH = ImGui::GetFrameHeightWithSpacing()
		+ ImGui::GetStyle().ItemSpacing.y
		+ (ctx->mode == DialogMode::OpenFolder ? 0.0f
			: ImGui::GetTextLineHeightWithSpacing()
				+ ImGui::GetFrameHeightWithSpacing())
		+ (ctx->replacePath.empty() && ctx->fileError.empty() ? 0.0f
			: ImGui::GetTextLineHeightWithSpacing());
	if (ImGui::BeginTable("##filetable", 3,
		ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
			| ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY
			| ImGuiTableFlags_Sortable,
		ImVec2(0, -footerH)))
	{
		ImGui::TableSetupColumn("Name",
			ImGuiTableColumnFlags_DefaultSort
				| ImGuiTableColumnFlags_PreferSortAscending);
		ImGui::TableSetupColumn("Modified",
			ImGuiTableColumnFlags_PreferSortDescending
				| ImGuiTableColumnFlags_WidthFixed, 150.0f);
		ImGui::TableSetupColumn("Size",
			ImGuiTableColumnFlags_PreferSortDescending
				| ImGuiTableColumnFlags_WidthFixed, 90.0f);
		ImGui::TableHeadersRow();
		if (ctx->entries.empty() && ctx->directoryError.empty()) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextDisabled(ctx->search.empty()
				? "No files to show in this folder."
				: "No names match your search.");
		}

		if (ImGuiTableSortSpecs *sorts = ImGui::TableGetSortSpecs()) {
			if (sorts->SpecsDirty && sorts->SpecsCount > 0) {
				const ImGuiTableColumnSortSpecs& spec = sorts->Specs[0];
				ctx->sortColumn = spec.ColumnIndex;
				ctx->sortAscending =
					spec.SortDirection == ImGuiSortDirection_Ascending;
				ctx->needsRefresh = true;
				sorts->SpecsDirty = false;
			}
		}

		for (FallbackEntry& e : ctx->entries) {
			const bool isDir = e.info.type == SDL_PATHTYPE_DIRECTORY;
			ImGui::PushID(e.path.c_str());
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			std::string label = isDir ? "[DIR] " + e.name : e.name;
			ImGuiSelectableFlags selFlags =
				ImGuiSelectableFlags_SpanAllColumns
				| ImGuiSelectableFlags_AllowDoubleClick;
				bool selected = e.selected;
				if (ImGui::Selectable(label.c_str(), selected, selFlags)) {
					if (isDir && (ctx->mode != DialogMode::OpenFolder
						|| ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)))
					{
						SetFallbackDirectory(*ctx, e.path);
					} else if (isDir && ctx->mode == DialogMode::OpenFolder) {
						if (!ctx->allowMany) {
							for (FallbackEntry& other : ctx->entries)
								other.selected = false;
						}
						e.selected = !selected;
					} else if (!isDir && ctx->mode == DialogMode::SaveFile) {
						ctx->fileName = e.name;
						ctx->fileError.clear();
						ctx->replacePath.clear();
					} else if (!isDir || ctx->mode == DialogMode::OpenFolder) {
					if (!ctx->allowMany) {
						for (FallbackEntry& other : ctx->entries)
							other.selected = false;
					}
						e.selected = !selected;
						if (ctx->mode == DialogMode::OpenFile) {
							ctx->fileName = ctx->allowMany || !e.selected
								? std::string() : e.name;
							ctx->fileError.clear();
						}
				}
			}
			if (!isDir && ctx->mode == DialogMode::OpenFile
				&& ImGui::IsItemHovered()
				&& ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			{
				CompleteFallback(ctx, { e.path });
				ImGui::PopID();
				ImGui::EndTable();
				ImGui::EndPopup();
				return;
			}
			ImGui::TableSetColumnIndex(1);
			const std::string timeStr = FormatTime(e.info.modify_time);
			ImGui::TextUnformatted(timeStr.c_str());
			ImGui::TableSetColumnIndex(2);
			if (!isDir) {
				const std::string sizeStr = FormatSize((uint64_t)e.info.size);
				ImGui::TextUnformatted(sizeStr.c_str());
			}
			ImGui::PopID();
		}
		ImGui::EndTable();
	}

	bool nameSubmitted = false;
	if (ctx->mode != DialogMode::OpenFolder) {
		ImGui::TextUnformatted("File name");
		char nameBuf[1024];
		snprintf(nameBuf, sizeof nameBuf, "%s", ctx->fileName.c_str());
		ImGui::SetNextItemWidth(-1);
		if (openNext && ctx->mode == DialogMode::SaveFile)
			ImGui::SetKeyboardFocusHere();
		nameSubmitted = ImGui::InputTextWithHint("##filename",
			ctx->mode == DialogMode::SaveFile ? "Enter a file name"
				: "Select a file or enter its name",
			nameBuf, sizeof nameBuf, ImGuiInputTextFlags_EnterReturnsTrue);
		if (ImGui::IsItemEdited()) {
			ctx->fileName = nameBuf;
			ctx->fileError.clear();
			ctx->replacePath.clear();
			if (ctx->mode == DialogMode::OpenFile) {
				for (FallbackEntry& entry : ctx->entries)
					entry.selected = false;
			}
		}
		if (!ctx->fileError.empty())
			ImGui::TextColored(ATUIColorDangerText(),
				"%s", ctx->fileError.c_str());
	}

	const float buttonWidth = 120.0f;
	const float buttonRowWidth = buttonWidth * 2.0f
		+ ImGui::GetStyle().ItemSpacing.x;
	if (!ctx->replacePath.empty()) {
		ImGui::TextWrapped("This file already exists. Replace it?");
		ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x
			- buttonRowWidth);
		if (ImGui::Button("Replace", ImVec2(buttonWidth, 0))) {
			CompleteFallback(ctx, { ctx->replacePath });
			ImGui::EndPopup();
			return;
		}
		ImGui::SameLine();
		if (ImGui::Button("Keep editing", ImVec2(buttonWidth, 0)))
			ctx->replacePath.clear();
		ImGui::EndPopup();
		return;
	}

	const char *primary = ctx->mode == DialogMode::SaveFile ? "Save"
		: ctx->mode == DialogMode::OpenFolder ? "Select Folder"
		: "Open";
	const bool hasSelection = std::any_of(ctx->entries.begin(),
		ctx->entries.end(), [](const FallbackEntry& entry) {
			return entry.selected;
		});
	const bool canSubmit = ctx->mode == DialogMode::OpenFolder
		|| !ctx->fileName.empty()
		|| (ctx->mode == DialogMode::OpenFile && hasSelection);
	ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x
		- buttonRowWidth);
	ImGui::BeginDisabled(!canSubmit);
	const bool primaryClicked = ImGui::Button(primary, ImVec2(buttonWidth, 0));
	ImGui::EndDisabled();
	if (nameSubmitted || primaryClicked) {
		std::vector<std::string> paths = SubmitFallback(ctx);
		if (!paths.empty()) {
			CompleteFallback(ctx, std::move(paths));
			ImGui::EndPopup();
			return;
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Cancel", ImVec2(buttonWidth, 0))) {
		CancelFallback(ctx);
		ImGui::EndPopup();
		return;
	}
	ImGui::EndPopup();
}

bool ATUIGetForceBuiltinFileDialog() {
	return g_ATCVForceNonNativeDialogs;
}

void ATUISetForceBuiltinFileDialog(bool enabled) {
	g_ATCVForceNonNativeDialogs = enabled;
}

#if defined(__EMSCRIPTEN__)

// ---------------------------------------------------------------------
// WebAssembly override for SDL file dialogs.
//
// On native desktops, ATUIShowOpenFileDialog forwards to
// SDL_ShowOpenFileDialog which in turn uses the OS-native picker.  In a
// browser the picker would open the user's real filesystem — but the
// emulator can only see its own virtual filesystem (IDBFS under
// /home/web_user), so a returned OS path would be unreachable.
//
// Under WASM we instead route every file dialog through the JS-side
// file manager overlay (wasm_index.html.in) in "pick mode".  The user
// browses the already-uploaded library, picks a file (or cancels), and
// JS calls back into C via ATWasmOnFilePicked with the VFS path.  The
// original DialogContext is kept alive the whole time so the caller's
// SDL-style callback fires with the correct userdata / filter index.
//
// Save dialogs reuse the same overlay but in "save" mode; JS prompts
// the user for a filename, produces a path under the appropriate
// category directory, and feeds it back through the same callback.
// ---------------------------------------------------------------------

namespace {
	// Map Altirra's fourcc dialog keys (e.g. 'load', 'disk', 'cass',
	// 'scrn') to the category id understood by the JS file manager.
	// Falls back to 'games' for unknown keys so the overlay still opens
	// in a reasonable place.
	const char *WasmCategoryForDialogKey(long nKey) {
		switch (nKey) {
			case 'load': return "games";       // File → Boot Image
			case 'imag': return "games";       // Open Image
			case 'disk': return "disks";       // Disk mount
			case 'cass': return "cassettes";   // Cassette mount
			case 'cart': return "cartridges";  // Cartridge
			case 'firm': return "firmware";    // Firmware
			case 'ROMI': return "firmware";    // Firmware Manager → Add...
			case 'scrn': return "screenshots"; // Save screenshot
			case 'vid ': return "screenshots"; // Save video
			case 'aud ': return "screenshots"; // Save audio
			case 'sap ': return "screenshots"; // Save SAP/VGM
			case 'stat': return "states";      // Save state
			default:     return "games";
		}
	}

	// Single in-flight WASM dialog (SDL3 guarantees at most one open
	// dialog at a time, and the JS picker is modal, so a global is safe).
	// Invoke the JS-side opener.  Declared with EM_JS so we can call it
	// from C without a stringified Runtime_run_script hop.  kind=0 means
	// open, kind=1 means save, and kind=2 means select a VFS folder.
	EM_JS(void, _altirra_wasm_open_picker,
	      (long nKey, const char *category, const char *filters, int kind), {
		if (typeof window.altirraOpenFilePicker === 'function') {
			window.altirraOpenFilePicker(
				nKey,
				UTF8ToString(category),
				UTF8ToString(filters),
				kind);
		}
	});

	// Join the dialog's filter list into a simple comma-separated string
	// the JS side can use to show which extensions are valid.
	VDStringA JoinFilterExtensions(const SDL_DialogFileFilter *filters,
	                               int nfilters) {
		VDStringA out;
		for (int i = 0; i < nfilters; ++i) {
			if (!filters[i].pattern) continue;
			if (!out.empty()) out += ';';
			out += filters[i].pattern;
		}
		return out;
	}
}

// Called from JS when the user picks a file in the overlay, or cancels.
// vfsPath == nullptr OR empty string → cancellation.
extern "C" EMSCRIPTEN_KEEPALIVE
void ATWasmOnFilePicked(const char *vfsPath) {
	const bool cancelled = !(vfsPath && *vfsPath);
	fprintf(stderr, "[wasm] ATWasmOnFilePicked: %s\n",
	        cancelled ? "<cancel>" : vfsPath);

	DialogContext *ctx = g_pPendingWasmDialog;
	g_pPendingWasmDialog = nullptr;
	if (!ctx) {
		fprintf(stderr, "[wasm] ATWasmOnFilePicked: no pending ctx, ignored\n");
		return;
	}

	// Fabricate an SDL-style (NULL-terminated) list so the existing
	// trampoline / callback logic works unchanged.
	const char *chosenList[2] = { nullptr, nullptr };
	if (!cancelled)
		chosenList[0] = vfsPath;

	try {
		DialogTrampoline(ctx, chosenList, 0);
		fprintf(stderr, "[wasm] ATWasmOnFilePicked: trampoline returned\n");
	} catch (const std::exception& ex) {
		fprintf(stderr, "[wasm] ATWasmOnFilePicked: std::exception: %s\n", ex.what());
	} catch (...) {
		fprintf(stderr, "[wasm] ATWasmOnFilePicked: unknown exception\n");
	}
	// DialogTrampoline deletes ctx on its own.
}

void ATUIShowOpenFileDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const SDL_DialogFileFilter *filters,
	int nfilters,
	bool allow_many,
	const char *fallbackLocation,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::OpenFile;
	ctx->allowMany = allow_many;
	ExpandFilters(ctx, filters, nfilters);

	// Dismiss any stale pending picker — this should not normally
	// happen (SDL serialises dialogs), but if it does, fabricate a
	// cancellation for the previous caller before handing the picker
	// to the new one.
	if (g_pPendingWasmDialog) {
		DialogContext *stale = g_pPendingWasmDialog;
		g_pPendingWasmDialog = nullptr;
		const char *noList[1] = { nullptr };
		DialogTrampoline(stale, noList, 0);
	}

	g_pPendingWasmDialog = owned.release();

	const VDStringA exts = JoinFilterExtensions(
		ctx->expandedFilters.data(),
		(int)ctx->expandedFilters.size());

	_altirra_wasm_open_picker(nKey,
		WasmCategoryForDialogKey(nKey),
		exts.c_str(),
		0);
}

void ATUIShowSaveFileDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const SDL_DialogFileFilter *filters,
	int nfilters,
	const char *fallbackLocation,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::SaveFile;
	ExpandFilters(ctx, filters, nfilters);

	if (g_pPendingWasmDialog) {
		DialogContext *stale = g_pPendingWasmDialog;
		g_pPendingWasmDialog = nullptr;
		const char *noList[1] = { nullptr };
		DialogTrampoline(stale, noList, 0);
	}

	g_pPendingWasmDialog = owned.release();

	const VDStringA exts = JoinFilterExtensions(
		ctx->expandedFilters.data(),
		(int)ctx->expandedFilters.size());

	_altirra_wasm_open_picker(nKey,
		WasmCategoryForDialogKey(nKey),
		exts.c_str(),
		1);
}

void ATUIShowOpenFolderDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const char *fallbackLocation,
	bool allow_many,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::OpenFolder;
	ctx->allowMany = allow_many;

	if (g_pPendingWasmDialog) {
		DialogContext *stale = g_pPendingWasmDialog;
		g_pPendingWasmDialog = nullptr;
		const char *noList[1] = { nullptr };
		DialogTrampoline(stale, noList, 0);
	}

	g_pPendingWasmDialog = owned.release();
	_altirra_wasm_open_picker(nKey,
		WasmCategoryForDialogKey(nKey), "", 2);
}

#else // !__EMSCRIPTEN__

// Gaming Mode must work with touch or a gamepad, which desktop file dialogs
// do not. Android's own document picker is full-screen and can read files
// without storage access, so keep it; only its missing folder picker falls
// back to ours, through SDL's error.
static bool UseBuiltinPicker() {
#ifndef __ANDROID__
	if (ATUIIsGamingMode())
		return true;
#endif
	return ATUIGetForceBuiltinFileDialog();
}

void ATUIShowOpenFileDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const SDL_DialogFileFilter *filters,
	int nfilters,
	bool allow_many,
	const char *fallbackLocation,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::OpenFile;
	ctx->allowMany = allow_many;
	ExpandFilters(ctx, filters, nfilters);
	const char *defLoc = ctx->defaultLocationUtf8.empty() ? nullptr : ctx->defaultLocationUtf8.c_str();

	if (UseBuiltinPicker()) {
		QueueFallback(std::move(owned));
		return;
	}

	SDL_ShowOpenFileDialog(DialogTrampoline, ctx, window,
		ctx->expandedFilters.data(), nfilters, defLoc, allow_many);
	owned.release();
}

void ATUIShowSaveFileDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const SDL_DialogFileFilter *filters,
	int nfilters,
	const char *fallbackLocation,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::SaveFile;
	ExpandFilters(ctx, filters, nfilters);
	const char *defLoc = ctx->defaultLocationUtf8.empty() ? nullptr : ctx->defaultLocationUtf8.c_str();

	if (UseBuiltinPicker()) {
		QueueFallback(std::move(owned));
		return;
	}

	SDL_ShowSaveFileDialog(DialogTrampoline, ctx, window,
		ctx->expandedFilters.data(), nfilters, defLoc);
	owned.release();
}

void ATUIShowOpenFolderDialog(
	long nKey,
	SDL_DialogFileCallback callback,
	void *userdata,
	SDL_Window *window,
	const char *fallbackLocation,
	bool allow_many,
	bool notifyCancellation)
{
	std::unique_ptr<DialogContext> owned(MakeContext(nKey, callback, userdata, fallbackLocation));
	DialogContext *ctx = owned.get();
	if (!ctx) return;
	ctx->notifyCancellation = notifyCancellation;
	ctx->mode = DialogMode::OpenFolder;
	ctx->allowMany = allow_many;
	const char *defLoc = ctx->defaultLocationUtf8.empty()
		? nullptr : ctx->defaultLocationUtf8.c_str();

	if (UseBuiltinPicker()) {
		QueueFallback(std::move(owned));
		return;
	}

	SDL_ShowOpenFolderDialog(DialogTrampoline, ctx, window, defLoc,
		allow_many);
	owned.release();
}

#endif // __EMSCRIPTEN__

bool ATUIIsFileDialogPaused() {
	return g_dialogSuspended;
}

bool ATUIIsFileDialogResumePending() {
	return g_dialogSuspended && !g_sim.IsPaused()
		&& (g_dialogWasRunning || g_sim.IsRunning());
}

// Called after deferred actions and debugger commands, before advancing.
// Keep one render pass after completion: several tools consume their file
// results during rendering rather than through the deferred-action queue.
bool ATUIPollFileDialogPause(bool fileBrowserOpen) {
	if (fileBrowserOpen && !g_dialogSuspended) {
		g_dialogWasRunning = g_sim.IsRunning();
		g_dialogSuspended = true;
	}
	if (!g_dialogSuspended)
		return false;

	// A load/boot action or an explicit Run command can request resume.
	// Honour it after releasing the picker, without advancing during it.
	if (g_sim.IsRunning())
		g_dialogWasRunning = true;

	if (g_dialogCount.load() || fileBrowserOpen) {
		g_dialogCompletionSeen = false;
		g_sim.Suspend();
		return true;
	}

	if (!g_dialogCompletionSeen) {
		g_dialogCompletionSeen = true;
		g_sim.Suspend();
		return true;
	}

	g_dialogSuspended = false;
	// An explicit user pause made while the picker was open takes priority.
	if (g_dialogWasRunning && !g_sim.IsPaused())
		g_sim.Resume();
	return false;
}
