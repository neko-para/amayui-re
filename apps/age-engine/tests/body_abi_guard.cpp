// Synthetic body-ABI guard (no corpus asset).
//
// Case-specific assertions for the simplified body ABI extraction:
//   - unknown data instructions do not block stack/register extraction;
//   - ECX/EDX read-before-write and CALL clobber / zeroing idioms;
//   - `push ecx` stack-allocation dummy vs real argument;
//   - unused ECX/EDX completed by a direct caller write (same block + simple
//     linear upstream), conflict and no-caller behavior;
//   - stack offsets/holes, LEA address-taking, widths;
//   - ret / ret imm cleanup and conflicts;
//   - manual group override precedence and parsing;
//   - skeleton parameter naming has no `this` label.

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "codegen/function_extent.h"
#include "codegen/switch_facts.h"
#include "loader/pe_image.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::codegen;

constexpr guest_ea kFunctionEa = 0x00401000u;

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& label, const char* detail = "") {
    ++g_checks;
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s%s%s\n", label.c_str(), detail[0] ? ": " : "", detail);
}

std::vector<u8> bytes_of(std::initializer_list<unsigned> values) {
    std::vector<u8> out;
    for (const unsigned value : values) {
        out.push_back(static_cast<u8>(value));
    }
    return out;
}

BodyFunctionScan scan_bytes(const std::vector<u8>& bytes, guest_ea ea = kFunctionEa) {
    BodyFunctionScan scan;
    CodeRange range;
    range.begin = ea;
    range.end = ea + static_cast<guest_ea>(bytes.size());
    range.module = 1;
    BodyInput input;
    input.entry_ea = ea;
    input.hull = std::span<const u8>(bytes.data(), bytes.size());
    input.ranges = std::span<const CodeRange>(&range, 1);
    std::string error;
    const bool ok = scan_body_function(input, &scan, &error);
    check(ok, "scan_body_function succeeds", error.c_str());
    return scan;
}

BodyFunctionScan scan_custom(guest_ea entry, guest_ea hull_base,
                             const std::vector<u8>& bytes,
                             const std::vector<CodeRange>& ranges) {
    BodyFunctionScan scan;
    BodyInput input;
    input.entry_ea = entry;
    input.hull_base_ea = hull_base;
    input.hull = std::span<const u8>(bytes.data(), bytes.size());
    input.ranges = std::span<const CodeRange>(ranges.data(), ranges.size());
    std::string error;
    const bool ok = scan_body_function(input, &scan, &error);
    check(ok, "scan_body_function multi-range succeeds", error.c_str());
    return scan;
}

BodyAbiResolution resolve_auto(const BodyAbiFacts& body) {
    BodyRegCompletion completion;
    return resolve_body_abi(body, completion, nullptr, true, true);
}

struct SyntheticSwitchImage {
    loader::PeImage image;
};

SyntheticSwitchImage make_switch_image() {
    SyntheticSwitchImage fixture;
    loader::PeImage& image = fixture.image;
    image.image_base = 0x00400000u;
    image.bytes.assign(0x4000, 0u);
    loader::PeSection text;
    text.name = ".text";
    text.va = 0x1000;
    text.vsize = 0x2000;
    text.raw_offset = 0x200;
    text.raw_size = 0x2000;
    text.characteristics = 0xE0000060u;  // RWE executable (dumped AGE PE)
    image.sections.push_back(text);
    loader::PeSection data;
    data.name = ".data";
    data.va = 0x3000;
    data.vsize = 0x1000;
    data.raw_offset = 0x2200;
    data.raw_size = 0x1000;
    data.characteristics = 0xC0000040u;  // RW non-executable
    image.sections.push_back(data);
    return fixture;
}

void write_image_bytes(loader::PeImage& image, guest_ea ea,
                       const std::vector<u8>& bytes) {
    const u32 rva = static_cast<u32>(ea - image.image_base);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) return;
    const std::size_t offset =
        static_cast<std::size_t>(section->raw_offset) + (rva - section->va);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        image.bytes[offset + i] = bytes[i];
    }
}

void write_image_u32(loader::PeImage& image, guest_ea ea, u32 value) {
    write_image_bytes(image, ea,
                      {static_cast<u8>(value & 0xFF),
                       static_cast<u8>((value >> 8) & 0xFF),
                       static_cast<u8>((value >> 16) & 0xFF),
                       static_cast<u8>((value >> 24) & 0xFF)});
}

FunctionExtent recover_switch_extent(const loader::PeImage& image,
                                     guest_ea entry) {
    std::vector<guest_ea> no_others;
    FunctionExtentInputs inputs;
    inputs.other_function_entries =
        std::span<const guest_ea>(no_others.data(), no_others.size());
    FunctionExtent extent;
    std::string error;
    const bool ok = recover_function_extent(image, 1, entry, inputs, &extent,
                                            &error);
    check(ok, "switch extent: recovery succeeds", error.c_str());
    return extent;
}

bool has_extent_gap(const FunctionExtent& extent, guest_ea site) {
    for (const FunctionExtentGap& gap : extent.gaps) {
        if (gap.site_ea == site &&
            gap.kind == FunctionExtentGapKind::IndirectJmp) {
            return true;
        }
    }
    return false;
}

// 1) Unknown data instructions (MOVZX / IMUL / FLD) still contribute stack /
// register facts. FLD/FP is flagged instead of being guessed as an integer
// parameter; 8/16-bit accesses wholly inside a 4-byte stack slot confirm the
// slot instead of marking the whole function width_unconfirmed.
void guard_unknown_data_instructions() {
    const BodyFunctionScan stack_scan = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x0F, 0xB6, 0x45, 0x08, 0x0F, 0xAF, 0x45, 0x0C,
         0x5D, 0xC3}));
    check(stack_scan.abi.stack_args.size() == 2,
          "unknown-data: two stack args from movzx+imul");
    if (stack_scan.abi.stack_args.size() == 2) {
        check(stack_scan.abi.stack_args[0].stack_off == 0 &&
                  stack_scan.abi.stack_args[0].width_bits == 8 &&
                  stack_scan.abi.stack_args[0].read,
              "unknown-data: [ebp+8] slot 0 width 8 read");
        check(stack_scan.abi.stack_args[1].stack_off == 4 &&
                  stack_scan.abi.stack_args[1].width_bits == 32 &&
                  stack_scan.abi.stack_args[1].read,
              "unknown-data: [ebp+0Ch] slot 4 width 32 read");
    }
    check(!stack_scan.abi.width_unconfirmed &&
              !stack_scan.abi.stack_args[0].width_unconfirmed,
          "unknown-data: in-slot 8-bit access confirms the 32-bit slot");
    check(stack_scan.abi.fp_stack_arg == false,
          "unknown-data: movzx/imul are not FP");
    {
        const BodyAbiResolution resolution = resolve_auto(stack_scan.abi);
        check(resolution.generated && !resolution.width_unconfirmed,
              "unknown-data: in-slot 8-bit access still generates (confirmed)");
    }

    const BodyFunctionScan reg_scan = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x0F, 0xB7, 0xC1, 0x0F, 0xAF, 0xC2, 0x5D, 0xC3}));
    check(reg_scan.abi.ecx_param && reg_scan.abi.edx_param,
          "unknown-data: movzx cx / imul edx set ECX+EDX params");

    const BodyFunctionScan fld_scan = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x08, 0x5D, 0xC3}));
    check(fld_scan.abi.stack_args.size() == 1 &&
              fld_scan.abi.stack_args[0].stack_off == 0,
          "unknown-data: fld [ebp+8] still yields stack arg 0");
    check(fld_scan.abi.fp_stack_arg &&
              !fld_scan.abi.fp_stack_arg_unconfirmed,
          "unknown-data: fld is flagged FP as a confirmed single-slot dword");
    {
        const BodyAbiResolution fp_res = resolve_auto(fld_scan.abi);
        check(fp_res.generated && !fp_res.type_unconfirmed &&
                  !fp_res.width_unconfirmed,
              "unknown-data: FP dword stack arg resolves with a confirmed type");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", fp_res, fld_scan.abi);
        check(skeleton.find("std::uint32_t arg0") != std::string::npos &&
                  skeleton.find("type_unconfirmed=false") != std::string::npos,
              "unknown-data: FP dword placeholder stays 4-byte uint32");
    }

    const BodyFunctionScan fld64_scan = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x5D, 0xC3}));
    check(fld64_scan.abi.stack_args.size() == 1 &&
              fld64_scan.abi.stack_args[0].width_bits == 64,
          "unknown-data: fld qword yields a 64-bit stack arg");
    {
        const BodyAbiResolution wide_res = resolve_auto(fld64_scan.abi);
        check(wide_res.generated && !wide_res.type_unconfirmed &&
                  !wide_res.width_unconfirmed &&
                  wide_res.stack_params.size() == 1 &&
                  wide_res.stack_params[0].width_bits == 64,
              "unknown-data: aligned 8-byte FP arg generates confirmed");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", wide_res, fld64_scan.abi);
        check(skeleton.find("std::uint64_t arg0") != std::string::npos &&
                  skeleton.find("type_unconfirmed=false") != std::string::npos,
              "unknown-data: 8-byte stack placeholder is confirmed uint64_t");
    }
}

// 1c) A 32-bit FP/MMX stack argument occupies one standard 4-byte slot and is
// passed as its raw uint32 bit pattern. Only a confirmed aligned single-slot
// dword FP/vector access may drop type_unconfirmed; wider, unknown-width,
// unaligned, and slot-crossing FP/vector accesses keep failing closed.
void guard_fp_stack_arg_type_confirmation() {
    // Positive: fld dword ptr [ebp+8] (D9 45 08).
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x08, 0x5D, 0xC3}));
        check(scan.abi.fp_stack_arg &&
                  !scan.abi.fp_stack_arg_unconfirmed &&
                  !scan.abi.wide_stack_arg && !scan.abi.width_unconfirmed,
              "fp type: fld dword [ebp+8] is a confirmed single-slot FP arg");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 32 &&
                  !r.stack_params[0].width_unconfirmed,
              "fp type: fld dword [ebp+8] resolves without type_unconfirmed");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", r, scan.abi);
        check(skeleton.find("std::uint32_t arg0") != std::string::npos &&
                  skeleton.find("type_unconfirmed=false") != std::string::npos,
              "fp type: fld dword slot stays a uint32 placeholder");
    }

    // Positive: movd mm0, dword ptr [ebp+8] (0F 6E 45 08).
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0x6E, 0x45, 0x08, 0x5D, 0xC3}));
        check(scan.abi.fp_stack_arg &&
                  !scan.abi.fp_stack_arg_unconfirmed &&
                  !scan.abi.wide_stack_arg && !scan.abi.width_unconfirmed,
              "fp type: movd mm0,dword [ebp+8] is a confirmed single-slot "
              "MMX arg");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 32,
              "fp type: movd mm0,dword [ebp+8] resolves without "
              "type_unconfirmed");
    }

    // Positive: fstp dword ptr [ebp+8] and fadd dword ptr [ebp+0xc].
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x08, 0xD8, 0x45, 0x0C, 0xD9, 0x5D,
             0x08, 0x5D, 0xC3}));
        check(scan.abi.stack_args.size() == 2 &&
                  scan.abi.stack_args[0].read && scan.abi.stack_args[0].write &&
                  scan.abi.stack_args[1].read &&
                  scan.abi.fp_stack_arg &&
                  !scan.abi.fp_stack_arg_unconfirmed &&
                  !scan.abi.width_unconfirmed,
              "fp type: dword fadd/fstp slots are confirmed single-slot args");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.type_unconfirmed &&
                  r.stack_params.size() == 2 &&
                  r.stack_params[0].width_bits == 32 &&
                  r.stack_params[1].width_bits == 32,
              "fp type: dword fadd/fstp resolve without type_unconfirmed");
    }

    // Positive: fld qword ptr [ebp+8] (DD 45 08), a 64-bit double stack arg
    // occupying two complete aligned dword slots.
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x5D, 0xC3}));
        check(scan.abi.fp_stack_arg && !scan.abi.fp_stack_arg_unconfirmed &&
                  scan.abi.wide_stack_arg && !scan.abi.width_unconfirmed &&
                  scan.abi.stack_args.size() == 1 &&
                  scan.abi.stack_args[0].width_bits == 64,
              "fp type: aligned fld qword [ebp+8] is a confirmed 64-bit arg");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 64 &&
                  !r.stack_params[0].width_unconfirmed,
              "fp type: aligned fld qword [ebp+8] resolves confirmed");
    }

    // Negative: unaligned / slot-crossing dword FP access (fld [ebp+9]).
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x09, 0x5D, 0xC3}));
        check(scan.abi.fp_stack_arg && scan.abi.fp_stack_arg_unconfirmed &&
                  scan.abi.width_unconfirmed,
              "fp type: unaligned fld dword [ebp+9] stays FP-unconfirmed");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && r.type_unconfirmed && r.width_unconfirmed,
              "fp type: unaligned fld dword keeps type_unconfirmed");
    }

    // Positive: an aligned 64-bit MMX access spans two complete dword slots.
    {
        const BodyFunctionScan mmx64 = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0x6F, 0x45, 0x08, 0x5D, 0xC3}));
        check(mmx64.abi.fp_stack_arg && !mmx64.abi.fp_stack_arg_unconfirmed &&
                  mmx64.abi.wide_stack_arg && !mmx64.abi.width_unconfirmed,
              "fp type: aligned movq mm0,qword [ebp+8] is a confirmed 64-bit arg");
        const BodyAbiResolution r = resolve_auto(mmx64.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 64,
              "fp type: aligned movq mm0,qword [ebp+8] resolves confirmed");
    }
    // Negative: wider XMM / x87 accesses stay unconfirmed.
    {
        const BodyFunctionScan xmm128 = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0x10, 0x45, 0x08, 0x5D, 0xC3}));
        check(xmm128.abi.fp_stack_arg && xmm128.abi.fp_stack_arg_unconfirmed &&
                  xmm128.abi.wide_stack_arg && xmm128.abi.width_unconfirmed,
              "fp type: movups xmm0,xmmword [ebp+8] stays unconfirmed");
        const BodyAbiResolution r = resolve_auto(xmm128.abi);
        check(r.generated && r.type_unconfirmed && r.width_unconfirmed,
              "fp type: 128-bit XMM stack arg keeps type_unconfirmed");
    }
    {
        const BodyFunctionScan tbyte80 = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDB, 0x6D, 0x08, 0x5D, 0xC3}));
        check(tbyte80.abi.fp_stack_arg && tbyte80.abi.fp_stack_arg_unconfirmed &&
                  tbyte80.abi.wide_stack_arg && tbyte80.abi.width_unconfirmed,
              "fp type: fld tbyte [ebp+8] stays wide/unconfirmed");
        const BodyAbiResolution r = resolve_auto(tbyte80.abi);
        check(r.generated && r.type_unconfirmed && r.width_unconfirmed,
              "fp type: 80-bit x87 stack arg keeps type_unconfirmed");
    }

    // Positive: fldcw word ptr [ebp+0Ah] / fnstcw word ptr [ebp+0Ah] access
    // the upper 16 bits of stack slot 0. That is an in-slot FP access and
    // must not force type_unconfirmed.
    {
        const BodyFunctionScan fldcw = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x6D, 0x0A, 0x5D, 0xC3}));
        check(fldcw.abi.fp_stack_arg && !fldcw.abi.fp_stack_arg_unconfirmed &&
                  !fldcw.abi.width_unconfirmed &&
                  fldcw.abi.stack_args.size() == 1 &&
                  fldcw.abi.stack_args[0].stack_off == 0 &&
                  fldcw.abi.stack_args[0].width_bits == 16 &&
                  fldcw.abi.stack_args[0].read,
              "fp type: fldcw word [ebp+0Ah] is an in-slot 16-bit FP read");
        const BodyAbiResolution r = resolve_auto(fldcw.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 16 &&
                  !r.stack_params[0].width_unconfirmed,
              "fp type: in-slot 16-bit FLDCW confirms the dword slot");

        const BodyFunctionScan fnstcw = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x7D, 0x0A, 0x5D, 0xC3}));
        check(fnstcw.abi.fp_stack_arg && !fnstcw.abi.fp_stack_arg_unconfirmed &&
                  fnstcw.abi.stack_args.size() == 1 &&
                  fnstcw.abi.stack_args[0].stack_off == 0 &&
                  fnstcw.abi.stack_args[0].width_bits == 16 &&
                  fnstcw.abi.stack_args[0].write,
              "fp type: fnstcw word [ebp+0Ah] is an in-slot 16-bit FP write");
        const BodyAbiResolution w = resolve_auto(fnstcw.abi);
        check(w.generated && !w.type_unconfirmed && !w.width_unconfirmed,
              "fp type: in-slot 16-bit FNSTCW resolves without type_unconfirmed");
    }

    // Negative: a 16-bit FP word at byte 3 crosses the 4-byte slot boundary.
    {
        const BodyFunctionScan crossing = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x6D, 0x0B, 0x5D, 0xC3}));
        check(crossing.abi.fp_stack_arg && crossing.abi.fp_stack_arg_unconfirmed &&
                  crossing.abi.width_unconfirmed &&
                  crossing.abi.stack_args.size() == 1 &&
                  crossing.abi.stack_args[0].width_bits == 16,
              "fp type: fldcw word [ebp+0Bh] crosses the slot boundary");
        const BodyAbiResolution r = resolve_auto(crossing.abi);
        check(r.generated && r.type_unconfirmed && r.width_unconfirmed,
              "fp type: slot-crossing 16-bit FP access keeps type_unconfirmed");
    }
    {
        const BodyFunctionScan dword_crossing = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x0A, 0x5D, 0xC3}));
        check(dword_crossing.abi.fp_stack_arg &&
                  dword_crossing.abi.fp_stack_arg_unconfirmed &&
                  dword_crossing.abi.width_unconfirmed,
              "fp type: fld dword [ebp+0Ah] crosses the slot boundary");
        const BodyAbiResolution r = resolve_auto(dword_crossing.abi);
        check(r.generated && r.type_unconfirmed && r.width_unconfirmed,
              "fp type: slot-crossing dword FP access keeps type_unconfirmed");
    }
}

// 1b) width confirmation is per 4-byte stack slot: sub-width accesses inside
// the slot confirm a dword slot; slot-crossing and >32-bit accesses stay
// fail-closed.
void guard_stack_slot_width_confirmation() {
    {
        const BodyFunctionScan mixed = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x0F, 0xB6, 0x4D, 0x08,
             0x5D, 0xC3}));
        check(mixed.abi.stack_args.size() == 1 &&
                  mixed.abi.stack_args[0].stack_off == 0 &&
                  mixed.abi.stack_args[0].width_bits == 32 &&
                  mixed.abi.stack_args[0].read,
              "stack width: mixed dword+byte read is one width-32 slot");
        if (!mixed.abi.stack_args.empty()) {
            check(!mixed.abi.stack_args[0].width_unconfirmed,
                  "stack width: mixed dword+byte read confirms the slot");
        }
        check(!mixed.abi.width_unconfirmed && !mixed.abi.wide_stack_arg,
              "stack width: mixed dword+byte read leaves width confirmed");
        const BodyAbiResolution r = resolve_auto(mixed.abi);
        check(r.generated && !r.width_unconfirmed && !r.type_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 32,
              "stack width: mixed dword+byte resolution is confirmed");
    }

    {
        const BodyFunctionScan mixed = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x89, 0x45, 0x08, 0x0F, 0xB7, 0x4D, 0x0A,
             0x5D, 0xC3}));
        check(mixed.abi.stack_args.size() == 1 &&
                  mixed.abi.stack_args[0].width_bits == 32 &&
                  mixed.abi.stack_args[0].write &&
                  !mixed.abi.stack_args[0].width_unconfirmed &&
                  !mixed.abi.width_unconfirmed,
              "stack width: mixed dword write+word read confirms the slot");
        const BodyAbiResolution r = resolve_auto(mixed.abi);
        check(r.generated && !r.width_unconfirmed,
              "stack width: mixed dword write+word read resolution confirmed");
    }

    {
        const BodyFunctionScan byte_read = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0xB6, 0x45, 0x09, 0x5D, 0xC3}));
        check(byte_read.abi.stack_args.size() == 1 &&
                  byte_read.abi.stack_args[0].width_bits == 8 &&
                  byte_read.abi.stack_args[0].read &&
                  !byte_read.abi.stack_args[0].width_unconfirmed &&
                  !byte_read.abi.width_unconfirmed,
              "stack width: pure in-slot byte read confirms a 32-bit slot");
        const BodyAbiResolution r = resolve_auto(byte_read.abi);
        check(r.generated && !r.width_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 8 &&
                  !r.stack_params[0].width_unconfirmed,
              "stack width: pure byte read keeps observed width 8 and is "
              "confirmed");
    }

    {
        const BodyFunctionScan word_write = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x66, 0x89, 0x4D, 0x0A, 0x5D, 0xC3}));
        check(word_write.abi.stack_args.size() == 1 &&
                  word_write.abi.stack_args[0].width_bits == 16 &&
                  word_write.abi.stack_args[0].write &&
                  !word_write.abi.stack_args[0].width_unconfirmed &&
                  !word_write.abi.width_unconfirmed,
              "stack width: pure in-slot word write confirms a 32-bit slot");
    }

    {
        const BodyFunctionScan last_byte = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0xB6, 0x45, 0x0B, 0x5D, 0xC3}));
        check(last_byte.abi.stack_args.size() == 1 &&
                  last_byte.abi.stack_args[0].width_bits == 8 &&
                  !last_byte.abi.width_unconfirmed,
              "stack width: the last byte of a slot is still in-slot");
    }

    {
        const BodyFunctionScan cross16 = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x0F, 0xB7, 0x45, 0x0B, 0x5D, 0xC3}));
        check(cross16.abi.stack_args.size() == 1 &&
                  cross16.abi.stack_args[0].width_unconfirmed &&
                  cross16.abi.width_unconfirmed &&
                  !cross16.abi.wide_stack_arg,
              "stack width: crossing 16-bit access stays width_unconfirmed");
        const BodyAbiResolution r = resolve_auto(cross16.abi);
        check(r.generated && r.width_unconfirmed,
              "stack width: crossing 16-bit resolution stays unconfirmed");
    }

    {
        const BodyFunctionScan cross32 = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x09, 0x5D, 0xC3}));
        check(cross32.abi.stack_args.size() == 1 &&
                  cross32.abi.width_unconfirmed &&
                  cross32.abi.stack_args[0].width_unconfirmed,
              "stack width: crossing 32-bit access stays width_unconfirmed");
    }

    {
        const BodyFunctionScan wide = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x5D, 0xC3}));
        check(wide.abi.stack_args.size() == 1 &&
                  wide.abi.stack_args[0].width_bits == 64 &&
                  !wide.abi.stack_args[0].width_unconfirmed &&
                  !wide.abi.width_unconfirmed && wide.abi.wide_stack_arg,
              "stack width: aligned qword access confirms two dword slots");
        const BodyAbiResolution r = resolve_auto(wide.abi);
        check(r.generated && !r.width_unconfirmed && !r.type_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 64,
              "stack width: aligned qword resolution is confirmed");
    }

    {
        const BodyFunctionScan wide_mixed = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0xDD, 0x45, 0x08, 0x5D,
             0xC3}));
        check(wide_mixed.abi.stack_args.size() == 1 &&
                  wide_mixed.abi.stack_args[0].width_bits == 64 &&
                  !wide_mixed.abi.stack_args[0].width_unconfirmed &&
                  !wide_mixed.abi.width_unconfirmed,
              "stack width: in-slot dword sub-access in aligned qword confirms");
    }

    {
        // fld qword ptr [ebp+9]: the 64-bit access is not dword-aligned.
        const BodyFunctionScan unaligned = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x09, 0x5D, 0xC3}));
        check(unaligned.abi.stack_args.size() == 1 &&
                  unaligned.abi.stack_args[0].width_bits == 64 &&
                  unaligned.abi.stack_args[0].width_unconfirmed &&
                  unaligned.abi.width_unconfirmed &&
                  unaligned.abi.unaligned_stack_arg,
              "stack width: unaligned qword access stays width_unconfirmed");
        const BodyAbiResolution r = resolve_auto(unaligned.abi);
        check(r.generated && r.width_unconfirmed && r.type_unconfirmed,
              "stack width: unaligned qword resolution stays unconfirmed");
    }

    {
        // Positive: aligned qword [ebp+08h] with 32-bit [ebp+0Ch] and 16-bit
        // [ebp+0Eh] sub-accesses wholly within the high dword slot.
        const BodyFunctionScan sub_ok = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x8B, 0x45, 0x0C, 0x0F, 0xB7,
             0x45, 0x0E, 0x5D, 0xC3}));
        check(sub_ok.abi.stack_args.size() == 1 &&
                  sub_ok.abi.stack_args[0].width_bits == 64 &&
                  !sub_ok.abi.stack_args[0].width_unconfirmed &&
                  !sub_ok.abi.width_unconfirmed,
              "stack width: aligned qword with [ebp+0Ch]/[ebp+0Eh] sub-accesses confirms");
        const BodyAbiResolution r = resolve_auto(sub_ok.abi);
        check(r.generated && !r.width_unconfirmed && !r.type_unconfirmed &&
                  r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 64,
              "stack width: aligned qword sub-access resolution is confirmed");
    }

    {
        // Negative: 16-bit access at [ebp+0Bh] crosses the internal dword
        // boundary inside aligned qword [ebp+08h].
        const BodyFunctionScan sub_cross = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x0F, 0xB7, 0x45, 0x0B, 0x5D,
             0xC3}));
        check(sub_cross.abi.stack_args.size() == 1 &&
                  sub_cross.abi.stack_args[0].width_bits == 64 &&
                  sub_cross.abi.stack_args[0].width_unconfirmed &&
                  sub_cross.abi.width_unconfirmed,
              "stack width: qword sub-access crossing internal dword boundary rejects");
        const BodyAbiResolution r = resolve_auto(sub_cross.abi);
        check(r.generated && r.width_unconfirmed && r.type_unconfirmed,
              "stack width: crossing qword sub-access resolution stays unconfirmed");
    }
}

