// Module 02 slice 02-entry-ownership (first slice): pure ownership rules over
// caller-supplied roots, S2/S3/S6 discovery results, and FunctionExtent inputs.
// See src/abi/entry_ownership.h for the complete contract. This translation
// unit does not read files, PE bytes, `.lst`, `.c`, names, or EA tables, and it
// does not call FunctionTable.

#include "abi/entry_ownership.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace age::engine::abi {
namespace {

using ExtentKey = std::pair<ModuleId, guest_ea>;

std::string ea_text(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(ea));
    return std::string(buffer);
}

bool root_source_for(RootKind kind, EntryEvidenceSource* out) {
    switch (kind) {
        case RootKind::Entry:
            *out = EntryEvidenceSource::PeEntry;
            return true;
        case RootKind::DllEntry:
            *out = EntryEvidenceSource::PeDllEntry;
            return true;
        case RootKind::Export:
            *out = EntryEvidenceSource::PeExport;
            return true;
        case RootKind::InitTable:
            *out = EntryEvidenceSource::PeInitTable;
            return true;
        case RootKind::AtexitTarget:
            *out = EntryEvidenceSource::PeAtexitTarget;
            return true;
        case RootKind::OtherAddressTaken:
            *out = EntryEvidenceSource::PeOtherAddressTaken;
            return true;
    }
    return false;
}

EntryEvidenceSource s3_source_for(analysis::AddressTakenClassification classification) {
    switch (classification) {
        case analysis::AddressTakenClassification::T_FNPTR:
            return EntryEvidenceSource::S3AddressTakenFnptr;
        case analysis::AddressTakenClassification::T_DATA:
            return EntryEvidenceSource::S3AddressTakenData;
        case analysis::AddressTakenClassification::Pending:
            return EntryEvidenceSource::S3AddressTakenPending;
    }
    return EntryEvidenceSource::S3AddressTakenPending;
}

EntryEvidenceSource s6_source_for(analysis::LstEntryDisposition disposition) {
    switch (disposition) {
        case analysis::LstEntryDisposition::EntryCandidate:
            return EntryEvidenceSource::S6FunctionHint;
        case analysis::LstEntryDisposition::ChunkHint:
            return EntryEvidenceSource::S6ChunkHint;
        case analysis::LstEntryDisposition::BoundaryHint:
            return EntryEvidenceSource::S6BoundaryHint;
    }
    return EntryEvidenceSource::S6FunctionHint;
}

bool contains_ea(const OwnershipEntry& entry, guest_ea ea) {
    for (const CodeRange& range : entry.ranges) {
        if (range.begin <= ea && ea < range.end) {
            return true;
        }
    }
    return false;
}

void normalize_sources(std::vector<EntryEvidenceSource>& sources) {
    std::sort(sources.begin(), sources.end(),
              [](EntryEvidenceSource a, EntryEvidenceSource b) {
                  return static_cast<u8>(a) < static_cast<u8>(b);
              });
    sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
}

bool source_vector_less(const std::vector<EntryEvidenceSource>& a,
                        const std::vector<EntryEvidenceSource>& b) {
    const std::size_t common = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < common; ++i) {
        const u8 av = static_cast<u8>(a[i]);
        const u8 bv = static_cast<u8>(b[i]);
        if (av != bv) {
            return av < bv;
        }
    }
    return a.size() < b.size();
}

struct ExtentRecord {
    ModuleId module = 0;
    guest_ea entry_ea = 0;
    bool complete = false;
    bool valid = false;
    std::string detail;
    std::vector<CodeRange> ranges;  // sorted by begin when valid
};

