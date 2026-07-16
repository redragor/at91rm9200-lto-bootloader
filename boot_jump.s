;*----------------------------------------------------------------------------
;* boot_jump.s
;*
;* Minimal-impact handoff to the OS/AppLoader image resident at
;* SDRAM_TARGET_ADDRESS (0x20200000).
;*
;* This lives in a real .s file (not an inline __asm{} block in main.c)
;* because CodeWarrior's inline assembler refuses to compile any
;* instruction that writes PC directly (MOV PC,Rn / BX Rn) -- it assumes
;* __asm{} blocks always fall through, so a genuine jump-and-never-return
;* has to be true assembly source instead.
;*
;* Called from C as:  extern void JumpToApplication(void);
;*                     JumpToApplication();
;*
;* DIAGNOSTIC BUILD: two raw sentinel bytes are written directly to the
;* DBGU hardware (no C calls, no dependence on any particular stack) so we
;* can see exactly how far execution gets:
;*   '1' -- written immediately on entry, before touching CPSR
;*   '2' -- written immediately before the final jump, after CPSR is forced
;*          to SVC32/IRQ off/FIQ off
;* If you see "1" but not "2", the CPSR switch or something around it is
;* faulting. If you see neither, the routine isn't being reached/linked
;* the way we expect. If you see "12" and then nothing else, the routine
;* itself is fine and the fault is inside the jumped-to image.
;*
;* DBGU_CSR  = 0xFFFFF214 (AT91C_US_TXRDY = bit 1)
;* DBGU_THR  = 0xFFFFF21C
;*----------------------------------------------------------------------------

    AREA    BootJump, CODE, READONLY
    EXPORT  JumpToApplication

DBGU_CSR_ADDR   EQU     0xFFFFF214
DBGU_THR_ADDR   EQU     0xFFFFF21C
US_TXRDY        EQU     0x02

JumpToApplication
    ; ---- sentinel '1': entry, before anything else ----
    LDR     R4, =DBGU_CSR_ADDR
WaitTx1
    LDR     R5, [R4]
    TST     R5, #US_TXRDY
    BEQ     WaitTx1
    LDR     R4, =DBGU_THR_ADDR
    MOV     R5, #0x31           ; ASCII '1'
    STR     R5, [R4]

    MOV     R0, #4
    MRS     R1, CPSR
    BIC     R1, R1, #0xFF       ; clear mode bits + T + F + I entirely
    ORR     R1, R1, #0x53       ; SVC32 mode, IRQ ENABLED, FIQ masked
    ; NOTE: AppLoader's own ROM-based DataFlash re-read (OpenSvcDataFlash,
    ; confirmed via Ghidra + datasheet section 13.3.5) is interrupt-driven.
    ; Masking IRQ here (as this code used to do) prevents that service from
    ; ever completing, silently leaving stale data in its destination
    ; buffer -- this was confirmed as the cause of the garbage "Size"
    ; value AppLoader printed after the SDRAM/SPI-clock fixes.
    MSR     CPSR_c, R1
    MOV     R2, #0x20000000     ; build 0x20200000 without a literal pool
    ORR     R2, R2, #0x00200000

    ; ---- sentinel '2': right before the jump ----
    LDR     R4, =DBGU_CSR_ADDR
WaitTx2
    LDR     R5, [R4]
    TST     R5, #US_TXRDY
    BEQ     WaitTx2
    LDR     R4, =DBGU_THR_ADDR
    MOV     R5, #0x32           ; ASCII '2'
    STR     R5, [R4]

    MOV     PC, R2              ; direct branch -- legal here, this is real asm

    END
