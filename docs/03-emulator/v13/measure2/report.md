# D→U 之后 ON vs OFF 重测 · macOS arm64

> 代理 `measure2` · 2026-12-14（本机 +08:00）· 仓 `/Users/nekosu/Documents/Projects/amayui-re`
> 单工作树 `main` · HEAD `e692bfb3`（docs 提交；产品码 = `8b1723a3` D→U 真调用）· 构建树 `apps/emulator-lift/out`（唯一）
> 开工 / 收工：`git status --porcelain` 空、`node tools/experience.mjs status` = **INACTIVE**、`out/` 已还原为 OFF（split=8，DABI 空 / SKIP=OFF）。

**一句话**：两只 **split=1** 二进制都绿，boot-240 指纹逐项同上一轮基线；ON 的 `table lookups` 中位数 **3,401,693.5**（较上一轮 ON 中位 3,889,225 **−12.54%**），但仍比本轮 OFF 中位 2,243,809.5 **高 51.60%**（差额 1,157,884，较旧差额 1,664,125.5 缩小 30.42%）。A/B 本轮 ON 中位 **3.6630 s** vs OFF **3.9365 s**（中位差口径 ON 快 6.95%，但逐对差中位只快 2.73%、3/10 对反向）；测量期间机器被无关 Xcode/bazel 构建压住（12 核 load average ≈105–136），**绝对值不能与上一轮 ON 2.5285 s 比较**，本轮也不能给出稳定的 >5% 墙钟收益判据。

---

## 读数总表

**列口径**：`OFF（新）` / `ON（新）` = 本轮在 `e692bfb3`（产品码 = `8b1723a3`）重建的两只 split=1 二进制；`ON（旧）` / `OFF（旧）` = 上一轮 `.tmp/measure/report.md` 的读数（HEAD `33cdf2f5`，ON 未含 D→U 真调用）。

> ⚠ 本轮**没有复用** `.tmp/measure/bin-off/`：那份 OFF 建于 D→U 提交之前（dylib 23,247,832 B；本轮同档重建为 23,247,928 B，差 96 B），为“同一产品修订”对比，OFF 与 ON 都在本轮重编。

### 构建与产物

| 读数 | OFF（新） | ON（新） | ON（旧） | OFF（旧） |
|---|---|---|---|---|
| 源码 / HEAD | `e692bfb3` | 同左 | `33cdf2f5` | `33cdf2f5` |
| `shape` | `single-O2-lto-abi` · split=1 | 同左 | 同左 | 同左 |
| roots / skip | 无 / OFF | `prefix-3376.txt`（3,376 个 EA）/ ON | 同左 | 无 / OFF |
| configure / build | 4 s / **95 s** | 3 s / **150 s** | 3 s / **116 s** | 3 s / **78 s**（A/B 重建 81 s） |
| `out/aot/lift_aot.ll` | 139,590,820 B | 191,565,444 B | 189,558,913 B | 139,590,820 B |
| `out/aot/lift_aot.obj` | 30,967,376 B | 43,561,856 B | 42,261,440 B | 30,967,376 B |
| `out/libamayui-core.dylib` | 23,247,928 B | 27,470,232 B | 27,040,728 B | 23,247,832 B |
| `specialized` / `skipped` / `of` | n/a | **2,635 / 741 / 3,376** | 同左 | n/a |
| `stale_artifacts` | n/a | 0 | 0 | n/a |
| `oracle` / `verdict` | n/a（本报告按指纹比对） | green / ok | green / ok | green / ok |

