# C1b 设计增补 / 分批计划 · 独立复审

> 只读复审。未改产品代码 / docs / data/requirements / corpus / out；未构建、未跑生成器 / ctest / node test / 游戏、未 commit。只写了本文件。
>
> 复审对象：`.tmp/v13-c1b/plan.md`（484 行，作者 c1b-design-delta）
> 基线：当前工作树 HEAD `4d146a95`（含 `2dc5e6af` 不提升裁决、`35de63f5` 目标态文本修订；计划头部写的 `3c41e902` 已过时）。

## 结论

**GO-with-fixes。**

计划的总体方向忠实于 2026-12-16 用户裁决：不提升、`N_promoted=0`、保持 8,331 分量、不动 `closure.txt`、不造多入口 D 体、不保留 D 非 root 表行、不扩大 U 例外、外部非 root 目标生成期不 fail 而编译成运行期响亮停并点名 EA。目标形状的算术（8,327 D root + 168 U entry = 8,495 表行；8,331 个 entry 函数）与需求节点一致。M1–M7 的落法整体可成立。

但不能按原样开工 C1b-2+3，必须先修下面几处（见 `## must-fix`）：§5.5 的 13 个 `target.call.D.Local` 拆分被写成“可选诊断”，与 §5.5“应先加”自相矛盾且无法从已入库 C1a 数据得到；M2 的动态 call 明确把调用点返回地址写成了 `%ret_ea`（应为调用点 `ret`）；动态 ladder 经 `@g_` 返回时 9 槽来源/重装未写清；SEH 哨兵是正数不是负数；M5 对现有 mixed 跳表行为与 16 个 N 项的判断不实；既有 mutation `lift-emit-edges` 被遗漏；D 目标集脱离 `--proto-dabi*` 的激活方式未定义；计划引用的目标态 / C1 需求文本冲突已经由父级修好，不应再请父级重裁。

---

## 裁决落地核实

### 1. 忠实于裁决的部分（已核）

| 裁决项 | 计划落法 | 核实 |
|---|---|---|
| 不提升、`N_promoted=0` | §1.1.1、§1.2 e、M3 | 与 `data/requirements/01M9XM0V4ZXW7HK7TPBBHYTQXH.md:26-32` 一致；未 seed 76/83、未改 closure。 |
| 保持 8,331 分量 | §1.1.1–2，保留 473 个既有 promoted roots | 与 `c1a.md` root-origin 表一致；计划明确不删既有 promotion 机制。 |
| 不造多入口 D 体 | M1 一 root 一 host entry、M6 D 分量只有 root 表行 | 与 `LiftFn` 和 `aot_run.cpp:1209` 调用面一致。 |
| 不保留 D 非 root 表行 | M7 row builder：非 U 分量只加 root；U 分量加全部 entry | `writeAotTable` 当前确实遍历 `components[].entries`（`lift_gen.cpp:3523-3555`）；计划改到 row builder。 |
| 不扩大 U 例外 | 4 个 root / 4 组件 / 168 entry；不 mixed split | 4 roots 在 `lift_gen.cpp:4502`；168 = 5+3+17+143，见 `c1a.md:147` 与 `design-review.md:18`。 |
| U 例外表行 `@u_<root>` | M6/M7；`@lookup_entry` kind1 | 4 个 U 分量、168 行、根 4 行；算术成立。 |
| 不提升、外部非 root = 未知 EA crash | §1.2 e/f：生成期 fail 之外的目标编译成 `@lift_entry_miss` 停站点；运行期 status 1 / 宿主 miss 点名 EA | 方向正确；`lift_entry_miss` 当前不点名（`lift_abi.cpp:1869-1876`），计划要改。 |
| 已知 SEH/hook 入口 | 都在 4 U 例外内；`0x4BB51C` 仍在 `0x4BA890` entries | 与 `design-review.md:19`、`c1a.md §7.4` 一致。 |
| sync 回调 | 仅 kind0；kind1/miss ⇒ `lift_proto_sync_not_dabi`；`@lift_proto_step` miss ⇒ `lift_proto_sync_lost` | 与 `lift_abi.cpp:1580-1640`、`aot_run.cpp` 现有出口一致。 |
| 生成物符号 | 8,327 `@lift_d_` + 4 `@u_`；无 `@lift_cc_`/`@lift_old_`/`@lift_enter`（C2 后） | 与目标节点 `data/requirements/01M9TJXABC4XETHZWK6X9H229J.md:37-39` 一致。 |

计划 §1.4.1 把 N0 的 59 static-tail / 1 call-return / 6 call-return→Dropped 都纳入“外部非 table 目标 ⇒ 未知 EA 停站点”，生成期不 fail；动态 call/jmp 走 in-frame ladder，SEH 仍 host-pumped，sync 只接受 kind0。**这些与裁决没有解释分歧。** 只要 §5.5 的本地 call 问题为 0，就不需要用户重新裁决。

### 2. 仍需用户裁决的唯一情况

`target.call.D.Local` 的 13 sites / 11 distinct 中若有 **local-non-root**（静态 call 目标是同分量非 root 本地块，不是 self-root），当前 D body 没有本地 call/返回机制；这不是“外部进入 D 非 root”，也不是 promotion 能自动解决的问题。计划 §5.5 说停下报父级/用户，**这是正确的**；但必须真的先测出来（见下节）。

### 3. “目标形状仍可生成”的边界

- 对 N0 59/1、6 Dropped、动态 miss、SEH/sync 的未知落点：计划设计为停站点/宿主 miss，**生成期不 fail**，因此合成夹具和（C2 闭合后的）目标生成可以产形状。
- 仍然不能宣称现在可全量生成：
  - C2 覆盖未闭合（T0 口径 1,490 个非例外 skip），旧 U 体删除后这些分量无退路；
  - §5.5 的 13 个 Local 目标未分类；
  - 目标 D 集的激活方式（见 M3 must-fix）未定义；
  - 22 MiB / split=8 未实测。
- 结论：**形状关系成立**；“目标形状仍可生成”只在合成夹具、以及 C1b-1 诊断给出了 `local-non-root == 0` 且 C2 闭合后成立。计划已经承认后两点，不构成重复裁决。

---

## §5.5 硬前置

### 1. 13/11 不能从已入库 C1a 数据推出

