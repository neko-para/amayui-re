# AOT · S7（结构翻译）的降级普查与一条被回退的放宽

> 读数日期 2026-11-22（实验）/ **2026-11-24（合并，提交 `53d438c`）** / win32 / dev 车道。
> 口径：`RelWithDebInfo`、缺省 AOT 形状 `split8-O2-lto-abi`、同一份 PE 与同一闭包（单元根 **10,980**）。
> 原始记录（gitignored，未入库）：`.tmp/lift-opt/report.md`（第一轮实测）· `.tmp/s7-indirect/report.md`
> （合并轮：先红/后绿、A/B 全表、开关验证）· `build-01.log` / `build-all-s7.log` / `build-02.log`。
> ★ **放宽已入库并缺省开启**（`LIFT_S7_RELAX_INDIRECT`，ON；`-D…=OFF` 时 8 份 `.ll` 与放宽前逐字节相同）。
> `lift_struct.cpp` 现在有 `espAdd()`，`②-a` 不再"有间接 `call` 即整单元判死"。
> **接受条件（形状级差分 `lift-s7-indirect`）已满足** —— 见 §5。

## 0 怎么跑

**生成期**（判据读数与降级清单都在 `lift-gen` 的 stderr；`--closure-gate` 由 CMake 的生成步骤传入）：

```bash
cd apps/emulator-lift
cmake --build --preset windows-x64 2>&1 | tee ../../.tmp/lift-opt/build.log
rg '\[S7 criteria\]|\[S7 criteria/site accounts\]|\[S7 downgrade\]' ../../.tmp/lift-opt/build.log
```

`lift-gen` 在生成那一趟打三行汇总 + **每个降级单元根一行**（`lift-gen: [S7 downgrade] <根> reason=… site=…`，
传染的再带 `contagious-from=`），最后一行 `total <N> unit roots are not structurable`。
增量构建不会重跑生成步骤 —— 要重跑就删 `out/aot/lift_aot.part*.ll` 或 touch 闭包输入。

**运行期**（30 帧定长；每趟用全新空 `--appdata`）：

```bash
# cwd = apps/emulator-lift
out/emulator-lift-aot.exe --present window --present-hidden --skip-logo --audio off \
    --max-frames 30 --game-dir ..\..\links\install --appdata <每趟新建的空目录>
```

- `frames : 30（present 计数；本臂 --max-frames=30）` 这一行自证帧数口径；
- `table lookups` 在停止摘要的 `table : … lookups=… hits=… misses=…`（`src/aot/aot_host.cpp:547`）；
- `dispatch : total=…（lifted=… shim=…）`、`insns :`、`region :`、`synthetic :` 同一段摘要；
- `boundary` **不在这份摘要里**：它是窗口 profile 的桶，读数形如 `boundary : … ms` + `iter=`；
  `boundary ns/派发 = boundary_ms × 1e6 / iter`。窗口档的采集脚本是 `.tmp/lift-opt/measure.ps1`
  （`--profile` + 一个 boot→TITLE 窗口 `.tmp/lift-opt/lift-opt-boot.plan`，每配置 5 趟取中位）。

## 1 判据是什么

S7 问的是**单元根能不能一对一结构翻译**：guest `call` → 宿主 `call`、guest `ret` → 宿主 `ret`。
前提是"guest 栈上那一格返回地址 ↔ 宿主栈上的返回地址"一一对应 —— 这只能**按函数**判定，判据在
`apps/emulator-lift/src/aot/lift_struct.h`：

| # | 判据 | 锚 |
|---|---|---|
| 1 | `esp` 全程可静态跟踪（`push/pop`、`add/sub esp,imm`、`mov esp,ebp`、`lea esp,[esp/ebp+k]`、`leave`；`call` 的栈清理按被调方 `retn imm16` 建模） | `lift_struct.h:13-16` |
| 2 | 没有任何指令写"返回地址那一格"（`[esp+0]` / `[ebp+4]`，语法判据） | `:17-20` |
| 3 | 无动态返回：每个 `ret` 站点的 `esp` 偏移必须是静态已知的 **0** | `:21-22` |
| 4 | **无间接 `call reg/mem`**（这些站点要落 `lift_dyn`） | `:23-25` |
| 5 | 所有静态 callee 都是已知的已发射单元（表外 / 被丢弃 ⇒ 不可证明） | `:26-27` |

