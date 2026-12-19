// Module 03 M1b: standard C++ EH-frame AbiFacts scope (EhFrameCfgFacts).
//
// Independent facts analyzer. It reuses the 03 multi-range CFG builder
// (cfg.cpp), the decoder (decode_instruction through cfg.cpp), the shared
// NormalReturn collection (validator.cpp) and the 03 diagnostic codes. It does
// not modify or delegate to the shared analyze_function / validate_instruction
// closed table: the EH/GS/opaque-call/general-memory facts model is
// scope-specific. No 06/02 table dependency is introduced and no EA, name,
// export or corpus input selects behavior.
#include "codegen/abi_facts.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/cfg.h"
#include "codegen/classify.h"
#include "codegen/emit_util.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

// Design 03 §5.1 spelling (same string as leaf_codegen.h's
// kDiagCodeLayoutMismatch); kept local so this facts analyzer does not depend
// on the S1a codegen header.
inline constexpr const char* kEhLayoutMismatch = "gen.layout_mismatch";
inline constexpr FlagsMask kEhTrackedFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

std::string format_ea(guest_ea ea) { return detail::format_ea(ea); }

Diagnostic make_insn_diagnostic(const DecodedInsn& insn, const char* code,
                                const char* form, std::string reason,
                                guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn.ea;
    if (!insn.mnemonic.empty()) {
        diagnostic.mnemonic = insn.mnemonic;
    }
    diagnostic.form = form;
    diagnostic.reason =
        "[" + format_ea(insn.ea) + "] " + std::move(reason);
    return diagnostic;
}

Diagnostic make_fn_diagnostic(const char* code, const char* form,
                              std::string reason, guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.form = form;
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

std::optional<abi::Reg> abi_reg_for_value_gpr(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default: return std::nullopt;
    }
}

abi::Reg abi_reg_for_any_gpr(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esp): return abi::Reg::ESP;
        case static_cast<u8>(Gpr32::Ebp): return abi::Reg::EBP;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default: return abi::Reg::NONE;
    }
}

bool is_esp_index(u8 index) { return index == static_cast<u8>(Gpr32::Esp); }
bool is_ebp_index(u8 index) { return index == static_cast<u8>(Gpr32::Ebp); }
bool is_callee_saved_index(u8 index) {
    return index == static_cast<u8>(Gpr32::Ebx) ||
           index == static_cast<u8>(Gpr32::Esi) ||
           index == static_cast<u8>(Gpr32::Edi);
}

bool is_gpr32_operand(const Operand& op, u8* index = nullptr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.reg.index >= 8 || op.width_bits != 32) {
        return false;
    }
    if (index != nullptr) {
        *index = op.reg.index;
    }
    return true;
}

bool is_value_gpr32_operand(const Operand& op, u8* index = nullptr) {
    if (!is_gpr32_operand(op, index)) {
        return false;
    }
    return !is_esp_index(op.reg.index) && !is_ebp_index(op.reg.index);
}

bool is_gpr8_operand(const Operand& op, u8* parent = nullptr,
                     u8* byte_offset = nullptr) {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr8 ||
        op.reg.index >= 8 || op.width_bits != 8) {
        return false;
    }
    if (op.reg.index < 4) {
        if (parent != nullptr) {
            *parent = op.reg.index;
        }
        if (byte_offset != nullptr) {
            *byte_offset = 0;
        }
    } else {
        if (parent != nullptr) {
            *parent = static_cast<u8>(op.reg.index - 4);
        }
        if (byte_offset != nullptr) {
            *byte_offset = 1;
        }
    }
    return true;
}

bool immediate_matches(const Operand& op, u8 width_bits) {
    if (op.kind != OperandKind::Imm || op.imm_relative ||
        op.width_bits != width_bits) {
        return false;
    }
    if (width_bits == 32) {
        return op.imm_width_bits == 8 || op.imm_width_bits == 32;
    }
    return op.imm_width_bits == width_bits;
}

bool direct_branch_form(const DecodedInsn& insn) {
    if (insn.operand_count != 1 || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value() ||
        insn.operands[0].kind != OperandKind::Imm ||
        !insn.operands[0].imm_relative ||
        insn.operands[0].width_bits != 32 ||
        !(insn.operands[0].imm_width_bits == 8 ||
          insn.operands[0].imm_width_bits == 32)) {
        return false;
    }
    return true;
}

FlagsMask condition_reads(Cond cond, bool* supported) {
    if (supported != nullptr) {
        *supported = true;
    }
    switch (cond) {
        case Cond::O:
        case Cond::No:
            return kFlagOf;
        case Cond::B:
        case Cond::Ae:
            return kFlagCf;
        case Cond::E:
        case Cond::Ne:
            return kFlagZf;
        case Cond::Be:
        case Cond::A:
            return kFlagCf | kFlagZf;
        case Cond::S:
        case Cond::Ns:
            return kFlagSf;
        case Cond::L:
        case Cond::Ge:
            return kFlagSf | kFlagOf;
        case Cond::Le:
        case Cond::G:
            return kFlagZf | kFlagSf | kFlagOf;
        default:
            if (supported != nullptr) {
                *supported = false;
            }
            return 0;
    }
}

u8 reg_mask(u8 width_bits, u8 byte_offset) {
    u8 mask = 0x0F;
    if (width_bits == 8) {
        mask = 0x01;
    } else if (width_bits == 16) {
        mask = 0x03;
    }
    return static_cast<u8>((mask << byte_offset) & 0x0Fu);
}

struct ParseError {
    const char* code = kDiagCodeFormUnsupported;
    std::string reason;
};

struct RegEffect {
    u8 gpr = 0;
    u8 width_bits = 32;
    u8 byte_offset = 0;
    bool read = false;
    bool write = false;
};

enum class MemClass : u8 { StackArg, FrameLocal, FrameOther, General, Absolute };

struct MemInfo {
    bool present = false;
    MemClass cls = MemClass::General;
    u8 width_bits = 0;
    bool read = false;
    bool write = false;
    bool has_base = false;
    u8 base = 0;
    bool has_index = false;
    u8 index = 0;
    u8 scale = 1;
    std::int32_t disp = 0;
};

struct ParsedInsn {
    Op op = Op::Unclassified;
    InsnRole role = InsnRole::Direct;
    StructuralKind structure = StructuralKind::None;
    FlagsFacts flags;
    std::vector<RegEffect> regs;
    MemInfo mem;
    bool is_lea = false;
    bool is_fs0 = false;
    bool fs0_read = false;
    bool fs0_write = false;
    u8 fs0_reg = 0;
    bool is_push = false;
    bool push_imm = false;
    bool push_reg = false;
    u8 push_reg_index = 0;
    u32 push_imm_value = 0;
    bool push_ebp = false;
    bool is_pop = false;
    u8 pop_reg_index = 0;
    bool is_call = false;
    CallTargetKind call_kind = CallTargetKind::Direct;
    guest_ea call_target_ea = 0;
    u8 call_target_reg = 0;
    MemInfo call_mem;
    bool is_jmp = false;
    bool is_jcc = false;
    Cond cond = Cond::None;
    bool is_ret = false;
    u32 ret_imm = 0;
    bool is_mov_ebp_esp = false;
    bool is_mov_esp_ebp = false;
    bool is_sub_esp_imm = false;
    bool is_add_esp_imm = false;
    bool is_mov_mem_ebp_esp = false;
    bool is_xor_ebp = false;
    u8 xor_ebp_reg = 0;
};

void add_effect(ParsedInsn& parsed, u8 gpr, u8 width_bits, u8 byte_offset,
                bool read, bool write) {
    RegEffect effect;
    effect.gpr = gpr;
    effect.width_bits = width_bits;
    effect.byte_offset = byte_offset;
    effect.read = read;
    effect.write = write;
    parsed.regs.push_back(effect);
}

void add_mem_address_reads(ParsedInsn& parsed, const MemInfo& mem) {
    if (mem.has_base && !is_ebp_index(mem.base) && !is_esp_index(mem.base)) {
        add_effect(parsed, mem.base, 32, 0, true, false);
    }
    if (mem.has_index && !is_ebp_index(mem.index) &&
        !is_esp_index(mem.index)) {
        add_effect(parsed, mem.index, 32, 0, true, false);
    }
}

