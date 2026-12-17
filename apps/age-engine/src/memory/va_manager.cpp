#include "memory/va_manager.h"

#include <limits>
#include <new>

namespace age::engine::mem {
namespace {

std::uint64_t align_up_checked(std::uint64_t value,
                               std::uint64_t alignment) noexcept {
    const std::uint64_t remainder = value % alignment;
    if (remainder == 0) return value;
    if (value > std::numeric_limits<std::uint64_t>::max() -
                    (alignment - remainder)) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return value + (alignment - remainder);
}

VaQueryResult query_failure(VaError error) noexcept {
    VaQueryResult result;
    result.ok = false;
    result.error = error;
    return result;
}

}  // namespace

VaResult VaManager::fail(VaError error, std::uint32_t source_code) noexcept {
    VaResult result;
    result.ok = false;
    result.error = error;
    result.source_code = source_code;
    return result;
}

bool VaManager::prot_valid(Prot prot) noexcept {
    switch (prot) {
        case Prot::NoAccess:
        case Prot::Read:
        case Prot::ReadWrite:
        case Prot::Execute:
        case Prot::ReadExecute:
        case Prot::ReadWriteExecute:
            return true;
    }
    return false;
}

VaError VaManager::classify_single(std::uint32_t ea) const noexcept {
    if (ea < kUserBase) return VaError::NullAddress;
    if (ea >= kSystemBase) return VaError::SystemWindow;
    return VaError::Ok;
}

VaError VaManager::classify_range(std::uint32_t begin,
                                  std::uint64_t end) const noexcept {
    if (end <= begin) return VaError::InvalidArgument;
    if (begin < kUserBase) return VaError::NullAddress;
    if (begin >= kSystemBase) return VaError::SystemWindow;
    if (end > kUserLimit) return VaError::OutOfRange;
    return VaError::Ok;
}

const VaManager::VaAllocation* VaManager::find_containing_locked(
    std::uint32_t ea) const noexcept {
    auto it = allocations_.upper_bound(ea);
    if (it == allocations_.begin()) return nullptr;
    --it;
    const VaAllocation& allocation = it->second;
    const std::uint64_t end =
        static_cast<std::uint64_t>(allocation.base) + allocation.size;
    if (static_cast<std::uint64_t>(ea) >= allocation.base &&
        static_cast<std::uint64_t>(ea) < end) {
        return &allocation;
    }
    return nullptr;
}

bool VaManager::records_overlap_locked(std::uint32_t begin,
                                       std::uint64_t end) const noexcept {
    auto it = allocations_.lower_bound(begin);
    if (it != allocations_.end() &&
        static_cast<std::uint64_t>(it->first) < end) {
        return true;
    }
    if (it != allocations_.begin()) {
        auto previous = it;
        --previous;
        const VaAllocation& allocation = previous->second;
        if (static_cast<std::uint64_t>(allocation.base) + allocation.size >
            begin) {
            return true;
        }
    }
    return false;
}

bool VaManager::arena_region_matches_locked(
    const VaAllocation& allocation, std::uint32_t probe_ea) const {
    Region region{};
    if (!arena_.snapshotRegion(probe_ea, &region)) return false;
    return region.kind == RegionKind::Virtual &&
           region.begin == allocation.base &&
           static_cast<std::uint64_t>(region.end) ==
               static_cast<std::uint64_t>(allocation.base) + allocation.size;
}

VaResult VaManager::map_arena_error(std::uint32_t code) const noexcept {
    if ((code & kInternalErrorFlag) == 0) {
        return fail(VaError::PlatformFailure, code);
    }
    switch (static_cast<ArenaError>(code)) {
        case ArenaError::AlreadyInitialized:
            return fail(VaError::Internal, code);
        case ArenaError::InvalidArgument:
            return fail(VaError::InvalidArgument, code);
        case ArenaError::NotInitialized:
            return fail(VaError::NotInitialized, code);
        case ArenaError::OutOfMemory:
            return fail(VaError::OutOfMemory, code);
        case ArenaError::RegionNotFound:
            return fail(VaError::NotReserved, code);
        case ArenaError::RegionOverlap:
            return fail(VaError::Conflict, code);
        case ArenaError::OutOfRange:
            return fail(VaError::OutOfRange, code);
        case ArenaError::NotReserved:
            return fail(VaError::NotReserved, code);
        case ArenaError::NoAlignedBase:
            return fail(VaError::Internal, code);
        case ArenaError::HostPageGranularity:
            return fail(VaError::Internal, code);
        case ArenaError::NoSpace:
            return fail(VaError::NoSpace, code);
    }
    return fail(VaError::Internal, code);
}

VaResult VaManager::reserve(const VaReserveRequest& request,
                            std::uint32_t* base_out) {
    try {
        return reserve_impl(request, base_out);
    } catch (const std::bad_alloc&) {
        return fail(VaError::OutOfMemory);
    } catch (...) {
        return fail(VaError::Internal);
    }
}

VaResult VaManager::reserve_impl(const VaReserveRequest& request,
                                 std::uint32_t* base_out) {
    if (base_out == nullptr) return fail(VaError::InvalidArgument);
    *base_out = 0;
    if (arena_.base() == 0) return fail(VaError::NotInitialized);
    if (request.size == 0) return fail(VaError::InvalidArgument);

    const std::uint64_t granularity = kVirtualAllocGranularity;
    if (request.size >
        std::numeric_limits<std::uint64_t>::max() - (granularity - 1)) {
        return fail(VaError::OutOfRange);
    }
    const std::uint64_t size =
        ((request.size + granularity - 1) / granularity) * granularity;
    if (size == 0 || size > kGuestArenaSize) {
        return fail(VaError::OutOfRange);
    }

    if (request.has_hint) {
        if ((request.hint % granularity) != 0) {
            return fail(VaError::InvalidAlignment);
        }
        const std::uint64_t end =
            static_cast<std::uint64_t>(request.hint) + size;
        const VaError range_error = classify_range(request.hint, end);
        if (range_error != VaError::Ok) return fail(range_error);
    }

    std::lock_guard<std::mutex> lock(mutex_);

    ReserveRequest arena_request;
    arena_request.size = size;
    arena_request.align = kVirtualAllocGranularity;
    arena_request.kind = RegionKind::Virtual;
    arena_request.fixed = request.has_hint;
    arena_request.fixedBase = request.has_hint ? request.hint : 0;
    arena_request.preferHigh = request.top_down;

    if (request.has_hint) {
        const std::uint64_t end =
            static_cast<std::uint64_t>(request.hint) + size;
        if (records_overlap_locked(request.hint, end)) {
            return fail(VaError::Conflict);
        }
    }

    std::uint32_t base = 0;
    const Result reserved = arena_.reserveRegion(arena_request, &base);
    if (!reserved.ok) return map_arena_error(reserved.error);

    // Rollback on an unexpected placement or record-insertion failure: if
    // releaseRegion itself fails, its error/source_code is returned and the
    // original reason (Internal/OutOfMemory) is not separately retained. The
    // Arena may keep the region while no manager record was inserted; a later
    // query of that address reports RegionMismatch.
    const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
    const bool expected_base =
        !request.has_hint || base == request.hint;
    const bool valid_placement =
        (base % kVirtualAllocGranularity) == 0 && base >= kUserBase &&
        end <= kUserLimit && !records_overlap_locked(base, end);
    if (!expected_base || !valid_placement) {
        const Result rolled_back = arena_.releaseRegion(base);
        if (!rolled_back.ok) return map_arena_error(rolled_back.error);
        return fail(VaError::Internal);
    }

    try {
        const auto inserted = allocations_.emplace(
            base, VaAllocation{base, size});
        if (!inserted.second) {
            const Result rolled_back = arena_.releaseRegion(base);
            if (!rolled_back.ok) return map_arena_error(rolled_back.error);
            return fail(VaError::RegionMismatch);
        }
    } catch (const std::bad_alloc&) {
        const Result rolled_back = arena_.releaseRegion(base);
        if (!rolled_back.ok) return map_arena_error(rolled_back.error);
        return fail(VaError::OutOfMemory);
    } catch (...) {
        const Result rolled_back = arena_.releaseRegion(base);
        if (!rolled_back.ok) return map_arena_error(rolled_back.error);
        return fail(VaError::Internal);
    }

    *base_out = base;
    return VaResult{true, VaError::Ok, 0};
}

VaResult VaManager::commit(std::uint32_t ea, std::uint64_t len, Prot prot) {
    try {
        return commit_impl(ea, len, prot);
    } catch (const std::bad_alloc&) {
        return fail(VaError::OutOfMemory);
    } catch (...) {
        return fail(VaError::Internal);
    }
}

VaResult VaManager::commit_impl(std::uint32_t ea, std::uint64_t len,
                                Prot prot) {
    if (arena_.base() == 0) return fail(VaError::NotInitialized);
    if (len == 0) return fail(VaError::InvalidArgument);
    if (!prot_valid(prot)) return fail(VaError::InvalidArgument);
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(VaError::OutOfRange);
    }
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + len;
    const std::uint64_t page_begin =
        static_cast<std::uint64_t>(ea) & ~(kGuestPageSize - 1ull);
    const std::uint64_t page_end = align_up_checked(end, kGuestPageSize);
    if (page_end > kGuestArenaSize) return fail(VaError::OutOfRange);
    const VaError range_error =
        classify_range(static_cast<std::uint32_t>(page_begin), page_end);
    if (range_error != VaError::Ok) return fail(range_error);

