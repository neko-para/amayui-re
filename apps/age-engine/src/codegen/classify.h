// Module 03 S0a: closed-table classification and flags facts for V1.
//
// Only the S0a allowed table is accepted; everything else is a structured
// build-time Diagnostic using the shared age/contracts/diagnostic.h shape.
// S0a has no CFG/SSA, no ABI facts, no lowering, and no function discovery.
#pragma once

#include <optional>
#include <string>

#include "age/contracts/diagnostic.h"
#include "codegen/classify_result.h"
#include "codegen/ir.h"
#include "codegen/operand_shape.h"
#include "codegen/result.h"

namespace age::engine::codegen {

// R4a-1: the shared diagnostic codes (result.h), `InsnFacts`/`ClassifyResult`
// (classify_result.h) and the operand-shape predicates (operand_shape.h) moved
// to neutral headers. This legacy header includes them so old probe/tool
// sources keep compiling; the legacy V1/V2/V3 classifier declarations below
// remain until R4b.

// Classify a decoded instruction against the S0a V1 closed table and produce
// flags read/write/undefined facts. Failure is Diagnostic with
// gen.op_unclassified, gen.form_unsupported, or gen.esp_unsupported
// (phase="analyze").
ClassifyResult classify_v1(const DecodedInsn& insn,
                           std::string module = {},
                           std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 simple-frame closed table. This is a distinct, narrower scope
// from V1, not a relaxation of it: V1 behavior is unchanged. V2 accepts only
// a standard EBP frame (push ebp; mov ebp,esp; ...; pop ebp; ret/ret imm16),
// 32-bit GPR mov/add/sub/and/or/xor, nop, 32-bit stack-argument reads of the
// form mov r32,[ebp+disp] / div [ebp+disp] with a positive, 4-byte-aligned
// displacement, and a 32-bit div whose divisor is such a stack-argument read.
// Everything else (memory writes, locals, other memory bases, cmp/test,
// branches, calls, narrow/wide/x87/SSE/MMX, prefixes, non-standard frames,
// 64-bit dividend forms) is a Diagnostic, never a no-op.
ClassifyResult classify_v2_simple_frame(const DecodedInsn& insn,
                                        std::string module = {},
                                        std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 memory simple-frame closed table (a distinct scope; V1 and
// V2 simple-frame behavior are unchanged). It accepts the standard EBP frame
// and 32-bit GPR mov/add/sub/and/or/xor, nop, the V2 simple-frame stack
// argument reads mov r32,[ebp+positive], 32-bit general guest memory reads
// of the form [base+disp] where base is a non-frame 32-bit GPR, there is no
// index register, the address width is 32 bits, and the element width is 32
// bits, and byte zero-extension reads `movzx r32, byte ptr [base+disp]` with
// the same base/index/address-width shape. Both an r32 destination read
// (mov r32,[base+disp]) and a memory source in add/sub/and/or/xor (e.g.
// sub r32,[base+disp]) are accepted. Memory reads are read-only: there are no
// memory writes, no div (the simple frame handles div), no locals/LEA/
// address-taking, no branches/calls/CFG, and no FP/SSE/MMX/x87/EH. Explicit
// prefixes are rejected before the normalized memory shape is examined.
// [base+disp] is not a stack argument and is never recorded as one.
// Everything else is a Diagnostic, never a no-op.
ClassifyResult classify_v2_memory(const DecodedInsn& insn,
                                  std::string module = {},
                                  std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 flag straight-line closed table (a distinct scope; V1, V2
// simple-frame and V2 memory behavior is unchanged). Accepts the standard EBP
// frame, 32-bit GPR mov r32,r32/imm and stack-argument/general memory reads,
// read-only 32-bit memory operands in cmp/test (including `cmp [base+disp],
// r32`), sbb with a register/immediate source (CF consumer), neg,
// 32-bit LEA arithmetic with non-frame GPR base/index and a signed 32-bit
// constant displacement, nop, and ret/ret imm16. Writes are limited to
// EAX/ECX/EDX. No movzx, add/sub/and/or/xor, div, calls, memory writes,
// branches/CFG, locals, indexed general reads, FP/SSE/MMX/x87, prefixes or
// EH. LEA is arithmetic only and is never classified as a memory read or an
// address-taken argument. Flags: cmp/test/sbb/neg write CF/ZF in this scope;
// sbb reads CF. Everything else is a Diagnostic, never a no-op.
ClassifyResult classify_v2_flag(const DecodedInsn& insn,
                                std::string module = {},
                                std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 I64 straight-line closed table (a distinct scope; V1/V2
// simple-frame/V2 memory/V2 flag/V3 behavior is unchanged). Accepts the
// standard EBP frame, callee-saved push/pop esi/edi, 32-bit GPR
// mov/movzx/cdq/shl/shld/or, read-only 32-bit [ebp+positive] stack-argument
// reads, read-only 32-bit [base+disp] general reads, 8-bit movzx byte
// [base+disp] reads, and ret/ret imm16. Writes are limited
// to EAX/ECX/EDX/ESI/EDI (EBX/ESP/EBP value writes rejected). There are no
// branches/calls/div/memory writes/locals/LEA/address-taking, no FP/SSE/MMX,
// no prefixes, and no EH. Flags written by shl/shld/or are recorded as facts
// but this scope has no flag consumer (no instruction reads flags). This is a
// narrow probe-only scope, NOT general 03 S2/S3.
ClassifyResult classify_v2_i64(const DecodedInsn& insn,
                               std::string module = {},
                               std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 memory+shift straight-line closed table (a distinct scope;
// V1/V2 simple-frame/V2 memory/V2 flag/V2 I64/V3 behavior is unchanged).
// Accepts the standard EBP frame, 32-bit GPR mov/movzx/shl r32,imm8/or,
// read-only 32-bit [ebp+positive] stack-argument reads, read-only 32-bit
// [base+disp] general reads, 8-bit movzx byte [base+disp] reads, nop and
// ret/ret imm16. Writes are limited to EAX/ECX/EDX (no EBX/ESP/EBP value
// writes, no callee-saved save/restore). There are no branches/calls/div/
// memory writes/locals/LEA/address-taking, no FP/SSE/MMX, no prefixes, and no
// EH. Flags written by shl/or are recorded as facts but this scope has no flag
// consumer (no instruction reads flags). This is a narrow probe-only scope,
// NOT general 03 S2/S3.
ClassifyResult classify_v2_shift(const DecodedInsn& insn,
                                 std::string module = {},
                                 std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 FP leaf closed table (a distinct scope; V1/V2 simple-frame/
// V2 memory/V2 flag/V2 I64/V2 shift/V3 behavior is unchanged). Accepts the
// standard EBP frame, 32-bit GPR mov/and/or (mov r32,reg/imm/[ebp+arg],
// mov [ebp+arg],r32; and/or r32,reg/imm), read/write of positive aligned
// [ebp+disp] stack-argument slots, the x87 form `fld dword ptr [ebp+arg]`
// (the only x87 instruction accepted), nop and ret/ret imm16. Writes are
// limited to EAX/ECX/EDX. The arg-slot write is not guest memory; all other
// memory operands/writes are rejected. There are no branches/calls/CFG/locals/
// LEA/address-taking/div/fenv/x87 arithmetic or stack operations/SSE/MMX/
// prefixes/EH. Flags written by and/or are recorded as facts, but this scope
// has no flag consumer (no instruction reads flags). `fld dword` is a
// probe-only x87 load whose ST0 result is widened to the M1 double return
// value; no fenv/MXCSR/x87 stack model is implied. Everything else is a
// Diagnostic, never a no-op. This is a narrow probe-only scope, NOT general
// 03 S2/S3 and NOT a complete 09 FP/x87 implementation.
ClassifyResult classify_v2_fp(const DecodedInsn& insn,
                              std::string module = {},
                              std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 write/zeroing straight-line closed table (a distinct scope;
// V1/V2 simple-frame/V2 memory/V2 flag/V3/V2 I64/V2 shift/V2 FP behavior is
// unchanged). Accepts the standard EBP frame, exactly one 32-bit EBP-relative
// stack-argument read at [ebp+8], 32-bit GPR `mov r32,r32`/`mov r32,imm32`,
// the zeroing idiom `xor r,r`, and 32-bit general guest memory writes
// `mov [base+disp], r32` where base is a non-frame 32-bit GPR, there is no
// index register and the address width is 32 bits. Writes are limited to
// EAX/ECX/EDX (the memory-write destination is guest memory, not a register).
// There are no general guest memory reads, calls/branches/CFG, div/locals/
// LEA/address-taking, FP/SSE/MMX/x87/EH or prefixes. Flags written by xor are
// recorded as facts but no accepted instruction reads flags. Everything else
// is a Diagnostic, never a no-op. This is a narrow probe-only scope, NOT
// general 03 S2/S3.
ClassifyResult classify_v2_write(const DecodedInsn& insn,
                                 std::string module = {},
                                 std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 write/read (stdcall copy) straight-line closed table (a
// distinct scope; V1/V2 simple-frame/V2 memory/V2 flag/V3/V2 I64/V2 shift/V2
// FP/V2 write behavior is unchanged). Accepts the standard EBP frame, 32-bit
// GPR `mov r32,r32`/`mov r32,imm32`, the zeroing idiom `xor r,r`, read-only
// stack-argument reads at [ebp+positive] and read-only general 32-bit
// `[base+disp]` reads (non-frame base, no index), 32-bit general guest memory
// writes `mov [base+disp],r32` with the same base shape, nop and ret/ret
// imm16. Writes are limited to EAX/ECX/EDX. There are no branches/calls/CFG/
// div/locals/LEA/address-taking/FP/SSE/MMX/x87/EH or prefixes. Flags written
// by xor are recorded as facts but no accepted instruction reads flags.
// Everything else is a Diagnostic, never a no-op. This is a narrow probe-only
// scope, NOT general 03 S2/S3.
ClassifyResult classify_v2_write_read(
    const DecodedInsn& insn, std::string module = {},
    std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 thiscall straight-line closed table (a distinct scope;
// V1/V2 simple-frame/V2 memory/V2 flag/V3/V2 I64/V2 shift/V2 FP/V2 write/
// write-read behavior is unchanged). Accepts the standard EBP frame, 32-bit
// GPR `mov r32,r32`/`mov r32,imm32`, read-only stack-argument reads at
// [ebp+positive], 32-bit general guest memory writes `mov [base+disp],r32`
// with a non-frame 32-bit base and no index, nop and ret/ret imm16 (the
// V2This facts scope requires ret imm16 == 8). The incoming this pointer
// (ECX) is read as the store base and is not treated as
// an undefined register by this closed scope. Writes are limited to
// EAX/ECX/EDX; there are no general guest memory reads, branches/calls/CFG/
// div/locals/LEA/address-taking/FP/SSE/MMX/x87/EH or prefixes. No accepted
// instruction writes flags. Everything else is a Diagnostic, never a no-op.
// This is a narrow probe-only scope, NOT general 03 S2/S3.
ClassifyResult classify_v2_this(const DecodedInsn& insn,
                                std::string module = {},
                                std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 single-ECX frameless CFG closed table (a distinct scope;
// V1/V2/V3 behavior is unchanged). Accepts only a frameless, no-stack shape:
// no EBP frame, no push/pop/mov esp/ebp, no stack arguments, no memory, no
// calls, no FP/SSE/MMX/prefixes/EH, and no callee-saved registers. The accepted
// value forms are 32-bit EAX/ECX/EDX mov r32,r32 / mov r32,imm32, the zeroing
// idiom xor r,r, test r32,r32/imm, and r32,r32/imm, add r32,r32/imm,
// inc r32 (PF/AF/ZF/SF/OF written, CF unchanged), shr r32,imm8 (x86 0x1F
// count mask; count 0 leaves flags unchanged), direct
// in-function jmp/jcc for CF/ZF conditions B/Ae/E/Ne/Be/A, nop, and ret/ret
// imm16. ECX is the sole Register ECX parameter in this scope and is treated
// as a typed value; it may be read before write and is allowed to be modified
// by the loop body. This scope is the probe-only single Register ECX parameter
// equivalence class (single-argument fastcall and zero-stack thiscall are not
// distinguished; no general call-site/method-slot classification is claimed).
// Flags written by xor/test/and/add (CF/ZF), inc (ZF only among CF/ZF; CF is
// not written) and shr (CF/ZF on a nonzero masked count) are tracked for CFG
// liveness; jcc conditions consume CF/ZF. No memory
// operands, no stack/frame structural forms, no ESP/EBP uses. Everything else
// is a Diagnostic, never a no-op. This is a narrow probe-only scope, NOT
// general 03 S2/S3.
ClassifyResult classify_v2_fastcall(const DecodedInsn& insn,
                                    std::string module = {},
                                    std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V3 CFG closed table (a distinct scope; V1/V2 behavior unchanged).
// Accepts the standard EBP frame, callee-saved push/pop esi/edi, 32-bit GPR
// mov/add/sub/and/or/xor and cmp/test with register/immediate/read-only
// memory sources, `mov r32,[ebp+positive]` stack-argument reads, general
// 32-bit `[base+disp]` reads, `movzx r32, byte ptr [base+disp]`, `sar r32,
// imm8`, direct in-function jmp/jcc with CF/ZF-only conditions (B/Ae/E/Ne/Be/
// A), and ret/ret imm16. No calls, memory writes, locals/LEA/address taking,
// other structures, narrow writes, FP/SSE/MMX, prefixes or EH. Everything
// else is a Diagnostic, never a no-op.
ClassifyResult classify_v3_cfg(const DecodedInsn& insn,
                               std::string module = {},
                               std::optional<guest_ea> fn_ea = std::nullopt);

}  // namespace age::engine::codegen
