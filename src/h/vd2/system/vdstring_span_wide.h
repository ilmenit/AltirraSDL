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

#ifndef f_VD2_SYSTEM_VDSTRING_SPAN_WIDE_H
#define f_VD2_SYSTEM_VDSTRING_SPAN_WIDE_H

class VDStringSpanW {
public:
	typedef wchar_t					value_type;
	typedef size_t					size_type;
	typedef ptrdiff_t				difference_type;
	typedef value_type&				reference;
	typedef const value_type&		const_reference;
	typedef value_type *			pointer;
	typedef const value_type *		const_pointer;
	typedef const_pointer			iterator;
	typedef const_pointer			const_iterator;
	typedef std::reverse_iterator<iterator> reverse_iterator;
	typedef std::reverse_iterator<const_iterator> const_reverse_iterator;

	static inline constexpr auto npos = kVDStringNpos;

	// constructors
	constexpr vdnothrow VDStringSpanW() vdnoexcept = default;
	constexpr vdnothrow VDStringSpanW(const VDStringSpanW& src) noexcept = default;

	[[nodiscard]] constexpr vdnothrow VDStringSpanW(const value_type *s, size_type n) noexcept
		: mpBegin(s)
		, mpEnd(s + n)
	{
	}

	constexpr vdnothrow VDStringSpanW(const value_type *s) vdnoexcept
		: mpBegin(s)
	{
		if consteval {
			while(*s)
				++s;

			mpEnd = s;
		} else {
			mpEnd = s + wcslen(s);
		}
	}

	constexpr vdnothrow VDStringSpanW(const value_type *s, const value_type *t) vdnoexcept
		: mpBegin(s)
		, mpEnd(t)
	{
	}

	[[nodiscard]] inline vdnothrow explicit VDStringSpanW(const VDStringW& s) noexcept;

	[[nodiscard]] VDStringSpanW(std::nullptr_t) = delete;

	// assignment
	constexpr vdnothrow VDStringSpanW& operator=(const VDStringSpanW&) noexcept = default;

	// element access
	[[nodiscard]] constexpr const_reference operator[](size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] constexpr const_reference at(size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] constexpr const_reference front() const { VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] constexpr const_reference back() const { VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }
	[[nodiscard]] constexpr const_pointer data() const { return mpBegin; }

	// capacity
	[[nodiscard]] constexpr size_type size() const { return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] constexpr size_type length() const { return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] constexpr size_type max_size() const { return ~(size_type)0; }
	[[nodiscard]] constexpr bool empty() const { return mpBegin == mpEnd; }

	// iterators
	[[nodiscard]] constexpr const_iterator begin() const { return mpBegin; }
	[[nodiscard]] constexpr const_iterator cbegin() const { return mpBegin; }
	[[nodiscard]] constexpr const_iterator end() const { return mpEnd; }
	[[nodiscard]] constexpr const_iterator cend() const { return mpEnd; }
	[[nodiscard]] constexpr const_reverse_iterator rbegin() const { return const_reverse_iterator(mpEnd); }
	[[nodiscard]] constexpr const_reverse_iterator crbegin() const { return const_reverse_iterator(mpEnd); }
	[[nodiscard]] constexpr const_reverse_iterator rend() const { return const_reverse_iterator(mpBegin); }
	[[nodiscard]] constexpr const_reverse_iterator crend() const { return const_reverse_iterator(mpBegin); }

	// modifiers
	constexpr void remove_prefix(size_type n) {
		VDASSERT(n <= size());
		mpBegin += n;
	}

	constexpr void remove_suffix(size_type n) {
		VDASSERT(n <= size());
		mpEnd -= n;
	}

	void swap(VDStringSpanW& other) {
		auto temp = other;
		other = *this;
		*this = temp;
	}

	// operations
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

	[[nodiscard]] VDStringSpanW subspan(size_type pos) const {
		VDASSERT(pos <= (size_type)(mpEnd - mpBegin));

		return VDStringSpanW(mpBegin + pos, mpEnd);
	}

