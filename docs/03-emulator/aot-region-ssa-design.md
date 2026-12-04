# region 内 SSA（第一级：单前驱直连边不切断）—— 实施契约

> **这是什么**：**实施契约**（判据 / 快照形状 / 与阶段 1 的解耦 / 守卫 / Gate / 未做），给实现者与后来者照抄。
> ⛔ **不是读数文档**：口径、静态基线、派发构成、量级推导全在 `repo:docs/03-emulator/aot-gpr-ssa-evaluation.md`；
> region 普查读数在 `.tmp/aot-gpr-ssa/region/region-census.md`（gitignored、不随本文件入库）。本文只写判据，不复述读数。
> ⛔ **以下不是已完成状态**：每条都是**待实现**的合同；标 `[模型]` 的数字是"按该判据过滤会少发多少"的上界，
> **不是已实现收益**，⛔ 不进任何测试断言。
> **行号口径**：全部取自 `.tmp/aot-gpr-ssa/regionA/design.md`（以 `efa86c5` 为基准、写在阶段 1 入库之后）。
> ⛔ 任务正文那组 `loadReg :1223-1231` / `flushRegs :1239-1246` 是 `663ac67`（阶段 1 之前）的旧行号，不要用。
> **抽查方法**（换 HEAD 或怀疑行号漂了，先重做再看正文）：`cd apps/emulator-lift` 后
> `rg -n '^std::string FnEmit::loadReg' src/aot/lift_gen_emit.cpp` → 期望 `:1725` · `rg -n '^void FnEmit::invalidateRegs' …` → `:1762` ·
> `rg -n '^void FnEmit::emitBlock' …` → `:6616`；另两条**非定义行**：`rg -n 'flushBlockExit\(\{target, fall\}' …` → `:3054` ·
> `rg -n 'flushBlockExit\(\{ea\}' …` → `:2840`。落盘时这 5 条全部命中（任务正文给的 6 个符号行号在 HEAD 上也都对得上）。

> ★ 本文引用的分析脚本在 `apps/emulator-lift/tools/analysis/*.mjs`（`region_census.mjs` / `ir_census.mjs`；跑法见 apps/emulator-lift/tools/analysis/README.md）。
> 2026-12-01 那批 python 一次性脚本的归档已于 2026-12-02 移除；下文出现的 `.tmp/…` 是当时的工作路径（已不存在）。

## 1. 目标与形状

### 1.1 一句话

边 P→Q 满足判据时**不切断** P 的 GPR 缓存：Q 直接用 P 出口的 SSA 值，P 出口不写 `%st`、Q 入口不读 `%st`。
范围 = **块内指令流的第一级**：无 phi、无 join、不跨 component，`%st` 仍是 region 边界。
开关由 CMake **默认 ON**（2026-12-04 起；`-DLIFT_AOT_GPR_SSA=OFF -DLIFT_AOT_GPR_SSA_JOIN=OFF` 可回基线，JOIN 硬依赖 SSA）；OFF（`S0A0`）与今天**逐字节相同**。

### 1.2 为什么不是「不清缓存」

- **【事实】** `comp_.blocks` 是 `std::map<EA, GenBlock>`（升序），`run()` 按 **EA 升序**发射（`:6755-6758`）⇒ **CFG 序 ≠ 发射序**，Q 可能先于 P 被发射。
- **【事实】** `reg_cache_[9]` / `reg_dirty_[9]` / `st_gep_[9]` 是 **FnEmit 的 C++ 成员**（`:1626-1632`），不是 IR 的值；`invalidateRegs()`（`:1762-1768`）在每个 `bb_*` 开头整份清（`emitBlock :6627`）。
- **【推断】** 所以「让 C++ 状态自然延续」只在"P 紧邻 Q 发射"时成立；而 Q 可能先发射、P 也可能有多个后继（一份状态要被多个目标各取用一次）⇒ 必须按边**显式传递**。

**契约形状（4 条，照抄）**：

1. 在 P 的 block-exit flush（`:6693-6695`）**之后**、下一个块开始之前拍快照 `exit_cache_[P] = { reg_cache_[0..7], reg_dirty_[0..7] }`；
2. 在 Q 的 `emitBlock` 开头：`cacheFree(P→Q)` 为真则用 `exit_cache_[P]` **恢复** 0..7，否则走今天的 `invalidateRegs()`；
3. **slot 8（EFLAGS）与 `st_gep_` 一律不跨**：`st_gep_` 是块内寿命；slot 8 的 base 字由本块 `flags_` 的 `need_in` 重新决定（`:6639-6642`），跨块复用会把"本块没物化过"的 base 字当权威 ⇒ 目标入口清 8；
4. **但 slot-8 的 store 不能省**：`flushRegs` 对 `i == 8` 恒写（跳过条件只对 `i < 8`，`:1747`）。A 跳整条 GPR flush 时必须**单独补发一次** `store i32 <flags>, ptr stGep(8), align 4`，否则目标块 `need_in` 的 `FromBase` 位读到旧 flags ⇒ 新函数 `flushFlagsOnly()`：只写 slot 8（若 dirty）、**保留** 0..7 的 dirty 位（清了下游就丢值）。这是 A **唯一**的"额外"flush，不是可选项。

