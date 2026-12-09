// emulator-lift · Shape A 原型阶段 A：`sub_436D00` 的 `.ll` 与 runtime 链进**同一个** exe
//
// 判据（红了意味着什么）：
//   ① **链路**：`tests/ir/lift_436D00.ll` 由 clang 编成 obj、和 runtime 链进本 exe；
//      trampoline 按 **resume EA** 查表调它。热路径（[T+0x800]=1）一次都不回解释器。
//   ② **外部锚**：n=9、buf="123456789" ⇒ EAX == 0xCBF43926（CRC-32/ISO-HDLC，反射变体）。
//      ⛔ 这个值**不是**从本仓任何一次 run 里抄来的：它是 CRC-32/ISO-HDLC 的标准校验值。
//   ③ **没早退**：热路径的解释器侧条数 == 闭式（n>0 ⇒ 8n+19、n==0 ⇒ 14）。
//      · 生成物（`lift-gen` 的输出）在块边界发 `@lift_tick` ⇒ lifted 臂按解释器**同一口径**记账
//        ⇒ 断言 `cpu.insns` 增量 == 闭式；
//      · 手写 golden（`tests/ir/lift_436D00.ll`）没有 tick ⇒ lifted 臂的解释器增量必须是 0
//        （一次 handoff 都没有）。
//      dispatch 计数是常数（热：1 次解析 + 1 次终止检查）。
//   ④ **负控**：`--lifted-only` 子进程在**冷路径**上必须 `_Exit(9)` + stderr 打出非 lifted EA（0x436BD0）
//      —— 证明"冷路径真的要回解释器"，而"热路径能自己跑完"不是靠早退装出来的。
//
// ★ P0b §5 缩水（2026-12-10）——保 CTest 名（`lift-ir-proto` / `lift-ir-gen-proto`）：
//   原判据 ②「同一份真字节，解释器臂 vs lifted 臂逐位差分（8 GPR + flags + 数据窗 + EIP + ESP，
//   240 组冷/热）」的解释器臂随 `lift::Machine` / `BlockCache` 一起退役 ⇒ **删两臂差分**。
//   同时删掉的还有：
//     · `measureBuildersInsns()`（两个建表器的**动态**条数只能由解释器实测）⇒ 冷路径的 insns
//       闭式（`闭式 + 3 + builders_dynamic`）不再可断言，只剩**热路径**的闭式；
//     · `tests/lift_ir_proto.cpp` 里挂在 `LIFT_IR_CASE_GEN` 下的定点差分 §2b/§2c/§2d
//       （寄存器计数移位 / 条件融合 / div·idiv 的 flags）—— 它们的**唯一** oracle 也是解释器臂。
//   **保留**：lifted-only 臂、`--lifted-only` 的 `_Exit(9)` 负控、`0xCBF43926` 外部锚、热路径
//   insns 闭式、dispatch 计数、以及"冷路径真的去调 0x436BD0"的 handoff 观测。
//   ★ 冷路径的**执行面**：两个建表器是**故意留在解释器**的（roots 里没有它们）⇒ 冷路径今天
//     无法完整跑完。热路径需要的两张表改由夹具在**宿主侧**按 guest 建表器的算法预建
//     （`buildTables()`：与 `0x436BD0` / `0x436C60` 的字节逐条对照；外部锚反过来钉住它）。
//     ⇒ 夹具不执行任何 guest 指令，也不存在"第二份语义实现"。
//
// ★ 载荷（**纯 hermetic**）：370 B 真字节，不加载 PE / 不碰 LFS / 不碰游戏安装 ⇒ `@env pure`。
//   来源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` 的 PE 原始字节（**不是手编**）：
//     pnpm tools disasm-at at --ea 0x436BD0 --lines 130 --bytes 144
//     pnpm tools disasm-at at --ea 0x436C60 --lines  20 --bytes  50
//     pnpm tools disasm-at at --ea 0x436C92 --lines  70 --bytes 116
//     pnpm tools disasm-at at --ea 0x436D00 --lines  45 --bytes  80
//   并逐条对过 `.lst` 的指令窗口（0x436D00 push ebp … 0x436D4D retn 8；两个建表器的 8/7 个位步）。
// ★ 夹具：`tests/fake_x86.h` 的 `BareFixture`（`mem / cpu / layout`：主栈已提交，其余显式 commit）。
//   它不装块缓存、没有 run loop ⇒ 本文件也不再需要 `StopReason` / `RunOptions`。
// ★ 防挂死：lifted 臂没有 `max_insns` ⇒ 本文件自己给预算（dispatch ≤ 1e6、单组墙钟 ≤ 5 s）；
//   超了**测试红**并打诊断（⛔ 不是 CI 超时）。
// ★ 读数（每次边界 ns / dispatch 计数）只打印、**不进断言**。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"
#include "cmdline.h"
#include "fake_x86.h"
#include "lift_fn_call.h"
#include "aot/lift_abi.h"
#include "core/x86.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// `.ll` 导出的唯一入口（缺 clang 时由 `tests/ir/lift_stub.cpp` 提供同名替身 ⇒ 链接永不断）
extern "C" std::uint32_t lift_cc_436D00(void* cpu, std::uint8_t* mem, std::uint32_t ea);

