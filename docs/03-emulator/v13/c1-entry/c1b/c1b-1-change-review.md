# C1b-1 实现 · 独立变更复审

> 只读复审 / 临时产物只写 `/tmp`；未改产品代码、`docs/**`、`data/requirements/**`、`corpus/**`、`saves/**`、`AGENTS.md`、`CTX.md`；未 commit；未新建 `out-*`；未跑全量 ctest / pnpm / 全量 mutation；未施加 mutation。只写了本报告。
>
> 复审对象：当前工作树 `a4c6216d` 上的 C1b-1 未提交改动：
> - `apps/emulator-lift/CMakeLists.txt`（+14）
> - `apps/emulator-lift/src/gen/lift_gen.cpp`（+239/-10）
> - `apps/emulator-lift/src/gen/lift_gen_emit.cpp`（+13）
> - `apps/emulator-lift/src/gen/lift_gen_emit.h`（+10）
> - 新增 `apps/emulator-lift/src/gen/lift_entry_policy.h`
> - 新增 `apps/emulator-lift/tests/entry_model.cpp`
>
> 结论：**ACCEPT-with-fixes**。

## 结论

C1b-1 的范围收得很干净：唯一 policy、诊断接入、目标符号 helper、强制只读 Local gate、pure policy CTest；没有切换 `genFunctionName` / 发射 / 表 / pin / wrapper，没有混入 C1b-2+3、C2、S5。默认 OFF golden 独立重生成后逐字节相同，`out/aot` 仍是 OFF / split=8。强制 Local 诊断独立复算得到 **13 sites / 11 distinct，全部 self-root；local-non-root sites=0 / distinct=0，gate PASS**；`call-return → Dropped` 6/6 也复算一致。

需要修的点只有两处 API/诊断契约问题（都不影响本批默认产物，但一处会给 C1b-2+3 埋语义雷，一处是不必要的诊断 key 漂移），外加一个父级侧读数更新建议。修完即可 ACCEPT；不构成 NO-GO。

## 1. 唯一 policy 核实

### 1.1 4 roots / kinds 正确，entry 不是 root

`apps/emulator-lift/src/gen/lift_entry_policy.h`：

- `U-seh`：`0x0041389A`、`0x00513B90`；
- `U-hook`：`0x004BA6B0`、`0x004BA890`；
- `kUExceptionCount = 4`，`uExceptionRoots()` 由这 4 个 root 派生，无第二份 4-root 列表。

全源搜索（`41389A|513B90|4BA6B0|4BA890`）除 policy、测试 expected、注释/文档外，只剩 `c1aKnownSehEas()` 的 `{0x41389A, 0x513B90, 0x4BB51C}`。这是 **已知 SEH 落点诊断集**，不是 4-root policy；保留它是对的（`0x4BB51C` 是 `0x4BA890` 的 entry，不是 root）。`0x4BA718` / `0x4BAA33` / `0x4BB412` 也未被列为 root。`known[]` 中的 `known-seh-continuation-4BB51C` 仍独立保留。未发现第二份 4-root 硬编码。

### 1.2 `isUExceptionEntry(ea, owner)` —— **需要修（P1）**

当前实现（`lift_entry_policy.h:54-57`）是：

```cpp
inline constexpr bool isUExceptionEntry(std::uint32_t ea, std::uint32_t owner_root) {
    return ea != 0 && isUExceptionRoot(owner_root);
}
```

头注明确写了前置条件：`ea` 是 `owner_root` 的一个 entry，归属由 generator 的 components / `entry_owner` 提供。因此**它现在不是静默错误**，调用者若遵守前置条件可得到正确结果；本批目前也没有生产调用者。但这仍不应放过：

- 名字承诺了“ea 是 U 例外的 entry”，函数却不检查 entry 归属。对任意非零 `ea`（例如 `0xDEAD`）和 U owner（例如 `0x4BA890`）都会返回 true。
- C1b-2+3 正好会把它用在 `@lookup_entry` / 表行 / 动态目标 / U→D 判断上；如果调用者只按 owner 根判断（或者调用前没有用 `comp.entries`/`entry_owner` 核对），就会把非 entry 误判成 U 例外 entry，潜在影响 kind1 表行/查找/`@lift_call_guest` 的 fn 选择。
- `tests/entry_model.cpp` 只正向断言了 `0x4BB51C`/root 两个已知 entry，没有反例；测试通过不能证明这条 API 的归属语义正确。

