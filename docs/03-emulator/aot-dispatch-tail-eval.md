# AOT 派发尾巴（resume-tail / edge-tail / host-call-nonstruct）评估与落地裁决

> 评估 / 落地日期 **2026-12-11** · macOS 26.3.1 (25D2128) · Apple M3 Pro（12 核）· arm64。
> HEAD `ea0107a200d81e0de092319ac3a559042ebd7183`（工作树另有父级文档改动，与本轮无关）。
> 构建 `RelWithDebInfo` · AOT 形状 `split8-O2-lto-abi`（`split8 -c -O2 -flto` + `-lto-abi`）。
> 本文只写**裁决、口径、读数与复现命令**；一次性分析与 patch 出处见 §8。
> ⚠ 读数是一次性**观察**（`docs/03-emulator/README.md` §0.1）：数值会随机器 / 窗口变化，不进 test。

## 0. 结论

| 条目 | 裁决 | 依据 |
|---|---|---|
| **三个生成器开关**（`LIFT_AOT_RESUME_TAIL` / `LIFT_AOT_EDGE_TAIL` / `LIFT_AOT_HOST_CALL_NONSTRUCT`） | **默认 ON 落地**（仍可逐个 `-D…=OFF` 关） | 生成物 = 已测形状（§2：8 份 `.ll` 与 A/B 的 ON 臂逐字节相同） |
| **第一尖峰（存档加载帧）墙钟** | **真实改善**：101.5 → 90.1 ms（**−11.5 ms / −11.28%**，8/8 对同向） | **逐对都 >5%**；ON 下该帧已 **<100 ms**（100 ms 阈值下 0/8 出现、OFF 7/8），用 `--profile-slow-frames 50` 补 8 对（§3.2） |
| **第二尖峰（loader）墙钟** | **真实改善**：821.2 → 715.8 ms（**−101.6 ms / −12.35%**，8/8 对同向） | **逐对都 >5%**（安静窗口 8 对 ABBA，§3.2）；首轮 4 对为 856.8→737.9（−13.9%，§3） |
| **整轮进程墙钟** | 方向一致但**低于 5% 分辨率**：12 663.5 → 12 493.9 ms（**−1.40%**，15/16 同向） | 整轮被固定 8 s 插件采样窗稀释：约占 **63–64%**；loader 帧只占整轮 **~6.5%** ⇒ 整轮指标不是查找优化的灵敏度（§3.3） |
| **语义** | **不变**：32/32（安静窗口 8 对 ABBA，§3.2；含 1 次 `max-frames` 先到的已登记偏差） | `exit 0` · `stop plugin-exit @ eip=00498AE4`（32/32） · `table misses=0` · `entries=35224`（§5） |
| **查找次数** | 整轮 `table lookups` 54.2–54.4 M → 22.4–22.6 M（**−58.6%**） | ≈ **5–6 ns/次**（loader 帧少掉的 19.59 M 次与 −101.6…−118.9 ms 反推，扣除 shim 差后 ≈100–115 ms） |
| **TCO 已知偏离** | 冷站点 `bl`：resume-tail **3/905**、edge-tail **12/541**；热站点已内联 | callee 常量返回被 LTO 折掉（§6）；冷、无环、不累积 |

**一句话**：安静窗口 8 对 ABBA 下，**两个尖峰都逐对 >5%**：存档加载帧 −11.28%、loader 帧 −12.35%
（8/8 同向；ON 下第一尖峰已掉到 <100 ms）；整轮只有 −1.40%，因为固定 8 s 采样窗占 ~63%。
**主判据是尖峰帧，不是整轮。**

## 1. 三个开关做什么

三处都在**生成期**（`src/gen`），产物是 `.ll` 里的 `ret i32 <EA>` → `tail call` / 宿主 `call` 形状变化；
运行期没有开关、没有新语义路径。三者都与 `s7`（结构化翻译）**相与**。

