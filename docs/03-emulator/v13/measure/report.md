# D-ABI（全闭包 ON）测量报告 · macOS arm64

> 代理 `dabi-measure` · 2026-12-14（本机 +08:00）· 仓 `/Users/nekosu/Documents/Projects/amayui-re`
> 单工作树 `main` · HEAD `33cdf2f55a76013f7a565156dbe643fd32325bce` · 构建树 `apps/emulator-lift/out`（唯一）
> 开工 / 收工：`git status --porcelain` 空、`node tools/experience.mjs status` = **INACTIVE**。

**一句话**：OFF / ON 两只 **split=1** 二进制都绿，boot-240 指纹逐项相同；ON 的 `d2d-calls > 0` 证明 D→D 直接调用确实被走到；A/B 墙钟差 ≈ +3%（ON 稍慢）但仍在 <5% 分辨率以内、正负不一致 ⇒ **没有可分辨的收益**；M5 SAVE10 = `sync-call=42 ok=42 stop=0`。gate 的实际字节代价远小于任务书里的 +16–20% 估计（全量回滚 `9edc7aef` 省 2.19% `.ll` / 5.57% `.o` / 1.94% `dylib`），但它把 boot-240 的 dispatch / table lookups 计数压低一个数量级以上（这是结构读数，不是墙钟结论）。

---

## 读数总表

两只二进制都是 `single-O2-lto-abi`、`LIFT_AOT_SPLIT=1`。OFF 档按要求不给 roots、DABI 为空、`SKIP=OFF`；ON 档 `--roots prefix-3376.txt`、`SKIP=ON`（默认）。

| 读数 | OFF（split=1） | ON（split=1，HEAD gate） | 备注 |
|---|---|---|---|
| roots / skip | 无 / OFF | `prefix-3376.txt`（3,376 个 EA）/ ON | |
| configure / build | 3 s / **78 s**（A/B 用重建：3 s / 81 s） | 3 s / **116 s** | `iterate.sh` 记的 `configure_seconds` / `build_seconds` |
| `out/aot/lift_aot.ll` | **139,590,820 B** | **189,558,913 B** | ON 比 OFF +35.80% |
| `out/aot/lift_aot.obj` | **30,967,376 B** | **42,261,440 B** | 单份 split=1 对象；ON +36.47% |
| `out/libamayui-core.dylib` | **23,247,832 B** | **27,040,728 B** | ON +16.32% |
| `specialized` / `skipped` / `of` | n/a | **2,635 / 741 / 3,376** | 生成器 `proto-dabi: specialized=…` |
| `shape` | single-O2-lto-abi | single-O2-lto-abi | 两档同形状 |
| `oracle` / `verdict` | green / ok | green / ok | 三态 oracle |
| `run_exit` | 0 | 0 | |
| `stop` | `stopped @ eip=00498AE4（正常结局） — max-frames（…Present）` | 同左 | 逐字相同 |
| `frames` | 240 | 240 | |
| `arena in_use/peak/surfaces` | 108595152 / 108595152 / 21 | 108595152 / 108595152 / 21 | 逐项相同 |
| `table entries/lookups/hits/misses` | 35345 / 2,225,449 / 2,225,449 / **0** | 35345 / 3,899,901 / 3,899,901 / **0** | 代表跑 `off-correctness` / `dabi-on`；misses 两边恒 0 |
| `insns` | 697,436,603 | 698,075,807 | ⛔ 不作判据（~0.2% 抖动） |
| `proto-dabi:` 统计行 | 无（OFF 不发射） | `dispatches=2209466 … d2d-calls=141698 d2d-ok=112599 … shim-bytes=313200 … shim-shell=3915 …` | ON 才有；完整行见日志 |

> OFF 的 `.ll` / `.obj` / dylib 尺寸在两次 OFF split=1 构建（首建 + A/B 重建）间一致；A/B 用的是保留的那份 OFF 副本（见 `## A/B`）。
> `heap_blocks` 两边都是 6665（不在指纹里）。`table entries=35345` 两边相同；`lookups` 差异见 `## 结构计数`。

