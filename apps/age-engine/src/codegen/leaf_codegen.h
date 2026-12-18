// Module 03 slice S1a: V1 leaf function (caller-supplied ABI) -> SSA low-level C++.
//
// This is a build-time generator library only. It consumes a decoded guest
// instruction byte range plus a caller-supplied functional ABI (FunctionEntry.abi;
// explicit or inferred by 02) and emits two namespace-free snippets for module
// 12 to wrap and write:
//
//   declaration: "u32 lift_fn_<module_id>_<8hex>(std::uint8_t* base);"
//   definition:  "u32 lift_fn_<module_id>_<8hex>(std::uint8_t* base) {
//                 ... return <EAX SSA value>; }"
//
// Host signature contract (all generators in this file): the first host
// parameter is `std::uint8_t* base`, the arena base supplied by the
// caller; the guest ABI parameters follow. `base` is a host pointer, NOT a
// guest parameter: it is not counted in GuestAbi/GuestParam, does not enter
// guest value/EA arithmetic, and does not change guest stack order, return
// value or cleanup. Generated bodies never read a global base; memory helpers
// take base as their first argument (`rd32(base, ea)`/`rd8(base, ea)`/
// `wr32(base, ea, value)`). The base is mutable because the write path needs
// to store guest memory; memory-free generated functions still take the same
// mutable base type. The caller owns base lifetime and should cache it across
// calls; the base is not assumed to survive a call (current targets are
// leaves; future non-leaf codegen must save/re-pass it).
//
// The symbol is derived only from the function module id and EA
// ("age::engine::generated::lift_fn_<module_id>_<8hex>", module id in decimal,
// EA in lowercase 8-digit hex; e.g. module=42, EA=0x1234abcd ->
// "age::engine::generated::lift_fn_42_1234abcd"). The module component keeps
// host symbols distinct across modules whose guest EA spaces overlap. Export
// names / name_hint are never consulted for ABI or behaviour; the ABI is read
// strictly from the FunctionEntry fields the caller supplied.
//
// Linkage/attributes: the snippets are plain external-linkage functions with
// no `static`/`noexcept` or other attributes in this slice. Module 12 owns the
// final wrap and must add/keep linkage and attributes consistently in the
// declaration and definition (including any Stage0 noexcept decision); this
// slice does not claim the snippets already carry Stage0 noexcept.
//
// V1 leaf shape (closed table; anything else is a Diagnostic, never a no-op):
//   structural (skipped; no guest ESP/EBP state): nop (0x90), push ebp,
//     pop ebp, mov ebp,esp, mov esp,ebp, sub esp,imm8/imm32, leave,
//     ret, ret imm16
//   value (SSA u32 value of a GPR): mov r32,r32, mov r32,imm32,
//     add/sub/and/or/xor r32,r32 and r32,imm
//   rejected: cmp/test, all jmp/jcc, call/indirect control transfer, all
//     memory operands, 8/16/64-bit forms, x87/SSE/MMX, rep/lock/segment
//     overrides, trap/int, and every other structure/value form.
//
// The body is straight-line SSA: every value instruction introduces one
// immutable "const u32 vN" local (v0, v1, ...); there is no mutable host copy
// of any guest register (no eax/ecx/... variable, no register file). All
// arithmetic is unsigned 32-bit wrap, so the generated source has no signed
// overflow UB. Flags produced by add/sub/and/or/xor/sub esp are not modelled
// in this slice (V1 has no flag consumers) and are never returned or treated
// as a call value. The zeroing idiom below is a value fact only; it does not
// model flags.
//
// Register rules:
//   - all eight GPRs are undefined at function entry;
//   - reading an undefined GPR -> Diagnostic gen.undef_value_use (except for
//     the zeroing idiom below, which reads neither operand);
//   - writes are allowed only to EAX/ECX/EDX;
//   - writing EBX/ESI/EDI or any ESP/EBP value operation ->
//     Diagnostic gen.form_unsupported (a V1 leaf restriction; the ABI is not
//     changed to accommodate it).
//
// Zeroing idioms (aligned with abi_facts' is_zeroing_idiom / design 02
// §2.4.3): xor r,r and sub r,r with the same non-ESP/EBP 32-bit GPR on both
// sides read neither operand, do not require the GPR to be defined, emit a
// zero SSA value ("const u32 vN = 0u;") and write the destination. All other
// XOR/SUB forms (different registers such as xor eax,ecx, or immediates)
// remain read-modify-write and still report undefined reads. The V1 write
// restriction is unchanged (xor edi,edi is still gen.form_unsupported).
//
// ABI requirement (caller-supplied ABI; this emitter never infers ABI):
//   ABI identity must be present: FunctionEntry.abi_id must not be
//   kUnknownAbi (0) and FunctionEntry.abi.id must equal abi_id; missing or
//   inconsistent identity -> gen.abi_missing. Shape: zero parameters
//   (params_count == 0 and params empty), ArgAreaMode::Direct, RetKind::I32
//   with AbiClass::I32, ReturnDesc.regs == {EAX}, and ReturnDesc.width_bits
//   == 32. Unsupported ABI shapes -> gen.abi_missing.
//   A `ret imm16` / plain `ret` must agree with abi.cleanup.ret_imm_bytes
//   (plain ret requires 0); a mismatch -> gen.layout_mismatch. `ret imm` is
//   metadata only: no guest stack cleanup is emitted.
//
// FunctionEntry/code range requirement:
//   entry.ea must be non-zero (0 is the reserved null guest_fn32; design 02
//   §4.1), and entry.ranges must contain exactly one NormalBody range with
//   begin == entry.ea, end - begin == code.size(), and code_base == entry.ea;
//   otherwise gen.layout_mismatch. The range must end at a `ret`; bytes after
//   ret are rejected. A missing ret is gen.form_unsupported. Empty code is a
//   decode failure (gen.decode_error).
//
// Diagnostic: shared age/contracts/diagnostic.h with phase "emit" (module 12
// may unify phase spelling later), fn_ea, insn_ea/mnemonic/form/reason where
// an instruction is involved. Codes used are design 03 §5.1 spellings:
// gen.decode_error, gen.op_unclassified, gen.form_unsupported,
// gen.undef_value_use, gen.abi_missing, gen.layout_mismatch. No parallel
// diagnostic system is introduced.
//
// Failure semantics: on false, *out is left untouched (no partial snippets);
// *diagnostic (when non-null) is filled. On success, *out is replaced and
// *diagnostic is left untouched. Snippets contain no include, file path, host
// pointer, host RTTI, timestamp or random data; `u32` is assumed visible from
// the wrapping namespace age::engine::generated (module 12 owns the wrap,
// header/definition placement, CMake and compilation).
#pragma once

