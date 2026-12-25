// Build-time instruction IR for module 03 (instruction decode / IR / codegen).
//
// This header is deliberately backend-neutral: it does not include or mention
// any Zydis type. The Zydis-backed decoder lives in decode.cpp. All addresses
// and register identities in this IR are normalized guest x86-32 values.
//
// The IR is intentionally wider than the current union classifier (memory
// operands, XMM/MM/ST register classes, all x86 condition codes, ...) so later
// slices can extend the classification table without changing the normalized
// shape.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "age/contracts/types.h"

namespace age::engine::codegen {

using FlagsMask = u32;

// EFLAGS bit positions (Intel SDM Vol.1, EFLAGS): the mask uses the real bit
// position so flags values and masks stay directly comparable.
inline constexpr FlagsMask kFlagCf = 1u << 0;
inline constexpr FlagsMask kFlagPf = 1u << 2;
inline constexpr FlagsMask kFlagAf = 1u << 4;
inline constexpr FlagsMask kFlagZf = 1u << 6;
inline constexpr FlagsMask kFlagSf = 1u << 7;
inline constexpr FlagsMask kFlagDf = 1u << 10;
inline constexpr FlagsMask kFlagOf = 1u << 11;

// The arithmetic flags used by the S0a value/compare/conditional forms.
inline constexpr FlagsMask kArithmeticFlags =
    kFlagCf | kFlagPf | kFlagAf | kFlagZf | kFlagSf | kFlagOf;
inline constexpr FlagsMask kLogicFlags = kFlagCf | kFlagPf | kFlagZf | kFlagSf | kFlagOf;

inline constexpr std::size_t kMaxInstructionLength = 15;

// Independent register classes. XMM/MM/ST are first-class classes; S0a never
// reuses an XMM index slot for MMX or x87 state. S0a may reject them, but the
// IR does not conflate them.
enum class RegClass : u8 {
    None = 0,
    Gpr8,
    Gpr16,
    Gpr32,
    Gpr64,
    Xmm,
    Mm,
    St,
    Segment,
    Flags,
    Ip,
    Other,
};

// 32-bit GPR index (same order as x86 encoding: EAX..EDI).
enum class Gpr32 : u8 {
    Eax = 0,
    Ecx = 1,
    Edx = 2,
    Ebx = 3,
    Esp = 4,
    Ebp = 5,
    Esi = 6,
    Edi = 7,
};

// `Reg::index` normalization by class (Zydis/x86 register id order):
//   Gpr8    0..3 = AL,CL,DL,BL; 4..7 = AH,CH,DH,BH. High-byte registers keep
//           their encoding ids; 32-bit mode without REX has no SPL/BPL/SIL/DIL.
//   Gpr16   0..7 = AX,CX,DX,BX,SP,BP,SI,DI
//   Gpr32   0..7 = EAX,ECX,EDX,EBX,ESP,EBP,ESI,EDI
//   Gpr64   0..15 (not accepted by S0a; present for future slices)
//   Xmm/Mm/St 0..7 in S0a (classes are independent, never a shared "vec" slot)
//   Segment 0..5 = ES,CS,SS,DS,FS,GS (note: differs from `SegOverride` order,
//           which is None,Cs,Ss,Ds,Es,Fs,Gs)
//   Other   source class/index ids for future register classes (YMM/ZMM/...)
struct Reg {
    RegClass cls = RegClass::None;
    u8 index = 0;

    static constexpr Reg gpr32(Gpr32 gpr) noexcept {
        return {RegClass::Gpr32, static_cast<u8>(gpr)};
    }

    friend constexpr bool operator==(const Reg&, const Reg&) = default;
};

enum class SegOverride : u8 { None, Cs, Ss, Ds, Es, Fs, Gs };

enum class Cond : u8 {
    None = 0,
    O,
    No,
    B,
    Ae,
    E,
    Ne,
    Be,
    A,
    S,
    Ns,
    P,
    Np,
    L,
    Ge,
    Le,
    G,
};

enum class BranchKind : u8 { None, Direct, IndirectReg, IndirectMem };

enum class InstructionEncoding : u8 { Legacy, ThreeDNow, Vex, Evex, Mvex, Xop, Other };

enum class OperandKind : u8 { None, Reg, Imm, Mem, Pointer };

enum class OperandVisibility : u8 { Explicit, Implicit, Hidden, Unknown };

// Normalized memory operand (effective address = base + index*scale + disp).
// S0a rejects any memory operand, but the model is kept so later slices do not
// need to reinterpret the raw encoding.
struct MemOperand {
    bool has_base = false;
    Reg base;
    bool has_index = false;
    Reg index;
    u8 scale = 1;
    bool has_disp = false;
    std::int64_t disp = 0;
    // Effective segment (a decoded fact: default DS/SS included), not just an
    // explicit override. `DecodedInsn::seg_override` records the prefix.
    SegOverride segment = SegOverride::None;
    u8 address_width_bits = 32;
};

struct PointerOperand {
    u16 segment = 0;
    u32 offset = 0;
};

struct Operand {
    OperandKind kind = OperandKind::None;
    OperandVisibility visibility = OperandVisibility::Explicit;

