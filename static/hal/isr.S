/* Interrupt/exception stubs. Every vector pushes (error, vector) and funnels
 * into KiTrapDispatch() with a TRAPFRAME (see hal.h). */

    .macro ISR_NOERR n
isr\n:
    pushq $0
    pushq $\n
    jmp   isr_common
    .endm

    .macro ISR_ERR n
isr\n:
    pushq $\n
    jmp   isr_common
    .endm

    .section .text

    .irp n,0,1,2,3,4,5,6,7
    ISR_NOERR \n
    .endr
    ISR_ERR   8
    ISR_NOERR 9
    .irp n,10,11,12,13,14
    ISR_ERR \n
    .endr
    .irp n,15,16
    ISR_NOERR \n
    .endr
    ISR_ERR   17
    .irp n,18,19,20,21,22,23,24,25,26,27,28
    ISR_NOERR \n
    .endr
    ISR_ERR   29
    ISR_ERR   30
    ISR_NOERR 31
    .irp n,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    ISR_NOERR \n
    .endr

isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    mov   %rsp, %rdi
    cld
    call  KiTrapDispatch
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %r11
    popq  %r10
    popq  %r9
    popq  %r8
    popq  %rbp
    popq  %rdi
    popq  %rsi
    popq  %rdx
    popq  %rcx
    popq  %rbx
    popq  %rax
    addq  $16, %rsp
    iretq

    .section .rodata
    .balign 8
    .global isr_stub_table
isr_stub_table:
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .quad isr\n
    .endr

    .section .note.GNU-stack,"",@progbits
