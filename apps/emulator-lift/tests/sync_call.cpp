// emulator-lift · S4b / ⑤-1 + ④：宿主 → guest **同步调用**的 status 3 协议 + `cs_lost` 文案分档
//
// 真源：设计 `docs/03-emulator/aot-function-abi-design.md` §13.3.4（同步调用 / 异常族上行 /
// 退役前提）· 裁决 `.tmp/v13-s4b/plan.md` 的 ⑤-1（**延后 pop**）与 ④（只做文案分档）·
// 实现 `src/aot/lift_abi.cpp`（`proto::callGuestSync` / `lift_proto_sync_not_dabi` /
// `lift_proto_sync_lost`）· `src/core/guest_call.{h,cpp}`（`retainSyncFramesForSeh` 等）·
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
//   ⑤ `sync-call/font-enum-*`（U2）：`EnumFontFamiliesExA` 生产者的宿主同步循环——多回调共享
//      lf/tm、回调 EAX=0 是 API 正常返回 0、API 返回值 = 最后一次回调 EAX、Normal 才 free、
//      `Stop`/取得哨兵后的 `Unavailable` 不继续且不落回旧路。
//   ⑥ `sync-seh/*`（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）：按 depth 整链保留（嵌套）/ handler
//      ContinueExecution 后回哨兵命名停 / 第二次 episode 边界存活 / WndProc 不执行 Normal 副作用 /
//      PostSehPending / EspMismatch / 无保留帧仍 generic / `popSyncFrame` 拒弹 retained 顶帧。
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
#include <vector>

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
// ★ U2 font producer 用例：按调用序号返回 EAX（每次不同；到达 `s_seq_stop_at` 时返回 0），
//   并记录最后一次实际返回的 EAX。默认关闭 ⇒ 既有 WndProc 用例逐字不变。
bool s_seq_eax = false;
std::uint32_t s_seq_stop_at = 0;
std::uint32_t s_last_fake_eax = 0;
std::uint32_t s_first_args[4] = {};  // 第一次调用收到的参数（证明多轮回调的共享缓冲地址稳定）
// ★ sync-SEH 嵌套用例：外层（第 1 次）`lift_call_guest_sync` 里重入一次 `callGuestSync`，
//   模拟"外层 sync 回调里又发起内层 sync 调用"；两层都回 status 3。默认关闭。
bool s_nested_reenter = false;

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
    if (s_calls == 1u) {
        for (std::uint32_t i = 0; i < 4u; ++i) s_first_args[i] = s_last_args[i];
    }
    if (host != nullptr) {
        // canonical 的 ESP（`GuestRegs.r[4]`）—— 判"入口同步真的跑了"，⛔ 不是从 cpu 伪读。
        auto& h = *static_cast<lift::proto::HostCtx*>(host);
        s_canonical_esp_seen = h.state.r.r[4];
        if (s_stop_on_call && h.cpu != nullptr) {
            h.cpu->running = false;
            h.cpu->stop_why = "fixture: sync-call/wndproc-stop";
            h.cpu->stop_kind = lift::HostStopKind::Trap;
        }
        // ★ sync-SEH 嵌套：外层（第 1 次）重入一次内层 `callGuestSync`。先模拟外层 thunk 已把
        //   参数 + 哨兵压在更低的栈上（内层入口 ESP 比外层低 4*(argc+1)），两层都回 status 3。
        if (s_nested_reenter && s_calls == 1u && h.cpu != nullptr) {
            const std::uint32_t outer_entry = h.state.r.r[4];
            h.cpu->esp() = outer_entry - 4u * (argc + 1u);
            (void)lift::proto::callGuestSync(*h.cpu, "sync-seh/inner", callee, ret_sentinel, nullptr, 0);
        }
    }
    lift::proto::GuestOut out{};
    out.status = s_reply.status;
    out.next = s_reply.next;
    for (int s = 0; s < 9; ++s) out.r[s] = s_reply.regs[s];
    if (s_seq_eax) {
        // 每次不同的非 0 EAX（`0x100 + 调用序号`）；到 `s_seq_stop_at`（非 0）时改成 0 = 停止枚举。
        const std::uint32_t eax =
            (s_seq_stop_at != 0u && s_calls >= s_seq_stop_at) ? 0u : (0x100u + s_calls);
        out.r[0] = eax;
        s_last_fake_eax = eax;
    }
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
    s_seq_eax = false;
    s_seq_stop_at = 0;
    s_last_fake_eax = 0;
    s_nested_reenter = false;
    s_last_callee = 0;
    s_last_argc = 0;
    std::memset(s_last_args, 0, sizeof(s_last_args));
    std::memset(s_first_args, 0, sizeof(s_first_args));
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

    // 哨兵派发 / run reset 时整链注销（这里手工调模拟停止）：⛔ 不弹参 / 不再留帧。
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
    LIFT_CHECK(!f.m.guest_calls_.retainSyncFramesForSeh(1u, &err));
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

