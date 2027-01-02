//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2008-2025 Avery Lee
//
//	This program is free software; you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation; either version 2 of the License, or
//	(at your option) any later version.
//
//	This program is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License along
//	with this program. If not, see <http://www.gnu.org/licenses/>.

#include <stdafx.h>
#include <vd2/system/binary.h>
#include <vd2/system/constexpr.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <vd2/system/math.h>
#include <vd2/system/strutil.h>
#include <vd2/system/vdstl.h>
#include <vd2/system/zip.h>
#include <at/atcore/checksum.h>
#include <at/atcore/configvar.h>
#include <at/atcore/logging.h>
#include <at/atcore/media.h>
#include <at/atcore/notifylist.h>
#include <at/atcore/vfs.h>
#include <at/atio/diskimage.h>
#include <at/atio/diskimageutil.h>
#include <at/atio/diskfs.h>

ATLogChannel g_ATLCDiskImage(false, false, "DISKIMAGE", "Disk image load details");

ATConfigVarBool g_ATCVImageDiskATXFullSectorsEnabled("image.disk.atx.full_sector_support", true);

namespace {
	// FM uses 4us bit cells, of which there are clock and data cells.
	// Each data bit is therefore 8us, and data byte 8*8 = 64us.
	static const int kBitsPerTrackFM = 26042;

	template<uint8... T_SectorNo>
	constexpr auto SectorOrderToSectorPosition() {
		const uint8 sectorNumbers[] {
			T_SectorNo...
		};

		const uint8 kInvalid = 255;

		VDCxArray<uint8, sizeof...(T_SectorNo)> sectorPositions {};

		// preinit to max so we know if there's been a mistake
		for(uint8& v : sectorPositions)
			v = kInvalid;

		// set sector positions for each sector number; note that sector numbers
		// are 1-based
		uint8 pos = 0;

		for(uint8 no : sectorNumbers) {
			if (sectorPositions[no-1] != kInvalid)
				throw;

			sectorPositions[no-1] = pos++;
		}

		return sectorPositions;
	}

	// Tables for encoding the angular position of each sector. Note that these are
	// indexed by virtual sector and not physical sector, so they are inverted from
	// the usual way that interleave patterns are written.


	// 1,8,15,4,11,18,7,14,3,10,17,6,13,2,9,16,5,12
	static const int kTrackInterleaveSD_12_1[18]={
		0, 13, 8, 3, 16, 11, 6, 1, 14, 9, 4, 17, 12, 7, 2, 15, 10, 5
	};

	// 1,3,5,7,9,11,13,15,17,2,4,6,8,10,12,14,16,18
	static const int kTrackInterleaveSD_9_1[18]={
		0, 9, 1, 10, 2, 11, 3, 12, 4, 13, 5, 14, 6, 15, 7, 16, 8, 17
	};

	// 17,15,13,11,9,7,5,3,1,18,16,14,12,10,8,6,4,2
	static const int kTrackInterleaveSD_9_1_REV[18]={
		8, 17, 7, 16, 6, 15, 5, 14, 4, 13, 3, 12, 2, 11, 1, 10, 9, 0
	};

	// 4,8,12,16,1,5,9,13,17,2,6,10,14,18,3,7,11,15
	static const int kTrackInterleaveSD_5_1[18]={
		4, 9, 14, 0, 5, 10, 15, 1, 6, 11, 16, 2, 7, 12, 17, 3, 8, 13
	};

	// 5,10,15,1,6,11,16,2,7,12,17,3,8,13,18,4,9,14 (Indus GT SuperSynchromesh)
	static constexpr auto kTrackInterleaveSD_4_1 = SectorOrderToSectorPosition<
		5,10,15,1,6,11,16,2,7,12,17,3,8,13,18,4,9,14
	>();

	static const int kTrackInterleaveSD_2_1[18]={
		0, 2, 4, 6, 8, 10, 12, 14, 16, 1, 3, 5, 7, 9, 11, 13, 15, 17
	};

	// 1,10,9,18,8,17,7,16,6,15,5,14,4,13,3,12,2,11 (815)
	static constexpr auto kTrackInterleaveDD_16_1 = SectorOrderToSectorPosition<
		1,10,9,18,8,17,7,16,6,15,5,14,4,13,3,12,2,11
	>();

	// 1,7,13,6,12,18,5,11,17,4,10,16,3,9,15,2,8,14
	static const int kTrackInterleaveDD_15_1[18]={
		0, 15, 12, 9, 6, 3, 1, 16, 13, 10, 7, 4, 2, 17, 14, 11, 8, 5
	};

	// 1,3,5,7,9,11,13,15,17,2,4,6,8,10,12,14,16,18
	static const int kTrackInterleaveDD_9_1[18]={
		0, 9, 1, 10, 2, 11, 3, 12, 4, 13, 5, 14, 6, 15, 7, 16, 8, 17
	};

	// 1,14,9,4,17,12,7,2,15,10,5,18,13,8,3,16,11,6
	static const int kTrackInterleaveDD_7_1[18]={
		0, 7, 14, 3, 10, 17, 6, 13, 2, 9, 16, 5, 12, 1, 8, 15, 4, 11
	};

	// 1,3,5,7,9,11,13,15,17,19,21,23,25,2,4,6,8,10,12,14,16,18,20,22,24,26
	static const int kTrackInterleaveED_13_1[26]={
		0, 13, 1, 14, 2, 15, 3, 16, 4, 17, 5, 18, 6, 19, 7, 20, 8, 21, 9, 22, 10, 23, 11, 24, 12, 25
	};

	// 9,18,7,16,25,5,14,23,3,12,21,1,10,19,8,17,26,6,15,24,4,13,22,2,11,20
	static const int kTrackInterleaveED_12_1[26]={
		11, 23, 8, 20, 5, 17, 2, 14, 0, 12, 24, 9, 21, 6, 18, 3, 15, 1, 13, 25, 10, 22, 7, 19, 4, 16
	};

	// 1,14,3,16,5,18,7,20,9,22,11,24,13,26,2,15,4,17,6,19,8,21,10,23,12,25
	static const int kTrackInterleaveSD26_14_1[26]={
		0, 14, 2, 16, 4, 18, 6, 20, 8, 22, 10, 24, 12, 1, 15, 3, 17, 5, 19, 7, 21, 9, 23, 11, 25, 13
	};

	// 1,18,9,26,17,8,25,16,7,24,15,6,23,14,5,22,13,4,21,12,3,20,11,2,19,10
	static const int kTrackInterleaveDD26_23_1[26]={
		0, 23, 20, 17, 14, 11, 8, 5, 2, 25, 22, 19, 16, 13, 10, 7, 4, 1, 24, 21, 18, 15, 12, 9, 6, 3
	};

	struct ATDCMPassHeader {
		uint8 mArchiveType;
		uint8 mPassInfo;
		uint8 mSectorLo;
		uint8 mSectorHi;
	};

	enum ATXDensity : uint8 {
		kATXDensity_SD,
		kATXDensity_ED,
		kATXDensity_DD
	};

	struct ATXHeader {
		uint8	mSignature[4];			// AT8X
		uint16	mVersionMajor;			// 1
		uint16	mVersionMinor;			// 1
		uint16	mCreator;
		uint16	mCreatorVersion;
		uint32	mFlags;
		uint16	mImageType;
		uint8	mDensity;
		uint8	mFill1a;
		uint32	mImageId;
		uint16	mImageVersion;
		uint16	mFill1b;
		uint32	mTrackDataOffset;
		uint32	mTotalSize;
		uint8	mFill2[12];
	};

	struct ATXTrackHeader {
		enum : uint32 {
			kFlag_MFM		= 0x00000002,		// track encoded as MFM
			kFlag_FullSects	= 0x00000004,		// full sectors encoded for >128 bytes
			kFlag_NoSkew	= 0x00000100,		// track-to-track relative skew not measured
		};

		uint32	mSize;
		uint16	mType;
		uint16	mReserved06;
		uint8	mTrackNum;
		uint8	mSide;
		uint16	mNumSectors;
		uint16	mRate;
		uint8	mDefSectSize;			// default sector size encoding (0-3 for 128-1024)
		uint8	mFill2;
		uint32	mFlags;
		uint32	mDataOffset;
		uint8	mFill4[8];
	};

	struct ATXSectorHeader {
		uint8	mIndex;
		uint8	mFDCStatus;		// not inverted
		uint16	mTimingOffset;
		uint32	mDataOffset;
	};

	struct ATXTrackChunkHeader {
		enum : uint8 {
			kTypeSectorData = 0x00,
			kTypeSectorList = 0x01,
			kTypeWeakBits = 0x10,
			kTypeExtSectorHeader = 0x11,
		};

		uint32	mSize;
		uint8	mType;
		uint8	mNum;
		uint16	mData;
	};

	static_assert(sizeof(ATXHeader) == 48, "ATXHeader size incorrect");
	static_assert(sizeof(ATXTrackHeader) == 32, "ATXTrackHeader size incorrect");
	static_assert(sizeof(ATXSectorHeader) == 8, "ATXSectorHeader size incorrect");
	static_assert(sizeof(ATXTrackChunkHeader) == 8, "ATXTrackChunkHeader size incorrect");
}

////////////////////////////////////////////////////////////////////////////////

ATDiskImagePSecIter::ATDiskImagePSecIter(const IATDiskImage& image, uint32 psec, uint32 count)
	: mpImage(&image)
	, mPhysIndex(psec)
	, mPhysCount(count)
{
}

void ATDiskImagePSecIter::operator++() {
	if (++mPhysOrder < mPhysCount)
		mPhysIndex = mpImage->GetNextPhysicalSector(mPhysIndex);
}

ATDiskImagePSecIterView ATDiskImagePSecIter::operator*() const {
	ATDiskImagePSecIterView view;

	view.mPhysIndex = mPhysIndex;
	view.mPhysOrder = mPhysOrder;

	mpImage->GetPhysicalSectorInfo(mPhysIndex, view.mPhysInfo);

	return view;
}

////////////////////////////////////////////////////////////////////////////////

ATDiskImagePSecRange::ATDiskImagePSecRange(const IATDiskImage& image, uint32 vsec)
	: mpImage(&image)
{
	ATDiskVirtualSectorInfo vsi;

	if (vsec >= image.GetVirtualSectorCount()) {
		mPhysStartIndex = 0;
		mPhysCount = 0;
	} else {
		image.GetVirtualSectorInfo(vsec, vsi);

		mPhysStartIndex = vsi.mFirstPhysSector;
		mPhysCount = vsi.mNumPhysSectors;
	}
}

////////////////////////////////////////////////////////////////////////////////

class ATDiskImage final : public vdrefcounted<IATEditableDiskImage> {
public:
	ATDiskImage();

	void Init(uint32 sectorCount, uint32 bootSectorCount, uint32 sectorSize);
	void Init(const ATDiskGeometryInfo& geometry);
	void Init(const ATDiskGeometryInfo& geometry, const uint32 *sectorCountOverride);
	void Load(const wchar_t *s);
	void Load(const wchar_t *origPath, const wchar_t *imagePath, bool hasWritableSourceType, IVDRandomAccessStream& stream);

	void *AsInterface(uint32 id) override;

	ATImageType GetImageType() const override { return kATImageType_Disk; }

	ATDiskTimingMode GetTimingMode() const override;

	bool IsDirty() const override;
	bool IsUpdatable() const override;
	bool IsDynamic() const override { return false; }
	ATDiskImageFormat GetImageFormat() const override { return mImageFormat; }

	std::optional<uint32> GetImageFileCRC() const override { return mImageFileCRC; }
	std::optional<ATChecksumSHA256> GetImageFileSHA256() const override { return mImageFileSHA256; }

	void Flush() override;

	void SetPath(const wchar_t *path, ATDiskImageFormat format) override;
	void Save(const wchar_t *path, ATDiskImageFormat format) override;

	ATDiskGeometryInfo GetGeometry() const override { return mGeometry; }
	uint32 GetSectorSize() const override { return mSectorSize; }
	uint32 GetSectorSize(uint32 virtIndex) const override { return virtIndex < mBootSectorCount ? 128 : mSectorSize; }
	uint32 GetBootSectorCount() const override { return mBootSectorCount; }

	uint32 GetPhysicalSectorCount() const override;
	bool IsValidPhysicalSector(uint32 index) const override;
	void GetPhysicalSectorInfo(uint32 index, ATDiskPhysicalSectorInfo& info) const override;
	uint32 GetNextPhysicalSector(uint32 physIndex) const override;

	void ReadPhysicalSector(uint32 index, void *data, uint32 len) override;
	void WritePhysicalSector(uint32 index, const void *data, uint32 len, uint8 fdcStatus = 0xFF) override;

	uint32 GetVirtualSectorCount() const override;
	void GetVirtualSectorInfo(uint32 index, ATDiskVirtualSectorInfo& info) const override;

	uint32 ReadVirtualSector(uint32 index, void *data, uint32 len) override;
	bool WriteVirtualSector(uint32 index, const void *data, uint32 len) override;

	uint32 AddPhysicalSector(uint32 virtIndex, const ATDiskPhysicalSectorInfo& info, bool allocImageSpace, const void *optData, size_t dataLen) override;
	void RemovePhysicalSector(uint32 physIndex) override;
	void RemoveAllPhysicalSectorsForVirtualSector(uint32 virtIndex) override;

	void UpdatePhysicalSector(uint32 physIndex, const ATDiskPhysicalSectorInfo& info) override;

	void Resize(uint32 sectors) override;
	void FormatTrack(uint32 vsIndexStart, uint32 vsCount, const ATDiskVirtualSectorInfo *vsecs, uint32 psCount, const ATDiskPhysicalSectorInfo *psecs, const uint8 *psecData) override;

	void AddDiskEditHandler(const DiskEditHandler *handler) override;
	void RemoveDiskEditHandler(const DiskEditHandler *handler) override;

	bool IsSafeToReinterleave() const override;
	void Reinterleave(ATDiskInterleave interleave) override;

private:
	struct VirtSectorInfo : public ATDiskVirtualSectorInfo {
	};

	struct PhysSectorInfo : public ATDiskPhysicalSectorInfo {
		uint32 mNextPhysIndex = UINT32_MAX;
		uint32 mPrevPhysIndex = UINT32_MAX;
		uint32 mVirtIndex = UINT32_MAX;
	};

	typedef vdvector<PhysSectorInfo> PhysSectors;
	typedef vdvector<VirtSectorInfo> VirtSectors;

	void LoadXFD(IVDRandomAccessStream& stream, sint64 fileSize);
	void LoadDCM(IVDRandomAccessStream& stream, uint32 len, const wchar_t *origPath, const uint8 *header);
	void LoadATX(IVDRandomAccessStream& stream, uint32 len, const uint8 *header);
	void LoadP2(const uint8 *header);
	void LoadP3(IVDRandomAccessStream& stream, uint32 len, const uint8 *header);
	void SetTimingModeP2P3(uint8 mode);
	void LoadATR(IVDRandomAccessStream& stream, uint32 len, const wchar_t *origPath, const uint8 *header);
	void LoadARC(IVDRandomAccessStream& stream, const wchar_t *origPath);
	void ComputeGeometry();

	void SaveATR(IVDRandomAccessStream& f, PhysSectors& phySecs);
	void SaveXFD(IVDRandomAccessStream& f, PhysSectors& phySecs);
	void SaveP2(IVDRandomAccessStream& f, PhysSectors& phySecs);
	void SaveP3(IVDRandomAccessStream& f, PhysSectors& phySecs);
	void SaveDCM(IVDRandomAccessStream& f, PhysSectors& phySecs);
	void SaveATX(IVDRandomAccessStream& f, PhysSectors& phySecs);

	void ClearSectorsAndFreeList();
	void NotifyDiskEdit(ATDiskEditEvent event, uint32 virtIndex, uint32 physIndex);

	uint32	mBootSectorCount = 0;
	uint32	mSectorSize = 0;

	ATDiskImageFormat mImageFormat = {};
	bool	mbDirty = false;
	bool	mbDiskFormatDirty = false;
	bool	mbHasDiskSource = false;
	ATDiskTimingMode	mTimingMode = {};
	ATDiskGeometryInfo	mGeometry = {};
	std::optional<uint32> mImageFileCRC {};
	std::optional<ATChecksumSHA256> mImageFileSHA256 {};

	VDStringW	mPath;

	PhysSectors mPhysSectors;
	VirtSectors mVirtSectors;
	vdfastvector<uint8>		mImage;
	vdfastvector<uint32> mFreePhysSectors;

	ATDiskImageFreeList mImageFreeList;
	ATNotifyList<const DiskEditHandler *> mDiskEditHandlers;
};

ATDiskImage::ATDiskImage() {
}

void ATDiskImage::Init(uint32 sectorCount, uint32 bootSectorCount, uint32 sectorSize) {
	// we need to recheck these here as some of the geometry fields are narrower
	if (sectorCount < 1
		|| sectorCount > 65535
		|| bootSectorCount > sectorCount
		|| sectorSize < 128
		|| sectorSize > 65535)
	{
		throw VDException("Invalid disk geometry.");
	}

	const ATDiskGeometryInfo& newGeometry = ATDiskCreateDefaultGeometry(
		sectorCount, sectorSize, bootSectorCount
	);

	return Init(newGeometry, &sectorCount);
}

