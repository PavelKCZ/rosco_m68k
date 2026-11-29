;------------------------------------------------------------
;                                  ___ ___ _
;  ___ ___ ___ ___ ___       _____|  _| . | |_
; |  _| . |_ -|  _| . |     |     | . | . | '_|
; |_| |___|___|___|___|_____|_|_|_|___|___|_,_|
;                     |_____|           stdlibs
;------------------------------------------------------------
; Copyright (c)2020-2021 Ross Bamford See top-level LICENSE.md
; for licence information.
;
; Kilo68k local startup, derived from
; code/software/libs/src/start_serial/init.S (unchanged there).
;
; Kilo68k changes (RELOC prologue and first line of _start only):
;  * Stack top = min(SDB_MEMSIZE $414, reset SSP $000). The SD menu
;    lowers $000 by $800 for its resident code when "no SD boot" is
;    selected; the stack must stay below that code.
;  * Validate the top, the program/.bss end and the loaded source image
;    against a 32 KiB stack reserve before any RAM write.
;  * Switch SP away from the SD menu private stack BEFORE relocation, so
;    an IRQ frame can never be pushed into the area being copied.
;  * On invalid metadata, loop forever without writing RAM (operator
;    reset required).
;
; The loader enters at RELOC (load address, normally $00040000) via
; jmp (A0), in supervisor mode, with interrupts enabled and without a
; return address. RELOC copies .init/.postinit to the run address, then
; POSTINIT copies the rest of .text/.data, then _start runs the C setup.
; D2 holds the validated stack top from RELOC until _start; the copy
; loops only use D0, D1, A0 and A1.
;------------------------------------------------------------
    include "../../shared/rosco_m68k_public.asm"

KILO_STACK_RESERVE  equ     $8000       ; 32 KiB engineering reserve (not a measured maximum)
KILO_RAM_LIMIT      equ     $E00000     ; ROM base; RAM top must not exceed it

    section .init

; NOTE: Loaded at $00040000 but init code is position-independent.

RELOC:                            ; position-independent load addr
    ; --- choose stack top without touching memory or the stack ---
    move.l  SDB_MEMSIZE,D2        ; first contiguous RAM block size ($414)
    move.l  $0.w,D3               ; reset SSP (lowered by menu resident code)
    cmp.l   D2,D3
    bhs.s   .TOP_OK
    move.l  D3,D2                 ; D2 = top = min($414, $000)
.TOP_OK:
    ; --- validate before any RAM write ---
    move.l  D2,D3
    andi.l  #3,D3
    bne.s   .FAIL                 ; top must be long aligned
    cmp.l   #KILO_RAM_LIMIT,D2
    bhi.s   .FAIL                 ; top must not be above RAM limit
    move.l  D2,D3
    sub.l   #KILO_STACK_RESERVE,D3 ; D3 = stack floor
    bcs.s   .FAIL
    cmp.l   #_end,D3
    bcs.s   .FAIL                 ; program + .bss must end below stack floor
    lea.l   RELOC(PC),A0          ; actual source address (load addr)
    move.l  A0,D4
    cmp.l   #_data_end,D4
    bcs.s   .FAIL                 ; source must not overlap destination at all
    move.l  #_data_end,D4
    sub.l   #_init,D4             ; loaded image length
    add.l   A0,D4                 ; D4 = end of loaded source image
    bcs.s   .FAIL
    cmp.l   D4,D3
    bcs.s   .FAIL                 ; source image must end below stack floor
    ; --- retire the menu private stack BEFORE the first RAM write ---
    move.l  D2,A7

    ; --- unchanged from init.S ---
    lea.l   _init,A1              ; absolute dest addr (run addr)
    move.l  #_postinit_end,D0     ; init section absolute end addr
    sub.l   A1,D0                 ; subtract dest addr for init length
    lsr.l   #2,D0                 ; convert to long words
    subq.l  #1,D0                 ; subtract 1 for dbra
.INIT_LOOP:
    move.l  (A0)+,(A1)+           ; copy long word from source to dest
    dbra    D0,.INIT_LOOP         ; loop until end of postinit

    jmp     _postinit             ; jump to copied postinit at run addr

.FAIL:
    bra.s   .FAIL                 ; fail closed: no RAM write, no exit vector trust

    section .postinit

POSTINIT:                         ; running from copied run addr location
    move.l  #_data_end,D0         ; absolute data end addr from linker
    sub.l   A1,D0                 ; subtract dest addr for code+data length
    lsr.l   #2,D0                 ; convert to long words
    move.l  D0,D1                 ; copy for outer loop
    swap    D1                    ; swap for 64K chunk count
    bra.b   .COPY_START           ; branch to loop test first

.COPY_LOOP:
    move.l  (A0)+,(A1)+           ; copy long word from source to dest
.COPY_START
    dbra    D0,.COPY_LOOP         ; inner loop
    dbra    D1,.COPY_LOOP         ; outer loop

_start::                          ; entrypoint at copied run addr location
    move.l  D2,A7                 ; validated stack top from RELOC (unchanged since)

    lea.l   __kinit,A0
    jsr     (A0)                  ; prepare C environment
    bsr.s   CALL_CTORS            ; Call global constructors
    lea.l   kmain,A0
    jsr     (A0)                  ; Fly user program, Fly!

exit::
    ;; If user code called exit directly, there'll be an exit code on the stack here...
    ;; Just ignore it, we don't care about it anyhow, but predec the stack to load the
    ;; null dso_handle anyway in case we fell through and the stack is empty...
    ;;
    move.l  #0,-(A7)              ; Call __cxa_finalize with NULL dso_handle
    lea.l   __cxa_finalize,A0
    jsr     (A0)
    add.l   #4,A7
    bsr.s   CALL_DTORS            ; Call global destructors
    move.l  EFP_PROG_EXIT,A0      ; And jump to PROG_EXIT
    jmp     (A0)

CALL_CTORS:
    movem.l A2-A4,-(A7)

    move.l  #_ctors,A2
    move.l  #_ctors_end,A3

.LOOP
    sub.l   #4,A3

    cmp.l   A2,A3
    bcs.s   .DONE

    move.l  (A3),A4
    jsr     (A4)

    bra.s   .LOOP

.DONE
    movem.l (A7)+,A2-A4
    rts


CALL_DTORS:
    movem.l A2-A4,-(A7)

    move.l  #_dtors,A2
    move.l  #_dtors_end,A3

.LOOP
    cmp.l   A3,A2
    beq.s   .DONE

    move.l  (A2),A4
    jsr     (A4)

    add.l   #4,A2
    bra.s   .LOOP

.DONE
    movem.l (A7)+,A2-A4
    rts

    section .bss,bss
    align  4
