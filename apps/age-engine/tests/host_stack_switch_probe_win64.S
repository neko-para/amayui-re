// Module 05 host stack switch probe helper, Windows x64 (Win64 ABI).
//
// int ageTestHostStackSwitchWin64(Win64RawSwitchReport* report,
//                                 const Win64SwitchRequest* request);
//
// The helper saves its own caller's callee-saved GPR/XMM state, loads
// distinct sentinels into RBX/RBP/RDI/RSI/R12-R15 and XMM6-XMM15, calls the
// win64 stack switch stub directly with (new_sp, entry, arg, bounds), then
// checks the sentinels, records the pre/post helper SP, and returns 1 when
// both mismatch masks are zero. The stub's own old SP must be restored
// (sp_before == sp_after at the same helper point).
//
// Win64RawSwitchReport layout (asserted in host_stack_switch_probe.cpp):
//   +0  result          entry return value
//   +8  sp_before       helper SP before the direct stub call
//   +16 sp_after        helper SP after the direct stub call returns
//   +24 gpr_mismatch    bits 0..7 = RBX,RBP,RDI,RSI,R12,R13,R14,R15 mismatch
//   +32 xmm_mismatch    bits 0..19 = XMM6..XMM15 low/high qword mismatch
//   +40 entry_sp        RSP observed at the entry function's first instruction
//   +48 entry_rbp       RBP observed at the entry function's first instruction
//   +56 shadow_ok       1 when the 32-byte shadow space round-tripped
//
// Win64SwitchRequest layout:
//   +0  new_sp, +8 entry, +16 arg, +24 bounds
//
// ageTestHostStackSwitchWin64Entry(void* report) is the entry called by the
// stub on the arena stack. It records its entry RSP (must be host_top-40 and
// RSP%16==8), its RBP (must be 0, frame chain terminated), writes/reads the
// 32-byte shadow space [RSP+8, RSP+40), and returns a fixed value.

	.text
	.p2align 4
	.globl ageTestHostStackSwitchWin64
