#include "eh/eh_windows.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace age::engine::eh {

namespace {

using WindowKey = std::tuple<u8, guest_ea, guest_ea>;  // kind, anchor, FuncInfo
using WindowMap = std::map<WindowKey, EhWindowCandidate>;
using StartMap = std::map<guest_ea, EhStartCandidate>;

bool is_cxx_owner_kind(EhWindowKind kind) noexcept {
    return kind == EhWindowKind::CxxTryOwner ||
           kind == EhWindowKind::CxxCleanupOwner ||
           kind == EhWindowKind::CxxUnknownOwner;
}

WindowKey window_key(EhWindowKind kind, guest_ea anchor,
                     guest_ea funcinfo_ea) {
    return WindowKey(static_cast<u8>(kind), anchor, funcinfo_ea);
}

void add_start_source(StartMap& starts, EhWindowManifest& manifest,
                      guest_ea ea, EhStartSource source) {
    EhStartCandidate& start = starts[ea];
    start.ea = ea;
    if (std::find(start.sources.begin(), start.sources.end(), source) ==
        start.sources.end()) {
        start.sources.push_back(source);
    } else {
        ++manifest.duplicate_start_sources_merged;
    }
}

void merge_window(WindowMap& windows, const WindowKey& key,
                  EhWindowCandidate candidate, EhWindowManifest& manifest) {
    const auto found = windows.find(key);
    if (found == windows.end()) {
        windows.emplace(key, std::move(candidate));
        return;
    }
    EhWindowCandidate& dst = found->second;
    ++dst.evidence_records;
    ++manifest.duplicate_windows_merged;
    dst.has_recognition_evidence =
        dst.has_recognition_evidence || candidate.has_recognition_evidence;
    dst.has_metadata_evidence =
        dst.has_metadata_evidence || candidate.has_metadata_evidence;
    dst.registration_resolved =
        dst.registration_resolved || candidate.registration_resolved;
    if (dst.funcinfo_ea == 0) {
        dst.funcinfo_ea = candidate.funcinfo_ea;
    }
    if (dst.registration_anchor_ea == 0) {
        dst.registration_anchor_ea = candidate.registration_anchor_ea;
    }
    if (dst.registered_handler_ea == 0) {
        dst.registered_handler_ea = candidate.registered_handler_ea;
    }
    if (dst.handler_stub_ea == 0) {
        dst.handler_stub_ea = candidate.handler_stub_ea;
    }
    if (!dst.has_registration_kind && candidate.has_registration_kind) {
        dst.registration_kind = candidate.registration_kind;
        dst.has_registration_kind = true;
    }
    if (dst.seh4_scope_table_ea == 0) {
        dst.seh4_scope_table_ea = candidate.seh4_scope_table_ea;
    }
    if (dst.seh4_handler_ea == 0) {
        dst.seh4_handler_ea = candidate.seh4_handler_ea;
    }
    if (!dst.seh4_inline_frame && candidate.seh4_inline_frame) {
        dst.seh4_inline_frame = true;
    }
    if (!dst.seh4_has_scope_table && candidate.seh4_has_scope_table) {
        dst.seh4_has_scope_table = true;
    }
    if (dst.seh4_record_count == 0) {
        dst.seh4_record_count = candidate.seh4_record_count;
    }
}

const EhCandidate* find_recognition_candidate(
    const std::map<guest_ea, const EhCandidate*>& by_ea, guest_ea ea) {
    const auto found = by_ea.find(ea);
    return found == by_ea.end() ? nullptr : found->second;
}

void map_window_to_start(EhWindowCandidate& window,
                         const std::vector<const EhStartCandidate*>& eligible) {
    const auto upper = std::upper_bound(
        eligible.begin(), eligible.end(), window.anchor_ea,
        [](guest_ea ea, const EhStartCandidate* start) {
            return ea < start->ea;
        });
    window.preceding_start_count =
        static_cast<u32>(upper - eligible.begin());
    if (upper == eligible.begin()) {
        window.status = EhWindowStatus::Missing;
        window.mapping_rule = EhWindowMappingRule::NoStart;
        window.candidate_start_ea = 0;
        window.candidate_start_sources.clear();
        return;
    }
    const EhStartCandidate* start = *(upper - 1);
    window.candidate_start_ea = start->ea;
    window.candidate_start_sources = start->sources;
    if (start->ea == window.anchor_ea) {
        window.status = EhWindowStatus::Candidate;
        window.mapping_rule = EhWindowMappingRule::ExactStart;
    } else {
        window.status = EhWindowStatus::Ambiguous;
        window.mapping_rule = EhWindowMappingRule::NearestPrecedingStart;
    }
}

}  // namespace