void ATDiskImage::Init(const ATDiskGeometryInfo& geometry) {
	return Init(geometry, nullptr);
}

void ATDiskImage::Init(const ATDiskGeometryInfo& geometry, const uint32 *sectorCountOverride) {
	const auto throwInvalid = [] [[noreturn]] {
		throw VDException("Invalid disk geometry.");
	};

	if (geometry.mTrackCount == 0
		|| geometry.mSideCount < 1
		|| geometry.mSideCount > 2
		|| geometry.mSectorsPerTrack < 1
		|| geometry.mSectorsPerTrack > 65535)
	{
		throwInvalid();
	}

	const uint32 sectorCount = sectorCountOverride ? *sectorCountOverride
		: geometry.mTrackCount * geometry.mSideCount * geometry.mSectorsPerTrack;

	if (sectorCount < 1
		|| sectorCount > 65535
		|| geometry.mBootSectorCount > sectorCount
		|| geometry.mSectorSize < 128
		|| geometry.mSectorSize > 65535)
	{
		throwInvalid();
	}

	mGeometry = geometry;
	mGeometry.mTotalSectorCount = sectorCount;
	mBootSectorCount = geometry.mBootSectorCount;
	mSectorSize = geometry.mSectorSize;

	ClearSectorsAndFreeList();

	mImage.clear();
	mImage.resize(128 * mBootSectorCount + mSectorSize * (sectorCount - mBootSectorCount), 0);
	mVirtSectors.resize(sectorCount);

	ATDiskPhysicalSectorInfo psi;
	for(uint32 i=0; i<sectorCount; ++i) {
		psi.mImageOffset= i < mBootSectorCount ? 128*i : 128*mBootSectorCount + mSectorSize*(i-mBootSectorCount);
		psi.mDiskOffset	= -1;
		psi.mImageSize		= i < mBootSectorCount ? 128 : mSectorSize;
		psi.mPhysicalSize	= mSectorSize;
		psi.mbDirty		= true;
		psi.mbMFM		= geometry.mbMFM;
		psi.mRotPos		= 0;
		psi.mFDCStatus	= 0xFF;
		psi.mWeakDataOffset = -1;
		AddPhysicalSector(i, psi, false, nullptr, 0);
	}

	Reinterleave(kATDiskInterleave_Default);

	mbDirty = true;
	mbDiskFormatDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();

	mPath = L"(New disk)";
	mbHasDiskSource = false;
}

void ATDiskImage::Load(const wchar_t *s) {
	vdrefptr<ATVFSFileView> view;
	
	ATVFSOpenFileView(s, false, ~view);
	Load(s, view->GetFileName(), !view->IsSourceAlwaysReadOnly(), view->GetStream());
}

void ATDiskImage::Load(const wchar_t *origPath, const wchar_t *imagePath, bool hasWritableSourceType, IVDRandomAccessStream& stream) {
	sint64 fileSize = stream.Length();
	const wchar_t *ext = VDFileSplitExt(imagePath ? imagePath : origPath);

	std::optional<uint32> imageFileCRC;
	std::optional<ATChecksumSHA256> imageFileSHA256;

	if (!vdwcsicmp(ext, L".arc")) {
		LoadARC(stream, origPath);
	} else if (fileSize <= 65535 * 256 && imagePath && !vdwcsicmp(ext, L".xfd")) {
		LoadXFD(stream, fileSize);
	} else {
		
		uint8 header[16];
		stream.Read(header, 16);

		// In theory, we just read 16 bytes and so the length should not be less than
		// 16. However, there's a possibility that OS-level or remote shenanigans make
		// this happen, so ensure that we don't try to allocate 4GB of RAM.
		sint32 len = std::max<sint32>(0, VDClampToSint32(stream.Length()) - 16);
		mImage.resize(len);

		if (len)
			stream.Read(mImage.data(), len);

		{
			VDCRCChecker crcChecker(VDCRCTable::CRC32);
			crcChecker.Process(header, 16);
			crcChecker.Process(mImage.data(), len);
			imageFileCRC = crcChecker.CRC();
		}

		if (len <= 32*1024*1024 + 256) {
			ATChecksumEngineSHA256 sha256;
			sha256.Process(header, 16);
			sha256.Process(mImage.data(), len);
			imageFileSHA256 = sha256.Finalize();
		}

		mTimingMode = kATDiskTimingMode_Any;

		if (header[0] == 0xF9 || header[0] == 0xFA) {
			LoadDCM(stream, len, origPath, header);
		} else if (header[0] == 'A' && header[1] == 'T' && header[2] == '8' && header[3] == 'X') {
			LoadATX(stream, len, header);
		} else if (header[2] == 'P' && header[3] == '2') {
			LoadP2(header);
		} else if (header[2] == 'P' && header[3] == '3') {
			LoadP3(stream, len, header);
		} else if (header[0] == 0x96 && header[1] == 0x02) {
			LoadATR(stream, len, origPath, header);
		} else {
			// Hmm. Okay, we don't recognize the signature on this file. Let's
			// check if it is a multiple of 128 bytes. If so, assume it's a headerless
			// XFD image. There are ".ATR" files stored this way. :-/
			if (!(fileSize & 127) && fileSize <= 65535 * 256) {
				stream.Seek(0);
				LoadXFD(stream, fileSize);
			} else if (origPath)
				throw VDException(L"Disk image \"%ls\" is corrupt or uses an unsupported format.", VDFileSplitPath(origPath));
			else
				throw MyError("Disk image is corrupt or uses an unsupported format.");
		}
	}

	if (origPath)
		mPath = origPath;
	else
		mPath.clear();

	mImageFileCRC = imageFileCRC;
	mImageFileSHA256 = imageFileSHA256;
	mbDirty = false;
	mbDiskFormatDirty = false;
	mbHasDiskSource = hasWritableSourceType;
}

class ATInvalidDiskFormatException : public MyError {
public:
	ATInvalidDiskFormatException(const wchar_t *path) {
		if (path)
			setf("Disk image \"%ls\" is corrupt or uses an unsupported format.", VDFileSplitPath(path));
		else
			setf("Disk image is corrupt or uses an unsupported format.");
	}
};

void ATDiskImage::LoadXFD(IVDRandomAccessStream& stream, sint64 fileSize) {
	sint32 len = (sint32)fileSize;

	mImage.resize(len);
	stream.Read(mImage.data(), len);

	mBootSectorCount = 3;
	mImageFormat = kATDiskImageFormat_XFD;

	uint32 sectorCount;

	if (!(len & 255) && len >= 720 * 256) {
		mSectorSize = 256;
		sectorCount = len >> 8;
	} else {
		mSectorSize = 128;
		sectorCount = len >> 7;
	}

	if (sectorCount > 65535)
		sectorCount = 65535;

	ClearSectorsAndFreeList();

	mVirtSectors.resize(sectorCount);
	
	ComputeGeometry();

	const bool isDD = (mSectorSize == 256);
	const bool isED = (len == 1040 * 128);
	const bool mfm	= isDD || isED;

	ATDiskPhysicalSectorInfo psi;
	for(uint32 i=0; i<sectorCount; ++i) {
		psi.mImageOffset= mSectorSize*i;
		psi.mDiskOffset	= psi.mImageOffset;
		psi.mImageSize		= mSectorSize;
		psi.mPhysicalSize	= mSectorSize;
		psi.mFDCStatus	= 0xFF;
		psi.mRotPos		= 0;
		psi.mWeakDataOffset = -1;
		psi.mbDirty		= false;
		psi.mbMFM		= mfm;
		AddPhysicalSector(i, psi, false, nullptr, 0);
	}

	Reinterleave(kATDiskInterleave_Default);
}

void ATDiskImage::LoadDCM(IVDRandomAccessStream& stream, uint32 len, const wchar_t *origPath, const uint8 *header) {
	stream.Seek(0);
	mImage.clear();

	// read passes
	uint8 sectorBuffer[256] = {0};

	ClearSectorsAndFreeList();

	uint32 mainSectorSize = 128;
	uint32 mainSectorCount = 0;
	bool mfm = false;

	for(;;) {
		ATDCMPassHeader passHeader;

		stream.Read(&passHeader, sizeof(ATDCMPassHeader));

		if (passHeader.mArchiveType != 0xF9 && passHeader.mArchiveType != 0xFA)
			throw ATInvalidDiskFormatException(origPath);

		uint32 sectorSize = (passHeader.mPassInfo & 0x60) == 0x20 ? 256 : 128;
		uint32 sectorNum = passHeader.mSectorLo + 256*passHeader.mSectorHi;

		switch(passHeader.mPassInfo & 0x60) {
			case 0x00:
				mainSectorCount = 720;
				break;
			case 0x40:
				mainSectorCount = 1040;
				mfm = true;
				break;
			case 0x20:
				mainSectorCount = 720;
				mfm = true;
				break;
		}

		mainSectorSize = sectorSize;

		for(;;) {
			uint8 contentType;
			stream.Read(&contentType, 1);

			if ((contentType & 0x7F) == 0x45)
				break;

			// This check has to be after the 0x45 token check, as it's legal to have a sector number of
			// 0 before it.
			if (!sectorNum || sectorNum > 65535)
				throw ATInvalidDiskFormatException(origPath);

			uint8 c;
			switch(contentType & 0x7F) {
				case 0x41:		// modify begin
					stream.Read(&c, 1);
					stream.Read(sectorBuffer, c + 1);
					for(uint32 i=0, j=c; i < j; ++i, --j) {
						std::swap(sectorBuffer[i], sectorBuffer[j]);
					}
					break;
				case 0x42:		// 128 byte DOS sector
					stream.Read(sectorBuffer + 123, 5);
					memset(sectorBuffer, sectorBuffer[123], 123);
					break;
				case 0x43:		// compressed sector
					{
						uint32 pos = 0;
						uint8 offset;
						bool compressed = false;
						bool first = true;
						while(pos < sectorSize) {
							stream.Read(&offset, 1);

							// offset cannot exceed sectorSize, ever.
							if (offset > sectorSize)
								throw ATInvalidDiskFormatException(origPath);

							// offset cannot go backwards, except in two specific cases:
							//  - offset is 0, pos is 0 (null span)
							//  - offset is 0, sectorSize is 256 (fill to end of DD sector)
							if (offset < pos && (offset || (pos && sectorSize != 256)))
								throw ATInvalidDiskFormatException(origPath);

							uint32 spanLen = (offset || first ? offset : sectorSize) - pos;
							if (compressed) {
								stream.Read(&c, 1);
								memset(sectorBuffer + pos, c, spanLen);
							} else if (spanLen) {
								stream.Read(sectorBuffer + pos, spanLen);
							}

							pos += spanLen;
							compressed = !compressed;
							first = false;
						}
					}
					break;
				case 0x44:		// modify end
					stream.Read(&c, 1);
					if (c >= sectorSize)
						throw ATInvalidDiskFormatException(origPath);
					stream.Read(sectorBuffer + c, sectorSize - c);
					break;
				case 0x46:		// repeat last sector
					break;
				case 0x47:		// uncompressed sector
					stream.Read(sectorBuffer, sectorSize);
					break;

				default:
					throw ATInvalidDiskFormatException(origPath);
			}

			// create entry for sector
			if (mVirtSectors.size() < sectorNum)
				mVirtSectors.resize(sectorNum);

			ATDiskPhysicalSectorInfo psi;
			psi.mImageOffset = (uint32)mImage.size();
			psi.mDiskOffset = -1;
			psi.mImageSize = sectorNum <= 3 ? 128 : sectorSize;
			psi.mPhysicalSize = sectorSize;
			psi.mRotPos = 0;
			psi.mFDCStatus = 0xFF;
			psi.mWeakDataOffset = -1;
			psi.mbDirty = false;
			psi.mbMFM = mfm;

			AddPhysicalSector(sectorNum - 1, psi, false, nullptr, 0);

			if (mImage.size() + psi.mImageSize > 256 * 1024 * 1024)
				throw VDException("Unsupported DCM disk image: Image contains more than 256MB of sector data.");

			mImage.insert(mImage.end(), sectorBuffer, sectorBuffer + psi.mImageSize);

			// increment sector number if sequential flag is set, else read new sector number
			if (contentType & 0x80) {
				++sectorNum;
			} else {
				uint8 newSec[2];
				stream.Read(newSec, 2);
				sectorNum = VDReadUnalignedLEU16(newSec);
			}
		}

		if (passHeader.mPassInfo & 0x80)
			break;
	}

	// fill in any missing sectors
	if (mVirtSectors.size() < mainSectorCount)
		mVirtSectors.resize(mainSectorCount);

	for(VirtSectors::iterator it(mVirtSectors.begin()), itEnd(mVirtSectors.end()); it != itEnd; ++it) {
		VirtSectorInfo& vsi = *it;

		if (!vsi.mNumPhysSectors) {
			uint32 secNum = (uint32)(it - mVirtSectors.begin()) + 1;

			ATDiskPhysicalSectorInfo psi;
			psi.mImageOffset = (uint32)mImage.size();
			psi.mDiskOffset = -1;
			psi.mImageSize = secNum <= 3 ? 128 : mainSectorSize;
			psi.mPhysicalSize = mainSectorSize;
			psi.mFDCStatus = 0xFF;
			psi.mWeakDataOffset = -1;
			psi.mbDirty = false;
			psi.mbMFM = mfm;
			psi.mRotPos = 0;

			AddPhysicalSector(secNum - 1, psi, false, nullptr, 0);

			mImage.resize(mImage.size() + psi.mImageSize, 0);
		}
	}

	mBootSectorCount = 3;
	mSectorSize = mainSectorSize;
	mImageFormat = kATDiskImageFormat_DCM;

	ComputeGeometry();
	Reinterleave(kATDiskInterleave_Default);
}

