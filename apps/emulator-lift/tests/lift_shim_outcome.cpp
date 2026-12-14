// emulator-lift · `ShimOutcome` 四档 + `cleanup` 字段口径的守卫
// （`REQ-01M9R2K9CKW9R92QBB0TPD9MR6` / v13 K1；pure：合成 shim + 直调 `invokeByIdOutcome`）
//
// ★ 判据（红了意味着什么）：
//   ① **`Normal`（`take_control` 的回调同步返回）的 `cleanup` = 本次调用实际弹掉的栈字节**。
//      唯一生产者 = `kernel32_string.cpp` 的 `finishGuestCallback`：它把 esp 抬
//      `st.cleanup_bytes = 4 + argc*4`（`EnumSystemLocalesA` argc=2 ⇒ **12**）。
//      `ShimOutcome::cleanup` 的契约是"**实际**弹掉了多少"（`%ShimOut` 壳的 esp 断言
//      `want = sp + oc.cleanup` 只读它）⇒ 这一支报 0 会把**合法的**回调同步返回判成栈错
//      （S5 把壳扩到非 IAT 派发之后：`esp-bad` 计数静默 +1 / 取证档 abort）。
//      ⇒ 本用例走**真生产者**（`EnumSystemLocalesA` 的两次回调 + 续延桩收尾），不是手搓一个
//        "看起来像 finishGuestCallback"的假 shim —— 否则把 `call.popped_bytes` 从生产者里删掉
//        不会有任何用例变红。
//   ② **四档各落唯一一档**（判据的唯一收口点 = `shims.cpp` 的 `invokePrepared`）：
//      `Seh` = `take_control && eip == kSehDispatchEa`；`Redirect` = `take_control` 的其余；
//      `Stop` = `!cpu.running`；`Normal` = `take_control && eip == ret_ea`。`next` / `cleanup`
//      按 `shims.h` 的表给值（Stop ⇒ next 0；Seh / Redirect ⇒ cleanup 0）。
//
// ★ 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / clang ⇒ 毫秒级，AGENTS.md §12.4）。
// ★ 与 `lift-shim-import` 的分工：那条守"直呼 / trampoline 等价"，本条目守"S1a 的四档 + cleanup"。
#include <cstdint>

#include "check.h"
#include "core/image.h"
#include "core/seh.h"
#include "core/shims.h"
#include "core/x86.h"
#include "fake_x86.h"
#include "win32-shim/register.h"

namespace {

using lift_fixture::Bare;
using lift::ShimOutcome;
using lift::ShimOutcomeKind;

// 合成调用点的返回地址 / guest 回调地址（`Redirect` 用例点名要 0x004B92F0）。
constexpr std::uint32_t kRetEa = 0x00401357u;
constexpr std::uint32_t kGuestCallbackEa = 0x004B92F0u;
// `GuestLayout` 的主栈顶（与 `Bare` 提交的那段栈**同一来源**，⛔ 不写字面量）。
constexpr std::uint32_t kStackTop = lift::GuestLayout{}.stack_top;

// 铺一帧"调用点"栈：`[esp] = 返回地址`、`[esp+4..] = 参数`（`invokePrepared` 的入口口径）。
void pushCallFrame(Bare& f, std::uint32_t esp, std::uint32_t ret_ea, std::uint32_t argc) {
    f.cpu.esp() = esp;
    f.mem.wr32(esp, ret_ea);
    for (std::uint32_t i = 0; i < argc; ++i) f.mem.wr32(esp + 4u + 4u * i, 0u);
}

// =====================================================================================
// ① `Normal`：`take_control` + `eip == ret_ea` + **真的弹了** `st.cleanup_bytes`
//    走 `EnumSystemLocalesA` 的真路：第一次 → Redirect（铺回调帧）；guest 回调 `ret 4`
//    回到续延桩 → 第二次 → Redirect（铺第二个回调）；再 `ret 4` → 续延桩收尾
//    （`finishGuestCallback`）⇒ Normal、next = 原调用点的 ret_ea、cleanup = 12。
// =====================================================================================
void caseNormalTakeControl() {
    lift_test::g_current_case = "lift-shim-outcome/outcome-normal-take-control";
    Bare f;
    LIFT_CHECK(f.ok);
    // 续延桩的 EA 由 `addRuntime` 在**调用期**现发（`shimEnumSystemLocalesA` 的兜底路）⇒
    // 必须先给一页桩页；`byStubEa` 的可路由判据也靠它。
    f.shims.configureStubPage(lift_fixture::kStubBase, 16u);
    lift::registerStringShims(f.shims);
    lift::X86& cpu = f.cpu;
    cpu.running = true;

    const lift::ShimDef* en = f.shims.find("kernel32", "EnumSystemLocalesA");
    LIFT_CHECK(en != nullptr);
    if (en == nullptr) return;
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(en->argc), 2);  // st.cleanup_bytes 的 argc 项