- 本轮 ON 相对本轮 OFF：`.ll` +37.23%、`.obj` +40.67%、dylib +18.16%。
- 本轮 ON 相对上一轮 ON：`.ll` +1.06%、`.obj` +3.08%、dylib +1.59%（D→U 发射面 + 运行期 helper 的字节代价，属于记录，不作性能判据）。
- 本轮 ON 的 IR 静态交叉核对：`ir_d_bodies=2635`、`ir_thunks=2635`、`ir_seam=1`、`ir_parts=1`。
- **独立复现实现代理读数**：实现代理 ON（D→U，单跑）给 `table lookups 3,400,948 / dispatches 2,239,415 / d2d-calls 170,609 / d2d-ok 149,760 / shim-shell 3,929`；本轮 ON 代表跑为 `3,414,981 / 2,251,163 / 170,671 / 149,791 / 3,929`，10 对中位为 `3,401,693.5 / 2,227,211.5 / 170,622 / 149,766.5 / 3,929` ⇒ 在跑间抖动内**一致**。
- 二进制副本（只做了 `install_name_tool -change @rpath/libamayui-core.dylib @loader_path/libamayui-core.dylib`，与上一轮同法）：`.tmp/measure2/bin-off/`、`.tmp/measure2/bin-on/`；`amayui-cli` SHA-256 两边相同（`d7748a01ba81a444b1abd4cda6a34f4f66a8866a395c939e7ee481671a8c108b`），差异只在 dylib。

### 正确性 / 指纹（各档代表跑）

| 读数 | OFF（新） | ON（新） | ON（旧） | OFF（旧） |
|---|---|---|---|---|
| 代表跑 | `off-correctness` | `measure2-on` | `dabi-on` | `off-correctness` |
| `exit` | 0 | 0 | 0 | 0 |
| `stop` | `stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）` | 同左 | 同左 | 同左 |
| `frames` | 240 | 240 | 240 | 240 |
| `arena in_use / peak / surfaces` | 108595152 / 108595152 / 21 | 同左 | 同左 | 同左 |
| `table entries / misses` | 35345 / **0** | 35345 / **0** | 35345 / **0** | 35345 / **0** |
| `table lookups`（代表跑） | 2,238,027 | 3,414,981 | 3,899,901 | 2,225,449 |
| `insns`（代表跑；⛔ 不作判据） | 698,495,022 | 700,595,581 | 698,075,807 | 697,436,603 |
| `proto-dabi:` 统计行 | 无（OFF 不发射） | 见下 | 见下 | 无（OFF 不发射） |

- 指纹（`exit` + `stop EA` + `frames` + arena 三元组 + `table misses`）**逐项与上一轮基线相同**；`heap_blocks=6665` 两边也相同（不在指纹里）。
- ON（新）代表跑 `proto-dabi:`：`dispatches=2251163 d2d-calls=170671 d2d-ok=149791 shim-bytes=314320 shim-shell=3929 rep-bulk=726`。
- ON（旧）代表跑 `proto-dabi:`：`dispatches=2209466 d2d-calls=141698 d2d-ok=112599 shim-bytes=313200 shim-shell=3915 rep-bulk=726`。
- 10 对 A/B 的 20 跑全部：`exit=0`、`frames=240`、`stop=00498AE4`、arena `108595152/108595152/21`、`table misses=0`。

---

## A/B

### 方法

- 两只二进制均为 **split=1**、`single-O2-lto-abi`；OFF = DABI 空 / SKIP=OFF；ON = `--roots prefix-3376.txt` / SKIP=ON。
- 副本只改加载路径（`install_name_tool`），dylib 原样复制；两边同样处理。
- 每跑**全新 appdata**（`.tmp/measure2/appdata-m2-ab{off,on}-N-<pid>`）；cwd 都是 `apps/emulator-lift`；同一命令行 `--game-dir ../../links/install --appdata <fresh> --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info`；两边都设 `LIFT_PROTO_DABI_STATS=1`。
- 交错跑 10 对，**奇数对 OFF→ON、偶数对 ON→OFF**；墙钟用 `time.monotonic()`（`.tmp/measure2/run_one.py`，是上一轮 `run_one.py` 的副本，仅把输出目录改到 `.tmp/measure2/`）；**没有剔除任何一对**。

### 逐对读数