// 2) ECX/EDX entry parameters are read-before-write; CALL clobbers and
// zeroing idioms are writes, not entry reads.
void guard_ecx_edx_read_before_write() {
    const BodyFunctionScan positive = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0xC1, 0x03, 0xC2, 0x5D, 0xC3}));
    check(positive.abi.ecx_param && positive.abi.edx_param,
          "read-before-write: mov eax,ecx + add eax,edx -> ECX+EDX");

    const BodyFunctionScan written = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x03, 0xC1,
         0xBA, 0x00, 0x00, 0x00, 0x00, 0x03, 0xD0, 0x5D, 0xC3}));
    check(!written.abi.ecx_param && !written.abi.edx_param,
          "read-before-write: writes before reads are not params");

    const BodyFunctionScan clobber = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x03, 0xC1,
         0x03, 0xC2, 0x5D, 0xC3}));
    check(!clobber.abi.ecx_param && !clobber.abi.edx_param,
          "read-before-write: CALL clobber prevents post-call params");

    const BodyFunctionScan zeroing = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x31, 0xC9, 0x31, 0xD2, 0x03, 0xC1, 0x03, 0xC2,
         0x5D, 0xC3}));
    check(!zeroing.abi.ecx_param && !zeroing.abi.edx_param,
          "read-before-write: xor ecx,ecx / xor edx,edx are write-only");
}

// 2b) Entry live-in must follow decode CFG branches, not linear text order.
// Fall-through writes ECX/EDX/EBX; the jump target reads the incoming value.
void guard_branch_entry_live_in() {
    const BodyFunctionScan ecx_branch = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x83, 0x7D, 0x08, 0x00, 0x75, 0x05, 0x8D, 0x4D,
         0xFC, 0xEB, 0x00, 0x8B, 0x11, 0x5D, 0xC3}));
    check(ecx_branch.abi.ecx_param && !ecx_branch.abi.edx_param,
          "branch live-in: fall-through ECX write does not hide jump-target ECX read");

    const BodyFunctionScan edx_branch = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x83, 0x7D, 0x08, 0x00, 0x75, 0x05, 0xBA, 0x00,
         0x00, 0x00, 0x00, 0x8B, 0xC2, 0x5D, 0xC3}));
    check(edx_branch.abi.edx_param,
          "branch live-in: jump-target EDX read is an entry param");

    const BodyFunctionScan other_branch = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x83, 0x7D, 0x08, 0x00, 0x75, 0x05, 0xBB, 0x00,
         0x00, 0x00, 0x00, 0x8B, 0xC3, 0x5D, 0xC3}));
    check(other_branch.abi.other_reg_param &&
              (other_branch.abi.other_reg_mask & static_cast<u8>(1u << 3)) != 0,
          "branch live-in: jump-target EBX read is an other_reg param");
}

// 2c) No-op preserve idioms and 8/16-bit zeroing/constant-result idioms must
// not be mistaken for entry reads, and must not kill a later real read.
void guard_noop_idioms() {
    const BodyFunctionScan lea_noop = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8D, 0x5B, 0x00, 0x5D, 0xC3}));
    check(!lea_noop.abi.other_reg_param,
          "noop idiom: lea ebx,[ebx+0] is not an entry read");

    const BodyFunctionScan mov_noop = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x8B, 0xFF, 0x5D,
         0xC3}));
    check(!mov_noop.abi.other_reg_param,
          "noop idiom: mid-function mov edi,edi is not an entry read");

    const BodyFunctionScan xor_bl = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x30, 0xDB, 0x5D, 0xC3}));
    check(!xor_bl.abi.other_reg_param,
          "noop idiom: xor bl,bl is 8-bit zeroing");

    const BodyFunctionScan xor_bx = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x66, 0x31, 0xDB, 0x5D, 0xC3}));
    check(!xor_bx.abi.other_reg_param,
          "noop idiom: xor bx,bx is 16-bit zeroing");

    const BodyFunctionScan or_bl = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x80, 0xCB, 0xFF, 0x5D, 0xC3}));
    check(!or_bl.abi.other_reg_param,
          "noop idiom: or bl,0FFh is an 8-bit constant result");

    const BodyFunctionScan and_bl = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x80, 0xE3, 0x00, 0x5D, 0xC3}));
    check(!and_bl.abi.other_reg_param,
          "noop idiom: and bl,0 is an 8-bit constant result");

    const BodyFunctionScan sbb_ebx = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x19, 0xDB, 0x5D, 0xC3}));
    check(!sbb_ebx.abi.other_reg_param,
          "noop idiom: sbb ebx,ebx reads only CF, not the entry EBX value");

    const BodyFunctionScan mov_ecx = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0xC9, 0x5D, 0xC3}));
    check(!mov_ecx.abi.ecx_param,
          "noop idiom: mov ecx,ecx is not an ECX entry read");

    const BodyFunctionScan lea_then_read = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8D, 0x5B, 0x00, 0x8B, 0xC3, 0x5D, 0xC3}));
    check(lea_then_read.abi.other_reg_param,
          "noop idiom: later EBX read remains an entry param");
}

// 3) `push ecx` in a standard no-sub frame is a stack-allocation dummy unless
// it is immediately followed by a CALL (real argument).
void guard_push_ecx_dummy() {
    const BodyFunctionScan dummy = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x51, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    check(!dummy.abi.ecx_param && dummy.abi.ecx_push_dummy_excluded,
          "push ecx: dummy allocation excluded");

    const BodyFunctionScan real = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x51, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    check(real.abi.ecx_param && !real.abi.ecx_push_dummy_excluded,
          "push ecx: push immediately before CALL is a real read");

    const BodyFunctionScan with_sub = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x04, 0x51, 0x5D, 0xC3}));
    check(with_sub.abi.ecx_param && !with_sub.abi.ecx_push_dummy_excluded,
          "push ecx: a frame with sub esp is not the dummy shape");
}

// 4) Unused ECX/EDX is completed only from explicit direct-caller writes.
void guard_caller_completion() {
    const BodyFunctionScan caller = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0xCE, 0x8B, 0xD7, 0xE8, 0x00, 0x00, 0x00,
         0x00, 0x5D, 0xC3}));
    check(caller.direct_calls.size() == 1,
          "caller completion: one direct call site");
    if (caller.direct_calls.size() == 1) {
        const BodyCallSiteFact& call = caller.direct_calls[0];
        check(call.ecx_write_same_block && call.edx_write_same_block,
              "caller completion: same-block ECX+EDX writes found");
        check(call.target_ea == 0x0040100Cu,
              "caller completion: direct call target EA");
    }
    const BodyFunctionScan target = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    check(!target.abi.ecx_param && !target.abi.edx_param,
          "caller completion: target body does not read ECX/EDX");
    {
        const BodyRegCompletion c = complete_unused_registers(
            target.abi,
            std::span<const BodyCallSiteFact>(caller.direct_calls.data(),
                                              caller.direct_calls.size()));
        check(c.ecx_source == BodyRegSource::CallerSameBlock &&
                  c.edx_source == BodyRegSource::None &&
                  c.edx_writing_callers == 1,
              "caller completion: same-block writes fill ECX only; EDX caller write ignored");
        const BodyAbiResolution r =
            resolve_body_abi(target.abi, c, nullptr, true, true);
        check(r.generated && r.ecx && !r.edx &&
                  r.ecx_source == BodyRegSource::CallerSameBlock &&
                  r.edx_source == BodyRegSource::None,
              "caller completion: resolved skeleton uses caller-written ECX, not EDX");
    }
    {
        // Mixed caller evidence is a conflict, not an added parameter.
        std::vector<BodyCallSiteFact> incoming = caller.direct_calls;
        BodyCallSiteFact no_write = incoming.front();
        no_write.ecx_write_same_block = false;
        no_write.edx_write_same_block = false;
        incoming.push_back(no_write);
        const BodyRegCompletion c = complete_unused_registers(
            target.abi,
            std::span<const BodyCallSiteFact>(incoming.data(), incoming.size()));
        check(c.ecx_conflict && !c.edx_conflict &&
                  c.ecx_source == BodyRegSource::None &&
                  c.edx_source == BodyRegSource::None,
              "caller completion: mixed ECX writes conflict; EDX still body-only");
        const BodyAbiResolution r =
            resolve_body_abi(target.abi, c, nullptr, true, true);
        check(r.generated && !r.ecx && !r.edx &&
                  r.unknown_reasons.find("caller_conflict_ecx") !=
                      std::string::npos &&
                  r.unknown_reasons.find("caller_conflict_edx") ==
                      std::string::npos,
              "caller completion: ECX conflict generates with ECX unknown marker");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", r, target.abi);
        check(skeleton.find("caller_conflict_ecx") != std::string::npos &&
                  skeleton.find("unknown=") != std::string::npos,
              "caller completion: conflict marker reaches skeleton comment");
    }
    {
        const BodyRegCompletion c = complete_unused_registers(
            target.abi, std::span<const BodyCallSiteFact>());
        check(!c.ecx_conflict && c.ecx_source == BodyRegSource::None &&
                  c.edx_source == BodyRegSource::None,
              "caller completion: no caller -> no evidence, no conflict");
    }
    {
        const BodyFunctionScan reading = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0xC1, 0x5D, 0xC3}));
        const BodyRegCompletion c = complete_unused_registers(
            reading.abi,
            std::span<const BodyCallSiteFact>(caller.direct_calls.data(),
                                              caller.direct_calls.size()));
        check(c.ecx_source == BodyRegSource::Body,
              "caller completion: body read wins over caller write");
    }
    {
        const BodyFunctionScan reading_edx = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0xC2, 0x5D, 0xC3}));
        const BodyRegCompletion c = complete_unused_registers(
            reading_edx.abi,
            std::span<const BodyCallSiteFact>(caller.direct_calls.data(),
                                              caller.direct_calls.size()));
        check(c.edx_source == BodyRegSource::Body,
              "caller completion: body EDX read is still an EDX parameter");
    }
    {
        // Simple linear upstream: the write is before a conditional branch
        // and the CALL is in the fallthrough block. Same-block scan stops at
        // the branch; the upstream fallback still finds the write.
        const BodyFunctionScan upstream = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0xCE, 0x74, 0x00, 0xE8, 0x00, 0x00,
             0x00, 0x00, 0x5D, 0xC3}));
        check(upstream.direct_calls.size() == 1,
              "caller completion: upstream caller has one call");
        if (upstream.direct_calls.size() == 1) {
            const BodyCallSiteFact& call = upstream.direct_calls[0];
            check(!call.ecx_write_same_block && call.ecx_write_upstream,
                  "caller completion: upstream write is not same-block");
            std::vector<BodyCallSiteFact> incoming = {call};
            const BodyRegCompletion c = complete_unused_registers(
                target.abi,
                std::span<const BodyCallSiteFact>(incoming.data(), incoming.size()));
            check(c.ecx_source == BodyRegSource::CallerUpstream,
                  "caller completion: upstream write fills ECX");
        }
    }
}

// 5) Scan facts keep stack-offset holes, but an auto Caller resolution fills
// the implied caller-pushed dword span; LEA address-taking is a parameter;
// rendered names are argN (stack_off/4) and never use `this`.
void guard_stack_offsets_and_names() {
    const BodyFunctionScan holes = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x89, 0x45, 0x10, 0x5D, 0xC3}));
    check(holes.abi.stack_args.size() == 2,
          "stack holes: two accessed slots");
    if (holes.abi.stack_args.size() == 2) {
        check(holes.abi.stack_args[0].stack_off == 0 &&
                  holes.abi.stack_args[0].read &&
                  !holes.abi.stack_args[0].write,
              "stack holes: [ebp+8] read");
        check(holes.abi.stack_args[1].stack_off == 8 &&
                  holes.abi.stack_args[1].write &&
                  !holes.abi.stack_args[1].read,
              "stack holes: [ebp+10h] write at offset 8");
    }
    check(holes.abi.stack_span_bytes == 12,
          "stack holes: span covers the hole (12 bytes)");
    {
        const BodyAbiResolution r = resolve_auto(holes.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0 && r.stack_offsets.size() == 3 &&
                  r.stack_offsets[0] == 0 && r.stack_offsets[1] == 4 &&
                  r.stack_offsets[2] == 8 && r.stack_params.size() == 3,
              "stack holes: auto Caller {0,8} fills the missing slot 4");
        if (r.stack_params.size() == 3) {
            check(r.stack_params[1].stack_off == 4 &&
                      r.stack_params[1].ebp_disp == 12 &&
                      r.stack_params[1].width_bits == 32 &&
                      !r.stack_params[1].read && !r.stack_params[1].write &&
                      !r.stack_params[1].address_taken &&
                      !r.stack_params[1].width_unconfirmed,
                  "stack holes: filled slot 4 is an unaccessed 32-bit dword");
        }
        const std::string skeleton =
            render_body_skeleton_definition(kFunctionEa, "sub_401000", r,
                                            holes.abi);
        check(skeleton.find("arg0=[ebp+8] width=32 read") !=
                      std::string::npos &&
                  skeleton.find("arg1=[ebp+12] width=32;") !=
                      std::string::npos &&
                  skeleton.find("arg2=[ebp+16] width=32 write") !=
                      std::string::npos,
              "stack holes: names arg0/arg1/arg2 cover the completed span");
        check(skeleton.find("ecx_arg") == std::string::npos &&
                  skeleton.find("edx_arg") == std::string::npos,
              "stack holes: no register params invented");
        check(skeleton.find("this") == std::string::npos,
              "skeleton: no `this` label");
        check(skeleton.find("return_unconfirmed=true") != std::string::npos &&
                  skeleton.find("cleanup=Caller") != std::string::npos &&
                  skeleton.find("ret_imm=0") != std::string::npos &&
                  skeleton.find("manual_group=none") != std::string::npos,
              "skeleton: comment carries cleanup/ret/manual/return_unconfirmed");
    }

    const BodyFunctionScan lea = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8D, 0x45, 0x08, 0x5D, 0xC3}));
    check(lea.abi.stack_args.size() == 1 &&
              lea.abi.stack_args[0].stack_off == 0 &&
              lea.abi.stack_args[0].address_taken,
          "stack args: lea [ebp+8] is an address-taken parameter");
}

// 6) ret / ret imm cleanup and conflicts.
void guard_ret_cleanup() {
    const BodyFunctionScan ret4 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC2, 0x04,
         0x00}));
    check(ret4.abi.has_ret && !ret4.abi.no_ret &&
              ret4.abi.ret_imm_bytes == 4 && ret4.abi.ret_imm_unique &&
              ret4.abi.cleanup_callee,
          "ret imm: ret 4 -> Callee/4");
    {
        const BodyAbiResolution r = resolve_auto(ret4.abi);
        check(r.generated && r.cleanup == CleanupOwner::Callee &&
                  r.ret_imm_bytes == 4,
              "ret imm: resolution keeps Callee/4");
    }

    const BodyFunctionScan ret0 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    check(ret0.abi.has_ret && ret0.abi.ret_imm_bytes == 0 &&
              !ret0.abi.cleanup_callee,
          "ret imm: plain ret -> Caller/0");

    const BodyFunctionScan conflict = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x74, 0x04, 0x5D, 0xC2, 0x04, 0x00, 0x5D, 0xC3}));
    check(conflict.abi.ret_imm_conflict && !conflict.abi.ret_imm_unique,
          "ret imm: ret 4 + ret 0 conflict");
    check(!resolve_auto(conflict.abi).generated &&
              resolve_auto(conflict.abi).unsupported_reason ==
                  "ret_imm_conflict",
          "ret imm: conflict resolves unsupported");

    // A decoded ret that no entry path can reach (dead code, an EH funclet,
    // or a local epilogue block invoked by an internal call) is not this
    // function's caller-visible cleanup. With a closed CFG only reachable
    // ret sites decide cleanup/ret_imm.
    const BodyFunctionScan unreachable = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC2, 0x14,
         0x00, 0xC3}));
    check(unreachable.abi.has_ret && !unreachable.abi.no_ret &&
              unreachable.abi.ret_imm_unique &&
              !unreachable.abi.ret_imm_conflict &&
              unreachable.abi.ret_imm_bytes == 20 &&
              unreachable.abi.cleanup_callee,
          "ret imm: unreachable plain ret does not conflict with ret 0x14");
    {
        const BodyAbiResolution r = resolve_auto(unreachable.abi);
        check(r.generated && r.cleanup == CleanupOwner::Callee &&
                  r.ret_imm_bytes == 20,
              "ret imm: reachable ret 0x14 resolves Callee/20");
    }
    // An indirect jump leaves the CFG open, so the reachability refinement is
    // not available and every decoded ret still takes part in the conflict.
    const BodyFunctionScan open_cfg = scan_bytes(bytes_of(
        {0xFF, 0xE0, 0xC3, 0xC2, 0x04, 0x00}));
    check(open_cfg.abi.ret_imm_conflict && !open_cfg.abi.ret_imm_unique,
          "ret imm: open CFG keeps the all-decoded-rets conflict");

    const BodyFunctionScan no_ret = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00}));
    check(no_ret.abi.no_ret && !no_ret.abi.has_ret &&
              no_ret.abi.ret_imm_bytes == 0 && !no_ret.abi.cleanup_callee,
          "ret imm: no ret -> no_ret/Caller");
}

// 7) Manual group override: parsed signature + member list, precedence over
// body, and an unsupported non-member shape still fails closed.
void guard_manual_override() {
    const std::string text =
        "# age-abi-simple manual override\n"
        "GROUP\thandler\t1\t0\t-\tCaller\t0\ttrue\thandler group\r\n"
        "GROUP\tusercall\t0\t0\t-\tCaller\t0\ttrue\tusercall group\n"
        "REGS\tusercall\teax,ebx,esi,edi\n"
        "UNKNOWN\tusercall\tregs_unconfirmed\n"
        "GROUP\tst0group\t1\t0\t-\tCaller\t0\ttrue\tst0 group\n"
        "REGS\tst0group\tst0\n"
        "MEMBER\thandler\t0x00401000\n"
        "MEMBER\thandler\t0x00401010\n"
        "MEMBER\tusercall\t0x00401030\n"
        "MEMBER\tst0group\t0x00401040\n"
        "DENY\tfacts56_other_reg\t0x00401020\n";
    ManualAbiOverride overrides;
    std::string error;
    check(parse_manual_overrides(text, &overrides, &error),
          "manual override: TSV parses", error.c_str());
    check(overrides.groups.size() == 3 && overrides.members.size() == 4 &&
              overrides.denied.size() == 1,
          "manual override: three groups, four members, one DENY");
    check(overrides.denied.count(0x00401020u) != 0 &&
              overrides.denied.at(0x00401020u) == "facts56_other_reg",
          "manual override: DENY reason retained");
    std::string group;
    const ManualAbiSignature* sig =
        find_manual_signature(overrides, 0x00401000u, &group);
    check(sig != nullptr && group == "handler",
          "manual override: member maps to handler group");
    if (sig != nullptr) {
        check(sig->ecx && !sig->edx && sig->stack_offsets.empty() &&
                  sig->cleanup == CleanupOwner::Caller &&
                  sig->ret_imm_bytes == 0 && sig->return_unconfirmed,
              "manual override: handler signature fields");
    }
    {
        std::string st0_group;
        const ManualAbiSignature* st0 =
            find_manual_signature(overrides, 0x00401040u, &st0_group);
        check(st0 != nullptr && st0_group == "st0group" && st0->st0 &&
                  st0->ecx && !st0->edx && !st0->eax && !st0->ebx &&
                  !st0->esi && !st0->edi && st0->stack_offsets.empty(),
              "manual override: REGS st0 parsed into the group signature");
        if (st0 != nullptr) {
            const BodyFunctionScan body = scan_bytes(bytes_of(
                {0x8B, 0xC1, 0xC3}));
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, st0, true, true);
            check(resolved.generated && resolved.manual && resolved.st0 &&
                      resolved.ecx,
                  "manual override: REGS st0 propagates to resolution");
            const BodyAbiResolution inherited =
                inherit_tail_abi(resolved, 0x00401008u);
            check(inherited.st0 && inherited.ecx,
                  "manual override: REGS st0 survives tail inheritance");
            const std::string skeleton = render_body_skeleton_definition(
                kFunctionEa, "sub_401000", resolved, body.abi);
            check(skeleton.find("st0_arg=ST0") != std::string::npos &&
                      skeleton.find("double st0_arg") != std::string::npos,
                  "manual override: REGS st0 skeleton renders the ST0 parameter");
        }
        const std::string bad_regs =
            "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "REGS\tg\tst1\n";
        ManualAbiOverride bad_overrides;
        std::string bad_error;
        check(!parse_manual_overrides(bad_regs, &bad_overrides, &bad_error) &&
                  bad_error.find("REGS only accepts") != std::string::npos,
              "manual override: REGS still rejects unknown register st1");
    }
    check(find_manual_signature(overrides, 0x00401020u) == nullptr,
          "manual override: non-member has no override");
    {
        std::string usercall_group;
        const ManualAbiSignature* usercall =
            find_manual_signature(overrides, 0x00401030u, &usercall_group);
        check(usercall != nullptr && usercall_group == "usercall" &&
                  usercall->eax && usercall->ebx && usercall->esi &&
                  usercall->edi && !usercall->ecx && !usercall->edx &&
                  usercall->unknown_reasons.find("regs_unconfirmed") !=
                      std::string::npos,
              "manual override: REGS and UNKNOWN parsed for usercall group");
        if (usercall != nullptr) {
            const BodyFunctionScan usercall_body = scan_bytes(bytes_of(
                {0x8B, 0xC1, 0xC3}));
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                usercall_body.abi, completion, usercall, true, true);
            const std::string skeleton = render_body_skeleton_definition(
                kFunctionEa, "sub_401000", resolved, usercall_body.abi);
            // The body is fully confirmed (`mov eax,ecx; ret`), so the old
            // regs_unconfirmed UNKNOWN marker is rechecked and dropped while
            // explicit manual-only EAX survives and ECX comes from the body;
            // stale manual EBX/ESI/EDI declarations are replaced.
            check(resolved.generated && resolved.manual && resolved.ecx &&
                      !resolved.edx && resolved.eax && !resolved.ebx &&
                      !resolved.esi && !resolved.edi &&
                      resolved.unknown_reasons.empty(),
                  "manual override: usercall UNKNOWN rechecked against body facts");
            check(skeleton.find("eax_arg") != std::string::npos &&
                      skeleton.find("ecx_arg") != std::string::npos &&
                      skeleton.find("ebx_arg") == std::string::npos &&
                      skeleton.find("esi_arg") == std::string::npos &&
                      skeleton.find("edi_arg") == std::string::npos &&
                      skeleton.find("unknown=none") != std::string::npos,
                  "manual override: usercall render keeps explicit EAX and "
                  "adopts the confirmed body ECX");
        }
    }

    // Frameless body with ESP access and EDX read: without a manual override
    // the entry-ESP scan produces the real stack argument; with the member
    // override the manual signature still wins.
    const BodyFunctionScan frameless = scan_bytes(bytes_of(
        {0x8B, 0x44, 0x24, 0x04, 0x8B, 0xC2, 0xC3}));
    check(!frameless.abi.frame_recognized &&
              frameless.abi.frame == BodyFrameKind::Frameless,
          "manual override: synthetic body is frameless");
    check(frameless.abi.has_esp_memory_access,
          "manual override: body has ESP memory access");
    check(frameless.abi.edx_param,
          "manual override: body reads EDX");
    {
        const BodyAbiResolution scanned = resolve_auto(frameless.abi);
        check(scanned.generated && !scanned.manual &&
                  !frameless.abi.esp_memory_unresolved &&
                  scanned.stack_offsets.size() == 1 &&
                  scanned.stack_offsets[0] == 0 && scanned.edx,
              "manual override: without override frameless ESP scans arg0");
    }
    {
        BodyRegCompletion completion;
        const BodyAbiResolution resolved = resolve_body_abi(
            frameless.abi, completion, sig, true, true);
        check(resolved.generated && resolved.manual &&
                  resolved.manual_group == "handler" && resolved.ecx &&
                  !resolved.edx && resolved.stack_offsets.empty() &&
                  resolved.cleanup == CleanupOwner::Caller &&
                  resolved.ret_imm_bytes == 0 &&
                  resolved.return_unconfirmed,
              "manual override: manual signature overrides body");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", resolved, frameless.abi);
        check(skeleton.find("manual_group=handler") != std::string::npos &&
                  skeleton.find("ecx_arg") != std::string::npos &&
                  skeleton.find("edx_arg") == std::string::npos &&
                  skeleton.find("this") == std::string::npos,
              "manual override: rendered skeleton uses the group signature");
    }
}

