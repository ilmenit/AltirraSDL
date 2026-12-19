#include <stdafx.h>

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <cctype>
#include <iterator>
#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <vector>

#include "firmwaremanager.h"
#include "firmwaredetect.h"
#include "libretro/libretro.h"
#include "version.h"

#include "at/atio/cartridgeimage.h"
#include "at/atio/cartridgetypes.h"
#include "at/atio/diskimage.h"
#include "constants.h"
#include "cpu.h"
#include "devicemanager.h"
#include "diskinterface.h"
#include "gtia.h"
#include "inputdefs.h"
#include "inputmanager.h"
#include "inputmap.h"
#include "memorymanager.h"
#include "settings.h"
#include "simulator.h"
#include "savestateio.h"
#include "libretro_common.h"
#include "libretro_log.h"
#include "libretro_video.h"
#include "libretro_vkbd.h"
#include "uiaccessors.h"
#include "uikeyboard.h"
#include <at/ataudio/audiooutput.h>
#include <at/ataudio/pokey.h>
#include <at/atcore/device.h>
#include <at/atio/atfs.h>
#include <at/atio/image.h>
#include <at/atcore/configvar.h>
#include <at/atcore/constants.h>
#include <at/atcore/media.h>
#include <at/atcore/propertyset.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <at/atnetworksockets/nativesockets.h>
#include <vd2/Kasumi/pixmaputils.h>
#include <vd2/VDDisplay/display.h>
#include <vd2/system/registry.h>
#include <vd2/system/text.h>
#include <vd2/system/zip.h>

class ATDeviceManager;
extern void ATRegistryLoadFromDisk();
extern void ATInitSaveStateDeserializer();
extern void ATRegisterDevices(ATDeviceManager& dm);
extern void ATRegisterDeviceXCmds(ATDeviceManager& dm);
extern void ATOptionsLoad();
extern bool ATLoadDefaultProfiles();
extern void ATInitDebugger();
extern void ATShutdownDebugger();
extern ATUIKeyboardOptions g_kbdOpts;
extern void ATLibretroSetAudioSink(size_t (*sink)(const sint16 *data, uint32 frames));
extern void ATSetConfigDirOverride(const char *path);
extern VDStringA ATGetConfigDir();

ATSimulator g_sim;

