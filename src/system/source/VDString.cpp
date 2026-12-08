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

#include <stdafx.h>
#include <stdexcept>
#include <vd2/system/VDString.h>
#include <vd2/system/vdstl.h>
#include <vd2/system/vdstdc.h>

const constinit VDStringA::value_type VDStringA::sNull[1] = {0};

[[noreturn]] void VDStringRaiseLimitExceededError() {
	throw std::length_error("max length exceeeded");
}

bool VDStringA::overlaps(const_pointer s, const_pointer t) const {
	// Empty ranges don't matter, we won't be reading from it.
	if (s == t)
		return false;

	// Check if the start is within the current string; this is sufficient
	// since partial overlaps over the start of the buffer aren't allowed.
	// We do, however, have to account for the null terminator being used,
	// i.e.: append(c_str() + size(), 1). For this reason the end check
	// is > instead of >=.
	if ((uintptr)s < (uintptr)mpBegin || (uintptr)s > (uintptr)mpEnd)
		return false;

	// One last check, unfortunately -- we have to check if we are using
	// the null string buffer, since that will trigger on the constructor
	// assigning over the initial empty string. This isn't a hazard as
	// it's never invalidated.
	if (mpBegin == mpEOS)
		return false;

	// overlap confirmed
	return true;
}

VDNOINLINE void VDStringA::push_back_extend() {
	VDASSERT(mpEOS == mpEnd);

	const size_type current_size = (size_type)(mpEnd - mpBegin);
	if (current_size >= max_size())
		VDStringRaiseLimitExceededError();

	static_assert((max_size() & 1) == 0);
	const size_type new_size = std::min<size_type>(max_size() >> 1, std::max<size_type>(current_size, 16))*2;

	reserve_slow(new_size, current_size);
}

void VDStringA::resize_slow(size_type n, size_type current_size, value_type c) {
	if (n > max_size())
		VDStringRaiseLimitExceededError();

	VDASSERT(n > current_size);

	size_type current_capacity = (size_type)(mpEOS - mpBegin);
	if (n > current_capacity)
		reserve_slow(n, current_capacity);

	memset(mpBegin + current_size, c, n - current_size);
	mpEnd = mpBegin + n;
	*mpEnd = 0;
}

void VDStringA::reserve_slow(size_type n, size_type current_capacity) {
	if (n > max_size())
		VDStringRaiseLimitExceededError();

	VDASSERT(n > current_capacity);

	size_type current_size = (size_type)(mpEnd - mpBegin);
	value_type *s = new value_type[n + 1];
	memcpy(s, mpBegin, (current_size + 1) * sizeof(value_type));
	if (mpBegin != sNull)
		delete[] mpBegin;

	mpBegin = s;
	mpEnd = s + current_size;
	mpEOS = s + n;
}

VDNOINLINE void VDStringA::reserve_amortized_slow(size_type n) {
	const size_type current_size = size();

	if (max_size() - current_size < n)
		VDStringRaiseLimitExceededError();

	n += current_size;

	static_assert((max_size() & 1) == 0);
	size_type doublesize = std::min<size_type>(max_size() >> 1, current_size)*2;
	if (n < doublesize)
		n = doublesize;

	reserve_slow(n, capacity());
}

VDStringA& VDStringA::sprintf_unchecked(const value_type *format, ...) {
	clear();
	va_list val;
	va_start(val, format);
	append_vsprintf(format, val);
	va_end(val);
	return *this;
}

VDStringA& VDStringA::append_sprintf_unchecked(const value_type *format, ...) {
	va_list val;
	va_start(val, format);
	append_vsprintf(format, val);
	va_end(val);
	return *this;
}

VDStringA& VDStringA::append_vsprintf(const value_type *format, va_list val) {
	// MERGE NOTE: POSIX snprintf can return the required size on
	// truncation. Every formatting attempt needs its own va_list copy.
	const auto render = [&](value_type *output, int capacity) {
		va_list args;
		va_copy(args, val);
		const int len = vdvsnprintf(output, capacity, format, args);
		va_end(args);
		return len;
	};

	value_type buf[2048];
	int len = render(buf, 2048);
	if (len >= 0 && len < 2048) {
		append(buf, buf + len);
		return *this;
	}

	vdfastvector<value_type> tmp;
	for (int size = 8192; size <= 65536; size *= 2) {
		tmp.resize(size);
		len = render(tmp.data(), size);
		if (len >= 0 && len < size) {
			append(tmp.data(), tmp.data() + len);
			break;
		}
	}
	return *this;
}

///////////////////////////////////////////////////////////////////////////////

const constinit VDStringW::value_type VDStringW::sNull[1] = {0};

bool VDStringW::overlaps(const_pointer s, const_pointer t) const {
	// Empty ranges don't matter, we won't be reading from it.
	if (s == t)
		return false;

	// Check if the start is within the current string; this is sufficient
	// since partial overlaps over the start of the buffer aren't allowed.
	// We do, however, have to account for the null terminator being used,
	// i.e.: append(c_str() + size(), 1). For this reason the end check
	// is > instead of >=.
	if ((uintptr)s < (uintptr)mpBegin || (uintptr)s > (uintptr)mpEnd)
		return false;

	// One last check, unfortunately -- we have to check if we are using
	// the null string buffer, since that will trigger on the constructor
	// assigning over the initial empty string. This isn't a hazard as
	// it's never invalidated.
	if (mpBegin == mpEOS)
		return false;

	// overlap confirmed
	return true;
}