const char* eh_start_source_name(EhStartSource source) noexcept {
    switch (source) {
        case EhStartSource::ProductEntry:
            return "product-entry";
        case EhStartSource::ProductDllEntry:
            return "product-dll-entry";
        case EhStartSource::ProductExport:
            return "product-export";
        case EhStartSource::ProductOtherRoot:
            return "product-other-root";
        case EhStartSource::S2Target:
            return "s2-target";
        case EhStartSource::S3TFnptr:
            return "s3-t-fnptr";
        case EhStartSource::S3TData:
            return "s3-t-data";
        case EhStartSource::S3Pending:
            return "s3-pending";
        case EhStartSource::S6EntryCandidate:
            return "s6-entry-candidate";
        case EhStartSource::S6ChunkHint:
            return "s6-chunk-hint";
        case EhStartSource::S6BoundaryHint:
            return "s6-boundary-hint";
    }
    return "?";
}

bool eh_start_source_is_eligible(EhStartSource source) noexcept {
    switch (source) {
        case EhStartSource::ProductEntry:
        case EhStartSource::ProductDllEntry:
        case EhStartSource::ProductExport:
        case EhStartSource::ProductOtherRoot:
        case EhStartSource::S2Target:
        case EhStartSource::S3TFnptr:
        case EhStartSource::S3Pending:
        case EhStartSource::S6EntryCandidate:
            return true;
        case EhStartSource::S3TData:
        case EhStartSource::S6ChunkHint:
        case EhStartSource::S6BoundaryHint:
            return false;
    }
    return false;
}

const char* eh_window_kind_name(EhWindowKind kind) noexcept {
    switch (kind) {
        case EhWindowKind::CxxTryOwner:
            return "cxx-try-owner";
        case EhWindowKind::CxxCleanupOwner:
            return "cxx-cleanup-owner";
        case EhWindowKind::CxxUnknownOwner:
            return "cxx-unknown-owner";
        case EhWindowKind::HandlerStub:
            return "handler-stub";
        case EhWindowKind::Seh4Frame:
            return "seh4-frame";
    }
    return "?";
}

const char* eh_window_status_name(EhWindowStatus status) noexcept {
    switch (status) {
        case EhWindowStatus::Candidate:
            return "candidate";
        case EhWindowStatus::Ambiguous:
            return "ambiguous";
        case EhWindowStatus::Missing:
            return "missing";
    }
    return "?";
}

const char* eh_window_mapping_rule_name(EhWindowMappingRule rule) noexcept {
    switch (rule) {
        case EhWindowMappingRule::NoStart:
            return "no-start";
        case EhWindowMappingRule::ExactStart:
            return "exact-start";
        case EhWindowMappingRule::NearestPrecedingStart:
            return "nearest-preceding-start";
    }
    return "?";
}