---

## A/B

### 方法

- 两只二进制：`out/` 先构建 ON 并复制成 `.tmp/measure/bin-on/`；再重建 OFF split=1 并复制成 `.tmp/measure/bin-off/`。两份副本都只把 `amayui-cli` 的加载路径从 `@rpath/...` 改成 `@loader_path/libamayui-core.dylib`（`install_name_tool`，代码字节未改；dylib 原样复制）。两边用**完全相同的方式**处理，cwd 都是 `apps/emulator-lift`。
- 每跑**全新 appdata**；同一命令行：`--game-dir ../../links/install --appdata <fresh> --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info`；两边都设 `LIFT_PROTO_DABI_STATS=1`。
- 交错跑 10 对，奇偶对交换先后次序；墙钟用 `time.monotonic()`（`run_one.py`），不是 `date +%s` 的整秒。

### 逐对读数

| pair | 次序 | OFF (s) | ON (s) | OFF−ON (s) |
|---|---|---|---|---|
| 1 | OFF→ON | 3.907 | 3.185 | +0.722 |
| 2 | ON→OFF | 2.447 | 2.502 | −0.055 |
| 3 | OFF→ON | 2.729 | 2.522 | +0.207 |
| 4 | ON→OFF | 2.400 | 2.535 | −0.135 |
| 5 | OFF→ON | 2.465 | 2.462 | +0.003 |
| 6 | ON→OFF | 2.549 | 2.557 | −0.008 |
| 7 | OFF→ON | 2.429 | 2.796 | −0.367 |
| 8 | ON→OFF | 2.548 | 2.443 | +0.105 |
| 9 | OFF→ON | 2.393 | 2.490 | −0.097 |
| 10 | ON→OFF | 2.436 | 2.543 | −0.107 |

- OFF 中位数 **2.456 s**；ON 中位数 **2.5285 s**。
- 中位数差（OFF−ON）≈ **−0.073 s** ⇒ ON 慢约 **2.95%**（占 OFF 中位数）。
- 逐对差值中位数 **−0.031 s** ⇒ ON 慢约 **1.28%**；10 对中 4 对 OFF 慢、6 对 ON 慢，**方向不一致**。
- 首对是冷启动（3.907 / 3.185）；只看 2–10 对：OFF 中位数 2.447 s，ON 中位数 2.522 s，逐对中位数差 −0.055 s。
- 不含首对冷启动的单只跑次跨度约 2.39–2.80 s（最高/最低约 1.17×）；首对离群已如实保留。
- **结论：没有超出本机 <5% 分辨率的差异，也没有一致的方向 ⇒ 本组 A/B 不能证明 D-ABI 有墙钟收益（观测到的 +3% 反而略偏慢，但同样不可分辨）。**
- 10 对共 20 跑 + `off-correctness` / `dabi-on` 的指纹全部相同：`exit=0`、`stop @ 00498AE4`、`frames=240`、arena `108595152/108595152/21`、`misses=0`。

---

## 结构计数

10 对有效跑的中位数（括号内为本组 min–max；全部来自 `.tmp/measure/ab{off,on}-*.log`）：

| 计数 | OFF（无 D-ABI 统计行） | ON |
|---|---|---|
| `table entries` | 35,345（恒定） | 35,345（恒定） |
| `table lookups` | **2,225,099.5**（2,224,194–2,228,500） | **3,889,225**（3,887,167–3,898,962） |
| `table misses` | **0** | **0** |
| `insns` | 697,584,700（696,909,914–698,517,438） | 697,732,998.5（697,192,564–698,423,128） |
| `proto-dabi: dispatches` | 无该行 | **2,185,640.5**（2,177,364–2,201,495） |
| `proto-dabi: d2d-calls` | 无该行 | **141,685**（141,678–141,712） |
| `proto-dabi: d2d-ok` | 无该行 | **112,592.5**（112,589–112,606） |
| `proto-dabi: shim-bytes` | 无该行 | **313,200**（恒定） |
| `proto-dabi: shim-shell` | 无该行 | **3,915**（恒定） |
| `proto-dabi: rep-bulk` | 无该行 | 726（恒定） |