bool classify_memory(const Operand& op, u8 width_bits, bool read, bool write,
                     MemInfo* out, ParseError* error) {
    auto fail_parse = [&](const char* code, std::string reason) {
        if (error != nullptr) {
            error->code = code;
            error->reason = std::move(reason);
        }
        return false;
    };
    if (op.kind != OperandKind::Mem) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "expected a memory operand");
    }
    if (op.width_bits != width_bits) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "memory operand width does not match the access");
    }
    if (width_bits != 8 && width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "only 8-bit and 32-bit memory accesses are in the "
                          "EH-frame facts scope");
    }
    const MemOperand& mem = op.mem;
    if (mem.address_width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "memory address width must be 32 bits");
    }
    if (mem.has_base) {
        if (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory base must be a 32-bit GPR");
        }
        if (is_esp_index(mem.base.index)) {
            return fail_parse(kDiagCodeEspUnsupported,
                              "ESP-relative memory is outside the EH-frame "
                              "facts scope (no 05 FramePlan)");
        }
    }
    if (mem.has_index) {
        if (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory index must be a 32-bit GPR");
        }
        if (is_esp_index(mem.index.index) ||
            is_ebp_index(mem.index.index)) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "ESP/EBP cannot be a memory index");
        }
        if (mem.scale != 1 && mem.scale != 2 && mem.scale != 4 &&
            mem.scale != 8) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory index scale must be 1/2/4/8");
        }
    }
    const std::int64_t raw_disp = mem.has_disp ? mem.disp : 0;
    MemInfo info;
    info.present = true;
    info.cls = MemClass::General;
    info.width_bits = width_bits;
    info.read = read;
    info.write = write;
    info.has_base = mem.has_base;
    if (mem.has_base) {
        info.base = mem.base.index;
    }
    info.has_index = mem.has_index;
    if (mem.has_index) {
        info.index = mem.index.index;
        info.scale = mem.scale;
    }
    if (mem.has_base) {
        if (raw_disp < static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::min()) ||
            raw_disp > static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::max())) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "memory displacement is outside the signed "
                              "32-bit range");
        }
        info.disp = static_cast<std::int32_t>(raw_disp);
    } else {
        if (mem.has_index) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "absolute memory with an index is not in the "
                              "EH-frame facts scope");
        }
        if (raw_disp < static_cast<std::int64_t>(
                           std::numeric_limits<std::int32_t>::min()) ||
            raw_disp > static_cast<std::int64_t>(0xFFFFFFFFu)) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "absolute memory displacement is outside the "
                              "32-bit guest address range");
        }
        info.disp = static_cast<std::int32_t>(
            static_cast<u32>(static_cast<u64>(raw_disp) & 0xFFFFFFFFu));
    }
    if (!mem.has_base) {
        info.cls = MemClass::Absolute;
        *out = info;
        return true;
    }
    if (is_ebp_index(mem.base.index)) {
        if (mem.has_index) {
            info.cls = MemClass::FrameOther;
        } else if (info.disp < 0) {
            info.cls = MemClass::FrameLocal;
        } else if (info.disp >= 8 && width_bits == 32 &&
                   ((info.disp - 8) % 4) == 0) {
            info.cls = MemClass::StackArg;
        } else {
            info.cls = MemClass::FrameOther;
        }
        *out = info;
        return true;
    }
    info.cls = MemClass::General;
    *out = info;
    return true;
}

