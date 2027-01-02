;	Altirra - Atari 800/800XL/5200 emulator
;	Copyright (C) 2026 Avery Lee
;
;	This file is licensed differently than the rest of Altirra, with
;	the following permissive license:
;
;	Copying and distribution of this file, with or without modification,
;	are permitted in any medium without royalty provided the copyright
;	notice and this notice are preserved.  This file is offered as-is,
;	without any warranty.
;
;===============================================================================
; Cartridge test program
;
; This is the test driver program for Altirra's cartridge tests. It assembles
; to a 4K template that is modified and replicated by the builder script
; (makecarttests.py) to produce the final .car files.
;
; Each test cartridge runs as a diagnostic cart and sets up a screen with a
; pass/fail grid for all 256 banking values. Each cell corresponds to either
; a CCTL address for carts that bank by address, and a data value for those
; that bank by the data value written to CCTL. The cart tests currently assume
; 48K RAM due to testing for RAM when cart windows are disabled or absent.
;
; For automated testing, four RTS thunks are placed at the root of the stack
; page called on specific events and suitable for breakpoints. One of these
; is an immediate fail hook for debugging and two are pass/fail hooks on
; completion.
;
; Right slot cart types are supported, but require an 800 OS to recognize and
; boot the right slot cart.
;

		icl		'../shared/hardware.inc'

CHAR_CHECK = $40
CHAR_CROSS = $41
PLAYER_YOFFSET = 32

src_ptr	= $80
		; $81
dst_ptr	= $82
		; $83
linedst	= $84
		; $85
curbank	= $86
chkbank = $87
cctlpos	= $88
dcpos	= $89
fails	= $8A

ramfont		= $0400

player0		= $0a00
player1		= $0a80
player2		= $0b00
player3		= $0b80
playfield	= $0c00

?bank = 0

;===============================================================================
; RTS thunks
;
; These are independent RTS instructions placed at the base of the stack.
; Breakpoints can be set on these addresses to trap specific events.
;
fail_thunk = $0100
reloc_thunk = $0101
completed_pass_thunk = $0102
completed_fail_thunk = $0103

		opt		h-f+

;===============================================================================
; Bank/section ID
;
; These are repeated every 4K and modified by the builder script to uniquely
; tag every 4K. For carts with 8K or 16K banking, the third byte is used as
; a section ID to catch 4K conflicts within each bank.
;
		org		$1000,$b000
		dta		?bank,?bank^$FF,$03

;===============================================================================
; Display list and playfield
;
dlist:
		dta		$70,$70,$70
		dta		$42,a(playfield1)
		dta		$42,a(playfield)
		:18 dta $02
		dta		$41,a(dlist)

playfield1:		;0123456789012345678901234567890123456789
		dta		"  Altirra cartridge test                "*

;===============================================================================
.proc Init
		;clear/init
		sei
		mvx		#0 nmien
		txa
clear_loop:
		sta		0,x
		sta		$100,x
		sta		$d000,x
		sta		$d200,x
		sta		$d400,x
		sta		playfield,x
		sta		playfield+$0100,x
		sta		playfield+$0200,x
		sta		playfield+$0300,x
		sta		player0,x
		sta		player2,x
		inx
		bne		clear_loop
		dex
		txs

		;write RTS thunks
		lda		#{rts}
		sta		fail_thunk
		sta		reloc_thunk
		sta		completed_pass_thunk
		sta		completed_fail_thunk

		;copy all code down to $1000; be flexible with the source address so
		;we can run as right cart
		jsr		reloc_thunk
		lda		$01ff
		ora		#$10
		and		#$f0
		sta		src_ptr+1
		mva		#$10 dst_ptr+1
		ldy		#0
		sty		src_ptr
		sty		dst_ptr
		ldx		#$10
copy_loop:
		mva:rne	(src_ptr),y (dst_ptr),y+
		inc		$81
		inc		$83
		dex
		bne		copy_loop

		;move font to $400