- **ON 的 D→D 直接调用在哪里可见**：`proto-dabi:` 行的 `d2d-calls`（D→D 站点进入，中位数 141,685 > 0）与 `d2d-ok`（其中 callee 以 status 0 返回，中位数 112,592.5）。OFF 没有这一行（也不产生这些计数）。
- 按源码口径（`lift_abi.cpp`）：`dispatches` = `lift_proto_host` 进入次数（= host dispatch）；`d2d-calls` = D→D 站点进入；`d2d-ok` = 站点里 status 0 返回；`shim-bytes` / `shim-shell` = ③ 桩页 / `%ShimOut` 薄壳。
- ON 的 `table lookups` 比 OFF 高（约 1.75×），但 `misses` 两边恒 0；这里只给读数，不据此推断原因，也不当性能判据。`insns` 只记录，⛔ 不作判据。

---

## M5 SAVE10

- 构建：ON `split=1` + `--dabi-union 0x004B92F0`（`-DLIFT_AOT_PROTO_DABI=0x004B92F0` 与 `_FILE=prefix-3376.txt` 并存）。
  - `build_exit=0`，configure 3 s / build 118 s。
  - `0x004B92F0` 本身已在 `prefix-3376.txt` 里（在排序前缀范围内），所以 `specialized` 仍为 `2635 skipped=741 of 3376`，`dabi_union=0x004B92F0` 已写入结果；并集没有新增根。
- 运行前 appdata：`tools/clean-appdata.sh <appdata>` 建立嵌套 `Local/Eushully/天結いキャッスルマイスター/SAVE/` 并复制 `saves/` 的 `SAVE*.DAT` / `SAVE*.STH` / `SAVE.DAT` / `RT.DAT`。已核对 `SAVE.DAT`、`SAVE10.DAT`、`SAVE10.STH` 都在该目录。
- 命令（与已登记配方同一形状，`--time-limit 120`，带路由插件）：
  `./out/amayui-cli --game-dir ../../links/install --appdata <fresh> --present headless --skip-logo --audio off --time-limit 120 --log-level info --plugin scripts/plugins/routes/scenario-save10-field.ts`，环境 `LIFT_PROTO_DABI_STATS=1`。
- 读数（`.tmp/measure/save10-m5.log`）：

| 字段 | 读数 |
|---|---|
| exit / wall | **0** / 12.185 s |
| stop | **`plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`** |
| `sync-call / -ok / -stop` | **`42 / 42 / 0`** ✅ |
| `synthetic` 续延 | **69** |
| `frames` | 570（本跑 `--max-frames=0`，不作 boot-240 指纹） |
| `arena` | `in_use=95741880 peak=120144696 surfaces=258 heap_blocks=9228`（读档轨迹，⛔ 不比 boot-240） |
| `table` | `entries=35345 lookups=16469277 hits=16469277 misses=0` |
| 其它 stats | `dispatches=6878015` · `d2d-calls=264294 d2d-ok=207707` · `shim-bytes=696080 shim-shell=8673` · `shim-shell-esp-bad=0` |
| 插件进度 | TITLE → load-save slot 10 → FIELD.BIN → 点 `(540,450)` → 8 s 后仍存活 → `scenario-save10: survived` |

⇒ 期望的 `sync-call=42 ok=42 stop=0` 达成，停点为正常 `plugin-exit`。SAVE10 只作指纹，不作 A/B。

---

## gate 代价

### 三个变体