- 入库数据只有站点/去重数：`docs/03-emulator/v13/c1-entry/c1a.md:579`（`target.call.D.Local | 13 | 11`）与 `docs/03-emulator/v13/c1-entry/logs/c1a/analysis-tables.md:44`；审计日志 `audit-1332.log:9743` 也只打计数。
- 分类实现把“本分量块”置于 root/entry 分类之前：`lift_gen.cpp:4617-4619`（`local = comp.blocks.count(t) != 0; local ? "Local" : ...`）。`comp.blocks` 含 root 块，因此 **self-root call 与 call 到本地非 root 块都记成 `Local`**。
- C1a 的 `samples` 表虽然填了，但 `printC1aSamples`（`lift_gen.cpp:5025`）只有定义、没有调用（`rg` 只命中定义），日志没有 11 个 target EA；不能从日志反查。
- 因此 **必须加只读诊断并重跑 audit**；这不是“可选”。

### 2. 计划表述自相矛盾，必须先改

- `.tmp/v13-c1b/plan.md:272` 写“**可选**诊断：…把 `target.call.D.Local` 细分为 self-root vs local-non-root”。
- 同文件 `:442`（§5.5）写“C1b-1 **应先加**只读诊断…若 `local-non-root > 0`…停下”。
- 两者必须统一为：**C1b-1 强制交付诊断（或单列只读诊断小批次）；C1b-2+3 不能在该读数出来前开工**。这是 C1b-2+3 的 gate，不是“可选”。

诊断至少要给出：13 个 site 的 site EA、target EA、source root、`target == comp.root`、`comp.blocks.count(target)`，以及 11 个 distinct EA 的 self-root/local-non-root 归类；同时给出 6 个 `call-return→Dropped` 的 EA（清单不难，但至少不是 N0 的误报）。光有“总数”不足以让实现者判断。

### 3. 若 `local-non-root > 0`，当前 D body 确实没有机制

- D→D 分支只接受目标在 `proto_dabi_eas` 里的 root：`lift_gen_emit.cpp:5598`（`const bool d2d = ... proto_dabi_eas.count(target) != 0`），并直接调用 `@g_<target>_s`（`:5622`）。
- 静态 guest call 的“非 D root”落点只有 `emitProtoCallGuest`（`lift_gen_emit.cpp:5993-6021`），它调用的是 U 体（当前 `genFunctionName(owner)`，目标态只剩 U 例外）；D 分量没有 U 体。
- D 体的 guest `ret` 是整函数出口：`dabiCommitAndReturn`（`lift_gen_emit.cpp:10789-10855`）以 `%ret_ea` 判定返回/BAIL，**没有局部调用栈**。把局部块直接 `br` 过去后，它的 `ret` 会从整个 D 函数返回，无法回到调用点。因此“本地 call 到本地非 root”不能靠现有 BAIL/resume 匹配解决；BAIL/resume 解决的是**调用返回地址在本地**（resume），不是**调用目标在本地**。
- 这不是 promotion 的问题，也不是“外部非 root crash”裁决覆盖的情况（目标是同分量内部已知块）。`local-non-root == 0` 则按 self-root 的普通 D→D 自调用处理；`> 0` 必须停下请父级/用户裁决（新控制流机制或别的明确决策），不能由 C1b 静默把它变成未知 EA 停站点。

**顺序结论：** 诊断必须在 C1b-2+3 之前；可以和 C1b-1 同批做（C1b-1 本身只读 + policy，不改发射），但 C1b-1 的交货单必须把它列为**强制**项。

---

## M1–M7 逐条核实

### M1 · Host D 入口的 BAIL 返回映射 — 基本成立

- 计划 §2 M1 引用的现 wrapper 行号与代码相符：`emitProtoWrapper` `lift_gen_emit.cpp:10947-11082`；HANDOFF 在 `:11000-11017`，BAIL 在 `:11020-11040`，`and i32 %st, 2147483647` 在 `:11039`，status 0 在 `:11046-11062`，其余 halt 返回 `-2` 在 `:11063-11080`。
- 新 `@lift_d_<root>` 直接 `call %GuestRet @g_<root>(%host, %mem, %ret_ea)` 而不经 `@lookup_entry`/`@lift_enter`，与设计方向一致；`%ea != root` 用 `@lift_entry_miss(host, %ea, 3)` 并返回 `-2`，不用 `llvm.trap()`，能点名 EA。
- 四支断言（0 / HANDOFF / BAIL / halt）能对应现代码；BAIL 必须返回 `status & 0x7fffffff` 而不是 detail，计划是对的。
- 需要补一句实现约束：新 host entry 先取 `%host = @lift_proto_host(%cpu)` 再判 `%ea`，确保 `lift_entry_miss` 收到有效 host；这与 `lift_entry_miss` 当前断言 `h.cpu != nullptr` 相容（`lift_abi.cpp:1869-1876`）。

### M2 · 动态 call/jmp 的 in-frame ladder — 方向对，但有两处行为级写错

**成立的部分：**

- 先读 target、call 时 `pushValue(ret)`、jmp 不压栈、`syncBeforeHostCall()`、stub 页判断先于 lookup、D root / U 例外 / shim 桩 / miss 四类、import thunk 是 D root、不 `musttail`。这些与当前机制吻合：
  - 当前动态 call 读 target 在 `pushValue` 前（`lift_gen_emit.cpp:5831-5866`），动态 jmp 在 `:6354-6382`；
  - `lift_proto_in_stub_page` / `lift_proto_shim_stub` 的唯一实现与 40 B 同步见 `lift_abi.cpp:1245-1280`；
  - `@g_` 返回 `%GuestRet`、`@g_*_s` 返回 `%g_*_out`，确实不能把类型不同的调用写成 `musttail`（`lift_abi.h:420`、`lift_gen_emit.cpp:10882-10845`）。
- 普通动态路径不再发 `emitProtoHandoff(..., Dyn)` 的方向，与“缩表后动态目标不能把已知根再降级成宿主二次 miss”一致。

**必须修的 2 处（行为级）：**

1. **动态 call 的 `ret_ea` 写成 `%ret_ea` 是错的。**
   - 计划 `plan.md:177` 对 kind0/kind1 都写 `... i32 %ret_ea`。但 D 体里的 `%ret_ea` 是**当前函数入口的返回地址**（host entry 从 `[esp]` 读，`lift_gen_emit.cpp:10982-10991`）；它用于 tail transfer（`emitProtoTailTransferDroot` `:5459`、`emitProtoTailTransferUref` `:5511`）。
   - 动态 **call** 的返回地址是调用点的静态 `ret`，已经由 `pushValue(i32c(ret))` 压到 guest 栈。当前 D→D 静态调用传的是 `i32c(ret)`（`:5622`），`emitProtoCallGuest` 也传 `i32c(ret)`（`:6019`）。动态 call 必须同样传调用点 `ret`；只有动态 **jmp** / tail transfer 才用 `%ret_ea`。
   - 如果按计划的 `%ret_ea` 实现，`@g_` / `@lift_call_guest` 的 `status 0` 判定、BAIL 低位匹配（`status & 0x7fffffff == ret`）以及 `next == ret_ea` 都会对错地址，导致错误地继续或上抛。这是会直接破坏 D 帧续接的 must-fix。