fontcopy_loop:
		mva		$e000,x ramfont+$0000,x
		mva		$e100,x ramfont+$0100,x
		mva		$e200,x ramfont+$0200,x
		mva		$e300,x ramfont+$0300,x
		inx
		bne		fontcopy_loop

		;overwrite first two control characters
		ldx		#15
		mva:rpl	font_check,x ramfont+$0200,x-

		;draw red underlay with players 2/3
		lda		#$ff
		ldx		#63
redfill_loop:
		sta		player2+PLAYER_YOFFSET,x
		sta		player3+PLAYER_YOFFSET,x
		dex
		bpl		redfill_loop

		;jump to RAM code
		jmp		ram_start

ram_start:
		;init display
		lda		#124
		cmp:rne	vcount

		mwa		#dlist dlistl
		mva		#$00 colbk
		mva		#$4a colpf1
		mva		#$94 colpf2
		mva		#$02 chactl
		mva		#>ramfont chbase
		mva		#$08 pmbase
		mva		#$2a dmactl

		;position players 2/3 for red underlay, 0/1 for green overlay
		mva		#$08 prior
		mva		#$02 gractl
		mva		#$3c hposp0
		sta		hposp2
		mva		#$5c hposp1
		sta		hposp3

		lda		#$03
		sta		sizep0
		sta		sizep1
		sta		sizep2
		sta		sizep3

		lda		#$c4
		sta		colpm0
		sta		colpm1

		lda		#$44
		sta		colpm2
		sta		colpm3

		ldx		#18
legend_loop:
		mva		hexdig-3,x playfield+80,x
		jsr		SetLine
		ldy		#2
		lda		hexdig-3,x
		sta		(linedst),y
		dex
		cpx		#2
		bne		legend_loop

		;copy description
		ldx		#39
		mva:rpl	description,x playfield,x-

		;set initial cartridge state
		ldx		test_cctl_init_addr
		lda		test_cctl_init_data
		stx		cctl_init_addr
		sta		$d500
cctl_init_addr = *-2

		;primary bank testing loop

		mva		#0 curbank
		mva		test_cctl_start cctlpos
		mva		test_cctl_start dcpos
bank_loop:
		ldy		curbank
		ldx		preselect,y
		jsr		SelectBank

		ldx		curbank
		jsr		SelectBank

check:
		lda		curbank
		jsr		CheckBank

		;skip post-test if failure has already occurred
		bcs		verify

		;check whether we're using address-based or data-based banking
		bit		test_mode
		bmi		postcheck_data

		;address-based banking -- retest with read and verify depending on
		;whether the cart is supposed to respond to CCTL reads

		;reapply preselected bank
		ldy		curbank
		ldx		preselect,y
		jsr		SelectBank

		;issue read with current bank ID
		ldx		curbank
		lda		$D500,x

		;verify current bank equal to preselect or requested bank (per cart)
		ldx		curbank
		txa
		bit		test_mode
		svs:lda	preselect,x
		jsr		CheckBank
		jmp		verify

postcheck_data:
		;data-based banking -- check if there are any non-valid (unresponded) CCTL
		;addresses, and apply the preselect bank through it to see if it improperly
		;changes banking state

		;check if start==end, which means all CCTL is used (this range is never empty)
		lda		test_cctl_start
		ora		test_cctl_end
		beq		verify

		;check if the next pos to use is at start, and if so warp to end
		ldx		dcpos
		cpx		test_cctl_start
		sne:ldx	test_cctl_end

		;write the preselect bank to invalid CCTL address
		ldy		curbank
		lda		preselect,y
		stx		data_check_bank
		sta		$d500
data_check_bank = *-2

		;bump the data check pos
		inx
		stx		dcpos

		;check that bank is still valid
		lda		curbank
		jsr		CheckBank