**最小改法（任选其一）：**

1. 改名为只表达 owner 语义：`isInUExceptionComponent(std::uint32_t owner_root)` / `uExceptionOwner(owner_root)`，删除 `ea`；调用方自行用 `comp.entries` / `entry_owner` 判 entry。头注随之写清“entry 归属由 component 集合回答”。
2. 若要保留 `isUExceptionEntry`，让它真的检查 entry：例如
   ```cpp
   inline bool isUExceptionEntry(std::uint32_t ea, std::uint32_t owner_root,
                                 const std::set<std::uint32_t>& owner_entries) {
       return ea != 0 && isUExceptionRoot(owner_root) && owner_entries.count(ea) != 0;
   }
   ```
   （或接受 `std::vector`/template 容器；`GenComponent::entries` 是升序 `std::vector`，可 binary_search。）
   同时测试加反例：`isUExceptionEntry(0x00401000, 0x004BA890) == false`（或非 entry 的任意 `ea`）。
   `entryNameFor` / `entryNamePrefix` 继续按 owner 根选前缀，不受影响。

我建议选 1（policy 只回答 root/kind；entry 成员关系是 component 数据，不必为它再造一个会误用的“entry predicate”）。

### 1.3 符号 helper / 前缀

- `kHostDEntryPrefix = "lift_d_"`、`kUEntryPrefix = "u_"`。
- `genHostDEntryName(root)` / `genUEntryName(root)` / `entryNameFor(owner_root)` 定义在 `lift_gen_emit.cpp`；`genFunctionName` 仍返回 `lift_cc_<root>`，所有现有调用点未动。
- 实现没有切换任何发射；`entryNameFor` 目前只被测试调用。符合 C1b-1“只建立符号面”。

## 2. C1b-1 范围 / diff 核实

- `lift_gen.cpp` 的改动全部是诊断 / 报告路径（`reportProtoDabiProbe`、`computeC1aFacts` 的 known 诊断项、`reportC1aEntryOrigins`、`reportC1aAudit` → `reportC1bLocalCallGate`）；`c1aUExceptionRoots()` 改为 policy 引用；没有改 `emitModule` 选择、`dabi_`、`has_old_body_`、`emitProtoCall` / `emitProtoWrapper` / `emitProtoSupport` / `writeAotTable` / `writeAotPin` / `@lift_enter` / 表 / pin / wrapper。没有 C2 / S5 的改动。
- `lift_gen_emit.h` 只多 include policy + 三个 helper 声明；`lift_gen_emit.cpp` 只在 `genFunctionName` 后加三个 helper 定义。没有改任何发射行为。
- `CMakeLists.txt` 只在顶层 `if(LIFT_BUILD_TESTS)` 的既有测试段追加 `lift-entry-model`（`add_executable` + `link lift-build` + 顶层 `add_test`），位置与 `lift-emit-edges` 相邻；`cmakeTestTier()` 对 `if(LIFT_BUILD_TESTS)` 透明，按 §12.4 是 **pure** 档。没有改旧 CTest / 旧测试源。
- 默认产物无行为变化：下面第 5 节独立重生成验证。

**范围内的一个不必改但需知道的事实**：`computeC1aFacts` 生成 U root 的 role 字符串用了 8 位 `hexEa`，导致诊断 key 从 `known.U-seh-root-41389A.root.UExceptionRoot` 变成 `known.U-seh-root-0041389A.root.UExceptionRoot`（详见 must-fix 2）。这是诊断文本，不影响默认产物，但报告说“字符串不变”不对。

## 3. 强制 Local 诊断（独立复算）

### 3.1 命令与 gate 结果

独立执行（不是只读实现报告的日志；输出写到 `/tmp`）：

```bash
cd apps/emulator-lift
./out/emulator-lift-gen \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots aot/closure.txt --closure-gate --c1a-audit \
  --ir-target-cpu apple-m1 \
  --ir-target-features '<与实现报告同款 apple-m1 feature 串>' \
  --intrinsics aot/intrinsics.txt \
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail \
  --host-call-nonstruct --devirt-jmptab --quiet
```

全分量 exit 0；1,332 control（追加 `--proto-dabi-file aot/closure.txt`）exit 0。两趟都只走 probe-only 分支（`lift_gen.cpp:6797-6803`，`--c1a-audit` 在 `:5951-5952` 置 `probe_only`），不写 `.ll` / pin / table / 默认产物。

