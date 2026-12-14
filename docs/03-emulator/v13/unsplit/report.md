# 闭包 root 不切碎 guest 函数 — 实现报告

- 日期：2026-12-14（Asia/Shanghai）· 仓库 `main` · 环境 macOS arm64 · 构建树 `apps/emulator-lift/out`（RelWithDebInfo / Ninja）
- 本任务提交：`d34466ea`（S1）、`ca712329`（S2）。**S3 没有 tracked 差异**（生成物在 gitignored 的 `out/`，读数在 `.tmp/`），所以没有第三条提交。
- 边界遵守：⛔ 未改 `data/**`、`docs/**`、`corpus/**`、`out-user/`；未回退 S1–S3 尾转代码。
- `node tools/experience.mjs status`：动手前 **INACTIVE**；收工后 **INACTIVE**。
- 父级已裁决、照办不再裁决：① 规则 ④ = 一次只提升一个最小 uncovered 种子并重展开；② `--prune <旧 closure>` 以旧根集为覆盖目标 + hard roots + `--keep-manual`；③ 格式不变、root 文件继续是 D-ABI 选择集；④ 本次不做严格 function-only / entry-only（残留多根 span / 动态入口记账）；⑤ 不回退 S1–S3；⑥ 接受 `specialized` 覆盖变化，如实记读数。

---

## S1

### 改了什么（`apps/emulator-lift/src/gen/closure_build.cpp`，提交 `d34466ea`）

- **规则 ④**：从“把当前全部 uncovered 一次插入 → 重展开”改成：
  - 每次只选**最小 EA** 的一个 uncovered 目标提升为 `indirect-entry`；
  - 立刻重展开到不动点；
  - `Expand` **未改**（它本来就跟随 `call` 的返回地址与 `jcc` 的两臂）。
- **最小性回收**：贪心按最小 EA 顺序提升，晚补的种子可能回连覆盖早补的种子（实测有 1 个）；收敛后逐个试删，只有“删掉后仍覆盖全部目标”才删。这保证 `--guard` 的判据（被其它根覆盖的 indirect-entry 根 = 0）成立。候选按提升顺序（= EA 升序）试删，确定性；覆盖随根集缩小单调不增，一次扫描即不可约。
- **`--prune <旧 closure>`**：与 `--census` 二选一。旧 closure 的**全部根**是覆盖目标：
  - `pe-entry` / `call-target` 原样作为 hard 根保留；
  - `--keep-manual` 时旧 closure 里的手工 overlay（`ida-fn-start`）原 tag 带过；不给时**拒绝写入（exit 2）**，不静默丢；
  - 其余旧根只当目标，按规则 ④ 贪心补 `indirect-entry` 种子。
  - `--help` 已补 `--prune` / `--guard`，并更新文件头规则说明与生成的 `closure.txt` 头注释。
- **`--guard <closure>`**（只读，不需要 `--out`，不写文件）：读 PE + closure.txt；对每个 `indirect-entry` 根检查它是否被**其它根**的静态展开覆盖（先减 hard 根展开判一次快速红，再逐个 `roots \ {ea}` 判），有则 exit 1。判据**不是**“不得是 call 下一句 / jcc 落点”（那会误杀最小种子）。
- `--keep-manual` 的原有安全行为在 prune 档保留：不带它而对含 `ida-fn-start` 的旧 closure 跑 `--prune` ⇒ exit 2（实测原文见下）。

### 确定性读数

```bash
apps/emulator-lift/out/emulator-lift-closure \
  --exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --prune apps/emulator-lift/aot/closure.txt --keep-manual \
  --out .tmp/unsplit/prune-a.txt
# 同命令再跑一次 → .tmp/unsplit/prune-b.txt
cmp .tmp/unsplit/prune-a.txt .tmp/unsplit/prune-b.txt   # 0（逐字节相同）
sha256sum .tmp/unsplit/prune-a.txt .tmp/unsplit/prune-b.txt
# 两次都是 1a230a2dfd2fcf5afac475de94109894b65fb9b17365258658e33b4ebf48aa7d
```

