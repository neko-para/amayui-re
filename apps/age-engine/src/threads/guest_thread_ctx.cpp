#include "threads/guest_thread_ctx.h"

#include <cstring>

namespace age::engine::threads {
namespace {

bool is_guest_page_handle(std::uint32_t ea) noexcept {
    return ea != 0 && ea < mem::kUserLimit &&
           (ea % mem::kGuestPageSize) == 0;
}

bool page_region_is(const mem::Arena& arena, std::uint32_t ea,
                    mem::RegionKind kind) {
    if (!is_guest_page_handle(ea)) return false;
    mem::Region region;
    if (!arena.snapshotRegion(ea, &region)) return false;
    if (region.begin != ea) return false;
    if (region.end - region.begin != mem::kGuestPageSize) return false;
    return region.kind == kind;
}

bool page_is_committed_writable(const mem::Arena& arena,
                                std::uint32_t ea) {
    const mem::PageInfo info = arena.page(ea);
    if (info.state != mem::PageState::Committed) return false;
    if (info.guard || info.image_code) return false;
    return info.prot == mem::Prot::ReadWrite ||
           info.prot == mem::Prot::ReadWriteExecute;
}

bool teb_page_ready(const mem::Arena& arena, std::uint32_t teb_handle) {
    return page_region_is(arena, teb_handle, mem::RegionKind::Teb) &&
           page_is_committed_writable(arena, teb_handle) &&
           arena.host(teb_handle) != nullptr;
}

bool tls_page_ready(const mem::Arena& arena, std::uint32_t tls_handle) {
    return page_region_is(arena, tls_handle, mem::RegionKind::Tls) &&
           page_is_committed_writable(arena, tls_handle) &&
           arena.host(tls_handle) != nullptr;
}

void store_u32(std::uint8_t* page, std::uint32_t offset,
               std::uint32_t value) {
    std::memcpy(page + offset, &value, sizeof(value));
}

bool stack_desc_consistent(const StackDesc& desc) noexcept {
    if (desc.region_low == 0 || desc.guard_bytes == 0 ||
        desc.usable_bytes == 0) {
        return false;
    }
    if (desc.region_kind != mem::RegionKind::Stack) return false;
    if ((desc.top % 16u) != 0) return false;
    const std::uint64_t usable_low =
        static_cast<std::uint64_t>(desc.region_low) + desc.guard_bytes;
    const std::uint64_t top = usable_low + desc.usable_bytes;
    if (usable_low != desc.usable_low || top != desc.top) return false;
    if (desc.host_base == 0 || desc.host_top <= desc.host_base) return false;
    if (desc.host_top - desc.host_base !=
        static_cast<std::uint64_t>(desc.guard_bytes) + desc.usable_bytes) {
        return false;
    }
    return true;
}

bool stack_regions_present(const mem::Arena& arena, const StackDesc& desc) {
    mem::Region region;
    if (!arena.snapshotRegion(desc.region_low, &region)) return false;
    if (region.kind != mem::RegionKind::StackGuard ||
        region.begin != desc.region_low || region.end != desc.usable_low) {
        return false;
    }
    if (!arena.snapshotRegion(desc.usable_low, &region)) return false;
    if (region.kind != mem::RegionKind::Stack ||
        region.begin != desc.usable_low || region.end != desc.top) {
        return false;
    }
    if (reinterpret_cast<std::uintptr_t>(arena.host(desc.region_low)) !=
        desc.host_base) {
        return false;
    }
    if (reinterpret_cast<std::uintptr_t>(arena.host(desc.top)) !=
        desc.host_top) {
        return false;
    }
    return true;
}

bool thread_kind_valid(ThreadKind kind) noexcept {
    switch (kind) {
        case ThreadKind::Main:
        case ThreadKind::GuestCreate:
        case ThreadKind::WinmmCallback:
            return true;
    }
    return false;
}

}  // namespace

bool writeGuestTeb(mem::Arena& arena, std::uint32_t teb_handle,
                   const GuestTebFields& fields) {
    if (!teb_page_ready(arena, teb_handle)) return false;
    std::uint8_t* page = arena.host(teb_handle);
    std::memset(page, 0, mem::kGuestPageSize);
    store_u32(page, GuestTebOffsets::ExceptionList, fields.exception_list);
    store_u32(page, GuestTebOffsets::StackBase, fields.stack_base);
    store_u32(page, GuestTebOffsets::StackLimit, fields.stack_limit);
    store_u32(page, GuestTebOffsets::SubSystemTib, fields.subsystem_tib);
    store_u32(page, GuestTebOffsets::FiberData, fields.fiber_data);
    store_u32(page, GuestTebOffsets::ArbitraryUserPointer,
              fields.arbitrary_user_pointer);
    store_u32(page, GuestTebOffsets::Self, fields.self);
    store_u32(page, GuestTebOffsets::EnvironmentPointer,
              fields.environment_pointer);
    store_u32(page, GuestTebOffsets::UniqueProcess, fields.unique_process);
    store_u32(page, GuestTebOffsets::UniqueThread, fields.unique_thread);
    store_u32(page, GuestTebOffsets::ActiveRpcHandle,
              fields.active_rpc_handle);
    store_u32(page, GuestTebOffsets::ThreadLocalStoragePointer,
              fields.tls_array);
    store_u32(page, GuestTebOffsets::ProcessEnvironmentBlock, fields.peb);
    store_u32(page, GuestTebOffsets::LastErrorValue, fields.last_error);
    return true;
}

bool clearGuestTlsMirror(mem::Arena& arena, std::uint32_t tls_array_handle) {
    if (!tls_page_ready(arena, tls_array_handle)) return false;
    std::memset(arena.host(tls_array_handle), 0, mem::kGuestPageSize);
    return true;
}

bool setGuestLastError(GuestThreadCtx* ctx, std::uint32_t value) {
    if (ctx == nullptr || ctx->owner == nullptr) return false;
    mem::Arena& arena = *ctx->owner;
    if (!teb_page_ready(arena, ctx->teb)) return false;
    std::uint8_t* page = arena.host(ctx->teb);
    if (page == nullptr) return false;
    // Only LastErrorValue is updated; the truth mirrors it after the page
    // check so a failed check leaves both untouched.
    store_u32(page, GuestTebOffsets::LastErrorValue, value);
    ctx->last_error = value;
    return true;
}

bool getGuestTlsValue(const GuestThreadCtx& ctx, std::uint32_t index,
                      std::uint32_t* out) {
    if (out == nullptr || index >= kGuestTlsSlotCount) return false;
    *out = ctx.tls_values[index];
    return true;
}

bool setGuestTlsValue(mem::Arena& arena, GuestThreadCtx* ctx,
                      std::uint32_t index, std::uint32_t value) {
    if (ctx == nullptr || index >= kGuestTlsSlotCount) return false;
    if (ctx->owner != &arena) return false;
    if (!tls_page_ready(arena, ctx->tls_array)) return false;
    std::uint8_t* page = arena.host(ctx->tls_array);
    // Mirror slot is the guest-visible copy at tls_array + index*4; update it
    // before the truth so a failed page check leaves both untouched.
    store_u32(page, index * static_cast<std::uint32_t>(sizeof(std::uint32_t)),
              value);
    ctx->tls_values[index] = value;
    return true;
}

bool getGuestFlsValue(const GuestThreadCtx& ctx, std::uint32_t index,
                      std::uint32_t* out) {
    if (out == nullptr || index >= kGuestFlsSlotCount) return false;
    *out = ctx.fls_values[index];
    return true;
}

bool setGuestFlsValue(GuestThreadCtx* ctx, std::uint32_t index,
                      std::uint32_t value) {
    if (ctx == nullptr || index >= kGuestFlsSlotCount) return false;
    ctx->fls_values[index] = value;
    return true;
}

GuestTebFields makeGuestTebFields(const GuestThreadCtx& ctx) {
    GuestTebFields fields;
    fields.stack_base = ctx.stack.top;
    fields.stack_limit = ctx.stack.usable_low;
    fields.self = ctx.teb;
    fields.unique_process = ctx.process_id;
    fields.unique_thread = ctx.tid;
    fields.tls_array = ctx.tls_array;
    fields.peb = ctx.peb_handle;
    fields.last_error = ctx.last_error;
    return fields;
}

bool initGuestThreadCtx(mem::Arena& arena, const StackDesc& stack,
                        const GuestThreadCtxInit& init,
                        GuestThreadCtx* out) {
    if (out == nullptr) return false;
    if (arena.base() == 0) return false;
    if (out->teb != 0 || out->tls_array != 0 ||
        out->stack.region_low != 0 || out->owner != nullptr) {
        return false;  // already initialized; do not leak a second pair
    }
    if (init.tid == 0 || init.process_id == 0) return false;
    if (!thread_kind_valid(init.kind)) return false;
    if (init.is_main != (init.kind == ThreadKind::Main)) return false;
    if (stack.owner != nullptr) return false;
    if (!stack_desc_consistent(stack) ||
        !stack_regions_present(arena, stack)) {
        return false;
    }

    mem::ReserveRequest request;
    request.size = mem::kGuestPageSize;
    request.align = mem::kGuestPageSize;
    request.preferHigh = true;

    request.kind = mem::RegionKind::Teb;
    std::uint32_t teb = 0;
    mem::Result result = arena.reserveRegion(request, &teb);
    if (!result.ok) return false;
    result = arena.commit(teb, mem::kGuestPageSize, mem::Prot::ReadWrite,
                          true);
    if (!result.ok) {
        arena.releaseRegion(teb);
        return false;
    }

    request.kind = mem::RegionKind::Tls;
    std::uint32_t tls = 0;
    result = arena.reserveRegion(request, &tls);
    if (!result.ok) {
        arena.releaseRegion(teb);
        return false;
    }
    result = arena.commit(tls, mem::kGuestPageSize, mem::Prot::ReadWrite,
                          true);
    if (!result.ok) {
        arena.releaseRegion(tls);
        arena.releaseRegion(teb);
        return false;
    }

    GuestThreadCtx ctx;
    ctx.tid = init.tid;
    ctx.process_id = init.process_id;
    ctx.is_main = init.is_main;
    ctx.kind = init.kind;
    ctx.stack = stack;
    ctx.stack.owner = out;
    ctx.teb = teb;
    ctx.tls_array = tls;
    ctx.peb_handle = init.peb_handle;
    ctx.last_error = init.last_error;
    ctx.owner = &arena;

    if (!writeGuestTeb(arena, teb, makeGuestTebFields(ctx)) ||
        !clearGuestTlsMirror(arena, tls)) {
        arena.releaseRegion(tls);
        arena.releaseRegion(teb);
        return false;
    }
    *out = ctx;
    return true;
}

bool resetGuestThreadCtx(mem::Arena& arena, GuestThreadCtx* ctx) {
    if (ctx == nullptr || ctx->owner != &arena) return false;
    if (ctx->teb == 0 || ctx->tls_array == 0) return false;
    if (ctx->stack.owner != ctx ||
        !stack_desc_consistent(ctx->stack)) {
        return false;
    }
    // Validate both pages before mutating either so an invalid page leaves
    // the ctx and guest data untouched.
    if (!teb_page_ready(arena, ctx->teb) ||
        !tls_page_ready(arena, ctx->tls_array)) {
        return false;
    }
    GuestThreadCtx updated = *ctx;
    updated.last_error = 0;
    std::memset(updated.tls_values, 0, sizeof(updated.tls_values));
    std::memset(updated.fls_values, 0, sizeof(updated.fls_values));
    if (!writeGuestTeb(arena, updated.teb, makeGuestTebFields(updated)) ||
        !clearGuestTlsMirror(arena, updated.tls_array)) {
        return false;
    }
    *ctx = updated;
    return true;
}

bool destroyGuestThreadCtx(mem::Arena& arena, GuestThreadCtx* ctx) {
    if (ctx == nullptr) return false;
    if (arena.base() == 0) return false;
    const bool empty = ctx->teb == 0 && ctx->tls_array == 0 &&
                       ctx->stack.region_low == 0;
    if (empty) {
        if (ctx->owner != nullptr && ctx->owner != &arena) return false;
        *ctx = GuestThreadCtx{};
        return true;
    }
    if (ctx->owner != &arena) return false;

    bool ok = true;
    if (ctx->teb != 0) {
        if (arena.releaseRegion(ctx->teb).ok) {
            ctx->teb = 0;
        } else {
            ok = false;
        }
    }
    if (ctx->tls_array != 0) {
        if (arena.releaseRegion(ctx->tls_array).ok) {
            ctx->tls_array = 0;
        } else {
            ok = false;
        }
    }
    if (ctx->stack.region_low != 0) {
        mem::StackRegion region;
        region.base = ctx->stack.region_low;
        region.guard_base = ctx->stack.region_low;
        region.usable_low = ctx->stack.usable_low;
        region.top = ctx->stack.top;
        region.usable_bytes = ctx->stack.usable_bytes;
        region.guard_bytes = ctx->stack.guard_bytes;
        region.host_base = ctx->stack.host_base;
        region.host_top = ctx->stack.host_top;
        if (arena.releaseStack(region).ok) {
            ctx->stack = StackDesc{};
        } else {
            ok = false;
        }
    }
    if (ok) {
        *ctx = GuestThreadCtx{};
    }
    return ok;
}

}  // namespace age::engine::threads
