/* void KiSwitchContext(uint64_t *old_rsp, uint64_t new_rsp)
 * Saves callee-saved registers and flags on the current stack, switches stacks,
 * restores them from the new one. A fresh thread's stack is laid out so that the
 * final 'ret' enters KiThreadStart. */

    .section .text
    .global KiSwitchContext
KiSwitchContext:
    pushfq
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq  %rsp, (%rdi)
    movq  %rsi, %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    popfq
    ret

    .section .note.GNU-stack,"",@progbits