// 7b) All-functions lifecycle: no-stack frameless auto generation, direct
// tail inheritance with this adjustment/stack forwarding, and the ESP
// `sub [esp+arg_0],imm; jmp target` tail pattern.
void guard_frameless_tail_and_esp() {
    const BodyFunctionScan frameless = scan_bytes(bytes_of(
        {0x8B, 0xC1, 0xC3}));
    check(frameless.abi.frame == BodyFrameKind::Frameless &&
              !frameless.abi.has_esp_memory_access &&
              frameless.abi.ecx_param,
          "frameless: no-stack thiscall has ECX and no ESP memory");
    {
        const BodyAbiResolution r = resolve_auto(frameless.abi);
        check(r.generated && r.ecx && r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0 && r.stack_offsets.empty(),
              "frameless: no-stack frameless auto-generates");
    }

    const BodyFunctionScan tail = scan_bytes(bytes_of(
        {0x83, 0xC1, 0x04, 0xE9, 0x00, 0x00, 0x00, 0x00}));
    check(tail.abi.frame == BodyFrameKind::Frameless &&
              tail.abi.direct_jump_targets.size() == 1 &&
              tail.abi.direct_jump_targets[0] == 0x00401008u,
          "tail: direct tail target decoded");
    const std::vector<guest_ea> tail_entries = {0x00401008u};
    const BodyTailTarget tail_choice = choose_tail_target(
        tail.abi, std::span<const guest_ea>(tail_entries.data(),
                                            tail_entries.size()),
        0x00401000u);
    check(tail_choice.inherit && tail_choice.target_ea == 0x00401008u,
          "tail: this-adjust direct tail inherits its target");

    BodyAbiResolution target;
    target.generated = true;
    target.ecx = true;
    target.ecx_source = BodyRegSource::Body;
    target.stack_offsets = {0, 4};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    BodyStackArg arg1;
    arg1.stack_off = 4;
    arg1.width_bits = 32;
    target.stack_params = {arg0, arg1};
    target.cleanup = CleanupOwner::Caller;
    target.return_unconfirmed = true;
    const BodyAbiResolution inherited =
        inherit_tail_abi(target, 0x00401008u);
    check(inherited.generated && inherited.inherited &&
              inherited.inherited_from == 0x00401008u &&
              inherited.ecx && inherited.stack_offsets.size() == 2 &&
              inherited.stack_params.size() == 2 &&
              inherited.ecx_source == BodyRegSource::Inherited,
          "tail: inherited ABI keeps registers and forwarded stack params");
    {
        const std::string skeleton = render_body_skeleton_definition(
            0x00401000u, "sub_401000", inherited, tail.abi);
        check(skeleton.find("ecx_arg") != std::string::npos &&
                  skeleton.find("arg0") != std::string::npos &&
                  skeleton.find("arg1") != std::string::npos &&
                  skeleton.find("inherited_from=0x00401008") !=
                      std::string::npos &&
                  skeleton.find("this") == std::string::npos,
              "tail: inherited skeleton carries target params and marker");
    }

    const BodyFunctionScan esp = scan_bytes(bytes_of(
        {0x83, 0x6C, 0x24, 0x04, 0x01, 0xE9, 0x00, 0x00, 0x00, 0x00}));
    check(esp.abi.frame == BodyFrameKind::Frameless &&
              esp.abi.has_esp_memory_access && esp.abi.esp_tail_pattern &&
              esp.abi.esp_tail_target == 0x0040100Au,
          "esp tail: sub [esp+arg_0],imm; jmp target pattern detected");
    const std::vector<guest_ea> esp_entries = {0x0040100Au};
    const BodyTailTarget esp_choice = choose_tail_target(
        esp.abi, std::span<const guest_ea>(esp_entries.data(),
                                           esp_entries.size()),
        0x00401000u);
    check(esp_choice.inherit && esp_choice.target_ea == 0x0040100Au,
          "esp tail: direct target inherits ABI");
}

// 7b2) Entry-stack-intact StandardEbp/EhEbp tail thunks: fact, tail target
// selection, stack-only merge keeping the caller's own register ABI, and the
// fail-closed negative shapes.
void guard_entry_stack_tail_inheritance() {
    const auto append_jmp = [](std::vector<u8> code, guest_ea target) {
        const guest_ea next =
            kFunctionEa + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE9);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
        return code;
    };
    const auto make_target = [](bool ecx, CleanupOwner cleanup, u16 ret_imm) {
        BodyAbiResolution target;
        target.generated = true;
        target.ecx = ecx;
        target.ecx_source = ecx ? BodyRegSource::Body : BodyRegSource::None;
        target.stack_offsets = {0};
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        arg0.read = true;
        target.stack_params = {arg0};
        target.cleanup = cleanup;
        target.ret_imm_bytes = ret_imm;
        target.ret_imm_unique = true;
        target.return_kind = ReturnKind::U32;
        target.return_source = ReturnSource::Inferred;
        target.return_unconfirmed = false;
        return target;
    };
    const std::vector<guest_ea> entries = {0x00401008u};
    const std::vector<u8> atoi_bytes = append_jmp(
        bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D}), 0x00401008u);
    const BodyFunctionScan atoi = scan_bytes(atoi_bytes);

    // 1) _atoi shape: mov edi,edi; push ebp; mov ebp,esp; pop ebp; jmp 0x401008.
    check(atoi.abi.frame == BodyFrameKind::StandardEbp &&
              atoi.abi.frame_recognized && atoi.abi.decoded_insns == 5 &&
              atoi.abi.stack_args.empty() && atoi.abi.no_ret &&
              atoi.abi.entry_stack_tail_ok &&
              atoi.abi.entry_stack_tail_target == 0x00401008u,
          "entry-stack tail: _atoi shape sets the intact-entry-stack fact");
    {
        const BodyTailTarget choice = choose_tail_target(
            atoi.abi, std::span<const guest_ea>(entries.data(), entries.size()),
            kFunctionEa);
        check(choice.inherit && choice.entry_stack &&
                  choice.target_ea == 0x00401008u,
              "entry-stack tail: _atoi shape selects the entry-stack merge");
        const BodyAbiResolution caller_own = resolve_auto(atoi.abi);
        check(caller_own.generated && !caller_own.manual &&
                  caller_own.stack_offsets.empty() && caller_own.no_ret &&
                  !caller_own.ecx && !caller_own.edx &&
                  caller_own.cleanup == CleanupOwner::Caller,
              "entry-stack tail: caller own resolution has no stack args");
        const BodyAbiResolution merged = complete_tail_stack_abi(
            caller_own, make_target(false, CleanupOwner::Callee, 4),
            0x00401008u, &atoi.abi);
        check(merged.generated && merged.inherited &&
                  merged.inherited_from == 0x00401008u &&
                  merged.stack_offsets.size() == 1 &&
                  merged.stack_offsets[0] == 0 &&
                  merged.stack_params.size() == 1 &&
                  merged.stack_params[0].width_bits == 32 &&
                  merged.cleanup == CleanupOwner::Callee &&
                  merged.ret_imm_bytes == 4 && merged.ret_imm_unique &&
                  !merged.no_ret && !merged.ecx && !merged.edx &&
                  merged.return_kind == ReturnKind::U32 &&
                  merged.return_source == ReturnSource::Inferred &&
                  !merged.return_unconfirmed,
              "entry-stack tail: merge adopts target stack args/cleanup/return");
        const BodyAbiResolution merged_caller_clean = complete_tail_stack_abi(
            caller_own, make_target(false, CleanupOwner::Caller, 0),
            0x00401008u, &atoi.abi);
        check(merged_caller_clean.generated &&
                  merged_caller_clean.cleanup == CleanupOwner::Caller &&
                  merged_caller_clean.ret_imm_bytes == 0 &&
                  merged_caller_clean.stack_offsets.size() == 1,
              "entry-stack tail: merge keeps a Caller/0 target cleanup");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", merged, atoi.abi);
        check(skeleton.find("arg0") != std::string::npos &&
                  skeleton.find("ecx_arg") == std::string::npos,
              "entry-stack tail: merged skeleton declares arg0 only");
    }

    // 1b) Target address_taken is a target-body observation (`lea [ebp+8]`
    // in the target), not a caller-own fact. Adopting target.stack_params in
    // the complete merge clears it on the copy and leaves the target intact.
    {
        const BodyAbiResolution caller_own = resolve_auto(atoi.abi);
        BodyAbiResolution target_addr =
            make_target(false, CleanupOwner::Caller, 0);
        target_addr.stack_params[0].address_taken = true;
        const BodyAbiResolution merged_addr = complete_tail_stack_abi(
            caller_own, target_addr, 0x00401008u, &atoi.abi);
        check(merged_addr.generated && merged_addr.stack_params.size() == 1 &&
                  !merged_addr.stack_params[0].address_taken,
              "entry-stack tail: merge clears inherited target address_taken");
        check(target_addr.stack_params[0].address_taken,
              "entry-stack tail: merge leaves target address_taken intact");
    }

    // 2) Register inputs: an empty thunk must pass through target ECX (union),
    // a caller that reads ECX already keeps its body source, and a caller body
    // that fully defines ECX does not need the input.
    {
        const BodyAbiResolution caller_own = resolve_auto(atoi.abi);
        const BodyAbiResolution merged = complete_tail_stack_abi(
            caller_own, make_target(true, CleanupOwner::Caller, 0),
            0x00401008u, &atoi.abi);
        check(merged.generated && merged.ecx &&
                  merged.ecx_source == BodyRegSource::Inherited &&
                  merged.stack_offsets.size() == 1,
              "entry-stack tail: empty thunk passes target ECX through (union)");
        BodyAbiResolution other_target =
            make_target(false, CleanupOwner::Caller, 0);
        other_target.eax = true;
        other_target.edx = true;
        other_target.ebx = true;
        other_target.esi = true;
        other_target.edi = true;
        const BodyAbiResolution other_merged = complete_tail_stack_abi(
            caller_own, other_target, 0x00401008u, &atoi.abi);
        check(other_merged.generated && other_merged.eax &&
                  other_merged.edx && other_merged.edx_source ==
                                         BodyRegSource::Inherited &&
                  other_merged.ebx && other_merged.esi &&
                  other_merged.edi && !other_merged.ecx,
              "entry-stack tail: other target register inputs are unioned too");
        const BodyFunctionScan ecx_scan = scan_bytes(append_jmp(
            bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x41, 0x5D}),
            0x00401008u));
        check(ecx_scan.abi.frame == BodyFrameKind::StandardEbp &&
                  ecx_scan.abi.ecx_param &&
                  ecx_scan.abi.entry_stack_tail_ok &&
                  ecx_scan.abi.entry_stack_tail_target == 0x00401008u,
              "entry-stack tail: ECX-using frame keeps the fact");
        const BodyAbiResolution ecx_own = resolve_auto(ecx_scan.abi);
        check(ecx_own.generated && ecx_own.ecx &&
                  ecx_own.ecx_source == BodyRegSource::Body,
              "entry-stack tail: ECX-using caller resolves ECX from the body");
        const BodyAbiResolution ecx_merged = complete_tail_stack_abi(
            ecx_own, make_target(false, CleanupOwner::Caller, 0),
            0x00401008u, &ecx_scan.abi);
        check(ecx_merged.generated && ecx_merged.ecx &&
                  ecx_merged.ecx_source == BodyRegSource::Body &&
                  ecx_merged.stack_offsets.size() == 1,
              "entry-stack tail: target ECX=false does not drop caller ECX");
        // Pure full-32-bit body definition (`mov ecx, imm32`): caller ECX is
        // not an input, and the target's ECX input must not be added back.
        const BodyFunctionScan ecx_write_scan = scan_bytes(append_jmp(
            bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0xB9, 0x34, 0x12, 0x00,
                      0x00, 0x5D}),
            0x00401008u));
        check(ecx_write_scan.abi.entry_stack_tail_ok &&
                  !ecx_write_scan.abi.ecx_param &&
                  (ecx_write_scan.abi.entry_stack_tail_def_mask &
                   (static_cast<u8>(1u) << 1)) != 0,
              "entry-stack tail: body mov ecx,imm32 sets ECX def mask");
        const BodyAbiResolution ecx_write_own =
            resolve_auto(ecx_write_scan.abi);
        check(ecx_write_own.generated && !ecx_write_own.ecx,
              "entry-stack tail: body-defined ECX is not an input");
        const BodyAbiResolution ecx_write_merged =
            complete_tail_stack_abi(
                ecx_write_own, make_target(true, CleanupOwner::Caller, 0),
                0x00401008u, &ecx_write_scan.abi);
        check(ecx_write_merged.generated && !ecx_write_merged.ecx &&
                  ecx_write_merged.ecx_source == BodyRegSource::None,
              "entry-stack tail: body-defined ECX is not added as target input");
        const BodyAbiResolution ecx_write_unknown =
            complete_tail_stack_abi(
                ecx_write_own, make_target(true, CleanupOwner::Caller, 0),
                0x00401008u, nullptr);
        check(ecx_write_unknown.generated && ecx_write_unknown.ecx &&
                  ecx_write_unknown.ecx_source == BodyRegSource::Inherited,
              "entry-stack tail: unknown caller mask conservatively unions ECX");
    }

    // 3) A body that already reads its own stack arg does not take the empty
    // stack-arg inheritance path; the merge preserves caller slot facts.
    {
        const BodyFunctionScan read_scan = scan_bytes(append_jmp(
            bytes_of({0x55, 0x8B, 0xEC, 0x0F, 0xB6, 0x45, 0x08, 0x5D}),
            0x00401008u));
        check(read_scan.abi.frame == BodyFrameKind::StandardEbp &&
                  read_scan.abi.stack_args.size() == 1 &&
                  read_scan.abi.stack_args[0].width_bits == 8 &&
                  !read_scan.abi.entry_stack_tail_ok,
              "entry-stack tail: body [ebp+8] read is not an empty-frame thunk");
        const BodyTailTarget choice = choose_tail_target(
            read_scan.abi,
            std::span<const guest_ea>(entries.data(), entries.size()),
            kFunctionEa);
        check(!choice.inherit,
              "entry-stack tail: body [ebp+8] read does not inherit");
        const BodyAbiResolution own = resolve_auto(read_scan.abi);
        check(own.generated && own.stack_params.size() == 1 &&
                  own.stack_params[0].width_bits == 8 &&
                  own.stack_params[0].read,
              "entry-stack tail: own [ebp+8] slot resolves read/8-bit");
        const BodyAbiResolution merged = complete_tail_stack_abi(
            own, make_target(false, CleanupOwner::Caller, 0), 0x00401008u,
            &read_scan.abi);
        check(merged.generated &&
                  merged.stack_params.size() == 1 &&
                  merged.stack_params[0].width_bits == 8 &&
                  merged.stack_params[0].read &&
                  !merged.stack_params[0].write &&
                  !merged.stack_params[0].address_taken,
              "entry-stack tail: merge preserves caller slot read/width facts");
        const BodyFunctionScan lea_scan = scan_bytes(append_jmp(
            bytes_of({0x55, 0x8B, 0xEC, 0x8D, 0x45, 0x08, 0x5D}),
            0x00401008u));
        check(lea_scan.abi.stack_args.size() == 1 &&
                  lea_scan.abi.stack_args[0].address_taken &&
                  !lea_scan.abi.entry_stack_tail_ok,
              "entry-stack tail: lea [ebp+8] is address-taken and excluded");
        const BodyAbiResolution lea_own = resolve_auto(lea_scan.abi);
        const BodyAbiResolution lea_merged = complete_tail_stack_abi(
            lea_own, make_target(false, CleanupOwner::Caller, 0),
            0x00401008u, &lea_scan.abi);
        check(lea_merged.generated && lea_merged.stack_params.size() == 1 &&
                  lea_merged.stack_params[0].address_taken,
              "entry-stack tail: merge preserves caller address_taken");
    }

    // 4) Fail-closed negative shapes: the fact must stay false.
    {
        const auto expect_no_fact = [&](const std::vector<u8>& code,
                                        const char* label) {
            const BodyFunctionScan scan = scan_bytes(code);
            check(scan.abi.frame == BodyFrameKind::StandardEbp,
                  std::string("entry-stack tail neg: StandardEbp frame ") +
                      label);
            check(!scan.abi.entry_stack_tail_ok &&
                      scan.abi.entry_stack_tail_target == 0,
                  std::string("entry-stack tail neg: ") + label);
        };
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08,
                          0x5D}),
                0x00402000u),
            "sub esp,8 not restored");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x50, 0x5D}),
                0x00402000u),
            "unpaired push eax");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x50, 0x83, 0xEC,
                          0x04, 0x5D}),
                0x00402000u),
            "push eax; sub esp,4; pop ebp (ESP sign)");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8D, 0x45, 0x08,
                          0x5D}),
                0x00402000u),
            "lea eax,[ebp+8] address-taken arg");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x83, 0x6C, 0x24,
                          0x04, 0x18, 0x5D}),
                0x00402000u),
            "[esp+4] memory write in StandardEbp");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8D, 0x44, 0x24,
                          0x04, 0x5D}),
                0x00402000u),
            "lea [esp+4] memory access in StandardEbp");
        expect_no_fact(
            bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D, 0xFF, 0xE0}),
            "indirect jmp eax");
        expect_no_fact(
            append_jmp(
                bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x6A, 0x2A, 0x5D}),
                0x00402000u),
            "push 0x2a; jmp (K>0)");
        std::vector<u8> two_targets =
            bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x85, 0xC0, 0x74, 0x05});
        two_targets = append_jmp(two_targets, 0x00402000u);
        two_targets = append_jmp(two_targets, 0x00402004u);
        expect_no_fact(two_targets, "two external direct jmp targets");
        BodyAbiFacts copied = atoi.abi;
        copied.frame = BodyFrameKind::EhPartial;
        check(!choose_tail_target(
                   copied,
                   std::span<const guest_ea>(entries.data(), entries.size()),
                   kFunctionEa)
                   .inherit,
              "entry-stack tail neg: EhPartial frame does not inherit");
        copied = atoi.abi;
        copied.has_indirect_jump = true;
        check(!choose_tail_target(
                   copied,
                   std::span<const guest_ea>(entries.data(), entries.size()),
                   kFunctionEa)
                   .inherit,
              "entry-stack tail neg: has_indirect_jump does not inherit");
        // ESP sign convention: `sub esp,N; add esp,N` returns to the entry
        // ESP and keeps the fact; the old inverted `plain_sub_add_esp` sign
        // would incorrectly accept the unbalanced push/sub/pop sequence above.
        const BodyFunctionScan balanced = scan_bytes(append_jmp(
            bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x83,
                      0xC4, 0x08, 0x5D}),
            0x00402000u));
        check(balanced.abi.frame == BodyFrameKind::StandardEbp &&
                  balanced.abi.entry_stack_tail_ok &&
                  balanced.abi.entry_stack_tail_target == 0x00402000u,
              "entry-stack tail: sub esp,N; add esp,N cancels to entry ESP");
    }

    // 5) Merge fail-closed negatives (target reliability, cleanup and return
    // conflicts, mismatched caller slot lists).
    {
        const BodyAbiResolution caller_own = resolve_auto(atoi.abi);
        const BodyAbiResolution good =
            make_target(false, CleanupOwner::Caller, 0);
        BodyAbiResolution target = good;
        target.varargs_min_fixed_slots = 1;
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: target varargs rejects merge");
        target = good;
        target.width_unconfirmed = true;
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: target width_unconfirmed rejects merge");
        target = good;
        target.type_unconfirmed = true;
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: target type_unconfirmed rejects merge");
        target = good;
        target.unknown_reasons = "regs_unconfirmed";
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: blocking target unknown rejects merge");
        target = good;
        target.unknown_reasons = "caller_conflict_ecx";
        check(complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                      &atoi.abi)
                  .generated,
              "entry-stack tail: allowlisted target unknown still merges");
        target = good;
        target.stack_offsets = {0, 8};
        BodyStackArg sparse;
        sparse.stack_off = 8;
        sparse.width_bits = 32;
        target.stack_params.push_back(sparse);
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: sparse target rejects merge");
        target = good;
        target.stack_params[0].width_unconfirmed = true;
        check(!complete_tail_stack_abi(caller_own, target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: unconfirmed target slot rejects merge");

        // A caller with its own ret must have matching cleanup/ret_imm.
        // Replace the tail with a normal ret after the body read.
        const BodyFunctionScan ret_body = scan_bytes(bytes_of(
            {0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3}));
        const BodyAbiResolution ret_own = resolve_auto(ret_body.abi);
        check(ret_own.generated && !ret_own.no_ret &&
                  ret_own.cleanup == CleanupOwner::Caller &&
                  ret_own.ret_imm_bytes == 0 &&
                  ret_own.stack_offsets.size() == 1 &&
                  ret_own.stack_offsets[0] == 0,
              "entry-stack tail: caller with its own ret resolves Caller/0");
        check(complete_tail_stack_abi(
                  ret_own, make_target(false, CleanupOwner::Caller, 0),
                  0x00401008u, &ret_body.abi)
                  .generated,
              "entry-stack tail: matching own-ret cleanup merges");
        check(!complete_tail_stack_abi(
                   ret_own, make_target(false, CleanupOwner::Callee, 4),
                   0x00401008u, &ret_body.abi)
                   .generated,
              "entry-stack tail neg: own-ret cleanup conflict rejects merge");
        BodyAbiResolution no_ret_target =
            make_target(false, CleanupOwner::Callee, 4);
        no_ret_target.no_ret = true;
        check(!complete_tail_stack_abi(ret_own, no_ret_target,
                                       0x00401008u, &ret_body.abi)
                   .generated,
              "entry-stack tail neg: target no_ret cleanup conflict rejects merge");
        BodyAbiResolution count_target = good;
        BodyStackArg second;
        second.stack_off = 4;
        second.width_bits = 32;
        count_target.stack_offsets.push_back(4);
        count_target.stack_params.push_back(second);
        check(!complete_tail_stack_abi(ret_own, count_target, 0x00401008u,
                                       &ret_body.abi)
                   .generated,
              "entry-stack tail neg: caller slot count mismatch rejects merge");
        BodyAbiResolution kind_target = good;
        kind_target.return_kind = ReturnKind::Double;
        kind_target.return_source = ReturnSource::Manual;
        BodyAbiResolution kind_own = caller_own;
        kind_own.return_kind = ReturnKind::U32;
        kind_own.return_source = ReturnSource::Inferred;
        kind_own.return_unconfirmed = false;
        check(!complete_tail_stack_abi(kind_own, kind_target, 0x00401008u,
                                       &atoi.abi)
                   .generated,
              "entry-stack tail neg: return kind conflict rejects merge");
    }
}