#include <span>
#include <string>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"

namespace age::engine::codegen {

// Diagnostic codes used by this slice that are not already declared by
// classify.h. They are the design 03 §5.1 spellings, not a new error family.
inline constexpr const char* kDiagCodeUndefValueUse = "gen.undef_value_use";
inline constexpr const char* kDiagCodeAbiMissing = "gen.abi_missing";
inline constexpr const char* kDiagCodeLayoutMismatch = "gen.layout_mismatch";

struct LeafCodegenResult {
    // Fully-qualified host symbol, e.g.
    // "age::engine::generated::lift_fn_42_1234abcd".
    std::string symbol;
    // Declaration snippet, placed by 12 inside namespace
    // age::engine::generated, e.g.
    // "u32 lift_fn_42_1234abcd(std::uint8_t* base);".
    std::string declaration;
    // Definition snippet, placed by 12 inside the same namespace. Contains
    // the straight-line SSA body and the final `return <EAX value>;`.
    std::string definition;
};

// Generate the V1 leaf snippets. See the header comment for the closed table,
// ABI/range requirements, and failure semantics.
bool generate_leaf_function(const age::engine::abi::FunctionEntry& entry,
                            std::span<const u8> code, guest_ea code_base,
                            LeafCodegenResult* out, Diagnostic* diagnostic);

// Probe-only V2 simple-frame codegen. This is a separate closed scope; the V1
// generator above is unchanged.
//
// Accepts only a standard EBP frame (`push ebp; mov ebp,esp; ...; pop ebp;
// ret`) with the same closed instruction table as
// analyze_v2_simple_frame_facts: 32-bit GPR mov/add/sub/and/or/xor, nop,
// `mov r32,[ebp+positive]` stack-argument reads, and `div [ebp+positive]`
// with EDX provably zero. The caller-supplied ABI must be the V2 simple-frame
// shape: exactly two I32 stack parameters in Direct mode
// (params[i].loc = Stack(stack_off i*4, size 4), is_this false), a 32-bit
// I32/{EAX} return, Caller cleanup with ret_imm 0, this_unused true.
//
// The emitted host function is base-first, `u32 lift_fn_...(const
// std::uint8_t* base, u32 a0, u32 a1)`: `base` is the caller-supplied host
// arena pointer (not a guest parameter), and the stack parameters follow as
// C++ `u32` arguments, mapped from the ABI locations by [ebp+disp] ->
// params[disp-8]/4: `[ebp+8]` is `a0`, `[ebp+0Ch]` is `a1`. Guest stack/
// EBP/ESP are never emitted and the guest stack is not used as the parameter
// area; no host pointer enters the guest value domain. The body is
// straight-line const SSA;
// `div` calls the helper `age::engine::rt::div_u32_zero_edx` (defined in
// src/core/div_helper.h), which implements EDX=0 32-bit unsigned division and
// traps explicitly on divisor 0. div flags are not materialized and are never
// returned. The snippets are include-free like V1; the module-12 wrapper
// supplies `#include "core/div_helper.h"` in the generated source.
//
// This is probe-only V2 simple-frame scope, not a complete 03 S2/S3: no
// general guest memory/mem helpers, no locals, no alloca, no address-taken
// args, no branches/calls/CFG, no 05 FramePlan.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings
// (gen.decode_error, gen.form_unsupported, gen.undef_value_use,
// gen.abi_missing, gen.layout_mismatch); phase is "emit".
bool generate_v2_simple_frame_function(const age::engine::abi::FunctionEntry& entry,
                                       std::span<const u8> code,
                                       guest_ea code_base,
                                       LeafCodegenResult* out,
                                       Diagnostic* diagnostic);

// Probe-only V2 memory simple-frame codegen. This is a separate closed scope;
// V1 and V2 simple-frame codegen above are unchanged.
//
// Accepts the standard EBP frame from classify_v2_memory: 32-bit GPR
// mov/add/sub/and/or/xor, nop, mov r32,[ebp+positive] stack-argument reads,
// read-only 32-bit general guest memory forms `[base+disp]` (base is a
// non-frame 32-bit GPR, no index) such as `mov r32,[base+disp]` and
// `add/sub/and/or/xor r32,[base+disp]`, and the byte zero-extension form
// `movzx r32, byte ptr [base+disp]`. There is no div, no memory write, no
// local/LEA/address-taking, no branch/call/CFG, no FP/SSE/MMX/EH. The
// caller-supplied ABI must be the V2 memory shape: one or two I32 stack
// parameters in Direct mode (1 param at Stack(0) for a [ebp+8]-only target,
// or 2 params at Stack(0/4) for [ebp+8]/[ebp+0Ch]), a 32-bit I32/{EAX}
// return, Caller cleanup with ret_imm 0, this_unused true.
//
// The emitted host function is base-first, `u32 lift_fn_...(const
// std::uint8_t* base, u32 a0)` or `(..., u32 a0, u32 a1)`: `base` is the
// caller-supplied host arena pointer (not a guest parameter), and
// [ebp+8]/[ebp+0Ch] map to a0/a1. Guest stack/EBP/ESP are never emitted and no
// host pointer enters the guest value domain. General memory reads are emitted
// as `age::engine::mem::rd32(base, <32-bit EA SSA>)` or
// `static_cast<u32>(age::engine::mem::rd8(base, <32-bit EA SSA>))` from
// src/core/mem_helper.h, which is header-only, base-first and unchecked (the
// module-12 wrapper supplies `#include "core/mem_helper.h"` in the generated
// source). The helper loads no global base. The rd8 cast is the x86 movzx
// zero extension. The EA is computed with u32 wrapping `(base + disp)`; no
// host pointer enters that guest-domain EA computation.
// Memory-source arithmetic uses the loaded u32 value as the right operand;
// sub flags are not materialized, returned or treated as values. The body is
// straight-line const SSA like V1/V2 simple-frame.
//
// This is a probe-only scope, not a complete 03 S2/S3 and not general guest
// memory: no 05 FramePlan/alloca, no checked helper/fault site, no 07 fault
// bridge.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings
// (gen.decode_error, gen.form_unsupported, gen.undef_value_use,
// gen.abi_missing, gen.layout_mismatch); phase is "emit".
bool generate_v2_memory_function(const age::engine::abi::FunctionEntry& entry,
                                 std::span<const u8> code, guest_ea code_base,
                                 LeafCodegenResult* out,
                                 Diagnostic* diagnostic);

// Probe-only V2 flag straight-line codegen. This is a separate closed scope;
// V1/V2 simple-frame/V2 memory/V3 codegen above are unchanged.
//
// Accepts the V2 flag facts shape (analyze_v2_flag_facts): standard EBP
// frame, exactly two [ebp+8]/[ebp+0Ch] I32 stack-argument reads, read-only
// 32-bit guest memory reads used by mov/cmp/test (including
// `cmp [base+disp], r32`), mov/cmp/test/sbb/neg and 32-bit LEA arithmetic,
// one plain return. No branches/CFG, calls, memory writes, locals/movzx/add-
// sub/logic/div/FP/SSE/MMX/prefixes/EH. The caller-supplied ABI must be the
// inferred V2 flag shape (2xI32 Direct stack params, I32/{EAX}, Caller cleanup
// ret_imm 0 with normal_ret_count 1, this_unused) and abi.writes must equal
// facts.exit_writes.
//
// The emitted host function is base-first: `u32 lift_fn_...(const
// std::uint8_t* base, u32 a0, u32 a1)`. base is the caller-supplied host arena
// pointer (not a guest parameter) and no global base is ever read. Memory
// reads are lowered to `age::engine::mem::rd32(base, ea)` (header-only
// unchecked helper; no host pointer enters the guest EA domain). CF is
// materialized as a host `bool f_cf` only where a later sbb consumes it; ZF is
// never materialized unless a consumer exists (this scope has no branches, so
// cmp/test's unused ZF is not emitted). sbb result is u32 wrapping
// `(lhs - rhs - static_cast<u32>(f_cf))`; neg is `(0u - value)`; lea is 32-bit
// (base + index*scale + disp) arithmetic with no memory read. Flags are never
// returned and never part of the ABI.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_flag_function(const age::engine::abi::FunctionEntry& entry,
                               std::span<const u8> code, guest_ea code_base,
                               LeafCodegenResult* out,
                               Diagnostic* diagnostic);