verify:
		;save pass/fail state
		php

		;set fail flag
		scc:ror	fails

		;set up screen write addressing from bank ID
		lda		curbank
		lsr
		lsr
		lsr
		lsr
		tax
		inx
		inx
		inx
		jsr		SetLine

		lda		curbank
		and		#$0f
		clc
		adc		#3
		tay

		;print cross if any test failed
		ldx		#CHAR_CROSS
		plp
		php
		bcs		write_char

		;print dash if all tests were don't care
		ldx		#CHAR_CHECK

write_char:
		txa
		sta		(linedst),y

		;write green square if we had a pass
		lda		curbank
		and		#$08
		adc		#$f8
		php
		lda		curbank
		lsr
		lsr
		and		#$3c
		clc
		adc		#PLAYER_YOFFSET
		plp
		scc:ora	#$80
		tay

		plp
		bcs		skip_green
		lda		curbank
		and		#$07
		tax
		lda		bitmask,x
		ora		player0,y
		sta		player0,y
		sta		player0+1,y
		sta		player0+2,y
		sta		player0+3,y
skip_green:

		;next bank
		inc		curbank
		jne		bank_loop

		;call pass or fail hook
		lda		fails
		beq		all_passed
		jsr		completed_fail_thunk
		jmp		any_failed

all_passed:
		jsr		completed_pass_thunk

any_failed:

		;wait two vblanks for the screen to update
		sta		nmires
		bit:rvc	nmist
		sta		nmires
		bit:rvc	nmist

		;stop execution
		jmp		*

hexdig:
		dta		"0123456789ABCDEF"

bitmask:
		dta		$80,$40,$20,$10,$08,$04,$02,$01

font_check:
		dta		%00000011
		dta		%00000011
		dta		%00000110
		dta		%00000110
		dta		%11001100
		dta		%00111100
		dta		%00011000
		dta		%00000000

font_cross:
		dta		%00000000
		dta		%01100110
		dta		%00111100
		dta		%00011000
		dta		%00111100
		dta		%01100110
		dta		%00000000
		dta		%00000000
.endp

;===============================================================================
; Select a cartridge bank.
;
; Input:
;	X = cartridge bank ID to select
;
.proc SelectBank
		bit		test_mode
		bmi		use_cctl_data
		txa
		eor		#$aa

		;use SMC to hit CCTL to avoid a false indexed read cycle
		stx		cctl_write1_addr
		sta		$d500
cctl_write1_addr = *-2
		rts

use_cctl_data:
		ldy		cctlpos
		txa
		sty		cctl_write2_addr
		sta		$d500
cctl_write2_addr = *-2
		iny
		cpy		test_cctl_end
		sne:ldy	test_cctl_start
		sty		cctlpos
		rts
.endp

;===============================================================================
; Test all 16K of cartridge address space for expected contents based on the
; test vectors.
;
; Input:
;	A = cartridge bank ID to check
;
; Output:
;	C=0: cartridge state is consistent with supplied bank ID
;	C=1: cartridge state inconsistent
;
.proc CheckBank
		pha
		tay
		lda		bank8,y
		ldx		#0
		jsr		TestCartState
		pla
		scc:rts

		pha
		tay
		lda		bank9,y
		ldx		#1
		jsr		TestCartState
		pla
		scc:rts

		pha
		tay
		lda		bankA,y
		ldx		#2
		jsr		TestCartState
		pla
		scc:rts

		pha
		tay
		lda		bankB,y
		ldx		#3
		jsr		TestCartState
		pla
		rts
.endp

;===============================================================================
; Test that a 4K cartridge address section has the expected contents.
;
; Input:
;	A = expected bank number ($00-7F)
;	    $80 for don't care
;	    $81 for unknown, but not RAM
;       $C0-FF for RAM
;	X = 4K section ID (0-3)
;
; Output:
;	C=0: Verification successful
;	C=1: Verification failed
;
.proc TestCartState
		pha
		mva		section_msb,x dst_ptr+1
		mvy		#0 dst_ptr

		lda		test_mode
		lsr
		bcs		use_255_banks

		pla
		bpl		verify_rom
		cmp		#$c0
		bcs		verify_ram

		cmp		#$81
		beq		not_ram

		;it's don't care
		clc
		rts

