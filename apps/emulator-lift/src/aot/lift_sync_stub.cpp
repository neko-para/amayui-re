// emulator-lift · AOT v13 S4a：`@lift_call_guest_sync` 的**弱符号**占位（OFF / 测试消费方）
//
// ★ 为什么需要它（复审 P0 修正，2026-12-14）：
//   接缝改成**链接期符号**后，`lift_abi.cpp` 的 `callGuestSync` **直接调用**
//   `lift_call_guest_sync`；而只有 ON 生成物（`emitProtoCallGuestSync`）**定义**它。
//   OFF 构建与**所有**链 `aot.lib` 但没有生成物的消费方（157 个测试 exe）也必须能链接
//   ⇒ 这里给一个**弱定义**：ON 生成物的强定义在链接期覆盖它（lld-link 实测：弱 + 强 + LTO
//   bitcode ⇒ 强胜，见 `.tmp/radical-aot/p35/p0test2/`）。
//   ⛔ 不要改成"OFF 走 CMake 条件 + 测试各自加 stub"：157 个 target 没有共同 helper。
//
// ★ 失败语义分两档（判据 = `review-s4 §3.1`）：
//   · **ON 构建**：`lift_call_guest_sync_present()` 由生成物定义并返回 1；缺接缝 ⇒ 这里返回 0
//     ⇒ `runApp` 启动时**响亮停**（`LIFT_AOT_HAS_PROTO_DABI` 门内）。⛔ 不再"跑绿 + sync-call=0"。
//   · **OFF 构建 / 测试夹具**：原语合法缺席；发起方先用 `guestSyncAvailable()` 挡掉，走旧路。
//     万一真的被调用 ⇒ 本 stub **响亮停**（置停 + 一行 stderr），⛔ 不静默返回。
#include <cstdio>

#include "aot/lift_abi.h"
#include "core/x86.h"

#if defined(_MSC_VER) && !defined(__clang__)
#define LIFT_SYNC_STUB_WEAK  // MSVC 没有函数级弱符号；此时 ON 的重复定义是**链接红**（可接受）
#else
#define LIFT_SYNC_STUB_WEAK __attribute__((weak))
#endif

namespace {

// 被调用 = 本构建不该走同步回调 ⇒ 置停 + 点名（⛔ 不静默）。
void syncStubStop(lift::X86& cpu, const char* why) {
    cpu.running = false;
    cpu.stop_kind = lift::HostStopKind::Trap;
    cpu.stop_why = why;
    std::fprintf(stderr, "[sync-call] ⛔ %s\n", why);
}

}  // namespace

// 接缝探针：只有 ON 生成物把它定义成 1。
extern "C" LIFT_SYNC_STUB_WEAK std::int32_t lift_call_guest_sync_present(void) { return 0; }

// 同步调用原语：ON 生成物的强定义覆盖本弱 stub（见文件头）。
extern "C" LIFT_SYNC_STUB_WEAK lift::proto::GuestOut lift_call_guest_sync(
    void* host, void* mem, std::uint32_t callee, std::uint32_t ret_sentinel, std::uint32_t argc,
    const std::uint32_t* args) {
    (void)mem;
    (void)ret_sentinel;
    (void)args;
    // 与 `lift_abi.h` 的 `GuestOut` 同一份布局（两侧都断言，防漂移）。
    static_assert(sizeof(lift::proto::GuestOut) == 80, "GuestOut 必须 80 B");
    lift::proto::GuestOut out{};
    out.status = 1u;  // STOP：调用方按 Stop 上行
    out.next = callee;
    if (host != nullptr) {
        auto& h = *static_cast<lift::proto::HostCtx*>(host);
        if (h.cpu != nullptr) {
            static thread_local char why[160];
            std::snprintf(why, sizeof(why),
                          "本构建没有 `@lift_call_guest_sync`（OFF / 没有 D-ABI 生成物）；"
                          "同步回调不可用 ⇒ 响亮停（EA %08X）",
                          callee);
            syncStubStop(*h.cpu, why);
        }
    }
    return out;
}
