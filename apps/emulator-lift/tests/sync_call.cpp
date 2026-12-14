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
#include <cstring>
#include <initializer_list>
#include <string>

#include "aot/lift_abi.h"
#include "aot/seh_boundary.h"
#include "check.h"
#include "core/guest_call.h"
#include "core/image.h"
#include "core/seh.h"
#include "fake_x86.h"
#include "win32-obj/host_window.h"
#include "win32-shim/register.h"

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
// ★ S4b WndProc producer 用例：Normal 必须回显**本次 shim 入口**的 ESP（`callGuestSync` status 0
//   的契约是 9 槽 ESP = 入口值）；Stop 则必须把 `cpu.running` 置 false（否则 `invokePrepared`
//   把 `take_control=false` 归成 Normal）。这两个开关只影响新增用例。
bool s_echo_entry_esp = false;
bool s_stop_on_call = false;
std::uint32_t s_last_callee = 0;
std::uint32_t s_last_argc = 0;
std::uint32_t s_last_args[4] = {};

}  // namespace

extern "C" lift::proto::GuestOut lift_call_guest_sync(void* host, void* mem, std::uint32_t callee,
                                                      std::uint32_t ret_sentinel, std::uint32_t argc,
                                                      const std::uint32_t* args) {
    (void)mem;
    (void)ret_sentinel;
    ++s_calls;
    s_last_callee = callee;
    s_last_argc = argc;
    for (std::uint32_t i = 0; i < 4u; ++i) s_last_args[i] = (args != nullptr && i < argc) ? args[i] : 0u;
    if (host != nullptr) {
        // canonical 的 ESP（`GuestRegs.r[4]`）—— 判"入口同步真的跑了"，⛔ 不是从 cpu 伪读。
        auto& h = *static_cast<lift::proto::HostCtx*>(host);
        s_canonical_esp_seen = h.state.r.r[4];
        if (s_stop_on_call && h.cpu != nullptr) {
            h.cpu->running = false;
            h.cpu->stop_why = "fixture: sync-call/wndproc-stop";
            h.cpu->stop_kind = lift::HostStopKind::Trap;
        }
    }
    lift::proto::GuestOut out{};
    out.status = s_reply.status;
    out.next = s_reply.next;
    for (int s = 0; s < 9; ++s) out.r[s] = s_reply.regs[s];
    if (s_echo_entry_esp) out.r[4] = s_canonical_esp_seen;  // Normal = 入口 ESP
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
    s_echo_entry_esp = false;
    s_stop_on_call = false;
    s_last_callee = 0;
    s_last_argc = 0;
    std::memset(s_last_args, 0, sizeof(s_last_args));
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

// =====================================================================================
// ⑥ S4b：WndProc 生产者的 sync-if-available 接线（Normal 副作用 / Stop 不副作用 / 改道）
//    ★ 强 fake seam 的三个必要形状（复审 S4b §8.1）：
//      ① Normal 的 9 槽 ESP 必须回显**本次 shim 入口**（不是 arm() 的固定 stack_top-4）；
//      ② Stop 时 fake 必须把 `cpu.running` 置 false（否则 `take_control=false` 被归成 Normal）；
//      ③ 只有 Normal 才执行宿主续延（destroy / validateAll）；Stop / 改道不产生副作用。
// =====================================================================================
constexpr std::uint32_t kWndProcEa = 0x004B92F0u;
constexpr std::uint32_t kWndRetEa = 0x00401357u;

bool setupUser32(SyncFixture& f) {
    if (!setupSync(f)) return false;
    lift::registerUser32WindowShims(f.m.shims);
    return true;
}

void pushUser32Call(Bare& m, std::uint32_t entry_esp, std::uint32_t ret_ea,
                    std::initializer_list<std::uint32_t> args) {
    m.cpu.esp() = entry_esp;
    m.mem.wr32(entry_esp, ret_ea);
    std::uint32_t at = entry_esp + 4u;
    for (const std::uint32_t a : args) {
        m.mem.wr32(at, a);
        at += 4u;
    }
}

void beginFake(Bare& m, std::uint32_t entry_esp, std::uint32_t status, std::uint32_t next,
               bool stop) {
    s_reply = FakeReply{};
    s_reply.status = status;
    s_reply.next = next;
    s_calls = 0;
    s_canonical_esp_seen = 0;
    s_echo_entry_esp = true;
    s_stop_on_call = stop;
    s_last_callee = 0;
    s_last_argc = 0;
    std::memset(s_last_args, 0, sizeof(s_last_args));
    m.cpu.esp() = entry_esp;
    m.cpu.stop_why = nullptr;
    m.cpu.stop_kind = lift::HostStopKind::None;
    m.cpu.running = true;
}

std::uint32_t makeWndWindow(Bare& m, std::uint32_t style, int w, int h) {
    m.windows_.registerClass("SyncCallClass", kWndProcEa, 0);
    return m.windows_.createWindow("SyncCallClass", style, 0, 0, 0, w, h, 0);
}

// DestroyWindow：Normal 真的销毁窗口并返回 1；Stop 不销毁窗口；Redirect 不销毁、原样上行。
void caseWndProcDestroy() {
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    // ---- Normal ----
    {
        lift_test::g_current_case = "sync-call/wndproc-destroy-normal";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        LIFT_CHECK(hwnd != 0);
        const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(oc.next, kWndRetEa);
        LIFT_CHECK_EQ_U32(oc.cleanup, 8u);  // 4 + stdcall 1 参
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 1u);
        LIFT_CHECK_EQ_U32(f.m.cpu.eip, kWndRetEa);
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry + 8u);
        LIFT_CHECK_EQ_U32(s_canonical_esp_seen, entry);  // fake 入口 ESP = 本次 shim 入口
        LIFT_CHECK_EQ_U32(s_last_callee, kWndProcEa);
        LIFT_CHECK_EQ_U32(s_last_argc, 4u);
        LIFT_CHECK_EQ_U32(s_last_args[0], hwnd);
        LIFT_CHECK_EQ_U32(s_last_args[1], 0x0002u);  // WM_DESTROY
        LIFT_CHECK(f.m.windows_.find(hwnd) == nullptr);  // ★ Normal 的宿主副作用
    }
    // ---- Stop：不产生副作用 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-destroy-stop";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
        LIFT_CHECK_EQ_U32(oc.next, 0u);
        LIFT_CHECK_EQ_U32(oc.cleanup, 8u);
        LIFT_CHECK(!f.m.cpu.running);
        LIFT_CHECK(f.m.cpu.stop_why != nullptr);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu.eip, kWndRetEa);
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry + 8u);
        LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);  // ★ Stop：窗口仍在（⛔ 不执行续延）
    }
    // ---- Redirect：不产生副作用、take_control 上行、不弹参 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-destroy-redirect";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, ::kProtoHandoff, 0x00401234u, /*stop=*/false);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Redirect);
        LIFT_CHECK_EQ_U32(oc.next, 0x00401234u);
        LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu.eip, 0x00401234u);
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry);  // take_control ⇒ 不弹参
        LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);
        LIFT_CHECK(f.m.cpu.running);
    }
    // ---- Seh：status 3 ⇒ Seh + kSehDispatchEa、不销毁、sync 帧被 retain、take_control ----
    {
        lift_test::g_current_case = "sync-call/wndproc-destroy-seh";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 3u, L::kSehDispatchEa, /*stop=*/false);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Seh);
        LIFT_CHECK_EQ_U32(oc.next, L::kSehDispatchEa);
        LIFT_CHECK_EQ_U32(oc.cleanup, 0u);  // take_control ⇒ 不弹参
        LIFT_CHECK_EQ_U32(f.m.cpu.eip, L::kSehDispatchEa);
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry);
        LIFT_CHECK(f.m.cpu.running);
        LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);  // ⛔ 不执行 Normal 续延
        LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
        std::string err;
        LIFT_CHECK(f.m.guest_calls_.popRetainedSehFrame(&err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehFrame());
    }
    // ---- Bail：status 0x80000003 ⇒ 出口归 Redirect/next=3、不弹参、不销毁 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-destroy-bail";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 0x80000003u, 0u, /*stop=*/false);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Redirect);
        LIFT_CHECK_EQ_U32(oc.next, 3u);
        LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
        LIFT_CHECK_EQ_U32(f.m.cpu.eip, 3u);
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry);  // take_control ⇒ 不弹参
        LIFT_CHECK(f.m.cpu.running);
        LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);
    }
}

