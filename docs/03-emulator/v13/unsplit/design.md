# 闭包不切碎函数 — 只读设计审计

- 日期：2026-12-14（Asia/Shanghai）· 仓库 `main` · 只读审计
- 审计边界：⛔ 未改产品代码 / 未构建 / 未跑游戏 / 未 commit / 未动 `data/**` `docs/**` `corpus/**` `out-user/`；
  唯一写盘 = `.tmp/unsplit/**`。`node tools/experience.mjs status` = **INACTIVE**。
- 说明：下文 `文件:符号 @行号` 的源码行号均为本次审计时的工作树现状；`closure.txt` 的“根”按 EA 数计。
   `.lst` / `.ll` 只做 `rg` / 脚本解析，未整份读入。

## 结论摘要

1. **切碎根因是 `closure_build` 的“整批提升”，不是静态展开把 call 当终止符**：`apps/emulator-lift/src/gen/closure_build.cpp:main()` 的规则 ④（`@448-477`）
   在不动点循环里把**所有当前未被静态展开覆盖的 census 块一次性全部提升成根**（`@463-472`），而且提升后**从不回收**。
   同一个仅经间接入口到达的函数，它的入口块、call 返回块、jcc 落点块会**在同一批**里全部成为根；`Expand` 本身其实一直跟 call 返回
   （`@151-156`）与 jcc 两臂（`@164-172`）。
2. **最小改法 = 改提升规则（最小种子），而不是给 Expand 补 call/jcc**：规则 ④ 改成**每次只提升一个种子、重展开、直到收敛**
   （或按 IDA `proc near`/`COLLAPSED FUNCTION` 的入口种子）；hard root（`pe-entry`/`call-target`/`ida-fn-start`）与
   `--keep-manual` 语义不变。按当前闭包根作为覆盖目标做贪心最小种子，**3,376 → 约 1,308 根**（其中 252 个是新增种子；
   若强制“一个 IDA 段一个根”约 **1,250 根 + 11 个 IDA 外种子**）。Expand 的 call/jcc 规则不需要改。
3. **最大风险与需要用户拍板**：① root 文件同时是 D-ABI 选择集（`--proto-dabi-file aot/closure.txt`）——pruning 会改变选择集；
   ② “不切碎”不只取决于 closure 根：当前 10,510 个分量 = **3,376 closure 根 + 6,524 软根分量 + 610 promotion 分量**，
   闭包修剪后软根/提升仍会切函数；③ 按旧 IR 的 skip 直方图外推，合并成整函数后 D-ABI `specialized` 可能从 **2,635 根**
   降到 **约 660–721 个函数**（x87/fs/计算跳转会让整函数 skip）。是否接受“闭包根回到函数边界”与“整函数 skip”的取舍、
   以及是否继续做软根折叠 / 真间接入口的 entry-only 机制，需要用户裁决。

---

## Q1 · 为什么会切碎（代码事实）

### 1.1 `closure_build.cpp` 的 ①–④ 到底怎么展开

文件：`apps/emulator-lift/src/gen/closure_build.cpp`

| 规则 | 代码 | 实际行为 |
|---|---|---|
| ① PE entry | `main() @400-402` | `why[image.entry_ea]=PeEntry` |
| ② census 块里的 `call rel32` 目标 | `main() @407-435` | 只解 **census 块自身**的指令；`call rel32` 目标若不是本 PE 可执行节 ⇒ 记数不设根；否则加 `CallTarget`。`call` 指令的**下一句不在这里**加根。 |
| ③ 注释里的 jmp/jcc 目标 | 注释 `@35-37` | 代码没有单独的 ③；它明确说“实现上是 ④ 的子集”。所有这类根实际都以 `indirect-entry` 由 ④ 产生。 |
| ④ 不动点 | `main() @448-477` | 每次用 `Expand` 从当前 `roots` 展开，把 **census 中 `expand.insns()` 里没有的每一个 EA** 全部 `why[ea]=IndirectEntry; roots.insert(ea); ++promotions`（`@463-472`）；然后重展开，直到没有 uncovered。 |

`Expand::run()`（`@135-192`）的展开规则：

- `call`：把 `in.ea + in.length`（返回地址）同时插入 `leaders_` / `pending`（`@151-156`）——**不是终止符**。
- `jmp rel32`：目标插入（`@157-163`）。
- `jcc`：目标和 fallthrough 都插入（`@164-172`）。
- 其它控制流（ret/hlt/...）：没有后继；直线遇到已解码指令就停（`@180-182`）。
- **它不跟 jmp reg/mem，也不跟跳表**（`jmp` 分支只在 `op0().kind==Imm` 时插目标，`@158-162`）。

⇒ **关键结论**：call 返回地址、jcc 落点并不是“静态展开不能覆盖”；而是它们所属函数**在 hard root 集里没有种子**，
于是 ④ 在第一轮就把该函数的所有 census 块**批量**提升成根。一旦提升，`why` 与 `roots` 不会删除任何已有根
（循环里只会 `insert` / `promotions++`，`@468-472`）。稳定后输出的是这一批的全部块。
`sub_401A70` 正是这个形状：

