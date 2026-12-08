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

#ifndef f_VD2_SYSTEM_VDSTRING_COMMON_NARROW_H
#define f_VD2_SYSTEM_VDSTRING_COMMON_NARROW_H

#include <type_traits>

class VDStringSpanA;

template<typename T>
concept VDStringViewLikeA
	= std::is_convertible_v<const T&, VDStringSpanA>
	&& !std::is_convertible_v<const T&, const char *>;

struct VDCharMaskA {
	explicit constexpr VDCharMaskA(const char *s)
		: flags{}
	{
		while(const char c = *s++)
			flags[(unsigned char)c] = true;
	}

	explicit constexpr VDCharMaskA(const char *s, size_t n)
		: flags{}
	{
		for(size_t i = 0; i < n; ++i) {
			flags[(unsigned char)s[i]] = true;
		}
	}

	bool flags[256];
};

#endif
