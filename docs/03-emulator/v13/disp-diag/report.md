# 派发环 + "EA 不是可派发项"的一次性现场 —— 实现与读数

> 2026-12-14 · 实现代理（`disp-diag`）· macOS arm64 · 单工作树 `main` · 基线 HEAD `d38d5732`
> 提交：**`ebe3bced`** `feat(lift): 派发环 + "EA 不是可派发项"的一次性现场（产品档也生效）`
> （⚠ 提交说明里有一处笔误：`ceh-boundary` 应为 `seh-boundary`；按 §14.1 不回改历史，在此点名。）
> 落点：`.tmp/disp-diag/`（不跟踪）。⛔ 没改需求树 / `docs/` / `data/` / `out-user/`。

---

## 0. 一句话

`out-user` 那种产品档（`LIFT_INSTRUMENT` / `LIFT_DEV_CONTROL` / `LIFT_WATCH_BUILD` 全 OFF）现在
**也带** 32 项派发环（`{ea, src}`，缺省开、`AMAYUI_DISPATCH_RING=0` 关）+ 在 decode-error /
proto 的"EA 不是可派发项"停点上打**一次性**现场；产品档 OFF 配置实测可编（1m50s），5 条具名回归绿，
成本在中位数 +2.9% 但逐对差值符号 3/3 ⇒ 落在本机 <5% 的分辨率之下、**不可判定**（⛔ 不声称 0 成本）。

---

## 1. 改动（文件 : 符号）

| 文件 | 符号 | 内容 |
|---|---|---|
| `src/aot/aot_host.h` | `AotHost::DispatchSrc` / `DispatchRingEntry` / `kDispatchRingSize=32` / `dispatch_ring_*` / `last_shim_*` / `dumpDispatchContext` / `dispatchDumpThunk` | 环与现场的**存储**（普通成员，⛔ 不是 `thread_local`：mac 上本 TU 在 dylib 里，TLV 是 `tlv_get_addr` 调用 —— 与 `aot_dispatch.h` 的 `dispatchStatsRef()` 同一条注记） |
| `src/aot/aot_run.cpp` | `dispatchRingEnabled()` | `AMAYUI_DISPATCH_RING` 读一次；缺省 **ON**，只有显式 `0` 关 |
| `src/aot/aot_run.cpp` | `kOpcodeHandlerSlotOffset = 0xA52F4` | 现场里的槽锚（`.lst` `0x415DF6` 的 `rep stosd` + `0x416470` 的写） |
| `src/aot/aot_run.cpp` | `AotHost::run` 里 5 处 | ① `cpu_.eip = ea` 旁写环一格；② 合成 EA 泵 ⇒ `src=other`；③ shim 分支记 `last_shim_id1_/next_` + `ea_src=shim`；④ lifted 返回 ⇒ `src=lifted`（命中 `liftDynPendingEa` 则是 `src=lift_dyn`）；⑤ `lookup == nullptr` ⇒ `dumpDispatchContext(&cpu_, ea, "decode-error")` **在改 `r.reason` 之前**、仍然 `break` |
| `src/aot/aot_run.cpp` | `AotHost::run` 入口 / 收口 | 入口：环清零 + latch 复位 + `lift::liftDynPendingEa=0` + **装**接缝；收口：**摘**接缝（⛔ 留指向 `this` 的全局回调） |
| `src/aot/aot_run.cpp` | `AotHost::dumpDispatchContext` / `dispatchDumpThunk` / `dispatchSrcName` | 现场本体（7 段；只 `stderr`；`fflush`） |
| `src/aot/aot_dispatch.h/.cpp` | `tableNeighbors(ea, &below, &above)` | 表邻项：对**升序表源** `kTable`（`static_assert(tableIsSorted())`）二分；⛔ 不扫 131072 个哈希槽；⛔ 不动 `lookups/hits/misses` |
| `src/aot/lift_abi.h/.cpp` | `liftDynPendingEa`（`std::atomic<uint32_t>`，relaxed） | `lift_dyn` 的 `fn == nullptr` 分支写一次 ⇒ 派发环能把"间接跳转交回的目标"与"块的 next"分开 |
| `src/aot/lift_abi.h/.cpp` | `liftDispatchDump` / `liftDispatchDumpCtx` / `noteNotDispatchableStop()` | 接缝（缺省 `nullptr`，与 `liftDynLookup` 同口径：⛔ 不让 `lift_abi.cpp` 直接依赖执行臂的 TU）；调用点 = `lift_proto_sync_lost(cause == 1)`（`kProtoNotDispatched`）与 `lift_proto_sync_not_dabi` |