// 7c) A collapsed owner's entry range may be preceded by a lower chunk range;
// the entry must still be decoded first and every owner range must contribute.
void guard_multi_range_owner() {
    std::vector<u8> bytes(0x0B, 0x90);
    // lower chunk: xor ebx,ebx (2 bytes)
    bytes[0] = 0x31;
    bytes[1] = 0xDB;
    // entry range at 0x401008: mov eax,ecx; ret (3 bytes)
    bytes[8] = 0x8B;
    bytes[9] = 0xC1;
    bytes[10] = 0xC3;
    CodeRange entry_range;
    entry_range.begin = 0x00401008u;
    entry_range.end = 0x0040100Bu;
    entry_range.module = 1;
    entry_range.role = RangeRole::NormalBody;
    CodeRange chunk_range;
    chunk_range.begin = 0x00401000u;
    chunk_range.end = 0x00401002u;
    chunk_range.module = 1;
    chunk_range.role = RangeRole::NormalBody;
    const std::vector<CodeRange> ranges = {entry_range, chunk_range};
    const BodyFunctionScan scan = scan_custom(
        0x00401008u, 0x00401000u, bytes, ranges);
    check(scan.abi.frame == BodyFrameKind::Frameless &&
              scan.abi.decoded_insns == 3 &&
              scan.abi.ecx_param && !scan.abi.other_reg_param,
          "owner ranges: entry range first + lower chunk both decoded");
    const BodyAbiResolution r = resolve_auto(scan.abi);
    check(r.generated && r.ecx, "owner ranges: collapsed+chunk owner generates");
}

// 8) Other register parameters and incomplete extents fail closed.
void guard_other_unsupported_shapes() {
    const BodyFunctionScan other = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0xC3, 0x5D, 0xC3}));
    check(other.abi.other_reg_param &&
              (other.abi.other_reg_mask & static_cast<u8>(1u << 3)) != 0,
          "other regs: EBX read-before-write is flagged");
    {
        const BodyAbiResolution r = resolve_auto(other.abi);
        check(r.generated && r.unsupported_reason.empty() &&
                  r.ebx && !r.esi && !r.edi &&
                  !r.ecx && !r.edx && !r.eax,
              "other regs: EBX read-before-write resolves to an ebx parameter");
    }
    {
        const BodyFunctionScan all = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0xC3, 0x8B, 0xC6, 0x8B, 0xC7, 0x5D,
             0xC3}));
        check(all.abi.other_reg_mask ==
                  static_cast<u8>((1u << 3) | (1u << 6) | (1u << 7)),
              "other regs: EBX+ESI+EDI live-in mask is complete");
        const BodyAbiResolution r = resolve_auto(all.abi);
        check(r.generated && r.unsupported_reason.empty() &&
                  r.ebx && r.esi && r.edi &&
                  r.unknown_reasons.empty() && !r.width_unconfirmed &&
                  !r.type_unconfirmed,
              "other regs: EBX+ESI+EDI auto-resolve without unknown markers");
        const std::string skeleton = render_body_skeleton_definition(
            kFunctionEa, "sub_401000", r, all.abi);
        check(skeleton.find("std::uint32_t ebx_arg") != std::string::npos &&
                  skeleton.find("std::uint32_t esi_arg") != std::string::npos &&
                  skeleton.find("std::uint32_t edi_arg") != std::string::npos &&
                  skeleton.find("ebx_arg=EBX(source=body)") !=
                      std::string::npos &&
                  skeleton.find("other_reg") == std::string::npos,
              "other regs: skeleton renders confirmed body EBX/ESI/EDI parameters");
    }

    const BodyFunctionScan body = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    {
        BodyRegCompletion completion;
        const BodyAbiResolution incomplete = resolve_body_abi(
            body.abi, completion, nullptr, true, false);
        check(incomplete.generated &&
                  incomplete.unknown_reasons.find("extent_incomplete") !=
                      std::string::npos,
              "extent: incomplete std body generates with extent_incomplete marker");
    }
    {
        BodyAbiFacts broken = body.abi;
        broken.unsupported_control_flow_count = 1;
        BodyRegCompletion completion;
        const BodyAbiResolution cf = resolve_body_abi(
            broken, completion, nullptr, true, false);
        check(!cf.generated &&
                  cf.unsupported_reason == "unsupported_control_flow",
              "extent: unsupported control flow reason");
    }
}

// 10c) Plan A: a manual group carrying old UNKNOWN markers is rechecked
// against the current body facts. Only a fully confirmed auto resolution
// replaces the stale manual shape (registers/stack/cleanup) and clears the
// UNKNOWN markers; explicit manual return semantics, manual-only EAX/ST0
// inputs, and downstream VARARGS/tail stacking stay intact. Any unconfirmed
// auto fact (wide FP, extent_incomplete, control flow) keeps the old manual
// fields and UNKNOWN markers untouched.
void guard_manual_unknown_reconfirmed() {
    // Explicit manual RET kinds survive the adoption of a confirmed auto shape.
    for (const auto& entry :
         {std::pair<const char*, ReturnKind>{"u64", ReturnKind::U64},
          std::pair<const char*, ReturnKind>{"double", ReturnKind::Double},
          std::pair<const char*, ReturnKind>{"void", ReturnKind::Void}}) {
        const std::string text =
            "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "UNKNOWN\tg\tregs_unconfirmed\n"
            "RET\tg\t" +
            std::string(entry.first) +
            "\n"
            "MEMBER\tg\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: RET TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        check(sig != nullptr, "manual recheck: RET member signature found");
        if (sig == nullptr) continue;
        const BodyFunctionScan body = scan_bytes(bytes_of({0xC3}));
        const BodyAbiResolution auto_res = resolve_auto(body.abi);
        check(auto_res.generated && !auto_res.manual &&
                  auto_res.unsupported_reason.empty() &&
                  auto_res.unknown_reasons.empty() &&
                  !auto_res.width_unconfirmed && !auto_res.type_unconfirmed,
              "manual recheck: synthetic ret body auto-confirms");
        BodyRegCompletion completion;
        const BodyAbiResolution resolved = resolve_body_abi(
            body.abi, completion, sig, true, true);
        check(resolved.generated && resolved.manual &&
                  resolved.unknown_reasons.empty() &&
                  resolved.return_kind == entry.second &&
                  resolved.return_source == ReturnSource::Manual &&
                  !resolved.return_unconfirmed,
              "manual recheck: explicit manual RET kind survives UNKNOWN clear");
    }

    // Stale manual shape fields must be replaced, not just the UNKNOWN token:
    // GROUP says ECX+EDX, stack {0}, Callee/ret 4, while the confirmed body is
    // `mov eax,1; ret` (no register params, no stack, Caller/ret 0). Manual
    // EAX/ST0 inputs and the manual RET U64 remain explicit.
    {
        const std::string text =
            "GROUP\trechecked_ret\t1\t1\t0\tCallee\t4\ttrue\tg\n"
            "REGS\trechecked_ret\teax,st0\n"
            "UNKNOWN\trechecked_ret\tregs_unconfirmed,type_unconfirmed\n"
            "RET\trechecked_ret\tu64\n"
            "MEMBER\trechecked_ret\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: stale-shape TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        check(sig != nullptr && sig->ecx && sig->edx && sig->eax &&
                  sig->st0 && sig->st0_inputs == 1 &&
                  sig->stack_offsets.size() == 1 &&
                  sig->unknown_reasons == "regs_unconfirmed,type_unconfirmed",
              "manual recheck: stale manual signature carries the old facts");
        if (sig != nullptr) {
            const BodyFunctionScan body = scan_bytes(bytes_of(
                {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D,
                 0xC3}));
            const BodyAbiResolution auto_res = resolve_auto(body.abi);
            check(auto_res.generated && !auto_res.manual && !auto_res.ecx &&
                      !auto_res.edx && auto_res.stack_offsets.empty() &&
                      auto_res.cleanup == CleanupOwner::Caller &&
                      auto_res.ret_imm_bytes == 0,
                  "manual recheck: confirmed body differs from the stale shape");
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, sig, true, true);
            check(resolved.generated && resolved.manual &&
                      resolved.manual_group == "rechecked_ret" &&
                      !resolved.ecx && !resolved.edx &&
                      !resolved.ebx && !resolved.esi && !resolved.edi &&
                      resolved.stack_offsets.empty() &&
                      resolved.stack_params.empty() &&
                      resolved.cleanup == CleanupOwner::Caller &&
                      resolved.ret_imm_bytes == 0 &&
                      resolved.ret_imm_unique && !resolved.no_ret &&
                      resolved.eax && resolved.st0 &&
                      resolved.st0_inputs == 1 &&
                      resolved.return_kind == ReturnKind::U64 &&
                      resolved.return_source == ReturnSource::Manual &&
                      !resolved.return_unconfirmed &&
                      resolved.unknown_reasons.empty() &&
                      !resolved.width_unconfirmed &&
                      !resolved.type_unconfirmed,
                  "manual recheck: stale shape adopts auto facts, clears "
                  "UNKNOWN, and keeps explicit EAX/ST0/RET U64");
            const std::string skeleton = render_body_skeleton_definition(
                kFunctionEa, "sub_401000", resolved, body.abi);
            check(skeleton.find("manual_group=rechecked_ret") !=
                      std::string::npos &&
                      skeleton.find("std::uint32_t eax_arg") !=
                          std::string::npos &&
                      skeleton.find("double st0_arg") != std::string::npos &&
                      skeleton.find("ecx_arg") == std::string::npos &&
                      skeleton.find("edx_arg") == std::string::npos &&
                      skeleton.find("arg0") == std::string::npos &&
                      skeleton.find("unknown=none") != std::string::npos,
                  "manual recheck: skeleton renders only the reconciled shape");
        }
    }

    // Auto not fully confirmed (80-bit FP stack arg -> width/type
    // unconfirmed):
    // keep the old manual fields and UNKNOWN markers untouched.
    {
        const std::string text =
            "GROUP\tstale_wide\t1\t0\t0\tCallee\t4\ttrue\tg\n"
            "UNKNOWN\tstale_wide\ttype_unconfirmed,regs_unconfirmed\n"
            "MEMBER\tstale_wide\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: unconfirmed-auto TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        const BodyFunctionScan body = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDB, 0x6D, 0x08, 0x5D, 0xC3}));
        const BodyAbiResolution auto_res = resolve_auto(body.abi);
        check(auto_res.generated && !auto_res.manual &&
                  (auto_res.width_unconfirmed || auto_res.type_unconfirmed),
              "manual recheck: 80-bit FP body auto result is unconfirmed");
        if (sig != nullptr) {
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, sig, true, true);
            check(resolved.generated && resolved.manual &&
                      resolved.manual_group == "stale_wide" &&
                      resolved.ecx && !resolved.edx &&
                      resolved.stack_offsets.size() == 1 &&
                      resolved.stack_offsets[0] == 0 &&
                      resolved.cleanup == CleanupOwner::Callee &&
                      resolved.ret_imm_bytes == 4 &&
                      resolved.unknown_reasons ==
                          "type_unconfirmed,regs_unconfirmed" &&
                      resolved.width_unconfirmed &&
                      resolved.type_unconfirmed,
                  "manual recheck: unconfirmed auto keeps old manual shape and UNKNOWN");
        }
    }

    // A void function that does not write EAX before `ret` must not
    // misidentify `eax_param = true` during `regs_unconfirmed` recheck.
    {
        const std::string text =
            "GROUP\tvoid_ret\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "UNKNOWN\tvoid_ret\tregs_unconfirmed\n"
            "MEMBER\tvoid_ret\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: void_ret TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401000u);
        const auto body = scan_bytes(
            {0x55, 0x89, 0xE5, 0x5D, 0xC3}, 0x00401000u);
        check(!body.abi.eax_param,
              "manual recheck: void ret does not set eax_param");
        if (sig != nullptr) {
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, sig, true, true);
            check(resolved.generated && resolved.manual &&
                      !resolved.eax &&
                      resolved.unknown_reasons.empty(),
                  "manual recheck: void ret clears regs_unconfirmed without eax");
        }
    }

    // Auto unfinished because extent_complete is false: keep manual UNKNOWN.
    {
        const std::string text =
            "GROUP\tstale_extent\t1\t0\t0\tCallee\t4\ttrue\tg\n"
            "UNKNOWN\tstale_extent\textent_incomplete\n"
            "MEMBER\tstale_extent\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: extent TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        const BodyFunctionScan body = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
        const BodyAbiResolution auto_res =
            resolve_body_abi(body.abi, BodyRegCompletion{}, nullptr, true,
                             false);
        check(auto_res.generated &&
                  auto_res.unknown_reasons.find("extent_incomplete") !=
                      std::string::npos,
              "manual recheck: incomplete extent marks the auto result unknown");
        if (sig != nullptr) {
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, sig, true, false);
            check(resolved.generated && resolved.manual &&
                      resolved.ecx &&
                      resolved.stack_offsets.size() == 1 &&
                      resolved.cleanup == CleanupOwner::Callee &&
                      resolved.ret_imm_bytes == 4 &&
                      resolved.unknown_reasons == "extent_incomplete",
                  "manual recheck: extent_incomplete keeps the manual shape");
        }
    }

    // Decode/control-flow failure keeps the manual UNKNOWN unchanged.
    {
        const std::string text =
            "GROUP\tstale_cf\t1\t0\t-\tCaller\t0\ttrue\tg\n"
            "UNKNOWN\tstale_cf\tcontrol_flow_unknown\n"
            "MEMBER\tstale_cf\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual recheck: control-flow TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        BodyAbiFacts body = scan_bytes(bytes_of({0xC3})).abi;
        body.unsupported_control_flow_count = 1;
        const BodyAbiResolution auto_res = resolve_auto(body);
        check(!auto_res.generated &&
                  auto_res.unsupported_reason == "unsupported_control_flow",
              "manual recheck: control-flow body auto result is unsupported");
        if (sig != nullptr) {
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body, completion, sig, true, true);
            check(resolved.generated && resolved.manual &&
                      resolved.ecx && resolved.stack_offsets.empty() &&
                      resolved.cleanup == CleanupOwner::Caller &&
                      resolved.unknown_reasons == "control_flow_unknown",
                  "manual recheck: control-flow failure keeps the manual shape");
        }
    }

    // A reconciled manual group still stacks with downstream VARARGS and tail
    // inheritance: the stale manual {0} slot list is replaced by the body's
    // four confirmed slots, so min_fixed_slots=3 validates.
    {
        const BodyFunctionScan body = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x03, 0x45, 0x0C, 0x03,
             0x45, 0x10, 0x8D, 0x4D, 0x14, 0x5D, 0xC3}));
        ManualAbiSignature sig;
        sig.group = "va_recheck";
        sig.stack_offsets.push_back(0);
        sig.cleanup = CleanupOwner::Caller;
        sig.return_unconfirmed = true;
        sig.unknown_reasons = "regs_unconfirmed";
        BodyRegCompletion completion;
        const BodyAbiResolution resolved =
            resolve_body_abi(body.abi, completion, &sig, true, true);
        check(resolved.generated && resolved.manual &&
                  resolved.stack_offsets.size() == 4 &&
                  resolved.stack_params.size() == 4 &&
                  resolved.cleanup == CleanupOwner::Caller &&
                  resolved.ret_imm_bytes == 0 &&
                  resolved.unknown_reasons.empty(),
              "manual recheck: VARARGS body adopts the confirmed four slots");
        std::string why;
        check(validate_varargs_min_fixed(resolved, 3, &why),
              "manual recheck: VARARGS min_fixed=3 validates after reconciliation",
              why.c_str());
        BodyAbiResolution annotated = resolved;
        annotated.varargs_min_fixed_slots = 3;
        const BodyAbiResolution inherited =
            inherit_tail_abi(annotated, 0x00401008u);
        check(inherited.varargs_min_fixed_slots == 3 &&
                  inherited.stack_params.size() == 4,
              "manual recheck: VARARGS annotation survives tail inheritance");
    }
}