2. **`@g_`/`@g_*_s` 与 canonical 的 9 槽来源没有写清。**
   - `@g_<root>` 只返回 `%GuestRet`（status/detail），不带 9 槽（`lift_gen_emit.cpp:10882-10945`）。它 status 0 时把 live-out 写回 `%host` canonical（`:10926-10939`），非 0 时 specialized body 已把完整 `%full_out` 写到 canonical（`:10802-10814`）。
   - 因此动态 ladder 的 kind0 分支在 `@g_` 返回后，必须**从 canonical reload 9 槽**（再据 status/detail 继续或重装 `%g_out`），不能沿用调用前的 SSA；jmp 分支也必须先 reload 再重装。kind1 的 `@lift_call_guest` 返回的 `%GuestOut` 自带 9 槽（`lift_abi.cpp:1220-1238`），但同一地方也必须区分 kind0/kind1 的数据源。
   - 计划只说“9 槽重装成 `%g_out`”“与静态 call 同一套续接 helper”，静态 D→D 的 helper 用的是 `%g_in/%g_out` 的 payload；对动态 thunk 不成立。必须在 M2/M4 写明：**kind0 走 canonical reload，kind1 走 `%GuestOut` 字段**；否则实现者很容易复用旧 SSA，且这类错误在纯 IR 形状夹具中可能看不出来。

**另需明确：** 计划 `:179` 说“next 为负（含 halt/SEH 哨兵等）⇒ HANDOFF + detail next”。**`kSehDispatchEa = 0x7FFEF010` 是正数**（`core/seh.h:73`），不是负数；它会落进计划的“非负且 != ret ⇒ BAIL|next”分支。要么明确把它作为特殊正哨兵处理（例如 HANDOFF / status 3 路径），要么明确接受它经 BAIL 传输并证明宿主主循环仍能按 `seh_.busy()` / `eip == kSehDispatchEa` 泵起，且加合成断言。不能把“SEH 哨兵是负数”写成事实。`lift_proto_shim_stub` 的返回契约只说明返回 `lift_shim` 的 next（`lift_abi.cpp:1263-1281`），不保证负号。

### M3 · 不提升、N0 处置、C1a 读数边界 — 原则对，目标集激活未定义

- 不 seed 76/83、不碰 473 既有 promoted、不动 `closure.txt`、不以 N0 做 gate：与用户裁决及 `plan.md:54-57` 一致。
- 但“目标 D 集 = 全部非 U 例外 component roots；不得依赖 `--proto-dabi*` 选择集”目前没有给出**实现入口**。当前：
  - `dabi_` 由 `ir_target_.proto_dabi_eas.count(comp.root)` 决定（`lift_gen_emit.cpp:2131`）；
  - `emitProtoSupport` 的类型 / `@lookup_entry` 遍历 `ir_target_.proto_dabi_eas`（`:10340-10356`、`:10370-10384`）；
  - `emitModule` 的 `eff_proto` 仍由 selection 驱动（`:11820-11883`）；
  - 构建期 CMake 通过 `LIFT_AOT_PROTO_DABI(_FILE)` 追加 `--proto-dabi`（`cmake/options.cmake:112-131`）。
- 计划必须明确：由谁计算“目标 D 集”、在 `GenIrTarget`/`FnEmit`/`emitBodies`/`support`/table/pin 哪些位置统一使用、目标模式如何从 CMake 触发、与现有 `--proto-dabi` 诊断/probe 的关系（是忽略它、还是仅用于 probe/audit）。否则实现者只能各自猜；`lift-entry-model` 的合成夹具也无法确定怎样触发目标形状。这个缺口还决定现有 ON/OFF 测试（如 `s7_contagion` 的 ON/OFF witness）是否还有意义，必须在 C1b-2+3 的改动面清单里回答。

### M4 · SEH / BAIL / U 例外桥 — 方向对，测试与状态契约需补

- 不新增 in-frame `@seh_pump`、SEH 仍 host-pumped、`0x4BB51C` 留在 U 例外、未知落点走宿主 miss：与 `design-review.md:19,107-113` 和 `aot_run.cpp` 现状一致。
- D call 点 BAIL 匹配、ret 为本地/root/U/非 table 的分类、shell 没有 BAIL、`lift_call_guest` 保留正数 next 为 BAIL|next、`lift_call_guest` 调用点按 BAIL/HANDOFF 分开写 detail：方向成立。注意当前 helper 对所有 `next != ret_ea` 一律 HANDOFF（`lift_abi.cpp:1220-1238`），改后必须保证 `next < 0`（halt / kProtoNotDispatched）仍 HANDOFF、`next == kSehDispatchEa` 的特殊路径仍能到宿主（见 M2 must-fix）。
- `lift_entry_miss` 当前只设 `running=false`、`stop_why` 固定文本、不点名、不设 `stop_kind`（`lift_abi.cpp:1869-1876`）；计划补 `stop_kind=Trap`、含 target/kind 的文本、返回 `{1,target}`，正确。
- **测试缺口：** design-review 要求 `D→U→D` 多层 BAIL fixture 与 `U→D @lift_d_` 验证（`design-review.md:157-163`），而且旧 `lift-ud-gate` 的不变量正是“U→D 必须走 `@lift_old_`，否则覆盖 U caller 的 in-frame 寄存器”（`tools/test/lift-ud-gate.test.mjs:1-19`）。`lift-ud-gate` 的旧理由后来被测量证明不是正确性必需（`docs/03-emulator/v13/measure/report.md` 的结论 / ABI 设计 `aot-function-abi-design.md:3391`），但 C1b 仍必须用**合成 U 例外 → D root 调用**的 fixture 证明 `uCallCallee` 改走 `@lift_d_` 后 9 槽/返回状态成立，不能只改成源码断言。计划 §4.2 的 `lift-ud-gate` 行只列“返回 @lift_d_/@u_”的源码形状，M4 的守卫清单也没点名 D→U→D / U→D fixture；请补进 `lift-entry-model` 的合成分量图（一个 U 例外分量调 D root，D root 再调 U 例外并 BAIL 回祖先）。