    constexpr std::uint32_t kEntryEsp = kStackTop - 0x40u;
    pushCallFrame(f, kEntryEsp, kRetEa, 2u);
    f.mem.wr32(kEntryEsp + 4u, kGuestCallbackEa);  // 回调 EA
    f.mem.wr32(kEntryEsp + 8u, 0u);                // dwFlags

    // ---- 第一次：把控制交给 guest 回调（不弹参）----
    ShimOutcome oc = f.shims.invokeByIdOutcome(cpu, en->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Redirect);
    LIFT_CHECK_EQ_U32(oc.next, kGuestCallbackEa);
    LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
    LIFT_CHECK_EQ_U32(cpu.eip, kGuestCallbackEa);
    LIFT_CHECK_EQ_U32(cpu.esp(), kEntryEsp - 8u);  // 回调 stdcall 帧在调用点下方 8 B
    const std::uint32_t cont_ea = f.mem.rd32(cpu.esp());  // [esp] = 续延桩返回地址
    const lift::ShimDef* cont = f.shims.byStubEa(cont_ea);
    LIFT_CHECK(cont != nullptr);  // 铺进栈的 EA 必须能被桩表路由（真桩 EA）
    if (cont == nullptr) return;

    // ---- guest 回调返回 `ret 4`：eip ← [esp]、esp += 4(返回地址) + 4(参数) ----
    auto guestCallbackReturns = [&]() {
        cpu.eip = f.mem.rd32(cpu.esp());
        cpu.esp() += 8u;
        cpu.eax() = 1u;  // 回调返回 TRUE ⇒ 继续枚举
    };
    guestCallbackReturns();
    LIFT_CHECK_EQ_U32(cpu.esp(), kEntryEsp);

    // ---- 第二次：铺第二个回调 ----
    oc = f.shims.invokeByIdOutcome(cpu, cont->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Redirect);
    LIFT_CHECK_EQ_U32(oc.next, kGuestCallbackEa);
    LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
    LIFT_CHECK_EQ_U32(cpu.esp(), kEntryEsp - 8u);
    guestCallbackReturns();
    LIFT_CHECK_EQ_U32(cpu.esp(), kEntryEsp);

    // ---- 第三次：枚举结束 ⇒ `finishGuestCallback`（唯一那个"接管了但确实弹了栈"的生产者）----
    oc = f.shims.invokeByIdOutcome(cpu, cont->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Normal);  // ★ 判据①②：这里必须归 Normal（不是 Redirect）
    LIFT_CHECK_EQ_U32(oc.next, kRetEa);
    // ★ 12 = st.cleanup_bytes = 4（返回地址）+ argc*4（EnumSystemLocalesA argc=2）。
    //   修前 `popped` 恒 0 ⇒ 这一条当场红（且在壳里表现为 esp-bad）。
    LIFT_CHECK_EQ_U32(oc.cleanup, 12u);
    LIFT_CHECK_EQ_U32(cpu.eip, kRetEa);
    // 壳的断言公式 `want = sp + cleanup` 对这条路径**同时成立**（sp = 原调用点 esp）。
    LIFT_CHECK_EQ_U32(cpu.esp(), kEntryEsp + oc.cleanup);
}

// =====================================================================================
// ② `Seh`：`take_control && eip == kSehDispatchEa`（= `RaiseException` / `RtlUnwind` 的交接哨兵）。
// =====================================================================================
void shimSeh(lift::X86& cpu, lift::ShimCall& call) {
    call.take_control = true;
    cpu.eip = lift::kSehDispatchEa;
}