ExtentRecord check_extent(const codegen::FunctionExtent& extent) {
    ExtentRecord record;
    record.module = extent.module;
    record.entry_ea = extent.entry_ea;
    record.complete = extent.complete;
    if (extent.entry_ea == 0) {
        record.detail = "extent entry_ea is 0";
        return record;
    }
    if (extent.normal_ranges.empty()) {
        record.detail = "extent has no normal ranges";
        return record;
    }
    bool has_entry_start = false;
    for (const CodeRange& range : extent.normal_ranges) {
        if (!(range.begin < range.end)) {
            record.detail = "extent range is empty or inverted";
            return record;
        }
        if (range.role != RangeRole::NormalBody) {
            record.detail = "extent range role is not NormalBody";
            return record;
        }
        if (range.module != extent.module) {
            record.detail = "extent range module differs from extent module";
            return record;
        }
        if (range.begin < extent.entry_ea) {
            record.detail = "extent range begins before entry_ea";
            return record;
        }
        if (range.begin == extent.entry_ea) {
            has_entry_start = true;
        }
    }
    if (!has_entry_start) {
        record.detail = "no extent range begins at entry_ea";
        return record;
    }
    std::vector<CodeRange> sorted = extent.normal_ranges;
    std::sort(sorted.begin(), sorted.end(),
              [](const CodeRange& a, const CodeRange& b) {
                  if (a.begin != b.begin) {
                      return a.begin < b.begin;
                  }
                  if (a.end != b.end) {
                      return a.end < b.end;
                  }
                  if (a.module != b.module) {
                      return a.module < b.module;
                  }
                  return static_cast<u8>(a.role) < static_cast<u8>(b.role);
              });
    for (std::size_t i = 1; i < sorted.size(); ++i) {
        if (sorted[i].begin < sorted[i - 1].end) {
            record.detail = "extent ranges overlap";
            return record;
        }
    }
    record.valid = true;
    record.ranges = std::move(sorted);
    return record;
}

void sort_entries(std::vector<OwnershipEntry>& entries) {
    std::sort(entries.begin(), entries.end(),
              [](const OwnershipEntry& a, const OwnershipEntry& b) {
                  if (a.module != b.module) {
                      return a.module < b.module;
                  }
                  return a.ea < b.ea;
              });
}

void rebuild_entry_index(const std::vector<OwnershipEntry>& entries,
                         std::map<ExtentKey, std::size_t>* index) {
    index->clear();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        index->emplace(ExtentKey{entries[i].module, entries[i].ea}, i);
    }
}

// Same-module range overlap detection. Emits one CodeOverlap issue per
// overlapping entry pair (both EAs identified). When one entry's EA lies inside
// the other's ranges, that (mid-entry) EA is reported as `ea`.
void detect_overlaps(const std::vector<OwnershipEntry>& entries,
                     std::vector<OwnershipIssue>* issues) {
    if (entries.size() < 2) {
        return;
    }
    struct RangeRef {
        guest_ea begin = 0;
        guest_ea end = 0;
        std::size_t entry_index = 0;
    };
    std::map<ModuleId, std::vector<RangeRef>> by_module;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (const CodeRange& range : entries[i].ranges) {
            by_module[range.module].push_back(
                RangeRef{range.begin, range.end, i});
        }
    }
    for (auto& item : by_module) {
        const ModuleId module = item.first;
        std::vector<RangeRef>& ranges = item.second;
        std::sort(ranges.begin(), ranges.end(),
                  [](const RangeRef& a, const RangeRef& b) {
                      if (a.begin != b.begin) {
                          return a.begin < b.begin;
                      }
                      if (a.end != b.end) {
                          return a.end < b.end;
                      }
                      return a.entry_index < b.entry_index;
                  });
        std::vector<RangeRef> active;
        std::set<std::pair<std::size_t, std::size_t>> seen_pairs;
        for (const RangeRef& current : ranges) {
            active.erase(
                std::remove_if(active.begin(), active.end(),
                               [&current](const RangeRef& range) {
                                   return range.end <= current.begin;
                               }),
                active.end());
            for (const RangeRef& other : active) {
                if (other.entry_index == current.entry_index) {
                    continue;
                }
                if (!(other.begin < current.end &&
                      current.begin < other.end)) {
                    continue;
                }
                const std::size_t lo =
                    std::min(other.entry_index, current.entry_index);
                const std::size_t hi =
                    std::max(other.entry_index, current.entry_index);
                if (!seen_pairs.insert({lo, hi}).second) {
                    continue;
                }
                OwnershipIssue issue;
                issue.code = OwnershipIssueCode::CodeOverlap;
                issue.module = module;
                const OwnershipEntry& a = entries[lo];
                const OwnershipEntry& b = entries[hi];
                if (contains_ea(a, b.ea) && a.ea != b.ea) {
                    issue.ea = b.ea;
                    issue.other_ea = a.ea;
                    issue.detail = "entry " + ea_text(b.ea) +
                                   " lies inside entry " + ea_text(a.ea) +
                                   " range";
                } else if (contains_ea(b, a.ea) && a.ea != b.ea) {
                    issue.ea = a.ea;
                    issue.other_ea = b.ea;
                    issue.detail = "entry " + ea_text(a.ea) +
                                   " lies inside entry " + ea_text(b.ea) +
                                   " range";
                } else {
                    issue.ea = a.ea;
                    issue.other_ea = b.ea;
                    issue.detail = "entry ranges overlap: " + ea_text(a.ea) +
                                   " and " + ea_text(b.ea);
                }
                issues->push_back(std::move(issue));
            }
            active.push_back(current);
        }
    }
}

