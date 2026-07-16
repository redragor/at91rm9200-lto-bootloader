;------------------------------------------------------------------------------
;-         ATMEL Microcontroller Software Support  -  ROUSSET  -
;------------------------------------------------------------------------------
; The software is delivered "AS IS" without warranty or condition of any
; kind, either express, implied or statutory. This includes without
; limitation any warranty or condition with respect to merchantability or
; fitness for any particular purpose, or against the infringements of
; intellectual property rights of others.
;-----------------------------------------------------------------------------
;- File source          : cstartup_boot.arm
;- Object               : Generic CStartup with integrated stack and boot mask
;- Compilation flag     : None
;-
;- 1.0 23/10/02 	FB  : Creation ARM ADS
;------------------------------------------------------------------------------

	INCLUDE   AT91RM9200.inc

;--------------------------------
;- ARM Core Mode and Status Bits
;--------------------------------

ARM_MODE_USER           EQU     0x10
ARM_MODE_FIQ            EQU     0x11
ARM_MODE_IRQ            EQU     0x12
ARM_MODE_SVC            EQU     0x13
ARM_MODE_ABORT          EQU     0x17
ARM_MODE_UNDEF          EQU     0x1B
ARM_MODE_SYS            EQU     0x1F

I_BIT                   EQU     0x80
F_BIT                   EQU     0x40
T_BIT                   EQU     0x20

;------------------------------------------------------------------------------
;- FIXED: Explicit Stack Size Constant Definitions to resolve A1150E errors
;------------------------------------------------------------------------------
IRQ_STACK_SIZE          EQU     0x00000060
FIQ_STACK_SIZE          EQU     0x00000060
ABT_STACK_SIZE          EQU     0x00000040
UND_STACK_SIZE          EQU     0x00000040
SVC_STACK_SIZE          EQU     0x00000400
USER_STACK_SIZE         EQU     0x00000400

;------------------------------------------------------------------------------
;- Stack Area Definition
;------------------------------------------------------------------------------
		AREA        |C$$stack|, DATA
 	               
;- IRQ stack definition                              
AT91_IRQ_Stack_End    DCD   0x55AA55AA
                     SPACE (IRQ_STACK_SIZE - 4)
AT91_IRQ_Stack_Begin  EQU   (AT91_IRQ_Stack_End + (IRQ_STACK_SIZE - 4))

;- FIQ stack definition
AT91_FIQ_Stack_End   DCD   0x55AA55AA
                    SPACE (FIQ_STACK_SIZE - 4)
AT91_FIQ_Stack_Begin EQU   (AT91_FIQ_Stack_End + (FIQ_STACK_SIZE - 4))

;- ABORT stack definition
AT91_ABT_Stack_End   DCD   0x55AA55AA
                    SPACE (ABT_STACK_SIZE - 4)
AT91_ABT_Stack_Begin EQU   (AT91_ABT_Stack_End + (ABT_STACK_SIZE - 4))

;- UNDEF stack definition
AT91_UND_Stack_End   DCD   0x55AA55AA
                    SPACE (UND_STACK_SIZE - 4)
AT91_UND_Stack_Begin EQU   (AT91_UND_Stack_End + (UND_STACK_SIZE - 4))

;- SVC stack definition
AT91_SVC_Stack_End   DCD   0x55AA55AA
                    SPACE (SVC_STACK_SIZE-4)
AT91_SVC_Stack_Begin EQU   (AT91_SVC_Stack_End + (SVC_STACK_SIZE-4))

;- USER and SYSTEM stack definition
AT91_USER_Stack_End   DCD   0x55AA55AA
                      SPACE (USER_STACK_SIZE-4)
AT91_USER_Stack_Begin EQU   (AT91_USER_Stack_End + (USER_STACK_SIZE-4))

	EXPORT AT91_IRQ_Stack_End
	EXPORT AT91_IRQ_Stack_Begin
	EXPORT AT91_FIQ_Stack_End
	EXPORT AT91_FIQ_Stack_Begin
	EXPORT AT91_ABT_Stack_End
	EXPORT AT91_ABT_Stack_Begin
	EXPORT AT91_UND_Stack_End
	EXPORT AT91_UND_Stack_Begin
	EXPORT AT91_SVC_Stack_End
	EXPORT AT91_SVC_Stack_Begin
	EXPORT AT91_USER_Stack_End
	EXPORT AT91_USER_Stack_Begin


;------------------------------------------------------------------------------
;- Area Definition
;------------------------------------------------------------------------------
                AREA        reset, CODE, READONLY

	EXPORT	__ENTRY
__ENTRY