### 1.3 开关与 OFF 的形状

- 与阶段 1 的 `--gpr-live-flush` / `LIFT_AOT_GPR_LIVE_FLUSH` **同一形状**（判据代码里这个成员叫 `a_on_`），但默认值不同：A/B 的 `LIFT_AOT_GPR_SSA` / `LIFT_AOT_GPR_SSA_JOIN` 自 2026-12-04 起 CMake 默认 **ON**；`LIFT_AOT_GPR_LIVE_FLUSH` **仍缺省 OFF**（其 dropped / doing 裁决另案）。统计档 `--gpr-ssa-stats`（`gpr_ssa_stats`）：**只 CLI、CMake 不传**。
- 两开关都关 ⇒ preds/succs 那段**整段跳过**（纯 C++，⛔ 不 `tmp/add/put`）⇒ `S0A0` 逐字节不变是**结构性**的（连计算都不发生），不是靠"没把 IR 写出去"。

## 2. 判据（只此一份）

⛔ 本节两条函数是**唯一**一份判据：seed 与 flush 读同一份 `preds_` / `succs_`；⛔ 不写第二套边判据。

### 2.1 图：`genBlockEdges` 是边的唯一来源

- `genBlockEdges`（`:6798-6822`）：`!terminated` ⇒ 一条 `last.ea + last.length`（**fall-through 算前驱**）· `Jmp imm` ⇒ 目标 · `Jcc` ⇒ `(target, fall)` 两条（相等时是**同一条边的两份**）· `Call` ⇒ `call_ret`（resume EA）· `Ret` / 间接 `jmp` ⇒ `dynamic`（`ea=0`）· `Hlt/Int3/Int/...` ⇒ 空。
- `dynamic` **不进 succs**；**静态但落点不在 `comp_.blocks`** 的边进 `nonlocal_src`（它也是"另一条出边"）；`jcc target == fall` 按 **distinct 块**去重（按边数会得 2 ⇒ 把 Q 误判成多前驱：保守但丢收益）。
- ⛔ 不从 `.ll` 文本反推前驱（文本只当独立校验器，§4.3）。在 `run()` 的块循环之前算一次：

```cpp
std::map<std::uint32_t, std::set<std::uint32_t>> preds, succs;   // distinct 块
std::set<std::uint32_t> dynamic_src, nonlocal_src;
for (const auto& [ea, b] : comp_.blocks)
  for (const GenEdge& e : genBlockEdges(b)) {
    if (e.dynamic) { dynamic_src.insert(ea); continue; }
    if (comp_.blocks.count(e.ea) == 0) { nonlocal_src.insert(ea); continue; }
    succs[ea].insert(e.ea); preds[e.ea].insert(ea);
  }
// 可达性 reach：从 comp_.entries 沿静态本地边（只用来挡不可达块）
```

### 2.2 `cacheFree(P→Q)` —— seed 判据（只关 load，不要求 P 唯一后继）

```cpp
bool cacheFree(std::uint32_t p, std::uint32_t q) const {
  if (!a_on_) return false;
  if (!structure_.enabled) return false;                       // #11 --no-s7：没有内部直连边
  if (q == comp_.root) return false;                           // #1
  if (gpr_entries_.count(q) != 0) return false;                // #2/#3 派发入口集，★含 D21；⛔ 不是 entries_
  if (comp_.blocks.count(q) == 0) return false;                // #3 别的分量 / 无块
  if (mustDispatchAt(q)) return false;                         // #4 宿主钩子
  if (structure_.intrinsic_roots.count(q) != 0) return false;   // #10
  if (dropped_.count(q) != 0) return false;                    // #9
  if (inShimPage(q)) return false;                             // #8
  if (reach.count(q) == 0) return false;                       // #16 不可达块
  if (stopped_mid_.count(p) != 0) return false;                // #15 前驱中途停机
  if (preds_.at(q).size() != 1) return false;                  // #12 ★单前驱（distinct 块）
  if (*preds_.at(q).begin() != p) return false;
  if (!(p < q)) return false;                                  // #13 ★发射序：快照必须已拍
  return true;
}
```

### 2.3 11 条 deny 逐条：落在哪一侧