    std::lock_guard<std::mutex> lock(mutex_);
    const VaAllocation* allocation =
        find_containing_locked(static_cast<std::uint32_t>(page_begin));
    if (allocation == nullptr) return fail(VaError::NotReserved);
    const std::uint64_t allocation_end =
        static_cast<std::uint64_t>(allocation->base) + allocation->size;
    if (page_end > allocation_end) return fail(VaError::CrossReservation);
    if (!arena_region_matches_locked(
            *allocation, static_cast<std::uint32_t>(page_begin))) {
        return fail(VaError::RegionMismatch);
    }

    const Result committed = arena_.commit(
        static_cast<std::uint32_t>(page_begin), page_end - page_begin, prot,
        true);
    if (!committed.ok) return map_arena_error(committed.error);
    return VaResult{true, VaError::Ok, 0};
}

VaResult VaManager::decommit(std::uint32_t ea, std::uint64_t len) {
    try {
        return decommit_impl(ea, len);
    } catch (const std::bad_alloc&) {
        return fail(VaError::OutOfMemory);
    } catch (...) {
        return fail(VaError::Internal);
    }
}

VaResult VaManager::decommit_impl(std::uint32_t ea, std::uint64_t len) {
    if (arena_.base() == 0) return fail(VaError::NotInitialized);
    if (len == 0) return fail(VaError::InvalidArgument);
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(VaError::OutOfRange);
    }
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + len;
    const std::uint64_t page_begin =
        static_cast<std::uint64_t>(ea) & ~(kGuestPageSize - 1ull);
    const std::uint64_t page_end = align_up_checked(end, kGuestPageSize);
    if (page_end > kGuestArenaSize) return fail(VaError::OutOfRange);
    const VaError range_error =
        classify_range(static_cast<std::uint32_t>(page_begin), page_end);
    if (range_error != VaError::Ok) return fail(range_error);

    std::lock_guard<std::mutex> lock(mutex_);
    const VaAllocation* allocation =
        find_containing_locked(static_cast<std::uint32_t>(page_begin));
    if (allocation == nullptr) return fail(VaError::NotReserved);
    const std::uint64_t allocation_end =
        static_cast<std::uint64_t>(allocation->base) + allocation->size;
    if (page_end > allocation_end) return fail(VaError::CrossReservation);
    if (!arena_region_matches_locked(
            *allocation, static_cast<std::uint32_t>(page_begin))) {
        return fail(VaError::RegionMismatch);
    }

    const Result decommitted = arena_.decommit(
        static_cast<std::uint32_t>(page_begin), page_end - page_begin);
    if (!decommitted.ok) return map_arena_error(decommitted.error);
    return VaResult{true, VaError::Ok, 0};
}