读数（两趟一致）：

```text
c1a-audit: local-call target.call.D.Local sites=13 distinct=11 self-root-sites=13 local-non-root-sites=0 self-root-distinct=11 local-non-root-distinct=0
c1a-audit: local-call gate=local-non-root-sites=0,local-non-root-distinct=0 (PASS: C1b-2+3 may proceed (subject to C2-1..7 and independent review))
```

13 个 site 均 `target==comp.root=yes`、`comp.blocks.count(target)=1`；11 个 distinct 全是 self-root（`0x40BB60/0x40BBE0/0x40BC20/0x42A180/0x4799F0/0x479FF0/0x47A050/0x47A0A0/0x4A9590/0x4FCFB0/0x50FB02`）。**Gate = PASS；local-non-root 为 0。**

`call-return → Dropped`：

```text
c1a-audit: call-return-dropped target.call-return.D.Dropped sites=6 distinct=6
```

6 个 site/resume：`0x418C8E→0x418C93`（源根 `0x418B90`）、`0x418DFB→0x418E00`（`0x418CC0`）、`0x41B96F→0x41B974`（`0x41B640`）、`0x4346FD→0x434702`（`0x4344A0`）、`0x441DB1→0x441DB6`（`0x441DAD`）、`0x4C7775→0x4C777A`（`0x4C7220`）。两趟一致。

### 3.2 诊断实现是否真从当前数据重算

- `reportC1bLocalCallGate`（`lift_gen.cpp:5117-5253`）只遍历本次 `comps`、本次 `facts.block_owner`、`facts.entry_owner`、`structure`、`dropped`，扫描 `comp.blocks` 的立即数 `call` 目标，`comp.blocks.count(t) != 0` 判 Local，并与 `comp.root` 比较；不是从旧 C1a 日志抄。Dropped 6 个用同一 `c1aClassOf` 与 `dropped` 集重算。
- 仅 `--c1a-audit` 路径调用（`reportC1aAudit` 内），`probe_only` 提前返回，不写产物；独立运行后 `out/aot` sha 未变。
- 门只有 `local-non-root == 0` 这一项，没有把 C2 覆盖门混进来；报告文字也明确“subject to C2-1..7 and independent review”。gate 语义正确。

## 4. 读数一致性（raw / target-D / x87 旧读数）

### 4.1 当前读数

独立运行（all-component）：

```text
proto-dabi: specialized=7320 skipped=1011 of 8331
proto-dabi-probe: target-D coverage (excludes U-exception roots; policy source): requested=8327 eligible=7318 skipped=1009
proto-dabi-probe: u-exception coverage (request-derived): requested=4 eligible=2 skipped=2
```

1,332 control：

```text
proto-dabi: specialized=1144 skipped=188 of 1332
proto-dabi-probe: target-D coverage (excludes U-exception roots; policy source): requested=1330 eligible=1144 skipped=186
proto-dabi-probe: u-exception coverage (request-derived): requested=2 eligible=0 skipped=2
```

### 4.2 raw 与 x87 报告 `7,322/1,009` 的差异归因

不是 C1b-1 policy/诊断的副作用，也不是计数 bug；是 **`c254420d`（deferred proto phi label 修复）使两个非 closure root 从 eligible 变成 skip**：

- 逐 root 比较 `.tmp/v13-c2/x87-probe-all.log`（13:06，pre-`c254420d`，`specialized=7322 skipped=1009`）与本次 all audit，只有 `0x004EF1F6`、`0x004EF974` 两个 root 变了：`eligible` → `skip reason=proto-dabi v1: bb_... guest edge from bb_... has no recorded IR source label (deferred phi label)`。
- 两个 root 都是 `closure-root=no`，所以 1,332 control 的 `1144/188` 未变。
- `.tmp/v13-c2/fix/blocks-phi-probe.log`（13:36，post-`c254420d`、pre-C1b-1）已经显示 `specialized=7320 skipped=1011`，且同样是这两个 root；这早于 C1b-1 工作。C1b-1 的 diff 没有改这段分类逻辑。
- 因此 x87 requirement `01M9YK0VD53B74N36HS7W5HZZM:19` 的“全分量 7,322/1,009”是 **pre-c254 的旧读数**，不是当前 HEAD 的最终读数。建议父级在 main 侧更新/加注（当前为 raw `7,320/1,011`），但这不是 C1b-1 must-fix；报告里“x87 报告当时是 7,322/1,009”也应补上此归因，避免被误读成 C1b-1 回归。

