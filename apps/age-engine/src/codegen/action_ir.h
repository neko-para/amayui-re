// Module 03 M1a Action IR (design-03-m1a-action-ir §3).
//
// A function-level snapshot produced by P1.MachineToAction from the single
// FunctionAnalysis. It is a value/observation IR: no C++ text, no out:: syntax,
// no GuestAbi/FunctionTable/call plan, no raw instruction bytes, no ABI
// lowering decision. M1a defines the frozen M1a subset of node kinds and keeps
// the AbiCall slot reserved; M1b defines the AbiCall payload/validator and P4
// produces AbiCall nodes (validate_action_program dispatches by version).
#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen::action {

struct NodeId {
    u32 value = 0;  // 1-based; 0 is invalid
    friend bool operator==(const NodeId&, const NodeId&) = default;
    friend auto operator<=>(const NodeId&, const NodeId&) = default;
};

struct BlockId {
    u32 value = 0;  // 0-based index into ActionProgram::blocks
    friend bool operator==(const BlockId&, const BlockId&) = default;
    friend auto operator<=>(const BlockId&, const BlockId&) = default;
};

// M1b additive: M1a is the P1 output version; P4 sets M1b once it produces an
// AbiCall. validate_action_program dispatches on the version: the M1a branch
// keeps rejecting AbiCall, the M1b branch validates the AbiCall payload.
enum class ActionIrVersion : u8 { M1a = 1, M1b = 2 };

enum class ActionKind : u8 {
    Assign = 0,
    Load,
    Store,
    IntOp,
    Compare,
    AddressOf,
    Branch,
    Jump,
    Return,
    CallSite,
    Opaque,
    FrameStructure,
    CalleeSavedSave,
    CalleeSavedRestore,
    CallArgPush,
    CallCleanup,
    Nop,
    // Reserved slot for M1b P4. M1a never produces/validates it and the
    // terminal set keeps it outside legal_actions.
    AbiCall,
    // M4 test-only additive Composite kind (M1b/v2 only; P1 never emits it).
    // It represents a 32-bit register zeroing with no flags/memory/call
    // effects. P2 produces it; P6 v3 selects Direct; P7 lowers it through the
    // single shared zeroing emit helper.
    ZeroReg,
};

enum class OpaqueReason : u16 {
    None = 0,
    NoExtractionRule,
    MemoryReadModifyWrite,
    UnsupportedMemoryAddressForm,
    UnsupportedWidth,
    FrameRegisterValue,
    EhStructuralForm,
    SegmentAccessForm,
    StackPopToValue,
    UnsupportedStructuralForm,
    Other,
};

enum class FrameStructureKind : u8 {
    PushEbp,
    SetFrameBase,
    RestoreStack,
    SubEspImm,
    PopEbp,
};

enum class IntOpKind : u8 { Add, Sub, SubBorrow, And, Or, Xor, Inc, Sar, Shr };
enum class CompareKind : u8 { Cmp, Test };
enum class StackOp : u8 { Push, Pop, SubEsp, AddEsp, SetFrameBase, RestoreStack };

struct RegEffect {
    Gpr32 gpr = Gpr32::Eax;
    u8 width_bits = 32;
    u8 byte_offset = 0;
    bool read = false;
    bool write = false;
    bool clobber = false;
    friend bool operator==(const RegEffect&, const RegEffect&) = default;
};

enum class MemoryKind : u8 {
    None,
    StackArg,
    StackLocal,
    General,
    FrameIndexed,
    FrameOther,
    Absolute,
    EspRelative,
    Unknown,
};

struct MemoryRef {
    MemoryKind kind = MemoryKind::Unknown;
    bool has_base = false;
    Gpr32 base = Gpr32::Eax;
    bool has_index = false;
    Gpr32 index = Gpr32::Eax;
    u8 scale = 1;
    std::int32_t disp = 0;
    SegOverride segment = SegOverride::None;
    u8 address_width_bits = 32;
    u8 width_bits = 0;
    bool read = false;
    bool write = false;
    bool is_lea_address = false;
    bool is_call_target = false;
    bool may_alias_unknown = true;
    friend bool operator==(const MemoryRef&, const MemoryRef&) = default;
};