VaResult VaManager::protect(std::uint32_t ea, std::uint64_t len, Prot prot,
                            Prot* old_out) {
    try {
        return protect_impl(ea, len, prot, old_out);
    } catch (const std::bad_alloc&) {
        return fail(VaError::OutOfMemory);
    } catch (...) {
        return fail(VaError::Internal);
    }
}

VaResult VaManager::protect_impl(std::uint32_t ea, std::uint64_t len,
                                 Prot prot, Prot* old_out) {
    if (arena_.base() == 0) return fail(VaError::NotInitialized);
    if (len == 0) return fail(VaError::InvalidArgument);
    if (!prot_valid(prot)) return fail(VaError::InvalidArgument);
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(VaError::OutOfRange);
    }
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + len;
    const std::uint64_t page_begin =
        static_cast<std::uint64_t>(ea) & ~(kGuestPageSize - 1ull);
    const std::uint64_t page_end = align_up_checked(end, kGuestPageSize);
    if (page_end > kGuestArenaSize) return fail(VaError::OutOfRange);
    const VaError range_error =
        classify_range(static_cast<std::uint32_t>(page_begin), page_end);
    if (range_error != VaError::Ok) return fail(range_error);

    std::lock_guard<std::mutex> lock(mutex_);
    bool saw_free = false;
    bool saw_reserved = false;
    for (std::uint64_t address = page_begin; address < page_end;
         address += kGuestPageSize) {
        const PageInfo info = arena_.page(static_cast<std::uint32_t>(address));
        if (info.state == PageState::Free) {
            saw_free = true;
            break;
        }
        if (info.state == PageState::Reserved) saw_reserved = true;
    }
    if (saw_free) return fail(VaError::NotReserved);
    if (saw_reserved) return fail(VaError::NotCommitted);

    Prot old = Prot::NoAccess;
    const Result protected_range = arena_.protect(
        static_cast<std::uint32_t>(page_begin), page_end - page_begin, prot,
        &old);
    if (!protected_range.ok) {
        return map_arena_error(protected_range.error);
    }
    if (old_out != nullptr) *old_out = old;
    return VaResult{true, VaError::Ok, 0};
}