// ShowWindow：Normal 结果 = 回调前 old（忽略回调 EAX）；Stop 不写结果（visible 已按旧语义先改）。
void caseWndProcShow() {
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    // ---- Normal old=false：结果 0（忽略回调 EAX=0x1234）----
    {
        lift_test::g_current_case = "sync-call/wndproc-show-normal-old0";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "ShowWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd, 1u});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        s_reply.regs[0] = 0x1234u;  // 回调 EAX 必须被忽略
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(oc.cleanup, 12u);  // 4 + stdcall 2 参
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);  // old=false
        LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry + 12u);
        LIFT_CHECK_EQ_U32(s_last_callee, kWndProcEa);
        LIFT_CHECK_EQ_U32(s_last_argc, 4u);
        LIFT_CHECK_EQ_U32(s_last_args[0], hwnd);
        LIFT_CHECK_EQ_U32(s_last_args[1], 0x0005u);  // WM_SIZE
        LIFT_CHECK_EQ_U32(s_last_args[2], 0u);
        LIFT_CHECK_EQ_U32(s_last_args[3], (80u << 16) | 100u);  // client_h:client_w
        const lift::HostWindow* w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && w->visible);  // 回调前已写 visible（既有语义）
    }
    // ---- Normal old=true：结果 1（忽略回调 EAX=0x1234）----
    {
        lift_test::g_current_case = "sync-call/wndproc-show-normal-old1";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0x10000000u, 100, 80);  // WS_VISIBLE
        const lift::ShimDef* def = f.m.shims.find("user32", "ShowWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd, 1u});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        s_reply.regs[0] = 0x1234u;
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 1u);  // old=true
    }
    // ---- Stop：不写 old 结果（结果 0），窗口仍有（visible 按旧语义已改）----
    {
        lift_test::g_current_case = "sync-call/wndproc-show-stop";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "ShowWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd, 1u});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);  // ⛔ 不是 old?1:0
        LIFT_CHECK(!f.m.cpu.running);
        LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);
        const lift::HostWindow* w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && w->visible);
    }
}