	[[nodiscard]] const VDStringSpanW subspan(size_type pos, size_type n) const {
		size_type len = (size_type)(mpEnd - mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		const_pointer p = mpBegin + pos;
		return VDStringSpanW(p, p+n);
	}

	[[nodiscard]] int compare(VDStringSpanW s) const {
		size_type l1 = (size_type)(mpEnd - mpBegin);
		size_type l2 = (size_type)(s.mpEnd - s.mpBegin);
		size_type lm = l1 < l2 ? l1 : l2;

		for(size_type i = 0; i < lm; ++i) {
			if (mpBegin[i] != s.mpBegin[i])
				return mpBegin[i] < s.mpBegin[i] ? -1 : +1;
		}

		if (l1 == l2)
			return 0;

		return l1 < l2 ? -1 : +1;
	}

	[[nodiscard]] int compare(size_type pos, size_type n, VDStringSpanW view) const {
		return subspan(pos, n).compare(view);
	}

	[[nodiscard]] int compare(size_type pos1, size_type n1, VDStringSpanW view, size_type pos2, size_type n2) const {
		return subspan(pos1, n1).compare(view.subspan(pos2, n2));
	}

	[[nodiscard]] int compare(const wchar_t *s) const {
		return compare(VDStringSpanW(s));
	}

	[[nodiscard]] int compare(size_type pos, size_type n, const wchar_t *s) const {
		return subspan(pos, n).compare(VDStringSpanW(s));
	}

	[[nodiscard]] int compare(size_type pos1, size_type n1, const wchar_t *s, size_type n2) const {
		return subspan(pos1, n1).compare(VDStringSpanW(s, n2));
	}

	[[nodiscard]]
	bool starts_with(VDStringSpanW src) const {
		size_t n = src.size();

		return !n || (size() >= n && !memcmp(data(), src.data(), n*sizeof(wchar_t)));
	}

	[[nodiscard]]
	bool starts_with(wchar_t c) const {
		return !empty() && front() == c;
	}

	[[nodiscard]]
	bool starts_with(const wchar_t *s) const {
		return starts_with(VDStringSpanW(s));
	}

	[[nodiscard]]
	bool ends_with(wchar_t c) const {
		return !empty() && back() == c;
	}

	[[nodiscard]]
	bool ends_with(const VDStringSpanW& src) const {
		size_t n = src.size();

		return !n || (size() >= n && !memcmp(&*(end() - n), src.data(), n*sizeof(wchar_t)));
	}

	[[nodiscard]]
	bool ends_with(const wchar_t *s) const {
		return ends_with(VDStringSpanW(s));
	}

	[[nodiscard]] bool contains(VDStringSpanW s) const {
		return find(s) != npos;
	}

	[[nodiscard]] bool contains(wchar_t c) const {
		return find(c) != npos;
	}

	[[nodiscard]] bool contains(const wchar_t *s) const {
		return find(s) != npos;
	}

	[[nodiscard]] size_type find(VDStringSpanW s, size_type pos = 0) const {
		return find(s.data(), pos, s.size());
	}

	[[nodiscard]] size_type find(value_type c, size_type pos = 0) const {
		// MERGE NOTE: an empty default span has null pointers.
		if (pos >= size())
			return npos;

		const void *p = wmemchr(mpBegin + pos, c, mpEnd - (mpBegin + pos));

		return p ? (size_type)((const value_type *)p - mpBegin) : npos;
	}

	[[nodiscard]] size_type find(const value_type *s, size_type pos = 0) const {
		return find(s, pos, (size_type)wcslen(s));
	}

	[[nodiscard]] size_type find(const value_type *s, size_type pos, size_type count) const {
		const size_type n = (size_type)(mpEnd - mpBegin);

		if (pos <= n) {
			size_type charsLeft = n - pos;

			if (charsLeft >= count) {
				if (!count)
					return pos;

				size_type stepsLeft = charsLeft - count;
				const value_type *p = mpBegin + pos;

				for(;;) {
					if (p[0] == s[0] && memcmp(p, s, count*sizeof(value_type)) == 0)
						return pos;

					if (!stepsLeft)
						break;

					--stepsLeft;
					++p;
					++pos;
				}
			}
		}

		return npos;
	}

	[[nodiscard]] size_type rfind(VDStringSpanW s, size_type pos = npos) const {
		size_type len = size();
		const size_type n = s.size();

		if (len < n)
			return npos;

		len -= n;
		if (pos > len)
			pos = len;

		for(;;) {
			if (s.compare(VDStringSpanW(mpBegin + pos, n)) == 0)
				return pos;

			if (!pos)
				return npos;

			--pos;
		}
	}

	[[nodiscard]] size_type rfind(wchar_t c, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			if (mpBegin[pos] == c)
				return pos;

			if (!pos)
				return npos;

			--pos;
		}
	}

