#include "analysis/ir.h"

namespace age::engine::codegen {

const char* op_name(Op op) noexcept {
    switch (op) {
        case Op::Unclassified: return "unclassified";
        case Op::Nop: return "nop";
        case Op::Push: return "push";
        case Op::Pop: return "pop";
        case Op::Leave: return "leave";
        case Op::Ret: return "ret";
        case Op::Jmp: return "jmp";
        case Op::Jcc: return "jcc";
        case Op::Call: return "call";
        case Op::Mov: return "mov";
        case Op::Movzx: return "movzx";
        case Op::Add: return "add";
        case Op::Inc: return "inc";
        case Op::Dec: return "dec";
        case Op::Sub: return "sub";
        case Op::And: return "and";
        case Op::Or: return "or";
        case Op::Xor: return "xor";
        case Op::Sar: return "sar";
        case Op::Shr: return "shr";
        case Op::Shl: return "shl";
        case Op::Shld: return "shld";
        case Op::Cdq: return "cdq";
        case Op::Div: return "div";
        case Op::Idv: return "idv";
        case Op::Cmp: return "cmp";
        case Op::Test: return "test";
        case Op::Sbb: return "sbb";
        case Op::Neg: return "neg";
        case Op::Lea: return "lea";
        case Op::Fld: return "fld";
        case Op::Mul: return "mul";
        case Op::Setcc: return "setcc";
        case Op::Stosd: return "stosd";
        case Op::Rol: return "rol";
        case Op::Not: return "not";
        case Op::Imul: return "imul";
        case Op::Adc: return "adc";
        case Op::Movsx: return "movsx";
        case Op::Int3: return "int3";
        case Op::Ror: return "ror";
        case Op::Shrd: return "shrd";
        case Op::Rcr: return "rcr";
        case Op::Sahf: return "sahf";
        case Op::Xlat: return "xlat";
        case Op::Bt: return "bt";
        case Op::Bts: return "bts";
        case Op::Btr: return "btr";
        case Op::Btc: return "btc";
        case Op::Cwde: return "cwde";
        case Op::Cbw: return "cbw";
        case Op::Cwd: return "cwd";
        case Op::Bswap: return "bswap";
    }
    return "unclassified";
}

const char* cond_name(Cond cond) noexcept {
    switch (cond) {
        case Cond::None: return "none";
        case Cond::O: return "o";
        case Cond::No: return "no";
        case Cond::B: return "b";
        case Cond::Ae: return "ae";
        case Cond::E: return "e";
        case Cond::Ne: return "ne";
        case Cond::Be: return "be";
        case Cond::A: return "a";
        case Cond::S: return "s";
        case Cond::Ns: return "ns";
        case Cond::P: return "p";
        case Cond::Np: return "np";
        case Cond::L: return "l";
        case Cond::Ge: return "ge";
        case Cond::Le: return "le";
        case Cond::G: return "g";
    }
    return "none";
}

const char* decode_error_kind_name(DecodeErrorKind kind) noexcept {
    switch (kind) {
        case DecodeErrorKind::EmptyInput: return "empty_input";
        case DecodeErrorKind::Truncated: return "truncated";
        case DecodeErrorKind::InvalidEncoding: return "invalid_encoding";
        case DecodeErrorKind::InstructionTooLong: return "instruction_too_long";
        case DecodeErrorKind::UnsupportedOperandCount: return "unsupported_operand_count";
        case DecodeErrorKind::BackendInitFailed: return "backend_init_failed";
    }
    return "invalid_encoding";
}

const char* branch_kind_name(BranchKind kind) noexcept {
    switch (kind) {
        case BranchKind::None: return "none";
        case BranchKind::Direct: return "direct";
        case BranchKind::IndirectReg: return "indirect_reg";
        case BranchKind::IndirectMem: return "indirect_mem";
    }
    return "none";
}

const char* role_name(InsnRole role) noexcept {
    switch (role) {
        case InsnRole::Direct: return "direct";
        case InsnRole::Helper: return "helper";
        case InsnRole::State: return "state";
        case InsnRole::Structural: return "structural";
        case InsnRole::Abort: return "abort";
    }
    return "abort";
}

const char* structural_kind_name(StructuralKind kind) noexcept {
    switch (kind) {
        case StructuralKind::None: return "none";
        case StructuralKind::PushEbp: return "push_ebp";
        case StructuralKind::PopEbp: return "pop_ebp";
        case StructuralKind::SetFrameBase: return "set_frame_base";
        case StructuralKind::RestoreStack: return "restore_stack";
        case StructuralKind::Leave: return "leave";
        case StructuralKind::Ret: return "ret";
        case StructuralKind::RetImm: return "ret_imm";
        case StructuralKind::SubEspImm: return "sub_esp_imm";
        case StructuralKind::PushCalleeSaved: return "push_callee_saved";
        case StructuralKind::PopCalleeSaved: return "pop_callee_saved";
        case StructuralKind::PushCallArg: return "push_call_arg";
        case StructuralKind::CallDirect: return "call_direct";
        case StructuralKind::AddEspImm: return "add_esp_imm";
    }
    return "none";
}

}  // namespace age::engine::codegen