class UnprovenCollector {
public:
    void add(guest_ea ea, guest_ea related_ea, ModuleId module,
             UnprovenReason reason,
             const std::vector<EntryEvidenceSource>& sources,
             std::string detail) {
        const auto key = std::make_tuple(module, ea, related_ea,
                                         static_cast<u8>(reason));
        auto it = index_.find(key);
        if (it == index_.end()) {
            UnprovenRecord record;
            record.ea = ea;
            record.related_ea = related_ea;
            record.module = module;
            record.reason = reason;
            record.sources = sources;
            record.detail = std::move(detail);
            index_.emplace(key, records_.size());
            records_.push_back(std::move(record));
        } else {
            UnprovenRecord& record = records_[it->second];
            record.sources.insert(record.sources.end(), sources.begin(),
                                  sources.end());
            if (record.detail.empty()) {
                record.detail = std::move(detail);
            }
        }
    }

    void add_one(guest_ea ea, guest_ea related_ea, ModuleId module,
                 UnprovenReason reason, EntryEvidenceSource source,
                 std::string detail) {
        add(ea, related_ea, module, reason,
            std::vector<EntryEvidenceSource>{source}, std::move(detail));
    }

    std::vector<UnprovenRecord> take_sorted() {
        for (UnprovenRecord& record : records_) {
            normalize_sources(record.sources);
        }
        std::sort(records_.begin(), records_.end(),
                  [](const UnprovenRecord& a, const UnprovenRecord& b) {
                      if (a.module != b.module) {
                          return a.module < b.module;
                      }
                      if (a.ea != b.ea) {
                          return a.ea < b.ea;
                      }
                      if (a.reason != b.reason) {
                          return static_cast<u8>(a.reason) <
                                 static_cast<u8>(b.reason);
                      }
                      if (a.related_ea != b.related_ea) {
                          return a.related_ea < b.related_ea;
                      }
                      return source_vector_less(a.sources, b.sources);
                  });
        return std::move(records_);
    }

private:
    std::vector<UnprovenRecord> records_;
    std::map<std::tuple<ModuleId, guest_ea, guest_ea, u8>, std::size_t>
        index_;
};

struct EdgeKey {
    ModuleId module = 0;
    guest_ea site_ea = 0;
    guest_ea callee_ea = 0;
    u8 kind = 0;

    bool operator<(const EdgeKey& other) const {
        if (module != other.module) {
            return module < other.module;
        }
        if (site_ea != other.site_ea) {
            return site_ea < other.site_ea;
        }
        if (callee_ea != other.callee_ea) {
            return callee_ea < other.callee_ea;
        }
        return kind < other.kind;
    }
};

EntryOwnershipBuildResult make_failure(std::vector<OwnershipIssue> issues) {
    EntryOwnershipBuildResult result;
    result.ok = false;
    result.issues = std::move(issues);
    return result;
}

}  // namespace