### 4.3 target-D 口径是否正确

正确，没有重复扣 / 漏扣：

- 全分量 raw：`8,331 requested = 7,320 eligible + 1,011 skipped`。
- 4 个 U 例外 root：2 个 U-seh（`0x41389A`/`0x513B90`）当前 eligible，2 个 U-hook（`0x4BA6B0`/`0x4BA890`）当前 skipped（skip 原因都是 host hook entry）。
- 排除这 4 个后：`8,327 requested = 7,318 eligible + 1,009 skipped`（即减去 2 U-seh eligible + 2 U-hook skipped）；`7,318 + 1,009 = 8,327`，自洽。
- control：`1,332 = 1,144 + 188`；selection 只含 2 个 U-hook closure roots（2 skipped）⇒ `1,330 = 1,144 + 186`，自洽。
- target-D skip-histogram 也相应去掉了 U-hook 的 2 个 host-hook 项（`2 host hook` 变为 0），不是把 U-seh 当 skip 重复扣。

**建议**：更新/加注 x87 要求里的旧读数；C1b-1 不改 requirements（按任务约束），由父级在 main 侧处理。C1b-1 报告本身建议加一句“差异来自 c254420d 的两 root”。

## 5. 默认产物不变 / out 档位

独立用当前 `out/emulator-lift-gen` 以 OFF 输入重生成到 `/tmp/c1b1-review-golden`（同 REPORT 的 `--split 8`、`--tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct --devirt-jmptab --quiet`，`--proto-dabi*` 空）：

- 8 份 `lift_aot.part0{0..7}.ll`、`lift_aot.split.txt`、`lift_pin.h`、`lift_table.inc` 的 sha256 与 `.tmp/v13-c1b-impl/golden-before/`、`golden-after2/` **全部相同**；`gen.log`、`unsupported.txt` 也 `cmp` 相同。
- 典型 key：`part00 = fa0231e8…`、`split = 367943eb…`、`pin = 5f70cee6…`、`table = b353297a…`（与实现报告一致）。
- `out/aot` 现有文件 sha256 与 golden 相同；`out/CMakeCache.txt` 仍 `LIFT_AOT_SPLIT=8`、`LIFT_AOT_PROTO_DABI`/`_FILE` 空、`LIFT_AOT_NOTE_WRITE=OFF`；未新建 `out-*`（只有既有 `out-user`）。
- 实现没有改默认发射/选择；`c1aUExceptionRoots` 只是诊断用的 policy 引用，默认生成不经过 `--c1a-audit`/probe 路径。

## 6. 测试 / 守卫 / mutation

- `lift-entry-model`（`tests/entry_model.cpp`）只 include policy + `lift_gen_emit.h`，不读 PE/资产/生成物，无 `LIFT_SKIP`，无 skip；只断言 policy / 前缀 / helper / 当前 `genFunctionName` 仍是 `lift_cc_`。没有发现恒真断言；`expected[]` 的 4 root/kind 是守卫基准，不是从 policy 反抄。
- CMake：`add_executable(lift-entry-model tests/entry_model.cpp)` + `target_link_libraries(... lift-build)` + 顶层 `add_test`（`CMakeLists.txt:1939-1941`）。链接正确、构建通过；`cmakeTestTier` 透明 `if(LIFT_BUILD_TESTS)` ⇒ pure。
- 独立跑：`cmake --build out --target emulator-lift-gen --parallel 4`（`ninja: no work to do`）；`ctest --test-dir out -R '^lift-entry-model$' --output-on-failure` = **1/1 Passed**。
- 按改动面跑的相关源码守卫（全部 named，不是全量）：`tools/test/{lift-ud-gate,du-call,tail-handoff,dabi-jmp-handoff,root-proto-phi,dabi-fsgs}.test.mjs` = **25 pass / 0 fail**；`tools/test/cmake-test-entry.test.mjs` = **3/3 pass**。没有改这些守卫的断言；它们仍锁旧 `lift_cc_`/旧 D 形状，C1b-1 没有动到，C1b-2+3 再按计划改写。
- `node tools/mutate-check.mjs --list`：当前输出与 `.tmp/v13-c1b-impl/mutate-list-before.txt` / `mutate-list-after.txt` **逐字节相同**（`diff -q` 0 行）；exit 1 来自 **3/186 条 HEAD 已有的静态失配**：
  - `lift-aot-ir-target-attrs` 的 `from` 不存在（`from` 写 `comp_.root`，当前 `emitProtoWrapper` 用的是 `root`）；
  - `lift-emit-edges` 的 `from`（`labelFor` 的 localBlockEdge 分支）出现 2 次；HEAD 的 `lift_gen_emit.cpp:5159,6355` 两处相同行，不是本批新增；
  - `src/win32-obj/ddraw_surface.cpp` 的 `from` 不存在。
  三条都不是 C1b-1 引入，也不由本批修复；本批未改 `tools/mutate-check.mjs`，未新增条目（符合 §16 / §5.3 默认）。
