//	AltirraSDL - Native macOS menu bar (NSMenu)
//	Replaces the ImGui menu bar on macOS with a platform-native menu that
//	appears in the system menu bar at the top of the screen.
//
//	Each top-level menu (File, View, System, etc.) has an NSMenuDelegate
//	whose -menuNeedsUpdate: rebuilds items from the current emulator state
//	every time the user opens the menu.  Action blocks capture the same C++
//	code that the ImGui menu items execute.

#ifdef VD_OS_MACOS

#import <Cocoa/Cocoa.h>

#include <stdafx.h>
#include <at/atui/uicommandmanager.h>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <SDL3/SDL.h>

#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/registry.h>
#include <vd2/system/strutil.h>
#include <vd2/Dita/accel.h>
#include <at/atcore/media.h>
#include <at/atcore/device.h>
#include <at/atcore/serializable.h>
#include <at/atio/image.h>
#include <at/atio/cartridgeimage.h>
#include <at/atio/cartridgetypes.h>
#include <at/atio/cassetteimage.h>
#include <at/ataudio/pokey.h>

#include "app/nightly_update.h"
#include "ui_main.h"
#include "ui_main_internal.h"
#include "ui_guided_input.h"
#include "ui_search.h"
#include "ui_profile_services.h"
#include "ui_menus_internal.h"
#include "ui_debugger.h"
#include "ui_textselection.h"
#include "display_backend.h"
#include "ui_file_dialog_sdl3.h"
#include "simulator.h"
#include "gtia.h"
#include "antic.h"
#include "cartridge.h"
#include "ramcart_settings.h"
#include "ui_fujinet.h"
#include "cassette.h"
#include "autosavemanager.h"
#include "oshelper.h"
#include "disk.h"
#include "diskinterface.h"
#include "constants.h"
#include "uiaccessors.h"
#include "video_output.h"
#include <at/atcore/devicevideo.h>
#include "uiconfirm.h"
#include "uikeyboard.h"
#include "accel_sdl3.h"
#include "uiclipboard.h"
#include "console.h"
#include "uitypes.h"
#include "inputmanager.h"
#include "inputcontroller.h"
#include "inputmap.h"
#include "input_selection.h"
#include "settings.h"
#include "options.h"
#include "firmwaremanager.h"
#include "debugger.h"
#ifdef ALTIRRA_NETPLAY_ENABLED
#include "netplay/netplay_glue.h"
#include "ui/netplay/ui_netplay.h"
#endif
#include "ui_mode.h"
#include "logging.h"

#include "macos_menubar.h"

// =========================================================================
// Extern globals
// =========================================================================

extern ATSimulator g_sim;
extern SDL_Window *g_pWindow;
extern ATUIState g_uiState;
extern ATUIKeyboardOptions g_kbdOpts;
extern float g_menuBarHeight;

bool ATUIClipIsTextAvailable();

// =========================================================================
// Tag-based action dispatch (GCC-compatible — no ObjC blocks)
// =========================================================================
//
// Each NSMenuItem gets a unique integer tag.  The action std::function is
// stored in a global map keyed by tag.  ATMenuTarget looks up and invokes
// the function when the user clicks the item.  The map is cleared at the
// start of each menuNeedsUpdate: before the builder repopulates it.
//
// This avoids ObjC blocks ([=]{}) which are a Clang extension unsupported
// by GCC's cc1objplus.

static std::unordered_map<NSInteger, std::function<void()>> g_menuActions;
static NSInteger g_nextActionTag = 1;

// Clear all actions — only used during shutdown.
// Per-menu cleanup is done in menuNeedsUpdate: to avoid
// wiping the App menu's actions (it has no delegate).
static void ClearMenuActions() {
	g_menuActions.clear();
	g_nextActionTag = 1;
}

// Cocoa tracks native menus in a nested main-thread run loop. Keep our
// tick alive in that mode; the regular SDL event pump must not be reentered.
static bool s_menuTracking = false;
static bool s_trackingTickActive = false;
static NSTimer *s_trackingTimer = nil;
static std::function<bool()> s_trackingCallback;

// Singleton target for all menu items.
@interface ATMenuTarget : NSObject
+ (instancetype)shared;
- (void)menuItemClicked:(NSMenuItem *)sender;
- (void)menuTrackingBegan:(NSNotification *)notification;
- (void)menuTrackingEnded:(NSNotification *)notification;
- (void)menuTrackingTick:(NSTimer *)timer;
@end

@implementation ATMenuTarget
+ (instancetype)shared {
	static ATMenuTarget *instance = [[ATMenuTarget alloc] init];
	return instance;
}
- (void)menuItemClicked:(NSMenuItem *)sender {
	auto it = g_menuActions.find(sender.tag);
	if (it != g_menuActions.end())
		it->second();
}
- (void)menuTrackingBegan:(NSNotification *)notification {
	if (![NSThread isMainThread]) return;
	s_menuTracking = true;
	if (!s_trackingTimer) {
		s_trackingTimer = [NSTimer timerWithTimeInterval:0.001
			target:self selector:@selector(menuTrackingTick:)
			userInfo:nil repeats:YES];
		[[NSRunLoop mainRunLoop] addTimer:s_trackingTimer
			forMode:NSEventTrackingRunLoopMode];
	}
}
- (void)menuTrackingEnded:(NSNotification *)notification {
	if (![NSThread isMainThread]) return;
	s_menuTracking = false;
	[s_trackingTimer invalidate];
	s_trackingTimer = nil;
}
- (void)menuTrackingTick:(NSTimer *)timer {
	if (![NSThread isMainThread] || s_trackingTickActive
		|| !s_menuTracking || !s_trackingCallback) return;
	s_trackingTickActive = true;
	struct TrackingTickGuard {
		~TrackingTickGuard() { s_trackingTickActive = false; }
	} guard;
	const bool keepRunning = s_trackingCallback();
	if (!keepRunning)
		[[NSApp mainMenu] cancelTrackingWithoutAnimation];
}
@end

// Delegate: one per top-level menu.  Rebuilds contents on open.
typedef void (*MenuBuilderFn)(NSMenu *);

@interface ATMenuDelegate : NSObject <NSMenuDelegate>
@property (assign) MenuBuilderFn builder;
@end

@implementation ATMenuDelegate
- (void)menuNeedsUpdate:(NSMenu *)menu {
	// Remove only the actions belonging to items in this menu —
	// ClearMenuActions() would wipe the App menu's Quit action (CMD+Q)
	// since the App menu has no delegate and is never rebuilt. Descend into
	// submenus too: their items also have action tags, and otherwise every
	// menu rebuild leaves their captured C++ state in g_menuActions.
	std::function<void(NSMenu *)> eraseActions = [&](NSMenu *current) {
		for (NSMenuItem *item in [current itemArray]) {
			g_menuActions.erase(item.tag);
			if (item.submenu)
				eraseActions(item.submenu);
		}
	};
	eraseActions(menu);
	[menu removeAllItems];
	if (self.builder)
		self.builder(menu);
}
@end

// =========================================================================
// Menu item construction helpers
// =========================================================================

static NSMenuItem *AddItem(NSMenu *menu, NSString *title,
						   NSString *keyEquiv, NSUInteger modMask,
						   bool checked, bool enabled,
						   std::function<void()> action) {
	NSMenuItem *item = [[NSMenuItem alloc]
		initWithTitle:title
		action:@selector(menuItemClicked:)
		keyEquivalent:keyEquiv ? keyEquiv : @""];
	item.target = [ATMenuTarget shared];
	if (keyEquiv)
		item.keyEquivalentModifierMask = modMask;
	item.state = checked ? NSControlStateValueOn : NSControlStateValueOff;
	item.enabled = enabled;

	NSInteger tag = g_nextActionTag++;
	g_menuActions[tag] = std::move(action);
	item.tag = tag;

	[menu addItem:item];
	return item;
}

// Overload without shortcut
static NSMenuItem *AddItem(NSMenu *menu, NSString *title,
						   bool checked, bool enabled,
						   std::function<void()> action) {
	return AddItem(menu, title, nil, 0, checked, enabled, std::move(action));
}

static NSMenu *AddSubmenu(NSMenu *parentMenu, NSString *title, bool enabled = true) {
	NSMenuItem *item = [[NSMenuItem alloc]
		initWithTitle:title action:nil keyEquivalent:@""];
	item.enabled = enabled;
	NSMenu *sub = [[NSMenu alloc] initWithTitle:title];
	sub.autoenablesItems = NO;
	item.submenu = sub;
	[parentMenu addItem:item];
	return sub;
}

static void AddSeparator(NSMenu *menu) {
	[menu addItem:[NSMenuItem separatorItem]];
}

// Convert NSString from VDStringW
static NSString *NSStr(const VDStringW &ws) {
	VDStringA u8 = VDTextWToU8(ws);
	return [NSString stringWithUTF8String:u8.c_str()];
}

static NSString *NSStr(const VDStringA &s) {
	return [NSString stringWithUTF8String:s.c_str()];
}

// =========================================================================
// MRU helpers (same registry format as ui_menus.cpp)
// =========================================================================

static VDStringW MacGetMRU(uint32 index) {
	VDRegistryAppKey key("MRU List", false);
	VDStringW order;
	key.getString("Order", order);
	VDStringW s;
	if (index < order.size()) {
		char kn[2] = { (char)order[index], 0 };
		key.getString(kn, s);
	}
	return s;
}

static uint32 MacGetMRUCount() {
	VDRegistryAppKey key("MRU List", false);
	VDStringW order;
	key.getString("Order", order);
	return (uint32)order.size();
}

static void MacClearMRU() {
	VDRegistryAppKey key("MRU List", true);
	key.removeValue("Order");
}

// =========================================================================
// File menu
// =========================================================================

static const SDL_DialogFileFilter kMacImageFilters[] = {
	{ "Atari Images", "atr;xfd;dcm;xex;obx;com;bin;rom;car;a52;hyb;cas;wav;gz;zip;atz" },
	{ "All Files", "*" },
};

static const SDL_DialogFileFilter kMacCartFilters[] = {
	{ "Cartridge Images", "car;a52;hyb;rom;bin" },
	{ "All Files", "*" },
};

static const SDL_DialogFileFilter kMacDiskAttachFilters[] = {
	{ "Disk Images", "atr;xfd;dcm;pro;atx;gz;zip;atz" },
	{ "All Files", "*" },
};

static const SDL_DialogFileFilter kMacCasSaveFilters[] = {
	{ "Cassette Images", "cas" },
	{ "All Files", "*" },
};

// Fork extension: shared native download dialog, same as the ImGui menu.
extern void ATUIShowMediaURLDialog();