void ATDiskImage::LoadATX(IVDRandomAccessStream& stream, uint32 len, const uint8 *header) {
	sint64 imageSize = stream.Length();
	sint32 imageSize32 = (sint32)imageSize;

	if (imageSize != imageSize32)
		throw MyError("Invalid ATX image: file exceeds 2GB in size.");

	ATXHeader atxhdr;
	stream.Seek(0);
	stream.Read(&atxhdr, sizeof atxhdr);

	if (atxhdr.mTrackDataOffset > (uint32)imageSize32)
		throw MyError("Invalid ATX image: invalid track data offset");

	stream.Seek(atxhdr.mTrackDataOffset);

	mImage.clear();
	mBootSectorCount = 3;

	ClearSectorsAndFreeList();

	vdblock<uint8> trackBuf;
	vdfastvector<ATXSectorHeader> sectorHeaders;
	vdfastvector<sint32> phySectorLookup;

	struct PhysicalSector {
		ATDiskPhysicalSectorInfo mInfo;
		sint32 mNext;
	};

	struct PhysicalSectorId {
		uint8 mTrack;
		uint8 mSide;
		uint8 mSector;
		sint32 mFirstPSec;
	};

	vdfastvector<PhysicalSector> psecs;
	vdfastvector<PhysicalSectorId> psecIds;
	vdfastvector<uint32> seenTracks(512, 0);
	vdfastvector<sint32> trackIds;

	bool isTrack0MFM = false;
	uint32 numTracks = 40;
	uint32 numSides = 1;

	const auto streamLen = stream.Length();
	for(;;) {
		ATXTrackHeader trkhdr;
		sint32 trackBaseOffset = (sint32)stream.Pos();

		if (trackBaseOffset >= streamLen)
			break;

		sint32 actual = stream.ReadData(&trkhdr, sizeof trkhdr);
		if (actual < (sint32)sizeof(trkhdr)) {
			if (actual <= 0)
				break;

			// Gracefully handle an ATX image with an extra couple of null DWORDs (seen in Candy Factory);
			// this looks like someone tried to write a terminator that wasn't really necessary. The original
			// VAPI library stopped once 40 tracks were found, but we want to support more than that.
			if (actual >= 4 && trkhdr.mSize == 0)
				break;

			throw MyError("Invalid ATX image: Expected track header at %08X.", (uint32)trackBaseOffset);
		}

		// validate track
		if ((sint64)trackBaseOffset + trkhdr.mSize > imageSize)
			throw MyError("Invalid ATX image: Chunk at %08X extends beyond end of file.", (uint32)trackBaseOffset);

		if (trkhdr.mSize < sizeof trkhdr)
			throw MyError("Invalid ATX image: Track header at %08X has invalid size.", (uint32)trackBaseOffset);

		// read in the entire track chunk
		if (trackBuf.size() < trkhdr.mSize)
			trackBuf.resize(trkhdr.mSize);

		memcpy(trackBuf.data(), &trkhdr, sizeof trkhdr);
		stream.Read(trackBuf.data() + sizeof trkhdr, trkhdr.mSize - sizeof trkhdr);

		// skip if not a track chunk
		if (trkhdr.mType != 0)
			continue;

		// skip if unsupported side
		if (trkhdr.mSide >= 2)
			continue;

		const uint32 track = trkhdr.mTrackNum;
		const uint32 side = trkhdr.mSide;
		if (seenTracks[track * 2 + side])
			throw MyError("Invalid ATX image: Track header at %08X duplicates track %d, first seen at %08X.", (uint32)trackBaseOffset, track, seenTracks[track * 2 + side]);

		seenTracks[track * 2 + side] = (uint32)trackBaseOffset;

		// validate the chunk list and pull out the sector list
		uint32 sectorDataStart = 0;
		uint32 sectorDataLen = 0;

		sectorHeaders.resize(trkhdr.mNumSectors);
		bool foundSectorList = false;

		for(uint32 chunkOffset = trkhdr.mDataOffset;;) {
			if (chunkOffset > trkhdr.mSize || trkhdr.mSize - chunkOffset < sizeof(ATXTrackChunkHeader))
				throw MyError("Invalid ATX image: Unterminated chunk chain.");

			uint32 chunkSize = VDReadUnalignedLEU32(&trackBuf[chunkOffset]);

			if (!chunkSize) {
				// If we don't have a sector data chunk, assume that all remaining data can be sector data.
				// The Wizard and the Princess has this issue.
				if (!sectorDataLen) {
					sectorDataStart = chunkOffset;
					sectorDataLen = trkhdr.mSize - chunkOffset;
				}
				break;
			}

			if (UINT32_MAX - chunkOffset < chunkSize || chunkOffset + chunkSize > trkhdr.mSize)
				throw MyError("Invalid ATX image: Chunk at %08x extends outside of track at %08x.", (uint32)chunkOffset + (uint32)trackBaseOffset, (uint32)trackBaseOffset);

			if (chunkSize < sizeof(ATXTrackChunkHeader))
				throw MyError("Invalid ATX image: Chunk at %08x has invalid size.", (uint32)chunkOffset + (uint32)trackBaseOffset);

			ATXTrackChunkHeader ch;
			memcpy(&ch, &trackBuf[chunkOffset], sizeof ch);

			if (ch.mType == ATXTrackChunkHeader::kTypeSectorData) {
				sectorDataStart = chunkOffset + sizeof(ATXTrackChunkHeader);
				sectorDataLen = chunkSize - sizeof(ATXTrackChunkHeader);
			} else if (ch.mType == ATXTrackChunkHeader::kTypeSectorList) {
				if (chunkSize < sizeof(ATXTrackChunkHeader) + sizeof(ATXSectorHeader) * trkhdr.mNumSectors)
					throw MyError("Invalid ATX image: Sector list at %08x has size %08x insufficient to hold %u sectors.", (uint32)chunkOffset + (uint32)trackBaseOffset, chunkSize, trkhdr.mNumSectors);

				foundSectorList = true;
				memcpy(sectorHeaders.data(), &trackBuf[chunkOffset] + sizeof(ATXTrackChunkHeader), sizeof(sectorHeaders[0])*sectorHeaders.size());
			}

			chunkOffset += chunkSize;
		}

		if (!foundSectorList)
			throw MyError("Invalid ATX image: Track at %08x does not have a sector list.", (uint32)trackBaseOffset);

		phySectorLookup.clear();
		phySectorLookup.resize(trkhdr.mNumSectors, -1);

		if (trkhdr.mNumSectors > 0) {
			if (track >= numTracks)
				numTracks = track + 1;

			if (side >= numSides)
				numSides = side + 1;
		}

		// check track density
		const bool isTrackMFM = (trkhdr.mFlags & ATXTrackHeader::kFlag_MFM) != 0;
		const bool hasFullLongSectors = g_ATCVImageDiskATXFullSectorsEnabled && (trkhdr.mFlags & ATXTrackHeader::kFlag_FullSects) != 0;
		const uint32 defaultSectorSize = g_ATCVImageDiskATXFullSectorsEnabled ? (128 << (trkhdr.mDefSectSize & 3)) : 128;
		const uint32 defaultLongSectorSize = defaultSectorSize < 1024 ? defaultSectorSize * 2 : 1024;

		if (track == 0)
			isTrack0MFM = isTrackMFM;

		// scan all physical sectors and bin sort into virtual sectors
		trackIds.clear();

		for(uint32 k=0; k<trkhdr.mNumSectors; ++k) {
			const ATXSectorHeader& sechdr = sectorHeaders[k];

			// extend the track ID array if needed
			if (trackIds.size() <= sechdr.mIndex)
				trackIds.resize(sechdr.mIndex + 1, -1);

			// assign a new track ID if needed
			if (trackIds[sechdr.mIndex] < 0) {
				trackIds[sechdr.mIndex] = (sint32)psecIds.size();

				psecIds.push_back(
					PhysicalSectorId {
						.mTrack = (uint8)track,
						.mSide = (uint8)side,
						.mSector = sechdr.mIndex,
						.mFirstPSec = -1
					}
				);
			}

			PhysicalSectorId& psecId = psecIds[trackIds[sechdr.mIndex]];

			phySectorLookup[k] = (sint32)psecs.size();

			PhysicalSector& psec = psecs.push_back();
			ATDiskPhysicalSectorInfo& psi = psec.mInfo;
			psi.mFDCStatus = ~sechdr.mFDCStatus | 0xc0;		// purpose of bit 7 is unknown
			psi.mImageOffset = 0;
			psi.mPhysicalSize = psi.mFDCStatus & 0x04 ? defaultSectorSize : defaultLongSectorSize;

			// check if the sector has an address frame but no data frame (RNF)
			if (sechdr.mFDCStatus & 0x10) {
				// no data frame -- ignore the specified data offset
				psi.mDiskOffset = 0;
				psi.mImageSize = 0;
			} else {
				// has data frame -- loosely validate just the starting offset just to avoid
				// overflow; validating the full range must wait until we have the sector image size
				psi.mDiskOffset = trackBaseOffset + sechdr.mDataOffset;

				if (sechdr.mDataOffset >= trkhdr.mSize)
					throw MyError("Invalid protected disk: track %u, sector %u has invalid sector data offset.", track, sechdr.mIndex);

				psi.mImageSize = hasFullLongSectors ? psi.mPhysicalSize : defaultSectorSize;
			}

			psi.mRotPos = (float)sechdr.mTimingOffset / (float)kBitsPerTrackFM;
			psi.mRotPos -= floorf(psi.mRotPos);
			psi.mWeakDataOffset = -1;
			psi.mbDirty = false;
			psi.mbMFM = isTrackMFM;

			psec.mNext = psecId.mFirstPSec;
			psecId.mFirstPSec = (uint32)psecs.size() - 1;

			g_ATLCDiskImage("Track %d, sector %d | pos %4.2f%s%s%s%s%s\n"
				, track
				, sechdr.mIndex
				, psi.mRotPos
				, psi.mFDCStatus & 0x20 ? "" : " deleted"
				, psi.mFDCStatus & 0x10 ? "" : " missing"
				, psi.mFDCStatus & 0x08 ? "" : " CRCerror"
				, psi.mFDCStatus & 0x04 ? "" : " long"
				, psi.mWeakDataOffset >= 0 ? " weak" : ""
				);
		}

		// process extra sector data
		for(uint32 chunkOffset = trkhdr.mDataOffset;;) {
			uint32 chunkSize = VDReadUnalignedLEU32(&trackBuf[chunkOffset]);

			if (!chunkSize)
				break;

			ATXTrackChunkHeader ch;
			memcpy(&ch, &trackBuf[chunkOffset], sizeof ch);

			if (ch.mType == ATXTrackChunkHeader::kTypeWeakBits || 
				ch.mType == ATXTrackChunkHeader::kTypeExtSectorHeader) {

				if (ch.mNum >= trkhdr.mNumSectors)
					throw MyError("Invalid ATX image: extra track data chunk at %08x has invalid sector number.", (uint32)(trackBaseOffset + chunkOffset));

				int phyIndex = phySectorLookup[ch.mNum];
				if (phyIndex < 0) {
					VDASSERT(phyIndex >= 0);

					chunkOffset += chunkSize;
					continue;
				}

				ATDiskPhysicalSectorInfo& psi = psecs[phyIndex].mInfo;

				if (ch.mType == ATXTrackChunkHeader::kTypeWeakBits) {
					uint16 weakOffset = VDFromLE16(ch.mData);

					// clamp to avoid losing overly large offsets; they will be later clamped to
					// the final physical sector size below
					psi.mWeakDataOffset = (sint16)std::min<uint16>(weakOffset, 0x7FFF);

					g_ATLCDiskImage("Sector index %d -> weak offset %d\n"
						, phyIndex
						, weakOffset
						);
				} else if (ch.mType == ATXTrackChunkHeader::kTypeExtSectorHeader) {
					const uint8 secSizeCode = ch.mData & 3;

					if (!(psi.mFDCStatus & 0x04) && secSizeCode >= 2) {
						psi.mPhysicalSize = 128 << secSizeCode;

						if (hasFullLongSectors && psi.mImageSize > 0)
							psi.mImageSize = psi.mPhysicalSize;
					}
				}
			}

			chunkOffset += chunkSize;
		}

		// finalize sector data now that image size is now determined
		for(uint32 k=0; k<trkhdr.mNumSectors; ++k) {
			const ATXSectorHeader& sechdr = sectorHeaders[k];
			PhysicalSector& psec = psecs[phySectorLookup[k]];
			ATDiskPhysicalSectorInfo& psi = psec.mInfo;

			// now that we have both the weak data offset and the physical size, double check
			// if the weak data offset is beyond end of sector, and clamp it if so; we leave it
			// set in case this was meant to indicate an unstable CRC
			if (psi.mWeakDataOffset >= 0 && (uint32)psi.mWeakDataOffset > (uint32)psi.mPhysicalSize)
				psi.mWeakDataOffset = (sint16)psi.mPhysicalSize;

			// skip sector if it has no data field
			if (psi.mImageSize == 0)
				continue;

			const uint32 trackRelDataOffset = sechdr.mDataOffset - sectorDataStart;

			if (sechdr.mDataOffset < sectorDataStart ||
				trackRelDataOffset > sectorDataLen ||
				sectorDataLen - trackRelDataOffset < psi.mImageSize)
			{
				throw MyError("Invalid ATX image: track %u, sector %u extends outside of sector data region.", track, sechdr.mIndex);
			}

			const uint8 *srcData = &trackBuf[sechdr.mDataOffset];
			psi.mImageOffset = (sint32)mImage.size();

			if (mImage.size() + psi.mImageSize > 256 * 1024 * 1024)
				throw VDException("Unsupported ATX image: contains more than 256MB of sector data.");

			mImage.insert(mImage.end(), srcData, srcData + psi.mImageSize);
		}
	}

	// Now that we have all sectors, scan the first sectors of track 0 and do
	// partial density detection.
	mSectorSize = 128;
	
	if (isTrack0MFM) {
		uint32 mask128 = 0;
		uint32 mask256 = 0;
		uint32 mask512 = 0;
		uint32 mask1024 = 0;

		for(const PhysicalSectorId& psecId : psecIds) {
			if (psecId.mTrack != 0 || psecId.mSector == 0 || psecId.mSector > 9)
				continue;

			for(sint32 psIndex = psecId.mFirstPSec; psIndex >= 0; psIndex = psecs[psIndex].mNext) {
				const ATDiskPhysicalSectorInfo& psi = psecs[psIndex].mInfo;
				const uint32 bit = 1 << (psecId.mSector - 1);

				switch(psi.mPhysicalSize) {
					case 128:
						mask128 |= bit;
						break;

					case 256:
						mask256 |= bit;
						break;

					case 512:
						mask512 |= bit;
						break;

					case 1024:
						mask1024 |= bit;
						break;

					default:
						break;
				}
			}
		}

		// Use 512 bytes only if all sectors are of that size  on track 0, even
		// boot sectors. (This is why we only checked 9 sectors.)
		//
		// Use 256 bytes if no 512 or 1024 byte boot sectors and no 128 byte
		// non-boot sectors; allow 128 byte boot sectors for 1050 Duplicator.
		// We require at least one 256 byte sector as there is at least one known
		// disk that is ED and lacks sector 4-25.
		//
		if ((mask128 | mask256) == 0 && mask512)
			mSectorSize = 512;
		else if (((mask512 | mask1024) & 0x7) == 0 && (mask128 & 0x1F8) == 0 && (mask256 & 0x1F8))
			mSectorSize = 256;
	}

	if (numSides > 1 && numTracks > 40) {
		if (numTracks < 80)
			numTracks = 80;
	}

	const uint8 vsecsPerTrack = isTrack0MFM && mSectorSize == 128 ? 26 : 18;
	const uint32 numVsecs = vsecsPerTrack * numTracks * numSides;

	// Serialize to master arrays. This has to be done at the end of all tracks because
	// tracks may cover vsecs out of order if mixed FM/MFM tracks are present.

	mVirtSectors.resize(numVsecs, {});

	for(const PhysicalSectorId& psecId : psecIds) {
		if (psecId.mSector == 0 || psecId.mSector > vsecsPerTrack) {
			g_ATLCDiskImage("Dropping track %u, sector %u: inaccessible with standard disk drive\n", psecId.mTrack, psecId.mSector);
			continue;
		}

		uint32 vsecIndex = psecId.mTrack * vsecsPerTrack + psecId.mSector - 1;

		if (psecId.mSide > 0)
			vsecIndex = (numVsecs - 1) - vsecIndex;

		for(sint32 psecIndex = psecId.mFirstPSec; psecIndex >= 0; ) {
			const PhysicalSector& psec = psecs[psecIndex];

			AddPhysicalSector(vsecIndex, psec.mInfo, false, nullptr, 0);

			psecIndex = psec.mNext;
		}
	}

	mTimingMode = kATDiskTimingMode_UsePrecise;
	mImageFormat = kATDiskImageFormat_ATX;

	// now that we have both sector size and total vsec count, compute the remainder
	// of the geometry
	ComputeGeometry();

	// recompute lost data bits based on density detection
	for(uint32 vsecIndex = 0; vsecIndex < numVsecs; ++vsecIndex) {
		const VirtSectorInfo& vsi = mVirtSectors[vsecIndex];
		const uint32 expectedSize = mGeometry.mSectorSize;

		uint32 psecIndex = vsi.mFirstPhysSector;
		for(uint32 i = 0; i < vsi.mNumPhysSectors; ++i) {
			PhysSectorInfo& psi = mPhysSectors[psecIndex];

			psi.mFDCStatus |= 0x06;

			if (psi.mPhysicalSize > expectedSize)
				psi.mFDCStatus &= ~0x04;

			psecIndex = psi.mNextPhysIndex;
		}
	}

	// ATX is a bit special as it's the only format so far that can support mixed
	// tracks, and therefore confuse the geometry detection. Override the MFM flag
	// with the state of track 0.
	mGeometry.mbMFM = isTrack0MFM;
}

void ATDiskImage::LoadP2(const uint8 *header) {
	mBootSectorCount = 3;
	mSectorSize = 128;
	mImageFormat = kATDiskImageFormat_P2;

	SetTimingModeP2P3(header[4]);

	const uint32 imageSectorCount = VDReadUnalignedBEU16(&header[0]);

	const auto throwInvalid = [] [[noreturn]] {
		throw VDException("Invalid protected disk image.");
	};

	if (mImage.size() < imageSectorCount * (128 + 12))
		throwInvalid();

	g_ATLCDiskImage("PRO header: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n"
		, header[0]
		, header[1]
		, header[2]
		, header[3]
		, header[4]
		, header[5]
		, header[6]
		, header[7]
		, header[8]
		, header[9]
		, header[10]
		, header[11]
		, header[12]
		, header[13]
		, header[14]
		, header[15]);

	const uint32 sectorCount = std::min<uint32>(imageSectorCount, 720);

	// read sector headers
	for(uint32 i=0; i<sectorCount; ++i) {
		const uint8 *sectorhdr = &mImage[(128+12) * i];

		g_ATLCDiskImage("Sector %03d: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n"
			, i + 1
			, sectorhdr[0]
			, sectorhdr[1]
			, sectorhdr[2]
			, sectorhdr[3]
			, sectorhdr[4]
			, sectorhdr[5]
			, sectorhdr[6]
			, sectorhdr[7]
			, sectorhdr[8]
			, sectorhdr[9]
			, sectorhdr[10]
			, sectorhdr[11]);

		PhysSectorInfo psiBase;
		psiBase.mImageOffset= (128+12)*i+12;
		psiBase.mDiskOffset = psiBase.mImageOffset + 16;
		psiBase.mImageSize		= 128;
		psiBase.mPhysicalSize	= 128;
		psiBase.mFDCStatus	= sectorhdr[1];
		psiBase.mRotPos		= 0;
		psiBase.mWeakDataOffset = -1;
		psiBase.mbDirty		= false;
		psiBase.mbMFM		= false;

		if (!(psiBase.mFDCStatus & 0x10)) {
			psiBase.mImageSize = 0;
		}

		mVirtSectors.emplace_back();
		AddPhysicalSector(i, psiBase, false, nullptr, 0);

		uint16 phantomSectorCount = sectorhdr[5];
		if (phantomSectorCount) {
			if (phantomSectorCount > 5)
				throwInvalid();

			for(uint32 j=0; j<phantomSectorCount; ++j) {
				const uint32 phantomSectorNum = sectorhdr[7 + j];

				if (!phantomSectorNum)
					throwInvalid();

				uint32 imageSectorIndex = 720 + phantomSectorNum - 1;
				if (imageSectorIndex >= imageSectorCount)
					throwInvalid();

				uint32 phantomSectorByteOffset = (128+12) * imageSectorIndex;
				const uint8 *sectorhdr2 = &mImage[phantomSectorByteOffset];

				ATDiskPhysicalSectorInfo psi;
				psi.mImageOffset= phantomSectorByteOffset+12;
				psi.mDiskOffset = psi.mImageOffset + 16;
				psi.mImageSize		= 128;
				psi.mPhysicalSize	= 128;
				psi.mFDCStatus	= sectorhdr2[1];
				psi.mRotPos		= 0;
				psi.mWeakDataOffset = -1;
				psi.mbDirty		= false;
				psi.mbMFM		= false;

				if (!(psi.mFDCStatus & 0x10)) {
					psi.mImageSize = 0;
				}

				AddPhysicalSector(i, psi, false, nullptr, 0);
			}
		}
	}

	ComputeGeometry();
	Reinterleave(kATDiskInterleave_Default);
}