| 开关 | 改哪条发射路径 | 判据（保守侧） | `.ll` 头行计数 |
|---|---|---|---|
| `resume-tail` | 宿主 call / `lift_dyn` **正常返回**（`%r == resume`）时，原来 `ret i32 resume` 回 trampoline 查表派发；若 resume 块不在本分量、owner 已知且结构化 ⇒ 换成对 `lift_cc_<owner>` 的 `tail call` + `ret i32 %r` | owner 已证结构化 / 非 shim / 非钩子 / 未被 drop；skip 分项见下 | `resume-tail sites=905 skipped_owner=158 skipped_caller=10 skipped_hook=1 skipped_dropped=6 …` |
| `edge-tail` | `emitEdge` 的**跨分量出口**（`ret i32 <EA>` 回 trampoline 查表派发）：目标 owner 已知且可结构化 ⇒ `tail call` + `ret i32 %r` | 与 `tailCallEdge` 同一套保守判据 | `edge-tail sites=541 skipped_owner=114 skipped_caller=14 …` |
| `host-call-nonstruct` | `emitCall` 的**静态目标**分支：caller 侧判据从 `selfStructured()` 放宽成 `selfStructured() \|\| 本开关` ⇒ 非结构化 caller 对可结构化 callee 的静态 `call` 也发宿主 `call` | **只放宽 caller 侧**；callee 侧结构证明 / shim / 钩子判据不动 | `host-call-nonstruct sites=1975` |

三个开关的语义都是「**已知 owner 时不要回查表 trampoline**」：省掉的是 `lift_dyn` / 派发查表的
一整套（表查找 + 间接跳转），不是 guest 指令。`resume-tail` 与 `edge-tail` 只动**跨分量**出口，
`host-call-nonstruct` 只动**caller 侧**准入。

## 2. 形状与头行（默认 ON 的构建）

```bash
cd apps/emulator-lift
cmake --preset macos-arm64                                   # 三个 option 缺省 ON
cmake --build --preset macos-arm64
```

- 构建 **exit 0（61/61）**；`out/aot/lift_aot.part*.ll` 头行（8 份相同）：

```text
; resume-tail sites=905 skipped_owner=158 skipped_caller=10 skipped_hook=1 skipped_dropped=6 skipped_intrinsic=0 skipped_shim=0 skipped_noowner=0
; edge-tail sites=541 skipped_owner=114 skipped_caller=14 skipped_hook=0 skipped_dropped=0 skipped_intrinsic=0 skipped_shim=0 skipped_noowner=0
; host-call-nonstruct sites=1975
; S7 结构翻译（D53）：… call 站点 宿主call=16822 lift_dyn=3049 shim派发=0 其余派发=3245；… tail call 站点合计=6043
```

| 判据 | 期望 | 实测 |
|---|---|---|
| `resume-tail sites` | 905 | **905** |
| `edge-tail sites` | 541 | **541** |
| `host-call-nonstruct sites` | 1975 | **1975** |
| `宿主call` | 16822 | **16822** |
| `其余派发` | 3245 | **3245** |

- **8 份 `.ll` 与 A/B 的 ON 臂（`.tmp/aot-hostcall/ll-D/`）逐字节相同**（`part00 = 63b7c507…`），
  即「默认 ON 落地」生成的就是 §3 实测过的同一形状。
- 二进制（本轮）：`out/amayui-cli` `sha256 a3ce3787…`（与 OFF 相同，差异全在 dylib）；
  `out/libamayui-core.dylib` `sha256 70ebb4e5…`（ON）· `6154e788…`（OFF 重建；
  `__TEXT,__text` 与 A/B 的 OFF 存档相同，仅链接期 UUID / 签名派生字节不同）。

复现头行：

```bash
grep -hE 'resume-tail sites|edge-tail sites|host-call-nonstruct sites|宿主call' out/aot/lift_aot.part*.ll | sort -u
```

## 3. A/B 读数（首轮 4 对，顺序未交替）

> 首轮 4 对都是 OFF→ON（没有 ABBA 抵消）；**安静窗口 8 对 ABBA（含两个尖峰）见 §3.2，那是主判据**。
> 本节保留作第一轮读数。

场景 = `scenario-save23-field`（SAVE23 → FIELD → move/click (640,550) → 8 s 采样 → `exit 0`），
命令见 §8；两臂都带 `--profile --profile-slow-frames 100`（同一份税；loader 帧墙钟只能从 `slow-frame:` 读）。
loader 尖峰帧 = 每次 run 里 `insns` 最大的那一帧（≈2.157e9，两臂同一帧）。