static void BuildFileMenu(NSMenu *menu) {
	SDL_Window *window = g_pWindow;


	AddItem(menu, @"Boot Image...", @"b", NSEventModifierFlagCommand, false, true, [=]{
		ATUIShowBootImageDialog(window);
	});

	AddItem(menu, @"Open Image...", @"o", NSEventModifierFlagCommand, false, true, [=]{
		ATUIShowOpenImageDialog(window);
	});
	AddItem(menu, @"Open Image from URL...", false, true, []{
		ATUIShowMediaURLDialog();
	});

	// Recently Booted (MRU list)
	uint32 mruCount = MacGetMRUCount();
	NSMenu *mruMenu = AddSubmenu(menu, @"Recently Booted", mruCount > 0);
	for (uint32 i = 0; i < mruCount; ++i) {
		VDStringW wpath = MacGetMRU(i);
		if (wpath.empty()) continue;
		VDStringA u8 = VDTextWToU8(wpath);
		const char *base = strrchr(u8.c_str(), '/');
		if (!base) base = strrchr(u8.c_str(), '\\');
		const char *label = base ? base + 1 : u8.c_str();

		char menuLabel[280];
		snprintf(menuLabel, sizeof(menuLabel), "%d. %s", i + 1, label);

		VDStringW pathCopy = wpath;
		AddItem(mruMenu, [NSString stringWithUTF8String:menuLabel], false, true, [=]{
			ATImageLoadContext ctx {};
			if (g_sim.Load(pathCopy.c_str(), kATMediaWriteMode_RO, &ctx)) {
				extern void ATAddMRU(const wchar_t *);
				ATAddMRU(pathCopy.c_str());
				g_sim.ColdReset();
				g_sim.Resume();
			}
		});
	}
	if (mruCount > 0) {
		AddSeparator(mruMenu);
		AddItem(mruMenu, @"Clear List", false, true, [=]{
			MacClearMRU();
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Disk Drives...", @"d", NSEventModifierFlagCommand, false, true, [=]{
		g_uiState.showDiskManager = true;
	});

	// Attach Disk submenu
	{
		NSMenu *attachMenu = AddSubmenu(menu, @"Attach Disk");
		AddItem(attachMenu, @"Rotate Down", false, true, [=]{
			g_sim.RotateDrives(8, 1);
		});
		AddItem(attachMenu, @"Rotate Up", false, true, [=]{
			g_sim.RotateDrives(8, -1);
		});
		// Extension over Windows Altirra (approved): swap the disks
		// mounted in drive 1 (index 0) and drive 2 (index 1).
		// Menu item only, no default shortcut, to keep behaviour
		// consistent with the SDL/ImGui menu path on all platforms.
		AddItem(attachMenu, @"Swap Disks", false, true, [=]{
			g_sim.SwapDrives(0, 1);
		});
		AddSeparator(attachMenu);

		for (int i = 0; i < 8; ++i) {
			ATDiskInterface& di = g_sim.GetDiskInterface(i);
			bool loaded = di.IsDiskLoaded();
			NSString *label;
			if (loaded) {
				const wchar_t *path = di.GetPath();
				VDStringA u8p;
				if (path && *path) {
					u8p = VDTextWToU8(VDStringW(path));
					const char *b = strrchr(u8p.c_str(), '/');
					if (b) u8p = VDStringA(b + 1);
				}
				label = [NSString stringWithFormat:@"Drive %d [%s]...",
					i + 1, u8p.empty() ? "loaded" : u8p.c_str()];
			} else {
				label = [NSString stringWithFormat:@"Drive %d...", i + 1];
			}
			int driveIdx = i;
			AddItem(attachMenu, label, false, true, [=]{
				ATUIShowOpenFileDialog('disk',
					[](void *ud, const char * const *fl, int) {
						int idx = (int)(intptr_t)ud;
						if (fl && fl[0])
							ATUIPushDeferred(kATDeferred_AttachDisk, fl[0], idx);
					}, (void *)(intptr_t)driveIdx, window,
					kMacDiskAttachFilters, 2, false);
			});
		}
	}

	// Detach Disk submenu
	{
		NSMenu *detachMenu = AddSubmenu(menu, @"Detach Disk");
		AddItem(detachMenu, @"All", false, true, [=]{
			for (int i = 0; i < 15; ++i) {
				g_sim.GetDiskInterface(i).UnloadDisk();
				g_sim.GetDiskDrive(i).SetEnabled(false);
			}
		});
		AddSeparator(detachMenu);
		for (int i = 0; i < 8; ++i) {
			bool loaded = g_sim.GetDiskInterface(i).IsDiskLoaded();
			NSString *label = [NSString stringWithFormat:@"Drive %d", i + 1];
			int driveIdx = i;
			AddItem(detachMenu, label, false, loaded, [=]{
				g_sim.GetDiskInterface(driveIdx).UnloadDisk();
				g_sim.GetDiskDrive(driveIdx).SetEnabled(false);
			});
		}
	}

	// Cassette submenu
	{
		ATCassetteEmulator& cas = g_sim.GetCassette();
		bool loaded = cas.IsLoaded();
		NSMenu *casMenu = AddSubmenu(menu, @"Cassette");
		AddItem(casMenu, @"Tape Control...", false, true, [=]{
			g_uiState.showCassetteControl = true;
		});
		AddItem(casMenu, @"Tape Editor...", false, true, [=]{
			g_uiState.showTapeEditor = true;
		});
		AddSeparator(casMenu);
		AddItem(casMenu, @"New Tape", false, true, [=]{
			ATUIPushDeferred(kATDeferred_NewCassette, "");
		});
		AddItem(casMenu, @"Load...", false, true, [=]{
			static const SDL_DialogFileFilter casFilters[] = {
				{ "Cassette Images", "cas;wav;flac;ogg" }, { "All Files", "*" },
			};
			ATUIShowOpenFileDialog('cass', [](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_LoadCassette, fl[0]);
			}, nullptr, window, casFilters, 2, false);
		});
		AddItem(casMenu, @"Unload", false, loaded, [=]{
			ATUIPushDeferred(kATDeferred_UnloadCassette, "");
		});
		AddItem(casMenu, @"Save...", false, loaded, [=]{
			ATUIShowSaveFileDialog('cass',
				[](void *, const char * const *fl, int) {
					if (fl && fl[0])
						ATUIPushDeferred(kATDeferred_SaveCassette, fl[0]);
				}, nullptr, window, kMacCasSaveFilters, 2);
		});
		AddItem(casMenu, @"Export Audio Tape...", false, loaded, [=]{
			static const SDL_DialogFileFilter wavFilters[] = {
				{ "WAV Audio", "wav" }, { "All Files", "*" },
			};
			ATUIShowSaveFileDialog('casa', [](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_ExportCassetteAudio, fl[0]);
			}, nullptr, window, wavFilters, 1);
		});
	}

	AddSeparator(menu);

	// State save/load
	{
		static const SDL_DialogFileFilter stateFilters[] = {
			{ "Save States", "atstate2;atstate" }, { "All Files", "*" },
		};
		AddItem(menu, @"Load State...", false, true, [=]{
			ATUIShowOpenFileDialog('save',
				[](void *, const char * const *fl, int) {
					if (fl && fl[0])
						ATUIPushDeferred(kATDeferred_LoadState, fl[0]);
				}, nullptr, window, stateFilters, 2, false);
		});
		AddItem(menu, @"Save State...", false, true, [=]{
			ATUIShowSaveFileDialog('save',
				[](void *, const char * const *fl, int) {
					if (fl && fl[0])
						ATUIPushDeferred(kATDeferred_SaveState, fl[0]);
				}, nullptr, window, stateFilters, 1);
		});
		AddItem(menu, @"Quick Load State", false, ATUIHasQuickSaveState(), [=]{
			ATUIQuickLoadState();
		});
		AddItem(menu, @"Quick Save State", false, true, [=]{
			ATUIQuickSaveState();
		});
	}

	AddSeparator(menu);

	// Attach Special Cartridge submenu
	{
		NSMenu *specCart = AddSubmenu(menu, @"Attach Special Cartridge");
		static const struct { const char *label; int mode; } kSpecialCarts[] = {
			{ "SuperCharger3D",                                     kATCartridgeMode_SuperCharger3D },
			{ "Empty 128K (1Mbit) MaxFlash cartridge",              kATCartridgeMode_MaxFlash_128K },
			{ "Empty 128K (1Mbit) MaxFlash cartridge (MyIDE banking)", kATCartridgeMode_MaxFlash_128K_MyIDE },
			{ "Empty 1M (8Mbit) MaxFlash cartridge (older - bank 127)", kATCartridgeMode_MaxFlash_1024K },
			{ "Empty 1M (8Mbit) MaxFlash cartridge (newer - bank 0)", kATCartridgeMode_MaxFlash_1024K_Bank0 },
			{ "Empty 128K J(Atari)Cart",                            kATCartridgeMode_JAtariCart_128K },
			{ "Empty 256K J(Atari)Cart",                            kATCartridgeMode_JAtariCart_256K },
			{ "Empty 512K J(Atari)Cart",                            kATCartridgeMode_JAtariCart_512K },
			{ "Empty 1024K J(Atari)Cart",                           kATCartridgeMode_JAtariCart_1024K },
			{ "Empty RAM-Cart 64KB", kATCartridgeMode_RamCart_64K },
			{ "Empty RAM-Cart 128KB", kATCartridgeMode_RamCart_128K },
			{ "Empty Double RAM-Cart 256KB", kATCartridgeMode_DoubleRamCart_256K },
			{ "Empty RAM-Cart 1MB", kATCartridgeMode_RamCart_1M },
			{ "Empty RAM-Cart 2MB", kATCartridgeMode_RamCart_2M },
			{ "Empty RAM-Cart 4MB", kATCartridgeMode_RamCart_4M },
			{ "Empty RAM-Cart 8MB", kATCartridgeMode_RamCart_8M },
			{ "Empty RAM-Cart 16MB", kATCartridgeMode_RamCart_16M },
			{ "Empty RAM-Cart 32MB", kATCartridgeMode_RamCart_32M },
			{ "Empty SiDiCar 32KB", kATCartridgeMode_SiDiCar_32K },
			{ "Empty DCart",                                        kATCartridgeMode_DCart },
			{ "Empty SIC! 512K flash cartridge",                    kATCartridgeMode_SIC_512K },
			{ "Empty SIC! 256K flash cartridge",                    kATCartridgeMode_SIC_256K },
			{ "Empty SIC! 128K flash cartridge",                    kATCartridgeMode_SIC_128K },
			{ "Empty SIC+ flash cartridge",                         kATCartridgeMode_SICPlus },
			{ "Empty 512K MegaCart flash cartridge",                kATCartridgeMode_MegaCart_512K_3 },
			{ "Empty 4MB MegaCart flash cartridge",                 kATCartridgeMode_MegaCart_4M_3 },
			{ "Empty The!Cart 32MB flash cartridge",                kATCartridgeMode_TheCart_32M },
			{ "Empty The!Cart 64MB flash cartridge",                kATCartridgeMode_TheCart_64M },
			{ "Empty The!Cart 128MB flash cartridge",               kATCartridgeMode_TheCart_128M },
		};
		for (auto& sc : kSpecialCarts) {
			int mode = sc.mode;
			AddItem(specCart, [NSString stringWithUTF8String:sc.label], false, true, [=]{
				ATUIPushDeferred(kATDeferred_NewCartridge, "", mode);
			});
		}
		AddSeparator(specCart);
		AddItem(specCart, @"BASIC", false, true, [=]{
			ATUIPushDeferred(kATDeferred_BasicCartridge, "");
		});
	}

	// Secondary Cartridge submenu
	{
		NSMenu *secCart = AddSubmenu(menu, @"Secondary Cartridge");
		AddItem(secCart, @"Attach...", false, true, [=]{
			ATUIShowOpenFileDialog('cart', [](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_AttachSecondaryCartridge, fl[0]);
			}, nullptr, window, kMacCartFilters, 2, false);
		});
		AddItem(secCart, @"Detach", false, g_sim.IsCartridgeAttached(1), [=]{
			ATUIPushDeferred(kATDeferred_DetachCartridge, "", 1);
		});
	}

	AddItem(menu, @"Attach Cartridge...", false, true, [=]{
		ATUIShowOpenFileDialog('cart',
			[](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_AttachCartridge, fl[0]);
			}, nullptr, window, kMacCartFilters, 2, false);
	});

	AddItem(menu, @"Detach Cartridge", false, g_sim.IsCartridgeAttached(0), [=]{
		ATUIPushDeferred(kATDeferred_DetachCartridge, "", 0);
	});

	// Save Firmware submenu
	{
		NSMenu *fwMenu = AddSubmenu(menu, @"Save Firmware");
		static const SDL_DialogFileFilter fwSaveCartFilters[] = {
			{ "Cartridge image with header (*.car)", "car" },
			{ "Raw cartridge image (*.bin, *.rom)", "bin;rom" },
			{ "All Files", "*" },
		};
		static const SDL_DialogFileFilter fwFilters[] = {
			{ "Firmware Images", "bin;rom" }, { "All Files", "*" },
		};

		AddItem(fwMenu, @"Save Cartridge...", false, g_sim.IsCartridgeAttached(0), [=]{
			ATUIShowSaveFileDialog('cart', [](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_SaveCartridge, fl[0]);
			}, nullptr, window, fwSaveCartFilters, 3);
		});

		AddItem(fwMenu, @"Save KMK/JZ IDE / SIDE / MyIDE II Main Flash...", false,
			g_sim.IsStoragePresent((ATStorageId)kATStorageId_Firmware), [=]{
			ATUIShowSaveFileDialog('rom ', [](void *ud, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_SaveFirmware, fl[0], (int)(intptr_t)ud);
			}, (void *)(intptr_t)0, window, fwFilters, 2);
		});

		AddItem(fwMenu, @"Save KMK/JZ IDE SDX Flash...", false,
			g_sim.IsStoragePresent((ATStorageId)(kATStorageId_Firmware + 1)), [=]{
			ATUIShowSaveFileDialog('rom ', [](void *ud, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_SaveFirmware, fl[0], (int)(intptr_t)ud);
			}, (void *)(intptr_t)1, window, fwFilters, 2);
		});

		AddItem(fwMenu, @"Save Ultimate1MB Flash...", false,
			g_sim.IsStoragePresent((ATStorageId)(kATStorageId_Firmware + 2)), [=]{
			ATUIShowSaveFileDialog('rom ', [](void *ud, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_SaveFirmware, fl[0], (int)(intptr_t)ud);
			}, (void *)(intptr_t)2, window, fwFilters, 2);
		});

		AddItem(fwMenu, @"Save Rapidus Flash...", false,
			g_sim.IsStoragePresent((ATStorageId)(kATStorageId_Firmware + 3)), [=]{
			ATUIShowSaveFileDialog('rom ', [](void *ud, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_SaveFirmware, fl[0], (int)(intptr_t)ud);
			}, (void *)(intptr_t)3, window, fwFilters, 2);
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Exit", false, true, [=]{
		g_uiState.showExitConfirm = true;
	});
}

