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

## 8 运行期 ESP 守卫（X，`LIFT_S7_RUNTIME_GUARD`）：2026-12-01

> 需求单 `REQ-01M8N2437D0YK0S3YMR0PCQCSP`（E2）的**重定义版**。合同（含宿主帧图、判据伪代码、
> 反例与 gate）是 `.tmp/e2/design.md`；gate 读数在 `.tmp/e2/gates.md`；本轮实施记录在
> `.tmp/e2/impl-report.md`（三者都是本地实验记录，⛔ 不是入库件）。

### 8.1 改了什么

判据 3（"`ret` 处 esp 必须静态已知且为 0"）里**只有"未知"这一半**被放宽：

- `ret` 处 `esp == kUnknown` 的单元不再判死 ⇒ 进 `ret_esp_unknown`，仍然可以结构化；
- 代价：**每一个**宿主 `call` 到它的站点都要在运行期验证
  `%r == resume` ∧ `%st.esp == 调用前 esp + C_expected`；
- `C_expected` 从**调用者自己的**栈调整推（`args` = 自最近一次 esp 基准重置以来压的实参字节；
  `call` 下一条是 `add esp,args` ⇒ cdecl ⇒ 0，否则 ⇒ `args`），并与 callee 的**唯一**
  `retn imm16` 交叉核对；对不上 / caller esp 未知 ⇒ **该站点不进表**、发今天的 `ret i32 <目标>`；
- 守卫失败路径 = **今天同一条** `ret i32 %r`（`emitRet` 一个字没改）；
- 顺带实现周期职责：结构化单元的 CFG **后边**（DFS 回边）上每 `K=4096` 条 guest 指令 yield
  一次（`cpu.insns & 4095 == 0` ⇒ `ret i32 <回边目标>`）；
- 开关 **缺省 OFF**；OFF 档 8 份 `.ll` 与本轮改动前**逐字节相同**（下面 8.2 有 sha256 证据）。

### 8.2 生成期读数（同一份 PE、同一闭包；`LIFT_S7_IAT=OFF`）

| 读数 | OFF（今天） | ON | Δ |
|---|---:|---:|---:|
| 单元根 | 10,980 | 10,980 | — |
| 自身通过 | 9,533 | **10,303** | +770 |
| **可结构化** | **6,411** | **7,610** | **+1,199（+18.7%）** |
| 传染降级 | 3,122 | 2,693 | −429 |
| 首因 间接 call | 703 | **0** | −703 |
| 首因 动态返回 | 696 | 629 | −67 |
| 宿主 `call` 站点 | 2,967 | **4,798** | +1,831 |
| 其余派发站点 | 17,104 | 15,273 | −1,831 |
| `ret` 站点（在可结构化单元内） | 2,234 | 3,639 | +1,405 |
| `ret_esp_unknown` 单元根 | — | **1,043** | — |
| 守卫表条目 | — | **885** | — |
| **真发出去的守卫**（宿主 call 站点） | 0 | **126** | +126 |
| 守卫回退（callee 未知 ret esp、站点无 `C_expected`） | — | **2,033** | — |
| 间接站点（callee 根未知 ⇒ 无法守卫） | — | 5,423 | — |
| 回边 checkpoint 站点 | 0 | **29** | — |
| `ret_esp_unknown` 不动点轮数 | — | 7 | — |

- **守卫成本 = 126 站点 / 今天 2,967 = 4.25%**（gate 红线 10%）。表内 885 条是候选，绝大多数落在
  "caller/callee 有一个不可结构化"或"站点本身发 `ret i32`"的位置，**不发任何 IR**。
- IR 体积：ON 八份合计 133,231,907 B vs OFF 132,867,807 B（**+364,100 B / +0.27%**）。
- **OFF 逐字节**：用改动前的二进制先生成一份基线（`.tmp/e2/baseline.sha256`），再用
  `-DLIFT_S7_RUNTIME_GUARD=OFF` 的新二进制重生成 ⇒ **8/8 相同**（命令见 8.6）。

### 8.3 目标单元**仍然**不可结构化（E2 的收益没有拿到）

```
00412290 ← 004E8C21 ← 004F5AE2 ← 004EE375 ← 004EE341 ← 004EE1EB ← 004F1230  可变长栈 @004F1248
004122E0 ← 00409400 ← 0045BE20 ← 0045B2B0 ← 004AC750  动态返回（ret esp 已知但 ≠ 0）@004AC7B4
```

- `004F1230` = `__SEH_prolog`：判据 1（esp 全程可静态跟踪）失败 —— X **没有**放宽这一类。
- `004AC750`：`ret` 处 esp 已知但非 0（= 现行闭包里某条静态 `call` 的 `retn imm16` 模型与实际不符）
  —— design 明确只放宽"未知"，**非 0 的已知偏移照旧判死**。
