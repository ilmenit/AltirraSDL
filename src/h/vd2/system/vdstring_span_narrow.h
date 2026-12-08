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

#ifndef f_VD2_SYSTEM_VDSTRING_SPAN_NARROW_H
#define f_VD2_SYSTEM_VDSTRING_SPAN_NARROW_H

#include <iterator>

class VDStringSpanA {
public:
	typedef char					value_type;
	typedef size_t					size_type;
	typedef ptrdiff_t				difference_type;
	typedef value_type&				reference;
	typedef const value_type&		const_reference;
	typedef value_type *			pointer;
	typedef const value_type *		const_pointer;
	typedef pointer					iterator;
	typedef const_pointer			const_iterator;
	typedef std::reverse_iterator<const_iterator>	reverse_iterator;
	typedef std::reverse_iterator<const_iterator>	const_reverse_iterator;

	static inline constexpr auto npos = kVDStringNpos;

	// constructors
	[[nodiscard]] constexpr VDStringSpanA() = default;
	[[nodiscard]] constexpr vdnothrow VDStringSpanA(const VDStringSpanA& src) noexcept = default;

	[[nodiscard]] constexpr vdnothrow VDStringSpanA(const value_type *s, size_type n) noexcept
		: mpBegin(s)
		, mpEnd(s + n)
	{
	}

	[[nodiscard]] constexpr vdnothrow VDStringSpanA(const value_type *s) noexcept
		: mpBegin(s)
	{
		if consteval {
			while(*s)
				++s;

			mpEnd = s;
		} else {
			mpEnd = s + strlen(s);
		}
	}

	[[nodiscard]] constexpr vdnothrow VDStringSpanA(const_pointer s, const_pointer t) noexcept
		: mpBegin(s)
		, mpEnd(t)
	{
	}

	[[nodiscard]] inline vdnothrow VDStringSpanA(const VDStringA& s) noexcept;

	[[nodiscard]] VDStringSpanA(std::nullptr_t) = delete;

	// assignment operators
	vdnothrow constexpr VDStringSpanA& operator=(const VDStringSpanA&) noexcept = default;

	// iterators
	[[nodiscard]] constexpr const_iterator begin() const { return mpBegin; }
	[[nodiscard]] constexpr const_iterator cbegin() const { return mpBegin; }
	[[nodiscard]] constexpr const_iterator end() const { return mpEnd; }
	[[nodiscard]] constexpr const_iterator cend() const { return mpEnd; }
	[[nodiscard]] constexpr const_reverse_iterator rbegin() const { return const_reverse_iterator(mpEnd); }
	[[nodiscard]] constexpr const_reverse_iterator crbegin() const { return const_reverse_iterator(mpEnd); }
	[[nodiscard]] constexpr const_reverse_iterator rend() const { return const_reverse_iterator(mpBegin); }
	[[nodiscard]] constexpr const_reverse_iterator crend() const { return const_reverse_iterator(mpBegin); }

	// element access
	[[nodiscard]] constexpr const_reference operator[](size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }
	[[nodiscard]] constexpr const_reference at(size_type pos) const { VDASSERT(pos < (size_type)(mpEnd - mpBegin)); return mpBegin[pos]; }

	[[nodiscard]] constexpr const_reference front() const { VDASSERT(mpBegin != mpEnd); return *mpBegin; }
	[[nodiscard]] constexpr const_reference back() const { VDASSERT(mpBegin != mpEnd); return mpEnd[-1]; }
	[[nodiscard]] constexpr const_pointer data() const { return mpBegin; }

	// capacity
	[[nodiscard]] constexpr size_type size() const { return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] constexpr size_type length() const { return (size_type)(mpEnd - mpBegin); }
	[[nodiscard]] constexpr size_type max_size() const { return ~size_type(0); }
	[[nodiscard]] constexpr bool empty() const { return mpBegin == mpEnd; }

	// modifiers
	constexpr void remove_prefix(size_t n) {
		VDASSERT(n <= size());

		mpBegin += n;
	}

	constexpr void remove_suffix(size_t n) {
		VDASSERT(n <= size());

		mpEnd -= n;
	}

	constexpr void swap(VDStringSpanA& other) {
		auto temp = other;
		other = *this;
		*this = temp;
	}

	// 21.3.6 string operations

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

	[[nodiscard]] int compare(VDStringSpanA s) const {
		size_type l1 = (size_type)(mpEnd - mpBegin);
		size_type l2 = (size_type)(s.mpEnd - s.mpBegin);
		size_type lm = l1 < l2 ? l1 : l2;

		int r = lm ? memcmp(mpBegin, s.mpBegin, lm) : 0;
		if (r)
			return r;

		if (l1 == l2)
			return 0;

		return l1 < l2 ? -1 : 1;
	}

