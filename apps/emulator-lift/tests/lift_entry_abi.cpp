// emulator-lift · C1 目标入口模型的 runtime ABI 夹具 `lift-entry-abi`
//
// ★ 判据（红了意味着什么）：
//   ① `lift_call_guest` 状态契约（M2/M4）：`next == ret_ea` ⇒ status 0；`next == kSehDispatchEa`
//      （正数哨兵）⇒ HANDOFF + next；负 next ⇒ HANDOFF + next；其它正数且 != ret ⇒ BAIL|next；
//   ② `lift_entry_miss` 点名 target EA + kind、`stop_kind = Trap`、返回 {1,target}；
//   ③ D→U→D 多层 BAIL：内层 `lift_call_guest` 返回 BAIL|祖先 resume，外层按调用点 ret 匹配/上抛；
//   ④ `lift_proto_sync_not_dabi`（`@lift_call_guest_sync` kind1/非 D 入口）点名 callee EA；
//   ⑤ 9 槽在多层调用里随 canonical / GuestOut 传递。
// ★ U→D `@lift_d_` 的**符号接线**（U 体调 D host entry）在 IR 形状夹具 `lift-entry-model` 里断言；
//   本夹具链接 `amayui-runtime`（不含生成 IR），只测 runtime ABI 语义。
// ★ 顶层无条件注册 ⇒ pure 档（fake LiftFn / 最小 HostCtx；零 AOT / 零资产）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "aot/lift_abi.h"
#include "check.h"
#include "core/seh.h"
#include "core/x86.h"
#include "fake_x86.h"

