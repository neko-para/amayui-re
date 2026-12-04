// emulator-lift · S7（D53）**传染条款放宽**（`--s7-contagion-relax`）的守卫（CTest: lift-s7-contagion）
//
// 红了意味着什么（判据）：
//   ① **显式 OFF（`contagion_relax=false`）= 今天的闭包**：F（自身过、有 guest `ret`）因为
//      `call G`（自身不过）被**调用图传染**降级 —— F 在 `reason` 里、不在 `structured`，
//      到 H 与到 G 的两个站点都落 `call_sites_dispatch`。闭包被误开 / 条件写反 ⇒ 这半当场红。
//   ② **显式 ON（`contagion_relax=true`）**：③ 的 `∀callee structured` 闭包整条不跑 ⇒
//      `structured(F) = selfOk(F)`；F 留在 `structured`，到 H 的站点计入 `call_sites_host`，
//      到 G 的站点仍 `call_sites_dispatch`（发射器的**按站点** `structuredRoot(owner)` 在守它）。
//      放宽没生效（开关恒 false / 闭包又跑起来）⇒ 这半红。
//   ③ **自身不过的单元不会被放宽进来**：F2 自己 `add esp,ecx` ⇒ contagion ON 也**不得**进
//      `structured`（放宽只去掉 callee 传染，⛔ 不碰 `selfOk`）。
//   ④ **`analyzeStructure` 的缺省参数 = `false`（API 稳定性）**：不传 `contagion_relax` 的结果
//      必须与显式 `false` 逐项相同。⚠ 与 `lift-gen` 的 CLI 缺省 **ON** 是两件事（照 `s7_noret` 的口径）。
//   ⑤ **与 no-ret 放宽正交**：无 guest `ret` 的 self-ok 单元 U（`call H`）在
//      `(contagion=ON, noret=OFF)` 下也必须 structured；`(contagion=OFF, noret=ON)` 下也 structured
//      （今天的行为）；只有 `(OFF, OFF)` 才因传染被降级 ⇒ 两个开关互不代偿。
//
// ⑥ **真闭包 witness**（编译期有生成物时；`tests/ir/s7_contagion_roots.txt` + 两次生成）：
//   · W = **ON 档**里"structured 单元 `call i32 @lift_cc_<X>`，而 `<X>` ∈ **OFF 档** `[S7 downgrade]`"
//     的站点数：**OFF 档必须恰好 0**（闭包是闭的），**ON 档必须 > 0**，且至少一个 caller 自己在
//     OFF 档是"调用图传染"降级的（⇒ "不再因为调用图传染而降级" + 真的发了宿主 call）。
//   · N = ON 档 structured 单元的 `ret i32 <EA>` 目标 ∈ ON 的 `[S7 downgrade]` 集合的站点数：
//     断言 **ON > OFF**（实测 19 → 156）。⚠ OFF 不是 0（`jmp` 尾巴不参与闭包）⇒ ⛔ 不要改写成"OFF=0"。
//   ⛔ 断言全部是**集合判据**（读两份 criteria 的 downgrade 集合 + `.ll` 站点），不按 EA 写死。
//   ⛔ 缺 clang / 缺执行源 ⇒ 这一半不编译（合成那一半照跑；⛔ 不把整条用例变成 skip）。
//
// ★ 为什么用合成 `GenComponent`（不读 PE / `.lst` / clang）：判据是**分析器的结论**
//   （`structured` / `reason` / 站点账），运行期差分与五项指纹在放宽前后都绿（只影响派发密度）
//   ⇒ 红只能来自这里。夹具是 5 个单元 / 4 条静态 call / 2 条 `ret`，毫秒级。
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gen/lift_gen_emit.h"
#include "gen/lift_struct.h"
#include "check.h"
#include "runtime/insn.h"

#if defined(LIFT_S7_CONTAGION_WITNESS)
#include <fstream>
#include <iterator>
#endif