输出（stdout，两次相同）：

```
closure: prune-old-roots=3376 hard=1056 manual=99 seeds=276 roots=1332 uncovered-old-roots=0 redundant-seeds-dropped=1 covered-blocks=20506 covered-insns=102213
```

- **新根数 = 1,332**（`hard=1,056` + `manual=99` 含在 hard 内 + `seeds=276`）；**`uncovered-old-roots=0`**。
- 与设计审计的预测 `≈1,308 = 1,056 hard + ~252 seeds` 的差额是实际 `Expand`（PE 字节）与审计 `.lst` 脚本的差：
  - 审计新增 252 vs 实际 276：多 27（**18 个落在 `.lst` 的 `COLLAPSED FUNCTION` 区间、该区间没有指令行**；审计的 `absorb_spans` 启发式把它们当已覆盖，PE 静态展开不认；另 2 imm + 7 jpt 是实际 PE 语义差），少 3（`0x42A4F9` 被其它根覆盖后作为冗余种子回收，`0x4B95CC` / `0x4E4D7D` 实际 `Expand` 已覆盖）。
  - 这是 **PE `Expand` 口径下的真实最小种子数**；⛔ 没有为了凑 1,308 把旧根加回去，也没有引入 `.lst` 依赖。
- 手工 overlay 安全（实测 exit=2，且不写文件）：

```
emulator-lift-closure: `apps/emulator-lift/aot/closure.txt`（--prune 输入）里有 99 行**手工 overlay**...
  => 直接重生成会静默丢掉这些根 ... 拒绝写入（exit 2）
```

### 五闸与守卫

**`lift-gen --check`（新 closure）**：

```
lift-gen --check: roots=1332 soft-roots=7132(call=2579 store-imm=454 data-ptr=2856 jmptab=665 jmptab-item=578) blocks=74664 tables=70 passes=2 out-of-text=0 undecodable=0 order=ok entry=present => PASS
```

**守卫（新 closure）**：

```
closure-guard: roots=1332 hard=1056 indirect=276 covered-indirect-roots=0 => PASS
```

**守卫（旧 closure，证明能红）**：

```
emulator-lift-closure: --guard FAIL —— 2044 个 `indirect-entry` 根被其它根的静态展开覆盖（例： 00401A7B 00401A81 00401A87 00401C6B 00401C71 00401C77 00403ABB 00403AC1 00403AC7 00407C63 00407DA2 00419684 00419AC3 00419B20 00419B93 00419C96 …）
```

**变异（规则 ④ 回退为旧版整批提升）— 红原文**：

- 变异：把 ④ 的“只提升一个”改回“把所有当前 uncovered 目标一次全部提升”，并同时撤回最小性回收（这两部分同属规则 ④ 的新实现；若只改批量但保留回收，输出仍会被回收成无覆盖根，见下“诚实注记”）。
- 变异后 `--prune` 输出：

```
closure: prune-old-roots=3376 hard=1056 manual=99 seeds=2320 roots=3376 uncovered-old-roots=0 redundant-seeds-dropped=0 covered-blocks=20515 covered-insns=102213
```

- 对该输出跑 `--guard`：

```
emulator-lift-closure: --guard FAIL —— 2044 个 `indirect-entry` 根被其它根的静态展开覆盖（例： 00401A7B 00401A81 00401A87 00401C6B 00401C71 00401C77 00403ABB 00403AC1 00403AC7 00407C63 00407DA2 00419684 00419AC3 00419B20 00419B93 00419C96 …）
```

变异后源文件已按备份恢复（sha256 与改前一致 `b89123d0…`），重新构建，`--guard` 回到 PASS。