ageTestHostStackSwitchWin64:
	// Save the helper caller's callee-saved state.
	pushq %rbp
	pushq %rbx
	pushq %rdi
	pushq %rsi
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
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

	// Local/shadow area; RSP is 16-byte aligned for the direct stub call.
	subq $40, %rsp
	// RCX = report, RDX = request.
	movq %rcx, 32(%rsp)
	movq %rsp, 8(%rcx)              // sp_before

	// Load the stub arguments: RCX=new_sp, RDX=entry, R8=arg, R9=bounds.
	movq 0(%rdx), %rcx
	movq 8(%rdx), %r10
	movq 16(%rdx), %r8
	movq 24(%rdx), %r9
	movq %r10, %rdx

	// Load sentinels into every Win64 callee-saved GPR.
	leaq l_age_test_win64_gpr_sentinels(%rip), %r10
	movq 0(%r10), %rbx
	movq 8(%r10), %rbp
	movq 16(%r10), %rdi
	movq 24(%r10), %rsi
	movq 32(%r10), %r12
	movq 40(%r10), %r13
	movq 48(%r10), %r14
	movq 56(%r10), %r15
	leaq l_age_test_win64_xmm_sentinels(%rip), %r10
	movdqu 0(%r10), %xmm6
	movdqu 16(%r10), %xmm7
	movdqu 32(%r10), %xmm8
	movdqu 48(%r10), %xmm9
	movdqu 64(%r10), %xmm10
	movdqu 80(%r10), %xmm11
	movdqu 96(%r10), %xmm12
	movdqu 112(%r10), %xmm13
	movdqu 128(%r10), %xmm14
	movdqu 144(%r10), %xmm15

	call ageHostStackSwitchWin64

	// Store result and post-call helper SP (same point as sp_before).
	movq 32(%rsp), %r11
	movq %rax, 0(%r11)
	movq %rsp, 16(%r11)

	// GPR mismatch mask (bits 0..7 = RBX,RBP,RDI,RSI,R12,R13,R14,R15).
	xorl %eax, %eax
	leaq l_age_test_win64_gpr_sentinels(%rip), %r10
	movq 0(%r10), %r11
	cmpq %r11, %rbx
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %rax
	movq 8(%r10), %r11
	cmpq %r11, %rbp
	setne %r11b
	movzbl %r11b, %r11d
	shlq $1, %r11
	orq %r11, %rax
	movq 16(%r10), %r11
	cmpq %r11, %rdi
	setne %r11b
	movzbl %r11b, %r11d
	shlq $2, %r11
	orq %r11, %rax
	movq 24(%r10), %r11
	cmpq %r11, %rsi
	setne %r11b
	movzbl %r11b, %r11d
	shlq $3, %r11
	orq %r11, %rax
	movq 32(%r10), %r11
	cmpq %r11, %r12
	setne %r11b
	movzbl %r11b, %r11d
	shlq $4, %r11
	orq %r11, %rax
	movq 40(%r10), %r11
	cmpq %r11, %r13
	setne %r11b
	movzbl %r11b, %r11d
	shlq $5, %r11
	orq %r11, %rax
	movq 48(%r10), %r11
	cmpq %r11, %r14
	setne %r11b
	movzbl %r11b, %r11d
	shlq $6, %r11
	orq %r11, %rax
	movq 56(%r10), %r11
	cmpq %r11, %r15
	setne %r11b
	movzbl %r11b, %r11d
	shlq $7, %r11
	orq %r11, %rax

	// XMM mismatch mask: bits 2*i and 2*i+1 are the low/high qwords of
	// XMM(6+i). Spill each XMM to the local scratch area at 0(%rsp).
	xorl %edx, %edx
	leaq l_age_test_win64_xmm_sentinels(%rip), %r10
	movdqu %xmm6, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 0(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 8(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $1, %r11
	orq %r11, %rdx
	movdqu %xmm7, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 16(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $2, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 24(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $3, %r11
	orq %r11, %rdx
	movdqu %xmm8, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 32(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $4, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 40(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $5, %r11
	orq %r11, %rdx
	movdqu %xmm9, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 48(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $6, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 56(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $7, %r11
	orq %r11, %rdx
	movdqu %xmm10, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 64(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $8, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 72(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $9, %r11
	orq %r11, %rdx
	movdqu %xmm11, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 80(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $10, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 88(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $11, %r11
	orq %r11, %rdx
	movdqu %xmm12, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 96(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $12, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 104(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $13, %r11
	orq %r11, %rdx
	movdqu %xmm13, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 112(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $14, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 120(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $15, %r11
	orq %r11, %rdx
	movdqu %xmm14, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 128(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $16, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 136(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $17, %r11
	orq %r11, %rdx
	movdqu %xmm15, 0(%rsp)
	movq 0(%rsp), %r11
	cmpq 144(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $18, %r11
	orq %r11, %rdx
	movq 8(%rsp), %r11
	cmpq 152(%r10), %r11
	setne %r11b
	movzbl %r11b, %r11d
	shlq $19, %r11
	orq %r11, %rdx

	// Store masks and return (gpr_mask | xmm_mask) == 0.
	movq 32(%rsp), %r10
	movq %rax, 24(%r10)
	movq %rdx, 32(%r10)
	orq %rdx, %rax
	testq %rax, %rax
	sete %al
	movzbl %al, %eax

	addq $40, %rsp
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

	.p2align 4
	.globl ageTestHostStackSwitchWin64Entry
ageTestHostStackSwitchWin64Entry:
	// RCX = report. Record the caller (stub) entry state.
	movq %rsp, 40(%rcx)
	movq %rbp, 48(%rcx)

	// Write and read back all 32 bytes of shadow space [RSP+8, RSP+40).
	movabsq $0x1122334455667788, %rax
	movq %rax, 8(%rsp)
	movq %rax, 16(%rsp)
	movq %rax, 24(%rsp)
	movq %rax, 32(%rsp)
	xorl %r10d, %r10d
	movq 8(%rsp), %r11
	cmpq %rax, %r11
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %r10
	movq 16(%rsp), %r11
	cmpq %rax, %r11
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %r10
	movq 24(%rsp), %r11
	cmpq %rax, %r11
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %r10
	movq 32(%rsp), %r11
	cmpq %rax, %r11
	setne %r11b
	movzbl %r11b, %r11d
	orq %r11, %r10
	xorl %eax, %eax
	testq %r10, %r10
	sete %al
	movq %rax, 56(%rcx)

	// Fixed return value checked by the C++ probe.
	movabsq $0x1122334455667788, %rax
	retq

	.section .rdata,"dr"
	.p2align 4
l_age_test_win64_gpr_sentinels:
	.quad 0x2020202020202021
	.quad 0x2020202020202022
	.quad 0x2020202020202023
	.quad 0x2020202020202024
	.quad 0x2020202020202025
	.quad 0x2020202020202026
	.quad 0x2020202020202027
	.quad 0x2020202020202028
l_age_test_win64_xmm_sentinels:
	.quad 0x3030303030303031
	.quad 0x3030303030303032
	.quad 0x3030303030303033
	.quad 0x3030303030303034
	.quad 0x3030303030303035
	.quad 0x3030303030303036
	.quad 0x3030303030303037
	.quad 0x3030303030303038
	.quad 0x3030303030303039
	.quad 0x303030303030303a
	.quad 0x303030303030303b
	.quad 0x303030303030303c
	.quad 0x303030303030303d
	.quad 0x303030303030303e
	.quad 0x303030303030303f
	.quad 0x3030303030303040
	.quad 0x3030303030303041
	.quad 0x3030303030303042
	.quad 0x3030303030303043
	.quad 0x3030303030303044
