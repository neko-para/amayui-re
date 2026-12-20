// Module 03 M1b-2: neutral CFG flags-liveness plan.
//
// Moved verbatim from the retired CfgEmitter header (cfg_emitter.h) so that the
// flags-lowering view (A1/ActionLoweringFlags) no longer depends on the old
// per-instruction emitter header. This is the single flags plan: the
// ActionLoweringFlags projection reads it, and no second flags dataflow exists.
#pragma once

#include <vector>

#include "age/contracts/types.h"
#include "codegen/cfg.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// Condition flags the shared generator materializes from CFG liveness. The
// P5 generic body table adds SF/OF; the older scopes only read CF/ZF, so their
// liveness plans stay exactly CF/ZF and their generated text is unchanged.
inline constexpr FlagsMask kCfgMaterializableFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

// Backward CF/ZF liveness over a validated CFG. `live_after[i]` is the set
// of CF/ZF bits the successors/next instructions consume before redefining
// (only these bits are materialized at instruction i). `entry_live` is the
// set live at function entry; the caller maps the entry-live diagnostic.
struct CfgFlagsPlan {
    std::vector<FlagsMask> live_after;
    FlagsMask entry_live = 0;
    // Union of all live-after masks (plus entry-live), the flags declared
    // and materialized by the generator.
    FlagsMask materialized = 0;
};

CfgFlagsPlan analyze_cfg_flags(const Cfg& cfg);

}  // namespace age::engine::codegen
