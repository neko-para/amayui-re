// Isolated, file-serializable data structures for code generation (Layer 4).
//
// Design goal: decouple C++ code emission from in-memory analysis state
// (BodyAbiFacts / BodyAbiResolution pointers). Every record is plain value
// data anchored by binary guest EAs and can be written to / loaded from
// deterministic TSV files, with human override layers merged cleanly on top
// of automated outputs (priority: Override > Auto).
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "abi/body_abi.h"
#include "age/contracts/types.h"

namespace age::engine::codegen::emit {

// Bitmask for register arguments in x86-32 calling conventions.
enum class RegArgMask : u8 {
    None = 0,
    Eax  = 1u << 0,
    Ecx  = 1u << 1,
    Edx  = 1u << 2,
    Ebx  = 1u << 3,
    Esi  = 1u << 4,
    Edi  = 1u << 5,
};

constexpr RegArgMask operator|(RegArgMask a, RegArgMask b) noexcept {
    return static_cast<RegArgMask>(static_cast<u8>(a) | static_cast<u8>(b));
}
constexpr RegArgMask operator&(RegArgMask a, RegArgMask b) noexcept {
    return static_cast<RegArgMask>(static_cast<u8>(a) & static_cast<u8>(b));
}
constexpr bool has_reg_arg(RegArgMask mask, RegArgMask bit) noexcept {
    return (static_cast<u8>(mask) & static_cast<u8>(bit)) != 0u;
}

// Origin of a serialized record (for auditability and override precedence).
enum class RecordSource : u8 {
    Auto = 0,
    Derived,
    Override,
    Conflict,
};

const char* record_source_name(RecordSource source) noexcept;
std::optional<RecordSource> parse_record_source(std::string_view text) noexcept;

// Layer 3 -> Layer 4: pure value representation of a function's ABI boundary.
// Replaces raw pointers to in-memory abi::BodyAbiResolution at emit time.
struct FunctionAbiRecord {
    guest_ea entry_ea = 0;
    std::string symbol;
    bool generated = false;
    RegArgMask reg_args = RegArgMask::None;
    u8 stack_args = 0;
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    abi::CleanupOwner cleanup = abi::CleanupOwner::Unknown;
    bool noreturn = false;
    RecordSource source = RecordSource::Auto;
    std::string note;
};

// Layer 3 -> Layer 4: resolved ABI for an indirect call site.
struct IndirectCallAbiRecord {
    guest_ea call_ea = 0;
    std::string target_kind;  // reg | abs | mem | ebp | unknown
    guest_ea target_ea = 0;   // resolved single target or abs slot (0 if none)
    std::vector<guest_ea> candidates;
    RegArgMask reg_args = RegArgMask::None;
    u8 stack_args = 0;
    abi::ReturnKind return_kind = abi::ReturnKind::Unknown;
    abi::CleanupOwner cleanup = abi::CleanupOwner::Unknown;
    RecordSource source = RecordSource::Auto;
    std::string note;
};

// Layer 1: vtable slot mapping (from .rdata scan + ctor/dtor verification or
// human abi/vtable-overrides.tsv).
struct VTableSlotRecord {
    guest_ea vtable_ea = 0;
    u32 slot_off = 0;
    guest_ea target_ea = 0;
    std::int32_t this_adjust = 0;
    bool verified_by_ctor = false;
    RecordSource source = RecordSource::Auto;
    std::string note;
};

// Layer 2: finite dataflow fact (either automatically derived or manually
// seeded in abi/dataflow-overrides.tsv).
struct DataflowFactRecord {
    guest_ea site_ea = 0;     // function entry (for param facts) or call/insn EA
    std::string location;     // e.g. "ecx", "eax", "stack:+0x04", "mem:0x..."
    guest_ea vtable_ea = 0;   // 0 if not a vtable pointer fact
    std::vector<guest_ea> candidates;
    RecordSource source = RecordSource::Auto;
    std::string note;
};

// Immutable, sorted snapshot consumed by codegen (no pointers into analysis
// memory). All lookup methods use binary search on EA keys.
struct CodegenSnapshot {
    std::vector<FunctionAbiRecord> function_abis;         // sorted by entry_ea
    std::vector<IndirectCallAbiRecord> indirect_abis;     // sorted by call_ea
    std::vector<VTableSlotRecord> vtable_slots;           // sorted by (vtable_ea, slot_off)
    std::vector<DataflowFactRecord> dataflow_facts;       // sorted by (site_ea, location)

    // Sort all tables deterministically (deduplicating on merge helpers).
    void sort_all();

    const FunctionAbiRecord* find_function_abi(guest_ea entry_ea) const noexcept;
    const IndirectCallAbiRecord* find_indirect_abi(guest_ea call_ea) const noexcept;
    const VTableSlotRecord* find_vtable_slot(guest_ea vtable_ea, u32 slot_off) const noexcept;
};

// Formatting helpers (lowercase comma-separated reg names, e.g. "ecx,edx" or "-").
std::string format_reg_args(RegArgMask mask);
std::optional<RegArgMask> parse_reg_args(std::string_view text) noexcept;

// Deterministic TSV serialization (pure string level).
std::string serialize_function_abis_tsv(std::span<const FunctionAbiRecord> records);
std::string serialize_indirect_abis_tsv(std::span<const IndirectCallAbiRecord> records);
std::string serialize_vtable_slots_tsv(std::span<const VTableSlotRecord> records);
std::string serialize_dataflow_facts_tsv(std::span<const DataflowFactRecord> records);

// TSV parsing (returns false and populates `error` on malformed input).
bool parse_function_abis_tsv(std::string_view text,
                             std::vector<FunctionAbiRecord>& out,
                             std::string& error);
bool parse_indirect_abis_tsv(std::string_view text,
                             std::vector<IndirectCallAbiRecord>& out,
                             std::string& error);
bool parse_vtable_slots_tsv(std::string_view text,
                            std::vector<VTableSlotRecord>& out,
                            std::string& error);
bool parse_dataflow_facts_tsv(std::string_view text,
                              std::vector<DataflowFactRecord>& out,
                              std::string& error);

// Merge helpers: `overrides` take precedence over `auto_records` on key match.
std::vector<FunctionAbiRecord> merge_function_abis(
    std::span<const FunctionAbiRecord> auto_records,
    std::span<const FunctionAbiRecord> overrides);

std::vector<IndirectCallAbiRecord> merge_indirect_abis(
    std::span<const IndirectCallAbiRecord> auto_records,
    std::span<const IndirectCallAbiRecord> overrides);

std::vector<VTableSlotRecord> merge_vtable_slots(
    std::span<const VTableSlotRecord> auto_records,
    std::span<const VTableSlotRecord> overrides);

}  // namespace age::engine::codegen::emit
