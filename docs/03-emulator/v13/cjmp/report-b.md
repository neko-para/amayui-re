# cjmp 实现报告 · B（D 体跳表 devirt）

日期：2026-12-14（本机 macOS arm64）
合同：`.tmp/cjmp/design.md` Q2(B) / Q3 / Q4；前置 A 已落 `c337331a`（HEAD 起点 `854e8cdf`）。
本轮只做 **B**；C（S5 WndProc call 站点）与 B2（同表 secondary-site 扩展）未做。
提交：**`bb8de21a`** `feat(lift): D-body jump-table local cases become an in-function switch (default dynamic HANDOFF)`
（只含产品 + 测试 3 个文件；未动 `data/**` `docs/**` `corpus/**` `out-user/**`）。

## 改动（文件:符号）

- `apps/emulator-lift/src/gen/lift_gen_emit.cpp`
  - 新增 `FnEmit::protoDevirtCases(std::uint32_t site) const`（类内声明 + `localBlockEdge` 后定义）：
    **B 的唯一判据**。查 `structure_.jmptab_devirt.find(site)`；未命中 / 空表 / 任一 case 不在
    `comp_.blocks` 或 `localBlockEdge(item)` 为假 ⇒ `nullptr`（整站保持 A 的动态 HANDOFF）。
    `localBlockEdge` 覆盖了设计点名的 `mustDispatchAt` / intrinsic / dropped 保护（以及 shim 桩页 /
    `--no-s7`）；比父级原话「all item in `comp_.blocks`」多了后一类保护，但都是设计 Q2(B) 第 2 条
    要求的回退面，失败时整站回退动态 HANDOFF，不会产生非法 `%bb_<EA>`。
  - `FnEmit::buildSsaGraph()`：对 `dabi_` 的、末条为非立即数 `Jmp` 的块，若
    `protoDevirtCases(last.ea)` 命中，把每条 local case 作为真实 SSA 边加入
    `succs_[ea].insert(item)` / `preds_[item].insert(ea)`。⇒ 目标块 `emitProtoPhi` 的
    incoming 含 switch 边（单前驱时也走前驱出口快照，而不是静默落回 `v1EntryValue`）。
    `genBlockEdges` 与 U 路径未改。
  - `FnEmit::emitTerminator()` 的 `dabi_ && op.kind != OpKind::Imm` 分支：先 `readValue(op)`；
    若 `protoDevirtCases(in.ea)` 命中则发
    `switch i32 <target>, label %pd_jmptab_fb_<id> [`，case 为
    `i32 <item>, label %bb_<item>`（逐 case `noteGuestEdge(item)`），
    `default` 块发 `emitProtoHandoff(target, HandoffKind::Dyn)`（动态 HANDOFF = 9 槽 + eip，返回
    `{0x40000000, target}`）；未命中 / 非全 local 仍走原 A 的动态 HANDOFF。
- `apps/emulator-lift/src/gen/lift_gen_emit.h`：更新 `GenStructure::jmptab_devirt` 的注释（U 默认边
  `@lift_dyn`，D 默认边动态 HANDOFF；D 整站回退到动态 HANDOFF）。
- `tools/test/dabi-jmp-handoff.test.mjs`（扩展，原 2 条 → 5 条；未加 mutation 条目）：
  1. 原「D 体间接 jmp 发动态 HANDOFF」保持不变；
  2. 原「静态判据面不看 `Op::Jmp`」保持不变；
  3. 新增：D 体间接 jmp 分支先查 `protoDevirtCases(in.ea)`，发 `switch i32`、case 为
     `i32(i32c(item)) -> %bb_<hexEa(item)>`、每条 case `noteGuestEdge(item)`、default 块在 switch
     之后定义且走 `emitProtoHandoff(target, HandoffKind::Dyn)`、分支内无 `fail(`、devirt if 之后
     仍有动态 HANDOFF 落空分支；
  4. 新增：`protoDevirtCases` 判据含 `jmptab_devirt.find(site)`、未命中/空表回退、`comp_.blocks`
     检查、`localBlockEdge(item)`；
  5. 新增：`buildSsaGraph` 里 D 体跳表 devirt 块调用同一判据并把 `succs_[ea].insert(item)` /
     `preds_[item].insert(ea)` 补进图。

