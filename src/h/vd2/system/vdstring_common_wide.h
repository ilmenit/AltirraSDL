//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2026 Avery Lee
//
//	This library (system) is licensed differently differently than the remainder
//	of Altirra.  This particular file is thus licensed as follows (the "zlib"
//	license):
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

#ifndef f_VD2_SYSTEM_VDSTRING_COMMON_WIDE_H
#define f_VD2_SYSTEM_VDSTRING_COMMON_WIDE_H

class VDStringSpanW;

template<typename T>
concept VDStringViewLikeW
	= std::is_convertible_v<const T&, VDStringSpanW>
	&& !std::is_convertible_v<const T&, const wchar_t *>;

#endif