// Probe-only V2 I64 straight-line leaf codegen. This is a separate closed
// scope; V1/V2 simple-frame/V2 memory/V2 flag/V3 codegen above are unchanged.
//
// Accepts the V2 I64 facts shape (analyze_v2_i64_facts): standard EBP frame,
// exactly one [ebp+8] I32 stack-argument read, callee-saved ESI/EDI guest
// save/restore, read-only 32-bit [base+disp] and 8-bit movzx byte [base+disp]
// guest memory reads, 32-bit GPR mov/movzx/cdq/shl/shld/or, and one plain
// return. No branches/calls/memory writes/div/locals/LEA/address-taking/FP/
// SSE/MMX/prefixes/EH. The caller-supplied ABI must be the inferred V2 I64
// shape (1xI32 Direct stack param, I64/EDX:EAX return with regs {EAX,EDX} and
// width_bits 64, Caller cleanup ret_imm 0 with normal_ret_count 1,
// this_unused) and abi.writes must equal facts.exit_writes.
//
// The emitted host function is base-first and returns the guest EDX:EAX pair
// as host u64: `u64 lift_fn_...(std::uint8_t* base, u32 a0)`. base is
// the caller-supplied host arena pointer (not a guest parameter); no global
// base is ever read. Guest registers are function-local mutable u32 values
// (there is no host register file); cdq writes EDX from the sign of EAX;
// shl/shld/or are 32-bit wrapping operations with x86 count masking; guest
// ESI/EDI push/pop are emitted as local save/restore assignments (no guest
// stack). The return value is `(static_cast<u64>(r_edx) << 32) |
// static_cast<u64>(r_eax)`. Guest memory reads lower to
// age::engine::mem::rd32(base, ea)/rd8(base, ea). Flags are not materialized
// (this scope has no flag consumer) and are never returned.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_i64_function(const age::engine::abi::FunctionEntry& entry,
                              std::span<const u8> code, guest_ea code_base,
                              LeafCodegenResult* out,
                              Diagnostic* diagnostic);