VaResult VaManager::release(std::uint32_t base, std::uint64_t size) {
    try {
        return release_impl(base, size);
    } catch (const std::bad_alloc&) {
        return fail(VaError::OutOfMemory);
    } catch (...) {
        return fail(VaError::Internal);
    }
}

VaResult VaManager::release_impl(std::uint32_t base, std::uint64_t size) {
    if (arena_.base() == 0) return fail(VaError::NotInitialized);
    if (size != 0) return fail(VaError::InvalidArgument);
    const VaError address_error = classify_single(base);
    if (address_error != VaError::Ok) return fail(address_error);

    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(base);
    if (it == allocations_.end()) {
        if (find_containing_locked(base) != nullptr) {
            return fail(VaError::InvalidBase);
        }
        Region region{};
        if (arena_.snapshotRegion(base, &region) &&
            region.kind == RegionKind::Virtual) {
            return fail(VaError::RegionMismatch);
        }
        return fail(VaError::NotReserved);
    }

    const VaAllocation allocation = it->second;
    if (!arena_region_matches_locked(allocation, base)) {
        return fail(VaError::RegionMismatch);
    }
    const Result released = arena_.releaseRegion(base);
    if (!released.ok) {
        if (released.error ==
            static_cast<std::uint32_t>(ArenaError::RegionNotFound)) {
            return fail(VaError::RegionMismatch, released.error);
        }
        return map_arena_error(released.error);
    }
    allocations_.erase(it);
    return VaResult{true, VaError::Ok, 0};
}