| 变体 | 内容 | `.ll` | `lift_aot.obj` | `libamayui-core.dylib` | boot-240 |
|---|---|---|---|---|---|
| **A = HEAD gate** | 当前 `33cdf2f5`（`uCallCallee` 改道 + 自检；闭包里每个 D 分量都发旧 ABI 体） | **189,558,913 B** | **42,261,440 B** | **27,040,728 B** | green |
| **B = 按任务书关 uCallCallee** | 只把 `uCallCallee` 的改道条件与 fail 自检条件置 `false`（旧 ABI 体仍按 HEAD 发） | **189,549,957 B** | **42,718,640 B** | **27,618,728 B** | green |
| **C = 补充：全量回滚 `9edc7aef` 的发射面** | B + 把 `has_old_body_` / `emitBodies` 条件退回 `entries.size() > 1`（C 的 `.ll` 只剩 460 个 `@lift_old_` define） | **185,494,172 B** | **40,031,568 B** | **26,527,160 B** | green |

三只变体的 boot-240 指纹都相同：`exit=0`、`stop_ea=00498AE4`、`frames=240`、arena `108595152/108595152/21`、`misses=0`。
（B 的 build 140 s、C 的 build 126 s；A 的 build 116 s。均为 split=1。）

### 字节差

| 对比 | `.ll` | `lift_aot.obj` | `libamayui-core.dylib` |
|---|---|---|---|
| A − B（只关 uCallCallee） | **+8,956 B（+0.0047%）** | **−457,200 B（−1.07%）** | **−578,000 B（−2.09%）** |
| A − C（相对全量回滚 gate 提交） | **+4,064,741 B（+2.19%）** | **+2,229,872 B（+5.57%）** | **+513,568 B（+1.94%）** |

> ⚠ **任务书里“gate `.ll` 估计 +16–20%”在本轮没有复现**：按指定的 uCallCallee 消融（B），`.ll` 几乎不变（只差 8,956 B）；把 `9edc7aef` 整个发射面回滚（C）也只有 +2.19% `.ll`。实测代价以这张表为准。

### boot-240 的其它结构读数（同一构建档，带 stats）

| 变体 | `proto-dabi: dispatches` | `d2d-calls` | `d2d-ok` | `table lookups` |
|---|---|---|---|---|
| A（gate） | 2,209,466 | 141,698 | 112,599 | 3,899,901 |
| B（uCallCallee off） | 29,616,085 | 224,184 | 178,088 | 36,947,546 |
| C（全量回滚） | 29,630,318 | 224,194 | 178,093 | 36,948,696 |

### 保留 / 回滚两列（只列数据，不替用户裁决）

| 列 | 代价 | 收益 / 代价的另一面 |
|---|---|---|
| **保留 gate** | 相对 C：`.ll` +2.19%、`.o` +5.57%、`dylib` +1.94%（相对 B：`.ll` 几乎不变，`.o`/`dylib` 反而更小 1–2%）。 | 保留生成期不变量（U in-frame → D root 必须走 U 体，自检防静默落回 D 体）；boot-240 的 `dispatches` 2.21M vs C 29.63M、`table lookups` 3.90M vs 36.95M（结构计数，不是墙钟）。 |
| **回滚 gate** | 失去上面的不变量与自检（生成期保护变弱）。 | 省掉 `.ll` 2.19% / `.o` 5.57% / `dylib` 1.94%（相对 C）；boot-240 仍绿（A/B/C 都绿）⇒ 正确性不再是 gate 的理由；但这组数据**没有**测 gate 的墙钟差。 |

---

## 命令原文