### M5 · 混合跳表 / 未 devirt 的本地 case — 对现状的描述不实，测试红面写错

- 当前 D 体的 `jmptab_devirt` 只包含本 owner 的 local case：构造在 `lift_gen.cpp:2787-2836`（`local` 仅 `componentOfBlock == owner`），所以 `FnEmit::protoDevirtCases`（`lift_gen_emit.cpp:5044-5049`）检查的 `jt->second` 本来就全是 local；D 体 `emitTerminator` 对任何非空 case 集都发 switch（`:6365-6382`）。C1a 也明确：70 张表里 46 all-local / 19 mixed / 5 no-local，**65 switches emitted，5 not emitted**，mixed 表“emit switches only for their local cases”（`c1a.md:458-460`）。
- 因此计划 §2 M5 与 §4.2 说的“当前 all-local-only、mixed 表无 switch”**与源码和 C1a 读数的相反**。C1b 真正要改的是：D body 的 switch default 目前仍 `emitProtoHandoff(..., Dyn)`（`:6377-6381`），要改成动态 ladder；本地 case 的 switch 已经存在。
- 16 个 `jump-table` N 是 **nonlocal item**（`c1a.md:458-460`：58 个 D root + 16 个 D 非 root 都属于 75 个 nonlocal items；N 表 owner `0x448050` 是它们自己的分量）。它们不是 mixed 表的 local case，**不能被本地 switch 覆盖**。计划 §1.4.1 / §2 M5 的“若这 16 个中有本地 case 被 switch 覆盖，则成为本地标签”对这些 EA 不成立；它们的目标态仍是运行期动态 ladder 的 miss ⇒ 未知 EA 停站点（或若未来有别的机制，另裁决）。`c1a.md:333,460` 已经这样写。
- 修正后的守卫红→绿应是：**改动前** mixed 表已有 switch，但 default 是 `emitProtoHandoff(..., Dyn)`；**改动后** default 走 stub→lookup→D/U/miss，无 Dyn HANDOFF。不要再断言“改动前 mixed 无 switch”。
- 计划 §4.2 的 `U 例外 168 形状/168 行占位（合成数）` 也不要把 168 写进测试描述；用“合成 U 例外 root + 2 entries ⇒ 3 行”的关系断言（计划 M6 机制里其实已这样写）。

### M6 · 4 个 U 例外与 kind — 成立，注意“单源”细节

- 4 组件 / 168 entry / 4 root；D root 8,327；表 8,495；`@u_<root>` 每 entry 一行；`@lookup_entry` kind0 D root、kind1 U entry；`@lift_call_guest_sync` 只 kind0；不做 mixed split。与 `c1a.md:147,458` 及目标节点 `01M9TJX...:30,37-39` 一致。
- U 体的 `switch i32 %ea` 与 host hook 块入口在现 U 体发射里已有（U body define/switch 在 `lift_gen_emit.cpp:11315-11344`；hook 注入另有 path；`verifyAotHostHook` 读 `bb_4BA718` / `bb_4BAA33` 见 `lift_gen.cpp:4171` 起）。目标 U 体只对 4 例外发，方向正确。
- `@lookup_entry` kind0 的 fn 是 `@g_<root>`、kind1 是 `@u_<root>`，两者返回类型不同，计划写对了；`@lift_call_guest` 接受 `@u_` 作为 `LiftFn` 也对。唯一需要 M6 再强调：**`@g_`/`@g_*_s` 只覆盖 D roots，`@u_` 只覆盖 4 例外的 root**；不要在 `writeAotTable` 里把 U 行的 fn 误用 `@lift_d_`/`@g_`。
- C2 覆盖统计排除 4 例外、不记 skip failure；这是 C2 与 C1b 的交界约定，计划列出了，但 C1b 本身不应实现 C2 计数（边界正确）。

### M7 · 表 writer / 符号 / split / verify / 诊断面 — 主体正确，漏既有 mutation 与激活

- row builder + `writeAotTable`/`writeAotPin`/`@lookup_entry` 同源、pin ENTRIES=rows、FUNCTIONS=唯一 fn、ROOTS 不变：正确。注意 `writeAotPin` 的调用方当前传 `dispatch_entries.size()`（`lift_gen.cpp:6755`），必须同步改到 rows（计划 §3 C1b-2 的“pin ENTRIES=rows”需在 M7 写明调用点）。
- `genFunctionName` 策略感知、`liftDefineNames` 收 `@lift_d_`/`@u_`、`verifyAotSplit`/`tests/cmake/lift_aot_split.cmake` 同步、`verifyAotIrTarget` 两个前缀、`emitModuleSplit` 扫描 `@lift_d_`/`@u_`、删除 `@lift_enter` 声明/扫描——与当前代码位置一致（`lift_gen.cpp:3689-3700`、`3825`、`4038`；`lift_gen_emit.cpp:12981-12993` 的旧 `@lift_enter` declare 需删）。
- `@lift_entry_miss` / `@lift_proto_sync_not_dabi` / `@lift_proto_sync_lost` / host miss 的保留与 EA 点名、`fault_state.cpp` / `memory.cpp` 的 `lift_cc_` 诊断文本本批不改——与用户“诊断保留”一致；建议在计划中明确“默认产物不变、诊断输出可能变化”的口径（C1b-1 的 probe 改 U 标记会改诊断行）。
- **漏项：既有 mutation `lift-emit-edges`。** `tools/mutate-check.mjs:4148-4160` 的 `from` 是 `FnEmit::labelFor` 的 `localBlockEdge` 分支，guard 是 `ctest:lift-emit-edges`；计划要改写 `tests/emit_edges.cpp`（`plan.md:313,361`），却只列了 `lift-aot-ir-target-attrs` / `lift-closure-imm32` 两条既有条目（`:253,315`）。必须把 `lift-emit-edges` 列入“必须保持红”的既有条目：要么在目标 D 形状夹具里保留该 local edge 断言，要么同时更新该 mutation 的 guard/test；不能因为测试改写把一条既有守卫悄悄变绿。
- `verifyAotSplit` 判据 5 的 `bb_exit_`/`bb_tail_` 可派发集合会从 34,161 缩到 8,495；U 体仍保留 `ret i32` 出口。计划只写“改符号前缀”，没有说明要复核这些 U 体静态出口是否仍落在 root/例外/桩/钩子（`lift_gen.cpp:3765-3817`、`3864-3891`）。C1a 目前显示 U 静态 call-return 全 Local、U jmp 到 D root，风险应可控，但这是 C1b-4 必须实测的 verify 面，不能只做前缀替换。建议列为 C1b-4 的检查点。

