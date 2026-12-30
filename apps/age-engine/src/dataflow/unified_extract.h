// Unified Constraint Dataflow (v2.1) - Phase 1 extractor, PE oracle, IAT
// pre-seeding, and optional dataflow-overrides loader.
//
// Zero special cases, zero dependency on legacy type_lattice / fn_dataflow /
// indirect_dataflow, and intentionally does NOT call analysis::build_cfg (which
// prunes switch case blocks and rejects group-ranges.tsv blocks below entry).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "analysis/switch_facts.h"
#include "dataflow/unified_constraint.h"
#include "loader/pe_image.h"

namespace age::engine::dataflow::unified {

// ---------------------------------------------------------------------------
// 1. PeGlobalMemoryOracle (GlobalMemoryOracle backed by loader::PeImage)
// ---------------------------------------------------------------------------

class PeGlobalMemoryOracle final : public GlobalMemoryOracle {
public:
    PeGlobalMemoryOracle(const loader::PeImage& image,
                         std::set<guest_ea> code_entries = {});

    bool is_readonly(guest_ea addr) const override;
    std::optional<u32> read_u32(guest_ea addr) const override;
    std::optional<u16> read_u16(guest_ea addr) const override;
    std::optional<u8> read_u8(guest_ea addr) const override;
    bool in_pe_data_range(guest_ea addr) const override;
    bool in_code_entries(guest_ea addr) const override;

    void set_code_entries(std::set<guest_ea> entries) {
        code_entries_ = std::move(entries);
    }
    const std::set<guest_ea>& code_entries() const noexcept {
        return code_entries_;
    }

private:
    const loader::PeImage& image_;
    std::set<guest_ea> code_entries_;
};

// ---------------------------------------------------------------------------
// 2. Sidecar tables (group-ranges.tsv, entries-v2.tsv, import-contracts.tsv)
// ---------------------------------------------------------------------------

struct GroupRangeEntry {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
};

using GroupRangesMap = std::map<guest_ea, std::vector<GroupRangeEntry>>;

struct ImportContract {
    guest_ea slot_ea = 0;
    std::string dll;
    std::string import_key;
    std::string conv;
    u8 stack_slots = 0;
    bool varargs = false;
    bool ok = false;