**诚实注记（变异判据的边界）**：守卫检查的是**输出不变量**（被其它根覆盖的 indirect-entry 根为 0）。若只把批量提升改回来而保留最小性回收，回收步骤会把批量提升产生的冗余根再删掉 ⇒ 输出仍会过守卫；能红的是“整批提升且没有最小性回收”（即旧规则 ④ 的完整回退）。这也是为什么 276 个种子里原先有 1 个（`0x42A4F9`，call 返回、后来被其它种子覆盖）必须由最小性回收删掉，而不是留下。

---

## S2

### 新 `aot/closure.txt`（提交 `ca712329`）

生成：上面的 `--prune` 命令输出（`--keep-manual`），复制到 `apps/emulator-lift/aot/closure.txt`。

| | 旧 | 新 |
|---|---:|---:|
| 文件行数 | 3,394（18 行头 + 3,376 根） | 1,355（23 行头 + 1,332 根） |
| 根数 | 3,376 | **1,332** |
| `pe-entry` | 1 | 1 |
| `call-target` | 956 | 956 |
| `ida-fn-start`（手工 overlay） | 99 | 99 |
| `indirect-entry` | 2,320 | **276** |

- 所有旧 hard 根（1,056）仍在，旧根全部被新根静态覆盖（`--prune` 的 `uncovered-old-roots=0` + 新 closure 的 `--guard` PASS）。
- D-ABI 选择集**未解耦**，仍是同一份 closure 文件（父级裁决 ③）。

### 新种子 276 的形态（照设计 Q2.3 的 `.lst` 前驱/引用口径）

| 形态 | 审计预测（252 种子） | 实际（276 种子） |
|---|---:|---:|
| `imm` / offset 引用 | 125 | 127 |
| `after-ret`（前驱 ret/retn） | 77 | 77 |
| `jpt`（IDA 跳表项） | 36 | 43 |
| `span_start`（IDA 段起点） | 6 | 6 |
| `after-jmp` | 5 | 5 |
| `call-ret` | 2 | 0 |
| `mov` | 1 | 0 |
| `.lst` 折叠 span 内 / 无指令行（`mapped-other/None`） | — | 18 |

（实际比审计多 24：+18 折叠 span、+7 jpt、+2 imm、−3（两个 call-ret、一个 mov）。其中 0x42A4F9 已由最小性回收。）

### 守卫测试 + 依赖锚清查

- 新增 CTest `lift-closure-unsplit`（顶层无条件 ⇒ pure 档）：

```cmake
add_test(NAME lift-closure-unsplit
    COMMAND emulator-lift-closure --guard "${LIFT_AOT_CLOSURE}" --exe "${LIFT_AOT_AGE_EXE}")
```

- `rg '3376|closure' apps/emulator-lift/tests tools/test`：**没有 `3376` 断言**，也没有断言具体 closure root 列表；只有 `closure_imm32.cpp`（断言 `0x4F80E0` **不在** closure，仍成立）与源码形态测试的 `closure` 字样，不依赖根集。
- 受影响的具名回归（改后新 closure、当前形状）：

```
ctest --test-dir apps/emulator-lift/out -R '^(lift-closure-unsplit|lift-closure-imm32|lift-aot-ir-verify|proto-rep-lifted)$' --output-on-failure
# 100% tests passed out of 4（proto-rep-lifted / lift-aot-ir-verify / lift-closure-imm32 / lift-closure-unsplit）
```

- `node --test tools/test/cmake-test-entry.test.mjs` 当前**红**，但 8 条都是既有的其他条目/例外表问题（`proto-dabi`、`sync-call`、`d3dx9/x-parse`、`d3dx9/mesh-hierarchy`、`proto-rep-lifted` 的 finish 名；`conformance*` 例外表过期），**没有点名本次新增的 `lift-closure-unsplit`**；本次条目两个 flag `--guard` / `--exe` 都在 `closure_build.cpp` 有字面量分派。未顺手修改无关测试（不在本任务面）。
- 既有 mutation 条目 `lift-closure-imm32` 未动、未新增 mutation 条目（父级裁决/设计 Q4）。

---

## S3

### 构建 / 重生成