void ATDiskImage::LoadP3(IVDRandomAccessStream& stream, uint32 len, const uint8 *header) {
	g_ATLCDiskImage("PRO header: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n"
		, header[0]
		, header[1]
		, header[2]
		, header[3]
		, header[4]
		, header[5]
		, header[6]
		, header[7]
		, header[8]
		, header[9]
		, header[10]
		, header[11]
		, header[12]
		, header[13]
		, header[14]
		, header[15]);

	mBootSectorCount = 3;
	mSectorSize = 128;
	mImageFormat = kATDiskImageFormat_P3;

	SetTimingModeP2P3(header[4]);

	const size_t imageSize = mImage.size();
	uint32 sectorCount = VDReadUnalignedBEU16(&header[6]);

	const auto throwInvalid = [] [[noreturn]] {
		throw VDException("Invalid protected disk image.");
	};

	if (imageSize < sectorCount * (128 + 12))
		throwInvalid();

	// init virtual sectors
	mVirtSectors.clear();
	mVirtSectors.resize(sectorCount);

	// compute disk geometry (must happen after virtual sectors allocated)
	ComputeGeometry();

	// read physical headers
	for(uint32 i=0; i<sectorCount; ++i) {
		const uint8 *sectorhdr = &mImage[(128+12) * i];

		uint32 phantomSectorCount = sectorhdr[5];

		if (phantomSectorCount > 5)
			throwInvalid();

		for(uint32 j=0; j<=phantomSectorCount; ++j) {
			uint8 idx = sectorhdr[6 + j];

			uint32 phantomSectorOffset = idx ? sectorCount + idx - 1 : i;
			uint32 phantomSectorByteOffset = (128+12) * phantomSectorOffset;
			if (phantomSectorByteOffset >= imageSize || imageSize - phantomSectorByteOffset < 128 + 12)
				throwInvalid();

			const uint8 *sectorhdr2 = &mImage[phantomSectorByteOffset];

			g_ATLCDiskImage("Sector %03d/%d: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n"
				, i + 1
				, j + 1
				, sectorhdr2[0]
				, sectorhdr2[1]
				, sectorhdr2[2]
				, sectorhdr2[3]
				, sectorhdr2[4]
				, sectorhdr2[5]
				, sectorhdr2[6]
				, sectorhdr2[7]
				, sectorhdr2[8]
				, sectorhdr2[9]
				, sectorhdr2[10]
				, sectorhdr2[11]);

			ATDiskPhysicalSectorInfo psi;
			psi.mImageOffset= phantomSectorByteOffset+12;
			psi.mDiskOffset = psi.mImageOffset + 16;
			psi.mImageSize		= 128;
			psi.mPhysicalSize	= 128;
			psi.mFDCStatus	= sectorhdr2[1];
			psi.mRotPos		= 0;
			psi.mWeakDataOffset = -1;
			psi.mbDirty		= false;
			psi.mbMFM		= mGeometry.mbMFM;

			if (!(psi.mFDCStatus & 0x10)) {
				psi.mImageSize = 0;
			}

			AddPhysicalSector(i, psi, false, nullptr, 0);
		}
	}

	Reinterleave(kATDiskInterleave_Default);
}

void ATDiskImage::SetTimingModeP2P3(uint8 mode) {
	// Byte offset 4 in the PRO P2 and P3 header indicates the ProSystem
	// emulation mode, in the order listed in the original APE software.
	// Currently we only support global and local sector ordering.
	//
	// In practice, a lot of disk images use mode 2 (Global Flip/Flop).
	// This is also the only mode supported by the trial version of
	// APE. APE for Windows will let you change the mode, but only mode 2
	// does anything and all other modes are silently disabled. This
	// limitation is mentioned in the APE for DOS documentation.

	mTimingMode = kATDiskTimingMode_UsePerSectorOrdered;

	switch(mode) {
		case 0:		// Simple Emulation
		case 1:		// Full Random
			break;

		case 2:		// Global Flip/Flop
			mTimingMode = kATDiskTimingMode_UseGlobalOrderedMax2;
			break;

		case 3:		// Global Flop/Flip
		case 4:		// Heuristic
		case 5:		// Sticky
		case 6:		// Reverse Sticky
		case 7:		// Shimmering
		case 8:		// Reverse Shimmer
		case 9:		// Rolling Thunder
			break;
	}
}

void ATDiskImage::LoadATR(IVDRandomAccessStream& stream, uint32 len, const wchar_t *origPath, const uint8 *header) {
	const auto throwInvalid = [] [[noreturn]] {
		throw VDException("Invalid ATR disk image.");
	};

	mSectorSize = header[4] + 256*header[5];

	if (mSectorSize < 128)
		throwInvalid();

	uint32 imageBootSectorCount = 0;
	bool packedBootSectors = false;

	if (mSectorSize <= 256) {
		mBootSectorCount = 3;
		imageBootSectorCount = 3;

		// Check if this is a FUBARed DD disk where the boot sectors are 256 bytes.
		// We assume this is the case if the paragraphs count works out for that.
		if (mSectorSize == 256) {
			uint32 headerParas = header[2] + 256*header[3];

			if (!(headerParas & 0x0f) && len >= 3 * 256) {
				imageBootSectorCount = 0;

				// Okay, now we need to check for REALLY screwed up images where the
				// first three sectors are stored back to back, followed by a 192 byte
				// section of nulls.
				bool slotTwoEmpty = true;

				for(int i=0; i<128; ++i) {
					if (mImage[16 + 128 + i]) {
						slotTwoEmpty = false;
						break;
					}
				}

				bool slotFiveEmpty = true;

				for(int i=0; i<128; ++i) {
					if (mImage[16 + 128*4 + i]) {
						slotFiveEmpty = false;
						break;
					}
				}

				if (!slotTwoEmpty && slotFiveEmpty)
					packedBootSectors = true;
			}
		}
	} else
		mBootSectorCount = 0;

	if (mSectorSize > 8192) {
		if (origPath)
			throw VDException(L"Disk image \"%ls\" uses an unsupported sector size of %u bytes.", VDFileSplitPath(origPath), mSectorSize);
		else
			throw MyError("Disk image uses an unsupported sector size of %u bytes.", mSectorSize);
	}

	mImageFormat = kATDiskImageFormat_ATR;
	
	if (len < 128*imageBootSectorCount) {
		imageBootSectorCount = len >> 7;
		if (mBootSectorCount > imageBootSectorCount)
			mBootSectorCount = imageBootSectorCount;
	}

	uint32 wholeSectors = (len - 128*imageBootSectorCount) / mSectorSize;
	uint32 partialSector = (len - 128*imageBootSectorCount) % mSectorSize;
	uint32 sectorCount = wholeSectors + imageBootSectorCount;

	if (sectorCount > 65535)
		sectorCount = 65535;
	else if (partialSector) {
		++sectorCount;

		mImage.resize(mImage.size() + (mSectorSize - partialSector), 0);
	}

	ClearSectorsAndFreeList();
	mVirtSectors.resize(sectorCount);

	ComputeGeometry();	// needed earlier for interleave

	const auto interleaveFn = ATDiskGetInterleaveFn(kATDiskInterleave_Default, mGeometry);

	for(uint32 i=0; i<sectorCount; ++i) {
		ATDiskPhysicalSectorInfo psi;

		if (packedBootSectors && i < 3) {
			psi.mImageOffset = 128*i;
		} else {
			psi.mImageOffset = i < imageBootSectorCount ? 128*i : 128*imageBootSectorCount + mSectorSize*(i-imageBootSectorCount);
		}

		psi.mDiskOffset = psi.mImageOffset + 16;
		psi.mImageSize	= i < mBootSectorCount ? 128 : mSectorSize;
		psi.mPhysicalSize	= mSectorSize;
		psi.mFDCStatus	= 0xFF;
		psi.mRotPos		= interleaveFn(i);
		psi.mWeakDataOffset = -1;
		psi.mbDirty		= false;
		psi.mbMFM		= mGeometry.mbMFM;

		AddPhysicalSector(i, psi, false, nullptr, 0);
	}
}

void ATDiskImage::LoadARC(IVDRandomAccessStream& stream, const wchar_t *origPath) {
	// mount the ARC file system
	vdautoptr<IATDiskFS> arcfs(ATDiskMountImageARC(stream, origPath));

	// iterate over all files and get an estimate of how much disk space we need:
	//
	// - data sectors
	// - map sectors (1 map sector per 60 data sectors in SD)
	// - bitmap sectors (1 sector per 1024 total sectors)
	// - 3 superblock/bootblock sectors
	// - directory sectors (23 bytes for root entry and for each file)

	uint32 dataSectors = 0;
	uint32 mapSectors = 0;
	uint32 fileCount = 0;

	const auto throwDiskTooLarge = [] [[noreturn]] {
		throw VDException("ARC archive contains too much data to fit on a disk image.");
	};

	ATDiskFSEntryInfo entryInfo;
	ATDiskFSFindHandle fh = arcfs->FindFirst(ATDiskFSKey::None, entryInfo);
	if (fh != ATDiskFSFindHandle::Invalid) {
		try {
			do {
				uint32 size = entryInfo.mBytes;
				uint32 secs = ((size + 127) >> 7);

				if (65535 - dataSectors < secs)
					throwDiskTooLarge();

				dataSectors += secs;
				mapSectors += (secs + 59) / 60;
				++fileCount;
			} while(arcfs->FindNext(fh, entryInfo));

			arcfs->FindEnd(fh);
		} catch(...) {
			arcfs->FindEnd(fh);
			throw;
		}
	}

	const uint32 bootSectors = 3;
	const uint32 dirSectors = ((fileCount + 1) * 23 + 127) >> 7;
	const uint32 dirMapSectors = (dirSectors + 59) / 60;
	const uint32 nonBitmapSectors = bootSectors + dirSectors + dirMapSectors + dataSectors + mapSectors;

	// computing the number of needed bitmap sectors is tricky as they are part
	// of the bitmap -- we do a loop here to handle the tricky case where the
	// addition of the bitmap itself requires adding bitmap sectors
	uint32 bitmapSectors = 0;
	for(;;) {
		uint32 t = ((nonBitmapSectors + bitmapSectors) >> 10) + 1;	// (!!) sector 0 bit is unused

		if (t <= bitmapSectors)
			break;

		bitmapSectors = t;
	}

	// compute total sector count needed
	uint32 totalSectors = bitmapSectors + nonBitmapSectors;

	// fail if the disk image exceeds SIO limits
	if (totalSectors > 65535)
		throwDiskTooLarge();

	// increase to a "nice" disk size if too small
	if (totalSectors < 720)
		totalSectors = 720;
	else if (totalSectors < 1040)
		totalSectors = 1040;
	else if (totalSectors < 1440)
		totalSectors = 1440;

	// initialize a new disk image (on us!)
	Init(totalSectors, bootSectors, 128);
	
	// mount SDFS on us
	vdautoptr<IATDiskFS> sdfs(ATDiskFormatImageSDX2(this, origPath ? VDTextWToA(VDFileSplitPath(origPath)).c_str() : NULL));

	// copy over files
	ATDiskFSFindHandle fh2 = arcfs->FindFirst(ATDiskFSKey::None, entryInfo);
	if (fh2 != ATDiskFSFindHandle::Invalid) {
		try {
			vdfastvector<uint8> buf;
			do {
				arcfs->ReadFile(entryInfo.mKey, buf);
				ATDiskFSKey fileKey = sdfs->WriteFile(ATDiskFSKey::None, entryInfo.mFileName.c_str(), buf.data(), (uint32)buf.size());
				sdfs->SetFileTimestamp(fileKey, entryInfo.mDate);
			} while(arcfs->FindNext(fh2, entryInfo));

			arcfs->FindEnd(fh2);
		} catch(...) {
			arcfs->FindEnd(fh2);
			throw;
		}
	}

	sdfs->Flush();

	mPath = origPath;
	mbHasDiskSource = true;
	mImageFormat = kATDiskImageFormat_None;
	ComputeGeometry();
}

void *ATDiskImage::AsInterface(uint32 id) {
	switch(id) {
		case IATDiskImage::kTypeID: return static_cast<IATDiskImage *>(this);
		case IATEditableDiskImage::kTypeID: return static_cast<IATEditableDiskImage *>(this);
	}

	return nullptr;
}

ATDiskTimingMode ATDiskImage::GetTimingMode() const {
	return mTimingMode;
}

bool ATDiskImage::IsDirty() const {
	return mbDirty;
}

bool ATDiskImage::IsUpdatable() const {
	return mbHasDiskSource && mImageFormat != kATDiskImageFormat_None;
}

void ATDiskImage::Flush() {
	if (!mbDirty)
		return;

	if (!IsUpdatable())
		throw MyError("The current disk image does not have an updatable source file.");

	if (mbDiskFormatDirty) {
		Save(VDStringW(mPath).c_str(), mImageFormat);
		return;
	}

	// build a list of dirty sectors
	typedef vdfastvector<PhysSectorInfo *> DirtySectors;
	DirtySectors dirtySectors;

	for(PhysSectors::iterator it(mPhysSectors.begin()), itEnd(mPhysSectors.end()); it != itEnd; ++it) {
		PhysSectorInfo *psi = &*it;

		if (psi->mbDirty) {
			if (psi->mDiskOffset < 0) {
				// uh oh... this sector doesn't have a straightforward position on disk. force
				// a full write
				Save(VDStringW(mPath).c_str(), mImageFormat);
				return;
			}

			dirtySectors.push_back(psi);
		}
	}

	// sort dirty sectors by on-disk position
	std::sort(dirtySectors.begin(), dirtySectors.end(),
		[](const PhysSectorInfo *x, const PhysSectorInfo *y) {
			return x->mDiskOffset < y->mDiskOffset;
		}
	);

	// open file for rewriting
	vdrefptr<ATVFSFileView> view;
	ATVFSOpenFileView(mPath.c_str(), true, true, ~view);
	VDBufferedWriteStream f(&view->GetStream(), 65536);

	for(PhysSectorInfo* psi : dirtySectors) {
		f.Seek(psi->mDiskOffset);
		f.Write(&mImage[psi->mImageOffset], psi->mImageSize);
		psi->mbDirty = false;
	}

	f.Flush();

	// clear global dirty flag
	mbDirty = false;

	// all done
	return;
}

void ATDiskImage::SetPath(const wchar_t *path, ATDiskImageFormat format) {
	mbDirty = true;
	mbDiskFormatDirty = true;
	mbHasDiskSource = true;
	mPath = path;
	mImageFormat = format;
}