**传递闭包**（`lift_struct.h:29-33`）：`structured(F) = selfOk(F) && ∀C∈callees(F): structured(C)`，
按不动点从"自身不过"的集合反向传染（单调递减 ⇒ 必收敛），降级清单带原因。
**单调可回退**（`:35-36`）：任何没能转换的站点保持原语义 —— 非结构化臂逐块回 `ret i32 <EA>`，
由 trampoline 接（AOT 臂里**没有解释器**可回退，所以"回退"是回派发器，不是回解释器）。

实现：`analyzeStructure`（`lift_struct.cpp:243`）= `②-a` 语法判据（`:283-316`）→ `②-b` esp 数据流
（`:318-411`，`Ret` 的 `esp==0` 判据在 `:362-370`）→ `③` fixpoint（`:452-472`）→ `④` 站点账（`:479-526`）。

## 2 降级普查

放宽前一次生成的全量降级清单：**5,637 个降级单元根**。把每个根的 `contagious-from=` 链
**追到自身不过的那个根**、按它的原因分组：

| 首因（追到根） | 单元根 | 占降级 | 自身 / 传染 | 例（EA） |
|---|---:|---:|---|---|
| **间接 `call`** | **4,300** | **76%** | 1,682 / 2,618 | 单元根 `004E8C21`（站 `004E8C57`）；最大来源根 `004E73EB` · `004E8A6E` |
| 动态返回（`ret` 的 esp 不可知 / 非 0） | 1,201 | — | 653 / 548 | —（本轮未记 EA） |
| 可变长栈 | 104 | — | 31 / 73 | — |
| 写返回槽 | 32 | — | 14 / 18 | — |
| 表外 callee | **0** | — | 0 / 0 | — |

> 104 / 32 的"传染"数由总数减自身得出（报告只给自身数）。**降级根最大来源** = `contagious-from=`
> **直接**指向它的降级根数（一跳、不含自身、不含传递）：`004E73EB` **614** 条、`004E8A6E` **180** 条。
> 分组口径在 dev 的 `build-01.log` 降级清单上复核过：**5,637** 行按上法正好分到 4,300 / 1,201 / 104 / 32 / 0。

⇒ 间接 `call` 一条占掉约四分之三；其中 2,618 个根自己是干净的，只是**调用图上有它**。

## 3 放宽了什么（已入库，`53d438c`）

只放宽**判据 4**，而且收窄成"可证"：

> 间接 `call` 之后把 `esp` 标成**未知**（⛔ **不假设** callee 的 `ret imm16` 清理字节数 —— 那才是不能证的东西）；
> 只有当函数自己**可证明地**把 `esp` 重建回入口值（`mov esp,ebp` / `leave`，且 `ebp` 自入口起可跟踪）时，
> `ret` 的 "esp == 0" 判据才成立。

配套（**前提，不是装饰**）：`kUnknown` 参与算术必须仍是未知（新增 `espAdd()`）。旧代码里
`kUnknown + 4` 会变成一个"看着已知"的偏移（判据假绿），而且是有符号溢出（UB）；
间接 `call` 之后紧跟 `push` / `add esp,imm` 正是常见形态，所以这条守卫必须先有。