## 守卫变异红

原文与失败断言留档：`.tmp/cjmp/guard-b-mut1-red.txt` / `.tmp/cjmp/guard-b-mut2-red.txt`。
两次均只临时改工作树、跑完 `cmp` 全文还原（脚本 `finally` 断言 byte-exact），未改永久文件，未构建。

1. **去掉 devirt 分支（改成直接动态 HANDOFF）**：`node --test tools/test/dabi-jmp-handoff.test.mjs`
   ⇒ **exit 1**（5 条中 1 条失败）：
   ```
   ✖ D 体跳表 devirt：命中全 local 表发函数内 switch（local case + default 动态 HANDOFF）
     AssertionError [ERR_ASSERTION]: D 体间接 jmp 分支必须先用 protoDevirtCases(in.ea) 查全 local 的 jmptab_devirt 表
   ```
2. **default 块改成 `fail("mutation: default fail")`**：同命令 ⇒ **exit 1**（同一测试里两条断言红）：
   ```
   AssertionError [ERR_ASSERTION]: switch 的 default 块必须走动态 HANDOFF
   AssertionError [ERR_ASSERTION]: ... doesNotMatch /fail(/ ...
   ```
还原后 `node --test` 重新 **5/5 pass**。

## 具名回归（OFF 产品档，`--restore-off` 之前与之后各核一次）

- 构建：`cmake --build out --target emulator-lift-gen lift-proto-rep-lifted` ⇒ rc=0。
- `ctest --test-dir out -R '^(proto-rep-lifted|proto-dabi|lift-closure-unsplit|lift-aot-ir-verify)$' --output-on-failure`
  ⇒ **4/4 passed**（`proto-dabi` / `proto-rep-lifted` / `lift-aot-ir-verify` / `lift-closure-unsplit`）。
- `node --test tools/test/dabi-jmp-handoff.test.mjs` ⇒ **5/5 pass**。
- 收工 `bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore-cjmp-b` ⇒ configure_exit=0 /
  build_exit=0；`apps/emulator-lift/out/CMakeCache.txt` 回到 `LIFT_AOT_PROTO_DABI=""`、
  `LIFT_AOT_PROTO_DABI_FILE=""`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`。
  收工后再次跑上述 4 条 ctest 与守卫：**4/4**、**5/5**。
- 未跑全量 `ctest` / `pnpm test` / `pnpm verify`（按 §18 与任务要求）。

## ON 全闭包（改前 A / 改后 B）

命令（B）：

```bash
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-1332.txt \
  --label cjmp-b --split 1 --hard-timeout 3600 --stats
