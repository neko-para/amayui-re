# C1b-1 实现报告（2026-12-16，macOS arm64）

> 范围：只交付 C1b-1（唯一 U 例外 policy + 诊断接入 + 目标符号 helper + 强制只读 Local 诊断 + pure policy CTest）。未 commit。
> 未改 `data/requirements/**`、`docs/**`、`corpus/**`、`saves/**`、`AGENTS.md`、`CTX.md`、`aot/closure.txt`、`out/` 档位；未新建 `out-*`；未跑全量 ctest / pnpm / mutation；未新增 mutation 条目。
> 工作树结束时只有本批修改 / 新增文件（见 §6）。

## 0. TL;DR

- 新增唯一 policy header `apps/emulator-lift/src/gen/lift_entry_policy.h`：4 个 U 例外 root + kind（2×U-seh / 2×U-hook）+ 纯分类 / 符号前缀函数；不含 CLI / 运行时选择。
- `lift_gen.cpp` 的 `c1aUExceptionRoots()` 改为引用该 policy；`known[]` 里的 4 个 U root 角色也由 policy 生成（消除重复 4-root 硬编码）；`c1aKnownSehEas()` 与 `known[]` 的非 U 诊断角色保持独立，未合并。`reportProtoDabiProbe` / C1a audit 增加 policy 来源的 U 例外标记与 target-D 覆盖直方图（诊断输出有变化；**默认生成物逐字节不变**）。
- `lift_gen_emit.h/.cpp` 新增 `genHostDEntryName` / `genUEntryName` / `entryNameFor`（仅声明/定义；`genFunctionName` 与现有调用点**未改名**，不切换发射）。
- 新增 pure CTest `lift-entry-model`（顶层无条件 `add_test`），只断言 policy / 符号面；C1b-2+3 的形状断言未提前写入。
- **强制只读 Local 诊断已完成并从当前 generator 数据复算**：
  - `target.call.D.Local`：**13 sites / 11 distinct，全部 self-root；local-non-root sites=0、distinct=0**。
  - **Gate = PASS**：`local-non-root == 0` ⇒ **C1b-2+3 可进入下一阶段（仍受 C2-1..7 与独立评审约束）**。
  - `call-return → Dropped`：6 sites / 6 distinct，逐 EA 已列出（§3.3）。
  - 全分量与 1,332 control 两趟命令得到同一 13/11 与 6 Dropped 读数。
- 默认 golden：编辑前 / 最终编辑后各用同一 OFF 输入生成到 `.tmp/v13-c1b-impl/golden-before` 与 `golden-after2`，8 份 `.ll` + split manifest + pin + table **sha256 全部相同，逐字节相同**；`out/aot` 也未被改动。
- 构建 `emulator-lift-gen` 成功；`ctest -R '^lift-entry-model$'` **1/1 passed**；`node tools/mutate-check.mjs --list` 改前 / 改后**输出完全一致**（仍有 3/186 条**编辑前就存在**的静态失配，不是本批造成；本批未改 `tools/mutate-check.mjs`）。
- **复审 ACCEPT-with-fixes 修复（§8）**：`isUExceptionEntry` 改为真实 membership 检查（新增 `isInUExceptionComponent`）；`known.*` 的 U root role 恢复既有**无前导零**格式（初次实现曾误用 8 位 `hexEa`）；补齐 raw / x87 旧读数归因与 C1b-2+3 carry-forward。

## 1. 改动文件 / 关键 diff

```text
 M apps/emulator-lift/CMakeLists.txt
 M apps/emulator-lift/src/gen/lift_gen.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.h
?? apps/emulator-lift/src/gen/lift_entry_policy.h
?? apps/emulator-lift/tests/entry_model.cpp
```