void ATDiskImage::Save(const wchar_t *s, ATDiskImageFormat format) {
	// Image types:
	// ATR	Any sector size
	// XFD	128b sectors only
	// P2	128b sectors only
	// P3	128b sectors only
	// ATX	128b sectors only
	// DCM	128b or 256b sectors

	if (format == kATDiskImageFormat_None)
		throw MyError("Invalid disk image format type specified.");

	// scan for virtual sectors with errors or phantoms and check if it is supported
	bool supportPhantoms = false;
	uint32 maxPhantoms = 0;
	bool supportErrors = false;
	bool supportWeakSectors = false;
	bool supportSectorSize256 = false;
	bool supportSectorSizeOther = false;

	switch(format) {
		case kATDiskImageFormat_ATR:
			supportSectorSize256 = true;
			supportSectorSizeOther = true;
			break;

		case kATDiskImageFormat_P2:
		case kATDiskImageFormat_P3:
			supportPhantoms = true;
			supportErrors = true;
			supportWeakSectors = false;
			maxPhantoms = 6;
			break;

		case kATDiskImageFormat_ATX:
			if (g_ATCVImageDiskATXFullSectorsEnabled ? mSectorSize > 1024 : mSectorSize != 128)
				throw MyError("Cannot save disk image: disk geometry is not supported.");

			supportPhantoms = true;
			supportErrors = true;
			supportWeakSectors = true;
			supportSectorSize256 = true;
			supportSectorSizeOther = true;
			break;

		case kATDiskImageFormat_DCM:
			// DCM only supports three standard disk formats.
			if ((mSectorSize != 128 || mVirtSectors.size() != 720)
				&& (mSectorSize != 128 || mVirtSectors.size() != 1040)
				&& (mSectorSize != 256 || mVirtSectors.size() != 720))
			{
				throw MyError("Cannot save disk image: disk geometry is not supported.");
			}

			supportSectorSize256 = true;
			break;

		case kATDiskImageFormat_XFD:
			supportSectorSize256 = true;
			break;
	}

	if (!supportPhantoms) {
		for(const VirtSectorInfo& vsi : mVirtSectors) {
			if (vsi.mNumPhysSectors != 1)
				throw MyError("Cannot save disk image: disk contains phantom or missing sectors.");
		}
	} else if (maxPhantoms) {
		for(const VirtSectorInfo& vsi : mVirtSectors) {
			if (vsi.mNumPhysSectors > maxPhantoms)
				throw MyError("Cannot save disk image: disk contains too many phantom sectors.");
		}
	}

	for(const PhysSectorInfo& psi : mPhysSectors) {
		if (psi.mVirtIndex == UINT32_MAX)
			continue;

		if (!supportErrors) {
			if (psi.mFDCStatus != 0xFF)
				throw MyError("Cannot save disk image: disk contains sector errors.");
		}

		if (!supportWeakSectors) {
			if (psi.mWeakDataOffset >= 0)
				throw MyError("Cannot save disk image: disk contains weak data sectors.");
		}

		if (psi.mPhysicalSize == 256 ? !supportSectorSize256 : (psi.mPhysicalSize != 128 && !supportSectorSizeOther))
			throw MyError("Cannot save disk image: disk contains an unsupported sector size.");
	}

	// copy the temp physical sector array as we will need to rewrite the disk offsets,
	// but don't want to leave them trashed if the save fails midway
	PhysSectors tempPhysSectors(mPhysSectors);

	// invalidate all saved disk offsets in case not all sectors are written out, and
	// mark the sectors as not dirty (if they weren't saved now, they won't ever get
	// saved).
	for(auto& psi : tempPhysSectors) {
		psi.mDiskOffset = -1;
		psi.mbDirty = false;
	}

	vdrefptr<ATVFSFileView> view;
	ATVFSOpenFileView(s, true, ~view);

	IVDRandomAccessStream& f = view->GetStream();

	switch(format) {
		case kATDiskImageFormat_ATR:
			SaveATR(f, tempPhysSectors);
			break;

		case kATDiskImageFormat_XFD:
			SaveXFD(f, tempPhysSectors);
			break;

		case kATDiskImageFormat_P2:
			SaveP2(f, tempPhysSectors);
			break;

		case kATDiskImageFormat_P3:
			SaveP3(f, tempPhysSectors);
			break;

		case kATDiskImageFormat_ATX:
			SaveATX(f, tempPhysSectors);
			break;

		case kATDiskImageFormat_DCM:
			SaveDCM(f, tempPhysSectors);
			break;
	}

	// swap the new physical sector array in and clear the dirty flags
	mPhysSectors.swap(tempPhysSectors);

	mPath = s;
	mbDirty = false;
	mbDiskFormatDirty = false;
	mbHasDiskSource = true;
	mImageFormat = format;
}

uint32 ATDiskImage::GetPhysicalSectorCount() const {
	return (uint32)mPhysSectors.size();
}

bool ATDiskImage::IsValidPhysicalSector(uint32 index) const {
	if (index >= mPhysSectors.size())
		return false;

	const auto& ps = mPhysSectors[index];

	if (ps.mVirtIndex == UINT32_MAX)
		return false;

	return true;
}

void ATDiskImage::GetPhysicalSectorInfo(uint32 index, ATDiskPhysicalSectorInfo& info) const {
	info = mPhysSectors[index];
}

uint32 ATDiskImage::GetNextPhysicalSector(uint32 physIndex) const {
	return mPhysSectors[physIndex].mNextPhysIndex;
}

uint32 ATDiskImage::GetVirtualSectorCount() const {
	return (uint32)mVirtSectors.size();
}

void ATDiskImage::GetVirtualSectorInfo(uint32 index, ATDiskVirtualSectorInfo& info) const {
	info = mVirtSectors[index];
}

void ATDiskImage::ReadPhysicalSector(uint32 index, void *data, uint32 len) {
	const PhysSectorInfo& psec = mPhysSectors[index];

	if (len > psec.mPhysicalSize)
		len = psec.mPhysicalSize;

	const uint32 copyLen = std::min<uint32>(len, psec.mImageSize);
	if (copyLen)
		memcpy(data, mImage.data() + psec.mImageOffset, copyLen);

	if (copyLen < len)
		memset((char *)data + copyLen, 0, len - copyLen);
}

void ATDiskImage::WritePhysicalSector(uint32 index, const void *data, uint32 len, uint8 fdcStatus) {
	PhysSectorInfo& psi = mPhysSectors[index];

	if (len > psi.mPhysicalSize)
		len = psi.mPhysicalSize;

	// check if the sector has image space allocated -- it may not if it was missing
	// a data field, in which case we must allocate for it
	if (psi.mImageSize < len) {
		mbDiskFormatDirty = true;

		mImageFreeList.Free(psi.mImageOffset, psi.mImageSize, mImage);
		psi.mImageSize = psi.mPhysicalSize;
		psi.mImageOffset = mImageFreeList.Allocate(psi.mImageSize, mImage);
	}

	if (len)
		memcpy(mImage.data() + psi.mImageOffset, data, len);

	if (len < psi.mImageSize)
		memset(mImage.data() + psi.mImageOffset + len, 0, psi.mImageSize - len);

	psi.mbDirty = true;
	if (psi.mFDCStatus != fdcStatus)
		mbDiskFormatDirty = true;
	psi.mFDCStatus = fdcStatus;
	mbDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();
	NotifyDiskEdit(ATDiskEditEvent::PhysSectorChanged, psi.mVirtIndex, index);
}

uint32 ATDiskImage::ReadVirtualSector(uint32 index, void *data, uint32 len) {
	if (index >= (uint32)mVirtSectors.size())
		return 0;

	const VirtSectorInfo& vsi = mVirtSectors[index];

	if (!vsi.mNumPhysSectors)
		return 0;

	const PhysSectorInfo& psi = mPhysSectors[vsi.mFirstPhysSector];

	if (len > psi.mPhysicalSize)
		len = psi.mPhysicalSize;

	if (len) {
		const uint32 copyLen = std::min<uint32>(len, psi.mImageSize);
		if (copyLen)
			memcpy(data, mImage.data() + psi.mImageOffset, copyLen);

		if (copyLen < len)
			memset((char *)data + copyLen, 0, len - copyLen);
	}

	return len;
}

bool ATDiskImage::WriteVirtualSector(uint32 index, const void *data, uint32 len) {
	if (index >= (uint32)mVirtSectors.size())
		return false;

	const VirtSectorInfo& vsi = mVirtSectors[index];

	if (!vsi.mNumPhysSectors)
		return false;

	PhysSectorInfo& psi = mPhysSectors[vsi.mFirstPhysSector];

	const uint32 copyLen = std::min<uint32>(len, psi.mImageSize);
	if (copyLen)
		memcpy(mImage.data() + psi.mImageOffset, data, copyLen);
	if (copyLen < psi.mImageSize)
		memset(mImage.data() + psi.mImageOffset + copyLen, 0, psi.mImageSize - copyLen);

	psi.mbDirty = true;
	mbDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();
	NotifyDiskEdit(ATDiskEditEvent::PhysSectorChanged, index, vsi.mFirstPhysSector);
	return true;
}

uint32 ATDiskImage::AddPhysicalSector(uint32 virtIndex, const ATDiskPhysicalSectorInfo& info, bool allocImageSpace, const void *optData, size_t dataLen) {
	if (virtIndex >= mVirtSectors.size()) {
		VDFAIL("Invalid virtual sector index.");
		VDRaiseInternalFailure();
	}

	auto& vsi = mVirtSectors[virtIndex];

	uint32 physIndex;
	
	if (mFreePhysSectors.empty()) {
		physIndex = (uint32)mPhysSectors.size();

		mPhysSectors.emplace_back();
	} else {
		physIndex = mFreePhysSectors.back();
		mFreePhysSectors.pop_back();
	}

	auto& psi = mPhysSectors[physIndex];

	static_cast<ATDiskPhysicalSectorInfo&>(psi) = info;

	psi.mVirtIndex = virtIndex;

	if (vsi.mNumPhysSectors == 0) {
		psi.mPrevPhysIndex = physIndex;
		psi.mNextPhysIndex = physIndex;
		vsi.mFirstPhysSector = physIndex;
	} else {
		const uint32 lastPhysIndex = mPhysSectors[vsi.mFirstPhysSector].mPrevPhysIndex;

		mPhysSectors[lastPhysIndex].mNextPhysIndex = physIndex;
		psi.mPrevPhysIndex = lastPhysIndex;
		psi.mNextPhysIndex = vsi.mFirstPhysSector;
		mPhysSectors[vsi.mFirstPhysSector].mPrevPhysIndex = physIndex;
	}

	++vsi.mNumPhysSectors;

	if (allocImageSpace) {
		psi.mImageOffset = mImageFreeList.Allocate(psi.mImageSize, mImage);

		if (psi.mImageSize > 0) {
			void *sectorBuf = &mImage[psi.mImageOffset];
			memset(sectorBuf, 0, psi.mImageSize);

			if (optData && dataLen > 0) {
				memcpy(sectorBuf, optData, std::min<size_t>(psi.mImageSize, dataLen));
			}
		}
	}

	mbDirty = true;
	mbDiskFormatDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();

	NotifyDiskEdit(ATDiskEditEvent::PhysSectorAdded, virtIndex, physIndex);

	return physIndex;
}

void ATDiskImage::RemovePhysicalSector(uint32 physIndex) {
	if (physIndex >= mPhysSectors.size()) {
		VDFAIL("Invalid physical sector index.");
		return;
	}

	auto& psi = mPhysSectors[physIndex];

	if (psi.mVirtIndex == UINT32_MAX) {
		VDFAIL("Attempt to free already freed physical sector.");
		return;
	}

	auto& vsi = mVirtSectors[psi.mVirtIndex];
	if (vsi.mNumPhysSectors == 0) {
		VDFAIL("Corrupted physical sector chain detected.");
		return;
	}

	NotifyDiskEdit(ATDiskEditEvent::PhysSectorRemoving, psi.mVirtIndex, physIndex);

	mFreePhysSectors.push_back(physIndex);

	if (!--vsi.mNumPhysSectors) {
		vsi.mFirstPhysSector = 0;
	} else {
		PhysSectorInfo& psiPrev = mPhysSectors[psi.mPrevPhysIndex];
		PhysSectorInfo& psiNext = mPhysSectors[psi.mNextPhysIndex];

		psiPrev.mNextPhysIndex = psi.mNextPhysIndex;
		psiNext.mPrevPhysIndex = psi.mPrevPhysIndex;

		if (vsi.mFirstPhysSector == physIndex)
			vsi.mFirstPhysSector = psi.mNextPhysIndex;
	}

	psi.mPrevPhysIndex = UINT32_MAX;
	psi.mNextPhysIndex = UINT32_MAX;
	psi.mVirtIndex = UINT32_MAX;

	if (psi.mImageSize) {
		mImageFreeList.Free(psi.mImageOffset, psi.mImageSize, mImage);
		psi.mImageSize = 0;
	}

	psi.mImageOffset = 0;

	mbDirty = true;
	mbDiskFormatDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();
}

void ATDiskImage::RemoveAllPhysicalSectorsForVirtualSector(uint32 virtIndex) {
	if (virtIndex >= mVirtSectors.size()) {
		VDFAIL("Invalid virtual sector index.");
		return;
	}

	auto& vsi = mVirtSectors[virtIndex];

	while(vsi.mNumPhysSectors)
		RemovePhysicalSector(vsi.mFirstPhysSector);
}

void ATDiskImage::UpdatePhysicalSector(uint32 physIndex, const ATDiskPhysicalSectorInfo& info) {
	if (physIndex >= mPhysSectors.size()) {
		VDFAIL("Invalid physical sector index.");
		return;
	}

	auto& psi = mPhysSectors[physIndex];

	// Check if the physical size has changed.
	if (psi.mPhysicalSize != info.mPhysicalSize) {
		psi.mPhysicalSize = info.mPhysicalSize;

		// mark the sector and disk format as dirty
		psi.mbDirty = true;
		mbDirty = true;
		mbDiskFormatDirty = true;
	}

	// Check if the image size has changed.
	if (psi.mImageSize != info.mImageSize) {
		// check if we are shrinking or expanding the sector relative to its
		// _image_ size
		if (psi.mImageSize > info.mImageSize) {
			// shrinking -- just free the extra image space if it exists
			mImageFreeList.Free(psi.mImageOffset + info.mImageSize, psi.mImageSize - info.mImageSize, mImage);

			// clear the image offset if there is no sector data (possible with
			// address CRC errors)
			if (!info.mImageSize)
				psi.mImageOffset = 0;
		} else if (psi.mImageSize < info.mImageSize) {
			// expanding -- copy out the sector data
			vdfastvector<uint8> sectorData;

			if (psi.mImageSize)
				sectorData.assign(mImage.begin() + psi.mImageOffset, mImage.begin() + psi.mImageOffset + psi.mImageSize);

			// free the old sector image space
			mImageFreeList.Free(psi.mImageOffset, psi.mImageSize, mImage);

			// allocate new sector image space
			psi.mImageOffset = mImageFreeList.Allocate(info.mImageSize, mImage);

			// clear new image space
			memset(&mImage[psi.mImageOffset], 0, info.mImageSize);

			// copy back existing image data
			if (!sectorData.empty())
				memcpy(&mImage[psi.mImageOffset], sectorData.data(), sectorData.size());
		}

		psi.mImageSize = info.mImageSize;

		// invalidate the disk offset
		psi.mDiskOffset = -1;

		// mark the sector and disk format as dirty
		psi.mbDirty = true;
		mbDirty = true;
		mbDiskFormatDirty = true;
	}

	const float rotPos = info.mRotPos - floorf(info.mRotPos);
	const sint16 weakOffset = std::max<sint16>(info.mWeakDataOffset, -1);

	// MERGE NOTE: metadata-only edits must be written by a full image save.
	// The sector-data fast path cannot update track headers or error metadata.
	if (psi.mbMFM != info.mbMFM || psi.mRotPos != rotPos ||
		psi.mFDCStatus != info.mFDCStatus || psi.mWeakDataOffset != weakOffset) {
		psi.mbMFM = info.mbMFM;
		psi.mRotPos = rotPos;
		psi.mFDCStatus = info.mFDCStatus;
		psi.mWeakDataOffset = weakOffset;
		psi.mbDirty = true;
		mbDirty = true;
		mbDiskFormatDirty = true;
	}
	if (mbDirty) {
		mImageFileCRC.reset();
		mImageFileSHA256.reset();
	}

	NotifyDiskEdit(ATDiskEditEvent::PhysSectorChanged, psi.mVirtIndex, physIndex);
}

void ATDiskImage::Resize(uint32 newSectors) {
	uint32 curSectors = (uint32)mVirtSectors.size();

	if (curSectors == newSectors)
		return;

	const uint32 newPhysStart = (uint32)mPhysSectors.size();

	// check if we're shrinking
	if (newSectors < curSectors) {
		// Mark the image dirty.
		mbDirty = true;
		mbDiskFormatDirty = true;
		mImageFileCRC.reset();
		mImageFileSHA256.reset();

		// Remove the extra virtual sectors.
		for(uint32 vsecCount = curSectors; vsecCount > newSectors; --vsecCount) {
			VirtSectorInfo& vsi = mVirtSectors.back();

			while(vsi.mNumPhysSectors)
				RemovePhysicalSector(vsi.mFirstPhysSector);

			mVirtSectors.pop_back();
		}

		// Image compaction is more tricky because sectors may overlap in the image. They
		// generally shouldn't, but we don't always do the full checking necessary at load
		// time to avoid this. Instead, we build a free list and compact by that. It's slower,
		// but safer.

		typedef std::pair<uint32, uint32> Span;
		vdvector<Span> imageSpans;

		// Extract spans from all remaining physical sectors.
		for(auto& ps : mPhysSectors) {
			if (ps.mImageSize)
				imageSpans.emplace_back(Span { ps.mImageOffset, ps.mImageOffset + ps.mImageSize });
		}

		// Sort spans by ascending starting range.
		std::sort(imageSpans.begin(), imageSpans.end(), [](const Span& a, const Span& b) { return a.first < b.first; });

		// Run through the list and collapse gaps, turning ranges into remapping pairs
		// as we go.
		uint32 srcLastStart = 0;
		uint32 srcLastEnd = 0;
		uint32 imageSizeDelta = 0;

		for(auto& span : imageSpans) {
			if (span.first > srcLastEnd) {
				// shift the previous block
				memmove(&mImage[srcLastStart - imageSizeDelta], &mImage[srcLastStart], srcLastEnd - srcLastStart);

				// accumulate the free space from the gap before this span
				imageSizeDelta += span.first - srcLastEnd;

				// start a new block with this span
				srcLastStart = span.first;
				srcLastEnd = span.second;
			} else if (span.second > srcLastEnd) {
				// overlapping or abutting block -- extend current block to span end
				srcLastEnd = span.second;
			}

			// remap this span by the current accumulated shift
			span.second = span.first - imageSizeDelta;
		}

		// shift the last block
		if (srcLastEnd > srcLastStart)
			memmove(&mImage[srcLastStart - imageSizeDelta], &mImage[srcLastStart], srcLastEnd - srcLastStart);

		// trim the image buffer; note that this won't actually release
		// memory, but it does prevent us from accumulating cruft on a later
		// extend
		mImage.resize(srcLastEnd - imageSizeDelta);

		// relocate all offsets
		for(auto& ps : mPhysSectors) {
			if (ps.mImageSize) {
				ps.mImageOffset = std::lower_bound(imageSpans.begin(), imageSpans.end(), ps.mImageOffset,
					[](const Span& a, uint32 b) { return a.first < b; })->second;
			} else {
				ps.mImageOffset = 0;
			}
		}
	} else {
		// We're growing. Extend the image first.
		const uint32 sectorsToAdd = newSectors - curSectors;
		const uint32 imageOffset = (uint32)mImage.size();

		mImage.resize(imageOffset + mSectorSize * sectorsToAdd, 0);
		
		// Add new virtual sectors.
		mVirtSectors.resize(newSectors);

		// Add new physical sectors.
		for(uint32 i = 0; i < sectorsToAdd; ++i) {
			ATDiskPhysicalSectorInfo ps;
			ps.mbDirty = true;
			ps.mDiskOffset = -1;
			ps.mFDCStatus = 0xFF;
			ps.mImageOffset = imageOffset + mSectorSize * i;
			ps.mRotPos = 0;
			ps.mImageSize = mSectorSize;
			ps.mPhysicalSize = mSectorSize;
			ps.mWeakDataOffset = -1;

			AddPhysicalSector(curSectors + i, ps, false, nullptr, 0);
		}

		ComputeGeometry();

		// Go back and give the new physical sectors some sort of sane
		// interleave.
		for(uint32 i = 0; i < sectorsToAdd; ++i) {
			auto& ps = mPhysSectors[newPhysStart + i];
			uint32 trackSec = (curSectors + i) % mGeometry.mSectorsPerTrack;

			if (trackSec & 1)
				trackSec += mGeometry.mSectorsPerTrack;

			trackSec >>= 1;

			ps.mRotPos = (float)trackSec / (float)mGeometry.mSectorsPerTrack;
		}

		// Mark the disk dirty.
		mbDirty = true;
		mbDiskFormatDirty = true;
		mImageFileCRC.reset();
		mImageFileSHA256.reset();
	}
}