// 通用铺栈（名字沿用首个调用方；任何 stdcall shim 的入口栈布局都同形）。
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
    s_seq_eax = false;
    s_seq_stop_at = 0;
    s_last_fake_eax = 0;
    s_nested_reenter = false;
    s_last_callee = 0;
    s_last_argc = 0;
    std::memset(s_last_args, 0, sizeof(s_last_args));
    std::memset(s_first_args, 0, sizeof(s_first_args));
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

// =====================================================================================
// ⑦ U2：GDI 字体生产者 `EnumFontFamiliesExA` 的宿主同步循环（强 fake seam）
//    ★ 判据：宿主侧 for 循环逐条 `callGuestSync(..., 4)`（共享 lf/tm、每次不同的 EAX）；
//      回调 EAX=0 是 API **正常返回 0**（⛔ 不是 sync Stop）；API 返回值 = 最后一次回调 EAX；
//      Normal 的停止/完成出口 free 一次（堆回基线）；Stop / Unavailable 不继续、不落旧路。
// =====================================================================================
constexpr std::uint32_t kFontProcEa = 0x0045EAC0u;  // 引擎回调 Proc 的真实 EA（fake 只记录、不执行）
constexpr std::uint32_t kFontRetEa = 0x00401357u;
constexpr std::uint32_t kFontLparam = 0x0000ABCDu;
constexpr std::uint32_t kFontCharset = 0x80u;  // SHIFTJIS_CHARSET（引擎的枚举过滤器）
constexpr std::uint32_t kFontCallSpill = 0x100u;  // 入口 ESP 留在栈顶下方（够 callGuestSync 压帧）

struct FontFixture {
    SyncFixture sync;
    std::uint32_t hdc = 0;
    std::uint32_t filter = 0;
};

// 字体枚举夹具：heap（lf/tm 分配）+ 合成字体源（gdiTextMetrics 成功）+ gdi32 注册 + 屏幕 DC
// + 过滤器 LOGFONT（lfCharSet=0x80）。⚠ 不 initSurfaces（枚举不需要 arena）。
bool setupFont(FontFixture& f) {
    if (!setupSync(f.sync)) return false;
    Bare& m = f.sync.m;
    if (!m.initHeap()) return false;
    m.fonts().setSyntheticForTest(true);
    lift::registerGdiFontShims(m.shims);
    const std::uint32_t display = m.cstr("DISPLAY");
    f.hdc = m.invoke("gdi32", "CreateICA", {display, 0u, 0u, 0u});
    if (f.hdc == 0) return false;
    std::vector<std::uint8_t> filter(60, 0);
    filter[23] = static_cast<std::uint8_t>(kFontCharset);
    f.filter = m.data(filter.data(), filter.size());
    return f.filter != 0;
}

// 一路继续：每次回调返回不同的非 0 EAX ⇒ 跑完整张名单，返回值 = 最后一次 EAX，堆回基线。
void caseFontEnumComplete() {
    lift_test::g_current_case = "sync-call/font-enum-complete";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - kFontCallSpill;
    FontFixture f;
    LIFT_CHECK(f.sync.m.ok);
    if (!f.sync.m.ok) return;
    LIFT_CHECK(setupFont(f));
    if (f.sync.sentinel == 0) return;
    Bare& m = f.sync.m;
    const lift::ShimDef* def = m.shims.find("gdi32", "EnumFontFamiliesExA");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const std::uint32_t heap_before = m.heap.bytesInUse();
    pushUser32Call(m, entry, kFontRetEa, {f.hdc, f.filter, kFontProcEa, kFontLparam, 0u});
    beginFake(m, entry, 0u, kFontRetEa, /*stop=*/false);
    s_seq_eax = true;  // 每次不同的非 0 EAX（0x100 + 调用序号）；s_seq_stop_at==0 ⇒ 永不返回 0
    const lift::ShimOutcome oc = m.shims.invokeByIdOutcome(m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
    LIFT_CHECK_EQ_U32(oc.next, kFontRetEa);
    LIFT_CHECK_EQ_U32(oc.cleanup, 24u);  // 4 + stdcall 5 参（take_control=false ⇒ invokePrepared 弹）
    LIFT_CHECK(m.cpu.running);
    LIFT_CHECK_EQ_U32(m.cpu.eip, kFontRetEa);
    LIFT_CHECK_EQ_U32(m.cpu.esp(), entry + 24u);
    LIFT_CHECK(s_calls > 1u);  // ★ 宿主循环（不是一次回调）
    LIFT_CHECK_EQ_U32(s_last_callee, kFontProcEa);
    LIFT_CHECK_EQ_U32(s_last_argc, 4u);  // 回调自身 4 参，不是 shim 的 5 参
    LIFT_CHECK_NE_U32(s_first_args[0], 0u);
    LIFT_CHECK_NE_U32(s_first_args[1], 0u);
    LIFT_CHECK_EQ_U32(s_last_args[0], s_first_args[0]);  // 共享 lf_ea 地址稳定
    LIFT_CHECK_EQ_U32(s_last_args[1], s_first_args[1]);  // 共享 tm_ea 地址稳定
    LIFT_CHECK_EQ_U32(s_last_args[2], 4u);  // TRUETYPE_FONTTYPE
    LIFT_CHECK_EQ_U32(s_last_args[3], kFontLparam);
    LIFT_CHECK(s_last_fake_eax != 0u);
    LIFT_CHECK_EQ_U32(m.cpu.eax(), s_last_fake_eax);  // ★ 返回值 = 最后一次回调 EAX（不是第一次）
    LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);  // 全部回调结束只 free 一次
}