- `apps/emulator-lift/aot/closure.txt:28-31`：`0x401A70 / 0x401A7B / 0x401A81 / 0x401A87` 全是 `indirect-entry`。
- `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 的 `sub_401A70` 段（EA `0x401A70..0x401A8E`）：
  `0x401A76 call sub_4015F0`（返回 `0x401A7B`）、`0x401A7F jz short loc_401A8A`（fallthrough `0x401A81`、目标 `0x401A8A`）。
- 当前 `Expand` 从 `0x401A70` 出发本来就会覆盖 `0x401A7B`、`0x401A81`、`0x401A87`；它们存在只是因为 ④ 一次把整批都插进了 `why`。

**读数（本次审计）**：

- `closure.txt` = 3,376 根：`pe-entry` 1 · `call-target` 956 · `indirect-entry` 2,320 · `ida-fn-start` 99。
- hard root（pe-entry + call-target + ida-fn-start）= **1,056**；从 hard root 静态可达指令 72,628。
- **2,320 个 `indirect-entry` 根，没有一个能从 hard root 静态可达**（`analyze.out`：“indirect roots NOT covered from hard roots: 2320”）。
  它们分布在 **222 个 IDA 段**（212 `proc` + 9 `COLLAPSED FUNCTION` + 0 chunk），其中 **221 个段的起点本身就是根**；29 个根映射不到 IDA 段。

### 1.2 2,320 个 indirect-entry 的组成（能复现的口径 + 与任务书冲突点）

**按“根 EA 在 `.lst` 中的前一条指令”**（互斥，脚本 `.tmp/unsplit/breakdown.out`）：

| 前一条指令 | 数量 |
|---|---:|
| `call`（根是返回地址） | **967** |
| `jcc`（根是 fallthrough） | 506 |
| `ret/retn` | 247 |
| `.lst` 里没有指令（落在 `COLLAPSED FUNCTION` 折叠区间；214 个根） | 214 |
| `jmp` | 180 |
| 其它非控制流前驱（mov/lea/add/... 合计） | 206 |
| **合计** | **2,320** |

**按“被什么引用”**（可重叠，只作形态证据）：被某条 `jcc` 直接指向 460 · 被 `jmp` 直接指向 83 · 被 `call` 指向 2 ·
是 IDA 跳表项 46 · 是立即数/offset 引用 127；`.lst` 里 **`push` 后紧跟 `ret/retn` 的序列 = 0**（45,437 条 push 中没有）。
⇒ 任务书的 **“967 个 call 下一句”可复现**；**“1 个 jcc 落点”无法复现**：按前驱是 jcc 是 **506**，按 jcc 直接目标是 **460**；
“其余 = 2,320 − 967 − 1 = 1,352”对应本次的“其余 = 1,353”（差额 1）。若父级有另一个“jcc 落点”定义（例如排除同时是 call 返回的），需要指明口径。
“push+ret 跳板”在本 .lst 的指令流里没有任何 `push;ret` 对；它可能是折叠/其它段里的形态，或旧注释里的一般性列举。

**重新理解“1,352 个静态展开到不了”**：

- 不是 1,352 个互相独立的洞，而是 **同一个根因**：这些函数没有 hard seed，④ 一次性把函数里所有块都提升。
  2,320 个根里 2,099 个不是其 IDA 段的起点；只要函数入口成为种子，它们中的大多数会被 `Expand` 的自然 call/jcc/直线覆盖。
- 用“hard root + 每个含 indirect 根的 IDA 段起点”作为 policy：覆盖 **1,969/2,320**，剩 **351**；其中 214 个在折叠函数里，
  剔除折叠区间后剩 **137**；这 137 个里绝大多数是跳表/立即数/控制流后继，并非独立动态入口（见 Q2）。
- 真正“静态不可判、必须留入口”的数量远小于 1,352；具体下界/上界需要运行 `lift-gen` 的完整 `buildAll`（含软根与跳表折叠）才能定死，
  本次不构建，只给静态估计（Q2）。

### 1.3 分量怎么来的：一个 root 一个分量，但 root != 函数

文件：`apps/emulator-lift/src/gen/lift_gen.cpp`

- `partitionComponents()`（`@2482`）：
  - `root_set = closure roots`（调用方传 `roots`）** ∪ `explorer->softRoots()`**（`@2500`） ∪ `promoted`（`@2501`）；
  - `for (root : root_set)` **每个 root 构造一个 `GenComponent comp; comp.root=root`**，从 root 起沿 `genBlockEdges` claim 块
    （`@2510-2560`）；
  - `call_ret` 边：返回 EA 若不在 `root_set`，则作为**本分量的 entry**加入 `comp.entries`（`@2545-2550`）；
  - 非 call_ret 边遇到 `all_entries` 里的 EA ⇒ 停（那是别人分量的入口，`@2560` 附近）；块被两个分量 claim ⇒ 提升成新 root 重跑；
  - 收敛后 `foldJumpTableCaseRoots()`（`@2754`）**只合并 `SoftKind::JumpTableItem` 的软根分量**（判据 `c.root == item && item_roots.count(item)`，
    `@2774`）；**closure 根永远不会被合并**（这也是 P0 的函数边界恢复只对 P0 的 ida-fn-start/软根有效，而不动 closure 根的原因）。
- `writeAotTable()`（`@3476`）把 **每个 `comp.entries` 的 EA → 拥有它的 `comp.root`** 写一行（`@3485/@3506-3509`）；
  `lift_table.inc` 的注释也写明“一行一个 entry EA”，不是全部块。
- `FnEmit::ownerOf()`（`lift_gen_emit.cpp @5169`）查的是 `entry_owner`（在 `partitionComponents` / buildAll 里算出的 entry→root 映射）。

**实测对账**（`.tmp/v13-full/logs/m1-generate.stdout` / `.stderr`，2026-12-14 全闭包）：

```
lift-gen: roots=3376 entries=35345 functions=10510 blocks=74662 insns=359331 promotions=610
lift-gen --check: roots=3376 soft-roots=7120(call=2578 store-imm=454 data-ptr=2855 jmptab=665 jmptab-item=568)
                  blocks=74664 tables=70 passes=2 out-of-text=0 undecodable=0 order=ok entry=present => PASS
