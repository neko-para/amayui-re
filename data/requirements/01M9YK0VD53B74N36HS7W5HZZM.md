# C2-x87 · D 体 x87 覆盖（HostCtx.cpu 派生 %cpu + 复用既有发射器）

- id: REQ-01M9YK0VD53B74N36HS7W5HZZM
- type: req
- status: done
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- verify: apps/emulator-lift/tests/CMakeLists.txt#proto-x87-lifted
- tags: [emulator-lift, aot, coverage, x87]

## 收什么

把 D 体对 x87 的生成期拒绝（`protoDabiNeedsCpuReason` 的 `opIsX87 → "x87"`）改为通用能力：含 x87 的 D body 在入口从 `%host → HostCtx.cpu → X86` 派生本地 `%cpu`，复用 U 体既有的 x87 发射器与 `void @lift_x87_sem(ptr %cpu, i32)`。不改 9 槽 live-in/out、40 B canonical、helper 签名、SEH/停机路径；不按 EA 特判。

## 落地（2026-12-16，已收口）

- 实现 `09ecdfb8`（feat）：共享 `dabi_cpu_needed_` / `noteDabiCpuUse()`，在 `emitX87`、`cpuGep`、`storeMemAt` 与 `emitString::noteWriteAt` 的实际 `%cpu` 使用点置位；`finalizeProtoV1` 按需从 `offsetof(HostCtx,cpu)` 派生局部 `%cpu`。x87 inline/helper 复用 U 发射器与 `@lift_x87_sem`；`!closure` / 单根语义未放宽。`LIFT_AOT_NOTE_WRITE=ON` 的 D body 不再引用未定义 `%cpu`。
- 生成器前置修复（x87 暴露，独立 commit）：`00083d14` S3 尾转候选跳过停机 op 块；`fcadda5d` `buildSsaGraph` / `computeGprLiveness` 不再把停机块的声明边当真（与发射器同源）；`c254420d` proto phi 回边 / self-edge 的 label 延迟到全部块发完后从 `edge_src_label_` 解析（`x87p_cont_*` 不能猜 `bb_<p>`）。cap：`39c1b7cf`（30 MiB）。
- 守卫：`tools/test/dabi-x87.test.mjs`（7 条；只守 x87 + 共享 prelude/flag + 上述生成器修复；跨类别门断言已删，SSE 文案计数归 C2-5 owner）；`dabi-fsgs.test.mjs` 的定位锚/文案同步；`proto-x87-lifted` 4 roots（inline / fsin / loop+x87 push / stop-ghost），直接运行 34 checks / 0 failures。
- 具名：`node --test tools/test/dabi-x87.test.mjs tools/test/dabi-fsgs.test.mjs` = 11 pass / 0 fail；`ctest -R '^(proto-x87-lifted|proto-fsgs-lifted|proto-dabi)$'` = 3/3。探针：ON 1,332 control `specialized=1144 skipped=188`（x87 桶 0）；全分量 7,320/1,011（`c254420d` 后；旧 7,322/1,009）。
- ON split=8：`split=8 functions=8331 bytes=190178958 max-bytes=23779047`；`--verify-split` OK；LLVM 23 verifier 8/8、Apple clang 17 产品构建通过。**修复前 Apple clang 17 segfault 的根因是非法 phi IR，不是编译器 bug**（旧 ON 8 份 verifier 12/8/11/75/16/5/5/49 条错误）。
- 指纹：boot-240 exit 0 / stop `00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0 / `sync-call=18/18/0` / `shim-shell-esp-bad=0`；SAVE10 `survived` / `plugin-exit @ 00498AE4` / `sync-call=60/60/0` / 无 `[sync-call]` 告警。`out` 已还原 OFF/split=8（max-part 19,280,851）；OFF 8 份 verifier 与 boot 指纹通过。
- 独立变更复审：`.tmp/v13-c2/x87-change-review.md` 与 `.tmp/v13-c2/x87-change-review-2.md` 均 ACCEPT-with-fixes；低优先注释/守卫归属修复已落；两轮临时变异均红并还原。

## 判据

- x87 原因桶归零；`eligible+skipped==requested`；此前 x87 root 无行消失；总 skip 变化写报告，不写死数字。
- 源码守卫 / `proto-x87-lifted` 改前红、改后绿；新 CTest 顶层 pure、缺 clang/node 走 77 skip。
- 真实 ON split=8 的 `--verify-split` / verifier / 构建 / boot-240 / SAVE10 指纹；超 30 MiB 停下交用户。
- 诊断保留；不加 mutation 条目（§5.3 默认）。

## 边界 / 剩余

- 不依赖 promotion/C1b/C3；未动 `aot/closure.txt`、4 U 例外、回调选择面、9 槽/268 B canonical、helper ABI。
- 未覆盖：非闭包单 root 的 x87 D body；`HostCtx.cpu == nullptr` 未加断言；`Fild/Fist` 非 16/32/64 位宽度、`Packed`/`Sse`、未登记 x87 仍按原门/trap。
- `computeFlagsLiveness` 等非本轮 SSA 消费者仍按结构声明边；`genBlockEdges` 未全局改（会把 OFF `functions` 8331→8339）。文档中的旧 x87 / 22 MiB 口径待父级统一。
