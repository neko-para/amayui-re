# cjmp 实现报告 · A（D 体间接 `jmp` → 动态 HANDOFF）

日期：2026-12-14（本机 macOS arm64）
合同：`.tmp/cjmp/design.md` Q2/Q3/Q4；本轮**只做 A**，B（跳表 devirt）/ C（S5 4 个 call 站点）未做。
提交：`feat(lift): D-body indirect jmp becomes a dynamic HANDOFF instead of failing as computed jump`

## 改动（文件:符号）

- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:FnEmit::emitTerminator`（`case Op::Jmp` 的
  `dabi_ && op.kind != OpKind::Imm` 分支）：
  - 删除 `fail("proto-dabi v1: computed jump is out of scope")`；
  - 改为 `const std::string target = readValue(op);` →
    `emitProtoHandoff(target, HandoffKind::Dyn);`（复用已有的动态 HANDOFF 形状：
    `@lift_proto_handoff(ptr %host, i32 1)` + 9 槽 + `eip = target` + `{0x40000000, target}` 返回）；
  - 更新该分支过时注释（原「静态判据已经整类挡掉（computed jump）」已不成立；现在挡住过它的就是
    这条 `fail`，且明确不做跳表 devirt）。
  - ⛔ `structure_.jmptab_devirt` 分支未动（B 不在本轮）。
- `tools/test/dabi-jmp-handoff.test.mjs`（新增，pure/gate 源码形状守卫，2 条）：
  1. `emitTerminator` 的 D 体间接 jmp 分支必须 `readValue(op)` → `emitProtoHandoff(target, HandoffKind::Dyn)`，
     不得出现 `fail(`，源文本不得再有 `computed jump is out of scope`；
  2. `dabiUnsupportedReason` / `protoDabiNeedsCpuReason` 不得出现 `Op::Jmp`（静态判据面不看 Jmp）。
  - ⛔ 未加 `tools/mutate-check.mjs` mutation 条目（按任务与 §10 三问）。

### skip 判据核实（未改 `dabiUnsupportedReason`）

- `FnEmit::dabiUnsupportedReason(bool closure) const` 只查：单 entry/单 block/末条 `ret`（非闭包）、intrinsic root /
  shim 桩页 / host-hook / plugin-init 块入口、段寄存器、`protoDabiNeedsCpuReason`；**没有 `Op::Jmp` 分支**。
- `protoDabiNeedsCpuReason` 只查 `Call`（非闭包）/SSE/Packed/x87/停机类/Div·Idiv/移位/cmpxchg/原子/rep/fs·gs；
  **没有 `Op::Jmp`**。
- 改动前 `rg "computed jump" apps/emulator-lift/src apps/emulator-lift/tests tools/test` 只有
  `lift_gen_emit.cpp:6292`（注释）与 `:6294`（fail）。computed-jump 的 skip 来自 P3.5 探针发射调用
  `emitTerminator` 后 `probe.failed()` 把 `probe.failWhy()` 记进 `round_skips`（`:11649-11678` 一带）；
  改掉发射器的 fail 后该类 skip 消失，未通过"放行开关"或改 `dabiUnsupportedReason` 绕过。
- 新守卫测试 2 把「静态判据不看 `Op::Jmp`」钉成形状断言。

## 守卫变异红（原文）

变异：把 `emitTerminator` 的 D 体间接 jmp 分支改回旧 `fail`：

```cpp
if (dabi_ && op.kind != OpKind::Imm) {
    // ★ P3.5：**计算跳转在 D 体里没有形状** —— `@lift_dyn` / `ret i32 <运行期 EA>` 都是
    //   老（U-ABI）出口（i32 返回 + `%cpu`）。静态判据已经整类挡掉（`computed jump`），
    //   这里只是兜底：宁可点名 fail（分类探针会把这个根退回普通 thunk），⛔ 不许发非法 IR。
    fail("proto-dabi v1: computed jump is out of scope");
    break;
}
```

`node --test tools/test/dabi-jmp-handoff.test.mjs` 退出码 1（全文留档 `.tmp/cjmp/guard-mutation-red.txt`）：

```
✖ D 体间接 jmp 发动态 HANDOFF（Dyn），不再 fail 为 computed jump (2.263583ms)
✔ 静态判据面不看 Op::Jmp（挡住 computed jump 的只有发射器） (0.510917ms)
ℹ tests 2
ℹ suites 0
ℹ pass 1
ℹ fail 1
ℹ cancelled 0
ℹ skipped 0
ℹ todo 0
ℹ duration_ms 79.12

✖ failing tests:

test at tools/test/dabi-jmp-handoff.test.mjs:111:1
✖ D 体间接 jmp 发动态 HANDOFF（Dyn），不再 fail 为 computed jump (2.263583ms)
  AssertionError [ERR_ASSERTION]: D 体间接 jmp 必须用 readValue(op) 取运行期 target
      at TestContext.<anonymous> (file:///Users/nekosu/Documents/Projects/amayui-re/tools/test/dabi-jmp-handoff.test.mjs:118:10)
      ...
    code: 'ERR_ASSERTION',
    actual: -1,
    expected: -1,
```

还原后 `cmp` 全文一致，`node --test` 重新绿（2/2）。变异期间只改工作树、跑完已逐字节还原；未改永久文件。

## 具名回归（OFF 产品档）

- `cmake --build out --target emulator-lift-gen lift-proto-rep-lifted`（`apps/emulator-lift`）⇒ **rc=0**
  （6 步：`lift_gen_emit.cpp.o` → `liblift-build.a` → `emulator-lift-gen` → `lift-proto-rep-lifted` → clang → 链接）。
- `ctest --test-dir out -R '^(proto-rep-lifted|proto-dabi|lift-closure-unsplit|lift-aot-ir-verify)$' --output-on-failure`
  ⇒ **4/4 passed**（`proto-dabi` / `proto-rep-lifted` / `lift-aot-ir-verify` / `lift-closure-unsplit`）。
- `node --test tools/test/dabi-jmp-handoff.test.mjs` ⇒ **2/2 pass**（改后；变异版见上）。
- 未跑全量（按任务与 §18）。

## ON 全闭包（改前 / 改后）

命令（改后）：

```bash
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-1332.txt \
  --label cjmp-a --split 1 --hard-timeout 3600 --stats
```

读数：`.tmp/v13-onmac/cjmp-a-result.txt` / `cjmp-a.build.log` / `cjmp-a.log`；
改前基线：`.tmp/v13-onmac/on-unsplit-result.txt` / `on-unsplit.build.log`（同一根集 1332，split=1）。

| 项 | 改前（on-unsplit） | 改后（cjmp-a） |
|---|---:|---:|
| `proto-dabi: specialized` | **714** | **797** |
| `proto-dabi: skipped` | **618** | **535** |
| `computed jump is out of scope` | **74** | **0** |
| `proto-dabi-handoff-sites` dyn（total） | 220 (220) | **302 (302)** |
| `table_lookups` / `hits` | 1,749,554 / 1,749,554 | **1,749,827 / 1,749,827** |
| `table_entries` / `misses` | 34,161 / 0 | 34,161 / **0** |
| `stop_ea` / frames | 00498AE4 / 240 | 00498AE4 / **240** |
| arena in_use / peak / surfaces | 108595152 / 108595152 / 21 | 108595152 / 108595152 / **21** |
| `oracle` / verdict | green / ok | **green / ok** |

`lift-gen --check` 仍过：`roots=1332 ... blocks=74664 tables=70 passes=2 ... => PASS`（`cjmp-a.build.log:1029`）。

### skip 直方图（改前 → 改后）

| skip 原因（按根首错） | 改前 | 改后 |
|---|---:|---:|
| fs:/gs memory operand | 234 | 234 |
| x87 | 152 | 152 |
| S5 call site matches no migrated shape | 111 | 101 |
| **computed jump is out of scope** | **74** | **0** |
| div/idiv #DE stop | 29 | 29 |
| guest atomic RMW | 4 | 4 |
| D-D site touches canonical before the call | 9 | 9 |
| **S5/B guest-call resume outside component / not dispatchable** | 0 | **1** |
| MMX/SSE packed / intrinsic root / segment register / non-lock cmpxchg / SSE | 各 1（合计 5） | 各 1（合计 5） |
| 合计 | **618** | **535** |

### 与设计外推的偏差（如实记）

- 设计外推 A 后 `specialized≈787 / skipped≈545`（72-73 个 computed 根放行）。实测 **797 / 535**：
  - 74 个 computed-jump 根中 **72 个**转 specialized；**2 个仍 skip，但原因已不是 computed jump**：
    - `0x4B92F0`：`S5: call site 0x4B9373 matches no migrated shape`（`0x4B9373` = `call PostMessageA`）。
      与设计说的「按 EA 顺序首个是 `0x4B95D3`」不同，实际探针先撞到 `0x4B9373`；**仍 skip、S4a 仍不可用**。
    - `0x418CC0`：`S5/B: guest-call resume 0x418E00 is outside the component and is not a dispatchable entry @ 0x00418DFB`
      （`0x418DFB` = `call __CxxThrowException@8`，紧随其后的 `0x418E00` 是表/数据，不是派发表入口）。
      这是设计未点名的**另一个隐藏下游 S5 阻挡**（与 WndProc 同形：computed jump 修好后露出下一层失败）。
  - 另外 **11 个原本 S5 skip 的根**（`0x478370`、`0x48AC40`、`0x490010`、`0x4A2BA0`、`0x4B8D00`、
    `0x4EE040`、`0x4EE07A`、`0x4F110F`、`0x4F1644`、`0x4F388F`、`0x5040E1`）转了 specialized：
    它们的调用站点指向 74 根里的 `j_*` import thunk（例如 `0x478398` → `call j_D3DXCreateTextureFromFileInMemory`，
    其 thunk `0x4BC2C0` 现在是 D root），调用形状从 S5 未匹配变成 D→D。
  - 净变化 = 72（computed 根）+ 11（原 S5 根）= **+83** ⇒ 714+83 = **797**，618−83 = **535**。
    这是 A 的连带收益，不改判据，只如实记录。

### 生成物形状抽检（ON，`apps/emulator-lift/out/aot/lift_aot.ll`）

- `@g_4BC2C0_s`（IAT thunk 根）、`@g_48E620_s`（`jmp eax`）、`@g_4E7594_s`：定义体内
  `call void @lift_proto_handoff(ptr %host, i32 1)` 均 **1** 处；`@lift_dyn` 调用 **0**；`switch i32` **0**
  （确认 A 只发动态 HANDOFF，没有顺手做 B 的 local switch）。
- `proto-dabi-handoff-sites` 的 `dyn` 桶 220 → **302**（funnel 计数，唯一来源按 kind 分桶）。

### 收尾

- 已跑 `bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore-cjmp-a`；
  `apps/emulator-lift/out/CMakeCache.txt`：`LIFT_AOT_PROTO_DABI=""`、`LIFT_AOT_PROTO_DABI_FILE=""`、
  `LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`。
- `git status --porcelain` 仅：`M apps/emulator-lift/src/gen/lift_gen_emit.cpp`、
  `?? tools/test/dabi-jmp-handoff.test.mjs`（提交后即这两件进提交；未动 `data/**`、`docs/**`、`corpus/**`、`out-user/`、需求树）。

## 没做

- **B：D 体内跳表 devirt**（`structure_.jmptab_devirt` 命中且 case 全 local ⇒ D 体内 `switch`，default 动态 HANDOFF）。
  本轮 D 体对所有间接 jmp（含跳表）一律发动态 HANDOFF，local case 会经 trampoline → `pd_old` → U 旧体；
  这是 A 的预期代价，不是 bug。B 需补 `buildSsaGraph` / `preds_` / `noteGuestEdge` 与 `mustDispatchAt` 等保护。
- **B2：同表 secondary-site**（`4E75AA/4E7B44/4E7B76/4E7BE3`）与 `4E7939` 的 devirt key 扩展。
- **C：S5 的 4 个 WndProc call 站点迁移**（以及实测暴露的 `0x4B9373 PostMessageA`、`0x418DFB __CxxThrowException@8`）。
- 加 mutation 条目（§10 三问不满足；按要求未加）。
- 未跑全量 `ctest` / `pnpm test` / `pnpm verify`（只跑具名用例与 ON 全闭包 iterate）。

## 风险

1. **动态 target 的运行期前提**：`jmp reg/mem` 的 target 必须是派发表入口或 shim 桩；否则 trampoline 响亮停
   （与 U 路径 `lift_dyn` miss 同档）。生成期没有、也不应假设所有动态 target 可派发；本改动未放宽这一点。
2. **A 的语义形状**：每个执行的间接 jmp 回 trampoline 一次（本帧放弃，9 槽 + eip 提交），随后若 target 是
   D 分量内非 root 块，会转 `pd_old` 进 U 旧体；因此跳表 local case 丢掉 D 体收益，等 B 恢复。
   与 U 路径的差异是计数面（`table lookups` 1,749,554 → 1,749,827，boot-240 多 273 次；`insns` 也有抖动，
   不作判据）。
3. **新暴露的 skip**：`0x418CC0` 从 computed jump 变为 S5/B resume 不可派发；`0x4B92F0` 仍 S5 skip（首个站点
   0x4B9373）。二者都不再计入 computed jump，但都不是 D 入口；S4a 同步路径仍不可用。后续 C 需要把
   `0x418CC0` 的 `__CxxThrowException@8` 续延与 `0x4B92F0` 的 `PostMessageA` 等站点一并纳入裁决。
4. **11 个原 S5 根的连带放行**依赖 j_* thunk 变成 D root；这是 D→D 分类的正常结果，但若后续 B/C 改变
   根集或 A 的 target 策略，需重新观察这一批根的 specialized 稳定性。
5. 守卫是**源码形状**判据（按标识符/字面量），换写法可绕过；运行期正确性仍以 ON 全闭包指纹与
   `proto-dabi-handoff-sites` 读数为准。未加 mutation 条目，故只有本轮手工变异记录证明它会红。
