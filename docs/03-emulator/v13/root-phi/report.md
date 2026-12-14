# D 体根块自环 / 回边缺 proto phi —— 修复报告

- 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（`main`，macOS arm64）
- 提交：`ad3934f7 fix(lift): emit proto phi for D-body roots with back edges/self-loops`
- 改动：`apps/emulator-lift/src/gen/lift_gen_emit.cpp` + `tools/test/root-proto-phi.test.mjs`
- 未改：需求树 / `docs/` / `out-user/` / `tests/ir/roots_rep.txt` / `tools/make-rep-pe.mjs`

## 根因

- 文件:符号：`apps/emulator-lift/src/gen/lift_gen_emit.cpp` · `FnEmit::emitBlock`（旧 `:9754-9757`）
  ```cpp
  if (dabi_closure_ && block.ea != comp_.root)
      emitProtoPhi(block.ea);
  else
      emitJoinPhi(block.ea);
  ```
  ⇒ 闭包模式下**根块永远不进 `emitProtoPhi`**。注释里的"根块用 `%g_in` 的 entry 值"隐含假设"根块无前驱"，但 `run()`/`finalizeProtoV1()` 总会先发 synthetic entry：
  `entry_pdabi:` … `br label %bb_<root>`（`finalizeProtoV1()` 的 prelude）。
  根块有自环 / 回边时，这条假设不成立：回边读到的必须是上一轮出口值，不是 `%g_<root>_in` 的入口值。
- `FnEmit::emitProtoPhi` 自身在 `preds_.size() == 1` 时走"单前驱"捷径、不发 phi；根块自环的 `preds_[root] == {root}` 正好命中该捷径（即使根块被允许进入 `emitProtoPhi`，也仍然不会产生 phi）。且 `preds_` 只包含 guest 块边，不含 synthetic entry 的 `entry_pdabi → bb_<root>` 边。
- 旧生成物（全闭包 ON，修复前）`.tmp/v13-full/split1/lift_aot.ll`：
  - `:2079359` `define %g_4942C0_out @g_4942C0_s(...)`
  - `:2079360` `entry_pdabi:`
  - `:2079371` `br label %bb_4942C0`
  - `:2079374` `bb_4942C0:` **无 phi**
  - `:2079384` `%t11 = add i32 %t0, 1`（用的是入口 `%t0`，不是回边的 eax）
  - `:2079392` `br i1 %t17, label %bb_4942C0, label %bb_exit_4942C7_0`（自环）
  ⇒ `0x4942C0` 的字符串长度扫描每一轮都用入口 eax / ecx，`inc eax` 的结果无法沿回边传回，最终挂死在 `lift_cc_4942C0 +332`（上一单的现场）。
- 扫描旧全闭包 `.ll`：D `@g_*_s` 体内 23 个**根块**自环节点全部无 phi（非根块自环 62 个都有 phi，非根无 phi 0 个）⇒ 缺口正好落在根块排除条件上。

## 修法

1. `FnEmit::emitBlock`：`if (dabi_closure_) emitProtoPhi(block.ea); else emitJoinPhi(block.ea);` —— 根块不再被排除。
2. `FnEmit::emitProtoPhi`：
   - `const bool is_root = (block_ea == comp_.root);`
   - 单前驱捷径改为 `if (preds.size() == 1 && !is_root)`：根块即使只有一个 guest 前驱（自环）也必须发 phi（它另有 `entry_pdabi` 这条真实 IR 入边）。
   - `Incoming` 增加 `entry` 标记；根块在 guest 前驱列表末尾**只补一次** `Incoming{0u, "entry_pdabi", true}`，其值 = `v1EntryValue(s)`（即 `%g_<root>_in` 的入口 `extractvalue`）。
   - 9 槽全部发 phi，并记录 `proto_phi_blocks_.insert(block_ea)`。
   - 回边仍走既有 `exit_cache_` / `tokenFor` 延迟解析：根块自环的 token 在所有块发射后由 `resolveProtoPhiTokens()` 换成根块出口快照值；未被修改的槽解析为 phi 自身（LLVM 允许自引用 phi）。
3. `FnEmit::run()`：新增生成期硬守卫 —— 若 `preds_[comp_.root]` 非空而 `proto_phi_blocks_` 中没有根块，`fail("proto-dabi v1: ROOT-PHI: root bb_… has guest predecessors (back edge / self-loop) but emitted no block phi")`。
4. 根块 `preds_` 为空时仍不发 phi（只有 synthetic entry 一条边，使用入口值合法）；守卫也不要求它发。

### 修后形状（根块 0x4942C0）

生成物片段已留档 `.tmp/root-phi/m3e-gate-4942C0.ll`（来自 `out/aot/lift_aot.ll:2140772` 起始，全闭包 ON）：

