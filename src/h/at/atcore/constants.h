//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2009-2016 Avery Lee
//	System constant values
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
//
//	As a special exception, this library can also be redistributed and/or
//	modified under an alternate license. See COPYING.RMT in the same source
//	archive for details.

#ifndef f_AT_ATCORE_CONSTANTS_H
#define f_AT_ATCORE_CONSTANTS_H

#include <vd2/system/fraction.h>

///////////////////////////////////////////////////////////////////////////
// Master clock frequencies (as fractions)
//
static constexpr VDFraction kATMasterClockFrac_NTSC		{ 3579545, 2 };
static constexpr VDFraction kATMasterClockFrac_PAL		{ 3546895, 2 };
static constexpr VDFraction kATMasterClockFrac_SECAM	{ 1781500, 1 };

///////////////////////////////////////////////////////////////////////////
// Master clock frequencies (as floats)
//
template<typename T>
inline constexpr T kATMasterClock_NTSC	= (T)kATMasterClockFrac_NTSC.asDouble();

template<typename T>
inline constexpr T kATMasterClock_PAL	= (T)kATMasterClockFrac_PAL.asDouble();

template<typename T>
inline constexpr T kATMasterClock_SECAM	= (T)kATMasterClockFrac_SECAM.asDouble();

///////////////////////////////////////////////////////////////////////////
// Video frame rates
//
static constexpr float kATFrameRate_NTSC	= kATMasterClock_NTSC<float>  / (114 * 262);
static constexpr float kATFrameRate_PAL		= kATMasterClock_PAL<float>   / (114 * 312);
static constexpr float kATFrameRate_SECAM	= kATMasterClock_SECAM<float> / (114 * 312);

#endif
