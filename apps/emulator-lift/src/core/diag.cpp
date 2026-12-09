// emulator-lift · 响亮失败的诊断（S1a：从 `runtime/exec.cpp` 拆出的诊断 TU）
//
// ★ 依赖只有 `x86.h` / `host_services.h` / `decode`：
//   本 TU 是**诊断**，不是执行路径（架构 §1 的"诊断例外"）。`cpuFault` 与产品侧的 `exec_fpu`
//   都会调 `unimplemented()`；把它留在 `exec.cpp` 会把 `execInsn` 拖进产品闭包。
// ★ 2026-12-10（P0 产品面清理）：`X86::lst` 已删 ⇒ 文本唯一来源 = 宿主服务的解码器
//   （`hostOf(cpu)->decoder()`）。对 AOT 这是**行为改善**：以前 `cpu.cache == nullptr` 恒真 ⇒
//   `dumpAtEa` 永远只打"(没有文本)"，现在能现场反汇编。
// ⛔ 没实现的操作码不许 no-op：`unimplemented()` 打印 EA + 助记符 + 寄存器 + guest 返回栈，
//   然后返回 false（plan §6 S3 的"响亮失败"）。
#include "core/exec.h"

#include <cstdio>
#include <string>

#include "core/host_services.h"
#include "core/x86.h"

