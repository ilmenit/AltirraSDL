//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2026 Avery Lee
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

#include <stdafx.h>
#include <stdexcept>
#include <vd2/system/VDString.h>
#include "test.h"

#define CHECK(str1, str2) AT_TEST_ASSERT((str1) == (str2))
#define CHECKN(str1, str2) AT_TEST_ASSERT((str1) != (str2))

#define DUAL_CHECK(str1, str2) \
	{ \
		using Type = VDStringSpanA; \
		CHECK(str1, str2); \
	} \
	{ \
		using Type = VDStringA; \
		CHECK(str1, str2); \
	}

#define DUAL_CHECKW(str1, str2) \
	{ \
		using Type = VDStringSpanW; \
		CHECK(str1, str2); \
	} \
	{ \
		using Type = VDStringW; \
		CHECK(str1, str2); \
	}


#define CHECK_LT_1(type1, type2, str1, str2) \
	AT_TEST_ASSERT(  (type1)(str1) <  (type2)(str2)); \
	AT_TEST_ASSERT(  (type1)(str1) <= (type2)(str2)); \
	AT_TEST_ASSERT(!((type1)(str1) >  (type2)(str2))); \
	AT_TEST_ASSERT(!((type1)(str1) >= (type2)(str2))); \
	AT_TEST_ASSERT(!((type1)(str1) == (type2)(str2))); \
	AT_TEST_ASSERT( ((type1)(str1) != (type2)(str2))); \
	AT_TEST_ASSERT(  (type1)(str2) >  (type2)(str1)); \
	AT_TEST_ASSERT(  (type1)(str2) >= (type2)(str1)); \
	AT_TEST_ASSERT(!((type1)(str2) <  (type2)(str1))); \
	AT_TEST_ASSERT(!((type1)(str2) <= (type2)(str1))); \
	AT_TEST_ASSERT(!((type1)(str2) == (type2)(str1))); \
	AT_TEST_ASSERT( ((type1)(str2) != (type2)(str1)));

#define CHECK_LT_NARROW(str1, str2) \
	CHECK_LT_1(VDStringA, VDStringA, str1, str2) \
	CHECK_LT_1(VDStringSpanA, VDStringA, str1, str2) \
	CHECK_LT_1(const char *, VDStringA, str1, str2) \
	CHECK_LT_1(VDStringA, VDStringSpanA, str1, str2) \
	CHECK_LT_1(VDStringA, const char *, str1, str2) \
	CHECK_LT_1(VDStringSpanA, VDStringSpanA, str1, str2) \
	CHECK_LT_1(const char *, VDStringSpanA, str1, str2) \
	CHECK_LT_1(VDStringSpanA, const char *, str1, str2)

#define CHECK_LT_WIDE(str1, str2) \
	CHECK_LT_1(VDStringW, VDStringW, str1, str2) \
	CHECK_LT_1(VDStringSpanW, VDStringW, str1, str2) \
	CHECK_LT_1(const wchar_t *, VDStringW, str1, str2) \
	CHECK_LT_1(VDStringW, VDStringSpanW, str1, str2) \
	CHECK_LT_1(VDStringW, const wchar_t *, str1, str2) \
	CHECK_LT_1(VDStringSpanW, VDStringSpanW, str1, str2) \
	CHECK_LT_1(const wchar_t *, VDStringSpanW, str1, str2) \
	CHECK_LT_1(VDStringSpanW, const wchar_t *, str1, str2)

