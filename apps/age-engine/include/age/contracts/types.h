#pragma once

#include <cstdint>

namespace age::engine {

// Fixed-width integer aliases (design 02 §4.1; shared value/identity contract,
// plan §1.3).
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// Guest 32-bit value: address / handle / module / function / parameter
// (design 10 §4.1). Guest addresses and function values stay 32-bit; this
// contract does not introduce a host pointer or a 64-bit guest address.
using g32 = u32;

// Guest identity/value types (design 02 §4.1).
using guest_ea = u32;     // guest linear address (32-bit)
using guest_fn32 = u32;   // guest-visible function address value (32-bit)
using ModuleId = u32;
using FnId = u32;
using AbiId = u32;        // index into the canonical AbiKey table
using RootOwnerId = u32;  // 01 root owner id; 02 does not interpret it

}  // namespace age::engine
