/* Program entry: the kernel passes the argument string in rdi. */
    .section .text
    .global _start
_start:
    xorl  %ebp, %ebp
    andq  $-16, %rsp
    call  u_start
1:  jmp   1b

    .section .note.GNU-stack,"",@progbits