// 回调返回 0：只调 1 条就停；API 正常返回 0（Normal，不是 GuestSyncKind::Stop）。
void caseFontEnumStop() {
    lift_test::g_current_case = "sync-call/font-enum-stop";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - kFontCallSpill;
    FontFixture f;
    LIFT_CHECK(f.sync.m.ok);
    if (!f.sync.m.ok) return;
    LIFT_CHECK(setupFont(f));
    if (f.sync.sentinel == 0) return;
    Bare& m = f.sync.m;
    const lift::ShimDef* def = m.shims.find("gdi32", "EnumFontFamiliesExA");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const std::uint32_t heap_before = m.heap.bytesInUse();
    pushUser32Call(m, entry, kFontRetEa, {f.hdc, f.filter, kFontProcEa, kFontLparam, 0u});
    beginFake(m, entry, 0u, kFontRetEa, /*stop=*/false);
    s_seq_eax = true;
    s_seq_stop_at = 1u;  // 第 1 次回调返回 0 = 停止枚举
    const lift::ShimOutcome oc = m.shims.invokeByIdOutcome(m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Normal);
    LIFT_CHECK_EQ_U32(oc.cleanup, 24u);
    LIFT_CHECK(m.cpu.running);
    LIFT_CHECK_EQ_U32(m.cpu.eip, kFontRetEa);
    LIFT_CHECK_EQ_U32(m.cpu.esp(), entry + 24u);
    LIFT_CHECK_EQ_U32(s_calls, 1u);  // ⛔ 不再发第二次回调
    LIFT_CHECK_EQ_U32(s_last_fake_eax, 0u);
    LIFT_CHECK_EQ_U32(m.cpu.eax(), 0u);
    LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);  // 停止出口也 free
}

