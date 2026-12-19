; ZoomBlaster: the MSD's IEEE-488 port, for programs that talk and listen
; themselves instead of through the DOS. Included by the MSD programs that
; work on IEEE-488.
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; The MSD's processor, a Rockwell 6511Q, has the bus on its own ports, as its
; DOS 2.3 uses them:
;   $00 bit 2      ATN, 1 = the PC pulls it
;   $01            the data, inverted; $ff lets go of it
;   $02 bit 0, 1   DAV and EOI, bit 2, 3 NRFD and NDAC: 1 = released. A bit
;                  set to 1 can be read, so each side drives only its own.
;   $03 bit 3      1 = talking: the drive drives DAV, EOI and the data
; The same port B ($01) also reads and writes the disk. The DOS switches it
; to the bus with the routine at $FE11, and to the disk again for each job.
;
; Why not the DOS's own talking: after it pulls DAV, the DOS looks at NRFD and
; then at NDAC, in two steps. The ZoomFloppy takes a byte quickly: between the
; two looks it can pull NRFD and let go of NDAC, and then the DOS sees both
; released, decides nobody is listening, and stops. Here the drive waits for
; NDAC only, as the standard has it.
;
; A program that includes this defines "abort", for when the PC pulls ATN.

TO_BUS	= $fe11		; the DOS's routine: port B to the bus

; Talking, with interrupts off. Then it waits until the ZoomFloppy listens:
; it pulls NDAC. Right after the ZoomFloppy has been sending, both NRFD and
; NDAC are free, which would look like a byte taken.
talk	jsr TO_BUS
	lda #$ff
	sta $01
	lda #$3f	; DAV, EOI, NRFD and NDAC released, as the DOS does
	sta $02
	smb3 $03
talk1	bbs2 $00,talkstop
	bbs3 $02,talk1	; until NDAC is pulled
	rts
talkstop
	jmp abort

; Listening, with interrupts off: NDAC and NRFD pulled, so the ZoomFloppy
; sees a listener that is not ready yet.
listen	jsr TO_BUS
	rmb3 $03
	lda #$ff
	sta $01
	lda #$33	; DAV and EOI released, to be read; NRFD and NDAC pulled
	sta $02
	rts

; Sends a.
send	eor #$ff
	tax
send1	bbs2 $00,sendstop
	bbr2 $02,send1	; until NRFD is released: the PC is ready
	stx $01
	rmb0 $02	; DAV pulled
send2	bbs2 $00,sendstop
	bbr3 $02,send2	; until NDAC is released: the byte was taken
	smb0 $02	; DAV released
send3	bbs2 $00,sendstop
	bbs3 $02,send3	; until NDAC is pulled again
	rts
sendstop
	jmp abort

; Takes a byte into a, changing nothing else (send changes x). NRFD is
; released only while waiting here, so the ZoomFloppy never offers a byte
; while the drive is busy with something else.
get	smb2 $02	; NRFD released: ready
get0	bbs2 $00,sendstop
	bbs0 $02,get0	; until DAV is pulled
	rmb2 $02	; NRFD pulled: not ready for another
	lda $01
	smb3 $02	; NDAC released: taken
get1	bbs2 $00,sendstop
	bbr0 $02,get1	; until DAV is released
	rmb3 $02	; NDAC pulled
	eor #$ff
	rts
