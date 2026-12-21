#include "handle_table.h"

namespace age::runtime {

bool HandleTable::valid_tag(HandleTag tag) noexcept {
    switch (tag) {
    case HandleTag::File:
    case HandleTag::Event:
    case HandleTag::Mutex:
    case HandleTag::Thread:
    case HandleTag::Mapping:
    case HandleTag::Find:
        return true;
    }
    return false;
}

std::uint32_t HandleTable::issue_locked(HandleTag tag, const std::shared_ptr<void>& object) {
    if (!valid_tag(tag) || !object) {
        return kNullHandle;
    }
    if (next_value_ == kNullHandle || next_value_ >= kInvalidHandleValue) {
        exhausted_ = true;
        return kNullHandle;
    }

    Entry entry;
    entry.tag = tag;
    entry.object = object;
    const std::uint32_t handle = next_value_;
    const auto inserted = entries_.emplace(handle, std::move(entry));
    if (!inserted.second) {
        // Unreachable while values are never reused; fail without consuming
        // the value or advancing the counters.
        return kNullHandle;
    }

    ++next_value_;
    if (next_value_ == kInvalidHandleValue) {
        exhausted_ = true;
    }
    ++issued_;
    last_issued_ = handle;
    return handle;
}

std::uint32_t HandleTable::add(HandleTag tag, std::shared_ptr<void> object) {
    if (!object) {
        return kNullHandle;
    }
    std::uint32_t handle = kNullHandle;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // `object` keeps its reference until after the lock is released, so a
        // failed add cannot destroy the last reference under the lock.
        handle = issue_locked(tag, object);
    }
    return handle;
}

std::shared_ptr<void> HandleTable::lookup(std::uint32_t handle, HandleTag expected_tag) const {
    if (handle == kNullHandle || handle == kInvalidHandleValue) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(handle);
    if (it == entries_.end() || it->second.tag != expected_tag) {
        return nullptr;
    }
    return it->second.object;
}

bool HandleTable::close(std::uint32_t handle) {
    // Declared before the lock scope so the last reference (if any) is
    // released only after mutex_ has been unlocked.
    std::shared_ptr<void> released;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(handle);
        if (it == entries_.end()) {
            return false;
        }
        released = std::move(it->second.object);
        entries_.erase(it);
        ++closed_;
    }
    return true;
}

bool HandleTable::close(std::uint32_t handle, HandleTag expected_tag) {
    std::shared_ptr<void> released;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(handle);
        if (it == entries_.end() || it->second.tag != expected_tag) {
            return false;
        }
        released = std::move(it->second.object);
        entries_.erase(it);
        ++closed_;
    }
    return true;
}

std::uint32_t HandleTable::duplicate(std::uint32_t handle, HandleTag expected_tag) {
    std::shared_ptr<void> original;
    std::uint32_t result = kNullHandle;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(handle);
        if (it == entries_.end() || it->second.tag != expected_tag) {
            return kNullHandle;
        }
        // Keep an independent reference alive until after the lock scope: the
        // issue path may rehash entries_ and invalidate `it`.
        original = it->second.object;
        result = issue_locked(expected_tag, original);
    }
    return result;
}

std::uint32_t HandleTable::duplicate(std::uint32_t handle) {
    std::shared_ptr<void> original;
    std::uint32_t result = kNullHandle;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(handle);
        if (it == entries_.end()) {
            return kNullHandle;
        }
        const HandleTag tag = it->second.tag;
        original = it->second.object;
        result = issue_locked(tag, original);
    }
    return result;
}

HandleTable::Stats HandleTable::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats result;
    result.issued = issued_;
    result.closed = closed_;
    result.live = static_cast<std::uint64_t>(entries_.size());
    result.last_issued = last_issued_;
    result.exhausted = exhausted_;
    return result;
}

}  // namespace age::runtime
