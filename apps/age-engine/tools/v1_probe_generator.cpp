// Module 12 V1 probe-only generation pipeline (design 12 §3.1/§3.4.3,
// §5; plan §2.3, §3 B1).
//
// SYNTHETIC probe fixture only: this is a build-time executable, not a general
// generator. It constructs one fixed synthetic PE32 x86 image in memory. It is
// NOT AGE.EXE; it is unrelated to AGE's real 0x401000 (memcpy) function, does
// not read or replace any real AGE bytes, and does no pin or function
// discovery. It never reads game assets.
//
// The synthetic fixture walks the existing V1 slices:
//
//   01 parse_pe_image / collect_pe_roots
//   03 analyze_leaf_facts (V1 AbiFacts from the fixture's .text span)
//   02 infer_leaf_abi_from_facts -> FunctionTable::insert / find_by_ea
//   03 generate_leaf_function
//
// The ABI is inferred by 02 from 03 AbiFacts; this tool constructs no GuestAbi
// fields, keeps no explicit/default ABI path, and never selects an ABI by EA
// or name. It writes the wrapped header/source for the single generated host
// function under the output directory given on the command line. It has no
// function discovery, pin, image mapping, runtime table, or manifest support.
//
// Usage: age_engine_v1_probe_gen <output-dir>
//
// Build-tool exit codes (design 12 §5.3): 0 success; 1 generation/input/
// semantic failure; 2 invocation/configuration/IO failure.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "codegen/abi_facts.h"
#include "codegen/leaf_codegen.h"
#include "loader/module_roots.h"
#include "loader/pe_image.h"

namespace {

namespace fs = std::filesystem;

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;

// ---- synthetic PE32 x86 probe fixture -------------------------------------
//
// SYNTHETIC probe fixture; not AGE.EXE and unrelated to any real AGE function.
// PE32 x86 EXE, ImageBase 0x70000000, entry RVA 0x1000 (EA 0x70001000),
// synthetic module id and root owner 65535, one executable raw-backed .text
// section, no imports/exports/TLS. The code bytes are mov eax,7; add eax,8;
// ret. The image base/module id are chosen to be obviously synthetic and do
// not identify any real AGE module, address, or function.

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;
constexpr u32 kFileSize = 0x600;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextVsize = 0x200;
constexpr u32 kTextRawSize = 0x200;
constexpr u32 kSizeOfImage = 0x2000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kImageBase = 0x70000000;
constexpr u32 kEntryRva = 0x1000;
constexpr guest_ea kEntryEa = kImageBase + kEntryRva;
constexpr u32 kModuleId = 65535;
constexpr u32 kRootOwner = 65535;

constexpr u8 kCodeBytes[] = {
    0xB8, 0x07, 0x00, 0x00, 0x00,  // mov eax, 7
    0x83, 0xC0, 0x08,              // add eax, 8
    0xC3,                          // ret
};
constexpr u32 kCodeSize = static_cast<u32>(sizeof(kCodeBytes));

void put_u16(std::vector<u8>& bytes, std::size_t offset, u16 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
    bytes[offset + 2] = static_cast<u8>((value >> 16) & 0xffu);
    bytes[offset + 3] = static_cast<u8>((value >> 24) & 0xffu);
}

void put_section_header(std::vector<u8>& bytes, const char* name, u32 vsize,
                        u32 va, u32 raw_size, u32 raw_offset,
                        u32 characteristics) {
    const std::size_t offset = kSectionTableOffset;
    std::memcpy(bytes.data() + offset, name,
                std::min<std::size_t>(std::strlen(name), 8));
    put_u32(bytes, offset + 8, vsize);
    put_u32(bytes, offset + 12, va);
    put_u32(bytes, offset + 16, raw_size);
    put_u32(bytes, offset + 20, raw_offset);
    put_u32(bytes, offset + 36, characteristics);
}

std::vector<u8> make_synthetic_pe() {
    std::vector<u8> bytes(kFileSize, 0);

    // DOS header + PE/COFF header.
    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    bytes[kPeOffset + 2] = 0;
    bytes[kPeOffset + 3] = 0;
    put_u16(bytes, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
    put_u16(bytes, kPeOffset + 6, 1);       // NumberOfSections
    put_u32(bytes, kPeOffset + 8, 0);       // TimeDateStamp (fixed)
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x0102);  // EXECUTABLE_IMAGE | 32BIT_MACHINE

    // PE32 optional header. All data directories stay zero: no imports,
    // exports, TLS, relocations, resources, or IAT directory.
    put_u16(bytes, kOptionalOffset + 0, 0x010B);
    put_u32(bytes, kOptionalOffset + 16, kEntryRva);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);  // SectionAlignment
    put_u32(bytes, kOptionalOffset + 36, 0x200);   // FileAlignment
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u16(bytes, kOptionalOffset + 68, 3);  // Subsystem: console
    put_u16(bytes, kOptionalOffset + 70, 0);  // DllCharacteristics
    put_u32(bytes, kOptionalOffset + 72, 0x100000);  // SizeOfStackReserve
    put_u32(bytes, kOptionalOffset + 92, 16);         // NumberOfRvaAndSizes

