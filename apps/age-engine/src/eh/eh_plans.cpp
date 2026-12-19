#include "eh/eh_plans.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace age::engine::eh {

const char* eh_plan_function_role_name(EhPlanFunctionRole role) noexcept {
    switch (role) {
        case EhPlanFunctionRole::CxxTryCatch:
            return "CxxTryCatch";
        case EhPlanFunctionRole::CxxCleanupOnly:
            return "CxxCleanupOnly";
        case EhPlanFunctionRole::CxxUnknown:
            return "CxxUnknown";
    }
    return "CxxUnknown";
}

const char* seh4_scope_kind_name(Seh4ScopeKind kind) noexcept {
    switch (kind) {
        case Seh4ScopeKind::Cleanup:
            return "Cleanup";
        case Seh4ScopeKind::Filtered:
            return "Filtered";
    }
    return "Cleanup";
}

const char* funclet_kind_name(FuncletKind kind) noexcept {
    switch (kind) {
        case FuncletKind::UnwindAction:
            return "UnwindAction";
        case FuncletKind::Handler:
            return "Handler";
    }
    return "Handler";
}

namespace {

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%X",
                  static_cast<unsigned>(ea));
    return std::string(buffer);
}

void finish_diagnostics(std::vector<std::string>* diagnostics) {
    std::sort(diagnostics->begin(), diagnostics->end());
    diagnostics->erase(std::unique(diagnostics->begin(), diagnostics->end()),
                       diagnostics->end());
}

void normalize_sources(std::vector<EhStartSource>* sources) {
    std::sort(sources->begin(), sources->end(),
              [](EhStartSource left, EhStartSource right) {
                  return static_cast<int>(left) < static_cast<int>(right);
              });
    sources->erase(std::unique(sources->begin(), sources->end()),
                   sources->end());
}

// ---------------------------------------------------------------------------
// Equality (content identity) for duplicate/conflict detection.
// ---------------------------------------------------------------------------

bool same_handler_stub_link(const EhHandlerStubLink& a,
                            const EhHandlerStubLink& b) {
    return a.handler_stub_ea == b.handler_stub_ea &&
           a.has_transfer_target == b.has_transfer_target &&
           a.transfer_target_ea == b.transfer_target_ea &&
           a.resolved_via_import == b.resolved_via_import &&
           a.has_import_slot == b.has_import_slot &&
           a.import_slot_ea == b.import_slot_ea &&
           a.import_dll == b.import_dll &&
           a.import_symbol == b.import_symbol;
}

bool same_owner(const EhOwnerCandidate& a, const EhOwnerCandidate& b) {
    return a.funcinfo_ea == b.funcinfo_ea &&
           a.registration_anchor_ea == b.registration_anchor_ea &&
           a.registered_handler_ea == b.registered_handler_ea &&
           a.handler_stub_ea == b.handler_stub_ea &&
           a.registration_kind == b.registration_kind &&
           a.resolved == b.resolved && a.reason == b.reason;
}

bool same_funcinfo(const EhFuncInfoRecord& a, const EhFuncInfoRecord& b) {
    if (a.funcinfo_ea != b.funcinfo_ea || a.rva != b.rva ||
        a.section_index != b.section_index ||
        a.section_name != b.section_name || a.magic != b.magic ||
        a.magic_number != b.magic_number || a.bbt_flags != b.bbt_flags ||
        a.max_state != b.max_state || a.unwind_map_ea != b.unwind_map_ea ||
        a.n_try_blocks != b.n_try_blocks ||
        a.try_block_map_ea != b.try_block_map_ea ||
        a.n_ip_map_entries != b.n_ip_map_entries ||
        a.ip_to_state_map_ea != b.ip_to_state_map_ea ||
        a.es_type_list_ea != b.es_type_list_ea || a.eh_flags != b.eh_flags ||
        a.parsed != b.parsed || a.rejection != b.rejection ||
        a.reason != b.reason ||
        a.handler_stubs.size() != b.handler_stubs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.handler_stubs.size(); ++i) {
        if (!same_handler_stub_link(a.handler_stubs[i], b.handler_stubs[i])) {
            return false;
        }
    }
    return true;
}

bool same_unwind(const EhUnwindMapEntry& a, const EhUnwindMapEntry& b) {
    return a.funcinfo_ea == b.funcinfo_ea && a.index == b.index &&
           a.to_state == b.to_state && a.action_ea == b.action_ea &&
           a.action_executable == b.action_executable;
}

bool same_try(const EhTryBlockRecord& a, const EhTryBlockRecord& b) {
    return a.funcinfo_ea == b.funcinfo_ea && a.index == b.index &&
           a.try_low == b.try_low && a.try_high == b.try_high &&
           a.catch_high == b.catch_high && a.n_catches == b.n_catches &&
           a.handler_array_ea == b.handler_array_ea;
}

