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

#ifndef f_AT_UIDISKEDITORDEFS_H
#define f_AT_UIDISKEDITORDEFS_H

#include <vd2/system/vdtypes.h>

enum class ATDiskEditorSectorMode : uint8 {
	Single,
	RestOfTrack,
	EntireTrack,
	RestOfDisk,
	EntireDisk
};

enum class ATDiskEditorViewMode : uint8 {
	Disk,
	Linear,
	Grid,
	Table
};

enum class ATUIDiskEditorToolMode : uint8 {
	Select,
	Shift,
	Spread,
	Skew
};

enum class ATUIDiskEditorSectorProperty : uint8 {
	VSec,
	Track,
	Sector,
	Size,
	Encoding,
	RotPos,
	FDCStatus,
	WeakDataOffset
};

class IATUIDiskEditorImageView : public IVDRefCount {
public:
	virtual bool HasSelection() const = 0;
};

#endif