// Parse one decoded instruction into the EH-frame facts effects. Returns false
// with a named code/reason for any form outside the scope.
bool parse_insn(const DecodedInsn& insn, ParsedInsn* out, ParseError* error) {
    auto fail_parse = [&](const char* code, std::string reason) {
        if (error != nullptr) {
            error->code = code;
            error->reason = std::move(reason);
        }
        return false;
    };
    ParsedInsn result;
    result.op = insn.op;
    if (insn.encoding != InstructionEncoding::Legacy) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "non-legacy instruction encoding is outside the "
                          "EH-frame facts scope");
    }
    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "the EH-frame facts scope requires 32-bit guest "
                          "address and stack widths");
    }
    // Real compiled functions can contain `test ax,ax` / `test cx,ax` (66
    // operand-size prefix, 16-bit register test). That one 16-bit flag-only
    // form is the only accepted operand-size override; all other 16/64-bit
    // forms stay rejected.
    const bool is_16bit_test =
        insn.op == Op::Test && insn.operand_size_override &&
        insn.operand_count == 2 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr16 &&
        insn.operands[0].reg.index < 8 &&
        insn.operands[0].width_bits == 16 &&
        insn.operands[1].kind == OperandKind::Reg &&
        insn.operands[1].reg.cls == RegClass::Gpr16 &&
        insn.operands[1].reg.index < 8 &&
        insn.operands[1].width_bits == 16;
    if (insn.lock || insn.rep != 0 || insn.address_size_override ||
        insn.has_other_prefix ||
        (insn.operand_size_override && !is_16bit_test)) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "legacy prefixes other than the fs segment override "
                          "on fs:[0] EH moves and the 16-bit register test "
                          "are outside the EH-frame facts scope");
    }
    if (insn.seg_override != SegOverride::None &&
        insn.seg_override != SegOverride::Fs) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "only the fs segment override on fs:[0] EH moves is "
                          "accepted");
    }
    {
        u32 expected_prefixes = 0;
        if (insn.seg_override != SegOverride::None) {
            ++expected_prefixes;
        }
        if (insn.operand_size_override) {
            ++expected_prefixes;
        }
        if (insn.legacy_prefix_count > expected_prefixes) {
            return fail_parse(kDiagCodeFormUnsupported,
                              "extra legacy prefixes are outside the "
                              "EH-frame facts scope");
        }
    }
    if (insn.seg_override == SegOverride::Fs && insn.op != Op::Mov) {
        return fail_parse(kDiagCodeFormUnsupported,
                          "fs segment override is only accepted on the "
                          "fs:[0] EH moves");
    }

    auto handle_memory_source = [&](const Operand& src, u8 width_bits) -> bool {
        MemInfo mem;
        if (!classify_memory(src, width_bits, true, false, &mem, error)) {
            return false;
        }
        result.mem = mem;
        add_mem_address_reads(result, mem);
        return true;
    };

    switch (insn.op) {
        case Op::Nop: {
            if (insn.operand_count != 0 || insn.length != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only the single-byte nop is accepted");
            }
            break;
        }
        case Op::Push: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "push requires one operand");
            }
            const Operand& src = insn.operands[0];
            result.is_push = true;
            if (src.kind == OperandKind::Imm) {
                if (!immediate_matches(src, 32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "push immediate must be a 32-bit "
                                      "non-relative immediate");
                }
                result.push_imm = true;
                result.push_imm_value = static_cast<u32>(src.imm);
            } else if (src.kind == OperandKind::Reg) {
                u8 index = 0;
                if (!is_gpr32_operand(src, &index)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "push register must be a 32-bit GPR");
                }
                if (is_esp_index(index)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "push esp is dynamic ESP outside the "
                                      "EH-frame facts scope");
                }
                result.push_reg = true;
                result.push_reg_index = index;
                result.push_ebp = is_ebp_index(index);
                add_effect(result, index, 32, 0, true, false);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "push source is outside the EH-frame facts "
                                  "scope");
            }
            break;
        }
        case Op::Pop: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "pop requires one operand");
            }
            u8 index = 0;
            if (!is_gpr32_operand(insn.operands[0], &index)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "pop requires a 32-bit GPR operand");
            }
            if (is_esp_index(index)) {
                return fail_parse(kDiagCodeEspUnsupported,
                                  "pop esp is dynamic ESP outside the "
                                  "EH-frame facts scope");
            }
            result.is_pop = true;
            result.pop_reg_index = index;
            break;
        }
        case Op::Mov: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (insn.seg_override == SegOverride::Fs) {
                MemInfo mem;
                if (dst.kind == OperandKind::Mem &&
                    src.kind == OperandKind::Reg) {
                    u8 reg = 0;
                    if (!is_value_gpr32_operand(src, &reg)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov fs:[0],r requires a non-frame "
                                          "32-bit GPR source");
                    }
                    if (!classify_memory(dst, 32, false, true, &mem, error)) {
                        return false;
                    }
                    if (mem.cls != MemClass::Absolute || mem.has_base ||
                        mem.has_index || mem.disp != 0) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "fs override is only accepted on "
                                          "the absolute fs:[0] EH node");
                    }
                    result.is_fs0 = true;
                    result.fs0_write = true;
                    result.fs0_reg = reg;
                    add_effect(result, reg, 32, 0, true, false);
                    *out = std::move(result);
                    return true;
                }
                if (dst.kind == OperandKind::Reg &&
                    src.kind == OperandKind::Mem) {
                    u8 reg = 0;
                    if (!is_value_gpr32_operand(dst, &reg)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov r,fs:[0] requires a non-frame "
                                          "32-bit GPR destination");
                    }
                    if (!classify_memory(src, 32, true, false, &mem, error)) {
                        return false;
                    }
                    if (mem.cls != MemClass::Absolute || mem.has_base ||
                        mem.has_index || mem.disp != 0) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "fs override is only accepted on "
                                          "the absolute fs:[0] EH node");
                    }
                    result.is_fs0 = true;
                    result.fs0_read = true;
                    result.fs0_reg = reg;
                    add_effect(result, reg, 32, 0, false, true);
                    *out = std::move(result);
                    return true;
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "fs override is only accepted on "
                                  "mov r,fs:[0] / mov fs:[0],r");
            }
            if (dst.kind == OperandKind::Reg) {
                u8 dst32 = 0;
                if (is_gpr32_operand(dst, &dst32)) {
                    if (is_ebp_index(dst32) && src.kind == OperandKind::Reg) {
                        u8 src32 = 0;
                        if (is_gpr32_operand(src, &src32) &&
                            is_esp_index(src32)) {
                            result.is_mov_ebp_esp = true;
                            result.structure = StructuralKind::SetFrameBase;
                            *out = std::move(result);
                            return true;
                        }
                    }
                    if (is_esp_index(dst32)) {
                        u8 src32 = 0;
                        if (src.kind == OperandKind::Reg &&
                            is_gpr32_operand(src, &src32) &&
                            is_ebp_index(src32)) {
                            result.is_mov_esp_ebp = true;
                            result.structure = StructuralKind::RestoreStack;
                            *out = std::move(result);
                            return true;
                        }
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "mov esp,<non-ebp> is dynamic ESP "
                                          "outside the EH-frame facts scope");
                    }
                    if (is_ebp_index(dst32)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "EBP cannot be a value-register "
                                          "destination");
                    }
                    // Non-frame 32-bit GPR destination.
                    if (src.kind == OperandKind::Reg) {
                        u8 src32 = 0;
                        if (!is_gpr32_operand(src, &src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,r32 requires a 32-bit "
                                              "GPR source");
                        }
                        if (is_esp_index(src32)) {
                            add_effect(result, dst32, 32, 0, false, true);
                        } else if (is_ebp_index(src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,ebp is not accepted in "
                                              "the EH-frame facts scope");
                        } else {
                            add_effect(result, src32, 32, 0, true, false);
                            add_effect(result, dst32, 32, 0, false, true);
                        }
                        *out = std::move(result);
                        return true;
                    }
                    if (src.kind == OperandKind::Imm) {
                        if (!immediate_matches(src, 32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r32,imm requires an 8/32 "
                                              "bit immediate");
                        }
                        add_effect(result, dst32, 32, 0, false, true);
                        *out = std::move(result);
                        return true;
                    }
                    if (src.kind == OperandKind::Mem) {
                        if (!handle_memory_source(src, 32)) {
                            return false;
                        }
                        add_effect(result, dst32, 32, 0, false, true);
                        *out = std::move(result);
                        return true;
                    }
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "mov r32 source is outside the "
                                      "EH-frame facts scope");
                }
                if (dst.reg.cls == RegClass::Gpr8 && dst.width_bits == 8) {
                    u8 dst_parent = 0;
                    u8 dst_offset = 0;
                    is_gpr8_operand(dst, &dst_parent, &dst_offset);
                    if (src.kind == OperandKind::Reg) {
                        u8 src_parent = 0;
                        u8 src_offset = 0;
                        if (!is_gpr8_operand(src, &src_parent, &src_offset)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r8,r8 requires an 8-bit "
                                              "GPR source");
                        }
                        add_effect(result, src_parent, 8, src_offset, true,
                                   false);
                        add_effect(result, dst_parent, 8, dst_offset, false,
                                   true);
                        *out = std::move(result);
                        return true;
                    }
                    if (src.kind == OperandKind::Imm) {
                        if (!immediate_matches(src, 8)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov r8,imm requires an 8-bit "
                                              "immediate");
                        }
                        add_effect(result, dst_parent, 8, dst_offset, false,
                                   true);
                        *out = std::move(result);
                        return true;
                    }
                    if (src.kind == OperandKind::Mem) {
                        if (!handle_memory_source(src, 8)) {
                            return false;
                        }
                        add_effect(result, dst_parent, 8, dst_offset, false,
                                   true);
                        *out = std::move(result);
                        return true;
                    }
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "mov r8 source is outside the "
                                      "EH-frame facts scope");
                }
                if (is_esp_index(dst.reg.index)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "unsupported ESP destination");
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov register destination is outside the "
                                  "EH-frame facts scope");
            }
            if (dst.kind == OperandKind::Mem) {
                const u8 width = dst.width_bits;
                if (width != 8 && width != 32) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "memory stores are 8-bit or 32-bit");
                }
                MemInfo mem;
                if (!classify_memory(dst, width, false, true, &mem, error)) {
                    return false;
                }
                if (src.kind == OperandKind::Reg) {
                    if (width == 32) {
                        u8 src32 = 0;
                        if (!is_gpr32_operand(src, &src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov [mem],r32 requires a 32-bit "
                                              "GPR source");
                        }
                        if (is_esp_index(src32)) {
                            if (mem.cls != MemClass::StackArg &&
                                mem.cls != MemClass::FrameLocal &&
                                mem.cls != MemClass::FrameOther) {
                                return fail_parse(
                                    kDiagCodeFormUnsupported,
                                    "mov [mem],esp is only accepted for an "
                                    "EBP-relative structural ESP capture");
                            }
                            result.is_mov_mem_ebp_esp = true;
                            result.mem = mem;
                            *out = std::move(result);
                            return true;
                        }
                        if (is_ebp_index(src32)) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "mov [mem],ebp is not accepted");
                        }
                        add_effect(result, src32, 32, 0, true, false);
                        result.mem = mem;
                        add_mem_address_reads(result, mem);
                        *out = std::move(result);
                        return true;
                    }
                    u8 src_parent = 0;
                    u8 src_offset = 0;
                    if (!is_gpr8_operand(src, &src_parent, &src_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov [mem],r8 requires an 8-bit GPR "
                                          "source");
                    }
                    add_effect(result, src_parent, 8, src_offset, true, false);
                    result.mem = mem;
                    add_mem_address_reads(result, mem);
                    *out = std::move(result);
                    return true;
                }
                if (src.kind == OperandKind::Imm) {
                    if (!immediate_matches(src, width)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "mov [mem],imm width does not match "
                                          "the memory operand");
                    }
                    result.mem = mem;
                    add_mem_address_reads(result, mem);
                    *out = std::move(result);
                    return true;
                }
                return fail_parse(kDiagCodeFormUnsupported,
                                  "mov [mem] source is outside the EH-frame "
                                  "facts scope");
            }
            return fail_parse(kDiagCodeFormUnsupported,
                              "mov form is outside the EH-frame facts scope");
        }
        case Op::Lea: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea requires exactly two operands");
            }
            u8 dst32 = 0;
            if (!is_value_gpr32_operand(insn.operands[0], &dst32)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea destination must be a non-frame 32-bit "
                                  "GPR");
            }
            if (insn.operands[1].kind != OperandKind::Mem ||
                insn.operands[1].width_bits != 32) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "lea source must be a 32-bit memory-address "
                                  "operand");
            }
            MemInfo mem;
            if (!classify_memory(insn.operands[1], 32, false, false, &mem,
                                 error)) {
                return false;
            }
            result.is_lea = true;
            result.mem = mem;
            add_mem_address_reads(result, mem);
            add_effect(result, dst32, 32, 0, false, true);
            *out = std::move(result);
            return true;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary value forms require two operands");
            }
            if (insn.operand_size_override) {
                if (!is_16bit_test) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "the only accepted operand-size "
                                      "override is 16-bit test r16,r16");
                }
                const u8 dst16 = insn.operands[0].reg.index;
                const u8 src16 = insn.operands[1].reg.index;
                add_effect(result, dst16, 16, 0, true, false);
                add_effect(result, src16, 16, 0, true, false);
                result.flags.written = kEhTrackedFlags;
                *out = std::move(result);
                return true;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if ((insn.op == Op::Add || insn.op == Op::Sub) &&
                dst.kind == OperandKind::Reg) {
                u8 idx = 0;
                if (is_gpr32_operand(dst, &idx) && is_esp_index(idx)) {
                    if (!immediate_matches(src, 32)) {
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "add/sub esp with a non-immediate "
                                          "source is outside the EH-frame "
                                          "facts scope");
                    }
                    if (insn.op == Op::Add) {
                        result.is_add_esp_imm = true;
                    } else {
                        result.is_sub_esp_imm = true;
                    }
                    result.flags.undefined = kEhTrackedFlags;
                    *out = std::move(result);
                    return true;
                }
            }
            const bool compare_only =
                insn.op == Op::Cmp || insn.op == Op::Test;
            const bool zeroing =
                !compare_only &&
                detail::is_zeroing_idiom(insn, dst, src);
            u8 width = 0;
            bool dst_is_reg = false;
            u8 dst_parent = 0;
            u8 dst_offset = 0;
            u8 dst32 = 0;
            if (dst.kind == OperandKind::Reg) {
                if (is_value_gpr32_operand(dst, &dst32)) {
                    width = 32;
                    dst_is_reg = true;
                    dst_parent = dst32;
                    dst_offset = 0;
                } else if (dst.reg.cls == RegClass::Gpr8 &&
                           dst.width_bits == 8) {
                    if (insn.op != Op::Cmp && insn.op != Op::Test) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "8-bit ALU forms are limited to "
                                          "cmp/test in the EH-frame facts "
                                          "scope");
                    }
                    width = 8;
                    dst_is_reg = true;
                    is_gpr8_operand(dst, &dst_parent, &dst_offset);
                } else if (dst.reg.cls == RegClass::Gpr32 &&
                           dst.width_bits == 32 &&
                           is_esp_index(dst.reg.index)) {
                    return fail_parse(kDiagCodeEspUnsupported,
                                      "unsupported ESP binary destination");
                } else {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary destination is outside the "
                                      "EH-frame facts scope");
                }
            } else if (dst.kind == OperandKind::Mem) {
                width = dst.width_bits;
                if (width != 8 && width != 32) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary memory destination is 8-bit or "
                                      "32-bit");
                }
                MemInfo mem;
                if (!classify_memory(dst, width, true, !compare_only, &mem,
                                     error)) {
                    return false;
                }
                result.mem = mem;
                add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary destination is outside the "
                                  "EH-frame facts scope");
            }

            // Constant-result forms (or 0xFFFFFFFF / and 0) do not read the
            // destination register.
            const bool constant_result =
                dst_is_reg && width == 32 && src.kind == OperandKind::Imm &&
                !src.imm_relative && src.width_bits == 32 &&
                ((insn.op == Op::Or &&
                  static_cast<u32>(src.imm) == 0xFFFFFFFFu) ||
                 (insn.op == Op::And && static_cast<u32>(src.imm) == 0u));

            if (dst_is_reg) {
                if (compare_only || (!zeroing && !constant_result)) {
                    add_effect(result, dst_parent, width, dst_offset, true,
                               false);
                }
            }

            // Source operand.
            if (src.kind == OperandKind::Reg) {
                if (width == 32) {
                    u8 src32 = 0;
                    if (!is_gpr32_operand(src, &src32)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "binary r32 source must be a "
                                          "32-bit GPR");
                    }
                    if (is_esp_index(src32)) {
                        return fail_parse(kDiagCodeEspUnsupported,
                                          "ESP is not a binary value source");
                    }
                    if (is_ebp_index(src32)) {
                        if (insn.op != Op::Xor || !dst_is_reg) {
                            return fail_parse(kDiagCodeFormUnsupported,
                                              "EBP is only accepted as the "
                                              "GS-cookie xor source");
                        }
                        result.is_xor_ebp = true;
                        result.xor_ebp_reg = dst32;
                    } else if (!zeroing) {
                        add_effect(result, src32, 32, 0, true, false);
                    }
                } else {
                    u8 src_parent = 0;
                    u8 src_offset = 0;
                    if (!is_gpr8_operand(src, &src_parent, &src_offset)) {
                        return fail_parse(kDiagCodeFormUnsupported,
                                          "binary r8 source must be an 8-bit "
                                          "GPR");
                    }
                    if (!zeroing) {
                        add_effect(result, src_parent, 8, src_offset, true,
                                   false);
                    }
                }
            } else if (src.kind == OperandKind::Imm) {
                if (!immediate_matches(src, width)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "binary immediate width does not match "
                                      "the destination");
                }
            } else if (src.kind == OperandKind::Mem) {
                if (!handle_memory_source(src, width)) {
                    return false;
                }
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "binary source is outside the EH-frame "
                                  "facts scope");
            }

            if (dst_is_reg && !compare_only) {
                add_effect(result, dst_parent, width, dst_offset, false, true);
            }
            result.flags.written = kEhTrackedFlags;
            *out = std::move(result);
            return true;
        }
        case Op::Sbb: {
            if (insn.operand_count != 2) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb requires exactly two operands");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst32 = 0;
            if (!is_value_gpr32_operand(dst, &dst32)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb destination must be a non-frame 32-bit "
                                  "GPR");
            }
            add_effect(result, dst32, 32, 0, true, true);
            if (src.kind == OperandKind::Reg) {
                u8 src32 = 0;
                if (!is_value_gpr32_operand(src, &src32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "sbb source must be a non-frame 32-bit "
                                      "GPR");
                }
                add_effect(result, src32, 32, 0, true, false);
            } else if (src.kind == OperandKind::Imm) {
                if (!immediate_matches(src, 32)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "sbb immediate must be an 8/32-bit "
                                      "immediate");
                }
            } else if (src.kind == OperandKind::Mem) {
                if (!handle_memory_source(src, 32)) {
                    return false;
                }
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "sbb source is outside the EH-frame facts "
                                  "scope");
            }
            result.flags.read = kFlagCf;
            result.flags.written = kEhTrackedFlags;
            *out = std::move(result);
            return true;
        }
        case Op::Inc: {
            if (insn.operand_count != 1 ||
                !is_value_gpr32_operand(insn.operands[0])) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "inc requires a non-frame 32-bit GPR");
            }
            u8 idx = 0;
            is_value_gpr32_operand(insn.operands[0], &idx);
            add_effect(result, idx, 32, 0, true, true);
            result.flags.written = kFlagZf | kFlagSf | kFlagOf;
            *out = std::move(result);
            return true;
        }
        case Op::Sar:
        case Op::Shr: {
            if (insn.operand_count != 2 ||
                !is_value_gpr32_operand(insn.operands[0])) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "shift requires a non-frame 32-bit GPR "
                                  "destination and an imm8 count");
            }
            const Operand& count = insn.operands[1];
            if (count.kind != OperandKind::Imm || count.imm_relative ||
                count.imm_width_bits != 8) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "shift count must be an 8-bit immediate");
            }
            u8 idx = 0;
            is_value_gpr32_operand(insn.operands[0], &idx);
            add_effect(result, idx, 32, 0, true, true);
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            if (masked != 0) {
                result.flags.written = kFlagCf | kFlagZf;
                result.flags.undefined = kFlagSf | kFlagOf;
            }
            *out = std::move(result);
            return true;
        }
        case Op::Jmp: {
            if (!direct_branch_form(insn)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only a direct in-function jmp is accepted; "
                                  "indirect/tail jmp is outside the scope");
            }
            result.is_jmp = true;
            *out = std::move(result);
            return true;
        }
        case Op::Jcc: {
            if (!direct_branch_form(insn)) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only a direct in-function jcc is accepted");
            }
            bool supported = false;
            const FlagsMask read = condition_reads(insn.cond, &supported);
            if (!supported) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "conditional branch condition is not in the "
                                  "shared CF/ZF/SF/OF table");
            }
            result.is_jcc = true;
            result.cond = insn.cond;
            result.flags.read = read;
            *out = std::move(result);
            return true;
        }
        case Op::Call: {
            if (insn.operand_count != 1) {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "call requires exactly one operand");
            }
            const Operand& target = insn.operands[0];
            result.is_call = true;
            if (insn.branch == BranchKind::Direct) {
                if (!direct_branch_form(insn)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "only a direct rel32 call target is "
                                      "accepted as a direct call");
                }
                result.call_kind = CallTargetKind::Direct;
                result.call_target_ea = insn.branch_target.value_or(0);
            } else if (insn.branch == BranchKind::IndirectReg) {
                u8 index = 0;
                if (!is_gpr32_operand(target, &index)) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "register call target must be a 32-bit "
                                      "GPR");
                }
                result.call_kind = CallTargetKind::Register;
                result.call_target_reg = index;
                add_effect(result, index, 32, 0, true, false);
            } else if (insn.branch == BranchKind::IndirectMem) {
                MemInfo mem;
                if (!classify_memory(target, 32, true, false, &mem, error)) {
                    return false;
                }
                mem.read = false;
                mem.write = false;
                result.call_kind = CallTargetKind::Memory;
                result.call_mem = mem;
                add_mem_address_reads(result, mem);
            } else {
                return fail_parse(kDiagCodeFormUnsupported,
                                  "only near direct/register/memory calls are "
                                  "in the EH-frame facts scope");
            }
            result.flags.undefined = kEhTrackedFlags;
            *out = std::move(result);
            return true;
        }
        case Op::Ret: {
            result.is_ret = true;
            if (insn.operand_count == 0) {
                result.structure = StructuralKind::Ret;
                result.ret_imm = 0;
                *out = std::move(result);
                return true;
            }
            if (insn.operand_count == 1) {
                const Operand& imm = insn.operands[0];
                if (imm.kind != OperandKind::Imm || imm.width_bits != 16 ||
                    imm.imm_width_bits != 16 || imm.imm_relative) {
                    return fail_parse(kDiagCodeFormUnsupported,
                                      "only ret and ret imm16 are accepted");
                }
                result.structure = StructuralKind::RetImm;
                result.ret_imm = static_cast<u32>(imm.imm & 0xFFFFu);
                *out = std::move(result);
                return true;
            }
            return fail_parse(kDiagCodeFormUnsupported,
                              "only ret and ret imm16 are accepted");
        }
        case Op::Unclassified:
            return fail_parse(kDiagCodeOpUnclassified,
                              "decoded instruction is not in the normalized "
                              "op table");
        case Op::Leave:
            return fail_parse(kDiagCodeFormUnsupported,
                              "leave is outside the EH-frame facts scope");
        default:
            return fail_parse(kDiagCodeFormUnsupported,
                              "instruction form is outside the EH-frame facts "
                              "table");
    }
    *out = std::move(result);
    return true;
}

