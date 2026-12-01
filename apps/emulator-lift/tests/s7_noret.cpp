// emulator-lift · S7（D53）**通用 no-ret 放宽**的形状级守卫（CTest: lift-s7-noret）
//
// 红了意味着什么（判据）：
//   ① **显式 OFF（`noret_relax=false`）必须是放宽前的行为**：无 guest `ret` 的 F 因为 callee G
//      不可结构化而被 `调用图传染` 降级 —— F 在 `reason` 里、不在 `structured` 里，F 的两个静态
//      call 站点都落 `call_sites_dispatch`。判据如果被**错翻**（把 no-ret 放宽无条件打开 /
//      条件写反）⇒ 这一半当场红。
//   ② **显式 ON（`noret_relax=true`）**：F 仍要求 `selfOk`，但**不**要求 callee 全 structured
//      ⇒ F 留在 `structured`；它到 H（structured）的站点计入 `call_sites_host`，到 G
//      （不可结构化）的站点仍计入 `call_sites_dispatch`。判据回退（放宽没生效）⇒ 这一半红。
//   ③ **自身不过的无-ret 单元不会被放宽进来**：F2 自己写变长栈（`add esp,ecx`）⇒ 即使
//      `noret_relax` 开也**不得**进 `structured`（放宽只去掉"callee 传染"这一条，⛔ 不碰
//      `selfOk`）。
//   ④ **`analyzeStructure` 的缺省参数 = `false`（API 稳定性）**：不传 `noret_relax` 的结果必须
//      与显式 `false` 逐项相同。⚠ 这与 **`lift-gen` 的 CLI 缺省**是两件事：后者当前是 **OFF**
//      （2026-12-01 host fault 归因中；显式开 = `--noret-relax`）；本 API 的缺省参数**不改**，
//      免得静默改变既有调用方 / 夹具。本测试的两档仍是**显式** `false` / `true`。
//
// ★ 为什么用合成 `GenComponent`（不读 PE / `.lst` / clang）：判据是**分析器的结论**
//   （`structured` / `reason` / 站点账），运行期差分与五项指纹在放宽前后都绿（只影响派发密度）
//   ⇒ 红只能来自这里。夹具是 3 个单元 / 3 条静态 call / 1 条 `ret`，毫秒级。
// ★ 与 `tests/s7_iat.cpp` 的 LIFT_S7_IAT 不同：本开关是**运行期**的（同一份二进制跑两档），
//   ⛔ 不需要编译期宏，也⛔ 不要在这里把 `noret_relax` 写成常量 true。
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "aot/lift_gen_emit.h"
#include "aot/lift_struct.h"
#include "check.h"
#include "runtime/insn.h"

namespace {

using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::Reg;
using lift::aot::GenBlock;
using lift::aot::GenComponent;
using lift::aot::StructResult;

// 合成 EA（⛔ 与任何真实 guest 代码无关）。
constexpr std::uint32_t kF = 0x90000000u;   // 无 guest `ret`：call H；call G
constexpr std::uint32_t kG = 0x90100000u;   // 不可结构化：`add esp,ecx`（变长栈）
constexpr std::uint32_t kH = 0x90200000u;   // 可结构化：`ret`
constexpr std::uint32_t kF2 = 0x90300000u;  // 无 guest `ret` 但自身不过：call H + `add esp,ecx`
constexpr std::uint32_t kShimBegin = 0x7FFE0000u;
constexpr std::uint32_t kShimEnd = 0x7FFE8000u;

// ---- 合成指令（与 `tests/s7_iat.cpp` / `tests/emit_edges.cpp` 同一套写法）----
Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

std::uint32_t rel32(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    const std::int64_t rel = static_cast<std::int64_t>(target) -
                             (static_cast<std::int64_t>(ea) + static_cast<std::int64_t>(len));
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(rel));
}

Insn mkCallRel(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, len, target);
    return in;
}

Insn mkAddEspReg(std::uint32_t ea, std::uint8_t len, Reg r) {
    Insn in = mkInsn(ea, len, Op::Add);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].size = 4;
    in.ops[0].reg = Reg::ESP;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].size = 4;
    in.ops[1].reg = r;
    return in;
}

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