```llvm
entry_pdabi:
  ...
  %t0 = extractvalue %g_4942C0_in %ins, 0
  ...
  br label %bb_4942C0

bb_4942C0:
  %p0 = phi i32 [ %t18, %bb_4942C0 ], [ %t0, %entry_pdabi ]
  %p1 = phi i32 [ %t17, %bb_4942C0 ], [ %t1, %entry_pdabi ]
  %p2 = phi i32 [ %p2, %bb_4942C0 ], [ %t2, %entry_pdabi ]
  ...
  %p8 = phi i32 [ %p8, %bb_4942C0 ], [ %t8, %entry_pdabi ]
  ...
  %t18 = add i32 %p0, 1
  ...
  br i1 %t24, label %bb_4942C0, label %bb_exit_4942C7_0
```

（`%p0` 回边 incoming = 本轮 `%t18`；未改写槽是自引用 phi；entry incoming 全是 `%tN` 的 `%g_in` 抽取。）

## 守卫与变异红

新增 `tools/test/root-proto-phi.test.mjs`（`@env pure @kind gate`，`node tools/test-run.mjs --list` 已收录为 gate）：

- 测试 1：`emitBlock` 在 `dabi_closure_` 下对**所有**块调 `emitProtoPhi`，且不得再出现 `block.ea != comp_.root` 条件。
- 测试 2：`emitProtoPhi` 有 `is_root`、单前驱捷径排除根块、补 `entry_pdabi` 入边、该入边用 `v1EntryValue(s)`、记录 `proto_phi_blocks_`。
- 测试 3：`run()` 的 `ROOT-PHI` 生成期守卫接线（`rpit->second.empty()` 判据 + `proto_phi_blocks_.count(comp_.root) == 0` + fail 文案）。

实测变异（源码备份 → 改 → 跑 node 门 → 逐字节还原并 `cmp` 确认）：

1. **把 `emitBlock` 条件改回 `dabi_closure_ && block.ea != comp_.root`**：测试 1 红（`dabi_closure_ 下所有块（含根块）都必须调 emitProtoPhi`）。
2. **删掉根块的 `entry_pdabi` incoming 补边**：测试 2 红（`if (is_root) incoming.push_back(Incoming{0u, "entry_pdabi", true})` 不匹配）。
3. 生成期 `ROOT-PHI` fail 的触发路径由测试 3 钉住接线；本轮没有另做"改回条件再重建 generator"的变异构建（见 `## 没做`）。

两次变异后源码都恢复并 `cmp` 通过（输出 `restored`）。正常源码下：

```text
node --test tools/test/lift-ud-gate.test.mjs tools/test/root-proto-phi.test.mjs
✔ 5 项全部通过（0 fail）
```

## 夹具形状改前 / 改后

- **夹具未改**：`tests/ir/roots_rep.txt` 两个 root 都无自环，`tools/make-rep-pe.mjs` 的合成 PE 也未新增自环 root。本单选择了更小的**纯源码形态守卫 + 生成期 `ROOT-PHI` fail**（符合指令允许的"纯源码/IR 形状断言"），没有新建 CTest 夹具。
- **生成物形状改前**（`.tmp/v13-full/split1/lift_aot.ll:2079374` 起，见上）：`bb_4942C0:` 后直接是 `%t1 = zext i32 %t0 ...`，没有 `= phi i32`。
- **生成物形状改后**（`.tmp/root-phi/m3e-gate-4942C0.ll:17-25`）：`bb_4942C0:` 块首连续 9 条 `%pN = phi i32 [ …, %bb_4942C0 ], [ %tN, %entry_pdabi ]`，`%t9` 等改用 `%p0`/`%p1`，回边分支仍在 `:43`。
- 注：修后全闭包生成的 `.ll` 仍由 LTO/源码流程产出；`out/` 里的文件是 gitignored 生成物。

## 具名回归（OFF 产品档）

```text
cmake --build out --target emulator-lift-gen lift-proto-rep-lifted
→ EXIT 0

ctest --test-dir out -R '^(proto-rep-lifted|proto-dabi|seh-boundary|sync-call|lift-shim-outcome)$' --output-on-failure
→ 5/5 Passed（seh-boundary / proto-dabi / sync-call / proto-rep-lifted / lift-shim-outcome）

node --test tools/test/lift-ud-gate.test.mjs tools/test/root-proto-phi.test.mjs
→ 5/5 pass

node tools/test-run.mjs --list | grep root-proto-phi
→ [gate] tools/test/root-proto-phi.test.mjs
```

为什么是这几条：改的是发射器生成期 proto phi 与 guard，具名覆盖 proto-dabi 相关 CTest、`lift-ud-gate`（同文件邻近不变量）与新 guard；未跑全量（§18）。

