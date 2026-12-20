// Module 03 M3a-2a: neutral D15 fallback/outcome value definitions
// (design-03-m3-coverage §3.5). This is the single definition of the D15
// values: GapFallback/ProductBehavior, GenerationOutcome,
// KnownGapFallbackMarker and the neutral EffectProofKind/EffectProof used by
// KnownGap/DropDecision. It has no action/pass/barrier/out dependency and is
// shared by pass_types.h, barrier_ledger.h and result.h.
//
// M3a-2a only establishes the type/policy/failure contract. The product never
// constructs a KnownGapFallbackMarker or returns
// GenerationOutcome::GeneratedWithKnownGapFallback (that termination path is
// M3a-2b, not implemented). outcome_for_fallback remains the type-level table.
#pragma once

#include <cstddef>
#include <limits>
#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::codegen {

enum class GapFallback : u8 { FailClosed, Abort, Trap, Unsupported };
using ProductBehavior = GapFallback;

enum class GenerationOutcome : u8 {
    Generated,
    GeneratedWithKnownGapFallback,
    Failed,
};

// Neutral proof value shared by KnownGap/DropDecision and the D15 policy
// rules. The proof itself is supplied by its owner/policy (or an existing
// target); P6 does not invent a safety proof.
enum class EffectProofKind : u8 {
    None = 0,
    NoObservableEffect,
    CoveredByOverwrite,
    Unreachable,
    FailClosed,
    SafetyProof,
    UnsupportedProof,
};

struct EffectProof {
    EffectProofKind kind = EffectProofKind::None;
    std::string detail;
    friend bool operator==(const EffectProof&, const EffectProof&) = default;
};

// Canonical marker for an explicit Abort/Trap fallback result. M3a-2a keeps
// the type and pure validation only; the product never sets one. known_gap_ids
// are the canonical text GapIds from the unique gap_id_text encoder (never
// ItemIds/GapReasons or traversal ordinals).
struct KnownGapFallbackMarker {
    GenerationOutcome outcome = GenerationOutcome::GeneratedWithKnownGapFallback;
    std::vector<std::string> known_gap_ids;
    ProductBehavior product_behavior = ProductBehavior::FailClosed;
    GapFallback fallback = GapFallback::FailClosed;  // must equal product_behavior
};

inline GenerationOutcome outcome_for_fallback(GapFallback fallback) {
    switch (fallback) {
        case GapFallback::FailClosed:
        case GapFallback::Unsupported:
            return GenerationOutcome::Failed;
        case GapFallback::Abort:
        case GapFallback::Trap:
            return GenerationOutcome::GeneratedWithKnownGapFallback;
    }
    return GenerationOutcome::Failed;
}

inline bool is_clean_success(GenerationOutcome outcome) {
    return outcome == GenerationOutcome::Generated;
}

// Structural check of the canonical GapId text produced by gap_id_text
// (design §3.5/L-r2-3): fixed field names/order, 16 lowercase hex EAs, no
// leading-zero decimals, and exact UTF-8 byte-length prefixes for path/target.
// Enum membership is guaranteed by the unique encoder in barrier_ledger; the
// 2b one-to-one marker/ledger check is separate and not implemented here.
inline bool is_canonical_gap_id_text(const std::string& text) {
    std::size_t pos = 0;
    const auto expect = [&](const char* literal) {
        const std::size_t length = std::char_traits<char>::length(literal);
        if (text.compare(pos, length, literal) != 0) {
            return false;
        }
        pos += length;
        return true;
    };
    const auto name_char = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_';
    };
    const auto read_name = [&]() {
        const std::size_t begin = pos;
        while (pos < text.size() && text[pos] != ';') {
            if (!name_char(text[pos])) {
                return false;
            }
            ++pos;
        }
        return pos != begin;
    };
    const auto read_hex16 = [&]() {
        if (pos + 16 > text.size()) {
            return false;
        }
        for (std::size_t i = 0; i < 16; ++i) {
            const char c = text[pos + i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                return false;
            }
        }
        pos += 16;
        return true;
    };
    const auto read_decimal = [&](std::size_t* value) {
        if (pos >= text.size() || text[pos] < '0' || text[pos] > '9') {
            return false;
        }
        if (text[pos] == '0' && pos + 1 < text.size() &&
            text[pos + 1] >= '0' && text[pos + 1] <= '9') {
            return false;  // no leading zeros
        }
        std::size_t parsed = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            const std::size_t digit =
                static_cast<std::size_t>(text[pos] - '0');
            if (parsed >
                (std::numeric_limits<std::size_t>::max() - digit) / 10) {
                return false;
            }
            parsed = parsed * 10 + digit;
            ++pos;
        }
        *value = parsed;
        return true;
    };
    if (!expect("gapv1;b=") || !read_name()) {
        return false;
    }
    if (!expect(";ib=") || !read_name()) {
        return false;
    }
    if (!expect(";k=") || !read_name()) {
        return false;
    }
    if (!expect(";fn=") || !read_hex16()) {
        return false;
    }
    if (!expect(";src=") || !read_hex16()) {
        return false;
    }
    std::size_t ordinal = 0;
    if (!expect(";ord=") || !read_decimal(&ordinal)) {
        return false;
    }
    (void)ordinal;
    std::size_t path_length = 0;
    if (!expect(";plen=") || !read_decimal(&path_length)) {
        return false;
    }
    if (pos >= text.size() || text[pos] != ':') {
        return false;
    }
    ++pos;
    if (path_length > text.size() - pos) {
        return false;
    }
    pos += path_length;
    if (!expect(";r=") || !read_name()) {
        return false;
    }
    std::size_t target_length = 0;
    if (!expect(";tlen=") || !read_decimal(&target_length)) {
        return false;
    }
    if (pos >= text.size() || text[pos] != ':') {
        return false;
    }
    ++pos;
    if (target_length > text.size() - pos) {
        return false;
    }
    pos += target_length;
    return pos == text.size();
}

// M3a-2a pure marker validation: type-level contract only (the 2b one-to-one
// correspondence with actual Abort/Trap KnownGaps is checked there). The
// canonical GapId grammar itself is structurally validated here.
inline bool validate_known_gap_fallback_marker(
    const KnownGapFallbackMarker& marker, std::string* reason = nullptr) {
    const auto bad = [&](const char* message) {
        if (reason != nullptr) {
            *reason = message;
        }
        return false;
    };
    if (marker.outcome != GenerationOutcome::GeneratedWithKnownGapFallback) {
        return bad("fallback marker outcome is not GeneratedWithKnownGapFallback");
    }
    if (marker.fallback != marker.product_behavior) {
        return bad("fallback marker fallback differs from product_behavior");
    }
    if (marker.fallback != GapFallback::Abort &&
        marker.fallback != GapFallback::Trap) {
        return bad("fallback marker requires an Abort/Trap fallback");
    }
    if (marker.known_gap_ids.empty()) {
        return bad("fallback marker has no known_gap_ids");
    }
    for (std::size_t i = 0; i < marker.known_gap_ids.size(); ++i) {
        const std::string& id = marker.known_gap_ids[i];
        if (!is_canonical_gap_id_text(id)) {
            return bad("fallback marker known_gap_id is not a canonical GapId");
        }
        if (i != 0 && !(marker.known_gap_ids[i - 1] < id)) {
            return bad("fallback marker known_gap_ids are not strictly sorted");
        }
    }
    return true;
}

}  // namespace age::engine::codegen
