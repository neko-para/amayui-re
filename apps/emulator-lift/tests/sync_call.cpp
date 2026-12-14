// emulator-lift · S4b / ⑤-1 + ④：宿主 → guest **同步调用**的 status 3 协议 + `cs_lost` 文案分档
//
// 真源：设计 `docs/03-emulator/aot-function-abi-design.md` §13.3.4（同步调用 / 异常族上行 /
// 退役前提）· 裁决 `.tmp/v13-s4b/plan.md` 的 ⑤-1（**延后 pop**）与 ④（只做文案分档）·
// 实现 `src/aot/lift_abi.cpp`（`proto::callGuestSync` / `lift_proto_sync_not_dabi` /
// `lift_proto_sync_lost`）· `src/core/guest_call.{h,cpp}`（`retainSyncFrameForSeh` 等）·
// 发射器 `src/gen/lift_gen_emit.cpp`（`cs_seh_cur` / `cs_lost_*`）· 接线 `AotHost::pumpSyntheticEas`。
//
// ★ 判据（红了意味着什么）：
//   ① `sync-call/seh-escape-keeps-boundary`：status 3 逃出同步调用时，帧登记与哨兵边界槽**必须
//      还在**（`depth()==1`、`innermostBoundary` 仍是哨兵槽、`sehBoundaryOf == Found`、
//      `cpu.stop_why == nullptr`）。红了 = `pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据看不到
//      边界 ⇒ 展开会静默跨过宿主调用点（设计 §13.3.4 的 P0-4 正是防这个）。
//      同时钉住"status 3 时 9 槽 = canonical（含 ESP）"（shim 只改 eip，⛔ 不弹参）。
//   ② `sync-call/normal-pops` / `sync-call/stop-maps`：其它 status 的映射 + "当场注销"行为不变。
//   ③ `sync-call/bad-status-is-loud`：闭集合之外的 status 必须响亮停（⛔ 不猜语义）。
//   ④ `sync-call/lost-messages-differ`（④）：入口文案只讲入口（含"入口"、**不含**"HANDOFF"）；
//      HANDOFF 续接的三条成因文案各自不同、都点名"续接"与 EA 的十六进制、都不等于入口文案。
//      红了 = 两件事又被压回同一句话（复审 R6 点过的那条假消息）。
//
// ★ 测试面：本文件在**自己的 TU 里定义强符号** `lift_call_guest_sync` /
//   `lift_call_guest_sync_present`，覆盖 `src/aot/lift_sync_stub.cpp` 的弱符号（OFF 构建没有
//   生成物的接缝）。⇒ 只考 **C++ 侧协议**（映射 / 帧存活 / 边界登记 / 文案）。
//   ⛔ 测不到生成物的 `cs_seh_cur` / `cs_lost_*` 分支：那要 IR 级合成 PE 夹具（`.tmp/v13-s4b/plan.md`
//   的 Q4；本批只做生成物形状读数）。⛔ 不跑 exe、⛔ 不读游戏数据。
// ★ 顶层无条件注册 ⇒ **pure** 档（`BareFixture`：假 GuestMemory / X86 / ShimRegistry；零 AOT）。
#include <cstdint>
#include <cstdio>
#include <string>

#include "aot/lift_abi.h"
#include "aot/seh_boundary.h"
#include "check.h"
#include "core/guest_call.h"
#include "core/image.h"
#include "core/seh.h"
#include "fake_x86.h"

namespace {

namespace L = lift;
using lift_fixture::Bare;

constexpr std::uint32_t kCallee = 0x00401000u;
constexpr std::uint32_t kStubPage = 0x7FFE2000u;
constexpr std::uint32_t kShimSlots = 256u;

// ---------------------------------------------------------------------------------------
// 受控的 `%GuestOut`：**强符号**覆盖 `aot/lift_sync_stub.cpp` 的弱定义。
//   `f.status` / `f.next` / `f.regs` 由每个 case 在调用前铺好；`s_calls` 记被调次数。
// ---------------------------------------------------------------------------------------
struct FakeReply {
    std::uint32_t status = 0;
    std::uint32_t next = 0;
    std::uint32_t regs[9] = {};  // EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS
};
FakeReply s_reply;
std::uint32_t s_calls = 0;
std::uint32_t s_canonical_esp_seen = 0;

}  // namespace

