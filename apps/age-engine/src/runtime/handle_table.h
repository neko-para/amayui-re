#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace age::runtime {

// Kernel/Win32 object tags stored in HandleTable.  Every operation that looks
// up, closes or duplicates a handle names the tag it expects, so a stale or
// mistyped handle from another object family is rejected rather than
// reinterpreted.
enum class HandleTag : std::uint8_t {
    File = 1,
    Event = 2,
    Mutex = 3,
    Thread = 4,
    Mapping = 5,
    Find = 6,
};

// Guest-visible handle values.  A handle table never issues these values.
inline constexpr std::uint32_t kNullHandle = 0;
inline constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;

// Process-level kernel/Win32 handle table.
//
// The table owns its own mutex; there is no process-wide lock.  Methods never
// call guest code and never return a raw object pointer: callers receive a
// std::shared_ptr that keeps the referenced object alive after the table lock
// is released, even if the handle is closed concurrently.  Closing a handle
// only drops the table's reference; the object is destroyed when the last
// lookup/duplicate reference is released outside the lock.
//
// Handle values are issued from a monotonically increasing counter starting
// at 1.  Values are never reused within the lifetime of a table (including
// after close and across duplicates), so an old handle can never alias a new
// object.  0 (failure / null) and 0xFFFFFFFF (INVALID_HANDLE_VALUE) are never
// issued.  When the counter reaches 0xFFFFFFFF the table is exhausted and
// further issuance fails loudly with kNullHandle instead of wrapping.
class HandleTable {
public:
    // Auditable issuance counters.  last_issued is kNullHandle before the
    // first successful issuance; issued == live + closed at all times.
    struct Stats {
        std::uint64_t issued = 0;
        std::uint64_t closed = 0;
        std::uint64_t live = 0;
        std::uint32_t last_issued = kNullHandle;
        bool exhausted = false;
    };

    HandleTable() = default;
    ~HandleTable() = default;

    HandleTable(const HandleTable&) = delete;
    HandleTable& operator=(const HandleTable&) = delete;
    HandleTable(HandleTable&&) = delete;
    HandleTable& operator=(HandleTable&&) = delete;

    // Registers object under tag and returns its new handle.  Returns
    // kNullHandle when object is null, tag is not a known HandleTag, or the
    // value space is exhausted.  A failed add never consumes a handle value.
    [[nodiscard]] std::uint32_t add(HandleTag tag, std::shared_ptr<void> object);

    template <typename T>
    [[nodiscard]] std::uint32_t add(HandleTag tag, std::shared_ptr<T> object) {
        return add(tag, std::shared_ptr<void>(std::move(object)));
    }

    // Returns a strong reference to the object when handle is live and its tag
    // equals expected_tag; otherwise returns an empty pointer.  The table lock
    // is released before the caller uses the returned object.
    [[nodiscard]] std::shared_ptr<void> lookup(std::uint32_t handle, HandleTag expected_tag) const;

    template <typename T>
    [[nodiscard]] std::shared_ptr<T> lookup(std::uint32_t handle, HandleTag expected_tag) const {
        return std::static_pointer_cast<T>(lookup(handle, expected_tag));
    }

    // Removes handle from the lookup domain.  Returns false (and leaves the
    // table unchanged) when the handle is unknown or already closed.
    bool close(std::uint32_t handle);
    // Tag-checked close: on mismatch returns false and leaves the live entry
    // untouched.
    bool close(std::uint32_t handle, HandleTag expected_tag);

    // Creates an independent handle denoting the same object under the same
    // tag.  Returns kNullHandle when handle is unknown, its tag differs from
    // expected_tag, or the value space is exhausted.
    [[nodiscard]] std::uint32_t duplicate(std::uint32_t handle, HandleTag expected_tag);
    // Untyped duplicate for callers that accept whatever tag the source handle
    // carries; the new handle keeps the source tag.
    [[nodiscard]] std::uint32_t duplicate(std::uint32_t handle);

    // Consistent snapshot of the issuance counters.
    Stats stats() const;

private:
    struct Entry {
        HandleTag tag = HandleTag::File;
        std::shared_ptr<void> object;
    };

    static bool valid_tag(HandleTag tag) noexcept;

    // Caller holds mutex_ and keeps object alive until after the lock is
    // released.  Never destroys the last reference while the lock is held.
    std::uint32_t issue_locked(HandleTag tag, const std::shared_ptr<void>& object);

    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, Entry> entries_;
    std::uint32_t next_value_ = 1;
    std::uint32_t last_issued_ = kNullHandle;
    std::uint64_t issued_ = 0;
    std::uint64_t closed_ = 0;
    bool exhausted_ = false;
};

}  // namespace age::runtime
