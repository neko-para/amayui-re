// Body C++ emitter — direct per-instruction lowering.
//
// Output shape (contract decisions §11/§15):
//   - guest registers are plain C++ locals named eax/ecx/edx/ebx/esi/edi
//     (ABI register parameters keep the same names); stack args are argN;
//     esp/ebp are never materialised;
//   - no value-renaming (vN), no phi, no liveness/definedness reconstruction;
//   - flags are never stored: a consumer (jcc/setcc/sbb) scans backward through
//     the same function's linear fallthrough order, skipping instructions that
//     do not write the needed flag bits, and takes each bit from its nearest
//     writer; a label/branch target between producer and consumer (including
//     the consumer itself), function entry, a gap, or a jmp/ret non-fallthrough
//     boundary blocks and turns the consumer into a manual spot;
//   - push/pop use ordinary snapshot temporaries pN (registers are mutable);
//     callee-saved save/restore pairs are matched stack-style;
//   - direct calls / tail jumps / import shims are typed;
//   - unsupported points become explicit MANUAL spots; nothing is silently
//     skipped.

#include "codegen/emit/lower.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/emit/tables.h"
#include "codegen/emit_util.h"
#include "codegen/ir.h"
#include "codegen/mmx_semantics.h"
#include "codegen/x87_semantics.h"

namespace age::engine::codegen::emit {

namespace {

const std::string kIndent = "    ";
constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
constexpr std::size_t kCycle = static_cast<std::size_t>(-2);

// Value GPRs: EAX ECX EDX EBX ESI EDI (ESP/EBP are frame registers).
constexpr u8 kValueGprMask = 0xCFu;
constexpr std::array<u8, 6> kValueGprs = {0, 1, 2, 3, 6, 7};
constexpr std::array<u8, 8> kAllValueRegs = {0, 1, 2, 3, 6, 7, 4, 5};
constexpr u8 kEaxBit = 1u << 0;
constexpr u8 kEcxBit = 1u << 1;
constexpr u8 kEdxBit = 1u << 2;

// Known-noreturn CRT / runtime entry points, compared after removing the MSVC
// decoration: leading underscores, an `@<digits>` stdcall suffix and any
// parenthesized parameter list (`terminate(void)`,
// `_CxxThrowException(x,x)`).  Used only by the static x87 height dataflow to
// drop a provably-dead fallthrough edge.
bool is_known_noreturn_symbol(std::string_view symbol) {
    std::string name;
    name.reserve(symbol.size());
    for (const char ch : symbol) {
        if (ch == '(' || ch == ' ' || ch == '\t') break;
        name.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }
    const std::size_t at = name.find('@');
    if (at != std::string::npos && at + 1 < name.size()) {
        bool digits = true;
        for (std::size_t i = at + 1; i < name.size(); ++i) {
            if (!(name[i] >= '0' && name[i] <= '9')) {
                digits = false;
                break;
            }
        }
        if (digits) name.resize(at);
    }
    while (!name.empty() && name.front() == '_') name.erase(name.begin());
    static const std::set<std::string_view> kNames = {
        "cxxthrowexception",
        "exit",
        "c_exit",
        "doexit",
        "abort",
        "terminate",
        "std_terminate",
        "startoneargerrorhandling",
        "starttwoaragerrorhandling",
        "amsg_exit",
        "fast_error_exit",
        "check_overflow_exit",
        "check_range_exit",
        "invoke_watson",
        "report_gsfailure",
        "report_rangecheckfailure",
        "exitprocess",
        "terminateprocess",
        "fatalexit",
        "fatalappexit",
        "fatalappexita",
        "fatalappexitw",
        "crtexitprocess",
    };
    return kNames.count(name) != 0;
}

// Known-noreturn entry points that carry no descriptive CRT symbol in the ABI
// table. 0x004F1557 reports an invalid parameter (0xC0000417) and then calls
// TerminateProcess; its trailing `pop esi; retn` is unreachable.
bool is_known_noreturn_address(guest_ea ea) {
    return ea == 0x004F1557u;
}

// MSVC SEH frame helpers in the pinned AGE.EXE. `__SEH_prolog4` owns the EBP
// frame setup for a `push imm; push imm32; call __SEH_prolog4` entry;
// `__SEH_epilog4` performs the matching restore and is followed by ret[ imm].
constexpr guest_ea kSehProlog4HelperEa = 0x004F1230u;
constexpr guest_ea kSehEpilog4HelperEa = 0x004F1275u;
// MSVC C++ EH frame helpers in the pinned AGE.EXE. __EH_prolog3* entries are
// `push imm (frame size); mov eax, imm32 (handler); call helper` and the
// helper owns the EBP setup below EBP - (S + 0x1C); __EH_epilog3* calls end
// the function with ret[ imm].
constexpr guest_ea kEhProlog3HelperEas[] = {
    0x004EFA56u,
    0x004EFA89u,
    0x004EFABFu,
    0x004EFAF5u,
};
constexpr guest_ea kEhEpilog3HelperEa = 0x004EFB2Eu;
constexpr guest_ea kEhEpilog3GsEa = 0x004EFB42u;
constexpr guest_ea kEhEpilog3CatchGsEa = 0x004EFB51u;
// MSVC C++ EH funclet tail target: `mov eax, <state>; jmp ___CxxFrameHandler3`.
constexpr guest_ea kCxxFrameHandler3Ea = 0x004E7094u;
// Dynamic frame-probe helpers: a call means the function's stack reservation
// is not the static `sub esp`/push depth, so a static frame_buf is unsafe.
constexpr guest_ea kAllocaProbeEa = 0x004E7480u;
constexpr guest_ea kAllocaProbe16Ea = 0x004EEB20u;
constexpr guest_ea kAllocaProbe8Ea = 0x004EEB36u;
// Host-resource safety cap for emitted static frame storage.
constexpr std::uint64_t kMaxFrameBytes = 64u * 1024u;

const char* reg_name(u8 index) {
    static constexpr const char* kNames[8] = {
        "eax", "ecx", "edx", "ebx", nullptr, nullptr, "esi", "edi",
    };
    if (index >= 8) return "";
    const char* name = kNames[index];
    return name == nullptr ? "" : name;
}

bool is_value_gpr(u8 index) {
    return index < 8 && index != 4 && index != 5;
}

bool is_save_reg(u8 index) {
    return index == 3 || index == 5 || index == 6 || index == 7;
}

bool is_push_imm_insn(const DecodedInsn& insn, bool want_imm32) {
    if (insn.op != Op::Push || insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Imm || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    return !want_imm32 || insn.operands[0].imm_width_bits == 32;
}

bool is_mov_eax_imm32(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Eax) ||
        dst.width_bits != 32) {
        return false;
    }
    return src.kind == OperandKind::Imm && src.width_bits == 32 &&
           src.imm_width_bits == 32;
}

bool is_eh_prolog3_helper_ea(guest_ea ea) {
    for (const guest_ea helper : kEhProlog3HelperEas) {
        if (ea == helper) return true;
    }
    return false;
}

bool is_eh_epilog3_helper_ea(guest_ea ea) {
    return ea == kEhEpilog3HelperEa || ea == kEhEpilog3GsEa ||
           ea == kEhEpilog3CatchGsEa;
}

// MSVC __EH_prolog3* entry:
//   push imm (frame size); mov eax, imm32 (handler); call __EH_prolog3*
bool is_eh_prolog3_entry(const std::vector<DecodedInsn>& insns,
                         std::size_t index) {
    if (index + 2 >= insns.size()) return false;
    const DecodedInsn& first = insns[index];
    const DecodedInsn& second = insns[index + 1];
    const DecodedInsn& call = insns[index + 2];
    if (!is_push_imm_insn(first, false) || !is_mov_eax_imm32(second)) {
        return false;
    }
    if (call.op != Op::Call || call.branch != BranchKind::Direct ||
        !call.branch_target.has_value() ||
        !is_eh_prolog3_helper_ea(*call.branch_target)) {
        return false;
    }
    return first.ea + first.length == second.ea &&
           second.ea + second.length == call.ea;
}

// Tail shape: call __EH_epilog3[_GS|_catch_GS] immediately followed by ret.
bool is_eh_epilog3_tail(const std::vector<DecodedInsn>& insns,
                        std::size_t index) {
    if (index + 1 >= insns.size()) return false;
    const DecodedInsn& call = insns[index];
    const DecodedInsn& next = insns[index + 1];
    if (call.op != Op::Call || call.branch != BranchKind::Direct ||
        !call.branch_target.has_value() ||
        !is_eh_epilog3_helper_ea(*call.branch_target)) {
        return false;
    }
    return next.ea == call.ea + call.length && next.op == Op::Ret;
}

// MSVC __SEH_prolog4 entry: push imm; push imm32; call __SEH_prolog4.
bool is_seh_prolog4_entry(const std::vector<DecodedInsn>& insns,
                          std::size_t index) {
    if (index + 2 >= insns.size()) return false;
    const DecodedInsn& first = insns[index];
    const DecodedInsn& second = insns[index + 1];
    const DecodedInsn& call = insns[index + 2];
    if (!is_push_imm_insn(first, false) ||
        !is_push_imm_insn(second, true)) {
        return false;
    }
    if (call.op != Op::Call || call.branch != BranchKind::Direct ||
        !call.branch_target.has_value() ||
        *call.branch_target != kSehProlog4HelperEa) {
        return false;
    }
    return first.ea + first.length == second.ea &&
           second.ea + second.length == call.ea;
}

// Tail shape: call __SEH_epilog4 immediately followed by ret / ret imm.
bool is_seh_epilog4_tail(const std::vector<DecodedInsn>& insns,
                         std::size_t index) {
    if (index + 1 >= insns.size()) return false;
    const DecodedInsn& call = insns[index];
    const DecodedInsn& next = insns[index + 1];
    if (call.op != Op::Call || call.branch != BranchKind::Direct ||
        !call.branch_target.has_value() ||
        *call.branch_target != kSehEpilog4HelperEa) {
        return false;
    }
    return next.ea == call.ea + call.length && next.op == Op::Ret;
}

// `mov esp, [ebp - d]` is the SEH handler's frame restore. Only this exact
// 32-bit ESP write from an unprefixed negative EBP displacement is eligible
// for the unreachable-block local-manual downgrade in frame_check().
bool is_mov_esp_from_ebp_disp(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Esp) ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
        src.mem.address_width_bits != 32 || !src.mem.has_base ||
        src.mem.base.cls != RegClass::Gpr32 ||
        src.mem.base.index != static_cast<u8>(Gpr32::Ebp) ||
        src.mem.has_index || src.mem.disp >= 0) {
        return false;
    }
    return true;
}

u8 gpr_bit(u8 index) {
    return static_cast<u8>(1u << index);
}

u32 width_mask(u8 bits) {
    if (bits == 32) return 0xFFFFFFFFu;
    if (bits == 0 || bits >= 32) return 0u;
    return (1u << bits) - 1u;
}

std::string hex_u32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08xu",
                  static_cast<unsigned>(value));
    return buffer;
}

// Compact literal used for frame_buf sizes/offsets (the array size is a
// plain constant like `0x30`, not the padded `0x00000030u` form).
std::string hex_compact(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::string local_slot_name(std::int32_t start) {
    char buffer[32];
    const u32 magnitude =
        0u - static_cast<u32>(static_cast<std::int32_t>(start));
    std::snprintf(buffer, sizeof(buffer), "local_%02x",
                  static_cast<unsigned>(magnitude));
    return buffer;
}

struct FrameUsage {
    bool uses_frame = false;
    u32 frame_bytes = 0;
};

// Derive the FrameScope size from the body that was actually emitted.  Every
// frame_base() use is emitted either bare (reading EBP) or as
// "rt::frame_base() + 0x........u" (a [ebp-d] local access); the extent is the
// largest unsigned magnitude of those negative offsets, rounded up to 16 and
// at least 16 bytes when only the EBP anchor itself is read.
FrameUsage scan_frame_usage(const std::string& body) {
    FrameUsage usage;
    static const std::string kBase = "rt::frame_base()";
    std::size_t pos = 0;
    while ((pos = body.find(kBase, pos)) != std::string::npos) {
        usage.uses_frame = true;
        const std::size_t after = pos + kBase.size();
        if (after + 14 <= body.size() &&
            body.compare(after, 3, " + ") == 0 &&
            body.compare(after + 3, 2, "0x") == 0 &&
            body[after + 13] == 'u') {
            u32 offset = 0;
            bool ok = true;
            for (std::size_t i = 0; i < 8; ++i) {
                const char c = body[after + 5 + i];
                u32 nibble = 0;
                if (c >= '0' && c <= '9') {
                    nibble = static_cast<u32>(c - '0');
                } else if (c >= 'a' && c <= 'f') {
                    nibble = static_cast<u32>(c - 'a' + 10);
                } else {
                    ok = false;
                    break;
                }
                offset = (offset << 4) | nibble;
            }
            if (ok) {
                const u32 magnitude = static_cast<u32>(0u - offset);
                if (magnitude > usage.frame_bytes) {
                    usage.frame_bytes = magnitude;
                }
            }
        }
        pos = after;
    }
    if (usage.uses_frame) {
        if (usage.frame_bytes < 16u) usage.frame_bytes = 16u;
        usage.frame_bytes = (usage.frame_bytes + 15u) & ~15u;
    }
    return usage;
}

std::string hex_u64(u64 value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%016llxull",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::string hex_ea(guest_ea value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

// Unknown and U32 share the std::uint32_t emission form.
abi::ReturnKind effective_return_kind(abi::ReturnKind kind) {
    return kind == abi::ReturnKind::Unknown ? abi::ReturnKind::U32 : kind;
}

u8 resolution_st0_inputs(const abi::BodyAbiResolution& abi) {
    if (abi.st0_inputs != 0) return abi.st0_inputs;
    return abi.st0 ? static_cast<u8>(1u) : static_cast<u8>(0u);
}

std::string hex8(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string label_for(guest_ea value) {
    return "L_" + hex8(static_cast<u32>(value));
}

std::string mask_expr(const std::string& expr, u8 width) {
    if (width == 32) return expr;
    return "(" + expr + " & " + hex_u32(width_mask(width)) + ")";
}

// Even parity of the low byte (x86 PF).
std::string parity_even(const std::string& r) {
    const std::string p1 = "(" + r + " ^ (" + r + " >> 0x00000004u))";
    const std::string p2 = "(" + p1 + " ^ (" + p1 + " >> 0x00000002u))";
    const std::string p3 = "(" + p2 + " ^ (" + p2 + " >> 0x00000001u))";
    return "((" + p3 + " & 0x00000001u) == 0x00000000u)";
}

bool forbidden_identifier(const std::string& token) {
    std::string lower = token;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    static const std::set<std::string> kBanned = {
        "cf", "zf", "sf", "of", "pf", "af", "eflags", "fenv", "fldcw",
        "fnstcw", "mxcsr", "st1", "st2", "st3", "st4", "st5",
        "st6", "st7", "trampoline", "asm", "__asm", "reinterpret_cast",
        "dlsym", "dlopen", "loadlibrary", "getprocaddress", "ffi", "phi",
    };
    if (kBanned.count(lower) != 0) return true;
    if (lower.rfind("f_", 0) == 0 && lower.size() == 4 &&
        (lower == "f_cf" || lower == "f_zf" || lower == "f_sf" ||
         lower == "f_of" || lower == "f_pf" || lower == "f_af" ||
         lower == "f_df")) {
        return true;
    }
    if (lower.size() == 4 && lower[0] == 'r' && lower[1] == '_' &&
        lower[2] == 'e' && lower[3] >= 'a' && lower[3] <= 'z') {
        return true;
    }
    if (lower.rfind("xmm", 0) == 0 || lower.rfind("ymm", 0) == 0 ||
        lower.rfind("zmm", 0) == 0) {
        return true;
    }
    // vN value names from the retired reconstruction model.
    if (lower.size() >= 2 && lower[0] == 'v') {
        bool digits = true;
        for (std::size_t i = 1; i < lower.size(); ++i) {
            if (!(lower[i] >= '0' && lower[i] <= '9')) {
                digits = false;
                break;
            }
        }
        if (digits) return true;
    }
    return false;
}

// Comments are C++ text too: never let a forbidden identifier token survive.
std::string comment_safe(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::string token;
    const auto flush = [&]() {
        if (token.empty()) return;
        if (forbidden_identifier(token)) {
            out += "op";
        } else {
            out += token;
        }
        token.clear();
    };
    for (const char ch : text) {
        if (std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_') {
            token.push_back(ch);
        } else {
            flush();
            out.push_back(ch);
        }
    }
    flush();
    return out;
}

// C++ string literal for emitted diagnostics (ASCII mnemonic/reason text).
std::string cpp_string_literal(const std::string& text) {
    std::string out = "\"";
    for (const unsigned char ch : text) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch >= 0x20 && ch < 0x7F) {
                    out.push_back(static_cast<char>(ch));
                } else {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\%03o", ch);
                    out += buffer;
                }
        }
    }
    out += "\"";
    return out;
}

bool fully_parenthesized(const std::string& text) {
    if (text.size() < 2 || text.front() != '(' || text.back() != ')') {
        return false;
    }
    int depth = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '(') {
            ++depth;
        } else if (ch == ')') {
            --depth;
            if (depth < 0) return false;
            if (depth == 0 && i + 1 != text.size()) return false;
        }
    }
    return depth == 0;
}

std::string strip_outer_parens(const std::string& text) {
    if (!fully_parenthesized(text)) return text;
    return text.substr(1, text.size() - 2);
}

// Decode a GPR operand into its 32-bit parent plus the sub-register view.
bool gpr_parent(const Reg& reg, u8* parent, u8* width, u8* shift) {
    switch (reg.cls) {
        case RegClass::Gpr32:
            if (reg.index >= 8) return false;
            *parent = reg.index;
            *width = 32;
            *shift = 0;
            return true;
        case RegClass::Gpr16:
            if (reg.index >= 8) return false;
            *parent = reg.index;
            *width = 16;
            *shift = 0;
            return true;
        case RegClass::Gpr8:
            if (reg.index >= 8) return false;
            if (reg.index < 4) {
                *parent = reg.index;
                *shift = 0;
            } else {
                *parent = static_cast<u8>(reg.index - 4);
                *shift = 8;
            }
            *width = 8;
            return true;
        default:
            return false;
    }
}

bool is_reg_class_supported(const Reg& reg) {
    return reg.cls == RegClass::Gpr8 || reg.cls == RegClass::Gpr16 ||
           reg.cls == RegClass::Gpr32;
}

bool is_gpr32_esp(const Operand& operand) {
    return operand.kind == OperandKind::Reg &&
           operand.reg.cls == RegClass::Gpr32 && operand.reg.index == 4;
}

bool is_gpr32_ebp(const Operand& operand) {
    return operand.kind == OperandKind::Reg &&
           operand.reg.cls == RegClass::Gpr32 && operand.reg.index == 5;
}

bool is_push_reg(const DecodedInsn& insn, u8* reg_out) {
    if (insn.op != Op::Push || insn.operand_count != 1) return false;
    const Operand& operand = insn.operands[0];
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32) {
        return false;
    }
    if (reg_out != nullptr) *reg_out = operand.reg.index;
    return true;
}

bool is_sub_add_esp_imm(const DecodedInsn& insn) {
    if ((insn.op != Op::Sub && insn.op != Op::Add) ||
        insn.operand_count != 2) {
        return false;
    }
    return is_gpr32_esp(insn.operands[0]) &&
           insn.operands[1].kind == OperandKind::Imm;
}

// Signed 32-bit delta of a structural `sub/add esp, imm` instruction.
// The normalized imm is unsigned (e.g. `add esp, -0x10` is 0xFFFFFFF0):
// narrow to int32_t first, then widen before negating to avoid overflow.
std::int64_t esp_imm_delta(const DecodedInsn& insn) {
    const std::int32_t imm =
        static_cast<std::int32_t>(static_cast<std::uint32_t>(
            insn.operands[1].imm));
    return insn.op == Op::Sub ? static_cast<std::int64_t>(imm)
                              : -static_cast<std::int64_t>(imm);
}

// F-class save-pair recovery (§3.1): only a plain 32-bit GPR push of a
// callee-saved register (ebx/esi/edi) can be a save token. EBP is the frame
// pointer and stays with the existing prologue/epilogue handling.
bool is_recoverable_save_push(const DecodedInsn& insn, u8* reg_out) {
    if (insn.op != Op::Push || insn.operand_count != 1) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& op = insn.operands[0];
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.width_bits != 32) {
        return false;
    }
    const u8 reg = op.reg.index;
    if (reg != 3 && reg != 6 && reg != 7) return false;
    if (reg_out != nullptr) *reg_out = reg;
    return true;
}

bool is_recoverable_save_pop(const DecodedInsn& insn, u8* reg_out) {
    if (insn.op != Op::Pop || insn.operand_count != 1) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& op = insn.operands[0];
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.width_bits != 32) {
        return false;
    }
    if (reg_out != nullptr) *reg_out = op.reg.index;
    return true;
}

// Caller-cleanup `pop r32`: only a plain 32-bit GPR pop can consume a
// materialized caller-cleanup slot. 16-bit and memory destinations keep the
// fail-closed PopWithoutPush path.
bool is_plain_r32_pop(const DecodedInsn& insn, u8* reg_out) {
    if (insn.op != Op::Pop || insn.operand_count != 1) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& op = insn.operands[0];
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.width_bits != 32) {
        return false;
    }
    if (reg_out != nullptr) *reg_out = op.reg.index;
    return true;
}

// Stack effects the token model does not represent stay fail-closed.
bool is_unmodeled_stack_effect(const DecodedInsn& insn) {
    const std::string& m = insn.mnemonic;
    return m == "pushad" || m == "pushal" || m == "pusha" ||
           m == "popad" || m == "popal" || m == "popa" ||
           m == "pushfd" || m == "pushf" || m == "popfd" || m == "popf" ||
           m == "enter" || m == "iret" || m == "iretd" || m == "iretq" ||
           m == "retf" || m == "retfq";
}

// Bytes added to ESP by a plain add/sub esp, imm32/imm8, as a 4-byte word
// count (positive means ESP moves up). Returns false for a non-multiple-of-4
// adjustment or a non-plain form.
bool esp_adjust_word_delta(const DecodedInsn& insn, std::int64_t* delta) {
    if (!is_sub_add_esp_imm(insn) || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& imm = insn.operands[1];
    if (dst.width_bits != 32 || imm.kind != OperandKind::Imm) return false;
    std::int64_t bytes =
        static_cast<std::int64_t>(static_cast<std::int32_t>(
            static_cast<u32>(imm.imm)));
    if (insn.op == Op::Sub) bytes = -bytes;
    if (bytes % 4 != 0) return false;
    *delta = bytes / 4;
    return true;
}

bool is_mov_ebp_esp(const DecodedInsn& insn) {
    return insn.op == Op::Mov && insn.operand_count == 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 5 &&
           insn.operands[1].kind == OperandKind::Reg &&
           insn.operands[1].reg.cls == RegClass::Gpr32 &&
           insn.operands[1].reg.index == 4;
}

bool is_mov_esp_ebp(const DecodedInsn& insn) {
    return insn.op == Op::Mov && insn.operand_count == 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 4 &&
           insn.operands[1].kind == OperandKind::Reg &&
           insn.operands[1].reg.cls == RegClass::Gpr32 &&
           insn.operands[1].reg.index == 5;
}

bool is_lea_esp_ebp_neg(const DecodedInsn& insn) {
    if (insn.op != Op::Lea || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != 4 || dst.width_bits != 32) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
        src.mem.address_width_bits != 32 || !src.mem.has_base ||
        src.mem.base.cls != RegClass::Gpr32 || src.mem.base.index != 5 ||
        src.mem.has_index || !src.mem.has_disp || src.mem.disp >= 0 ||
        src.mem.segment == SegOverride::Fs ||
        src.mem.segment == SegOverride::Gs) {
        return false;
    }
    return true;
}

bool is_plain_fuzzy_sp_insn(const DecodedInsn& insn) {
    return !insn.lock && insn.rep == 0 &&
           insn.seg_override == SegOverride::None;
}

bool is_mov_ebx_esp(const DecodedInsn& insn) {
    return is_plain_fuzzy_sp_insn(insn) && insn.op == Op::Mov &&
           insn.operand_count == 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 3 &&
           insn.operands[1].kind == OperandKind::Reg &&
           insn.operands[1].reg.cls == RegClass::Gpr32 &&
           insn.operands[1].reg.index == 4;
}

bool is_mov_esp_ebx(const DecodedInsn& insn) {
    return is_plain_fuzzy_sp_insn(insn) && insn.op == Op::Mov &&
           insn.operand_count == 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 4 &&
           insn.operands[1].kind == OperandKind::Reg &&
           insn.operands[1].reg.cls == RegClass::Gpr32 &&
           insn.operands[1].reg.index == 3;
}

bool is_esp_alu_imm_exact(const DecodedInsn& insn, Op op, u32 expected_imm) {
    return is_plain_fuzzy_sp_insn(insn) && insn.op == op &&
           insn.operand_count == 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 4 &&
           insn.operands[1].kind == OperandKind::Imm &&
           static_cast<u32>(insn.operands[1].imm) == expected_imm;
}

bool is_bare_ebx_read_insn(const DecodedInsn& insn) {
    // Check implicit EBX reads (e.g. cmpxchg8b, xlat/xlatb) via the hidden
    // bits of gpr_read_mask (gpr_read_mask & ~visible_gpr_read_mask).
    const u8 hidden_read_mask =
        static_cast<u8>(insn.gpr_read_mask & ~insn.visible_gpr_read_mask);
    if ((hidden_read_mask & gpr_bit(3)) != 0) return true;
    if (insn.mnemonic == "cmpxchg8b" || insn.mnemonic == "xlat" ||
        insn.mnemonic == "xlatb") {
        return true;
    }
    for (u8 k = 0; k < insn.operand_count; ++k) {
        const Operand& op = insn.operands[k];
        if (op.kind != OperandKind::Reg || !op.read) continue;
        if ((op.reg.cls == RegClass::Gpr32 || op.reg.cls == RegClass::Gpr16) &&
            op.reg.index == 3) {
            return true;
        }
        if (op.reg.cls == RegClass::Gpr8 &&
            (op.reg.index == 3 || op.reg.index == 7)) {
            return true;
        }
    }
    return false;
}

bool is_pop_ebx_exact(const DecodedInsn& insn) {
    return is_plain_fuzzy_sp_insn(insn) && insn.op == Op::Pop &&
           insn.operand_count == 1 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[0].reg.index == 3;
}

bool match_fuzzy_sp_prologue(const std::vector<DecodedInsn>& insns,
                             std::size_t entry_index,
                             std::size_t* ebp_setup_idx) {
    if (entry_index >= insns.size()) return false;
    const auto contig = [&](std::size_t a, std::size_t b) {
        return b < insns.size() &&
               static_cast<guest_ea>(insns[a].ea + insns[a].length) ==
                   insns[b].ea;
    };
    std::size_t push_index = entry_index;
    const DecodedInsn& first = insns[entry_index];
    if (first.op == Op::Mov && first.operand_count == 2 &&
        first.operands[0].kind == OperandKind::Reg &&
        first.operands[1].kind == OperandKind::Reg &&
        first.operands[0].reg.cls == RegClass::Gpr32 &&
        first.operands[1].reg.cls == RegClass::Gpr32 &&
        first.operands[0].reg.index == 7 &&
        first.operands[1].reg.index == 7) {
        if (!contig(entry_index, entry_index + 1)) return false;
        push_index = entry_index + 1;
    }
    if (push_index + 8 >= insns.size()) return false;
    u8 reg = 0;
    if (!is_plain_fuzzy_sp_insn(insns[push_index]) ||
        !is_push_reg(insns[push_index], &reg) || reg != 3) {
        return false;
    }
    if (!contig(push_index, push_index + 1) ||
        !is_mov_ebx_esp(insns[push_index + 1])) {
        return false;
    }
    std::size_t align_index = 0;
    const std::size_t pad0 = push_index + 2;
    if (contig(push_index + 1, pad0) &&
        is_esp_alu_imm_exact(insns[pad0], Op::Sub, 8u)) {
        align_index = pad0 + 1;
    } else if (contig(push_index + 1, pad0) && contig(pad0, pad0 + 1) &&
               is_plain_fuzzy_sp_insn(insns[pad0]) &&
               is_push_reg(insns[pad0], &reg) && reg == 1 &&
               is_plain_fuzzy_sp_insn(insns[pad0 + 1]) &&
               is_push_reg(insns[pad0 + 1], &reg) && reg == 1) {
        align_index = pad0 + 2;
    } else {
        return false;
    }
    if (align_index + 5 >= insns.size()) return false;
    if (!contig(align_index - 1, align_index)) return false;
    for (std::size_t j = 0; j < 5; ++j) {
        if (!contig(align_index + j, align_index + j + 1)) return false;
    }
    const DecodedInsn& a0 = insns[align_index];
    const DecodedInsn& a1 = insns[align_index + 1];
    const DecodedInsn& a2 = insns[align_index + 2];
    const DecodedInsn& a3 = insns[align_index + 3];
    const DecodedInsn& a4 = insns[align_index + 4];
    const DecodedInsn& a5 = insns[align_index + 5];
    if (!is_esp_alu_imm_exact(a0, Op::And, 0xFFFFFFF0u)) return false;
    if (!is_esp_alu_imm_exact(a1, Op::Add, 4u)) return false;
    if (!is_plain_fuzzy_sp_insn(a2) || !is_push_reg(a2, &reg) || reg != 5) {
        return false;
    }
    if (!is_plain_fuzzy_sp_insn(a3) || a3.op != Op::Mov ||
        a3.operand_count != 2 ||
        a3.operands[0].kind != OperandKind::Reg ||
        a3.operands[0].reg.cls != RegClass::Gpr32 ||
        a3.operands[0].reg.index != 5 || a3.operands[0].width_bits != 32 ||
        a3.operands[1].kind != OperandKind::Mem ||
        a3.operands[1].width_bits != 32 ||
        !a3.operands[1].mem.has_base ||
        a3.operands[1].mem.base.cls != RegClass::Gpr32 ||
        a3.operands[1].mem.base.index != 3 ||
        a3.operands[1].mem.has_index || a3.operands[1].mem.disp != 4) {
        return false;
    }
    if (!is_plain_fuzzy_sp_insn(a4) || a4.op != Op::Mov ||
        a4.operand_count != 2 ||
        a4.operands[0].kind != OperandKind::Mem ||
        a4.operands[0].width_bits != 32 ||
        !a4.operands[0].mem.has_base ||
        a4.operands[0].mem.base.cls != RegClass::Gpr32 ||
        a4.operands[0].mem.base.index != 4 ||
        a4.operands[0].mem.has_index || a4.operands[0].mem.disp != 4 ||
        a4.operands[1].kind != OperandKind::Reg ||
        a4.operands[1].reg.cls != RegClass::Gpr32 ||
        a4.operands[1].reg.index != 5 || a4.operands[1].width_bits != 32) {
        return false;
    }
    if (!is_plain_fuzzy_sp_insn(a5) || !is_mov_ebp_esp(a5)) return false;
    const std::size_t setup_idx = align_index + 5;
    for (std::size_t j = setup_idx + 1; j < insns.size(); ++j) {
        const DecodedInsn& insn = insns[j];
        if (is_pop_ebx_exact(insn) && j > setup_idx + 1 &&
            j + 1 < insns.size() && is_mov_esp_ebx(insns[j - 1]) &&
            contig(j - 1, j) && contig(j, j + 1) &&
            insns[j + 1].op == Op::Ret) {
            continue;
        }
        if (is_mov_esp_ebx(insn) && j + 2 < insns.size() &&
            is_pop_ebx_exact(insns[j + 1]) &&
            contig(j, j + 1) && contig(j + 1, j + 2) &&
            insns[j + 2].op == Op::Ret) {
            continue;
        }
        if ((insn.gpr_write_mask & gpr_bit(3)) != 0) return false;
        if (is_bare_ebx_read_insn(insn)) return false;
    }
    if (ebp_setup_idx != nullptr) *ebp_setup_idx = setup_idx;
    return true;
}

// F1 (frame_register_read): the EhEbp SEH saved-ESP store
// `mov dword ptr [ebp - 0x10], esp` is structural only when the entry is an
// EhEbp frame and every decoded instruction of the function (all ranges,
// out-of-line chunks included) proves that the [ebp-0x10] slot is write-only:
// no read, no LEA address materialization and no other opening of its byte
// range. The slot has no reader on the normal lowering path (EH stays fully
// fail-closed today). If EH lowering is ever introduced this store must be
// materialized again: the saved ESP is part of the exception state.
constexpr std::int64_t kEhSavedEspSlotDisp = -16;
constexpr std::int64_t kEhSavedEspSlotBytes = 4;

bool is_eh_saved_esp_store(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count != 2) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Mem || src.kind != OperandKind::Reg) {
        return false;
    }
    if (dst.width_bits != 32 || !dst.write || dst.read) return false;
    if (src.width_bits != 32 || src.reg.cls != RegClass::Gpr32 ||
        src.reg.index != 4) {
        return false;
    }
    if (dst.mem.address_width_bits != 32 || !dst.mem.has_base ||
        dst.mem.base.cls != RegClass::Gpr32 ||
        dst.mem.base.index != 5 || dst.mem.has_index ||
        dst.mem.disp != kEhSavedEspSlotDisp) {
        return false;
    }
    return true;
}

// True when the operand is an EBP-relative memory access whose statically
// known byte interval overlaps the [ebp-0x10] saved-ESP slot. An indexed
// EBP access is attributed to its base displacement only (the dynamic index
// is not part of the slot's static identity); the displacement interval must
// still overlap for it to count.
bool operand_overlaps_eh_saved_esp_slot(const Operand& operand) {
    if (operand.kind != OperandKind::Mem) return false;
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != 5) {
        return false;
    }
    if (mem.address_width_bits != 32) return false;
    if (operand.width_bits == 0) return true;
    const std::int64_t width_bytes =
        (static_cast<std::int64_t>(operand.width_bits) + 7) / 8;
    return mem.disp < kEhSavedEspSlotDisp + kEhSavedEspSlotBytes &&
           mem.disp + width_bytes > kEhSavedEspSlotDisp;
}

// PR (prologue push ecx): a leading StandardEbp `push ecx` run of `slots`
// instructions reserves the local byte range [ebp - 4*slots, ebp). An EBP
// relative memory operand is fail-closed evidence for that allocation only
// when its statically known byte interval (operand width) overlaps the range.
// Indexed EBP accesses are attributed to their base displacement; a width-less
// operand (LEA address materialization) is counted at its displacement byte.
bool operand_overlaps_leading_ecx_slots(const Operand& operand,
                                        std::size_t slots) {
    if (operand.kind != OperandKind::Mem) return false;
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != 5) {
        return false;
    }
    if (mem.address_width_bits != 32) return false;
    const std::int64_t low = -4 * static_cast<std::int64_t>(slots);
    const std::int64_t width_bytes =
        operand.width_bits == 0
            ? 1
            : (static_cast<std::int64_t>(operand.width_bits) + 7) / 8;
    return mem.disp < 0 && mem.disp + width_bytes > low;
}

bool is_push_imm(const DecodedInsn& insn, u64* value) {
    if (insn.op != Op::Push || insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Imm) {
        return false;
    }
    if (value != nullptr) *value = insn.operands[0].imm;
    return true;
}

bool is_fs0_read(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count < 2) return false;
    if (insn.seg_override != SegOverride::Fs) return false;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    return dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
           src.kind == OperandKind::Mem && !src.mem.has_base &&
           !src.mem.has_index && src.mem.disp == 0;
}

bool is_fs0_write(const DecodedInsn& insn, u8* reg_out) {
    if (insn.op != Op::Mov || insn.operand_count < 2) return false;
    if (insn.seg_override != SegOverride::Fs) return false;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Mem || src.kind != OperandKind::Reg ||
        dst.mem.has_base || dst.mem.has_index || dst.mem.disp != 0 ||
        src.reg.cls != RegClass::Gpr32) {
        return false;
    }
    if (reg_out != nullptr) *reg_out = src.reg.index;
    return true;
}

// FS/GS segment memory is lowered to runtime helpers (S2c-FS). Other segment
// overrides and segment-register forms stay manual.
bool is_fsgs_segment(SegOverride segment) {
    return segment == SegOverride::Fs || segment == SegOverride::Gs;
}

bool is_lea_esp_esp(const DecodedInsn& insn) {
    if (insn.op != Op::Lea || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != 4 || dst.width_bits != 32) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
        src.mem.address_width_bits != 32 || !src.mem.has_base ||
        src.mem.base.cls != RegClass::Gpr32 || src.mem.base.index != 4 ||
        src.mem.has_index || (src.mem.has_disp && src.mem.disp != 0) ||
        is_fsgs_segment(src.mem.segment)) {
        return false;
    }
    return true;
}

const char* segment_helper_name(SegOverride segment) {
    if (segment == SegOverride::Fs) return "fs";
    if (segment == SegOverride::Gs) return "gs";
    return nullptr;
}

bool is_self_mov_noop_insn(const DecodedInsn& insn) {
    if (insn.op != Op::Mov || insn.operand_count != 2) return false;
    if (insn.lock || insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Reg) {
        return false;
    }
    if (!is_reg_class_supported(dst.reg)) return false;
    return dst.reg.cls == src.reg.cls && dst.reg.index == src.reg.index;
}

bool is_self_lea_noop_insn(const DecodedInsn& insn) {
    if (insn.op != Op::Lea || insn.operand_count < 2) return false;
    if (insn.lock || insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || src.kind != OperandKind::Mem) {
        return false;
    }
    if (dst.reg.cls != RegClass::Gpr32 && dst.reg.cls != RegClass::Gpr16) {
        return false;
    }
    if (src.mem.has_index || !src.mem.has_base) return false;
    if (src.mem.base.cls != RegClass::Gpr32 ||
        src.mem.base.index != dst.reg.index) {
        return false;
    }
    if (src.mem.disp != 0 || src.mem.address_width_bits != 32) return false;
    return true;
}

bool is_disp_below_zero(const DecodedInsn& insn) {
    return insn.op == Op::Lea && insn.operand_count >= 2 &&
           insn.operands[0].kind == OperandKind::Reg &&
           insn.operands[0].reg.cls == RegClass::Gpr32 &&
           insn.operands[1].kind == OperandKind::Mem &&
           insn.operands[1].mem.has_base &&
           insn.operands[1].mem.base.cls == RegClass::Gpr32 &&
           insn.operands[1].mem.base.index == 5 &&
           !insn.operands[1].mem.has_index &&
           insn.operands[1].mem.disp < 0 &&
           insn.operands[1].width_bits == 32;
}

// S2 (pop_without_push): bounded epilogue interlude whitelist. MSVC places
// instructions that are not pop/leave between the restored callee-saved
// registers and `ret` (the GS cookie check, return-value writes, ...). Such
// instructions are lowered normally; they may only be stepped over while
// the backwards epilogue scan searches for the matching saved pops.
//
// The whitelist is deliberately narrow: only a direct return-value write to
// EAX (`xor eax, ...` / `mov eax, ...`) and the GS cookie check triple
// `mov r32,[ebp+neg]; xor r32,ebp; call direct` are recognized. `call` is
// only allowed as the last instruction of that triple. Everything that
// writes ESP/EBP, pushes, adjusts ESP, branches or is not lowered keeps
// breaking the scan (fail-closed).
constexpr std::size_t kMaxEpilogueInterludes = 32;

// Stack-neutral epilogue interlude base: no control flow, no push/pop/call/
// leave/ESP update and no write to ESP or EBP. Everything else is lowered
// normally; only the backwards epilogue scan steps over such instructions
// while looking for the restored callee-saved pops.
bool is_stack_neutral_interlude(const DecodedInsn& insn) {
    if (insn.op == Op::Push || insn.op == Op::Pop || insn.op == Op::Call ||
        insn.op == Op::Jmp || insn.op == Op::Jcc || insn.op == Op::Ret ||
        insn.op == Op::Leave || is_mov_esp_ebp(insn) ||
        is_lea_esp_ebp_neg(insn) || is_sub_add_esp_imm(insn)) {
        return false;
    }
    if (insn.flow != FlowClass::None || insn.op == Op::Unclassified) {
        return false;
    }
    if (insn.lock || insn.rep != 0 || insn.fp_or_vector) return false;
    if ((insn.gpr_write_mask & (gpr_bit(4) | gpr_bit(5))) != 0) return false;
    if (is_unmodeled_stack_effect(insn)) return false;
    return true;
}

// Pure predicate used by the GS-cookie matcher and anywhere a single
// instruction must be proven safe without scanning context: stack-neutral
// interludes must also leave every callee-saved register untouched.
bool is_epilogue_noop(const DecodedInsn& insn) {
    return insn.op == Op::Nop || is_self_mov_noop_insn(insn) ||
           is_self_lea_noop_insn(insn);
}

bool is_epilogue_interlude(const DecodedInsn& insn) {
    if (!is_stack_neutral_interlude(insn)) return false;
    if (is_epilogue_noop(insn)) return true;
    const u8 kCalleeSaveMask = static_cast<u8>(
        gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
    return (insn.gpr_write_mask & kCalleeSaveMask) == 0;
}

// GS cookie check: `mov r32,[ebp+neg]; xor r32,ebp; call direct`.
bool is_gs_cookie_check(const DecodedInsn& first, const DecodedInsn& middle,
                        const DecodedInsn& last) {
    if (first.op != Op::Mov || first.operand_count != 2 ||
        first.lock || first.rep != 0 ||
        first.seg_override != SegOverride::None ||
        first.flow != FlowClass::None) {
        return false;
    }
    const Operand& dst = first.operands[0];
    const Operand& src = first.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index == 4 || dst.reg.index == 5 ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
        src.mem.address_width_bits != 32 || !src.mem.has_base ||
        src.mem.base.cls != RegClass::Gpr32 || src.mem.base.index != 5 ||
        src.mem.has_index || src.mem.disp >= 0) {
        return false;
    }
    const u8 reg = dst.reg.index;
    if (middle.op != Op::Xor || middle.operand_count != 2 ||
        middle.lock || middle.rep != 0 ||
        middle.seg_override != SegOverride::None ||
        middle.flow != FlowClass::None) {
        return false;
    }
    const Operand& mid_dst = middle.operands[0];
    const Operand& mid_src = middle.operands[1];
    if (mid_dst.kind != OperandKind::Reg ||
        mid_dst.reg.cls != RegClass::Gpr32 || mid_dst.reg.index != reg ||
        mid_src.kind != OperandKind::Reg ||
        mid_src.reg.cls != RegClass::Gpr32 || mid_src.reg.index != 5) {
        return false;
    }
    return last.op == Op::Call && last.flow == FlowClass::Call &&
           last.branch == BranchKind::Direct && last.branch_target.has_value();
}

// MSVC /GS prologue: `mov r32, [abs32]; xor r32, ebp; mov [ebp+neg], r32`
// or the pushed-cookie form `...; push r32`. The absolute address is the
// security-cookie global (never hard-coded). The caller records the slot and
// the global for the paired epilogue proof.
struct GsCookiePrologueShape {
    u8 reg = 0;
    bool push_form = false;
    std::int32_t slot = 0;
    guest_ea global_ea = 0;
};

bool is_gpr32_reg(const Operand& operand, u8 index) {
    return operand.kind == OperandKind::Reg &&
           operand.reg.cls == RegClass::Gpr32 && operand.reg.index == index &&
           operand.width_bits == 32;
}

bool match_gs_cookie_prologue_shape(const DecodedInsn& first,
                                    const DecodedInsn& middle,
                                    const DecodedInsn& last,
                                    GsCookiePrologueShape* out) {
    if (first.op != Op::Mov || first.operand_count != 2 || first.lock ||
        first.rep != 0 || first.seg_override != SegOverride::None ||
        first.flow != FlowClass::None) {
        return false;
    }
    const Operand& dst = first.operands[0];
    const Operand& src = first.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index == 4 || dst.reg.index == 5 || dst.width_bits != 32 ||
        !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
        src.mem.address_width_bits != 32 || src.mem.has_base ||
        src.mem.has_index || !src.mem.has_disp ||
        is_fsgs_segment(src.mem.segment)) {
        return false;
    }
    const u8 reg = dst.reg.index;
    if (middle.op != Op::Xor || middle.operand_count != 2 || middle.lock ||
        middle.rep != 0 || middle.seg_override != SegOverride::None ||
        middle.flow != FlowClass::None || !is_gpr32_reg(middle.operands[0], reg) ||
        !is_gpr32_reg(middle.operands[1], 5)) {
        return false;
    }
    GsCookiePrologueShape shape;
    shape.reg = reg;
    shape.global_ea =
        static_cast<guest_ea>(static_cast<u32>(src.mem.disp));
    if (last.op == Op::Mov && last.operand_count == 2 && !last.lock &&
        last.rep == 0 && last.seg_override == SegOverride::None &&
        last.flow == FlowClass::None) {
        const Operand& mdst = last.operands[0];
        const Operand& msrc = last.operands[1];
        if (mdst.kind != OperandKind::Mem || mdst.width_bits != 32 ||
            mdst.mem.address_width_bits != 32 || !mdst.mem.has_base ||
            mdst.mem.base.cls != RegClass::Gpr32 ||
            mdst.mem.base.index != 5 || mdst.mem.has_index ||
            mdst.mem.disp >= 0 || is_fsgs_segment(mdst.mem.segment) ||
            !mdst.write) {
            return false;
        }
        if (msrc.kind != OperandKind::Reg ||
            msrc.reg.cls != RegClass::Gpr32 || msrc.reg.index != reg ||
            msrc.width_bits != 32) {
            return false;
        }
        shape.push_form = false;
        shape.slot = static_cast<std::int32_t>(mdst.mem.disp);
    } else if (last.op == Op::Push && last.operand_count == 1 &&
               !last.lock && last.rep == 0 &&
               last.seg_override == SegOverride::None &&
               last.flow == FlowClass::None &&
               last.operands[0].kind == OperandKind::Reg &&
               last.operands[0].reg.cls == RegClass::Gpr32 &&
               last.operands[0].reg.index == reg &&
               last.operands[0].width_bits == 32) {
        shape.push_form = true;
        shape.slot = 0;  // computed by the prologue stack-depth scan
    } else {
        return false;
    }
    if (out != nullptr) *out = shape;
    return true;
}

// True when the memory operand opens the cookie slot (byte-range overlap).
// It is only used to prove that no non-cookie instruction touches the slot.
bool operand_overlaps_ebp_cookie_slot(const Operand& operand,
                                      std::int32_t slot) {
    if (operand.kind != OperandKind::Mem) return false;
    const MemOperand& mem = operand.mem;
    if (mem.address_width_bits != 32 || !mem.has_base ||
        mem.base.cls != RegClass::Gpr32 || mem.base.index != 5 ||
        mem.has_index) {
        return false;
    }
    const std::int64_t width_bytes =
        operand.width_bits == 0
            ? 1
            : (static_cast<std::int64_t>(operand.width_bits) + 7) / 8;
    return mem.disp < static_cast<std::int64_t>(slot) + 4 &&
           mem.disp + width_bytes > slot;
}

std::vector<std::string> split_reason_tokens(const std::string& reasons) {
    std::vector<std::string> tokens;
    std::size_t start = 0;
    while (start <= reasons.size()) {
        const std::size_t comma = reasons.find(',', start);
        const std::size_t end =
            comma == std::string::npos ? reasons.size() : comma;
        std::size_t first = start;
        std::size_t last = end;
        while (first < last &&
               std::isspace(static_cast<unsigned char>(reasons[first]))) {
            ++first;
        }
        while (last > first &&
               std::isspace(static_cast<unsigned char>(reasons[last - 1]))) {
            --last;
        }
        if (first < last) tokens.push_back(reasons.substr(first, last - first));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return tokens;
}

bool is_allowed_unknown_reason(const std::string& token) {
    // caller_conflict_* only records caller write-evidence mixing; the callee
    // signature itself (including the absence of an ECX/EDX parameter) is
    // still determined. Anything else, including ret_imm_conflict and unknown
    // future tokens, stays fail-closed.
    return token == "caller_conflict_ecx" || token == "caller_conflict_edx";
}

// Atomic instruction recognition. Only the forms with an explicit lowering
// are accepted; every other locked/atomic-looking form stays fail-closed with
// Reason::AtomicOp. All memory forms are 32-bit general-memory accesses (the
// runtime helpers use std::atomic_ref<std::uint32_t> on base() + address).
bool is_atomic_like(const DecodedInsn& insn) {
    if (insn.lock) return true;
    const std::string& m = insn.mnemonic;
    return m.rfind("xchg", 0) == 0 || m.rfind("xadd", 0) == 0 ||
           m.rfind("cmpxchg", 0) == 0;
}

bool is_atomic_reg32(const Operand& op) {
    return op.kind == OperandKind::Reg && op.width_bits == 32 &&
           op.reg.cls == RegClass::Gpr32 && op.reg.index < 8 &&
           is_value_gpr(op.reg.index);
}

bool is_atomic_mem32(const DecodedInsn& insn, const Operand& op) {
    if (op.kind != OperandKind::Mem || op.width_bits != 32) return false;
    if (is_fsgs_segment(insn.seg_override) ||
        is_fsgs_segment(op.mem.segment)) {
        return false;
    }
    return true;
}

bool is_supported_atomic_form(const DecodedInsn& insn) {
    const std::string& m = insn.mnemonic;
    if (m.rfind("xchg", 0) == 0) {
        if (insn.operand_count != 2) return false;
        const Operand& a = insn.operands[0];
        const Operand& b = insn.operands[1];
        if (a.kind == OperandKind::Reg && b.kind == OperandKind::Reg) {
            if (insn.lock) return false;
            return is_atomic_reg32(a) && is_atomic_reg32(b);
        }
        const Operand* mem = nullptr;
        const Operand* reg = nullptr;
        if (a.kind == OperandKind::Mem && b.kind == OperandKind::Reg) {
            mem = &a;
            reg = &b;
        } else if (b.kind == OperandKind::Mem &&
                   a.kind == OperandKind::Reg) {
            mem = &b;
            reg = &a;
        } else {
            return false;
        }
        return is_atomic_reg32(*reg) && is_atomic_mem32(insn, *mem);
    }
    if (m.rfind("xadd", 0) == 0 || m.rfind("cmpxchg", 0) == 0) {
        if (insn.operand_count != 2) return false;
        return is_atomic_mem32(insn, insn.operands[0]) &&
               is_atomic_reg32(insn.operands[1]);
    }
    if (!insn.lock) return false;
    if (insn.op == Op::Inc || insn.op == Op::Dec) {
        if (insn.operand_count != 1) return false;
        return is_atomic_mem32(insn, insn.operands[0]);
    }
    if (insn.op == Op::Add || insn.op == Op::Sub || insn.op == Op::And ||
        insn.op == Op::Or || insn.op == Op::Xor) {
        if (insn.operand_count != 2) return false;
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (!is_atomic_mem32(insn, dst)) return false;
        if (src.kind == OperandKind::Reg) return is_atomic_reg32(src);
        return src.kind == OperandKind::Imm;
    }
    return false;
}

// Manual instructions whose flag effect is known to be "does not write any of
// CF/ZF/SF/OF/PF" can be skipped by the §15 backward scan. Anything not listed
// here is conservatively treated as an unknown flag writer (blocks).
bool is_known_no_flag_mnemonic(const std::string& m) {
    static const std::set<std::string> kSafe = {
        "movsx", "movsxd", "not", "xchg", "bswap", "lahf", "cpuid",
        "rdtsc", "xlat", "pause",
        "cwde", "cbw", "cwd",
        "movsb", "movsw", "movsd", "movsq", "stosb", "stosw", "stosd",
        "stosq", "lodsb", "lodsw", "lodsd", "lodsq",
        // x87 instructions that do not affect EFLAGS. Only the compare-into-
        // EFLAGS forms (fcomi/fucomi/fcomip/fucomip) write EFLAGS and are
        // deliberately absent here.
        "fld", "fst", "fstp", "fild", "fist", "fistp", "fisttp",
        "fbld", "fbstp",
        "fadd", "faddp", "fsub", "fsubp", "fsubr", "fsubrp", "fmul",
        "fmulp", "fdiv", "fdivp", "fdivr", "fdivrp", "fiadd", "fisub",
        "fisubr", "fimul", "fidiv", "fidivr", "fxch", "fabs", "fchs",
        "fsqrt", "fsincos", "fptan", "fpatan", "fprem", "fprem1",
        "frndint", "fscale", "fsin", "fcos", "f2xm1", "fyl2x", "fyl2xp1",
        "ftst", "fxam", "fnclex", "fclex", "finit", "fninit", "fnop",
        "fdecstp", "fincstp", "ffree", "ffreep", "fldz", "fld1", "fldpi",
        "fldl2t", "fldl2e", "fldlg2", "fldln2", "fldcw", "fstcw", "fnstcw",
        "fstsw", "fnstsw", "fwait", "wait", "fcom", "fcomp", "fcompp",
        "ficom", "ficomp", "fucom", "fucomp", "fucompp", "fldenv",
        "fstenv", "fnstenv", "fnsave", "frstor", "fxtract", "fsetpm",
        "feni", "fdisi",
        // Integer MMX instructions never write EFLAGS.  EMMS is also pure
        // (it only clears the x87 tag state).
        "movq", "movd", "pand", "por", "pxor", "pandn", "paddw", "psubw",
        "paddusw", "psubsw", "pmullw", "psllw", "psrlw", "psraw", "psrlq",
        "punpcklbw", "packuswb", "pcmpeqw", "emms",
    };
    if (kSafe.count(m) != 0) return true;
    if (m.rfind("cmov", 0) == 0) return true;   // reads flags, never writes
    if (m.rfind("fcmov", 0) == 0) return true;  // reads flags, never writes
    return false;
}

// A decoded MMX mnemonic is only accepted when the instruction really uses
// MMX state.  SSE encodings share mnemonics (pand/por/.../movq/movd) but carry
// XMM operands and must stay on the fail-closed FpOrVector path.  EMMS is the
// only operandless form.
bool is_mmx_instruction(const DecodedInsn& insn) {
    const MmxDesc* desc = find_mmx_desc(insn.mnemonic);
    if (desc == nullptr) return false;
    if (desc->kind == MmxKind::Emms) return true;
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Reg &&
            operand.reg.cls == RegClass::Mm) {
            return true;
        }
    }
    return false;
}

enum class StringOpKind : u8 {
    None,
    Movs,
    Stos,
    Scas,
    Cmps,
    Unsupported,
};

struct StringOpPlan {
    StringOpKind kind = StringOpKind::None;
    u8 width = 0;
    u8 rep = 0;
};

// Recognize the whole string-instruction mnemonic family. Movs/stos have a
// direct lowering; scas/cmps and cold forms (lods/ins/outs/64-bit) stay
// Reason::StringOp fail-closed.
bool is_pause_hint(const DecodedInsn& insn) {
    return insn.mnemonic == "pause" && insn.operand_count == 0 &&
           !insn.lock && insn.rep == 0 &&
           insn.seg_override == SegOverride::None;
}

bool is_cpuid_insn(const DecodedInsn& insn) {
    return insn.mnemonic == "cpuid" && insn.operand_count == 0 &&
           !insn.lock && insn.rep == 0 &&
           insn.seg_override == SegOverride::None;
}

bool classify_string_op(const DecodedInsn& insn, StringOpPlan* plan) {
    static const std::pair<std::string, StringOpKind> kForms[] = {
        {"movs", StringOpKind::Movs},
        {"stos", StringOpKind::Stos},
        {"scas", StringOpKind::Scas},
        {"cmps", StringOpKind::Cmps},
        {"lods", StringOpKind::Unsupported},
        {"ins", StringOpKind::Unsupported},
        {"outs", StringOpKind::Unsupported},
    };
    const std::string& mnemonic = insn.mnemonic;
    for (const auto& [base, kind] : kForms) {
        if (mnemonic.size() != base.size() + 1) continue;
        if (mnemonic.compare(0, base.size(), base) != 0) continue;
        u8 width = 0;
        switch (mnemonic[base.size()]) {
            case 'b': width = 8; break;
            case 'w': width = 16; break;
            case 'd': width = 32; break;
            case 'q': width = 64; break;
            default: return false;
        }
        plan->kind = kind;
        plan->width = width;
        plan->rep = insn.rep;
        return true;
    }
    return false;
}

bool function_contains_std(const std::vector<DecodedInsn>& insns) {
    for (const DecodedInsn& insn : insns) {
        if (insn.mnemonic == "std") return true;
    }
    return false;
}

// DF=0 direction-safety gate: a function containing `std` keeps every string
// op fail-closed because the lowering uses forward (+width) addressing.
bool string_op_lowerable(const DecodedInsn& insn, const StringOpPlan& plan,
                         bool has_std) {
    if (plan.kind != StringOpKind::Movs && plan.kind != StringOpKind::Stos) {
        return false;
    }
    if (plan.width != 8 && plan.width != 16 && plan.width != 32) return false;
    if (insn.lock || insn.has_other_prefix) return false;
    if (insn.seg_override != SegOverride::None) return false;
    if (insn.address_size_override || insn.address_width_bits != 32) return false;
    if (insn.operand_count != 0) return false;
    if (insn.fp_or_vector) return false;
    if (has_std) return false;
    return plan.rep == 0 || plan.rep == 0xF3;
}

// S2c-r2: finite target lattice. Bottom < concrete Const/AbsSlot < Multi <
// Unknown; per register height <= 3, per-block state height <= 18.
enum class TargetValueKind : u8 {
    Bottom = 0,
    Const,
    AbsSlot,
    Multi,
    Unknown,
};

struct TargetValue {
    TargetValueKind kind = TargetValueKind::Bottom;
    u32 value = 0;
};

struct TargetState {
    bool valid = false;  // false == Bottom (no path / unprocessed)
    std::array<TargetValue, 6> regs{};
};

struct TargetResolutionInfo {
    TargetResolution resolution = TargetResolution::NotAttempted;
    // Note token: import <dll>!<key> | func 0x... | code 0x... | multi |
    // unresolved | not_attempted.
    std::string token = "not_attempted";
    guest_ea resolved_ea = 0;
    guest_ea slot_ea = 0;
    bool has_slot = false;
    std::string detail;
    bool form_resolvable = false;
};

TargetValue target_bottom() { return TargetValue{}; }

TargetValue target_unknown() {
    TargetValue value;
    value.kind = TargetValueKind::Unknown;
    return value;
}

TargetValue target_const(u32 value) {
    TargetValue result;
    result.kind = TargetValueKind::Const;
    result.value = value;
    return result;
}

TargetValue target_abs_slot(u32 slot) {
    TargetValue result;
    result.kind = TargetValueKind::AbsSlot;
    result.value = slot;
    return result;
}

TargetValue target_multi() {
    TargetValue result;
    result.kind = TargetValueKind::Multi;
    return result;
}

bool target_value_equal(const TargetValue& a, const TargetValue& b) {
    return a.kind == b.kind && a.value == b.value;
}

TargetValue join_target_value(const TargetValue& a, const TargetValue& b) {
    if (a.kind == TargetValueKind::Bottom) return b;
    if (b.kind == TargetValueKind::Bottom) return a;
    if (a.kind == TargetValueKind::Unknown ||
        b.kind == TargetValueKind::Unknown) {
        return target_unknown();
    }
    if (a.kind == TargetValueKind::Multi ||
        b.kind == TargetValueKind::Multi) {
        return target_multi();
    }
    if (target_value_equal(a, b)) return a;
    return target_multi();
}

bool target_state_equal(const TargetState& a, const TargetState& b) {
    if (a.valid != b.valid) return false;
    for (std::size_t i = 0; i < a.regs.size(); ++i) {
        if (!target_value_equal(a.regs[i], b.regs[i])) return false;
    }
    return true;
}

TargetState join_target_state(const TargetState& a, const TargetState& b) {
    if (!a.valid) return b;
    if (!b.valid) return a;
    TargetState out;
    out.valid = true;
    for (std::size_t i = 0; i < out.regs.size(); ++i) {
        out.regs[i] = join_target_value(a.regs[i], b.regs[i]);
    }
    return out;
}

int target_reg_slot(u8 reg) {
    switch (reg) {
        case 0: return 0;  // eax
        case 1: return 1;  // ecx
        case 2: return 2;  // edx
        case 3: return 3;  // ebx
        case 6: return 4;  // esi
        case 7: return 5;  // edi
        default: return -1;
    }
}

// Escaping for the target identity token in indirect_calls.tsv notes:
// % ; | and tab/CR/LF are percent-encoded (report decodes the same way).
std::string escape_target_identity(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
            case '%': out += "%25"; break;
            case ';': out += "%3B"; break;
            case '|': out += "%7C"; break;
            case '\t': out += "%09"; break;
            case '\r': out += "%0D"; break;
            case '\n': out += "%0A"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

const char* import_contract_state_name(ImportContractState state) {
    switch (state) {
        case ImportContractState::Usable: return "ok";
        case ImportContractState::VarArgs: return "varargs";
        case ImportContractState::NonStdcall: return "non_stdcall";
        case ImportContractState::NoPrototype: return "no_prototype";
        case ImportContractState::ParseError: return "parse_error";
        case ImportContractState::WideOrAggregate: return "wide_or_aggregate";
        case ImportContractState::TooManyArgs: return "too_many_args";
        case ImportContractState::LabelMismatch: return "label_mismatch";
        case ImportContractState::NotProvided: return "not_provided";
    }
    return "not_provided";
}

struct PendingEntry {
    std::size_t push_index = kNpos;
    guest_ea push_ea = 0;
    u8 length = 0;
    u8 width_bits = 0;  // pushed width (stack width of the push instruction)
    std::string value;  // pN snapshot name
    std::string mnemonic;
    std::string op_class;
    std::string form;
    // Every original push instruction this pending slot derives from. A plain
    // Push entry has exactly one origin; a merged join Phi slot expands the
    // union of its predecessors' origins for diagnostics.
    std::vector<std::size_t> origins;
    // Address relative to the function-entry ESP (bytes) when known. Slot
    // writes through `[esp+disp]` match this exact depth, which keeps an
    // interleaved structural save push from shifting a pending alias.
    bool depth_known = false;
    std::int64_t depth = 0;
    bool save_like = false;
    bool is_addr_slot = false;
};

// Identity of a pending stack slot. Baseline dataflow propagates only when
// every predecessor has the exact same slot identities. The merge pass may
// replace an equal-arity join with Phi slots (one per stack position).
struct PendingRef {
    enum class Kind { Push, Phi, Reserve, Reuse, EspSlot };
    Kind kind = Kind::Push;
    std::size_t push_index = kNpos;  // Kind::Push
    std::size_t block = kNpos;       // Kind::Phi: join block index
    std::size_t slot = kNpos;        // Kind::Phi: stack slot from bottom 0
    std::size_t reserve_index = kNpos;  // Kind::Reserve: sub esp index
    std::size_t esp_alloc_index = kNpos;  // Kind::EspSlot: esp_slot_allocs_ index
    // Kind::Reuse: a write to a caller-cleanup residual slot reactivated the
    // slot as an active pending argument. The value is bound to the written
    // dword (lane 0 = low dword at the write address, lane 1 = high dword).
    std::size_t reuse_index = kNpos;
    u8 reuse_lane = 0;
    u8 width_bits = 0;               // Phi/Reserve are always 32
    std::vector<std::size_t> origins;
    bool depth_known = false;
    std::int64_t depth = 0;
    bool save_like = false;
    bool is_addr_slot = false;
};

bool pending_ref_same_identity(const PendingRef& a, const PendingRef& b) {
    if (a.kind != b.kind) return false;
    if (a.kind == PendingRef::Kind::Push) {
        return a.push_index == b.push_index;
    }
    if (a.kind == PendingRef::Kind::Reserve) {
        return a.reserve_index == b.reserve_index && a.slot == b.slot;
    }
    if (a.kind == PendingRef::Kind::Reuse) {
        return a.reuse_index == b.reuse_index && a.reuse_lane == b.reuse_lane;
    }
    if (a.kind == PendingRef::Kind::EspSlot) {
        return a.esp_alloc_index == b.esp_alloc_index && a.slot == b.slot;
    }
    return a.block == b.block && a.slot == b.slot;
}

bool pending_ref_stack_same_identity(const std::vector<PendingRef>& a,
                                     const std::vector<PendingRef>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!pending_ref_same_identity(a[i], b[i])) return false;
    }
    return true;
}

// Merge-pass fixed point also depends on the provenance of Phi slots: two
// stacks with the same slot identities but different origin sets must keep
// iterating until the origins have propagated too.
bool pending_ref_stack_same_with_origins(const std::vector<PendingRef>& a,
                                         const std::vector<PendingRef>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!pending_ref_same_identity(a[i], b[i])) return false;
        if (a[i].origins != b[i].origins) return false;
    }
    return true;
}

// One caller-cleanup stack slot carried across the CFG. A slot created by a
// live direct CleanupOwner::Caller call inside the current block keeps the
// concrete push_index of its argument snapshot. A slot reached through a
// predecessor is `incoming`: its source may differ at a join (ambiguous), and
// it is therefore only consumable as a proven-dead discard.
struct CleanupSlot {
    std::size_t push_index = kNpos;
    // When created from a merged 32-bit PendingRef::Kind::Phi argument of a
    // direct caller-cleanup call, keep the Phi identity (join block index and
    // stack slot) so a matching same-block pop emits `pj_<block>_<slot>`.
    std::size_t phi_block = kNpos;
    std::size_t phi_slot = kNpos;
    bool ambiguous = false;
    bool incoming = false;
    // A slot left by a call-site-inferred (auto_inferred) indirect call: the
    // callee-cleanup contract is not proven, so only a volatile-register pop
    // (or a stack-pointer cleanup adjustment) may consume it.
    bool tentative = false;
    // True only for a slot created by a live direct CleanupOwner::Caller call
    // in the current block. Such a residual slot may be reactivated by a later
    // same-block [esp+disp] write; cross-block/inferred slots stay fail-closed
    // here.
    bool direct = false;
    // True for a direct caller-cleanup slot that originated from a
    // PendingRef::Kind::EspSlot (sub esp, N allocation) rather than a push/phi.
    bool esp_slot = false;
};

bool cleanup_stack_same(const std::vector<CleanupSlot>& a,
                        const std::vector<CleanupSlot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].push_index != b[i].push_index ||
            a[i].phi_block != b[i].phi_block ||
            a[i].phi_slot != b[i].phi_slot ||
            a[i].ambiguous != b[i].ambiguous ||
            a[i].tentative != b[i].tentative ||
            a[i].direct != b[i].direct ||
            a[i].esp_slot != b[i].esp_slot) {
            return false;
        }
    }
    return true;
}

// How a direct call updates the pending stack model.
enum class DirectPendingEffect {
    ClearAll,  // old behaviour: drop every pending push (manual/gated/import/
               // non-relaxed/exact caller)
    PopSlots,  // pop exactly the top `slots` words (callee-cleanup)
    KeepAll,   // caller-cleanup surplus or zero-slot callee: guest stack
               // unchanged, later add esp / pop removes consumed slots
};

// True only for a plain 32-bit `add esp, imm` with a positive, 4-byte
// aligned delta. Returns the delta in words.
bool plain_add_esp_cleanup_delta(const DecodedInsn& insn,
                                 std::size_t* words) {
    if (insn.op != Op::Add || insn.operand_count != 2) return false;
    if (insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != 4 || dst.width_bits != 32) {
        return false;
    }
    std::int64_t delta = 0;
    if (!esp_adjust_word_delta(insn, &delta)) return false;
    if (delta <= 0) return false;
    if (words != nullptr) *words = static_cast<std::size_t>(delta);
    return true;
}

bool pending_ref_is_32bit_source(const PendingRef& ref) {
    if (ref.kind == PendingRef::Kind::Push) {
        return ref.width_bits == 32;
    }
    if (ref.kind == PendingRef::Kind::Phi) {
        return ref.width_bits == 32 && ref.block != kNpos &&
               ref.slot != kNpos;
    }
    if (ref.kind == PendingRef::Kind::Reserve) {
        return ref.width_bits == 32 && ref.reserve_index != kNpos &&
               ref.slot != kNpos;
    }
    if (ref.kind == PendingRef::Kind::Reuse) {
        return ref.width_bits == 32 && ref.reuse_index != kNpos;
    }
    if (ref.kind == PendingRef::Kind::EspSlot) {
        return ref.width_bits == 32 && ref.esp_alloc_index != kNpos;
    }
    return false;
}

std::string pending_entry_value_expr(const PendingEntry& entry) {
    if (entry.is_addr_slot && !entry.value.empty()) {
        return "rt::rd32(" + entry.value + ")";
    }
    return entry.value;
}

bool pending_entry_is_32bit_source(const PendingEntry& entry) {
    if (entry.width_bits != 32) return false;
    // Phi / reserve entries carry no push index; push entries must name a
    // decoded push.
    return entry.push_index != kNpos || entry.mnemonic == "phi" ||
           entry.mnemonic == "reserve" || entry.mnemonic == "reuse" ||
           entry.is_addr_slot;
}

bool pending_ref_all_32(const std::vector<PendingRef>& pending) {
    for (const PendingRef& ref : pending) {
        if (!pending_ref_is_32bit_source(ref)) return false;
    }
    return true;
}

bool pending_entry_all_32(const std::vector<PendingEntry>& pending) {
    for (const PendingEntry& entry : pending) {
        if (!pending_entry_is_32bit_source(entry)) return false;
    }
    return true;
}

// Pop `words` 32-bit pending slots from the top; fail closed (no change)
// unless every popped slot is a 32-bit push or a merged Phi slot.
bool try_pop_pending_words(std::vector<PendingRef>& pending,
                           std::size_t words) {
    if (words == 0 || words > pending.size()) return false;
    for (std::size_t k = 0; k < words; ++k) {
        if (!pending_ref_is_32bit_source(pending[pending.size() - 1 - k])) {
            return false;
        }
    }
    pending.resize(pending.size() - words);
    return true;
}

bool try_pop_pending_words(std::vector<PendingEntry>& pending,
                           std::size_t words) {
    if (words == 0 || words > pending.size()) return false;
    for (std::size_t k = 0; k < words; ++k) {
        if (!pending_entry_is_32bit_source(
                pending[pending.size() - 1 - k])) {
            return false;
        }
    }
    pending.resize(pending.size() - words);
    return true;
}

// A surplus pending stack (pending_count > declared slots) is allowed only
// when the callee's cleanup contract accounts for exactly the declared stack
// slots: callee-cleanup ret_imm == slots*4 (popping the top slots), or
// caller-cleanup with ret_imm == 0 (all arguments stay for explicit cleanup).
bool typed_surplus_abi_ok(const abi::BodyAbiResolution& abi, u32 slots) {
    if (abi.cleanup == abi::CleanupOwner::Callee) {
        // A zero-slot callee with ret_imm == 0 has a net-zero stack effect:
        // call/ret cancel and no stack bytes are popped, so surplus outer
        // pending arguments are safe. `no_ret` / non-unique ret metadata only
        // describes a tail-jump thunk body and must not reject this shape.
        if (slots == 0 && abi.ret_imm_bytes == 0) return true;
        return !abi.no_ret && abi.ret_imm_unique &&
               abi.ret_imm_bytes % 4u == 0 &&
               static_cast<u32>(abi.ret_imm_bytes / 4u) == slots;
    }
    if (abi.cleanup == abi::CleanupOwner::Caller) {
        return abi.ret_imm_bytes == 0;
    }
    return false;
}

// A stack parameter wider than one dword is admissible only as a confirmed,
// aligned 64-bit argument that occupies two complete dword slots. Callers pass
// it as two adjacent 32-bit pending pushes; all other wide (>64-bit or
// width-unconfirmed) observations stay fail-closed.
bool stack_arg_width_supported(const abi::BodyStackArg& arg) {
    return arg.width_bits <= 32 ||
           (arg.width_bits == 64 && !arg.width_unconfirmed);
}

// S2c indirect-call lowering decision, computed per call instruction after the
// pending flow and before push-snapshot usage is decided.
struct IndirectPlan {
    bool valid = false;  // an indirect call instruction was analyzed
    bool live = false;   // emit rt::resolve_fn<Fn>(target)(args...)
    bool has_override = false;
    bool has_abs_target = false;
    guest_ea abs_target = 0;
    guest_ea target_ea = 0;
    std::string target_expr;
    std::string target_kind;
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    // Effective return kind of the resolved/overridden target (Unknown for
    // call-site inference without a known target ABI).
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectSignatureAmbiguous;
    std::string detail;
    std::string note;
    // S2c-r2 target-resolution audit (not output columns).
    bool target_attempted = false;
    TargetResolution target_resolution = TargetResolution::NotAttempted;
    bool target_abi_usable = false;
    TargetAbiSource abi_source = TargetAbiSource::None;
    guest_ea resolved_ea = 0;
    guest_ea target_slot = 0;
    bool has_target_slot = false;
    // Note token for the target field (import/func/code/multi/...).
    std::string target_identity = "not_attempted";
    // Ordered list of ignored same-block register writes (target ABI usable).
    std::string extra_ignored;
    // Target-analysis audit detail (written after the note prefix).
    std::string target_detail;
};

// P1b -> Task5: generalized indirect tail-jump plan. Covers the exact legacy
// absolute `FF 25 <disp32>` IAT form as well as non-indexed `jmp r32` /
// `jmp [base+disp]` targets. A dynamic target gets its signature from a
// site-level IndirectOverride (9-column TSV); a statically resolvable target
// (import contract / group ABI) keeps its own signature. Anything unproven
// stays Reason::IndirectJump manual (never guesses the caller's registers).
struct IndirectTailJumpPlan {
    bool recognized = false;
    bool live = false;
    bool consumes_pending = false;
    bool uses_entry_stack = false;
    bool has_override = false;
    bool has_abs_slot = false;
    guest_ea slot = 0;       // absolute memory target slot (has_abs_slot)
    guest_ea target_ea = 0;  // resolved static target / absolute slot (audit)
    std::string target_expr;
    std::string target_kind;  // reg | mem | abs
    bool ecx = false;
    bool edx = false;
    bool eax = false;
    bool ebx = false;
    bool esi = false;
    bool edi = false;
    u8 stack_args = 0;
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    TargetResolution target_resolution = TargetResolution::NotAttempted;
    bool target_abi_usable = false;
    TargetAbiSource abi_source = TargetAbiSource::None;
    guest_ea resolved_ea = 0;
    std::string target_identity = "not_attempted";
    std::string target_detail;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectJump;
    std::string detail;
    std::string note;
};

// A validated switch jump-table site. The plan is derived from a SwitchTableFact
// and the decoded indirect-memory jmp instruction; `cases` is the dword-table
// value -> target map consumed by the C++ switch lowering.
struct SwitchJumpPlan {
    bool valid = false;
    guest_ea default_ea = 0;
    u8 index_reg = 0;
    SwitchShape shape = SwitchShape::DirectDword;
    std::vector<SwitchCaseFact> cases;
};

// Shared call-site signature inference for unresolved indirect calls and
// dynamic indirect tail jumps. The candidate values are written to audit
// records even when inference later fails closed.
struct CallSiteCandidate {
    bool ecx = false;
    bool edx = false;
    u8 stack_args = 0;
};

struct CallSiteSignature {
    bool ecx = false;
    bool edx = false;
    u8 stack_args = 0;
    bool ok = false;
    IndirectStatus status = IndirectStatus::ManualUnsupported;
    Reason reason = Reason::IndirectSignatureAmbiguous;
    std::string detail;
};

struct Block {
    std::size_t begin = 0;
    std::size_t end = 0;
    guest_ea start = 0;
    std::vector<std::size_t> succ;
    bool reachable = false;
};

struct MemPlan {
    enum class Kind {
        General,
        StackParam,
        FrameLocal,
        FrameIndexed,
        Segment,
        PendingSlot,
    };
    bool ok = true;
    Reason reason = Reason::FormUnsupported;
    std::string detail;
    Kind kind = Kind::General;
    SegOverride segment = SegOverride::None;
    u32 stack_off = 0;
    u8 arg_width = 32;
    u32 frame_offset = 0;
    u8 index_reg = 0;
    std::int32_t index_disp = 0;
    u32 index_scale = 1;
    u8 byte_offset = 0;
    bool is_lea = false;
    std::size_t pending_slot_index = kNpos;
};

// A clean function's [ebp-d] frame slots are promoted to real C++ locals.
// Overlapping byte ranges are merged into one slot and accessed with the same
// shift/mask merge rules as the argN stack parameters / partial GPR writes.
struct PromotedLocalSlot {
    std::int32_t start = 0;   // negative EBP displacement of the first byte
    std::uint32_t span = 0;   // backing-store width in bytes (1, 2, 4 or 8)
    u8 bits = 0;              // 8, 16, 32 or 64
    std::string name;         // local_<hex magnitude>
};

// Memory operand classification for x87 instructions. Stack arguments are
// C++ parameters (value bits, never a guest address); frame locals and general
// memory operands are passed by address. `arg_width` is the effective C++
// parameter width (32 or 64 bits).
struct X87MemPlan {
    enum class Kind {
        General,
        FrameLocal,
        FrameIndexed,
        StackParam,
        PendingSlot,
    };
    bool ok = true;
    Reason reason = Reason::FpOrVector;
    std::string detail;
    Kind kind = Kind::General;
    u32 frame_offset = 0;
    u8 index_reg = 0;
    std::int32_t index_disp = 0;
    u32 index_scale = 1;
    u32 stack_arg_off = 0;
    u8 arg_width = 32;
    u8 shift_bits = 0;
    bool split64 = false;
    std::size_t pending_slot_index = kNpos;
    std::size_t pending_slot_high_index = kNpos;
};

struct X87Action {
    enum class Kind {
        StLoad,
        MemLoad,
        StStore,
        MemStore,
        StArith,
        MemArith,
        StCompare,
        MemCompare,
        ComparePop2,
        Exchange,
        ControlLoad,
        ControlStore,
        StatusAx,
        StatusMem,
        Simple,
    };
    bool ok = true;
    Reason reason = Reason::FpOrVector;
    std::string detail;
    Kind kind = Kind::Simple;
    const X87Desc* desc = nullptr;
    u8 width = 0;
    u8 st_dst = 0;
    u8 st_src = 0;
    X87MemPlan mem;
};

bool x87_native_supported(const DecodedInsn& insn, const X87Desc& desc,
                          const X87Action& action) {
    switch (action.kind) {
        case X87Action::Kind::StLoad:
        case X87Action::Kind::StStore:
        case X87Action::Kind::StArith:
        case X87Action::Kind::StCompare:
        case X87Action::Kind::MemCompare:
        case X87Action::Kind::ComparePop2:
        case X87Action::Kind::Exchange:
            return true;
        case X87Action::Kind::MemLoad:
        case X87Action::Kind::MemStore:
            if (action.width == 80) return false;
            if (desc.integer) {
                return action.width == 16 || action.width == 32 ||
                       action.width == 64;
            }
            return action.width == 32 || action.width == 64;
        case X87Action::Kind::MemArith:
            if (desc.integer) {
                return action.width == 16 || action.width == 32 ||
                       action.width == 64;
            }
            return action.width == 32 || action.width == 64;
        case X87Action::Kind::ControlLoad:
        case X87Action::Kind::ControlStore:
            return insn.mnemonic == "fldcw" || insn.mnemonic == "fnstcw" ||
                   insn.mnemonic == "fstcw";
        case X87Action::Kind::StatusAx:
        case X87Action::Kind::StatusMem:
            return insn.mnemonic == "fnstsw" || insn.mnemonic == "fstsw";
        case X87Action::Kind::Simple:
            return insn.mnemonic == "fwait" || insn.mnemonic == "wait" ||
                   insn.mnemonic == "fldz" || insn.mnemonic == "fld1" ||
                   insn.mnemonic == "fldpi" ||
                   insn.mnemonic == "fldl2e" ||
                   insn.mnemonic == "fldlg2" ||
                   insn.mnemonic == "fldln2" ||
                   insn.mnemonic == "fchs" || insn.mnemonic == "fabs" ||
                   insn.mnemonic == "fsqrt" || insn.mnemonic == "fsin" ||
                   insn.mnemonic == "fcos" ||
                   insn.mnemonic == "frndint" ||
                   insn.mnemonic == "fscale" ||
                   insn.mnemonic == "fyl2x" ||
                   insn.mnemonic == "fpatan" ||
                   insn.mnemonic == "f2xm1" ||
                   insn.mnemonic == "fnclex" ||
                   insn.mnemonic == "fclex" || insn.mnemonic == "fnop" ||
                   insn.mnemonic == "ftst" || insn.mnemonic == "fxam";
    }
    return false;
}

struct ReadResult {
    bool ok = true;
    Reason reason = Reason::OpUnsupported;
    std::string detail;
    std::string expr;
};

struct InsnState {
    bool structural = false;
    bool structural_noop = false;
    bool clears_pending = false;
    bool prologue = false;
    // A recognized same-block out-argument `sub esp, N`: the reservation
    // appends N/4 pending slots instead of clearing the pending stack.
    std::size_t reserve_slots = 0;
    std::size_t reserve_owner = kNpos;
    std::int64_t reserve_push_bytes = 0;
    bool has_reserve_alias = false;
    u8 reserve_alias_reg = 0;
    std::int64_t reserve_alias_push_bytes = 0;
    bool save_push = false;
    bool save_pop = false;
    u8 save_pop_reg = 0;
    bool manual_pre = false;
    Reason pre_reason = Reason::OpUnsupported;
    std::string pre_detail;
    bool primary_manual = false;
};

enum class FlagKind : u8 {
    None = 0,
    Cmp,
    Test,
    Add,
    Sub,
    And,
    Or,
    Xor,
    Inc,
    Dec,
    Neg,
    Shl,
    Shr,
    Sar,
    Rol,
    Sbb,
    Mul,
    Imul,
    Adc,
    Ror,
    Shld,
    Shrd,
    Rcr,
    Sahf,
    Bt,
};

// What a flag producer can contribute to one or more consumers. Expressions
// reference only immutable temporaries (or registers when the value is not
// needed by any consumer).
struct FlagInfo {
    FlagKind kind = FlagKind::None;
    u8 width = 32;
    std::string lhs;
    std::string rhs;
    std::string result;
    std::string cf_in;
    u32 count = 0;
};

struct FlagBits {
    bool has_cf = false;
    bool has_zf = false;
    bool has_sf = false;
    bool has_of = false;
    bool has_pf = false;
    std::string cf;
    std::string zf;
    std::string sf;
    std::string of;
    std::string pf;
};

bool cond_requires(Cond cond, bool* cf, bool* zf, bool* sf, bool* of,
                   bool* pf) {
    *cf = *zf = *sf = *of = *pf = false;
    switch (cond) {
        case Cond::O:
        case Cond::No:
            *of = true;
            return true;
        case Cond::B:
        case Cond::Ae:
            *cf = true;
            return true;
        case Cond::E:
        case Cond::Ne:
            *zf = true;
            return true;
        case Cond::Be:
        case Cond::A:
            *cf = true;
            *zf = true;
            return true;
        case Cond::S:
        case Cond::Ns:
            *sf = true;
            return true;
        case Cond::P:
        case Cond::Np:
            *pf = true;
            return true;
        case Cond::L:
        case Cond::Ge:
            *sf = true;
            *of = true;
            return true;
        case Cond::Le:
        case Cond::G:
            *zf = true;
            *sf = true;
            *of = true;
            return true;
        case Cond::None:
            return false;
    }
    return false;
}

// Flag-bit bitmask used by the §15 backward scan.
constexpr u8 kFlagCf = 1u << 0;
constexpr u8 kFlagZf = 1u << 1;
constexpr u8 kFlagSf = 1u << 2;
constexpr u8 kFlagOf = 1u << 3;
constexpr u8 kFlagPf = 1u << 4;
constexpr u8 kFlagAll = kFlagCf | kFlagZf | kFlagSf | kFlagOf | kFlagPf;

struct ProducerMeta {
    FlagKind kind = FlagKind::None;
    u8 width = 32;
    u32 count = 0;
    // A variable count (CL) is unknown at compile time: consumers of this
    // producer's flags must fail closed instead of using a static formula.
    bool variable_count = false;
};

// How one instruction affects the tracked flags. `writes` includes bits that
// are written but left undefined (e.g. mul ZF); `defines` is the subset the
// emitter can actually compute.
struct FlagEffect {
    u8 writes = 0;
    u8 defines = 0;
    bool non_fallthrough = false;
};

struct ProducerPlan {
    bool active = false;
    bool need_lhs = false;
    bool need_rhs = false;
    bool need_result = false;
    bool cross = false;
    std::string lhs_temp;
    std::string rhs_temp;
    std::string result_temp;
};

struct ConsumerPlan {
    bool analyzed = false;
    bool ok = false;
    Reason reason = Reason::FlagPrevNoProduce;
    std::string detail;
    u8 required = 0;
    std::size_t src[5] = {kNpos, kNpos, kNpos, kNpos, kNpos};
    // Cross-block / branch-target flag merge: the bit is read from a
    // function-scope bool Phi variable assigned on each predecessor edge.
    std::string phi_expr[5];
    std::vector<std::pair<std::size_t, u8>> merge_sources;
};

struct FlagPhiEdge {
    std::size_t to = kNpos;
    std::string var;
    std::size_t producer = kNpos;
    u8 bit = 0;
};

enum class TargetKind : u8 { Unknown, Import, Typed, Unsupported };

struct TargetInfo {
    TargetKind kind = TargetKind::Unknown;
    guest_ea target_ea = 0;
    guest_ea slot_ea = 0;
    const abi::BodyAbiResolution* abi = nullptr;
    bool label_only = false;
    Reason reason = Reason::UnknownTarget;
    std::string detail;
};

struct CallGate {
    enum class Kind { LiveImport, LiveTyped, Gated };
    Kind kind = Kind::Gated;
    TargetInfo target;
    Reason reason = Reason::CalleeAbiUnsupported;
    std::string detail;
    u32 slots = 0;
    // Structured marker for the reliable typed callee, contiguous 32-bit
    // slots, pending_count < slots branch (never set for sparse callees or
    // for pending_count > slots). Only emit_tail_call may consume this.
    bool missing_stack_only = false;
};

class Lowerer {
public:
    Lowerer(const EmitInput& input, const EmitOptions& options)
        : in_(input), opt_(options) {}

    EmitResult run();

private:
    // ---- setup ----
    EmitResult make_whole(Reason reason, std::string detail,
                          std::size_t decoded);
    std::string header_comment(EmitStatus status) const;
    bool decode_ranges();
    bool build_blocks();
    void compute_reachability();
    void structural_analysis();
    void mark_save_pairs();
    void recover_save_pairs_by_token();
    void mark_dominating_save_pops();
    void pair_shrink_wrapped_callee_saves();
    bool import_contract_stack_effect(const EmitImportContract& contract,
                                      u32* words) const;
    bool body_abi_stack_effect(const abi::BodyAbiResolution& abi,
                               u32* words) const;
    u32 callee_stack_effect(std::size_t call_index, bool* known) const;
    u32 callee_declared_stack_slots(std::size_t call_index,
                                    bool* known) const;
    std::size_t save_search(
        std::size_t block, std::size_t end_index, long depth, u8 target_reg,
        std::set<std::pair<std::size_t, long>>* active,
        std::map<std::pair<std::size_t, long>, std::size_t>* memo,
        long* budget, bool* hit_cycle);
    long call_arg_estimate(std::size_t index) const;
    bool register_written_before(std::size_t push_index, u8 reg) const;
    bool register_written_between(std::size_t push_index, std::size_t pop_index,
                                  u8 reg) const;
    bool frame_check(Reason* reason, std::string* detail);
    void analyze_esp_slot_addrs();
    bool is_unreachable_frame_reset(std::size_t index) const;
    bool check_instruction(std::size_t index);
    bool check_mmx_instruction(std::size_t index);
    void compute_frame_depth();
    void plan_frame_usage();
    void plan_packed_stack_args();
    std::optional<u32> frame_buffer_offset(std::int32_t disp,
                                           u8 width_bits) const;
    bool is_indexed_frame_form(const DecodedInsn& insn, const MemOperand& mem,
                               u8 width_bits, bool width64_allowed) const;
    std::string frame_indexed_offset_expr(u8 index_reg, std::int32_t disp,
                                          u32 scale, u8 width_bits) const;
    bool classify_stack_arg_lea(const MemOperand& mem, u32* stack_off,
                                u8* byte_offset) const;
    const PromotedLocalSlot* find_promoted_local(std::int32_t disp, u8 width,
                                                 u32* shift_bits) const;
    std::string promoted_local_read(const PromotedLocalSlot& slot,
                                    u32 shift_bits, u8 width) const;
    std::string promoted_local_write(const PromotedLocalSlot& slot,
                                     u32 shift_bits, u8 width,
                                     const std::string& value) const;
    TargetInfo resolve_target(guest_ea target) const;
    void analyze_esp_depth();
    void analyze_gpr_definitions();
    void analyze_call_target_definitions();
    bool classify_esp_stack_arg(const DecodedInsn& insn, const MemOperand& mem,
                                u8 access_bits, u32* stack_off,
                                u8* byte_offset) const;
    bool classify_esp_x87_stack_arg(const DecodedInsn& insn,
                                    const MemOperand& mem, u8 access_bits,
                                    u32* arg_off, u8* arg_width,
                                    u8* shift_bits) const;
    MemPlan plan_memory(const DecodedInsn& insn, const Operand& operand,
                        bool is_lea) const;
    bool find_x87_stack_arg(u32 relative, u8 access_bits, u32* arg_off,
                            u8* arg_width, u8* shift_bits,
                            bool* split64 = nullptr) const;
    X87MemPlan plan_x87_memory(const DecodedInsn& insn,
                               const Operand& operand) const;
    X87Action classify_x87(const DecodedInsn& insn,
                           const X87Desc& desc) const;
    void analyze_x87_heights();
    bool is_noreturn_direct_call(std::size_t index) const;
    bool is_noreturn_block_end(std::size_t block) const;
    bool x87_step_valid(const DecodedInsn& insn, const X87Desc& desc,
                        int depth) const;
    std::string x87_stack_read(const X87MemPlan& plan, u8 width) const;
    std::string x87_stack_write(const X87MemPlan& plan, u8 width,
                                const std::string& value) const;
    std::string x87_memory_address(const X87MemPlan& plan,
                                   const MemOperand& mem) const;
    bool lower_x87(std::size_t index, const X87Action& action,
                   std::string& code, Reason* fail_reason,
                   std::string* fail_detail);
    std::string read_mmx64(const DecodedInsn& insn,
                           const Operand& operand) const;
    bool write_mmx64(const Operand& dst, const std::string& value_expr,
                     const DecodedInsn& insn, std::string& code,
                     Reason* fail_reason, std::string* fail_detail) const;
    bool lower_mmx(std::size_t index, const DecodedInsn& insn, MmxKind kind,
                   std::string& code, Reason* fail_reason,
                   std::string* fail_detail);
    bool find_stack_param(u32 offset, u32* width_bits) const;
    bool find_declared_stack_param(u32 offset, u32* width_bits) const;
    bool find_stack_param_covering(u32 relative, u32* arg_off, u32* width_bits,
                                   bool* width_unconfirmed,
                                   u8* byte_offset) const;
    bool find_declared_stack_param_covering(u32 relative, u32* arg_off,
                                            u32* width_bits,
                                            bool* width_unconfirmed,
                                            u8* byte_offset) const;
    bool frame_recognized() const;
    bool fuzzy_sp_aligned() const;
    bool is_abi_param_reg(u8 reg) const;
    bool entry_in_range(guest_ea ea) const;
    std::size_t next_contiguous(std::size_t index) const;
    std::size_t block_of_insn(std::size_t index) const;
    bool is_cxx_frame_handler3_funclet_tail(std::size_t index) const;
    bool is_seh_handler_stub_establisher_frame_load(std::size_t index) const;
    std::size_t fallthrough_block(std::size_t block_index) const;
    std::size_t block_for_start(guest_ea ea) const;
    void mark_primary(guest_ea ea);
    void add_spot(guest_ea ea, u8 length, const std::string& mnemonic,
                  Reason reason, const std::string& detail,
                  const std::string& op_class, const std::string& form,
                  const std::string& action);

    // ---- values / memory ----
    std::string new_temp();
    ReadResult read_reg(const Reg& reg) const;
    ReadResult read_operand(const Operand& operand, const DecodedInsn& insn,
                            bool is_lea) const;
    std::string read_address(const MemOperand& mem) const;
    bool assign_gpr(const Reg& reg, const std::string& value_expr,
                    std::string& code, Reason* fail_reason,
                    std::string* fail_detail);
    bool write_memory(const Operand& dst, const std::string& value_expr,
                      const DecodedInsn& insn, std::string& code,
                      Reason* fail_reason, std::string* fail_detail);

    // ---- flags (§15) ----
    FlagBits bits_for(const FlagInfo& info) const;
    ProducerMeta meta_for_insn(const DecodedInsn& insn) const;
    FlagEffect flag_effect_for(std::size_t index, bool carry_lowered) const;
    void analyze_flags();
    bool scan_flag_sources(std::size_t consumer_index, u8 required,
                           ConsumerPlan* plan) const;
    static bool bit_components(FlagKind kind, u8 width, u32 count, u8 bits,
                               bool* need_lhs, bool* need_rhs,
                               bool* need_result);
    static bool cond_required_bits(Cond cond, u8* bits);
    std::string bit_expr_from_info(const FlagInfo& info, u8 bit) const;
    FlagInfo producer_info_for_plan(std::size_t index) const;
    bool resolve_flag_merge(std::size_t consumer_index, u8 required,
                            ConsumerPlan* plan);
    void emit_flag_phi_edge(std::size_t from, std::size_t to,
                            std::string& code,
                            const std::string& indent) const;
    bool condition_from_plan(std::size_t index, std::string* condition) const;
    bool cf_from_plan(std::size_t index, std::string* cf_expr) const;
    bool call_gate_reliable(const abi::BodyAbiResolution& abi) const;
    std::string blocking_unknown_reasons(
        const abi::BodyAbiResolution& abi) const;
    std::vector<u32> callee_stack_offsets(
        const abi::BodyAbiResolution& abi) const;
    u32 callee_stack_slots(const abi::BodyAbiResolution& abi) const;
    abi::ReturnKind caller_return_kind() const;
    void emit_return_value(std::string& code, bool placeholder = false) const;
    abi::ReturnKind group_abi_return_kind(guest_ea target_ea) const;
    abi::ReturnKind resolved_target_return_kind(
        const TargetResolutionInfo& info) const;
    abi::ReturnKind call_return_kind(std::size_t index) const;
    bool group_abi_st0(guest_ea target_ea) const;
    u8 call_st0_input(std::size_t index) const;

    // ---- calls / pending ----
    void compute_push_usage();
    bool register_dead_after(std::size_t index, u8 reg) const;
    bool direct_caller_cleanup_call(
        std::size_t index, const std::vector<PendingRef>& pending) const;
    // True for a live, target-resolved indirect call whose callee ABI is
    // caller-cleanup cdecl (ret_imm == 0). The consumed argument pushes stay
    // on the guest stack and are tracked as CleanupSlots like a direct call.
    bool indirect_caller_cleanup_call(std::size_t index,
                                      const IndirectPlan& plan) const;
    void compute_pending_flow();
    void compute_pending_lost_taint(const std::vector<bool>& conflict,
                                    std::vector<bool>& lost) const;
    bool pending_merge_eligible(std::size_t block,
                                const std::vector<std::size_t>& preds,
                                const std::vector<bool>& lost) const;
    std::vector<PendingRef> simulate_pending(
        std::size_t block, const std::vector<PendingRef>& in,
        std::vector<PendingRef>* retired_out = nullptr) const;
    std::vector<PendingRef> simulate_pending_range(
        std::size_t block, const std::vector<PendingRef>& in,
        std::size_t end_index,
        std::vector<PendingRef>* retired_out = nullptr) const;
    // S2c: does a join-truncated pending stack remain unreliable after this
    // block? Mirrors simulate_pending's clear/retain conditions.
    bool simulate_pending_lost(std::size_t block, bool lost) const;
    // S2c indirect calls.
    const IndirectOverride* find_indirect_override(guest_ea call_ea) const;
    bool visible_reg_written_before(std::size_t index, u8 reg) const;
    bool visible_reg_written_in_block(std::size_t index, u8 reg) const;
    // R2: same-block register definition: explicit visible writes plus the
    // ABI return-register writes of earlier non-structural calls in the block
    // (U32/Unknown -> eax, U64 -> eax+edx, Double -> no GPR, Void -> none).
    bool register_defined_in_block(std::size_t index, u8 reg) const;
    bool push_is_save_like(std::size_t push_index) const;
    bool indirect_target_ok(const DecodedInsn& insn, std::string* expr,
                            std::string* target_kind, std::string* detail,
                            bool* has_abs, guest_ea* abs_ea) const;
    // S2c-r2 target resolution (finite lattice worklist + slot/constant
    // resolution + target ABI lookup/consistency).
    void analyze_indirect_targets();
    TargetState apply_target_transfer(TargetState state, std::size_t index) const;
    void target_analysis_written_slots();
    bool target_abs_slot_written(guest_ea slot) const;
    TargetResolutionInfo resolve_indirect_target_value(
        std::size_t index, const TargetState& state) const;
    TargetResolutionInfo resolve_indirect_target_slot(
        guest_ea slot, bool from_abs_operand, guest_ea abs_operand) const;
    TargetResolutionInfo resolve_indirect_target_constant(
        u32 value, guest_ea source_slot, bool has_source_slot) const;
    const EmitImportContract* find_import_contract(guest_ea slot) const;
    const EmitAbsSlot* find_abs_slot(guest_ea slot) const;
    bool target_in_code_range(guest_ea ea) const;
    bool target_group_abi_usable(guest_ea target_ea, u32* slots,
                                 bool* required, std::string* detail) const;
    bool target_import_abi_usable(const EmitImportContract& contract,
                                  u32* slots, std::string* detail) const;
    bool target_register_available(std::size_t call_index, u8 reg,
                                   u8 target_reg, bool target_is_reg) const;
    bool target_register_extra(std::size_t call_index, u8 reg,
                               u8 target_reg, bool target_is_reg) const;
    std::string target_extra_ignored(std::size_t call_index, u8 required_mask,
                                     u8 target_reg, bool target_is_reg) const;
    std::string format_target_note(const IndirectPlan& plan,
                                   const std::string& old_detail) const;
    void analyze_indirect_calls();
    bool indirect_tail_jump_shape(const DecodedInsn& insn, std::string* expr,
                                  std::string* target_kind, bool* has_abs,
                                  guest_ea* abs_ea,
                                  std::string* detail) const;
    bool entry_iat_stack_args_ok(u32 slots, std::string* detail) const;
    u8 push_width_at(std::size_t push_index) const;
    void analyze_switch_jumps();
    void analyze_indirect_tail_jumps();
    CallSiteCandidate call_site_candidates(
        std::size_t index, std::size_t block,
        const std::vector<PendingRef>& pending) const;
    CallSiteSignature infer_call_site_signature(
        std::size_t index, std::size_t block,
        const std::vector<PendingRef>& pending, bool pending_lost,
        bool tail_jump, bool has_abs_target, guest_ea abs_target) const;
    void infer_indirect_call(std::size_t index, std::size_t block,
                             const std::vector<PendingRef>& pending,
                             bool pending_lost,
                             std::size_t reliable_suffix_len,
                             IndirectPlan* plan);
    void emit_indirect_call(std::size_t index, std::string& code);
    PendingEntry pending_from_index(std::size_t push_index) const;
    PendingEntry pending_from_ref(const PendingRef& ref) const;
    PendingRef pending_ref_from_push(std::size_t push_index) const;
    PendingRef pending_ref_from_reserve(std::size_t reserve_index,
                                        std::size_t slot) const;
    PendingRef pending_ref_from_reuse(std::size_t write_index,
                                      std::size_t lane) const;
    void append_reserve_refs(std::vector<PendingRef>& pending,
                             std::size_t reserve_index) const;
    void append_esp_slot_refs(std::vector<PendingRef>& pending,
                              std::size_t alloc_index) const;
    void materialize_esp_slots(std::size_t alloc_index);
    std::size_t classify_arg_reserve(std::size_t index) const;
    void invalidate_reserve_candidates();
    bool reserve_block_consumed(std::size_t sub_index) const;
    bool esp_pending_alias_info(const DecodedInsn& insn,
                                const Operand& operand,
                                std::int64_t* low_depth, u8* lanes,
                                u8* width_bits) const;
    bool esp_relative_pending_write_shape(const DecodedInsn& insn,
                                          const Operand& operand,
                                          u8* width_bits) const;
    bool esp_pending_relative_slot(const Operand& operand,
                                   std::size_t* low_index, u8* lanes,
                                   u8* width_bits) const;
    bool reserve_pending_slot_info(const DecodedInsn& insn,
                                   const Operand& operand,
                                   std::size_t* owner,
                                   std::int64_t* push_bytes,
                                   std::size_t* low_slot, u8* lanes,
                                   u8* width_bits) const;
    void esp_alias_pending_ref_indices(
        const DecodedInsn& insn, std::size_t index,
        const std::vector<PendingRef>& pending,
        std::vector<std::size_t>* out) const;
    std::string reserve_slot_name(guest_ea reserve_ea,
                                  std::size_t slot) const;
    std::string reuse_slot_name(guest_ea write_ea, std::size_t lane) const;
    void materialize_reserve_slots(std::size_t sub_index, std::string& code);
    std::string pending_phi_name(guest_ea block_start, std::size_t slot) const;
    u8 pending_width(const PendingRef& ref) const;
    bool pending_is_save_like(const PendingRef& ref) const;
    guest_ea pending_origin_ea(const PendingRef& ref) const;
    std::size_t non_save_pending_count(
        const std::vector<PendingRef>& pending) const;
    std::size_t non_save_pending_count(
        const std::vector<PendingEntry>& pending) const;
    void pop_non_save_pending(std::vector<PendingRef>& pending) const;
    void pop_non_save_pending(std::vector<PendingEntry>& pending) const;
    void emit_pending_merge_edge(std::size_t from, std::size_t to,
                                 std::string& code,
                                 const std::string& indent);
    void clear_pending_with_spots(guest_ea at_ea, const std::string& detail,
                                  std::string& code);
    CallGate evaluate_call_gate(std::size_t index, guest_ea target,
                                std::size_t pending_count,
                                bool pending_all_32,
                                std::size_t non_save_count = kNpos) const;
    DirectPendingEffect direct_pending_effect(
        std::size_t index, const CallGate& gate,
        std::size_t pending_count) const;
    std::vector<std::string> live_typed_arguments(
        const abi::BodyAbiResolution& abi,
        std::string* va_setup = nullptr);
    void record_gate_diagnostics(const TargetInfo& target, guest_ea site_ea,
                                 u8 site_length, const std::string& mnemonic,
                                 std::string& code);
    void emit_manual_marker(std::string& code, guest_ea ea,
                            const std::string& mnemonic, Reason reason) const;
    void emit_manual_trap(std::string& code, guest_ea spot_ea,
                          const std::string& mnemonic, Reason reason) const;
    void emit_push_snapshot(std::size_t index, const std::string& value,
                            std::string& code);
    void emit_direct_call(std::size_t index, std::string& code);
    bool try_inline_intra_function_call(std::size_t call_index,
                                         guest_ea target, std::string& code);
    void emit_tail_call(std::size_t index, const TargetInfo& target,
                        std::string& code);
    void handle_manual_call(std::size_t index, Reason reason,
                            const std::string& detail, std::string& code,
                            bool tail = false);
    void handle_manual_instruction(std::size_t index, Reason reason,
                                   const std::string& detail,
                                   std::string& code);
    void handle_control(std::size_t block_index, std::size_t index,
                        std::string& code);
    bool lower_instruction(std::size_t index, std::string& out,
                           Reason* fail_reason, std::string* fail_detail);
    void emit_body(std::string* body);

    const EmitInput& in_;
    EmitOptions opt_;
    EmitResult result_;
    std::string signature_;
    const abi::BodyAbiResolution* abi_ = nullptr;
    bool have_abi_ = false;

    struct Interval {
        guest_ea begin = 0;
        guest_ea end = 0;
    };
    std::vector<Interval> intervals_;
    guest_ea hull_base_ = 0;
    std::vector<DecodedInsn> insns_;
    std::map<guest_ea, std::size_t> index_by_ea_;
    std::size_t entry_index_ = kNpos;

    std::vector<Block> blocks_;
    std::size_t entry_block_ = kNpos;
    std::map<guest_ea, std::size_t> block_by_start_;
    std::vector<InsnState> states_;
    std::vector<std::size_t> insn_block_;
    std::vector<std::vector<std::size_t>> block_preds_;
    // Frameless entry-ESP depth: D(i) = ESP(i) - ESP(entry), bytes.
    // esp_delta_before_[i] is the value before instruction i executes; known
    // only when the CFG program point is proven (only populated for frameless
    // functions; EBP frames never consult it).
    std::vector<std::int64_t> esp_delta_before_;
    struct EspSlotAlloc {
        std::size_t sub_index = kNpos;
        u32 bytes = 0;
        u32 frame_neg_offset = 0;
        bool is_aligned_4 = true;
    };
    std::vector<EspSlotAlloc> esp_slot_allocs_;
    std::unordered_map<std::size_t, std::size_t> esp_slot_by_sub_;
    std::unordered_map<std::size_t, std::size_t> esp_slot_by_mov_;
    std::unordered_map<std::size_t, bool> dyn_esp_read_insns_;
    struct ActiveEspAlloc {
        std::size_t alloc_index = kNpos;
        std::size_t push_after = 0;
        bool operator==(const ActiveEspAlloc&) const = default;
    };
    std::vector<std::vector<ActiveEspAlloc>> esp_alloc_in_;
    std::vector<std::vector<ActiveEspAlloc>> esp_alloc_out_;
    struct CallEspSlotFeed {
        std::size_t alloc_index = kNpos;
        std::size_t push_after_sub = 0;
    };
    std::unordered_map<std::size_t, std::vector<CallEspSlotFeed>> call_esp_slot_feed_;
    std::vector<bool> esp_delta_known_;
    bool esp_depth_active_ = false;
    // Must-defined GPR mask (full 32-bit body definitions on all reachable
    // paths) before each instruction; guards tail register-input forwarding.
    std::vector<u8> gpr_def_before_;
    // Must-defined GPR mask before each instruction for indirect call target
    // inference: includes declared entry parameters and call return-kind
    // definitions, and propagates across predecessor edges (must-def join).
    std::vector<u8> call_target_def_before_;
    std::vector<std::vector<PendingRef>> pending_in_;
    std::vector<std::vector<PendingRef>> pending_out_;
    std::vector<std::vector<PendingRef>> retired_in_;
    std::vector<std::vector<PendingRef>> retired_out_;
    std::vector<bool> pending_join_conflict_;
    // Acyclic equal-arity join slot merge (final state after the merge pass).
    std::vector<bool> pending_merge_join_;
    std::vector<std::size_t> pending_merge_arity_;
    std::vector<bool> pending_cyclic_;
    // S2c: pending is lost at this block's entry (join truncation or an
    // upstream lost block); cleared by stack resets in the same model.
    std::vector<bool> pending_lost_;
    // pending_lost state at each call instruction as seen by the pending
    // analysis (indexed by instruction). The variadic minimum-fixed-arity
    // gate consults this so a truncated join can never fill the missing
    // trailing slots with zeros and silently drop varargs.
    std::vector<bool> pending_lost_at_;
    bool pending_fixed_point_failed_ = false;
    std::map<guest_ea, const IndirectOverride*> overrides_;
    std::vector<IndirectPlan> indirect_plans_;
    std::vector<guest_ea> conflict_slots_;
    // S2c-r2 target resolution state.
    std::vector<TargetResolutionInfo> target_resolutions_;
    std::vector<TargetState> target_states_;  // per-block in-state
    std::vector<Interval> target_written_abs_;  // whole-function abs writes
    bool target_worklist_failed_ = false;
    std::vector<IndirectTailJumpPlan> tail_jump_plans_;
    std::vector<SwitchJumpPlan> switch_plans_;

    std::vector<std::size_t> insn_push_temp_;
    // Local helper entries currently being inline-expanded (recursion guard).
    std::vector<guest_ea> inline_active_;
    std::size_t push_counter_ = 0;
    std::size_t temp_counter_ = 0;
    std::size_t va_args_counter_ = 0;
    bool emit_active_ = false;
    // Function-level frame plan (computed once after frame_check()).
    std::vector<PromotedLocalSlot> promoted_locals_;
    // Static frame layout (EBP-relative, computed once per function).
    // prologue_frame_depth_ is P: the maximum depth below EBP reached by any
    // structural stack instruction across the whole function (prologue,
    // later sub/add esp and structural save-pair pushes). frame_access_extent_
    // is A: the maximum fixed [ebp-d] operand depth. frame_bytes_ is
    // D = round_up_16(max(P, A)); frame_buffer_mode_ is set only for a clean
    // frame_recognized function with at least one fixed [ebp-d] LEA or
    // dynamically indexed [ebp+idx*scale+disp] frame access.
    std::uint64_t prologue_frame_depth_ = 0;
    std::uint64_t frame_access_extent_ = 0;
    std::uint64_t frame_bytes_ = 0;
    std::uint64_t frame_arg_base_ = 0;
    std::uint64_t frame_total_bytes_ = 0;
    struct FuzzyArgBufSlot {
        u32 offset = 0;
        u8 width_bits = 32;
    };
    std::map<u32, FuzzyArgBufSlot> fuzzy_sp_arg_buf_off_;
    struct PackedArgSlot {
        u32 offset = 0;
        u8 width_bits = 32;
    };
    bool packed_args_active_ = false;
    u32 packed_args_base_off_ = 0;
    u32 packed_args_bytes_ = 0;
    std::map<u32, PackedArgSlot> packed_args_slots_;
    std::size_t fuzzy_sp_ebp_setup_idx_ = kNpos;
    bool fuzzy_sp_matched_ = false;
    bool frame_buffer_mode_ = false;
    guest_ea dynamic_frame_probe_ea_ = 0;
    bool uses_dyn_alloca_16_ = false;
    std::vector<PendingEntry> pending_;
    // Per write instruction that reactivates caller-cleanup residual slots:
    // number of 32-bit lanes (1 or 2) reinserted into pending_ at that site.
    std::vector<u8> retired_reuse_lanes_;
    // Per Pop instruction: the push_index of the caller-cleanup stack slot it
    // consumes; kNpos when no live direct caller-cleanup call owns it.
    std::vector<std::size_t> caller_cleanup_push_;
    // Per Pop instruction: when the consumed same-block caller-cleanup slot
    // originated from a 32-bit PendingRef::Kind::Phi argument, record its
    // (join block, stack slot) so emission reads `pj_<block>_<slot>` directly.
    struct CallerCleanupPhi {
        std::size_t block = kNpos;
        std::size_t slot = kNpos;
    };
    std::vector<CallerCleanupPhi> caller_cleanup_phi_;
    // Cross-block caller-cleanup slots are pure stack cleanup: their pop target
    // must be dead, and the value is discarded instead of reading a snapshot
    // that may come from a different predecessor.
    std::vector<bool> caller_cleanup_discard_;
    // For each structural `add esp, imm`: whether the adjustment is fully
    // covered by pending + caller-cleanup slots, and how many pending words
    // it consumes before falling through to the cleanup stack.
    std::vector<bool> esp_cleanup_ok_;
    std::vector<std::size_t> esp_pending_take_;
    std::vector<bool> push_needed_;
    std::vector<bool> push_cross_;
    std::vector<bool> is_branch_target_;
    std::vector<FlagEffect> flag_effects_;
    std::vector<ProducerPlan> producer_plans_;
    std::vector<ConsumerPlan> consumer_plans_;
    std::vector<FlagInfo> producer_infos_;
    // Cross-block / branch-target flag merge state.
    std::vector<std::array<std::size_t, 5>> flag_block_out_;
    std::vector<std::vector<FlagPhiEdge>> flag_phi_edges_;
    std::vector<std::string> flag_phi_decls_;
    bool note_fallthrough_ = false;
    std::size_t current_block_ = kNpos;
    // Static x87 stack height (max depth 8, entry depth 0).
    bool x87_has_lowered_ = false;
    bool x87_uses_sw_ = false;
    int x87_declared_depth_ = 0;
    int cur_x87_depth_ = -1;
    std::vector<int> x87_depth_before_;
    std::vector<int> x87_depth_after_;
    std::vector<int> x87_block_in_;
    std::vector<int> x87_block_out_;
};

std::string Lowerer::header_comment(EmitStatus status) const {
    std::string text;
    text += "// " + hex_ea(in_.entry_ea) + " " +
            (in_.symbol.empty() ? std::string("-") : std::string(in_.symbol)) +
            " kind=" +
            (in_.kind.empty() ? std::string("-") : std::string(in_.kind)) +
            "\n";
    text += "// status=";
    text += emit_status_name(status);
    text += " abi=";
    if (have_abi_) {
        text += abi_->manual ? "manual" : "auto";
    } else {
        text += "none";
    }
    text += " params=";
    const std::string params = render_parameters(have_abi_ ? abi_ : nullptr);
    text += params.empty() ? std::string("none") : params;
    if (have_abi_) {
        text += " cleanup=";
        if (abi_->cleanup == abi::CleanupOwner::Callee) {
            text += "Callee";
        } else if (abi_->cleanup == abi::CleanupOwner::Caller) {
            text += "Caller";
        } else {
            text += "Unknown";
        }
        text += " ret_imm=" + std::to_string(abi_->ret_imm_bytes);
        text += " return_unconfirmed=";
        text += abi_->return_unconfirmed ? "true" : "false";
    }
    text += "\n";
    return text;
}

abi::ReturnKind Lowerer::caller_return_kind() const {
    if (!have_abi_ || abi_ == nullptr) return abi::ReturnKind::Unknown;
    return abi_->return_kind;
}

void Lowerer::emit_return_value(std::string& code, bool placeholder) const {
    const abi::ReturnKind kind = effective_return_kind(caller_return_kind());
    code += kIndent;
    if (placeholder) {
        if (kind == abi::ReturnKind::Void) {
            code += "return;\n";
        } else if (kind == abi::ReturnKind::Double) {
            code += "return 0.0;\n";
        } else {
            code += "return 0x00000000u;\n";
        }
        return;
    }
    switch (kind) {
        case abi::ReturnKind::U64:
            code += "return (static_cast<std::uint64_t>(edx) << 32) | "
                    "static_cast<std::uint32_t>(eax);\n";
            break;
        case abi::ReturnKind::Void:
            code += "return;\n";
            break;
        case abi::ReturnKind::Double:
            if (cur_x87_depth_ >= 1 &&
                cur_x87_depth_ <= x87_declared_depth_ && x87_has_lowered_) {
                code += "return fp" +
                        std::to_string(cur_x87_depth_ - 1) + ";\n";
            } else {
                code += "return 0.0;\n";
            }
            break;
        case abi::ReturnKind::U32:
        case abi::ReturnKind::Unknown:
        default:
            code += "return eax;\n";
            break;
    }
}

abi::ReturnKind Lowerer::group_abi_return_kind(guest_ea target_ea) const {
    if (in_.index == nullptr) return abi::ReturnKind::Unknown;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea || it->label_only ||
        it->abi == nullptr) {
        return abi::ReturnKind::Unknown;
    }
    return it->abi->return_kind;
}

abi::ReturnKind Lowerer::resolved_target_return_kind(
    const TargetResolutionInfo& info) const {
    if (info.resolution == TargetResolution::Import) {
        return abi::ReturnKind::U32;
    }
    if (info.resolution == TargetResolution::GroupFunction) {
        return group_abi_return_kind(info.resolved_ea);
    }
    return abi::ReturnKind::Unknown;
}

abi::ReturnKind Lowerer::call_return_kind(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return abi::ReturnKind::Unknown;
    if (insn.branch == BranchKind::Direct) {
        if (!insn.branch_target) return abi::ReturnKind::Unknown;
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Import) return abi::ReturnKind::U32;
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            return target.abi->return_kind;
        }
        return abi::ReturnKind::Unknown;
    }
    if (index < indirect_plans_.size() && indirect_plans_[index].valid) {
        return indirect_plans_[index].return_kind;
    }
    return abi::ReturnKind::Unknown;
}

bool Lowerer::group_abi_st0(guest_ea target_ea) const {
    if (in_.index == nullptr) return false;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea || it->label_only ||
        it->abi == nullptr) {
        return false;
    }
    return resolution_st0_inputs(*it->abi) != 0;
}

u8 Lowerer::call_st0_input(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return 0u;
    if (insn.branch == BranchKind::Direct) {
        if (!insn.branch_target) return 0u;
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            return resolution_st0_inputs(*target.abi);
        }
        return 0u;
    }
    return 0u;
}

EmitResult Lowerer::make_whole(Reason reason, std::string detail,
                               std::size_t decoded) {
    EmitResult result;
    result.status = EmitStatus::ManualFunction;
    result.whole_reason = reason;
    result.detail = std::move(detail);
    result.decoded_insns = decoded;
    result.lowered_insns = 0;
    std::string text;
    if (opt_.comments) {
        text += comment_safe(header_comment(EmitStatus::ManualFunction));
    }
    text += signature_ + "\n{\n";
    text += "    // " + comment_safe("WHOLE_MANUAL: " +
                                    std::string(reason_name(reason))) +
            "\n";
    text += "    // " + comment_safe("MANUAL @" + hex_ea(in_.entry_ea) +
                                    " -: " + reason_name(reason)) +
            "\n";
    emit_manual_trap(text, in_.entry_ea, "whole_function", reason);
    if (have_abi_ && abi_ != nullptr &&
        abi_->return_kind == abi::ReturnKind::Void) {
        text += "    return;\n";
    } else {
        text += "    return {};\n";
    }
    text += "}\n\n";
    result.definition = std::move(text);
    return result;
}

bool Lowerer::frame_recognized() const {
    if (in_.facts == nullptr || !in_.facts->frame_recognized) return false;
    return in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
           in_.facts->frame == abi::BodyFrameKind::EhEbp;
}

bool Lowerer::fuzzy_sp_aligned() const {
    return in_.facts != nullptr && in_.facts->fuzzy_sp_aligned &&
           fuzzy_sp_matched_;
}

bool Lowerer::is_abi_param_reg(u8 reg) const {
    if (!have_abi_) return false;
    switch (reg) {
        case 0: return abi_->eax;
        case 1: return abi_->ecx;
        case 2: return abi_->edx;
        case 3: return abi_->ebx;
        case 6: return abi_->esi;
        case 7: return abi_->edi;
        default: return false;
    }
}

bool Lowerer::find_stack_param(u32 offset, u32* width_bits) const {
    if (!have_abi_) return false;
    u32 width = 0;
    bool found = false;
    for (const abi::BodyStackArg& arg : abi_->stack_params) {
        if (arg.stack_off == offset) {
            width = std::max(width, arg.width_bits == 0 ? 32u : arg.width_bits);
            found = true;
        }
    }
    for (const u32 candidate : abi_->stack_offsets) {
        if (candidate == offset) {
            width = std::max(width, 32u);
            found = true;
        }
    }
    if (in_.facts != nullptr) {
        for (const abi::BodyStackArg& arg : in_.facts->stack_args) {
            if (arg.stack_off == offset) {
                width = std::max(width, arg.width_bits);
                found = true;
            }
        }
    }
    if (!found) return false;
    *width_bits = width == 0 ? 32u : width;
    return true;
}

// The ABI resolution's own declaration only (no body-facts fallback). The
// frameless [esp+disp] entry-slot mapping must never invent an argN that the
// emitted signature (e.g. a manual 0-stack group) does not declare.
bool Lowerer::find_declared_stack_param(u32 offset, u32* width_bits) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    u32 width = 0;
    bool found = false;
    // Mirror render.cpp's signature_params(): when stack_params is non-empty
    // it is the complete parameter list; stack_offsets is only the fallback
    // for resolutions that carry no per-slot parameters.
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            if (arg.stack_off == offset) {
                width = std::max(width,
                                 arg.width_bits == 0 ? 32u : arg.width_bits);
                found = true;
            }
        }
    } else {
        for (const u32 candidate : abi_->stack_offsets) {
            if (candidate == offset) {
                width = std::max(width, 32u);
                found = true;
            }
        }
    }
    if (!found) return false;
    *width_bits = width == 0 ? 32u : width;
    return true;
}

bool Lowerer::find_stack_param_covering(u32 relative, u32* arg_off,
                                        u32* width_bits,
                                        bool* width_unconfirmed,
                                        u8* byte_offset) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    // Prefer declared ABI params first so raw 32-bit stack_offsets or
    // facts->stack_args cannot split a confirmed 64-bit param into its high
    // dword (which would emit an undeclared argN+1 name).
    if (find_declared_stack_param_covering(relative, arg_off, width_bits,
                                           width_unconfirmed, byte_offset)) {
        return true;
    }
    bool found = false;
    u32 best_off = 0;
    u32 best_width = 0;
    bool best_unconfirmed = false;
    const auto consider = [&](u32 off, u32 raw_width, bool unconfirmed) {
        const u32 w = raw_width == 0 ? 32u : raw_width;
        const u32 span = w > 32u ? 8u : 4u;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (delta >= span) return;
        if (!found || off > best_off) {
            found = true;
            best_off = off;
            best_width = w;
            best_unconfirmed = unconfirmed;
        } else if (off == best_off) {
            best_width = std::max(best_width, w);
            best_unconfirmed = best_unconfirmed || unconfirmed;
        }
    };
    for (const abi::BodyStackArg& arg : abi_->stack_params) {
        consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
    }
    for (const u32 candidate : abi_->stack_offsets) {
        consider(candidate, 32u, false);
    }
    if (in_.facts != nullptr) {
        for (const abi::BodyStackArg& arg : in_.facts->stack_args) {
            consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
        }
    }
    if (!found) return false;
    *arg_off = best_off;
    *width_bits = best_width == 0 ? 32u : best_width;
    *width_unconfirmed = best_unconfirmed;
    *byte_offset = static_cast<u8>(relative - best_off);
    return true;
}

bool Lowerer::find_declared_stack_param_covering(u32 relative, u32* arg_off,
                                                 u32* width_bits,
                                                 bool* width_unconfirmed,
                                                 u8* byte_offset) const {
    if (!have_abi_ || abi_ == nullptr) return false;
    bool found = false;
    u32 best_off = 0;
    u32 best_width = 0;
    bool best_unconfirmed = false;
    const auto consider = [&](u32 off, u32 raw_width, bool unconfirmed) {
        const u32 w = raw_width == 0 ? 32u : raw_width;
        const u32 span = w > 32u ? 8u : 4u;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (delta >= span) return;
        if (!found || off > best_off) {
            found = true;
            best_off = off;
            best_width = w;
            best_unconfirmed = unconfirmed;
        } else if (off == best_off) {
            best_width = std::max(best_width, w);
            best_unconfirmed = best_unconfirmed || unconfirmed;
        }
    };
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            consider(arg.stack_off, arg.width_bits, arg.width_unconfirmed);
        }
    } else {
        for (const u32 candidate : abi_->stack_offsets) {
            consider(candidate, 32u, false);
        }
    }
    if (!found) return false;
    *arg_off = best_off;
    *width_bits = best_width == 0 ? 32u : best_width;
    *width_unconfirmed = best_unconfirmed;
    *byte_offset = static_cast<u8>(relative - best_off);
    return true;
}

bool Lowerer::classify_stack_arg_lea(const MemOperand& mem, u32* stack_off,
                                     u8* byte_offset) const {
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          (mem.base.index == 5 ||
           (fuzzy_sp_aligned() && mem.base.index == 3)))) {
        return false;
    }
    if (mem.has_index || !frame_recognized()) return false;
    if (mem.disp < 8) return false;
    if (mem.disp > std::numeric_limits<std::int32_t>::max()) return false;
    const u64 relative = static_cast<u64>(mem.disp - 8);
    if (relative > 0x7fffffffull) return false;
    u32 arg_off = 0;
    u8 arg_width = 32;
    u8 shift_bits = 0;
    if (!find_x87_stack_arg(static_cast<u32>(relative), 8, &arg_off,
                            &arg_width, &shift_bits)) {
        return false;
    }
    if (shift_bits % 8u != 0) return false;
    *stack_off = arg_off;
    *byte_offset = static_cast<u8>(shift_bits / 8u);
    return true;
}

const PromotedLocalSlot* Lowerer::find_promoted_local(
    std::int32_t disp, u8 width, u32* shift_bits) const {
    const std::int32_t bytes = static_cast<std::int32_t>(width / 8u);
    for (const PromotedLocalSlot& slot : promoted_locals_) {
        if (disp < slot.start) continue;
        if (disp + bytes > slot.start + static_cast<std::int32_t>(slot.span)) {
            continue;
        }
        if (shift_bits != nullptr) {
            *shift_bits =
                static_cast<u32>(disp - slot.start) * 8u;
        }
        return &slot;
    }
    return nullptr;
}

std::string Lowerer::promoted_local_read(const PromotedLocalSlot& slot,
                                         u32 shift_bits, u8 width) const {
    if (width == 64) {
        if (slot.bits == 64 && shift_bits == 0) return slot.name;
        return "(static_cast<std::uint64_t>(" + slot.name + ") >> " +
               hex_u32(shift_bits) + ")";
    }
    if (slot.bits == 32 && width == 32 && shift_bits == 0) {
        return slot.name;
    }
    std::string expr = slot.name;
    if (shift_bits != 0) {
        expr = "(" + expr + " >> " + hex_u32(shift_bits) + ")";
    }
    return "(static_cast<std::uint32_t>(" + expr + ") & " +
           hex_u32(width_mask(width)) + ")";
}

std::string Lowerer::promoted_local_write(const PromotedLocalSlot& slot,
                                          u32 shift_bits, u8 width,
                                          const std::string& value) const {
    if (slot.bits == 64) {
        if (width == 64 && shift_bits == 0) {
            return slot.name + " = static_cast<std::uint64_t>(" + value +
                   ")";
        }
        const u64 mask = width >= 64 ? ~u64{0}
                                     : ((u64{1} << width) - u64{1});
        const u64 keep = ~(mask << shift_bits);
        std::string rhs;
        if (shift_bits == 0) {
            rhs = "(" + value + " & " + hex_u64(mask) + ")";
        } else {
            rhs = "(static_cast<std::uint64_t>(" + value + " & " +
                  hex_u64(mask) + ") << " + hex_u32(shift_bits) + ")";
        }
        return slot.name + " = (" + slot.name + " & " + hex_u64(keep) +
               ") | " + rhs;
    }
    if (slot.bits == 32 && width == 32 && shift_bits == 0) {
        return slot.name + " = " + value;
    }
    if (width == slot.bits && shift_bits == 0) {
        return slot.name + " = static_cast<std::uint" +
               std::to_string(static_cast<unsigned>(slot.bits)) + "_t>(" +
               value + ")";
    }
    const u32 mask = width_mask(width);
    const u32 keep = ~(mask << shift_bits);
    std::string rhs;
    if (shift_bits == 0) {
        rhs = "(" + value + " & " + hex_u32(mask) + ")";
    } else {
        rhs = "((" + value + " & " + hex_u32(mask) + ") << " +
              hex_u32(shift_bits) + ")";
    }
    return slot.name + " = (" + slot.name + " & " + hex_u32(keep) + ") | " +
           rhs;
}

// P: conservative upper bound of the EBP-relative frame depth reserved by
// structural stack instructions across the whole function.  Only positive
// allocations are accumulated (push, sub esp,+N, add esp,-N); pops and
// add esp,+N are ignored so a low-address early-return pop cannot shrink the
// depth seen by a higher-address branch.  For the __SEH_prolog4 shape the
// helper itself reserves S + 0x20 bytes below EBP, where S is the first
// `push imm` argument; subsequent structural adjustments are still counted.
void Lowerer::compute_frame_depth() {
    prologue_frame_depth_ = 0;
    if (!frame_recognized()) return;
    std::size_t start = entry_index_;
    std::int64_t depth = 0;
    std::uint64_t max_depth = 0;
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp &&
        is_eh_prolog3_entry(insns_, entry_index_)) {
        // __EH_prolog3* (helper-only EBP setup) leaves ESP at
        // EBP - (S + 0x1C): S for the `sub esp, eax` frame argument and the
        // helper's fixed saved slots. The entry instructions are not counted
        // again; scan starts after the helper call.
        const std::uint64_t s = static_cast<std::uint64_t>(
            static_cast<std::uint32_t>(
                insns_[entry_index_].operands[0].imm));
        depth = static_cast<std::int64_t>(s + 0x1Cu);
        max_depth = static_cast<std::uint64_t>(depth);
        start = entry_index_ + 3;
    } else if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp &&
        is_seh_prolog4_entry(insns_, entry_index_)) {
        // __SEH_prolog4 (helper-only EBP setup) leaves ESP at
        // EBP - (S + 0x20): S for the `sub esp, eax` frame argument and the
        // helper's fixed saved slots.  The entry push S / push handler / call
        // are not counted again; scan starts after the helper call.
        const std::uint64_t s = static_cast<std::uint64_t>(
            static_cast<std::uint32_t>(
                insns_[entry_index_].operands[0].imm));
        depth = static_cast<std::int64_t>(s + 0x20u);
        max_depth = static_cast<std::uint64_t>(depth);
        start = entry_index_ + 3;
    } else if (fuzzy_sp_aligned() && fuzzy_sp_ebp_setup_idx_ != kNpos) {
        start = fuzzy_sp_ebp_setup_idx_ + 1;
    } else {
        // Skip the `mov ebp, esp` that installs EBP (and the preceding
        // push ebp).
        for (std::size_t i = entry_index_;
             i < insns_.size() && i < entry_index_ + 4; ++i) {
            if (is_mov_ebp_esp(insns_[i])) {
                start = i + 1;
                break;
            }
        }
    }
    for (std::size_t i = start; i < insns_.size(); ++i) {
        if (i >= states_.size() || !states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (is_sub_add_esp_imm(insn)) {
            const std::int64_t delta = esp_imm_delta(insn);
            if (delta > 0) depth += delta;
        } else if (insn.op == Op::Push) {
            const u8 bits =
                insn.stack_width_bits == 0 ? 32 : insn.stack_width_bits;
            depth += static_cast<std::int64_t>(bits / 8u);
        }
        if (static_cast<std::uint64_t>(depth) > max_depth) {
            max_depth = static_cast<std::uint64_t>(depth);
        }
    }
    prologue_frame_depth_ = max_depth;
}

void Lowerer::plan_frame_usage() {
    promoted_locals_.clear();
    frame_buffer_mode_ = false;
    frame_access_extent_ = 0;
    frame_bytes_ = 0;
    frame_arg_base_ = 0;
    frame_total_bytes_ = 0;
    fuzzy_sp_arg_buf_off_.clear();
    if (!frame_recognized()) return;

    bool clean = true;
    bool has_indexed_frame_access = false;
    std::vector<std::pair<std::int32_t, std::uint32_t>> intervals;
    std::vector<std::int32_t> lea_offsets;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (is_lea_esp_esp(insn)) continue;  // stack-neutral alignment NOP
        if (is_seh_handler_stub_establisher_frame_load(i)) continue;
        const X87Desc* x87 = find_x87_desc(insn.mnemonic);
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind == OperandKind::Reg) {
                u8 parent = 0;
                u8 width = 0;
                u8 shift = 0;
                if (gpr_parent(operand.reg, &parent, &width, &shift) &&
                    parent == 5) {
                    clean = false;  // bare EBP value read
                }
                continue;
            }
            if (operand.kind != OperandKind::Mem) continue;
            const MemOperand& mem = operand.mem;
            if (mem.address_width_bits != 32) {
                clean = false;
                continue;
            }
            const bool base_ebp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 5;
            const bool base_esp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 4;
            const bool base_ebx =
                fuzzy_sp_aligned() && mem.has_base &&
                mem.base.cls == RegClass::Gpr32 && mem.base.index == 3;
            const bool index_ebp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 5;
            const bool index_esp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 4;
            const bool index_ebx =
                fuzzy_sp_aligned() && mem.has_index &&
                mem.index.cls == RegClass::Gpr32 && mem.index.index == 3;
            if (base_esp || index_esp) clean = false;
            if (index_ebp) clean = false;
            if (index_ebx || (base_ebx && (mem.has_index || mem.disp < 8))) {
                clean = false;
            }
            if (base_ebx) continue;
            if (base_ebp && mem.has_index) {
                const u8 width =
                    operand.width_bits == 0 ? 32u : operand.width_bits;
                const bool width64_allowed =
                    x87 != nullptr || is_mmx_instruction(insn);
                if (is_indexed_frame_form(insn, mem, width,
                                          width64_allowed)) {
                    has_indexed_frame_access = true;
                    continue;
                }
                clean = false;
                continue;
            }
            if (!(base_ebp && !mem.has_index && mem.disp < 0)) continue;
            if (mem.disp < std::numeric_limits<std::int32_t>::min()) {
                clean = false;
                continue;
            }
            // A counts every fixed [ebp-d] operand (LEA, direct access, x87
            // memory), including instructions that later fail lower closed.
            const std::uint64_t depth =
                static_cast<std::uint64_t>(-mem.disp);
            if (depth > frame_access_extent_) frame_access_extent_ = depth;
            // A fixed [ebp-d] LEA is address-taken, not a memory access.
            // It selects the whole-function frame_buf mode below.
            if (insn.op == Op::Lea) {
                lea_offsets.push_back(
                    static_cast<std::int32_t>(mem.disp));
                continue;
            }
            if (insn.op == Op::Call || insn.op == Op::Jmp) {
                clean = false;
            }
            const u8 width =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            if (width != 8 && width != 16 && width != 32 && width != 64) {
                clean = false;
                continue;
            }
            if (width == 64 && x87 == nullptr && !is_mmx_instruction(insn)) {
                clean = false;  // only x87 f64 and MMX m64 locals use 64-bit
            }
            const u32 bytes = width / 8u;
            if (mem.disp + bytes > 0) clean = false;
            intervals.emplace_back(static_cast<std::int32_t>(mem.disp),
                                   bytes);
        }
    }

    const std::uint64_t extent =
        std::max<std::uint64_t>(prologue_frame_depth_,
                                frame_access_extent_);
    frame_bytes_ = (extent + 15u) & ~std::uint64_t{15};

    if (clean && frame_bytes_ > 0 &&
        (!lea_offsets.empty() || has_indexed_frame_access)) {
        // Any fixed [ebp-d] LEA puts the whole function on one contiguous
        // guest frame image: all [ebp-d] accesses (direct, x87, LEA) use
        // frame_buf, never promoted C++ scalars or FrameScope.  A clean
        // function with only dynamically indexed [ebp+idx*scale+disp]
        // accesses uses the same buffer and runtime-checked offsets.
        frame_buffer_mode_ = true;
        frame_arg_base_ = frame_bytes_;
        frame_total_bytes_ = frame_bytes_;
        if (fuzzy_sp_aligned()) {
            std::map<u32, u8> addr_taken_args;
            for (std::size_t i = 0; i < insns_.size(); ++i) {
                if (states_[i].structural) continue;
                const DecodedInsn& insn = insns_[i];
                if (insn.op != Op::Lea) continue;
                for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                    const Operand& operand = insn.operands[oi];
                    if (operand.kind != OperandKind::Mem) continue;
                    const MemOperand& mem = operand.mem;
                    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
                        mem.base.index != 3 || mem.has_index ||
                        mem.disp < 8) {
                        continue;
                    }
                    u32 stack_off = 0;
                    u8 byte_offset = 0;
                    if (classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                        u32 decl_width = 32;
                        if (!find_declared_stack_param(stack_off,
                                                       &decl_width)) {
                            continue;
                        }
                        const u8 slot_bits = decl_width > 32 ? 64u : 32u;
                        auto& entry = addr_taken_args[stack_off];
                        if (slot_bits > entry) entry = slot_bits;
                    }
                }
            }
            if (!addr_taken_args.empty()) {
                std::uint64_t next_off = frame_arg_base_;
                for (const auto& [stack_off, slot_bits] : addr_taken_args) {
                    const std::uint64_t bytes = slot_bits / 8u;
                    if (bytes == 8u) {
                        next_off = (next_off + 7u) & ~std::uint64_t{7};
                    }
                    fuzzy_sp_arg_buf_off_[stack_off] =
                        FuzzyArgBufSlot{static_cast<u32>(next_off), slot_bits};
                    next_off += bytes;
                }
                frame_total_bytes_ = (next_off + 15u) & ~std::uint64_t{15};
                if (frame_total_bytes_ > kMaxFrameBytes) {
                    fuzzy_sp_arg_buf_off_.clear();
                    frame_total_bytes_ = frame_bytes_;
                }
            }
        }
        return;
    }

    if (clean && (!intervals.empty() || !lea_offsets.empty())) {
        const std::vector<std::pair<std::int32_t, std::uint32_t>>
            direct_intervals = intervals;
        for (const std::int32_t offset : lea_offsets) {
            intervals.emplace_back(offset, 1u);
        }
        std::sort(intervals.begin(), intervals.end());
        std::vector<PromotedLocalSlot> slots;
        bool ok = true;
        for (std::size_t k = 0; k < intervals.size();) {
            const std::int32_t start = intervals[k].first;
            std::int64_t end =
                static_cast<std::int64_t>(start) + intervals[k].second;
            std::size_t j = k + 1;
            while (j < intervals.size() &&
                   static_cast<std::int64_t>(intervals[j].first) < end) {
                end = std::max<std::int64_t>(
                    end, static_cast<std::int64_t>(intervals[j].first) +
                             intervals[j].second);
                ++j;
            }
            const std::int64_t span = end - start;
            if (span <= 0 || span > 8 || end > 0) {
                ok = false;
                break;
            }
            PromotedLocalSlot slot;
            slot.start = start;
            slot.span = static_cast<std::uint32_t>(span);
            slot.bits = span <= 1 ? 8
                       : span <= 2 ? 16
                       : span <= 4 ? 32
                                   : 64;
            slot.name = local_slot_name(start);
            slots.push_back(std::move(slot));
            k = j;
        }
        if (ok) {
            // A slot that exists only because its address is taken gets a
            // pointer-width (4-byte) backing store when the adjacent frame
            // bytes allow it. Directly accessed slots keep their exact span.
            for (std::size_t si = 0; si < slots.size(); ++si) {
                PromotedLocalSlot& slot = slots[si];
                bool direct = false;
                for (const auto& interval : direct_intervals) {
                    const std::int64_t a = interval.first;
                    const std::int64_t b = a + interval.second;
                    if (a < static_cast<std::int64_t>(slot.start) +
                                slot.span &&
                        b > slot.start) {
                        direct = true;
                        break;
                    }
                }
                if (direct || slot.span >= 4) continue;
                std::int64_t limit = 0;
                if (si + 1 < slots.size()) {
                    limit = std::min<std::int64_t>(limit, slots[si + 1].start);
                }
                const std::int64_t widened = std::min<std::int64_t>(
                    static_cast<std::int64_t>(slot.start) + 4, limit);
                if (widened >
                    static_cast<std::int64_t>(slot.start) + slot.span) {
                    slot.span =
                        static_cast<std::uint32_t>(widened - slot.start);
                    slot.bits = slot.span <= 1 ? 8
                              : slot.span <= 2 ? 16
                              : slot.span <= 4 ? 32
                                               : 64;
                }
            }
            promoted_locals_ = std::move(slots);
        }
    }
}

// Map a fixed [ebp-d] (disp<0) to its byte offset in frame_buf.  Valid only
// in frame_buf mode.  width_bits == 0 is a pointer-only (LEA) access; other
// widths must fit below EBP (width <= d) so the access never crosses the top
// of the buffer.  d is computed in uint64_t so -INT32_MIN is representable.
std::optional<u32> Lowerer::frame_buffer_offset(std::int32_t disp,
                                                u8 width_bits) const {
    if (!frame_buffer_mode_ || disp >= 0) return std::nullopt;
    const std::uint64_t d =
        static_cast<std::uint64_t>(-static_cast<std::int64_t>(disp));
    if (d == 0 || d > frame_bytes_) return std::nullopt;
    if (width_bits != 0) {
        const std::uint64_t width =
            static_cast<std::uint64_t>(width_bits / 8u);
        if (width == 0 || width > d) return std::nullopt;
        const std::uint64_t off = frame_bytes_ - d;
        if (off > frame_bytes_ || width > frame_bytes_ - off) {
            return std::nullopt;
        }
    }
    return static_cast<u32>(frame_bytes_ - d);
}

// A legal dynamically indexed EBP frame form: [ebp + index*scale + disp]
// with a 32-bit non-ESP/non-EBP index, a negative int32 displacement and no
// FS/GS segment override.  Indexed LEA uses the same form with a pointer-only
// width-0 offset; indirect control-flow targets and non-x87/non-MMX 64-bit
// widths stay fail-closed.
bool Lowerer::is_indexed_frame_form(const DecodedInsn& insn,
                                    const MemOperand& mem, u8 width_bits,
                                    bool width64_allowed) const {
    if (insn.op == Op::Call || insn.op == Op::Jmp) {
        return false;
    }
    if (mem.address_width_bits != 32) return false;
    if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != 5) {
        return false;
    }
    if (!mem.has_index || mem.index.cls != RegClass::Gpr32 ||
        mem.index.index >= 8) {
        return false;
    }
    const u8 index = mem.index.index;
    if (index == 4 || index == 5) return false;
    if (is_fsgs_segment(insn.seg_override) ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if (mem.disp >= 0 ||
        mem.disp < std::numeric_limits<std::int32_t>::min()) {
        return false;
    }
    if (width_bits != 8 && width_bits != 16 && width_bits != 32 &&
        width_bits != 64) {
        return false;
    }
    if (width_bits == 64 && !width64_allowed) return false;
    const u32 scale = mem.scale == 0 ? 1 : mem.scale;
    if (scale != 1 && scale != 2 && scale != 4 && scale != 8) return false;
    return true;
}

std::string Lowerer::frame_indexed_offset_expr(u8 index_reg,
                                               std::int32_t disp, u32 scale,
                                               u8 width_bits) const {
    return "rt::frame_indexed_offset(" +
           hex_u32(static_cast<u32>(frame_bytes_)) + ", " +
           reg_name(index_reg) + ", " +
           "static_cast<std::int32_t>(" +
           hex_u32(static_cast<u32>(disp)) + "), " +
           hex_u32(scale) + ", " +
           hex_u32(static_cast<u32>(width_bits / 8u)) + ")";
}

std::size_t Lowerer::block_for_start(guest_ea ea) const {
    const auto found = block_by_start_.find(ea);
    if (found == block_by_start_.end()) return kNpos;
    return found->second;
}

std::size_t Lowerer::next_contiguous(std::size_t index) const {
    if (index + 1 >= insns_.size()) return kNpos;
    if (insns_[index + 1].ea !=
        static_cast<guest_ea>(insns_[index].ea + insns_[index].length)) {
        return kNpos;
    }
    return index + 1;
}

std::size_t Lowerer::block_of_insn(std::size_t index) const {
    if (index >= insn_block_.size()) return kNpos;
    return insn_block_[index];
}

// An MSVC C++ EH funclet ends with `mov eax, <state>; jmp ___CxxFrameHandler3`.
// The jump target is the runtime's handler dispatcher, not a guest function:
// emit a structured trap for the handler state instead of running the generic
// tail-call gate (which turns every funclet into an incompatible call). Only
// the exact MSVC shape in an unreachable block is recognized; everything else
// stays on the fail-closed tail-call path.
bool Lowerer::is_cxx_frame_handler3_funclet_tail(std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Jmp || insn.branch != BranchKind::Direct ||
        !insn.branch_target || *insn.branch_target != kCxxFrameHandler3Ea ||
        insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None) {
        return false;
    }
    if (block_for_start(*insn.branch_target) != kNpos) return false;
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || blocks_[block].reachable) return false;
    if (!pending_.empty()) return false;
    if (index == 0) return false;
    const DecodedInsn& prev = insns_[index - 1];
    if (prev.ea + prev.length != insn.ea ||
        block_of_insn(index - 1) != block) {
        return false;
    }
    if (prev.op != Op::Mov || prev.operand_count != 2 || prev.lock ||
        prev.rep != 0 || prev.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = prev.operands[0];
    const Operand& src = prev.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Eax) ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Imm || src.width_bits != 32 ||
        src.imm_width_bits != 32 || src.imm == 0 || (src.imm & 3u) != 0) {
        return false;
    }
    return true;
}

// The entry of an unreachable MSVC C++ EH funclet reads the establisher frame
// from [esp+8] (`mov edx, dword ptr [esp + 8]`). The whole block is dead code
// that ends in the structured ___CxxFrameHandler3 trap, so lower that load to a
// defined zero instead of a fail-closed EspRelative manual spot. Anything else
// (reachable entry, missing/wrong tail, extra prefixes, different addressing)
// stays on the generic memory path and keeps reporting EspRelative.
bool Lowerer::is_seh_handler_stub_establisher_frame_load(
    std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
        insn.rep != 0 || insn.seg_override != SegOverride::None) {
        return false;
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
        dst.reg.index != static_cast<u8>(Gpr32::Edx) ||
        dst.width_bits != 32 || !dst.write || dst.read) {
        return false;
    }
    if (src.kind != OperandKind::Mem || src.width_bits != 32) return false;
    const MemOperand& mem = src.mem;
    if (!mem.has_base || mem.has_index ||
        mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(Gpr32::Esp) ||
        !mem.has_disp || mem.disp != 8 || mem.address_width_bits != 32 ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size()) return false;
    const Block& blk = blocks_[block];
    if (blk.reachable || blk.begin != index || blk.end <= blk.begin) {
        return false;
    }
    return is_cxx_frame_handler3_funclet_tail(blk.end - 1);
}

void Lowerer::mark_primary(guest_ea ea) {
    const auto found = index_by_ea_.find(ea);
    if (found == index_by_ea_.end()) return;
    states_[found->second].primary_manual = true;
}

void Lowerer::add_spot(guest_ea ea, u8 length, const std::string& mnemonic,
                       Reason reason, const std::string& detail,
                       const std::string& op_class, const std::string& form,
                       const std::string& action) {
    ManualSpot spot;
    spot.ea = ea;
    spot.length = length;
    spot.mnemonic = mnemonic;
    spot.reason = reason;
    spot.detail = detail;
    spot.op_class = op_class;
    spot.form = form;
    spot.action = action;
    result_.spots.push_back(std::move(spot));
}

bool Lowerer::decode_ranges() {
    if (in_.hull.empty()) {
        result_.detail = "empty hull";
        return false;
    }
    if (in_.ranges.empty()) {
        result_.detail = "no ranges";
        return false;
    }
    hull_base_ = in_.hull_base_ea == 0 ? in_.entry_ea : in_.hull_base_ea;
    const guest_ea hull_end =
        hull_base_ + static_cast<guest_ea>(in_.hull.size());
    intervals_.clear();
    for (const abi::CodeRange& range : in_.ranges) {
        if (range.end <= range.begin || range.begin < hull_base_ ||
            range.end > hull_end) {
            result_.detail = "range outside supplied hull";
            return false;
        }
        intervals_.push_back(Interval{range.begin, range.end});
    }
    std::sort(intervals_.begin(), intervals_.end(),
              [](const Interval& a, const Interval& b) {
                  return a.begin < b.begin ||
                         (a.begin == b.begin && a.end < b.end);
              });
    std::vector<Interval> merged;
    for (const Interval& interval : intervals_) {
        if (!merged.empty() && interval.begin < merged.back().end) {
            if (interval.end > merged.back().end) {
                merged.back().end = interval.end;
            }
        } else {
            merged.push_back(interval);
        }
    }
    intervals_ = std::move(merged);

    insns_.clear();
    for (const Interval& interval : intervals_) {
        guest_ea ea = interval.begin;
        while (ea < interval.end) {
            const std::size_t offset = static_cast<std::size_t>(ea - hull_base_);
            const std::size_t available = std::min(
                static_cast<std::size_t>(interval.end - ea),
                in_.hull.size() - offset);
            if (available == 0) {
                result_.detail = "decode window empty at " + hex_ea(ea);
                return false;
            }
            const DecodeResult decoded = decode_instruction(
                std::span<const u8>(in_.hull.data() + offset, available), ea);
            if (!decoded.ok() || decoded.insn->length == 0) {
                result_.detail = "decode failed at " + hex_ea(ea);
                return false;
            }
            const u8 length = decoded.insn->length;
            insns_.push_back(*decoded.insn);
            ea = static_cast<guest_ea>(ea + length);
        }
    }
    std::sort(insns_.begin(), insns_.end(),
              [](const DecodedInsn& a, const DecodedInsn& b) {
                  return a.ea < b.ea;
              });
    index_by_ea_.clear();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        index_by_ea_[insns_[i].ea] = i;
    }
    const auto entry = index_by_ea_.find(in_.entry_ea);
    if (entry == index_by_ea_.end()) {
        result_.detail = "no decoded instruction starts at the entry";
        return false;
    }
    entry_index_ = entry->second;
    return true;
}

void Lowerer::analyze_switch_jumps() {
    switch_plans_.assign(insns_.size(), SwitchJumpPlan{});
    if (in_.switch_tables.empty()) return;
    std::map<guest_ea, std::size_t> site_counts;
    for (const SwitchTableFact& fact : in_.switch_tables) {
        ++site_counts[fact.site_ea];
    }
    for (const SwitchTableFact& fact : in_.switch_tables) {
        if (site_counts[fact.site_ea] != 1) continue;
        if (fact.shape != SwitchShape::DirectDword &&
            fact.shape != SwitchShape::ByteMappedDword) {
            continue;
        }
        const auto site_it = index_by_ea_.find(fact.site_ea);
        if (site_it == index_by_ea_.end()) continue;
        const std::size_t site_index = site_it->second;
        if (site_index >= insns_.size()) continue;
        const DecodedInsn& insn = insns_[site_index];
        if (insn.op != Op::Jmp || insn.flow != FlowClass::Jump ||
            insn.branch != BranchKind::IndirectMem ||
            insn.operand_count != 1 || insn.legacy_prefix_count != 0 ||
            insn.rep != 0 || insn.lock ||
            insn.seg_override != SegOverride::None ||
            insn.operand_size_override || insn.address_size_override ||
            insn.has_other_prefix ||
            insn.encoding != InstructionEncoding::Legacy ||
            insn.address_width_bits != 32) {
            continue;
        }
        const Operand& operand = insn.operands[0];
        if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
            continue;
        }
        const MemOperand& mem = operand.mem;
        if (mem.address_width_bits != 32 || mem.has_base ||
            !mem.has_index || mem.index.cls != RegClass::Gpr32 ||
            mem.index.index != fact.index_reg ||
            !is_value_gpr(fact.index_reg) ||
            (mem.scale == 0 ? 1 : mem.scale) != 4 || !mem.has_disp ||
            mem.disp < 0 ||
            mem.disp > static_cast<std::int64_t>(0xFFFFFFFFull) ||
            static_cast<guest_ea>(mem.disp) != fact.table_ea) {
            continue;
        }
        if (mem.segment == SegOverride::Fs ||
            mem.segment == SegOverride::Gs || fact.cases.empty()) {
            continue;
        }
        std::set<u32> seen_indices;
        bool ok = true;
        for (const SwitchCaseFact& row : fact.cases) {
            if (!seen_indices.insert(row.index).second) {
                ok = false;
                break;
            }
            if (index_by_ea_.find(row.target_ea) == index_by_ea_.end()) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;
        SwitchJumpPlan plan;
        plan.valid = true;
        plan.default_ea = fact.default_ea;
        plan.index_reg = fact.index_reg;
        plan.shape = fact.shape;
        plan.cases = fact.cases;
        switch_plans_[site_index] = std::move(plan);
    }
}

bool Lowerer::build_blocks() {
    std::vector<bool> leader(insns_.size(), false);
    if (!insns_.empty()) leader[0] = true;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (i == 0) {
            leader[i] = true;
        } else if (insns_[i - 1].ea + insns_[i - 1].length !=
                   insns_[i].ea) {
            leader[i] = true;
        }
        const DecodedInsn& insn = insns_[i];
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct && insn.branch_target) {
            const auto target = index_by_ea_.find(*insn.branch_target);
            if (target != index_by_ea_.end()) leader[target->second] = true;
        }
        if (insn.flow == FlowClass::Jump ||
            insn.flow == FlowClass::Conditional ||
            insn.flow == FlowClass::Return ||
            insn.flow == FlowClass::Trap) {
            const guest_ea next_ea =
                static_cast<guest_ea>(insn.ea + insn.length);
            const auto next = index_by_ea_.find(next_ea);
            if (next != index_by_ea_.end()) leader[next->second] = true;
        }
    }
    for (const SwitchJumpPlan& plan : switch_plans_) {
        if (!plan.valid) continue;
        for (const SwitchCaseFact& row : plan.cases) {
            const auto target = index_by_ea_.find(row.target_ea);
            if (target != index_by_ea_.end()) leader[target->second] = true;
        }
    }
    const auto entry_index = index_by_ea_.find(in_.entry_ea);
    if (entry_index == index_by_ea_.end()) {
        return false;
    }
    leader[entry_index->second] = true;

    blocks_.clear();
    insn_block_.assign(insns_.size(), kNpos);
    std::size_t begin = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (i != 0 && !leader[i]) continue;
        if (i != begin) {
            Block block;
            block.begin = begin;
            block.end = i;
            block.start = insns_[begin].ea;
            blocks_.push_back(block);
            for (std::size_t j = begin; j < i; ++j) {
                insn_block_[j] = blocks_.size() - 1;
            }
        }
        begin = i;
    }
    Block last;
    last.begin = begin;
    last.end = insns_.size();
    if (insns_.empty()) return false;
    last.start = insns_[begin].ea;
    blocks_.push_back(last);
    for (std::size_t j = begin; j < insns_.size(); ++j) {
        insn_block_[j] = blocks_.size() - 1;
    }

    block_by_start_.clear();
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        block_by_start_[blocks_[b].start] = b;
    }
    entry_block_ = block_for_start(in_.entry_ea);
    if (entry_block_ == kNpos) return false;

    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        Block& block = blocks_[b];
        const DecodedInsn& last_insn = insns_[block.end - 1];
        const auto add_succ = [&](std::size_t target) {
            if (target == kNpos) return;
            if (std::find(block.succ.begin(), block.succ.end(), target) ==
                block.succ.end()) {
                block.succ.push_back(target);
            }
        };
        switch (last_insn.flow) {
            case FlowClass::Jump:
                if (last_insn.branch == BranchKind::Direct &&
                    last_insn.branch_target) {
                    add_succ(block_for_start(*last_insn.branch_target));
                } else if (last_insn.branch == BranchKind::IndirectMem) {
                    const std::size_t last_index = block.end - 1;
                    if (last_index < switch_plans_.size() &&
                        switch_plans_[last_index].valid) {
                        for (const SwitchCaseFact& row :
                             switch_plans_[last_index].cases) {
                            add_succ(block_for_start(row.target_ea));
                        }
                    }
                }
                break;
            case FlowClass::Conditional:
                if (last_insn.branch == BranchKind::Direct &&
                    last_insn.branch_target) {
                    add_succ(block_for_start(*last_insn.branch_target));
                }
                if (block.end < insns_.size() &&
                    last_insn.ea + last_insn.length ==
                        insns_[block.end].ea) {
                    add_succ(block_of_insn(block.end));
                }
                break;
            case FlowClass::Return:
                break;
            case FlowClass::Trap:
                break;
            case FlowClass::None:
            case FlowClass::Call:
                if (block.end < insns_.size() &&
                    last_insn.ea + last_insn.length ==
                        insns_[block.end].ea) {
                    add_succ(block_of_insn(block.end));
                }
                break;
            case FlowClass::Unsupported:
                break;
        }
    }
    return true;
}

std::size_t Lowerer::fallthrough_block(std::size_t block_index) const {
    const Block& block = blocks_[block_index];
    if (block.end == 0) return kNpos;
    const DecodedInsn& last_insn = insns_[block.end - 1];
    if (block.end >= insns_.size()) return kNpos;
    if (last_insn.ea + last_insn.length != insns_[block.end].ea) return kNpos;
    return block_of_insn(block.end);
}

void Lowerer::compute_reachability() {
    for (Block& block : blocks_) block.reachable = false;
    block_preds_.assign(blocks_.size(), {});
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ < blocks_.size()) block_preds_[succ].push_back(b);
        }
    }
    if (entry_block_ == kNpos) return;
    std::vector<std::size_t> work;
    blocks_[entry_block_].reachable = true;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (const std::size_t succ : blocks_[b].succ) {
            if (blocks_[succ].reachable) continue;
            blocks_[succ].reachable = true;
            work.push_back(succ);
        }
    }
}

// A same-block out-argument reservation: `sub esp, N` followed (with no
// branch, readback or other stack update) by a write to each of its N/4
// 32-bit slots and then the consuming call. Pure local-frame `sub esp`
// allocations have no complete [esp+...] write set and stay fail-closed.
std::size_t Lowerer::classify_arg_reserve(std::size_t index) const {
    if (index >= insns_.size()) return 0;
    const DecodedInsn& sub = insns_[index];
    if (sub.op != Op::Sub || sub.operand_count != 2 || sub.lock ||
        sub.rep != 0 || sub.seg_override != SegOverride::None ||
        !is_gpr32_esp(sub.operands[0]) || sub.operands[0].width_bits != 32 ||
        sub.operands[1].kind != OperandKind::Imm) {
        return 0;
    }
    const std::int64_t raw = static_cast<std::int64_t>(
        static_cast<std::int32_t>(
            static_cast<std::uint32_t>(sub.operands[1].imm)));
    if (raw <= 0 || (raw % 4) != 0 || raw > 4 * 256) return 0;
    const std::size_t slots = static_cast<std::size_t>(raw / 4);
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size() ||
        !blocks_[block].reachable) {
        return 0;
    }
    std::vector<bool> written(slots, false);
    bool found_call = false;
    std::int64_t stack_adj = 0;
    bool has_alias = false;
    u8 alias_reg = 0;
    std::int64_t alias_stack_adj = 0;
    std::size_t call_index = kNpos;
    auto is_mov_r32_esp = [](const DecodedInsn& insn, u8* out_reg) -> bool {
        if (insn.op != Op::Mov || insn.operand_count != 2 || insn.lock ||
            insn.rep != 0 || insn.seg_override != SegOverride::None) {
            return false;
        }
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
            dst.reg.index == 4) {
            return false;
        }
        if (src.kind != OperandKind::Reg || src.reg.cls != RegClass::Gpr32 ||
            src.reg.index != 4) {
            return false;
        }
        if (out_reg) *out_reg = dst.reg.index;
        return true;
    };
    for (std::size_t j = index + 1; j < blocks_[block].end; ++j) {
        const DecodedInsn& d = insns_[j];
        if (d.op == Op::Call) {
            if (has_alias) {
                for (u8 k = 0; k < d.operand_count; ++k) {
                    const Operand& op = d.operands[k];
                    if (op.kind == OperandKind::Reg &&
                        (op.reg.cls == RegClass::Gpr32 ||
                         op.reg.cls == RegClass::Gpr16 ||
                         op.reg.cls == RegClass::Gpr8) &&
                        op.reg.index == alias_reg) {
                        return 0;
                    }
                    if (op.kind == OperandKind::Mem &&
                        ((op.mem.has_base &&
                          op.mem.base.cls == RegClass::Gpr32 &&
                          op.mem.base.index == alias_reg) ||
                         (op.mem.has_index &&
                          op.mem.index.cls == RegClass::Gpr32 &&
                          op.mem.index.index == alias_reg))) {
                        return 0;
                    }
                }
                bool reg_param_used = (alias_reg == 1 || alias_reg == 2);
                if (d.branch == BranchKind::Direct && d.branch_target) {
                    const TargetInfo target = resolve_target(*d.branch_target);
                    if (target.kind == TargetKind::Typed &&
                        target.abi != nullptr) {
                        reg_param_used = (alias_reg == 1 && target.abi->ecx) ||
                                         (alias_reg == 2 && target.abi->edx);
                    }
                }
                if (reg_param_used) return 0;
            }
            call_index = j;
            found_call = true;
            break;
        }
        if (d.op == Op::Jmp || d.op == Op::Jcc || d.op == Op::Ret ||
            d.op == Op::Int3 || d.op == Op::Pop || d.op == Op::Leave ||
            is_unmodeled_stack_effect(d) || is_sub_add_esp_imm(d)) {
            return 0;
        }
        u8 mov_reg = 0;
        if (is_mov_r32_esp(d, &mov_reg)) {
            if (has_alias) return 0;
            has_alias = true;
            alias_reg = mov_reg;
            alias_stack_adj = stack_adj;
            continue;
        }
        if (has_alias && (d.gpr_write_mask & gpr_bit(alias_reg)) != 0) {
            return 0;
        }
        if (d.op == Op::Push) {
            if (d.lock || d.rep != 0 ||
                d.seg_override != SegOverride::None ||
                (d.stack_width_bits != 0 && d.stack_width_bits != 32) ||
                d.operand_width_bits != 32 || d.operand_count != 1) {
                return 0;
            }
            const Operand& src = d.operands[0];
            if (src.kind == OperandKind::Reg &&
                (src.reg.cls == RegClass::Gpr32 ||
                 src.reg.cls == RegClass::Gpr16) &&
                src.reg.index == 4) {
                return 0;
            }
            if (src.kind == OperandKind::Mem &&
                ((src.mem.has_base && src.mem.base.cls == RegClass::Gpr32 &&
                  src.mem.base.index == 4) ||
                 (src.mem.has_index &&
                  src.mem.index.cls == RegClass::Gpr32 &&
                  src.mem.index.index == 4))) {
                return 0;
            }
            if (has_alias) {
                if (src.kind == OperandKind::Reg &&
                    (src.reg.cls == RegClass::Gpr32 ||
                     src.reg.cls == RegClass::Gpr16) &&
                    src.reg.index == alias_reg) {
                    return 0;
                }
                if (src.kind == OperandKind::Mem &&
                    ((src.mem.has_base && src.mem.base.cls == RegClass::Gpr32 &&
                      src.mem.base.index == alias_reg) ||
                     (src.mem.has_index &&
                      src.mem.index.cls == RegClass::Gpr32 &&
                      src.mem.index.index == alias_reg))) {
                    return 0;
                }
            }
            stack_adj += 4;
            continue;
        }
        if ((d.gpr_write_mask & gpr_bit(4)) != 0) return 0;
        for (u8 k = 0; k < d.operand_count; ++k) {
            const Operand& op = d.operands[k];
            if (op.kind == OperandKind::Reg) {
                if ((op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16) &&
                    op.reg.index == 4) {
                    return 0;
                }
                if (has_alias &&
                    (op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16 ||
                     op.reg.cls == RegClass::Gpr8) &&
                    op.reg.index == alias_reg) {
                    return 0;
                }
                continue;
            }
            if (op.kind != OperandKind::Mem) continue;
            const MemOperand& mem = op.mem;
            const bool base_esp =
                mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == 4;
            const bool index_esp =
                mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == 4;
            const bool base_alias =
                has_alias && mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                mem.base.index == alias_reg;
            const bool index_alias =
                has_alias && mem.has_index &&
                mem.index.cls == RegClass::Gpr32 &&
                mem.index.index == alias_reg;
            if (!base_esp && !index_esp && !base_alias && !index_alias) continue;
            if (index_esp || index_alias || mem.has_index ||
                mem.address_width_bits != 32) {
                return 0;
            }
            if (d.seg_override != SegOverride::None ||
                is_fsgs_segment(mem.segment)) {
                return 0;
            }
            if (!op.write || op.read || d.lock || d.rep != 0) return 0;
            const bool x87_store =
                find_x87_desc(d.mnemonic) != nullptr;
            if (!(op.width_bits == 32 ||
                  (op.width_bits == 64 && x87_store))) {
                return 0;
            }
            if ((mem.disp % 4) != 0) return 0;
            const std::int64_t base_adj =
                base_alias ? alias_stack_adj : stack_adj;
            const std::int64_t relative = mem.disp - base_adj;
            if (relative < 0 || relative >= raw) return 0;
            if ((relative % 4) != 0) return 0;
            const std::size_t q =
                static_cast<std::size_t>(relative / 4);
            if (q >= slots) return 0;
            if (op.width_bits == 32) {
                written[q] = true;
            } else {
                if (q + 1 >= slots) return 0;
                written[q] = true;
                written[q + 1] = true;
            }
        }
    }
    if (!found_call) return 0;
    if (has_alias) {
        bool overwritten = false;
        for (std::size_t k = call_index + 1; k < blocks_[block].end; ++k) {
            const DecodedInsn& post = insns_[k];
            if ((post.gpr_read_mask & gpr_bit(alias_reg)) != 0) {
                return 0;
            }
            if ((post.gpr_write_mask & gpr_bit(alias_reg)) != 0) {
                overwritten = true;
                break;
            }
        }
        const bool caller_saved = (alias_reg == 0 || alias_reg == 1 || alias_reg == 2);
        if (!overwritten && !caller_saved) return 0;
    }
    for (const bool slot : written) {
        if (!slot) return 0;
    }
    return slots;
}

void Lowerer::structural_analysis() {
    states_.assign(insns_.size(), InsnState{});
    dynamic_frame_probe_ea_ = 0;
    uses_dyn_alloca_16_ = false;
    for (const DecodedInsn& insn : insns_) {
        if (insn.op != Op::Call && insn.op != Op::Jmp) continue;
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            continue;
        }
        const guest_ea target = *insn.branch_target;
        if (target == kAllocaProbe8Ea) {
            dynamic_frame_probe_ea_ = insn.ea;
            break;
        }
        if (target == kAllocaProbe16Ea) {
            uses_dyn_alloca_16_ = true;
        }
    }
    const auto mark = [&](std::size_t index, bool clears_pending) {
        states_[index].structural = true;
        if (clears_pending) states_[index].clears_pending = true;
    };

    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op == Op::Nop || is_self_mov_noop_insn(insns_[i]) ||
            is_self_lea_noop_insn(insns_[i])) {
            mark(i, false);
            states_[i].structural_noop = true;
        }
    }

    // MSVC __SEH_prolog4 / __EH_prolog3* frame shapes. The helper (not this
    // function) performs the EBP frame setup, so the three-instruction entry
    // is the structural prologue; the matching epilogue helper call + ret[
    // imm] tail is structural too. [ebp-d] locals / frame_base() then work as
    // for EhEbp.
    bool helper_prologue_shape = false;
    if (frame_recognized() &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp) {
        if (is_eh_prolog3_entry(insns_, entry_index_)) {
            helper_prologue_shape = true;
            mark(entry_index_, false);
            mark(entry_index_ + 1, false);
            mark(entry_index_ + 2, true);
            for (std::size_t k = 0; k + 1 < insns_.size(); ++k) {
                if (is_eh_epilog3_tail(insns_, k)) mark(k, true);
            }
        } else if (is_seh_prolog4_entry(insns_, entry_index_)) {
            helper_prologue_shape = true;
            mark(entry_index_, false);
            mark(entry_index_ + 1, false);
            mark(entry_index_ + 2, true);
            for (std::size_t k = 0; k + 1 < insns_.size(); ++k) {
                if (is_seh_epilog4_tail(insns_, k)) mark(k, true);
            }
        }
    }

    // Narrow prologue/epilogue recognition, gated on the ABI frame kind.
    if (frame_recognized() && !helper_prologue_shape) {
        const abi::BodyFrameKind frame = in_.facts->frame;
        std::vector<std::size_t> candidate;
        std::set<u8> saved_regs;
        std::set<std::size_t> prologue_ecx;
        std::set<std::size_t> prologue_gs;
        std::set<std::size_t> prologue_gs_clear;
        bool gs_recognized = false;
        GsCookiePrologueShape gs_shape;
        std::vector<std::int32_t> gs_slots;
        bool has_seh_slot = false;
        std::int32_t seh_slot = 0;
        std::size_t i = entry_index_;
        bool ok = true;
        // EhEbp only: the recognized prologue candidate owns an SEH or GS
        // cookie structural slot (SEH registration pushes / lea+fs:[0] pair /
        // GS cookie triple). The dummy-pop skip below requires this slot.
        bool eh_structural_slot = false;
        if (frame == abi::BodyFrameKind::StandardEbp) {
            std::size_t fuzzy_setup = kNpos;
            if (in_.facts != nullptr && in_.facts->fuzzy_sp_aligned &&
                match_fuzzy_sp_prologue(insns_, entry_index_, &fuzzy_setup)) {
                fuzzy_sp_matched_ = true;
                fuzzy_sp_ebp_setup_idx_ = fuzzy_setup;
                for (std::size_t k = entry_index_; k <= fuzzy_setup; ++k) {
                    candidate.push_back(k);
                }
                saved_regs.insert(3);
                i = next_contiguous(fuzzy_setup);
            } else {
                const DecodedInsn& first = insns_[i];
                if (first.op == Op::Mov && first.operand_count == 2 &&
                    first.operands[0].kind == OperandKind::Reg &&
                    first.operands[1].kind == OperandKind::Reg &&
                    first.operands[0].reg.cls == RegClass::Gpr32 &&
                    first.operands[1].reg.cls == RegClass::Gpr32 &&
                    first.operands[0].reg.index == 7 &&
                    first.operands[1].reg.index == 7) {
                    candidate.push_back(i);
                    const std::size_t next = next_contiguous(i);
                    if (next == kNpos) {
                        ok = false;
                    } else {
                        i = next;
                    }
                }
                if (ok) {
                    u8 reg = 0;
                    if (i < insns_.size() && is_push_reg(insns_[i], &reg) &&
                        reg == 5) {
                        candidate.push_back(i);
                        const std::size_t next = next_contiguous(i);
                        if (next != kNpos && is_mov_ebp_esp(insns_[next])) {
                            candidate.push_back(next);
                            i = next_contiguous(next);
                        } else {
                            ok = false;
                        }
                    } else {
                        ok = false;
                    }
                }
            }
            // PR (prologue push ecx): only the run immediately following
            // `mov ebp, esp` may be the StandardEbp local-slot allocation.
            // It is structural only with fail-closed evidence: (a) an
            // EBP-relative access overlapping [ebp - 4*k, ebp), (b) a
            // following callee-saved prologue push, or (c) leave / mov
            // esp,ebp in the function. Without evidence the push stays an
            // ordinary pending push. Once accepted, the loop continues so
            // the following push ebx/esi/edi enter prologue_saved.
            bool at_prologue_head = true;
            std::int64_t esp_depth = 0;
            const u8 kSaveMask = static_cast<u8>(
                gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
            // Registers visibly written inside the entry straight-line
            // segment. A later `push r` of a written register is an argument
            // push, not the function's entry-value save push.
            u8 prologue_written = 0;
            for (const std::size_t index : candidate) {
                if (states_[index].structural_noop) continue;
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (insns_[index].gpr_write_mask & kSaveMask));
            }
            while (ok && i != kNpos && i < insns_.size()) {
                if (at_prologue_head) {
                    u8 ecx_reg = 0;
                    if (is_push_reg(insns_[i], &ecx_reg) && ecx_reg == 1) {
                        std::vector<std::size_t> run;
                        std::size_t j = i;
                        while (j != kNpos && j < insns_.size() &&
                               is_push_reg(insns_[j], &ecx_reg) &&
                               ecx_reg == 1) {
                            run.push_back(j);
                            j = next_contiguous(j);
                        }
                        bool evidenced = false;
                        for (std::size_t r = 0;
                             r < insns_.size() && !evidenced; ++r) {
                            const DecodedInsn& insn = insns_[r];
                            for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                                if (operand_overlaps_leading_ecx_slots(
                                        insn.operands[oi], run.size())) {
                                    evidenced = true;
                                    break;
                                }
                            }
                        }
                        if (!evidenced && j < insns_.size()) {
                            u8 next_reg = 0;
                            if (is_push_reg(insns_[j], &next_reg) &&
                                (next_reg == 3 || next_reg == 6 ||
                                 next_reg == 7)) {
                                evidenced = true;
                            }
                        }
                        if (!evidenced) {
                            for (const DecodedInsn& insn : insns_) {
                                if (insn.op == Op::Leave ||
                                    is_mov_esp_ebp(insn)) {
                                    evidenced = true;
                                    break;
                                }
                            }
                        }
                        if (evidenced) {
                            for (const std::size_t index : run) {
                                candidate.push_back(index);
                                prologue_ecx.insert(index);
                            }
                            esp_depth +=
                                4 * static_cast<std::int64_t>(run.size());
                            i = j;
                            at_prologue_head = false;
                            continue;
                        }
                    }
                }
                at_prologue_head = false;
                // MSVC /GS prologue triple: mark it structural and keep
                // scanning so the following callee-saved pushes still enter
                // prologue_saved.
                if (!gs_recognized && i + 2 < insns_.size() &&
                    insns_[i].ea + insns_[i].length == insns_[i + 1].ea &&
                    insns_[i + 1].ea + insns_[i + 1].length ==
                        insns_[i + 2].ea) {
                    GsCookiePrologueShape shape;
                    if (match_gs_cookie_prologue_shape(
                            insns_[i], insns_[i + 1], insns_[i + 2],
                            &shape)) {
                        candidate.push_back(i);
                        candidate.push_back(i + 1);
                        candidate.push_back(i + 2);
                        prologue_gs.insert(i);
                        prologue_gs.insert(i + 1);
                        prologue_gs.insert(i + 2);
                        if (shape.push_form) {
                            shape.slot = static_cast<std::int32_t>(
                                -(esp_depth + 4));
                            prologue_gs_clear.insert(i + 2);
                            esp_depth += 4;
                        }
                        gs_shape = shape;
                        gs_recognized = true;
                        gs_slots.push_back(shape.slot);
                        for (std::size_t k = 0; k < 3; ++k) {
                            if (states_[i + k].structural_noop) continue;
                            prologue_written = static_cast<u8>(
                                prologue_written |
                                (insns_[i + k].gpr_write_mask & kSaveMask));
                        }
                        i = next_contiguous(i + 2);
                        continue;
                    }
                }
                if (is_sub_add_esp_imm(insns_[i])) {
                    esp_depth += esp_imm_delta(insns_[i]);
                    if (esp_depth < 0) esp_depth = 0;
                    candidate.push_back(i);
                    i = next_contiguous(i);
                    continue;
                }
                if (insns_[i].op == Op::Mov && insns_[i].operand_count == 2 &&
                    insns_[i].operands[0].kind == OperandKind::Reg &&
                    insns_[i].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[i].operands[0].reg.index == 0 &&
                    insns_[i].operands[1].kind == OperandKind::Imm) {
                    const std::uint32_t probe_bytes =
                        static_cast<std::uint32_t>(
                            insns_[i].operands[1].imm);
                    std::size_t scan = next_contiguous(i);
                    bool found_probe = false;
                    while (scan != kNpos && scan < insns_.size()) {
                        const DecodedInsn& s = insns_[scan];
                        if (s.op == Op::Call && s.branch == BranchKind::Direct &&
                            s.branch_target &&
                            *s.branch_target == kAllocaProbeEa) {
                            found_probe = true;
                            break;
                        }
                        u8 s_reg = 0;
                        if ((s.op == Op::Push && is_push_reg(s, &s_reg) &&
                             (s_reg == 3 || s_reg == 6 || s_reg == 7)) ||
                            is_sub_add_esp_imm(s)) {
                            scan = next_contiguous(scan);
                            continue;
                        }
                        break;
                    }
                    if (found_probe) {
                        esp_depth += static_cast<std::int64_t>(probe_bytes);
                        candidate.push_back(i);
                        std::size_t cur = next_contiguous(i);
                        while (cur != scan) {
                            u8 s_reg = 0;
                            if (insns_[cur].op == Op::Push &&
                                is_push_reg(insns_[cur], &s_reg) &&
                                (prologue_written & gpr_bit(s_reg)) == 0) {
                                esp_depth += 4;
                                saved_regs.insert(s_reg);
                                candidate.push_back(cur);
                            } else if (is_sub_add_esp_imm(insns_[cur])) {
                                esp_depth += esp_imm_delta(insns_[cur]);
                                if (esp_depth < 0) esp_depth = 0;
                                candidate.push_back(cur);
                            }
                            cur = next_contiguous(cur);
                        }
                        candidate.push_back(scan);
                        i = next_contiguous(scan);
                        continue;
                    }
                }
                u8 reg = 0;
                if (is_push_reg(insns_[i], &reg) &&
                    (reg == 3 || reg == 6 || reg == 7)) {
                    esp_depth += 4;
                    if ((prologue_written & gpr_bit(reg)) == 0) {
                        candidate.push_back(i);
                        saved_regs.insert(reg);
                    }
                    i = next_contiguous(i);
                    continue;
                }
                // Ordinary straight-line instructions (loads, moves,
                // arithmetic, ...) between the frame setup and the first
                // branch / call / stack instruction do not end the prologue
                // segment. Continue scanning to the first terminator while
                // tracking callee-saved writes and refusing any stack or
                // frame-pointer modification.
                const DecodedInsn& prologue_insn = insns_[i];
                if (prologue_insn.op == Op::Push ||
                    prologue_insn.op == Op::Pop ||
                    prologue_insn.op == Op::Leave ||
                    prologue_insn.op == Op::Ret ||
                    prologue_insn.op == Op::Unclassified ||
                    prologue_insn.flow != FlowClass::None ||
                    is_unmodeled_stack_effect(prologue_insn) ||
                    (prologue_insn.gpr_write_mask &
                     (gpr_bit(4) | gpr_bit(5))) != 0) {
                    break;
                }
                if (states_[i].structural_noop) {
                    i = next_contiguous(i);
                    continue;
                }
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (prologue_insn.gpr_write_mask & kSaveMask));
                i = next_contiguous(i);
                continue;
            }
        } else if (frame == abi::BodyFrameKind::EhEbp) {
            u8 reg = 0;
            if (i < insns_.size() && is_push_reg(insns_[i], &reg) &&
                reg == 5) {
                candidate.push_back(i);
                const std::size_t next = next_contiguous(i);
                if (next != kNpos && is_mov_ebp_esp(insns_[next])) {
                    candidate.push_back(next);
                    i = next_contiguous(next);
                } else {
                    ok = false;
                }
            } else {
                ok = false;
            }
            if (ok) {
                u64 minus_one = 0;
                u8 fs_reg = 0;
                if (i == kNpos || i + 3 >= insns_.size() ||
                    !is_push_imm(insns_[i], &minus_one) ||
                    minus_one != 0xFFFFFFFFull ||
                    !is_push_imm(insns_[i + 1], nullptr) ||
                    !is_fs0_read(insns_[i + 2]) ||
                    insns_[i + 2].operands[0].reg.index == 4 ||
                    insns_[i + 2].operands[0].reg.index == 5 ||
                    !is_push_reg(insns_[i + 3], &fs_reg) ||
                    fs_reg != insns_[i + 2].operands[0].reg.index) {
                    ok = false;
                } else {
                    for (std::size_t k = 0; k < 4; ++k) {
                        candidate.push_back(i + k);
                    }
                    // push -1; push handler; mov r,fs:[0]; push r
                    eh_structural_slot = true;
                    i = next_contiguous(i + 3);
                }
            }
            std::int64_t esp_depth = ok ? 12 : 0;
            const u8 kSaveMask = static_cast<u8>(
                gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
            u8 prologue_written = 0;
            for (const std::size_t index : candidate) {
                if (states_[index].structural_noop) continue;
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (insns_[index].gpr_write_mask & kSaveMask));
            }
            while (ok && i != kNpos && i < insns_.size()) {
                if (is_sub_add_esp_imm(insns_[i])) {
                    esp_depth += esp_imm_delta(insns_[i]);
                    if (esp_depth < 0) esp_depth = 0;
                    candidate.push_back(i);
                    i = next_contiguous(i);
                    continue;
                }
                if (insns_[i].op == Op::Mov && insns_[i].operand_count == 2 &&
                    insns_[i].operands[0].kind == OperandKind::Reg &&
                    insns_[i].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[i].operands[0].reg.index == 0 &&
                    insns_[i].operands[1].kind == OperandKind::Imm) {
                    const std::uint32_t probe_bytes =
                        static_cast<std::uint32_t>(
                            insns_[i].operands[1].imm);
                    std::size_t scan = next_contiguous(i);
                    bool found_probe = false;
                    while (scan != kNpos && scan < insns_.size()) {
                        const DecodedInsn& s = insns_[scan];
                        if (s.op == Op::Call && s.branch == BranchKind::Direct &&
                            s.branch_target &&
                            *s.branch_target == kAllocaProbeEa) {
                            found_probe = true;
                            break;
                        }
                        u8 s_reg = 0;
                        if ((s.op == Op::Push && is_push_reg(s, &s_reg) &&
                             (s_reg == 3 || s_reg == 6 || s_reg == 7)) ||
                            is_sub_add_esp_imm(s)) {
                            scan = next_contiguous(scan);
                            continue;
                        }
                        break;
                    }
                    if (found_probe) {
                        esp_depth += static_cast<std::int64_t>(probe_bytes);
                        candidate.push_back(i);
                        std::size_t cur = next_contiguous(i);
                        while (cur != scan) {
                            u8 s_reg = 0;
                            if (insns_[cur].op == Op::Push &&
                                is_push_reg(insns_[cur], &s_reg) &&
                                (prologue_written & gpr_bit(s_reg)) == 0) {
                                esp_depth += 4;
                                saved_regs.insert(s_reg);
                                candidate.push_back(cur);
                            } else if (is_sub_add_esp_imm(insns_[cur])) {
                                esp_depth += esp_imm_delta(insns_[cur]);
                                if (esp_depth < 0) esp_depth = 0;
                                candidate.push_back(cur);
                            }
                            cur = next_contiguous(cur);
                        }
                        candidate.push_back(scan);
                        i = next_contiguous(scan);
                        continue;
                    }
                }
                if (is_disp_below_zero(insns_[i])) {
                    const std::size_t next = next_contiguous(i);
                    u8 write_reg = 0;
                    if (next != kNpos &&
                        is_fs0_write(insns_[next], &write_reg) &&
                        write_reg == insns_[i].operands[0].reg.index) {
                        candidate.push_back(i);
                        candidate.push_back(next);
                        // SEH node registration slot: lea r,[ebp-neg]; mov
                        // fs:[0], r.
                        eh_structural_slot = true;
                        has_seh_slot = true;
                        seh_slot =
                            static_cast<std::int32_t>(
                                insns_[i].operands[1].mem.disp);
                        std::size_t after_seh = next_contiguous(next);
                        if (after_seh != kNpos && after_seh < insns_.size() &&
                            insns_[after_seh].op == Op::Mov &&
                            insns_[after_seh].operand_count == 2 &&
                            insns_[after_seh].operands[0].kind ==
                                OperandKind::Reg &&
                            insns_[after_seh].operands[0].reg.cls ==
                                RegClass::Gpr32 &&
                            insns_[after_seh].operands[0].reg.index == 0 &&
                            insns_[after_seh].operands[1].kind ==
                                OperandKind::Imm) {
                            const std::uint32_t probe_bytes =
                                static_cast<std::uint32_t>(
                                    insns_[after_seh].operands[1].imm);
                            std::size_t scan = next_contiguous(after_seh);
                            bool found_probe = false;
                            while (scan != kNpos && scan < insns_.size()) {
                                const DecodedInsn& s = insns_[scan];
                                if (s.op == Op::Call &&
                                    s.branch == BranchKind::Direct &&
                                    s.branch_target &&
                                    *s.branch_target == kAllocaProbeEa) {
                                    found_probe = true;
                                    break;
                                }
                                u8 s_reg = 0;
                                if ((s.op == Op::Push &&
                                     is_push_reg(s, &s_reg) &&
                                     (s_reg == 3 || s_reg == 6 ||
                                      s_reg == 7)) ||
                                    is_sub_add_esp_imm(s)) {
                                    scan = next_contiguous(scan);
                                    continue;
                                }
                                break;
                            }
                            if (found_probe) {
                                esp_depth +=
                                    static_cast<std::int64_t>(probe_bytes);
                                candidate.push_back(after_seh);
                                std::size_t cur = next_contiguous(after_seh);
                                while (cur != scan) {
                                    u8 s_reg = 0;
                                    if (insns_[cur].op == Op::Push &&
                                        is_push_reg(insns_[cur], &s_reg) &&
                                        (prologue_written & gpr_bit(s_reg)) ==
                                            0) {
                                        esp_depth += 4;
                                        saved_regs.insert(s_reg);
                                        candidate.push_back(cur);
                                    } else if (is_sub_add_esp_imm(
                                                   insns_[cur])) {
                                        esp_depth +=
                                            esp_imm_delta(insns_[cur]);
                                        if (esp_depth < 0) esp_depth = 0;
                                        candidate.push_back(cur);
                                    }
                                    cur = next_contiguous(cur);
                                }
                                candidate.push_back(scan);
                            }
                        }
                        break;
                    }
                    ok = false;
                    break;
                }
                if (is_push_reg(insns_[i], &reg) && reg != 4 && reg != 5) {
                    const bool is_save =
                        reg == 3 || reg == 6 || reg == 7;
                    if (!is_save ||
                        (prologue_written & gpr_bit(reg)) == 0) {
                        if (gs_recognized && !gs_shape.push_form &&
                            reg == gs_shape.reg && !is_save) {
                            const std::int32_t copy_slot =
                                static_cast<std::int32_t>(-(esp_depth + 4));
                            if (std::find(gs_slots.begin(), gs_slots.end(),
                                          copy_slot) == gs_slots.end()) {
                                gs_slots.push_back(copy_slot);
                            }
                        }
                        esp_depth += 4;
                        candidate.push_back(i);
                        if (is_save) saved_regs.insert(reg);
                    } else {
                        esp_depth += 4;
                    }
                    i = next_contiguous(i);
                    continue;
                }
                if (i + 2 < insns_.size()) {
                    GsCookiePrologueShape shape;
                    if (insns_[i].ea + insns_[i].length ==
                            insns_[i + 1].ea &&
                        insns_[i + 1].ea + insns_[i + 1].length ==
                            insns_[i + 2].ea &&
                        match_gs_cookie_prologue_shape(
                            insns_[i], insns_[i + 1], insns_[i + 2],
                            &shape)) {
                        candidate.push_back(i);
                        candidate.push_back(i + 1);
                        candidate.push_back(i + 2);
                        prologue_gs.insert(i);
                        prologue_gs.insert(i + 1);
                        prologue_gs.insert(i + 2);
                        if (shape.push_form) {
                            shape.slot = static_cast<std::int32_t>(
                                -(esp_depth + 4));
                            prologue_gs_clear.insert(i + 2);
                            esp_depth += 4;
                        }
                        gs_shape = shape;
                        gs_recognized = true;
                        gs_slots.push_back(shape.slot);
                        for (std::size_t k = 0; k < 3; ++k) {
                            if (states_[i + k].structural_noop) continue;
                            prologue_written = static_cast<u8>(
                                prologue_written |
                                (insns_[i + k].gpr_write_mask & kSaveMask));
                        }
                        // GS cookie / saved-slot structural triple.
                        eh_structural_slot = true;
                        i = next_contiguous(i + 2);
                        continue;
                    }
                }
                const DecodedInsn& prologue_insn = insns_[i];
                if (prologue_insn.op == Op::Push ||
                    prologue_insn.op == Op::Pop ||
                    prologue_insn.op == Op::Leave ||
                    prologue_insn.op == Op::Ret ||
                    prologue_insn.op == Op::Unclassified ||
                    prologue_insn.flow != FlowClass::None ||
                    is_unmodeled_stack_effect(prologue_insn) ||
                    (prologue_insn.gpr_write_mask &
                     (gpr_bit(4) | gpr_bit(5))) != 0) {
                    break;
                }
                if (states_[i].structural_noop) {
                    i = next_contiguous(i);
                    continue;
                }
                prologue_written = static_cast<u8>(
                    prologue_written |
                    (prologue_insn.gpr_write_mask & kSaveMask));
                i = next_contiguous(i);
                continue;
            }
        } else {
            ok = false;
        }
        if (!ok) {
            saved_regs.clear();
            gs_recognized = false;
        }

        struct GsEpilogueMatch {
            std::size_t mov = kNpos;
            std::size_t xor_index = kNpos;
            std::size_t call = kNpos;
            bool alias = false;
        };
        std::vector<GsEpilogueMatch> gs_matches;
        bool gs_keep = false;
        if (ok && gs_recognized) {
            const auto gs_slot_ok = [&](std::int64_t disp) {
                for (const std::int32_t slot : gs_slots) {
                    if (disp == static_cast<std::int64_t>(slot)) return true;
                }
                return false;
            };
            const auto is_ecx_mov_from_slot = [&](const DecodedInsn& d) {
                if (d.op != Op::Mov || d.operand_count != 2 || d.lock ||
                    d.rep != 0 || d.seg_override != SegOverride::None ||
                    d.flow != FlowClass::None) {
                    return false;
                }
                const Operand& dst = d.operands[0];
                const Operand& src = d.operands[1];
                if (dst.kind != OperandKind::Reg ||
                    dst.reg.cls != RegClass::Gpr32 || dst.reg.index != 1 ||
                    dst.width_bits != 32 || !dst.write || dst.read) {
                    return false;
                }
                if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
                    src.mem.address_width_bits != 32 ||
                    !src.mem.has_base || !src.mem.has_disp ||
                    src.mem.base.cls != RegClass::Gpr32 ||
                    src.mem.base.index != 5 || src.mem.has_index ||
                    is_fsgs_segment(src.mem.segment) ||
                    src.mem.disp >= 0) {
                    return false;
                }
                return gs_slot_ok(src.mem.disp);
            };
            const auto is_xor_ecx_ebp = [&](const DecodedInsn& d) {
                return d.op == Op::Xor && d.operand_count == 2 && !d.lock &&
                       d.rep == 0 &&
                       d.seg_override == SegOverride::None &&
                       d.flow == FlowClass::None &&
                       is_gpr32_reg(d.operands[0], 1) &&
                       is_gpr32_reg(d.operands[1], 5);
            };
            const auto is_gs_interlude = [&](const DecodedInsn& d) {
                if (d.op == Op::Pop) {
                    if (d.operand_count != 1) return false;
                    const Operand& o = d.operands[0];
                    if (o.kind != OperandKind::Reg ||
                        o.reg.cls != RegClass::Gpr32) {
                        return false;
                    }
                    const u8 r = o.reg.index;
                    return r == 3 || r == 6 || r == 7;
                }
                return is_epilogue_interlude(d);
            };
            const auto match_ebp = [&](std::size_t call_index,
                                       GsEpilogueMatch* out) {
                const DecodedInsn& call = insns_[call_index];
                if (call.op != Op::Call ||
                    call.flow != FlowClass::Call ||
                    call.branch != BranchKind::Direct ||
                    !call.branch_target.has_value()) {
                    return false;
                }
                std::size_t cursor = call_index;
                std::size_t xor_index = kNpos;
                while (cursor > 0) {
                    const std::size_t p = cursor - 1;
                    if (block_of_insn(p) != block_of_insn(call_index)) break;
                    if (insns_[p].ea + insns_[p].length !=
                        insns_[cursor].ea) {
                        break;
                    }
                    if (is_xor_ecx_ebp(insns_[p])) {
                        xor_index = p;
                        break;
                    }
                    if (!is_gs_interlude(insns_[p])) break;
                    // The cookie check value in ECX must not be clobbered
                    // between the xor and the helper call.
                    if (!is_epilogue_noop(insns_[p]) &&
                        (insns_[p].gpr_write_mask & gpr_bit(1)) != 0) {
                        return false;
                    }
                    cursor = p;
                }
                if (xor_index == kNpos) return false;
                cursor = xor_index;
                std::size_t mov_index = kNpos;
                while (cursor > 0) {
                    const std::size_t p = cursor - 1;
                    if (block_of_insn(p) != block_of_insn(call_index)) break;
                    if (insns_[p].ea + insns_[p].length !=
                        insns_[cursor].ea) {
                        break;
                    }
                    if (is_ecx_mov_from_slot(insns_[p])) {
                        mov_index = p;
                        break;
                    }
                    if (!is_gs_interlude(insns_[p])) break;
                    // The loaded cookie value in ECX must survive from the
                    // mov to the xor.
                    if (!is_epilogue_noop(insns_[p]) &&
                        (insns_[p].gpr_write_mask & gpr_bit(1)) != 0) {
                        return false;
                    }
                    cursor = p;
                }
                if (mov_index == kNpos) return false;
                out->mov = mov_index;
                out->xor_index = xor_index;
                out->call = call_index;
                out->alias = false;
                return true;
            };
            const auto match_alias = [&](std::size_t call_index,
                                         GsEpilogueMatch* out) {
                if (!has_seh_slot || call_index < 2) return false;
                const DecodedInsn& call = insns_[call_index];
                if (call.op != Op::Call ||
                    call.flow != FlowClass::Call ||
                    call.branch != BranchKind::Direct ||
                    !call.branch_target.has_value()) {
                    return false;
                }
                const std::size_t x_i = call_index - 1;
                const std::size_t m_i = call_index - 2;
                if (insns_[m_i].ea + insns_[m_i].length != insns_[x_i].ea ||
                    insns_[x_i].ea + insns_[x_i].length != call.ea ||
                    block_of_insn(m_i) != block_of_insn(call_index) ||
                    block_of_insn(x_i) != block_of_insn(call_index)) {
                    return false;
                }
                const DecodedInsn& x = insns_[x_i];
                if (x.op != Op::Xor || x.operand_count != 2 || x.lock ||
                    x.rep != 0 ||
                    x.seg_override != SegOverride::None ||
                    x.flow != FlowClass::None ||
                    !is_gpr32_reg(x.operands[0], 1) ||
                    x.operands[1].kind != OperandKind::Reg ||
                    x.operands[1].reg.cls != RegClass::Gpr32 ||
                    x.operands[1].width_bits != 32) {
                    return false;
                }
                const u8 key = x.operands[1].reg.index;
                if (key == 1 || key == 4 || key == 5) return false;
                const DecodedInsn& m = insns_[m_i];
                if (m.op != Op::Mov || m.operand_count != 2 || m.lock ||
                    m.rep != 0 ||
                    m.seg_override != SegOverride::None ||
                    m.flow != FlowClass::None ||
                    !is_gpr32_reg(m.operands[0], 1) ||
                    !m.operands[0].write || m.operands[0].read) {
                    return false;
                }
                const Operand& src = m.operands[1];
                if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
                    src.mem.address_width_bits != 32 ||
                    !src.mem.has_base || !src.mem.has_disp ||
                    src.mem.base.cls != RegClass::Gpr32 ||
                    src.mem.has_index || is_fsgs_segment(src.mem.segment)) {
                    return false;
                }
                const u8 base = src.mem.base.index;
                if (base == 1 || base == 4 || base == 5) return false;
                if (!gs_slot_ok(static_cast<std::int64_t>(seh_slot) +
                                src.mem.disp)) {
                    return false;
                }
                // The key register must be `lea key, [base + (-seh_slot)]`
                // (the EBP value reconstructed from the SEH frame pointer),
                // and base must come from the establisher-frame stack slot.
                bool key_found = false;
                for (std::size_t k = m_i; k-- > 0;) {
                    if (block_of_insn(k) != block_of_insn(call_index)) break;
                    const DecodedInsn& d = insns_[k];
                    if (d.op == Op::Call) continue;
                    if ((d.gpr_write_mask & gpr_bit(key)) == 0) continue;
                    if (d.op == Op::Lea && d.operand_count == 2 &&
                        !d.lock && d.rep == 0 &&
                        d.seg_override == SegOverride::None &&
                        d.flow == FlowClass::None &&
                        is_gpr32_reg(d.operands[0], key) &&
                        d.operands[1].kind == OperandKind::Mem &&
                        d.operands[1].width_bits == 32 &&
                        d.operands[1].mem.address_width_bits == 32 &&
                        d.operands[1].mem.has_base &&
                        d.operands[1].mem.base.cls == RegClass::Gpr32 &&
                        d.operands[1].mem.base.index == base &&
                        !d.operands[1].mem.has_index &&
                        d.operands[1].mem.has_disp &&
                        d.operands[1].mem.disp ==
                            -static_cast<std::int64_t>(seh_slot)) {
                        key_found = true;
                    }
                    break;
                }
                if (!key_found) return false;
                bool base_found = false;
                for (std::size_t k = m_i; k-- > 0;) {
                    if (block_of_insn(k) != block_of_insn(call_index)) break;
                    const DecodedInsn& d = insns_[k];
                    if (d.op == Op::Call) continue;
                    if ((d.gpr_write_mask & gpr_bit(base)) == 0) continue;
                    if (d.op == Op::Mov && d.operand_count == 2 &&
                        !d.lock && d.rep == 0 &&
                        d.seg_override == SegOverride::None &&
                        d.flow == FlowClass::None &&
                        is_gpr32_reg(d.operands[0], base) &&
                        d.operands[1].kind == OperandKind::Mem &&
                        d.operands[1].width_bits == 32 &&
                        d.operands[1].mem.address_width_bits == 32 &&
                        d.operands[1].mem.has_base &&
                        d.operands[1].mem.base.cls == RegClass::Gpr32 &&
                        d.operands[1].mem.base.index == 4 &&
                        !d.operands[1].mem.has_index) {
                        base_found = true;
                    }
                    break;
                }
                if (!base_found) return false;
                out->mov = m_i;
                out->xor_index = x_i;
                out->call = call_index;
                out->alias = true;
                return true;
            };

            std::set<std::size_t> gs_call_set;
            for (std::size_t k = 0; k < insns_.size(); ++k) {
                if (insns_[k].op != Op::Call) continue;
                GsEpilogueMatch match;
                if (match_ebp(k, &match) || match_alias(k, &match)) {
                    gs_matches.push_back(match);
                    gs_call_set.insert(k);
                }
            }
            std::set<guest_ea> helper_targets;
            for (const GsEpilogueMatch& match : gs_matches) {
                helper_targets.insert(*insns_[match.call].branch_target);
            }
            // A function may carry a prologue cookie without any check
            // (the cookie slot is then simply dead). That case stays
            // structural; only a call to the cookie helper that is not
            // covered by a recognized shape fails closed.
            bool covered = true;
            for (std::size_t k = 0; k < insns_.size() && covered; ++k) {
                const DecodedInsn& d = insns_[k];
                if (d.op != Op::Call ||
                    d.branch != BranchKind::Direct ||
                    !d.branch_target.has_value()) {
                    continue;
                }
                if (helper_targets.count(*d.branch_target) != 0 &&
                    gs_call_set.count(k) == 0) {
                    covered = false;
                }
            }
            bool slot_safe = covered;
            for (std::size_t k = 0; k < insns_.size() && slot_safe; ++k) {
                if (prologue_gs.count(k) != 0) continue;
                bool epilogue_mov = false;
                for (const GsEpilogueMatch& match : gs_matches) {
                    if (!match.alias && match.mov == k) {
                        epilogue_mov = true;
                        break;
                    }
                }
                if (epilogue_mov) continue;
                const DecodedInsn& d = insns_[k];
                for (u8 oi = 0; oi < d.operand_count && slot_safe; ++oi) {
                    for (const std::int32_t slot : gs_slots) {
                        if (operand_overlaps_ebp_cookie_slot(
                                d.operands[oi], slot)) {
                            slot_safe = false;
                            break;
                        }
                    }
                }
            }
            gs_keep = slot_safe;
        }

        if (ok) {
            for (const std::size_t index : candidate) {
                if (prologue_gs.count(index) != 0 && !gs_keep) continue;
                const bool in_fuzzy_setup =
                    fuzzy_sp_aligned() && fuzzy_sp_ebp_setup_idx_ != kNpos &&
                    index <= fuzzy_sp_ebp_setup_idx_;
                mark(index,
                     !in_fuzzy_setup &&
                         (is_sub_add_esp_imm(insns_[index]) ||
                          prologue_ecx.count(index) != 0 ||
                          prologue_gs_clear.count(index) != 0));
                states_[index].prologue = true;
            }
        }
        if (gs_keep) {
            for (const GsEpilogueMatch& match : gs_matches) {
                mark(match.mov, false);
                mark(match.xor_index, false);
                mark(match.call, true);
            }
        }
        std::set<u8> prologue_saved = saved_regs;
        for (std::size_t r = 0; r < insns_.size(); ++r) {
            const bool is_ret = insns_[r].op == Op::Ret;
            bool tail_jump = false;
            if (insns_[r].flow == FlowClass::Jump) {
                if (insns_[r].branch != BranchKind::Direct ||
                    !insns_[r].branch_target ||
                    index_by_ea_.find(*insns_[r].branch_target) ==
                        index_by_ea_.end()) {
                    tail_jump = true;
                }
            }
            if (!is_ret && !tail_jump) continue;
            std::size_t current = r;
            std::size_t j = r;
            // S2 (pop_without_push): only a Ret tail may step over the
            // bounded, whitelisted epilogue interludes below. The interludes
            // stay non-structural and are lowered normally; only the
            // prologue-saved pops are skipped. `interlude_live` is the set of
            // registers whose value (if restored by a pop) would be read by
            // a later interlude; writes between the read and the pop kill
            // the dependency (e.g. the cookie check rewrites ECX).
            std::size_t interlude_steps = 0;
            u8 interlude_live = 0;
            // Callee-saved registers already restored by an epilogue pop
            // seen later in forward order (already walked over backwards).
            u8 restored_save_mask = 0;
            bool current_interlude = false;
            bool saw_frame_epilogue = false;
            while (j > 0) {
                if (is_ret && saw_frame_epilogue) {
                    const std::size_t cur_block = block_of_insn(current);
                    if (cur_block != kNpos && cur_block < blocks_.size() &&
                        current == blocks_[cur_block].begin &&
                        block_preds_[cur_block].size() == 2) {
                        const u8 kCalleeSaveMask = static_cast<u8>(
                            gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
                        std::size_t pred_branch = kNpos;
                        std::size_t pred_then = kNpos;
                        for (int idx = 0; idx < 2; ++idx) {
                            const std::size_t p =
                                block_preds_[cur_block][idx];
                            const std::size_t t =
                                block_preds_[cur_block][1 - idx];
                            if (p >= blocks_.size() || t >= blocks_.size()) {
                                continue;
                            }
                            if (blocks_[p].end <= blocks_[p].begin ||
                                blocks_[p].succ.size() != 2) {
                                continue;
                            }
                            const std::size_t jcc_idx = blocks_[p].end - 1;
                            const DecodedInsn& jcc = insns_[jcc_idx];
                            if (jcc.op != Op::Jcc || !jcc.branch_target ||
                                *jcc.branch_target !=
                                    blocks_[cur_block].start) {
                                continue;
                            }
                            if (fallthrough_block(p) != t) continue;
                            if (block_preds_[t].size() != 1 ||
                                block_preds_[t][0] != p ||
                                blocks_[t].succ.size() != 1 ||
                                blocks_[t].succ[0] != cur_block) {
                                continue;
                            }
                            pred_branch = p;
                            pred_then = t;
                            break;
                        }
                        if (pred_branch != kNpos && pred_then != kNpos) {
                            const std::size_t jcc_idx =
                                blocks_[pred_branch].end - 1;
                            const std::size_t t_start =
                                blocks_[pred_then].begin;
                            const std::size_t t_end = blocks_[pred_then].end;
                            const std::size_t t_len = t_end - t_start;
                            bool diamond_ok =
                                t_len > 0 &&
                                jcc_idx > blocks_[pred_branch].begin &&
                                interlude_steps + t_len + 2 <=
                                    kMaxEpilogueInterludes;
                            if (diamond_ok) {
                                const DecodedInsn& flag_insn =
                                    insns_[jcc_idx - 1];
                                const DecodedInsn& jcc_insn = insns_[jcc_idx];
                                if (flag_insn.ea + flag_insn.length !=
                                        jcc_insn.ea ||
                                    (flag_insn.op != Op::Test &&
                                     flag_insn.op != Op::Cmp) ||
                                    !is_stack_neutral_interlude(flag_insn) ||
                                    ((flag_insn.gpr_write_mask &
                                      kCalleeSaveMask) &
                                     ~restored_save_mask) != 0) {
                                    diamond_ok = false;
                                }
                            }
                            if (diamond_ok) {
                                for (std::size_t k = t_start; k < t_end; ++k) {
                                    const DecodedInsn& tins = insns_[k];
                                    if (!is_stack_neutral_interlude(tins)) {
                                        diamond_ok = false;
                                        break;
                                    }
                                    if (!is_epilogue_noop(tins) &&
                                        ((tins.gpr_write_mask &
                                          kCalleeSaveMask) &
                                         ~restored_save_mask) != 0) {
                                        diamond_ok = false;
                                        break;
                                    }
                                }
                            }
                            if (diamond_ok) {
                                // Propagate liveness backwards over both arms
                                // of `if (cond) { T; } B` and then over
                                // `test/cmp; jcc` so no pop in P clobbers a
                                // register read in T, B, or the branch test.
                                u8 live_through_t = interlude_live;
                                for (std::size_t k = t_end; k-- > t_start;) {
                                    const DecodedInsn& tins = insns_[k];
                                    if (!is_epilogue_noop(tins)) {
                                        live_through_t = static_cast<u8>(
                                            (live_through_t &
                                             ~tins.gpr_write_mask) |
                                            tins.gpr_read_mask);
                                    }
                                }
                                u8 new_live = static_cast<u8>(
                                    interlude_live | live_through_t);
                                const DecodedInsn& jcc_insn = insns_[jcc_idx];
                                new_live = static_cast<u8>(
                                    (new_live & ~jcc_insn.gpr_write_mask) |
                                    jcc_insn.gpr_read_mask);
                                const std::size_t flag_idx = jcc_idx - 1;
                                const DecodedInsn& flag_insn = insns_[flag_idx];
                                new_live = static_cast<u8>(
                                    (new_live & ~flag_insn.gpr_write_mask) |
                                    flag_insn.gpr_read_mask);
                                interlude_live = new_live;
                                interlude_steps += t_len + 2;
                                current = flag_idx;
                                current_interlude = true;
                                j = flag_idx;
                                continue;
                            }
                        }
                    }
                }
                const std::size_t prev = j - 1;
                if (insns_[prev].ea + insns_[prev].length !=
                    insns_[current].ea) {
                    break;
                }
            const DecodedInsn& insn = insns_[prev];
            bool epilogue = false;
            if (insn.op == Op::Pop && insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Reg &&
                insn.operands[0].reg.cls == RegClass::Gpr32) {
                    const u8 reg = insn.operands[0].reg.index;
                    if ((reg == 5 || prologue_saved.count(reg) != 0) &&
                        (interlude_live & gpr_bit(reg)) == 0) {
                        epilogue = true;
                    }
                } else if (insn.op == Op::Leave) {
                    if (frame == abi::BodyFrameKind::StandardEbp ||
                        frame == abi::BodyFrameKind::EhEbp) {
                        epilogue = true;
                    }
                } else if (is_mov_esp_ebp(insn)) {
                    const bool next_ok =
                        current == r || current_interlude ||
                        (current < states_.size() &&
                         states_[current].structural);
                    if (next_ok &&
                        (frame == abi::BodyFrameKind::StandardEbp ||
                         frame == abi::BodyFrameKind::EhEbp)) {
                        epilogue = true;
                    }
                } else if (is_lea_esp_ebp_neg(insn)) {
                    const bool next_structural =
                        current < states_.size() &&
                        current < insns_.size() &&
                        states_[current].structural;
                    const bool next_epilogue_ok =
                        next_structural &&
                        (insns_[current].op == Op::Pop ||
                         insns_[current].op == Op::Leave ||
                         is_mov_esp_ebp(insns_[current]) ||
                         is_eh_epilog3_tail(insns_, current));
                    if (next_epilogue_ok &&
                        (frame == abi::BodyFrameKind::StandardEbp ||
                         frame == abi::BodyFrameKind::EhEbp)) {
                        epilogue = true;
                    }
                } else if (fuzzy_sp_aligned() && is_mov_esp_ebx(insn)) {
                    const bool next_ok =
                        current < insns_.size() &&
                        current < states_.size() &&
                        states_[current].structural &&
                        is_pop_ebx_exact(insns_[current]);
                    if (next_ok) {
                        epilogue = true;
                    }
                }
                // P1c (S1): EhEbp consecutive-epilogue dummy `pop ecx` after
                // the SEH restore `mov fs:[0], ecx`. Only a Ret-terminated
                // tail made entirely of already-recognized epilogue
                // instructions is eligible; tail jumps stay manual because
                // the callee may read ECX as `this`/an argument. This only
                // marks the pop structural (no save_pop assignment).
                if (!epilogue && is_ret &&
                    frame == abi::BodyFrameKind::EhEbp && ok &&
                    eh_structural_slot && prev > 0 &&
                    (interlude_live & gpr_bit(1)) == 0 &&
                    block_of_insn(prev) == block_of_insn(current) &&
                    block_of_insn(prev - 1) == block_of_insn(prev) &&
                    insn.op == Op::Pop && insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32 &&
                    insn.operands[0].reg.index == 1) {
                    const DecodedInsn& restore = insns_[prev - 1];
                    u8 write_reg = 0;
                    if (restore.ea + restore.length == insn.ea &&
                        is_fs0_write(restore, &write_reg) &&
                        write_reg == 1) {
                        epilogue = true;
                    }
                }
                if (!epilogue) {
                    bool skipped = false;
                    // Paired structural GS cookie check: the pre-pass already
                    // proved the shape and the cookie slot pairing. Each
                    // matched part is stepped over as an individual
                    // interlude so callee-save pops / harmless interludes
                    // that split the triple are still matched normally.
                    if (gs_keep) {
                        bool gs_part = false;
                        for (const GsEpilogueMatch& match : gs_matches) {
                            if (match.mov == prev ||
                                match.xor_index == prev ||
                                match.call == prev) {
                                gs_part = true;
                                break;
                            }
                        }
                        if (gs_part &&
                            block_of_insn(prev) ==
                                block_of_insn(current)) {
                            if (interlude_steps >=
                                kMaxEpilogueInterludes) {
                                break;
                            }
                            const DecodedInsn& part = insns_[prev];
                            interlude_live = static_cast<u8>(
                                (interlude_live &
                                 ~part.gpr_write_mask) |
                                part.gpr_read_mask);
                            ++interlude_steps;
                            current = prev;
                            current_interlude = true;
                            j = prev;
                            skipped = true;
                        }
                    }
                    if (!skipped) {
                    if (!is_ret) break;
                    // GS cookie check triple, in backwards order: the Call is
                    // the current `prev` and the Mov is two instructions
                    // earlier. The Call is only accepted as part of this
                    // exact triple.
                    if (prev >= 2 &&
                        is_gs_cookie_check(insns_[prev - 2],
                                           insns_[prev - 1], insns_[prev]) &&
                        insns_[prev - 2].ea + insns_[prev - 2].length ==
                            insns_[prev - 1].ea &&
                        insns_[prev - 1].ea + insns_[prev - 1].length ==
                            insns_[prev].ea &&
                        block_of_insn(prev - 2) == block_of_insn(prev) &&
                        block_of_insn(prev - 1) == block_of_insn(prev) &&
                        block_of_insn(prev) == block_of_insn(current)) {
                        if (interlude_steps + 3 > kMaxEpilogueInterludes) {
                            break;
                        }
                        for (std::size_t k = prev + 1; k-- > prev - 2;) {
                            const DecodedInsn& part = insns_[k];
                            interlude_live = static_cast<u8>(
                                (interlude_live & ~part.gpr_write_mask) |
                                part.gpr_read_mask);
                        }
                        interlude_steps += 3;
                        current = prev - 2;
                        current_interlude = true;
                        j = prev - 2;
                        skipped = true;
                    } else if (is_stack_neutral_interlude(insn)) {
                        const u8 kCalleeSaveMask = static_cast<u8>(
                            gpr_bit(3) | gpr_bit(6) | gpr_bit(7));
                        const u8 written =
                            static_cast<u8>(insn.gpr_write_mask &
                                            kCalleeSaveMask);
                        // A callee-saved register may only be written once
                        // its restore pop has already been matched later in
                        // forward order.
                        const bool noop = is_epilogue_noop(insn);
                        if (!noop &&
                            (written & ~restored_save_mask) != 0) {
                            break;
                        }
                        if (interlude_steps >= kMaxEpilogueInterludes) break;
                        if (block_of_insn(prev) != block_of_insn(current)) {
                            break;
                        }
                        if (!noop) {
                            interlude_live = static_cast<u8>(
                                (interlude_live & ~insn.gpr_write_mask) |
                                insn.gpr_read_mask);
                        }
                        ++interlude_steps;
                        current = prev;
                        current_interlude = true;
                        j = prev;
                        skipped = true;
                    }
                    }
                    if (!skipped) break;
                    continue;
                }
                if (insn.op == Op::Pop && insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32) {
                    const u8 reg = insn.operands[0].reg.index;
                    restored_save_mask = static_cast<u8>(
                        restored_save_mask | gpr_bit(reg));
                    if (reg == 5) {
                        saw_frame_epilogue = true;
                    }
                    if (reg == 3 || reg == 6 || reg == 7) {
                        states_[prev].save_pop = true;
                        states_[prev].save_pop_reg = reg;
                    }
                } else if (insn.op == Op::Leave || is_mov_esp_ebp(insn)) {
                    saw_frame_epilogue = true;
                }
                mark(prev, true);
                current = prev;
                current_interlude = false;
                j = prev;
            }
        }
    }

    // Any stack-pointer adjustment is structural and clears pending.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].prologue) continue;
        if (is_sub_add_esp_imm(insns_[i])) {
            mark(i, true);
        }
    }
    // Recognize out-argument reservations over the blanket clear. Only an
    // exact same-block write-then-call shape becomes a pending extension.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op != Op::Sub || !is_sub_add_esp_imm(insns_[i])) {
            continue;
        }
        const std::size_t slots = classify_arg_reserve(i);
        if (slots == 0) continue;
        states_[i].structural = true;
        states_[i].clears_pending = false;
        states_[i].reserve_slots = slots;
        const std::size_t block = block_of_insn(i);
        std::int64_t push_bytes = 0;
        bool has_alias = false;
        u8 alias_reg = 0;
        std::int64_t alias_push_bytes = 0;
        for (std::size_t j = i + 1;
             block != kNpos && block < blocks_.size() &&
             j < blocks_[block].end;
             ++j) {
            if (insns_[j].op == Op::Call) break;
            const DecodedInsn& dj = insns_[j];
            if (dj.op == Op::Mov && dj.operand_count == 2 && !dj.lock &&
                dj.rep == 0 && dj.seg_override == SegOverride::None &&
                dj.operands[0].kind == OperandKind::Reg &&
                dj.operands[0].reg.cls == RegClass::Gpr32 &&
                dj.operands[0].reg.index != 4 &&
                dj.operands[1].kind == OperandKind::Reg &&
                dj.operands[1].reg.cls == RegClass::Gpr32 &&
                dj.operands[1].reg.index == 4) {
                has_alias = true;
                alias_reg = dj.operands[0].reg.index;
                alias_push_bytes = push_bytes;
                mark(j, false);
                states_[j].structural_noop = true;
                continue;
            }
            states_[j].reserve_owner = i;
            states_[j].reserve_push_bytes = push_bytes;
            if (has_alias) {
                states_[j].has_reserve_alias = true;
                states_[j].reserve_alias_reg = alias_reg;
                states_[j].reserve_alias_push_bytes = alias_push_bytes;
            }
            if (insns_[j].op == Op::Push) push_bytes += 4;
        }
    }

    // Save/restore pairs of callee-saved registers (function-level stack
    // matching, across blocks and calls). Executed after the structural
    // frame handling so prologue/epilogue pushes/pops participate.
    mark_save_pairs();
    // F-class save-pair recovery: a token-stack proof over the remaining
    // non-structural callee-saved pushes/pops (delayed saves, branch saves,
    // frameless saves, caller-cleanup calls, ...). Runs after the existing
    // prologue/epilogue and mark_save_pairs() passes so it only handles what
    // those passes left unpaired.
    recover_save_pairs_by_token();
    // A proven non-entry callee-saved save push may reach several epilogues
    // (early returns and the shared tail). Pair every matching restore pop it
    // dominates: the push is already structural, so the restore is not part
    // of the pending argument stack either.
    mark_dominating_save_pops();
    pair_shrink_wrapped_callee_saves();

    // F1 (frame_register_read): EhEbp SEH saved-ESP store. Scan every decoded
    // instruction (the full function, including out-of-line chunks) and only
    // mark the store structural when the [ebp-0x10] byte range is written by
    // such stores and nothing else reads, computes the address of, or writes
    // any overlapping byte.
    if (frame_recognized() &&
        in_.facts->frame == abi::BodyFrameKind::EhEbp) {
        bool any_store = false;
        bool slot_write_only = true;
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            const DecodedInsn& insn = insns_[i];
            for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
                if (!operand_overlaps_eh_saved_esp_slot(
                        insn.operands[op_index])) {
                    continue;
                }
                if (op_index == 0 && is_eh_saved_esp_store(insn)) {
                    any_store = true;
                } else {
                    slot_write_only = false;
                }
            }
        }
        if (any_store && slot_write_only) {
            for (std::size_t i = 0; i < insns_.size(); ++i) {
                if (is_eh_saved_esp_store(insns_[i])) mark(i, false);
            }
        }
    }

    // After every structural marker (prologue, later sub/add esp, save pairs
    // and recovered save tokens), save the whole-function EBP depth P.
    compute_frame_depth();
}

bool Lowerer::register_written_before(std::size_t push_index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    const std::size_t push_block = block_of_insn(push_index);
    if (push_block == kNpos || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size()) {
        for (std::size_t j = 0; j < push_index; ++j) {
            if (states_[j].structural_noop) continue;
            if ((insns_[j].gpr_write_mask & bit) != 0) return true;
        }
        return false;
    }
    for (std::size_t j = blocks_[push_block].begin; j < push_index; ++j) {
        if (states_[j].structural_noop) continue;
        if ((insns_[j].gpr_write_mask & bit) != 0) return true;
    }
    if (push_block == entry_block_) return false;
    const std::size_t nb = blocks_.size();
    std::vector<u8> from_entry(nb, 0);
    std::vector<std::size_t> work;
    from_entry[entry_block_] = 1;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        if (b == push_block) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (s >= nb || !blocks_[s].reachable || from_entry[s]) continue;
            from_entry[s] = 1;
            work.push_back(s);
        }
    }
    if (!from_entry[push_block]) return true;
    std::vector<u8> seen(nb, 0);
    for (const std::size_t p : block_preds_[push_block]) {
        if (p < nb && p != push_block && from_entry[p] && !seen[p]) {
            seen[p] = 1;
            work.push_back(p);
        }
    }
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (std::size_t j = blocks_[b].begin; j < blocks_[b].end; ++j) {
            if (states_[j].structural_noop) continue;
            if ((insns_[j].gpr_write_mask & bit) != 0) return true;
        }
        for (const std::size_t p : block_preds_[b]) {
            if (p < nb && p != push_block && from_entry[p] && !seen[p]) {
                seen[p] = 1;
                work.push_back(p);
            }
        }
    }
    return false;
}

bool Lowerer::register_written_between(std::size_t push_index,
                                       std::size_t pop_index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = push_index + 1; j < pop_index; ++j) {
        if (states_[j].structural_noop) continue;
        if ((insns_[j].gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

long Lowerer::call_arg_estimate(std::size_t index) const {
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call) return 0;
    long typed_args = -1;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr) {
            u32 effect_words = 0;
            if (!target.abi->no_ret &&
                body_abi_stack_effect(*target.abi, &effect_words)) {
                if (target.abi->cleanup == abi::CleanupOwner::Callee) {
                    return static_cast<long>(effect_words);
                }
                if (target.abi->cleanup == abi::CleanupOwner::Caller) {
                    const std::size_t block = block_of_insn(index);
                    if (block != kNpos) {
                        for (std::size_t k = index + 1;
                             k < blocks_[block].end; ++k) {
                            std::size_t add_words = 0;
                            if (plain_add_esp_cleanup_delta(insns_[k],
                                                            &add_words) &&
                                add_words > 0) {
                                return 0;
                            }
                            if (insns_[k].op == Op::Call ||
                                insns_[k].op == Op::Push ||
                                insns_[k].op == Op::Pop ||
                                insns_[k].op == Op::Leave ||
                                is_sub_add_esp_imm(insns_[k]) ||
                                (insns_[k].gpr_write_mask & gpr_bit(4)) != 0) {
                                break;
                            }
                        }
                    }
                }
            }
            u32 max_off = 0;
            bool any = false;
            if (!target.abi->stack_params.empty()) {
                for (const abi::BodyStackArg& arg : target.abi->stack_params) {
                    max_off = std::max(max_off, arg.stack_off);
                    any = true;
                }
            } else {
                for (const u32 off : target.abi->stack_offsets) {
                    max_off = std::max(max_off, off);
                    any = true;
                }
            }
            typed_args = any ? static_cast<long>(max_off / 4u) + 1 : 0;
        }
    }
    // The call consumes/clears all pushes in its argument region except the
    // leading callee-saved prefix (save candidates). For a typed call also
    // take the callee's own stack-argument count (frozen ABI) into account;
    // both are skipped by the backward save-pair scan.
    const std::size_t block = block_of_insn(index);
    if (block == kNpos) {
        return typed_args < 0 ? 0 : typed_args;
    }
    std::size_t boundary = blocks_[block].begin;
    for (std::size_t j = index; j-- > blocks_[block].begin;) {
        const DecodedInsn& prev = insns_[j];
        if (prev.op == Op::Call || is_sub_add_esp_imm(prev)) {
            boundary = j + 1;
            break;
        }
    }
    std::vector<u8> regs;
    for (std::size_t j = boundary; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op != Op::Push) continue;
        u8 reg = 0xFF;
        if (!is_push_reg(insns_[j], &reg)) reg = 0xFF;
        regs.push_back(reg);
    }
    std::size_t prefix = 0;
    while (prefix < regs.size() && regs[prefix] != 0xFF &&
           is_save_reg(regs[prefix])) {
        ++prefix;
    }
    const long heuristic_args = static_cast<long>(regs.size() - prefix);
    if (typed_args < 0) return heuristic_args;
    return std::max(typed_args, heuristic_args);
}

std::size_t Lowerer::save_search(
    std::size_t block, std::size_t end_index, long depth, u8 target_reg,
    std::set<std::pair<std::size_t, long>>* active,
    std::map<std::pair<std::size_t, long>, std::size_t>* memo, long* budget,
    bool* hit_cycle) {
    if (*budget <= 0) return kNpos;
    const std::pair<std::size_t, long> key(block, depth);
    if (active->count(key) != 0) {
        if (hit_cycle) *hit_cycle = true;
        return kCycle;
    }
    const bool is_full_block = (end_index == blocks_[block].end);
    if (is_full_block && memo) {
        const auto it = memo->find(key);
        if (it != memo->end()) return it->second;
    }
    active->insert(key);
    std::size_t result = kNpos;
    bool failed = false;
    bool subtree_hit_cycle = false;
    const std::size_t begin = blocks_[block].begin;
    for (std::size_t i = end_index; i-- > begin;) {
        if (--(*budget) <= 0) {
            failed = true;
            break;
        }
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Push) {
            --depth;
            if (depth == 0) {
                u8 reg = 0;
                if (is_push_reg(insn, &reg) && reg == target_reg) {
                    result = i;
                } else {
                    failed = true;
                }
                break;
            }
        } else if (insn.op == Op::Pop) {
            ++depth;
        } else if (insn.op == Op::Call) {
            depth += call_arg_estimate(i);
        } else if (insn.op == Op::Leave) {
            ++depth;
        } else if (is_sub_add_esp_imm(insn)) {
            const std::int64_t raw = static_cast<std::int64_t>(
                static_cast<std::int32_t>(
                    static_cast<std::uint32_t>(insn.operands[1].imm)));
            if ((raw % 4) != 0) {
                failed = true;
                break;
            }
            const long delta = static_cast<long>(raw / 4);
            if (insn.op == Op::Add) {
                depth += delta;
            } else {
                depth -= delta;
            }
            if (depth <= 0) {
                failed = true;
                break;
            }
        }
        if (depth > 100000) {
            failed = true;
            break;
        }
    }
    if (!failed && result == kNpos && depth != 0) {
        // Reached the block start with an unsatisfied depth.
        if (block_preds_[block].empty()) {
            failed = true;
        } else {
            std::size_t common = kNpos;
            bool any = false;
            bool saw_cycle = false;
            bool saw_none = false;
            for (const std::size_t pred : block_preds_[block]) {
                bool pred_hit_cycle = false;
                const std::size_t found =
                    save_search(pred, blocks_[pred].end, depth, target_reg,
                                active, memo, budget, &pred_hit_cycle);
                if (pred_hit_cycle) subtree_hit_cycle = true;
                if (found == kCycle) {
                    saw_cycle = true;
                    continue;
                }
                if (found == kNpos) {
                    saw_none = true;
                    continue;
                }
                if (!any) {
                    common = found;
                    any = true;
                } else if (common != found) {
                    saw_none = true;
                }
            }
            if (any && !saw_none) {
                result = common;
            } else if (!any && saw_cycle && !saw_none) {
                result = kCycle;
            } else {
                failed = true;
            }
        }
    }
    active->erase(key);
    const std::size_t out = failed ? kNpos : result;
    if (is_full_block && memo && !subtree_hit_cycle && *budget > 0) {
        (*memo)[key] = out;
    }
    if (hit_cycle && subtree_hit_cycle) {
        *hit_cycle = true;
    }
    return out;
}

void Lowerer::mark_save_pairs() {
    for (std::size_t q = 0; q < insns_.size(); ++q) {
        const DecodedInsn& pop = insns_[q];
        if (states_[q].structural) continue;
        if (pop.op != Op::Pop || pop.operand_count != 1) continue;
        const Operand& dst = pop.operands[0];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32) {
            continue;
        }
        const u8 reg = dst.reg.index;
        if (!is_save_reg(reg)) continue;
        const std::size_t block = block_of_insn(q);
        if (block == kNpos) continue;
        // The pop itself is not part of the scan.
        std::set<std::pair<std::size_t, long>> active;
        std::map<std::pair<std::size_t, long>, std::size_t> memo;
        long budget = 20000;
        const std::size_t found =
            save_search(block, q, 1, reg, &active, &memo, &budget, nullptr);
        if (found == kNpos || found == kCycle) continue;
        // The saved value must equal the function-entry value of the register:
        // nothing may have written the register before the push.
        if (register_written_before(found, reg)) continue;
        // If the register is an ABI parameter, the parameter variable is the
        // register itself; the pop can only be a no-op if the register was not
        // written between the push and the pop.
        if (is_abi_param_reg(reg) &&
            register_written_between(found, q, reg)) {
            continue;
        }
        states_[found].structural = true;
        states_[found].save_push = true;
        states_[q].structural = true;
        states_[q].save_pop = true;
        states_[q].save_pop_reg = reg;
    }
}

bool Lowerer::import_contract_stack_effect(const EmitImportContract& contract,
                                           u32* words) const {
    if (contract.state == ImportContractState::VarArgs) {
        // Variadic imports (e.g. wsprintfA) are cdecl: the caller cleans.
        *words = 0;
        return true;
    }
    if (contract.is_cdecl_varargs) return false;
    if (contract.state != ImportContractState::Usable) return false;
    if (contract.stack_slots > 16) return false;
    *words = contract.stack_slots;
    return true;
}

bool Lowerer::body_abi_stack_effect(const abi::BodyAbiResolution& abi,
                                    u32* words) const {
    if (!abi.generated || abi.width_unconfirmed || abi.type_unconfirmed) {
        return false;
    }
    if (abi.cleanup == abi::CleanupOwner::Unknown) return false;
    if (abi.cleanup == abi::CleanupOwner::Caller) {
        *words = 0;
        return true;
    }
    if (abi.cleanup != abi::CleanupOwner::Callee) return false;
    if (abi.ret_imm_bytes % 4 != 0) return false;
    *words = static_cast<u32>(abi.ret_imm_bytes / 4);
    return true;
}

u32 Lowerer::callee_stack_effect(std::size_t call_index, bool* known) const {
    *known = false;
    if (call_index >= insns_.size()) return 0;
    const DecodedInsn& insn = insns_[call_index];
    if (insn.op != Op::Call) return 0;
    u32 words = 0;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            body_abi_stack_effect(*target.abi, &words)) {
            *known = true;
            return words;
        }
        // Caller-only fallback: cleanup=Caller means the callee leaves every
        // argument on the stack, so its stack effect is exactly zero even when
        // argument widths/types are unconfirmed. Require Typed resolution so
        // wide-arg Unsupported targets stay fail-closed (their declared-slot
        // dual-use guard is only consulted on Typed targets).
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            target.abi->generated && !target.label_only &&
            target.abi->cleanup == abi::CleanupOwner::Caller) {
            *known = true;
            return 0;
        }
        if (target.kind == TargetKind::Import) {
            const EmitImportContract* contract =
                find_import_contract(target.slot_ea);
            if (contract != nullptr &&
                import_contract_stack_effect(*contract, &words)) {
                *known = true;
                return words;
            }
        }
        return 0;
    }
    if (call_index >= target_resolutions_.size()) return 0;
    const TargetResolutionInfo& resolution = target_resolutions_[call_index];
    if (resolution.resolution == TargetResolution::Import) {
        const guest_ea slot =
            resolution.has_slot ? resolution.slot_ea : resolution.resolved_ea;
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract != nullptr &&
            import_contract_stack_effect(*contract, &words)) {
            *known = true;
            return words;
        }
    } else if (resolution.resolution ==
               TargetResolution::GroupFunction) {
        const TargetInfo target = resolve_target(resolution.resolved_ea);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            body_abi_stack_effect(*target.abi, &words)) {
            *known = true;
            return words;
        }
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            target.abi->generated && !target.label_only &&
            target.abi->cleanup == abi::CleanupOwner::Caller) {
            *known = true;
            return 0;
        }
    }
    return 0;
}

// Declared stack-argument count of a resolved call target. Used by the token
// pass to enforce the §3.3 invariant that no call's parameter area reaches
// into a protected Save token (a dual-use save/argument push fails closed).
u32 Lowerer::callee_declared_stack_slots(std::size_t call_index,
                                         bool* known) const {
    *known = false;
    if (call_index >= insns_.size()) return 0;
    const DecodedInsn& insn = insns_[call_index];
    if (insn.op != Op::Call) return 0;
    const auto abi_slots = [&](const abi::BodyAbiResolution& abi,
                               u32* slots) -> bool {
        u32 unused = 0;
        if (body_abi_stack_effect(abi, &unused)) {
            *slots = callee_stack_slots(abi);
            return true;
        }
        if (abi.generated && abi.cleanup == abi::CleanupOwner::Caller) {
            *slots = callee_stack_slots(abi);
            return true;
        }
        return false;
    };
    const auto contract_slots = [&](const EmitImportContract& contract,
                                    u32* slots) -> bool {
        u32 unused = 0;
        if (!import_contract_stack_effect(contract, &unused)) return false;
        *slots = contract.stack_slots;
        return true;
    };
    u32 slots = 0;
    if (insn.branch == BranchKind::Direct && insn.branch_target) {
        const TargetInfo target = resolve_target(*insn.branch_target);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            abi_slots(*target.abi, &slots)) {
            *known = true;
            return slots;
        }
        if (target.kind == TargetKind::Import) {
            const EmitImportContract* contract =
                find_import_contract(target.slot_ea);
            if (contract != nullptr &&
                contract_slots(*contract, &slots)) {
                *known = true;
                return slots;
            }
        }
        return 0;
    }
    if (call_index >= target_resolutions_.size()) return 0;
    const TargetResolutionInfo& resolution = target_resolutions_[call_index];
    if (resolution.resolution == TargetResolution::Import) {
        const guest_ea slot =
            resolution.has_slot ? resolution.slot_ea : resolution.resolved_ea;
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract != nullptr && contract_slots(*contract, &slots)) {
            *known = true;
            return slots;
        }
    } else if (resolution.resolution ==
               TargetResolution::GroupFunction) {
        const TargetInfo target = resolve_target(resolution.resolved_ea);
        if (target.kind == TargetKind::Typed && target.abi != nullptr &&
            abi_slots(*target.abi, &slots)) {
            *known = true;
            return slots;
        }
    }
    return 0;
}

void Lowerer::pair_shrink_wrapped_callee_saves() {
    if (insns_.empty() || blocks_.empty()) return;
    const std::size_t nb = blocks_.size();
    const auto is_callee_saved_gpr = [](u8 reg) {
        return reg == 3 || reg == 6 || reg == 7;
    };
    const auto is_plain_r32_push_local = [](const DecodedInsn& insn,
                                            u8* reg_out) {
        if (insn.op != Op::Push || insn.operand_count != 1) return false;
        const Operand& op = insn.operands[0];
        if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32) {
            return false;
        }
        if (reg_out != nullptr) *reg_out = op.reg.index;
        return true;
    };

    struct ShrinkSlot {
        bool valid = false;
        std::size_t push_index = kNpos;
        u8 reg = 0xFF;
        bool operator==(const ShrinkSlot& o) const {
            if (valid != o.valid) return false;
            if (!valid) return true;
            return push_index == o.push_index && reg == o.reg;
        }
        bool operator!=(const ShrinkSlot& o) const { return !(*this == o); }
    };

    std::vector<bool> visited(nb, false);
    std::vector<std::vector<ShrinkSlot>> in_stacks(nb);
    std::vector<std::vector<ShrinkSlot>> out_stacks(nb);
    std::vector<std::size_t> pop_to_push(insns_.size(), kNpos);

    auto transfer_block = [&](std::size_t b,
                              const std::vector<ShrinkSlot>& in_s,
                              bool record) -> std::vector<ShrinkSlot> {
        std::vector<ShrinkSlot> s = in_s;
        std::size_t tentative_top_words = 0;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            if (states_[i].structural || states_[i].structural_noop) {
                std::size_t add_words = 0;
                if (states_[i].structural && states_[i].clears_pending &&
                    plain_add_esp_cleanup_delta(insns_[i], &add_words)) {
                    if (tentative_top_words > 0) {
                        const std::size_t skip =
                            std::min(add_words, tentative_top_words);
                        tentative_top_words -= skip;
                        add_words -= skip;
                    }
                    if (add_words > 0) {
                        bool ok = add_words <= s.size();
                        if (ok) {
                            for (std::size_t k = 0; k < add_words; ++k) {
                                if (s[s.size() - 1 - k].valid) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
                            s.resize(s.size() - add_words);
                        } else {
                            s.clear();
                            tentative_top_words = 0;
                        }
                    }
                }
                continue;
            }
            if (states_[i].manual_pre) {
                s.clear();
                tentative_top_words = 0;
                continue;
            }
            const DecodedInsn& insn = insns_[i];
            u8 reg = 0xFF;
            if (is_plain_r32_push_local(insn, &reg)) {
                tentative_top_words = 0;
                if (is_callee_saved_gpr(reg)) {
                    s.push_back(ShrinkSlot{true, i, reg});
                } else {
                    s.push_back(ShrinkSlot{false, i, 0xFF});
                }
                continue;
            }
            if (insn.op == Op::Push) {
                tentative_top_words = 0;
                s.push_back(ShrinkSlot{false, i, 0xFF});
                continue;
            }
            if (is_plain_r32_pop(insn, &reg) && is_callee_saved_gpr(reg)) {
                if (!s.empty() && s.back().valid && s.back().reg == reg) {
                    if (record) pop_to_push[i] = s.back().push_index;
                    s.pop_back();
                } else {
                    if (record) pop_to_push[i] = kNpos;
                    if (!s.empty()) {
                        s.pop_back();
                    } else {
                        s.clear();
                    }
                }
                continue;
            }
            if (insn.op == Op::Pop) {
                if (!s.empty()) {
                    s.pop_back();
                } else {
                    s.clear();
                }
                continue;
            }
            if (insn.op == Op::Call) {
                bool known = false;
                const u32 words = callee_stack_effect(i, &known);
                if (known) {
                    bool ok = words <= s.size();
                    if (ok) {
                        for (u32 k = 0; k < words; ++k) {
                            if (s[s.size() - 1 - k].valid) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (ok) {
                        s.resize(s.size() - words);
                    } else {
                        s.clear();
                    }
                } else {
                    bool followed_by_add_esp = false;
                    for (std::size_t k = i + 1; k < blocks_[b].end; ++k) {
                        std::size_t next_add_words = 0;
                        if (plain_add_esp_cleanup_delta(insns_[k],
                                                        &next_add_words) &&
                            next_add_words > 0) {
                            followed_by_add_esp = true;
                            break;
                        }
                        if (states_[k].structural ||
                            states_[k].structural_noop) {
                            continue;
                        }
                        if (insns_[k].op == Op::Call ||
                            insns_[k].op == Op::Push ||
                            insns_[k].op == Op::Pop) {
                            break;
                        }
                    }
                    if (!followed_by_add_esp) {
                        if (const IndirectOverride* ov =
                                find_indirect_override(insn.ea);
                            ov != nullptr) {
                            if (ov->stack_args <= s.size()) {
                                s.resize(s.size() - ov->stack_args);
                                tentative_top_words += ov->stack_args;
                            } else {
                                s.clear();
                                tentative_top_words = 0;
                            }
                        } else {
                            std::size_t unconsumed_pushes = 0;
                            while (unconsumed_pushes < s.size() &&
                                   !s[s.size() - 1 - unconsumed_pushes].valid) {
                                ++unconsumed_pushes;
                            }
                            if (unconsumed_pushes < s.size()) {
                                std::vector<PendingRef> temp_pending;
                                temp_pending.reserve(unconsumed_pushes);
                                for (std::size_t k = 0; k < unconsumed_pushes;
                                     ++k) {
                                    PendingRef ref;
                                    ref.kind = PendingRef::Kind::Push;
                                    ref.push_index =
                                        s[s.size() - unconsumed_pushes + k]
                                            .push_index;
                                    temp_pending.push_back(ref);
                                }
                                IndirectPlan plan;
                                const std::size_t saved_incompat =
                                    result_.incompatible.size();
                                const std::size_t saved_override_errors =
                                    result_.override_errors.size();
                                const bool has_saved_plan =
                                    i < indirect_plans_.size();
                                const IndirectPlan saved_plan =
                                    has_saved_plan ? indirect_plans_[i]
                                                   : IndirectPlan{};
                                infer_indirect_call(i, b, temp_pending, false,
                                                    unconsumed_pushes, &plan);
                                result_.incompatible.resize(saved_incompat);
                                result_.override_errors.resize(
                                    saved_override_errors);
                                if (has_saved_plan)
                                    indirect_plans_[i] = saved_plan;
                                const bool auto_inferred =
                                    !plan.has_override &&
                                    plan.status ==
                                        IndirectStatus::AutoInferred &&
                                    plan.abi_source ==
                                        TargetAbiSource::CallSiteInfer;
                                const bool auto_override =
                                    plan.has_override &&
                                    plan.status == IndirectStatus::AutoOverride;
                                if (plan.live &&
                                    (auto_inferred || auto_override) &&
                                    plan.stack_args <= unconsumed_pushes) {
                                    s.resize(s.size() - plan.stack_args);
                                    tentative_top_words += plan.stack_args;
                                } else {
                                    s.clear();
                                    tentative_top_words = 0;
                                }
                            } else {
                                s.clear();
                                tentative_top_words = 0;
                            }
                        }
                    }
                }
                continue;
            }
            std::size_t add_words = 0;
            if (plain_add_esp_cleanup_delta(insn, &add_words)) {
                if (tentative_top_words > 0) {
                    const std::size_t skip =
                        std::min(add_words, tentative_top_words);
                    tentative_top_words -= skip;
                    add_words -= skip;
                    if (add_words == 0) continue;
                }
                bool ok = add_words <= s.size();
                if (ok) {
                    for (std::size_t k = 0; k < add_words; ++k) {
                        if (s[s.size() - 1 - k].valid) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok) {
                    s.resize(s.size() - add_words);
                } else {
                    s.clear();
                    tentative_top_words = 0;
                }
                continue;
            }
            if (insn.op == Op::Leave ||
                (insn.op == Op::Sub && insn.operand_count >= 1 &&
                 insn.operands[0].kind == OperandKind::Reg &&
                 insn.operands[0].reg.cls == RegClass::Gpr32 &&
                 insn.operands[0].reg.index == 4) ||
                is_mov_esp_ebp(insn) || is_lea_esp_ebp_neg(insn)) {
                s.clear();
                tentative_top_words = 0;
            }
        }
        return s;
    };

    std::vector<std::vector<std::size_t>> preds(nb);
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (s < nb && blocks_[s].reachable) preds[s].push_back(b);
        }
    }

    std::vector<std::size_t> work;
    if (entry_block_ < nb && blocks_[entry_block_].reachable) {
        work.push_back(entry_block_);
    }
    std::size_t steps = 0;
    const std::size_t kMaxSteps = nb * 16 + 1024;
    while (!work.empty() && steps < kMaxSteps) {
        ++steps;
        const std::size_t b = work.back();
        work.pop_back();
        if (b >= nb || !blocks_[b].reachable) continue;
        std::vector<ShrinkSlot> joined;
        if (b != entry_block_) {
            bool first = true;
            for (const std::size_t p : preds[b]) {
                if (p >= nb || !blocks_[p].reachable || !visited[p]) continue;
                if (first) {
                    joined = out_stacks[p];
                    first = false;
                } else if (joined.size() != out_stacks[p].size()) {
                    joined.clear();
                    break;
                } else {
                    for (std::size_t k = 0; k < joined.size(); ++k) {
                        if (joined[k] != out_stacks[p][k]) {
                            joined[k] = ShrinkSlot{false, kNpos, 0xFF};
                        }
                    }
                }
            }
            if (first) continue;
        }
        const bool first_visit = !visited[b];
        if (!first_visit && in_stacks[b] == joined) continue;
        visited[b] = true;
        in_stacks[b] = std::move(joined);
        std::vector<ShrinkSlot> out_s = transfer_block(b, in_stacks[b], false);
        if (first_visit || out_stacks[b] != out_s) {
            out_stacks[b] = std::move(out_s);
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ < nb && blocks_[succ].reachable) {
                    work.push_back(succ);
                }
            }
        }
    }

    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable || !visited[b]) continue;
        transfer_block(b, in_stacks[b], true);
    }

    std::vector<bool> push_bad(insns_.size(), false);
    std::vector<std::size_t> valid_pops;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const std::size_t p = pop_to_push[i];
        if (p == kNpos) continue;
        u8 reg = 0xFF;
        if (!is_plain_r32_pop(insns_[i], &reg) || !is_callee_saved_gpr(reg) ||
            !register_dead_after(i, reg)) {
            push_bad[p] = true;
            continue;
        }
        valid_pops.push_back(i);
    }
    for (const std::size_t i : valid_pops) {
        const std::size_t p = pop_to_push[i];
        if (p >= insns_.size() || push_bad[p]) continue;
        if (insn_block_[p] == insn_block_[i]) continue;
        u8 reg = 0xFF;
        is_plain_r32_pop(insns_[i], &reg);
        states_[p].structural = true;
        states_[i].structural = true;
        states_[i].save_pop = true;
        states_[i].save_pop_reg = reg;
    }
}

// F-class save-pair recovery (§3): a per-candidate forward token-stack proof
// at the end of structural_analysis(). Existing prologue/epilogue recognition
// is kept untouched; this pass only marks still-non-structural ebx/esi/edi
// push/pop pairs that can be proven to protect the function-entry register
// value across every path to a normal exit.
void Lowerer::recover_save_pairs_by_token() {
    if (insns_.empty() || blocks_.empty()) return;
    const u8 kSaveRegMask = static_cast<u8>((1u << 3) | (1u << 6) | (1u << 7));
    // Resolve indirect call targets for the stack-effect lookup below. The
    // normal pipeline call after check_instruction() runs again so existing
    // target-resolution consumers keep their exact post-check state.
    analyze_indirect_targets();

    // ---- Entry(r) per instruction: forward may dataflow over blocks. ----
    std::vector<u8> entry_before(insns_.size(), 0);
    {
        const std::size_t nb = blocks_.size();
        std::vector<u8> block_in(nb, 0);
        std::vector<u8> block_out(nb, 0);
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            block_in[b] = kSaveRegMask;
            block_out[b] = kSaveRegMask;
        }
        bool changed = true;
        bool converged = false;
        const std::size_t limit = nb * 4u + 16u;
        std::size_t iterations = 0;
        while (changed && iterations++ < limit) {
            changed = false;
            for (std::size_t b = 0; b < nb; ++b) {
                if (!blocks_[b].reachable) continue;
                u8 in = 0;
                if (b == entry_block_) {
                    in = kSaveRegMask;
                } else {
                    bool any = false;
                    u8 value = kSaveRegMask;
                    for (const std::size_t pred : block_preds_[b]) {
                        if (pred >= nb || !blocks_[pred].reachable) continue;
                        any = true;
                        value = static_cast<u8>(value & block_out[pred]);
                    }
                    in = any ? value : 0;
                }
                if (in != block_in[b]) {
                    block_in[b] = in;
                    changed = true;
                }
                u8 cur = block_in[b];
                for (std::size_t i = blocks_[b].begin;
                     i < blocks_[b].end; ++i) {
                    entry_before[i] = cur;
                    if (!states_[i].structural_noop) {
                        cur = static_cast<u8>(
                            cur & ~insns_[i].gpr_write_mask);
                    }
                }
                cur = static_cast<u8>(cur & kSaveRegMask);
                if (cur != block_out[b]) {
                    block_out[b] = cur;
                    changed = true;
                }
            }
        }
        if (iterations >= limit && changed) {
            // Fixed point did not converge: fail closed for the whole pass.
            return;
        }
        converged = !changed;
        (void)converged;
    }

    struct Candidate {
        std::size_t push = kNpos;
        u8 reg = 0;
    };
    std::vector<Candidate> candidates;
    for (std::size_t p = 0; p < insns_.size(); ++p) {
        // A callee-saved save push may feed more than one epilogue pop (one
        // per exit path). mark_save_pairs() marks the push and the first pop
        // it proves, and prologue recognition marks saves structural without
        // setting save_push, so re-validate every recoverable save push here
        // to recover the remaining exits with the same forward token proof.
        u8 reg = 0;
        if (!is_recoverable_save_push(insns_[p], &reg)) continue;
        if ((entry_before[p] & gpr_bit(reg)) == 0) continue;
        const std::size_t block = block_of_insn(p);
        if (block == kNpos || block >= blocks_.size() ||
            !blocks_[block].reachable) {
            continue;
        }
        candidates.push_back(Candidate{p, reg});
    }
    if (candidates.empty()) return;

    std::vector<bool> active(insns_.size(), false);
    for (const Candidate& candidate : candidates) {
        active[candidate.push] = true;
    }

    // ---- ESP relative to EBP at each instruction (framed functions). ----
    std::vector<char> ebp_esp_known(insns_.size(), 0);
    std::vector<std::int64_t> ebp_esp_offset(insns_.size(), 0);
    if (frame_recognized() && in_.facts != nullptr &&
        (in_.facts->frame == abi::BodyFrameKind::StandardEbp ||
         in_.facts->frame == abi::BodyFrameKind::EhEbp)) {
        const std::size_t nb = blocks_.size();
        std::vector<char> in_seen(nb, 0);
        std::vector<char> in_known(nb, 0);
        std::vector<std::int64_t> in_value(nb, 0);
        std::vector<char> queued(nb, 0);
        std::vector<std::size_t> work;
        if (entry_block_ != kNpos && entry_block_ < nb) {
            in_seen[entry_block_] = 1;
            in_known[entry_block_] = 0;
            queued[entry_block_] = 1;
            work.push_back(entry_block_);
        }
        const auto step_delta = [&](std::size_t i, bool& known,
                                    std::int64_t& value) {
            const DecodedInsn& insn = insns_[i];
            if (is_unmodeled_stack_effect(insn)) {
                known = false;
                return;
            }
            if (is_mov_ebp_esp(insn) || is_mov_esp_ebp(insn)) {
                known = true;
                value = 0;
                return;
            }
            if (is_lea_esp_ebp_neg(insn)) {
                known = true;
                value = insn.operands[1].mem.disp;
                return;
            }
            if (insn.op == Op::Leave) {
                known = false;
                return;
            }
            if (insn.op == Op::Push) {
                if (known) {
                    if (insn.operand_count == 1 &&
                        insn.operands[0].width_bits == 32) {
                        value -= 4;
                    } else {
                        known = false;
                    }
                }
                return;
            }
            if (insn.op == Op::Pop) {
                if (known) {
                    if (insn.operand_count == 1 &&
                        insn.operands[0].width_bits == 32) {
                        value += 4;
                    } else {
                        known = false;
                    }
                }
                if (insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    insn.operands[0].reg.cls == RegClass::Gpr32 &&
                    (insn.operands[0].reg.index == 4 ||
                     insn.operands[0].reg.index == 5)) {
                    known = false;
                }
                return;
            }
            if (insn.op == Op::Call) {
                bool call_known = false;
                const u32 call_words =
                    callee_stack_effect(i, &call_known);
                if (known && call_known) {
                    value += 4 * static_cast<std::int64_t>(call_words);
                } else {
                    known = false;
                }
                return;
            }
            if (is_sub_add_esp_imm(insn)) {
                std::int64_t delta = 0;
                if (known && esp_adjust_word_delta(insn, &delta)) {
                    value += 4 * delta;
                } else {
                    known = false;
                }
                return;
            }
            if (insn.op == Op::Ret || insn.op == Op::Jmp ||
                insn.op == Op::Jcc) {
                return;
            }
            if ((insn.gpr_write_mask &
                 (gpr_bit(4) | gpr_bit(5))) != 0) {
                known = false;
            }
        };
        while (!work.empty()) {
            const std::size_t b = work.back();
            work.pop_back();
            queued[b] = 0;
            bool known = in_known[b] != 0;
            std::int64_t value = in_value[b];
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                 ++i) {
                step_delta(i, known, value);
            }
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= nb || !blocks_[succ].reachable) continue;
                bool changed_in = false;
                if (!in_seen[succ]) {
                    in_seen[succ] = 1;
                    in_known[succ] = known ? 1 : 0;
                    in_value[succ] = value;
                    changed_in = true;
                } else if (in_known[succ] != 0) {
                    if (!known || in_value[succ] != value) {
                        in_known[succ] = 0;
                        changed_in = true;
                    }
                }
                if (changed_in && !queued[succ]) {
                    queued[succ] = 1;
                    work.push_back(succ);
                }
            }
        }
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable || !in_seen[b]) continue;
            bool known = in_known[b] != 0;
            std::int64_t value = in_value[b];
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                 ++i) {
                ebp_esp_known[i] = known ? 1 : 0;
                ebp_esp_offset[i] = value;
                step_delta(i, known, value);
            }
        }
    }

    struct SimState {
        bool restored = false;
        std::int64_t d = 0;
        // {register, was a non-structural candidate before this pass}
        std::vector<std::pair<u8, bool>> toks;
        bool clobbered = false;
        bool post_restore_written = false;
        // An unknown-cleanup call consumed pending words above the candidate
        // while the candidate register had not yet been rewritten as scratch.
        // The save proof then relies on the register being written between
        // that call and the restore pop (see the restore-pop check below).
        bool relaxed_call = false;
    };
    const auto state_eq = [](const SimState& a, const SimState& b) {
        return a.restored == b.restored && a.d == b.d &&
               a.toks == b.toks && a.clobbered == b.clobbered &&
               a.post_restore_written == b.post_restore_written &&
               a.relaxed_call == b.relaxed_call;
    };
    // Join two incoming states for the same instruction. The token stack,
    // pending depth and restored bit must agree exactly: they determine how a
    // later pop is resolved. `clobbered` is a may property (true when any
    // incoming path has overwritten the candidate since its push), and
    // `post_restore_written` is a must property (true only when every
    // incoming path has overwritten the register after its restore). The
    // previous exact equality rejected valid joins where only these two
    // monotone flags differed between a branch that reached the join before
    // the first clobber and one that had already executed it.
    const auto join_state = [](SimState& into, const SimState& other) {
        if (into.restored != other.restored || into.d != other.d ||
            into.toks != other.toks) {
            return false;
        }
        into.clobbered = into.clobbered || other.clobbered;
        into.post_restore_written =
            into.post_restore_written && other.post_restore_written;
        into.relaxed_call = into.relaxed_call || other.relaxed_call;
        return true;
    };

    const std::size_t max_stack_words = 100000;
    const std::size_t budget_limit =
        64u * blocks_.size() + 4096u;

    // Validate one active candidate; returns true and fills q_out when every
    // reachable path restores r at a matching pop and reaches a normal exit.
    const auto validate = [&](const Candidate& candidate,
                              std::set<std::size_t>* q_out) -> bool {
        const std::size_t p = candidate.push;
        const u8 reg = candidate.reg;
        const u8 reg_bit = gpr_bit(reg);
        const bool cand_ebp_known =
            frame_recognized() && ebp_esp_known[p] != 0;
        const std::int64_t cand_ebp_off =
            cand_ebp_known ? ebp_esp_offset[p] - 4 : 0;

        const auto push_is_token =
            [&](std::size_t idx, u8* out_reg) -> bool {
            u8 preg = 0;
            if (!is_recoverable_save_push(insns_[idx], &preg)) return false;
            if ((entry_before[idx] & gpr_bit(preg)) == 0) return false;
            if (states_[idx].structural || active[idx]) {
                if (out_reg != nullptr) *out_reg = preg;
                return true;
            }
            return false;
        };

        const auto memory_write_clobbers =
            [&](const DecodedInsn& insn, const SimState& st) -> bool {
            for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                const Operand& operand = insn.operands[oi];
                if (operand.kind != OperandKind::Mem || !operand.write) {
                    continue;
                }
                const MemOperand& mem = operand.mem;
                const bool base_esp =
                    mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                    mem.base.index == 4;
                const bool base_ebp =
                    mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                    mem.base.index == 5;
                const bool index_esp =
                    mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                    mem.index.index == 4;
                const bool index_ebp =
                    mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                    mem.index.index == 5;
                if (!base_esp && !base_ebp && !index_esp && !index_ebp) {
                    // Absolute / non-stack-base memory cannot be tied to the
                    // candidate slot; stay conservative on stack-relative
                    // operands only (the existing ESP-relative lowering is
                    // already manual-independent of this pass).
                    continue;
                }
                if (is_fsgs_segment(mem.segment) ||
                    is_fsgs_segment(insn.seg_override)) {
                    return true;
                }
                if (mem.address_width_bits != 32 || mem.has_index) {
                    return true;
                }
                const std::int64_t width_bits =
                    operand.width_bits == 0
                        ? 32
                        : static_cast<std::int64_t>(operand.width_bits);
                const std::int64_t width_bytes = (width_bits + 7) / 8;
                if (width_bytes <= 0) return true;
                const std::int64_t low =
                    mem.has_disp ? mem.disp : 0;
                const std::int64_t high = low + width_bytes;
                if (base_esp) {
                    const std::int64_t protected_low =
                        4 * st.d;
                    const std::int64_t protected_high =
                        4 * (st.d +
                             static_cast<std::int64_t>(st.toks.size()) +
                             1);
                    if (low < protected_high && high > protected_low) {
                        return true;
                    }
                } else if (base_ebp) {
                    if (frame_recognized()) {
                        if (!cand_ebp_known) return true;
                        const std::int64_t protected_low =
                            cand_ebp_off -
                            4 * static_cast<std::int64_t>(st.toks.size());
                        const std::int64_t protected_high =
                            cand_ebp_off + 4;
                        if (low < protected_high && high > protected_low) {
                            return true;
                        }
                    }
                } else {
                    return true;
                }
            }
            return false;
        };

        const auto transfer = [&](std::size_t idx, SimState& st) -> bool {
            const DecodedInsn& insn = insns_[idx];
            if (is_unmodeled_stack_effect(insn)) return false;
            // Exact 32-bit `lea esp, [esp]` (MSVC 3-byte padding) is a
            // stack-neutral no-op. Any displacement/index/other base stays on
            // the unmodeled ESP-write rejection path below.
            if (is_lea_esp_esp(insn)) return true;
            if (st.restored) {
                if (states_[idx].structural_noop) return true;
                if (!(states_[idx].structural && !states_[idx].save_pop) &&
                    (insn.gpr_read_mask & reg_bit) != 0 &&
                    !st.post_restore_written) {
                    return false;
                }
                if ((insn.gpr_write_mask & reg_bit) != 0) {
                    st.post_restore_written = true;
                }
                return true;
            }
            if (memory_write_clobbers(insn, st)) return false;
            if (insn.op == Op::Push) {
                u8 preg = 0;
                if (push_is_token(idx, &preg)) {
                    st.toks.push_back(
                        {preg, active[idx] && !states_[idx].structural});
                } else {
                    if (insn.operand_count != 1 ||
                        insn.operands[0].width_bits != 32) {
                        return false;
                    }
                    st.d += 1;
                    if (st.d > static_cast<std::int64_t>(max_stack_words)) {
                        return false;
                    }
                }
            } else if (insn.op == Op::Pop) {
                u8 preg = 0;
                if (!is_recoverable_save_pop(insn, &preg)) return false;
                if (st.d > 0) {
                    st.d -= 1;
                    if (preg == reg) st.clobbered = true;
                } else if (!st.toks.empty()) {
                    if (st.toks.back().first != preg) return false;
                    st.toks.pop_back();
                    if (preg == reg) st.clobbered = true;
                } else {
                    if (preg != reg) return false;
                    // A candidate that leaned on the relaxed unknown-call
                    // rule below must rewrite r between that call and this
                    // restore; otherwise the push is indistinguishable from
                    // an entry-value argument slot that a caller-cleanup pop
                    // merely discards. Candidates whose calls all had known
                    // effects keep the existing unclobbered-restore rule.
                    if (st.relaxed_call && !st.clobbered) return false;
                    st.restored = true;
                    st.d = 0;
                    st.toks.clear();
                    st.clobbered = true;
                    st.post_restore_written = false;
                    if (q_out != nullptr) q_out->insert(idx);
                    return true;
                }
            } else if (insn.op == Op::Call) {
                bool known = false;
                const u32 words = callee_stack_effect(idx, &known);
                bool slots_known = false;
                const u32 declared_slots =
                    callee_declared_stack_slots(idx, &slots_known);
                if (slots_known &&
                    static_cast<std::int64_t>(declared_slots) > st.d) {
                    // Do not turn a call that the old pending model could
                    // satisfy into a newly missing-argument call by dropping
                    // save pushes from its pending stack (a dual-use slot).
                    std::int64_t old_extra = 1;
                    for (const auto& token : st.toks) {
                        if (token.second) ++old_extra;
                    }
                    if (static_cast<std::int64_t>(declared_slots) ==
                        st.d + old_extra) {
                        return false;
                    }
                }
                if (known) {
                    if (static_cast<std::int64_t>(words) > st.d) {
                        return false;
                    }
                    st.d -= words;
                } else {
                    // Unknown cleanup (§3.5): only when the candidate is not
                    // on top. The unprotected words above it are this call's
                    // argument area and are consumed here.
                    if (st.d == 0) {
                        // H2: allow only a direct, resolved Typed target with
                        // a generated ABI declaring zero stack/register
                        // arguments, zero stack offsets and zero ret_imm,
                        // whose cleanup is Unknown. Anything else (indirect
                        // calls, callee/unknown shapes, stack/register args)
                        // remains fail-closed.
                        bool direct_zero_unknown = false;
                        if (insn.branch == BranchKind::Direct &&
                            insn.branch_target) {
                            const TargetInfo target =
                                resolve_target(*insn.branch_target);
                            const abi::BodyAbiResolution* abi = target.abi;
                            direct_zero_unknown =
                                target.kind == TargetKind::Typed &&
                                abi != nullptr && abi->generated &&
                                abi->cleanup == abi::CleanupOwner::Unknown &&
                                abi->ret_imm_bytes == 0 &&
                                abi->stack_params.empty() &&
                                abi->stack_offsets.empty() && !abi->ecx &&
                                !abi->edx && !abi->eax && !abi->ebx &&
                                !abi->esi && !abi->edi &&
                                resolution_st0_inputs(*abi) == 0;
                        }
                        if (!direct_zero_unknown) return false;
                        if (!st.clobbered) return false;
                    } else if (!st.clobbered) {
                        st.relaxed_call = true;
                    }
                    // Whether r has already been rewritten as scratch is
                    // deliberately NOT required at the call: the register
                    // can legitimately be overwritten only with the call
                    // result, stored after the call returns (the MSVC
                    // frameless shape `push esi; ...; call eax;
                    // mov esi, eax; ...; pop esi`). Condition 3 above still
                    // requires a write to r between the call and its restore
                    // pop for candidates that relied on this relaxation, so
                    // a never-rewritten entry-value argument push stays
                    // rejected.
                    bool followed_by_add_esp = false;
                    const std::size_t blk = insn_block_[idx];
                    if (blk < blocks_.size()) {
                        for (std::size_t k = idx + 1; k < blocks_[blk].end;
                             ++k) {
                            const DecodedInsn& next = insns_[k];
                            std::size_t add_words = 0;
                            if (plain_add_esp_cleanup_delta(next,
                                                            &add_words) &&
                                add_words > 0) {
                                followed_by_add_esp = true;
                                break;
                            }
                            if (states_[k].structural ||
                                states_[k].structural_noop) {
                                continue;
                            }
                            if (next.op == Op::Call || next.op == Op::Push ||
                                next.op == Op::Pop || next.op == Op::Jmp ||
                                next.op == Op::Jcc || next.op == Op::Ret ||
                                next.op == Op::Leave ||
                                next.branch != BranchKind::None ||
                                (next.visible_gpr_write_mask & gpr_bit(4)) !=
                                    0) {
                                break;
                            }
                        }
                    }
                    if (!followed_by_add_esp) st.d = 0;
                }
                if (!states_[idx].structural_noop &&
                    (insn.gpr_write_mask & reg_bit) != 0) {
                    st.clobbered = true;
                }
                return true;
            } else if (insn.op == Op::Leave ||
                       is_mov_esp_ebp(insn) || is_lea_esp_ebp_neg(insn) ||
                       is_mov_ebp_esp(insn) || insn.op == Op::Ret) {
                return false;
            } else if (is_sub_add_esp_imm(insn)) {
                std::int64_t delta = 0;
                if (!esp_adjust_word_delta(insn, &delta)) return false;
                st.d -= delta;
                if (st.d < 0 ||
                    st.d > static_cast<std::int64_t>(max_stack_words)) {
                    return false;
                }
            } else {
                if ((insn.gpr_write_mask & gpr_bit(4)) != 0) {
                    return false;
                }
                if ((insn.gpr_write_mask & gpr_bit(5)) != 0) {
                    return false;
                }
            }
            if (!states_[idx].structural_noop &&
                (insn.gpr_write_mask & reg_bit) != 0) {
                st.clobbered = true;
            }
            return true;
        };

        struct WorkItem {
            std::size_t index = kNpos;
            SimState state;
        };
        std::vector<WorkItem> work;
        std::size_t budget = budget_limit;
        const auto push_work = [&](std::size_t idx,
                                   const SimState& st) -> bool {
            if (idx >= insns_.size() || budget == 0) return false;
            work.push_back(WorkItem{idx, st});
            return true;
        };
        const auto route = [&](std::size_t idx,
                               const SimState& st) -> bool {
            const std::size_t b = block_of_insn(idx);
            if (b == kNpos || b >= blocks_.size()) return false;
            const Block& block = blocks_[b];
            if (idx + 1 < block.end) {
                return push_work(idx + 1, st);
            }
            if (idx + 1 != block.end) return false;
            const DecodedInsn& insn = insns_[idx];
            switch (insn.flow) {
                case FlowClass::Return:
                    return st.restored;
                case FlowClass::Jump: {
                    if (insn.branch == BranchKind::Direct &&
                        insn.branch_target) {
                        const std::size_t tb =
                            block_for_start(*insn.branch_target);
                        if (tb != kNpos) {
                            return push_work(blocks_[tb].begin, st);
                        }
                    }
                    return st.restored;
                }
                case FlowClass::Conditional: {
                    if (insn.branch == BranchKind::Direct &&
                        insn.branch_target) {
                        const std::size_t tb =
                            block_for_start(*insn.branch_target);
                        if (tb != kNpos) {
                            if (!push_work(blocks_[tb].begin, st)) {
                                return false;
                            }
                        } else if (!st.restored) {
                            return false;
                        }
                    } else if (!st.restored) {
                        return false;
                    }
                    if (block.end < insns_.size() &&
                        insn.ea + insn.length == insns_[block.end].ea) {
                        const std::size_t fb = block_of_insn(block.end);
                        if (fb == kNpos) return false;
                        if (!push_work(blocks_[fb].begin, st)) return false;
                    } else if (!st.restored) {
                        return false;
                    }
                    return true;
                }
                case FlowClass::None:
                case FlowClass::Call: {
                    if (block.end < insns_.size() &&
                        insn.ea + insn.length == insns_[block.end].ea) {
                        const std::size_t fb = block_of_insn(block.end);
                        if (fb == kNpos) return false;
                        return push_work(blocks_[fb].begin, st);
                    }
                    // No successor: never silently succeed while Live.
                    return st.restored;
                }
                case FlowClass::Unsupported:
                    return st.restored;
                case FlowClass::Trap:
                    // int3 / rt::trap is a noreturn terminal: this path has no
                    // observable continuation that still needs the restored
                    // callee-saved value. A normal exit still has to restore
                    // on every other path (FlowClass::Return).
                    return true;
            }
            return false;
        };

        std::vector<char> seen(insns_.size(), 0);
        std::vector<SimState> in_state(insns_.size());
        SimState initial;
        if (!route(p, initial)) return false;
        while (!work.empty()) {
            if (budget == 0) return false;
            --budget;
            WorkItem item = std::move(work.back());
            work.pop_back();
            const std::size_t idx = item.index;
            if (seen[idx]) {
                SimState merged = in_state[idx];
                if (!join_state(merged, item.state)) return false;
                if (state_eq(merged, in_state[idx])) continue;
                // The may/must flags only move monotonically (clobbered
                // false->true, post_restore_written true->false); re-run this
                // instruction and its successors with the joined state.
                in_state[idx] = merged;
                item.state = merged;
            } else {
                seen[idx] = 1;
                in_state[idx] = item.state;
            }
            SimState out = std::move(item.state);
            if (!transfer(idx, out)) {
                return false;
            }
            if (!route(idx, out)) {
                return false;
            }
        }
        return q_out != nullptr && !q_out->empty();
    };

    // Fixed point: any candidate that fails the token proof is withdrawn; the
    // remaining candidates treat each other as protected Save tokens.
    std::vector<std::set<std::size_t>> candidate_qs(candidates.size());
    std::vector<char> active_slot(candidates.size(), 1);
    while (true) {
        bool changed = false;
        for (std::size_t ci = candidates.size(); ci-- > 0;) {
            if (!active_slot[ci]) continue;
            std::set<std::size_t> qs;
            const bool ok = validate(candidates[ci], &qs);
            bool conflict = false;
            if (ok) {
                for (const std::size_t q : qs) {
                    if (q >= states_.size()) {
                        conflict = true;
                        break;
                    }
                    if (states_[q].structural &&
                        !(states_[q].save_pop &&
                          states_[q].save_pop_reg == candidates[ci].reg)) {
                        conflict = true;
                        break;
                    }
                }
            }
            if (!ok || conflict) {
                active[candidates[ci].push] = false;
                active_slot[ci] = 0;
                candidate_qs[ci].clear();
                changed = true;
            } else {
                candidate_qs[ci] = std::move(qs);
            }
        }
        if (!changed) break;
    }
    for (std::size_t ci = 0; ci < candidates.size(); ++ci) {
        if (!active_slot[ci]) continue;
        const Candidate& candidate = candidates[ci];
        states_[candidate.push].structural = true;
        states_[candidate.push].save_push = true;
        for (const std::size_t q : candidate_qs[ci]) {
            states_[q].structural = true;
            states_[q].save_pop = true;
            states_[q].save_pop_reg = candidate.reg;
        }
    }
}

void Lowerer::mark_dominating_save_pops() {
    if (blocks_.empty() || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size() || insns_.empty()) {
        return;
    }
    const std::size_t nb = blocks_.size();
    for (std::size_t p = 0; p < insns_.size(); ++p) {
        if (!states_[p].structural || !states_[p].save_push) continue;
        u8 reg = 0;
        if (!is_recoverable_save_push(insns_[p], &reg)) continue;
        const std::size_t pb = block_of_insn(p);
        if (pb == kNpos || pb == entry_block_ || pb >= nb ||
            !blocks_[pb].reachable) {
            continue;
        }
        // Blocks reachable from entry without executing p (the path graph
        // cuts through pb; any path entering pb executes its instructions
        // linearly before the terminator, including p).
        std::vector<bool> bypass(nb, false);
        std::vector<std::size_t> stack;
        bypass[entry_block_] = true;
        stack.push_back(entry_block_);
        while (!stack.empty()) {
            const std::size_t b = stack.back();
            stack.pop_back();
            if (b == pb) continue;
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= nb || !blocks_[succ].reachable ||
                    bypass[succ]) {
                    continue;
                }
                bypass[succ] = true;
                stack.push_back(succ);
            }
        }
        std::vector<bool> visited(insns_.size(), false);
        std::vector<std::size_t> work;
        if (p + 1 < blocks_[pb].end) {
            work.push_back(p + 1);
        } else {
            for (const std::size_t succ : blocks_[pb].succ) {
                if (succ < nb && blocks_[succ].reachable) {
                    work.push_back(blocks_[succ].begin);
                }
            }
        }
        while (!work.empty()) {
            const std::size_t idx = work.back();
            work.pop_back();
            if (idx >= insns_.size() || visited[idx]) continue;
            const std::size_t b = block_of_insn(idx);
            if (b == kNpos || b >= nb || !blocks_[b].reachable) continue;
            if (b != pb && bypass[b]) continue;
            visited[idx] = true;
            if (idx == p) continue;
            const DecodedInsn& insn = insns_[idx];
            u8 preg = 0;
            if (is_recoverable_save_pop(insn, &preg) && preg == reg) {
                if (!states_[idx].structural) {
                    states_[idx].structural = true;
                    states_[idx].save_pop = true;
                    states_[idx].save_pop_reg = reg;
                }
                continue;  // one restore ends this path
            }
            if (idx + 1 < blocks_[b].end) {
                work.push_back(idx + 1);
            } else {
                for (const std::size_t succ : blocks_[b].succ) {
                    if (succ < nb && blocks_[succ].reachable) {
                        work.push_back(blocks_[succ].begin);
                    }
                }
            }
        }
    }
}

// A `mov esp, [ebp - d]` in a block not forward-reachable from the entry block
// is an SEH handler's frame restore, not the function's normal frame write.
// Reachability here is the simple forward set over direct branches and
// fallthrough (`Block::succ`), exactly what compute_reachability() uses.
bool Lowerer::is_unreachable_frame_reset(std::size_t index) const {
    if (index >= insns_.size() || entry_block_ == kNpos ||
        entry_block_ >= blocks_.size() ||
        !is_mov_esp_from_ebp_disp(insns_[index])) {
        return false;
    }
    const std::size_t block = block_of_insn(index);
    if (block == kNpos || block >= blocks_.size()) return false;
    std::vector<bool> reachable(blocks_.size(), false);
    std::vector<std::size_t> work;
    reachable[entry_block_] = true;
    work.push_back(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= reachable.size() || reachable[succ]) continue;
            reachable[succ] = true;
            work.push_back(succ);
        }
    }
    return !reachable[block];
}

void Lowerer::analyze_esp_slot_addrs() {
    esp_slot_allocs_.clear();
    esp_slot_by_sub_.clear();
    esp_slot_by_mov_.clear();
    dyn_esp_read_insns_.clear();
    if (uses_dyn_alloca_16_) {
        const auto simulate_dyn_block = [&](std::size_t b, bool in_active,
                                            bool record_reads) -> bool {
            bool active = in_active;
            for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
                const DecodedInsn& insn = insns_[i];
                if (insn.op == Op::Call && insn.branch == BranchKind::Direct &&
                    insn.branch_target &&
                    *insn.branch_target == kAllocaProbe16Ea) {
                    active = true;
                    continue;
                }
                if (!active) continue;
                if (insn.op == Op::Mov && insn.operand_count == 2 &&
                    insn.operands[1].kind == OperandKind::Reg &&
                    insn.operands[1].reg.cls == RegClass::Gpr32 &&
                    insn.operands[1].reg.index == 4) {
                    const Operand& dst = insn.operands[0];
                    if (dst.kind == OperandKind::Reg &&
                        dst.reg.cls == RegClass::Gpr32 &&
                        dst.reg.index != 4) {
                        if (record_reads) dyn_esp_read_insns_[i] = true;
                        continue;
                    }
                    if (dst.kind == OperandKind::Mem && dst.mem.has_base &&
                        dst.mem.base.cls == RegClass::Gpr32 &&
                        dst.mem.base.index == 5 && !dst.mem.has_index &&
                        dst.mem.disp < 0 && dst.width_bits == 32) {
                        if (record_reads) dyn_esp_read_insns_[i] = true;
                        continue;
                    }
                }
                bool writes_esp = false;
                for (u8 k = 0; k < insn.operand_count; ++k) {
                    if (insn.operands[k].kind == OperandKind::Reg &&
                        insn.operands[k].write &&
                        insn.operands[k].reg.index == 4) {
                        writes_esp = true;
                        break;
                    }
                }
                if (writes_esp || insn.op == Op::Push || insn.op == Op::Pop ||
                    insn.op == Op::Leave || insn.op == Op::Ret ||
                    insn.op == Op::Call) {
                    active = false;
                }
            }
            return active;
        };
        std::vector<bool> dyn_in(blocks_.size(), false);
        std::vector<bool> dyn_out(blocks_.size(), false);
        bool dyn_changed = true;
        std::size_t dyn_iter = 0;
        while (dyn_changed && dyn_iter++ < 64) {
            dyn_changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                bool in_active = false;
                if (b != entry_block_) {
                    bool any = false;
                    in_active = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable) continue;
                        any = true;
                        if (!dyn_out[p]) {
                            in_active = false;
                            break;
                        }
                    }
                    if (!any) in_active = false;
                }
                const bool out_active = simulate_dyn_block(b, in_active, false);
                if (in_active != dyn_in[b] || out_active != dyn_out[b]) {
                    dyn_in[b] = in_active;
                    dyn_out[b] = out_active;
                    dyn_changed = true;
                }
            }
        }
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            if (!blocks_[b].reachable) continue;
            simulate_dyn_block(b, dyn_in[b], true);
        }
    }

    struct CandAlloc {
        std::size_t sub_index = kNpos;
        u32 bytes = 0;
    };
    std::vector<CandAlloc> unaligned_cands;
    std::unordered_map<std::size_t, std::size_t> unaligned_cand_by_sub;
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& sub = insns_[i];
            if (sub.op != Op::Sub || !is_sub_add_esp_imm(sub) ||
                sub.lock || sub.rep != 0 ||
                sub.seg_override != SegOverride::None ||
                states_[i].reserve_slots > 0) {
                continue;
            }
            const std::int64_t delta = esp_imm_delta(sub);
            if (delta <= 0 || delta > 4 * 256) continue;
            const u32 aligned_bytes = static_cast<u32>((delta + 3) & ~3);
            const bool is_aligned_4 = (delta % 4) == 0;
            if (frame_recognized() && !states_[i].prologue) {
                const std::size_t alloc_idx = esp_slot_allocs_.size();
                EspSlotAlloc alloc;
                alloc.sub_index = i;
                alloc.bytes = aligned_bytes;
                alloc.is_aligned_4 = is_aligned_4;
                esp_slot_allocs_.push_back(alloc);
                esp_slot_by_sub_[i] = alloc_idx;
                const std::size_t cand_idx = unaligned_cands.size();
                unaligned_cands.push_back({i, aligned_bytes});
                unaligned_cand_by_sub[i] = cand_idx;
            } else {
                const std::size_t cand_idx = unaligned_cands.size();
                unaligned_cands.push_back({i, aligned_bytes});
                unaligned_cand_by_sub[i] = cand_idx;
            }
        }
    }
    if (esp_slot_by_sub_.empty() && unaligned_cands.empty()) return;

    std::vector<std::vector<ActiveEspAlloc>> cand_in(blocks_.size());
    std::vector<std::vector<ActiveEspAlloc>> cand_out(blocks_.size());
    std::unordered_map<std::size_t, std::size_t> mov_to_cand;
    const auto simulate_cand_block = [&](std::size_t b,
                                         const std::vector<ActiveEspAlloc>& in,
                                         bool record_movs) {
        std::vector<ActiveEspAlloc> active = in;
        for (std::size_t j = blocks_[b].begin; j < blocks_[b].end; ++j) {
            const auto sub_it = unaligned_cand_by_sub.find(j);
            if (sub_it != unaligned_cand_by_sub.end()) {
                active.push_back({sub_it->second, 0});
                continue;
            }
            const DecodedInsn& d = insns_[j];
            if (d.op == Op::Mov && d.operand_count == 2 && !d.lock &&
                d.rep == 0 && d.seg_override == SegOverride::None &&
                d.operands[0].kind == OperandKind::Reg &&
                d.operands[0].reg.cls == RegClass::Gpr32 &&
                d.operands[0].reg.index != 4 &&
                d.operands[0].reg.index != 5 &&
                d.operands[1].kind == OperandKind::Reg &&
                d.operands[1].reg.cls == RegClass::Gpr32 &&
                d.operands[1].reg.index == 4) {
                if (record_movs && !active.empty() &&
                    active.back().push_after == 0) {
                    mov_to_cand[j] = active.back().alloc_index;
                }
                continue;
            }
            if (d.op == Op::Push) {
                if (!active.empty()) ++active.back().push_after;
                continue;
            }
            if (d.op == Op::Pop) {
                if (!active.empty()) {
                    if (active.back().push_after > 0) {
                        --active.back().push_after;
                    } else {
                        active.clear();
                    }
                }
                continue;
            }
            if (d.op == Op::Call || d.op == Op::Leave ||
                is_sub_add_esp_imm(d) || is_mov_esp_ebp(d) ||
                is_lea_esp_ebp_neg(d) || is_mov_ebp_esp(d) ||
                is_unmodeled_stack_effect(d)) {
                active.clear();
                continue;
            }
            bool writes_esp = false;
            for (u8 k = 0; k < d.operand_count; ++k) {
                const Operand& op = d.operands[k];
                if (op.kind == OperandKind::Reg &&
                    (op.reg.cls == RegClass::Gpr32 ||
                     op.reg.cls == RegClass::Gpr16) &&
                    op.reg.index == 4 && op.write) {
                    writes_esp = true;
                    break;
                }
            }
            if (writes_esp) active.clear();
        }
        return active;
    };
    bool cand_changed = true;
    std::size_t cand_iter = 0;
    while (cand_changed && cand_iter++ < 64) {
        cand_changed = false;
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            if (!blocks_[b].reachable) continue;
            std::vector<ActiveEspAlloc> in;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable) continue;
                    if (!any) {
                        in = cand_out[p];
                        any = true;
                    } else if (cand_out[p] != in) {
                        bool compat = (cand_out[p].size() == in.size());
                        for (std::size_t k = 0; compat && k < in.size(); ++k) {
                            if (cand_out[p][k].push_after != in[k].push_after ||
                                unaligned_cands[cand_out[p][k].alloc_index]
                                        .bytes !=
                                    unaligned_cands[in[k].alloc_index].bytes) {
                                compat = false;
                            }
                        }
                        if (!compat) {
                            same = false;
                            break;
                        }
                    }
                }
                if (!any || !same) in.clear();
            }
            const std::vector<ActiveEspAlloc> out =
                simulate_cand_block(b, in, false);
            if (in != cand_in[b] || out != cand_out[b]) {
                cand_in[b] = std::move(in);
                cand_out[b] = out;
                cand_changed = true;
            }
        }
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        simulate_cand_block(b, cand_in[b], true);
    }
    for (const auto& kv : mov_to_cand) {
        const std::size_t mov_idx = kv.first;
        const std::size_t cand_idx = kv.second;
        const std::size_t sub_idx = unaligned_cands[cand_idx].sub_index;
        auto sub_it = esp_slot_by_sub_.find(sub_idx);
        if (sub_it == esp_slot_by_sub_.end()) {
            const std::size_t alloc_idx = esp_slot_allocs_.size();
            EspSlotAlloc alloc;
            alloc.sub_index = sub_idx;
            alloc.bytes = unaligned_cands[cand_idx].bytes;
            alloc.is_aligned_4 = true;
            esp_slot_allocs_.push_back(alloc);
            sub_it = esp_slot_by_sub_.emplace(sub_idx, alloc_idx).first;
        }
        esp_slot_by_mov_[mov_idx] = sub_it->second;
    }
}

bool Lowerer::frame_check(Reason* reason, std::string* detail) {
    bool modified = false;
    bool read = false;
    guest_ea modified_ea = 0;
    guest_ea read_ea = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const std::size_t block = block_of_insn(i);
        if (block != kNpos && block < blocks_.size() &&
            !blocks_[block].reachable) {
            continue;
        }
        if (states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        // Unreachable handler restore: downgraded to a local manual spot in
        // check_instruction() instead of failing the whole function. A
        // reachable `mov esp, [ebp-d]` falls through to the fail-closed
        // FrameModified path below.
        if (is_unreachable_frame_reset(i)) continue;
        if (insn.op == Op::Leave) {
            if (!modified) modified_ea = insn.ea;
            modified = true;
        }
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind != OperandKind::Reg) continue;
            if (operand.reg.cls != RegClass::Gpr32 &&
                operand.reg.cls != RegClass::Gpr16) {
                continue;
            }
            if (operand.reg.index != 4 && operand.reg.index != 5) continue;
            if (operand.write) {
                if (!modified) modified_ea = insn.ea;
                modified = true;
            }
            if (operand.read) {
                const bool mapped_frame_base =
                    (operand.reg.index == 5 && frame_recognized()) ||
                    (operand.reg.index == 4 &&
                     (esp_slot_by_mov_.count(i) != 0 ||
                      dyn_esp_read_insns_.count(i) != 0));
                if (!mapped_frame_base) {
                    if (!read) read_ea = insn.ea;
                    read = true;
                }
            }
        }
    }
    if (modified) {
        *reason = Reason::FrameModified;
        *detail = "stack-base register write at " + hex_ea(modified_ea);
        return false;
    }
    if (read) {
        *reason = Reason::FrameRegisterRead;
        *detail = "stack-base register read at " + hex_ea(read_ea);
        return false;
    }
    return true;
}

TargetInfo Lowerer::resolve_target(guest_ea target) const {
    TargetInfo info;
    info.target_ea = target;
    if (in_.index == nullptr) {
        info.kind = TargetKind::Unknown;
        info.reason = Reason::UnknownTarget;
        info.detail = "no target index; call target " + hex_ea(target);
        return info;
    }
    const auto& imports = in_.index->imports;
    const auto import_it = std::lower_bound(
        imports.begin(), imports.end(), target,
        [](const EmitImportThunk& entry, guest_ea value) {
            return entry.entry_ea < value;
        });
    if (import_it != imports.end() && import_it->entry_ea == target) {
        info.kind = TargetKind::Import;
        info.slot_ea = import_it->slot_ea;
        return info;
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), target,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (abi_it == abis.end() || abi_it->ea != target) {
        info.kind = TargetKind::Unknown;
        info.reason = Reason::UnknownTarget;
        info.detail = "target " + hex_ea(target) + " is not in the group index";
        return info;
    }
    info.kind = TargetKind::Unsupported;
    info.abi = abi_it->abi;
    info.label_only = abi_it->label_only;
    info.reason = Reason::CalleeAbiUnsupported;
    if (abi_it->label_only) {
        info.detail = "target " + hex_ea(target) + " is a label-only group";
        return info;
    }
    if (abi_it->abi == nullptr) {
        info.detail = "target " + hex_ea(target) + " has no ABI resolution";
        return info;
    }
    if (!abi_it->abi->generated) {
        info.detail = "target " + hex_ea(target) + " has no generated ABI";
        if (!abi_it->abi->unsupported_reason.empty()) {
            info.detail += ": " + abi_it->abi->unsupported_reason;
        }
        return info;
    }
    for (const abi::BodyStackArg& arg : abi_it->abi->stack_params) {
        if (!stack_arg_width_supported(arg)) {
            info.detail = "target " + hex_ea(target) +
                          " has a stack argument wider than 32 bits";
            return info;
        }
    }
    info.kind = TargetKind::Typed;
    info.reason = Reason::OpUnsupported;
    info.detail.clear();
    return info;
}

bool Lowerer::check_mmx_instruction(std::size_t index) {
    const DecodedInsn& insn = insns_[index];
    InsnState& state = states_[index];
    const auto fail = [&](Reason reason, const std::string& detail) {
        state.manual_pre = true;
        state.pre_reason = reason;
        state.pre_detail = detail;
        return false;
    };
    const MmxDesc* desc = find_mmx_desc(insn.mnemonic);
    if (desc == nullptr) {
        return fail(Reason::FormUnsupported, "not an mmx instruction");
    }
    if (insn.lock) return fail(Reason::AtomicOp, "atomic prefix");
    if (insn.rep != 0) {
        return fail(Reason::FormUnsupported, "rep prefix on mmx instruction");
    }
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return fail(Reason::FormUnsupported, "non-legacy mmx encoding");
    }
    if (desc->kind == MmxKind::Emms) {
        if (insn.operand_count != 0) {
            return fail(Reason::FormUnsupported, "emms operand count");
        }
        return true;
    }
    if (insn.operand_count != 2) {
        return fail(Reason::FormUnsupported, "mmx operand count");
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    const auto reg_is = [](const Operand& operand, RegClass cls) {
        return operand.kind == OperandKind::Reg && operand.reg.cls == cls;
    };
    const auto mm_is = [&](const Operand& operand) {
        return reg_is(operand, RegClass::Mm);
    };
    const auto mem_is = [](const Operand& operand) {
        return operand.kind == OperandKind::Mem;
    };
    const auto immediate_is = [](const Operand& operand) {
        return operand.kind == OperandKind::Imm;
    };

    // Shared two-operand validation: only MMX registers, 32-bit GPRs, a
    // memory operand and (for shifts) an 8-bit immediate are permitted.  Each
    // memory operand is planned here, which also enforces frame-slot bounds.
    for (u8 i = 0; i < 2; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Reg) {
            if (operand.reg.cls == RegClass::Mm) {
                if (operand.reg.index >= 8) {
                    return fail(Reason::FormUnsupported, "mmx register index");
                }
                continue;
            }
            if (operand.reg.cls == RegClass::Gpr32) {
                if (operand.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "mmx gpr width");
                }
                continue;
            }
            return fail(Reason::FormUnsupported, "mmx register class");
        }
        if (operand.kind == OperandKind::Mem) {
            const MemPlan plan = plan_memory(insn, operand, false);
            if (!plan.ok) return fail(plan.reason, plan.detail);
            continue;
        }
        if (operand.kind == OperandKind::Imm) continue;
        return fail(Reason::FormUnsupported, "mmx operand kind");
    }

    switch (desc->kind) {
        case MmxKind::Movq: {
            // Zydis reports operand sizes for MMX registers that are not
            // uniformly 64 (e.g. punpcklbw's source is 32), so only memory
            // operands are width-checked; the MMX register class is the
            // semantic key.
            if (mm_is(dst) &&
                (mm_is(src) || (mem_is(src) && src.width_bits == 64))) {
                return true;
            }
            if (mem_is(dst) && dst.width_bits == 64 && mm_is(src)) {
                return true;
            }
            return fail(Reason::FormUnsupported, "movq operand form");
        }
        case MmxKind::Movd: {
            if (mm_is(dst) &&
                ((reg_is(src, RegClass::Gpr32) && src.width_bits == 32) ||
                 (mem_is(src) && src.width_bits == 32))) {
                return true;
            }
            if (((reg_is(dst, RegClass::Gpr32) && dst.width_bits == 32) ||
                 (mem_is(dst) && dst.width_bits == 32)) &&
                mm_is(src)) {
                return true;
            }
            return fail(Reason::FormUnsupported, "movd operand form");
        }
        case MmxKind::Psllw:
        case MmxKind::Psrlw:
        case MmxKind::Psraw:
        case MmxKind::Psrlq: {
            if (!mm_is(dst)) {
                return fail(Reason::FormUnsupported, "mmx shift destination");
            }
            if (mm_is(src)) return true;
            if (mem_is(src)) {
                if (src.width_bits != 64) {
                    return fail(Reason::FormUnsupported, "mmx shift count width");
                }
                return true;
            }
            if (immediate_is(src) && src.imm_width_bits == 8) return true;
            return fail(Reason::FormUnsupported, "mmx shift source");
        }
        case MmxKind::Emms:
            return true;
        default:
            break;
    }

    // Packed bitwise/arithmetic/compare instructions: dst is always an MMX
    // register and src is an MMX register or a 64-bit memory operand.
    if (!mm_is(dst)) {
        return fail(Reason::FormUnsupported, "mmx destination form");
    }
    if (mm_is(src)) return true;
    if (mem_is(src)) {
        if (src.width_bits != 64) {
            return fail(Reason::FormUnsupported, "mmx memory width");
        }
        return true;
    }
    return fail(Reason::FormUnsupported, "mmx source form");
}

bool Lowerer::check_instruction(std::size_t index) {
    const DecodedInsn& insn = insns_[index];
    InsnState& state = states_[index];
    const auto fail = [&](Reason reason, const std::string& detail) {
        state.manual_pre = true;
        state.pre_reason = reason;
        state.pre_detail = detail;
        return false;
    };

    // An unreachable-block SEH handler restore `mov esp, [ebp - d]` is a local
    // manual spot (frame_modified) rather than a whole-function failure.
    if (is_unreachable_frame_reset(index)) {
        return fail(Reason::FrameModified,
                    "stack-base register write at " + hex_ea(insn.ea));
    }
    // Entry establisher-frame read of an unreachable ___CxxFrameHandler3
    // funclet: dead block ending in the structured trap, no EspRelative spot.
    if (is_seh_handler_stub_establisher_frame_load(index)) {
        return true;
    }

    const X87Desc* x87 = find_x87_desc(insn.mnemonic);
    if (x87 != nullptr) {
        if (insn.lock) {
            return fail(Reason::AtomicOp, "atomic prefix");
        }
        if (insn.rep != 0 || insn.op == Op::Stosd) {
            return fail(Reason::StringOp, "string instruction");
        }
        if (insn.seg_override != SegOverride::None) {
            return fail(Reason::SegmentOverride, "segment override");
        }
        const X87Action action = classify_x87(insn, *x87);
        if (!action.ok) return fail(action.reason, action.detail);
        if (!x87_native_supported(insn, *x87, action)) {
            return fail(Reason::FpOrVector,
                        "x87 instruction has no native double lowering");
        }
        return true;
    }
    if (is_mmx_instruction(insn)) {
        if (insn.lock) return fail(Reason::AtomicOp, "atomic prefix");
        return check_mmx_instruction(index);
    }
    if (insn.fp_or_vector || insn.op == Op::Fld) {
        return fail(Reason::FpOrVector, "floating-point/vector state");
    }
    const bool atomic_like = is_atomic_like(insn);
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (!string_op_lowerable(insn, string_plan,
                                 function_contains_std(insns_))) {
            return fail(Reason::StringOp, "string instruction");
        }
        return true;
    }
    if (is_pause_hint(insn) || is_cpuid_insn(insn)) {
        return true;
    }
    if (insn.rep != 0 || insn.op == Op::Stosd) {
        return fail(Reason::StringOp, "string instruction");
    }
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (is_fsgs_segment(insn.seg_override)) {
        // FS/GS memory operands are lowered to runtime helpers; LEA ignores
        // the segment prefix (its operand is an offset, not a memory access).
        bool has_mem = false;
        for (u8 i = 0; i < insn.operand_count; ++i) {
            if (insn.operands[i].kind == OperandKind::Mem) has_mem = true;
        }
        if (!has_mem) {
            return fail(Reason::SegmentOverride, "segment override");
        }
    }
    if (insn.op == Op::Call) {
        // Direct calls are gated at emission time, when the pending stack
        // arguments are known (P0.2). Indirect calls (S2c) are decided by
        // analyze_indirect_calls(), which validates the target form too.
        return true;
    }
    if (insn.op == Op::Jmp || insn.op == Op::Jcc || insn.op == Op::Ret ||
        insn.op == Op::Int3) {
        // Control transfers are handled by handle_control (manual branches
        // become explicit spots there).
        if (insn.op == Op::Ret && insn.operand_count > 1) {
            return fail(Reason::FormUnsupported, "ret operand count");
        }
        if (insn.op == Op::Ret && insn.operand_count == 1) {
            if (insn.operands[0].kind != OperandKind::Imm ||
                insn.operands[0].width_bits != 16) {
                return fail(Reason::FormUnsupported, "ret immediate");
            }
        }
        return true;
    }
    if (!op_supported(insn.op) && !atomic_like) {
        return fail(Reason::OpUnsupported,
                    std::string("unsupported op ") + op_name(insn.op));
    }
    if (insn.op == Op::Leave) {
        return true;
    }

    const bool is_lea = insn.op == Op::Lea;
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Pointer) {
            return fail(Reason::FormUnsupported, "pointer operand");
        }
        if (operand.kind == OperandKind::Reg) {
            if (!is_reg_class_supported(operand.reg)) {
                return fail(Reason::FormUnsupported, "register class");
            }
            const u8 expected =
                operand.reg.cls == RegClass::Gpr8
                    ? 8
                    : (operand.reg.cls == RegClass::Gpr16 ? 16 : 32);
            if (operand.width_bits != expected) {
                return fail(Reason::FormUnsupported, "register width");
            }
        }
        if (operand.kind == OperandKind::Mem) {
            const MemPlan plan = plan_memory(insn, operand, is_lea);
            if (!plan.ok) return fail(plan.reason, plan.detail);
        }
    }

    if (atomic_like) {
        if (!is_supported_atomic_form(insn)) {
            return fail(Reason::AtomicOp, "atomic form not supported");
        }
        for (u8 i = 0; i < insn.operand_count; ++i) {
            if (insn.operands[i].kind != OperandKind::Mem) continue;
            const MemPlan plan = plan_memory(insn, insn.operands[i], false);
            if (!plan.ok) return fail(plan.reason, plan.detail);
            if (plan.kind != MemPlan::Kind::General) {
                return fail(Reason::AtomicOp, "atomic memory location");
            }
        }
        return true;
    }

    const auto is_reg = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg;
    };
    const auto is_mem = [](const Operand& operand) {
        return operand.kind == OperandKind::Mem;
    };
    const auto is_imm = [](const Operand& operand) {
        return operand.kind == OperandKind::Imm;
    };
    const auto width_ok = [](u8 width) {
        return width == 8 || width == 16 || width == 32;
    };

    switch (insn.op) {
        case Op::Nop:
            return true;
        case Op::Not: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "not operand count");
            }
            const Operand& dst = insn.operands[0];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "not destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "not width");
            }
            return true;
        }
        case Op::Cdq:
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported, "cdq operands");
            }
            return true;
        case Op::Mov: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "mov operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst)) || is_imm(dst)) {
                return fail(Reason::FormUnsupported, "mov destination");
            }
            const u8 width = dst.width_bits;
            if (!width_ok(width)) {
                return fail(Reason::FormUnsupported, "mov width");
            }
            if (is_imm(src)) return true;
            if (is_mem(src) && is_mem(dst)) {
                return fail(Reason::FormUnsupported, "memory-to-memory mov");
            }
            if ((is_reg(src) || is_mem(src)) && src.width_bits != width) {
                return fail(Reason::FormUnsupported, "mov source width");
            }
            return true;
        }
        case Op::Movzx: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "movzx operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "movzx destination");
            }
            if (is_reg(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movzx source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movzx source width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "movzx source");
        }
        case Op::Movsx: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "movsx operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "movsx destination");
            }
            if (is_reg(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movsx source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if ((src.width_bits != 8 && src.width_bits != 16) ||
                    src.width_bits >= dst.width_bits) {
                    return fail(Reason::FormUnsupported, "movsx source width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "movsx source");
        }
        case Op::Lea: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "lea operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32) {
                return fail(Reason::FormUnsupported, "lea destination");
            }
            if (!is_mem(src)) {
                return fail(Reason::FormUnsupported, "lea source");
            }
            return true;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Adc: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "binary operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "binary destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "binary width");
            }
            if (insn.op == Op::Adc && dst.width_bits != 32) {
                return fail(Reason::FormUnsupported, "adc width");
            }
            if (is_imm(src)) {
                if (insn.op == Op::Adc && src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "adc immediate width");
                }
                return true;
            }
            if ((is_reg(src) || is_mem(src)) && src.width_bits != dst.width_bits) {
                return fail(Reason::FormUnsupported, "binary source width");
            }
            if (is_imm(src) || is_reg(src) || is_mem(src)) return true;
            return fail(Reason::FormUnsupported, "binary source");
        }
        case Op::Inc:
        case Op::Dec:
        case Op::Neg: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "unary operand count");
            }
            const Operand& dst = insn.operands[0];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "unary destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "unary width");
            }
            return true;
        }
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "shift operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst))) {
                return fail(Reason::FormUnsupported, "shift destination");
            }
            if (!width_ok(dst.width_bits)) {
                return fail(Reason::FormUnsupported, "shift width");
            }
            if (is_reg(src)) {
                // x86 variable shifts use CL. Other register counts are not a
                // form the decoder can produce for these opcodes.
                if (src.reg.cls != RegClass::Gpr8 || src.reg.index != 1) {
                    return fail(Reason::FormUnsupported,
                                "variable shift count register");
                }
                return true;
            }
            if (!is_imm(src)) {
                return fail(Reason::FormUnsupported, "shift count form");
            }
            return true;
        }
        case Op::Shld:
        case Op::Shrd: {
            if (insn.operand_count != 3) {
                return fail(Reason::FormUnsupported,
                            "double shift operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const Operand& count = insn.operands[2];
            if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32 ||
                dst.width_bits != 32) {
                return fail(Reason::FormUnsupported,
                            "double shift destination");
            }
            if (!is_reg(src) || src.reg.cls != RegClass::Gpr32 ||
                src.width_bits != 32) {
                return fail(Reason::FormUnsupported, "double shift source");
            }
            if (is_reg(count)) {
                if (count.reg.cls != RegClass::Gpr8 || count.reg.index != 1) {
                    return fail(Reason::FormUnsupported,
                                "double shift count register");
                }
                return true;
            }
            if (!is_imm(count) || count.imm_relative) {
                return fail(Reason::FormUnsupported,
                            "double shift count form");
            }
            return true;
        }
        case Op::Rcr: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "rcr operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!(is_reg(dst) || is_mem(dst)) || dst.width_bits != 32) {
                return fail(Reason::FormUnsupported, "rcr destination");
            }
            if (!is_imm(count) || count.imm_relative) {
                return fail(Reason::FormUnsupported, "rcr count form");
            }
            return true;
        }
        case Op::Sahf:
        case Op::Xlat: {
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported,
                            insn.op == Op::Sahf ? "sahf operand count"
                                                : "xlat operand count");
            }
            if (insn.address_size_override ||
                insn.address_width_bits != 32) {
                return fail(Reason::FormUnsupported, "address width");
            }
            return true;
        }
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc: {
            if (insn.operand_count != 2) {
                return fail(Reason::FormUnsupported, "bit test operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& bit = insn.operands[1];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr32 ||
                    dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test destination");
                }
            } else if (is_mem(dst)) {
                if (dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test memory width");
                }
            } else {
                return fail(Reason::FormUnsupported,
                            "bit test destination");
            }
            if (is_reg(bit)) {
                if (bit.reg.cls != RegClass::Gpr32 || bit.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bit test index register");
                }
                return true;
            }
            if (!is_imm(bit) || bit.imm_relative) {
                return fail(Reason::FormUnsupported, "bit test index form");
            }
            return true;
        }
        case Op::Cwde:
        case Op::Cbw:
        case Op::Cwd:
        case Op::Bswap: {
            if (insn.op == Op::Bswap) {
                if (insn.operand_count != 1) {
                    return fail(Reason::FormUnsupported,
                                "bswap operand count");
                }
                const Operand& dst = insn.operands[0];
                if (!is_reg(dst) || dst.reg.cls != RegClass::Gpr32 ||
                    dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported,
                                "bswap destination");
                }
                return true;
            }
            if (insn.operand_count != 0) {
                return fail(Reason::FormUnsupported,
                            "sign extension operand count");
            }
            if (insn.op == Op::Cwde && insn.operand_size_override) {
                return fail(Reason::FormUnsupported,
                            "cwde operand size override");
            }
            if ((insn.op == Op::Cbw || insn.op == Op::Cwd) &&
                !insn.operand_size_override) {
                return fail(Reason::FormUnsupported,
                            "16-bit sign extension form");
            }
            return true;
        }
        case Op::Setcc: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "setcc operand count");
            }
            const Operand& dst = insn.operands[0];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr8) {
                    return fail(Reason::FormUnsupported, "setcc destination");
                }
                return true;
            }
            if (is_mem(dst)) {
                if (dst.width_bits != 8) {
                    return fail(Reason::FormUnsupported, "setcc width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "setcc destination");
        }
        case Op::Imul: {
            if (insn.operand_count == 1) {
                const Operand& src = insn.operands[0];
                if (is_reg(src)) {
                    if (src.reg.cls != RegClass::Gpr32 ||
                        src.width_bits != 32) {
                        return fail(Reason::FormUnsupported,
                                    "imul source width");
                    }
                    return true;
                }
                if (is_mem(src)) {
                    if (src.width_bits != 32) {
                        return fail(Reason::FormUnsupported,
                                    "imul memory width");
                    }
                    return true;
                }
                return fail(Reason::FormUnsupported, "imul source");
            }
            if (insn.operand_count != 2 && insn.operand_count != 3) {
                return fail(Reason::FormUnsupported, "imul operand count");
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_reg(dst) || (dst.reg.cls != RegClass::Gpr32 &&
                                 dst.reg.cls != RegClass::Gpr16)) {
                return fail(Reason::FormUnsupported, "imul destination");
            }
            if (is_reg(src)) {
                if (src.width_bits != dst.width_bits) {
                    return fail(Reason::FormUnsupported, "imul source width");
                }
            } else if (is_mem(src)) {
                if (src.width_bits != dst.width_bits) {
                    return fail(Reason::FormUnsupported, "imul memory width");
                }
            } else {
                return fail(Reason::FormUnsupported, "imul source");
            }
            if (insn.operand_count == 3) {
                const Operand& imm = insn.operands[2];
                if (!is_imm(imm) || imm.width_bits != 32 ||
                    (imm.imm_width_bits != 8 && imm.imm_width_bits != 32)) {
                    return fail(Reason::FormUnsupported, "imul immediate");
                }
            }
            return true;
        }
        case Op::Mul:
        case Op::Div:
        case Op::Idv: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "mul operand count");
            }
            const Operand& src = insn.operands[0];
            if (is_reg(src)) {
                if (src.reg.cls != RegClass::Gpr32) {
                    return fail(Reason::FormUnsupported, "mul source width");
                }
                return true;
            }
            if (is_mem(src)) {
                if (src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "mul memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "mul source");
        }
        case Op::Push: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "push operand count");
            }
            const Operand& src = insn.operands[0];
            if (is_reg(src)) {
                if (src.reg.cls != RegClass::Gpr32 &&
                    src.reg.cls != RegClass::Gpr16) {
                    return fail(Reason::FormUnsupported, "push register width");
                }
                return true;
            }
            if (is_imm(src)) return true;
            if (is_mem(src)) {
                if (src.width_bits != 16 && src.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "push memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "push operand");
        }
        case Op::Pop: {
            if (insn.operand_count != 1) {
                return fail(Reason::FormUnsupported, "pop operand count");
            }
            const Operand& dst = insn.operands[0];
            if (is_reg(dst)) {
                if (dst.reg.cls != RegClass::Gpr32 &&
                    dst.reg.cls != RegClass::Gpr16) {
                    return fail(Reason::FormUnsupported, "pop register width");
                }
                return true;
            }
            if (is_mem(dst)) {
                if (dst.width_bits != 16 && dst.width_bits != 32) {
                    return fail(Reason::FormUnsupported, "pop memory width");
                }
                return true;
            }
            return fail(Reason::FormUnsupported, "pop operand");
        }
        default:
            return fail(Reason::OpUnsupported,
                        std::string("unsupported op ") + op_name(insn.op));
    }
}

// Entry-ESP depth (D = current ESP - entry ESP). Only a function with a
// CFG-proven, consistent D at a program point can map an [esp+disp] access
// back to a declared entry stack argument slot (frameless only; see
// classify_esp_stack_arg) or prove ESP == entry ESP at a tail `jmp`
// (emit_tail_call entry-stack forwarding, also for StandardEbp/EhEbp).
// Anything unknown (join conflict, unmodelled stack write, call with unknown
// cleanup, unreachable block, non-convergence) stays unknown and keeps the
// previous fail-closed classification.
void Lowerer::analyze_esp_depth() {
    esp_depth_active_ = false;
    esp_delta_before_.assign(insns_.size(), 0);
    esp_delta_known_.assign(insns_.size(), false);
    if (in_.facts == nullptr ||
        (in_.facts->frame != abi::BodyFrameKind::Frameless &&
         in_.facts->frame != abi::BodyFrameKind::StandardEbp &&
         in_.facts->frame != abi::BodyFrameKind::EhEbp)) {
        return;
    }
    esp_depth_active_ = true;
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    if (n == 0 || nb == 0 || entry_block_ == kNpos ||
        entry_block_ >= nb) {
        esp_depth_active_ = false;
        return;
    }
    // Three-point lattice: 0 = bottom (no value seen yet), 1 = known delta,
    // 2 = top (conflict / unknown). Bottom lets a loop header start from its
    // entry edge and only turns top when a back edge actually disagrees;
    // top is absorbing and fail-closed.
    struct DepthState {
        int kind = 0;
        std::int64_t delta = 0;
    };
    const auto known_state = [](std::int64_t delta) {
        DepthState s;
        s.kind = 1;
        s.delta = delta;
        return s;
    };
    const auto top_state = []() {
        DepthState s;
        s.kind = 2;
        return s;
    };
    const auto same_state = [](const DepthState& a, const DepthState& b) {
        return a.kind == b.kind && (a.kind != 1 || a.delta == b.delta);
    };
    const auto meet_state = [](const DepthState& a, const DepthState& b) {
        if (a.kind == 0) return b;
        if (b.kind == 0) return a;
        if (a.kind == 2 || b.kind == 2) return DepthState{2, 0};
        if (a.delta == b.delta) return a;
        return DepthState{2, 0};
    };
    // stack_width_bits is the stack-pointer width, not the push/pop operand
    // width. A 16-bit `push ax` / `pop ax` (66 prefix) in 32-bit code must
    // not be charged 4 bytes; only plain 32-bit pushes/pops are modelled.
    // A 32-bit `push imm8` is sign-extended and still moves ESP by 4.
    const auto stack_bytes = [](const DecodedInsn& insn,
                                std::int64_t* bytes) -> bool {
        if (insn.stack_width_bits != 0 && insn.stack_width_bits != 32) {
            return false;
        }
        if (insn.operand_width_bits != 32) return false;
        if (insn.operand_count != 1) return false;
        const Operand& op = insn.operands[0];
        if (insn.op == Op::Push) {
            const bool plain32 = op.width_bits == 32;
            const bool imm8 = op.kind == OperandKind::Imm &&
                              op.width_bits == 8;
            if (!plain32 && !imm8) return false;
            *bytes = 4;
            return true;
        }
        if (insn.op == Op::Pop) {
            if (op.width_bits != 32) return false;
            *bytes = 4;
            return true;
        }
        return false;
    };
    const auto mem_uses_esp = [](const Operand& operand) {
        if (operand.kind != OperandKind::Mem) return false;
        const MemOperand& mem = operand.mem;
        const bool base_esp =
            mem.has_base && mem.base.cls == RegClass::Gpr32 &&
            mem.base.index == 4;
        const bool index_esp =
            mem.has_index && mem.index.cls == RegClass::Gpr32 &&
            mem.index.index == 4;
        return base_esp || index_esp;
    };
    const auto transfer = [&](std::size_t idx, DepthState state) {
        const DecodedInsn& insn = insns_[idx];
        if (state.kind != 1) return state;
        switch (insn.op) {
            case Op::Push: {
                std::int64_t bytes = 0;
                if (!stack_bytes(insn, &bytes)) return top_state();
                state.delta -= bytes;
                return state;
            }
            case Op::Pop: {
                if (insn.operand_count == 1 &&
                    insn.operands[0].kind == OperandKind::Reg &&
                    (insn.operands[0].reg.cls == RegClass::Gpr32 ||
                     insn.operands[0].reg.cls == RegClass::Gpr16) &&
                    insn.operands[0].reg.index == 4) {
                    // pop esp / pop sp assigns a new stack pointer value.
                    return top_state();
                }
                if (insn.operand_count == 1 &&
                    mem_uses_esp(insn.operands[0])) {
                    // POP's memory EA is evaluated after the increment.
                    return top_state();
                }
                std::int64_t bytes = 0;
                if (!stack_bytes(insn, &bytes)) return top_state();
                state.delta += bytes;
                return state;
            }
            case Op::Call: {
                bool known = false;
                const u32 words = callee_stack_effect(idx, &known);
                if (!known) return top_state();
                state.delta += static_cast<std::int64_t>(words) * 4;
                return state;
            }
            case Op::Leave:
                return top_state();
            default:
                break;
        }
        if (is_unmodeled_stack_effect(insn)) return top_state();
        if (is_self_mov_noop_insn(insn) || is_self_lea_noop_insn(insn)) {
            return state;
        }
        if (is_sub_add_esp_imm(insn)) {
            // esp_imm_delta is a depth increase; D moves the other way.
            state.delta -= esp_imm_delta(insn);
            return state;
        }
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind != OperandKind::Reg || !op.write) continue;
            if (op.reg.cls != RegClass::Gpr32 &&
                op.reg.cls != RegClass::Gpr16) {
                continue;
            }
            if (op.reg.index == 4) return top_state();
        }
        return state;
    };
    std::vector<DepthState> block_in(nb);
    std::vector<DepthState> block_out(nb);
    bool changed = true;
    std::size_t iterations = 0;
    const std::size_t limit = nb * 8u + 64u;
    bool converged = false;
    while (changed) {
        if (iterations++ > limit) break;
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            DepthState in;
            if (b == entry_block_) in = known_state(0);
            for (const std::size_t pred : block_preds_[b]) {
                if (pred >= nb || !blocks_[pred].reachable) continue;
                in = meet_state(in, block_out[pred]);
            }
            if (!same_state(in, block_in[b])) {
                block_in[b] = in;
                changed = true;
            }
            DepthState out = in;
            if (blocks_[b].end > n) out = top_state();
            for (std::size_t i = blocks_[b].begin;
                 out.kind != 2 && i < blocks_[b].end && i < n; ++i) {
                out = transfer(i, out);
            }
            if (!same_state(out, block_out[b])) {
                block_out[b] = out;
                changed = true;
            }
        }
        converged = !changed;
    }
    if (!converged) {
        esp_delta_known_.assign(n, false);
        return;
    }
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        DepthState state = block_in[b];
        for (std::size_t i = blocks_[b].begin;
             i < blocks_[b].end && i < n; ++i) {
            bool before_known = state.kind == 1;
            if (before_known && insns_[i].op == Op::Pop &&
                insns_[i].operand_count == 1 &&
                mem_uses_esp(insns_[i].operands[0])) {
                before_known = false;
            }
            esp_delta_known_[i] = before_known;
            if (before_known) esp_delta_before_[i] = state.delta;
            state = transfer(i, state);
        }
    }
}

// Must-defined GPR analysis over the decoded CFG: gpr_def_before_[i] is the
// mask of tracked GPRs (eax/ecx/edx/ebx/esi/edi) that every reachable path
// from entry has written with a full 32-bit definition before instruction i
// executes. Structural instructions are skipped (the emitter does not assign
// their decoded destination), manual instructions define all their written
// GPRs to zero, and calls do not count as register definitions (the generated
// local for ECX/EDX is not rewritten by a call). Non-convergence leaves every
// reachable block at mask 0 (fail-closed for register-input forwarding).
void Lowerer::analyze_gpr_definitions() {
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    gpr_def_before_.assign(n, 0);
    if (n == 0 || nb == 0) return;
    const u8 kTracked = static_cast<u8>(
        gpr_bit(0) | gpr_bit(1) | gpr_bit(2) | gpr_bit(3) | gpr_bit(6) |
        gpr_bit(7));
    std::vector<u8> defs(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i < states_.size() && states_[i].structural) continue;
        const DecodedInsn& insn = insns_[i];
        if (i < states_.size() && states_[i].manual_pre) {
            defs[i] = static_cast<u8>(insn.gpr_write_mask & kTracked);
            continue;
        }
        u8 def = 0;
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind == OperandKind::Reg && op.write &&
                op.reg.cls == RegClass::Gpr32 && op.width_bits == 32 &&
                op.reg.index < 8) {
                def |= gpr_bit(op.reg.index);
            }
        }
        if (insn.operand_width_bits == 32) {
            switch (insn.op) {
                case Op::Mul:
                case Op::Div:
                case Op::Idv:
                    def |= static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                    break;
                case Op::Imul:
                    if (insn.operand_count <= 1) {
                        def |= static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                    }
                    break;
                case Op::Cdq:
                    def |= gpr_bit(2);
                    break;
                case Op::Cwde:
                    def |= gpr_bit(0);
                    break;
                default:
                    break;
            }
        }
        defs[i] = static_cast<u8>(def & kTracked);
    }
    std::vector<u8> block_in(nb, 0);
    std::vector<u8> block_out(nb, 0);
    for (std::size_t b = 0; b < nb; ++b) {
        if (blocks_[b].reachable) block_in[b] = kTracked;
    }
    if (entry_block_ < nb && blocks_[entry_block_].reachable) {
        block_in[entry_block_] = 0;
    }
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < nb * 8u + 64u) {
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            u8 in = 0;
            if (b != entry_block_) {
                in = kTracked;
                bool any = false;
                for (const std::size_t pred : block_preds_[b]) {
                    if (pred >= nb || !blocks_[pred].reachable) continue;
                    if (!any) {
                        in = block_out[pred];
                        any = true;
                    } else {
                        in &= block_out[pred];
                    }
                }
                if (!any) in = kTracked;
            }
            if (in != block_in[b]) {
                block_in[b] = in;
                changed = true;
            }
            u8 out = in;
            const std::size_t begin = blocks_[b].begin;
            const std::size_t end = std::min(blocks_[b].end, n);
            for (std::size_t i = begin; i < end; ++i) out |= defs[i];
            if (out != block_out[b]) {
                block_out[b] = out;
                changed = true;
            }
        }
    }
    const bool converged = !changed;
    for (std::size_t b = 0; b < nb; ++b) {
        u8 state = (blocks_[b].reachable && converged) ? block_in[b] : 0;
        const std::size_t begin = blocks_[b].begin;
        const std::size_t end = std::min(blocks_[b].end, n);
        for (std::size_t i = begin; i < end; ++i) {
            gpr_def_before_[i] = state;
            state |= defs[i];
        }
    }
}

// Must-defined GPR analysis for indirect-call target registers: unlike the
// tail-jump-only gpr_def_before_ above, this seeds the caller ABI's declared
// entry registers and counts call return-kind definitions. A register is set
// only when every reachable path from the entry has defined it; each block
// entry is the intersection of all reachable predecessor outs (must-def).
// Non-convergence leaves every reachable instruction undefined (fail closed).
void Lowerer::analyze_call_target_definitions() {
    const std::size_t n = insns_.size();
    const std::size_t nb = blocks_.size();
    call_target_def_before_.assign(n, 0);
    if (n == 0 || nb == 0) return;
    const u8 kTracked = static_cast<u8>(
        gpr_bit(0) | gpr_bit(1) | gpr_bit(2) | gpr_bit(3) | gpr_bit(6) |
        gpr_bit(7));
    std::vector<u8> defs(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Call) {
            u8 def = 0;
            switch (effective_return_kind(call_return_kind(i))) {
                case abi::ReturnKind::U64:
                    def = static_cast<u8>(gpr_bit(0) | gpr_bit(2));
                    break;
                case abi::ReturnKind::Void:
                case abi::ReturnKind::Double:
                    break;
                case abi::ReturnKind::U32:
                case abi::ReturnKind::Unknown:
                default:
                    def = gpr_bit(0);
                    break;
            }
            defs[i] = def;
        } else {
            defs[i] = static_cast<u8>(insn.gpr_write_mask & kTracked);
        }
    }
    u8 entry_seed = 0;
    if (have_abi_ && abi_ != nullptr) {
        if (abi_->eax) entry_seed |= gpr_bit(0);
        if (abi_->ecx) entry_seed |= gpr_bit(1);
        if (abi_->edx) entry_seed |= gpr_bit(2);
        if (abi_->ebx) entry_seed |= gpr_bit(3);
        if (abi_->esi) entry_seed |= gpr_bit(6);
        if (abi_->edi) entry_seed |= gpr_bit(7);
    }
    std::vector<u8> block_in(nb, 0);
    std::vector<u8> block_out(nb, 0);
    // Must-def starts at the top of the lattice so a loop backedge only
    // removes definitions that are truly missing on every path; the entry
    // block is pinned to the declared caller ABI seed below.
    for (std::size_t b = 0; b < nb; ++b) {
        if (!blocks_[b].reachable) continue;
        block_in[b] = kTracked;
        block_out[b] = kTracked;
    }
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < nb * 8u + 64u) {
        changed = false;
        for (std::size_t b = 0; b < nb; ++b) {
            if (!blocks_[b].reachable) continue;
            u8 in = 0;
            if (b == entry_block_) {
                in = entry_seed;
            } else {
                bool any = false;
                for (const std::size_t pred : block_preds_[b]) {
                    if (pred >= nb || !blocks_[pred].reachable) continue;
                    if (!any) {
                        in = block_out[pred];
                        any = true;
                    } else {
                        in &= block_out[pred];
                    }
                }
                if (!any) in = kTracked;
            }
            if (in != block_in[b]) {
                block_in[b] = in;
                changed = true;
            }
            u8 out = in;
            const std::size_t begin = blocks_[b].begin;
            const std::size_t end = std::min(blocks_[b].end, n);
            for (std::size_t i = begin; i < end; ++i) out |= defs[i];
            if (out != block_out[b]) {
                block_out[b] = out;
                changed = true;
            }
        }
    }
    const bool converged = !changed;
    for (std::size_t b = 0; b < nb; ++b) {
        u8 state = (blocks_[b].reachable && converged) ? block_in[b] : 0;
        const std::size_t begin = blocks_[b].begin;
        const std::size_t end = std::min(blocks_[b].end, n);
        for (std::size_t i = begin; i < end; ++i) {
            call_target_def_before_[i] = state;
            state |= defs[i];
        }
    }
}

bool Lowerer::classify_esp_stack_arg(const DecodedInsn& insn,
                                     const MemOperand& mem, u8 access_bits,
                                     u32* stack_off,
                                     u8* byte_offset) const {
    if (!esp_depth_active_ || in_.facts == nullptr ||
        in_.facts->frame != abi::BodyFrameKind::Frameless) {
        return false;
    }
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || insn.op == Op::Lea) return false;
    if (mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None) return false;
    if (mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return false;
    }
    const auto index_it = index_by_ea_.find(insn.ea);
    if (index_it == index_by_ea_.end()) return false;
    const std::size_t index = index_it->second;
    if (index >= esp_delta_known_.size() || !esp_delta_known_[index]) {
        return false;
    }
    const std::int64_t rel =
        static_cast<std::int64_t>(mem.disp) + esp_delta_before_[index];
    if (rel < 4) return false;
    const std::int64_t relative = rel - 4;
    if (relative > 0x7fffffffll) return false;
    const u32 offset = static_cast<u32>((relative / 4) * 4);
    const u8 in_slot = static_cast<u8>(relative % 4);
    u32 declared_width = 32;
    if (!find_declared_stack_param(offset, &declared_width)) return false;
    if (declared_width > 32) return false;
    const u8 width = access_bits == 0 ? 32 : access_bits;
    if (width != 8 && width != 16 && width != 32) return false;
    if (static_cast<u32>(in_slot) * 8u + width > 32u) return false;
    *stack_off = offset;
    *byte_offset = in_slot;
    return true;
}

bool Lowerer::classify_esp_x87_stack_arg(const DecodedInsn& insn,
                                         const MemOperand& mem,
                                         u8 access_bits, u32* arg_off,
                                         u8* arg_width, u8* shift_bits) const {
    if (!esp_depth_active_ || in_.facts == nullptr ||
        in_.facts->frame != abi::BodyFrameKind::Frameless) {
        return false;
    }
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || insn.op == Op::Lea) return false;
    if (mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None) return false;
    if (mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return false;
    }
    const auto index_it = index_by_ea_.find(insn.ea);
    if (index_it == index_by_ea_.end()) return false;
    const std::size_t index = index_it->second;
    if (index >= esp_delta_known_.size() || !esp_delta_known_[index]) {
        return false;
    }
    const std::int64_t rel =
        static_cast<std::int64_t>(mem.disp) + esp_delta_before_[index];
    if (rel < 4) return false;
    const std::int64_t relative = rel - 4;
    if (relative > 0x7fffffffll) return false;
    return find_x87_stack_arg(static_cast<u32>(relative), access_bits,
                              arg_off, arg_width, shift_bits);
}

// A write-only [esp+disp] access that lands exactly on a current pending
// slot may be lowered as an assignment to that slot's stable C++ lvalue.
// Entry stack parameters of a frameless function keep precedence, depth must
// be statically known, and 64-bit form is only admitted for x87 stores (two
// adjacent 32-bit slots).
bool Lowerer::esp_pending_alias_info(const DecodedInsn& insn,
                                     const Operand& operand,
                                     std::int64_t* low_depth, u8* lanes,
                                     u8* width_bits) const {
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    const bool is_x87 = find_x87_desc(insn.mnemonic) != nullptr;
    if (width == 64 && !is_x87) return false;
    const MemOperand& mem = operand.mem;
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if ((mem.disp % 4) != 0) return false;
    const auto it = index_by_ea_.find(insn.ea);
    if (it == index_by_ea_.end()) return false;
    const std::size_t index = it->second;
    if (!esp_depth_active_ || index >= esp_delta_known_.size() ||
        !esp_delta_known_[index]) {
        return false;
    }
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::Frameless) {
        if (is_x87) {
            u32 arg_off = 0;
            u8 arg_width = 32;
            u8 shift_bits = 0;
            if (classify_esp_x87_stack_arg(insn, mem, width, &arg_off,
                                           &arg_width, &shift_bits)) {
                return false;
            }
        } else {
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (classify_esp_stack_arg(insn, mem, width, &stack_off,
                                       &byte_offset)) {
                return false;
            }
        }
    }
    *low_depth = esp_delta_before_[index] + mem.disp;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

// Shape check for a write-only [esp+disp] that may address an active pending
// slot or a caller-cleanup residual slot. Unlike esp_pending_alias_info this
// does not require an absolute entry-ESP depth: the pending/cleanup stacks are
// contiguous from the current ESP, so the offset itself names the slot.
// Entry-stack arguments of a frameless function keep precedence.
bool Lowerer::esp_relative_pending_write_shape(const DecodedInsn& insn,
                                               const Operand& operand,
                                               u8* width_bits) const {
    // POP evaluates its destination EA after the increment: the pre-POP
    // stack depth must not be used to alias an [esp+disp] destination.
    if (insn.op == Op::Pop) return false;
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    if (width == 64 && find_x87_desc(insn.mnemonic) == nullptr) return false;
    const MemOperand& mem = operand.mem;
    if (!(mem.has_base && mem.base.cls == RegClass::Gpr32 &&
          mem.base.index == 4)) {
        return false;
    }
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if (mem.disp < 0 || (mem.disp % 4) != 0) return false;
    if (in_.facts != nullptr &&
        in_.facts->frame == abi::BodyFrameKind::Frameless) {
        if (find_x87_desc(insn.mnemonic) != nullptr) {
            u32 arg_off = 0;
            u8 arg_width = 32;
            u8 shift_bits = 0;
            if (classify_esp_x87_stack_arg(insn, mem, width, &arg_off,
                                           &arg_width, &shift_bits)) {
                return false;
            }
        } else {
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (classify_esp_stack_arg(insn, mem, width, &stack_off,
                                       &byte_offset)) {
                return false;
            }
        }
    }
    *width_bits = width;
    return true;
}

bool Lowerer::esp_pending_relative_slot(const Operand& operand,
                                        std::size_t* low_index, u8* lanes,
                                        u8* width_bits) const {
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    const MemOperand& mem = operand.mem;
    if (mem.disp < 0 || (mem.disp % 4) != 0) return false;
    const std::size_t off =
        static_cast<std::size_t>(mem.disp / 4);
    if (off >= pending_.size()) return false;
    const std::size_t low = pending_.size() - 1 - off;
    if (pending_[low].width_bits != 32 || pending_[low].value.empty()) {
        return false;
    }
    if (width == 64) {
        if (low == 0) return false;
        if (pending_[low - 1].width_bits != 32 ||
            pending_[low - 1].value.empty()) {
            return false;
        }
    }
    *low_index = low;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

// Reserve-block alias: a write-only [esp+disp] inside a recognized
// `sub esp, N` out-argument block addresses reserved slot
// `(disp - pushes_since_sub) / 4`. This is a pure block-local stack-relative
// mapping and stays valid even when the function-wide entry-ESP depth is not
// statically known.
bool Lowerer::reserve_pending_slot_info(const DecodedInsn& insn,
                                        const Operand& operand,
                                        std::size_t* owner,
                                        std::int64_t* push_bytes,
                                        std::size_t* low_slot, u8* lanes,
                                        u8* width_bits) const {
    if (operand.kind != OperandKind::Mem || !operand.write ||
        operand.read) {
        return false;
    }
    const u8 width = operand.width_bits == 0 ? 32u : operand.width_bits;
    if (width != 32 && width != 64) return false;
    if (width == 64 && find_x87_desc(insn.mnemonic) == nullptr) return false;
    const MemOperand& mem = operand.mem;
    if (mem.has_index || mem.address_width_bits != 32) return false;
    if (insn.seg_override != SegOverride::None ||
        is_fsgs_segment(mem.segment)) {
        return false;
    }
    if ((mem.disp % 4) != 0) return false;
    const auto it = index_by_ea_.find(insn.ea);
    if (it == index_by_ea_.end()) return false;
    const std::size_t index = it->second;
    if (index >= states_.size()) return false;
    const bool is_esp =
        mem.has_base && mem.base.cls == RegClass::Gpr32 &&
        mem.base.index == 4;
    const bool is_alias =
        states_[index].has_reserve_alias && mem.has_base &&
        mem.base.cls == RegClass::Gpr32 &&
        mem.base.index == states_[index].reserve_alias_reg;
    if (!is_esp && !is_alias) return false;
    const std::size_t sub_owner = states_[index].reserve_owner;
    if (sub_owner == kNpos || sub_owner >= states_.size() ||
        states_[sub_owner].reserve_slots == 0) {
        return false;
    }
    const std::size_t slots = states_[sub_owner].reserve_slots;
    const std::int64_t adj = is_alias
        ? states_[index].reserve_alias_push_bytes
        : states_[index].reserve_push_bytes;
    const std::int64_t relative = mem.disp - adj;
    if (relative < 0 ||
        relative >= static_cast<std::int64_t>(slots) * 4) {
        return false;
    }
    if ((relative % 4) != 0) return false;
    const std::size_t q = static_cast<std::size_t>(relative / 4);
    if (width == 64 && q + 1 >= slots) return false;
    *owner = sub_owner;
    *push_bytes = adj;
    *low_slot = q;
    *lanes = width == 64 ? 2 : 1;
    *width_bits = width;
    return true;
}

void Lowerer::esp_alias_pending_ref_indices(
    const DecodedInsn& insn, std::size_t index,
    const std::vector<PendingRef>& pending,
    std::vector<std::size_t>* out) const {
    (void)index;
    const auto find_depth = [&](std::int64_t depth) -> std::size_t {
        for (std::size_t k = 0; k < pending.size(); ++k) {
            const PendingRef& ref = pending[k];
            if (!ref.depth_known || ref.depth != depth) continue;
            if (pending_width(ref) != 32) continue;
            return k;
        }
        return kNpos;
    };
    for (u8 k = 0; k < insn.operand_count; ++k) {
        const Operand& operand = insn.operands[k];
        if (operand.kind != OperandKind::Mem) continue;
        std::int64_t low_depth = 0;
        u8 lanes = 0;
        u8 width = 0;
        if (!esp_pending_alias_info(insn, operand, &low_depth, &lanes,
                                    &width)) {
            continue;
        }
        const std::size_t low = find_depth(low_depth);
        if (low == kNpos) continue;
        if (lanes == 2) {
            const std::size_t high = find_depth(low_depth + 4);
            if (high == kNpos) continue;
            out->push_back(low);
            out->push_back(high);
        } else {
            out->push_back(low);
        }
    }
}

MemPlan Lowerer::plan_memory(const DecodedInsn& insn, const Operand& operand,
                             bool is_lea) const {
    MemPlan plan;
    if (operand.kind != OperandKind::Mem) {
        plan.ok = false;
        plan.reason = Reason::FormUnsupported;
        plan.detail = "not a memory operand";
        return plan;
    }
    const MemOperand& mem = operand.mem;
    const auto fail = [&](Reason reason, const std::string& detail) {
        plan.ok = false;
        plan.reason = reason;
        plan.detail = detail;
        return plan;
    };
    if (insn.seg_override != SegOverride::None &&
        !is_fsgs_segment(insn.seg_override)) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    const bool insn_fsgs = is_fsgs_segment(insn.seg_override);
    const bool mem_fsgs = is_fsgs_segment(mem.segment);
    if (insn_fsgs && mem_fsgs && insn.seg_override != mem.segment) {
        return fail(Reason::SegmentOverride, "conflicting segment override");
    }
    if (mem.address_width_bits != 32) {
        return fail(Reason::FormUnsupported, "address width");
    }
    if (!is_lea) {
        if (operand.width_bits != 8 && operand.width_bits != 16 &&
            operand.width_bits != 32 && operand.width_bits != 64) {
            return fail(Reason::FormUnsupported, "memory width");
        }
    }
    if (mem.has_base &&
        (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8)) {
        return fail(Reason::FormUnsupported, "address base register");
    }
    if (mem.has_index &&
        (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8)) {
        return fail(Reason::FormUnsupported, "address index register");
    }
    const bool base_ebp = mem.has_base && mem.base.index == 5;
    const bool base_esp = mem.has_base && mem.base.index == 4;
    const bool base_ebx =
        fuzzy_sp_aligned() && mem.has_base && mem.base.index == 3;
    const bool index_ebp = mem.has_index && mem.index.index == 5;
    const bool index_esp = mem.has_index && mem.index.index == 4;
    const bool index_ebx =
        fuzzy_sp_aligned() && mem.has_index && mem.index.index == 3;

    if (is_lea) {
        // Indexed LEA computes a pointer only (width_bytes == 0) and reuses
        // the checked indexed frame offset.  Fail-closed for every form that
        // is not a clean negative-displacement GPR32 EBP index.
        if (frame_buffer_mode_ && base_ebp && mem.has_index) {
            const u8 width_bits =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            if (is_indexed_frame_form(insn, mem, width_bits,
                                      /*width64_allowed=*/false)) {
                plan.kind = MemPlan::Kind::FrameIndexed;
                plan.index_reg = mem.index.index;
                plan.index_disp = static_cast<std::int32_t>(mem.disp);
                plan.index_scale = mem.scale == 0 ? 1u : mem.scale;
                plan.is_lea = true;
                return plan;
            }
        }
        // LEA ignores the segment prefix: it computes the offset only.
        if (base_esp || index_esp || index_ebp ||
            (base_ebp && mem.has_index) || index_ebx ||
            (base_ebx && mem.has_index)) {
            return fail(Reason::ArgAddressTaken,
                        "stack-relative address materialized");
        }
        if (base_ebx) {
            if (!frame_recognized() || mem.disp < 8) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (!classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            plan.kind = MemPlan::Kind::StackParam;
            plan.stack_off = stack_off;
            plan.byte_offset = byte_offset;
            plan.is_lea = true;
            return plan;
        }
        if (base_ebp) {
            if (!frame_recognized()) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            if (mem.disp < 0) {
                if (mem.disp <
                    std::numeric_limits<std::int32_t>::min()) {
                    return fail(Reason::FormUnsupported,
                                "stack displacement out of range");
                }
                plan.kind = MemPlan::Kind::FrameLocal;
                plan.frame_offset =
                    static_cast<u32>(static_cast<std::int32_t>(mem.disp));
                plan.is_lea = true;
                if (frame_buffer_mode_ &&
                    !frame_buffer_offset(
                        static_cast<std::int32_t>(mem.disp), 0).has_value()) {
                    return fail(Reason::FrameSlotUnknown,
                                "frame buffer address out of range");
                }
                return plan;
            }
            if (mem.disp < 8) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (!classify_stack_arg_lea(mem, &stack_off, &byte_offset)) {
                return fail(Reason::ArgAddressTaken,
                            "stack-relative address materialized");
            }
            plan.kind = MemPlan::Kind::StackParam;
            plan.stack_off = stack_off;
            plan.byte_offset = byte_offset;
            plan.is_lea = true;
            return plan;
        }
        plan.kind = MemPlan::Kind::General;
        return plan;
    }
    if (insn_fsgs || mem_fsgs) {
        // FS/GS segment memory: offset = base + index*scale + disp using the
        // current register values. Stack-base segment memory stays manual; no
        // new ESP/EBP tracking is introduced.
        if (base_esp || index_esp) {
            return fail(Reason::EspRelative,
                        "stack-pointer-relative segment memory");
        }
        if (index_ebp || (base_ebp && mem.has_index)) {
            return fail(Reason::FrameIndexed,
                        "indexed stack-base segment memory");
        }
        if (base_ebp) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base segment memory without frame mapping");
        }
        plan.kind = MemPlan::Kind::Segment;
        plan.segment = mem_fsgs ? mem.segment : insn.seg_override;
        return plan;
    }
    if (base_esp || index_esp) {
        if (base_esp && !mem.has_index) {
            u32 stack_off = 0;
            u8 byte_offset = 0;
            if (classify_esp_stack_arg(insn, mem, operand.width_bits,
                                       &stack_off, &byte_offset)) {
                plan.kind = MemPlan::Kind::StackParam;
                plan.stack_off = stack_off;
                plan.byte_offset = byte_offset;
                return plan;
            }
            {
                std::size_t owner = kNpos;
                std::int64_t push_bytes = 0;
                std::size_t low_slot = 0;
                u8 reserve_lanes = 0;
                u8 reserve_width = 0;
                if (reserve_pending_slot_info(
                        insn, operand, &owner, &push_bytes, &low_slot,
                        &reserve_lanes, &reserve_width) &&
                    reserve_width == 32 && reserve_lanes == 1) {
                    if (!emit_active_) {
                        plan.kind = MemPlan::Kind::PendingSlot;
                        return plan;
                    }
                    const std::size_t after =
                        static_cast<std::size_t>(push_bytes / 4);
                    if (pending_.size() >= after + low_slot + 1) {
                        const std::size_t low_index =
                            pending_.size() - 1 - after - low_slot;
                        const PendingEntry& entry = pending_[low_index];
                        if (entry.width_bits == 32 && !entry.value.empty() &&
                            entry.mnemonic == "reserve" &&
                            !entry.origins.empty() &&
                            entry.origins.front() == owner) {
                            plan.kind = MemPlan::Kind::PendingSlot;
                            plan.pending_slot_index = low_index;
                            return plan;
                        }
                    }
                    return fail(Reason::EspRelative,
                                "pending reserve slot mismatch");
                }
            }
            std::int64_t low_depth = 0;
            u8 lanes = 0;
            u8 alias_width = 0;
            if (operand.width_bits == 32 &&
                esp_pending_alias_info(insn, operand, &low_depth, &lanes,
                                       &alias_width) &&
                lanes == 1) {
                for (std::size_t j = 0; j < pending_.size(); ++j) {
                    const PendingEntry& entry = pending_[j];
                    if (!entry.depth_known || entry.depth != low_depth ||
                        entry.width_bits != 32 || entry.value.empty()) {
                        continue;
                    }
                    plan.kind = MemPlan::Kind::PendingSlot;
                    plan.pending_slot_index = j;
                    return plan;
                }
                if (!emit_active_) {
                    plan.kind = MemPlan::Kind::PendingSlot;
                    return plan;
                }
            }
            if (operand.width_bits == 32) {
                u8 relative_width = 0;
                if (esp_relative_pending_write_shape(insn, operand,
                                                     &relative_width) &&
                    relative_width == 32) {
                    std::size_t low_index = kNpos;
                    u8 relative_lanes = 0;
                    u8 slot_width = 0;
                    if (esp_pending_relative_slot(operand, &low_index,
                                                  &relative_lanes,
                                                  &slot_width) &&
                        relative_lanes == 1) {
                        plan.kind = MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        return plan;
                    }
                    if (!emit_active_) {
                        plan.kind = MemPlan::Kind::PendingSlot;
                        return plan;
                    }
                }
            }
        }
        return fail(Reason::EspRelative, "stack-pointer-relative memory");
    }
    if (base_ebp && mem.has_index) {
        const u8 width_bits =
            operand.width_bits == 0 ? 32u : operand.width_bits;
        const bool width64_allowed =
            find_x87_desc(insn.mnemonic) != nullptr ||
            is_mmx_instruction(insn);
        if (frame_buffer_mode_ && !index_ebp &&
            is_indexed_frame_form(insn, mem, width_bits,
                                  width64_allowed)) {
            plan.kind = MemPlan::Kind::FrameIndexed;
            plan.index_reg = mem.index.index;
            plan.index_disp = static_cast<std::int32_t>(mem.disp);
            plan.index_scale = mem.scale == 0 ? 1u : mem.scale;
            return plan;
        }
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebp) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebx || (base_ebx && mem.has_index)) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (base_ebx) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u64 relative = static_cast<u64>(mem.disp - 8);
        if (relative > 0x7fffffffull) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        u32 arg_off = 0;
        u32 declared_width = 32;
        bool width_unconfirmed = false;
        u8 byte_offset = 0;
        if (!find_declared_stack_param_covering(static_cast<u32>(relative),
                                                &arg_off, &declared_width,
                                                &width_unconfirmed,
                                                &byte_offset)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        if (declared_width > 32 &&
            (declared_width != 64 || width_unconfirmed)) {
            return fail(Reason::FormUnsupported, "stack_arg_width_gt32");
        }
        const u8 effective_arg_width = declared_width == 64 ? 64u : 32u;
        const u8 access_width =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (static_cast<u32>(byte_offset) * 8u + access_width >
            effective_arg_width) {
            return fail(Reason::FormUnsupported, "stack_arg_cross_slot");
        }
        plan.kind = MemPlan::Kind::StackParam;
        plan.stack_off = arg_off;
        plan.arg_width = effective_arg_width;
        plan.byte_offset = byte_offset;
        return plan;
    }
    if (base_ebp) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 0) {
            if (mem.disp < std::numeric_limits<std::int32_t>::min()) {
                return fail(Reason::FormUnsupported,
                            "stack displacement out of range");
            }
            plan.kind = MemPlan::Kind::FrameLocal;
            plan.frame_offset =
                static_cast<u32>(static_cast<std::int32_t>(mem.disp));
            const u8 width_bits =
                operand.width_bits == 0 ? 32u : operand.width_bits;
            const std::uint64_t d =
                static_cast<std::uint64_t>(-mem.disp);
            if (width_bits == 0 || (width_bits % 8u) != 0 ||
                static_cast<std::uint64_t>(width_bits / 8u) > d) {
                return fail(Reason::FrameSlotUnknown,
                            "stack slot crosses EBP");
            }
            if (frame_buffer_mode_ &&
                !frame_buffer_offset(
                    static_cast<std::int32_t>(mem.disp), width_bits)
                     .has_value()) {
                return fail(Reason::FrameSlotUnknown,
                            "frame buffer slot out of range");
            }
            return plan;
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u64 relative = static_cast<u64>(mem.disp - 8);
        if (relative > 0x7fffffffull) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        u32 arg_off = 0;
        u32 declared_width = 32;
        bool width_unconfirmed = false;
        u8 byte_offset = 0;
        if (!find_stack_param_covering(static_cast<u32>(relative), &arg_off,
                                       &declared_width, &width_unconfirmed,
                                       &byte_offset)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        if (declared_width > 32 &&
            (declared_width != 64 || width_unconfirmed)) {
            return fail(Reason::FormUnsupported, "stack_arg_width_gt32");
        }
        const u8 effective_arg_width = declared_width == 64 ? 64u : 32u;
        const u8 access_width =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (static_cast<u32>(byte_offset) * 8u + access_width >
            effective_arg_width) {
            return fail(Reason::FormUnsupported, "stack_arg_cross_slot");
        }
        plan.kind = MemPlan::Kind::StackParam;
        plan.stack_off = arg_off;
        plan.arg_width = effective_arg_width;
        plan.byte_offset = byte_offset;
        return plan;
    }
    plan.kind = MemPlan::Kind::General;
    return plan;
}

bool Lowerer::find_x87_stack_arg(u32 relative, u8 access_bits, u32* arg_off,
                                 u8* arg_width, u8* shift_bits,
                                 bool* split64) const {
    if (split64 != nullptr) *split64 = false;
    if (abi_ == nullptr) return false;
    bool found = false;
    u32 best_off = 0;
    u8 best_width = 32;
    u8 best_shift = 0;
    const auto consider = [&](u32 off, u32 width_bits) {
        const u8 effective = width_bits > 32 ? 64 : 32;
        if (relative < off) return;
        const u32 delta = relative - off;
        if (static_cast<u64>(delta) * 8u + access_bits > effective) return;
        if (!found || off > best_off ||
            (off == best_off && effective > best_width)) {
            found = true;
            best_off = off;
            best_width = effective;
            best_shift = static_cast<u8>(delta * 8u);
        }
    };
    if (!abi_->stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            consider(arg.stack_off,
                     arg.width_bits == 0 ? 32u : arg.width_bits);
        }
    } else {
        for (const u32 off : abi_->stack_offsets) {
            consider(off, 32u);
        }
    }
    if (found) {
        *arg_off = best_off;
        *arg_width = best_width;
        *shift_bits = best_shift;
        return true;
    }
    if (split64 != nullptr && access_bits == 64 && (relative % 4u) == 0 &&
        relative <= 0xfffffffbu) {
        const auto has_confirmed_32_slot = [&](u32 off) -> bool {
            bool slot_found = false;
            if (!abi_->stack_params.empty()) {
                for (const abi::BodyStackArg& arg : abi_->stack_params) {
                    if (arg.stack_off == off) {
                        const u32 w =
                            arg.width_bits == 0 ? 32u : arg.width_bits;
                        if (w != 32u || arg.width_unconfirmed) return false;
                        slot_found = true;
                    }
                }
            } else {
                for (const u32 candidate : abi_->stack_offsets) {
                    if (candidate == off) {
                        slot_found = true;
                    }
                }
            }
            return slot_found;
        };
        if (has_confirmed_32_slot(relative) &&
            has_confirmed_32_slot(relative + 4u)) {
            *arg_off = relative;
            *arg_width = 32;
            *shift_bits = 0;
            *split64 = true;
            return true;
        }
    }
    return false;
}

X87MemPlan Lowerer::plan_x87_memory(const DecodedInsn& insn,
                                    const Operand& operand) const {
    X87MemPlan plan;
    const auto fail = [&](Reason reason, const std::string& detail) {
        plan.ok = false;
        plan.reason = reason;
        plan.detail = detail;
        return plan;
    };
    if (operand.kind != OperandKind::Mem) {
        return fail(Reason::FpOrVector, "x87 memory operand");
    }
    const MemOperand& mem = operand.mem;
    if (insn.seg_override != SegOverride::None ||
        mem.segment == SegOverride::Fs || mem.segment == SegOverride::Gs) {
        return fail(Reason::SegmentOverride, "segment override");
    }
    if (mem.address_width_bits != 32) {
        return fail(Reason::FormUnsupported, "address width");
    }
    if (mem.has_base &&
        (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8)) {
        return fail(Reason::FormUnsupported, "address base register");
    }
    if (mem.has_index &&
        (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8)) {
        return fail(Reason::FormUnsupported, "address index register");
    }
    const bool base_ebp = mem.has_base && mem.base.index == 5;
    const bool base_esp = mem.has_base && mem.base.index == 4;
    const bool base_ebx =
        fuzzy_sp_aligned() && mem.has_base && mem.base.index == 3;
    const bool index_ebp = mem.has_index && mem.index.index == 5;
    const bool index_esp = mem.has_index && mem.index.index == 4;
    const bool index_ebx =
        fuzzy_sp_aligned() && mem.has_index && mem.index.index == 3;
    if (base_esp || index_esp) {
        const u8 access_bits =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (base_esp && !mem.has_index && access_bits <= 64) {
            u32 arg_off = 0;
            u8 arg_width = 32;
            u8 shift_bits = 0;
            if (classify_esp_x87_stack_arg(insn, mem, access_bits, &arg_off,
                                           &arg_width, &shift_bits)) {
                plan.kind = X87MemPlan::Kind::StackParam;
                plan.stack_arg_off = arg_off;
                plan.arg_width = arg_width;
                plan.shift_bits = shift_bits;
                return plan;
            }
            {
                std::size_t owner = kNpos;
                std::int64_t push_bytes = 0;
                std::size_t low_slot = 0;
                u8 reserve_lanes = 0;
                u8 reserve_width = 0;
                if (reserve_pending_slot_info(
                        insn, operand, &owner, &push_bytes, &low_slot,
                        &reserve_lanes, &reserve_width) &&
                    reserve_width == access_bits) {
                    if (!emit_active_) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                    const std::size_t after =
                        static_cast<std::size_t>(push_bytes / 4);
                    const std::size_t needed =
                        after + low_slot + (reserve_lanes == 2 ? 2u : 1u);
                    if (pending_.size() >= needed) {
                        const std::size_t low_index =
                            pending_.size() - 1 - after - low_slot;
                        const PendingEntry& low = pending_[low_index];
                        const auto is_owner_slot = [&](const PendingEntry& e) {
                            return e.width_bits == 32 && !e.value.empty() &&
                                   e.mnemonic == "reserve" &&
                                   !e.origins.empty() &&
                                   e.origins.front() == owner;
                        };
                        if (is_owner_slot(low)) {
                            if (reserve_lanes == 1) {
                                plan.kind = X87MemPlan::Kind::PendingSlot;
                                plan.pending_slot_index = low_index;
                                plan.arg_width = access_bits;
                                return plan;
                            }
                            if (low_index > 0 &&
                                is_owner_slot(pending_[low_index - 1])) {
                                plan.kind = X87MemPlan::Kind::PendingSlot;
                                plan.pending_slot_index = low_index;
                                plan.pending_slot_high_index =
                                    low_index - 1;
                                plan.arg_width = access_bits;
                                return plan;
                            }
                        }
                    }
                    return fail(Reason::EspRelative,
                                "pending reserve slot mismatch");
                }
            }
            if (access_bits == 32 || access_bits == 64) {
                std::int64_t low_depth = 0;
                u8 lanes = 0;
                u8 width = 0;
                if (esp_pending_alias_info(insn, operand, &low_depth,
                                           &lanes, &width) &&
                    width == access_bits) {
                    const auto find_entry =
                        [&](std::int64_t depth) -> std::size_t {
                        for (std::size_t j = 0; j < pending_.size(); ++j) {
                            const PendingEntry& entry = pending_[j];
                            if (!entry.depth_known ||
                                entry.depth != depth ||
                                entry.width_bits != 32 ||
                                entry.value.empty()) {
                                continue;
                            }
                            return j;
                        }
                        return kNpos;
                    };
                    const std::size_t low = find_entry(low_depth);
                    if (low != kNpos) {
                        if (lanes == 1) {
                            plan.kind = X87MemPlan::Kind::PendingSlot;
                            plan.pending_slot_index = low;
                            plan.arg_width = access_bits;
                            return plan;
                        }
                        const std::size_t high =
                            find_entry(low_depth + 4);
                        if (high != kNpos && high != low) {
                            plan.kind = X87MemPlan::Kind::PendingSlot;
                            plan.pending_slot_index = low;
                            plan.pending_slot_high_index = high;
                            plan.arg_width = access_bits;
                            return plan;
                        }
                    }
                    if (!emit_active_) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                }
            }
            if (access_bits == 32 || access_bits == 64) {
                u8 relative_width = 0;
                if (esp_relative_pending_write_shape(insn, operand,
                                                     &relative_width) &&
                    relative_width == access_bits) {
                    std::size_t low_index = kNpos;
                    u8 relative_lanes = 0;
                    u8 slot_width = 0;
                    if (esp_pending_relative_slot(operand, &low_index,
                                                  &relative_lanes,
                                                  &slot_width) &&
                        slot_width == access_bits) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.pending_slot_index = low_index;
                        if (relative_lanes == 2) {
                            plan.pending_slot_high_index = low_index - 1;
                        }
                        plan.arg_width = access_bits;
                        return plan;
                    }
                    if (!emit_active_) {
                        plan.kind = X87MemPlan::Kind::PendingSlot;
                        plan.arg_width = access_bits;
                        return plan;
                    }
                }
            }
        }
        return fail(Reason::EspRelative, "stack-pointer-relative memory");
    }
    if (base_ebp && mem.has_index) {
        const u8 access_bits =
            operand.width_bits == 0 ? 32u : operand.width_bits;
        if (frame_buffer_mode_ && !index_ebp &&
            is_indexed_frame_form(insn, mem, access_bits, true)) {
            plan.kind = X87MemPlan::Kind::FrameIndexed;
            plan.index_reg = mem.index.index;
            plan.index_disp = static_cast<std::int32_t>(mem.disp);
            plan.index_scale = mem.scale == 0 ? 1u : mem.scale;
            return plan;
        }
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebp) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (index_ebx || (base_ebx && mem.has_index)) {
        return fail(Reason::FrameIndexed, "indexed stack-base memory");
    }
    if (base_ebx) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u8 access_bits =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (access_bits > 64) {
            return fail(Reason::FormUnsupported, "x87 stack argument width");
        }
        const u32 relative = static_cast<u32>(mem.disp - 8);
        u32 arg_off = 0;
        u8 arg_width = 32;
        u8 shift_bits = 0;
        bool split64 = false;
        if (!find_x87_stack_arg(relative, access_bits, &arg_off, &arg_width,
                                &shift_bits, &split64)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        plan.kind = X87MemPlan::Kind::StackParam;
        plan.stack_arg_off = arg_off;
        plan.arg_width = arg_width;
        plan.shift_bits = shift_bits;
        plan.split64 = split64;
        return plan;
    }
    if (base_ebp) {
        if (!frame_recognized()) {
            return fail(Reason::FrameSlotUnknown,
                        "stack-base memory without recognized stack frame");
        }
        if (mem.disp < 0) {
            if (mem.disp < std::numeric_limits<std::int32_t>::min()) {
                return fail(Reason::FormUnsupported,
                            "stack displacement out of range");
            }
            plan.kind = X87MemPlan::Kind::FrameLocal;
            plan.frame_offset =
                static_cast<u32>(static_cast<std::int32_t>(mem.disp));
            const u8 access_bits =
                operand.width_bits == 0 ? 32 : operand.width_bits;
            const std::uint64_t d =
                static_cast<std::uint64_t>(-mem.disp);
            if (access_bits == 0 || (access_bits % 8u) != 0 ||
                static_cast<std::uint64_t>(access_bits / 8u) > d) {
                return fail(Reason::FrameSlotUnknown,
                            "x87 frame slot crosses EBP");
            }
            if (frame_buffer_mode_ &&
                !frame_buffer_offset(
                    static_cast<std::int32_t>(mem.disp), access_bits)
                     .has_value()) {
                return fail(Reason::FrameSlotUnknown,
                            "x87 frame buffer slot out of range");
            }
            return plan;
        }
        if (mem.disp < 8) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot between 0 and 7 is not an argument slot");
        }
        if (mem.disp > std::numeric_limits<std::int32_t>::max()) {
            return fail(Reason::FormUnsupported,
                        "stack displacement out of range");
        }
        const u8 access_bits =
            operand.width_bits == 0 ? 32 : operand.width_bits;
        if (access_bits > 64) {
            return fail(Reason::FormUnsupported, "x87 stack argument width");
        }
        const u32 relative = static_cast<u32>(mem.disp - 8);
        u32 arg_off = 0;
        u8 arg_width = 32;
        u8 shift_bits = 0;
        bool split64 = false;
        if (!find_x87_stack_arg(relative, access_bits, &arg_off, &arg_width,
                                &shift_bits, &split64)) {
            return fail(Reason::FrameSlotUnknown,
                        "stack slot not declared in the signature");
        }
        plan.kind = X87MemPlan::Kind::StackParam;
        plan.stack_arg_off = arg_off;
        plan.arg_width = arg_width;
        plan.shift_bits = shift_bits;
        plan.split64 = split64;
        return plan;
    }
    plan.kind = X87MemPlan::Kind::General;
    return plan;
}

bool Lowerer::x87_step_valid(const DecodedInsn& insn, const X87Desc& desc,
                             int depth) const {
    if (depth < 0 || depth > 8) return false;
    const std::string& mnemonic = insn.mnemonic;
    // Instructions that reset or rotate the physical x87 stack cannot be
    // represented by a fixed fp0..fp7 slot mapping.
    if (mnemonic == "finit" || mnemonic == "fninit" ||
        mnemonic == "fdecstp" || mnemonic == "fincstp") {
        return false;
    }
    const auto st_indices_ok = [&]() {
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& op = insn.operands[k];
            if (op.kind == OperandKind::Reg &&
                op.reg.cls == RegClass::St &&
                static_cast<int>(op.reg.index) >= depth) {
                return false;
            }
        }
        return true;
    };
    switch (desc.kind) {
        case X87Kind::Load:
            if (depth + 1 > 8) return false;
            return st_indices_ok();
        case X87Kind::Store:
            return depth >= 1 && st_indices_ok();
        case X87Kind::Arith:
            return depth >= 1 && st_indices_ok();
        case X87Kind::Compare:
            if (desc.pop2) return depth >= 2;
            if (insn.operand_count == 0) return false;
            return depth >= 1 && st_indices_ok();
        case X87Kind::Exchange:
            return depth >= 1 && st_indices_ok();
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore:
        case X87Kind::Status:
        case X87Kind::Wait:
        case X87Kind::Control:
            return true;
        case X87Kind::Constant:
            return depth + 1 <= 8;
        case X87Kind::Unary: {
            int need = 1;
            if (mnemonic == "fpatan" || mnemonic == "fyl2x" ||
                mnemonic == "fyl2xp1" || mnemonic == "fscale") {
                need = 2;
            }
            if (depth < need) return false;
            const int delta = x87_stack_delta(mnemonic, desc);
            return depth + delta >= 0 && depth + delta <= 8;
        }
    }
    return false;
}

bool Lowerer::is_noreturn_direct_call(std::size_t index) const {
    if (index >= insns_.size()) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call || insn.branch != BranchKind::Direct ||
        !insn.branch_target) {
        return false;
    }
    const guest_ea target = *insn.branch_target;
    if (is_known_noreturn_address(target)) return true;
    if (in_.index == nullptr) return false;
    const auto& imports = in_.index->imports;
    const auto thunk = std::lower_bound(
        imports.begin(), imports.end(), target,
        [](const EmitImportThunk& entry, guest_ea value) {
            return entry.entry_ea < value;
        });
    if (thunk != imports.end() && thunk->entry_ea == target) {
        const EmitImportContract* contract =
            find_import_contract(thunk->slot_ea);
        return contract != nullptr &&
               is_known_noreturn_symbol(contract->name);
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), target,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    return abi_it != abis.end() && abi_it->ea == target &&
           is_known_noreturn_symbol(abi_it->symbol);
}

bool Lowerer::is_noreturn_block_end(std::size_t block) const {
    if (block >= blocks_.size()) return false;
    const Block& b = blocks_[block];
    if (b.end <= b.begin) return false;
    const std::size_t last = b.end - 1;
    return is_noreturn_direct_call(last) && !states_[last].primary_manual &&
           !states_[last].manual_pre;
}

void Lowerer::analyze_x87_heights() {
    x87_has_lowered_ = false;
    x87_uses_sw_ = false;
    x87_declared_depth_ = 0;
    cur_x87_depth_ = -1;
    x87_depth_before_.assign(insns_.size(), -1);
    x87_depth_after_.assign(insns_.size(), -1);
    x87_block_in_.assign(blocks_.size(), -1);
    x87_block_out_.assign(blocks_.size(), -1);
    if (blocks_.empty() || entry_block_ == kNpos) return;

    // Per-block x87 height dataflow. A block whose height is unique at a
    // fixpoint keeps native lowering; a step failure (stack underflow /
    // overflow, invalid x87 form or operand index) or an inconsistent join
    // taints only that block and its successors. Unknown depths (-1) are
    // fail-closed per instruction in lower_x87() / the call gates.
    constexpr int kUnknown = -1;
    constexpr int kUnvisited = -2;
    std::vector<int> in_depth(blocks_.size(), kUnvisited);
    // A block ending in a known-noreturn direct call has no x87 fallthrough
    // edge even though the CFG still lists its fallthrough as a successor.
    std::vector<bool> noreturn_terminal(blocks_.size(), false);
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        const Block& block = blocks_[b];
        if (block.end > block.begin) {
            noreturn_terminal[b] = is_noreturn_direct_call(block.end - 1);
        }
    }
    const auto scan_block = [&](const Block& block, int depth) -> int {
        for (std::size_t i = block.begin; i < block.end; ++i) {
            const DecodedInsn& insn = insns_[i];
            const X87Desc* desc = find_x87_desc(insn.mnemonic);
            int delta = 0;
            if (desc != nullptr) {
                if (!x87_step_valid(insn, *desc, depth)) return kUnknown;
                delta = x87_stack_delta(insn.mnemonic, *desc);
            } else if (insn.op == Op::Call) {
                // A Double-returning call pushes its return value at ST0
                // (the caller's fp height grows by one). A callee with the
                // hidden ST0 input ABI consumes the caller's ST0 first
                // (delta -1; net 0 when it also returns Double).
                const bool pushes =
                    effective_return_kind(call_return_kind(i)) ==
                    abi::ReturnKind::Double;
                const u8 consumes = call_st0_input(i);
                if (consumes != 0 && depth < static_cast<int>(consumes)) {
                    return kUnknown;
                }
                if (pushes && consumes == 0 && depth + 1 > 8) {
                    return kUnknown;
                }
                if (!pushes && consumes == 0) continue;
                delta = (pushes ? 1 : 0) - static_cast<int>(consumes);
            } else {
                continue;
            }
            depth += delta;
            if (depth < 0 || depth > 8) return kUnknown;
        }
        return depth;
    };

    // A manual ABI with hidden ST0 inputs starts with that many live stack
    // slots (called through `double st1, double st0`, bottom-to-top).
    in_depth[entry_block_] =
        abi_ != nullptr ? static_cast<int>(resolution_st0_inputs(*abi_)) : 0;
    std::vector<bool> queued(blocks_.size(), false);
    std::vector<std::size_t> work;
    const auto enqueue = [&](std::size_t b) {
        if (b < blocks_.size() && !queued[b]) {
            queued[b] = true;
            work.push_back(b);
        }
    };
    enqueue(entry_block_);
    while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        queued[b] = false;
        if (in_depth[b] == kUnvisited) continue;
        if (in_depth[b] == kUnknown) {
            if (noreturn_terminal[b]) continue;
            for (const std::size_t succ : blocks_[b].succ) {
                if (succ >= blocks_.size() || in_depth[succ] == kUnknown) {
                    continue;
                }
                in_depth[succ] = kUnknown;
                enqueue(succ);
            }
            continue;
        }
        const int exit_depth = scan_block(blocks_[b], in_depth[b]);
        if (exit_depth == kUnknown) {
            in_depth[b] = kUnknown;
            enqueue(b);
            continue;
        }
        if (noreturn_terminal[b]) continue;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size()) continue;
            if (in_depth[succ] == kUnvisited) {
                in_depth[succ] = exit_depth;
                enqueue(succ);
            } else if (in_depth[succ] >= 0 &&
                       in_depth[succ] != exit_depth) {
                in_depth[succ] = kUnknown;
                enqueue(succ);
            }
        }
    }
    // Materialize per-block and per-instruction heights only for blocks whose
    // height remains known after the fixpoint; tainted blocks keep -1.
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (in_depth[b] < 0) continue;
        const Block& block = blocks_[b];
        int depth = in_depth[b];
        x87_block_in_[b] = depth;
        for (std::size_t i = block.begin; i < block.end; ++i) {
            const DecodedInsn& insn = insns_[i];
            x87_depth_before_[i] = depth;
            const X87Desc* desc = find_x87_desc(insn.mnemonic);
            int delta = 0;
            if (desc != nullptr) {
                delta = x87_stack_delta(insn.mnemonic, *desc);
            } else if (insn.op == Op::Call) {
                const bool pushes =
                    effective_return_kind(call_return_kind(i)) ==
                    abi::ReturnKind::Double;
                const u8 consumes = call_st0_input(i);
                delta = (pushes ? 1 : 0) -
                        static_cast<int>(consumes);
            }
            depth += delta;
            x87_depth_after_[i] = depth;
        }
        x87_block_out_[b] = depth;
    }
}

X87Action Lowerer::classify_x87(const DecodedInsn& insn,
                                const X87Desc& desc) const {
    X87Action action;
    action.desc = &desc;
    const auto fail = [&](Reason reason, const std::string& detail) {
        action.ok = false;
        action.reason = reason;
        action.detail = detail;
        return action;
    };
    const auto is_st = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg &&
               operand.reg.cls == RegClass::St;
    };
    switch (desc.kind) {
        case X87Kind::Load: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 load operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (desc.integer || !is_st(op)) {
                    return fail(Reason::FpOrVector,
                                "x87 load register form");
                }
                action.kind = X87Action::Kind::StLoad;
                action.st_src = op.reg.index;
                return action;
            }
            if (op.kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 load operand");
            }
            action.kind = X87Action::Kind::MemLoad;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer load width");
                }
            } else if (action.width != 32 && action.width != 64 &&
                       action.width != 80) {
                return fail(Reason::FpOrVector, "x87 load width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Store: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 store operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (desc.integer || !is_st(op)) {
                    return fail(Reason::FpOrVector,
                                "x87 store register form");
                }
                action.kind = X87Action::Kind::StStore;
                action.st_src = op.reg.index;
                return action;
            }
            if (op.kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 store operand");
            }
            action.kind = X87Action::Kind::MemStore;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer store width");
                }
            } else if (action.width != 32 && action.width != 64 &&
                       action.width != 80) {
                return fail(Reason::FpOrVector, "x87 store width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Arith: {
            if (!desc.integer && insn.operand_count == 2 &&
                is_st(insn.operands[0]) && is_st(insn.operands[1])) {
                action.kind = X87Action::Kind::StArith;
                action.st_dst = insn.operands[0].reg.index;
                action.st_src = insn.operands[1].reg.index;
                return action;
            }
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem) {
                return fail(Reason::FpOrVector, "x87 arithmetic form");
            }
            if (desc.pop) {
                return fail(Reason::FpOrVector,
                            "x87 arithmetic pop without register form");
            }
            const Operand& op = insn.operands[0];
            action.kind = X87Action::Kind::MemArith;
            action.width = op.width_bits == 0 ? 32 : op.width_bits;
            if (desc.integer) {
                if (action.width != 16 && action.width != 32 &&
                    action.width != 64) {
                    return fail(Reason::FpOrVector,
                                "x87 integer arithmetic width");
                }
            } else if (action.width != 32 && action.width != 64) {
                return fail(Reason::FpOrVector, "x87 arithmetic width");
            }
            action.mem = plan_x87_memory(insn, op);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Compare: {
            if (desc.pop2) {
                if (insn.operand_count != 0) {
                    return fail(Reason::FpOrVector,
                                "x87 compare operand count");
                }
                action.kind = X87Action::Kind::ComparePop2;
                return action;
            }
            if (insn.operand_count == 1 && is_st(insn.operands[0])) {
                action.kind = X87Action::Kind::StCompare;
                action.st_src = insn.operands[0].reg.index;
                return action;
            }
            if (insn.operand_count == 2 && desc.unordered && desc.pop &&
                is_st(insn.operands[0]) && is_st(insn.operands[1])) {
                action.kind = X87Action::Kind::StCompare;
                action.st_src = insn.operands[1].reg.index;
                return action;
            }
            if (insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem && !desc.unordered) {
                const Operand& op = insn.operands[0];
                action.kind = X87Action::Kind::MemCompare;
                action.width = op.width_bits == 0 ? 32 : op.width_bits;
                if (action.width != 32 && action.width != 64) {
                    return fail(Reason::FpOrVector, "x87 compare width");
                }
                action.mem = plan_x87_memory(insn, op);
                if (!action.mem.ok) {
                    action.ok = false;
                    action.reason = action.mem.reason;
                    action.detail = action.mem.detail;
                }
                return action;
            }
            return fail(Reason::FpOrVector, "x87 compare form");
        }
        case X87Kind::Exchange: {
            if (insn.operand_count != 1 || !is_st(insn.operands[0])) {
                return fail(Reason::FpOrVector, "x87 exchange form");
            }
            action.kind = X87Action::Kind::Exchange;
            action.st_src = insn.operands[0].reg.index;
            return action;
        }
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore: {
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem ||
                insn.operands[0].width_bits != 16) {
                return fail(Reason::FpOrVector, "x87 control memory form");
            }
            action.kind = desc.kind == X87Kind::ControlLoad
                              ? X87Action::Kind::ControlLoad
                              : X87Action::Kind::ControlStore;
            action.width = 16;
            action.mem = plan_x87_memory(insn, insn.operands[0]);
            if (!action.mem.ok) {
                action.ok = false;
                action.reason = action.mem.reason;
                action.detail = action.mem.detail;
            }
            return action;
        }
        case X87Kind::Status: {
            if (insn.operand_count != 1) {
                return fail(Reason::FpOrVector, "x87 status operand count");
            }
            const Operand& op = insn.operands[0];
            if (op.kind == OperandKind::Reg) {
                if (op.reg.cls != RegClass::Gpr16 || op.reg.index != 0) {
                    return fail(Reason::FpOrVector,
                                "x87 status destination");
                }
                action.kind = X87Action::Kind::StatusAx;
                return action;
            }
            if (op.kind == OperandKind::Mem && op.width_bits == 16) {
                action.kind = X87Action::Kind::StatusMem;
                action.width = 16;
                action.mem = plan_x87_memory(insn, op);
                if (!action.mem.ok) {
                    action.ok = false;
                    action.reason = action.mem.reason;
                    action.detail = action.mem.detail;
                }
                return action;
            }
            return fail(Reason::FpOrVector, "x87 status form");
        }
        case X87Kind::Wait:
        case X87Kind::Constant:
        case X87Kind::Control:
        case X87Kind::Unary: {
            if (insn.operand_count != 0) {
                return fail(Reason::FpOrVector, "x87 operand count");
            }
            action.kind = X87Action::Kind::Simple;
            return action;
        }
    }
    return fail(Reason::FpOrVector, "x87 unclassified form");
}

std::string Lowerer::x87_stack_read(const X87MemPlan& plan, u8 width) const {
    if (plan.split64 && width == 64) {
        if (packed_args_active_) {
            const auto it_lo = packed_args_slots_.find(plan.stack_arg_off);
            const auto it_hi =
                packed_args_slots_.find(plan.stack_arg_off + 4u);
            if (it_lo != packed_args_slots_.end() ||
                it_hi != packed_args_slots_.end()) {
                if (it_lo != packed_args_slots_.end() &&
                    it_hi != packed_args_slots_.end() &&
                    it_hi->second.offset == it_lo->second.offset + 4u) {
                    return "rt::frame_rd64(packed_args, " +
                           hex_compact(it_lo->second.offset) + ")";
                }
                const std::string lo_expr =
                    it_lo != packed_args_slots_.end()
                        ? "rt::frame_rd32(packed_args, " +
                              hex_compact(it_lo->second.offset) + ")"
                        : ("arg" + std::to_string(plan.stack_arg_off / 4u));
                const std::string hi_expr =
                    it_hi != packed_args_slots_.end()
                        ? "rt::frame_rd32(packed_args, " +
                              hex_compact(it_hi->second.offset) + ")"
                        : ("arg" +
                           std::to_string((plan.stack_arg_off + 4u) / 4u));
                return "((static_cast<std::uint64_t>(" + hi_expr +
                       ") << 32) | static_cast<std::uint64_t>(" + lo_expr +
                       "))";
            }
        }
        if (frame_buffer_mode_) {
            const auto it_lo =
                fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
            const auto it_hi =
                fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off + 4u);
            if (it_lo != fuzzy_sp_arg_buf_off_.end() &&
                it_hi != fuzzy_sp_arg_buf_off_.end() &&
                it_hi->second.offset == it_lo->second.offset + 4u) {
                return "rt::frame_rd64(frame_buf, " +
                       hex_compact(it_lo->second.offset) + ")";
            }
            const std::string lo_expr =
                it_lo != fuzzy_sp_arg_buf_off_.end()
                    ? "rt::frame_rd32(frame_buf, " +
                          hex_compact(it_lo->second.offset) + ")"
                    : ("arg" + std::to_string(plan.stack_arg_off / 4u));
            const std::string hi_expr =
                it_hi != fuzzy_sp_arg_buf_off_.end()
                    ? "rt::frame_rd32(frame_buf, " +
                          hex_compact(it_hi->second.offset) + ")"
                    : ("arg" + std::to_string((plan.stack_arg_off + 4u) / 4u));
            return "((static_cast<std::uint64_t>(" + hi_expr +
                   ") << 32) | static_cast<std::uint64_t>(" + lo_expr + "))";
        }
        const std::string lo =
            "arg" + std::to_string(plan.stack_arg_off / 4u);
        const std::string hi =
            "arg" + std::to_string((plan.stack_arg_off + 4u) / 4u);
        return "((static_cast<std::uint64_t>(" + hi +
               ") << 32) | static_cast<std::uint64_t>(" + lo + "))";
    }
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_arg_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_rd" + std::to_string(width) + "(packed_args, " +
                   hex_compact(byte_off) + ")";
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_rd" + std::to_string(width) + "(frame_buf, " +
                   hex_compact(byte_off) + ")";
        }
    }
    const bool arg64 = plan.arg_width > 32;
    const std::string name =
        "arg" + std::to_string(plan.stack_arg_off / 4u);
    if (width == 64) return name;
    std::string expr = name;
    if (plan.shift_bits != 0) {
        expr = "(" + name + " >> " +
               hex_u32(static_cast<u32>(plan.shift_bits)) + ")";
    }
    if (!(width == 32 && plan.shift_bits == 0)) {
        expr = "(" + expr + " & " + hex_u32(width_mask(width)) + ")";
    }
    if (arg64) {
        expr = "static_cast<std::uint32_t>(" + expr + ")";
    }
    return expr;
}

std::string Lowerer::x87_stack_write(const X87MemPlan& plan, u8 width,
                                     const std::string& value) const {
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_arg_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_wr" + std::to_string(width) + "(packed_args, " +
                   hex_compact(byte_off) + ", " + value + ")";
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + (plan.shift_bits / 8u);
            return "rt::frame_wr" + std::to_string(width) + "(frame_buf, " +
                   hex_compact(byte_off) + ", " + value + ")";
        }
    }
    const bool arg64 = plan.arg_width > 32;
    const std::string name =
        "arg" + std::to_string(plan.stack_arg_off / 4u);
    const u32 shift = plan.shift_bits;
    if (width == 64) {
        return name + " = " + value;
    }
    const u64 mask = width == 32 ? 0xFFFFFFFFull
                                  : ((u64{1} << width) - u64{1});
    if (!arg64 && width == 32 && shift == 0) {
        return name + " = " + value;
    }
    if (arg64) {
        const u64 keep = ~(mask << shift);
        std::string rhs;
        if (shift == 0) {
            rhs = "(" + value + " & " +
                  hex_u32(static_cast<u32>(mask)) + ")";
        } else {
            rhs = "(static_cast<std::uint64_t>(" + value + " & " +
                  hex_u32(static_cast<u32>(mask)) + ") << " +
                  hex_u32(shift) + ")";
        }
        return name + " = (" + name + " & " + hex_u64(keep) + ") | " + rhs;
    }
    const u32 keep = ~(static_cast<u32>(mask) << shift);
    std::string rhs;
    if (shift == 0) {
        rhs = "(" + value + " & " + hex_u32(static_cast<u32>(mask)) + ")";
    } else {
        rhs = "((" + value + " & " + hex_u32(static_cast<u32>(mask)) +
              ") << " + hex_u32(shift) + ")";
    }
    return name + " = (" + name + " & " + hex_u32(keep) + ") | " + rhs;
}

std::string Lowerer::x87_memory_address(const X87MemPlan& plan,
                                        const MemOperand& mem) const {
    if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
        return "rt::addr32(&frame_buf[" +
               frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                         plan.index_scale, 0) +
               "])";
    }
    if (plan.kind == X87MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), 0);
            if (off.has_value()) {
                return "rt::addr32(&frame_buf[" + hex_compact(*off) + "])";
            }
        }
        return "rt::frame_base() + " + hex_u32(plan.frame_offset);
    }
    return read_address(mem);
}

bool Lowerer::lower_x87(std::size_t index, const X87Action& action,
                        std::string& code, Reason* fail_reason,
                        std::string* fail_detail) {
    const DecodedInsn& insn = insns_[index];
    const X87Desc& desc = *action.desc;
    const auto emit = [&](const std::string& statement) {
        code += kIndent + statement + ";\n";
    };
    const auto fail = [&](const std::string& detail) {
        *fail_reason = Reason::FpOrVector;
        *fail_detail = detail;
        return false;
    };
    if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
        const std::int32_t disp =
            static_cast<std::int32_t>(action.mem.frame_offset);
        const std::uint64_t d =
            static_cast<std::uint64_t>(-static_cast<std::int64_t>(disp));
        const u8 bits = action.width == 0 ? 32 : action.width;
        if (disp >= 0 || bits == 0 || (bits % 8u) != 0 ||
            static_cast<std::uint64_t>(bits / 8u) > d) {
            return fail("x87 frame slot crosses EBP");
        }
        if (frame_buffer_mode_ &&
            !frame_buffer_offset(disp, bits).has_value()) {
            return fail("x87 frame buffer slot out of range");
        }
    }
    if (action.mem.kind == X87MemPlan::Kind::FrameIndexed &&
        !frame_buffer_mode_) {
        return fail("x87 frame indexed access without frame buffer");
    }
    if (action.mem.kind == X87MemPlan::Kind::PendingSlot) {
        if (action.kind != X87Action::Kind::MemStore) {
            return fail("pending stack slot is only valid for x87 store");
        }
        const auto writable = [&](std::size_t slot) {
            return slot < pending_.size() &&
                   pending_[slot].width_bits == 32 &&
                   !pending_[slot].value.empty();
        };
        const u8 bits = action.width == 0 ? 32 : action.width;
        if (bits == 32) {
            if (!writable(action.mem.pending_slot_index)) {
                return fail("pending stack slot is not writable");
            }
        } else if (bits == 64) {
            if (!writable(action.mem.pending_slot_index) ||
                !writable(action.mem.pending_slot_high_index) ||
                action.mem.pending_slot_index ==
                    action.mem.pending_slot_high_index) {
                return fail("pending stack slot pair is not writable");
            }
        } else {
            return fail("pending stack slot x87 width");
        }
    }
    if (index >= x87_depth_before_.size() ||
        x87_depth_before_[index] < 0) {
        return fail("x87 stack height not statically determined");
    }
    const int depth = x87_depth_before_[index];
    if (depth < 0 || depth > 8) {
        return fail("x87 stack height out of range");
    }
    const std::string top_expr =
        depth >= 1 ? "fp" + std::to_string(depth - 1) : std::string();
    const auto at = [&](u8 st_index) -> std::string {
        const int slot = depth - 1 - static_cast<int>(st_index);
        if (slot < 0 || slot >= 8) return std::string();
        return "fp" + std::to_string(slot);
    };
    const auto plus4 = [](const std::string& addr) {
        return "(" + addr + " + 0x00000004u)";
    };
    const auto load_value = [&](const X87MemPlan& plan, u8 width,
                                bool integer,
                                const MemOperand& mem) -> std::string {
        const auto from_u32 = [&](const std::string& src) -> std::string {
            if (integer) {
                if (width == 16) {
                    return "static_cast<double>(static_cast<std::int16_t>(" +
                           src + "))";
                }
                if (width == 32) {
                    return "static_cast<double>(static_cast<std::int32_t>(" +
                           src + "))";
                }
                return "static_cast<double>(static_cast<std::int64_t>(" +
                       src + "))";
            }
            if (width == 32) {
                return "static_cast<double>(std::bit_cast<float>(" + src +
                       "))";
            }
            return "std::bit_cast<double>(static_cast<std::uint64_t>(" + src +
                   "))";
        };
        if (plan.kind == X87MemPlan::Kind::StackParam) {
            if (width == 64) {
                const std::string src = x87_stack_read(plan, 64);
                if (integer) {
                    return "static_cast<double>(static_cast<std::int64_t>(" +
                           src + "))";
                }
                return "std::bit_cast<double>(static_cast<std::uint64_t>(" +
                       src + "))";
            }
            return from_u32(x87_stack_read(plan, width));
        }
        if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
            const std::string src =
                "rt::frame_rd" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ")";
            return from_u32(src);
        }
        if (plan.kind == X87MemPlan::Kind::FrameLocal) {
            if (frame_buffer_mode_) {
                const auto off = frame_buffer_offset(
                    static_cast<std::int32_t>(plan.frame_offset), width);
                if (off.has_value()) {
                    const std::string src =
                        "rt::frame_rd" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(*off) + ")";
                    return from_u32(src);
                }
            }
            u32 shift_bits = 0;
            const PromotedLocalSlot* slot = find_promoted_local(
                static_cast<std::int32_t>(plan.frame_offset), width,
                &shift_bits);
            if (slot != nullptr) {
                return from_u32(
                    promoted_local_read(*slot, shift_bits, width));
            }
        }
        const std::string addr = x87_memory_address(plan, mem);
        if (width == 64) {
            const std::string bits =
                "static_cast<std::uint64_t>(rt::rd32(" + addr + ")) | "
                "(static_cast<std::uint64_t>(rt::rd32(" + plus4(addr) +
                ")) << 0x00000020u)";
            if (integer) {
                return "static_cast<double>(static_cast<std::int64_t>(" +
                       bits + "))";
            }
            return "std::bit_cast<double>(" + bits + ")";
        }
        if (integer) {
            if (width == 16) {
                return "static_cast<double>(static_cast<std::int16_t>("
                       "rt::rd16(" + addr + ")))";
            }
            return "static_cast<double>(static_cast<std::int32_t>("
                   "rt::rd32(" + addr + ")))";
        }
        return "static_cast<double>(std::bit_cast<float>(rt::rd32(" + addr +
               ")))";
    };
    const auto float_bits = [](const std::string& value) {
        return "std::bit_cast<std::uint32_t>(static_cast<float>(" + value +
               "))";
    };
    const auto double_bits = [](const std::string& value) {
        return "std::bit_cast<std::uint64_t>(" + value + ")";
    };
    const auto int_bits = [](u8 width, const std::string& value) {
        if (width == 16) {
            return "static_cast<std::uint32_t>(static_cast<std::uint16_t>("
                   "static_cast<std::int16_t>(" + value + ")))";
        }
        if (width == 32) {
            return "static_cast<std::uint32_t>(static_cast<std::int32_t>(" +
                   value + "))";
        }
        return "static_cast<std::uint64_t>(static_cast<std::int64_t>(" +
               value + "))";
    };
    const auto store_mem = [&](const X87MemPlan& plan, u8 width,
                               bool integer, const std::string& value,
                               const MemOperand& mem) {
        const std::string bits =
            integer ? int_bits(width, value)
                    : (width == 32 ? float_bits(value) : double_bits(value));
        if (plan.kind == X87MemPlan::Kind::PendingSlot) {
            const auto emit_slot_write = [&](std::size_t idx,
                                             const std::string& rhs) {
                if (pending_[idx].is_addr_slot) {
                    emit("rt::wr32(" + pending_[idx].value + ", " + rhs + ")");
                } else {
                    emit(pending_[idx].value + " = " + rhs);
                }
            };
            if (width == 32) {
                emit_slot_write(plan.pending_slot_index, bits);
            } else if (width == 64) {
                const std::string tmp = new_temp();
                emit("std::uint64_t " + tmp +
                     " = static_cast<std::uint64_t>(" + bits + ")");
                emit_slot_write(plan.pending_slot_index,
                                "static_cast<std::uint32_t>(" + tmp + ")");
                emit_slot_write(plan.pending_slot_high_index,
                                "static_cast<std::uint32_t>(" + tmp +
                                " >> 0x00000020u)");
            }
            return;
        }
        if (plan.kind == X87MemPlan::Kind::FrameIndexed) {
            const std::string dest =
                "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ", ";
            if (width == 64) {
                emit(dest + "static_cast<std::uint64_t>(" + bits + "))");
            } else if (width == 16) {
                emit(dest + "static_cast<std::uint16_t>(" + bits + "))");
            } else {
                emit(dest + bits + ")");
            }
            return;
        }
        if (plan.kind == X87MemPlan::Kind::FrameLocal) {
            if (frame_buffer_mode_) {
                const auto off = frame_buffer_offset(
                    static_cast<std::int32_t>(plan.frame_offset), width);
                if (off.has_value()) {
                    const std::string dest =
                        "rt::frame_wr" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(*off) + ", ";
                    if (width == 64) {
                        emit(dest + "static_cast<std::uint64_t>(" + bits +
                             "))");
                    } else if (width == 16) {
                        emit(dest + "static_cast<std::uint16_t>(" + bits +
                             "))");
                    } else {
                        emit(dest + bits + ")");
                    }
                    return;
                }
            }
            u32 shift_bits = 0;
            const PromotedLocalSlot* slot = find_promoted_local(
                static_cast<std::int32_t>(plan.frame_offset), width,
                &shift_bits);
            if (slot != nullptr) {
                emit(promoted_local_write(*slot, shift_bits, width, bits));
                return;
            }
        }
        if (plan.kind == X87MemPlan::Kind::StackParam) {
            if (plan.split64 && width == 64) {
                const std::string tmp = new_temp();
                emit("const std::uint64_t " + tmp +
                     " = static_cast<std::uint64_t>(" + bits + ")");
                if (packed_args_active_) {
                    const auto it_lo =
                        packed_args_slots_.find(plan.stack_arg_off);
                    const auto it_hi =
                        packed_args_slots_.find(plan.stack_arg_off + 4u);
                    if (it_lo != packed_args_slots_.end() ||
                        it_hi != packed_args_slots_.end()) {
                        if (it_lo != packed_args_slots_.end() &&
                            it_hi != packed_args_slots_.end() &&
                            it_hi->second.offset ==
                                it_lo->second.offset + 4u) {
                            emit("rt::frame_wr64(packed_args, " +
                                 hex_compact(it_lo->second.offset) + ", " +
                                 tmp + ")");
                            return;
                        }
                        const std::string lo_val =
                            "static_cast<std::uint32_t>(" + tmp + ")";
                        const std::string hi_val =
                            "static_cast<std::uint32_t>(" + tmp +
                            " >> 0x00000020u)";
                        if (it_lo != packed_args_slots_.end()) {
                            emit("rt::frame_wr32(packed_args, " +
                                 hex_compact(it_lo->second.offset) + ", " +
                                 lo_val + ")");
                        } else {
                            emit("arg" +
                                 std::to_string(plan.stack_arg_off / 4u) +
                                 " = " + lo_val);
                        }
                        if (it_hi != packed_args_slots_.end()) {
                            emit("rt::frame_wr32(packed_args, " +
                                 hex_compact(it_hi->second.offset) + ", " +
                                 hi_val + ")");
                        } else {
                            emit("arg" +
                                 std::to_string((plan.stack_arg_off + 4u) /
                                                4u) +
                                 " = " + hi_val);
                        }
                        return;
                    }
                }
                if (frame_buffer_mode_) {
                    const auto it_lo =
                        fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off);
                    const auto it_hi =
                        fuzzy_sp_arg_buf_off_.find(plan.stack_arg_off + 4u);
                    if (it_lo != fuzzy_sp_arg_buf_off_.end() &&
                        it_hi != fuzzy_sp_arg_buf_off_.end() &&
                        it_hi->second.offset == it_lo->second.offset + 4u) {
                        emit("rt::frame_wr64(frame_buf, " +
                             hex_compact(it_lo->second.offset) + ", " + tmp +
                             ")");
                        return;
                    }
                    const std::string lo_val =
                        "static_cast<std::uint32_t>(" + tmp + ")";
                    const std::string hi_val =
                        "static_cast<std::uint32_t>(" + tmp +
                        " >> 0x00000020u)";
                    if (it_lo != fuzzy_sp_arg_buf_off_.end()) {
                        emit("rt::frame_wr32(frame_buf, " +
                             hex_compact(it_lo->second.offset) + ", " +
                             lo_val + ")");
                    } else {
                        emit("arg" + std::to_string(plan.stack_arg_off / 4u) +
                             " = " + lo_val);
                    }
                    if (it_hi != fuzzy_sp_arg_buf_off_.end()) {
                        emit("rt::frame_wr32(frame_buf, " +
                             hex_compact(it_hi->second.offset) + ", " +
                             hi_val + ")");
                    } else {
                        emit("arg" +
                             std::to_string((plan.stack_arg_off + 4u) / 4u) +
                             " = " + hi_val);
                    }
                    return;
                }
                emit("arg" + std::to_string(plan.stack_arg_off / 4u) +
                     " = static_cast<std::uint32_t>(" + tmp + ")");
                emit("arg" + std::to_string((plan.stack_arg_off + 4u) / 4u) +
                     " = static_cast<std::uint32_t>(" + tmp +
                     " >> 0x00000020u)");
                return;
            }
            emit(x87_stack_write(plan, width, bits));
            return;
        }
        const std::string addr = x87_memory_address(plan, mem);
        if (width == 16) {
            emit("rt::wr16(" + addr + ", " + bits + ")");
            return;
        }
        if (width == 32) {
            emit("rt::wr32(" + addr + ", " + bits + ")");
            return;
        }
        emit("rt::wr32(" + addr +
             ", static_cast<std::uint32_t>(" + bits + "))");
        emit("rt::wr32(" + plus4(addr) +
             ", static_cast<std::uint32_t>((" + bits +
             ") >> 0x00000020u))");
    };
    const auto arith_expr = [](const std::string& helper,
                               const std::string& lhs,
                               const std::string& rhs) -> std::string {
        if (helper == "add") return "(" + lhs + " + " + rhs + ")";
        if (helper == "multiply") return "(" + lhs + " * " + rhs + ")";
        if (helper == "subtract") return "(" + lhs + " - " + rhs + ")";
        if (helper == "subtract_reversed") {
            return "(" + rhs + " - " + lhs + ")";
        }
        if (helper == "divide") return "(" + lhs + " / " + rhs + ")";
        return "(" + rhs + " / " + lhs + ")";
    };
    const auto emit_compare = [&](const std::string& rhs) {
        const std::string& top = top_expr;
        const std::string sw =
            "static_cast<std::uint16_t>((fp_sw & 0xbaffu) | "
            "((std::isnan(" +
            top + ") || std::isnan(" + rhs + ")) ? 0x4500u : ((" + top +
            " < " + rhs + ") ? 0x0100u : ((" + top + " > " + rhs +
            ") ? 0x0000u : 0x4000u))))";
        emit("fp_sw = " + sw);
    };
    switch (action.kind) {
        case X87Action::Kind::StLoad: {
            const std::string src = at(action.st_src);
            if (src.empty()) return fail("x87 stack operand out of range");
            emit("fp" + std::to_string(depth) + " = " + src);
            return true;
        }
        case X87Action::Kind::MemLoad: {
            if (action.width != 32 && action.width != 64 &&
                !(desc.integer &&
                  (action.width == 16 || action.width == 64))) {
                return fail("x87 load width has no native lowering");
            }
            emit("fp" + std::to_string(depth) + " = " +
                 load_value(action.mem, action.width, desc.integer,
                            insn.operands[0].mem));
            return true;
        }
        case X87Action::Kind::StStore: {
            const std::string dst = at(action.st_src);
            if (dst.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit(dst + " = " + top_expr);
            return true;
        }
        case X87Action::Kind::MemStore: {
            if (action.width != 32 && action.width != 64 &&
                !(desc.integer &&
                  (action.width == 16 || action.width == 64))) {
                return fail("x87 store width has no native lowering");
            }
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            store_mem(action.mem, action.width, desc.integer, top_expr,
                      insn.operands[0].mem);
            return true;
        }
        case X87Action::Kind::StArith: {
            const std::string lhs = at(action.st_dst);
            const std::string rhs = at(action.st_src);
            if (lhs.empty() || rhs.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit(lhs + " = " + arith_expr(desc.helper, lhs, rhs));
            return true;
        }
        case X87Action::Kind::MemArith: {
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            const std::string rhs =
                load_value(action.mem, action.width, desc.integer,
                           insn.operands[0].mem);
            emit(top_expr + " = " +
                 arith_expr(desc.helper, top_expr, rhs));
            return true;
        }
        case X87Action::Kind::StCompare: {
            const std::string rhs = at(action.st_src);
            if (rhs.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit_compare(rhs);
            return true;
        }
        case X87Action::Kind::MemCompare: {
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            const std::string rhs_name = new_temp();
            emit("const double " + rhs_name + " = " +
                 load_value(action.mem, action.width, false,
                            insn.operands[0].mem));
            emit_compare(rhs_name);
            return true;
        }
        case X87Action::Kind::ComparePop2: {
            if (depth < 2) return fail("x87 stack operand out of range");
            const std::string rhs = at(1);
            emit_compare(rhs);
            return true;
        }
        case X87Action::Kind::Exchange: {
            const std::string other = at(action.st_src);
            if (other.empty() || top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            emit("std::swap(" + top_expr + ", " + other + ")");
            return true;
        }
        case X87Action::Kind::ControlLoad:
            // fldcw is structurally ignored: the emitter keeps no runtime
            // x87 control-word state.
            return true;
        case X87Action::Kind::ControlStore: {
            const std::string kDefaultControl = "0x0000027fu";
            if (action.mem.kind == X87MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    return fail("x87 control word frame indexed out of range");
                }
                emit("rt::frame_wr16(frame_buf, " +
                     frame_indexed_offset_expr(action.mem.index_reg,
                                               action.mem.index_disp,
                                               action.mem.index_scale, 16) +
                     ", " + kDefaultControl + ")");
                return true;
            }
            if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(
                            action.mem.frame_offset),
                        16);
                    if (!off.has_value()) {
                        return fail("x87 control word frame slot out of range");
                    }
                    emit("rt::frame_wr16(frame_buf, " + hex_compact(*off) +
                         ", " + kDefaultControl + ")");
                    return true;
                }
                u32 shift_bits = 0;
                const PromotedLocalSlot* slot = find_promoted_local(
                    static_cast<std::int32_t>(action.mem.frame_offset), 16,
                    &shift_bits);
                if (slot != nullptr) {
                    emit(promoted_local_write(*slot, shift_bits, 16,
                                              kDefaultControl));
                    return true;
                }
            }
            if (action.mem.kind == X87MemPlan::Kind::StackParam) {
                emit(x87_stack_write(action.mem, 16, kDefaultControl));
            } else {
                emit("rt::wr16(" +
                     x87_memory_address(action.mem,
                                        insn.operands[0].mem) +
                     ", " + kDefaultControl + ")");
            }
            return true;
        }
        case X87Action::Kind::StatusAx:
            emit("eax = (eax & 0xffff0000u) | "
                 "static_cast<std::uint32_t>(fp_sw)");
            return true;
        case X87Action::Kind::StatusMem:
            if (action.mem.kind == X87MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    return fail("x87 status word frame indexed out of range");
                }
                emit("rt::frame_wr16(frame_buf, " +
                     frame_indexed_offset_expr(action.mem.index_reg,
                                               action.mem.index_disp,
                                               action.mem.index_scale, 16) +
                     ", static_cast<std::uint32_t>(fp_sw))");
                return true;
            }
            if (action.mem.kind == X87MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(
                            action.mem.frame_offset),
                        16);
                    if (!off.has_value()) {
                        return fail("x87 status word frame slot out of range");
                    }
                    emit("rt::frame_wr16(frame_buf, " + hex_compact(*off) +
                         ", static_cast<std::uint32_t>(fp_sw))");
                    return true;
                }
                u32 shift_bits = 0;
                const PromotedLocalSlot* slot = find_promoted_local(
                    static_cast<std::int32_t>(action.mem.frame_offset), 16,
                    &shift_bits);
                if (slot != nullptr) {
                    emit(promoted_local_write(
                        *slot, shift_bits, 16,
                        "static_cast<std::uint32_t>(fp_sw)"));
                    return true;
                }
            }
            if (action.mem.kind == X87MemPlan::Kind::StackParam) {
                emit(x87_stack_write(action.mem, 16,
                                     "static_cast<std::uint32_t>(fp_sw)"));
            } else {
                emit("rt::wr16(" +
                     x87_memory_address(action.mem,
                                        insn.operands[0].mem) +
                     ", static_cast<std::uint32_t>(fp_sw))");
            }
            return true;
        case X87Action::Kind::Simple: {
            const std::string& mnemonic = insn.mnemonic;
            if (mnemonic == "fwait" || mnemonic == "wait") return true;
            if (mnemonic == "fnclex" || mnemonic == "fclex" ||
                mnemonic == "fnop") {
                return true;
            }
            if (mnemonic == "fldz") {
                emit("fp" + std::to_string(depth) + " = 0.0");
                return true;
            }
            if (mnemonic == "fld1") {
                emit("fp" + std::to_string(depth) + " = 1.0");
                return true;
            }
            if (mnemonic == "fldpi") {
                emit("fp" + std::to_string(depth) +
                     " = 3.14159265358979323846");
                return true;
            }
            if (mnemonic == "fldl2e") {
                emit("fp" + std::to_string(depth) +
                     " = 1.44269504088896340736");
                return true;
            }
            if (mnemonic == "fldlg2") {
                emit("fp" + std::to_string(depth) +
                     " = 0.30102999566398119521");
                return true;
            }
            if (mnemonic == "fldln2") {
                emit("fp" + std::to_string(depth) +
                     " = 0.69314718055994530942");
                return true;
            }
            if (top_expr.empty()) {
                return fail("x87 stack operand out of range");
            }
            if (mnemonic == "fchs") {
                emit(top_expr + " = -" + top_expr);
                return true;
            }
            if (mnemonic == "ftst") {
                emit_compare("0.0");
                return true;
            }
            if (mnemonic == "fxam") {
                emit(
                    "fp_sw = static_cast<std::uint16_t>((fp_sw & 0xb8ffu) | "
                    "(std::signbit(" +
                    top_expr + ") ? 0x0200u : 0u) | (std::isnan(" + top_expr +
                    ") ? 0x0100u : (std::isinf(" + top_expr +
                    ") ? 0x0500u : ((" + top_expr +
                    " == 0.0) ? 0x4000u : ((std::fpclassify(" + top_expr +
                    ") == FP_SUBNORMAL) ? 0x4400u : 0x0400u)))))");
                return true;
            }
            if (mnemonic == "fabs") {
                emit(top_expr + " = std::fabs(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fsqrt") {
                emit(top_expr + " = std::sqrt(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fsin") {
                emit(top_expr + " = std::sin(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "fcos") {
                emit(top_expr + " = std::cos(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "frndint") {
                emit(top_expr + " = std::nearbyint(" + top_expr + ")");
                return true;
            }
            if (mnemonic == "f2xm1") {
                emit(top_expr + " = (std::exp2(" + top_expr + ") - 1.0)");
                return true;
            }
            if (mnemonic == "fscale" || mnemonic == "fyl2x" ||
                mnemonic == "fpatan") {
                if (depth < 2) {
                    return fail("x87 stack operand out of range");
                }
                const std::string st1 = at(1);
                if (st1.empty()) return fail("x87 stack operand out of range");
                if (mnemonic == "fscale") {
                    emit(top_expr + " = (" + top_expr +
                         " * std::exp2(std::trunc(" + st1 + ")))");
                } else if (mnemonic == "fyl2x") {
                    emit(st1 + " = (" + st1 + " * std::log2(" + top_expr +
                         "))");
                } else {
                    emit(st1 + " = std::atan2(" + st1 + ", " + top_expr +
                         ")");
                }
                return true;
            }
            return fail("x87 instruction has no native lowering");
        }
    }
    return fail("x87 unhandled form");
}

std::string Lowerer::read_mmx64(const DecodedInsn& insn,
                                const Operand& operand) const {
    if (operand.kind == OperandKind::Reg &&
        operand.reg.cls == RegClass::Mm) {
        return "mm" + std::to_string(static_cast<unsigned>(operand.reg.index));
    }
    if (operand.kind != OperandKind::Mem) return std::string();
    const MemPlan plan = plan_memory(insn, operand, false);
    if (!plan.ok) return std::string();
    const auto combine = [](const std::string& low, const std::string& high) {
        return "(static_cast<std::uint64_t>(" + low +
               ") | (static_cast<std::uint64_t>(" + high +
               ") << 32))";
    };
    if (plan.kind == MemPlan::Kind::General) {
        const std::string address = read_address(operand.mem);
        return combine("rt::rd32(" + address + ")",
                       "rt::rd32((" + address + ") + 4u)");
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) return std::string();
        const std::string address = read_address(operand.mem);
        return combine("rt::" + std::string(seg) + "_read32(" + address + ")",
                       "rt::" + std::string(seg) + "_read32((" + address +
                           ") + 4u)");
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) return std::string();
        return "rt::frame_rd64(frame_buf, " +
               frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                         plan.index_scale, 64) +
               ")";
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), 64);
            if (!off.has_value()) return std::string();
            return "rt::frame_rd64(frame_buf, " + hex_compact(*off) + ")";
        }
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), 64, &shift_bits);
        if (slot != nullptr) {
            return promoted_local_read(*slot, shift_bits, 64);
        }
        const std::string address =
            "rt::frame_base() + " + hex_u32(plan.frame_offset);
        return combine("rt::rd32(" + address + ")",
                       "rt::rd32((" + address + ") + 4u)");
    }
    return std::string();
}

bool Lowerer::write_mmx64(const Operand& dst,
                          const std::string& value_expr,
                          const DecodedInsn& insn, std::string& code,
                          Reason* fail_reason,
                          std::string* fail_detail) const {
    const MemPlan plan = plan_memory(insn, dst, false);
    if (!plan.ok) {
        *fail_reason = plan.reason;
        *fail_detail = plan.detail;
        return false;
    }
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        return false;
    };
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            return fail(Reason::SegmentOverride,
                        "segment helper unavailable");
        }
        const std::string address = read_address(dst.mem);
        code += kIndent + "rt::" + std::string(seg) + "_write32(" + address +
                ", static_cast<std::uint32_t>(" + value_expr + "));\n";
        code += kIndent + "rt::" + std::string(seg) + "_write32((" + address +
                ") + 4u, static_cast<std::uint32_t>((" + value_expr +
                ") >> 32));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            return fail(Reason::FrameSlotUnknown,
                        "frame indexed access without frame buffer");
        }
        code += kIndent + "rt::frame_wr64(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, 64) +
                ", static_cast<std::uint64_t>(" + value_expr + "));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal && frame_buffer_mode_) {
        const auto off = frame_buffer_offset(
            static_cast<std::int32_t>(plan.frame_offset), 64);
        if (!off.has_value()) {
            return fail(Reason::FrameSlotUnknown,
                        "frame buffer slot out of range");
        }
        code += kIndent + "rt::frame_wr64(frame_buf, " + hex_compact(*off) +
                ", static_cast<std::uint64_t>(" + value_expr + "));\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), 64, &shift_bits);
        if (slot != nullptr) {
            code += kIndent +
                    promoted_local_write(*slot, shift_bits, 64, value_expr) +
                    ";\n";
            return true;
        }
    }
    if (plan.kind == MemPlan::Kind::StackParam) {
        return fail(Reason::FormUnsupported, "mmx stack argument width");
    }
    std::string address;
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        address = "rt::frame_base() + " + hex_u32(plan.frame_offset);
    } else {
        address = read_address(dst.mem);
    }
    code += kIndent + "rt::wr32(" + address +
            ", static_cast<std::uint32_t>(" + value_expr + "));\n";
    code += kIndent + "rt::wr32((" + address +
            ") + 4u, static_cast<std::uint32_t>((" + value_expr +
            ") >> 32));\n";
    return true;
}

bool Lowerer::lower_mmx(std::size_t index, const DecodedInsn& insn,
                        MmxKind kind, std::string& code,
                        Reason* fail_reason, std::string* fail_detail) {
    (void)index;
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        return false;
    };
    // EMMS only clears the MMX/x87 state; the generated C++ has no tag word.
    if (kind == MmxKind::Emms) return true;
    const auto mm_name = [](u8 index_value) {
        return "mm" +
               std::to_string(static_cast<unsigned>(index_value));
    };
    const auto is_mm = [](const Operand& operand) {
        return operand.kind == OperandKind::Reg &&
               operand.reg.cls == RegClass::Mm;
    };
    if (kind == MmxKind::Movq || kind == MmxKind::Movd) {
        const bool wide = kind == MmxKind::Movq;
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (is_mm(dst)) {
            std::string rhs;
            if (is_mm(src)) {
                rhs = mm_name(src.reg.index);
                if (!wide) {
                    rhs = "static_cast<std::uint64_t>(static_cast<"
                          "std::uint32_t>(" + rhs + "))";
                }
            } else if (src.kind == OperandKind::Reg) {
                const ReadResult value = read_reg(src.reg);
                if (!value.ok) return fail(value.reason, value.detail);
                rhs = "static_cast<std::uint64_t>(" + value.expr + ")";
            } else if (src.kind == OperandKind::Mem) {
                if (wide) {
                    rhs = read_mmx64(insn, src);
                    if (rhs.empty()) {
                        return fail(Reason::FormUnsupported,
                                    "mmx memory source");
                    }
                } else {
                    const ReadResult value =
                        read_operand(src, insn, false);
                    if (!value.ok) return fail(value.reason, value.detail);
                    rhs = "static_cast<std::uint64_t>(" + value.expr + ")";
                }
            } else {
                return fail(Reason::FormUnsupported, "mmx load source");
            }
            code += kIndent + mm_name(dst.reg.index) + " = " + rhs + ";\n";
            return true;
        }
        if (!is_mm(src)) {
            return fail(Reason::FormUnsupported, "mmx store source");
        }
        const std::string value = mm_name(src.reg.index);
        if (dst.kind == OperandKind::Reg) {
            if (wide) {
                return fail(Reason::FormUnsupported, "movq destination");
            }
            return assign_gpr(dst.reg,
                              "static_cast<std::uint32_t>(" + value + ")",
                              code, fail_reason, fail_detail);
        }
        if (dst.kind == OperandKind::Mem) {
            if (wide) {
                return write_mmx64(dst, value, insn, code, fail_reason,
                                   fail_detail);
            }
            return write_memory(
                dst, "static_cast<std::uint32_t>(" + value + ")", insn,
                code, fail_reason, fail_detail);
        }
        return fail(Reason::FormUnsupported, "mmx store destination");
    }

    if (insn.operand_count != 2 || !is_mm(insn.operands[0])) {
        return fail(Reason::FormUnsupported, "mmx packed destination");
    }
    const std::string lhs = mm_name(insn.operands[0].reg.index);
    const Operand& src = insn.operands[1];
    std::string rhs;
    if (is_mm(src)) {
        rhs = mm_name(src.reg.index);
    } else if (src.kind == OperandKind::Mem) {
        rhs = read_mmx64(insn, src);
        if (rhs.empty()) {
            return fail(Reason::FormUnsupported, "mmx memory source");
        }
    } else if (src.kind == OperandKind::Imm) {
        rhs = hex_u64(src.imm);
    } else {
        return fail(Reason::FormUnsupported, "mmx packed source");
    }
    code += kIndent + lhs + " = rt::mmx_" + insn.mnemonic + "(" + lhs +
            ", " + rhs + ");\n";
    return true;
}

std::string Lowerer::new_temp() {
    return "t" + std::to_string(temp_counter_++);
}

std::string Lowerer::read_address(const MemOperand& mem) const {
    std::string text;
    const auto append = [&](const std::string& part) {
        if (!text.empty()) text += " + ";
        text += part;
    };
    if (mem.has_base) {
        const char* name = reg_name(mem.base.index);
        append(name);
    }
    if (mem.has_index) {
        const u8 scale = mem.scale == 0 ? 1 : mem.scale;
        append("(" + std::string(reg_name(mem.index.index)) + " * " +
               hex_u32(scale) + ")");
    }
    if (mem.has_disp && mem.disp != 0) {
        append(hex_u32(static_cast<u32>(mem.disp)));
    }
    if (text.empty()) text = hex_u32(0);
    return text;
}

ReadResult Lowerer::read_reg(const Reg& reg) const {
    ReadResult result;
    u8 parent = 0;
    u8 width = 0;
    u8 shift = 0;
    if (!gpr_parent(reg, &parent, &width, &shift)) {
        result.ok = false;
        result.reason = Reason::FormUnsupported;
        result.detail = "unsupported register read";
        return result;
    }
    if (parent == 5 && frame_recognized()) {
        if (width == 32) {
            result.expr = "rt::frame_base()";
            return result;
        }
        if (width == 16) {
            result.expr = "(rt::frame_base() & 0x0000ffffu)";
            return result;
        }
    }
    if (!is_value_gpr(parent)) {
        result.ok = false;
        result.reason = Reason::FrameRegisterRead;
        result.detail = "stack-base register read";
        return result;
    }
    const std::string name = reg_name(parent);
    if (width == 32) {
        result.expr = name;
    } else if (width == 16) {
        result.expr = "(" + name + " & 0x0000ffffu)";
    } else if (shift == 0) {
        result.expr = "(" + name + " & 0x000000ffu)";
    } else {
        result.expr = "((" + name + " >> 0x00000008u) & 0x000000ffu)";
    }
    return result;
}

ReadResult Lowerer::read_operand(const Operand& operand,
                                 const DecodedInsn& insn,
                                 bool is_lea) const {
    ReadResult result;
    if (operand.kind == OperandKind::Reg) {
        return read_reg(operand.reg);
    }
    if (operand.kind == OperandKind::Imm) {
        result.expr = hex_u32(static_cast<u32>(operand.imm));
        return result;
    }
    if (operand.kind != OperandKind::Mem) {
        result.ok = false;
        result.reason = Reason::FormUnsupported;
        result.detail = "unsupported source operand";
        return result;
    }
    const MemPlan plan = plan_memory(insn, operand, is_lea);
    if (!plan.ok) {
        result.ok = false;
        result.reason = plan.reason;
        result.detail = plan.detail;
        return result;
    }
    const u8 width = operand.width_bits == 0 ? 32 : operand.width_bits;
    if (plan.kind == MemPlan::Kind::PendingSlot) {
        if (width != 32 || plan.pending_slot_index >= pending_.size() ||
            pending_[plan.pending_slot_index].width_bits != 32 ||
            pending_[plan.pending_slot_index].value.empty()) {
            result.ok = false;
            result.reason = Reason::EspRelative;
            result.detail = "pending stack slot is not writable";
            return result;
        }
        result.expr = pending_[plan.pending_slot_index].value;
        return result;
    }
    if (plan.kind == MemPlan::Kind::General) {
        result.expr = "rt::rd" + std::to_string(width) + "(" +
                      read_address(operand.mem) + ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            result.ok = false;
            result.reason = Reason::SegmentOverride;
            result.detail = "segment helper unavailable";
            return result;
        }
        result.expr = "rt::" + std::string(seg) + "_read" +
                      std::to_string(width) + "(" + read_address(operand.mem) +
                      ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            result.ok = false;
            result.reason = Reason::FrameSlotUnknown;
            result.detail = "frame indexed access without frame buffer";
            return result;
        }
        result.expr =
            "rt::frame_rd" + std::to_string(width) + "(frame_buf, " +
            frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                      plan.index_scale, width) +
            ")";
        return result;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        if (frame_buffer_mode_) {
            const auto off = frame_buffer_offset(
                static_cast<std::int32_t>(plan.frame_offset), width);
            if (!off.has_value()) {
                result.ok = false;
                result.reason = Reason::FrameSlotUnknown;
                result.detail = "frame buffer slot out of range";
                return result;
            }
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(frame_buf, " + hex_compact(*off) + ")";
            return result;
        }
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), width, &shift_bits);
        if (slot != nullptr) {
            result.expr = promoted_local_read(*slot, shift_bits, width);
            return result;
        }
        result.expr = "rt::rd" + std::to_string(width) +
                      "(rt::frame_base() + " + hex_u32(plan.frame_offset) + ")";
        return result;
    }
    if (packed_args_active_) {
        const auto it = packed_args_slots_.find(plan.stack_off);
        if (it != packed_args_slots_.end()) {
            const u32 byte_off = it->second.offset + plan.byte_offset;
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(packed_args, " + hex_compact(byte_off) + ")";
            return result;
        }
    }
    if (frame_buffer_mode_) {
        const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_off);
        if (it != fuzzy_sp_arg_buf_off_.end()) {
            const u32 byte_off = it->second.offset + plan.byte_offset;
            result.expr = "rt::frame_rd" + std::to_string(width) +
                          "(frame_buf, " + hex_compact(byte_off) + ")";
            return result;
        }
    }
    const std::string name = "arg" + std::to_string(plan.stack_off / 4u);
    if (plan.arg_width == 64) {
        const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
        if (shift == 0 && width == 32) {
            result.expr = "static_cast<std::uint32_t>(" + name + ")";
        } else if (shift == 0) {
            result.expr = "static_cast<std::uint32_t>(" + name + " & " +
                          hex_u32(width_mask(width)) + ")";
        } else if (width == 32 && shift == 32) {
            result.expr = "static_cast<std::uint32_t>(" + name + " >> " +
                          hex_u32(shift) + ")";
        } else {
            result.expr = "static_cast<std::uint32_t>((" + name + " >> " +
                          hex_u32(shift) + ") & " +
                          hex_u32(width_mask(width)) + ")";
        }
        return result;
    }
    if (plan.byte_offset == 0 && width == 32) {
        result.expr = name;
    } else {
        result.expr = "((" + name + " >> " +
                      hex_u32(static_cast<u32>(plan.byte_offset) * 8u) + ") & " +
                      hex_u32(width_mask(width)) + ")";
    }
    return result;
}

bool Lowerer::assign_gpr(const Reg& reg, const std::string& value_expr,
                         std::string& code, Reason* fail_reason,
                         std::string* fail_detail) {
    u8 parent = 0;
    u8 width = 0;
    u8 shift = 0;
    if (!gpr_parent(reg, &parent, &width, &shift)) {
        *fail_reason = Reason::FormUnsupported;
        *fail_detail = "unsupported register write";
        return false;
    }
    if (!is_value_gpr(parent)) {
        *fail_reason = Reason::FrameModified;
        *fail_detail = "stack-base register write";
        return false;
    }
    const std::string name = reg_name(parent);
    code += kIndent;
    if (width == 32) {
        code += name + " = " + value_expr + ";\n";
        return true;
    }
    if (width == 16) {
        code += name + " = (" + name + " & 0xffff0000u) | (" + value_expr +
                " & 0x0000ffffu);\n";
    } else if (shift == 0) {
        code += name + " = (" + name + " & 0xffffff00u) | (" + value_expr +
                " & 0x000000ffu);\n";
    } else {
        code += name + " = (" + name + " & 0xffff00ffu) | ((" + value_expr +
                " & 0x000000ffu) << 0x00000008u);\n";
    }
    return true;
}

bool Lowerer::write_memory(const Operand& dst, const std::string& value_expr,
                           const DecodedInsn& insn, std::string& code,
                           Reason* fail_reason, std::string* fail_detail) {
    const MemPlan plan = plan_memory(insn, dst, false);
    if (!plan.ok) {
        *fail_reason = plan.reason;
        *fail_detail = plan.detail;
        return false;
    }
    const u8 width = dst.width_bits;
    if (width != 8 && width != 16 && width != 32) {
        *fail_reason = Reason::FormUnsupported;
        *fail_detail = "memory width";
        return false;
    }
    const u32 mask = width_mask(width);
    const auto masked = [&](const std::string& expr) {
        return width == 32 ? expr : "(" + expr + " & " + hex_u32(mask) + ")";
    };
    if (plan.kind == MemPlan::Kind::PendingSlot) {
        if (width != 32 || plan.pending_slot_index >= pending_.size()) {
            *fail_reason = Reason::EspRelative;
            *fail_detail = "pending stack slot width";
            return false;
        }
        const PendingEntry& entry = pending_[plan.pending_slot_index];
        if (entry.width_bits != 32 || entry.value.empty()) {
            *fail_reason = Reason::EspRelative;
            *fail_detail = "pending stack slot is not writable";
            return false;
        }
        if (entry.is_addr_slot) {
            code += kIndent + "rt::wr32(" + entry.value + ", " + value_expr +
                    ");\n";
        } else {
            code += kIndent + entry.value + " = " + value_expr + ";\n";
        }
        return true;
    }
    if (plan.kind == MemPlan::Kind::Segment) {
        const char* seg = segment_helper_name(plan.segment);
        if (seg == nullptr) {
            *fail_reason = Reason::SegmentOverride;
            *fail_detail = "segment helper unavailable";
            return false;
        }
        code += kIndent + "rt::" + std::string(seg) + "_write" +
                std::to_string(width) + "(" + read_address(dst.mem) + ", " +
                masked(value_expr) + ");\n";
        return true;
    }
    code += kIndent;
    if (plan.kind == MemPlan::Kind::FrameIndexed) {
        if (!frame_buffer_mode_) {
            *fail_reason = Reason::FrameSlotUnknown;
            *fail_detail = "frame indexed access without frame buffer";
            return false;
        }
        code += "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " +
                frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                          plan.index_scale, width) +
                ", " + masked(value_expr) + ");\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal && frame_buffer_mode_) {
        const auto off = frame_buffer_offset(
            static_cast<std::int32_t>(plan.frame_offset), width);
        if (!off.has_value()) {
            *fail_reason = Reason::FrameSlotUnknown;
            *fail_detail = "frame buffer slot out of range";
            return false;
        }
        code += "rt::frame_wr" + std::to_string(width) +
                "(frame_buf, " + hex_compact(*off) + ", " +
                masked(value_expr) + ");\n";
        return true;
    }
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        u32 shift_bits = 0;
        const PromotedLocalSlot* slot = find_promoted_local(
            static_cast<std::int32_t>(plan.frame_offset), width,
            &shift_bits);
        if (slot != nullptr) {
            code += promoted_local_write(*slot, shift_bits, width,
                                         value_expr) +
                    ";\n";
            return true;
        }
    }
    if (plan.kind == MemPlan::Kind::StackParam) {
        if (packed_args_active_) {
            const auto it = packed_args_slots_.find(plan.stack_off);
            if (it != packed_args_slots_.end()) {
                const u32 byte_off = it->second.offset + plan.byte_offset;
                code += "rt::frame_wr" + std::to_string(width) +
                        "(packed_args, " + hex_compact(byte_off) + ", " +
                        masked(value_expr) + ");\n";
                return true;
            }
        }
        if (frame_buffer_mode_) {
            const auto it = fuzzy_sp_arg_buf_off_.find(plan.stack_off);
            if (it != fuzzy_sp_arg_buf_off_.end()) {
                const u32 byte_off = it->second.offset + plan.byte_offset;
                code += "rt::frame_wr" + std::to_string(width) +
                        "(frame_buf, " + hex_compact(byte_off) + ", " +
                        masked(value_expr) + ");\n";
                return true;
            }
        }
        const std::string name = "arg" + std::to_string(plan.stack_off / 4u);
        if (plan.arg_width == 64) {
            const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
            const u64 mask64 = width == 32 ? 0xFFFFFFFFull
                                           : ((u64{1} << width) - u64{1});
            const u64 keep64 = ~(mask64 << shift);
            code += name + " = (" + name + " & " + hex_u64(keep64) + ") | ";
            if (shift == 0) {
                code += "static_cast<std::uint64_t>(" + masked(value_expr) +
                        ")";
            } else {
                code += "(static_cast<std::uint64_t>(" + masked(value_expr) +
                        ") << " + hex_u32(shift) + ")";
            }
            code += ";\n";
            return true;
        }
        if (width == 32 && plan.byte_offset == 0) {
            code += name + " = " + value_expr + ";\n";
            return true;
        }
        const u32 shift = static_cast<u32>(plan.byte_offset) * 8u;
        const u32 keep = ~(mask << shift);
        code += name + " = (" + name + " & " + hex_u32(keep) + ") | ";
        if (shift == 0) {
            code += "(" + value_expr + " & " + hex_u32(mask) + ")";
        } else {
            code += "((" + value_expr + " & " + hex_u32(mask) + ") << " +
                    hex_u32(shift) + ")";
        }
        code += ";\n";
        return true;
    }
    std::string address;
    if (plan.kind == MemPlan::Kind::FrameLocal) {
        address = "rt::frame_base() + " + hex_u32(plan.frame_offset);
    } else {
        address = read_address(dst.mem);
    }
    code += "rt::wr" + std::to_string(width) + "(" + address + ", " +
            masked(value_expr) + ");\n";
    return true;
}

FlagBits Lowerer::bits_for(const FlagInfo& info) const {
    FlagBits bits;
    std::string sign;
    if (info.width == 0 || info.width > 32) {
        sign = hex_u32(0x80000000u);
    } else {
        sign = hex_u32(1u << (info.width - 1));
    }
    const std::string& lhs = info.lhs;
    const std::string& rhs = info.rhs;
    const std::string& result = info.result;
    const auto set_zsp = [&]() {
        bits.has_zf = true;
        bits.has_sf = true;
        bits.has_pf = true;
        bits.zf = "(" + result + " == 0x00000000u)";
        bits.sf = "((" + result + " & " + sign + ") != 0x00000000u)";
        bits.pf = parity_even(result);
    };
    switch (info.kind) {
        case FlagKind::Cmp:
        case FlagKind::Sub:
            bits.has_cf = true;
            bits.cf = "(" + lhs + " < " + rhs + ")";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + rhs + ") & (" + lhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Sbb:
            bits.has_cf = true;
            bits.cf = "((" + lhs + " < " + rhs + ") || (" + info.cf_in +
                      " && (" + lhs + " == " + rhs + ")))";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + rhs + ") & (" + lhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Adc:
            bits.has_cf = true;
            bits.cf = "((" + result + " < " + lhs + ") || (" + info.cf_in +
                      " && (" + result + " == " + lhs + ")))";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + result + ") & (" + rhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Add:
            bits.has_cf = true;
            bits.cf = "(" + result + " < " + lhs + ")";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + result + ") & (" + rhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Test:
        case FlagKind::And:
        case FlagKind::Or:
        case FlagKind::Xor:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(false)";
            bits.of = "(false)";
            set_zsp();
            break;
        case FlagKind::Inc:
            bits.has_of = true;
            bits.of = "(" + result + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Dec:
            bits.has_of = true;
            bits.of = "(" + lhs + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Neg:
            bits.has_cf = true;
            bits.cf = "(" + lhs + " != 0x00000000u)";
            bits.has_of = true;
            bits.of = "(" + lhs + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Shl:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      hex_u32(info.count == 0 ? 0u : 32u - info.count) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + result + " ^ " + lhs + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Shr:
        case FlagKind::Sar:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      hex_u32(info.count == 0 ? 0u : info.count - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = info.kind == FlagKind::Shr
                              ? "((" + lhs + " & " + sign +
                                    ") != 0x00000000u)"
                              : "(false)";
            }
            set_zsp();
            break;
        case FlagKind::Rol:
            bits.has_cf = true;
            bits.cf = "((" + result + " & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + result + " >> " + hex_u32(info.width - 1) +
                          ") ^ (" + result + " & 0x00000001u)) != 0x00000000u)";
            }
            break;
        case FlagKind::Ror:
            bits.has_cf = true;
            bits.cf = "(((" + result + " >> " + hex_u32(info.width - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((((" + result + " >> " +
                          hex_u32(info.width - 1) + ") ^ (" + result +
                          " >> " + hex_u32(info.width - 2) +
                          ")) & 0x00000001u) != 0x00000000u))";
            }
            break;
        case FlagKind::Shld:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      hex_u32(info.count == 0 ? 0u : 32u - info.count) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + lhs + " ^ " + result + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Shrd:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      hex_u32(info.count == 0 ? 0u : info.count - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + lhs + " ^ " + result + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Rcr:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      hex_u32(info.count == 0 ? 0u : info.count - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + info.cf_in +
                          " ? 0x00000001u : 0x00000000u) ^ (" + lhs +
                          " & 0x00000001u)) != 0x00000000u)";
            }
            break;
        case FlagKind::Sahf:
            bits.has_cf = true;
            bits.cf = "((" + lhs + " & 0x00000001u) != 0x00000000u)";
            bits.has_pf = true;
            bits.pf = "((" + lhs + " & 0x00000004u) != 0x00000000u)";
            bits.has_zf = true;
            bits.zf = "((" + lhs + " & 0x00000040u) != 0x00000000u)";
            bits.has_sf = true;
            bits.sf = "((" + lhs + " & 0x00000080u) != 0x00000000u)";
            bits.has_of = true;
            bits.of = "(false)";
            break;
        case FlagKind::Bt:
            bits.has_cf = true;
            bits.cf = "(" + result + " != 0x00000000u)";
            break;
        case FlagKind::Mul:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(" + result + " != 0x00000000u)";
            bits.of = bits.cf;
            break;
        case FlagKind::Imul:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(static_cast<std::int64_t>(static_cast<std::int32_t>(" +
                      lhs + ")) * static_cast<std::int64_t>(" +
                      "static_cast<std::int32_t>(" + rhs + ")) != " +
                      "static_cast<std::int64_t>(static_cast<std::int32_t>(" +
                      result + ")))";
            bits.of = bits.cf;
            break;
        case FlagKind::None:
            break;
    }
    return bits;
}

ProducerMeta Lowerer::meta_for_insn(const DecodedInsn& insn) const {
    ProducerMeta meta;
    if (is_supported_atomic_form(insn)) {
        if (insn.mnemonic.rfind("xadd", 0) == 0) {
            meta.kind = FlagKind::Add;
            meta.width = 32;
            return meta;
        }
        if (insn.mnemonic.rfind("cmpxchg", 0) == 0) {
            meta.kind = FlagKind::Cmp;
            meta.width = 32;
            return meta;
        }
    }
    switch (insn.op) {
        case Op::Cmp:
            meta.kind = FlagKind::Cmp;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Test:
            meta.kind = FlagKind::Test;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Add:
            meta.kind = FlagKind::Add;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Sub:
            meta.kind = FlagKind::Sub;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::And:
            meta.kind = FlagKind::And;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Or:
            meta.kind = FlagKind::Or;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Xor:
            meta.kind = FlagKind::Xor;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Inc:
            meta.kind = FlagKind::Inc;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Dec:
            meta.kind = FlagKind::Dec;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Neg:
            meta.kind = FlagKind::Neg;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Shl:
        case Op::Shr:
        case Op::Sar: {
            if (insn.op == Op::Shl) meta.kind = FlagKind::Shl;
            if (insn.op == Op::Shr) meta.kind = FlagKind::Shr;
            if (insn.op == Op::Sar) meta.kind = FlagKind::Sar;
            // Shifts by CL use the same 5-bit count mask as immediates, but
            // the count is unknown until runtime.
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        }
        case Op::Rol:
            meta.kind = FlagKind::Rol;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Ror:
            meta.kind = FlagKind::Ror;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Shld:
        case Op::Shrd:
            meta.kind = insn.op == Op::Shld ? FlagKind::Shld
                                            : FlagKind::Shrd;
            meta.width = 32;
            if (insn.operand_count == 3) {
                if (insn.operands[2].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[2].imm) & 31u;
                } else if (insn.operands[2].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Rcr:
            meta.kind = FlagKind::Rcr;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Sahf:
            meta.kind = FlagKind::Sahf;
            meta.width = 32;
            return meta;
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            meta.kind = FlagKind::Bt;
            meta.width = 32;
            return meta;
        case Op::Sbb:
            meta.kind = FlagKind::Sbb;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Adc:
            meta.kind = FlagKind::Adc;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Mul:
            meta.kind = FlagKind::Mul;
            meta.width = 32;
            return meta;
        case Op::Imul:
            meta.kind = FlagKind::Imul;
            meta.width = 32;
            return meta;
        default:
            return meta;
    }
}

bool Lowerer::cond_required_bits(Cond cond, u8* bits) {
    bool cf = false;
    bool zf = false;
    bool sf = false;
    bool of = false;
    bool pf = false;
    *bits = 0;
    if (!cond_requires(cond, &cf, &zf, &sf, &of, &pf)) return false;
    if (cf) *bits |= kFlagCf;
    if (zf) *bits |= kFlagZf;
    if (sf) *bits |= kFlagSf;
    if (of) *bits |= kFlagOf;
    if (pf) *bits |= kFlagPf;
    return true;
}

bool Lowerer::bit_components(FlagKind kind, u8 width, u32 count, u8 bits,
                             bool* need_lhs, bool* need_rhs, bool* need_result) {
    *need_lhs = false;
    *need_rhs = false;
    *need_result = false;
    if (bits == 0) return true;
    const bool cf = (bits & kFlagCf) != 0;
    const bool zf = (bits & kFlagZf) != 0;
    const bool sf = (bits & kFlagSf) != 0;
    const bool of = (bits & kFlagOf) != 0;
    const bool pf = (bits & kFlagPf) != 0;
    const bool zsp = zf || sf || pf;
    switch (kind) {
        case FlagKind::Cmp:
        case FlagKind::Sub:
        case FlagKind::Sbb:
            *need_lhs = cf || of;
            *need_rhs = cf || of;
            *need_result = zsp || of;
            return true;
        case FlagKind::Add:
            *need_lhs = cf || of;
            *need_rhs = of;
            *need_result = zsp || cf || of;
            return true;
        case FlagKind::Adc:
            *need_lhs = cf || of;
            *need_rhs = of;
            *need_result = zsp || cf || of;
            return true;
        case FlagKind::And:
        case FlagKind::Or:
        case FlagKind::Xor:
        case FlagKind::Test:
            *need_result = zsp;
            return true;
        case FlagKind::Inc:
            *need_result = zsp || of;
            return true;
        case FlagKind::Dec:
            *need_lhs = of;
            *need_result = zsp;
            return true;
        case FlagKind::Neg:
            *need_lhs = cf || of;
            *need_result = zsp;
            return true;
        case FlagKind::Shl:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp || (of && count == 1);
            return true;
        case FlagKind::Shr:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp;
            return true;
        case FlagKind::Sar:
            *need_lhs = cf;
            *need_result = zsp;
            return true;
        case FlagKind::Rol:
            *need_result = cf || (of && count == 1);
            return true;
        case FlagKind::Ror:
            *need_result = cf || (of && count == 1);
            return true;
        case FlagKind::Shld:
        case FlagKind::Shrd:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp || (of && count == 1);
            return true;
        case FlagKind::Rcr:
            *need_lhs = cf || (of && count == 1);
            return true;
        case FlagKind::Sahf:
            *need_lhs = cf || zf || sf || pf;
            return true;
        case FlagKind::Bt:
            *need_result = cf;
            return true;
        case FlagKind::Mul:
            *need_result = cf || of;
            return true;
        case FlagKind::Imul:
            *need_lhs = cf || of;
            *need_rhs = cf || of;
            *need_result = cf || of;
            return true;
        case FlagKind::None:
            return false;
    }
    (void)width;
    return false;
}

FlagEffect Lowerer::flag_effect_for(std::size_t index, bool carry_lowered) const {
    const DecodedInsn& insn = insns_[index];
    FlagEffect effect;
    if (insn.op == Op::Jmp || insn.op == Op::Ret || insn.op == Op::Int3) {
        effect.non_fallthrough = true;
        return effect;
    }
    if (states_[index].structural) {
        if (is_sub_add_esp_imm(insn)) {
            effect.writes = kFlagAll;
        }
        return effect;
    }
    if (insn.op == Op::Call) {
        effect.writes = kFlagAll;
        return effect;
    }
    const ProducerMeta meta = meta_for_insn(insn);
    if (!states_[index].manual_pre && meta.kind != FlagKind::None) {
        if ((meta.kind == FlagKind::Sbb || meta.kind == FlagKind::Adc ||
             meta.kind == FlagKind::Rcr) &&
            !carry_lowered) {
            if (meta.kind == FlagKind::Rcr && !meta.variable_count &&
                meta.count == 0) {
                return effect;
            }
            effect.writes = kFlagAll;
            return effect;
        }
        switch (meta.kind) {
            case FlagKind::Cmp:
            case FlagKind::Test:
            case FlagKind::Add:
            case FlagKind::Sub:
            case FlagKind::And:
            case FlagKind::Or:
            case FlagKind::Xor:
            case FlagKind::Neg:
            case FlagKind::Sbb:
            case FlagKind::Adc:
                effect.writes = kFlagAll;
                effect.defines = kFlagAll;
                return effect;
            case FlagKind::Inc:
            case FlagKind::Dec:
                effect.writes = kFlagZf | kFlagSf | kFlagOf | kFlagPf;
                effect.defines = effect.writes;
                return effect;
            case FlagKind::Shl:
            case FlagKind::Shr:
            case FlagKind::Sar:
                if (meta.variable_count || meta.width != 32) {
                    // CL may be zero (flags untouched) or nonzero (flags
                    // overwritten); 8/16-bit shift flag corner cases differ
                    // from the 32-bit formulas. Conservatively write every
                    // flag bit without defining any static expression.
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagAll;
                effect.defines = kFlagCf | kFlagZf | kFlagSf | kFlagPf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Rol:
                if (meta.variable_count) {
                    // The CL count is unknown; never fuse a static CF/OF
                    // expression from this producer.
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Ror:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Shld:
            case FlagKind::Shrd:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagAll;
                effect.defines = kFlagCf | kFlagZf | kFlagSf | kFlagPf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Rcr:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Sahf:
                effect.writes = kFlagAll;
                effect.defines = kFlagAll;
                return effect;
            case FlagKind::Bt:
                effect.writes = kFlagAll;
                effect.defines = kFlagCf;
                return effect;
            case FlagKind::Mul:
            case FlagKind::Imul:
                effect.writes = kFlagAll;
                effect.defines = kFlagCf | kFlagOf;
                return effect;
            case FlagKind::None:
                return effect;
        }
    }
    // Unsupported / manual_pre instructions.
    if (insn.op == Op::Mov || insn.op == Op::Movzx || insn.op == Op::Movsx ||
        insn.op == Op::Not || insn.op == Op::Lea || insn.op == Op::Push ||
        insn.op == Op::Pop || insn.op == Op::Nop || insn.op == Op::Cdq ||
        insn.op == Op::Leave || insn.op == Op::Setcc || insn.op == Op::Jcc ||
        insn.op == Op::Fld || insn.op == Op::Stosd || insn.op == Op::Xlat ||
        insn.op == Op::Bswap || insn.op == Op::Cwde || insn.op == Op::Cbw ||
        insn.op == Op::Cwd) {
        return effect;
    }
    if (meta.kind != FlagKind::None) {
        // A producer shape that was rejected by check_instruction: its flag
        // effect is unknown, so block without tracing through it.
        effect.writes = kFlagAll;
        return effect;
    }
    // String ops: movs/stos/lods/ins/outs leave EFLAGS untouched; scas/cmps
    // write the arithmetic flags without a statically fused expression, so
    // conservative flag scanning (writes=kFlagAll, defines=0) refuses to
    // trace flags through them to an earlier producer such as cmp.
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (string_plan.kind == StringOpKind::Scas ||
            string_plan.kind == StringOpKind::Cmps) {
            effect.writes = kFlagAll;
            return effect;
        }
        return effect;
    }
    if (is_known_no_flag_mnemonic(insn.mnemonic)) {
        return effect;
    }
    effect.writes = kFlagAll;
    return effect;
}

std::string Lowerer::bit_expr_from_info(const FlagInfo& info, u8 bit) const {
    const FlagBits bits = bits_for(info);
    switch (bit) {
        case kFlagCf: return bits.has_cf ? bits.cf : std::string();
        case kFlagZf: return bits.has_zf ? bits.zf : std::string();
        case kFlagSf: return bits.has_sf ? bits.sf : std::string();
        case kFlagOf: return bits.has_of ? bits.of : std::string();
        case kFlagPf: return bits.has_pf ? bits.pf : std::string();
        default: return std::string();
    }
}

FlagInfo Lowerer::producer_info_for_plan(std::size_t index) const {
    FlagInfo info;
    if (index >= insns_.size()) return info;
    const ProducerMeta meta = meta_for_insn(insns_[index]);
    info.kind = meta.kind;
    info.width = meta.width;
    info.count = meta.count;
    if (index < producer_plans_.size()) {
        const ProducerPlan& plan = producer_plans_[index];
        if (plan.need_lhs) info.lhs = plan.lhs_temp;
        if (plan.need_rhs) info.rhs = plan.rhs_temp;
        if (plan.need_result) info.result = plan.result_temp;
    }
    return info;
}

bool Lowerer::condition_from_plan(std::size_t index,
                                  std::string* condition) const {
    const ConsumerPlan& plan = consumer_plans_[index];
    if (!plan.analyzed || !plan.ok) return false;
    std::string cf;
    std::string zf;
    std::string sf;
    std::string of;
    std::string pf;
    bool ready = true;
    const auto take = [&](int b, u8 bit, std::string* out) {
        if (!plan.phi_expr[b].empty()) {
            *out = plan.phi_expr[b];
            return;
        }
        const std::size_t src = plan.src[b];
        if (src == kNpos) {
            ready = false;
            return;
        }
        const std::string expr = bit_expr_from_info(producer_infos_[src], bit);
        if (expr.empty()) {
            ready = false;
            return;
        }
        *out = expr;
    };
    if ((plan.required & kFlagCf) != 0) take(0, kFlagCf, &cf);
    if ((plan.required & kFlagZf) != 0) take(1, kFlagZf, &zf);
    if ((plan.required & kFlagSf) != 0) take(2, kFlagSf, &sf);
    if ((plan.required & kFlagOf) != 0) take(3, kFlagOf, &of);
    if ((plan.required & kFlagPf) != 0) take(4, kFlagPf, &pf);
    if (!ready) return false;
    *condition = cond_from_bits(insns_[index].cond, cf, zf, sf, of, pf);
    return !condition->empty();
}

bool Lowerer::cf_from_plan(std::size_t index, std::string* cf_expr) const {
    const ConsumerPlan& plan = consumer_plans_[index];
    if (!plan.analyzed || !plan.ok) return false;
    if (!plan.phi_expr[0].empty()) {
        *cf_expr = plan.phi_expr[0];
        return true;
    }
    if (plan.src[0] == kNpos) return false;
    *cf_expr = bit_expr_from_info(producer_infos_[plan.src[0]], kFlagCf);
    return !cf_expr->empty();
}

bool Lowerer::call_gate_reliable(const abi::BodyAbiResolution& abi) const {
    if (!abi.generated || abi.width_unconfirmed || abi.type_unconfirmed ||
        !abi.unsupported_reason.empty()) {
        return false;
    }
    for (const std::string& token : split_reason_tokens(abi.unknown_reasons)) {
        if (!is_allowed_unknown_reason(token)) return false;
    }
    return true;
}

std::string Lowerer::blocking_unknown_reasons(
    const abi::BodyAbiResolution& abi) const {
    std::string out;
    for (const std::string& token : split_reason_tokens(abi.unknown_reasons)) {
        if (is_allowed_unknown_reason(token)) continue;
        if (!out.empty()) out += ",";
        out += token;
    }
    return out;
}

std::vector<u32> Lowerer::callee_stack_offsets(
    const abi::BodyAbiResolution& abi) const {
    std::vector<u32> offsets;
    if (!abi.stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi.stack_params) {
            const u32 width = arg.width_bits == 0 ? 32u : arg.width_bits;
            const u32 slots = width <= 32u ? 1u : (width + 31u) / 32u;
            for (u32 q = 0; q < slots; ++q) {
                offsets.push_back(arg.stack_off + q * 4u);
            }
        }
    } else {
        offsets = abi.stack_offsets;
    }
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
    return offsets;
}

u32 Lowerer::callee_stack_slots(const abi::BodyAbiResolution& abi) const {
    const std::vector<u32> offsets = callee_stack_offsets(abi);
    return offsets.empty() ? 0u : (offsets.back() / 4u + 1u);
}

void Lowerer::analyze_flags() {
    const std::size_t count = insns_.size();
    producer_plans_.assign(count, ProducerPlan{});
    consumer_plans_.assign(count, ConsumerPlan{});
    producer_infos_.assign(count, FlagInfo{});
    is_branch_target_.assign(count, false);
    temp_counter_ = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const DecodedInsn& insn = insns_[i];
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct && insn.branch_target) {
            const auto found = index_by_ea_.find(*insn.branch_target);
            if (found != index_by_ea_.end()) {
                is_branch_target_[found->second] = true;
            }
        }
    }
    flag_effects_.assign(count, FlagEffect{});
    for (std::size_t i = 0; i < count; ++i) {
        const Op op = insns_[i].op;
        flag_effects_[i] =
            flag_effect_for(i, op != Op::Sbb && op != Op::Adc &&
                                   op != Op::Rcr);
    }

    // Block-exit flag producer dataflow (for cross-block / branch-target
    // flag Phi merging). Value kNpos = no definite producer, kUninit = top
    // (not yet initialized); conflicting predecessor producers collapse to
    // kNpos. Sbb/Adc producers are not used by the merge (their CF input is
    // an expression, not a plain producer), so they remain conservative.
    flag_block_out_.clear();
    flag_phi_edges_.assign(count, {});
    flag_phi_decls_.clear();
    if (entry_block_ != kNpos && entry_block_ < blocks_.size()) {
        const std::size_t kUninit = kNpos - 2;
        const std::size_t kNoProducer = kNpos;
        std::vector<std::array<std::size_t, 5>> block_in(
            blocks_.size()), block_out(blocks_.size());
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            block_in[b].fill(kUninit);
            block_out[b].fill(kUninit);
        }
        block_in[entry_block_].fill(kNoProducer);
        bool stable = false;
        const std::size_t limit = blocks_.size() * 12u + 32u;
        for (std::size_t iter = 0; iter < limit; ++iter) {
            bool changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                std::array<std::size_t, 5> in;
                if (b == entry_block_) {
                    in.fill(kNoProducer);
                } else {
                    in.fill(kUninit);
                    bool any = false;
                    for (const std::size_t p : block_preds_[b]) {
                        if (p >= blocks_.size() || !blocks_[p].reachable) {
                            continue;
                        }
                        any = true;
                        for (int bit = 0; bit < 5; ++bit) {
                            const std::size_t val = block_out[p][bit];
                            if (val == kUninit) continue;
                            if (in[bit] == kUninit) {
                                in[bit] = val;
                            } else if (in[bit] != val) {
                                in[bit] = kNoProducer;
                            }
                        }
                    }
                    if (!any) in.fill(kNoProducer);
                }
                if (in != block_in[b]) {
                    block_in[b] = in;
                    changed = true;
                }
                std::array<std::size_t, 5> out = in;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    const FlagEffect& eff = flag_effects_[i];
                    for (int bit = 0; bit < 5; ++bit) {
                        const u8 mask = static_cast<u8>(1u << bit);
                        if ((eff.writes & mask) == 0) continue;
                        out[bit] = (eff.defines & mask) != 0
                                       ? i
                                       : kNoProducer;
                    }
                }
                if (out != block_out[b]) {
                    block_out[b] = out;
                    changed = true;
                }
            }
            if (!changed) {
                stable = true;
                break;
            }
        }
        if (stable) {
            flag_block_out_.assign(blocks_.size(), {});
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                for (int bit = 0; bit < 5; ++bit) {
                    const std::size_t val =
                        blocks_[b].reachable ? block_out[b][bit] : kNoProducer;
                    flag_block_out_[b][bit] =
                        val == kUninit ? kNoProducer : val;
                }
            }
        }
    }

    std::vector<u8> used_bits(count, 0);
    std::vector<bool> producer_cross(count, false);
    const auto attribute = [&](std::size_t consumer, const ConsumerPlan& plan) {
        for (int b = 0; b < 5; ++b) {
            const u8 bit = static_cast<u8>(1u << b);
            if ((plan.required & bit) == 0) continue;
            if (!plan.phi_expr[b].empty()) continue;
            const std::size_t src = plan.src[b];
            if (src == kNpos) continue;
            used_bits[src] = static_cast<u8>(used_bits[src] | bit);
            if (block_of_insn(src) != block_of_insn(consumer)) {
                producer_cross[src] = true;
            }
        }
        for (const auto& item : plan.merge_sources) {
            const std::size_t src = item.first;
            if (src >= used_bits.size()) continue;
            used_bits[src] = static_cast<u8>(used_bits[src] | item.second);
            producer_cross[src] = true;
        }
    };
    const auto plan_consumer = [&](std::size_t i, u8 required,
                                   ConsumerPlan* plan) {
        plan->required = required;
        plan->ok = scan_flag_sources(i, required, plan);
        if (plan->ok) return;
        if (plan->reason != Reason::FlagLabelBetween &&
            !(i < is_branch_target_.size() && is_branch_target_[i])) {
            return;
        }
        ConsumerPlan merged;
        merged.analyzed = true;
        merged.required = required;
        if (resolve_flag_merge(i, required, &merged)) {
            *plan = merged;
        }
    };

    for (std::size_t i = 0; i < count; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural || states_[i].manual_pre) continue;
        if (insn.op == Op::Jcc) {
            if (insn.branch != BranchKind::Direct || !insn.branch_target ||
                block_for_start(*insn.branch_target) == kNpos) {
                continue;  // manual branch for target/indirect reasons
            }
            ConsumerPlan plan;
            plan.analyzed = true;
            u8 required = 0;
            if (!cond_required_bits(insn.cond, &required) || required == 0) {
                plan.ok = false;
                plan.reason = Reason::FlagPrevNoProduce;
                plan.detail = "condition has no flag requirement";
                consumer_plans_[i] = plan;
                continue;
            }
            plan_consumer(i, required, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) attribute(i, plan);
            continue;
        }
        if (insn.op == Op::Setcc) {
            ConsumerPlan plan;
            plan.analyzed = true;
            u8 required = 0;
            if (!cond_required_bits(insn.cond, &required) || required == 0) {
                plan.ok = false;
                plan.reason = Reason::FlagPrevNoProduce;
                plan.detail = "condition has no flag requirement";
                consumer_plans_[i] = plan;
                continue;
            }
            plan_consumer(i, required, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) attribute(i, plan);
            continue;
        }
        if (insn.op == Op::Sbb || insn.op == Op::Adc) {
            ConsumerPlan plan;
            plan.analyzed = true;
            plan_consumer(i, kFlagCf, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) {
                attribute(i, plan);
                flag_effects_[i] = flag_effect_for(i, true);
            }
            continue;
        }
        if (insn.op == Op::Rcr) {
            const ProducerMeta meta = meta_for_insn(insn);
            if (meta.count == 0) continue;  // rotate by zero: no CF read
            ConsumerPlan plan;
            plan.analyzed = true;
            plan_consumer(i, kFlagCf, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) {
                attribute(i, plan);
                flag_effects_[i] = flag_effect_for(i, true);
            }
            continue;
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        const ProducerMeta meta = meta_for_insn(insns_[i]);
        if (meta.kind == FlagKind::None) continue;
        if ((insns_[i].op == Op::Sbb || insns_[i].op == Op::Adc ||
             insns_[i].op == Op::Rcr) &&
            !(consumer_plans_[i].analyzed && consumer_plans_[i].ok)) {
            continue;  // Sbb/Adc/Rcr rejected by the CF gate: manual writer
        }
        if (used_bits[i] == 0) continue;
        bool need_lhs = false;
        bool need_rhs = false;
        bool need_result = false;
        if (!bit_components(meta.kind, meta.width, meta.count, used_bits[i],
                            &need_lhs, &need_rhs, &need_result)) {
            continue;
        }
        ProducerPlan plan;
        plan.active = true;
        plan.need_lhs = need_lhs;
        plan.need_rhs = need_rhs;
        plan.need_result = need_result;
        plan.cross = producer_cross[i];
        if (need_lhs) plan.lhs_temp = new_temp();
        if (need_rhs) plan.rhs_temp = new_temp();
        if (need_result) plan.result_temp = new_temp();
        producer_plans_[i] = plan;
    }
}

bool Lowerer::scan_flag_sources(std::size_t consumer_index, u8 required,
                                ConsumerPlan* plan) const {
    plan->required = required;
    for (int b = 0; b < 5; ++b) plan->src[b] = kNpos;
    if (required == 0) {
        plan->ok = false;
        plan->reason = Reason::FlagPrevNoProduce;
        plan->detail = "condition has no flag requirement";
        return false;
    }
    u8 fail_reason[5] = {0, 0, 0, 0, 0};
    const char* const bit_names[5] = {"CF", "ZF", "SF", "OF", "PF"};
    u8 remaining = required;
    const auto block_bits = [&](u8 bits, Reason reason) {
        for (int b = 0; b < 5; ++b) {
            const u8 bit = static_cast<u8>(1u << b);
            if ((bits & bit) == 0) continue;
            if (fail_reason[b] == 0) {
                fail_reason[b] = static_cast<u8>(reason);
            }
            remaining = static_cast<u8>(remaining & ~bit);
        }
    };
    if (is_branch_target_[consumer_index]) {
        block_bits(required, Reason::FlagLabelBetween);
        plan->ok = false;
        plan->reason = Reason::FlagLabelBetween;
        plan->detail = "consumer itself is a branch target";
        return false;
    }
    const std::size_t consumer_block = block_of_insn(consumer_index);
    const bool consumer_reachable =
        consumer_block != kNpos && blocks_[consumer_block].reachable;
    std::size_t j = consumer_index;
    while (remaining != 0) {
        if (j == 0) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        --j;
        if (insns_[j].ea + insns_[j].length != insns_[j + 1].ea) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const std::size_t jb = block_of_insn(j);
        if (consumer_reachable && jb != kNpos && !blocks_[jb].reachable) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const FlagEffect effect = flag_effects_[j];
        if (effect.non_fallthrough) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const u8 written = static_cast<u8>(remaining & effect.writes);
        if (written != 0) {
            const u8 defined = static_cast<u8>(written & effect.defines);
            for (int b = 0; b < 5; ++b) {
                const u8 bit = static_cast<u8>(1u << b);
                if ((defined & bit) != 0) {
                    plan->src[b] = j;
                    remaining = static_cast<u8>(remaining & ~bit);
                }
            }
            const u8 undefined_bits =
                static_cast<u8>(written & static_cast<u8>(~effect.defines));
            if (undefined_bits != 0) {
                block_bits(undefined_bits, Reason::FlagPrevNoProduce);
            }
        }
        if (remaining == 0) break;
        if (is_branch_target_[j]) {
            block_bits(remaining, Reason::FlagLabelBetween);
            break;
        }
        // The entry instruction may not be the lowest index: insns_ is sorted
        // by EA and a shared out-of-line chunk can live below the entry. Stop
        // only when the backward scan actually reaches the entry instruction
        // (flags there come from the caller); scans inside a lower chunk stop
        // at the chunk start (gap, unreachable block or index 0) instead.
        if (j == entry_index_) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
    }
    if (remaining != 0) {
        // Defensive: the loop should have blocked every unresolved bit.
        block_bits(remaining, Reason::FlagPrevNotAdjacent);
    }
    // Deterministic reason precedence: no_produce > label_between > not_adjacent.
    bool saw_no_produce = false;
    bool saw_label = false;
    bool saw_not_adjacent = false;
    for (int b = 0; b < 5; ++b) {
        if (fail_reason[b] == static_cast<u8>(Reason::FlagPrevNoProduce)) {
            saw_no_produce = true;
        } else if (fail_reason[b] == static_cast<u8>(Reason::FlagLabelBetween)) {
            saw_label = true;
        } else if (fail_reason[b] ==
                   static_cast<u8>(Reason::FlagPrevNotAdjacent)) {
            saw_not_adjacent = true;
        }
    }
    if (!saw_no_produce && !saw_label && !saw_not_adjacent) {
        plan->ok = true;
        return true;
    }
    plan->ok = false;
    plan->reason = saw_no_produce
                       ? Reason::FlagPrevNoProduce
                       : (saw_label ? Reason::FlagLabelBetween
                                    : (saw_not_adjacent
                                           ? Reason::FlagPrevNotAdjacent
                                           : Reason::FlagPrevNoProduce));
    std::string detail;
    for (int b = 0; b < 5; ++b) {
        if (fail_reason[b] == 0) continue;
        if (!detail.empty()) detail += "; ";
        detail += bit_names[b];
        detail += "=";
        detail += reason_name(static_cast<Reason>(fail_reason[b]));
    }
    plan->detail = detail;
    return false;
}

bool Lowerer::resolve_flag_merge(std::size_t consumer_index, u8 required,
                                 ConsumerPlan* plan) {
    if (required == 0 || plan == nullptr) return false;
    if (flag_block_out_.size() != blocks_.size()) return false;
    const std::size_t cb = block_of_insn(consumer_index);
    if (cb == kNpos || cb >= blocks_.size() || !blocks_[cb].reachable) {
        return false;
    }
    // The merge consumes flags at the block entry, so the consumer must be
    // the first instruction of its block (a branch target).
    if (consumer_index != blocks_[cb].begin) return false;
    if (!is_branch_target_[consumer_index]) return false;
    std::vector<std::size_t> preds;
    for (const std::size_t p : block_preds_[cb]) {
        if (p < blocks_.size() && blocks_[p].reachable) preds.push_back(p);
    }
    if (preds.empty()) return false;

    std::array<std::vector<std::size_t>, 5> sources;
    for (int b = 0; b < 5; ++b) {
        const u8 bit = static_cast<u8>(1u << b);
        if ((required & bit) == 0) continue;
        for (const std::size_t p : preds) {
            const std::size_t src = flag_block_out_[p][b];
            if (src >= insns_.size()) return false;
            if (states_[src].structural || states_[src].manual_pre) {
                return false;
            }
            const ProducerMeta meta = meta_for_insn(insns_[src]);
            if (meta.kind == FlagKind::None || meta.kind == FlagKind::Sbb ||
                meta.kind == FlagKind::Adc || meta.kind == FlagKind::Rcr) {
                return false;
            }
            if ((flag_effects_[src].defines & bit) == 0) return false;
            bool need_lhs = false;
            bool need_rhs = false;
            bool need_result = false;
            if (!bit_components(meta.kind, meta.width, meta.count, bit,
                                &need_lhs, &need_rhs, &need_result)) {
                return false;
            }
            sources[b].push_back(src);
        }
    }

    for (int b = 0; b < 5; ++b) {
        const u8 bit = static_cast<u8>(1u << b);
        if ((required & bit) == 0) continue;
        if (sources[b].size() != preds.size()) return false;
        const std::string var =
            "fj_" + hex8(static_cast<u32>(blocks_[cb].start)) + "_" +
            std::to_string(b);
        if (std::find(flag_phi_decls_.begin(), flag_phi_decls_.end(), var) ==
            flag_phi_decls_.end()) {
            flag_phi_decls_.push_back(var);
        }
        plan->phi_expr[b] = var;
        for (std::size_t idx = 0; idx < preds.size(); ++idx) {
            const std::size_t p = preds[idx];
            const std::size_t src = sources[b][idx];
            bool exists = false;
            for (const FlagPhiEdge& edge : flag_phi_edges_[p]) {
                if (edge.to == cb && edge.var == var && edge.bit == bit) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                FlagPhiEdge edge;
                edge.to = cb;
                edge.var = var;
                edge.producer = src;
                edge.bit = bit;
                flag_phi_edges_[p].push_back(std::move(edge));
            }
            plan->merge_sources.emplace_back(src, bit);
        }
    }
    for (int b = 0; b < 5; ++b) plan->src[b] = kNpos;
    plan->analyzed = true;
    plan->ok = true;
    plan->reason = Reason::OpUnsupported;
    plan->detail.clear();
    return true;
}

void Lowerer::emit_flag_phi_edge(std::size_t from, std::size_t to,
                                 std::string& code,
                                 const std::string& indent) const {
    if (from >= flag_phi_edges_.size()) return;
    if (from < blocks_.size() && !blocks_[from].reachable) return;
    for (const FlagPhiEdge& edge : flag_phi_edges_[from]) {
        if (edge.to != to) continue;
        if (edge.producer >= insns_.size()) continue;
        const std::string expr = bit_expr_from_info(
            producer_info_for_plan(edge.producer), edge.bit);
        if (expr.empty()) continue;
        code += indent + edge.var + " = " + expr + ";\n";
    }
}

PendingEntry Lowerer::pending_from_index(std::size_t push_index) const {
    PendingEntry entry;
    entry.push_index = push_index;
    const DecodedInsn& insn = insns_[push_index];
    entry.push_ea = insn.ea;
    entry.length = insn.length;
    // Pushed width is the operand width (a 66-prefixed push pushes 16 bits);
    // Zydis stack_width is the stack-pointer width, not the operand width.
    entry.width_bits = insn.operand_count != 0
                           ? insn.operands[0].width_bits
                           : insn.stack_width_bits;
    if (push_index < insn_push_temp_.size() &&
        insn_push_temp_[push_index] != kNpos) {
        entry.value = "p" + std::to_string(insn_push_temp_[push_index]);
    }
    entry.mnemonic = insn.mnemonic;
    entry.op_class = instruction_class(insn);
    entry.form = instruction_form(insn);
    entry.origins = {push_index};
    entry.save_like = push_is_save_like(push_index);
    if (entry.width_bits == 32 && push_index < esp_delta_known_.size() &&
        esp_delta_known_[push_index]) {
        entry.depth_known = true;
        entry.depth = esp_delta_before_[push_index] - 4;
    }
    return entry;
}

PendingRef Lowerer::pending_ref_from_push(std::size_t push_index) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Push;
    ref.push_index = push_index;
    ref.width_bits = push_width_at(push_index);
    ref.origins = {push_index};
    ref.save_like = push_is_save_like(push_index);
    if (ref.width_bits == 32 && push_index < esp_delta_known_.size() &&
        esp_delta_known_[push_index]) {
        ref.depth_known = true;
        ref.depth = esp_delta_before_[push_index] - 4;
    }
    return ref;
}

std::string Lowerer::reserve_slot_name(guest_ea reserve_ea,
                                       std::size_t slot) const {
    return "pr_" + hex8(static_cast<u32>(reserve_ea)) + "_" +
           std::to_string(slot);
}

std::string Lowerer::reuse_slot_name(guest_ea write_ea,
                                     std::size_t lane) const {
    return "prw_" + hex8(static_cast<u32>(write_ea)) + "_" +
           std::to_string(lane);
}

PendingRef Lowerer::pending_ref_from_reuse(std::size_t write_index,
                                            std::size_t lane) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Reuse;
    ref.reuse_index = write_index;
    ref.reuse_lane = static_cast<u8>(lane);
    ref.width_bits = 32;
    ref.origins = {write_index};
    return ref;
}

PendingRef Lowerer::pending_ref_from_reserve(std::size_t reserve_index,
                                             std::size_t slot) const {
    PendingRef ref;
    ref.kind = PendingRef::Kind::Reserve;
    ref.reserve_index = reserve_index;
    ref.slot = slot;
    ref.width_bits = 32;
    ref.origins = {reserve_index};
    if (reserve_index < states_.size() &&
        states_[reserve_index].reserve_slots != 0 &&
        reserve_index < esp_delta_known_.size() &&
        esp_delta_known_[reserve_index]) {
        const std::int64_t bytes = static_cast<std::int64_t>(
            states_[reserve_index].reserve_slots) * 4;
        ref.depth_known = true;
        ref.depth = esp_delta_before_[reserve_index] - bytes +
                    static_cast<std::int64_t>(slot) * 4;
    }
    return ref;
}

void Lowerer::append_reserve_refs(std::vector<PendingRef>& pending,
                                  std::size_t reserve_index) const {
    if (reserve_index >= states_.size()) return;
    const std::size_t slots = states_[reserve_index].reserve_slots;
    for (std::size_t q = slots; q-- > 0;) {
        pending.push_back(pending_ref_from_reserve(reserve_index, q));
    }
}

void Lowerer::append_esp_slot_refs(std::vector<PendingRef>& pending,
                                   std::size_t alloc_index) const {
    if (alloc_index >= esp_slot_allocs_.size()) return;
    const EspSlotAlloc& alloc = esp_slot_allocs_[alloc_index];
    const std::size_t words = alloc.bytes / 4;
    for (std::size_t q = words; q-- > 0;) {
        PendingRef ref;
        ref.kind = PendingRef::Kind::EspSlot;
        ref.esp_alloc_index = alloc_index;
        ref.slot = q;
        ref.width_bits = 32;
        ref.is_addr_slot = true;
        if (alloc.sub_index < insns_.size()) {
            ref.origins = {alloc.sub_index};
        }
        pending.push_back(std::move(ref));
    }
}

void Lowerer::materialize_esp_slots(std::size_t alloc_index) {
    if (alloc_index >= esp_slot_allocs_.size()) return;
    std::vector<PendingRef> refs;
    append_esp_slot_refs(refs, alloc_index);
    for (const PendingRef& ref : refs) {
        pending_.push_back(pending_from_ref(ref));
    }
}

void Lowerer::materialize_reserve_slots(std::size_t sub_index,
                                        std::string& code) {
    if (sub_index >= states_.size() || sub_index >= insns_.size()) return;
    const std::size_t slots = states_[sub_index].reserve_slots;
    if (slots == 0) return;
    const guest_ea ea = insns_[sub_index].ea;
    for (std::size_t q = 0; q < slots; ++q) {
        code += kIndent + "std::uint32_t " +
                reserve_slot_name(ea, q) + " = 0;\n";
    }
    for (std::size_t q = slots; q-- > 0;) {
        pending_.push_back(
            pending_from_ref(pending_ref_from_reserve(sub_index, q)));
    }
}

std::string Lowerer::pending_phi_name(guest_ea block_start,
                                      std::size_t slot) const {
    return "pj_" + hex8(static_cast<u32>(block_start)) + "_" +
           std::to_string(slot);
}

PendingEntry Lowerer::pending_from_ref(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return pending_from_index(ref.push_index);
    }
    if (ref.kind == PendingRef::Kind::Reuse) {
        PendingEntry entry;
        entry.push_index = kNpos;
        if (ref.reuse_index < insns_.size()) {
            const DecodedInsn& write = insns_[ref.reuse_index];
            entry.push_ea = write.ea;
            entry.length = write.length;
        }
        entry.width_bits = 32;
        entry.value = reuse_slot_name(entry.push_ea, ref.reuse_lane);
        entry.origins = ref.origins;
        entry.mnemonic = "reuse";
        entry.op_class = "gp";
        entry.form = "reuse";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        return entry;
    }
    if (ref.kind == PendingRef::Kind::Reserve) {
        PendingEntry entry;
        entry.push_index = kNpos;
        const DecodedInsn& sub = insns_[ref.reserve_index];
        entry.push_ea = sub.ea;
        entry.length = sub.length;
        entry.width_bits = 32;
        entry.value = reserve_slot_name(sub.ea, ref.slot);
        entry.origins = ref.origins;
        entry.mnemonic = "reserve";
        entry.op_class = "gp";
        entry.form = "reserve";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        return entry;
    }
    if (ref.kind == PendingRef::Kind::EspSlot) {
        PendingEntry entry;
        entry.push_index = kNpos;
        if (ref.esp_alloc_index < esp_slot_allocs_.size()) {
            const EspSlotAlloc& alloc = esp_slot_allocs_[ref.esp_alloc_index];
            if (alloc.sub_index < insns_.size()) {
                entry.push_ea = insns_[alloc.sub_index].ea;
                entry.length = insns_[alloc.sub_index].length;
            }
            entry.value = "(rt::frame_base() + " +
                          hex_u32(static_cast<u32>(0u - alloc.frame_neg_offset)) +
                          ") + " + hex_u32(static_cast<u32>(ref.slot * 4));
        }
        entry.width_bits = 32;
        entry.origins = ref.origins;
        entry.mnemonic = "esp_slot";
        entry.op_class = "gp";
        entry.form = "esp_slot";
        entry.depth_known = ref.depth_known;
        entry.depth = ref.depth;
        entry.save_like = false;
        entry.is_addr_slot = true;
        return entry;
    }
    PendingEntry entry;
    entry.push_index = kNpos;
    entry.push_ea = 0;
    entry.length = 0;
    entry.width_bits = 32;
    entry.value = pending_phi_name(blocks_[ref.block].start, ref.slot);
    entry.origins = ref.origins;
    entry.mnemonic = "phi";
    entry.depth_known = ref.depth_known;
    entry.depth = ref.depth;
    entry.save_like = ref.save_like;
    entry.is_addr_slot = ref.is_addr_slot;
    return entry;
}

u8 Lowerer::pending_width(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return push_width_at(ref.push_index);
    }
    return 32;
}

guest_ea Lowerer::pending_origin_ea(const PendingRef& ref) const {
    if (ref.kind == PendingRef::Kind::Push) {
        return insns_[ref.push_index].ea;
    }
    if (ref.kind == PendingRef::Kind::Reuse &&
        ref.reuse_index < insns_.size()) {
        return insns_[ref.reuse_index].ea;
    }
    if (ref.kind == PendingRef::Kind::Reserve &&
        ref.reserve_index < insns_.size()) {
        return insns_[ref.reserve_index].ea;
    }
    if (!ref.origins.empty() && ref.origins.front() < insns_.size()) {
        return insns_[ref.origins.front()].ea;
    }
    return 0;
}

bool Lowerer::pending_is_save_like(const PendingRef& ref) const {
    if (ref.save_like) return true;
    if (ref.kind == PendingRef::Kind::Push) {
        return push_is_save_like(ref.push_index);
    }
    if (ref.kind == PendingRef::Kind::Reuse) return false;
    if (ref.kind == PendingRef::Kind::Reserve) return false;
    if (ref.kind == PendingRef::Kind::EspSlot) return false;
    // Conservative: a merged slot is save-like when any of its origins is.
    for (const std::size_t origin : ref.origins) {
        if (origin < insns_.size() && push_is_save_like(origin)) return true;
    }
    return false;
}

std::size_t Lowerer::non_save_pending_count(
    const std::vector<PendingRef>& pending) const {
    std::size_t count = 0;
    for (std::size_t k = pending.size(); k-- > 0;) {
        if (pending_is_save_like(pending[k])) break;
        ++count;
    }
    return count;
}

std::size_t Lowerer::non_save_pending_count(
    const std::vector<PendingEntry>& pending) const {
    std::size_t count = 0;
    for (std::size_t k = pending.size(); k-- > 0;) {
        if (pending[k].save_like) break;
        ++count;
    }
    return count;
}

void Lowerer::pop_non_save_pending(std::vector<PendingRef>& pending) const {
    while (!pending.empty() && !pending_is_save_like(pending.back())) {
        pending.pop_back();
    }
}

void Lowerer::pop_non_save_pending(std::vector<PendingEntry>& pending) const {
    while (!pending.empty() && !pending.back().save_like) {
        pending.pop_back();
    }
}

std::vector<PendingRef> Lowerer::simulate_pending(
    std::size_t block, const std::vector<PendingRef>& in,
    std::vector<PendingRef>* retired_out) const {
    return simulate_pending_range(block, in, blocks_[block].end, retired_out);
}

std::vector<PendingRef> Lowerer::simulate_pending_range(
    std::size_t block, const std::vector<PendingRef>& in,
    std::size_t end_index, std::vector<PendingRef>* retired_out) const {
    std::vector<PendingRef> pending = in;
    // Caller-cleanup residual slots: seeded from deterministic cross-block
    // incoming slots and updated in-block. Kept in the same bottom-to-top
    // order as `pending` and reactivated only by a write whose dword offset
    // equals the active pending depth.
    std::vector<PendingRef> retired =
        block < retired_in_.size() ? retired_in_[block]
                                   : std::vector<PendingRef>{};
    const auto reactivate = [&](std::size_t i) {
        if (i >= states_.size() || states_[i].manual_pre) return;
        const DecodedInsn& insn = insns_[i];
        for (u8 k = 0; k < insn.operand_count; ++k) {
            const Operand& operand = insn.operands[k];
            u8 width = 0;
            if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                continue;
            }
            const std::size_t off =
                static_cast<std::size_t>(operand.mem.disp / 4);
            if (off != pending.size()) continue;
            const std::size_t lanes = width == 64 ? 2u : 1u;
            if (retired.size() < lanes) continue;
            bool ok = true;
            for (std::size_t q = 0; q < lanes; ++q) {
                const PendingRef& r = retired[retired.size() - 1 - q];
                if (r.kind != PendingRef::Kind::Push || r.width_bits != 32 ||
                    r.push_index == kNpos) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            retired.resize(retired.size() - lanes);
            if (lanes == 2) {
                pending.insert(pending.begin(),
                               pending_ref_from_reuse(i, 1));
                pending.insert(pending.begin() + 1,
                               pending_ref_from_reuse(i, 0));
            } else {
                pending.insert(pending.begin(),
                               pending_ref_from_reuse(i, 0));
            }
        }
    };
    const std::size_t limit = std::min(end_index, blocks_[block].end);
    for (std::size_t i = blocks_[block].begin; i < limit; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural) {
            if (states_[i].clears_pending) {
                std::size_t words = 0;
                if (!plain_add_esp_cleanup_delta(insn, &words)) {
                    pending.clear();
                    retired.clear();
                } else if (words < pending.size()) {
                    if (!try_pop_pending_words(pending, words)) {
                        pending.clear();
                        retired.clear();
                    }
                } else {
                    const std::size_t take = pending.size();
                    if (take > 0 && !try_pop_pending_words(pending, take)) {
                        pending.clear();
                        retired.clear();
                    } else {
                        const std::size_t remaining = words - take;
                        if (retired.size() >= remaining) {
                            retired.resize(retired.size() - remaining);
                        } else {
                            pending.clear();
                            retired.clear();
                        }
                    }
                }
            }
            if (states_[i].reserve_slots > 0) {
                append_reserve_refs(pending, i);
            }
            const auto esp_it = esp_slot_by_sub_.find(i);
            if (esp_it != esp_slot_by_sub_.end()) {
                append_esp_slot_refs(pending, esp_it->second);
            }
            continue;
        }
        if (insn.op == Op::Push) {
            pending.push_back(pending_ref_from_push(i));
        } else if (insn.op == Op::Pop) {
            // P1.9: a manual non-call Pop does not silently consume pending.
            if (states_[i].manual_pre) {
                retired.clear();
                continue;
            }
            if (!pending.empty()) {
                if (!pending.back().is_addr_slot) {
                    pending.pop_back();
                }
            } else if (!retired.empty()) {
                u8 reg = 0xFF;
                if (is_plain_r32_pop(insn, &reg) && reg <= 2) {
                    const bool concrete =
                        retired.back().kind == PendingRef::Kind::Push &&
                        retired.back().push_index != kNpos;
                    if (concrete || register_dead_after(i, reg)) {
                        retired.pop_back();
                    }
                }
            }
        } else if (insn.op == Op::Call) {
            if (insn.branch != BranchKind::Direct) {
                const IndirectOverride* ov = find_indirect_override(insn.ea);
                if (ov != nullptr) {
                    // S2c: an override consumes only its stack_args top
                    // pushes; any extra pending pushes are retained.
                    for (u8 k = 0; k < ov->stack_args && !pending.empty();
                         ++k) {
                        pending.pop_back();
                    }
                    continue;
                }
            }
            const guest_ea target =
                insn.branch == BranchKind::Direct && insn.branch_target
                    ? *insn.branch_target
                    : 0;
            const CallGate gate = evaluate_call_gate(
                i, target, pending.size(), pending_ref_all_32(pending),
                non_save_pending_count(pending));
            const DirectPendingEffect effect =
                direct_pending_effect(i, gate, pending.size());
            if (effect == DirectPendingEffect::PopSlots) {
                if (!try_pop_pending_words(pending, gate.slots)) {
                    pending.clear();
                    retired.clear();
                }
            } else if (effect == DirectPendingEffect::ClearAll) {
                const std::size_t arg_window =
                    non_save_pending_count(pending);
                const bool dual_use =
                    gate.kind == CallGate::Kind::LiveTyped &&
                    gate.slots > arg_window;
                if (direct_caller_cleanup_call(i, pending)) {
                    if (dual_use) {
                        retired.insert(retired.end(), pending.begin(),
                                       pending.end());
                        pending.clear();
                    } else {
                        const std::size_t base = pending.size() - arg_window;
                        retired.insert(retired.end(), pending.begin() + base,
                                       pending.end());
                        pending.erase(pending.begin() + base, pending.end());
                    }
                } else {
                    retired.clear();
                    if (dual_use) {
                        pending.clear();
                    } else {
                        pop_non_save_pending(pending);
                    }
                }
            }
        } else if (states_[i].manual_pre) {
            retired.clear();
        } else {
            reactivate(i);
        }
    }
    if (retired_out != nullptr) *retired_out = std::move(retired);
    return pending;
}

void Lowerer::invalidate_reserve_candidates() {
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].reserve_slots == 0) continue;
        bool ok = true;
        const std::size_t block = block_of_insn(i);
        if (ok && (block == kNpos || block >= blocks_.size() ||
                   !blocks_[block].reachable)) {
            ok = false;
        }
        std::size_t call_index = kNpos;
        if (ok) {
            for (std::size_t j = i + 1; j < blocks_[block].end; ++j) {
                if (insns_[j].op == Op::Call) {
                    call_index = j;
                    break;
                }
                if (states_[j].manual_pre) {
                    ok = false;
                    break;
                }
                if (states_[j].structural && !states_[j].structural_noop) {
                    ok = false;
                    break;
                }
                if (!ok) break;
            }
        }
        if (ok && (call_index == kNpos || call_index >= states_.size() ||
                   states_[call_index].manual_pre ||
                   states_[call_index].structural)) {
            ok = false;
        }
        if (!ok) {
            states_[i].reserve_slots = 0;
            states_[i].clears_pending = true;
            const std::size_t owner_block = block_of_insn(i);
            for (std::size_t j = i + 1;
                 owner_block != kNpos && owner_block < blocks_.size() &&
                 j < blocks_[owner_block].end;
                 ++j) {
                if (insns_[j].op == Op::Call) break;
                if (states_[j].reserve_owner == i) {
                    states_[j].reserve_owner = kNpos;
                }
            }
        }
    }
}

bool Lowerer::reserve_block_consumed(std::size_t sub_index) const {
    if (sub_index >= states_.size() ||
        states_[sub_index].reserve_slots == 0) {
        return true;
    }
    const std::size_t slots = states_[sub_index].reserve_slots;
    const std::size_t block = block_of_insn(sub_index);
    if (block == kNpos || block >= blocks_.size() ||
        block >= pending_in_.size()) {
        return false;
    }
    std::size_t call_index = kNpos;
    for (std::size_t j = sub_index + 1; j < blocks_[block].end; ++j) {
        if (insns_[j].op == Op::Call) {
            call_index = j;
            break;
        }
    }
    if (call_index == kNpos) return false;
    std::vector<PendingRef> pending =
        simulate_pending_range(block, pending_in_[block], call_index);
    if (pending.size() < slots) return false;
    std::size_t base = kNpos;
    for (std::size_t q = 0; q < pending.size(); ++q) {
        const PendingRef& ref = pending[q];
        if (ref.kind != PendingRef::Kind::Reserve ||
            ref.reserve_index != sub_index) {
            continue;
        }
        if (ref.slot == slots - 1 && base == kNpos) {
            base = q;
        } else if (base == kNpos) {
            return false;
        }
    }
    if (base == kNpos || base + slots > pending.size()) return false;
    for (std::size_t a = 0; a < slots; ++a) {
        const PendingRef& ref = pending[base + a];
        if (ref.kind != PendingRef::Kind::Reserve ||
            ref.reserve_index != sub_index ||
            ref.slot != slots - 1 - a) {
            return false;
        }
    }
    for (std::size_t q = 0; q < pending.size(); ++q) {
        if (q >= base && q < base + slots) continue;
        const PendingRef& ref = pending[q];
        if (ref.kind == PendingRef::Kind::Reserve &&
            ref.reserve_index == sub_index) {
            return false;
        }
    }
    const auto reserve_left = [&](const std::vector<PendingRef>& list) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Reserve &&
                ref.reserve_index == sub_index) {
                return true;
            }
        }
        return false;
    };
    const auto apply_call = [&](std::size_t call_index,
                                std::vector<PendingRef>& list) -> bool {
        if (call_index >= states_.size() ||
            call_index >= insns_.size() ||
            states_[call_index].manual_pre ||
            states_[call_index].structural) {
            return false;
        }
        const DecodedInsn& call = insns_[call_index];
        if (call.op != Op::Call) return false;
        if (call.branch != BranchKind::Direct) {
            if (call_index >= indirect_plans_.size()) return false;
            const IndirectPlan& plan = indirect_plans_[call_index];
            if (!plan.valid || !plan.live) return false;
            if (!pending_ref_all_32(list)) return false;
            if (plan.stack_args > list.size()) return false;
            return try_pop_pending_words(list, plan.stack_args);
        }
        if (!call.branch_target) return false;
        if (!pending_ref_all_32(list)) return false;
        const CallGate gate = evaluate_call_gate(
            call_index, *call.branch_target, list.size(), true);
        if (gate.kind == CallGate::Kind::LiveImport) {
            const EmitImportContract* contract =
                find_import_contract(gate.target.slot_ea);
            if (contract == nullptr || contract->shim_name.empty()) {
                if (list.size() > 255) return false;
                list.clear();
                return true;
            }
            if (target_abs_slot_written(contract->slot_ea)) return false;
            if (contract->is_cdecl_varargs) {
                if (list.size() < contract->stack_slots ||
                    list.size() > 255) {
                    return false;
                }
            } else if (contract->state != ImportContractState::Usable ||
                       list.size() != contract->stack_slots) {
                return false;
            }
            list.clear();
            return true;
        }
        if (gate.kind != CallGate::Kind::LiveTyped ||
            gate.target.abi == nullptr) {
            return false;
        }
        const DirectPendingEffect effect =
            direct_pending_effect(call_index, gate, list.size());
        if (effect == DirectPendingEffect::ClearAll) {
            list.clear();
            return true;
        }
        if (effect == DirectPendingEffect::PopSlots) {
            return try_pop_pending_words(list, gate.slots);
        }
        return effect == DirectPendingEffect::KeepAll;
    };
    if (!apply_call(call_index, pending)) return false;
    if (!reserve_left(pending)) return true;
    // A nested call (for example a stdcall helper that pops only its own
    // top push) may leave the reservations pending for a later call or
    // explicit cleanup in the same block. Continue the exact pending
    // evolution and require the reservation to disappear before any branch
    // or block end.
    for (std::size_t j = call_index + 1; j < blocks_[block].end; ++j) {
        const DecodedInsn& d = insns_[j];
        if (states_[j].structural) {
            if (states_[j].clears_pending) {
                std::size_t words = 0;
                if (!(plain_add_esp_cleanup_delta(d, &words) &&
                      try_pop_pending_words(pending, words))) {
                    pending.clear();
                }
            }
            if (states_[j].reserve_slots > 0) {
                append_reserve_refs(pending, j);
            }
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (states_[j].manual_pre) return false;
        if (d.op == Op::Push) {
            if (d.operand_width_bits != 32 ||
                (d.stack_width_bits != 0 && d.stack_width_bits != 32) ||
                d.operand_count != 1) {
                return false;
            }
            pending.push_back(pending_ref_from_push(j));
            continue;
        }
        if (d.op == Op::Pop) {
            if (!pending.empty()) pending.pop_back();
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (d.op == Op::Call) {
            if (!apply_call(j, pending)) return false;
            if (!reserve_left(pending)) return true;
            continue;
        }
        if (d.op == Op::Jmp || d.op == Op::Jcc || d.op == Op::Ret ||
            d.op == Op::Int3 || d.op == Op::Leave ||
            is_unmodeled_stack_effect(d) ||
            (d.gpr_write_mask & gpr_bit(4)) != 0) {
            return false;
        }
        for (u8 k = 0; k < d.operand_count; ++k) {
            const Operand& op = d.operands[k];
            if (op.kind == OperandKind::Reg &&
                (op.reg.cls == RegClass::Gpr32 ||
                 op.reg.cls == RegClass::Gpr16) &&
                op.reg.index == 4) {
                return false;
            }
            if (op.kind == OperandKind::Mem &&
                ((op.mem.has_base && op.mem.base.index == 4) ||
                 (op.mem.has_index && op.mem.index.index == 4))) {
                return false;
            }
        }
    }
    return !reserve_left(pending);
}

bool Lowerer::simulate_pending_lost(std::size_t block, bool lost) const {
    for (std::size_t i = blocks_[block].begin; i < blocks_[block].end; ++i) {
        if (states_[i].structural) {
            if (states_[i].clears_pending) lost = false;
            continue;
        }
        const DecodedInsn& insn = insns_[i];
        if (insn.op == Op::Push || insn.op == Op::Pop) continue;
        if (insn.op == Op::Call) {
            // Explicit indirect overrides carry exact stack_args just like
            // direct/auto-inferred calls, so do not preserve incoming taint.
            lost = false;
            continue;
        }
        if (insn.op == Op::Jmp) {
            if (insn.branch == BranchKind::Direct && insn.branch_target &&
                block_for_start(*insn.branch_target) != kNpos) {
                continue;
            }
            lost = false;
            continue;
        }
        if (insn.op == Op::Jcc) continue;
        if (insn.op == Op::Ret) {
            lost = false;
            continue;
        }
    }
    return lost;
}

void Lowerer::compute_pending_lost_taint(const std::vector<bool>& conflict,
                                         std::vector<bool>& lost) const {
    const std::size_t count = blocks_.size();
    lost.assign(count, false);
    if (entry_block_ == kNpos) return;
    std::vector<bool> out_lost(count, false);
    std::vector<bool> queued(count, false);
    std::vector<std::size_t> work;
    work.reserve(count);
    for (std::size_t b = 0; b < count; ++b) {
        queued[b] = true;
        work.push_back(b);
    }
    std::size_t edge_count = 0;
    for (std::size_t b = 0; b < count; ++b) {
        edge_count += blocks_[b].succ.size();
    }
    const std::size_t relaxation_limit = count + edge_count + 1;
    std::size_t relaxations = 0;
    std::size_t cursor = 0;
    bool converged = true;
    while (cursor < work.size()) {
        if (++relaxations > relaxation_limit) {
            converged = false;
            break;
        }
        const std::size_t b = work[cursor++];
        queued[b] = false;
        bool in_lost = b < conflict.size() && conflict[b];
        if (!in_lost && b != entry_block_) {
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (out_lost[p]) {
                    in_lost = true;
                    break;
                }
            }
        }
        bool changed = false;
        if (in_lost != lost[b]) {
            lost[b] = in_lost;
            changed = true;
        }
        const bool out = simulate_pending_lost(b, in_lost);
        if (out != out_lost[b]) {
            out_lost[b] = out;
            changed = true;
        }
        if (!changed || is_noreturn_block_end(b)) continue;
        for (const std::size_t s : blocks_[b].succ) {
            if (!blocks_[s].reachable) continue;
            if (queued[s]) continue;
            queued[s] = true;
            work.push_back(s);
        }
    }
    if (!converged) {
        lost.assign(count, true);
    }
}

bool Lowerer::pending_merge_eligible(
    std::size_t block, const std::vector<std::size_t>& preds,
    const std::vector<bool>& lost) const {
    if (block == entry_block_ || block >= blocks_.size() ||
        !blocks_[block].reachable) {
        return false;
    }
    if (preds.size() < 2) return false;
    std::size_t k = 0;
    for (std::size_t idx = 0; idx < preds.size(); ++idx) {
        const std::size_t p = preds[idx];
        if (p < lost.size() && simulate_pending_lost(p, lost[p])) return false;
        if (idx == 0) {
            k = pending_out_[p].size();
        } else if (pending_out_[p].size() != k) {
            return false;
        }
    }
    if (k == 0 || k > 256) return false;
    // Identical predecessor stacks propagate through the baseline rule; they
    // never need Phi slots.
    for (std::size_t idx = 1; idx < preds.size(); ++idx) {
        if (!pending_ref_stack_same_identity(pending_out_[preds.front()],
                                             pending_out_[preds[idx]])) {
            break;
        }
        if (idx + 1 == preds.size()) return false;
    }
    for (std::size_t i = 0; i < k; ++i) {
        const auto ref_is_addr = [](const PendingRef& r) {
            return r.kind == PendingRef::Kind::EspSlot ||
                   (r.kind == PendingRef::Kind::Phi && r.is_addr_slot);
        };
        const bool expect_addr = ref_is_addr(pending_out_[preds.front()][i]);
        for (const std::size_t p : preds) {
            const PendingRef& ref = pending_out_[p][i];
            if (ref.width_bits != 32) return false;
            if (ref_is_addr(ref) != expect_addr) return false;
            if (expect_addr) continue;
            if (ref.origins.empty()) return false;
            if (ref.kind == PendingRef::Kind::Phi && ref.width_bits != 32) {
                return false;
            }
            for (const std::size_t o : ref.origins) {
                if (o >= insns_.size() || o >= states_.size()) return false;
                if (insns_[o].op != Op::Push) return false;
                if (states_[o].structural || states_[o].manual_pre) return false;
                if (push_width_at(o) != 32) return false;
            }
        }
    }
    return true;
}

void Lowerer::compute_pending_flow() {
    call_esp_slot_feed_.clear();
    const std::size_t count = blocks_.size();
    pending_merge_join_.assign(count, false);
    pending_merge_arity_.assign(count, 0);
    pending_cyclic_.assign(count, false);
    pending_in_.assign(count, {});
    pending_out_.assign(count, {});
    retired_in_.assign(count, {});
    retired_out_.assign(count, {});
    bool changed = true;
    std::size_t iterations = 0;
    while (changed && iterations++ < 64) {
        changed = false;
        for (std::size_t b = 0; b < count; ++b) {
            std::vector<PendingRef> in;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                std::vector<PendingRef> first;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (!any) {
                        first = pending_out_[p];
                        any = true;
                    } else if (!pending_ref_stack_same_identity(
                                   pending_out_[p], first)) {
                        same = false;
                    }
                }
                // P1.7: propagate when all reachable predecessors agree
                // exactly; otherwise the join consumes nothing.
                if (any && same) in = first;
            }
            if (in.size() > 256) in.clear();
            if (!pending_ref_stack_same_identity(in, pending_in_[b])) {
                pending_in_[b] = in;
                changed = true;
            }
            std::vector<PendingRef> r_in;
            if (b != entry_block_) {
                bool r_any = false;
                bool r_same_size = true;
                std::size_t r_size = 0;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (!r_any) {
                        r_size = retired_out_[p].size();
                        r_any = true;
                    } else if (retired_out_[p].size() != r_size) {
                        r_same_size = false;
                        break;
                    }
                }
                if (r_any && r_same_size && r_size <= 256) {
                    r_in.resize(r_size);
                    for (std::size_t k = 0; k < r_size; ++k) {
                        bool r_ok = true;
                        bool r_first = true;
                        PendingRef r_ref;
                        for (const std::size_t p : block_preds_[b]) {
                            if (!blocks_[p].reachable ||
                                is_noreturn_block_end(p)) {
                                continue;
                            }
                            const PendingRef& cand = retired_out_[p][k];
                            if (cand.kind != PendingRef::Kind::Push ||
                                cand.width_bits != 32 ||
                                cand.push_index == kNpos) {
                                r_ok = false;
                                break;
                            }
                            if (r_first) {
                                r_ref = cand;
                                r_first = false;
                            } else if (cand.push_index != r_ref.push_index) {
                                r_ok = false;
                                break;
                            }
                        }
                        if (r_ok && !r_first) r_in[k] = r_ref;
                    }
                }
            }
            if (!pending_ref_stack_same_identity(r_in, retired_in_[b])) {
                retired_in_[b] = std::move(r_in);
                changed = true;
            }
            std::vector<PendingRef> r_out;
            std::vector<PendingRef> out =
                simulate_pending(b, pending_in_[b], &r_out);
            if (out.size() > 256) out.clear();
            if (r_out.size() > 256) r_out.clear();
            if (!pending_ref_stack_same_identity(r_out, retired_out_[b])) {
                retired_out_[b] = std::move(r_out);
                changed = true;
            }
            if (!pending_ref_stack_same_identity(out, pending_out_[b])) {
                pending_out_[b] = out;
                changed = true;
            }
        }
    }
    pending_fixed_point_failed_ = changed;
    if (!changed) {
        // Optimistically propagate callee-save-like bottom prefixes across
        // cycles (e.g. `push esi` before a loop, `pop esi` after the loop).
        // Seed blocks whose incoming pending is empty and whose non-empty
        // reachable predecessors share a common `save_like` prefix, then verify
        // that every seeded block reaches a true fixed point where all
        // reachable predecessors agree.
        std::vector<bool> seeded(count, false);
        std::vector<std::vector<PendingRef>> seed_val(count);
        bool any_seeded = false;
        for (std::size_t b = 0; b < count; ++b) {
            if (b == entry_block_ || !blocks_[b].reachable ||
                !pending_in_[b].empty()) {
                continue;
            }
            std::vector<PendingRef> prefix;
            bool has_prefix = false;
            bool ok = true;
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (pending_out_[p].empty()) continue;
                std::vector<PendingRef> p_prefix;
                for (const PendingRef& ref : pending_out_[p]) {
                    if (!pending_is_save_like(ref)) break;
                    p_prefix.push_back(ref);
                }
                if (p_prefix.empty()) {
                    ok = false;
                    break;
                }
                if (!has_prefix) {
                    prefix = std::move(p_prefix);
                    has_prefix = true;
                } else if (!pending_ref_stack_same_identity(p_prefix, prefix)) {
                    ok = false;
                    break;
                }
            }
            if (ok && has_prefix) {
                seeded[b] = true;
                seed_val[b] = std::move(prefix);
                any_seeded = true;
            }
        }
        while (any_seeded) {
            std::vector<std::vector<PendingRef>> trial_in = pending_in_;
            std::vector<std::vector<PendingRef>> trial_out = pending_out_;
            for (std::size_t b = 0; b < count; ++b) {
                if (seeded[b]) {
                    trial_in[b] = seed_val[b];
                    trial_out[b] = simulate_pending(b, trial_in[b]);
                    if (trial_out[b].size() > 256) trial_out[b].clear();
                }
            }
            bool trial_changed = true;
            std::size_t trial_iter = 0;
            while (trial_changed && trial_iter++ < 64) {
                trial_changed = false;
                for (std::size_t b = 0; b < count; ++b) {
                    if (b == entry_block_ || !blocks_[b].reachable) continue;
                    std::vector<PendingRef> in;
                    if (seeded[b]) {
                        in = seed_val[b];
                    } else {
                        bool any = false;
                        bool same = true;
                        std::vector<PendingRef> first;
                        for (const std::size_t p : block_preds_[b]) {
                            if (!blocks_[p].reachable ||
                                is_noreturn_block_end(p)) {
                                continue;
                            }
                            if (!any) {
                                first = trial_out[p];
                                any = true;
                            } else if (!pending_ref_stack_same_identity(
                                           trial_out[p], first)) {
                                same = false;
                            }
                        }
                        if (any && same) in = first;
                    }
                    if (in.size() > 256) in.clear();
                    if (!pending_ref_stack_same_identity(in, trial_in[b])) {
                        trial_in[b] = in;
                        trial_changed = true;
                    }
                    std::vector<PendingRef> out =
                        simulate_pending(b, trial_in[b]);
                    if (out.size() > 256) out.clear();
                    if (!pending_ref_stack_same_identity(out, trial_out[b])) {
                        trial_out[b] = out;
                        trial_changed = true;
                    }
                }
            }
            if (trial_changed) {
                break;
            }
            bool all_valid = true;
            for (std::size_t b = 0; b < count; ++b) {
                if (!seeded[b]) continue;
                bool preds_agree = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (!pending_ref_stack_same_identity(trial_out[p],
                                                         seed_val[b])) {
                        preds_agree = false;
                        break;
                    }
                }
                if (!preds_agree) {
                    seeded[b] = false;
                    all_valid = false;
                }
            }
            if (all_valid) {
                pending_in_ = std::move(trial_in);
                pending_out_ = std::move(trial_out);
                break;
            }
            any_seeded = false;
            for (std::size_t b = 0; b < count; ++b) {
                if (seeded[b]) {
                    any_seeded = true;
                    break;
                }
            }
        }
        // L1: Single-block stack-neutral, call-free self-loop propagation.
        // A self-loop block with exactly one non-self reachable predecessor
        // and one self-edge predecessor that performs no push/pop/call/esp
        // write preserves its entry pending stack verbatim (including plain
        // argument pushes and EspSlot address slots). All pending entries are
        // verified to be snapshot/frame-base/function-scoped before seeding.
        for (;;) {
            std::vector<bool> l1_seeded(count, false);
            std::vector<std::vector<PendingRef>> l1_seed_val(count);
            bool any_l1_seeded = false;
            for (std::size_t b = 0; b < count; ++b) {
                if (b == entry_block_ || !blocks_[b].reachable ||
                    !pending_in_[b].empty()) {
                    continue;
                }
                std::size_t self_preds = 0;
                std::size_t other_preds = 0;
                std::size_t entry_pred = kNpos;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    if (p == b) {
                        ++self_preds;
                    } else {
                        ++other_preds;
                        entry_pred = p;
                    }
                }
                if (self_preds != 1 || other_preds != 1 ||
                    entry_pred == kNpos) {
                    continue;
                }
                const std::vector<PendingRef>& seed = pending_out_[entry_pred];
                if (seed.empty() || seed.size() > 256) continue;
                bool neutral = true;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    const DecodedInsn& insn = insns_[i];
                    if (states_[i].manual_pre || states_[i].clears_pending ||
                        states_[i].reserve_slots > 0 ||
                        esp_slot_by_sub_.count(i) != 0) {
                        neutral = false;
                        break;
                    }
                    if (insn.op == Op::Push || insn.op == Op::Pop ||
                        insn.op == Op::Call || insn.op == Op::Leave ||
                        is_unmodeled_stack_effect(insn)) {
                        neutral = false;
                        break;
                    }
                    if ((insn.gpr_write_mask & gpr_bit(4)) != 0) {
                        neutral = false;
                        break;
                    }
                    for (u8 k = 0; k < insn.operand_count; ++k) {
                        u8 width = 0;
                        if (esp_relative_pending_write_shape(
                                insn, insn.operands[k], &width)) {
                            neutral = false;
                            break;
                        }
                    }
                    if (!neutral) break;
                }
                if (!neutral) continue;
                bool refs_safe = true;
                for (const PendingRef& ref : seed) {
                    if (ref.kind == PendingRef::Kind::Push) {
                        if (ref.push_index >= insns_.size() ||
                            ref.push_index >= states_.size() ||
                            insns_[ref.push_index].op != Op::Push ||
                            states_[ref.push_index].structural ||
                            states_[ref.push_index].manual_pre) {
                            refs_safe = false;
                            break;
                        }
                    } else if (ref.kind == PendingRef::Kind::EspSlot ||
                               ref.kind == PendingRef::Kind::Reuse ||
                               ref.kind == PendingRef::Kind::Phi) {
                        // Pure frame-base address or function-scoped snapshot.
                    } else {
                        // Kind::Reserve is block-scoped and cannot cross blocks.
                        refs_safe = false;
                        break;
                    }
                }
                if (!refs_safe) continue;
                if (!pending_ref_stack_same_identity(simulate_pending(b, seed),
                                                     seed)) {
                    continue;
                }
                l1_seeded[b] = true;
                l1_seed_val[b] = seed;
                any_l1_seeded = true;
            }
            if (!any_l1_seeded) break;
            bool committed = false;
            while (any_l1_seeded) {
                std::vector<std::vector<PendingRef>> trial_in = pending_in_;
                std::vector<std::vector<PendingRef>> trial_out = pending_out_;
                for (std::size_t b = 0; b < count; ++b) {
                    if (l1_seeded[b]) {
                        trial_in[b] = l1_seed_val[b];
                        trial_out[b] = simulate_pending(b, trial_in[b]);
                        if (trial_out[b].size() > 256) trial_out[b].clear();
                    }
                }
                bool trial_changed = true;
                std::size_t trial_iter = 0;
                while (trial_changed && trial_iter++ < 64) {
                    trial_changed = false;
                    for (std::size_t b = 0; b < count; ++b) {
                        if (b == entry_block_ || !blocks_[b].reachable) {
                            continue;
                        }
                        std::vector<PendingRef> in;
                        if (l1_seeded[b]) {
                            in = l1_seed_val[b];
                        } else {
                            bool any = false;
                            bool same = true;
                            std::vector<PendingRef> first;
                            for (const std::size_t p : block_preds_[b]) {
                                if (!blocks_[p].reachable ||
                                    is_noreturn_block_end(p)) {
                                    continue;
                                }
                                if (!any) {
                                    first = trial_out[p];
                                    any = true;
                                } else if (!pending_ref_stack_same_identity(
                                               trial_out[p], first)) {
                                    same = false;
                                }
                            }
                            if (any && same) in = first;
                        }
                        if (in.size() > 256) in.clear();
                        if (!pending_ref_stack_same_identity(in,
                                                             trial_in[b])) {
                            trial_in[b] = in;
                            trial_changed = true;
                        }
                        std::vector<PendingRef> out =
                            simulate_pending(b, trial_in[b]);
                        if (out.size() > 256) out.clear();
                        if (!pending_ref_stack_same_identity(out,
                                                             trial_out[b])) {
                            trial_out[b] = out;
                            trial_changed = true;
                        }
                    }
                }
                if (trial_changed) {
                    break;
                }
                bool all_valid = true;
                for (std::size_t b = 0; b < count; ++b) {
                    if (!l1_seeded[b]) continue;
                    bool preds_agree = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                            continue;
                        }
                        if (!pending_ref_stack_same_identity(trial_out[p],
                                                             l1_seed_val[b])) {
                            preds_agree = false;
                            break;
                        }
                    }
                    if (!preds_agree) {
                        l1_seeded[b] = false;
                        all_valid = false;
                    }
                }
                if (all_valid) {
                    pending_in_ = std::move(trial_in);
                    pending_out_ = std::move(trial_out);
                    committed = true;
                    break;
                }
                any_l1_seeded = false;
                for (std::size_t b = 0; b < count; ++b) {
                    if (l1_seeded[b]) {
                        any_l1_seeded = true;
                        break;
                    }
                }
            }
            if (!committed) break;
        }
    }
    pending_join_conflict_.assign(count, false);
    if (changed) {
        // No fixed point (a loop that pushes without consuming): fail closed
        // for pending propagation; leftover pushes become manual spots.
        for (std::size_t b = 0; b < count; ++b) {
            pending_in_[b].clear();
            pending_out_[b].clear();
            pending_join_conflict_[b] = true;
        }
    } else {
        // S2c: a block whose reachable predecessors disagree on pending_out
        // has an incomplete pending stack. Record it so indirect calls in the
        // block are not inferred from a truncated stack.
        for (std::size_t b = 0; b < count; ++b) {
            if (b == entry_block_) continue;
            bool any = false;
            bool same = true;
            std::vector<PendingRef> first;
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (!any) {
                    first = pending_out_[p];
                    any = true;
                } else if (!pending_ref_stack_same_identity(
                               pending_out_[p], first)) {
                    same = false;
                }
            }
            if (any && !same) pending_join_conflict_[b] = true;
        }
    }

    compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
    if (entry_block_ == kNpos) return;
    if (changed) return;  // baseline did not converge: no merge at all

    // --- acyclic equal-arity join slot merge pass -------------------------
    // Cyclic SCC blocks (size > 1 or a self-loop, over the reachable CFG) are
    // frozen to their baseline pending values and can never be merge joins.
    std::vector<bool> cyclic(count, false);
    {
        std::vector<int> index(count, -1);
        std::vector<int> low(count, 0);
        std::vector<bool> on_stack(count, false);
        std::vector<std::size_t> stack;
        int next_index = 0;
        std::function<void(std::size_t)> strong = [&](std::size_t v) {
            index[v] = low[v] = next_index++;
            stack.push_back(v);
            on_stack[v] = true;
            if (!is_noreturn_block_end(v)) {
                for (const std::size_t s : blocks_[v].succ) {
                    if (s >= count || !blocks_[s].reachable) continue;
                    if (index[s] == -1) {
                        strong(s);
                        low[v] = std::min(low[v], low[s]);
                    } else if (on_stack[s]) {
                        low[v] = std::min(low[v], index[s]);
                    }
                }
            }
            if (low[v] != index[v]) return;
            std::vector<std::size_t> members;
            for (;;) {
                const std::size_t w = stack.back();
                stack.pop_back();
                on_stack[w] = false;
                members.push_back(w);
                if (w == v) break;
            }
            bool loop = members.size() > 1;
            if (!loop && !is_noreturn_block_end(v)) {
                for (const std::size_t s : blocks_[v].succ) {
                    if (s == v) loop = true;
                }
            }
            if (loop) {
                for (const std::size_t w : members) cyclic[w] = true;
            }
        };
        for (std::size_t b = 0; b < count; ++b) {
            if (!blocks_[b].reachable || index[b] != -1) continue;
            strong(b);
        }
    }
    pending_cyclic_ = cyclic;

    const std::vector<std::vector<PendingRef>> baseline_in = pending_in_;
    const std::vector<std::vector<PendingRef>> baseline_out = pending_out_;
    const std::vector<bool> baseline_conflict = pending_join_conflict_;

    bool merge_ok = true;
    bool merge_converged = false;
    std::vector<bool> current_lost = pending_lost_;
    for (std::size_t round = 0; round <= count; ++round) {
        compute_pending_lost_taint(pending_join_conflict_, current_lost);
        bool round_changed = false;
        for (std::size_t b = 0; b < count; ++b) {
            const bool was_merge = pending_merge_join_[b];
            const std::size_t was_arity = pending_merge_arity_[b];
            std::vector<PendingRef> in;
            std::size_t arity = 0;
            bool merge = false;
            bool conflict = false;
            if (b != entry_block_) {
                bool any = false;
                bool same = true;
                std::vector<PendingRef> first;
                std::vector<std::size_t> preds;
                for (const std::size_t p : block_preds_[b]) {
                    if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                        continue;
                    }
                    preds.push_back(p);
                    if (!any) {
                        first = pending_out_[p];
                        any = true;
                    } else if (!pending_ref_stack_same_identity(
                                   pending_out_[p], first)) {
                        same = false;
                    }
                }
                if (any && same) {
                    in = first;
                } else if (any && pending_merge_eligible(b, preds,
                                                         current_lost)) {
                    const std::size_t k = pending_out_[preds.front()].size();
                    in.resize(k);
                    for (std::size_t i = 0; i < k; ++i) {
                        PendingRef ref;
                        ref.kind = PendingRef::Kind::Phi;
                        ref.block = b;
                        ref.slot = i;
                        ref.width_bits = 32;
                        std::vector<std::size_t> origins;
                        for (const std::size_t p : preds) {
                            const PendingRef& source = pending_out_[p][i];
                            if (source.kind == PendingRef::Kind::EspSlot ||
                                (source.kind == PendingRef::Kind::Phi &&
                                 source.is_addr_slot)) {
                                ref.is_addr_slot = true;
                            }
                            if (pending_is_save_like(source)) {
                                ref.save_like = true;
                            }
                            origins.insert(origins.end(),
                                           source.origins.begin(),
                                           source.origins.end());
                        }
                        std::sort(origins.begin(), origins.end());
                        origins.erase(std::unique(origins.begin(), origins.end()),
                                      origins.end());
                        ref.origins = std::move(origins);
                        in[i] = std::move(ref);
                    }
                    merge = true;
                    arity = k;
                } else if (any) {
                    conflict = true;
                }
            }
            if (in.size() > 256) {
                in.clear();
                merge = false;
                arity = 0;
            }
            if (!pending_ref_stack_same_with_origins(in, pending_in_[b])) {
                round_changed = true;
            }
            pending_in_[b] = in;  // keep Phi origins fresh even when equal
            std::vector<PendingRef> out = simulate_pending(b, pending_in_[b]);
            if (out.size() > 256) out.clear();
            if (!pending_ref_stack_same_with_origins(out, pending_out_[b])) {
                round_changed = true;
            }
            pending_out_[b] = out;
            if (merge != was_merge || arity != was_arity) round_changed = true;
            pending_merge_join_[b] = merge;
            pending_merge_arity_[b] = arity;
            if (conflict != pending_join_conflict_[b]) {
                pending_join_conflict_[b] = conflict;
                round_changed = true;
            }
        }
        if (!round_changed) {
            merge_converged = true;
            break;
        }
    }
    if (!merge_converged) merge_ok = false;

    if (merge_ok) {
        compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
        for (std::size_t b = 0; b < count; ++b) {
            if (!pending_merge_join_[b]) continue;
            if (pending_lost_[b]) merge_ok = false;
            for (const std::size_t p : block_preds_[b]) {
                if (!blocks_[p].reachable || is_noreturn_block_end(p)) {
                    continue;
                }
                if (simulate_pending_lost(p, pending_lost_[p])) {
                    merge_ok = false;
                }
            }
        }
    }
    if (!merge_ok) {
        // Fail closed: restore the exact baseline and drop every Phi.
        pending_in_ = baseline_in;
        pending_out_ = baseline_out;
        pending_join_conflict_ = baseline_conflict;
        pending_merge_join_.assign(count, false);
        pending_merge_arity_.assign(count, 0);
        compute_pending_lost_taint(pending_join_conflict_, pending_lost_);
    }
}

void Lowerer::emit_manual_marker(std::string& code, guest_ea ea,
                                 const std::string& mnemonic,
                                 Reason reason) const {
    code += kIndent +
            "// " + comment_safe("MANUAL @" + hex_ea(ea) + " " + mnemonic +
                                 ": " + reason_name(reason)) +
            "\n";
}

void Lowerer::emit_manual_trap(std::string& code, guest_ea spot_ea,
                               const std::string& mnemonic,
                               Reason reason) const {
    // The trap text is C++ too: apply the same forbidden-identifier filter as
    // comments so no banned token leaks into the generated source.
    code += kIndent + "rt::manual_trap(" + hex_u32(in_.entry_ea) + ", " +
            hex_u32(spot_ea) + ", " +
            cpp_string_literal(comment_safe(mnemonic)) + ", " +
            cpp_string_literal(comment_safe(reason_name(reason))) + ");\n";
}

void Lowerer::emit_push_snapshot(std::size_t index, const std::string& value,
                                 std::string& code) {
    if (index >= push_needed_.size() || !push_needed_[index]) return;
    if (index >= insn_push_temp_.size() || insn_push_temp_[index] == kNpos) {
        return;
    }
    const std::string name = "p" + std::to_string(insn_push_temp_[index]);
    if (push_cross_[index]) {
        code += kIndent + name + " = " + value + ";\n";
    } else {
        code += kIndent + "std::uint32_t " + name + " = " + value + ";\n";
    }
}

bool Lowerer::direct_caller_cleanup_call(
    std::size_t index, const std::vector<PendingRef>& pending) const {
    if (index >= insns_.size() || index >= states_.size()) return false;
    if (states_[index].manual_pre) return false;
    const DecodedInsn& insn = insns_[index];
    if (insn.op != Op::Call || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value()) {
        return false;
    }
    const CallGate gate =
        evaluate_call_gate(index, *insn.branch_target, pending.size(),
                           pending_ref_all_32(pending),
                           non_save_pending_count(pending));
    if (gate.kind != CallGate::Kind::LiveTyped ||
        gate.target.abi == nullptr) {
        return false;
    }
    const abi::BodyAbiResolution& abi = *gate.target.abi;
    if (abi.cleanup != abi::CleanupOwner::Caller) return false;
    // These cases downgrade the call to a manual call during emission.
    if (resolution_st0_inputs(abi) != 0) return false;
    // A variadic minimum-fixed-arity call can land here with pending < slots:
    // the fixed prefix it does own keeps its caller-cleanup pop slots.
    if (pending.size() > gate.slots) return false;
    for (const PendingRef& ref : pending) {
        if (ref.kind == PendingRef::Kind::Push) {
            const std::size_t p = ref.push_index;
            if (p >= insns_.size() || insns_[p].op != Op::Push) return false;
            if (states_[p].structural || states_[p].manual_pre) return false;
            if (push_width_at(p) != 32) return false;
        } else if (ref.kind == PendingRef::Kind::Phi) {
            if (ref.is_addr_slot || ref.width_bits != 32) return false;
            if (ref.block >= blocks_.size() || ref.slot == kNpos) {
                return false;
            }
            if (ref.block >= pending_merge_join_.size() ||
                !pending_merge_join_[ref.block] ||
                ref.block >= pending_merge_arity_.size() ||
                ref.slot >= pending_merge_arity_[ref.block]) {
                return false;
            }
            if (ref.block >= pending_in_.size() ||
                ref.slot >= pending_in_[ref.block].size() ||
                pending_in_[ref.block][ref.slot].kind !=
                    PendingRef::Kind::Phi) {
                return false;
            }
        } else if (ref.kind == PendingRef::Kind::EspSlot ||
                   ref.kind == PendingRef::Kind::Reserve) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool Lowerer::indirect_caller_cleanup_call(std::size_t index,
                                           const IndirectPlan& plan) const {
    if (index >= insns_.size() || index >= states_.size()) return false;
    if (states_[index].manual_pre) return false;
    if (!plan.live || plan.has_override) return false;
    if (plan.target_resolution != TargetResolution::GroupFunction ||
        !plan.target_abi_usable ||
        plan.abi_source != TargetAbiSource::GroupAbi) {
        return false;
    }
    if (in_.index == nullptr) return false;
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), plan.resolved_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != plan.resolved_ea || it->label_only ||
        it->abi == nullptr) {
        return false;
    }
    const abi::BodyAbiResolution& abi = *it->abi;
    if (!call_gate_reliable(abi)) return false;
    if (abi.cleanup != abi::CleanupOwner::Caller) return false;
    if (abi.ret_imm_bytes != 0) return false;
    if (resolution_st0_inputs(abi) != 0) return false;
    if (effective_return_kind(abi.return_kind) == abi::ReturnKind::Double) {
        return false;
    }
    return true;
}

void Lowerer::compute_push_usage() {
    const std::size_t count = insns_.size();
    push_needed_.assign(count, false);
    push_cross_.assign(count, false);
    insn_push_temp_.assign(count, kNpos);
    caller_cleanup_push_.assign(count, kNpos);
    caller_cleanup_phi_.assign(count, {});
    caller_cleanup_discard_.assign(count, false);
    esp_cleanup_ok_.assign(count, false);
    esp_pending_take_.assign(count, 0);
    retired_reuse_lanes_.assign(count, 0);
    push_counter_ = 0;
    if (pending_in_.size() != blocks_.size()) return;

    const auto mark_needed = [&](const PendingRef& ref) {
        for (const std::size_t o : ref.origins) {
            if (o < push_needed_.size()) push_needed_[o] = true;
        }
    };
    // Every origin of a merged Phi slot must be materialized so the
    // predecessor edge assignment can write `pj = pN`.
    for (const auto& list : pending_in_) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Phi) mark_needed(ref);
        }
    }
    for (const auto& list : pending_out_) {
        for (const PendingRef& ref : list) {
            if (ref.kind == PendingRef::Kind::Phi) mark_needed(ref);
        }
    }

    // ---- caller-cleanup slots across blocks -------------------------------
    // A live direct caller-cleanup call leaves its consumed argument slots on
    // the guest stack until a later plain `add esp` / `pop r32`.  Those slots
    // cross basic-block boundaries, so run a small forward dataflow over the
    // CFG.  `cleanup_in[b]` is the join of every reachable predecessor's
    // cleanup_out: the slot count must agree; the source push may differ and
    // becomes an ambiguous slot (usable only as a proven-dead discard).  Any
    // count mismatch yields the empty stack (fail closed).
    std::vector<std::vector<CleanupSlot>> cleanup_in(count);
    std::vector<std::vector<CleanupSlot>> cleanup_out(count);
    // The consumed top `plan.stack_args` pushes of a target-resolved
    // caller-cleanup indirect call become cleanup slots, mirroring the
    // direct caller-cleanup path. Only concrete 32-bit Push refs can be
    // materialized as cleanup slots; anything else fails closed.
    const auto indirect_cleanup_slots =
        [&](std::size_t index, const IndirectPlan& plan,
            const std::vector<PendingRef>& pending) {
            if (!indirect_caller_cleanup_call(index, plan)) return false;
            // Only an exact pending stack match can turn the argument pushes
            // into caller-cleanup slots. Surplus pending pushes below them
            // are downgraded to manual by the planner; mixing pending and
            // cleanup would make a later pop read the wrong stack slot.
            if (pending.size() != plan.stack_args) return false;
            for (std::size_t k = 0; k < plan.stack_args; ++k) {
                const PendingRef& ref = pending[pending.size() - 1 - k];
                if (ref.kind != PendingRef::Kind::Push) return false;
                const std::size_t p = ref.push_index;
                if (p >= insns_.size() || insns_[p].op != Op::Push) {
                    return false;
                }
                if (states_[p].structural || states_[p].manual_pre) {
                    return false;
                }
                if (push_width_at(p) != 32) return false;
            }
            return true;
        };
    // Call-site-inferred live indirect plans (AutoInferred / CallSiteInfer)
    // do not prove a caller-cleanup ABI, but their consumed argument pushes
    // stay on the guest stack in the common cdecl shape.  Keep them as
    // tentative cleanup slots: they may only be consumed by a volatile
    // register pop (eax/ecx/edx), binding the original push snapshot when it
    // is concrete and falling back to a proven-dead discard otherwise.
    const auto indirect_tentative_cleanup =
        [&](std::size_t index, const IndirectPlan& plan) {
            if (index >= insns_.size() || index >= states_.size()) {
                return false;
            }
            if (states_[index].manual_pre) return false;
            if (!plan.live || plan.has_override) return false;
            if (plan.status != IndirectStatus::AutoInferred) return false;
            if (plan.abi_source != TargetAbiSource::CallSiteInfer) {
                return false;
            }
            return true;
        };
    const auto append_tentative_cleanup =
        [&](const std::vector<PendingRef>& pending, std::size_t take,
            std::vector<CleanupSlot>& cleanup) {
            if (take == 0) return;
            const std::size_t first = pending.size() - take;
            for (std::size_t k = first; k < pending.size(); ++k) {
                const PendingRef& ref = pending[k];
                CleanupSlot slot;
                slot.tentative = true;
                if (ref.kind == PendingRef::Kind::Push &&
                    ref.push_index < insns_.size() &&
                    insns_[ref.push_index].op == Op::Push &&
                    !states_[ref.push_index].structural &&
                    !states_[ref.push_index].manual_pre &&
                    push_width_at(ref.push_index) == 32) {
                    slot.push_index = ref.push_index;
                } else {
                    slot.push_index = kNpos;
                    slot.ambiguous = true;
                }
                cleanup.push_back(slot);
            }
        };
    // A plain r32 pop consumes the top cleanup slot only for a volatile
    // register (eax/ecx/edx).  Callee-saved restore pops (ebx/esi/edi/ebp)
    // must never be paired with a cleanup slot.
    const auto consume_cleanup_pop =
        [&](std::size_t index, const DecodedInsn& insn,
            std::vector<CleanupSlot>& cleanup, bool record) {
            if (cleanup.empty()) return;
            u8 reg = 0xFF;
            if (!is_plain_r32_pop(insn, &reg) || reg > 2) return;
            const CleanupSlot slot = cleanup.back();
            const bool concrete = !slot.incoming && !slot.ambiguous &&
                                  slot.push_index != kNpos;
            if (concrete) {
                cleanup.pop_back();
                if (record) {
                    caller_cleanup_push_[index] = slot.push_index;
                    push_needed_[slot.push_index] = true;
                }
                return;
            }
            const bool concrete_phi = !slot.incoming && !slot.ambiguous &&
                                      !slot.tentative &&
                                      slot.phi_block != kNpos &&
                                      slot.phi_slot != kNpos;
            if (concrete_phi) {
                cleanup.pop_back();
                if (record) {
                    caller_cleanup_phi_[index] = {slot.phi_block,
                                                  slot.phi_slot};
                }
                return;
            }
            if (register_dead_after(index, reg)) {
                cleanup.pop_back();
                if (record) caller_cleanup_discard_[index] = true;
            }
        };
    // `add esp, imm` first removes pending slots, then older cleanup slots.
    // Returns false when the adjustment cannot be covered by tracked slots;
    // the caller must then clear both stacks (fail closed).
    const auto consume_add_esp =
        [&](const DecodedInsn& insn, std::vector<PendingRef>& pending,
            std::vector<CleanupSlot>& cleanup,
            std::size_t* tentative_top_words, std::size_t* pending_take) {
            std::size_t words = 0;
            if (!plain_add_esp_cleanup_delta(insn, &words)) return false;
            if (tentative_top_words != nullptr && *tentative_top_words > 0) {
                const std::size_t cleanup_first = std::min(
                    {words, *tentative_top_words, cleanup.size()});
                cleanup.resize(cleanup.size() - cleanup_first);
                *tentative_top_words -= cleanup_first;
                words -= cleanup_first;
                if (words == 0) {
                    if (pending_take != nullptr) *pending_take = 0;
                    return true;
                }
            }
            const std::size_t total_pending = pending.size();
            std::size_t take = words;
            if (take < total_pending) {
                if (!try_pop_pending_words(pending, take)) return false;
                if (pending_take != nullptr) *pending_take = take;
                return true;
            }
            take = total_pending;
            if (take > 0 &&
                !try_pop_pending_words(pending, take)) {
                return false;
            }
            const std::size_t remaining = words - take;
            if (remaining > cleanup.size()) return false;
            cleanup.resize(cleanup.size() - remaining);
            if (pending_take != nullptr) *pending_take = take;
            return true;
        };
    // A same-block write of the top residual caller-cleanup slot (the slot at
    // the current ESP) reactivates it as an active pending argument. The
    // retired stack is contiguous from the current ESP, so only a write whose
    // dword offset equals the active pending depth can be materialized; deeper
    // holes are left retired and keep failing closed. Unwritten residual slots
    // never become pending/surplus arguments.
    const auto reactivate_retired_slots =
        [&](std::size_t index, std::vector<PendingRef>& pending,
            std::vector<CleanupSlot>& cleanup, bool record) {
            if (index >= states_.size() || states_[index].manual_pre) return;
            const DecodedInsn& insn = insns_[index];
            for (u8 k = 0; k < insn.operand_count; ++k) {
                const Operand& operand = insn.operands[k];
                u8 width = 0;
                if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                    continue;
                }
                const MemOperand& mem = operand.mem;
                const std::size_t off =
                    static_cast<std::size_t>(mem.disp / 4);
                if (off != pending.size()) continue;
                const std::size_t lanes = width == 64 ? 2u : 1u;
                if (cleanup.size() < lanes) continue;
                bool ok = true;
                for (std::size_t q = 0; q < lanes; ++q) {
                    const CleanupSlot& slot =
                        cleanup[cleanup.size() - 1 - q];
                    if (slot.ambiguous || slot.tentative || !slot.direct ||
                        (slot.push_index == kNpos && !slot.esp_slot)) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                cleanup.resize(cleanup.size() - lanes);
                if (lanes == 2) {
                    pending.insert(pending.begin(),
                                   pending_ref_from_reuse(index, 1));
                    pending.insert(pending.begin() + 1,
                                   pending_ref_from_reuse(index, 0));
                } else {
                    pending.insert(pending.begin(),
                                   pending_ref_from_reuse(index, 0));
                }
                if (record && index < retired_reuse_lanes_.size()) {
                    retired_reuse_lanes_[index] =
                        static_cast<u8>(lanes);
                }
            }
        };
    if (entry_block_ != kNpos) {
        const auto cleanup_equal = [](const std::vector<CleanupSlot>& a,
                                      const std::vector<CleanupSlot>& b) {
            return cleanup_stack_same(a, b);
        };
        const auto cleanup_join = [&](std::size_t b) {
            std::vector<CleanupSlot> in;
            if (b == entry_block_) return in;
            bool any = false;
            std::size_t size = 0;
            for (const std::size_t p : block_preds_[b]) {
                if (p >= count || !blocks_[p].reachable) continue;
                if (!any) {
                    size = cleanup_out[p].size();
                    any = true;
                } else if (cleanup_out[p].size() != size) {
                    return in;  // unbalanced predecessors: fail closed
                }
            }
            if (!any || size > 256) return in;
            in.resize(size);
            for (std::size_t k = 0; k < size; ++k) {
                bool ambiguous = false;
                bool tentative = false;
                bool direct = true;
                std::size_t source = kNpos;
                bool first = true;
                for (const std::size_t p : block_preds_[b]) {
                    if (p >= count || !blocks_[p].reachable) continue;
                    const CleanupSlot& slot = cleanup_out[p][k];
                    if (slot.ambiguous || slot.push_index == kNpos) {
                        ambiguous = true;
                    }
                    if (slot.tentative) tentative = true;
                    if (!slot.direct) direct = false;
                    if (first) {
                        source = slot.push_index;
                        first = false;
                    } else if (slot.push_index != source) {
                        ambiguous = true;
                    }
                }
                CleanupSlot slot;
                slot.push_index = ambiguous ? kNpos : source;
                slot.ambiguous = ambiguous;
                slot.incoming = true;
                slot.tentative = tentative;
                slot.direct = !ambiguous && direct;
                in[k] = slot;
            }
            return in;
        };
        esp_alloc_in_.assign(count, {});
        esp_alloc_out_.assign(count, {});
        // Simulate one block's pending/cleanup evolution. This mirrors the
        // emission-time pass below but records no side effects.
        const auto simulate_cleanup =
            [&](std::size_t b,
                const std::vector<CleanupSlot>& in) {
                std::vector<CleanupSlot> cleanup = in;
                std::vector<PendingRef> pending = pending_in_[b];
                std::vector<ActiveEspAlloc> esp_in;
                if (b != entry_block_) {
                    bool any = false;
                    bool same = true;
                    for (const std::size_t p : block_preds_[b]) {
                        if (!blocks_[p].reachable) continue;
                        if (!any) {
                            esp_in = esp_alloc_out_[p];
                            any = true;
                        } else if (esp_alloc_out_[p] != esp_in) {
                            same = false;
                            break;
                        }
                    }
                    if (!any || !same) esp_in.clear();
                }
                esp_alloc_in_[b] = esp_in;
                std::vector<ActiveEspAlloc> active_esp_allocs = esp_in;
                std::size_t tentative_top_words = 0;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    if (states_[i].structural) {
                        const auto sub_it = esp_slot_by_sub_.find(i);
                        if (sub_it != esp_slot_by_sub_.end()) {
                            append_esp_slot_refs(pending, sub_it->second);
                            tentative_top_words = 0;
                        } else if (states_[i].clears_pending) {
                            std::size_t take = 0;
                            if (!consume_add_esp(insns_[i], pending, cleanup,
                                                 &tentative_top_words,
                                                 &take)) {
                                pending.clear();
                                cleanup.clear();
                                tentative_top_words = 0;
                            }
                        }
                        if (states_[i].reserve_slots > 0) {
                            append_reserve_refs(pending, i);
                            tentative_top_words = 0;
                        }
                        continue;
                    }
                    reactivate_retired_slots(i, pending, cleanup, false);
                    const DecodedInsn& insn = insns_[i];
                    if (insn.op == Op::Push) {
                        pending.push_back(pending_ref_from_push(i));
                        tentative_top_words = 0;
                        if (!active_esp_allocs.empty()) {
                            ++active_esp_allocs.back().push_after;
                        }
                        continue;
                    }
                    if (insn.op == Op::Pop) {
                        if (!active_esp_allocs.empty()) {
                            if (active_esp_allocs.back().push_after > 0) {
                                --active_esp_allocs.back().push_after;
                            } else {
                                active_esp_allocs.clear();
                            }
                        }
                        if (states_[i].manual_pre) {
                            cleanup.clear();
                            tentative_top_words = 0;
                            continue;
                        }
                        if (!pending.empty()) {
                            if (!pending.back().is_addr_slot) {
                                pending.pop_back();
                            }
                            continue;
                        }
                        const std::size_t before = cleanup.size();
                        consume_cleanup_pop(i, insn, cleanup, false);
                        if (cleanup.size() < before &&
                            tentative_top_words > 0) {
                            --tentative_top_words;
                        }
                        continue;
                    }
                    if (states_[i].manual_pre) {
                        cleanup.clear();
                        tentative_top_words = 0;
                    }
                    if (insn.op == Op::Call) {
                        if (insn.branch != BranchKind::Direct) {
                            const IndirectPlan plan =
                                i < indirect_plans_.size()
                                    ? indirect_plans_[i]
                                    : IndirectPlan{};
                            if (!plan.live) {
                                cleanup.clear();
                                pending.clear();
                                tentative_top_words = 0;
                                continue;
                            }
                            const std::size_t take = std::min<std::size_t>(
                                plan.stack_args, pending.size());
                            if (indirect_cleanup_slots(i, plan, pending)) {
                                for (std::size_t k = pending.size() - take;
                                     k < pending.size(); ++k) {
                                    CleanupSlot slot;
                                    slot.push_index = pending[k].push_index;
                                    cleanup.push_back(slot);
                                }
                                tentative_top_words = 0;
                            } else if (indirect_tentative_cleanup(i, plan)) {
                                append_tentative_cleanup(pending, take,
                                                         cleanup);
                                tentative_top_words += take;
                            } else {
                                tentative_top_words = 0;
                            }
                            for (std::size_t k = 0; k < take; ++k) {
                                pending.pop_back();
                            }
                            continue;
                        }
                        tentative_top_words = 0;
                        CallGate gate;
                        if (!states_[i].manual_pre) {
                            const guest_ea target =
                                insn.branch_target ? *insn.branch_target : 0;
                            if (!active_esp_allocs.empty()) {
                                const TargetInfo tinfo = resolve_target(target);
                                std::size_t need_stack = 0;
                                bool has_need = false;
                                if (tinfo.kind == TargetKind::Typed &&
                                    tinfo.abi != nullptr) {
                                    need_stack = tinfo.abi->stack_offsets.size();
                                    has_need = true;
                                } else if (tinfo.kind == TargetKind::Import) {
                                    if (const EmitImportContract* c =
                                            find_import_contract(tinfo.slot_ea)) {
                                        need_stack = c->stack_slots;
                                        has_need = true;
                                    }
                                }
                                if (has_need && need_stack <= pending.size()) {
                                    if (need_stack <=
                                        active_esp_allocs.back().push_after) {
                                        active_esp_allocs.back().push_after -=
                                            need_stack;
                                    } else {
                                        active_esp_allocs.clear();
                                    }
                                } else if (has_need &&
                                           need_stack > pending.size()) {
                                    std::size_t total = pending.size();
                                    std::size_t cum_push = 0;
                                    std::size_t start = active_esp_allocs.size();
                                    std::vector<CallEspSlotFeed> feeds_rev;
                                    for (std::size_t j =
                                             active_esp_allocs.size();
                                         j-- > 0;) {
                                        cum_push +=
                                            active_esp_allocs[j].push_after;
                                        const std::size_t words =
                                            esp_slot_allocs_
                                                [active_esp_allocs[j].alloc_index]
                                                    .bytes /
                                            4;
                                        total += words;
                                        feeds_rev.push_back(
                                            {active_esp_allocs[j].alloc_index,
                                             cum_push});
                                        if (total >= need_stack) {
                                            start = j;
                                            break;
                                        }
                                    }
                                    if (total == need_stack) {
                                        std::vector<CallEspSlotFeed> feeds(
                                            feeds_rev.rbegin(),
                                            feeds_rev.rend());
                                        for (const CallEspSlotFeed& f : feeds) {
                                            const std::size_t words =
                                                esp_slot_allocs_[f.alloc_index]
                                                    .bytes /
                                                4;
                                            const std::size_t insert_pos =
                                                pending.size() -
                                                std::min(f.push_after_sub,
                                                         pending.size());
                                            PendingRef ref;
                                            ref.push_index =
                                                esp_slot_allocs_[f.alloc_index]
                                                    .sub_index;
                                            ref.width_bits = 32;
                                            std::vector<PendingRef> extra(
                                                words, ref);
                                            pending.insert(
                                                pending.begin() +
                                                    static_cast<std::ptrdiff_t>(
                                                        insert_pos),
                                                extra.begin(), extra.end());
                                        }
                                        call_esp_slot_feed_[i] =
                                            std::move(feeds);
                                        active_esp_allocs.resize(start);
                                    } else {
                                        active_esp_allocs.clear();
                                    }
                                } else {
                                    active_esp_allocs.clear();
                                }
                            }
                            gate = evaluate_call_gate(
                                i, target, pending.size(),
                                pending_ref_all_32(pending),
                                non_save_pending_count(pending));
                        } else {
                            active_esp_allocs.clear();
                        }
                        const DirectPendingEffect effect =
                            direct_pending_effect(i, gate, pending.size());
                        if (effect == DirectPendingEffect::PopSlots) {
                            if (!try_pop_pending_words(pending, gate.slots)) {
                                pending.clear();
                                cleanup.clear();
                            }
                        } else if (effect == DirectPendingEffect::KeepAll) {
                            // Surplus caller-cleanup / zero-slot callee: the
                            // pending stack is unchanged and older cleanup
                            // slots below it stay live.
                        } else {
                            if (direct_caller_cleanup_call(i, pending)) {
                                for (const PendingRef& ref : pending) {
                                    CleanupSlot slot;
                                    if (ref.kind == PendingRef::Kind::Phi) {
                                        slot.phi_block = ref.block;
                                        slot.phi_slot = ref.slot;
                                    } else if (ref.kind ==
                                               PendingRef::Kind::Push) {
                                        slot.push_index = ref.push_index;
                                    } else {
                                        slot.esp_slot = true;
                                    }
                                    slot.direct = true;
                                    cleanup.push_back(slot);
                                }
                            } else {
                                cleanup.clear();
                            }
                            pending.clear();
                        }
                        continue;
                    }
                    if (insn.op == Op::Jmp) {
                        if (insn.branch == BranchKind::Direct &&
                            insn.branch_target &&
                            block_for_start(*insn.branch_target) != kNpos) {
                            continue;  // internal goto: stack state carries
                        }
                        cleanup.clear();
                        pending.clear();
                        continue;
                    }
                    if (insn.op == Op::Jcc) continue;  // both edges carry it
                    if (insn.op == Op::Ret) {
                        cleanup.clear();
                        continue;
                    }
                }
                if (cleanup.size() > 256) cleanup.clear();
                esp_alloc_out_[b] = active_esp_allocs;
                return cleanup;
            };
        bool cleanup_changed = true;
        std::size_t cleanup_iterations = 0;
        const std::size_t cleanup_limit = count * 4u + 16u;
        while (cleanup_changed && cleanup_iterations++ < cleanup_limit) {
            cleanup_changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                std::vector<CleanupSlot> in = cleanup_join(b);
                if (!cleanup_equal(in, cleanup_in[b])) {
                    cleanup_in[b] = in;
                    cleanup_changed = true;
                }
                std::vector<CleanupSlot> out =
                    simulate_cleanup(b, cleanup_in[b]);
                if (!cleanup_equal(out, cleanup_out[b])) {
                    cleanup_out[b] = out;
                    cleanup_changed = true;
                }
            }
        }
        if (cleanup_changed) {
            // No fixed point: fail closed, no cross-block cleanup survives.
            cleanup_in.assign(count, {});
            cleanup_out.assign(count, {});
        }
    }

    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        // Caller-cleanup slots, bottom (first push) to top (first pop).
        // Incoming slots were joined from all reachable predecessors; local
        // ones are created below by a live direct caller-cleanup call.
        std::vector<CleanupSlot> cleanup;
        std::size_t tentative_top_words = 0;
        if (b < cleanup_in.size()) {
            cleanup = cleanup_in[b];
            for (CleanupSlot& slot : cleanup) slot.incoming = true;
        }
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            if (states_[i].structural) {
                if (states_[i].clears_pending) {
                    std::size_t take = 0;
                    if (consume_add_esp(insns_[i], pending, cleanup,
                                        &tentative_top_words, &take)) {
                        esp_cleanup_ok_[i] = true;
                        esp_pending_take_[i] = take;
                    } else {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                    tentative_top_words = 0;
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    append_esp_slot_refs(pending, esp_it->second);
                    tentative_top_words = 0;
                }
                continue;
            }
            reactivate_retired_slots(i, pending, cleanup, true);
            const DecodedInsn& insn = insns_[i];
            if (!states_[i].manual_pre) {
                std::vector<std::size_t> alias_indices;
                esp_alias_pending_ref_indices(insn, i, pending,
                                              &alias_indices);
                for (const std::size_t alias : alias_indices) {
                    if (alias < pending.size()) {
                        mark_needed(pending[alias]);
                    }
                }
            }
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                tentative_top_words = 0;
                continue;
            }
            if (insn.op == Op::Pop) {
                // P1.9: manual non-call pops keep pending.
                if (states_[i].manual_pre) {
                    cleanup.clear();
                    tentative_top_words = 0;
                    continue;
                }
                if (!pending.empty()) {
                    mark_needed(pending.back());
                    pending.pop_back();
                    continue;
                }
                // A live direct caller-cleanup call leaves its consumed
                // stack slots in the pending order; each following plain
                // `pop r32` takes one from the top.
                const std::size_t before = cleanup.size();
                consume_cleanup_pop(i, insn, cleanup, true);
                if (cleanup.size() < before && tentative_top_words > 0) {
                    --tentative_top_words;
                }
                continue;
            }
            if (states_[i].manual_pre) {
                cleanup.clear();
                tentative_top_words = 0;
            }
            if (insn.op == Op::Call) {
                if (insn.branch != BranchKind::Direct) {
                    const IndirectPlan plan =
                        i < indirect_plans_.size() ? indirect_plans_[i]
                                                   : IndirectPlan{};
                    if (plan.live) {
                        const std::size_t take =
                            std::min<std::size_t>(plan.stack_args, pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                        if (indirect_cleanup_slots(i, plan, pending)) {
                            for (std::size_t k = pending.size() - take;
                                 k < pending.size(); ++k) {
                                CleanupSlot slot;
                                slot.push_index = pending[k].push_index;
                                cleanup.push_back(slot);
                            }
                            tentative_top_words = 0;
                        } else if (indirect_tentative_cleanup(i, plan)) {
                            append_tentative_cleanup(pending, take, cleanup);
                            tentative_top_words += take;
                        } else {
                            tentative_top_words = 0;
                        }
                        for (std::size_t k = 0; k < take; ++k) {
                            pending.pop_back();
                        }
                    } else {
                        cleanup.clear();
                        pending.clear();
                        tentative_top_words = 0;
                    }
                    continue;
                }
                tentative_top_words = 0;
                CallGate gate;
                if (!states_[i].manual_pre) {
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending),
                        non_save_pending_count(pending));
                    if (gate.kind == CallGate::Kind::LiveImport) {
                        for (const PendingRef& p : pending) {
                            mark_needed(p);
                        }
                    } else if (gate.kind == CallGate::Kind::LiveTyped) {
                        const std::size_t take =
                            (gate.target.abi != nullptr &&
                             gate.target.abi->varargs_min_fixed_slots != 0)
                                ? pending.size()
                                : std::min<std::size_t>(gate.slots,
                                                        pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                    }
                }
                const DirectPendingEffect effect =
                    direct_pending_effect(i, gate, pending.size());
                if (effect == DirectPendingEffect::PopSlots) {
                    if (!try_pop_pending_words(pending, gate.slots)) {
                        pending.clear();
                        cleanup.clear();
                    }
                } else if (effect == DirectPendingEffect::KeepAll) {
                    // keep both stacks
                } else {
                    if (direct_caller_cleanup_call(i, pending)) {
                        for (const PendingRef& ref : pending) {
                            CleanupSlot slot;
                            if (ref.kind == PendingRef::Kind::Phi) {
                                slot.phi_block = ref.block;
                                slot.phi_slot = ref.slot;
                            } else {
                                slot.push_index = ref.push_index;
                            }
                            slot.direct = true;
                            cleanup.push_back(slot);
                        }
                    } else {
                        cleanup.clear();
                    }
                    pending.clear();
                }
                continue;
            }
            if (insn.op == Op::Jmp) {
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;  // internal goto; pending may propagate
                }
                cleanup.clear();
                if (insn.branch != BranchKind::Direct &&
                    i < tail_jump_plans_.size() &&
                    tail_jump_plans_[i].live) {
                    IndirectTailJumpPlan& plan = tail_jump_plans_[i];
                    if (plan.consumes_pending) {
                        bool ok = pending.size() == plan.stack_args;
                        if (ok) {
                            for (const PendingRef& p : pending) {
                                if (pending_width(p) != 32) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
                            for (const PendingRef& p : pending) {
                                mark_needed(p);
                            }
                        } else {
                            plan.live = false;
                            plan.consumes_pending = false;
                            plan.detail =
                                "pending stack args changed before emission";
                        }
                    } else if (!pending.empty()) {
                        plan.live = false;
                        plan.detail = "unexpected pending stack args";
                    }
                }
                if (insn.branch == BranchKind::Direct && insn.branch_target) {
                    const CallGate gate = evaluate_call_gate(
                        i, *insn.branch_target, pending.size(),
                        pending_ref_all_32(pending),
                        non_save_pending_count(pending));
                    if (gate.kind == CallGate::Kind::LiveImport) {
                        for (const PendingRef& p : pending) {
                            mark_needed(p);
                        }
                    } else if (gate.kind == CallGate::Kind::LiveTyped) {
                        const std::size_t take =
                            (gate.target.abi != nullptr &&
                             gate.target.abi->varargs_min_fixed_slots != 0)
                                ? pending.size()
                                : std::min<std::size_t>(gate.slots,
                                                        pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            mark_needed(pending[pending.size() - 1 - k]);
                        }
                    }
                }
                pending.clear();
                continue;
            }
            if (insn.op == Op::Jcc) {
                continue;  // stack state is the same on both successors
            }
            if (insn.op == Op::Ret) {
                cleanup.clear();
                continue;
            }
        }
    }

    std::vector<bool> in_pending_in(count, false);
    for (const auto& list : pending_in_) {
        for (const PendingRef& ref : list) {
            for (const std::size_t o : ref.origins) {
                if (o < in_pending_in.size()) in_pending_in[o] = true;
            }
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!push_needed_[i]) continue;
        push_cross_[i] = in_pending_in[i];
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (insns_[i].op != Op::Push || states_[i].structural) continue;
        if (!push_needed_[i]) continue;
        insn_push_temp_[i] = push_counter_++;
    }
}

// True when every path after `index` reaches a full 32-bit write of `reg`, a
// normal return that does not return it, or a noreturn trap before reading
// it. The walk follows the emitted CFG and models the same effects as the
// generated C++: structural instructions emit no value reads (a save pop
// writes zero), and a call is deliberately treated as fail-closed because a
// call's register arguments / clobbers depend on its gate.
bool Lowerer::register_dead_after(std::size_t index, u8 reg) const {
    if (reg >= 8 || index >= insns_.size() ||
        insn_block_.size() != insns_.size()) {
        return false;
    }
    const std::size_t block = insn_block_[index];
    if (block >= blocks_.size()) return false;
    const u8 bit = static_cast<u8>(1u << reg);
    std::vector<char> visited(insns_.size(), 0);
    std::vector<std::size_t> work;
    const auto enqueue_successors = [&](std::size_t b) -> bool {
        if (b >= blocks_.size()) return false;
        bool any = false;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size() || !blocks_[succ].reachable) continue;
            if (blocks_[succ].begin >= blocks_[succ].end) continue;
            work.push_back(blocks_[succ].begin);
            any = true;
        }
        return any;
    };
    const auto enqueue_after = [&](std::size_t i) -> bool {
        const std::size_t b = insn_block_[i];
        if (b >= blocks_.size()) return false;
        if (i + 1 < blocks_[b].end) {
            work.push_back(i + 1);
            return true;
        }
        return enqueue_successors(b);
    };
    if (index + 1 < blocks_[block].end) {
        work.push_back(index + 1);
    } else if (!enqueue_successors(block)) {
        return false;
    }
    while (!work.empty()) {
        const std::size_t i = work.back();
        work.pop_back();
        if (i >= insns_.size() || visited[i]) continue;
        visited[i] = 1;
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural_noop) {
            if (!enqueue_after(i)) return false;
            continue;
        }
        if (states_[i].structural) {
            if (states_[i].save_pop && states_[i].save_pop_reg == reg) {
                continue;  // emitted as a full zero write of the save reg
            }
            if (!enqueue_after(i)) return false;
            continue;
        }
        if (states_[i].manual_pre) return false;
        if (insn.op == Op::Jcc) {
            // A block-tail Jcc with no decoded fallthrough still reaches
            // emit_fallthrough(), which emits an implicit return of the
            // caller's return register(s) (eax, or edx:eax for U64). The CFG
            // has no successor for that path, so the visible target alone
            // cannot certify the value dead: fail closed.
            const std::size_t jcc_block = insn_block_[i];
            if (jcc_block < blocks_.size() &&
                i + 1 == blocks_[jcc_block].end &&
                fallthrough_block(jcc_block) == kNpos) {
                return false;
            }
        }
        if (insn.op == Op::Call) return false;  // fail closed on call args
        if (insn.flow == FlowClass::Trap || insn.op == Op::Int3) {
            continue;  // noreturn terminal: no continuation reads the value
        }
        if (insn.op == Op::Ret) {
            if ((insn.gpr_read_mask & bit) != 0) return false;
            const abi::ReturnKind kind =
                effective_return_kind(caller_return_kind());
            if ((kind == abi::ReturnKind::U32 ||
                 kind == abi::ReturnKind::Unknown) &&
                reg == 0) {
                return false;
            }
            if (kind == abi::ReturnKind::U64 && (reg == 0 || reg == 2)) {
                return false;
            }
            continue;
        }
        if ((insn.gpr_read_mask & bit) != 0) return false;
        bool full_write = false;
        for (u8 k = 0; k < insn.operand_count && !full_write; ++k) {
            const Operand& operand = insn.operands[k];
            if (operand.kind == OperandKind::Reg &&
                operand.reg.cls == RegClass::Gpr32 &&
                operand.reg.index == reg && operand.write &&
                operand.width_bits >= 32) {
                full_write = true;
            }
        }
        if (!full_write && (insn.gpr_write_mask & bit) != 0) {
            // Hidden full-width writes in the normalized op table.
            if ((insn.op == Op::Mul || insn.op == Op::Div ||
                 insn.op == Op::Idv || insn.op == Op::Imul) &&
                (reg == 0 || reg == 2)) {
                full_write = true;
            }
            if (insn.op == Op::Cdq && reg == 2) full_write = true;
            if (insn.op == Op::Cwde && reg == 0) full_write = true;
        }
        if (full_write) continue;
        if (!enqueue_after(i)) return false;
    }
    return true;
}

const IndirectOverride* Lowerer::find_indirect_override(
    guest_ea call_ea) const {
    const auto it = overrides_.find(call_ea);
    return it == overrides_.end() ? nullptr : it->second;
}

// S2c: explicit visible register writes only (hidden writes from cdq/mul/div/
// loop are excluded). Structural instructions are skipped: they are not
// lowered as ordinary guest register writes.
bool Lowerer::visible_reg_written_before(std::size_t index, u8 reg) const {
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = 0; j < index && j < insns_.size(); ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

bool Lowerer::visible_reg_written_in_block(std::size_t index, u8 reg) const {
    if (index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

bool Lowerer::register_defined_in_block(std::size_t index, u8 reg) const {
    if (index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
        if (insns_[j].op == Op::Call) {
            switch (effective_return_kind(call_return_kind(j))) {
                case abi::ReturnKind::U64:
                    if (reg == 0 || reg == 2) return true;
                    break;
                case abi::ReturnKind::Void:
                case abi::ReturnKind::Double:
                    break;
                case abi::ReturnKind::U32:
                case abi::ReturnKind::Unknown:
                default:
                    if (reg == 0) return true;
                    break;
            }
        }
    }
    return false;
}

bool Lowerer::push_is_save_like(std::size_t push_index) const {
    const DecodedInsn& insn = insns_[push_index];
    if (insn.op != Op::Push || insn.operand_count == 0) return false;
    const Operand& src = insn.operands[0];
    if (src.kind != OperandKind::Reg || src.reg.cls != RegClass::Gpr32) {
        return false;
    }
    const u8 reg = src.reg.index;
    if (reg != 3 && reg != 6 && reg != 7) return false;  // ebx/esi/edi
    return !visible_reg_written_before(push_index, reg);
}

bool Lowerer::indirect_target_ok(const DecodedInsn& insn, std::string* expr,
                                 std::string* target_kind, std::string* detail,
                                 bool* has_abs, guest_ea* abs_ea) const {
    *has_abs = false;
    *abs_ea = 0;
    expr->clear();
    *target_kind = "unknown";
    const auto fail = [&](const std::string& text) {
        *detail = text;
        return false;
    };
    if (insn.operand_count != 1) {
        return fail("indirect call operand count " +
                    std::to_string(insn.operand_count));
    }
    const Operand& op = insn.operands[0];
    if (insn.branch == BranchKind::IndirectReg) {
        *target_kind = "reg";
        if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
            op.width_bits != 32) {
            return fail("indirect register target form");
        }
        if (!is_value_gpr(op.reg.index)) {
            return fail("indirect target register is a frame register");
        }
        *expr = reg_name(op.reg.index);
        return true;
    }
    if (insn.branch == BranchKind::IndirectMem) {
        if (op.kind != OperandKind::Mem) {
            return fail("indirect memory target operand");
        }
        if (op.width_bits != 32) {
            *target_kind = "mem";
            return fail("indirect target width " + std::to_string(op.width_bits));
        }
        const MemOperand& mem = op.mem;
        const bool mem_fsgs = is_fsgs_segment(mem.segment);
        const bool insn_fsgs = is_fsgs_segment(insn.seg_override);
        const bool absolute = !mem.has_base && !mem.has_index &&
                              mem.address_width_bits == 32 && !mem_fsgs &&
                              !insn_fsgs;
        if (absolute) {
            *has_abs = true;
            *abs_ea = static_cast<guest_ea>(static_cast<u32>(
                mem.has_disp ? mem.disp : 0));
            *target_kind = "abs";
        } else if (mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                   mem.base.index == 5) {
            *target_kind = "ebp";
        } else if (mem.has_index && mem.index.cls == RegClass::Gpr32 &&
                   mem.index.index == 5) {
            *target_kind = "ebp";
        } else {
            *target_kind = "mem";
        }
        const MemPlan plan = plan_memory(insn, op, false);
        if (!plan.ok) {
            return fail("target memory read plan failed: " +
                        std::string(reason_name(plan.reason)) + " (" +
                        plan.detail + ")");
        }
        const ReadResult read = read_operand(op, insn, false);
        if (!read.ok) {
            return fail("target memory read failed: " +
                        std::string(reason_name(read.reason)) + " (" +
                        read.detail + ")");
        }
        *expr = read.expr;
        return true;
    }
    return fail("unsupported indirect branch kind");
}

TargetState Lowerer::apply_target_transfer(TargetState state,
                                           std::size_t index) const {
    if (!state.valid) return state;
    const DecodedInsn& insn = insns_[index];
    const InsnState& st = states_[index];
    // Self-mov / self-lea no-ops are hotpatch placeholders and do not write.
    if (st.structural_noop) return state;
    const auto kill = [&](u8 reg) {
        const int slot = target_reg_slot(reg);
        if (slot >= 0) state.regs[static_cast<std::size_t>(slot)] = target_unknown();
    };
    if (insn.op == Op::Call) {
        // Target resolution records the call target before this transfer; the
        // standard ABI then kills eax/ecx/edx and preserves ebx/esi/edi.
        kill(0);
        kill(1);
        kill(2);
        return state;
    }
    if (st.structural || st.manual_pre) {
        // Structural/manual instructions only conservatively kill their
        // actual register writes (including hidden writes).
        for (const u8 g : kValueGprs) {
            if ((insn.gpr_write_mask & gpr_bit(g)) != 0) kill(g);
        }
        return state;
    }
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
            dst.width_bits == 32 && is_value_gpr(dst.reg.index)) {
            TargetValue result = target_unknown();
            if (src.kind == OperandKind::Imm && src.width_bits == 32) {
                result = target_const(static_cast<u32>(src.imm));
            } else if (src.kind == OperandKind::Reg &&
                       src.reg.cls == RegClass::Gpr32 &&
                       src.width_bits == 32) {
                const int src_slot = target_reg_slot(src.reg.index);
                if (src_slot >= 0) {
                    result = state.regs[static_cast<std::size_t>(src_slot)];
                }
            } else if (src.kind == OperandKind::Mem &&
                       src.width_bits == 32) {
                const MemOperand& mem = src.mem;
                const bool absolute =
                    !mem.has_base && !mem.has_index &&
                    mem.address_width_bits == 32 &&
                    !is_fsgs_segment(mem.segment) &&
                    !is_fsgs_segment(insn.seg_override);
                if (absolute) {
                    result = target_abs_slot(static_cast<u32>(
                        mem.has_disp ? mem.disp : 0));
                }
            }
            const int dst_slot = target_reg_slot(dst.reg.index);
            state.regs[static_cast<std::size_t>(dst_slot)] = result;
            return state;
        }
    }
    if (insn.op == Op::Lea && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
            dst.width_bits == 32 && is_value_gpr(dst.reg.index) &&
            src.kind == OperandKind::Mem) {
            const MemOperand& mem = src.mem;
            const bool absolute =
                !mem.has_base && !mem.has_index &&
                mem.address_width_bits == 32 &&
                !is_fsgs_segment(mem.segment) &&
                !is_fsgs_segment(insn.seg_override);
            const int dst_slot = target_reg_slot(dst.reg.index);
            state.regs[static_cast<std::size_t>(dst_slot)] =
                absolute ? target_const(static_cast<u32>(
                               mem.has_disp ? mem.disp : 0))
                         : target_unknown();
            return state;
        }
    }
    for (const u8 g : kValueGprs) {
        if ((insn.gpr_write_mask & gpr_bit(g)) != 0) kill(g);
    }
    return state;
}

void Lowerer::target_analysis_written_slots() {
    target_written_abs_.clear();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        for (u8 op_index = 0; op_index < insn.operand_count; ++op_index) {
            const Operand& operand = insn.operands[op_index];
            if (operand.kind != OperandKind::Mem || !operand.write) continue;
            const MemOperand& mem = operand.mem;
            if (mem.has_base || mem.has_index) continue;
            if (mem.address_width_bits != 32) continue;
            if (is_fsgs_segment(mem.segment) ||
                is_fsgs_segment(insn.seg_override)) {
                continue;
            }
            const u32 ea = static_cast<u32>(mem.has_disp ? mem.disp : 0);
            u32 bytes = operand.width_bits == 0
                            ? 4u
                            : static_cast<u32>((operand.width_bits + 7) / 8);
            if (bytes == 0) bytes = 1;
            const u64 end = static_cast<u64>(ea) + bytes;
            target_written_abs_.push_back(Interval{
                static_cast<guest_ea>(ea),
                static_cast<guest_ea>(
                    end > 0x100000000ull ? 0xFFFFFFFFu
                                         : static_cast<u32>(end))});
        }
    }
    std::sort(target_written_abs_.begin(), target_written_abs_.end(),
              [](const Interval& a, const Interval& b) {
                  return a.begin < b.begin ||
                         (a.begin == b.begin && a.end < b.end);
              });
    std::vector<Interval> merged;
    for (const Interval& interval : target_written_abs_) {
        if (!merged.empty() &&
            interval.begin <= merged.back().end) {
            if (interval.end > merged.back().end) {
                merged.back().end = interval.end;
            }
        } else {
            merged.push_back(interval);
        }
    }
    target_written_abs_ = std::move(merged);
}

bool Lowerer::target_abs_slot_written(guest_ea slot) const {
    if (target_written_abs_.empty()) return false;
    // A 4-byte slot [slot, slot+4) is invalidated by any recorded absolute
    // write interval that overlaps it, including writes whose start lies
    // inside the slot (slot+1..slot+3). Use u64 so slot+4 cannot wrap.
    const u64 slot_begin = static_cast<u64>(slot);
    const u64 slot_end = slot_begin + 4;
    std::size_t lo = 0;
    std::size_t hi = target_written_abs_.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (static_cast<u64>(target_written_abs_[mid].begin) < slot_end) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return false;
    const Interval& interval = target_written_abs_[lo - 1];
    return static_cast<u64>(interval.end) > slot_begin;
}

const EmitImportContract* Lowerer::find_import_contract(guest_ea slot) const {
    if (in_.target_index == nullptr) return nullptr;
    const auto& imports = in_.target_index->imports;
    const auto it = std::lower_bound(
        imports.begin(), imports.end(), slot,
        [](const EmitImportContract& entry, guest_ea value) {
            return entry.slot_ea < value;
        });
    if (it == imports.end() || it->slot_ea != slot) return nullptr;
    return &*it;
}

const EmitAbsSlot* Lowerer::find_abs_slot(guest_ea slot) const {
    if (in_.target_index == nullptr) return nullptr;
    const auto& slots = in_.target_index->abs_slots;
    const auto it = std::lower_bound(
        slots.begin(), slots.end(), slot,
        [](const EmitAbsSlot& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == slots.end() || it->ea != slot) return nullptr;
    return &*it;
}

bool Lowerer::target_in_code_range(guest_ea ea) const {
    if (in_.target_index == nullptr) return false;
    const auto& ranges = in_.target_index->code_ranges;
    if (ranges.empty()) return false;
    std::size_t lo = 0;
    std::size_t hi = ranges.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (ranges[mid].begin <= ea) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return false;
    const EmitCodeRange& range = ranges[lo - 1];
    return ea < range.end;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_constant(
    u32 value, guest_ea source_slot, bool has_source_slot) const {
    TargetResolutionInfo info;
    info.resolution = TargetResolution::Unresolved;
    info.token = "unresolved";
    info.form_resolvable = true;
    if (has_source_slot) {
        info.slot_ea = source_slot;
        info.has_slot = true;
    }
    if (in_.index == nullptr) {
        info.detail = "no EmitIndex";
        return info;
    }
    const auto& thunks = in_.index->imports;
    const auto thunk_it = std::lower_bound(
        thunks.begin(), thunks.end(), value,
        [](const EmitImportThunk& entry, guest_ea entry_ea) {
            return entry.entry_ea < entry_ea;
        });
    if (thunk_it != thunks.end() && thunk_it->entry_ea == value) {
        const guest_ea slot = thunk_it->slot_ea;
        if (target_abs_slot_written(slot)) {
            info.detail = "absolute slot written in function";
            return info;
        }
        const EmitImportContract* contract = find_import_contract(slot);
        if (contract == nullptr) {
            info.detail = "import contract not provided";
            return info;
        }
        info.resolution = TargetResolution::Import;
        info.resolved_ea = slot;
        if (!has_source_slot) {
            info.slot_ea = slot;
            info.has_slot = true;
        }
        const std::string key =
            contract->by_ordinal
                ? ("#" + std::to_string(contract->ordinal))
                : contract->name;
        info.token = "import " + escape_target_identity(contract->dll) + "!" +
                     escape_target_identity(key);
        return info;
    }
    const auto& abis = in_.index->abis;
    const auto abi_it = std::lower_bound(
        abis.begin(), abis.end(), value,
        [](const EmitAbiEntry& entry, guest_ea entry_ea) {
            return entry.ea < entry_ea;
        });
    if (abi_it != abis.end() && abi_it->ea == value) {
        info.resolution = TargetResolution::GroupFunction;
        info.resolved_ea = value;
        info.token = "func " + hex_ea(value);
        return info;
    }
    if (target_in_code_range(value)) {
        info.resolution = TargetResolution::CodeOutsideGroups;
        info.resolved_ea = value;
        info.token = "code " + hex_ea(value);
        return info;
    }
    info.detail = "target value not code";
    return info;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_slot(
    guest_ea slot, bool from_abs_operand, guest_ea abs_operand) const {
    (void)from_abs_operand;
    (void)abs_operand;
    TargetResolutionInfo info;
    info.resolution = TargetResolution::Unresolved;
    info.token = "unresolved";
    info.form_resolvable = true;
    if (target_abs_slot_written(slot)) {
        info.detail = "absolute slot written in function";
        return info;
    }
    if (const EmitImportContract* contract = find_import_contract(slot)) {
        info.resolution = TargetResolution::Import;
        info.resolved_ea = slot;
        info.slot_ea = slot;
        info.has_slot = true;
        const std::string key =
            contract->by_ordinal
                ? ("#" + std::to_string(contract->ordinal))
                : contract->name;
        info.token = "import " + escape_target_identity(contract->dll) + "!" +
                     escape_target_identity(key);
        return info;
    }
    if (const EmitAbsSlot* abs_slot = find_abs_slot(slot)) {
        TargetResolutionInfo inner =
            resolve_indirect_target_constant(abs_slot->value, slot, true);
        inner.form_resolvable = true;
        return inner;
    }
    info.detail = "absolute slot not initialized";
    return info;
}

TargetResolutionInfo Lowerer::resolve_indirect_target_value(
    std::size_t index, const TargetState& state) const {
    TargetResolutionInfo info;
    info.resolution = TargetResolution::NotAttempted;
    info.token = "not_attempted";
    info.form_resolvable = false;
    const DecodedInsn& insn = insns_[index];
    if (insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32 &&
        insn.operands[0].width_bits == 32) {
        info.form_resolvable = true;
        info.resolution = TargetResolution::Unresolved;
        info.token = "unresolved";
        const int slot = target_reg_slot(insn.operands[0].reg.index);
        if (slot < 0) {
            info.detail = "target register is not tracked";
            return info;
        }
        const TargetValue value = state.regs[static_cast<std::size_t>(slot)];
        switch (value.kind) {
            case TargetValueKind::Bottom:
            case TargetValueKind::Unknown:
                info.detail = "target value unknown";
                return info;
            case TargetValueKind::Multi:
                info.resolution = TargetResolution::MultipleCandidates;
                info.token = "multi";
                info.detail.clear();
                return info;
            case TargetValueKind::Const: {
                TargetResolutionInfo resolved = resolve_indirect_target_constant(
                    value.value, 0, false);
                resolved.form_resolvable = true;
                return resolved;
            }
            case TargetValueKind::AbsSlot: {
                TargetResolutionInfo resolved =
                    resolve_indirect_target_slot(value.value, false, 0);
                resolved.form_resolvable = true;
                return resolved;
            }
        }
        return info;
    }
    if (insn.branch == BranchKind::IndirectMem && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Mem &&
        insn.operands[0].width_bits == 32) {
        const MemOperand& mem = insn.operands[0].mem;
        const bool absolute =
            !mem.has_base && !mem.has_index &&
            mem.address_width_bits == 32 &&
            !is_fsgs_segment(mem.segment) &&
            !is_fsgs_segment(insn.seg_override);
        if (absolute) {
            const guest_ea slot =
                static_cast<guest_ea>(static_cast<u32>(mem.has_disp ? mem.disp : 0));
            TargetResolutionInfo resolved =
                resolve_indirect_target_slot(slot, true, slot);
            resolved.form_resolvable = true;
            return resolved;
        }
    }
    return info;
}

bool Lowerer::target_group_abi_usable(guest_ea target_ea, u32* slots,
                                      bool* required,
                                      std::string* detail) const {
    *slots = 0;
    for (std::size_t i = 0; i < 6; ++i) required[i] = false;
    const auto unavailable = [&](const std::string& text) {
        *detail = "target ABI unavailable: " + text;
        return false;
    };
    if (in_.index == nullptr) return unavailable("no EmitIndex");
    const auto& abis = in_.index->abis;
    const auto it = std::lower_bound(
        abis.begin(), abis.end(), target_ea,
        [](const EmitAbiEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == abis.end() || it->ea != target_ea) {
        return unavailable("target not in group index");
    }
    if (it->label_only) return unavailable("label-only group");
    if (it->abi == nullptr) return unavailable("no ABI resolution");
    const abi::BodyAbiResolution& abi = *it->abi;
    if (!abi.generated) {
        std::string text = "no generated ABI";
        if (!abi.unsupported_reason.empty()) {
            text += ": " + abi.unsupported_reason;
        }
        return unavailable(text);
    }
    if (!call_gate_reliable(abi)) {
        std::string text = "unreliable";
        const std::string blocking = blocking_unknown_reasons(abi);
        if (!blocking.empty()) text += " unknown_reasons=" + blocking;
        if (abi.width_unconfirmed) text += " width_unconfirmed";
        if (abi.type_unconfirmed) text += " type_unconfirmed";
        if (!abi.unsupported_reason.empty()) {
            text += " unsupported_reason=" + abi.unsupported_reason;
        }
        return unavailable(text);
    }
    for (const abi::BodyStackArg& arg : abi.stack_params) {
        if (!stack_arg_width_supported(arg)) {
            return unavailable("stack argument wider than 32 bits");
        }
    }
    const std::vector<u32> offsets = callee_stack_offsets(abi);
    const u32 count = offsets.empty()
                          ? 0u
                          : static_cast<u32>(offsets.back() / 4u + 1u);
    if (offsets.size() != count) {
        std::string text = "sparse stack offsets [";
        for (std::size_t k = 0; k < offsets.size(); ++k) {
            if (k != 0) text += ",";
            text += std::to_string(offsets[k]);
        }
        text += "]";
        return unavailable(text);
    }
    for (std::size_t k = 0; k < offsets.size(); ++k) {
        if (offsets[k] != static_cast<u32>(k) * 4u) {
            return unavailable("non-contiguous stack offsets");
        }
    }
    if (count > 16) return unavailable("stack slots > 16");
    *slots = count;
    required[0] = abi.eax;
    required[1] = abi.ecx;
    required[2] = abi.edx;
    required[3] = abi.ebx;
    required[4] = abi.esi;
    required[5] = abi.edi;
    return true;
}

bool Lowerer::target_import_abi_usable(const EmitImportContract& contract,
                                       u32* slots, std::string* detail) const {
    if (contract.is_cdecl_varargs) {
        if (contract.state != ImportContractState::VarArgs) {
            *detail = std::string("contract=") +
                      import_contract_state_name(contract.state);
            return false;
        }
        if (contract.stack_slots > 16) {
            *detail = "contract=cdecl_varargs; fixed stack slots > 16";
            return false;
        }
        *slots = contract.stack_slots;
        return true;
    }
    if (contract.state != ImportContractState::Usable) {
        *detail = std::string("contract=") +
                  import_contract_state_name(contract.state);
        return false;
    }
    if (contract.stack_slots > 16) {
        *detail = "contract=ok; stack slots > 16";
        return false;
    }
    *slots = contract.stack_slots;
    return true;
}

bool Lowerer::target_register_available(std::size_t call_index, u8 reg,
                                        u8 target_reg,
                                        bool target_is_reg) const {
    if (target_is_reg && reg == target_reg) return false;
    const u8 bit = gpr_bit(reg);
    const auto writer = [&](std::size_t j) {
        const DecodedInsn& insn = insns_[j];
        if (states_[j].structural_noop) return false;
        if (insn.op == Op::Call) {
            switch (effective_return_kind(call_return_kind(j))) {
                case abi::ReturnKind::U64:
                    return reg == 0 || reg == 2;
                case abi::ReturnKind::Void:
                case abi::ReturnKind::Double:
                    return false;
                case abi::ReturnKind::U32:
                case abi::ReturnKind::Unknown:
                default:
                    return reg == 0;
            }
        }
        if ((insn.gpr_write_mask & bit) != 0) return true;
        if (states_[j].structural && states_[j].save_pop &&
            states_[j].save_pop_reg == reg) {
            return true;
        }
        return false;
    };
    long nearest = -1;
    for (std::size_t j = 0; j < call_index && j < insns_.size(); ++j) {
        if (writer(j)) nearest = static_cast<long>(j);
    }
    if (nearest >= 0) {
        const std::size_t j = static_cast<std::size_t>(nearest);
        if (j < insn_block_.size() && j < states_.size() &&
            insn_block_[j] == insn_block_[call_index] &&
            (insns_[j].visible_gpr_write_mask & bit) != 0 &&
            !states_[j].manual_pre && !states_[j].structural &&
            insns_[j].op != Op::Call) {
            return true;
        }
        return false;
    }
    if (!is_abi_param_reg(reg)) return false;
    // No writer at all: entry inheritance. For eax any prior call is a
    // writer, so "no writer" already implies there is no prior call.
    return true;
}

bool Lowerer::target_register_extra(std::size_t call_index, u8 reg,
                                    u8 target_reg,
                                    bool target_is_reg) const {
    if (target_is_reg && reg == target_reg) return false;
    if (call_index >= insn_block_.size()) return false;
    const std::size_t block = insn_block_[call_index];
    if (block == kNpos || block >= blocks_.size()) return false;
    const u8 bit = gpr_bit(reg);
    for (std::size_t j = blocks_[block].begin; j < call_index; ++j) {
        if (j >= states_.size()) break;
        if (states_[j].structural_noop) continue;
        if (states_[j].manual_pre || states_[j].structural) continue;
        if (insns_[j].op == Op::Call) continue;
        if ((insns_[j].visible_gpr_write_mask & bit) != 0) return true;
    }
    return false;
}

std::string Lowerer::target_extra_ignored(std::size_t call_index,
                                          u8 required_mask, u8 target_reg,
                                          bool target_is_reg) const {
    static constexpr std::array<u8, 6> kOrder = {1, 2, 0, 3, 6, 7};
    std::string out;
    for (const u8 reg : kOrder) {
        if ((required_mask & gpr_bit(reg)) != 0) continue;
        if (!target_register_extra(call_index, reg, target_reg, target_is_reg)) {
            continue;
        }
        if (!out.empty()) out += ",";
        out += reg_name(reg);
    }
    return out;
}

std::string Lowerer::format_target_note(const IndirectPlan& plan,
                                        const std::string& old_detail) const {
    std::string src;
    if (plan.abi_source == TargetAbiSource::Override) {
        src = "override";
    } else if (plan.abi_source == TargetAbiSource::GroupAbi ||
               plan.abi_source == TargetAbiSource::ImportContract) {
        src = "target";
    } else if (plan.abi_source == TargetAbiSource::None &&
               plan.target_attempted &&
               plan.target_resolution != TargetResolution::NotAttempted) {
        src = "target";
    } else {
        src = "infer";
    }
    std::string abi;
    switch (plan.abi_source) {
        case TargetAbiSource::Override: abi = "override"; break;
        case TargetAbiSource::GroupAbi: abi = "group_abi"; break;
        case TargetAbiSource::ImportContract: abi = "import_contract"; break;
        case TargetAbiSource::CallSiteInfer: abi = "infer"; break;
        case TargetAbiSource::None:
            abi = src == "target" ? "unavailable" : "infer";
            break;
    }
    std::string note = "src=" + src + "; target=" + plan.target_identity +
                       "; abi=" + abi;
    if (!plan.extra_ignored.empty()) {
        note += "; extra_ignored=" + plan.extra_ignored;
    }
    if (!old_detail.empty()) {
        note += " | " + old_detail;
    }
    return note;
}

void Lowerer::analyze_indirect_targets() {
    target_worklist_failed_ = false;
    target_resolutions_.assign(insns_.size(), TargetResolutionInfo{});
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        const bool indirect_branch =
            insn.op == Op::Call ||
            (insn.op == Op::Jmp && insn.branch != BranchKind::Direct);
        if (!indirect_branch || insn.branch == BranchKind::Direct) continue;
        TargetResolutionInfo info;
        bool resolvable = false;
        if (insn.branch == BranchKind::IndirectReg &&
            insn.operand_count == 1 &&
            insn.operands[0].kind == OperandKind::Reg &&
            insn.operands[0].reg.cls == RegClass::Gpr32 &&
            insn.operands[0].width_bits == 32) {
            resolvable = true;
        } else if (insn.branch == BranchKind::IndirectMem &&
                   insn.operand_count == 1 &&
                   insn.operands[0].kind == OperandKind::Mem &&
                   insn.operands[0].width_bits == 32) {
            const MemOperand& mem = insn.operands[0].mem;
            resolvable =
                !mem.has_base && !mem.has_index &&
                mem.address_width_bits == 32 &&
                !is_fsgs_segment(mem.segment) &&
                !is_fsgs_segment(insn.seg_override);
        }
        if (in_.target_index != nullptr && resolvable) {
            info.resolution = TargetResolution::Unresolved;
            info.token = "unresolved";
            info.form_resolvable = true;
        } else {
            info.resolution = TargetResolution::NotAttempted;
            info.token = "not_attempted";
            info.form_resolvable = false;
        }
        target_resolutions_[i] = info;
    }
    if (in_.target_index == nullptr) return;
    target_analysis_written_slots();
    target_states_.assign(blocks_.size(), TargetState{});
    if (entry_block_ != kNpos && entry_block_ < target_states_.size()) {
        target_states_[entry_block_].valid = true;
        for (TargetValue& value : target_states_[entry_block_].regs) {
            value = target_unknown();
        }
    }
    if (blocks_.empty()) return;
    std::vector<bool> queued(blocks_.size(), false);
    std::vector<std::size_t> work;
    if (entry_block_ != kNpos && entry_block_ < blocks_.size()) {
        queued[entry_block_] = true;
        work.push_back(entry_block_);
    }
    const std::size_t limit =
        opt_.target_worklist_update_limit != 0
            ? opt_.target_worklist_update_limit
            : 18u * blocks_.size();
    std::size_t updates = 0;
    std::size_t pops = 0;
    bool failed = false;
    while (!work.empty() && !failed) {
        const std::size_t b = work.back();
        work.pop_back();
        queued[b] = false;
        ++pops;
        if (pops > blocks_.size() + limit) {
            failed = true;
            break;
        }
        TargetState out = target_states_[b];
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            out = apply_target_transfer(out, i);
        }
        if (!out.valid) continue;
        for (const std::size_t succ : blocks_[b].succ) {
            if (succ >= blocks_.size() || !blocks_[succ].reachable) continue;
            TargetState joined =
                join_target_state(target_states_[succ], out);
            if (target_state_equal(joined, target_states_[succ])) continue;
            if (updates >= limit) {
                failed = true;
                break;
            }
            target_states_[succ] = joined;
            ++updates;
            if (!queued[succ]) {
                queued[succ] = true;
                work.push_back(succ);
            }
        }
    }
    if (failed) {
        target_worklist_failed_ = true;
        // Resolvable forms keep their default Unresolved; NotAttempted stays.
        return;
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!blocks_[b].reachable) continue;
        TargetState state = target_states_[b];
        if (!state.valid) continue;
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if ((insn.op == Op::Call || insn.op == Op::Jmp) &&
                insn.branch != BranchKind::Direct) {
                target_resolutions_[i] =
                    resolve_indirect_target_value(i, state);
            }
            state = apply_target_transfer(state, i);
        }
    }
}

CallSiteCandidate Lowerer::call_site_candidates(
    std::size_t index, std::size_t block,
    const std::vector<PendingRef>& pending) const {
    CallSiteCandidate out;
    const DecodedInsn& insn = insns_[index];
    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;
    const bool target_reg_ecx = target_is_reg && target_reg == 1;

    // Candidate signature (also written to indirect_calls.tsv / indirect
    // jump records for manual sites). The pending window ends at the previous
    // call in this basic block: a call clobbers the caller-saved scratch
    // registers, so a write before that call is no longer live signature
    // evidence.
    std::size_t pending_window_begin = blocks_[block].begin;
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op == Op::Call) pending_window_begin = j + 1;
    }
    const auto last_write_in_window = [&](u8 reg, std::size_t before) {
        std::size_t result = kNpos;
        for (std::size_t j = pending_window_begin; j < before; ++j) {
            if (states_[j].structural) continue;
            if ((insns_[j].visible_gpr_write_mask & gpr_bit(reg)) != 0) {
                result = j;
            }
        }
        return result;
    };
    const auto mem_base_is = [](const MemOperand& mem, u8 reg) {
        return mem.has_base && !mem.has_index &&
               mem.address_width_bits == 32 &&
               mem.base.cls == RegClass::Gpr32 &&
               mem.base.index == reg;
    };
    const auto mov_32_loads_mem = [&](const DecodedInsn& candidate,
                                      u8 dest_reg,
                                      const MemOperand** out_mem) {
        if (candidate.op != Op::Mov || candidate.operand_count != 2 ||
            candidate.lock) {
            return false;
        }
        const Operand& dst = candidate.operands[0];
        const Operand& src = candidate.operands[1];
        if (dst.kind != OperandKind::Reg || dst.reg.cls != RegClass::Gpr32 ||
            dst.reg.index != dest_reg || dst.width_bits != 32 ||
            src.kind != OperandKind::Mem || src.width_bits != 32 ||
            src.mem.address_width_bits != 32) {
            return false;
        }
        if (out_mem != nullptr) *out_mem = &src.mem;
        return true;
    };

    // Candidate signature for unresolved indirect branches. ECX/EDX are
    // parameters only with an explicit visible write in the pending window;
    // EDX is no longer guessed from a same-block write at all (only a known
    // target ABI or an explicit override may still select it). The r32 target
    // register is never an argument.
    const std::size_t last_ecx_write = last_write_in_window(1, index);
    bool com_vtable_in_ecx = false;
    if (last_ecx_write != kNpos) {
        const MemOperand* ecx_source = nullptr;
        if (mov_32_loads_mem(insns_[last_ecx_write], 1, &ecx_source)) {
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                mem_base_is(insn.operands[0].mem, 1)) {
                // call [ecx + off]
                com_vtable_in_ecx = true;
            } else if (target_is_reg) {
                // mov r, [ecx + off]; call r
                const std::size_t target_write =
                    last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    mem_base_is(*target_source, 1)) {
                    com_vtable_in_ecx = true;
                }
            }
        }
    }

    // COM __stdcall shape: the object's vtable pointer is loaded into a GPR
    // (vtable_reg = [obj_reg]), the target comes from [vtable_reg + off],
    // and the last pending push pushes obj_reg itself (`this` on the stack).
    // A real __thiscall keeps this in ECX (e.g. 0x0047967E) and does not
    // match: its last push is not the object register.
    const std::size_t arg_window = non_save_pending_count(pending);
    bool com_this_on_stack = false;
    if (arg_window > 0) {
        const std::size_t push_index =
            pending.back().kind == PendingRef::Kind::Push
                ? pending.back().push_index
                : kNpos;
        if (push_index != kNpos && push_index < index &&
            push_index < insns_.size() &&
            insns_[push_index].op == Op::Push &&
            insns_[push_index].operand_count >= 1 &&
            insns_[push_index].operands[0].kind == OperandKind::Reg &&
            insns_[push_index].operands[0].reg.cls == RegClass::Gpr32) {
            const u8 obj_reg = insns_[push_index].operands[0].reg.index;
            std::size_t target_write = kNpos;
            u8 vtable_reg = 255;
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                insn.operands[0].mem.has_base &&
                !insn.operands[0].mem.has_index &&
                insn.operands[0].mem.address_width_bits == 32 &&
                insn.operands[0].mem.base.cls == RegClass::Gpr32) {
                vtable_reg = insn.operands[0].mem.base.index;
                target_write = index;
            } else if (target_is_reg) {
                target_write = last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    target_source->has_base && !target_source->has_index &&
                    target_source->base.cls == RegClass::Gpr32 &&
                    target_source->address_width_bits == 32) {
                    vtable_reg = target_source->base.index;
                }
            }
            if (vtable_reg != 255 && vtable_reg != obj_reg) {
                const std::size_t scan_limit =
                    target_write == index ? index : target_write;
                const std::size_t vtable_write =
                    last_write_in_window(vtable_reg, scan_limit);
                const MemOperand* vtable_source = nullptr;
                if (vtable_write != kNpos && vtable_write < push_index &&
                    mov_32_loads_mem(insns_[vtable_write], vtable_reg,
                                     &vtable_source) &&
                    mem_base_is(*vtable_source, obj_reg) &&
                    vtable_source->disp == 0) {
                    bool obj_reg_stable = true;
                    for (std::size_t j = vtable_write + 1; j < push_index;
                         ++j) {
                        if (states_[j].structural) continue;
                        if ((insns_[j].visible_gpr_write_mask &
                             gpr_bit(obj_reg)) != 0) {
                            obj_reg_stable = false;
                            break;
                        }
                    }
                    if (obj_reg_stable) com_this_on_stack = true;
                }
            }
        }
    }

    // Live-in `ecx` vtable call heuristic:
    // When `insn` is an indirect `call`, no prior `Op::Call` or visible write
    // to `ecx` occurred earlier in this block (so `ecx` came live-in from a
    // predecessor), and the call target is loaded via a vtable dereference
    // rooted at `[ecx]` (`mov r_vtbl, [ecx]` followed by
    // `mov r_target, [r_vtbl + disp]` or `call [r_vtbl + disp]`), infer `ecx`
    // as `this` unless a pending push passes `ecx` (or a copy of `ecx` from
    // `mov r, ecx`) on the stack (COM `__stdcall` shape).
    bool live_in_ecx_vtable_call = false;
    if (insn.op == Op::Call && !target_reg_ecx && last_ecx_write == kNpos &&
        !com_this_on_stack) {
        bool ecx_written_or_clobbered_in_block = false;
        for (std::size_t j = blocks_[block].begin; j < index; ++j) {
            if (states_[j].structural) continue;
            if (insns_[j].op == Op::Call ||
                (insns_[j].visible_gpr_write_mask & gpr_bit(1)) != 0) {
                ecx_written_or_clobbered_in_block = true;
                break;
            }
        }
        bool ecx_pushed_as_arg = false;
        if (!ecx_written_or_clobbered_in_block) {
            for (const PendingRef& ref : pending) {
                if (ref.kind != PendingRef::Kind::Push) continue;
                const std::size_t p_idx = ref.push_index;
                if (p_idx >= index || p_idx >= insns_.size()) continue;
                const DecodedInsn& push_insn = insns_[p_idx];
                if (push_insn.op != Op::Push || push_insn.operand_count < 1 ||
                    push_insn.operands[0].kind != OperandKind::Reg ||
                    push_insn.operands[0].reg.cls != RegClass::Gpr32) {
                    continue;
                }
                const u8 pushed_reg = push_insn.operands[0].reg.index;
                if (pushed_reg == 1) {
                    ecx_pushed_as_arg = true;
                    break;
                }
                const std::size_t reg_write =
                    last_write_in_window(pushed_reg, p_idx);
                if (reg_write != kNpos) {
                    const DecodedInsn& w = insns_[reg_write];
                    if (w.op == Op::Mov && w.operand_count == 2 && !w.lock &&
                        w.operands[0].kind == OperandKind::Reg &&
                        w.operands[0].reg.cls == RegClass::Gpr32 &&
                        w.operands[0].reg.index == pushed_reg &&
                        w.operands[0].width_bits == 32 &&
                        w.operands[1].kind == OperandKind::Reg &&
                        w.operands[1].reg.cls == RegClass::Gpr32 &&
                        w.operands[1].reg.index == 1 &&
                        w.operands[1].width_bits == 32) {
                        ecx_pushed_as_arg = true;
                        break;
                    }
                }
            }
        }
        if (!ecx_written_or_clobbered_in_block && !ecx_pushed_as_arg) {
            std::size_t target_write = kNpos;
            u8 vtable_reg = 255;
            if (insn.branch == BranchKind::IndirectMem &&
                insn.operand_count == 1 &&
                insn.operands[0].kind == OperandKind::Mem &&
                insn.operands[0].mem.has_base &&
                !insn.operands[0].mem.has_index &&
                insn.operands[0].mem.address_width_bits == 32 &&
                insn.operands[0].mem.base.cls == RegClass::Gpr32) {
                vtable_reg = insn.operands[0].mem.base.index;
                target_write = index;
            } else if (target_is_reg) {
                target_write = last_write_in_window(target_reg, index);
                const MemOperand* target_source = nullptr;
                if (target_write != kNpos &&
                    mov_32_loads_mem(insns_[target_write], target_reg,
                                     &target_source) &&
                    target_source->has_base && !target_source->has_index &&
                    target_source->base.cls == RegClass::Gpr32 &&
                    target_source->address_width_bits == 32) {
                    vtable_reg = target_source->base.index;
                }
            }
            if (vtable_reg != 255 && vtable_reg != 1) {
                const std::size_t scan_limit =
                    target_write == index ? index : target_write;
                const std::size_t vtable_write =
                    last_write_in_window(vtable_reg, scan_limit);
                const MemOperand* vtable_source = nullptr;
                if (vtable_write != kNpos &&
                    mov_32_loads_mem(insns_[vtable_write], vtable_reg,
                                     &vtable_source) &&
                    mem_base_is(*vtable_source, 1) &&
                    vtable_source->disp == 0) {
                    live_in_ecx_vtable_call = true;
                }
            }
        }
    }

    bool last_ecx_pushed_as_arg = false;
    if (last_ecx_write != kNpos) {
        for (const PendingRef& ref : pending) {
            if (ref.kind != PendingRef::Kind::Push) continue;
            const std::size_t p_idx = ref.push_index;
            if (p_idx <= last_ecx_write || p_idx >= index ||
                p_idx >= insns_.size()) {
                continue;
            }
            const DecodedInsn& push_insn = insns_[p_idx];
            if (push_insn.op == Op::Push && push_insn.operand_count >= 1 &&
                push_insn.operands[0].kind == OperandKind::Reg &&
                push_insn.operands[0].reg.cls == RegClass::Gpr32 &&
                push_insn.operands[0].reg.index == 1) {
                last_ecx_pushed_as_arg = true;
                break;
            }
        }
    }

    out.ecx = !target_reg_ecx && !com_this_on_stack &&
              ((last_ecx_write != kNpos && !com_vtable_in_ecx &&
                !last_ecx_pushed_as_arg) ||
               live_in_ecx_vtable_call);
    out.edx = false;
    out.stack_args = static_cast<u8>(arg_window > 255 ? 255 : arg_window);
    return out;
}

CallSiteSignature Lowerer::infer_call_site_signature(
    std::size_t index, std::size_t block,
    const std::vector<PendingRef>& pending, bool pending_lost,
    bool tail_jump, bool has_abs_target, guest_ea abs_target) const {
    CallSiteSignature out;
    const DecodedInsn& insn = insns_[index];
    const CallSiteCandidate cand =
        call_site_candidates(index, block, pending);
    out.ecx = cand.ecx;
    out.edx = cand.edx;
    out.stack_args = cand.stack_args;
    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;
    const bool target_reg_ecx = target_is_reg && target_reg == 1;
    const bool target_reg_edx = target_is_reg && target_reg == 2;
    std::vector<std::pair<Reason, std::string>> unsupported;
    std::vector<std::pair<Reason, std::string>> ambiguous;

    const u8 target_defined =
        index < call_target_def_before_.size()
            ? call_target_def_before_[index]
            : 0;
    if (target_is_reg &&
        (target_defined & gpr_bit(target_reg)) == 0) {
        ambiguous.push_back(
            {Reason::IndirectTargetAmbiguous,
             "target register " + std::string(reg_name(target_reg)) +
                 " inherited (no same-block write)"});
    }
    const bool block_head =
        (index == blocks_[block].begin && index != entry_index_) ||
        (index < is_branch_target_.size() && is_branch_target_[index]);
    if (block_head) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             std::string(tail_jump ? "tail jmp at block head/join"
                                   : "call at block head/join")});
    }
    if (pending_lost) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             "pending lost after join"});
    }
    // A prior non-structural call in this block clobbers the caller-saved
    // scratch registers (ecx/edx cannot still hold their entry values), so
    // the ABI entry-register definition below only applies before any call.
    bool call_before_in_block = false;
    for (std::size_t j = blocks_[block].begin; j < index; ++j) {
        if (states_[j].structural) continue;
        if (insns_[j].op == Op::Call) {
            call_before_in_block = true;
            break;
        }
    }
    // The outer function's own ABI explicitly declares ecx/edx as entry
    // arguments: an unwritten register still holds a defined incoming value
    // and is a legitimate argument of the indirect callee rather than an
    // ambiguous inherited value.
    if (!target_reg_ecx && have_abi_ && abi_ != nullptr && abi_->ecx &&
        !call_before_in_block && !visible_reg_written_before(index, 1)) {
        out.ecx = true;
    }
    if (!target_reg_edx && have_abi_ && abi_ != nullptr && abi_->edx &&
        !call_before_in_block && !visible_reg_written_before(index, 2)) {
        out.edx = true;
    }
    // A dynamic tail jump's pending stack is the argument window. With no
    // pending stack and the jmp at entry, forward the caller's own declared
    // stack ABI (the `uses_entry_stack` emission path validates it).
    if (tail_jump && pending.empty()) {
        std::size_t caller_slots = 0;
        if (have_abi_ && abi_ != nullptr) {
            caller_slots = !abi_->stack_offsets.empty()
                               ? abi_->stack_offsets.size()
                               : abi_->stack_params.size();
        }
        if (caller_slots != 0) {
            bool stack_neutral_prefix = (index == entry_index_);
            if (!stack_neutral_prefix && index > entry_index_) {
                std::size_t lo = entry_index_;
                std::size_t hi = index;
                bool allow_ebp = true;
                if (hi - lo >= 3 &&
                    insns_[lo].op == Op::Push &&
                    insns_[lo].operand_count == 1 &&
                    insns_[lo].operands[0].kind == OperandKind::Reg &&
                    insns_[lo].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[lo].operands[0].reg.index == 5 &&
                    insns_[lo + 1].op == Op::Mov &&
                    insns_[lo + 1].operand_count == 2 &&
                    insns_[lo + 1].operands[0].kind == OperandKind::Reg &&
                    insns_[lo + 1].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[lo + 1].operands[0].reg.index == 5 &&
                    insns_[lo + 1].operands[1].kind == OperandKind::Reg &&
                    insns_[lo + 1].operands[1].reg.cls == RegClass::Gpr32 &&
                    insns_[lo + 1].operands[1].reg.index == 4 &&
                    insns_[hi - 1].op == Op::Pop &&
                    insns_[hi - 1].operand_count == 1 &&
                    insns_[hi - 1].operands[0].kind == OperandKind::Reg &&
                    insns_[hi - 1].operands[0].reg.cls == RegClass::Gpr32 &&
                    insns_[hi - 1].operands[0].reg.index == 5) {
                    lo += 2;
                    hi -= 1;
                    allow_ebp = false;
                }
                stack_neutral_prefix = true;
                for (std::size_t k = lo; stack_neutral_prefix && k < hi; ++k) {
                    const DecodedInsn& p = insns_[k];
                    if (p.op != Op::Mov || p.operands.empty() ||
                        p.operands[0].kind != OperandKind::Reg ||
                        p.operands[0].reg.cls != RegClass::Gpr32 ||
                        p.operands[0].reg.index == 4 ||
                        (!allow_ebp && p.operands[0].reg.index == 5)) {
                        stack_neutral_prefix = false;
                    }
                }
            }
            if (!stack_neutral_prefix) {
                ambiguous.push_back(
                    {Reason::IndirectSignatureAmbiguous,
                     "no pending stack args for tail jmp stack args " +
                         std::to_string(caller_slots)});
            } else if (caller_slots > 16) {
                unsupported.push_back(
                    {Reason::IndirectSignatureUnsupported,
                     "entry stack slots > 16"});
            } else {
                out.stack_args = static_cast<u8>(caller_slots);
            }
        }
    }
    // Same-slot conflicts apply only to fallback sites.
    if (has_abs_target &&
        std::binary_search(conflict_slots_.begin(), conflict_slots_.end(),
                           abs_target)) {
        ambiguous.push_back(
            {Reason::IndirectSignatureAmbiguous,
             "signature conflict at target slot " + hex_ea(abs_target)});
    }
    const std::size_t arg_window = non_save_pending_count(pending);
    std::size_t effective_stack_args = arg_window;
    if (!tail_jump && arg_window > 0) {
        const std::size_t block_end = blocks_[block].end;
        const auto find_same_block_add_esp = [&](std::size_t call_idx,
                                                 std::size_t* words_out) -> bool {
            std::size_t words = 0;
            for (std::size_t k = call_idx + 1; k < block_end; ++k) {
                if (k < is_branch_target_.size() && is_branch_target_[k]) break;
                if (k < states_.size() && states_[k].manual_pre) break;
                const DecodedInsn& after = insns_[k];
                if (plain_add_esp_cleanup_delta(after, &words)) {
                    if (words_out != nullptr) *words_out = words;
                    return true;
                }
                if (k < states_.size() &&
                    (states_[k].clears_pending ||
                     states_[k].reserve_slots > 0)) {
                    break;
                }
                if (after.op == Op::Call || after.op == Op::Jmp ||
                    after.op == Op::Jcc || after.op == Op::Ret ||
                    after.op == Op::Push || after.op == Op::Pop ||
                    after.op == Op::Leave ||
                    after.branch != BranchKind::None ||
                    (after.visible_gpr_write_mask & gpr_bit(4)) != 0) {
                    break;
                }
            }
            return false;
        };
        const auto is_known_indirect_call = [&](std::size_t call_idx) -> bool {
            const DecodedInsn& c = insns_[call_idx];
            if (find_indirect_override(c.ea) != nullptr) return true;
            if (in_.target_index != nullptr &&
                call_idx < target_resolutions_.size()) {
                const TargetResolutionInfo& ti = target_resolutions_[call_idx];
                u32 slots = 0;
                std::string abi_detail;
                if (ti.resolution == TargetResolution::Import) {
                    const EmitImportContract* contract =
                        find_import_contract(ti.resolved_ea);
                    if (contract != nullptr &&
                        target_import_abi_usable(*contract, &slots,
                                                 &abi_detail)) {
                        return true;
                    }
                } else if (ti.resolution == TargetResolution::GroupFunction) {
                    bool required[6] = {false, false, false,
                                        false, false, false};
                    if (target_group_abi_usable(ti.resolved_ea, &slots,
                                                required, &abi_detail)) {
                        return true;
                    }
                }
            }
            std::size_t next_cleanup = 0;
            return find_same_block_add_esp(call_idx, &next_cleanup);
        };
        std::size_t cleanup_words = 0;
        const bool has_cleanup =
            find_same_block_add_esp(index, &cleanup_words);
        if (has_cleanup) {
            if (cleanup_words > pending.size()) {
                ambiguous.push_back(
                    {Reason::IndirectSignatureAmbiguous,
                     "add esp cleanup " + std::to_string(cleanup_words) +
                         " exceeds pending stack args " +
                         std::to_string(pending.size())});
            } else {
                effective_stack_args = cleanup_words;
                out.stack_args = static_cast<u8>(
                    cleanup_words > 255 ? 255 : cleanup_words);
            }
        } else {
            // Rule C1: without same-block `add esp` evidence, allow natural
            // consumption of all pending slots unless another unresolved
            // indirect call follows in the same basic block (only `push` and
            // esp-preserving instructions may sit between them) AND either:
            //   1. the first call's return value (eax) flows into the next
            //      call's pushed args or target/register reads, or
            //   2. `arg_window` exceeds the local pushes/reserved arg slots
            //      set up immediately before the first call.
            u8 taint = gpr_bit(0);  // eax return value of call A
            bool ret_feeds_next = false;
            for (std::size_t j = index + 1; j < block_end; ++j) {
                if (j < is_branch_target_.size() && is_branch_target_[j]) break;
                if (j < states_.size() &&
                    (states_[j].manual_pre || states_[j].clears_pending ||
                     states_[j].reserve_slots > 0)) {
                    break;
                }
                const DecodedInsn& next = insns_[j];
                if (next.op == Op::Call) {
                    if (next.branch == BranchKind::Direct) break;
                    if (is_known_indirect_call(j)) break;
                    if (ret_feeds_next ||
                        (next.gpr_read_mask & taint) != 0) {
                        ambiguous.push_back(
                            {Reason::IndirectSignatureAmbiguous,
                             "consecutive unresolved indirect calls: return "
                             "value flows into next call (next @" +
                                 hex_ea(next.ea) + ")"});
                        break;
                    }
                    std::size_t local_push = 0;
                    const std::size_t block_begin = blocks_[block].begin;
                    for (std::size_t k = index; k > block_begin;) {
                        --k;
                        if (k < states_.size() && states_[k].structural) {
                            continue;
                        }
                        const DecodedInsn& prev = insns_[k];
                        if (prev.op == Op::Call || prev.op == Op::Jmp ||
                            prev.op == Op::Jcc || prev.op == Op::Ret ||
                            prev.op == Op::Leave ||
                            prev.branch != BranchKind::None) {
                            break;
                        }
                        if (k < states_.size() &&
                            (states_[k].manual_pre ||
                             states_[k].clears_pending)) {
                            break;
                        }
                        if (k < states_.size() &&
                            states_[k].reserve_slots > 0) {
                            local_push += states_[k].reserve_slots;
                        } else if (prev.op == Op::Push) {
                            ++local_push;
                        }
                        if (k < is_branch_target_.size() &&
                            is_branch_target_[k]) {
                            break;
                        }
                    }
                    if (arg_window > local_push) {
                        ambiguous.push_back(
                            {Reason::IndirectSignatureAmbiguous,
                             "consecutive unresolved indirect calls: pending "
                             "window exceeds local pushes (next @" +
                                 hex_ea(next.ea) + ")"});
                    }
                    break;
                }
                if (next.op == Op::Jmp || next.op == Op::Jcc ||
                    next.op == Op::Ret || next.op == Op::Leave ||
                    next.op == Op::Pop ||
                    next.branch != BranchKind::None ||
                    (next.visible_gpr_write_mask & gpr_bit(4)) != 0) {
                    break;
                }
                if (next.op == Op::Push) {
                    if ((next.gpr_read_mask & taint) != 0) {
                        ret_feeds_next = true;
                    }
                    continue;
                }
                const bool is_zeroing_xor =
                    next.op == Op::Xor && next.operand_count == 2 &&
                    next.operands[0].kind == OperandKind::Reg &&
                    next.operands[1].kind == OperandKind::Reg &&
                    next.operands[0].reg.cls == RegClass::Gpr32 &&
                    next.operands[1].reg.cls == RegClass::Gpr32 &&
                    next.operands[0].reg.index == next.operands[1].reg.index;
                if (is_zeroing_xor) {
                    taint = static_cast<u8>(
                        taint & ~gpr_bit(next.operands[0].reg.index));
                } else if (next.gpr_write_mask != 0) {
                    const u8 writes =
                        static_cast<u8>(next.gpr_write_mask & ~gpr_bit(4));
                    if ((next.gpr_read_mask & taint) != 0) {
                        taint = static_cast<u8>(taint | writes);
                    } else {
                        taint = static_cast<u8>(taint & ~writes);
                    }
                }
            }
        }
    }
    for (std::size_t k = 0; k < effective_stack_args; ++k) {
        const PendingRef& p = pending[pending.size() - 1 - k];
        const u8 w = pending_width(p);
        if (w != 32) {
            unsupported.push_back(
                {Reason::IndirectSignatureUnsupported,
                 "pending push @" + hex_ea(pending_origin_ea(p)) + " width " +
                     std::to_string(w) + " != 32"});
        }
    }
    if (effective_stack_args > 16) {
        unsupported.push_back(
            {Reason::IndirectSignatureUnsupported,
             "pending stack args " + std::to_string(effective_stack_args) +
                 " > 16"});
    }

    if (!unsupported.empty() || !ambiguous.empty()) {
        out.ok = false;
        std::string detail;
        const auto append = [&](const std::string& text) {
            if (!detail.empty()) detail += "; ";
            detail += text;
        };
        if (!unsupported.empty()) {
            out.status = IndirectStatus::ManualUnsupported;
            out.reason = unsupported.front().first;
            for (const auto& entry : unsupported) append(entry.second);
        } else {
            out.status = IndirectStatus::ManualAmbiguous;
            out.reason = ambiguous.front().first;
        }
        if (!ambiguous.empty()) {
            for (const auto& entry : ambiguous) append(entry.second);
        }
        out.detail = detail;
        return out;
    }
    out.ok = true;
    out.status = IndirectStatus::AutoInferred;
    out.reason = Reason::OpUnsupported;
    return out;
}

void Lowerer::infer_indirect_call(std::size_t index, std::size_t block,
                                  const std::vector<PendingRef>& pending,
                                  bool pending_lost,
                                  std::size_t reliable_suffix_len,
                                  IndirectPlan* plan) {
    const DecodedInsn& insn = insns_[index];
    plan->valid = true;
    const bool target_attempted = in_.target_index != nullptr;
    plan->target_attempted = target_attempted;
    TargetResolutionInfo target_info;
    if (index < target_resolutions_.size()) {
        target_info = target_resolutions_[index];
    }
    plan->target_resolution = target_info.resolution;
    plan->target_identity = target_info.token;
    plan->resolved_ea = target_info.resolved_ea;
    plan->has_target_slot = target_info.has_slot;
    plan->target_slot = target_info.slot_ea;
    plan->target_detail = target_info.detail;
    plan->return_kind = resolved_target_return_kind(target_info);
    if (target_info.resolution == TargetResolution::GroupFunction &&
        group_abi_st0(target_info.resolved_ea)) {
        plan->live = false;
        plan->target_abi_usable = false;
        plan->status = IndirectStatus::ManualUnsupported;
        plan->reason = Reason::IndirectSignatureUnsupported;
        plan->detail =
            "target requires a hidden st0 argument; indirect st0 calls are "
            "unsupported";
        plan->note = plan->detail;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }
    const auto push_width = [&](const PendingRef& p) -> u8 {
        return pending_width(p);
    };
    std::string target_detail;
    const bool target_ok = indirect_target_ok(
        insn, &plan->target_expr, &plan->target_kind, &target_detail,
        &plan->has_abs_target, &plan->abs_target);
    plan->target_ea = plan->has_abs_target ? plan->abs_target : 0;

    const bool target_is_reg =
        insn.branch == BranchKind::IndirectReg && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Reg &&
        insn.operands[0].reg.cls == RegClass::Gpr32;
    const u8 target_reg = target_is_reg ? insn.operands[0].reg.index : 255;

    const CallSiteCandidate cand =
        call_site_candidates(index, block, pending);
    plan->ecx = cand.ecx;
    plan->edx = cand.edx;
    plan->stack_args = cand.stack_args;

    const IndirectOverride* ov = find_indirect_override(insn.ea);
    if (ov != nullptr) {
        plan->has_override = true;
        plan->ecx = ov->ecx;
        plan->edx = ov->edx;
        plan->eax = ov->eax;
        plan->ebx = ov->ebx;
        plan->esi = ov->esi;
        plan->edi = ov->edi;
        plan->stack_args = ov->stack_args;
        if (ov->return_kind != abi::ReturnKind::Unknown) {
            plan->return_kind = ov->return_kind;
        }
        plan->note = ov->note;
        plan->abi_source = TargetAbiSource::Override;
        // Validate the override (fail closed; the driver exits non-zero).
        std::string err;
        if (!target_ok) {
            err = "target unsupported: " + target_detail;
        } else if (ov->stack_args > pending.size()) {
            err = "stack_args " + std::to_string(ov->stack_args) +
                  " exceeds pending " + std::to_string(pending.size());
        } else {
            for (std::size_t k = 0; k < ov->stack_args; ++k) {
                const PendingRef& p = pending[pending.size() - 1 - k];
                const u8 w = push_width(p);
                if (w != 32) {
                    err = "selected stack arg push @" +
                          hex_ea(pending_origin_ea(p)) + " width " +
                          std::to_string(w) + " != 32";
                    break;
                }
            }
        }
        if (!err.empty()) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = target_ok ? Reason::IndirectSignatureUnsupported
                                     : Reason::IndirectTargetUnsupported;
            plan->detail = err;
            plan->note = ov->note.empty() ? err : ov->note + "; " + err;
            result_.override_errors.push_back("override @" + hex_ea(insn.ea) +
                                              ": " + err);
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = err;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        plan->live = true;
        plan->status = IndirectStatus::AutoOverride;
        plan->reason = Reason::OpUnsupported;
        return;
    }

    // Target form / read plan failure (order: override, form, target, fallback).
    if (!target_ok) {
        plan->live = false;
        plan->status = IndirectStatus::ManualUnsupported;
        plan->reason = Reason::IndirectTargetUnsupported;
        plan->detail = target_detail;
        plan->note = target_detail;
        if (!target_attempted || !target_info.form_resolvable) {
            plan->abi_source = TargetAbiSource::CallSiteInfer;
        } else {
            plan->abi_source = TargetAbiSource::None;
        }
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    // Multiple concrete targets: manual_ambiguous; no call-site fallback.
    if (target_attempted &&
        target_info.resolution == TargetResolution::MultipleCandidates) {
        plan->live = false;
        plan->status = IndirectStatus::ManualAmbiguous;
        plan->reason = Reason::IndirectTargetAmbiguous;
        plan->detail = "target value has multiple candidates";
        plan->note.clear();
        plan->abi_source = TargetAbiSource::None;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = plan->detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    const bool target_known =
        target_attempted &&
        (target_info.resolution == TargetResolution::Import ||
         target_info.resolution == TargetResolution::GroupFunction ||
         target_info.resolution == TargetResolution::CodeOutsideGroups);
    if (target_known) {
        u32 slots = 0;
        bool required[6] = {false, false, false, false, false, false};
        std::string abi_detail;
        bool usable = false;
        bool contract_varargs = false;
        if (target_info.resolution == TargetResolution::Import) {
            const EmitImportContract* contract =
                find_import_contract(target_info.resolved_ea);
            if (contract == nullptr) {
                abi_detail = "contract=not_provided";
            } else {
                usable = target_import_abi_usable(*contract, &slots,
                                                  &abi_detail);
                contract_varargs = contract->is_cdecl_varargs;
            }
            plan->abi_source = usable ? TargetAbiSource::ImportContract
                                      : TargetAbiSource::None;
        } else if (target_info.resolution ==
                   TargetResolution::GroupFunction) {
            usable = target_group_abi_usable(target_info.resolved_ea, &slots,
                                             required, &abi_detail);
            plan->abi_source =
                usable ? TargetAbiSource::GroupAbi : TargetAbiSource::None;
        } else {
            abi_detail =
                "target ABI unavailable: target is outside the group ABI table";
            plan->abi_source = TargetAbiSource::None;
        }
        plan->target_abi_usable = usable;
        const auto add_target_slot = [&](std::string* text) {
            if (plan->has_abs_target || !target_info.has_slot) return;
            const std::string prefix =
                "target_slot=" + hex_ea(target_info.slot_ea);
            if (text->empty()) {
                *text = prefix;
            } else {
                *text = prefix + "; " + *text;
            }
        };
        if (!usable) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = Reason::IndirectTargetAbiUnavailable;
            std::string detail = abi_detail;
            add_target_slot(&detail);
            plan->detail = detail;
            plan->note = detail;
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = plan->detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        u8 required_mask = 0;
        for (std::size_t i = 0; i < 6; ++i) {
            if (required[i]) required_mask |= gpr_bit(kValueGprs[i]);
        }
        bool mismatch = false;
        std::string mismatch_detail =
            "target stack slots=" + std::to_string(slots) +
            " pending=" + std::to_string(pending.size());
        const auto append = [&](const std::string& text) {
            if (!mismatch_detail.empty()) mismatch_detail += "; ";
            mismatch_detail += text;
        };
        if (pending_lost) {
            // Narrow the join-taint veto to the argument window the target
            // actually consumes: a fixed-arity target only reads the top
            // `slots` pending entries. Pushes made in this block after the
            // tainted join are reliable, so when the whole window lies inside
            // that reliable suffix the call's arguments are intact. cdecl
            // varargs consumes all pending (contract `slots` is only the
            // fixed prefix), so it stays fail-closed on any taint.
            const bool window_unreliable =
                contract_varargs || pending.size() < slots ||
                slots > reliable_suffix_len;
            if (window_unreliable) {
                mismatch = true;
                append("pending lost after join");
            }
        }
        if (contract_varargs) {
            // cdecl varargs: every pending stack push is a call argument; the
            // contract stack_slots is only the fixed parameter prefix.
            if (pending.size() < slots) mismatch = true;
            if (pending.size() > 255) {
                mismatch = true;
                append("pending stack args " +
                       std::to_string(pending.size()) + " > 255");
            }
        } else if (pending.size() < slots) {
            // R1: a target-known stdcall consumes only the top `slots` pending
            // pushes.  Surplus pending pushes below them are pre-positioned
            // outer-call arguments retained for a later call in this block
            // (save-like save pushes are structural and already excluded from
            // pending by mark_save_pairs()).
            mismatch = true;
        }
        const std::size_t width_check_count =
            contract_varargs
                ? pending.size()
                : std::min<std::size_t>(pending.size(), slots);
        for (std::size_t k = 0; k < width_check_count; ++k) {
            const PendingRef& p = pending[pending.size() - 1 - k];
            const u8 w = push_width(p);
            if (w != 32) {
                mismatch = true;
                append("pending push @" + hex_ea(pending_origin_ea(p)) +
                       " width " + std::to_string(w) + " != 32");
            }
        }
        for (std::size_t i = 0; i < 6; ++i) {
            if (!required[i]) continue;
            const u8 reg = kValueGprs[i];
            if (target_register_available(index, reg,
                                          target_is_reg ? target_reg : 255,
                                          target_is_reg)) {
                continue;
            }
            mismatch = true;
            if (target_is_reg && reg == target_reg) {
                append("target requires " + std::string(reg_name(reg)) +
                       " (target register)");
            } else {
                append("target requires " + std::string(reg_name(reg)) +
                       " (unavailable)");
            }
        }
        plan->extra_ignored =
            target_extra_ignored(index, required_mask,
                                 target_is_reg ? target_reg : 255,
                                 target_is_reg);
        const auto set_target_signature = [&]() {
            plan->eax = required[0];
            plan->ecx = required[1];
            plan->edx = required[2];
            plan->ebx = required[3];
            plan->esi = required[4];
            plan->edi = required[5];
            plan->stack_args = static_cast<u8>(
                contract_varargs ? pending.size() : slots);
        };
        plan->live = true;
        set_target_signature();
        if (indirect_caller_cleanup_call(index, *plan) &&
            pending.size() > plan->stack_args) {
            mismatch = true;
            append("caller-cleanup surplus pending not supported");
        }
        if (mismatch) {
            plan->live = false;
            plan->status = IndirectStatus::ManualUnsupported;
            plan->reason = Reason::IndirectTargetArgsMismatch;
            set_target_signature();
            add_target_slot(&mismatch_detail);
            plan->detail = mismatch_detail;
            plan->note = mismatch_detail;
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan->target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan->reason;
            rec.detail = plan->detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            return;
        }
        plan->status = IndirectStatus::AutoInferred;
        plan->reason = Reason::OpUnsupported;
        std::string note_detail;
        add_target_slot(&note_detail);
        plan->note = note_detail;
        plan->detail = note_detail;
        return;
    }

    // Fallback: target Unresolved / NotAttempted (or target index disabled).
    // Shared call-site signature inference (also used by dynamic indirect
    // tail jumps).
    plan->abi_source = TargetAbiSource::CallSiteInfer;
    const CallSiteSignature sig = infer_call_site_signature(
        index, block, pending, pending_lost, false, plan->has_abs_target,
        plan->abs_target);
    plan->ecx = sig.ecx;
    plan->edx = sig.edx;
    plan->stack_args = sig.stack_args;
    if (!sig.ok) {
        plan->live = false;
        plan->status = sig.status;
        plan->reason = sig.reason;
        plan->detail = sig.detail;
        plan->note = sig.detail;
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan->target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = plan->reason;
        rec.detail = sig.detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        return;
    }

    plan->live = true;
    plan->status = IndirectStatus::AutoInferred;
    plan->reason = Reason::OpUnsupported;
}

void Lowerer::analyze_indirect_calls() {
    if (pending_in_.size() != blocks_.size()) {
        indirect_plans_.assign(insns_.size(), IndirectPlan{});
        pending_lost_at_.assign(insns_.size(), false);
        analyze_call_target_definitions();
        return;
    }
    // Target-register must-def depends on call return kinds (including
    // resolved indirect plans), and inference depends on that mask: iterate
    // until the mask is a fixed point. A final bounded pass is fail-closed.
    indirect_plans_.assign(insns_.size(), IndirectPlan{});
    pending_lost_at_.assign(insns_.size(), false);
    analyze_call_target_definitions();
    constexpr std::size_t kMaxTargetDefPasses = 8;
    for (std::size_t target_pass = 0;
         target_pass <= kMaxTargetDefPasses; ++target_pass) {
        if (target_pass == kMaxTargetDefPasses) {
            call_target_def_before_.assign(insns_.size(), 0);
        }
        indirect_plans_.assign(insns_.size(), IndirectPlan{});
        pending_lost_at_.assign(insns_.size(), false);
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        bool lost = b < pending_lost_.size() && pending_lost_[b];
        // Slots at block entry are reliable iff the entry is untainted; every
        // push below appends one more reliable suffix slot and every pop or
        // clear consumes reliable slots from the top.
        std::size_t reliable = lost ? 0 : pending.size();
        const auto consume = [&](std::size_t k) {
            reliable = reliable > k ? reliable - k : 0;
        };
        // Caller-cleanup residual slots created in this block (bottom-to-top).
        // Only direct CleanupOwner::Caller calls produce reactivatable slots;
        // indirect/inferred slots still sit on the guest stack and therefore
        // block reactivation of an older direct slot above them.
        std::vector<CleanupSlot> cleanup;
        std::size_t tentative_top_words = 0;
        const auto reactivate_reuse = [&](std::size_t index) {
            if (index >= states_.size() || states_[index].manual_pre) return;
            const DecodedInsn& insn = insns_[index];
            for (u8 k = 0; k < insn.operand_count; ++k) {
                const Operand& operand = insn.operands[k];
                u8 width = 0;
                if (!esp_relative_pending_write_shape(insn, operand, &width)) {
                    continue;
                }
                const std::size_t off =
                    static_cast<std::size_t>(operand.mem.disp / 4);
                if (off != pending.size()) continue;
                const std::size_t lanes = width == 64 ? 2u : 1u;
                if (cleanup.size() < lanes) continue;
                bool ok = true;
                for (std::size_t q = 0; q < lanes; ++q) {
                    const CleanupSlot& slot =
                        cleanup[cleanup.size() - 1 - q];
                    if (slot.ambiguous || slot.tentative || !slot.direct ||
                        (slot.push_index == kNpos && !slot.esp_slot)) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                cleanup.resize(cleanup.size() - lanes);
                if (lanes == 2) {
                    pending.insert(pending.begin(),
                                   pending_ref_from_reuse(index, 1));
                    pending.insert(pending.begin() + 1,
                                   pending_ref_from_reuse(index, 0));
                } else {
                    pending.insert(pending.begin(),
                                   pending_ref_from_reuse(index, 0));
                }
                reliable = pending.size();
            }
        };
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if (states_[i].structural) {
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    const std::size_t before = pending.size();
                    append_esp_slot_refs(pending, esp_it->second);
                    reliable += pending.size() - before;
                    tentative_top_words = 0;
                } else if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    bool ok = false;
                    if (plain_add_esp_cleanup_delta(insn, &words)) {
                        if (tentative_top_words > 0) {
                            const std::size_t cleanup_first = std::min(
                                {words, tentative_top_words, cleanup.size()});
                            cleanup.resize(cleanup.size() - cleanup_first);
                            tentative_top_words -= cleanup_first;
                            words -= cleanup_first;
                        }
                        const std::size_t take =
                            std::min(words, pending.size());
                        if ((take == 0 ||
                             try_pop_pending_words(pending, take)) &&
                            words - take <= cleanup.size()) {
                            cleanup.resize(cleanup.size() - (words - take));
                            if (pending.empty()) lost = false;
                            consume(take);
                            ok = true;
                        }
                    }
                    if (!ok) {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                        lost = false;
                        reliable = 0;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                    reliable += states_[i].reserve_slots;
                    tentative_top_words = 0;
                }
                continue;
            }
            reactivate_reuse(i);
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                ++reliable;
                tentative_top_words = 0;
                continue;
            }
            if (insn.op == Op::Pop) {
                if (states_[i].manual_pre) {
                    cleanup.clear();
                    tentative_top_words = 0;
                    continue;
                }
                if (!pending.empty()) {
                    pending.pop_back();
                    consume(1);
                    continue;
                }
                if (!cleanup.empty()) {
                    u8 reg = 0xFF;
                    if (is_plain_r32_pop(insn, &reg) && reg <= 2) {
                        const CleanupSlot slot = cleanup.back();
                        const bool concrete =
                            !slot.incoming && !slot.ambiguous &&
                            !slot.tentative &&
                            (slot.push_index != kNpos ||
                             (slot.phi_block != kNpos &&
                              slot.phi_slot != kNpos));
                        if (concrete || register_dead_after(i, reg)) {
                            cleanup.pop_back();
                            if (tentative_top_words > 0) --tentative_top_words;
                        }
                    }
                }
                continue;
            }
            if (insn.op == Op::Call) {
                pending_lost_at_[i] = lost;
                if (insn.branch != BranchKind::Direct) {
                    IndirectPlan plan;
                    infer_indirect_call(i, b, pending, lost, reliable, &plan);
                    indirect_plans_[i] = plan;
                    const IndirectOverride* ov =
                        find_indirect_override(insn.ea);
                    if (ov != nullptr) {
                        std::size_t popped = 0;
                        for (u8 k = 0; k < ov->stack_args && !pending.empty();
                             ++k) {
                            pending.pop_back();
                            ++popped;
                        }
                        consume(popped);
                        tentative_top_words = 0;
                    } else if (plan.live) {
                        const std::size_t take = std::min<std::size_t>(
                            plan.stack_args, pending.size());
                        if (indirect_caller_cleanup_call(i, plan) &&
                            pending.size() == plan.stack_args) {
                            bool ok = true;
                            for (const PendingRef& ref : pending) {
                                if (ref.kind != PendingRef::Kind::Push ||
                                    ref.push_index >= insns_.size() ||
                                    insns_[ref.push_index].op != Op::Push ||
                                    states_[ref.push_index].structural ||
                                    states_[ref.push_index].manual_pre ||
                                    push_width_at(ref.push_index) != 32) {
                                    ok = false;
                                    break;
                                }
                            }
                            if (ok) {
                                for (const PendingRef& ref : pending) {
                                    CleanupSlot slot;
                                    slot.push_index = ref.push_index;
                                    cleanup.push_back(slot);
                                }
                            }
                            tentative_top_words = 0;
                        } else if (plan.live && !plan.has_override &&
                                   plan.status ==
                                       IndirectStatus::AutoInferred &&
                                   plan.abi_source ==
                                       TargetAbiSource::CallSiteInfer) {
                            for (std::size_t k = pending.size() - take;
                                 k < pending.size(); ++k) {
                                CleanupSlot slot;
                                slot.tentative = true;
                                const PendingRef& ref = pending[k];
                                if (ref.kind == PendingRef::Kind::Push &&
                                    ref.push_index < insns_.size() &&
                                    insns_[ref.push_index].op == Op::Push &&
                                    !states_[ref.push_index].structural &&
                                    !states_[ref.push_index].manual_pre &&
                                    push_width_at(ref.push_index) == 32) {
                                    slot.push_index = ref.push_index;
                                } else {
                                    slot.push_index = kNpos;
                                    slot.ambiguous = true;
                                }
                                cleanup.push_back(slot);
                            }
                            tentative_top_words += take;
                        } else {
                            tentative_top_words = 0;
                        }
                        for (std::size_t k = 0; k < take; ++k) {
                            pending.pop_back();
                        }
                        consume(take);
                    } else {
                        pending.clear();
                        cleanup.clear();
                        tentative_top_words = 0;
                        lost = false;
                        reliable = 0;
                    }
                } else {
                    tentative_top_words = 0;
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    const CallGate gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending));
                    const DirectPendingEffect effect =
                        direct_pending_effect(i, gate, pending.size());
                    if (effect == DirectPendingEffect::PopSlots) {
                        if (!try_pop_pending_words(pending, gate.slots)) {
                            pending.clear();
                            cleanup.clear();
                            reliable = 0;
                        } else {
                            consume(gate.slots);
                        }
                    } else if (effect == DirectPendingEffect::ClearAll) {
                        if (direct_caller_cleanup_call(i, pending)) {
                            for (const PendingRef& ref : pending) {
                                CleanupSlot slot;
                                if (ref.kind == PendingRef::Kind::Phi) {
                                    slot.phi_block = ref.block;
                                    slot.phi_slot = ref.slot;
                                } else if (ref.kind ==
                                           PendingRef::Kind::Push) {
                                    slot.push_index = ref.push_index;
                                } else {
                                    slot.esp_slot = true;
                                }
                                slot.direct = true;
                                cleanup.push_back(slot);
                            }
                        } else {
                            cleanup.clear();
                        }
                        pending.clear();
                        reliable = 0;
                    }
                    lost = false;
                }
                continue;
            }
            if (states_[i].manual_pre) {
                cleanup.clear();
            }
            if (insn.op == Op::Jmp) {
                // Record join-tainted pending state at the jmp site too: a
                // tail entry-fill must not treat a truncated pending stack as
                // absent. Internal jumps keep flowing through the block.
                pending_lost_at_[i] = lost;
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;
                }
                pending.clear();
                lost = false;
                reliable = 0;
                continue;
            }
            if (insn.op == Op::Jcc) continue;
            if (insn.op == Op::Ret) {
                lost = false;
                continue;
            }
        }
        }
        if (target_pass == kMaxTargetDefPasses) break;
        const std::vector<u8> used = call_target_def_before_;
        analyze_call_target_definitions();
        if (call_target_def_before_ == used) break;
    }
}

// Task5: classify a non-direct jmp as an indirect tail jump. Only a plain
// 32-bit legacy `jmp r32` (value GPR) or a non-indexed 32-bit memory target
// is eligible. Indexed SIB forms (`FF 24 ...`, switch jump tables) and every
// prefixed / segment-relative / non-32-bit form are rejected here and keep
// the legacy "indirect jump not lowered" manual detail.
bool Lowerer::indirect_tail_jump_shape(const DecodedInsn& insn,
                                       std::string* expr,
                                       std::string* target_kind, bool* has_abs,
                                       guest_ea* abs_ea,
                                       std::string* detail) const {
    *has_abs = false;
    *abs_ea = 0;
    expr->clear();
    *target_kind = "unknown";
    const auto fail = [&](const std::string& text) {
        if (detail != nullptr) *detail = text;
        return false;
    };
    if (insn.op != Op::Jmp || insn.branch == BranchKind::Direct) {
        return fail("not an indirect jump");
    }
    if (insn.operand_count != 1) {
        return fail("indirect tail jump operand count " +
                    std::to_string(insn.operand_count));
    }
    if (insn.legacy_prefix_count != 0 || insn.rep != 0 || insn.lock ||
        insn.seg_override != SegOverride::None ||
        insn.operand_size_override || insn.address_size_override ||
        insn.has_other_prefix ||
        insn.encoding != InstructionEncoding::Legacy ||
        insn.address_width_bits != 32) {
        return fail("indirect tail jump prefix or encoding unsupported");
    }
    const Operand& operand = insn.operands[0];
    if (insn.branch == BranchKind::IndirectMem) {
        if (operand.kind != OperandKind::Mem) {
            return fail("indirect tail jump memory target operand");
        }
        const MemOperand& mem = operand.mem;
        if (mem.has_index) {
            return fail(
                "indexed jump table (switch) not an indirect tail call");
        }
        if (mem.address_width_bits != 32) {
            return fail("indirect tail jump address width " +
                        std::to_string(mem.address_width_bits) + " != 32");
        }
        if (mem.has_base &&
            (mem.base.cls != RegClass::Gpr32 ||
             !is_value_gpr(mem.base.index))) {
            return fail(
                "indirect tail jump memory target base is not a value GPR");
        }
    } else if (insn.branch != BranchKind::IndirectReg) {
        return fail("unsupported indirect branch kind");
    }
    std::string inner_detail;
    if (!indirect_target_ok(insn, expr, target_kind, &inner_detail, has_abs,
                            abs_ea)) {
        return fail(inner_detail);
    }
    if (*has_abs) {
        // Keep the exact expression spelling used by the historical IAT path.
        *expr = "rt::rd32(" + hex_u32(static_cast<u32>(*abs_ea)) + ")";
    }
    return true;
}

bool Lowerer::entry_iat_stack_args_ok(u32 slots, std::string* detail) const {
    const auto fail = [&](const std::string& text) {
        if (detail != nullptr) *detail = text;
        return false;
    };
    if (abi_ == nullptr || !abi_->generated) {
        return fail("entry stack ABI unavailable");
    }
    if (slots == 0) return true;
    if (slots > 16) return fail("entry stack slots > 16");
    bool saw_list = false;
    if (!abi_->stack_offsets.empty()) {
        saw_list = true;
        if (abi_->stack_offsets.size() != slots) {
            return fail("entry stack_offsets count " +
                        std::to_string(abi_->stack_offsets.size()) +
                        " != " + std::to_string(slots));
        }
        for (std::size_t k = 0; k < slots; ++k) {
            if (abi_->stack_offsets[k] != static_cast<u32>(k) * 4u) {
                return fail("entry stack_offsets not contiguous 0,4,...");
            }
        }
    }
    if (!abi_->stack_params.empty()) {
        saw_list = true;
        if (abi_->stack_params.size() != slots) {
            return fail("entry stack_params count " +
                        std::to_string(abi_->stack_params.size()) + " != " +
                        std::to_string(slots));
        }
        std::vector<std::pair<u32, u8>> params;
        params.reserve(abi_->stack_params.size());
        for (const abi::BodyStackArg& arg : abi_->stack_params) {
            params.emplace_back(arg.stack_off, arg.width_bits);
        }
        std::sort(params.begin(), params.end());
        for (std::size_t k = 0; k < params.size(); ++k) {
            if (params[k].first != static_cast<u32>(k) * 4u) {
                return fail("entry stack_params not contiguous 0,4,...");
            }
            if (params[k].second != 32) {
                return fail("entry stack param width " +
                            std::to_string(params[k].second) + " != 32");
            }
        }
    }
    if (!saw_list) return fail("entry stack ABI has no stack parameters");
    return true;
}

u8 Lowerer::push_width_at(std::size_t push_index) const {
    const DecodedInsn& pi = insns_[push_index];
    if (pi.operand_count != 0) return pi.operands[0].width_bits;
    return pi.stack_width_bits;
}

// Task5: generalized indirect tail-jump analysis. Runs after
// analyze_indirect_calls() and before compute_push_usage() (the pending
// materialization accounting for live plans lives there). The pending/lost
// block simulation below is the historical IAT-tail-jump simulation with the
// candidate test generalized from `FF 25 abs` to every recognized indirect
// jmp form.
void Lowerer::analyze_indirect_tail_jumps() {
    tail_jump_plans_.assign(insns_.size(), IndirectTailJumpPlan{});
    if (pending_in_.size() != blocks_.size()) return;
    // A tail jump after a stack-pointer adjustment is semantically unsafe for
    // direct typed resolve_fn lowering unless the adjustment is a verified
    // standard epilogue restore (leave / mov esp,ebp / epilogue pop), which
    // restores the entry stack before the jump. Any other add/sub esp,leave,
    // mov esp,ebp, ... before the jmp fails closed.
    const auto standard_epilogue_restore = [&](std::size_t k) {
        if (k >= states_.size() || k >= insns_.size()) return false;
        if (!states_[k].clears_pending || !states_[k].structural) return false;
        if (!frame_recognized()) return false;
        const abi::BodyFrameKind frame = in_.facts->frame;
        if (frame != abi::BodyFrameKind::StandardEbp &&
            frame != abi::BodyFrameKind::EhEbp) {
            return false;
        }
        const DecodedInsn& previous = insns_[k];
        return previous.op == Op::Leave || previous.op == Op::Pop ||
               is_mov_esp_ebp(previous) || is_lea_esp_ebp_neg(previous);
    };
    std::vector<bool> unverified_sp_before(insns_.size() + 1, false);
    for (std::size_t k = 0; k < insns_.size(); ++k) {
        unverified_sp_before[k + 1] =
            unverified_sp_before[k] ||
            (states_[k].clears_pending && !standard_epilogue_restore(k));
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        std::vector<PendingRef> pending = pending_in_[b];
        bool lost = b < pending_lost_.size() && pending_lost_[b];
        for (std::size_t i = blocks_[b].begin; i < blocks_[b].end; ++i) {
            const DecodedInsn& insn = insns_[i];
            if (states_[i].structural) {
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    append_esp_slot_refs(pending, esp_it->second);
                } else if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (plain_add_esp_cleanup_delta(insn, &words) &&
                        try_pop_pending_words(pending, words)) {
                        if (pending.empty()) lost = false;
                    } else {
                        pending.clear();
                        lost = false;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    append_reserve_refs(pending, i);
                }
                continue;
            }
            if (insn.op == Op::Push) {
                pending.push_back(pending_ref_from_push(i));
                continue;
            }
            if (insn.op == Op::Pop) {
                if (states_[i].manual_pre) continue;
                if (!pending.empty()) pending.pop_back();
                continue;
            }
            if (insn.op == Op::Call) {
                if (insn.branch != BranchKind::Direct) {
                    const IndirectPlan call_plan =
                        i < indirect_plans_.size() ? indirect_plans_[i]
                                                   : IndirectPlan{};
                    const IndirectOverride* ov =
                        find_indirect_override(insn.ea);
                    if (ov != nullptr) {
                        for (u8 k = 0; k < ov->stack_args && !pending.empty();
                             ++k) {
                            pending.pop_back();
                        }
                    } else if (call_plan.live) {
                        const std::size_t take = std::min<std::size_t>(
                            call_plan.stack_args, pending.size());
                        for (std::size_t k = 0; k < take; ++k) {
                            pending.pop_back();
                        }
                    } else {
                        pending.clear();
                        lost = false;
                    }
                } else {
                    const guest_ea target =
                        insn.branch_target ? *insn.branch_target : 0;
                    const CallGate gate = evaluate_call_gate(
                        i, target, pending.size(),
                        pending_ref_all_32(pending));
                    const DirectPendingEffect effect =
                        direct_pending_effect(i, gate, pending.size());
                    if (effect == DirectPendingEffect::PopSlots) {
                        if (!try_pop_pending_words(pending, gate.slots)) {
                            pending.clear();
                        }
                    } else if (effect == DirectPendingEffect::ClearAll) {
                        pending.clear();
                    }
                    lost = false;
                }
                continue;
            }
            if (insn.op == Op::Jmp) {
                if (insn.branch == BranchKind::Direct && insn.branch_target &&
                    block_for_start(*insn.branch_target) != kNpos) {
                    continue;
                }
                if (i < switch_plans_.size() && switch_plans_[i].valid) {
                    // Recognized switch: an internal multi-successor branch,
                    // never an indirect tail jump. Keep pending intact for
                    // propagation along the switch's CFG edges.
                    continue;
                }
                std::string target_expr;
                std::string target_kind;
                std::string shape_detail;
                bool has_abs = false;
                guest_ea abs_ea = 0;
                if (!indirect_tail_jump_shape(insn, &target_expr, &target_kind,
                                              &has_abs, &abs_ea,
                                              &shape_detail)) {
                    // Not a recognized form (indexed switch table, prefixed,
                    // non-32-bit, ...): keep the legacy manual detail.
                    if (insn.branch != BranchKind::Direct &&
                        shape_detail.find("indexed") != std::string::npos) {
                        IndirectTailJumpPlan rejected;
                        rejected.detail = shape_detail;
                        tail_jump_plans_[i] = rejected;
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                IndirectTailJumpPlan plan;
                plan.recognized = true;
                plan.target_expr = target_expr;
                plan.target_kind = target_kind;
                plan.has_abs_slot = has_abs;
                plan.slot = abs_ea;
                plan.target_ea = has_abs ? abs_ea : 0;
                plan.reason = Reason::IndirectJump;
                plan.status = IndirectStatus::ManualUnsupported;
                TargetResolutionInfo target_info;
                if (i < target_resolutions_.size()) {
                    target_info = target_resolutions_[i];
                }
                plan.target_resolution = target_info.resolution;
                plan.resolved_ea = target_info.resolved_ea;
                plan.target_identity = target_info.token;
                plan.target_detail = target_info.detail;
                if (!has_abs && target_info.resolved_ea != 0) {
                    plan.target_ea = target_info.resolved_ea;
                }
                const bool target_is_reg = target_kind == "reg";
                u8 target_reg = 255;
                if (target_is_reg) {
                    target_reg = insn.operands[0].reg.index;
                }
                const auto finish_manual = [&](const std::string& text) {
                    plan.live = false;
                    plan.consumes_pending = false;
                    plan.uses_entry_stack = false;
                    plan.detail = text;
                    if (plan.note.empty()) plan.note = text;
                    tail_jump_plans_[i] = plan;
                };
                const auto caller_declares = [&](u8 reg) -> bool {
                    if (!have_abi_ || abi_ == nullptr) return false;
                    switch (reg) {
                        case 0: return abi_->eax;
                        case 1: return abi_->ecx;
                        case 2: return abi_->edx;
                        case 3: return abi_->ebx;
                        case 6: return abi_->esi;
                        case 7: return abi_->edi;
                        default: return false;
                    }
                };
                // A register parameter is usable only when the caller ABI
                // declares it (the wrapper has that parameter) or a visible
                // full 32-bit definition precedes the jmp in this block. The
                // jmp r32 target register is never an argument by itself.
                const auto reg_available = [&](u8 reg) -> bool {
                    if (!is_value_gpr(reg)) return false;
                    if (target_is_reg && reg == target_reg) return false;
                    if (caller_declares(reg)) return true;
                    return register_defined_in_block(i, reg);
                };
                const auto override_selects = [&](const IndirectOverride& ov,
                                                  u8 reg) -> bool {
                    switch (reg) {
                        case 0: return ov.eax;
                        case 1: return ov.ecx;
                        case 2: return ov.edx;
                        case 3: return ov.ebx;
                        case 6: return ov.esi;
                        case 7: return ov.edi;
                        default: return false;
                    }
                };
                // Shared stack-argument window validation: exact pending
                // count/width, or the entry-stack window after an ESP-return
                // proof. Returns false after recording the manual detail.
                const auto prepare_stack = [&]() -> bool {
                    if (lost) {
                        finish_manual("pending lost after join");
                        return false;
                    }
                    if (!pending.empty()) {
                        if (pending.size() != plan.stack_args) {
                            finish_manual(
                                "pending stack args " +
                                std::to_string(pending.size()) +
                                " != tail jmp stack args " +
                                std::to_string(plan.stack_args));
                            return false;
                        }
                        for (const PendingRef& p : pending) {
                            const u8 w = pending_width(p);
                            if (w != 32) {
                                finish_manual("pending push @" +
                                              hex_ea(pending_origin_ea(p)) +
                                              " width " +
                                              std::to_string(w) + " != 32");
                                return false;
                            }
                        }
                        plan.consumes_pending = plan.stack_args > 0;
                        return true;
                    }
                    if (plan.stack_args == 0) return true;
                    if (i != entry_index_) {
                        bool stack_neutral_prefix = (i > entry_index_);
                        std::size_t lo = entry_index_;
                        std::size_t hi = i;
                        bool allow_ebp = true;
                        if (stack_neutral_prefix && hi - lo >= 3 &&
                            insns_[lo].op == Op::Push &&
                            insns_[lo].operand_count == 1 &&
                            insns_[lo].operands[0].kind == OperandKind::Reg &&
                            insns_[lo].operands[0].reg.cls == RegClass::Gpr32 &&
                            insns_[lo].operands[0].reg.index == 5 &&
                            insns_[lo + 1].op == Op::Mov &&
                            insns_[lo + 1].operand_count == 2 &&
                            insns_[lo + 1].operands[0].kind == OperandKind::Reg &&
                            insns_[lo + 1].operands[0].reg.cls == RegClass::Gpr32 &&
                            insns_[lo + 1].operands[0].reg.index == 5 &&
                            insns_[lo + 1].operands[1].kind == OperandKind::Reg &&
                            insns_[lo + 1].operands[1].reg.cls == RegClass::Gpr32 &&
                            insns_[lo + 1].operands[1].reg.index == 4 &&
                            insns_[hi - 1].op == Op::Pop &&
                            insns_[hi - 1].operand_count == 1 &&
                            insns_[hi - 1].operands[0].kind == OperandKind::Reg &&
                            insns_[hi - 1].operands[0].reg.cls == RegClass::Gpr32 &&
                            insns_[hi - 1].operands[0].reg.index == 5) {
                            lo += 2;
                            hi -= 1;
                            allow_ebp = false;
                        }
                        for (std::size_t k = lo;
                             stack_neutral_prefix && k < hi; ++k) {
                            const DecodedInsn& p = insns_[k];
                            if (p.op != Op::Mov ||
                                p.operands.empty() ||
                                p.operands[0].kind != OperandKind::Reg ||
                                p.operands[0].reg.cls != RegClass::Gpr32 ||
                                p.operands[0].reg.index == 4 ||
                                (!allow_ebp && p.operands[0].reg.index == 5)) {
                                stack_neutral_prefix = false;
                            }
                        }
                        if (!stack_neutral_prefix) {
                            finish_manual(
                                "no pending stack args for tail jmp stack args " +
                                std::to_string(plan.stack_args));
                            return false;
                        }
                    }
                    if (!(i < esp_delta_known_.size() &&
                          esp_delta_known_[i] &&
                          esp_delta_before_[i] == 0)) {
                        finish_manual(
                            "entry stack args require esp at entry value");
                        return false;
                    }
                    std::string stack_detail;
                    if (!entry_iat_stack_args_ok(plan.stack_args,
                                                 &stack_detail)) {
                        finish_manual(stack_detail);
                        return false;
                    }
                    plan.uses_entry_stack = true;
                    return true;
                };

                const IndirectOverride* ov = find_indirect_override(insn.ea);
                if (ov != nullptr) {
                    plan.has_override = true;
                    plan.ecx = ov->ecx;
                    plan.edx = ov->edx;
                    plan.eax = ov->eax;
                    plan.ebx = ov->ebx;
                    plan.esi = ov->esi;
                    plan.edi = ov->edi;
                    plan.stack_args = ov->stack_args;
                    plan.note = ov->note;
                    plan.abi_source = TargetAbiSource::Override;
                    std::string err;
                    if (target_is_reg && override_selects(*ov, target_reg)) {
                        err = "override selects target register " +
                              std::string(reg_name(target_reg)) +
                              " as argument";
                    }
                    // A static Import site's slot holds the real imported
                    // function pointer, not a materialized resolve_fn handle
                    // (dynamic shim / COM token / guest entry). An override
                    // there would emit a resolve_fn call that must abort at
                    // runtime, so the override is rejected fail-closed.
                    if (err.empty() &&
                        plan.target_resolution == TargetResolution::Import) {
                        err =
                            "override on static import tail jmp site is not supported";
                    }
                    if (err.empty() && ov->stack_args > 16) {
                        err = "override stack_args " +
                              std::to_string(ov->stack_args) + " > 16";
                    }
                    if (err.empty()) {
                        int regs = (ov->ecx ? 1 : 0) + (ov->edx ? 1 : 0) +
                                   (ov->eax ? 1 : 0) + (ov->ebx ? 1 : 0) +
                                   (ov->esi ? 1 : 0) + (ov->edi ? 1 : 0);
                        if (regs + static_cast<int>(ov->stack_args) > 28) {
                            err = "override signature has more than 28 arguments";
                        }
                    }
                    if (err.empty()) {
                        static constexpr std::array<u8, 6> kRegs = {
                            1, 2, 0, 3, 6, 7};
                        for (const u8 reg : kRegs) {
                            if (!override_selects(*ov, reg)) continue;
                            if (!reg_available(reg)) {
                                err = std::string(
                                          "override selects unavailable register ") +
                                      reg_name(reg);
                                break;
                            }
                        }
                    }
                    if (err.empty()) {
                        const abi::ReturnKind caller_kind =
                            effective_return_kind(caller_return_kind());
                        if (caller_kind != abi::ReturnKind::U32) {
                            finish_manual(
                                "override tail jmp requires u32 caller return kind");
                        } else if (unverified_sp_before[i]) {
                            finish_manual(
                                "stack pointer adjusted before tail jmp");
                        } else if (!prepare_stack()) {
                            // prepare_stack already recorded the manual plan.
                        } else {
                            plan.return_kind = abi::ReturnKind::U32;
                            plan.live = true;
                            plan.status = IndirectStatus::AutoOverride;
                            plan.reason = Reason::OpUnsupported;
                            plan.detail.clear();
                            tail_jump_plans_[i] = plan;
                        }
                    } else {
                        finish_manual(err);
                        plan.note =
                            ov->note.empty() ? err : ov->note + "; " + err;
                        tail_jump_plans_[i] = plan;
                        result_.override_errors.push_back(
                            "override @" + hex_ea(insn.ea) + ": " + err);
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }

                // Priority 2: statically resolvable target (import contract
                // or generated group ABI).
                if (in_.target_index == nullptr && plan.has_abs_slot) {
                    // contracts='-' compatibility: an absolute FF 25 target
                    // keeps the historical missing-contract detail. Dynamic
                    // register/memory targets fall through to call-site
                    // signature inference below (no static resolution exists
                    // without the target index).
                    finish_manual("import contracts not provided");
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution ==
                    TargetResolution::MultipleCandidates) {
                    finish_manual("target value has multiple candidates");
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution == TargetResolution::Import) {
                    const guest_ea import_slot = target_info.resolved_ea;
                    const EmitImportContract* contract =
                        find_import_contract(import_slot);
                    if (contract == nullptr) {
                        finish_manual(
                            "import contract not provided for slot " +
                            hex_ea(import_slot));
                    } else if (contract->is_cdecl_varargs) {
                        finish_manual("cdecl varargs tail jmp not supported");
                    } else {
                        u32 slots = 0;
                        std::string abi_detail;
                        if (!target_import_abi_usable(*contract, &slots,
                                                      &abi_detail)) {
                            finish_manual(
                                abi_detail.empty()
                                    ? std::string("target ABI unavailable")
                                    : "target ABI unavailable: " + abi_detail);
                        } else if (target_abs_slot_written(import_slot)) {
                            finish_manual("absolute slot written in function");
                        } else if (unverified_sp_before[i]) {
                            finish_manual(
                                "stack pointer adjusted before tail jmp");
                        } else {
                            plan.stack_args = static_cast<u8>(slots);
                            plan.return_kind = abi::ReturnKind::U32;
                            plan.target_abi_usable = true;
                            plan.abi_source = TargetAbiSource::ImportContract;
                            if (!prepare_stack()) {
                                // prepare_stack recorded the manual plan.
                            } else if (effective_return_kind(
                                           caller_return_kind()) !=
                                       abi::ReturnKind::U32) {
                                finish_manual(
                                    "tail call return kind mismatch: caller=" +
                                    std::string(abi::return_kind_name(
                                        effective_return_kind(
                                            caller_return_kind()))) +
                                    " callee=u32");
                            } else {
                                plan.live = true;
                                plan.status = IndirectStatus::AutoInferred;
                                plan.reason = Reason::OpUnsupported;
                                plan.detail.clear();
                                if (plan.note.empty()) {
                                    plan.note = plan.target_identity;
                                }
                                tail_jump_plans_[i] = plan;
                            }
                        }
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                if (plan.target_resolution ==
                    TargetResolution::GroupFunction) {
                    u32 slots = 0;
                    bool required[6] = {false, false, false,
                                        false, false, false};
                    std::string abi_detail;
                    if (!target_group_abi_usable(target_info.resolved_ea,
                                                 &slots, required,
                                                 &abi_detail)) {
                        finish_manual(abi_detail.empty()
                                          ? std::string("target ABI unavailable")
                                          : abi_detail);
                    } else if (unverified_sp_before[i]) {
                        finish_manual(
                            "stack pointer adjusted before tail jmp");
                    } else if (group_abi_st0(target_info.resolved_ea)) {
                        finish_manual(
                            "target requires a hidden st0 argument; indirect st0 tail jmps are unsupported");
                    } else if (abi_ != nullptr &&
                               resolution_st0_inputs(*abi_) != 0) {
                        finish_manual(
                            "caller has a hidden st0 argument; indirect st0 tail jmps are unsupported");
                    } else {
                        const TargetInfo target =
                            resolve_target(target_info.resolved_ea);
                        if (target.abi == nullptr) {
                            finish_manual(
                                "target ABI unavailable: no ABI resolution");
                        } else {
                            plan.eax = required[0];
                            plan.ecx = required[1];
                            plan.edx = required[2];
                            plan.ebx = required[3];
                            plan.esi = required[4];
                            plan.edi = required[5];
                            plan.stack_args = static_cast<u8>(slots);
                            plan.target_abi_usable = true;
                            plan.abi_source = TargetAbiSource::GroupAbi;
                            static constexpr std::array<u8, 6> kRegs = {
                                1, 2, 0, 3, 6, 7};
                            std::string reg_err;
                            for (const u8 reg : kRegs) {
                                bool needs = false;
                                switch (reg) {
                                    case 0: needs = required[0]; break;
                                    case 1: needs = required[1]; break;
                                    case 2: needs = required[2]; break;
                                    case 3: needs = required[3]; break;
                                    case 6: needs = required[4]; break;
                                    case 7: needs = required[5]; break;
                                    default: break;
                                }
                                if (!needs) continue;
                                if (reg_available(reg)) continue;
                                reg_err =
                                    std::string("target requires ") +
                                    reg_name(reg) +
                                    (target_is_reg && reg == target_reg
                                         ? " (target register)"
                                         : " (unavailable)");
                                break;
                            }
                            const abi::ReturnKind callee_kind =
                                effective_return_kind(
                                    target.abi->return_kind);
                            const abi::ReturnKind caller_kind =
                                effective_return_kind(caller_return_kind());
                            if (!reg_err.empty()) {
                                finish_manual(reg_err);
                            } else if (callee_kind != caller_kind) {
                                finish_manual(
                                    "tail call return kind mismatch: caller=" +
                                    std::string(abi::return_kind_name(
                                        caller_kind)) +
                                    " callee=" +
                                    std::string(abi::return_kind_name(
                                        callee_kind)));
                            } else if (!prepare_stack()) {
                                // prepare_stack recorded the manual plan.
                            } else {
                                plan.return_kind = callee_kind;
                                plan.live = true;
                                plan.status = IndirectStatus::AutoInferred;
                                plan.reason = Reason::OpUnsupported;
                                plan.detail.clear();
                                if (plan.note.empty()) {
                                    plan.note = plan.target_identity;
                                }
                                tail_jump_plans_[i] = plan;
                            }
                        }
                    }
                    pending.clear();
                    lost = false;
                    continue;
                }
                // Priority 3: shared call-site signature inference for
                // unresolved dynamic targets (the same rules as unresolved
                // indirect calls). Absolute memory slots keep the historical
                // IAT diagnostics: an import slot holds a real shim pointer
                // that must not be fed to resolve_fn as a handle.
                if (!plan.has_abs_slot) {
                    const CallSiteSignature sig =
                        infer_call_site_signature(i, b, pending, lost, true,
                                                  false, 0);
                    plan.ecx = sig.ecx;
                    plan.edx = sig.edx;
                    plan.stack_args = sig.stack_args;
                    if (!sig.ok) {
                        finish_manual(sig.detail);
                        plan.status = sig.status;
                        tail_jump_plans_[i] = plan;
                    } else if (unverified_sp_before[i]) {
                        finish_manual(
                            "stack pointer adjusted before tail jmp");
                    } else if (!prepare_stack()) {
                        // prepare_stack recorded the manual plan.
                    } else {
                        plan.abi_source = TargetAbiSource::CallSiteInfer;
                        plan.return_kind =
                            effective_return_kind(caller_return_kind());
                        plan.live = true;
                        plan.status = IndirectStatus::AutoInferred;
                        plan.reason = Reason::OpUnsupported;
                        plan.detail.clear();
                        tail_jump_plans_[i] = plan;
                    }
                } else if (find_import_contract(plan.slot) == nullptr &&
                           target_info.detail.find("written") ==
                               std::string::npos) {
                    finish_manual("import contract not provided for slot " +
                                  hex_ea(plan.slot));
                } else if (!target_info.detail.empty()) {
                    finish_manual(
                        "target unresolved (" + target_info.detail +
                        "); no signature override for indirect tail jmp");
                } else {
                    finish_manual(
                        "target unresolved and no signature override for indirect tail jmp");
                }
                pending.clear();
                lost = false;
                continue;
            }
            if (insn.op == Op::Jcc) continue;
            if (insn.op == Op::Ret) {
                lost = false;
                continue;
            }
        }
    }
}

CallGate Lowerer::evaluate_call_gate(std::size_t index, guest_ea target,
                                     std::size_t pending_count,
                                     bool pending_all_32,
                                     std::size_t non_save_count) const {
    CallGate gate;
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Call && insn.branch != BranchKind::Direct) {
        gate.kind = CallGate::Kind::Gated;
        gate.reason = Reason::IndirectCall;
        gate.detail = "indirect call not lowered";
        return gate;
    }
    if (target == 0) {
        gate.kind = CallGate::Kind::Gated;
        gate.reason = Reason::UnknownTarget;
        gate.detail = "direct call has no target";
        return gate;
    }
    const TargetInfo info = resolve_target(target);
    gate.target = info;
    if (info.kind == TargetKind::Import) {
        gate.kind = CallGate::Kind::LiveImport;
        return gate;
    }
    if (info.kind == TargetKind::Typed && info.abi != nullptr) {
        gate.slots = callee_stack_slots(*info.abi);
        if (!call_gate_reliable(*info.abi)) {
            gate.kind = CallGate::Kind::Gated;
            gate.reason = Reason::CalleeAbiUnsupported;
            std::string detail = "callee signature unreliable";
            const std::string blocking = blocking_unknown_reasons(*info.abi);
            if (!blocking.empty()) {
                detail += " unknown_reasons=" + blocking;
            }
            if (info.abi->width_unconfirmed) detail += " width_unconfirmed";
            if (info.abi->type_unconfirmed) detail += " type_unconfirmed";
            if (!info.abi->unsupported_reason.empty()) {
                detail += " unsupported_reason=" + info.abi->unsupported_reason;
            }
            gate.detail = detail;
            return gate;
        }
        const std::vector<u32> offsets = callee_stack_offsets(*info.abi);
        bool contiguous = offsets.size() == gate.slots;
        if (contiguous) {
            for (std::size_t k = 0; k < offsets.size(); ++k) {
                if (offsets[k] != static_cast<u32>(k) * 4u) {
                    contiguous = false;
                    break;
                }
            }
        }
        if (!contiguous) {
            gate.kind = CallGate::Kind::Gated;
            gate.reason = Reason::CallArgsMismatch;
            std::string detail = "sparse stack offsets [";
            for (std::size_t k = 0; k < offsets.size(); ++k) {
                if (k != 0) detail += ",";
                detail += std::to_string(offsets[k]);
            }
            detail += "] (declared slots " + std::to_string(gate.slots) +
                      ", pending " + std::to_string(pending_count) + ")";
            gate.detail = detail;
            return gate;
        }
        const std::size_t effective_pending =
            (non_save_count != kNpos && non_save_count < pending_count &&
             gate.slots <= non_save_count)
                ? non_save_count
                : pending_count;
        if (effective_pending < gate.slots) {
            // Verified variadic minimum fixed arity: the trailing declared
            // slots are the address-taken variadic home slot(s); a caller may
            // omit them while it still supplies the fixed prefix. Only the
            // Caller-cleanup ret-imm-0 shape is eligible, and only when the
            // pending stack is not tainted by a join (a truncated pending
            // stack must stay fail-closed instead of being zero-filled).
            const u32 min_fixed = info.abi->varargs_min_fixed_slots;
            const bool varargs_prefix =
                min_fixed != 0 && min_fixed < gate.slots &&
                effective_pending >= min_fixed &&
                info.abi->cleanup == abi::CleanupOwner::Caller &&
                info.abi->ret_imm_bytes == 0 && info.abi->ret_imm_unique &&
                !info.abi->no_ret && !info.abi->st0 &&
                info.abi->st0_inputs == 0 &&
                index < pending_lost_at_.size() && !pending_lost_at_[index];
            if (!varargs_prefix) {
                gate.kind = CallGate::Kind::Gated;
                gate.reason = Reason::CallArgsMismatch;
                gate.detail = "pending stack args " +
                              std::to_string(effective_pending) +
                              " != declared slots " +
                              std::to_string(gate.slots);
                gate.missing_stack_only = true;
                return gate;
            }
        }
        if (effective_pending > gate.slots) {
            const bool direct_call =
                insn.op == Op::Call && insn.branch == BranchKind::Direct;
            // A Double-returning callee may also take surplus outer pending
            // slots: the x87 result is orthogonal to the integer stack effect
            // (Caller cleanup keeps outer slots, Callee cleanup pops only its
            // own declared slots).
            const bool kind_ok =
                !info.abi->st0 ||
                (gate.slots == 0 && typed_surplus_abi_ok(*info.abi, 0));
            if (!direct_call || !pending_all_32 ||
                effective_pending > 256 || !kind_ok ||
                !typed_surplus_abi_ok(*info.abi, gate.slots)) {
                gate.kind = CallGate::Kind::Gated;
                gate.reason = Reason::CallArgsMismatch;
                gate.detail = "pending stack args " +
                              std::to_string(effective_pending) +
                              " > declared slots " +
                              std::to_string(gate.slots) +
                              " (surplus not allowed)";
                return gate;
            }
        }
        gate.kind = CallGate::Kind::LiveTyped;
        return gate;
    }
    gate.kind = CallGate::Kind::Gated;
    gate.reason = info.kind == TargetKind::Unsupported
                      ? (info.reason == Reason::OpUnsupported
                             ? Reason::CalleeAbiUnsupported
                             : info.reason)
                      : Reason::UnknownTarget;
    gate.detail = info.detail;
    if (info.abi != nullptr) gate.slots = callee_stack_slots(*info.abi);
    return gate;
}

DirectPendingEffect Lowerer::direct_pending_effect(
    std::size_t index, const CallGate& gate,
    std::size_t pending_count) const {
    if (index >= states_.size() || index >= insns_.size()) {
        return DirectPendingEffect::ClearAll;
    }
    if (states_[index].manual_pre) return DirectPendingEffect::ClearAll;
    if (insns_[index].op != Op::Call) return DirectPendingEffect::ClearAll;
    if (gate.kind != CallGate::Kind::LiveTyped ||
        gate.target.abi == nullptr) {
        return DirectPendingEffect::ClearAll;
    }
    const abi::BodyAbiResolution& abi = *gate.target.abi;
    if (abi.cleanup == abi::CleanupOwner::Callee) {
        // A zero-slot callee cleans up nothing: retaining the pending stack
        // is a no-op (Popping 0 words fails and would clear outer pushes).
        if (gate.slots == 0) return DirectPendingEffect::KeepAll;
        return DirectPendingEffect::PopSlots;
    }
    if (abi.cleanup == abi::CleanupOwner::Caller) {
        if (pending_count > gate.slots) {
            return DirectPendingEffect::KeepAll;
        }
        return DirectPendingEffect::ClearAll;
    }
    return DirectPendingEffect::ClearAll;
}

void Lowerer::emit_pending_merge_edge(std::size_t from, std::size_t to,
                                      std::string& code,
                                      const std::string& indent) {
    if (to >= pending_merge_join_.size() || !pending_merge_join_[to]) return;
    // An unreachable block's emitted goto is dead code, not a real CFG edge:
    // it must not turn a live merge join into a manual spot.
    if (from < blocks_.size() &&
        (!blocks_[from].reachable || is_noreturn_block_end(from))) {
        return;
    }
    const std::size_t n = pending_merge_arity_[to];
    bool ready = pending_.size() == n;
    if (ready) {
        for (std::size_t i = 0; i < n; ++i) {
            if (pending_[i].value.empty()) {
                ready = false;
                break;
            }
        }
    }
    if (!ready) {
        // Fail closed: never emit a bare assignment of an unmaterialized slot.
        const guest_ea at_ea =
            from < blocks_.size() && blocks_[from].end > blocks_[from].begin
                ? insns_[blocks_[from].end - 1].ea
                : 0;
        const std::string detail =
            "pending merge edge cannot materialize slot";
        std::set<std::size_t> seen_origins;
        bool emitted_trap = false;
        for (const PendingEntry& entry : pending_) {
            for (const std::size_t origin : entry.origins) {
                if (!seen_origins.insert(origin).second) continue;
                const PendingEntry src = pending_from_index(origin);
                add_spot(src.push_ea, src.length, src.mnemonic,
                         Reason::PushCrossBlock, detail + " @" + hex_ea(at_ea),
                         src.op_class, src.form, "placeholder");
                emit_manual_marker(code, src.push_ea, src.mnemonic,
                                   Reason::PushCrossBlock);
                mark_primary(src.push_ea);
                emit_manual_trap(code, src.push_ea, src.mnemonic,
                                 Reason::PushCrossBlock);
                emitted_trap = true;
            }
        }
        if (!emitted_trap) {
            const std::size_t last_index =
                from < blocks_.size() && blocks_[from].end > blocks_[from].begin
                    ? blocks_[from].end - 1
                    : kNpos;
            const std::string mnemonic =
                last_index != kNpos ? insns_[last_index].mnemonic
                                    : std::string("-");
            const u8 length =
                last_index != kNpos ? insns_[last_index].length : 0;
            add_spot(at_ea, length, mnemonic, Reason::PushCrossBlock, detail,
                     "gp", "edge", "placeholder");
            emit_manual_marker(code, at_ea, mnemonic, Reason::PushCrossBlock);
            if (last_index != kNpos) mark_primary(at_ea);
            emit_manual_trap(code, at_ea, mnemonic, Reason::PushCrossBlock);
        }
        // Do not clear the shared pending_ state: a failing edge (for example
        // the true branch of a jcc) must not change the other branch's state.
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        code += indent + pending_phi_name(blocks_[to].start, i) + " = " +
                pending_[i].value + ";\n";
    }
}

void Lowerer::clear_pending_with_spots(guest_ea at_ea,
                                       const std::string& detail,
                                       std::string& code) {
    std::set<std::size_t> seen_origins;
    for (const PendingEntry& entry : pending_) {
        if (entry.is_addr_slot) continue;
        for (const std::size_t origin : entry.origins) {
            if (!seen_origins.insert(origin).second) continue;
            const PendingEntry src = pending_from_index(origin);
            add_spot(src.push_ea, src.length, src.mnemonic,
                     Reason::PushCrossBlock, detail + " @" + hex_ea(at_ea),
                     src.op_class, src.form, "placeholder");
            emit_manual_marker(code, src.push_ea, src.mnemonic,
                               Reason::PushCrossBlock);
            mark_primary(src.push_ea);
            emit_manual_trap(code, src.push_ea, src.mnemonic,
                             Reason::PushCrossBlock);
        }
    }
    pending_.clear();
}

std::vector<std::string> Lowerer::live_typed_arguments(
    const abi::BodyAbiResolution& abi, std::string* va_setup) {
    std::vector<std::string> args;
    const auto add_reg = [&](bool present, const char* name) {
        if (present) args.push_back(name);
    };
    add_reg(abi.ecx, "ecx");
    add_reg(abi.edx, "edx");
    add_reg(abi.eax, "eax");
    add_reg(abi.ebx, "ebx");
    add_reg(abi.esi, "esi");
    add_reg(abi.edi, "edi");
    std::vector<abi::BodyStackArg> params = abi.stack_params;
    if (params.empty()) {
        for (const u32 offset : abi.stack_offsets) {
            abi::BodyStackArg param;
            param.stack_off = offset;
            param.width_bits = 32;
            params.push_back(param);
        }
    }
    std::sort(params.begin(), params.end(),
              [](const abi::BodyStackArg& a, const abi::BodyStackArg& b) {
                  return a.stack_off < b.stack_off;
              });
    params.erase(
        std::unique(params.begin(), params.end(),
                    [](const abi::BodyStackArg& a,
                       const abi::BodyStackArg& b) {
                        return a.stack_off == b.stack_off;
                    }),
        params.end());
    const std::size_t n = pending_.size();
    const u32 min_fixed = abi.varargs_min_fixed_slots;
    for (const abi::BodyStackArg& param : params) {
        const u32 k = param.stack_off / 4u;
        const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
        if (width == 64 && !param.width_unconfirmed) {
            if (k + 1 < n) {
                const std::string low =
                    pending_entry_value_expr(pending_[n - 1 - k]);
                const std::string high =
                    pending_entry_value_expr(pending_[n - 1 - (k + 1)]);
                args.push_back(
                    "((static_cast<std::uint64_t>(" + high + ") << 32) | "
                    "static_cast<std::uint64_t>(" + low + "))");
            } else if (min_fixed != 0 && k >= min_fixed) {
                args.push_back("0x0000000000000000ull");
            } else {
                args.push_back(std::string());
            }
            continue;
        }
        if (min_fixed != 0 && k == min_fixed) {
            if (n > min_fixed) {
                std::string elems;
                bool all_present = true;
                for (std::size_t vi = min_fixed; vi < n; ++vi) {
                    const std::string expr =
                        pending_entry_value_expr(pending_[n - 1 - vi]);
                    if (expr.empty()) {
                        all_present = false;
                        break;
                    }
                    if (!elems.empty()) elems += ", ";
                    elems += expr;
                }
                if (!all_present) {
                    args.push_back(std::string());
                    continue;
                }
                const std::string va_name =
                    "va_args_" + std::to_string(va_args_counter_++);
                if (va_setup != nullptr) {
                    *va_setup += kIndent + "alignas(16) std::uint32_t " +
                                 va_name + "[" +
                                 std::to_string(n - min_fixed) + "] = { " +
                                 elems + " };\n";
                }
                args.push_back("rt::addr32(" + va_name + ")");
            } else {
                args.push_back("0x00000000u");
            }
            continue;
        }
        if (k < n) {
            args.push_back(pending_entry_value_expr(pending_[n - 1 - k]));
        } else if (min_fixed != 0 && k >= min_fixed) {
            // A variadic call may omit its trailing home slot(s): the callee
            // body keeps the declared parameter, so pass a zero placeholder.
            // (The gate only admits this when pending >= min_fixed and the
            // pending stack is not join-tainted.)
            args.push_back("0x00000000u");
        } else {
            args.push_back(std::string());
        }
    }
    return args;
}

void Lowerer::record_gate_diagnostics(const TargetInfo& target,
                                      guest_ea site_ea, u8 site_length,
                                      const std::string& mnemonic,
                                      std::string& code) {
    if (target.abi == nullptr) return;
    const std::vector<u32> offsets = callee_stack_offsets(*target.abi);
    const u32 slots = callee_stack_slots(*target.abi);
    const std::size_t n = pending_.size();
    for (const u32 offset : offsets) {
        const u32 k = offset / 4u;
        if (k >= n) {
            add_spot(site_ea, site_length, mnemonic, Reason::CallArgMissing,
                     "missing stack argument at offset " +
                         std::to_string(offset) + " for call @" +
                         hex_ea(site_ea),
                     "gp", "call", "placeholder");
            emit_manual_marker(code, site_ea, mnemonic,
                               Reason::CallArgMissing);
        }
    }
    if (n > slots) {
        const std::size_t surplus = n - slots;
        std::set<std::size_t> seen_origins;
        for (std::size_t j = 0; j < surplus; ++j) {
            for (const std::size_t origin : pending_[j].origins) {
                if (!seen_origins.insert(origin).second) continue;
                const PendingEntry src = pending_from_index(origin);
                add_spot(src.push_ea, src.length, src.mnemonic,
                         Reason::PushSurplus,
                         "surplus pending push for call @" + hex_ea(site_ea),
                         src.op_class, src.form, "placeholder");
                emit_manual_marker(code, src.push_ea, src.mnemonic,
                                   Reason::PushSurplus);
                mark_primary(src.push_ea);
            }
        }
    }
}

// A direct call to an address inside this same function's decoded ranges is a
// local helper entry, not a separate function: MSVC emits lock/unlock
// wrappers, EH cleanup epilogues and similar out-of-line fragments inside the
// owning function's body, and `.lst` never gives them their own function.
// They are absent from the group index by construction, not by omission.
//
// Inline-expand the locally decoded CFG at the call site: each `ret` becomes
// a branch to an end label (the call's return continuation), and internal
// jumps keep targeting labels inside the expansion. Every instruction is
// re-lowered by the normal path, so frame slots (`frame_buf` / promoted
// locals), guest registers, x87 stack slots, flags and the pending argument
// stack are exactly those of the owning function. Only direct intra-region
// control flow that is stack-neutral at every block boundary (empty pending
// at entry and after each segment) is accepted; anything else stays
// fail-closed as unknown_target.
bool Lowerer::try_inline_intra_function_call(std::size_t call_index,
                                             guest_ea target,
                                             std::string& code) {
    if (in_.index == nullptr) return false;
    if (resolve_target(target).kind != TargetKind::Unknown) return false;
    const auto target_it = index_by_ea_.find(target);
    if (target_it == index_by_ea_.end()) return false;
    bool inside_own_ranges = false;
    for (const Interval& interval : intervals_) {
        if (interval.begin <= target && target < interval.end) {
            inside_own_ranges = true;
            break;
        }
    }
    if (!inside_own_ranges) return false;
    if (!pending_.empty()) return false;
    if (inline_active_.size() >= 8) return false;
    if (std::find(inline_active_.begin(), inline_active_.end(), target) !=
        inline_active_.end()) {
        return false;
    }

    const auto fallthrough_index = [&](std::size_t i) -> std::size_t {
        if (i + 1 >= insns_.size()) return kNpos;
        if (insns_[i].ea + insns_[i].length != insns_[i + 1].ea) return kNpos;
        return i + 1;
    };
    const auto target_index = [&](const DecodedInsn& insn) -> std::size_t {
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            return kNpos;
        }
        const auto it = index_by_ea_.find(*insn.branch_target);
        return it == index_by_ea_.end() ? kNpos : it->second;
    };

    // ---- collect the local subroutine's decoded CFG ----
    std::vector<std::size_t> region;
    std::vector<bool> in_region(insns_.size(), false);
    std::vector<std::size_t> work;
    in_region[target_it->second] = true;
    work.push_back(target_it->second);
    bool ok = true;
    const auto add_successor = [&](std::size_t j) {
        if (j == kNpos || j >= insns_.size()) {
            ok = false;
            return;
        }
        if (!in_region[j]) {
            in_region[j] = true;
            work.push_back(j);
        }
    };
    while (!work.empty() && ok) {
        const std::size_t i = work.back();
        work.pop_back();
        region.push_back(i);
        const DecodedInsn& insn = insns_[i];
        if (states_[i].manual_pre) {
            ok = false;
            break;
        }
        // The static x87 stack height is planned per original block from the
        // function entry, so an inline copy at a call site with another depth
        // would use the wrong fp slots. Keep x87 subroutines fail-closed.
        if (find_x87_desc(insn.mnemonic) != nullptr) {
            ok = false;
            break;
        }
        switch (insn.op) {
            case Op::Ret:
                if (insn.operand_count != 0) ok = false;
                break;
            case Op::Jmp:
                add_successor(target_index(insn));
                break;
            case Op::Jcc:
                add_successor(target_index(insn));
                add_successor(fallthrough_index(i));
                break;
            case Op::Call:
                if (insn.branch != BranchKind::Direct) {
                    ok = false;
                    break;
                }
                if (call_st0_input(i) != 0 ||
                    effective_return_kind(call_return_kind(i)) ==
                        abi::ReturnKind::Double) {
                    ok = false;
                    break;
                }
                add_successor(fallthrough_index(i));
                break;
            case Op::Int3:
                ok = false;
                break;
            default:
                if (insn.flow == FlowClass::Trap ||
                    insn.flow == FlowClass::Unsupported) {
                    ok = false;
                    break;
                }
                add_successor(fallthrough_index(i));
                break;
        }
    }
    if (!ok || region.empty()) return false;
    std::sort(region.begin(), region.end());

    // Every flag consumer inside the expansion must have been planned from a
    // producer inside it. Cross-block / merge plans need flag phi variables
    // assigned on edges that this inlined copy does not emit, so they stay
    // fail-closed.
    for (const std::size_t i : region) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Jcc && insn.op != Op::Setcc &&
            insn.op != Op::Sbb && insn.op != Op::Adc) {
            continue;
        }
        const ConsumerPlan& plan = consumer_plans_[i];
        if (!plan.analyzed || !plan.ok) return false;
        for (int b = 0; b < 5; ++b) {
            if ((plan.required & static_cast<u8>(1u << b)) == 0) continue;
            if (!plan.phi_expr[b].empty()) return false;
            const std::size_t src = plan.src[b];
            if (src == kNpos || src >= in_region.size() || !in_region[src]) {
                return false;
            }
        }
        if (!plan.merge_sources.empty()) return false;
    }

    // One expansion segment per original basic block. A label sits outside
    // each `{ ... }` scope so temporaries declared in one block never cross a
    // `goto` (the same scoping shape as emit_body's blocks).
    std::vector<std::vector<std::size_t>> segments;
    for (const std::size_t i : region) {
        if (segments.empty() ||
            insn_block_[segments.back().back()] != insn_block_[i]) {
            segments.push_back({});
        }
        segments.back().push_back(i);
    }
    for (const auto& segment : segments) {
        for (std::size_t k = 1; k < segment.size(); ++k) {
            if (segment[k] != segment[k - 1] + 1) return false;
        }
    }
    const auto next_region_index = [&](std::size_t i) -> std::size_t {
        auto it = std::lower_bound(region.begin(), region.end(), i);
        if (it == region.end() || *it != i) return kNpos;
        ++it;
        return it == region.end() ? kNpos : *it;
    };

    // Emission is transactional: a nested gate may still refuse after the
    // static scan (pending stack args, unresolved import contract). Restore
    // the full pre-attempt state and fall back to the normal manual path.
    const EmitResult saved_result = result_;
    const std::vector<InsnState> saved_states = states_;
    const std::vector<PendingEntry> saved_pending = pending_;
    const std::vector<FlagInfo> saved_producer_infos = producer_infos_;
    const std::size_t saved_temp = temp_counter_;
    const int saved_x87_depth = cur_x87_depth_;
    const bool saved_note_fallthrough = note_fallthrough_;

    const std::string label_prefix =
        "L_inl_" + hex8(static_cast<u32>(insns_[call_index].ea)) + "_" +
        hex8(static_cast<u32>(target));
    const auto label_of = [&](std::size_t i) {
        return label_prefix + "_" + hex8(static_cast<u32>(insns_[i].ea));
    };
    const std::string end_label = label_prefix + "_end";

    std::string inline_code;
    inline_code += kIndent + "// local thunk @" + hex_ea(target) +
                   " (same-function helper)\n";
    inline_active_.push_back(target);
    bool emitted_ok = true;
    for (const auto& segment : segments) {
        if (!pending_.empty()) {
            emitted_ok = false;
            break;
        }
        inline_code += kIndent + label_of(segment.front()) + ": {\n";
        for (std::size_t pos = 0; pos < segment.size() && emitted_ok; ++pos) {
            const std::size_t i = segment[pos];
            const DecodedInsn& insn = insns_[i];
            if (i < x87_depth_before_.size()) {
                cur_x87_depth_ = x87_depth_before_[i];
            }
            bool falls_through = true;
            if (states_[i].structural) {
                // Mirror emit_body's treatment of structural instructions
                // (frame prologue/epilogue, save pairs, stack updates,
                // no-ops): they emit no ordinary instruction code.
                if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (!(plain_add_esp_cleanup_delta(insn, &words) &&
                          try_pop_pending_words(pending_, words))) {
                        emitted_ok = false;
                        break;
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    materialize_reserve_slots(i, inline_code);
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    materialize_esp_slots(esp_it->second);
                }
                if (states_[i].save_pop) {
                    const u8 reg = states_[i].save_pop_reg;
                    if (is_value_gpr(reg) && !is_abi_param_reg(reg)) {
                        inline_code += kIndent + std::string(reg_name(reg)) +
                                       " = 0;\n";
                    }
                }
            } else if (insn.op == Op::Ret) {
                if (!pending_.empty()) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "goto " + end_label + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Jmp) {
                const std::size_t t = target_index(insn);
                if (t == kNpos || !in_region[t]) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "goto " + label_of(t) + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Jcc) {
                std::string condition;
                if (!condition_from_plan(i, &condition)) {
                    emitted_ok = false;
                    break;
                }
                const std::size_t t = target_index(insn);
                const std::size_t fall = fallthrough_index(i);
                if (t == kNpos || !in_region[t] || fall == kNpos ||
                    !in_region[fall]) {
                    emitted_ok = false;
                    break;
                }
                inline_code += kIndent + "if (" +
                               strip_outer_parens(condition) + ") {\n";
                inline_code += kIndent + kIndent + "goto " + label_of(t) +
                               ";\n";
                inline_code += kIndent + "}\n";
                inline_code += kIndent + "goto " + label_of(fall) + ";\n";
                falls_through = false;
            } else if (insn.op == Op::Call) {
                const std::size_t spots_before = result_.spots.size();
                emit_direct_call(i, inline_code);
                if (result_.spots.size() != spots_before) {
                    emitted_ok = false;
                    break;
                }
            } else {
                Reason fail_reason = Reason::OpUnsupported;
                std::string fail_detail;
                if (!lower_instruction(i, inline_code, &fail_reason,
                                       &fail_detail)) {
                    emitted_ok = false;
                    break;
                }
            }
            if (!falls_through) continue;
            const std::size_t fall = fallthrough_index(i);
            if (fall == kNpos || !in_region[fall]) {
                emitted_ok = false;
                break;
            }
            if (next_region_index(i) != fall) {
                inline_code += kIndent + "goto " + label_of(fall) + ";\n";
            }
        }
        if (!emitted_ok) break;
        inline_code += kIndent + "}\n";
    }
    inline_active_.pop_back();
    if (emitted_ok && !pending_.empty()) emitted_ok = false;
    if (!emitted_ok) {
        result_ = saved_result;
        states_ = saved_states;
        pending_ = saved_pending;
        producer_infos_ = saved_producer_infos;
        temp_counter_ = saved_temp;
        cur_x87_depth_ = saved_x87_depth;
        note_fallthrough_ = saved_note_fallthrough;
        return false;
    }
    inline_code += kIndent + end_label + ": ;\n";
    code += inline_code;
    return true;
}

void Lowerer::emit_direct_call(std::size_t index, std::string& code) {
    const DecodedInsn& insn = insns_[index];
    const guest_ea target_ea = insn.branch_target ? *insn.branch_target : 0;
    if (target_ea == kAllocaProbe16Ea) {
        Operand eax_op{};
        eax_op.kind = OperandKind::Reg;
        eax_op.reg = Reg{RegClass::Gpr32, 0};
        eax_op.width_bits = 32;
        const ReadResult eax_val = read_operand(eax_op, insn, false);
        code += kIndent + "dyn_esp = frame_scope.alloca_16(" +
                (eax_val.ok ? eax_val.expr : std::string("rt::eax()")) +
                ");\n";
        return;
    }
    if (target_ea != 0 &&
        try_inline_intra_function_call(index, target_ea, code)) {
        return;
    }
    const CallGate gate = evaluate_call_gate(
        index, target_ea, pending_.size(), pending_entry_all_32(pending_),
        non_save_pending_count(pending_));
    if (gate.kind == CallGate::Kind::LiveImport) {
        const EmitImportContract* contract =
            find_import_contract(gate.target.slot_ea);
        if (contract != nullptr && !contract->shim_name.empty()) {
            bool ready = true;
            for (const PendingEntry& entry : pending_) {
                if (entry.value.empty() || entry.width_bits != 32) {
                    ready = false;
                    break;
                }
            }
            const bool varargs = contract->is_cdecl_varargs;
            const bool written = target_abs_slot_written(contract->slot_ea);
            bool arity_ok = false;
            std::string detail;
            if (written) {
                detail = "absolute slot written in function";
            } else if (!ready) {
                detail = "pending snapshot not materialized or width != 32";
            } else if (varargs) {
                arity_ok = pending_.size() >= contract->stack_slots &&
                           pending_.size() <= 255;
                if (!arity_ok) {
                    detail = "pending stack args " +
                             std::to_string(pending_.size()) +
                             " < contract fixed stack slots " +
                             std::to_string(contract->stack_slots);
                }
            } else {
                arity_ok = contract->state == ImportContractState::Usable &&
                           pending_.size() == contract->stack_slots;
                if (!arity_ok) {
                    detail = "pending stack args " +
                             std::to_string(pending_.size()) +
                             " != contract stack slots " +
                             std::to_string(contract->stack_slots);
                    if (contract->state != ImportContractState::Usable) {
                        detail += "; contract=" +
                                  std::string(import_contract_state_name(
                                      contract->state));
                    }
                }
            }
            if (!written && ready && arity_ok) {
                std::string args;
                for (std::size_t k = pending_.size(); k-- > 0;) {
                    if (!args.empty()) args += ", ";
                    args += pending_entry_value_expr(pending_[k]);
                }
                code += kIndent + "eax = rt::shim_" + contract->shim_name +
                        "(" + args + ");\n";
                ImportUse use;
                use.slot_ea = contract->slot_ea;
                use.arity = varargs ? contract->stack_slots
                                    : static_cast<u8>(pending_.size());
                use.shim_name = contract->shim_name;
                use.is_cdecl_varargs = varargs;
                result_.imports.push_back(use);
                pending_.clear();
                return;
            }
            const Reason reason = Reason::CalleeAbiUnsupported;
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target_ea;
            record.tail = false;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = reason;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, reason, detail, code, false);
            return;
        }
        bool ready = true;
        for (const PendingEntry& entry : pending_) {
            if (entry.value.empty()) ready = false;
        }
        if (ready && pending_.size() <= 255) {
            const u8 arity = static_cast<u8>(pending_.size());
            std::string args;
            for (std::size_t k = pending_.size(); k-- > 0;) {
                if (!args.empty()) args += ", ";
                args += pending_entry_value_expr(pending_[k]);
            }
            code += kIndent + "eax = rt::shim_" +
                    hex8(static_cast<u32>(gate.target.slot_ea)) + "(" + args +
                    ");\n";
            ImportUse use;
            use.slot_ea = gate.target.slot_ea;
            use.arity = arity;
            result_.imports.push_back(use);
            pending_.clear();
            return;
        }
        const Reason reason = ready ? Reason::CalleeAbiUnsupported
                                    : Reason::CalleeAbiUnsupported;
        const std::string detail =
            ready ? "import call arity exceeds 255"
                  : "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target_ea;
        record.tail = false;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = reason;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    if (gate.kind == CallGate::Kind::LiveTyped && gate.target.abi != nullptr) {
        std::string va_setup;
        const std::vector<std::string> args =
            live_typed_arguments(*gate.target.abi, &va_setup);
        const u8 st0_in = resolution_st0_inputs(*gate.target.abi);
        bool ready = true;
        for (const std::string& arg : args) {
            if (arg.empty()) ready = false;
        }
        if (ready && st0_in != 0 &&
            cur_x87_depth_ < static_cast<int>(st0_in)) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for st0 "
                      "argument"
                    : "x87 stack height out of range for st0 argument";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target_ea;
            record.tail = false;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::FpOrVector;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::FpOrVector, detail, code, false);
            return;
        }
        if (ready) {
            std::string arg_text;
            for (const std::string& arg : args) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += arg;
            }
            for (u8 j = 0; j < st0_in; ++j) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += "fp" +
                            std::to_string(cur_x87_depth_ - st0_in + j);
            }
            const std::string callee = "guest_fn_" +
                    hex8(static_cast<u32>(gate.target.target_ea));
            const abi::ReturnKind kind =
                effective_return_kind(gate.target.abi->return_kind);
            if (!va_setup.empty()) code += va_setup;
            if (kind == abi::ReturnKind::U64) {
                const std::string temp = new_temp();
                code += kIndent + "const std::uint64_t " + temp + " = " +
                        callee + "(" + arg_text + ");\n";
                code += kIndent + "eax = static_cast<std::uint32_t>(" + temp +
                        ");\n";
                code += kIndent + "edx = static_cast<std::uint32_t>(" + temp +
                        " >> 32);\n";
            } else if (kind == abi::ReturnKind::Void) {
                code += kIndent + callee + "(" + arg_text + ");\n";
            } else if (kind == abi::ReturnKind::Double) {
                if (cur_x87_depth_ < 0 ||
                    cur_x87_depth_ < static_cast<int>(st0_in) ||
                    cur_x87_depth_ - static_cast<int>(st0_in) >= 8) {
                    const std::string detail =
                        cur_x87_depth_ < 0
                            ? "x87 stack height not statically determined "
                              "for Double return call"
                            : "x87 stack height out of range for Double "
                              "return call";
                    IncompatibleCall record;
                    record.site_ea = insn.ea;
                    record.target_ea = target_ea;
                    record.tail = false;
                    record.mnemonic = insn.mnemonic;
                    record.form = instruction_form(insn);
                    record.reason = Reason::FpOrVector;
                    record.detail = detail;
                    result_.incompatible.push_back(record);
                    handle_manual_call(index, Reason::FpOrVector, detail, code,
                                       false);
                    return;
                }
                const int result_slot =
                    cur_x87_depth_ - static_cast<int>(st0_in);
                code += kIndent + "fp" + std::to_string(result_slot) +
                        " = " + callee + "(" + arg_text + ");\n";
            } else {
                code +=
                    kIndent + "eax = " + callee + "(" + arg_text + ");\n";
            }
            const DirectPendingEffect effect =
                direct_pending_effect(index, gate, pending_.size());
            if (effect == DirectPendingEffect::PopSlots) {
                if (!try_pop_pending_words(pending_, gate.slots)) {
                    pending_.clear();
                }
            } else if (effect == DirectPendingEffect::ClearAll) {
                const std::size_t arg_window =
                    non_save_pending_count(pending_);
                if (gate.kind == CallGate::Kind::LiveTyped &&
                    gate.slots > arg_window) {
                    pending_.clear();
                } else {
                    pop_non_save_pending(pending_);
                }
            }
            return;
        }
        const Reason reason = Reason::CalleeAbiUnsupported;
        const std::string detail =
            "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target_ea;
        record.tail = false;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = reason;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    record_gate_diagnostics(gate.target, insn.ea, insn.length,
                            insn.mnemonic, code);
    IncompatibleCall record;
    record.site_ea = insn.ea;
    record.target_ea = target_ea;
    record.tail = false;
    record.mnemonic = insn.mnemonic;
    record.form = instruction_form(insn);
    record.reason = gate.reason;
    record.detail = gate.detail;
    result_.incompatible.push_back(record);
    handle_manual_call(index, gate.reason, gate.detail, code, false);
}

void Lowerer::emit_indirect_call(std::size_t index, std::string& code) {
    const DecodedInsn& insn = insns_[index];
    IndirectPlan plan = index < indirect_plans_.size()
                            ? indirect_plans_[index]
                            : IndirectPlan{};
    if (!plan.live) {
        const Reason reason =
            plan.valid ? plan.reason : Reason::IndirectSignatureAmbiguous;
        const std::string detail =
            plan.valid ? plan.detail : "indirect call analysis missing";
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    const std::size_t n = pending_.size();
    bool snapshot_ok = plan.stack_args <= n;
    if (snapshot_ok) {
        for (std::size_t k = 0; k < plan.stack_args; ++k) {
            if (pending_[n - 1 - k].value.empty()) {
                snapshot_ok = false;
                break;
            }
        }
    }
    if (!snapshot_ok) {
        std::string detail = "pending snapshot not materialized";
        if (!plan.has_abs_target && plan.has_target_slot) {
            detail = "target_slot=" + hex_ea(plan.target_slot) + "; " + detail;
        }
        if (plan.has_override) {
            // Overrides fail closed: record the error (driver exits 2); no
            // silent degradation.
            plan.live = false;
            plan.status = IndirectStatus::ManualUnsupported;
            plan.reason = Reason::IndirectSignatureUnsupported;
            plan.detail = detail;
            plan.note = plan.note.empty() ? detail : plan.note + "; " + detail;
            if (index < indirect_plans_.size()) {
                indirect_plans_[index] = plan;
            }
            result_.override_errors.push_back(
                "override @" + hex_ea(insn.ea) +
                ": pending snapshot not materialized");
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan.target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = plan.reason;
            rec.detail = detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            handle_manual_call(index, plan.reason, detail, code, false);
            return;
        }
        // Auto plan (target priority or fallback): downgrade to manual and
        // keep plan/record/manual/incompatible consistent. Pending accounting
        // is unchanged: the auto plan consumed all pending and the manual
        // call clears them as well.
        const bool target_abi_used =
            plan.abi_source == TargetAbiSource::GroupAbi ||
            plan.abi_source == TargetAbiSource::ImportContract;
        const Reason reason = target_abi_used
                                  ? Reason::IndirectTargetArgsMismatch
                                  : Reason::IndirectSignatureUnsupported;
        plan.live = false;
        plan.status = IndirectStatus::ManualUnsupported;
        plan.reason = reason;
        plan.detail = detail;
        plan.note = detail;
        if (index < indirect_plans_.size()) {
            indirect_plans_[index] = plan;
        }
        IncompatibleCall rec;
        rec.site_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.tail = false;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.reason = reason;
        rec.detail = detail;
        rec.indirect = true;
        result_.incompatible.push_back(rec);
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    // Win32 shim manifest: a statically resolved import whose contract
    // carries a shim_name is called directly as rt::shim_<name>(...). The
    // typed rt::resolve_fn<Fn>(target)(...) path remains for contracts without
    // a shim name (S2c compatibility) and for every other target class.
    if (plan.target_resolution == TargetResolution::Import &&
        plan.target_abi_usable &&
        plan.abi_source == TargetAbiSource::ImportContract) {
        const EmitImportContract* contract =
            find_import_contract(plan.resolved_ea);
        if (contract != nullptr && !contract->shim_name.empty() &&
            !target_abs_slot_written(contract->slot_ea)) {
            const bool varargs = contract->is_cdecl_varargs;
            // R1: a stdcall shim consumes only the top plan.stack_args pushes;
            // lower pending pushes are pre-positioned outer-call arguments and
            // remain for a later call in the same block.
            const bool arity_ok =
                varargs
                    ? (n >= contract->stack_slots && n <= 255)
                    : (contract->state == ImportContractState::Usable &&
                       n >= plan.stack_args &&
                       plan.stack_args == contract->stack_slots);
            if (arity_ok) {
                const std::size_t take = varargs ? n : plan.stack_args;
                std::string args;
                for (std::size_t k = 0; k < take; ++k) {
                    if (!args.empty()) args += ", ";
                    args += pending_entry_value_expr(pending_[n - 1 - k]);
                }
                code += kIndent + "eax = rt::shim_" + contract->shim_name +
                        "(" + args + ");\n";
                ImportUse use;
                use.slot_ea = contract->slot_ea;
                use.arity = varargs ? contract->stack_slots
                                    : static_cast<u8>(take);
                use.shim_name = contract->shim_name;
                use.is_cdecl_varargs = varargs;
                result_.imports.push_back(use);
                for (std::size_t k = 0; k < take; ++k) pending_.pop_back();
                return;
            }
        }
    }
    std::vector<std::string> param_decls;
    std::vector<std::string> arg_exprs;
    const auto add_reg = [&](bool present, const char* name) {
        if (!present) return;
        param_decls.push_back(std::string("std::uint32_t /*") + name + "*/");
        arg_exprs.push_back(name);
    };
    add_reg(plan.ecx, "ecx");
    add_reg(plan.edx, "edx");
    add_reg(plan.eax, "eax");
    add_reg(plan.ebx, "ebx");
    add_reg(plan.esi, "esi");
    add_reg(plan.edi, "edi");
    for (std::size_t k = 0; k < plan.stack_args; ++k) {
        const std::string value = pending_entry_value_expr(pending_[n - 1 - k]);
        param_decls.push_back("std::uint32_t /*arg" + std::to_string(k) + "*/");
        arg_exprs.push_back(value);
    }
    const abi::ReturnKind kind =
        effective_return_kind(plan.return_kind);
    const char* return_type = "std::uint32_t";
    switch (kind) {
        case abi::ReturnKind::U64: return_type = "std::uint64_t"; break;
        case abi::ReturnKind::Double: return_type = "double"; break;
        case abi::ReturnKind::Void: return_type = "void"; break;
        case abi::ReturnKind::U32:
        case abi::ReturnKind::Unknown:
        default: return_type = "std::uint32_t"; break;
    }
    std::string fn_type = std::string(return_type) + "(";
    for (std::size_t i = 0; i < param_decls.size(); ++i) {
        if (i != 0) fn_type += ", ";
        fn_type += param_decls[i];
    }
    fn_type += ")";
    std::string call =
        "rt::resolve_fn<" + fn_type + ">(" + plan.target_expr + ")(";
    for (std::size_t i = 0; i < arg_exprs.size(); ++i) {
        if (i != 0) call += ", ";
        call += arg_exprs[i];
    }
    call += ")";
    if (kind == abi::ReturnKind::U64) {
        const std::string temp = new_temp();
        code += kIndent + "const std::uint64_t " + temp + " = " + call +
                ";\n";
        code += kIndent + "eax = static_cast<std::uint32_t>(" + temp + ");\n";
        code += kIndent + "edx = static_cast<std::uint32_t>(" + temp +
                " >> 32);\n";
    } else if (kind == abi::ReturnKind::Void) {
        code += kIndent + call + ";\n";
    } else if (kind == abi::ReturnKind::Double) {
        if (cur_x87_depth_ < 0 || cur_x87_depth_ >= 8) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for "
                      "Double return call"
                    : "x87 stack height out of range for Double return call";
            plan.live = false;
            plan.status = IndirectStatus::ManualUnsupported;
            plan.reason = Reason::FpOrVector;
            plan.detail = detail;
            plan.note = detail;
            if (index < indirect_plans_.size()) {
                indirect_plans_[index] = plan;
            }
            IncompatibleCall rec;
            rec.site_ea = insn.ea;
            rec.target_ea = plan.target_ea;
            rec.tail = false;
            rec.mnemonic = insn.mnemonic;
            rec.form = instruction_form(insn);
            rec.reason = Reason::FpOrVector;
            rec.detail = detail;
            rec.indirect = true;
            result_.incompatible.push_back(rec);
            handle_manual_call(index, Reason::FpOrVector, detail, code, false);
            return;
        }
        code += kIndent + "fp" + std::to_string(cur_x87_depth_) + " = " +
                call + ";\n";
    } else {
        code += kIndent + "eax = " + call + ";\n";
    }
    for (std::size_t k = 0; k < plan.stack_args; ++k) pending_.pop_back();
}

void Lowerer::emit_tail_call(std::size_t index, const TargetInfo& target,
                             std::string& code) {
    const DecodedInsn& insn = insns_[index];
    const CallGate gate = evaluate_call_gate(
        index, target.target_ea, pending_.size(),
        pending_entry_all_32(pending_));
    const abi::ReturnKind caller_kind =
        effective_return_kind(caller_return_kind());
    if (gate.kind == CallGate::Kind::LiveImport) {
        if (caller_kind != abi::ReturnKind::U32) {
            const std::string detail =
                "tail call return kind mismatch: caller=" +
                std::string(abi::return_kind_name(caller_kind)) +
                " callee=u32";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::CalleeAbiUnsupported;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::CalleeAbiUnsupported, detail,
                               code, true);
            return;
        }
        bool ready = true;
        for (const PendingEntry& entry : pending_) {
            if (entry.value.empty()) ready = false;
        }
        if (ready && pending_.size() <= 255) {
            const u8 arity = static_cast<u8>(pending_.size());
            std::string args;
            for (std::size_t k = pending_.size(); k-- > 0;) {
                if (!args.empty()) args += ", ";
                args += pending_entry_value_expr(pending_[k]);
            }
            code += kIndent + "return rt::shim_" +
                    hex8(static_cast<u32>(gate.target.slot_ea)) + "(" + args +
                    ");\n";
            ImportUse use;
            use.slot_ea = gate.target.slot_ea;
            use.arity = arity;
            result_.imports.push_back(use);
            pending_.clear();
            return;
        }
        const std::string detail =
            ready ? "import tail call arity exceeds 255"
                  : "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target.target_ea;
        record.tail = true;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = Reason::CalleeAbiUnsupported;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, Reason::CalleeAbiUnsupported, detail, code,
                           true);
        return;
    }
    // Entry-stack forwarding for a direct tail `jmp` only: the caller's own
    // declared stack parameters are exactly the missing callee slots, ESP is
    // provably back at its entry value at this jmp, and the cleanup/ret-imm
    // contract matches the target. Normal calls never take this branch.
    bool entry_fill = false;
    if (gate.kind == CallGate::Kind::Gated &&
        gate.reason == Reason::CallArgsMismatch && gate.missing_stack_only &&
        gate.target.abi != nullptr) {
        const abi::BodyAbiResolution& target_abi = *gate.target.abi;
        if (insn.op == Op::Jmp && pending_.empty() && have_abi_ &&
            abi_ != nullptr && call_gate_reliable(*abi_) &&
            call_gate_reliable(target_abi) &&
            !(in_.facts != nullptr &&
              in_.facts->frame != abi::BodyFrameKind::Frameless &&
              in_.facts->has_esp_memory_access) &&
            abi_->varargs_min_fixed_slots == 0 &&
            target_abi.varargs_min_fixed_slots == 0 &&
            abi_->cleanup == target_abi.cleanup &&
            abi_->ret_imm_bytes == target_abi.ret_imm_bytes &&
            abi_->ret_imm_unique == target_abi.ret_imm_unique &&
            index < esp_delta_known_.size() && esp_delta_known_[index] &&
            esp_delta_before_[index] == 0 &&
            index < pending_lost_at_.size() && !pending_lost_at_[index]) {
            const std::size_t wanted = gate.slots - pending_.size();
            std::vector<abi::BodyStackArg> params = abi_->stack_params;
            if (params.empty()) {
                for (const u32 offset : abi_->stack_offsets) {
                    abi::BodyStackArg param;
                    param.stack_off = offset;
                    param.ebp_disp = 8u + offset;
                    param.width_bits = 32;
                    params.push_back(param);
                }
            }
            std::sort(params.begin(), params.end(),
                      [](const abi::BodyStackArg& a,
                         const abi::BodyStackArg& b) {
                          return a.stack_off < b.stack_off;
                      });
            bool ok = wanted > 0 && wanted <= 255u &&
                      params.size() == wanted;
            for (std::size_t k = 0; ok && k < params.size(); ++k) {
                const abi::BodyStackArg& arg = params[k];
                if (arg.stack_off != static_cast<u32>(k) * 4u ||
                    arg.address_taken || arg.width_unconfirmed) {
                    ok = false;
                }
                if (arg.width_bits != 0 && arg.width_bits != 8 &&
                    arg.width_bits != 16 && arg.width_bits != 32) {
                    ok = false;
                }
            }
            std::vector<abi::BodyStackArg> target_params =
                target_abi.stack_params;
            if (target_params.empty()) {
                for (u32 k = 0; k < gate.slots; ++k) {
                    abi::BodyStackArg param;
                    param.stack_off = k * 4u;
                    param.width_bits = 32;
                    target_params.push_back(param);
                }
            }
            ok = ok && target_params.size() == gate.slots;
            for (std::size_t k = 0; ok && k < target_params.size(); ++k) {
                const abi::BodyStackArg& arg = target_params[k];
                if (arg.stack_off != static_cast<u32>(k) * 4u ||
                    arg.width_unconfirmed ||
                    (arg.width_bits != 0 && arg.width_bits != 32)) {
                    ok = false;
                }
            }
            // Register inputs required by the callee must come from the
            // caller's own signature or from a full 32-bit definition in the
            // caller body before this jmp. Otherwise forwarding the generated
            // local would silently pass its zero initialization.
            if (ok) {
                const u8 defined = index < gpr_def_before_.size()
                                       ? gpr_def_before_[index]
                                       : 0;
                const auto reg_ok = [&](bool target_needs,
                                        bool caller_declares,
                                        u8 gpr_index) {
                    if (!target_needs) return true;
                    if (caller_declares) return true;
                    return (defined & gpr_bit(gpr_index)) != 0;
                };
                ok = reg_ok(target_abi.eax, abi_->eax, 0) &&
                     reg_ok(target_abi.ecx, abi_->ecx, 1) &&
                     reg_ok(target_abi.edx, abi_->edx, 2) &&
                     reg_ok(target_abi.ebx, abi_->ebx, 3) &&
                     reg_ok(target_abi.esi, abi_->esi, 6) &&
                     reg_ok(target_abi.edi, abi_->edi, 7);
            }
            entry_fill = ok;
        }
    }
    if ((gate.kind == CallGate::Kind::LiveTyped || entry_fill) &&
        gate.target.abi != nullptr) {
        const abi::ReturnKind callee_kind =
            effective_return_kind(gate.target.abi->return_kind);
        if (caller_kind != callee_kind) {
            const std::string detail =
                "tail call return kind mismatch: caller=" +
                std::string(abi::return_kind_name(caller_kind)) +
                " callee=" +
                std::string(abi::return_kind_name(callee_kind));
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::CalleeAbiUnsupported;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::CalleeAbiUnsupported, detail,
                               code, true);
            return;
        }
        const u8 st0_in = resolution_st0_inputs(*gate.target.abi);
        std::vector<std::string> args;
        std::string va_setup;
        if (entry_fill) {
            const abi::BodyAbiResolution& callee = *gate.target.abi;
            if (callee.ecx) args.push_back("ecx");
            if (callee.edx) args.push_back("edx");
            if (callee.eax) args.push_back("eax");
            if (callee.ebx) args.push_back("ebx");
            if (callee.esi) args.push_back("esi");
            if (callee.edi) args.push_back("edi");
            for (u32 k = 0; k < gate.slots; ++k) {
                args.push_back("arg" + std::to_string(k));
            }
        } else {
            args = live_typed_arguments(*gate.target.abi, &va_setup);
        }
        bool ready = true;
        for (const std::string& arg : args) {
            if (arg.empty()) ready = false;
        }
        if (ready && st0_in != 0 &&
            cur_x87_depth_ < static_cast<int>(st0_in)) {
            const std::string detail =
                cur_x87_depth_ < 0
                    ? "x87 stack height not statically determined for st0 "
                      "tail call argument"
                    : "x87 stack height out of range for st0 tail call "
                      "argument";
            IncompatibleCall record;
            record.site_ea = insn.ea;
            record.target_ea = target.target_ea;
            record.tail = true;
            record.mnemonic = insn.mnemonic;
            record.form = instruction_form(insn);
            record.reason = Reason::FpOrVector;
            record.detail = detail;
            result_.incompatible.push_back(record);
            handle_manual_call(index, Reason::FpOrVector, detail, code, true);
            return;
        }
        if (ready) {
            std::string arg_text;
            for (const std::string& arg : args) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += arg;
            }
            for (u8 j = 0; j < st0_in; ++j) {
                if (!arg_text.empty()) arg_text += ", ";
                arg_text += "fp" +
                            std::to_string(cur_x87_depth_ - st0_in + j);
            }
            if (!va_setup.empty()) code += va_setup;
            code += kIndent + "return guest_fn_" +
                    hex8(static_cast<u32>(gate.target.target_ea)) + "(" +
                    arg_text + ");\n";
            pending_.clear();
            return;
        }
        const std::string detail =
            "internal: pending snapshot not materialized";
        IncompatibleCall record;
        record.site_ea = insn.ea;
        record.target_ea = target.target_ea;
        record.tail = true;
        record.mnemonic = insn.mnemonic;
        record.form = instruction_form(insn);
        record.reason = Reason::CalleeAbiUnsupported;
        record.detail = detail;
        result_.incompatible.push_back(record);
        handle_manual_call(index, Reason::CalleeAbiUnsupported, detail, code,
                           true);
        return;
    }
    record_gate_diagnostics(gate.target, insn.ea, insn.length,
                            insn.mnemonic, code);
    IncompatibleCall record;
    record.site_ea = insn.ea;
    record.target_ea = target.target_ea;
    record.tail = true;
    record.mnemonic = insn.mnemonic;
    record.form = instruction_form(insn);
    record.reason = gate.reason;
    record.detail = gate.detail;
    result_.incompatible.push_back(record);
    handle_manual_call(index, gate.reason, gate.detail, code, true);
}

void Lowerer::handle_manual_call(std::size_t index, Reason reason,
                                 const std::string& detail,
                                 std::string& code, bool tail) {
    const DecodedInsn& insn = insns_[index];
    std::string full_detail = detail;
    if (!pending_.empty()) {
        std::vector<std::size_t> origins;
        for (const PendingEntry& entry : pending_) {
            origins.insert(origins.end(), entry.origins.begin(),
                           entry.origins.end());
        }
        std::sort(origins.begin(), origins.end());
        origins.erase(std::unique(origins.begin(), origins.end()),
                      origins.end());
        full_detail += " pending_push=";
        bool first = true;
        for (const std::size_t origin : origins) {
            if (!first) full_detail += ",";
            first = false;
            full_detail += hex_ea(insns_[origin].ea);
        }
        for (const std::size_t origin : origins) {
            const PendingEntry src = pending_from_index(origin);
            add_spot(src.push_ea, src.length, src.mnemonic,
                     Reason::CallArgsUnconsumed,
                     "consumed by manual call @" + hex_ea(insn.ea) + " " +
                         insn.mnemonic,
                     src.op_class, src.form, "manual_call_args");
            emit_manual_marker(code, src.push_ea, src.mnemonic,
                               Reason::CallArgsUnconsumed);
            mark_primary(src.push_ea);
        }
        pending_.clear();
    }
    emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
    add_spot(insn.ea, insn.length, insn.mnemonic, reason, full_detail,
             instruction_class(insn), instruction_form(insn), "call_skipped");
    emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
    if (tail) {
        emit_return_value(code, true);
    } else {
        code += kIndent + "eax = 0x00000000u; // " +
                comment_safe("placeholder for MANUAL @" + hex_ea(insn.ea)) +
                "\n";
    }
    states_[index].primary_manual = true;
}

void Lowerer::handle_manual_instruction(std::size_t index, Reason reason,
                                        const std::string& detail,
                                        std::string& code) {
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Call) {
        handle_manual_call(index, reason, detail, code, false);
        return;
    }
    emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
    add_spot(insn.ea, insn.length, insn.mnemonic, reason, detail,
             instruction_class(insn), instruction_form(insn), "placeholder");
    emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
    for (const u8 g : kValueGprs) {
        if ((insn.gpr_write_mask & gpr_bit(g)) == 0) continue;
        code += kIndent + std::string(reg_name(g)) +
                " = 0x00000000u; // " +
                comment_safe("placeholder for MANUAL @" + hex_ea(insn.ea)) +
                "\n";
    }
    if (insn.op == Op::Push) {
        emit_push_snapshot(index, "0x00000000u", code);
        pending_.push_back(pending_from_index(index));
    } else if (insn.op == Op::Pop) {
        // P1.9: a manual non-call Pop does not silently consume pending.
    }
    states_[index].primary_manual = true;
}

void Lowerer::handle_control(std::size_t block_index, std::size_t index,
                             std::string& code) {
    const DecodedInsn& insn = insns_[index];
    if (insn.op == Op::Int3) {
        // int3 is a noreturn guest breakpoint trap. The runtime helper aborts
        // loudly; the placeholder return keeps the non-runtime stub well
        // formed on the unreachable path.
        code += kIndent + "rt::trap(" + hex_u32(0xCCu) + ");\n";
        emit_return_value(code, true);
        return;
    }
    if (insn.op == Op::Ret) {
        if (states_[index].manual_pre) {
            handle_manual_instruction(index, states_[index].pre_reason,
                                      states_[index].pre_detail, code);
        }
        emit_return_value(code);
        return;
    }
    if (insn.op == Op::Jmp) {
        if (index < switch_plans_.size() && switch_plans_[index].valid) {
            const SwitchJumpPlan& plan = switch_plans_[index];
            code += kIndent + "switch (static_cast<std::uint32_t>(" +
                    reg_name(plan.index_reg) + ")) {\n";
            struct CaseGroup {
                guest_ea target_ea = 0;
                std::vector<u32> labels;
            };
            std::vector<CaseGroup> groups;
            for (const SwitchCaseFact& row : plan.cases) {
                auto group = std::find_if(
                    groups.begin(), groups.end(),
                    [&](const CaseGroup& g) {
                        return g.target_ea == row.target_ea;
                    });
                if (group == groups.end()) {
                    groups.push_back(CaseGroup{row.target_ea, {}});
                    group = groups.end() - 1;
                }
                group->labels.push_back(row.index);
            }
            const std::string body_indent = kIndent + "    ";
            for (const CaseGroup& group : groups) {
                for (const u32 label : group.labels) {
                    code += kIndent + "case " + hex_u32(label) + ":\n";
                }
                const std::size_t target_block =
                    block_for_start(group.target_ea);
                if (target_block == kNpos) {
                    // Defensive: analyze_switch_jumps proved every target is
                    // a decoded instruction start, hence a block leader.
                    code += body_indent +
                            "rt::manual_trap(" + hex_u32(in_.entry_ea) +
                            ", " + hex_u32(insn.ea) +
                            ", \"jmp\", \"indirect_jump\");\n";
                    continue;
                }
                emit_pending_merge_edge(block_index, target_block, code,
                                        body_indent);
                emit_flag_phi_edge(block_index, target_block, code,
                                   body_indent);
                code += body_indent + "goto " +
                        label_for(blocks_[target_block].start) + ";\n";
            }
            code += kIndent + "default:\n";
            code += body_indent + "rt::manual_trap(" +
                    hex_u32(in_.entry_ea) + ", " + hex_u32(insn.ea) +
                    ", \"jmp\", \"indirect_jump\");\n";
            code += kIndent + "}\n";
            return;
        }
        if (insn.branch != BranchKind::Direct || !insn.branch_target) {
            const Reason reason = Reason::IndirectJump;
            std::string detail = "indirect jump not lowered";
            const IndirectTailJumpPlan plan =
                index < tail_jump_plans_.size() ? tail_jump_plans_[index]
                                                : IndirectTailJumpPlan{};
            if (plan.recognized || !plan.detail.empty()) {
                detail = plan.detail.empty()
                             ? "indirect tail jmp lowering failed"
                             : plan.detail;
                if (plan.recognized && plan.live) {
                    bool ready = true;
                    std::string fail_detail;
                    std::vector<std::string> stack_exprs;
                    if (plan.consumes_pending) {
                        const std::size_t n = pending_.size();
                        if (n != plan.stack_args) {
                            ready = false;
                            fail_detail =
                                "pending stack args " +
                                std::to_string(n) +
                                " != tail jmp stack args " +
                                std::to_string(plan.stack_args);
                        } else {
                            for (std::size_t k = 0; k < plan.stack_args; ++k) {
                                const PendingEntry& entry =
                                    pending_[n - 1 - k];
                                if (entry.width_bits != 32) {
                                    ready = false;
                                    fail_detail =
                                        "pending push @" +
                                        hex_ea(entry.push_ea) + " width " +
                                        std::to_string(entry.width_bits) +
                                        " != 32";
                                    break;
                                }
                                if (entry.value.empty()) {
                                    ready = false;
                                    fail_detail =
                                        "pending snapshot not materialized";
                                    break;
                                }
                                stack_exprs.push_back(
                                    pending_entry_value_expr(entry));
                            }
                        }
                    } else if (plan.uses_entry_stack) {
                        bool stack_neutral_prefix = (index == entry_index_);
                        if (!stack_neutral_prefix && index > entry_index_) {
                            std::size_t lo = entry_index_;
                            std::size_t hi = index;
                            bool allow_ebp = true;
                            if (hi - lo >= 3 &&
                                insns_[lo].op == Op::Push &&
                                insns_[lo].operand_count == 1 &&
                                insns_[lo].operands[0].kind == OperandKind::Reg &&
                                insns_[lo].operands[0].reg.cls == RegClass::Gpr32 &&
                                insns_[lo].operands[0].reg.index == 5 &&
                                insns_[lo + 1].op == Op::Mov &&
                                insns_[lo + 1].operand_count == 2 &&
                                insns_[lo + 1].operands[0].kind == OperandKind::Reg &&
                                insns_[lo + 1].operands[0].reg.cls == RegClass::Gpr32 &&
                                insns_[lo + 1].operands[0].reg.index == 5 &&
                                insns_[lo + 1].operands[1].kind == OperandKind::Reg &&
                                insns_[lo + 1].operands[1].reg.cls == RegClass::Gpr32 &&
                                insns_[lo + 1].operands[1].reg.index == 4 &&
                                insns_[hi - 1].op == Op::Pop &&
                                insns_[hi - 1].operand_count == 1 &&
                                insns_[hi - 1].operands[0].kind == OperandKind::Reg &&
                                insns_[hi - 1].operands[0].reg.cls == RegClass::Gpr32 &&
                                insns_[hi - 1].operands[0].reg.index == 5) {
                                lo += 2;
                                hi -= 1;
                                allow_ebp = false;
                            }
                            stack_neutral_prefix = true;
                            for (std::size_t k = lo;
                                 stack_neutral_prefix && k < hi; ++k) {
                                const DecodedInsn& p = insns_[k];
                                if (p.op != Op::Mov || p.operands.empty() ||
                                    p.operands[0].kind != OperandKind::Reg ||
                                    p.operands[0].reg.cls != RegClass::Gpr32 ||
                                    p.operands[0].reg.index == 4 ||
                                    (!allow_ebp &&
                                     p.operands[0].reg.index == 5)) {
                                    stack_neutral_prefix = false;
                                }
                            }
                        }
                        if (!stack_neutral_prefix || !pending_.empty()) {
                            ready = false;
                            fail_detail =
                                "entry stack args no longer eligible";
                        } else {
                            std::string stack_detail;
                            if (!entry_iat_stack_args_ok(plan.stack_args,
                                                         &stack_detail)) {
                                ready = false;
                                fail_detail = stack_detail;
                            } else {
                                for (std::size_t k = 0; k < plan.stack_args;
                                     ++k) {
                                    stack_exprs.push_back(
                                        "arg" + std::to_string(k));
                                }
                            }
                        }
                    } else if (!pending_.empty()) {
                        ready = false;
                        fail_detail = "unexpected pending stack args";
                    }
                    const abi::ReturnKind caller_kind =
                        effective_return_kind(caller_return_kind());
                    const abi::ReturnKind fn_kind =
                        effective_return_kind(plan.return_kind);
                    if (ready && caller_kind != fn_kind) {
                        ready = false;
                        fail_detail =
                            "tail call return kind mismatch: caller=" +
                            std::string(abi::return_kind_name(caller_kind)) +
                            " callee=" +
                            std::string(abi::return_kind_name(fn_kind));
                    }
                    if (ready) {
                        const bool import_target =
                            plan.target_resolution ==
                            TargetResolution::Import;
                        // The direct shim call is only valid for the static
                        // import-contract signature; an explicit site override
                        // goes through resolve_fn<Fn> so its signature is
                        // checked at runtime.
                        if (import_target && !plan.has_override) {
                            const EmitImportContract* contract =
                                find_import_contract(plan.resolved_ea);
                            if (contract != nullptr &&
                                !contract->shim_name.empty() &&
                                !contract->is_cdecl_varargs &&
                                contract->state ==
                                    ImportContractState::Usable &&
                                !target_abs_slot_written(
                                    contract->slot_ea)) {
                                std::string arg_text;
                                for (const std::string& arg : stack_exprs) {
                                    if (!arg_text.empty()) arg_text += ", ";
                                    arg_text += arg;
                                }
                                code += kIndent + "return rt::shim_" +
                                        contract->shim_name + "(" + arg_text +
                                        ");\n";
                                ImportUse use;
                                use.slot_ea = contract->slot_ea;
                                use.arity = plan.stack_args;
                                use.shim_name = contract->shim_name;
                                result_.imports.push_back(use);
                                if (plan.consumes_pending) pending_.clear();
                                return;
                            }
                        }
                        const char* return_type = "std::uint32_t";
                        switch (fn_kind) {
                            case abi::ReturnKind::U64:
                                return_type = "std::uint64_t";
                                break;
                            case abi::ReturnKind::Double:
                                return_type = "double";
                                break;
                            case abi::ReturnKind::Void:
                                return_type = "void";
                                break;
                            case abi::ReturnKind::U32:
                            case abi::ReturnKind::Unknown:
                            default:
                                return_type = "std::uint32_t";
                                break;
                        }
                        std::string fn_type = std::string(return_type) + "(";
                        bool first_param = true;
                        const auto add_param =
                            [&](bool present, const char* name) {
                                if (!present) return;
                                if (!first_param) fn_type += ", ";
                                first_param = false;
                                fn_type += std::string("std::uint32_t /*") +
                                           name + "*/";
                            };
                        add_param(plan.ecx, "ecx");
                        add_param(plan.edx, "edx");
                        add_param(plan.eax, "eax");
                        add_param(plan.ebx, "ebx");
                        add_param(plan.esi, "esi");
                        add_param(plan.edi, "edi");
                        for (std::size_t k = 0; k < plan.stack_args; ++k) {
                            if (!first_param) fn_type += ", ";
                            first_param = false;
                            fn_type +=
                                "std::uint32_t /*arg" +
                                std::to_string(k) + "*/";
                        }
                        fn_type += ")";
                        std::vector<std::string> arg_exprs;
                        if (plan.ecx) arg_exprs.push_back("ecx");
                        if (plan.edx) arg_exprs.push_back("edx");
                        if (plan.eax) arg_exprs.push_back("eax");
                        if (plan.ebx) arg_exprs.push_back("ebx");
                        if (plan.esi) arg_exprs.push_back("esi");
                        if (plan.edi) arg_exprs.push_back("edi");
                        for (const std::string& expr : stack_exprs) {
                            arg_exprs.push_back(expr);
                        }
                        std::string target_expr = plan.target_expr;
                        if (import_target && plan.resolved_ea != 0) {
                            // The import slot is the single source of the
                            // runtime handle (a reg target may hold the
                            // import-thunk EA, which resolve_fn cannot
                            // dispatch).
                            target_expr = "rt::rd32(" +
                                          hex_u32(static_cast<u32>(
                                              plan.resolved_ea)) +
                                          ")";
                        }
                        std::string call =
                            "rt::resolve_fn<" + fn_type + ">(" +
                            target_expr + ")(";
                        for (std::size_t k = 0; k < arg_exprs.size(); ++k) {
                            if (k != 0) call += ", ";
                            call += arg_exprs[k];
                        }
                        call += ")";
                        if (fn_kind == abi::ReturnKind::Void) {
                            code += kIndent + call + ";\n";
                            // A void tail jump must not fall through into the
                            // next block emitted in address order.
                            code += kIndent + "return;\n";
                        } else {
                            code += kIndent + "return " + call + ";\n";
                        }
                        if (plan.consumes_pending) pending_.clear();
                        return;
                    }
                    detail = fail_detail;
                }
            }
            emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
            add_spot(insn.ea, insn.length, insn.mnemonic, reason,
                     detail,
                     instruction_class(insn), instruction_form(insn),
                     "placeholder");
            states_[index].primary_manual = true;
            emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
            emit_return_value(code);
            return;
        }
        const std::size_t target = block_for_start(*insn.branch_target);
        if (target != kNpos) {
            emit_pending_merge_edge(block_index, target, code, kIndent);
            emit_flag_phi_edge(block_index, target, code, kIndent);
            code += kIndent + "goto " + label_for(blocks_[target].start) +
                    ";\n";
            return;
        }
        if (is_cxx_frame_handler3_funclet_tail(index)) {
            code += kIndent + "rt::manual_trap(" + hex_u32(in_.entry_ea) +
                    ", " + hex_u32(insn.ea) + ", \"jmp\", "
                    "\"seh_cxx_frame_handler3\");\n";
            emit_return_value(code);
            return;
        }
        const TargetInfo info = resolve_target(*insn.branch_target);
        emit_tail_call(index, info, code);
        return;
    }
    if (insn.op != Op::Jcc) return;

    const std::size_t fallthrough = fallthrough_block(block_index);
    const bool target_valid =
        insn.branch == BranchKind::Direct && insn.branch_target.has_value() &&
        block_for_start(*insn.branch_target) != kNpos;
    const auto emit_fallthrough = [&]() {
        if (fallthrough == kNpos) {
            emit_return_value(code);
            note_fallthrough_ = true;
            return;
        }
        emit_pending_merge_edge(block_index, fallthrough, code, kIndent);
        emit_flag_phi_edge(block_index, fallthrough, code, kIndent);
        code += kIndent + "goto " + label_for(blocks_[fallthrough].start) +
                ";\n";
    };

    if (insn.branch != BranchKind::Direct) {
        const Reason reason = Reason::IndirectJump;
        emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
        add_spot(insn.ea, insn.length, insn.mnemonic, reason,
                 "indirect conditional jump not lowered",
                 instruction_class(insn), instruction_form(insn),
                 "manual_branch_not_taken");
        states_[index].primary_manual = true;
        emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
        code += kIndent + "if (false) {}\n";
        emit_fallthrough();
        return;
    }

    Reason reason = Reason::UnknownTarget;
    std::string detail;
    std::string condition;
    bool ok = false;
    if (!target_valid) {
        reason = Reason::UnknownTarget;
        detail = insn.branch_target
                     ? "conditional target " + hex_ea(*insn.branch_target) +
                           " is not a decoded block"
                     : std::string("conditional branch has no target");
    } else {
        const ConsumerPlan& plan = consumer_plans_[index];
        if (!plan.analyzed) {
            reason = Reason::FlagPrevNoProduce;
            detail = "flag source not planned";
        } else if (!plan.ok) {
            reason = plan.reason;
            detail = plan.detail;
        } else {
            std::string cf;
            std::string zf;
            std::string sf;
            std::string of;
            std::string pf;
            bool ready = true;
            const auto take = [&](int b, u8 bit, std::string* out) {
                if (!plan.phi_expr[b].empty()) {
                    *out = plan.phi_expr[b];
                    return;
                }
                const std::size_t src = plan.src[b];
                if (src == kNpos) {
                    ready = false;
                    return;
                }
                const std::string expr =
                    bit_expr_from_info(producer_infos_[src], bit);
                if (expr.empty()) {
                    ready = false;
                    return;
                }
                *out = expr;
            };
            if ((plan.required & kFlagCf) != 0) take(0, kFlagCf, &cf);
            if ((plan.required & kFlagZf) != 0) take(1, kFlagZf, &zf);
            if ((plan.required & kFlagSf) != 0) take(2, kFlagSf, &sf);
            if ((plan.required & kFlagOf) != 0) take(3, kFlagOf, &of);
            if ((plan.required & kFlagPf) != 0) take(4, kFlagPf, &pf);
            if (ready) {
                condition = cond_from_bits(insn.cond, cf, zf, sf, of, pf);
                if (!condition.empty()) ok = true;
            }
            if (!ok) {
                reason = Reason::FlagPrevNoProduce;
                detail = "condition could not be formed from planned sources";
            }
        }
    }
    if (!ok) {
        emit_manual_marker(code, insn.ea, insn.mnemonic, reason);
        add_spot(insn.ea, insn.length, insn.mnemonic, reason, detail,
                 instruction_class(insn), instruction_form(insn),
                 "manual_branch_not_taken");
        states_[index].primary_manual = true;
        emit_manual_trap(code, insn.ea, insn.mnemonic, reason);
        code += kIndent + "if (false) {}\n";
        emit_fallthrough();
        return;
    }
    const std::size_t target = block_for_start(*insn.branch_target);
    code += kIndent + "if (" + strip_outer_parens(condition) + ") {\n";
    emit_pending_merge_edge(block_index, target, code, kIndent + kIndent);
    emit_flag_phi_edge(block_index, target, code, kIndent + kIndent);
    code += kIndent + kIndent + "goto " +
            label_for(blocks_[target].start) + ";\n";
    code += kIndent + "}\n";
    emit_fallthrough();
}

bool Lowerer::lower_instruction(std::size_t index, std::string& out,
                                Reason* fail_reason, std::string* fail_detail) {
    const DecodedInsn& insn = insns_[index];
    const ProducerPlan& plan = producer_plans_[index];
    std::string code;
    const std::size_t saved_counter = temp_counter_;
    const std::size_t saved_pending = pending_.size();
    const auto fail = [&](Reason reason, const std::string& detail) {
        *fail_reason = reason;
        *fail_detail = detail;
        temp_counter_ = saved_counter;
        if (pending_.size() > saved_pending) pending_.resize(saved_pending);
        return false;
    };
    if (insn.flow == FlowClass::Unsupported) {
        return fail(Reason::UnsupportedControlFlow,
                    "unsupported control flow at " + hex_ea(insn.ea));
    }
    if ((insn.op == Op::Call || insn.op == Op::Jmp) &&
        insn.branch == BranchKind::Direct && insn.branch_target &&
        (*insn.branch_target == kAllocaProbeEa ||
         *insn.branch_target == kAllocaProbe8Ea)) {
        return fail(Reason::FrameModified,
                    "dynamic frame allocation call at " + hex_ea(insn.ea));
    }
    const auto assign_temp = [&](const std::string& name,
                                 const std::string& expr) {
        if (name.empty()) return;
        if (plan.cross) {
            code += kIndent + name + " = " + expr + ";\n";
        } else {
            code += kIndent + "std::uint32_t " + name + " = " + expr + ";\n";
        }
    };
    const auto store_info = [&](FlagKind kind, u8 width, u32 count,
                                const std::string& lhs,
                                const std::string& rhs,
                                const std::string& result,
                                const std::string& cf_in) {
        FlagInfo info;
        info.kind = kind;
        info.width = width;
        info.count = count;
        info.lhs = lhs;
        info.rhs = rhs;
        info.result = result;
        info.cf_in = cf_in;
        producer_infos_[index] = info;
    };
    if (is_seh_handler_stub_establisher_frame_load(index)) {
        out += kIndent +
               "edx = 0u; /* seh handler stub establisher frame */\n";
        return true;
    }
    if (const MmxDesc* mmx = find_mmx_desc(insn.mnemonic);
        mmx != nullptr && is_mmx_instruction(insn)) {
        Reason mmx_reason = Reason::FormUnsupported;
        std::string mmx_detail;
        if (!lower_mmx(index, insn, mmx->kind, code, &mmx_reason,
                       &mmx_detail)) {
            return fail(mmx_reason, mmx_detail);
        }
        out += code;
        return true;
    }
    if (const X87Desc* x87 = find_x87_desc(insn.mnemonic)) {
        const X87Action action = classify_x87(insn, *x87);
        if (!action.ok) return fail(action.reason, action.detail);
        Reason x87_reason = Reason::FpOrVector;
        std::string x87_detail;
        if (!lower_x87(index, action, code, &x87_reason, &x87_detail)) {
            return fail(x87_reason, x87_detail);
        }
        out += code;
        return true;
    }
    if (is_supported_atomic_form(insn)) {
        const std::string& mnemonic = insn.mnemonic;
        if (mnemonic.rfind("xchg", 0) == 0) {
            const Operand& first = insn.operands[0];
            const Operand& second = insn.operands[1];
            if (first.kind == OperandKind::Reg &&
                second.kind == OperandKind::Reg) {
                ReadResult a = read_operand(first, insn, false);
                if (!a.ok) return fail(a.reason, a.detail);
                ReadResult b = read_operand(second, insn, false);
                if (!b.ok) return fail(b.reason, b.detail);
                const std::string tmp = new_temp();
                code += kIndent + "std::uint32_t " + tmp + " = " +
                        mask_expr(a.expr, 32) + ";\n";
                if (!assign_gpr(first.reg, mask_expr(b.expr, 32), code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                if (!assign_gpr(second.reg, tmp, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                const Operand& mem = first.kind == OperandKind::Mem ? first
                                                                   : second;
                const Operand& reg = first.kind == OperandKind::Mem ? second
                                                                   : first;
                ReadResult value = read_operand(reg, insn, false);
                if (!value.ok) return fail(value.reason, value.detail);
                const std::string old = new_temp();
                code += kIndent + "std::uint32_t " + old +
                        " = rt::atomic_xchg32(" + read_address(mem.mem) +
                        ", " + mask_expr(value.expr, 32) + ");\n";
                if (!assign_gpr(reg.reg, old, code, fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
        } else if (mnemonic.rfind("xadd", 0) == 0) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const std::string call =
                "rt::atomic_xadd32(" + read_address(dst.mem) + ", " +
                rhs_val + ")";
            std::string old_expr;
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                old_expr = plan.lhs_temp;
            } else {
                old_expr = new_temp();
                code += kIndent + "std::uint32_t " + old_expr + " = " +
                        call + ";\n";
            }
            if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + old_expr + " + " + rhs_val + ")");
            }
            if (!assign_gpr(src.reg, old_expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            store_info(FlagKind::Add, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else if (mnemonic.rfind("cmpxchg", 0) == 0) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult desired = read_operand(src, insn, false);
            if (!desired.ok) return fail(desired.reason, desired.detail);
            const std::string desired_val = mask_expr(desired.expr, 32);
            if (plan.need_lhs) assign_temp(plan.lhs_temp, "eax");
            const std::string lhs_expr =
                plan.need_lhs ? plan.lhs_temp : std::string("eax");
            const std::string res = new_temp();
            code += kIndent + "rt::cmpxchg_result " + res +
                    " = rt::atomic_cmpxchg32(" + read_address(dst.mem) +
                    ", eax, " + desired_val + ");\n";
            std::string old_expr;
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, res + ".old_value");
                old_expr = plan.rhs_temp;
            } else {
                old_expr = new_temp();
                code += kIndent + "std::uint32_t " + old_expr + " = " + res +
                        ".old_value;\n";
            }
            if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + lhs_expr + " - " + old_expr + ")");
            }
            code += kIndent + "if (!" + res + ".exchanged) {\n" + kIndent +
                    kIndent + "eax = " + old_expr + ";\n" + kIndent + "}\n";
            store_info(FlagKind::Cmp, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else if (insn.lock &&
                   (insn.op == Op::Inc || insn.op == Op::Dec)) {
            const Operand& dst = insn.operands[0];
            const bool inc = insn.op == Op::Inc;
            const std::string call =
                std::string("rt::atomic_") + (inc ? "inc32(" : "dec32(") +
                read_address(dst.mem) + ")";
            const std::string delta =
                inc ? " + 0x00000001u" : " - 0x00000001u";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                if (plan.need_result) {
                    assign_temp(plan.result_temp,
                                "(" + plan.lhs_temp + delta + ")");
                }
            } else if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + call + delta + ")");
            } else {
                code += kIndent + call + ";\n";
            }
            store_info(inc ? FlagKind::Inc : FlagKind::Dec, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        } else {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const char* helper = "add32";
            const char* op_text = " + ";
            FlagKind kind = FlagKind::Add;
            switch (insn.op) {
                case Op::Add:
                    helper = "add32";
                    op_text = " + ";
                    kind = FlagKind::Add;
                    break;
                case Op::Sub:
                    helper = "sub32";
                    op_text = " - ";
                    kind = FlagKind::Sub;
                    break;
                case Op::And:
                    helper = "and32";
                    op_text = " & ";
                    kind = FlagKind::And;
                    break;
                case Op::Or:
                    helper = "or32";
                    op_text = " | ";
                    kind = FlagKind::Or;
                    break;
                case Op::Xor:
                    helper = "xor32";
                    op_text = " ^ ";
                    kind = FlagKind::Xor;
                    break;
                default:
                    break;
            }
            const std::string call =
                std::string("rt::atomic_") + helper + "(" +
                read_address(dst.mem) + ", " + rhs_val + ")";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, call);
                if (plan.need_result) {
                    assign_temp(plan.result_temp, "(" + plan.lhs_temp +
                                                      op_text + rhs_val +
                                                      ")");
                }
            } else if (plan.need_result) {
                assign_temp(plan.result_temp,
                            "(" + call + op_text + rhs_val + ")");
            } else {
                code += kIndent + call + ";\n";
            }
            store_info(kind, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
        }
        out += code;
        return true;
    }
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (!string_op_lowerable(insn, string_plan,
                                 function_contains_std(insns_))) {
            return fail(Reason::StringOp, "string instruction");
        }
        const std::string width_text = std::to_string(string_plan.width);
        const std::string step =
            hex_u32(static_cast<u32>(string_plan.width / 8u));
        const bool rep = string_plan.rep == 0xF3;
        const auto emit_step = [&](const std::string& indent) {
            if (string_plan.kind == StringOpKind::Movs) {
                code += indent + "rt::wr" + width_text + "(edi, rt::rd" +
                        width_text + "(esi));\n";
                code += indent + "esi = (esi + " + step + ");\n";
                code += indent + "edi = (edi + " + step + ");\n";
            } else {
                code += indent + "rt::wr" + width_text + "(edi, " +
                        mask_expr("eax", string_plan.width) + ");\n";
                code += indent + "edi = (edi + " + step + ");\n";
            }
        };
        if (rep) {
            code += kIndent + "while (ecx != 0x00000000u) {\n";
            emit_step(kIndent + kIndent);
            code += kIndent + kIndent + "ecx = (ecx - 0x00000001u);\n";
            code += kIndent + "}\n";
        } else {
            emit_step(kIndent);
        }
        out += code;
        return true;
    }
    if (is_pause_hint(insn)) {
        out += kIndent + "// pause (spin-wait hint)\n";
        return true;
    }
    if (is_cpuid_insn(insn)) {
        const std::string res = new_temp();
        code += kIndent + "rt::cpuid_result " + res + " = rt::cpuid(eax);\n";
        code += kIndent + "eax = " + res + ".eax;\n";
        code += kIndent + "ebx = " + res + ".ebx;\n";
        code += kIndent + "ecx = " + res + ".ecx;\n";
        code += kIndent + "edx = " + res + ".edx;\n";
        out += code;
        return true;
    }
    switch (insn.op) {
        case Op::Mov: {
            if (dyn_esp_read_insns_.count(index) != 0) {
                const Operand& dst = insn.operands[0];
                if (dst.kind == OperandKind::Reg) {
                    if (!assign_gpr(dst.reg, "dyn_esp", code, fail_reason,
                                    fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                } else {
                    if (!write_memory(dst, "dyn_esp", insn, code, fail_reason,
                                      fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                }
                break;
            }
            if (insn.operand_count == 2 &&
                insn.operands[1].kind == OperandKind::Reg &&
                insn.operands[1].reg.cls == RegClass::Gpr32 &&
                insn.operands[1].reg.index == 4 &&
                !pending_.empty() &&
                pending_.back().is_addr_slot &&
                !pending_.back().value.empty()) {
                const Operand& dst = insn.operands[0];
                if (dst.kind == OperandKind::Reg &&
                    dst.reg.cls == RegClass::Gpr32 &&
                    dst.reg.index != 4) {
                    if (!assign_gpr(dst.reg, pending_.back().value,
                                    code, fail_reason, fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                    break;
                }
                if (dst.kind == OperandKind::Mem &&
                    dst.width_bits == 32 &&
                    insn.address_width_bits == 32 &&
                    dst.mem.address_width_bits == 32 &&
                    !insn.lock && insn.rep == 0 &&
                    insn.seg_override == SegOverride::None &&
                    dst.mem.has_base &&
                    dst.mem.base.cls == RegClass::Gpr32 &&
                    dst.mem.base.index == 5 &&
                    !dst.mem.has_index &&
                    dst.mem.disp < 0) {
                    if (!write_memory(dst, pending_.back().value, insn, code,
                                      fail_reason, fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                    break;
                }
            }
            const auto slot_it = esp_slot_by_mov_.find(index);
            if (slot_it != esp_slot_by_mov_.end()) {
                const EspSlotAlloc& alloc = esp_slot_allocs_[slot_it->second];
                const std::string slot_expr =
                    "(rt::frame_base() + " +
                    hex_u32(static_cast<u32>(0u - alloc.frame_neg_offset)) +
                    ")";
                if (!assign_gpr(insn.operands[0].reg, slot_expr, code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                break;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string masked = mask_expr(value.expr, dst.width_bits);
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, masked, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, masked, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Movzx: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string masked =
                "(" + value.expr + " & " + hex_u32(width_mask(src.width_bits)) +
                ")";
            if (!assign_gpr(dst.reg, masked, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Not: {
            const Operand& dst = insn.operands[0];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            const std::string lhs_val = mask_expr(old.expr, width);
            const std::string expr = "(~" + lhs_val + ")";
            const std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + hex_u32(mask) + ")";
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, result_expr, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, result_expr, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Movsx: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const u8 width = src.width_bits;
            const std::string masked = mask_expr(value.expr, width);
            std::string expr;
            if (width == 8) {
                expr =
                    "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                    "static_cast<std::int8_t>(" +
                    masked + ")))";
            } else {
                expr =
                    "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                    "static_cast<std::int16_t>(" +
                    masked + ")))";
            }
            if (!assign_gpr(dst.reg, expr, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Lea: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const MemPlan plan = plan_memory(insn, src, true);
            if (!plan.ok) {
                *fail_reason = plan.reason;
                *fail_detail = plan.detail;
                return false;
            }
            std::string address;
            if (plan.kind == MemPlan::Kind::FrameIndexed) {
                if (!frame_buffer_mode_) {
                    *fail_reason = Reason::FrameSlotUnknown;
                    *fail_detail = "frame indexed LEA without frame buffer";
                    return false;
                }
                address =
                    "rt::addr32(&frame_buf[" +
                    frame_indexed_offset_expr(plan.index_reg, plan.index_disp,
                                              plan.index_scale, 0) +
                    "])";
            } else if (plan.kind == MemPlan::Kind::FrameLocal) {
                if (frame_buffer_mode_) {
                    const auto off = frame_buffer_offset(
                        static_cast<std::int32_t>(plan.frame_offset), 0);
                    if (!off.has_value()) {
                        *fail_reason = Reason::FrameSlotUnknown;
                        *fail_detail = "frame buffer address out of range";
                        return false;
                    }
                    address =
                        "rt::addr32(&frame_buf[" + hex_compact(*off) + "])";
                } else {
                    u32 shift_bits = 0;
                    const PromotedLocalSlot* slot = find_promoted_local(
                        static_cast<std::int32_t>(plan.frame_offset), 8,
                        &shift_bits);
                    if (slot != nullptr) {
                        address = "rt::addr32(&" + slot->name + ")";
                        if (shift_bits != 0) {
                            address = "(" + address + " + " +
                                      hex_u32(shift_bits / 8u) + ")";
                        }
                    } else {
                        address = "(rt::frame_base() + " +
                                  hex_u32(plan.frame_offset) + ")";
                    }
                }
            } else if (plan.kind == MemPlan::Kind::StackParam) {
                const auto packed_it =
                    packed_args_active_
                        ? packed_args_slots_.find(plan.stack_off)
                        : packed_args_slots_.end();
                const auto arg_buf_it =
                    frame_buffer_mode_
                        ? fuzzy_sp_arg_buf_off_.find(plan.stack_off)
                        : fuzzy_sp_arg_buf_off_.end();
                if (packed_it != packed_args_slots_.end()) {
                    address = "rt::addr32(&packed_args[" +
                              hex_compact(packed_it->second.offset +
                                          plan.byte_offset) +
                              "])";
                } else if (arg_buf_it != fuzzy_sp_arg_buf_off_.end()) {
                    address = "rt::addr32(&frame_buf[" +
                              hex_compact(arg_buf_it->second.offset +
                                          plan.byte_offset) +
                              "])";
                } else {
                    const std::string name =
                        "arg" + std::to_string(plan.stack_off / 4u);
                    if (abi_ != nullptr &&
                        abi_->varargs_min_fixed_slots != 0 &&
                        (plan.stack_off / 4u) ==
                            abi_->varargs_min_fixed_slots) {
                        address = name;
                    } else {
                        address = "rt::addr32(&" + name + ")";
                    }
                    if (plan.byte_offset != 0) {
                        address = "(" + address + " + " +
                                  hex_u32(plan.byte_offset) + ")";
                    }
                }
            } else {
                address = read_address(src.mem);
            }
            if (!assign_gpr(dst.reg, address, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Cdq: {
            code += kIndent +
                    "edx = (static_cast<std::int32_t>(eax) < 0) ? "
                    "0xffffffffu : 0x00000000u;\n";
            break;
        }
        case Op::Cmp:
        case Op::Test: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult lhs = read_operand(dst, insn, false);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, width);
            std::string rhs_val = mask_expr(rhs.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            std::string result;
            if (plan.need_result) {
                std::string expr =
                    insn.op == Op::Cmp
                        ? "(" + lhs_val + " - " + rhs_val + ")"
                        : "(" + lhs_val + " & " + rhs_val + ")";
                if (width != 32) {
                    expr = "(" + expr + " & " + hex_u32(mask) + ")";
                }
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            store_info(insn.op == Op::Cmp ? FlagKind::Cmp : FlagKind::Test,
                       width, 0, plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(), result,
                       std::string());
            break;
        }
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Sbb:
        case Op::Adc: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            std::string cf_in;
            if (insn.op == Op::Sbb || insn.op == Op::Adc) {
                const ConsumerPlan& cp = consumer_plans_[index];
                const std::string op_text =
                    insn.op == Op::Sbb ? "sbb" : "adc";
                if (!cp.analyzed) {
                    return fail(Reason::FlagPrevNoProduce,
                                op_text + " CF source was not planned");
                }
                if (!cp.ok) return fail(cp.reason, cp.detail);
                if (!cf_from_plan(index, &cf_in)) {
                    return fail(Reason::FlagPrevNoProduce,
                                op_text + " CF source expression unavailable");
                }
            }
            ReadResult lhs = read_operand(dst, insn, false);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_operand(src, insn, false);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, width);
            std::string rhs_val = mask_expr(rhs.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            std::string expr;
            switch (insn.op) {
                case Op::Add: expr = "(" + lhs_val + " + " + rhs_val + ")"; break;
                case Op::Sub: expr = "(" + lhs_val + " - " + rhs_val + ")"; break;
                case Op::And: expr = "(" + lhs_val + " & " + rhs_val + ")"; break;
                case Op::Or: expr = "(" + lhs_val + " | " + rhs_val + ")"; break;
                case Op::Xor: expr = "(" + lhs_val + " ^ " + rhs_val + ")"; break;
                case Op::Sbb:
                    expr = "(" + lhs_val + " - " + rhs_val + " - (" + cf_in +
                           " ? 0x00000001u : 0x00000000u))";
                    break;
                case Op::Adc:
                    expr = "(" + lhs_val + " + " + rhs_val + " + (" + cf_in +
                           " ? 0x00000001u : 0x00000000u))";
                    break;
                default: break;
            }
            std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + hex_u32(mask) + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            FlagKind kind = FlagKind::Add;
            if (insn.op == Op::Sub) kind = FlagKind::Sub;
            if (insn.op == Op::And) kind = FlagKind::And;
            if (insn.op == Op::Or) kind = FlagKind::Or;
            if (insn.op == Op::Xor) kind = FlagKind::Xor;
            if (insn.op == Op::Sbb) kind = FlagKind::Sbb;
            if (insn.op == Op::Adc) kind = FlagKind::Adc;
            store_info(kind, width, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(), result,
                       cf_in);
            break;
        }
        case Op::Inc:
        case Op::Dec:
        case Op::Neg: {
            const Operand& dst = insn.operands[0];
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            std::string lhs_val = mask_expr(old.expr, width);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            std::string expr;
            if (insn.op == Op::Inc) {
                expr = "(" + lhs_val + " + 0x00000001u)";
            } else if (insn.op == Op::Dec) {
                expr = "(" + lhs_val + " - 0x00000001u)";
            } else {
                expr = "(0x00000000u - " + lhs_val + ")";
            }
            std::string result_expr =
                width == 32 ? expr : "(" + expr + " & " + hex_u32(mask) + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(insn.op == Op::Inc
                           ? FlagKind::Inc
                           : (insn.op == Op::Dec ? FlagKind::Dec
                                                 : FlagKind::Neg),
                       width, 0, plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), result, std::string());
            break;
        }
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const bool variable = src.kind == OperandKind::Reg;
            const u8 width = dst.width_bits;
            const u32 mask = width_mask(width);
            u32 count = 0;
            if (!variable) {
                count = static_cast<u32>(src.imm) & 31u;
                if (count == 0) {
                    // Shift/rotate by zero leaves destination and flags
                    // untouched.
                    break;
                }
            }
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            // 8/16-bit sources can be uint8_t/uint16_t; convert to uint32_t
            // before shifting so the shift cannot overflow a promoted int.
            std::string lhs_val =
                width == 32 ? old.expr
                            : "static_cast<std::uint32_t>(" + old.expr + ")";
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            const std::string shift_expr =
                variable ? "(ecx & 0x0000001fu)" : hex_u32(count);
            std::string expr;
            if (insn.op == Op::Shl) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + ") << " +
                       shift_expr + ")";
            } else if (insn.op == Op::Shr) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + ") >> " +
                       shift_expr + ")";
            } else if (insn.op == Op::Sar) {
                std::string signed_lhs = "static_cast<std::int32_t>(" +
                                         lhs_val + ")";
                if (width == 8) {
                    signed_lhs =
                        "static_cast<std::int32_t>(static_cast<std::int8_t>(" +
                        lhs_val + "))";
                } else if (width == 16) {
                    signed_lhs =
                        "static_cast<std::int32_t>(static_cast<std::int16_t>(" +
                        lhs_val + "))";
                }
                expr = "static_cast<std::uint32_t>(" + signed_lhs + " >> " +
                       shift_expr + ")";
            } else if (variable) {
                // std::rotl/std::rotr reduce the count modulo the operand
                // width and define count == 0 as the unchanged value without
                // UB.
                const char* rotate =
                    insn.op == Op::Ror ? "std::rotr" : "std::rotl";
                const char* uint_ty =
                    width == 8 ? "std::uint8_t"
                               : (width == 16 ? "std::uint16_t"
                                              : "std::uint32_t");
                expr =
                    "static_cast<std::uint32_t>(" + std::string(rotate) + "("
                    "static_cast<" + std::string(uint_ty) + ">(" +
                    lhs_val + "), static_cast<int>(" + shift_expr + ")))";
            } else {
                const u32 eff_count = count & (width - 1u);
                if (eff_count == 0) {
                    expr = lhs_val;
                } else if (insn.op == Op::Ror) {
                    expr = "static_cast<std::uint32_t>((" + lhs_val + " >> " +
                           hex_u32(eff_count) + ") | (" + lhs_val + " << " +
                           hex_u32(width - eff_count) + "))";
                } else {
                    expr = "static_cast<std::uint32_t>((" + lhs_val + " << " +
                           hex_u32(eff_count) + ") | (" + lhs_val + " >> " +
                           hex_u32(width - eff_count) + "))";
                }
            }
            if (width != 32) {
                expr = "(" + expr + " & " + hex_u32(mask) + ")";
            }
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            // Variable and 8/16-bit shifts deliberately provide no static
            // flag expressions (flag_effect_for writes all bits with no
            // defines), so only the statically-known 32-bit forms record a
            // producer that a consumer could ever reference.
            if (!variable && width == 32) {
                FlagKind kind = FlagKind::Shl;
                if (insn.op == Op::Shr) kind = FlagKind::Shr;
                if (insn.op == Op::Sar) kind = FlagKind::Sar;
                if (insn.op == Op::Rol) kind = FlagKind::Rol;
                if (insn.op == Op::Ror) kind = FlagKind::Ror;
                store_info(kind, 32, count,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           std::string(), result, std::string());
            }
            break;
        }
        case Op::Shld:
        case Op::Shrd: {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const Operand& count_op = insn.operands[2];
            const bool variable = count_op.kind == OperandKind::Reg;
            u32 count = 0;
            if (!variable) {
                count = static_cast<u32>(count_op.imm) & 31u;
                if (count == 0) break;
            }
            ReadResult lhs = read_reg(dst.reg);
            if (!lhs.ok) return fail(lhs.reason, lhs.detail);
            ReadResult rhs = read_reg(src.reg);
            if (!rhs.ok) return fail(rhs.reason, rhs.detail);
            std::string lhs_val = mask_expr(lhs.expr, 32);
            const std::string rhs_val = mask_expr(rhs.expr, 32);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            std::string expr;
            if (variable) {
                const std::string n = "(ecx & 0x0000001fu)";
                if (insn.op == Op::Shld) {
                    expr = "static_cast<std::uint32_t>((" + n +
                           " == 0x00000000u ? (" + lhs_val + ") : ((" +
                           lhs_val + " << " + n + ") | (" + rhs_val +
                           " >> (0x00000020u - " + n + ")))))";
                } else {
                    expr = "static_cast<std::uint32_t>((" + n +
                           " == 0x00000000u ? (" + lhs_val + ") : ((" +
                           lhs_val + " >> " + n + ") | (" + rhs_val +
                           " << (0x00000020u - " + n + ")))))";
                }
            } else if (insn.op == Op::Shld) {
                expr = "static_cast<std::uint32_t>((" + lhs_val + " << " +
                       hex_u32(count) + ") | (" + rhs_val + " >> " +
                       hex_u32(32u - count) + "))";
            } else {
                expr = "static_cast<std::uint32_t>((" + lhs_val + " >> " +
                       hex_u32(count) + ") | (" + rhs_val + " << " +
                       hex_u32(32u - count) + "))";
            }
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, expr);
                result = plan.result_temp;
            }
            const std::string written = plan.need_result ? result : expr;
            if (!assign_gpr(dst.reg, written, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            if (!variable) {
                store_info(insn.op == Op::Shld ? FlagKind::Shld
                                               : FlagKind::Shrd,
                           32, count,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           std::string(), result, std::string());
            }
            break;
        }
        case Op::Rcr: {
            const Operand& dst = insn.operands[0];
            const Operand& count_op = insn.operands[1];
            const u32 count = static_cast<u32>(count_op.imm) & 31u;
            if (count == 0) break;
            const ConsumerPlan& cp = consumer_plans_[index];
            if (!cp.analyzed) {
                return fail(Reason::FlagPrevNoProduce,
                            "rcr CF source was not planned");
            }
            if (!cp.ok) return fail(cp.reason, cp.detail);
            std::string cf_in;
            if (!cf_from_plan(index, &cf_in)) {
                return fail(Reason::FlagPrevNoProduce,
                            "rcr CF source expression unavailable");
            }
            ReadResult old = read_operand(dst, insn, false);
            if (!old.ok) return fail(old.reason, old.detail);
            std::string lhs_val = mask_expr(old.expr, 32);
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            const std::string shifted = new_temp();
            code += kIndent + "std::uint64_t " + shifted +
                    " = (static_cast<std::uint64_t>(" + cf_in +
                    " ? 0x00000001u : 0x00000000u) << 0x00000020u) | "
                    "static_cast<std::uint64_t>(" +
                    lhs_val + ");\n";
            const std::string rotated = new_temp();
            const u64 low_mask = (u64{1} << count) - 1u;
            code += kIndent + "std::uint64_t " + rotated + " = (" +
                    shifted + " >> " + hex_u32(count) + ") | ((" + shifted +
                    " & " + hex_u64(low_mask) + ") << " +
                    hex_u32(33u - count) + ");\n";
            const std::string result_expr =
                "static_cast<std::uint32_t>(" + rotated + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, result_expr);
                result = plan.result_temp;
            }
            const std::string written =
                plan.need_result ? result : result_expr;
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, written, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, written, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(FlagKind::Rcr, 32, count,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), result, cf_in);
            break;
        }
        case Op::Sahf: {
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp,
                            "((eax >> 0x00000008u) & 0x000000ffu)");
            }
            store_info(FlagKind::Sahf, 32, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       std::string(), std::string(), std::string());
            break;
        }
        case Op::Xlat: {
            if (!assign_gpr({RegClass::Gpr8, 0},
                            "rt::rd8((ebx + (eax & 0x000000ffu)))", code,
                            fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc: {
            const Operand& dst = insn.operands[0];
            const Operand& bit_op = insn.operands[1];
            std::string index;
            if (bit_op.kind == OperandKind::Imm) {
                index = hex_u32(static_cast<u32>(bit_op.imm));
            } else {
                ReadResult bit_reg = read_reg(bit_op.reg);
                if (!bit_reg.ok) return fail(bit_reg.reason, bit_reg.detail);
                index = mask_expr(bit_reg.expr, 32);
            }
            const std::string bit_index =
                "(" + index + " & 0x0000001fu)";
            const bool mem_dst = dst.kind == OperandKind::Mem;
            std::string lhs;
            std::string address;
            const char* segment = nullptr;
            if (mem_dst) {
                const MemPlan mem_plan = plan_memory(insn, dst, false);
                if (!mem_plan.ok) {
                    return fail(mem_plan.reason, mem_plan.detail);
                }
                if (mem_plan.kind == MemPlan::Kind::Segment) {
                    segment = segment_helper_name(mem_plan.segment);
                    if (segment == nullptr) {
                        return fail(Reason::SegmentOverride,
                                    "segment helper unavailable");
                    }
                } else if (mem_plan.kind != MemPlan::Kind::General) {
                    return fail(Reason::FormUnsupported,
                                "bit test memory form");
                }
                const std::string word_offset =
                    "(static_cast<std::uint32_t>(static_cast<std::int32_t>(" +
                    index + ") >> 0x00000005u) * 0x00000004u)";
                address =
                    "(" + read_address(dst.mem) + " + " + word_offset + ")";
                const std::string old = new_temp();
                if (segment == nullptr) {
                    code += kIndent + "std::uint32_t " + old +
                            " = rt::rd32(" + address + ");\n";
                } else {
                    code += kIndent + "std::uint32_t " + old +
                            " = rt::" + std::string(segment) + "_read32(" +
                            address + ");\n";
                }
                lhs = old;
            } else {
                ReadResult lhs_reg = read_reg(dst.reg);
                if (!lhs_reg.ok) {
                    return fail(lhs_reg.reason, lhs_reg.detail);
                }
                lhs = mask_expr(lhs_reg.expr, 32);
            }
            const std::string bit_expr =
                "((" + lhs + " >> " + bit_index +
                ") & 0x00000001u)";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, bit_expr);
                result = plan.result_temp;
            }
            if (insn.op != Op::Bt) {
                const std::string mask =
                    "(0x00000001u << " + bit_index + ")";
                std::string modified;
                if (insn.op == Op::Bts) {
                    modified = "(" + lhs + " | " + mask + ")";
                } else if (insn.op == Op::Btr) {
                    modified = "(" + lhs + " & ~" + mask + ")";
                } else {
                    modified = "(" + lhs + " ^ " + mask + ")";
                }
                if (mem_dst) {
                    const std::string written =
                        "static_cast<std::uint32_t>(" + modified + ")";
                    if (segment == nullptr) {
                        code += kIndent + "rt::wr32(" + address + ", " +
                                written + ");\n";
                    } else {
                        code += kIndent + "rt::" + std::string(segment) +
                                "_write32(" + address + ", " + written +
                                ");\n";
                    }
                } else if (!assign_gpr(dst.reg, modified, code, fail_reason,
                                       fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            store_info(FlagKind::Bt, 32, 0, std::string(), std::string(),
                       result, std::string());
            break;
        }
        case Op::Cwde: {
            code += kIndent +
                    "eax = static_cast<std::uint32_t>("
                    "static_cast<std::int32_t>("
                    "static_cast<std::int16_t>(eax & 0x0000ffffu)));\n";
            break;
        }
        case Op::Cbw: {
            const std::string expr =
                "static_cast<std::uint32_t>(static_cast<std::int32_t>("
                "static_cast<std::int8_t>(eax & 0x000000ffu)))";
            if (!assign_gpr({RegClass::Gpr16, 0}, expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Cwd: {
            const std::string expr =
                "((eax & 0x00008000u) ? 0x0000ffffu : 0x00000000u)";
            if (!assign_gpr({RegClass::Gpr16, 2}, expr, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Bswap: {
            const Operand& dst = insn.operands[0];
            ReadResult old = read_reg(dst.reg);
            if (!old.ok) return fail(old.reason, old.detail);
            const std::string x = mask_expr(old.expr, 32);
            const std::string expr =
                "static_cast<std::uint32_t>(((" + x +
                " & 0x000000ffu) << 0x00000018u) | ((" + x +
                " & 0x0000ff00u) << 0x00000008u) | ((" + x +
                " & 0x00ff0000u) >> 0x00000008u) | ((" + x +
                " & 0xff000000u) >> 0x00000018u))";
            if (!assign_gpr(dst.reg, expr, code, fail_reason, fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            break;
        }
        case Op::Imul: {
            if (insn.operand_count == 1) {
                const Operand& src = insn.operands[0];
                ReadResult rhs = read_operand(src, insn, false);
                if (!rhs.ok) return fail(rhs.reason, rhs.detail);
                std::string lhs_val = "eax";
                std::string rhs_val = mask_expr(rhs.expr, 32);
                if (plan.need_lhs) {
                    assign_temp(plan.lhs_temp, lhs_val);
                    lhs_val = plan.lhs_temp;
                }
                if (plan.need_rhs) {
                    assign_temp(plan.rhs_temp, rhs_val);
                    rhs_val = plan.rhs_temp;
                }
                const std::string product = new_temp();
                code += kIndent + "std::int64_t " + product +
                        " = static_cast<std::int64_t>("
                        "static_cast<std::int32_t>(" +
                        lhs_val + ")) * static_cast<std::int64_t>("
                        "static_cast<std::int32_t>(" +
                        rhs_val + "));\n";
                const std::string low_expr =
                    "static_cast<std::uint32_t>(static_cast<std::uint64_t>(" +
                    product + ") & 0xffffffffu)";
                std::string result;
                if (plan.need_result) {
                    assign_temp(plan.result_temp, low_expr);
                    result = plan.result_temp;
                }
                code += kIndent + "eax = " +
                        (plan.need_result ? result : low_expr) + ";\n";
                code += kIndent +
                        "edx = static_cast<std::uint32_t>("
                        "static_cast<std::uint64_t>(" +
                        product + ") >> 0x00000020u);\n";
                store_info(FlagKind::Imul, 32, 0,
                           plan.need_lhs ? plan.lhs_temp : std::string(),
                           plan.need_rhs ? plan.rhs_temp : std::string(),
                           plan.need_result ? plan.result_temp : std::string(),
                           std::string());
                break;
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const u8 width = dst.width_bits;
            std::string lhs_val;
            std::string rhs_val;
            if (insn.operand_count == 2) {
                ReadResult lhs = read_operand(dst, insn, false);
                if (!lhs.ok) return fail(lhs.reason, lhs.detail);
                ReadResult rhs = read_operand(src, insn, false);
                if (!rhs.ok) return fail(rhs.reason, rhs.detail);
                lhs_val = mask_expr(lhs.expr, width);
                rhs_val = mask_expr(rhs.expr, width);
            } else {
                ReadResult lhs = read_operand(src, insn, false);
                if (!lhs.ok) return fail(lhs.reason, lhs.detail);
                lhs_val = mask_expr(lhs.expr, width);
                rhs_val = hex_u32(
                    static_cast<u32>(insn.operands[2].imm) & width_mask(width));
            }
            if (plan.need_lhs) {
                assign_temp(plan.lhs_temp, lhs_val);
                lhs_val = plan.lhs_temp;
            }
            if (plan.need_rhs) {
                assign_temp(plan.rhs_temp, rhs_val);
                rhs_val = plan.rhs_temp;
            }
            const std::string product_expr =
                "(" + lhs_val + " * " + rhs_val + ")";
            std::string result;
            if (plan.need_result) {
                assign_temp(plan.result_temp, product_expr);
                result = plan.result_temp;
            }
            const std::string written =
                plan.need_result ? result : product_expr;
            if (!assign_gpr(dst.reg, written, code, fail_reason,
                            fail_detail)) {
                temp_counter_ = saved_counter;
                return false;
            }
            store_info(FlagKind::Imul, width, 0,
                       plan.need_lhs ? plan.lhs_temp : std::string(),
                       plan.need_rhs ? plan.rhs_temp : std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
            break;
        }
        case Op::Mul: {
            const Operand& src = insn.operands[0];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string product = new_temp();
            code += kIndent + "std::uint64_t " + product +
                    " = static_cast<std::uint64_t>(eax) * "
                    "static_cast<std::uint64_t>(" +
                    mask_expr(value.expr, 32) + ");\n";
            std::string high;
            if (plan.need_result) {
                high = plan.result_temp;
                assign_temp(high, "static_cast<std::uint32_t>(" + product +
                                      " >> 0x00000020u)");
            } else {
                high = new_temp();
                code += kIndent + "std::uint32_t " + high +
                        " = static_cast<std::uint32_t>(" + product +
                        " >> 0x00000020u);\n";
            }
            code += kIndent + "eax = static_cast<std::uint32_t>(" + product +
                    " & 0xffffffffu);\n";
            code += kIndent + "edx = " + high + ";\n";
            store_info(FlagKind::Mul, 32, 0, std::string(), std::string(),
                       plan.need_result ? plan.result_temp : std::string(),
                       std::string());
            break;
        }
        case Op::Div:
        case Op::Idv: {
            const Operand& src = insn.operands[0];
            ReadResult value = read_operand(src, insn, false);
            if (!value.ok) return fail(value.reason, value.detail);
            const std::string res = new_temp();
            code += kIndent + "rt::div_result " + res + " = rt::" +
                    (insn.op == Op::Div ? "udiv32" : "sdiv32") + "(edx, eax, " +
                    mask_expr(value.expr, 32) + ");\n";
            code += kIndent + "eax = " + res + ".quotient;\n";
            code += kIndent + "edx = " + res + ".remainder;\n";
            break;
        }
        case Op::Setcc: {
            const Operand& dst = insn.operands[0];
            const ConsumerPlan& cp = consumer_plans_[index];
            if (!cp.analyzed) {
                return fail(Reason::FlagPrevNoProduce,
                            "setcc flag source was not planned");
            }
            if (!cp.ok) return fail(cp.reason, cp.detail);
            std::string condition;
            if (!condition_from_plan(index, &condition)) {
                return fail(Reason::FlagPrevNoProduce,
                            "setcc condition could not be formed");
            }
            const std::string value =
                "((" + strip_outer_parens(condition) + ") ? 0x00000001u : "
                "0x00000000u)";
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, value, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                if (!write_memory(dst, value, insn, code, fail_reason,
                                  fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            }
            break;
        }
        case Op::Push: {
            const Operand& src = insn.operands[0];
            std::string value;
            if (src.kind == OperandKind::Imm) {
                value = hex_u32(static_cast<u32>(src.imm));
            } else {
                ReadResult read = read_operand(src, insn, false);
                if (!read.ok) return fail(read.reason, read.detail);
                value = read.expr;
                if (src.width_bits == 16) {
                    value = "(" + value + " & 0x0000ffffu)";
                }
            }
            emit_push_snapshot(index, value, code);
            pending_.push_back(pending_from_index(index));
            break;
        }
        case Op::Pop: {
            if (pending_.empty() || pending_.back().is_addr_slot) {
                if (pending_.empty() && index < caller_cleanup_discard_.size() &&
                    caller_cleanup_discard_[index]) {
                    // A cross-block caller-cleanup slot whose pop target was
                    // proven dead (or an ambiguous join slot for a dead
                    // volatile register): consume the stack slot and discard
                    // the value. Never read an unmaterialized cross-block
                    // snapshot here.
                    if (!is_plain_r32_pop(insn, nullptr)) {
                        return fail(Reason::PopWithoutPush,
                                    "discard pop is not r32");
                    }
                    code += kIndent + "// " +
                            comment_safe("caller-cleanup discard: " +
                                         insn.mnemonic + " @" +
                                         hex_ea(insn.ea)) +
                            "\n";
                    break;
                }
                const CallerCleanupPhi phi_slot =
                    index < caller_cleanup_phi_.size()
                        ? caller_cleanup_phi_[index]
                        : CallerCleanupPhi{};
                if (phi_slot.block != kNpos && phi_slot.slot != kNpos) {
                    if (!is_plain_r32_pop(insn, nullptr)) {
                        return fail(Reason::PopWithoutPush,
                                    "caller-cleanup phi pop is not r32");
                    }
                    if (phi_slot.block >= blocks_.size() ||
                        phi_slot.block >= pending_merge_join_.size() ||
                        !pending_merge_join_[phi_slot.block] ||
                        phi_slot.block >= pending_merge_arity_.size() ||
                        phi_slot.slot >= pending_merge_arity_[phi_slot.block]) {
                        return fail(Reason::PopWithoutPush,
                                    "caller-cleanup phi not declared");
                    }
                    const std::string value =
                        pending_phi_name(blocks_[phi_slot.block].start,
                                         phi_slot.slot);
                    const Operand& dst = insn.operands[0];
                    if (!assign_gpr(dst.reg, value, code, fail_reason,
                                    fail_detail)) {
                        temp_counter_ = saved_counter;
                        return false;
                    }
                    break;
                }
                const std::size_t push_index =
                    index < caller_cleanup_push_.size()
                        ? caller_cleanup_push_[index]
                        : kNpos;
                if (push_index == kNpos || !is_plain_r32_pop(insn, nullptr)) {
                    return fail(Reason::PopWithoutPush,
                                "pop with no matching push");
                }
                if (push_index >= insn_push_temp_.size() ||
                    insn_push_temp_[push_index] == kNpos) {
                    return fail(Reason::PopWithoutPush,
                                "caller-cleanup snapshot not materialized");
                }
                const std::string value =
                    "p" + std::to_string(insn_push_temp_[push_index]);
                const Operand& dst = insn.operands[0];
                if (!assign_gpr(dst.reg, value, code, fail_reason,
                                fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
                break;
            }
            const PendingEntry entry = pending_.back();
            const Operand& dst = insn.operands[0];
            if (dst.kind == OperandKind::Reg) {
                if (!assign_gpr(dst.reg, pending_entry_value_expr(entry), code,
                                fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else if (dst.kind == OperandKind::Mem) {
                if (!write_memory(dst, pending_entry_value_expr(entry), insn,
                                  code, fail_reason, fail_detail)) {
                    temp_counter_ = saved_counter;
                    return false;
                }
            } else {
                return fail(Reason::FormUnsupported, "pop operand");
            }
            pending_.pop_back();
            break;
        }
        default:
            return fail(Reason::OpUnsupported,
                        std::string("unsupported op ") + op_name(insn.op));
    }
    out += code;
    return true;
}

void Lowerer::emit_body(std::string* body) {
    emit_active_ = true;
    if (frame_buffer_mode_) {
        const std::uint64_t buf_size =
            frame_total_bytes_ > frame_bytes_ ? frame_total_bytes_
                                              : frame_bytes_;
        if (buf_size <= kMaxFrameBytes) {
            *body += kIndent + "alignas(16) std::uint8_t frame_buf[" +
                     hex_compact(buf_size) + "] = {};\n";
        } else {
            // Host-stack safety cap: large clean address-taken/indexed frames
            // live in the guest frame stack via FrameScope rather than host
            // stack frame_buf[] or promoted 4-byte scalars.
            *body += kIndent + "rt::FrameScope frame_scope(" +
                     hex_u32(static_cast<u32>(buf_size)) + ");\n";
            *body += kIndent + "std::uint8_t* const frame_buf = rt::frame_buf_ptr(" +
                     hex_u32(static_cast<u32>(buf_size)) + ");\n";
        }
        for (const auto& [stack_off, slot] : fuzzy_sp_arg_buf_off_) {
            u32 decl_width = 32;
            if (!find_declared_stack_param(stack_off, &decl_width)) continue;
            const u8 emit_bits = decl_width > 32 ? 64u : 32u;
            if (emit_bits != slot.width_bits) continue;
            const std::string name = "arg" + std::to_string(stack_off / 4u);
            *body += kIndent + "rt::frame_wr" +
                     std::to_string(static_cast<unsigned>(slot.width_bits)) +
                     "(frame_buf, " + hex_compact(slot.offset) + ", " + name +
                     ");\n";
        }
    }
    if (packed_args_active_) {
        *body += kIndent + "alignas(16) std::uint8_t packed_args[" +
                 hex_compact(packed_args_bytes_) + "] = {};\n";
        for (const auto& [stack_off, slot] : packed_args_slots_) {
            const std::string name = "arg" + std::to_string(stack_off / 4u);
            *body += kIndent + "rt::frame_wr" +
                     std::to_string(static_cast<unsigned>(slot.width_bits)) +
                     "(packed_args, " + hex_compact(slot.offset) + ", " +
                     name + ");\n";
        }
    }
    // Promoted [ebp-d] slots are real C++ locals. Their guest addresses are
    // rt::addr32(&local_<hex>); stack arguments keep their argN parameters.
    for (const PromotedLocalSlot& slot : promoted_locals_) {
        *body += kIndent + "std::uint" +
                 std::to_string(static_cast<unsigned>(slot.bits)) + "_t " +
                 slot.name + " = 0;\n";
    }
    // Non-parameter registers start at zero; ABI register parameters are the
    // function parameters themselves (same names). No flag variables exist.
    for (const u8 g : kValueGprs) {
        if (!is_abi_param_reg(g)) {
            *body += kIndent + "std::uint32_t " + reg_name(g) + " = 0;\n";
        }
    }
    // P0.1/P1.6: pN is declared at function scope ONLY when its snapshot is
    // consumed in another block; same-block snapshots are block-local.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (insns_[i].op != Op::Push || states_[i].structural) continue;
        if (!push_cross_[i]) continue;
        if (insn_push_temp_[i] == kNpos) continue;
        *body += kIndent + "std::uint32_t p" +
                 std::to_string(insn_push_temp_[i]) + " = 0;\n";
    }
    // A reactivated caller-cleanup residual slot is written by a later
    // [esp+disp] instruction; its value variable is function-scoped so a
    // pending value that flows across a block edge is always declared.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const u8 lanes = i < retired_reuse_lanes_.size()
                             ? retired_reuse_lanes_[i]
                             : 0;
        for (u8 lane = 0; lane < lanes; ++lane) {
            *body += kIndent + "std::uint32_t " +
                     reuse_slot_name(insns_[i].ea, lane) + " = 0;\n";
        }
    }
    // §15: flag temporaries are declared at function scope only when their
    // consumer is in another (fallthrough) block.
    for (const ProducerPlan& plan : producer_plans_) {
        if (!plan.cross) continue;
        if (!plan.lhs_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.lhs_temp + " = 0;\n";
        }
        if (!plan.rhs_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.rhs_temp + " = 0;\n";
        }
        if (!plan.result_temp.empty()) {
            *body += kIndent + "std::uint32_t " + plan.result_temp +
                     " = 0;\n";
        }
    }
    // Static x87 stack slots: declare only the fp0..fpN actually referenced
    // by lowered x87 instructions (plus the status word when compare/status
    // instructions are lowered).
    x87_has_lowered_ = false;
    x87_uses_sw_ = false;
    x87_declared_depth_ = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        const X87Desc* desc = find_x87_desc(insns_[i].mnemonic);
        const bool double_call =
            desc == nullptr && insns_[i].op == Op::Call &&
            effective_return_kind(call_return_kind(i)) ==
                abi::ReturnKind::Double;
        const bool st0_call =
            desc == nullptr && insns_[i].op == Op::Call &&
            call_st0_input(i) != 0;
        if (desc == nullptr && !double_call && !st0_call) continue;
        // A tainted/unknown height keeps this x87 instruction fail-closed
        // manual; it does not gate the declarations for other blocks.
        const int before =
            i < x87_depth_before_.size() ? x87_depth_before_[i] : -1;
        if (before < 0) continue;
        x87_has_lowered_ = true;
        const int after =
            i < x87_depth_after_.size() ? x87_depth_after_[i] : -1;
        if (before > x87_declared_depth_) {
            x87_declared_depth_ = before;
        }
        if (after > x87_declared_depth_) {
            x87_declared_depth_ = after;
        }
        if (desc != nullptr) {
            const std::string& mnemonic = insns_[i].mnemonic;
            if (mnemonic.rfind("fcom", 0) == 0 ||
                mnemonic.rfind("fucom", 0) == 0 ||
                mnemonic == "fnstsw" || mnemonic == "fstsw") {
                x87_uses_sw_ = true;
            }
        }
    }
    if (x87_declared_depth_ > 8) x87_declared_depth_ = 8;
    if (x87_declared_depth_ > 0) {
        const u8 entry_st0 =
            abi_ != nullptr ? resolution_st0_inputs(*abi_) : 0u;
        *body += kIndent + "double ";
        for (int slot = 0; slot < x87_declared_depth_; ++slot) {
            if (slot != 0) *body += ", ";
            *body += "fp" + std::to_string(slot) + " = ";
            if (slot >= 0 && slot < static_cast<int>(entry_st0)) {
                *body += "st" +
                         std::to_string(static_cast<int>(entry_st0) - 1 -
                                        slot);
            } else {
                *body += "0.0";
            }
        }
        *body += ";\n";
    }
    if (x87_uses_sw_) {
        *body += kIndent + "std::uint16_t fp_sw = 0;\n";
    }
    // Integer MMX registers: mm0..mm7 are plain 64-bit locals, declared only
    // for the registers referenced by MMX instructions that actually lower.
    std::uint8_t mmx_used = 0;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        if (!is_mmx_instruction(insns_[i])) continue;
        for (u8 k = 0; k < insns_[i].operand_count; ++k) {
            const Operand& operand = insns_[i].operands[k];
            if (operand.kind == OperandKind::Reg &&
                operand.reg.cls == RegClass::Mm &&
                operand.reg.index < 8) {
                mmx_used |= static_cast<std::uint8_t>(1u << operand.reg.index);
            }
        }
    }
    for (u8 r = 0; r < 8; ++r) {
        if ((mmx_used & static_cast<std::uint8_t>(1u << r)) != 0) {
            *body += kIndent + "std::uint64_t mm" +
                     std::to_string(static_cast<unsigned>(r)) + " = 0;\n";
        }
    }
    // Acyclic equal-arity join slots: declared at function scope (before every
    // L_ label) so every predecessor edge can assign them before its goto.
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        if (!pending_merge_join_[b]) continue;
        for (std::size_t i = 0; i < pending_merge_arity_[b]; ++i) {
            *body += kIndent + "std::uint32_t " +
                     pending_phi_name(blocks_[b].start, i) + " = 0;\n";
        }
    }
    for (const std::string& var : flag_phi_decls_) {
        *body += kIndent + "bool " + var + " = false;\n";
    }

    // Blocks are emitted in address order. A collapsed multi-range function
    // can own an out-of-line chunk below its entry EA; without an explicit
    // jump the generated function would start in that chunk instead of at
    // the entry block. Enter through the entry label whenever it is not the
    // first emitted block.
    if (entry_block_ != kNpos && entry_block_ < blocks_.size() &&
        entry_block_ != 0) {
        *body += kIndent + "goto " + label_for(blocks_[entry_block_].start) +
                 ";\n";
    }
    for (std::size_t b = 0; b < blocks_.size(); ++b) {
        // A block with no path from the entry through the emitted CFG is dead
        // code: MSVC SEH/C++ exception funclets, shared out-of-line chunks
        // and orphaned tails are decoded into the function's ranges but no
        // direct edge reaches them (calls only fall through here; local
        // subroutine entries are inlined at their reachable call site).
        // Emitting manual traps for dead blocks would report lowering gaps
        // that no execution can reach, so omit them entirely. A block that
        // only becomes reachable through an indirect jump is also dead here:
        // that dispatch site itself is a manual trap or a tail-call exit.
        if (!blocks_[b].reachable) continue;
        const Block& block = blocks_[b];
        current_block_ = b;
        cur_x87_depth_ = x87_block_in_[b];
        pending_.clear();
        for (const PendingRef& ref : pending_in_[b]) {
            pending_.push_back(pending_from_ref(ref));
        }
        std::string block_text;
        bool terminated = false;
        for (std::size_t i = block.begin; i < block.end; ++i) {
            const DecodedInsn& insn = insns_[i];
            cur_x87_depth_ = x87_depth_before_[i];
            if (states_[i].structural) {
                if (states_[i].clears_pending) {
                    std::size_t words = 0;
                    if (i < esp_cleanup_ok_.size() && esp_cleanup_ok_[i]) {
                        const std::size_t take =
                            i < esp_pending_take_.size()
                                ? esp_pending_take_[i]
                                : 0;
                        if (take > 0 &&
                            !try_pop_pending_words(pending_, take)) {
                            clear_pending_with_spots(
                                insn.ea,
                                "pending push cleared by stack update",
                                block_text);
                        }
                    } else if (!(plain_add_esp_cleanup_delta(insn, &words) &&
                                 try_pop_pending_words(pending_, words))) {
                        clear_pending_with_spots(
                            insn.ea, "pending push cleared by stack update",
                            block_text);
                    }
                }
                if (states_[i].reserve_slots > 0) {
                    materialize_reserve_slots(i, block_text);
                }
                const auto esp_it = esp_slot_by_sub_.find(i);
                if (esp_it != esp_slot_by_sub_.end()) {
                    materialize_esp_slots(esp_it->second);
                }
                if (states_[i].save_pop) {
                    const u8 reg = states_[i].save_pop_reg;
                    if (is_value_gpr(reg) && !is_abi_param_reg(reg)) {
                        block_text += kIndent + std::string(reg_name(reg)) +
                                      " = 0;\n";
                    }
                }
                continue;
            }
            if (states_[i].structural_noop) {
                continue;
            }
            if (insn.op == Op::Jmp || insn.op == Op::Jcc ||
                insn.op == Op::Ret || insn.op == Op::Int3) {
                handle_control(b, i, block_text);
                terminated = true;
                break;
            }
            if (states_[i].manual_pre) {
                handle_manual_instruction(i, states_[i].pre_reason,
                                          states_[i].pre_detail, block_text);
                continue;
            }
            if (i < retired_reuse_lanes_.size() &&
                retired_reuse_lanes_[i] != 0) {
                const std::size_t lanes = retired_reuse_lanes_[i];
                if (lanes == 2) {
                    pending_.insert(
                        pending_.begin(),
                        pending_from_ref(pending_ref_from_reuse(i, 1)));
                    pending_.insert(
                        pending_.begin() + 1,
                        pending_from_ref(pending_ref_from_reuse(i, 0)));
                } else {
                    pending_.insert(
                        pending_.begin(),
                        pending_from_ref(pending_ref_from_reuse(i, 0)));
                }
            }
            if (insn.op == Op::Call) {
                if (insn.branch == BranchKind::Direct) {
                    emit_direct_call(i, block_text);
                } else {
                    emit_indirect_call(i, block_text);
                }
                continue;
            }
            Reason fail_reason = Reason::OpUnsupported;
            std::string fail_detail;
            if (!lower_instruction(i, block_text, &fail_reason, &fail_detail)) {
                handle_manual_instruction(i, fail_reason, fail_detail,
                                          block_text);
            }
        }
        cur_x87_depth_ = x87_block_out_[b];
        if (!terminated) {
            const std::size_t fallthrough = fallthrough_block(b);
            if (fallthrough != kNpos) {
                emit_pending_merge_edge(b, fallthrough, block_text, kIndent);
                emit_flag_phi_edge(b, fallthrough, block_text, kIndent);
                block_text += kIndent + "goto " +
                              label_for(blocks_[fallthrough].start) + ";\n";
            } else {
                emit_return_value(block_text);
                note_fallthrough_ = true;
            }
        }
        const bool trap_terminal =
            block.end > block.begin &&
            insns_[block.end - 1].flow == FlowClass::Trap;
        const bool noreturn_call_terminal = is_noreturn_block_end(b);
        if (trap_terminal || noreturn_call_terminal) {
            // The block ends in a noreturn rt::trap or a known-noreturn direct
            // call that was actually emitted. Pending argument pushes left on
            // the unobservable stack are dead state, not unresolved cross-block
            // pushes (no manual spot/trap is emitted).
            pending_.clear();
        } else if (!pending_.empty()) {
            const auto same_pending_identity = [&](const std::size_t succ) {
                if (succ >= pending_in_.size() ||
                    pending_in_[succ].size() != pending_.size()) {
                    return false;
                }
                for (std::size_t k = 0; k < pending_.size(); ++k) {
                    const PendingRef& ref = pending_in_[succ][k];
                    const PendingEntry& entry = pending_[k];
                    if (ref.kind == PendingRef::Kind::Push) {
                        if (entry.push_index != ref.push_index) return false;
                    } else {
                        if (entry.push_index != kNpos) return false;
                        if (entry.value != pending_from_ref(ref).value) {
                            return false;
                        }
                    }
                }
                return true;
            };
            bool propagated = false;
            for (const std::size_t succ : block.succ) {
                if (succ < pending_merge_join_.size() &&
                    pending_merge_join_[succ] &&
                    pending_merge_arity_[succ] == pending_.size()) {
                    propagated = true;
                    break;
                }
                if (same_pending_identity(succ)) {
                    propagated = true;
                    break;
                }
            }
            if (!propagated) {
                clear_pending_with_spots(
                    insns_[block.end - 1].ea,
                    "pending push not consumed before block end", block_text);
            }
        }
        *body += label_for(block.start) + ": {\n";
        *body += block_text;
        *body += "}\n";
    }
    emit_active_ = false;
}

void Lowerer::plan_packed_stack_args() {
    packed_args_active_ = false;
    packed_args_base_off_ = 0;
    packed_args_bytes_ = 0;
    packed_args_slots_.clear();
    if (!have_abi_ || abi_ == nullptr || !frame_recognized()) return;

    std::vector<std::pair<u32, u8>> declared;
    if (!abi_->stack_params.empty()) {
        declared.reserve(abi_->stack_params.size());
        for (const auto& arg : abi_->stack_params) {
            const u8 bits = arg.width_bits > 32 ? 64u : 32u;
            declared.emplace_back(arg.stack_off, bits);
        }
    } else {
        declared.reserve(abi_->stack_offsets.size());
        for (const u32 off : abi_->stack_offsets) {
            declared.emplace_back(off, u8{32});
        }
    }
    if (declared.size() < 2) return;
    std::sort(declared.begin(), declared.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::pair<u32, u8>> dedup;
    dedup.reserve(declared.size());
    for (const auto& [off, bits] : declared) {
        if (!dedup.empty() && dedup.back().first == off) {
            if (bits > dedup.back().second) dedup.back().second = bits;
        } else {
            dedup.emplace_back(off, bits);
        }
    }
    if (dedup.size() < 2) return;

    bool any_taken = false;
    u32 min_taken_off = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural || insns_[i].op != Op::Lea) continue;
        const DecodedInsn& insn = insns_[i];
        for (u8 oi = 0; oi < insn.operand_count; ++oi) {
            if (insn.operands[oi].kind != OperandKind::Mem) continue;
            const MemOperand& mem = insn.operands[oi].mem;
            if (!mem.has_base || mem.base.cls != RegClass::Gpr32 ||
                mem.has_index || mem.disp < 8 ||
                !(mem.base.index == 5 ||
                  (fuzzy_sp_aligned() && mem.base.index == 3))) {
                continue;
            }
            u32 stack_off = 0;
            u8 byte_offset = 0;
            u32 decl_width = 32;
            if (classify_stack_arg_lea(mem, &stack_off, &byte_offset) &&
                find_declared_stack_param(stack_off, &decl_width)) {
                any_taken = true;
                if (stack_off < min_taken_off) min_taken_off = stack_off;
            }
        }
    }

    const u32 max_decl_off = dedup.back().first;
    std::uint64_t max_decl_end = 0;
    for (const auto& [off, bits] : dedup) {
        const std::uint64_t end =
            static_cast<std::uint64_t>(off) + (bits / 8u);
        if (end > max_decl_end) max_decl_end = end;
    }
    if (!any_taken || min_taken_off >= max_decl_off) return;
    if (max_decl_end <= min_taken_off) return;

    const std::uint64_t raw_bytes = max_decl_end - min_taken_off;
    const std::uint64_t aligned_bytes = (raw_bytes + 15u) & ~std::uint64_t{15};
    if (aligned_bytes == 0 || aligned_bytes > kMaxFrameBytes) return;

    packed_args_active_ = true;
    packed_args_base_off_ = min_taken_off;
    packed_args_bytes_ = static_cast<u32>(aligned_bytes);
    for (const auto& [off, bits] : dedup) {
        if (off >= min_taken_off) {
            packed_args_slots_[off] =
                PackedArgSlot{off - min_taken_off, bits};
        }
    }
    if (!fuzzy_sp_arg_buf_off_.empty()) {
        for (auto it = fuzzy_sp_arg_buf_off_.begin();
             it != fuzzy_sp_arg_buf_off_.end();) {
            if (it->first >= min_taken_off) {
                it = fuzzy_sp_arg_buf_off_.erase(it);
            } else {
                ++it;
            }
        }
        if (fuzzy_sp_arg_buf_off_.empty()) {
            frame_total_bytes_ = frame_bytes_;
        }
    }
}

EmitResult Lowerer::run() {
    abi_ = in_.abi;
    have_abi_ = abi_ != nullptr && abi_->generated;
    signature_ = render_signature(in_.entry_ea, have_abi_ ? abi_ : nullptr);
    overrides_.clear();
    for (const IndirectOverride& ov : in_.indirect_overrides) {
        overrides_[ov.call_ea] = &ov;
    }
    conflict_slots_.assign(in_.indirect_conflict_slots.begin(),
                           in_.indirect_conflict_slots.end());
    // Defensive: callers are required to pass ascending slots (the lookup
    // uses binary_search); sort and deduplicate here anyway.
    std::sort(conflict_slots_.begin(), conflict_slots_.end());
    conflict_slots_.erase(
        std::unique(conflict_slots_.begin(), conflict_slots_.end()),
        conflict_slots_.end());

    // A pure IAT thunk (`FF 25 <slot>`) with a manifest fixed_stdcall shim
    // contract is emitted as a direct forwarder. The driver aligns the ABI
    // entry to the contract stack slots (arg0..argN-1); the same shape is
    // checked here. Every other import thunk keeps the whole-manual fallback.
    if (in_.import_thunk && in_.index != nullptr &&
        in_.target_index != nullptr && have_abi_ && abi_ != nullptr) {
        const auto& thunks = in_.index->imports;
        const auto thunk_it = std::lower_bound(
            thunks.begin(), thunks.end(), in_.entry_ea,
            [](const EmitImportThunk& entry, guest_ea value) {
                return entry.entry_ea < value;
            });
        if (thunk_it != thunks.end() &&
            thunk_it->entry_ea == in_.entry_ea) {
            const EmitImportContract* contract =
                find_import_contract(thunk_it->slot_ea);
            if (contract != nullptr && !contract->shim_name.empty() &&
                !contract->is_cdecl_varargs &&
                contract->state == ImportContractState::Usable &&
                contract->stack_slots <= 16 &&
                !target_abs_slot_written(contract->slot_ea)) {
                bool shape_ok = true;
                if (abi_->stack_params.empty()) {
                    shape_ok =
                        abi_->stack_offsets.size() == contract->stack_slots;
                    for (std::size_t k = 0;
                         shape_ok && k < contract->stack_slots; ++k) {
                        if (abi_->stack_offsets[k] != k * 4u) shape_ok = false;
                    }
                } else {
                    shape_ok = abi_->stack_params.size() ==
                               contract->stack_slots;
                    for (std::size_t k = 0;
                         shape_ok && k < contract->stack_slots; ++k) {
                        const abi::BodyStackArg& arg = abi_->stack_params[k];
                        if (arg.stack_off != k * 4u ||
                            arg.width_bits != 32) {
                            shape_ok = false;
                        }
                    }
                }
                if (shape_ok) {
                    EmitResult result;
                    result.status = EmitStatus::EmittedAuto;
                    std::string text;
                    if (opt_.comments) {
                        text += comment_safe(header_comment(result.status));
                    }
                    text += signature_ + "\n{\n";
                    text += kIndent;
                    text += "return rt::shim_" + contract->shim_name + "(";
                    for (u32 k = 0; k < contract->stack_slots; ++k) {
                        if (k != 0) text += ", ";
                        text += "arg" + std::to_string(k);
                    }
                    text += ");\n}\n\n";
                    result.definition = std::move(text);
                    ImportUse use;
                    use.slot_ea = contract->slot_ea;
                    use.arity = contract->stack_slots;
                    use.shim_name = contract->shim_name;
                    result.imports.push_back(use);
                    result.decoded_insns = 0;
                    result.lowered_insns = 0;
                    return result;
                }
            }
        }
    }
    if (in_.import_thunk) {
        return make_whole(Reason::ImportThunkBody,
                          "import thunk body is not lowered", 0);
    }
    if (in_.abi_denied) {
        return make_whole(Reason::AbiUnsupported,
                          "manual DENY: " + std::string(in_.deny_reason), 0);
    }
    if (!have_abi_) {
        std::string detail = "body ABI is not generated";
        if (abi_ != nullptr && !abi_->unsupported_reason.empty()) {
            detail += ": " + abi_->unsupported_reason;
        }
        return make_whole(Reason::AbiUnsupported, detail, 0);
    }

    if (!decode_ranges()) {
        const bool decode_failure = result_.detail.rfind("decode ", 0) == 0;
        return make_whole(decode_failure ? Reason::DecodeFailed
                                         : Reason::CfgFailed,
                          result_.detail, insns_.size());
    }
    analyze_switch_jumps();
    if (!build_blocks()) {
        return make_whole(Reason::CfgFailed, "cannot build blocks",
                          insns_.size());
    }
    compute_reachability();
    structural_analysis();
    if (dynamic_frame_probe_ea_ == 0) {
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            if (states_[i].structural) continue;
            const DecodedInsn& insn = insns_[i];
            if (insn.op == Op::Call && insn.branch == BranchKind::Direct &&
                insn.branch_target && *insn.branch_target == kAllocaProbeEa) {
                dynamic_frame_probe_ea_ = insn.ea;
                break;
            }
        }
    }
    analyze_esp_slot_addrs();
    for (const EspSlotAlloc& alloc : esp_slot_allocs_) {
        if (alloc.sub_index < states_.size() && alloc.is_aligned_4) {
            states_[alloc.sub_index].clears_pending = false;
        }
    }
    plan_frame_usage();
    plan_packed_stack_args();
    {
        const u32 old_frame_bytes = frame_bytes_;
        u32 cur_neg = frame_bytes_;
        for (EspSlotAlloc& alloc : esp_slot_allocs_) {
            cur_neg += alloc.bytes;
            alloc.frame_neg_offset = cur_neg;
        }
        bool any_esp_slot_use = !esp_slot_by_mov_.empty();
        if (!any_esp_slot_use && !esp_slot_allocs_.empty()) {
            for (const DecodedInsn& insn : insns_) {
                if (is_lea_esp_esp(insn)) continue;
                for (u8 oi = 0; oi < insn.operand_count; ++oi) {
                    if (insn.operands[oi].kind == OperandKind::Mem &&
                        insn.operands[oi].mem.has_base &&
                        insn.operands[oi].mem.base.cls == RegClass::Gpr32 &&
                        insn.operands[oi].mem.base.index == 4) {
                        any_esp_slot_use = true;
                        break;
                    }
                }
                if (any_esp_slot_use) break;
            }
        }
        if (cur_neg > old_frame_bytes &&
            (!frame_buffer_mode_ || any_esp_slot_use)) {
            const u32 aligned_neg = (cur_neg + 15u) & ~15u;
            const u32 delta = aligned_neg - old_frame_bytes;
            frame_bytes_ = aligned_neg;
            if (frame_buffer_mode_) {
                frame_arg_base_ += delta;
                frame_total_bytes_ += delta;
                for (auto& [off, slot] : fuzzy_sp_arg_buf_off_) {
                    slot.offset += delta;
                }
            }
        }
    }
    analyze_esp_depth();
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        if (states_[i].structural) continue;
        check_instruction(i);
    }
    invalidate_reserve_candidates();
    analyze_indirect_targets();
    analyze_flags();
    compute_pending_flow();
    const EmitResult reserve_saved_result = result_;
    analyze_indirect_calls();
    // A recognized reserve extension must be fully consumed (or follow the
    // existing caller-cleanup surplus model) by its call(s). Anything
    // unproven falls back to the ordinary clearing sub esp before emission.
    for (std::size_t pass = 0; pass <= insns_.size(); ++pass) {
        std::vector<std::size_t> invalid;
        for (std::size_t i = 0; i < insns_.size(); ++i) {
            if (states_[i].reserve_slots == 0) continue;
            if (!reserve_block_consumed(i)) {
                invalid.push_back(i);
            }
        }
        if (invalid.empty()) break;
        for (const std::size_t i : invalid) {
            states_[i].reserve_slots = 0;
            states_[i].clears_pending = true;
            const std::size_t owner_block = block_of_insn(i);
            for (std::size_t j = i + 1;
                 owner_block != kNpos && owner_block < blocks_.size() &&
                 j < blocks_[owner_block].end;
                 ++j) {
                if (insns_[j].op == Op::Call) break;
                if (states_[j].reserve_owner == i) {
                    states_[j].reserve_owner = kNpos;
                }
            }
        }
        result_ = reserve_saved_result;
        compute_pending_flow();
        analyze_indirect_calls();
    }
    // Static x87 height depends on the resolved return kind of every call
    // (direct and indirect plans), so it runs after analyze_indirect_calls().
    analyze_x87_heights();
    analyze_indirect_tail_jumps();
    compute_push_usage();
    analyze_gpr_definitions();

    std::string body;
    emit_body(&body);
    FrameUsage frame_usage = scan_frame_usage(body);
    if (frame_usage.uses_frame) {
        std::uint64_t bytes = frame_bytes_;
        if (bytes < 16u) bytes = 16u;
        if (frame_usage.frame_bytes > bytes) {
            bytes = frame_usage.frame_bytes;
        }
        frame_usage.frame_bytes = static_cast<u32>(bytes);
    }

    // A record may only name a site the emitted code can reach; dead-block
    // analysis records are dropped with the dead block itself.
    const auto site_is_reachable = [&](guest_ea site_ea) {
        const auto it = index_by_ea_.find(site_ea);
        if (it == index_by_ea_.end()) return true;
        const std::size_t bb = block_of_insn(it->second);
        if (bb == kNpos || bb >= blocks_.size()) return true;
        return blocks_[bb].reachable;
    };

    // S2c: one record per emitted indirect call site (EA order).
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Call || insn.branch == BranchKind::Direct) {
            continue;
        }
        if (!site_is_reachable(insn.ea)) continue;
        const IndirectPlan plan =
            i < indirect_plans_.size() ? indirect_plans_[i]
                                       : IndirectPlan{};
        if (!plan.valid) continue;
        IndirectCallRecord rec;
        rec.call_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.has_abs_target = plan.has_abs_target;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.target_kind = plan.target_kind;
        rec.ecx = plan.ecx;
        rec.edx = plan.edx;
        rec.eax = plan.eax;
        rec.ebx = plan.ebx;
        rec.esi = plan.esi;
        rec.edi = plan.edi;
        rec.stack_args = plan.stack_args;
        rec.status = plan.status;
        rec.reason = plan.reason;
        rec.target_resolution = plan.target_resolution;
        rec.abi_source = plan.abi_source;
        rec.resolved_ea = plan.resolved_ea;
        std::string old_detail = plan.note;
        if (plan.has_abs_target) {
            const std::string abs =
                "target_abs=" + hex_ea(plan.abs_target);
            old_detail = old_detail.empty() ? abs : abs + "; " + old_detail;
        }
        if (in_.target_index == nullptr) {
            rec.note = old_detail.empty() ? std::string("-") : old_detail;
        } else {
            rec.note = format_target_note(plan, old_detail);
        }
        result_.indirect.push_back(rec);
    }

    // Task5: one record per recognized indirect tail-jump site (EA order).
    // Unrecognized forms (indexed switch tables, prefixed, non-32-bit) have
    // no record, so an override cannot name them as a branch site.
    for (std::size_t i = 0; i < insns_.size(); ++i) {
        const DecodedInsn& insn = insns_[i];
        if (insn.op != Op::Jmp || insn.branch == BranchKind::Direct) {
            continue;
        }
        if (!site_is_reachable(insn.ea)) continue;
        const IndirectTailJumpPlan plan =
            i < tail_jump_plans_.size() ? tail_jump_plans_[i]
                                        : IndirectTailJumpPlan{};
        if (!plan.recognized) continue;
        IndirectCallRecord rec;
        rec.call_ea = insn.ea;
        rec.target_ea = plan.target_ea;
        rec.has_abs_target = plan.has_abs_slot;
        rec.mnemonic = insn.mnemonic;
        rec.form = instruction_form(insn);
        rec.target_kind = plan.target_kind;
        rec.ecx = plan.ecx;
        rec.edx = plan.edx;
        rec.eax = plan.eax;
        rec.ebx = plan.ebx;
        rec.esi = plan.esi;
        rec.edi = plan.edi;
        rec.stack_args = plan.stack_args;
        rec.status = plan.status;
        rec.reason = plan.reason;
        rec.note = plan.note.empty() ? plan.detail : plan.note;
        rec.target_resolution = plan.target_resolution;
        rec.abi_source = plan.abi_source;
        rec.resolved_ea = plan.resolved_ea;
        result_.indirect_jumps.push_back(rec);
    }

    result_.incompatible.erase(
        std::remove_if(result_.incompatible.begin(),
                       result_.incompatible.end(),
                       [&](const IncompatibleCall& rec) {
                           return !site_is_reachable(rec.site_ea);
                       }),
        result_.incompatible.end());

    EmitResult result;
    result.spots = std::move(result_.spots);
    result.status = result.spots.empty() ? EmitStatus::EmittedAuto
                                         : EmitStatus::EmittedLocalManual;
    result.decoded_insns = insns_.size();
    std::size_t primary = 0;
    for (const InsnState& state : states_) {
        if (state.primary_manual) ++primary;
    }
    result.lowered_insns = insns_.size() - primary;
    if (in_.facts != nullptr && in_.facts->no_ret) {
        result.notes.push_back("no_ret");
    }
    if (in_.facts != nullptr && in_.facts->ret_imm_conflict) {
        result.notes.push_back("ret_imm_conflict");
    }
    if (!in_.extent_complete) result.notes.push_back("extent_incomplete");
    if (note_fallthrough_) result.notes.push_back("fallthrough_return");
    std::sort(result.notes.begin(), result.notes.end());
    result.notes.erase(std::unique(result.notes.begin(), result.notes.end()),
                       result.notes.end());

    std::string text;
    if (opt_.comments) {
        text += comment_safe(header_comment(result.status));
    }
    text += signature_ + "\n{\n";
    if (frame_usage.uses_frame || uses_dyn_alloca_16_) {
        if (!uses_dyn_alloca_16_ && frame_usage.frame_bytes <= kMaxFrameBytes) {
            const u32 buf_bytes =
                frame_buffer_mode_ ? frame_bytes_ : frame_usage.frame_bytes;
            const std::string buf_lit = hex_compact(buf_bytes);
            if (!frame_buffer_mode_) {
                text += kIndent + "alignas(16) std::uint8_t frame_buf[" +
                        buf_lit + "] = {};\n";
            }
            const std::string kFrameBase = "rt::frame_base()";
            const std::string replacement =
                "rt::addr32(frame_buf + " + buf_lit + ")";
            std::size_t pos = 0;
            while ((pos = body.find(kFrameBase, pos)) != std::string::npos) {
                body.replace(pos, kFrameBase.size(), replacement);
                pos += replacement.size();
            }
        } else {
            text += kIndent + "rt::FrameScope frame_scope(" +
                    hex_u32(frame_usage.frame_bytes) + ");\n";
            if (uses_dyn_alloca_16_) {
                text += kIndent + "std::uint32_t dyn_esp = 0;\n";
            }
        }
    }
    text += body;
    text += "}\n\n";
    result.definition = std::move(text);
    result.imports = std::move(result_.imports);
    result.incompatible = std::move(result_.incompatible);
    result.indirect = std::move(result_.indirect);
    result.indirect_jumps = std::move(result_.indirect_jumps);
    result.override_errors = std::move(result_.override_errors);
    result.target_worklist_failed = target_worklist_failed_;
    return result;
}

}  // namespace

EmitResult lower_function(const EmitInput& input, const EmitOptions& options) {
    Lowerer lowerer(input, options);
    return lowerer.run();
}

}  // namespace age::engine::codegen::emit