---

## 批次 / 依赖 / 能否开工

- **C1b-1 可先落**：新增 policy header、把 `c1aUExceptionRoots()`（`lift_gen.cpp:4502`）改为引用 policy、名称 helper 的声明、只读诊断；不接发射、不改 `dabi_`/`has_old_body_`/`emitProtoWrapper`/`writeAotTable`/`writeAotPin`。默认产物逐字节不变（设计上成立；`c1aUExceptionRoots` 当前只被 C1a 诊断使用）。这不引入“临时兼容 / 选择清单 / 实验档”，符合目标态“不冻结、不以实验档收尾”。可独立合入。
- 但 C1b-1 的**强制项**是 §5.5 诊断（见上）。只要诊断在 C1b-1 里，C1b-2+3 就可以在读数出来后开工；若诊断放在别的只读小批次，C1b-2+3 必须等它。
- **C1b-2 与 C1b-3 必须同批评审/落地**：计划正确。C1b-2 单独做会出现“表已缩、旧 U 体/控制流仍 HANDOFF/非 root 目标”的半形状；C1b-2 与 C1b-3 可以分 commit，但合并/评审判据必须作为一个目标切换单元。C1b-1 不属于这个单元，可以先合。
- **C1b-1 不必等 C2**：它可以先落；与 C2 的共享文件（`lift_gen.cpp`、`lift_gen_emit.h`、`CMakeLists.txt`）按计划串行。C2 先合覆盖、C1b-2+3 后合 target 切换，是依赖而不是兼容方案；与“允许破坏中间态”不冲突。需要明确的是：**若 C1b-2+3 把 D 目标集改成默认全 D，就不能在 C2 未闭合时合**；计划 §5.1 的“C2 闭合后”应写成硬条件，不只是“验证可以等”。
- **目标集激活 / ON-OFF 过渡是当前最大的批次缺口**：`--proto-dabi*` 还驱动 `dabi_` 和 support/lookup 的 selection（见 M3）。计划同时说“目标路径不依赖 selection”和“flag 留 C3”，必须给出中间规则：例如是否由 `emitModule` 从 `components` + policy 推导 D 集、CMake 是否继续传 `--proto-dabi`/`--proto-dabi-file`、现有 `[S7]` ON/OFF witness 是否还有输入、`lift-entry-model` 如何触发。这个规则决定 C1b-2+3 的文件面和测试面，也是“能否开工”的一部分。
- **C1b-4 测试/锚点/verify 面**：清单总体全（emit_edges、closure_imm32、s7_contagion、split cmake、fault_report、ir stubs、aot_quit、proto_fsgs、UD gate/du-call/tail/dabi-jmp/s7 等）。缺：
  - `lift-emit-edges` 既有 mutation 的保持/更新（见 M7）；
  - `s7_contagion` 的 ON/OFF witness 在“全 D 默认、selection 只诊断”后的去留（不是只改 `lift_cc_` 扫描）；
  - `verifyAotSplit` 的 `bb_exit_` 目标集合收缩（见 M7）；
  - 任何旧 `--proto-dabi` 选择测试（`lift-proto-*`、CMake 生成命令）若仍以 selection 触发 D 体，需列明哪些改成目标模式、哪些留作 OFF 诊断。
- C2 共享文件的串行建议（C1b-1 先、C2 覆盖先合、C1b-2+3 后合）合理；不要并行改 `emitProtoCall`/`dabiUnsupportedReason`。计划已写。

---

## 守卫与判据评估

### 1. `lift-entry-model` 合成夹具：可行，但要拆成两层

- 生成器 IR 形状夹具可行：`emitModule` 是公开 API，`tests/emit_edges.cpp` 已有合成分量图先例（`emit_edges.cpp:18-20,133-181`）。新测试应覆盖：D root 表行/`@lift_d_`、U 例外 4 组件形状与 `@u_`、`@lookup_entry` kind0/1/miss、host entry 四支、BAIL 返回、静态外部非 root 停站点、动态 ladder stub→lookup、mixed 表 default ladder、无 `@lift_cc_`/`@lift_old_`/`@lift_enter`。
- **不能在同一 pure 生成器夹具里直接调用 `lift_call_guest` / `lift_entry_miss`**：它们是 runtime `extern "C"`，需要 HostCtx/X86 或 fake LiftFn；应放到已有的 runtime 测试（如 `tests/proto_dabi.cpp` 或单独链接 `amayui-runtime` 的 CTest），而不是把 `lift-entry-model` 说成一个同时测 IR 与 ABI 的测试。计划 M2/M4 已说“合成夹具/ABI 单测”，但 §4.2 只列了一个 `lift-entry-model`；请明确测试落点与 target。
- 红→绿：旧 emitter 对 `@lift_d_`/`@u_`/host entry 四支不存在，文本断言会红；但涉及新 helper API 的测试在旧代码上可能是**编译失败**，不是断言红。§18 的判据应优先用现有 `emitModule` 公共 API 的 IR 文本断言；新 ABI 测试可在新代码上先写“旧行为”（`lift_call_guest` 对正数 next 给 HANDOFF）用现有 API 验证红，再改实现验证绿。不要让“旧代码不编译新 API”冒充红。
- 该测试不写历史读数（76/83/8,495/168）是正确的；仅 §4.2 的“168 形状/168 行占位（合成数）”措辞需改。

### 2. CTest 档位与注册位置