// Probe-only V2 memory+shift straight-line leaf codegen. This is a separate
// closed scope; the generators above are unchanged.
//
// Accepts the V2 memory+shift facts shape (analyze_v2_shift_facts): standard
// EBP frame, exactly one [ebp+8] I32 stack-argument read, read-only 32-bit
// [base+disp] and 8-bit movzx byte [base+disp] guest memory reads, 32-bit GPR
// mov/movzx/shl r32,imm8/or, and one plain return. No branches/calls/memory
// writes/div/locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH. The
// caller-supplied ABI must be the inferred V2 shift shape (1xI32 Direct stack
// param, I32/EAX return, Caller cleanup ret_imm 0 with normal_ret_count 1,
// this_unused) and abi.writes must equal facts.exit_writes.
//
// The emitted host function is base-first: `u32 lift_fn_...(const
// std::uint8_t* base, u32 a0)`. base is the caller-supplied host arena
// pointer (not a guest parameter); no global base is ever read. Guest
// registers are function-local mutable u32 values (there is no host register
// file); shl is a 32-bit wrapping shift with the x86 imm8 count masked by
// 0x1F (masked count 0 emits no assignment), or is 32-bit wrapping; guest
// memory reads lower to age::engine::mem::rd32(base, ea)/rd8(base, ea) from
// src/core/mem_helper.h (header-only, base-first, unchecked; no 07 fault
// bridge). Flags written by shl/or are facts only (no consumer) and are not
// materialized or returned. The return value is the EAX u32.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_shift_function(const age::engine::abi::FunctionEntry& entry,
                                std::span<const u8> code, guest_ea code_base,
                                LeafCodegenResult* out,
                                Diagnostic* diagnostic);