namespace {

using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::Reg;
using lift::aot::GenBlock;
using lift::aot::GenComponent;
using lift::aot::StructResult;

// 合成 EA（⛔ 与任何真实 guest 代码无关）。
constexpr std::uint32_t kF = 0x91000000u;   // 自身过（有 guest ret）：call H；call G；ret
constexpr std::uint32_t kG = 0x91100000u;   // 自身不过：`add esp,ecx`（变长栈）
constexpr std::uint32_t kH = 0x91200000u;   // 自身过：`ret`
constexpr std::uint32_t kF2 = 0x91300000u;  // 自身不过（`add esp,ecx` 在 call H 之后）
constexpr std::uint32_t kU = 0x91400000u;   // 无 guest ret（`call H`）⇒ ⑤ 的正交性
constexpr std::uint32_t kShimBegin = 0x7FFE0000u;
constexpr std::uint32_t kShimEnd = 0x7FFE8000u;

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
    // F：有 guest ret；两个静态 callee（H 自身过 / G 自身不过）。
    GenComponent f = mkComp(kF, {blockWith(kF, {mkCallRel(kF, 5, kH)}),
                                 blockWith(kF + 5u, {mkCallRel(kF + 5u, 5, kG)}),
                                 blockWith(kF + 10u, {mkRet(kF + 10u)})});
    // G：自身不过（变长栈）⇒ 无论放宽与否都不 structured。
    GenComponent g = mkComp(kG, {blockWith(kG, {mkAddEspReg(kG, 2, Reg::ECX)})});
    // H：可结构化。
    GenComponent h = mkComp(kH, {blockWith(kH, {mkRet(kH)})});
    return {f, g, h};
}

// 自身不过的 F2（call H 之后 `add esp,ecx` + ret）—— 只用于 case ③。
std::vector<GenComponent> fixtureSelfFail() {
    GenComponent f2 = mkComp(kF2, {blockWith(kF2, {mkCallRel(kF2, 5, kH)}),
                                   blockWith(kF2 + 5u, {mkAddEspReg(kF2 + 5u, 2, Reg::ECX)}),
                                   blockWith(kF2 + 10u, {mkRet(kF2 + 10u)})});
    GenComponent h = mkComp(kH, {blockWith(kH, {mkRet(kH)})});
    return {f2, h};
}

// 无 guest ret 的 U（call H；call G）—— 只用于 case ⑤（与 no-ret 放宽正交）。
//   ★ 必须带 `call G`（自身不过的 callee），否则 U 本来就不会被传染 ⇒ 这一用例恒绿（假绿）。
std::vector<GenComponent> fixtureNoRet() {
    GenComponent u = mkComp(kU, {blockWith(kU, {mkCallRel(kU, 5, kH)}),
                                 blockWith(kU + 5u, {mkCallRel(kU + 5u, 5, kG)})});
    GenComponent g = mkComp(kG, {blockWith(kG, {mkAddEspReg(kG, 2, Reg::ECX)})});
    GenComponent h = mkComp(kH, {blockWith(kH, {mkRet(kH)})});
    return {u, g, h};
}

StructResult analyze(const std::vector<GenComponent>& comps, bool noret_relax, bool contagion_relax) {
    std::map<std::uint32_t, std::uint32_t> entry_owner;
    for (const GenComponent& c : comps) {
        for (const std::uint32_t ea : c.entries) entry_owner.emplace(ea, c.root);
    }
    const std::set<std::uint32_t> dropped;
    return lift::aot::analyzeStructure(comps, entry_owner, dropped, kShimBegin, kShimEnd,
                                       /*iat=*/nullptr, noret_relax, contagion_relax);
}

// 缺省参数那一档（**API 缺省 = false**；`lift-gen` 的 CLI 缺省是 ON）。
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

#if defined(LIFT_S7_CONTAGION_WITNESS)
// =====================================================================================
// ⑥ 真闭包 witness：只读两份生成物（OFF / ON 各一趟）的集合与 `.ll` 站点
// =====================================================================================
struct ArmReadout {
    std::set<std::uint32_t> downgraded;  // `[S7 downgrade] <EA>` 的根
    std::uint64_t structurable = 0;
    std::uint64_t contagion = 0;
    std::uint64_t host_calls = 0;
};

bool readWholeFile(const std::string& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out->assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return true;
}

