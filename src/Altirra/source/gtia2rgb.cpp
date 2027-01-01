// AltirraSDL GTIA2RGB 1.2 device. GPL-2.0-or-later.
#include <stdafx.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <string_view>
#include <vector>
#include <at/atcore/deviceimpl.h>
#include <at/atcore/devicesnapshot.h>
#include <at/atcore/devicevideo.h>
#include <at/atcore/propertyset.h>
#include <at/atcore/savestate.h>
#include <at/atcore/snapshotimpl.h>
#include <vd2/Kasumi/pixmap.h>
#include "antic.h"
#include "gtia.h"
#include "gtiarenderer.h"
#include "memorymanager.h"

namespace {

constexpr int kColorClocks = 228;
constexpr int kWidth = kColorClocks * 4;
constexpr int kHeight = 240;
constexpr int kLinePixels = kWidth / 2;
constexpr int kVisibleLeft = 144;
constexpr int kVisibleRight = 896;
constexpr int kTextHeight = 8;
constexpr int kMaxHalfColumns = 44;
constexpr int kFontSize = 2048;
constexpr uint8 kCOLEnable = 0x40;

struct Chroma {
	sint16 r, g, b;
};

#include "gtia2rgb_colors.inl"

constexpr uint32 PackRgb(int r, int g, int b) {
	return uint32(r) << 16 | uint32(g) << 8 | uint32(b);
}

constexpr uint32 AtariRgb(bool pal, uint8 color, uint8 previousHue,
	bool odd, bool blend)
{
	const uint32 hue = color >> 4;
	const uint32 other = blend ? previousHue : hue;
	const uint32 low = std::min(hue, other);
	const uint32 high = std::max(hue, other);
	const Chroma& offset = pal
		? kPalChroma[odd ? hue * 16 + other : other * 16 + hue]
		: kNtscChroma[low * (33 - low) / 2 + high - low];
	const int luma = (color & 15) * 14;
	return PackRgb(std::clamp(luma + offset.r, 0, 255),
		std::clamp(luma + offset.g, 0, 255),
		std::clamp(luma + offset.b, 0, 255));
}

static_assert(AtariRgb(false, 0x4A, 4, false, false) == 0xE2666B);
static_assert(AtariRgb(true, 0x4A, 4, false, false) == 0xCE5ADD);
static_assert(AtariRgb(false, 0x4A, 8, false, true) == 0xB66ACA);
static_assert(AtariRgb(true, 0x4A, 8, true, true) == 0x9172FF);

constexpr uint32 CgaRgb(int code) {
	const int intensity = (code & 8) ? 5 : 0;
	return PackRgb(17 * (intensity + ((code & 4) ? 10 : 0)),
		17 * (code == 6 ? 5 : intensity + ((code & 2) ? 10 : 0)),
		17 * (intensity + ((code & 1) ? 10 : 0)));
}

enum class Setting : uint8 { Off, User, On };
enum class Blend : uint8 { Off, Auto, Full };

struct Options {
	bool pal = false;
	Blend blending = Blend::Off;
	Setting hgate = Setting::Off;
	Setting luma0 = Setting::Off;
	Setting hrBicolor = Setting::Off;
	bool buzzer = false;
};

struct TextGroup {
	std::array<std::array<uint8, kMaxHalfColumns>, kTextHeight> bytes {};
	std::array<uint8, kTextHeight> widths {};
	uint16 leftClock = 48;
};

struct SavedState final
	: ATSnapExchangeObject<SavedState, "ATSaveStateGTIA2RGB"> {
	uint8 control = 0;
	uint16 fontAddress = 0;
	uint8 phase = kTextHeight;
	uint8 writeGroup = 0;
	uint8 font[kFontSize] {};
	uint8 groupBytes[2 * kTextHeight * kMaxHalfColumns] {};
	uint8 groupWidths[2 * kTextHeight] {};
	uint32 groupLeft[2] {};
	uint8 history[kLinePixels] {};
	uint8 historyFlags = 0;
	uint32 options = 0;
	uint32 pendingOptions = 0;
	uint32 menu = 0;
	vdrefptr<ATSaveStateMemoryBuffer> pixels;

	template<ATExchanger T> void Exchange(T& ex) {
		ex.Transfer("control", &control);
		ex.Transfer("font_address", &fontAddress);
		ex.Transfer("phase", &phase);
		ex.Transfer("write_group", &writeGroup);
		ex.TransferArray("font", font);
		ex.TransferArray("group_bytes", groupBytes);
		ex.TransferArray("group_widths", groupWidths);
		ex.TransferArray("group_left", groupLeft);
		ex.TransferArray("history", history);
		ex.Transfer("history_flags", &historyFlags);
		ex.Transfer("options", &options);
		ex.Transfer("pending_options", &pendingOptions);
		ex.Transfer("menu", &menu);
		ex.Transfer("pixels", &pixels);
	}
};

class Device final : public ATDeviceT<IATDeviceVideoOutput, IATDeviceSnapshot> {
public:
	Device();
	void GetDeviceInfo(ATDeviceInfo& info) override;
	void GetSettingsBlurb(VDStringW& text) override;
	void GetSettings(ATPropertySet& settings) override;
	bool SetSettings(const ATPropertySet& settings) override;
	void Init() override;
	void Shutdown() override;
	void ColdReset() override;