void VDStringW::push_back_extend() {
	VDASSERT(mpEOS == mpEnd);

	size_type current_size = (size_type)(mpEnd - mpBegin);
	if (current_size >= max_size())
		VDStringRaiseLimitExceededError();

	static_assert((max_size() & 1) == 0);
	const size_type new_size = std::min<size_type>(max_size() >> 1, std::max<size_type>(current_size, 16))*2;

	reserve_slow(new_size, current_size);
}

void VDStringW::resize_slow(size_type n, size_type current_size, value_type v) {
	if (n > max_size())
		VDStringRaiseLimitExceededError();

	VDASSERT(n > current_size);

	size_type current_capacity = (size_type)(mpEOS - mpBegin);
	if (n > current_capacity)
		reserve_slow(n, current_capacity);

	wmemset(mpBegin + current_size, v, n - current_size);
	mpEnd = mpBegin + n;
	*mpEnd = 0;
}

void VDStringW::reserve_slow(size_type n, size_type current_capacity) {
	if (n > max_size())
		VDStringRaiseLimitExceededError();

	VDASSERT(current_capacity == (size_type)(mpEOS - mpBegin));
	VDASSERT(n > current_capacity);

	size_type current_size = (size_type)(mpEnd - mpBegin);
	value_type *s = new value_type[n + 1];
	memcpy(s, mpBegin, (current_size + 1) * sizeof(value_type));
	if (mpBegin != sNull)
		delete[] mpBegin;

	mpBegin = s;
	mpEnd = s + current_size;
	mpEOS = s + n;
}

VDNOINLINE void VDStringW::reserve_amortized_slow(size_type n) {
	const size_type current_size = size();

	if (max_size() - current_size < n)
		VDStringRaiseLimitExceededError();

	n += current_size;

	static_assert((max_size() & 1) == 0);
	size_type doublesize = std::min<size_type>(max_size() >> 1, current_size)*2;
	if (n < doublesize)
		n = doublesize;

	reserve_slow(n, capacity());
}

VDStringW& VDStringW::sprintf_unchecked(const value_type *format, ...) {
	clear();
	va_list val;
	va_start(val, format);
	append_vsprintf(format, val);
	va_end(val);
	return *this;
}

VDStringW& VDStringW::append_sprintf_unchecked(const value_type *format, ...) {
	va_list val;
	va_start(val, format);
	append_vsprintf(format, val);
	va_end(val);
	return *this;
}

VDStringW& VDStringW::append_vsprintf(const value_type *format, va_list val) {
	// MERGE NOTE: POSIX snprintf can return the required size on
	// truncation. Every formatting attempt needs its own va_list copy.
	const auto render = [&](value_type *output, int capacity) {
		va_list args;
		va_copy(args, val);
		const int len = vdvswprintf(output, capacity, format, args);
		va_end(args);
		return len;
	};

	value_type buf[1024];
	int len = render(buf, 1024);
	if (len >= 0 && len < 1024) {
		append(buf, buf + len);
		return *this;
	}

	vdfastvector<value_type> tmp;
	for (int size = 4096; size <= 65536; size *= 2) {
		tmp.resize(size);
		len = render(tmp.data(), size);
		if (len >= 0 && len < size) {
			append(tmp.data(), tmp.data() + len);
			break;
		}
	}
	return *this;
}

////////////////////////////////////////////////////////////////////////////////
// VDStringA requirements
//
static_assert(std::is_nothrow_default_constructible_v<VDStringA>);
static_assert(std::is_nothrow_destructible_v<VDStringA>);
static_assert(std::is_nothrow_move_constructible_v<VDStringA>);
static_assert(std::is_nothrow_move_assignable_v<VDStringA>);

////////////////////////////////////////////////////////////////////////////////
// VDStringSpanA requirements
//
static_assert(std::is_nothrow_default_constructible_v<VDStringSpanA>);
static_assert(std::is_nothrow_destructible_v<VDStringSpanA>);
static_assert(std::is_nothrow_assignable_v<VDStringSpanA, const char *>);
static_assert(std::is_nothrow_assignable_v<VDStringSpanA, VDStringSpanA>);
static_assert(std::is_nothrow_constructible_v<VDStringSpanA>);
static_assert(std::is_nothrow_copy_constructible_v<VDStringSpanA>);
static_assert(std::is_nothrow_copy_assignable_v<VDStringSpanA>);
static_assert(std::is_nothrow_move_constructible_v<VDStringSpanA>);
static_assert(std::is_nothrow_move_assignable_v<VDStringSpanA>);

////////////////////////////////////////////////////////////////////////////////
// VDStringW requirements
//
static_assert(std::is_nothrow_default_constructible_v<VDStringW>);
static_assert(std::is_nothrow_destructible_v<VDStringW>);
static_assert(std::is_nothrow_move_constructible_v<VDStringW>);
static_assert(std::is_nothrow_move_assignable_v<VDStringW>);

////////////////////////////////////////////////////////////////////////////////
// VDStringSpanW requirements
//
static_assert(std::is_nothrow_default_constructible_v<VDStringSpanW>);
static_assert(std::is_nothrow_destructible_v<VDStringSpanW>);
static_assert(std::is_nothrow_assignable_v<VDStringSpanW, const wchar_t *>);
static_assert(std::is_nothrow_assignable_v<VDStringSpanW, VDStringSpanW>);
static_assert(std::is_nothrow_constructible_v<VDStringSpanW>);
static_assert(std::is_nothrow_copy_constructible_v<VDStringSpanW>);
static_assert(std::is_nothrow_copy_assignable_v<VDStringSpanW>);
static_assert(std::is_nothrow_move_constructible_v<VDStringSpanW>);
static_assert(std::is_nothrow_move_assignable_v<VDStringSpanW>);

////////////////////////////////////////////////////////////////////////////////