    // kind == Reg
    Reg reg;

    // kind == Implicit/Register or any visible operand: effective width in
    // bits. For a signed immediate narrower than the instruction operand size,
    // this is the sign-extended effective width (e.g. ADD r32, imm8 -> 32).
    u8 width_bits = 0;

    // kind == Imm
    u64 imm = 0;             // normalized to width_bits
    u8 imm_width_bits = 0;   // physical immediate encoding width (8/16/32/64)
    bool imm_signed = false; // decoder sign-extends the physical immediate
    bool imm_relative = false;

    // kind == Mem
    MemOperand mem;

    // kind == Pointer (far branches; never accepted by S0a)
    PointerOperand pointer;

    // Effective access from the decoder's operand actions (READ/WRITE,
    // including conditional READ/WRITE). Independent of the normalized Op,
    // so an instruction the semantic table does not classify still carries
    // operand-level read/write facts. For a memory operand this is the memory
    // access; the base/index register reads are in the instruction masks.
    bool read = false;
    bool write = false;
};

enum class Op : u8 {
    // Not in the S0a normalized op table. This is a loud build-time rejection
    // marker (op_unclassified) and must never become a runtime fallback.
    Unclassified = 0,

    // Structural/control.
    Nop,
    Push,
    Pop,
    Leave,
    Ret,
    Jmp,
    Jcc,
    // Direct/indirect call. The decoder fills DecodedInsn::branch/branch_target
    // for CALL; only the shared validator decides which call forms have a role
    // (direct call in an argument cluster -> StructuralKind::CallDirect).
    // Indirect/far call forms are rejected by the shared validator.
    Call,