// 取得哨兵后的 sync Stop：不继续下一回调；take_control=false ⇒ 弹 24 B / 写 ret_ea（S4b 同形）。
// ⚠ 不断言堆保留（非 Normal 不 free 是已接受的临时取舍，⛔ 不锁成长期不变量）。
void caseFontEnumSyncStop() {
    lift_test::g_current_case = "sync-call/font-enum-sync-stop";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - kFontCallSpill;
    FontFixture f;
    LIFT_CHECK(f.sync.m.ok);
    if (!f.sync.m.ok) return;
    LIFT_CHECK(setupFont(f));
    if (f.sync.sentinel == 0) return;
    Bare& m = f.sync.m;
    const lift::ShimDef* def = m.shims.find("gdi32", "EnumFontFamiliesExA");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    pushUser32Call(m, entry, kFontRetEa, {f.hdc, f.filter, kFontProcEa, kFontLparam, 0u});
    beginFake(m, entry, 1u, 0u, /*stop=*/true);
    const lift::ShimOutcome oc = m.shims.invokeByIdOutcome(m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK_EQ_U32(oc.next, 0u);
    LIFT_CHECK_EQ_U32(oc.cleanup, 24u);
    LIFT_CHECK(!m.cpu.running);
    LIFT_CHECK(m.cpu.stop_kind == lift::HostStopKind::Trap);
    LIFT_CHECK_EQ_U32(m.cpu.eax(), 0u);
    LIFT_CHECK_EQ_U32(m.cpu.eip, kFontRetEa);
    LIFT_CHECK_EQ_U32(m.cpu.esp(), entry + 24u);
    LIFT_CHECK_EQ_U32(s_calls, 1u);  // 没有再调 fake
}

// 复审 S4b-① 同形：取得哨兵后 `Unavailable`（这里 `cpu.calls == nullptr`）⇒ 响亮停，⛔ 不回旧路。
void caseFontEnumUnavailable() {
    lift_test::g_current_case = "sync-call/font-enum-post-sentinel-unavailable-loud";
    const std::uint32_t entry = lift::GuestLayout{}.stack_top - kFontCallSpill;
    FontFixture f;
    LIFT_CHECK(f.sync.m.ok);
    if (!f.sync.m.ok) return;
    LIFT_CHECK(setupFont(f));
    if (f.sync.sentinel == 0) return;
    Bare& m = f.sync.m;
    const lift::ShimDef* def = m.shims.find("gdi32", "EnumFontFamiliesExA");
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    pushUser32Call(m, entry, kFontRetEa, {f.hdc, f.filter, kFontProcEa, kFontLparam, 0u});
    beginFake(m, entry, 0u, kFontRetEa, /*stop=*/false);
    m.cpu.calls = nullptr;  // 运行期前置失败：同步帧登记做不了 ⇒ callGuestSync 返回 Unavailable
    const lift::ShimOutcome oc = m.shims.invokeByIdOutcome(m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);  // 不是旧路 Normal / Redirect
    LIFT_CHECK(!m.cpu.running);
    LIFT_CHECK(m.cpu.stop_kind == lift::HostStopKind::Trap);
    LIFT_CHECK(m.cpu.stop_why != nullptr);
    const std::string why = m.cpu.stop_why != nullptr ? m.cpu.stop_why : "";
    LIFT_CHECK(why.find("Unavailable") != std::string::npos);
    LIFT_CHECK(why.find("EnumFontFamiliesExA") != std::string::npos);
    LIFT_CHECK_EQ_U32(s_calls, 0u);  // 没进 fake seam
    LIFT_CHECK_EQ_U32(m.cpu.eax(), 0u);
    LIFT_CHECK_EQ_U32(m.cpu.eip, kFontRetEa);
    LIFT_CHECK_EQ_U32(m.cpu.esp(), entry + 24u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(m.guest_calls_.depth()), 0);  // ⛔ 没启动旧路帧
}

// =====================================================================================
// ⑧ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）：嵌套保留链 / 哨兵分类 / 命名停
//    ★ 本段**不执行** guest 指令：嵌套用强 fake seam 重入；SEH 状态机用 `tests/seh.cpp`
//      同形的裸 `Seh` 驱动（TEB + record 链 + 手写 handler 返回）；哨兵用 `invokeByIdOutcome`
//      直接派发。覆盖的是帧/哨兵协议，⛔ 不是"游戏路由真的 raise"。
// =====================================================================================
constexpr std::uint32_t kSehThrowCode = 0xE06D7363u;
constexpr std::uint32_t kSehInfo0 = 0x19930520u;
constexpr std::uint32_t kSehHandlerInner = 0x00401000u;
constexpr std::uint32_t kSehCatchEa = 0x00403000u;

// 与 `tests/seh.cpp` 同形的裸 `Seh` 驱动（本文件只需要 disposition=1 + 手写 handler 返回）。
struct SehDriver {
    explicit SehDriver(Bare& b) : f(b) {}
    Bare& f;
    std::string why;
    std::uint32_t last_frame = 0;
    lift::SehStep step() { return f.seh().step(f.cpu, f.mem, &why); }
    bool takeHandler(lift::SehStep s) {
        if (s.kind != lift::SehStep::Kind::CallHandler) return false;
        last_frame = s.frame_esp;
        return true;
    }
    std::uint32_t ctxEa() const { return f.mem.rd32(last_frame + 0x0Cu); }
    lift::SehStep returnHandler(std::uint32_t disposition) {
        f.cpu.esp() = last_frame + 4u + 16u;
        f.cpu.eip = lift::kSehHandlerReturnEa;
        f.cpu.eax() = disposition;
        return step();
    }
};

bool setupSehSync(SyncFixture& f) {
    if (!setupSync(f)) return false;
    if (!f.m.initMainTeb()) return false;
    lift::registerBootstrapShims(f.m.shims);
    return true;
}

std::uint32_t makeSehRecord(Bare& m, std::uint32_t next, std::uint32_t handler) {
    const std::uint32_t rec = m.zero(12);
    m.mem.wr32(rec + 0u, next);
    m.mem.wr32(rec + 4u, handler);
    m.mem.wr32(rec + 8u, 0u);
    return rec;
}

const lift::ShimDef* sentinelDef(SyncFixture& f) {
    return f.m.shims.find("lift", "__guest_sync_return");
}

// 外层 + 内层两个 `callGuestSync` 都回 status 3 ⇒ 整条同步链必须都被保留；一次整链注销。
void caseSehNestedRetainChain() {
    lift_test::g_current_case = "sync-seh/nested-retain-chain";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;

    const std::uint32_t entry = f.m.layout.stack_top - 4u;
    const std::uint32_t outer_slot = entry - 4u;
    const std::uint32_t inner_slot = entry - 8u;
    arm(f.m, 3u, L::kSehDispatchEa);
    s_nested_reenter = true;  // 外层 fake seam 里重入内层 callGuestSync（两层都 status 3）
    s_reply.regs[0] = 0x5A5A5A5Au;
    s_reply.regs[4] = inner_slot;

    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/outer", kCallee, f.sentinel, nullptr, 0);
    s_nested_reenter = false;
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s_calls), 2);  // 强 seam 重入了内层
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_U32(r.next, L::kSehDispatchEa);
    // 两层帧都在，最内层边界是内层哨兵槽。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 2);
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
    // ★ 按深度保留整链：**两帧都是** retained（不只是栈顶）。
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehChain());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.retainedSehCount()), 2);
    LIFT_CHECK_MEM_U32(f.m.mem, outer_slot, f.sentinel);
    LIFT_CHECK_MEM_U32(f.m.mem, inner_slot, f.sentinel);
    std::uint32_t got = 0;
    LIFT_CHECK_EQ_U32(f.m.guest_calls_.innermostBoundary(&got), inner_slot);
    LIFT_CHECK_EQ_U32(got, f.sentinel);
    std::uint32_t boundary = 0;
    std::uint32_t expect = 0;
    LIFT_CHECK(L::aot::sehBoundaryOf(f.m.mem, f.m.guest_calls_, f.m.layout.stack_top, &boundary,
                                     &expect) == L::aot::SehBoundaryKind::Found);
    LIFT_CHECK_EQ_U32(boundary, inner_slot);
    LIFT_CHECK_EQ_U32(expect, f.sentinel);

    // ★ 一次整链注销必须把**两层**都弹掉（HEAD 只 retain 栈顶 ⇒ 这里一次只掉内层、depth 仍 1）。
    std::string err;
    LIFT_CHECK(f.m.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
    LIFT_CHECK(!f.m.guest_calls_.active());
    LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehFrame());
    LIFT_CHECK(!f.m.guest_calls_.hasRetainedSehChain());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.retainedSehCount()), 0);
    err.clear();
    LIFT_CHECK(!f.m.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK(!err.empty());
}