- 计划说“新合成 CTest 必须顶层无条件 add_test（pure）”——正确（`AGENTS.md` §12.4 判据=注册位置）。
- 计划把读 `out/aot` 的 `--verify-*` / `lift-closure-imm32` / `lift-aot-ir-target-attrs` / `lift-aot-split-manifest` 称为“生成物档”，并说“不要把它们写成默认常驻门禁”——**术语与档位不准确**。它们当前都注册在顶层无条件：`CMakeLists.txt:173`（split-manifest）、`:189`（ir-target-attrs）、`:203`（host-hook）、`:2237`（lift-closure-imm32），按 `AGENTS.md` §12.4 是 **pure 档**，缺产物时 skip（不是 assets 档，也不应移进 `if`）。`lift-closure-imm32` 还有 `set_tests_properties(... SKIP_RETURN_CODE 77)`（`CMakeLists.txt:2249` 附近）。计划应改口：“它们是顶层 pure 档，但开发期不跑全量、C2 后作为产物判据”（§18 的节奏），而不是“产物档 / 非默认门禁”。
- `--verify-*` 的输入模型是“缺产物 skip (exit 0)”，所以“C2 未闭合时不要把它们当绿”这句是对的；但不要据此改注册档位。
- 新增 `lift-entry-model` 需在顶层无条件注册；若它要链接 runtime 做 ABI 单测，注意不能把它放进 assets/if 块；同时确认 `tools/test/cmake-test-entry.test.mjs` 的注册面/源文件判据（计划只提了 CTest 名）。
- 全量 ctest / `pnpm test` / 全量 mutation 不跑：计划 §4.1–4.3 明确，符合 §18；但须坚持 `--match` 只跑该条，且新增守卫的“红”要按 §18 单独证明。

### 3. mutation / 读数 / 锚点

- 不新增读数型 mutation、只更新既有条目：方向符合 §5.3/§16。但**既有条目不是两条而是至少三条**：`lift-emit-edges`（guard 被改写的测试）必须纳入（见 M7）。`lift-s7-contagion` 的 mutation guard 在 `lift_struct.cpp`（`mutate-check.mjs:4892`），C1b 不改该源，但其测试的 ON/OFF witness 会受目标模式影响，至少需复核；不要把“两条”写成完整的既有条目清单。
- `lift-aot-ir-target-attrs` 的 `from` 当前在 `emitProtoWrapper` define 行（`mutate-check.mjs:3061-3076`），计划改到新 host entry，正确；`lift-closure-imm32` 的 `from` 在 `closure_scan.h`，计划不改、guard 测试改符号，正确。
- CTest/文件/守卫名保持不变 ⇒ 所列 `verify:` 锚不变，判断基本对；但计划列举的锚不完整：`tests/s7_contagion.cpp#lift-s7-contagion`（`01M8RKV2A5ETS4W6896WPGK2E0`）、`tests/aot_quit_exit.cpp#aot-quit/exit-zero`（`01M7CZQZ...`）等虽不改名，也应列入“被改测试但锚不变”的核对清单；`lift-emit-edges` 的两个锚已列，正确。
- 不写死历史读数：§4.1 原则正确，计划正文多处强调“不是数字断言”；只需修 §4.2 的 168 措辞和 M5 的“改动前 mixed 无 switch”读数断言（后者本身就是错误红面）。

---

## must-fix（按严重度）

### P0 — 阻塞 C1b-2+3 / 行为级

1. **§5.5 的 Local 拆分从“可选”改为强制 gate。** 把 `plan.md:272` 的“可选诊断”改为 C1b-1 的强制交付项；在 C1b-2+3 开工前给出 13 sites / 11 distinct 的 self-root vs local-non-root 拆分（逐 EA/owner）与 6 个 Dropped EA。已入库 C1a 没有 target EA（分类把 Local 置于 root/entry 之前，`lift_gen.cpp:4617-4619`；`printC1aSamples` 未调用 `lift_gen.cpp:5025`，日志无 sample）。若 `local-non-root > 0`，停下报父级/用户，不做 C1b-2+3；不要把它静默编译成未知 EA 停站点（不是“外部进入”，也不在 promotion 裁决内）。
2. **M2 动态 call 的 `ret_ea` 修正。** 动态 call 的 kind0/kind1/`next==ret` 判定/BAIL 匹配都用**调用点 `ret`**（静态码 `i32c(ret)`，对照 `lift_gen_emit.cpp:5622`、`:6019`）；只有动态 jmp/tail transfer 用当前函数 `%ret_ea`（对照 `:5459`、`:5511`）。计划 `:177` 把 call 的 `%ret_ea` 写成 `%ret_ea` 是错的，必须改；否则 D 帧续接/BAIL 全部对错地址。
3. **M2 动态 ladder 的 9 槽/canonical 契约写清。** kind0 经 `@g_<root>` 结果只有 `%GuestRet`，status 0 的 live-out 由 thunk 写 canonical（`lift_gen_emit.cpp:10926-10939`），非 0 由 body 写 `%full_out`（`:10802-10814`）；kind0 返回后必须从 canonical reload 9 槽再继续/重装 `%g_out`。kind1 `@lift_call_guest` 返回 `%GuestOut` 自带 9 槽（`lift_abi.cpp:1220-1238`），两者不可混用。计划 `:178` 只说“9 槽重装”，未写来源，必须补；否则实现会复用调用前 SSA。

### P1 — 设计正确性 / 测试会假红或假绿

4. **SEH 哨兵符号修正。** `kSehDispatchEa = 0x7FFEF010` 是正数（`core/seh.h:73`），计划 `:179` 的“next 为负（含 SEH 哨兵）”错误。必须明确显式处理正哨兵（或明确接受其经 BAIL 传输并证明宿主 pump 路径 + 合成断言）；`lift_call_guest` 的正数 next 同理。不要以“负数分支”覆盖 SEH。
5. **M5 现状与红面修正。** mixed 表当前已发本地 case switch（`jmptab_devirt` 只存 local，`lift_gen.cpp:2787-2836`；C1a `c1a.md:458-460`：65 switches / 19 mixed）；D 体要改的是 default 从 HANDOFF 到 ladder（`lift_gen_emit.cpp:6377-6381`）。16 个 N jump-table 是 nonlocal（`c1a.md:460`），不是本地 case，不能被 switch 覆盖，仍是外部停站点；计划 §1.4.1 / §2 M5 的“若本地 case 被 switch 覆盖”对该 16 个不成立。修改 §4.2 的“改动前 mixed 无 switch”红面。
6. **把既有 mutation `lift-emit-edges` 纳入测试同步。** 该条目 `mutate-check.mjs:4148-4160` 的 guard 测试 `tests/emit_edges.cpp` 被 C1b 改写（`plan.md:313,361`）；计划只列 `lift-aot-ir-target-attrs`/`lift-closure-imm32` 两条（`:253,315`）。必须保留/更新其红，不能只更新另外两条；同时确认 `lift-closure-imm32` 的锚/用例名不变（`closure_imm32.cpp:127-167`）。
7. **定义目标 D 集的激活与 ON/OFF/selection 关系。** 计划“D 集=全部非 U 例外 root，不依赖 `--proto-dabi*`”与“flags 留 C3”之间缺少实现规则；当前 `dabi_`/support/lookup 由 selection 驱动（`lift_gen_emit.cpp:2131,10340-10384,11820-11883`），CMake 也走 `--proto-dabi`（`options.cmake:112-131`）。请明确由哪个字段/函数从 components+policy 计算、`--proto-dabi` 是否仅用于 probe/audit、CMake 默认生成如何进入目标模式、`lift-entry-model` 如何触发、ON/OFF witness 测试（`s7_contagion`）的去留。否则 C1b-2+3 无法稳定实现/评审。
8. **CTest 档位措辞与测试分层。** 读 `out/aot` 的 `--verify-*`/`lift-closure-imm32`/`lift-aot-ir-target-attrs`/`lift-aot-split-manifest` 当前都是顶层无条件 `add_test` ⇒ pure 档（`CMakeLists.txt:173,189,203,2237`），不是“生成物档”；缺产物时 skip。保持注册位置，按 §18 只在改动用例时跑；不要以“非默认门禁”为由改档。新 `lift-entry-model` 的 IR 形状与 runtime ABI 单测分开落点；避免用“旧代码不编译新 API”当红证明。
9. **补 D→U→D / U→D fixture。** design-review 要求的多层 BAIL/`U→D @lift_d_` 验证（`design-review.md:157-163`）未在计划的守卫清单中明确；旧 `lift-ud-gate` 的告警（`lift-ud-gate.test.mjs:1-19`）虽被测量证明不是正确性必需（`aot-function-abi-design.md:3391` / `docs/.../measure/report.md`），但删 gate 是新语义，需合成 U 例外调 D root、D→U→D 的 IR/ABI 夹具（runtime 允许用 fake LiftFn）。