namespace {

// =====================================================================================
// 真字节（370 B）
// =====================================================================================
// 0x436BD0..0x436C5F（144 B）· 0x436C60..0x436CF1（146 B）· 0x436D00..0x436D4F（80 B）
constexpr std::uint8_t kBytes[] = {
    // ---- 0x436BD0：建 +0x000 表（非反射，多项式 4C11DB7h），56 条 / 144 B ----
    0x33, 0xD2, 0x8B, 0xC2, 0xC1, 0xE0, 0x18, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D,
    0xC1, 0x04, 0xEB, 0x02, 0x03, 0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1,
    0x04, 0xEB, 0x02, 0x03, 0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04,
    0xEB, 0x02, 0x03, 0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04, 0xEB,
    0x02, 0x03, 0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04, 0xEB, 0x02,
    0x03, 0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04, 0xEB, 0x02, 0x03,
    0xC0, 0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04, 0xEB, 0x02, 0x03, 0xC0,
    0x85, 0xC0, 0x79, 0x09, 0x03, 0xC0, 0x35, 0xB7, 0x1D, 0xC1, 0x04, 0xEB, 0x02, 0x03, 0xC0, 0x89,
    0x04, 0x91, 0x42, 0x81, 0xFA, 0xFF, 0x00, 0x00, 0x00, 0x0F, 0x86, 0x73, 0xFF, 0xFF, 0xFF, 0xC3,
    // ---- 0x436C60：建 +0x400 表（反射，多项式 0EDB88320h），55 条 / 146 B ----
    0x33, 0xD2, 0x81, 0xC1, 0x00, 0x04, 0x00, 0x00, 0x8B, 0xC2, 0xD1, 0xE8, 0xF6, 0xC2, 0x01, 0x74,
    0x05, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8,
    0xED, 0xEB, 0x02, 0xD1, 0xE8, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED,
    0xEB, 0x02, 0xD1, 0xE8, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xEB,
    0x02, 0xD1, 0xE8, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xEB, 0x02,
    0xD1, 0xE8, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xEB, 0x02, 0xD1,
    0xE8, 0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xEB, 0x02, 0xD1, 0xE8,
    0xA8, 0x01, 0x74, 0x09, 0xD1, 0xE8, 0x35, 0x20, 0x83, 0xB8, 0xED, 0xEB, 0x02, 0xD1, 0xE8, 0x89,
    0x01, 0x42, 0x83, 0xC1, 0x04, 0x81, 0xFA, 0xFF, 0x00, 0x00, 0x00, 0x0F, 0x86, 0x77, 0xFF, 0xFF,
    0xFF, 0xC3,
    // ---- 0x436D00：根（反射变体，30 条 / 80 B）----
    0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x00, 0x08, 0x00, 0x00, 0x00, 0x75, 0x14, 0xE8,
    0xBC, 0xFE, 0xFF, 0xFF, 0xE8, 0x47, 0xFF, 0xFF, 0xFF, 0xC7, 0x86, 0x00, 0x08, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x8B, 0x55, 0x08, 0x83, 0xC8, 0xFF, 0x4A, 0x78, 0x1D, 0x8B, 0x4D, 0x0C, 0x53,
    0x57, 0x0F, 0xB6, 0x39, 0x0F, 0xB6, 0xD8, 0x33, 0xFB, 0xC1, 0xE8, 0x08, 0x33, 0x84, 0xBE, 0x00,
    0x04, 0x00, 0x00, 0x41, 0x4A, 0x79, 0xEA, 0x5F, 0x5B, 0xF7, 0xD0, 0x5E, 0x5D, 0xC2, 0x08, 0x00,
};

constexpr std::uint32_t kEaBD0 = 0x00436BD0u;
constexpr std::uint32_t kEaC60 = 0x00436C60u;
constexpr std::uint32_t kEaD00 = 0x00436D00u;
constexpr std::uint32_t kEaD14 = 0x00436D14u;
constexpr std::uint32_t kEaD19 = 0x00436D19u;
constexpr std::size_t kLenBD0 = 0x90u;
constexpr std::size_t kLenC60 = 0x92u;
constexpr std::size_t kLenD00 = 0x50u;
constexpr std::size_t kOffBD0 = 0;
constexpr std::size_t kOffC60 = kOffBD0 + kLenBD0;
constexpr std::size_t kOffD00 = kOffC60 + kLenC60;
static_assert(sizeof(kBytes) == kLenBD0 + kLenC60 + kLenD00, "370 B：三段真字节的总长");

// =====================================================================================
// 夹具常量
// =====================================================================================
constexpr std::uint32_t kSelf = 0x00100000u;      // 表对象 T（两张 256×dword 表 + 标志）
constexpr std::uint32_t kSelfBytes = 0x804u;      // [T, T+0x800) 两张表 + [T+0x800] 标志
constexpr std::uint32_t kFlagOffset = 0x800u;
constexpr std::uint32_t kBuf = 0x00110001u;       // ★ 故意非对齐
constexpr std::uint32_t kBufPage = 0x00110000u;
constexpr std::uint32_t kBufCommit = 0x2000u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;

constexpr std::uint64_t kDispatchBudget = 1000000u;  // 单组 dispatch 上限
constexpr double kGroupWallLimitSec = 5.0;           // 单组墙钟上限

using SteadyClock = std::chrono::steady_clock;

// =====================================================================================
// 一臂的读数
// =====================================================================================
struct Stats {
    std::uint64_t dispatches = 0;       // 非哨兵 EA 的解析次数（lifted 调用 + handoff）
    // 它的口径 = "循环入口被求值了几次"（含终止那一次），与 dispatches 必然差 1
    // ⇒ 报告里不把它当第二套独立证据。
    std::uint64_t boundary_checks = 0;
    std::uint64_t lifted_calls = 0;
    std::uint64_t interp_handoffs = 0;
    std::uint64_t lifted_hits_d00 = 0, lifted_hits_d14 = 0, lifted_hits_d19 = 0;
    std::uint64_t interp_hits_bd0 = 0, interp_hits_c60 = 0;
    bool saw_d19 = false;
    // ★ P0b §5：混合模式不再执行解释器 —— 碰到非 lifted EA 就**停在那里**并记下它。
    bool handed_off = false;
    std::uint32_t handoff_ea = 0;
    std::uint64_t insns = 0;       // 本臂 `cpu.insns` 的增量（tick 档 = 执行的 guest 条数；否则 = 0）
    std::uint64_t lifted_ns = 0;   // 只累计 `f(...)` 的墙钟（每次 trampoline 边界）
    std::uint64_t lifted_ns_ea[3] = {};   // 按入口分：0=0x436D00 1=0x436D14 2=0x436D19
    std::uint64_t lifted_cnt_ea[3] = {};
    std::uint64_t wall_ns = 0;     // 整臂墙钟
};

struct ArmResult {
    Stats stats;
    std::uint32_t eax = 0;
    bool ok = false;
    std::string err;
};

// =====================================================================================
// 夹具：放真字节 + 对象 T + buffer + 入口帧
// =====================================================================================
bool placePayload(lift_fixture::Bare& fx) {
    if (!fx.placeData(kEaBD0, kBytes + kOffBD0, kLenBD0)) return false;
    if (!fx.placeData(kEaC60, kBytes + kOffC60, kLenC60)) return false;
    if (!fx.placeData(kEaD00, kBytes + kOffD00, kLenD00)) return false;
    return true;
}

// 两个建表器的**宿主侧等价物**（逐条对照 `0x436BD0` / `0x436C60` 的字节）：
//   · +0x000 表：`c = i << 24`，8 轮 `c & 0x80000000 ? (c<<1)^04C11DB7h : c<<1`（非反射）；
//   · +0x400 表：`c = i`，8 轮 `c & 1 ? (c>>1)^0EDB88320h : c>>1`（反射；`0x436C60` 的第一轮
//     用 `dl` 取 i 的最低位，与标准的"取 c 最低位"在 i == c 时完全等价，第 2..8 轮两者一致）。
// ★ 为什么可以在夹具里建：两个建表器**故意留在解释器**（roots 里没有它们）⇒ 冷路径今天跑不完；
//   而热路径只消费这两张表。外部锚 `0xCBF43926` 反过来钉住"表与根函数合起来是标准 CRC-32"。
void buildTables(lift::GuestMemory& mem) {
    for (std::uint32_t i = 0; i < 256u; ++i) {
        std::uint32_t c = i << 24;
        for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? ((c << 1) ^ 0x04C11DB7u) : (c << 1);
        mem.wr32(kSelf + i * 4u, c);
    }
    for (std::uint32_t i = 0; i < 256u; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        mem.wr32(kSelf + 0x400u + i * 4u, c);
    }
}

// `hot=true` ⇒ 夹具预置"两张表已建好 + 标志 = 1"（= 冷路径跑完后的状态）。
// ★ 冷路径（`hot=false`）不预建表：根函数会先去调 0x436BD0 —— 那一步是本文件的 **handoff 观测点**。
bool setupFixture(lift_fixture::Bare& fx, std::uint32_t n, const std::vector<std::uint8_t>& buf, bool hot,
                  std::uint32_t* entry_esp) {
    if (!fx.ok) return false;
    if (!placePayload(fx)) return false;
    const std::vector<std::uint8_t> zero(kSelfBytes, 0);
    if (!fx.placeData(kSelf, zero.data(), zero.size())) return false;
    const std::vector<std::uint8_t> buf_commit(kBufCommit, 0);
    if (!fx.placeData(kBufPage, buf_commit.data(), buf_commit.size())) return false;
    if (n != 0) fx.mem.writeBytes(kBuf, buf.data(), n);
    if (hot) {
        buildTables(fx.mem);
        fx.mem.wr32(kSelf + kFlagOffset, 1u);
    }
    // 入口帧：esp = E，[E] = 哨兵（retn 8 弹的返回地址），[E+4] = n，[E+8] = buf
    const std::uint32_t e = fx.layout.stack_top - 0x100u;
    fx.cpu.esp() = e;
    fx.mem.wr32(e, kSentinel);
    fx.mem.wr32(e + 4u, n);
    fx.mem.wr32(e + 8u, kBuf);
    *entry_esp = e;
    return true;
}

void setEntryState(lift_fixture::Bare& fx, std::uint32_t entry_esp) {
    lift::X86& cpu = fx.cpu;
    cpu.eax() = 0;
    cpu.ecx() = kSelf;  // this（thiscall）
    cpu.edx() = 0;
    cpu.ebx() = 0x11111111u;
    cpu.esp() = entry_esp;
    cpu.ebp() = 0x22222222u;
    cpu.esi() = 0x33333333u;
    cpu.edi() = 0x44444444u;
    cpu.eflags = 0x202u;
    cpu.eip = kEaD00;
}

[[noreturn]] void hardFailLiftedOnly(std::uint32_t ea) {
    std::fprintf(stderr,
                 "lifted-only: EA 0x%08X 不在 lifted 表里 —— 解释器会回到执行路径上（负控必须红）\n", ea);
    std::fflush(stderr);
    std::_Exit(9);
}

lift::LiftFn lookupLifted(std::uint32_t ea) {
    switch (ea) {
        case kEaD00:
        case kEaD14:
        case kEaD19: return &lift_cc_436D00;  // 一个函数体，按 %ea 分派到 3 个入口块
        default: return nullptr;
    }
}

// lifted 臂：trampoline（本单的"混合模式"就是这里的 else 分支）
// ★ P0b §5：else 分支**不再执行解释器** —— 记下 handoff 的 EA 并停。
//   `lifted_only=true` 时那是 `_Exit(9)` 负控（子进程 / in-process 两条）。
bool runLiftedArm(lift_fixture::Bare& fx, std::uint32_t start_ea, bool lifted_only, Stats* st,
                  std::string* err) {
    LiftRegs regs;
    lift::liftCpuToRegs(fx.cpu, regs);
    std::uint8_t* mem = fx.mem.host(0);
    std::uint32_t ea = start_ea;
    const std::uint64_t insns0 = fx.cpu.insns;
    while (true) {
        ++st->boundary_checks;
        if (ea == kSentinel) break;
        if (st->dispatches >= kDispatchBudget) {
            *err = "dispatch 预算耗尽（lifted 侧可能死循环）";
            return false;
        }
        ++st->dispatches;
        lift::LiftFn f = lookupLifted(ea);
        if (f) {
            ++st->lifted_calls;
            st->lifted_hits_d00 += (ea == kEaD00) ? 1u : 0u;
            st->lifted_hits_d14 += (ea == kEaD14) ? 1u : 0u;
            st->lifted_hits_d19 += (ea == kEaD19) ? 1u : 0u;
            if (ea == kEaD19) st->saw_d19 = true;
            const auto t0 = SteadyClock::now();
            const std::uint32_t entry_ea = ea;
            ea = lift_test::callLifted(f, regs, mem, ea, fx.cpu);
            const std::uint64_t dt = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyClock::now() - t0).count());
            st->lifted_ns += dt;
            const int slot = (entry_ea == kEaD00) ? 0 : (entry_ea == kEaD14) ? 1 : 2;
            st->lifted_ns_ea[slot] += dt;
            st->lifted_cnt_ea[slot] += 1u;
        } else {
            // 非 lifted EA：冷路径会走到这里（两个建表器故意留在解释器）。
            ++st->interp_handoffs;
            st->interp_hits_bd0 += (ea == kEaBD0) ? 1u : 0u;
            st->interp_hits_c60 += (ea == kEaC60) ? 1u : 0u;
            if (lifted_only) hardFailLiftedOnly(ea);
            st->handed_off = true;
            st->handoff_ea = ea;
            break;
        }
    }
    st->insns = fx.cpu.insns - insns0;
    lift::liftRegsToCpu(regs, fx.cpu);
    if (!st->handed_off) fx.cpu.eip = kSentinel;  // 正常收口；handoff 时 eip 留给观测点
    return true;
}