| 对 | loader OFF (ms) | loader ON (ms) | Δ% | 整轮 OFF (ms) | 整轮 ON (ms) | Δ% |
|---|---|---:|---:|---:|---:|---:|
| 1 | 833.173 | 735.068 | −11.77% | 12 693.8 | 12 528.9 | −1.30% |
| 2 | 869.872 | 739.462 | −14.99% | 12 687.7 | 12 561.6 | −0.99% |
| 3 | 860.630 | 737.267 | −14.33% | 12 704.4 | 12 492.6 | −1.67% |
| 4 | 852.953 | 738.480 | −13.42% | 12 853.5 | 12 592.8 | −2.03% |
| **中位** | **856.792** | **737.874** | **−13.88%** | **12 699.1** | **12 545.3** | **−1.21%** |
| 范围 | 833.2–869.9 | 735.1–739.5 | −11.8…−15.0% | 12 687.7–12 853.5 | 12 492.6–12 592.8 | −0.99…−2.03% |

- loader 帧 `shim_ms`：OFF 178.2 / 193.5 / 201.9 / 192.4；ON 186.7 / 188.4 / 187.6 / 189.3
  ⇒ **shim 两边基本相同**，−119 ms 基本全是 AOT 查找 / 派发侧的时间。
- 整轮 `table lookups`：OFF 54.20–54.31 M → ON 22.44–22.46 M（**−31.8 M / −58.6%**）；
  `lift_dyn lookups` 两边相同（18.15–18.22 M）——本组开关不碰 `lift_dyn`，符合预期。

### 3.2 安静窗口 8 对 ABBA（主判据；两个尖峰）

2026-12-11 21:43:48 起跑：`cmake` / `ninja` / `clang` / `amayui-cli` / `--user-run` 均 0；
loadavg `{5.25 12.33 36.72}`（15m 是上一段外部 clang 的衰减），32 次 run 期间 1m **3.7–6.2**，从未 >10。
8 对 ABBA（OFF→ON 与 ON→OFF 交替），每轮 pristine appdata、同一条命令、同 `--profile --profile-slow-frames 100` 税。

**第一尖峰在 ON 下已经 <100 ms**：100 ms 阈值下 ON **0/8** 出现该帧、OFF **7/8**（100.2–108.1 ms）
⇒ 用 `--profile-slow-frames 50` 补 8 对；第二尖峰同时用 50 ms 复核（−13.22%，8/8）。

| 指标 | OFF 中位 | ON 中位 | Δ | 逐对 Δ% | >5%？ |
|---|---:|---:|---:|---|---|
| **第一尖峰**（存档加载帧，1.1683e8 insns） | 101.5 ms | 90.1 ms | −11.5 ms / **−11.28%** | −12.70…−9.17%，8/8 | **是** |
| **第二尖峰**（loader，2.157e9） | 821.2 ms | 715.8 ms | −101.6 ms / **−12.35%** | −11.0…−17.6%，8/8 | **是** |
| 整轮 | 12 663.5 ms | 12 493.9 ms | −176.9 ms / −1.40% | 15/16 同向 | 否（~1%） |
| boot（旁证） | 573.6 ms | 525.6 ms | −39.7 ms / −7.10% | 8/8（方差大） | 旁证 |
| 过渡帧（旁证） | 136.8 ms | 133.6 ms | −2.6 ms / −1.90% | 5/8 | 否（混合方向） |

- 同帧 `insns` 差 <0.01%，`shim_ms` 不变（loader 174.1→174.7、第一尖峰 63.6→63.8）⇒ 差值全在 guest 段。
- **顺序效应**：OFF→ON vs ON→OFF 的中位 Δ%：第一尖峰 −9.94 vs −11.39（1.45 pp）、
  第二尖峰 −12.88 vs −12.28（0.60 pp）、整轮 −1.49 vs −1.40 ⇒ 同号、量级差 ≤1.5 pp，
  **未观察到系统性顺序效应**（n=4/方向）。
- 32 run：`exit 0`、停点 `eip=00498AE4`、`table misses=0`、`table entries=35224` 全同；
  `OFF-q3` 因 `--max-frames=400` 先到（8 s 采样未跑完、FIELD 第 4 行缺），exit 0 / eip 相同，
  两个尖峰在 click 之前 ⇒ 读数有效，照实登记、未重跑替换。
