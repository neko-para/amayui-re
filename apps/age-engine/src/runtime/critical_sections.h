// age-engine · guest-visible CRITICAL_SECTION side table（runtime 层）
//
// 从 `win32/kernel32_sync_mem.cpp` 抽出的共享实现：guest 的 CRITICAL_SECTION
// （x86 0x18 字节）按 guest EA 映射到宿主 `std::recursive_mutex`。audio feeder 与
// 主线程必须共用同一份 mutex 实例，所以音频引擎（runtime 层）不能依赖 win32
// shim 库；这里提供两处共用的 API。
//
//   * 表项本身有独立互斥锁；进入时先拿到 shared_ptr 再释放表锁，阻塞发生在
//     recursive_mutex 上（不持表锁）。
//   * guest 字段布局与 kernel32 shim 原有实现一致：
//       +0x04 LockCount  +0x08 RecursionCount  +0x0C OwningThread  +0x14 SpinCount
//   * 所有返回 bool 的函数在失败时通过 `err` 给出可读原因；调用方决定 abort 还是
//     记入 feeder_error（不在这里直接终止宿主）。
#pragma once

#include <cstdint>
#include <string>

namespace age::runtime {

class MemoryArena;

namespace critical_sections {

constexpr std::uint32_t kSize = 0x18u;
constexpr std::uint32_t kLockCount = 0x04u;
constexpr std::uint32_t kRecursionCount = 0x08u;
constexpr std::uint32_t kOwningThread = 0x0Cu;
constexpr std::uint32_t kSpinCount = 0x14u;

// Zeroes the guest structure, records SpinCount and installs a fresh mutex for
// the address.  Fails (without modifying the table) when the range is not
// writable.
bool initialize(MemoryArena& memory, std::uint32_t address,
                std::uint32_t spin_count, std::string* err);

// Blocks until the section is acquired, then mirrors LockCount / RecursionCount
// / OwningThread using `guest_thread_id` as the owner identity.
bool enter_as(MemoryArena& memory, std::uint32_t address,
              std::uint32_t guest_thread_id, std::string* err);

// Unlocks one recursion level.  `guest_thread_id` must equal OwningThread.
bool leave_as(MemoryArena& memory, std::uint32_t address,
              std::uint32_t guest_thread_id, std::string* err);

// Drops the side-table entry (guest bytes are cleared by the shim itself).
void erase(std::uint32_t address);

// Reads OwningThread (0 when unreadable / not owned).
std::uint32_t owner(const MemoryArena& memory, std::uint32_t address);

// Releases every recursion level held by `guest_thread_id` in the side table.
// Used before joining the audio feeder so a slot CS the main thread still holds
// cannot deadlock the feeder; the calling host thread must be the one that
// acquired those recursive_mutexes.
void release_all(MemoryArena& memory, std::uint32_t guest_thread_id);

}  // namespace critical_sections
}  // namespace age::runtime