清单就是阶段 1 两份实现各写了一遍的那份（`gprKillOfEdge :1778-1800` / `gprBoundaryDenyIndependent :1861-1890`；逐条理由在取证件 `.tmp/aot-gpr-ssa/regionA/design.md` §1.3，不入库）。A 全部保留为显式 deny，但必须分清落在**目标侧**（Q 不能 seed）还是**边侧**（P 不能跳 flush）；建议抽成 `gprDenyTarget(q)` 给两处共用，⛔ 不复制第三份。

- **目标侧必需**：`#1` component 根（dispatcher 能从 `%st` 直接进根）· `#2` 多入口 / switch case（`gpr_entries_ :1607`，**含 D21**；用 `entries_` 会漏 D21）· `#3` dispatcher 入口 / 别的分量（`comp_.blocks` 没有）· `#4` 宿主钩子（`mustDispatchAt`，另见 `localBlockEdge :2747`）· `#8` shim 回调续延 / shim 桩页（`inShimPage`）· `#9` `dropped_` 派生 leader · `#10` `bb_exit_*` / `bad` / halt / intrinsic 根。
- **边侧必需**：`#5` `ret i32 <const>` / `ret i32 %t` 的落点 · `#6` 间接控制流（`jmp reg/mem` / `call` 的 dynamic）· `#7` SEH 派发边界（本仓的"SEH"= `ret`/shim 出口）—— 三条都靠 `dynamic_src` ⇒ `flushFree` 自然 false。
- **两侧必需**：`#11` `--no-s7`（那个开关的语义 = 回到逐块回 trampoline）。

**A 自己新增的 5 条**：`#12` 目标**恰好**一个前驱且就是 P（多前驱 Q 被 seed ⇒ 用单一前驱的值，另一条路径错）· `#13` `P.ea < Q.ea`（前驱还没发射 ⇒ 快照不存在；语义上单前驱已保证 P 支配 Q，这条是**实现可行性**）· `#14` P 唯一后继（§2.4）· `#15` `stopped_mid(P)` 静态预计算（非末条出现 `Hlt/Int3/Int/Other/Invalid` ⇒ `emitStop` 提前 return，声明的终结符不可达）· `#16` `reach(Q)`。⛔ **不为 A 新增 `entries_`**：A 与阶段 1 都只认 `gpr_entries_`。

### 2.4 `flushFree(P)` —— **A 级不实现**（保留作 B 级的思路与反例）

> ★ **2026-12-01 裁决**：A 级**不跳过任何 flush**，`flushFree` / `flushFlagsOnly` / `suppress_exit_flush_` 都不实现。
> 理由（实测）：`flushFree(P)` 要求 Q 单前驱 ⇒ 39,461 个唯一后继块里 **24,710（62.6%）的唯一后继是派发入口、
> 13,745（34.8%）是 join**，两者都是语义必需 deny ⇒ 只剩 **48 块 / 49 条 store**（0.026%），不值一个独立机制；
> store 侧的收益归 **B 级（join/phi）**。下面这段保留，是因为 (a) B 级要复用"先算 succ/pred 再判"的形状，
> (b) 菱形反例正是"**不能把判据放宽成目标单前驱**"的理由。


```cpp
bool flushFree(std::uint32_t p) const {
  if (!a_on_) return false;
  if (dynamic_src.count(p) != 0) return false;     // ret / 间接 jmp：没有唯一静态后继
  if (nonlocal_src.count(p) != 0) return false;    // 静态但非本地（跨分量 / 入口出口 / dropped）
  auto it = succs_.find(p);
  if (it == succs_.end() || it->second.size() != 1) return false;   // ★ 前驱唯一后继（distinct 块）
  return cacheFree(p, *it->second.begin());
}
```

（A 级不做这一处）B 级的执行点：`emitBlock` 的 block-exit flush 换成 `if (a_on_ && flushFree(block.ea)) flushFlagsOnly();` `else flushBlockExit(exit_targets, exit_mask);`（今天的路径）。

**⚠ 菱形反例（`flushFree` 存在的唯一理由，必须钉住）**：`P: mov eax,1; jcc Q,R` · `Q: add eax,1; jmp S` · `R: add ecx,1; jmp S` · `S` 多前驱。P 的两个后继 Q/R **各自都只有一个前驱**（就是 P）。若只按"目标单前驱"跳 flush：OFF 在 P 出口写 **1** 条 EAX store，而跳过之后 P 的 flush 消失、EAX 的 dirty 被 Q、R **各继承一次** ⇒ Q 出口写一次、R 出口写一次 ⇒ **store 1 → 2（增加）**。⇒ `flushFree(P)` 必须要求 P 的**唯一后继**；Q/R 仍可 `cacheFree`（吃 clean 值、省 load），但 P 的 flush 保留。⛔ **不许**把 `flushFree` 放宽成"所有后继都单前驱"——那正是这个反例。