void ATDiskImage::FormatTrack(uint32 vsIndexStart, uint32 vsCount, const ATDiskVirtualSectorInfo *vsecs, uint32 psCount, const ATDiskPhysicalSectorInfo *psecs, const uint8 *psecData) {
	if (vsCount == 0)
		return;

	if (mVirtSectors.size() < vsIndexStart + vsCount)
		mVirtSectors.resize(vsIndexStart + vsCount);

	// Delete all of the original sectors and add in the new physical sectors.
	for(uint32 i = 0; i < vsCount; ++i) {
		RemoveAllPhysicalSectorsForVirtualSector(vsIndexStart + i);

		const auto& srcVSec = vsecs[i];
		for(uint32 j = 0; j < srcVSec.mNumPhysSectors; ++j) {
			const auto& srcPSec = psecs[srcVSec.mFirstPhysSector + j];

			AddPhysicalSector(vsIndexStart + i, srcPSec, true, srcPSec.mImageSize ? psecData + srcPSec.mImageOffset : nullptr, srcPSec.mImageSize);
		}
	}

	mbDirty = true;
	mbDiskFormatDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();

	// if we overwrote track 0 / sector 1, force the disk geometry MFM flag.
	if (vsIndexStart == 0 && vsCount > 0) {
		const ATDiskVirtualSectorInfo& vsi0 = mVirtSectors[0];

		if (vsi0.mNumPhysSectors) {
			uint32 physIndex = vsi0.mFirstPhysSector;

			mGeometry.mbMFM = false;

			for(uint32 i=0; i<vsi0.mNumPhysSectors; ++i) {
				const auto& psi = mPhysSectors[physIndex];
				if (psi.mbMFM) {
					mGeometry.mbMFM = true;
					break;
				}

				physIndex = psi.mNextPhysIndex;
			}
		}
	}
}

void ATDiskImage::AddDiskEditHandler(const vdfunction<void(ATDiskEditEvent, uint32 /*vsec*/, uint32 /*psec*/)>* handler) {
	mDiskEditHandlers.Add(handler);
}

void ATDiskImage::RemoveDiskEditHandler(const vdfunction<void(ATDiskEditEvent, uint32 /*vsec*/, uint32 /*psec*/)>* handler) {
	mDiskEditHandlers.Remove(handler);
}

bool ATDiskImage::IsSafeToReinterleave() const {
	for(const ATDiskVirtualSectorInfo& vsi : mVirtSectors) {
		if (vsi.mNumPhysSectors > 1)
			return false;
	}

	return true;
}

void ATDiskImage::Reinterleave(ATDiskInterleave interleave) {
	const auto interleaveFn = ATDiskGetInterleaveFn(interleave, mGeometry);
	uint32 vsIndex = 0;

	for(const ATDiskVirtualSectorInfo& vsi : mVirtSectors) {
		const uint32 n = vsi.mNumPhysSectors;

		if (n) {
			uint32 psec = vsi.mFirstPhysSector;
			float pos = interleaveFn(vsIndex);
			float posInc = 1.0f / (float)n;

			for(uint32 i=0; i<n; ++i) {
				mPhysSectors[psec].mRotPos = pos - floorf(pos);
				pos += posInc;

				psec = mPhysSectors[psec].mNextPhysIndex;
			}
		}

		++vsIndex;
	}

	mbDirty = true;
	mImageFileCRC.reset();
	mImageFileSHA256.reset();
}

void ATDiskImage::ComputeGeometry() {
	uint32 sectorCount = (uint32)mVirtSectors.size();

	mGeometry = ATDiskCreateDefaultGeometry(sectorCount, mSectorSize, mBootSectorCount);
}

void ATDiskImage::SaveATR(IVDRandomAccessStream& fs, PhysSectors& phySecs) {
	VDBufferedWriteStream f(&fs, 65536);

	// compute total sector sizes
	const uint32 numVsecs = (uint32)mVirtSectors.size();
	uint32 totalSize = mBootSectorCount * 128 + (std::max<uint32>(numVsecs, mBootSectorCount) - mBootSectorCount) * mSectorSize;

	// create ATR header
	uint8 header[16] = {0};
	uint32 paras = totalSize >> 4;
	VDWriteUnalignedLEU16(header+0, 0x0296);
	VDWriteUnalignedLEU16(header+2, (uint16)paras);
	VDWriteUnalignedLEU16(header+4, mSectorSize);
	header[6] = (uint8)(paras >> 16);

	f.Write(header, 16);

	uint32 diskOffset = 16;

	vdblock<char> sectorBuffer;

	for(uint32 vsIndex = 0; vsIndex < numVsecs; ++vsIndex) {
		const VirtSectorInfo& vsi = mVirtSectors[vsIndex];
		const uint32 writeSize = vsIndex < mBootSectorCount ? 128 : mSectorSize;

		if (vsi.mNumPhysSectors == 0) {
			sectorBuffer.clear();
			sectorBuffer.resize(writeSize, 0);

			f.Write(sectorBuffer.data(), writeSize);
			diskOffset += writeSize;
		} else {
			PhysSectorInfo& psi = phySecs[vsi.mFirstPhysSector];

			if (psi.mImageSize >= writeSize) {
				f.Write(&mImage[psi.mImageOffset], writeSize);
			} else {
				sectorBuffer.resize(writeSize);

				const uint32 copyLen = psi.mImageSize;
				if (copyLen)
					memcpy(sectorBuffer.data(), &mImage[psi.mImageOffset], copyLen);

				memset(sectorBuffer.data() + copyLen, 0, writeSize - copyLen);

				f.Write(sectorBuffer.data(), writeSize);
			}

			psi.mDiskOffset = diskOffset;
			psi.mImageSize = std::min<uint32>(psi.mImageSize, writeSize);
			diskOffset += writeSize;
		}
	}

	f.Flush();
}

void ATDiskImage::SaveXFD(IVDRandomAccessStream& fs, PhysSectors& phySecs) {
	VDBufferedWriteStream f(&fs, 65536);
	uint32 diskOffset = 0;

	vdblock<char> sectorBuffer(mSectorSize);

	for(const VirtSectorInfo& vsi : mVirtSectors) {
		if (vsi.mNumPhysSectors == 0) {
			memset(sectorBuffer.data(), 0, mSectorSize);

			f.Write(sectorBuffer.data(), mSectorSize);
		} else {
			PhysSectorInfo& psi = phySecs[vsi.mFirstPhysSector];

			// If we have a 128 byte boot sector on a double-density disk, we must pad
			// the sectors to 256 bytes.

			if (psi.mImageSize < mSectorSize) {
				const uint32 copyLen = std::min<uint32>(mSectorSize, psi.mImageSize);
				if (copyLen)
					memcpy(sectorBuffer.data(), &mImage[psi.mImageOffset], copyLen);

				if (copyLen < mSectorSize)
					memset(sectorBuffer.data() + copyLen, 0, mSectorSize - copyLen);

				f.Write(sectorBuffer.data(), mSectorSize);
			} else
				f.Write(&mImage[psi.mImageOffset], mSectorSize);

			psi.mDiskOffset = diskOffset;
			psi.mImageSize = std::min<uint32>(psi.mImageSize, mSectorSize);
		}

		diskOffset += mSectorSize;
	}

	f.Flush();
}

void ATDiskImage::SaveP2(IVDRandomAccessStream& f, PhysSectors& phySecs) {
	// select emulation mode and count physical sectors
	uint8 mode = 0x00;
	uint32 encodedSectorCount = 0;

	for(const VirtSectorInfo& vsi : mVirtSectors) {
		if (vsi.mNumPhysSectors > 1) {
			// select flip/flop if there are any phantom sectors
			mode = 0x02;
		}

		if (vsi.mNumPhysSectors == 0)
			++encodedSectorCount;
		else
			encodedSectorCount += vsi.mNumPhysSectors;
	}

	// write file header
	const uint32 numSectors = (uint32)mVirtSectors.size();
	uint8 header[16] = {0};

	VDWriteUnalignedBEU16(&header[0], encodedSectorCount);
	header[2] = (uint8)'P';
	header[3] = (uint8)'2';
	header[4] = mode;

	f.Write(header, 16);

	vdfastvector<uint8> phantomSectorCounts(numSectors, 0);
	vdfastvector<const PhysSectorInfo *> sectorOrdering(numSectors, nullptr);

	for(uint32 i=0; i<numSectors; ++i) {
		const VirtSectorInfo& vsi = mVirtSectors[i];

		if (!vsi.mNumPhysSectors)
			continue;

		uint32 physIndex = vsi.mFirstPhysSector;
		PhysSectorInfo *psi = &phySecs[physIndex];
		psi->mDiskOffset = 16 + 12 + (12+128) * i;
		sectorOrdering[i] = psi;
		phantomSectorCounts[i] = (uint8)(vsi.mNumPhysSectors - 1);

		for(uint32 j=1; j<vsi.mNumPhysSectors; ++j) {
			physIndex = psi->mNextPhysIndex;

			psi = &phySecs[physIndex];

			psi->mDiskOffset = 16 + 12 + (12+128) * (uint32)sectorOrdering.size();
			sectorOrdering.push_back(psi);
			phantomSectorCounts.push_back(0);
		}
	}

	// write sector headers
	struct PROSectorData {
		uint8 mStatus[5];
		uint8 mPhantomCount;
		uint8 mPhantoms[6];
		uint8 mData[128];
	} sectorData;

	// set time out
	sectorData.mStatus[2] = 0xE0;
	sectorData.mStatus[3] = 0x00;

	const uint32 totalSectors = (uint32)sectorOrdering.size();
	uint32 phantomIndex = 1;
	for(uint32 i=0; i<totalSectors; ++i) {
		const PhysSectorInfo *psi = sectorOrdering[i];
		memset(sectorData.mPhantoms, 0, sizeof sectorData.mPhantoms);

		// set drive and FDC status and copy sector data
		if (psi) {
			memset(sectorData.mData, 0, sizeof sectorData.mData);

			if (psi->mImageSize)
				memcpy(sectorData.mData, &mImage[psi->mImageOffset], std::min<size_t>(128, psi->mImageSize));

			sectorData.mStatus[1] = psi->mFDCStatus;
		} else {
			// missing sector data
			sectorData.mStatus[1] = 0xF7;
		}

		sectorData.mStatus[0] = (sectorData.mStatus[1] != 0xFF) ? 0x1C : 0x18;

		// compute checksum
		uint32 checkSum = sectorData.mStatus[0] + sectorData.mStatus[1] + sectorData.mStatus[2] + sectorData.mStatus[3];

		while(checkSum >= 0x100)
			checkSum = (checkSum & 0xFF) + (checkSum >> 8);

		sectorData.mStatus[4] = checkSum;
		sectorData.mPhantomCount = phantomSectorCounts[i];

		for(uint32 i = 1; i <= sectorData.mPhantomCount; ++i)
			sectorData.mPhantoms[i] = phantomIndex++;

		f.Write(&sectorData, sizeof sectorData);
	}
}

void ATDiskImage::SaveP3(IVDRandomAccessStream& f, PhysSectors& phySecs) {
	// select emulation mode
	uint8 mode = 0x00;
	uint32 encodedSectorCount = 0;

	for(const VirtSectorInfo& vsi : mVirtSectors) {
		if (vsi.mNumPhysSectors > 1) {
			// select flip/flop if there are any phantom sectors
			mode = 0x02;
		}

		if (vsi.mNumPhysSectors == 0)
			++encodedSectorCount;
		else
			encodedSectorCount += vsi.mNumPhysSectors;
	}

	// write file header
	const uint32 numSectors = (uint32)mVirtSectors.size();
	uint8 header[16] = {0};

	VDWriteUnalignedBEU16(&header[0], (uint16)encodedSectorCount);
	header[2] = (uint8)'P';
	header[3] = (uint8)'3';
	header[4] = mode;
	VDWriteUnalignedBEU16(&header[6], (uint16)numSectors);

	f.Write(header, 16);

	vdfastvector<uint8> phantomSectorCounts(numSectors, 0);
	vdfastvector<const PhysSectorInfo *> sectorOrdering(numSectors, nullptr);

	for(uint32 i=0; i<numSectors; ++i) {
		const VirtSectorInfo& vsi = mVirtSectors[i];

		if (!vsi.mNumPhysSectors)
			continue;

		PhysSectorInfo *psi = &phySecs[vsi.mFirstPhysSector];
		psi->mDiskOffset = 16 + 12 + (12+128) * i;
		sectorOrdering[i] = psi;
		phantomSectorCounts[i] = (uint8)(vsi.mNumPhysSectors - 1);

		for(uint32 j=1; j<vsi.mNumPhysSectors; ++j) {
			psi = &phySecs[psi->mNextPhysIndex];

			psi->mDiskOffset = 16 + 12 + (12+128) * (uint32)sectorOrdering.size();
			sectorOrdering.push_back(psi);
			phantomSectorCounts.push_back(0);
		}
	}

	// write sector headers
	struct PROSectorData {
		uint8 mStatus[5];
		uint8 mPhantomCount;
		uint8 mPhantoms[6];
		uint8 mData[128];
	} sectorData;

	// set time out
	sectorData.mStatus[2] = 0xE0;
	sectorData.mStatus[3] = 0x00;

	const uint32 totalSectors = (uint32)sectorOrdering.size();
	uint32 phantomIndex = 1;
	for(uint32 i=0; i<totalSectors; ++i) {
		const PhysSectorInfo *psi = sectorOrdering[i];
		memset(sectorData.mPhantoms, 0, sizeof sectorData.mPhantoms);

		// set drive and FDC status and copy sector data
		if (psi) {
			memset(sectorData.mData, 0, sizeof sectorData.mData);

			if (psi->mImageSize)
				memcpy(sectorData.mData, &mImage[psi->mImageOffset], std::min<size_t>(128, psi->mImageSize));

			sectorData.mStatus[1] = psi->mFDCStatus;
		} else {
			// missing sector data
			sectorData.mStatus[1] = 0xF7;
		}

		sectorData.mStatus[0] = (sectorData.mStatus[1] != 0xFF) ? 0x1C : 0x18;

		// compute checksum
		uint32 checkSum = sectorData.mStatus[0] + sectorData.mStatus[1] + sectorData.mStatus[2] + sectorData.mStatus[3];

		while(checkSum >= 0x100)
			checkSum = (checkSum & 0xFF) + (checkSum >> 8);

		sectorData.mStatus[4] = checkSum;
		sectorData.mPhantomCount = phantomSectorCounts[i];

		for(uint32 i = 1; i <= sectorData.mPhantomCount; ++i)
			sectorData.mPhantoms[i] = phantomIndex++;

		f.Write(&sectorData, sizeof sectorData);
	}
}

