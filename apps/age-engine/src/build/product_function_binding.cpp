// Module 12 build-time glue (slice 02-product-binding).
//
// Orchestrates the 01 roots/map/image, 03 recovered extents, 02 ownership
// manifest + the 02-0c manifest consumer, the one unified 03 analysis +
// AbiFacts projection and the 02 generic ABI inference into one fresh
// FunctionTable. See product_function_binding.h for the full contract. This
// file contains no per-EA / per-name branch and no real-asset EA constant; it
// never emits code and never executes a guest.
#include "build/product_function_binding.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "abi/entry_ownership_table.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/decode.h"
#include "codegen/validator.h"

namespace age::engine::build {
namespace {

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(ea));
    return std::string(buffer);
}

void set_failure(ProductFunctionBindingResult* result, std::string diagnostic) {
    result->ok = false;
    result->table.reset();
    result->manifest = abi::EntryOwnershipManifest{};
    result->ownership_fn_ids.clear();
    result->diagnostics.push_back(std::move(diagnostic));
}

// Copy one normal-code range from executable + raw-backed PE section bytes.
// Never reads virtual tail / non-raw bytes / non-executable sections.
bool copy_code_range(const loader::PeImage& image, const abi::CodeRange& range,
                     std::vector<u8>* out) {
    out->clear();
    if (range.end <= range.begin) {
        return false;
    }
    out->reserve(static_cast<std::size_t>(range.end - range.begin));
    for (guest_ea ea = range.begin; ea < range.end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr || !section->executable()) {
            return false;
        }
        const u64 delta = static_cast<u64>(rva) - section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const u64 offset = static_cast<u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

// Instruction-start EAs of every recovered normal range, re-decoded with the
// shared 03 decoder. A single S2 call site is accepted as evidence only when
// it is one of these boundaries.
bool collect_instruction_boundaries(const loader::PeImage& image,
                                    const codegen::FunctionExtent& extent,
                                    std::set<guest_ea>* out) {
    std::vector<u8> range_bytes;
    for (const abi::CodeRange& range : extent.normal_ranges) {
        if (!copy_code_range(image, range, &range_bytes)) {
            return false;
        }
        guest_ea ea = range.begin;
        std::size_t offset = 0;
        while (offset < range_bytes.size()) {
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(range_bytes.data() + offset,
                                    range_bytes.size() - offset),
                ea);
            if (!decoded.ok() || !decoded.insn.has_value()) {
                break;
            }
            out->insert(ea);
            const u8 length = decoded.insn->length;
            if (length == 0 ||
                offset + static_cast<std::size_t>(length) >
                    range_bytes.size()) {
                break;
            }
            offset += static_cast<std::size_t>(length);
            ea = static_cast<guest_ea>(ea + length);
        }
    }
    return true;
}

// Copy the hull [entry.ea, last_range.end): only executable + raw-backed
// normal-range bytes are copied; gap bytes stay zero and are never decoded
// (the analyzer receives normal_code_windows = entry.ranges).
bool build_hull_code(const loader::PeImage& image,
                     const abi::FunctionEntry& entry,
                     std::vector<u8>* out) {
    if (entry.ranges.empty()) {
        return false;
    }
    if (entry.ranges.front().begin != entry.ea) {
        return false;
    }
    guest_ea hull_end = entry.ranges.front().end;
    for (const abi::CodeRange& range : entry.ranges) {
        if (range.end > hull_end) {
            hull_end = range.end;
        }
    }
    if (hull_end <= entry.ea) {
        return false;
    }
    out->assign(static_cast<std::size_t>(hull_end - entry.ea), 0);
    std::vector<u8> range_bytes;
    for (const abi::CodeRange& range : entry.ranges) {
        if (range.end <= range.begin || range.begin < entry.ea ||
            range.end > hull_end) {
            return false;
        }
        if (!copy_code_range(image, range, &range_bytes)) {
            return false;
        }
        const std::size_t hull_offset =
            static_cast<std::size_t>(range.begin - entry.ea);
        std::copy(range_bytes.begin(), range_bytes.end(), out->begin() + hull_offset);
    }
    return true;
}

// Recover every current boundary EA with other_function_entries = B \ {self}
// (recover_function_extent removes the entry itself internally) and the
// caller's non_normal_windows. Hard failures are simply absent from `out`;
// ownership reports missing/incomplete root extents later.
void recover_extents(const loader::LoadedModule& module, ModuleId module_id,
                     const std::set<guest_ea>& boundaries,
                     const ProductBindingInputs& inputs,
                     std::map<guest_ea, codegen::FunctionExtent>* out) {
    out->clear();
    const std::vector<guest_ea> others(boundaries.begin(), boundaries.end());
    for (guest_ea ea : boundaries) {
        codegen::FunctionExtentInputs extent_inputs;
        extent_inputs.other_function_entries =
            std::span<const guest_ea>(others.data(), others.size());
        extent_inputs.non_normal_windows = inputs.non_normal_windows;
        codegen::FunctionExtent extent;
        std::string error;
        if (codegen::recover_function_extent(*module.image, module_id, ea,
                                             extent_inputs, &extent, &error)) {
            out->emplace(ea, std::move(extent));
        }
    }
}

}  // namespace

