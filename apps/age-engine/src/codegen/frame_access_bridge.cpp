// Module 03 R2 S1a: canonical FrameAccessFact -> 05 FrameAccessFact bridge.
#include "codegen/frame_access_bridge.h"

#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

threads::FrameAccessKind to_threads_kind(FrameAccessKind kind) {
    switch (kind) {
        case FrameAccessKind::Read:
            return threads::FrameAccessKind::Read;
        case FrameAccessKind::Write:
            return threads::FrameAccessKind::Write;
        case FrameAccessKind::ReadModifyWrite:
            return threads::FrameAccessKind::ReadModifyWrite;
        case FrameAccessKind::AddressFormed:
            return threads::FrameAccessKind::AddressFormed;
        case FrameAccessKind::EspCapture:
            return threads::FrameAccessKind::EspCapture;
        case FrameAccessKind::EspRelative:
            return threads::FrameAccessKind::EspRelative;
    }
    return threads::FrameAccessKind::Read;
}

bool convertible(const FrameAccessFact& fact, bool* use_envelope) {
    *use_envelope = false;
    if (fact.fail_closed || fact.dynamic_address ||
        fact.resolution == FrameAccessResolution::DynamicUnresolved ||
        fact.kind == FrameAccessKind::EspRelative) {
        return false;
    }
    if (fact.has_index && fact.resolution != FrameAccessResolution::ProvenEnvelope) {
        // An indexed access without a proven envelope must never be folded
        // into a fixed slot, even if the producer forgot the dynamic flags.
        return false;
    }
    if (fact.resolution == FrameAccessResolution::ProvenEnvelope) {
        if (!fact.has_envelope || fact.envelope_span_bytes == 0) {
            return false;
        }
        *use_envelope = true;
        return true;
    }
    if (fact.resolution != FrameAccessResolution::Fixed) {
        return false;
    }
    return fact.width_bits != 0;
}

}  // namespace

bool frame_plan_accesses_from_facts(
    const FunctionFacts& facts, std::vector<threads::FrameAccessFact>* out,
    std::vector<FrameAccessFact>* unresolved) {
    if (out != nullptr) {
        out->clear();
    }
    if (unresolved != nullptr) {
        unresolved->clear();
    }
    bool all_converted = true;
    for (const FrameAccessFact& fact : facts.frame_accesses) {
        bool use_envelope = false;
        if (!convertible(fact, &use_envelope)) {
            all_converted = false;
            if (unresolved != nullptr) {
                unresolved->push_back(fact);
            }
            continue;
        }
        threads::FrameAccessFact converted;
        converted.site_ea = fact.source_ea;
        converted.low_disp = use_envelope ? fact.envelope_low_disp : fact.disp;
        converted.span_bytes = use_envelope ? fact.envelope_span_bytes
                                            : static_cast<u32>(fact.width_bits / 8);
        converted.kind = to_threads_kind(fact.kind);
        converted.span_is_envelope = use_envelope;
        converted.esp_value_known = fact.esp_value_known;
        converted.esp_value_disp = fact.esp_value_disp;
        if (out != nullptr) {
            out->push_back(converted);
        }
    }
    return all_converted;
}

}  // namespace age::engine::codegen