// 从 `lift-gen` 的 stderr 捕获里读三项：downgrade 集合 / structurable / callgraph contagion / host-call。
bool parseArm(const std::string& text, ArmReadout* a) {
    std::size_t pos = 0;
    bool saw_criteria = false;
    while (pos < text.size()) {
        const std::size_t eol = text.find('\n', pos);
        const std::string line = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? text.size() : eol + 1;
        const std::string tag = "[S7 downgrade] ";
        const std::size_t d = line.find(tag);
        if (d != std::string::npos) {
            // 行形状：`lift-gen: [S7 downgrade] <8 hex> reason=…`（EA 后紧跟空格）
            std::uint32_t ea = 0;
            if (std::sscanf(line.c_str() + d + tag.size(), "%8x", &ea) == 1) a->downgraded.insert(ea);
            continue;
        }
        const std::string ct = "[S7 criteria] unit roots=";
        if (line.find(ct) != std::string::npos) {
            unsigned long long roots = 0, self_pass = 0, structurable = 0, self_down = 0, contagion = 0;
            if (std::sscanf(line.c_str() + line.find(ct) + ct.size(),
                            "%llu self-pass=%llu structurable=%llu (self-downgrade=%llu - callgraph "
                            "contagion=%llu)",
                            &roots, &self_pass, &structurable, &self_down, &contagion) == 5) {
                a->structurable = structurable;
                a->contagion = contagion;
                saw_criteria = true;
            }
            continue;
        }
        const std::string st = "[S7 criteria/site accounts] ";
        if (line.find(st) != std::string::npos) {
            const std::size_t h = line.find("host-call=");
            if (h != std::string::npos) {
                unsigned long long v = 0;
                if (std::sscanf(line.c_str() + h + 10, "%llu", &v) == 1) a->host_calls = v;
            }
        }
    }
    return saw_criteria;
}

// `.ll`：`define i32 @lift_cc_<HEX>(…` 起到顶格的 `}` 为一份函数体。
std::map<std::uint32_t, std::vector<std::string>> parseFunctions(const std::string& ll) {
    std::map<std::uint32_t, std::vector<std::string>> funcs;
    std::uint32_t cur = 0;
    bool open = false;
    std::size_t pos = 0;
    while (pos < ll.size()) {
        const std::size_t eol = ll.find('\n', pos);
        const std::string line = ll.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? ll.size() : eol + 1;
        const std::string def = "define i32 @lift_cc_";
        if (line.compare(0, def.size(), def) == 0) {
            unsigned int hex = 0;
            if (std::sscanf(line.c_str() + def.size(), "%x", &hex) != 1) continue;
            cur = hex;
            open = true;
            continue;
        }
        if (!open) continue;
        if (!line.empty() && line[0] == '}') {
            open = false;
            cur = 0;
            continue;
        }
        funcs[cur].push_back(line);
    }
    return funcs;
}

// W：ON 档里 structured caller 的宿主 call，目标在 **OFF 档**降级集合里。
std::size_t countHostCallsAcrossRelax(const std::map<std::uint32_t, std::vector<std::string>>& funcs,
                                      const ArmReadout& on, const ArmReadout& off,
                                      std::set<std::uint32_t>* callers) {
    std::size_t n = 0;
    const std::string pat = "call i32 @lift_cc_";
    for (const auto& kv : funcs) {
        if (on.downgraded.count(kv.first) != 0) continue;  // caller 必须是 structured
        for (const std::string& line : kv.second) {
            const std::size_t p = line.find(pat);
            if (p == std::string::npos) continue;
            unsigned int hex = 0;
            if (std::sscanf(line.c_str() + p + pat.size(), "%x", &hex) != 1) continue;
            if (off.downgraded.count(static_cast<std::uint32_t>(hex)) == 0) continue;
            ++n;
            if (callers != nullptr) callers->insert(kv.first);
        }
    }
    return n;
}

