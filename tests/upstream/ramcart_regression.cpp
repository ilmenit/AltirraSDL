#include <stdafx.h>
#include <memory>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <chrono>
#include <filesystem>
#include <at/atcore/device.h>
#include <at/atio/cartridgeimage.h>
#include <at/atcore/snapshot.h>
#include <vd2/system/file.h>
#include <vd2/system/zip.h>
#include "cartridge.h"
#include "memorymanager.h"
#include "options.h"
#include "savestateio.h"
#include <vd2/system/registrymemory.h>
#include "../../src/AltirraSDL/source/ui/core/ramcart_settings_storage.h"

static void Check(bool ok, const char *message) {
	if (!ok) {
		fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

// Options are a test service with default-constructed chip-name strings only,
// so flash mappers use their default chip types.
ATOptionsData::ATOptionsData() = default;
ATOptions g_ATOptions;

// Resource/UI services are not exercised by RAM cartridge emulation.
// Fail loudly if a tested mapper unexpectedly reaches either path.
bool ATLoadKernelResource(int, void *, uint32, uint32, bool) {
	Check(false, "Unexpected kernel-resource access");
	return false;
}
void ATConsoleWrite(const char *) { Check(false, "Unexpected console output"); }
VDStringW ATSettingsGetDefaultPortablePath() { Check(false, "Unexpected settings migration"); return {}; }
bool ATSettingsIsMigrationScheduled() { Check(false, "Unexpected settings migration"); return false; }
bool ATSettingsIsInPortableMode() { Check(false, "Unexpected settings mode query"); return false; }

struct Services final : IATDeviceManager, IATDeviceSchedulingService,
	IATDeviceCartridgePort {
	ATMemoryManager memory;
	ATScheduler scheduler;
	uint8 ram[65536] {};
	ATMemoryLayer *layer = nullptr;
	bool rd5 = false;

	Services() {
		memory.Init();
		layer = memory.CreateLayer(0, ram, 0, 0x100, false);
		memory.EnableLayer(layer, true);
	}
	~Services() { memory.DeleteLayer(layer); }
	void *GetService(uint32 iid) override {
		if (iid == ATMemoryManager::kTypeID) return &memory;
		if (iid == IATDeviceSchedulingService::kTypeID)
			return static_cast<IATDeviceSchedulingService *>(this);
		return nullptr;
	}
	void NotifyDeviceStatusChanged(IATDevice&) override {}
	ATScheduler *GetMachineScheduler() const override { return const_cast<ATScheduler *>(&scheduler); }
	ATScheduler *GetSlowScheduler() const override { return const_cast<ATScheduler *>(&scheduler); }
	void AddCartridge(IATDeviceCartridge *cart, ATCartridgePriority, uint32& id) override {
		id = 1;
		cart->SetCartEnables(true, true, true);
	}
	void RemoveCartridge(uint32, IATDeviceCartridge *) override {}
	bool IsLeftWindowEnabled(uint32) const override { return true; }
	bool IsRightWindowEnabled(uint32) const override { return true; }
	bool IsCCTLEnabled(uint32) const override { return true; }
	void EnablePassThrough(uint32, bool, bool, bool) override {}
	void OnLeftWindowChanged(uint32, bool active) override { rd5 = active; }
	bool IsLeftWindowActiveDownstream(uint32) const override { return false; }
};

static vdrefptr<IATObjectState> RoundTrip(IATObjectState *state) {
	VDMemoryBufferStream data;
	{
		vdautoptr<IVDZipArchiveWriter> zip(VDCreateZipArchiveWriter(data));
		vdautoptr<IATSaveStateSerializer> writer(ATCreateSaveStateSerializer(L"cart.json"));
		writer->Serialize(*zip, *state);
		zip->Finalize();
	}
	data.Seek(0);
	VDZipArchive zip;
	zip.Init(&data);
	vdautoptr<IATSaveStateDeserializer> reader(ATCreateSaveStateDeserializer(L"cart.json"));
	vdrefptr<IATSerializable> restored;
	reader->Deserialize(zip, ~restored);
	Check(restored && &restored->GetSerializationType() == &state->GetSerializationType(),
		"Serialized cartridge snapshot has wrong type");
	return vdrefptr<IATObjectState>(static_cast<IATObjectState *>(restored.get()));
}

static void TestCCTLReads() {
	for (auto mode : {kATCartridgeMode_SpartaDosX_64K,
		kATCartridgeMode_Diamond_64K, kATCartridgeMode_Express_64K,
		kATCartridgeMode_Atrax_SDX_64K, kATCartridgeMode_SpartaDosX_128K,
		kATCartridgeMode_Atrax_SDX_128K}) {
		auto services = std::make_unique<Services>();
		ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
		cart.SetManager(services.get());
		cart.InitCartridge(services.get());
		cart.Init();
		cart.LoadNewCartridge(mode);
		const int bankCount = mode == kATCartridgeMode_SpartaDosX_128K
			|| mode == kATCartridgeMode_Atrax_SDX_128K ? 16 : 8;
		auto *rom = static_cast<uint8 *>(cart.GetImage()->GetBuffer());
		for (int bank = 0; bank < bankCount; ++bank)
			std::fill_n(rom + bank * 8192, 8192, uint8(bank + 0x40));
		auto& mem = services->memory;
		const uint16 base = mode == kATCartridgeMode_Diamond_64K ? 0xD5D0
			: mode == kATCartridgeMode_Express_64K ? 0xD570 : 0xD5E0;
		const auto select = [=](int bank) {
			return base + (7 - (bank & 7)) + (bankCount == 16 && bank < 8 ? 0x10 : 0);
		};
		for (int bank = 0; bank < bankCount; ++bank) {
			const int other = bankCount - 1 - bank;
			mem.CPUWriteByte(select(bank), 0);
			Check(mem.CPUReadByte(0xA000) == bank + 0x40, "CCTL write failed");
			Check(mem.CPUDebugReadByte(select(other)) == 0xFF,
				"CCTL debugger read failed");
			Check(mem.CPUReadByte(0xA000) == bank + 0x40,
				"Debugger read changed cartridge bank");
			Check(mem.CPUReadByte(select(other)) == 0xFF, "CCTL read failed");
			Check(mem.CPUReadByte(0xA000) == other + 0x40,
				"CCTL read did not switch cartridge bank");
		}
		mem.CPUReadByte(base + 0x0C);
		Check(!services->rd5, "CCTL read failed to disable cartridge");
		mem.CPUReadByte(select(bankCount - 1));
		Check(services->rd5, "CCTL read failed to reenable cartridge");
		mem.CPUReadByte(base ^ (bankCount == 16 ? 0x20 : 0x10));
		Check(mem.CPUReadByte(0xA000) == bankCount - 1 + 0x40,
			"Unrelated CCTL read changed cartridge bank");
		cart.Shutdown();
	}
}

static void TestMegaCart4M() {
	auto services = std::make_unique<Services>();
	ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
	cart.SetManager(services.get());
	cart.InitCartridge(services.get());
	cart.Init();
	cart.LoadNewCartridge(kATCartridgeMode_MegaCart_4M_3);
	auto& mem = services->memory;
	static_cast<uint8 *>(cart.GetImage()->GetBuffer())[0] = 0x74;
	services->ram[0x8000] = 0x36;
	mem.CPUWriteByte(0xD51F, 0xCA);
	Check(mem.CPUDebugReadByte(0xD500) == 0xCA, "MegaCart did not select upper bank");
	mem.CPUWriteByte(0xD520, 0x14);
	Check(mem.CPUReadByte(0xD51F) == 0xCA, "MegaCart selected bank outside CCTL window");
	mem.CPUWriteByte(0xD500, 0xFF);
	Check(!services->rd5 && mem.CPUReadByte(0x8000) == 0x36, "MegaCart bank disable did not release ROM window");
	mem.CPUWriteByte(0xD51F, 0);
	Check(services->rd5 && mem.CPUReadByte(0x8000) == 0x74 && mem.CPUReadByte(0xD500) == 0,
		"MegaCart re-enable did not restore ROM window");
	cart.Shutdown();
}

// AtariMax 8Mbit carts decode only the address, so CCTL reads must switch banks
// exactly like writes (issue #142). Covers .CAR types 42 and 75.
static void TestMaxFlash8Mbit() {
	for (int mapper : {42, 75}) {
		auto services = std::make_unique<Services>();
		ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
		cart.SetManager(services.get());
		cart.InitCartridge(services.get());
		cart.Init();
		cart.LoadNewCartridge(ATGetCartridgeModeForMapper(mapper));
		auto *rom = static_cast<uint8 *>(cart.GetImage()->GetBuffer());
		for (int bank = 0; bank < 128; ++bank)
			std::fill_n(rom + bank * 8192, 8192, uint8(bank));
		auto& mem = services->memory;
		std::fill_n(services->ram + 0xA000, 8192, 0xEE);

		for (bool useRead : {false, true}) {
			auto access = [&](uint32 address) {
				if (useRead)
					Check(mem.CPUReadByte(address) == 0xFF,
						"MaxFlash 8Mbit CCTL read value");
				else
					mem.CPUWriteByte(address, 0);
			};

			for (int bank = 0; bank < 128; ++bank) {
				// Start disabled so that every access must reenable the cart.
				access(0xD580 + bank);
				Check(!services->rd5 && mem.CPUReadByte(0xA000) == 0xEE,
					"MaxFlash 8Mbit CCTL access did not disable cartridge");
				mem.CPUDebugReadByte(0xD500 + bank);
				Check(!services->rd5,
					"MaxFlash 8Mbit debugger read enabled cartridge");
				access(0xD500 + bank);
				Check(services->rd5 && mem.CPUReadByte(0xA000) == bank
					&& mem.CPUReadByte(0xBFFF) == bank,
					"MaxFlash 8Mbit CCTL access did not select bank");
				mem.CPUDebugReadByte(0xD580 + bank);
				Check(services->rd5 && mem.CPUReadByte(0xA000) == bank,
					"MaxFlash 8Mbit debugger read disabled cartridge");
			}
		}
		cart.Shutdown();
	}
}

static void TestTelelinkII() {
	auto services = std::make_unique<Services>();
	ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
	cart.SetManager(services.get());
	cart.InitCartridge(services.get());
	cart.Init();
	cart.LoadNewCartridge(kATCartridgeMode_TelelinkII);
	auto& mem = services->memory;
	auto *rom = static_cast<uint8 *>(cart.GetImage()->GetBuffer());
	std::fill_n(rom, 8192, 0x73);
	mem.SetFloatingDataBus(true);
	for (int offset = 0; offset < 256; ++offset)
		mem.CPUWriteByte(0x9000 + offset, uint8(offset));
	for (uint8 bus : {0x00, 0xA5, 0xFF}) {
		for (uint32 address = 0x8000; address < 0xA000; ++address) {
			mem.mBusValue = bus;
			const uint8 expected = address < 0x9000 ? bus
				: uint8((bus & 0xF0) | (address & 0x0F));
			Check(mem.CPUReadByte(address) == expected,
				"Telelink II EEPROM decode/open bus mismatch");
			Check(mem.CPUDebugReadByte(address) == expected,
				"Telelink II debugger read changed bus semantics");
		}
	}
	Check(mem.CPUReadByte(0xA000) == 0x73
		&& mem.CPUReadByte(0xBFFF) == 0x73, "Telelink II ROM mapping changed");
	const uint8 saved = rom[8192 + 7];
	mem.CPUWriteByte(0xD501, 0);
	Check(rom[8192 + 7] == saved, "Odd Telelink II CCTL write stored EEPROM");
	mem.CPUWriteByte(0xD500, 0);
	Check(rom[8192 + 7] == 0xF7, "Even Telelink II CCTL write did not store EEPROM");
	cart.Shutdown();
}

static void TestUltimateSDHybrid() {
	auto services = std::make_unique<Services>();
	ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
	cart.SetManager(services.get());
	cart.InitCartridge(services.get());
	cart.Init();
	std::vector<uint8> payload(512 * 1024);
	for (int bank = 0; bank < 64; ++bank)
		std::fill_n(payload.data() + (bank << 13), 8192, uint8(bank));
	VDMemoryStream stream(payload.data(), (uint32)payload.size());
	ATCartLoadContext context {};
	context.mbReturnOnUnknownMapper = true;
	Check(cart.Load(L"cart.hyb", stream, &context), "Hybrid raw image was not identified");
	Check(cart.GetImage()->GetMode() == kATCartridgeMode_5200_UltSD_Hybrid_512K,
		"Hybrid extension selected the wrong mapper");
	const auto* image = static_cast<const uint8*>(cart.GetImage()->GetBuffer());

	auto& mem = services->memory;
	Check(mem.CPUReadByte(0x6000) == 0, "Hybrid power-on read bank");
	Check(mem.CPUReadByte(0x8000) == 62 && mem.CPUReadByte(0xBFFF) == 63,
		"Hybrid fixed 16K window");
	mem.CPUReadByte(0xBFC5);
	Check(mem.CPUReadByte(0x6001) == 5, "Hybrid bank selected by read");
	mem.CPUWriteByte(0x4001, 0xA7);
	Check(mem.CPUReadByte(0x6001) == 0xA7 && image[(5 << 13) + 1] == 5,
		"Hybrid write bank must change RAM and leave the source image intact");
	mem.CPUDebugReadByte(0xBFC7);
	Check(mem.CPUReadByte(0x6001) == 0xA7, "Hybrid debugger read switched banks");
	mem.CPUWriteByte(0xBFC6, 0);
	Check(mem.CPUReadByte(0x6001) == 6, "Hybrid bank selected by write");
	cart.ColdReset();
	mem.CPUReadByte(0xBFC5);
	Check(mem.CPUReadByte(0x6001) == 5, "Hybrid cold reset did not reload RAM");
	cart.Shutdown();
}

int main() {
	TestTelelinkII();
	TestUltimateSDHybrid();
	TestCCTLReads();
	TestMegaCart4M();
	TestMaxFlash8Mbit();
	const uint32 sizes[] = {64,128,256,1024,2048,4096,8192,16384,32768,32};
	for (int mapper = 94; mapper <= 103; ++mapper) {
		const auto mode = ATGetCartridgeModeForMapper(mapper);
		const uint32 size = sizes[mapper-94] * 1024;
		Check(mode != kATCartridgeMode_None && ATGetImageSizeForCartridgeType(mode) == size,
			"RAM cartridge mapper/size missing");
		Check(ATGetCartridgeMapperForMode(mode, size) == mapper, "Mapper roundtrip failed");
		// The memory manager exceeds the Windows default stack reserve.
		auto storage = std::make_unique<Services>();
		auto& services = *storage;
		ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
		cart.SetManager(&services);
		cart.InitCartridge(&services);
		cart.Init();
		cart.LoadNewCartridge(mode);
		auto& mem = services.memory;
		auto write = [&](uint16 address, uint8 value) { mem.CPUWriteByte(address, value); };
		auto read = [&](uint16 address) { return mem.CPUReadByte(address); };
		if (mapper == 103) {
			Check(!services.rd5, "SiDiCar must not assert RD5");
			for (int bank = 0; bank < 4; ++bank) {
				write(0xD5FF, 0x10 | bank);
				write(0x8000, 0x40 + bank);
				write(0x9FFF, 0x80 + bank);
			}
			for (int bank = 0; bank < 4; ++bank) {
				write(0xD500, 0x10 | bank);
				Check(read(0x8000) == 0x40 + bank && read(0x9FFF) == 0x80 + bank,
					"SiDiCar banks overlap or fail to retain both ends");
			}
			write(0xD5FF, 0x80);
			Check(read(0x8000) == 0x43, "SiDiCar bit7 write inhibition failed");
			write(0xD5FF, 0);
			write(0x8000, 0x24);
			Check(services.ram[0x8000] == 0x24, "Disabled SiDiCar must reveal host RAM");
			write(0xD5FF, 0x13);
		} else {
			Check(services.rd5, "RAMCart power-up read-only RD5 missing");
			write(0xA000, 0x33);
			Check(read(0xA000) == 0xFF, "Read-only SRAM was modified");
			cart.SetRamCartSwitches(0x1000 | (mapper == 96 ? 0x2000 : 0)
				| (mapper >= 97 && mapper <= 99 ? 0x8000 : 0));
			Check(!services.rd5, "R/W switch must invert upper-window enable");
			// Exercise every physical bank, including top address bits. Expected
			// offsets are independent 16K-bank numbers from the documented wiring.
			const uint32 banks = size >> 14;
			for (uint32 bank = 0; bank < banks; ++bank) {
				if (mapper == 98 || mapper == 99)
					cart.SetRamCartSwitches(0x9000 | ((bank >> 6) << 8));
				if (mapper >= 100)
					write(0xD501, bank >> 6);
				uint8 control = 3 | ((bank & 7) << 3);
				if (mapper >= 96) control |= ((bank >> 3) & 1) << 2;
				if (mapper >= 97) control |= ((bank >> 4) & 3) << 6;
				write(0xD500, control);
				write(0x8000, (uint8)bank);
				write(0xBFFF, (uint8)(bank >> 8));
				const auto *image = static_cast<const uint8 *>(cart.GetImage()->GetBuffer());
				Check(image[bank * 16384] == (uint8)bank
					&& image[bank * 16384 + 16383] == (uint8)(bank >> 8),
					"RAMCart bank wiring/address wrap is wrong");
			}
			if (mapper <= 95) {
				write(0xD5AA, 7);
				write(0xD500, 0);
				Check(cart.GetCartBank() & 4, "RAMCart lock failed");
				cart.ColdReset();
				Check(!(cart.GetCartBank() & 4), "Power reset did not clear RAMCart lock");
				write(0xD500, 3);
			}
			Check(services.rd5, "Upper window enabled but RD5 missing");
		}
		// The debugger bank namespace is limited to 256 banks; every
		// representable physical bank must expose all mapped 4K pages.
		const uint32 debugShift = mapper == 103 ? 13 : 14;
		const uint32 debugBanks = std::min<uint32>(size >> debugShift, 256);
		for (uint32 bank = 0; bank < debugBanks; ++bank) {
			for (uint32 page = 0; page < (mapper == 103 ? 2U : 4U); ++page) {
				const uint32 address = 0x8000 + page * 4096;
				for (uint32 edge : {0U, 4095U}) {
					const uint32 linear = (bank << debugShift) + page * 4096 + edge;
					Check(cart.DebugReadBanked((bank << 16) | (address + edge))
						== static_cast<const uint8 *>(cart.GetImage()->GetBuffer())[linear],
						"Debugger banked read missed RAM cartridge data");
				}
			}
		}
		if (debugBanks < 256)
			Check(cart.DebugReadBanked((debugBanks << 16) | 0x8000) == 0,
				"Debugger exposed an uninstalled RAM cartridge bank");
		if (mapper == 103)
			Check(cart.DebugReadBanked(0xA000) == 0,
				"Debugger exposed a nonexistent SiDiCar upper window");
		Check(cart.DebugReadLinear(size - 1)
			== static_cast<const uint8 *>(cart.GetImage()->GetBuffer())[size - 1],
			"Debugger linear read lost the end of a large RAM cartridge");
		Check(cart.IsDirty() && cart.GetImage()->IsDirty(), "SRAM writes must dirty the media");
		vdrefptr<IATObjectState> state;
		cart.SaveState(~state);
		const auto saved = RoundTrip(state);
		const int savedBank = cart.GetCartBank();
		const uint8 before = read(0x8000);
		write(0x8000, before ^ 0xFF);
		cart.ColdReset();
		cart.LoadState(*saved);
		Check(cart.GetCartBank() == savedBank && read(0x8000) == before,
			"Serialized snapshot did not restore bank, switches and mutable image");
		const auto path = std::filesystem::temp_directory_path()
			/ ("altirra-ramcart-" + std::to_string(mapper) + "-"
				+ std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".car");
		const auto widePath = path.wstring();
		cart.Save(widePath.c_str(), true);
		Check(!cart.IsDirty(), "Saving SRAM image did not clear dirty flag");
		vdrefptr<IATCartridgeImage> loaded;
		Check(ATLoadCartridgeImage(widePath.c_str(), ~loaded), "Saved CART image failed to reload");
		std::filesystem::remove(path);
		Check(loaded->GetMode() == mode && loaded->GetImageSize() == size
			&& !memcmp(loaded->GetBuffer(), cart.GetImage()->GetBuffer(), size),
			"CART save/reload lost mapper or modified SRAM data");
		cart.Shutdown();
	}
	// Profile A enables writes and upper module selection; a fresh profile B
	// must reset to factory settings rather than inherit A's mutable defaults.
	IVDRegistryProvider *previousProvider = VDGetRegistryProvider();
	VDRegistryProviderMemory provider;
	VDSetRegistryProvider(&provider);
	{
		VDRegistryKey profileA("ramcart-regression/profileA");
		VDRegistryKey profileB("ramcart-regression/profileB");
		ATSetRamCartDefaultSwitches(kATCartridgeMode_RamCart_4M, 0x13C4);
		ATUIExchangeRamCartSwitchDefaults(true, profileA);
		ATUIExchangeRamCartSwitchDefaults(false, profileB);
		Check(ATGetRamCartDefaultSwitches(kATCartridgeMode_RamCart_4M) == 0,
			"Fresh profile leaked physical switches from previous profile");
		ATUIExchangeRamCartSwitchDefaults(false, profileA);
		Check(ATGetRamCartDefaultSwitches(kATCartridgeMode_RamCart_4M) == 0x13C4,
			"Returning to saved profile lost physical switches");
		// The memory manager exceeds the Windows default stack reserve.
		auto storage = std::make_unique<Services>();
		auto& services = *storage;
		ATCartridgeEmulator cart(100, kATCartridgePriority_Default, false);
		cart.SetManager(&services);
		cart.InitCartridge(&services);
		cart.Init();
		cart.LoadNewCartridge(kATCartridgeMode_RamCart_4M);
		Check(cart.GetRamCartSwitches() == 0x13C4,
			"New cartridge did not apply profile physical defaults");
		cart.SetRamCartSwitches(0x9000);
		services.memory.CPUWriteByte(0xD500, 0xC7);
		cart.SetRamCartSwitches(0x13C4);
		Check(cart.GetRamCartSwitches() == 0x13C4,
			"Switching from software ABC jumpers lost physical module defaults");
		cart.Shutdown();
	}
	VDSetRegistryProvider(previousProvider);
	puts("RAMCart/SiDiCar mapper, memory bus, write protection and snapshots passed");
}