bool same_handler_record(const EhHandlerRecord& a,
                         const EhHandlerRecord& b) {
    return a.funcinfo_ea == b.funcinfo_ea &&
           a.try_block_index == b.try_block_index &&
           a.handler_index == b.handler_index &&
           a.handler_type_ea == b.handler_type_ea &&
           a.adjectives == b.adjectives &&
           a.type_descriptor_ea == b.type_descriptor_ea &&
           a.disp_catch_obj == b.disp_catch_obj &&
           a.address_of_handler_ea == b.address_of_handler_ea &&
           a.catch_all == b.catch_all;
}

bool same_scope_record(const Seh4ScopeRecord& a, const Seh4ScopeRecord& b) {
    return a.scope_table_ea == b.scope_table_ea &&
           a.record_ea == b.record_ea && a.index == b.index &&
           a.enclosing_level == b.enclosing_level &&
           a.enclosing_terminal == b.enclosing_terminal &&
           a.filter_ea == b.filter_ea && a.handler_ea == b.handler_ea &&
           a.filter_present == b.filter_present &&
           a.filter_executable == b.filter_executable &&
           a.handler_executable == b.handler_executable &&
           a.depth == b.depth;
}

bool same_terminator(const Seh4ScopeTerminator& a,
                     const Seh4ScopeTerminator& b) {
    return a.present == b.present && a.record_ea == b.record_ea &&
           a.index == b.index &&
           a.raw_enclosing_level == b.raw_enclosing_level &&
           a.raw_filter_ea == b.raw_filter_ea &&
           a.raw_handler_ea == b.raw_handler_ea &&
           a.rejection == b.rejection && a.reason == b.reason;
}

bool same_table(const Seh4ScopeTable& a, const Seh4ScopeTable& b) {
    if (a.scope_table_ea != b.scope_table_ea || a.rva != b.rva ||
        a.section_index != b.section_index ||
        a.section_name != b.section_name || a.status != b.status ||
        a.rejection != b.rejection || a.reason != b.reason ||
        a.count_basis != b.count_basis ||
        a.header_valid != b.header_valid || a.record_count != b.record_count ||
        a.filtered_count != b.filtered_count ||
        a.cleanup_count != b.cleanup_count || a.max_depth != b.max_depth ||
        a.frame_anchors != b.frame_anchors ||
        a.records.size() != b.records.size() ||
        !same_terminator(a.terminator, b.terminator)) {
        return false;
    }
    for (std::size_t i = 0; i < 4; ++i) {
        if (a.header.raw[i] != b.header.raw[i]) {
            return false;
        }
    }
    if (a.header.gs_cookie_offset != b.header.gs_cookie_offset ||
        a.header.gs_cookie_xor_offset != b.header.gs_cookie_xor_offset ||
        a.header.eh_cookie_offset != b.header.eh_cookie_offset ||
        a.header.eh_cookie_xor_offset != b.header.eh_cookie_xor_offset) {
        return false;
    }
    for (std::size_t i = 0; i < a.records.size(); ++i) {
        if (!same_scope_record(a.records[i], b.records[i])) {
            return false;
        }
    }
    return true;
}

bool same_frame(const Seh4ScopeFrame& a, const Seh4ScopeFrame& b) {
    return a.anchor_ea == b.anchor_ea && a.kind == b.kind &&
           a.inline_frame == b.inline_frame &&
           a.scope_table_ea == b.scope_table_ea &&
           a.handler_ea == b.handler_ea &&
           a.has_recognition_evidence == b.has_recognition_evidence &&
           a.has_metadata_evidence == b.has_metadata_evidence &&
           a.status == b.status && a.rejection == b.rejection &&
           a.reason == b.reason && a.has_table == b.has_table &&
           a.table_index == b.table_index &&
           a.record_count == b.record_count &&
           a.filtered_count == b.filtered_count &&
           a.cleanup_count == b.cleanup_count && a.max_depth == b.max_depth &&
           a.filter_eas == b.filter_eas && a.cleanup_eas == b.cleanup_eas;
}

bool same_window(const EhWindowCandidate& a, const EhWindowCandidate& b) {
    return a.kind == b.kind && a.anchor_ea == b.anchor_ea &&
           a.funcinfo_ea == b.funcinfo_ea &&
           a.registration_anchor_ea == b.registration_anchor_ea &&
           a.registered_handler_ea == b.registered_handler_ea &&
           a.handler_stub_ea == b.handler_stub_ea &&
           a.registration_kind == b.registration_kind &&
           a.has_registration_kind == b.has_registration_kind &&
           a.registration_resolved == b.registration_resolved &&
           a.has_recognition_evidence == b.has_recognition_evidence &&
           a.has_metadata_evidence == b.has_metadata_evidence &&
           a.linked_owner_anchors == b.linked_owner_anchors &&
           a.owner_windows_on_funcinfo == b.owner_windows_on_funcinfo &&
           a.shared_funcinfo == b.shared_funcinfo &&
           a.seh4_inline_frame == b.seh4_inline_frame &&
           a.seh4_scope_table_ea == b.seh4_scope_table_ea &&
           a.seh4_handler_ea == b.seh4_handler_ea &&
           a.seh4_has_scope_table == b.seh4_has_scope_table &&
           a.seh4_scope_status == b.seh4_scope_status &&
           a.seh4_record_count == b.seh4_record_count &&
           a.status == b.status && a.mapping_rule == b.mapping_rule &&
           a.candidate_start_ea == b.candidate_start_ea &&
           a.candidate_start_sources == b.candidate_start_sources &&
           a.preceding_start_count == b.preceding_start_count &&
           a.evidence_records == b.evidence_records;
}