// 9) Return-kind ABI facts (stage 0 + stage 1): legacy TSV compatibility,
// RET/RETEA parsing and precedence, fail-closed invalid kinds, propagation
// through resolve/inherit, and the pure infer_return_kind truth table.
void guard_return_kind_abi() {
    // Old TSV records have no RET/RETEA: Unknown/Unconfirmed defaults must be
    // kept while the legacy return_unconfirmed column still parses verbatim.
    const std::string legacy =
        "GROUP\tlegacy\t1\t0\t4\tCallee\t4\tfalse\tlegacy note\n"
        "MEMBER\tlegacy\t0x00401100\n"
        "GROUP\tlegacy_unknown\t0\t0\t-\tCaller\t0\ttrue\told unknown\n"
        "REGS\tlegacy\teax\n"
        "UNKNOWN\tlegacy\tregs_unconfirmed\n"
        "MEMBER\tlegacy_unknown\t0x00401110\n";
    ManualAbiOverride legacy_overrides;
    std::string error;
    check(parse_manual_overrides(legacy, &legacy_overrides, &error),
          "return TSV: legacy records still parse", error.c_str());
    {
        std::string group;
        const ManualAbiSignature* sig =
            find_manual_signature(legacy_overrides, 0x00401100u, &group);
        check(sig != nullptr && group == "legacy" && sig->ecx &&
                  sig->stack_offsets.size() == 1 &&
                  sig->stack_offsets[0] == 4 &&
                  sig->cleanup == CleanupOwner::Callee &&
                  sig->ret_imm_bytes == 4 && !sig->return_unconfirmed &&
                  sig->return_kind == ReturnKind::Unknown &&
                  sig->return_source == ReturnSource::Unconfirmed,
              "return TSV: legacy GROUP without RET keeps Unknown/Unconfirmed");
    }
    {
        const ManualAbiSignature* sig = find_manual_signature(
            legacy_overrides, 0x00401110u, nullptr);
        check(sig != nullptr && sig->return_unconfirmed &&
                  sig->return_kind == ReturnKind::Unknown &&
                  sig->return_source == ReturnSource::Unconfirmed,
              "return TSV: legacy unconfirmed group stays Unknown/Unconfirmed");
    }

    const std::string text =
        "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
        "GROUP\th\t0\t0\t-\tCaller\t0\ttrue\th\n"
        "GROUP\tk\t0\t0\t-\tCaller\t0\ttrue\tk\n"
        "MEMBER\tg\t0x00401200\n"
        "MEMBER\tg\t0x00401210\n"
        "MEMBER\th\t0x00401220\n"
        "MEMBER\tk\t0x00401230\n"
        "MEMBER\tk\t0x00401240\n"
        "RET\tg\tu32\tgroup note\n"
        "RET\th\tx87\n"
        "RET\tk\tu32\n"
        "RETEA\t0x00401210\tdouble\tea note\n"
        "RETEA\t0x00401230\tunknown\n";
    ManualAbiOverride overrides;
    error.clear();
    check(parse_manual_overrides(text, &overrides, &error),
          "return TSV: RET/RETEA records parse", error.c_str());
    {
        std::string group;
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401200u, &group);
        check(sig != nullptr && group == "g" &&
                  sig->return_kind == ReturnKind::U32 &&
                  sig->return_source == ReturnSource::Manual &&
                  !sig->return_unconfirmed,
              "return TSV: group RET applies to other members");
    }
    {
        std::string group;
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401210u, &group);
        check(sig != nullptr && group == "g" &&
                  sig->return_kind == ReturnKind::Double &&
                  sig->return_source == ReturnSource::Manual &&
                  !sig->return_unconfirmed,
              "return TSV: RETEA wins over group RET for one EA");
        const ManualAbiSignature* group_sig =
            find_manual_signature(overrides, 0x00401200u, nullptr);
        check(group_sig != nullptr &&
                  group_sig->return_kind == ReturnKind::U32,
              "return TSV: RETEA does not mutate the group signature");
    }
    {
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401220u, nullptr);
        check(sig != nullptr && sig->return_kind == ReturnKind::Double &&
                  sig->return_source == ReturnSource::Manual &&
                  !sig->return_unconfirmed,
              "return TSV: x87 kind normalizes to Double/Manual");
    }
    {
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401230u, nullptr);
        check(sig != nullptr && sig->return_kind == ReturnKind::Unknown &&
                  sig->return_source == ReturnSource::Unconfirmed &&
                  sig->return_unconfirmed,
              "return TSV: RETEA unknown cancels group RET fail-closed");
        const ManualAbiSignature* other =
            find_manual_signature(overrides, 0x00401240u, nullptr);
        check(other != nullptr && other->return_kind == ReturnKind::U32 &&
                  other->return_source == ReturnSource::Manual &&
                  !other->return_unconfirmed,
              "return TSV: group RET still applies to other EA members");
    }

    // Invalid kinds must be rejected, never silently coerced.
    for (const char* bad_kind : {"float", "f64", "x86", "u128", "maybe"}) {
        const std::string bad =
            std::string("GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
                        "MEMBER\tg\t0x00401200\n"
                        "RET\tg\t") +
            bad_kind + "\n";
        ManualAbiOverride bad_overrides;
        std::string bad_error;
        check(!parse_manual_overrides(bad, &bad_overrides, &bad_error) &&
                  bad_error.find("return kind") != std::string::npos,
              std::string("return TSV: invalid RET kind rejected: ") +
                  bad_kind);
        const std::string bad_ea =
            std::string("GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
                        "MEMBER\tg\t0x00401200\n"
                        "RETEA\t0x00401200\t") +
            bad_kind + "\n";
        ManualAbiOverride bad_ea_overrides;
        std::string bad_ea_error;
        check(!parse_manual_overrides(bad_ea, &bad_ea_overrides,
                                      &bad_ea_error) &&
                  bad_ea_error.find("return kind") != std::string::npos,
              std::string("return TSV: invalid RETEA kind rejected: ") +
                  bad_kind);
    }
    {
        const std::string orphan =
            "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "MEMBER\tg\t0x00401200\n"
            "RETEA\t0x00401210\tu32\n";
        ManualAbiOverride orphan_overrides;
        std::string orphan_error;
        check(!parse_manual_overrides(orphan, &orphan_overrides,
                                      &orphan_error),
              "return TSV: RETEA on a non-member EA fails closed");
    }

    // resolve_body_abi propagates a manual return kind/source; auto resolution
    // keeps the fail-closed defaults. inherit_tail_abi must not reset the
    // target's confirmed return back to unconfirmed.
    const BodyFunctionScan plain = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}));
    {
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401200u, nullptr);
        BodyRegCompletion completion;
        const BodyAbiResolution resolved = resolve_body_abi(
            plain.abi, completion, sig, true, true);
        check(resolved.generated && resolved.manual &&
                  resolved.return_kind == ReturnKind::U32 &&
                  resolved.return_source == ReturnSource::Manual &&
                  !resolved.return_unconfirmed,
              "return resolve: manual RET kind/source/unconfirmed propagated");
        const BodyAbiResolution inherited =
            inherit_tail_abi(resolved, 0x00401008u);
        check(inherited.generated && inherited.inherited &&
                  !inherited.manual &&
                  inherited.return_kind == ReturnKind::U32 &&
                  inherited.return_source == ReturnSource::Manual &&
                  !inherited.return_unconfirmed,
              "return inherit: tail keeps confirmed return without reset");
    }
    {
        BodyRegCompletion completion;
        const BodyAbiResolution resolved = resolve_body_abi(
            plain.abi, completion, nullptr, true, true);
        check(resolved.generated && !resolved.manual &&
                  resolved.return_kind == ReturnKind::Unknown &&
                  resolved.return_source == ReturnSource::Unconfirmed &&
                  resolved.return_unconfirmed,
              "return resolve: auto body defaults Unknown/Unconfirmed");
        const BodyAbiResolution inherited =
            inherit_tail_abi(resolved, 0x00401008u);
        check(inherited.return_kind == ReturnKind::Unknown &&
                  inherited.return_source == ReturnSource::Unconfirmed &&
                  inherited.return_unconfirmed,
              "return inherit: unconfirmed target stays Unknown/Unconfirmed");
    }
    {
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401220u, nullptr);
        BodyRegCompletion completion;
        const BodyAbiResolution resolved = resolve_body_abi(
            plain.abi, completion, sig, true, true);
        check(resolved.return_kind == ReturnKind::Double &&
                  resolved.return_source == ReturnSource::Manual,
              "return resolve: x87 RETEA propagates Double/Manual");
    }

    check(std::string(return_kind_name(ReturnKind::Unknown)) == "unknown" &&
              std::string(return_kind_name(ReturnKind::Void)) == "void" &&
              std::string(return_kind_name(ReturnKind::U32)) == "u32" &&
              std::string(return_kind_name(ReturnKind::U64)) == "u64" &&
              std::string(return_kind_name(ReturnKind::Double)) == "double" &&
              std::string(return_source_name(ReturnSource::Unconfirmed)) ==
                  "unconfirmed" &&
              std::string(return_source_name(ReturnSource::Manual)) ==
                  "manual" &&
              std::string(return_source_name(ReturnSource::Inferred)) ==
                  "inferred",
          "return names: kind/source string helpers");

    const auto expect_infer = [&](const char* label, const ReturnFacts& facts,
                                  const CallerReturnUse& caller,
                                  ReturnKind manual_kind,
                                  ReturnKind want_kind,
                                  ReturnSource want_source) {
        const auto got = infer_return_kind(facts, caller, manual_kind);
        check(got.first == want_kind && got.second == want_source, label);
    };

    // Branch 1: Manual non-Unknown wins even with no usable body facts or
    // inconsistent ret sites; manual Unknown does not short-circuit.
    ReturnFacts none;
    CallerReturnUse no_use;
    expect_infer("infer: manual Void wins unconditionally", none, no_use,
                 ReturnKind::Void, ReturnKind::Void, ReturnSource::Manual);
    ReturnFacts inconsistent;
    inconsistent.has_normal_ret = true;
    inconsistent.ret_sites_consistent = false;
    expect_infer("infer: manual U64 beats inconsistent facts", inconsistent,
                 no_use, ReturnKind::U64, ReturnKind::U64,
                 ReturnSource::Manual);

    // Branch 2: no normal ret, or inconsistent ret sites, fails closed even
    // when other evidence flags are present.
    ReturnFacts no_normal;
    no_normal.eax_must_defined_all_rets = true;
    no_normal.edx_must_defined_all_rets = true;
    no_normal.u64_shape_evidence = true;
    no_normal.has_normal_ret = false;
    no_normal.ret_sites_consistent = true;
    expect_infer("infer: no normal ret fails closed", no_normal, no_use,
                 ReturnKind::Unknown, ReturnKind::Unknown,
                 ReturnSource::Unconfirmed);
    expect_infer("infer: inconsistent ret sites fail closed", inconsistent,
                 no_use, ReturnKind::Unknown, ReturnKind::Unknown,
                 ReturnSource::Unconfirmed);

    // Branch 3: Double requires BOTH callee x87 net depth +1 on all rets and
    // caller ST0 consumption. Single-sided callee x87 must fail closed.
    ReturnFacts x87;
    x87.has_normal_ret = true;
    x87.ret_sites_consistent = true;
    x87.x87_net_depth_all_rets_plus1 = true;
    CallerReturnUse st0_use;
    st0_use.st0_consumed = true;
    expect_infer("infer: x87 callee + caller ST0 -> Double", x87, st0_use,
                 ReturnKind::Unknown, ReturnKind::Double,
                 ReturnSource::Inferred);
    expect_infer("infer: x87 callee without caller ST0 fails closed", x87,
                 no_use, ReturnKind::Unknown, ReturnKind::Unknown,
                 ReturnSource::Unconfirmed);
    ReturnFacts plain_rets;
    plain_rets.has_normal_ret = true;
    plain_rets.ret_sites_consistent = true;
    const auto calls_back =
        infer_return_kind(plain_rets, st0_use, ReturnKind::Unknown);
    check(calls_back.first == ReturnKind::Unknown &&
              calls_back.second == ReturnSource::Unconfirmed,
          "infer: caller ST0 alone without callee x87 fails closed");

    // Branch 4: U64 requires both EAX and EDX must-defined on all rets plus
    // either u64 shape evidence or caller EDX consumption.
    ReturnFacts wide;
    wide.has_normal_ret = true;
    wide.ret_sites_consistent = true;
    wide.eax_must_defined_all_rets = true;
    wide.edx_must_defined_all_rets = true;
    wide.u64_shape_evidence = true;
    expect_infer("infer: both defined + u64 shape -> U64", wide, no_use,
                 ReturnKind::Unknown, ReturnKind::U64, ReturnSource::Inferred);
    CallerReturnUse edx_use;
    edx_use.edx_consumed = true;
    ReturnFacts pair_only;
    pair_only.has_normal_ret = true;
    pair_only.ret_sites_consistent = true;
    pair_only.eax_must_defined_all_rets = true;
    pair_only.edx_must_defined_all_rets = true;
    expect_infer("infer: both defined + caller EDX -> U64", pair_only, edx_use,
                 ReturnKind::Unknown, ReturnKind::U64, ReturnSource::Inferred);
    expect_infer("infer: both defined without u64 evidence -> U32", pair_only,
                 no_use, ReturnKind::Unknown, ReturnKind::U32,
                 ReturnSource::Inferred);
    ReturnFacts edx_only;
    edx_only.has_normal_ret = true;
    edx_only.ret_sites_consistent = true;
    edx_only.edx_must_defined_all_rets = true;
    edx_only.u64_shape_evidence = true;
    expect_infer("infer: EDX defined alone without EAX fails closed", edx_only,
                 edx_use, ReturnKind::Unknown, ReturnKind::Unknown,
                 ReturnSource::Unconfirmed);

    // Branch 5: EAX must-defined alone -> U32.
    ReturnFacts eax_only;
    eax_only.has_normal_ret = true;
    eax_only.ret_sites_consistent = true;
    eax_only.eax_must_defined_all_rets = true;
    expect_infer("infer: EAX defined alone -> U32", eax_only, no_use,
                 ReturnKind::Unknown, ReturnKind::U32, ReturnSource::Inferred);

    // Branch 6: no matching evidence fails closed; Void is never inferred.
    expect_infer("infer: consistent rets without return evidence fail closed",
                 plain_rets, no_use, ReturnKind::Unknown,
                 ReturnKind::Unknown, ReturnSource::Unconfirmed);
    expect_infer("infer: default facts/caller fail closed", ReturnFacts{},
                 CallerReturnUse{}, ReturnKind::Unknown, ReturnKind::Unknown,
                 ReturnSource::Unconfirmed);
    for (const ReturnFacts& facts : {none, inconsistent, x87, wide, eax_only}) {
        const auto got =
            infer_return_kind(facts, st0_use, ReturnKind::Unknown);
        check(got.first != ReturnKind::Void, "infer: Void is never inferred");
    }
}

// 9b) Scan-side ReturnFacts and BodyCallSiteFact return-use evidence.
void guard_return_facts_scan() {
    // Straight-line EAX+EDX definition: must-defined on all rets, no x87.
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00,
             0xC3}));
        const ReturnFacts& f = scan.abi.returns;
        check(f.has_normal_ret && f.ret_sites_consistent &&
                  f.eax_must_defined_all_rets &&
                  f.edx_must_defined_all_rets && !f.u64_shape_evidence &&
                  !f.x87_net_depth_all_rets_plus1,
              "scan returns: eax+edx defined, no x87/shape");
        const auto plain =
            infer_return_kind(f, CallerReturnUse{}, ReturnKind::Unknown);
        check(plain.first == ReturnKind::U32 &&
                  plain.second == ReturnSource::Inferred,
              "scan returns: eax+edx without shape/caller EDX -> U32");
        CallerReturnUse edx_use;
        edx_use.edx_consumed = true;
        const auto wide =
            infer_return_kind(f, edx_use, ReturnKind::Unknown);
        check(wide.first == ReturnKind::U64 &&
                  wide.second == ReturnSource::Inferred,
              "scan returns: eax+edx + caller EDX -> U64");
    }
    // EAX alone -> U32; partial 16-bit write does not define EAX; xor does.
    {
        const BodyFunctionScan eax_only = scan_bytes(bytes_of(
            {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}));
        check(eax_only.abi.returns.eax_must_defined_all_rets &&
                  !eax_only.abi.returns.edx_must_defined_all_rets &&
                  infer_return_kind(eax_only.abi.returns,
                                    CallerReturnUse{},
                                    ReturnKind::Unknown)
                          .first == ReturnKind::U32,
              "scan returns: eax-only -> U32");
        const BodyFunctionScan partial = scan_bytes(bytes_of(
            {0x66, 0xB8, 0x01, 0x00, 0xC3}));
        check(!partial.abi.returns.eax_must_defined_all_rets &&
                  infer_return_kind(partial.abi.returns,
                                    CallerReturnUse{},
                                    ReturnKind::Unknown)
                          .first == ReturnKind::Unknown,
              "scan returns: 16-bit write is not a full EAX definition");
        const BodyFunctionScan zeroed = scan_bytes(bytes_of(
            {0x31, 0xC0, 0xC3}));
        check(zeroed.abi.returns.eax_must_defined_all_rets &&
                  infer_return_kind(zeroed.abi.returns,
                                    CallerReturnUse{},
                                    ReturnKind::Unknown)
                          .first == ReturnKind::U32,
              "scan returns: xor eax,eax defines EAX");
    }
    // A CALL clobber is not a definition.
    {
        const BodyFunctionScan call_ret = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}));
        check(call_ret.abi.returns.has_normal_ret &&
                  call_ret.abi.returns.ret_sites_consistent &&
                  !call_ret.abi.returns.eax_must_defined_all_rets &&
                  !call_ret.abi.returns.edx_must_defined_all_rets &&
                  infer_return_kind(call_ret.abi.returns,
                                    CallerReturnUse{},
                                    ReturnKind::Unknown)
                          .first == ReturnKind::Unknown,
              "scan returns: call is not an EAX/EDX definition");
    }
    // Two reachable rets with different EAX/EDX defined sets: the per-register
    // must-defined flags fail closed (all-rets conjunction), while the ret
    // sites themselves remain consistent (same x87 depth, no ret imm conflict).
    {
        const BodyFunctionScan split = scan_bytes(bytes_of(
            {0x85, 0xC0, 0x74, 0x07, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
             0x90, 0xBA, 0x02, 0x00, 0x00, 0x00, 0xC3}));
        const ReturnFacts& f = split.abi.returns;
        check(f.has_normal_ret && f.ret_sites_consistent &&
                  !f.eax_must_defined_all_rets &&
                  !f.edx_must_defined_all_rets &&
                  f.ret_sites_consistent &&
                  infer_return_kind(f, CallerReturnUse{},
                                    ReturnKind::Unknown)
                          .first == ReturnKind::Unknown,
              "scan returns: differing ret defined sets fail the "
              "must-defined all-rets flags");
    }
    // A reachable ret imm conflict is inconsistent.
    {
        const BodyFunctionScan conflict = scan_bytes(bytes_of(
            {0x85, 0xC0, 0x74, 0x03, 0xC2, 0x04, 0x00, 0xC3}));
        check(conflict.abi.ret_imm_conflict &&
                  conflict.abi.returns.has_normal_ret &&
                  !conflict.abi.returns.ret_sites_consistent,
              "scan returns: reachable ret imm conflict fails consistency");
    }
    // A ret that no entry path can reach is ignored for cleanup, while the
    // all-decoded-rets reachability invariant still keeps consistency false.
    {
        const BodyFunctionScan after_ret = scan_bytes(bytes_of(
            {0xC3, 0xC2, 0x04, 0x00}));
        check(!after_ret.abi.ret_imm_conflict &&
                  after_ret.abi.ret_imm_bytes == 0 &&
                  after_ret.abi.returns.has_normal_ret &&
                  !after_ret.abi.returns.ret_sites_consistent,
              "scan returns: unreachable ret ignored for cleanup but keeps "
              "ret_sites_consistent false");
    }
    // x87 depth: both reachable rets at depth 1 -> evidence; mixed depths
    // (2 vs 1) fail consistency and the +1 evidence.
    {
        const BodyFunctionScan pair = scan_bytes(bytes_of(
            {0x85, 0xC0, 0x74, 0x03, 0xD9, 0xE8, 0xC3, 0xD9, 0xE8, 0xC3}));
        const ReturnFacts& f = pair.abi.returns;
        check(f.has_normal_ret && f.ret_sites_consistent &&
                  f.x87_net_depth_all_rets_plus1,
              "scan returns: both rets depth 1 -> x87 plus1");
        CallerReturnUse st0;
        st0.st0_consumed = true;
        const auto double_kind =
            infer_return_kind(f, st0, ReturnKind::Unknown);
        check(double_kind.first == ReturnKind::Double &&
                  double_kind.second == ReturnSource::Inferred,
              "scan returns: x87 plus1 + caller ST0 -> Double");
        check(infer_return_kind(f, CallerReturnUse{}, ReturnKind::Unknown)
                      .first == ReturnKind::Unknown,
              "scan returns: x87 plus1 without caller ST0 -> Unknown");

        const BodyFunctionScan mixed = scan_bytes(bytes_of(
            {0xD9, 0xE8, 0x85, 0xC0, 0x74, 0x03, 0xD9, 0xE8, 0xC3, 0xC3}));
        check(mixed.abi.returns.has_normal_ret &&
                  !mixed.abi.returns.ret_sites_consistent &&
                  !mixed.abi.returns.x87_net_depth_all_rets_plus1,
              "scan returns: mixed x87 ret depths are inconsistent");
    }
    // Huge hidden write: one-operand mul defines both EAX/EDX and produces
    // strict pair shape evidence.
    {
        const BodyFunctionScan mul = scan_bytes(bytes_of(
            {0xF7, 0xE1, 0xC3}));
        const ReturnFacts& f = mul.abi.returns;
        check(f.has_normal_ret && f.ret_sites_consistent &&
                  f.eax_must_defined_all_rets &&
                  f.edx_must_defined_all_rets && f.u64_shape_evidence,
              "scan returns: mul defines EDX:EAX with pair shape evidence");
        check(infer_return_kind(f, CallerReturnUse{}, ReturnKind::Unknown)
                      .first == ReturnKind::U64,
              "scan returns: mul pair evidence alone infers U64");
    }
    // Caller EAX use (ret counts as an EAX use only), EDX use, and ST0 use
    // (first same-block x87 instruction decides).
    {
        const BodyFunctionScan ret_use = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}));
        check(ret_use.direct_calls.size() == 1 &&
                  ret_use.direct_calls[0].eax_consumed &&
                  !ret_use.direct_calls[0].edx_consumed &&
                  !ret_use.direct_calls[0].st0_consumed,
              "scan call use: ret consumes EAX only");

        const BodyFunctionScan killed = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x00, 0x00, 0x00, 0x00,
             0xC3}));
        check(killed.direct_calls.size() == 1 &&
                  !killed.direct_calls[0].eax_consumed &&
                  !killed.direct_calls[0].edx_consumed,
              "scan call use: mov eax overwrites the return before ret");

        const BodyFunctionScan edx_use = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0x89, 0xD3, 0x31, 0xC0, 0xC3}));
        check(edx_use.direct_calls.size() == 1 &&
                  edx_use.direct_calls[0].edx_consumed &&
                  !edx_use.direct_calls[0].eax_consumed,
              "scan call use: mov ebx,edx consumes EDX");

        const BodyFunctionScan st0_use = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0xD9, 0x18, 0xC3}));
        check(st0_use.direct_calls.size() == 1 &&
                  st0_use.direct_calls[0].st0_consumed &&
                  st0_use.direct_calls[0].eax_consumed,
              "scan call use: fstp consumes ST0");

        const BodyFunctionScan st0_push = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0xD9, 0xE8, 0xC3}));
        check(st0_push.direct_calls.size() == 1 &&
                  !st0_push.direct_calls[0].st0_consumed,
              "scan call use: first x87 push is not ST0 consumption");

        const BodyFunctionScan st0_block = scan_bytes(bytes_of(
            {0xE8, 0x00, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x74, 0x00, 0xD9,
             0x18, 0xC3}));
        check(st0_block.direct_calls.size() == 1 &&
                  !st0_block.direct_calls[0].st0_consumed,
              "scan call use: ST0 evidence does not cross a block boundary");
    }
}

// 10) MSVC __SEH_prolog4 entry frame shape.
void guard_seh_prolog4_frame() {
    // Entry 0x00401000: push imm8; push imm32; call 0x004F1230; mov eax,
    // [ebp-4]; ret. The rel32 at 0x00401007 targets 0x004F1230 (next EA
    // 0x0040100C).
    const BodyFunctionScan seh = scan_bytes(bytes_of(
        {0x6A, 0x08,
         0x68, 0x10, 0x20, 0x30, 0x40,
         0xE8, 0x24, 0x02, 0x0F, 0x00,
         0x8B, 0x45, 0xFC,
         0xC3}));
    check(seh.abi.frame == BodyFrameKind::EhEbp,
          "seh prolog4: entry recognized as EhEbp");
    check(seh.abi.frame_recognized,
          "seh prolog4: frame_recognized is true");
    check(!seh.abi.eh_plain_prologue,
          "seh prolog4: helper prologue is not eh_plain_prologue");
    const BodyAbiResolution resolved = resolve_auto(seh.abi);
    check(resolved.generated,
          "seh prolog4: frame-recognized body resolves generated");

    // Same shape with a call to a different target is not the SEH prolog4
    // helper: it must stay Frameless (no push ebp / mov ebp, esp).
    const BodyFunctionScan not_seh = scan_bytes(bytes_of(
        {0x6A, 0x08,
         0x68, 0x10, 0x20, 0x30, 0x40,
         0xE8, 0x28, 0x02, 0x0F, 0x00,
         0x8B, 0x45, 0xFC,
         0xC3}));
    check(not_seh.abi.frame == BodyFrameKind::Frameless &&
              !not_seh.abi.frame_recognized,
          "seh prolog4: other call target stays Frameless");
}

// 10a) MSVC __EH_prolog3* frame shape:
//   push imm (frame size); mov eax, imm32 (handler); call __EH_prolog3*
// Recognized as EhEbp for all four helpers with both imm8 and imm32 pushes.
// ECX/EDX are preserved by the helper call (fastcall `this` / arguments).
void guard_eh_prolog3_frame() {
    constexpr guest_ea kHelpers[] = {
        0x004EFA56u,
        0x004EFA89u,
        0x004EFABFu,
        0x004EFAF5u,
    };
    const auto append_call = [](std::vector<u8>& code, guest_ea entry_ea,
                                guest_ea target) {
        const guest_ea call_ea =
            entry_ea + static_cast<guest_ea>(code.size());
        const std::int64_t rel =
            static_cast<std::int64_t>(target) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
    };
    const auto prolog3 = [&](const std::vector<u8>& head, guest_ea target,
                             const std::vector<u8>& tail) {
        std::vector<u8> code = head;
        append_call(code, kFunctionEa, target);
        code.insert(code.end(), tail.begin(), tail.end());
        return code;
    };
    const std::vector<u8> push_imm8 = bytes_of({0x6A, 0x08});
    const std::vector<u8> push_imm32 =
        bytes_of({0x68, 0x08, 0x00, 0x00, 0x00});
    const std::vector<u8> mov_eax_imm32 =
        bytes_of({0xB8, 0x11, 0x22, 0x33, 0x44});
    // mov esi, ecx; mov edi, edx; ret: both argument registers stay live-in
    // across the prologue helper call.
    const std::vector<u8> tail =
        bytes_of({0x8B, 0xF1, 0x8B, 0xFA, 0xC3});

    for (std::size_t h = 0; h < sizeof(kHelpers) / sizeof(kHelpers[0]); ++h) {
        for (int imm32 = 0; imm32 < 2; ++imm32) {
            std::vector<u8> head = imm32 ? push_imm32 : push_imm8;
            head.insert(head.end(), mov_eax_imm32.begin(),
                        mov_eax_imm32.end());
            const BodyFunctionScan scan =
                scan_bytes(prolog3(head, kHelpers[h], tail));
            const std::string label =
                "eh prolog3 helper #" + std::to_string(h) +
                (imm32 ? " imm32" : " imm8");
            check(scan.abi.frame == BodyFrameKind::EhEbp &&
                      scan.abi.frame_recognized,
                  label + ": entry recognized as EhEbp");
            check(!scan.abi.eh_plain_prologue,
                  label + ": helper prologue is not eh_plain_prologue");
            check(scan.abi.ecx_param && scan.abi.edx_param,
                  label + ": helper call preserves ECX/EDX");
            check(resolve_auto(scan.abi).generated,
                  label + ": frame-recognized body resolves generated");
        }
    }

    // Negative: second instruction is `mov ecx, imm32`, not `mov eax, imm32`.
    {
        std::vector<u8> head = push_imm8;
        const std::vector<u8> mov_ecx_imm32 =
            bytes_of({0xB9, 0x11, 0x22, 0x33, 0x44});
        head.insert(head.end(), mov_ecx_imm32.begin(), mov_ecx_imm32.end());
        const BodyFunctionScan scan =
            scan_bytes(prolog3(head, kHelpers[0], tail));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.frame_recognized,
              "eh prolog3: mov ecx, imm32 stays Frameless");
    }

    // Negative: call to a non-target EA.
    {
        std::vector<u8> head = push_imm8;
        head.insert(head.end(), mov_eax_imm32.begin(), mov_eax_imm32.end());
        const BodyFunctionScan scan =
            scan_bytes(prolog3(head, 0x004F1230u, tail));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.frame_recognized,
              "eh prolog3: non-target helper EA stays Frameless");
    }

    // Negative: second instruction is `push imm32`, not `mov eax, imm32`.
    {
        std::vector<u8> head = push_imm8;
        head.insert(head.end(), push_imm32.begin(), push_imm32.end());
        const BodyFunctionScan scan =
            scan_bytes(prolog3(head, kHelpers[0], tail));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.frame_recognized,
              "eh prolog3: second push stays Frameless");
    }

    // Negative: non-contiguous entry instructions (gap between push and
    // mov): the three-instruction shape must be contiguous.
    {
        std::vector<u8> bytes(15, 0x90);
        bytes[0] = 0x6A;
        bytes[1] = 0x08;
        bytes[4] = 0xB8;
        bytes[5] = 0x11;
        bytes[6] = 0x22;
        bytes[7] = 0x33;
        bytes[8] = 0x44;
        bytes[9] = 0xE8;
        const guest_ea call_ea = kFunctionEa + 9;
        const std::int64_t rel =
            static_cast<std::int64_t>(kHelpers[0]) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        for (int k = 0; k < 4; ++k) {
            bytes[10 + k] = static_cast<u8>((rel32 >> (8 * k)) & 0xFFu);
        }
        bytes[14] = 0xC3;
        CodeRange first_range;
        first_range.begin = kFunctionEa;
        first_range.end = kFunctionEa + 2;
        first_range.module = 1;
        CodeRange second_range;
        second_range.begin = kFunctionEa + 4;
        second_range.end = kFunctionEa + 15;
        second_range.module = 1;
        const std::vector<CodeRange> ranges = {first_range, second_range};
        const BodyFunctionScan scan = scan_custom(
            kFunctionEa, kFunctionEa, bytes, ranges);
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.frame_recognized,
              "eh prolog3: non-contiguous entry stays Frameless");
    }

    // Negative: hotpatch `mov edi, edi` prefix disables the shape.
    {
        std::vector<u8> head = bytes_of({0x8B, 0xFF});
        head.insert(head.end(), push_imm8.begin(), push_imm8.end());
        head.insert(head.end(), mov_eax_imm32.begin(), mov_eax_imm32.end());
        const BodyFunctionScan scan =
            scan_bytes(prolog3(head, kHelpers[0], tail));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.frame_recognized,
              "eh prolog3: hotpatch mov edi,edi stays Frameless");
    }
}