## ON 两次对照

共同条件：macOS arm64 / `prefix-3376.txt`（sha256 `ea6756…9ec1`）/ split=1 / SKIP=ON / `--hard-timeout 3600`；跑前 `node tools/experience.mjs status` = `INACTIVE`。两次均无 new fault block。

| 字段 | 带 gate (`m3e-full`) | 不带 gate (`m3e-nogate-full`) |
|---|---|---|
| git_head | `8b89094c`（worktree dirty=1，含本修复） | 同左 |
| build_exit / build_seconds | 0 / 119 | 0 / 128 |
| dabi | `specialized=2635 skipped=741 of 3376` | 同左 |
| oracle / verdict | `green` / `ok` | `green` / `ok` |
| run_exit | 0 | 0 |
| run_seconds | 6 | 6 |
| stop_ea | `00498AE4`（`stopped`，max-frames） | 同左 |
| frames | 240 | 240 |
| arena (in_use / peak / surfaces / heap_blocks) | 108595152 / 108595152 / 21 / 6665 | 同左 |
| table misses | 0 | 0 |
| table lookups | 3897552 | 36957620 |
| insns | 697369339 | 698558721 |
| 结果文件 | `.tmp/v13-onmac/m3e-full-result.txt` | `.tmp/v13-onmac/m3e-nogate-full-result.txt` |

- 两次都越过了旧的 `lift_cc_4942C0 +332` 挂死；不带 gate 同样 green（说明是 proto phi 修复在起作用，不是 U→D gate 遮住）。
- 不带 gate 的临时改法是：在 `uCallCallee` 里把 U→D 改道条件与 fail 自检条件都临时置 `false`（保留 `has_old_body_` 发射），跑完从备份逐字节还原，脚本输出 `RESTORED_BYTE_EXACT`；`git diff` 复核源码回到带修复版本。
- 之前的 `m3d-full` / `m3d-nogate-full` 是 `run_exit=137`、无 stop 行；本轮同根集同配置两次均为 `run_exit=0`、`frames=240`、`stop_ea=00498AE4`。

收尾：`bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore` → `configure_exit=0 build_exit=0`；`out/CMakeCache.txt` 中 `LIFT_AOT_PROTO_DABI=` / `LIFT_AOT_PROTO_DABI_FILE=` 为空、`LIFT_AOT_PROTO_DABI_SKIP=OFF`；`git status --porcelain` 只有本次提交的两个文件（提交后工作树干净）。

## 没做

- 没做墙钟 A/B（按指令）。
- 没改需求树 / `docs/` / `out-user/` / 闭包根集 / 任何开关默认值 / 语义。
- 没给自环 root 新建合成 PE 夹具或新的 CTest（选择了纯源码形态守卫；夹具保持原样）。
- 没有单独做"把 `emitBlock` 条件改回后重新编译 generator、运行时命中 `ROOT-PHI` fail"的变异构建；变异红由 node 源码门（测试 1 / 2）实测，`ROOT-PHI` 的触发判据由测试 3 钉住接线。ON 全闭包两次已走过该守卫的绿路径（根块有前驱且确实发了 phi）。
- 没有把本单发现的 `ROOT-PHI` 新分支补进 `tools/mutate-check.mjs`（非请求事项，且未做全量变异扫描）。

## 风险与后续

- 守卫是**源码形态**判据：若有人把根块 phi 的发射搬到别的函数 / 换标识符写法，测试需同步改（显式改写，不是静默回归）；生成期 `ROOT-PHI` 是第二道硬防线。
- 单前驱捷径仍只对**非根块**保留。当前全闭包旧 `.ll` 里非根 D 体自环都有多前驱（62/62 有 phi，非根无 phi 0 个），所以本单未动它；如果将来出现"非根块只有自己一个前驱的自环"，同类 token 形状问题仍可能在生成期/LLVM 结构校验暴露，应按同一判据补 phi（本单按"最小根块修复"处理，未扩大改动面）。
- 根块 phi 把此前走 `emitJoinPhi` 的根块加入 proto phi；在 `dabi_` 路径上 `verifyJoinPhiAgainstIr()` 不会运行（`dabi_` 在 `run()` 中提前 `finalizeProtoV1(); return`），当前无冲突；若将来有人在 D 体路径上启用 join 校验，需要同步豁免 proto phi 的 `%pN` 行。
- `entry_pdabi` 的 label 名在 `emitProtoPhi` 与 `finalizeProtoV1()` prelude 中硬编码为同一个字符串；若改名需两处同步（否则 LLVM 报 incoming label 无定义/缺失），可考虑后续提取常量。
- 全闭包 ON 现在进了 `green`，但是否仍有后续隐藏缺陷（下一轮需要新根集 / 新现场才能判断）本单不推断。
