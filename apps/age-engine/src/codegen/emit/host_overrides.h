// Host-implemented function contract (apps/age-engine/abi/host-overrides.tsv).
//
// A host override replaces only the *body* of a guest function: the ABI is
// still resolved from the frozen group table / manual-overrides.tsv, and the
// generated functions.hpp prototype and guest_dispatch_table.cpp entry stay in
// place.  The emitter must not emit a body for the EA; a marker comment is
// written instead and a hand-written C++ definition provides guest_fn_<EA>.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "codegen/emit/emit.h"

namespace age::engine::codegen::emit {

struct HostBodyOverride {
    guest_ea ea = 0;
    std::string reason;
    std::string note;
};

struct HostBodyOverrides {
    std::map<guest_ea, HostBodyOverride> entries;
};

// Strict TSV parser. Format (tab separated, comments and blank lines allowed,
// optional UTF-8 BOM, CRLF tolerated):
//   HOST <TAB> ea <TAB> reason <TAB> note
// The EA must be a non-zero 32-bit hex value, reason/note must be non-empty,
// and every EA may appear only once. Any malformed line is rejected with a
// line-numbered diagnostic (never silently skipped).
bool parse_host_overrides(std::string_view text, HostBodyOverrides* out,
                          std::string* error);
bool load_host_overrides_file(const std::string& path,
                              HostBodyOverrides* out, std::string* error);

// The EmitResult produced by the driver for a host override: no generated
// body, only the `// host-implemented: ...` marker comment. spots/whole_reason
// are empty and decoded/lowered counts are zero.
EmitResult make_host_override_result(const HostBodyOverride& entry);

// Driver-side fail-closed ABI check: a host override still needs a resolved
// (generated) ABI. resolution.generated == false is an error; the driver exits
// with status 2 before writing any output.
bool validate_host_override_abi(const HostBodyOverride& entry,
                                const abi::BodyAbiResolution& resolution,
                                std::string* error);

}  // namespace age::engine::codegen::emit