    // Converts contract fields into a locked AbiSummary (stack_slots * 4).
    AbiSummary to_abi_summary() const noexcept;
};

// Parse import-contracts.tsv text (pure helper, also used by unit tests).
bool parse_import_contracts_tsv(const std::string& text,
                                std::map<guest_ea, ImportContract>& out,
                                std::string* error = nullptr);

bool load_import_contracts_tsv(const std::string& path,
                               std::map<guest_ea, ImportContract>& out,
                               std::string* error = nullptr);

bool load_entries_v2_tsv(const std::string& path,
                         std::vector<guest_ea>& out_entries,
                         std::string* error = nullptr);

// Loads group-ranges.tsv (both RANGE and INSN records). For INSN records,
// decodes the instruction at `ea` from `image` to obtain `[ea, ea + len)`.
bool load_group_ranges_tsv(const std::string& path,
                           const loader::PeImage& image,
                           GroupRangesMap& out,
                           std::string* error = nullptr);

// Pre-seed locked external FnPtr facts into GlobalData for PE imports merged
// with import-contracts.tsv. Returns the number of pre-seeded IAT slots.
std::size_t preseed_iat_imports(
    UnifiedProgram& program,
    const loader::PeImage& image,
    const std::map<guest_ea, ImportContract>& contracts);

// Optional loader for abi/dataflow-overrides.tsv. Returns true and does
// nothing when the file does not exist.
bool load_optional_dataflow_overrides(const std::string& path,
                                      UnifiedProgram& program,
                                      std::string* error = nullptr);

// v2.2: Pre-seed locked FunctionMeta::initial_abi facts for host functions
// listed in abi/host-overrides.tsv using signatures from
// abi/manual-overrides.tsv (GROUP/MEMBER/RETEA). Silently skips missing files.
// Optionally populates `out_eh_runtime_eas` with EAs whose reason is
// "crt_eh_runtime". Returns the number of host functions pre-seeded.
std::size_t preseed_host_overrides(
    const std::string& host_overrides_path,
    const std::string& manual_overrides_path,
    UnifiedProgram& program,
    std::set<guest_ea>* out_eh_runtime_eas = nullptr,
    std::string* error = nullptr);

// ---------------------------------------------------------------------------
// 3. Self-built CFG & Phase 1 single-function extraction
// ---------------------------------------------------------------------------

struct ExtractRange {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
};

struct ExtractCfgEdge {
    std::size_t from_block = 0;
    std::size_t to_block = 0;
    bool is_backedge = false;
};

struct ExtractBasicBlock {
    std::size_t index = 0;
    guest_ea start_ea = 0;
    guest_ea end_ea = 0;
    std::vector<guest_ea> insn_eas;
    std::vector<std::size_t> succs;
    std::vector<std::size_t> preds;
    std::vector<std::size_t> backedge_preds;
};

struct ExtractCfg {
    guest_ea entry_ea = 0;
    std::vector<ExtractBasicBlock> blocks;
    std::vector<ExtractCfgEdge> edges;
    std::map<guest_ea, std::size_t> ea_to_block;
    std::size_t switch_sites_applied = 0;
    std::size_t decoded_insns = 0;
};

// Byte reader callback: given guest EA, returns a span of readable bytes
// starting at `ea` (empty if unreadable / unmapped).
using CodeBytesReader = std::function<std::span<const u8>(guest_ea ea)>;

struct FunctionExtractInput {
    guest_ea entry_ea = 0;
    std::vector<ExtractRange> normal_ranges;
    std::vector<codegen::SwitchTableFact> switch_tables;
    const std::set<guest_ea>* known_entries = nullptr;
    const std::set<guest_ea>* eh_runtime_eas = nullptr;
};

struct FunctionExtractStats {
    std::size_t blocks = 0;
    std::size_t insns = 0;
    std::size_t constraints_added = 0;
    std::size_t switch_edges = 0;
    std::size_t seh_exempt_loads = 0;
    std::size_t seh_exempt_stores = 0;
    std::size_t string_stosd = 0;
    std::size_t string_movsd = 0;
};

// Build a self-contained CFG over `normal_ranges` + `switch_tables` without
// calling analysis::build_cfg.
ExtractCfg build_extract_cfg(const FunctionExtractInput& input,
                             const CodeBytesReader& reader);

// Extract a single function into `program` using a caller-supplied byte reader.
// Ideal for unit tests over synthetic machine code buffers.
FunctionExtractStats extract_function_into_program(
    UnifiedProgram& program,
    const FunctionExtractInput& input,
    const CodeBytesReader& reader);

// Convenience wrapper for a contiguous synthetic byte buffer mapped at
// `base_ea` (covers `[base_ea, base_ea + bytes.size())`).
FunctionExtractStats extract_function_from_bytes(
    UnifiedProgram& program,
    guest_ea entry_ea,
    std::span<const u8> bytes,
    guest_ea base_ea,
    const std::vector<codegen::SwitchTableFact>& switch_tables = {},
    const std::vector<ExtractRange>& extra_ranges = {},
    const std::set<guest_ea>* known_entries = nullptr);

// Extract a single function directly from a PE image using
// `recover_function_extent` merged with optional `group-ranges.tsv` records.
FunctionExtractStats extract_function_from_pe(
    UnifiedProgram& program,
    const loader::PeImage& image,
    guest_ea entry_ea,
    const std::vector<guest_ea>& other_entries,
    const GroupRangesMap* group_ranges = nullptr,
    const std::set<guest_ea>* known_entries = nullptr,
    ExtractCfg* out_cfg = nullptr,
    const std::set<guest_ea>* eh_runtime_eas = nullptr);

// Whole-program Phase 1 driver: loads entries/ranges/contracts/overrides,
// pre-seeds IAT imports, and extracts up to `max_funcs` (0 = all) functions.
struct ExtractProgramOptions {
    std::string abi_dir;
    std::size_t max_funcs = 0;
};

struct ExtractProgramSummary {
    std::size_t functions_loaded = 0;
    std::size_t functions_extracted = 0;
    std::size_t iat_slots_preseeded = 0;
    std::size_t total_blocks = 0;
    std::size_t total_insns = 0;
    std::size_t total_constraints = 0;
    std::size_t total_switch_edges = 0;
    std::set<guest_ea> code_entries;
};

bool extract_program_from_pe(const loader::PeImage& image,
                             const ExtractProgramOptions& opts,
                             UnifiedProgram& program,
                             ExtractProgramSummary* out_summary = nullptr,
                             std::string* error = nullptr);

}  // namespace age::engine::dataflow::unified