// handler 返回 ContinueExecution（disposition=1，可继续）：状态机 busy 转 false 后保留帧**仍在**；
// 之后回哨兵 ⇒ 命名 SEH 停（⛔ 不报 "callee 没有 ret / guest 栈被动过"），整链注销。
void caseHandlerContinueReturnSentinel() {
    lift_test::g_current_case = "sync-seh/handler-continue-return-sentinel";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSehSync(f));
    if (f.sentinel == 0) return;

    // 入口放低一点：RaiseException/Seh 的结构区（约 stack_top-0x384 起）不会覆盖 sync 的边界槽。
    const std::uint32_t entry = f.m.layout.stack_top - 0x2000u;
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[0] = 0x1111u;
    s_reply.regs[4] = entry - 4u;
    f.m.cpu.esp() = entry;
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/handler-continue", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);

    // 一个可继续的异常 + handler disposition=1 ⇒ 装载 CONTEXT、状态机收口（busy=false）。
    const std::uint32_t info[3] = {kSehInfo0, 0x22222222u, 0x33333333u};
    const std::uint32_t info_ea = f.m.data(info, sizeof(info));
    const std::uint32_t rec = makeSehRecord(f.m, lift::kSehChainEnd, kSehHandlerInner);
    f.m.mem.wr32(f.m.setup().teb, rec);
    f.m.invoke("kernel32", "RaiseException", {kSehThrowCode, 0u, 3u, info_ea});
    LIFT_CHECK_EQ_U32(f.m.cpu.eip, L::kSehDispatchEa);
    // 进入 SEH 泵 ⇒ episode pending；此时分类必须是 PostSehPending（帧 + 槽 + 入口 ESP 匹配）。
    f.m.guest_calls_.noteSyncSehPending();
    {
        const char* api = nullptr;
        std::uint32_t ent = 0;
        std::size_t dep = 0;
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry, &api, &ent, &dep) ==
                   L::SyncSentinelClass::PostSehPending);
        LIFT_CHECK(api != nullptr && std::string(api) == "sync-seh/handler-continue");
        LIFT_CHECK_EQ_U32(ent, entry);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
    }
    SehDriver d{f.m};
    lift::SehStep s = d.step();
    LIFT_CHECK(d.takeHandler(s));
    if (s.kind != lift::SehStep::Kind::CallHandler) return;
    const std::uint32_t ctx = d.ctxEa();
    const std::uint32_t new_esp = f.m.layout.stack_top - 0x800u;
    f.m.mem.wr32(ctx + 0xB8u, kSehCatchEa);  // Eip
    f.m.mem.wr32(ctx + 0xC4u, new_esp);      // Esp
    s = d.returnHandler(1);
    LIFT_CHECK(s.kind == lift::SehStep::Kind::Transfer);
    LIFT_CHECK(!f.m.seh().busy());
    // ★ 状态机层收口不等于 sync 回调结束：保留帧必须还在（且仍是 pending，直到 pump 收口）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
    {
        // 边界槽在 SEH episode 后仍可被 `pumpSeh` 判据找到（slot 值未被覆盖）。
        std::uint32_t boundary = 0;
        std::uint32_t expect = 0;
        LIFT_CHECK(L::aot::sehBoundaryOf(f.m.mem, f.m.guest_calls_, f.m.layout.stack_top, &boundary,
                                         &expect) == L::aot::SehBoundaryKind::Found);
        LIFT_CHECK_EQ_U32(boundary, entry - 4u);
        LIFT_CHECK_EQ_U32(expect, f.sentinel);
    }
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehPending);
    // ★ M1 纯决策接缝：Handled + busy 转 false ⇒ mark_resolved=true、pop_retained=false。
    {
        const L::aot::SehPumpSettlement settle =
            L::aot::sehPumpSettlement(/*handled=*/true, /*busy_after=*/f.m.seh().busy(),
                                      /*stopped=*/false);
        LIFT_CHECK(settle.mark_resolved);
        LIFT_CHECK(!settle.pop_retained);
        if (settle.mark_resolved) f.m.guest_calls_.noteSyncSehResolved();
    }
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);  // 只标 resolved，不 pop
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehResolved);

    // guest 最终 `ret` 回哨兵（ESP 回到登记入口）⇒ 派发哨兵 shim。
    f.m.mem.wr32(entry, kWndRetEa);
    f.m.cpu.esp() = entry;
    f.m.cpu.eip = f.sentinel;
    const lift::ShimDef* def = sentinelDef(f);
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("SEH") != std::string::npos);
    LIFT_CHECK(why.find("宿主") != std::string::npos);      // 宿主续延已在 status 3 退出
    LIFT_CHECK(why.find("续延") != std::string::npos);
    LIFT_CHECK(why.find("无法恢复") != std::string::npos);
    LIFT_CHECK(why.find("sync-seh/handler-continue") != std::string::npos);
    LIFT_CHECK(why.find("guest 栈被动过") == std::string::npos);  // ⛔ 不再误报
    LIFT_CHECK(why.find("callee 没有") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);  // 整链注销
    LIFT_CHECK(!f.m.guest_calls_.active());
}