| pair | 次序 | OFF (s) | ON (s) | OFF−ON (s) |
|---|---|---|---|---|
| 1 | OFF→ON | 4.118 | 4.387 | −0.269 |
| 2 | ON→OFF | 3.954 | 4.244 | −0.290 |
| 3 | OFF→ON | 3.459 | 3.701 | −0.242 |
| 4 | ON→OFF | 4.168 | 4.085 | +0.083 |
| 5 | OFF→ON | 3.709 | 3.625 | +0.084 |
| 6 | ON→OFF | 3.948 | 3.430 | +0.518 |
| 7 | OFF→ON | 3.906 | 3.500 | +0.406 |
| 8 | ON→OFF | 3.940 | 3.809 | +0.131 |
| 9 | OFF→ON | 3.933 | 3.607 | +0.326 |
| 10 | ON→OFF | 3.776 | 3.352 | +0.424 |

- OFF 中位数 **3.9365 s**；ON 中位数 **3.6630 s**。
- 中位数差（OFF−ON）**+0.2735 s** ⇒ ON 比 OFF 快约 **6.95%**（占 OFF 中位数）。
- 逐对差值中位数 **+0.1075 s** ⇒ ON 比 OFF 快约 **2.73%**（占 OFF 中位数）。
- 10 对中 **OFF 更慢 7 对、ON 更慢 3 对**；前 3 对 ON 均更慢，第 4–10 对 OFF 均更慢（7/7）。（未按此拆分挑对。）
- 本机 <5% 不可分辨：**中位数口径的 6.95% 名义上越过 5%，逐对差中位口径的 2.73% 没越过，且方向有 3/10 反向** ⇒ 综合判据不足，不能把本轮写成“ON 有 >5% 的可分辨收益”。

### 与上一轮对照

| 口径 | 上一轮（`33cdf2f5`，无 D→U） | 本轮（`e692bfb3`，含 D→U） |
|---|---|---|
| OFF 中位 | 2.456 s | 3.9365 s |
| ON 中位 | 2.5285 s | 3.6630 s |
| 中位差（OFF−ON） | −0.073 s（ON 慢 2.95%） | +0.2735 s（ON 快 6.95%） |
| 逐对差中位数 | −0.031 s（ON 慢 1.28%） | +0.1075 s（ON 快 2.73%） |
| OFF 更慢的对数 | 4/10 | 7/10 |

- **本轮 ON 对上一轮 ON 的绝对值**：3.6630 s vs 2.5285 s ⇒ 数值上慢 **1.1345 s（+44.87%）**。
- 但**同一窗口的 OFF 也从 2.456 s 变成 3.9365 s（+1.4805 s，+60.28%）**；本轮 A/B 结束时 `uptime` 三次采样（12 核）为 `load average 104.96 73.01 87.50` → `114.86 76.73 88.57` → `127.66 80.72 89.85` → `135.85 84.05 90.93`，之后收工时 1 分钟值仍为 127.45；`pgrep` 看到 55 个 `bazel` 进程、21 个 `wrapped_clang_pp`（路径在 `/var/tmp/_bazel_nekosu/.../WeWork`，是无关的 Xcode 构建）。上一轮报告未记负载。⇒ **本轮与上一轮的绝对值差被同机外部负载污染，不能归因于 D→U 改动，也不能据此说“这次 ON 变慢了”。**
- **同一台机器、同一批 10 对的相对读数**：本轮 ON 相对 OFF 的中位差方向为 ON 快（6.95%/2.73%），与上一轮的 ON 慢 2.95%/1.28% 数值上反向；但本轮绝对时间整体膨胀约 1.5×、逐对与中位口径不一致 ⇒ 只能陈述“本轮 median 方向上未复现 ON 慢，中位口径略快”，**不足以得出稳定的 >5% 改善**。

---

## 结构计数

10 对中位数（括号内为本组 min–max；全部来自 `.tmp/measure2/m2-ab{off,on}-*.log`）。OFF 档无 `proto-dabi:` 统计行（不发射）；`insns` 只记录、⛔ 不作判据。