	const char *GetName() const override { return "gtia2rgb"; }
	const wchar_t *GetDisplayName() const override { return L"GTIA2RGB 1.2"; }
	void Tick(uint32 ticks) override;
	void UpdateFrame() override;
	const VDPixmap& GetFrameBuffer() override { return mOutput; }
	const ATDeviceVideoInfo& GetVideoInfo() override { return mVideoInfo; }
	vdpoint32 PixelToCaretPos(const vdpoint32& pixel) override;
	vdrect32 CharToPixelRect(const vdrect32& rect) override;
	int ReadRawText(uint8 *dst, int x, int y, int count) override;
	uint32 GetActivityCounter() override { return mActivity; }

	void LoadState(const IATObjectState *state, ATSnapshotContext&) override;
	vdrefptr<IATObjectState> SaveState(ATSnapshotContext&) const override;

private:
	sint32 ReadByte(uint32 address) const;
	bool WriteByte(uint32 address, uint8 value);
	void EndLine(uint32 line, uint32 mode, uint32 leftClock,
		const uint8 *bytes, uint32 count);
	void DrawBase(uint32 *dst, int line, uint32 mode);
	void DrawText(uint32 *dst, int phase, bool odd);
	void DrawSprites(uint32 *dst, bool odd);
	void UpdateMenu(uint8 switches);
	void DrawMenu();
	void UpdateTiming();
	static uint32 PackOptions(const Options& options);
	static Options UnpackOptions(uint32 value);

	ATAnticEmulator *mpAntic = nullptr;
	ATGTIAEmulator *mpGTIA = nullptr;
	ATMemoryManager *mpMemory = nullptr;
	ATMemoryLayer *mpRegisters = nullptr;
	IATDeviceVideoManager *mpVideo = nullptr;
	ATAnticEmulator::ModeFLineFn mLineCallback;
	Options mOptions;
	Options mPendingOptions;
	std::array<uint8, kFontSize> mFont {};
	std::array<TextGroup, 2> mText {};
	std::array<uint8, kLinePixels> mHistory {};
	std::vector<uint32> mFront;
	std::vector<uint32> mBack;
	VDPixmap mOutput {};
	ATDeviceVideoInfo mVideoInfo {};
	uint16 mFontAddress = 0;
	uint8 mControl = 0;
	uint8 mPhase = kTextHeight;
	uint8 mWriteGroup = 0;
	bool mPreviousQualified = false;
	bool mHistoryValid = false;
	uint32 mActivity = 0;
	uint32 mRenderedChange = uint32(-1);
	uint16 mMenuTimer = 0;
	uint8 mMenuRow = 0;
	uint8 mPreviousSwitches = 7;
	enum class Menu : uint8 { Idle, Hold, Release, Active };
	Menu mMenu = Menu::Idle;
};

void CreateGTIA2RGB(const ATPropertySet& settings, IATDevice **out) {
	vdrefptr device { new Device };
	device->SetSettings(settings);
	*out = device.release();
}

} // namespace