// N：structured caller 的 `ret i32 <十进制 EA>`，目标在**本档**降级集合里。
std::size_t countDispatchToDowngraded(const std::map<std::uint32_t, std::vector<std::string>>& funcs,
                                      const ArmReadout& arm) {
    std::size_t n = 0;
    const std::string pat = "ret i32 ";
    for (const auto& kv : funcs) {
        if (arm.downgraded.count(kv.first) != 0) continue;
        for (const std::string& line : kv.second) {
            const std::size_t p = line.find(pat);
            if (p == std::string::npos) continue;
            const char* s = line.c_str() + p + pat.size();
            if (*s < '0' || *s > '9') continue;  // `ret i32 %rN` / `ret i32 -1` 之类不算
            const unsigned long long v = std::strtoull(s, nullptr, 10);
            if (v == 0 || v > 0xFFFFFFFFull) continue;
            if (arm.downgraded.count(static_cast<std::uint32_t>(v)) != 0) ++n;
        }
    }
    return n;
}
#endif  // LIFT_S7_CONTAGION_WITNESS

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "s7-contagion";

    const std::vector<GenComponent> comps = fixture();

    // ---- ① 显式 OFF：F 被 callee 传染 ⇒ 不 structured（= 今天的闭包）----
    {
        g_current_case = "s7-contagion/off";
        const StructResult off = analyze(comps, /*noret_relax=*/false, /*contagion_relax=*/false);
        std::printf(
            "off: structured=%zu (F=%d G=%d H=%d) · F.reason=%s · host=%llu dispatch=%llu\n",
            off.structured.size(), off.structured.count(kF) ? 1 : 0, off.structured.count(kG) ? 1 : 0,
            off.structured.count(kH) ? 1 : 0, reasonName(off, kF),
            static_cast<unsigned long long>(off.stats.call_sites_host),
            static_cast<unsigned long long>(off.stats.call_sites_dispatch));
        LIFT_CHECK(off.structured.count(kF) == 0);
        LIFT_CHECK(off.reason.count(kF) == 1 &&
                   off.reason.at(kF) == lift::aot::StructReason::CalleeCascade);
        LIFT_CHECK(off.contagious_from.count(kF) == 1 && off.contagious_from.at(kF) == kG);
        LIFT_CHECK(off.structured.count(kH) == 1);
        LIFT_CHECK(off.structured.count(kG) == 0);
        LIFT_CHECK(off.stats.call_sites == 2);
        LIFT_CHECK(off.stats.call_sites_host == 0);
        LIFT_CHECK(off.stats.call_sites_dispatch == 2);
    }

    // ---- ② 显式 ON：F 留在 structured；到 H 的站点 host、到 G 的站点仍 dispatch ----
    {
        g_current_case = "s7-contagion/on";
        const StructResult on = analyze(comps, /*noret_relax=*/false, /*contagion_relax=*/true);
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
        LIFT_CHECK(on.stats.call_sites_host == 1);      // F → H（按站点 structuredRoot 放行）
        LIFT_CHECK(on.stats.call_sites_dispatch == 1);  // F → G（G 仍不可结构化）
        LIFT_CHECK(on.stats.structured == 2);           // {F, H}
    }

    // ---- ③ 自身不过的单元：ON 也不进 structured ----
    {
        g_current_case = "s7-contagion/self-ok-still-required";
        const std::vector<GenComponent> sf = fixtureSelfFail();
        const StructResult on = analyze(sf, /*noret_relax=*/false, /*contagion_relax=*/true);
        std::printf("on/self-fail: structured=%zu (F2=%d) · F2.reason=%s\n", on.structured.size(),
                    on.structured.count(kF2) ? 1 : 0, reasonName(on, kF2));
        LIFT_CHECK(on.structured.count(kF2) == 0);
        LIFT_CHECK(on.reason.count(kF2) == 1 &&
                   on.reason.at(kF2) == lift::aot::StructReason::VarStack);
        LIFT_CHECK(on.structured.count(kH) == 1);
    }

    // ---- ④ `analyzeStructure` 缺省参数 = `false`（API 稳定性；CLI 缺省是 ON）----
    {
        g_current_case = "s7-contagion/default-is-off";
        const StructResult def = analyzeDefault(comps);
        const StructResult off = analyze(comps, /*noret_relax=*/false, /*contagion_relax=*/false);
        std::printf("default: structured=%zu same-as-off=%d\n", def.structured.size(),
                    static_cast<int>(def.structured == off.structured));
        LIFT_CHECK(def.structured == off.structured);
        LIFT_CHECK(def.reason.size() == off.reason.size());
        LIFT_CHECK(def.stats.call_sites_host == off.stats.call_sites_host);
        LIFT_CHECK(def.stats.call_sites_dispatch == off.stats.call_sites_dispatch);
    }

    // ---- ⑤ 与 no-ret 放宽正交（互不代偿）----
    {
        g_current_case = "s7-contagion/orthogonal-to-noret";
        const std::vector<GenComponent> nr = fixtureNoRet();
        const StructResult a = analyze(nr, /*noret_relax=*/false, /*contagion_relax=*/true);
        const StructResult b = analyze(nr, /*noret_relax=*/true, /*contagion_relax=*/false);
        const StructResult c = analyze(nr, /*noret_relax=*/false, /*contagion_relax=*/false);
        std::printf("noret: (contagion=on,noret=off) U=%d · (off,on) U=%d · (off,off) U=%d\n",
                    a.structured.count(kU) ? 1 : 0, b.structured.count(kU) ? 1 : 0,
                    c.structured.count(kU) ? 1 : 0);
        LIFT_CHECK(a.structured.count(kU) == 1);  // 传染放宽单独就够
        LIFT_CHECK(b.structured.count(kU) == 1);  // 今天的 no-ret 放宽（子集关系）
        LIFT_CHECK(c.structured.count(kU) == 0);  // 两个都关 ⇒ 传染降级
    }

