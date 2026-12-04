# AOT GPR / `%st` 选择性写回（GPR-SSA）评估：阶段 0 基线读数

> 读数日期 **2026-12-01** · 平台 **Darwin 25.3 arm64**（Apple M3 Pro / 12 核）· 仓库 `main` @ `663ac67`（工作树干净）·
> 口径 `build=macos-arm64/RelWithDebInfo` · `git=663ac67` · `exe_sha256=c95b05d5e8ca9919…` · `shape=split8-O2-lto-abi`
> （split=8 · `-O2` · `-flto` · 执行源 pin `1937f086…` / entry=`004EDBDE` / roots=3,277 / entries=35,222 / funcs=10,980）。
> 输入：`.tmp/aot-gpr-ssa/baseline-static.md`（静态 / IR / 边级，下称 **S**）与 `baseline-dynamic.md`（动态，下称 **D**）；
> 门槛的量级依据只取 `.tmp/aot-gpr-ssa/stage1-design.md` §0 / §3（下称 **G**），不取它的设计建议。
> ⛔ **以下都是读数，不是断言。** 每个数字都追到一条可重跑的命令（§6）；标 `[模型]` 的是"按该判据过滤会少发多少"，
> **不是已实现收益**。`.tmp/` 是 gitignored 临时区：脚本 / 日志 / 冻结二进制都不是入库件。

> ★ 本文引用的分析脚本在 `apps/emulator-lift/tools/analysis/*.mjs`（`ir_census.mjs` / `region_census.mjs`；跑法见 apps/emulator-lift/tools/analysis/README.md）。
> 2026-12-01 那批 python 一次性脚本的归档已于 2026-12-02 移除；下文出现的 `.tmp/…` 是当时的工作路径（已不存在）。
> ⚠ `native_census.py`（native 尺寸那几行读数）**没有移植**，归档移除后不可重跑 ⇒ 那些读数是 **2026-12-01 / mac arm64** 的历史记录。

## 1. 需求单原前提的订正（最重要的一节）

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。

需求单正文的三个静态前提，在本轮的生成物上**都不可复现**：

| 量 | 需求单正文 | 本机实测 / 模型（S §1 / §5） | 判定 |
|---|---:|---:|---|
| `%st` store | 296,036 | **188,029** | 不可复现（−36.5%） |
| `%st` load | 262,302 | **174,378** | 不可复现（−33.5%） |
| "全局 live_in 死 store" | 25,425（183,063 的 13.9%） | **[模型]** 2,382（保守）/ 3,166（精确） | 不可复现（差约 10.7×） |

> 原单 13.9% 的分母是 183,063（S §7 对账行）；25,425/188,029 会算成 13.5%。两个百分比都不采用 —— 分子本身复现不出来。
> S 试了三种口径（`%st` 别名 + `align 4` / 全部 i32 访存 / 名字冲突的 alias 表），**没有一种命中 296,036**；
> 最接近的"全部 i32 访存"是 304,102 / 270,154（差 2.6% / 2.9%）⇒ 它是生成期计数器或错口径，不是今天的 `.ll`（S §7.1）。

模型侧另有三个同量级读数，全部标 `[模型]`；`ir_census.out` 的 `kill_save` / `live_save` / `live_save_precise` 就是它们（S §5.2 的 grep）：

- entry-kill **2,485**（排除目标 = entry EA 后 **2,368**）；
- 全局 live_in 保守 **2,382** / 精确 use-def **3,166**；
- prior 自己的 `ir_regcache2.py` 在同一份 `gen/` 上给 **2,674**（1.46%）—— 不是 25,425（`python3 .tmp/aot-412290/ir_regcache2.py | grep -A2 'method B'` → `saved stores 2674`）。

⇒ 订正后的量级（分母 = 实测 188,029）：

- 阶段 1（entry-kill / selective flush 一族）的**静态上界 ≈ 1.3%–1.7% 的 `%st` store**（保守 2,382 = 1.27% / 精确 3,166 = 1.68%），**不是 13.9%**；
- **native 天花板 ≈ 0.05% `__text`** `[模型]`（2,382 × 4 B = 9,528 B / 14,251,240 B = 0.067%；按 1,700 条算 6,800 B = 0.048%）。

### 1.1 这改变了什么

