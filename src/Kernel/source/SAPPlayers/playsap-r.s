;	Altirra - Atari 800/800XL/5200 emulator
;	SAP type R player
;	Copyright (C) 2008-2015 Avery Lee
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
;	You should have received a copy of the GNU General Public License
;	along with this program; if not, write to the Free Software
;	Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

		icl		'hardware.inc'

		org		$0800

vcountsPerTick	dta		0
stereo			dta		0

playfield:		;0123456789012345678901234567890123456789
		dta		"  Name:                                 "
		dta		"  Author:                               "
		dta		"  Time:   "
timestamp:
		dta		          "00:00:00 / 00:00:00   PAL     "

dlist:
		:7 dta	$70
		dta		$42,a(playfield)
		dta		$02
		dta		$70
		dta		$02
		dta		$41,a(dlist)

;==========================================================================
linecount	= $80
lineaccum	= $81
lastvcount	= $82
secondcnt	= $83
			; $84

;average between NTSC and PAL (~0.5% off ideal)
VCOUNTS_PER_SEC = 15628/2

;==========================================================================
.proc Main
		;turn off interrupts
		sei
		mva		#0 nmien

		;clear zp
		tax
		sta:rpl	$80,x+

		;wait for VBI
		lda		#248/2
		cmp:rne	vcount

		;set up display
		mva		#$2e dmactl
		mva		#$e0 chbase
		mwa		#dlist dlistl
		mva		#0 colbk
		sta		colpf2
		sta		vdelay
		mva		#$0e colpf1

		;detect ANTIC type
		ldx		#0
detloop:
		lda		vcount
		cmp		#248/2
		bcc		detdone
		tax
		bcs		detloop
detdone:

		lda		#312/2
		cpx		#282/2
		bcs		is_pal
		lda		#262/2
is_pal:
		sta		linecount

		;ensure POKEY inited
		lda		#3
		sta		skctl
		sta		skctl+$10

		;setup missiles
		mva		#>missiles pmbase
		mva		#$01 prior
		mva		#$00 sizem
		lda		#3
		sta		sizep0
		sta		sizep1
		sta		sizep2
		sta		sizep3
		mva		#3 gractl
		lda		#0
		tax
pmclear_loop:
		sta		missiles,x
		sta		player0,x
		sta		player2,x
		inx
		bne		pmclear_loop

		ldx		#3
		mva:rpl	pmcolors,x colpm0,x-

		mva		#$03 missiles+$38
		mva		#$0c missiles+$3A
		mva		#$30 missiles+$3C
		mva		#$c0 missiles+$3E
		lda		#$40
		sta		hposp0
		sta		hposp1
		sta		hposp2
		sta		hposp3

		jsr		InitMusic

		lda		vcount
		sta		lastvcount

playloop:
		lda		vcount
		tax
		sec
		sbc		lastvcount
		beq		playloop
		stx		lastvcount
		scs:adc	linecount

		sta		linedelta

		lda		lineaccum
		sec
		sbc		#0
linedelta = *-1
		sta		lineaccum
		bcs		playloop

		adc		vcountsPerTick
		sta		lineaccum

		jsr		PlayMusic

		;update VUmeter bars
		ldx		#3
vumeter_loop:
		txa
		lsr
		ora		#>player0
		sta		tmpptr+1
		lda		#0
		ror
		sta		tmpptr

		ldy		audc_offsets,x
		lda		pkshadow,y

		and		#15
		pha
		asl
		adc		#$40
		sta		hposm0,x
		pla
		tay
		lda		vuplayers,y
		ldy		pmypos,x
		sta		(tmpptr),y

		dex
		bpl		vumeter_loop

		jmp		playloop

audc_offsets:
		dta		1,3,5,7

vutab1:
		dta		1,$00
		dta		11,$c0
		dta		21,$f0
		dta		31,$fc

vuplayers:
		dta		$00,$80,$80,$c0,$c0,$e0,$e0,$f0,$f0,$f8,$f8,$fc,$fc,$fe,$fe,$ff

pmcolors:
		dta		$18,$38,$58,$78

pmypos:
		dta		$38,$3A,$3C,$3E
.endp

;==========================================================================
musptr		= $88
deltamask	= $8B

tmpptr		= $90

;$C0-DF stereo POKEY context
alt_context = $c5

