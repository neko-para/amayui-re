// Module 05 host stack switch probe helper, macOS arm64 (AAPCS64).
//
// int ageTestHostStackSwitchCalleeSaved(
//     RawSwitchReport* report, uintptr_t new_sp,
//     HostStackEntry entry, void* arg);
//
// Loads distinct sentinels into the AAPCS64 callee-saved registers
// (x19-x28, x29, d8-d15), calls the host stack switch stub directly, then
// checks every sentinel and records whether SP came back unchanged.
//
// RawSwitchReport layout (stride 8, asserted in host_stack_switch_probe.cpp):
//   +0  result          entry return value
//   +8  sp_before       helper SP before the switch
//   +16 sp_after        helper SP after the switch returns
//   +24 gpr_mismatch    bits 0..10 = x19..x29 sentinel mismatch
//   +32 fpr_mismatch    bits 0..7  = d8..d15 sentinel mismatch
//
// The helper saves/restores its own caller's callee-saved registers; the
// sentinels are only live during the direct stub call.

	.text
	.p2align 2
	.globl _ageTestHostStackSwitchCalleeSaved
_ageTestHostStackSwitchCalleeSaved:
	stp x29, x30, [sp, #-16]!
	stp x19, x20, [sp, #-16]!
	stp x21, x22, [sp, #-16]!
	stp x23, x24, [sp, #-16]!
	stp x25, x26, [sp, #-16]!
	stp x27, x28, [sp, #-16]!
	stp d8,  d9,  [sp, #-16]!
	stp d10, d11, [sp, #-16]!
	stp d12, d13, [sp, #-16]!
	stp d14, d15, [sp, #-16]!
	sub sp, sp, #16

	// report = x0; new_sp = x1; entry = x2; arg = x3.
	str x0, [sp]
	mov x4, x0
	mov x0, x1
	mov x1, x2
	mov x2, x3
	mov x5, sp
	str x5, [x4, #8]

	// Sentinel x19..x29 (the 11th entry is x29).
	adrp x9, l_age_test_gpr_sentinels@PAGE
	add x9, x9, l_age_test_gpr_sentinels@PAGEOFF
	ldp x19, x20, [x9, #0]
	ldp x21, x22, [x9, #16]
	ldp x23, x24, [x9, #32]
	ldp x25, x26, [x9, #48]
	ldp x27, x28, [x9, #64]
	ldr x29, [x9, #80]
	adrp x9, l_age_test_fpr_sentinels@PAGE
	add x9, x9, l_age_test_fpr_sentinels@PAGEOFF
	ldp d8,  d9,  [x9, #0]
	ldp d10, d11, [x9, #16]
	ldp d12, d13, [x9, #32]
	ldp d14, d15, [x9, #48]

	// new_sp is in x0, entry in x1, arg in x2.
	bl _ageHostStackSwitchArm64

	// Save result and post-switch SP.
	ldr x4, [sp]
	str x0, [x4, #0]
	mov x5, sp
	str x5, [x4, #16]

	// GPR mismatch mask (bits 0..10 = x19..x29).
	mov x6, #0
	adrp x9, l_age_test_gpr_sentinels@PAGE
	add x9, x9, l_age_test_gpr_sentinels@PAGEOFF
	ldr x5, [x9, #0]
	cmp x19, x5
	cset x11, ne
	orr x6, x6, x11, lsl #0
	ldr x5, [x9, #8]
	cmp x20, x5
	cset x11, ne
	orr x6, x6, x11, lsl #1
	ldr x5, [x9, #16]
	cmp x21, x5
	cset x11, ne
	orr x6, x6, x11, lsl #2
	ldr x5, [x9, #24]
	cmp x22, x5
	cset x11, ne
	orr x6, x6, x11, lsl #3
	ldr x5, [x9, #32]
	cmp x23, x5
	cset x11, ne
	orr x6, x6, x11, lsl #4
	ldr x5, [x9, #40]
	cmp x24, x5
	cset x11, ne
	orr x6, x6, x11, lsl #5
	ldr x5, [x9, #48]
	cmp x25, x5
	cset x11, ne
	orr x6, x6, x11, lsl #6
	ldr x5, [x9, #56]
	cmp x26, x5
	cset x11, ne
	orr x6, x6, x11, lsl #7
	ldr x5, [x9, #64]
	cmp x27, x5
	cset x11, ne
	orr x6, x6, x11, lsl #8
	ldr x5, [x9, #72]
	cmp x28, x5
	cset x11, ne
	orr x6, x6, x11, lsl #9
	ldr x5, [x9, #80]
	cmp x29, x5
	cset x11, ne
	orr x6, x6, x11, lsl #10

	// FPR mismatch mask (bits 0..7 = d8..d15, low 64 bits).
	mov x7, #0
	adrp x9, l_age_test_fpr_sentinels@PAGE
	add x9, x9, l_age_test_fpr_sentinels@PAGEOFF
	ldr x5, [x9, #0]
	fmov x10, d8
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #0
	ldr x5, [x9, #8]
	fmov x10, d9
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #1
	ldr x5, [x9, #16]
	fmov x10, d10
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #2
	ldr x5, [x9, #24]
	fmov x10, d11
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #3
	ldr x5, [x9, #32]
	fmov x10, d12
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #4
	ldr x5, [x9, #40]
	fmov x10, d13
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #5
	ldr x5, [x9, #48]
	fmov x10, d14
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #6
	ldr x5, [x9, #56]
	fmov x10, d15
	cmp x10, x5
	cset x11, ne
	orr x7, x7, x11, lsl #7

	str x6, [x4, #24]
	str x7, [x4, #32]
	orr x6, x6, x7
	cmp x6, #0
	cset w0, eq

	// Restore the helper's caller's callee-saved state.
	add sp, sp, #16
	ldp d14, d15, [sp], #16
	ldp d12, d13, [sp], #16
	ldp d10, d11, [sp], #16
	ldp d8,  d9,  [sp], #16
	ldp x27, x28, [sp], #16
	ldp x25, x26, [sp], #16
	ldp x23, x24, [sp], #16
	ldp x21, x22, [sp], #16
	ldp x19, x20, [sp], #16
	ldp x29, x30, [sp], #16
	ret
	.subsections_via_symbols

	.section __TEXT,__const
	.p2align 3
l_age_test_gpr_sentinels:
	.quad 0x1111111111111119
	.quad 0x1111111111111120
	.quad 0x2222222222222221
	.quad 0x2222222222222222
	.quad 0x3333333333333323
	.quad 0x3333333333333324
	.quad 0x4444444444444425
	.quad 0x4444444444444426
	.quad 0x5555555555555527
	.quad 0x5555555555555528
	.quad 0x6666666666666629
l_age_test_fpr_sentinels:
	.quad 0x7777777777777708
	.quad 0x7777777777777709
	.quad 0x777777777777770a
	.quad 0x777777777777770b
	.quad 0x777777777777770c
	.quad 0x777777777777770d
	.quad 0x777777777777770e
	.quad 0x777777777777770f
