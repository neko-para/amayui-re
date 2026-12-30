// Module 03: shared per-instruction classification result types.
//
// Extracted in R4a-1. `CfgInsn` (cfg.h) carries InsnFacts and ClassifyResult,
// so this neutral header keeps the main path independent of the former legacy
// classifier header (removed in R4b-1a).
#pragma once

#include <optional>

#include "age/contracts/diagnostic.h"
#include "analysis/insn_effects.h"
#include "analysis/ir.h"

namespace age::engine::codegen {

struct InsnFacts {
    InsnRole role = InsnRole::Abort;
    StructuralKind structure = StructuralKind::None;
    FlagsFacts flags;
};

struct ClassifyResult {
    std::optional<InsnFacts> facts;
    std::optional<Diagnostic> diagnostic;
    // Full validated instruction effects. The union classifier fills both
    // facts and effects; classifiers that only fill facts leave effects empty.
    std::optional<InsnEffects> effects;

    bool ok() const noexcept { return facts.has_value(); }
};

}  // namespace age::engine::codegen