**为什么语义不变**：发射器的间接 `call` 是 `%r = call i32 @lift_dyn(...)`（**2026-11-24 起不再带
`tail`** —— D3：`%r` 紧接着被 `emitCallReturnCheck` 的 `icmp` 使用，该点本来就不是尾调用）紧跟
`emitCallReturnCheck(%r, resume)`；`%r != resume` 的兜底是 `ret i32 %r`（原样上抛给 trampoline），
与今天的 `ret i32` 出口逐位相同；而 `emitRet` 在结构化与非结构化单元里发的是**同一条 IR**。
⇒ 放宽只改变**调用点**用宿主 `call` 还是 `ret i32 <目标>`，不改变任何单元的出口语义。

## 4 读数

### 4.1 生成期（同一份 PE、同一闭包）

| 读数 | 放宽前 | 放宽后 | Δ |
|---|---:|---:|---:|
| 单元根 | 10,980 | 10,980 | — |
| 自身通过 | 8,600 | **9,533** | +933 |
| **可结构化** | **5,343** | **6,411** | **+1,068（+20.0%）** |
| 传染降级 | 3,257 | 3,122 | −135 |
| 首因 间接 call | 1,682 | 703 | −979 |
| 首因 动态返回 | 653 | 696 | +43 |
| **宿主 `call` 站点** | **1,572** | **2,967** | **+1,395（+89%）** |
| 其余派发站点 | 18,499 | 17,104 | −1,395 |
| `ret` 站点（在可结构化单元内） | 1,863 | 2,234 | +371 |

★ 读数口径：`lift-gen` 的 `[S7 结构翻译]` 与 `[S7 criteria/site accounts]` 是两套措辞，个别站点数会差个位数；
本文（与报告）一律取 **site-accounts** 那一行。

### 4.2 运行期（30 帧定长 + 窗口 profile，同一负载）

| 读数 | Phase 1 | Phase 1 + S7 | Δ |
|---|---:|---:|---|
| `table lookups` | 40,822,828 | **40,697,791** | **−125,037（−0.31%）** |
| `lift_dyn lookups` | 13,888,190 | 13,910,314 | +22,124 |
| `insns` | 804,666,097 | 805,640,407 | +0.12%（**不作判据**） |
| `boundary`（boot 窗口 5 趟中位） | 11.320（交错 A/B 的 B 臂）/ 11.768（串行序列） | **11.412**（极差 11.227–11.443） | −0.36 ns/派发（噪声内） |

**五项指纹逐位相同**：`exit 0` · `frames 30` · `stop @ 00498AE4`（max-frames，Present）·
arena `in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6691` · `table misses 0` ·
`synthetic 定时器回调=0 续延=18 SEH(0/0/0)`。

门禁：`ctest --test-dir out --output-on-failure` ⇒ **137/137**（331.8 s）；`pnpm test` ⇒ **614 pass / 0 fail**。
⚠ 时点口径：那趟全量 `ctest` 是在 `host_window` 那条 `MessageFilter` 改动**之前**的形态上跑的；
改成 POD 之后只编过 `emulator-lift-aot` 目标，全量没在新形态上重跑（报告 §4.2 自记）。

⚠ **读数方法学**（报告 §7）：本机同时跑着另一条车道的 exe 时，同一份二进制全线慢 **15–25%**，那一轮全部作废。
⇒ 可信的只有两类：**交错 A/B 的配对差**（同时间窗内交替跑 A/B）与**同一轮 5 趟内部**的相对关系；
跨轮的**绝对值**含机器漂移，只当方向参考。

### 4.3 放宽**没有**解锁的东西

`FELLOW` 主循环 `00412290` 仍因 `004E8C21` 传染而降级，而 `004E8C21` 自身仍是「间接 `call`」
（site `004E8C57`）—— 它在那条间接 `call` 之后**没有**可跟踪的帧恢复，本次的"可证"放宽**结构上**管不到它。
`004BBAB0` 同理（卡 `004B60C0`）。⇒ 任务书估的 **85–105 ms** 没有拿到：新解锁的 1,395 个宿主 `call`
站点几乎都是冷代码（CRT 辅助函数一类），本负载上只值 −0.31% 派发。

