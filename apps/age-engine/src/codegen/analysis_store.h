// Module 03 M1a typed, versioned AnalysisStore (design-03-m1a-action-ir §5.2).
//
// Values are immutable shared_ptr<const T> snapshots bound to their
// AnalysisId; stamps carry the canonical input dependency set. The store is an
// explicit object owned by the PassManager/pipeline context. No global/static
// state, no raw-pointer keys, no lazy analyzer calls, no product/out/emitter
// dependency.
#pragma once

#include <any>
#include <compare>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <typeinfo>
#include <vector>

#include "codegen/pass_types.h"

namespace age::engine::codegen {

// Type binding between an AnalysisId and the stored value type
// (std::shared_ptr<const T>). Implemented in action_analysis.cpp.
bool analysis_value_type_matches(AnalysisId id, const std::type_info& type);

// A pass-published analysis value (std::any holds shared_ptr<const T>).
struct AnalysisSubmission {
    AnalysisIdentity id;
    CacheStamp stamp;
    std::any value;
};

// Manager's atomic analysis commit plan: invalidate these dependency keys
// (all revisions) first, then publish the new entries.
struct AnalysisCommitPlan {
    std::vector<DependencyKey> invalidate;  // deduped, canonical order
    std::vector<AnalysisSubmission> publish;
};

class AnalysisStore {
public:
    // Test/owner direct query/lazy compute. Provider passes never call compute.
    template <class T>
    std::shared_ptr<const T> get_or_compute(
        const AnalysisIdentity& id, const CacheStamp& stamp,
        const std::function<T()>& compute) {
        CacheStamp canonical = stamp;
        std::string error;
        if (!canonicalize(&canonical, &error)) {
            return nullptr;
        }
        if (id.id == AnalysisId::None ||
            !analysis_value_type_matches(
                id.id, typeid(std::shared_ptr<const T>))) {
            return nullptr;
        }
        const auto it = entries_.find(id);
        if (it != entries_.end() && it->second.stamp == canonical) {
            const auto* value =
                std::any_cast<std::shared_ptr<const T>>(&it->second.value);
            if (value != nullptr) {
                return *value;
            }
            return nullptr;
        }
        std::shared_ptr<const T> computed =
            std::make_shared<const T>(compute());
        Entry entry;
        entry.stamp = std::move(canonical);
        entry.value = computed;
        entries_[id] = std::move(entry);
        return computed;
    }

    template <class T>
    std::shared_ptr<const T> get(const AnalysisIdentity& id,
                                 const CacheStamp& stamp) const {
        CacheStamp canonical = stamp;
        std::string error;
        if (!canonicalize(&canonical, &error)) {
            return nullptr;
        }
        if (id.id == AnalysisId::None ||
            !analysis_value_type_matches(
                id.id, typeid(std::shared_ptr<const T>))) {
            return nullptr;
        }
        const auto it = entries_.find(id);
        if (it == entries_.end() || !(it->second.stamp == canonical)) {
            return nullptr;
        }
        const auto* value =
            std::any_cast<std::shared_ptr<const T>>(&it->second.value);
        return value != nullptr ? *value : nullptr;
    }

    // Direct publish (tests/owner seeding; PassManager commits via plan).
    template <class T>
    bool publish(const AnalysisIdentity& id, const CacheStamp& stamp,
                 std::shared_ptr<const T> value) {
        if (id.id == AnalysisId::None || value == nullptr) {
            return false;
        }
        CacheStamp canonical = stamp;
        std::string error;
        if (!canonicalize(&canonical, &error)) {
            return false;
        }
        if (!analysis_value_type_matches(
                id.id, typeid(std::shared_ptr<const T>))) {
            return false;
        }
        Entry entry;
        entry.stamp = std::move(canonical);
        entry.value = std::move(value);
        entries_[id] = std::move(entry);
        return true;
    }

    // Unconditionally remove every entry whose stamp depends on this key
    // (kind + unit + plan kind/id, ignoring revisions).
    void invalidate_dependents(const DependencyKey& key);
    void invalidate_all();
    std::size_t size() const { return entries_.size(); }

    // Read-only snapshot of the current stamp for identity (for manager
    // preserved checks). Returns false if no current entry exists.
    bool find_entry_stamp(const AnalysisIdentity& id, CacheStamp* out) const;

    // Manager commit protocol: preflight is read-only; commit_preflighted is
    // copy-on-swap and has no failure path after a successful preflight.
    bool preflight_commit(const AnalysisCommitPlan& plan,
                          std::vector<PassDiagnostic>* diagnostics) const;
    void commit_preflighted(const AnalysisCommitPlan& plan);

private:
    struct Entry {
        CacheStamp stamp;
        std::any value;
    };
    std::map<AnalysisIdentity, Entry> entries_;  // ordered; per instance
};

}  // namespace age::engine::codegen
