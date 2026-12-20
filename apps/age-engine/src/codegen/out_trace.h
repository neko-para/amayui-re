// Module 03 M3a-1 B6 neutral output-node trace values (design-03-m3-coverage
// §3.1/§4.6, H4/L-r2-2/L-r2-4).
//
// These values are the single neutral vocabulary shared by the unique
// out_writer (canonical OutNodePath + OutputTextRange -> WriterTrace) and the
// B6 observation/ledger side. This header depends only on the standard library
// and the fixed-width contracts; it never includes action/pass/ledger or the
// out syntax model.
//
// OutNodePath is a *structural* path over the output syntax model, never a
// pre-order ordinal or a pointer. Current fixed grammar (all segments are
// fixed lowercase field names plus decimal indices, so no escaping is needed):
//   fn
//   fn.signature, fn.signature.ret, fn.signature.name,
//   fn.signature.params[i]
//   fn.header_comment[i]
//   fn.body[i]
//   supported stmt children: .init / .rhs / .value / .cond / .body[i] / .args[i]
//   supported expr children: .inner / .value / .lhs / .rhs /
//                            .cond / .then_value / .else_value / .args[i]
// Scalar fields belong to their parent node and are not separate B6 nodes;
// reserved/unsupported nodes (HostCall/Switch/TryCatch/Guard/Throw) are not
// B6 nodes and the writer fails closed on them. If dynamic segments are ever
// added they must be %XX-encoded and the sidecar schema bumped.
//
// OutputTextRange is a UTF-8 byte range [byte_begin, byte_end) relative to the
// start of one writer document ("declaration" or "definition"). Ranges are
// sorted declaration first, then by byte_begin, byte_end, path; duplicate
// ranges are merged. A failed write produces no TextRange at all.
#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::codegen {

using OutNodePath = std::string;
using OutputDocument = age::engine::u8;

inline constexpr OutputDocument kOutputDocumentDeclaration = 0;
inline constexpr OutputDocument kOutputDocumentDefinition = 1;

inline const char* output_document_name(OutputDocument document) {
    return document == kOutputDocumentDeclaration ? "declaration"
                                                  : "definition";
}

struct OutputTextRange {
    OutNodePath path;
    OutputDocument document = kOutputDocumentDefinition;
    u64 byte_begin = 0;
    u64 byte_end = 0;
    friend bool operator==(const OutputTextRange&,
                           const OutputTextRange&) = default;
};

inline bool output_text_range_less(const OutputTextRange& a,
                                   const OutputTextRange& b) {
    if (a.document != b.document) {
        return a.document < b.document;
    }
    if (a.byte_begin != b.byte_begin) {
        return a.byte_begin < b.byte_begin;
    }
    if (a.byte_end != b.byte_end) {
        return a.byte_end < b.byte_end;
    }
    return a.path < b.path;
}

// Canonical range order; exact duplicate ranges are merged.
inline void canonicalize_output_text_ranges(
    std::vector<OutputTextRange>* ranges) {
    if (ranges == nullptr) {
        return;
    }
    std::sort(ranges->begin(), ranges->end(), output_text_range_less);
    ranges->erase(std::unique(ranges->begin(), ranges->end()), ranges->end());
}

// Optional additive observer trace for the unique out::write_function. The
// default (no trace) path keeps output bytes and failure semantics unchanged.
// On success ranges are canonicalized and non-empty; on failure ranges stay
// empty, declared_paths still lists the pre-enumerated supported node paths,
// and failed_node_path names the node where rendering failed when known.
struct WriterTrace {
    bool success = false;
    std::vector<OutNodePath> declared_paths;
    std::vector<OutputTextRange> ranges;
    std::optional<OutNodePath> failed_node_path;
};

}  // namespace age::engine::codegen