**2026-11-24 合并轮的复核**：`004BBAB0` / `00412290` **仍未解锁**（`004B60C0` / `004E8C21` 没有可跟踪的
帧恢复）—— 上面的判断不变；`004B5230` 在放宽**之前**就已结构化（不是这一单的功劳）。本单真正新解锁的是
`004E73EB`（**614 个直接传染源**）与 `004E8A6E`（180）—— 这两个才是 +1,395 个宿主 `call` 站点的来源。

### 4.4 合并后的运行期读数（SAVE11，4 对交错 A/B；2026-11-24）

| 读数 | 放宽前 | 放宽后 | Δ |
|---|---:|---:|---:|
| `iter`（派发次数，8 s 窗口） | 56.35 M | **51.07 M** | **−9.4%** |
| `insns/iter`（派发密度） | 21.18 | **23.64** | **+11.6%** |
| `lift` ns/guest 指令 | 1.4823 | 1.4421 | −2.7% |
| 点击大帧（≈151 M insns） | 267.3 ms | **210.2 ms** | **−21.4%（4/4 同向）** |
| boot 帧 | — | — | 持平 |

⚠ 这里的 267.3 是**本单自己的 A 臂**（与 §4.2 的 2026-11-22 数值不同批次，⛔ 不要跨批比绝对值）。
五项指纹（`exit` / `stop @` / arena / `table misses`）逐位同；`ctest` 140/140。

## 5 接受条件已满足（2026-11-24）：`lift-s7-indirect`

上一轮"不收"的三条理由，这一轮逐条回应：

1. **收益**：上一轮在 30 帧定长负载上只有 −0.31% 派发；这一轮在**真正的 FIELD 点击帧**上是
   **−21.4% 墙钟（4/4 同向）**、派发 **−9.4%**、密度 **+11.6%** —— 因为点击帧的派发密度远低于 FELLOW
   的定长负载，S7 的覆盖面在这里才兑现。
2. **论证对不上**（D53 的"宿主帧在那次尾调用里没了"）：已由 **D3** 修正 —— 那个调用点本来就不是尾调用
   （`%r` 被 `icmp` 使用），所以 `tail` 标记是错的，已改回普通 `call`；D53 的前提不再需要"重新证明"，
   而是被**代码事实**取代。
3. **缺形状级差分**：已补 **CTest `lift-s7-indirect`**（默认档）：夹具 = 单元内有间接 `call` + callee 用
   `ret imm16` 清字节 + 函数自己用 `mov esp,ebp` / `leave` 恢复帧；断言 ① 该单元被判 **structured**、
   ② 与 `Machine` **逐位相同**。**先红后绿**：放宽前 ① 红 3 条（`structurable=1` / `ret in structured=1` /
   有 `downgrade 00452FA0`），放宽后 22/0 全绿。
   `-DLIFT_S7_RELAX_INDIRECT=OFF` ⇒ 8 份 `.ll` 与放宽前**逐字节相同**、用例复红（回退是硬的）。

⇒ **裁决：收**（`53d438c`，缺省 ON）。仍然成立的一条：**判据 4 的放宽不等于主循环解锁** ——
`004BBAB0` / `00412290` 还卡在没有可跟踪帧恢复的那条间接 call 上，要再往下走是另一单。

## 6. `leave` 的 esp 模型：查清了 —— 是三条偏差，且**没有**错编译

读数日期 2026-11-22 / 主树 `E:\Projects\amayui-re`（HEAD `a6674dc`）/ 生成期口径同 §4；完整取证在
`.tmp/leave-model/report.md`（gitignored：三趟 stderr、`structured` 清单、11 个风险单元的反汇编窗口）。
**§4 里"这 63 个靠偏差才通过、真 esp 是入口+4"的推断被证伪**。

1. **那 63 个单元在 `ret` 处的真 esp 是入口 +0**：把模型按 Intel 改对（三处一起补）重跑，它们
   **63/63 仍然自证通过**（可结构化 5,343 → 5,335，掉的 8 个与这 63 不相交）。
