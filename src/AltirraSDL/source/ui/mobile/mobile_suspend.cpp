//	AltirraSDL - Mobile game checkpoints and process recovery.

#include <stdafx.h>
#include <SDL3/SDL.h>
#ifndef __EMSCRIPTEN__
#include <chrono>
#include <future>
#endif
#include <vd2/system/hash.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <vd2/system/error.h>
#include <vd2/system/text.h>
#include <vd2/system/registry.h>
#include <vd2/system/zip.h>
#include <at/atcore/media.h>
#include <at/atio/cartridgeimage.h>
#include <at/atio/cartridgetypes.h>
#include <at/atio/image.h>
#include <at/atio/savestate.h>

#include "cartridge.h"
#include "cassette.h"
#include "disk.h"
#include "diskinterface.h"
#include "settings.h"
#include "simulator.h"
#include "ui_main.h"
#include "ui/core/ui_media_session.h"
#include "ui/dialogs/ui_profile_services.h"
#include "ui/gamelibrary/game_library.h"
#include "mobile_internal.h"
#include "buildinfo.h"

extern ATUIState g_uiState;
extern bool ATRegistryFlushToDiskChecked();

namespace {

constexpr char kResumeKey[] = "Mobile\\Game Checkpoints";
constexpr char kStartupGame[] = "Startup game";
constexpr char kUpdateGame[] = "Update game";
constexpr char kUpdateCommit[] = "Update from commit";
// Game that was open when the app last entered the background.
constexpr char kBackgroundGame[] = "Background game";
// Set while startup opens a game, so a checkpoint that crashes the app is
// not opened automatically again.
constexpr char kOpeningGame[] = "Opening game";

constexpr Uint64 kStartupRestoreSettleMs = 3000;
bool s_startupRestorePending = false;
Uint64 s_startupRestoreDeadline = 0;

bool IsUpdateGame(const VDStringW &game) {
	VDRegistryAppKey root(kResumeKey, false);
	VDStringW updateGame;
	return !game.empty() && root.getString(kUpdateGame, updateGame)
		&& updateGame == game;
}

#ifndef __EMSCRIPTEN__
ATMobileCheckpointInfo s_preparedCheckpoint;
std::future<vdrefptr<IATSaveStateImage2>> s_checkpointJob;

vdrefptr<IATSaveStateImage2> TakePreparedCheckpoint(const VDStringW &path) {
	if (!s_checkpointJob.valid() || s_preparedCheckpoint.path != path)
		return {};

	try {
		auto image = s_checkpointJob.get();
		SDL_PathInfo info{};
		if (image && SDL_GetPathInfo(VDTextWToU8(path).c_str(), &info)
			&& info.type == SDL_PATHTYPE_FILE
			&& info.modify_time == s_preparedCheckpoint.modifiedTime) {
			SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
				"Altirra: using checkpoint decoded during update check");
			return image;
		}
	} catch (...) {
		// Preparation is optional. The normal load reports an error if
		// the checkpoint still cannot be read.
	}
	return {};
}
#endif

VDStringA CheckpointKeyName(const VDStringW &game) {
	VDStringA name;
	name.sprintf("%08x", VDHashString32(game.c_str()));
	return name;
}

VDStringW CheckpointPath(const VDStringW &game, int slot) {
	VDStringW path = MobileGameSavePath(game);
	if (path.empty())
		return {};
	path.append_sprintf(L".resume-%08x-%d.atstate2", VDHashString32(game.c_str()), slot);
	return path;
}

int ActiveSlot(const VDRegistryKey &gameKey, const VDStringW &game) {
	VDStringW identity;
	if (!gameKey.getString("Game", identity) || identity != game)
		return -1;
	return gameKey.getEnumInt("Active slot", 2, -1);
}

VDStringA SlotKeyName(int slot) {
	VDStringA name;
	name.sprintf("Slot %d", slot);
	return name;
}