// ---------------------------------------------------------------------------
// Normalized inputs (deduplicated, sorted; conflicts are hard errors).
// ---------------------------------------------------------------------------

struct NormalizedMetadata {
    std::vector<EhOwnerCandidate> owners;         // ascending anchor
    std::vector<EhFuncInfoRecord> func_infos;     // ascending EA
    std::vector<EhUnwindMapEntry> unwind;         // ascending (EA, index)
    std::vector<EhTryBlockRecord> tries;          // ascending (EA, index)
    std::vector<EhHandlerRecord> handlers;        // ascending (EA, try, handler)
};

bool normalize_metadata(const EhFuncInfoManifest& in,
                        NormalizedMetadata* out, std::string* error) {
    // Owner candidates: key = registration anchor.
    {
        std::map<guest_ea, EhOwnerCandidate> by_anchor;
        for (const EhOwnerCandidate& owner : in.owner_candidates) {
            auto it = by_anchor.find(owner.registration_anchor_ea);
            if (it != by_anchor.end()) {
                if (!same_owner(it->second, owner)) {
                    *error = "conflicting owner_candidate records for "
                             "registration_anchor_ea " +
                             hex_ea(owner.registration_anchor_ea);
                    return false;
                }
                continue;
            }
            by_anchor.emplace(owner.registration_anchor_ea, owner);
        }
        for (const auto& entry : by_anchor) {
            out->owners.push_back(entry.second);
        }
    }
    // FuncInfo records: key = FuncInfo EA.
    {
        std::map<guest_ea, EhFuncInfoRecord> by_ea;
        for (const EhFuncInfoRecord& record : in.func_infos) {
            auto it = by_ea.find(record.funcinfo_ea);
            if (it != by_ea.end()) {
                if (!same_funcinfo(it->second, record)) {
                    *error = "conflicting func_infos records for funcinfo_ea " +
                             hex_ea(record.funcinfo_ea);
                    return false;
                }
                continue;
            }
            by_ea.emplace(record.funcinfo_ea, record);
        }
        for (const auto& entry : by_ea) {
            out->func_infos.push_back(entry.second);
        }
    }
    // Unwind entries: key = (FuncInfo EA, index).
    {
        std::map<std::pair<guest_ea, u32>, EhUnwindMapEntry> by_key;
        for (const EhUnwindMapEntry& entry : in.unwind_entries) {
            const auto key = std::make_pair(entry.funcinfo_ea, entry.index);
            auto it = by_key.find(key);
            if (it != by_key.end()) {
                if (!same_unwind(it->second, entry)) {
                    *error = "conflicting unwind_entries for funcinfo_ea " +
                             hex_ea(entry.funcinfo_ea) + " index " +
                             std::to_string(entry.index);
                    return false;
                }
                continue;
            }
            by_key.emplace(key, entry);
        }
        for (const auto& entry : by_key) {
            out->unwind.push_back(entry.second);
        }
    }
    // Try blocks: key = (FuncInfo EA, index).
    {
        std::map<std::pair<guest_ea, u32>, EhTryBlockRecord> by_key;
        for (const EhTryBlockRecord& try_block : in.try_blocks) {
            const auto key =
                std::make_pair(try_block.funcinfo_ea, try_block.index);
            auto it = by_key.find(key);
            if (it != by_key.end()) {
                if (!same_try(it->second, try_block)) {
                    *error = "conflicting try_blocks for funcinfo_ea " +
                             hex_ea(try_block.funcinfo_ea) + " index " +
                             std::to_string(try_block.index);
                    return false;
                }
                continue;
            }
            by_key.emplace(key, try_block);
        }
        for (const auto& entry : by_key) {
            out->tries.push_back(entry.second);
        }
    }
    // Handlers: key = (FuncInfo EA, try block index, handler index).
    {
        std::map<std::tuple<guest_ea, u32, u32>, EhHandlerRecord> by_key;
        for (const EhHandlerRecord& handler : in.handlers) {
            const auto key = std::make_tuple(handler.funcinfo_ea,
                                             handler.try_block_index,
                                             handler.handler_index);
            auto it = by_key.find(key);
            if (it != by_key.end()) {
                if (!same_handler_record(it->second, handler)) {
                    *error = "conflicting handlers for funcinfo_ea " +
                             hex_ea(handler.funcinfo_ea) + " try_block_index " +
                             std::to_string(handler.try_block_index) +
                             " handler_index " +
                             std::to_string(handler.handler_index);
                    return false;
                }
                continue;
            }
            by_key.emplace(key, handler);
        }
        for (const auto& entry : by_key) {
            out->handlers.push_back(entry.second);
        }
    }
    return true;
}