### P2 — 文档/口径，必须在开工前修掉

10. **删除过时的需求文本冲突/重裁请求。** 目标节点当前已写“4 个 U 例外保留、`@lift_enter` 删除、`@lookup_entry`/`lift_entry_miss` 保留、8,495”（`01M9TJX...:13,37,39`）；C1 节点已写不提升、local 化、8,495（`01M9XM0M05...:17-19`）；ABI 设计已加 5,506 不适用注（`aot-function-abi-design.md:2056`）。计划 `:18,428-436,5.4` 仍说目标单“无 U 体/无 kind/无 lift_entry_miss”并要求父级修、还问“若父级坚持删 `lift_entry_miss`”——这些是 `3c41e902` 以前的旧文本，当前 HEAD 已修。请改计划为“已对齐；无需重裁”，不要请父级重新裁决用户已决事项。C1 节点 `:11` 的 49 回调 / 33/16 与 C1a 的 51（`c1a.md` 勘误）不一致，若父级顺手同步，可列出；不是 C1b 的 blocker。
11. **C1b-1 诊断输出变化的口径。** C1b-1 若把 probe 的 U 例外标记/直方图改为 policy 来源，默认生成物不变，但 probe 诊断行会变；在 C1b-1 的“预期形状”里写明“默认产物逐字节不变、仅诊断读数变化”，不要把“静态 0 改动”理解成连诊断输出也不变。
12. **计划 §4.2 的 `168 形状/168 行占位（合成数）` 移除。** 用合成 U 例外（root + 2 entries ⇒ 3 行）和关系断言；不要出现 168/8,495 作为测试数值。
13. **GuestCallStack / `kContinuationEa` 边界写一句。** M7.7 只提 `GuestCallStack::start` 依赖 callee root；请明确 `kContinuationEa` / 旧 GuestCallStack producer 本批不动、依赖表 root 行，且 51 个已知回调全 root（16 个 S5 由 C2 覆盖），不得为它们加表行/专用选择（计划 §5.4 有 51，补边界即可）。

---

## 风险 / 遗漏

1. **C2 未闭合（1,490 非例外 skip）**：计划承认；C1b-2+3 不能在 C2 前宣称可全量生成/boot。风险不是“测试没跑”，而是旧 U 体删除后 1,490 个分量没有退路；C1b-2+3 必须等 C2 或明确接受生成失败。
2. **22 MiB / split=8**：全 D 的 `%g_*` 类型 + 8,495 项 lookup 在 support（`lift_gen_emit.cpp:10331-10408`），未知是否超 cap；计划保留固定 cap/split，未静默放宽，正确；但 C2 后必须先测 max-part。若超限只能由父级裁决，不能 C1b 自己扩。
3. **Local-non-root（§5.5）**：已在 must-fix 1；它是最大的不确定项，可能让目标形状不闭合。
4. **SEH 落点/同步续接/dynamic 运行期全集不可静态枚举**：计划以“命中即响亮停 + 后续 boot/SAVE 若命中则登记重审”为 residual；与用户裁决一致，但不能把“静态集合小”当成“运行期不会命中”。`@lift_call_guest_sync` 只 kind0、`@lift_proto_step` 表只 root/U 例外，均按计划；`lift_dyn`/`aot_feeder`/`aot_winmm` 表 miss 仍点名 EA。`GuestCallStack::start` / `kContinuationEa` 的旧 producer 边界建议明示（见 must-fix 13）。
5. **`fault_state.cpp:88-90` / `memory.cpp:503` 的 `lift_cc_` 诊断文本**：计划保留，与“诊断保留”一致；它不是生成物符号，别把它和“生成物 0 个 `@lift_cc_`”混为一个判据；若父级要改名，需同步 `tests/fault_report.cpp:474-476,716-722`，那是另一次改动。
6. **`aot_host.cpp` 的表查询**：`aot_host.cpp:612,726` 是诊断（WndProc 是否在表），不是新 host 调用约定；计划已列入 M7，无需改调用约定。`LiftFn` 签名不变（`lift_abi.h:420`），`aot_run.cpp:1209` 等调用方不需要改。
7. **`@lift_call_guest_sync` kind1**：已知 51 回调全 root，但运行期若出现 U 例外/非 root callee 会 `lift_proto_sync_not_dabi`（`lift_abi.cpp:1580-1600`）；计划接受 residual，未加专用 root，正确。`16` 个 S5 skip 要由 C2 变 D，不要为其加表行。
8. **`@lift_dyn` / `@lift_proto_step` miss**：`lift_dyn` 表 miss 原样返回 target、宿主 miss 点名（`lift_abi.cpp:816-856`）；`lift_proto_step` mode1 miss 返回 `kProtoNotDispatched` ⇒ `lift_proto_sync_lost(cause=1)`（`lift_abi.cpp:1145,1200-1203`）。计划保持，正确。
9. **`s7_contagion` ON/OFF witness**：目标模式若不再由 `--proto-dabi` 驱动，`countHostCallsAcrossRelax` 的 `call i32 @lift_cc_` / OFF 降级对比（`tests/s7_contagion.cpp:241-300`）将失去意义；不能只把扫描符改成 `@lift_d_`/`@u_`。需要明确该 witness 目标态的去留（保留为历史诊断或改写），并与 `lift-s7-contagion` 锚/ mutation 一起评。
10. **`verifyAotSplit` 判据 5**：`bb_exit_` / `bb_tail_` 的可派发集合缩到 root/U 例外/桩/钩子（`lift_gen.cpp:3765-3817,3864-3891`）。C1b-4 需确认 U 体静态出口不指向被删的 D 非 root 行；否则会红在表外 EA。计划仅列前缀更新，见 M7。
11. **C1b 与 C2/S5/C3 边界**：计划明确不实现 C2 覆盖、不改 `shimShellMigrated`/`lift_iat.h`、不删 `--proto-dabi*`（留 C3）、不做 A/B/测量；基本没有把 C2/S5/C3 工作混入。唯一交叉是“目标模式激活 / selection 去留”和 `s7_contagion`，需要在 C1b-2+3 的改动面里显式划界，避免实际变成 C3 的“删 flags”。
12. **不 seed C1a 76/83、不碰 473 既有 promoted**：计划 §1.1.1-2、M3 明确，核过；这是正确的边界，不要为“C1 不提升”误删既有 promotion 机制。
13. **静态 call 目标 Local `13/11`**：如果这 13 个里混有 self-root 与 local-non-root，C1a 的 N0 不会显示（N 只收 external）——这正是 §5.5 风险；不要把 N0=76 当作“D 控制流内部已全部可内化”的证据。

