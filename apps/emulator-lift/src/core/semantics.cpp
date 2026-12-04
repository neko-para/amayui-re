// emulator-lift · 语义层公共 helper（S1a：从 `runtime/exec.cpp` 拆出的纯语义 TU）
//
// ★ 为什么在 `core`：`parityEven` / `set*Flags` / `condHolds` 同时被解释器（`exec_integer` /
//   `exec_control` / `exec_string`）与产品（`exec_fpu` …）使用；它们与"怎么取指令"无关。
//   留在 `exec.cpp` 会让任何用户都把解释器调度器（`execInsn`）拖进链接闭包。
// ★ PF 的唯一一份判据仍在这里（SDM：低 8 位的 popcount 为**偶** ⇒ PF=1）。
//   ⛔ 另两处（`exec_integer.cpp` / `exec_string.cpp`）**不再**各写一份。
#include "runtime/exec.h"

#include <cstdint>

#include "runtime/x86.h"

namespace lift {

bool parityEven(std::uint8_t v) {
    v ^= static_cast<std::uint8_t>(v >> 4);
    v &= 0x0F;
    // 0x6996 的位 = **奇校验**（popcount 为奇 ⇒ 1）⇒ PF（偶校验）要取反。
    return ((0x6996u >> v) & 1u) == 0;
}

void setLogicFlags(X86& cpu, std::uint32_t result, std::uint8_t size) {
    std::uint32_t mask = 0xFFFFFFFFu;
    if (size == 1) mask = 0xFFu;
    if (size == 2) mask = 0xFFFFu;
    const std::uint32_t r = result & mask;
    cpu.setZf(r == 0);
    cpu.setSf((r & (mask ^ (mask >> 1))) != 0);
    cpu.setPf(parityEven(static_cast<std::uint8_t>(r & 0xFFu)));
    cpu.setCf(false);
    cpu.setOf(false);
    cpu.setAf(false);
}

void setAddFlags(X86& cpu, std::uint32_t a, std::uint32_t b, std::uint32_t result, std::uint8_t size,
                 bool with_carry) {
    std::uint64_t mask = 0xFFFFFFFFull;
    if (size == 1) mask = 0xFFull;
    if (size == 2) mask = 0xFFFFull;
    const std::uint64_t r = static_cast<std::uint64_t>(result) & mask;
    const std::uint64_t carry_in = with_carry && cpu.cf() ? 1ull : 0ull;
    const std::uint64_t full = (static_cast<std::uint64_t>(a) & mask) + (static_cast<std::uint64_t>(b) & mask) + carry_in;
    cpu.setCf(full > mask);
    const std::uint64_t sign = (mask + 1ull) >> 1;
    const bool sa = ((static_cast<std::uint64_t>(a) & mask) & sign) != 0;
    const bool sb = ((static_cast<std::uint64_t>(b) & mask) & sign) != 0;
    const bool sr = (r & sign) != 0;
    cpu.setOf(sa == sb && sr != sa);
    cpu.setAf((((static_cast<std::uint64_t>(a) & mask) ^ (static_cast<std::uint64_t>(b) & mask) ^ full) & 0x10ull) != 0);
    cpu.setZf(r == 0);
    cpu.setSf(sr);
    cpu.setPf(parityEven(static_cast<std::uint8_t>(r & 0xFFu)));
}

void setSubFlags(X86& cpu, std::uint32_t a, std::uint32_t b, std::uint32_t result, std::uint8_t size,
                 bool with_borrow) {
    std::uint64_t mask = 0xFFFFFFFFull;
    if (size == 1) mask = 0xFFull;
    if (size == 2) mask = 0xFFFFull;
    const std::uint64_t r = static_cast<std::uint64_t>(result) & mask;
    const std::uint64_t borrow_in = with_borrow && cpu.cf() ? 1ull : 0ull;
    const std::uint64_t av = static_cast<std::uint64_t>(a) & mask;
    const std::uint64_t bv = static_cast<std::uint64_t>(b) & mask;
    cpu.setCf(av < bv + borrow_in);
    const std::uint64_t sign = (mask + 1ull) >> 1;
    const bool sa = (av & sign) != 0;
    const bool sb = (bv & sign) != 0;
    const bool sr = (r & sign) != 0;
    cpu.setOf(sa != sb && sr != sa);
    cpu.setAf(((av ^ bv ^ r) & 0x10ull) != 0);
    cpu.setZf(r == 0);
    cpu.setSf(sr);
    cpu.setPf(parityEven(static_cast<std::uint8_t>(r & 0xFFu)));
}

bool condHolds(Cond cc, std::uint32_t eflags) {
    const bool cf = (eflags & FLAG_CF) != 0;
    const bool pf = (eflags & FLAG_PF) != 0;
    const bool zf = (eflags & FLAG_ZF) != 0;
    const bool sf = (eflags & FLAG_SF) != 0;
    const bool of = (eflags & FLAG_OF) != 0;
    switch (cc) {
        case Cond::O: return of;
        case Cond::NO: return !of;
        case Cond::B: return cf;
        case Cond::AE: return !cf;
        case Cond::E: return zf;
        case Cond::NE: return !zf;
        case Cond::BE: return cf || zf;
        case Cond::A: return !cf && !zf;
        case Cond::S: return sf;
        case Cond::NS: return !sf;
        case Cond::P: return pf;
        case Cond::NP: return !pf;
        case Cond::L: return sf != of;
        case Cond::GE: return sf == of;
        case Cond::LE: return zf || (sf != of);
        case Cond::G: return !zf && (sf == of);
        case Cond::None:
        default: return false;
    }
}

const char* condName(Cond cc) {
    switch (cc) {
        case Cond::None: return "?";
        case Cond::O: return "o";
        case Cond::NO: return "no";
        case Cond::B: return "b";
        case Cond::AE: return "ae";
        case Cond::E: return "e";
        case Cond::NE: return "ne";
        case Cond::BE: return "be";
        case Cond::A: return "a";
        case Cond::S: return "s";
        case Cond::NS: return "ns";
        case Cond::P: return "p";
        case Cond::NP: return "np";
        case Cond::L: return "l";
        case Cond::GE: return "ge";
        case Cond::LE: return "le";
        case Cond::G: return "g";
    }
    return "?";
}

}  // namespace lift
