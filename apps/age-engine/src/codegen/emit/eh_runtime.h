// SEH/EH runtime classification table (apps/age-engine/abi/eh-runtime.tsv).
//
// A frozen EA-anchored table: every entry names a guest EA, a class, and one
// of two dispositions. `host_override` EAs are hand-written abort stubs (a
// direct call / tail-jmp to them is a structured `rt::seh_unimplemented`
// abort); `not_generated` EAs are compiler artifacts/fragments that must not
// be generated at all (an emitted direct call / tail-jmp to them is a build
// failure). The driver parses the table strictly and cross-checks it against
// groups.tsv, host-overrides.tsv and manual-overrides.tsv (DENY).
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "codegen/emit/emit.h"
#include "codegen/emit/host_overrides.h"

namespace age::engine::codegen::emit {

enum class EhDisposition : u8 {
    HostOverride = 0,
    NotGenerated,
};

struct EhRuntimeEntry {
    guest_ea ea = 0;
    std::string eh_class;
    EhDisposition disposition = EhDisposition::HostOverride;
    std::string note;
};

struct EhRuntimePlan {
    // Sorted ascending by EA. `find` is a binary search.
    std::vector<EhRuntimeEntry> entries;
    const EhRuntimeEntry* find(guest_ea ea) const;
};

// Strict TSV parser. Format (tab separated, '#' comments and blank lines
// allowed, optional UTF-8 BOM, CRLF tolerated):
//   EH <TAB> ea <TAB> class <TAB> disposition <TAB> note
// An optional exact header line `EH<TAB>ea<TAB>class<TAB>disposition<TAB>note`
// is consumed when it is the first non-comment line. The EA must be exactly
// 0x%08X (non-zero, 32-bit) and unique; class must be one of the 15 design
// class values; disposition must be host_override or not_generated; note must
// be non-empty. Any malformed line is rejected with a line-numbered message.
bool parse_eh_runtime(std::string_view text, EhRuntimePlan* out,
                      std::string* error);
bool load_eh_runtime_file(const std::string& path, EhRuntimePlan* out,
                          std::string* error);

bool is_eh_runtime_class(std::string_view name);
bool is_eh_runtime_disposition(std::string_view name);
const char* eh_disposition_name(EhDisposition disposition);
// host_override -> EhTarget::AbortTrigger, not_generated -> EhTarget::Forbidden.
EhTarget eh_target_for_disposition(EhDisposition disposition);

// Cross-table validation inputs (pure: guard-testable, no file access).
struct EhRuntimeCrossCheck {
    // Every EA present in the input group table (groups.tsv).
    std::span<const guest_ea> group_eas;
    // Parsed host-overrides.tsv; null means "no host overrides".
    const HostBodyOverrides* host_overrides = nullptr;
    // Parsed manual-overrides.tsv (only the DENY set is consulted); null
    // means "no manual overrides".
    const abi::ManualAbiOverride* manual_overrides = nullptr;
};

// Rules:
//   - every plan EA exists in the input group table;
//   - every host_override EA has a HOST record with reason == crt_eh_runtime;
//   - every HOST record with reason == crt_eh_runtime names a host_override
//     EA from the plan (other reasons are not part of this table);
//   - a not_generated EA has no HOST record;
//   - no plan EA (either disposition) may be a manual DENY.
// On failure returns false and writes an EA-named message to `error`.
bool validate_eh_runtime_plan(const EhRuntimePlan& plan,
                              const EhRuntimeCrossCheck& cross,
                              std::string* error);

}  // namespace age::engine::codegen::emit
