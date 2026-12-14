# 变更复审：C1 30 槽 + split=8 全闭包修复（REQ-01M9SCS8AKZ550C33N1R0FNG90）

- 日期：2026-12-15；性质：**只读变更复审**（未改产品代码、未 commit、未跑重型构建/全量测试、未 kill 进程）
- 代码树：`E:\Projects\amayui-re-dev`（HEAD `b971d6ec`）；真相/文档树：`E:\Projects\amayui-re`
- 复审对象：dev 工作树 6 个未提交文件（`git status --porcelain` 实测恰为）：
  `lift_gen.cpp` / `lift_gen_emit.cpp` / `lift_gen_emit.h` / `lift_iat.h` / `tests/cmake/lift_aot_split.cmake` / `tools/test/tail-handoff.test.mjs`
- 未改任何被复审文件；本文件是唯一交付写入（另在 `.tmp` 下生成临时副本 `review-synth-ok/` 与 `review-emit.diff`）。

## 0. 结论

**approve with changes**。split=8 的功能形状、C1 槽集合、空份 `-` 处理、测试改动都没有发现功能级反证；ON 生成/编译/boot-240 有可信日志，但 **ON 的 `--verify-split` 输出、manifest、逐份 functions、确定性哈希未留日志**（只能引用实现报告），OFF 字节不变也只有门控推理、没有同输入对照。

必须改的只有**注释/文案**（见 §5），其中 `lift_iat.h:126` 是本次改判据编号后产生的**错误交叉引用**，`lift_gen_emit.cpp:1822-1826` 仍断言旧的“选中分量全在 part0、shim 与调用点永远同份、internal”设计，必须同步；否则会误导后续实现。没有必须改的功能代码。

---

## 1. 实际执行的命令与读数

### 1.1 工作树 / 差异

```powershell
git -C E:\Projects\amayui-re-dev status --porcelain
git -C E:\Projects\amayui-re-dev diff --stat
git -C E:\Projects\amayui-re-dev diff --check
```

- `status`：恰为上述 6 个文件（`M`）；无新增/删除/未跟踪产品文件。
- `diff --stat`：`lift_gen.cpp 46`、`lift_gen_emit.cpp 456`、`lift_gen_emit.h 5`、`lift_iat.h 98`、`lift_aot_split.cmake 24`、`tail-handoff.test.mjs 53`（总计 597+/85-）。
- `diff --check`：无输出（exit 0）。

### 1.2 纯测试

```powershell
cd E:\Projects\amayui-re-dev
node --test tools/test/tail-handoff.test.mjs
```

读数：**8/8 pass**，exit 0（含改后的 S1/S2）；覆盖：S1 funnel call 唯一、S2 新 declare 路线/OFF 原分支保留。