void ATDiskImage::SaveDCM(IVDRandomAccessStream& f, PhysSectors& phySecs) {
	uint8 packBuf[0x6200];
	uint32 packBufLevel = 0;

	// Initialize pass header at the base of the pack buffer
	packBuf[0] = 0xFA;		// single file

	if (mSectorSize == 128) {
		if (mVirtSectors.size() == 720)
			packBuf[1] = 0x80;	// pass 0, last pass, single density
		else
			packBuf[1] = 0xA0;	// pass 0, last pass, enhanced density
	} else {
		packBuf[1] = 0xC0;	// pass 0, last pass, double density
	}

	packBuf[2] = 0;
	packBuf[3] = 0;
	packBufLevel = 4;

	uint8 buf1[256] = {0};
	uint8 buf2[256];

	uint8 *prevBuf = buf1;
	uint8 *nextBuf = buf2;
	uint32 prevSector = 0;
	sint32 prevSectorFlagOffset = -1;

	uint8 rleBuf[512];

	const uint32 numSecs = (uint32)mVirtSectors.size();
	for(uint32 sector=1; sector<=numSecs; ++sector) {
		const VirtSectorInfo& vsi = mVirtSectors[sector - 1];

		// if there is no physical sector, consider it all zeroes and skip it
		if (!vsi.mNumPhysSectors)
			continue;

		PhysSectorInfo& psi = phySecs[vsi.mFirstPhysSector];

		// invalidate the image offset since DCMs cannot be rewritten in place
		psi.mDiskOffset = -1;

		// copy sector data into sector buffer, since we need to pad 128b
		// to 256b in DD mode
		const uint32 copyLen = std::min<uint32>(mSectorSize, psi.mImageSize);
		memcpy(nextBuf, &mImage[psi.mImageOffset], copyLen);
		memset(nextBuf + copyLen, 0, sizeof(buf2) - copyLen);

		// check for an all zero sector
		bool allZero = true;
		for(uint32 i=0; i<mSectorSize; ++i) {
			if (nextBuf[i]) {
				allZero = false;
				break;
			}
		}

		// if the sector is all zero, skip -- do not update prev/next buffers
		if (allZero)
			continue;

		// update header if this is the first sector in the pass
		if (prevSectorFlagOffset < 0)
			VDWriteUnalignedLEU16(&packBuf[2], sector);

		uint32 packBufSectorStart = packBufLevel;

		// compute common prefix
		uint32 prefixLen = 0;
		while(prefixLen < mSectorSize && prevBuf[prefixLen] == nextBuf[prefixLen])
			++prefixLen;

		// check if the entire sector is the same as prev
		if (prefixLen == mSectorSize) {
			// repeat last sector
			packBuf[packBufLevel++] = 0x46;
		} else {
			// compute common suffix
			uint32 suffixLen = 0;
			while(suffixLen < mSectorSize && prevBuf[mSectorSize - 1 - suffixLen] == nextBuf[mSectorSize - 1 - suffixLen])
				++suffixLen;

			// attempt RLE compression
			uint32 runStart = 0;
			uint32 rleLen = 0;

			while(runStart < mSectorSize) {
				VDASSERT(rleLen <= sizeof(rleBuf));
				// compute uncompressed length
				uint32 runEnd = runStart;
				for(;;) {
					// If we have three bytes or less, just include them in the current
					// uncompressed run and then exit.
					if (runEnd >= mSectorSize - 3) {
						runEnd = mSectorSize;
						break;
					}

					// Check if we can start a run.
					if (nextBuf[runEnd] == nextBuf[runEnd + 1]
						&& nextBuf[runEnd] == nextBuf[runEnd + 2])
					{
						// yes -- terminate the uncompressed run
						break;
					}

					// include this byte in the uncompressed run
					++runEnd;
				}

				// check if we are encoding a 256 byte uncompressed run -- this is
				// a special case that the encoding doesn't support. fortunately,
				// it's also suboptimal, so we should never use it.
				if (runStart == 0 && runEnd == 256) {
					// mark the RLE encoding as max sector size and bail
					rleLen = mSectorSize;
					break;
				}

				// copy uncompressed run to RLE buffer
				rleBuf[rleLen++] = runEnd;
				memcpy(&rleBuf[rleLen], &nextBuf[runStart], runEnd - runStart);
				rleLen += runEnd - runStart;

				// check if we're done
				if (runEnd >= mSectorSize)
					break;

				// begin encoding RLE segment
				const uint8 runVal = nextBuf[runEnd];
				runStart = runEnd;
			
				do {
					++runEnd;
				} while(runEnd < mSectorSize && nextBuf[runEnd] == runVal);

				// write compressed run
				rleBuf[rleLen++] = runEnd;
				rleBuf[rleLen++] = runVal;

				// loop back for next uncompressed run
				runStart = runEnd;
			}

			// compare sizes
			const uint32 prefixEncodingSize = prefixLen > 1 ? mSectorSize - prefixLen + 1 : ~(uint32)0;
			const uint32 suffixEncodingSize = suffixLen > 1 ? mSectorSize - suffixLen + 1 : ~(uint32)0;

			// pick smallest encoding -- note that RLE is set up to win
			// over prefix/suffix whenever none are advantageous
			if (rleLen < prefixEncodingSize && rleLen < suffixEncodingSize) {
				if (rleLen >= mSectorSize) {
					// write uncompressed sector
					packBuf[packBufLevel++] = 0x47;
					memcpy(&packBuf[packBufLevel], nextBuf, mSectorSize);
					packBufLevel += mSectorSize;
				} else {
					// write RLE sector
					packBuf[packBufLevel++] = 0x43;
					memcpy(&packBuf[packBufLevel], rleBuf, rleLen);
					packBufLevel += rleLen;
				}
			} else if (prefixEncodingSize < suffixEncodingSize) {
				// write modify end
				packBuf[packBufLevel++] = 0x44;
				packBuf[packBufLevel++] = prefixLen;
				memcpy(&packBuf[packBufLevel], nextBuf + prefixLen, mSectorSize - prefixLen);
				packBufLevel += mSectorSize - (uint8)prefixLen;
			} else {
				// write modify begin
				packBuf[packBufLevel++] = 0x41;
				packBuf[packBufLevel++] = (uint8)(mSectorSize - 1 - suffixLen);

				for(uint32 i = mSectorSize - suffixLen; i; --i)
					packBuf[packBufLevel++] = nextBuf[i - 1];
			}
		}

		// check if the pack buffer is full -- must not exceed 0x6000 bytes
		if (packBufLevel >= 0x5FFF) {
			// set sequential flag on last sector
			if (prevSectorFlagOffset >= 0)
				packBuf[prevSectorFlagOffset] |= 0x80;

			// temporarily clear the final pass flag in the header
			packBuf[1] &= 0x7F;

			// write out the previous pass, NOT including this sector
			f.Write(packBuf, packBufSectorStart);

			// write out pass end
			const uint8 passEnd = 0x45;
			f.Write(&passEnd, 1);

			// move new data down
			uint32_t newDataLen = packBufLevel - packBufSectorStart;
			memmove(&packBuf[4], &packBuf[packBufSectorStart], newDataLen);
			packBufLevel = 4 + newDataLen;

			// set final pass flag again and increment pass number
			packBuf[1] = ((packBuf[1] + 1) & 0x1F) + (packBuf[1] & 0x60) + 0x80;

			// update header starting sector
			VDWriteUnalignedLEU16(&packBuf[2], sector);

			prevSectorFlagOffset = 4;
		} else {
			// pack buffer not full -- set the previous sector pointer
			if (prevSectorFlagOffset >= 0) {
				if (prevSector + 1 == sector) {
					// set sequential flag on previous sector
					packBuf[prevSectorFlagOffset] |= 0x80;
				} else {
					// insert new sector number
					memmove(&packBuf[packBufSectorStart + 2], &packBuf[packBufSectorStart], packBufLevel - packBufSectorStart);
					VDWriteUnalignedLEU16(&packBuf[packBufSectorStart], sector);
					packBufLevel += 2;
					packBufSectorStart += 2;
				}
			}

			prevSectorFlagOffset = packBufSectorStart;
		}

		// swap the sector buffers and go on
		std::swap(nextBuf, prevBuf);
		prevSector = sector;
	}

	// terminate last sector number
	if (prevSectorFlagOffset >= 0)
		packBuf[prevSectorFlagOffset] |= 0x80;

	// write out final pass
	f.Write(packBuf, packBufLevel);
	const uint8 passEnd = 0x45;
	f.Write(&passEnd, 1);
}

void ATDiskImage::SaveATX(IVDRandomAccessStream& fs, PhysSectors& phySecs) {
	VDBufferedWriteStream f(&fs, 65536);

	// scan all physical sectors and find highest FM and MFM vsecs
	const uint32 totalVsecs = (uint32)mVirtSectors.size();
	uint32 vsecLimitFM = 0;
	uint32 vsecLimitMFM = 0;

	// allow down to 9 spt for 9 x 512 format, otherwise default to 18
	uint32 mfmSectorsPerTrack = mGeometry.mSectorsPerTrack < 9 ? 18 : mGeometry.mSectorsPerTrack;

	for(uint32 i = 0; i < totalVsecs; ++i) {
		const VirtSectorInfo& vsi = mVirtSectors[i];

		uint32 physIndex = vsi.mFirstPhysSector;

		for(uint32 j = 0; j < vsi.mNumPhysSectors; ++j) {
			const PhysSectorInfo& psi = phySecs[physIndex];

			if (psi.mbMFM)
				vsecLimitMFM = i + 1;
			else
				vsecLimitFM = i + 1;

			physIndex = psi.mNextPhysIndex;
		}
	}

	// compute track count -- we compute both FM and MFM track counts specifically
	// to support mixing different tracks on the same disk
	const uint32 numTracksFM = (vsecLimitFM + 17) / 18;
	const uint32 numTracksMFM = (vsecLimitMFM + mfmSectorsPerTrack - 1) / mfmSectorsPerTrack;
	const uint32 numTracks = std::max<uint32>(numTracksFM, numTracksMFM);

	// set up and write provisional header
	ATXHeader hdr = {};
	memcpy(hdr.mSignature, "AT8X", 4);
	hdr.mVersionMajor = 1;
	hdr.mVersionMinor = 1;
	memcpy(&hdr.mCreator, "AT", 2);
	hdr.mTrackDataOffset = 48;

	// set density according to the declared geometry
	if (mGeometry.mSectorSize >= 256)
		hdr.mDensity = kATXDensity_DD;
	else if (mGeometry.mbMFM)
		hdr.mDensity = kATXDensity_ED;
	else
		hdr.mDensity = kATXDensity_SD;

	f.Write(&hdr, sizeof hdr);

	// determine the default sector size for tracks -- use 128 if full sector support is disabled, otherwise
	// use the main sector size in the geometry
	uint32 defaultSectorSize = 128;

	if (g_ATCVImageDiskATXFullSectorsEnabled)
		defaultSectorSize = mGeometry.mSectorSize;

	// write one track at a time
	const uint32 numSectors = (uint32)mVirtSectors.size();
	uint32 numSides = 1;

	char zerobuf[1024] = {0};

	vdfastvector<ATXSectorHeader> sechdrs;
	vdfastvector<ATXTrackChunkHeader> xhdrs;
	vdfastvector<PhysSectorInfo *> psecs;
	vdfastvector<uint32> writeSizes;
	vdfastvector<int> secorder;
	for(uint32 track = 0; track < numTracks; ++track) {
		for(uint32 side = 0; side < numSides; ++side) {
			sechdrs.clear();
			xhdrs.clear();
			psecs.clear();
			writeSizes.clear();

			// if there are any ED sectors, try to form an ED track first, otherwise use SD
			bool isTrackMFM = true;
			bool trackHasLongStoredSectors = false;

			for(int type=0; type<2; ++type) {
				const uint32 vsecsPerTrack = type ? 18 : mfmSectorsPerTrack;
				bool hasLongStoredSectors = false;

				uint32 vsecIndex = (side ? (numTracks * 2 - 1) - track : track) * vsecsPerTrack;
				if (vsecIndex < numSectors) {
					uint32 vsecCount = std::min<uint32>(numSectors - vsecIndex, vsecsPerTrack);

					// prescan the track
					for(uint32 i = 0; i < vsecCount; ++i) {
						const VirtSectorInfo& vsi = mVirtSectors[vsecIndex + i];

						uint32 physIndex = vsi.mFirstPhysSector;
						for(uint32 j = 0; j < vsi.mNumPhysSectors; ++j) {
							PhysSectorInfo& psi = phySecs[physIndex];
							physIndex = psi.mNextPhysIndex;

							if (psi.mbMFM != isTrackMFM)
								continue;

							if (psi.mPhysicalSize > defaultSectorSize)
								hasLongStoredSectors = true;
						}
					}

					// force full long sectors off if not enabled
					if (!g_ATCVImageDiskATXFullSectorsEnabled)
						hasLongStoredSectors = false;

					for(uint32 i = 0; i < vsecCount; ++i) {
						const VirtSectorInfo& vsi = mVirtSectors[vsecIndex + i];

						uint32 physIndex = vsi.mFirstPhysSector;
						for(uint32 j = 0; j < vsi.mNumPhysSectors; ++j) {
							PhysSectorInfo& psi = phySecs[physIndex];
							physIndex = psi.mNextPhysIndex;

							if (psi.mbMFM != isTrackMFM)
								continue;

							ATXSectorHeader& sechdr = sechdrs.push_back();

							sechdr.mIndex = side ? vsecCount - i : i + 1;
							sechdr.mFDCStatus = ~psi.mFDCStatus & 0x3F;
							sechdr.mTimingOffset = (uint32)((psi.mRotPos - floorf(psi.mRotPos)) * kBitsPerTrackFM);
							if (sechdr.mTimingOffset >= kBitsPerTrackFM)
								sechdr.mTimingOffset -= kBitsPerTrackFM;

							if (psi.mWeakDataOffset >= 0) {
								sechdr.mFDCStatus |= 0x40;

								ATXTrackChunkHeader& xhdr = xhdrs.push_back();

								xhdr.mSize = sizeof(xhdr);
								xhdr.mType = xhdr.kTypeWeakBits;
								xhdr.mNum = (uint8)(sechdrs.size() - 1);
								xhdr.mData = (uint16)psi.mWeakDataOffset;
							}

							// if the physical sector size is different than the default size,
							// write an extended sector header entry so the real size is captured
							if (psi.mPhysicalSize && psi.mPhysicalSize != defaultSectorSize) {
								ATXTrackChunkHeader& xhdr = xhdrs.push_back();

								xhdr.mSize = sizeof(xhdr);
								xhdr.mType = xhdr.kTypeExtSectorHeader;
								xhdr.mNum = (uint8)(sechdrs.size() - 1);
								xhdr.mData = psi.mPhysicalSize > 512 ? 3 : psi.mPhysicalSize > 256 ? 2 : psi.mPhysicalSize > 128 ? 1 : 0;
							}

							psecs.push_back(&psi);
						}
					}
				}

				if (!psecs.empty()) {
					trackHasLongStoredSectors = hasLongStoredSectors;
					break;
				}

				isTrackMFM = false;
			}

			// resort physical sectors by disk position
			const uint32 psecCount = (uint32)sechdrs.size();
			secorder.resize(psecCount);
			for(uint32 i = 0; i < psecCount; ++i)
				secorder[i] = i;

			std::sort(secorder.begin(), secorder.end(),
				[&](int x, int y) {
					return sechdrs[x].mTimingOffset < sechdrs[y].mTimingOffset;
				}
			);

			// assign data offsets in ascending position order
			const uint32 preDataSize = sizeof(ATXTrackHeader) + sizeof(ATXTrackChunkHeader) + sizeof(ATXSectorHeader)*psecCount + sizeof(ATXTrackChunkHeader);
			uint32 dataOffset = preDataSize;

			writeSizes.resize(psecCount);

			for(uint32 i = 0; i < psecCount; ++i) {
				ATXSectorHeader& secHdr = sechdrs[secorder[i]];
				const PhysSectorInfo& psi = *psecs[secorder[i]];
				const uint32 writeSize = secHdr.mFDCStatus & 0x10 ? 0 : trackHasLongStoredSectors ? std::max<uint32>(defaultSectorSize, std::min<uint32>(1024, psi.mPhysicalSize)) : defaultSectorSize;

				secHdr.mDataOffset = dataOffset;
				writeSizes[i] = writeSize;
				dataOffset += writeSize;
			}

			// write track header
			const sint32 trackChunkBase = (sint32)f.Pos();

			ATXTrackHeader trkhdr = {0};
			trkhdr.mSize = dataOffset + sizeof(ATXTrackChunkHeader) * ((uint32)xhdrs.size() + 1);
			trkhdr.mType = 0;
			trkhdr.mTrackNum = track;
			trkhdr.mSide = side;
			trkhdr.mNumSectors = psecCount;
			trkhdr.mDefSectSize = defaultSectorSize > 512 ? 3 : defaultSectorSize > 256 ? 2 : defaultSectorSize > 128 ? 1 : 0;
			trkhdr.mDataOffset = sizeof(ATXTrackHeader);
			trkhdr.mFlags = isTrackMFM ? ATXTrackHeader::kFlag_MFM : 0;

			if (trackHasLongStoredSectors)
				trkhdr.mFlags |= ATXTrackHeader::kFlag_FullSects;

			f.Write(&trkhdr, sizeof trkhdr);

			// write sector list header
			ATXTrackChunkHeader slhdr = {0};
			slhdr.mSize = sizeof(ATXTrackChunkHeader) + sizeof(ATXSectorHeader) * psecCount;
			slhdr.mType = 1;

			f.Write(&slhdr, sizeof slhdr);

			// write sector list
			for(uint32 i = 0; i < psecCount; ++i) {
				f.Write(&sechdrs[secorder[i]], sizeof(ATXSectorHeader));
			}

			// write sector data header
			ATXTrackChunkHeader sdhdr = {0};
			sdhdr.mSize = sizeof(ATXTrackChunkHeader) + (dataOffset - preDataSize);
			sdhdr.mType = ATXTrackChunkHeader::kTypeSectorData;

			f.Write(&sdhdr, sizeof sdhdr);

			// write out physical sectors
			for(uint32 i = 0; i < psecCount; ++i) {
				const ATXSectorHeader& sechdr = sechdrs[secorder[i]];
				PhysSectorInfo& psi = *psecs[secorder[i]];

				psi.mDiskOffset = trackChunkBase + sechdr.mDataOffset;

				// if the sector has a missing data field, we don't write any data
				// for it -- but if the sector did have data associated with it, we
				// need to nuke it
				if (psi.mFDCStatus & 0x10) {
					const uint32 writeSize = writeSizes[i];

					if (psi.mImageSize < writeSize) {
						f.Write(&mImage[psi.mImageOffset], psi.mImageSize);
						f.Write(zerobuf, writeSize - psi.mImageSize);
					} else {
						f.Write(&mImage[psi.mImageOffset], writeSize);

						if (psi.mImageSize > writeSize)
							psi.mImageSize = writeSize;
					}
				} else
					psi.mImageSize = 0;
			}

			// write extra sector data
			if (!xhdrs.empty()) {
				// adjust indices for sorting
				for(auto& xhdr : xhdrs) {
					auto it = std::find(secorder.begin(), secorder.end(), xhdr.mNum);

					VDASSERT(it != secorder.end());
					xhdr.mNum = (uint8)(it - secorder.begin());
				}

				f.Write(xhdrs.data(), (uint32)xhdrs.size() * sizeof(xhdrs[0]));
			}

			// write sentinel
			ATXTrackChunkHeader endhdr = {0};
			f.Write(&endhdr, sizeof endhdr);
		}
	}

	// backpatch size
	hdr.mTotalSize = (uint32)f.Pos();

	f.Seek(0);
	f.Write(&hdr, sizeof hdr);
	f.Flush();
}

