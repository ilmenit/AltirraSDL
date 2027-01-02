//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2026 Avery Lee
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
#include <windows.h>
#include <at/atio/diskfs.h>
#include "disk.h"
#include "diskinterface.h"
#include "resource.h"
#include "uinewdisk.h"

int ATNewDiskDialog::sLastFormatTypeIndex = 1;
ATDiskFormatFileSystem ATNewDiskDialog::sLastDiskFFS;
uint32 ATNewDiskDialog::sLastSectorCount = 720;
uint32 ATNewDiskDialog::sLastBootSectorCount = 3;
uint32 ATNewDiskDialog::sLastSectorSize = 128;

const ATNewDiskDialog::FormatType ATNewDiskDialog::kFormatTypes[] = {
	{ 0, 0, L"Custom" },
	{ 128,  720, L"Single density (720 sectors, 128 bytes/sector)" },
	{ 128, 1040, L"Medium density (1040 sectors, 128 bytes/sector)" },
	{ 256,  720, L"Double density (720 sectors, 256 bytes/sector)" },
	{ 256, 1440, L"Double-sided DD (1440 sectors, 256 bytes/sector)" },
	{ 256, 2880, L"DSDD 80 tracks (2880 sectors, 256 bytes/sector)" },
	{ 128, 2002, L"8\" single-sided (2002 sectors, 128 bytes/sector)" },
	{ 128, 4004, L"8\" double-sided (4004 sectors, 128 bytes/sector)" },
	{ 256, 2002, L"8\" single-sided DD (2002 sectors, 256 bytes/sector)" },
	{ 256, 4004, L"8\" double-sided DD (4004 sectors, 256 bytes/sector)" },
};

ATNewDiskDialog::ATNewDiskDialog()
	: VDDialogFrameW32(IDD_CREATE_DISK)
	, mFormatTypeIndex(1)
	, mDiskFFS(kATDiskFFS_None)
	, mSectorCount(720)
	, mBootSectorCount(3)
	, mSectorSize(128)
{
}

ATNewDiskDialog::~ATNewDiskDialog() {
}

bool ATNewDiskDialog::OnLoaded() {
	mFormatTypeIndex = sLastFormatTypeIndex;
	mDiskFFS = sLastDiskFFS;
	mSectorCount = sLastSectorCount;
	mBootSectorCount = sLastBootSectorCount;
	mSectorSize = sLastSectorSize;

	for(const auto& formatType : kFormatTypes)
		CBAddString(IDC_FORMAT, formatType.mpTag);

	CBAddString(IDC_FILESYSTEM, L"None (unformatted)");
	CBAddString(IDC_FILESYSTEM, L"DOS 2.0/2.5");
	CBAddString(IDC_FILESYSTEM, L"DOS 1");
	CBAddString(IDC_FILESYSTEM, L"DOS 3");
	CBAddString(IDC_FILESYSTEM, L"MyDOS");
	CBAddString(IDC_FILESYSTEM, L"SpartaDOS File System (SDFS)");

	return VDDialogFrameW32::OnLoaded();
}

void ATNewDiskDialog::OnDataExchange(bool write) {
	ExchangeGeometry(write);

	if (write) {
		mSectorSize = 128;
		if (IsButtonChecked(IDC_SECTOR_SIZE_256))
			mSectorSize = 256;
		else if (IsButtonChecked(IDC_SECTOR_SIZE_512)) {
			mSectorSize = 512;
			mBootSectorCount = 0;
		}

		switch(CBGetSelectedIndex(IDC_FILESYSTEM)) {
			default:
			case 0: mDiskFFS = kATDiskFFS_None;		break;
			case 1: mDiskFFS = kATDiskFFS_DOS2;		break;
			case 2: mDiskFFS = kATDiskFFS_DOS1;		break;
			case 3: mDiskFFS = kATDiskFFS_DOS3;		break;
			case 4: mDiskFFS = kATDiskFFS_MyDOS;	break;
			case 5: mDiskFFS = kATDiskFFS_SDFS;		break;
		}

		if (!IsCurrentFormatSupported()) {
			FailValidation(IDC_FILESYSTEM, L"The specified disk geometry is not supported for the selected filesystem.", L"Cannot format disk");
			return;
		}

		sLastFormatTypeIndex = mFormatTypeIndex;
		sLastDiskFFS = mDiskFFS;
		sLastSectorCount = mSectorCount;
		sLastBootSectorCount = mBootSectorCount;
		sLastSectorSize = mSectorSize;
	} else {
		CheckButton(IDC_SECTOR_SIZE_128, mSectorSize == 128);
		CheckButton(IDC_SECTOR_SIZE_256, mSectorSize == 256);
		CheckButton(IDC_SECTOR_SIZE_512, mSectorSize == 512);
		CBSetSelectedIndex(IDC_FORMAT, mFormatTypeIndex);
		UpdateEnables();

		CBSetSelectedIndex(IDC_FILESYSTEM, mDiskFFS);
	}
}

