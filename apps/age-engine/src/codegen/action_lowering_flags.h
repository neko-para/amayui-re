// Module 03 M1a corrective slice: explicit F1 flags-lowering view.
//
// ActionLoweringFlags is the P7 legacy flags-materialization view produced by
// A1. It is a verbatim projection of the single existing
// analyze_cfg_flags(machine.cfg) plan (cfg_emitter.h), indexed by F1 source EA
// so nodes deleted by P3/P4/P6 do not change the surviving values. It is NOT a
// second dataflow and never recomputes flags over an ActionProgram.
//
// Neutral header: no validator.h / cfg.h / cfg_emitter.h / out_* include and no
// CfgEmitter/P7 dependency. The only test-only bridge TU allowed to include
// cfg_emitter.h is action_lowering_flags.cpp (age_engine_pass only).
//
// M1b P7 consumption contract (documented here; P7 is not implemented in this
// slice): P7 reads the published analysis (never runs A1/recomputes/reads
// Machine content), constructs its expected {Machine,Policy} stamp via
// make_cache_stamp(view.versions(), ...) (versions() is an allowed metadata
// accessor), checks view != nullptr, view->function_ea == action->function_ea,
// view->compatible_with(*policy), and calls the global source-EA uniqueness
// helper before looking up live_after(node.sources.front().ea). Missing/multi
// source or missing EA fails closed (no 0 fallback, no conservative fallback).
// Any failure must happen before emitting out:: statements. This view only
// proves equivalence to the old analyze_cfg_flags plan; P7 output zero-diff is
// M1b-1's separate hard gate, and P3/P4/P6 may only delete/skip old-emitter
// no-op nodes (M-2).
#pragma once

#include <map>
#include <optional>
#include <string>

#include "age/contracts/types.h"
#include "codegen/ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

struct FunctionAnalysis;  // defined in validator.h

// The legacy materializable flag mask (CF/ZF/SF/OF). The bridge pins this to
// cfg_emitter.h's kCfgMaterializableFlags at compile time.
inline constexpr FlagsMask kLegacyFlagsLoweringMask =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

struct ActionLoweringFlags {
    guest_ea function_ea = 0;
    FlagsMask tracked = kLegacyFlagsLoweringMask;  // fixed legacy four flags
    FlagsMask entry_live = 0;                      // = CfgFlagsPlan.entry_live
    FlagsMask materialized = 0;                    // = CfgFlagsPlan.materialized
    // live_after by F1 instruction EA; includes EAs that P3/P4/P6 may delete.
    std::map<guest_ea, FlagsMask> live_after_by_ea;

    // Missing EA returns nullopt; never fabricates 0.
    std::optional<FlagsMask> live_after(guest_ea ea) const;
    // P7 gate: non-None policy, policy.tracked_flags == tracked, and tracked is
    // the fixed legacy four-flag mask.
    bool compatible_with(const PolicySnapshot& policy) const;
};

// A1 bridge entry point (implemented by the single test-only bridge TU
// action_lowering_flags.cpp). Fails closed on inconsistent/malformed Machine
// input without producing a partial view.
bool build_action_lowering_flags(const FunctionAnalysis& machine,
                                 ActionLoweringFlags* out, std::string* error);

}  // namespace age::engine::codegen
