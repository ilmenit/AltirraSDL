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

#include <stdafx.h>
#include <algorithm>
#include <at/atio/diskimage.h>
#include "uidiskeditoractions.h"

ATUIDiskEditorActionConflictException::ATUIDiskEditorActionConflictException()
	: VDException(L"Cannot undo/redo as the disk image has changed and no longer matches the undo action.")
{
}

////////////////////////////////////////////////////////////////////////////////

void ATUIDiskEditorActionUpdatePSecInfos::Execute(IATEditableDiskImage& image, ActionRef& actionRef) {
	// check sector numbers and sector infos
	for(const auto& edit : mSectorEdits) {
		if (!image.IsValidPhysicalSector(edit.mPhysIndex))
			throw ATUIDiskEditorActionConflictException();

		ATDiskPhysicalSectorInfo psi;
		image.GetPhysicalSectorInfo(edit.mPhysIndex, psi);

		// Disk offsets and the dirty bit can change on save. Only compare
		// geometry and metadata that are relevant to the edit.
		const auto& expected = edit.mExpectedInfo;
		if (psi.mImageSize != edit.mPhysInfo.mImageSize || psi.mPhysicalSize != edit.mPhysInfo.mPhysicalSize ||
			psi.mImageSize != expected.mImageSize || psi.mPhysicalSize != expected.mPhysicalSize ||
			psi.mbMFM != expected.mbMFM || psi.mRotPos != expected.mRotPos ||
			psi.mFDCStatus != expected.mFDCStatus || psi.mWeakDataOffset != expected.mWeakDataOffset)
			throw ATUIDiskEditorActionConflictException();
	}

	// apply edits and swap info
	for(auto& edit : mSectorEdits) {
		ATDiskPhysicalSectorInfo psi;
		image.GetPhysicalSectorInfo(edit.mPhysIndex, psi);

		image.UpdatePhysicalSector(edit.mPhysIndex, edit.mPhysInfo);

		edit.mPhysInfo = psi;
		image.GetPhysicalSectorInfo(edit.mPhysIndex, edit.mExpectedInfo);
	}
}

////////////////////////////////////////////////////////////////////////////////

void ATUIDiskEditorActionUpdatePSecData::Execute(IATEditableDiskImage& image, ActionRef& actionRef) {
	if (!image.IsValidPhysicalSector(mPhysIndex))
		throw ATUIDiskEditorActionConflictException();

	ATDiskPhysicalSectorInfo info;
	image.GetPhysicalSectorInfo(mPhysIndex, info);
	if (!(info.mFDCStatus & 0x10) || info.mFDCStatus != mFDCStatus ||
		mOldSectorData.empty() || mOldSectorData.size() > info.mPhysicalSize ||
		mOldSectorData.size() != mNewSectorData.size())
		throw ATUIDiskEditorActionConflictException();

	// The drive may have changed the same sector since the action was recorded.
	vdfastvector<uint8> actual(mOldSectorData.size(), 0);
	image.ReadPhysicalSector(mPhysIndex, actual.data(), (uint32)actual.size());
	if (!std::equal(actual.begin(), actual.end(), mOldSectorData.begin()))
		throw ATUIDiskEditorActionConflictException();

	image.WritePhysicalSector(mPhysIndex, mNewSectorData.data(), (uint32)mNewSectorData.size(), mFDCStatus);

	mOldSectorData.swap(mNewSectorData);
}