// Probe-only V2 FP leaf codegen. This is a separate closed scope; the
// generators above are unchanged.
//
// Accepts the V2 FP facts shape (analyze_v2_fp_facts): standard EBP frame,
// one [ebp+8] I32 stack-argument slot, 32-bit GPR mov/and/or with writes
// limited to EAX/ECX/EDX, the arg-slot write `mov [ebp+8],r32` (modeled as a
// local slot, not guest memory), exactly one x87 `fld dword ptr [ebp+arg]`,
// and one plain return. No general guest memory, branches/calls/CFG, locals,
// LEA, address-taking, div, x87 arithmetic/fenv/MXCSR/x87 stack operations,
// SSE/MMX, prefixes or EH. The caller-supplied ABI must be the inferred V2 FP
// shape (1xI32 Direct stack param, ReturnDesc{kind=F64, value_cls=F64,
// regs={ST0}, width_bits=64}, Caller cleanup ret_imm 0 with
// normal_ret_count 1, this_unused) and abi.writes must equal facts.exit_writes
// (EAX+ST0 for the target; the arg-slot write is not a guest write).
//
// The emitted host function is base-first and returns host double:
// `double lift_fn_...(std::uint8_t* base, u32 a0)`. base is the
// caller-supplied host pointer (not a guest parameter); [ebp+8] is a local
// `u32 arg_slot_0 = a0` (guest stack/EBP/ESP are not emitted). Guest GPRs are
// function-local mutable u32 values (no host register file). The `fld dword`
// takes the 32-bit pattern from the local arg slot, bit-casts it to host
// float, and widens to host double (the generated wrapper supplies <bit>).
// This widening is exact for finite values, signed zeros and infinities and
// independent of x87 precision/rounding control; NaN payload/exception
// behavior is host-defined and NOT claimed by this probe-only slice (the real
// target's and/or mask yields ±1.0 only). The guest ST0 value maps to the
// host double return; there is no fenv/MXCSR/x87 stack model. Flags written by
// and/or are facts only (no consumer) and are not materialized or returned.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_fp_function(const age::engine::abi::FunctionEntry& entry,
                             std::span<const u8> code, guest_ea code_base,
                             LeafCodegenResult* out, Diagnostic* diagnostic);