ProductFunctionBindingResult build_product_function_table(
    const loader::LoadedModule& module, const ProductBindingInputs& inputs) {
    ProductFunctionBindingResult result;

    // 0. Validate inputs and obtain S2.
    if (module.image == nullptr) {
        set_failure(&result, "product_function_binding: module.image is null");
        return result;
    }
    if (module.map.size == 0 || module.map.base == 0) {
        set_failure(&result,
                    "product_function_binding: module map base/size is missing");
        return result;
    }
    for (const ModuleFnDesc& root : module.roots) {
        if (root.module_id != module.map.module) {
            abi::RootIssue issue;
            issue.code = abi::RootIssueCode::RootInvalid;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = "root module_id does not match module image module";
            result.root_issues.push_back(std::move(issue));
            set_failure(&result,
                        "product_function_binding: root " + hex_ea(root.ea) +
                            " module_id disagrees with the module image");
            return result;
        }
    }

    analysis::DirectCallRootDiscovery discovered_s2;
    const analysis::DirectCallRootDiscovery* s2 = inputs.s2;
    if (s2 == nullptr) {
        std::string error;
        if (!analysis::discover_direct_call_jmp_targets(*module.image,
                                                        &discovered_s2,
                                                        &error)) {
            set_failure(&result,
                        "product_function_binding: S2 discovery failed: " +
                            error);
            return result;
        }
        s2 = &discovered_s2;
    }

    // 1. Fresh single-module table.
    std::unique_ptr<abi::FunctionTable> table =
        std::make_unique<abi::FunctionTable>();

    // 2. Module image.
    {
        abi::RootIssue issue;
        const abi::ModuleImageRange image_range{
            module.map.module, module.map.base, module.map.size};
        if (!table->add_module_image(image_range, &issue)) {
            if (issue.code != abi::RootIssueCode::None) {
                result.root_issues.push_back(issue);
            }
            set_failure(&result,
                        "product_function_binding: add_module_image failed: " +
                            issue.detail);
            return result;
        }
    }

    // 3. Product roots (unique root path; batch atomic).
    {
        const abi::RootRegistrationResult registration =
            table->register_module_functions(module.roots);
        if (!registration.ok) {
            result.root_issues.insert(result.root_issues.end(),
                                      registration.issues.begin(),
                                      registration.issues.end());
            set_failure(&result,
                        "product_function_binding: register_module_functions "
                        "failed");
            return result;
        }
    }

    // 4. Extent policy: B = roots + caller-confirmed extras + the S2
    //    direct-call closure bounded by call_depth. S2 direct-jmp targets are
    //    never auto-confirmed.
    std::set<guest_ea> root_eas;
    for (const ModuleFnDesc& root : module.roots) {
        root_eas.insert(root.ea);
    }
    std::set<guest_ea> extra_eas;
    for (guest_ea ea : inputs.extra_function_entries) {
        extra_eas.insert(ea);
    }
    std::set<guest_ea> confirmed = root_eas;
    confirmed.insert(extra_eas.begin(), extra_eas.end());

    std::set<guest_ea> s2_candidates;
    std::vector<std::pair<guest_ea, guest_ea>> call_edges;
    for (const analysis::FunctionRootCandidate& candidate : s2->candidates) {
        s2_candidates.insert(candidate.ea);
        for (const analysis::DirectBranchEvidence& evidence :
             candidate.evidence) {
            if (evidence.kind == analysis::DirectBranchKind::Call) {
                call_edges.emplace_back(evidence.source_ea,
                                        evidence.target_ea);
            }
        }
    }
    std::sort(call_edges.begin(), call_edges.end());
    std::map<guest_ea, guest_ea> call_site_target;  // one target per call site
    for (const auto& edge : call_edges) {
        call_site_target.emplace(edge.first, edge.second);
    }

    std::map<guest_ea, codegen::FunctionExtent> extents;
    recover_extents(module, module.map.module, confirmed, inputs, &extents);

    std::set<guest_ea> confirmed_by_call;
    for (std::size_t hop = 0;
         hop < static_cast<std::size_t>(inputs.call_depth); ++hop) {
        std::set<guest_ea> boundaries;
        for (const guest_ea ea : confirmed) {
            const auto it = extents.find(ea);
            if (it == extents.end()) {
                continue;
            }
            collect_instruction_boundaries(*module.image, it->second,
                                           &boundaries);
        }
        std::set<guest_ea> pending;
        for (const auto& [site, target] : call_site_target) {
            if (boundaries.find(site) == boundaries.end()) {
                continue;
            }
            if (confirmed.find(target) != confirmed.end()) {
                continue;
            }
            if (s2_candidates.find(target) == s2_candidates.end()) {
                continue;
            }
            // Candidate confirmation requires complete recovery with the
            // current boundary set as other_function_entries.
            const std::vector<guest_ea> others(confirmed.begin(),
                                               confirmed.end());
            codegen::FunctionExtentInputs extent_inputs;
            extent_inputs.other_function_entries =
                std::span<const guest_ea>(others.data(), others.size());
            extent_inputs.non_normal_windows = inputs.non_normal_windows;
            codegen::FunctionExtent extent;
            std::string error;
            if (!codegen::recover_function_extent(
                    *module.image, module.map.module, target, extent_inputs,
                    &extent, &error)) {
                continue;
            }
            if (!extent.complete) {
                continue;
            }
            pending.insert(target);
        }
        if (pending.empty()) {
            break;
        }
        for (const guest_ea target : pending) {
            confirmed.insert(target);
            confirmed_by_call.insert(target);
        }
        recover_extents(module, module.map.module, confirmed, inputs,
                        &extents);
    }

    // Final extents passed to ownership:
    //  - roots: every successful recovery (incomplete included, ownership
    //    classifies it; hard failure is absent -> ExtentMissing);
    //  - extras that are S2 candidates: successful recovery (complete upgrades,
    //    incomplete stays unproven);
    //  - call-discovered confirmed S2 candidates: only complete results;
    //  - other S2 candidates / extras without an ownership source: never passed.
    std::vector<codegen::FunctionExtent> ownership_extents;
    for (const guest_ea ea : confirmed) {
        const auto it = extents.find(ea);
        if (it == extents.end()) {
            continue;
        }
        const bool is_root = root_eas.find(ea) != root_eas.end();
        const bool is_extra = extra_eas.find(ea) != extra_eas.end();
        const bool is_s2 = s2_candidates.find(ea) != s2_candidates.end();
        const bool by_call = confirmed_by_call.find(ea) != confirmed_by_call.end();
        if (is_root) {
            ownership_extents.push_back(it->second);
        } else if (is_extra) {
            // Caller-confirmed extra entries are ownership entries even when
            // they are not S2 direct-call/jmp targets (for example vtable-only
            // targets).
            ownership_extents.push_back(it->second);
        } else if (!is_extra && by_call && it->second.complete) {
            ownership_extents.push_back(it->second);
        }
    }

    // WORKAROUND: ownership entry creation is S2-candidate driven. A
    // caller-confirmed extra that is not an S2 direct-call/jmp target (such as
    // the current WinMain vtable targets referenced only from data) is added
    // here as an S2-shaped candidate with no evidence edges, so ownership can
    // materialize its entry from the recovered extent. No evidence/source is
    // fabricated; extras without a recovered extent are not added.
    analysis::DirectCallRootDiscovery augmented_s2;
    const analysis::DirectCallRootDiscovery* ownership_s2 = s2;
    {
        bool missing_extra = false;
        for (const guest_ea ea : extra_eas) {
            if (s2_candidates.find(ea) == s2_candidates.end() &&
                extents.find(ea) != extents.end()) {
                missing_extra = true;
                break;
            }
        }
        if (missing_extra) {
            augmented_s2 = *s2;
            for (const guest_ea ea : extra_eas) {
                if (s2_candidates.find(ea) != s2_candidates.end() ||
                    extents.find(ea) == extents.end() ||
                    ea < module.map.base) {
                    continue;
                }
                analysis::FunctionRootCandidate candidate;
                candidate.ea = ea;
                candidate.rva = static_cast<u32>(ea - module.map.base);
                augmented_s2.candidates.push_back(std::move(candidate));
            }
            std::sort(augmented_s2.candidates.begin(),
                      augmented_s2.candidates.end(),
                      [](const analysis::FunctionRootCandidate& a,
                         const analysis::FunctionRootCandidate& b) {
                          return a.ea < b.ea;
                      });
            ownership_s2 = &augmented_s2;
        }
    }

    // 5. Ownership manifest (s6 is always nullptr; s3 only as unproven source).
    abi::EntryOwnershipBuildResult ownership = abi::build_entry_ownership(
        module.roots, module.map.module, ownership_s2, inputs.s3, nullptr,
        ownership_extents);
    if (!ownership.ok) {
        result.ownership_issues = std::move(ownership.issues);
        set_failure(&result,
                    "product_function_binding: build_entry_ownership failed");
        return result;
    }

    // 6. Bind through the 02-0c manifest consumer (unproven/edges untouched).
    abi::EntryOwnershipTableResult applied =
        abi::apply_entry_ownership_manifest(*table, module.roots,
                                            ownership.manifest);
    if (!applied.ok) {
        result.root_issues.insert(result.root_issues.end(),
                                  applied.issues.begin(), applied.issues.end());
        set_failure(&result,
                    "product_function_binding: apply_entry_ownership_manifest "
                    "failed");
        return result;
    }
    abi::EntryOwnershipManifest manifest = std::move(ownership.manifest);
    std::vector<FnId> fn_ids = std::move(applied.fn_ids);

    // 7. Per-entry best-effort ABI: hull -> unified analysis -> AbiFacts
    //    projection -> generic inference -> attach. Failure leaves the entry
    //    unresolved and never rolls back other entries.
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        ++result.abi.attempted;
        const abi::OwnershipEntry& oe = manifest.entries[i];
        if (i >= fn_ids.size()) {
            const FnId fn = abi::kInvalidFnId;
            result.abi.unresolved.push_back(fn);
            const std::string message =
                "abi: missing FnId for manifest entry " + hex_ea(oe.ea);
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }
        const FnId fn = fn_ids[i];
        const abi::FunctionEntry* entry = table->find_by_ea(oe.ea);
        if (entry == nullptr || entry->id != fn || entry->module != oe.module) {
            result.abi.unresolved.push_back(fn);
            const std::string message =
                "abi: table entry mismatch for manifest entry " + hex_ea(oe.ea);
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }

        std::vector<u8> hull;
        if (!build_hull_code(*module.image, *entry, &hull)) {
            result.abi.unresolved.push_back(fn);
            const std::string message =
                "abi: unable to copy executable raw-backed hull for " +
                hex_ea(oe.ea);
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }

        // Same input set the old EH adapter forwarded: the entry's recovered
        // normal ranges are the authoritative decode windows; no exclusion
        // windows are invented here.
        codegen::FunctionAnalysisOptions analysis_options;
        analysis_options.normal_ranges =
            std::span<const abi::CodeRange>(entry->ranges.data(),
                                            entry->ranges.size());
        codegen::FunctionAnalysis analysis;
        Diagnostic diagnostic;
        if (!codegen::analyze_function(
                std::span<const u8>(hull.data(), hull.size()), entry->ea,
                analysis_options, &analysis, &diagnostic)) {
            result.abi.unresolved.push_back(fn);
            std::string message = "abi: analyze_function rejected " +
                                  hex_ea(entry->ea) + ": " + diagnostic.code;
            if (diagnostic.form.has_value()) {
                message += " " + *diagnostic.form;
            }
            if (!diagnostic.reason.empty()) {
                message += " " + diagnostic.reason;
            }
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }
        const codegen::AbiFacts facts =
            codegen::abi_facts_from_analysis(analysis);

        abi::GuestAbi guest_abi;
        Diagnostic abi_diagnostic;
        if (!abi::infer_generic_abi_from_facts(
                facts, entry->ea, inputs.ecx_role_policy,
                inputs.fixed_ecx_role, &guest_abi, &abi_diagnostic,
                /*allow_tail_jump=*/true)) {
            result.abi.unresolved.push_back(fn);
            std::string message = "abi: generic inference rejected " +
                                  hex_ea(entry->ea) + ": " +
                                  abi_diagnostic.code;
            if (abi_diagnostic.form.has_value()) {
                message += " " + *abi_diagnostic.form;
            }
            if (!abi_diagnostic.reason.empty()) {
                message += " " + abi_diagnostic.reason;
            }
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }

        abi::RootIssue issue;
        if (!table->attach_function_abi(fn, guest_abi, &issue)) {
            result.abi.unresolved.push_back(fn);
            if (issue.code != abi::RootIssueCode::None) {
                result.root_issues.push_back(issue);
            }
            const std::string message =
                "abi: attach_function_abi failed for " + hex_ea(entry->ea) +
                ": " + issue.detail;
            result.abi.diagnostics.push_back(message);
            result.diagnostics.push_back(message);
            continue;
        }
        ++result.abi.attached;
    }

    // 8. Deliver only at the very end (no half table on any failure).
    result.ok = true;
    result.table = std::move(table);
    result.manifest = std::move(manifest);
    result.ownership_fn_ids = std::move(fn_ids);
    return result;
}

}  // namespace age::engine::build