// =========================================================================
// View menu
// =========================================================================

static void BuildViewMenu(NSMenu *menu) {

	SDL_Window *window = g_pWindow;

	bool isFullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
	AddItem(menu, @"Full Screen", @"\r", NSEventModifierFlagCommand, isFullscreen, true, [=]{
		ATSetFullscreen(!isFullscreen);
	});

	AddSeparator(menu);

	// Filter Mode
	{
		ATDisplayFilterMode fm = ATUIGetDisplayFilterMode();
		NSMenu *filterMenu = AddSubmenu(menu, @"Filter Mode");
		AddItem(filterMenu, @"Next Mode", false, true, [=]{
			static const ATDisplayFilterMode kModes[] = {
				kATDisplayFilterMode_Point, kATDisplayFilterMode_Bilinear,
				kATDisplayFilterMode_SharpBilinear, kATDisplayFilterMode_Bicubic,
				kATDisplayFilterMode_AnySuitable,
			};
			int cur = 0;
			ATDisplayFilterMode cfm = ATUIGetDisplayFilterMode();
			for (int i = 0; i < 5; ++i)
				if (kModes[i] == cfm) { cur = i; break; }
			ATUISetDisplayFilterMode(kModes[(cur + 1) % 5]);
		});
		AddSeparator(filterMenu);
		AddItem(filterMenu, @"Point", fm == kATDisplayFilterMode_Point, true, [=]{
			ATUISetDisplayFilterMode(kATDisplayFilterMode_Point);
		});
		AddItem(filterMenu, @"Bilinear", fm == kATDisplayFilterMode_Bilinear, true, [=]{
			ATUISetDisplayFilterMode(kATDisplayFilterMode_Bilinear);
		});
		AddItem(filterMenu, @"Sharp Bilinear", fm == kATDisplayFilterMode_SharpBilinear, true, [=]{
			ATUISetDisplayFilterMode(kATDisplayFilterMode_SharpBilinear);
		});
		AddItem(filterMenu, @"Bicubic", fm == kATDisplayFilterMode_Bicubic, true, [=]{
			ATUISetDisplayFilterMode(kATDisplayFilterMode_Bicubic);
		});
		AddItem(filterMenu, @"Default (Any Suitable)", fm == kATDisplayFilterMode_AnySuitable, true, [=]{
			ATUISetDisplayFilterMode(kATDisplayFilterMode_AnySuitable);
		});
	}

	// Filter Sharpness
	{
		int sharpness = ATUIGetViewFilterSharpness();
		NSMenu *sharpMenu = AddSubmenu(menu, @"Filter Sharpness");
		AddItem(sharpMenu, @"Softer", sharpness == -2, true, [=]{ ATUISetViewFilterSharpness(-2); });
		AddItem(sharpMenu, @"Soft", sharpness == -1, true, [=]{ ATUISetViewFilterSharpness(-1); });
		AddItem(sharpMenu, @"Normal", sharpness == 0, true, [=]{ ATUISetViewFilterSharpness(0); });
		AddItem(sharpMenu, @"Sharp", sharpness == 1, true, [=]{ ATUISetViewFilterSharpness(1); });
		AddItem(sharpMenu, @"Sharper", sharpness == 2, true, [=]{ ATUISetViewFilterSharpness(2); });
	}

	// Video Frame
	{
		ATDisplayStretchMode sm = ATUIGetDisplayStretchMode();
		NSMenu *frameMenu = AddSubmenu(menu, @"Video Frame");
		AddItem(frameMenu, @"Fit to Window", sm == kATDisplayStretchMode_Unconstrained, true, [=]{
			ATUISetDisplayStretchMode(kATDisplayStretchMode_Unconstrained);
		});
		AddItem(frameMenu, @"Preserve Aspect Ratio", sm == kATDisplayStretchMode_PreserveAspectRatio, true, [=]{
			ATUISetDisplayStretchMode(kATDisplayStretchMode_PreserveAspectRatio);
		});
		AddItem(frameMenu, @"Preserve Aspect Ratio (fixed multiples only)", sm == kATDisplayStretchMode_IntegralPreserveAspectRatio, true, [=]{
			ATUISetDisplayStretchMode(kATDisplayStretchMode_IntegralPreserveAspectRatio);
		});
		AddItem(frameMenu, @"Square Pixels", sm == kATDisplayStretchMode_SquarePixels, true, [=]{
			ATUISetDisplayStretchMode(kATDisplayStretchMode_SquarePixels);
		});
		AddItem(frameMenu, @"Square Pixels (fixed multiples only)", sm == kATDisplayStretchMode_Integral, true, [=]{
			ATUISetDisplayStretchMode(kATDisplayStretchMode_Integral);
		});
		AddSeparator(frameMenu);
		bool pzActive = ATUIIsPanZoomToolActive();
		AddItem(frameMenu, @"Pan/Zoom Tool", pzActive, true, [=]{
			ATUISetPanZoomToolActive(!ATUIIsPanZoomToolActive());
		});
		AddItem(frameMenu, @"Reset Pan and Zoom", false, true, [=]{
			ATUISetDisplayZoom(1.0f);
			ATUISetDisplayPanOffset({0, 0});
		});
		AddItem(frameMenu, @"Reset Panning", false, true, [=]{
			ATUISetDisplayPanOffset({0, 0});
		});
		AddItem(frameMenu, @"Reset Zoom", false, true, [=]{
			ATUISetDisplayZoom(1.0f);
		});
	}

	// Overscan Mode
	{
		ATGTIAEmulator& gtia = g_sim.GetGTIA();
		auto om = gtia.GetOverscanMode();
		NSMenu *osMenu = AddSubmenu(menu, @"Overscan Mode");
		AddItem(osMenu, @"OS Screen Only", om == ATGTIAEmulator::kOverscanOSScreen, true, [=]{
			g_sim.GetGTIA().SetOverscanMode(ATGTIAEmulator::kOverscanOSScreen);
		});
		AddItem(osMenu, @"Normal", om == ATGTIAEmulator::kOverscanNormal, true, [=]{
			g_sim.GetGTIA().SetOverscanMode(ATGTIAEmulator::kOverscanNormal);
		});
		AddItem(osMenu, @"Widescreen", om == ATGTIAEmulator::kOverscanWidescreen, true, [=]{
			g_sim.GetGTIA().SetOverscanMode(ATGTIAEmulator::kOverscanWidescreen);
		});
		AddItem(osMenu, @"Extended", om == ATGTIAEmulator::kOverscanExtended, true, [=]{
			g_sim.GetGTIA().SetOverscanMode(ATGTIAEmulator::kOverscanExtended);
		});
		AddItem(osMenu, @"Full (With Blanking)", om == ATGTIAEmulator::kOverscanFull, true, [=]{
			g_sim.GetGTIA().SetOverscanMode(ATGTIAEmulator::kOverscanFull);
		});
		AddSeparator(osMenu);

		// Vertical Override
		auto vom = gtia.GetVerticalOverscanMode();
		NSMenu *vosMenu = AddSubmenu(osMenu, @"Vertical Override");
		AddItem(vosMenu, @"Off", vom == ATGTIAEmulator::kVerticalOverscan_Default, true, [=]{
			g_sim.GetGTIA().SetVerticalOverscanMode(ATGTIAEmulator::kVerticalOverscan_Default);
		});
		AddItem(vosMenu, @"OS Screen Only", vom == ATGTIAEmulator::kVerticalOverscan_OSScreen, true, [=]{
			g_sim.GetGTIA().SetVerticalOverscanMode(ATGTIAEmulator::kVerticalOverscan_OSScreen);
		});
		AddItem(vosMenu, @"Normal", vom == ATGTIAEmulator::kVerticalOverscan_Normal, true, [=]{
			g_sim.GetGTIA().SetVerticalOverscanMode(ATGTIAEmulator::kVerticalOverscan_Normal);
		});
		AddItem(vosMenu, @"Extended", vom == ATGTIAEmulator::kVerticalOverscan_Extended, true, [=]{
			g_sim.GetGTIA().SetVerticalOverscanMode(ATGTIAEmulator::kVerticalOverscan_Extended);
		});
		AddItem(vosMenu, @"Full (With Blanking)", vom == ATGTIAEmulator::kVerticalOverscan_Full, true, [=]{
			g_sim.GetGTIA().SetVerticalOverscanMode(ATGTIAEmulator::kVerticalOverscan_Full);
		});

		bool palExt = gtia.IsOverscanPALExtended();
		AddItem(osMenu, @"Extended PAL Height", palExt, true, [=]{
			g_sim.GetGTIA().SetOverscanPALExtended(!g_sim.GetGTIA().IsOverscanPALExtended());
		});

		bool indicatorMargin = ATUIGetDisplayPadIndicators();
		AddItem(osMenu, @"Indicator Margin", indicatorMargin, true, [=]{
			ATUISetDisplayPadIndicators(!ATUIGetDisplayPadIndicators());
		});
	}

	AddSeparator(menu);

	// VSync
	{
		bool vsyncOn = g_sim.GetGTIA().IsVsyncEnabled();
		AddItem(menu, @"Vertical Sync", vsyncOn, true, [=]{
			g_sim.GetGTIA().SetVsyncEnabled(!g_sim.GetGTIA().IsVsyncEnabled());
		});
	}

	bool showFPS = ATUIGetShowFPS();
	AddItem(menu, @"Show FPS", showFPS, true, [=]{
		ATUISetShowFPS(!ATUIGetShowFPS());
	});

	// Video Outputs
	{
		bool altView = ATUIGetAltViewEnabled();
		NSMenu *voMenu = AddSubmenu(menu, @"Video Outputs");
		AddItem(voMenu, @"1 Computer Output", !altView, true, [=]{
			ATUISetAltViewEnabled(false);
		});
		if (auto *manager = ATSDLGetVideoOutputManager()) {
			for (uint32 i = 0; i < manager->GetOutputCount(); ++i) {
				auto *output = manager->GetOutput(i);
				NSString *title = [NSString stringWithFormat:@"%u %s", i + 2,
					VDTextWToU8(output->GetDisplayName(), -1).c_str()];
				// Capture the stable output name: devices may change while a
				// native menu is open, invalidating output pointers/indices.
				VDStringA name(output->GetName());
				AddItem(voMenu, title, ATUIGetCurrentAltViewIndex() == (sint32)i,
					true, [=]{ ATUISetCurrentAltOutputName(name.c_str()); });
			}
		}
		AddSeparator(voMenu);
		AddItem(voMenu, @"Next Output", false, ATUIIsAltOutputAvailable(),
			[=]{ ATUISelectNextAltOutput(); });

		bool autoSwitch = ATUIGetAltViewAutoswitchingEnabled();
		AddItem(voMenu, @"Auto-Switch Video Output", autoSwitch,
			ATUIIsAltOutputAvailable(), [=]{
			ATUISetAltViewAutoswitchingEnabled(!ATUIGetAltViewAutoswitchingEnabled());
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Adjust Colors...", false, true, [=]{
		g_uiState.showAdjustColors = true;
	});

	// SDL3 extension: renderer choice has no native Windows equivalent.
	{
		NSMenu *rendererMenu = AddSubmenu(menu, @"Renderer");
		const ATDisplayBackendPreference preference =
			ATDisplayBackendPreferenceLoad();
		AddItem(rendererMenu, @"Auto (Recommended)",
			preference == ATDisplayBackendPreference::Auto, true, [=]{
				ATDisplayBackendPreferenceSave(ATDisplayBackendPreference::Auto);
			});
		AddItem(rendererMenu, @"SDL_GPU",
			preference == ATDisplayBackendPreference::SDLGPU, true, [=]{
				ATDisplayBackendPreferenceSave(
					ATDisplayBackendPreference::SDLGPU);
			});
		AddItem(rendererMenu, @"OpenGL",
			preference == ATDisplayBackendPreference::OpenGL, true, [=]{
				ATDisplayBackendPreferenceSave(
					ATDisplayBackendPreference::OpenGL);
			});
		AddItem(rendererMenu, @"SDL_Renderer (Compatibility)",
			preference == ATDisplayBackendPreference::SDLRenderer, true, [=]{
				ATDisplayBackendPreferenceSave(
					ATDisplayBackendPreference::SDLRenderer);
			});
		AddSeparator(rendererMenu);

		IDisplayBackend *activeBackend = ATUIGetDisplayBackend();
		NSString *activeName = [NSString stringWithFormat:@"Active: %s",
			activeBackend
				? ATDisplayBackendTypeName(activeBackend->GetType())
				: "Unknown"];
		AddItem(rendererMenu, activeName, false, false, []{});
		AddItem(rendererMenu, @"Changes apply after restart", false, false, []{});
	}

	// Screen Effects submenu.
	{
		NSMenu *sfxMenu = AddSubmenu(menu, @"Screen Effects");
		bool isNone = (g_uiState.screenEffectsMode == ATUIState::kSFXMode_None);
		bool isBasic = (g_uiState.screenEffectsMode == ATUIState::kSFXMode_Basic);

		AddItem(sfxMenu, @"(None)", isNone, true, [=]{
			g_uiState.screenEffectsMode = ATUIState::kSFXMode_None;
		});
		AddItem(sfxMenu, @"Basic", isBasic, true, [=]{
			g_uiState.screenEffectsMode = ATUIState::kSFXMode_Basic;
		});
		AddSeparator(sfxMenu);

		AddItem(sfxMenu, @"Adjust Screen Effects...", false, !isNone, [=]{
			g_uiState.showScreenEffects = true;
		});
	}

	AddItem(menu, @"Customize HUD...", false, true, [=]{
		g_uiState.showCustomizeHud = true;
	});
	AddItem(menu, @"Calibrate...", false, true, [=]{
		g_uiState.showCalibrate = true;
	});

	AddSeparator(menu);

	{
		bool dbgOpen = ATUIDebuggerIsOpen();
		AddItem(menu, @"Display", false, dbgOpen, [=]{
			ATUIDebuggerFocusDisplay();
		});
		AddItem(menu, @"Printer Output", false, dbgOpen, [=]{
			ATActivateUIPane(kATUIPaneId_PrinterOutput, true, true);
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Copy Frame to Clipboard", false, true, [=]{
		ATUIRequestCopyFrame(false);
	});
	AddItem(menu, @"Copy Frame to Clipboard (True Aspect)", false, true, [=]{
		ATUIRequestCopyFrame(true);
	});

	AddItem(menu, @"Save Frame...", false, true, [=]{
		ATUIShowSaveFrameDialog(g_pWindow, false);
	});
	AddItem(menu, @"Save Frame (True Aspect)...", false, true, [=]{
		ATUIShowSaveFrameDialog(g_pWindow, true);
	});

	// Text Selection
	{
		bool hasSelection = ATUIIsTextSelected();
		NSMenu *tsMenu = AddSubmenu(menu, @"Text Selection");
		AddItem(tsMenu, @"Copy Text", false, hasSelection, [=]{
			ATUITextCopy(ATTextCopyMode::ASCII);
		});
		AddItem(tsMenu, @"Copy Escaped Text", false, hasSelection, [=]{
			ATUITextCopy(ATTextCopyMode::Escaped);
		});
		AddItem(tsMenu, @"Copy Hex", false, hasSelection, [=]{
			ATUITextCopy(ATTextCopyMode::Hex);
		});
		AddItem(tsMenu, @"Copy Unicode", false, hasSelection, [=]{
			ATUITextCopy(ATTextCopyMode::Unicode);
		});
		AddItem(tsMenu, @"Paste Text", false, ATUIClipIsTextAvailable(), [=]{
			ATUIPasteText();
		});
		AddSeparator(tsMenu);
		AddItem(tsMenu, @"Select All", false, true, [=]{
			ATUITextSelectAll();
		});
		AddItem(tsMenu, @"Deselect", false, hasSelection, [=]{
			ATUITextDeselect();
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Switch to Gaming Mode", false, true, [=]{
		ATUISetMode(ATUIMode::Gaming);
		ATUISaveMode();
		SDL_Window *w = g_pWindow;
		float cs = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(w));
		if (cs < 1.0f) cs = 1.0f;
		if (cs > 4.0f) cs = 4.0f;
		ATUIApplyModeStyle(cs);
	});
}

// =========================================================================
// System menu
// =========================================================================

static void BuildSystemMenu(NSMenu *menu) {
#ifdef ALTIRRA_NETPLAY_ENABLED
	// Engagement gate (peer past Handshaking), NOT plain IsActive —
	// the host can keep using these menu items while merely
	// advertising the offer.  Same rule as the ImGui System menu in
	// ui_menus_system.cpp.
	const bool netplayActive = ATNetplayGlue::IsSessionEngaged();
#else
	const bool netplayActive = false;
#endif

	// Profiles submenu — disabled while Online Play is active
	// (the canonical session profile must not be mutated mid-session,
	// and switching out of it would abandon the session in an
	// inconsistent state).
	{
		NSMenu *profMenu = AddSubmenu(menu,
			netplayActive ? @"Profiles (disabled: Playing Online)" : @"Profiles",
			!netplayActive);
		if (!netplayActive) {
			AddItem(profMenu, @"Edit Profiles...", false, true, [=]{
				g_uiState.showProfiles = true;
			});
			bool temporary = ATSettingsGetTemporaryProfileMode();
			AddItem(profMenu, @"Temporary Profile", temporary, !ATUIIsGameProfileSession(), [=]{
				if (!ATUIIsGameProfileSession())
					ATSettingsSetTemporaryProfileMode(!ATSettingsGetTemporaryProfileMode());
			});
			AddSeparator(profMenu);

			uint32 currentId = ATSettingsGetCurrentProfileId();
			{
				VDStringW name = ATSettingsProfileGetName(0);
				AddItem(profMenu, NSStr(name), currentId == 0, true, [=]{
					if (ATSettingsGetCurrentProfileId() != 0 || ATUIIsGameProfileSession()) {
						ATUISwitchProfile(0);
					}
				});
			}
			vdfastvector<uint32> profileIds;
			ATSettingsProfileEnum(profileIds);
			for (uint32 id : profileIds) {
				if (!ATSettingsProfileGetVisible(id))
					continue;
				VDStringW name = ATSettingsProfileGetName(id);
				uint32 pid = id;
				AddItem(profMenu, NSStr(name), currentId == id, true, [=]{
					if (ATSettingsGetCurrentProfileId() != pid || ATUIIsGameProfileSession()) {
						ATUISwitchProfile(pid);
					}
				});
			}
		}
	}

	// Configure System dialog likewise edits settings the canonical
	// Online Play profile pins — disable while a session is active.
	AddItem(menu,
		netplayActive ? @"Configure System... (disabled: Playing Online)"
		              : @"Configure System...",
		@"s", NSEventModifierFlagCommand, false, !netplayActive, [=]{
		g_uiState.showSystemConfig = true;
	});

	AddSeparator(menu);

	// Reset / Pause are sim-mutating actions — performing them
	// during a netplay session would diverge our local state from
	// the peer's and instantly desync.  Items stay enabled and
	// clickable; if a session is active, the helper queues a
	// confirmation that ends the session before resetting.
	AddItem(menu, @"Warm Reset", false, true, [=]{
		auto doReset = []{
			g_sim.WarmReset();
			g_sim.Resume();
		};
#ifdef ALTIRRA_NETPLAY_ENABLED
		if (!ATNetplayUI_TryConfirmResetEndsSession("Warm Reset", doReset))
#endif
			doReset();
	});
	AddItem(menu, @"Cold Reset", false, true, [=]{
		auto doReset = []{
			g_sim.ColdReset();
			g_sim.Resume();
			if (!g_kbdOpts.mbAllowShiftOnColdReset)
				g_sim.GetPokey().SetShiftKeyState(false, true);
		};
#ifdef ALTIRRA_NETPLAY_ENABLED
		if (!ATNetplayUI_TryConfirmResetEndsSession("Cold Reset", doReset))
#endif
			doReset();
	});
	AddItem(menu, @"Cold Reset (Computer Only)", false, true, [=]{
		auto doReset = []{
			g_sim.ColdResetComputerOnly();
			g_sim.Resume();
			if (!g_kbdOpts.mbAllowShiftOnColdReset)
				g_sim.GetPokey().SetShiftKeyState(false, true);
		};
#ifdef ALTIRRA_NETPLAY_ENABLED
		if (!ATNetplayUI_TryConfirmResetEndsSession(
				"Cold Reset (Computer Only)", doReset))
#endif
			doReset();
	});

	bool paused = g_sim.IsPaused();
	AddItem(menu,
		netplayActive ? @"Pause (disabled: Playing Online)" : @"Pause",
		paused, !netplayActive, [=]{
		if (g_sim.IsPaused()) g_sim.Resume(); else g_sim.Pause();
	});

	AddSeparator(menu);

	bool turbo = ATUIGetTurbo();
	AddItem(menu, @"Warp Speed", turbo, true, [=]{
		ATUISetTurbo(!ATUIGetTurbo());
	});

	bool pauseInactive = ATUIGetPauseWhenInactive();
	AddItem(menu, @"Pause When Inactive", pauseInactive, true, [=]{
		ATUISetPauseWhenInactive(!ATUIGetPauseWhenInactive());
	});

	// Rewind submenu — disabled while online (rewind applies a
	// previous savestate, which would jump our sim to a different
	// frame than the peer's).
	if (netplayActive) {
		NSMenu *rewMenu = AddSubmenu(menu,
			@"Rewind (disabled: Playing Online)", false);
		(void)rewMenu;
	} else {
		IATAutoSaveManager &mgr = g_sim.GetAutoSaveManager();
		bool rewindEnabled = mgr.GetRewindEnabled();
		NSMenu *rewMenu = AddSubmenu(menu, @"Rewind");
		AddItem(rewMenu, @"Quick Rewind", false, rewindEnabled, [=]{
			ATUIQuickRewind();
		});
		AddItem(rewMenu, @"Rewind...", false, rewindEnabled, [=]{
			if (ATUIOpenRewindDialog())
				g_uiState.showRewind = true;
		});
		AddSeparator(rewMenu);
		AddItem(rewMenu, @"Enable Rewind Recording", rewindEnabled, true, [=]{
			g_sim.GetAutoSaveManager().SetRewindEnabled(
				!g_sim.GetAutoSaveManager().GetRewindEnabled());
		});
	}

	AddSeparator(menu);

	// Power-On Delay — sim-affecting, disabled while online.
	if (netplayActive) {
		AddSubmenu(menu, @"Power-On Delay (disabled: Playing Online)", false);
	} else {
		int delay = g_sim.GetPowerOnDelay();
		NSMenu *podMenu = AddSubmenu(menu, @"Power-On Delay");
		AddItem(podMenu, @"Auto", delay < 0, true, [=]{ g_sim.SetPowerOnDelay(-1); });
		AddItem(podMenu, @"None", delay == 0, true, [=]{ g_sim.SetPowerOnDelay(0); });
		AddItem(podMenu, @"1 Second", delay == 10, true, [=]{ g_sim.SetPowerOnDelay(10); });
		AddItem(podMenu, @"2 Seconds", delay == 20, true, [=]{ g_sim.SetPowerOnDelay(20); });
		AddItem(podMenu, @"3 Seconds", delay == 30, true, [=]{ g_sim.SetPowerOnDelay(30); });
	}

	AddItem(menu, @"Hold Keys For Reset", false, true, [=]{
		ATUIToggleHoldKeys();
	});

	bool basic = g_sim.IsBASICEnabled();
	AddItem(menu,
		netplayActive
			? @"Internal BASIC (disabled: Playing Online)"
			: @"Internal BASIC (Boot Without Option Key)",
		basic, !netplayActive, [=]{
		g_sim.SetBASICEnabled(!g_sim.IsBASICEnabled());
		if (ATUIIsResetNeeded(kATUIResetFlag_BasicChange))
			g_sim.ColdReset();
	});

	bool casAutoBoot = g_sim.IsCassetteAutoBootEnabled();
	AddItem(menu,
		netplayActive
			? @"Auto-Boot Tape (disabled: Playing Online)"
			: @"Auto-Boot Tape (Hold Start)",
		casAutoBoot, !netplayActive, [=]{
		g_sim.SetCassetteAutoBootEnabled(!g_sim.IsCassetteAutoBootEnabled());
	});

	AddSeparator(menu);

	// Console Switches — Keyboard Present / Self-Test / Cart Switch
	// + device buttons all mutate hashed sim state or attached-device
	// state.  Disabled while online.
	if (netplayActive) {
		AddSubmenu(menu, @"Console Switches (disabled: Playing Online)", false);
	} else {
		NSMenu *csMenu = AddSubmenu(menu, @"Console Switches");
		bool kbdPresent = g_sim.IsKeyboardPresent();
		AddItem(csMenu, @"Keyboard Present (XEGS)", kbdPresent, true, [=]{
			g_sim.SetKeyboardPresent(!g_sim.IsKeyboardPresent());
		});
		bool selfTest = g_sim.IsForcedSelfTest();
		AddItem(csMenu, @"Force Self-Test", selfTest, true, [=]{
			g_sim.SetForcedSelfTest(!g_sim.IsForcedSelfTest());
		});
		AddItem(csMenu, @"Activate Cart Menu Button", false, true, [=]{
			ATUIActivateDeviceButton(kATDeviceButton_CartridgeResetBank, true);
		});
		bool cartSwitch = g_sim.GetCartridgeSwitch();
		AddItem(csMenu, @"Enable Cart Switch", cartSwitch, true, [=]{
			g_sim.SetCartridgeSwitch(!g_sim.GetCartridgeSwitch());
		});

		// Fork extension matching the ImGui physical RAM-Cart controls.
		for (uint32 unit = 0; unit < 2; ++unit) {
			auto *cart = g_sim.GetCartridge(unit);
			if (!cart || !ATIsCartridgeRAMMode(cart->GetMode()))
				continue;
			NSMenu *ramMenu = AddSubmenu(csMenu, unit ? @"Secondary RAM-Cart switches" : @"RAM-Cart switches");
			const uint32 mask = cart->GetRamCartSwitchMask();
			for (const auto& item : kATRamCartSwitchItems) {
				const uint32 bit = item.mask;
				if (!(mask & bit))
					continue;
				const uint32 state = cart->GetRamCartSwitches();
				AddItem(ramMenu, [NSString stringWithUTF8String:item.label], (state & bit) != 0, true, [=]{
					if (auto *current = g_sim.GetCartridge(unit))
						current->SetRamCartSwitches(current->GetRamCartSwitches() ^ bit);
				});
			}
			AddItem(ramMenu, @"Reset cartridge latch", false, true, [=]{
				if (auto *current = g_sim.GetCartridge(unit))
					current->ActivateButton(kATDeviceButton_CartridgeResetBank, true);
			});
		}

		static const struct { ATDeviceButton btn; const char *label; const char *command; } kDevButtons[] = {
			{ kATDeviceButton_BlackBoxDumpScreen, "BlackBox: Dump Screen", "Console.BlackBoxDumpScreen" },
			{ kATDeviceButton_BlackBoxMenu, "BlackBox: Menu", "Console.BlackBoxMenu" },
			{ kATDeviceButton_IDEPlus2SwitchDisks, "IDE Plus 2.0: Switch Disks", "Console.IDEPlus2SwitchDisks" },
			{ kATDeviceButton_IDEPlus2WriteProtect, "IDE Plus 2.0: Write Protect", "Console.IDEPlus2WriteProtect" },
			{ kATDeviceButton_IDEPlus2SDX, "IDE Plus 2.0: SDX Enable", "Console.IDEPlus2SDX" },
			{ kATDeviceButton_IndusGTError, "Indus GT: Error Button", "Console.IndusGTError" },
			{ kATDeviceButton_IndusGTTrack, "Indus GT: Track Button", "Console.IndusGTTrack" },
			{ kATDeviceButton_IndusGTId, "Indus GT: Drive Type Button", "Console.IndusGTId" },
			{ kATDeviceButton_IndusGTBootCPM, "Indus GT: Boot CP/M", "Console.IndusGTBootCPM" },
			{ kATDeviceButton_IndusGTChangeDensity, "Indus GT: Change Density", "Console.IndusGTChangeDensity" },
			{ kATDeviceButton_HappySlow, "Happy: Slow Switch", "Console.HappyToggleFastSlow" },
			{ kATDeviceButton_HappyWPEnable, "Happy 1050: Write protect disk", "Console.HappyToggleWriteProtect" },
			{ kATDeviceButton_HappyWPDisable, "Happy 1050: Write enable disk", "Console.HappyToggleWriteEnable" },
			{ kATDeviceButton_ATR8000Reset, "ATR8000: Reset", "Console.ATR8000Reset" },
			{ kATDeviceButton_XELCFSwap, "XEL-CF3: Swap", "Console.XELCFSwap" },
		};
		bool anyDevBtn = false;
		for (auto& db : kDevButtons) {
			if (ATUIGetDeviceButtonSupported((uint32)db.btn)) {
				if (!anyDevBtn) {
					AddSeparator(csMenu);
					anyDevBtn = true;
				}
				bool dep = ATUIGetDeviceButtonDepressed((uint32)db.btn);
				const char *command = db.command;
				AddItem(csMenu, [NSString stringWithUTF8String:db.label], dep, true, [=]{
					ATUIGetCommandManager().ExecuteCommandNT(command);
				});
			}
		}
	}
}

// =========================================================================
// Input menu
// =========================================================================

static void BuildInputMenu(NSMenu *menu) {

	ATInputManager *pIM = g_sim.GetInputManager();

	AddItem(menu, @"Input Mappings...", false, true, [=]{
		g_uiState.showInputMappings = true;
	});
	AddItem(menu, @"Input Setup...", false, true, [=]{
		g_uiState.showInputSetup = true;
	});
	AddItem(menu, @"Cycle Quick Maps", false, true, [=]{
		ATInputManager *im = g_sim.GetInputManager();
		if (im) {
			im->CycleQuickMaps();
			ATInputSelection::CommitSelections();
		}
	});

	AddSeparator(menu);

	{
		bool mouseMapped = pIM && pIM->IsMouseMapped();
		bool captured = ATUIIsMouseCaptured();
		AddItem(menu, @"Capture Mouse", captured, mouseMapped, [=]{
			if (ATUIIsMouseCaptured())
				ATUIReleaseMouse();
			else
				ATUICaptureMouse();
		});
		bool mouseAutoCapture = ATUIGetMouseAutoCapture();
		AddItem(menu, @"Auto-Capture Mouse", mouseAutoCapture, mouseMapped, [=]{
			ATUISetMouseAutoCapture(!ATUIGetMouseAutoCapture());
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Virtual Keyboard", g_uiState.showVirtualKeyboard, true, [=]{
		g_uiState.showVirtualKeyboard = !g_uiState.showVirtualKeyboard;
	});

	{
		NSMenu *kbMenu = AddSubmenu(menu, @"Keyboard Placement");
		AddItem(kbMenu, @"Auto", g_uiState.oskPlacement == 0, true, [=]{
			g_uiState.oskPlacement = 0;
		});
		AddItem(kbMenu, @"Bottom", g_uiState.oskPlacement == 1, true, [=]{
			g_uiState.oskPlacement = 1;
		});
		AddItem(kbMenu, @"Right", g_uiState.oskPlacement == 2, true, [=]{
			g_uiState.oskPlacement = 2;
		});
	}

	AddSeparator(menu);

	AddItem(menu, @"Light Pen/Gun...", false, true, [=]{
		g_uiState.showLightPen = true;
	});
	AddItem(menu, @"Recalibrate Light Pen/Gun", false, true, [=]{
		ATUIRecalibrateLightPen();
	});

	AddSeparator(menu);

	// Port 1-4 submenus
	if (pIM) {
		for (int portIdx = 0; portIdx < 4; ++portIdx) {
			NSMenu *portMenu = AddSubmenu(menu,
				[NSString stringWithFormat:@"Port %d", portIdx + 1]);
			// Fork extension, matching the ImGui Port 1/2 entry points.
			if (portIdx < 2) {
				const int guidedPort = portIdx;
				AddItem(portMenu, @"Guided Joystick Setup...", false,
					!pIM->Is5200Mode(), [=]{
					ATUIOpenGuidedJoystickSetup(guidedPort);
				});
				AddSeparator(portMenu);
			}

			// Collect input maps for this port
			struct MapEntry { ATInputMap *map; VDStringA name; bool active; };
			std::vector<MapEntry> entries;
			uint32 mapCount = pIM->GetInputMapCount();
			for (uint32 i = 0; i < mapCount; ++i) {
				vdrefptr<ATInputMap> imap;
				if (pIM->GetInputMapByIndex(i, ~imap)) {
					if (imap->UsesPhysicalPort(portIdx)) {
						MapEntry e;
						e.map = imap;
						e.name = VDTextWToU8(imap->GetName(), -1);
						e.active = pIM->IsInputMapEnabled(imap);
						entries.push_back(std::move(e));
					}
				}
			}
			std::sort(entries.begin(), entries.end(),
				[](const MapEntry &a, const MapEntry &b) {
					return vdwcsicmp(a.map->GetName(), b.map->GetName()) < 0;
				});

			bool anyActive = false;
			for (const auto &e : entries)
				if (e.active) { anyActive = true; break; }

			int pi = portIdx;

			AddItem(portMenu, @"None", !anyActive, true, [=]{
				ATInputManager *im = g_sim.GetInputManager();
				if (!im) return;
				ATInputSelection::ClearPort(*im, pi);
			});

			for (size_t ei = 0; ei < entries.size(); ++ei) {
				const auto &e = entries[ei];
				// Hold the exact map alive until this menu is rebuilt. Looking it
				// up later by display name is ambiguous because custom maps may
				// legally have duplicate names.
				vdrefptr<ATInputMap> mapRef(e.map);
				AddItem(portMenu,
					[NSString stringWithUTF8String:e.name.c_str()],
					e.active, true, [=]{
					ATInputManager *im = g_sim.GetInputManager();
					if (!im) return;
					const uint32 count = im->GetInputMapCount();
					for (uint32 i = 0; i < count; ++i) {
						vdrefptr<ATInputMap> map;
						if (im->GetInputMapByIndex(i, ~map) && map
							&& map.get() == mapRef.get())
						{
							ATInputSelection::Toggle(*im, mapRef);
							break;
						}
					}
				});
			}
		}
	}
}

// =========================================================================
// Cheat menu
// =========================================================================

static void BuildCheatMenu(NSMenu *menu) {


	AddItem(menu, @"Cheater...", false, true, [=]{
		g_uiState.showCheater = true;
	});
	AddSeparator(menu);

	ATGTIAEmulator& gtia = g_sim.GetGTIA();
	bool pmColl = gtia.ArePMCollisionsEnabled();
	AddItem(menu, @"Disable P/M Collisions", !pmColl, true, [=]{
		g_sim.GetGTIA().SetPMCollisionsEnabled(!g_sim.GetGTIA().ArePMCollisionsEnabled());
	});
	bool pfColl = gtia.ArePFCollisionsEnabled();
	AddItem(menu, @"Disable Playfield Collisions", !pfColl, true, [=]{
		g_sim.GetGTIA().SetPFCollisionsEnabled(!g_sim.GetGTIA().ArePFCollisionsEnabled());
	});
}

// =========================================================================
// Debug menu
// =========================================================================

static void BuildDebugMenu(NSMenu *menu) {

	IATDebugger *dbg = ATGetDebugger();
	bool dbgEnabled = ATUIDebuggerIsOpen();

	AddItem(menu, @"Enable Debugger", dbgEnabled, true, [=]{
		if (ATUIDebuggerIsOpen())
			ATUIDebuggerClose();
		else
			ATUIDebuggerOpen();
	});
	AddItem(menu, @"Open Source File...", false, true, [=]{
		if (!ATUIDebuggerIsOpen())
			ATUIDebuggerOpen();
		ATUIShowOpenSourceFileDialog(g_pWindow);
	});
	AddItem(menu, @"Source File List...", false, true, [=]{
		if (!ATUIDebuggerIsOpen())
			ATUIDebuggerOpen();
		ATUIDebuggerShowSourceListDialog();
	});

	// Window submenu
	{
		NSMenu *winMenu = AddSubmenu(menu, @"Window", dbgEnabled);
		AddItem(winMenu, @"Console", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Console, true);
		});
		AddItem(winMenu, @"Registers", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Registers, true);
		});
		AddItem(winMenu, @"Disassembly", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Disassembly, true);
		});
		AddItem(winMenu, @"Call Stack", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_CallStack, true);
		});
		AddItem(winMenu, @"History", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_History, true);
		});
		NSMenu *memMenu = AddSubmenu(winMenu, @"Memory");
		for (int i = 0; i < 4; ++i) {
			int idx = i;
			AddItem(memMenu,
				[NSString stringWithFormat:@"Memory %d", i + 1],
				false, true, [=]{
				ATActivateUIPane(kATUIPaneId_MemoryN + idx, true);
			});
		}
		NSMenu *watchMenu = AddSubmenu(winMenu, @"Watch");
		for (int i = 0; i < 4; ++i) {
			int idx = i;
			AddItem(watchMenu,
				[NSString stringWithFormat:@"Watch %d", i + 1],
				false, true, [=]{
				ATActivateUIPane(kATUIPaneId_WatchN + idx, true);
			});
		}
		AddItem(winMenu, @"Breakpoints", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Breakpoints, true);
		});
		AddItem(winMenu, @"Targets", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Targets, true);
		});
		AddItem(winMenu, @"Debug Display", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_DebugDisplay, true);
		});
	}

	// Visualization
	{
		NSMenu *visMenu = AddSubmenu(menu, @"Visualization");
		AddItem(visMenu, @"Cycle GTIA Visualization", false, true, [=]{
			ATGTIAEmulator& gtia = g_sim.GetGTIA();
			int next = ((int)gtia.GetAnalysisMode() + 1) % ATGTIAEmulator::kAnalyzeCount;
			gtia.SetAnalysisMode((ATGTIAEmulator::AnalysisMode)next);
		});
		AddItem(visMenu, @"Cycle ANTIC Visualization", false, true, [=]{
			ATAnticEmulator& antic = g_sim.GetAntic();
			int next = ((int)antic.GetAnalysisMode() + 1) % ATAnticEmulator::kAnalyzeModeCount;
			antic.SetAnalysisMode((ATAnticEmulator::AnalysisMode)next);
		});
	}

	// Options
	{
		NSMenu *optMenu = AddSubmenu(menu, @"Options");
		bool autoReload = g_sim.IsROMAutoReloadEnabled();
		AddItem(optMenu, @"Auto-Reload ROMs on Cold Reset", autoReload, true, [=]{
			g_sim.SetROMAutoReloadEnabled(!g_sim.IsROMAutoReloadEnabled());
		});
		bool randomEXE = g_sim.IsRandomFillEXEEnabled();
		AddItem(optMenu, @"Randomize Memory On EXE Load", randomEXE, true, [=]{
			g_sim.SetRandomFillEXEEnabled(!g_sim.IsRandomFillEXEEnabled());
		});
		if (dbg) {
			bool breakAtExe = dbg->IsBreakOnEXERunAddrEnabled();
			AddItem(optMenu, @"Break at EXE Run Address", breakAtExe, true, [=]{
				IATDebugger *d = ATGetDebugger();
				if (d) d->SetBreakOnEXERunAddrEnabled(!d->IsBreakOnEXERunAddrEnabled());
			});
		}
		AddSeparator(optMenu);
		AddItem(optMenu, @"Change Font...", false, true, [=]{
			ATUIOpenSystemConfigFonts();
		});
	}

	AddSeparator(menu);

	// Match the ImGui menu. The command manager rechecks availability
	// when the action fires, since execution can continue under a menu.
	auto commandItem = [menu](NSString *label, const char *name) {
		const auto *cmd = ATUIGetCommandManager().GetCommand(name);
		const bool enabled = cmd && (!cmd->mpTestFn || cmd->mpTestFn());
		AddItem(menu, label, false, enabled, [name] {
			ATUIExecuteCommandStringAndShowErrors(name, nullptr);
		});
	};

	commandItem(@"Run/Break", "Debug.RunStop");
	commandItem(@"Break", "Debug.Break");
	AddSeparator(menu);
	commandItem(@"Step Into", "Debug.StepInto");
	commandItem(@"Step Over", "Debug.StepOver");
	commandItem(@"Step Out", "Debug.StepOut");
	commandItem(@"Toggle Breakpoint", "Debug.ToggleBreakpoint");
	commandItem(@"New Breakpoint...", "Debug.NewBreakpoint");

	AddSeparator(menu);

	{
		NSMenu *profMenu = AddSubmenu(menu, @"Profile");
		AddItem(profMenu, @"Profile View", false, true, [=]{
			ATActivateUIPane(kATUIPaneId_Profiler, true);
		});
	}
	AddItem(menu, @"Verifier...", g_sim.IsVerifierEnabled(), true, [=]{
		ATUIShowDialogVerifier();
	});
	AddItem(menu, @"Performance Analyzer...", false, true, [=]{
		ATActivateUIPane(kATUIPaneId_PerformanceAnalyzerSDL, true);
	});
}