    put_section_header(bytes, ".text", kTextVsize, kTextRva, kTextRawSize,
                       kTextRawOffset, 0x60000020);

    for (u32 i = 0; i < kCodeSize; ++i) {
        bytes[kTextRawOffset + i] = kCodeBytes[i];
    }
    return bytes;
}

// ---- diagnostics ----------------------------------------------------------

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string reason,
                           std::optional<guest_ea> fn_ea = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
    diagnostic.code = std::move(code);
    diagnostic.severity = "error";
    diagnostic.module = "v1_probe";
    diagnostic.fn_ea = fn_ea;
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

void print_diagnostic(const Diagnostic& diagnostic) {
    std::fprintf(stderr, "Diagnostic phase=%s code=%s severity=%s module=%s",
                 diagnostic.phase.c_str(), diagnostic.code.c_str(),
                 diagnostic.severity.c_str(), diagnostic.module.c_str());
    if (diagnostic.fn_ea.has_value()) {
        std::fprintf(stderr, " fn_ea=0x%08x",
                     static_cast<unsigned>(diagnostic.fn_ea.value()));
    }
    if (diagnostic.insn_ea.has_value()) {
        std::fprintf(stderr, " insn_ea=0x%08x",
                     static_cast<unsigned>(diagnostic.insn_ea.value()));
    }
    if (diagnostic.mnemonic.has_value()) {
        std::fprintf(stderr, " mnemonic=%s", diagnostic.mnemonic->c_str());
    }
    if (diagnostic.form.has_value()) {
        std::fprintf(stderr, " form=%s", diagnostic.form->c_str());
    }
    std::fprintf(stderr, "\n  reason: %s\n", diagnostic.reason.c_str());
}

int report_failure(const Diagnostic& diagnostic) {
    print_diagnostic(diagnostic);
    return 1;
}

int report_io_failure(const std::string& reason) {
    std::fprintf(stderr, "v1 probe generator: %s\n", reason.c_str());
    return 2;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(value));
    return buffer;
}

std::string unqualified_symbol(const std::string& symbol) {
    const std::size_t pos = symbol.rfind("::");
    return pos == std::string::npos ? symbol : symbol.substr(pos + 2);
}

// ---- deterministic file output -------------------------------------------

