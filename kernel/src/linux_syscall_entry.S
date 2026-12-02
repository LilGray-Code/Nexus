.section .text
.global nexus_linux_syscall_entry
.type nexus_linux_syscall_entry, @function
.extern nexus_linux_syscall_dispatch
.extern nexus_user_return

/*
 * Linux x86-64 SYSCALL fast-entry ABI.
 *
 * The per-BSP GS state contains:
 *   +0  kernel stack top for the active Nexus process
 *   +8  saved userspace RSP
 *
 * The stack frame below exactly matches nexus_linux_syscall_frame.
 * RCX/R11 are the architectural SYSCALL return RIP/RFLAGS and are preserved
 * in the frame for SYSRET. All other user GPRs except RAX are restored.
 */
nexus_linux_syscall_entry:
    swapgs
    movq %rsp, %gs:8
    movq %gs:0, %rsp
    testq %rsp, %rsp
    jz .Lnexus_linux_bad_stack

    pushq %r11
    pushq %rcx
    pushq %rax
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %r10
    pushq %r8
    pushq %r9
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* Align for the SysV C call while passing the saved frame pointer. */
    subq $8, %rsp
    leaq 8(%rsp), %rdi
    call nexus_linux_syscall_dispatch
    addq $8, %rsp

    /* -4096 is reserved internally as the non-returning exit transition. */
    cmpq $-4096, %rax
    je .Lnexus_linux_exit

    movq %rax, 96(%rsp)
    movq 104(%rsp), %rcx
    movq 112(%rsp), %r11

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    popq %r9
    popq %r8
    popq %r10
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rax
    addq $16, %rsp

    movq %gs:8, %rsp
    swapgs
    sysretq

.Lnexus_linux_exit:
    /* The C dispatcher recorded the exit status; resume usermode_execute. */
    swapgs
    jmp nexus_user_return

.Lnexus_linux_bad_stack:
    cli
1:
    hlt
    jmp 1b

.size nexus_linux_syscall_entry, .-nexus_linux_syscall_entry
.section .note.GNU-stack,"",@progbits