- `table lookups`：OFF 中位 54.43 M、ON 22.57 M（≈54.2/22.4 M 的预期）。

### 3.3 为什么整轮只有 ~1.4%，以及为什么整轮不是灵敏度

- 固定 8 s 插件采样窗是**场景脚本**的一部分（`scenario-save23-field` 的 16 × 500 ms），
  占整轮 `8 000 / 12 493.9 = 64.0%`；这段时间里没有 loader 的那 2.157e9 条指令。
- loader 帧占整轮墙钟 `821.2 / 12 663.5 = 6.49%` ⇒ 就算 loader 帧省 100%，整轮也只省 6.49%。
  `−12.35% × 6.49% ≈ −0.80%`；实测整轮 −1.40%，多出的 ~0.6 pp 是 loader **之外**时段的
  查找减少（整轮 lookups 54.4→22.6 M，loader 之外的 12 M 次 × ~5–6 ns ≈ −60…−75 ms）。
- 剩下 ~94% 的墙钟主要是固定采样窗与 shim / 等待（guest 总指令 ~4.07e9，除 loader 帧外的 1.9e9 条
  指令跑了 ~11.8 s，每指令墙钟成本约是 loader 帧的 8 倍）⇒ **这些时段不是查找瓶颈**。
- ⇒ **整轮墙钟指标不是查找优化的灵敏度**；判据用 loader 帧，整轮只作方向一致性旁证。

## 4. loader-only 确认（把固定 8 s 窗口去掉）

> **§3.2 的安静 8 对是主判据**；本节是去掉 8 s 窗的补充。测量时用户正在体验（负载 ~9.5/12 核），
> 只取同轮 OFF/ON 的相对差与方向，绝对 ms 不可与 §3 直接比。

**做法**：用 dev 控制把进程停在 loader 之后（`--max-insns`），只量 boot + loader。
`--until <EA>` 没有采用：场景插件 `scenario-save23-field` 的门是**脚本名 / 脚本位置**，
不提供 FIELD 入口的 guest EA（不为此新做逆向取证）；`--max-insns` 在本 preset（dev control 档）可用且停点可复现。

**停点为什么是 3.1e9 而不是 2.16e9**：`slow-frame` 的 `insns` 是**单帧**指令数，而 `--max-insns` 是
**累计**（`cpu.insns`）。loader 帧本身 2.157e9，但它**之前**还有 boot 段 ~0.92e9 累计 ⇒
loader 帧结束时累计 ≈ **3.078e9**（`frame-ms` 实测）。取 `--max-insns 3100000000`：
停在 loader 帧之后、FIELD 主轮询体已进入（`reached FIELD.BIN` + `FIELD 主轮询体到了` 都命中）；
插件在停止前已发出 `click (640,550)`，但**8 s 采样窗没有走完**（`点击之后 +8000 ms 仍在跑` 不出现）
⇒ 窗口 = boot + loader + 停止前 ~0.5 s 的 FIELD 活动，固定 8 s 已被去掉。

**口径**：3 对 ABBA 交错（OFF→ON、ON→OFF、OFF→ON）；每轮从 pristine 重拷 `--appdata`；
整轮 = Python `time.monotonic` 包住进程；loader 帧 = `slow-frame` 里 `insns` 最大者。
⚠ 本轮 3 对是在**用户正在体验**（`out-user/amayui-cli --user-run`，pid=71133）时跑的，
1 分钟负载均值 **9.56 / 12 核**（收尾时降到 5.4）⇒ 绝对 ms 不可与 §3 的安静窗口直接比，
只看同轮 OFF/ON 的相对差与方向。

| 对 | 整轮 OFF (ms) | 整轮 ON (ms) | Δ% | loader 帧 OFF (ms) | loader 帧 ON (ms) | Δ% |
|---|---:|---:|---:|---:|---:|---:|
| 1（OFF→ON） | 4 850.1 | 4 665.6 | −3.80% | 820.059 | 740.219 | −9.73% |
| 2（ON→OFF） | 4 723.0 | 4 615.9 | −2.27% | 824.132 | 748.037 | −9.23% |
| 3（OFF→ON） | 4 728.6 | 4 583.5 | −3.07% | 841.997 | 731.227 | −13.16% |
| **中位** | **4 728.6** | **4 615.9** | **−2.38%** | **824.132** | **740.219** | **−10.18%** |