struct StackEffect {
    StackOp op = StackOp::Push;
    u8 width_bits = 0;
    u32 imm = 0;
    friend bool operator==(const StackEffect&, const StackEffect&) = default;
};

struct EffectSet {
    std::vector<RegEffect> regs;
    std::vector<MemoryRef> mems;  // M1a: 0..1 entries
    FlagsMask flags_read = 0;
    FlagsMask flags_written = 0;
    FlagsMask flags_undefined = 0;
    std::optional<StackEffect> stack;
    bool is_call = false;
    bool may_throw = false;
    bool unknown = false;
    friend bool operator==(const EffectSet&, const EffectSet&) = default;
};

struct DataRef {
    DataId id;
    Revision revision = 0;
    friend bool operator==(const DataRef&, const DataRef&) = default;
};

struct ImportDecisionRef {
    ImportDecisionId id;
    Revision revision = 0;
    friend bool operator==(const ImportDecisionRef&, const ImportDecisionRef&) = default;
};

enum class ValueKind : u8 {
    GuestGpr,
    Immediate,
    Flags,
    Memory,
    DataRef,
    ImportDecisionRef,
};

struct ValueRef {
    ValueKind kind = ValueKind::Immediate;
    Gpr32 gpr = Gpr32::Eax;
    u8 width_bits = 0;
    u8 byte_offset = 0;
    u32 imm = 0;
    FlagsMask flags = 0;
    MemoryRef mem;
    DataRef data;
    ImportDecisionRef import;
    friend bool operator==(const ValueRef&, const ValueRef&) = default;
};

// M1a P1 leaves this empty; P3/P4/P6/M6 will fill it.
struct Requirement {
    enum class Kind : u8 {
        Helper,
        FramePlan,
        EhEmitPlan,
        TargetAbi,
        HostRoute,
        ModuleData,
        ImportDecision,
        AddressStorage,
    };
    Kind kind = Kind::Helper;
    u32 id = 0;
    Owner owner = Owner::Unknown;
    friend bool operator==(const Requirement&, const Requirement&) = default;
};

// ---------------------------------------------------------------------------
// Payloads. Each ActionKind maps 1:1 to one of these variants (except the
// reserved AbiCall slot, which intentionally has no payload in M1a).
// ---------------------------------------------------------------------------

struct AssignPayload {
    Gpr32 dst = Gpr32::Eax;
    u8 dst_width_bits = 32;
    u8 dst_byte_offset = 0;
    bool source_is_imm = false;
    Gpr32 src = Gpr32::Eax;
    u8 src_width_bits = 32;
    u8 src_byte_offset = 0;
    u32 imm = 0;
    friend bool operator==(const AssignPayload&, const AssignPayload&) = default;
};

struct LoadPayload {
    Gpr32 dst = Gpr32::Eax;
    u8 dst_width_bits = 32;
    u8 dst_byte_offset = 0;
    MemoryRef mem;
    friend bool operator==(const LoadPayload&, const LoadPayload&) = default;
};

struct StorePayload {
    MemoryRef mem;
    bool source_is_imm = false;
    Gpr32 src = Gpr32::Eax;
    u8 src_width_bits = 32;
    u8 src_byte_offset = 0;
    u32 imm = 0;
    friend bool operator==(const StorePayload&, const StorePayload&) = default;
};

struct IntOpPayload {
    IntOpKind op = IntOpKind::Add;
    Gpr32 dst = Gpr32::Eax;
    u8 width_bits = 32;
    bool destination_read = true;  // false for e.g. xor r,r zeroing (from F1 effect)
    bool has_source = false;
    ValueRef source;
    friend bool operator==(const IntOpPayload&, const IntOpPayload&) = default;
};

// M4 additive Composite payload: 32-bit GPR zeroing (width 32 only).
struct ZeroRegPayload {
    Gpr32 dst = Gpr32::Eax;
    u8 width_bits = 32;
    friend bool operator==(const ZeroRegPayload&, const ZeroRegPayload&) = default;
};

struct ComparePayload {
    CompareKind kind = CompareKind::Cmp;
    u8 width_bits = 32;
    ValueRef lhs;
    ValueRef rhs;
    friend bool operator==(const ComparePayload&, const ComparePayload&) = default;
};