AT_DEFINE_TEST(System_String) {

	///////////////////////////////////////////////////////////////////////////
	// Narrow string tests
	///////////////////////////////////////////////////////////////////////////

	CHECK(VDStringA(), "");
	CHECK(VDStringA("xyz"), "xyz");
	CHECK(VDStringA("xyz").size(), 3);
	CHECKN(VDStringA("xyz", 4), "xyz");
	CHECK(VDStringA(4).size(), 4);
	CHECK(VDStringA(VDStringA()), "");
	CHECK(VDStringA(VDStringA("xyz")), "xyz");

	// operator=
	{
		VDStringA x("xyz");
		VDStringA y("abc");

		x = y;
		y = "123";

		CHECK(x, "abc");
		CHECK(y, "123");
	}

	// resize()
	{
		VDStringA s;
		s.resize(10);
		CHECK(s.size(), 10);
		CHECK(s, VDStringSpanA("\0\0\0\0\0\0\0\0\0\0", 10));
	}
	{
		VDStringA s;
		s.resize(10, 'x');
		CHECK(s, "xxxxxxxxxx");
		s.clear();
		s.resize(5, 'y');
		CHECK(s, "yyyyy");
	}
	{
		VDStringA s;

		try {
			s.resize(0x7FFFFFFF);
			AT_TEST_ASSERT(false);
		} catch(const std::length_error&) {
		}

		try {
			s.resize(~size_t(0) - 10);
			AT_TEST_ASSERT(false);
		} catch(const std::length_error&) {
		}
	}

	// clear()
	{
		VDStringA s;
		s.clear();
		CHECK(s.empty(), true);
		CHECK(s.size(), 0);
		s = "abc";
		s.clear();
		CHECK(s.size(), 0);
	}

	// operator[], at()
	CHECK(VDStringA("xyz")[0], 'x');
	CHECK(VDStringA("xyz")[2], 'z');
	CHECK(VDStringA("xyz").at(0), 'x');
	CHECK(VDStringA("xyz").at(2), 'z');

	// front, back
	CHECK(VDStringA("xyz").front(), 'x');
	CHECK(VDStringA("xyz").back(), 'z');

	// operator+=
	{
		VDStringA s;

		s += VDStringA("");
		CHECK(s, "");
		s += VDStringA("abc");
		CHECK(s, "abc");
		s += VDStringA("def");
		CHECK(s, "abcdef");
		s += VDStringA("ghi");
		CHECK(s, "abcdefghi");
		s += VDStringA("jkl");
		CHECK(s, "abcdefghijkl");

		s += s.subspan(3, 3);
		CHECK(s, "abcdefghijkldef");
	}

	{
		VDStringA s;

		s += "";
		CHECK(s, "");
		s += "abc";
		CHECK(s, "abc");
		s += "def";
		CHECK(s, "abcdef");
		s += "ghi";
		CHECK(s, "abcdefghi");
		s += "jkl";
		CHECK(s, "abcdefghijkl");
		s += s.subspan(3, 3);
		CHECK(s, "abcdefghijkldef");
	}

	{
		VDStringA s;

		for(int i=0; i<10; ++i) {
			CHECK(s, VDStringA("abcdefghij", i));
			s += 'a' + i;
		}
	}

	// append()
	{
		VDStringA s;

		s.append(VDStringA());
		CHECK(s, "");
		s.append(VDStringA("abc"));
		CHECK(s, "abc");
		s.append(VDStringA("def"));
		CHECK(s, "abcdef");
		s.append(VDStringA("ghi"));
		CHECK(s, "abcdefghi");
		s.append(VDStringA("jkl"));
		CHECK(s, "abcdefghijkl");
		s.append(s.subspan(3, 3));
		CHECK(s, "abcdefghijkldef");
		s.append(s.c_str() + 15, s.c_str() + 16);
		CHECK(s, VDStringSpanA("abcdefghijkldef\0", 16));
	}

	{
		VDStringA s;

		s.append(VDStringA("abc"), 0, 0);
		CHECK(s, "");
		s.append(VDStringA("def"), 0, 1);
		CHECK(s, "d");
		s.append(VDStringA("ghi"), 0, 2);
		CHECK(s, "dgh");
		s.append(VDStringA("jkl"), 0, 3);
		CHECK(s, "dghjkl");
		s.append(VDStringA("mno"), 0, 4);
		CHECK(s, "dghjklmno");
		s.append(VDStringA("mno"), 1, 4);
		CHECK(s, "dghjklmnono");
	}

	{
		VDStringA s;

		s.append("a\0b", (VDStringA::size_type)0);
		CHECK(s, VDStringA());
		s.append("a\0b", 4);
		CHECK(s, VDStringA("a\0b", 4));
		s.append("c\0d", 4);
		CHECK(s, VDStringA("a\0b\0c\0d", 8));
		s.append("e\0f", 4);
		CHECK(s, VDStringA("a\0b\0c\0d\0e\0f", 12));
	}

	{
		VDStringA s;

		s.append("");
		CHECK(s, "");
		s.append("abc");
		CHECK(s, "abc");
		s.append("def");
		CHECK(s, "abcdef");
		s.append("ghi");
		CHECK(s, "abcdefghi");
		s.append("jkl");
		CHECK(s, "abcdefghijkl");
	}

	// push_back()
	{
		VDStringA s;

		for(int i=0; i<10; ++i) {
			CHECK(s, VDStringA("abcdefghij", i));
			s.push_back('a' + i);
		}
	}
	{
		VDStringA s;

		s.push_back('a');
		s.push_back('\0');
		s.push_back('a');
		AT_TEST_ASSERT(s.size() == 3);
		AT_TEST_ASSERT(s == VDStringSpanA("a\0a", 3));
	}

	// assign()
	{
		VDStringA s;

		s.assign(VDStringA());
		CHECK(s, "");
		s.assign(VDStringA("xyz"));
		CHECK(s, "xyz");
	}
	{
		VDStringA s;

		s.assign(VDStringA(""), 0, 0);
		CHECK(s, "");
		s.assign(VDStringA("xyz"), 0, 0);
		CHECK(s, "");
		s.assign(VDStringA("xyz"), 2, 3);
		CHECK(s, "z");
		s.assign(VDStringA("xyz"), 0, 3);
		CHECK(s, "xyz");
	}
	{
		VDStringA s;

		s.assign("", (VDStringA::size_type)0);
		CHECK(s, "");
		s.assign("xyz", (VDStringA::size_type)0);
		CHECK(s, "");
		s.assign("xyz", 2);
		CHECK(s, "xy");
		s.assign("xyz", 4);
		CHECK(s, VDStringA("xyz\0", 4));
	}
	{
		VDStringA s, t;
		s.assign(t.c_str(), 1);
		CHECK(s, VDStringA("\0", 1));
	}
	{
		VDStringA s;

		s.assign("");
		CHECK(s, "");
		s.assign("xy");
		CHECK(s, "xy");
		s.assign("xyz");
		CHECK(s, "xyz");
		s.assign("ab");
		CHECK(s, "ab");
	}
	{
		VDStringA s;

		s.assign(0, 'a');
		CHECK(s, "");
		s.assign(1, 'b');
		CHECK(s, "b");
		s.assign(4, 'c');
		CHECK(s, "cccc");
		s.assign(7, 'd');
		CHECK(s, "ddddddd");
		s.assign(1, 'q');
		CHECK(s, "q");
		CHECK(VDStringSpanA(s.c_str()), "q");
		s.assign(0, 'e');
		CHECK(s, "");
	}
	{
		VDStringA s;

		const char s1[]="abc";
		s.assign(s1, s1);
		CHECK(s, "");
		s.assign(s1, s1+2);
		CHECK(s, "ab");
		s.assign(s1+2, s1+2);
		CHECK(s, "");
		s.assign(s1+1, s1+3);
		CHECK(s, "bc");
		s.assign(s1+1, s1+4);
		CHECK(s, VDStringA("bc\0", 3));
	}

	// insert()
	{
		VDStringA s;

		s.insert(s.begin(), 'x');
		CHECK(s, "x");
		s.insert(s.begin(), 'a');
		CHECK(s, "ax");
		s.insert(s.end(), 'b');
		CHECK(s, "axb");
	}

	// erase()
	{
		VDStringA s;

		s.erase();
		CHECK(s, "");
		s.assign("xy");
		s.erase();
		CHECK(s, "");
		s.assign("xy");
		s.erase((VDStringA::size_type)0, 0);
		CHECK(s, "xy");
		s.erase(0, 100);
		CHECK(s, "");
		s.assign("xy");
		s.erase(0, 1);
		CHECK(s, "y");
		s.assign("xy");
		s.erase(1, 40);
		CHECK(s, "x");
		s.assign("abcdefghijklmnopqrstuvwxyz");
		s.erase(23, 2);
		CHECK(s, "abcdefghijklmnopqrstuvwz");
	}
	{
		VDStringA s;

		s.assign("xyz");
		s.erase(s.begin());
		CHECK(s, "yz");
		s.erase(s.begin()+1);
		CHECK(s, "y");
		s.erase(s.begin());
		CHECK(s, "");
	}
	{
		VDStringA s;

		s.assign("xyz");
		s.erase(s.begin(), s.begin() + 3);
		CHECK(s, "");
		s.assign("xyz");
		s.erase(s.begin(), s.begin() + 1);
		CHECK(s, "yz");
		s.assign("xyz");
		s.erase(s.begin() + 2, s.begin() + 2);
		CHECK(s, "xyz");
	}

	// replace
	{
		VDStringA s;

		s.replace(0, 0, "", 0);
		CHECK(s, "");

		s.replace(0, 0, "abc", 3);
		CHECK(s, "abc");

		s.assign("xyz");
		s.replace(0, 0, "", 0);
		CHECK(s, "xyz");

		s.assign("xyz");
		s.replace(0, 100, "", 0);
		CHECK(s, "");

		s.assign("xyz");
		s.replace(3, 0, "abc", 3);
		CHECK(s, "xyzabc");

		s.assign("xyz");
		s.replace(0, 2, "abc", 4);
		CHECK(s, VDStringA("abc\0z", 5));
	}

	// swap
	{
		VDStringA x;
		VDStringA y("abc");

		x.swap(y);
		CHECK(x, "abc");
		CHECK(y, "");

		x.erase();
		x.swap(y);
		CHECK(x, "");
		CHECK(x.capacity(), 0);
		CHECK(y, "");
		CHECK(y.capacity(), 3);
	}

	// c_str
	{
		CHECK(strcmp(VDStringA().c_str(), ""), 0);
		CHECK(strcmp(VDStringA("xyz").c_str(), "xyz"), 0);
	}

	// compare()
	{
		CHECK(VDStringSpanA("").compare("") == 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcdee") > 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcdef") == 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcdeg") < 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcde") > 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcdefg") < 0, true);
		CHECK(VDStringSpanA("abcdef").compare("abcdeeg") > 0, true);
		CHECK(VDStringSpanA("abcdef").compare(0, 5, "abcde") == 0, true);
		CHECK(VDStringSpanA("abcdef").compare(0, 7, "abcdef") == 0, true);
		CHECK(VDStringSpanA("abcdef").compare(0, 7, VDStringSpanA("abcdef")) == 0, true);
		CHECK(VDStringSpanA("abcdef").compare(1, VDStringSpanA::npos, "bcdef") == 0, true);
		CHECK(VDStringSpanA("abcdef").compare(1, 3, VDStringSpanA("abcdxx"), 1, 3) == 0, true);
		CHECK(VDStringSpanA("abcdef").compare(1, 3, "bcdxx", 3) == 0, true);

		CHECK(VDStringSpanA("\x80").compare("\x80") == 0, true);
		CHECK(VDStringSpanA("\x7F").compare("\x80") < 0, true);
		CHECK(VDStringSpanA("\x80").compare("\x7F") > 0, true);
	}

	// starts_with
	{
		CHECK(VDStringSpanA("").starts_with(VDStringSpanA("")), true);
		CHECK(VDStringSpanA("a").starts_with(VDStringSpanA("a")), true);
		CHECK(VDStringSpanA("a").starts_with(VDStringSpanA("b")), false);
		CHECK(VDStringSpanA("ab").starts_with(VDStringSpanA("a")), true);
		CHECK(VDStringSpanA("ab").starts_with(VDStringSpanA("b")), false);
		CHECK(VDStringSpanA("abc").starts_with(VDStringSpanA("ab")), true);
		CHECK(VDStringSpanA("abc").starts_with(VDStringSpanA("ac")), false);
		CHECK(VDStringSpanA("abc").starts_with(VDStringSpanA("bc")), false);
		CHECK(VDStringSpanA("a").starts_with(VDStringSpanA("ab")), false);

		CHECK(VDStringSpanA("a").starts_with('a'), true);
		CHECK(VDStringSpanA("a").starts_with('b'), false);
		CHECK(VDStringSpanA("ab").starts_with('a'), true);
		CHECK(VDStringSpanA("ab").starts_with('b'), false);

		CHECK(VDStringSpanA("").starts_with(""), true);
		CHECK(VDStringSpanA("a").starts_with("a"), true);
		CHECK(VDStringSpanA("ab").starts_with("a"), true);
		CHECK(VDStringSpanA("a").starts_with("ab"), false);
	}

	// ends_with
	{
		CHECK(VDStringSpanA("").ends_with(""), true);
		CHECK(VDStringSpanA("a").ends_with("a"), true);
		CHECK(VDStringSpanA("ab").ends_with("b"), true);
		CHECK(VDStringSpanA("abc").ends_with("bc"), true);
		CHECK(VDStringSpanA("abc").ends_with("bd"), false);
		CHECK(VDStringSpanA("abc").ends_with("ab"), false);
		CHECK(VDStringSpanA("b").ends_with("ab"), false);

		CHECK(VDStringSpanA("a").ends_with('a'), true);
		CHECK(VDStringSpanA("a").ends_with('b'), false);
		CHECK(VDStringSpanA("ab").ends_with('b'), true);
		CHECK(VDStringSpanA("ab").ends_with('a'), false);
		CHECK(VDStringSpanA("ab").ends_with('\0'), false);

		CHECK(VDStringSpanA("").ends_with(VDStringSpanA("")), true);
		CHECK(VDStringSpanA("a").ends_with(VDStringSpanA("a")), true);
		CHECK(VDStringSpanA("ab").ends_with(VDStringSpanA("b")), true);
		CHECK(VDStringSpanA("b").ends_with(VDStringSpanA("ab")), false);
	}

	// contains
	{
		CHECK(VDStringSpanA("").contains(VDStringSpanA("")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("a")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("b")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("z")), false);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("ab")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("abc")), true);
		CHECK(VDStringSpanA("abc").contains(VDStringSpanA("abcd")), false);

		CHECK(VDStringSpanA("abc").contains('a'), true);
		CHECK(VDStringSpanA("abc").contains('b'), true);
		CHECK(VDStringSpanA("abc").contains('z'), false);

		CHECK(VDStringSpanA("").contains(""), true);
		CHECK(VDStringSpanA("abc").contains(""), true);
		CHECK(VDStringSpanA("abc").contains("a"), true);
		CHECK(VDStringSpanA("abc").contains("b"), true);
		CHECK(VDStringSpanA("abc").contains("z"), false);
		CHECK(VDStringSpanA("abc").contains("ab"), true);
		CHECK(VDStringSpanA("abc").contains("abc"), true);
		CHECK(VDStringSpanA("abc").contains("abcd"), false);
	}

	// find
	{
		DUAL_CHECK(Type("abc").find(VDStringSpanA("")), 0);
		DUAL_CHECK(Type("abc").find(VDStringSpanA(""), 3), 3);
		DUAL_CHECK(Type("abc").find(VDStringSpanA(""), 4), Type::npos);
		DUAL_CHECK(Type("abc").find(VDStringSpanA("a")), 0);
		DUAL_CHECK(Type("abc").find(VDStringSpanA("a"), 1), Type::npos);
		DUAL_CHECK(Type("abc").find(VDStringSpanA("c")), 2);
		DUAL_CHECK(Type("abc").find(VDStringSpanA("c"), 1), 2);
		DUAL_CHECK(Type("abc").find(VDStringSpanA("bc")), 1);

		DUAL_CHECK(Type().find('a'), Type::npos);
		DUAL_CHECK(Type("xyz").find('x', 0), 0);
		DUAL_CHECK(Type("xyz").find('x', 1), Type::npos);
		DUAL_CHECK(Type("xyz").find('y', 0), 1);
		DUAL_CHECK(Type("xyz").find('y', 1), 1);
		DUAL_CHECK(Type("xyz").find('y', 2), Type::npos);
		DUAL_CHECK(Type("xyz").find('y', 3), Type::npos);
		DUAL_CHECK(Type("xyz").find('z', 0), 2);
		DUAL_CHECK(Type("xyz").find('z', 1), 2);
		DUAL_CHECK(Type("xyz").find('z', 2), 2);
		DUAL_CHECK(Type("xyz").find('z', 3), Type::npos);

		DUAL_CHECK(Type("abc").find(""), 0);
		DUAL_CHECK(Type("abc").find("", 3), 3);
		DUAL_CHECK(Type("abc").find("", 4), Type::npos);
		DUAL_CHECK(Type("abc").find("a"), 0);
		DUAL_CHECK(Type("abc").find("a", 1), Type::npos);
		DUAL_CHECK(Type("abc").find("c"), 2);
		DUAL_CHECK(Type("abc").find("c", 1), 2);
		DUAL_CHECK(Type("abc").find("bc"), 1);

		DUAL_CHECK(Type("abc").find("abc", 0, 3), 0);
		DUAL_CHECK(Type("abc").find("abc", 0, 2), 0);
		DUAL_CHECK(Type("abc").find("bcz", 1, 2), 1);
		DUAL_CHECK(Type("abc\0def\0ghi", 11).find("def", 0, 4), 4);
		DUAL_CHECK(Type("abc\0defzghi", 11).find("def", 0, 4), Type::npos);
	}

	// rfind
	{
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("")), 3);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA(""), 3), 3);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA(""), 4), 3);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("a")), 0);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("a"), 1), 0);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("c")), 2);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("c"), 2), 2);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("c"), 1), Type::npos);
		DUAL_CHECK(Type("abc").rfind(VDStringSpanA("bc")), 1);

		DUAL_CHECK(Type().rfind('a'), Type::npos);
		DUAL_CHECK(Type("xyz").rfind('x', 0), 0);
		DUAL_CHECK(Type("xyz").rfind('x', 1), 0);
		DUAL_CHECK(Type("xyz").rfind('y', 0), Type::npos);
		DUAL_CHECK(Type("xyz").rfind('y', 1), 1);
		DUAL_CHECK(Type("xyz").rfind('y', 2), 1);
		DUAL_CHECK(Type("xyz").rfind('y', 3), 1);
		DUAL_CHECK(Type("xyz").rfind('z', 0), Type::npos);
		DUAL_CHECK(Type("xyz").rfind('z', 1), Type::npos);
		DUAL_CHECK(Type("xyz").rfind('z', 2), 2);
		DUAL_CHECK(Type("xyz").rfind('z', 3), 2);

		DUAL_CHECK(Type("abc").rfind(""), 3);
		DUAL_CHECK(Type("abc").rfind("", 3), 3);
		DUAL_CHECK(Type("abc").rfind("", 4), 3);
		DUAL_CHECK(Type("abc").rfind("a"), 0);
		DUAL_CHECK(Type("abc").rfind("a", 1), 0);
		DUAL_CHECK(Type("abc").rfind("c"), 2);
		DUAL_CHECK(Type("abc").rfind("c", 2), 2);
		DUAL_CHECK(Type("abc").rfind("c", 1), Type::npos);
		DUAL_CHECK(Type("abc").rfind("bc"), 1);

		DUAL_CHECK(Type("abc").rfind("abc", 0, 3), 0);
		DUAL_CHECK(Type("abc").rfind("abc", 0, 2), 0);
		DUAL_CHECK(Type("abc").rfind("bcz", 1, 2), 1);
		DUAL_CHECK(Type("abc\0def\0ghi", 11).rfind("def", Type::npos, 4), 4);
		DUAL_CHECK(Type("abc\0defzghi", 11).rfind("def", Type::npos, 4), Type::npos);
	}

	// find_first_of
	{
		DUAL_CHECK(Type("abc").find_first_of("a"), 0);
		DUAL_CHECK(Type("abc").find_first_of("b"), 1);
		DUAL_CHECK(Type("abc").find_first_of("ba"), 0);
		DUAL_CHECK(Type("abc").find_first_of("c"), 2);
		DUAL_CHECK(Type("abc").find_first_of("c", 2), 2);
		DUAL_CHECK(Type("abc").find_first_of("c", 3), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of("d"), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of(""), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of("a", 1), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of("ab", 1), 1);
		DUAL_CHECK(Type("abcabc").find_first_of("ab", 2), 3);

		DUAL_CHECK(Type("abc").find_first_of("ba", 0, 1), 1);
		DUAL_CHECK(Type("abc").find_first_of("ba", 2, 1), Type::npos);

		DUAL_CHECK(Type("abc").find_first_of('a'), 0);
		DUAL_CHECK(Type("abc").find_first_of('b'), 1);
		DUAL_CHECK(Type("abc").find_first_of('c'), 2);
		DUAL_CHECK(Type("abc").find_first_of('c', 2), 2);
		DUAL_CHECK(Type("abc").find_first_of('d'), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of('a', 1), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of('b', 1), 1);
		DUAL_CHECK(Type("abcabc").find_first_of('a', 2), 3);
		DUAL_CHECK(Type("abc").find_first_of('\0'), Type::npos);

		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("a")), 0);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("b")), 1);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("ba")), 0);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("c")), 2);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("d")), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("")), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("a"), 1), Type::npos);
		DUAL_CHECK(Type("abc").find_first_of(VDStringSpanA("ab"), 1), 1);
		DUAL_CHECK(Type("abcabc").find_first_of(VDStringSpanA("ab"), 2), 3);
	}

	// find_first_not_of
	{
		DUAL_CHECK(Type("abc").find_first_not_of("a"), 1);
		DUAL_CHECK(Type("abc").find_first_not_of("b"), 0);
		DUAL_CHECK(Type("abc").find_first_not_of("ba"), 2);
		DUAL_CHECK(Type("abc").find_first_not_of("c"), 0);
		DUAL_CHECK(Type("abc").find_first_not_of("c", 2), Type::npos);
		DUAL_CHECK(Type("abc").find_first_not_of("c", 3), Type::npos);
		DUAL_CHECK(Type("abc").find_first_not_of("d"), 0);
		DUAL_CHECK(Type("abc").find_first_not_of(""), 0);
		DUAL_CHECK(Type("abc").find_first_not_of("", 2), 2);
		DUAL_CHECK(Type("abc").find_first_not_of("", 3), Type::npos);
		DUAL_CHECK(Type("abc").find_first_not_of("a", 1), 1);
		DUAL_CHECK(Type("abc").find_first_not_of("ab", 1), 2);
		DUAL_CHECK(Type("abcabc").find_first_not_of("ab", 2), 2);

		DUAL_CHECK(Type("abc").find_first_not_of("ca", 0, 1), 0);
		DUAL_CHECK(Type("abc").find_first_not_of("ca", 2, 1), Type::npos);

		DUAL_CHECK(Type("abc").find_first_not_of('a'), 1);
		DUAL_CHECK(Type("abc").find_first_not_of('b', 2), 2);
		DUAL_CHECK(Type("abc").find_first_not_of('c'), 0);
		DUAL_CHECK(Type("abc").find_first_not_of('c', 2), Type::npos);
		DUAL_CHECK(Type("abc").find_first_not_of('a', 1), 1);
		DUAL_CHECK(Type("abc").find_first_not_of('b', 1), 2);
		DUAL_CHECK(Type("abcabc").find_first_not_of('a', 0), 1);
		DUAL_CHECK(Type("abc").find_first_not_of('\0', 3), Type::npos);

		DUAL_CHECK(Type("abc").find_first_not_of(Type("a")), 1);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("b")), 0);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("ba")), 2);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("c")), 0);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("")), 0);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("a"), 1), 1);
		DUAL_CHECK(Type("abc").find_first_not_of(Type("ab"), 1), 2);
		DUAL_CHECK(Type("abcabc").find_first_not_of(Type("ab"), 1), 2);
	}

	// find_last_of
	{
		DUAL_CHECK(Type("abc").find_last_of("a"), 0);
		DUAL_CHECK(Type("abc").find_last_of("a", 0), 0);
		DUAL_CHECK(Type("abc").find_last_of("a", 1), 0);
		DUAL_CHECK(Type("abc").find_last_of("a", 2), 0);
		DUAL_CHECK(Type("abc").find_last_of("a", 3), 0);
		DUAL_CHECK(Type("abc").find_last_of("b"), 1);
		DUAL_CHECK(Type("abc").find_last_of("ab"), 1);
		DUAL_CHECK(Type("abc").find_last_of("ad"), 0);
		DUAL_CHECK(Type("abc").find_last_of("da"), 0);
		DUAL_CHECK(Type("abc").find_last_of("c"), 2);
		DUAL_CHECK(Type("abc").find_last_of("c", 2), 2);
		DUAL_CHECK(Type("abc").find_last_of("c", 1), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of("d"), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of(""), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of("ab", 1), 1);
		DUAL_CHECK(Type("abcabc").find_last_of("ab", 2), 1);
		DUAL_CHECK(Type("abcabc").find_last_of("ab", 3), 3);
		DUAL_CHECK(Type("abcabc").find_last_of("ab", 4), 4);

		DUAL_CHECK(Type("abc").find_last_of("ba", 0, 1), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of("ba", 2, 1), 1);

		DUAL_CHECK(Type("abc").find_last_of('a'), 0);
		DUAL_CHECK(Type("abc").find_last_of('b'), 1);
		DUAL_CHECK(Type("abc").find_last_of('c'), 2);
		DUAL_CHECK(Type("abc").find_last_of('c', 2), 2);
		DUAL_CHECK(Type("abc").find_last_of('d'), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of('a', 1), 0);
		DUAL_CHECK(Type("abc").find_last_of('b', 1), 1);
		DUAL_CHECK(Type("abcabc").find_last_of('a', 2), 0);
		DUAL_CHECK(Type("abcabc").find_last_of('a', 4), 3);
		DUAL_CHECK(Type("abc").find_last_of('\0'), Type::npos);

		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("a")), 0);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("b")), 1);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("ba")), 1);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("c")), 2);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("d")), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("")), Type::npos);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("a"), 1), 0);
		DUAL_CHECK(Type("abc").find_last_of(VDStringSpanA("ab"), 1), 1);
		DUAL_CHECK(Type("abcabc").find_last_of(VDStringSpanA("ab"), 2), 1);
	}

	// find_last_not_of
	{
		DUAL_CHECK(Type("abc").find_last_not_of("a"), 2);
		DUAL_CHECK(Type("abc").find_last_not_of("b"), 2);
		DUAL_CHECK(Type("abc").find_last_not_of("bc"), 0);
		DUAL_CHECK(Type("abc").find_last_not_of("c"), 1);
		DUAL_CHECK(Type("abc").find_last_not_of("c", 0), 0);
		DUAL_CHECK(Type("abc").find_last_not_of("c", 2), 1);
		DUAL_CHECK(Type("abc").find_last_not_of("c", 3), 1);
		DUAL_CHECK(Type("abc").find_last_not_of("d"), 2);
		DUAL_CHECK(Type("abc").find_last_not_of(""), 2);
		DUAL_CHECK(Type("abc").find_last_not_of("", 2), 2);
		DUAL_CHECK(Type("abc").find_last_not_of("", 3), 2);
		DUAL_CHECK(Type("abc").find_last_not_of("a", 1), 1);
		DUAL_CHECK(Type("abc").find_last_not_of("ab", 1), Type::npos);
		DUAL_CHECK(Type("abcabc").find_last_not_of("ab", 3), 2);

		DUAL_CHECK(Type("abc").find_last_not_of("ca", 0, 1), 0);
		DUAL_CHECK(Type("abc").find_last_not_of("ca", 2, 1), 1);

		DUAL_CHECK(Type("abc").find_last_not_of('a'), 2);
		DUAL_CHECK(Type("abc").find_last_not_of('b', 0), 0);
		DUAL_CHECK(Type("abc").find_last_not_of('c'), 1);
		DUAL_CHECK(Type("abc").find_last_not_of('c', 0), 0);
		DUAL_CHECK(Type("abc").find_last_not_of('a', 1), 1);
		DUAL_CHECK(Type("abc").find_last_not_of('b', 1), 0);
		DUAL_CHECK(Type("abcabc").find_last_not_of('c'), 4);
		DUAL_CHECK(Type("abcabc").find_last_not_of('c', 3), 3);
		DUAL_CHECK(Type("abc").find_last_not_of('\0', 3), 2);

		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("a")), 2);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("b")), 2);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("bc")), 0);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("c")), 1);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("")), 2);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("a"), 1), 1);
		DUAL_CHECK(Type("abc").find_last_not_of(VDStringSpanA("ab"), 1), Type::npos);
		DUAL_CHECK(Type("abcabc").find_last_not_of(VDStringSpanA("ab"), 3), 2);
	}

	// sprintf
	{
		VDStringA s;

		s.sprintf("");
		CHECK(s, "");
		s.sprintf("%d", 12345);
		CHECK(s, "12345");
		s.sprintf("%*c", 65530, ' ');
		AT_TEST_ASSERT(s.size() == 65530 && s.find_first_not_of(' ') == s.npos);
	}

	// trim
	{
		CHECK(VDStringA("abc").trim(" "), "abc");
		CHECK(VDStringA("abc ").trim(" "), "abc");
		CHECK(VDStringA("abc  ").trim(" "), "abc");
		CHECK(VDStringA(" abc").trim(" "), "abc");
		CHECK(VDStringA("  abc").trim(" "), "abc");
		CHECK(VDStringA("  ").trim(" "), "");

		CHECK(VDStringSpanA("abc").trim(" "), "abc");
		CHECK(VDStringSpanA("abc ").trim(" "), "abc");
		CHECK(VDStringSpanA("abc  ").trim(" "), "abc");
		CHECK(VDStringSpanA(" abc").trim(" "), "abc");
		CHECK(VDStringSpanA("  abc").trim(" "), "abc");
		CHECK(VDStringSpanA("  ").trim(" "), "");
	}

	// operator==
	{
		CHECK(VDStringA() == VDStringA(), true);
		CHECK(VDStringA("abc") == VDStringA("abc"), true);
		CHECK(VDStringA("abc") == VDStringA("def"), false);
		CHECK(VDStringA("abc") == VDStringA("abc", 4), false);

		CHECK(VDStringA() == "", true);
		CHECK(VDStringA("abc") == "abc", true);
		CHECK(VDStringA("abc") == "def", false);
		CHECK(VDStringA("abc", 4) == "abc", false);

		CHECK("" == VDStringA(), true);
		CHECK("abc" == VDStringA("abc"), true);
		CHECK("abc" == VDStringA("def"), false);
		CHECK("abc" == VDStringA("abc", 4), false);
	}

	// operator!=
	{
		CHECK(VDStringA() != VDStringA(), false);
		CHECK(VDStringA("abc") != VDStringA("abc"), false);
		CHECK(VDStringA("abc") != VDStringA("def"), true);
		CHECK(VDStringA("abc") != VDStringA("abc", 4), true);

		CHECK(VDStringA() != "", false);
		CHECK(VDStringA("abc") != "abc", false);
		CHECK(VDStringA("abc") != "def", true);
		CHECK(VDStringA("abc", 4) != "abc", true);

		CHECK("" != VDStringA(), false);
		CHECK("abc" != VDStringA("abc"), false);
		CHECK("abc" != VDStringA("def"), true);
		CHECK("abc" != VDStringA("abc", 4), true);
	}

	// operator+
	{
		CHECK(VDStringA() + VDStringA(), "");
		CHECK(VDStringA() + VDStringA("abc"), "abc");
		CHECK(VDStringA("def") + VDStringA(), "def");
		CHECK(VDStringA("def") + VDStringA("abc"), "defabc");

		CHECK(VDStringA() + "", "");
		CHECK(VDStringA() + "abc", "abc");
		CHECK(VDStringA("def") + "", "def");
		CHECK(VDStringA("def") + "abc", "defabc");

		CHECK("" + VDStringA(""), "");
		CHECK("" + VDStringA("abc"), "abc");
		CHECK("def" + VDStringA(""), "def");
		CHECK("def" + VDStringA("abc"), "defabc");

		CHECK(VDStringA() + 'x', "x");
		CHECK(VDStringA("a") + 'x', "ax");
		CHECK(VDStringA("abcdef") + (char)0, VDStringA("abcdef", 7));

		CHECK('x' + VDStringA(), "x");
		CHECK('x' + VDStringA("a"), "xa");
	}

	// relational operators
	{
		CHECK_LT_NARROW("", "a");
		CHECK_LT_NARROW("a", "aa");
		CHECK_LT_NARROW("a", "ab");
		CHECK_LT_NARROW("abac", "abb");
		CHECK_LT_NARROW("A", "a");
	}

	///////////////////////////////////////////////////////////////////////////
	// Narrow string ref tests
	///////////////////////////////////////////////////////////////////////////

	// split
	{
		VDStringSpanA s;
		VDStringSpanA token;

		s = VDStringSpanA();
		CHECK(s.split(',', token), false);
		CHECK(s, "");

		s = VDStringSpanA(",");
		CHECK(s.split(',', token), true);
		CHECK(s, "");
		CHECK(token, "");

		s = VDStringSpanA(",,");
		CHECK(s.split(',', token), true);
		CHECK(s, ",");
		CHECK(token, "");

		s = VDStringSpanA("a");
		CHECK(s.split(',', token), false);

		s = VDStringSpanA("a,,");
		CHECK(s.split(',', token), true);
		CHECK(s, ",");
		CHECK(token, "a");

		s = VDStringSpanA("one,two,three");
		CHECK(s.split(',', token), true);
		CHECK(s, "two,three");
		CHECK(token, "one");
	}

	///////////////////////////////////////////////////////////////////////////
	// Wide string tests
	///////////////////////////////////////////////////////////////////////////

	CHECK(VDStringW(), L"");
	CHECK(VDStringW(L"xyz"), L"xyz");
	CHECK(VDStringW(L"xyz").size(), 3);
	CHECKN(VDStringW(L"xyz", 4), L"xyz");
	CHECK(VDStringW(4).size(), 4);
	CHECK(VDStringW(VDStringW()), L"");
	CHECK(VDStringW(VDStringW(L"xyz")), L"xyz");

	// operator=
	{
		VDStringW x(L"xyz");
		VDStringW y(L"abc");

		x = y;
		y = L"123";

		CHECK(x, L"abc");
		CHECK(y, L"123");
	}

	// resize()
	{
		VDStringW s;
		s.resize(10);
		CHECK(s.size(), 10);
		CHECK(s, VDStringSpanW(L"\0\0\0\0\0\0\0\0\0\0", 10));
	}
	{
		VDStringW s;
		s.resize(10, L'x');
		CHECK(s, L"xxxxxxxxxx");
		s.clear();
		s.resize(5, L'y');
		CHECK(s, L"yyyyy");
	}
	{
		VDStringW s;

		try {
			s.resize(0x7FFFFFFF);
			AT_TEST_ASSERT(false);
		} catch(const std::length_error&) {
		}

		try {
			s.resize(~size_t(0) - 10);
			AT_TEST_ASSERT(false);
		} catch(const std::length_error&) {
		}
	}

	// clear()
	{
		VDStringW s;
		s.clear();
		CHECK(s.empty(), true);
		CHECK(s.size(), 0);
		s = L"abc";
		s.clear();
		CHECK(s.size(), 0);
	}

	// operator[], at()
	CHECK(VDStringW(L"xyz")[0], L'x');
	CHECK(VDStringW(L"xyz")[2], L'z');
	CHECK(VDStringW(L"xyz").at(0), L'x');
	CHECK(VDStringW(L"xyz").at(2), L'z');

	// front, back
	CHECK(VDStringW(L"xyz").front(), L'x');
	CHECK(VDStringW(L"xyz").back(), L'z');

	// operator+=
	{
		VDStringW s;

		s += VDStringW(L"");
		CHECK(s, L"");
		s += VDStringW(L"abc");
		CHECK(s, L"abc");
		s += VDStringW(L"def");
		CHECK(s, L"abcdef");
		s += VDStringW(L"ghi");
		CHECK(s, L"abcdefghi");
		s += VDStringW(L"jkl");
		CHECK(s, L"abcdefghijkl");
	}

	{
		VDStringW s;

		s += L"";
		CHECK(s, L"");
		s += L"abc";
		CHECK(s, L"abc");
		s += L"def";
		CHECK(s, L"abcdef");
		s += L"ghi";
		CHECK(s, L"abcdefghi");
		s += L"jkl";
		CHECK(s, L"abcdefghijkl");
	}

	{
		VDStringW s;

		for(int i=0; i<10; ++i) {
			CHECK(s, VDStringW(L"abcdefghij", i));
			s += L'a' + i;
		}
	}

	// append()
	{
		VDStringW s;

		s.append(VDStringW());
		CHECK(s, L"");
		s.append(VDStringW(L"abc"));
		CHECK(s, L"abc");
		s.append(VDStringW(L"def"));
		CHECK(s, L"abcdef");
		s.append(VDStringW(L"ghi"));
		CHECK(s, L"abcdefghi");
		s.append(VDStringW(L"jkl"));
		CHECK(s, L"abcdefghijkl");
		s.append(s.subspan(3, 3));
		CHECK(s, L"abcdefghijkldef");
		s.append(s.c_str() + 15, s.c_str() + 16);
		CHECK(s, VDStringSpanW(L"abcdefghijkldef\0", 16));
	}

	{
		VDStringW s;

		s.append(VDStringW(L"abc"), 0, 0);
		CHECK(s, L"");
		s.append(VDStringW(L"def"), 0, 1);
		CHECK(s, L"d");
		s.append(VDStringW(L"ghi"), 0, 2);
		CHECK(s, L"dgh");
		s.append(VDStringW(L"jkl"), 0, 3);
		CHECK(s, L"dghjkl");
		s.append(VDStringW(L"mno"), 0, 4);
		CHECK(s, L"dghjklmno");
		s.append(VDStringW(L"mno"), 1, 4);
		CHECK(s, L"dghjklmnono");
	}

	{
		VDStringW s;

		s.append(L"a\0b", (VDStringW::size_type)0);
		CHECK(s, VDStringW());
		s.append(L"a\0b", 4);
		CHECK(s, VDStringW(L"a\0b", 4));
		s.append(L"c\0d", 4);
		CHECK(s, VDStringW(L"a\0b\0c\0d", 8));
		s.append(L"e\0f", 4);
		CHECK(s, VDStringW(L"a\0b\0c\0d\0e\0f", 12));
	}

	{
		VDStringW s;

		s.append(L"");
		CHECK(s, L"");
		s.append(L"abc");
		CHECK(s, L"abc");
		s.append(L"def");
		CHECK(s, L"abcdef");
		s.append(L"ghi");
		CHECK(s, L"abcdefghi");
		s.append(L"jkl");
		CHECK(s, L"abcdefghijkl");
	}

	// push_back()
	{
		VDStringW s;

		for(int i=0; i<10; ++i) {
			CHECK(s, VDStringW(L"abcdefghij", i));
			s.push_back(L'a' + i);
		}
	}
	{
		VDStringW s;

		s.push_back(L'a');
		s.push_back(L'\0');
		s.push_back(L'a');
		AT_TEST_ASSERT(s.size() == 3);
		AT_TEST_ASSERT(s == VDStringSpanW(L"a\0a", 3));
	}

	// assign()
	{
		VDStringW s;

		s.assign(VDStringW());
		CHECK(s, L"");
		s.assign(VDStringW(L"xyz"));
		CHECK(s, L"xyz");
	}
	{
		VDStringW s;

		s.assign(VDStringW(L""), 0, 0);
		CHECK(s, L"");
		s.assign(VDStringW(L"xyz"), 0, 0);
		CHECK(s, L"");
		s.assign(VDStringW(L"xyz"), 2, 3);
		CHECK(s, L"z");
		s.assign(VDStringW(L"xyz"), 0, 3);
		CHECK(s, L"xyz");
	}
	{
		VDStringW s;

		s.assign(L"", (VDStringW::size_type)0);
		CHECK(s, L"");
		s.assign(L"xyz", (VDStringW::size_type)0);
		CHECK(s, L"");
		s.assign(L"xyz", 2);
		CHECK(s, L"xy");
		s.assign(L"xyz", 4);
		CHECK(s, VDStringW(L"xyz\0", 4));
	}
	{
		VDStringW s, t;
		s.assign(t.c_str(), 1);
		CHECK(s, VDStringW(L"\0", 1));
	}
	{
		VDStringW s;

		s.assign(L"");
		CHECK(s, L"");
		s.assign(L"xy");
		CHECK(s, L"xy");
		s.assign(L"xyz");
		CHECK(s, L"xyz");
		s.assign(L"ab");
		CHECK(s, L"ab");
	}
	{
		VDStringW s;

		s.assign(0, L'a');
		CHECK(s, L"");
		s.assign(1, L'b');
		CHECK(s, L"b");
		s.assign(4, L'c');
		CHECK(s, L"cccc");
		s.assign(7, L'd');
		CHECK(s, L"ddddddd");
		s.assign(1, L'q');
		CHECK(s, L"q");
		CHECK(VDStringSpanW(s.c_str()), L"q");
		s.assign(0, L'e');
		CHECK(s, L"");
	}
	{
		VDStringW s;

		const wchar_t s1[]=L"abc";
		s.assign(s1, s1);
		CHECK(s, L"");
		s.assign(s1, s1+2);
		CHECK(s, L"ab");
		s.assign(s1+2, s1+2);
		CHECK(s, L"");
		s.assign(s1+1, s1+3);
		CHECK(s, L"bc");
		s.assign(s1+1, s1+4);
		CHECK(s, VDStringW(L"bc\0", 3));
	}

	// insert()
	{
		VDStringW s;

		s.insert(s.begin(), L'x');
		CHECK(s, L"x");
		s.insert(s.begin(), L'a');
		CHECK(s, L"ax");
		s.insert(s.end(), L'b');
		CHECK(s, L"axb");
		s.insert(1, L"mnop", 4);
		CHECK(s, L"amnopxb");
		s.insert(3, s.c_str() + 6, 2);
		CHECK(s, VDStringSpanW(L"amnb\0opxb", 9));
	}

	// erase()
	{
		VDStringW s;

		s.erase();
		CHECK(s, L"");
		s.assign(L"xy");
		s.erase();
		CHECK(s, L"");
		s.assign(L"xy");
		s.erase((VDStringW::size_type)0, 0);
		CHECK(s, L"xy");
		s.erase(0, 100);
		CHECK(s, L"");
		s.assign(L"xy");
		s.erase(0, 1);
		CHECK(s, L"y");
		s.assign(L"xy");
		s.erase(1, 40);
		CHECK(s, L"x");
		s.assign(L"abcdefghijklmnopqrstuvwxyz");
		s.erase(23, 2);
		CHECK(s, L"abcdefghijklmnopqrstuvwz");
	}
	{
		VDStringW s;

		s.assign(L"xyz");
		s.erase(s.begin());
		CHECK(s, L"yz");
		s.erase(s.begin()+1);
		CHECK(s, L"y");
		s.erase(s.begin());
		CHECK(s, L"");
	}
	{
		VDStringW s;

		s.assign(L"xyz");
		s.erase(s.begin(), s.begin() + 3);
		CHECK(s, L"");
		s.assign(L"xyz");
		s.erase(s.begin(), s.begin() + 1);
		CHECK(s, L"yz");
		s.assign(L"xyz");
		s.erase(s.begin() + 2, s.begin() + 2);
		CHECK(s, L"xyz");
	}

	// replace
	{
		VDStringW s;

		s.replace(0, 0, L"", 0);
		CHECK(s, L"");

		s.replace(0, 0, L"abc", 3);
		CHECK(s, L"abc");

		s.assign(L"xyz");
		s.replace(0, 0, L"", 0);
		CHECK(s, L"xyz");

		s.assign(L"xyz");
		s.replace(0, 100, L"", 0);
		CHECK(s, L"");

		s.assign(L"xyz");
		s.replace(3, 0, L"abc", 3);
		CHECK(s, L"xyzabc");

		s.assign(L"xyz");
		s.replace(0, 2, L"abc", 4);
		CHECK(s, VDStringW(L"abc\0z", 5));
	}

	// swap
	{
		VDStringW x;
		VDStringW y(L"abc");

		x.swap(y);
		CHECK(x, L"abc");
		CHECK(y, L"");

		x.erase();
		x.swap(y);
		CHECK(x, L"");
		CHECK(x.capacity(), 0);
		CHECK(y, L"");
		CHECK(y.capacity(), 3);
	}

	// c_str
	{
		CHECK(wcscmp(VDStringW().c_str(), L""), 0);
		CHECK(wcscmp(VDStringW(L"xyz").c_str(), L"xyz"), 0);
	}

	// compare()
	{
		CHECK(VDStringSpanW(L"").compare(L"") == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcdee") > 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcdef") == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcdeg") < 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcde") > 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcdefg") < 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(L"abcdeeg") > 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(0, 5, L"abcde") == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(0, 7, L"abcdef") == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(0, 7, VDStringSpanW(L"abcdef")) == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(1, VDStringSpanW::npos, L"bcdef") == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(1, 3, VDStringSpanW(L"abcdxx"), 1, 3) == 0, true);
		CHECK(VDStringSpanW(L"abcdef").compare(1, 3, L"bcdxx", 3) == 0, true);
	}

	// starts_with
	{
		CHECK(VDStringSpanW(L"").starts_with(VDStringSpanW(L"")), true);
		CHECK(VDStringSpanW(L"a").starts_with(VDStringSpanW(L"a")), true);
		CHECK(VDStringSpanW(L"a").starts_with(VDStringSpanW(L"b")), false);
		CHECK(VDStringSpanW(L"ab").starts_with(VDStringSpanW(L"a")), true);
		CHECK(VDStringSpanW(L"ab").starts_with(VDStringSpanW(L"b")), false);
		CHECK(VDStringSpanW(L"abc").starts_with(VDStringSpanW(L"ab")), true);
		CHECK(VDStringSpanW(L"abc").starts_with(VDStringSpanW(L"ac")), false);
		CHECK(VDStringSpanW(L"abc").starts_with(VDStringSpanW(L"bc")), false);
		CHECK(VDStringSpanW(L"a").starts_with(VDStringSpanW(L"ab")), false);

		CHECK(VDStringSpanW(L"a").starts_with(L'a'), true);
		CHECK(VDStringSpanW(L"a").starts_with(L'b'), false);
		CHECK(VDStringSpanW(L"ab").starts_with(L'a'), true);
		CHECK(VDStringSpanW(L"ab").starts_with(L'b'), false);

		CHECK(VDStringSpanW(L"").starts_with(L""), true);
		CHECK(VDStringSpanW(L"a").starts_with(L"a"), true);
		CHECK(VDStringSpanW(L"ab").starts_with(L"a"), true);
		CHECK(VDStringSpanW(L"a").starts_with(L"ab"), false);
	}

	// ends_with
	{
		CHECK(VDStringSpanW(L"").ends_with(L""), true);
		CHECK(VDStringSpanW(L"a").ends_with(L"a"), true);
		CHECK(VDStringSpanW(L"ab").ends_with(L"b"), true);
		CHECK(VDStringSpanW(L"abc").ends_with(L"bc"), true);
		CHECK(VDStringSpanW(L"abc").ends_with(L"bd"), false);
		CHECK(VDStringSpanW(L"abc").ends_with(L"ab"), false);
		CHECK(VDStringSpanW(L"b").ends_with(L"ab"), false);

		CHECK(VDStringSpanW(L"a").ends_with(L'a'), true);
		CHECK(VDStringSpanW(L"a").ends_with(L'b'), false);
		CHECK(VDStringSpanW(L"ab").ends_with(L'b'), true);
		CHECK(VDStringSpanW(L"ab").ends_with(L'a'), false);
		CHECK(VDStringSpanW(L"ab").ends_with(L'\0'), false);

		CHECK(VDStringSpanW(L"").ends_with(VDStringSpanW(L"")), true);
		CHECK(VDStringSpanW(L"a").ends_with(VDStringSpanW(L"a")), true);
		CHECK(VDStringSpanW(L"ab").ends_with(VDStringSpanW(L"b")), true);
		CHECK(VDStringSpanW(L"b").ends_with(VDStringSpanW(L"ab")), false);
	}

	// contains
	{
		CHECK(VDStringSpanW(L"").contains(VDStringSpanW(L"")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"a")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"b")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"z")), false);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"ab")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"abc")), true);
		CHECK(VDStringSpanW(L"abc").contains(VDStringSpanW(L"abcd")), false);

		CHECK(VDStringSpanW(L"abc").contains(L'a'), true);
		CHECK(VDStringSpanW(L"abc").contains(L'b'), true);
		CHECK(VDStringSpanW(L"abc").contains(L'z'), false);

		CHECK(VDStringSpanW(L"").contains(L""), true);
		CHECK(VDStringSpanW(L"abc").contains(L""), true);
		CHECK(VDStringSpanW(L"abc").contains(L"a"), true);
		CHECK(VDStringSpanW(L"abc").contains(L"b"), true);
		CHECK(VDStringSpanW(L"abc").contains(L"z"), false);
		CHECK(VDStringSpanW(L"abc").contains(L"ab"), true);
		CHECK(VDStringSpanW(L"abc").contains(L"abc"), true);
		CHECK(VDStringSpanW(L"abc").contains(L"abcd"), false);
	}

	// find
	{
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"")), 0);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L""), 3), 3);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L""), 4), Type::npos);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"a")), 0);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"a"), 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"c")), 2);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"c"), 1), 2);
		DUAL_CHECKW(Type(L"abc").find(VDStringSpanW(L"bc")), 1);

		DUAL_CHECKW(Type().find(L'a'), Type::npos);
		DUAL_CHECKW(Type(L"xyz").find(L'x', 0), 0);
		DUAL_CHECKW(Type(L"xyz").find(L'x', 1), Type::npos);
		DUAL_CHECKW(Type(L"xyz").find(L'y', 0), 1);
		DUAL_CHECKW(Type(L"xyz").find(L'y', 1), 1);
		DUAL_CHECKW(Type(L"xyz").find(L'y', 2), Type::npos);
		DUAL_CHECKW(Type(L"xyz").find(L'y', 3), Type::npos);
		DUAL_CHECKW(Type(L"xyz").find(L'z', 0), 2);
		DUAL_CHECKW(Type(L"xyz").find(L'z', 1), 2);
		DUAL_CHECKW(Type(L"xyz").find(L'z', 2), 2);
		DUAL_CHECKW(Type(L"xyz").find(L'z', 3), Type::npos);

		DUAL_CHECKW(Type(L"abc").find(L""), 0);
		DUAL_CHECKW(Type(L"abc").find(L"", 3), 3);
		DUAL_CHECKW(Type(L"abc").find(L"", 4), Type::npos);
		DUAL_CHECKW(Type(L"abc").find(L"a"), 0);
		DUAL_CHECKW(Type(L"abc").find(L"a", 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find(L"c"), 2);
		DUAL_CHECKW(Type(L"abc").find(L"c", 1), 2);
		DUAL_CHECKW(Type(L"abc").find(L"bc"), 1);

		DUAL_CHECKW(Type(L"abc").find(L"abc", 0, 3), 0);
		DUAL_CHECKW(Type(L"abc").find(L"abc", 0, 2), 0);
		DUAL_CHECKW(Type(L"abc").find(L"bcz", 1, 2), 1);
		DUAL_CHECKW(Type(L"abc\0def\0ghi", 11).find(L"def", 0, 4), 4);
		DUAL_CHECKW(Type(L"abc\0defzghi", 11).find(L"def", 0, 4), Type::npos);
	}

	// rfind
	{
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"")), 3);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L""), 3), 3);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L""), 4), 3);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"a")), 0);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"a"), 1), 0);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"c")), 2);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"c"), 2), 2);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"c"), 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").rfind(VDStringSpanW(L"bc")), 1);

		DUAL_CHECKW(Type().rfind(L'a'), Type::npos);
		DUAL_CHECKW(Type(L"xyz").rfind(L'x', 0), 0);
		DUAL_CHECKW(Type(L"xyz").rfind(L'x', 1), 0);
		DUAL_CHECKW(Type(L"xyz").rfind(L'y', 0), Type::npos);
		DUAL_CHECKW(Type(L"xyz").rfind(L'y', 1), 1);
		DUAL_CHECKW(Type(L"xyz").rfind(L'y', 2), 1);
		DUAL_CHECKW(Type(L"xyz").rfind(L'y', 3), 1);
		DUAL_CHECKW(Type(L"xyz").rfind(L'z', 0), Type::npos);
		DUAL_CHECKW(Type(L"xyz").rfind(L'z', 1), Type::npos);
		DUAL_CHECKW(Type(L"xyz").rfind(L'z', 2), 2);
		DUAL_CHECKW(Type(L"xyz").rfind(L'z', 3), 2);

		DUAL_CHECKW(Type(L"abc").rfind(L""), 3);
		DUAL_CHECKW(Type(L"abc").rfind(L"", 3), 3);
		DUAL_CHECKW(Type(L"abc").rfind(L"", 4), 3);
		DUAL_CHECKW(Type(L"abc").rfind(L"a"), 0);
		DUAL_CHECKW(Type(L"abc").rfind(L"a", 1), 0);
		DUAL_CHECKW(Type(L"abc").rfind(L"c"), 2);
		DUAL_CHECKW(Type(L"abc").rfind(L"c", 2), 2);
		DUAL_CHECKW(Type(L"abc").rfind(L"c", 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").rfind(L"bc"), 1);

		DUAL_CHECKW(Type(L"abc").rfind(L"abc", 0, 3), 0);
		DUAL_CHECKW(Type(L"abc").rfind(L"abc", 0, 2), 0);
		DUAL_CHECKW(Type(L"abc").rfind(L"bcz", 1, 2), 1);
		DUAL_CHECKW(Type(L"abc\0def\0ghi", 11).rfind(L"def", Type::npos, 4), 4);
		DUAL_CHECKW(Type(L"abc\0defzghi", 11).rfind(L"def", Type::npos, 4), Type::npos);
	}

	// find_first_of
	{
		DUAL_CHECKW(Type(L"abc").find_first_of(L"a"), 0);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"b"), 1);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"ba"), 0);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"c"), 2);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"c", 2), 2);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"c", 3), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"d"), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L""), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"a", 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"ab", 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_first_of(L"ab", 2), 3);

		DUAL_CHECKW(Type(L"abc").find_first_of(L"ba", 0, 1), 1);
		DUAL_CHECKW(Type(L"abc").find_first_of(L"ba", 2, 1), Type::npos);

		DUAL_CHECKW(Type(L"abc").find_first_of(L'a'), 0);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'b'), 1);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'c'), 2);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'c', 2), 2);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'd'), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'a', 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'b', 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_first_of(L'a', 2), 3);
		DUAL_CHECKW(Type(L"abc").find_first_of(L'\0'), Type::npos);

		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"a")), 0);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"b")), 1);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"ba")), 0);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"c")), 2);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"d")), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"")), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"a"), 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_of(VDStringSpanW(L"ab"), 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_first_of(VDStringSpanW(L"ab"), 2), 3);
	}

	// find_first_not_of
	{
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"a"), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"b"), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"ba"), 2);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"c"), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"c", 2), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"c", 3), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"d"), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L""), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"", 2), 2);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"", 3), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"a", 1), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"ab", 1), 2);
		DUAL_CHECKW(Type(L"abcabc").find_first_not_of(L"ab", 2), 2);

		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"ca", 0, 1), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L"ca", 2, 1), Type::npos);

		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'a'), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'b', 2), 2);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'c'), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'c', 2), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'a', 1), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'b', 1), 2);
		DUAL_CHECKW(Type(L"abcabc").find_first_not_of(L'a', 0), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(L'\0', 3), Type::npos);

		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"a")), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"b")), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"ba")), 2);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"c")), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"")), 0);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"a"), 1), 1);
		DUAL_CHECKW(Type(L"abc").find_first_not_of(Type(L"ab"), 1), 2);
		DUAL_CHECKW(Type(L"abcabc").find_first_not_of(Type(L"ab"), 1), 2);
	}

	// find_last_of
	{
		DUAL_CHECKW(Type(L"abc").find_last_of(L"a"), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"a", 0), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"a", 1), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"a", 2), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"a", 3), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"b"), 1);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"ab"), 1);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"ad"), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"da"), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"c"), 2);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"c", 2), 2);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"c", 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"d"), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(L""), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"ab", 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(L"ab", 2), 1);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(L"ab", 3), 3);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(L"ab", 4), 4);

		DUAL_CHECKW(Type(L"abc").find_last_of(L"ba", 0, 1), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(L"ba", 2, 1), 1);

		DUAL_CHECKW(Type(L"abc").find_last_of(L'a'), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'b'), 1);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'c'), 2);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'c', 2), 2);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'd'), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'a', 1), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'b', 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(L'a', 2), 0);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(L'a', 4), 3);
		DUAL_CHECKW(Type(L"abc").find_last_of(L'\0'), Type::npos);

		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"a")), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"b")), 1);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"ba")), 1);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"c")), 2);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"d")), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"")), Type::npos);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"a"), 1), 0);
		DUAL_CHECKW(Type(L"abc").find_last_of(VDStringSpanW(L"ab"), 1), 1);
		DUAL_CHECKW(Type(L"abcabc").find_last_of(VDStringSpanW(L"ab"), 2), 1);
	}

	// find_last_not_of
	{
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"a"), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"b"), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"bc"), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"c"), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"c", 0), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"c", 2), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"c", 3), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"d"), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L""), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"", 2), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"", 3), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"a", 1), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"ab", 1), Type::npos);
		DUAL_CHECKW(Type(L"abcabc").find_last_not_of(L"ab", 3), 2);

		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"ca", 0, 1), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L"ca", 2, 1), 1);

		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'a'), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'b', 0), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'c'), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'c', 0), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'a', 1), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'b', 1), 0);
		DUAL_CHECKW(Type(L"abcabc").find_last_not_of(L'c'), 4);
		DUAL_CHECKW(Type(L"abcabc").find_last_not_of(L'c', 3), 3);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(L'\0', 3), 2);

		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"a")), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"b")), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"bc")), 0);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"c")), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"")), 2);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"a"), 1), 1);
		DUAL_CHECKW(Type(L"abc").find_last_not_of(VDStringSpanW(L"ab"), 1), Type::npos);
		DUAL_CHECKW(Type(L"abcabc").find_last_not_of(VDStringSpanW(L"ab"), 3), 2);
	}

	// sprintf
	{
		VDStringW s;

		s.sprintf(L"");
		CHECK(s, L"");
		s.sprintf(L"%d", 12345);
		CHECK(s, L"12345");
		s.sprintf(L"%*lc", 4096, L' ');
		CHECK(s.size(), 4096);
		CHECK(s.find_first_not_of(L' '), s.npos);
	}

	// operator==
	{
		CHECK(VDStringW() == VDStringW(), true);
		CHECK(VDStringW(L"abc") == VDStringW(L"abc"), true);
		CHECK(VDStringW(L"abc") == VDStringW(L"def"), false);
		CHECK(VDStringW(L"abc") == VDStringW(L"abc", 4), false);

		CHECK(VDStringW() == L"", true);
		CHECK(VDStringW(L"abc") == L"abc", true);
		CHECK(VDStringW(L"abc") == L"def", false);
		CHECK(VDStringW(L"abc", 4) == L"abc", false);

		CHECK(L"" == VDStringW(), true);
		CHECK(L"abc" == VDStringW(L"abc"), true);
		CHECK(L"abc" == VDStringW(L"def"), false);
		CHECK(L"abc" == VDStringW(L"abc", 4), false);
	}

	// operator!=
	{
		CHECK(VDStringW() != VDStringW(), false);
		CHECK(VDStringW(L"abc") != VDStringW(L"abc"), false);
		CHECK(VDStringW(L"abc") != VDStringW(L"def"), true);
		CHECK(VDStringW(L"abc") != VDStringW(L"abc", 4), true);

		CHECK(VDStringW() != L"", false);
		CHECK(VDStringW(L"abc") != L"abc", false);
		CHECK(VDStringW(L"abc") != L"def", true);
		CHECK(VDStringW(L"abc", 4) != L"abc", true);

		CHECK(L"" != VDStringW(), false);
		CHECK(L"abc" != VDStringW(L"abc"), false);
		CHECK(L"abc" != VDStringW(L"def"), true);
		CHECK(L"abc" != VDStringW(L"abc", 4), true);
	}

	// operator+
	{
		CHECK(VDStringW() + VDStringW(), L"");
		CHECK(VDStringW() + VDStringW(L"abc"), L"abc");
		CHECK(VDStringW(L"def") + VDStringW(), L"def");
		CHECK(VDStringW(L"def") + VDStringW(L"abc"), L"defabc");

		CHECK(VDStringW() + L"", L"");
		CHECK(VDStringW() + L"abc", L"abc");
		CHECK(VDStringW(L"def") + L"", L"def");
		CHECK(VDStringW(L"def") + L"abc", L"defabc");

		CHECK(L"" + VDStringW(L""), L"");
		CHECK(L"" + VDStringW(L"abc"), L"abc");
		CHECK(L"def" + VDStringW(L""), L"def");
		CHECK(L"def" + VDStringW(L"abc"), L"defabc");

		CHECK(VDStringW() + L'x', L"x");
		CHECK(VDStringW(L"a") + L'x', L"ax");
		CHECK(VDStringW(L"abcdef") + (wchar_t)0, VDStringW(L"abcdef", 7));

		CHECK(L'x' + VDStringW(), L"x");
		CHECK(L'x' + VDStringW(L"a"), L"xa");
	}

	// relational operators
	{
		CHECK_LT_WIDE(L"", L"a");
		CHECK_LT_WIDE(L"a", L"aa");
		CHECK_LT_WIDE(L"a", L"ab");
		CHECK_LT_WIDE(L"abac", L"abb");
		CHECK_LT_WIDE(L"A", L"a");
	}

	///////////////////////////////////////////////////////////////////////////
	// Wide string span tests
	///////////////////////////////////////////////////////////////////////////

	// split
	{
		VDStringSpanW s;
		VDStringSpanW token;

		s = VDStringSpanW();
		CHECK(s.split(L',', token), false);
		CHECK(s, L"");

		s = VDStringSpanW(L",");
		CHECK(s.split(L',', token), true);
		CHECK(s, L"");
		CHECK(token, L"");

		s = VDStringSpanW(L",,");
		CHECK(s.split(L',', token), true);
		CHECK(s, L",");
		CHECK(token, L"");

		s = VDStringSpanW(L"a");
		CHECK(s.split(L',', token), false);

		s = VDStringSpanW(L"a,,");
		CHECK(s.split(L',', token), true);
		CHECK(s, L",");
		CHECK(token, L"a");

		s = VDStringSpanW(L"one,two,three");
		CHECK(s.split(L',', token), true);
		CHECK(s, L"two,three");
		CHECK(token, L"one");
	}

	return 0;
}

#undef CHECK
#undef CHECKN