- 方向：整轮 3/3 ON 更快；loader 帧 **3/3 ON 更快**。整轮 delta 中位 −112.7 ms，loader 帧 −83.9 ms
  （剩下的 −29 ms 来自 loader 之外时段的查找减少与 run 间抖动）。
- **对齐预期**：去掉 8 s 窗后，boot 段本身仍占 ~3.2 s（`frame-ms`：loader 帧起于 `t_ms ≈ 3.24 s`），
  loader 帧只占整轮 `824 / 4 729 = 17.4%` ⇒ 预期整轮 `−10.2% × 17.4% ≈ −1.8%`，
  实测 −2.4%（同量级）。**整轮仍 < 5% 分辨率，loader 帧 −10.2% > 5%。**
- 同一窗口的 `table lookups`（截断到 3.1e9 insns）：OFF 36.28 / 36.26 / 36.28 M →
  ON 6.23 / 6.26 / 6.23 M（中位 **−82.8%**）—— 窗口越聚焦到 loader，查找下降越显著。
- 每轮 `exit 0` · `stop max-insns @ <EA>（正常结局）` · `table misses=0`；
  stop EA 逐轮不同（`--max-insns` 停在累计指令数的块边界，不锚具体 EA）。

## 5. 语义

语义指纹 = `exit` + `stop @ <EA>` + `table misses` + FIELD 四行（`frames` / `insns` 有墙钟抖动，不作指纹）。

- A/B 轮 8/8（4 OFF + 4 ON）：`exit 0` · `plugin-exit @ eip=00498AE4` · `misses=0` · FIELD 四行全中。
- **本轮默认 ON 再跑 2 次**（同一场景、每次从 pristine 拷 `--appdata`）：

| run | exit | stop | frames | `table lookups` | misses | FIELD 四行 |
|---|---:|---|---:|---:|---:|---|
| ON-SEM1 | 0 | `plugin-exit @ eip=00498AE4` | 394 | 22 537 648 | 0 | ✓ |
| ON-SEM2 | 0 | `plugin-exit @ eip=00498AE4` | 392 | 22 453 443 | 0 | ✓ |

- 截断的 loader-only run 也全部 `exit 0` / `misses=0` / `reached FIELD.BIN` + `FIELD 主轮询体到了`。
- ⚠ `frames` 随采样窗口抖动（同一臂内 386–394），**不作语义指纹**；可复核指纹是上表前三列 + FIELD 四行。
- **安静窗口 8 对 ABBA（§3.2）再 32 run**：`exit 0` ×32、`eip=00498AE4` ×32、`misses=0` ×32、
  `entries=35224` ×32；唯一偏差 `OFF-q3`（`--max-frames=400` 先到、8 s 采样未跑完、FIELD 第 4 行缺），
  两个尖峰在 click 之前 ⇒ 读数有效，已照实登记。

## 6. TCO 已知偏离（objdump 里仍有 `bl`）

生成物里少数站点没有变成 `tail call`，而是 `bl` + `ret`：

| 开关 | objdump 里是 `bl` 的站点 | 站点总数 | 原因 |
|---|---:|---:|---|
| resume-tail | **3** | 905 | callee 的常量返回被 LTO 折掉 ⇒ 尾调用退化为普通调用 |
| edge-tail | **12** | 541 | 同上 |

- 热站点 `0x48B4FC` / `0x48B4F7` **已被内联**（不是 `bl`）。
- 这 15 个站点都在**冷路径**、**无环**、**不累积**（每轮固定几条，不随帧数增长）⇒ 不构成回退理由。
- 若要消除，得改 callee 的常量返回 / LTO 折常量策略 —— 那是另一件事，不在本裁决里。

## 7. 回退方式

- **逐个关**（推荐，最小面）：`cmake --preset macos-arm64 -DLIFT_AOT_RESUME_TAIL=OFF -DLIFT_AOT_EDGE_TAIL=OFF -DLIFT_AOT_HOST_CALL_NONSTRUCT=OFF`
  然后重建；三者**互不依赖**，可以只关一个。