struct AddressOfPayload {
    Gpr32 dst = Gpr32::Eax;
    u8 width_bits = 32;
    MemoryRef address;
    friend bool operator==(const AddressOfPayload&, const AddressOfPayload&) = default;
};

struct BranchPayload {
    Cond cond = Cond::None;
    FlagsMask flags_read = 0;
    BlockId target;
    friend bool operator==(const BranchPayload&, const BranchPayload&) = default;
};

struct JumpPayload {
    BlockId target;
    friend bool operator==(const JumpPayload&, const JumpPayload&) = default;
};

struct ReturnPayload {
    u16 ret_imm_bytes = 0;
    friend bool operator==(const ReturnPayload&, const ReturnPayload&) = default;
};

enum class CallTargetForm : u8 { Direct, Register, Memory };

struct CallSiteFactRef {
    guest_ea call_ea = 0;
    friend bool operator==(const CallSiteFactRef&, const CallSiteFactRef&) = default;
    friend auto operator<=>(const CallSiteFactRef&, const CallSiteFactRef&) = default;
};

struct CallSitePayload {
    CallTargetForm target_form = CallTargetForm::Direct;
    guest_ea target_ea = 0;
    Gpr32 target_reg = Gpr32::Eax;
    MemoryRef target_mem;
    CallSiteFactRef fact;
    std::vector<NodeId> arg_nodes;  // guest stack order (args[0] first)
    std::optional<NodeId> cleanup_node;
    bool has_cleanup = false;
    u32 cleanup_bytes = 0;
    abi::RegSet caller_saved_writes;  // observed clobber set
    friend bool operator==(const CallSitePayload&, const CallSitePayload&) = default;
};

// M1b P4 product: a direct call resolved from the immutable CallEmitPlan.
// It carries the call source EA, resolved direct target/host symbol, plan-order
// arguments, cleanup metadata and observed caller-saved clobber set. It does
// not claim `this`/AEI/target ABI identity and is not read from FunctionTable.
enum class AbiCallArgKind : u8 { Gpr, Imm32, Reg };

struct AbiCallArg {
    AbiCallArgKind kind = AbiCallArgKind::Gpr;
    Gpr32 gpr = Gpr32::Eax;  // Gpr / Reg
    u8 width_bits = 32;
    u32 imm = 0;
    guest_ea push_ea = 0;  // Gpr/Imm32 source push; Reg is 0
    friend bool operator==(const AbiCallArg&, const AbiCallArg&) = default;
};

struct AbiCallPayload {
    guest_ea call_ea = 0;
    guest_ea target_ea = 0;   // direct resolved target; no target ABI read
    std::string host_symbol;  // resolver output; P4 does not revalidate
    std::vector<AbiCallArg> args;  // plan order
    bool has_cleanup = false;
    u32 cleanup_bytes = 0;
    guest_ea cleanup_ea = 0;
    abi::RegSet caller_saved_writes;  // observed clobber, not target writes
    Gpr32 result_gpr = Gpr32::Eax;    // current host call returns U32/EAX
    u8 result_width_bits = 32;
    friend bool operator==(const AbiCallPayload&, const AbiCallPayload&) = default;
};

struct OpaquePayload {
    OpaqueReason reason = OpaqueReason::None;
    Op op = Op::Unclassified;
    StructuralKind structure = StructuralKind::None;
    friend bool operator==(const OpaquePayload&, const OpaquePayload&) = default;
};

struct FrameStructurePayload {
    FrameStructureKind kind = FrameStructureKind::PushEbp;
    bool push_is_imm = false;
    u32 push_imm_value = 0;
    bool push_is_reg = false;
    Gpr32 push_reg = Gpr32::Eax;
    u32 imm = 0;  // SubEspImm allocation / AddEsp cleanup bytes
    friend bool operator==(const FrameStructurePayload&, const FrameStructurePayload&) = default;
};

struct CalleeSavedPayload {
    Gpr32 reg = Gpr32::Ebx;
    friend bool operator==(const CalleeSavedPayload&, const CalleeSavedPayload&) = default;
};

struct CallArgPushPayload {
    bool is_imm = false;
    u32 imm = 0;
    bool is_reg = false;
    Gpr32 reg = Gpr32::Eax;
    u8 width_bits = 32;
    std::optional<u32> stack_off;  // observed by F1 call facts when claimed
    friend bool operator==(const CallArgPushPayload&, const CallArgPushPayload&) = default;
};

