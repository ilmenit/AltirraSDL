#include <stdafx.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/filesys.h>
#include <vd2/system/file.h>
#include <vd2/vdjson/jsonreader.h>
#include <vd2/vdjson/jsonvalue.h>
#include <at/attest/test.h>
#include <at/atcore/vfs.h>
#include <at/atcore/decmath.h>
#include <at/atio/image.h>
#include <at/atio/vdiskimage.h>
#include <at/atio/diskimage.h>
#include <at/atio/cartridgeimage.h>
#include <at/atio/diskfs.h>
#include "directorywatcher.h"
#include "diskvirtimage.h"
#include "uidiskeditoractions.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include <memory>
#include <chrono>

struct Test { ATTestFn fn; const char *name; };
static std::vector<Test>& Tests() { static std::vector<Test> tests; return tests; }
void ATTestAddTest(ATTestFn fn, const char *name, bool) { Tests().push_back({fn, name}); }
bool ATTestShouldBreak() { return false; }
static void Check(bool value, const char *message) {
	if (!value) { fprintf(stderr, "%s\n", message); std::exit(1); }
}

// Settings migration is outside this fixture. Unexpected calls fail.
VDStringW ATSettingsGetDefaultPortablePath() { Check(false, "Unexpected settings migration"); return {}; }
bool ATSettingsIsMigrationScheduled() { Check(false, "Unexpected migration check"); return false; }
bool ATSettingsIsInPortableMode() { Check(false, "Unexpected portable mode check"); return false; }

static void CheckJSON(const void *data, size_t size, const wchar_t *expected) {
	VDJSONReader reader;
	VDJSONDocument doc;
	Check(reader.Parse(data, size, doc), "Unicode JSON parse failed");
	Check(!wcscmp(doc.Root()[L"path"].AsString(), expected), "Unicode JSON changed path");
}

static void CheckHybridImageName() {
	// Archive and imported streams have a logical filename distinct from their
	// physical path. Any leading "CART" bytes in a raw Hybrid image are data.
	std::vector<uint8> payload(512 * 1024, 0xA5);
	memcpy(payload.data(), "CART", 4);
	VDMemoryStream stream(payload.data(), (uint32)payload.size());
	ATCartLoadContext cartContext {};
	cartContext.mbReturnOnUnknownMapper = true;
	ATImageLoadContext context {};
	context.mpCartLoadContext = &cartContext;
	vdrefptr<IATImage> image;
	const wchar_t* origin = L"archive.gz";
	Check(ATImageLoadAuto(origin, L"game.hyb", stream, &context, nullptr, nullptr, ~image),
		"Hybrid mapper was not inferred from the logical filename");
	Check(image->GetImageType() == kATImageType_Cartridge, "Hybrid loaded as the wrong image type");
	auto* cart = static_cast<IATCartridgeImage*>(image.get());
	Check(cart->GetMode() == kATCartridgeMode_5200_UltSD_Hybrid_512K,
		"Logical Hybrid filename selected the wrong mapper");
	Check(cart->GetPath() && !wcscmp(cart->GetPath(), origin), "Hybrid load lost the physical path");
	Check(cart->GetImageSize() == payload.size()
		&& !memcmp(cart->GetBuffer(), payload.data(), payload.size()), "Hybrid payload changed");
}