- `src/gen/lift_entry_policy.h`（新增，header-only）：
  - `UExceptionKind { None, Seh, Hook }`、`UExceptionDesc { root, kind, tag }`、`kUExceptionPolicy[4]`。
  - `uExceptionKind(root)` / `isUExceptionRoot(root)` / `isInUExceptionComponent(owner_root)` / `isUExceptionEntry(ea, owner_root, owner_entries)` / `uExceptionTag(kind)` / `entryNamePrefix(owner_root)` / `uExceptionRoots()`。
  - `kHostDEntryPrefix = "lift_d_"`、`kUEntryPrefix = "u_"`。
  - 头注明确：`0x4BB51C` 是 `0x4BA890` 的 entry，不是 root；`c1aKnownSehEas()` / `known[]` 的诊断角色不与这份 root policy 合并。
- `src/gen/lift_gen.cpp`：
  - 引入 `gen/lift_entry_policy.h`。
  - `c1aUExceptionRoots()` 返回 `lift::aot::uExceptionRoots()`（不再硬编码 4 个 EA）。
  - `computeC1aFacts` 的 `known[]`：host-hook / plugin / 0x4BB51C 保留字面诊断项，4 个 U root 由 `kUExceptionPolicy` 生成角色（`U-seh-root-41389A` 等既有 key 格式；**初次实现曾因 8 位 `hexEa` 产生 `U-seh-root-0041389A` 前导零漂移，复审后已修复**，见 §8.2）；`c1aKnownSehEas()` 保持独立的 3-EA 诊断集合。
  - `reportProtoDabiProbe`：新增 `u-exception-policy` 汇总、逐个 `u-exception root=... kind=... entries=...`、policy-aware `target-D coverage` 与 `target-D skip-histogram`（从 4 个 U root 中扣掉后面的 D 覆盖口径）；原 raw skip-histogram 保留，不改变既有账。
  - `reportC1aEntryOrigins` 的 `u-exception root=...` 行追加 `kind=...`（由 policy 给出）。
  - 新增 `reportC1bLocalCallGate(...)`：只读扫描当前 `run.part.components` / facts / structure / dropped，输出 §3 的全部读数；在 `reportC1aAudit` 中调用（仅 `--c1a-audit` 路径，不写产物、不改选择 / 发射）。
- `src/gen/lift_gen_emit.h`：
  - include `gen/lift_entry_policy.h`。
  - 声明 `genHostDEntryName` / `genUEntryName` / `entryNameFor`。
- `src/gen/lift_gen_emit.cpp`：
  - 在 `genFunctionName` 旁定义上述三个 helper；`genFunctionName` 本体未改，所有现有调用点未改。
- `CMakeLists.txt`：
  - 在顶层无条件 `add_test` 区域新增 `lift-entry-model`（`tests/entry_model.cpp`，链接 `lift-build`，**pure** 档）。
- `tests/entry_model.cpp`（新增）：
  - 断言 4 个 U root / kind 固定（`0x41389A`、`0x513B90` = U-seh；`0x4BA6B0`、`0x4BA890` = U-hook）；
  - 普通 D root `0x401000` 不被误判；`0x4BB51C` 不是 root 但是 `0x4BA890` 的 entry；
  - policy root 集合与逐项分类一致（唯一来源）；目标前缀 / `genHostDEntryName` / `genUEntryName` / `entryNameFor` 稳定；`genFunctionName` 仍为旧 `lift_cc_`（C1b-1 不切换发射）。
  - 不读生成物 / 资产，无 skip。

## 2. Policy 分类（唯一来源）

| root | kind | tag | 当前 entries（诊断读数；非断言） | 目标符号前缀 |
|---|---|---:|---:|---|
| `0x0041389A` | U-seh | `U-seh` | 5 | `u_` |
| `0x00513B90` | U-seh | `U-seh` | 3 | `u_` |
| `0x004BA6B0` | U-hook | `U-hook` | 17 | `u_` |
| `0x004BA890` | U-hook | `U-hook` | 143 | `u_` |