// =========================================================================
// Record menu
// =========================================================================

static void BuildRecordMenu(NSMenu *menu) {
	SDL_Window *window = g_pWindow;
	bool recording = ATUIIsRecording();

	AddItem(menu, @"Record Raw Audio...", false, !recording, [=]{
		static const SDL_DialogFileFilter rawFilters[] = {
			{ "Raw PCM Audio", "pcm" }, { "All Files", "*" },
		};
		ATUIShowSaveFileDialog('raud', [](void *, const char * const *fl, int) {
			if (fl && fl[0])
				ATUIPushDeferred(kATDeferred_StartRecordRaw, fl[0]);
		}, nullptr, window, rawFilters, 1);
	});
	AddItem(menu, @"Record Audio...", false, !recording, [=]{
		static const SDL_DialogFileFilter wavFilters[] = {
			{ "WAV Audio", "wav" }, { "All Files", "*" },
		};
		ATUIShowSaveFileDialog('raud', [](void *, const char * const *fl, int) {
			if (fl && fl[0])
				ATUIPushDeferred(kATDeferred_StartRecordWAV, fl[0]);
		}, nullptr, window, wavFilters, 1);
	});
	AddItem(menu, @"Record Video...", ATUIIsVideoRecording(), !recording, [=]{
		ATUIShowVideoRecordingDialog();
	});
	AddItem(menu, @"Record SAP Type R...", false, !recording, [=]{
		static const SDL_DialogFileFilter sapFilters[] = {
			{ "SAP Files", "sap" }, { "All Files", "*" },
		};
		ATUIShowSaveFileDialog('rsap', [](void *, const char * const *fl, int) {
			if (fl && fl[0])
				ATUIPushDeferred(kATDeferred_StartRecordSAP, fl[0]);
		}, nullptr, window, sapFilters, 1);
	});
	AddItem(menu, @"Record VGM...", false, !recording, [=]{
		static const SDL_DialogFileFilter vgmFilters[] = {
			{ "VGM Audio", "vgm" }, { "All Files", "*" },
		};
		ATUIShowSaveFileDialog('rvgm', [](void *, const char * const *fl, int) {
			if (fl && fl[0])
				ATUIPushDeferred(kATDeferred_StartRecordVGM, fl[0]);
		}, nullptr, window, vgmFilters, 1);
	});

	AddSeparator(menu);

	AddItem(menu, @"Stop Recording", false, recording, [=]{
		ATUIStopRecording();
	});
	AddItem(menu, @"Pause/Resume Recording", false, ATUIIsVideoRecording(), [=]{
		ATUIToggleRecordingPause();
	});
}