```

- `lift_table.inc`：`LIFT_AOT_ENTRY` = **35,345** 行，唯一 `lift_cc_<root>` = **10,510** 个，`.ll` 的 `bb_` 标签 = **74,662** 个。
  ⇒ **35,345 不是全部块**；它只是 entry 集（roots + call 返回 + D21 跳表项等），块数是 74,662。
- 10,510 分量 = **3,376 closure 根 + 6,524 由软根拥有的分量 + 610 promotion 分量**。
  其中软根日志报 `7120` 个“new unit roots”，但 P0 把 568 个 jump-table item 分量并回 owner、另有 dropped/overlap，
  所以最终软根拥有的分量是 6,524。promotions 610 = **523 个“block claimed by two entry functions”** + 87 个“entry 没有分量 claim”（+2 个 dropped）。
- 与 `.lst` 的函数范围对比：
  - `.lst`：`proc near` 3,813 处（3,807 个 `sub_*`）· `COLLAPSED FUNCTION` 1,683 行（1,676 个唯一名字）· `START OF FUNCTION CHUNK` 502 · `COLLAPSED CHUNK` 122；
    `proc`+`COLLAPSED` 唯一名字并集 5,489。任务书的“约 4,488”在 `.lst` 文本的以上简单口径下**没有复现**（可能需要 IDA 内部函数表或排除特定 chunk；请父级给口径）。
  - 用 `proc`+`COLLAPSED`+`CHUNK` 三段 span 映射 10,510 个分量 owner：**5,979 个 span + 251 个 owner 落在 span 外**；
    分布：5,161 个 span 有 1 个 owner、299 个有 2、148 个有 3、…、最大 **302 个 owner 在同一个 span**（`0x494220`）。
  - 只映射 closure 根：**1,255 个 span + 29 个根在 span 外**；1,047 个 span 恰有 1 个 closure 根，其余 2–298 个（最大也是 `0x494220` = 298）。
  - ⇒ **一个 root 对应一个分量是真的；分量与 guest 函数不是一对一**。除了 closure 根切碎之外，7,120 个软根才是让 10,510 远大于
    函数数的另一个主要来源（6,524 个软根分量）。

### 1.4 U-ABI 里返回地址/落点需要是根吗？

**不需要。** 代码事实：

- 返回地址在 `Explorer` 里是**入口**而不是根：`entries_.insert(ret); leaders_.insert(ret); pending.insert(ret)`（`lift_gen.cpp @1408-1410`）；
  分区时它进入所属分量的 `comp.entries`（`@2545-2550`）。
- U 体入口（非 D）由 `FnEmit::run()` 发 `switch i32 %ea`，case 覆盖 `comp.entries`（`lift_gen_emit.cpp @11219-11235`）；
  D 分量的同名 wrapper `lift_cc_<root>` 对 `ea != root` 调到 `@lift_old_<root>`（`@10845-10858`），而 `@lift_old_` 由同一个
  `FnEmit` 以 `old_body=true` 发，干的仍是同一份 U 体 switch（`@11690-11728`）。
- `lift_table.inc` 的 35,345 行是 **entry EA** 集，不是全部块（74,662）；`dispatch_entries = all_entries ∪ D21 added`（`lift_gen.cpp @2688-2690`）。
  ⇒ 只要返回地址/落点在 entry 集里，U-ABI（OFF）和 D wrapper 都还能按 EA 进入；**只有当它需要被“首次送入”entry 集时，
  才需要根或软根**。
- 所以 **“不切碎后 OFF（U-ABI）仍成立”**：把 call 返回/jcc 落点从 closure roots 降为普通 entry 是现有架构支持的；
  `--closure-gate` 的 roots 对比和 `.ll` 的 switch 都以 entry 集为准。⚠ 唯一必须保留的是**静态不可判的真正间接入口**
  （computed jump / call reg / 运行时回调）：它们不能被 Explorer 静态发现，今天只能靠 closure root 注入 entry 集（Q2 给处理方式）。

---

## Q2 · “不切碎”的最小改法

### 2.1 根集应当是什么

推荐的目标语义（与用户裁决一致，只给判据不替用户拍产品取舍）：

```
root := guest 函数入口（pe-entry / call-target / ida-fn-start / 真正静态不可判的间接入口）
call 返回地址、函数内 jcc 落点、ret/jmp 之后的顺序块：不是 root
  —— 它们必须由某个 root 的静态展开覆盖；在 lift-gen 里是 entry/块，不是分量根
