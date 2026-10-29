/* Kernel entry point: switch to our own stack and call into C. */

    .section .bss
    .balign 16
    .global KiBootStack
KiBootStack:
    .skip 0x20000
    .global KiBootStackTop
KiBootStackTop:

    .section .text
    .global KiSystemStartup
KiSystemStartup:
    cli
    cld
    lea  KiBootStackTop(%rip), %rsp
    xor  %ebp, %ebp
    call KiInitializeSystem
1:  hlt
    jmp  1b

    .section .note.GNU-stack,"",@progbits
