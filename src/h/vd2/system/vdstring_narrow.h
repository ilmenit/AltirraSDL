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

#ifndef f_VD2_SYSTEM_VDSTRING_NARROW_H
#define f_VD2_SYSTEM_VDSTRING_NARROW_H

#include <vd2/system/vdstring_common_narrow.h>

class VDStringA final {
public:
	typedef VDStringA				this_type;
	typedef VDStringSpanA			view_type;
	typedef char					value_type;
	typedef size_t					size_type;
	typedef ptrdiff_t				difference_type;
	typedef value_type&				reference;
	typedef const value_type&		const_reference;
	typedef value_type *			pointer;
	typedef const value_type *		const_pointer;
	typedef pointer					iterator;
	typedef const_pointer			const_iterator;

	static inline constexpr auto npos = kVDStringNpos;

	// 21.3.1 construct/copy/destroy

	[[nodiscard]] vdnothrow VDStringA() noexcept
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] explicit VDStringA(const T& x)
		: VDStringA()
	{
		assign(x.begin(), x.end());
	}

	[[nodiscard]] VDStringA(const this_type& x)
		: VDStringA()
	{
		assign(x);
	}

	[[nodiscard]] vdnothrow VDStringA(this_type&& x) vdnoexcept
		: mpEOS(x.mpEOS)
	{
		mpBegin = x.mpBegin;
		mpEnd = x.mpEnd;

		x.mpBegin = const_cast<value_type *>(sNull);
		x.mpEnd = x.mpBegin;
		x.mpEOS = x.mpBegin;
	}

	[[nodiscard]] explicit VDStringA(const value_type *s)
		: VDStringA()
	{
		assign(s);
	}

	[[nodiscard]] explicit VDStringA(size_type n)
		: VDStringA()
	{
		resize(n);
	}

	[[nodiscard]] VDStringA(const value_type *s, size_type n)
		: VDStringA()
	{
		assign(s, n);
	}

	[[nodiscard]] VDStringA(const value_type *s, const value_type *t)
		: VDStringA()
	{
		assign(s, t);
	}

	[[nodiscard]] VDStringA(std::nullptr_t) = delete;

	~VDStringA() {
		if (mpBegin != sNull)
			delete[] mpBegin;
	}

	this_type& operator=(const value_type *s) {
		assign(s);
		return *this;
	}

	this_type& operator=(const this_type& str) {
		assign(str);
		return *this;
	}

	vdnothrow this_type& operator=(this_type&& x) vdnoexcept {
		if (mpBegin != sNull)
			delete[] mpBegin;

		mpBegin = x.mpBegin;
		mpEnd = x.mpEnd;
		mpEOS = x.mpEOS;

		x.mpBegin = const_cast<value_type *>(sNull);
		x.mpEnd = x.mpBegin;
		x.mpEOS = x.mpBegin;

		return *this;
	}

	this_type& operator=(const VDStringSpanA& str) {
		assign(str);
		return *this;
	}

	// 21.3.2 iterators
	[[nodiscard]] const_iterator begin() const { return mpBegin; }
	[[nodiscard]] const_iterator end() const { return mpEnd; }
	[[nodiscard]] iterator begin() { return mpBegin; }
	[[nodiscard]] iterator end() { return mpEnd; }

	// 21.3.3 capacity (COMPLETE)
	void resize(size_type n, value_type v = value_type()) {
		size_type current = (size_type)(mpEnd - mpBegin);

		if (n < current) {
			mpEnd = mpBegin + n;
			mpEnd[0] = 0;
		} else if (n > current)
			resize_slow(n, current, v);
	}

	[[nodiscard]] static constexpr size_type max_size() {
		// Intentionally limited so stored size can be 32-bit, consistently
		// across both types.
		return 0x7FFFFFFE;
	}

	[[nodiscard]] size_type	size() const		{ return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] size_type	length() const		{ return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] bool		empty() const		{ return mpBegin == mpEnd; }
	[[nodiscard]] size_type	capacity() const	{ return (size_type)(mpEOS - mpBegin); }

	void reserve(size_type n) {
		size_type current = (size_type)(mpEOS - mpBegin);

		if (n > current)
			reserve_slow(n, current);
	}

	void clear() {
		if (mpEnd != mpBegin) {
			mpEnd = mpBegin;
			mpEnd[0] = 0;
		}
	}

	// 21.3.4 element access
	[[nodiscard]] const_reference		operator[](size_type pos) const	{ VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] const_reference		at(size_type pos) const			{ VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }

	[[nodiscard]] const_reference		front() const		{ VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] const_reference		back() const		{ VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }

	[[nodiscard]] reference			operator[](size_type pos)		{ VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] reference			at(size_type pos)				{ VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] reference			front()				{ VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] reference			back()				{ VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }
	[[nodiscard]] const_pointer		data() const		{ return mpBegin; }

	// 21.3.5 modifiers
	this_type& operator+=(const this_type& str) {
		return append(str.mpBegin, str.mpEnd);
	}

	this_type& operator+=(const value_type *s) {
		return append(s, s+strlen(s));
	}

	template<VDStringViewLikeA T>
	this_type& operator+=(const T& s) {
		return append(s.begin(), s.end());
	}

	this_type& operator+=(value_type c) {
		if (mpEnd == mpEOS)
			push_back_extend();

		*mpEnd++ = c;
		*mpEnd = 0;
		return *this;
	}

	this_type& append(const this_type& str) {
		return append(str.mpBegin, str.mpEnd);
	}

	template<VDStringViewLikeA T>
	this_type& append(const T& s) {
		return append(s.begin(), s.end());
	}

	this_type& append(const this_type& str, size_type pos, size_type n) {
		size_type len = (size_type)(str.mpEnd - str.mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		return append(str.mpBegin + pos, str.mpBegin + pos + n);
	}

	this_type& append(size_type n, value_type c) {
		if (n) {
			if ((size_type)(mpEOS - mpEnd) < n)
				reserve_amortized_slow(n);

			memset(mpEnd, c, n*sizeof(value_type));
			mpEnd += n;
			*mpEnd = 0;
		}
		return *this;
	}

	this_type& append(const value_type *s, size_type n) {
		return append(s, s+n);
	}

	this_type& append(const value_type *s) {
		return append(s, s+strlen(s));
	}

	this_type& append(const value_type *s, const value_type *t) {
		const size_type n = (size_type)(t - s);

		if (n) {
			if (overlaps(s, t))
				return append(this_type(s, t));

			if ((size_type)(mpEOS - mpEnd) < n)
				reserve_amortized_slow(n);

			memcpy(mpEnd, s, n*sizeof(value_type));
			mpEnd += n;
			*mpEnd = 0;
		}

		return *this;
	}

	void push_back(value_type c) {
		if (mpEnd == mpEOS)
			push_back_extend();

		*mpEnd++ = c;
		*mpEnd = 0;
	}

	void pop_back() {
		VDASSERT(mpBegin != mpEnd);
		--mpEnd;
		*mpEnd = 0;
	}

	this_type& assign(const VDStringSpanA& str) {
		return assign(str.begin(), str.end());
	}

	this_type& assign(const this_type& str) {
		return assign(str.mpBegin, str.mpEnd);
	}

	vdnothrow this_type& assign(this_type&& str) noexcept {
		return operator=(std::move(str));
	}

	this_type& assign(const this_type& str, size_type pos, size_type n) {
		size_type len = (size_type)(str.mpEnd - str.mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		return assign(str.mpBegin + pos, str.mpBegin + pos + n);
	}

	this_type& assign(const value_type *s, size_type n) {
		return assign(s, s+n);
	}

	this_type& assign(const value_type *s) {
		return assign(s, s+strlen(s));
	}

	this_type& assign(size_type n, value_type c) {
		size_type current_capacity = (size_type)(mpEOS - mpBegin);

		if (current_capacity < n)
			reserve_slow(n, current_capacity);

		if (mpBegin != sNull) {
			mpEnd = mpBegin;
			while(n--)
				*mpEnd++ = c;
			*mpEnd = 0;
		}

		return *this;
	}

	this_type& assign(const value_type *s, const value_type *t) {
		if (overlaps(s, t))
			return assign(this_type(s, t));

		size_type current_capacity = (size_type)(mpEOS - mpBegin);
		size_type n = (size_type)(t - s);

		if (current_capacity < n)
			reserve_slow(n, current_capacity);

		if (mpBegin != sNull) {
			memcpy(mpBegin, s, sizeof(value_type)*n);
			mpEnd = mpBegin + n;
			*mpEnd = 0;
		}

		return *this;
	}

	this_type& insert(int pos, value_type c) = delete;		// block implicit conversion from null pointer constant

	iterator insert(iterator it, value_type c) {
		if (mpEnd == mpEOS) {
			size_type pos = (size_type)(it - mpBegin);
			push_back_extend();
			it = mpBegin + pos;
		}

		memmove(it + 1, it, (mpEnd - it + 1)*sizeof(value_type));
		*it = c;
		++mpEnd;
		return it;
	}

	this_type& erase(size_type pos = 0, size_type n = npos) {
		size_type len = (size_type)(mpEnd - mpBegin);

		VDASSERT(pos <= len);
		len -= pos;
		if (n > len)
			n = len;

		if (n) {
			size_type pos2 = pos + n;
			memmove(mpBegin + pos, mpBegin + pos2, (len + 1 - n)*sizeof(value_type));
			mpEnd -= n;
		}

		return *this;
	}

	iterator erase(iterator x) {
		VDASSERT(x != mpEnd);

		memmove(x, x+1, (mpEnd - x)*sizeof(value_type));
		--mpEnd;
		return x;
	}

	iterator erase(iterator first, iterator last) {
		VDASSERT(last >= first);

		// If the string is empty and we're asked to do an empty move, we can't move
		// the null terminator -- that'll crash. Since we're doing this comparison,
		// might as well guard against backwards erases.
		if (first < last) {
			memmove(first, last, ((mpEnd - last) + 1)*sizeof(value_type));
			mpEnd -= (last - first);
		}

		return first;
	}

	this_type& replace(size_type pos, size_type n1, const value_type *s, size_type n2) {
		if (overlaps(s, s+n2))
			return replace(pos, n1, this_type(s, n2).data(), n2);

		size_type len = (size_type)(mpEnd - mpBegin);

		VDASSERT(pos <= len);
		size_type limit = len - pos;
		if (n1 > limit)
			n1 = limit;

		// avoid overwriting read-only null
		if (n1 == 0 && n2 == 0)
			return *this;

		size_type len2 = len - n1 + n2;
		size_type current_capacity = (size_type)(mpEOS - mpBegin);

		if (current_capacity < len2)
			reserve_slow(len2, current_capacity);

		memmove(mpBegin + pos + n2, mpBegin + pos + n1, (limit - n1 + 1) * sizeof(value_type));
		if (n2)
			memcpy(mpBegin + pos, s, n2*sizeof(value_type));
		mpEnd = mpBegin + len2;
		return *this;
	}

	void swap(this_type& x) {
		value_type *p;

		p = mpBegin;	mpBegin = x.mpBegin;	x.mpBegin = p;
		p = mpEnd;		mpEnd = x.mpEnd;		x.mpEnd = p;
		p = mpEOS;		mpEOS = x.mpEOS;		x.mpEOS = p;
	}

	// 21.3.6 string operations
	const_pointer		c_str() const		{ return mpBegin; }

	size_type copy(value_type *dst, size_type n, size_type pos = 0) const {
		size_type len = (size_type)(mpEnd - mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		if (n)
			memcpy(dst, mpBegin + pos, n*sizeof(value_type));
		return n;
	}

	[[nodiscard]] size_type find(const this_type& s, size_type pos = 0) const {
		return view_type(*this).find(s, pos);
	}

	[[nodiscard]] size_type find(const value_type *s, size_type pos = 0) const {
		return view_type(*this).find(s, pos);
	}

	[[nodiscard]] size_type find(const value_type *s, size_type pos, size_type count) const {
		return view_type(*this).find(s, pos, count);
	}

	[[nodiscard]] size_type find(value_type c, size_type pos = 0) const {
		return view_type(*this).find(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type find(const T& s, size_type pos = 0) const {
		return view_type(*this).find(view_type(s), pos);
	}

	[[nodiscard]] size_type rfind(const this_type& s, size_type pos = npos) const {
		return view_type(*this).rfind(s, pos);
	}

	[[nodiscard]] size_type rfind(const value_type *s, size_type pos = npos) const {
		return view_type(*this).rfind(s, pos);
	}

	[[nodiscard]] size_type rfind(const value_type *s, size_type pos, size_type count) const {
		return view_type(*this).rfind(s, pos, count);
	}

	[[nodiscard]] size_type rfind(value_type c, size_type pos = npos) const {
		return view_type(*this).rfind(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type rfind(const T& s, size_type pos = npos) const {
		return view_type(*this).rfind(view_type(s), pos);
	}

	[[nodiscard]] size_type find_first_of(const this_type& charSet, size_type pos = 0) const {
		return view_type(*this).find_first_of(charSet, pos);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos, size_type n) const {
		return view_type(*this).find_first_of(charSet, pos, n);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos = 0) const {
		return view_type(*this).find_first_of(charSet, pos);
	}

	[[nodiscard]] size_type find_first_of(value_type c, size_type pos = 0) const {
		return view_type(*this).find_first_of(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type find_first_of(const T& charSet, size_type pos = 0) const {
		return view_type(*this).find_first_of(view_type(charSet), pos);
	}

	[[nodiscard]] size_type find_first_not_of(const this_type& charSet, size_type pos = 0) const {
		return view_type(*this).find_first_not_of(charSet, pos);
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos, size_type n) const {
		return view_type(*this).find_first_not_of(charSet, pos, n);
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos = 0) const {
		return view_type(*this).find_first_not_of(charSet, pos);
	}

	[[nodiscard]] size_type find_first_not_of(value_type c, size_type pos = 0) const {
		return view_type(*this).find_first_not_of(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type find_first_not_of(const T& charSet, size_type pos = 0) const {
		return view_type(*this).find_first_not_of(view_type(charSet), pos);
	}

	[[nodiscard]] size_type find_last_of(const this_type& charSet, size_type pos = npos) const {
		return view_type(*this).find_last_of(charSet, pos);
	}

	[[nodiscard]] size_type find_last_of(const value_type *charSet, size_type pos, size_type n) const {
		return view_type(*this).find_last_of(charSet, pos, n);
	}

	[[nodiscard]] size_type find_last_of(const value_type *charSet, size_type pos = npos) const {
		return view_type(*this).find_last_of(charSet, pos);
	}

	[[nodiscard]] size_type find_last_of(value_type c, size_type pos = npos) const {
		return view_type(*this).find_last_of(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type find_last_of(const T& charSet, size_type pos = npos) const {
		return view_type(*this).find_last_of(view_type(charSet), pos);
	}

	[[nodiscard]] size_type find_last_not_of(const this_type& charSet, size_type pos = npos) const {
		return view_type(*this).find_last_not_of(charSet, pos);
	}

	[[nodiscard]] size_type find_last_not_of(const value_type *charSet, size_type pos, size_type n) const {
		return view_type(*this).find_last_not_of(charSet, pos, n);
	}

	[[nodiscard]] size_type find_last_not_of(const value_type *charSet, size_type pos = npos) const {
		return view_type(*this).find_last_not_of(charSet, pos);
	}

	[[nodiscard]] size_type find_last_not_of(value_type c, size_type pos = npos) const {
		return view_type(*this).find_last_not_of(c, pos);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] size_type find_last_not_of(const T& charSet, size_type pos = npos) const {
		return view_type(*this).find_last_not_of(view_type(charSet), pos);
	}

	[[nodiscard]] int compare(const VDStringSpanA& s) const {
		return VDStringSpanA(*this).compare(s);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] int compare(const T& s) const {
		return compare(VDStringSpanA(s.begin(), s.end()));
	}

	[[nodiscard]] int comparei(const char *s) const {
		return comparei(VDStringSpanA(s));
	}

	[[nodiscard]] int comparei(const VDStringSpanA& s) const {
		return VDStringSpanA(*this).comparei(s);
	}

	template<VDStringViewLikeA T>
	[[nodiscard]] int comparei(const T& s) const {
		return comparei(VDStringSpanA(s.begin(), s.end()));
	}

	[[nodiscard]]
	bool starts_with(char c) const {
		return !empty() && front() == c;
	}

	[[nodiscard]]
	bool starts_with(const VDStringSpanA& src) const {
		size_t n = src.size();

		return !n || (size() >= n && !memcmp(data(), src.data(), n));
	}

	[[nodiscard]]
	bool starts_with(const char *s) const {
		return starts_with(VDStringSpanA(s));
	}

	[[nodiscard]]
	bool ends_with(char c) const {
		return !empty() && back() == c;
	}

	[[nodiscard]]
	bool ends_with(const VDStringSpanA& src) const {
		size_t n = src.size();

		return !n || (size() >= n && !memcmp(&*(end() - n), src.data(), n));
	}

	[[nodiscard]]
	bool ends_with(const char *s) const {
		return ends_with(VDStringSpanA(s));
	}

	[[nodiscard]] const VDStringSpanA trim(const value_type *s) const {
		return VDStringSpanA(*this).trim(s);
	}

	[[nodiscard]] const VDStringSpanA trim(const VDCharMaskA& charMask) const {
		return VDStringSpanA(*this).trim(charMask);
	}

	[[nodiscard]] const VDStringSpanA trim_start(const value_type *s) const {
		return VDStringSpanA(*this).trim_start(s);
	}

	[[nodiscard]] const VDStringSpanA trim_start(const VDCharMaskA& charMask) const {
		return VDStringSpanA(*this).trim_start(charMask);
	}

	[[nodiscard]] const VDStringSpanA trim_end(const value_type *s) const {
		return VDStringSpanA(*this).trim_end(s);
	}

	[[nodiscard]] const VDStringSpanA trim_end(const VDCharMaskA& charMask) const {
		return VDStringSpanA(*this).trim_end(charMask);
	}

	[[nodiscard]] const VDStringSpanA subspan(size_type pos = 0, size_type n = npos) const {
		return VDStringSpanA(*this).subspan(pos, n);
	}

	template<typename... Args>
	this_type& sprintf(const value_type *format, Args... args) {
		static_assert((... && VDPrintfArgCompatible<Args>), "Types not supported by printf() style function");
		return sprintf_unchecked(format, args...);
	}

	template<typename... Args>
	this_type& append_sprintf(const value_type *format, Args... args) {
		static_assert((... && VDPrintfArgCompatible<Args>), "Types not supported by printf() style function");
		return append_sprintf_unchecked(format, args...);
	}

	this_type& sprintf_unchecked(const value_type *format, ...);
	this_type& append_sprintf_unchecked(const value_type *format, ...);
	this_type& append_vsprintf(const value_type *format, va_list val);

	bool operator==(const VDStringA& s) const {
		return compare(s) == 0;
	}

	bool operator==(const char *s) const {
		return compare(s) == 0;
	}

	auto operator<=>(const VDStringA& s) const {
		return compare(s) <=> 0;
	}

	auto operator<=>(const char *s) const {
		return compare(s) <=> 0;
	}

private:
	bool overlaps(const_pointer s, const_pointer t) const;

	VDNOINLINE void push_back_extend();
	void resize_slow(size_type n, size_type current_size, value_type c);
	void reserve_slow(size_type n, size_type current_capacity);
	VDNOINLINE void reserve_amortized_slow(size_type n);

	value_type *mpBegin;
	value_type *mpEnd;
	char *mpEOS;

	static const value_type sNull[1];
};

[[nodiscard]] inline VDStringA operator+(const VDStringA& str, const VDStringA& s) {
	VDStringA result;
	result.reserve((VDStringA::size_type)(str.size() + s.size()));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringA operator+(const VDStringA& str, const VDStringSpanA& s) {
	VDStringA result;
	result.reserve((VDStringA::size_type)(str.size() + s.size()));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringA operator+(const VDStringA& str, const char *s) {
	VDStringA result;
	result.reserve((VDStringA::size_type)(str.size() + strlen(s)));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringA operator+(const VDStringA& str, char c) {
	VDStringA result;
	result.reserve(str.size() + 1);
	result.assign(str);
	result += c;
	return result;
}

[[nodiscard]] inline VDStringA operator+(const VDStringSpanA& s, const VDStringA& str) {
	VDStringA result;
	result.reserve(s.size() + str.size());
	result.assign(s);
	result.append(str);
	return result;
}

[[nodiscard]] inline VDStringA operator+(const char *s, const VDStringA& str) {
	return VDStringSpanA(s) + str;
}

[[nodiscard]] inline VDStringA operator+(char c, const VDStringA& str) {
	VDStringA result;
	result.reserve(str.size() + 1);
	result.push_back(c);
	result.append(str);
	return result;
}

[[nodiscard]] inline VDStringA operator+(VDStringA&& str, const VDStringA& s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringA operator+(VDStringA&& str, const VDStringSpanA& s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringA operator+(VDStringA&& str, const char *s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringA operator+(VDStringA&& str, char c) {
	str += c;
	return std::move(str);
}

#endif