```

- **hard root 不减**：`pe-entry`、`call-target`、99 个 `ida-fn-start` 永远保留；`--keep-manual` 原样带过（`closure_build.cpp @285-329`）。
- **call 返回 / jcc fallthrough / ret/jmp 之后**：在函数根被播种后，`Expand` 已能覆盖；不需要根。
- **跳表目标**：若 `lift-gen` 的 S1 能识别这张表，则目标是 `SoftKind::JumpTableItem` 软根，P0 会把它的分量并回 site owner（`foldJumpTableCaseRoots`）；
  **只有作为 closure root 时它才不会被 `foldJumpTableCaseRoots` 合并**（判据 `item_roots.count(item)`，`lift_gen.cpp @2774`）。
  ⇒ 要让函数成为一个分量，跳表目标应**从 closure 根里移出**，交给 S1/P0。若表识别失败，保留根。
  本次 2,320 个 indirect root 中，IDA 能确认的跳表项 46 个；20 个 IDA span 仍有 >1 个贪心种子（最大 `0x4CA280` 10 个），
  这些种子几乎全是 jpt/imm 目标（见 2.2）。
- **立即数/offset 引用（D15/D17/D26）**：`lift-gen` 会当软根加入 entry（D26 日志：新单位根 665 / 已收 568 项）；
  作为 closure 根并非覆盖所必需。但 **root 文件同时是 `--proto-dabi-file` 的选择集**；移出会改变 D-ABI 选择集。
  实测 `0x004B92F0` 本身是 IDA 段起点（同时也被 imm 引用），所以移出时它会以“函数入口”身份保留；其余被移出的选择根需要重测并重钉 baseline。
- **真正静态不可判的间接入口**（computed `jmp reg/mem`、`call reg/mem` 的目标、运行时回调）：
  - 计算跳转在 D 体里本身就是 skip 原因（`v1: computed jump is out of scope`，`lift_gen_emit.cpp @6294`；714 root 的 skip 直方图有 **79** 个）；
  - 它们必须至少是某个分量的 entry。当前唯一能“新注入 entry”的输入就是 closure root。
  - 按用户裁决“不引入多入口 D 体”：**不需要**让 D 体接受任意 EA；现有架构已经支持多 entry 分量——D 体只在 root entry 进入，
    非 root entry 由同一 wrapper 进 `lift_old_<root>` U 体（`lift_gen_emit.cpp @10851-10856`）。因此可以把真正的动态入口作为
    **owner 函数分量的额外 entry**（不另起分量、不切函数），但需要把“entry-only EA”与“root”分开：
    - **格式/接口方案**：closure 输入增加一个“entry-only”集合（或 lift-gen 另一文件/另一列），partition 把它挂到所属函数 owner 的 `comp.entries`；
      本工具不改变 root 语义。这超出 `closure_build` 单点改动，需要另行设计分区归属与冲突处理。
    - **不改格式的兜底**：真正的动态入口继续作为 root（即残留切分）；应显式列出数量并接受，而不是伪装成“已回到函数边界”。

### 2.2 具体改 `closure_build.cpp` 的哪里

**只改规则 ④ 的提升策略**（`main()` `@448-477`）：

- 现：一次把 `uncovered` 全插进 `roots`/`why`（`@463-472`），然后重展开。
- 改为（推荐的最小种子，确定性）：
  1. 从 hard roots（以及 `--keep-manual` 带来的 99 个 ida-fn-start）展开；
  2. 若还有 uncovered census 块，**只挑一个**（最小 EA，或按可选 `--ida` 的“所在 guest 函数起点”），加入 roots，重展开；
  3. 重复直到没有 uncovered。
  这保证“候选函数入口”一次只进一个种子，同函数的 call 返回/jcc 落点随后被自然覆盖，不会再被提升。
- **Expand 不用改**：`@151-172` 已经在跟 call 返回与 jcc 两臂；这正是“让覆盖自然成立”的前提。不要把 call 当终止符。
- **可选 `--ida <lst>`（边界恢复）**：对每个 uncovered 块，若它落在 `proc near/endp` 或 `COLLAPSED FUNCTION` 内，
  优先提升该 span 的起点；没有 span（chunk / orphan，例 `0x51C140`）则退回“最小 EA 种子”。
  - 这会把当前 20 个多根 span 的 entry 收成一（约 1,250 根 + 11 个 IDA 外种子）；
  - 代价：给生成器引入 `.lst`（只读语料）依赖；chunk/orphan 仍不可靠；`proc` 不能覆盖 502 个 `START OF FUNCTION CHUNK` 与无 header 的 CRT 初始化区。
  - **推荐先实现最小种子（不需要 `.lst`）**；`--ida` 作为可选的“更接近函数入口”的第二档，并保留 fallback。
- **`--keep-manual` 保持**：`closure_build.cpp @285-329` 的手工 overlay 逻辑不动；99 个 `ida-fn-start` 仍是 hard root，
  重生成必须带 `--keep-manual`（否则工具按现状 exit 2 拒绝写入，这正是期望的行为）。

### 2.3 “重生成”的前置阻塞：census 输入不在仓库

`closure_build` 的输入是 `--exe` + `--census`（一行一个实际执行过的块 EA，`closure_build.cpp @18-27/@331-353`）。
本次在仓库与 `.tmp` 里**没有找到 census 输入文件**（只找到引用 closure 命令的构建日志）；原始 census 可能随旧解释器/历史工作流失散。
因此：

- **不能直接按原口径重跑** `emulator-lift-closure --census ...`。
- 但可以做一次**覆盖等价的最小种子裁剪**（本次审计的贪心脚本就是这个数学形状）：以 **现有 closure.txt 的全部根**为“需要保持覆盖的目标集”，
  保留 hard roots，再贪心补最小种子，直到每个旧根都能从新 roots 静态展开到达。这样旧根的静态可达闭包是新根闭包的超集 ⇒
  原先由旧根覆盖的 **全部 census 块**仍被覆盖（因为每个旧根都被新种子覆盖）。
  - 读数：新种子 **1,308** = 1,056 hard + 252 个新增；对 3,376 旧根全部覆盖（贪心脚本 `greedy2.py` 输出 `uncovered old roots after greedy 0`）。
  - 新增 252 个的形态：125 个 imm/offset 引用、77 个 after-ret、36 个 jpt、6 个 span-start、5 个 after-jmp、2 个 call-return、1 个 mov。
    ⇒ 其中 **161 个（125 imm + 36 jpt）是 lift-gen 本身就静态可发现的软根**；其余多是 IDA 没标出的函数/代码区起点。
- 因此建议：**给 closure_build 加 `--prune <old closure.txt>`（或等价模式）**，把“旧根集”当作覆盖目标集，产出的就是可复现的
  `aot/closure.txt`；而不是让下游手改。若父级能找回 census，也可以直接用新规则重跑 census。
  这一项是 **S1/S2 的显式前置**，不应默认为“重跑一下就完”。

### 2.4 跳表 / branch 目标在函数内的逐类判据（事实 + 推荐）

| 形态 | 是否需要 closure root | 事实依据 | 推荐 |
|---|---|---|---|
| guest 函数入口（call-target / pe-entry / ida-fn-start） | 是（hard root） | `closure_build` ①② + manual；`lift_gen` 每个 root = 一个分量 | 保留 |
| call 返回 / jcc fallthrough | 否 | `Expand @151-172` 覆盖；`Explorer @1408/@1429` 加入 entry；U/D wrapper 都支持 entry | 从 root 降为 entry/块 |
| ret / jmp 之后的顺序块，在同一函数内 | 否 | 同上；函数根播种后直线/后继可达 | 同上 |
| 函数内跳表目标（表已被 S1 识别） | 否（优先） | S1 `JumpTableItem` 软根 + P0 fold 归并 owner；但 closure root 不参与 fold（`@2774`） | 从 closure 根移出，交给 S1/P0；识别失败的表保留 root |
| 立即数/数据指针目标（D15/D17/D26） | 否（覆盖上）；但影响 D-ABI 选择 | lift-gen 会静态收成软根；root 文件同时是 D-ABI 选择集 | 覆盖上不设 root；若需要 D-ABI 选择，显式并集/解耦选择集 |
| computed jmp/call 目标、运行时回调 | **必须有 entry** | 静态不可判；S1/D26 找不到；当前只能靠 closure root 注入 entry | 作为 owner 函数的 entry-only（不切分量）；若不改格式则暂时留 root 并记账 |
| IDA 未识别区（chunk / orphan / collapsed 外） | 视情况 | 例 `0x51C140`（CRT 初始化区）；`0x51C14A` 等 call 返回都由它覆盖 | 用最小种子兜底；不要强行用 IDA `proc` 当唯一边界 |

**“改后仍要留根”的集合（本次静态估计）**：按最小种子口径是 **252 个新增种子**（§2.3）；其中 125 imm + 36 jpt
可由 `lift-gen` 的 D26/S1 静态软根发现，若选择移出 closure 根则不需要 closure 根（但可能仍保留为独立软根分量，且必须重核 D-ABI 选择集）。
剩余约 **91 个**（77 after-ret / 6 span-start / 5 after-jmp / 2 call-return / 1 mov）是不被现有静态规则解释的候选，需要 closure 根
或 entry-only；其中 77 after-ret / 6 span-start 多是 IDA 未识别函数/代码区的起点（如 `0x51C140` 这一族），
真正 computed-jump / call-reg 的“静态不可判”入口量级更小。精确集合只能由一次完整的 `buildAll`（含软根 + S1/P0 折叠）定格，
本次不构建，因此这里只报量级。

**对 `dabiUnsupportedReason` / skip 直方图的读数**（用 741 条 `skip 0x...` 行独立解析，`.tmp/unsplit/skipmap.py`）：

```
fs:/gs 245 · x87 232 · S5 no migrated shape 136 · computed jump 79 · div 31 ·
D-D canonical 9 · atomic 4 · MMX/SSE 1 · intrinsic 1 · segment 1 · cmpxchg 1 · SSE 1  = 741
```

- `computed-jump 79` 是 `protoDabiNeedsCpuReason` / `emitTerminator` 对 D 体拒绝计算跳转的直接体现（`lift_gen_emit.cpp @11060-11123`、`@6294`）。
- 跳表本身不是 `dabiUnsupportedReason` 的那个“computed jump”；但若表项根未被 P0 折叠成 local switch，站点所在的
  间接 `jmp` 仍是计算跳转（D 体拒绝）。因此把跳表目标交给 S1/P0 折叠，是能让函数成为一个分量的关键。

---

## Q3 · 影响面（能预判的）

### 3.1 新 root / specialized / skipped 量级

**新 closure 根**（脚本 `greedy2.py`，以旧根集为覆盖目标；口径见 §2.3）：

| 方案 | 新根数 | 说明 |
|---|---:|---|
| 当前 | 3,376 | 3376 = hard 1,056 + 2,320 indirect |
| 最小种子（推荐最小改动） | **1,308** | 1,056 hard + 252 新种子；覆盖 3,376 旧根；20 个 IDA span 仍 >1 根（最多 10 个，`0x4CA280`） |
| 最小种子 + 先选 IDA span 起点 | **约 1,250 + 11** | 20 个多根 span 各收成 1；11 个根在 IDA span 外；若与 3,376 旧根同样以覆盖目标，约 1,261 |
| 严格 function-only（只保留入口 + 真动态） | 估计 **约 1,150–1,260** | 需把 161 个 imm/jpt 静态软根目标移出，并处理真动态 entry；未实测 |

**新 `specialized` / `skipped`（D-ABI 全闭包选择）**：

- 当前：`specialized=2635 skipped=741 of 3376`（`.tmp/v13-full/logs/m1-generate.stderr:621`）。
- 把 741 个 skipped root 按 IDA span 归并：**596 个 span 至少有一个 skipped root**（534 个 span 全部 root 都 skipped，
  62 个 mixed，659 个 span 全部 specialized；共 1,255 个有 closure 根的 span）。
- 合并成“一个函数一个 D 体”后，按“函数内任一旧 skipped root ⇒ 整函数 skip”的上界模型：
  - `specialized` ≈ **659–721 个函数**（659 全 specialized + mixed 至多 62）；
  - `skipped` ≈ **534–596 个函数**（534 全 skipped + mixed 至多 62）；
  - 当前 `specialized` 是 **2,635 个根**；合并后根数口径变化，**这是大幅下降**（约 −73%～−75%）。
- 这是外推，不是实测：合并后 D 体扫描的是**整个函数分量的块集合**，会把旧时不属于任何 closure root 的块也纳入，
  x87/fs/S5/computed-jump 可能让更多函数 skip；另一方面，仅能经动态 entry 到达、不在 root 静态闭包里的块仍走 U 体，
  不一定让 root D 体 skip。**只有重生成后读 `proto-dabi:` 报告才能定**；判据仍是 `specialized+skipped == roots`。
- 实测命令（不构建时建议用已有 binaries，但本轮未跑）：`emulator-lift-gen --check ...` + `--proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported`，
  读 `proto-dabi: specialized=… skipped=… of …` 与 741 条明细的按 reason 直方图。

### 3.2 `closure.txt` 行数、五闸、测试/工具钉点

- `closure.txt` 当前 **3,394 行 = 18 行头 + 3,376 根**；新文件（若 `--prune` 产 1,308 根 + 相同头）约 **1,326 行**；头注释需要改规则说明（因此行数会再变）。
- `lift-gen --check` 五闸（`apps/emulator-lift/src/gen/lift_gen.cpp`）：
  - ① 格式 `parseClosureFile() @3221-3260`：`0x`+8 位 hex；② 严格升序（同函数）；③ 可解码、④ 在可执行节、⑤ `entry` 必在
    `checkClosureRoots() @3271-3295`；汇总 `printClosureSummary() @3298-3312`。**五闸的代码和通过条件不变**。
  - 变的是读数：`roots=` 从 3,376 降到约 1,308；`blocks=` 预计仍约 74,662（软根/S1 仍会覆盖内部块）；`promotions` 预计从 610 明显下降；
    `soft-roots` 可能略变（不保证不变）；`tables=70`/`passes=2` 需重测。`--closure-gate` 在生成那一趟做的“文件根集 == 实际根集”
    比较（`lift_gen.cpp @4624-4645`）逻辑不变。
  - `lift-gen --check` **不会**新增“根不能是 call 下一句/jcc 落点”的判据；这需要新守卫（见 Q4）。
- 测试 / 工具钉点（`rg '3376|indirect-entry|closure\.txt'` 的实查结果）：
  - **没有** `tests/**` 或 `tools/test/**` 断言 `3376`、`indirect-entry` 或具体 closure root 列表。
  - `apps/emulator-lift/tests/closure_imm32.cpp`：断言 `0x004F80E0` **不在** closure.txt（根已删，仍成立）；且
    `0x004F80E0`/`0x00513B90`/`0x0041389A` 在派发表且 `.ll` 有 define（它们由 D26 imm32 软根发现，不依赖 closure root）。
  - `apps/emulator-lift/tests/lift_aot_ir_verify.cpp`、`apps/emulator-lift/tests/cmake/lift_aot_split.cmake`：只消费生成物/对账函数数、entry 数，无数字写死。
  - `apps/emulator-lift/tests/ir/roots_golden.txt` / `roots_rep.txt`：手工测试输入（函数/中段入口），不是对 `aot/closure.txt` 的断言。
  - `tools/test/tail-handoff.test.mjs`：源码形态断言（`HandoffKind`、`emitProtoHandoff`、S2 SCC/后置条件），**没有** 19/69/81 等数值钉；
    `du-call.test.mjs` / `lift-ud-gate.test.mjs` / `root-proto-phi.test.mjs` 同为源码形态。
  - `tools/mutate-check.mjs @3081-3097` 有 `lift-closure-imm32` 的既有 mutation 条目（钉三个 imm32 EA 的发现）；按用户裁决**不新增** mutation 条目，该既有条目保持。
  - 需同步的**文档/需求**（非测试）：`data/requirements/01M9SFTCFTD7TTQQNJTBSMFPAT.md`（3376 多次）、
    `01M9R2KAWEN3VTFCGQVV3RPWQZ.md`、`01M9SCS8AKZ550C33N1R0FNG90.md`、`01M9RHFC9QPV6V8Z9SDPFX3P88.md`、
    `01M9SM2SSDV0NQ6P1ATPB3M01K.md`、`01M9R2K0TRR800XA2K0HMDYM10.md`；`docs/03-emulator/aot-function-abi-design.md` 等。
    这些是后续 rebaseline 的事项（只在 main 改），不是本次只读审计的范围。

### 3.3 S1–S3 尾转 / 环闸口怎么变（64-bit 静态图复核）

用 `.tmp/tail/s1-lift_aot.ll`（S1 形状，handoff kind 6 = 静态跨分量 jmp/jcc/fallthrough）重解析：

- kind 6 = **1,822** 个站点；按 IDA span 映射：**1,786 个同一函数**、**36 个真跨函数**。
  （任务书给 1,784/38；差异 2 是 IDA chunk/未识别段映射口径，整体 98% 同函数的结论不变。）
- 1,786 个同函数站点里：
  - 1,324 个目标是 D root（closure `indirect-entry` 根）；
  - 338 个目标是“soft-or-promo”owner，其中 **336 个 owner 是 promotion**（`block claimed by two entry functions` 那 610 个里的）；
  - 107 个目标是非 root entry、owner 是 closure `indirect-entry`；
  - 17 个目标是非 root entry、owner 是 `call-target`；
  - **只有 2 个目标 owner 是软根**（`0x50C314`；站点 `0x50C2BA → 0x50C319`，是 `bb_tail` 非 `bb_exit`）。
  ⇒ 闭包根不切碎后，**约 1,784 个同函数跨分量边**会变成局部 `br`；剩下约 **38** 个跨分量静态边
  （36 个真跨函数 + 2 个软根 owner 的同函数边）。
- **81 个环闸口站点**：在 `.tmp/tail/s3-lift_aot.ll` 中按 kind 5 HANDOFF 定位，得到 81 个 `(source block, target)`
  站点；`source` 与 `target`（以及 `component root` 与 `target`）**全部落在同一个 IDA 函数段**（`.tmp/unsplit/cycle.py`：
  `same IDA function: 81 different: 0 unmapped: 0`）。⇒ 闭包不切碎后这 81 个边会局部化，S2 的 SCC 图应变成
  **0 个非平凡 SCC / 0 节点 / 0 闸口站点**。
- **建议：保留 S1–S3，不回退**。原因：剩余的 ~38 个真跨函数/软根跨分量静态边仍走 `tryProtoTailTransfer` / `@lift_call_guest`；
  S1 的来源分类对 hook/dyn/resume（尤其是 254 个动态目标、438 个 D→U resume）仍是诊断面；S2 的环闸口在 0 站点时是安全网。
  改动完成后应把 `proto-dabi-tail:` 的 `cycle-sccs=0 cycle-nodes=0 cycle-gate-sites=0` 作为预期读数；若仍非 0，说明还有别的切分源
  （软根/ promotions）把函数切开，应回到 Q2.4 的软根问题。
- `bb_tail_` 标签数、`transferred-droot` / `transferred-uref` 会从当前 1,741 个（1,259 + 482）大幅下降（估计到 ≈38 量级）；
  本轮没有当前 ON 的 `proto-dabi-tail:` 现场重测，需按 Q4 复测。

### 3.4 `lookups` 预期

当前 ON 全闭包 boot-240 的 `table lookups = 2,452,255`（S3 后），OFF 2,243,809.5（历史）。1,784 个跨分量静态站点局部化，
预计减少派发/尾转路径，**不应回升**；但必须以重新生成的 ON 全闭包 boot-240 `--stats` 读数为准（Q4 的验证命令）。

---

## Q4 · 分提交计划与守卫

### 分提交步骤

> ⚠ 前提：原 census 输入不在仓库（§2.3）。下面的 S1/S2 假设采用“`--prune` 旧 closure + PE”生成新根；若父级能恢复 census，
> 可把 S1b/S2 换成“用新规则 + census 重跑”。**每一步的根集变更都必须单独 review，不与代码重构混在一起。**

**S1 · 只改 `closure_build` 的提升规则（不动 `aot/closure.txt`）**

- 改 `apps/emulator-lift/src/gen/closure_build.cpp:main()` 的 ④（`@448-477`）：每次只提升一个最小种子并重展开；
  更新文件头 `@30-44` 的规则说明（说明 call/jcc 已由 Expand 跟随，不再批量提升；`③` 仍是 ④ 的子集）。
- 可选在同一次或下一次加 `--ida <lst>`（优先 IDA span 起点）；不建议和核心规则同一提交。
- 独立绿判据：
  - 构建 `emulator-lift-closure` 通过（不要求运行产品）；
  - `emulator-lift-gen --check aot/closure.txt` 仍 PASS（旧 closure 合法；五闸代码未变）；
  - 旧 `closure_imm32` 等既有测试不因源码改动新增失败（若只改规则、旧文件未变，生成物也不应变化）。
  - 若加 `--prune` 模式：对旧 closure 产出的新根集必须是**旧根集的覆盖保持子集**（每个旧根都能从新 roots 静态到达；
    工具自身打印/断言 `uncovered old roots = 0`）。

**S2 · 用 `--prune` 生成并提交新的 `aot/closure.txt`（只改这一个入库件 + 头部注释）**

- 生成：`emulator-lift-closure --exe <PE> --prune aot/closure.txt --out <tmp>/new-closure.txt --keep-manual`（参数名以 S1 实现为准）。
  确认产出的根数约 1,308（或 `--ida` 档约 1,260），头注释更新“提升规则”和“ida-fn-start 仍需保留”。
- 独立绿判据：
  - `emulator-lift-gen --check aot/closure.txt` **PASS**（五闸；`roots=` 降为新值，`blocks≈74662`）；
  - `--closure-gate` 生成一趟通过（`roots=` 与文件一致；`--table` 35,345 是否变化不作判据，但需记录）；
  - `lift-closure-imm32` 仍 PASS（`0x4F80E0` 不在 closure；三行为派发表）；
  - `git diff` 中 closure.txt 只有根行增减 + 头注释；没有 `data/**`/`docs/**` 修改（rebasing 放后续）。
- 直接失败的红判据（这些应在 CI/人工复核里出现）：新根集不是旧根集的覆盖保持子集；或 `--check` 的 `out-of-text/undecodable/order/entry` 任一非绿。

**S3 · 生成物与 D-ABI baseline 重测（可独立绿的“读数”提交）**

- 用新 closure 重新生成 `out/aot`（构建命令由父级按现有流程执行，本轮未跑），记录：
  - `lift-gen: roots=… entries=… functions=… blocks=… promotions=…`；
  - `proto-dabi: specialized=… skipped=… of …` 与 skip 直方图；
  - `proto-dabi-tail:` 的 `candidates-droot/uref`、`skipped-cycle`、`cycle-sccs/nodes/gate-sites`；
  - boot-240 OFF/ON 指纹（`exit` / `frames` / `stop @` / arena / `table misses`）+ `table lookups`。
- 独立绿判据（用户口径）：
  - OFF boot-240 指纹与改动前一致；
  - ON 全闭包 boot-240 指纹一致、`table misses=0`、`specialized+skipped==roots`、`table lookups` **不高于** 改动前的 ON
    （当前 2,452,255；OFF 仍 2,243,809.5）；SAVE10 的 union/续延指纹若属于本次验证面，需重核（`0x4B92F0` 是 span 起点，预期仍在选择集，但必须实测）。
  - `--restore-off` 收工（见验证命令）。
- 若 S3 发现 `specialized` 大幅下降或 SAVE10 回归，**不要**用放宽 skip/改语义的方式硬绿；按“需要用户裁决”停。

**S4（可选、需另单）· 软根折叠 / 真动态 entry-only**

- 需要在 `partitionComponents` 里把“函数内的软根”（D15/D17/D26、非入口 D14）与 closure 根一起归到 guest 函数 owner，
  但 P0 目前只允许 `SoftKind::JumpTableItem` 合并（`lift_gen.cpp @2693-2795`）。
- 真动态 entry 需要 entry-only 输入 + 分区归属；这是独立设计，**不要**在 S1–S3 里顺手做。
- 若用户只想要“闭包根不切碎”，S1–S3 已达成主要效果（D-body 静态跨分量边 ~1,822 → ~38）；但这**不等于** 10,510 分量→函数数。

### 守卫（不新增 mutation 条目）

1. **红测试 A（按用户建议，但加最小性判据避免误杀）**：新增 CTest（或 `tools/test` 的 C++ 测试）读 PE + `aot/closure.txt`：
   - 对每个 `# why: indirect-entry` 根，若它是某条 `call`/`jcc` 的 fallthrough（由 PE 解码或 `.lst` 前驱判），
     再检查它**是否被其它根的静态展开覆盖**；若被覆盖 ⇒ FAIL。
   - 当前文件会大面积红（967 call 返回 + 506 jcc fallthrough 可直接证明）；S2 后应红为 0（贪心最小种子中只有 2 个
     call-return 种类，且它们是未被其它根覆盖的真正种子，按本判据不误杀）。
   - 若用户坚持更简的“任何 root 不得是 call 下一句”，会误杀 2 个最小种子；除非先证明它们也是函数入口，否则不建议。
2. **红测试 B（函数切分，面向最终目标）**：读 `.lst` + `aot/closure.txt`，断言
   “每个 `proc near`/`COLLAPSED FUNCTION` 至多一个 closure 根（或没有）”。当前文件必红（最大 298 根/函数）；
   但**最小种子方案仍有 20 个 span >1 根**，所以这条测试只有在 S4/严格 function-only 完成后才会绿。若采用它，
   必须在 S2 之前或同批决定是否把 58 个额外种子（jpt/imm）移出，否则会红。
3. **确定性守卫**：`closure_build` 的输出对相同 `--exe` + 输入集必须逐字节相同（当前实现已用有序容器；可加一个运行两次比对的小测试，
   但需要输入 fixtures；若 census 不可得，可对 `--prune` 的旧 closure 输入做两次比对）。
4. **覆盖不退化守卫**：S2 的 `--prune` 必须断言“每个旧根仍可从新 roots 静态到达”；生成后 `lift-gen --check` 的 `blocks` 不应下降
   （若下降，说明把某个只有旧根能覆盖的块丢了——立刻红）。
5. `lift-gen --check` 五闸与 `--closure-gate` 保持原样；不增加 mutation 条目（`tools/mutate-check.mjs` 的现有 `lift-closure-imm32` 条目不动）。

### 验证命令（供 S2/S3 执行；本轮未执行）

```bash
cd apps/emulator-lift

# 1) closure_build（S1 后的 prune 模式；--census 若可得则换回 census）
./out/emulator-lift-closure --exe <AGE.EXE__dumped.sectfix.EXE> \
  --prune aot/closure.txt --keep-manual --out <new-closure.txt> --verbose

# 2) 五闸 / 根集自洽（生成器对新的 closure）
./out/emulator-lift-gen --check aot/closure.txt --exe <AGE.EXE__dumped.sectfix.EXE>

# 3) 全闭包生成 + D-ABI skip（读 roots/soft-roots/blocks/functions/promotions、specialized/skipped、proto-dabi-tail）
./out/emulator-lift-gen --exe <AGE.EXE__dumped.sectfix.EXE> \
  --roots aot/closure.txt --closure-gate --split 1 \
  --proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported \
  --out <tmp>/lift_aot.ll --table <tmp>/lift_table.inc --pin <tmp>/lift_pin.h

# 4) macOS 测量（.tmp harness；先确认 node tools/experience.mjs status = INACTIVE）
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-after-unsplit   # OFF 产品档
bash .tmp/v13-onmac/iterate.sh --roots aot/closure.txt --label on-unsplit --split 1 --stats --hard-timeout 3600
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore          # 收工回 OFF 产品档
```

- 指纹判据：`exit` / `frames` / `stop @` / arena 三元组 / `table misses` 逐位相同；`insns` 不作判据。
- `lookups` 用 ON boot-240 的 `--stats` 读数与改动前 2,452,255 对比，应不回升。
- 产物与结果落 `.tmp/**`，⛔ 不进 `out/` 之外的产品树。

---

## 需要用户裁决的点

1. **接受“函数级 D-ABI”的覆盖率变化吗？** 闭包根合并成函数入口后，`--proto-dabi-file aot/closure.txt` 的 `specialized` 可能从
   2,635 根降到约 0.66–0.72k 个函数（按旧 skip 归并的外推）；整函数因 x87/fs/S5/computed-jump 被 skip 的比例会上升。
   若不能接受，需要把“函数边界”与“D-ABI 分量粒度”分开（例如保留小块 D 体/部分函数体），这又回到用户不想要的 EA 分发形状——
   需明确取舍。
2. **root 文件是否继续兼任 D-ABI 选择集？** `aot/closure.txt` 同时是 `--roots` 和 `--proto-dabi-file`。裁剪会改变选择集；
   本轮特别确认 `0x004B92F0` 是 IDA span 起点（不会因裁剪丢失），但其它被选中的 closure root 会被移出。
   是否允许“closure 根集”与“D-ABI 选择集”解耦（各自输入），或维持同文件并重钉 SAVE10 baseline？
3. **要不要做严格 function-only（目标约 1,150–1,260 根）？** 这需要把 161 个 imm/jpt 静态软根目标移出 closure roots，
   并处理 `partitionComponents` 的软根折叠（P0 目前只 fold `JumpTableItem`，`lift_gen.cpp @2774`）；
   否则最小种子方案仍有 20 个 IDA span 多根（最大 10 个）。请选择是否作为本次 S1–S3 的范围内交付，还是另开单。
4. **真正的动态间接入口怎么办？** 按用户裁决不引入多入口 D 体；建议把它们作为 owner 函数的 entry-only（U 体 switch 承接，D wrapper 非 root entry 走 `lift_old_`），
   而不是另起 root；但这需要 closure 输入格式 + partition 的小扩展。若暂不做，是否接受把这类 root 暂时保留并明确记账（数量需完整 buildAll 才能定）？
5. **census 缺失怎么处理？** 采用 `--prune` 旧 closure 的“覆盖保持最小种子”作为新输入（本次审计的 1,308 读数即此形状），
   还是要求找回原 census 再重跑？两条路的 closure.txt 都确定性可复现，但 `--prune` 的输入语义需要写进工具的头注/`--help`。

---

## 命令与证据附录

### 本次审计使用的读命令（只读）

```bash
# 现状/边界
git status --porcelain
wc -l apps/emulator-lift/aot/closure.txt
grep -c '^0x' apps/emulator-lift/aot/closure.txt
for t in pe-entry call-target indirect-entry ida-fn-start; do
  printf "%s: " $t; grep -c "why: $t" apps/emulator-lift/aot/closure.txt; done

# 生成物计数（现有 out/，只读）
grep -c '^LIFT_AOT_ENTRY' apps/emulator-lift/out/aot/lift_table.inc          # 35345
grep '^LIFT_AOT_ENTRY' apps/emulator-lift/out/aot/lift_table.inc |
  sed 's/.*, \(lift_cc_[0-9A-F]*\)).*/\1/' | sort -u | wc -l                # 10510