	[[nodiscard]] size_type rfind(const wchar_t *s, size_type pos, size_type n) const {
		return rfind(VDStringSpanW(s, n), pos);
	}

	[[nodiscard]] size_type rfind(const wchar_t *s, size_type pos = npos) const {
		return rfind(VDStringSpanW(s), pos);
	}

	[[nodiscard]] size_type find_first_of(VDStringSpanW charSet, size_type pos = 0) const {
		const size_type len = size();

		while(pos < len) {
			const wchar_t ch = mpBegin[pos];

			for(wchar_t c : charSet) {
				if (c == ch)
					return pos;
			}

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_first_of(wchar_t c, size_type pos = 0) const {
		return find(c, pos);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos, size_type count) const {
		return find_first_of(VDStringSpanW(charSet, count), pos);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos = 0) const {
		return find_first_of(VDStringSpanW(charSet), pos);
	}

	[[nodiscard]] size_type find_first_not_of(const VDStringSpanW charSet, size_type pos = 0) const {
		const size_type len = size();

		while(pos < len) {
			const wchar_t ch = mpBegin[pos];
			bool valid = true;

			for(wchar_t c : charSet) {
				if (c == ch) {
					valid = false;
					break;
				}
			}

			if (valid)
				return pos;

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_first_not_of(wchar_t c, size_type pos = 0) const {
		const size_type n = (size_type)(mpEnd - mpBegin);

		while(pos < n) {
			if (mpBegin[pos] != c)
				return pos;

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos, size_type n) const {
		return find_first_not_of(VDStringSpanW(charSet, n), pos);
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos = 0) const {
		return find_first_not_of(VDStringSpanW(charSet), pos);
	}

	[[nodiscard]] size_type find_last_of(VDStringSpanW charSet, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			const wchar_t ch = mpBegin[pos];

			for(wchar_t c : charSet) {
				if (c == ch)
					return pos;
			}

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_of(value_type c, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			if (mpBegin[pos] == c)
				return pos;

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_of(const wchar_t *s, size_type pos, size_type n) const {
		return find_last_of(VDStringSpanW(s, n), pos);
	}

	[[nodiscard]] size_type find_last_of(const wchar_t *s, size_type pos = npos) const {
		return find_last_of(VDStringSpanW(s), pos);
	}

	[[nodiscard]] size_type find_last_not_of(VDStringSpanW charSet, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			const wchar_t ch = mpBegin[pos];
			bool valid = true;

			for(wchar_t c : charSet) {
				if (c == ch) {
					valid = false;
					break;
				}
			}

			if (valid)
				return pos;

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_not_of(value_type c, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			if (mpBegin[pos] != c)
				return pos;

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_not_of(const wchar_t *s, size_type pos, size_type n) const {
		return find_last_not_of(VDStringSpanW(s, n), pos);
	}

	[[nodiscard]] size_type find_last_not_of(const wchar_t *s, size_type pos = npos) const {
		return find_last_not_of(VDStringSpanW(s), pos);
	}

	// extensions
	[[nodiscard]] int comparei(const wchar_t *s) const {
		return comparei(VDStringSpanW(s));
	}

	[[nodiscard]] int comparei(const VDStringSpanW& s) const {
		size_type l1 = (size_type)(mpEnd - mpBegin);
		size_type l2 = (size_type)(s.mpEnd - s.mpBegin);
		size_type lm = l1 < l2 ? l1 : l2;

		for(size_type i = 0; i < lm; ++i) {
			wint_t c = towlower(mpBegin[i]);
			wint_t d = towlower(s.mpBegin[i]);

			if (c != d)
				return c < d ? -1 : +1;
		}

		if (l1 == l2)
			return 0;

		return l1 < l2 ? -1 : +1;
	}

	bool split(value_type c, VDStringSpanW& token) {
		size_type pos = find(c);

		if (pos == npos)
			return false;

		token = subspan(0, pos);
		mpBegin += pos+1;
		return true;
	}

protected:
	const_pointer mpBegin = nullptr;
	const_pointer mpEnd = nullptr;
};

[[nodiscard]] inline bool operator==(VDStringSpanW x, VDStringSpanW y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline bool operator==(VDStringSpanW x, const wchar_t *y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline auto operator<=>(VDStringSpanW x, VDStringSpanW y) {
	return x.compare(y) <=> 0;
}

#endif