| 计数 | OFF（新，10 对中位） | ON（新，10 对中位） | ON（旧，上一轮 10 对中位） |
|---|---|---|---|
| `table entries` | 35,345（恒定） | 35,345（恒定） | 35,345（恒定） |
| `table lookups` | **2,243,809.5**（2,238,753–2,248,310） | **3,401,693.5**（3,393,587–3,423,630） | 3,889,225（3,887,167–3,898,962） |
| `table hits` | = lookups（misses 0） | = lookups（misses 0） | = lookups（misses 0） |
| `table misses` | **0** | **0** | **0** |
| `insns` | 699,812,442（699,170,642–700,616,213） | 699,303,388.5（698,468,317–700,416,355） | 697,732,998.5（697,192,564–698,423,128） |
| `proto-dabi: dispatches` | 无该行 | **2,227,211.5**（2,207,805–2,256,379） | 2,185,640.5（2,177,364–2,201,495） |
| `proto-dabi: d2d-calls` | 无该行 | **170,622**（170,591–170,705） | 141,685（141,678–141,712） |
| `proto-dabi: d2d-ok` | 无该行 | **149,766.5**（149,751–149,808） | 112,592.5（112,589–112,606） |
| `proto-dabi: shim-bytes` | 无该行 | **314,320**（恒定） | 313,200（恒定） |
| `proto-dabi: shim-shell` | 无该行 | **3,929**（恒定） | 3,915（恒定） |
| `proto-dabi: rep-bulk` | 无该行 | 726（恒定） | 726（恒定） |

### lookups 差额（ON 还比 OFF 高多少）

- **本轮（10 对中位）**：ON 3,401,693.5 − OFF 2,243,809.5 = **+1,157,884**（ON 比 OFF 高 **51.60%**）。
- 上一轮（10 对中位）：ON 3,889,225 − OFF 2,225,099.5 = **+1,664,125.5**（高 **74.79%**）。
- 差额变化：本轮差额比上一轮**少 506,241.5（−30.42%）**；ON 本身的 lookups 比上一轮 ON 少 **487,531.5（−12.54%）**。
- 代表跑口径：本轮 gap = 3,414,981 − 2,238,027 = **+1,176,954**；上一轮 gap = 3,899,901 − 2,225,449 = +1,674,452。
- ON（新）对实现代理单跑的 3,400,948：本轮 10 对中位高 745（+0.02%）、代表跑高 4,033（+0.12%），复现一致。
- OFF 本轮中位 2,243,809.5 比上一轮 OFF 中位 2,225,099.5 高 **0.84%**（两轮 min–max 不重叠）；这一项不是语义指纹，只记录现象、不归因。

### 差额落在哪条计数器上（只陈述读数）

`probe` / `dispatch` 行（10 对中位；OFF/ON 都开 `--stats`）：

| 计数 | OFF（新） | ON（新） |
|---|---|---|
| `dispatch : total` | 2,783,713（2,778,163–2,788,679） | 3,937,381.5（3,928,943–3,960,314） |
| `dispatch : lifted` | 2,243,809.5（= `table lookups`） | 3,401,693.5（= `table lookups`） |
| `dispatch : shim` | 539,904.5（539,410–540,369） | 535,688.0（535,347–536,684） |
| `probe : lift_dyn lookups` | 1,317,357（1,307,227–1,332,899） | 1,230,049（1,217,482–1,251,927） |
| `probe : lift_dyn misses` | 498,377.5（498,179–498,578） | 473,530.5（472,829–473,780） |

- 在全部 20 跑里，`table lookups` 与 `dispatch : lifted` **逐位相等**；`dispatch : total = lifted + shim`。
- `probe : lift_dyn lookups` 是**另一条**计数器：ON 中位 1,230,049 比 OFF 1,317,357 **低 87,308（−6.63%）**，misses 也低（473,530.5 vs 498,377.5）。
- ⇒ 读数上，**ON 比 OFF 多出的 1.16M `table lookups` 全部落在 `dispatch : lifted`（宿主/trampoline 入口派发）这条计数上，不在 `lift_dyn` 路径**；`table entries` 两边同为 35,345，`misses` 两边恒 0（查找次数增加不是表变大 / miss 增加造成的）。