void SaveMounts(VDRegistryKey &key, ATSimulator &sim) {
	for (int i = 0; i < 15; ++i) {
		auto &disk = sim.GetDiskInterface(i);
		VDStringA name;
		name.sprintf("Disk %d", i);
		VDRegistryKey drive(key, name.c_str(), true);
		drive.setBool("Enabled", sim.GetDiskDrive(i).IsEnabled());
		drive.setInt("Write mode", disk.GetWriteMode());
		if (disk.IsDirty() && (disk.GetWriteMode() & kATMediaWriteMode_AutoFlush))
			disk.Flush();
		if (disk.IsDiskLoaded() && (!*disk.GetPath() || disk.IsDirty()))
			throw MyError("Save the changes to disk D%d before saving a checkpoint.", i + 1);
		drive.setString("Path", disk.IsDiskLoaded() ? disk.GetPath() : L"");
	}

	for (int i = 0; i < 2; ++i) {
		auto *cart = sim.GetCartridge(i);
		VDStringA name;
		name.sprintf("Cartridge %d", i);
		VDRegistryKey slot(key, name.c_str(), true);
		slot.setString("Path", cart ? cart->GetPath() : L"");
		slot.setInt("Mapper", cart ? cart->GetMode() : 0);
	}

	auto &tape = sim.GetCassette();
	if (tape.IsLoaded() && (!*tape.GetPath() || tape.IsImageDirty()))
		throw MyError("Save the tape before saving a checkpoint.");
	key.setString("Tape", tape.IsLoaded() ? tape.GetPath() : L"");
	key.setInt("Tape position", tape.GetSamplePos());
	key.setBool("Tape play", tape.IsPlayEnabled());
	key.setBool("Tape record", tape.IsRecordEnabled());
	key.setBool("Tape paused", tape.IsPaused());
}

void RestoreMounts(VDRegistryKey &key, ATSimulator &sim) {
	for (int i = 0; i < 15; ++i) {
		VDStringA name;
		name.sprintf("Disk %d", i);
		VDRegistryKey drive(key, name.c_str(), false);
		VDStringW path;
		drive.getString("Path", path);
		auto &disk = sim.GetDiskInterface(i);
		disk.UnloadDisk();
		auto writeMode = static_cast<ATMediaWriteMode>(
			drive.getInt("Write mode") & kATMediaWriteMode_All);
		if (!path.empty()) {
			ATImageLoadContext ctx{};
			ctx.mLoadType = kATImageType_Disk;
			ctx.mLoadIndex = i;
			if (!sim.Load(path.c_str(), writeMode, &ctx))
				throw MyError("Could not restore disk D%d.", i + 1);
		}
		disk.SetWriteMode(writeMode);
		sim.GetDiskDrive(i).SetEnabled(drive.getBool("Enabled"));
	}

	for (int i = 0; i < 2; ++i) {
		VDStringA name;
		name.sprintf("Cartridge %d", i);
		VDRegistryKey slot(key, name.c_str(), false);
		VDStringW path;
		slot.getString("Path", path);
		ATCartLoadContext ctx{};
		ctx.mCartMapper = slot.getInt("Mapper");
		if (!path.empty()) {
			if (!sim.LoadCartridge(i, path.c_str(), &ctx))
				throw MyError("Could not restore cartridge %d.", i + 1);
		} else if (i == 0 && ctx.mCartMapper == kATCartridgeMode_SuperCharger3D)
			sim.LoadNewCartridge(kATCartridgeMode_SuperCharger3D);
		else if (i == 0 && sim.GetHardwareMode() == kATHardwareMode_5200)
			sim.LoadCartridge5200Default();
		else
			sim.UnloadCartridge(i);
	}

	auto &tape = sim.GetCassette();
	tape.Unload();
	VDStringW tapePath;
	key.getString("Tape", tapePath);
	if (!tapePath.empty()) {
		ATImageLoadContext ctx{};
		ctx.mLoadType = kATImageType_Tape;
		if (!sim.Load(tapePath.c_str(), kATMediaWriteMode_VRW, &ctx))
			throw MyError("Could not restore the cassette tape.");
		tape.Stop();
		tape.SeekToBitPos(static_cast<uint32>(key.getInt("Tape position")));
		if (key.getBool("Tape record"))
			tape.Record();
		else if (key.getBool("Tape play"))
			tape.Play();
		tape.SetPaused(key.getBool("Tape paused"));
	}
}

} // namespace