**⛔ 没动的面**：`r.reason` / `r.detail` 的原文案逐字不动；没有"继续执行未知 EA"的路径；
`LIFT_INSTRUMENT` / `LIFT_DEV_CONTROL` / `LIFT_WATCH_BUILD` 三个编译期开关一行没改；
周期性输出一个字节都没加（环只在停机点打）。

### 1.1 现场的输出形状（7 段）

```
[dispatch] <停因名> @ EA=xxxxxxxx · 表 N 项 · insns=… frames=…      ← 1
[dispatch] 派发环（最近 k 次，最旧 → 最新；src = 这个 EA 由谁交回）:  ← 2（关环时明说"已关"）
[dispatch]   ea=xxxxxxxx src=lifted|shim|lift_dyn|other
[dispatch] 最近表项：小于 EA 的最大项 = … · 大于 EA 的最小项 = …      ← 3
[dispatch] 最后一个 shim：module!name（id=…）交回 EA=…（stub=…）      ← 4
[dispatch] [0055E1BC] = …                                            ← 5
[dispatch] engine 落点：…（节表 executable / layout 堆区间）
[dispatch] [engine+0xA52F4] = [slot] = …（只打值）
[dispatch] guest 栈现场（与 guest fault 报告同一份实现）：            ← 6（`dumpGuestStack(esp, 32)`）
[dispatch] lift_dyn：lookups=… misses=… · table：lookups=… hits=… misses=…  ← 7
```

---

## 2. 成本测量（boot-240；环开 vs 环关）

**配置**：把 `out/` 临时重配成**产品档**（`LIFT_INSTRUMENT=OFF` / `LIFT_DEV_CONTROL=OFF` /
`LIFT_WATCH_BUILD=OFF` / `LIFT_BUILD_TESTS=OFF`）后全量重建（**1m49.5s**），测量跑的就是这份
**OFF 产品二进制**（也就是用户那档）。命令（脚本 `.tmp/disp-diag/measure.sh`）：

```bash
cd apps/emulator-lift
/usr/bin/time -p [AMAYUI_DISPATCH_RING=0] ./out/amayui-cli \
  --game-dir ../../links/install --appdata <每次全新空目录> \
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180
```

⚠ **读数口径的坑（实测）**：`--appdata` 若拷用户那份 `.appdata`（含 `SAVE.DAT` / `RT.DAT` +
`plugin-config.json`），boot **0.3–0.4 s 就以 `kernel32!ExitProcess` 结束**、根本没到 240 帧；
⇒ 每次用**全新空目录**才是 boot-240（停点 `00498AE4`、`max-frames（shim com!IDirect3DDevice9::Present）`）。
下面是空目录口径的读数（`exit=0` + 那个停点，6/6 一致）。

### 2.1 第一轮 3 对（交错 A/B）

| # | 环 | real (s) | exit | stop |
|---|---|---|---|---|
| A1 | 开（缺省） | **2.45** | 0 | `stopped @ eip=00498AE4 … max-frames` |
| B1 | `=0` | **2.42** | 0 | 同上 |
| A2 | 开 | **2.50** | 0 | 同上 |
| B2 | `=0` | **2.45** | 0 | 同上 |
| A3 | 开 | **2.52** | 0 | 同上 |
| B3 | `=0` | **2.59** | 0 | 同上 |

中位数：A(开) **2.50 s** · B(关) **2.45 s** ⇒ **+0.05 s / +2.04%**。

### 2.2 第二轮 3 对（复测，同样交错）

