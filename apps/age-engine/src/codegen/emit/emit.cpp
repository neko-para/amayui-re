#include "codegen/emit/emit.h"

#include "codegen/emit/lower.h"

namespace age::engine::codegen::emit {

const char* emit_status_name(EmitStatus status) noexcept {
    switch (status) {
        case EmitStatus::EmittedAuto: return "emitted_auto";
        case EmitStatus::EmittedLocalManual: return "emitted_local_manual";
        case EmitStatus::HostOverride: return "host_override";
        case EmitStatus::ManualFunction: return "manual_function";
        case EmitStatus::NotGenerated: return "not_generated";
    }
    return "manual_function";
}

const char* reason_name(Reason reason) noexcept {
    switch (reason) {
        case Reason::OpUnsupported: return "op_unsupported";
        case Reason::FormUnsupported: return "form_unsupported";
        case Reason::FpOrVector: return "fp_or_vector";
        case Reason::StringOp: return "string_op";
        case Reason::AtomicOp: return "atomic_op";
        case Reason::SegmentOverride: return "segment_override";
        case Reason::FlagPrevNoProduce: return "flag_prev_no_produce";
        case Reason::FlagPrevNotAdjacent: return "flag_prev_not_adjacent";
        case Reason::FlagLabelBetween: return "flag_label_between";
        case Reason::IndirectCall: return "indirect_call";
        case Reason::IndirectJump: return "indirect_jump";
        case Reason::UnknownTarget: return "unknown_target";
        case Reason::CalleeAbiUnsupported: return "callee_abi_unsupported";
        case Reason::CallArgsMismatch: return "call_args_mismatch";
        case Reason::ArgAddressTaken: return "arg_address_taken";
        case Reason::FrameIndexed: return "frame_indexed";
        case Reason::FrameSlotUnknown: return "frame_slot_unknown";
        case Reason::EspRelative: return "esp_relative";
        case Reason::CallArgMissing: return "call_arg_missing";
        case Reason::CallArgsUnconsumed: return "call_args_unconsumed";
        case Reason::PushSurplus: return "push_surplus";
        case Reason::PushCrossBlock: return "push_cross_block";
        case Reason::PopWithoutPush: return "pop_without_push";
        case Reason::ShiftVariable: return "shift_variable";
        case Reason::DecodeFailed: return "decode_failed";
        case Reason::CfgFailed: return "cfg_failed";
        case Reason::UnsupportedControlFlow: return "unsupported_control_flow";
        case Reason::ImportThunkBody: return "import_thunk_body";
        case Reason::AbiUnsupported: return "abi_unsupported";
        case Reason::FrameModified: return "frame_modified";
        case Reason::FrameRegisterRead: return "frame_register_read";
        case Reason::IndirectSignatureAmbiguous:
            return "indirect_signature_ambiguous";
        case Reason::IndirectSignatureUnsupported:
            return "indirect_signature_unsupported";
        case Reason::IndirectTargetAmbiguous:
            return "indirect_target_ambiguous";
        case Reason::IndirectTargetUnsupported:
            return "indirect_target_unsupported";
        case Reason::IndirectTargetAbiUnavailable:
            return "indirect_target_abi_unavailable";
        case Reason::IndirectTargetArgsMismatch:
            return "indirect_target_args_mismatch";
    }
    return "op_unsupported";
}

const char* indirect_status_name(IndirectStatus status) noexcept {
    switch (status) {
        case IndirectStatus::AutoInferred: return "auto_inferred";
        case IndirectStatus::AutoOverride: return "auto_override";
        case IndirectStatus::ManualAmbiguous: return "manual_ambiguous";
        case IndirectStatus::ManualUnsupported: return "manual_unsupported";
    }
    return "manual_unsupported";
}

EmitResult emit_function(const EmitInput& input, const EmitOptions& options) {
    return lower_function(input, options);
}

}  // namespace age::engine::codegen::emit
