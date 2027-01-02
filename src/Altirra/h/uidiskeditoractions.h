//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2025 Avery Lee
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

#ifndef f_AT_UIDISKEDITORACTIONS_H
#define f_AT_UIDISKEDITORACTIONS_H

#include <vd2/system/vdtypes.h>
#include <vd2/system/error.h>
#include <vd2/system/refcount.h>
#include <vd2/system/vdstl.h>
#include <vd2/system/VDString.h>
#include <at/atio/diskimage.h>

class IATEditableDiskImage;

class ATUIDiskEditorActionConflictException final : public VDException {
public:
	ATUIDiskEditorActionConflictException();
};

class ATUIDiskEditorAction : public vdrefcount {
public:
	using ActionRef = vdrefptr<ATUIDiskEditorAction>;

	VDStringW mLabel;

	virtual void Execute(IATEditableDiskImage& image, ActionRef& actionRef) = 0;
};

class ATUIDiskEditorActionUpdatePSecInfos : public ATUIDiskEditorAction {
public:
	struct SectorEdit {
		uint32 mVirtIndex = 0;
		uint32 mPhysIndex = 0;
		ATDiskPhysicalSectorInfo mPhysInfo {};
		ATDiskPhysicalSectorInfo mExpectedInfo {};
	};

	vdfastvector<SectorEdit> mSectorEdits;

	virtual void Execute(IATEditableDiskImage& image, ActionRef& actionRef) override;
};

class ATUIDiskEditorActionUpdatePSecData : public ATUIDiskEditorAction {
public:
	uint32 mPhysIndex = 0;
	uint8 mFDCStatus = 0;
	vdfastvector<uint8> mOldSectorData;
	vdfastvector<uint8> mNewSectorData;

	virtual void Execute(IATEditableDiskImage& image, ActionRef& actionRef) override;
};

#endif