VaQueryResult VaManager::query(std::uint32_t ea) const {
    try {
        return query_impl(ea);
    } catch (const std::bad_alloc&) {
        return query_failure(VaError::OutOfMemory);
    } catch (...) {
        return query_failure(VaError::Internal);
    }
}

VaQueryResult VaManager::query_impl(std::uint32_t ea) const {
    if (arena_.base() == 0) return query_failure(VaError::NotInitialized);
    if (ea >= kSystemBase) return query_failure(VaError::SystemWindow);

    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint32_t page = ea & ~(kGuestPageSize - 1u);
    const PageInfo page_info = arena_.page(page);

    Region region_copy{};
    const bool has_region = arena_.snapshotRegion(ea, &region_copy);

    const VaAllocation* allocation = find_containing_locked(ea);
    VaQueryResult result;
    result.ok = true;
    result.error = VaError::Ok;
    result.info.base_address = page;
    result.info.state = page_info.state;
    result.info.protect = page_info.prot;

    if (allocation != nullptr) {
        const std::uint64_t allocation_end =
            static_cast<std::uint64_t>(allocation->base) + allocation->size;
        if (!has_region || region_copy.kind != RegionKind::Virtual ||
            region_copy.begin != allocation->base ||
            static_cast<std::uint64_t>(region_copy.end) != allocation_end ||
            page_info.state == PageState::Free) {
            return query_failure(VaError::RegionMismatch);
        }
        result.info.allocation_base = allocation->base;
        result.info.type = VaType::Private;
        std::uint64_t run_end = page;
        for (std::uint64_t address = page; address < allocation_end;
             address += kGuestPageSize) {
            const PageInfo info =
                arena_.page(static_cast<std::uint32_t>(address));
            if (info.state == PageState::Free) {
                return query_failure(VaError::RegionMismatch);
            }
            if (info.state != page_info.state ||
                info.prot != page_info.prot) {
                break;
            }
            run_end = address + kGuestPageSize;
        }
        if (run_end <= page) return query_failure(VaError::RegionMismatch);
        result.info.region_size = run_end - page;
        return result;
    }

    if (has_region) {
        if (region_copy.kind == RegionKind::Virtual ||
            page_info.state == PageState::Free) {
            return query_failure(VaError::RegionMismatch);
        }
        result.info.allocation_base = region_copy.begin;
        result.info.type = region_copy.kind == RegionKind::Image
                               ? VaType::Image
                               : VaType::Private;
        const std::uint64_t allocation_end = region_copy.end;
        std::uint64_t run_end = page;
        for (std::uint64_t address = page; address < allocation_end;
             address += kGuestPageSize) {
            const PageInfo info =
                arena_.page(static_cast<std::uint32_t>(address));
            if (info.state == PageState::Free) {
                return query_failure(VaError::RegionMismatch);
            }
            if (info.state != page_info.state ||
                info.prot != page_info.prot) {
                break;
            }
            run_end = address + kGuestPageSize;
        }
        if (run_end <= page) return query_failure(VaError::RegionMismatch);
        result.info.region_size = run_end - page;
        return result;
    }

    if (page_info.state != PageState::Free) {
        return query_failure(VaError::RegionMismatch);
    }
    result.info.allocation_base = 0;
    result.info.type = VaType::None;
    const std::uint64_t limit = kUserLimit;
    std::uint64_t run_end = page;
    for (std::uint64_t address = page; address < limit;
         address += kGuestPageSize) {
        const PageInfo info =
            arena_.page(static_cast<std::uint32_t>(address));
        if (info.state != PageState::Free) break;
        run_end = address + kGuestPageSize;
    }
    if (run_end <= page) return query_failure(VaError::RegionMismatch);
    result.info.region_size = run_end - page;
    return result;
}

}  // namespace age::engine::mem