void caseSeh() {
    lift_test::g_current_case = "lift-shim-outcome/outcome-seh";
    Bare f;
    LIFT_CHECK(f.ok);
    f.shims.add("test", "Seh", lift::Conv::Stdcall, 1, &shimSeh);
    const lift::ShimDef* d = f.shims.find("test", "Seh");
    LIFT_CHECK(d != nullptr);
    if (d == nullptr) return;
    constexpr std::uint32_t kEntryEsp = kStackTop - 0x40u;
    pushCallFrame(f, kEntryEsp, kRetEa, 1u);

    const ShimOutcome oc = f.shims.invokeByIdOutcome(f.cpu, d->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Seh);
    LIFT_CHECK_EQ_U32(oc.next, lift::kSehDispatchEa);
    LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
    LIFT_CHECK_EQ_U32(f.cpu.eip, lift::kSehDispatchEa);
    LIFT_CHECK(f.cpu.running);
}

// =====================================================================================
// ③ `Redirect`：`take_control` 的其余站点（guest 回调 / 续延桩：下一条 eip 由 shim 安排）。
// =====================================================================================
void shimRedirect(lift::X86& cpu, lift::ShimCall& call) {
    call.take_control = true;
    cpu.eip = kGuestCallbackEa;
}

void caseRedirect() {
    lift_test::g_current_case = "lift-shim-outcome/outcome-redirect";
    Bare f;
    LIFT_CHECK(f.ok);
    f.shims.add("test", "Redirect", lift::Conv::Stdcall, 1, &shimRedirect);
    const lift::ShimDef* d = f.shims.find("test", "Redirect");
    LIFT_CHECK(d != nullptr);
    if (d == nullptr) return;
    constexpr std::uint32_t kEntryEsp = kStackTop - 0x40u;
    pushCallFrame(f, kEntryEsp, kRetEa, 1u);

    const ShimOutcome oc = f.shims.invokeByIdOutcome(f.cpu, d->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Redirect);
    LIFT_CHECK_EQ_U32(oc.next, kGuestCallbackEa);
    LIFT_CHECK_EQ_U32(oc.cleanup, 0u);
    LIFT_CHECK_EQ_U32(f.cpu.eip, kGuestCallbackEa);
    // 接管者不弹参 ⇒ 栈点仍是调用点的（`Redirect` 由调用点放弃本帧，不在这里抬栈）。
    LIFT_CHECK_EQ_U32(f.cpu.esp(), kEntryEsp);
    LIFT_CHECK(f.cpu.running);
}

// =====================================================================================
// ④ `Stop`：`!cpu.running` 优先于其余判据（`ExitProcess` / 条件 trap / shim 主动置停）。
// =====================================================================================
void shimStop(lift::X86& cpu, lift::ShimCall&) {
    cpu.running = false;
    cpu.stop_why = "fixture: lift-shim-outcome/outcome-stop";
    cpu.stop_kind = lift::HostStopKind::Trap;
}

void caseStop() {
    lift_test::g_current_case = "lift-shim-outcome/outcome-stop";
    Bare f;
    LIFT_CHECK(f.ok);
    f.shims.add("test", "Stop", lift::Conv::Stdcall, 1, &shimStop);
    const lift::ShimDef* d = f.shims.find("test", "Stop");
    LIFT_CHECK(d != nullptr);
    if (d == nullptr) return;
    constexpr std::uint32_t kEntryEsp = kStackTop - 0x40u;
    pushCallFrame(f, kEntryEsp, kRetEa, 1u);

    const ShimOutcome oc = f.shims.invokeByIdOutcome(f.cpu, d->id);
    LIFT_CHECK(oc.kind == ShimOutcomeKind::Stop);
    LIFT_CHECK_EQ_U32(oc.next, 0u);  // 停因在 cpu.stop_why / stop_kind，不靠 next 表达
    LIFT_CHECK(!f.cpu.running);
    LIFT_CHECK(f.cpu.stop_why != nullptr && *f.cpu.stop_why != '\0');
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-shim-outcome";
    caseNormalTakeControl();
    caseSeh();
    caseRedirect();
    caseStop();
    return finish("lift-shim-outcome");
}