struct CallCleanupPayload {
    u32 imm_bytes = 0;
    friend bool operator==(const CallCleanupPayload&, const CallCleanupPayload&) = default;
};

struct NopPayload {
    friend bool operator==(const NopPayload&, const NopPayload&) = default;
};

struct ActionNode {
    NodeId id{};
    ActionKind kind = ActionKind::Opaque;
    std::vector<SourceRef> sources;
    std::vector<ValueRef> inputs;
    std::vector<ValueRef> outputs;
    EffectSet effects;
    std::vector<Requirement> requirements;  // empty in M1a
    // M4 additive Composite provenance (shape only; validator checks presence,
    // the audit evidence is B3 coverage/rule hits/tests, not these fields).
    // origin_nodes lists the consumed/retired input NodeIds; effect_proof is
    // the owner proof for changed/removed effects.
    std::vector<NodeId> origin_nodes;
    std::optional<EffectProof> effect_proof;
    std::variant<AssignPayload, LoadPayload, StorePayload, IntOpPayload,
                 ZeroRegPayload, ComparePayload, AddressOfPayload, BranchPayload,
                 JumpPayload, ReturnPayload, CallSitePayload, AbiCallPayload,
                 OpaquePayload, FrameStructurePayload, CalleeSavedPayload,
                 CallArgPushPayload, CallCleanupPayload, NopPayload>
        payload;
    friend bool operator==(const ActionNode&, const ActionNode&) = default;
};

struct ActionBlock {
    std::optional<guest_ea> label_ea;  // CFG block.begin
    std::vector<NodeId> nodes;         // instruction order
    std::vector<BlockId> successors;   // CFG successors, same order
    friend bool operator==(const ActionBlock&, const ActionBlock&) = default;
};

struct ActionProgram {
    ActionIrVersion version = ActionIrVersion::M1a;  // P1 emits M1a; P4 sets M1b on AbiCall
    Revision revision = 0;  // P1 fills 0; PassManager commit assigns the revision
    guest_ea function_ea = 0;
    BlockId entry{};
    std::vector<ActionBlock> blocks;  // same order/count as FunctionAnalysis::cfg.blocks
    std::vector<ActionNode> nodes;    // ascending NodeId; P1 assigns 1..N
    friend bool operator==(const ActionProgram&, const ActionProgram&) = default;
};

struct ActionProgramValidation {
    std::string code;
    std::string reason;
    std::optional<NodeId> node;
    std::optional<BlockId> block;
};

// Full structural/field validation of an ActionProgram. Returns false and
// fills *error on failure; on success returns true and leaves *error alone.
bool validate_action_program(const ActionProgram& program,
                             ActionProgramValidation* error);

// The single sparse-safe NodeId lookup helper. program.nodes is strictly
// ascending by NodeId (validate_action_program); this searches by NodeId
// (lower_bound) and never indexes nodes[id.value - 1]. Returns nullptr when the
// NodeId is missing; never renumbers, compacts or mutates the program.
const ActionNode* action_node_by_id(const ActionProgram& program, NodeId id);

// Global source-EA uniqueness over ALL nodes and ALL node.sources (not just
// single-source nodes or one node). Returns false on the first duplicate and
// optionally reports the duplicate EA and the two nodes involved (first node
// already seen, second node repeating it). Does not change NodeId rules.
bool action_sources_unique(const ActionProgram& program,
                           guest_ea* duplicate_ea = nullptr,
                           NodeId* first_node = nullptr,
                           NodeId* second_node = nullptr);

const char* action_kind_name(ActionKind kind) noexcept;
const char* opaque_reason_name(OpaqueReason reason) noexcept;

// M4 test-only shared Action-level zeroing predicate: XOR/SUB same non-frame
// 32-bit GPR. It is the single Action predicate used by P2 ZeroIdiom and by
// P7's existing IntOp zeroing branch (the F1 machine-level
// detail::is_zeroing_idiom matches the same set).
bool is_zeroing_intop_payload(const IntOpPayload& payload) noexcept;
bool is_zeroing_intop(const ActionNode& node) noexcept;

}  // namespace age::engine::codegen::action