use_255_banks:
		pla
		cmp		#$ff
		beq		verify_ram
		bne		verify_rom

not_ram:
		;we have to be careful to avoid false positives on the 800 split
		;floating data bus -- don't read back a write that was just written
		lda		#$00
		sta		(dst_ptr),y
		lda		#$ff
		iny
		sta		(dst_ptr),y
		dey
		lda		(dst_ptr),y
		bne		ok
		iny
		lda		(dst_ptr),y
		cmp		#$ff
		bne		ok
		beq		fail

verify_ram:
		lda		(dst_ptr),y
		cmp		(dst_ptr),y
		bne		fail

		eor		#$ff
		sta		(dst_ptr),y
		cmp		(dst_ptr),y
		bne		fail

		eor		#$ff
		sta		(dst_ptr),y
		cmp		(dst_ptr),y
		beq		ok

fail:
		jsr		fail_thunk
		sec
		rts

ok:
		clc
		rts

verify_rom:
		ldy		#0
		cmp		(dst_ptr),y
		bne		fail
		eor		#$ff
		iny
		cmp		(dst_ptr),y
		bne		fail
		dey
		sta		(dst_ptr),y
		cmp		(dst_ptr),y
		beq		fail
		ldy		#2
		lda		test_signature8,x
		cmp		(dst_ptr),y
		bne		fail

		clc
		rts

section_msb:
		dta		$80,$90,$A0,$B0
.endp

;===============================================================================
; Set screen output line.
;
; Input:
;	X = row number
;
; Output:
;	linedst = address of line
;
.proc SetLine
		mva		line_table_lo,x linedst
		mva		line_table_hi,x linedst+1
		rts

line_table_lo:
		:19 dta <[playfield+40*#]

line_table_hi:
		:19 dta >[playfield+40*#]
.endp

;===============================================================================
.proc Boot
		rts
.endp

;===============================================================================
; Test vectors (filled in by makecarttests.py)
;
; Each of these has a verification code for each of the 4K cartridge memory
; sections, for all 256 banking codes. By default, the valid codes are:
;
;	$00-7F: Expected bank ID
;	$80:    Don't care
;	$81:	Not RAM
;	$C0-FF:	RAM
;
; For carts that use 255 bank encoding:
;	$00-FE:	Expected bank ID
;	$FF:	RAM
;
		org		$1a00,$ba00

bank8:
		:256 dta $FF

bank9:
		:256 dta $FF

bankA:
		:256 dta $FF

bankB:
		:256 dta $FF

preselect:
		:256 dta $FF

;===============================================================================
; Metadata (filled in by makecarttests.py)
;
		org		$1fc8,$bfc8

description:
				;0123456789012345678901234567890123456789
		dta		"  Type XX: Description                  "

		org		$1ff0,$bff0

test_mode:
		;bit 7 = bank switch uses data of CCTL write instead of address
		;bit 6 = bank switch on CCTL read
		;bit 0 = 255 bank + disable encoding
		dta		$00

		;Initial cartridge bank to apply on startup, as a byte to write to
		;a specific CCTL address.
test_cctl_init_addr:
		dta		$00
test_cctl_init_data:
		dta		$00

		;Valid CCTL start/end range for CCTL write data banking
test_cctl_start:
		dta		$00
test_cctl_end:
		dta		$00

		;Expected sub-bank IDs for each 4K section
test_signature8		dta		$00
test_signature9		dta		$01
test_signatureA		dta		$02
test_signatureB		dta		$03

;===============================================================================
; Cartridge header
;
		org		$1ffa,$bffa

		dta		a(.adr Boot)
		dta		$00			;diagnostic cart
		dta		$80			;cart flags
		dta		a(.adr Init)
