// Module 05 host stack switch stub, Windows x64 (Win64 ABI).
//
// uintptr_t ageHostStackSwitchWin64(uintptr_t new_sp,
//                                   uintptr_t (*entry)(void*), void* arg,
//                                   const HostStackBounds* bounds);
//
// RCX = new_sp (stack.host_top, 16-byte aligned), RDX = entry, R8 = arg,
// R9 = HostStackBounds { stack_base, stack_limit, deallocation_stack }.
//
// On the old OS stack the stub saves the Win64 non-volatile GPRs
// (RBX, RBP, RDI, RSI, R12-R15), XMM6-XMM15, and the three host TEB stack
// fields (GS:[0x08]/[0x10]/[0x1478], offsets from host_teb_win64.h). It then
// switches RSP to new_sp, reserves the 32-byte shadow space
// ([new_sp-32, new_sp)), writes the new host TEB stack fields, calls
// entry(arg), restores the old host TEB fields while still on the arena stack,
// switches back to the old stack, restores XMM/GPRs and returns entry's RAX.
//
// ABI/alignment: the callback is entered with RSP = new_sp - 40, so
// RSP % 16 == 8 at its entry (Win64 call convention); RSP = new_sp - 32 is
// 16-byte aligned before the call. The callback's stack grows down into the
// usable arena stack. RBP is cleared before the callback so the frame-pointer
// chain terminates at the switch; the saved RBP is restored on return.
//
// Host TEB only: guest x86 TEB memory (arena) is never touched here. The
// three host values are 64-bit host addresses from HostStackBounds, never the
// guest StackDesc.top/usable_low.
//
// HARD CONTRACT: this stub has NO .pdata/.xdata/unwind information. A host
// C++ exception, SEH unwind or longjmp must NOT cross this manual stack
// switch; the callback is a terminate boundary and the switch must not be
// placed inside a catch/cleanup/landing-pad path. Normal return restores the
// old SP/TEB/GPR/XMM state; abnormal termination does not promise TEB
// restoration (the process is expected to terminate).

#define AGE_ENGINE_HOST_TEB_OFFSETS_ONLY 1
#include "threads/host_teb_win64.h"

	.text
	.p2align 4
	.globl ageHostStackSwitchWin64
ageHostStackSwitchWin64:
	// Save the old stack's callee-saved GPRs.
	pushq %rbp
	pushq %rbx
	pushq %rdi
	pushq %rsi
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15

	// Save XMM6-XMM15 on the old stack.
	subq $160, %rsp
	movdqu %xmm6, 0(%rsp)
	movdqu %xmm7, 16(%rsp)
	movdqu %xmm8, 32(%rsp)
	movdqu %xmm9, 48(%rsp)
	movdqu %xmm10, 64(%rsp)
	movdqu %xmm11, 80(%rsp)
	movdqu %xmm12, 96(%rsp)
	movdqu %xmm13, 112(%rsp)
	movdqu %xmm14, 128(%rsp)
	movdqu %xmm15, 144(%rsp)

	// Old-stack block for the three host TEB fields (RDI points at it).
	subq $32, %rsp
	movq %rsp, %rdi
	movq %gs:AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET, %rax
	movq %rax, 0(%rdi)
	movq %gs:AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET, %rax
	movq %rax, 8(%rdi)
	movq %gs:AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET, %rax
	movq %rax, 16(%rdi)

	// Switch to the arena stack top and reserve 32 bytes of shadow space.
	movq %rcx, %rsp
	subq $32, %rsp

	// Write the host TEB stack bounds for the arena stack.
	movq 0(%r9), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET
	movq 8(%r9), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET
	movq 16(%r9), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET

	// entry(arg); terminate the frame-pointer chain at the switch.
	movq %rdx, %r10
	movq %r8, %rcx
	xorl %ebp, %ebp
	call *%r10

	// Preserve entry's return value, still on the arena stack.
	movq %rax, %r10

	// Restore the old host TEB stack fields.
	movq 0(%rdi), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET
	movq 8(%rdi), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET
	movq 16(%rdi), %rax
	movq %rax, %gs:AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET

	// Return to the old stack and restore XMM/GPR state; RAX = entry result.
	movq %r10, %rax
	movq %rdi, %rsp
	addq $32, %rsp
	movdqu 0(%rsp), %xmm6
	movdqu 16(%rsp), %xmm7
	movdqu 32(%rsp), %xmm8
	movdqu 48(%rsp), %xmm9
	movdqu 64(%rsp), %xmm10
	movdqu 80(%rsp), %xmm11
	movdqu 96(%rsp), %xmm12
	movdqu 112(%rsp), %xmm13
	movdqu 128(%rsp), %xmm14
	movdqu 144(%rsp), %xmm15
	addq $160, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rsi
	popq %rdi
	popq %rbx
	popq %rbp
	retq