;$E0-FF primary POKEY context
primary_context = $e5
musdelay	= $e5
dmhindex	= $e6
pkshadow	= $e7
dmhistory	= $f0

missiles	= $0580
player0		= $0600
player1		= $0680
player2		= $0700
player3		= $0780

;==========================================================================
.proc InitMusic
		mva		#$10 musptr+1
		mva		#$00 musptr

		sta		dmhindex
		sta		dmhindex-$20

		ldx		#15
history_loop:
		sta		dmhistory,x
		sta		dmhistory-$20,x
		dex
		bpl		history_loop

		ldx		#1
		stx		musdelay
		stx		musdelay-$20

		;reset timestamp
		mwa		#VCOUNTS_PER_SEC secondcnt

		lda		#"0"
tsreset_loop:
		sta		timestamp,x
		sta		timestamp+3,x
		sta		timestamp+6,x
		dex
		bpl		tsreset_loop
		rts
.endp

;==========================================================================
inc10:
		dta		"1234567890"
inc6:
		dta		"123450"

;==========================================================================
.proc PlayMusic
		;update timestamp
		sec
		lda		secondcnt
		sbc		vcountsPerTick
		sta		secondcnt
		bcs		tsupdate_end
		dec		secondcnt+1
		bpl		tsupdate_end

		adc		#<VCOUNTS_PER_SEC
		sta		secondcnt
		lda		#$ff
		adc		#>VCOUNTS_PER_SEC
		sta		secondcnt+1

		;BCD increment timestamp
		ldy		#7
tsupdate_loop:
		ldx		timestamp,y
		lda		inc10-$10,x
		sta		timestamp,y
		cmp		#$10
		bne		tsupdate_end
		dey
		ldx		timestamp,y
		lda		inc6-$10,x
		sta		timestamp,y
		cmp		#$10
		bne		tsupdate_end
		dey
		dey
		bpl		tsupdate_loop

tsupdate_end:

		bit		stereo
		bpl		update_pokey

		jsr		SwapContexts
		mva		#$00 pokey_addr
		jsr		update_pokey
		jsr		SwapContexts
		mva		#$10 pokey_addr

update_pokey:
		dec		musdelay
		beq		delay_complete
		rts

delay_complete:
		;$80-FF		Command, 1-tick delay)
		;$00-7F NN	Command, NN tick delay
		;
		;$00		No-op
		;$01		Restart
		;$02		Uncompressed - 9 bytes
		;$60-7F		Reuse delta mask 1-15 back, LSB = AUDCTL update
		;$04 MM		Delta update, no AUDCTL update
		;$05 MM		Delta update, AUDCTL update
		;
		jsr		fetch
		tax
		bpl		is_delayed

		;bit 7 is set, so this is a one-tick command
		ldx		#1
		stx		musdelay
		and		#$7f
		bpl		have_command

is_delayed:
		sta		musdelay
		jsr		fetch
have_command:
		tax
		beq		no_op
		dex
		bne		not_done
		jmp		InitMusic

not_done:
		;check for uncompressed ($02)
		dex
		bne		not_uncompressed

		;update full POKEY state
		lda		#$ff
		sec
		bcs		decode_row

not_uncompressed:
		lsr
		php
		cmp		#$30
		bcc		not_remask

		;reuse a mask in the delta mask history
		clc
		adc		dmhindex
		and		#$0f
		tax
		lda		dmhistory,x
		jmp		with_dmask

not_remask:
		;update POKEY state (delta, no AUDCTL)
		lda		dmhindex
		and		#$0f
		tax
		inc		dmhindex
		jsr		fetch
		sta		dmhistory,x
with_dmask:
		plp
decode_row:
		sta		deltamask
		ldx		#8
delta_loop:
		bcc		no_delta
		jsr		fetch
		sta		$d200,x
pokey_addr = *-2
		sta		pkshadow,x
no_delta:
		asl		deltamask
		dex
		bpl		delta_loop
no_op:
		rts

fetch:
		ldy		#0
		lda		(musptr),y
		inw		musptr
		rts
.endp

;==========================================================================
.proc SwapContexts
		ldx		#[$ff-primary_context]
swap_loop:
		lda		primary_context,x
		ldy		alt_context,x
		sta		alt_context,x
		sty		primary_context,x
		dex
		bpl		swap_loop
		rts
.endp

;==========================================================================
		run		Main
