/* SYSCALL entry and the jump into ring 3.
 *
 * On SYSCALL: rcx = user rip, r11 = user rflags, rsp still points at the user
 * stack, interrupts are masked (FMASK). We switch to the thread's kernel stack,
 * save what SYSRET needs, and call KiSyscall(num, a1..a6). */

    .section .bss
    .balign 8
KiUserRspTmp:
    .quad 0

    .section .text
    .global KiSyscallEntry
KiSyscallEntry:
    movq  %rsp, KiUserRspTmp(%rip)
    movq  KiSyscallKernelRsp(%rip), %rsp
    pushq KiUserRspTmp(%rip)
    pushq %rcx
    pushq %r11
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    /* user code expects every register but rax/rcx/r11 to survive a syscall */
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %r10
    pushq %r8
    pushq %r9
    pushq %r9                   /* 7th argument (user a6) on the stack; also keeps the stack 16-byte aligned */

    movq  %r8,  %r9
    movq  %r10, %r8
    movq  %rdx, %rcx
    movq  %rsi, %rdx
    movq  %rdi, %rsi
    movq  %rax, %rdi
    cld
    call  KiSyscall

    addq  $8, %rsp
    popq  %r9
    popq  %r8
    popq  %r10
    popq  %rdx
    popq  %rsi
    popq  %rdi
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    popq  %r11
    popq  %rcx
    popq  %rsp
    sysretq

/* void KiEnterUser(uint64_t entry, uint64_t user_rsp, uint64_t arg) */
    .global KiEnterUser
KiEnterUser:
    cli
    movq  %rdx, %r8
    movq  $0x1B, %rax
    pushq %rax                  /* SS  */
    pushq %rsi                  /* RSP */
    pushq $0x202                /* RFLAGS: IF */
    movq  $0x23, %rax
    pushq %rax                  /* CS  */
    pushq %rdi                  /* RIP */
    movq  %r8, %rdi
    xorl  %eax, %eax
    xorl  %ebx, %ebx
    xorl  %ecx, %ecx
    xorl  %edx, %edx
    xorl  %esi, %esi
    xorl  %ebp, %ebp
    xorl  %r8d, %r8d
    xorl  %r9d, %r9d
    xorl  %r10d, %r10d
    xorl  %r11d, %r11d
    xorl  %r12d, %r12d
    xorl  %r13d, %r13d
    xorl  %r14d, %r14d
    xorl  %r15d, %r15d
    iretq

/* void KiEnterUserRegs(const USER_REGS *regs): jump to ring 3 with the whole register file (fork child) */
    .global KiEnterUserRegs
KiEnterUserRegs:
    cli
    movq  $0x1B, %rax
    pushq %rax                  /* SS  */
    pushq 128(%rdi)             /* RSP */
    pushq 136(%rdi)             /* RFLAGS */
    movq  $0x23, %rax
    pushq %rax                  /* CS  */
    pushq 120(%rdi)             /* RIP */
    movq  0(%rdi),   %rax
    movq  8(%rdi),   %rbx
    movq  16(%rdi),  %rcx
    movq  24(%rdi),  %rdx
    movq  32(%rdi),  %rsi
    movq  48(%rdi),  %rbp
    movq  56(%rdi),  %r8
    movq  64(%rdi),  %r9
    movq  72(%rdi),  %r10
    movq  80(%rdi),  %r11
    movq  88(%rdi),  %r12
    movq  96(%rdi),  %r13
    movq  104(%rdi), %r14
    movq  112(%rdi), %r15
    movq  40(%rdi),  %rdi
    iretq

    .section .note.GNU-stack,"",@progbits