- 新 closure 进树后，构建自动触发 `lift-aot` 的 closure-gate 生成与重新编译：生成器输出五闸 PASS（见 S1），`out/aot` 重新生成；`amayui-cli` / `libamayui-core` 重链。
- OFF 配置（`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`）：

```bash
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-after-unsplit
# → off-after-unsplit-result.txt: configure_exit=0 build_exit=0 verdict=off-restored
```

`iterate.sh --restore-off` 只还原不跑；OFF boot-240 按脚本同样的 CLI 参数手动跑，导入同一份日志：
（⚠ `iterate.sh --parse-only <log> --label X` 会先截断 `<X>.log`；`X` 必须与输入 log 文件名不同。本次用 `--label off-after-unsplit-run-parse` 读 `off-after-unsplit-run.log`。）

```bash
cd apps/emulator-lift
./out/amayui-cli --game-dir ../../links/install --appdata <私有> --present headless \
  --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
# 重定向到 .tmp/v13-onmac/off-after-unsplit-run.log；再用 iterate.sh --parse-only ... --label off-after-unsplit-run-parse
```

**OFF boot-240 读数**（`off-after-unsplit-run-parse-result.txt`）：

- `shape=split8-O2-lto-abi` · `run_exit=0` · `oracle=green`
- `stop_reason=stopped` · `stop_ea=00498AE4` · `frames=240`
- `arena_in_use=108595152` / `arena_peak=108595152` / `arena_surfaces=21`（`heap_blocks=6665`）
- `table_entries=34161` · `table_lookups=1832237` · `table_hits=1832237` · **`table_misses=0`**

⇒ 与任务书要求的三态指纹逐项一致（`00498AE4` / `240` / `108595152/108595152/21` / `misses=0`）。

### ON 全闭包（新 closure）

```bash
bash .tmp/v13-onmac/roots.sh all    # 生成 .tmp/v13-onmac/roots/prefix-1332.txt
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-1332.txt \
  --label on-unsplit --split 1 --stats --hard-timeout 3600
```

- `oracle=green` / `verdict=ok`；`run_exit=0`；`stop_ea=00498AE4`；`frames=240`；`arena=108595152/108595152/21`；`table_misses=0`；`shape=single-O2-lto-abi`。
- `proto-dabi: specialized=714 skipped=618 of 1332`（**714 + 618 == 1332**，判据成立；`ir_d_bodies=714`、`ir_thunks=714`、`ir_seam=1`）。
  - 旧读数：`specialized=2635 skipped=741 of 3376`；新值落在设计外推 **660–721** 区间内。
- `lift-gen --check: roots=1332 ... blocks=74664 ... => PASS`；pin 行：`roots=1332 entries=34161 funcs=8331`（旧 `entries=35345 functions=10510`）。
- 运行期 `table`：`entries=34161 lookups=1749554 hits=1749554 misses=0`。
- 运行期 `proto-dabi: dispatches=739216 ... d2d-calls=77970 d2d-ok=76330 ... shim-shell=3917 ...`。

### 改前/改后统计（同一 HEAD 族，仅闭包变化；旧值取自 `.tmp/v13-onmac/tail-s3-result.txt` / 任务书）

| 读数 | 旧（closure 3,376，ON） | 新（closure 1,332，ON） |
|---|---:|---:|
| `specialized / skipped / of` | 2635 / 741 / 3376 | **714 / 618 / 1332** |
| `table lookups`（ON boot-240） | 2,452,255 | **1,749,554** |
| `table entries` | 35,345 | 34,161 |
| `proto-dabi: dispatches` | 1,524,130 | 739,216 |
| `d2d-calls` | 170,558 | 77,970 |
| `shim-shell` | 3,929 | 3,917 |
| `table misses` | 0 | 0 |

旧 OFF 的 `table lookups` 任务书给 2,243,809.5；新 OFF 实测 1,832,237。两者均不为墙钟 A/B 判据。

### 跨分量尾转站点 / 环闸口