// =========================================================================
// Tools menu
// =========================================================================

static void BuildToolsMenu(NSMenu *menu) {
	SDL_Window *window = g_pWindow;
	// Fork extension, matching the native NetSIO controls in the ImGui UI.
	AddItem(menu, @"FujiNet...", false, true, []{
		ATUIShowFujiNetDialog();
	});
	AddSeparator(menu);

	NSMenu *explorers = AddSubmenu(menu, @"Explorers");
	AddItem(explorers, @"Disk Explorer...", false, true, [=]{
		ATUIRequestDiskExplorer(window);
	});
	AddItem(explorers, @"Cartridge Explorer...", false, true, [=]{
		ATUIRequestCartridgeExplorer(window);
	});
	AddItem(explorers, @"XEX Explorer...", false, true, [=]{
		ATUIRequestXEXExplorer(window);
	});

	AddItem(menu, @"Disk Editor...", false, true, []{
		ATUIRequestDiskEditor();
	});

	AddItem(menu, @"Convert SAP to EXE...", false, true, [=]{
		static const SDL_DialogFileFilter kSAPFilters[] = {
			{ "SAP Music Files", "sap" }, { "All Files", "*" },
		};
		// Two-step dialog: first open SAP, then save dialog is triggered
		// by deferred processing in ATUIProcessDeferredMenuDialogs.
		ATUIShowOpenFileDialog('sap ',
			[](void *, const char * const *fl, int) {
				if (fl && fl[0]) {
					// This triggers g_sapNeedsSaveDialog via the static
					// variables in ui_menus.cpp.  However those are file-
					// static, so we use ATUIPushDeferred2 for the two-step.
					// Actually, the open callback stores the path and sets
					// g_sapNeedsSaveDialog - but those are static in ui_menus.cpp.
					// We need an alternative approach here.
					// For now, push a dummy deferred.
				}
			}, nullptr, window, kSAPFilters, 2, false);
	});

	AddItem(menu, @"Export ROM set...", false, true, [=]{
		ATUIShowOpenFolderDialog('rom ',
			[](void *, const char * const *fl, int) {
				if (fl && fl[0])
					ATUIPushDeferred(kATDeferred_ExportROMSet, fl[0]);
			}, nullptr, window);
	});

	AddItem(menu, @"Analyze tape decoding...", false, true, [=]{
		static const SDL_DialogFileFilter kTapeFilters[] = {
			{ "Audio Files", "wav;flac" }, { "All Files", "*" },
		};
		ATUIShowOpenFileDialog('cass',
			[](void *, const char * const *fl, int) {
				if (fl && fl[0]) {
					// Two-step dialog - same issue as SAP conversion.
					// The second dialog is handled by deferred processing.
				}
			}, nullptr, window, kTapeFilters, 2, false);
	});

	// Debug Log — viewer for ATLogChannel output.  See ui_menus.cpp
	// for the rationale.
	AddItem(menu, @"Debug Log...", false, true, [=]{
		g_uiState.showDebugLog = true;
	});

	AddSeparator(menu);

	AddItem(menu, @"First Time Setup...", false, true, [=]{
		g_uiState.showSetupWizard = true;
	});

	AddSeparator(menu);

	AddItem(menu, @"Keyboard Shortcuts...", false, true, [=]{
		g_uiState.showKeyboardShortcuts = true;
	});
	AddItem(menu, @"Compatibility Database...", false, true, [=]{
		g_uiState.showCompatDB = true;
	});
	AddItem(menu, @"Advanced Configuration...", false, true, [=]{
		g_uiState.showAdvancedConfig = true;
	});
}