GenBlock blockWith(std::uint32_t ea, std::vector<Insn> insns) {
    GenBlock b;
    b.ea = ea;
    b.terminated = true;
    b.insns = std::move(insns);
    return b;
}

// 一个分量 = root + 一组块（entries = root ∪ call 的 resume；与 `lift_gen.cpp` 同一条式子）。
GenComponent mkComp(std::uint32_t root, std::vector<GenBlock> blocks) {
    GenComponent c;
    c.root = root;
    c.entries = {root};
    for (GenBlock& b : blocks) {
        for (const Insn& in : b.insns) {
            if (in.op == Op::Call && in.op0().kind == OpKind::Imm) {
                c.entries.push_back(in.ea + in.length);
            }
        }
        c.blocks.emplace(b.ea, std::move(b));
    }
    return c;
}

std::vector<GenComponent> fixture() {
    // F：两个块（每个块一条静态 call），**没有** `ret`。
    GenComponent f = mkComp(kF, {blockWith(kF, {mkCallRel(kF, 5, kH)}),
                                 blockWith(kF + 5u, {mkCallRel(kF + 5u, 5, kG)})});
    // G：自身不过（变长栈）⇒ 无论放宽与否都不 structured。
    GenComponent g = mkComp(kG, {blockWith(kG, {mkAddEspReg(kG, 2, Reg::ECX)})});
    // H：可结构化。
    GenComponent h = mkComp(kH, {blockWith(kH, {mkRet(kH)})});
    return {f, g, h};
}

// 无 guest `ret` 但**自身不过**的 F2（call H 之后 `add esp,ecx`）—— 只用于 case ③。
std::vector<GenComponent> fixtureSelfFail() {
    GenComponent f2 = mkComp(kF2, {blockWith(kF2, {mkCallRel(kF2, 5, kH)}),
                                   blockWith(kF2 + 5u, {mkAddEspReg(kF2 + 5u, 2, Reg::ECX)})});
    GenComponent h = mkComp(kH, {blockWith(kH, {mkRet(kH)})});
    return {f2, h};
}

StructResult analyze(const std::vector<GenComponent>& comps, bool noret_relax) {
    std::map<std::uint32_t, std::uint32_t> entry_owner;
    for (const GenComponent& c : comps) {
        for (const std::uint32_t ea : c.entries) entry_owner.emplace(ea, c.root);
    }
    const std::set<std::uint32_t> dropped;
    return lift::aot::analyzeStructure(comps, entry_owner, dropped, kShimBegin, kShimEnd,
                                       /*iat=*/nullptr, noret_relax);
}

// 缺省参数（= 不传 `noret_relax`）那一档：**API 缺省仍是 `false`**（`lift-gen` 的 CLI 缺省是 OFF，
// 两者不同；见文件头 ④）。
StructResult analyzeDefault(const std::vector<GenComponent>& comps) {
    std::map<std::uint32_t, std::uint32_t> entry_owner;
    for (const GenComponent& c : comps) {
        for (const std::uint32_t ea : c.entries) entry_owner.emplace(ea, c.root);
    }
    const std::set<std::uint32_t> dropped;
    return lift::aot::analyzeStructure(comps, entry_owner, dropped, kShimBegin, kShimEnd);
}