ArmResult runArm(std::uint32_t n, const std::vector<std::uint8_t>& buf, bool hot,
                 bool lifted_only = false) {
    ArmResult out;
    lift_fixture::Bare fx;
    if (!fx.ok) {
        out.err = fx.err;
        return out;
    }
    std::uint32_t e = 0;
    if (!setupFixture(fx, n, buf, hot, &e)) {
        out.err = fx.err.empty() ? "setup 失败" : fx.err;
        return out;
    }
    // 进入时断言：冷路径必须真的从"表还没建"开局
    const std::uint32_t flag_in = fx.mem.rd32(kSelf + kFlagOffset);
    ++lift_test::g_checks;
    if (flag_in != (hot ? 1u : 0u))
        lift_test::failf(__FILE__, __LINE__, "[%s] 入口 [T+0x800]=%u，期望 %u（冷/热路径的初始条件）",
                         lift_test::g_current_case, flag_in, hot ? 1u : 0u);
    setEntryState(fx, e);
    const auto t0 = SteadyClock::now();
    const bool ran = runLiftedArm(fx, kEaD00, lifted_only, &out.stats, &out.err);
    const auto t1 = SteadyClock::now();
    out.stats.wall_ns =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    if (out.stats.wall_ns > static_cast<std::uint64_t>(kGroupWallLimitSec * 1e9)) {
        char b[128];
        std::snprintf(b, sizeof(b), "单组墙钟超 %.1f s（%.3f s）", kGroupWallLimitSec,
                      static_cast<double>(out.stats.wall_ns) / 1e9);
        out.err = b;
        return out;
    }
    out.eax = fx.cpu.eax();
    out.ok = ran;
    return out;
}