namespace {

namespace L = lift;

std::uint32_t g_d_ret = 0;
std::uint32_t g_d_marker = 0;
std::uint32_t g_inner_ret = 0;
std::uint32_t g_inner_status = 0;
std::uint32_t g_inner_next = 0;
L::proto::HostCtx* g_h = nullptr;
void* g_mem = nullptr;

std::uint32_t fakeD(void* cpu_ptr, std::uint8_t*, std::uint32_t) {
    L::X86& cpu = *static_cast<L::X86*>(cpu_ptr);
    cpu.r[0] = g_d_marker;  // 9 槽 live-out 标记
    return g_d_ret;
}

std::uint32_t fakeU(void* cpu_ptr, std::uint8_t*, std::uint32_t target) {
    (void)cpu_ptr;
    (void)target;
    // U 体调 D root（D→U→D 的内层）：inner ret 是 U 内调用点；fakeD 返回祖先 resume。
    const L::proto::GuestOut inner =
        L::proto::lift_call_guest(g_h, g_mem, &fakeD, 0x00405000u, g_inner_ret);
    g_inner_status = inner.status;
    g_inner_next = inner.next;
    // 旧 U ABI 的 i32 返回：把内层 next 原样上抛。
    return inner.next;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-entry-abi/setup";
    lift_fixture::Bare m;
    LIFT_CHECK(m.ok);
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    constexpr std::uint32_t kTarget = 0x00401000u;
    constexpr std::uint32_t kRet = 0x00401456u;
    auto stopWhy = [&]() { return std::string(cpu.stop_why != nullptr ? cpu.stop_why : ""); };

    auto reset = [&]() {
        std::memset(&h->state, 0, sizeof(h->state));
        cpu.r[0] = 0x11111111u;
        cpu.running = true;
        cpu.stop_why = nullptr;
    };

    auto runGuest = [&](std::uint32_t next, const char* name) {
        g_current_case = name;
        reset();
        const std::uint32_t s0 = h->state.r.r[0];
        const std::uint32_t s4 = h->state.r.r[4];
        const std::uint32_t s8 = h->state.r.eflags;
        auto fn = [](void*, std::uint8_t*, std::uint32_t) -> std::uint32_t { return g_d_ret; };
        g_d_ret = next;
        const L::proto::GuestOut out =
            L::proto::lift_call_guest(h, m.mem.host(0), fn, kTarget, kRet);
        LIFT_CHECK_EQ_U32(out.next, next);
        LIFT_CHECK_EQ_U32(out.r[0], s0);
        LIFT_CHECK_EQ_U32(out.r[4], s4);
        LIFT_CHECK_EQ_U32(out.r[8], s8);
        return out;
    };

    // ① next == ret ⇒ status 0（正常返回）。
    {
        const L::proto::GuestOut out = runGuest(kRet, "lift-entry-abi/call-guest-ret");
        LIFT_CHECK_EQ_U32(out.status, 0u);
        LIFT_CHECK_EQ_U32(out.next, kRet);
    }
    // ② 其它正数 next != ret ⇒ BAIL|next（⛔ 不再一律 HANDOFF）。
    {
        const std::uint32_t next = kRet + 8u;
        const L::proto::GuestOut out = runGuest(next, "lift-entry-abi/call-guest-bail-positive");
        LIFT_CHECK_EQ_U32(out.status, 0x80000000u | next);
        LIFT_CHECK_EQ_U32(out.next, next);
    }
    // ③ SEH 派发哨兵是正数 ⇒ 显式 HANDOFF（⛔ 不能落进 BAIL）。
    {
        const L::proto::GuestOut out =
            runGuest(L::kSehDispatchEa, "lift-entry-abi/call-guest-seh-sentinel");
        LIFT_CHECK_EQ_U32(out.status, kProtoHandoff);
        LIFT_CHECK_EQ_U32(out.next, L::kSehDispatchEa);
    }
    // ④ 负数 next（kLiftHalt / kProtoNotDispatched）⇒ HANDOFF + 原 next。
    {
        const L::proto::GuestOut out = runGuest(kLiftHalt, "lift-entry-abi/call-guest-halt");
        LIFT_CHECK_EQ_U32(out.status, kProtoHandoff);
        LIFT_CHECK_EQ_U32(out.next, kLiftHalt);
        const L::proto::GuestOut out2 = runGuest(kProtoNotDispatched,
                                                 "lift-entry-abi/call-guest-not-dispatched");
        LIFT_CHECK_EQ_U32(out2.status, kProtoHandoff);
        LIFT_CHECK_EQ_U32(out2.next, kProtoNotDispatched);
    }

    // ⑤ `lift_entry_miss` 点名 EA + kind、置 Trap、返回 {1,target}。
    {
        g_current_case = "lift-entry-abi/entry-miss-names-ea";
        reset();
        const std::uint32_t target = 0x00401337u;
        const L::proto::GuestRet r = L::lift_entry_miss(h, target, 3u);
        LIFT_CHECK_EQ_U32(r.status, 1u);
        LIFT_CHECK_EQ_U32(r.detail, target);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cpu.stop_kind),
                          static_cast<std::uint32_t>(L::HostStopKind::Trap));
        LIFT_CHECK(!cpu.running);
        LIFT_CHECK(stopWhy().find("00401337") != std::string::npos);
        LIFT_CHECK(stopWhy().find("kind=3") != std::string::npos);
        LIFT_CHECK(stopWhy().find("static external") != std::string::npos);
    }

    // ⑥ D→U→D 多层 BAIL：
    //   内层 D 返回祖先 resume；内层 `lift_call_guest` 返回 BAIL|祖先；外层 U 体把 next 上抛。
    //   外层调用点 ret == 祖先 ⇒ status 0（匹配原祖先 call 站点）；ret != 祖先 ⇒ BAIL 上抛。
    {
        constexpr std::uint32_t kAncestor = 0x00401500u;
        constexpr std::uint32_t kInnerRet = 0x004138A0u;
        g_h = h;
        g_mem = m.mem.host(0);
        g_inner_ret = kInnerRet;
        g_d_ret = kAncestor;
        g_d_marker = 0xCAFEBABEu;

        g_current_case = "lift-entry-abi/du-d-multilayer-bail-match";
        reset();
        h->state.r.r[0] = 0x00000001u;
        const L::proto::GuestOut outer =
            L::proto::lift_call_guest(h, m.mem.host(0), &fakeU, 0x0041389Bu, kAncestor);
        LIFT_CHECK_EQ_U32(g_inner_status, 0x80000000u | kAncestor);
        LIFT_CHECK_EQ_U32(g_inner_next, kAncestor);
        LIFT_CHECK_EQ_U32(outer.status, 0u);  // 外层把 BAIL 匹配到自己的 ret
        LIFT_CHECK_EQ_U32(outer.next, kAncestor);
        LIFT_CHECK_EQ_U32(outer.r[0], g_d_marker);  // 9 槽从内层传到外层

        g_current_case = "lift-entry-abi/du-d-multilayer-bail-propagate";
        reset();
        const std::uint32_t kOtherRet = 0x00401508u;
        const L::proto::GuestOut outer2 =
            L::proto::lift_call_guest(h, m.mem.host(0), &fakeU, 0x0041389Bu, kOtherRet);
        LIFT_CHECK_EQ_U32(outer2.status, 0x80000000u | kAncestor);  // 不匹配 ⇒ 上抛 BAIL|祖先
        LIFT_CHECK_EQ_U32(outer2.next, kAncestor);
        LIFT_CHECK_EQ_U32(outer2.r[0], g_d_marker);
    }

    // ⑦ `@lift_call_guest_sync` 的 kind1/非 D 入口拒绝面：runtime 文案点名 callee EA。
    {
        g_current_case = "lift-entry-abi/sync-not-dabi-names-ea";
        reset();
        const std::uint32_t callee = 0x004BA890u;
        L::lift_proto_sync_not_dabi(h, callee);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cpu.stop_kind),
                          static_cast<std::uint32_t>(L::HostStopKind::Trap));
        LIFT_CHECK(!cpu.running);
        LIFT_CHECK(stopWhy().find("004BA890") != std::string::npos);
        LIFT_CHECK(stopWhy().find("kind != 0") != std::string::npos);
    }

    return finish("lift-entry-abi");
}