ClassifyResult classify_eh_frame_facts_instruction(
    const DecodedInsn& insn, std::string module,
    std::optional<guest_ea> fn_ea) {
    (void)module;
    ClassifyResult result;
    ParsedInsn parsed;
    ParseError error;
    if (!parse_insn(insn, &parsed, &error)) {
        result.diagnostic = make_insn_diagnostic(
            insn, error.code, "eh_facts_instruction",
            std::move(error.reason), fn_ea.value_or(0));
        return result;
    }
    InsnFacts facts;
    facts.role = parsed.role;
    facts.structure = parsed.structure;
    facts.flags = parsed.flags;
    result.facts = facts;
    return result;
}

bool single_write_reg(const ParsedInsn& parsed, u8* reg) {
    bool found = false;
    u8 value = 0;
    for (const RegEffect& effect : parsed.regs) {
        if (effect.write) {
            if (found) {
                return false;
            }
            found = true;
            value = effect.gpr;
        }
    }
    if (found && reg != nullptr) {
        *reg = value;
    }
    return found;
}

bool single_read_reg(const ParsedInsn& parsed, u8* reg) {
    bool found = false;
    u8 value = 0;
    for (const RegEffect& effect : parsed.regs) {
        if (effect.read) {
            if (found) {
                return false;
            }
            found = true;
            value = effect.gpr;
        }
    }
    if (found && reg != nullptr) {
        *reg = value;
    }
    return found;
}