**传递是逐边局部的，不是整链不动点**：`flushFree(P)` 且 `cacheFree(P→Q)` ⇒ Q 入口恢复 P 的快照（dirty 原样带过来）；Q 没碰的槽沿用 P 的值与 dirty，Q 碰过的才是 Q 的新值 ⇒ 中间块都不写 `%st`，在第一个非 `flushFree` 的出口物化一次。中途遇宿主调用 / `lift_one` / rep / div 内部合并（`syncBeforeHostCall` + `invalidateRegs`）⇒ 链**自然断开**。

### 2.5 jcc：只做 cache-only（A 级：P 的 flush 照发）

- 一条 jcc 的 flush 服务两臂 ⇒ 只要 P 有 2 个 distinct 后继，`flushFree(P)` 恒 false ⇒ **P 的 flush 照发**（退化 jcc `target == fall` 例外：去重后 succ=1，可以 `flushFree`；IR 里是 `br i1 %c, label %bb_Q, label %bb_Q`）。
- 能做的只有：**目标单前驱的那一臂吃缓存**（目标块开头恢复快照）；另一臂照旧 `invalidateRegs()` 从 `%st` 读（P 的 flush 刚写过，正确）⇒ 那一臂的 load 消失、store 不变。两臂都单前驱时仍**不**跳 P 的 flush。
- **（A 级不需要这条）** 只有在跳 flush 时才有「第二次 flush」问题；A 的 flush 照发、`dirty` 照清 ⇒ `suppress_exit_flush_` 不实现。B 级若跳 flush 则必须抑制：`emitJcc :3054` 自己再调一次 `flushBlockExit`，A 没清 dirty ⇒ 它会把 A 省下的 store **真的再发一遍**（收益归零，Gate 假红）⇒ `flushBlockExit` 在"本块的 block-exit flush 已做过"时**直接 return**（成员 `suppress_exit_flush_`，围绕 `emitTerminator` 置位）；`emitEdge :2840` 同样处理。
- **（A 级不需要这条）** 同样只在跳 flush 时才有挪位需求；A 保持今天的两处 flush 点不变。B 级：今天在 `emitEdge`（`:2840`），A 要提到 `emitBlock :6716-6719`（`materialize → flushTick → A 决策/flush → emitEdge`）；`emitEdge` 之后只负责 `br` / `ret i32`，⛔ 不改它的调用点（`emitJcc` 的退化 jcc 仍走它，只是 flush 被抑制）。

## 3. 与阶段 1 的解耦

### 3.1 A 的 skip 不进 `gpr_skipped_`

`flushBlockExit` 在 `mask != 0xFF` 时把跳过的 dirty 槽记进 `gpr_skipped_`（`:1845-1857`）；`run()` 末尾 `verifyGprSkipsAgainstIr`（`:1895-2071`）要求**目标块沿后继闭包第一次访问该槽是 store**。A 的槽是"目标从缓存读" ⇒ 第一次访问**根本没有 load/store** ⇒ 该检查**硬红**（false red）。⇒ A 走 `flushFlagsOnly()`、**不调用** `flushBlockExit`（不产生 `gpr_skipped_` 条目）；A 的计数进**新的** `GprSsaStats`，⛔ 不与阶段 1 的 `skipped` 混。若 both-ON 仍 false red ⇒ **在 A ON 时关掉该检查**、由 §4.3 兜底；⛔ **不许**为让它变绿而放宽判据。

### 3.2 `off_body_` 要补 A 跳过的 store，用**只进 `off_body_` 的合成 GEP 名**

`off_body_` 是阶段 1 的 IR 检查输入（`flushRegs` 的 `:1753-1754` 是同一做法）。⛔ 这里不能调 `stGep(i)` —— 它会把 GEP `add` 进 **`body_`**（ON 的输出）⇒ 新增一行、破坏"只删行"。做法：**只进 `off_body_` 的合成 GEP 名**（如 `%off_gep_<block>_<slot>`，本块已发过该槽 GEP 就复用）+ `addOffOnly("store i32 …")`；阶段 1 的校验器按块级 alias 表解析合成名，照样认得出"目标块第一访问是 store"。A 跳过的 **load 不补**（阶段 1 只对 `live_in` 死的槽记账，那些槽在目标块没有 upward-exposed load）。

### 3.3 字节差用 2×2 矩阵判（⛔ 不是 both-ON vs baseline）