// 第二次 SEH episode：第一次 handler ContinueExecution 收口后，保留帧**不 pop**；最内层边界
// 仍是该 sync 帧，第二次 raise 可被正常派发与收口（新 episode 重新 pending → resolved）。
void caseSehSecondEpisodeBoundarySurvival() {
    lift_test::g_current_case = "sync-seh/second-episode-boundary-survival";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSehSync(f));
    if (f.sentinel == 0) return;

    const std::uint32_t entry = f.m.layout.stack_top - 0x2000u;
    const std::uint32_t slot = entry - 4u;
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[0] = 0x1111u;
    s_reply.regs[4] = slot;
    f.m.cpu.esp() = entry;
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/second-episode", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);

    const auto boundaryFound = [&]() {
        std::uint32_t b = 0;
        std::uint32_t e = 0;
        return L::aot::sehBoundaryOf(f.m.mem, f.m.guest_calls_, f.m.layout.stack_top, &b, &e) ==
                   L::aot::SehBoundaryKind::Found &&
               b == slot && e == f.sentinel;
    };
    LIFT_CHECK(boundaryFound());

    const std::uint32_t info[3] = {kSehInfo0, 0x22222222u, 0x33333333u};
    const std::uint32_t info_ea = f.m.data(info, sizeof(info));
    const std::uint32_t rec = makeSehRecord(f.m, lift::kSehChainEnd, kSehHandlerInner);
    f.m.mem.wr32(f.m.setup().teb, rec);

    // 一次可继续的 raise → handler disposition=1 ⇒ 状态机收口（busy=false）。
    const auto runEpisode = [&]() {
        f.m.invoke("kernel32", "RaiseException", {kSehThrowCode, 0u, 3u, info_ea});
        if (f.m.cpu.eip != L::kSehDispatchEa) return false;
        f.m.guest_calls_.noteSyncSehPending();  // AotHost: 进入泵 ⇒ episode pending
        SehDriver d{f.m};
        lift::SehStep s = d.step();
        if (!d.takeHandler(s)) return false;
        if (s.kind != lift::SehStep::Kind::CallHandler) return false;
        const std::uint32_t ctx = d.ctxEa();
        const std::uint32_t new_esp = f.m.layout.stack_top - 0x800u;
        f.m.mem.wr32(ctx + 0xB8u, kSehCatchEa);
        f.m.mem.wr32(ctx + 0xC4u, new_esp);
        s = d.returnHandler(1);
        return s.kind == lift::SehStep::Kind::Transfer;
    };

    // ---- episode #1 ----
    LIFT_CHECK(runEpisode());
    LIFT_CHECK(!f.m.seh().busy());
    LIFT_CHECK(boundaryFound());  // ★ 保留帧没在 busy 转 false 时被 pop
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehPending);
    f.m.guest_calls_.noteSyncSehResolved();
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehResolved);

    // ---- episode #2（同一个保留帧）----
    LIFT_CHECK(runEpisode());
    LIFT_CHECK(!f.m.seh().busy());
    LIFT_CHECK(boundaryFound());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehPending);  // 新 episode 重新 pending
    f.m.guest_calls_.noteSyncSehResolved();
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehResolved);

    std::string err;
    LIFT_CHECK(f.m.guest_calls_.popRetainedSehFrame(&err));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
}