| # | 环 | real (s) |
|---|---|---|
| A4 | 开 | **2.49** |
| B4 | `=0` | **2.31** |
| A5 | 开 | **2.27** |
| B5 | `=0` | **2.38** |
| A6 | 开 | **2.28** |
| B6 | `=0` | **2.34** |

6 跑中位数：A(开) **2.47 s** · B(关) **2.40 s** ⇒ **+0.07 s / +2.9%**。

### 2.3 判据与结论（⛔ 不声称 0 成本）

- **逐对差值**（交错顺序配对）：`+0.03 / +0.05 / −0.07 / +0.18 / −0.11 / −0.06 s`
  ⇒ **符号 3 正 / 3 负**，均值 +0.02 s。
- 本机判据（`AGENTS.md §12.6`）：**分辨不了 <5%**；逐对差值幅度到 0.18 s（≈7%）⇒ 噪声比效应大。
- ⇒ **结论**：中位数差 +2.9% 与"环没有可测成本"**在本次读数里不可区分**。
  ⛔ 不声称"0 成本"；⛔ 也不据此把缺省改成关（失败分支的判据是"实测 ≥2% **且 N=16 也降不下来**"，
  本次读数既没证明 ≥2%、也没做 N=16 的对照）。
- **退路（已写在代码里，一行）**：若换到更安静的机器重测确认 ≥2% ⇒ 把
  `AotHost::kDispatchRingSize` 从 32 改成 16（环长必须是 2 的幂）再核一次；若仍 ≥2% ⇒
  按任务书的失败分支**停下报告**（缺省关 / 只在 `LIFT_INSTRUMENT` 档开，两条候选 + 代价）。
- 注：`last_shim_*` 的 3 次 store / 次 shim（~1.4% 派发）**不受** `AMAYUI_DISPATCH_RING` 管
  （环关时现场仍要打"最后一个 shim"）⇒ 上面的 A/B 差值**不含**这一小段。

---

## 3. 一次真实 dump 的原文

**怎么造出 decode-error（⛔ 没改产品代码、⛔ 没改表）**：用**现成的 dev-only 注入 route**
`LIFT_PROTO_DABI_PROBE=<spec>`（`aot_run.cpp` 的 `applyProbe`，本来就有、只在 `LIFT_DEV_CONTROL` 档）。
spec 让 guest 先**真跑 20,000,000 条指令**（让环 / engine 槽 / shim 都是真现场），
再把下一个块入口 EA 换成事故那个**块中部 EA** ⇒ 必然 `lookup` miss：

```
# .tmp/disp-diag/probe-decode.txt
ea = 0x419261
after_insns = 20000000
```

```bash
cd apps/emulator-lift
LIFT_PROTO_DABI_PROBE=../../.tmp/disp-diag/probe-decode.txt ./out/amayui-cli \
  --game-dir ../../links/install --appdata ../../.tmp/disp-diag/appdata-dump \
  --present headless --skip-logo --audio off --log-level info
# exit=2（decode-error 是非正常结局）
```

**stderr 原文**（`.tmp/disp-diag/dump.err`；`[probe]` 行之后到 `amayui-cli: ⛔` 行）：