// Probe-only V2 write/zeroing straight-line leaf codegen. This is a separate
// closed scope; the generators above are unchanged.
//
// Accepts the V2 write facts shape (analyze_v2_write_facts): standard EBP
// frame, exactly one [ebp+8] I32 stack-argument read, 32-bit GPR
// mov r32,r32/imm, the zeroing idiom xor r,r, general 32-bit guest memory
// writes `mov [base+disp], r32` with a non-frame 32-bit base and no index,
// and one plain return. Writes are limited to EAX/ECX/EDX plus guest memory;
// there are no general guest memory reads, branches/calls/CFG/div/locals/LEA/
// address-taking/FP/SSE/MMX/prefixes/EH. The caller-supplied ABI must be the
// inferred V2 write shape (1xI32 Direct stack param, I32/EAX return, Caller
// cleanup ret_imm 0 with normal_ret_count 1, this_unused) and abi.writes must
// equal facts.exit_writes.
//
// The emitted host function is base-first: `u32 lift_fn_...(std::uint8_t*
// base, u32 a0)`. base is the caller-supplied mutable host arena pointer (not
// a guest parameter); no global base is ever read. Guest registers are
// function-local mutable u32 values (there is no host register file); the
// zeroing idiom emits `r_dst = 0u;`. Guest stores lower to
// `age::engine::mem::wr32(base, static_cast<u32>(r_base + disp), r_src)` from
// src/core/mem_helper.h (header-only, base-first, unchecked; no 07 fault
// bridge). The EA is computed with u32 wrapping `(base + disp)`; no host
// pointer enters that guest-domain EA computation. Flags written by xor are
// facts only (no consumer) and are not materialized or returned. The return
// value is the EAX u32; the target zeroes 16 bytes at a0 and returns 0.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_write_function(const age::engine::abi::FunctionEntry& entry,
                                std::span<const u8> code, guest_ea code_base,
                                LeafCodegenResult* out,
                                Diagnostic* diagnostic);

// Probe-only V2 write/read (stdcall copy) straight-line leaf codegen. This is
// a separate closed scope; the generators above are unchanged.
//
// Accepts the V2 write/read facts shape (analyze_v2_write_read_facts): standard
// EBP frame, exactly two [ebp+8]/[ebp+0Ch] I32 stack-argument reads, exactly
// one read-only 32-bit general guest memory read `mov r32,[base+disp]`,
// exactly one 32-bit general guest memory write `mov [base+disp],r32`, 32-bit
// GPR mov r32,r32/imm, the zeroing idiom xor r,r, and one `ret imm16` with
// ret_imm_bytes 8. Writes are limited to EAX/ECX/EDX plus guest memory; no
// branches/calls/CFG/div/locals/LEA/address-taking/FP/SSE/MMX/prefixes/EH.
// The caller-supplied ABI must be the inferred V2 write/read shape (2xI32
// Direct stack params, I32/EAX return, CleanupOwner::Callee with
// ret_imm_bytes 8 and normal_ret_count 1, this_unused) and abi.writes must
// equal facts.exit_writes.
//
// The emitted host function is base-first: `u32 lift_fn_...(std::uint8_t*
// base, u32 a0, u32 a1)`. Both guest stack arguments are received as host
// parameters; cleanup/ret_imm is guest ABI/function-table metadata only and no
// guest stack operation is generated (there is no 05 stack). base is the
// caller-supplied mutable host arena pointer (not a guest parameter); no
// global base is ever read. Guest registers are function-local mutable u32
// values. Guest reads lower to `age::engine::mem::rd32(base, static_cast<u32>(
// r_base + disp))` and stores to `age::engine::mem::wr32(base, ea, value)`
// from src/core/mem_helper.h (header-only, base-first, unchecked; no 07 fault
// bridge). The EA is computed with u32 wrapping; no host pointer enters that
// guest-domain EA computation. Flags written by xor are facts only (no
// consumer) and are not materialized or returned. The return value is the EAX
// u32.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_write_read_function(
    const age::engine::abi::FunctionEntry& entry, std::span<const u8> code,
    guest_ea code_base, LeafCodegenResult* out, Diagnostic* diagnostic);