- 4 组件 / 168 entries（4 root + 164 非 root），与既有事实一致；policy 本身只固定 root + kind，entries 仍从 generator 的 `GenComponent::entries` 读（`isUExceptionEntry(ea, owner_root, owner_entries)` 必须传入 owner 分量的完整 entries 容器；`isInUExceptionComponent(owner_root)` 只回答 owner 级，见 §8.1）。
- `0x4BA718` / `0x4BAA33` / `0x4BB412` / `0x4BB51C` 都未列为 root；它们是 U 例外组件内的 entry（`known[]` / `c1aKnownSehEas()` 各自保留诊断角色）。
- 目标符号面：普通 D root = `lift_d_<root>`；U 例外 root = `u_<root>`；`entryNameFor(owner)` 按 policy 选择。C1b-1 实际发射仍是旧 `lift_cc_`。

## 3. 强制只读 Local 诊断（当前 generator 数据复算）

诊断入口：扩展现有 `--c1a-audit`（只读、probe-only、不写 `.ll` / pin / table / 产物），在输出里增加
`c1a-audit: === C1b-1 c1-entry-local-audit ... ===` 段。**⚠ 未从旧 C1a 日志抄 13/11 或 6 个 EA；所有行由当前 run 的 components/facts 重新计算。**

### 3.1 精确命令（全分量）

在 `apps/emulator-lift` 下：

```bash
./out/emulator-lift-gen \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots aot/closure.txt \
  --closure-gate \
  --c1a-audit \
  --ir-target-cpu apple-m1 \
  --ir-target-features '+aes,+altnzcv,+bti,+ccdp,+ccidx,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8.5a,+v8a,+zcm,+zcz' \
  --intrinsics aot/intrinsics.txt \
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail \
  --host-call-nonstruct --devirt-jmptab --quiet \
  > ../../.tmp/v13-c1b-impl/audit-all.log 2>&1
```

- exit code: **0**；日志 `.tmp/v13-c1b-impl/audit-all.log`（17,001 行）。
- 1,332 control 对照命令 = 上面命令加 `--proto-dabi-file aot/closure.txt`；exit code: **0**；日志 `.tmp/v13-c1b-impl/audit-1332.log`（9,996 行）。
- 两趟都只读（probe-only），不改 `out/` 的 OFF / split=8 档位，不写默认产物。

### 3.2 `target.call.D.Local`：13 sites / 11 distinct（全分量）

汇总行：

```text
c1a-audit: local-call target.call.D.Local sites=13 distinct=11 self-root-sites=13 local-non-root-sites=0 self-root-distinct=11 local-non-root-distinct=0
c1a-audit: local-call gate=local-non-root-sites=0,local-non-root-distinct=0 (PASS: C1b-2+3 may proceed (subject to C2-1..7 and independent review))
```

13 个 site（site EA / target EA / source root / target==comp.root / blocks.count(target) / class / owner）：

| site EA | target EA | source root | target==comp.root | blocks.count(target) | target-class | owner |
|---|---|---|---|---|---:|---|---|
| 0x0040BB7C | 0x0040BB60 | 0x0040BB60 | yes | 1 | self-root | 0x0040BB60 |
| 0x0040BBF9 | 0x0040BBE0 | 0x0040BBE0 | yes | 1 | self-root | 0x0040BBE0 |
| 0x0040BC3C | 0x0040BC20 | 0x0040BC20 | yes | 1 | self-root | 0x0040BC20 |
| 0x0042A1DE | 0x0042A180 | 0x0042A180 | yes | 1 | self-root | 0x0042A180 |
| 0x0042A1EA | 0x0042A180 | 0x0042A180 | yes | 1 | self-root | 0x0042A180 |
| 0x00479A32 | 0x004799F0 | 0x004799F0 | yes | 1 | self-root | 0x004799F0 |
| 0x0047A023 | 0x00479FF0 | 0x00479FF0 | yes | 1 | self-root | 0x00479FF0 |
| 0x0047A03B | 0x00479FF0 | 0x00479FF0 | yes | 1 | self-root | 0x00479FF0 |
| 0x0047A084 | 0x0047A050 | 0x0047A050 | yes | 1 | self-root | 0x0047A050 |
| 0x0047A0C7 | 0x0047A0A0 | 0x0047A0A0 | yes | 1 | self-root | 0x0047A0A0 |
| 0x004A95A9 | 0x004A9590 | 0x004A9590 | yes | 1 | self-root | 0x004A9590 |
| 0x004FD03B | 0x004FCFB0 | 0x004FCFB0 | yes | 1 | self-root | 0x004FCFB0 |
| 0x0050FB5E | 0x0050FB02 | 0x0050FB02 | yes | 1 | self-root | 0x0050FB02 |

