//	VirtualDub - Video processing and capture application
//	System library component
//	Copyright (C) 1998-2004 Avery Lee, All Rights Reserved.
//
//	Beginning with 1.6.0, the VirtualDub system library is licensed
//	differently than the remainder of VirtualDub.  This particular file is
//	thus licensed as follows (the "zlib" license):
//
//	This software is provided 'as-is', without any express or implied
//	warranty.  In no event will the authors be held liable for any
//	damages arising from the use of this software.
//
//	Permission is granted to anyone to use this software for any purpose,
//	including commercial applications, and to alter it and redistribute it
//	freely, subject to the following restrictions:
//
//	1.	The origin of this software must not be misrepresented; you must
//		not claim that you wrote the original software. If you use this
//		software in a product, an acknowledgment in the product
//		documentation would be appreciated but is not required.
//	2.	Altered source versions must be plainly marked as such, and must
//		not be misrepresented as being the original software.
//	3.	This notice may not be removed or altered from any source
//		distribution.

#ifndef f_VD2_SYSTEM_VDSTRING_H
#define f_VD2_SYSTEM_VDSTRING_H

#ifdef _MSC_VER
	#pragma once
#endif

#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stddef.h>
#include <functional>
#include <type_traits>

#include <vd2/system/vdtypes.h>
#include <vd2/system/text.h>
#include <vd2/system/vdstl.h>

#include <vd2/system/vdstring_common.h>
#include <vd2/system/vdstring_common_narrow.h>
#include <vd2/system/vdstring_span_narrow.h>
#include <vd2/system/vdstring_narrow.h>
#include <vd2/system/vdstring_common_wide.h>
#include <vd2/system/vdstring_span_wide.h>
#include <vd2/system/vdstring_wide.h>

////////////////////////////////////////////////////////////////////////////////

[[nodiscard]] inline vdnothrow VDStringSpanA::VDStringSpanA(const VDStringA& s) noexcept
	: VDStringSpanA(s.begin(), s.end()) { }

[[nodiscard]] inline vdnothrow VDStringSpanW::VDStringSpanW(const VDStringW& s) noexcept
	: VDStringSpanW(s.begin(), s.end()) { }

///////////////////////////////////////////////////////////////////////////

#endif
