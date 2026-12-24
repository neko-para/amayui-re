#include "critical_sections.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "memory_arena.h"

namespace age::runtime::critical_sections {
namespace {

std::mutex g_table_mutex;
std::unordered_map<std::uint32_t, std::shared_ptr<std::recursive_mutex>>
    g_table;

bool valid_address(std::uint32_t address) {
    return address != 0u &&
           static_cast<std::uint64_t>(address) + kSize <=
               (std::uint64_t{1} << 32);
}

void set_error(std::string* err, const char* text) {
    if (err != nullptr) *err = text;
}

std::shared_ptr<std::recursive_mutex> lookup(std::uint32_t address) {
    std::lock_guard<std::mutex> lock(g_table_mutex);
    const auto it = g_table.find(address);
    return it == g_table.end() ? nullptr : it->second;
}

std::shared_ptr<std::recursive_mutex> get_or_create(std::uint32_t address) {
    std::lock_guard<std::mutex> lock(g_table_mutex);
    auto& slot = g_table[address];
    if (!slot) slot = std::make_shared<std::recursive_mutex>();
    return slot;
}

}  // namespace

bool initialize(MemoryArena& memory, std::uint32_t address,
                std::uint32_t spin_count, std::string* err) {
    if (!valid_address(address)) {
        set_error(err, "invalid lpCriticalSection");
        return false;
    }
    for (std::uint32_t offset = 0u; offset < kSize; offset += 4u) {
        if (!memory.wr32(address + offset, 0u)) {
            set_error(err, "cannot clear lpCriticalSection");
            return false;
        }
    }
    if (!memory.wr32(address + kSpinCount, spin_count)) {
        set_error(err, "cannot write SpinCount");
        return false;
    }
    std::lock_guard<std::mutex> lock(g_table_mutex);
    g_table[address] = std::make_shared<std::recursive_mutex>();
    return true;
}

bool enter_as(MemoryArena& memory, std::uint32_t address,
              std::uint32_t guest_thread_id, std::string* err) {
    if (!valid_address(address)) {
        set_error(err, "invalid lpCriticalSection");
        return false;
    }
    const std::shared_ptr<std::recursive_mutex> mutex =
        get_or_create(address);
    mutex->lock();
    const auto recursion = memory.rd32(address + kRecursionCount);
    if (!recursion.has_value()) {
        mutex->unlock();
        set_error(err, "cannot read RecursionCount");
        return false;
    }
    if (*recursion == 0xFFFFFFFFu) {
        mutex->unlock();
        set_error(err, "RecursionCount overflow");
        return false;
    }
    if (*recursion == 0u &&
        !memory.wr32(address + kOwningThread, guest_thread_id)) {
        mutex->unlock();
        set_error(err, "cannot write OwningThread");
        return false;
    }
    const std::uint32_t next = *recursion + 1u;
    if (!memory.wr32(address + kRecursionCount, next) ||
        !memory.wr32(address + kLockCount, next - 1u)) {
        mutex->unlock();
        set_error(err, "cannot update critical section counts");
        return false;
    }
    return true;
}

bool leave_as(MemoryArena& memory, std::uint32_t address,
              std::uint32_t guest_thread_id, std::string* err) {
    if (!valid_address(address)) {
        set_error(err, "invalid lpCriticalSection");
        return false;
    }
    const std::shared_ptr<std::recursive_mutex> mutex = lookup(address);
    if (!mutex) {
        set_error(err, "lpCriticalSection was not initialized");
        return false;
    }
    const auto recursion = memory.rd32(address + kRecursionCount);
    const auto owner = memory.rd32(address + kOwningThread);
    if (!recursion.has_value() || !owner.has_value()) {
        set_error(err, "cannot read critical section state");
        return false;
    }
    if (*recursion == 0u || *owner != guest_thread_id) {
        set_error(err, "unbalanced or foreign-thread LeaveCriticalSection");
        return false;
    }
    const std::uint32_t next = *recursion - 1u;
    if (!memory.wr32(address + kRecursionCount, next) ||
        !memory.wr32(address + kLockCount, next - 1u)) {
        set_error(err, "cannot update critical section counts");
        return false;
    }
    if (next == 0u &&
        !memory.wr32(address + kOwningThread, 0u)) {
        set_error(err, "cannot clear OwningThread");
        return false;
    }
    mutex->unlock();
    return true;
}

void erase(std::uint32_t address) {
    std::lock_guard<std::mutex> lock(g_table_mutex);
    g_table.erase(address);
}

std::uint32_t owner(const MemoryArena& memory, std::uint32_t address) {
    if (!valid_address(address)) return 0u;
    const auto value = memory.rd32(address + kOwningThread);
    return value.has_value() ? *value : 0u;
}

void release_all(MemoryArena& memory, std::uint32_t guest_thread_id) {
    if (guest_thread_id == 0u) return;
    std::vector<std::pair<std::uint32_t, std::shared_ptr<std::recursive_mutex>>>
        entries;
    {
        std::lock_guard<std::mutex> lock(g_table_mutex);
        entries.reserve(g_table.size());
        for (const auto& item : g_table) {
            entries.emplace_back(item.first, item.second);
        }
    }
    for (const auto& item : entries) {
        const std::uint32_t address = item.first;
        const std::shared_ptr<std::recursive_mutex>& mutex = item.second;
        if (!mutex || !valid_address(address)) continue;
        for (std::uint32_t guard = 0u; guard < 1024u; ++guard) {
            const auto recursion = memory.rd32(address + kRecursionCount);
            const auto owner_value = memory.rd32(address + kOwningThread);
            if (!recursion.has_value() || !owner_value.has_value()) break;
            if (*recursion == 0u || *owner_value != guest_thread_id) break;
            const std::uint32_t next = *recursion - 1u;
            if (!memory.wr32(address + kRecursionCount, next) ||
                !memory.wr32(address + kLockCount, next - 1u)) {
                break;
            }
            if (next == 0u &&
                !memory.wr32(address + kOwningThread, 0u)) {
                break;
            }
            mutex->unlock();
            if (next == 0u) break;
        }
    }
}

}  // namespace age::runtime::critical_sections