- ⇒ `00412290` / `004122E0` **都不在** `structured` 里 ⇒ 它们的 `call` 仍然发 `ret i32`
  ⇒ COUNTLINK 帧的 13.4 次/回合派发**一次都不会少**。E2 的"~50–72 ms、10.35 M → 3.95 M"**未达到**。
- X 确实吃掉了它该吃的那一类（首因 间接 call 703 → 0），新解锁的 1,199 个单元**几乎都是冷代码**
  （CRT 辅助 / 小包装），8.4 的运行期读数就是这条判断的量化。

### 8.4 运行期（60 帧定长、headless、同一负载；两臂 = 顺序重建 + 复制 exe）

| 读数 | OFF（`2a5dfb29…`） | ON（`bd8d3d60…`） | Δ |
|---|---:|---:|---|
| `exit` | 0 | 0 | 同 |
| `frames` | 60 | 60 | 同 |
| `stop @` | `eip=00498AE4`（max-frames · Present） | 同 | 同 |
| arena | `in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6667` | 同 | 同 |
| `table misses` | 0（entries=35222） | 0（entries=35222） | 同 |
| `dispatch total` | 11,168,079 | **11,159,041** | **−9,038（−0.081%）** |
| `lift_dyn lookups` | 971,051 | **953,134** | −17,917（−1.85%） |
| `insns` | 658,027,578 | 656,605,768 | −0.22%（⛔ 不作判据，见 §4.2 的同口径） |

**五项语义指纹逐位相同**（`exit` / `frames` / `stop @` / arena 三元组 / `table misses`）。
⇒ 机制本身**没有**引入语义回归；但 60 帧整体派发只降 **0.081%**，与"目标单元没解锁"一致。

### 8.5 周期职责：设计给的修法**不成立**（本轮最重要的否定结论）

- 回边 checkpoint 的落点是 `ret i32 <回边目标 EA>`，而 trampoline 的 `switch` **只覆盖
  `comp_.entries`**（单元根 + resume EA + 跳表入口）。实测：CFG 后边 **1,037** 条里
  **1,008 条**的目标**不是**可派发入口 ⇒ 发出去就是 `bad:` / 找不到执行源（**停机**，不是"多一次派发"）。
- 加了"目标必须可派发"的硬条件后只剩 **29** 条 checkpoint（2.8%）。
- **`0x4123F0`（COUNTLINK 的循环头）不是 entry EA**（8 份 `.ll` 里 `i32 4269040` 0 次、
  `lift_table.inc` 里也没有）⇒ design §5.2 的"在循环头加 checkpoint"**无法照字面实现**。
  要让那个循环有周期检查，得先把"循环头"变成可派发入口（闭包 / 派发表层面）——
  另一张单，不在 X 的范围里。
- 本轮的处理：**⛔ 不发明不可派发的 `ret i32`**（第一版实现就踩了这个坑：1,037 个 checkpoint 里
  1,008 个指向 trap；已修 + 加了一条 CTest 与一条变异钉住它）。

### 8.6 命令

```powershell
# 生成期（两档各跑一次；--out-dir 换成各自的目录）
apps\emulator-lift\out\emulator-lift-gen.exe --exe corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --roots apps\emulator-lift\aot\closure.txt --closure-gate --split 8 --split-prefix lift_aot `
  --out-dir .tmp\e2\on --ir-target-cpu x86-64 `
  --ir-target-features "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" `
  --intrinsics apps\emulator-lift\aot\intrinsics.txt --pin .tmp\e2\on\lift_pin.h `
  --table .tmp\e2\on\lift_table.inc --verbose     # [S7 criteria] / [S7 guard] / [S7 guard/emit]

# 切档（回退 = 一行）
cmake --preset windows-x64 -DLIFT_S7_RUNTIME_GUARD=ON    # 或 OFF
cmake --build out -- -j 8

# 运行期 60 帧指纹（两臂各一次；--log-level info 才有收口 readout）
out\emulator-lift-aot.exe --present headless --skip-logo --audio off --max-frames 60 `
  --time-limit 180 --log-level info --game-dir ..\..\links\install --appdata <每趟新建空目录>
```

### 8.7 没做 / 留给下一张单

1. **REIGN ④⑤ 的同档 A/B**（≥3 对交错、`--profile --profile-slow-frames 1000`）**没有跑**：
   8.3 的链已经证明目标单元不可结构化 ⇒ 那个窗口的派发**不会**降；8.4 的 60 帧读数
   （−0.081%）是替代证据。要把它做成正式读数，先解决 8.3 的两类判据。
2. `ret` 处 **esp 已知但非 0**（629 个单元）与 **可变长栈**（33 个）这两类没有放宽 —— 它们才是
   00412290 / 004122E0 的链尾。
3. 让循环头可派发（= 周期职责的前提）没有做。
