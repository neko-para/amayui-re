#pragma once

// GetProcAddress + fixed-ABI dynamic call dispatch (rt::resolve_fn<Fn>).
//
// Every "function address known only at run time" call is lowered to:
//
//   rt::resolve_fn<Fn>(target)(args...)
//
// resolve_fn<Fn> looks the target up in one of three read-only static tables:
//   * [kDynamicShimBase, kDynamicShimEnd): a GetProcAddress handle that indexes
//     the generated DynamicShimEntry table (flat boundary wrappers).  The low
//     bits must be zero (stride 16) and the index must be in range.
//   * [kComThunkBase, kComThunkEnd): an opaque COM vtable method token that
//     indexes the generated kComShimEntries table (flat boundary wrappers).
//   * [kImageBase, kImageRegionEnd): a generated guest_fn_* entry point looked
//     up by its guest EA.
// In all cases the table entry's SignatureTag must match fn_traits<Fn>.
// Any mismatch or unknown target aborts loudly (diagnostic + std::abort); the
// failure path is never compiled out by NDEBUG (no assert()).

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <type_traits>

#include "address_layout.h"

namespace age::runtime::dynamic_dispatch {

enum class RetTag : std::uint8_t { Void = 0, U32 = 1, U64 = 2, Double = 3 };
enum class ArgTag : std::uint8_t { U32 = 1, U64 = 2, Double = 3 };
// Two 64-bit words: word 0 carries bits 0..63, word 1 bits 64..127.
using SignatureTag = std::array<std::uint64_t, 2>;
// Host->guest callback resolver installed by an executable that links the
// generated guest function table.  `shims` never references lookup_guest_fn
// directly, so pure guards can install a synthetic resolver instead.
using GuestFnLookup = bool (*)(std::uint32_t ea, SignatureTag expected,
                              std::uintptr_t* out_addr,
                              const char** out_module,
                              const char** out_name);
// bits[1:0] return, bits[7:2] arity, then two bits per argument.
inline constexpr std::size_t kSignatureTagMaxArgs = 60;
static_assert(8u + 2u * kSignatureTagMaxArgs == 128u);

struct DynamicShimEntry {
    const char* module_key;    // normalized lowercase, no ".dll": "kernel32"
    const char* export_name;   // byte-exact GetProcAddress export name
    std::uint8_t arity;        // flat 32-bit argument count (= x86 stack slots)
    RetTag ret;                // boundary wrapper return type tag
    std::uintptr_t fn_addr;    // pointer to flat boundary wrapper Fn
    SignatureTag signature;    // make_signature_tag(ret, {U32 x arity})
};

// Register-argument role bitmask for distinguishing signatures that have the
// same flat C++ parameter types but different x86 register/stack roles
// (e.g. __thiscall void(ecx) vs __stdcall void(stack0)).
inline constexpr std::uint8_t kAbiRegNone = 0u;
inline constexpr std::uint8_t kAbiRegEcx = 1u << 0;
inline constexpr std::uint8_t kAbiRegEdx = 1u << 1;
inline constexpr std::uint8_t kAbiRegEax = 1u << 2;
inline constexpr std::uint8_t kAbiRegEbx = 1u << 3;
inline constexpr std::uint8_t kAbiRegEsi = 1u << 4;
inline constexpr std::uint8_t kAbiRegEdi = 1u << 5;
inline constexpr std::uint8_t kAbiRegUnchecked = 0xFFu;

struct GuestFnEntry {
    std::uint32_t ea;
    std::uintptr_t fn_addr;  // &guest_fn_XXXXXXXX (prototype matches Fn)
    SignatureTag signature;
    std::uint8_t reg_mask = 0u;
};

constexpr std::uint32_t kNoDynamicExport = 0xFFFFFFFFu;

template <class T>
struct return_tag_of;
template <>
struct return_tag_of<void> {
    static constexpr RetTag tag = RetTag::Void;
};
template <>
struct return_tag_of<std::uint32_t> {
    static constexpr RetTag tag = RetTag::U32;
};
template <>
struct return_tag_of<std::uint64_t> {
    static constexpr RetTag tag = RetTag::U64;
};
template <>
struct return_tag_of<double> {
    static constexpr RetTag tag = RetTag::Double;
};

template <class T>
struct arg_tag_of;
template <>
struct arg_tag_of<std::uint32_t> {
    static constexpr ArgTag tag = ArgTag::U32;
};
template <>
struct arg_tag_of<std::uint64_t> {
    static constexpr ArgTag tag = ArgTag::U64;
};
template <>
struct arg_tag_of<double> {
    static constexpr ArgTag tag = ArgTag::Double;
};

constexpr SignatureTag make_signature_tag(RetTag ret,
                                          std::initializer_list<ArgTag> args) noexcept {
    // bits[1:0]  ret (Void=0, U32=1, U64=2, Double=3)
    // bits[7:2]  arity (0..63)
    // bits[8+2*i +: 2] arg_i (U32=1, U64=2, Double=3), continuing from word 0
    // into word 1 at bit 64.
    // A 128-bit tag holds at most (128 - 8) / 2 = 60 argument tags; the
    // compile-time arity guard belongs in fn_traits (args is a runtime
    // parameter here, not a constant expression).
    static_assert(kSignatureTagMaxArgs == 60u);
    SignatureTag tag{0u, 0u};
    tag[0] = static_cast<std::uint64_t>(ret) & 3u;
    tag[0] |= (static_cast<std::uint64_t>(args.size()) & 0x3Fu) << 2;
    std::size_t shift = 8;
    for (const ArgTag arg : args) {
        const std::uint64_t bits = static_cast<std::uint64_t>(arg) & 3u;
        if (shift < 64u) {
            tag[0] |= bits << shift;
        } else if (shift < 128u) {
            tag[1] |= bits << (shift - 64u);
        }
        shift += 2u;
    }
    return tag;
}

template <class Fn>
struct fn_traits;

template <class R, class... A>
struct fn_traits<R(A...)> {
    using result_type = R;
    static constexpr std::size_t arity = sizeof...(A);
    static_assert(sizeof...(A) <= kSignatureTagMaxArgs,
                  "SignatureTag supports at most 60 parameters");
    static constexpr SignatureTag signature = make_signature_tag(
        return_tag_of<R>::tag, {arg_tag_of<A>::tag...});
};

// Defined by the generated shim/generated/win32_dynamic_exports.cpp.  Sorted
// ascending by (module_key bytewise, export_name bytewise).
extern const DynamicShimEntry kDynamicShimEntries[];
extern const std::size_t kDynamicShimEntryCount;

// Defined by the generated shim/generated/win32_com_thunks.cpp.  Sorted
// ascending by (module_key bytewise, export_name bytewise); indexed directly
// by the decoded COM token, not by binary search.
extern const DynamicShimEntry kComShimEntries[];
extern const std::size_t kComShimEntryCount;

// Binary-search the dynamic export table.  Returns kNoDynamicExport when the
// (module_key, export_name) pair is absent.  Case-sensitive on both fields.
std::uint32_t find_dynamic_export(const char* module_key,
                                  const char* export_name) noexcept;

// Non-inline, NDEBUG-proof diagnostics (dynamic_dispatch.cpp).
[[noreturn]] void abort_bad_target(std::uint32_t target, SignatureTag expected,
                                  const char* reason);
[[noreturn]] void abort_signature_mismatch(std::uint32_t target,
                                           SignatureTag expected,
                                           SignatureTag got,
                                           const char* module_key,
                                           const char* export_name);
[[noreturn]] void abort_abi_mismatch(std::uint32_t target,
                                     SignatureTag expected,
                                     SignatureTag got,
                                     std::uint8_t expected_reg_mask,
                                     std::uint8_t got_reg_mask,
                                     const char* module_key,
                                     const char* export_name);

}  // namespace age::runtime::dynamic_dispatch