// Binary write with fixed LF newlines. The caller constructs the bytes; the
// generator never adds timestamps, host paths, or random data. Writing only
// when the content changes keeps an unchanged generation from touching mtime.
bool write_if_changed(const fs::path& path, const std::string& content,
                      std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (in) {
        const std::string existing(
            (std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
        if (existing == content) {
            return true;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        *error = "cannot open output file for writing: " + path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) {
        *error = "failed writing output file: " + path.string();
        return false;
    }
    return true;
}

std::string input_comment(const age::engine::abi::FunctionEntry& entry,
                          const age::engine::abi::CodeRange& range) {
    // The generated file deliberately carries no real AGE address (see the
    // README/report for the full "not AGE.EXE; unrelated to AGE 0x401000
    // (memcpy)" statement). It states the synthetic-fixture provenance and the
    // ABI provenance instead.
    return "// SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE\n"
           "// function (including the real AGE memcpy); no real AGE "
           "bytes/pin/function discovery.\n"
           "// V1 single-leaf pipeline probe: synthetic PE32 x86, module " +
           std::to_string(entry.module) + ", PE entry " + hex32(entry.ea) +
           ",\n// ABI inferred by 02 from 03 AbiFacts (AbiId " +
           std::to_string(entry.abi_id) + " from FunctionTable), code range [" +
           hex32(range.begin) + ", " + hex32(range.end) + ").\n";
}

std::string make_header(const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string header;
    header += "// Generated by age_engine_v1_probe_gen; do not edit.\n";
    header += input_comment(entry, range);
    header += "\n";
    header += "#pragma once\n";
    header += "\n";
    header += "#include \"age/contracts/types.h\"\n";
    header += "\n";
    header += "namespace age::engine::generated {\n";
    header += "\n";
    header += result.declaration;
    header += "\n";
    header += "\n";
    header += "}  // namespace age::engine::generated\n";
    return header;
}

std::string make_source(const age::engine::abi::FunctionEntry& entry,
                        const age::engine::abi::CodeRange& range,
                        const age::engine::codegen::LeafCodegenResult& result) {
    std::string source;
    source += "// Generated by age_engine_v1_probe_gen; do not edit.\n";
    source += input_comment(entry, range);
    source += "\n";
    source += "#include \"v1_leaf.h\"\n";
    source += "\n";
    source += "namespace age::engine::generated {\n";
    source += "\n";
    source += result.definition;
    source += "\n";
    source += "\n";
    source += "}  // namespace age::engine::generated\n";
    return source;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr,
                     "usage: age_engine_v1_probe_gen <output-dir>\n");
        return 2;
    }
    const fs::path output_dir(argv[1]);

    // 01: parse the synthetic PE and collect its roots.
    const std::vector<u8> pe_bytes = make_synthetic_pe();
    age::engine::loader::PeImage image;
    std::string error;
    if (!age::engine::loader::parse_pe_image(pe_bytes, image, &error)) {
        return report_failure(make_diagnostic(
            "input", "v1_probe.parse_pe", "synthetic PE rejected: " + error,
            kEntryEa));
    }

    std::vector<age::engine::ModuleFnDesc> roots;
    if (!age::engine::loader::collect_pe_roots(image, kModuleId, kRootOwner,
                                               &roots, &error)) {
        return report_failure(make_diagnostic(
            "analyze", "v1_probe.roots",
            "synthetic PE root collection failed: " + error, kEntryEa));
    }
    if (roots.size() != 1) {
        return report_failure(make_diagnostic(
            "analyze", "v1_probe.roots",
            "expected exactly 1 root (Entry), got " +
                std::to_string(roots.size()),
            kEntryEa));
    }
    if (roots[0].root_kind != age::engine::RootKind::Entry) {
        return report_failure(make_diagnostic(
            "analyze", "v1_probe.roots",
            "expected the single root to be RootKind::Entry", kEntryEa));
    }
    if (roots[0].ea != kEntryEa || roots[0].module_id != kModuleId ||
        roots[0].owner != kRootOwner) {
        return report_failure(make_diagnostic(
            "analyze", "v1_probe.roots",
            "root identity mismatch: ea=" + hex32(roots[0].ea) +
                " module_id=" + std::to_string(roots[0].module_id) +
                " owner=" + std::to_string(roots[0].owner),
            kEntryEa));
    }

    // The code slice is read from the parsed PE's .text bytes, not from a
    // separate table in this tool.
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(kEntryRva, &file_offset) ||
        static_cast<std::size_t>(file_offset) + kCodeSize >
            image.bytes.size()) {
        return report_failure(make_diagnostic(
            "input", "v1_probe.code_bytes",
            "entry RVA " + hex32(kEntryRva) +
                " is not backed by mapped raw bytes",
            kEntryEa));
    }
    if (std::memcmp(image.bytes.data() + file_offset, kCodeBytes, kCodeSize) !=
        0) {
        return report_failure(make_diagnostic(
            "input", "v1_probe.code_bytes",
            "PE .text bytes at " + hex32(kEntryEa) +
                " do not match the synthetic fixture",
            kEntryEa));
    }
    const std::span<const u8> code(image.bytes.data() + file_offset,
                                   kCodeSize);
    const guest_ea code_base = image.image_base + image.entry_rva;

    Diagnostic diagnostic;

    // 03: analyze the fixture's .text span into V1 AbiFacts (machine facts).
    age::engine::codegen::AbiFacts facts;
    if (!age::engine::codegen::analyze_leaf_facts(code, code_base, kEntryEa,
                                                  &facts, &diagnostic)) {
        return report_failure(diagnostic);
    }

    // 02: infer the leaf ABI from the 03 AbiFacts. Nothing here constructs a
    // GuestAbi by hand, and there is no explicit/default ABI bypass.
    age::engine::abi::GuestAbi inferred_abi;
    if (!age::engine::abi::infer_leaf_abi_from_facts(facts, kEntryEa,
                                                     &inferred_abi, &diagnostic)) {
        return report_failure(diagnostic);
    }

    // The fixture supplies the code range explicitly; function discovery is
    // still out of scope. The table owns FnId/AbiId/identity.
    age::engine::abi::CodeRange range;
    range.begin = kEntryEa;
    range.end = kEntryEa + kCodeSize;
    range.module = kModuleId;
    range.role = age::engine::abi::RangeRole::NormalBody;

    age::engine::abi::FunctionTable table;
    if (!table.insert(roots[0], inferred_abi, range, &error)) {
        return report_failure(make_diagnostic(
            "plan", "v1_probe.abi_insert",
            "FunctionTable::insert rejected the inferred ABI/range: " + error,
            kEntryEa));
    }
    const age::engine::abi::FunctionEntry* entry =
        table.find_by_ea(kEntryEa);
    if (entry == nullptr) {
        return report_failure(make_diagnostic(
            "plan", "v1_probe.find_entry",
            "FunctionTable::find_by_ea missed the inserted entry", kEntryEa));
    }

    // 03: generate the symbol/declaration/definition snippets from the table
    // entry produced above.
    age::engine::codegen::LeafCodegenResult result;
    if (!age::engine::codegen::generate_leaf_function(*entry, code, code_base,
                                                      &result, &diagnostic)) {
        return report_failure(diagnostic);
    }
    if (result.symbol.empty() || result.declaration.empty() ||
        result.definition.empty()) {
        return report_failure(make_diagnostic(
            "emit", "v1_probe.emit_empty",
            "generate_leaf_function returned an empty snippet", kEntryEa));
    }

    // Wrap the 03 snippets. The generated function keeps external linkage and
    // carries no static/noexcept attribute in this probe slice.
    const std::string header = make_header(*entry, range, result);
    const std::string source = make_source(*entry, range, result);

    std::error_code ec;
    fs::create_directories(output_dir, ec);
    if (ec) {
        return report_io_failure("cannot create output directory '" +
                                 output_dir.string() + "': " + ec.message());
    }
    if (!write_if_changed(output_dir / "v1_leaf.h", header, &error)) {
        return report_io_failure(error);
    }
    if (!write_if_changed(output_dir / "v1_leaf.cpp", source, &error)) {
        return report_io_failure(error);
    }

    const std::string symbol_short = unqualified_symbol(result.symbol);
    std::printf(
        "v1 probe generator: generated v1_leaf.h/v1_leaf.cpp "
        "(SYNTHETIC probe fixture; not AGE.EXE; unrelated to AGE 0x401000 "
        "(memcpy); no real AGE bytes/pin/function discovery; "
        "FnId=%u AbiId=%u root_ea=%s symbol=%s qualified_symbol=%s)\n",
        static_cast<unsigned>(entry->id), static_cast<unsigned>(entry->abi_id),
        hex32(entry->ea).c_str(), symbol_short.c_str(),
        result.symbol.c_str());
    return 0;
}