11 个 distinct target：

| target EA | target-class | owner | sites |
|---|---|---|---:|
| 0x0040BB60 | self-root | 0x0040BB60 | 1 |
| 0x0040BBE0 | self-root | 0x0040BBE0 | 1 |
| 0x0040BC20 | self-root | 0x0040BC20 | 1 |
| 0x0042A180 | self-root | 0x0042A180 | 2 |
| 0x004799F0 | self-root | 0x004799F0 | 1 |
| 0x00479FF0 | self-root | 0x00479FF0 | 2 |
| 0x0047A050 | self-root | 0x0047A050 | 1 |
| 0x0047A0A0 | self-root | 0x0047A0A0 | 1 |
| 0x004A9590 | self-root | 0x004A9590 | 1 |
| 0x004FCFB0 | self-root | 0x004FCFB0 | 1 |
| 0x0050FB02 | self-root | 0x0050FB02 | 1 |

**Gate 结论**：`local-non-root == 0` ⇒ **C1b-2+3 可进入下一阶段（仍受 C2-1..7 与独立评审约束）**。
（此 gate 只回答 D→D 本地 call 目标问题；不与 C2 覆盖闭合门混在一起。）

1,332 control 命令得到**相同**汇总：`sites=13 distinct=11 self-root-sites=13 local-non-root-sites=0 self-root-distinct=11 local-non-root-distinct=0`。

### 3.3 `call-return → Dropped`：6 sites / 6 distinct

```text
c1a-audit: call-return-dropped target.call-return.D.Dropped sites=6 distinct=6
```

| site EA（call） | target EA（resume） | source-root | owner（源分量） | target-owner |
|---|---|---|---|---|
| 0x00418C8E | 0x00418C93 | 0x00418B90 | 0x00418B90 | - |
| 0x00418DFB | 0x00418E00 | 0x00418CC0 | 0x00418CC0 | - |
| 0x0041B96F | 0x0041B974 | 0x0041B640 | 0x0041B640 | - |
| 0x004346FD | 0x00434702 | 0x004344A0 | 0x004344A0 | - |
| 0x00441DB1 | 0x00441DB6 | 0x00441DAD | 0x00441DAD | - |
| 0x004C7775 | 0x004C777A | 0x004C7220 | 0x004C7220 | - |

- Dropped target 按定义不在任何当前分量里，所以 `target-owner=-`；表里同时给出边的 `source-root` / `owner`（源分量）与 call site / resume target，满足“源、target、owner”的逐 EA 需求。
- 1,332 control 命令的 6 行与此一致。该清单不是 N0=76 的一部分（N 统计仍保持 C1a 口径）。

### 3.4 本次 probe 的 U 例外 / target-D 诊断读数（当前 HEAD，非历史断言）

全分量：

```text
proto-dabi-probe: u-exception-policy components=4 entries=168 U-seh(components=2,entries=8) U-hook(components=2,entries=160) (whole-component exceptions, not target-D coverage failures)
proto-dabi-probe: u-exception root=0x0041389A kind=U-seh entries=5
proto-dabi-probe: u-exception root=0x004BA6B0 kind=U-hook entries=17
proto-dabi-probe: u-exception root=0x004BA890 kind=U-hook entries=143
proto-dabi-probe: u-exception root=0x00513B90 kind=U-seh entries=3
proto-dabi-probe: target-D coverage (excludes U-exception roots; policy source): requested=8327 eligible=7318 skipped=1009
proto-dabi-probe: u-exception coverage (request-derived): requested=4 eligible=2 skipped=2
```