int main() {
	try {
		CheckHybridImageName();
		for (const auto& test : Tests()) {
			Check(test.fn() == 0, test.name);
			printf("Passed %s\n", test.name);
		}
		const std::string longKey(9000, 'k');
		const std::string longObject = "{\"" + longKey + "\":123}";
		VDJSONReader longReader;
		VDJSONDocument longDoc;
		Check(longReader.Parse(longObject.data(), longObject.size(), longDoc), "Long member name parse");
		Check(longDoc.Root()[longKey.c_str()].AsInt64() == 123, "Long member name lookup");
		const char *raw = "{\"path\":\"\xc3\xa7\xe4\xb8\xad\xf0\x9f\x98\x80\"}";
		const wchar_t *expected = L"\u00e7\u4e2d\U0001f600";
		CheckJSON(raw, strlen(raw), expected);
		const char16_t utf16[] = u"{\"path\":\"\u00e7\u4e2d\U0001f600\"}";
		CheckJSON(utf16, sizeof(utf16) - sizeof(utf16[0]), expected);
		const char32_t utf32[] = U"{\"path\":\"\u00e7\u4e2d\U0001f600\"}";
		CheckJSON(utf32, sizeof(utf32) - sizeof(utf32[0]), expected);
		// Put a non-BMP scalar across the reader's 256-character refill boundary.
		for (size_t pad = 240; pad < 270; ++pad) {
			std::string json = "{\"path\":\"" + std::string(pad, 'a') + "\xf0\x9f\x98\x80\"}";
			std::wstring text(pad, L'a'); text += L"\U0001f600";
			CheckJSON(json.data(), json.size(), text.c_str());
			const std::u16string text16 = u"{\"path\":\"" + std::u16string(pad, u'a') + u"\U0001f600\"}";
			CheckJSON(text16.data(), text16.size() * sizeof(char16_t), text.c_str());
			const std::u32string text32 = U"{\"path\":\"" + std::u32string(pad, U'a') + U"\U0001f600\"}";
			CheckJSON(text32.data(), text32.size() * sizeof(char32_t), text.c_str());
		}
		// Windows paths on Windows, absolute POSIX roots elsewhere.
#ifdef _WIN32
		const wchar_t *url = L"file:///C:/folder/image.atr";
		Check(ATParseVFSPath(url).mBasePath == L"C:\\folder\\image.atr", "Windows file URL path");
#else
		Check(ATParseVFSPath(L"file:///tmp/image.atr").mBasePath == L"/tmp/image.atr", "POSIX file URL lost root");
		Check(VDFileGetCanonicalPath(L"../folder/../image.atr") == L"../image.atr", "Relative parent path lost");
#endif
		Check(!ATParseVFSPath(L"file://").IsValid(), "Empty file URL accepted");
		Check(!ATParseVFSPath(L"atvdisk://folder?broken").IsValid(), "Malformed query accepted");
		const auto temp = std::filesystem::temp_directory_path() / ("altirra-test22-vdisk-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(temp);
		struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{temp};
		const auto mountDir = temp / std::filesystem::path(u8"\u00e7 \u4e2d\U0001f600");
		std::filesystem::create_directories(mountDir);
		std::string content(4097, 'x');
		for (size_t i = 0; i < content.size(); ++i) content[i] = (char)(i % 251);
		std::ofstream(mountDir / "HELLO.TXT", std::ios::binary).write(content.data(), content.size());
		const auto path8 = mountDir.u8string();
		const auto path = VDTextU8ToW((const char *)path8.c_str(), -1);
		Check(VDDoesDirectoryExist(path.c_str()), "Portable directory lookup failed");
		for (const auto fs : {ATVirtualDiskFileSystem::DOS, ATVirtualDiskFileSystem::SDFS}) {
			for (uint32 size : {128u, 256u}) {
				const auto mount = ATMakeVirtualDiskImagePath(VDStringSpanW(path),
					fs == ATVirtualDiskFileSystem::SDFS ? 0 : 720, size, fs);
				const auto parsed = ATParseVFSPath(mount.c_str());
				auto image = ATTryLoadVirtualDiskImageFromWildFilePath(parsed);
				if (!image) image = ATLoadVirtualDiskImage(parsed);
				Check(image->GetFileSystem() == fs, "Mount lost filesystem");
				Check((image->GetSectorSize() > 128 ? 256 : 128) == size, "Mount lost sector size");
				ATImageLoadContext ctx;
				ctx.mLoadType = kATImageType_Disk;
				vdrefptr<IATImage> loaded;
				bool update = true;
				Check(ATImageLoadAuto(mount.c_str(), nullptr, parsed, &ctx, nullptr,
					nullptr, &update, ~loaded), "Disk-specific virtual mount failed");
				Check(loaded->GetImageType() == kATImageType_VDisk && !update, "Virtual mount write mode");
			}
		}
		const auto specialPath = VDMakePath(VDStringSpanW(path),
			VDStringSpanW(L"\u00e7 \u4e2d\U0001f600+%?!"));
		const auto mount = ATMakeVirtualDiskImagePath(VDStringSpanW(specialPath), 1040, 128, ATVirtualDiskFileSystem::DOS);
		const auto parsed = ATParseVFSPath(mount.c_str());
		// URL paths use forward slashes; compare filesystem paths in OS form.
		Check(VDFileGetCanonicalPath(parsed.mBasePath.c_str()) == specialPath &&
			!wcscmp(parsed.FindParam(L"sectors"), L"1040"), "Virtual URL escaping");
		// Windows roots require a drive; POSIX roots use the leading slash.
#ifdef _WIN32
		for (const wchar_t *root : {L"C:/*", L"C:/**"}) {
#else
		for (const wchar_t *root : {L"/*", L"/**"}) {
#endif
			auto image = ATTryLoadVirtualDiskImageFromWildFilePath(ATParseVFSPath(root));
			Check(image && !VDFileIsRelativePath(image->GetBasePath()), "Legacy mount lost root");
		}
		for (uint32 size : {128u, 256u}) {
			for (uint32 sectors : {720u, 1040u, 1440u, 65520u}) {
				const uint32 spt = sectors == 1040 ? 26 : 18;
				vdrefptr<IATDiskImage> image;
				ATMountDiskImageVirtualFolder(path.c_str(), sectors / spt, spt, size, ~image);
				Check(image->GetVirtualSectorCount() == sectors, "Virtual disk sector count");
				Check(image->GetSectorSize(0) == 128 && image->GetSectorSize(3) == size, "Virtual boot/data sector sizes");
				std::vector<uint8> data(size);
				Check(image->ReadVirtualSector(360, data.data(), size) == size, "Virtual directory read");
				Check(!memcmp(data.data() + 5, "HELLO   TXT", 11), "Virtual directory content");
				std::unique_ptr<IATDiskFS> fs(ATDiskMountImageDOS2(image, true));
				const auto key = fs->LookupFile(ATDiskFSKey::None, "HELLO.TXT");
				Check(key != ATDiskFSKey::None, "Virtual file missing");
				vdfastvector<uint8> bytes;
				fs->ReadFile(key, bytes);
				Check(bytes.size() == content.size() && !memcmp(bytes.data(), content.data(), bytes.size()), "Virtual file sector chain");
			}
		}
		for (uint32 size : {128u, 256u}) {
			vdrefptr<IATDiskImage> image;
			ATMountDiskImageVirtualFolderSDFS(path.c_str(), size, 1, ~image);
			Check(image->GetSectorSize() == size, "SpartaDOS sector size");
			Check(image->GetSectorSize(0) == 128 && image->GetSectorSize(3) == size, "SpartaDOS boot/data sizes");
			std::unique_ptr<IATDiskFS> fs(ATDiskMountImageSDX2(image, true));
			const auto key = fs->LookupFile(ATDiskFSKey::None, "HELLO.TXT");
			Check(key != ATDiskFSKey::None, "SpartaDOS file missing");
			vdfastvector<uint8> bytes;
			fs->ReadFile(key, bytes);
			Check(bytes.size() == content.size() && !memcmp(bytes.data(), content.data(), bytes.size()), "SpartaDOS file sector chain");
		}
		// The simulator passes a string's buffer as imagePath and the same
		// string as imagePathOut. Reporting the basename before loading used
		// to corrupt this input and silently disable disk write-back.
		for (const auto format : {kATDiskImageFormat_ATR, kATDiskImageFormat_XFD}) {
			const auto diskPath = VDMakePath(VDStringSpanW(path),
				VDStringSpanW(format == kATDiskImageFormat_ATR ? L"disk.atr" : L"disk.xfd"));
			vdrefptr<IATDiskImage> created;
			ATCreateDiskImage(720, 3, 128, ~created);
			created->Save(diskPath.c_str(), format);
			created = nullptr;
			VDStringW imageName(diskPath);
			ATImageLoadContext ctx;
			ctx.mLoadType = kATImageType_Disk;
			vdrefptr<IATImage> loaded;
			bool update = false;
			Check(ATImageLoadAuto(diskPath.c_str(), imageName.c_str(),
				ATParseVFSPath(diskPath.c_str()), &ctx, &imageName,
				nullptr, &update, ~loaded), "Aliased disk image load failed");
			Check(loaded && loaded->GetImageType() == kATImageType_Disk,
				"Loaded image is not a disk");
			auto *disk = static_cast<IATDiskImage *>(loaded.get());
			Check(update && disk->IsUpdatable() && disk->GetImageFormat() == format,
				"Aliased image name disabled disk write-back");
			Check(imageName == VDFileSplitPath(diskPath.c_str()), "Disk basename not reported");
			uint8 written[128];
			memset(written, 0xA5, sizeof written);
			Check(disk->WriteVirtualSector(3, written, sizeof written), "Disk sector write failed");
			disk->Flush();
			loaded = nullptr;
			vdrefptr<IATDiskImage> reloaded;
			ATLoadDiskImage(diskPath.c_str(), ~reloaded);
			// A borrowed stream can use the same display name, but it does
			// not confer permission to overwrite the original file.
			VDFileStream input(diskPath.c_str());
			ATLoadDiskImage(diskPath.c_str(), diskPath.c_str(), false, input, ~created);
			Check(!created->IsUpdatable(), "Wrapped disk stream can overwrite its named file");

			uint8 actual[128] = {};
			Check(reloaded->ReadVirtualSector(3, actual, sizeof actual) == sizeof actual &&
				!memcmp(actual, written, sizeof actual), "Disk flush did not reach the image file");
		}
		const auto fp = [](double x) { return ATDecFloatOpt(ATDecFloat::FromDouble(x)); };
		Check(fp(0) * fp(1e90) == fp(0) && fp(-1e90) * fp(0) == fp(0),
			"Fast multiply assigned a nonzero exponent to zero");
		Check(fp(1e49) * fp(1e49) == ATDecFloatOpt() && fp(1e48) / fp(1e-50) == ATDecFloatOpt(),
			"Fast math accepted results at the overflow boundary");
		Check(fp(1e49) * fp(-1e48) == fp(-1e97) && fp(1e48) / fp(2e-50) == fp(5e97),
			"Fast math rejected a normalized result near overflow");
		Check(fp(1e-49) * fp(1e-49) == fp(1e-98) && fp(1e-98) / fp(1.01) == fp(0),
			"Fast math mishandled the normalization boundary near underflow");

		// Metadata-only edits must become dirty and survive a real ATX rewrite.
		const auto atxPath = VDMakePath(VDStringSpanW(path), VDStringSpanW(L"metadata.atx"));
		vdrefptr<IATDiskImage> atx;
		ATCreateDiskImage(720, 3, 128, ~atx);
		atx->Save(atxPath.c_str(), kATDiskImageFormat_ATX);
		auto *editable = vdpoly_cast<IATEditableDiskImage *>(atx.get());
		Check(editable != nullptr, "ATX did not expose the editable image interface");
		ATDiskVirtualSectorInfo virtualSector;
		atx->GetVirtualSectorInfo(3, virtualSector);
		ATDiskPhysicalSectorInfo physicalSector;
		atx->GetPhysicalSectorInfo(virtualSector.mFirstPhysSector, physicalSector);
		physicalSector.mRotPos = 0.25f;
		physicalSector.mFDCStatus = 0xF7;
		editable->UpdatePhysicalSector(virtualSector.mFirstPhysSector, physicalSector);
		Check(atx->IsDirty(), "Metadata-only disk edit was not marked dirty");
		atx->Flush();
		atx = nullptr;
		ATLoadDiskImage(atxPath.c_str(), ~atx);
		atx->GetVirtualSectorInfo(3, virtualSector);
		atx->GetPhysicalSectorInfo(virtualSector.mFirstPhysSector, physicalSector);
		Check(physicalSector.mFDCStatus == 0xF7 && std::abs(physicalSector.mRotPos - 0.25f) < 0.001f,
			"ATX metadata edit did not survive flush and reload");
		// A deleted phantom leaves a free physical slot. Its old error status
		// must not restrict the formats available for the remaining sectors.
		const auto cleanPath = VDMakePath(VDStringSpanW(path), VDStringSpanW(L"disk.atr"));
		ATLoadDiskImage(cleanPath.c_str(), ~atx);
		Check(atx->GetImageFileCRC().has_value() && atx->GetImageFileSHA256().has_value(),
			"Loaded disk was missing its source fingerprints");
		editable = vdpoly_cast<IATEditableDiskImage *>(atx.get());
		atx->GetVirtualSectorInfo(3, virtualSector);
		atx->GetPhysicalSectorInfo(virtualSector.mFirstPhysSector, physicalSector);
		physicalSector.mFDCStatus = 0xF7;
		editable->AddPhysicalSector(3, physicalSector, true, nullptr, 0);
		const bool invalidatedOnAdd = !atx->GetImageFileCRC() && !atx->GetImageFileSHA256();
		atx->Save(atxPath.c_str(), kATDiskImageFormat_ATX);
		atx = nullptr;
		ATLoadDiskImage(atxPath.c_str(), ~atx);
		Check(atx->GetImageFileCRC().has_value() && atx->GetImageFileSHA256().has_value(),
			"Loaded ATX was missing its source fingerprints");
		editable = vdpoly_cast<IATEditableDiskImage *>(atx.get());
		atx->GetVirtualSectorInfo(3, virtualSector);
		Check(virtualSector.mNumPhysSectors == 2, "Phantom sector did not survive ATX save");
		// The ATX writer orders sectors by angle. Equal-angle sectors can
		// reload in either order, so identify the damaged copy by status.
		uint32 damagedIndex = UINT32_MAX;
		bool foundCleanSector = false;
		for (const auto& physical : atx->GetPhysicalSectorsForVirtualSector(3)) {
			if (physical.mPhysInfo.mFDCStatus == 0xF7)
				damagedIndex = physical.mPhysIndex;
			if (physical.mPhysInfo.mFDCStatus == 0xFF)
				foundCleanSector = true;
		}
		Check(damagedIndex != UINT32_MAX && foundCleanSector, "ATX phantom or normal sector lost its FDC status");
		editable->RemovePhysicalSector(damagedIndex);
		const bool invalidatedOnRemove = !atx->GetImageFileCRC() && !atx->GetImageFileSHA256();
		const auto outputPath = VDMakePath(VDStringSpanW(path), VDStringSpanW(L"without-phantom.atr"));
		atx->Save(outputPath.c_str(), kATDiskImageFormat_ATR);
		Check(invalidatedOnAdd && invalidatedOnRemove, "Editing the sector layout retained stale source fingerprints");

		// Validate all sectors before applying a grouped rotation. A drive
		// update to a later sector must not leave the earlier edits applied.
		auto action = vdmakerefcounted<ATUIDiskEditorActionUpdatePSecInfos>();
		for (uint32 vsec : {3u, 4u}) {
			atx->GetVirtualSectorInfo(vsec, virtualSector);
			atx->GetPhysicalSectorInfo(virtualSector.mFirstPhysSector, physicalSector);
			auto next = physicalSector;
			next.mRotPos = 0.75f;
			action->mSectorEdits.push_back({vsec, virtualSector.mFirstPhysSector, next, physicalSector});
		}
		physicalSector.mFDCStatus = 0xF7;
		editable->UpdatePhysicalSector(virtualSector.mFirstPhysSector, physicalSector);
		vdrefptr<ATUIDiskEditorAction> actionRef = action;
		bool conflict = false;
		try {
			action->Execute(*editable, actionRef);
		} catch (const ATUIDiskEditorActionConflictException&) {
			conflict = true;
		}
		Check(conflict, "Disk editor overwrote intervening sector metadata");
		const auto& first = action->mSectorEdits.front();
		atx->GetPhysicalSectorInfo(first.mPhysIndex, physicalSector);
		Check(physicalSector.mRotPos == first.mExpectedInfo.mRotPos,
			"Conflicting grouped edit changed a sector before validating the full group");
		atx->ReadPhysicalSector(first.mPhysIndex, nullptr, 0);
		Check(atx->ReadVirtualSector(first.mVirtIndex, nullptr, 0) == 0,
			"Zero-length sector read reported data");

		puts("Passed test22 Unicode, URL, persistence and geometry regressions");
		return 0;
	} catch (const VDException& e) {
		fprintf(stderr, "%s\n", e.c_str()); return 1;
	}
}