// 10a2) Plain C++ EH prologue (`push ebp; mov ebp, esp; push -1; push
// handler; mov r, fs:[0]; push r; ...; lea r,[ebp-d]; mov fs:[0], r`) is the
// only EhEbp shape that establishes EBP itself, so only it sets
// eh_plain_prologue. Truncated EhPartial and StandardEbp keep the flag false.
void guard_eh_plain_prologue_frame() {
    const BodyFunctionScan plain = scan_bytes(bytes_of({
        0x55,                          // push ebp
        0x89, 0xE5,                    // mov ebp, esp
        0x6A, 0xFF,                    // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,  // push handler
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
        0x50,                          // push eax
        0x83, 0xEC, 0x20,              // sub esp, 0x20
        0x8D, 0x4D, 0xF4,              // lea ecx, [ebp-0x0C]
        0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,  // mov fs:[0], ecx
        0x8B, 0x45, 0xF4,              // mov eax, [ebp-0x0C]
        0xC3,                          // ret
    }));
    check(plain.abi.frame == BodyFrameKind::EhEbp &&
              plain.abi.frame_recognized &&
              plain.abi.eh_plain_prologue,
          "eh plain prologue: shape is EhEbp with eh_plain_prologue");

    const BodyFunctionScan partial = scan_bytes(bytes_of({
        0x55, 0x89, 0xE5,
        0x6A, 0xFF,
        0x68, 0x78, 0x56, 0x34, 0x12,
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x50,
        0xC3,                          // ret before lea/mov fs:[0]
    }));
    check(partial.abi.frame == BodyFrameKind::EhPartial &&
              !partial.abi.eh_plain_prologue,
          "eh plain prologue: truncated shape is EhPartial, flag false");

    const BodyFunctionScan standard = scan_bytes(bytes_of({
        0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC3,
    }));
    check(standard.abi.frame == BodyFrameKind::StandardEbp &&
              !standard.abi.eh_plain_prologue,
          "eh plain prologue: StandardEbp keeps the flag false");
}

// 10b) Repeated REGS st0 token declares multiple hidden x87 inputs; a manual
// stack slot list that splits a wide/FP body argument into 32-bit slots
// confirms the slot widths (no wide type_unconfirmed left over).
void guard_manual_multi_st0_and_slot_decomposition() {
    {
        const std::string text =
            "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "REGS\tg\tst0,st0\n"
            "MEMBER\tg\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(text, &overrides, &error),
              "manual multi-st0: TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401000u);
        check(sig != nullptr && sig->st0 && sig->st0_inputs == 2,
              "manual multi-st0: REGS st0,st0 records two ST0 inputs");
        if (sig != nullptr) {
            const BodyFunctionScan body = scan_bytes(bytes_of({0xC3}));
            BodyRegCompletion completion;
            const BodyAbiResolution resolved = resolve_body_abi(
                body.abi, completion, sig, true, true);
            check(resolved.generated && resolved.manual && resolved.st0 &&
                      resolved.st0_inputs == 2,
                  "manual multi-st0: resolution carries two ST0 inputs");
            const std::string skeleton = render_body_skeleton_definition(
                kFunctionEa, "sub_401000", resolved, body.abi);
            check(skeleton.find("st1_arg=ST0") != std::string::npos &&
                      skeleton.find("st0_arg=ST0") != std::string::npos &&
                      skeleton.find("double st1_arg") != std::string::npos &&
                      skeleton.find("double st0_arg") != std::string::npos,
                  "manual multi-st0: skeleton renders st1 then st0");
        }
        const std::string too_many =
            "GROUP\tg\t0\t0\t-\tCaller\t0\ttrue\tg\n"
            "REGS\tg\tst0,st0,st0,st0,st0,st0,st0,st0,st0\n"
            "MEMBER\tg\t0x00401000\n";
        ManualAbiOverride bad;
        std::string bad_error;
        check(!parse_manual_overrides(too_many, &bad, &bad_error) &&
                  bad_error.find("at most 8 st0") != std::string::npos,
              "manual multi-st0: more than 8 ST0 inputs is rejected");
    }
    {
        // push ebp; mov ebp,esp; fld qword ptr [ebp+8]; ret
        const BodyFunctionScan body = scan_bytes(bytes_of(
            {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0xC3}));
        check(body.abi.wide_stack_arg && body.abi.fp_stack_arg,
              "manual decomposition: synthetic fld qword stack arg is wide/FP");
        const std::string split =
            "GROUP\tg\t0\t0\t0,4\tCaller\t0\ttrue\tg\n"
            "MEMBER\tg\t0x00401000\n";
        ManualAbiOverride overrides;
        std::string error;
        check(parse_manual_overrides(split, &overrides, &error),
              "manual decomposition: split TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00401000u);
        BodyRegCompletion completion;
        const BodyAbiResolution resolved =
            sig != nullptr
                ? resolve_body_abi(body.abi, completion, sig, true, true)
                : BodyAbiResolution{};
        check(resolved.generated && resolved.stack_params.size() == 2 &&
                  resolved.stack_params[0].width_bits == 32 &&
                  resolved.stack_params[1].width_bits == 32 &&
                  !resolved.type_unconfirmed &&
                  !resolved.width_unconfirmed,
              "manual decomposition: 0,4 splits the wide arg into confirmed "
              "32-bit slots");
        const std::string single =
            "GROUP\tg\t0\t0\t0\tCaller\t0\ttrue\tg\n"
            "MEMBER\tg\t0x00401000\n";
        ManualAbiOverride single_overrides;
        std::string single_error;
        check(parse_manual_overrides(single, &single_overrides, &single_error),
              "manual decomposition: single-slot TSV parses",
              single_error.c_str());
        const ManualAbiSignature* single_sig =
            find_manual_signature(single_overrides, 0x00401000u);
        const BodyAbiResolution single_resolved =
            single_sig != nullptr
                ? resolve_body_abi(body.abi, completion, single_sig, true,
                                   true)
                : BodyAbiResolution{};
        check(single_resolved.generated &&
                  single_resolved.stack_params.size() == 1 &&
                  single_resolved.stack_params[0].width_bits == 64 &&
                  !single_resolved.type_unconfirmed &&
                  !single_resolved.width_unconfirmed,
              "manual decomposition: a single slot keeps the body's wide "
              "arg and is confirmed");
    }
}

// 16b) Callee-cleanup `ret imm` owns ret_imm / 4 stack slots. Auto resolution
// completes a sparse 32-bit slot list to the whole cleanup span; manual,
// unconfirmed and out-of-range shapes keep their holes.
void guard_callee_ret_imm_stack_slots() {
    const auto offsets_of = [](const BodyAbiResolution& r) {
        std::string out;
        for (const u32 off : r.stack_offsets) {
            if (!out.empty()) out += ",";
            out += std::to_string(off);
        }
        return out;
    };

    // ret 16 with observed slots {0,8,12} -> {0,4,8,12}.
    const BodyFunctionScan sparse16 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x10, 0x8B, 0x55,
         0x14, 0x5D, 0xC2, 0x10, 0x00}));
    check(sparse16.abi.stack_args.size() == 3 &&
              sparse16.abi.stack_args[0].stack_off == 0 &&
              sparse16.abi.stack_args[1].stack_off == 8 &&
              sparse16.abi.stack_args[2].stack_off == 12,
          "callee slots: synthetic ret-16 body observes {0,8,12}");
    {
        const BodyAbiResolution r = resolve_auto(sparse16.abi);
        check(r.generated && r.cleanup == CleanupOwner::Callee &&
                  r.ret_imm_bytes == 16,
              "callee slots: ret 16 resolves Callee/16");
        check(offsets_of(r) == "0,4,8,12",
              "callee slots: ret_imm=16 sparse {0,8,12} completes to "
              "{0,4,8,12}",
              offsets_of(r).c_str());
        check(r.stack_params.size() == 4 &&
                  r.stack_params[0].stack_off == 0 &&
                  r.stack_params[1].stack_off == 4 &&
                  r.stack_params[2].stack_off == 8 &&
                  r.stack_params[3].stack_off == 12,
              "callee slots: stack_params covers the same four sorted slots");
        if (r.stack_params.size() == 4) {
            const BodyStackArg& added = r.stack_params[1];
            check(added.width_bits == 32 && added.ebp_disp == 12 &&
                      !added.read && !added.write && !added.address_taken &&
                      !added.width_unconfirmed,
                  "callee slots: filled slot 4 is an unaccessed 32-bit dword "
                  "at ebp+12");
            const BodyStackArg& observed = r.stack_params[0];
            check(observed.width_bits == 32 && observed.ebp_disp == 8 &&
                      observed.read && !observed.write &&
                      !observed.address_taken,
                  "callee slots: observed slot 0 keeps its body facts");
        }
    }

    // ret 4 with no stack accesses at all -> {0}.
    const BodyFunctionScan empty4 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x5D, 0xC2, 0x04, 0x00}));
    check(empty4.abi.stack_args.empty() && empty4.abi.ret_imm_bytes == 4,
          "callee slots: synthetic ret-4 body touches no stack slot");
    {
        const BodyAbiResolution r = resolve_auto(empty4.abi);
        check(r.generated && offsets_of(r) == "0",
              "callee slots: ret_imm=4 empty completes to {0}",
              offsets_of(r).c_str());
        check(r.stack_params.size() == 1 &&
                  r.stack_params[0].stack_off == 0 &&
                  r.stack_params[0].ebp_disp == 8 &&
                  r.stack_params[0].width_bits == 32 &&
                  !r.stack_params[0].read && !r.stack_params[0].write &&
                  !r.stack_params[0].address_taken &&
                  !r.stack_params[0].width_unconfirmed,
              "callee slots: the filled slot is an unaccessed 32-bit dword");
    }

    // ret 8 with observed {0} -> {0,4}.
    const BodyFunctionScan sparse8 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC2, 0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(sparse8.abi);
        check(r.generated && offsets_of(r) == "0,4",
              "callee slots: ret_imm=8 {0} completes to {0,4}",
              offsets_of(r).c_str());
        check(r.stack_params.size() == 2 &&
                  r.stack_params[1].stack_off == 4 &&
                  r.stack_params[1].ebp_disp == 12 &&
                  r.stack_params[1].width_bits == 32,
              "callee slots: ret 8 fills the missing middle slot 4");
    }

    // Manual override is never completed.
    {
        ManualAbiOverride overrides;
        std::string error;
        const std::string text =
            "GROUP\tg\t0\t0\t0,8,12\tCallee\t16\tfalse\tg\n"
            "MEMBER\tg\t0x00401000\n";
        check(parse_manual_overrides(text, &overrides, &error),
              "callee slots: manual sparse ret-16 TSV parses",
              error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        BodyRegCompletion completion;
        const BodyAbiResolution r =
            sig != nullptr
                ? resolve_body_abi(sparse16.abi, completion, sig, true, true)
                : BodyAbiResolution{};
        check(r.generated && r.manual && offsets_of(r) == "0,8,12" &&
                  r.stack_params.size() == 3,
              "callee slots: manual override keeps its sparse {0,8,12}",
              offsets_of(r).c_str());
    }
    {
        ManualAbiOverride overrides;
        std::string error;
        const std::string text =
            "GROUP\tg\t0\t0\t-\tCallee\t4\tfalse\tg\n"
            "MEMBER\tg\t0x00401000\n";
        check(parse_manual_overrides(text, &overrides, &error),
              "callee slots: manual empty ret-4 TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        BodyRegCompletion completion;
        const BodyAbiResolution r =
            sig != nullptr
                ? resolve_body_abi(empty4.abi, completion, sig, true, true)
                : BodyAbiResolution{};
        check(r.generated && r.manual && r.stack_offsets.empty() &&
                  r.stack_params.empty(),
              "callee slots: manual override with no slots is not completed");
    }

    // ret_imm not a multiple of 4 is not completed.
    {
        BodyAbiFacts facts = empty4.abi;
        facts.ret_imm_bytes = 6;
        facts.cleanup_callee = true;
        const BodyAbiResolution r = resolve_auto(facts);
        check(r.generated && offsets_of(r).empty() &&
                  r.stack_params.empty(),
              "callee slots: ret_imm=6 is not completed",
              offsets_of(r).c_str());
    }

    // Observed slot at/above ret_imm is out of range -> no completion.
    const BodyFunctionScan beyond = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x10, 0x5D, 0xC2,
         0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(beyond.abi);
        check(r.generated && r.cleanup == CleanupOwner::Callee &&
                  offsets_of(r) == "0,8" && r.stack_params.size() == 2,
              "callee slots: slot 8 outside ret_imm=8 disables completion",
              offsets_of(r).c_str());
    }

    // A confirmed single-slot FP dword access no longer sets type_unconfirmed,
    // so ret 8 completes the observed FP slot {0} to {0,4}.
    const BodyFunctionScan fp8 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xD9, 0x45, 0x08, 0x5D, 0xC2, 0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(fp8.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  offsets_of(r) == "0,4" && r.stack_params.size() == 2 &&
                  r.stack_params[0].width_bits == 32 &&
                  r.stack_params[1].width_bits == 32,
              "callee slots: confirmed FP dword slot completes ret-8 to {0,4}",
              offsets_of(r).c_str());
    }

    // A confirmed aligned 64-bit FP arg spans two dword slots and completes
    // ret-8 to {0,4} without adding a second stack parameter.
    const BodyFunctionScan fp64 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x5D, 0xC2, 0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(fp64.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  offsets_of(r) == "0,4" && r.stack_params.size() == 1 &&
                  r.stack_params[0].width_bits == 64,
              "callee slots: confirmed 64-bit arg completes ret-8 to {0,4}",
              offsets_of(r).c_str());
    }

    // A pure in-slot 8-bit access confirms the 32-bit slot, so ret 8 now
    // completes {0} to {0,4} while preserving the observed width 8.
    const BodyFunctionScan byte8 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x0F, 0xB6, 0x45, 0x08, 0x5D, 0xC2, 0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(byte8.abi);
        check(r.generated && !r.width_unconfirmed && offsets_of(r) == "0,4" &&
                  r.stack_params.size() == 2 &&
                  r.stack_params[0].width_bits == 8 &&
                  !r.stack_params[0].width_unconfirmed &&
                  r.stack_params[1].width_bits == 32 &&
                  !r.stack_params[1].width_unconfirmed,
              "callee slots: confirmed 8-bit slot completes ret-8 to {0,4}",
              offsets_of(r).c_str());
    }

    // Slot-crossing 16-bit access at byte offset 3 stays width_unconfirmed
    // and therefore keeps the sparse {0} list.
    const BodyFunctionScan cross16 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x0F, 0xB7, 0x45, 0x0B, 0x5D, 0xC2, 0x08, 0x00}));
    {
        const BodyAbiResolution r = resolve_auto(cross16.abi);
        check(r.generated && r.width_unconfirmed && offsets_of(r) == "0" &&
                  r.stack_params.size() == 1,
              "callee slots: width_unconfirmed keeps sparse {0}",
              offsets_of(r).c_str());
    }

    // Caller cleanup {0,8} completes to {0,4,8} (the caller-pushed span).
    const BodyFunctionScan caller_holes = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x89, 0x45, 0x10, 0x5D, 0xC3}));
    {
        const BodyAbiResolution r = resolve_auto(caller_holes.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0 && offsets_of(r) == "0,4,8" &&
                  r.stack_params.size() == 3,
              "callee slots: Caller cleanup {0,8} completes to {0,4,8}",
              offsets_of(r).c_str());
    }
}

// 16c) Caller-cleanup auto resolution fills the caller-pushed dword span from
// offset 0 through the highest observed slot. Manual overrides and
// unconfirmed/wide/unaligned shapes keep their sparse list.
void guard_caller_sparse_stack_slots() {
    const auto offsets_of = [](const BodyAbiResolution& r) {
        std::string out;
        for (const u32 off : r.stack_offsets) {
            if (!out.empty()) out += ",";
            out += std::to_string(off);
        }
        return out;
    };

    // {4} -> {0,4}
    const BodyFunctionScan only4 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x0C, 0x5D, 0xC3}));
    check(only4.abi.stack_args.size() == 1 &&
              only4.abi.stack_args[0].stack_off == 4 &&
              only4.abi.stack_args[0].read,
          "caller slots: synthetic body observes only slot 4");
    {
        const BodyAbiResolution r = resolve_auto(only4.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0,
              "caller slots: slot-4 body resolves Caller/0");
        check(offsets_of(r) == "0,4" && r.stack_params.size() == 2,
              "caller slots: Caller {4} completes to {0,4}",
              offsets_of(r).c_str());
        if (r.stack_params.size() == 2) {
            const BodyStackArg& added = r.stack_params[0];
            check(added.stack_off == 0 && added.width_bits == 32 &&
                      added.ebp_disp == 8 && !added.read && !added.write &&
                      !added.address_taken && !added.width_unconfirmed,
                  "caller slots: filled slot 0 is an unaccessed 32-bit dword "
                  "at ebp+8");
            check(r.stack_params[1].stack_off == 4 &&
                      r.stack_params[1].width_bits == 32 &&
                      r.stack_params[1].read && !r.stack_params[1].write,
                  "caller slots: observed slot 4 keeps its body facts");
        }
    }

    // {4,8} -> {0,4,8}
    const BodyFunctionScan only48 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x0C, 0x8B, 0x4D, 0x10, 0x5D, 0xC3}));
    check(only48.abi.stack_args.size() == 2 &&
              only48.abi.stack_args[0].stack_off == 4 &&
              only48.abi.stack_args[1].stack_off == 8,
          "caller slots: synthetic body observes {4,8}");
    {
        const BodyAbiResolution r = resolve_auto(only48.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  offsets_of(r) == "0,4,8" && r.stack_params.size() == 3,
              "caller slots: Caller {4,8} completes to {0,4,8}",
              offsets_of(r).c_str());
    }

    // {0,4,12} -> {0,4,8,12}
    const BodyFunctionScan sparse012 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55,
         0x14, 0x5D, 0xC3}));
    check(sparse012.abi.stack_args.size() == 3 &&
              sparse012.abi.stack_args[0].stack_off == 0 &&
              sparse012.abi.stack_args[1].stack_off == 4 &&
              sparse012.abi.stack_args[2].stack_off == 12,
          "caller slots: synthetic body observes {0,4,12}");
    {
        const BodyAbiResolution r = resolve_auto(sparse012.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  offsets_of(r) == "0,4,8,12" && r.stack_params.size() == 4,
              "caller slots: Caller {0,4,12} completes to {0,4,8,12}",
              offsets_of(r).c_str());
        if (r.stack_params.size() == 4) {
            check(r.stack_params[2].stack_off == 8 &&
                      r.stack_params[2].ebp_disp == 16 &&
                      r.stack_params[2].width_bits == 32 &&
                      !r.stack_params[2].read && !r.stack_params[2].write &&
                      !r.stack_params[2].address_taken,
                  "caller slots: filled middle slot 8 is an unaccessed 32-bit "
                  "dword at ebp+16");
        }
    }

    // Manual override is never completed.
    {
        ManualAbiOverride overrides;
        std::string error;
        const std::string text =
            "GROUP\tg\t0\t0\t4\tCaller\t0\tfalse\tg\n"
            "MEMBER\tg\t0x00401000\n";
        check(parse_manual_overrides(text, &overrides, &error),
              "caller slots: manual sparse Caller TSV parses", error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, kFunctionEa);
        BodyRegCompletion completion;
        const BodyAbiResolution r =
            sig != nullptr
                ? resolve_body_abi(only4.abi, completion, sig, true, true)
                : BodyAbiResolution{};
        check(r.generated && r.manual && offsets_of(r) == "4" &&
                  r.stack_params.size() == 1,
              "caller slots: manual override keeps its sparse {4}",
              offsets_of(r).c_str());
    }

    // A confirmed aligned 64-bit FP stack arg at slot 4 covers two dword
    // slots and completes the caller span to {0,4,8}.
    const BodyFunctionScan fp64 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0xDD, 0x45, 0x0C, 0x5D, 0xC3}));
    {
        const BodyAbiResolution r = resolve_auto(fp64.abi);
        check(r.generated && !r.type_unconfirmed && !r.width_unconfirmed &&
                  offsets_of(r) == "0,4,8" && r.stack_params.size() == 2 &&
                  r.stack_params[1].stack_off == 4 &&
                  r.stack_params[1].width_bits == 64 &&
                  r.stack_params[0].stack_off == 0 &&
                  r.stack_params[0].width_bits == 32,
              "caller slots: confirmed 64-bit arg completes {0,4,8}",
              offsets_of(r).c_str());
    }

    // width_unconfirmed (slot-crossing access) keeps the sparse list.
    const BodyFunctionScan cross16 = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x0F, 0xB7, 0x45, 0x0F, 0x5D, 0xC3}));
    {
        const BodyAbiResolution r = resolve_auto(cross16.abi);
        check(r.generated && r.width_unconfirmed &&
                  offsets_of(r) == "4" && r.stack_params.size() == 1,
              "caller slots: width_unconfirmed keeps sparse {4}",
              offsets_of(r).c_str());
    }

    // An unaligned observed offset is not completed.
    {
        BodyAbiFacts facts = only4.abi;
        facts.stack_args[0].stack_off = 2;
        facts.stack_args[0].ebp_disp = 10;
        const BodyAbiResolution r = resolve_auto(facts);
        check(r.generated && offsets_of(r) == "2" &&
                  r.stack_params.size() == 1,
              "caller slots: unaligned offset 2 is not completed",
              offsets_of(r).c_str());
    }

    // An empty observed slot list stays empty (no callee-style span exists).
    const BodyFunctionScan no_slots = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x5D, 0xC3}));
    {
        const BodyAbiResolution r = resolve_auto(no_slots.abi);
        check(r.generated && r.cleanup == CleanupOwner::Caller &&
                  r.stack_offsets.empty() && r.stack_params.empty(),
              "caller slots: empty observed list stays empty");
    }
}