	[[nodiscard]] int compare(size_type pos, size_type n, VDStringSpanA view) const {
		return subspan(pos, n).compare(view);
	}

	[[nodiscard]] int compare(size_type pos1, size_type n1, VDStringSpanA view, size_type pos2, size_type n2) const {
		return subspan(pos1, n1).compare(view.subspan(pos2, n2));
	}

	[[nodiscard]] int compare(const char *s) const {
		return compare(VDStringSpanA(s));
	}

	[[nodiscard]] int compare(size_type pos, size_type n, const char *s) const {
		return subspan(pos, n).compare(VDStringSpanA(s));
	}

	[[nodiscard]] int compare(size_type pos1, size_type n1, const char *s, size_type n2) const {
		return subspan(pos1, n1).compare(VDStringSpanA(s, n2));
	}

	[[nodiscard]]
	bool starts_with(VDStringSpanA src) const {
		size_t n = src.size();

		return !n || (size() >= n && !memcmp(data(), src.data(), n));
	}

	[[nodiscard]]
	bool starts_with(char c) const {
		return !empty() && front() == c;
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

	[[nodiscard]] bool contains(VDStringSpanA s) const {
		return find(s) != npos;
	}

	[[nodiscard]] bool contains(char c) const {
		return find(c) != npos;
	}

	[[nodiscard]] bool contains(const char *s) const {
		return find(s) != npos;
	}

	[[nodiscard]] size_type find(VDStringSpanA s, size_type pos = 0) const {
		return find(s.data(), pos, s.size());
	}

	[[nodiscard]] size_type find(value_type c, size_type pos = 0) const {
		// MERGE NOTE: an empty default span has null pointers.
		if (pos >= size())
			return npos;

		const void *p = memchr(mpBegin + pos, c, mpEnd - (mpBegin + pos));

		return p ? (size_type)((const value_type *)p - mpBegin) : npos;
	}

	[[nodiscard]] size_type find(const value_type *s, size_type pos = 0) const {
		return find(s, pos, (size_type)strlen(s));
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

	[[nodiscard]] size_type rfind(VDStringSpanA s, size_type pos = npos) const {
		size_type len = size();
		const size_type n = s.size();

		if (len < n)
			return npos;

		len -= n;
		if (pos > len)
			pos = len;

		for(;;) {
			if (s.compare(VDStringSpanA(mpBegin + pos, n)) == 0)
				return pos;

			if (!pos)
				return npos;

			--pos;
		}
	}

	[[nodiscard]] size_type rfind(char c, size_type pos = npos) const {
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

	[[nodiscard]] size_type rfind(const char *s, size_type pos, size_type n) const {
		return rfind(VDStringSpanA(s, n), pos);
	}

	[[nodiscard]] size_type rfind(const char *s, size_type pos = npos) const {
		return rfind(VDStringSpanA(s), pos);
	}

	[[nodiscard]] size_type find_first_of(VDStringSpanA charSet, size_type pos = 0) const {
		return find_first_of(VDCharMaskA(charSet.data(), charSet.size()), pos);
	}
	[[nodiscard]] size_type find_first_of(char c, size_type pos = 0) const {
		return find(c, pos);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos, size_type count) const {
		return find_first_of(VDCharMaskA(charSet, count), pos);
	}

	[[nodiscard]] size_type find_first_of(const value_type *charSet, size_type pos = 0) const {
		return find_first_of(VDCharMaskA(charSet), pos);
	}

	[[nodiscard]] size_type find_first_of(const VDCharMaskA& charMask, size_type pos = 0) const {
		const size_type n = (size_type)(mpEnd - mpBegin);

		while(pos < n) {
			value_type c = mpBegin[pos];

			if (charMask.flags[(unsigned char)c])
				return pos;

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_first_not_of(const VDStringSpanA charSet, size_type pos = 0) const {
		return find_first_not_of(VDCharMaskA(charSet.data(), charSet.size()), pos);
	}

	[[nodiscard]] size_type find_first_not_of(char c, size_type pos = 0) const {
		const size_type n = (size_type)(mpEnd - mpBegin);

		while(pos < n) {
			if (mpBegin[pos] != c)
				return pos;

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos, size_type n) const {
		return find_first_not_of(VDCharMaskA(charSet, n), pos);
	}

	[[nodiscard]] size_type find_first_not_of(const value_type *charSet, size_type pos = 0) const {
		return find_first_not_of(VDCharMaskA(charSet), pos);
	}

	[[nodiscard]] size_type find_first_not_of(const VDCharMaskA& charMask, size_type pos = 0) const {
		const size_type n = (size_type)(mpEnd - mpBegin);

		while(pos < n) {
			value_type c = mpBegin[pos];

			if (!charMask.flags[(unsigned char)c])
				return pos;

			++pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_of(VDStringSpanA s, size_type pos = npos) const {
		return find_last_of(VDCharMaskA(s.data(), s.size()), pos);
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

	[[nodiscard]] size_type find_last_of(const char *s, size_type pos, size_type n) const {
		return find_last_of(VDCharMaskA(s, n), pos);
	}

	[[nodiscard]] size_type find_last_of(const char *s, size_type pos = npos) const {
		return find_last_of(VDCharMaskA(s), pos);
	}

	[[nodiscard]] size_type find_last_of(const VDCharMaskA& charSet, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			if (charSet.flags[(unsigned char)mpBegin[pos]])
				return pos;

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	[[nodiscard]] size_type find_last_not_of(VDStringSpanA s, size_type pos = npos) const {
		return find_last_not_of(VDCharMaskA(s.data(), s.size()), pos);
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

	[[nodiscard]] size_type find_last_not_of(const char *s, size_type pos, size_type n) const {
		return find_last_not_of(VDCharMaskA(s, n), pos);
	}

	[[nodiscard]] size_type find_last_not_of(const char *s, size_type pos = npos) const {
		return find_last_not_of(VDCharMaskA(s), pos);
	}

	[[nodiscard]] size_type find_last_not_of(const VDCharMaskA& charSet, size_type pos = npos) const {
		const size_type len = size();
		if (!len)
			return npos;

		if (pos >= len)
			pos = len - 1;

		for(;;) {
			if (!charSet.flags[(unsigned char)mpBegin[pos]])
				return pos;

			if (!pos)
				break;

			--pos;
		}

		return npos;
	}

	// extensions

	[[nodiscard]] int comparei(const char *s) const {
		return comparei(VDStringSpanA(s));
	}

	[[nodiscard]] int comparei(const VDStringSpanA& s) const {
		size_type l1 = (size_type)(mpEnd - mpBegin);
		size_type l2 = (size_type)(s.mpEnd - s.mpBegin);
		size_type lm = l1 < l2 ? l1 : l2;

		const char *p = mpBegin;
		const char *q = s.mpBegin;

		while(lm--) {
			const unsigned char c = tolower((unsigned char)*p++);
			const unsigned char d = tolower((unsigned char)*q++);

			if (c != d)
				return (int)c - (int)d;
		}

		if (l1 == l2)
			return 0;

		return l1 < l2 ? -1 : 1;
	}

	[[nodiscard]] const VDStringSpanA trim(const value_type *s) const {
		return trim(VDCharMaskA(s));
	}

	[[nodiscard]] const VDStringSpanA trim(const VDCharMaskA& charMask) const {
		return trim_start(charMask).trim_end(charMask);
	}

	[[nodiscard]] const VDStringSpanA trim_start(const value_type *s) const {
		return trim_start(VDCharMaskA(s));
	}

	[[nodiscard]] const VDStringSpanA trim_start(const VDCharMaskA& charMask) const {
		const value_type *p = mpBegin;
		const value_type *q = mpEnd;

		while(p != q && charMask.flags[(unsigned char)*p])
			++p;

		return VDStringSpanA(p, q);
	}

	[[nodiscard]] const VDStringSpanA trim_end(const value_type *s) const {
		return trim_end(VDCharMaskA(s));
	}

	[[nodiscard]] const VDStringSpanA trim_end(const VDCharMaskA& charMask) const {
		const value_type *p = mpBegin;
		const value_type *q = mpEnd;

		while(p != q && charMask.flags[(unsigned char)q[-1]])
			--q;

		return VDStringSpanA(p, q);
	}

	[[nodiscard]] const VDStringSpanA subspan(size_type pos = 0, size_type n = npos) const {
		size_type len = (size_type)(mpEnd - mpBegin);
		VDASSERT(pos <= len);

		len -= pos;
		if (n > len)
			n = len;

		const_pointer p = mpBegin + pos;
		return VDStringSpanA(p, p+n);
	}

	//////////////

	bool split(value_type c, VDStringSpanA& token) {
		size_type pos = find(c);

		if (pos == npos)
			return false;

		token = subspan(0, pos);
		mpBegin += pos+1;
		return true;
	}

private:
	const_pointer mpBegin = nullptr;
	const_pointer mpEnd = nullptr;
};

[[nodiscard]] inline bool operator==(VDStringSpanA x, VDStringSpanA y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline bool operator==(VDStringSpanA x, const char *y) {
	return x.compare(y) == 0;
}

[[nodiscard]] inline auto operator<=>(VDStringSpanA x, VDStringSpanA y) {
	return x.compare(y) <=> 0;
}

#endif
