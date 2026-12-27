#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <vector>

#include "address_layout.h"
#include "com.h"
#include "dynamic_dispatch.h"
#include "font_engine.h"
#include "guest_heap.h"
#include "handle_table.h"
#include "memory_arena.h"
#include "sdl_host.h"
#include "vfs.h"

namespace age::runtime {

class ProcessState;
class AudioEngine;
class WinmmTimerService;
struct MessageQueue;
struct ThreadCtx;

// Per-guest-thread state.
//
// One ThreadCtx exists per guest thread and is created/owned by the host.  A
// ThreadCtx must not outlive its ProcessState.  Fields are host-side storage
// for guest-visible per-thread state; nothing here is a process-wide singleton.
struct ThreadCtx {
    explicit ThreadCtx(ProcessState& owner);
    ~ThreadCtx();

    ThreadCtx(const ThreadCtx&) = delete;
    ThreadCtx& operator=(const ThreadCtx&) = delete;
    ThreadCtx(ThreadCtx&&) = delete;
    ThreadCtx& operator=(ThreadCtx&&) = delete;

    // Owning process.  Non-null for every constructed ThreadCtx.
    ProcessState* process = nullptr;

    // GetLastError/SetLastError state (guest-visible, per thread).
    std::uint32_t last_error = 0;

    // TLS/FLS values, indexed by the ProcessState slot indices.  Each value is
    // a guest 32-bit value (TlsGetValue/FlsGetValue).  The tables are sized
    // from the process slot counts when this ThreadCtx is created; allocate
    // process-wide slots before spawning guest threads.
    std::vector<std::uint32_t> tls_values;
    std::vector<std::uint32_t> fls_values;

    // Guest EA of the head EXCEPTION_REGISTRATION_RECORD; 0 ends the chain.
    std::uint32_t seh_chain_head = 0;

    // Guest message queue owned by the message/window module, or null.
    MessageQueue* message_queue = nullptr;

    // Host-assigned identity, for diagnostics only.
    std::uint32_t thread_id = 0;

    // Guest frame stack (lazily allocated by ensure_frame_stack()): a private
    // 32-bit guest region used only by generated FrameScope frames.  The
    // cursor starts at base + size and grows toward lower addresses;
    // frame_base is the EBP anchor of the currently active generated frame
    // (zero when no FrameScope is active).
    std::uint32_t frame_stack_base = 0;
    std::uint32_t frame_stack_size = 0;
    std::uint32_t frame_cursor = 0;
    std::uint32_t frame_base = 0;

    // Reserved guest segment bases (FS/GS).  Zero means "not configured";
    // the generated runtime helpers fail loudly instead of using address 0.
    std::uint32_t fs_base = 0;
    std::uint32_t gs_base = 0;

    // Allocates the per-thread guest frame stack on first use.  An allocation
    // failure prints a diagnostic and aborts.
    void ensure_frame_stack();
};

// Lookup pointer only: it never owns a ThreadCtx and is never a fallback for an
// unbound thread.  It is the single thread_local in this module.
inline thread_local ThreadCtx* g_active_thread = nullptr;

inline bool has_active_thread() noexcept { return g_active_thread != nullptr; }

// Returns null when the current host thread has no bound guest thread.  Use
// this only for diagnostics/probes; normal code calls current_thread().
inline ThreadCtx* try_current_thread() noexcept { return g_active_thread; }

// Hard-fails (abort) when no ThreadActivation is active on this host thread.
// There is deliberately no implicit "main thread" fallback.
inline ThreadCtx& current_thread() noexcept {
    ThreadCtx* context = g_active_thread;
    if (context == nullptr) {
        std::abort();
    }
    return *context;
}

inline ProcessState& current_process() noexcept {
    ThreadCtx& context = current_thread();
    if (context.process == nullptr) {
        std::abort();
    }
    return *context.process;
}

// RAII binding of a ThreadCtx to the calling host thread.  Construction saves
// the previous lookup pointer and binds the new context; destruction verifies
// strict LIFO use and restores the previous pointer (nullptr for a top-level
// activation).  Nested activations are allowed and restore in order.
class ThreadActivation {
public:
    explicit ThreadActivation(ThreadCtx& context) noexcept
        : previous_(g_active_thread), bound_(&context) {
        if (context.process == nullptr) {
            std::abort();
        }
        g_active_thread = &context;
    }

