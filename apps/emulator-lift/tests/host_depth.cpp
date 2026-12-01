// emulator-lift · **I6：宿主 call 深度守卫**的守卫（CTest: `lift-aot-host-depth`）
//
// 红了意味着什么（判据）：
//   ① **API 口径**（进程内）：`lift::HostCallDepth` 的三条语义 ——
//      · `low == 0`（守卫未安装）⇒ 任何栈地址都不探测、不退出（解释器 / feeder 副本走这条）；
//      · `track == true` ⇒ **只有"打破最深记录"才更新** `used_max` / `max_ea`（⛔ 不是每次探针都写）；
//      · `track == false` ⇒ `low` 直接等于触发水位 ⇒ 只守上限、不记读数。
//      判据写反（例如把 `frame < low` 写成 `>`）⇒ ① 红。
//   ② **超限 ⇒ loud stop**（同一个可执行文件的 `--trigger` 模式；由
//      `tests/cmake/host_depth_check.cmake` 当子进程跑）：真实递归 + **真实的 `lift_tick` 探针**
//      （`runtime/lift_abi.cpp` 的生产路径，⛔ 不是测试自己重写的判据）越过上限 ⇒
//      stderr 出现**一次性**诊断行（点名 `depth` / `EA` / `limit`）且退出码 = `kHostCallDepthExitCode`（70）。
//      ⛔ 不许静默继续、⛔ 不许让宿主栈直接崩（那会是一个没有 EA 的段错误）。
//
// ★ 为什么用子进程：越限路径是 `std::_Exit(70)`（`lift_tick` 返回 `void`，生成代码在它之后还会继续跑
//   ⇒ "等到能优雅停"本身就是溢出窗口，见 `runtime/host_depth.h`）。进程内没法断言 `_Exit`，
//   所以由 `cmake -P` 起子进程读退出码 + stderr。
// ★ 档位 = pure（`add_test` 在最外层）；零资产、毫秒级。
// ★ 夹具栈帧故意做薄（`volatile char pad[768]`），上限 32 KiB ⇒ 在 ~40 帧内触发；
//   ⛔ 不要把这个上限调大到接近真实线程栈（那会让"测试通过"和"栈溢出"混在一起）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "runtime/host_depth.h"
#include "runtime/lift_abi.h"
#include "runtime/x86.h"

namespace {

// 与 `AotHost::run` 的安装块**同一套字段**（`tests` 里复刻是为了不把 AotHost 拖进这个纯夹具）。
void install(lift::HostCallDepth* hd, std::uintptr_t base, std::uint64_t limit_bytes, bool track) {
    *hd = lift::HostCallDepth{};
    if (limit_bytes == 0) return;  // 关：`low == 0` ⇒ 永不探测
    hd->base = base;
    hd->limit = static_cast<std::uint32_t>(limit_bytes);
    hd->limit_addr = base > limit_bytes ? base - static_cast<std::uintptr_t>(limit_bytes) : 1u;
    hd->track = track;
    hd->low = track ? base : hd->limit_addr;
}

// `--trigger`：真实递归 + 真实 `lift_tick`。越限时 `_Exit(70)`（不返回）。
int recurseAndTick(lift::X86& cpu, int depth) {
    volatile char pad[768];
    pad[0] = static_cast<char>(depth & 0x7F);
    ::lift_tick(&cpu, 1);  // ← 生产探针（`runtime/lift_abi.cpp` 的 lift_tick，⛔ 不是测试重写的）
    if (depth > 100000) return pad[0];
    return recurseAndTick(cpu, depth + 1) + pad[0];
}

int runTrigger() {
    lift::X86 cpu;
    cpu.eip = 0x00910000u;  // 诊断行里 `EA=` 的可核对面（真实跑里是当前 guest 块 EA）
    const std::uintptr_t base = LIFT_HOST_FRAME_ADDRESS();
    install(&cpu.host_call_depth, base, /*limit_bytes=*/32u * 1024u, /*track=*/true);
    std::printf("host-depth trigger: base=%llu limit=%u（递归到越限 ⇒ 应 _Exit(%d)）\n",
                static_cast<unsigned long long>(base), cpu.host_call_depth.limit,
                lift::kHostCallDepthExitCode);
    std::fflush(stdout);
    (void)recurseAndTick(cpu, 0);
    // 走到这里 = 守卫没触发（红）。
    std::fprintf(stderr, "host-depth trigger: 递归返回了但没有越限 ⇒ 守卫没生效\n");
    return 0;
}

int runApiChecks() {
    using namespace lift_test;
    g_current_case = "host-depth/api";
    const std::uintptr_t base = 0x1000000u;

    // ---- ① 未安装（`low == 0`）：任何地址都不探测、不写、不退出 ----
    {
        lift::HostCallDepth hd{};
        lift::hostCallDepthProbe(hd, base - 1u, 0x11u);
        std::printf("api/uninstalled: low=%llu used_max=%llu\n",
                    static_cast<unsigned long long>(hd.low),
                    static_cast<unsigned long long>(hd.used_max));
        LIFT_CHECK(hd.low == 0);
        LIFT_CHECK(hd.used_max == 0);
    }
    // ---- ② track：只有"更深"才更新（`max_ea` 跟着最深那一帧）----
    {
        lift::HostCallDepth hd;
        install(&hd, base, /*limit_bytes=*/0x10000u, /*track=*/true);
        lift::hostCallDepthProbe(hd, base - 0x100u, 0xAAAAu);
        LIFT_CHECK(hd.used_max == 0x100u);
        LIFT_CHECK(hd.max_ea == 0xAAAAu);
        lift::hostCallDepthProbe(hd, base - 0x200u, 0xBBBBu);
        LIFT_CHECK(hd.used_max == 0x200u);
        LIFT_CHECK(hd.max_ea == 0xBBBBu);
        // 变浅：⛔ 不许回写（`max` 的定义是最大值）。
        lift::hostCallDepthProbe(hd, base - 0x80u, 0xCCCCu);
        LIFT_CHECK(hd.used_max == 0x200u);
        LIFT_CHECK(hd.max_ea == 0xBBBBu);
        std::printf("api/track: used_max=%llu max_ea=%08X（期望 0x200 / %08X）\n",
                    static_cast<unsigned long long>(hd.used_max), hd.max_ea, 0xBBBBu);
    }
    // ---- ③ 不跟踪：`low` = 触发水位 ⇒ 浅帧不更新、不退出 ----
    {
        lift::HostCallDepth hd;
        install(&hd, base, /*limit_bytes=*/0x10000u, /*track=*/false);
        LIFT_CHECK(hd.low == hd.limit_addr);
        lift::hostCallDepthProbe(hd, base - 0x1000u, 0x1234u);
        LIFT_CHECK(hd.used_max == 0);  // 不记读数
        LIFT_CHECK(hd.low == hd.limit_addr);
        std::printf("api/guard-only: low=limit_addr=%llu used_max=%llu\n",
                    static_cast<unsigned long long>(hd.low),
                    static_cast<unsigned long long>(hd.used_max));
    }
    // ---- ④ 上限关（limit_bytes == 0）⇒ `low == 0`（与①同形，防安装块写错）----
    {
        lift::HostCallDepth hd;
        install(&hd, base, /*limit_bytes=*/0u, /*track=*/true);
        LIFT_CHECK(hd.low == 0);
        LIFT_CHECK(hd.limit == 0);
    }
    g_current_case = "(none)";
    return finish("lift-aot-host-depth");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--trigger") == 0) return runTrigger();
    return runApiChecks();
}