```

读数：`.tmp/v13-onmac/cjmp-b-result.txt` / `cjmp-b.build.log` / `cjmp-b.log`；
改前基线：`.tmp/v13-onmac/cjmp-a-result.txt` / `cjmp-a.build.log`（同根集 1332，split=1）。
（B 的 result 记 `git_dirty=1`、`git_head=854e8cdf`：运行发生在提交前，工作树含本轮改动。）

| 项 | 改前（A，cjmp-a） | 改后（B，cjmp-b） |
|---|---:|---:|
| `proto-dabi: specialized` | **797** | **797** |
| `proto-dabi: skipped` | **535** | **535** |
| `computed jump is out of scope` | 0 | **0** |
| `proto-dabi-handoff-sites` dyn / total | 302 / 302 | **302 / 302** |
| `table_entries` / `misses` | 34,161 / 0 | **34,161 / 0** |
| `table_lookups` / `hits` | 1,749,827 / 1,749,827 | **1,750,948 / 1,750,948** |
| `stop_ea` / frames / run_exit | 00498AE4 / 240 / 0 | **00498AE4 / 240 / 0** |
| arena in_use / peak / surfaces | 108595152 / 108595152 / 21 | **108595152 / 108595152 / 21** |
| `oracle` / verdict | green / ok | **green / ok** |
| `lift-gen --check` | PASS | **PASS**（`cjmp-b.build.log:912`，roots=1332 blocks=74664 tables=70 passes=2） |

### skip 直方图（按根首错；A → B 完全相同）

| skip 原因 | 改前 | 改后 |
|---|---:|---:|
| fs:/gs memory operand | 234 | 234 |
| x87 | 152 | 152 |
| S5 call site matches no migrated shape | 101 | 101 |
| div/idiv #DE stop | 29 | 29 |
| D-D site touches canonical before the call | 9 | 9 |
| guest atomic RMW (C2 gate) | 4 | 4 |
| S5/B guest-call resume outside component / not dispatchable | 1 | 1 |
| MMX/SSE packed / SSE / intrinsic root / non-lock cmpxchg / segment register | 各 1（合计 5） | 各 1（合计 5） |
| 合计 | **535** | **535** |

### D 体 switch 站点数（从 ON 的 `out/aot/lift_aot.ll` 生成物读）

在 `@g_<EA>_s` 内按 `switch i32 ..., label %pd_jmptab_fb_...`（D 体 devirt 的 switch 形状）计数：

- **D 体 jmptab switch：2 个站点 / 2 个函数 / 5 个 case**
  - `@g_4E4BF0_s`：块 `bb_4E4D48`（site 0x4E4D48，表 0x4E4E2C），**3 个 local case**；
  - `@g_4E78E0_s`：内联续接块 `st_done_1`（site 0x4E7ABF，表地址 0x4E7BEC），**2 个 local case**。
  - 注意：`4E78E0@4E7939` 本身无 devirt key（设计 Q1.2/Q2），仍由 A 的 default 动态 HANDOFF；
    但同一 root 内还有 `0x4E7ABF`（表 `0x4E7BEC`）这个**有 key 的站点**，B 对所有站点统一生效，
    所以该 root 的 D 体出现了一个 switch。这符合「对同一 root 内所有 `jmptab_devirt` 站点统一生效」。
  - 改前 A 报告已核：D 体 `switch i32` = **0**（A 只发动态 HANDOFF）。
- U 旧体（`@lift_cc_<EA>` 内的 `%jmptab_fb_` switch）本次仍有 **63 站点 / 52 函数 / 576 case**；
  U 路径代码未改动（`genBlockEdges` 与 `emitTerminator` 的非 `dabi_` 分支一行未动）。
- 生成物片段留档：`.tmp/cjmp/b-d-switch-excerpt.txt`（含 switch case 与 default 块开头）：
  ```llvm
  === @g_4E4BF0_s ===
    switch i32 %t381, label %pd_jmptab_fb_0 [
    i32 5131599, label %bb_4E4D4F
    i32 5131623, label %bb_4E4D67
    i32 5131635, label %bb_4E4D73
    ]
  pd_jmptab_fb_0:
    call void @lift_proto_handoff(ptr %host, i32 1)
  === @g_4E78E0_s ===
    switch i32 %t513, label %pd_jmptab_fb_2 [
    i32 5143548, label %bb_4E7BFC
    i32 5143592, label %bb_4E7C28
    ]
  pd_jmptab_fb_2:
    call void @lift_proto_handoff(ptr %host, i32 1)
  ```
- case 值十进制换算即 `0x4E4D4F / 4E4D67 / 4E4D73` 与 `0x4E7BFC / 4E7C28`；
  `4E4BF0` 表的 4 个 item 中只有 3 个是 local，`4E78E0` 对应表的 4 个 item 中只有 2 个 local，
  其余表项走 default 动态 HANDOFF。

### 运行期计数不是稳定判据（如实记录）

- 当前机器 load 高；为确认 `table lookups` 变化是否来自 B，使用**同一个 ON 二进制**再跑一次
  `--label cjmp-b-rerun --no-build --stats`（不改代码、不重建）：
  - `table_lookups`：1,750,948（cjmp-b） vs **1,750,616**（cjmp-b-rerun）；
  - `dispatches`：742,233 vs **734,644**；`heap_blocks`：6665 vs **6666**；
  - `insns`：700,135,882 vs 700,268,877（本就不作判据）。
  ⇒ 在本次负载下，**lookups / dispatches / heap_blocks 同一二进制两次运行就不同**，不能把
  「1,749,827 → 1,750,948」归因于 B 的语义变化。稳定可比的是语义指纹：exit=0、frames=240、
  stop=00498AE4、arena 三元组（108595152 / 108595152 / 21）、table misses=0（两次 B 均相同）。
- 本次只做正确性 + 结构计数（任务要求），未做墙钟 A/B。

## 没做

- **C**：S5 的 WndProc call 站点迁移（含 `0x4B9373 PostMessageA`、`0x418DFB __CxxThrowException@8`
  以及设计列的 4 个站点）。`0x4B92F0` 仍因 S5 skip、`0x418CC0` 仍因 S5/B resume skip；未改 skip 判据。
- **B2**：同表 secondary-site（`4E75AA/4E7B44/4E7B76/4E7BE3`）与 `4E7939` 的 devirt key 扩展；
  它们仍由 A 的动态 HANDOFF 支持。
- 加 mutation 条目（按要求与 §5.3/§16 不加；只手工实测两次红）。
- 未跑全量 `ctest` / `pnpm test` / `pnpm verify`；未改需求树、`docs/**`、`corpus/**`、`out-user/`。

## 风险

1. **运行期计数噪声**：`table_lookups` / `dispatches` / `insns` 在相同 ON 二进制两次运行间就变化
   （见上）。本轮不能给出「B 降低/提高 lookups」的结论；只看结构与语义指纹。若后续要判收益，
   需独占机器、交错重复并只用确定性结构计数（switch 站点 / 生成物尺寸）或等稳定环境。
2. **B 的覆盖边界**：只覆盖 `jmptab_devirt` 有 key 且全部 case 可直连的站点。`4E7939`（无 key）、
   4 个同表 secondary-site、`0x4B92F0`（S5 skip）与 `0x418CC0`（S5/B resume skip）仍不在 D 体内
   switch；它们要么走 A 的动态 HANDOFF，要么整根未 specialized。C/B2 之前别把这些读数当 B 的遗漏。
3. **回退粒度**：任一 case 不可直连（钩子 / intrinsic / dropped / 桩页 / `--no-s7`）⇒ **整表**回退
   动态 HANDOFF（⛔ 不会让 switch 指向不存在的 `%bb_<EA>`）。这会损失该表的 D 体收益，但语义安全。
4. **phi / 标签依赖**：B 依赖 `buildSsaGraph` 的 case 边与 `noteGuestEdge(item)` 记录实际 IR 源 label；
   `4E78E0` 的 switch 就在内联续接块 `st_done_1` 里（不是 `bb_<site>`）。本次 ON 构建 clang 全绿，
   但以后若改发射顺序 / 内联标签，需重跑 ON 并检查 phi 是否仍能指向正确源 label。
5. **守卫是源码形状判据**：按标识符 / 字面量匹配，换写法可以绕过；它是「静默丢失 B 形状」的闸，
   不替代 ON 生成的 clang 校验。
6. **未做性能结论**：高负载下未做墙钟 A/B；B 的预期收益（local case 留在 D 体、不去 trampoline →
   U 旧体）只能从生成物 switch 站点与后续独占环境的读数确认。
