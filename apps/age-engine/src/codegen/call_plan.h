// Module 03 R3 S1: neutral call-emission plan data.
//
// CallEmitPlan is the single host-call emission plan type (promoted from the
// former emitter-local plan; no second plan type or compatibility alias
// remains).
// CallArgSource lives next to the plan and the resolver's structured error so
// CfgEmitter and other plan consumers include only this neutral header --
// never the resolver or validator header.
//
// The resolver (codegen/call_plan_resolver.h) is the only component that
// reads FunctionTable / target ABI and fills CallEmitPlan.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// One argument of a direct guest call: the value of one adjacent `push`.
// `args[0]` in CallEmitPlan is the LAST push, i.e. the guest stack slot at
// [esp] on callee entry / the first declared stack parameter.
struct CallArgSource {
    enum class Kind : u8 { Gpr, Imm32 };

    Kind kind = Kind::Gpr;
    // Valid when kind == Gpr. The shared table only produces EAX/ECX/EDX.
    Gpr32 gpr = Gpr32::Eax;
    // Valid when kind == Imm32. Sign-extended normalized 32-bit value.
    u32 imm = 0;
    // EA of the push instruction that supplied this argument.
    guest_ea push_ea = 0;
};

// One typed host call to emit at a CallDirect site. The resolver has already
// resolved the exact target FunctionEntry, validated its per-entry ABI and
// mapped the adjacent push arguments positionally (args[0] = last push =
// target stack_off 0; in-layout hole/surplus slots are filtered out here and
// never reach the host call). `host_symbol` must be fully qualified
// ("age::engine::generated::lift_fn_<module>_<ea8>"); it is emitted verbatim
// as the callee. The guest argument pushes and the immediate `add esp`
// cleanup are metadata only and produce no host code.
struct CallEmitPlan {
    guest_ea call_ea = 0;
    std::string host_symbol;
    std::vector<CallArgSource> args;
};

// Structured failure returned by resolve_call_plans. The fields are data, not
// diagnostic text: the generation driver maps them to the generic gen.*
// vocabulary (NoUsableCallPlan -> gen.call_plan_missing, etc). `reason` is
// diagnostic-only and never a selector.
struct CallResolutionError {
    enum class Kind : u8 {
        None = 0,
        // Exact target lookup / target entry identity errors.
        TargetUnresolved,
        TargetNotCallable,
        TargetNotGuestFunction,
        // Target ABI identity / shape / stack layout / cleanup mismatch.
        TargetAbiMissing,
        // Target GuestAbi.writes is not exactly {EAX} (support contract: the
        // host call models only the U32/EAX return).
        TargetAbiWrites,
        // Target host-signature lowering failed (or not U32/base-first).
        TargetLoweringFailed,
        // Call-site argument count / coverage / GPR / param mapping shape.
        ArgsShape,
        // Call-site cleanup / ret-imm disagreement with the target ABI.
        CleanupMismatch,
        // Indirect/register/memory call site (or otherwise no usable plan).
        NoUsableCallPlan,
        // Null output vector (resolver API misuse).
        InvalidInput,
    };
    Kind kind = Kind::None;
    // EA of the call site in question.
    guest_ea call_ea = 0;
    // Exact target entry EA when the error is about a resolved target.
    guest_ea target_ea = 0;
    // Cleanup instruction EA when has_cleanup is true.
    guest_ea cleanup_ea = 0;
    bool has_cleanup = false;
    // "call" / "add" diagnostic mnemonic.
    std::optional<std::string> mnemonic;
    // Structured details (filled where applicable).
    std::optional<std::size_t> arg_index;
    u32 stack_off = 0;
    u32 write_mask = 0;
    u32 ret_imm_expected = 0;
    u32 ret_imm_actual = 0;
    std::string reason;
};

}  // namespace age::engine::codegen