1. **阶段 1 不能以"墙钟变快"为 Gate。** 1.3% 的 `%st` store / 0.05% 的 `__text` 都在本机 <5% 的墙钟分辨力之下
   （`AGENTS.md` §12.6；D §5 的同标签墙钟极差 4.6–14.4% 还更大）⇒ 拿墙钟当通过条件必然假绿或假红；能付得起的分辨力只有**静态条数**与 **native `__text`** 这两个面，墙钟只能"只记录、不作通过条件"。
2. **上一单 `REQ-01M8QZ0…` 的 0.7% 是分母错，不是收益错。** 实测删除 **2,117** 条（S §7 对账行），
   除以正确的 188,029 = **1.13%**；0.7% 来自错分母。⇒ "远低于 10%"的结论**不变**，变的只是"低到多少"。
3. **25,425 不能当已实现收益，也不能进 Gate。** 只有去掉 `ret` 出口 ALL 才能把模型抬到 12,249（6.5%），而那与"`%st` 是寄存器唯一通道"的 ABI 契约矛盾；按 jcc 两臂拆 flush 的上界 8,780 / 11,086 要复制 flush 点才拿得到（S §5.2）。
4. **量级没有小到无关：** 阶段 2 的 load 侧上界是 **29,730 条 = 17.0% 的 174,378** `[模型]`（G §3.3，prior `ir_regcache2.py` 的 A 模型）⇒ 两个阶段的可测面不对称：store 侧 1.3%，load 侧 17.0%。