```text
[probe] P2b-3 fault-injection route: ea=00419261 esp=0012F60C ebp=00000000 words=0 after_insns=20000000 (insns=35069761)
[dispatch] decode-error @ EA=00419261 · 表 35345 项 · insns=35069761 frames=0
[dispatch] 派发环（最近 32 次，最旧 → 最新；src = 这个 EA 由谁交回）：
[dispatch]   ea=7FFE12BC src=lifted
[dispatch]   ea=004EA564 src=shim
[dispatch]   ea=004E7D2C src=lifted
[dispatch]   ea=004BAA46 src=lifted
[dispatch]   ea=004EA519 src=lifted
[dispatch]   ea=7FFE12BC src=lifted
[dispatch]   ea=004EA564 src=shim
[dispatch]   ea=004E7D2C src=lifted
[dispatch]   ea=00401B17 src=lifted
[dispatch]   ea=004BAA6F src=lifted
[dispatch]   ea=004B8D00 src=lifted
[dispatch]   ea=7FFE1194 src=lift_dyn
[dispatch]   ea=004B8D15 src=shim
[dispatch]   ea=004BAB1A src=lifted
[dispatch]   ea=7FFE1184 src=lifted
[dispatch]   ea=00414B1F src=shim
[dispatch]   ea=7FFE1198 src=lifted
[dispatch]   ea=00414B46 src=shim
[dispatch]   ea=7FFE1198 src=lifted
[dispatch]   ea=00414C24 src=shim
[dispatch]   ea=7FFE117C src=lifted
[dispatch]   ea=00414CB3 src=shim
[dispatch]   ea=7FFE1198 src=lifted
[dispatch]   ea=00414CD1 src=shim
[dispatch]   ea=004EA519 src=lifted
[dispatch]   ea=7FFE12BC src=lifted
[dispatch]   ea=004EA564 src=shim
[dispatch]   ea=004E7D2C src=lifted
[dispatch]   ea=00414D44 src=lifted
[dispatch]   ea=7FFE117C src=lifted
[dispatch]   ea=00414DC2 src=shim
[dispatch]   ea=00419261 src=other
[dispatch] 最近表项：小于 EA 的最大项 = 00419260 · 大于 EA 的最小项 = 00419290
[dispatch] 最后一个 shim：kernel32!GlobalAlloc（id=34）交回 EA=00414DC2（stub=7FFE117C）
[dispatch] [0055E1BC] = 008017E0（engine 单例；0 = 未发布 / 已收尾）
[dispatch] engine 落点：不在可执行节内；是 guest 堆区间内的对象指针（.text 判据 = 节表 executable；堆判据 = layout.heap_base..+size）
[dispatch] [008017E0+0xA52F4] = [008A6AD4] = 00419260（opcode 0x96 的 handler 槽；只打值）
[dispatch] guest 栈现场（与 guest fault 报告同一份实现）：
  guest stack (esp=0012F60C, 32 words):
    0012F60C: 00000000 0000000B 007F007E 0012F8C8
    0012F61C: 00000000 00200020 00000000 00000000
    0012F62C: 00200020 00000000 00200020 00200020
    0012F63C: 00200020 00200020 00200020 00200020
    0012F64C: 00200020 00200020 00200020 FF61F8F0
    0012F65C: FF63FF62 FF65FF64 004F0982 00000001
    0012F66C: 00000008 0012F68C 004F65E7 0012F6D4
    0012F67C: 0055AA70 00502E71 0012F91B 00000000
  ebp chain:
    [0012FB78] prev=0012FF68 ret=004BAB2B
    [0012FF68] prev=0012FFF8 ret=004EDB8B
    [0012FFF8] prev=00000000 ret=FFFFFFFF
[dispatch] lift_dyn：lookups=54862 misses=189 · table：lookups=62092 hits=62091 misses=1
amayui-cli: ⛔ 停在一个派发表里没有的 EA：EA 00419261 既不在派发表里（closure 缺这一行？）也不是 shim 桩 EA ⇒ 响亮停（比较数未记（缺省档；开 --profile 复现）；表 35345 项）
```

**怎么读这一份**（只陈述读数与判据，⛔ 不下"事故已经解释清楚"的结论）：

- 最后表项 `00419260 / 00419290` = `lift_table.inc` 里 `sub_419260` 的两个入口
  ⇒ 被拒的 EA **落在两块之间**（块中部 EA）。这与 `.tmp/ea419261/plan.md` 的静态结论一致。
- `[engine+0xA52F4]` = **`00419260`**（opcode 0x96 的 handler 槽）—— 这一格**没有**被写坏；
  与静态审计"槽值只可能是 plain `0x419260`"吻合。⇒ 现场把"槽被写坏"这一支**排除**在这一次里。
- 最后一个 shim = `kernel32!GlobalAlloc` → 交回 `00414DC2`（**不是**那个坏 EA）
  ⇒ 这一次不是"shim 交了怪 EA"。