void SaveMobileStateAtomically(ATSimulator &sim, const VDStringW &path,
	const VDStringW &temporaryPath)
{
	sim.SaveState(temporaryPath.c_str(), ATSimulator::SnapshotThumbnail::Display);
	if (!SDL_RenamePath(VDTextWToU8(temporaryPath).c_str(),
		VDTextWToU8(path).c_str())) {
		MyError error("Could not replace the save state: %s", SDL_GetError());
		VDRemoveFile(temporaryPath.c_str());
		throw error;
	}
}

VDStringW ATMobileUI_GetStartupGame() {
	VDRegistryAppKey root(kResumeKey, false);
	VDStringW game;
	root.getString(kStartupGame, game);
	return game;
}

bool ATMobileUI_HasCheckpoint(const VDStringW &game,
	ATMobileCheckpointInfo *checkpoint)
{
	if (game.empty())
		return false;
	VDRegistryAppKey root(kResumeKey, false);
	VDRegistryKey gameKey(root, CheckpointKeyName(game).c_str(), false);
	const int slot = ActiveSlot(gameKey, game);
	if (slot < 0)
		return false;
	VDStringW path = CheckpointPath(game, slot);
	SDL_PathInfo info{};
	if (!SDL_GetPathInfo(VDTextWToU8(path).c_str(), &info)
		|| info.type != SDL_PATHTYPE_FILE)
		return false;
	if (checkpoint)
		*checkpoint = {std::move(path), info.modify_time};
	return true;
}

void ATMobileUI_PrepareStartupCheckpoint(const ATMobileUIState &mobileState, bool force) {
#ifndef __EMSCRIPTEN__
	if (s_checkpointJob.valid())
		return;

	const auto game = ATMobileUI_GetStartupGame();
	if (!mobileState.autoRestoreOnStart && !mobileState.recoverSession
		&& !(force && IsUpdateGame(game)))
		return;
	if (!ATMobileUI_HasCheckpoint(game, &s_preparedCheckpoint))
		return;

	try {
		s_checkpointJob = std::async(std::launch::async,
			[path = s_preparedCheckpoint.path] {
				// Decode the archive into snapshot data only. Media mounts,
				// profile changes and simulator restore stay on the main thread.
				VDFileStream file(path.c_str(),
					nsVDFile::kRead | nsVDFile::kDenyNone | nsVDFile::kOpenExisting);
				VDZipArchive zip;
				zip.Init(&file);
				vdrefptr<IATSaveStateImage2> image;
				ATReadSaveState2(zip, L"savestate.json", ~image);
				return image;
			});
	} catch (...) {
		// A failed worker launch leaves the regular restore path available.
	}
#else
	(void)mobileState;
	(void)force;
#endif
}