enum class PushRole : u8 { None, Registration, Save, Temp };

struct SaveEntry {
    bool is_save = false;
    u8 reg = 0;

    friend bool operator==(const SaveEntry&, const SaveEntry&) = default;
};

struct PrologueSaved {
    u8 reg = 0;
    guest_ea save_ea = 0;
};

struct PrologueInfo {
    std::size_t last_index = 0;
    EhFramePrologueFacts facts;
    std::vector<PushRole> push_roles;
    std::vector<PrologueSaved> saved;
};

bool recognize_prologue(const Cfg& cfg,
                        const std::vector<ParsedInsn>& parsed,
                        guest_ea function_ea, PrologueInfo* out,
                        Diagnostic* diagnostic) {
    const std::size_t limit =
        cfg.blocks[cfg.entry_block].insn_indices.size();
    auto fail_at = [&](std::size_t index, std::string reason) {
        const DecodedInsn& insn = cfg.insns[index].insn;
        return fail(diagnostic,
                    make_insn_diagnostic(insn, kDiagCodeFormUnsupported,
                                         "eh_frame_prologue",
                                         std::move(reason), function_ea));
    };
    auto fail_fn = [&](std::string reason) {
        return fail(diagnostic,
                    make_fn_diagnostic(kDiagCodeFormUnsupported,
                                       "eh_frame_prologue", std::move(reason),
                                       function_ea));
    };
    if (limit < 6) {
        return fail_fn("code ended before the standard C++ EH frame prologue");
    }
    out->push_roles.assign(parsed.size(), PushRole::None);
    if (!(parsed[0].is_push && parsed[0].push_reg &&
          parsed[0].push_reg_index == static_cast<u8>(Gpr32::Ebp))) {
        return fail_at(0, "the EH-frame scope requires push ebp at entry");
    }
    if (!parsed[1].is_mov_ebp_esp) {
        return fail_at(1,
                       "the EH-frame scope requires mov ebp,esp at entry");
    }
    if (!(parsed[2].is_push && parsed[2].push_imm &&
          parsed[2].push_imm_value == 0xFFFFFFFFu)) {
        return fail_at(2,
                       "the standard C++ EH prologue requires push -1");
    }
    out->facts.push_minus_one_ea = cfg.insns[2].insn.ea;
    if (!(parsed[3].is_push && parsed[3].push_imm)) {
        return fail_at(3,
                       "the standard C++ EH prologue requires push handler-imm");
    }
    out->facts.push_handler_ea = cfg.insns[3].insn.ea;
    out->facts.handler_push_imm = parsed[3].push_imm_value;
    if (!parsed[4].fs0_read) {
        return fail_at(4,
                       "the standard C++ EH prologue requires mov r,fs:[0]");
    }
    const u8 fs0_reg = parsed[4].fs0_reg;
    if (is_esp_index(fs0_reg) || is_ebp_index(fs0_reg)) {
        return fail_at(4,
                       "fs:[0] read destination must be a non-frame GPR");
    }
    out->facts.fs0_read_ea = cfg.insns[4].insn.ea;
    if (!(parsed[5].is_push && parsed[5].push_reg &&
          parsed[5].push_reg_index == fs0_reg)) {
        return fail_at(5,
                       "the standard C++ EH prologue requires push r for "
                       "the saved fs:[0] value");
    }
    out->facts.fs0_push_ea = cfg.insns[5].insn.ea;

    std::array<bool, 8> written_in_prologue{};
    std::array<bool, 8> saved_once{};
    written_in_prologue[fs0_reg] = true;

    std::size_t index = 6;
    bool gs_seen = false;
    bool found_node = false;
    while (index < limit) {
        const ParsedInsn& current = parsed[index];
        if (current.is_sub_esp_imm) {
            ++index;
            continue;
        }
        if (current.is_lea) {
            found_node = true;
            break;
        }
        if (current.is_push) {
            if (current.push_ebp) {
                return fail_at(index,
                               "push ebp appears outside the prologue entry");
            }
            if (!current.push_reg) {
                return fail_at(index,
                               "an immediate push is not a frame-setup "
                               "operation");
            }
            const u8 reg = current.push_reg_index;
            if (is_esp_index(reg)) {
                return fail_at(index, "push esp is dynamic ESP");
            }
            const bool callee = is_callee_saved_index(reg);
            if (callee && !saved_once[reg] && !written_in_prologue[reg]) {
                saved_once[reg] = true;
                out->push_roles[index] = PushRole::Save;
                out->saved.push_back(
                    PrologueSaved{reg, cfg.insns[index].insn.ea});
            } else {
                out->push_roles[index] = PushRole::Temp;
            }
            ++index;
            continue;
        }
        // GS cookie triple: mov rB,[abs32]; xor rB,ebp; mov [ebp+neg],rB.
        {
            u8 abs_reg = 0;
            const bool is_abs_read =
                current.op == Op::Mov && !current.is_lea &&
                !current.is_fs0 && current.mem.present &&
                current.mem.cls == MemClass::Absolute &&
                current.mem.width_bits == 32 && current.mem.read &&
                !current.mem.write && single_write_reg(current, &abs_reg);
            if (is_abs_read) {
                if (gs_seen) {
                    return fail_at(index,
                                   "more than one GS cookie setup triple");
                }
                if (index + 2 >= limit) {
                    return fail_at(index,
                                   "truncated GS cookie setup triple");
                }
                u8 local_reg = 0;
                const bool middle_ok =
                    parsed[index + 1].op == Op::Xor &&
                    parsed[index + 1].is_xor_ebp &&
                    parsed[index + 1].xor_ebp_reg == abs_reg;
                const bool last_ok =
                    parsed[index + 2].op == Op::Mov &&
                    !parsed[index + 2].is_lea &&
                    !parsed[index + 2].is_fs0 &&
                    parsed[index + 2].mem.present &&
                    parsed[index + 2].mem.cls == MemClass::FrameLocal &&
                    parsed[index + 2].mem.width_bits == 32 &&
                    parsed[index + 2].mem.write &&
                    !parsed[index + 2].mem.read &&
                    single_read_reg(parsed[index + 2], &local_reg) &&
                    local_reg == abs_reg;
                if (!middle_ok || !last_ok) {
                    return fail_at(index,
                                   "malformed GS cookie setup triple");
                }
                gs_seen = true;
                written_in_prologue[abs_reg] = true;
                index += 3;
                continue;
            }
        }
        return fail_at(index,
                       "instruction is not a standard C++ EH frame-setup "
                       "operation");
    }
    if (!found_node) {
        return fail_fn(
            "the standard C++ EH prologue requires lea r,[ebp+neg] after "
            "frame setup");
    }
    const ParsedInsn& lea = parsed[index];
    if (!(lea.mem.has_base &&
          lea.mem.base == static_cast<u8>(Gpr32::Ebp) &&
          !lea.mem.has_index && lea.mem.disp < 0 &&
          lea.mem.width_bits == 32)) {
        return fail_at(index,
                       "the EH node lea must be lea r,[ebp+negative disp] "
                       "without an index");
    }
    u8 node_reg = 0;
    if (!single_write_reg(lea, &node_reg)) {
        return fail_at(index, "the EH node lea must write one non-frame GPR");
    }
    if (index + 1 >= limit) {
        return fail_at(index,
                       "the EH node lea is not followed by mov fs:[0],r");
    }
    const ParsedInsn& fs_write = parsed[index + 1];
    if (!(fs_write.fs0_write && fs_write.fs0_reg == node_reg)) {
        return fail_at(index + 1,
                       "the EH node registration must be mov fs:[0],r with "
                       "the lea destination register");
    }
    out->facts.node_lea_ea = cfg.insns[index].insn.ea;
    out->facts.node_ebp_disp = lea.mem.disp;
    out->facts.fs0_write_ea = cfg.insns[index + 1].insn.ea;
    out->last_index = index + 1;
    return true;
}

struct LastSource {
    ReturnSourceKind kind = ReturnSourceKind::Incoming;
    guest_ea ea = 0;
};

struct State {
    std::array<u8, 8> defined{};
    std::array<u8, 8> explicit_written{};
    std::array<LastSource, 8> last_source{};
    std::vector<SaveEntry> save_stack;
    std::map<std::int32_t, u8> arg_written;
    bool restore_seen = false;
    bool pop_ebp_seen = false;
};

bool same_state(const State& a, const State& b) {
    if (a.defined != b.defined ||
        a.explicit_written != b.explicit_written ||
        a.save_stack != b.save_stack || a.arg_written != b.arg_written ||
        a.restore_seen != b.restore_seen ||
        a.pop_ebp_seen != b.pop_ebp_seen) {
        return false;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        if (a.last_source[i].kind != b.last_source[i].kind ||
            a.last_source[i].ea != b.last_source[i].ea) {
            return false;
        }
    }
    return true;
}