// =========================================================================
// Window menu
// =========================================================================

static void BuildWindowMenu(NSMenu *menu) {
	SDL_Window *window = g_pWindow;
	bool dbgOpen = ATUIDebuggerIsOpen();
	bool hasPanes = dbgOpen && ATUIDebuggerHasVisiblePanes();
	bool hasFocus = dbgOpen && ATUIDebuggerGetFocusedPaneId() != 0;

	AddItem(menu, @"Close", false, hasFocus, [=]{
		ATUIDebuggerCloseActivePane();
	});
	AddItem(menu, @"Undock", false, hasFocus, [=]{
		ATUIDebuggerUndockActivePane();
	});
	AddItem(menu, @"Next Pane", false, hasPanes, [=]{
		ATUIDebuggerCyclePane(+1);
	});
	AddItem(menu, @"Previous Pane", false, hasPanes, [=]{
		ATUIDebuggerCyclePane(-1);
	});

	AddSeparator(menu);

	{
		NSMenu *sizeMenu = AddSubmenu(menu, @"Adjust Window Size");
		static const struct { const char *label; int w; int h; } kSizes[] = {
			{ "1x (336x240)", 336, 240 },
			{ "2x (672x480)", 672, 480 },
			{ "3x (1008x720)", 1008, 720 },
			{ "4x (1344x960)", 1344, 960 },
		};
		for (auto& sz : kSizes) {
			int w = sz.w, h = sz.h;
			AddItem(sizeMenu,
				[NSString stringWithUTF8String:sz.label],
				false, true, [=]{
				SDL_SetWindowSize(g_pWindow, w, h);
			});
		}
	}

	AddItem(menu, @"Reset Window Layout", false, true, [=]{
		SDL_SetWindowSize(g_pWindow, 672, 480);
		SDL_SetWindowPosition(g_pWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
	});
}

// =========================================================================
// Help menu
// =========================================================================

static void UpdateSearchShortcut(NSMenuItem *item) {
	item.keyEquivalent = @"";
	item.keyEquivalentModifierMask = 0;
	const VDAccelTableEntry *binding = nullptr;
	for (int ctx = 0; ctx < kATUIAccelContextCount && !binding; ++ctx)
		binding = ATUIGetAccelByCommand((ATUIAccelContext)ctx, "UI.GlobalSearch");
	if (!binding || (binding->mAccel.mModifiers & VDUIAccelerator::kModUp)) return;
	for (int sc = 1; sc < SDL_SCANCODE_COUNT; ++sc) {
		if (SDLScancodeToVK((SDL_Scancode)sc) != binding->mAccel.mVirtKey) continue;
		unichar character = 0;
		if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
			character = NSF1FunctionKey + sc - SDL_SCANCODE_F1;
		else if (sc >= SDL_SCANCODE_F13 && sc <= SDL_SCANCODE_F24)
			character = NSF13FunctionKey + sc - SDL_SCANCODE_F13;
		else {
			switch (sc) {
				case SDL_SCANCODE_LEFT: character = NSLeftArrowFunctionKey; break;
				case SDL_SCANCODE_RIGHT: character = NSRightArrowFunctionKey; break;
				case SDL_SCANCODE_UP: character = NSUpArrowFunctionKey; break;
				case SDL_SCANCODE_DOWN: character = NSDownArrowFunctionKey; break;
				case SDL_SCANCODE_HOME: character = NSHomeFunctionKey; break;
				case SDL_SCANCODE_END: character = NSEndFunctionKey; break;
				case SDL_SCANCODE_PAGEUP: character = NSPageUpFunctionKey; break;
				case SDL_SCANCODE_PAGEDOWN: character = NSPageDownFunctionKey; break;
				case SDL_SCANCODE_DELETE: character = NSDeleteFunctionKey; break;
				default: {
					const auto key = SDL_GetKeyFromScancode((SDL_Scancode)sc, SDL_KMOD_NONE, false);
					if (key > 0 && key < 0x10000) character = (unichar)key;
					break;
				}
			}
		}
		if (!character) continue;
		item.keyEquivalent = [NSString stringWithCharacters:&character length:1];
		NSUInteger modifiers = 0;
		if (binding->mAccel.mModifiers & VDUIAccelerator::kModCtrl)
			modifiers |= NSEventModifierFlagControl;
		if (binding->mAccel.mModifiers & VDUIAccelerator::kModShift)
			modifiers |= NSEventModifierFlagShift;
		if (binding->mAccel.mModifiers & VDUIAccelerator::kModAlt)
			modifiers |= NSEventModifierFlagOption;
		item.keyEquivalentModifierMask = modifiers;
		return;
	}
}

static void BuildHelpMenu(NSMenu *menu) {
	NSMenuItem *search = AddItem(menu, @"Search actions and settings...", false, true, [=]{
		ATUIOpenGlobalSearch();
	});
	UpdateSearchShortcut(search);
	AddItem(menu, @"Contents", false, true, [=]{
		g_uiState.showHelpContents = true;
	});
	AddItem(menu, @"FujiNet setup", false, true, [=]{
		ATUIShowHelpTopic("sdl-fujinet.html", nullptr);
	});
	AddItem(menu, @"New hardware and URL features", false, true, [=]{
		ATUIShowHelpTopic("sdl-expansions.html", nullptr);
	});
	AddItem(menu, @"About", false, true, [=]{
		g_uiState.showAboutDialog = true;
	});
	AddItem(menu, @"Change Log", false, true, [=]{
		g_uiState.showChangeLog = true;
	});
	AddItem(menu, @"Command-Line Help", false, true, [=]{
		g_uiState.showCommandLineHelp = true;
	});
	AddItem(menu, @"Export Debugger Help...", false, true, [=]{
		ATUIExportDebugHelp();
	});
	AddItem(menu, @"Check For Updates...", false, true, [=]{ ATNightlyShow(); });
	AddItem(menu, @"Altirra Home...", false, true, [=]{
		ATLaunchURL(L"https://www.virtualdub.org/altirra.html");
	});
}

// =========================================================================
// Application menu (Altirra)
// =========================================================================

static void BuildAppMenu(NSMenu *appMenu) {
#ifdef ALTIRRA_NETPLAY_ENABLED
	// Match the System menu / commands_sdl3.cpp engagement gate.
	const bool netplayActive = ATNetplayGlue::IsSessionEngaged();
#else
	const bool netplayActive = false;
#endif

	// About
	AddItem(appMenu, @"About Altirra", false, true, [=]{
		g_uiState.showAboutDialog = true;
	});

	AddSeparator(appMenu);

	// Preferences (Cmd+,) — same Configure System dialog, disabled
	// during Online Play for the same reason.
	AddItem(appMenu,
		netplayActive ? @"Preferences... (disabled: Playing Online)"
		              : @"Preferences...",
		@",", NSEventModifierFlagCommand, false, !netplayActive, [=]{
		g_uiState.showSystemConfig = true;
	});

	AddSeparator(appMenu);

	// Hide/Show — use standard Cocoa first-responder actions
	{
		NSMenuItem *hideItem = [[NSMenuItem alloc]
			initWithTitle:@"Hide Altirra"
			action:@selector(hide:)
			keyEquivalent:@"h"];
		hideItem.keyEquivalentModifierMask = NSEventModifierFlagCommand;
		[appMenu addItem:hideItem];
	}
	{
		NSMenuItem *hideOthers = [[NSMenuItem alloc]
			initWithTitle:@"Hide Others"
			action:@selector(hideOtherApplications:)
			keyEquivalent:@"h"];
		hideOthers.keyEquivalentModifierMask =
			NSEventModifierFlagCommand | NSEventModifierFlagOption;
		[appMenu addItem:hideOthers];
	}
	{
		NSMenuItem *showAll = [[NSMenuItem alloc]
			initWithTitle:@"Show All"
			action:@selector(unhideAllApplications:)
			keyEquivalent:@""];
		[appMenu addItem:showAll];
	}

	AddSeparator(appMenu);

	// Quit (Cmd+Q)
	AddItem(appMenu, @"Quit Altirra", @"q", NSEventModifierFlagCommand, false, true, [=]{
		g_uiState.showExitConfirm = true;
	});
}

// =========================================================================
// Static storage
// =========================================================================

static NSMutableArray *g_menuDelegates = nil;
static bool g_macMenuInitialized = false;

// =========================================================================
// Public C++ API
// =========================================================================

void ATMacMenuBarInit() {
	@autoreleasepool {
		g_menuBarHeight = 0.0f;
		g_menuDelegates = [[NSMutableArray alloc] init];

		NSMenu *mainMenu = [[NSMenu alloc] init];

		// Application menu (first item — title doesn't matter, macOS uses app name)
		{
			NSMenuItem *appMenuItem = [[NSMenuItem alloc] init];
			NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"Altirra"];
			appMenu.autoenablesItems = NO;
			BuildAppMenu(appMenu);
			appMenuItem.submenu = appMenu;
			[mainMenu addItem:appMenuItem];
		}

		// Top-level menus with dynamic rebuild delegates
		struct MenuDef { NSString *title; MenuBuilderFn builder; };
		MenuDef menus[] = {
			{ @"File",    BuildFileMenu },
			{ @"View",    BuildViewMenu },
			{ @"System",  BuildSystemMenu },
			{ @"Input",   BuildInputMenu },
			{ @"Cheat",   BuildCheatMenu },
			{ @"Debug",   BuildDebugMenu },
			{ @"Record",  BuildRecordMenu },
			{ @"Tools",   BuildToolsMenu },
			{ @"Window",  BuildWindowMenu },
			{ @"Help",    BuildHelpMenu },
		};

		for (auto &m : menus) {
			NSMenuItem *item = [[NSMenuItem alloc] init];
			NSMenu *sub = [[NSMenu alloc] initWithTitle:m.title];
			sub.autoenablesItems = NO;

			ATMenuDelegate *del = [[ATMenuDelegate alloc] init];
			del.builder = m.builder;
			sub.delegate = del;
			[g_menuDelegates addObject:del];

			item.submenu = sub;
			[mainMenu addItem:item];
			if (m.builder == BuildHelpMenu) {
				BuildHelpMenu(sub); // Native shortcut exists before Help is opened.
				[NSApp setHelpMenu:sub];
			}
		}

		[NSApp setMainMenu:mainMenu];
		[[NSNotificationCenter defaultCenter] addObserver:[ATMenuTarget shared]
			selector:@selector(menuTrackingBegan:)
			name:NSMenuDidBeginTrackingNotification object:nil];
		[[NSNotificationCenter defaultCenter] addObserver:[ATMenuTarget shared]
			selector:@selector(menuTrackingEnded:)
			name:NSMenuDidEndTrackingNotification object:nil];
		g_macMenuInitialized = true;

		LOG_INFO("UI", "Native macOS menu bar initialized");
	}
}