- 只关一个时，其余两个的 `.ll` 头行计数不变；生成器 flag（`--resume-tail` / `--edge-tail` /
  `--host-call-nonstruct`）保留，仍可单独给。
- ⛔ **`--no-s7` 不是本组的回退**：它把整套 S7 结构化翻译关掉（三个开关都与 `s7` 相与），
  产物会退到更早的形状，而不是"只关这三个"。
- `options.cmake` 的三个 option 默认值与 help/上方注释已改为 `default ON`；生成器 flag
  （`--resume-tail` / `--edge-tail` / `--host-call-nonstruct`）本身缺省 false，由 CMake 选项传入。
  少数生成器源码注释仍按 flag 写“缺省 OFF”（指 flag，不是 CMake option），以 option 第三个参数
  （现为 `ON`）与本文件为准。

## 8. 复现命令

cwd = `apps/emulator-lift`；`<ROOT>` = 仓库根。

```bash
# 0) 构建（三个开关默认 ON）
cmake --preset macos-arm64 && cmake --build --preset macos-arm64

# 1) 头行核对
grep -hE 'resume-tail sites|edge-tail sites|host-call-nonstruct sites|宿主call' out/aot/lift_aot.part*.ll | sort -u

# 2) 私有 appdata（每次从 pristine 重拷；⛔ 不写 saves/ / .appdata）
cp -a ../../.tmp/ab/appdata-pristine ../../.tmp/land-dispatch/appdata-<tag>

# 3) 完整场景（§3 / §5 的 run；loader 帧墙钟从 slow-frame 读）
./out/amayui-cli \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --game-dir ../../links/install --appdata ../../.tmp/land-dispatch/appdata-<tag> \
  --present window --present-hidden --skip-logo --audio off \
  --time-limit 60 --max-frames 400 --log-level info \
  --profile --profile-slow-frames 100 \
  --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud

# 3') 第一尖峰在 ON 下 <100 ms ⇒ 用 50 ms 阈值补测（§3.2；其余参数相同）
#     --profile --profile-slow-frames 50

# 4) loader-only（§4）：同一命令 + 停在 loader 之后
./out/amayui-cli ...同上... --max-insns 3100000000

# 5) 读数
grep '^slow-frame: n=' <tag>.out        # insns 最大者 = loader 尖峰帧（≈2.157e9）
                                        # boot 之后第一个 ≥50/100 ms、insns≈1.17e8 = 第一尖峰（存档加载帧）
grep -E '^stop|^frames|^insns|^table' <tag>.out
grep -E 'reached FIELD\.BIN|FIELD 主轮询体到了|click \(640,550\)|点击之后 \+8000 ms' <tag>.err
```

- 两臂切换：`out/amayui-cli` + `out/libamayui-core.dylib` 逐轮换进 `out/`，跑前跑后各核一次 `sha256`
  （LC_RPATH 指向 `out/` 的绝对路径，不需要 `DYLD_LIBRARY_PATH`）。
- A/B 封装脚本 / 原始日志：`.tmp/abba-spikes/`（安静窗口 8 对 ABBA + 两个尖峰 + 32 run 语义）、
  `.tmp/ab-wall/`（首轮 4 对 + lookups）与 `.tmp/land-dispatch/`（默认 ON 构建、语义 2 次、loader-only 3 对）。
  `.tmp/` 是本地临时区、**不入库**；本文已带全部命令与读数。

## 9. 边界与未做

- 只测了 **macOS arm64**；三个开关在生成器 / IR 层，平台无关，但 win32 的墙钟未测（开发平台 win32 优先，见 `AGENTS.md` §2）。
- loader-only 的 3 对在**用户正在体验**（负载 ~9.5/12 核）时跑：相对差与方向可用，绝对 ms 不可与 §3 直接比。
- 本轮**已 commit**（`d55e376f`，三个开关默认 ON）；安静窗口 8 对 ABBA 与两个尖峰的读数在
  `.tmp/abba-spikes/`（不入库，本文已带读数）。未 push。
- 未做：`--until` 的 FIELD 入口 EA 取证（见 §4）；TCO 那 15 个冷站点的消除（见 §6）；
  requirements 台账锚点（本裁决只落文档与实现，锚点由收口方处理）。
