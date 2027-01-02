;	Altirra - Atari 800/800XL/5200 emulator
;	Application base library - OutputDebugString patch thunk
;	Copyright (C) 2025 Avery Lee
;
;	This program is free software; you can redistribute it and/or modify
;	it under the terms of the GNU General Public License as published by
;	the Free Software Foundation; either version 2 of the License, or
;	(at your option) any later version.
;
;	This program is distributed in the hope that it will be useful,
;	but WITHOUT ANY WARRANTY; without even the implied warranty of
;	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
;	GNU General Public License for more details.
;
;	You should have received a copy of the GNU General Public License along
;	with this program. If not, see <http://www.gnu.org/licenses/>.

		area	.text,code, readonly

		extern	g_pATOutputDebugStringWFwd

ATPatchedOutputDebugStringWFwd1 function
		export	ATPatchedOutputDebugStringWFwd1

		;execute instructions we overwrote from the prologue of OutputDebugStringW
		pacibsp							;apply PAC to return address
		stp		x19,x20,[sp,#-0x10]!	;save x19-x20
		stp		fp,lr,[sp,#-0x60]!		;save frame pointer and return address
		mov		fp,sp					;establish frame

		;jump to original routine
		adrp	x19, g_pATOutputDebugStringWFwd
		ldr		x19, [x19, g_pATOutputDebugStringWFwd]
		br		x19

		endfunc

		end