bool ATNewDiskDialog::IsCurrentFormatSupported() const {
	bool supported = false;
	switch(mDiskFFS) {
		case kATDiskFFS_None:
			supported = true;
			break;

		case kATDiskFFS_DOS2:
			// DOS 2.0S: 720 sectors, SD or DD (yes, DOS 2.0S supports DD!)
			// DOS 2.5: adds 1040 sectors @ 128bps (ED)
			if (mBootSectorCount != 3)
				break;

			if (mSectorSize != 128 && mSectorSize != 256)
				break;

			if (mSectorCount == 1040) {
				if (mSectorSize != 128)
					break;
			} else if (mSectorCount != 720)
				break;

			supported = true;
			break;

		case kATDiskFFS_DOS1:
			if (mSectorCount != 720 || mSectorSize != 128)
				break;

			supported = true;
			break;

		case kATDiskFFS_DOS3:
			if ((mSectorCount != 720 && mSectorCount != 1040) || mSectorSize != 128)
				break;

			supported = true;
			break;

		case kATDiskFFS_MyDOS:
			if (mSectorCount < 720 || (mSectorSize != 128 && mSectorSize != 256))
				break;

			supported = true;
			break;

		case kATDiskFFS_SDFS:
			if (mSectorCount < 16)
				break;

			supported = true;
			break;
	}

	return supported;
}

bool ATNewDiskDialog::OnCommand(uint32 id, uint32 extcode) {
	if (id == IDC_FORMAT && extcode == CBN_SELCHANGE) {
		int formatTypeIndex = CBGetSelectedIndex(IDC_FORMAT);

		if (mFormatTypeIndex != formatTypeIndex) {
			mFormatTypeIndex = formatTypeIndex;
			UpdateEnables();

			if (formatTypeIndex > 0 && formatTypeIndex < (int)vdcountof(kFormatTypes)) {
				const auto& formatType = kFormatTypes[formatTypeIndex];

				mSectorCount = formatType.mSectorCount;
				mSectorSize = formatType.mSectorSize;
				mBootSectorCount = 3;
				ExchangeGeometry(false);
			}
		}
	} else if ((id == IDC_SECTOR_SIZE_128 || id == IDC_SECTOR_SIZE_256 || id == IDC_SECTOR_SIZE_512)
		&& extcode == BN_CLICKED) {
		UpdateEnables();
	}

	return false;
}

void ATNewDiskDialog::UpdateEnables() {
	bool custom = (CBGetSelectedIndex(IDC_FORMAT) == 0);

	EnableControl(IDC_SECTOR_SIZE_128, custom);
	EnableControl(IDC_SECTOR_SIZE_256, custom);
	EnableControl(IDC_SECTOR_SIZE_512, custom);
	EnableControl(IDC_SECTOR_COUNT, custom);
	EnableControl(IDC_BOOT_SECTOR_COUNT, custom && !IsButtonChecked(IDC_SECTOR_SIZE_512));
}

void ATNewDiskDialog::ExchangeGeometry(bool write) {
	ExchangeControlValueUint32(write, IDC_BOOT_SECTOR_COUNT, mBootSectorCount, 0, 255);
	ExchangeControlValueUint32(write, IDC_SECTOR_COUNT, mSectorCount, mBootSectorCount, 65535);

	if (write) {
		mSectorSize = 128;
		if (IsButtonChecked(IDC_SECTOR_SIZE_256))
			mSectorSize = 256;
		else if (IsButtonChecked(IDC_SECTOR_SIZE_512)) {
			mSectorSize = 512;
			mBootSectorCount = 0;
		}
	} else {
		CheckButton(IDC_SECTOR_SIZE_128, mSectorSize == 128);
		CheckButton(IDC_SECTOR_SIZE_256, mSectorSize == 256);
		CheckButton(IDC_SECTOR_SIZE_512, mSectorSize == 512);
		CBSetSelectedIndex(IDC_FORMAT, mFormatTypeIndex);
		UpdateEnables();
	}
}

////////////////////////////////////////////////////////////////////////////////

vdrefptr<IATDiskImage> ATUIShowNewDiskDialog(VDGUIHandle h, ATDiskInterface *diskIf, ATDiskEmulator *diskEmu) {
	vdrefptr<IATDiskImage> image;

	ATNewDiskDialog dlg;
	if (dlg.ShowDialog(h)) {
		if (diskIf) {
			diskIf->UnloadDisk();
			diskIf->CreateDisk(dlg.GetSectorCount(), dlg.GetBootSectorCount(), dlg.GetSectorSize());

			if (diskIf->GetClientCount() < 2) {
				if (diskEmu)
					diskEmu->SetEnabled(true);
			}

			diskIf->SetWriteMode(kATMediaWriteMode_VRW);

			image = diskIf->GetDiskImage();
		} else {
			ATCreateDiskImage(dlg.GetSectorCount(), dlg.GetBootSectorCount(), dlg.GetSectorSize(), ~image);
		}

		vdautoptr<IATDiskFS> fs;

		switch(dlg.GetFormatFFS()) {
			case kATDiskFFS_DOS1:
				fs = ATDiskFormatImageDOS1(image);
				break;
			case kATDiskFFS_DOS2:
				fs = ATDiskFormatImageDOS2(image);
				break;
			case kATDiskFFS_DOS3:
				fs = ATDiskFormatImageDOS3(image);
				break;
			case kATDiskFFS_MyDOS:
				fs = ATDiskFormatImageMyDOS(image);
				break;
			case kATDiskFFS_SDFS:
				fs = ATDiskFormatImageSDX2(image);
				break;
		}

		if (fs)
			fs->Flush();
	}

	return image;
}