- `git diff --check` 无输出（exit 0）；`git status --porcelain` 只有预期 4 M + 2 ??；HEAD `a4c6216d`；无 commit、无新建 `out-*`。

## 7. must-fix（按严重度）

### P1（应在 merge 前修，尤其 C1b-2+3 前）

1. **`isUExceptionEntry(ea, owner_root)` 的 entry 归属语义需要修。** 当前只判 `ea != 0 && isUExceptionRoot(owner_root)`；头注虽写了前置条件，但函数名承诺了它不检查的属性，且 C1b-2+3 会用它决定 kind1 / 表 / lookup / U→D。最小改法：改名/改为 `isInUExceptionComponent(owner_root)`（去掉 `ea`），或让函数接收 owner 的 entry 集合（`std::set`/`std::vector`）并真正 `count(ea)`；测试加非 entry 反例（例：`0x401000` 不是 `0x4BA890` 的 entry）。见 §1.2。

### P2（诊断契约 / 报告准确性，修完即建议 ACCEPT）

2. **恢复 U root 诊断 role 字符串旧格式，或明确接受并改文档；当前 `hexEa` 的 8 位补零改变了 `known.*` key。** `computeC1aFacts` 现在拼 `std::string(u.tag) + "-root-" + hexEa(u.root)`（`lift_gen.cpp:4848-4850`），而旧字符串/文档是 `U-seh-root-41389A`、`U-hook-root-4BA6B0` 等（`docs/03-emulator/v13/c1-entry/c1a.md:642-645`、`logs/c1a/analysis-tables.md:107-109`）；运行结果是 `known.U-seh-root-0041389A.root.UExceptionRoot`（如本次 audit）。实现报告说“字符串不变”不成立。最小改法：role 后缀用不带前导零的 `%X`（或保留原 role 字面量但 root 仍来自 policy）；若确实要统一成 8 位，则需在报告里明确并说明历史 key 对比口径，不能静默改。此项是诊断文本，不改默认产物。
3. **报告/需求读数归因补注；建议父级更新 x87 旧读数。** 当前 raw 全分量 `7,320/1,011` 是 `c254420d` 后的最终读数（`.tmp/v13-c2/fix/blocks-phi-probe.log` 已证），x87 requirement 的 `7,322/1,009` 是 pre-c254 读数。C1b-1 报告与 requirements 应加注或更新（父级 main 侧；本批不写 requirements）。这不是 C1b-1 代码回归。

### P2 — carry-forward（不阻塞 C1b-1）

4. **C1b-2+3 必须更新 `entry_model.cpp` 对 `genFunctionName(0x401000) == "lift_cc_401000"` 的断言。** 这是 C1b-1 锁住“本批不切换发射”的守卫；C1b-2+3 改 host entry/U body 命名后它必然要改，别把它的红误认为回归。新 CTest 名 `lift-entry-model` 已被 C1b-1 使用，C1b-2+3 应扩展它而不是再注册同名 target。
5. **`reportC1bLocalCallGate` 的 `call-return-dropped` 输出把 `source-root` 同时印成 `owner` 与 `source-root`**（`owner=0x<source-root>`），而 `target-owner` 才是目标归属；实现报告表格也按“源分量”解释。语义不碍 gate，但建议把字段名区分（`source-owner` / `source-root`）或直接少印一个，避免后续报告误读。低优先级诊断 nit。

## 8. 风险 / 遗留