---

## 诚实边界

1. **墙钟读数被同机外部负载污染**：A/B 时 12 核机器 load average 约 105–136，来自与仓库无关的 Xcode/bazel 构建（55 个 bazel、21 个 wrapped_clang_pp）。没有杀、没有等、没有改变跑法；10 对仍按奇偶交换顺序完整跑完并全部保留。**不能量化上一轮的负载作对照（上一轮没记 load）**，所以“本轮 ON 3.6630 vs 上一轮 ON 2.5285 慢 44.87%”只是观测值，不是归因结论；同轮 OFF 也慢 60.28%。
2. **A/B 口径本身有分歧**：中位数之差 6.95% 名义上 >5%，但逐对差中位 2.73% <5%，且 3/10 对反向；前 3 对与后 7 对呈相反方向（与负载/预热漂移同向）。本报告**不剔除任何一对**，也不据此断言 >5% 收益或损失。
3. **OFF 是本轮重建的同修订二进制**（没有复用 `.tmp/measure/bin-off/`；那份是 D→U 之前的 dylib）。因此 `OFF（旧）` 是上一轮修订的读数；`OFF（新）` 与 `ON（新）` 同 HEAD `e692bfb3`。OFF lookups 两轮相差 0.84%，不是指纹项，不归因。
4. **`insns` 只记录，不作判据**（~0.2% 抖动）。`table lookups` 也是跑间可变读数（OFF 本轮范围 2,238,753–2,248,310；ON 3,393,587–3,423,630），结论用中位数。语义指纹只用 `exit` + `stop EA` + `frames` + arena 三元组 + `table misses`，逐项相同。
5. 未运行全量 ctest / pnpm test / save10 配方（任务未要求）；没有改产品代码、需求树、docs、`out-user/`。收工状态：`git status --porcelain` 空；`node tools/experience.mjs status` = INACTIVE；`out/CMakeCache.txt` 为 `LIFT_AOT_PROTO_DABI=` / `LIFT_AOT_PROTO_DABI_FILE=` / `LIFT_AOT_PROTO_DABI_SKIP=OFF` / `LIFT_AOT_SPLIT=8`（OFF 产品档）。
6. `proto-dabi:` 统计行只有 ON 有；OFF 无该行是既有形状，不是缺读数。`m2` 的 OFF 正确性跑由 `run_one.py` 记录，文件名带 `off-correctness`；ON 代表跑/构建在 `.tmp/v13-onmac/measure2-on*`。

---

## 命令原文

