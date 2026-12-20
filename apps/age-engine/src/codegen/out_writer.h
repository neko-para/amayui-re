// Module 03: the single writer from the output-side C++ syntax model to the
// LeafCodegenResult text shape.
//
// The writer owns type spelling, literals, precedence/group rendering,
// indentation, comment prefixes, labels/goto/if-goto, and signature/declaration
// rendering. It does not interpret guest semantics, ABI, routes, EH or frames.
//
// Failure semantics: write_function renders into a local result; *out is
// replaced only on success. On failure *out is untouched and, when non-null,
// *error is filled. On success *error is left untouched.
#pragma once

#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "codegen/out_model.h"
#include "codegen/out_trace.h"

namespace age::engine::codegen::out {

enum class WriteErrorKind : u8 {
    None,
    UnsupportedNode,
    UnsupportedType,
    UnsupportedHelper,
    UnsupportedCallee,
    UnsupportedAttrs,
    InvalidVar,
    InvalidLabel,
    InvalidFunction,
    Internal
};

const char* write_error_kind_name(WriteErrorKind kind);

struct WriterError {
    WriteErrorKind kind = WriteErrorKind::None;
    std::string detail;
};

struct RenderedFunction {
    std::string symbol;
    // Signature + ";" rendered from Function.signature.
    std::string declaration;
    // Header comments + signature + " {" + body + "}" (no trailing newline).
    std::string definition;
    // Optional metadata; never enters LeafCodegenResult.
    std::vector<LineMapEntry> line_map;
};

// Renders `fn` using the R1 CfgEmitter format. Returns true and replaces *out
// on success; returns false, fills *error and leaves *out untouched on any
// unsupported node/type/helper/callee/attribute or invalid function shape.
//
// M3a-1 additive optional observer: when `trace` is non-null the unique writer
// also fills the canonical OutNodePath pre-enumeration, the successful
// TextRanges, or (on failure) the failed node path with NO partial TextRange.
// The default (trace == nullptr) keeps output bytes and failure semantics
// exactly unchanged.
bool write_function(const Function& fn, RenderedFunction* out,
                    WriterError* error, WriterTrace* trace = nullptr);

}  // namespace age::engine::codegen::out