    // Value / flags.
    Mov,
    // movzx r32, r/m8 / r/m16 zero-extension. Not accepted by the current
    // unified classifier (feature gap); the emitter's movzx emission path is
    // dormant until the classifier accepts the form.
    Movzx,
    Add,
    // 32-bit increment, accepted by the unified classifier. Increment writes
    // PF/AF/ZF/SF/OF but leaves CF unchanged, so it is its own normalized op
    // rather than ADD r,1.
    Inc,
    // 32-bit decrement; like Inc, writes PF/AF/ZF/SF/OF and leaves CF
    // unchanged. Accepted by the analyzer; lowering remains a feature gap.
    Dec,
    Sub,
    And,
    Or,
    Xor,
    // Arithmetic right shift by an immediate, accepted by the unified
    // classifier.
    Sar,
    // Logical right shift by an immediate, accepted by the unified classifier.
    // Added as its own normalized op so unaccepted forms are rejected loudly.
    Shr,
    // Logical left shift by an immediate. Accepted by the unified classifier
    // only as a non-frame 32-bit GPR destination with an imm8 count; lowering
    // remains a feature gap.
    Shl,
    // Double-precision shift left by an immediate. Not accepted by the current
    // unified classifier (feature gap).
    Shld,
    // Sign-extend EAX into EDX. Accepted by the current unified classifier as
    // a zero-operand form (reads EAX, writes EDX; flags untouched); P1 keeps
    // it Opaque and P6 fails closed.
    Cdq,
    // Unsigned divide. Not accepted by the current unified classifier (feature
    // gap).
    Div,
    // Signed divide (idiv r32): EDX:EAX / r32 -> quotient EAX, remainder EDX.
    // Accepted only for a non-frame 32-bit GPR divisor; P1 keeps it Opaque and
    // P6 fails closed. Separate from unsigned Div so signedness is not lost.
    Idv,
    Cmp,
    Test,
    // Flag-consuming arithmetic: Sbb is accepted by the unified classifier;
    // Neg is accepted only as a non-frame 32-bit GPR read-modify-write.
    // Lea is arithmetic only (never a memory read or address-taking fact) and
    // its emitter lowering remains a feature gap.
    Sbb,
    Neg,
    Lea,
    // x87 fld: `fld dword ptr [ebp+arg]` loads a 32-bit float bit pattern into
    // ST0, widened to double by the M1 value model. Not accepted by the current
    // unified classifier (feature gap); other x87 forms stay Unclassified.
    Fld,
    // Unsigned multiply with the implicit EDX:EAX result. Accepted only with
    // a non-frame 32-bit GPR source; P1 keeps it Opaque and P6 fails closed.
    Mul,
    // SETcc r/m8. The decoded condition is in DecodedInsn::cond, but this is
    // not a branch: only Op::Jcc carries CFG branch facts. P1 keeps it Opaque
    // and P6 fails closed.
    Setcc,
    // REP STOSD (`F3 AB`). Accepted as a rep-only form; P1 keeps it Opaque and
    // P6 fails closed (no loop/mem-fill lowering exists).
    Stosd,
    // 32-bit rotate left by an imm8 count (`rol r32, imm8` only). Accepted by
    // the unified classifier as a non-frame 32-bit GPR read-modify-write with
    // CF/OF flag facts; P1 keeps it Opaque (NoExtractionRule) and P6 fails
    // closed. Appended last so existing enum values do not move.
    Rol,
    // S2a decode additions. These ops are normalized for the body emitter;
    // the shared unified classifier keeps rejecting them explicitly with the
    // same diagnostic as Op::Unclassified so ABI classification is unchanged.
    // `NOT r/m`: bitwise complement; writes no flags.
    Not,
    // `IMUL r32, r/m32`, `IMUL r32, r/m32, imm` and `IMUL r/m32`
    // (one-operand implicit EDX:EAX): signed multiply; CF/OF are defined,
    // ZF/SF/PF/AF are undefined. 8/16-bit forms remain unsupported/manual.
    Imul,
    // `ADC r/m32, reg32` and `ADC r/m32, imm`: add with carry; reads CF and
    // writes the arithmetic flags.
    Adc,
    // `MOVSX r32, r/m8` and `MOVSX r32, r/m16`: sign-extending move; writes
    // no flags. MOVSXD/CMOVcc stay outside the normalized op table.
    Movsx,
    // One-byte `int3` breakpoint (`CC`). A legal noreturn terminal
    // instruction: it ends the basic block with no successor and is lowered
    // as an explicit guest trap.
    Int3,
    // Scalar integer additions normalized for the body emitter. The shared
    // unified classifier keeps rejecting the newly normalized forms with the
    // same diagnostic as Op::Unclassified so ABI classification is unchanged.
    // `ROR r32, imm/CL`: rotate right; CF/OF follow the rotate rules.
    Ror,
    // `SHRD r32, r32, imm/CL`: double-precision shift right.
    Shrd,
    // `RCR r32, imm`: rotate right through carry; reads and writes CF.
    Rcr,
    // `SAHF`: load SF/ZF/AF/PF/CF from AH, clear OF.
    Sahf,
    // `XLAT`: AL = byte at EBX + zero-extended AL.
    Xlat,
    // Bit test / bit test and modify (`BT`/`BTS`/`BTR`/`BTC`): write CF only;
    // the other arithmetic flags are undefined.
    Bt,
    Bts,
    Btr,
    Btc,
    // Sign-extension forms without explicit operands.
    Cwde,
    Cbw,
    Cwd,
    // `BSWAP r32`: byte-swap a 32-bit GPR without touching flags.
    Bswap,
};

// Structural control-flow fact derived from the decoder (separate from `Op`,
// which is the normalized semantic op). The function-extent recovery dispatches
// on this field only, so far calls/jumps (whose Op stays Op::Call/Op::Jmp) and
// control transfers the Op table does not normalize (loop/jcxz/iret/retf/
// interrupt/trap/...) fail closed instead of being mistaken for fallthrough.
// The four normalized classes coincide with Op::Call / Op::Jmp / Op::Jcc /
// Op::Ret; `Op::Unclassified` is not automatically a control transfer (`setne`,
// `imul`, SSE/x87, pushfd, ... are FlowClass::None and fall through).
enum class FlowClass : u8 {
    None = 0,       // no control transfer; extent follows fallthrough
    Call,           // normalized near call (direct or indirect); extent only falls through
    Jump,           // normalized near jmp (direct or indirect)
    Conditional,    // normalized near jcc (Op::Jcc)
    Return,         // normalized near ret / ret imm (Op::Ret)
    Unsupported,    // control transfer not represented by the normalized Op table; fail closed
    Trap,           // noreturn terminal trap (int3); extent follows no fallthrough
};

// Decoded normalized instruction. `operands` holds the visible operands only
// (explicit + implicit); hidden operands are decoder detail. Visible operands
// above 3 are a decode error (UnsupportedOperandCount), never truncated.
struct DecodedInsn {
    guest_ea ea = 0;
    u8 length = 0;
    std::array<u8, kMaxInstructionLength> raw{};