// Probe-only V2 thiscall straight-line leaf codegen. This is a separate closed
// scope; the generators above are unchanged.
//
// Accepts the V2 thiscall facts shape (analyze_v2_this_facts): standard EBP
// frame, exactly two [ebp+8]/[ebp+0Ch] I32 stack-argument reads, ECX as the
// incoming this pointer (the only entry live-in), exactly two 32-bit general
// guest memory writes `mov [ecx+disp],r32`, 32-bit GPR mov r32,r32/imm, and one
// `ret imm16` with ret_imm_bytes 8. Writes are limited to EAX/ECX/EDX plus
// guest memory; no general guest memory reads/branches/calls/CFG/div/locals/
// LEA/address-taking/FP/SSE/MMX/prefixes/EH. The caller-supplied ABI must be
// the inferred V2 thiscall shape: params_count=3 with params[0] the ECX this
// (I32/size 4 at Register ECX, width 32, size 4, is_this=true),
// params[1]/params[2] I32 stack params at Stack(0/4) with index 1/2, this_loc
// also Register ECX (width 32, size 4), this_unused=false, I32/EAX return,
// Callee cleanup ret_imm_bytes 8 with normal_ret_count 1, and abi.writes must
// equal facts.exit_writes. The host signature is derived from GuestAbi.params
// in order (base is prepended): the is_this param becomes this_ptr and the
// remaining fixed params become a0/a1; the emitter does not hardcode this_ptr.
//
// The emitted host function is base-first with the guest this argument next,
// then the guest stack parameters:
//   u32 lift_fn_...(std::uint8_t* base, u32 this_ptr, u32 a0, u32 a1);
// base is the caller-supplied mutable host arena pointer (not a guest
// parameter); this_ptr is params[0] (the guest ECX this pointer) mapped to
// the function-local r_ecx; a0/a1 are params[1]/params[2] guest stack
// arguments. No guest stack
// cleanup is emitted: Callee/ret_imm 8 is guest ABI/function-table metadata
// (there is no 05 stack). Guest GPRs are function-local u32 values (no host
// register state). Each store lowers to age::engine::mem::wr32(base,
// static_cast<u32>(r_ecx + disp), value) from src/core/mem_helper.h
// (header-only, base-first, unchecked; no 07 fault bridge). There is no
// global base and no host pointer enters the guest value domain. The return is
// the EAX u32 (the target returns a0). No branches/CFG, no flags local.
//
// Failure semantics: on false *out is untouched (no partial snippets) and
// *diagnostic is filled. Codes are the shared design 03 §5.1 spellings; phase
// is "emit".
bool generate_v2_this_function(const age::engine::abi::FunctionEntry& entry,
                               std::span<const u8> code, guest_ea code_base,
                               LeafCodegenResult* out, Diagnostic* diagnostic);