```bash
# 0) 开工
git status --porcelain                 # 空
git rev-parse HEAD                     # e692bfb3
node tools/experience.mjs status        # INACTIVE
uptime                                  # 12 核；负载见正文

# 1) OFF（本轮重建，split=1）—— 先配置成 OFF split=1，再清除另一种形状的生成物
LOG="$PWD/.tmp/measure2/off-s1.build.log"
: > "$LOG"
cd apps/emulator-lift
t0=$(date +%s)
cmake --preset macos-arm64 \
      -DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE= \
      -DLIFT_AOT_PROTO_DABI_SKIP=OFF -DLIFT_AOT_SPLIT=1 >> "$LOG" 2>&1   # configure 4 s
rm -f out/aot/lift_aot.split.txt out/aot/lift_aot.part*.ll out/aot/lift_aot.part*.obj
t0=$(date +%s)
cmake --build out >> "$LOG" 2>&1                                     # build 95 s
# 产物：lift_aot.ll 139590820 / lift_aot.obj 30967376 / libamayui-core.dylib 23247928

mkdir -p ../../.tmp/measure2/bin-off
cp out/amayui-cli out/libamayui-core.dylib ../../.tmp/measure2/bin-off/
install_name_tool -change @rpath/libamayui-core.dylib @loader_path/libamayui-core.dylib \
  ../../.tmp/measure2/bin-off/amayui-cli
cd ../..
python3 .tmp/measure2/run_one.py --mode boot --label off-correctness --stats \
  --exe "$PWD/.tmp/measure2/bin-off/amayui-cli"

# 2) ON（本轮重建，split=1，全闭包，含 D→U）
bash .tmp/v13-onmac/iterate.sh \
  --roots .tmp/v13-onmac/roots/prefix-3376.txt --split 1 \
  --label measure2-on --stats
# 结果：configure 3 s / build 150 s；specialized=2635 skipped=741 of 3376；green/ok

mkdir -p .tmp/measure2/bin-on
cp apps/emulator-lift/out/amayui-cli apps/emulator-lift/out/libamayui-core.dylib .tmp/measure2/bin-on/
install_name_tool -change @rpath/libamayui-core.dylib @loader_path/libamayui-core.dylib \
  .tmp/measure2/bin-on/amayui-cli

# 3) A/B：10 对，奇数对 OFF→ON、偶数对 ON→OFF；两边都开 --stats；每跑全新 appdata
OFF="$PWD/.tmp/measure2/bin-off/amayui-cli"
ON="$PWD/.tmp/measure2/bin-on/amayui-cli"
for i in 1 2 3 4 5 6 7 8 9 10; do
  if [ $((i % 2)) -eq 1 ]; then
    python3 .tmp/measure2/run_one.py --mode boot --label "m2-aboff-$i" --stats --exe "$OFF"
    python3 .tmp/measure2/run_one.py --mode boot --label "m2-abon-$i"  --stats --exe "$ON"
  else
    python3 .tmp/measure2/run_one.py --mode boot --label "m2-abon-$i"  --stats --exe "$ON"
    python3 .tmp/measure2/run_one.py --mode boot --label "m2-aboff-$i" --stats --exe "$OFF"
  fi
done
# run_one.py 内部（与上一轮同形）：cwd=apps/emulator-lift；cmd 末尾为
#   --max-frames 240 --time-limit 180 --log-level info；env LIFT_PROTO_DABI_STATS=1；
#   墙钟 = time.monotonic()，各跑独立 run_seconds 写入 .tmp/measure2/m2-ab*.meta

# 4) 统计（从日志抽；table lookups 与 dispatch lifted 在 20/20 跑里相等）
#    - table lookups / insns / probe / dispatch 行 → 中位数、min–max
#    - proto-dabi 行只在 ON 日志存在
python3 - <<'PY'
import re, statistics
# 见正文：读取 .tmp/measure2/m2-ab{off,on}-*.log 的 table/insns/probe/dispatch/proto-dabi 行
PY

# 5) 收工：还原 OFF 产品档（split=8，DABI 空，SKIP=OFF）
bash .tmp/v13-onmac/iterate.sh --restore-off --label measure2-off-restore
git status --porcelain                 # 空
node tools/experience.mjs status        # INACTIVE
grep -E '^(LIFT_AOT_PROTO_DABI|LIFT_AOT_SPLIT)' apps/emulator-lift/out/CMakeCache.txt
#   LIFT_AOT_PROTO_DABI:STRING=
#   LIFT_AOT_PROTO_DABI_FILE:FILEPATH=
#   LIFT_AOT_PROTO_DABI_SKIP:BOOL=OFF
#   LIFT_AOT_SPLIT:STRING=8
```

**留档**：报告 `.tmp/measure2/report.md`；A/B 日志/元数据 `.tmp/measure2/m2-ab{off,on}-{1..10}.{log,meta}`；正确性 `.tmp/measure2/off-correctness.log`；ON 代表跑/构建 `.tmp/v13-onmac/measure2-on.{log,build.log,result.txt}`；OFF 构建 `.tmp/measure2/off-s1.build.log`；二进制副本 `.tmp/measure2/bin-{off,on}/`。