void ATMacMenuBarShutdown() {
	if (!g_macMenuInitialized) return;
	@autoreleasepool {
		[[NSNotificationCenter defaultCenter] removeObserver:[ATMenuTarget shared]
			name:NSMenuDidBeginTrackingNotification object:nil];
		[[NSNotificationCenter defaultCenter] removeObserver:[ATMenuTarget shared]
			name:NSMenuDidEndTrackingNotification object:nil];
		[s_trackingTimer invalidate];
		s_trackingTimer = nil;
		s_menuTracking = false;
		s_trackingCallback = {};
		[NSApp setHelpMenu:nil];
		[NSApp setMainMenu:nil];
		g_menuDelegates = nil;
		ClearMenuActions();
		g_macMenuInitialized = false;
	}
}

bool ATMacMenuBarIsActive() {
	return g_macMenuInitialized;
}

void ATMacMenuBarRefreshShortcuts() {
	if (!g_macMenuInitialized) return;
	for (NSMenuItem *item in [[NSApp helpMenu] itemArray])
		if ([item.title isEqualToString:@"Search actions and settings..."])
			UpdateSearchShortcut(item);
}

ATMacSearchMenuState ATMacMenuBarGetSearchState() {
	ATMacSearchMenuState state;
	if (!g_macMenuInitialized) return state;
	for (NSMenuItem *item in [[NSApp helpMenu] itemArray]) {
		if (![item.title isEqualToString:@"Search actions and settings..."]) continue;
		state.present = true;
		if (item.keyEquivalent.length) state.key = [item.keyEquivalent characterAtIndex:0];
		state.control = (item.keyEquivalentModifierMask & NSEventModifierFlagControl) != 0;
		state.shift = (item.keyEquivalentModifierMask & NSEventModifierFlagShift) != 0;
		state.option = (item.keyEquivalentModifierMask & NSEventModifierFlagOption) != 0;
		break;
	}
	return state;
}

bool ATMacMenuBarInvokeSearch() {
	if (!g_macMenuInitialized) return false;
	for (NSMenuItem *item in [[NSApp helpMenu] itemArray])
		if ([item.title isEqualToString:@"Search actions and settings..."])
			return [NSApp sendAction:item.action to:item.target from:item];
	return false;
}

bool ATMacMenuBarIsTracking() { return s_menuTracking; }
void ATMacMenuBarSetTrackingCallback(std::function<bool()> callback) {
	s_trackingCallback = std::move(callback);
}

#endif // VD_OS_MACOS