---

## 我读了什么 / 跑了什么只读命令

**读（只读）：**
- `.tmp/v13-c1b/plan.md`（全文 484 行）；`c1-body.md`、`promotion-decision-body.md`、`target-body.md`（辅助核对父级裁决口径）。
- `data/requirements/01M9XM0V4ZXW7HK7TPBBHYTQXH.md`（不提升裁决，done）、`01M9XM0M05N4X0D33VFP1RG3KV.md`（C1 目标）、`01M9TJXABC4XETHZWK6X9H229J.md`（目标态）、`01M9TFPYF0ES3MT2QVAFP43GHA.md`（回调）。
- `docs/03-emulator/v13/c1-entry/design.md`、`design-review.md`、`c1a.md`、`c1a-change-review.md`、`logs/c1a/analysis-tables.md`、`logs/c1a/audit-1332.log` 相关段。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 `emitProtoCall` / `emitProtoCallShell` / `emitProtoCallGuest` / `emitProtoTailTransfer*` / `emitProtoThunk` / `emitProtoWrapper` / `emitProtoSupport` / `emitProtoCallGuestSync` / `emitBodies` / `emitModuleSplit` / `emitTerminator` / `dabiCommitAndReturn` / `protoDevirtCases` / `uCallCallee`；`lift_gen_emit.h` 相关声明。
- `apps/emulator-lift/src/gen/lift_gen.cpp` 的 `writeAotPin` / `writeAotTable` / `pin` 调用点 / `liftDefineNames` / `verifyAotSplit` / `verifyAotIrTarget` / `verifyAotHostHook` / `reportProtoDabiProbe` / `c1aUExceptionRoots` / C1a 分类与 `foldJumpTableCaseRoots` / `jmptab`。
- `apps/emulator-lift/src/aot/lift_abi.{h,cpp}`（`LiftFn`、`lift_entry_miss`、`lift_call_guest`、`lift_dyn`、`lift_proto_step`、`lift_proto_shim_stub`、`lift_proto_sync_*`）、`aot_run.cpp`（主循环/SEH/表 miss）、`aot_host.cpp` 相关查询。
- `core/seh.h`（`kSehDispatchEa`）、`core/guest_call.cpp` 相关边界、`tests/emit_edges.cpp`、`closure_imm32.cpp`、`s7_contagion.cpp`、`fault_report.cpp`、`tests/cmake/lift_aot_split.cmake`、`tools/test/{lift-ud-gate,du-call,tail-handoff,dabi-jmp-handoff,root-proto-phi,dabi-fsgs}.test.mjs`、`tools/mutate-check.mjs` 相关条目、`apps/emulator-lift/CMakeLists.txt` 顶层 CTest 注册。
- `docs/03-emulator/aot-function-abi-design.md` 的 5,506 / 4 U 例外注与 gate 结论。

**跑过的只读命令（未构建、未跑测试/生成器/写盘测试）：**
- `pwd` / `git rev-parse --short HEAD` / `git log --oneline -8` / `git status --porcelain`（仅看状态）。
- `wc -l`、`rg`、`sed`、`nl`（读取源码、需求、docs、日志、mutation 清单；只读）。
- `node tools/mutate-check.mjs --list`（只列清单；未施加任何 mutation；未跑 `--match`）。
- 没有执行 `cmake --build`、`ctest`、`node --test`、生成器、游戏、`out/` 写入测试，没有 commit。

**没做成的核验：** 无法在不构建/不改产品代码的情况下得到 13 个 `target.call.D.Local` 的 site/target EA 拆分；C1a 已入库日志只有 `sites/distinct`，`samples` 未打印。该项是给实现者的只读诊断任务，本复审不代跑。

---

## 给父级的一句话

**GO-with-fixes**：不提升/8,331/不造多入口/4 U 例外/外部非 root 未知 EA 停站点的方向忠实；但 C1b-2+3 前必须把 §5.5 的 `target.call.D.Local` 13/11 拆分成强制只读 gate（当前 C1a 数据推不出，`local-non-root > 0` 必须停下重裁）、修正 M2 动态 call 的 `%ret_ea`（应为调用点 `ret`）与 kind0 canonical 9 槽 reload、修正 SEH 哨兵是正数、修正 M5 的 mixed switch/16 nonlocal 事实、补既有 mutation `lift-emit-edges`、定义目标 D 集的激活方式；C1b-1 可在把 §5.5 诊断列为强制项后先开工，C1b-2+3 与 C2 的先后是依赖不是临时兼容；目标/C1 需求文本已由父级修好，计划里的旧冲突/重裁请求应删除而不是再问用户。