extern const ATDeviceDefinition g_ATDeviceDefGTIA2RGB {
	"gtia2rgb", "gtia2rgb", L"GTIA2RGB 1.2", CreateGTIA2RGB
};

namespace {

Device::Device()
	: mFront(kWidth * kHeight), mBack(kWidth * kHeight)
{
	mVideoInfo.mbSignalPassThrough = true;
	mVideoInfo.mVertScanRate = 60.0f;
	mVideoInfo.mDisplayArea = vdrect32(kVisibleLeft, 0, kVisibleRight, kHeight);
	mVideoInfo.mFrameBufferLayoutChangeCount = 1;
	mLineCallback = [this](uint32 line, uint32 mode, uint32 leftClock,
		const uint8 *bytes, uint32 count) {
		EndLine(line, mode, leftClock, bytes, count);
	};
	UpdateTiming();
}

void Device::GetDeviceInfo(ATDeviceInfo& info) {
	info.mpDef = &g_ATDeviceDefGTIA2RGB;
}

void Device::GetSettingsBlurb(VDStringW& text) {
	text.sprintf(L"%ls palette", mOptions.pal ? L"PAL" : L"NTSC");
}

void Device::GetSettings(ATPropertySet& settings) {
	settings.SetBool("pal", mOptions.pal);
	settings.SetUint32("blending", uint32(mOptions.blending));
	settings.SetUint32("hgate", uint32(mOptions.hgate));
	settings.SetUint32("luma0", uint32(mOptions.luma0));
	settings.SetUint32("hrbicolor", uint32(mOptions.hrBicolor));
	settings.SetBool("buzzer", mOptions.buzzer);
}

bool Device::SetSettings(const ATPropertySet& settings) {
	mOptions.pal = settings.GetBool("pal", false);
	mOptions.blending = Blend(std::min(settings.GetUint32("blending", 0), 2u));
	mOptions.hgate = Setting(std::min(settings.GetUint32("hgate", 0), 2u));
	mOptions.luma0 = Setting(std::min(settings.GetUint32("luma0", 0), 2u));
	mOptions.hrBicolor = Setting(std::min(settings.GetUint32("hrbicolor", 0), 2u));
	mOptions.buzzer = settings.GetBool("buzzer", false);
	return true;
}

void Device::Init() {
	auto *video = GetService<IATDeviceVideoManager>();
	if (video->GetOutputByName(GetName()))
		throw MyError("Only one GTIA2RGB can be attached.");

	mpAntic = GetService<ATAnticEmulator>();
	mpGTIA = GetService<ATGTIAEmulator>();
	mpMemory = GetService<ATMemoryManager>();

	ATMemoryHandlerTable handlers {};
	handlers.mpThis = this;
	handlers.mbPassReads = true;
	handlers.mbPassWrites = true;
	handlers.BindDebugReadHandler<&Device::ReadByte>();
	handlers.BindReadHandler<&Device::ReadByte>();
	handlers.BindWriteHandler<&Device::WriteByte>();
	mpRegisters = mpMemory->CreateLayer(kATMemoryPri_HardwareOverlay,
		handlers, 0xD0, 1);
	mpMemory->SetLayerName(mpRegisters, "GTIA2RGB");
	mpMemory->SetLayerModes(mpRegisters, kATMemoryAccessMode_RW);

	mpAntic->OnModeFLine().Add(&mLineCallback);
	mpVideo = video;
	mpVideo->AddVideoOutput(this);
}

void Device::Shutdown() {
	if (mpVideo)
		mpVideo->RemoveVideoOutput(this);
	if (mpAntic)
		mpAntic->OnModeFLine().Remove(&mLineCallback);
	if (mpRegisters)
		mpMemory->DeleteLayerPtr(&mpRegisters);
	mpVideo = nullptr;
	mpAntic = nullptr;
	mpGTIA = nullptr;
	mpMemory = nullptr;
}

void Device::ColdReset() {
	mFont.fill(0);
	mFontAddress = 0;
	mControl = 0;
	mPhase = kTextHeight;
	mWriteGroup = 0;
	mText = {};
	mHistoryValid = false;
	mMenu = Menu::Idle;
	mMenuTimer = 0;
	mPreviousSwitches = 7;
	mVideoInfo.mbSignalValid = false;
	std::fill(mFront.begin(), mFront.end(), 0);
	std::fill(mBack.begin(), mBack.end(), 0);
	++mVideoInfo.mFrameBufferChangeCount;
}

sint32 Device::ReadByte(uint32 address) const {
	// All five decoded address bits are the ones presented to GTIA.
	switch (address & 31) {
		case 0x1C: return 1;
		case 0x1D: return 2;
		case 0x1E: return 10;
	}
	return -1;
}

bool Device::WriteByte(uint32 address, uint8 value) {
	switch (address & 31) {
		case 0x10:
			mFontAddress = uint16(value) << 3;
			break;
		case 0x11:
			mFontAddress = (mFontAddress & ~7) | (value & 7);
			break;
		case 0x1D:
			if ((value ^ mControl) & kCOLEnable)
				mPhase = kTextHeight;
			if ((value ^ mControl) & 0x78)
				++mActivity;
			mControl = value & 0x78;
			break;
		case 0x1E:
			if (mControl & kCOLEnable) {
				mFont[mFontAddress] = value;
				mFontAddress = (mFontAddress + 1) & (kFontSize - 1);
			}
			break;
	}
	// GTIA still sees the writes to GRAFM, COLPM0 and HITCLR.
	return false;
}

void Device::EndLine(uint32 line, uint32 mode, uint32 leftClock,
	const uint8 *bytes, uint32 count)
{
	if (line == 8) {
		mPhase = kTextHeight;
		mWriteGroup = 0;
		mText = {};
		mHistoryValid = false;
	}

	auto *dst = mBack.data() + (line - 8) * kWidth;
	DrawBase(dst, line, mode);
	if (!(mControl & kCOLEnable))
		return;

	// The first mode-F line locks the eight-scanline group phase. In each
	// group the new character/attribute planes use the opposite buffer.
	if (mPhase == kTextHeight && count)
		mPhase = 0;
	if (mPhase == kTextHeight)
		return;

	const uint8 background = uint8(mpGTIA->ReadBackWriteRegister(0x1A)) & 0xFE;
	std::fill(dst + kVisibleLeft, dst + kVisibleRight,
		AtariRgb(mOptions.pal, background, 0, (line & 1) != 0, false));
	auto& group = mText[mWriteGroup];
	if (!mPhase)
		group = {};
	if (count) {
		group.widths[mPhase] = uint8(count);
		std::copy_n(bytes, count, group.bytes[mPhase].begin());
		if (!mPhase)
			group.leftClock = uint16(leftClock);
	}

	DrawText(dst, mPhase, (line & 1) != 0);
	if ((mpGTIA->ReadBackWriteRegister(0x1B) & 0xCF) == 1)
		DrawSprites(dst, (line & 1) != 0);
	if (++mPhase == kTextHeight) {
		mPhase = 0;
		mWriteGroup ^= 1;
	}
}

void Device::DrawBase(uint32 *dst, int line, uint32 mode) {
	const uint8 *indexed = mpGTIA->GetIndexedScanline();
	const uint8 background = uint8(mpGTIA->ReadBackWriteRegister(0x1A)) & 0xFE;
	const uint8 prior = uint8(mpGTIA->ReadBackWriteRegister(0x1B));
	const bool qualified = (prior & 0xC0) == 0x40;
	const bool blend = mHistoryValid && (mOptions.blending == Blend::Full
		|| (mOptions.blending == Blend::Auto && (qualified || mPreviousQualified)));
	const bool odd = (line & 1) != 0;
	const auto option = [&](Setting setting, uint8 mask) {
		return setting == Setting::On || (setting == Setting::User
			&& !(mControl & kCOLEnable) && (mControl & mask));
	};
	const bool hires = (mode == 2 || mode == 3 || mode == 15) && !(prior & 0xC0);
	const bool bicolor = hires && option(mOptions.hrBicolor, 0x10);
	const bool luma0 = option(mOptions.luma0, 0x20);
	const bool hgate = option(mOptions.hgate, 0x08);
	const uint8 pf1 = uint8(mpGTIA->ReadBackWriteRegister(0x17));
	const uint8 pf2 = uint8(mpGTIA->ReadBackWriteRegister(0x18));
	const uint8 *merge = mpGTIA->GetScanlineMergeBuffer();
	const uint8 *hiresData = mpGTIA->GetScanlineHiresData();
	const bool wide = (mpAntic->ReadBackWriteRegister(0) & 3) == 3;

	for (int x = 0; x < kLinePixels; ++x) {
		uint8 color = indexed ? indexed[x] : background;
		const int clock = x / 2;
		if (hgate && wide && clock >= 220) {
			color = background;
		} else if (hires && merge[clock] == ATGTIA::PF2) {
			const bool set = (hiresData[clock] & (2 >> (x & 1))) != 0;
			if (bicolor && set)
				color = (color & 15) | (pf1 & 0xF0);
			if (luma0)
				color |= (set ? pf1 : pf2) & 1;
		} else if (luma0 && !(prior & 0xC0)) {
			const int source = merge[clock] ? std::countr_zero(unsigned(merge[clock])) : 8;
			const int reg = source == 8 ? 0x1A
				: source < 4 ? 0x16 + source : 0x12 + source - 4;
			color |= uint8(mpGTIA->ReadBackWriteRegister(reg)) & 1;
		}
		const uint32 rgb = AtariRgb(mOptions.pal, color, mHistory[x], odd, blend);
		mHistory[x] = color >> 4;
		dst[x * 2] = dst[x * 2 + 1] = rgb;
	}
	mPreviousQualified = qualified;
	mHistoryValid = indexed != nullptr;
}

void Device::DrawText(uint32 *dst, int phase, bool odd) {
	const auto& group = mText[mWriteGroup ^ 1];
	const int left = group.leftClock * 4;
	const unsigned mode = ((mControl >> 4) & 2) | ((mControl >> 3) & 1);
	const uint8 pf1 = uint8(mpGTIA->ReadBackWriteRegister(0x17));
	const uint8 pf2 = uint8(mpGTIA->ReadBackWriteRegister(0x18));

	for (int half = 0, x = left; half < 2; ++half) {
		for (int cell = 0; cell < group.widths[half]; ++cell, x += 8) {
			const uint8 glyph = mFont[group.bytes[half][cell] * 8 + phase];
			const uint8 first = group.bytes[2 + half][cell];
			const uint8 second = group.bytes[4 + half][cell];
			const uint8 third = group.bytes[6 + half][cell];
			uint32 colors[2];
			for (int fg = 0; fg < 2; ++fg) {
				const auto nibble = [fg](uint8 value) {
					return fg ? value & 15 : value >> 4;
				};
				switch (mode) {
					case 0: {
						const uint8 color = !fg ? pf2 : (pf1 & 15)
							| ((mControl & 0x10 ? pf1 : pf2) & 0xF0);
						colors[fg] = AtariRgb(mOptions.pal, color, 0, odd, false);
						break;
					}
					case 1:
						colors[fg] = AtariRgb(mOptions.pal,
							uint8((nibble(first) << 4) | nibble(second)),
							0, odd, false);
						break;
					case 2:
						colors[fg] = CgaRgb(nibble(first));
						break;
					case 3:
						colors[fg] = PackRgb(nibble(first) * 17,
							nibble(second) * 17, nibble(third) * 17);
						break;
				}
			}
			for (int bit = 0; bit < 8; ++bit)
				dst[x + bit] = colors[(glyph >> (7 - bit)) & 1];
		}
	}
}

void Device::DrawSprites(uint32 *dst, bool odd) {
	const auto *merge = mpGTIA->GetScanlineMergeBuffer();
	const uint8 prior = uint8(mpGTIA->ReadBackWriteRegister(0x1B));
	const uint8 mask = (prior & 16) ? 0xF8 : 0xF0;
	for (int x = 34; x < 222;) {
		const uint8 active = merge[x] & mask;
		if (!active) {
			++x;
			continue;
		}
		int color = 0;
		for (int player = 0; player < 4; ++player) {
			if (!(active & (0x10 << player)))
				continue;
			color = mpGTIA->ReadBackWriteRegister(0x12 + player);
			if ((prior & 32) && !(player & 1) && (active & (0x20 << player)))
				color |= mpGTIA->ReadBackWriteRegister(0x13 + player);
			break;
		}
		if (active == 8)
			color = mpGTIA->ReadBackWriteRegister(0x19);
		const int start = x++;
		while (x < 222 && (merge[x] & mask) == active)
			++x;
		std::fill_n(dst + start * 4, (x - start) * 2,
			AtariRgb(mOptions.pal, uint8(color), 0, odd, false));
	}
}

void Device::UpdateMenu(uint8 switches) {
	switch (mMenu) {
		case Menu::Idle:
			if (!switches) {
				mMenu = Menu::Hold;
				mMenuTimer = 0;
			}
			break;
		case Menu::Hold:
			if (switches)
				mMenu = Menu::Idle;
			else if (++mMenuTimer >= 100) {
				mMenu = Menu::Release;
				mMenuRow = 0;
				mPendingOptions = mOptions;
			}
			break;
		case Menu::Release:
			if (switches == 7) {
				mMenu = Menu::Active;
				mMenuTimer = 0;
			}
			break;
		case Menu::Active: {
			const bool pressed = switches != 7 && mPreviousSwitches == 7;
			if (++mMenuTimer >= 500 || (pressed && switches == 6)) {
				mOptions = mPendingOptions;
				mMenu = Menu::Idle;
				NotifyStatusChanged();
			} else if (pressed && switches == 3) {
				mMenuRow = (mMenuRow + 1) % 6;
				mMenuTimer = 0;
			} else if (pressed && switches == 5) {
				switch (mMenuRow) {
					case 0: mPendingOptions.pal = !mPendingOptions.pal; break;
					case 1: mPendingOptions.blending =
						Blend((uint8(mPendingOptions.blending) + 1) % 3); break;
					case 2: mPendingOptions.hgate =
						Setting((uint8(mPendingOptions.hgate) + 1) % 3); break;
					case 3: mPendingOptions.luma0 =
						Setting((uint8(mPendingOptions.luma0) + 1) % 3); break;
					case 4: mPendingOptions.hrBicolor =
						Setting((uint8(mPendingOptions.hrBicolor) + 1) % 3); break;
					case 5: mPendingOptions.buzzer = !mPendingOptions.buzzer; break;
				}
				mMenuTimer = 0;
			}
			break;
		}
	}
	mPreviousSwitches = switches;
}

void Device::DrawMenu() {
	// Six option labels, drawn with an independent 5 x 7 raster font.
	static constexpr uint8 letters[26][7] = {
		{14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
		{14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
		{31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
		{14,17,16,23,17,17,14}, {17,17,17,31,17,17,17},
		{14,4,4,4,4,4,14}, {7,2,2,2,2,18,12},
		{17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
		{17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
		{14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
		{14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
		{15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
		{17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
		{17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
		{17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
	};
	static constexpr uint8 zero[] = {14,17,19,21,25,17,14};
	static constexpr uint8 colon[] = {0,4,4,0,4,4,0};
	static constexpr uint8 blank[7] {};
	static constexpr std::string_view names[] = {
		"PALETTE:", "BLENDING:", "HGATE:", "LUMA0:", "HRBICOLOR:", "BUZZER:"
	};
	static constexpr std::string_view settings[] = {"OFF", "USER", "ON"};
	static constexpr std::string_view blends[] = {"OFF", "AUTO", "FULL"};
	const std::string_view values[] = {
		mPendingOptions.pal ? "PAL" : "NTSC",
		blends[uint8(mPendingOptions.blending)],
		settings[uint8(mPendingOptions.hgate)], settings[uint8(mPendingOptions.luma0)],
		settings[uint8(mPendingOptions.hrBicolor)], mPendingOptions.buzzer ? "ON" : "OFF",
	};
	for (int row = 0; row < 6; ++row) {
		const std::string_view words[] = {names[row], values[row]};
		const uint32 ink = row == mMenuRow ? 0xFFFF55 : 0xFFFFFF;
		for (int y = 0; y < 9; ++y) {
			auto *dst = &mFront[(32 + row * 10 + y) * kWidth + 184];
			std::fill_n(dst, 204, 0);
			if (y < 1 || y > 7)
				continue;
			for (int word = 0; word < 2; ++word) {
				int x = word * 132 + 4;
				for (const char c : words[word]) {
					const uint8 *glyph = c >= 'A' && c <= 'Z' ? letters[c - 'A']
						: c == '0' ? zero : c == ':' ? colon : blank;
					for (int bit = 0; bit < 5; ++bit) {
						if (glyph[y - 1] & (16 >> bit))
							dst[x + bit * 2] = dst[x + bit * 2 + 1] = ink;
					}
					x += 12;
				}
			}
		}
	}
}

void Device::Tick(uint32 ticks) {
	mFront.swap(mBack);
	UpdateMenu(mpGTIA->GetConsoleSwitchInputState() & 7);
	if (mMenu == Menu::Release || mMenu == Menu::Active)
		DrawMenu();
	const bool passthrough = mpGTIA->GetVBXE() && !(mControl & kCOLEnable)
		&& mMenu != Menu::Release && mMenu != Menu::Active;
	if (!mVideoInfo.mbSignalValid || mVideoInfo.mbSignalPassThrough != passthrough)
		++mActivity;
	mVideoInfo.mbSignalPassThrough = passthrough;
	mVideoInfo.mbSignalValid = true;
	mVideoInfo.mVertScanRate = 300.0f / float(ticks);
	++mVideoInfo.mFrameBufferChangeCount;
	UpdateTiming();
}

void Device::UpdateTiming() {
	const bool fifty = mVideoInfo.mVertScanRate < 55.0f;
	mVideoInfo.mHorizScanRate = fifty ? 15625.0f : 15734.0f;
	mVideoInfo.mPixelAspectRatio = ATGTIAEmulator::GetNativePixelAspectRatio(fifty) * 0.5;
}

void Device::UpdateFrame() {
	if (mRenderedChange == mVideoInfo.mFrameBufferChangeCount)
		return;
	mRenderedChange = mVideoInfo.mFrameBufferChangeCount;
	mOutput.w = kWidth;
	mOutput.h = kHeight;
	mOutput.pitch = kWidth * sizeof(uint32);
	mOutput.format = nsVDPixmap::kPixFormat_XRGB8888;
	mOutput.data = mFront.data();
}

vdpoint32 Device::PixelToCaretPos(const vdpoint32&) { return {0, 0}; }
vdrect32 Device::CharToPixelRect(const vdrect32&) { return {0, 0, 0, 0}; }
int Device::ReadRawText(uint8 *, int, int, int) { return 0; }

uint32 Device::PackOptions(const Options& options) {
	return uint32(options.pal) | (uint32(options.blending) << 1)
		| (uint32(options.hgate) << 3) | (uint32(options.luma0) << 5)
		| (uint32(options.hrBicolor) << 7) | (uint32(options.buzzer) << 9);
}

Options Device::UnpackOptions(uint32 value) {
	return {
		.pal = (value & 1) != 0,
		.blending = Blend(std::min((value >> 1) & 3, 2u)),
		.hgate = Setting(std::min((value >> 3) & 3, 2u)),
		.luma0 = Setting(std::min((value >> 5) & 3, 2u)),
		.hrBicolor = Setting(std::min((value >> 7) & 3, 2u)),
		.buzzer = (value & 512) != 0,
	};
}

vdrefptr<IATObjectState> Device::SaveState(ATSnapshotContext&) const {
	vdrefptr state { new SavedState };
	state->control = mControl;
	state->fontAddress = mFontAddress;
	std::copy(mFont.begin(), mFont.end(), state->font);
	state->phase = mPhase;
	state->writeGroup = mWriteGroup;
	for (size_t group = 0; group < mText.size(); ++group) {
		state->groupLeft[group] = mText[group].leftClock;
		for (size_t y = 0; y < kTextHeight; ++y) {
			const size_t index = group * kTextHeight + y;
			state->groupWidths[index] = mText[group].widths[y];
			std::copy(mText[group].bytes[y].begin(), mText[group].bytes[y].end(),
				state->groupBytes + index * kMaxHalfColumns);
		}
	}
	std::copy(mHistory.begin(), mHistory.end(), state->history);
	state->historyFlags = uint8(mHistoryValid) | (uint8(mPreviousQualified) << 1);
	state->options = PackOptions(mOptions);
	state->pendingOptions = PackOptions(mPendingOptions);
	state->menu = uint32(mMenu) | (uint32(mMenuRow) << 2)
		| (uint32(mPreviousSwitches) << 5) | (uint32(mMenuTimer) << 8);
	state->pixels = new ATSaveStateMemoryBuffer;
	state->pixels->mpDirectName = L"gtia2rgb-frame.bin";
	auto& pixels = state->pixels->GetWriteBuffer();
	const size_t size = mBack.size() * sizeof(uint32);
	pixels.resize(size * 2);
	memcpy(pixels.data(), mFront.data(), size);
	memcpy(pixels.data() + size, mBack.data(), size);
	return state;
}

void Device::LoadState(const IATObjectState *state, ATSnapshotContext&) {
	if (!state) {
		ColdReset();
		return;
	}
	const auto& s = atser_cast<const SavedState&>(*state);
	const size_t size = mBack.size() * sizeof(uint32);
	if (s.fontAddress >= kFontSize || s.phase > kTextHeight || s.writeGroup > 1
		|| ((s.menu >> 2) & 7) >= 6 || (s.menu >> 8) > 500
		|| !s.pixels || s.pixels->GetReadBuffer().size() != size * 2)
		throw ATInvalidSaveStateException();

	for (size_t group = 0; group < mText.size(); ++group) {
		const size_t base = group * kTextHeight;
		const uint32 width = s.groupWidths[base] + s.groupWidths[base + 1];
		if (s.groupLeft[group] >= kColorClocks
			|| s.groupLeft[group] * 4 + width * 8 > kWidth)
			throw ATInvalidSaveStateException();
		mText[group].leftClock = uint16(s.groupLeft[group]);
		for (size_t y = 0; y < kTextHeight; ++y) {
			const size_t index = group * kTextHeight + y;
			if (s.groupWidths[index] > kMaxHalfColumns)
				throw ATInvalidSaveStateException();
			mText[group].widths[y] = s.groupWidths[index];
			std::copy_n(s.groupBytes + index * kMaxHalfColumns,
				kMaxHalfColumns, mText[group].bytes[y].begin());
		}
	}
	mControl = s.control & 0x78;
	mFontAddress = s.fontAddress;
	std::copy_n(s.font, kFontSize, mFont.begin());
	mPhase = s.phase;
	mWriteGroup = s.writeGroup;
	std::copy_n(s.history, kLinePixels, mHistory.begin());
	for (auto& hue : mHistory)
		hue &= 15;
	mHistoryValid = (s.historyFlags & 1) != 0;
	mPreviousQualified = (s.historyFlags & 2) != 0;
	mOptions = UnpackOptions(s.options);
	mPendingOptions = UnpackOptions(s.pendingOptions);
	mMenu = Menu(s.menu & 3);
	mMenuRow = (s.menu >> 2) & 7;
	mPreviousSwitches = (s.menu >> 5) & 7;
	mMenuTimer = uint16(s.menu >> 8);
	const auto& pixels = s.pixels->GetReadBuffer();
	memcpy(mFront.data(), pixels.data(), size);
	memcpy(mBack.data(), pixels.data() + size, size);
	mVideoInfo.mbSignalValid = true;
	++mVideoInfo.mFrameBufferChangeCount;
}

} // namespace