    Op op = Op::Unclassified;
    std::string mnemonic;  // diagnostics only (not a semantic key)

    std::array<Operand, 3> operands{};
    u8 operand_count = 0;

    u8 operand_width_bits = 32;
    u8 address_width_bits = 32;
    u8 stack_width_bits = 32;

    u8 legacy_prefix_count = 0;
    u8 rep = 0;  // 0 = none, 0xF2 = repne, 0xF3 = rep/repe
    bool lock = false;
    SegOverride seg_override = SegOverride::None;
    bool operand_size_override = false;
    bool address_size_override = false;
    bool has_other_prefix = false;
    InstructionEncoding encoding = InstructionEncoding::Legacy;

    Cond cond = Cond::None;
    BranchKind branch = BranchKind::None;
    std::optional<guest_ea> branch_target;

    // Appended after the original fields; default None keeps existing decode
    // behavior/expectations unchanged for non-control-flow instructions.
    FlowClass flow = FlowClass::None;

    // Register access facts derived from Zydis operand actions over all
    // operands (visible + hidden). Bits use the Gpr32 index (EAX..EDI).
    // Memory-addressing base/index registers count as reads. These masks are
    // independent of the normalized Op table so unclassified data
    // instructions still contribute read/write evidence.
    u8 gpr_read_mask = 0;
    u8 gpr_write_mask = 0;
    // Same masks restricted to visible operands (explicit register writes,
    // used for call-site preparation evidence; hidden operations such as the
    // EDX write of MUL are not explicit writes).
    u8 visible_gpr_read_mask = 0;
    u8 visible_gpr_write_mask = 0;
    // True when the instruction touches x87/MMX/SSE/AVX-style state (register
    // class or decoder category). Used to refuse floating-point/vector stack
    // argument shapes rather than guessing a 4-byte integer parameter.
    bool fp_or_vector = false;
};

struct FlagsFacts {
    FlagsMask read = 0;
    FlagsMask written = 0;
    FlagsMask undefined = 0;
};

enum class InsnRole : u8 {
    Direct,
    Helper,
    State,
    Structural,
    Abort,
};

// S0a structural annotations (design 03 §2.4); S0a does not yet emit frame
// plans, so these merely name the recognized structural form.
enum class StructuralKind : u8 {
    None = 0,
    PushEbp,
    PopEbp,
    SetFrameBase,   // mov ebp, esp
    RestoreStack,   // mov esp, ebp
    Leave,
    Ret,
    RetImm,
    SubEspImm,      // sub esp, imm8/imm32 (standard frame allocation)
    PushCalleeSaved, // push esi/edi (structured guest save)
    PopCalleeSaved,  // pop esi/edi (structured guest restore)
    // 03-S2a direct-call cluster (shared table): push eax/ecx/edx/imm32 as a
    // call argument, a direct call, and the caller-cleanup add esp,imm32.
    // These markers are accepted only in a well-formed call cluster; the guest
    // stack itself is not materialized by the shared CFG emitter.
    PushCallArg,
    CallDirect,
    AddEspImm,
};

enum class DecodeErrorKind : u8 {
    EmptyInput,
    Truncated,
    InvalidEncoding,
    InstructionTooLong,
    UnsupportedOperandCount,
    BackendInitFailed,
};

// Structured decode failure. `ea`, the bytes available at that EA and a
// human-readable reason are always populated. Zydis status is diagnostic only.
struct DecodeError {
    DecodeErrorKind kind = DecodeErrorKind::InvalidEncoding;
    guest_ea ea = 0;
    std::array<u8, kMaxInstructionLength> bytes{};
    u8 byte_count = 0;
    u32 backend_status = 0;
    std::optional<std::string> mnemonic;
    std::string reason;
};

const char* op_name(Op op) noexcept;
const char* cond_name(Cond cond) noexcept;
const char* decode_error_kind_name(DecodeErrorKind kind) noexcept;
const char* branch_kind_name(BranchKind kind) noexcept;
const char* role_name(InsnRole role) noexcept;
const char* structural_kind_name(StructuralKind kind) noexcept;

}  // namespace age::engine::codegen
