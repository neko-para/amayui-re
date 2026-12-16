# C2-x87 · D 体 x87 覆盖（HostCtx.cpu 派生 %cpu + 复用既有发射器）

- id: REQ-01M9YK0VD53B74N36HS7W5HZZM
- type: req
- status: doing
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- tags: [emulator-lift, aot, coverage, x87]

## 收什么

把 D 体对 x87 的生成期拒绝（`protoDabiNeedsCpuReason` 的 `opIsX87 → "x87"`）改为通用能力：含 x87 的 D body 在入口从 `%host → HostCtx.cpu → X86` 派生本地 `%cpu`，复用 U 体既有的 x87 发射器与 `void @lift_x87_sem(ptr %cpu, i32)`。不改 9 槽 live-in/out、40 B canonical、helper 签名、SEH/停机路径；不按 EA 特判。

## 现状（T0，2026-12-16）

- 全分量 skip 原因 x87 = 560；1,332 闭包根 = 170（闭包根最大类；S5=561 比 x87=560 多 1）。
- 状态权威面是 `X86.fpu`（经 `HostCtx.cpu`），不是 `HostCtx.state.f`；x87 不在 9 槽里。U1 的 fs/gs 已有同一 `%host → HostCtx.cpu` 先例。
- 设计分析：`.tmp/v13-c2/x87-analysis.md`；独立设计复审：`.tmp/v13-c2/x87-design-review.md`（GO-with-fixes，2026-12-16）。解除门后 x87 拒因桶应归零，但总 skip 下降量需重探（第二拒因/固定点翻转；T0 已见 11 行翻转）。

## 设计复审结论（2026-12-16）

- **GO-with-fixes（无 NO-GO）**；机制核实：`opIsX87` 84/84 在 `emitX87` 有 case；`%cpu` 无冲突；主/feeder/winmm/`callGuestSync` 入口均建立 `HostCtx.cpu`；权威面 `X86.fpu`；门同源。
- must-fix 纳入本实现：① 删 fail 文案/CLI help 的 x87 残留并同步 `dabi-fsgs.test.mjs`；② **不落 B1 临时 helper 子门**，inline+helper 合成一个功能改动；③ 修正估算（31.7 KB 是均值非上界；split>1 是 LPT 非 EA 贪心）；④ 补 `LIFT_AOT_NOTE_WRITE=ON` 与 `RegClass::Seg` 两条既有 `%cpu` 路径、入口补 `callGuestSync`；⑤ 文档/注释与 `make-x87-pe.mjs` 的 PE 字面量守卫。
- 源码守卫只有“门已放行 / prelude 存在”是改前红，其余为保留性断言；夹具的 stale `HostCtx.state.f` 哨兵改前红/改后绿。**不加 mutation 条目**是 §5.3 默认/已决，不是“读数/诊断类”理由（夹具守 guest 可见语义）。

## 实现状态（2026-12-16）

- 实现已回（未 commit）：10 文件（`lift_gen_emit.cpp` / `lift_gen.cpp` / `lift_gen_emit.h` / `CMakeLists.txt` + 新 `tools/test/dabi-x87.test.mjs`、`tools/make-x87-pe.mjs`、`tests/proto_x87_lifted.cpp`、`tests/ir/roots_x87.txt`、`tests/ir/lift_x87_stub.cpp` + `dabi-fsgs.test.mjs`）。共享 `dabi_cpu_needed_` / `noteDabiCpuUse()`；prelude 按需从 `offsetof(HostCtx,cpu)` 派生 `%cpu`；SSE/Packed/div/atomic/... 门保留；未加 helper 子门。
- 具名结果：`node --test tools/test/dabi-x87.test.mjs tools/test/dabi-fsgs.test.mjs` = 10 pass / 0 fail；`ctest -R '^(proto-x87-lifted|proto-fsgs-lifted|proto-dabi)$'` = 3/3；控制探针 1144/188（x87 桶 0）、全分量 7322/1009、无 WARNING；ON split=8 `max-part=23,777,452 B`，**超 22 MiB（23,068,672）708,780 B**，`--verify-split` EXIT=1；按指令停下，未构建 ON 产品、未跑 boot-240/SAVE10。
- 实现中附带修了既有 S3 尾转计数：`computeProtoTailCycleSites` 跳过含停机 op（Hlt/Int3/Int/Other/Invalid）的块（x87 放行后暴露的 `transferred=281 candidates=285`）；只此一 hunk，待变更复审确认。
- out 已恢复 OFF/split=8；`git diff --check` 0；工作树 5 M + 5 ??，未 commit。
- 待：独立变更复审；用户裁决 22 MiB 超限（提高 cap / 改 split / 暂不跑 ON 验证）；boot/SAVE 在 ON 可构建后补。

## 判据

- 探针：`x87` 原因桶归零、`eligible+skipped==requested`、每个此前 x87 root 要么 eligible 要么带非 x87 原因（无行消失）；总 skip 变化写报告，不写死数字。
- 源码守卫 `tools/test/dabi-x87.test.mjs`（x87 门已放行、D prelude 从 `offsetof(HostCtx,cpu)` 派生 `%cpu`、helper 仍收 X86 指针、无第二套 x87 门）与 CTest `proto-x87-lifted` 合成夹具（`HostCtx.state.f` 放陈旧哨兵、活值在 `cpu.fpu`；含 inline 与 helper root）：门放行/prelude 断言与夹具改动前红、改动后绿；保留性断言不作红面。
- 具名回归：`node --test tools/test/dabi-fsgs.test.mjs`（同步其 `return "x87"` 定位锚）、`ctest -R '^(proto-x87-lifted|proto-fsgs-lifted|proto-dabi)$'`。
- 真实 ON 生成后 `--verify-split`/max-part（超 22 MiB 停下交用户）；boot-240/SAVE10 指纹在 ON 形状可构建时按具名命令核对（不等 C2 全闭合）。
- 诊断保留；不加 mutation 条目（§5.3 默认；未来若满足三问另议）。

## 边界 / 不做

- 不依赖 promotion/C1b/C3。不动 `aot/closure.txt`、4 个 U 例外、回调选择面、`--proto-dabi*`、helper ABI、9 槽/268 B canonical。
- 未覆盖：`Fild/Fist/Fistp` 非 16/32/64 位宽度仍由 `unsupportedReasonOf` 保留拒绝；`Packed`/`Sse` 仍拒；未登记 x87 op 仍走 `emitTrap`。