const char* reasonName(const StructResult& r, std::uint32_t root) {
    const auto it = r.reason.find(root);
    return it == r.reason.end() ? "-" : lift::aot::structReasonName(it->second);
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "s7-noret";

    const std::vector<GenComponent> comps = fixture();

    // ---- ① 显式 OFF：F 被 callee 传染 ⇒ 不 structured（放宽前的形状）----
    {
        g_current_case = "s7-noret/off";
        const StructResult off = analyze(comps, /*noret_relax=*/false);
        std::printf(
            "off: structured=%zu (F=%d G=%d H=%d) · F.reason=%s · host=%llu dispatch=%llu\n",
            off.structured.size(), off.structured.count(kF) ? 1 : 0, off.structured.count(kG) ? 1 : 0,
            off.structured.count(kH) ? 1 : 0, reasonName(off, kF),
            static_cast<unsigned long long>(off.stats.call_sites_host),
            static_cast<unsigned long long>(off.stats.call_sites_dispatch));
        LIFT_CHECK(off.structured.count(kF) == 0);
        LIFT_CHECK(off.reason.count(kF) == 1);
        LIFT_CHECK(off.reason.count(kF) == 1 &&
                   off.reason.at(kF) == lift::aot::StructReason::CalleeCascade);
        // 传染源 = G（唯一不可结构化的 callee）。
        LIFT_CHECK(off.contagious_from.count(kF) == 1 && off.contagious_from.at(kF) == kG);
        LIFT_CHECK(off.structured.count(kH) == 1);
        LIFT_CHECK(off.structured.count(kG) == 0);
        // F 不可结构化 ⇒ 两个站点都派发。
        LIFT_CHECK(off.stats.call_sites == 2);
        LIFT_CHECK(off.stats.call_sites_host == 0);
        LIFT_CHECK(off.stats.call_sites_dispatch == 2);
    }

    // ---- ② ON：F 留在 structured；到 H 的站点 host、到 G 的站点仍 dispatch ----
    {
        g_current_case = "s7-noret/on";
        const StructResult on = analyze(comps, /*noret_relax=*/true);
        std::printf(
            "on : structured=%zu (F=%d G=%d H=%d) · F.reason=%s · host=%llu dispatch=%llu\n",
            on.structured.size(), on.structured.count(kF) ? 1 : 0, on.structured.count(kG) ? 1 : 0,
            on.structured.count(kH) ? 1 : 0, reasonName(on, kF),
            static_cast<unsigned long long>(on.stats.call_sites_host),
            static_cast<unsigned long long>(on.stats.call_sites_dispatch));
        LIFT_CHECK(on.structured.count(kF) == 1);
        LIFT_CHECK(on.reason.count(kF) == 0);
        LIFT_CHECK(on.contagious_from.count(kF) == 0);
        LIFT_CHECK(on.structured.count(kH) == 1);
        LIFT_CHECK(on.structured.count(kG) == 0);  // 放宽只去掉 callee 传染，不改 G 自身判定
        LIFT_CHECK(on.stats.call_sites == 2);
        LIFT_CHECK(on.stats.call_sites_host == 1);      // F → H
        LIFT_CHECK(on.stats.call_sites_dispatch == 1);  // F → G
        LIFT_CHECK(on.stats.structured == 2);           // {F, H}
    }

    // ---- ③ 自身不过的无-ret 单元：ON 也不进 structured ----
    {
        g_current_case = "s7-noret/self-ok-still-required";
        const std::vector<GenComponent> sf = fixtureSelfFail();
        const StructResult on = analyze(sf, /*noret_relax=*/true);
        std::printf("on/self-fail: structured=%zu (F2=%d) · F2.reason=%s\n", on.structured.size(),
                    on.structured.count(kF2) ? 1 : 0, reasonName(on, kF2));
        LIFT_CHECK(on.structured.count(kF2) == 0);
        LIFT_CHECK(on.reason.count(kF2) == 1 &&
                   on.reason.at(kF2) == lift::aot::StructReason::VarStack);
        LIFT_CHECK(on.structured.count(kH) == 1);
    }

    // ---- ④ `analyzeStructure` 缺省参数 = `false`（API 稳定性；CLI 缺省是 OFF）----
    {
        g_current_case = "s7-noret/default-is-off";
        const StructResult def = analyzeDefault(comps);
        const StructResult off = analyze(comps, /*noret_relax=*/false);
        std::printf("default: structured=%zu same-as-off=%d\n", def.structured.size(),
                    static_cast<int>(def.structured == off.structured));
        LIFT_CHECK(def.structured == off.structured);
        LIFT_CHECK(def.reason.size() == off.reason.size());
        LIFT_CHECK(def.stats.call_sites_host == off.stats.call_sites_host);
        LIFT_CHECK(def.stats.call_sites_dispatch == off.stats.call_sites_dispatch);
    }

    g_current_case = "(none)";
    return finish("lift-s7-noret");
}
