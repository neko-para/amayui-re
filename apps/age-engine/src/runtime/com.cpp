// Guest-visible COM object registry and generic IUnknown methods.

#include "com.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "memory_arena.h"
#include "os_state.h"
#include "guest_heap.h"

namespace age::runtime {

namespace {

constexpr std::uint32_t kGuestPageSize = 4096u;

[[noreturn]] void com_abort(const char* what, std::uint32_t address) {
    std::fprintf(stderr, "age-engine COM abort: %s (0x%08X)\n", what,
                 static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

bool commit_block(ThreadCtx& thread, std::uint32_t address,
                  std::uint32_t bytes) {
    if (thread.process == nullptr || address == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(address) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    const std::uint32_t page_base = address & ~(kGuestPageSize - 1u);
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + (kGuestPageSize - 1u)) & ~static_cast<std::uint64_t>(kGuestPageSize - 1u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base, MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

void write_refcount(ThreadCtx& thread, std::uint32_t obj,
                    std::uint32_t value) {
    if (thread.process == nullptr ||
        !thread.process->memory().wr32(obj + 4u, value)) {
        com_abort("guest refcount write failed", obj);
    }
}

}  // namespace

ComRegistry::~ComRegistry() = default;

std::uint32_t ComRegistry::create_object(ThreadCtx& thread,
                                         const ComVtableSpec* spec,
                                         std::uint32_t user,
                                         ComOnZero on_zero) {
    if (thread.process == nullptr || spec == nullptr || spec->iface == nullptr ||
        spec->slots == nullptr || spec->slot_count == 0u ||
        spec->slot_count > 1024u) {
        std::fprintf(stderr,
                     "age-engine COM: create_object rejected an invalid "
                     "vtable spec\n");
        std::fflush(stderr);
        return 0u;
    }
    for (std::uint32_t i = 0; i < spec->slot_count; ++i) {
        if (spec->slots[i].offset != i * 4u) {
            std::fprintf(stderr,
                         "age-engine COM: create_object: %s slot %u has "
                         "non-contiguous offset 0x%X\n",
                         spec->iface, static_cast<unsigned>(i),
                         static_cast<unsigned>(spec->slots[i].offset));
            std::fflush(stderr);
            return 0u;
        }
    }

    auto& heap = thread.process->heap();
    const std::uint32_t vtable_bytes = spec->slot_count * 4u;
    const std::uint32_t object_bytes = user != 0u ? 12u : 8u;

    const std::uint32_t vtable = heap.allocate(vtable_bytes, 16u);
    if (vtable == 0u) {
        std::fprintf(stderr,
                     "age-engine COM: create_object: heap allocation failed "
                     "for %s vtable (%u bytes)\n",
                     spec->iface, static_cast<unsigned>(vtable_bytes));
        std::fflush(stderr);
        return 0u;
    }
    if (!commit_block(thread, vtable, vtable_bytes)) {
        (void)heap.release(vtable);
        std::fprintf(stderr,
                     "age-engine COM: create_object: page commit failed for %s "
                     "vtable 0x%08X\n",
                     spec->iface, static_cast<unsigned>(vtable));
        std::fflush(stderr);
        return 0u;
    }

    const std::uint32_t obj = heap.allocate(object_bytes, 16u);
    if (obj == 0u) {
        (void)heap.release(vtable);
        std::fprintf(stderr,
                     "age-engine COM: create_object: heap allocation failed "
                     "for %s object\n",
                     spec->iface);
        std::fflush(stderr);
        return 0u;
    }
    if (!commit_block(thread, obj, object_bytes)) {
        (void)heap.release(obj);
        (void)heap.release(vtable);
        std::fprintf(stderr,
                     "age-engine COM: create_object: page commit failed for %s "
                     "object 0x%08X\n",
                     spec->iface, static_cast<unsigned>(obj));
        std::fflush(stderr);
        return 0u;
    }

    auto& memory = thread.process->memory();
    bool written = true;
    for (std::uint32_t i = 0; i < spec->slot_count; ++i) {
        written = written &&
                  memory.wr32(vtable + spec->slots[i].offset,
                              spec->slots[i].token);
    }
    written = written && memory.wr32(obj, vtable);
    written = written && memory.wr32(obj + 4u, 1u);
    if (user != 0u) written = written && memory.wr32(obj + 8u, user);
    if (!written) {
        (void)heap.release(obj);
        (void)heap.release(vtable);
        std::fprintf(stderr,
                     "age-engine COM: create_object: guest write failed for "
                     "%s vtable=0x%08X obj=0x%08X\n",
                     spec->iface, static_cast<unsigned>(vtable),
                     static_cast<unsigned>(obj));
        std::fflush(stderr);
        return 0u;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (objects_.find(obj) != objects_.end()) {
        (void)heap.release(obj);
        (void)heap.release(vtable);
        com_abort("create_object: duplicate guest object address", obj);
    }
    Object object;
    object.vtable = vtable;
    object.slot_count = spec->slot_count;
    object.refcount = 1u;
    object.bytes = object_bytes;
    object.user = user;
    object.generation = next_generation_++;
    if (next_generation_ == 0u) next_generation_ = 1u;
    object.on_zero = on_zero;
    object.iface = spec->iface;
    objects_.emplace(obj, std::move(object));
    return obj;
}

std::uint32_t ComRegistry::add_ref(ThreadCtx& thread, std::uint32_t obj) {
    if (thread.process == nullptr) return 0u;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    if (it == objects_.end()) return 0u;
    Object& object = it->second;
    if (object.refcount == 0xFFFFFFFFu) {
        com_abort("add_ref: reference count overflow", obj);
    }
    ++object.refcount;
    write_refcount(thread, obj, object.refcount);
    return object.refcount;
}

std::uint32_t ComRegistry::release(ThreadCtx& thread, std::uint32_t obj) {
    if (thread.process == nullptr) return 0u;
    ComOnZero on_zero = nullptr;
    std::uint32_t user = 0u;
    std::uint32_t vtable = 0u;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = objects_.find(obj);
        if (it == objects_.end()) return 0u;
        Object& object = it->second;
        if (object.refcount > 1u) {
            --object.refcount;
            write_refcount(thread, obj, object.refcount);
            return object.refcount;
        }
        on_zero = object.on_zero;
        user = object.user;
        vtable = object.vtable;
        objects_.erase(it);
        write_refcount(thread, obj, 0u);
    }
    if (on_zero != nullptr) on_zero(thread, user);
    auto& heap = thread.process->heap();
    if (vtable != 0u) (void)heap.release(vtable);
    (void)heap.release(obj);
    return 0u;
}

bool ComRegistry::find(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return objects_.find(obj) != objects_.end();
}

std::uint32_t ComRegistry::ref_count(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it == objects_.end() ? 0u : it->second.refcount;
}

std::uint32_t ComRegistry::user_of(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it == objects_.end() ? 0u : it->second.user;
}

std::uint32_t ComRegistry::vtable_of(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it == objects_.end() ? 0u : it->second.vtable;
}

std::string ComRegistry::iface_of(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it == objects_.end() ? std::string() : it->second.iface;
}

std::uint32_t ComRegistry::generation_of(std::uint32_t obj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it == objects_.end() ? 0u : it->second.generation;
}

bool ComRegistry::is_interface(std::uint32_t obj, const char* iface) const {
    if (iface == nullptr) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = objects_.find(obj);
    return it != objects_.end() && it->second.iface == iface;
}

}  // namespace age::runtime

// ---------------------------------------------------------------------------
// Generic IUnknown methods (semantic layer).  An object may override the QI
// slot with an interface-specific implementation that also accepts its own
// IID; this generic version accepts only IID_IUnknown.
// ---------------------------------------------------------------------------

namespace age::runtime::win32::com {

namespace {

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kENoInterface = 0x80004002u;
constexpr std::uint32_t kEInvalidArg = 0x80070057u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

[[noreturn]] void unknown_this(const char* method, std::uint32_t self) {
    std::fprintf(stderr,
                 "age-engine COM abort: IUnknown::%s: this=0x%08X is not a "
                 "live COM object\n",
                 method, static_cast<unsigned>(self));
    std::fflush(stderr);
    std::abort();
}

bool readable_16(const MemoryArena& memory, std::uint32_t address) {
    if (address == 0u) return false;
    if (static_cast<std::uint64_t>(address) + 16u > (std::uint64_t{1} << 32)) {
        return false;
    }
    for (std::uint32_t i = 0; i < 16u; ++i) {
        if (!memory.rd8(address + i).has_value()) return false;
    }
    return true;
}

}  // namespace

std::uint32_t com_IUnknown_QueryInterface(ThreadCtx& thread,
                                          std::uint32_t self,
                                          std::uint32_t riid,
                                          std::uint32_t ppv) {
    if (thread.process == nullptr) return kEInvalidArg;
    auto& com = thread.process->com();
    if (!com.find(self)) unknown_this("QueryInterface", self);
    auto& memory = thread.process->memory();
    if (ppv == 0u || !memory.wr32(ppv, 0u)) return kEInvalidArg;
    if (riid == 0u || !readable_16(memory, riid)) return kEInvalidArg;
    bool same_unknown = true;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        const auto value = memory.rd8(riid + i);
        if (!value.has_value() || *value != kIidUnknown[i]) {
            same_unknown = false;
            break;
        }
    }
    if (!same_unknown) return kENoInterface;
    if (com.add_ref(thread, self) == 0u) unknown_this("QueryInterface", self);
    if (!memory.wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kEInvalidArg;
    }
    return kSOk;
}

std::uint32_t com_IUnknown_AddRef(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) unknown_this("AddRef", self);
    const std::uint32_t count = com.add_ref(thread, self);
    if (count == 0u) unknown_this("AddRef", self);
    return count;
}

std::uint32_t com_IUnknown_Release(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) unknown_this("Release", self);
    return com.release(thread, self);
}

}  // namespace age::runtime::win32::com