// CreateWindowExA：Normal 下回调 0xFFFFFFFF ⇒ 销毁窗口且结果 0；否则结果 hwnd。
void caseWndProcCreate() {
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    // ---- Normal：回调 0xFFFFFFFF ⇒ destroyWindow + 结果 0 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-create-normal-minus1";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t cls_ea = f.m.cstr("SyncCallCreateCls");
        const std::uint32_t title_ea = f.m.cstr("t");
        f.m.windows_.registerClass("SyncCallCreateCls", kWndProcEa, 0);
        const lift::ShimDef* def = f.m.shims.find("user32", "CreateWindowExA");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa,
                       {0u, cls_ea, title_ea, 0u, 0u, 0u, 100u, 80u, 0u, 0u, 0u, 0u});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        s_reply.regs[0] = 0xFFFFFFFFu;
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(oc.cleanup, 52u);  // 4 + stdcall 12 参
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);
        LIFT_CHECK_EQ_U32(s_last_callee, kWndProcEa);
        LIFT_CHECK_EQ_U32(s_last_argc, 4u);
        LIFT_CHECK_EQ_U32(s_last_args[0], lift::WindowManager::kFirstWindow);
        LIFT_CHECK_EQ_U32(s_last_args[1], 0x0001u);  // WM_CREATE
        LIFT_CHECK(f.m.windows_.find(lift::WindowManager::kFirstWindow) == nullptr);
    }
    // ---- Normal：回调非 -1 ⇒ 结果 hwnd，窗口保留 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-create-normal-ok";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t cls_ea = f.m.cstr("SyncCallCreateCls");
        const std::uint32_t title_ea = f.m.cstr("t");
        f.m.windows_.registerClass("SyncCallCreateCls", kWndProcEa, 0);
        const lift::ShimDef* def = f.m.shims.find("user32", "CreateWindowExA");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa,
                       {0u, cls_ea, title_ea, 0u, 0u, 0u, 100u, 80u, 0u, 0u, 0u, 0u});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        s_reply.regs[0] = 0x1234u;
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), lift::WindowManager::kFirstWindow);
        LIFT_CHECK(f.m.windows_.find(lift::WindowManager::kFirstWindow) != nullptr);
    }
    // ---- Stop：不销毁窗口、结果 0 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-create-stop";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t cls_ea = f.m.cstr("SyncCallCreateCls");
        const std::uint32_t title_ea = f.m.cstr("t");
        f.m.windows_.registerClass("SyncCallCreateCls", kWndProcEa, 0);
        const lift::ShimDef* def = f.m.shims.find("user32", "CreateWindowExA");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa,
                       {0u, cls_ea, title_ea, 0u, 0u, 0u, 100u, 80u, 0u, 0u, 0u, 0u});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);
        LIFT_CHECK(!f.m.cpu.running);
        LIFT_CHECK(f.m.windows_.find(lift::WindowManager::kFirstWindow) != nullptr);
    }
}

