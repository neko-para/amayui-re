# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# Shape A · T1b：`emulator-lift-closure`（**构建期 host tool**：census + PE → `closure.txt`）
# ★ 职责只有一件：把"实际执行过的块 EA 集合"（census）+ PE 字节 ⇒ **分量根**（入库件
#   `aot/closure.txt`）。⛔ 不发射 IR、⛔ 不改解释器、⛔ 不跑游戏（census 由既有解释器产出）。
# ★ 为什么与 `emulator-lift-gen` 分开：生成 `closure.txt` 是**改入库件**的写路径，只该在
#   "重新跑一次 census"时发生；`lift-gen` 是每次构建都跑的读路径（roots → `.ll`）。
#   两者共用 `.text` 判据与 hex 文法（`src/aot/lift_aot_text.h`），⛔ 不写第二份。
# ★ 位置与告警口径同上面两个 target（`if(LIFT_BUILD_TESTS)` 之前、不加任何 `-W` / `/W` 覆盖）。
# ★ 为什么要带 `lift_gen_emit.cpp`：`genBranchTarget`（`jmp/jcc/call rel32` 目标 = ea+len+imm32 回绕）
#   只有**一份**实现，就在那份文件里。⛔ 不许在本工具里再写一遍（两份判据必然漂）。
# =====================================================================================
add_executable(emulator-lift-closure src/aot/closure_build.cpp src/aot/lift_gen_emit.cpp)
target_link_libraries(emulator-lift-closure PRIVATE emulator-lift-runtime)