# .ll bb_ 标签（parts 去重）
python3 - <<'PY' ... # 74662（脚本见 .tmp/unsplit）
PY

# .lst 函数口径
grep -c ' proc near' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst    # 3813
grep -c ' endp'      corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst    # 3813
grep -c 'COLLAPSED FUNCTION' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst # 1683
grep -c 'START OF FUNCTION CHUNK' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst # 502
grep -c 'COLLAPSED CHUNK OF FUNCTION' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst # 122

# 旧全闭包日志读数（只读）
sed -n '1,25p' .tmp/v13-full/logs/m1-generate.stdout
rg -n 'specialized=|skip 0x|proto-dabi-tail|proto-dabi-handoff-sites' \
  .tmp/v13-full/logs/m1-generate.stderr | head
rg -c 'skip 0x' .tmp/v13-full/logs/m1-generate.stderr   # 741
rg -c 'block .*is claimed by two entry functions' .tmp/v13-full/logs/m1-generate.stderr # 523
rg -c 'entry .*has no component claim' .tmp/v13-full/logs/m1-generate.stderr # 87
```

### 本次生成的只读分析脚本 / 输出（均在 `.tmp/unsplit/`）

| 文件 | 用途 / 关键读数 |
|---|---|
| `analyze.py` / `analyze.out` | closure 根 vs `.lst` 函数；2,320 indirect 根全不在 hard 可达集；74? / 根数分布 |
| `analyze2.py` / `analyze2.out` | 根分类、IDA span 映射、policy 覆盖 1,969/2,320、leftover 351 |
| `breakdown.out` | 2,320 的前驱/引用形态；push;ret=0；jpt 46、jcc 目标 460、imm 127 |
| `leftover.py` | policy 后 leftover 的细分（collapsed-span 之外 137） |
| `greedy2.py` / `greedy2.out` / `greedy_seeds.txt` | 以旧根集为覆盖目标的最小种子：**1,308 = 1,056 + 252**；`uncovered old roots=0` |
| `crossfunc.py` / `crossfunc2.py` | S1 kind6 1,822；同函数 1,786 / 跨函数 36；同函数目标 owner 里 1,784 会随闭包合并，2 个软根 owner |
| `cycle.py` | S3 kind5 的 81 个环站点；source/target/root 全在同一 IDA 段；`same=81 diff=0 */unmapped=0` |
| `skipmap.py` | 741 条 skip reason 与 IDA span 归并；1,255 span 有根；596/534/62/659 的外推基础 |
| `analyze*.py` 中的 span 口径 | `proc near` + `COLLAPSED FUNCTION` + `START OF FUNCTION CHUNK`；chunk/orphan 见 §1.3 |

### 关键源码锚（本审计直接引用）

- `apps/emulator-lift/src/gen/closure_build.cpp`
  - 规则 ①–④ 注释 `@30-44`；`Expand::run()` `@135-192`（call `@151-156`、jcc `@164-172`、停于已解码 `@180-182`）；
  - 手工 overlay / `--keep-manual` `@285-329`；规则 ④ 批量提升 `@448-477`（`@463-472` 是批量提升点；`@473-475` 收敛检查；没有 prune）。
- `apps/emulator-lift/src/gen/lift_gen.cpp`
  - `Explorer::explore()` call 返回进入 entries `@1408-1410`，jcc 两臂 `@1429-1434`；
  - `partitionComponents()` `@2482`：`root_set` 加软根 `@2500`、每个 root 建分量 `@2510-2513`、call_ret 成 entry `@2545-2550`；
  - P0 `foldJumpTableCaseRoots()` `@2754`：只合并 `item_roots` `@2774`；closure root 不合；
  - `writeAotTable()` `@3476`：一个 entry 一行 `@3485/@3506-3509`；`--check` 五闸 `@3221-3312`；`--closure-gate` 根集比较 `@4624-4645`。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp`
  - D 体拒绝计算跳转 `@6294`；`protoDabiNeedsCpuReason` `@11060-11123`（fs/gs `@11108`、x87、SSE、div 等）；
  - U 体 `switch i32 %ea` `@11219-11235`；D wrapper 非 root 走 `lift_old_` `@10845-10858`；
  - `old_body` 发射循环 `@11690-11728`；`dabiUnsupportedReason` `@2350`；`ownerOf` `@5169`；
  - S2 环闸口 `computeProtoTailCycleSites()` `@11408`；S1/S2/S3 `HandoffKind` 定义 `lift_gen_emit.h @288-297`。
- 现有日志：`.tmp/v13-full/logs/m1-generate.stdout`（roots/entries/functions/blocks/promotions、soft-roots、tables、passes）、
  `.tmp/v13-full/logs/m1-generate.stderr`（741 skip 明细、610 promotions、JMPTAB/S1/D14-D26 汇总）。