void ATMobileUI_DiscardStartupPreparation([[maybe_unused]] bool wait) {
#ifndef __EMSCRIPTEN__
	if (!s_checkpointJob.valid())
		return;
	if (wait || s_checkpointJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		s_checkpointJob = {};
#endif
}

VDStringW ATMobileUI_GetSuspendStatePath() {
	const auto &game = ATGetLastBootMediaPathSDL3();
	if (game.empty())
		return {};
	VDRegistryAppKey root(kResumeKey, false);
	VDRegistryKey gameKey(root, CheckpointKeyName(game).c_str(), false);
	const int slot = ActiveSlot(gameKey, game);
	return slot < 0 ? VDStringW() : CheckpointPath(game, slot);
}

bool ATMobileUI_ClearSuspendState() {
	VDRegistryAppKey root(kResumeKey, true);
	VDStringW previous;
	if (!root.getString(kStartupGame, previous) || previous.empty())
		return true;
	root.removeValue(kStartupGame);
	if (ATRegistryFlushToDiskChecked())
		return true;
	root.setString(kStartupGame, previous.c_str());
	return false;
}

static bool SaveCheckpoint(ATSimulator &sim, const ATMobileUIState &mobileState,
	bool selectForStartup, std::string *error)
{
	const VDStringW game = ATGetLastBootMediaPathSDL3();
	if (!mobileState.gameLoaded || game.empty())
		return true;

	VDStringW temporaryPath;
	try {
		VDRegistryAppKey root(kResumeKey, true);
		VDRegistryKey gameKey(root, CheckpointKeyName(game).c_str(), true);
		VDStringW previousGame;
		gameKey.getString("Game", previousGame);
		if (!previousGame.empty() && previousGame != game)
			throw MyError("This game's checkpoint slot is already in use.");
		VDStringW previousStartup;
		if (selectForStartup) {
			root.getString(kStartupGame, previousStartup);
			// Keep the checkpoint even when the file is absent. Only
			// select it for startup if the source is available or was
			// already selected, so removal stays effective after save.
			selectForStartup = previousStartup == game
				|| ATGameMediaSourceAvailable(game.c_str());
		}
		const int previous = ActiveSlot(gameKey, game);
		const int slot = previous == 0 ? 1 : 0;
		const VDStringW path = CheckpointPath(game, slot);
		if (path.empty())
			throw MyError("Could not create the save directory.");

		// The inactive slot can be replaced without damaging the checkpoint
		// referenced by the last successful registry flush.
		VDRegistryKey slotKey(gameKey, SlotKeyName(slot).c_str(), true);
		SaveMounts(slotKey, sim);
		slotKey.setInt("Profile", ATSettingsGetCurrentProfileId());
		slotKey.setInt("Hardware", sim.GetHardwareMode());
		slotKey.setInt("Game profile", ATUIGetGameProfileMarker());
		slotKey.setBool("Temporary profile", ATSettingsGetTemporaryProfileMode());
		slotKey.setBool("Bootstrap profile", ATSettingsGetBootstrapProfileMode());
		slotKey.setBool("Paused", MobileSessionWasPaused(sim, mobileState));
		temporaryPath = MobileGameSavePath(game);
		temporaryPath += L".resume.tmp";
		SaveMobileStateAtomically(sim, path, temporaryPath);

		gameKey.setString("Game", game.c_str());
		gameKey.setInt("Active slot", slot);
		if (selectForStartup)
			root.setString(kStartupGame, game.c_str());
		if (!ATRegistryFlushToDiskChecked()) {
			gameKey.setInt("Active slot", previous);
			if (selectForStartup)
				root.setString(kStartupGame, previousStartup.c_str());
			throw MyError("Could not publish the game checkpoint.");
		}
		return true;
	} catch (const MyError &e) {
		if (error)
			*error = e.c_str();
		SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Altirra checkpoint: %s", e.c_str());
	} catch (...) {
		if (error)
			*error = "Could not save the game checkpoint.";
	}
	return false;
}

bool ATMobileUI_SaveSuspendState(ATSimulator &sim,
	const ATMobileUIState &mobileState, std::string *error) {
	return SaveCheckpoint(sim, mobileState, true, error);
}

bool ATMobileUI_SaveSwitchCheckpoint(ATSimulator &sim,
	const ATMobileUIState &mobileState, std::string &error) {
	return SaveCheckpoint(sim, mobileState, false, &error);
}

bool ATMobileUI_ContinueGame(ATSimulator &sim, ATMobileUIState &mobileState,
	const VDStringW &game, bool startup, std::string &error)
{
	VDRegistryAppKey root(kResumeKey, false);
	VDRegistryKey gameKey(root, CheckpointKeyName(game).c_str(), false);
	const int slot = ActiveSlot(gameKey, game);
	if (slot < 0 || !VDDoesPathExist(CheckpointPath(game, slot).c_str())) {
		error = "There is no checkpoint for this game.";
		return false;
	}
	if (!ATGameMediaSourceAvailable(game.c_str())) {
		error = "The game file is unavailable. Reconnect it to continue.\n\n";
		error += ATGameMediaSourceLabel(game).c_str();
		return false;
	}

	VDRegistryKey slotKey(gameKey, SlotKeyName(slot).c_str(), false);
	ATUIMediaSessionBackup backup;
	if (!backup.Capture(sim, g_uiState, error))
		return false;
	const uint32 gameProfile = slotKey.getInt("Game profile", kATProfileId_Invalid);
	try {
		const uint32 profile = slotKey.getInt("Profile", kATProfileId_Invalid);
		if (!ATSettingsIsValidProfile(profile))
			throw MyError("The game's settings profile is unavailable.");
		sim.Pause();
		ATSettingsLoadProfile(profile, static_cast<ATSettingsCategory>(
			kATSettingsCategory_All & ~kATSettingsCategory_MountedImages));
		sim.SetHardwareMode(static_cast<ATHardwareMode>(slotKey.getInt("Hardware")));
		RestoreMounts(slotKey, sim);
		ATStateLoadContext stateContext{};
		ATImageLoadContext ctx{};
		ctx.mpStateLoadContext = &stateContext;
		const VDStringW path = CheckpointPath(game, slot);
		vdrefptr<IATSaveStateImage2> prepared;
#ifndef __EMSCRIPTEN__
		if (startup)
			prepared = TakePreparedCheckpoint(path);
#endif
		const bool loaded = prepared
			? sim.Load(path.c_str(), path.c_str(), prepared, kATMediaWriteMode_RO, &ctx)
			: sim.Load(path.c_str(), kATMediaWriteMode_RO, &ctx);
		if (!loaded) {
			if (stateContext.mbKernelMismatchDetected)
				throw MyError("The firmware required by this checkpoint is unavailable.");
			throw MyError("Could not load the game checkpoint.");
		}
	} catch (const MyError &e) {
		error = e.c_str();
	} catch (...) {
		error = "Could not load the game checkpoint.";
	}
	if (!error.empty()) {
		std::string rollbackError;
		if (!backup.Restore(rollbackError))
			error += " " + rollbackError;
		return false;
	}

	backup.Discard();
	ATSettingsSetTemporaryProfileMode(slotKey.getBool("Temporary profile"));
	ATSettingsSetBootstrapProfileMode(slotKey.getBool("Bootstrap profile"));
	ATUIRestoreGameProfileMarker(gameProfile);
	if (slotKey.getBool("Paused"))
		sim.Pause();
	else
		sim.Resume();
	ATSetLastBootMediaPathSDL3(game);
	if (mobileState.IsPauseMenuScreen())
		g_uiState.showVirtualKeyboard = false;
	mobileState.gameLoaded = true;
	mobileState.currentScreen = ATMobileUIScreen::None;
	if (startup)
		GameBrowser_SetCurrentGame(game);
	else {
		GameBrowser_OnBootedGame(game);
		VDRegistryAppKey active(kResumeKey, true);
		active.setString(kStartupGame, game.c_str());
		ATRegistryFlushToDiskChecked();
	}
	return true;
}

bool ATMobileUI_PrepareUpdateRecovery(ATSimulator &sim,
	const ATMobileUIState &mobileState)
{
	VDRegistryAppKey root(kResumeKey, true);
	root.removeValue(kUpdateGame);
	root.setString(kUpdateCommit, ALTIRRA_BUILD_COMMIT_FULL);
	const VDStringW game = ATGetLastBootMediaPathSDL3();
	if (mobileState.gameLoaded && !game.empty()) {
		if (!ATMobileUI_SaveSuspendState(sim, mobileState))
			return false;
		root.setString(kUpdateGame, game.c_str());
	} else if (mobileState.autoRestoreOnStart || mobileState.recoverSession) {
		const auto startupGame = ATMobileUI_GetStartupGame();
		if (ATMobileUI_HasCheckpoint(startupGame))
			root.setString(kUpdateGame, startupGame.c_str());
	}
	return ATRegistryFlushToDiskChecked();
}

bool ATMobileUI_RestoreSuspendState(ATSimulator &sim,
	ATMobileUIState &mobileState, bool force)
{
	const VDStringW game = ATMobileUI_GetStartupGame();
	const bool open = mobileState.autoRestoreOnStart || mobileState.recoverSession
		|| (force && IsUpdateGame(game));
	VDRegistryAppKey root(kResumeKey, true);
	bool changed = root.removeValue(kUpdateGame);
	VDStringW interrupted;
	if (!s_startupRestorePending) {
		root.getString(kOpeningGame, interrupted);
		changed |= root.removeValue(kOpeningGame);
	}
	if (!open || game.empty()) {
		if (changed)
			ATRegistryFlushToDiskChecked();
		return false;
	}
	if (interrupted == game) {
		ATRegistryFlushToDiskChecked();
		ATMobileUI_ShowInfoModal("Last game not opened",
			"Altirra closed unexpectedly while opening it. "
			"Choose Continue last game to try again, or start it fresh.");
		return false;
	}
#ifndef __EMSCRIPTEN__
	// Publish this before loading. It stays behind if the load or the first
	// seconds of play crash. Browser storage is flushed later, so there it
	// could not record a crash.
	root.setString(kOpeningGame, game.c_str());
	s_startupRestorePending = true;
	s_startupRestoreDeadline = 0;
#endif
	ATRegistryFlushToDiskChecked();

	std::string error;
	if (ATMobileUI_ContinueGame(sim, mobileState, game, true, error)) {
		s_startupRestoreDeadline = SDL_GetTicks() + kStartupRestoreSettleMs;
		return true;
	}
	ATMobileUI_SettleStartupRestore(true);
	if (!ATUIConfirmUnavailableGame(game))
		ATMobileUI_ShowInfoModal("Could not continue", error.c_str());
	return false;
}

void ATMobileUI_SettleStartupRestore(bool now) {
	if (!s_startupRestorePending || (!now
		&& (!s_startupRestoreDeadline || SDL_GetTicks() < s_startupRestoreDeadline)))
		return;
	s_startupRestorePending = false;
	VDRegistryAppKey root(kResumeKey, true);
	if (root.removeValue(kOpeningGame))
		ATRegistryFlushToDiskChecked();
}

void ATMobileUI_NoteBackgroundSession(const ATMobileUIState &mobileState) {
	// Leaving again before startup has reopened the game must not cancel it.
	if (mobileState.recoverSession)
		return;
	VDRegistryAppKey root(kResumeKey, true);
	const VDStringW game = mobileState.gameLoaded
		? ATGetLastBootMediaPathSDL3() : VDStringW();
	VDStringW previous;
	root.getString(kBackgroundGame, previous);
	if (previous == game)
		return;
	if (game.empty())
		root.removeValue(kBackgroundGame);
	else
		root.setString(kBackgroundGame, game.c_str());
	ATRegistryFlushToDiskChecked();
}

bool ATMobileUI_WasPlayingInBackground() {
	const VDStringW game = ATMobileUI_GetStartupGame();
	VDRegistryAppKey root(kResumeKey, false);
	VDStringW background;
	return !game.empty() && root.getString(kBackgroundGame, background)
		&& background == game;
}

bool ATMobileUI_UpdateWasInstalled() {
	// Android starts an updated app without arguments. The build that asked
	// for the update is no longer running once the update is installed.
	VDRegistryAppKey root(kResumeKey, false);
	VDStringA commit;
	VDStringW game;
	return root.getString(kUpdateGame, game) && !game.empty()
		&& root.getString(kUpdateCommit, commit) && !commit.empty()
		&& commit != ALTIRRA_BUILD_COMMIT_FULL;
}