2. **偏差是三条，不是一条**：`transferEsp` 里 `push ebp` / `pop ebp` 也被"目的操作数是 EBP"分支
   （`lift_struct.cpp:163-191` 的 `if (isEbp32)`）截走 —— 只把 `ebp` 置 `kUnknown`、**不动 esp**。
   于是标准帧上 `push ebp` 漏的 −4 与 `leave` 漏的 +4 **成对抵消**（`mov esp,ebp; pop ebp` 尾声同理）。
   机械核对：234/234 个含 `leave` 的单元，`leave` 命中的 `ebp` 都是"`push ebp` 紧接 `mov ebp,esp`"。
3. **真正"靠偏差"的集合 = 11 个（8 个进 `structured`）**，形态全是 `… pop ebp; ret [imm16]` 的
   **共享尾声块**（单元根在函数中间）。它们的 `ret` 处真 esp 确实是**入口+4**，但那 4 字节正是返回槽
   （入口 esp 指"保存的 ebp"那一格）⇒ **弹对了**。4 个在 `closure.txt` 里是 `why: indirect-entry`、
   2 个有跳表证据 ⇒ 不是死代码；但即使执行也对。
4. **对当前 HEAD 没有潜伏错编译**，三重证据：
   - **集合**：base 与 full 的可结构化差集只有 8 个，且它们**不是任何宿主 `call` 的靶子**
     （宿主 `call` 站点 1,572 → 1,572，一个没变）；
   - **产物**：full 模型生成的 8 份 `.ll` 与 base **逐字节只差 header 的两处计数器**（每份 4 字节；
     总字节 132,744,647 相同）⇒ 发射物等价；
   - **设计**：`emitRet` 在 structured / 非 structured 里发**同一条 IR**（`lift_gen_emit.cpp:1952-1967`），
     弹出的永远是**真 guest 栈那一格**；`structured` 只影响**调用点**，而宿主 `call` 后**必带**
     `emitCallReturnCheck`（`:1857-1879`）：`%r != resume` ⇒ `ret i32 %r` 上抛 ⇒ trampoline 按 `%r` 派发。
     ⇒ 判据错了最多**多一次派发**，不会把错值当返回地址。

### 6.1 修法：三条一起补，⛔ 不要只补 +4

**裁决（2026-11-23）：不修。** 行为已经正确、发射物逐字节等价 ⇒ 收益 0；这是"把证明做对"的整洁性改动，
只在将来真要动 S7 判据（间接 `call` 放宽 / "单元根必须是函数入口"）时一并做。⛔ 唯一不许做的是"只补 +4"。
下面的表留作那时的手册。

| 模型 | 自身通过 | 可结构化 | 宿主 `call` 站点 | 8 份 `.ll` 总字节 |
|---|---:|---:|---:|---:|
| 现状（三条都漏） | 8,600 | 5,343 | 1,572 | 132,744,647 |
| **只补 `leave` 的 +4** | 8,393 | **5,280（−63）** | **1,498（−74）** | 132,729,477 |
| **三条一起补（Intel 正确）** | 8,589（−11） | 5,335（−8） | **1,572（0）** | **132,744,647（相同）** |

⇒ 只补 +4 是**坏改动**（63 个正确单元失格、少 74 个宿主 `call`、IR 少 15,170 B）；三条一起补是
**中性改动**（−8 个单元、零发射差异），价值在**把证明做对**，不在提速。

### 6.2 不随本单收的两件事

1. **"单元根必须是函数入口"**：会把上面 11 个合法共享尾声判死，还牵动一大批 soft root
   ⇒ 要**单独立项、单独读数**，⛔ 不要和 6.1 一起收。
2. 其余四类降级（动态返回 / 可变长栈 / 写返回槽 / 表外 callee）的进一步放宽。

## 7 复现