⛔ **阶段 1 的"删 store 行后逐字节相同"不能照抄**：A 删 **load** 会删掉 `%tN = load …`，而 `tmp()` 是**函数级单调计数**（`:1308`）⇒ 后面所有临时编号**整体前移**；还可能让某个 GEP 变死（load 没了、GEP 没有别的用户）。两开关同时开时差值不可归因 ⇒ 同一次生成、同输入，按 **2×2** 判：

| 档 | 期望 |
|---|---|
| `S0A0` | 与冻结基线 `round1/ll-off/lift_aot.part00..07.ll` **逐字节相同**（sha256 逐份） |
| `S1A0` | 与阶段 1 ON 基线逐字节相同（已有口径） |
| `S0A1` vs `S0A0` | **规范化 `%tN` 后**只允许少 `%st` load / `%st` store / 变死的 GEP 行；其余行序不变 |
| `S1A1` vs `S1A0`、`S1A1` vs `S0A1` | 同上（各自把另一个开关当基准） |

**规范化**：按**定义出现顺序**重编号 `%tN`（一遍扫描；本仓 IR 没有 phi ⇒ 定义必在使用之前），再做"ON 是 OFF 的**子序列**"检查：删除行必须各自是 `store i32 …, ptr %cN, align 4` / `%cN = load i32, ptr %cM, align 4` / 变死的 `%cN = getelementptr i8, ptr %st, i64 K`；⛔ **不许新增或改写任何一行**（新增 store ⇒ 就是 §2.4 的多写）。

## 4. 守卫

### 4.1 新 CTest `lift-gpr-ssa-edge`（9 个合成夹具，0 条真实数据指令）

与 `apps/emulator-lift/tests/lift_gpr_live_flush.cpp` **并列**（⛔ 不改它已有的 8 个用例）；`add_test` 放**最外层**（= pure 档，AGENTS §12.4），target 名 = `lift-gpr-ssa-edge`，只链 `src/aot/lift_gen_emit.cpp`。

| # | 图 | 钉住什么 |
|---|---|---|
| 1 | **3 块链** P→Q→R 全单前驱/单后继 + 入口 sink E（`c.entries={P,E}`） | 全链生效：P/Q 的 store 消失、值在 R 出口显形；四块槽集合逐块相等；Q/R 的 load 归零；**slot-8 store 不消失** |
| 2 | **多前驱** P1→Q、P2→Q | `preds(Q)={P1,P2}` ⇒ **一个字节都不变**，Q 的 load 仍在 |
| 3 | **entry / D21**（H 形状：`c.entries={P,Q}` 但 `emitModule(entries={P})`） | `gpr_entries_` 含 Q ⇒ 不许 seed；用 `entries_` 的旧写法在这里红 |
| 4 | **菱形多写** P `jcc` Q/R，Q/R 各单前驱、都汇到多前驱 S | P 的 flush 保留（**store 一条不少**）；Q/R 只省 load、store 集合不变 |
| 5 | **jcc 单臂**（Q 单前驱，R 是 entry） | 只有 Q 吃缓存；R 的 `invalidateRegs()` 照旧；P 的 flush 保留 |
| 6 | **退化 jcc** `jcc Q,Q` | distinct succ=1 ⇒ 可 flush-free；校验器必须按 label 去重 |
| 7 | **发射序** Q.ea < P.ea（P 0x401200 → Q 0x401100） | `P.ea < Q.ea` 不成立 ⇒ 零变化 |
| 8 | **中途停机** P `: mov eax,1; hlt; jmp Q` | `stopped_mid(P)` ⇒ 零变化，Q 的 load 仍在 |
| 9 | **`--no-s7`**（同 #1 的图，`structure.enabled=false`） | A off |

- **harness 增补**：`loadSlotsOfBlock`（块内 `load i32, ptr %tM, align 4` 的槽集合）· `slot8Stores`（匹配 `getelementptr i8, ptr %st, i64 32` 的 store —— slot 8 不在 0..7 里，必须**单独**断言"没被跳过"）· `runCase` 扩成"每块 × (store 槽集合, load 槽集合, slot-8 store 计数)"，并断言**缺省 == 显式 OFF**。
- **⚠ jcc 夹具的 EA 摆法**：`genBranchTarget` 只读 target，**fall = `in.ea + in.length`**（`:6816`）⇒ 两臂的夹具必须把其中一个块放在 `ea+length`，否则 fall 落在一个不存在的 EA。对 A 尤其致命：`succs(P)` 若把 fall 当"非本地"丢掉，jcc 会被误判成单后继 ⇒ #2/#4/#5 必须按这条摆 EA。

### 4.2 真闭包形状级：规范化 diff（8 份 `.ll` 由 `lift-gen` 生成，⛔ 不在 unit test 里跑 PE / clang）