#if defined(LIFT_S7_CONTAGION_WITNESS)
    // ---- ⑥ 真闭包 witness（只读两份生成物；⛔ 不按 EA 写死）----
    {
        g_current_case = "s7-contagion/real-closure-witness";
        const std::string crit_off = LIFT_S7_CONTAGION_CRITERIA_OFF;
        const std::string crit_on = LIFT_S7_CONTAGION_CRITERIA_ON;
        std::string text_off;
        std::string text_on;
        if (!readWholeFile(crit_off, &text_off) || !readWholeFile(crit_on, &text_on)) {
            lift_test::failf(__FILE__, __LINE__,
                             "打不开生成期读数（构建产物缺失？）`%s` / `%s`", crit_off.c_str(),
                             crit_on.c_str());
            return finish("lift-s7-contagion");
        }
        ArmReadout off;
        ArmReadout on;
        if (!parseArm(text_off, &off) || !parseArm(text_on, &on)) {
            lift_test::failf(__FILE__, __LINE__, "生成期读数里没有 `[S7 criteria]` 行");
            return finish("lift-s7-contagion");
        }
        std::string ll_off;
        std::string ll_on;
        if (!readWholeFile(LIFT_S7_CONTAGION_LL_OFF, &ll_off) ||
            !readWholeFile(LIFT_S7_CONTAGION_LL_ON, &ll_on)) {
            lift_test::failf(__FILE__, __LINE__, "打不开生成物 `.ll`（OFF / ON）");
            return finish("lift-s7-contagion");
        }
        const auto funcs_off = parseFunctions(ll_off);
        const auto funcs_on = parseFunctions(ll_on);
        std::set<std::uint32_t> across_callers;
        const std::size_t w_on = countHostCallsAcrossRelax(funcs_on, on, off, &across_callers);
        const std::size_t w_off = countHostCallsAcrossRelax(funcs_off, off, off, nullptr);
        const std::size_t n_on = countDispatchToDowngraded(funcs_on, on);
        const std::size_t n_off = countDispatchToDowngraded(funcs_off, off);
        std::printf(
            "witness: structurable %llu→%llu · contagion %llu→%llu · host-call %llu→%llu · "
            "W(off)=%zu W(on)=%zu · N(off)=%zu N(on)=%zu · units=%zu/%zu\n",
            static_cast<unsigned long long>(off.structurable),
            static_cast<unsigned long long>(on.structurable),
            static_cast<unsigned long long>(off.contagion),
            static_cast<unsigned long long>(on.contagion),
            static_cast<unsigned long long>(off.host_calls),
            static_cast<unsigned long long>(on.host_calls), w_off, w_on, n_off, n_on,
            funcs_off.size(), funcs_on.size());
        // ① 放宽真的放行了更多单元，且传染归零。
        LIFT_CHECK(on.structurable > off.structurable);
        LIFT_CHECK(off.contagion > 0);
        LIFT_CHECK(on.contagion == 0);
        LIFT_CHECK(on.host_calls > off.host_calls);
        // ② W = 新形状：OFF 档闭包闭着 ⇒ 0；ON 档必须出现，且 caller 里有 OFF 档的"传染降级"单元。
        LIFT_CHECK(w_off == 0);
        LIFT_CHECK(w_on > 0);
        bool saw_contagious_caller = false;
        for (const std::uint32_t caller : across_callers) {
            if (off.downgraded.count(caller) == 0) continue;
            // OFF 档降级 + ON 档 structured（上面的 skip 已经保证）⇒ 它就是"传染降级"那一类。
            saw_contagious_caller = true;
            break;
        }
        LIFT_CHECK(saw_contagious_caller);
        // ③ N = 派发出口形态：到"自身判据不过"的单元的 `ret i32` 站点明显变多（OFF 不是 0）。
        LIFT_CHECK(n_on > n_off);
    }
#endif  // LIFT_S7_CONTAGION_WITNESS

    g_current_case = "(none)";
    return finish("lift-s7-contagion");
}
