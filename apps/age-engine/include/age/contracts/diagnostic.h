#pragma once

#include <optional>
#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine {

// Unified build/run diagnostic (design 12 §4.1 field names and meaning; B19).
struct Diagnostic {
    u32 schema_version;
    std::string phase;    // configure/input/analyze/plan/emit/compile/link/run
    std::string code;     // stable code, e.g. gen.op_unclassified
    std::string severity; // error/fatal/warning/info
    std::string module;   // guest module name/sha256 (may be empty)
    std::optional<guest_ea> fn_ea;
    std::optional<guest_ea> insn_ea;
    std::optional<std::string> mnemonic;
    std::optional<std::string> form;  // prologue kind / FP idiom / ABI variant / ...
    std::string reason;               // human-readable, includes owner/problem
    std::vector<std::string> candidates;
    std::string report_anchor;        // report location/evidence, if any
};

}  // namespace age::engine