// UpdateWindow：只有 Normal 才 validateAll；!dirty / proc==0 不回调；Stop 不 validate。
void caseWndProcUpdate() {
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    // ---- Normal：dirty ⇒ validateAll + 结果 1 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-update-normal";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        lift::HostWindow* w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr);
        if (w == nullptr) return;
        f.m.windows_.invalidateRect(*w, nullptr);
        LIFT_CHECK(w->dirty);
        const lift::ShimDef* def = f.m.shims.find("user32", "UpdateWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK_EQ_U32(oc.cleanup, 8u);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 1u);
        LIFT_CHECK_EQ_U32(s_last_callee, kWndProcEa);
        LIFT_CHECK_EQ_U32(s_last_args[0], hwnd);
        LIFT_CHECK_EQ_U32(s_last_args[1], 0x000Fu);  // WM_PAINT
        w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && !w->dirty);  // ★ Normal 的 host validateAll
    }
    // ---- Stop：不 validate ----
    {
        lift_test::g_current_case = "sync-call/wndproc-update-stop";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        lift::HostWindow* w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr);
        if (w == nullptr) return;
        f.m.windows_.invalidateRect(*w, nullptr);
        LIFT_CHECK(w->dirty);
        const lift::ShimDef* def = f.m.shims.find("user32", "UpdateWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);
        w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && w->dirty);  // ★ Stop：无效区未被清
    }
    // ---- !dirty 短路：不发回调（fake 若被调会 Stop）----
    {
        lift_test::g_current_case = "sync-call/wndproc-update-clean-short";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
        const lift::ShimDef* def = f.m.shims.find("user32", "UpdateWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK(f.m.cpu.running);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 1u);
        LIFT_CHECK_EQ_U32(s_canonical_esp_seen, 0u);  // 没进 fake seam
    }
    // ---- proc==0 短路：直接 validateAll + 结果 1，不发回调 ----
    {
        lift_test::g_current_case = "sync-call/wndproc-update-noproc-short";
        SyncFixture f;
        LIFT_CHECK(f.m.ok);
        if (!f.m.ok) return;
        LIFT_CHECK(setupUser32(f));
        if (f.sentinel == 0) return;
        const std::uint32_t hwnd =
            f.m.windows_.createWindow("NoSuchClass", 0, 0, 0, 0, 100, 80, 0);
        lift::HostWindow* w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && w->proc == 0);
        if (w == nullptr) return;
        f.m.windows_.invalidateRect(*w, nullptr);
        const lift::ShimDef* def = f.m.shims.find("user32", "UpdateWindow");
        LIFT_CHECK(def != nullptr);
        if (def == nullptr) return;
        pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
        beginFake(f.m, entry, 1u, 0u, /*stop=*/true);
        const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
        LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
        LIFT_CHECK(f.m.cpu.running);
        LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 1u);
        LIFT_CHECK_EQ_U32(s_canonical_esp_seen, 0u);
        w = f.m.windows_.find(hwnd);
        LIFT_CHECK(w != nullptr && !w->dirty);
    }
}