```bash
# 0) 开工
git rev-parse --short HEAD                 # 33cdf2f5
git status --porcelain                     # 空
node tools/experience.mjs status            # INACTIVE

# 1) OFF：先用脚本把 out/ 还原到 OFF split=8，再手工配置成 OFF split=1
bash .tmp/v13-onmac/iterate.sh --restore-off --label dabi-off-prep-restore
cd apps/emulator-lift
cmake --preset macos-arm64 -DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE= \
      -DLIFT_AOT_PROTO_DABI_SKIP=OFF -DLIFT_AOT_SPLIT=1
rm -f out/aot/lift_aot.split.txt out/aot/lift_aot.part*.ll out/aot/lift_aot.part*.obj
cmake --build out                          # 墙钟由外层 date +%s 记：78 s（首建）/ 81 s（A/B 重建）
python3 .tmp/measure/run_one.py --mode boot --label off-correctness --stats

# 2) ON（带 gate）
bash .tmp/v13-onmac/iterate.sh \
  --roots .tmp/v13-onmac/roots/prefix-3376.txt --split 1 --label dabi-on --stats

# 3) 保留两只二进制做 A/B（只改副本的加载路径，不动原产物）
cp apps/emulator-lift/out/amayui-cli .tmp/measure/bin-on/amayui-cli
cp apps/emulator-lift/out/libamayui-core.dylib .tmp/measure/bin-on/libamayui-core.dylib
install_name_tool -change @rpath/libamayui-core.dylib @loader_path/libamayui-core.dylib \
  .tmp/measure/bin-on/amayui-cli
# 重建 OFF split=1 后同样复制并处理成 bin-off/amayui-cli

# A/B：10 对，奇偶对交换次序（示例；两边 --stats 都开）
python3 .tmp/measure/run_one.py --mode boot --label aboff-1 --stats \
  --exe "$PWD/.tmp/measure/bin-off/amayui-cli"
python3 .tmp/measure/run_one.py --mode boot --label abon-1 --stats \
  --exe "$PWD/.tmp/measure/bin-on/amayui-cli"
# …… 共 10 对；奇数对 OFF→ON，偶数对 ON→OFF

# 4) M5：ON split=1 + 并集 0x004B92F0
bash .tmp/v13-onmac/iterate.sh \
  --roots .tmp/v13-onmac/roots/prefix-3376.txt --split 1 \
  --dabi-union 0x004B92F0 --label dabi-on-union
python3 .tmp/measure/run_one.py --mode save10 --label save10-m5 --stats --timeout 240
# run_one.py 内部：
#   bash apps/emulator-lift/tools/clean-appdata.sh <appdata>
#   LIFT_PROTO_DABI_STATS=1 ./out/amayui-cli --game-dir ../../links/install \
#     --appdata <appdata> --present headless --skip-logo --audio off --time-limit 120 \
#     --log-level info --plugin scripts/plugins/routes/scenario-save10-field.ts

# 5) gate 代价：A 已由 dabi-on 构建；B = 临时关 uCallCallee 两处条件
shasum -a 256 apps/emulator-lift/src/gen/lift_gen_emit.cpp
cp apps/emulator-lift/src/gen/lift_gen_emit.cpp .tmp/measure/lift_gen_emit.cpp.orig
#   （编辑：uCallCallee 的 if (!dabi_ && d_root && proto_dabi_closure) → if (false && …)；
#     fail 自检 if (!dabi_ && d_root && name.compare(0,8,"lift_cc_") == 0) → if (false && …)）
bash .tmp/v13-onmac/iterate.sh \
  --roots .tmp/v13-onmac/roots/prefix-3376.txt --split 1 --label dabi-nogate --stats
cp .tmp/measure/lift_gen_emit.cpp.orig apps/emulator-lift/src/gen/lift_gen_emit.cpp
cmp .tmp/measure/lift_gen_emit.cpp.orig apps/emulator-lift/src/gen/lift_gen_emit.cpp

# 6) 补充 C：再把 has_old_body_ / emitBodies 退回 entries.size() > 1（并保留 B 的两处 false）
bash .tmp/v13-onmac/iterate.sh \
  --roots .tmp/v13-onmac/roots/prefix-3376.txt --split 1 \
  --label dabi-nogate-fullrollback --stats
cp .tmp/measure/lift_gen_emit.cpp.orig apps/emulator-lift/src/gen/lift_gen_emit.cpp
cmp .tmp/measure/lift_gen_emit.cpp.orig apps/emulator-lift/src/gen/lift_gen_emit.cpp
shasum -a 256 apps/emulator-lift/src/gen/lift_gen_emit.cpp
# 源文件 sha256 = 0715b45c1f5fcf859ae1dc83b3a22e4ed2e83e8ea336da2ad1d7576f484285b7（与 orig 相同）

# 7) 收工：OFF + SPLIT=8
node tools/experience.mjs status
bash .tmp/v13-onmac/iterate.sh --restore-off --label dabi-off-final
node tools/experience.mjs status
git status --porcelain
grep -E '^LIFT_AOT_(PROTO_DABI|PROTO_DABI_SKIP|SPLIT):' apps/emulator-lift/out/CMakeCache.txt
# 最终 out/ 为 OFF、split=8、DABI 空；再做一次 boot-240 核对：
python3 .tmp/measure/run_one.py --mode boot --label final-off-s8 --stats
```