1. `S0A0` 与 `round1/ll-off` 逐字节相同（sha256 逐份）。
2. `S0A1`/`S0A0`、`S1A1`/`S1A0`、`S1A1`/`S0A1` 三对跑 §3.3 的规范化子序列检查：删除行只允许那三种形态，其余行（`br` / `br i1` / `call` / `ret` / 头注释 / `declare` / 块标签序）一字不变；**出现新增 store/load ⇒ 红**。
3. 每个 component 的 `--gpr-ssa-stats` 计数必须**等于** diff 的删除行数（`actual == stats`）。
4. 对 `S0A1` 的 8 份 `.ll` 跑一次 `clang -c -O2`：支配 / 前向引用错误在**构建期**红（⛔ 不是运行期静默错）。

### 4.3 IR 文本校验器（pred 数对账，兜住结构性前提）

A 的结构性前提 = **guest 块图对"非入口 Q"是完整的**：`x87p_*` / `dv_*` / `s7_*` / `st*` / `lo_*` / `cx*` / `sse*` / `lintr*` 是发射期合成的内联子块、不在 `comp_.blocks` 里；它们对 `%bb_<EA>` 的边只有"本块续接 / `s7_ok_* →` resume（入口，已 deny）/ `bb_exit_*`（入口 / 钩子 / dropped，已 deny）"三类。⇒ 从 `.ll` 独立数每个 `bb_<EA>` 的 distinct 前驱 label（**按 label 去重**）与 `preds_` 对账，不一致 ⇒ 生成期 `fail()` 点名 EA。将来若新增"直接 `br` 到另一个非入口 `bb_`"的内联子块，pred 数就会算错 —— 这是那条的兜底。另断言：`cacheFree` 边的 P 终结符是 `br` / `br i1` / 本地 `jmp`，**不是** `ret` / `call` / `switch` / `unreachable`。

### 4.4 `mutate-check` 至少两条（机制 + 点名 EA）

| 条目 | `from` → `to` | 期望红在 |
|---|---|---|
| 「多前驱当单前驱」 | `preds_.at(q).size() != 1` → `preds_.at(q).count(p) == 0`（恒 false） | `lift-gpr-ssa-edge` #2：**点名 Q 的 EA**，Q 被 seed、entry load 消失、P1/P2 的槽集合不再是 `{EAX}` |
| 「`flushFree` 放宽成所有后继」 | `it->second.size() != 1` → `it->second.empty()` | #4 菱形：P 的 store 变 0、Q/R 各多写一次 EAX/EBX（**store 行数 2 → 4**） |

两条都带 `guard: ctest:lift-gpr-ssa-edge` / `buildDir: apps/emulator-lift/out` / `buildTarget: lift-gpr-ssa-edge`，用 `node tools/mutate-check.mjs --match '<what 里的独特子串>'` **单跑那一条**（全量是刻意扫，AGENTS §5.3）。★ 红的时候必须**点名**（夹具里那个块 EA / 槽集合差异）：只报"退出码非 0"的变异可能假绿（AGENTS §12.7）。（可选第三条：A 的入口判据 `gpr_entries_` → `entries_`，复用阶段 1 的 H 形状 —— A 是独立代码路径，值得单独一条。）

## 5. 落地顺序与 Gate

1. **先落开关 + `--gpr-ssa-stats`（影子缓存，不改一个字节 IR）**：与发射共用 `cacheFree` / `flushFree`，正常发射（`a_on_=false`），但维护影子缓存 —— 在每个 `cacheFree(P→Q)` 的 Q 入口按 P 的出口快照推演哪些 `loadReg` 会命中（**只数 seed 带来的命中**：给槽记 `seeded_[i]`，⛔ 不把块内本来就有的命中算进 A 的收益），在 `flushFree(P)` 处数 P 出口的 dirty GPR 数。输出（每 component + 全量）：

   ```
   gpr-ssa: free-edges=N (br=.. jcc=.. fall=..) · seed-blocks=N · crossed-slots=N ·
            would-skip-stores=N · would-skip-loads=N · flush-free-blocks=N
            denied: multi-pred=N order=N entry=N hook=N intrinsic=N dropped=N shim=N
                    stopped=N unreachable=N dynamic=N no-s7=N
            seed-lost: barrier=N internal-invalidate=N
   ```