```bash
# ① 放宽前的生成期读数（在主树跑即可：主树就是这个形态）—— 复现 §4.1 左列
cd apps/emulator-lift
cmake --build --preset windows-x64 2>&1 | tee ../../.tmp/lift-opt/build-01.log
rg '\[S7 criteria\]|\[S7 criteria/site accounts\]' ../../.tmp/lift-opt/build-01.log
rg '\[S7 downgrade\]' ../../.tmp/lift-opt/build-01.log > ../../.tmp/lift-opt/s7-degrades.raw.txt

# ② 放宽后的读数（★ 在 dev 车道 `E:\Projects\amayui-re-dev` 里跑：patch 与实验日志都在它的 .tmp 下）
cd E:/Projects/amayui-re-dev
git apply .tmp/lift-opt/s7-relax.patch
cd apps/emulator-lift
cmake --build out --target emulator-lift-aot 2>&1 | tee ../../.tmp/lift-opt/build-all-s7.log
rg '\[S7 criteria\]' ../../.tmp/lift-opt/build-all-s7.log
cd ../.. && git apply -R .tmp/lift-opt/s7-relax.patch        # 收工：回退

# ③ 运行期 30 帧指纹（从仓根起；每趟新建空 appdata）
cd apps/emulator-lift
out/emulator-lift-aot.exe --present window --present-hidden --skip-logo --audio off \
    --max-frames 30 --game-dir ..\..\links\install --appdata ..\..\.tmp\lift-opt\appdata-mf-1

# ④ boundary ns/派发（窗口档，5 趟）
pwsh -File ../../.tmp/lift-opt/measure.ps1 -Tag s7-1

# ⑤ §6 的 esp 模型三趟（base / 只补 leave+4 / 三条一起补）—— 探针是**临时的**，收工要还原
#    改动点：lift_struct.cpp 的 Leave 分支（esp = ebp → ebp+4）与 `if (isEbp32)` 两个分支
#    （push ebp 要 esp −4、pop ebp 要 esp +4；现状两处都只把 ebp 置未知）。
#    每趟只改 `[S7 criteria]` 与生成物，跑完 diff 两趟的 out/aot/lift_aot.part*.ll：
cmake --build out --target emulator-lift-gen 2>&1 | Tee-Object ..\..\.tmp\leave-model\full.log
#    判据：三处一起补 ⇒ 8 份 .ll 与 base **逐字节只差 header 两处计数器**（总字节相同）；
#    只补 +4 ⇒ host-call 1,572→1,498、IR 少 15,170 B（⇒ 坏改动）。
```

> ③ 的 flag 按本轮同一套口径写（日志自证 `frames : 30 … 本臂 --max-frames=30` 与 `present … window=hidden`）；
> 二进制不回显 argv。④ 的 `measure.ps1` 采集的是 **boot→TITLE** 窗口，不是 FELLOW 切换帧
> （`saves/` 多了 SAVE10 之后旧配方点空，报告 §0）。
> `.tmp/lift-opt/**` 与 `.tmp/leave-model/**` 是本地实验记录（gitignored）：patch、清单与日志都**不是入库件**。

## 8. 2026-12-01 · 通用 no-ret 放宽（缺省 ON）

**规则**：③ 的传递闭包里，`unit_ret[root].has_ret == false`（该单元没有 guest `ret`）时只要求
`selfOk`，**不要求 callee 全 structured**。理由：它永远不会把控制权还给 guest caller，D53 的
“caller 宿主帧没了 ⇒ 自己的 ret 不能落宿主 ret”前提不适用。实现 = `lift-gen` 的
`--noret-relax`（缺省）/ `--no-noret-relax`（回退）；OFF 的 8 份 `.ll` 与改动前逐字节相同。
**2026-12-01 的 host fault 已归因到 `GuestToken` 令牌外 `GuestHeap::alloc`**（`REQ-01M7SAHRTGZ760B35CQXASXT0R`；
崩溃栈没有 `_lift_cc_*` 帧，5,312 个 lifted-call 站点 0 个缺 `icmp`）⇒ 与 no-ret 无关，缺省保持 ON。
新开的重合单 `REQ-01M8R3ETJ451FNDEFPGP4VB2M6` 已按重复/归因关闭。

