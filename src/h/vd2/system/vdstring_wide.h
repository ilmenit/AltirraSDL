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

#ifndef f_VD2_SYSTEM_VDSTRING_WIDE_H
#define f_VD2_SYSTEM_VDSTRING_WIDE_H

class VDStringW {
public:
	typedef VDStringW				this_type;
	typedef VDStringSpanW			view_type;
	typedef wchar_t					value_type;
	typedef size_t					size_type;
	typedef ptrdiff_t				difference_type;
	typedef value_type&				reference;
	typedef const value_type&		const_reference;
	typedef value_type *			pointer;
	typedef const value_type *		const_pointer;
	typedef pointer					iterator;
	typedef const_pointer			const_iterator;
	typedef std::reverse_iterator<iterator> reverse_iterator;
	typedef std::reverse_iterator<const_iterator> const_reverse_iterator;

	// 21.3.1 construct/copy/destroy
	static inline constexpr auto npos = kVDStringNpos;

	[[nodiscard]] vdnothrow VDStringW() vdnoexcept
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
	}

	[[nodiscard]] explicit VDStringW(const VDStringSpanW& x)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		assign(x.begin(), x.end());
	}

	[[nodiscard]] VDStringW(const this_type& x)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		assign(x);
	}

	[[nodiscard]] vdnothrow VDStringW(this_type&& x) vdnoexcept
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(x.mpEOS)
	{
		mpBegin = x.mpBegin;
		mpEnd = x.mpEnd;

		x.mpBegin = const_cast<value_type *>(sNull);
		x.mpEnd = x.mpBegin;
		x.mpEOS = x.mpBegin;
	}

	[[nodiscard]] explicit VDStringW(const value_type *s)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		assign(s);
	}

	[[nodiscard]] explicit VDStringW(size_type n)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		resize(n);
	}

	[[nodiscard]] VDStringW(const value_type *s, size_type n)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		assign(s, n);
	}

	[[nodiscard]] VDStringW(const value_type *s, const value_type *t)
		: mpBegin(const_cast<value_type *>(sNull))
		, mpEnd(const_cast<value_type *>(sNull))
		, mpEOS(const_cast<value_type *>(sNull))
	{
		assign(s, t);
	}

	[[nodiscard]] VDStringW(std::nullptr_t) = delete;

	vdnothrow ~VDStringW() vdnoexcept {
		if (mpBegin != sNull)
			delete[] mpBegin;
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

	this_type& operator=(const wchar_t *s) {
		assign(s);
		return *this;
	}

	this_type& operator=(wchar_t c) {
		assign(&c, 1);
		return *this;
	}

	template<VDStringViewLikeW T>
	this_type& operator=(const T& s) {
		assign(VDStringSpanW(s));
		return *this;
	}

	this_type& operator=(std::nullptr_t) = delete;

	this_type& assign(const VDStringW& str) {
		return assign(str.mpBegin, str.mpEnd);
	}

	vdnothrow this_type& assign(VDStringW&& src) noexcept {
		return operator=(std::move(src));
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

	this_type& assign(const value_type *s, size_type n) {
		return assign(s, s+n);
	}

	this_type& assign(const value_type *s) {
		return assign(s, s+wcslen(s));
	}

	template<VDStringViewLikeW T>
	this_type& assign(const T& str) {
		const VDStringSpanW view(str);
		return assign(view.begin(), view.end());
	}

	this_type& assign(const VDStringW& str, size_type pos, size_type n = npos) {
		size_type len = (size_type)(str.mpEnd - str.mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		return assign(str.mpBegin + pos, str.mpBegin + pos + n);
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

	// iterators
	[[nodiscard]] constexpr iterator begin() { return mpBegin; }
	[[nodiscard]] constexpr const_iterator begin() const { return mpBegin; }
	[[nodiscard]] constexpr const_iterator cbegin() const { return mpBegin; }
	[[nodiscard]] constexpr iterator end() { return mpEnd; }
	[[nodiscard]] constexpr const_iterator end() const { return mpEnd; }
	[[nodiscard]] constexpr const_iterator cend() const { return mpEnd; }

	// capacity
	[[nodiscard]] size_type size() const { return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] size_type length() const { return (size_type)(mpEnd - mpBegin); }

	[[nodiscard]] static constexpr size_type max_size() {
		// Intentionally limited so stored size can be 32-bit, consistently
		// across both types.
		return 0x7FFFFFFE;
	}

	[[nodiscard]] bool empty() const { return mpBegin == mpEnd; }
	[[nodiscard]] size_type capacity() const { return (size_type)(mpEOS - mpBegin); }
	[[nodiscard]] const_pointer data() const { return mpBegin; }
	[[nodiscard]] const_pointer		c_str() const		{ return mpBegin; }

	// element access
	[[nodiscard]] const_reference operator[](size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] reference	 operator[](size_type pos) { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] const_reference at(size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }

	[[nodiscard]] const_reference front() const { VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] reference front() { VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] const_reference back() const { VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }
	[[nodiscard]] reference back() { VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }
	[[nodiscard]] reference at(size_type pos) { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }

	[[nodiscard]] vdnothrow operator VDStringSpanW() const noexcept { return VDStringSpanW(mpBegin, mpEnd); }

	// operations
	void clear() {
		if (mpEnd != mpBegin) {
			mpEnd = mpBegin;
			mpEnd[0] = 0;
		}
	}

	this_type& insert(std::nullptr_t, value_type c) = delete;

	iterator insert(size_type index, value_type c) {
		VDASSERT(index <= size());

		return insert(mpBegin + index, c);
	}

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

	this_type& insert(size_type index, const this_type& s) {
		return insert(index, s.begin(), s.size());
	}

	this_type& insert(size_type index, const wchar_t *s) {
		return insert(index, s, wcslen(s));
	}

	this_type& insert(size_type index, const wchar_t *s, size_type n) {
		VDASSERT(index <= size());

		if (n) {
			const size_type current_size = (size_type)(mpEnd - mpBegin);

			if (overlaps(s, s+n))
				return insert(index, VDStringW(s, s + n));

			if ((size_type)(mpEOS - mpEnd) < n)
				reserve_amortized_slow(n);

			mpEnd += n;

			memmove(mpBegin + index + n, mpBegin + index, ((current_size - index) + 1) * sizeof(value_type));
			memcpy(mpBegin + index, s, sizeof(value_type) * n);
		}

		return *this;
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

	void push_back(const value_type c) {
		if (mpEnd == mpEOS)
			push_back_extend();

		*mpEnd++ = c;
		*mpEnd = 0;
	}

	void pop_back() {
		--mpEnd;
		*mpEnd = 0;
	}

	this_type& append(const this_type& str) {
		return append(str.mpBegin, str.mpEnd);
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

			for(size_type i = 0; i < n; ++i)
				mpEnd[i] = c;

			mpEnd += n;
			*mpEnd = 0;
		}
		return *this;
	}

	this_type& append(const value_type *s, size_type n) {
		return append(s, s+n);
	}

	this_type& append(const value_type *s) {
		return append(s, s+wcslen(s));
	}

	this_type& append(const VDStringSpanW& s) {
		return append(s.begin(), s.end());
	}

	this_type& append(const value_type *s, const value_type *t) {
		if (s != t) {
			if (overlaps(s, t))
				return append(this_type(s, t));

			size_type n = (size_type)(t - s);

			if ((size_type)(mpEOS - mpEnd) < n)
				reserve_amortized_slow(n);

			memcpy(mpEnd, s, n*sizeof(value_type));
			mpEnd += n;
			*mpEnd = 0;
		}
		return *this;
	}

	this_type& operator+=(const this_type& str) {
		return append(str.mpBegin, str.mpEnd);
	}

	this_type& operator+=(value_type c) {
		if (mpEnd == mpEOS)
			push_back_extend();

		*mpEnd++ = c;
		*mpEnd = 0;
		return *this;
	}

	this_type& operator+=(const value_type *s) {
		return append(s, s+wcslen(s));
	}

	template<VDStringViewLikeW T>
	this_type& operator+=(const T& s) {
		return append(s);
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

	void resize(size_type n, value_type v = value_type()) {
		size_type current = (size_type)(mpEnd - mpBegin);

		if (n < current) {
			mpEnd = mpBegin + n;
			mpEnd[0] = 0;
		} else if (n > current) {
			resize_slow(n, current, v);
		}
	}

	void swap(this_type& x) {
		value_type *p;

		p = mpBegin;	mpBegin = x.mpBegin;	x.mpBegin = p;
		p = mpEnd;		mpEnd = x.mpEnd;		x.mpEnd = p;
		p = mpEOS;		mpEOS = x.mpEOS;		x.mpEOS = p;
	}

	// operations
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

	template<VDStringViewLikeW T>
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

	template<VDStringViewLikeW T>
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

	template<VDStringViewLikeW T>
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

	template<VDStringViewLikeW T>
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

	template<VDStringViewLikeW T>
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

	template<VDStringViewLikeW T>
	[[nodiscard]] size_type find_last_not_of(const T& charSet, size_type pos = npos) const {
		return view_type(*this).find_last_not_of(view_type(charSet), pos);
	}

	[[nodiscard]] int compare(const VDStringSpanW& s) const {
		return VDStringSpanW(*this).compare(s);
	}

	// extensions
	[[nodiscard]] int comparei(const wchar_t *s) const {
		return comparei(VDStringSpanW(s));
	}

	[[nodiscard]] int comparei(const VDStringSpanW& s) const {
		return VDStringSpanW(*this).comparei(s);
	}

	void reserve(size_type n) {
		size_type current = (size_type)(mpEOS - mpBegin);

		if (n > current)
			reserve_slow(n, current);
	}

	[[nodiscard]] inline VDStringSpanW subspan(size_type pos) const {
		return VDStringSpanW(*this).subspan(pos);
	}

	[[nodiscard]] inline const VDStringSpanW subspan(size_type pos, size_type n) const {
		return VDStringSpanW(*this).subspan(pos, n);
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

protected:
	bool overlaps(const_pointer s, const_pointer t) const;

	void push_back_extend();
	void resize_slow(size_type n, size_type current_size, value_type c);
	void reserve_slow(size_type n, size_type current_capacity);
	VDNOINLINE void reserve_amortized_slow(size_type n);

	value_type *mpBegin;
	value_type *mpEnd;
	value_type *mpEOS;

	static const value_type sNull[1];
};

///////////////////////////////////////////////////////////////////////////

[[nodiscard]] inline bool operator==(const VDStringW& x, const VDStringW& y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline bool operator==(const VDStringW& x, const wchar_t *y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline auto operator<=>(const VDStringW& x, const VDStringW& y) {
	return x.compare(y) <=> 0;
}

[[nodiscard]] inline auto operator<=>(const VDStringW& x, const wchar_t *y) {
	return x.compare(y) <=> 0;
}

[[nodiscard]] inline VDStringW operator+(const VDStringW& str, const VDStringW& s) {
	VDStringW result;
	result.reserve((VDStringA::size_type)(str.size() + s.size()));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringW operator+(const VDStringW& str, const VDStringSpanW& s) {
	VDStringW result;
	result.reserve((VDStringA::size_type)(str.size() + s.size()));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringW operator+(const VDStringW& str, const wchar_t *s) {
	VDStringW result;
	result.reserve((VDStringA::size_type)(str.size() + wcslen(s)));
	result.assign(str);
	result.append(s);
	return result;
}

[[nodiscard]] inline VDStringW operator+(const VDStringW& str, wchar_t c) {
	VDStringW result;
	result.reserve(str.size() + 1);
	result.assign(str);
	result += c;
	return result;
}

[[nodiscard]] inline VDStringW operator+(const VDStringSpanW& s, const VDStringW& str) {
	VDStringW result;
	result.reserve(s.size() + str.size());
	result.assign(s);
	result.append(str);
	return result;
}

[[nodiscard]] inline VDStringW operator+(const wchar_t *s, const VDStringW& str) {
	return VDStringSpanW(s) + str;
}

[[nodiscard]] inline VDStringW operator+(wchar_t c, const VDStringW& str) {
	VDStringW result;
	result.reserve(str.size() + 1);
	result.push_back(c);
	result.append(str);
	return result;
}

[[nodiscard]] inline VDStringW operator+(VDStringW&& str, const VDStringW& s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringW operator+(VDStringW&& str, const VDStringSpanW& s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringW operator+(VDStringW&& str, const wchar_t *s) {
	str.append(s);
	return std::move(str);
}

[[nodiscard]] inline VDStringW operator+(VDStringW&& str, wchar_t c) {
	str += c;
	return std::move(str);
}

#endif