namespace age::generated::dispatch {

// Defined by the generated guest_dispatch_table.cpp: binary-search the static
// guest function table; returns nullptr when the EA is not an entry point.
const ::age::runtime::dynamic_dispatch::GuestFnEntry* lookup_guest_fn(
    std::uint32_t ea) noexcept;

// Signature-checking wrapper around lookup_guest_fn (defined in
// runtime/guest_fn_lookup.cpp, linked into generated executables).  Returns
// false when the EA is absent or its ABI tag differs from `expected`.
bool resolve_guest_call(std::uint32_t ea,
                        ::age::runtime::dynamic_dispatch::SignatureTag expected,
                        std::uintptr_t* out_addr, const char** out_module,
                        const char** out_name) noexcept;

}  // namespace age::generated::dispatch

namespace age::runtime::dynamic_dispatch {

template <class Fn, std::uint8_t RegMask = kAbiRegUnchecked>
Fn* resolve_fn(std::uint32_t target) {
    static_assert(std::is_function_v<Fn>,
                  "resolve_fn<Fn> requires a function type");
    constexpr SignatureTag expected = fn_traits<Fn>::signature;

    if (target >= layout::kDynamicShimBase &&
        target < layout::kDynamicShimEnd) {
        const std::uint32_t delta = target - layout::kDynamicShimBase;
        if ((delta & (layout::kDynamicShimStride - 1u)) != 0u ||
            delta / layout::kDynamicShimStride >= kDynamicShimEntryCount) {
            abort_bad_target(
                target, expected,
                "unaligned/out-of-range dynamic shim handle");
        }
        const DynamicShimEntry& entry =
            kDynamicShimEntries[delta / layout::kDynamicShimStride];
        if (entry.signature != expected) {
            abort_signature_mismatch(target, expected, entry.signature,
                                     entry.module_key, entry.export_name);
        }
        return reinterpret_cast<Fn*>(entry.fn_addr);
    }

    if (target >= layout::kComThunkBase &&
        target < layout::kComThunkEnd) {
        const std::uint32_t delta = target - layout::kComThunkBase;
        if ((delta & (layout::kComThunkStride - 1u)) != 0u ||
            delta / layout::kComThunkStride >= kComShimEntryCount) {
            abort_bad_target(
                target, expected,
                "unaligned/out-of-range COM thunk handle");
        }
        const DynamicShimEntry& entry =
            kComShimEntries[delta / layout::kComThunkStride];
        if (entry.signature != expected) {
            abort_signature_mismatch(target, expected, entry.signature,
                                     entry.module_key, entry.export_name);
        }
        return reinterpret_cast<Fn*>(entry.fn_addr);
    }

    if (target >= layout::kImageBase && target < layout::kImageRegionEnd) {
        const ::age::runtime::dynamic_dispatch::GuestFnEntry* entry =
            ::age::generated::dispatch::lookup_guest_fn(target);
        if (entry == nullptr) {
            abort_bad_target(
                target, expected,
                "PE image target is not a generated guest_fn entry");
        }
        if (entry->signature != expected) {
            abort_signature_mismatch(target, expected, entry->signature,
                                     "guest_fn", "");
        }
        if constexpr (RegMask != kAbiRegUnchecked) {
            if (entry->reg_mask != RegMask) {
                abort_abi_mismatch(target, expected, entry->signature,
                                   RegMask, entry->reg_mask,
                                   "guest_fn", "");
            }
        }
        return reinterpret_cast<Fn*>(entry->fn_addr);
    }

    abort_bad_target(target, expected,
                     "target outside dynamic shim, COM thunk and PE image ranges");
}

}  // namespace age::runtime::dynamic_dispatch
