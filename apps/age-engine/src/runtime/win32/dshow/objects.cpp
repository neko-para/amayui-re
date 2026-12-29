// age-engine host-side DirectShow COM objects implementation.
// Ported from apps/emulator-lift/src/win32-obj/dshow/objects.cpp.

#include "runtime/win32/dshow/objects.h"

#include <chrono>
#include <cstring>

#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/dshow/dshow.h"
#include "win32_com_thunks.hpp"

namespace age::runtime::win32::dshow {
namespace {

using ::age::generated::com::find_com_vtable;

// IID_IUnknown
constexpr Guid kIidUnknown{
    0x00000000u, 0x0000u, 0x0000u, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
// IID_IPin
constexpr Guid kIidPin{
    0x56A86891u, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
// IID_IMediaSample
constexpr Guid kIidMediaSample{
    0x56A8689Au, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
// IID_IMediaSample2
constexpr Guid kIidMediaSample2{
    0x36B73884u, 0xC2C8u, 0x11CFu, {0x8B, 0x46, 0x00, 0x80, 0x5F, 0x6C, 0xEF, 0x60}};
// IID_IReferenceClock
constexpr Guid kIidReferenceClock{
    0x56A86897u, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
// IID_IMemAllocator
constexpr Guid kIidMemAllocator{
    0x56A8689Cu, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};

constexpr std::uint32_t kSample2PropsBytes = 0x30u;
constexpr std::uint32_t kAmSampleSplicePoint = 0x1u;

std::uint64_t rd64(const MemoryArena& mem, std::uint32_t ea) {
    const std::uint32_t lo = mem.rd32(ea).value_or(0u);
    const std::uint32_t hi = mem.rd32(ea + 4u).value_or(0u);
    return static_cast<std::uint64_t>(lo) |
           (static_cast<std::uint64_t>(hi) << 32);
}

void wr64(MemoryArena& mem, std::uint32_t ea, std::uint64_t value) {
    mem.wr32(ea, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
    mem.wr32(ea + 4u, static_cast<std::uint32_t>(value >> 32));
}

void zeroGuestRange(MemoryArena& mem, std::uint32_t ea, std::uint32_t bytes) {
    if (bytes > 0 && mem.range_writable(ea, bytes)) {
        std::memset(mem.base() + ea, 0, bytes);
    }
}

bool guidAt(const MemoryArena& mem, std::uint32_t ea, const Guid& want) {
    if (ea == 0 || !mem.range_readable(ea, 16u)) {
        return false;
    }
    if (mem.rd32(ea).value_or(0u) != want.data1) return false;
    if (mem.rd16(ea + 4u).value_or(0u) != want.data2) return false;
    if (mem.rd16(ea + 6u).value_or(0u) != want.data3) return false;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        if (mem.rd8(ea + 8u + i).value_or(0u) != want.data4[i]) {
            return false;
        }
    }
    return true;
}

std::uint32_t stateOf(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) {
        return 0;
    }
    return thread.process->com().user_of(self);
}

void onZeroFreeState(ThreadCtx& thread, std::uint32_t user) {
    if (user != 0 && thread.process != nullptr) {
        thread.process->heap().release(user);
    }
}

std::uint32_t queryInterfaceImpl(ThreadCtx& thread, std::uint32_t self,
                                 std::uint32_t iid_ea, std::uint32_t out,
                                 const Guid& iid,
                                 const Guid* extra_iid = nullptr) {
    if (thread.process == nullptr) {
        return kEFail;
    }
    if (out == 0) {
        return kEPointer;
    }
    MemoryArena& mem = thread.process->memory();
    if (!mem.range_writable(out, 4u)) {
        return kEInvalidArg;
    }
    mem.wr32(out, 0u);
    if (guidAt(mem, iid_ea, kIidUnknown) || guidAt(mem, iid_ea, iid) ||
        (extra_iid != nullptr && guidAt(mem, iid_ea, *extra_iid))) {
        if (thread.process->com().add_ref(thread, self) == 0u) {
            return kEFail;
        }
        mem.wr32(out, self);
        return kSOk;
    }
    return kENoInterface;
}

std::uint32_t addRefImpl(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) {
        return 0u;
    }
    return thread.process->com().add_ref(thread, self);
}

std::uint32_t releaseImpl(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) {
        return 0u;
    }
    return thread.process->com().release(thread, self);
}

void releaseOwned(ThreadCtx& thread, std::uint32_t& obj,
                  std::uint32_t& state_ea) {
    if (obj == 0) {
        return;
    }
    if (thread.process == nullptr) {
        obj = 0;
        state_ea = 0;
        return;
    }
    thread.process->com().release(thread, obj);
    obj = 0;
    state_ea = 0;
}

}  // namespace

// ---- E_NOTIMPL helpers ----
std::uint32_t com_not_impl_0(ThreadCtx&, std::uint32_t) { return kENotImpl; }
std::uint32_t com_not_impl_1(ThreadCtx&, std::uint32_t, std::uint32_t) {
    return kENotImpl;
}
std::uint32_t com_not_impl_2(ThreadCtx&, std::uint32_t, std::uint32_t,
                             std::uint32_t) {
    return kENotImpl;
}
std::uint32_t com_not_impl_3(ThreadCtx&, std::uint32_t, std::uint32_t,
                             std::uint32_t, std::uint32_t) {
    return kENotImpl;
}

// ---- IPin ----
std::uint32_t com_IPin_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t iid_ea, std::uint32_t out) {
    return queryInterfaceImpl(thread, self, iid_ea, out, kIidPin);
}
std::uint32_t com_IPin_AddRef(ThreadCtx& thread, std::uint32_t self) {
    return addRefImpl(thread, self);
}
std::uint32_t com_IPin_Release(ThreadCtx& thread, std::uint32_t self) {
    return releaseImpl(thread, self);
}
std::uint32_t com_IPin_ReceiveConnection(ThreadCtx&, std::uint32_t,
                                         std::uint32_t, std::uint32_t) {
    return kVfwEAlreadyConnected;
}
std::uint32_t com_IPin_QueryDirection(ThreadCtx& thread, std::uint32_t,
                                      std::uint32_t out_dir) {
    if (thread.process == nullptr) return kEFail;
    if (out_dir == 0) return kEPointer;
    thread.process->memory().wr32(out_dir, 1u);  // PINDIR_OUTPUT
    return kSOk;
}

// ---- IMemAllocator ----
std::uint32_t com_IMemAllocator_QueryInterface(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t iid_ea,
                                               std::uint32_t out) {
    return queryInterfaceImpl(thread, self, iid_ea, out, kIidMemAllocator);
}
std::uint32_t com_IMemAllocator_AddRef(ThreadCtx& thread, std::uint32_t self) {
    return addRefImpl(thread, self);
}
std::uint32_t com_IMemAllocator_Release(ThreadCtx& thread, std::uint32_t self) {
    return releaseImpl(thread, self);
}
std::uint32_t com_IMemAllocator_SetProperties(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t p_request,
                                              std::uint32_t p_actual) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();