// SendMessageA：Normal 结果 = 回调 EAX。
void caseWndProcSend() {
    lift_test::g_current_case = "sync-call/wndproc-send-normal";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupUser32(f));
    if (f.sentinel == 0) return;
    const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
    const lift::ShimDef* def = f.m.shims.find("user32", "SendMessageA");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    pushUser32Call(f.m, entry, kWndRetEa, {hwnd, 0x0400u, 7u, 0u});
    beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
    s_reply.regs[0] = 0xA5A5A5A5u;
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
    LIFT_CHECK_EQ_U32(oc.cleanup, 20u);  // 4 + stdcall 4 参
    LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0xA5A5A5A5u);
    LIFT_CHECK_EQ_U32(s_last_callee, kWndProcEa);
    LIFT_CHECK_EQ_U32(s_last_args[0], hwnd);
    LIFT_CHECK_EQ_U32(s_last_args[1], 0x0400u);
    LIFT_CHECK_EQ_U32(s_last_args[2], 7u);
    LIFT_CHECK_EQ_U32(s_last_args[3], 0u);
}

// 复审 S4b-①：取得哨兵后 `Unavailable`（这里 `cpu.calls == nullptr`）⇒ 响亮停，⛔ 不回旧路。
void caseWndProcUnavailableIsLoud() {
    lift_test::g_current_case = "sync-call/wndproc-post-sentinel-unavailable-loud";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - 0x100u;
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupUser32(f));
    if (f.sentinel == 0) return;
    const std::uint32_t hwnd = makeWndWindow(f.m, 0, 100, 80);
    const lift::ShimDef* def = f.m.shims.find("user32", "DestroyWindow");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    pushUser32Call(f.m, entry, kWndRetEa, {hwnd});
    beginFake(f.m, entry, 0u, kWndRetEa, /*stop=*/false);
    f.m.cpu.calls = nullptr;  // 运行期前置失败：同步帧登记做不了 ⇒ callGuestSync 返回 Unavailable
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);  // 不是旧路 Normal / Redirect
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    LIFT_CHECK(f.m.cpu.stop_why != nullptr);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("Unavailable") != std::string::npos);
    LIFT_CHECK(why.find("DestroyWindow/WM_DESTROY") != std::string::npos);
    LIFT_CHECK_EQ_U32(f.m.cpu.eax(), 0u);
    LIFT_CHECK_EQ_U32(f.m.cpu.eip, kWndRetEa);
    LIFT_CHECK_EQ_U32(f.m.cpu.esp(), entry + 8u);
    LIFT_CHECK_EQ_U32(s_canonical_esp_seen, 0u);  // 没进 fake seam
    LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);  // ⛔ 没执行旧路 / 副作用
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
    caseWndProcDestroy();
    caseWndProcShow();
    caseWndProcCreate();
    caseWndProcUpdate();
    caseWndProcSend();
    caseWndProcUnavailableIsLoud();
    return lift_test::finish("lift-sync-call");
}