// WndProc producer（DestroyWindow）status 3：SEH 后回哨兵 ⇒ 命名停；Normal 的销毁副作用不执行。
void caseWndProcSehReturnSentinel() {
    lift_test::g_current_case = "sync-seh/wndproc-seh-return-sentinel";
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
    beginFake(f.m, entry, 3u, L::kSehDispatchEa, /*stop=*/false);
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Seh);
    LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);  // ⛔ 没执行 Normal 的 destroy
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
    {
        const char* api = nullptr;
        std::uint32_t ent = 0;
        std::size_t dep = 0;
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry, &api, &ent, &dep) ==
                   L::SyncSentinelClass::PostSehPending);
        LIFT_CHECK(api != nullptr && std::string(api) == "DestroyWindow/WM_DESTROY");
        LIFT_CHECK_EQ_U32(ent, entry);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
    }
    // SEH episode 收口（AotHost 的 pending → resolved；⛔ 不 pop）。
    f.m.guest_calls_.noteSyncSehPending();
    f.m.guest_calls_.noteSyncSehResolved();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry) ==
               L::SyncSentinelClass::PostSehResolved);

    // SEH 收口后，WndProc 最终 `ret 16` 回哨兵：ESP 回到 sync 入口（= shim 入口 entry）。
    f.m.mem.wr32(entry, kWndRetEa);
    f.m.cpu.esp() = entry;
    f.m.cpu.eip = f.sentinel;
    const lift::ShimDef* sent = sentinelDef(f);
    LIFT_CHECK(sent != nullptr);
    if (sent == nullptr) return;
    const lift::ShimOutcome oc2 = f.m.shims.invokeByIdOutcome(f.m.cpu, sent->id);
    LIFT_CHECK(oc2.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("SEH") != std::string::npos);
    LIFT_CHECK(why.find("宿主") != std::string::npos);
    LIFT_CHECK(why.find("续延") != std::string::npos);
    LIFT_CHECK(why.find("无法恢复") != std::string::npos);
    LIFT_CHECK(why.find("DestroyWindow/WM_DESTROY") != std::string::npos);
    LIFT_CHECK(why.find("guest 栈被动过") == std::string::npos);
    LIFT_CHECK(why.find("callee 没有") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
    LIFT_CHECK(f.m.windows_.find(hwnd) != nullptr);  // ★ 不产生 Normal 副作用（窗口仍在）
}

// SEH 尚未收口（resolved=false）时哨兵被派发 ⇒ PostSehPending 命名停。
void casePostSehPendingSentinel() {
    lift_test::g_current_case = "sync-seh/post-seh-pending-sentinel";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;
    const std::uint32_t entry = f.m.layout.stack_top - 4u;
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[4] = entry - 4u;
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/pending", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    // 进入泵 = episode pending；分类器按最内层保留帧给出 PostSehPending。
    f.m.guest_calls_.noteSyncSehPending();
    {
        const char* api = nullptr;
        std::uint32_t ent = 0;
        std::size_t dep = 0;
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry, &api, &ent, &dep) ==
                   L::SyncSentinelClass::PostSehPending);
        LIFT_CHECK(api != nullptr && std::string(api) == "sync-seh/pending");
        LIFT_CHECK_EQ_U32(ent, entry);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
    }

    f.m.mem.wr32(entry, kWndRetEa);
    f.m.cpu.esp() = entry;
    f.m.cpu.eip = f.sentinel;
    const lift::ShimDef* def = sentinelDef(f);
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("SEH") != std::string::npos);
    LIFT_CHECK(why.find("尚未收口") != std::string::npos);
    LIFT_CHECK(why.find("sync-seh/pending") != std::string::npos);
    LIFT_CHECK(why.find("guest 栈被动过") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
}

