//	Altirra - Atari 800/800XL/5200 emulator
//	Application base library - OutputDebugString hook
//	Copyright (C) 2025 Avery Lee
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
#include <vd2/system/vdtypes.h>

#if defined(WIN32) && defined(ATNRELEASE) && (defined(VD_CPU_X64) || defined(VD_CPU_ARM64)) && !defined(VD_COMPILER_GCC)

#include <windows.h>
#include <intrin.h>
#include <vd2/system/binary.h>
#include <vd2/system/VDString.h>

extern "C" {
	void *g_pATOutputDebugStringWFwd;
}

extern "C" void __stdcall ATPatchedOutputDebugStringW(const wchar_t *str);
extern "C" void __cdecl ATPatchedOutputDebugStringWFwd1(const wchar_t *str);

void ATSetOutputDebugStringFilter() {
	HMODULE kernel32 = GetModuleHandleW(L"kernelbase");
	FARPROC fp = GetProcAddress(kernel32, "OutputDebugStringW");

	if (!fp)
		return;

	// Hook OutputDebugStringW() because Microsoft can't be bothered to clean
	// up the debug spew emitted by release build Windows 11 DLLs.
	//
	// For now, we're lazy and just look for the current pattern in Windows
	// 11 x64:
	//
	//	12 x int3
	//	48 8B C4  mov rax,rsp
	//
	// We need to replace it with:
	//
	//	48 B8 xxxxxxxx xxxxxxxx		movabs rax, addr
	//	FF E0						jmp rax
	//	EB F2						jmp *-14
	//
	// However, on ARM64 systems emulating x64, the call is a fast forward
	// sequence (FFS) instead:
	//
	// https://learn.microsoft.com/en-us/windows/arm/arm64ec-abi#fast-forward-sequences
	//
	//	48 8B C4             mov   rax,rsp
	//	48 89 58 20          mov   qword ptr [rax+20h],rbx
	//	55                   push  rbp
	//	5D                   pop   rbp
	//	E9 xx xx xx xx       jmp   addr
	//
	// This would be hotpatchable as above except that there are only two bytes
	// before the entry point. Instead, we simply just stomp the whole function and
	// hope it isn't executing on another thread literally at the same moment. For
	// this, it's fine.
	//
	// For Windows 11 ARM64, we expect and overwrite this sequence, which signs the
	// return address and establishes the stack frame:
	//
	//	D503237F             pacibsp
	//	A9BF53F3             stp         x19,x20,[sp,#-0x10]!
	//	A9BA7BFD             stp         fp,lr,[sp,#-0x60]!
	//	910003FD             mov         fp,sp

	MEMORY_BASIC_INFORMATION mbi {};
	if (!VirtualQuery((void *)fp, &mbi, sizeof mbi))
		return;

	// check that the region is in executable image code
	if (!(mbi.State & MEM_COMMIT))
		return;

	if (!(mbi.AllocationProtect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
		return;

	if (mbi.Type != MEM_IMAGE)
		return;

	// Check that we have enough space around the patch site within the same
	// memory region:
	//
	//	x64		12 before, 3 after
	//	x64emu	0 before, 12 after
	//	arm64	0 before, 16 after

#if defined(VD_CPU_X64)
	static constexpr uint32_t kNeededBytesBefore = 12;
	static constexpr uint32_t kNeededBytesAfter = 12;
#elif defined(VD_CPU_ARM64)
	static constexpr uint32_t kNeededBytesBefore = 0;
	static constexpr uint32_t kNeededBytesAfter = 16;
#endif

	const uintptr_t fpAddr = (uintptr_t)fp;
	const uintptr_t regionBase = (uintptr_t)mbi.BaseAddress;

	if (fpAddr < regionBase)
		return;

	const uint32_t regionOffset = fpAddr - regionBase;
	if (regionOffset < kNeededBytesBefore)
		return;

	if (regionOffset >= mbi.RegionSize || mbi.RegionSize - regionOffset < kNeededBytesAfter)
		return;

	// double check that all bytes are as we expect

#if defined(VD_CPU_X64)
	static constexpr uint8 kX64CheckBytes[] {
		0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
		0x48, 0x8B, 0xC4
	};

	static constexpr uint8 kX64EmuCheckBytes[] {
		0x48, 0x8B, 0xC4,
		0x48, 0x89, 0x58, 0x20,
		0x55,
		0x5D,
		0xE9,	// 4 unspecified bytes after this
	};

	if (!memcmp((char *)fp - 12, kX64CheckBytes, 15)) {		// native X64
		// change protection
		char *patchBase = (char *)fp - 12;
		DWORD oldProtect = 0;

		if (!VirtualProtect(patchBase, 15, PAGE_EXECUTE_READWRITE, &oldProtect))
			return;

		// cache the forwarding pointer
		g_pATOutputDebugStringWFwd = patchBase + 15;

		// write the patch instructions
		VDWriteUnalignedLEU16(patchBase, 0xB848);
		VDWriteUnalignedLEU64(patchBase+2, (uint64)ATPatchedOutputDebugStringW);
		VDWriteUnalignedLEU16(patchBase+10, 0xE0FF);

		// interlocked write the final JMP instruction
		_InterlockedExchange16((volatile short *)(patchBase + 12), (short)0xF2EB);

		// restore protection
		DWORD dummy = 0;
		VirtualProtect(patchBase, 15, oldProtect, &dummy);
	} else if (!memcmp((void *)fp, kX64EmuCheckBytes, 10)) {			// emulated X64
		// change protection
		char *patchBase = (char *)fp;
		DWORD oldProtect = 0;

		if (!VirtualProtect(patchBase, 12, PAGE_EXECUTE_READWRITE, &oldProtect))
			return;

		// cache the forwarding pointer
		g_pATOutputDebugStringWFwd = patchBase + 14 + VDReadUnalignedLES32(patchBase + 10);

		// write the patch instructions
		VDWriteUnalignedLEU16(patchBase, 0xB848);
		VDWriteUnalignedLEU64(patchBase+2, (uint64)ATPatchedOutputDebugStringW);
		VDWriteUnalignedLEU16(patchBase+10, 0xE0FF);

		// restore protection
		DWORD dummy = 0;
		VirtualProtect(patchBase, 12, oldProtect, &dummy);
	}
#elif defined(VD_CPU_ARM64)
	static constexpr uint32_t kARM64CheckBytes[] {
		0xD503237F,
		0xA9BF53F3,
		0xA9BA7BFD,
		0x910003FD,
	};

	if (!memcmp(fp, kARM64CheckBytes, 16)) {
		// change protection
		char *patchBase = (char *)fp;
		DWORD oldProtect = 0;

		if (!VirtualProtect(patchBase, 16, PAGE_EXECUTE_READWRITE, &oldProtect))
			return;

		// cache the forwarding pointer
		g_pATOutputDebugStringWFwd = patchBase + 16;

		// write the patch instructions

		uint32_t kPatchARM64[] {
			0x58000041,		//			ldr x1,nextaddr
			0xD61F0020,		//			br x1
			0x00000000,		// nextaddr dcq 0
			0x00000000
		};

		VDWriteUnalignedLEU64(&kPatchARM64[2], (uint64)ATPatchedOutputDebugStringW);

		// just do a plain write -- we can't guarantee atomicity on ARMv8 if the 16 bytes is unaligned
		memcpy(patchBase, kPatchARM64, 16);

		// restore protection
		DWORD dummy = 0;
		VirtualProtect(patchBase, 16, oldProtect, &dummy);

		// flush instruction cache in case routine is in I$
		FlushInstructionCache(GetCurrentProcess(), patchBase, 16);
	}
#endif
}

extern "C" void __stdcall ATPatchedOutputDebugStringW(const wchar_t *str) {
	struct Prefix {
		constexpr Prefix(const wchar_t *s) : mpStr(s) {
			mLen = 0;

			while(s[mLen])
				++mLen;
		}

		size_t mLen = 0;
		const wchar_t *mpStr = nullptr;
	};

	// We are looking to reject strings like this:
	//
	// onecore\windows\directx\database\helperlibrary\lib\directxdatabasequeryimpl.cpp(291)\directxdatabasehelper.dll!00007FFD2934A12D: (caller: 00007FFD29349F8F) ReturnHr(1) tid(207c) 80070490 Element not found.

	static constexpr Prefix kPrefixes[] {
		L"onecore",
		L"shell\\",
		L"mincore\\",
	};

	bool found = false;

	for(const Prefix& prefix : kPrefixes) {
		if (!wcsncmp(str, prefix.mpStr, prefix.mLen)) {
			found = true;
			break;
		}
	}

	if (found) {
		const wchar_t *check = wcsstr(str, L": (caller: ");

		if (check) {
			if (wcsstr(check, L"ReturnHr("))
				return;

			if (wcsstr(check, L"LogHr("))
				return;
		}
	}

	ATPatchedOutputDebugStringWFwd1(str);
}

#else

void ATSetOutputDebugStringFilter() {
}

#endif