    ~ThreadActivation() {
        if (g_active_thread != bound_) {
            std::abort();
        }
        g_active_thread = previous_;
    }

    ThreadActivation(const ThreadActivation&) = delete;
    ThreadActivation& operator=(const ThreadActivation&) = delete;
    ThreadActivation(ThreadActivation&&) = delete;
    ThreadActivation& operator=(ThreadActivation&&) = delete;

    ThreadCtx* previous() const noexcept { return previous_; }

private:
    ThreadCtx* previous_ = nullptr;
    ThreadCtx* bound_ = nullptr;
};

// Process state is created and owned explicitly by the host.  There is no
// mutable global singleton and no process-wide lock: the heap, handle table,
// memory arena, VFS and the two slot registries each guard their own state
// with an independent mutex.
class ProcessState {
public:
    explicit ProcessState(std::uint32_t heap_base = 0, std::uint32_t heap_size = 0);
    ~ProcessState();

    ProcessState(const ProcessState&) = delete;
    ProcessState& operator=(const ProcessState&) = delete;
    ProcessState(ProcessState&&) = delete;
    ProcessState& operator=(ProcessState&&) = delete;

    // Host-only factory; the returned ThreadCtx is owned by the caller.
    [[nodiscard]] std::unique_ptr<ThreadCtx> create_thread();

    GuestHeap& heap() noexcept { return heap_; }
    const GuestHeap& heap() const noexcept { return heap_; }

    // Per-process kernel/Win32 handle table.  Has its own lock; lookups
    // return strong references and never a raw object pointer.
    HandleTable& handles() noexcept { return handles_; }
    const HandleTable& handles() const noexcept { return handles_; }

    // Per-process 32-bit guest linear address space.  Has its own lock and is
    // independent of GuestHeap's bookkeeping region.
    MemoryArena& memory() noexcept { return memory_; }
    const MemoryArena& memory() const noexcept { return memory_; }

    // Guest COM object registry (vtable/refcount/lifecycle).  Declared after
    // heap_/memory_ so reverse member destruction tears it down first.
    ComRegistry& com() noexcept { return com_; }
    const ComRegistry& com() const noexcept { return com_; }

    // Per-process virtual filesystem (read-only install root + writable
    // appdata overlay).  Has its own lock and shares no lock with the other
    // members; the host configures its roots via vfs().set_*_root().
    Vfs& vfs() noexcept { return vfs_; }
    const Vfs& vfs() const noexcept { return vfs_; }

    // SDL host layer (real window / event pump / live input state).  Defaults
    // to a hidden window and does not touch SDL until a guest window is
    // actually created; pure in-memory callers see no SDL side effects.
    SdlHost& host() noexcept { return host_; }
    const SdlHost& host() const noexcept { return host_; }

    // Host font / GDI glyph raster layer (FreeType).  Lazy: no FreeType
    // library or font file is touched until the GDI shim first asks for a
    // glyph/metric; pure in-memory callers fall back to the deterministic
    // metric model without any host font dependency.
    FontEngine& fonts() noexcept { return fonts_; }
    const FontEngine& fonts() const noexcept { return fonts_; }

    // AGERC.DLL guest module state.  agerc_base is the fixed module slot at
    // the PE ImageBase (see layout::kAgercBase) used as the module handle;
    // agerc_loaded flips only when the guest calls LoadLibrary("AGERC.DLL").
    // name_len_max is the host-side model of the AGERC name-length global
    // (lift default 0x12), written by the _SetNameLenMax@20 export; the
    // unmapped guest AGERC .data address is never touched.
    std::uint32_t agerc_base = layout::kAgercBase;
    bool agerc_loaded = false;
    std::uint32_t name_len_max = 0x12u;