namespace lift {

void dumpRegisters(const X86& cpu, std::FILE* out) {
    std::fprintf(out, "  eax=%08X ecx=%08X edx=%08X ebx=%08X\n", cpu.r[kEax], cpu.r[kEcx], cpu.r[kEdx], cpu.r[kEbx]);
    std::fprintf(out, "  esp=%08X ebp=%08X esi=%08X edi=%08X\n", cpu.r[kEsp], cpu.r[kEbp], cpu.r[kEsi], cpu.r[kEdi]);
    std::fprintf(out, "  eip=%08X eflags=%08X [%c%c%c%c%c%c%c]\n", cpu.eip, cpu.eflags, cpu.of() ? 'O' : '-',
                 cpu.df() ? 'D' : '-', cpu.sf() ? 'S' : '-', cpu.zf() ? 'Z' : '-', cpu.af() ? 'A' : '-',
                 cpu.pf() ? 'P' : '-', cpu.cf() ? 'C' : '-');
    std::fprintf(out, "  x87: top=%u control=%04X status=%04X tag=%02X\n", cpu.fpu.top, cpu.fpu.control,
                 cpu.fpu.status, cpu.fpu.tag);
}

void dumpGuestStack(const X86& cpu, std::FILE* out, int depth) {
    if (!cpu.mem) return;
    const std::uint32_t base = cpu.r[kEsp];
    std::fprintf(out, "  guest stack (esp=%08X, %d words):\n", base, depth);
    for (int i = 0; i < depth; i += 4) {
        std::fprintf(out, "    %08X:", base + static_cast<std::uint32_t>(i) * 4);
        for (int j = 0; j < 4 && i + j < depth; ++j) {
            const std::uint32_t ea = base + static_cast<std::uint32_t>(i + j) * 4;
            if (cpu.mem->committed(ea, 4)) {
                std::fprintf(out, " %08X", cpu.mem->rd32(ea));
            } else {
                std::fprintf(out, " ????????");
            }
        }
        std::fprintf(out, "\n");
    }
    // ebp 链（只在看起来像 guest 栈时走；否则不编造）
    std::uint32_t frame = cpu.r[kEbp];
    std::fprintf(out, "  ebp chain:\n");
    for (int i = 0; i < 8; ++i) {
        if (!cpu.mem->committed(frame, 8)) break;
        const std::uint32_t prev = cpu.mem->rd32(frame);
        const std::uint32_t ret = cpu.mem->rd32(frame + 4);
        std::fprintf(out, "    [%08X] prev=%08X ret=%08X\n", frame, prev, ret);
        if (prev <= frame) break;
        frame = prev;
    }
}

namespace {

// 这个地址在 guest 地址空间的**哪个区域**里？（诊断唯一目的：把"数据地址被当 eip"与
// "真代码里的语义缺口"分开。⛔ 不改 dispatch 语义，判据仍是 execInsn 的返回值。）
void dumpRegionOf(const X86& cpu, std::uint32_t ea, std::FILE* out) {
    if (!cpu.mem) return;
    const Region* r = cpu.mem->regionOf(ea);
    if (!r) {
        std::fprintf(out, "  region : (未登记：%08X 不属于任何已声明的区域)  committed=%s\n", ea,
                     cpu.mem->committed(ea, 1) ? "yes" : "no");
        return;
    }
    std::fprintf(out, "  region : %s  [%08X,%08X)  name=\"%s\"\n", regionKindName(r->kind), r->begin, r->end,
                 r->name);
}

// 区域种类 ⇒ 是不是**数据区**（把这里的字节当 eip/指令 = 控制流已经跑飞，不是缺 import）。
bool isDataRegion(RegionKind kind) {
    switch (kind) {
        case RegionKind::Heap:
        case RegionKind::Stack:
        case RegionKind::StackGuard:
        case RegionKind::Teb:
        case RegionKind::Peb:
            return true;
        default:
            return false;
    }
}

// 最近 24 条（`X86::noteInsn` 的环形缓冲 —— 每条指令都维护，零额外成本）。
// ★ 前 8 条给带操作数的反汇编：只打助记符看不出"那条 call 的目标是谁 / 立即数是多少"。
void dumpRecentInsns(const X86& cpu, std::FILE* out) {
    // ★ feeder 线程的 CPU **不维护** ring：feeder 的块执行路径刻意不调 `noteInsn`
    //   （Ogg 解码热路径；原实现见已删的 `lift-session` 的 `InterpFeederGuest::run`，
    //   今天的 AOT 执行器 `runAotFeederGuest` 同样不调）⇒ 它里面的是
    //   **启动时从主 CPU 拷来的快照**。⛔ 不要把这段当 feeder 的现场 —— feeder 侧的现场看
    //   `[esp]` / `region` / guest stack。
    //   判据是 `X86::audio_feeder`（这份 CPU 是不是 feeder 的私有副本；`audio.cpp` 的
    //   `setupFeederContext` 在 `audio_cpu_ = *cpu_` 之后置位）。⛔ 不读
    //   `AudioEngine::onFeederThread()`：那会让本 TU 强链 `audio.cpp`，而本 TU 在
    //   `emulator-lift-gen` 的闭包里（构建期工具不跑音频）。
    if (cpu.audio_feeder) {
        std::fprintf(out,
                     "  （feeder 线程的 CPU：feeder 不维护 noteInsn ring ⇒ 下面是启动时的快照，"
                     "不是 feeder 现场）\n");
    }
    if (cpu.last_count <= 0) return;
    std::fprintf(out, "  --- 最近执行的 %d 条指令（最近的在最上）---\n", cpu.last_count);
    for (int i = 0; i < cpu.last_count; ++i) {
        const int idx = (cpu.last_head - 1 - i + 2 * X86::kLastInsns) % X86::kLastInsns;
        std::fprintf(out, "  %08X %s   (eflags=%08X)\n", cpu.last_eip[idx],
                     cpu.last_mnemonic[idx] ? cpu.last_mnemonic[idx] : "?", cpu.last_flags[idx]);
    }
    // ★ 诊断面：解码器从宿主服务取（`hostOf`）。没装配 ⇒ 只打原始 mnemonic（⛔ 不崩、⛔ 不猜）。
    HostServices* m = hostOf(cpu);
    if (!m) return;
    std::fprintf(out, "  --- 反汇编（含操作数，最近 %d 条）---\n", cpu.last_count < 8 ? cpu.last_count : 8);
    for (int i = 0; i < 8 && i < cpu.last_count; ++i) {
        const int idx = (cpu.last_head - 1 - i + 2 * X86::kLastInsns) % X86::kLastInsns;
        std::fprintf(out, "  %08X %s\n", cpu.last_eip[idx], m->decoder().text(*cpu.mem, cpu.last_eip[idx]).c_str());
    }
}

}  // namespace（三个诊断 helper 只在本文件用；⛔ 不给它们外部链接）

void dumpAtEa(X86& cpu, std::uint32_t ea, std::FILE* out) {
    std::string text;
    // ★ 判据 = "有没有宿主服务"（`hostOf`），不是"有没有块缓存"：`.lst` 已不挂在 `X86` 上。
    //   两种情况才没有文本：① 没装配宿主服务；② 解码器初始化失败（`Decoder::text` 返回空串）。
    //   ⚠ "解码失败"**不**是这里：`Decoder::text` 对单条解码失败返回 `"?"`（`decode.cpp:516`）⇒
    //     那会原样打出来，不会落进下面的"没有文本"。
    if (cpu.mem) {
        if (HostServices* m = hostOf(cpu)) text = m->decoder().text(*cpu.mem, ea);
    }
    std::fprintf(out, "  at %08X : %s\n", ea, text.empty() ? "(没有文本：没有宿主服务 / 解码器不可用)" : text.c_str());
}

bool unimplemented(X86& cpu, const Insn& in, const char* why) {
    std::fprintf(stderr, "\n=== unimplemented instruction (loud failure) ===\n");
    std::fprintf(stderr, "  why    : %s\n", why ? why : "(unspecified)");
    std::fprintf(stderr, "  ea     : %08X  mnemonic=%s  op=%s  len=%u\n", in.ea,
                 in.mnemonic ? in.mnemonic : "?", opName(in.op), static_cast<unsigned>(in.length));
    dumpRegionOf(cpu, in.ea, stderr);
    bool data_eip = false;
    if (cpu.mem) {
        const Region* r = cpu.mem->regionOf(in.ea);
        data_eip = r && isDataRegion(r->kind);
    }
    if (cpu.mem && cpu.mem->committed(in.ea, in.length)) {
        std::fprintf(stderr, "  bytes  :");
        for (std::uint8_t i = 0; i < in.length; ++i) std::fprintf(stderr, " %02X", cpu.mem->rd8(in.ea + i));
        std::fprintf(stderr, "\n");
    }
    dumpAtEa(cpu, in.ea, stderr);
    dumpRegisters(cpu, stderr);
    dumpGuestStack(cpu, stderr, 24);
    // ★ 这一行是**诊断定性**，不是结论：eip 落在数据区 ⇒ 控制流已经被数据带跑，缺的**不是** import
    //   （那一类会停在桩页 `0x7FFE…` 并打 `=== unimplemented import ===`）。调用点 = [esp]。
    if (data_eip) {
        std::fprintf(stderr,
                     "\n  ⚠⚠ 数据地址当 eip：%08X 落在数据区（不是代码）⇒ 这是控制流被数据带跑，"
                     "**不是缺 import**。\n     调用点 = 上面 guest stack 的 [esp]（那条 call 的返回地址）；"
                     "上一条控制流指令见上面的 ring。\n",
                     in.ea);
    }
    dumpRecentInsns(cpu, stderr);
    cpu.running = false;
    cpu.stop_why = why;
    return false;
}

}  // namespace lift