- **`isUExceptionEntry` 风险**：本批无生产调用，但 C1b-2+3 会依赖；见 must-fix 1。修好前不要把它当成“已证明 entry 成员关系”。
- **role key 变更**：现有 C1a docs/analysis tables 的 `known.*` key 与当前 audit 输出会不一致；不是 requirement 锚（无 guard 红），但会影响历史日志对比。见 must-fix 2。
- **x87 旧读数**：见 must-fix 3；不是本批回归。
- **C1b-2+3 相关旧守卫**：`lift-ud-gate`/`du-call`/`tail-handoff`/`dabi-jmp-handoff`/`root-proto-phi` 等仍锁旧 D-ABI 形状，C1b-2+3 按 plan 改写；本批它们全绿，未被本批误改。
- **C2 / S5 / C3 未混入**：本批没有改 `dabiUnsupportedReason`、`dabi_`、`has_old_body_`、`emitProtoWrapper`、`writeAotTable`、`lift_iat.h`、`shimShellMigrated`、`--proto-dabi*` 选择；没有 C2/S5 覆盖实现。`out` 仍 OFF / split=8。
- **未做**：未跑全量 ctest / pnpm / full mutation / 产品 boot / SAVE / A/B；这些按 §18 和任务约束不应在本批跑。未执行 `--match`（本批没有新增 mutation 条目）。

## 9. 我读了什么 / 跑了什么

**读：** `.tmp/v13-c1b/c1b-1-impl.md`、`.tmp/v13-c1b/plan.md`（C1b-1 / 顶部后续进度）、`.tmp/v13-c1b/plan-review.md`、`data/requirements/01M9XM0M05N4X0D33VFP1RG3KV.md`、`docs/03-emulator/v13/c1-entry/{design,c1a}.md`、当前 diff、`lift_entry_policy.h`、`tests/entry_model.cpp`、`lift_gen.cpp` / `lift_gen_emit.{h,cpp}` 相关符号、`lift_abi.{h,cpp}`、`aot_run.cpp` / `aot_host.cpp` 相关段、`core/seh.h`、`tools/mutate-check.mjs` 相关条目、`.tmp/v13-c2/x87-probe-all.log`、`.tmp/v13-c2/fix/blocks-phi-probe.log`、`docs/03-emulator/v13/c1-entry/logs/c1a/` 对比。

**跑：**
- `git status --porcelain` / `git rev-parse --short HEAD` / `git diff --check` / `git diff --stat` / `git show HEAD:...`（只读）。
- `cmake --build out --target emulator-lift-gen --parallel 4`（no work）、`ctest --test-dir out -R '^lift-entry-model$' --output-on-failure`（1/1）。
- `node --test tools/test/{lift-ud-gate,du-call,tail-handoff,dabi-jmp-handoff,root-proto-phi,dabi-fsgs}.test.mjs`（25/25）、`node --test tools/test/cmake-test-entry.test.mjs`（3/3）。
- `node tools/mutate-check.mjs --list`（只读；与 before/after 文件逐字节一致；exit 1 = 3 条既有静态失配）。
- 当前 generator 的 `--c1a-audit` 全分量与 `--proto-dabi-file aot/closure.txt` control 两趟（exit 0；只读；读数为 §3、§4）。
- 当前 generator 的 OFF 重生成到 `/tmp/c1b1-review-golden`（全量 `--split 8`；与 golden-before/after2 cmp/sha 一致）。
- 未构建产品 exe、未 boot/SAVE、未跑全量 ctest/pnpm/full mutation、未 commit、未新建 out-*。

## 给父级的一句话

**C1b-1 ACCEPT-with-fixes**：policy 四 root/kind、诊断接入、符号 helper、强制 Local gate（**local-non-root=0，PASS**）和默认 golden 都成立，范围干净；merge 前修 `isUExceptionEntry` 的 entry 归属语义（当前只按 owner 根判断）并把 `known.*` role key 的 8 位补零漂移改回/明确，其余为 carry-forward。raw `7,320/1,011` 与 x87 报告 `7,322/1,009` 的差是 `c254420d` 的 deferred-phi 严化使 `0x4EF1F6`/`0x4EF974` 两个非 closure root 由 eligible 变 skip，不是 C1b-1 bug；target-D `8,327 = 7,318 + 1,009` 是正确排除 4 个 U 例外后的视图，建议父级在 main 侧更新/加注 x87 旧读数。