std::uint32_t xorShift(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

std::vector<std::uint8_t> makeBuf(std::uint32_t n, int rep, bool hot) {
    std::vector<std::uint8_t> buf(n);
    std::uint32_t seed = 0x9E3779B9u ^ static_cast<std::uint32_t>(rep * 2654435761u) ^ (hot ? 0x51ED270Bu : 0u);
    seed ^= n * 2246822519u + 1u;
    if (seed == 0) seed = 0xA5A5A5A5u;
    for (std::uint32_t i = 0; i < n; ++i) buf[i] = static_cast<std::uint8_t>(xorShift(seed) >> 24);
    // 显式覆盖两端：0x00 / 0xFF 必须真的出现过（n==1 时按 rep 交替）
    if (n >= 1) buf[0] = (n == 1 && (rep & 1) != 0) ? 0xFF : 0x00;
    if (n >= 2) buf[n - 1] = 0xFF;
    if (n >= 3) buf[n / 2] = 0x00;
    return buf;
}

// =====================================================================================
// 子进程（负控）：只在本进程之外验 `_Exit(9)`
// =====================================================================================
#if defined(_WIN32)
struct ChildRun {
    DWORD exit_code = 0xFFFFFFFFu;
    bool started = false;
    bool timed_out = false;
    std::string out;
    std::string err;
};

std::string readAll(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

ChildRun spawnSelf(const std::filesystem::path& exe, const std::wstring& args, const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    ChildRun r;
    const fs::path o = dir / "child.out";
    const fs::path e = dir / "child.err";
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    const HANDLE h_out = ::CreateFileW(o.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE h_err = ::CreateFileW(e.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h_out == INVALID_HANDLE_VALUE || h_err == INVALID_HANDLE_VALUE) {
        if (h_out != INVALID_HANDLE_VALUE) ::CloseHandle(h_out);
        if (h_err != INVALID_HANDLE_VALUE) ::CloseHandle(h_err);
        return r;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = h_out;
    si.hStdError = h_err;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = lift_test::quoteArg(exe.wstring()) + L" " + args;
    const BOOL ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                     dir.c_str(), &si, &pi);
    ::CloseHandle(h_out);
    ::CloseHandle(h_err);
    if (!ok) return r;
    r.started = true;
    const DWORD waited = ::WaitForSingleObject(pi.hProcess, 30000u);
    if (waited != WAIT_OBJECT_0) {
        r.timed_out = true;
        ::TerminateProcess(pi.hProcess, 991u);
        ::WaitForSingleObject(pi.hProcess, 5000u);
    }
    ::GetExitCodeProcess(pi.hProcess, &r.exit_code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    r.out = readAll(o);
    r.err = readAll(e);
    return r;
}
#endif  // _WIN32

// =====================================================================================
// 负控子进程模式：冷路径 + lifted-only ⇒ 必须 `_Exit(9)`
// =====================================================================================
int runLiftedOnlyChild() {
    lift_fixture::Bare fx;
    if (!fx.ok) {
        std::fprintf(stderr, "lifted-only child: fixture 失败：%s\n", fx.err.c_str());
        return 1;
    }
    const std::vector<std::uint8_t> buf = makeBuf(31u, 0, false);
    std::uint32_t e = 0;
    if (!setupFixture(fx, 31u, buf, false, &e)) {
        std::fprintf(stderr, "lifted-only child: setup 失败：%s\n", fx.err.c_str());
        return 1;
    }
    setEntryState(fx, e);
    Stats st;
    std::string err;
    if (!runLiftedArm(fx, kEaD00, true, &st, &err)) {
        std::fprintf(stderr, "lifted-only child: %s\n", err.c_str());
        return 1;
    }
    // 走到这里说明"要回解释器时没有响亮失败"—— 那正是负控要抓的静默
    std::fprintf(stderr, "FAIL: lifted-only 下冷路径居然跑完了（没有回落解释器？）\n");
    return 1;
}

// =====================================================================================
// main
// =====================================================================================
int runMain(const std::filesystem::path& self_exe) {
    using namespace lift_test;

    // ---- 0) 版本 / 环境（读数，不进断言）------------------------------------------------
    const char* build =
#ifdef LIFT_IR_BUILD_TYPE
        LIFT_IR_BUILD_TYPE;
#else
        "(unknown)";
#endif
    std::printf("[lift-ir-proto] build=%s", build);
#ifdef _WIN32
    if (const char* cpu = std::getenv("PROCESSOR_IDENTIFIER")) std::printf(" CPU=%s", cpu);
#endif
    std::printf("\n");

    // ---- 1) 热路径：n ∈ {0,1,3,31,4096} × 24 个随机 buffer = 120 组 -------------------
    //   每组断：真的调到了 lifted 函数、零 handoff、dispatch/boundary 计数、insns 闭式。
    const std::uint32_t kNList[] = {0u, 1u, 3u, 31u, 4096u};
    constexpr int kReps = 24;
    std::uint64_t groups = 0;
    for (int ni = 0; ni < 5; ++ni) {
        const std::uint32_t n = kNList[ni];
        for (int rep = 0; rep < kReps; ++rep) {
            const std::vector<std::uint8_t> buf = makeBuf(n, rep, true);
            const std::string name = std::string("hot-n") + std::to_string(n) + "-r" + std::to_string(rep);
            g_current_case = name.c_str();
            const ArmResult li = runArm(n, buf, /*hot=*/true);
            ++g_checks;
            if (!li.ok) {
                failf(__FILE__, __LINE__, "[%s] lifted 臂失败：%s", name.c_str(), li.err.c_str());
                continue;
            }
            ++groups;
            // ③ 没早退：闭式 + dispatch 计数
            const std::uint64_t closure = (n == 0) ? 14u : 8ull * n + 19u;
#ifdef LIFT_GEN_TICKS
            // ★ T1c：**生成物**（`lift-gen` 的输出）在块边界发 `@lift_tick` ⇒ lifted 臂按解释器的
            //   同一口径记账 ⇒ 必须等于这条载荷执行过的**全部** guest 指令（闭式）。
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(li.stats.insns),
                              static_cast<std::int64_t>(closure));
#else
            // 手写 golden（`tests/ir/lift_*.ll`）没有 tick ⇒ lifted 臂只有 handoff 那部分（本载荷 0）。
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(li.stats.insns), 0);
            (void)closure;
#endif
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.dispatches), 1u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.boundary_checks), 2u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.lifted_calls), 1u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_handoffs), 0u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_hits_bd0), 0u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_hits_c60), 0u);
            LIFT_CHECK(!li.stats.saw_d19);
        }
    }
    std::printf("[lift-ir-proto] hot: groups=%llu（5 n × 24 rep；零 handoff、insns 闭式）\n",
                static_cast<unsigned long long>(groups));
    LIFT_CHECK(groups >= 100u);

    // ---- 2) 外部锚：n=9、buf="123456789" ⇒ 0xCBF43926 -----------------------------------
    {
        g_current_case = "oracle/crc32-iso-hdlc";
        const std::vector<std::uint8_t> text = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
        const ArmResult li = runArm(9u, text, /*hot=*/true);
        LIFT_CHECK(li.ok);
        if (li.ok) {
            LIFT_CHECK_EQ_U32(li.eax, 0xCBF43926u);
            std::printf("[lift-ir-proto] oracle: \"123456789\" ⇒ EAX=0x%08X（期望 0xCBF43926）\n", li.eax);
        }
    }

    // ---- 3) 冷路径的形状：根函数真的去调 0x436BD0（handoff 观测点）-----------------------
    //   ★ 冷路径**跑不完**（两个建表器故意留在解释器）⇒ 这里只断"走到那一步"：
    //     第 1 次解析 = 根、第 2 次 = 建表器；标志仍是 0（建表器没执行）。
    {
        g_current_case = "cold/handoff-to-builder";
        const std::vector<std::uint8_t> buf = makeBuf(31u, 3, false);
        const ArmResult li = runArm(31u, buf, /*hot=*/false);
        LIFT_CHECK(li.ok);
        if (li.ok) {
            LIFT_CHECK(li.stats.handed_off);
            LIFT_CHECK_EQ_U32(li.stats.handoff_ea, kEaBD0);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.dispatches), 2u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.lifted_calls), 1u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_handoffs), 1u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_hits_bd0), 1u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_hits_c60), 0u);