静态（构建期日志 `.tmp/v13-onmac/on-unsplit.build.log`）：

```
proto-dabi-handoff-sites: hook=0 dyn=220 resume-d2d=0 resume-shell=0 resume-du=0 cycle-keep=0 other=0 total=220
proto-dabi-tail: candidates-droot=13 (jcc=0 inline=13) transferred-droot=13 (jcc=0 inline=13) skipped-cycle=0 (jcc=0 inline=0) candidates-uref=79 (jcc=23 inline=56) transferred-uref=79 (jcc=23 inline=56) cycle-sccs=0 cycle-nodes=0 cycle-gate-sites=0
```

- 设计口径的静态跨分量候选 `candidates-droot + candidates-uref`：**1,822 → 92**（1,340+482 → 13+79）；transferred：1,741 → 92；`skipped-cycle`：81 → **0**。
- `proto-dabi-handoff-sites` 静态总计：1,153 → 220（`dyn` 254→220；`resume-d2d` 373→0、`resume-shell` 7→0、`resume-du` 438→0；`cycle-keep` 81→**0**；`hook` 0）。
- 环闸口：`cycle-sccs=19 → 0`、`cycle-nodes=69 → 0`、`cycle-gate-sites=81 → 0`（设计预测 19 SCC → 0 成立）。
- `bb_tail_` / `bb_exit_`（`out/aot/lift_aot.ll`，对比 `.tmp/tail/s3-lift_aot.ll` 旧 S3 IR）：
  - `bb_tail_` 唯一 label：1075 → **19**；出现次数 2372 → **46**；
  - `bb_exit_` 出现次数：791 → **377**。
  - （`bb_tail_` 只给需要独立块的 jcc 臂等；直接 jmp/fallthrough 的 inline 转移不产生 label，所以它与 `transferred=92` 不是同一口径。）
- 运行期 `proto-dabi-handoff:` 来源计数：
  - 旧：`dyn=80829 resume-d2d=86921 resume-shell=3076 resume-du=310719 cycle-keep=39451 total=520996`
  - 新：`dyn=22678 resume-d2d=0 resume-shell=0 resume-du=0 cycle-keep=0 total=22678`
  - `cycle-keep` 大幅下降并归零；设计预测的环保留消失成立。

### 收工

```bash
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore   # configure_exit=0 build_exit=0
grep '^LIFT_AOT_PROTO_DABI' apps/emulator-lift/out/CMakeCache.txt
# LIFT_AOT_PROTO_DABI:STRING=
# LIFT_AOT_PROTO_DABI_FILE:FILEPATH=
# LIFT_AOT_PROTO_DABI_SKIP:BOOL=OFF
git status --porcelain   # 空
node tools/experience.mjs status   # INACTIVE
```

---

## 记账

### 残留 `indirect-entry` 根（不伪装成函数边界）

- **276 个** `indirect-entry` 根仍是 root（都是新 closure 的最小种子，`--guard` 证实没有一个是“被其它根覆盖”的冗余根）。
- 形态（`.lst` 口径）：`imm` 127 · `after-ret` 77 · `jpt` 43 · `COLLAPSED span 内/无 .lst 指令` 18 · `span_start` 6 · `after-jmp` 5。
  - 其中 **170 个（127 imm + 43 jpt）** 是 `lift-gen` 静态扫描可发现的软根目标；6 个是 IDA 段起点。
  - 剩下的 **100 个**（77 after-ret + 18 collapsed + 5 after-jmp）是“静态解释不了”的候选，包含 IDA 未识别代码区起点（如 0x51C140 一族）与真正的间接入口候选。**这是上界，不是“真正动态入口”的精确计数**：没有做运行时入口 trace，无法在本次内把两者分开。真正动态入口继续留 root（父级裁决 ④ 的兜底）。