1,332 control：

```text
proto-dabi-probe: target-D coverage (excludes U-exception roots; policy source): requested=1330 eligible=1144 skipped=186
c1a-audit: selection requested=1332 (explicit-subset) probe-survivors=1144 target-D-requested=1330 target-D-survivors=1144 components=8331
```

- 这些是**本次 run** 的诊断读数；没有把它们写成历史断言或 gate。旧 raw skip-histogram 仍保留，新 `target-D skip-histogram` 只是扣掉 4 个 U root 后的诊断视图。
- 默认生成物不经过 probe 路径，因此下列 golden 不受影响。

## 4. 默认 golden（编辑前 vs 最终编辑后，逐字节）

同一 OFF 输入与同一 flags（`--split 8 --split-prefix lift_aot`、当前 `apple-m1` + features、`--tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct --devirt-jmptab --quiet`、`LIFT_AOT_PROTO_DABI(_FILE)=空`、`NOTE_WRITE=OFF`）；只换输出目录：
- 编辑前（HEAD 构建的 binary）：`.tmp/v13-c1b-impl/golden-before/`
- 最终编辑后（本批 binary）：`.tmp/v13-c1b-impl/golden-after2/`

生成命令（`golden-after2`；`golden-before` 同命令仅换 `--out-dir` / `--pin` / `--table` 前缀且用编辑前 binary）：

```bash
cd apps/emulator-lift
./out/emulator-lift-gen \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots aot/closure.txt --closure-gate \
  --split 8 --split-prefix lift_aot \
  --out-dir ../../.tmp/v13-c1b-impl/golden-after2 \
  --ir-target-cpu apple-m1 \
  --ir-target-features '+aes,+altnzcv,+bti,+ccdp,+ccidx,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8.5a,+v8a,+zcm,+zcz' \
  --intrinsics aot/intrinsics.txt \
  --pin ../../.tmp/v13-c1b-impl/golden-after2/lift_pin.h \
  --table ../../.tmp/v13-c1b-impl/golden-after2/lift_table.inc \
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail \
  --host-call-nonstruct --devirt-jmptab --quiet
```

结果：`cmp` 全部相同；sha256 列逐项相同（以下为**两边共同**的读数）：

| file | sha256 |
|---|---|
| `lift_aot.part00.ll` | `fa0231e8a02724c9f69500f69eadd6cc732025730be6830bb86338f5be7f91a7` |
| `lift_aot.part01.ll` | `6dd93ae7d1dd2d439bcc337909b899619e2bcd8a0c0e4cd159042018f332ffc3` |
| `lift_aot.part02.ll` | `44c1de1d9fffb5f74f51b56fcd74f58c630131c40310e460c3b5596fe214998a` |
| `lift_aot.part03.ll` | `128764594c2f166d6488374c29296e05710ccbd13b36e6b9d38e045bcbffd9ee` |
| `lift_aot.part04.ll` | `d4312da27d7e90814b69940e29b8f9e57a6e0a7bc250da8543ca742437d44b8f` |
| `lift_aot.part05.ll` | `a97faa6280cdbc146af129138e69164ff24d0a3e1af877ec3af87f10cab65e21` |
| `lift_aot.part06.ll` | `fc3b80bfd8fe105c9771b82f5ba526f136e84097e98799babb91a76237833f76` |
| `lift_aot.part07.ll` | `755832d4657151ad3246ed0febd2e1603d533da67a4d7858802f415d97ae30dc` |
| `lift_aot.split.txt` | `367943eb6e5042edb1086086b4d25f1b3a4730aa7e12a0b48db8a86dd35362a0` |
| `lift_pin.h` | `5f70cee6d4abe99c9141e1bfa84411ebf42e84a3de62e1bc86958e1ac91ae3b5` |
| `lift_table.inc` | `b353297acd500effe81c9db46b867fd732a9032642f6f3aabab201333cefc882` |