#ifdef LIFT_GEN_TICKS
            // 生成物有 `@lift_tick` ⇒ 根函数已执行的那几条（序言 + cmp/jnz + 两条 call）记在 insns 上。
            LIFT_CHECK(li.stats.insns >= 1u);
#else
            // 手写 golden 没有 tick ⇒ 解释器侧增量只算 handoff 那部分（冷路径一条都没跑）。
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(li.stats.insns), 0);
#endif
            std::printf("[lift-ir-proto] cold: handoff @ 0x%08X（解释器臂已退役 ⇒ 只断走到这一步）\n",
                        li.stats.handoff_ea);
        }
    }

    // ---- 4) 负控（in-process）：热路径在 lifted-only 下必须绿 ------------------------------
    {
        g_current_case = "negctl/hot-lifted-only";
        const std::vector<std::uint8_t> buf = makeBuf(31u, 7, true);
        const ArmResult ref = runArm(31u, buf, /*hot=*/true);
        const ArmResult li = runArm(31u, buf, /*hot=*/true, /*lifted_only=*/true);
        LIFT_CHECK(ref.ok);
        LIFT_CHECK(li.ok);
        if (ref.ok && li.ok) {
            LIFT_CHECK_EQ_U32(li.eax, ref.eax);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.interp_handoffs), 0u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(li.stats.dispatches), 1u);
        }
    }

    // ---- 5) 负控（子进程）：冷路径 + lifted-only ⇒ exit 9 + stderr 打出 0x436BD0 ----------