**读数**（mac，2026-12-01；生成期 + `place` 单帧 A/B）：

| 量 | OFF | ON |
|---|---:|---:|
| `structurable` | 6,411 | **7,349** |
| `host-call` 站点 | 2,967 | **4,018（+1,051）** |
| `004122E0` 宿主 call | 0 | **29**（`4B5230`/`404C20` 两对热站点） |
| `place` 窗口 `iter` | 10,359,482 | **6,665,141 / 6,619,865（−35.7% / −36.1%）** |
| `insns`（⑤ 整帧） | 309.34 M | 309.92 / 309.33 M（稳定） |

`4B5230` / `404C20` 在 ON 的 `dispatch-top` 里完全消失；墙钟 532.9/553.9 ms vs 590.2/553.3/564.3 ms
（设备被第三方构建占满，只作方向）。**Bazel 空闲后的 clean A/B**（run-7 OFF pre/post 2.78/5.02；
run-8/9 ON pre/post 2.46/1.96、1.96/2.63）：

| run | 二进制 | `place` wall | `iter` | `insns` | `lift` | `boundary` | `shim` |
|---|---|---:|---:|---:|---:|---:|---:|
| 7 | OFF | 568.909 ms | 10,844,219 | 279.94 M | 62.1% | 34.6% | 2.2% |
| 8 | ON | **501.930 ms** | **6,966,918** | 281.34 M | 61.2% | 35.9% | 2.1% |
| 9 | ON | **502.661 ms** | **6,958,975** | 281.07 M | 60.6% | 36.4% | 2.2% |

⇒ clean wall **−11.7%**（⑤ 整帧 585.7 → 521.3/522.0 ms，−11.0%）；`iter` **−35.8%/−35.9%**；
`insns` +0.4–0.5%（在 ⑤ 的 1.3% 离散内）；`boundary` 份额仍 ~35–36%。run-7 的 post-load 5.02
（Bazel 在末尾又起）⇒ OFF 的 568.9 ms 可能略偏高，wall 是方向性读数；`iter`/`insns` 是计数。
守卫 = CTest `lift-s7-noret`（合成 3 单元，OFF 红 / ON 绿）+
`mutate-check --match s7-noret`；需求单 `REQ-01M8QYD56FME3SM4KWRCZMZV4X`（done）。

**残留**：`4BBAB0`（`4B60C0` 的寄存器间接 call，要指向分析）与 `41284C`（opcode 间接派发）未覆盖；
宿主栈最坏深度未量（`--no-noret-relax` 是回退面）；`412290`→`4122E0` 的跨 component jmp 仍
`ret i32`（价值 0）。块级 `%st` 回填的保守子集实测只有 −0.7% store，低于 Gate，已 dropped
（`REQ-01M8QZ0XZ80SGYA67JYF11YNVM`）。

## 9. 2026-12-01 · 传染解除（删 `∀callee structured` 闭包，缺省 ON）

**放宽的是什么**：③ 的 fixpoint `structured(F) = selfOk(F) && ∀callee structured(C)` 里的**传递闭包**整段删掉；
发射器**按站点**的 `structuredRoot(owner)`（`lift_gen_emit.cpp` 的 `emitCall`）一字未动。
开关 `--s7-contagion-relax`（**CLI 缺省 ON**）/ `--no-contagion-relax`；API `analyzeStructure(..., bool = false)`。
`--no-contagion-relax` 时 8 份 `.ll` 与放宽前**逐字节相同**（`same=8 diff=0`）。