extern "C" lift::proto::GuestOut lift_call_guest_sync(void* host, void* mem, std::uint32_t callee,
                                                      std::uint32_t ret_sentinel, std::uint32_t argc,
                                                      const std::uint32_t* args) {
    (void)mem;
    (void)callee;
    (void)ret_sentinel;
    (void)argc;
    (void)args;
    ++s_calls;
    if (host != nullptr) {
        // canonical 的 ESP（`GuestRegs.r[4]`）—— 判"入口同步真的跑了"，⛔ 不是从 cpu 伪读。
        const auto& h = *static_cast<lift::proto::HostCtx*>(host);
        s_canonical_esp_seen = h.state.r.r[4];
    }
    lift::proto::GuestOut out{};
    out.status = s_reply.status;
    out.next = s_reply.next;
    for (int s = 0; s < 9; ++s) out.r[s] = s_reply.regs[s];
    return out;
}

extern "C" std::int32_t lift_call_guest_sync_present(void) { return 1; }

namespace {

// =====================================================================================
// 夹具：`BareFixture` + `initGuestCalls()` + 桩页发号（照 `tests/proto_dabi.cpp` 的 setupImports 形状）
// =====================================================================================
struct SyncFixture {
    Bare m;
    std::uint32_t sentinel = 0;
    bool ok = false;
    std::string err;
};

bool setupSync(SyncFixture& f) {
    if (!f.m.ok) {
        f.err = f.m.err;
        return false;
    }
    f.m.initGuestCalls();
    // 桩页：`bind` 只发号（本用例不需要导入表）⇒ `guestSyncSentinel` 有槽可发；
    //   ⛔ 不写字面量哨兵（AGENTS.md §12.8 第 2 条）。
    L::PeImage img;
    img.image_base = 0x00400000u;
    if (!f.m.shims.bind(f.m.mem, img, kStubPage, kShimSlots, &f.err)) return false;
    const char* why = nullptr;
    f.sentinel = L::proto::guestSyncSentinel(f.m.cpu, &why);
    if (f.sentinel == 0) {
        f.err = why != nullptr ? why : "guestSyncSentinel 没有发号";
        return false;
    }
    // 入口的 canonical ESP = `stack_top - 4`；`argc == 0` ⇒ 边界槽 = `stack_top - 8`。
    f.m.cpu.esp() = f.m.layout.stack_top - 4u;
    return true;
}

// 一次调用前的公共铺场：清停因 / 计数 / 回包 + **恢复入口 ESP**。
//   ⚠ 必须恢复：每次调用都会把 `%GuestOut` 的 9 槽（含 ESP）回写 `cpu`，所以上一轮的
//   返回值会成为这一轮的入口 esp（忘了这一步，第 2 次调用会因为 `cpu.esp() < need` 提前返回）。
void arm(Bare& m, std::uint32_t status, std::uint32_t next) {
    s_reply = FakeReply{};
    s_reply.status = status;
    s_reply.next = next;
    s_calls = 0;
    s_canonical_esp_seen = 0;
    m.cpu.esp() = m.layout.stack_top - 4u;
    s_reply.regs[4] = m.layout.stack_top - 4u;  // status 0/1 的回写之一就是这个入口值
    m.cpu.stop_why = nullptr;
    m.cpu.stop_kind = lift::HostStopKind::None;
    m.cpu.running = true;
}

// =====================================================================================
// ① status 3（SEH-PENDING）逃出 ⇒ 边界**必须还在**（⑤-1 的核心判据）
// =====================================================================================
void caseSehEscapeKeepsBoundary() {
    lift_test::g_current_case = "sync-call/seh-escape-keeps-boundary";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;

    const std::uint32_t slot = f.m.layout.stack_top - 8u;
    // status 3 + next = 派发哨兵；9 槽 = canonical（ESP 槽 = 压完参数后的边界槽）。
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[0] = 0x5A5A5A5Au;
    s_reply.regs[4] = slot;

    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-call/seh", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s_calls), 1);  // 强符号真的被调到了
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_U32(r.next, L::kSehDispatchEa);
    // ⛔ 停：SEH-PENDING 不是停机（调用点必须立即交给泵）。
    LIFT_CHECK(f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_why == nullptr);
    LIFT_CHECK(f.m.cpu.stop_kind == L::HostStopKind::None);
    // 9 槽（含 ESP）已回写 cpu：shim 只改 eip，⛔ 不弹参。
    LIFT_CHECK_EQ_U32(f.m.cpu.r[0], 0x5A5A5A5Au);
    LIFT_CHECK_EQ_U32(f.m.cpu.esp(), slot);
    LIFT_CHECK_EQ_U32(s_canonical_esp_seen, f.m.layout.stack_top - 4u);

    // ★ 本用例的核心：帧登记**没有**被注销，边界槽仍是登记的那个哨兵。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.m.guest_calls_.innermostBoundary(&got), slot);
    LIFT_CHECK_EQ_U32(got, f.sentinel);
    LIFT_CHECK_MEM_U32(f.m.mem, slot, f.sentinel);
    std::uint32_t boundary = 0;
    std::uint32_t expect = 0;
    LIFT_CHECK(L::aot::sehBoundaryOf(f.m.mem, f.m.guest_calls_, f.m.layout.stack_top, &boundary,
                                     &expect) == L::aot::SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, slot);
    LIFT_CHECK_EQ_U32(expect, f.sentinel);

    // SEH 派发收口后注销（`AotHost::pumpSyntheticEas` 的那一步）：⛔ 不弹参 / 不再留帧。
    std::string err;
    LIFT_CHECK(f.m.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.m.guest_calls_.active());
    LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehFrame());
    // 再弹一次 ⇒ ⛔ 不静默成功（空栈是错误，不是"没事"）。
    err.clear();
    LIFT_CHECK(!f.m.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(!err.empty());

    // 空栈上 retain 也必须响亮失败（③ 的同一条纪律：RelWithDebInfo 里没有 assert 可依赖）。
    err.clear();
    LIFT_CHECK(!f.m.guest_calls_.retainSyncFrameForSeh(&err));
    LIFT_CHECK(!err.empty());
}

// =====================================================================================
// ② status 0：Normal + **当场注销**（本批不改正常路径）
// =====================================================================================
void caseNormalPops() {
    lift_test::g_current_case = "sync-call/normal-pops";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;

    const std::uint32_t slot = f.m.layout.stack_top - 8u;
    arm(f.m, 0u, 0u);
    s_reply.regs[0] = 0x12345678u;
    s_reply.regs[4] = f.m.layout.stack_top - 4u;  // status 0 的 ESP = 入口值
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-call/normal", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s_calls), 1);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Normal);
    LIFT_CHECK_EQ_U32(r.eax, 0x12345678u);
    LIFT_CHECK_EQ_U32(f.m.cpu.r[0], 0x12345678u);
    LIFT_CHECK_EQ_U32(f.m.cpu.esp(), f.m.layout.stack_top - 4u);
    LIFT_CHECK(f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_why == nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehFrame());
}

// =====================================================================================
// ③ 非 0 status 的映射：Stop / HANDOFF（Redirect）/ BAIL —— 且**都当场注销**
// =====================================================================================
void caseStopMaps() {
    lift_test::g_current_case = "sync-call/stop-maps";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;

    // status 1 = STOP
    arm(f.m, 1u, 0u);
    L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-call/stop", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Stop);
    LIFT_CHECK_EQ_U32(r.next, 0u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);

    // 0x40000000 = HANDOFF ⇒ Redirect，next 原样上行（`::kProtoHandoff` = 全局常量，见 lift_abi.h）
    arm(f.m, ::kProtoHandoff, 0x00401234u);
    r = L::proto::callGuestSync(f.m.cpu, "sync-call/redirect", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Redirect);
    LIFT_CHECK_EQ_U32(r.next, 0x00401234u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);

    // 0x80000000|EA = BAIL ⇒ next = 弹出的 ret 目标
    arm(f.m, 0x80000003u, 0u);
    r = L::proto::callGuestSync(f.m.cpu, "sync-call/bail", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Bail);
    LIFT_CHECK_EQ_U32(r.next, 3u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
}

// =====================================================================================
// ④ 闭集合之外的 status ⇒ 响亮停（⛔ 不猜语义），且帧仍按非 3 的规矩注销
// =====================================================================================
void caseBadStatusIsLoud() {
    lift_test::g_current_case = "sync-call/bad-status-is-loud";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;

    arm(f.m, 2u, 0u);
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-call/bad", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_why != nullptr);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("闭集合之外") != std::string::npos);
    LIFT_CHECK(why.find("00000002") != std::string::npos);  // 点名那个 status
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehFrame());
}

// =====================================================================================
// ⑤ ④ 的文案分档：入口（只讲入口）vs HANDOFF 续接（三条成因，各自不同）
// =====================================================================================
void caseLostMessagesDiffer() {
    lift_test::g_current_case = "sync-call/lost-messages-differ";
    Bare m;
    LIFT_CHECK(m.ok);
    if (!m.ok) return;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&m.cpu));
    LIFT_CHECK(h != nullptr);
    if (h == nullptr) return;

    const std::uint32_t ea = 0x0040ABCDu;
    char hex[16] = {};
    std::snprintf(hex, sizeof(hex), "%08X", ea);

    // ---- 入口不可派发：只讲入口，⛔ 不许再出现 "HANDOFF 续接 miss" 那半句 ----
    m.cpu.stop_why = nullptr;
    m.cpu.stop_kind = L::HostStopKind::None;
    m.cpu.running = true;
    L::lift_proto_sync_not_dabi(h, ea);
    LIFT_CHECK(m.cpu.stop_why != nullptr);
    LIFT_CHECK(!m.cpu.running);
    LIFT_CHECK(m.cpu.stop_kind == L::HostStopKind::Trap);
    const std::string entry_why = m.cpu.stop_why != nullptr ? m.cpu.stop_why : "";
    LIFT_CHECK(entry_why.find("入口") != std::string::npos);
    LIFT_CHECK(entry_why.find("HANDOFF") == std::string::npos);
    LIFT_CHECK(entry_why.find(hex) != std::string::npos);

    // ---- HANDOFF 续接失败：三条成因三条文案，每条点名"续接"与 EA ----
    std::string lost[3];
    for (std::uint32_t cause = 0; cause < 3u; ++cause) {
        m.cpu.stop_why = nullptr;
        m.cpu.stop_kind = L::HostStopKind::None;
        m.cpu.running = true;
        L::lift_proto_sync_lost(h, ea, cause);
        LIFT_CHECK(m.cpu.stop_why != nullptr);
        LIFT_CHECK(!m.cpu.running);
        LIFT_CHECK(m.cpu.stop_kind == L::HostStopKind::Trap);
        lost[cause] = m.cpu.stop_why != nullptr ? m.cpu.stop_why : "";
        LIFT_CHECK(lost[cause].find("续接") != std::string::npos);
        LIFT_CHECK(lost[cause].find(hex) != std::string::npos);
        // ★ ④ 的全部意义：入口与续接是**两件事** ⇒ 文案必须不同。
        LIFT_CHECK(lost[cause] != entry_why);
    }
    LIFT_CHECK(lost[0] != lost[1]);  // 64 步预算 vs 派发表 miss
    LIFT_CHECK(lost[1] != lost[2]);  // 派发表 miss vs 其它负数
    LIFT_CHECK(lost[0] != lost[2]);
}

}  // namespace

int main() {
    // ★ 接缝必须真的在：OFF 构建的弱 stub 会让 `callGuestSync` 提前返回 `Unavailable`。
    //   若这一条红 ⇒ 本 TU 的强符号没有覆盖弱 stub（⛔ 不要改产品逻辑绕过，停下报告）。
    lift_test::g_current_case = "sync-call/strong-seam-present";
    LIFT_CHECK(L::proto::guestSyncAvailable());
    if (!L::proto::guestSyncAvailable()) return lift_test::finish("lift-sync-call");

    caseSehEscapeKeepsBoundary();
    caseNormalPops();
    caseStopMaps();
    caseBadStatusIsLoud();
    caseLostMessagesDiffer();
    return lift_test::finish("lift-sync-call");
}
