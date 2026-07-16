;*----------------------------------------------------------------------------
;* jump_to_address.s
;*
;* Generic raw jump: branches to whatever address is passed in R0.
;* Used by the software-checkpoint mechanism in main.c to resume execution
;* inside the App image after a checkpoint has printed and restored the
;* original instructions it temporarily overwrote.
;*
;* Called from C as:  extern void JumpToAddress(unsigned int addr);
;*                     JumpToAddress(addr);
;*
;* Same reasoning as boot_jump.s: this must live in a real .s file, not an
;* inline __asm{} block, because CodeWarrior's inline assembler refuses to
;* compile any instruction that writes PC directly.
;*----------------------------------------------------------------------------

    AREA    JumpToAddr, CODE, READONLY
    EXPORT  JumpToAddress

JumpToAddress
    MOV     PC, R0

    END