### 1.3 当前 dev 的 OFF out（已被还原的产物）

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
.\out\emulator-lift-gen.exe --verify-split out/aot --split 8
```

读数：

```
lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=19279084 B)
```

- `out/CMakeCache.txt`：`LIFT_AOT_PROTO_DABI:STRING=` / `_FILE=` / `_SKIP:BOOL=OFF` / `LIFT_AOT_SPLIT:STRING=8`（当前确为 OFF）。
- `out/aot/lift_aot.split.txt`（mtime `2026-12-15 01:50:50`）：8 行 part，functions=1049/601/784/289/771/465/600/3772（Σ=8331），`split=8 functions=8331 bytes=139166331 max-bytes=19279084`；**第三行注释仍是旧文本**（`component roots in ascending EA order, greedily filled...`）⇒ manifest 注释的 OFF 门控在已产出产物上成立。
- 8 个 part 文件的 `define i32 @lift_cc_` 计数逐份与 manifest 一致（1.3 命令旁实测）；8 份均非空。

具名 CTest（dev 当前 OFF out）：

```powershell
ctest --test-dir out -R "^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook)$" --output-on-failure
```

读数：**3/3 Passed**（3.09s / 2.37s / 2.44s）。

### 1.4 空份 `-` 合成正反例（用 **dev** 的当前生成器；main out 的旧 exe 不含新校验，先试会误报 OK）

```powershell
# 现有合成清单是反例：空份写 0x00000000 0x00000000
& E:\Projects\amayui-re-dev\apps\emulator-lift\out\emulator-lift-gen.exe --verify-split E:\Projects\amayui-re\.tmp\v13-wndproc\split8\verify-synthetic --split 2
# 复制后把空份改成 "- -"
& ... --verify-split E:\Projects\amayui-re\.tmp\v13-wndproc\review-synth-ok --split 2
```

读数：

- `0x00000000 0x00000000` ⇒ **exit 1**，stderr：`manifest part 1: functions=0 requires first-root and last-root to be '-' (got '0x00000000' '0x00000000')`。
- `- -` ⇒ **exit 0**，`OK (LIFT_AOT_SPLIT=2; sum-functions=1; max-part=72 B)`。
- 与实现报告 §3 的两条合成读数一致；dev 生成器实际实现了 `functions==0` 才接受 `- -`。

### 1.5 C1 槽集合的静态核对

- `lift_iat.h` 中 `if (m == ... && n == ...) return true;` 实测 **42** 行，键唯一（42 unique）。
- 脚本把 `analysis.md` §7.1 的 30 行与 `lift_iat.h` 的 42 行做集合比较：**analysis 的 30 个键全部在 header 中，无缺失**；header 多出的 12 个正是旧的 12 槽（`createfilea/wsprintfa/setfilepointer/readfile/getfileattributesa/getclientrect/getfilesize/getdrivetypea/getlogicaldrives/getvolumeinformationa/messageboxa/globalfree`），新旧无交集。
- `rg 'destroywindow|showwindow|sendmessagea' apps/emulator-lift/src/gen/lift_iat.h` ⇒ 0 命中；30 槽不含这 3 个回调生产者。`timegettime` 命中 1 条（`winmm`），`getsystemmetrics` 在其中（analysis §3 表漏列该行，但 §7.1 与 design-review §1.2 均列；代码按 §7.1 加，正确）。
- 字节级核对：`lift_iat.h` 中 C1 的 30 条模块/名字/槽 EA/站点注释与 analysis §7.1 的 30 行逐项一致，仅少量补充（如 SetTimer 的 `lpTimerFunc = NULL`、菜单 `addStub (SCOPE no-op)`）。

### 1.6 eff_selected / 原始集合的 `rg` 核对

```powershell
rg -n "proto_dabi_eas" apps/emulator-lift/src/gen/lift_gen_emit.cpp
```

- 在 `emitModuleSplit` 内，原始请求集只用于：`reportProtoDabiCoverage(ir_target, ...)` 的 `requested` 统计（消息面，正确）；`eff_target.proto_dabi_eas = eff_selected`；其余 header / `@lookup_entry` / LPT / `defined` 全部走 `eff_selected`/`proto_target`。
- `emitBodies` 的 skip 不动点结束后 `*eff_selected = proto_target.proto_dabi_eas`（`:11788`）；`emitModuleSplit` 的 `split_support = split > 1 && !eff_selected.empty()`（`:12680`）。
- `externalize_support` 传的是 `split > 1`（`:12664`，未再判 eff 非空）；已核这**不构成 OFF/selected=0 反例**：此时所有 component 的 `dabi_` 均为 false（`emitBodies` 内 `proto_target` 的 eas 为空），`emitProtoSupport()` 只在 dabi 分支调用（`:11275`），所以 support 本来也不会发；`split_support` 为 false 时新 support 块也不发，走原分桶/原拼装。

### 1.7 日志 / 产物证据（只读）

- `split8/on-gen.log`（mtime 01:36:23）：`proto-dabi: specialized=807 skipped=525 of 1332`（:20）、skip 0x4B92F0 首站 `0x4B967B`（:288）、skip 0x4B99B7 首站 `0x4B9A17`（:289）、`lift-gen --check ... => PASS`（:548）。
- `split8/on-gen-run2.log`（01:43:54）：与 run1 的生成输出行一致（两 log 的长度均 52320；差异只是编译步骤 3–6 的构建顺序）。**没有保存 run2 的 SHA 清单**。
- `split8/on-cli.log`（01:41:59）：`[140..147/152]` 8 个 part 均 `clang -c;-O2;-flto`，`[151]` 链接 `amayui-core.dll`、`[152]` 链接 `amayui-cli.exe` ⇒ ON 8 份 IR 真的通过 clang 编译并链接。
- `split8/boot240-on.log`（01:42:08）：`stop : stopped @ eip=00498AE4`（:3234）、`frames : 240`（:3236）、`table ... misses=0`（:3238）、`arena in_use=108595152 peak=108595152 surfaces=21`（:3239）、`shim-shell=4905 shim-shell-esp-bad=0 ... sync-call=0 ...`（:3245）、`proto-dabi-handoff ... total=23861`（:3246）；与实现报告指纹一致。日志本身未含进程 exit code，报告称 `run_exit=0`。
- `split8/sha-run1.txt`：第一行 64 hex + 第二行 8 个逗号分隔 sha（应是 manifest + 8 part）；**没有 run2 对照文件**。
- `split8/verify-synthetic/lift_aot.split.txt` 当前是反例（空份 `0x00000000 0x00000000`），不是正例；正例需运行 `- -` 副本（上面已实测）。

---

## 2. split=8 形状核对（逐条）

1. **门控**：`split_support` 仅在 `split>1 && !eff_selected.empty()` 生效（`:12680`）；OFF / split=1 / 实际 selected=0 走原分桶与原 `@lift_cc_` declare 拼装（`:13026-13054`）。`@shim_p0_*` 的 `internal`→外部只在 `split_external_support_`（由 `split>1` 生成的 support-only 实例设置，`:12710-12711` / `:10715`）时改变；split=1/OFF 不变。manifest 注释只在 `stats.proto_dabi_specialized != 0` 时改（`lift_gen.cpp:5310`），OFF 当前产物第三条注释实测仍为旧文本。**未发现 OFF 字节不变的门控反例**（唯一“代码层面”差异是 externalize_support 对 selected=0 也传 true，但如上无 support 可发，效果为空）。
2. **eff_selected 贯穿**：`@lookup_entry`/support 类型/分桶/`defined`/非 support 声明均以 `eff_selected` 为源；`emitModuleSplit` 内不再用原始 `ir_target.proto_dabi_eas` 做这些决定。✓
3. **命名类型顺序**：
   - part0：`head = support_head + decls + support_defs`，support paragraph 在 body 之前；`support_head` 含 4 基础类型 + 全部 `%g_*` + 12 条 runtime declare；`%GuestOut`/`%ShimOut` 类型在 `support_defs` 内、先于使用它们的函数（已用 `rep_stosd.ll`:117/118/136/150/167/168/171 的既有产物印证 emitProtoSupport 的顺序）。
   - 非 support：4 基础类型 → 引用到的 `%g_*`（closure 时）→ 16 条 runtime declare + 跨份 declare → body。类型全部先于使用。
   - support definitions 只在 part0、置于所有 body 之前；空份 `head` 为空（纯 prologue）。✓
4. **不重复 type/declare/define**：
   - `defined` 除 `genFunctionName`（lift_cc）外，补了 `g_<hx>` / `g_<hx>_s` /（closure）`lift_old_<hx>`，support 份再补 `lookup_entry/lift_enter/lift_call_guest_sync/present` 与全部 `shimShellName(slot)`（`:12808-12825`）。
   - `addDecl` 先扣 `defined`、再以 `declared` 去重（`:12831-12835`）；每份独立。
   - 非 support 的 16 条 runtime declare 与 prologue 的 declare 集合无交集（已核 `emitPrologue` 输出名单；`lift_*` 中没有这 16 个名字），不会产生同 module 重复 declare；`%g_*` 在 closure 下只在 support head/非 support head 各出现一次，body 不重复发。
   - 旧“`@g_<EA>_s` 必须同份”断言/文案已在 dev 全树 `rg` 仅剩测试中的 `doesNotMatch` 断言（`tools/test/tail-handoff.test.mjs:247-249`），无实现残留。✓
5. **跨份 declare 名单**：
   - `@lift_cc_`：保留 `body.find("@lift_cc_")` 子串扫描（覆盖 `ptr @lift_cc_` 地址引用），已核 997 处地址引用风险仍被覆盖。
   - `@lift_old_`：新增 `scan_body` 扫描（完整 hex 串截取），declare i32。
   - `@g_<hx>_s`：新增，带 `%g_<hx>_out`/`_in` 类型；`@g_<hx>` thunk：按 `_s` 后缀区分，declare `%GuestRet`；support 份再对全部 eff_selected 做一次兜底 declare（`:12902-12906`）。
   - `@shim_p0_*`、`@lift_enter`：新增 declare（`@lift_enter` 有 token 边界检查）。
   - runtime 16 条：非 support 全量，support 由 support 文本自带。未发现漏的生成符号类别。
   - 扫描用 `stripIrLineComments`（`:12618-12640`）去掉 `;` 行注释；生成的 IR 当前无字符串字面量（dev OFF 8 份 `rg ' c"|private unnamed_addr|constant \['` 0 命中），所以当前不会误删字符串里的 `;`；这是未来引入字符串字面量时的潜在脆弱点（见 §4）。
   - 唯一保留用 raw `body` 的 `@lift_cc_` 扫描可能从注释拾取符号，但 `defined` 仍扣本份定义；当前产物注释不含这些 token（实测），最多多一条无害 declare。
6. **LPT 分桶**：
   - anchor = `*eff_selected.begin()`（最低选中 EA），固定 part0；`loads[0] = anchor chunk + support_text`（support 字节计入 part0）；其余 items 从排序后的 root 序构造，再按 `(chunks size desc, root EA asc)` stable_sort，按 `loads[b] < loads[best]` 取最小负载、平手取最小桶号（`:12745-12765`）。
   - split<=components 时（lift_gen 前置拒绝 split>components；emitModuleSplit 还 clamp）anchor 占 1 份、剩余 n-1≥split-1，空桶会先被最小桶号填充 ⇒ 无空桶。
   - 桶内 `std::sort(idxs)` 按原始分量顺序拼接（旧规则不变）。✓
7. **非 closure `--proto-dabi` + split>1**：`closure_mode=false` 时非 support header **不发** `%g_*` 类型（`:12989` 起受 `if (closure_mode)` 保护）；selected chunk 的 `finalizeProtoV1` 自己发 `%g_* = type`（非 closure 分支），support 定义也不发 `%g_*`，因此不会 duplicate type；`@g_s` 引用在非 closure 下本就不会出现。✓
8. **空份 `-`**：`verifyAotSplit` 用 `f[6]/f[7]`（不是 f[5]/f[6]），`functions==0` 要求两字段均为 `-`，非空要求 `0x<hex>` 且不能是 `-`；`lift_aot_split.cmake` 同步 `list(GET _f 6/7)` 与相同条件；全仓无其它消费者（rg 只命中这两处与 manifest 写出）。✓ 实测 dev 生成器合成正反例与 OFF verify 均符合。

## 3. C1 核对

- 30 槽与 analysis §7.1 **逐名/模块一致**（脚本集合比较：0 missing；header 42 键唯一）。未含 `DestroyWindow`/`ShowWindow`/`SendMessageA`，也未重复旧 12 槽。
- `timeGetTime` 的注释与 2026-12-14 裁决一致：`shim_shell_slots` 是 D 体壳清单；`clock_direct_sites`、`peek_direct_imports` 由 `lift_gen.cpp:4961-4974` 的 U 体 `import_call_sites`/`fastShimFor` 构造，与 `shimShellMigrated`（`:4884-4892`）相互独立；加 `timeGetTime` 不改两个静态集合。`PeekMessageA` 未加，注释说明其本轮无 D 体站点，正确。
- 逐槽站点/资格注释是从 analysis §7.1 抄录，本次未重读反汇编独立复核其 EA 站点；按复审范围（对照 §7.1 / design-review）一致。
- **注释不准确点**：`lift_iat.h:126` 写“不满足上面 S1b 的 ①/⑤（不是 stdcall、且写 guest 内存）”；本次把判据从 6 条改成 5 条后，第 ⑤ 条已变成“D 体有 call [IAT 槽] 站点”，写成 guest 内存的应是 **④**。这是本次改判据编号引入的错误交叉引用（必须改）。
- 顶层判据块 line 99 的“④ 不写 guest 内存”仍是旧 S1b 的原始判据；line 126 已注明 `wsprintfA` 不满足它、line 234 已注明写 guest 内存自 S2 起不是障碍，因此整体口径可读，但建议在 top block 加一句“S1b 原始判据；后续批次见各自注释”。line 114 的“无快速路径”是 CreateFileA 的事实描述，不是新的入单排除条件，可不改。

## 4. 测试、证据链与残余风险

### 4.1 `tail-handoff.test.mjs`

- **S1 call 计数改动合理**：旧断言 `sites == 2` 把 declare + call 混在一起；split 给非 support header 增加了一条 declare 文本后，按 call 计数（`call void @lift_proto_handoff` === 1）才守得住“唯一 funnel”。改动与实现逐字对得上（8/8 pass）。
- **轻微变弱**：`declares >= 1 && <= 2`（`:129-130`）允许实现只剩 1 条 `declare void @lift_proto_handoff` 文本（若删掉非 support header 那条），形状测试仍绿；虽然缺声明会让 clang/链接失败（响亮），建议直接收紧为 `=== 2`。
- **S2 不再为空**：它断言了新 declare 路线、`split_support`、LPT、OFF 原分支；但只断言源码形态，**没有断言 `defined` 里补了 `g_`/`g_s`/`lift_old_` 与 support 定义名**，也没有断言 `closure_mode` 类型门控。删掉这些 `defined.insert` 行不会让测试红（会被 clang 兜底抓住）。属于 L3 形状锁的覆盖缺口，建议补 2–3 条断言，不构成功能阻塞。

### 4.2 读数可信度

| 证据 | 是否可由日志/现物独立确认 |
|---|---|
| ON 生成 exit 0、`specialized=807 skipped=525`、`--check PASS`、WndProc 首站 DestroyWindow/SendMessageA | ✅ `on-gen.log`/`on-gen-run2.log`/`on-cli.log` |
| ON 8 份 part 过 clang、链接 `amayui-cli` | ✅ `on-cli.log` 152/152 |
| ON boot-240 指纹（exit 0/stop/frames/arena/misses/shim-shell-esp-bad=0/sync-call=0） | 日志确认除 exit code 外各字段；exit 0 为报告 |
| ON `--verify-split OK ... max-part=20341728` | ❌ **无日志/产物**（只有 `impl-split8.md` 文本）；ON manifest 已被 OFF 覆盖 |
| ON manifest 8 份 functions=1042/1041/...（均>0） | ❌ 报告 only |
| ON 确定性（再跑一次 8 份+manifest sha 全同） | ❌ 只有 `sha-run1.txt` 一次哈希；`on-gen.log` 与 run2 输出行相同但不是字节哈希证明 |
| ON 三具名 CTest 3/3 | ❌ 报告 only；本次在 OFF out 实测 3/3 |
| 空份 `-` 正反例 | ✅ 本次用 dev 生成器实测 |
| OFF `--verify-split` 与 3 CTest | ✅ 本次实测 `max-part=19279084`、3/3 |

⇒ **必须重跑才能独立确认的 `<待核>`**：ON `max-part=20,341,728`（20 MiB 判据的核心读数）、8 份 functions>0、确定性哈希、ON CTest 3/3、ON part00 的 42 个 `define @shim_p0_*` 计数。最小代价：用现成生成器按 ON 参数跑到**临时目录**（或保留 ON out 后跑 `--verify-split`），不需要重型构建/全量测试；当前 dev out 是 OFF，不能拿它冒充 ON。

### 4.3 OFF 与 main 基线

- **同意“不可比、不是本改动反例”**：main/dev HEAD 同为 `b971d6ec`、`aot/closure.txt` sha256 同为 `1A230A2D...F48AA7D`，但 main 现成 `out/aot/lift_pin.h` 是 `LIFT_AOT_PIN_FUNCTIONS 10510u`，dev 是 `8331u`；main part00 的 S7 头 `宿主ret=5354 ... 合计=5962`、`resume-tail=899`，dev `宿主ret=5550 ... 合计=3376`、`resume-tail=102`；main 产物 mtime 为 `2026-12-14 10:19`、dev 为 `2026-12-15 01:50`。这是不同输入/生成器选项/陈旧基线的差异，不能用来否定本次 OFF 门控。
- **OFF 字节不变目前只有门控推理**，没有同输入（HEAD 生成器）对照：报告的“注释改动后重跑生成，OFF sha 一致”也未在 `.tmp` 留哈希。最小代价：用 HEAD（未改生成器）按同一 OFF 参数生成到临时 out，与当前 dev 的 8 份 + manifest 比 9 个 sha；只需重建/取得旧生成器 + 一次生成，不是全量构建。当前 OFF manifest 的第三行旧文案可作为“注释门控生效”的现物证据，但不足以覆盖 8 个 part 字节。

### 4.4 残余风险 / 会静默坏掉的面

- **20 MiB 余量只有 629,792 B（3.0%）**：当前 max-part 与 `kMaxPartBytes` 的余量偏薄。后续再加槽（或让更多根 specialized）会增大总字节与 support 文本；ON 总字节比 OFF 多 ~23.5 MB（807 个 specialized 根平均 ~29 KB/根），**再增加约 20 个 specialized 根就可能吃掉余量**。每批改槽后必须重新读实际 `max-part`；若超界，按设计裁决改 `LIFT_AOT_SPLIT`/上界，不要静默沿用。LPT 的负载只计 chunk+support，未计每份 per-part header/declare（约几十 KB）——当前实测仍在界内，但这是余量估计的保守度缺口。
- **`stripIrLineComments` 不处理字符串字面量**：当前生成的 IR 没有字符串常量（OFF 8 份已 rg 验证）；若未来引入带 `;` 的字符串/引号标识符，会截断该行并漏扫引用 ⇒ 典型结果是 clang 硬错（响亮），不是静默错；若截断的是无害 token 则无影响。可后置加固（跳过引号内）。
- **`support_text.find("define ")`** 当前安全（support 文本无注释、首个 define 就是 `@lookup_entry`）；若未来 support 文本加含 `define ` 的注释，会切错位置，clang 会大声失败，不会静默。
- **`@lift_cc_` 扫描用 raw body**：注释里若写 `@lift_cc_...` 会多发无用 declare；不会造成 duplicate define（`defined` 扣除），属噪声风险。
- **`verifyAotSplit` 只校验根字段格式**，不校验 first/last 是否真的是该份实际首末根（既有口径）；不是本次新增的静默面。
- C1 槽注释 line 126 的错误交叉引用若保留，属于文档误导而非运行期静默；必须一并修。
- 旧 `@g_<EA>_s` 同份断言的生成期硬检查已被删除，改为依赖 clang/link 兜底；设计复审已接受（clang 会响亮红），但生成期不再早点位点名，属于知情的验证强度下降。

## 5. 必须改（精确到文件:行 + 最小修法）

1. **`apps/emulator-lift/src/gen/lift_iat.h:126`**  
   原文：`⚠ 它不满足上面 S1b 的 ①/⑤（不是 stdcall、且写 guest 内存）`  
   最小修法：把 `①/⑤` 改为 **`①/④`**（本次判据重编号后“写 guest 内存”是 ④；或直接写“不是 stdcall、且写 guest 内存”，不引用编号）。理由：这是本次改动重编号引入的错误交叉引用。
2. **`apps/emulator-lift/src/gen/lift_gen_emit.cpp:1822-1826`**（`shimShellName` 上方注释）  
   原文仍写：“`<ctx>` = 模块 part 0：`--proto-dabi` 选中的 component **全部**放进 part 0（`emitModuleSplit` 的 P2b-2 注记）⇒ 薄壳与它的调用点永远在同一份 `.ll` 里。`internal` ⇒ 不导出符号”。  
   最小修法：改为 split=1 保持 `internal`/同份；split>1 薄壳只定义在 support 份 part0、外部 linkage、其它份按引用 declare。否则与本次修复直接矛盾。
3. **`apps/emulator-lift/src/gen/lift_gen_emit.cpp:10308-10309`**（`emitProtoSupport` 头注）  
   原文：“类型 / declare 放在**本份 chunk**（module scope，split 的其它 part 一个字节都不变）… 本 chunk 在 prologue 之后、body 之前”。  
   最小修法：改为 split=1 嵌在首个 selected chunk；split>1 support 由 `emitModuleSplit` 单独发到 part0，其它 part 发自己的最小 header/declare。否则与 `split>1` 新形状矛盾。

> 以上 3 条都是注释同步，不改运行语义。若父级认为提交前必须只修功能项，则功能代码本身为 approve；但按“注释/文案准确性”口径应随本批一起落。

## 6. 可后置 / 建议

- `tools/test/tail-handoff.test.mjs:129-130`：`declares` 从 `>=1 && <=2` 收紧为 `=== 2`；S2 补断言 `defined.insert("g_"...)` / `g_*_s` / `lift_old_` / support 定义名（补覆盖缺口，不新增 mutation）。
- `apps/emulator-lift/src/gen/lift_gen.cpp:3586`（verify 头注）与 `:3924`（错误文案 `above the 20 MB bound`）统一为 `20 MiB`；`lift_aot_split.cmake` 已改，非功能。
- 顶层 `lift_iat.h:99` 的 S1b 判据块加一句“S1b 原始判据；后续批次见各自注释（写 guest 内存自 S2 起不是障碍）”，避免 ④ 与后文例外段看起来冲突。
- 设计复审提到的 `docs/03-emulator/aot-function-abi-design.md` 旧“选中 D 分量都在 part0”口径：仍待合并后在 **main** 更新（不在本批 dev 代码）。
- 可选生成期“定义 ∪ declare 覆盖”自检（设计复审 §6.2 已建议、非必须）；若做，注意跳过注释/区分 `@g_<hx>` 与 `@g_<hx>_s`/把 support 定义计入，且不加 CTest 的话只作生成期 fail。
- 对 `stripIrLineComments` 可加引号状态机（跳过 `"..."` 内的 `;`），避免未来 IR 含字符串字面量时截断。

## 7. `<待核>`（需重跑/保留产物）

1. ON `--verify-split` 实际输出与 manifest：`max-part=20,341,728`、8 份 functions=1042/1041/1041/1042/1041/1041/1041/1042、manifest 第三行新注释。
2. ON 确定性：第二次生成的 9 个 sha 应与第一次逐字节一致（需保存 run2 哈希，当前只有 `sha-run1.txt`）。
3. ON 3 个具名 CTest 3/3（当前只有报告；OFF 已实测 3/3）。
4. ON part00 `define @shim_p0_*` 实测 42（当前 static 计数=42 已核，但 ON 产物已被覆盖）。
5. `boot240-on.log` 的 `run_exit=0` 未落在日志中（报告称有；指纹字段日志已核对）。
6. OFF 字节不变的同输入对照（HEAD 生成器 + 同一 OFF 参数 → 9 sha；当前没有保存）。

## 8. 提交切分建议

建议 3 条（至少把 C1 与 split 修复分开）：

1. **C1**：`lift_iat.h`（30 槽 + 注释修正，含 §5-1 的 `①/④` 修正）——`fix: add 30 safe shim slots for WndProc`。
2. **空份 `-` 修复**：`lift_gen.cpp` 的 manifest 空份 `-` + `verifyAotSplit` 根字段条件 + `kMaxPartBytes` 文案；`tests/cmake/lift_aot_split.cmake`（+ 建议的 20 MiB 文案统一）——`fix: split manifest empty parts use '-'`。可独立先落；ON split=8 中间态仍会因 part0 超界而红，但不崩。
3. **split=8 散桶/support/declare**：`lift_gen_emit.cpp/.h`（support 拆分、跨份 declare、eff 集合、LPT、shim 外部化、旧断言删除 + §5-2/§5-3 注释同步）、`lift_gen.cpp` 的条件 manifest 分桶注释、`tools/test/tail-handoff.test.mjs`——`fix: split8 distribute D components with per-part support/declares`。

不建议把第 3 条再拆成“空桶 vs 散桶”两提交之后还混入上界/SPLIT 改动；上界/SPLIT 本轮不改，若未来需要超界裁决应单列提交。若追求 diff 可审性，可把第 3 条再拆“support/declare 先落、保留旧钉桶”与“LPT/eff/shim external/删旧断言”两条（设计复审 §7 的 ②a/②b），但非必需；关键是声明/support 外置必须先于散桶/删断言。

## 9. 最终意见

**approve with changes**：功能上未发现必须改的反证；split=8 的 eff 集合、类型/声明顺序、去重、LPT 无空桶、空份 `-`、非 closure 分支均按设计落实，测试 8/8 与 OFF verify/3 CTest 通过。合并前请完成 §5 的 3 处注释修正；若要把“ON max-part / 8 份 functions>0 / 确定性”当作独立审计结论而非引用实现报告，按 §7 用 ON 生成到临时目录跑一次 `--verify-split` 取证。OFF 字节不变目前只能引用门控推理，main 的 10510/8331 基线差异已确认不可比，不构成反例。