;------------------------------------------------------------------------------
;- Exception vectors ( before Remap )
;------------------------------------------------------------------------------
                B           InitReset       	; reset (0x00)
undefvec
                B           undefvec        	; Undefined Instruction (0x04)
swivec
                B           swivec          	; Software Interrupt (0x08)
pabtvec
                B           pabtvec         	; Prefetch Abort (0x0C)
dabtvec 
                B           dabtvec         	; Data Abort (0x10)

                ; --- AT91RM9200 DATAFLASH HARDWARE DESCRIPTOR BITMASK (Offset 0x14) ---
                DCD         0x0421A018          ; Configures: 528-byte page, 8192 capacity, 12KB load window

irqvec
                ldr         pc, [pc,#-0xF20]    ; IRQ : read the AIC (0x18)
fiqvec
                B           fiqvec          	; FIQ (0x1C)


;-------------------
;- The reset handler
;-------------------
InitReset

;------------------------------------------------------------------------------
;-PMC initialisation : Enable the Main Oscillator
;------------------------------------------------------------------------------
	ldr     r1, = AT91C_BASE_CKGR	; Get the CKGR Base Address
	ldr 	r0, = AT91C_CKGR_MOSCEN:OR:AT91C_CKGR_OSCOUNT
	str     r0, [r1, #CKGR_MOR]

;------------------------------------------------------------------------------
;- Configure PLLA for the real 180MHz/60MHz clock the confirmed working
;- system uses (measured via the 'c' diagnostic command: MAINCK is a clean
;- 12MHz, and the AT91 Boot ROM leaves us running on PLLB at ~48MHz by
;- default, which we've never overridden -- explaining the persistent
;- baud-rate mismatch with AppLoader/FlexStorApp, both of which assume a
;- true 60MHz MCK). 12MHz * 15 = 180MHz exactly; MCK = 180MHz / 3 = 60MHz.
;-
;- CKGR_PLLAR = 0x200EBF01:
;-   DIVA=1 (bypass, not 0 -- 0 means "PLL off"), PLLACOUNT=0x3F (settling
;-   time, matches the Boot ROM's own known-safe value for PLLB), OUTA=2
;-   (binary 10 -- required for the 150-180MHz VCO range per the
;-   datasheet's OUTA table, not the default 0 which only covers
;-   80-160MHz), MULA=14 (multiplier=15), SRCA=1 (source = main clock,
;-   not slow clock).
;------------------------------------------------------------------------------
	ldr     r1, = AT91C_BASE_CKGR
	ldr     r0, =0x200EBF01
	str     r0, [r1, #CKGR_PLLAR]

	ldr     r1, = AT91C_BASE_PMC
WaitLockA
	ldr     r2, [r1, #PMC_SR]
	tst     r2, #AT91C_PMC_LOCKA
	beq     WaitLockA

;- Safe two-step clock switch per Atmel's documented procedure: change
;- prescaler/MDIV first while still on the OLD source (PLLB), wait for
;- MCKRDY, THEN switch CSS to the new source (PLLA), wait for MCKRDY
;- again. Doing both in one write risks a momentarily unstable clock.
	ldr     r0, =0x00000203        ; CSS=3(PLLB,unchanged) | PRES=/1 | MDIV=/3
	str     r0, [r1, #PMC_MCKR]
WaitMckRdy1
	ldr     r2, [r1, #PMC_SR]
	tst     r2, #AT91C_PMC_MCKRDY
	beq     WaitMckRdy1

	ldr     r0, =0x00000202        ; CSS=2(PLLA) | PRES=/1 | MDIV=/3
	str     r0, [r1, #PMC_MCKR]
WaitMckRdy2
	ldr     r2, [r1, #PMC_SR]
	tst     r2, #AT91C_PMC_MCKRDY
	beq     WaitMckRdy2

;- Reprogram our own DBGU baud divisor to match the new true 60MHz clock,
;- so our own prints stay correct at 115200 (matches AppLoader/
;- FlexStorApp's own DBGU_BRGR=0x21, confirmed via raw disassembly).
	ldr     r1, =0xFFFFF200        ; DBGU base
	ldr     r0, =0x21
	str     r0, [r1, #0x20]        ; DBGU_BRGR

;------------------------------------------------------------------------------
;- Setup the stack for each mode
;------------------------------------------------------------------------------
	add     r0, pc,#-(8+.-StackData)  ; @ where to read values (relative)
	ldmia   r0, {r1-r6}

;- Set up Supervisor Mode and set SVC Mode Stack
	msr     cpsr_c, #ARM_MODE_SVC:OR:I_BIT:OR:F_BIT
	bic     r1, r1, #3                  ; Insure word alignement
	mov     sp, r1                      ; Init stack SYS
	
;- Set up Interrupt Mode and set IRQ Mode Stack
	msr     CPSR_c, #ARM_MODE_IRQ:OR:I_BIT:OR:F_BIT
	bic     r2, r2, #3                  ; Insure word alignement
	mov     sp, r2                      ; Init stack IRQ

;- Set up Fast Interrupt Mode and set FIQ Mode Stack
	msr     CPSR_c, #ARM_MODE_FIQ:OR:I_BIT:OR:F_BIT
	bic     r3, r3, #3                  ; Insure word alignement
	mov     sp, r3                      ; Init stack FIQ

;- Set up Abort Mode and set Abort Mode Stack
	msr     CPSR_c, #ARM_MODE_ABORT:OR:I_BIT:OR:F_BIT
	bic     r4, r4, #3                  ; Insure word alignement
	mov     sp, r4                      ; Init stack Abort

;- Set up Undefined Instruction Mode and set Undef Mode Stack
	msr     CPSR_c, #ARM_MODE_UNDEF:OR:I_BIT:OR:F_BIT
	bic     r5, r5, #3                  ; Insure word alignement
	mov     sp, r5                      ; Init stack Undef

;- Set up user Mode and set Undef Mode Stack
	msr     CPSR_c, #ARM_MODE_SYS:OR:I_BIT:OR:F_BIT
	bic     r6, r6, #3                  ; Insure word alignement
	mov     sp, r6                      ; Init stack Undef

	b       EndInitStack
	
StackData
	DCD     AT91_SVC_Stack_Begin
	DCD     AT91_IRQ_Stack_Begin
	DCD     AT91_FIQ_Stack_Begin
	DCD     AT91_ABT_Stack_Begin
	DCD     AT91_UND_Stack_Begin
	DCD     AT91_USER_Stack_Begin	
EndInitStack

;------------------------------------------------------------------------------
;-Low level Init (PMC, AIC, EBI, ....)
;------------------------------------------------------------------------------
	ldr 	r0, =0x00000010
LoopOsc
	subs    r0, r0, #1              
	bhi     LoopOsc

	IMPORT    AT91F_LowLevelInit
	
	ldr       r0, = AT91F_LowLevelInit
	mov       lr, pc
	bx        r0

;----------------------------------------
; Read/modify/write CP15 control register 
;----------------------------------------
    MRC     p15, 0, r0, c1, c0,0 ; read cp15 control registre (cp15 r1) in r0
    ldr     r3, =0xC0000080      ; Reset bit :Little Endian end fast bus mode
    ldr     r4, =0xC0000000      ; Set bit :Asynchronous clock mode, Not Fast Bus
    BIC     r0, r0, r3             
    ORR     r0, r0, r4             
    MCR     p15, 0, r0, c1, c0,0 ; write r0 in cp15 control registre (cp15 r1)

;------------------------------------------------------------------------------
;- Initialise C variables
;------------------------------------------------------------------------------
	add     r2, pc,#-(8+.-CInitData)  ; @ where to read values (relative)
	ldmia   r2, {r0, r1, r3, r4}
	
	cmp         r0, r1                  ; Check that they are different
	beq         EndRW
LoopRW	
	cmp         r1, r3                  ; Copy init data
	ldrcc       r2, [r0], #4
	strcc       r2, [r1], #4
	bcc         LoopRW
EndRW

	mov         r2, #0
LoopZI	
	cmp         r3, r4                  ; Zero init
	strcc       r2, [r3], #4
	bcc         LoopZI
 
	b           EndInitC
                
CInitData
 	IMPORT      |Image$$RO$$Limit|      ; End of ROM code (=start of ROM data)
	IMPORT      |Image$$RW$$Base|       ; Base of RAM to initialise
	IMPORT      |Image$$ZI$$Base|       ; Base and limit of area
	IMPORT      |Image$$ZI$$Limit|      ; Top of zero init segment
	
	DCD     |Image$$RO$$Limit|      ; End of ROM code (=start of ROM data)
 	DCD     |Image$$RW$$Base|       ; Base of RAM to initialise
 	DCD     |Image$$ZI$$Base|       ; Base and limit of area
 	DCD     |Image$$ZI$$Limit|      ; Top of zero init segment
EndInitC

  
;------------------------------------------------------------------------------
;- Branch on C code Main function (with interworking)
;------------------------------------------------------------------------------
	IMPORT      main
_main
__main
	EXPORT    _main
	EXPORT    __main
	ldr       r0, =main
	mov       lr, pc
	bx        r0

;------------------------------------------------------------------------------
;- Loop for ever
;------------------------------------------------------------------------------
End
	b           End
	
            END