bool build_eh_window_manifest(
    const std::vector<ModuleFnDesc>& product_roots,
    const analysis::DirectCallRootDiscovery* direct_call_roots,
    const analysis::AddressTakenDiscovery* address_taken_roots,
    const analysis::LstCandidateDiscovery* lst_candidates,
    const EhRecognitionManifest& recognition,
    const EhFuncInfoManifest& metadata,
    const Seh4ScopeManifest& seh4,
    EhWindowManifest* out, std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "build_eh_window_manifest: null output";
        }
        return false;
    }
    *out = EhWindowManifest();
    if (error != nullptr) {
        error->clear();
    }

    EhWindowManifest manifest;
    StartMap starts;

    // 01 product load roots. Root priority/dedup belongs to 01; every supplied
    // root is retained here as a source, with per-EA dedup only in the start
    // map.
    for (const ModuleFnDesc& root : product_roots) {
        EhStartSource source = EhStartSource::ProductOtherRoot;
        switch (root.root_kind) {
            case RootKind::Entry:
                source = EhStartSource::ProductEntry;
                ++manifest.product_entry_roots;
                break;
            case RootKind::DllEntry:
                source = EhStartSource::ProductDllEntry;
                ++manifest.product_dll_entry_roots;
                break;
            case RootKind::Export:
                source = EhStartSource::ProductExport;
                ++manifest.product_export_roots;
                break;
            case RootKind::InitTable:
            case RootKind::AtexitTarget:
            case RootKind::OtherAddressTaken:
                source = EhStartSource::ProductOtherRoot;
                ++manifest.product_other_roots;
                break;
        }
        add_start_source(starts, manifest, root.ea, source);
    }

    // 02 S2 direct call/jmp target candidates.
    if (direct_call_roots != nullptr) {
        manifest.s2_candidates = direct_call_roots->candidates.size();
        for (const analysis::FunctionRootCandidate& candidate :
             direct_call_roots->candidates) {
            bool has_call = false;
            bool has_jmp = false;
            for (const analysis::DirectBranchEvidence& evidence :
                 candidate.evidence) {
                if (evidence.kind == analysis::DirectBranchKind::Call) {
                    has_call = true;
                } else {
                    has_jmp = true;
                }
            }
            if (has_call) {
                ++manifest.s2_with_call_evidence;
            }
            if (has_jmp) {
                ++manifest.s2_with_jmp_evidence;
            }
            add_start_source(starts, manifest, candidate.ea,
                             EhStartSource::S2Target);
        }
    }

    // 02 S3 address-taken candidates. T-DATA is retained as evidence but is
    // explicitly not an entry in the 02 classification.
    if (address_taken_roots != nullptr) {
        manifest.s3_candidates = address_taken_roots->candidates.size();
        for (const analysis::AddressTakenCandidate& candidate :
             address_taken_roots->candidates) {
            EhStartSource source = EhStartSource::S3Pending;
            switch (candidate.classification) {
                case analysis::AddressTakenClassification::T_FNPTR:
                    source = EhStartSource::S3TFnptr;
                    ++manifest.s3_t_fnptr_candidates;
                    break;
                case analysis::AddressTakenClassification::T_DATA:
                    source = EhStartSource::S3TData;
                    ++manifest.s3_t_data_candidates;
                    break;
                case analysis::AddressTakenClassification::Pending:
                    source = EhStartSource::S3Pending;
                    ++manifest.s3_pending_candidates;
                    break;
            }
            add_start_source(starts, manifest, candidate.ea, source);
        }
    }

    // 02 S6 candidates. Only the EntryCandidate disposition is eligible as a
    // start; chunk and boundary hints are retained as evidence.
    if (lst_candidates != nullptr) {
        manifest.s6_candidates = lst_candidates->candidates.size();
        for (const analysis::LstCandidate& candidate :
             lst_candidates->candidates) {
            EhStartSource source = EhStartSource::S6EntryCandidate;
            switch (candidate.disposition) {
                case analysis::LstEntryDisposition::EntryCandidate:
                    source = EhStartSource::S6EntryCandidate;
                    ++manifest.s6_entry_candidates;
                    break;
                case analysis::LstEntryDisposition::ChunkHint:
                    source = EhStartSource::S6ChunkHint;
                    ++manifest.s6_chunk_hints;
                    break;
                case analysis::LstEntryDisposition::BoundaryHint:
                    source = EhStartSource::S6BoundaryHint;
                    ++manifest.s6_boundary_hints;
                    break;
            }
            add_start_source(starts, manifest, candidate.ea, source);
        }
    }

    std::vector<const EhStartCandidate*> eligible_starts;
    for (auto& entry : starts) {
        EhStartCandidate& start = entry.second;
        std::sort(start.sources.begin(), start.sources.end(),
                  [](EhStartSource a, EhStartSource b) {
                      return static_cast<u8>(a) < static_cast<u8>(b);
                  });
        start.eligible_start = false;
        for (EhStartSource source : start.sources) {
            if (eh_start_source_is_eligible(source)) {
                start.eligible_start = true;
                break;
            }
        }
        ++manifest.starts_total;
        if (start.eligible_start) {
            ++manifest.starts_eligible;
            eligible_starts.push_back(&start);
        }
        if (start.sources.size() > 1) {
            ++manifest.starts_multi_source;
        }
        manifest.starts.push_back(start);
    }

    std::map<guest_ea, const EhCandidate*> recognition_by_ea;
    std::map<guest_ea, const EhCandidate*> accepted_handler_stubs;
    for (const EhCandidate& candidate : recognition.candidates) {
        recognition_by_ea[candidate.ea] = &candidate;
        if (candidate.kind == EhPatternKind::HandlerStub &&
            candidate.status == EhCandidateStatus::PatternCandidate) {
            accepted_handler_stubs[candidate.ea] = &candidate;
            ++manifest.recognition_handler_stubs;
        }
    }

    std::map<guest_ea, const EhFuncInfoRecord*> funcinfo_by_ea;
    for (const EhFuncInfoRecord& record : metadata.func_infos) {
        funcinfo_by_ea[record.funcinfo_ea] = &record;
    }

    WindowMap windows;

    // C++ EH owner windows, one per 06 metadata registration anchor.
    for (const EhOwnerCandidate& owner : metadata.owner_candidates) {
        EhWindowCandidate window;
        const auto fi = funcinfo_by_ea.find(owner.funcinfo_ea);
        if (fi != funcinfo_by_ea.end() && fi->second->parsed) {
            window.kind = fi->second->n_try_blocks > 0
                              ? EhWindowKind::CxxTryOwner
                              : EhWindowKind::CxxCleanupOwner;
        } else {
            window.kind = EhWindowKind::CxxUnknownOwner;
        }
        window.anchor_ea = owner.registration_anchor_ea;
        window.funcinfo_ea = owner.funcinfo_ea;
        window.registration_anchor_ea = owner.registration_anchor_ea;
        window.registered_handler_ea = owner.registered_handler_ea;
        window.handler_stub_ea = owner.handler_stub_ea;
        window.registration_kind = owner.registration_kind;
        window.has_registration_kind = true;
        window.registration_resolved = owner.resolved;
        window.has_metadata_evidence = true;
        const EhCandidate* registered = find_recognition_candidate(
            recognition_by_ea, owner.registration_anchor_ea);
        if (registered != nullptr &&
            registered->status == EhCandidateStatus::PatternCandidate &&
            registered->kind == owner.registration_kind) {
            window.has_recognition_evidence = true;
        }
        merge_window(windows,
                     window_key(window.kind, window.anchor_ea,
                                window.funcinfo_ea),
                     std::move(window), manifest);
    }

    // C++ EH handler-stub windows: union of metadata stub links, metadata
    // stubs-without-FuncInfo, and accepted recognition handler stubs.
    for (const EhFuncInfoRecord& record : metadata.func_infos) {
        for (const EhHandlerStubLink& link : record.handler_stubs) {
            EhWindowCandidate window;
            window.kind = EhWindowKind::HandlerStub;
            window.anchor_ea = link.handler_stub_ea;
            window.funcinfo_ea = record.funcinfo_ea;
            window.handler_stub_ea = link.handler_stub_ea;
            window.has_metadata_evidence = true;
            if (accepted_handler_stubs.find(link.handler_stub_ea) !=
                accepted_handler_stubs.end()) {
                window.has_recognition_evidence = true;
            }
            ++manifest.metadata_handler_stub_links;
            merge_window(windows,
                         window_key(window.kind, window.anchor_ea,
                                    window.funcinfo_ea),
                         std::move(window), manifest);
        }
    }
    for (guest_ea stub_ea : metadata.stubs_without_funcinfo) {
        EhWindowCandidate window;
        window.kind = EhWindowKind::HandlerStub;
        window.anchor_ea = stub_ea;
        window.handler_stub_ea = stub_ea;
        window.has_metadata_evidence = true;
        if (accepted_handler_stubs.find(stub_ea) !=
            accepted_handler_stubs.end()) {
            window.has_recognition_evidence = true;
        }
        ++manifest.metadata_stubs_without_funcinfo;
        merge_window(windows,
                     window_key(window.kind, window.anchor_ea, 0),
                     std::move(window), manifest);
    }
    for (const auto& entry : accepted_handler_stubs) {
        const EhCandidate& candidate = *entry.second;
        EhWindowCandidate window;
        window.kind = EhWindowKind::HandlerStub;
        window.anchor_ea = candidate.ea;
        window.handler_stub_ea = candidate.ea;
        window.funcinfo_ea = candidate.has_funcinfo_ea ? candidate.funcinfo_ea
                                                        : 0;
        window.has_recognition_evidence = true;
        merge_window(windows,
                     window_key(window.kind, window.anchor_ea,
                                window.funcinfo_ea),
                     std::move(window), manifest);
    }

    // SEH4 frame windows, separate from C++ EH owner/stub windows.
    for (const Seh4ScopeFrame& frame : seh4.frames) {
        EhWindowCandidate window;
        window.kind = EhWindowKind::Seh4Frame;
        window.anchor_ea = frame.anchor_ea;
        window.seh4_inline_frame = frame.inline_frame;
        window.seh4_scope_table_ea = frame.scope_table_ea;
        window.seh4_handler_ea = frame.handler_ea;
        window.seh4_has_scope_table = frame.has_table;
        window.seh4_scope_status = frame.status;
        window.seh4_record_count = frame.record_count;
        window.has_recognition_evidence = frame.has_recognition_evidence;
        window.has_metadata_evidence = frame.has_metadata_evidence;
        merge_window(windows, window_key(window.kind, window.anchor_ea, 0),
                     std::move(window), manifest);
    }

    manifest.windows.reserve(windows.size());
    for (auto& entry : windows) {
        manifest.windows.push_back(std::move(entry.second));
    }
    std::sort(manifest.windows.begin(), manifest.windows.end(),
              [](const EhWindowCandidate& a, const EhWindowCandidate& b) {
                  if (a.anchor_ea != b.anchor_ea) {
                      return a.anchor_ea < b.anchor_ea;
                  }
                  if (a.kind != b.kind) {
                      return static_cast<u8>(a.kind) <
                             static_cast<u8>(b.kind);
                  }
                  return a.funcinfo_ea < b.funcinfo_ea;
              });

    // Shared-FuncInfo accounting and handler-stub owner linkage.
    std::map<guest_ea, u32> owner_windows_per_funcinfo;
    std::map<guest_ea, std::vector<guest_ea>> owner_anchors_per_funcinfo;
    for (const EhWindowCandidate& window : manifest.windows) {
        if (!is_cxx_owner_kind(window.kind)) {
            continue;
        }
        ++owner_windows_per_funcinfo[window.funcinfo_ea];
        owner_anchors_per_funcinfo[window.funcinfo_ea].push_back(
            window.anchor_ea);
    }
    for (auto& entry : owner_anchors_per_funcinfo) {
        std::sort(entry.second.begin(), entry.second.end());
        entry.second.erase(std::unique(entry.second.begin(), entry.second.end()),
                           entry.second.end());
    }
    for (const auto& entry : owner_windows_per_funcinfo) {
        manifest.max_owner_windows_per_funcinfo =
            std::max(manifest.max_owner_windows_per_funcinfo,
                     static_cast<std::size_t>(entry.second));
        if (entry.second > 1) {
            ++manifest.shared_func_infos;
            manifest.owner_windows_on_shared_func_infos += entry.second;
        }
    }
    for (EhWindowCandidate& window : manifest.windows) {
        if (window.funcinfo_ea != 0) {
            const auto count = owner_windows_per_funcinfo.find(
                window.funcinfo_ea);
            if (count != owner_windows_per_funcinfo.end()) {
                window.owner_windows_on_funcinfo = count->second;
                window.shared_funcinfo = count->second > 1;
            }
            if (window.kind == EhWindowKind::HandlerStub) {
                const auto anchors = owner_anchors_per_funcinfo.find(
                    window.funcinfo_ea);
                if (anchors != owner_anchors_per_funcinfo.end()) {
                    window.linked_owner_anchors = anchors->second;
                }
            }
        }
    }

    // Mechanical anchor -> candidate-start mapping. Every window is mapped,
    // including handler stubs, whose mapping is diagnostic only.
    for (EhWindowCandidate& window : manifest.windows) {
        map_window_to_start(window, eligible_starts);
    }

    // Read-only counters.
    manifest.windows_total = manifest.windows.size();
    for (const EhWindowCandidate& window : manifest.windows) {
        switch (window.kind) {
            case EhWindowKind::CxxTryOwner:
                ++manifest.cxx_owner_windows;
                ++manifest.cxx_try_owner_windows;
                break;
            case EhWindowKind::CxxCleanupOwner:
                ++manifest.cxx_owner_windows;
                ++manifest.cxx_cleanup_owner_windows;
                break;
            case EhWindowKind::CxxUnknownOwner:
                ++manifest.cxx_owner_windows;
                ++manifest.cxx_unknown_owner_windows;
                break;
            case EhWindowKind::HandlerStub:
                ++manifest.handler_stub_windows;
                if (!window.has_recognition_evidence) {
                    ++manifest.handler_stub_windows_missing_recognition_evidence;
                }
                if (!window.has_metadata_evidence) {
                    ++manifest.handler_stub_windows_missing_metadata_evidence;
                }
                break;
            case EhWindowKind::Seh4Frame:
                ++manifest.seh4_frame_windows;
                break;
        }
        switch (window.status) {
            case EhWindowStatus::Candidate:
                ++manifest.windows_candidate;
                break;
            case EhWindowStatus::Ambiguous:
                ++manifest.windows_ambiguous;
                break;
            case EhWindowStatus::Missing:
                ++manifest.windows_missing;
                break;
        }
        const bool owner = is_cxx_owner_kind(window.kind);
        if (owner) {
            switch (window.status) {
                case EhWindowStatus::Candidate:
                    ++manifest.cxx_owner_candidate;
                    break;
                case EhWindowStatus::Ambiguous:
                    ++manifest.cxx_owner_ambiguous;
                    break;
                case EhWindowStatus::Missing:
                    ++manifest.cxx_owner_missing;
                    break;
            }
        } else if (window.kind == EhWindowKind::HandlerStub) {
            switch (window.status) {
                case EhWindowStatus::Candidate:
                    ++manifest.handler_stub_candidate;
                    break;
                case EhWindowStatus::Ambiguous:
                    ++manifest.handler_stub_ambiguous;
                    break;
                case EhWindowStatus::Missing:
                    ++manifest.handler_stub_missing;
                    break;
            }
        } else {
            switch (window.status) {
                case EhWindowStatus::Candidate:
                    ++manifest.seh4_frame_candidate;
                    break;
                case EhWindowStatus::Ambiguous:
                    ++manifest.seh4_frame_ambiguous;
                    break;
                case EhWindowStatus::Missing:
                    ++manifest.seh4_frame_missing;
                    break;
            }
        }
    }

    *out = std::move(manifest);
    return true;
}

}  // namespace age::engine::eh
