// emulator-lift · C1b-1（2026-12-16）：C1 U 例外 policy 的 pure 契约守卫 `lift-entry-model`
//
// ★ 判据（红了意味着什么）：
//   ① 唯一 policy（`src/gen/lift_entry_policy.h`）的 4 个 U 例外 root / kind 漂移；
//   ② 普通 D root 被误判成 U 例外，或 U root 被判成普通 D；
//   ③ 0x4BB51C 被误当作 root（它是 0x4BA890 内部的 entry）；
//   ④ policy 的 root 集合与逐个分类结果不一致（又冒出第二份真源）；
//   ⑤ 目标符号面（`lift_d_` / `u_`）的前缀或生成 helper 漂移（C1b-2+3 的稳定符号面；
//      C1b-1 只建立 helper，不改当前 `lift_cc_` 发射）。
// ⛔ 不读生成物 / 资产：只 include policy + name helper；缺资产不适用、不 skip。
// ⛔ C1b-1 只测 policy / 符号面；IR 形状断言留给 C1b-2+3。
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "gen/lift_entry_policy.h"
#include "gen/lift_gen_emit.h"

int main() {
    using namespace lift_test;
    using lift::aot::UExceptionKind;

    g_current_case = "lift-entry-model";

    struct ExpectRoot {
        std::uint32_t root;
        UExceptionKind kind;
        const char* tag;
    };
    // 用户 2026-12-16 裁定的 4 个 U 例外组件（整组件；kind 固定）。
    const ExpectRoot expected[] = {
        {0x0041389Au, UExceptionKind::Seh, "U-seh"},
        {0x00513B90u, UExceptionKind::Seh, "U-seh"},
        {0x004BA6B0u, UExceptionKind::Hook, "U-hook"},
        {0x004BA890u, UExceptionKind::Hook, "U-hook"},
    };
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sizeof(expected) / sizeof(expected[0])), 4);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::aot::kUExceptionCount), 4);

    for (const ExpectRoot& e : expected) {
        LIFT_CHECK(lift::aot::isUExceptionRoot(e.root));
        LIFT_CHECK(lift::aot::uExceptionKind(e.root) == e.kind);
        LIFT_CHECK(std::string(lift::aot::uExceptionTag(lift::aot::uExceptionKind(e.root))) == e.tag);
        LIFT_CHECK(std::string(lift::aot::entryNamePrefix(e.root)) == lift::aot::kUEntryPrefix);
        LIFT_CHECK(std::string(lift::aot::entryNamePrefix(e.root)) == "u_");
    }

    // policy 的 root 集合必须与逐项分类同源（唯一 4 个；不得多 / 少）。
    const std::set<std::uint32_t>& roots = lift::aot::uExceptionRoots();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(roots.size()), 4);
    for (const std::uint32_t r : roots) {
        LIFT_CHECK(lift::aot::isUExceptionRoot(r));
        LIFT_CHECK(lift::aot::uExceptionKind(r) != UExceptionKind::None);
    }
    for (const ExpectRoot& e : expected) {
        LIFT_CHECK(roots.count(e.root) == 1);
    }

    // 普通 D root 不得被误判；目标前缀是 `lift_d_`。
    LIFT_CHECK(!lift::aot::isUExceptionRoot(0x00401000u));
    LIFT_CHECK(lift::aot::uExceptionKind(0x00401000u) == UExceptionKind::None);
    LIFT_CHECK(std::string(lift::aot::entryNamePrefix(0x00401000u)) == lift::aot::kHostDEntryPrefix);
    LIFT_CHECK(std::string(lift::aot::entryNamePrefix(0x00401000u)) == "lift_d_");
    LIFT_CHECK(!lift::aot::isInUExceptionComponent(0x00401000u));
    LIFT_CHECK(lift::aot::isInUExceptionComponent(0x004BA890u));

    // 0x4BB51C 是 0x4BA890 的 entry，⛔ 不是 root。
    LIFT_CHECK(!lift::aot::isUExceptionRoot(0x004BB51Cu));
    LIFT_CHECK(lift::aot::uExceptionKind(0x004BB51Cu) == UExceptionKind::None);
    LIFT_CHECK(!lift::aot::isInUExceptionComponent(0x004BB51Cu));

    // entry 级判定必须查 owner 分量的 entries membership（合成容器；owner 由 generator 提供）。
    const std::vector<std::uint32_t> u_entries = {0x004BA890u, 0x004BAA33u, 0x004BB51Cu};
    const std::vector<std::uint32_t> d_entries = {0x00401000u, 0x00401010u};
    // 正例：0x4BB51C 在 0x4BA890 的 entries 中；root 自身也算 entry。
    LIFT_CHECK(lift::aot::isUExceptionEntry(0x004BB51Cu, 0x004BA890u, u_entries));
    LIFT_CHECK(lift::aot::isUExceptionEntry(0x004BA890u, 0x004BA890u, u_entries));
    LIFT_CHECK(lift::aot::isUExceptionEntry(0x004BAA33u, 0x004BA890u, u_entries));
    // 负例：非该 U owner 的 entry ⇒ false（不能只靠 "非零 EA + U owner"）。
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x00401000u, 0x004BA890u, u_entries));
    // 负例：普通 D owner 的 entry 不算 U 例外（即使把它传进任何容器）。
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x00401000u, 0x00401000u, d_entries));
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x004BB51Cu, 0x00401000u, d_entries));
    // 负例：U owner 但 ea 不在给定的 owner entries 中 ⇒ false（membership 真被检查）。
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x004BB51Cu, 0x004BA890u, d_entries));

    // 目标符号面：C1b-1 只定义 helper；当前 `genFunctionName` 仍是旧 `lift_cc_`（本批不切换发射）。
    LIFT_CHECK(lift::aot::genHostDEntryName(0x00401000u) == "lift_d_401000");
    LIFT_CHECK(lift::aot::genUEntryName(0x004BA890u) == "u_4BA890");
    LIFT_CHECK(lift::aot::entryNameFor(0x00401000u) == "lift_d_401000");
    LIFT_CHECK(lift::aot::entryNameFor(0x004BA890u) == "u_4BA890");
    LIFT_CHECK(lift::aot::genFunctionName(0x00401000u) == "lift_cc_401000");

    return finish("lift-entry-model");
}