void ATDiskImage::ClearSectorsAndFreeList() {
	mVirtSectors.clear();
	mPhysSectors.clear();
	mFreePhysSectors.clear();
	mImageFreeList.Clear();
}

void ATDiskImage::NotifyDiskEdit(ATDiskEditEvent event, uint32 virtIndex, uint32 physIndex) {
	mDiskEditHandlers.NotifyAllDirect(
		[=](const DiskEditHandler *handler) {
			(*handler)(event, virtIndex, physIndex);
		}
	);
}

///////////////////////////////////////////////////////////////////////////

void ATLoadDiskImage(const wchar_t *path, IATDiskImage **ppImage) {
	vdrefptr<ATDiskImage> diskImage(new ATDiskImage);

	diskImage->Load(path);

	*ppImage = diskImage.release();
}

void ATLoadDiskImage(const wchar_t *origPath, const wchar_t *imagePath, bool writableSourceType, IVDRandomAccessStream& stream, IATDiskImage **ppImage) {
	vdrefptr<ATDiskImage> diskImage(new ATDiskImage);

	diskImage->Load(origPath, imagePath, writableSourceType, stream);

	*ppImage = diskImage.release();
}

void ATCreateDiskImage(uint32 sectorCount, uint32 bootSectorCount, uint32 sectorSize, IATDiskImage **ppImage) {
	vdrefptr<ATDiskImage> diskImage(new ATDiskImage);

	diskImage->Init(sectorCount, bootSectorCount, sectorSize);

	*ppImage = diskImage.release();
}

void ATCreateDiskImage(const ATDiskGeometryInfo& geometry, IATDiskImage **ppImage) {
	vdrefptr<ATDiskImage> diskImage(new ATDiskImage);

	diskImage->Init(geometry);

	*ppImage = diskImage.release();
}

void ATDiskConvertGeometryToPERCOM(uint8 percom[12], const ATDiskGeometryInfo& geom) {
	// track count
	percom[0] = (uint8)geom.mTrackCount;

	// step rate
	percom[1] = 0x01;

	// sectors per track
	percom[2] = (uint8)(geom.mSectorsPerTrack >> 8);
	percom[3] = (uint8)(geom.mSectorsPerTrack);

	// sides minus one
	percom[4] = geom.mSideCount - 1;

	// record method
	percom[5] = geom.mbMFM ? 4 : 0;

	// bytes per sector
	percom[6] = (uint8)(geom.mSectorSize >> 8);
	percom[7] = (uint8)geom.mSectorSize;

	// drive online
	percom[8] = 0xFF;

	// unused
	percom[9] = 0;
	percom[10] = 0;
	percom[11] = 0;
}

void ATDiskConvertPERCOMToGeometry(ATDiskGeometryInfo& geom, const uint8 percom[12]) {
	geom.mTrackCount = percom[0];
	geom.mSectorSize = VDReadUnalignedBEU16(&percom[6]);
	geom.mSectorsPerTrack = VDReadUnalignedBEU16(&percom[2]);
	geom.mSideCount = percom[4] + 1;
	geom.mbMFM = (percom[5] & 4) != 0;
	geom.mBootSectorCount = geom.mSectorSize < 512 ? 3 : 0;
	geom.mTotalSectorCount = geom.mSectorsPerTrack * geom.mSideCount * geom.mTrackCount;
}

ATDiskInterleave ATDiskGetDefaultInterleave(const ATDiskGeometryInfo& info) {
	if (info.mSectorSize >= 512)
		return kATDiskInterleave_1_1;

	if (info.mbHighDensity) {
		// 8" format
		if (info.mSectorSize >= 256)
			return kATDiskInterleave_DD26_23_1;
		else
			return kATDiskInterleave_SD26_14_1;
	} else {
		// 5.25" format
		if (info.mSectorSize >= 256)
			return kATDiskInterleave_DD_15_1;
		else if (info.mSectorsPerTrack >= 26)
			return kATDiskInterleave_ED_13_1;
		else
			return kATDiskInterleave_SD_9_1;
	}
}

constexpr ATDiskGeometryInfo ATDiskCreateDefaultGeometryCx(uint32 sectorCount, uint32 sectorSize, uint32 bootSectorCount) {
	ATDiskGeometryInfo geom {};

	geom.mTrackCount = 1;
	geom.mSideCount = 1;
	geom.mbMFM = (sectorSize > 128);
	geom.mbHighDensity = false;
	geom.mSectorsPerTrack = sectorCount;
	geom.mBootSectorCount = bootSectorCount;
	geom.mSectorSize = sectorSize;
	geom.mTotalSectorCount = sectorCount;

	if (geom.mSectorSize == 128) {
		if (geom.mTotalSectorCount <= 720) {
			// 5.25" single density: 40 tracks, 26 sectors per track
			geom.mSectorsPerTrack = 18;
			geom.mSideCount = 1;
		} else if (geom.mTotalSectorCount <= 1080) {
			// 5.25" enhanced density: 40 tracks, 26 sectors per track
			geom.mSectorsPerTrack = 26;
			geom.mSideCount = 1;
			geom.mbMFM = true;		// special case for enhanced density
		} else if (geom.mTotalSectorCount == 2002) {
			// 8" 77 tracks, single sided, 26 sectors per track
			geom.mSectorsPerTrack = 26;
			geom.mSideCount = 1;
			geom.mbHighDensity = true;
		} else if (geom.mTotalSectorCount == 4004) {
			// 8" 77 tracks, double sided, 26 sectors per track
			geom.mSectorsPerTrack = 26;
			geom.mSideCount = 2;
			geom.mbHighDensity = true;
		} else if (geom.mTotalSectorCount <= 1440) {
			// 5.25" single density: 40/80 tracks, double sided, 26 sectors per track
			geom.mSectorsPerTrack = 18;
			geom.mSideCount = 2;
		}
	} else if (geom.mSectorSize == 256) {
		geom.mbMFM = true;

		if (geom.mTotalSectorCount <= 720) {
			// 5.25" double density: 40 tracks, 18 sectors per track
			geom.mSectorsPerTrack = 18;
			geom.mSideCount = 1;
		} else if (geom.mTotalSectorCount <= 1440) {
			// 5.25" double density: 40 tracks, double sided, 18 sectors per track
			// Unfortunately this is ambiguous with 3.5" double density, single sided 80 track....
			geom.mSectorsPerTrack = 18;
			geom.mSideCount = 2;
		} else if (geom.mTotalSectorCount == 2002) {
			// 8" 77 tracks, single sided, 26 sectors per track
			geom.mSectorsPerTrack = 26;
			geom.mSideCount = 1;
			geom.mbHighDensity = true;
		} else if (geom.mTotalSectorCount == 4004) {
			// 8" 77 tracks, double sided, 26 sectors per track
			geom.mSectorsPerTrack = 26;
			geom.mSideCount = 2;
			geom.mbHighDensity = true;
		} else if (geom.mTotalSectorCount <= 2880) {
			// 5.25" double density: 80 tracks, double sided, 18 sectors per track
			// 3.5" double density: 80 tracks, double sided, 18 sectors per track
			geom.mSectorsPerTrack = 18;
			geom.mSideCount = 2;
		} else if (geom.mTotalSectorCount <= 4640) {
			// 5.25" 80 tracks, double sided, 29 sectors per track (Black Box 5.25" HD)
			geom.mSectorsPerTrack = 29;
			geom.mSideCount = 2;
			geom.mbHighDensity = true;
		} else if (geom.mTotalSectorCount <= 5760) {
			// 3.5" 80 tracks, double sided, 36 sectors per track (Black Box 3.5" HD)
			geom.mSectorsPerTrack = 36;
			geom.mSideCount = 2;
			geom.mbHighDensity = true;
		}
	} else if (geom.mSectorSize == 512) {
		geom.mbMFM = true;

		// Specific PC geometries we want to support:
		//
		//  320		5.25" 8 sectors/track, 40 tracks (160K)
		//  360		5.25" 9 sectors/track, 40 tracks (180K)
		//  720		5.25" 9 sectors/track, 40 tracks double-sided (360K)
		// 1440		3.5" 9 sectors/track, 80 tracks double-sided (720K)
		// 2400		5.25" 15 sectors/track, 80 tracks double-sided high density (1.2M)
		// 2880		3.5" 18 sectors/track, 80 tracks double-sided high density (1.44M)

		if (geom.mTotalSectorCount <= 2880) {
			if (geom.mTotalSectorCount <= 320)
				geom.mSectorsPerTrack = 8;
			else if (geom.mTotalSectorCount <= 360)
				geom.mSectorsPerTrack = 9;
			else {
				geom.mSideCount = 2;
					
				if (geom.mTotalSectorCount <= 1440)
					geom.mSectorsPerTrack = 9;
				else {
					geom.mbHighDensity = true;

					if (geom.mTotalSectorCount <= 2400)
						geom.mSectorsPerTrack = 15;
					else
						geom.mSectorsPerTrack = 18;
				}
			}
		}
	}

	if (geom.mSectorsPerTrack > 0) {
		geom.mTrackCount = (geom.mTotalSectorCount + geom.mSectorsPerTrack - 1) / geom.mSectorsPerTrack;

		if (geom.mSideCount > 1)
			geom.mTrackCount = (geom.mTrackCount + 1) >> 1;

		if (geom.mSectorsPerTrack < geom.mTotalSectorCount && geom.mTrackCount < 40)
			geom.mTrackCount = 40;
	}

	return geom;
}

// validate common geometries
namespace {
	constexpr bool ATDiskValidateDefaultGeometry(const ATDiskGeometryInfo& info, uint32 tracks, uint32 sides, uint32 spt, uint32 sectorSize, bool mfm, bool hd) {
		return info.mTrackCount == tracks
			&& info.mSideCount == sides
			&& info.mSectorsPerTrack == spt
			&& info.mSectorSize == sectorSize
			&& info.mbMFM == mfm
			&& info.mbHighDensity == hd;
	}

	// short single density
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(500, 128, 3), 40, 1, 18, 128, false, false));

	// single density
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(720, 128, 3), 40, 1, 18, 128, false, false));

	// enhanced density
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(1040, 128, 3), 40, 1, 26, 128, true, false));

	// double density
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(720, 256, 3), 40, 1, 18, 256, true, false));

	// DSDD
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(1440, 256, 3), 40, 2, 18, 256, true, false));

	// DSDD80
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(2880, 256, 3), 80, 2, 18, 256, true, false));

	// 8" single density, single sided
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(2002, 128, 3), 77, 1, 26, 128, false, true));

	// 8" single density, double sided
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(4004, 128, 3), 77, 2, 26, 128, false, true));

	// 8" double density, single sided
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(2002, 256, 3), 77, 1, 26, 256, true, true));

	// 8" double density, double sided
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(4004, 256, 3), 77, 2, 26, 256, true, true));

	// hard disk
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(10000, 512, 0), 1, 1, 10000, 512, true, false));

	// PC 5.25" 160K
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(320, 512, 0), 40, 1, 8, 512, true, false));

	// PC 5.25" 180K
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(360, 512, 0), 40, 1, 9, 512, true, false));

	// PC 5.25" 360K
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(720, 512, 0), 40, 2, 9, 512, true, false));

	// PC 5.25" 1.2M HD
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(2400, 512, 0), 80, 2, 15, 512, true, true));

	// PC 3.5" 720K
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(1440, 512, 0), 80, 2, 9, 512, true, false));

	// PC 3.5" 1.44M HD
	static_assert(ATDiskValidateDefaultGeometry(ATDiskCreateDefaultGeometryCx(2880, 512, 0), 80, 2, 18, 512, true, true));
}

ATDiskGeometryInfo ATDiskCreateDefaultGeometry(uint32 sectorCount, uint32 sectorSize, uint32 bootSectorCount) {
	return ATDiskCreateDefaultGeometryCx(sectorCount, sectorSize, bootSectorCount);
}

vdfunction<float(uint32)> ATDiskGetInterleaveFn(ATDiskInterleave interleave, const ATDiskGeometryInfo& info) {
	// 810/1050/XF551 sector spacing: 11.072ms
	static constexpr float kTurnsPerSectorSD = 11.072f / (60000.0f / 288.0f);

	// 1050/XF551 sector spacing: 7.680ms
	static constexpr float kTurnsPerSectorED = 7.680f / (60000.0f / 288.0f);

	// XF551 sector spacing: 10.944ms
	static constexpr float kTurnsPerSectorDD = 10.944f / (60000.0f / 288.0f);

	// ATR8000 8" SD sector spacing: 10.944ms
	static constexpr float kTurnsPerSectorSD26 = 6.016f / (60000.0f / 360.0f);

	// ATR8000 8" DD sector spacing: 10.944ms
	static constexpr float kTurnsPerSectorDD26 = 5.936f / (60000.0f / 360.0f);

	if (interleave == kATDiskInterleave_Default)
		interleave = ATDiskGetDefaultInterleave(info);

	switch(interleave) {
		case kATDiskInterleave_Default:
		default:
			VDFAIL("Invalid interleave passed to ATDiskGetInterleaveFn().");
		case kATDiskInterleave_1_1:
			return [spt = (uint32)info.mSectorsPerTrack, secLen = 1.0f / (float)info.mSectorsPerTrack](uint32 secIdx) { return (float)(secIdx % spt) * secLen; };

		case kATDiskInterleave_SD_12_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_12_1[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_SD_9_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_9_1[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_SD_9_1_REV:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_9_1_REV[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_SD_5_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_5_1[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_SD_4_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_4_1[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_SD_2_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD_2_1[secIdx % 18] * kTurnsPerSectorSD; };

		case kATDiskInterleave_ED_13_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveED_13_1[secIdx % 26] * kTurnsPerSectorED; };

		case kATDiskInterleave_ED_12_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveED_12_1[secIdx % 26] * kTurnsPerSectorED; };

		case kATDiskInterleave_DD_16_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveDD_16_1[secIdx % 18] * kTurnsPerSectorDD; };

		case kATDiskInterleave_DD_15_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveDD_15_1[secIdx % 18] * kTurnsPerSectorDD; };

		case kATDiskInterleave_DD_9_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveDD_9_1[secIdx % 18] * kTurnsPerSectorDD; };

		case kATDiskInterleave_DD_7_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveDD_7_1[secIdx % 18] * kTurnsPerSectorDD; };

		case kATDiskInterleave_SD26_14_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveSD26_14_1[secIdx % 26] * kTurnsPerSectorSD26; };

		case kATDiskInterleave_DD26_23_1:
			return [](uint32 secIdx) { return (float)kTrackInterleaveDD26_23_1[secIdx % 26] * kTurnsPerSectorDD26; };
	}
}

void ATThrowDiskReadOnlyException() {
	throw MyError("Disk image is read-only.");
}

void ATThrowDiskUnsupportedOperation() {
	throw MyError("Operation is not supported on this disk.");
}