struct NormalizedSeh4 {
    std::vector<Seh4ScopeTable> tables;  // unique, ascending table EA
    std::vector<Seh4ScopeFrame> frames;  // ascending frame anchor
    std::vector<std::size_t> old_to_new;  // input table index -> tables index
    std::size_t source_table_count = 0;
};

Seh4ScopeTable normalized_table(const Seh4ScopeTable& in) {
    Seh4ScopeTable table = in;
    std::sort(table.records.begin(), table.records.end(),
              [](const Seh4ScopeRecord& left, const Seh4ScopeRecord& right) {
                  return left.index < right.index;
              });
    std::sort(table.frame_anchors.begin(), table.frame_anchors.end());
    table.frame_anchors.erase(
        std::unique(table.frame_anchors.begin(), table.frame_anchors.end()),
        table.frame_anchors.end());
    return table;
}

bool normalize_seh4(const Seh4ScopeManifest& in, NormalizedSeh4* out,
                    std::string* error) {
    out->source_table_count = in.tables.size();
    {
        std::map<guest_ea, Seh4ScopeTable> by_ea;
        for (const Seh4ScopeTable& raw : in.tables) {
            Seh4ScopeTable table = normalized_table(raw);
            auto it = by_ea.find(table.scope_table_ea);
            if (it != by_ea.end()) {
                if (!same_table(it->second, table)) {
                    *error = "conflicting SEH4 scope tables for scope_table_ea " +
                             hex_ea(table.scope_table_ea);
                    return false;
                }
                continue;
            }
            by_ea.emplace(table.scope_table_ea, std::move(table));
        }
        std::map<guest_ea, std::size_t> ea_index;
        for (const auto& entry : by_ea) {
            ea_index[entry.first] = out->tables.size();
            out->tables.push_back(entry.second);
        }
        out->old_to_new.assign(in.tables.size(), 0);
        for (std::size_t i = 0; i < in.tables.size(); ++i) {
            const auto it = ea_index.find(in.tables[i].scope_table_ea);
            out->old_to_new[i] = it == ea_index.end() ? out->tables.size()
                                                      : it->second;
        }
    }
    {
        std::map<guest_ea, Seh4ScopeFrame> by_anchor;
        for (const Seh4ScopeFrame& raw : in.frames) {
            Seh4ScopeFrame frame = raw;
            std::sort(frame.filter_eas.begin(), frame.filter_eas.end());
            frame.filter_eas.erase(
                std::unique(frame.filter_eas.begin(), frame.filter_eas.end()),
                frame.filter_eas.end());
            std::sort(frame.cleanup_eas.begin(), frame.cleanup_eas.end());
            frame.cleanup_eas.erase(
                std::unique(frame.cleanup_eas.begin(), frame.cleanup_eas.end()),
                frame.cleanup_eas.end());
            auto it = by_anchor.find(frame.anchor_ea);
            if (it != by_anchor.end()) {
                if (!same_frame(it->second, frame)) {
                    *error = "conflicting SEH4 frames for anchor_ea " +
                             hex_ea(frame.anchor_ea);
                    return false;
                }
                continue;
            }
            by_anchor.emplace(frame.anchor_ea, std::move(frame));
        }
        for (const auto& entry : by_anchor) {
            out->frames.push_back(entry.second);
        }
    }
    return true;
}