- 编辑前生成的同一组文件与当时 `apps/emulator-lift/out/aot/` 中的 `lift_aot.part0{0..7}.ll` / `lift_aot.split.txt` / `lift_pin.h` / `lift_table.inc` 逐字节相同（确认 baseline 命令与 `out` 档位一致）。
- 最终编辑后的 golden 也与 `out/aot/` 现有文件逐字节相同；`out/aot` 未被本批改动。
- `out/CMakeCache.txt` 复核：`CMAKE_BUILD_TYPE=RelWithDebInfo`、`LIFT_AOT_SPLIT=8`、`LIFT_AOT_PROTO_DABI` / `LIFT_AOT_PROTO_DABI_FILE` 为空、`LIFT_AOT_NOTE_WRITE=OFF`（仍为 OFF / split=8）。

## 5. 构建 / 具名测试 / mutation 清单

在 `apps/emulator-lift` 下执行：

```bash
cmake --preset macos-arm64
cmake --build out --target emulator-lift-gen --parallel 4
cmake --build out --target lift-entry-model --parallel 4
ctest --test-dir out -R '^lift-entry-model$' --output-on-failure
```

- configure exit **0**（新增 CTest 必须重配；`out` 档位保持 OFF / split=8）。
- `emulator-lift-gen` build exit **0**。
- `lift-entry-model` build exit **0**；CTest：**1/1 passed**（`Start 121: lift-entry-model ... Passed`）。
- 为什么只跑这条：本批没有改任何既有 CTest / 既有测试源文件；新 CTest 是本批唯一的具名测试面。按 AGENTS §18 不跑全量 ctest / pnpm / mutation。
- `node tools/mutate-check.mjs --list`（只读，**不施加任何 mutation**）：
  - 改前 `.tmp/v13-c1b-impl/mutate-list-before.txt` 与改后 `mutate-list-after.txt` 的 `diff` **为空**（`mutate-list.diff` 0 行）；本批未改 `tools/mutate-check.mjs`，也未新增条目。
  - 两趟 `--list` 都以 exit 1 结束，因为 HEAD 上**既有** 3/186 条静态失配（改前改后完全相同）：`lift-aot-ir-target-attrs` 的 `from` 片段、`lift-emit-edges` 的 `from` 出现 2 次、`src/win32-obj/ddraw_surface.cpp` 的 `from` 不存在。**不是本批引入，也未在本批修复**。

## 6. 工作树收尾

```text
$ git status --porcelain
 M apps/emulator-lift/CMakeLists.txt
 M apps/emulator-lift/src/gen/lift_gen.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.h
?? apps/emulator-lift/src/gen/lift_entry_policy.h
?? apps/emulator-lift/tests/entry_model.cpp

$ git diff --check
（无输出，exit 0）
```

- 未 commit；未修改 `out/` 档位；未新建 `out-*`；`.tmp/v13-c1b-impl/` 下的日志 / golden 副本是 ignored 诊断物料，不进 git。
- 只留下本批 4 个修改文件 + 2 个新增文件。

## 7. 剩余风险 / 未做