- 环里**真的出现过** `src=lift_dyn`（`7FFE1194` / 桩页 EA）⇒ 那个 relaxed 标记是活的、
  不是死代码；`src=other` 的最后一格是**注入**（probe 改 `ea`），如实标了 `other`。
- 这一份是**人造**停点（EA 是注入的），所以它的 **`src=other` 与 `insns` 不构成"事故现场"**；
  它证明的是**诊断面工作**（7 段都在、格式可读、"最近表项"能指出块中部）。

**环关（退路）也验过**：`AMAYUI_DISPATCH_RING=0` + 同一注入 ⇒ 环那一段打
`派发环：**已关**（AMAYUI_DISPATCH_RING=0）⇒ 没有派发来源可看；其余各段照打`，
其余 6 段一字不差（`.tmp/disp-diag/dump-ringoff.err`）。

---

## 4. 回归（具名 5 条）

```bash
ctest --test-dir out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome)$' --output-on-failure
```

读数（恢复 dev 配置后的最终树）：

```
1/5 Test  #14: seh-boundary ........  Passed  0.83 sec
2/5 Test  #23: proto-dabi .........  Passed  0.44 sec
3/5 Test  #24: sync-call ..........  Passed  0.45 sec
4/5 Test #114: proto-rep-lifted ...  Passed  0.44 sec
5/5 Test #127: lift-shim-outcome ..  Passed  0.45 sec
100% tests passed out of 5   (Total 2.63 s)
```

**为什么是这 5 条**：它们正好覆盖我动的三条执行面 —— `lift_abi.cpp`（`lift_dyn` 的 miss 标记 +
两个 proto 停点）/ `aot_dispatch.cpp`（`tableNeighbors`，**与派发共用同一份表源**）/
`aot_run.cpp`（`pumpSeh` 与派发循环的形状；`seh-boundary` 直驱、`sync-call` 与 `proto-dabi`
走 `callGuestSync` / `lift_proto_step`、`proto-rep-lifted` 走生成物夹具、`lift-shim-outcome` 走
`lift_shim` 的四类出口）。**没有跑全量 CTest**（§18：改什么跑什么）。

**源码形态守卫**（也只看我动到的文件面，`node --test`）：

| 守卫 | 结果 |
|---|---|
| `tools/test/aot-boundary-shape.test.mjs`（块边界纯度 + 自探针） | **全绿**（环写在 `cpu_.eip = ea` 旁，未碰禁用词；正白名单仍在） |
| `tools/test/lift-instrument-gate.test.mjs` | **全绿**（OFF 档 `--profile` / 帧体门一行没动） |
| `tools/test/aot-arm-shape.test.mjs` | **全绿**（无 override 标识符回来） |
| `tools/test/aot-token-shape.test.mjs` | **全绿** |
| `tools/test/lift-abi-shape.test.mjs` | ⚠ **2 条红 —— 但这是基线就红**：把 `lift_abi.cpp` 单独 `git stash` 回 HEAD 再跑，「`::kLiftHalt` 应恰好 2 处，实际 3 处」与「`cpu == nullptr` 2 处」**同样红**。⇒ 与本次改动无关（本次没有加任何裸指针判空 / `kLiftHalt` 分支）；没有为让它绿而放宽判据（§9 反模式） |

---

## 5. 没做 / 诚实边界

1. **OFF 产品档只验到"编出来 + 成本 + 字符串在"**：OFF 构建产物（测量窗口那一刻的
   `out/libamayui-core.dylib`）里 `[dispatch]` / `AMAYUI_DISPATCH_RING`
   字符串都在（`strings out/libamayui-core.dylib | rg -c '\[dispatch\]|AMAYUI_DISPATCH_RING'` = **17**，
   读数取自 OFF 构建完成之后、重配回 dev 之前），
   但那条人造 decode-error 的 route（`LIFT_PROTO_DABI_PROBE`）**只在 dev 档存在** ⇒
   **OFF 二进制没有跑出过真实 dump**。dump 的**内容**是在 dev 档验的（同一份代码、不挂 `kInstrument`）。
