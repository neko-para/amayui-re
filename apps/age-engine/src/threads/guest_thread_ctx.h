#pragma once

// Module 05 (stack/threads/TLS), data slice: minimal GuestThreadCtx, the guest
// x86 TEB data object, per-thread TLS/FLS truth arrays, and the TLS mirror
// page kept in sync with TEB+0x2C.
//
// Scope: host-side context data, allocation/write of the arena TEB/TLS pages,
// and pure get/set of per-thread TLS/FLS values (design 05
// §3.9.1/§3.9.2/§4.1.2/§4.2.1, A3/A9/A10, U4). TLS values are truth in the
// ctx and are mirrored to the TEB+0x2C arena page; FLS values are truth in
// the ctx with no guest TEB mirror. It does NOT implement host stack
// switching, thread entry, OS threads, FLS index/callback tables or real FLS
// callbacks, TLS/FLS shim APIs, PTD, host TEB fields (win64 GS), PEB creation,
// exception/guard handling, or guest FS/GS bases. The PEB handle is only
// stored (01 owns the PEB); guest TEB/TLS handles are arena guest handles,
// never host pointers.

#include <cstdint>

#include "memory/arena.h"
#include "threads/stack_desc.h"

namespace age::engine::threads {

// Design 05 §4.1.2 thread kinds. Main has is_main=true; WinmmCallback is a
// persistent callback context, not a guest CreateThread handle thread.
enum class ThreadKind : std::uint8_t { Main, GuestCreate, WinmmCallback };

// Per-thread truth-array capacity: TLS and FLS are independent index spaces
// 0..63 (design 05 §3.9.1). The TLS mirror page holds these 64 guest u32
// values; FLS values never appear in guest memory.
inline constexpr std::uint32_t kGuestTlsSlotCount = 64;
inline constexpr std::uint32_t kGuestFlsSlotCount = 64;

// Guest x86 TEB data values in the layout from GuestTebOffsets. Fields not set
// here stay zero. ExceptionList is 0xFFFFFFFF per design §3.9.2 even though
// this scheme does not use a guest SEH chain for dispatch.
struct GuestTebFields {
    std::uint32_t exception_list = 0xFFFFFFFFu;
    std::uint32_t stack_base = 0;
    std::uint32_t stack_limit = 0;
    std::uint32_t subsystem_tib = 0;
    std::uint32_t fiber_data = 0;
    std::uint32_t arbitrary_user_pointer = 0;
    std::uint32_t self = 0;
    std::uint32_t environment_pointer = 0;
    std::uint32_t unique_process = 0;
    std::uint32_t unique_thread = 0;
    std::uint32_t active_rpc_handle = 0;
    std::uint32_t tls_array = 0;
    std::uint32_t peb = 0;
    std::uint32_t last_error = 0;
};

// Minimal design 05 §4.1.2 GuestThreadCtx data. Not present here (later
// slices/modules): guest thread handle/ThreadControl, PTD handle,
// module_state, hooks, DynamicStack, MessagePort. TLS/FLS truth arrays are
// present; FLS index/callback tables and TLS/FLS APIs are not.
struct GuestThreadCtx {
    std::uint32_t tid = 0;
    std::uint32_t process_id = 0;  // 01's PID, mirrored to TEB UniqueProcess
    bool is_main = false;
    ThreadKind kind = ThreadKind::GuestCreate;
    StackDesc stack{};
    std::uint32_t teb = 0;        // guest TEB handle (one page, RegionKind::Teb)
    std::uint32_t tls_array = 0;  // TLS mirror handle (page, RegionKind::Tls)
    // Per-thread host truth arrays (design 05 §3.9.1). tls_values[i] is
    // mirrored to tls_array + i*4; fls_values has no guest mirror. Both are
    // zeroed by init/reset and cleared by destroy.
    std::uint32_t tls_values[kGuestTlsSlotCount] = {};
    std::uint32_t fls_values[kGuestFlsSlotCount] = {};
    std::uint32_t peb_handle = 0; // 01's PEB handle; 05 stores it, never creates
    std::uint32_t last_error = 0; // truth is ctx; TEB+0x34 is the mirror
    // Independent per-thread slots (A9). 05 only initializes them to null in
    // this slice and does not interpret or allocate the pointed-to objects.
    void* eh_state = nullptr;
    void* fault_state = nullptr;
    void* fp_env = nullptr;
    mem::Arena* owner = nullptr;  // owning arena for teb/tls/stack (host-only)
};

struct GuestThreadCtxInit {
    std::uint32_t tid = 0;
    std::uint32_t process_id = 0;
    bool is_main = false;
    ThreadKind kind = ThreadKind::GuestCreate;
    std::uint32_t peb_handle = 0;
    std::uint32_t last_error = 0;
};

// Writes the guest TEB data object into an already allocated/committed
// RegionKind::Teb page: zeroes the page, then stores the fields at
// GuestTebOffsets. Verifies the page is committed and host-writable first;
// returns false without touching it otherwise. Only guest 32-bit values are
// written (never host pointers).
bool writeGuestTeb(mem::Arena& arena, std::uint32_t teb_handle,
                   const GuestTebFields& fields);

// Zeroes the TLS array mirror page (RegionKind::Tls) after verifying it is
// committed and host-writable. The mirror holds kGuestTlsSlotCount guest u32
// values (zero initially); the ctx holds the truth arrays.
bool clearGuestTlsMirror(mem::Arena& arena, std::uint32_t tls_array_handle);

// LastError truth + mirror setter (design 10 §4.4). Verifies the ctx is
// non-null, has an owning arena and a committed host-writable TEB page
// (RegionKind::Teb, not guard/image_code), then writes only TEB+0x34 and
// updates ctx->last_error. No other TEB field is touched. Returns false
// without changing the truth when the page is unavailable or not writable.
bool setGuestLastError(GuestThreadCtx* ctx, std::uint32_t value);

// TLS truth get/set (index 0..kGuestTlsSlotCount-1). Out-of-range indices and
// null out/ctx are rejected without modifying anything. setGuestTlsValue
// updates the mirror slot (index*4 in the RegionKind::Tls page pointed to by
// TEB+0x2C) before writing the truth; it validates ctx ownership and the
// committed/host-writable mirror page first, and on failure changes neither
// the truth nor the mirror. Only a 32-bit guest value is written.
bool getGuestTlsValue(const GuestThreadCtx& ctx, std::uint32_t index,
                      std::uint32_t* out);
bool setGuestTlsValue(mem::Arena& arena, GuestThreadCtx* ctx,
                      std::uint32_t index, std::uint32_t value);

// FLS truth get/set (index 0..kGuestFlsSlotCount-1). FLS values are host truth
// only and have no guest TEB/TLS mirror; these never touch guest memory.
// Out-of-range indices and null out/ctx are rejected without modifying
// anything.
bool getGuestFlsValue(const GuestThreadCtx& ctx, std::uint32_t index,
                      std::uint32_t* out);
bool setGuestFlsValue(GuestThreadCtx* ctx, std::uint32_t index,
                      std::uint32_t value);

// Builds the guest TEB values from a ctx: StackBase=top, StackLimit=usable_low,
// Self=teb, TLS pointer=tls_array, PEB=peb_handle, LastError=last_error.
GuestTebFields makeGuestTebFields(const GuestThreadCtx& ctx);

// Allocates the TEB and TLS mirror pages through 04's existing region/page
// table (RegionKind::Teb / RegionKind::Tls), commits them read-write, writes
// the TEB, zeroes the TLS mirror, and initializes both truth arrays to zero.
// Consumes a fresh StackDesc from makeStackDesc(reserveStack(...)); the stack
// reservation becomes owned by the ctx and is released by
// destroyGuestThreadCtx. On failure returns false, leaves *out untouched, and
// rolls back any pages it allocated. No OS thread is created and no host stack
// switch occurs.
bool initGuestThreadCtx(mem::Arena& arena, const StackDesc& stack,
                        const GuestThreadCtxInit& init, GuestThreadCtx* out);

// Re-initializes the guest-visible data on an initialized ctx without
// allocating/freeing pages: last_error=0, both truth arrays zeroed, TEB fields
// rewritten, TLS mirror zeroed. This is data reset (not FLS callback
// execution). Verifies both pages are committed/writable first. Slots
// (eh_state/fault_state/fp_env) and the stack reservation are left untouched.
bool resetGuestThreadCtx(mem::Arena& arena, GuestThreadCtx* ctx);

// Releases the ctx's guest TEB/TLS pages and the stack reservation (05 owns
// them), then clears the ctx data (including slots). Host-independent data
// logic only; no thread/OS cleanup. Safe on an empty ctx; a partial platform
// release failure keeps the remaining handles for a retry and returns false.
bool destroyGuestThreadCtx(mem::Arena& arena, GuestThreadCtx* ctx);

}  // namespace age::engine::threads