- **未做 C1b-2+3**：没有 host D entry / `@lift_d_` / `@u_` 发射切换、表缩表、`@lift_enter` 删除、D 控制流内化、`uCallCallee` 改道、`lift_entry_miss` 点名升级、`lift_call_guest` 状态契约修改、`lift_d_`/`u_` split/verify 扫描。本批只建立 policy / helper / 诊断。
- **未做 C2 覆盖 / S5 / 回调专用根 / promotion / closure 改动**；`local-non-root == 0` 的 PASS 只解锁“可进入下一阶段（仍受 C2-1..7 与独立评审约束）”，不是目标形状可生成 / 可 boot 的证明。
- **未新增 mutation 条目**（按计划 / §5.3：本批是 policy/诊断，不是静默用户可见语义守卫）；`lift-entry-model` 是 pure policy/符号面契约，不涉及读数型 mutation。
- **诊断输出有变化**：`--proto-dabi-probe` / `--c1a-audit` 新增 policy 来源的 U 例外标记、`target-D` 覆盖直方图与 Local gate 段；C1a 的 `u-exception root=` 行追加了 `kind=`。默认生成物不受影响（§4）。
- **entry 归属 API（复审修复后）**：`isInUExceptionComponent(owner_root)` 只回答 owner 级；`isUExceptionEntry(ea, owner_root, owner_entries)` 真实检查 `owner_entries` membership，调用方必须传入 owner 分量的完整 entries 容器（如 `GenComponent::entries`）。policy 本身不保存 entry 表（4 组件 / 168 entries 是组件数据）；后续 C1b-2+3 继续从 generator component 数据派生，避免第二份硬编码。
- **C1b-2+3 carry-forward**：`tests/entry_model.cpp` 里 `genFunctionName(0x00401000) == "lift_cc_401000"` 是 C1b-1 故意锁住“本批不切换发射”的旧形状断言；C1b-2+3 必须更新它（不要误读为回归）。`lift-entry-model` 名称已被本批占用，C1b-2+3 应**扩展**该测试，而不是重新注册同名 target。
- 尚未写 `docs/` / `data/requirements/`（按任务限制只交付到 `.tmp/v13-c1b/`）；本报告的 `lift-entry-model` 新 CTest 锚点由父级在 main 侧需要时登记。

## 8. 复审修订（ACCEPT-with-fixes，2026-12-16）

复审报告：`.tmp/v13-c1b/c1b-1-change-review.md`（ACCEPT-with-fixes）。本轮只修 must-fix P1 / P2，并补父级要求的读数归因 / carry-forward；不改 requirements/docs，不 commit。

### 8.1 P1：`isUExceptionEntry` 改为真实 entry membership 检查

`src/gen/lift_entry_policy.h` 现在提供两层 API：

- `isInUExceptionComponent(owner_root)`：owner 级判定，只回答“这个分量 root 是否属于 policy 的 4 个 U 例外组件”。
- `isUExceptionEntry(ea, owner_root, owner_entries)`：entry 级判定，**同时**要求 `ea != 0`、`owner_root` 是 U 例外 root、且 `ea` 在调用方传入的 `owner_entries`（owner 分量的完整 entry 容器，例如 `GenComponent::entries`）中；头注写明 root 自身也算 entry、⛔ 不得退化成 “任意非零 EA + U owner”。旧的两参数版本已删除。

`tests/entry_model.cpp` 增加合成 entries 容器与正 / 负例：

- 正例：`0x004BB51C` 在 `0x4BA890` 的 entries 中（`u_entries = {0x4BA890, 0x4BAA33, 0x4BB51C}`）；root `0x4BA890` 自身也按 entry 命中。
- 负例：`0x00401000` 不是 `0x4BA890` 的 entry ⇒ false；普通 D owner（`0x401000`）的 entry 不算 U 例外 ⇒ false；即使 owner 是 U root，`ea` 不在给定容器中也 false（证明 membership 真被检查）。消除“任意非零 EA + U owner 就 true”的假阳性。

### 8.2 P2：`known.*` role 字符串恢复既有格式

