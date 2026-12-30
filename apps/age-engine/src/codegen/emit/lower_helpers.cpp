#include "codegen/emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

const std::string kIndent = "    ";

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
        "std::_xlength_error",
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

}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