EntryOwnershipBuildResult build_entry_ownership(
    std::span<const ModuleFnDesc> product_roots, ModuleId discovery_module,
    const analysis::DirectCallRootDiscovery* s2,
    const analysis::AddressTakenDiscovery* s3,
    const analysis::LstCandidateDiscovery* s6,
    std::span<const codegen::FunctionExtent> extents_in) {
    std::vector<OwnershipIssue> issues;

    // 1. Structurally validate every supplied extent and index by key.
    std::vector<ExtentRecord> extents;
    extents.reserve(extents_in.size());
    std::map<ExtentKey, std::size_t> extent_by_key;
    for (const codegen::FunctionExtent& input : extents_in) {
        ExtentRecord record = check_extent(input);
        const ExtentKey key{record.module, record.entry_ea};
        if (extent_by_key.find(key) == extent_by_key.end()) {
            extent_by_key.emplace(key, extents.size());
        } else {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::ExtentDuplicate;
            issue.ea = record.entry_ea;
            issue.other_ea = 0;
            issue.module = record.module;
            issue.detail =
                "duplicate FunctionExtent key (module, entry_ea)";
            issues.push_back(std::move(issue));
        }
        extents.push_back(std::move(record));
    }

    // 2. Roots are always entries and require exactly one complete, valid
    //    extent at (root.module_id, root.ea).
    std::vector<OwnershipEntry> entries;
    std::map<ExtentKey, std::size_t> entry_by_key;
    std::set<ExtentKey> seen_roots;
    for (const ModuleFnDesc& root : product_roots) {
        if (root.ea == 0) {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::RootInvalid;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = "root ea is 0";
            issues.push_back(std::move(issue));
            continue;
        }
        EntryEvidenceSource root_source{};
        if (!root_source_for(root.root_kind, &root_source)) {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::RootInvalid;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = "unknown root kind";
            issues.push_back(std::move(issue));
            continue;
        }
        const ExtentKey key{root.module_id, root.ea};
        if (!seen_roots.insert(key).second) {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::RootDuplicate;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = "duplicate root EA in module";
            issues.push_back(std::move(issue));
            continue;
        }
        auto extent_it = extent_by_key.find(key);
        if (extent_it == extent_by_key.end()) {
            bool other_module_exists = false;
            ModuleId other_module = 0;
            for (const ExtentRecord& record : extents) {
                if (record.entry_ea == root.ea &&
                    record.module != root.module_id) {
                    other_module_exists = true;
                    other_module = record.module;
                    break;
                }
            }
            OwnershipIssue issue;
            issue.ea = root.ea;
            issue.module = root.module_id;
            if (other_module_exists) {
                issue.code = OwnershipIssueCode::ExtentModuleMismatch;
                issue.detail = "extent for EA belongs to module " +
                               std::to_string(other_module) +
                               ", not root module";
            } else {
                issue.code = OwnershipIssueCode::ExtentMissing;
                issue.detail = "no FunctionExtent for product root";
            }
            issues.push_back(std::move(issue));
            continue;
        }
        const ExtentRecord& extent = extents[extent_it->second];
        if (!extent.valid) {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::ExtentInvalid;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = extent.detail;
            issues.push_back(std::move(issue));
            continue;
        }
        if (!extent.complete) {
            OwnershipIssue issue;
            issue.code = OwnershipIssueCode::ExtentIncomplete;
            issue.ea = root.ea;
            issue.module = root.module_id;
            issue.detail = "extent.complete is false";
            issues.push_back(std::move(issue));
            continue;
        }
        OwnershipEntry entry;
        entry.ea = root.ea;
        entry.module = root.module_id;
        entry.rva = root.rva;
        entry.is_root = true;
        entry.root_kind = root.root_kind;
        entry.root_owner = root.owner;
        entry.has_export_name = root.export_name != nullptr;
        if (root.export_name != nullptr) {
            entry.export_name = root.export_name;
        }
        entry.export_ordinal = root.ordinal;
        entry.has_export_ordinal = root.has_ordinal;
        entry.sources.push_back(root_source);
        entry.ranges = extent.ranges;
        entries.push_back(std::move(entry));
        entry_by_key.emplace(key, entries.size() - 1);
    }

    sort_entries(entries);
    rebuild_entry_index(entries, &entry_by_key);
    detect_overlaps(entries, &issues);
    if (!issues.empty()) {
        return make_failure(std::move(issues));
    }

    UnprovenCollector unproven;
    std::set<guest_ea> s2_unproven_targets;

    // 3. S2 targets may upgrade only with an independent, valid, complete
    //    extent and only if they do not land mid-entry in the same module.
    if (s2 != nullptr) {
        std::vector<std::size_t> order(s2->candidates.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(),
                         [s2](std::size_t a, std::size_t b) {
                             return s2->candidates[a].ea <
                                    s2->candidates[b].ea;
                         });
        for (std::size_t candidate_index : order) {
            const analysis::FunctionRootCandidate& candidate =
                s2->candidates[candidate_index];
            std::vector<EntryEvidenceSource> candidate_sources;
            for (const analysis::DirectBranchEvidence& evidence :
                 candidate.evidence) {
                candidate_sources.push_back(
                    evidence.kind == analysis::DirectBranchKind::Call
                        ? EntryEvidenceSource::S2DirectCallTarget
                        : EntryEvidenceSource::S2DirectJmpTarget);
            }
            normalize_sources(candidate_sources);

            const ExtentKey key{discovery_module, candidate.ea};
            auto existing = entry_by_key.find(key);
            if (existing != entry_by_key.end()) {
                OwnershipEntry& entry = entries[existing->second];
                entry.sources.insert(entry.sources.end(),
                                     candidate_sources.begin(),
                                     candidate_sources.end());
                continue;
            }

            const OwnershipEntry* container = nullptr;
            for (const OwnershipEntry& entry : entries) {
                if (entry.module != discovery_module) {
                    continue;
                }
                if (contains_ea(entry, candidate.ea)) {
                    container = &entry;
                    break;
                }
            }
            if (container != nullptr) {
                unproven.add(candidate.ea, 0, discovery_module,
                             UnprovenReason::MidEntry, candidate_sources,
                             "S2 candidate is inside entry " +
                                 ea_text(container->ea) + " range");
                s2_unproven_targets.insert(candidate.ea);
                continue;
            }

            auto extent_it = extent_by_key.find(key);
            if (extent_it == extent_by_key.end()) {
                unproven.add(candidate.ea, 0, discovery_module,
                             UnprovenReason::ExtentMissing, candidate_sources,
                             "no FunctionExtent for S2 target");
                s2_unproven_targets.insert(candidate.ea);
                continue;
            }
            const ExtentRecord& extent = extents[extent_it->second];
            if (!extent.valid) {
                unproven.add(candidate.ea, 0, discovery_module,
                             UnprovenReason::ExtentInvalid, candidate_sources,
                             extent.detail);
                s2_unproven_targets.insert(candidate.ea);
                continue;
            }
            if (!extent.complete) {
                unproven.add(candidate.ea, 0, discovery_module,
                             UnprovenReason::ExtentIncomplete,
                             candidate_sources, "extent.complete is false");
                s2_unproven_targets.insert(candidate.ea);
                continue;
            }
            OwnershipEntry entry;
            entry.ea = candidate.ea;
            entry.module = discovery_module;
            entry.rva = candidate.rva;
            entry.is_root = false;
            entry.sources = candidate_sources;
            entry.ranges = extent.ranges;
            entries.push_back(std::move(entry));
            entry_by_key.emplace(key, entries.size() - 1);
        }

        sort_entries(entries);
        rebuild_entry_index(entries, &entry_by_key);
        detect_overlaps(entries, &issues);
        if (!issues.empty()) {
            return make_failure(std::move(issues));
        }
    }

    // 4. Ownership edges over S2 evidence; owner/callee stay in
    //    discovery_module.
    std::vector<OwnershipEdge> edges;
    std::set<EdgeKey> edge_seen;
    if (s2 != nullptr) {
        auto add_edge = [&](OwnershipEdgeKind kind,
                            const OwnershipEntry& owner,
                            const analysis::DirectBranchEvidence& evidence) {
            OwnershipEdge edge;
            edge.site_ea = evidence.source_ea;
            edge.owner_ea = owner.ea;
            edge.callee_ea = evidence.target_ea;
            edge.module = discovery_module;
            edge.kind = kind;
            edge.mnemonic = evidence.mnemonic;
            edge.length = evidence.length;
            edge.byte_count = evidence.byte_count;
            edge.bytes = evidence.bytes;
            const EdgeKey key{edge.module, edge.site_ea, edge.callee_ea,
                              static_cast<u8>(kind)};
            if (edge_seen.insert(key).second) {
                edges.push_back(std::move(edge));
            }
        };

        for (const analysis::FunctionRootCandidate& candidate :
             s2->candidates) {
            for (const analysis::DirectBranchEvidence& evidence :
                 candidate.evidence) {
                const guest_ea site = evidence.source_ea;
                const guest_ea target = evidence.target_ea;
                const bool is_call =
                    evidence.kind == analysis::DirectBranchKind::Call;
                const EntryEvidenceSource source =
                    is_call ? EntryEvidenceSource::S2DirectCallTarget
                            : EntryEvidenceSource::S2DirectJmpTarget;

                std::size_t owner_index = entries.size();
                std::size_t owner_count = 0;
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    if (entries[i].module != discovery_module) {
                        continue;
                    }
                    if (!contains_ea(entries[i], site)) {
                        continue;
                    }
                    ++owner_count;
                    if (owner_count == 1) {
                        owner_index = i;
                    }
                }
                if (owner_count == 0) {
                    unproven.add_one(site, target, discovery_module,
                                     UnprovenReason::NoOwnerEntry, source,
                                     "no entry range contains edge site");
                    continue;
                }
                if (owner_count > 1) {
                    OwnershipIssue issue;
                    issue.code = OwnershipIssueCode::CodeOverlap;
                    issue.ea = site;
                    issue.other_ea = target;
                    issue.module = discovery_module;
                    issue.detail =
                        "edge site is inside more than one entry range";
                    issues.push_back(std::move(issue));
                    continue;
                }
                const OwnershipEntry& owner = entries[owner_index];
                const bool target_is_entry =
                    entry_by_key.find(ExtentKey{discovery_module, target}) !=
                    entry_by_key.end();
                if (is_call) {
                    if (target_is_entry) {
                        add_edge(OwnershipEdgeKind::DirectCall, owner,
                                 evidence);
                    } else if (s2_unproven_targets.find(target) ==
                               s2_unproven_targets.end()) {
                        unproven.add_one(
                            site, target, discovery_module,
                            UnprovenReason::CalleeNotEntry, source,
                            "direct call target is not an entry");
                    }
                } else {
                    if (contains_ea(owner, target)) {
                        // Ordinary in-function jmp: no ownership edge.
                    } else if (target_is_entry) {
                        add_edge(OwnershipEdgeKind::TailJmp, owner, evidence);
                    } else if (s2_unproven_targets.find(target) ==
                               s2_unproven_targets.end()) {
                        unproven.add_one(
                            site, target, discovery_module,
                            UnprovenReason::TailTargetNotEntry, source,
                            "direct jmp target is not an entry");
                    }
                }
            }
        }
        if (!issues.empty()) {
            return make_failure(std::move(issues));
        }
    }

    // 5. S3/S6 never produce entries in this slice.
    if (s3 != nullptr) {
        for (const analysis::AddressTakenCandidate& candidate :
             s3->candidates) {
            unproven.add_one(
                candidate.ea, 0, discovery_module,
                UnprovenReason::S3NotEntry,
                s3_source_for(candidate.classification),
                "S3 address-taken candidate is not an entry in this slice");
        }
    }
    if (s6 != nullptr) {
        for (const analysis::LstCandidate& candidate : s6->candidates) {
            unproven.add_one(
                candidate.ea, 0, discovery_module,
                UnprovenReason::S6NotEntry,
                s6_source_for(candidate.disposition),
                "S6 .lst candidate is not an entry in this slice");
        }
    }

    // 6. Unreferenced extents never create entries.
    std::set<ExtentKey> referenced;
    for (const ModuleFnDesc& root : product_roots) {
        if (root.ea != 0) {
            referenced.insert(ExtentKey{root.module_id, root.ea});
        }
    }
    if (s2 != nullptr) {
        for (const analysis::FunctionRootCandidate& candidate :
             s2->candidates) {
            referenced.insert(ExtentKey{discovery_module, candidate.ea});
        }
    }
    for (const ExtentRecord& extent : extents) {
        if (referenced.find(ExtentKey{extent.module, extent.entry_ea}) !=
            referenced.end()) {
            continue;
        }
        if (extent.valid) {
            unproven.add(extent.entry_ea, 0, extent.module,
                         UnprovenReason::ExtentWithoutSource,
                         std::vector<EntryEvidenceSource>{},
                         "extent is not referenced by any root or S2 target");
        } else {
            unproven.add(extent.entry_ea, 0, extent.module,
                         UnprovenReason::ExtentInvalid,
                         std::vector<EntryEvidenceSource>{}, extent.detail);
        }
    }

    // 7. Deterministic finalization.
    for (OwnershipEntry& entry : entries) {
        normalize_sources(entry.sources);
    }
    std::sort(edges.begin(), edges.end(),
              [](const OwnershipEdge& a, const OwnershipEdge& b) {
                  if (a.site_ea != b.site_ea) {
                      return a.site_ea < b.site_ea;
                  }
                  if (a.callee_ea != b.callee_ea) {
                      return a.callee_ea < b.callee_ea;
                  }
                  if (a.kind != b.kind) {
                      return static_cast<u8>(a.kind) <
                             static_cast<u8>(b.kind);
                  }
                  if (a.module != b.module) {
                      return a.module < b.module;
                  }
                  return a.owner_ea < b.owner_ea;
              });

    EntryOwnershipBuildResult result;
    result.ok = true;
    result.manifest.entries = std::move(entries);
    result.manifest.edges = std::move(edges);
    result.manifest.unproven = unproven.take_sorted();
    return result;
}

}  // namespace age::engine::abi