    std::uint32_t cb_buffer = 0u;
    std::uint32_t cb_align = 1u;
    if (p_request != 0 && mem.range_readable(p_request, 16u)) {
        cb_buffer = mem.rd32(p_request + 4u).value_or(0u);
        cb_align = mem.rd32(p_request + 8u).value_or(1u);
    }
    if (cb_align == 0u) cb_align = 1u;
    mem.wr32(state + alloc::kPropsCbBuffer, cb_buffer);
    mem.wr32(state + alloc::kPropsCbAlign, cb_align);
    if (p_actual != 0 && mem.range_writable(p_actual, 16u)) {
        mem.wr32(p_actual + 0u, 1u);
        mem.wr32(p_actual + 4u, mem.rd32(state + alloc::kSize).value_or(0u));
        mem.wr32(p_actual + 8u, cb_align);
        mem.wr32(p_actual + 12u, 0u);
    }
    return kSOk;
}
std::uint32_t com_IMemAllocator_GetProperties(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t p_props) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    if (p_props == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    mem.wr32(p_props + 0u, 1u);
    mem.wr32(p_props + 4u, mem.rd32(state + alloc::kSize).value_or(0u));
    mem.wr32(p_props + 8u, mem.rd32(state + alloc::kPropsCbAlign).value_or(1u));
    mem.wr32(p_props + 12u, 0u);
    return kSOk;
}
std::uint32_t com_IMemAllocator_Commit(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    thread.process->memory().wr32(state + alloc::kCommitted, 1u);
    return kSOk;
}
std::uint32_t com_IMemAllocator_Decommit(ThreadCtx& thread,
                                         std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    mem.wr32(state + alloc::kCommitted, 0u);
    mem.wr32(state + alloc::kBusy, 0u);
    return kSOk;
}
std::uint32_t com_IMemAllocator_GetBuffer(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t pp_buffer,
                                          std::uint32_t p_start,
                                          std::uint32_t p_end,
                                          std::uint32_t) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    if (pp_buffer == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    mem.wr32(pp_buffer, 0u);
    // Non-blocking single-buffer checkout.
    if (mem.rd32(state + alloc::kBusy).value_or(0u) != 0u) {
        const std::uint32_t dropped =
            mem.rd32(state + alloc::kDropped).value_or(0u);
        mem.wr32(state + alloc::kDropped, dropped + 1u);
        return kVfwENotCommitted;
    }
    const std::uint32_t sample = mem.rd32(state + alloc::kSample).value_or(0u);
    if (sample == 0u) return kEFail;
    mem.wr32(state + alloc::kBusy, 1u);
    thread.process->com().add_ref(thread, sample);
    mem.wr32(pp_buffer, sample);
    const std::uint32_t sample_state = thread.process->com().user_of(sample);
    if (sample_state != 0u && p_start != 0u && mem.range_readable(p_start, 8u)) {
        wr64(mem, sample_state + smp::kTimeStart, rd64(mem, p_start));
        const std::uint32_t flags =
            mem.rd32(sample_state + smp::kFlags).value_or(0u);
        mem.wr32(sample_state + smp::kFlags, flags | smp::kFlagTime);
        if (p_end != 0u && mem.range_readable(p_end, 8u)) {
            wr64(mem, sample_state + smp::kTimeEnd, rd64(mem, p_end));
        }
    }
    return kSOk;
}
std::uint32_t com_IMemAllocator_ReleaseBuffer(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    thread.process->memory().wr32(state + alloc::kBusy, 0u);
    return kSOk;
}