// Probe-only V2 single-ECX frameless CFG leaf codegen. This is a separate
// closed scope; the generators above are unchanged.
//
// Accepts the V2 single-ECX facts shape (analyze_v2_fastcall_facts):
// frameless (no EBP frame, no stack, no guest memory), one Register ECX
// parameter (entry_live_in={ECX}), 32-bit EAX/ECX/EDX mov/test/and/add/shr,
// zeroing xor r,r, direct in-function jmp/jcc with CF/ZF conditions
// (B/Ae/E/Ne/Be/A), a CFG loop, and one plain normal return. Writes are
// limited to EAX/ECX/EDX. This is the probe-only single Register ECX parameter
// equivalence class: a single-argument fastcall and a zero-stack thiscall are
// deliberately not distinguished, and no general call-site/method-slot
// classification is claimed. The caller-supplied ABI must be this generic
// shape: params_count=1 with params[0] I32/size 4 at Register ECX (width 32,
// size 4, is_this=false), this_unused=false (the target reads ECX), this_loc
// absent or informational Register ECX (metadata only), ArgAreaMode::Direct,
// I32/{EAX} return, Caller cleanup ret_imm 0 with unique_ret and
// normal_ret_count 1, and abi.writes equal to facts.exit_writes.
//
// The emitted host function is base-first: `u32 lift_fn_...(std::uint8_t*
// base, u32 a0)`. base is the caller-supplied host arena pointer (not a guest
// parameter) and is unused by this memory-free target; a0 maps to guest ECX.
// Guest EAX/ECX/EDX are function-local u32s (no host register state); EAX/EDX
// start at 0 and ECX from a0. No EBP/ESP/guest stack, no g_base, no host
// pointer in the guest value domain, no memory helper/call. The CFG is emitted
// with labels/goto; CF/ZF are materialized only where the CFG liveness consumes
// them, with x86 ZF semantics for test/add/and/shr and x86 logical SHR (count
// masked by 0x1F; count 0 leaves register/flags unchanged). The return is the
// EAX u32 (popcount target). Failure leaves *out untouched and *diagnostic
// filled; on success *out is replaced and *diagnostic untouched.
bool generate_v2_fastcall_function(const age::engine::abi::FunctionEntry& entry,
                                   std::span<const u8> code, guest_ea code_base,
                                   LeafCodegenResult* out,
                                   Diagnostic* diagnostic);

// Probe-only V3 CFG leaf codegen. This is a separate closed scope; V1/V2
// generators above are unchanged.
//
// Accepts the V3 CFG closed table (analyze_v3_cfg_facts): standard EBP frame,
// three 32-bit EBP stack-argument reads, ESI/EDI guest save/restore, read-only
// 32-bit/8-bit guest memory reads, mov/add/sub/and/or/xor/cmp/test/sar,
// direct in-function jmp/jcc with CF/ZF conditions, and two normal returns.
// The caller-supplied ABI must be the V3 shape: three I32 stack parameters in
// Direct mode (Stack 0/4/8), I32/{EAX} return, Caller cleanup ret_imm 0 with
// normal_ret_count=2, this_unused, and writes that must equal the analyzed
// facts.exit_writes (so saved/restored callee-saved registers are not listed
// as clobbers). The ABI writes equality is validated by codegen. No host
// pointer enters the guest value domain; no guest stack/ESP/EBP state.
//
// Host lowering: `u32 lift_fn_<module>_<ea>(std::uint8_t* base, u32 a0,
// u32 a1, u32 a2)`. `base` is the caller-supplied host arena pointer (not a
// guest parameter); guest stack arguments map to the following host
// parameters; guest ESI/EDI are function-local
// u32 locals (initialized to 0; there is no guest register file), and the
// push/pop guest save/restore is emitted as local assignments so a saved
// register is restored on return and never becomes a guest push/pop stack.
// Guest memory reads become age::engine::mem::rd32(base, ...)/rd8(base, ...)
// (unchecked probe-only helpers with the function's base argument; no global
// base). Control flow uses labels and labeled block scopes with goto/if;
// flags are materialized only when a later CFG consumer needs CF/ZF (flag
// liveness), with x86 CF/ZF semantics. Both ret sites emit their own return.
//
// This is a probe-only V3 CFG scope, not a complete 03 S2/S3 (no calls,
// memory writes, locals/LEA/address-taking, FP/SSE/MMX, EH, 05 FramePlan or
// disabled branches). Failure leaves *out untouched and *diagnostic filled;
// on success *out is replaced and *diagnostic untouched.
bool generate_v3_cfg_function(const age::engine::abi::FunctionEntry& entry,
                              std::span<const u8> code, guest_ea code_base,
                              LeafCodegenResult* out,
                              Diagnostic* diagnostic);

}  // namespace age::engine::codegen