- `computeC1aFacts` 的 U root role 原来误用了 `hexEa`（8 位补零），产生 `known.U-seh-root-0041389A.root.UExceptionRoot`；现改为 `%s-root-%X`（`%X` 无前导零），恢复既有 `known.U-seh-root-41389A.root.UExceptionRoot` 等 key。其它非 U known 项原字符串不变。
- 修复后重跑 `--c1a-audit`（全分量与 control）确认输出：
  ```text
  c1a-audit: inv key=known.U-hook-root-4BA6B0.root.UExceptionRoot sites=1 distinct=1
  c1a-audit: inv key=known.U-hook-root-4BA890.root.UExceptionRoot sites=1 distinct=1
  c1a-audit: inv key=known.U-seh-root-41389A.root.UExceptionRoot sites=1 distinct=1
  c1a-audit: inv key=known.U-seh-root-513B90.root.UExceptionRoot sites=1 distinct=1
  ```
- 修正先前报告表述：首次实现**并非**“字符串不变”，而是发生了上述前导零漂移；现在已修复回既有格式。

### 8.3 读数归因（复审独立确认；不是 C1b-1 bug）

- 当前 raw 全分量 probe：`proto-dabi: specialized=7320 skipped=1011 of 8331`；x87 报告旧读数 `7,322/1,009` 来自 **`c254420d` 之前**。差异是 deferred proto phi label 修复使两个非 closure root **`0x004EF1F6`、`0x004EF974`** 从 eligible 变 skip，原因 `no recorded IR source label (deferred phi label)`；不是 C1b-1 的 policy/诊断副作用，也不是计数 bug。
- target-D 口径自洽：全分量 `8,327 requested = 7,318 eligible + 1,009 skipped`（raw `8,331 = 7,320 + 1,011` 扣掉 2 个 U-seh eligible 与 2 个 U-hook skip）；control `1,330 = 1,144 + 186`（raw control `1,332 = 1,144 + 188`，selection 只含 2 个 U-hook closure roots）。
- U 例外 coverage：全分量 `requested=4 eligible=2 skipped=2`；control `requested=2 eligible=0 skipped=2`。没有重复扣 / 漏扣，也没有把 U-seh 当 skip。
- 该差异的 x87 requirement 旧读数由父级在 main 侧更新 / 加注（本批不改 `data/requirements/**`）。

### 8.4 复审修复后的验证

- `cmake --build out --target emulator-lift-gen --parallel 4`：exit 0；`cmake --build out --target lift-entry-model --parallel 4`：exit 0。
- `ctest --test-dir out -R '^lift-entry-model$' --output-on-failure`：**1/1 passed**（含新增 entry membership 正/负例）。
- 重跑 `--c1a-audit` 全分量与 `--proto-dabi-file aot/closure.txt` control：两趟 exit 0；known key 恢复（§8.2）；Local gate 仍为 **13 sites / 11 distinct、local-non-root=0、PASS**，6 Dropped 不变。日志：`.tmp/v13-c1b-impl/audit-all.log`、`audit-1332.log`（已更新为本轮结果）。
- 复审修复后用当前 generator 再以 OFF 默认输入重生成到 `.tmp/v13-c1b-impl/golden-after3`：8 份 `.ll` + `lift_aot.split.txt` + `lift_pin.h` + `lift_table.inc` 与 `golden-before`、`golden-after2` 的 sha256 全部相同、逐字节相同；`out/aot` 未变。
- `out/CMakeCache.txt` 复核仍为 `OFF / split=8 / RelWithDebInfo / NOTE_WRITE=OFF`；未新建 `out-*`。
- `git diff --check` 无输出（exit 0）；`git status --porcelain` 仍只有本批 4 个修改文件 + 2 个新增文件；无 commit。
- `node tools/mutate-check.mjs --list` 修复后仍与 `.tmp/v13-c1b-impl/mutate-list-before.txt` 逐字节一致（exit 1 仍来自既有 3 条静态失配；未改 mutation 清单 / 未新增条目）。
- 复审 low-priority nit 5（`call-return-dropped` 行 `owner` / `source-root` 字段命名）本轮**未改**：该行同时打印 `source-root` 与 `owner`（当前等同源分量），另有 `target-owner` 表示目标归属；不影响 gate / 诊断语义。若后续要收敛字段名，可在 C1b-2+3 诊断面一起处理。