**为什么可以删**（`.tmp/aot-gpr-ssa/s7-poison/design.md`，`RELAX-SAFE`）：
- D53 写的理由（"caller 宿主帧在尾调用里没了"）**前提已被 D3 撤掉** —— `lift_dyn` 自 2026-11-24 起是普通 `call`；
- callee 的 `ret imm16`（`ret_cleanup`）**从来不是**这条条款的输入（②-b 的 call 记账不查 `structured`）；
- ⇒ 它实际防的是**成本**（宿主 call 快速通道会不会走空）。上抛链的 6 条不变量里 5 条早有守卫；
  第 6 条「宿主 call 深度」由本轮的 `LIFT_AOT_HOST_DEPTH_GUARD`（opt-in）覆盖。
- ⛔ 父级曾提的「callee `ret imm16` 唯一可定」方向反了：会丢掉 no-ret 刚解禁的那一类，且本语料 multi ret-imm = 0 实例。

**读数**（mac arm64 / RelWithDebInfo / split8-O2-lto-abi / 2026-12-01 / `4905783`）：

| 量 | 前 | 后 |
|---|---:|---:|
| `structurable` 单元 | 7,349 | **9,533** |
| `callgraph contagion` 降级 | 2,184 | **0** |
| `[S7 downgrade]` 总行 | 3,631 | **1,447** |
| 回派发器出口（序言） | 22,207 | **7,672** |
| ├ ret 宿主ret/回派发器 | 2,333 / 4,762 | 2,944 / **1,818** |
| ├ call 宿主call/其余派发 | 4,017 / 16,049 | **14,850** / 5,216 |
| └ jmp tail/lift_dyn/派发 | 1,520 / 492 / 1,396 | 1,520 / 492 / **638** |
| `__text` / 指令 | 14,251,284 / 3,571,103 | 14,782,572 / 3,703,925（**+3.73%**） |

**指纹（3 对交错）**：REIGN ④/⑤ 六项（`exit` / `frames` / `stop@00498AE4` / `table misses=0` /
arena `61,992,536·119,683,880·38`）3/3 逐位相同，④ `insns` 6 跑极差 **312（0.00011%）**；
FELLOW 6 窗五项逐位相同、窗口 `insns` 极差 **0.0016%**（⚠ FELLOW 唯一的 slow-frame 是 `n=1` 资产加载帧，
`insns` 0.55% 不稳定 ⇒ **不当指纹**）。

**`iter`（不作通过条件）**：REIGN `move` −36.11% / `place` −35.26%（3/3 同向）。
**墙钟**：该时段 loadavg 3.47–6.73（非独占），配对差 −10.7%…+27.9%、符号不稳 ⇒ **本机该时段不可判定**；
同期 `insns` 逐位相同说明差异是宿主噪声。⛔ 不把 `iter` 换算成墙钟。

**守卫**：CTest `lift-s7-contagion`（4 单元合成夹具 + 真闭包 witness `W(on) > 0`，实测 `W(off)=0 → W(on)=81`）；
`mutate-check --match s7-contagion` 红并点名 `s7-contagion/on` 与 `real-closure-witness`。
`lift-aot-host-depth` **只在 `-DLIFT_AOT_HOST_DEPTH_GUARD=ON` 的构建里注册**（缺省档 `-N` 命中 0）；
探针缺省 OFF ⇒ 默认档 `__text` 不付那 2.47 MB（探针 ON 档 17,257,356 B = +21.09%）。

**残留 / 未验**：
- **win32 `/W4 /WX` 未验**（本机 macOS）：MSVC 分支、`getenv/strtoull`、`/Ob2` 与探针的交互都没编过。
- **I6 深度读数只由实现者量过一次**（`depth` 最大 1,984 B vs 缺省上限 1 MiB ⇒ 528×；未第二人复算）。
- 设计原断言「今天不存在 structured→¬structured 的派发出口」**不成立**：本子图 OFF 档有 **19** 个
  （`jmp` 尾巴调用不进 `callees` 闭包）⇒ witness 写成 `ON > OFF`，不是 `OFF == 0`；成本论仍成立。
- call / ret 边界的 `%st` 物化仍是全量（→ `REQ-01M8RBYJ8JS54DCEJHEKD0M6E9` 的阶段 1b）。