// VARARGS minimum-fixed-arity annotations: the TSV record parses, a duplicate
// is rejected, and validation only accepts the Caller-cleanup ret-imm-0 shape
// whose trailing declared slot(s) are address-taken-only (the variadic home
// slot). The annotation never shortens the declared body signature.
void guard_varargs_min_fixed() {
    {
        ManualAbiOverride overrides;
        std::string error;
        const std::string text =
            "VARARGS\t0x00401234\t3\tvariadic format helper\n"
            "VARARGS\t0x00401244\t1\n";
        check(parse_manual_overrides(text, &overrides, &error),
              "varargs TSV: VARARGS records parse", error.c_str());
        check(overrides.varargs_min_fixed_slots.size() == 2 &&
                  overrides.varargs_min_fixed_slots.at(0x00401234u) == 3 &&
                  overrides.varargs_min_fixed_slots.at(0x00401244u) == 1,
              "varargs TSV: min_fixed_slots retained per EA");

        const std::string duplicate =
            "VARARGS\t0x00401234\t3\n"
            "VARARGS\t0x00401234\t2\n";
        ManualAbiOverride dup;
        std::string dup_error;
        check(!parse_manual_overrides(duplicate, &dup, &dup_error) &&
                  dup_error.find("duplicate VARARGS") != std::string::npos,
              "varargs TSV: duplicate EA rejected");

        const std::string zero = "VARARGS\t0x00401234\t0\n";
        ManualAbiOverride zero_override;
        std::string zero_error;
        check(!parse_manual_overrides(zero, &zero_override, &zero_error) &&
                  zero_error.find("invalid VARARGS") != std::string::npos,
              "varargs TSV: zero min_fixed_slots rejected");

        const std::string short_row = "VARARGS\t0x00401234\n";
        ManualAbiOverride short_override;
        std::string short_error;
        check(!parse_manual_overrides(short_row, &short_override,
                                      &short_error) &&
                  short_error.find("needs at least 3") != std::string::npos,
              "varargs TSV: short VARARGS row rejected");
    }

    // [ebp+8]/[ebp+0Ch]/[ebp+10h] are read; [ebp+14h] is only LEA'd (the
    // address-taken variadic home slot). The body has Caller cleanup, ret 0.
    const BodyFunctionScan scan = scan_bytes(bytes_of(
        {0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x03, 0x45, 0x0C, 0x03, 0x45,
         0x10, 0x8D, 0x4D, 0x14, 0x5D, 0xC3}));
    const BodyAbiResolution resolved = resolve_auto(scan.abi);
    check(resolved.generated && resolved.cleanup == CleanupOwner::Caller &&
              resolved.ret_imm_bytes == 0 &&
              resolved.stack_offsets.size() == 4 &&
              resolved.stack_offsets[3] == 12 &&
              resolved.stack_params.size() == 4,
          "varargs resolve: fixed prefix + address-taken home slot",
          resolved.unsupported_reason.c_str());
    std::string why;
    check(validate_varargs_min_fixed(resolved, 3, &why),
          "varargs validate: min_fixed 3 with address-taken slot 12 passes",
          why.c_str());
    check(!validate_varargs_min_fixed(resolved, 2, &why),
          "varargs validate: min_fixed 2 leaves a read trailing slot");
    check(!validate_varargs_min_fixed(resolved, 4, &why),
          "varargs validate: min_fixed must be below the declared slot count");
    {
        BodyAbiResolution callee = resolved;
        callee.cleanup = CleanupOwner::Callee;
        callee.ret_imm_bytes = 4;
        check(!validate_varargs_min_fixed(callee, 3, &why),
              "varargs validate: Callee cleanup rejected");
        BodyAbiResolution ret_imm = resolved;
        ret_imm.ret_imm_bytes = 4;
        check(!validate_varargs_min_fixed(ret_imm, 3, &why),
              "varargs validate: non-zero ret_imm rejected");
        BodyAbiResolution st0 = resolved;
        st0.st0 = true;
        st0.st0_inputs = 1;
        check(!validate_varargs_min_fixed(st0, 3, &why),
              "varargs validate: hidden st0 argument rejected");
        BodyAbiResolution wide = resolved;
        wide.stack_params[3].width_bits = 64;
        check(!validate_varargs_min_fixed(wide, 3, &why),
              "varargs validate: wide trailing home slot rejected");
        BodyAbiResolution read_home = resolved;
        read_home.stack_params[3].read = true;
        check(!validate_varargs_min_fixed(read_home, 3, &why),
              "varargs validate: read trailing slot rejected");
    }
    {
        BodyAbiResolution annotated = resolved;
        annotated.varargs_min_fixed_slots = 3;
        const BodyAbiResolution inherited =
            inherit_tail_abi(annotated, 0x00401200u);
        check(inherited.varargs_min_fixed_slots == 3 &&
                  inherited.inherited,
              "varargs validate: min_fixed survives tail inheritance");
    }
}

// 8b) Frameless entry-ESP stack arguments: CFG program-point depth D must be
// compensated at every use, a join with differing D stays fail-closed, and
// non-argument ESP windows (rel < 4), LEA, calls and indexed forms stay
// unresolved instead of producing a zero-argument auto ABI.
void guard_frameless_esp_entry_args() {
    {
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x8B, 0x44, 0x24, 0x04, 0x8B, 0x4C, 0x24, 0x08, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.has_esp_memory_access &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.size() == 2,
              "frameless esp: entry [esp+4]/[esp+8] reads resolve");
        if (scan.abi.stack_args.size() == 2) {
            check(scan.abi.stack_args[0].stack_off == 0 &&
                      scan.abi.stack_args[0].read &&
                      scan.abi.stack_args[0].width_bits == 32 &&
                      scan.abi.stack_args[1].stack_off == 4 &&
                      scan.abi.stack_args[1].read,
                  "frameless esp: entry reads are slots 0 and 4");
        }
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.manual && r.stack_offsets.size() == 2 &&
                  r.stack_offsets[0] == 0 && r.stack_offsets[1] == 4 &&
                  r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0,
              "frameless esp: entry reads generate cdecl stack 0,4");
    }
    {
        // mov eax,[esp+4]; push ebx; mov ecx,[esp+8]; mov edx,[esp+0xc];
        // pop ebx; ret. After the push the same literal [esp+8] is slot 0
        // and [esp+0xc] is slot 4 (not 4 and 8).
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x8B, 0x44, 0x24, 0x04, 0x53, 0x8B, 0x4C, 0x24, 0x08, 0x8B, 0x54,
             0x24, 0x0C, 0x5B, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.size() == 2,
              "frameless esp: push depth maps the same literal disp to the "
              "same entry slot");
        if (scan.abi.stack_args.size() == 2) {
            check(scan.abi.stack_args[0].stack_off == 0 &&
                      scan.abi.stack_args[0].read &&
                      scan.abi.stack_args[1].stack_off == 4 &&
                      scan.abi.stack_args[1].read &&
                      !scan.abi.stack_args[1].write,
                  "frameless esp: post-push reads are slots 0 and 4");
        }
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated &&
                  r.stack_offsets == std::vector<u32>({0, 4}),
              "frameless esp: push/pop save pair keeps the entry slot map");
    }
    {
        // sub dword ptr [esp+4], 1; ret -> entry arg0 is written in place.
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x83, 0x6C, 0x24, 0x04, 0x01, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.size() == 1 &&
                  scan.abi.stack_args[0].stack_off == 0 &&
                  scan.abi.stack_args[0].write,
              "frameless esp: sub [esp+4] records an entry stack arg write");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && r.stack_offsets == std::vector<u32>({0}),
              "frameless esp: entry slot write generates stack arg 0");
    }
    {
        // A back edge that returns to the same D must stay known:
        // L: test eax,eax; jz done; mov eax,[esp+4]; test eax,eax; jnz L; ret
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x85, 0xC0, 0x74, 0x08, 0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x75,
             0xF4, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.size() == 1 &&
                  scan.abi.stack_args[0].stack_off == 0,
              "frameless esp: balanced loop keeps the entry depth");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && r.stack_offsets == std::vector<u32>({0}),
              "frameless esp: loop-body read generates stack arg 0");
    }
    {
        // test eax,eax; jz join; sub esp,4; join: mov eax,[esp+8]; ret.
        // [esp+8] is arg0 on one path (D=-4) and arg1 on the other (D=0).
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x85, 0xC0, 0x74, 0x03, 0x83, 0xEC, 0x04, 0x8B, 0x44, 0x24, 0x08,
             0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: differing join depths stay unresolved");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(!r.generated && r.unsupported_reason == "frameless_esp",
              "frameless esp: differing join depths refuse ABI generation");
    }
    {
        const BodyFunctionScan local = scan_bytes(
            bytes_of({0x8B, 0x44, 0x24, 0x00, 0xC3}));
        check(local.abi.frame == BodyFrameKind::Frameless &&
                  local.abi.has_esp_memory_access &&
                  !local.abi.esp_memory_unresolved &&
                  local.abi.stack_args.empty(),
              "frameless esp: [esp] local window is not an entry-arg blocker");
        const BodyAbiResolution r = resolve_auto(local.abi);
        check(r.generated && !r.manual && r.stack_offsets.empty() &&
                  r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0,
              "frameless esp: [esp] local window still generates its ABI");
    }
    {
        // sub esp,8; fstp dword ptr [esp]; add esp,8; ret -> the known
        // rel = -8 local window is not an unproven entry stack parameter and
        // must not refuse automatic ABI generation. The emitter keeps the
        // [esp] access as an esp_relative manual spot (body_emit_guard).
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x83, 0xEC, 0x08, 0xD9, 0x1C, 0x24, 0x83, 0xC4, 0x08, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.has_esp_memory_access &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: sub esp,8; fstp [esp] local window is not unresolved");
        const BodyAbiResolution r = resolve_auto(scan.abi);
        check(r.generated && !r.manual && r.stack_offsets.empty() &&
                  r.cleanup == CleanupOwner::Caller &&
                  r.ret_imm_bytes == 0,
              "frameless esp: fstp [esp] local window does not block ABI generation");
    }
    {
        // `lea esp,[esp]` (7-byte MSVC padding no-op) with a call is not an
        // ESP memory access and must not produce frameless_esp.
        const BodyFunctionScan lea_self = scan_bytes(bytes_of(
            {0x8D, 0xA4, 0x24, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00,
             0x00, 0xC3}));
        check(lea_self.abi.frame == BodyFrameKind::Frameless &&
                  !lea_self.abi.has_esp_memory_access &&
                  !lea_self.abi.esp_memory_unresolved,
              "frameless esp: lea esp,[esp] self no-op is not an ESP access");
        const BodyAbiResolution r = resolve_auto(lea_self.abi);
        check(r.generated && !r.manual &&
                  r.unsupported_reason.empty() && r.stack_offsets.empty(),
              "frameless esp: lea esp,[esp] self no-op does not block ABI");
        const BodyFunctionScan short_lea = scan_bytes(
            bytes_of({0x8D, 0x24, 0x24, 0xC3}));
        check(short_lea.abi.frame == BodyFrameKind::Frameless &&
                  !short_lea.abi.has_esp_memory_access &&
                  !short_lea.abi.esp_memory_unresolved &&
                  resolve_auto(short_lea.abi).generated,
              "frameless esp: 4-byte lea esp,[esp] is a pure self no-op");
        const BodyFunctionScan mov_self =
            scan_bytes(bytes_of({0x89, 0xE4, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}));
        check(mov_self.abi.frame == BodyFrameKind::Frameless &&
                  !mov_self.abi.has_esp_memory_access &&
                  !mov_self.abi.esp_memory_unresolved &&
                  resolve_auto(mov_self.abi).generated,
              "frameless esp: mov esp,esp self no-op is not an ESP access");
    }
    {
        // Segment override: `lea esp, fs:[esp]` is not a self no-op and must
        // stay an unresolved ESP memory access (fail-closed frameless_esp).
        const BodyFunctionScan seg = scan_bytes(
            bytes_of({0x64, 0x8D, 0x24, 0x24, 0xC3}));
        check(seg.abi.frame == BodyFrameKind::Frameless &&
                  seg.abi.has_esp_memory_access &&
                  seg.abi.esp_memory_unresolved,
              "frameless esp: lea esp, fs:[esp] is not a self no-op");
        const BodyAbiResolution r = resolve_auto(seg.abi);
        check(!r.generated && r.unsupported_reason == "frameless_esp",
              "frameless esp: segment-overridden lea refuses ABI generation");

        // Non-zero displacement: `lea esp,[esp+4]` is an LEA ESP access and
        // must not be dropped as a self no-op.
        const BodyFunctionScan disp = scan_bytes(
            bytes_of({0x8D, 0x64, 0x24, 0x04, 0xC3}));
        check(disp.abi.frame == BodyFrameKind::Frameless &&
                  disp.abi.has_esp_memory_access &&
                  disp.abi.esp_memory_unresolved,
              "frameless esp: lea esp,[esp+4] is not a self no-op");
        const BodyAbiResolution rd = resolve_auto(disp.abi);
        check(!rd.generated && rd.unsupported_reason == "frameless_esp",
              "frameless esp: lea esp,[esp+4] refuses ABI generation");

        // Indexed form: `lea esp,[esp+ecx]` is not a self no-op.
        const BodyFunctionScan indexed = scan_bytes(
            bytes_of({0x8D, 0x24, 0x0C, 0xC3}));
        check(indexed.abi.frame == BodyFrameKind::Frameless &&
                  indexed.abi.has_esp_memory_access &&
                  indexed.abi.esp_memory_unresolved,
              "frameless esp: lea esp,[esp+ecx] is not a self no-op");
        const BodyAbiResolution ri = resolve_auto(indexed.abi);
        check(!ri.generated && ri.unsupported_reason == "frameless_esp",
              "frameless esp: indexed lea refuses ABI generation");
    }
    {
        const BodyFunctionScan lea = scan_bytes(
            bytes_of({0x8D, 0x44, 0x24, 0x04, 0xC3}));
        check(lea.abi.frame == BodyFrameKind::Frameless &&
                  lea.abi.esp_memory_unresolved &&
                  lea.abi.stack_args.empty(),
              "frameless esp: lea [esp+4] stays unresolved");
        check(!resolve_auto(lea.abi).generated &&
                  resolve_auto(lea.abi).unsupported_reason == "frameless_esp",
              "frameless esp: lea [esp+4] refuses ABI generation");
    }
    {
        // mov eax,[esp+4]; call rel32(0); ret. body_abi has no callee cleanup
        // info, so a call in a frameless ESP body stays unresolved.
        const BodyFunctionScan call = scan_bytes(bytes_of(
            {0x8B, 0x44, 0x24, 0x04, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3}));
        check(call.abi.frame == BodyFrameKind::Frameless &&
                  call.abi.has_esp_memory_access &&
                  call.abi.esp_memory_unresolved,
              "frameless esp: call body stays unresolved without cleanup ABI");
        check(!resolve_auto(call.abi).generated &&
                  resolve_auto(call.abi).unsupported_reason ==
                      "frameless_esp",
              "frameless esp: call body refuses ABI generation");
    }
    {
        // mov eax,[esp+4]; ret still requires an explicit declared slot in
        // the ABI layer: the scan may collect it, but a zero-argument manual
        // resolution must never silently emit arg0 references.
        const BodyFunctionScan scan =
            scan_bytes(bytes_of({0x8B, 0x44, 0x24, 0x04, 0xC3}));
        check(scan.abi.stack_args.size() == 1 &&
                  scan.abi.stack_args[0].stack_off == 0,
              "frameless esp: scan still records the observed entry slot");
    }
    {
        // 66 50 = push ax. stack_width_bits is the stack-pointer width (32),
        // not the operand width; a 16-bit push moves ESP by 2 and must leave
        // the depth unknown rather than being charged 4 bytes.
        const BodyFunctionScan scan = scan_bytes(bytes_of(
            {0x66, 0x50, 0x8B, 0x44, 0x24, 0x08, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.has_esp_memory_access &&
                  scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: 16-bit push ax leaves the depth unresolved");
        check(!resolve_auto(scan.abi).generated &&
                  resolve_auto(scan.abi).unsupported_reason ==
                      "frameless_esp",
              "frameless esp: 16-bit push ax refuses ABI generation");
    }
    {
        // 32-bit push imm8 (6A xx) is sign-extended and still moves ESP by 4,
        // so it must remain a usable depth step.
        const BodyFunctionScan scan = scan_bytes(
            bytes_of({0x6A, 0x2C, 0x8B, 0x44, 0x24, 0x08, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.size() == 1 &&
                  scan.abi.stack_args[0].stack_off == 0,
              "frameless esp: 32-bit push imm8 still moves ESP by 4");
    }
    {
        // 8F 44 24 04 = pop dword ptr [esp+4]. POP's memory EA is evaluated
        // after the increment, so the pre-POP depth must not record arg facts.
        const BodyFunctionScan scan =
            scan_bytes(bytes_of({0x8F, 0x44, 0x24, 0x04, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.has_esp_memory_access &&
                  scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: pop [esp+4] stays unresolved (post-increment EA)");
        check(!resolve_auto(scan.abi).generated &&
                  resolve_auto(scan.abi).unsupported_reason ==
                      "frameless_esp",
              "frameless esp: pop [esp+4] refuses ABI generation");
    }
    {
        // 5C = pop esp: the destination assigns ESP, so the following
        // [esp+4] read has no known entry depth.
        const BodyFunctionScan scan =
            scan_bytes(bytes_of({0x5C, 0x8B, 0x44, 0x24, 0x04, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: pop esp leaves the depth unresolved");
        check(!resolve_auto(scan.abi).generated &&
                  resolve_auto(scan.abi).unsupported_reason ==
                      "frameless_esp",
              "frameless esp: pop esp refuses ABI generation");
    }
    {
        // 66 5C = pop sp: Gpr16 ESP must be intercepted too.
        const BodyFunctionScan scan =
            scan_bytes(bytes_of({0x66, 0x5C, 0x8B, 0x44, 0x24, 0x04, 0xC3}));
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  scan.abi.esp_memory_unresolved &&
                  scan.abi.stack_args.empty(),
              "frameless esp: pop sp leaves the depth unresolved");
        check(!resolve_auto(scan.abi).generated &&
                  resolve_auto(scan.abi).unsupported_reason ==
                      "frameless_esp",
              "frameless esp: pop sp refuses ABI generation");
    }
}

void guard_switch_extent_and_body() {
    constexpr guest_ea kEntry = 0x00401000u;
    constexpr guest_ea kTable = 0x00401800u;

    // 1) DirectDword positive: recovered table facts + body CFG case edges.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF8, 0x01,                    // cmp eax, 1
            0x77, 0x07,                          // ja default (+12)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                    // default: xor eax,eax; ret
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // case0
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // case1
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kTable, kEntry + 15u);
        write_image_u32(image, kTable + 4u, kEntry + 21u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.gaps.empty(),
              "switch extent direct: complete");
        check(extent.switch_tables.size() == 1,
              "switch extent direct: one table fact");
        if (extent.switch_tables.size() == 1) {
            const SwitchTableFact& fact = extent.switch_tables[0];
            check(fact.site_ea == kEntry + 5u && fact.default_ea == kEntry + 12u &&
                      fact.table_ea == kTable && fact.shape == SwitchShape::DirectDword &&
                      fact.index_reg == 0 && fact.cases.size() == 2,
                  "switch extent direct: fact fields");
            check(fact.cases[0].index == 0 &&
                      fact.cases[0].target_ea == kEntry + 15u &&
                      fact.cases[1].index == 1 &&
                      fact.cases[1].target_ea == kEntry + 21u,
                  "switch extent direct: case map");
        }

        // Body scan: the switch CFG makes the trailing dead ret unreachable,
        // so cfg_closed accepts the unique reachable ret imm.
        const std::vector<u8> dead_code = bytes_of({
            0x83, 0xF8, 0x01, 0x77, 0x07,
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
            0xC2, 0x04, 0x00,  // unreachable ret 4
        });
        CodeRange range;
        range.begin = kEntry;
        range.end = kEntry + static_cast<guest_ea>(dead_code.size());
        range.module = 1;
        BodyFunctionScan with_switch;
        BodyInput input;
        input.entry_ea = kEntry;
        input.hull = std::span<const u8>(dead_code.data(), dead_code.size());
        input.ranges = std::span<const CodeRange>(&range, 1);
        if (extent.switch_tables.size() == 1) {
            input.switch_tables = std::span<const SwitchTableFact>(
                extent.switch_tables.data(), extent.switch_tables.size());
        }
        std::string error;
        check(scan_body_function(input, &with_switch, &error),
              "switch body: scan with facts", error.c_str());
        check(with_switch.abi.has_indirect_jump &&
                  with_switch.abi.ret_imm_unique &&
                  !with_switch.abi.ret_imm_conflict &&
                  with_switch.abi.ret_imm_bytes == 0,
              "switch body: case edges close the CFG");

        BodyFunctionScan without_switch;
        BodyInput plain = input;
        plain.switch_tables = {};
        check(scan_body_function(plain, &without_switch, &error),
              "switch body: scan without facts", error.c_str());
        check(!without_switch.abi.ret_imm_unique &&
                  without_switch.abi.ret_imm_conflict,
              "switch body: no facts keeps the fail-closed indirect CFG");
    }

    // 2) ByteMappedDword with r_new != r_old and an unrelated intermediate.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF9, 0x01,                    // cmp ecx, 1
            0x77, 0x13,                          // ja default (+24)
            0x0F, 0xB6, 0x81, 0x00, 0x18, 0x40, 0x00,  // movzx eax, byte[ecx+bt]
            0xBA, 0x18, 0x00, 0x00, 0x00,        // mov edx, 0x18 (unrelated)
            0xFF, 0x24, 0x85, 0x04, 0x18, 0x40, 0x00,  // jmp [eax*4+dt]
            0x31, 0xD2, 0xC3,                    // default: xor edx,edx; ret
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // v=5 target
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // v=2 target
        });
        write_image_bytes(image, kEntry, code);
        write_image_bytes(image, kTable, {5, 2});
        write_image_u32(image, kTable + 4u, 0xDEADBEEFu);  // v=0 (unused)
        write_image_u32(image, kTable + 12u, kEntry + 33u);  // v=2
        write_image_u32(image, kTable + 24u, kEntry + 27u);  // v=5
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.switch_tables.size() == 1,
              "switch extent bytemap: complete with one fact");
        if (extent.switch_tables.size() == 1) {
            const SwitchTableFact& fact = extent.switch_tables[0];
            check(fact.shape == SwitchShape::ByteMappedDword &&
                      fact.site_ea == kEntry + 17u &&
                      fact.default_ea == kEntry + 24u &&
                      fact.byte_table_ea == kTable &&
                      fact.table_ea == kTable + 4u &&
                      fact.index_reg == 0 && fact.cases.size() == 2,
                  "switch extent bytemap: fact fields");
            check(fact.cases[0].index == 2 &&
                      fact.cases[0].target_ea == kEntry + 33u &&
                      fact.cases[1].index == 5 &&
                      fact.cases[1].target_ea == kEntry + 27u,
                  "switch extent bytemap: only referenced dwords mapped");
        }
    }

    // 3) ByteMappedDword in-place (r_new == r_old).
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF9, 0x01,                    // cmp ecx, 1
            0x77, 0x0E,                          // ja default (+19)
            0x0F, 0xB6, 0x89, 0x00, 0x18, 0x40, 0x00,  // movzx ecx, byte[ecx+bt]
            0xFF, 0x24, 0x8D, 0x04, 0x18, 0x40, 0x00,  // jmp [ecx*4+dt]
            0x31, 0xC0, 0xC3,                    // default
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // v=5 target (offset 22)
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // v=2 target (offset 28)
        });
        write_image_bytes(image, kEntry, code);
        write_image_bytes(image, kTable, {5, 2});
        write_image_u32(image, kTable + 12u, kEntry + 28u);  // v=2
        write_image_u32(image, kTable + 24u, kEntry + 22u);  // v=5
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.switch_tables.size() == 1,
              "switch extent bytemap in-place: complete");
        if (extent.switch_tables.size() == 1) {
            const SwitchTableFact& fact = extent.switch_tables[0];
            check(fact.shape == SwitchShape::ByteMappedDword &&
                      fact.index_reg == 1 && fact.cases.size() == 2 &&
                      fact.cases[0].index == 2 &&
                      fact.cases[0].target_ea == kEntry + 28u &&
                      fact.cases[1].index == 5 &&
                      fact.cases[1].target_ea == kEntry + 22u,
                  "switch extent bytemap in-place: fact fields");
        }
    }

    // 4) Transparent direct trampoline jmp before the switch site.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xFA, 0x01,                    // cmp edx, 1
            0x77, 0x09,                          // ja default (+14)
            0xEB, 0x00,                          // jmp +0 -> switch jmp
            0xFF, 0x24, 0x95, 0x00, 0x18, 0x40, 0x00,  // jmp [edx*4+table]
            0x31, 0xC0, 0xC3,                    // default
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // case0
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // case1
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kTable, kEntry + 17u);
        write_image_u32(image, kTable + 4u, kEntry + 23u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.switch_tables.size() == 1,
              "switch extent trampoline: complete with one fact");
        if (extent.switch_tables.size() == 1) {
            const SwitchTableFact& fact = extent.switch_tables[0];
            check(fact.site_ea == kEntry + 7u &&
                      fact.default_ea == kEntry + 14u &&
                      fact.index_reg == 2 &&
                      fact.cases.size() == 2 &&
                      fact.cases[0].target_ea == kEntry + 17u &&
                      fact.cases[1].target_ea == kEntry + 23u,
                  "switch extent trampoline: fact fields");
        }
    }

    // 5) Negative: no range guard stays an IndirectJmp gap.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF8, 0x01, 0x90,
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kTable, kEntry + 11u);
        write_image_u32(image, kTable + 4u, kEntry + 11u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.switch_tables.empty() && !extent.complete &&
                  has_extent_gap(extent, kEntry + 4u),
              "switch extent no-guard: rejected atomically");
    }

    // 6) Negative: a target outside executable raw-backed bytes rejects.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF8, 0x01, 0x77, 0x07,
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kTable, kEntry + 15u);
        write_image_u32(image, kTable + 4u, 0x00404000u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.switch_tables.empty() && !extent.complete &&
                  has_extent_gap(extent, kEntry + 5u),
              "switch extent out-of-range target: rejected atomically");
    }

    // 7) Negative: table bytes in the writable non-executable .data section.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x83, 0xF8, 0x01, 0x77, 0x07,
            0xFF, 0x24, 0x85, 0x00, 0x32, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, 0x00403200u, kEntry + 15u);
        write_image_u32(image, 0x00403204u, kEntry + 21u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.switch_tables.empty() && !extent.complete &&
                  has_extent_gap(extent, kEntry + 5u),
              "switch extent writable data table: rejected atomically");
    }

    // 8) Negative: cmp imm 0xFFFFFFFF (N would wrap) rejects.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x3D, 0xFF, 0xFF, 0xFF, 0xFF,  // cmp eax, 0xFFFFFFFF
            0x77, 0x07,                    // ja default (+14)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kTable, kEntry + 14u);
        write_image_u32(image, kTable + 4u, kEntry + 14u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.switch_tables.empty() && !extent.complete &&
                  has_extent_gap(extent, kEntry + 7u),
              "switch extent imm 0xFFFFFFFF: rejected atomically");
    }
}