#if defined(_WIN32)
    {
        g_current_case = "negctl/cold-lifted-only-child";
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path(ec) / ("lift-ir-proto-" + std::to_string(::GetCurrentProcessId()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        if (!ec) {
            const ChildRun child = spawnSelf(self_exe, L"--lifted-only", dir);
            LIFT_CHECK(child.started);
            LIFT_CHECK(!child.timed_out);
            LIFT_CHECK_EQ_U32(child.exit_code, 9u);
            LIFT_CHECK(child.err.find("436BD0") != std::string::npos);
            std::printf("[lift-ir-proto] negctl: child exit=%u stderr=%s", static_cast<unsigned>(child.exit_code),
                        child.err.empty() ? "(空)" : child.err.c_str());
            LIFT_CHECK(child.err.find("lifted-only") != std::string::npos);
        } else {
            LIFT_CHECK(false);
        }
        fs::remove_all(dir, ec);
    }
#else
    std::printf("[lift-ir-proto] negctl 子进程：非 Windows 无 CreateProcessW ⇒ 跳过（in-process 判据仍跑）\n");
#endif

    // ---- 6) 读数（不进断言）：每次 trampoline 边界 ns / dispatch / 墙钟 -------------------
    {
        auto median = [](std::vector<double> v) {
            if (v.empty()) return 0.0;
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        std::vector<double> hot_ns_ea[3];
        std::vector<double> e2e_ns;
        for (int rep = 0; rep < 3; ++rep) {
            const std::vector<std::uint8_t> buf = makeBuf(4096u, 99, true);
            const ArmResult r = runArm(4096u, buf, /*hot=*/true);
            if (!r.ok) continue;
            e2e_ns.push_back(static_cast<double>(r.stats.wall_ns));
            for (int k = 0; k < 3; ++k) {
                if (r.stats.lifted_cnt_ea[k] != 0)
                    hot_ns_ea[k].push_back(static_cast<double>(r.stats.lifted_ns_ea[k]) /
                                           static_cast<double>(r.stats.lifted_cnt_ea[k]));
            }
        }
        std::printf("[lift-ir-proto] ns/trampoline-boundary（热路径 n=4096，3 遍中位）:\n");
        std::printf("  hot : 0x436D00=%.1f（热路径只有这一个边界）\n", median(hot_ns_ea[0]));
        std::printf("[lift-ir-proto] e2e n=4096 hot: %.1f ms（含夹具 setup，只作读数）\n",
                    median(e2e_ns) / 1e6);
    }

    // ★ 同一份测试体被**两条** CTest 复用（`lift-ir-proto` 链手写 golden、`lift-ir-gen-proto`
    //   链 `emulator-lift-gen` 的生成物，见 CMakeLists 的 `lift-ir-gen` 段）⇒ 用例名必须跟着
    //   target 走：`lift-ir-gen-proto` 由 CMake 传 `LIFT_IR_CASE_GEN=1`。⛔ 不复制测试体 /
    //   不建第二份源文件。
    //   ⚠ 为什么写成 `#if` 两份字面量、而不是一个 `LIFT_IR_CASE_NAME` 宏：`tools/test/
    //     cmake-test-entry.test.mjs` 的静态判据只认**调用点的字面量**
    //   （`finish("…")` / `g_current_case = "…"`）—— 宏在那里看不见，会让这两条 CTest 重新变成
    //   "注册名与用例名对不上"。
#ifdef LIFT_IR_CASE_GEN
    return lift_test::finish("lift-ir-gen-proto");
#else
    return lift_test::finish("lift-ir-proto");
#endif
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;
    // 子进程模式：只做"冷路径 + lifted-only 必须 _Exit(9)"这一件事
    if (argc > 1 && std::strcmp(argv[1], "--lifted-only") == 0) return runLiftedOnlyChild();
#ifdef LIFT_IR_CLANG
    // 缺 clang 时 `.ll` 编不出来，本 exe 里链的是 `tests/ir/lift_stub.cpp`（返回哨兵）⇒ 运行期跳过。
    // ⚠ configure / 链接**不会**因此红：替身 TU 存在的唯一理由就是这条（复审 §3.4）。
    const std::filesystem::path self = (argc > 1) ? std::filesystem::path(argv[1]) : std::filesystem::path(argv[0]);
    return runMain(self);
#else
    (void)argc;
    (void)argv;
    LIFT_SKIP("缺 clang（未定义 LIFT_IR_CLANG）：`tests/ir/lift_436D00.ll` 未编，链的是替身 TU");
#endif
}