// ---- IMediaSample / IMediaSample2 ----
std::uint32_t com_IMediaSample_QueryInterface(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t iid_ea,
                                              std::uint32_t out) {
    return queryInterfaceImpl(thread, self, iid_ea, out, kIidMediaSample,
                              &kIidMediaSample2);
}
std::uint32_t com_IMediaSample_AddRef(ThreadCtx& thread, std::uint32_t self) {
    return addRefImpl(thread, self);
}
std::uint32_t com_IMediaSample_Release(ThreadCtx& thread, std::uint32_t self) {
    return releaseImpl(thread, self);
}
std::uint32_t com_IMediaSample_GetPointer(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t pp_buffer) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    if (pp_buffer == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    mem.wr32(pp_buffer, mem.rd32(state + smp::kPointer).value_or(0u));
    return kSOk;
}
std::uint32_t com_IMediaSample_GetSize(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return 0u;
    return thread.process->memory().rd32(state + smp::kSize).value_or(0u);
}
std::uint32_t com_IMediaSample_GetTime(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t p_start,
                                       std::uint32_t p_end) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    if ((mem.rd32(state + smp::kFlags).value_or(0u) & smp::kFlagTime) == 0u) {
        return kSFalse;
    }
    if (p_start != 0u && mem.range_writable(p_start, 8u)) {
        wr64(mem, p_start, rd64(mem, state + smp::kTimeStart));
    }
    if (p_end != 0u && mem.range_writable(p_end, 8u)) {
        wr64(mem, p_end, rd64(mem, state + smp::kTimeEnd));
    }
    return kSOk;
}
std::uint32_t com_IMediaSample_SetTime(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t p_start,
                                       std::uint32_t p_end) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    wr64(mem, state + smp::kTimeStart,
         (p_start != 0u && mem.range_readable(p_start, 8u))
             ? rd64(mem, p_start)
             : 0u);
    wr64(mem, state + smp::kTimeEnd,
         (p_end != 0u && mem.range_readable(p_end, 8u)) ? rd64(mem, p_end) : 0u);
    const std::uint32_t flags = mem.rd32(state + smp::kFlags).value_or(0u);
    mem.wr32(state + smp::kFlags, flags | smp::kFlagTime);
    return kSOk;
}
std::uint32_t com_IMediaSample_IsSyncPoint(ThreadCtx& thread,
                                           std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    const std::uint32_t flags =
        thread.process->memory().rd32(state + smp::kFlags).value_or(0u);
    return (flags & smp::kFlagSync) != 0u ? kSOk : kSFalse;
}
std::uint32_t com_IMediaSample_SetSyncPoint(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t is_sync) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    std::uint32_t flags = mem.rd32(state + smp::kFlags).value_or(0u);
    flags = is_sync != 0u ? (flags | smp::kFlagSync) : (flags & ~smp::kFlagSync);
    mem.wr32(state + smp::kFlags, flags);
    return kSOk;
}
std::uint32_t com_IMediaSample_IsPreroll(ThreadCtx& thread,
                                         std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    const std::uint32_t flags =
        thread.process->memory().rd32(state + smp::kFlags).value_or(0u);
    return (flags & smp::kFlagPreroll) != 0u ? kSOk : kSFalse;
}
std::uint32_t com_IMediaSample_SetPreroll(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t is_preroll) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    std::uint32_t flags = mem.rd32(state + smp::kFlags).value_or(0u);
    flags = is_preroll != 0u ? (flags | smp::kFlagPreroll)
                             : (flags & ~smp::kFlagPreroll);
    mem.wr32(state + smp::kFlags, flags);
    return kSOk;
}
std::uint32_t com_IMediaSample_GetActualDataLength(ThreadCtx& thread,
                                                   std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return 0u;
    return thread.process->memory().rd32(state + smp::kActual).value_or(0u);
}
std::uint32_t com_IMediaSample_SetActualDataLength(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t len) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    thread.process->memory().wr32(state + smp::kActual, len);
    return kSOk;
}
std::uint32_t com_IMediaSample_GetMediaTime(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_start,
                                            std::uint32_t p_end) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    if ((mem.rd32(state + smp::kFlags).value_or(0u) & smp::kFlagMediaTime) ==
        0u) {
        return kSFalse;
    }
    if (p_start != 0u && mem.range_writable(p_start, 8u)) {
        wr64(mem, p_start, rd64(mem, state + smp::kMediaTimeStart));
    }
    if (p_end != 0u && mem.range_writable(p_end, 8u)) {
        wr64(mem, p_end, rd64(mem, state + smp::kMediaTimeEnd));
    }
    return kSOk;
}
std::uint32_t com_IMediaSample_SetMediaTime(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_start,
                                            std::uint32_t p_end) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    wr64(mem, state + smp::kMediaTimeStart,
         (p_start != 0u && mem.range_readable(p_start, 8u))
             ? rd64(mem, p_start)
             : 0u);
    wr64(mem, state + smp::kMediaTimeEnd,
         (p_end != 0u && mem.range_readable(p_end, 8u)) ? rd64(mem, p_end) : 0u);
    const std::uint32_t flags = mem.rd32(state + smp::kFlags).value_or(0u);
    mem.wr32(state + smp::kFlags, flags | smp::kFlagMediaTime);
    return kSOk;
}
std::uint32_t com_IMediaSample_IsDiscontinuity(ThreadCtx& thread,
                                               std::uint32_t self) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    const std::uint32_t flags =
        thread.process->memory().rd32(state + smp::kFlags).value_or(0u);
    return (flags & smp::kFlagDiscontinuity) != 0u ? kSOk : kSFalse;
}
std::uint32_t com_IMediaSample_SetDiscontinuity(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t is_disc) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    MemoryArena& mem = thread.process->memory();
    std::uint32_t flags = mem.rd32(state + smp::kFlags).value_or(0u);
    flags = is_disc != 0u ? (flags | smp::kFlagDiscontinuity)
                          : (flags & ~smp::kFlagDiscontinuity);
    mem.wr32(state + smp::kFlags, flags);
    return kSOk;
}
std::uint32_t com_IMediaSample_GetMediaType(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t pp_mt) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    if (pp_mt == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    const std::uint32_t mt = mem.rd32(state + smp::kMediaType).value_or(0u);
    mem.wr32(pp_mt, mt);
    return mt != 0u ? kSOk : kSFalse;
}
std::uint32_t com_IMediaSample_SetMediaType(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_mt) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    thread.process->memory().wr32(state + smp::kMediaType, p_mt);
    return kSOk;
}
std::uint32_t com_IMediaSample_GetProperties(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t cb_props,
                                             std::uint32_t pb_props) {
    const std::uint32_t state = stateOf(thread, self);
    if (state == 0) return kEFail;
    if (pb_props == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    if (cb_props < kSample2PropsBytes ||
        !mem.range_writable(pb_props, kSample2PropsBytes)) {
        return kEInvalidArg;
    }
    const std::uint32_t ptr = mem.rd32(state + smp::kPointer).value_or(0u);
    const std::uint32_t bytes = mem.rd32(state + smp::kSize).value_or(0u);
    const std::uint64_t t0 = rd64(mem, state + smp::kTimeStart);
    const std::uint64_t t1 = rd64(mem, state + smp::kTimeEnd);
    mem.wr32(pb_props + 0x00u, kSample2PropsBytes);
    mem.wr32(pb_props + 0x04u, 0u);
    mem.wr32(pb_props + 0x08u, kAmSampleSplicePoint);
    mem.wr32(pb_props + 0x0Cu, bytes);
    wr64(mem, pb_props + 0x10u, t0);
    wr64(mem, pb_props + 0x18u, t1);
    mem.wr32(pb_props + 0x20u, 0u);
    // pMediaType must stay 0 so PrepareReceive does not re-apply media type
    // on every frame.
    mem.wr32(pb_props + 0x24u, 0u);
    mem.wr32(pb_props + 0x28u, ptr);
    mem.wr32(pb_props + 0x2Cu, bytes);
    return kSOk;
}
std::uint32_t com_IMediaSample_SetProperties(ThreadCtx&, std::uint32_t,
                                             std::uint32_t, std::uint32_t) {
    return kSOk;
}

// ---- IReferenceClock ----
std::uint32_t com_IReferenceClock_QueryInterface(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t iid_ea,
                                                 std::uint32_t out) {
    return queryInterfaceImpl(thread, self, iid_ea, out, kIidReferenceClock);
}
std::uint32_t com_IReferenceClock_AddRef(ThreadCtx& thread,
                                         std::uint32_t self) {
    return addRefImpl(thread, self);
}
std::uint32_t com_IReferenceClock_Release(ThreadCtx& thread,
                                          std::uint32_t self) {
    return releaseImpl(thread, self);
}
std::uint32_t com_IReferenceClock_GetTime(ThreadCtx& thread, std::uint32_t,
                                          std::uint32_t p_time) {
    if (thread.process == nullptr) return kEFail;
    if (p_time == 0) return kEPointer;
    MemoryArena& mem = thread.process->memory();
    if (!mem.range_writable(p_time, 8u)) return kEInvalidArg;
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    const std::uint64_t time_100ns =
        ms > 0 ? static_cast<std::uint64_t>(ms) * 10000ull : 0ull;
    wr64(mem, p_time, time_100ns);
    return kSOk;
}
std::uint32_t com_IReferenceClock_AdviseTime(ThreadCtx&, std::uint32_t,
                                             std::uint32_t, std::uint32_t,
                                             std::uint32_t, std::uint32_t,
                                             std::uint32_t, std::uint32_t) {
    return kSOk;
}
std::uint32_t com_IReferenceClock_AdvisePeriodic(ThreadCtx&, std::uint32_t,
                                                 std::uint32_t, std::uint32_t,
                                                 std::uint32_t, std::uint32_t,
                                                 std::uint32_t, std::uint32_t) {
    return kENotImpl;
}
std::uint32_t com_IReferenceClock_Unadvise(ThreadCtx&, std::uint32_t,
                                           std::uint32_t) {
    return kSOk;
}

// ---- HostObjects ----
bool HostObjects::create(ThreadCtx& thread, std::string* err) {
    if (ready()) {
        return true;
    }
    if (thread.process == nullptr) {
        if (err) *err = "HostObjects::create: thread.process is null";
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    GuestHeap& heap = thread.process->heap();
    ComRegistry& com = thread.process->com();

    const ComVtableSpec* sample_spec = find_com_vtable("IMediaSample");
    const ComVtableSpec* alloc_spec = find_com_vtable("IMemAllocator");
    const ComVtableSpec* clock_spec = find_com_vtable("IReferenceClock");
    const ComVtableSpec* pin_spec = find_com_vtable("IPin");
    if (!sample_spec || !alloc_spec || !clock_spec || !pin_spec) {
        if (err) *err = "HostObjects::create: missing generated COM vtable spec";
        return false;
    }

    sample_state_ = heap.allocate(smp::kBytes, 16u);
    if (sample_state_ == 0) {
        if (err) *err = "HostObjects::create: failed to allocate sample state";
        return false;
    }
    zeroGuestRange(mem, sample_state_, smp::kBytes);

    sample_ = com.create_object(thread, sample_spec, sample_state_,
                                &onZeroFreeState);
    if (sample_ == 0) {
        if (err) *err = "HostObjects::create: failed to create IMediaSample";
        heap.release(sample_state_);
        sample_state_ = 0;
        return false;
    }

    alloc_state_ = heap.allocate(alloc::kBytes, 16u);
    if (alloc_state_ == 0) {
        if (err) *err = "HostObjects::create: failed to allocate allocator state";
        return false;
    }
    zeroGuestRange(mem, alloc_state_, alloc::kBytes);

    allocator_ = com.create_object(thread, alloc_spec, alloc_state_,
                                   &onZeroFreeState);
    if (allocator_ == 0) {
        if (err) *err = "HostObjects::create: failed to create IMemAllocator";
        heap.release(alloc_state_);
        alloc_state_ = 0;
        return false;
    }

    mem.wr32(alloc_state_ + alloc::kSample, sample_);
    mem.wr32(alloc_state_ + alloc::kPropsCbAlign, 1u);

    clock_ = com.create_object(thread, clock_spec, 0u, nullptr);
    if (clock_ == 0) {
        if (err) *err = "HostObjects::create: failed to create IReferenceClock";
        return false;
    }

    output_pin_ = com.create_object(thread, pin_spec, 0u, nullptr);
    if (output_pin_ == 0) {
        if (err) *err = "HostObjects::create: failed to create IPin";
        return false;
    }

    // Hold an extra host reference so guest Release() calls do not destroy
    // these objects prematurely.
    com.add_ref(thread, sample_);
    com.add_ref(thread, allocator_);
    com.add_ref(thread, output_pin_);
    com.add_ref(thread, clock_);
    return true;
}

void HostObjects::destroy(ThreadCtx& thread) {
    if (buffer_ != 0 && thread.process != nullptr) {
        thread.process->heap().release(buffer_);
        buffer_ = 0;
        buffer_bytes_ = 0;
    }
    std::uint32_t no_state = 0;
    releaseOwned(thread, sample_, sample_state_);
    releaseOwned(thread, allocator_, alloc_state_);
    releaseOwned(thread, output_pin_, no_state);
    releaseOwned(thread, clock_, no_state);
}

bool HostObjects::prepareBuffer(ThreadCtx& thread, std::uint32_t bytes,
                                std::string* err) {
    if (bytes == 0) {
        if (err) *err = "prepareBuffer: zero bytes";
        return false;
    }
    if (buffer_ != 0 && buffer_bytes_ == bytes) {
        return true;
    }
    if (thread.process == nullptr) {
        if (err) *err = "prepareBuffer: thread.process is null";
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    GuestHeap& heap = thread.process->heap();
    if (buffer_ != 0) {
        heap.release(buffer_);
        buffer_ = 0;
        buffer_bytes_ = 0;
    }
    buffer_ = heap.allocate(bytes, 16u);
    if (buffer_ == 0) {
        if (err) *err = "prepareBuffer: guest heap allocation failed";
        return false;
    }
    zeroGuestRange(mem, buffer_, bytes);
    buffer_bytes_ = bytes;
    mem.wr32(alloc_state_ + alloc::kBuffer, buffer_);
    mem.wr32(alloc_state_ + alloc::kSize, bytes);
    mem.wr32(alloc_state_ + alloc::kBusy, 0u);
    mem.wr32(alloc_state_ + alloc::kCommitted, 1u);
    mem.wr32(sample_state_ + smp::kPointer, buffer_);
    mem.wr32(sample_state_ + smp::kSize, bytes);
    mem.wr32(sample_state_ + smp::kActual, bytes);
    return true;
}

bool HostObjects::acquire(ThreadCtx& thread) {
    if (alloc_state_ == 0 || thread.process == nullptr) {
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    if (mem.rd32(alloc_state_ + alloc::kBusy).value_or(0u) != 0u) {
        return false;
    }
    mem.wr32(alloc_state_ + alloc::kBusy, 1u);
    return true;
}

void HostObjects::releaseBuffer(ThreadCtx& thread) {
    if (alloc_state_ == 0 || thread.process == nullptr) {
        return;
    }
    thread.process->memory().wr32(alloc_state_ + alloc::kBusy, 0u);
}

void HostObjects::setSampleTiming(ThreadCtx& thread, std::int64_t t_start,
                                  std::int64_t t_end) {
    if (sample_state_ == 0 || thread.process == nullptr) {
        return;
    }
    MemoryArena& mem = thread.process->memory();
    wr64(mem, sample_state_ + smp::kTimeStart,
         static_cast<std::uint64_t>(t_start));
    wr64(mem, sample_state_ + smp::kTimeEnd, static_cast<std::uint64_t>(t_end));
    const std::uint32_t flags =
        mem.rd32(sample_state_ + smp::kFlags).value_or(0u);
    mem.wr32(sample_state_ + smp::kFlags, flags | smp::kFlagTime);
}

void HostObjects::setSampleMediaTime(ThreadCtx& thread, std::int64_t t_start,
                                     std::int64_t t_end) {
    if (sample_state_ == 0 || thread.process == nullptr) {
        return;
    }
    MemoryArena& mem = thread.process->memory();
    wr64(mem, sample_state_ + smp::kMediaTimeStart,
         static_cast<std::uint64_t>(t_start));
    wr64(mem, sample_state_ + smp::kMediaTimeEnd,
         static_cast<std::uint64_t>(t_end));
    const std::uint32_t flags =
        mem.rd32(sample_state_ + smp::kFlags).value_or(0u);
    mem.wr32(sample_state_ + smp::kFlags, flags | smp::kFlagMediaTime);
}

void HostObjects::setSampleLength(ThreadCtx& thread, std::uint32_t bytes) {
    if (sample_state_ == 0 || thread.process == nullptr) {
        return;
    }
    thread.process->memory().wr32(sample_state_ + smp::kActual, bytes);
}

void HostObjects::setSampleMediaType(ThreadCtx& thread,
                                     std::uint32_t media_type_ea) {
    if (sample_state_ == 0 || thread.process == nullptr) {
        return;
    }
    thread.process->memory().wr32(sample_state_ + smp::kMediaType,
                                  media_type_ea);
}

std::uint32_t HostObjects::takeDropped(ThreadCtx& thread) {
    if (alloc_state_ == 0 || thread.process == nullptr) {
        return 0u;
    }
    MemoryArena& mem = thread.process->memory();
    const std::uint32_t n =
        mem.rd32(alloc_state_ + alloc::kDropped).value_or(0u);
    if (n != 0u) {
        mem.wr32(alloc_state_ + alloc::kDropped, 0u);
    }
    return n;
}

}  // namespace age::runtime::win32::dshow