## 2. 静态 / IR 基线

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。
> 口径定义：`.ll` 里没有 `ptr %st` 字面量，访问都经 `%t = getelementptr i8, ptr %st, i64 <off>` 的别名（`off = 4*slot`，slot 0..8 = eax ecx edx ebx esp ebp esi edi eflags）；`ptr %mem` 的访存是 `align 1`，不计。

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
node apps/emulator-lift/tools/analysis/ir_census.mjs   # 摘要 → stdout；明细 → summary.json / components.json / edges-*.csv
```

| 量 | 读数 |
|---|---:|
| `lift_cc_*` 函数 | 10,980 |
| `bb_` 标签（含 360 个 `bb_exit_*`） | 74,862 |
| 其中纯 guest `bb_<EA>:` | 74,502 |
| 全部块标签（含 entry / bad / s7_* / x87p_* …） | 141,997 |
| switch case（= 全局入口 EA，去重） | 35,222 |
| **`%st` store** | **188,029** |
| **`%st` load** | **174,378** |
| 合计访问 | 362,407 |

逐 slot 的最大项是 **esp**（store 66,650 / load 39,282），其次 store 侧 eax 27,244、ecx 26,964；
完整 9×2 表见 S §1。最小可核对：`store i32 …, ptr %tN, align 4` 恰好 188,029 条（S §1 的 grep 行）。

**按出口分类**（每条 `%st` store 归属到它之后第一个 sink：宿主调用或块终结符；`br i1` 一次 flush 服务两臂，按 store 计一次）：

| 出口类别 | store | 占 188,029 |
|---|---:|---:|
| 内部 `br` → 目标**非** case | 18,431 | 9.80% |
| 内部 `br` → 目标**是** case（组件入口） | 166 | 0.09% |
| `br i1`（jcc），两臂都非 case | 36,006 | 19.15% |
| `br i1`（jcc），至少一臂是 case | 4,279 | 2.28% |
| `ret i32 <常量>`（派发出口） | 57,215 | 30.43% |
| `ret i32 %t`（trampoline 出口） | 32,827 | 17.46% |
| 宿主调用前（`flushRegs`） | 39,103 | 20.80% |
| 无终结符（`no_term`） | 2 | 0.00% |

- 内部直连边上的出口 store 合计 **58,882**；宿主调用前的 39,103 再分：`@lift_dyn` 14,661 · `@lift_cc_*` 跨组件直呼 15,778 ·
  shim 导入直呼 7,329 + 9 + 7（import / reg / peek_direct）· intrinsic 1,249 · `@lift_stop` 53 · `@lift_instr_hook` 9 · `@lift_x87_sem` 8。
- `@lift_one` 站点在本生成物里是 **0**（所有指令都已降成真翻译）⇒ 这条路径贡献 0 条 flush，不是漏计（S §2）。

**逐 component**（`边` = 函数内 `br`/`br i1` target 数；入口 load 两档口径 L1 = 块首连续 gep+load 前缀，L2 = 首次 store / 宿主调用前的全部 load）：

| component | part | switch case | 块数 | IR store | IR load | 边 | 块出口 store | 入口 load L1/L2 | native 指令 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `lift_cc_4122E0` | 0 | 140 | 568 | 631 | 721 | 671 | 303 | 374 / 672 | **7,057** |
| `lift_cc_42C5E0` | 0 | 1 | 5 | 5 | 4 | 2 | 0 | 2 / 4 | 36 |
| `lift_cc_42C605` | 0 | 1 | 5 | 4 | 3 | 2 | 0 | 1 / 3 | 23 |
| `lift_cc_42C610` | 0 | 1 | 3 | 5 | 5 | 0 | 5 | 2 / 5 | 51 |
| `lift_cc_42C61C` | 0 | 1 | 3 | 4 | 1 | 0 | 4 | 1 / 1 | 19 |
| `lift_cc_401080` | 0 | 2 | 6 | 11 | 8 | 3 | 6 | 3 / 8 | 103 |
| `lift_cc_48B4FC` | 3 | 1 | 5 | 3 | 4 | 2 | 3 | 1 / 4 | 38 |

- `42C5E0` 家族 = 根 EA ∈ `[0x42C5E0, 0x42C620)` 的 4 个 component（直线 `0042C5E0–0042C61E` 的 resume 提升成独立 component）。家族内部形状**不均匀**：`42C5E0`/`42C605` 的块出口 store = **0**（5/4 条 store 全在宿主调用前）；`42C610`/`42C61C` 没有内部边，但有 5/4 条 `ret` 出口 store ⇒ **对这个家族，边界成本不在"块出口 store"，而在"宿主调用前写回"**（S §3）。

**边级**（长表只留路径；列 = `src,dst,src_exit_stores,dst_entry_loads,dst_case,dst_preds,dst_is_global_entry,src_exit_slots`）：
`4122E0` 有 671 条内部边（**226** 条源出口 store > 0，114 条目标 case）→ `.tmp/aot-gpr-ssa/edges-4122E0.csv`；
`401080` 3 条（0 / 1）· `42C5E0` 2 条（0 / 0）· `42C605` 2 条（0 / 0）· `48B4FC` 2 条（**2** / 0），CSV 同名；
`42C610` / `42C61C` 组件内无 `br` 边 ⇒ **没有 CSV**（不是 0 冒充）。

热点边（4122E0，按源出口 store 再按目标入口 load 排）：`bb_413091→bb_4130B3` 3 个出口 store（slot 1,2,3）/ 2 个入口 load；
`bb_412777→bb_4127F1` 3（slot 0,1,7）/ 1（目标前驱 7）；`bb_412A89→bb_4123F0` 3（slot 0,1,2）/ 1（目标前驱 27）。
`48B4FC` 的两条边（`→ s7_jc_0_hi` / `s7_jc_0_lo`）都是 3 个出口 store（slot 0,3,4）/ 0 个入口 load。

**native**（`out/emulator-lift-aot`；`.obj` 是 LTO bitcode，没有机器码）：

```bash
cd /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/out
/opt/homebrew/opt/llvm/bin/llvm-size -m emulator-lift-aot | grep 'Section __text'
/opt/homebrew/opt/llvm/bin/llvm-objdump -d --no-show-raw-insn emulator-lift-aot > /Users/nekosu/Documents/Projects/amayui-re/.tmp/aot-gpr-ssa/native.txt
node apps/emulator-lift/tools/analysis/ir_census.mjs  # native_census.py 已随归档移除（见文首注）
```

| 量 | 读数 |
|---|---:|
| `__text` 字节 | **14,251,240** |
| 指令行数（总） | **3,571,092** |
| `_lift_cc_*`（10,980 个符号，地址连续段 8,904,648 B） | 2,226,162（62.33%） |
| `ldr/str/ldp/stp [x19, #0..0x20]`（`%st` 基址） | **90,057 条指令 / 106,020 word**（ldr 41,150 · str 32,944 · ldp 5,597×2 · stp 10,366×2） |
| `[x19, #非 0..0x20]`（x19 被复用，不是 `%st`） | 11,299 条（ldr 2,920 / str 2,804 / 字节·半字 5,542 / stur·ldur 33） |

★ **`[x19]` 是下界，不是总数**：10,980 个 `lift_cc_*` 里只有 **2,117 个**有 `mov x19, x0` 入口，其余 **8,863 个**把 `%st` 留在 **x0**（例 `lift_cc_42C5E0` 是 `stp w12, w9, [x0]`，`[x19]` 计数 = 0）。按启发式补到 x0 后约 245,529 word；**精确总数需要寄存器分配数据流，本基线不声称**（S §8）。
⚠ 这个"2,117 个函数"与 §1 的"实测删除 2,117 条 store"**是同数不同物**，不要互相引用。
调用站点：`_lift_tick` IR 74,691 / native **0**（LTO 已整份内联，`llvm-nm` 里没有该符号）；`_lift_dyn` IR 3,540 / native 3,678；
`_lift_note_write` 0 / 0（本形状没开 `--note-write`）。⇒ 本形状不能按 `_lift_tick` 的 native 站点对账（S §6）。

<待核> `stage1-design.md` §3.1 另有一组 `grep` 粗数的 `[x19]` 槽位（str/strb/strh/stur 55,538 + stp 12,307×2 ≈ 80,152 个 store 槽），
与权威普查 `native_census.out` 的 **53,676**（str 32,944 + stp 10,366×2）对不上；分母本身又只是 `[x19]` 下界 ⇒ 本文一组都不用作判据。

## 3. 动态基线

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `exe_sha256=c95b05d5…` · `split8-O2-lto-abi` · 2026-12-01。
> 两条臂**不混表**：T 臂 = `--profile --profile-slow-frames 200 --log-level warn`（计时 + 归因）；
> F 臂 = `--log-level info`、无 `--profile`（指纹 / 收口计数，**墙钟不作读数**）。同窗墙钟 F/T = REIGN +15.3% / +24.1%，
> FELLOW +48.1% / +37.7%（D §1.3）⇒ F 臂的 `present` 多付了 `want_stats` 税（REIGN 287.768 ms 一帧）。

```bash
LOG=.tmp/aot-gpr-ssa/run-card/logs/reign-t-1.log
grep -nE '^=== profile window:' "$LOG"                                  # 每窗的机械判据
awk '/^=== profile window: /{w=$4} /^wall        :/{print w, $0}' "$LOG" # 每窗 wall / iter / insns / frames
grep -aE '^slow-frame: n=' "$LOG" | head -4                             # ④/⑤ 两帧的 insns（硬指纹）
```

**REIGN ④「移動」/ ⑤「放置」· T 臂 N=5**（5 次 run 全部 exit 0）：

| 窗口 | wall ms 中位 [min, max]（极差） | iter 中位（极差） | insns 中位（极差） | frames |
|---|---|---|---|---:|
| ④ move | **606.208** [592.548, 663.686]（11.735%） | 6,840,518（1.239%） | 276,688,453（**1.055%**） | 3 |
| ⑤ place | **542.507** [522.758, 547.777]（4.612%） | 6,941,641（3.066%） | 280,473,364（**2.615%**） | 2 |

**硬指纹 = slow-frame，不是窗口**（N=5，逐 run 的五个数）：

- ④ 移動帧 insns = 280,855,122 / …492 / …426 / …311 / **280,854,827** ⇒ **极差 665 = 0.00024% ✅ 唯一的"同一帧"指纹**；
- ⑤ 放置帧 insns = 313,737,314 / 311,225,252 / 314,241,853 / 313,520,833 / 313,514,180 ⇒ 极差 3,016,601 = **0.96% ⚠ 只作量级**。
- 帧号会漂：④ `n` = 443/447/434/445/441、⑤ `n` = 601/602/592/603/599 ⇒ **用 insns 认帧，不要用帧号**。

★ **窗口级 insns 不是帧指纹，原因可证**：窗口**起界是"轮询拍"不是帧界**。同一份插件里 `profile.begin` 每次落在不同 EA：
`window(move) begin` = `PLANTMENU.BIN@0x230 / 0x24c / 0x274`，`window(place) begin` = `REIGN.BIN@0x1ff4 / 0x1ff8 / 0x2030 / 0x203c`；
窗口夹住的是"某个轮询拍 → 下一次 `COUNTLINK.BIN@0x14bc`（exit）"的**变长区间**。⇒ 窗口 insns 只给 per-run + min/max + 极差，**不复用为可比指纹**。

**FELLOW 6 窗 · T 臂 N=3**（3 次 run 全部 exit 0，每 run 恰好 6 个窗口块）：

- 6 个标签：`s1-to-avaro` / `s1-to-fia` / `s2-to-avaro` / `s2-to-fia` / `s3-to-avaro` / `s3-to-fia`；每窗 `frames=3`。
- wall 中位 317.562–343.407 ms（极差 **9.012%–14.397%**）；iter 中位 3.92–4.00 M（1.702%–3.340%）；insns 中位 433.5–439.2 M，**6 窗极差 0.493%–0.971%**（5/6 > 0.5% ⇒ 按"宁严"口径不称逐位指纹）。
- **方向差是稳定的主读数**：同一次 run 内 →阿瓦罗 恒大于 →菲亚，**9/9 对全正**，差 +2,725,340 … +5,558,419 insns（**0.629%–1.282%**），大于同标签跨跑极差 ⇒ "→阿瓦罗 比 →菲亚 多约 0.6–1.3% 的 guest 指令"这一条可用；单次 run 的绝对 insns 不行。

**F 臂只读计数**（1 次/场景；`stop` 都是 `time-limit` 且 `正常结局`）：

| 场景 | stop @ eip | frames | dispatch total（lifted / shim） | table | arena in_use / peak / surfaces |
|---|---|---:|---|---|---|
| REIGN | `004BBAB0` | 970 | 62,591,965（59,931,443 / 2,660,522） | lookups=hits=59,931,443，**misses=0** | 61,992,536 / 119,683,880 / 38 |
| FELLOW | `00498390` | 5,902 | 173,616,406（143,728,144 / 29,888,262） | lookups=hits=143,728,144，**misses=0** | 76,091,504 / 120,144,696 / 33 |

- F 臂整轮 `insns`（REIGN 2,923,435,854 / FELLOW 6,522,425,172）含 `--time-limit` 之后的 idle ⇒ 只记录、不判等；`iter − dispatch_calls = 3`（每次都是 3）= 合成 EA 泵的续延 / 定时器 / SEH，不是 guest 迭代。
- FELLOW 的"6 次切换全部走完"日志标记**本机读不到**：插件日志有 100 行上限，该 marker 在配额之后（4/4 次 run）。
  替代判据 = `=== profile window:` **恰好 6 条**且 6 个标签齐全 + 每条有 `wall/iter/insns/frames=3` + `stop` 正常结局（D §3.5）。

## 4. 本机能不能做墙钟 A/B

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。
> 采样：`sysctl -n vm.loadavg`（30 s 一次 + 每次 run 前各一次，17:06:34 → 17:34:06，共 **56** 个）· `iostat -c 2`（17:07 与 17:25）· `pgrep -fl`。

| 分位 | 1m | 5m | 15m |
|---|---:|---:|---:|
| min | **3.86** | 5.50 | 6.93 |
| median | **6.50** | 7.25 | 8.63 |
| max | **24.27** | 11.81 | 10.65 |

- **`1m ≤ 3` 的采样 = 0 / 56** ⇒ 负载门从头到尾一次也没过；15m 在 17:06–17:19 一直 10.3–10.6（平，不衰减）⇒ 常驻负载，不是构建尾巴。而且会突然尖峰：末次 run 之后 17:32:36–17:34:06 的 1m = 22.45 / 24.27 / 18.26 / 13.69（没污染本轮读数，但证明 30 s 能抬 3–4 倍）。
- 来源（只读 `pgrep -fl`）：用户桌面的企业微信 debug/bazel 产物（多个 node）、两个 `clangd`、NoMachine。**没有本仓的构建 / ctest**。
- `iostat -c 2` 两次：`us 29 / sy 14 / id 57` 与 `us 16 / sy 8 / id 76` ⇒ CPU 只有 **24–43% 忙**，idle 57–76%；同屏 `disk0` tps 583–1430 ⇒ loadavg 的高位主要来自不可中断 I/O 线程，不是 12 核被吃满。

**结论：不能做"绝对 ms"的 A/B**（跨日期 / 跨机 / 跨 load 带一律不可比，本机分辨不了 <5%）。
**只能做"同 load 带内的背靠背配对差"**，每对先满足：① 同一 `exe_sha256`；② 同一插件 sha；③ 同一窗口标签；
④ **`slow-frame ④ insns` 逐次 ≤0.01%**（本轮 0.00024% 达标）—— 这是"这一对夹住了同一帧"的唯一证据；⑤ 同一 `--log-level` / `--profile` 档。报**配对差的中位数与符号**，不报两组的绝对中位数之差；差异 <5% 一律判"分辨不了"，要判 5% 级方向至少 5 对 + 5/5 同向。

## 5. 不可得清单

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。⛔ 不用 0 冒充。

| # | 量 | 结论 | 替代口径 |
|---|---|---|---|
| 1 | **cycles / IPC / host retired instructions** | **不可得**：`which perf` 无（exit 1）；`xcrun xctrace list templates` 当场 SIGABRT（`com.apple.dt.InstrumentsCLI/path_manager`，`Operation not permitted`）；`powermetrics -n 1` 要 root；`sysctl -n machdep.tsc.frequency` = `unknown oid` ⇒ arm64 无 TSC（`LIFT_AOT_HAS_TSC` 只在 x86 定义） | 静态指令数（`llvm-size` / `llvm-objdump`）+ 墙钟配对差；`sample(1)` 只给栈样本（热点归因），不进判据 |
| 2 | **block transitions（每块执行次数）** | **没有现成计数器**：`iter` 是派发循环顶部每迭代 `++`（`src/aot/aot_run.cpp`），是 **dispatcher round-trip**，不是 component 内 `br` 的基本块转移数；`dispatch-top` 的"样本"是 1/4096 采样命中 | 静态 `br` 图（S §4）+ 动态采样**估计**（⛔ 不当精确数）；要精确数只能补运行期计数器 |
| 3 | **GPR flush store / reload load 的动态次数** | **不可得**：flush / reload 计数器的 5 个候选名在 `src/aot src/runtime` **零命中**（命令见表后）；`flushRegs()` 只发 store，无计数器；`lift_note_write` 是 guest 内存写 / SMC，不是 GPR | 静态 IR 计数（188,029 / 174,378，§2）+ 动态 `slow-frame ④` insns 指纹（§3） |
| 4 | **AOT 臂的 `instr :` 行 / M-02 原样标签** | **不存在**：10 份日志里 `grep -c '^instr     :'` = **0**；`raster` / `present` / `services` 只在 `--log-level info` 打（T 臂 `raster` = 0 行）；`AOT 形状` 行也只在 info 档 | 按 M-02 的字段顺序**手拼**标签（D §0），并逐位抄 `shape` / pin / exe sha |
| 5 | **`stop @ eip` 作跨跑指纹** | **`--time-limit` 下不成立**：本轮 10/10 次互不相同，FELLOW 里还出现过合成 EA `7FFE0848` | 只判 `reason` + `正常结局`；要固定 EA 用 `--max-frames` / `--max-insns` / `--until`，但那是另一条口径、必须整批统一 |

```bash
grep -rn 'flush_count\|flushCount\|reload_count\|reloadCount\|gpr_flush' src/aot src/runtime   # 零命中
```

## 6. 怎么查 / 怎么改

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。

```bash
# ① 构建（不进 ctest 也能做静态普查；本基线那次是 261 步、`ninja -n` = no work）
cd apps/emulator-lift
cmake --build --preset macos-arm64
cmake --build --preset macos-arm64 && ctest --test-dir out          # S 里同一条带 --output-on-failure

# ② 静态 / IR 普查（≈20 s：IR 扫描 5 s + objdump 8 s + native 解析 4 s）
cd /Users/nekosu/Documents/Projects/amayui-re
node apps/emulator-lift/tools/analysis/ir_census.mjs
( cd apps/emulator-lift/out && /opt/homebrew/opt/llvm/bin/llvm-objdump -d --no-show-raw-insn emulator-lift-aot > /Users/nekosu/Documents/Projects/amayui-re/.tmp/aot-gpr-ssa/native.txt )
node apps/emulator-lift/tools/analysis/ir_census.mjs  # native_census.py 已随归档移除（见文首注）

# ③ 动态：命令与抓数脚本全在 D §8（run-reign-t.sh / run-fellow-t.sh / collect.py），本文件不复述
```

**改了什么 ⇒ 要重跑哪条**：

| 改了什么 | 必须重跑 |
|---|---|
| 发射器（`flushRegs` / live_in / 边界口径）⇒ `.ll` 变了 | `ir_census.py`（全量 / 分桶 / 两个模型）；`native_census.py` 要**先重建**再跑 |
| 构建形状（split / `-O2` / LTO / ABI 属性） | 全量 §2（`.ll` + native）+ §3（墙钟与指纹）；`exe_sha256` 也会变，头注要换 |
| shim / 宿主调用 / 派发路径 | D 的 REIGN + FELLOW 两场景（窗口读数 + F 臂收口计数） |
| `--profile` / 慢帧 / Present / 日志档 | 只重跑 D 的 T / F 两臂；⛔ 不要用 F 臂墙钟 |
| 插件或场景脚本 | D 的 T 臂 + ④ 硬指纹；`exe_sha256` 与插件 sha 都要重记 |
| 只改注释 / 文档 | 不重跑；读数带日期即可 |

> ⚠ `.tmp/aot-gpr-ssa/` 不是入库件：脚本随会话消失后，§2 就只能按 S 里贴的 grep / awk 行重跑（口径已在 §2 写死）。

## 7. 派发构成与 S7 传染（2026-12-01，静态站点）

> 口径同 §2（`663ac67` / split8）。复现：`.tmp/aot-gpr-ssa/s7/run-gen.sh`（去掉 `--quiet`、out-dir 改向 `.tmp`）+ `parse_ir.py` + `join.py`。

回派发器出口 **22,207** = `ret` 4,762 + `call` 16,049 + `jmp` 1,396。按**持有出口的单元**归因：

| 类别 | 出口数 | 占比 |
|---|---:|---:|
| 自身能过 S7 判据、只因**调用图传染**降级 | **14,697** | **66.2%** |
| 自身判据不过（间接 call 703 / 动态返回 696 / 可变长栈 33 / 写返回槽 15 个单元） | 4,647 | 20.9% |
| 单元可结构化、但静态目标不可结构化 | 2,863 | 12.9% |

传染结构：2,184 个传染单元里 **1,419（65%）的传染源自己也是被传染的**、最长链 **8 层**；
单个 `004BEDC0`（对象头 → vtable → `call eax`，C++ 虚调用基建）沿链毒化 **240** 个单元。
热泵 `004BBAB0` 经 `004B60C0` 被传染；`00412290`（主循环）可结构化，只有 2 call + 1 jmp 派发。
`[模型]` 只解除传染 = 14,788 个出口（66.6%）变宿主 `call`。

## 8. call / ret 边界的物化上限（阶段 1b 的排期依据）

> 复现：原 `entry-livein/analyze.py`（当时 exit 0，~8 s）+ 报告 `entry-livein.md`。
> ⚠ 该脚本**没有移植**、归档已移除 ⇒ 本节读数是 **2026-12-01 / mac arm64** 的历史记录，不可直接重跑；要复核就按同口径新写。

- 16,049 个回派发器 call 站点（判据 = 完整 push 序列 + push 立即数 ∈ case 集，与 S7 头逐位相同）今天写 **52,959** 条 GPR store
  （在 `ret i32 <const>` 的 57,215 桶里，占 95.6%）。其中 **esp 29,001（54.8%）**——跨任何派发边界都必须物化。
- **真实读分析** `dirty ∩ (callee_live_in ∪ resume_live_in)` 只省 **3,200 条 = 全部 `%st` store 的 1.70%**（动态 `ret` 也算 ALL ⇒ 1,820）。
- **ABI 直觉版**（"标准函数入口不读 eax/ecx/edx"）能省 14,023 条，但差值 **70.3% 是 ecx**：
  `.lst` 里 **2,910 个 `__thiscall`**（`this` 在 ecx），直接用会**静默把 `this` 换成旧值**。
- 入口 `live_in` 分布（10,980 个单元根）：只显式读 `{esp}` 的 **1,182（10.8%）**；IDA 认得出的真函数起点里 **114 / 3,774（3.0%）**
  （标准序言第一行就读 `ebp`、随后 `push` callee-saved）。真入口读 `eax` 106（2.8%）、`edx` 45（1.2%）、**`ecx` 2,823（74.8%）**。
  ⇒ 「回派发器进入真函数入口」只对 **34.4%** 的入口成立（10,980 个根里 3,774 是 `proc near` 起点、4,730 是中段入口、2,476 在 IDA 折叠块）。
- `ret i32 %t` 侧 31,174 条 GPR store：即便按"该函数所有静态调用者的 resume 之并"算，上限也只有 **2,719（8.7%）**，
  且返回目标运行期决定、`s7_esc` 可透传任意 EA ⇒ **不可直接用**。

⇒ 结论：**做**阶段 1b，但只做安全子集——公式 `dirty ∩ (live_in(callee 入口) ∪ live_in(resume))`，
`live_in` 一律从目标块自己的代码算（⛔ 不用 ABI 假设，ABI 版会破坏 `this`）；`lift_dyn` / shim / `ret i32 %t`
/ 间接控制流 / `lift_one` 仍 ALL。模型上界 3,200 条（1.70%）；`ret` 侧（上限 2,719）目标运行期决定，暂不做。

## 9. 与其它文档的关系

> 口径：Darwin 25.3 arm64 · macos-arm64/RelWithDebInfo · `663ac67` · `split8-O2-lto-abi` · 2026-12-01。只给指针，不复述。

- `measurement.md`（M-01 / M-02）：墙钟"同口径才可比"、仪器三位标签与 N=5 中位数 —— §3 的 T/F 两臂与手拼标签照它。
- `aot-lto-evaluation.md`：native 侧口径（`__text` / 站点 / `[x19]` 怎么数，以及 LTO 在本形状已内联掉什么）—— §2 的 native 读数与它同源。
- `aot-alloca-evaluation.md`：同类量级的先例 —— `%st` 通道改造的 native 收益在 1% 量级，且抽样会给出假象；用来读 §1 的 0.05% 天花板。
- `aot-region-ssa-design.md`：**region 内 SSA 第一级的实施契约**（判据 / 快照形状 / 守卫 / Gate / 未做）—— "怎么做"看它，"测到过什么"看本文。

## 10. region A 落地后的读数（2026-12-01）

> 口径同 §2（`split8-O2-lto-abi` / mac arm64）。`--gpr-ssa`（2026-12-04 起 CMake 默认 ON；CLI 裸跑仍缺省
> false；做基线用 `-DLIFT_AOT_GPR_SSA=OFF -DLIFT_AOT_GPR_SSA_JOIN=OFF`，JOIN 硬依赖 SSA）；实施契约见
> `docs/03-emulator/aot-region-ssa-design.md`。
> 复现：`cmake --preset macos-arm64 -DLIFT_AOT_GPR_SSA=ON && cmake --build --preset macos-arm64`，再用
> `ir_census.py` / `native_census.py` 数；OFF 档跑同两条。**同一源码快照**的 ON/OFF 二进制各存一份再比。

| 量 | OFF | ON | 差 |
|---|---:|---:|---:|
| `%st` load | 174,378 | **146,459** | **−27,919（−16.01%）** |
| `%st` store | 188,029 | **188,029** | **0** |
| `__text` | 14,782,572 | 14,715,920 | −66,652（−0.451%） |
| lift 指令 | 2,358,984 | 2,342,321 | −16,663（−0.706%） |
| lift `[x19]` load 槽 | 96,560 | 87,120 | −9,440（−9.78%） |
| lift `[x19]` store 槽 | 98,333 | 98,513 | +180（分配副作用，仅记读数） |

2×2（两开关正交）：S0A0 `174,378/188,029` · S0A1 `146,459/188,029` · S1A0 `174,378/184,018` · S1A1 `146,459/184,018`
（前数 = load，后数 = store；S=阶段 1 `--gpr-live-flush`，A=region A）。`S1A1` 与 `S0A1` 摘掉 `%st` store 行后
10,980 个函数逐字节相同。

语义指纹：REIGN `move`/`place` 窗 `insns` 极差 0.000097% / 0.000030%，slow-frame ④ **0.000091%**；
FELLOW 6 窗 **0.00133–0.00137%**；六项（`exit`/`frames`/`stop`/`arena`/`table misses`）逐位同。
⛔ 总 run `insns` 有 0.06–0.32% 抖动（§12.6 不作判据，只有窗口/慢帧是）。

**为什么只省 load**：`flushFree(P)` 要求 Q 单前驱 ⇒ 39,461 个唯一后继块里 62.6% 的唯一后继是派发入口、
34.8% 是 join（都是语义必需 deny）⇒ 只剩 48 块 / 49 条 store。store 侧收益归 join/phi（B 级，未做）。