    // DirectDraw device state block (guest heap EA, 0 = not created yet).
    // One per process; every IDirectDraw2 object shares it, matching the
    // single virtual display device.  Owned by the guest heap.
    std::uint32_t ddraw_device_state = 0u;

    // Audio host layer (SDL3 audio subsystem + DirectSound feeder / mixer).
    // Does not touch SDL or start threads until begin() is called; pure
    // in-memory callers see an inert engine.  ~ProcessState shuts it down
    // before any other member is destroyed.
    AudioEngine& audio() noexcept { return *audio_; }
    const AudioEngine& audio() const noexcept { return *audio_; }

    // Multimedia timer service (host thread + private guest context that runs
    // the guest TimeProc callback).  Created lazily on the first timeSetEvent.
    WinmmTimerService& winmm_timers() noexcept { return *winmm_timers_; }
    const WinmmTimerService& winmm_timers() const noexcept {
        return *winmm_timers_;
    }

    // Per-process TLS/FLS slot registries.  Each registry has its own lock.
    // These functions never call guest code.
    std::uint32_t tls_alloc();
    bool tls_free(std::uint32_t index);
    std::uint32_t tls_slot_count() const;
    bool tls_in_use(std::uint32_t index) const;

    std::uint32_t fls_alloc();
    bool fls_free(std::uint32_t index);
    std::uint32_t fls_slot_count() const;
    bool fls_in_use(std::uint32_t index) const;

    // Allocates the next guest thread id (0x1008 + 4n, skipping 0).  Shared by
    // kernel32!CreateThread and host-created guest threads (audio feeder,
    // winmm timer callback) so ids never collide.
    std::uint32_t alloc_guest_thread_id();

    // Per-process standard handles (STD_INPUT/OUTPUT/ERROR = slots 0/1/2),
    // initialized to the fixed pseudo console handles.
    std::uint32_t std_handle(std::size_t slot) const noexcept {
        return slot < 3u ? std_handles_[slot].load(std::memory_order_relaxed)
                         : 0u;
    }
    void set_std_handle(std::size_t slot, std::uint32_t handle) noexcept {
        if (slot < 3u) {
            std_handles_[slot].store(handle, std::memory_order_relaxed);
        }
    }

    // Host->guest callback bridge: a process-local function pointer installed
    // by the executable (product boot) or by a test's synthetic resolver.
    // Never owned by ProcessState; null means "bridge not installed" and the
    // callback helper aborts loudly rather than silently returning.
    void set_guest_fn_lookup(dynamic_dispatch::GuestFnLookup lookup) noexcept {
        guest_fn_lookup_ = lookup;
    }
    dynamic_dispatch::GuestFnLookup guest_fn_lookup() const noexcept {
        return guest_fn_lookup_;
    }

private:
    class SlotTable {
    public:
        std::uint32_t alloc();
        bool free(std::uint32_t index);
        std::uint32_t count() const;
        bool in_use(std::uint32_t index) const;

    private:
        mutable std::mutex mutex_;
        std::vector<std::uint8_t> used_;
    };

    GuestHeap heap_;
    HandleTable handles_;
    MemoryArena memory_;
    ComRegistry com_;
    Vfs vfs_;
    FontEngine fonts_;
    SdlHost host_;
    SlotTable tls_slots_;
    SlotTable fls_slots_;
    std::atomic<std::uint32_t> std_handles_[3] = {0xFFFFF00Cu, 0xFFFFF010u,
                                                  0xFFFFF014u};
    dynamic_dispatch::GuestFnLookup guest_fn_lookup_ = nullptr;
    std::unique_ptr<AudioEngine> audio_;
    std::unique_ptr<WinmmTimerService> winmm_timers_;
    std::atomic<std::uint32_t> next_guest_thread_id_{0x1008u};
};

}  // namespace age::runtime
