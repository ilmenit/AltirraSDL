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

#ifndef f_VD2_SYSTEM_VDSTRING_COMMON_H
#define f_VD2_SYSTEM_VDSTRING_COMMON_H

#include <type_traits>

template<typename T>
concept VDPrintfArgCompatible
	= (std::is_arithmetic_v<std::decay_t<T>>
	|| std::is_pointer_v<std::decay_t<T>>
	|| (std::is_enum_v<std::decay_t<T>> && !std::is_scoped_enum_v<std::decay_t<T>>)
	);

class VDStringDebugNpos {
public:
	static constexpr size_t npos = ~size_t(0);

	constexpr operator size_t() const { return ~size_t(0); }

	template<typename T>
	constexpr operator T() = delete;

	bool operator==(size_t n) const { return n == npos; }
	bool operator!=(size_t n) const { return n != npos; }

	template<typename T>
	bool operator==(size_t n) const = delete;

	template<typename T>
	bool operator!=(size_t n) const = delete;
};

#if ATNDEBUG
static constexpr size_t kVDStringNpos = ~size_t(0);
#else
static constexpr VDStringDebugNpos kVDStringNpos {};
#endif

#endif
