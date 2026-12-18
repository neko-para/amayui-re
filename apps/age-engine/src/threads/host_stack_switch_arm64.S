// Module 05 host stack switch stub, macOS arm64 (AAPCS64).
//
// uintptr_t ageHostStackSwitchArm64(uintptr_t new_sp,
//                                   uintptr_t (*entry)(void*), void* arg);
//
// Saves the AAPCS64 callee-saved state (x19-x28, x29/x30, d8-d15) and the
// old SP on the old stack, switches SP to new_sp (the StackDesc.host_top host
// address), calls entry(arg), then restores the old SP and all callee-saved
// state and returns entry's result in x0. Caller-saved registers are not
// saved/restored. No host TEB fields exist/set on macOS. No unwind metadata is
// provided across this switch: exceptions/longjmp must not cross it.
//
// new_sp must be 16-byte aligned. AAPCS64 has no shadow space; SP equals the
// exclusive stack top on entry to the callback (the callback's frame grows
// down into the usable stack). x29 is cleared for the callback so the frame
// chain terminates at the switch; it is restored from the old stack on return.

	.text
	.p2align 2
	.globl _ageHostStackSwitchArm64
_ageHostStackSwitchArm64:
	// Save the caller's callee-saved state and return address on the old SP.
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

	// Keep the old SP in a callee-saved register; entry preserves it.
	mov x19, sp
	// x0 = new_sp, x1 = entry, x2 = arg.
	mov x16, x0
	mov x17, x1
	mov x0, x2
	// Terminate the frame-pointer chain at the switch.
	mov x29, #0
	mov sp, x16
	blr x17

	// x0 is the entry return value; restore the old stack and saved state.
	mov sp, x19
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