- **多根 IDA span：24 个**（旧 closure：1,255 个有根 span、最大 298 根/span；新：1,252 个有根 span、**24 个多根**、**最大 11**，另有 **11 个根落在任何 IDA span 外**）。
  - 多根 span（span 起点(根数)）：`0x4e78e0(11)`、`0x4ca280(10)`、`0x4c7220(8)`、`0x4e74b0(7)`、`0x502e9a(7)`、`0x41bf50(5)`、`0x42b4b0(4)`、`0x4f4842(4)`、`0x41b640(3)`、`0x41c300(3)`、`0x42a420(3)`、`0x42aea0(3)`、`0x4f0a01(3)`、`0x418cc0(2)`、`0x42ba00(2)`、`0x42bf60(2)`、`0x4b92f0(2)`、`0x4e4bf0(2)`、`0x4e786f(2)`、`0x4e8701(2)`、`0x4e8b7a(2)`、`0x4ede2f(2)`、`0x4f3a1f(2)`、`0x4f3d28(2)`。
  - 设计预测的“20 个多根 span（max 10）”是 `.lst` 脚本口径；实际 PE/Expand 口径为 24 个（max 11 @ 0x4e78e0 collapsed）。⛔ 没有为凑数把根加回去。
- **仍有软根/提升切分**：`lift-gen --check` 报 `soft-roots=7132`（call 2579 / store-imm 454 / data-ptr 2856 / jmptab 665 / jmptab-item 578）；pin 的 `funcs=8331`（旧 10,510）。⇒ 闭包根回到更大粒度 ≠ 分量=guest 函数；软根折叠 / 真动态 entry-only 仍属于设计 S4、本任务未做。
- D-ABI：`specialized=714` 个函数（旧 2635 个根），`skipped=618`；`specialized+skipped==roots`。`--proto-dabi-file` 仍与 root 文件同源（未解耦），没有为保 specialized 加回根。

---

## 需要父级/用户后续裁决的点

- **没有阻塞性新裁决**：父级 ①–⑥ 已全部照办；本次没有触发失败分支（`--prune` 覆盖完整 `uncovered-old-roots=0`；OFF/ON 都 green；五闸 PASS）。
- 后续工作项（不阻断本次）：
  1. **S4 / 严格 function-only / entry-only**：24 个多根 span、100 个静态不可判候选、软根 7,132 仍在；是否做软根折叠与动态 entry-only 是独立设计。
  2. **设计预测的 38 vs 实测 92**（`candidates-droot` + `candidates-uref`）：残留来自 24 个多根 span / 软根 / promotion 分量；是否接受该残留或继续收（S4）需要另单。
  3. **文档/需求 rebaseline**：`docs/**` / `data/requirements/**` 里的旧 3,376/2,635/741 等读数按任务约束未改；需在允许时重钉。
  4. **`cmake-test-entry` 工具链测试的既有红**（与本改无关，见 S2）需要另行处置。
  5. **守卫判据的变异边界**（S1 诚实注记）：守卫守的是输出不变量；若只把批量提升改回但保留最小性回收，输出仍绿。是否要把“算法路径”也做成可变异守卫，请父级决定（本次按“不新增 mutation 条目”办）。

---

## 没做

- ⛔ 未做严格 function-only / entry-only；未改 `partitionComponents` / 软根折叠（S4）。
- ⛔ 未做墙钟 A/B（按任务与 AGENTS §12.6）。
- ⛔ 未改 `data/**`、`docs/**`、`corpus/**`、`out-user/`；未更新需求树里的旧数字。
- ⛔ 未回退 S1–S3 尾转代码（保留）。
- ⛔ 未新增 mutation 条目，未跑全量 `ctest` / `pnpm test`（AGENTS §18：只跑受影响具名用例；本次跑了 S2 的 4 条具名 CTest 与 `cmake-test-entry` 工具链守卫，并已注明后者既有红）。
- ⛔ 未做 `--ida <lst>`（设计里的可选第二档，父级裁决未要求）。
- ⛔ S3 没有 tracked 文件变化，因此没有第三条提交；若父级要求“读数提交”，落点只能是 docs/requirements（本次禁止）。
