// Module 03 M1b-2: neutral CFG flags-liveness plan (moved verbatim from the
// retired CfgEmitter source). No emitter/out/ABI dependency.
#include "codegen/flags_plan.h"

#include <cstddef>
#include <vector>

namespace age::engine::codegen {
namespace {

constexpr FlagsMask kMaterializableFlags = kCfgMaterializableFlags;

}  // namespace

CfgFlagsPlan analyze_cfg_flags(const Cfg& cfg) {
    CfgFlagsPlan plan;
    plan.live_after.assign(cfg.insns.size(), 0);
    std::vector<FlagsMask> block_live_in(cfg.blocks.size(), 0);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
            FlagsMask live_out = 0;
            for (std::size_t successor : cfg.blocks[bi].successors) {
                live_out |= block_live_in[successor];
            }
            FlagsMask live = live_out & kMaterializableFlags;
            for (auto it = cfg.blocks[bi].insn_indices.rbegin();
                 it != cfg.blocks[bi].insn_indices.rend(); ++it) {
                const std::size_t index = *it;
                plan.live_after[index] = live;
                const FlagsFacts& flags = cfg.insns[index].facts.flags;
                const FlagsMask written = flags.written & kMaterializableFlags;
                const FlagsMask undefined = flags.undefined & kMaterializableFlags;
                const FlagsMask read = flags.read & kMaterializableFlags;
                live = (read | (live & ~(written | undefined))) &
                       kMaterializableFlags;
            }
            if (live != block_live_in[bi]) {
                block_live_in[bi] = live;
                changed = true;
            }
        }
    }
    if (cfg.entry_block < block_live_in.size()) {
        plan.entry_live = block_live_in[cfg.entry_block] & kMaterializableFlags;
    }
    for (FlagsMask live : plan.live_after) {
        plan.materialized |= live;
    }
    plan.materialized |= plan.entry_live;
    plan.materialized &= kMaterializableFlags;
    return plan;
}

}  // namespace age::engine::codegen
