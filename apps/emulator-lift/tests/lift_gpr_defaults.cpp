// emulator-lift · **默认口径守卫**：`LIFT_AOT_GPR_SSA` / `LIFT_AOT_GPR_SSA_JOIN` 的声明默认值必须是 ON
//
// ★ 判据（红了意味着什么）：
//   `cmake/options.cmake` 里"cache 没有该项时 option() 用的值"被改成 OFF / 其他非 ON 值
//   ⇒ 默认构建形状悄悄退回 S0A0（不是语义错，但所有默认档读数 / 形状判据都失去前提）。
//   `_LIFT_AOT_GPR_SSA_DEFAULT` / `_LIFT_AOT_GPR_SSA_JOIN_DEFAULT` 与 option() 共用同一份值
//   ⇒ 改默认值一定会让这里红。
//
// ★ 为什么断言的是**声明默认值**、还额外看一次"首配实际值"：
//   显式 `-DLIFT_AOT_GPR_SSA=OFF -DLIFT_AOT_GPR_SSA_JOIN=OFF` 是**合法基线档**
//   （`docs/03-emulator/aot-gpr-ssa-evaluation.md` §10 的 A/B 口径；JOIN 硬依赖 SSA ⇒ 两个都要关）
//   ⇒ 断言当前值会让合法 opt-out 常红，那不是"默认档变了"的信号。
//   主判据 = 声明默认值（`_DEFAULT` 与 option() 共用）；另外当 cache 里**原本没有**该项
//   （`*_FROM_CACHE=OFF`，即本次真的用默认值）时，再断言实际值也是 ON —— 抓"option() 的直接默认
//   参数被硬改成 OFF、却没同步 `_DEFAULT`"的漂移。⛔ 不读 `CMakeCache.txt` 文本（脆判据）；
//   值由 CMake 以 compile definition 传进来。真 opt-out 时只打一行提示，不判红。
//
// ★ 档位 = **pure**（顶层无条件 `add_test`；毫秒级、零资产、不读 PE / `.lst` / clang）。
#include <cstdio>

#include "check.h"

#ifndef LIFT_TEST_GPR_SSA_DEFAULT
#error "LIFT_TEST_GPR_SSA_DEFAULT is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif
#ifndef LIFT_TEST_GPR_SSA_JOIN_DEFAULT
#error "LIFT_TEST_GPR_SSA_JOIN_DEFAULT is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif
#ifndef LIFT_TEST_GPR_SSA_ACTUAL
#error "LIFT_TEST_GPR_SSA_ACTUAL is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif
#ifndef LIFT_TEST_GPR_SSA_JOIN_ACTUAL
#error "LIFT_TEST_GPR_SSA_JOIN_ACTUAL is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif
#ifndef LIFT_TEST_GPR_SSA_FROM_CACHE
#error "LIFT_TEST_GPR_SSA_FROM_CACHE is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif
#ifndef LIFT_TEST_GPR_SSA_JOIN_FROM_CACHE
#error "LIFT_TEST_GPR_SSA_JOIN_FROM_CACHE is not wired (apps/emulator-lift/CMakeLists.txt)"
#endif

int main() {
    lift_test::g_current_case = "lift-gpr-defaults";

    // ★ 这两条是判据：默认值必须是 ON。改 `cmake/options.cmake` 的默认值 ⇒ 这里红。
    LIFT_CHECK(LIFT_TEST_GPR_SSA_DEFAULT == 1);
    LIFT_CHECK(LIFT_TEST_GPR_SSA_JOIN_DEFAULT == 1);

    // ★ cache 里原本没有这一项 ⇒ option() 本次用的就是默认值 ⇒ 实际值也必须是 ON。
    //   这条抓"option() 的直接默认参数被硬改成 OFF、却没有同步 `_DEFAULT` 变量"的漂移。
    if (LIFT_TEST_GPR_SSA_FROM_CACHE == 0) LIFT_CHECK(LIFT_TEST_GPR_SSA_ACTUAL == 1);
    if (LIFT_TEST_GPR_SSA_JOIN_FROM_CACHE == 0) LIFT_CHECK(LIFT_TEST_GPR_SSA_JOIN_ACTUAL == 1);

    // 显式 opt-out 是合法基线档：只提示"本次不是默认档"，⛔ 不判红。
    if (LIFT_TEST_GPR_SSA_ACTUAL == 0 || LIFT_TEST_GPR_SSA_JOIN_ACTUAL == 0) {
        std::printf(
            "note: 显式 opt-out（SSA=%d JOIN=%d）⇒ 本次构建不是默认档；"
            "声明默认值仍是 ON（本用例只守默认值）\n",
            static_cast<int>(LIFT_TEST_GPR_SSA_ACTUAL), static_cast<int>(LIFT_TEST_GPR_SSA_JOIN_ACTUAL));
    }

    return lift_test::finish("lift-gpr-defaults");
}