void guard_x87_direct_call_return_propagation() {
    const guest_ea kEntry = 0x00401000u;
    const guest_ea kCallee = 0x00402000u;
    const std::vector<u8> bytes = {
        0xE8, 0xFB, 0x0F, 0x00, 0x00,  // call 0x00402000
        0xC3,                          // ret
    };
    const CodeRange range{kEntry, kEntry + static_cast<u32>(bytes.size())};
    BodyInput input;
    input.entry_ea = kEntry;
    input.hull_base_ea = kEntry;
    input.hull = bytes;
    input.ranges = std::span<const CodeRange>(&range, 1);

    BodyFunctionScan scan_no_effect;
    std::string error;
    check(scan_body_function(input, &scan_no_effect, &error),
          "x87 direct call propagation: baseline scan ok");
    check(!scan_no_effect.abi.returns.x87_net_depth_all_rets_plus1,
          "x87 direct call propagation: without callee effect depth != +1");

    const std::map<guest_ea, CalleeX87Effect> effects = {
        {kCallee, CalleeX87Effect{0, true}},
    };
    BodyFunctionScan scan_with_effect;
    check(scan_body_function(input, &scan_with_effect, &error, &effects),
          "x87 direct call propagation: scan with callee effect ok");
    check(scan_with_effect.abi.returns.x87_net_depth_all_rets_plus1,
          "x87 direct call propagation: with Double callee depth == +1");
}

void guard_alloca_probe_prologue() {
    // 0x00401000: push ebp; mov ebp, esp; mov eax, 0x10020; call 0x004E7480;
    //             mov eax, 1; leave; ret
    // call rel32 = 0x004E7480 - (0x00401000 + 13) = 0x000E6473
    const BodyFunctionScan s = scan_bytes(bytes_of({
        0x55, 0x89, 0xE5, 0xB8, 0x20, 0x00, 0x01, 0x00,
        0xE8, 0x73, 0x64, 0x0E, 0x00,
        0xB8, 0x01, 0x00, 0x00, 0x00, 0xC9, 0xC3,
    }));
    const BodyAbiResolution r = resolve_auto(s.abi);
    check(s.abi.frame == BodyFrameKind::StandardEbp && r.generated,
          "alloca_probe prologue: recognized as StandardEbp and generated");
}

void guard_switch_cmp_reg_const() {
    constexpr guest_ea kEntry = 0x00401000u;
    constexpr guest_ea kTable = 0x00401800u;

    // 1) push 7; sar eax, 4; pop ecx; cmp eax, ecx; ja default; jmp [eax*4+table]
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x6A, 0x07,                                // push 7
            0xC1, 0xF8, 0x04,                          // sar eax, 4
            0x59,                                      // pop ecx
            0x39, 0xC8,                                // cmp eax, ecx
            0x77, 0x07,                                // ja default (+17)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                          // default (+17): xor eax, eax; ret
            0xC3,                                      // case (+20): ret
        });
        write_image_bytes(image, kEntry, code);
        for (u32 i = 0; i < 8; ++i) {
            write_image_u32(image, kTable + i * 4u, kEntry + 20u);
        }
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.gaps.empty() &&
                  extent.switch_tables.size() == 1 &&
                  extent.switch_tables[0].cases.size() == 8,
              "switch cmp reg const (push/pop): recovered 8 cases");
    }

    // 2) mov ecx, 7; cmp eax, ecx; ja default; jmp [eax*4+table]
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0xB9, 0x07, 0x00, 0x00, 0x00,              // mov ecx, 7
            0x39, 0xC8,                                // cmp eax, ecx
            0x77, 0x07,                                // ja default (+16)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                          // default (+16): xor eax, eax; ret
            0xC3,                                      // case (+19): ret
        });
        write_image_bytes(image, kEntry, code);
        for (u32 i = 0; i < 8; ++i) {
            write_image_u32(image, kTable + i * 4u, kEntry + 19u);
        }
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.gaps.empty() &&
                  extent.switch_tables.size() == 1 &&
                  extent.switch_tables[0].cases.size() == 8,
              "switch cmp reg const (mov imm): recovered 8 cases");
    }

    // 3) Negative: non-constant bound_reg (mov ecx, edx; cmp eax, ecx; ja; jmp)
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x89, 0xD1,                                // mov ecx, edx
            0x39, 0xC8,                                // cmp eax, ecx
            0x77, 0x07,                                // ja default (+13)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                          // default (+13)
            0xC3,                                      // case (+16)
        });
        write_image_bytes(image, kEntry, code);
        for (u32 i = 0; i < 8; ++i) {
            write_image_u32(image, kTable + i * 4u, kEntry + 16u);
        }
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.empty(),
              "switch cmp reg const (non-const): rejected");
    }

    // 4) Negative: call between push and pop (push 7; call +0; pop ecx; cmp eax, ecx; ja; jmp)
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        const std::vector<u8> code = bytes_of({
            0x6A, 0x07,                                // push 7
            0xE8, 0x00, 0x00, 0x00, 0x00,              // call next
            0x59,                                      // pop ecx
            0x39, 0xC8,                                // cmp eax, ecx
            0x77, 0x07,                                // ja default (+19)
            0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                          // default (+19)
            0xC3,                                      // case (+22)
        });
        write_image_bytes(image, kEntry, code);
        for (u32 i = 0; i < 8; ++i) {
            write_image_u32(image, kTable + i * 4u, kEntry + 22u);
        }
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.empty(),
              "switch cmp reg const (call between push/pop): rejected");
    }
}

void guard_switch_shared_guard_dominance() {
    constexpr guest_ea kEntry = 0x00401000u;
    constexpr guest_ea kFirstTable = 0x00401800u;
    constexpr guest_ea kSecondTable = 0x00401810u;

    // cmp eax,1; ja default; switch #1 (2 cases); both cases converge on the
    // second switch site, which has two predecessors. The shared `ja` guard's
    // fallthrough dominates the second site and eax is unchanged on every path.
    const std::vector<u8> base = bytes_of({
        0x83, 0xF8, 0x01,                    // cmp eax, 1
        0x77, 0x0C,                          // ja default (+12)
        0xFF, 0x24, 0x85, 0x00, 0x18, 0x40, 0x00,  // jmp [eax*4+0x401800]
        0x90,                                // nop
        0xEB, 0x05,                          // jmp 0x401014
        0xEB, 0x03,                          // jmp 0x401014
        0x31, 0xC0, 0xC3,                    // default: xor eax,eax; ret
        0xFF, 0x24, 0x85, 0x10, 0x18, 0x40, 0x00,  // jmp [eax*4+0x401810]
        0xC3,                                // ret
    });

    // 1) Positive: shared guard dominates the second table site.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        write_image_bytes(image, kEntry, base);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(extent.complete && extent.gaps.empty(),
              "switch shared guard dominance: complete");
        check(extent.switch_tables.size() == 2,
              "switch shared guard dominance: two table facts");
        if (extent.switch_tables.size() == 2) {
            bool found_first = false;
            bool found_second = false;
            for (const SwitchTableFact& fact : extent.switch_tables) {
                if (fact.site_ea == kEntry + 5u) {
                    found_first =
                        fact.shape == SwitchShape::DirectDword &&
                        fact.index_reg == 0 &&
                        fact.table_ea == kFirstTable &&
                        fact.cases.size() == 2;
                } else if (fact.site_ea == kEntry + 20u) {
                    found_second =
                        fact.shape == SwitchShape::DirectDword &&
                        fact.index_reg == 0 &&
                        fact.default_ea == kEntry + 17u &&
                        fact.table_ea == kSecondTable &&
                        fact.cases.size() == 2 &&
                        fact.cases[0].index == 0 &&
                        fact.cases[0].target_ea == kEntry + 27u &&
                        fact.cases[1].index == 1 &&
                        fact.cases[1].target_ea == kEntry + 27u;
                }
            }
            check(found_first,
                  "switch shared guard dominance: first table fact");
            check(found_second,
                  "switch shared guard dominance: second table fact");
        }
    }

    // 2) Negative: index register is written before the second site.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        std::vector<u8> code = base;
        code[12] = 0x40;  // nop -> inc eax
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.size() == 1 &&
                  has_extent_gap(extent, kEntry + 20u),
              "switch shared guard dominance: index write rejected");
    }

    // 3) Negative: a call on the guard-to-site path (caller-saved clobber is
    // not reflected in gpr_write_mask; flow != Call must reject explicitly).
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        std::vector<u8> code = base;
        code[12] = 0xFF;  // 90 EB 05 -> call dword ptr [esp]
        code[13] = 0x14;
        code[14] = 0x24;
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.size() == 1 &&
                  has_extent_gap(extent, kEntry + 20u),
              "switch shared guard dominance: call on path rejected");
    }

    // 4) Negative: the default path bypasses the guard fallthrough and reaches
    // the second site, so the guard does not dominate it.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        std::vector<u8> code = base;
        code[17] = 0xEB;  // 31 C0 C3 -> jmp 0x401014; nop
        code[18] = 0x01;
        code[19] = 0x90;
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.size() == 1 &&
                  has_extent_gap(extent, kEntry + 20u),
              "switch shared guard dominance: non-dominating path rejected");
    }

    // 5) Negative: the bypassing default block is only decoded after the second
    // site is accepted, so the stable-point GRD recheck must reject it.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        std::vector<u8> code = base;
        code[4] = 0x1D;  // ja default 0x401022 (decoded after the second site)
        code[17] = 0xC3;  // dead ret/nop padding at the old default
        code[18] = 0x90;
        code[19] = 0x90;
        code.insert(code.end(), 6u, 0x90u);
        code.push_back(0xEB);  // jmp 0x401014 (bypasses the guard fallthrough)
        code.push_back(0xF0);
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.size() == 1 &&
                  has_extent_gap(extent, kEntry + 20u),
              "switch shared guard dominance: late bypass rejected at "
                  "stable point");
    }

    // 6) Negative: the late default block jumps back to the guard fallthrough
    // address G itself. G still vertex-dominates the site, but the path never
    // traverses the `ja` fallthrough edge, so edge dominance must reject it.
    {
        SyntheticSwitchImage fixture = make_switch_image();
        loader::PeImage& image = fixture.image;
        std::vector<u8> code = base;
        code[4] = 0x1D;  // ja default 0x401022 (decoded after the second site)
        code[17] = 0xC3;  // dead ret/nop padding at the old default
        code[18] = 0x90;
        code[19] = 0x90;
        code.insert(code.end(), 6u, 0x90u);
        code.push_back(0xEB);  // jmp 0x401005 (G, taken branch bypasses fallthrough)
        code.push_back(0xE1);
        write_image_bytes(image, kEntry, code);
        write_image_u32(image, kFirstTable, kEntry + 12u);
        write_image_u32(image, kFirstTable + 4u, kEntry + 15u);
        write_image_u32(image, kSecondTable, kEntry + 27u);
        write_image_u32(image, kSecondTable + 4u, kEntry + 27u);
        const FunctionExtent extent = recover_switch_extent(image, kEntry);
        check(!extent.complete && extent.switch_tables.size() == 1 &&
                  has_extent_gap(extent, kEntry + 20u),
              "switch shared guard dominance: late jump to guard rejected");
    }
}

void guard_fuzzy_sp_aligned_frame() {
    // Positive 1: sub_4B0360 shape (`sub esp, 8` + `lea eax, [ebx+8]` +
    // `retn 4`), plus manual_023 unknown reconfirmation clears
    // esp_stack_unconfirmed and fills stack_offsets={0}.
    {
        const std::vector<u8> code = bytes_of({
            0x53,                                // push ebx
            0x8B, 0xDC,                          // mov ebx, esp
            0x83, 0xEC, 0x08,                    // sub esp, 8
            0x83, 0xE4, 0xF0,                    // and esp, -16
            0x83, 0xC4, 0x04,                    // add esp, 4
            0x55,                                // push ebp
            0x8B, 0x6B, 0x04,                    // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,              // mov [esp+4], ebp
            0x8B, 0xEC,                          // mov ebp, esp
            0x83, 0xEC, 0x10,                    // sub esp, 0x10
            0x56,                                // push esi
            0x8B, 0xF1,                          // mov esi, ecx
            0x8D, 0x43, 0x08,                    // lea eax, [ebx+8]
            0x89, 0x45, 0xFC,                    // mov [ebp-4], eax
            0x5E,                                // pop esi
            0x8B, 0xE5,                          // mov esp, ebp
            0x5D,                                // pop ebp
            0x8B, 0xE3,                          // mov esp, ebx
            0x5B,                                // pop ebx
            0xC2, 0x04, 0x00,                    // retn 4
        });
        const BodyFunctionScan scan = scan_bytes(code);
        check(scan.abi.frame == BodyFrameKind::StandardEbp,
              "fuzzy-sp sub8: StandardEbp");
        check(scan.abi.frame_recognized && scan.abi.fuzzy_sp_aligned,
              "fuzzy-sp sub8: recognized and fuzzy_sp_aligned");
        const BodyAbiResolution res = resolve_auto(scan.abi);
        check(res.generated && res.unsupported_reason.empty(),
              "fuzzy-sp sub8: generated");
        check(res.ecx && !res.edx && !res.ebx && !res.esi && !res.edi,
              "fuzzy-sp sub8: only ecx param");
        check(res.stack_offsets.size() == 1 && res.stack_offsets[0] == 0,
              "fuzzy-sp sub8: stack_offsets={0}");
        check(res.stack_params.size() == 1 &&
                  res.stack_params[0].address_taken,
              "fuzzy-sp sub8: arg0 address_taken");
        check(res.cleanup == CleanupOwner::Callee && res.ret_imm_bytes == 4,
              "fuzzy-sp sub8: Callee ret 4");
        check(res.unknown_reasons.empty(),
              "fuzzy-sp sub8: auto unknown_reasons empty");

        ManualAbiSignature manual;
        manual.group = "manual_023";
        manual.ecx = true;
        manual.cleanup = CleanupOwner::Callee;
        manual.ret_imm_bytes = 4;
        manual.return_unconfirmed = true;
        manual.unknown_reasons = "esp_stack_unconfirmed";
        BodyRegCompletion completion;
        const BodyAbiResolution reconf =
            resolve_body_abi(scan.abi, completion, &manual, true, true);
        check(reconf.generated && reconf.unknown_reasons.empty() &&
                  reconf.stack_offsets.size() == 1 &&
                  reconf.stack_offsets[0] == 0 && reconf.ecx &&
                  reconf.cleanup == CleanupOwner::Callee &&
                  reconf.ret_imm_bytes == 4,
              "fuzzy-sp sub8: manual_023 reconfirmed");
    }
    // Positive 2: __87except shape (hotpatch `mov edi, edi` + `push ecx; push
    // ecx` + `[ebx+8/+0xC/+0x10]` + `ret`): ecx must NOT be inferred.
    {
        const std::vector<u8> code = bytes_of({
            0x8B, 0xFF,                          // mov edi, edi
            0x53,                                // push ebx
            0x8B, 0xDC,                          // mov ebx, esp
            0x51,                                // push ecx
            0x51,                                // push ecx
            0x83, 0xE4, 0xF0,                    // and esp, -16
            0x83, 0xC4, 0x04,                    // add esp, 4
            0x55,                                // push ebp
            0x8B, 0x6B, 0x04,                    // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,              // mov [esp+4], ebp
            0x8B, 0xEC,                          // mov ebp, esp
            0x83, 0xEC, 0x10,                    // sub esp, 0x10
            0x8B, 0x43, 0x08,                    // mov eax, [ebx+8]
            0x03, 0x43, 0x0C,                    // add eax, [ebx+0xC]
            0x03, 0x43, 0x10,                    // add eax, [ebx+0x10]
            0x8B, 0xE5,                          // mov esp, ebp
            0x5D,                                // pop ebp
            0x8B, 0xE3,                          // mov esp, ebx
            0x5B,                                // pop ebx
            0xC3,                                // ret
        });
        const BodyFunctionScan scan = scan_bytes(code);
        check(scan.abi.frame == BodyFrameKind::StandardEbp &&
                  scan.abi.frame_recognized && scan.abi.fuzzy_sp_aligned,
              "fuzzy-sp push-ecx: recognized and fuzzy_sp_aligned");
        const BodyAbiResolution res = resolve_auto(scan.abi);
        check(res.generated && res.unsupported_reason.empty(),
              "fuzzy-sp push-ecx: generated");
        check(!res.ecx && !res.edx && !res.ebx && !res.esi && !res.edi,
              "fuzzy-sp push-ecx: dummy push ecx excluded");
        check(res.stack_offsets.size() == 3 && res.stack_offsets[0] == 0 &&
                  res.stack_offsets[1] == 4 && res.stack_offsets[2] == 8,
              "fuzzy-sp push-ecx: stack_offsets={0,4,8}");
        check(res.cleanup == CleanupOwner::Caller && res.ret_imm_bytes == 0,
              "fuzzy-sp push-ecx: Caller ret 0");
    }
    // Negative 1: body writes EBX -> rejected (Frameless, !fuzzy_sp_aligned).
    {
        const std::vector<u8> code = bytes_of({
            0x53,                                // push ebx
            0x8B, 0xDC,                          // mov ebx, esp
            0x83, 0xEC, 0x08,                    // sub esp, 8
            0x83, 0xE4, 0xF0,                    // and esp, -16
            0x83, 0xC4, 0x04,                    // add esp, 4
            0x55,                                // push ebp
            0x8B, 0x6B, 0x04,                    // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,              // mov [esp+4], ebp
            0x8B, 0xEC,                          // mov ebp, esp
            0x33, 0xDB,                          // xor ebx, ebx
            0x8B, 0xE5,                          // mov esp, ebp
            0x5D,                                // pop ebp
            0x8B, 0xE3,                          // mov esp, ebx
            0x5B,                                // pop ebx
            0xC3,                                // ret
        });
        const BodyFunctionScan scan = scan_bytes(code);
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.fuzzy_sp_aligned,
              "fuzzy-sp ebx write: rejected");
    }
    // Negative 2: `and esp, -16` without `mov ebp, [ebx+4]; mov [esp+4], ebp;
    // mov ebp, esp` -> not fuzzy_sp_aligned.
    {
        const std::vector<u8> code = bytes_of({
            0x53,                                // push ebx
            0x8B, 0xDC,                          // mov ebx, esp
            0x83, 0xEC, 0x08,                    // sub esp, 8
            0x83, 0xE4, 0xF0,                    // and esp, -16
            0x8B, 0xE3,                          // mov esp, ebx
            0x5B,                                // pop ebx
            0xC3,                                // ret
        });
        const BodyFunctionScan scan = scan_bytes(code);
        check(!scan.abi.fuzzy_sp_aligned &&
                  scan.abi.frame == BodyFrameKind::Frameless,
              "fuzzy-sp partial align: rejected");
    }
    // Negative 3: implicit EBX read (`cmpxchg8b [eax]`) -> rejected.
    {
        const std::vector<u8> code = bytes_of({
            0x53,                                // push ebx
            0x8B, 0xDC,                          // mov ebx, esp
            0x83, 0xEC, 0x08,                    // sub esp, 8
            0x83, 0xE4, 0xF0,                    // and esp, -16
            0x83, 0xC4, 0x04,                    // add esp, 4
            0x55,                                // push ebp
            0x8B, 0x6B, 0x04,                    // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,              // mov [esp+4], ebp
            0x8B, 0xEC,                          // mov ebp, esp
            0x0F, 0xC7, 0x08,                    // cmpxchg8b [eax]
            0x8B, 0xE5,                          // mov esp, ebp
            0x5D,                                // pop ebp
            0x8B, 0xE3,                          // mov esp, ebx
            0x5B,                                // pop ebx
            0xC3,                                // ret
        });
        const BodyFunctionScan scan = scan_bytes(code);
        check(scan.abi.frame == BodyFrameKind::Frameless &&
                  !scan.abi.fuzzy_sp_aligned,
              "fuzzy-sp implicit ebx read (cmpxchg8b): rejected");
    }
}

}  // namespace

int main() {
    guard_x87_direct_call_return_propagation();
    guard_unknown_data_instructions();
    guard_fp_stack_arg_type_confirmation();
    guard_stack_slot_width_confirmation();
    guard_ecx_edx_read_before_write();
    guard_branch_entry_live_in();
    guard_noop_idioms();
    guard_push_ecx_dummy();
    guard_caller_completion();
    guard_stack_offsets_and_names();
    guard_ret_cleanup();
    guard_manual_override();
    guard_manual_multi_st0_and_slot_decomposition();
    guard_callee_ret_imm_stack_slots();
    guard_caller_sparse_stack_slots();
    guard_varargs_min_fixed();
    guard_frameless_tail_and_esp();
    guard_entry_stack_tail_inheritance();
    guard_frameless_esp_entry_args();
    guard_multi_range_owner();
    guard_other_unsupported_shapes();
    guard_manual_unknown_reconfirmed();
    guard_return_kind_abi();
    guard_return_facts_scan();
    guard_seh_prolog4_frame();
    guard_eh_prolog3_frame();
    guard_eh_plain_prologue_frame();
    guard_switch_extent_and_body();
    guard_alloca_probe_prologue();
    guard_switch_cmp_reg_const();
    guard_switch_shared_guard_dominance();
    guard_fuzzy_sp_aligned_frame();
    if (g_failures != 0) {
        std::printf("%d of %d guard check(s) failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("age-engine-body-abi guard: all checks passed (%d checks)\n",
                g_checks);
    return 0;
}