2. **Gate 0（真闭包上跑一次，过了才落发射）**：**只判 load** `would-skip-loads ≥ 21,900`（实测 **24,023 = 13.78%** ✅）。store 侧**不设 Gate**（实测结构性只剩 49 条，见 §2.4；收益归 B 级）。不到 ⇒ **停**，按下面第 5 条定位；⛔ 不许解读成「收益本来小」。
3. 再落发射（**只做 seed**；A 级不跳 flush、不补 slot-8、不抑制第二次 flush）。落完：`S0A1` 实际删的 **load** ≥ Gate 0 的 **90%**（剩余 10% 只允许来自 `off_body_` / stats 口径差），且 **store 一条不变**。
4. **Gate 区间 `[模型]`**（分母一律用 OFF 的 174,378 load / 188,029 store；⛔ 不拿 ON 的分母算掉幅）：

   | 量 | `[模型]` 区间 | 占分母 | 备注 |
   |---|---:|---:|---|
   | load | **21.9k–43.8k** | **12.6%–25.1%** | 中心 ~30k；上界 43,847 是标签粒度 |
   | store | **2.7k–11.7k** | **1.4%–6.2%** | 11,693 是"受影响"上界，真正消失的是 dead-value 子集（中心 ~5k） |
   | `__text` | **−0.4%…0%** | — | 基线 14,251,240 B；乐观 −0.3%，保守 0～+0.1%（跨块 SSA 拉长活跃区间可能溢出） |

   `__text` **不作唯一 Gate**：主 Gate = IR 的 load/store 删除量；native 只作"不退化"检查（`__text` 不增加 >0.05% 且 `[x19]` load 槽下降）。⛔ 不用墙钟当判据（AGENTS §12.6）。

   ★ **B 级实测（2026-12-02 / win32 / `split8-O2-lto-abi`，影子档 `--gpr-ssa-join-stats`，零 IR 改动：S0 与 S1 两条路上 8 份 `.ll` 带/不带 stats 逐份 sha256 相同）**：
   分母 = `exit-gpr-stores` **137,072**。**Phase 0.5（def 加严）后**：`would-skip` **14,517**（10.6%）· `over-s1` **10,506** ·
   单前驱 2,831 · join 11,686 · `deny-reload` 5,007 · `deny-esc` 117,540；逐桶守恒 `14,517 + 8 + 117,540 + 5,007 = 137,072`；
   S1 的 4,011 独立吻合（188,029−184,018）。⇒ **Gate 0（`over-s1 ≥ 6,500`）通过**（161.6%）。
   ★ 本表的产物是**实现的池**，与 `region_b_model.mjs` 的模型口径（region 支配切分 + 它自己的 def/deny 集）**不嵌套** ⇒
   「total ≤ 13,585」不再是断言（模型值只作量级参考）；判据改为逐桶守恒 + `already-s1 == 实测 S1`。
   历史：def 加严前该池只有 9,832 / 5,821，差的主因是 `gprRWOf.write` 的欠近似（`REQ-01M8SA66SSZ2CJN5Y695D89ZCE`，已收口）。

   ★ **Phase 1（单前驱发射）已落地（2026-12-02 落地；当时 `--gpr-ssa-join` 缺省 OFF，2026-12-04 起 CMake 默认 ON；硬依赖 `--gpr-ssa`）**：净删 **1,745** 条 store（`added 0`）· `deny-join 12,700` · `deny-carry 1,159`；`ctest` **156/156**。
   ⚠ **影子档的 `single` 不是净删除**：它是"源侧可抑制"，差额是"目标侧仍 live、出口缓存留不住"的槽 —— 不落 phi / 只删不增时只能搬 store（净 0）。⛔ 不要拿它当 Gate。

   ★ **观察面必须从 emitter 派生（Phase 1 三轮复审的教训）**：`gprSiteOf` 手写镜像 emitter 会持续漏站点，每漏一处都是**静默错**
   （第一轮 div/`invalidateRegs` · 第二轮 `cmpxchg`/`shl [mem],cl` 的"kill 之后先读后写" · 第三轮 SSE `movdqa/movaps` 在 `invalidateRegs()` 之后重算 EA）。
   现在做成一张表：`insnInvalidatesRegs` / `insnStopsMidBlock` / `insnHostCall` / `isObservationPoint`，`gprSiteOf` 只做表→site 映射、`esc` 只从它取。
   ⇒ **新增任何 `invalidateRegs()`/`lift_stop` 站点都必须同步改这张表**，并由 CTest `lift-gpr-ssa-join` 的"观察面核对"夹具（13 个最小形状）兜住。
   ⚠ 两条曾被写进契约的断言**退役**：`actual == 影子档 single`（源侧 ≠ 净）· `S1B1 == S0B1`（S1 与 B 只交 463、并集 5,293 ⇒「S1 ⊆ B」是错的）。