bool merge_state(const State& a, const State& b, State* merged) {
    if (a.save_stack != b.save_stack ||
        a.restore_seen != b.restore_seen ||
        a.pop_ebp_seen != b.pop_ebp_seen) {
        return false;
    }
    State result;
    for (std::size_t i = 0; i < 8; ++i) {
        result.defined[i] =
            static_cast<u8>(a.defined[i] & b.defined[i]);
        result.explicit_written[i] =
            static_cast<u8>(a.explicit_written[i] | b.explicit_written[i]);
        if (a.last_source[i].kind == b.last_source[i].kind &&
            a.last_source[i].ea == b.last_source[i].ea) {
            result.last_source[i] = a.last_source[i];
        } else {
            result.last_source[i].kind = ReturnSourceKind::Mixed;
            result.last_source[i].ea = 0;
        }
    }
    result.arg_written = a.arg_written;
    for (const auto& [disp, mask] : b.arg_written) {
        result.arg_written[disp] =
            static_cast<u8>(result.arg_written[disp] | mask);
    }
    result.save_stack = a.save_stack;
    result.restore_seen = a.restore_seen;
    result.pop_ebp_seen = a.pop_ebp_seen;
    *merged = std::move(result);
    return true;
}

}  // namespace

bool analyze_eh_frame_facts(std::span<const u8> code, guest_ea function_ea,
                            const EhFrameFactsInputs& inputs, AbiFacts* out,
                            Diagnostic* diagnostic) {
    auto fail_fn = [&](const char* code_name, const char* form,
                       std::string reason) {
        return fail(diagnostic,
                    make_fn_diagnostic(code_name, form, std::move(reason),
                                       function_ea));
    };
    if (out == nullptr) {
        return fail_fn(kDiagCodeFormUnsupported, "eh_facts_output",
                       "analyze_eh_frame_facts requires a non-null output "
                       "pointer");
    }
    if (function_ea == 0) {
        return fail_fn(kDiagCodeFormUnsupported, "function_ea",
                       "analyze_eh_frame_facts requires a non-zero function "
                       "EA; 0 is the reserved null guest_fn32");
    }
    if (inputs.normal_code_windows.empty() &&
        inputs.non_normal_ranges.empty()) {
        return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                       "explicit code windows are required: both "
                       "normal_code_windows and non_normal_ranges are empty");
    }

    // Normalize the caller's non-normal ranges: begin < end, sorted by begin,
    // exact duplicates removed. Overlaps are allowed (their union feeds the
    // complement); roles are preserved.
    std::vector<EhFactsExclusion> exclusions;
    exclusions.reserve(inputs.non_normal_ranges.size());
    for (const EhFactsExclusion& exclusion : inputs.non_normal_ranges) {
        if (exclusion.begin >= exclusion.end) {
            return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                           "non-normal range [" + format_ea(exclusion.begin) +
                               ", " + format_ea(exclusion.end) +
                               ") is empty or reversed");
        }
        exclusions.push_back(exclusion);
    }
    std::sort(exclusions.begin(), exclusions.end(),
              [](const EhFactsExclusion& a, const EhFactsExclusion& b) {
                  if (a.begin != b.begin) {
                      return a.begin < b.begin;
                  }
                  if (a.end != b.end) {
                      return a.end < b.end;
                  }
                  return a.kind < b.kind;
              });
    exclusions.erase(
        std::unique(exclusions.begin(), exclusions.end(),
                    [](const EhFactsExclusion& a,
                       const EhFactsExclusion& b) {
                        return a.begin == b.begin && a.end == b.end &&
                               a.kind == b.kind;
                    }),
        exclusions.end());

    std::vector<abi::CodeRange> normal_windows;
    if (!inputs.normal_code_windows.empty()) {
        normal_windows.assign(inputs.normal_code_windows.begin(),
                              inputs.normal_code_windows.end());
        std::string reason;
        if (!validate_normal_ranges(code, function_ea, normal_windows,
                                    &reason)) {
            return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                           std::move(reason));
        }
        for (const EhFactsExclusion& exclusion : exclusions) {
            for (const abi::CodeRange& range : normal_windows) {
                if (exclusion.begin < range.end &&
                    range.begin < exclusion.end) {
                    return fail_fn(
                        kEhLayoutMismatch, "eh_facts_windows",
                        "non-normal range [" + format_ea(exclusion.begin) +
                            ", " + format_ea(exclusion.end) +
                            ") intersects normal window [" +
                            format_ea(range.begin) + ", " +
                            format_ea(range.end) + ")");
                }
            }
        }
    } else {
        const u64 hull_end =
            static_cast<u64>(function_ea) + static_cast<u64>(code.size());
        // Union of exclusions clipped to the hull.
        std::vector<std::pair<u64, u64>> union_ranges;
        for (const EhFactsExclusion& exclusion : exclusions) {
            u64 begin = exclusion.begin;
            u64 end = exclusion.end;
            if (end <= function_ea || begin >= hull_end) {
                continue;
            }
            begin = std::max<u64>(begin, function_ea);
            end = std::min<u64>(end, hull_end);
            if (begin >= end) {
                continue;
            }
            if (!union_ranges.empty() &&
                begin <= union_ranges.back().second) {
                union_ranges.back().second =
                    std::max(union_ranges.back().second, end);
            } else {
                union_ranges.emplace_back(begin, end);
            }
        }
        for (const auto& [begin, end] : union_ranges) {
            if (begin <= function_ea && function_ea < end) {
                return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                               "non-normal ranges cover the function entry " +
                                   format_ea(function_ea));
            }
        }
        u64 cursor = function_ea;
        for (const auto& [begin, end] : union_ranges) {
            if (cursor < begin) {
                normal_windows.push_back(abi::CodeRange{
                    static_cast<guest_ea>(cursor),
                    static_cast<guest_ea>(begin), 0,
                    abi::RangeRole::NormalBody});
            }
            cursor = std::max(cursor, end);
        }
        if (cursor < hull_end) {
            normal_windows.push_back(abi::CodeRange{
                static_cast<guest_ea>(cursor),
                static_cast<guest_ea>(hull_end), 0,
                abi::RangeRole::NormalBody});
        }
        if (normal_windows.empty()) {
            return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                           "no normal code window remains after subtracting "
                           "the non-normal ranges");
        }
        std::string reason;
        if (!validate_normal_ranges(code, function_ea, normal_windows,
                                    &reason)) {
            return fail_fn(kEhLayoutMismatch, "eh_facts_windows",
                           std::move(reason));
        }
    }

    static constexpr CfgDiagnosticForms kForms{
        "eh_facts_instruction", "eh_facts_branch_target",
        "eh_facts_branch_fallthrough", "eh_facts_terminator",
        "eh_facts_unreachable", "eh_facts_windows"};
    Cfg cfg;
    if (!build_cfg(code, function_ea, normal_windows,
                   &classify_eh_frame_facts_instruction, kForms, &cfg,
                   diagnostic)) {
        return false;
    }

    std::vector<ParsedInsn> parsed;
    parsed.reserve(cfg.insns.size());
    for (const CfgInsn& entry : cfg.insns) {
        ParsedInsn one;
        ParseError error;
        if (!parse_insn(entry.insn, &one, &error)) {
            return fail(diagnostic,
                        make_insn_diagnostic(entry.insn, error.code,
                                             "eh_facts_instruction",
                                             std::move(error.reason),
                                             function_ea));
        }
        parsed.push_back(std::move(one));
    }

    PrologueInfo prologue;
    if (!recognize_prologue(cfg, parsed, function_ea, &prologue,
                            diagnostic)) {
        return false;
    }

    // Simulate the linear prologue once; the CFG dataflow starts from the
    // post-prologue state (the prologue has no branches/calls/rets).
    State initial;
    std::array<bool, 8> prologue_live_in{};
    for (std::size_t index = 0;
         index <= prologue.last_index && index < parsed.size(); ++index) {
        const ParsedInsn& one = parsed[index];
        const guest_ea ea = cfg.insns[index].insn.ea;
        if (one.is_push && index >= 6) {
            const PushRole role = prologue.push_roles[index];
            if (role == PushRole::Save) {
                initial.save_stack.push_back(
                    SaveEntry{true, one.push_reg_index});
            } else if (role == PushRole::Temp) {
                initial.save_stack.push_back(
                    SaveEntry{false, one.push_reg_index});
            }
        }
        for (const RegEffect& effect : one.regs) {
            const u8 gpr = effect.gpr;
            if (gpr >= 8) {
                return fail_fn(kDiagCodeFormUnsupported, "eh_frame_prologue",
                               "register effect names an invalid GPR");
            }
            const u8 mask = reg_mask(effect.width_bits, effect.byte_offset);
            const bool save_push_read =
                one.is_push && index < prologue.push_roles.size() &&
                prologue.push_roles[index] == PushRole::Save &&
                effect.read && gpr == one.push_reg_index;
            if (effect.read && !save_push_read) {
                if (!is_esp_index(gpr) && !is_ebp_index(gpr) &&
                    (initial.defined[gpr] & mask) != mask) {
                    prologue_live_in[gpr] = true;
                }
            }
            if (effect.write) {
                initial.defined[gpr] =
                    static_cast<u8>(initial.defined[gpr] | mask);
                initial.last_source[gpr] =
                    LastSource{ReturnSourceKind::PrologueSetup, ea};
            }
        }
    }

    // ESP capture may appear immediately after the prologue or as an ordinary
    // frame store later; record the first one.
    for (std::size_t index = 0; index < parsed.size(); ++index) {
        if (parsed[index].is_mov_mem_ebp_esp) {
            prologue.facts.esp_capture_ea = cfg.insns[index].insn.ea;
            prologue.facts.esp_capture_ebp_disp = parsed[index].mem.disp;
            break;
        }
    }

    auto process_block =
        [&](const CfgBlock& block, const State& input_state,
            std::array<bool, 8>* live_in,
            std::vector<StackArgRead>* stack_arg_reads,
            std::array<std::vector<guest_ea>, 8>* restore_eas,
            State* out_state, Diagnostic* error) -> bool {
        auto fail_at = [&](std::size_t index, const char* code_name,
                           const char* form, std::string reason) {
            if (error != nullptr) {
                *error = make_insn_diagnostic(cfg.insns[index].insn,
                                              code_name, form,
                                              std::move(reason),
                                              function_ea);
            }
            return false;
        };
        State state = input_state;
        for (std::size_t index : block.insn_indices) {
            if (index <= prologue.last_index) {
                continue;
            }
            const ParsedInsn& one = parsed[index];
            const DecodedInsn& insn = cfg.insns[index].insn;

            if (state.pop_ebp_seen && !one.is_ret) {
                return fail_at(index, kDiagCodeFormUnsupported,
                               "eh_frame_epilogue",
                               "only ret may follow pop ebp");
            }
            if (state.restore_seen && !state.pop_ebp_seen &&
                !(one.is_pop &&
                  one.pop_reg_index == static_cast<u8>(Gpr32::Ebp))) {
                return fail_at(index, kDiagCodeFormUnsupported,
                               "eh_frame_epilogue",
                               "only pop ebp may follow mov esp,ebp");
            }

            if (one.is_ret) {
                if (!state.restore_seen || !state.pop_ebp_seen) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "ret appears outside the mov esp,ebp; pop "
                                   "ebp; ret epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "ret with unrestored prologue save/temp "
                                   "items");
                }
                continue;
            }
            if (one.is_mov_esp_ebp) {
                if (state.restore_seen || state.pop_ebp_seen) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "mov esp,ebp appears twice in the "
                                   "epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "mov esp,ebp appears before all prologue "
                                   "save/temp items are restored");
                }
                state.restore_seen = true;
                continue;
            }
            if (one.is_pop &&
                one.pop_reg_index == static_cast<u8>(Gpr32::Ebp)) {
                if (!state.restore_seen || state.pop_ebp_seen) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "pop ebp appears outside the epilogue");
                }
                if (!state.save_stack.empty()) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "pop ebp appears before all prologue "
                                   "save/temp items are restored");
                }
                state.pop_ebp_seen = true;
                continue;
            }
            if (one.is_pop) {
                if (state.restore_seen || state.pop_ebp_seen) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "value pop appears after the epilogue "
                                   "started");
                }
                const u8 target = one.pop_reg_index;
                if (is_esp_index(target) || is_ebp_index(target)) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "pop target is not a value GPR");
                }
                bool handled = false;
                if (!state.save_stack.empty()) {
                    const SaveEntry top = state.save_stack.back();
                    if (top.is_save && top.reg == target) {
                        state.save_stack.pop_back();
                        state.defined[target] = 0x0F;
                        state.last_source[target] =
                            LastSource{ReturnSourceKind::Incoming, 0};
                        if (restore_eas != nullptr) {
                            (*restore_eas)[target].push_back(insn.ea);
                        }
                        handled = true;
                    } else if (!top.is_save) {
                        // Temp pop: the pop destination is an explicit write.
                        state.save_stack.pop_back();
                        state.defined[target] = 0x0F;
                        state.explicit_written[target] =
                            static_cast<u8>(state.explicit_written[target] |
                                            0x0F);
                        state.last_source[target] =
                            LastSource{ReturnSourceKind::Explicit, insn.ea};
                        handled = true;
                    }
                }
                if (!handled) {
                    // Ordinary value pop; the save stack is unchanged.
                    state.defined[target] = 0x0F;
                    state.explicit_written[target] =
                        static_cast<u8>(state.explicit_written[target] |
                                        0x0F);
                    state.last_source[target] =
                        LastSource{ReturnSourceKind::Explicit, insn.ea};
                }
                continue;
            }
            if (one.is_mov_ebp_esp) {
                return fail_at(index, kDiagCodeFormUnsupported,
                               "eh_frame_prologue",
                               "mov ebp,esp appears outside the prologue");
            }
            if (one.push_ebp) {
                return fail_at(index, kDiagCodeFormUnsupported,
                               "eh_frame_prologue",
                               "push ebp appears outside the prologue");
            }

            // Generic register effects (reads for live-in, explicit body
            // writes). Prologue writes were handled above and are never
            // explicit.
            for (const RegEffect& effect : one.regs) {
                const u8 gpr = effect.gpr;
                if (gpr >= 8) {
                    return fail_at(index, kDiagCodeFormUnsupported,
                                   "eh_frame_epilogue",
                                   "register effect names an invalid GPR");
                }
                const u8 mask =
                    reg_mask(effect.width_bits, effect.byte_offset);
                if (effect.read) {
                    if (!is_esp_index(gpr) && !is_ebp_index(gpr) &&
                        live_in != nullptr &&
                        (state.defined[gpr] & mask) != mask) {
                        (*live_in)[gpr] = true;
                    }
                }
                if (effect.write) {
                    if (is_esp_index(gpr) || is_ebp_index(gpr)) {
                        return fail_at(index, kDiagCodeFormUnsupported,
                                       "eh_frame_epilogue",
                                       "structural register write in the body");
                    }
                    state.defined[gpr] =
                        static_cast<u8>(state.defined[gpr] | mask);
                    state.explicit_written[gpr] =
                        static_cast<u8>(state.explicit_written[gpr] | mask);
                    state.last_source[gpr] =
                        LastSource{ReturnSourceKind::Explicit, insn.ea};
                }
            }

            if (one.is_call) {
                // Opaque call: conservative caller-saved clobber. This is NOT
                // an explicit body write and does not enter exit_writes.
                for (u8 gpr :
                     {static_cast<u8>(Gpr32::Eax),
                      static_cast<u8>(Gpr32::Ecx),
                      static_cast<u8>(Gpr32::Edx)}) {
                    state.defined[gpr] = 0x0F;
                    state.last_source[gpr] =
                        LastSource{ReturnSourceKind::CallResult, insn.ea};
                }
            }

            if (one.mem.present && !one.is_lea &&
                one.mem.cls == MemClass::StackArg) {
                const std::int32_t disp = one.mem.disp;
                const u8 mask = 0x0F;
                if (one.mem.read && stack_arg_reads != nullptr) {
                    bool duplicate = false;
                    for (const StackArgRead& existing : *stack_arg_reads) {
                        if (existing.ebp_relative &&
                            existing.ebp_disp ==
                                static_cast<u32>(disp) &&
                            existing.width_bits == one.mem.width_bits) {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate) {
                        StackArgRead read;
                        read.address = 0;
                        read.width_bits = one.mem.width_bits;
                        read.written_before_read =
                            (state.arg_written[disp] & mask) == mask;
                        read.byval_copy = false;
                        read.object_field = false;
                        read.ebp_relative = true;
                        read.ebp_disp = static_cast<u32>(disp);
                        stack_arg_reads->push_back(read);
                    }
                }
                if (one.mem.write) {
                    state.arg_written[disp] =
                        static_cast<u8>(state.arg_written[disp] | mask);
                }
            }
        }
        *out_state = std::move(state);
        return true;
    };

    std::vector<std::optional<State>> in_states(cfg.blocks.size());
    if (cfg.entry_block >= in_states.size()) {
        return fail_fn(kDiagCodeFormUnsupported, "cfg_entry",
                       "CFG entry block is out of range");
    }
    in_states[cfg.entry_block] = initial;
    std::vector<std::size_t> worklist{cfg.entry_block};
    std::vector<bool> queued(cfg.blocks.size(), false);
    queued[cfg.entry_block] = true;
    std::size_t iterations = 0;
    while (!worklist.empty()) {
        if (++iterations > 100000) {
            return fail_fn(kDiagCodeFormUnsupported, "cfg_dataflow",
                           "EH-frame CFG dataflow did not converge");
        }
        const std::size_t block_index = worklist.back();
        worklist.pop_back();
        queued[block_index] = false;
        Diagnostic error;
        State out_state;
        if (!process_block(cfg.blocks[block_index],
                           *in_states[block_index], nullptr, nullptr,
                           nullptr, &out_state, &error)) {
            return fail(diagnostic, std::move(error));
        }
        for (std::size_t successor :
             cfg.blocks[block_index].successors) {
            if (!in_states[successor].has_value()) {
                in_states[successor] = out_state;
                if (!queued[successor]) {
                    queued[successor] = true;
                    worklist.push_back(successor);
                }
            } else {
                State merged;
                if (!merge_state(*in_states[successor], out_state,
                                 &merged)) {
                    return fail_fn(
                        kDiagCodeFormUnsupported, "cfg_join",
                        "CFG paths join with different frame/save state at " +
                            format_ea(cfg.blocks[successor].begin));
                }
                if (!same_state(merged, *in_states[successor])) {
                    in_states[successor] = std::move(merged);
                    if (!queued[successor]) {
                        queued[successor] = true;
                        worklist.push_back(successor);
                    }
                }
            }
        }
    }

    std::array<bool, 8> live_in = prologue_live_in;
    std::vector<StackArgRead> stack_arg_reads;
    std::array<std::vector<guest_ea>, 8> restore_eas;
    std::array<u8, 8> ret_explicit_union{};
    std::map<guest_ea, State> ret_states;
    for (std::size_t block_index = 0; block_index < cfg.blocks.size();
         ++block_index) {
        if (!in_states[block_index].has_value()) {
            return fail_fn(kDiagCodeFormUnsupported, "cfg_state",
                           "reachable block has no dataflow state at " +
                               format_ea(cfg.blocks[block_index].begin));
        }
        Diagnostic error;
        State out_state;
        if (!process_block(cfg.blocks[block_index],
                           *in_states[block_index], &live_in,
                           &stack_arg_reads, &restore_eas, &out_state,
                           &error)) {
            return fail(diagnostic, std::move(error));
        }
        if (cfg.blocks[block_index].insn_indices.empty()) {
            continue;
        }
        const std::size_t last_index =
            cfg.blocks[block_index].insn_indices.back();
        if (parsed[last_index].is_ret) {
            ret_states[cfg.insns[last_index].insn.ea] = out_state;
            for (std::size_t i = 0; i < 8; ++i) {
                ret_explicit_union[i] = static_cast<u8>(
                    ret_explicit_union[i] | out_state.explicit_written[i]);
            }
        }
    }

    std::vector<NormalReturn> normal_returns = collect_normal_returns(cfg);
    if (normal_returns.empty()) {
        return fail_fn(kDiagCodeFormUnsupported, "normal_returns",
                       "the EH-frame facts scope requires at least one "
                       "normal return");
    }

    AbiFacts result;
    result.scope = AbiFactsScope::EhFrameCfgFacts;
    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;
    result.normal_returns = normal_returns;
    result.stack_arg_reads = stack_arg_reads;
    result.memory_reads.clear();
    result.memory_writes.clear();
    result.arg_address_taken.clear();

    abi::RegSet saved_regs;
    for (const PrologueSaved& saved : prologue.saved) {
        const std::optional<abi::Reg> reg =
            abi_reg_for_value_gpr(saved.reg);
        if (!reg.has_value()) {
            return fail_fn(kDiagCodeFormUnsupported, "eh_frame_prologue",
                           "saved prologue register is not a value GPR");
        }
        SavedRestored restored;
        restored.reg = *reg;
        restored.save_ea = saved.save_ea;
        std::vector<guest_ea>& sites = restore_eas[saved.reg];
        std::sort(sites.begin(), sites.end());
        sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
        if (sites.empty()) {
            return fail(
                diagnostic,
                make_insn_diagnostic(
                    cfg.insns[0].insn, kDiagCodeFormUnsupported,
                    "eh_frame_epilogue",
                    "callee-saved register " +
                        std::string(detail::gpr32_name(saved.reg)) +
                        " is saved in the prologue but never restored on a "
                        "normal return path (save at " +
                        format_ea(saved.save_ea) + ")",
                    function_ea));
        }
        restored.restore_eas = sites;
        result.saved_restored.push_back(std::move(restored));
        saved_regs.add(*reg);
    }

    // Flags / branches / CFG / memory / calls / aliases.
    for (std::size_t index = 0; index < parsed.size(); ++index) {
        const ParsedInsn& one = parsed[index];
        const DecodedInsn& insn = cfg.insns[index].insn;
        result.flags_read |= one.flags.read;
        result.flags_written |= one.flags.written;

        if (one.is_jmp || one.is_jcc) {
            BranchFact branch;
            branch.ea = insn.ea;
            branch.target = insn.branch_target.value_or(0);
            branch.conditional = one.is_jcc;
            branch.condition = one.cond;
            result.branches.push_back(branch);
        }
        if (one.is_call) {
            CallSiteFact call;
            call.ea = insn.ea;
            call.kind = one.call_kind;
            call.caller_saved_writes = abi::RegSet::of(abi::Reg::EAX)
                                           .with(abi::Reg::ECX)
                                           .with(abi::Reg::EDX);
            if (one.call_kind == CallTargetKind::Direct) {
                call.target_ea = one.call_target_ea;
            } else if (one.call_kind == CallTargetKind::Register) {
                call.target_reg = abi_reg_for_any_gpr(one.call_target_reg);
            } else {
                const MemInfo& mem = one.call_mem;
                call.target_has_base = mem.has_base;
                if (mem.has_base) {
                    call.target_base = abi_reg_for_any_gpr(mem.base);
                }
                call.target_has_index = mem.has_index;
                if (mem.has_index) {
                    call.target_index = abi_reg_for_any_gpr(mem.index);
                    call.target_scale = mem.scale;
                }
                call.target_disp = mem.disp;
            }
            result.call_sites.push_back(std::move(call));
        }
        if (one.is_lea && one.mem.has_base &&
            one.mem.base == static_cast<u8>(Gpr32::Ebp)) {
            const bool stack_arg = one.mem.cls == MemClass::StackArg;
            const abi::Reg index_reg =
                one.mem.has_index ? abi_reg_for_any_gpr(one.mem.index)
                                  : abi::Reg::NONE;
            FrameLocalAlias* alias = nullptr;
            for (FrameLocalAlias& existing : result.frame_local_aliases) {
                if (existing.ebp_disp == one.mem.disp &&
                    existing.has_index == one.mem.has_index &&
                    existing.index == index_reg &&
                    existing.scale ==
                        (one.mem.has_index ? one.mem.scale : 1) &&
                    existing.stack_arg == stack_arg) {
                    alias = &existing;
                    break;
                }
            }
            if (alias == nullptr) {
                FrameLocalAlias created;
                created.ebp_disp = one.mem.disp;
                created.has_index = one.mem.has_index;
                created.index = index_reg;
                created.scale = one.mem.has_index ? one.mem.scale : 1;
                created.stack_arg = stack_arg;
                result.frame_local_aliases.push_back(created);
                alias = &result.frame_local_aliases.back();
            }
            if (alias->lea_eas.empty() || alias->lea_eas.back() != insn.ea) {
                alias->lea_eas.push_back(insn.ea);
            }
        }
        if (!one.is_lea && !one.is_fs0 && !one.is_call &&
            one.mem.present &&
            (one.mem.cls == MemClass::General ||
             one.mem.cls == MemClass::Absolute)) {
            const abi::Reg base = one.mem.has_base
                                      ? abi_reg_for_any_gpr(one.mem.base)
                                      : abi::Reg::NONE;
            const abi::Reg index =
                one.mem.has_index ? abi_reg_for_any_gpr(one.mem.index)
                                  : abi::Reg::NONE;
            const u32 disp = static_cast<u32>(one.mem.disp);
            if (one.mem.read) {
                MemoryRead read;
                read.ea = insn.ea;
                read.base = base;
                read.disp = disp;
                read.width_bits = one.mem.width_bits;
                read.has_index = one.mem.has_index;
                read.index = index;
                read.scale = one.mem.has_index ? one.mem.scale : 1;
                result.memory_reads.push_back(read);
            }
            if (one.mem.write) {
                MemoryWrite write;
                write.ea = insn.ea;
                write.base = base;
                write.disp = disp;
                write.width_bits = one.mem.width_bits;
                write.has_index = one.mem.has_index;
                write.index = index;
                write.scale = one.mem.has_index ? one.mem.scale : 1;
                result.memory_writes.push_back(write);
            }
        }
    }
    for (const CfgBlock& block : cfg.blocks) {
        CfgBlockFact block_fact;
        block_fact.begin = block.begin;
        block_fact.end = block.end;
        for (std::size_t successor : block.successors) {
            block_fact.successors.push_back(
                cfg.blocks[successor].begin);
        }
        result.cfg_blocks.push_back(std::move(block_fact));
    }

    // exit_writes: may-write union of explicit non-call body GPR writes at
    // normal returns; saved/restored registers are excluded. Prologue setup
    // and opaque call clobbers are never explicit_written.
    for (std::size_t i = 0; i < 8; ++i) {
        const std::optional<abi::Reg> reg =
            abi_reg_for_value_gpr(static_cast<u8>(i));
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[i]) {
            result.entry_live_in.add(*reg);
        }
        if (ret_explicit_union[i] != 0 && !saved_regs.contains(*reg)) {
            result.exit_writes.add(*reg);
        }
    }

    // return_outputs: each normal return x six non-frame GPRs.
    static constexpr u8 kReturnRegs[6] = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi)};
    for (const NormalReturn& normal_return : normal_returns) {
        const auto found = ret_states.find(normal_return.ea);
        if (found == ret_states.end()) {
            return fail_fn(kDiagCodeFormUnsupported, "normal_returns",
                           "no dataflow state recorded for normal return at " +
                               format_ea(normal_return.ea));
        }
        const State& state = found->second;
        for (u8 gpr : kReturnRegs) {
            const std::optional<abi::Reg> reg = abi_reg_for_value_gpr(gpr);
            if (!reg.has_value()) {
                continue;
            }
            ReturnOutputFact output;
            output.ret_ea = normal_return.ea;
            output.reg = *reg;
            output.source = state.last_source[gpr].kind;
            output.source_ea = state.last_source[gpr].ea;
            output.fully_defined =
                (state.defined[gpr] & 0x0F) == 0x0F;
            result.return_outputs.push_back(output);
        }
    }

    result.eh_region.has_eh_frame_prologue = true;
    result.eh_region.prologue = prologue.facts;
    result.eh_region.normal_code_windows = normal_windows;
    result.eh_region.excluded_ranges = exclusions;

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