bool normalize_windows(const EhWindowManifest& in,
                       std::vector<EhWindowCandidate>* out,
                       std::string* error) {
    std::map<std::tuple<int, guest_ea, guest_ea>, EhWindowCandidate> by_key;
    for (const EhWindowCandidate& raw : in.windows) {
        EhWindowCandidate window = raw;
        normalize_sources(&window.candidate_start_sources);
        std::sort(window.linked_owner_anchors.begin(),
                  window.linked_owner_anchors.end());
        window.linked_owner_anchors.erase(
            std::unique(window.linked_owner_anchors.begin(),
                        window.linked_owner_anchors.end()),
            window.linked_owner_anchors.end());
        const auto key = std::make_tuple(
            static_cast<int>(window.kind), window.anchor_ea, window.funcinfo_ea);
        auto it = by_key.find(key);
        if (it != by_key.end()) {
            if (!same_window(it->second, window)) {
                *error = "conflicting window candidates for kind " +
                         std::string(eh_window_kind_name(window.kind)) +
                         " anchor_ea " + hex_ea(window.anchor_ea) +
                         " funcinfo_ea " + hex_ea(window.funcinfo_ea);
                return false;
            }
            continue;
        }
        by_key.emplace(key, std::move(window));
    }
    for (const auto& entry : by_key) {
        out->push_back(entry.second);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Derivation helpers.
// ---------------------------------------------------------------------------

const EhFuncInfoRecord* find_funcinfo_record(
    const std::vector<EhFuncInfoRecord>& func_infos, guest_ea funcinfo_ea) {
    for (const EhFuncInfoRecord& record : func_infos) {
        if (record.funcinfo_ea == funcinfo_ea) {
            return &record;
        }
    }
    return nullptr;
}

void add_funclet(EhFunctionPlan* plan, FuncletKind kind, guest_ea ea) {
    FuncletPlan funclet;
    funclet.ea = ea;
    funclet.owner_candidate_anchor_ea = plan->owner_candidate_anchor_ea;
    funclet.kind = kind;
    plan->funclets.push_back(funclet);
}

bool is_cxx_owner_window_kind(EhWindowKind kind) {
    return kind == EhWindowKind::CxxTryOwner ||
           kind == EhWindowKind::CxxCleanupOwner ||
           kind == EhWindowKind::CxxUnknownOwner;
}

bool role_matches_window_kind(EhPlanFunctionRole role, EhWindowKind kind) {
    switch (role) {
        case EhPlanFunctionRole::CxxTryCatch:
            return kind == EhWindowKind::CxxTryOwner;
        case EhPlanFunctionRole::CxxCleanupOnly:
            return kind == EhWindowKind::CxxCleanupOwner;
        case EhPlanFunctionRole::CxxUnknown:
            return kind == EhWindowKind::CxxUnknownOwner;
    }
    return false;
}

void copy_window_ref(const EhWindowCandidate& source, EhWindowRef* target) {
    target->has_window = true;
    target->window_kind = source.kind;
    target->window_status = source.status;
    target->mapping_rule = source.mapping_rule;
    target->window_anchor_ea = source.anchor_ea;
    target->candidate_start_ea = source.candidate_start_ea;
    target->preceding_start_count = source.preceding_start_count;
    target->candidate_start_sources = source.candidate_start_sources;
    normalize_sources(&target->candidate_start_sources);
}

void build_cxx_plan(const EhOwnerCandidate& owner,
                    const NormalizedMetadata& metadata,
                    EhFunctionPlan* plan) {
    plan->owner_candidate_anchor_ea = owner.registration_anchor_ea;
    plan->owner_resolved = owner.resolved;
    plan->owner_reason = owner.reason;
    plan->funcinfo_ea = owner.funcinfo_ea;
    plan->registration_kind = owner.registration_kind;
    plan->registered_handler_ea = owner.registered_handler_ea;
    plan->handler_stub_ea = owner.handler_stub_ea;

    if (!owner.resolved) {
        plan->diagnostics.push_back(
            owner.reason.empty() ? std::string("owner_unresolved")
                                 : "owner_unresolved: " + owner.reason);
    }

    const EhFuncInfoRecord* fi = nullptr;
    if (owner.funcinfo_ea != 0) {
        fi = find_funcinfo_record(metadata.func_infos, owner.funcinfo_ea);
    }
    bool effectively_parsed = false;
    if (fi != nullptr) {
        plan->funcinfo_record_found = true;
        plan->magic_number = fi->magic_number;
        plan->bbt_flags = fi->bbt_flags;
        plan->max_state = fi->max_state;
        plan->eh_flags = fi->eh_flags;
        plan->metadata_rejection = fi->rejection;
        plan->metadata_reason = fi->reason;
        effectively_parsed =
            fi->parsed && fi->rejection == EhMetadataRejection::None &&
            fi->reason.empty();
        plan->funcinfo_parsed = effectively_parsed;
        if (!effectively_parsed) {
            std::string diagnostic =
                "funcinfo_record_not_parsed: rejection=" +
                std::string(eh_metadata_rejection_name(fi->rejection)) +
                " parsed=" + (fi->parsed ? "1" : "0");
            if (!fi->reason.empty()) {
                diagnostic += " reason=" + fi->reason;
            }
            plan->diagnostics.push_back(std::move(diagnostic));
        }
    } else {
        plan->diagnostics.push_back("funcinfo_record_missing: funcinfo_ea=" +
                                    hex_ea(owner.funcinfo_ea));
    }

    // Role is derived only for a resolved owner with an effectively parsed
    // FuncInfo record. Empty vectors must never be read as cleanup-only.
    if (owner.resolved && fi != nullptr && effectively_parsed) {
        plan->role = fi->n_try_blocks > 0 ? EhPlanFunctionRole::CxxTryCatch
                                          : EhPlanFunctionRole::CxxCleanupOnly;
    } else {
        plan->role = EhPlanFunctionRole::CxxUnknown;
    }

    if (!effectively_parsed) {
        finish_diagnostics(&plan->diagnostics);
        return;
    }

    // Flat entries contribute only for effectively parsed FuncInfo records.
    for (const EhUnwindMapEntry& entry : metadata.unwind) {
        if (entry.funcinfo_ea != owner.funcinfo_ea) {
            continue;
        }
        EhUnwindPlan unwind_plan;
        unwind_plan.index = entry.index;
        unwind_plan.to_state = entry.to_state;
        unwind_plan.action_ea = entry.action_ea;
        unwind_plan.has_action = entry.action_ea != 0;
        unwind_plan.action_executable = entry.action_executable;
        plan->unwind.push_back(unwind_plan);
        if (entry.action_ea != 0) {
            add_funclet(plan, FuncletKind::UnwindAction, entry.action_ea);
            if (!entry.action_executable) {
                plan->diagnostics.push_back(
                    "unwind_action_not_executable: index=" +
                    std::to_string(entry.index) + " ea=" +
                    hex_ea(entry.action_ea));
            }
        }
    }

    std::set<u32> try_indices;
    for (const EhTryBlockRecord& try_block : metadata.tries) {
        if (try_block.funcinfo_ea != owner.funcinfo_ea) {
            continue;
        }
        try_indices.insert(try_block.index);
        EhTryPlan try_plan;
        try_plan.index = try_block.index;
        try_plan.try_low = try_block.try_low;
        try_plan.try_high = try_block.try_high;
        try_plan.catch_high = try_block.catch_high;
        for (const EhHandlerRecord& handler : metadata.handlers) {
            if (handler.funcinfo_ea != owner.funcinfo_ea ||
                handler.try_block_index != try_block.index) {
                continue;
            }
            EhHandlerPlan handler_plan;
            handler_plan.adjectives = handler.adjectives;
            handler_plan.handler_type_ea = handler.handler_type_ea;
            handler_plan.type_descriptor_ea = handler.type_descriptor_ea;
            handler_plan.disp_catch_obj = handler.disp_catch_obj;
            handler_plan.address_of_handler_ea = handler.address_of_handler_ea;
            handler_plan.catch_all = handler.catch_all;
            handler_plan.is_std_dotdot = (handler.adjectives & 0x40u) != 0;
            try_plan.handlers.push_back(handler_plan);
            if (handler.address_of_handler_ea != 0) {
                add_funclet(plan, FuncletKind::Handler,
                            handler.address_of_handler_ea);
            } else {
                plan->diagnostics.push_back(
                    "handler_address_missing: try_index=" +
                    std::to_string(handler.try_block_index) + " handler_index=" +
                    std::to_string(handler.handler_index));
            }
        }
        // Handlers were iterated in ascending (try, handler) order.
        plan->tries.push_back(std::move(try_plan));
    }
    // Handlers whose try_block_index has no try block record stay visible as a
    // record-level diagnostic instead of being silently dropped.
    for (const EhHandlerRecord& handler : metadata.handlers) {
        if (handler.funcinfo_ea != owner.funcinfo_ea) {
            continue;
        }
        if (try_indices.find(handler.try_block_index) == try_indices.end()) {
            plan->diagnostics.push_back(
                "handler_try_missing: try_index=" +
                std::to_string(handler.try_block_index) + " handler_index=" +
                std::to_string(handler.handler_index));
        }
    }

    // Funclet normalization: (kind, ea) dedupe, deterministic order.
    std::sort(plan->funclets.begin(), plan->funclets.end(),
              [](const FuncletPlan& left, const FuncletPlan& right) {
                  if (left.kind != right.kind) {
                      return static_cast<int>(left.kind) <
                             static_cast<int>(right.kind);
                  }
                  return left.ea < right.ea;
              });
    plan->funclets.erase(
        std::unique(plan->funclets.begin(), plan->funclets.end(),
                    [](const FuncletPlan& left, const FuncletPlan& right) {
                        return left.kind == right.kind && left.ea == right.ea;
                    }),
        plan->funclets.end());

    finish_diagnostics(&plan->diagnostics);
}

void attach_cxx_windows(const std::vector<EhWindowCandidate>& windows,
                        EhPlanManifest* plans) {
    for (EhFunctionPlan& plan : plans->functions) {
        const EhWindowCandidate* match = nullptr;
        const EhWindowCandidate* conflict = nullptr;
        for (const EhWindowCandidate& window : windows) {
            if (!is_cxx_owner_window_kind(window.kind)) {
                continue;
            }
            if (window.anchor_ea != plan.owner_candidate_anchor_ea ||
                window.funcinfo_ea != plan.funcinfo_ea) {
                continue;
            }
            if (role_matches_window_kind(plan.role, window.kind)) {
                match = &window;
                break;
            }
            if (conflict == nullptr) {
                conflict = &window;
            }
        }
        if (match != nullptr) {
            copy_window_ref(*match, &plan.window);
        } else if (conflict != nullptr) {
            plan.diagnostics.push_back(
                "window_kind_role_conflict: kind=" +
                std::string(eh_window_kind_name(conflict->kind)) + " role=" +
                eh_plan_function_role_name(plan.role) + " window_anchor_ea=" +
                hex_ea(conflict->anchor_ea));
            finish_diagnostics(&plan.diagnostics);
        }
    }
}

void attach_seh4_windows(const std::vector<EhWindowCandidate>& windows,
                         EhPlanManifest* plans) {
    for (Seh4FramePlan& frame : plans->seh4_frames) {
        for (const EhWindowCandidate& window : windows) {
            if (window.kind != EhWindowKind::Seh4Frame) {
                continue;
            }
            if (window.anchor_ea != frame.frame_anchor_ea) {
                continue;
            }
            // Windows are sorted by (kind, anchor, funcinfo); SEH4 windows
            // carry funcinfo 0 and are matched by kind + anchor only.
            copy_window_ref(window, &frame.window);
            break;
        }
    }
}

void build_seh4_plan(const Seh4ScopeFrame& frame,
                     const EhRecognitionManifest& recognition,
                     const NormalizedSeh4& seh4, Seh4FramePlan* plan) {
    plan->frame_anchor_ea = frame.anchor_ea;
    plan->frame_kind = frame.kind;
    plan->scope_table_ea = frame.scope_table_ea;
    plan->has_table = frame.has_table;
    plan->shared_handler_ea = frame.handler_ea;
    plan->frame_status = frame.status;
    plan->frame_rejection = frame.rejection;
    plan->frame_reason = frame.reason;

    if (frame.status != Seh4ScopeStatus::Parsed ||
        frame.rejection != Seh4ScopeRejection::None ||
        !frame.reason.empty()) {
        std::string diagnostic =
            "seh4_frame_not_parsed: status=" +
            std::string(seh4_scope_status_name(frame.status)) +
            " rejection=" +
            std::string(seh4_scope_rejection_name(frame.rejection));
        if (!frame.reason.empty()) {
            diagnostic += " reason=" + frame.reason;
        }
        plan->diagnostics.push_back(std::move(diagnostic));
    }

    // Prologue helper evidence: only for PrologueHelper frames, from the
    // same-anchor accepted Seh4PrologueHelperCall candidate's transfer target.
    // Inline frames have no prologue helper and produce no missing-helper
    // diagnostic. Ambiguous candidates are never guessed.
    if (frame.kind == Seh4ScopeFrameKind::PrologueHelper) {
        const EhCandidate* accepted = nullptr;
        bool ambiguous = false;
        bool saw_candidate = false;
        for (const EhCandidate& candidate : recognition.candidates) {
            if (candidate.ea != frame.anchor_ea ||
                candidate.kind != EhPatternKind::Seh4PrologueHelperCall) {
                continue;
            }
            saw_candidate = true;
            if (candidate.status == EhCandidateStatus::PatternCandidate &&
                candidate.has_transfer_target &&
                candidate.transfer_target_ea != 0) {
                if (accepted == nullptr) {
                    accepted = &candidate;
                } else if (accepted->transfer_target_ea !=
                           candidate.transfer_target_ea) {
                    ambiguous = true;
                }
            }
        }
        if (ambiguous) {
            plan->diagnostics.push_back(
                "seh4_prolog_helper_ambiguous: frame_anchor_ea=" +
                hex_ea(frame.anchor_ea));
        } else if (accepted != nullptr) {
            plan->has_prolog_helper = true;
            plan->prolog_helper_ea = accepted->transfer_target_ea;
            if (accepted->has_scope_table_ea &&
                accepted->scope_table_ea != frame.scope_table_ea) {
                plan->diagnostics.push_back(
                    "seh4_prolog_helper_evidence_mismatch: field=scope_table "
                    "candidate=" +
                    hex_ea(accepted->scope_table_ea) + " frame=" +
                    hex_ea(frame.scope_table_ea));
            }
            if (accepted->has_handler_ea &&
                accepted->handler_ea != frame.handler_ea) {
                plan->diagnostics.push_back(
                    "seh4_prolog_helper_evidence_mismatch: field=handler "
                    "candidate=" +
                    hex_ea(accepted->handler_ea) + " frame=" +
                    hex_ea(frame.handler_ea));
            }
        } else if (saw_candidate) {
            plan->diagnostics.push_back(
                "seh4_prolog_helper_not_accepted: frame_anchor_ea=" +
                hex_ea(frame.anchor_ea));
        } else {
            plan->diagnostics.push_back(
                "seh4_prolog_helper_missing: frame_anchor_ea=" +
                hex_ea(frame.anchor_ea));
        }
    }

    if (!frame.has_table) {
        plan->diagnostics.push_back(
            "seh4_scope_table_missing: scope_table_ea=" +
            hex_ea(frame.scope_table_ea));
    } else if (frame.table_index >= seh4.source_table_count ||
               seh4.old_to_new[frame.table_index] >= seh4.tables.size()) {
        plan->diagnostics.push_back(
            "seh4_scope_table_index_invalid: table_index=" +
            std::to_string(frame.table_index) + " tables=" +
            std::to_string(seh4.source_table_count));
    } else {
        plan->table_found = true;
        const Seh4ScopeTable& table =
            seh4.tables[seh4.old_to_new[frame.table_index]];
        plan->table_status = table.status;
        plan->table_rejection = table.rejection;
        plan->table_reason = table.reason;
        plan->scope_count_basis = table.count_basis;
        if (table.scope_table_ea != frame.scope_table_ea) {
            plan->diagnostics.push_back(
                "seh4_scope_table_ea_mismatch: frame=" +
                hex_ea(frame.scope_table_ea) + " table=" +
                hex_ea(table.scope_table_ea));
        }
        if (table.status != Seh4ScopeStatus::Parsed ||
            table.rejection != Seh4ScopeRejection::None ||
            !table.reason.empty()) {
            std::string diagnostic =
                "seh4_table_not_parsed: status=" +
                std::string(seh4_scope_status_name(table.status)) +
                " rejection=" +
                std::string(seh4_scope_rejection_name(table.rejection));
            if (!table.reason.empty()) {
                diagnostic += " reason=" + table.reason;
            }
            plan->diagnostics.push_back(std::move(diagnostic));
        }
        for (const Seh4ScopeRecord& record : table.records) {
            Seh4ScopePlan scope;
            scope.index = record.index;
            scope.record_ea = record.record_ea;
            scope.enclosing_level = record.enclosing_level;
            scope.enclosing_terminal = record.enclosing_terminal;
            scope.filter_ea = record.filter_ea;
            scope.handler_ea = record.handler_ea;
            scope.filter_present = record.filter_present;
            scope.kind = record.filter_present ? Seh4ScopeKind::Filtered
                                               : Seh4ScopeKind::Cleanup;
            plan->scopes.push_back(scope);
        }
    }

    finish_diagnostics(&plan->diagnostics);
}

}  // namespace

bool build_eh_plan_metadata(const EhPlanMetadataInputs& inputs,
                            EhPlanManifest* out, std::string* error) {
    auto fail = [out, error](const std::string& message) {
        if (out != nullptr) {
            out->functions.clear();
            out->seh4_frames.clear();
        }
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    if (out == nullptr) {
        if (error != nullptr) {
            *error = "out is null";
        }
        return false;
    }
    if (inputs.recognition == nullptr) {
        return fail("recognition manifest is required");
    }
    if (inputs.metadata == nullptr) {
        return fail("metadata manifest is required");
    }
    if (inputs.seh4 == nullptr) {
        return fail("seh4 manifest is required");
    }

    NormalizedMetadata metadata;
    NormalizedSeh4 seh4;
    std::vector<EhWindowCandidate> windows;
    std::string detail;
    if (!normalize_metadata(*inputs.metadata, &metadata, &detail)) {
        return fail(detail);
    }
    if (!normalize_seh4(*inputs.seh4, &seh4, &detail)) {
        return fail(detail);
    }
    if (inputs.windows != nullptr &&
        !normalize_windows(*inputs.windows, &windows, &detail)) {
        return fail(detail);
    }

    EhPlanManifest result;

    // C++ EH: one plan per owner candidate (shared FuncInfo is expanded per
    // owner, never deduplicated by FuncInfo).
    result.functions.reserve(metadata.owners.size());
    for (const EhOwnerCandidate& owner : metadata.owners) {
        EhFunctionPlan plan;
        build_cxx_plan(owner, metadata, &plan);
        result.functions.push_back(std::move(plan));
    }
    std::sort(result.functions.begin(), result.functions.end(),
              [](const EhFunctionPlan& left, const EhFunctionPlan& right) {
                  if (left.owner_candidate_anchor_ea !=
                      right.owner_candidate_anchor_ea) {
                      return left.owner_candidate_anchor_ea <
                             right.owner_candidate_anchor_ea;
                  }
                  return left.funcinfo_ea < right.funcinfo_ea;
              });

    // Cross-owner shared funclet anchors: other owner candidate anchors that
    // reference the same (kind, ea), sorted/deduplicated, self excluded.
    std::map<std::pair<int, guest_ea>, std::set<guest_ea>> funclet_owners;
    for (const EhFunctionPlan& plan : result.functions) {
        for (const FuncletPlan& funclet : plan.funclets) {
            funclet_owners[{static_cast<int>(funclet.kind), funclet.ea}].insert(
                plan.owner_candidate_anchor_ea);
        }
    }
    for (EhFunctionPlan& plan : result.functions) {
        for (FuncletPlan& funclet : plan.funclets) {
            funclet.shared_owner_candidate_anchors.clear();
            const auto it = funclet_owners.find(
                {static_cast<int>(funclet.kind), funclet.ea});
            if (it == funclet_owners.end()) {
                continue;
            }
            for (guest_ea anchor : it->second) {
                if (anchor != plan.owner_candidate_anchor_ea) {
                    funclet.shared_owner_candidate_anchors.push_back(anchor);
                }
            }
        }
    }

    // SEH4: one plan per normalized frame. Shared scope tables are copied into
    // every referencing frame, with table EA/status/count basis retained.
    result.seh4_frames.reserve(seh4.frames.size());
    for (const Seh4ScopeFrame& frame : seh4.frames) {
        Seh4FramePlan plan;
        build_seh4_plan(frame, *inputs.recognition, seh4, &plan);
        result.seh4_frames.push_back(std::move(plan));
    }
    std::sort(result.seh4_frames.begin(), result.seh4_frames.end(),
              [](const Seh4FramePlan& left, const Seh4FramePlan& right) {
                  return left.frame_anchor_ea < right.frame_anchor_ea;
              });

    if (!windows.empty()) {
        attach_cxx_windows(windows, &result);
        attach_seh4_windows(windows, &result);
    }

    *out = std::move(result);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

}  // namespace age::engine::eh