namespace {
static_assert(RETRO_NUM_CORE_OPTION_VALUES_MAX == 128);
static_assert(offsetof(retro_core_option_definition, values)
	== sizeof(const char *) * 3);
static_assert(offsetof(retro_core_option_v2_definition, values)
	== sizeof(const char *) * 6);
static_assert(sizeof(((retro_core_option_definition *)nullptr)->values)
	== sizeof(retro_core_option_value) * RETRO_NUM_CORE_OPTION_VALUES_MAX);
static_assert(sizeof(((retro_core_option_v2_definition *)nullptr)->values)
	== sizeof(retro_core_option_value) * RETRO_NUM_CORE_OPTION_VALUES_MAX);

retro_environment_t g_env = nullptr;
retro_video_refresh_t g_video = nullptr;
retro_audio_sample_t g_audioSample = nullptr;
retro_audio_sample_batch_t g_audioBatch = nullptr;
retro_input_poll_t g_inputPoll = nullptr;
retro_input_state_t g_inputState = nullptr;
retro_set_led_state_t g_setLedState = nullptr;
std::atomic<retro_usec_t> g_lastFrameTimeUsec { 0 };
std::atomic<bool> g_audioBufferActive { false };
std::atomic<unsigned> g_audioBufferOccupancy { 0 };
std::atomic<bool> g_audioUnderrunLikely { false };
unsigned g_controllerDevices[4] = {
	RETRO_DEVICE_JOYPAD,
	RETRO_DEVICE_JOYPAD,
	RETRO_DEVICE_NONE,
	RETRO_DEVICE_NONE
};

struct CoreState {
	bool simulatorInitialized = false;
	bool gameLoaded = false;
	IVDVideoDisplay *nullDisplay = nullptr;
	VDPixmapBuffer frameBuffer;
	std::vector<uint8_t> lastFrame;
	int lastFrameW = 0;
	int lastFrameH = 0;
	ptrdiff_t lastFramePitch = 0;
	unsigned reportedGeometryW = 0;
	unsigned reportedGeometryH = 0;
	float reportedGeometryAspect = 0.0f;
	ATVideoStandard lastStandard = kATVideoStandard_PAL;
	ATHardwareMode contentHardwareMode = kATHardwareMode_800XL;
	ATVideoStandard contentVideoStandard = kATVideoStandard_PAL;
	bool inputBitmasksSupported = false;
	bool buttonsHeld[4][9] {};
	uint32 buttonHeldCodes[4][9] {};
	bool padKeyHeld[6] {};
	unsigned padKeyHeldKeycodes[6] {};
	uint32 padKeyHeldInputCodes[6] {};
	uint8 padKeyHeldActions[6] {};
	bool mouseButtonsHeld[5] {};
	std::vector<uint32> keyboardHeldCodes;
	bool keyboardCallbackEventSeen = false;
	bool consoleHeld[3] {};
	bool keyboardConsoleHeld[3] {};
	uint8 vkbdConsolePulseFrames[3] {};
	uint8 vkbd5200PulseFrames[15] {};
	bool keyboardBreakHeld = false;
	bool resetCombosHeld[2] {};
	uint16 vkbdCloseSuppressMask = 0;
	std::array<uint8_t, 0x10000> systemRam {};
	bool systemRamValid = false;
	struct Cheat {
		bool enabled = false;
		uint16 address = 0;
		uint8 value = 0;
		std::string code;
	};
	std::vector<Cheat> cheats;
	std::vector<uint8_t> serializeCache;
	bool serializeCacheValid = false;
	size_t serializeFixedSize = 0;
	ATHardwareMode pendingHardwareMode = kATHardwareMode_800XL;
	ATMemoryMode pendingMemoryMode = kATMemoryMode_320K;
	ATVideoStandard pendingVideoStandard = kATVideoStandard_PAL;
	ATCPUMode pendingCPUMode = kATCPUMode_6502;
	uint32 pendingCPUSubCycles = 1;
	bool pendingBasicEnabled = false;
	bool pendingStereoPokeyEnabled = false;
	bool pendingVbxeEnabled = false;
	bool pendingCovoxEnabled = false;
	bool pendingSoundBoardEnabled = false;
	bool pendingRapidusEnabled = false;
	bool optionHardwarePending = true;
	bool optionMemoryPending = true;
	bool optionVideoPending = true;
	bool optionCpuPending = true;
	bool optionBasicPending = true;
	bool optionStereoPokeyPending = true;
	bool optionVbxePending = true;
	bool optionCovoxPending = true;
	bool optionSoundBoardPending = true;
	bool optionRapidusPending = true;
	VDStringA systemDirectory;
	VDStringA saveDirectory;
	VDStringA configDirectory;
	struct DiskEntry {
		std::string path;
		std::string label;
	};
	std::vector<DiskEntry> diskImages;
	unsigned diskIndex = 0;
	bool diskEjected = false;
	std::string mountedDiskOriginalPath;
	std::string mountedDiskSavePath;
	bool pendingInitialDiskValid = false;
	unsigned pendingInitialDiskIndex = 0;
	std::string pendingInitialDiskPath;
};

CoreState g_core;

void InvalidateSerializeCache();
void InitDefaultInputMaps();
void ReleaseInput();
void DoWarmReset();
void DoColdReset();
void RefreshSerializeFixedSize();
void RefreshSystemRam();
void ApplyEnabledCheats();
void RegisterInputDescriptors();
void UpdateCoreOptionVisibility();
void RegisterFrameTimeCallback();
void ClearDiskLeds();
bool OptionEquals(const char *key, const char *value);

constexpr const char *kValidExtensions =
	"atr|xfd|atx|atz|dcm|pro|arc|"
	"bin|rom|car|a52|hyb|"
	"xex|exe|obx|com|bas|"
	"cas|wav|flac|ogg|"
	"sap|vgm|vgz|"
	"zip|gz|"
	"altstate|atstate2|"
	"m3u";

constexpr unsigned kSubsystemCartDiskId = 1;
constexpr const char *kCartProgramExtensions =
	"bin|rom|car|a52|hyb|xex|exe|obx|com|bas";
constexpr uint32 kVkbd5200InputBase = kATInputCode_JoyButton0 + 32;

static const char kCoreLibraryName[] = "Altirra";
static const char kCoreLibraryVersion[] = AT_VERSION;

// Keep these metadata pointers out of compiler-generated pointer tables.
// RetroArch may query them during shutdown, after saving frontend state.
#if defined(_MSC_VER)
#define AT_LIBRETRO_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define AT_LIBRETRO_NOINLINE __attribute__((noinline))
#else
#define AT_LIBRETRO_NOINLINE
#endif

AT_LIBRETRO_NOINLINE const char *GetCoreLibraryName() {
	return kCoreLibraryName;
}

AT_LIBRETRO_NOINLINE const char *GetCoreLibraryVersion() {
	return kCoreLibraryVersion;
}

AT_LIBRETRO_NOINLINE const char *GetCoreValidExtensions() {
	return kValidExtensions;
}

constexpr uint8_t kStateMagic[8] = { 'A', 'L', 'T', 'R', 'L', 'R', 'S', 'T' };
constexpr uint32 kStateVersion = 1;
constexpr size_t kStateHeaderSize = 20;
constexpr size_t kStateFixedMaxSize = 64 * 1024 * 1024;
constexpr size_t kStateFixedSizeGranularity = 64 * 1024;
constexpr size_t kMaxCheats = 4096;
constexpr int kMaxAdvancePerFrame = 2000000;

double MasterClockForStandard(ATVideoStandard standard) {
	if (standard == kATVideoStandard_SECAM)
		return kATMasterClock_SECAM<double>;

	const bool hz50 =
		standard != kATVideoStandard_NTSC
		&& standard != kATVideoStandard_PAL60;
	return hz50 ? kATMasterClock_PAL<double> : kATMasterClock_NTSC<double>;
}

void UpdateAudioClockForStandard(ATVideoStandard standard) {
	if (IATAudioOutput *const audio = g_sim.GetAudioOutput())
		audio->SetCyclesPerSecond(MasterClockForStandard(standard), 1.0);
}

void QueryCoreDirectories() {
	if (!g_env)
		return;

	const char *dir = nullptr;
	if (g_env(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir && *dir)
		g_core.systemDirectory = dir;

	dir = nullptr;
	if (g_env(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir && *dir)
		g_core.saveDirectory = dir;

	if (!g_core.saveDirectory.empty()) {
		g_core.configDirectory = g_core.saveDirectory;
		if (!g_core.configDirectory.empty()
			&& g_core.configDirectory.back() != '/'
			&& g_core.configDirectory.back() != '\\')
		{
			g_core.configDirectory += '/';
		}
		g_core.configDirectory += "Altirra";

		ATSetConfigDirOverride(g_core.configDirectory.c_str());
	}
}

VDStringW U8PathToW(const VDStringA& path) {
	return VDTextU8ToW(VDStringSpanA(path.c_str()));
}

bool IsDirectoryPath(const VDStringW& path) {
	const uint32 attrs = VDFileGetAttributes(path.c_str());
	return attrs != kVDFileAttr_Invalid && (attrs & kVDFileAttr_Directory);
}

void AddUniqueDirectory(std::vector<VDStringW>& dirs, const VDStringW& dir) {
	if (dir.empty() || !IsDirectoryPath(dir))
		return;

	if (std::find_if(dirs.begin(), dirs.end(),
		[&](const VDStringW& existing) {
			return VDFileIsPathEqual(existing.c_str(), dir.c_str());
		}) == dirs.end())
	{
		dirs.push_back(dir);
	}
}

void RegisterDetectedFirmware(ATFirmwareManager& fwm,
	const VDStringW& filePath, const vdfastvector<uint8>& data)
{
	ATFirmwareInfo detInfo {};
	ATSpecificFirmwareType specificType = kATSpecificFirmwareType_None;
	sint32 knownFirmwareIndex = -1;

	if (ATFirmwareAutodetect(data.data(), (uint32)data.size(), detInfo,
		specificType, knownFirmwareIndex) != ATFirmwareDetection::SpecificImage)
	{
		return;
	}

	const uint64 id = ATGetFirmwareIdFromPath(filePath.c_str());
	ATFirmwareInfo existing {};
	if (!fwm.GetFirmwareInfo(id, existing)) {
		ATFirmwareInfo fw {};
		fw.mId = id;
		fw.mFlags = 0;
		fw.mbVisible = true;
		fw.mbAutoselect = true;
		fw.mName = detInfo.mName.empty()
			? VDStringW(VDFileSplitPath(filePath.c_str()))
			: detInfo.mName;
		fw.mPath = filePath;
		fw.mType = detInfo.mType;
		fwm.AddFirmware(fw);
	}

	if (!fwm.GetDefaultFirmware(detInfo.mType))
		fwm.SetDefaultFirmware(detInfo.mType, id);

	if (specificType != kATSpecificFirmwareType_None
		&& !fwm.GetSpecificFirmware(specificType))
	{
		fwm.SetSpecificFirmware(specificType, id);
	}
}

void ScanFirmwareDirectory(ATFirmwareManager& fwm, const VDStringW& dir) {
	VDStringW pattern = dir;
	if (!pattern.empty() && pattern.back() != L'/' && pattern.back() != L'\\')
		pattern += L'/';
	pattern += L"*.*";

	try {
		VDDirectoryIterator it(pattern.c_str());
		while (it.Next()) {
			if (it.IsDirectory())
				continue;

			if (it.GetAttributes() & (kVDFileAttr_System | kVDFileAttr_Hidden))
				continue;

			if (!ATFirmwareAutodetectCheckSize(it.GetSize()))
				continue;

			const VDStringW filePath = it.GetFullPath();
			try {
				VDFile f(filePath.c_str());
				const sint64 sz = f.size();
				if (sz <= 0 || sz > 16 * 1024 * 1024)
					continue;

				vdfastvector<uint8> data((size_t)sz);
				f.read(data.data(), (long)sz);
				f.close();

				RegisterDetectedFirmware(fwm, filePath, data);
			} catch(...) {
			}
		}
	} catch(...) {
	}
}

std::vector<VDStringW> GetRetroArchFirmwareDirectories();

void AddDetectedFirmwareInfo(vdvector<ATFirmwareInfo>& out,
	const VDStringW& filePath, const vdfastvector<uint8>& data)
{
	ATFirmwareInfo detInfo {};
	ATSpecificFirmwareType specificType = kATSpecificFirmwareType_None;
	sint32 knownFirmwareIndex = -1;

	if (ATFirmwareAutodetect(data.data(), (uint32)data.size(), detInfo,
		specificType, knownFirmwareIndex) != ATFirmwareDetection::SpecificImage)
	{
		return;
	}

	const uint64 id = ATGetFirmwareIdFromPath(filePath.c_str());
	if (std::find_if(out.begin(), out.end(),
		[id](const ATFirmwareInfo& info) { return info.mId == id; })
		!= out.end())
	{
		return;
	}

	ATFirmwareInfo fw {};
	fw.mId = id;
	fw.mFlags = detInfo.mFlags;
	fw.mbVisible = true;
	fw.mbAutoselect = false;
	fw.mName = detInfo.mName.empty()
		? VDStringW(VDFileSplitPath(filePath.c_str()))
		: detInfo.mName;
	fw.mPath = filePath;
	fw.mType = detInfo.mType;
	out.push_back(fw);
}

void CollectFirmwareDirectory(vdvector<ATFirmwareInfo>& out,
	const VDStringW& dir)
{
	VDStringW pattern = dir;
	if (!pattern.empty() && pattern.back() != L'/' && pattern.back() != L'\\')
		pattern += L'/';
	pattern += L"*.*";

	try {
		VDDirectoryIterator it(pattern.c_str());
		while (it.Next()) {
			if (it.IsDirectory())
				continue;

			if (it.GetAttributes() & (kVDFileAttr_System | kVDFileAttr_Hidden))
				continue;

			if (!ATFirmwareAutodetectCheckSize(it.GetSize()))
				continue;

			const VDStringW filePath = it.GetFullPath();
			try {
				VDFile f(filePath.c_str());
				const sint64 sz = f.size();
				if (sz <= 0 || sz > 16 * 1024 * 1024)
					continue;

				vdfastvector<uint8> data((size_t)sz);
				f.read(data.data(), (long)sz);
				f.close();

				AddDetectedFirmwareInfo(out, filePath, data);
			} catch(...) {
			}
		}
	} catch(...) {
	}
}

void CollectRetroArchFirmware(vdvector<ATFirmwareInfo>& out) {
	const std::vector<VDStringW> dirs = GetRetroArchFirmwareDirectories();
	for (const VDStringW& dir : dirs)
		CollectFirmwareDirectory(out, dir);
}

std::vector<VDStringW> GetRetroArchFirmwareDirectories() {
	std::vector<VDStringW> dirs;

	if (!g_core.systemDirectory.empty()) {
		VDStringW systemDir = U8PathToW(g_core.systemDirectory);
		AddUniqueDirectory(dirs, VDMakePath(systemDir.c_str(), L"Altirra"));
		AddUniqueDirectory(dirs, systemDir);
	}

	VDStringA configDirA = g_core.configDirectory.empty()
		? ATGetConfigDir()
		: g_core.configDirectory;
	VDStringW configDir = U8PathToW(configDirA);
	AddUniqueDirectory(dirs, VDMakePath(configDir.c_str(), L"firmware"));
	AddUniqueDirectory(dirs, configDir);

	return dirs;
}

void ScanRetroArchFirmwareDirectories(ATFirmwareManager& fwm) {
	const std::vector<VDStringW> dirs = GetRetroArchFirmwareDirectories();
	for (const VDStringW& dir : dirs)
		ScanFirmwareDirectory(fwm, dir);
}

void RegisterRetroArchFirmwareDirectories() {
	ATFirmwareManager *const fwm = g_sim.GetFirmwareManager();
	if (!fwm)
		return;

	ScanRetroArchFirmwareDirectories(*fwm);
}

std::string TrimLine(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r'
		|| s.back() == ' ' || s.back() == '\t'))
	{
		s.pop_back();
	}

	size_t first = 0;
	while (first < s.size() && (s[first] == ' ' || s[first] == '\t'))
		++first;

	if (first)
		s.erase(0, first);

	return s;
}

bool HasExtension(const char *path, const char *ext) {
	if (!path || !ext)
		return false;

	const char *dot = std::strrchr(path, '.');
	if (!dot || !*dot)
		return false;

	++dot;
	while (*dot && *ext) {
		const char a = *dot++;
		const char b = *ext++;
		const char la = (a >= 'A' && a <= 'Z') ? (char)(a + ('a' - 'A')) : a;
		const char lb = (b >= 'A' && b <= 'Z') ? (char)(b + ('a' - 'A')) : b;
		if (la != lb)
			return false;
	}

	return !*dot && !*ext;
}

bool IsDiskPath(const char *path) {
	static constexpr const char *kDiskExts[] = {
		"atr", "xfd", "atx", "atz", "dcm", "pro", "arc"
	};

	for (const char *ext : kDiskExts) {
		if (HasExtension(path, ext))
			return true;
	}

	return false;
}

bool IsRawCartridgePath(const char *path) {
	return HasExtension(path, "bin") || HasExtension(path, "rom");
}

ATCartridgeMode ParseCartMapperOverride() {
	if (OptionEquals("altirra_cart_mapper", "2k"))
		return kATCartridgeMode_2K;
	if (OptionEquals("altirra_cart_mapper", "4k"))
		return kATCartridgeMode_4K;
	if (OptionEquals("altirra_cart_mapper", "8k"))
		return kATCartridgeMode_8K;
	if (OptionEquals("altirra_cart_mapper", "16k"))
		return kATCartridgeMode_16K;
	if (OptionEquals("altirra_cart_mapper", "xegs_32k"))
		return kATCartridgeMode_XEGS_32K;
	if (OptionEquals("altirra_cart_mapper", "xegs_64k"))
		return kATCartridgeMode_XEGS_64K;
	if (OptionEquals("altirra_cart_mapper", "xegs_128k"))
		return kATCartridgeMode_XEGS_128K;
	if (OptionEquals("altirra_cart_mapper", "xegs_256k"))
		return kATCartridgeMode_XEGS_256K;
	if (OptionEquals("altirra_cart_mapper", "xegs_512k"))
		return kATCartridgeMode_XEGS_512K;
	if (OptionEquals("altirra_cart_mapper", "xegs_1m"))
		return kATCartridgeMode_XEGS_1M;
	if (OptionEquals("altirra_cart_mapper", "maxflash_128k"))
		return kATCartridgeMode_MaxFlash_128K;
	if (OptionEquals("altirra_cart_mapper", "maxflash_1m"))
		return kATCartridgeMode_MaxFlash_1024K;
	if (OptionEquals("altirra_cart_mapper", "megacart_128k"))
		return kATCartridgeMode_MegaCart_128K;
	if (OptionEquals("altirra_cart_mapper", "megacart_512k"))
		return kATCartridgeMode_MegaCart_512K;
	if (OptionEquals("altirra_cart_mapper", "megacart_1m"))
		return kATCartridgeMode_MegaCart_1M;
	if (OptionEquals("altirra_cart_mapper", "5200_4k"))
		return kATCartridgeMode_5200_4K;
	if (OptionEquals("altirra_cart_mapper", "5200_8k"))
		return kATCartridgeMode_5200_8K;
	if (OptionEquals("altirra_cart_mapper", "5200_16k"))
		return kATCartridgeMode_5200_16K_OneChip;
	if (OptionEquals("altirra_cart_mapper", "5200_32k"))
		return kATCartridgeMode_5200_32K;
	if (OptionEquals("altirra_cart_mapper", "oss_034m"))
		return kATCartridgeMode_OSS_034M;
	if (OptionEquals("altirra_cart_mapper", "oss_m091"))
		return kATCartridgeMode_OSS_M091;
	if (OptionEquals("altirra_cart_mapper", "williams_32k"))
		return kATCartridgeMode_Williams_32K;
	if (OptionEquals("altirra_cart_mapper", "williams_64k"))
		return kATCartridgeMode_Williams_64K;
	if (OptionEquals("altirra_cart_mapper", "db_32k"))
		return kATCartridgeMode_DB_32K;
	if (OptionEquals("altirra_cart_mapper", "atrax_128k"))
		return kATCartridgeMode_Atrax_128K;
	if (OptionEquals("altirra_cart_mapper", "sic_128k"))
		return kATCartridgeMode_SIC_128K;
	if (OptionEquals("altirra_cart_mapper", "sic_256k"))
		return kATCartridgeMode_SIC_256K;
	if (OptionEquals("altirra_cart_mapper", "blizzard_16k"))
		return kATCartridgeMode_Blizzard_16K;
	if (OptionEquals("altirra_cart_mapper", "blizzard_32k"))
		return kATCartridgeMode_Blizzard_32K;

	return kATCartridgeMode_None;
}

void ApplyCartMapperOverride(const char *path, ATImageLoadContext& ctx,
	ATCartLoadContext& cartCtx)
{
	if (!IsRawCartridgePath(path))
		return;

	const ATCartridgeMode mode = ParseCartMapperOverride();
	if (mode == kATCartridgeMode_None)
		return;

	cartCtx.mCartMapper = (int)mode;
	ctx.mpCartLoadContext = &cartCtx;
}

bool IsDiskControlReplacementPath(const std::string& path) {
	return path.empty()
		|| IsDiskPath(path.c_str())
		|| HasExtension(path.c_str(), "m3u");
}

ATHardwareMode DetectContentHardwareMode(const char *path) {
	if (HasExtension(path, "a52") || HasExtension(path, "hyb"))
		return kATHardwareMode_5200;

	if (HasExtension(path, "car")
		|| HasExtension(path, "bin")
		|| HasExtension(path, "rom"))
	{
		try {
			const VDStringW wpath = VDTextU8ToW(VDStringSpanA(path));
			vdrefptr<IATCartridgeImage> cart;
			if (ATLoadCartridgeImage(wpath.c_str(), ~cart)
				&& cart
				&& ATIsCartridge5200Mode(cart->GetMode()))
			{
				return kATHardwareMode_5200;
			}
		} catch(...) {
		}
	}

	return kATHardwareMode_800XL;
}

ATHardwareMode DetectContentHardwareModeWithOptions(const char *path) {
	const ATCartridgeMode forcedMode =
		IsRawCartridgePath(path) ? ParseCartMapperOverride() : kATCartridgeMode_None;
	if (forcedMode != kATCartridgeMode_None) {
		return ATIsCartridge5200Mode(forcedMode)
			? kATHardwareMode_5200
			: kATHardwareMode_800XL;
	}

	return DetectContentHardwareMode(path);
}

std::string GetPathLabel(const std::string& path) {
	const char *start = path.c_str();
	const char *slash = std::strrchr(start, '/');
	const char *backslash = std::strrchr(start, '\\');
	const char *leaf = slash && backslash
		? std::max(slash, backslash) + 1
		: slash ? slash + 1 : backslash ? backslash + 1 : start;

	const char *dot = std::strrchr(leaf, '.');
	if (dot && dot != leaf)
		return std::string(leaf, dot);

	return leaf;
}

uint64 HashPathForSave(const std::string& path) {
	uint64 h = 1469598103934665603ULL;
	for(unsigned char c : path) {
		if (c == '\\')
			c = '/';
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');

		h ^= c;
		h *= 1099511628211ULL;
	}
	return h;
}

std::string SanitizeSaveName(std::string s) {
	for(char& c : s) {
		const unsigned char ch = (unsigned char)c;
		if (!(ch >= 'a' && ch <= 'z')
			&& !(ch >= 'A' && ch <= 'Z')
			&& !(ch >= '0' && ch <= '9')
			&& c != '.'
			&& c != '-'
			&& c != '_')
		{
			c = '_';
		}
	}

	if (s.empty())
		s = "disk";
	return s;
}

const char *GetDiskImageFormatExtension(ATDiskImageFormat format) {
	switch(format) {
		case kATDiskImageFormat_ATR: return "atr";
		case kATDiskImageFormat_XFD: return "xfd";
		case kATDiskImageFormat_P2: return "pro";
		case kATDiskImageFormat_P3: return "pro";
		case kATDiskImageFormat_ATX: return "atx";
		case kATDiskImageFormat_DCM: return "dcm";
		default: return "atr";
	}
}

ATDiskImageFormat GetDiskImageFormatFromPath(const std::string& path) {
	if (HasExtension(path.c_str(), "atr")) return kATDiskImageFormat_ATR;
	if (HasExtension(path.c_str(), "xfd")) return kATDiskImageFormat_XFD;
	if (HasExtension(path.c_str(), "atx")) return kATDiskImageFormat_ATX;
	if (HasExtension(path.c_str(), "dcm")) return kATDiskImageFormat_DCM;
	if (HasExtension(path.c_str(), "pro")) return kATDiskImageFormat_P2;
	return kATDiskImageFormat_ATR;
}

std::string GetLibretroSaveRoot() {
	std::string root = g_core.saveDirectory.empty()
		? std::string(g_core.configDirectory.c_str())
		: std::string(g_core.saveDirectory.c_str());

	if (root.empty())
		root = ".";

	if (!root.empty() && root.back() != '/' && root.back() != '\\')
		root += '/';
	root += "Altirra/saves";
	return root;
}

bool EnsureDirectoryPath(const VDStringW& path) {
	if (path.empty())
		return false;

	try {
		VDStringW partial;
		const wchar_t *s = path.c_str();
		for(const wchar_t *p = s; *p; ++p) {
			if (*p != L'/' && *p != L'\\')
				continue;

			if (p == s)
				continue;
#ifdef _WIN32
			if (p == s + 2 && s[1] == L':')
				continue;
#endif
			partial.assign(s, p);
			if (!partial.empty()
				&& VDFileGetAttributes(partial.c_str()) == kVDFileAttr_Invalid)
			{
				VDCreateDirectory(partial.c_str());
			}
		}

		if (VDFileGetAttributes(path.c_str()) == kVDFileAttr_Invalid)
			VDCreateDirectory(path.c_str());
		return true;
	} catch(...) {
		return false;
	}
}

bool FileExists(const std::string& path) {
	if (path.empty())
		return false;

	try {
		const VDStringW wpath = VDTextU8ToW(VDStringSpanA(path.c_str()));
		return VDFileGetAttributes(wpath.c_str()) != kVDFileAttr_Invalid;
	} catch(...) {
		return false;
	}
}

std::string MakeDiskSavePath(const std::string& sourcePath,
	ATDiskImageFormat format) {
	std::string dir = GetLibretroSaveRoot();
	std::string name = SanitizeSaveName(GetPathLabel(sourcePath));
	char hash[32] {};
	std::snprintf(hash, sizeof hash, "-%016llx",
		(unsigned long long)HashPathForSave(sourcePath));

	if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
		dir += '/';
	dir += name;
	dir += hash;
	dir += '.';
	dir += GetDiskImageFormatExtension(format);
	return dir;
}

std::string ResolveRelativePath(const std::string& baseFile,
	const std::string& child)
{
	if (child.empty())
		return child;

	if (child[0] == '/' || child[0] == '\\')
		return child;

#ifdef _WIN32
	if (child.size() >= 2 && child[1] == ':')
		return child;
#endif

	const size_t slash = baseFile.find_last_of("/\\");
	if (slash == std::string::npos)
		return child;

	return baseFile.substr(0, slash + 1) + child;
}

bool PathsReferToSameFile(const std::string& a, const std::string& b) {
	if (a == b)
		return true;

	if (a.empty() || b.empty())
		return false;

	try {
		const VDStringW wa = VDTextU8ToW(VDStringSpanA(a.c_str()));
		const VDStringW wb = VDTextU8ToW(VDStringSpanA(b.c_str()));
		return VDFileIsPathEqual(wa.c_str(), wb.c_str());
	} catch(...) {
		return false;
	}
}

void ClearPendingInitialDisk() {
	g_core.pendingInitialDiskValid = false;
	g_core.pendingInitialDiskIndex = 0;
	g_core.pendingInitialDiskPath.clear();
}

void ApplyPendingInitialDiskSelection() {
	if (!g_core.pendingInitialDiskValid)
		return;

	if (g_core.pendingInitialDiskIndex < g_core.diskImages.size()
		&& PathsReferToSameFile(
			g_core.diskImages[g_core.pendingInitialDiskIndex].path,
			g_core.pendingInitialDiskPath))
	{
		g_core.diskIndex = g_core.pendingInitialDiskIndex;
	} else {
		g_core.diskIndex = 0;
	}

	ClearPendingInitialDisk();
}

bool SaveMountedDiskIfDirty() {
	if (!g_core.simulatorInitialized || g_core.mountedDiskOriginalPath.empty())
		return true;

	ATDiskInterface& diskIf = g_sim.GetDiskInterface(0);
	IATDiskImage *const image = diskIf.GetDiskImage();
	if (!image || !image->IsDirty())
		return true;

	if (image->IsDynamic()) {
		ATLibretroLog(RETRO_LOG_WARN,
			"dynamic disk image cannot be saved: %s\n",
			g_core.mountedDiskOriginalPath.c_str());
		return false;
	}

	ATDiskImageFormat format = image->GetImageFormat();
	if (format == kATDiskImageFormat_None)
		format = GetDiskImageFormatFromPath(g_core.mountedDiskOriginalPath);

	const std::string savePath = g_core.mountedDiskSavePath.empty()
		? MakeDiskSavePath(g_core.mountedDiskOriginalPath, format)
		: g_core.mountedDiskSavePath;

	if (!EnsureDirectoryPath(U8PathToW(VDStringA(GetLibretroSaveRoot().c_str())))) {
		ATLibretroLog(RETRO_LOG_WARN,
			"failed to create disk save directory\n");
		return false;
	}

	try {
		const VDStringW wsavePath = VDTextU8ToW(VDStringSpanA(savePath.c_str()));
		diskIf.SaveDiskAs(wsavePath.c_str(), format);
		diskIf.SetWriteMode(kATMediaWriteMode_VRWSafe);
		g_core.mountedDiskSavePath = savePath;
		return true;
	} catch(...) {
		ATLibretroLog(RETRO_LOG_WARN,
			"failed to save disk sidecar: %s\n",
			savePath.c_str());
		return false;
	}
}

void ClearMountedDiskTracking() {
	g_core.mountedDiskOriginalPath.clear();
	g_core.mountedDiskSavePath.clear();
}

void ClearLoadedContentState() {
	g_core.gameLoaded = false;
	g_core.serializeFixedSize = 0;
	InvalidateSerializeCache();
	g_core.lastFrame.clear();
	g_core.lastFrameW = 0;
	g_core.lastFrameH = 0;
	g_core.lastFramePitch = 0;
	g_core.systemRamValid = false;
	g_core.diskImages.clear();
	g_core.diskIndex = 0;
	g_core.diskEjected = false;
	g_core.contentHardwareMode = kATHardwareMode_800XL;
	g_core.contentVideoStandard = kATVideoStandard_PAL;
	UpdateCoreOptionVisibility();
	ClearMountedDiskTracking();
	ClearPendingInitialDisk();
	ATLibretroVkbdReset();
}

void CleanupAfterLoadFailure() {
	if (g_core.simulatorInitialized) {
		ReleaseInput();
		if (!SaveMountedDiskIfDirty()) {
			ATLibretroLog(RETRO_LOG_WARN,
				"disk sidecar save failed during load failure cleanup; changes may be lost\n");
		}
		g_sim.Pause();
		g_sim.UnloadAll();
	}

	ClearLoadedContentState();
}

bool IsDiskWriteOriginalEnabled() {
	return OptionEquals("altirra_disk_write_mode", "original_rw");
}

ATMediaWriteMode GetDiskMediaWriteMode() {
	return IsDiskWriteOriginalEnabled()
		? kATMediaWriteMode_RW
		: kATMediaWriteMode_VRWSafe;
}

std::string GetDiskLoadPath(const std::string& path,
	const std::string& savePath)
{
	if (!IsDiskWriteOriginalEnabled() && FileExists(savePath))
		return savePath;

	return path;
}

void TrackMountedDisk(const std::string& originalPath,
	const std::string& savePath)
{
	if (IsDiskWriteOriginalEnabled()) {
		ClearMountedDiskTracking();
		return;
	}

	g_core.mountedDiskOriginalPath = originalPath;
	g_core.mountedDiskSavePath = savePath;
}

bool ReadM3UDiskEntries(const char *path,
	std::vector<CoreState::DiskEntry>& entries)
{
	entries.clear();

	FILE *f = std::fopen(path, "rb");
	if (!f)
		return false;

	char line[4096];
	while (std::fgets(line, sizeof line, f)) {
		std::string s = TrimLine(line);
		if (s.empty() || s[0] == '#')
			continue;

		std::string resolved = ResolveRelativePath(path, s);
		if (!IsDiskPath(resolved.c_str())) {
			std::fclose(f);
			entries.clear();
			return false;
		}

		entries.push_back({ resolved, GetPathLabel(resolved) });
	}

	std::fclose(f);
	return !entries.empty();
}

bool LoadM3U(const char *path) {
	std::vector<CoreState::DiskEntry> entries;
	if (!ReadM3UDiskEntries(path, entries))
		return false;

	g_core.diskImages.swap(entries);
	g_core.diskIndex = 0;
	g_core.diskEjected = false;
	UpdateCoreOptionVisibility();
	return true;
}

bool MountDiskIndex(unsigned index) {
	if (!g_core.simulatorInitialized || index >= g_core.diskImages.size())
		return false;

	if (!SaveMountedDiskIfDirty())
		return false;
	ClearMountedDiskTracking();

	const std::string& path = g_core.diskImages[index].path;
	if (path.empty()) {
		g_sim.GetDiskInterface(0).UnloadDisk();
		return true;
	}

	ATImageLoadContext ctx {};
	ctx.mLoadIndex = 0;

	g_sim.GetDiskInterface(0).UnloadDisk();
	const ATDiskImageFormat sidecarFormat = GetDiskImageFormatFromPath(path);
	const std::string savePath = MakeDiskSavePath(path, sidecarFormat);
	const std::string loadPath = GetDiskLoadPath(path, savePath);

	try {
		const VDStringW wpath = VDTextU8ToW(VDStringSpanA(loadPath.c_str()));
		if (!g_sim.Load(wpath.c_str(), GetDiskMediaWriteMode(), &ctx))
			return false;
	} catch(...) {
		return false;
	}

	TrackMountedDisk(path, savePath);
	return true;
}

bool DiskSetEjectState(bool ejected) {
	if (!g_core.simulatorInitialized)
		return false;

	if (ejected) {
		if (!SaveMountedDiskIfDirty())
			return false;
		g_sim.GetDiskInterface(0).UnloadDisk();
		ClearMountedDiskTracking();
		g_core.diskEjected = true;
		RefreshSerializeFixedSize();
		return true;
	}

	if (g_core.diskImages.empty() || g_core.diskIndex >= g_core.diskImages.size()) {
		g_sim.GetDiskInterface(0).UnloadDisk();
		g_core.diskEjected = false;
		RefreshSerializeFixedSize();
		return true;
	}

	if (!MountDiskIndex(g_core.diskIndex))
		return false;

	g_core.diskEjected = false;
	RefreshSerializeFixedSize();
	return true;
}

bool DiskGetEjectState() {
	return g_core.diskEjected;
}

unsigned DiskGetImageIndex() {
	return g_core.diskIndex;
}

bool DiskSetImageIndex(unsigned index) {
	if (index >= g_core.diskImages.size()) {
		if (g_core.simulatorInitialized) {
			if (!SaveMountedDiskIfDirty())
				return false;
			g_sim.GetDiskInterface(0).UnloadDisk();
			ClearMountedDiskTracking();
		}

		g_core.diskIndex = index;
		RefreshSerializeFixedSize();
		return true;
	}

	if (!g_core.diskEjected && !MountDiskIndex(index))
		return false;

	g_core.diskIndex = index;
	RefreshSerializeFixedSize();
	return true;
}

unsigned DiskGetNumImages() {
	return (unsigned)g_core.diskImages.size();
}

bool DiskReplaceImageIndex(unsigned index, const retro_game_info *info) {
	if (!g_core.diskEjected)
		return false;

	if (index >= g_core.diskImages.size())
		return false;

	if (!info) {
		if (!SaveMountedDiskIfDirty())
			return false;
		g_core.diskImages.erase(g_core.diskImages.begin() + index);
		if (g_core.diskIndex > index)
			--g_core.diskIndex;
		else if (g_core.diskIndex >= g_core.diskImages.size())
			g_core.diskIndex = g_core.diskImages.empty()
				? 0
				: (unsigned)g_core.diskImages.size() - 1;

		RefreshSerializeFixedSize();
		UpdateCoreOptionVisibility();
		return true;
	}

	std::string path;
	if (info->path)
		path = info->path;

	if (!IsDiskControlReplacementPath(path))
		return false;

	std::vector<CoreState::DiskEntry> m3uEntries;
	if (HasExtension(path.c_str(), "m3u")
		&& !ReadM3UDiskEntries(path.c_str(), m3uEntries))
	{
		return false;
	}

	if (!SaveMountedDiskIfDirty())
		return false;

	if (!m3uEntries.empty()) {
		auto pos = g_core.diskImages.begin() + index;
		pos = g_core.diskImages.erase(pos);
		g_core.diskImages.insert(pos, m3uEntries.begin(), m3uEntries.end());
		if (g_core.diskIndex == index)
			g_core.diskIndex = index;
		else if (g_core.diskIndex > index)
			g_core.diskIndex += (unsigned)m3uEntries.size() - 1;
	} else {
		g_core.diskImages[index] = {
			path, path.empty() ? std::string() : GetPathLabel(path)
		};
	}

	RefreshSerializeFixedSize();
	UpdateCoreOptionVisibility();
	return true;
}

bool DiskAddImageIndex() {
	if (!g_core.diskEjected)
		return false;

	g_core.diskImages.push_back({});
	UpdateCoreOptionVisibility();
	return true;
}

bool DiskSetInitialImage(unsigned index, const char *path) {
	ClearPendingInitialDisk();

	if (!path || !*path)
		return true;

	g_core.pendingInitialDiskValid = true;
	g_core.pendingInitialDiskIndex = index;
	g_core.pendingInitialDiskPath = path;
	return true;
}

bool CopyDiskString(unsigned index, char *out, size_t len, bool label) {
	if (!out || !len)
		return false;

	if (index >= g_core.diskImages.size()) {
		*out = 0;
		return true;
	}

	const std::string& s = label
		? g_core.diskImages[index].label
		: g_core.diskImages[index].path;
	std::snprintf(out, len, "%s", s.c_str());
	return true;
}

bool DiskGetImagePath(unsigned index, char *path, size_t len) {
	return CopyDiskString(index, path, len, false);
}

bool DiskGetImageLabel(unsigned index, char *label, size_t len) {
	return CopyDiskString(index, label, len, true);
}

void RegisterDiskControl() {
	if (!g_env)
		return;

	static retro_disk_control_ext_callback callbacks {
		DiskSetEjectState,
		DiskGetEjectState,
		DiskGetImageIndex,
		DiskSetImageIndex,
		DiskGetNumImages,
		DiskReplaceImageIndex,
		DiskAddImageIndex,
		DiskSetInitialImage,
		DiskGetImagePath,
		DiskGetImageLabel,
	};

	g_env(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &callbacks);
}

static retro_core_option_v2_category kOptionCategories[] = {
	{ "system", "System", "Computer, memory, video standard, CPU, and BASIC options." },
	{ "hardware", "Hardware Add-ons", "Common expansion hardware options." },
	{ "media", "Media", "Disk and cassette acceleration options." },
	{ "video", "Video", "Artifacting and display output options." },
	{ "audio", "Audio", "Audio output and filtering options." },
	{ "input", "Input", "Controller type options." },
	{ nullptr, nullptr, nullptr },
};

struct CompactOptionDefinition {
	const char *key;
	const char *desc;
	const char *descCategorized;
	const char *info;
	const char *infoCategorized;
	const char *categoryKey;
	const retro_core_option_value *values;
	const char *defaultValue;
};

struct DynamicOptionValues {
	std::vector<std::string> values;
	std::vector<std::string> labels;
	std::vector<retro_core_option_value> optionValues;
	std::string legacyValue;
};

DynamicOptionValues g_osFirmwareValues;
DynamicOptionValues g_basicFirmwareValues;
DynamicOptionValues g_5200FirmwareValues;
std::vector<retro_variable> g_optionVariables;
std::vector<std::string> g_optionVariableStrings;

static const retro_core_option_value kSystemValues[] = {
	{ "auto", "Auto" },
	{ "800xl", "Atari 800XL" },
	{ "800", "Atari 800" },
	{ "1200xl", "Atari 1200XL" },
	{ "130xe", "Atari 130XE" },
	{ "xegs", "Atari XEGS" },
	{ "5200", "Atari 5200" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kMemoryValues[] = {
	{ "8K", "8K" },
	{ "16K", "16K" },
	{ "24K", "24K" },
	{ "32K", "32K" },
	{ "40K", "40K" },
	{ "48K", "48K" },
	{ "52K", "52K" },
	{ "64K", "64K" },
	{ "128K", "128K" },
	{ "256K", "256K" },
	{ "320K", "320K" },
	{ "320K_Compy", "320K Compy" },
	{ "576K", "576K" },
	{ "576K_Compy", "576K Compy" },
	{ "1088K", "1088K" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kVideoStandardValues[] = {
	{ "auto", "Auto" },
	{ "ntsc", "NTSC" },
	{ "pal", "PAL" },
	{ "secam", "SECAM" },
	{ "ntsc50", "NTSC 50Hz" },
	{ "pal60", "PAL 60Hz" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kAutoInternalFirmwareValues[] = {
	{ "auto", "Auto" },
	{ "internal", "Internal AltirraOS" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kAutoFirmwareValues[] = {
	{ "auto", "Auto" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kDisabledEnabledValues[] = {
	{ "disabled", "Disabled" },
	{ "enabled", "Enabled" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kEnabledDisabledValues[] = {
	{ "enabled", "Enabled" },
	{ "disabled", "Disabled" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kAutoEnabledDisabledValues[] = {
	{ "auto", "Auto" },
	{ "enabled", "Enabled" },
	{ "disabled", "Disabled" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kCPUValues[] = {
	{ "6502c", "6502C" },
	{ "65c02", "65C02" },
	{ "65c816_7mhz", "65C816 7MHz" },
	{ "65c816_21mhz", "65C816 21MHz" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kSioPatchValues[] = {
	{ "off", "Off" },
	{ "disk", "Disk" },
	{ "cassette", "Cassette" },
	{ "disk_and_cassette", "Disk and Cassette" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kArtifactingValues[] = {
	{ "none", "None" },
	{ "ntsc", "NTSC" },
	{ "ntschi", "NTSC High" },
	{ "pal", "PAL" },
	{ "palhi", "PAL High" },
	{ "auto", "Auto" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kPerformanceTierValues[] = {
	{ "quality", "Quality" },
	{ "performance", "Performance" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kDiskWriteModeValues[] = {
	{ "safe_sidecar", "Safe Sidecar" },
	{ "original_rw", "Write Original" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kCartMapperValues[] = {
	{ "auto", "Auto" },
	{ "2k", "2K" },
	{ "4k", "4K" },
	{ "8k", "8K" },
	{ "16k", "16K" },
	{ "xegs_32k", "XEGS 32K" },
	{ "xegs_64k", "XEGS 64K" },
	{ "xegs_128k", "XEGS 128K" },
	{ "xegs_256k", "XEGS 256K" },
	{ "xegs_512k", "XEGS 512K" },
	{ "xegs_1m", "XEGS 1M" },
	{ "maxflash_128k", "MaxFlash 128K" },
	{ "maxflash_1m", "MaxFlash 1M" },
	{ "megacart_128k", "MegaCart 128K" },
	{ "megacart_512k", "MegaCart 512K" },
	{ "megacart_1m", "MegaCart 1M" },
	{ "5200_4k", "5200 4K" },
	{ "5200_8k", "5200 8K" },
	{ "5200_16k", "5200 16K One Chip" },
	{ "5200_32k", "5200 32K" },
	{ "oss_034m", "OSS 034M" },
	{ "oss_m091", "OSS M091" },
	{ "williams_32k", "Williams 32K" },
	{ "williams_64k", "Williams 64K" },
	{ "db_32k", "DB 32K" },
	{ "atrax_128k", "Atrax 128K" },
	{ "sic_128k", "SIC 128K" },
	{ "sic_256k", "SIC 256K" },
	{ "blizzard_16k", "Blizzard 16K" },
	{ "blizzard_32k", "Blizzard 32K" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kOverscanValues[] = {
	{ "normal", "Normal" },
	{ "off", "Off" },
	{ "extended", "Extended" },
	{ "full", "Full" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kAspectValues[] = {
	{ "4_3", "4:3" },
	{ "pixel_perfect", "Pixel Perfect" },
	{ "square_pixels", "Square Pixels" },
	{ "ntsc_par", "NTSC PAR" },
	{ "pal_par", "PAL PAR" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kInputPort1Values[] = {
	{ "auto", "Auto" },
	{ "joystick", "Joystick" },
	{ "5200_controller", "5200 Controller" },
	{ "paddle_a", "Paddle A" },
	{ "paddle_b", "Paddle B" },
	{ "st_mouse", "ST Mouse" },
	{ "light_pen", "Light Pen" },
	{ "light_gun", "Light Gun" },
	{ "none", "None" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kInputPort2Values[] = {
	{ "none", "None" },
	{ "joystick", "Joystick" },
	{ "paddle_a", "Paddle A" },
	{ "paddle_b", "Paddle B" },
	{ "st_mouse", "ST Mouse" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kControlSchemeValues[] = {
	{ "auto", "Auto" },
	{ "common", "Joystick + Common Keys" },
	{ "joystick", "Joystick Only" },
	{ "flight", "Flight / Space Sim" },
	{ "adventure", "Keyboard-heavy / Adventure" },
	{ "5200", "5200" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kPadKeyValues[] = {
	{ "auto", "Auto" },
	{ "none", "None" },
	{ "space", "Space" },
	{ "return", "Return" },
	{ "escape", "Escape" },
	{ "backspace", "Backspace" },
	{ "tab", "Tab" },
	{ "help", "HELP" },
	{ "break", "BREAK" },
	{ "inverse", "Inverse/Fuji" },
	{ "clear", "Clear" },
	{ "warm_reset", "Warm Reset" },
	{ "cold_reset", "Cold Reset" },
	{ "0", "0" },
	{ "1", "1" },
	{ "2", "2" },
	{ "3", "3" },
	{ "4", "4" },
	{ "5", "5" },
	{ "6", "6" },
	{ "7", "7" },
	{ "8", "8" },
	{ "9", "9" },
	{ "a", "A" },
	{ "b", "B" },
	{ "c", "C" },
	{ "d", "D" },
	{ "e", "E" },
	{ "f", "F" },
	{ "g", "G" },
	{ "h", "H" },
	{ "i", "I" },
	{ "j", "J" },
	{ "k", "K" },
	{ "l", "L" },
	{ "m", "M" },
	{ "n", "N" },
	{ "o", "O" },
	{ "p", "P" },
	{ "q", "Q" },
	{ "r", "R" },
	{ "s", "S" },
	{ "t", "T" },
	{ "u", "U" },
	{ "v", "V" },
	{ "w", "W" },
	{ "x", "X" },
	{ "y", "Y" },
	{ "z", "Z" },
	{ "5200_0", "5200 0" },
	{ "5200_1", "5200 1" },
	{ "5200_2", "5200 2" },
	{ "5200_3", "5200 3" },
	{ "5200_4", "5200 4" },
	{ "5200_5", "5200 5" },
	{ "5200_6", "5200 6" },
	{ "5200_7", "5200 7" },
	{ "5200_8", "5200 8" },
	{ "5200_9", "5200 9" },
	{ "5200_star", "5200 *" },
	{ "5200_pound", "5200 #" },
	{ "5200_start", "5200 START" },
	{ "5200_pause", "5200 PAUSE" },
	{ "5200_reset", "5200 RESET" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kConsoleKeyValues[] = {
	{ "none", "None" },
	{ "f2", "F2" },
	{ "f3", "F3" },
	{ "f4", "F4" },
	{ "f5", "F5" },
	{ "f6", "F6" },
	{ "f8", "F8" },
	{ "f9", "F9" },
	{ "f10", "F10" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kVkbdToggleValues[] = {
	{ "r_l3_select_r2", "R, L3, or Select+R2" },
	{ "r", "R" },
	{ "l3", "L3" },
	{ "r3", "R3" },
	{ "select_r2", "Select+R2" },
	{ "none", "None" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kWarmResetComboValues[] = {
	{ "select_start", "Select+Start" },
	{ "select_r", "Select+R" },
	{ "start_r", "Start+R" },
	{ "none", "None" },
	{ nullptr, nullptr },
};

static const retro_core_option_value kColdResetComboValues[] = {
	{ "select_l", "Select+L" },
	{ "select_l2", "Select+L2" },
	{ "select_r", "Select+R" },
	{ "none", "None" },
	{ nullptr, nullptr },
};

static const CompactOptionDefinition kOptionSpecs[] = {
	{
		"altirra_system", "System", nullptr,
		"Selects the emulated Atari computer or console model. Auto switches "
		"to the Atari 5200 for .a52, .hyb, and headered 5200 cartridges.",
		nullptr, "system", kSystemValues, "auto"
	},
	{
		"altirra_memory", "Memory Size", nullptr,
		"Selects the RAM expansion mode.",
		nullptr, "system", kMemoryValues, "320K"
	},
	{
		"altirra_video_standard", "Video Standard", nullptr,
		"Selects the machine video timing standard. Auto uses NTSC for "
		"Atari 5200 content and PAL otherwise.",
		nullptr, "system", kVideoStandardValues, "auto"
	},
	{
		"altirra_basic", "BASIC", nullptr,
		"Enables or disables internal BASIC where supported.",
		nullptr, "system", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_os_firmware", "OS Firmware", nullptr,
		"Selects the Atari 8-bit OS ROM. Auto uses the normal Altirra "
		"firmware selection; Internal forces the matching AltirraOS ROM.",
		nullptr, "system", kAutoInternalFirmwareValues, "auto"
	},
	{
		"altirra_basic_firmware", "BASIC Firmware", nullptr,
		"Selects the BASIC ROM. Auto uses the normal Altirra firmware "
		"selection; Internal forces Altirra BASIC.",
		nullptr, "system", kAutoInternalFirmwareValues, "auto"
	},
	{
		"altirra_5200_bios", "5200 BIOS", nullptr,
		"Selects the Atari 5200 BIOS used in 5200 mode. Auto uses the "
		"normal Altirra firmware selection.",
		nullptr, "system", kAutoFirmwareValues, "auto"
	},
	{
		"altirra_cpu", "CPU", nullptr,
		"Selects the emulated CPU type and speed.",
		nullptr, "system", kCPUValues, "6502c"
	},
	{
		"altirra_illegal_instructions", "Illegal Instructions", nullptr,
		"Enables undocumented 6502 opcodes.",
		nullptr, "system", kEnabledDisabledValues, "enabled"
	},
	{
		"altirra_random_launch_delay", "Randomize Launch Delay", nullptr,
		"Adds a small random launch delay for directly loaded programs so hardware RNG state varies between runs.",
		nullptr, "system", kEnabledDisabledValues, "enabled"
	},
	{
		"altirra_randomize_exe_memory", "Randomize EXE Memory", nullptr,
		"Fills uninitialized RAM with random bytes before directly loaded programs start.",
		nullptr, "system", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_stereo_pokey", "Stereo POKEY", nullptr,
		"Enables a second POKEY for dual-chip stereo audio software.",
		nullptr, "hardware", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_vbxe", "VideoBoard XE (VBXE)", nullptr,
		"Enables VBXE 1.26 at the default $D6xx address range.",
		nullptr, "hardware", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_covox", "Covox", nullptr,
		"Enables a four-channel Covox DAC at $D600-D6FF.",
		nullptr, "hardware", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_soundboard", "SoundBoard", nullptr,
		"Enables SoundBoard 1.2 at the default $D2C0 base address.",
		nullptr, "hardware", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_rapidus", "Rapidus Accelerator", nullptr,
		"Enables the Rapidus accelerator device.",
		nullptr, "hardware", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_sio_patch", "SIO Patch", nullptr,
		"Controls disk and cassette SIO acceleration patches.",
		nullptr, "media", kSioPatchValues, "disk_and_cassette"
	},
	{
		"altirra_disk_write_mode", "Disk Write Mode", nullptr,
		"Selects how writable disk images are persisted. Safe Sidecar keeps "
		"the source image untouched and saves changed disks under RetroArch's "
		"save directory. Write Original writes through to the loaded disk image.",
		nullptr, "media", kDiskWriteModeValues, "safe_sidecar"
	},
	{
		"altirra_cart_mapper", "Raw Cartridge Mapper", nullptr,
		"Forces the mapper used for headerless .bin/.rom cartridges. Auto "
		"keeps Altirra's size-based raw cartridge detection and never "
		"overrides .car headers.",
		nullptr, "media", kCartMapperValues, "auto"
	},
	{
		"altirra_artifacting", "Artifacting", nullptr,
		"Selects NTSC/PAL artifact color simulation.",
		nullptr, "video", kArtifactingValues, "auto"
	},
	{
		"altirra_performance_tier", "Performance Tier", nullptr,
		"Selects conservative defaults for weak devices. Performance mode "
		"uses lighter video/audio processing unless explicitly overridden.",
		nullptr, "video", kPerformanceTierValues, "quality"
	},
	{
		"altirra_crop_overscan", "Crop Overscan", nullptr,
		"Selects the video crop mode.",
		nullptr, "video", kOverscanValues, "normal"
	},
	{
		"altirra_aspect", "Aspect Ratio", nullptr,
		"Selects the display aspect ratio reported to RetroArch.",
		nullptr, "video", kAspectValues, "4_3"
	},
	{
		"altirra_audio_filters", "Audio Filters", nullptr,
		"Enables Altirra's audio filter chain. Auto disables filters in "
		"Performance tier.",
		nullptr, "audio", kAutoEnabledDisabledValues, "auto"
	},
	{
		"altirra_stereo_as_mono", "Downmix Stereo to Mono", nullptr,
		"Mixes stereo POKEY output down to mono while keeping dual POKEY emulation enabled.",
		nullptr, "audio", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_drive_sounds", "Drive Sounds", nullptr,
		"Enables disk drive mechanical sound effects.",
		nullptr, "audio", kDisabledEnabledValues, "disabled"
	},
	{
		"altirra_input_port1", "Input Port 1 Device", nullptr,
		"Selects the first controller port type. Auto uses a 5200 controller "
		"for the default RetroPad when the active system is the Atari 5200, "
		"otherwise a joystick.",
		nullptr, "input", kInputPort1Values, "auto"
	},
	{
		"altirra_input_port2", "Input Port 2 Device", nullptr,
		"Selects the second controller port type.",
		nullptr, "input", kInputPort2Values, "none"
	},
	{
		"altirra_control_scheme", "RetroPad Extra Button Scheme", nullptr,
		"Selects default emulator-side inputs for spare RetroPad buttons. "
		"Auto uses the 5200 preset when the active system is the Atari 5200, "
		"otherwise common Atari 8-bit keys.",
		nullptr, "input", kControlSchemeValues, "auto"
	},
	{
		"altirra_vkbd_toggle", "Virtual Keyboard Toggle", nullptr,
		"Selects the controller button or combo used to open the virtual "
		"keyboard.",
		nullptr, "input", kVkbdToggleValues, "r_l3_select_r2"
	},
	{
		"altirra_warm_reset_combo", "RetroPad Warm Reset Combo", nullptr,
		"Selects the controller combo used for warm reset.",
		nullptr, "input", kWarmResetComboValues, "select_start"
	},
	{
		"altirra_cold_reset_combo", "RetroPad Cold Reset Combo", nullptr,
		"Selects the controller combo used for cold reset on Atari 8-bit "
		"systems.",
		nullptr, "input", kColdResetComboValues, "select_l"
	},
	{
		"altirra_pad_y_key", "RetroPad Y Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad Y while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_pad_x_key", "RetroPad X Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad X while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_pad_l2_key", "RetroPad L2 Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad L2 while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_pad_r2_key", "RetroPad R2 Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad R2 while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_pad_l3_key", "RetroPad L3 Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad L3 while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode. If L3 is also selected as the "
		"virtual keyboard toggle, the toggle takes precedence.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_pad_r3_key", "RetroPad R3 Emulator Input", nullptr,
		"Overrides the emulator-side input sent by RetroPad R3 while joystick "
		"input remains active. Atari computer keys apply to XL/XE systems; "
		"5200 entries apply to 5200 mode. If R3 is selected as the virtual "
		"keyboard toggle, the toggle takes precedence.",
		nullptr, "input", kPadKeyValues, "auto"
	},
	{
		"altirra_key_start", "Physical Keyboard START Key", nullptr,
		"Selects the physical keyboard key mapped to the Atari START console "
		"switch.",
		nullptr, "input", kConsoleKeyValues, "none"
	},
	{
		"altirra_key_select", "Physical Keyboard SELECT Key", nullptr,
		"Selects the physical keyboard key mapped to the Atari SELECT console "
		"switch.",
		nullptr, "input", kConsoleKeyValues, "none"
	},
	{
		"altirra_key_option", "Physical Keyboard OPTION Key", nullptr,
		"Selects the physical keyboard key mapped to the Atari OPTION console "
		"switch.",
		nullptr, "input", kConsoleKeyValues, "none"
	},
	{ nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr },
};

static std::array<retro_core_option_v2_definition,
	std::size(kOptionSpecs)> kOptionDefinitionsV2 {};
static std::array<retro_core_option_definition,
	std::size(kOptionSpecs)> kOptionDefinitionsV1 {};
static bool g_coreOptionsBuilt = false;

void CopyOptionValues(retro_core_option_value *dst,
	const retro_core_option_value *src)
{
	for(size_t i = 0; i < RETRO_NUM_CORE_OPTION_VALUES_MAX; ++i) {
		dst[i] = src ? src[i] : retro_core_option_value {};

		if (!dst[i].value)
			break;
	}
}

const retro_core_option_value *GetDynamicOptionValues(const char *key) {
	if (!key)
		return nullptr;

	if (!std::strcmp(key, "altirra_os_firmware"))
		return g_osFirmwareValues.optionValues.data();
	if (!std::strcmp(key, "altirra_basic_firmware"))
		return g_basicFirmwareValues.optionValues.data();
	if (!std::strcmp(key, "altirra_5200_bios"))
		return g_5200FirmwareValues.optionValues.data();

	return nullptr;
}

bool IsComputerKernelFirmwareType(ATFirmwareType type) {
	switch(type) {
		case kATFirmwareType_Kernel800_OSA:
		case kATFirmwareType_Kernel800_OSB:
		case kATFirmwareType_KernelXL:
		case kATFirmwareType_KernelXEGS:
		case kATFirmwareType_Kernel1200XL:
			return true;

		default:
			return false;
	}
}

void AppendFirmwareOption(DynamicOptionValues& out, const char *value,
	const char *label)
{
	if (out.values.size() + 1 >= RETRO_NUM_CORE_OPTION_VALUES_MAX)
		return;

	out.values.emplace_back(value);
	out.labels.emplace_back(label);
}

void AppendFirmwareOption(DynamicOptionValues& out,
	const ATFirmwareInfo& info)
{
	char value[32] {};
	std::snprintf(value, sizeof value, "fw_%016llx",
		(unsigned long long)info.mId);

	VDStringA label = VDTextWToU8(info.mName);
	if (label.empty())
		label.sprintf("Firmware %016llx", (unsigned long long)info.mId);

	AppendFirmwareOption(out, value, label.c_str());
}

void FinalizeFirmwareOptionValues(DynamicOptionValues& out) {
	for(size_t i = 0; i < out.labels.size(); ++i) {
		bool duplicate = false;
		for(size_t j = 0; j < out.labels.size(); ++j) {
			if (i != j && out.labels[i] == out.labels[j]) {
				duplicate = true;
				break;
			}
		}

		if (duplicate && out.values[i].size() > 3) {
			out.labels[i] += " [";
			out.labels[i] += out.values[i].substr(out.values[i].size() - 8);
			out.labels[i] += "]";
		}
	}

	out.optionValues.clear();
	out.optionValues.reserve(out.values.size() + 1);
	for(size_t i = 0; i < out.values.size(); ++i)
		out.optionValues.push_back({ out.values[i].c_str(), out.labels[i].c_str() });
	out.optionValues.push_back({ nullptr, nullptr });

	out.legacyValue.clear();
	for(size_t i = 0; i < out.values.size(); ++i) {
		if (i)
			out.legacyValue += '|';
		out.legacyValue += out.values[i];
	}
}

void BuildFirmwareOptionValues() {
	g_osFirmwareValues = {};
	g_basicFirmwareValues = {};
	g_5200FirmwareValues = {};

	AppendFirmwareOption(g_osFirmwareValues, "auto", "Auto");
	AppendFirmwareOption(g_osFirmwareValues, "internal", "Internal AltirraOS");
	AppendFirmwareOption(g_basicFirmwareValues, "auto", "Auto");
	AppendFirmwareOption(g_basicFirmwareValues, "internal", "Internal Altirra BASIC");
	AppendFirmwareOption(g_5200FirmwareValues, "auto", "Auto");

	vdvector<ATFirmwareInfo> firmwares;
	CollectRetroArchFirmware(firmwares);
	std::sort(firmwares.begin(), firmwares.end(),
		[](const ATFirmwareInfo& x, const ATFirmwareInfo& y) {
			return x.mName.comparei(y.mName) < 0;
		});

	for(const ATFirmwareInfo& info : firmwares) {
		if (!info.mbVisible)
			continue;

		if (IsComputerKernelFirmwareType(info.mType))
			AppendFirmwareOption(g_osFirmwareValues, info);
		else if (info.mType == kATFirmwareType_Basic)
			AppendFirmwareOption(g_basicFirmwareValues, info);
		else if (info.mType == kATFirmwareType_Kernel5200)
			AppendFirmwareOption(g_5200FirmwareValues, info);
	}

	FinalizeFirmwareOptionValues(g_osFirmwareValues);
	FinalizeFirmwareOptionValues(g_basicFirmwareValues);
	FinalizeFirmwareOptionValues(g_5200FirmwareValues);
	g_coreOptionsBuilt = false;
}

void BuildCoreOptionDefinitions() {
	if (g_coreOptionsBuilt)
		return;

	for(size_t i = 0; i < std::size(kOptionSpecs); ++i) {
		const CompactOptionDefinition& src = kOptionSpecs[i];
		retro_core_option_v2_definition& dstV2 = kOptionDefinitionsV2[i];
		retro_core_option_definition& dstV1 = kOptionDefinitionsV1[i];

		dstV2.key = src.key;
		dstV2.desc = src.desc;
		dstV2.desc_categorized = src.descCategorized;
		dstV2.info = src.info;
		dstV2.info_categorized = src.infoCategorized;
		dstV2.category_key = src.categoryKey;
		dstV2.default_value = src.defaultValue;
		CopyOptionValues(dstV2.values,
			GetDynamicOptionValues(src.key) ? GetDynamicOptionValues(src.key)
				: src.values);

		dstV1.key = src.key;
		dstV1.desc = src.desc;
		dstV1.info = src.info;
		dstV1.default_value = src.defaultValue;
		CopyOptionValues(dstV1.values,
			GetDynamicOptionValues(src.key) ? GetDynamicOptionValues(src.key)
				: src.values);
	}

	g_coreOptionsBuilt = true;
}

static retro_core_options_v2 kOptionsV2 = {
	kOptionCategories,
	kOptionDefinitionsV2.data()
};

static retro_core_options_v2_intl kOptionsV2Intl = {
	&kOptionsV2,
	nullptr
};

#define ALTIRRA_PAD_KEY_LEGACY_VALUES \
	"auto|none|space|return|escape|backspace|tab|" \
	"help|break|inverse|clear|warm_reset|cold_reset|" \
	"0|1|2|3|4|5|6|7|8|9|" \
	"a|b|c|d|e|f|g|h|i|j|k|l|m|n|o|p|q|r|s|t|u|v|w|x|y|z|" \
	"5200_0|5200_1|5200_2|5200_3|5200_4|5200_5|5200_6|5200_7|" \
	"5200_8|5200_9|5200_star|5200_pound|5200_start|5200_pause|" \
	"5200_reset"

static const retro_variable kOptionVariables[] = {
	{ "altirra_system", "System; auto|800xl|800|1200xl|130xe|xegs|5200" },
	{ "altirra_memory", "Memory Size; 320K|8K|16K|24K|32K|40K|48K|52K|64K|128K|256K|320K_Compy|576K|576K_Compy|1088K" },
	{ "altirra_video_standard", "Video Standard; auto|pal|ntsc|secam|ntsc50|pal60" },
	{ "altirra_basic", "BASIC; disabled|enabled" },
	{ "altirra_os_firmware", "OS Firmware; auto|internal" },
	{ "altirra_basic_firmware", "BASIC Firmware; auto|internal" },
	{ "altirra_5200_bios", "5200 BIOS; auto" },
	{ "altirra_cpu", "CPU; 6502c|65c02|65c816_7mhz|65c816_21mhz" },
	{ "altirra_illegal_instructions", "Illegal Instructions; enabled|disabled" },
	{ "altirra_random_launch_delay", "Randomize Launch Delay; enabled|disabled" },
	{ "altirra_randomize_exe_memory", "Randomize EXE Memory; disabled|enabled" },
	{ "altirra_stereo_pokey", "Stereo POKEY; disabled|enabled" },
	{ "altirra_vbxe", "VideoBoard XE (VBXE); disabled|enabled" },
	{ "altirra_covox", "Covox; disabled|enabled" },
	{ "altirra_soundboard", "SoundBoard; disabled|enabled" },
	{ "altirra_rapidus", "Rapidus Accelerator; disabled|enabled" },
	{ "altirra_sio_patch", "SIO Patch; disk_and_cassette|off|disk|cassette" },
	{ "altirra_disk_write_mode", "Disk Write Mode; safe_sidecar|original_rw" },
	{ "altirra_cart_mapper", "Raw Cartridge Mapper; auto|2k|4k|8k|16k|xegs_32k|xegs_64k|xegs_128k|xegs_256k|xegs_512k|xegs_1m|maxflash_128k|maxflash_1m|megacart_128k|megacart_512k|megacart_1m|5200_4k|5200_8k|5200_16k|5200_32k|oss_034m|oss_m091|williams_32k|williams_64k|db_32k|atrax_128k|sic_128k|sic_256k|blizzard_16k|blizzard_32k" },
	{ "altirra_artifacting", "Artifacting; auto|none|ntsc|ntschi|pal|palhi" },
	{ "altirra_performance_tier", "Performance Tier; quality|performance" },
	{ "altirra_crop_overscan", "Crop Overscan; normal|off|extended|full" },
	{ "altirra_aspect", "Aspect Ratio; 4_3|pixel_perfect|square_pixels|ntsc_par|pal_par" },
	{ "altirra_audio_filters", "Audio Filters; auto|enabled|disabled" },
	{ "altirra_stereo_as_mono", "Downmix Stereo to Mono; disabled|enabled" },
	{ "altirra_drive_sounds", "Drive Sounds; disabled|enabled" },
	{ "altirra_input_port1", "Input Port 1 Device; auto|joystick|5200_controller|paddle_a|paddle_b|st_mouse|light_pen|light_gun|none" },
	{ "altirra_input_port2", "Input Port 2 Device; none|joystick|paddle_a|paddle_b|st_mouse" },
	{ "altirra_control_scheme", "RetroPad Extra Button Scheme; auto|common|joystick|flight|adventure|5200" },
	{ "altirra_vkbd_toggle", "Virtual Keyboard Toggle; r_l3_select_r2|r|l3|r3|select_r2|none" },
	{ "altirra_warm_reset_combo", "RetroPad Warm Reset Combo; select_start|select_r|start_r|none" },
	{ "altirra_cold_reset_combo", "RetroPad Cold Reset Combo; select_l|select_l2|select_r|none" },
	{ "altirra_pad_y_key", "RetroPad Y Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_pad_x_key", "RetroPad X Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_pad_l2_key", "RetroPad L2 Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_pad_r2_key", "RetroPad R2 Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_pad_l3_key", "RetroPad L3 Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_pad_r3_key", "RetroPad R3 Emulator Input; " ALTIRRA_PAD_KEY_LEGACY_VALUES },
	{ "altirra_key_start", "Physical Keyboard START Key; none|f2|f3|f4|f5|f6|f8|f9|f10" },
	{ "altirra_key_select", "Physical Keyboard SELECT Key; none|f2|f3|f4|f5|f6|f8|f9|f10" },
	{ "altirra_key_option", "Physical Keyboard OPTION Key; none|f2|f3|f4|f5|f6|f8|f9|f10" },
	{ nullptr, nullptr },
};

const char *GetDynamicLegacyOptionValues(const char *key) {
	if (!std::strcmp(key, "altirra_os_firmware"))
		return g_osFirmwareValues.legacyValue.c_str();
	if (!std::strcmp(key, "altirra_basic_firmware"))
		return g_basicFirmwareValues.legacyValue.c_str();
	if (!std::strcmp(key, "altirra_5200_bios"))
		return g_5200FirmwareValues.legacyValue.c_str();

	return nullptr;
}

void BuildLegacyOptionVariables() {
	g_optionVariables.clear();
	g_optionVariableStrings.clear();

	for(const retro_variable *src = kOptionVariables; src->key; ++src) {
		retro_variable dst = *src;
		if (const char *values = GetDynamicLegacyOptionValues(src->key)) {
			const char *semi = std::strchr(src->value, ';');
			if (semi) {
				g_optionVariableStrings.emplace_back(
					src->value, semi + 2);
				g_optionVariableStrings.back() += values;
				dst.value = g_optionVariableStrings.back().c_str();
			}
		}
		g_optionVariables.push_back(dst);
	}

	g_optionVariables.push_back({ nullptr, nullptr });
}

const retro_core_option_v2_definition *FindOptionDefinition(const char *key) {
	BuildCoreOptionDefinitions();

	for(const auto *def = kOptionDefinitionsV2.data(); def->key; ++def) {
		if (!std::strcmp(def->key, key))
			return def;
	}

	return nullptr;
}

bool IsValidOptionValue(const retro_core_option_v2_definition& def,
	const char *value)
{
	if (!value)
		return false;

	for(const retro_core_option_value *v = def.values; v && v->value; ++v) {
		if (!std::strcmp(v->value, value))
			return true;
	}

	return false;
}

const char *GetOptionValue(const char *key) {
	if (!g_env)
		return nullptr;

	retro_variable var {};
	var.key = key;
	const retro_core_option_v2_definition *def = FindOptionDefinition(key);

	if (g_env(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
		&& def
		&& IsValidOptionValue(*def, var.value))
	{
		return var.value;
	}

	return def ? def->default_value : nullptr;
}

bool OptionEquals(const char *key, const char *value) {
	const char *opt = GetOptionValue(key);
	return opt && !std::strcmp(opt, value);
}

bool OptionEnabled(const char *key) {
	return OptionEquals(key, "enabled");
}

bool IsOptionUnsetOrAuto(const char *key) {
	const char *value = GetOptionValue(key);
	return !value || !std::strcmp(value, "auto");
}

void RegisterCoreOptions() {
	if (!g_env)
		return;

	BuildFirmwareOptionValues();
	BuildCoreOptionDefinitions();
	BuildLegacyOptionVariables();

	unsigned version = 0;
	if (g_env(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) && version >= 2) {
		if (g_env(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL, (void *)&kOptionsV2Intl))
			return;

		if (g_env(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, (void *)&kOptionsV2))
			return;
	}

	if (version >= 1
		&& g_env(RETRO_ENVIRONMENT_SET_CORE_OPTIONS,
			(void *)kOptionDefinitionsV1.data()))
	{
		return;
	}

	g_env(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)g_optionVariables.data());
}

void UpdateCoreOptionVisibility() {
	if (!g_env)
		return;

	retro_core_option_display display {
		"altirra_disk_write_mode",
		!g_core.diskImages.empty()
	};
	g_env(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
}

void FrameTimeCallback(retro_usec_t usec) {
	g_lastFrameTimeUsec.store(usec, std::memory_order_relaxed);
}

double FrameRateForStandard(ATVideoStandard standard) {
	if (standard == kATVideoStandard_SECAM)
		return (double)kATFrameRate_SECAM;

	return standard != kATVideoStandard_NTSC
		&& standard != kATVideoStandard_PAL60
		? (double)kATFrameRate_PAL
		: (double)kATFrameRate_NTSC;
}

void RegisterFrameTimeCallback() {
	if (!g_env)
		return;

	const ATVideoStandard standard = g_core.simulatorInitialized
		? g_sim.GetVideoStandard()
		: g_core.pendingVideoStandard;
	static retro_frame_time_callback callback {};
	callback.callback = FrameTimeCallback;
	callback.reference = (retro_usec_t)(1000000.0 / FrameRateForStandard(standard));
	g_env(RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK, &callback);
}

void AudioBufferStatusCallback(bool active, unsigned occupancy,
	bool underrunLikely)
{
	g_audioBufferActive.store(active, std::memory_order_relaxed);
	g_audioBufferOccupancy.store(occupancy, std::memory_order_relaxed);
	g_audioUnderrunLikely.store(underrunLikely, std::memory_order_relaxed);
}

void RegisterAudioBufferStatusCallback() {
	if (!g_env)
		return;

	static const retro_audio_buffer_status_callback callback {
		AudioBufferStatusCallback
	};
	g_env(RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK, (void *)&callback);
}

void RegisterLedInterface() {
	g_setLedState = nullptr;

	if (!g_env)
		return;

	retro_led_interface iface {};
	if (g_env(RETRO_ENVIRONMENT_GET_LED_INTERFACE, &iface) && iface.set_led_state)
		g_setLedState = iface.set_led_state;
}

void ClearDiskLeds() {
	if (!g_setLedState)
		return;

	for (int i = 0; i < 15; ++i)
		g_setLedState(i, 0);
}

unsigned GetPerformanceLevel() {
	return g_core.pendingRapidusEnabled || g_core.pendingVbxeEnabled ? 6 : 4;
}

void RegisterPerformanceLevel() {
	if (!g_env)
		return;

	unsigned level = GetPerformanceLevel();
	g_env(RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL, &level);
}

void ClearFastForwardOverride() {
	if (!g_env)
		return;

	retro_fastforwarding_override override {};
	override.ratio = 0.0f;
	g_env(RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE, &override);
}

void QueryInputBitmaskSupport() {
	if (!g_env)
		return;

	bool supported = false;
	g_core.inputBitmasksSupported =
		g_env(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, &supported) && supported;
}

void RegisterMemoryMaps() {
	if (!g_env)
		return;

	static retro_memory_descriptor descriptors[1] {};
	// Frontend memory writes are unsupported; use retro_cheat_set for pokes.
	descriptors[0].flags = RETRO_MEMDESC_CONST;
	descriptors[0].ptr = g_core.systemRam.data();
	descriptors[0].offset = 0;
	descriptors[0].start = 0;
	descriptors[0].select = 0xFFFF;
	descriptors[0].disconnect = 0;
	descriptors[0].len = g_core.systemRam.size();
	descriptors[0].addrspace = "System RAM";

	static retro_memory_map map {};
	map.descriptors = descriptors;
	map.num_descriptors = (unsigned)std::size(descriptors);

	g_env(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

ATHardwareMode ParseHardwareMode() {
	if (OptionEquals("altirra_system", "auto"))
		return g_core.contentHardwareMode;

	if (OptionEquals("altirra_system", "800"))
		return kATHardwareMode_800;
	if (OptionEquals("altirra_system", "1200xl"))
		return kATHardwareMode_1200XL;
	if (OptionEquals("altirra_system", "130xe"))
		return kATHardwareMode_130XE;
	if (OptionEquals("altirra_system", "xegs"))
		return kATHardwareMode_XEGS;
	if (OptionEquals("altirra_system", "5200"))
		return kATHardwareMode_5200;

	return kATHardwareMode_800XL;
}

bool IsActiveHardware5200() {
	return g_core.pendingHardwareMode == kATHardwareMode_5200;
}

ATMemoryMode ParseMemoryMode() {
	if (OptionEquals("altirra_memory", "8K"))
		return kATMemoryMode_8K;
	if (OptionEquals("altirra_memory", "16K"))
		return kATMemoryMode_16K;
	if (OptionEquals("altirra_memory", "24K"))
		return kATMemoryMode_24K;
	if (OptionEquals("altirra_memory", "32K"))
		return kATMemoryMode_32K;
	if (OptionEquals("altirra_memory", "40K"))
		return kATMemoryMode_40K;
	if (OptionEquals("altirra_memory", "48K"))
		return kATMemoryMode_48K;
	if (OptionEquals("altirra_memory", "52K"))
		return kATMemoryMode_52K;
	if (OptionEquals("altirra_memory", "64K"))
		return kATMemoryMode_64K;
	if (OptionEquals("altirra_memory", "128K"))
		return kATMemoryMode_128K;
	if (OptionEquals("altirra_memory", "256K"))
		return kATMemoryMode_256K;
	if (OptionEquals("altirra_memory", "320K_Compy"))
		return kATMemoryMode_320K_Compy;
	if (OptionEquals("altirra_memory", "576K"))
		return kATMemoryMode_576K;
	if (OptionEquals("altirra_memory", "576K_Compy"))
		return kATMemoryMode_576K_Compy;
	if (OptionEquals("altirra_memory", "1088K"))
		return kATMemoryMode_1088K;

	return kATMemoryMode_320K;
}

ATVideoStandard ParseVideoStandard() {
	if (OptionEquals("altirra_video_standard", "auto"))
		return ParseHardwareMode() == kATHardwareMode_5200
			? kATVideoStandard_NTSC
			: g_core.contentVideoStandard;
	if (OptionEquals("altirra_video_standard", "ntsc"))
		return kATVideoStandard_NTSC;
	if (OptionEquals("altirra_video_standard", "pal"))
		return kATVideoStandard_PAL;
	if (OptionEquals("altirra_video_standard", "secam"))
		return kATVideoStandard_SECAM;
	if (OptionEquals("altirra_video_standard", "ntsc50"))
		return kATVideoStandard_NTSC50;
	if (OptionEquals("altirra_video_standard", "pal60"))
		return kATVideoStandard_PAL60;

	return kATVideoStandard_PAL;
}

bool ParseFirmwareOptionId(const char *key, uint64& id) {
	id = 0;

	const char *value = GetOptionValue(key);
	if (!value || !std::strncmp(value, "auto", 5)
		|| !std::strncmp(value, "internal", 9))
	{
		return false;
	}

	if (std::strncmp(value, "fw_", 3))
		return false;

	char *end = nullptr;
	const unsigned long long parsed = std::strtoull(value + 3, &end, 16);
	if (!end || *end)
		return false;

	id = (uint64)parsed;
	return id != 0;
}

uint64 GetInternalKernelForHardware(ATHardwareMode mode) {
	switch(mode) {
		case kATHardwareMode_800:
			return kATFirmwareId_Kernel_LLE;

		case kATHardwareMode_5200:
			return kATFirmwareId_5200_LLE;

		case kATHardwareMode_1200XL:
		case kATHardwareMode_800XL:
		case kATHardwareMode_130XE:
		case kATHardwareMode_1400XL:
		case kATHardwareMode_XEGS:
		default:
			return kATFirmwareId_Kernel_LLEXL;
	}
}

void SetSpecificFirmwareIfDetected(ATFirmwareManager& fwm, uint64 id,
	const ATFirmwareInfo& info)
{
	if (id < kATFirmwareId_Custom || info.mPath.empty())
		return;

	try {
		VDFile f(info.mPath.c_str());
		const sint64 sz = f.size();
		if (sz <= 0 || sz > 16 * 1024 * 1024)
			return;

		vdfastvector<uint8> data((size_t)sz);
		f.read(data.data(), (long)sz);
		f.close();

		ATFirmwareInfo detInfo {};
		ATSpecificFirmwareType specificType = kATSpecificFirmwareType_None;
		sint32 knownFirmwareIndex = -1;
		if (ATFirmwareAutodetect(data.data(), (uint32)data.size(), detInfo,
			specificType, knownFirmwareIndex) == ATFirmwareDetection::SpecificImage
			&& specificType != kATSpecificFirmwareType_None)
		{
			fwm.SetSpecificFirmware(specificType, id);
		}
	} catch(...) {
	}
}

void ApplyFirmwareManagerSelection(ATFirmwareManager& fwm, uint64 id) {
	if (!id)
		return;

	ATFirmwareInfo info {};
	if (!fwm.GetFirmwareInfo(id, info))
		return;

	info.mbAutoselect = false;
	fwm.SetDefaultFirmware(info.mType, id);
	SetSpecificFirmwareIfDetected(fwm, id, info);
}

uint64 GetSelectedComputerKernelId(ATHardwareMode mode) {
	if (OptionEquals("altirra_os_firmware", "internal"))
		return GetInternalKernelForHardware(mode);

	uint64 id = 0;
	ParseFirmwareOptionId("altirra_os_firmware", id);
	return id;
}

uint64 GetSelected5200KernelId() {
	uint64 id = 0;
	ParseFirmwareOptionId("altirra_5200_bios", id);
	return id;
}

uint64 GetSelectedBasicId() {
	if (OptionEquals("altirra_basic_firmware", "internal"))
		return kATFirmwareId_Basic_ATBasic;

	uint64 id = 0;
	ParseFirmwareOptionId("altirra_basic_firmware", id);
	return id;
}

bool ApplyFirmwareOptions() {
	ATFirmwareManager *const fwm = g_sim.GetFirmwareManager();
	if (!fwm)
		return false;

	bool resetRequired = false;

	const ATHardwareMode mode = g_core.pendingHardwareMode;
	uint64 kernelId = mode == kATHardwareMode_5200
		? GetSelected5200KernelId()
		: GetSelectedComputerKernelId(mode);
	if (mode == kATHardwareMode_5200 && !kernelId
		&& OptionEquals("altirra_os_firmware", "internal"))
	{
		kernelId = GetInternalKernelForHardware(mode);
	}

	ApplyFirmwareManagerSelection(*fwm, kernelId);
	if (g_sim.GetKernelId() != kernelId) {
		g_sim.SetKernel(kernelId);
		resetRequired = true;
	}

	const uint64 basicId = GetSelectedBasicId();
	ApplyFirmwareManagerSelection(*fwm, basicId);
	if (g_sim.GetBasicId() != basicId) {
		g_sim.SetBasic(basicId);
		resetRequired = true;
	}

	return resetRequired;
}

void ParseCPUMode(ATCPUMode& mode, uint32& subCycles) {
	if (OptionEquals("altirra_cpu", "65c02")) {
		mode = kATCPUMode_65C02;
		subCycles = 1;
		return;
	}

	if (OptionEquals("altirra_cpu", "65c816_7mhz")) {
		mode = kATCPUMode_65C816;
		subCycles = 4;
		return;
	}

	if (OptionEquals("altirra_cpu", "65c816_21mhz")) {
		mode = kATCPUMode_65C816;
		subCycles = 12;
		return;
	}

	mode = kATCPUMode_6502;
	subCycles = 1;
}

ATArtifactMode ParseArtifactMode() {
	if (IsOptionUnsetOrAuto("altirra_artifacting")) {
		if (OptionEquals("altirra_performance_tier", "performance"))
			return ATArtifactMode::None;
	}

	if (OptionEquals("altirra_artifacting", "none"))
		return ATArtifactMode::None;
	if (OptionEquals("altirra_artifacting", "ntsc"))
		return ATArtifactMode::NTSC;
	if (OptionEquals("altirra_artifacting", "ntschi"))
		return ATArtifactMode::NTSCHi;
	if (OptionEquals("altirra_artifacting", "pal"))
		return ATArtifactMode::PAL;
	if (OptionEquals("altirra_artifacting", "palhi"))
		return ATArtifactMode::PALHi;

	return ATArtifactMode::Auto;
}

ATGTIAEmulator::OverscanMode ParseOverscanMode() {
	if (OptionEquals("altirra_crop_overscan", "off"))
		return ATGTIAEmulator::kOverscanFull;
	if (OptionEquals("altirra_crop_overscan", "extended"))
		return ATGTIAEmulator::kOverscanExtended;
	if (OptionEquals("altirra_crop_overscan", "full"))
		return ATGTIAEmulator::kOverscanFull;

	return ATGTIAEmulator::kOverscanNormal;
}

bool SetDeviceEnabled(const char *tag, bool enabled,
	void (*setDefaults)(ATPropertySet&))
{
	ATDeviceManager *dm = g_sim.GetDeviceManager();
	if (!dm)
		return false;

	IATDevice *existing = dm->GetDeviceByTag(tag);
	const bool present = existing != nullptr;
	if (present == enabled)
		return false;

	if (enabled) {
		ATPropertySet pset;
		if (setDefaults)
			setDefaults(pset);

		try {
			return dm->AddDevice(tag, pset, false) != nullptr;
		} catch(...) {
			return false;
		}
	}

	dm->RemoveDevice(existing);
	return true;
}

bool ApplyPendingDeviceOption(bool force, bool pending, const char *tag,
	bool enabled, void (*setDefaults)(ATPropertySet&))
{
	if (!force && !pending)
		return false;

	return SetDeviceEnabled(tag, enabled, setDefaults);
}

void ReadResetOptions() {
	g_core.pendingHardwareMode = ParseHardwareMode();
	g_core.pendingMemoryMode = ParseMemoryMode();
	g_core.pendingVideoStandard = ParseVideoStandard();
	ParseCPUMode(g_core.pendingCPUMode, g_core.pendingCPUSubCycles);
	g_core.pendingBasicEnabled = OptionEquals("altirra_basic", "enabled");
	g_core.pendingStereoPokeyEnabled = OptionEnabled("altirra_stereo_pokey");
	g_core.pendingVbxeEnabled = OptionEnabled("altirra_vbxe");
	g_core.pendingCovoxEnabled = OptionEnabled("altirra_covox");
	g_core.pendingSoundBoardEnabled = OptionEnabled("altirra_soundboard");
	g_core.pendingRapidusEnabled = OptionEnabled("altirra_rapidus");
}

bool ApplyPendingResetOptions(bool force) {
	bool resetRequired = false;

	if ((force || g_core.optionHardwarePending)
		&& g_sim.GetHardwareMode() != g_core.pendingHardwareMode) {
		g_sim.SetHardwareMode(g_core.pendingHardwareMode);
		resetRequired = true;
	}

	resetRequired |= ApplyFirmwareOptions();

	if ((force || g_core.optionMemoryPending)
		&& g_sim.GetMemoryMode() != g_core.pendingMemoryMode) {
		g_sim.SetMemoryMode(g_core.pendingMemoryMode);
		resetRequired = true;
	}

	if ((force || g_core.optionVideoPending)
		&& g_sim.GetVideoStandard() != g_core.pendingVideoStandard) {
		g_sim.SetVideoStandard(g_core.pendingVideoStandard);
		UpdateAudioClockForStandard(g_core.pendingVideoStandard);
		resetRequired = true;
	}

	if ((force || g_core.optionCpuPending)
		&& (g_sim.GetCPUMode() != g_core.pendingCPUMode
			|| g_sim.GetCPUSubCycles() != g_core.pendingCPUSubCycles)) {
		const bool chipChanged =
			!g_sim.IsCPUModeOverridden()
			&& g_sim.GetCPUMode() != g_core.pendingCPUMode;
		g_sim.SetCPUMode(g_core.pendingCPUMode, g_core.pendingCPUSubCycles);
		if (chipChanged)
			resetRequired = true;
	}

	if ((force || g_core.optionBasicPending)
		&& g_sim.IsBASICEnabled() != g_core.pendingBasicEnabled) {
		g_sim.SetBASICEnabled(g_core.pendingBasicEnabled);
		resetRequired = true;
	}

	if ((force || g_core.optionStereoPokeyPending)
		&& g_sim.IsDualPokeysEnabled() != g_core.pendingStereoPokeyEnabled) {
		g_sim.SetDualPokeysEnabled(g_core.pendingStereoPokeyEnabled);
		resetRequired = true;
	}

	g_core.optionHardwarePending = false;
	g_core.optionMemoryPending = false;
	g_core.optionVideoPending = false;
	g_core.optionCpuPending = false;
	g_core.optionBasicPending = false;
	g_core.optionStereoPokeyPending = false;

	resetRequired |= ApplyPendingDeviceOption(force,
		g_core.optionVbxePending, "vbxe", g_core.pendingVbxeEnabled,
		[](ATPropertySet& p) { p.SetUint32("version", 127); });

	resetRequired |= ApplyPendingDeviceOption(force,
		g_core.optionCovoxPending, "covox", g_core.pendingCovoxEnabled,
		[](ATPropertySet& p) {
			p.SetUint32("base", 0xD600);
			p.SetUint32("size", 0x100);
			p.SetUint32("channels", 4);
		});

	resetRequired |= ApplyPendingDeviceOption(force,
		g_core.optionSoundBoardPending, "soundboard",
		g_core.pendingSoundBoardEnabled,
		[](ATPropertySet& p) {
			p.SetUint32("version", 120);
			p.SetUint32("base", 0xD2C0);
		});

	resetRequired |= ApplyPendingDeviceOption(force,
		g_core.optionRapidusPending, "rapidus",
		g_core.pendingRapidusEnabled, nullptr);

	g_core.optionVbxePending = false;
	g_core.optionCovoxPending = false;
	g_core.optionSoundBoardPending = false;
	g_core.optionRapidusPending = false;

	return resetRequired;
}

void ApplyLiveOptions() {
	if (OptionEquals("altirra_sio_patch", "off")) {
		g_sim.SetDiskSIOPatchEnabled(false);
		g_sim.SetCassetteSIOPatchEnabled(false);
	} else if (OptionEquals("altirra_sio_patch", "disk")) {
		g_sim.SetDiskSIOPatchEnabled(true);
		g_sim.SetCassetteSIOPatchEnabled(false);
	} else if (OptionEquals("altirra_sio_patch", "cassette")) {
		g_sim.SetDiskSIOPatchEnabled(false);
		g_sim.SetCassetteSIOPatchEnabled(true);
	} else {
		g_sim.SetDiskSIOPatchEnabled(true);
		g_sim.SetCassetteSIOPatchEnabled(true);
	}

	g_sim.GetGTIA().SetArtifactingMode(ParseArtifactMode());
	g_sim.GetGTIA().SetOverscanMode(ParseOverscanMode());

	if (IATAudioOutput *audio = g_sim.GetAudioOutput()) {
		const bool filtersEnabled = OptionEquals("altirra_audio_filters", "enabled")
			|| (IsOptionUnsetOrAuto("altirra_audio_filters")
				&& !OptionEquals("altirra_performance_tier", "performance"));
		audio->SetFiltersEnabled(filtersEnabled);
	}

	g_sim.GetCPU().SetIllegalInsnsEnabled(
		OptionEnabled("altirra_illegal_instructions"));
	g_sim.SetRandomProgramLaunchDelayEnabled(
		OptionEnabled("altirra_random_launch_delay"));
	g_sim.SetRandomFillEXEEnabled(
		OptionEnabled("altirra_randomize_exe_memory"));
	g_sim.GetPokey().SetStereoAsMonoEnabled(
		OptionEnabled("altirra_stereo_as_mono"));
	ATUISetDriveSoundsEnabled(OptionEnabled("altirra_drive_sounds"));

	ReleaseInput();
	InitDefaultInputMaps();
	RegisterInputDescriptors();
}

void ReadCoreOptions() {
	const ATHardwareMode hardwareMode = ParseHardwareMode();
	const ATMemoryMode memoryMode = ParseMemoryMode();
	const ATVideoStandard videoStandard = ParseVideoStandard();
	ATCPUMode cpuMode = kATCPUMode_6502;
	uint32 cpuSubCycles = 1;
	ParseCPUMode(cpuMode, cpuSubCycles);
	const bool basicEnabled = OptionEquals("altirra_basic", "enabled");
	const bool stereoPokeyEnabled = OptionEnabled("altirra_stereo_pokey");
	const bool vbxeEnabled = OptionEnabled("altirra_vbxe");
	const bool covoxEnabled = OptionEnabled("altirra_covox");
	const bool soundBoardEnabled = OptionEnabled("altirra_soundboard");
	const bool rapidusEnabled = OptionEnabled("altirra_rapidus");

	if (hardwareMode != g_core.pendingHardwareMode) {
		g_core.pendingHardwareMode = hardwareMode;
		g_core.optionHardwarePending = true;
	}

	if (memoryMode != g_core.pendingMemoryMode) {
		g_core.pendingMemoryMode = memoryMode;
		g_core.optionMemoryPending = true;
	}

	if (videoStandard != g_core.pendingVideoStandard) {
		g_core.pendingVideoStandard = videoStandard;
		g_core.optionVideoPending = true;
	}

	if (cpuMode != g_core.pendingCPUMode
		|| cpuSubCycles != g_core.pendingCPUSubCycles) {
		g_core.pendingCPUMode = cpuMode;
		g_core.pendingCPUSubCycles = cpuSubCycles;
		g_core.optionCpuPending = true;
	}

	if (basicEnabled != g_core.pendingBasicEnabled) {
		g_core.pendingBasicEnabled = basicEnabled;
		g_core.optionBasicPending = true;
	}

	if (stereoPokeyEnabled != g_core.pendingStereoPokeyEnabled) {
		g_core.pendingStereoPokeyEnabled = stereoPokeyEnabled;
		g_core.optionStereoPokeyPending = true;
	}

	if (vbxeEnabled != g_core.pendingVbxeEnabled) {
		g_core.pendingVbxeEnabled = vbxeEnabled;
		g_core.optionVbxePending = true;
	}

	if (covoxEnabled != g_core.pendingCovoxEnabled) {
		g_core.pendingCovoxEnabled = covoxEnabled;
		g_core.optionCovoxPending = true;
	}

	if (soundBoardEnabled != g_core.pendingSoundBoardEnabled) {
		g_core.pendingSoundBoardEnabled = soundBoardEnabled;
		g_core.optionSoundBoardPending = true;
	}

	if (rapidusEnabled != g_core.pendingRapidusEnabled) {
		g_core.pendingRapidusEnabled = rapidusEnabled;
		g_core.optionRapidusPending = true;
	}

	ApplyLiveOptions();
}

struct ButtonMap {
	unsigned retroId;
	uint32 joystickCode;
	uint32 controller5200Code;
};

struct PadKeyMap {
	unsigned retroId;
	unsigned keycode;
	uint32_t character;
	const char *description;
};

struct PadKeySlot {
	unsigned retroId;
	const char *optionKey;
};

enum class PadKeyAction : uint8 {
	None,
	WarmReset,
	ColdReset,
};

struct PadKeyBinding {
	const char *value;
	unsigned keycode;
	uint32_t character;
	uint32 inputCode5200;
	PadKeyAction action;
	const char *description;
};

constexpr ButtonMap kRetropadButtonMap[] = {
	{ RETRO_DEVICE_ID_JOYPAD_LEFT, kATInputCode_JoyStick1Left, kATInputCode_JoyPOVLeft },
	{ RETRO_DEVICE_ID_JOYPAD_RIGHT, kATInputCode_JoyStick1Right, kATInputCode_JoyPOVRight },
	{ RETRO_DEVICE_ID_JOYPAD_UP, kATInputCode_JoyStick1Up, kATInputCode_JoyPOVUp },
	{ RETRO_DEVICE_ID_JOYPAD_DOWN, kATInputCode_JoyStick1Down, kATInputCode_JoyPOVDown },
	{ RETRO_DEVICE_ID_JOYPAD_B, kATInputCode_JoyButton0, kATInputCode_JoyButton0 },
	{ RETRO_DEVICE_ID_JOYPAD_A, kATInputCode_JoyButton0, kATInputCode_JoyButton0 + 1 },
	{ RETRO_DEVICE_ID_JOYPAD_START, 0, kATInputCode_JoyButton0 + 7 },
	{ RETRO_DEVICE_ID_JOYPAD_SELECT, 0, kATInputCode_JoyButton0 + 3 },
	{ RETRO_DEVICE_ID_JOYPAD_L, 0, kATInputCode_JoyButton0 + 6 },
};

constexpr unsigned kConsoleRetroIds[] = {
	RETRO_DEVICE_ID_JOYPAD_START,
	RETRO_DEVICE_ID_JOYPAD_SELECT,
	RETRO_DEVICE_ID_JOYPAD_L,
};

constexpr uint8 kConsoleSwitchBits[] = {
	0x01,
	0x02,
	0x04,
};

constexpr unsigned kRetropadPollIds[] = {
	RETRO_DEVICE_ID_JOYPAD_B,
	RETRO_DEVICE_ID_JOYPAD_Y,
	RETRO_DEVICE_ID_JOYPAD_SELECT,
	RETRO_DEVICE_ID_JOYPAD_START,
	RETRO_DEVICE_ID_JOYPAD_UP,
	RETRO_DEVICE_ID_JOYPAD_DOWN,
	RETRO_DEVICE_ID_JOYPAD_LEFT,
	RETRO_DEVICE_ID_JOYPAD_RIGHT,
	RETRO_DEVICE_ID_JOYPAD_A,
	RETRO_DEVICE_ID_JOYPAD_X,
	RETRO_DEVICE_ID_JOYPAD_L,
	RETRO_DEVICE_ID_JOYPAD_R,
	RETRO_DEVICE_ID_JOYPAD_L2,
	RETRO_DEVICE_ID_JOYPAD_R2,
	RETRO_DEVICE_ID_JOYPAD_L3,
	RETRO_DEVICE_ID_JOYPAD_R3,
};

constexpr PadKeySlot kPadKeySlots[] = {
	{ RETRO_DEVICE_ID_JOYPAD_Y, "altirra_pad_y_key" },
	{ RETRO_DEVICE_ID_JOYPAD_X, "altirra_pad_x_key" },
	{ RETRO_DEVICE_ID_JOYPAD_L2, "altirra_pad_l2_key" },
	{ RETRO_DEVICE_ID_JOYPAD_R2, "altirra_pad_r2_key" },
	{ RETRO_DEVICE_ID_JOYPAD_L3, "altirra_pad_l3_key" },
	{ RETRO_DEVICE_ID_JOYPAD_R3, "altirra_pad_r3_key" },
};

constexpr PadKeyBinding kPadKeyBindings[] = {
	{ "space", RETROK_SPACE, ' ', 0, PadKeyAction::None, "Space" },
	{ "return", RETROK_RETURN, '\r', 0, PadKeyAction::None, "Return" },
	{ "escape", RETROK_ESCAPE, 0, 0, PadKeyAction::None, "Esc" },
	{ "backspace", RETROK_BACKSPACE, 0, 0, PadKeyAction::None, "Backspace" },
	{ "tab", RETROK_TAB, '\t', 0, PadKeyAction::None, "Tab" },
	{ "help", RETROK_F6, 0, 0, PadKeyAction::None, "HELP" },
	{ "break", RETROK_F7, 0, 0, PadKeyAction::None, "BREAK" },
	{ "inverse", RETROK_END, 0, 0, PadKeyAction::None, "Inverse/Fuji" },
	{ "clear", RETROK_HOME, 0, 0, PadKeyAction::None, "Clear" },
	{ "warm_reset", 0, 0, 0, PadKeyAction::WarmReset, "Warm Reset" },
	{ "cold_reset", 0, 0, 0, PadKeyAction::ColdReset, "Cold Reset" },
	{ "0", RETROK_0, '0', 0, PadKeyAction::None, "0" },
	{ "1", RETROK_1, '1', 0, PadKeyAction::None, "1" },
	{ "2", RETROK_2, '2', 0, PadKeyAction::None, "2" },
	{ "3", RETROK_3, '3', 0, PadKeyAction::None, "3" },
	{ "4", RETROK_4, '4', 0, PadKeyAction::None, "4" },
	{ "5", RETROK_5, '5', 0, PadKeyAction::None, "5" },
	{ "6", RETROK_6, '6', 0, PadKeyAction::None, "6" },
	{ "7", RETROK_7, '7', 0, PadKeyAction::None, "7" },
	{ "8", RETROK_8, '8', 0, PadKeyAction::None, "8" },
	{ "9", RETROK_9, '9', 0, PadKeyAction::None, "9" },
	{ "a", RETROK_a, 'a', 0, PadKeyAction::None, "A" },
	{ "b", RETROK_b, 'b', 0, PadKeyAction::None, "B" },
	{ "c", RETROK_c, 'c', 0, PadKeyAction::None, "C" },
	{ "d", RETROK_d, 'd', 0, PadKeyAction::None, "D" },
	{ "e", RETROK_e, 'e', 0, PadKeyAction::None, "E" },
	{ "f", RETROK_f, 'f', 0, PadKeyAction::None, "F" },
	{ "g", RETROK_g, 'g', 0, PadKeyAction::None, "G" },
	{ "h", RETROK_h, 'h', 0, PadKeyAction::None, "H" },
	{ "i", RETROK_i, 'i', 0, PadKeyAction::None, "I" },
	{ "j", RETROK_j, 'j', 0, PadKeyAction::None, "J" },
	{ "k", RETROK_k, 'k', 0, PadKeyAction::None, "K" },
	{ "l", RETROK_l, 'l', 0, PadKeyAction::None, "L" },
	{ "m", RETROK_m, 'm', 0, PadKeyAction::None, "M" },
	{ "n", RETROK_n, 'n', 0, PadKeyAction::None, "N" },
	{ "o", RETROK_o, 'o', 0, PadKeyAction::None, "O" },
	{ "p", RETROK_p, 'p', 0, PadKeyAction::None, "P" },
	{ "q", RETROK_q, 'q', 0, PadKeyAction::None, "Q" },
	{ "r", RETROK_r, 'r', 0, PadKeyAction::None, "R" },
	{ "s", RETROK_s, 's', 0, PadKeyAction::None, "S" },
	{ "t", RETROK_t, 't', 0, PadKeyAction::None, "T" },
	{ "u", RETROK_u, 'u', 0, PadKeyAction::None, "U" },
	{ "v", RETROK_v, 'v', 0, PadKeyAction::None, "V" },
	{ "w", RETROK_w, 'w', 0, PadKeyAction::None, "W" },
	{ "x", RETROK_x, 'x', 0, PadKeyAction::None, "X" },
	{ "y", RETROK_y, 'y', 0, PadKeyAction::None, "Y" },
	{ "z", RETROK_z, 'z', 0, PadKeyAction::None, "Z" },
	{ "5200_0", 0, 0, kVkbd5200InputBase + 0, PadKeyAction::None, "5200 0" },
	{ "5200_1", 0, 0, kVkbd5200InputBase + 1, PadKeyAction::None, "5200 1" },
	{ "5200_2", 0, 0, kVkbd5200InputBase + 2, PadKeyAction::None, "5200 2" },
	{ "5200_3", 0, 0, kVkbd5200InputBase + 3, PadKeyAction::None, "5200 3" },
	{ "5200_4", 0, 0, kVkbd5200InputBase + 4, PadKeyAction::None, "5200 4" },
	{ "5200_5", 0, 0, kVkbd5200InputBase + 5, PadKeyAction::None, "5200 5" },
	{ "5200_6", 0, 0, kVkbd5200InputBase + 6, PadKeyAction::None, "5200 6" },
	{ "5200_7", 0, 0, kVkbd5200InputBase + 7, PadKeyAction::None, "5200 7" },
	{ "5200_8", 0, 0, kVkbd5200InputBase + 8, PadKeyAction::None, "5200 8" },
	{ "5200_9", 0, 0, kVkbd5200InputBase + 9, PadKeyAction::None, "5200 9" },
	{ "5200_star", 0, 0, kVkbd5200InputBase + 10, PadKeyAction::None, "5200 *" },
	{ "5200_pound", 0, 0, kVkbd5200InputBase + 11, PadKeyAction::None, "5200 #" },
	{ "5200_start", 0, 0, kVkbd5200InputBase + 12, PadKeyAction::None, "5200 START" },
	{ "5200_pause", 0, 0, kVkbd5200InputBase + 13, PadKeyAction::None, "5200 PAUSE" },
	{ "5200_reset", 0, 0, kVkbd5200InputBase + 14, PadKeyAction::None, "5200 RESET" },
};

constexpr uint32 k5200VkbdTriggers[] = {
	kATInputTrigger_5200_0,
	kATInputTrigger_5200_1,
	kATInputTrigger_5200_2,
	kATInputTrigger_5200_3,
	kATInputTrigger_5200_4,
	kATInputTrigger_5200_5,
	kATInputTrigger_5200_6,
	kATInputTrigger_5200_7,
	kATInputTrigger_5200_8,
	kATInputTrigger_5200_9,
	kATInputTrigger_5200_Star,
	kATInputTrigger_5200_Pound,
	kATInputTrigger_5200_Start,
	kATInputTrigger_5200_Pause,
	kATInputTrigger_5200_Reset,
};

constexpr sint16 kAnalogJoystickThreshold = 0x4000;
constexpr unsigned kDevice5200Controller =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);
constexpr unsigned kDevicePaddleA =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0);
constexpr unsigned kDevicePaddleB =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1);
constexpr unsigned kDeviceSTMouse =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0);
constexpr unsigned kDeviceLightPen =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0);
constexpr unsigned kDeviceLightGun =
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 1);

unsigned GetFrontendPortDeviceFull(unsigned port) {
	if (port >= std::size(g_controllerDevices))
		return RETRO_DEVICE_NONE;

	return g_controllerDevices[port];
}

unsigned GetFrontendPortDevice(unsigned port) {
	return GetFrontendPortDeviceFull(port) & RETRO_DEVICE_MASK;
}

bool IsJoystickPortEnabled(unsigned port) {
	if (port >= std::size(g_controllerDevices))
		return false;

	if (port >= 2)
		return GetFrontendPortDevice(port) == RETRO_DEVICE_JOYPAD;

	if (port == 0) {
		if (OptionEquals("altirra_input_port1", "auto")) {
			return GetFrontendPortDevice(port) == RETRO_DEVICE_JOYPAD
				&& !IsActiveHardware5200();
		}

		return OptionEquals("altirra_input_port1", "joystick");
	}

	if (port == 1)
		return OptionEquals("altirra_input_port2", "joystick");

	return false;
}

bool Is5200PortEnabled(unsigned port) {
	if (port != 0)
		return false;

	return GetFrontendPortDeviceFull(port) == kDevice5200Controller
		|| OptionEquals("altirra_input_port1", "5200_controller")
		|| (OptionEquals("altirra_input_port1", "auto")
			&& IsActiveHardware5200()
			&& GetFrontendPortDevice(port) == RETRO_DEVICE_JOYPAD);
}

bool IsPaddlePortEnabled(unsigned port) {
	const unsigned device = GetFrontendPortDeviceFull(port);
	if (device == kDevicePaddleA || device == kDevicePaddleB)
		return true;

	if (GetFrontendPortDevice(port) == RETRO_DEVICE_ANALOG)
	{
		return true;
	}

	if (port == 0)
		return OptionEquals("altirra_input_port1", "paddle_a")
			|| OptionEquals("altirra_input_port1", "paddle_b");

	if (port == 1)
		return OptionEquals("altirra_input_port2", "paddle_a")
			|| OptionEquals("altirra_input_port2", "paddle_b");

	return false;
}

bool IsSTMousePortEnabled(unsigned port) {
	if (GetFrontendPortDeviceFull(port) == kDeviceSTMouse)
		return true;

	if (GetFrontendPortDevice(port) == RETRO_DEVICE_MOUSE)
	{
		return true;
	}

	if (port == 0)
		return OptionEquals("altirra_input_port1", "st_mouse");

	if (port == 1)
		return OptionEquals("altirra_input_port2", "st_mouse");

	return false;
}

bool IsLightPenPortEnabled(unsigned port) {
	if (port != 0)
		return false;

	return GetFrontendPortDeviceFull(port) == kDeviceLightPen
		|| OptionEquals("altirra_input_port1", "light_pen");
}

bool IsLightGunPortEnabled(unsigned port) {
	if (port != 0)
		return false;

	const unsigned device = GetFrontendPortDeviceFull(port);
	return device == kDeviceLightGun
		|| (device == RETRO_DEVICE_LIGHTGUN)
		|| OptionEquals("altirra_input_port1", "light_gun");
}

bool IsAbsolutePointerPortEnabled(unsigned port) {
	return IsLightPenPortEnabled(port) || IsLightGunPortEnabled(port);
}

unsigned GetPaddleIndexForPort(unsigned port) {
	const unsigned device = GetFrontendPortDeviceFull(port);
	const bool second = device == kDevicePaddleB
		|| ((port == 0)
		? OptionEquals("altirra_input_port1", "paddle_b")
		: OptionEquals("altirra_input_port2", "paddle_b"));

	return port * 2 + (second ? 1 : 0);
}

uint32 GetRetropadInputCode(unsigned port, const ButtonMap& map) {
	if (Is5200PortEnabled(port))
		return map.controller5200Code;

	if (IsPaddlePortEnabled(port)) {
		if (map.retroId == RETRO_DEVICE_ID_JOYPAD_B
			|| map.retroId == RETRO_DEVICE_ID_JOYPAD_A)
		{
			return kATInputCode_JoyButton0;
		}

		if (map.retroId == RETRO_DEVICE_ID_JOYPAD_LEFT)
			return kATInputCode_JoyPOVLeft;

		if (map.retroId == RETRO_DEVICE_ID_JOYPAD_RIGHT)
			return kATInputCode_JoyPOVRight;

		return 0;
	}

	if (IsJoystickPortEnabled(port))
		return map.joystickCode;

	return 0;
}

uint16 GetRawRetropadStateMask(unsigned port) {
	if (!g_inputState)
		return 0;

	if (g_core.inputBitmasksSupported) {
		return (uint16)g_inputState(
			port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
	}

	uint16 mask = 0;
	for(unsigned id : kRetropadPollIds) {
		if (g_inputState(port, RETRO_DEVICE_JOYPAD, 0, id))
			mask |= (uint16)(1U << id);
	}

	return mask;
}

uint16 GetRetropadStateMask(unsigned port) {
	uint16 mask = GetRawRetropadStateMask(port);

	if (port == 0 && g_core.vkbdCloseSuppressMask) {
		g_core.vkbdCloseSuppressMask &= mask;
		mask &= (uint16)~g_core.vkbdCloseSuppressMask;
	}

	return mask;
}

void AddLibretroPaddleMap(ATInputManager& im, unsigned port) {
	vdrefptr<ATInputMap> map(new ATInputMap);
	const unsigned paddleIndex = GetPaddleIndexForPort(port);
	const unsigned controller = map->AddController(
		kATInputControllerType_Paddle, paddleIndex);

	VDStringW name;
	name.sprintf(L"Libretro Paddle %c (port %u)",
		(paddleIndex & 1) ? L'B' : L'A', port + 1);
	map->SetName(name.c_str());
	map->SetQuickMap(true);
	map->SetSpecificInputUnit((int)port);
	map->AddMapping(kATInputCode_JoyButton0, controller,
		kATInputTrigger_Button0);
	map->AddMapping(kATInputCode_JoyHoriz1, controller,
		kATInputTrigger_Axis0);
	map->AddMapping(kATInputCode_JoyPOVLeft, controller,
		kATInputTrigger_Left | kATInputTriggerMode_Relative
			| (5 << kATInputTriggerSpeed_Shift));
	map->AddMapping(kATInputCode_JoyPOVRight, controller,
		kATInputTrigger_Right | kATInputTriggerMode_Relative
			| (5 << kATInputTriggerSpeed_Shift));

	im.AddInputMap(map);
	im.ActivateInputMap(map, true);
}

void AddLibretro5200VkbdMap(ATInputManager& im) {
	vdrefptr<ATInputMap> map(new ATInputMap);
	const unsigned controller = map->AddController(
		kATInputControllerType_5200Controller, 0);

	map->SetName(L"Libretro Virtual Keyboard -> 5200 keypad");
	map->SetQuickMap(true);
	map->SetSpecificInputUnit(0);

	for(size_t i = 0; i < std::size(k5200VkbdTriggers); ++i) {
		map->AddMapping(kVkbd5200InputBase + (uint32)i, controller,
			k5200VkbdTriggers[i]);
	}

	im.AddInputMap(map);
	im.ActivateInputMap(map, true);
}

uint32 GetMouseButtonInputCode(size_t index) {
	switch(index) {
		case 0: return kATInputCode_MouseLMB;
		case 1: return kATInputCode_MouseRMB;
		case 2: return kATInputCode_MouseMMB;
		case 3: return kATInputCode_MouseX1B;
		case 4: return kATInputCode_MouseX2B;
		default: return 0;
	}
}

uint32 MapRetroKeyToInputCode(unsigned keycode) {
	if (keycode >= RETROK_0 && keycode <= RETROK_9)
		return kATInputCode_Key0 + (keycode - RETROK_0);

	if (keycode >= RETROK_a && keycode <= RETROK_z)
		return kATInputCode_KeyA + (keycode - RETROK_a);

	if (keycode >= RETROK_F1 && keycode <= RETROK_F12)
		return kATInputCode_KeyF1 + (keycode - RETROK_F1);

	if (keycode >= RETROK_KP0 && keycode <= RETROK_KP9)
		return kATInputCode_KeyNumpad0 + (keycode - RETROK_KP0);

	switch(keycode) {
		case RETROK_BACKSPACE: return kATInputCode_KeyBack;
		case RETROK_TAB: return kATInputCode_KeyTab;
		case RETROK_RETURN: return kATInputCode_KeyReturn;
		case RETROK_ESCAPE: return kATInputCode_KeyEscape;
		case RETROK_SPACE: return kATInputCode_KeySpace;
		case RETROK_DELETE: return kATInputCode_KeyDelete;
		case RETROK_INSERT: return kATInputCode_KeyInsert;
		case RETROK_HOME: return kATInputCode_KeyHome;
		case RETROK_END: return kATInputCode_KeyEnd;
		case RETROK_PAGEUP: return kATInputCode_KeyPrior;
		case RETROK_PAGEDOWN: return kATInputCode_KeyNext;
		case RETROK_LEFT: return kATInputCode_KeyLeft;
		case RETROK_RIGHT: return kATInputCode_KeyRight;
		case RETROK_UP: return kATInputCode_KeyUp;
		case RETROK_DOWN: return kATInputCode_KeyDown;
		case RETROK_KP_ENTER: return kATInputCode_KeyNumpadEnter;
		case RETROK_KP_MULTIPLY: return kATInputCode_KeyMultiply;
		case RETROK_KP_PLUS: return kATInputCode_KeyAdd;
		case RETROK_KP_MINUS: return kATInputCode_KeySubtract;
		case RETROK_KP_PERIOD: return kATInputCode_KeyDecimal;
		case RETROK_KP_DIVIDE: return kATInputCode_KeyDivide;
		case RETROK_LSHIFT: return kATInputCode_KeyLShift;
		case RETROK_RSHIFT: return kATInputCode_KeyRShift;
		case RETROK_LCTRL: return kATInputCode_KeyLControl;
		case RETROK_RCTRL: return kATInputCode_KeyRControl;
		case RETROK_SEMICOLON: return kATInputCode_KeyOem1;
		case RETROK_EQUALS: return kATInputCode_KeyOemPlus;
		case RETROK_COMMA: return kATInputCode_KeyOemComma;
		case RETROK_MINUS: return kATInputCode_KeyOemMinus;
		case RETROK_PERIOD: return kATInputCode_KeyOemPeriod;
		case RETROK_SLASH: return kATInputCode_KeyOem2;
		case RETROK_BACKQUOTE: return kATInputCode_KeyOem3;
		case RETROK_LEFTBRACKET: return kATInputCode_KeyOem4;
		case RETROK_BACKSLASH: return kATInputCode_KeyOem5;
		case RETROK_RIGHTBRACKET: return kATInputCode_KeyOem6;
		default:
			return 0;
	}
}

unsigned ParseConsoleKeyOption(const char *key, unsigned fallback) {
	const char *value = GetOptionValue(key);
	if (!value)
		return fallback;

	if (!std::strcmp(value, "none")) return 0;
	if (!std::strcmp(value, "f2")) return RETROK_F2;
	if (!std::strcmp(value, "f3")) return RETROK_F3;
	if (!std::strcmp(value, "f4")) return RETROK_F4;
	if (!std::strcmp(value, "f5")) return RETROK_F5;
	if (!std::strcmp(value, "f6")) return RETROK_F6;
	if (!std::strcmp(value, "f8")) return RETROK_F8;
	if (!std::strcmp(value, "f9")) return RETROK_F9;
	if (!std::strcmp(value, "f10")) return RETROK_F10;

	return fallback;
}

uint32 GetKeyboardConsoleScanCode(unsigned keycode) {
	const unsigned startKey =
		ParseConsoleKeyOption("altirra_key_start", 0);
	const unsigned selectKey =
		ParseConsoleKeyOption("altirra_key_select", 0);
	const unsigned optionKey =
		ParseConsoleKeyOption("altirra_key_option", 0);

	if (startKey && keycode == startKey)
		return kATUIKeyScanCode_Start;
	if (selectKey && keycode == selectKey)
		return kATUIKeyScanCode_Select;
	if (optionKey && keycode == optionKey)
		return kATUIKeyScanCode_Option;

	return 0;
}

bool IsRetroKeyExtended(unsigned keycode) {
	switch(keycode) {
		case RETROK_LEFT:
		case RETROK_RIGHT:
		case RETROK_UP:
		case RETROK_DOWN:
		case RETROK_INSERT:
		case RETROK_DELETE:
		case RETROK_HOME:
		case RETROK_END:
		case RETROK_PAGEUP:
		case RETROK_PAGEDOWN:
		case RETROK_KP_ENTER:
			return true;

		default:
			return false;
	}
}

constexpr unsigned kPolledKeyboardKeys[] = {
	RETROK_BACKSPACE,
	RETROK_TAB,
	RETROK_RETURN,
	RETROK_ESCAPE,
	RETROK_SPACE,
	RETROK_0,
	RETROK_1,
	RETROK_2,
	RETROK_3,
	RETROK_4,
	RETROK_5,
	RETROK_6,
	RETROK_7,
	RETROK_8,
	RETROK_9,
	RETROK_SEMICOLON,
	RETROK_EQUALS,
	RETROK_COMMA,
	RETROK_MINUS,
	RETROK_PERIOD,
	RETROK_SLASH,
	RETROK_LEFTBRACKET,
	RETROK_BACKSLASH,
	RETROK_RIGHTBRACKET,
	RETROK_BACKQUOTE,
	RETROK_a,
	RETROK_b,
	RETROK_c,
	RETROK_d,
	RETROK_e,
	RETROK_f,
	RETROK_g,
	RETROK_h,
	RETROK_i,
	RETROK_j,
	RETROK_k,
	RETROK_l,
	RETROK_m,
	RETROK_n,
	RETROK_o,
	RETROK_p,
	RETROK_q,
	RETROK_r,
	RETROK_s,
	RETROK_t,
	RETROK_u,
	RETROK_v,
	RETROK_w,
	RETROK_x,
	RETROK_y,
	RETROK_z,
	RETROK_DELETE,
	RETROK_KP0,
	RETROK_KP1,
	RETROK_KP2,
	RETROK_KP3,
	RETROK_KP4,
	RETROK_KP5,
	RETROK_KP6,
	RETROK_KP7,
	RETROK_KP8,
	RETROK_KP9,
	RETROK_KP_PERIOD,
	RETROK_KP_DIVIDE,
	RETROK_KP_MULTIPLY,
	RETROK_KP_MINUS,
	RETROK_KP_PLUS,
	RETROK_KP_ENTER,
	RETROK_UP,
	RETROK_DOWN,
	RETROK_RIGHT,
	RETROK_LEFT,
	RETROK_INSERT,
	RETROK_HOME,
	RETROK_END,
	RETROK_PAGEUP,
	RETROK_PAGEDOWN,
	RETROK_F1,
	RETROK_F2,
	RETROK_F3,
	RETROK_F4,
	RETROK_F5,
	RETROK_F6,
	RETROK_F7,
	RETROK_F8,
	RETROK_F9,
	RETROK_F10,
	RETROK_F11,
	RETROK_F12,
	RETROK_RSHIFT,
	RETROK_LSHIFT,
	RETROK_RCTRL,
	RETROK_LCTRL,
	RETROK_BREAK,
};

void SetKeyboardConsoleSwitch(uint32 scanCode, bool down) {
	size_t index = 0;
	uint8 bit = 0;

	switch(scanCode) {
		case kATUIKeyScanCode_Start:
			index = 0;
			bit = 0x01;
			break;

		case kATUIKeyScanCode_Select:
			index = 1;
			bit = 0x02;
			break;

		case kATUIKeyScanCode_Option:
			index = 2;
			bit = 0x04;
			break;

		default:
			return;
	}

	if (g_core.keyboardConsoleHeld[index] == down)
		return;

	g_core.keyboardConsoleHeld[index] = down;
	g_sim.GetGTIA().SetConsoleSwitch(bit, down);
}

void HandleKeyboardSpecialScanCode(uint32 scanCode, bool down) {
	if (scanCode == kATUIKeyScanCode_Break) {
		if (g_core.keyboardBreakHeld != down) {
			g_core.keyboardBreakHeld = down;
			g_sim.GetPokey().SetBreakKeyState(down, true);
		}
		return;
	}

	SetKeyboardConsoleSwitch(scanCode, down);
}

void PushKeyboardCharacter(uint32_t character) {
	if (!character)
		return;

	uint32 scanCode = 0;
	if (!ATUIGetScanCodeForCharacter32(character, scanCode)
		|| scanCode >= kATUIKeyScanCodeFirst)
	{
		return;
	}

	g_sim.GetPokey().PushKey((uint8)scanCode, false);
}

void HandleKeyboardEvent(bool down, unsigned keycode, uint32_t character) {
	if (!g_core.simulatorInitialized)
		return;

	ATInputManager *const im = g_sim.GetInputManager();
	const uint32 inputCode = MapRetroKeyToInputCode(keycode);
	if (!inputCode) {
		if (down)
			PushKeyboardCharacter(character);
		return;
	}

	const uint32 consoleScanCode = GetKeyboardConsoleScanCode(keycode);
	if (consoleScanCode) {
		HandleKeyboardSpecialScanCode(consoleScanCode, down);
		return;
	}

	auto it = std::find(g_core.keyboardHeldCodes.begin(),
		g_core.keyboardHeldCodes.end(), inputCode);
	const bool wasDown = it != g_core.keyboardHeldCodes.end();

	if (down == wasDown)
		return;

	const bool wasShift = g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLShift
				|| code == kATInputCode_KeyRShift;
		});
	const bool wasCtrl = g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLControl
				|| code == kATInputCode_KeyRControl;
		});

	if (down) {
		g_core.keyboardHeldCodes.push_back(inputCode);
		if (im)
			im->OnButtonDown(0, inputCode);
	} else {
		g_core.keyboardHeldCodes.erase(it);
		if (im)
			im->OnButtonUp(0, inputCode);
	}

	const bool shift = g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLShift
				|| code == kATInputCode_KeyRShift;
		});
	const bool ctrl = g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLControl
				|| code == kATInputCode_KeyRControl;
		});

	ATPokeyEmulator& pokey = g_sim.GetPokey();
	if (shift != wasShift)
		pokey.SetShiftKeyState(shift, true);
	if (ctrl != wasCtrl)
		pokey.SetControlKeyState(ctrl);

	if (!down) {
		uint32 releaseScanCode = 0;
		if (ATUIGetScanCodeForVirtualKey(inputCode, false, wasCtrl, wasShift,
			IsRetroKeyExtended(keycode), releaseScanCode)
			&& releaseScanCode >= kATUIKeyScanCodeFirst
			&& releaseScanCode <= kATUIKeyScanCodeLast)
		{
			HandleKeyboardSpecialScanCode(releaseScanCode, false);
		}
		return;
	}

	if (character >= 0x80) {
		PushKeyboardCharacter(character);
		return;
	}

	uint32 scanCode = 0;
	if (!ATUIGetScanCodeForVirtualKey(inputCode, false, ctrl, shift,
		IsRetroKeyExtended(keycode), scanCode))
	{
		if (character)
			PushKeyboardCharacter(character);
		return;
	}

	if (scanCode >= kATUIKeyScanCodeFirst) {
		if (scanCode <= kATUIKeyScanCodeLast)
			HandleKeyboardSpecialScanCode(scanCode, true);
		return;
	}

	pokey.PushKey((uint8)scanCode, false);
}

void KeyboardCallback(bool down, unsigned keycode, uint32_t character, uint16_t) {
	g_core.keyboardCallbackEventSeen = true;
	HandleKeyboardEvent(down, keycode, character);
}

void DoWarmReset() {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded)
		return;

	InvalidateSerializeCache();
	g_sim.WarmReset();
	ApplyEnabledCheats();
	RefreshSystemRam();
}

void DoColdReset() {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded)
		return;

	g_sim.ColdReset();
	RefreshSerializeFixedSize();
	ApplyEnabledCheats();
	RefreshSystemRam();
}

void PulseVkbdConsoleSwitch(size_t index) {
	if (index >= std::size(g_core.vkbdConsolePulseFrames))
		return;

	g_core.vkbdConsolePulseFrames[index] = 4;
	g_sim.GetGTIA().SetConsoleSwitch(kConsoleSwitchBits[index], true);
}

void PulseVkbd5200Key(uint32 trigger) {
	auto it = std::find(std::begin(k5200VkbdTriggers),
		std::end(k5200VkbdTriggers), trigger);
	if (it == std::end(k5200VkbdTriggers))
		return;

	ATInputManager *const im = g_sim.GetInputManager();
	if (!im)
		return;

	const size_t index = (size_t)std::distance(
		std::begin(k5200VkbdTriggers), it);
	const uint32 inputCode = kVkbd5200InputBase + (uint32)index;
	if (!g_core.vkbd5200PulseFrames[index])
		im->OnButtonDown(0, inputCode);

	g_core.vkbd5200PulseFrames[index] = 4;
}

bool IsKeyboardShiftHeld() {
	return g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLShift
				|| code == kATInputCode_KeyRShift;
		});
}

bool IsKeyboardControlHeld() {
	return g_core.keyboardHeldCodes.end() != std::find_if(
		g_core.keyboardHeldCodes.begin(), g_core.keyboardHeldCodes.end(),
		[](uint32 code) {
			return code == kATInputCode_KeyLControl
				|| code == kATInputCode_KeyRControl;
		});
}

void ProcessVkbdEvent(const ATLibretroVkbdEvent& event) {
	switch(event.type) {
		case ATLibretroVkbdEvent::kKey: {
			const bool shiftHeld = IsKeyboardShiftHeld();
			const bool ctrlHeld = IsKeyboardControlHeld();

			if (event.shift && !shiftHeld)
				HandleKeyboardEvent(true, RETROK_LSHIFT, 0);
			if (event.ctrl && !ctrlHeld)
				HandleKeyboardEvent(true, RETROK_LCTRL, 0);

			HandleKeyboardEvent(true, event.keycode, event.character);
			HandleKeyboardEvent(false, event.keycode, 0);

			if (event.ctrl && !ctrlHeld)
				HandleKeyboardEvent(false, RETROK_LCTRL, 0);
			if (event.shift && !shiftHeld)
				HandleKeyboardEvent(false, RETROK_LSHIFT, 0);
			break;
		}

		case ATLibretroVkbdEvent::kConsoleStart:
			PulseVkbdConsoleSwitch(0);
			break;

		case ATLibretroVkbdEvent::kConsoleSelect:
			PulseVkbdConsoleSwitch(1);
			break;

		case ATLibretroVkbdEvent::kConsoleOption:
			PulseVkbdConsoleSwitch(2);
			break;

		case ATLibretroVkbdEvent::kWarmReset:
			DoWarmReset();
			break;

		case ATLibretroVkbdEvent::kColdReset:
			DoColdReset();
			break;

		case ATLibretroVkbdEvent::k5200Key:
			PulseVkbd5200Key(event.trigger);
			break;

		case ATLibretroVkbdEvent::kNone:
			break;
	}
}

void UpdateVkbdConsolePulses() {
	ATInputManager *const im = g_sim.GetInputManager();

	for(size_t i = 0; i < std::size(g_core.vkbdConsolePulseFrames); ++i) {
		if (!g_core.vkbdConsolePulseFrames[i])
			continue;

		--g_core.vkbdConsolePulseFrames[i];
		if (!g_core.vkbdConsolePulseFrames[i])
			g_sim.GetGTIA().SetConsoleSwitch(kConsoleSwitchBits[i],
				g_core.consoleHeld[i] || g_core.keyboardConsoleHeld[i]);
	}

	for(size_t i = 0; i < std::size(g_core.vkbd5200PulseFrames); ++i) {
		if (!g_core.vkbd5200PulseFrames[i])
			continue;

		--g_core.vkbd5200PulseFrames[i];
		if (!g_core.vkbd5200PulseFrames[i] && im)
			im->OnButtonUp(0, kVkbd5200InputBase + (uint32)i);
	}
}

void PollKeyboardInput() {
	// Once a frontend sends keyboard callbacks, keep using that path for the
	// session; mixing callbacks and polling can duplicate press/release edges.
	if (g_core.keyboardCallbackEventSeen)
		return;

	for(unsigned keycode : kPolledKeyboardKeys) {
		const bool down = g_inputState(
			0, RETRO_DEVICE_KEYBOARD, 0, keycode) != 0;
		HandleKeyboardEvent(down, keycode, 0);
	}
}

void SetMouseBeamFromNormalized(ATInputManager& im, float relX, float relY) {
	relX = std::clamp(relX, 0.0f, 1.0f);
	relY = std::clamp(relY, 0.0f, 1.0f);

	ATGTIAEmulator& gtia = g_sim.GetGTIA();
	const vdrect32 scanArea(gtia.GetFrameScanArea());

	const float hcyc = (float)scanArea.left
		+ (relX * (float)scanArea.width()) - 0.5f;
	const float vcyc = (float)scanArea.top
		+ (relY * (float)scanArea.height()) - 0.5f;

	im.SetMouseBeamPos(
		(int)((hcyc - 128.0f) * (65536.0f / 94.0f)),
		(int)((vcyc - 128.0f) * (65536.0f / 188.0f)));
}

void SetMousePadFromNormalized(ATInputManager& im, float relX, float relY) {
	relX = std::clamp(relX, 0.0f, 1.0f);
	relY = std::clamp(relY, 0.0f, 1.0f);

	im.SetMousePadPos(
		(int)(relX * 131072.0f - 0x10000),
		(int)(relY * 131072.0f - 0x10000));
}

float LibretroScreenCoordToUnit(sint16 v) {
	return ((float)v + 32768.0f) * (1.0f / 65535.0f);
}

float LibretroPointerCoordToUnit(sint16 v) {
	return ((float)v + 32767.0f) * (1.0f / 65534.0f);
}

void PollMouseInput(ATInputManager& im) {
	for(unsigned port = 0; port < std::size(g_controllerDevices); ++port) {
		if (!IsSTMousePortEnabled(port))
			continue;

		const sint16 dx = g_inputState(
			port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
		const sint16 dy = g_inputState(
			port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
		if (dx || dy)
			im.OnMouseMove((int)port, dx, dy);
	}

	const unsigned mouseIds[] = {
		RETRO_DEVICE_ID_MOUSE_LEFT,
		RETRO_DEVICE_ID_MOUSE_RIGHT,
		RETRO_DEVICE_ID_MOUSE_MIDDLE,
		RETRO_DEVICE_ID_MOUSE_BUTTON_4,
		RETRO_DEVICE_ID_MOUSE_BUTTON_5,
	};

	const bool mouseButtonsActive = IsSTMousePortEnabled(0)
		|| IsSTMousePortEnabled(1)
		|| IsAbsolutePointerPortEnabled(0);

	for(size_t i = 0; i < std::size(mouseIds); ++i) {
		bool down = false;

		if (mouseButtonsActive) {
			if (IsSTMousePortEnabled(0))
				down = down || g_inputState(
					0, RETRO_DEVICE_MOUSE, 0, mouseIds[i]) != 0;
			if (IsSTMousePortEnabled(1))
				down = down || g_inputState(
					1, RETRO_DEVICE_MOUSE, 0, mouseIds[i]) != 0;
			if (IsAbsolutePointerPortEnabled(0)) {
				if (i == 0) {
					down = down || g_inputState(0, RETRO_DEVICE_LIGHTGUN, 0,
						RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) != 0;
					down = down || g_inputState(0, RETRO_DEVICE_POINTER, 0,
						RETRO_DEVICE_ID_POINTER_PRESSED) != 0;
				}
			}
		}

		if (down == g_core.mouseButtonsHeld[i])
			continue;

		const uint32 code = GetMouseButtonInputCode(i);
		g_core.mouseButtonsHeld[i] = down;
		if (down)
			im.OnButtonDown(0, code);
		else
			im.OnButtonUp(0, code);
	}

	if (IsSTMousePortEnabled(0) || IsSTMousePortEnabled(1)) {
		const int wheelUp = g_inputState(
			0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELUP);
		const int wheelDown = g_inputState(
			0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN);
		if (wheelUp)
			im.OnMouseWheel(0, (float)wheelUp);
		if (wheelDown)
			im.OnMouseWheel(0, (float)-wheelDown);
	}
}

void PollAbsolutePointerInput(ATInputManager& im) {
	if (!IsAbsolutePointerPortEnabled(0))
		return;

	bool havePosition = false;
	float relX = 0.5f;
	float relY = 0.5f;

	if (!g_inputState(0, RETRO_DEVICE_LIGHTGUN, 0,
		RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN))
	{
		const sint16 x = g_inputState(0, RETRO_DEVICE_LIGHTGUN, 0,
			RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
		const sint16 y = g_inputState(0, RETRO_DEVICE_LIGHTGUN, 0,
			RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
		if (x || y) {
			relX = LibretroScreenCoordToUnit(x);
			relY = LibretroScreenCoordToUnit(y);
			havePosition = true;
		}
	}

	if (!havePosition && !g_inputState(0, RETRO_DEVICE_POINTER, 0,
		RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN))
	{
		const sint16 x = g_inputState(0, RETRO_DEVICE_POINTER, 0,
			RETRO_DEVICE_ID_POINTER_X);
		const sint16 y = g_inputState(0, RETRO_DEVICE_POINTER, 0,
			RETRO_DEVICE_ID_POINTER_Y);

		if (x || y || g_inputState(0, RETRO_DEVICE_POINTER, 0,
			RETRO_DEVICE_ID_POINTER_PRESSED))
		{
			relX = LibretroPointerCoordToUnit(x);
			relY = LibretroPointerCoordToUnit(y);
			havePosition = true;
		}
	}

	if (!havePosition)
		return;

	SetMouseBeamFromNormalized(im, relX, relY);
	SetMousePadFromNormalized(im, relX, relY);
}

void InitDefaultInputMaps() {
	ATInputManager *im = g_sim.GetInputManager();
	if (!im)
		return;

	im->ResetToDefaults();

	const uint32 mapCount = im->GetInputMapCount();
	for(uint32 i = 0; i < mapCount; ++i) {
		ATInputMap *map = nullptr;
		if (!im->GetInputMapByIndex(i, &map) || !map)
			continue;

		bool activate = false;
		for(unsigned port = 0; port < std::size(g_controllerDevices); ++port) {
			if (IsJoystickPortEnabled(port)
				&& map->HasController(kATInputControllerType_Joystick, port))
			{
				activate = true;
				break;
			}
		}

		activate = activate
			|| (Is5200PortEnabled(0)
				&& map->HasController(kATInputControllerType_5200Controller, 0))
			|| (IsPaddlePortEnabled(0)
				&& map->HasController(kATInputControllerType_Paddle,
					GetPaddleIndexForPort(0)))
			|| (IsSTMousePortEnabled(0)
				&& map->HasController(kATInputControllerType_STMouse, 0))
			|| (IsLightPenPortEnabled(0)
				&& map->HasController(kATInputControllerType_LightPen, 0))
			|| (IsLightGunPortEnabled(0)
				&& map->HasController(kATInputControllerType_LightGun, 0))
			|| (IsSTMousePortEnabled(1)
				&& map->HasController(kATInputControllerType_STMouse, 1));
		im->ActivateInputMap(map, activate);
		map->Release();
	}

	if (IsPaddlePortEnabled(0))
		AddLibretroPaddleMap(*im, 0);
	if (IsPaddlePortEnabled(1))
		AddLibretroPaddleMap(*im, 1);
	if (Is5200PortEnabled(0))
		AddLibretro5200VkbdMap(*im);
}

void ReleaseInput() {
	ATInputManager *im = g_sim.GetInputManager();

	if (im) {
		for(size_t unit = 0; unit < std::size(g_core.buttonsHeld); ++unit) {
			for(size_t i = 0; i < std::size(kRetropadButtonMap); ++i) {
				if (g_core.buttonsHeld[unit][i]) {
					im->OnButtonUp((int)unit, g_core.buttonHeldCodes[unit][i]);
					g_core.buttonsHeld[unit][i] = false;
					g_core.buttonHeldCodes[unit][i] = 0;
				}
			}

		}

		for(uint32 inputCode : g_core.keyboardHeldCodes)
			im->OnButtonUp(0, inputCode);
		g_core.keyboardHeldCodes.clear();

		for(size_t i = 0; i < std::size(g_core.mouseButtonsHeld); ++i) {
			if (g_core.mouseButtonsHeld[i]) {
				im->OnButtonUp(0, GetMouseButtonInputCode(i));
				g_core.mouseButtonsHeld[i] = false;
			}
		}

		for(size_t i = 0; i < std::size(g_core.vkbd5200PulseFrames); ++i) {
			if (g_core.vkbd5200PulseFrames[i]) {
				im->OnButtonUp(0, kVkbd5200InputBase + (uint32)i);
				g_core.vkbd5200PulseFrames[i] = 0;
			}
		}

		for(uint32 inputCode : g_core.padKeyHeldInputCodes) {
			if (inputCode)
				im->OnButtonUp(0, inputCode);
		}
	}

	if (!im) {
		for(uint8& frames : g_core.vkbd5200PulseFrames)
			frames = 0;
	}

	for(size_t i = 0; i < std::size(kConsoleSwitchBits); ++i) {
		if (g_core.vkbdConsolePulseFrames[i] || g_core.consoleHeld[i]
			|| g_core.keyboardConsoleHeld[i])
		{
			g_sim.GetGTIA().SetConsoleSwitch(kConsoleSwitchBits[i], false);
		}

		g_core.vkbdConsolePulseFrames[i] = 0;
		g_core.consoleHeld[i] = false;
		g_core.keyboardConsoleHeld[i] = false;
	}

	if (g_core.keyboardBreakHeld) {
		g_sim.GetPokey().SetBreakKeyState(false, true);
		g_core.keyboardBreakHeld = false;
	}

	g_sim.GetPokey().SetShiftKeyState(false, true);
	g_sim.GetPokey().SetControlKeyState(false);
	g_sim.GetPokey().ReleaseAllRawKeys(true);

	for(bool& held : g_core.resetCombosHeld)
		held = false;
	g_core.vkbdCloseSuppressMask = 0;
	for(bool& held : g_core.padKeyHeld)
		held = false;
	for(unsigned& keycode : g_core.padKeyHeldKeycodes)
		keycode = 0;
	for(uint32& inputCode : g_core.padKeyHeldInputCodes)
		inputCode = 0;
	for(uint8& action : g_core.padKeyHeldActions)
		action = 0;
}

void InvalidateSerializeCache() {
	g_core.serializeCache.clear();
	g_core.serializeCacheValid = false;
}

void RefreshSystemRam() {
	ATMemoryManager *const mem = g_core.simulatorInitialized && g_core.gameLoaded
		? g_sim.GetMemoryManager()
		: nullptr;
	if (!mem) {
		g_core.systemRamValid = false;
		return;
	}

	for(uint32 address = 0; address < 0x10000; ++address)
		g_core.systemRam[address] = mem->CPUDebugReadByte((uint16)address);
	g_core.systemRamValid = true;
}

bool ParseCheatNumber(const char *s, const char *end, uint32& value) {
	while(s < end && std::isspace((unsigned char)*s))
		++s;
	while(end > s && std::isspace((unsigned char)end[-1]))
		--end;

	if (s == end)
		return false;

	int base = 10;
	if (*s == '$') {
		base = 16;
		++s;
	} else if (end - s > 2 && s[0] == '0'
		&& (s[1] == 'x' || s[1] == 'X'))
	{
		base = 16;
		s += 2;
	}

	if (s == end)
		return false;

	uint32 v = 0;
	for(; s < end; ++s) {
		const unsigned char ch = (unsigned char)*s;
		unsigned digit = 0;
		if (ch >= '0' && ch <= '9')
			digit = ch - '0';
		else if (base == 16 && ch >= 'a' && ch <= 'f')
			digit = ch - 'a' + 10;
		else if (base == 16 && ch >= 'A' && ch <= 'F')
			digit = ch - 'A' + 10;
		else
			return false;

		if (digit >= (unsigned)base)
			return false;

		v = v * (uint32)base + digit;
	}

	value = v;
	return true;
}

bool ParseCheatCode(const char *code, uint16& address, uint8& value) {
	if (!code)
		return false;

	const char *s = code;
	while(*s && std::isspace((unsigned char)*s))
		++s;

	if ((s[0] == 'P' || s[0] == 'p')
		&& (s[1] == 'O' || s[1] == 'o')
		&& (s[2] == 'K' || s[2] == 'k')
		&& (s[3] == 'E' || s[3] == 'e'))
	{
		s += 4;
	}

	while(*s && std::isspace((unsigned char)*s))
		++s;

	const char *sep = nullptr;
	for(const char *p = s; *p; ++p) {
		if (*p == ':' || *p == '=' || *p == ',' || *p == ' ') {
			sep = p;
			break;
		}
	}

	if (!sep)
		return false;

	const char *rhs = sep + 1;
	while(*rhs == ':' || *rhs == '=' || *rhs == ','
		|| std::isspace((unsigned char)*rhs))
	{
		++rhs;
	}

	const char *end = rhs + std::strlen(rhs);
	uint32 addr32 = 0;
	uint32 value32 = 0;
	if (!ParseCheatNumber(s, sep, addr32)
		|| !ParseCheatNumber(rhs, end, value32)
		|| addr32 > 0xFFFF
		|| value32 > 0xFF)
	{
		return false;
	}

	address = (uint16)addr32;
	value = (uint8)value32;
	return true;
}

void ApplyCheat(const CoreState::Cheat& cheat) {
	if (!cheat.enabled || !g_core.simulatorInitialized || !g_core.gameLoaded)
		return;

	ATMemoryManager *const mem = g_sim.GetMemoryManager();
	if (mem)
		mem->CPUWriteByte(cheat.address, cheat.value);
}

void ApplyEnabledCheats() {
	// Libretro cheats are single-byte Atari POKEs reapplied each frame.
	for(const CoreState::Cheat& cheat : g_core.cheats)
		ApplyCheat(cheat);
}

void WriteLE32(uint8_t *dst, uint32 v) {
	dst[0] = (uint8_t)v;
	dst[1] = (uint8_t)(v >> 8);
	dst[2] = (uint8_t)(v >> 16);
	dst[3] = (uint8_t)(v >> 24);
}

uint32 ReadLE32(const uint8_t *src) {
	return (uint32)src[0]
		| ((uint32)src[1] << 8)
		| ((uint32)src[2] << 16)
		| ((uint32)src[3] << 24);
}

const PadKeyBinding *FindPadKeyBinding(const char *value) {
	if (!value || !std::strcmp(value, "none"))
		return nullptr;

	for(const PadKeyBinding& binding : kPadKeyBindings) {
		if (!std::strcmp(value, binding.value))
			return &binding;
	}

	return nullptr;
}

const char *GetEffectiveControlScheme() {
	const char *scheme = GetOptionValue("altirra_control_scheme");
	if (!scheme || !std::strcmp(scheme, "auto"))
		return IsActiveHardware5200() ? "5200" : "common";

	return scheme;
}

const char *GetSchemePadKeyValue(size_t slot) {
	const char *const scheme = GetEffectiveControlScheme();

	if (!std::strcmp(scheme, "joystick") || !std::strcmp(scheme, "5200"))
		return "none";

	if (!std::strcmp(scheme, "flight")) {
		static constexpr const char *kFlightKeys[] = {
			"f", "a", "m", "s", "g", "none"
		};
		return slot < std::size(kFlightKeys) ? kFlightKeys[slot] : "none";
	}

	if (!std::strcmp(scheme, "adventure")) {
		static constexpr const char *kAdventureKeys[] = {
			"space", "escape", "n", "return", "y", "none"
		};
		return slot < std::size(kAdventureKeys) ? kAdventureKeys[slot] : "none";
	}

	static constexpr const char *kCommonKeys[] = {
		"space", "return", "escape", "return", "none", "none"
	};
	return slot < std::size(kCommonKeys) ? kCommonKeys[slot] : "none";
}

const PadKeyBinding *GetPadKeyBindingForSlot(size_t slot) {
	if (slot >= std::size(kPadKeySlots))
		return nullptr;

	const char *value = GetOptionValue(kPadKeySlots[slot].optionKey);
	if (!value || !std::strcmp(value, "auto"))
		value = GetSchemePadKeyValue(slot);

	return FindPadKeyBinding(value);
}

bool IsVkbdToggleSelectR2Enabled();
uint16 GetVkbdToggleButtonMask();

void FormatPadDescriptor(size_t slot, char *dst, size_t dstLen) {
	const PadKeyBinding *const binding = GetPadKeyBindingForSlot(slot);
	const bool r2VkbdCombo = slot < std::size(kPadKeySlots)
		&& kPadKeySlots[slot].retroId == RETRO_DEVICE_ID_JOYPAD_R2
		&& IsVkbdToggleSelectR2Enabled();
	const bool directVkbdToggle = slot < std::size(kPadKeySlots)
		&& (GetVkbdToggleButtonMask()
			& (uint16)(1U << kPadKeySlots[slot].retroId)) != 0;

	if (directVkbdToggle) {
		std::snprintf(dst, dstLen, "%s", "Virtual Keyboard");
		return;
	}

	if (binding && r2VkbdCombo) {
		std::snprintf(dst, dstLen, "%s / VKBD Combo",
			binding->description);
		return;
	}

	if (binding) {
		std::snprintf(dst, dstLen, "%s", binding->description);
		return;
	}

	if (r2VkbdCombo) {
		std::snprintf(dst, dstLen, "%s", "VKBD Combo");
		return;
	}

	std::snprintf(dst, dstLen, "%s", "Unassigned");
}

void RegisterInputDescriptors() {
	if (!g_env)
		return;

	static std::array<std::array<char, 64>, std::size(kPadKeySlots)>
		padDescriptions {};
	static char vkbdRDescription[32] {};

	for(size_t i = 0; i < std::size(kPadKeySlots); ++i)
		FormatPadDescriptor(i, padDescriptions[i].data(),
			padDescriptions[i].size());
	std::snprintf(vkbdRDescription, sizeof vkbdRDescription, "%s",
		(GetVkbdToggleButtonMask() & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_R))
			? "Virtual Keyboard"
			: "Unassigned");

	static retro_input_descriptor inputDescriptors[] = {
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Trigger" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Trigger" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "START" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "SELECT" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "OPTION" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, nullptr },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, nullptr },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Joystick Analog Y" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick 2 Up" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick 2 Down" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick 2 Left" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick 2 Right" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Joystick 2 Trigger" },
		{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Joystick 2 Trigger" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick 3 Up" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick 3 Down" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick 3 Left" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick 3 Right" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Joystick 3 Trigger" },
		{ 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Joystick 3 Trigger" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick 4 Up" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick 4 Down" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick 4 Left" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick 4 Right" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Joystick 4 Trigger" },
		{ 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Joystick 4 Trigger" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Analog X / Paddle Knob" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_B, "Paddle Trigger" },
		{ 1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Paddle 2 Knob" },
		{ 1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_B, "Paddle 2 Trigger" },
		{ 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X, "Mouse X" },
		{ 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y, "Mouse Y" },
		{ 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT, "Mouse Left Button" },
		{ 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT, "Mouse Right Button" },
		{ 1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X, "Mouse 2 X" },
		{ 1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y, "Mouse 2 Y" },
		{ 1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT, "Mouse 2 Left Button" },
		{ 1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT, "Mouse 2 Right Button" },
		{ 0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X, "Light Gun X" },
		{ 0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y, "Light Gun Y" },
		{ 0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER, "Light Gun Trigger" },
		{ 0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X, "Pointer X" },
		{ 0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y, "Pointer Y" },
		{ 0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED, "Pointer Pressed" },
		{ 0, 0, 0, 0, nullptr },
	};

	inputDescriptors[6].description = padDescriptions[0].data();
	inputDescriptors[7].description = padDescriptions[1].data();
	inputDescriptors[11].description = vkbdRDescription;
	inputDescriptors[12].description = padDescriptions[2].data();
	inputDescriptors[13].description = padDescriptions[3].data();
	inputDescriptors[14].description = padDescriptions[4].data();
	inputDescriptors[15].description = padDescriptions[5].data();

	g_env(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void *)inputDescriptors);
}

uint16 GetVkbdToggleButtonMask() {
	const char *value = GetOptionValue("altirra_vkbd_toggle");

	if (!value || !std::strcmp(value, "r_l3_select_r2"))
		return (uint16)((1U << RETRO_DEVICE_ID_JOYPAD_R)
			| (1U << RETRO_DEVICE_ID_JOYPAD_L3));
	if (!std::strcmp(value, "r"))
		return (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_R);
	if (!std::strcmp(value, "l3"))
		return (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_L3);
	if (!std::strcmp(value, "r3"))
		return (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_R3);

	return 0;
}

bool IsVkbdToggleSelectR2Enabled() {
	const char *value = GetOptionValue("altirra_vkbd_toggle");
	return !value
		|| !std::strcmp(value, "r_l3_select_r2")
		|| !std::strcmp(value, "select_r2");
}

bool IsComboDown(const char *value, uint16 joypadState) {
	if (!value || !std::strcmp(value, "none"))
		return false;

	if (!std::strcmp(value, "select_start")) {
		return (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT))
			&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_START));
	}

	if (!std::strcmp(value, "select_l")) {
		return (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT))
			&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_L));
	}

	if (!std::strcmp(value, "select_l2")) {
		return (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT))
			&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_L2));
	}

	if (!std::strcmp(value, "select_r")) {
		return (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT))
			&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_R));
	}

	if (!std::strcmp(value, "start_r")) {
		return (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_START))
			&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_R));
	}

	return false;
}

bool IsPadKeyMappingSuppressed(const PadKeySlot& slot, uint16 joypadState) {
	if (slot.retroId == RETRO_DEVICE_ID_JOYPAD_R2
		&& IsVkbdToggleSelectR2Enabled()
		&& (joypadState & (uint16)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT)))
	{
		return true;
	}

	if (GetVkbdToggleButtonMask() & (uint16)(1U << slot.retroId))
		return true;

	return false;
}

void ExecutePadKeyAction(PadKeyAction action) {
	switch(action) {
		case PadKeyAction::WarmReset:
			DoWarmReset();
			break;

		case PadKeyAction::ColdReset:
			DoColdReset();
			break;

		case PadKeyAction::None:
		default:
			break;
	}
}

void UpdatePadKeyMappings(uint16 joypadState, bool enabled, bool mode5200) {
	if (!enabled)
		joypadState = 0;

	ATInputManager *const im = mode5200 ? g_sim.GetInputManager() : nullptr;

	for(size_t i = 0; i < std::size(kPadKeySlots); ++i) {
		const PadKeySlot& slot = kPadKeySlots[i];
		const PadKeyBinding *const binding = GetPadKeyBindingForSlot(i);
		const PadKeyAction action = binding
			? binding->action
			: PadKeyAction::None;
		const bool down = enabled
			&& binding
			&& (action != PadKeyAction::None
				|| (mode5200 ? binding->inputCode5200 : binding->keycode))
			&& !IsPadKeyMappingSuppressed(slot, joypadState)
			&& (joypadState & (uint16)(1U << slot.retroId)) != 0;

		if (down == g_core.padKeyHeld[i])
			continue;

		const unsigned keycode = down
			? binding->keycode
			: g_core.padKeyHeldKeycodes[i];
		const uint32 inputCode5200 = down
			? binding->inputCode5200
			: g_core.padKeyHeldInputCodes[i];
		const PadKeyAction heldAction = down
			? action
			: (PadKeyAction)g_core.padKeyHeldActions[i];

		g_core.padKeyHeld[i] = down;
		g_core.padKeyHeldKeycodes[i] = down ? keycode : 0;
		g_core.padKeyHeldInputCodes[i] = down ? inputCode5200 : 0;
		g_core.padKeyHeldActions[i] = down ? (uint8)heldAction : 0;

		if (down && heldAction != PadKeyAction::None) {
			ExecutePadKeyAction(heldAction);
		} else if (mode5200) {
			if (im && inputCode5200) {
				if (down)
					im->OnButtonDown(0, inputCode5200);
				else
					im->OnButtonUp(0, inputCode5200);
			}
		} else if (keycode) {
			// Use the same Atari computer keyboard path as physical
			// libretro keyboard input. The input-map Keyboard controller is
			// external keyboard-controller hardware, not the computer keyboard.
			HandleKeyboardEvent(down, keycode,
				down ? binding->character : 0);
		}
	}
}

bool IsAnalogRetropadDirectionDown(unsigned port, unsigned retroId) {
	if (!g_inputState)
		return false;

	switch(retroId) {
		case RETRO_DEVICE_ID_JOYPAD_LEFT:
			return g_inputState(port, RETRO_DEVICE_ANALOG,
				RETRO_DEVICE_INDEX_ANALOG_LEFT,
				RETRO_DEVICE_ID_ANALOG_X) < -kAnalogJoystickThreshold;

		case RETRO_DEVICE_ID_JOYPAD_RIGHT:
			return g_inputState(port, RETRO_DEVICE_ANALOG,
				RETRO_DEVICE_INDEX_ANALOG_LEFT,
				RETRO_DEVICE_ID_ANALOG_X) > kAnalogJoystickThreshold;

		case RETRO_DEVICE_ID_JOYPAD_UP:
			return g_inputState(port, RETRO_DEVICE_ANALOG,
				RETRO_DEVICE_INDEX_ANALOG_LEFT,
				RETRO_DEVICE_ID_ANALOG_Y) < -kAnalogJoystickThreshold;

		case RETRO_DEVICE_ID_JOYPAD_DOWN:
			return g_inputState(port, RETRO_DEVICE_ANALOG,
				RETRO_DEVICE_INDEX_ANALOG_LEFT,
				RETRO_DEVICE_ID_ANALOG_Y) > kAnalogJoystickThreshold;

		default:
			return false;
	}
}

void UpdateInput() {
	if (!g_inputState)
		return;

	const bool wasVkbdOpen = ATLibretroVkbdIsOpen();
	const uint16 port0JoypadStateForVkbd = GetRawRetropadStateMask(0);
	ATLibretroVkbdEvent vkbdEvent {};
	if (ATLibretroVkbdUpdate(port0JoypadStateForVkbd,
		GetVkbdToggleButtonMask(), IsVkbdToggleSelectR2Enabled(),
		Is5200PortEnabled(0), vkbdEvent))
	{
		ProcessVkbdEvent(vkbdEvent);
	}

	const bool vkbdOpen = ATLibretroVkbdIsOpen();
	if (!wasVkbdOpen && vkbdOpen) {
		g_core.vkbdCloseSuppressMask = 0;
		ReleaseInput();
	}

	UpdateVkbdConsolePulses();

	if (wasVkbdOpen && !vkbdOpen) {
		g_core.vkbdCloseSuppressMask = port0JoypadStateForVkbd;
		UpdatePadKeyMappings(0, false, false);
		PollKeyboardInput();
		return;
	}

	if (vkbdOpen) {
		UpdatePadKeyMappings(0, false, false);
		PollKeyboardInput();
		return;
	}

	const bool port0Joypad = (g_controllerDevices[0] & RETRO_DEVICE_MASK)
		== RETRO_DEVICE_JOYPAD;
	const bool port0Active = port0Joypad && IsJoystickPortEnabled(0);
	const uint16 port0JoypadState = port0Joypad ? GetRetropadStateMask(0) : 0;
	const bool port05200 = Is5200PortEnabled(0);
	const bool warmResetCombo = port0Joypad
		&& IsComboDown(GetOptionValue("altirra_warm_reset_combo"),
			port0JoypadState);
	const bool coldResetCombo = port0Joypad && !port05200
		&& IsComboDown(GetOptionValue("altirra_cold_reset_combo"),
			port0JoypadState);

	ATInputManager *im = g_sim.GetInputManager();

	if (im) {
		for(unsigned port = 0; port < std::size(g_core.buttonsHeld); ++port) {
			const bool portJoypad = (g_controllerDevices[port] & RETRO_DEVICE_MASK)
				== RETRO_DEVICE_JOYPAD;
			const bool portPaddle = IsPaddlePortEnabled(port);
			const bool resetComboPort =
				port == 0 && (warmResetCombo || coldResetCombo);
			const uint16 joypadState = port == 0
				? port0JoypadState
				: GetRetropadStateMask(port);

			for(size_t i = 0; i < std::size(kRetropadButtonMap); ++i) {
				const uint32 inputCode = (portJoypad || portPaddle)
					? GetRetropadInputCode(port, kRetropadButtonMap[i])
					: 0;
				const bool active = inputCode != 0;
				bool down = false;

				if (active && !resetComboPort) {
					down = (joypadState
						& (uint16)(1U << kRetropadButtonMap[i].retroId)) != 0;
					if (!down && portJoypad)
						down = IsAnalogRetropadDirectionDown(port,
							kRetropadButtonMap[i].retroId);

					if (!down && portPaddle
						&& (kRetropadButtonMap[i].retroId == RETRO_DEVICE_ID_JOYPAD_B
							|| kRetropadButtonMap[i].retroId == RETRO_DEVICE_ID_JOYPAD_A))
					{
						down = g_inputState(
							port, RETRO_DEVICE_ANALOG,
							RETRO_DEVICE_INDEX_ANALOG_BUTTON,
							kRetropadButtonMap[i].retroId) > 0;
					}
				}

				if (g_core.buttonsHeld[port][i]
					&& g_core.buttonHeldCodes[port][i] != inputCode)
				{
					im->OnButtonUp((int)port, g_core.buttonHeldCodes[port][i]);
					g_core.buttonsHeld[port][i] = false;
					g_core.buttonHeldCodes[port][i] = 0;
				}

				if (down == g_core.buttonsHeld[port][i])
					continue;

				g_core.buttonsHeld[port][i] = down;
				g_core.buttonHeldCodes[port][i] = down ? inputCode : 0;

				if (down)
					im->OnButtonDown((int)port, inputCode);
				else
					im->OnButtonUp((int)port, inputCode);
			}

			if (portPaddle) {
				const sint16 x = g_inputState(
					port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
					RETRO_DEVICE_ID_ANALOG_X);
				im->OnAxisInput((int)port, kATInputCode_JoyHoriz1, x, x);
			}
		}

		PollMouseInput(*im);
		PollAbsolutePointerInput(*im);
	}

	if (warmResetCombo && !g_core.resetCombosHeld[0])
		DoWarmReset();
	if (coldResetCombo && !g_core.resetCombosHeld[1])
		DoColdReset();

	g_core.resetCombosHeld[0] = warmResetCombo;
	g_core.resetCombosHeld[1] = coldResetCombo;

	UpdatePadKeyMappings(port0JoypadState,
		port0Active && !warmResetCombo && !coldResetCombo, port05200);

	for(size_t i = 0; i < std::size(kConsoleRetroIds); ++i) {
		const bool down = port0Active
			&& !warmResetCombo
			&& !coldResetCombo
			&& (port0JoypadState & (uint16)(1U << kConsoleRetroIds[i])) != 0;

		if (down == g_core.consoleHeld[i])
			continue;

		g_core.consoleHeld[i] = down;
		g_sim.GetGTIA().SetConsoleSwitch(kConsoleSwitchBits[i], down);
	}

	PollKeyboardInput();
}

size_t SubmitAudio(const sint16 *data, uint32 frames) {
	if (!frames)
		return 0;

	if (g_audioBatch)
		return g_audioBatch(data, frames);

	if (g_audioSample) {
		for(uint32 i = 0; i < frames; ++i)
			g_audioSample(data[i * 2], data[i * 2 + 1]);

		return frames;
	}

	return 0;
}

void SetStaticEnvironment() {
	if (!g_env)
		return;

	QueryCoreDirectories();
	RegisterCoreOptions();
	UpdateCoreOptionVisibility();
	RegisterDiskControl();
	RegisterFrameTimeCallback();
	RegisterAudioBufferStatusCallback();
	RegisterLedInterface();
	ClearFastForwardOverride();
	QueryInputBitmaskSupport();
	RegisterMemoryMaps();

	bool supportsNoGame = true;
	g_env(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &supportsNoGame);

	bool supportsAchievements = true;
	g_env(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &supportsAchievements);

	RegisterInputDescriptors();

	static const retro_keyboard_callback keyboardCallback {
		KeyboardCallback
	};
	g_env(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, (void *)&keyboardCallback);

	static const retro_subsystem_rom_info cartDiskRoms[] = {
		{
			"Cartridge / Program",
			kCartProgramExtensions,
			true,
			false,
			true,
			nullptr,
			0
		},
		{
			"Disk",
			"atr|xfd|atx|atz|dcm|pro|arc|m3u",
			true,
			false,
			true,
			nullptr,
			0
		},
	};
	static const retro_subsystem_info subsystems[] = {
		{
			"Cartridge + Disk",
			"cart_disk",
			cartDiskRoms,
			(unsigned)std::size(cartDiskRoms),
			kSubsystemCartDiskId
		},
		{ nullptr, nullptr, nullptr, 0, 0 },
	};
	g_env(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void *)subsystems);

	static const retro_controller_description primaryPortControllers[] = {
		{ "Atari Joystick", RETRO_DEVICE_JOYPAD },
		{ "Atari 5200 Controller", kDevice5200Controller },
		{ "Atari Paddle A", kDevicePaddleA },
		{ "Atari Paddle B", kDevicePaddleB },
		{ "Atari ST Mouse", kDeviceSTMouse },
		{ "Atari Light Pen", kDeviceLightPen },
		{ "Atari Light Gun", kDeviceLightGun },
		{ "None", RETRO_DEVICE_NONE },
	};
	static const retro_controller_description secondaryPortControllers[] = {
		{ "Atari Joystick", RETRO_DEVICE_JOYPAD },
		{ "Atari Paddle A", kDevicePaddleA },
		{ "Atari Paddle B", kDevicePaddleB },
		{ "Atari ST Mouse", kDeviceSTMouse },
		{ "None", RETRO_DEVICE_NONE },
	};
	static const retro_controller_description joystickPortControllers[] = {
		{ "Atari Joystick", RETRO_DEVICE_JOYPAD },
		{ "None", RETRO_DEVICE_NONE },
	};
	static const retro_controller_info controllerInfo[] = {
		{ primaryPortControllers, (unsigned)std::size(primaryPortControllers) },
		{ secondaryPortControllers, (unsigned)std::size(secondaryPortControllers) },
		{ joystickPortControllers, (unsigned)std::size(joystickPortControllers) },
		{ joystickPortControllers, (unsigned)std::size(joystickPortControllers) },
		{ nullptr, 0 },
	};

	g_env(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)controllerInfo);
}

float GetGeometryAspectRatio(unsigned w, unsigned h) {
	if (!w || !h)
		return 4.0f / 3.0f;

	if (OptionEquals("altirra_aspect", "pixel_perfect")
		|| OptionEquals("altirra_aspect", "square_pixels"))
	{
		return (float)w / (float)h;
	}

	if (OptionEquals("altirra_aspect", "ntsc_par"))
		return 3.0f / 2.0f;

	if (OptionEquals("altirra_aspect", "pal_par"))
		return 7.0f / 5.0f;

	return 4.0f / 3.0f;
}

retro_game_geometry MakeGeometry(unsigned w, unsigned h) {
	retro_game_geometry geometry {};
	geometry.base_width = w;
	geometry.base_height = h;
	geometry.max_width = 912;
	geometry.max_height = 624;
	geometry.aspect_ratio = GetGeometryAspectRatio(w, h);
	return geometry;
}

void GetCurrentFrameGeometry(unsigned& w, unsigned& h) {
	if (g_core.lastFrameW > 0 && g_core.lastFrameH > 0) {
		w = (unsigned)g_core.lastFrameW;
		h = (unsigned)g_core.lastFrameH;
		return;
	}

	if (g_core.simulatorInitialized) {
		int rw = 0;
		int rh = 0;
		bool rgb32 = false;
		g_sim.GetGTIA().GetRawFrameFormat(rw, rh, rgb32);

		if (rw > 0 && rh > 0) {
			w = (unsigned)rw;
			h = (unsigned)rh;
			return;
		}
	}

	w = 336;
	h = 224;
}

void FillAvInfo(retro_system_av_info& info) {
	std::memset(&info, 0, sizeof(info));

	unsigned w = 0;
	unsigned h = 0;
	GetCurrentFrameGeometry(w, h);
	info.geometry = MakeGeometry(w, h);

	const ATVideoStandard standard = g_core.simulatorInitialized
		? g_sim.GetVideoStandard()
		: g_core.pendingVideoStandard;
	info.timing.fps = FrameRateForStandard(standard);
	info.timing.sample_rate = (double)kLibretroSampleRate;
}

void ReportGeometry(unsigned w, unsigned h, bool force) {
	if (!g_env || !w || !h)
		return;

	if (!force
		&& g_core.reportedGeometryW == w
		&& g_core.reportedGeometryH == h)
	{
		retro_game_geometry currentGeometry = MakeGeometry(w, h);
		if (g_core.reportedGeometryAspect == currentGeometry.aspect_ratio)
			return;
	}

	retro_game_geometry geometry = MakeGeometry(w, h);
	g_env(RETRO_ENVIRONMENT_SET_GEOMETRY, &geometry);
	g_core.reportedGeometryW = w;
	g_core.reportedGeometryH = h;
	g_core.reportedGeometryAspect = geometry.aspect_ratio;
}

bool InitSimulator() {
	if (g_core.simulatorInitialized)
		return true;

	VDRegistryAppKey::setDefaultKey("AltirraSDL");
	ATRegistryLoadFromDisk();
	ATInitSaveStateDeserializer();
	ATVFSInstallAtfsHandler();

	g_sim.Init();
	RegisterRetroArchFirmwareDirectories();
	g_sim.SetRandomSeed((uint32)std::rand() ^ ((uint32)std::rand() << 15));
	g_sim.LoadROMs();
	UpdateAudioClockForStandard(g_sim.GetVideoStandard());

	g_core.nullDisplay = ATLibretroCreateNullVideoDisplay();
	g_sim.GetGTIA().SetVideoOutput(g_core.nullDisplay);
	g_sim.GetGTIA().SetFrameSkip(true);

	ATRegisterDevices(*g_sim.GetDeviceManager());
	ATRegisterDeviceXCmds(*g_sim.GetDeviceManager());
	ATSocketInit();
	ATLoadConfigVars();
	ATOptionsLoad();
	ATLoadDefaultProfiles();
	ATSettingsLoadLastProfile((ATSettingsCategory)(
		kATSettingsCategory_All
		& ~kATSettingsCategory_FullScreen
		& ~kATSettingsCategory_Input
		& ~kATSettingsCategory_InputMaps
	));
	ATUIInitVirtualKeyMap(g_kbdOpts);
	InitDefaultInputMaps();
	ReadResetOptions();
	ApplyPendingResetOptions(true);
	ApplyLiveOptions();

	ATInitDebugger();

	g_sim.ColdReset();
	g_sim.Resume();

	g_core.simulatorInitialized = true;
	g_core.lastStandard = g_sim.GetVideoStandard();
	return true;
}

void ApplyUpdatedCoreOptions() {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded || !g_env)
		return;

	bool optionsUpdated = false;
	if (!g_env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &optionsUpdated)
		|| !optionsUpdated)
	{
		return;
	}

	const ATVideoStandard oldVideoStandard = g_sim.GetVideoStandard();
	ReadCoreOptions();

	const bool resetRequired = ApplyPendingResetOptions(false);
	RegisterPerformanceLevel();

	InvalidateSerializeCache();
	ApplyLiveOptions();

	if (resetRequired) {
		g_sim.ColdReset();
		g_sim.Resume();
		RefreshSerializeFixedSize();
	}

	unsigned frameW = 0;
	unsigned frameH = 0;
	GetCurrentFrameGeometry(frameW, frameH);
	ReportGeometry(frameW, frameH, false);

	if (oldVideoStandard != g_sim.GetVideoStandard()) {
		UpdateAudioClockForStandard(g_sim.GetVideoStandard());
		RegisterFrameTimeCallback();
		retro_system_av_info av {};
		FillAvInfo(av);
		g_env(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
	}
}

void ShutdownSimulator() {
	if (!g_core.simulatorInitialized)
		return;

	SaveMountedDiskIfDirty();
	g_sim.Pause();
	ReleaseInput();
	g_sim.GetGTIA().SetVideoOutput(nullptr);

	if (g_core.nullDisplay) {
		g_core.nullDisplay->Destroy();
		g_core.nullDisplay = nullptr;
	}

	ATShutdownDebugger();
	g_sim.Shutdown();
	ClearDiskLeds();
	g_core = CoreState {};
	ATLibretroVkbdReset();
}

void SubmitCurrentFrame() {
	if (!g_video)
		return;

	if (ATLibretroCaptureXrgb(g_sim, g_core.frameBuffer)) {
		const int w = g_core.frameBuffer.w;
		const int h = g_core.frameBuffer.h;
		const ptrdiff_t pitch = g_core.frameBuffer.pitch;
		const size_t frameBytes = (size_t)pitch * (size_t)h;

		g_core.lastFrame.assign(
			(const uint8_t *)g_core.frameBuffer.data,
			(const uint8_t *)g_core.frameBuffer.data + frameBytes);
		g_core.lastFrameW = w;
		g_core.lastFrameH = h;
		g_core.lastFramePitch = pitch;

		ATLibretroVkbdRenderXrgb8888(g_core.lastFrame.data(), w, h, pitch,
			Is5200PortEnabled(0));

		ReportGeometry((unsigned)w, (unsigned)h, false);
		g_video(g_core.lastFrame.data(), (unsigned)w, (unsigned)h, (size_t)pitch);
		return;
	}

	if (!g_core.lastFrame.empty()) {
		g_video(g_core.lastFrame.data(), (unsigned)g_core.lastFrameW,
			(unsigned)g_core.lastFrameH, (size_t)g_core.lastFramePitch);
	} else {
		g_video(nullptr, 0, 0, 0);
	}
}

bool BuildSerializePayload(std::vector<uint8_t>& payload) {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded)
		return false;

	try {
		vdrefptr<IATSerializable> snapshot;
		vdrefptr<IATSerializable> snapshotInfo;
		g_sim.CreateSnapshot(~snapshot, ~snapshotInfo);

		VDMemoryBufferStream stream;
		vdautoptr<IVDZipArchiveWriter> zip(VDCreateZipArchiveWriter(stream));

		{
			vdautoptr<IATSaveStateSerializer> ser(
				ATCreateSaveStateSerializer(L"savestate.json"));
			ser->Serialize(*zip, *snapshot);
		}

		{
			vdautoptr<IATSaveStateSerializer> ser(
				ATCreateSaveStateSerializer(L"savestateinfo.json"));
			ser->Serialize(*zip, *snapshotInfo);
		}

		zip->Finalize();

		const auto buffer = stream.GetBuffer();
		payload.assign(
			(const uint8_t *)buffer.data(),
			(const uint8_t *)buffer.data() + buffer.size());
		return true;
	} catch(...) {
		payload.clear();
		return false;
	}
}

size_t RoundSerializeFixedSize(size_t size) {
	return ((size + kStateFixedSizeGranularity - 1)
		/ kStateFixedSizeGranularity) * kStateFixedSizeGranularity;
}

void RefreshSerializeFixedSize() {
	InvalidateSerializeCache();
	g_core.serializeFixedSize = kStateFixedMaxSize;

	std::vector<uint8_t> payload;
	if (!BuildSerializePayload(payload))
		return;

	if (payload.size() > kStateFixedMaxSize - kStateHeaderSize)
		return;

	const size_t payloadSlack = std::min(
		payload.size(),
		kStateFixedMaxSize - kStateHeaderSize - payload.size());
	const size_t targetSize = kStateHeaderSize + payload.size() + payloadSlack;
	g_core.serializeFixedSize =
		std::min(kStateFixedMaxSize, RoundSerializeFixedSize(targetSize));
}

bool BuildSerializeCache() {
	std::vector<uint8_t> payload;
	if (!BuildSerializePayload(payload)) {
		InvalidateSerializeCache();
		return false;
	}

	const size_t fixedSize = g_core.serializeFixedSize;

	if (!fixedSize || payload.size() > fixedSize - kStateHeaderSize)
		return false;

	g_core.serializeCache.assign(fixedSize, 0);
	std::memcpy(g_core.serializeCache.data(), kStateMagic, sizeof kStateMagic);
	WriteLE32(g_core.serializeCache.data() + 8, kStateVersion);
	WriteLE32(g_core.serializeCache.data() + 12, (uint32)payload.size());
	WriteLE32(g_core.serializeCache.data() + 16,
		VDCRCTable::CRC32.CRC(payload.data(), payload.size()));
	std::memcpy(g_core.serializeCache.data() + kStateHeaderSize,
		payload.data(), payload.size());
	g_core.serializeCacheValid = true;
	return true;
}

bool LoadSerializedState(const void *data, size_t size) {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded || !data || !size)
		return false;

	if (size < kStateHeaderSize || size > 0x7FFFFFFF)
		return false;

	const uint8_t *const src = (const uint8_t *)data;
	if (std::memcmp(src, kStateMagic, sizeof kStateMagic))
		return false;

	if (ReadLE32(src + 8) != kStateVersion)
		return false;

	const uint32 payloadSize = ReadLE32(src + 12);
	const uint32 payloadCrc = ReadLE32(src + 16);

	if (payloadSize > size - kStateHeaderSize)
		return false;

	const uint8_t *const payload = src + kStateHeaderSize;
	if (VDCRCTable::CRC32.CRC(payload, payloadSize) != payloadCrc)
		return false;

	try {
		VDMemoryStream stream(payload, payloadSize);
		VDZipArchive zip;
		zip.Init(&stream);

		vdrefptr<IATSerializable> snapshot;
		vdautoptr<IATSaveStateDeserializer> ds(
			ATCreateSaveStateDeserializer(L"savestate.json"));
		ds->Deserialize(zip, ~snapshot);

		if (!snapshot)
			return false;

		ReleaseInput();
		const bool ok = g_sim.ApplySnapshot(*snapshot, nullptr);
		if (!ok) {
			g_sim.ColdReset();
			RefreshSerializeFixedSize();
		}
		g_sim.Resume();
		InvalidateSerializeCache();
		return ok;
	} catch(...) {
		return false;
	}
}
}

extern "C" {

RETRO_API unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

RETRO_API void retro_set_environment(retro_environment_t cb) {
	g_env = cb;
	g_setLedState = nullptr;
	ATLibretroSetLogCallback(nullptr);
	if (g_env) {
		retro_log_callback log {};
		if (g_env(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
			ATLibretroSetLogCallback(log.log);
	}
	SetStaticEnvironment();
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) {
	g_video = cb;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb) {
	g_audioSample = cb;
}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	g_audioBatch = cb;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t cb) {
	g_inputPoll = cb;
}

RETRO_API void retro_set_input_state(retro_input_state_t cb) {
	g_inputState = cb;
}

RETRO_API void retro_init(void) {
	ATLibretroSetAudioSink(SubmitAudio);
}

RETRO_API void retro_deinit(void) {
	ShutdownSimulator();
	ATLibretroSetAudioSink(nullptr);
}

RETRO_API void retro_get_system_info(struct retro_system_info *info) {
	if (!info)
		return;

	std::memset(info, 0, sizeof(*info));
	info->library_name = GetCoreLibraryName();
	info->library_version = GetCoreLibraryVersion();
	info->valid_extensions = GetCoreValidExtensions();
	info->need_fullpath = true;
	info->block_extract = false;
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info) {
	if (!info)
		return;

	std::memset(info, 0, sizeof(*info));
	FillAvInfo(*info);
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device) {
	if (port < std::size(g_controllerDevices)) {
		g_controllerDevices[port] = device;

		if (g_core.simulatorInitialized) {
			ReleaseInput();
			InitDefaultInputMaps();
			RegisterInputDescriptors();
		}
	}
}

RETRO_API void retro_reset(void) {
	if (g_core.simulatorInitialized && g_core.gameLoaded) {
		InvalidateSerializeCache();
		ReadResetOptions();
		ApplyPendingResetOptions(true);
		ApplyLiveOptions();
		g_sim.ColdReset();
		g_sim.Resume();
		RefreshSerializeFixedSize();
		ApplyEnabledCheats();
		RefreshSystemRam();
	}
}

RETRO_API bool retro_load_game(const struct retro_game_info *game) {
	retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
	if (g_env && !g_env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
		return false;

	if (game && !game->path)
		return false;

	g_core.contentHardwareMode = DetectContentHardwareModeWithOptions(
		(game && game->path) ? game->path : nullptr);
	g_core.contentVideoStandard =
		g_core.contentHardwareMode == kATHardwareMode_5200
			? kATVideoStandard_NTSC
			: kATVideoStandard_PAL;

	if (!InitSimulator())
		return false;

	ReadCoreOptions();
	ApplyPendingResetOptions(true);
	RegisterPerformanceLevel();
	RegisterFrameTimeCallback();

	if (game && game->path && *game->path) {
		if (HasExtension(game->path, "m3u")) {
			if (!LoadM3U(game->path)) {
				CleanupAfterLoadFailure();
				return false;
			}

			ApplyPendingInitialDiskSelection();
			if (!MountDiskIndex(g_core.diskIndex)) {
				CleanupAfterLoadFailure();
				return false;
			}
		} else {
			ATImageLoadContext ctx {};
			ATCartLoadContext cartLoadCtx {};
			std::string loadPath = game->path;
			std::string savePath;
			if (IsDiskPath(game->path)) {
				const ATDiskImageFormat sidecarFormat =
					GetDiskImageFormatFromPath(game->path);
				savePath = MakeDiskSavePath(game->path, sidecarFormat);
				loadPath = GetDiskLoadPath(game->path, savePath);
			} else {
				ApplyCartMapperOverride(game->path, ctx, cartLoadCtx);
			}
			bool loaded = false;
			try {
				const VDStringW wpath = VDTextU8ToW(VDStringSpanA(loadPath.c_str()));
				loaded = g_sim.Load(wpath.c_str(),
					IsDiskPath(game->path) ? GetDiskMediaWriteMode()
						: kATMediaWriteMode_RO,
					&ctx);
			} catch(...) {
			}

			if (!loaded) {
				CleanupAfterLoadFailure();
				return false;
			}

			if (IsDiskPath(game->path)) {
				g_core.diskImages.clear();
				g_core.diskImages.push_back({ game->path, GetPathLabel(game->path) });
				g_core.diskIndex = 0;
				g_core.diskEjected = false;
				UpdateCoreOptionVisibility();
				TrackMountedDisk(game->path, savePath);
				ApplyPendingInitialDiskSelection();
			} else {
				ClearMountedDiskTracking();
				ClearPendingInitialDisk();
			}
		}
	} else {
		ClearMountedDiskTracking();
		ClearPendingInitialDisk();
	}

	g_sim.ColdReset();
	g_sim.Resume();
	g_core.gameLoaded = true;
	RefreshSerializeFixedSize();
	ApplyEnabledCheats();
	RefreshSystemRam();

	return true;
}

RETRO_API void retro_unload_game(void) {
	if (g_core.simulatorInitialized) {
		ReleaseInput();
		if (!SaveMountedDiskIfDirty()) {
			ATLibretroLog(RETRO_LOG_WARN,
				"disk sidecar save failed during unload; changes may be lost\n");
		}
		g_sim.Pause();
		g_sim.UnloadAll();
		ClearDiskLeds();
	}

	ClearLoadedContentState();
}

RETRO_API void retro_run(void) {
	// Drain the cooperative lazy-timer scheduler (libretro_time.cpp).
	// Disk auto-flush, IDE flush and virtual-folder file close are
	// VDLazyTimer callbacks; they are dispatched only from here, on the
	// frontend's core thread, matching the main-thread contract in
	// <vd2/system/time.h>.  Timers therefore do not fire while the
	// frontend has the core paused, which is intentional.
	ATLibretroLazyTimerTick();

	if (g_inputPoll)
		g_inputPoll();

	ApplyUpdatedCoreOptions();

	bool ranFrame = false;
	if (g_core.gameLoaded) {
		UpdateInput();
		ApplyEnabledCheats();

		for (int guard = 0; guard < kMaxAdvancePerFrame; ++guard) {
			const ATSimulator::AdvanceResult r = g_sim.Advance(false);

			if (g_core.nullDisplay
				&& ATLibretroNullVideoDisplayConsumeFramePosted(g_core.nullDisplay))
				break;

			if (r == ATSimulator::kAdvanceResult_Stopped)
				break;
			if (r == ATSimulator::kAdvanceResult_WaitingForFrame)
				break;
		}

		ApplyEnabledCheats();
		SubmitCurrentFrame();
		RefreshSystemRam();
		InvalidateSerializeCache();
		ranFrame = true;
	} else
	if (g_video)
		g_video(nullptr, 0, 0, 0);

	if (!ranFrame && g_audioBatch)
		g_audioBatch(nullptr, 0);
	else if (!ranFrame && g_audioSample)
		g_audioSample(0, 0);
}

RETRO_API size_t retro_serialize_size(void) {
	if (!g_core.simulatorInitialized || !g_core.gameLoaded)
		return 0;

	return g_core.serializeFixedSize;
}

RETRO_API bool retro_serialize(void *data, size_t size) {
	if (!g_core.serializeCacheValid && !BuildSerializeCache())
		return false;

	if (!data || size < g_core.serializeCache.size())
		return false;

	std::memcpy(data, g_core.serializeCache.data(), g_core.serializeCache.size());
	return true;
}

RETRO_API bool retro_unserialize(const void *data, size_t size) {
	const bool ok = LoadSerializedState(data, size);
	if (ok) {
		ApplyEnabledCheats();
		RefreshSystemRam();
	}
	return ok;
}

RETRO_API void retro_cheat_reset(void) {
	g_core.cheats.clear();
}

RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char *code) {
	if (index >= kMaxCheats)
		return;

	if (index >= g_core.cheats.size())
		g_core.cheats.resize(index + 1);

	CoreState::Cheat& cheat = g_core.cheats[index];
	cheat = {};
	cheat.enabled = enabled;
	if (code)
		cheat.code = code;

	if (!ParseCheatCode(code, cheat.address, cheat.value)) {
		cheat.enabled = false;
		return;
	}

	ApplyCheat(cheat);
	RefreshSystemRam();
}

RETRO_API bool retro_load_game_special(unsigned gameType,
	const struct retro_game_info *info, size_t numInfo)
{
	if (gameType != kSubsystemCartDiskId || !info || numInfo != 2)
		return false;

	if (!info[0].path || !*info[0].path || !info[1].path || !*info[1].path)
		return false;

	if (!IsDiskPath(info[1].path) && !HasExtension(info[1].path, "m3u"))
		return false;

	retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
	if (g_env && !g_env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
		return false;

	g_core.contentHardwareMode = DetectContentHardwareModeWithOptions(info[0].path);
	g_core.contentVideoStandard =
		g_core.contentHardwareMode == kATHardwareMode_5200
			? kATVideoStandard_NTSC
			: kATVideoStandard_PAL;

	if (!InitSimulator())
		return false;

	ReadCoreOptions();
	ApplyPendingResetOptions(true);
	RegisterPerformanceLevel();
	RegisterFrameTimeCallback();

	ATImageLoadContext cartImageCtx {};
	ATCartLoadContext cartLoadCtx {};
	ApplyCartMapperOverride(info[0].path, cartImageCtx, cartLoadCtx);
	bool cartLoaded = false;
	try {
		const VDStringW cartPath = VDTextU8ToW(VDStringSpanA(info[0].path));
		cartLoaded = g_sim.Load(cartPath.c_str(), kATMediaWriteMode_RO,
			&cartImageCtx);
	} catch(...) {
	}

	if (!cartLoaded) {
		CleanupAfterLoadFailure();
		return false;
	}

	ClearMountedDiskTracking();
	ClearPendingInitialDisk();

	if (HasExtension(info[1].path, "m3u")) {
		if (!LoadM3U(info[1].path)) {
			CleanupAfterLoadFailure();
			return false;
		}
	} else {
		g_core.diskImages.clear();
		g_core.diskImages.push_back({ info[1].path, GetPathLabel(info[1].path) });
		g_core.diskIndex = 0;
		g_core.diskEjected = false;
		UpdateCoreOptionVisibility();
	}

	ApplyPendingInitialDiskSelection();
	if (!MountDiskIndex(g_core.diskIndex)) {
		CleanupAfterLoadFailure();
		return false;
	}

	g_sim.ColdReset();
	g_sim.Resume();
	g_core.gameLoaded = true;
	RefreshSerializeFixedSize();
	ApplyEnabledCheats();
	RefreshSystemRam();

	return true;
}

RETRO_API unsigned retro_get_region(void) {
	if (g_core.simulatorInitialized && g_sim.IsVideo50Hz())
		return RETRO_REGION_PAL;
	return RETRO_REGION_NTSC;
}

void ATLibretroSetDiskLedState(uint32 index, bool active) {
	if (g_setLedState)
		g_setLedState((int)index, active ? 1 : 0);
}

RETRO_API void *retro_get_memory_data(unsigned id) {
	// Cartridge battery/EEPROM RAM is owned by cartridge-specific emulation
	// devices and has no stable generic backing pointer to expose here.
	if (id == RETRO_MEMORY_SAVE_RAM)
		return nullptr;

	if (id == RETRO_MEMORY_SYSTEM_RAM) {
		if (!g_core.simulatorInitialized || !g_core.gameLoaded)
			return nullptr;

		if (!g_core.systemRamValid)
			RefreshSystemRam();

		return g_core.systemRamValid ? g_core.systemRam.data() : nullptr;
	}

	return nullptr;
}

RETRO_API size_t retro_get_memory_size(unsigned id) {
	if (id == RETRO_MEMORY_SAVE_RAM)
		return 0;

	if (id == RETRO_MEMORY_SYSTEM_RAM)
		return retro_get_memory_data(id) ? g_core.systemRam.size() : 0;

	return 0;
}

}