5. **不到模型一半时的定位顺序**（看第 1 条输出的 `denied:` 桶，⛔ 不要先改判据凑数）：① `denied: multi-pred` 大 ⇒ 标签级单前驱 ≠ GenBlock 单前驱（块内 `br` / `s7_ok` / `x87p_cont` 各自算成入口），是**模型口径宽**、不是实现窄；② `denied: order` 大 ⇒ 后向边，A 拿不到，记读数不做例外；③ `denied: stopped` / `unreachable` 大 ⇒ 合理保守；④ `seed-lost: barrier` / `internal-invalidate` 大 ⇒ 块太大、一进门就宿主调用，A 治不了；⑤ `would-skip-loads` 高但实际删除低 ⇒ **实现 bug**（seed 没恢复 / 第二次 flush 没抑制），先看 `S0A1` 的规范化 diff 有没有新增 store；⑥ store 到不了 2.7k ⇒ 先确认 `flushFree` 没被误缩成"整链"（传递是逐边的），再确认 `stopped_mid` 没挡太多块。

## 6. 怎么查 / 怎么改

区块图与判据只在 `repo:apps/emulator-lift/src/aot/lift_gen_emit.cpp`（⛔ 本文不引 `.c` 行号）：

| 符号 | 行号 | 干什么 / A 要用它的哪一点 |
|---|---|---|
| `loadReg` | `:1725-1733` | 命中缓存**直接返回那个 SSA 名**（不管 dirty）；未命中才发 `load i32, ptr %st+4i, align 4` 并记 clean |
| `flushRegs` | `:1743-1760` | 只写 dirty 槽；被跳过的槽**也清 dirty**（`:1758`）；⛔ 不清缓存；slot 8 不受 mask 影响（`:1747`） |
| `invalidateRegs` | `:1762-1768` | 整份作废（含 `st_gep_`）；块首在 `emitBlock :6627` 调它 |
| `emitBlock` | 定义 `:6616`；块首 `:6627`；block-exit flush `:6693-6695`；非终结块尾 `:6716-6719` | 这三个点就是 A 的落点（快照 / 恢复 / flush 决策） |
| `emitJcc` | `:3041-3083`，第二次 flush `:3054` | 必须被 `suppress_exit_flush_` 抑制 |
| `emitEdge` | flush 调用 `:2840` | 非终结块的 flush 从这里提到 `emitBlock`；之后它只负责 `br` / `ret i32` |

另两个只读点：`genBlockEdges :6798-6822`（边的唯一来源；fall = `in.ea + in.length` 在 `:6816`）、`run()` 的块循环 `:6755-6758`（发射序 = EA 升序，`P.ea < Q.ea` 的依据）。
**生成期硬错（不是警告）**：`cacheFree` 说可 seed 但 `exit_cache_` 缺失 / `stopped_mid` / IR pred 数与 `preds_` 不一致 / 前驱在到达声明终结符之前 `trapped_` ⇒ `fail("GPRSSA: …")`、`lift-gen` exit 1、点名 EA/pred；⛔ 不许静默退化成 `invalidateRegs()`（前驱的 flush 可能已经跳过，Q 会读旧 `%st`）。

**改了什么 ⇒ 必须重跑哪条**：

| 改了 | 重跑 |
|---|---|
| `preds`/`succs` 计算，或任意一条 deny | `ctest -R lift-gpr-ssa-edge`（9 夹具）+ §4.2 规范化 diff + 两条 mutate-check |
| `flushFree` 的"唯一后继"判据 | 夹具 #4（菱形）/ #6（退化 jcc）+ 次条目 mutate |
| 入口判据（`gpr_entries_` / D21） | 夹具 #3 + 阶段 1 的 H 形状（`lift-gpr-live-flush`） |
| 快照 / 恢复位置，或 `flushFlagsOnly` | 夹具 #1 / #7，且 `S0A1` 必须再跑一次 `clang -c -O2` |
| 抑制第二次 flush（`suppress_exit_flush_`） | 夹具 #5 + #1 里"P 的 GPR store = 0"那条断言 |
| 只改注释 / 文档 | 不重跑 |

## 7. 未做（第一级明确不碰的）

- **join / phi（第二级）**：内部边里单前驱 63,335、join 31,839；A 只吃单前驱那一半，join 要 phi 或等价物。`flushFree` / `cacheFree` 都不为 join 放宽（⛔ 不用"给多个前驱各 seed 一次"冒充 join）。
- **跨 component 的状态传递**：`%st` 仍是 region / component 边界；`ret` / `call` / shim / 间接控制流的出口 flush 一律照旧（§2.3 的 #5–#7）。
- **`noalias`**：`%st` 与 `%mem` 的别名关系不动，不引入 `noalias` / TBAA 断言。
- **call / ret 边界的物化收紧 → 阶段 1b**（另一条线；读数在 `repo:docs/03-emulator/aot-gpr-ssa-evaluation.md` §8）。
- **native / 墙钟收益**：只作"不退化"检查，不作 Gate（§5 第 4 条）。**slot 8 跨块**：A 只传 GPR 0..7（§1.2 第 3/4 条）。