---

## 诚实边界

1. **<5% 不可分辨**：本机 A/B 的单只跑次跨度约 ±7%，与任务书 §12.6 一致。本组中位数差约 +3%（ON 稍慢），但方向不一致（4/10 对 OFF 慢）⇒ 不能据此说 D-ABI 有收益，也不能据此说它有明确损失。
2. **`insns` 不作判据**：这里只记录，没有用它比较。
3. **一次错误的 A/B 批次已保留在 `.tmp/measure/ab-off-*.log` / `ab-on-*.log`**：那 5 对（10 跑）在还没保留 OFF 二进制时用了同一个 `out/amayui-cli`，两边其实都是 ON（日志里都有 `proto-dabi:` 行）。它们**没有**被当作 A/B 数据使用；有效数据只有 `aboff-*` / `abon-*` 10 对。保留是为了不隐藏原始读数。
4. **A/B 副本只改了加载路径**：`install_name_tool -change @rpath/libamayui-core.dylib @loader_path/libamayui-core.dylib`；`.ll` / `.o` / dylib 本体逐字节未改，OFF/ON 两边处理方式相同。运行仍从 `apps/emulator-lift` cwd 出发，`--game-dir` 与 `--appdata` 语义与脚本一致。
5. **OFF+split=1 不是 `iterate.sh` 的现成档**：按任务书许可的做法，先 `--restore-off`（OFF split=8），再用同一组 OFF flags 手传 `LIFT_AOT_SPLIT=1` configure + build；没有改产品代码或脚本。
6. **gate 变异**：B 只改任务书点名的 `uCallCallee` 两处条件为 `false`；C 是**额外补充**的“全量回滚 `9edc7aef` 发射面”消融。所有变异后源文件都用 `.tmp/measure/lift_gen_emit.cpp.orig` 逐字节还原，`cmp` 通过、sha256 回到 `0715b45c…`、收工 `git status` 空。产品代码终态未改。
7. **`.o` 是 split=1 的单份 `out/aot/lift_aot.obj`**，不是 total link objects；`.ll` 是 split=1 的单份 `lift_aot.ll`。字节比较针对同一形状。
8. **gate 只量了 boot-240**（A/B/C 都绿）；没有在 B/C 上跑 SAVE10，也没有做 gate A/B 的墙钟对比。
9. **并集在本次是冗余的**：`prefix-3376.txt` 已含 `0x004B92F0`，所以 `specialized` 仍为 2635；但 `--dabi-union 0x004B92F0` 确实传入了 configure，并复现了 `sync-call=42/42/0`。
10. **未跑全量 ctest / `pnpm test`**（任务书禁止）；未改需求树 / docs / `out-user/`。
11. **收工状态**：`out/` = OFF + `LIFT_AOT_SPLIT=8`；`LIFT_AOT_PROTO_DABI` 与 `LIFT_AOT_PROTO_DABI_FILE` 均为空，`LIFT_AOT_PROTO_DABI_SKIP=OFF`；HEAD 未变；`git status --porcelain` 空；跑前/跑后 `node tools/experience.mjs status` 都是 INACTIVE；最终 OFF split=8 的 boot-240 复跑仍绿（stop `00498AE4` / 240 帧 / arena / misses=0）。
12. **原始产物**：`.tmp/measure/{aboff,abon}-{1..10}.{log,meta}`、`off-correctness.*`、`save10-m5.*`、`final-off-s8.*`、`off-s1*.build.log`、`*.stdout.txt`；`.tmp/v13-onmac/dabi-{on,on-union,nogate,nogate-fullrollback}-*`。**未删除任何失败 / 离群 / 无效批次的日志。**