2. **proto 面（C）没有运行期取证**：`lift_proto_sync_lost(cause == 1)` / `lift_proto_sync_not_dabi`
   两条调用点在编译期过、在 `proto-dabi` / `sync-call` 用例里**钩子是空的**（那些 exe 没有 `AotHost`，
   `liftDispatchDump == nullptr` ⇒ 直接返回）。本次**没造出**一次真实的 `kProtoNotDispatched` 停点
   ⇒ 那一条只到"编译 + 代码路径 + 缺省零成本"。
3. **`frames` 段**：人造停点发生在第一次 Present 之前（`frames=0`）—— 现场照打，但没有"带帧号"的样例。
   想带帧号得让注入点落在 boot→TITLE 那一帧之后（~7.3e8 条指令，~100 s 量级），本轮没花这个时间。
4. **`tableNeighbors` 的"邻项"是表源二分，不是哈希槽枚举**：内容与哈希表逐项相同（同一个 `.inc`
   展开），⛔ 不扫 131072 个槽。若以后 `aot_dispatch.cpp` 表源被换掉（不再升序），
   `static_assert(tableIsSorted())` 会先红 —— 那是这条诊断的前提，不是它的判据。
5. **`[0055E1BC] + 0xA52F4` 的读取门槛与任务书不同（显式偏离）**：任务书写"**若** `[0x0055E1BC]`
   落在 `.text` 的代码指针范围，再读"。实测 engine 是**堆对象**（`0x008017E0`，启动 readout 的
   `skip-logo : applied @ T_Command=0x008017E0` 同一值）⇒ 按字面执行这一格**永远读不到**。
   现在的做法：把"可执行节 / 堆区间"的**落点分类打出来**，读不读只由"槽地址已提交"
   （`GuestMemory::committed`）决定。⛔ 仍然是**只读 + 只打值**，不声称那个槽"该不该是 0x419260"。
6. **`lift_dyn` 的 `src` 是一次提示**（`std::atomic<uint32_t>` relaxed）：音频 feeder 的第二上下文
   也会写它 ⇒ 主循环那一格 `src` 文字**可能**被标成 `lift_dyn`。只影响诊断文字，不改任何语义。
7. **一次性 latch 没被"两次停"触发过**：`dispatch_dump_done_` 保证一个 run 只打一份，但没有造出
   "先 proto 停、再 decode-error"的双停场景 ⇒ 那条只到代码层。
8. **构建树状态**：`out/` 交回**原来的 dev 配置**（`LIFT_INSTRUMENT` / `LIFT_DEV_CONTROL` /
   `LIFT_WATCH_BUILD` / `LIFT_BUILD_TESTS` 全 ON），因为它本来就是这个状态（任务书写的"OFF 产品档"
   与实测不符：`out/CMakeCache.txt` 四个开关当时全 ON）。产品档只在测量窗口里临时存在
   （重配 → 全量建 1m49.5s → 测 → 重配回 ON → 全量建 2m12.4s）。⛔ 全程没碰 `out-user/`。
9. **`--log-level info` 的那个读数**：dump 的 `表 N 项` 与 `decode-error` 的 `detail` 同源
   （`tableSize()`），本次两处都是 **35345**，与用户现场的"表 35345 项"逐字对上。

---

## 6. 复跑（全部只读 / 可重建）

```bash
# 5 条具名回归
ctest --test-dir apps/emulator-lift/out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome)$'

# 人造 decode-error 的现场（dev 档）
cd apps/emulator-lift
LIFT_PROTO_DABI_PROBE=../../.tmp/disp-diag/probe-decode.txt ./out/amayui-cli \
  --game-dir ../../links/install --appdata ../../.tmp/disp-diag/appdata-dump2 \
  --present headless --skip-logo --audio off --log-level info
# 环关（退路）：再加 AMAYUI_DISPATCH_RING=0

# 成本（OFF 产品档；每次空 appdata；交错 3 对）
bash .tmp/disp-diag/measure.sh

# 源码形态守卫
node --test tools/test/aot-boundary-shape.test.mjs tools/test/lift-instrument-gate.test.mjs \
            tools/test/aot-arm-shape.test.mjs tools/test/aot-token-shape.test.mjs
```