// 哨兵槽匹配但 ESP 没回到登记入口 ⇒ EspMismatch 命名停（⛔ 不判成 pending / generic）。
void caseEspMismatchSentinel() {
    lift_test::g_current_case = "sync-seh/esp-mismatch-sentinel";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;
    const std::uint32_t entry = f.m.layout.stack_top - 4u;
    const std::uint32_t wrong = entry - 4u;  // 栈内、但不是登记入口 ESP（= 哨兵槽）
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[4] = entry - 4u;
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/esp-mismatch", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    // episode 已 resolved：入口 ESP 匹配 ⇒ PostSehResolved；错 ESP ⇒ EspMismatch。
    f.m.guest_calls_.noteSyncSehResolved();
    {
        const char* api = nullptr;
        std::uint32_t ent = 0;
        std::size_t dep = 0;
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry, &api, &ent, &dep) ==
                   L::SyncSentinelClass::PostSehResolved);
        LIFT_CHECK(api != nullptr && std::string(api) == "sync-seh/esp-mismatch");
        LIFT_CHECK_EQ_U32(ent, entry);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, wrong, &api, &ent, &dep) ==
                   L::SyncSentinelClass::EspMismatch);
        LIFT_CHECK(api != nullptr && std::string(api) == "sync-seh/esp-mismatch");
        LIFT_CHECK_EQ_U32(ent, entry);  // 期望值 = 登记入口 ESP
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 1);
    }

    f.m.mem.wr32(wrong, kWndRetEa);
    f.m.cpu.esp() = wrong;
    f.m.cpu.eip = f.sentinel;
    const lift::ShimDef* def = sentinelDef(f);
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("ESP") != std::string::npos);
    LIFT_CHECK(why.find("不等于") != std::string::npos);
    // 点名入口/实际 ESP（十六进制）——不是只写一句笼统的 "SEH"。
    char entry_hex[16] = {};
    char wrong_hex[16] = {};
    std::snprintf(entry_hex, sizeof(entry_hex), "%08X", entry);
    std::snprintf(wrong_hex, sizeof(wrong_hex), "%08X", wrong);
    LIFT_CHECK(why.find(entry_hex) != std::string::npos);
    LIFT_CHECK(why.find(wrong_hex) != std::string::npos);
    LIFT_CHECK(why.find("sync-seh/esp-mismatch") != std::string::npos);
    LIFT_CHECK(why.find("guest 栈被动过") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
}

// 没有保留帧的哨兵派发 ⇒ **仍是**原 generic 文案（防"把所有哨兵派发都误标 SEH"）。
void caseGenericSentinelWithoutRetained() {
    lift_test::g_current_case = "sync-seh/sentinel-without-retained-is-generic";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;
    const std::uint32_t entry = f.m.layout.stack_top - 4u;
    {
        // 空栈分类必须是 None，且出参被清空。
        const char* api = "stale";
        std::uint32_t ent = 0xFFFFFFFFu;
        std::size_t dep = 99;
        LIFT_CHECK(f.m.guest_calls_.classifySyncSentinel(f.sentinel, entry, &api, &ent, &dep) ==
                   L::SyncSentinelClass::None);
        LIFT_CHECK(api == nullptr);
        LIFT_CHECK_EQ_U32(ent, 0u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(dep), 0);
    }
    f.m.mem.wr32(entry, kWndRetEa);
    f.m.cpu.esp() = entry;
    f.m.cpu.eip = f.sentinel;
    const lift::ShimDef* def = sentinelDef(f);
    LIFT_CHECK(def != nullptr);
    if (def == nullptr) return;
    const lift::ShimOutcome oc = f.m.shims.invokeByIdOutcome(f.m.cpu, def->id);
    LIFT_CHECK(oc.kind == lift::ShimOutcomeKind::Stop);
    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_kind == lift::HostStopKind::Trap);
    const std::string why = f.m.cpu.stop_why != nullptr ? f.m.cpu.stop_why : "";
    LIFT_CHECK(why.find("callee 没有 `ret` 回哨兵") != std::string::npos);
    LIFT_CHECK(why.find("guest 栈被动过") != std::string::npos);
    LIFT_CHECK(why.find("SEH") == std::string::npos);  // ⛔ 不被误标成 SEH
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 0);
}

// `popSyncFrame` 遇 retained 顶帧必须拒绝（⛔ 不静默截断保留链）。
void casePopSyncFrameRefusesRetainedTop() {
    lift_test::g_current_case = "sync-seh/pop-sync-frame-refuses-retained";
    SyncFixture f;
    LIFT_CHECK(f.m.ok);
    if (!f.m.ok) return;
    LIFT_CHECK(setupSync(f));
    if (f.sentinel == 0) return;
    const std::uint32_t entry = f.m.layout.stack_top - 4u;
    arm(f.m, 3u, L::kSehDispatchEa);
    s_reply.regs[4] = entry - 4u;
    const L::proto::GuestSyncResult r =
        L::proto::callGuestSync(f.m.cpu, "sync-seh/pop-refuse", kCallee, f.sentinel, nullptr, 0);
    LIFT_CHECK(r.kind == L::proto::GuestSyncKind::Seh);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
    std::string err;
    LIFT_CHECK(!f.m.guest_calls_.popSyncFrame(&err));  // HEAD: 返回 true（静默弹掉）⇒ 行为红
    LIFT_CHECK(!err.empty());
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(f.m.guest_calls_.depth()), 1);
    LIFT_CHECK(f.m.guest_calls_.hasRetainedSehFrame());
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
    caseFontEnumComplete();
    caseFontEnumStop();
    caseFontEnumSyncStop();
    caseFontEnumUnavailable();
    // ★ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）
    caseSehNestedRetainChain();
    caseHandlerContinueReturnSentinel();
    caseSehSecondEpisodeBoundarySurvival();
    caseWndProcSehReturnSentinel();
    casePostSehPendingSentinel();
    caseEspMismatchSentinel();
    caseGenericSentinelWithoutRetained();
    casePopSyncFrameRefusesRetainedTop();
    return lift_test::finish("lift-sync-call");
}
