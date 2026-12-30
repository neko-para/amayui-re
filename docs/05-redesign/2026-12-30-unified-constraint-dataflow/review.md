# Review: Unified Constraint Dataflow Design (`design.md`)

## v2.1 终审结论：通过（Pass）

`v2 → v2.1` 精准关闭了 v2 复审中提出的 **1 个 P1** 与 **3 个 P2** 问题，且未引入任何新矛盾。当前规范（`v2.1`）在格论单调性、有限终止性、内层合流性、分层全局不可变公理、`apps/age-engine` Layer 3/4 接口对齐以及 `AGE.EXE` 真实反汇编案例上均已完整闭环，**可直接作为实现规格定稿落地**。

---

## v2 → v2.1 问题关闭核验（全部关闭）

| v2 编号 | 原问题摘要 | v2.1 核验结论 |
|---|---|---|
| **v2 P1-1** | §2.2 子字/重叠 `Store` 降级规则依赖到达顺序，破坏内层合流性 | **已关闭**：§1.1 / §2.2 / §3.3 引入单调槽位标记 `has_partial_write: bool`（`false → true`，格高 1）；无论 `Store(w=1/2/8)` 先于还是后于 `Store(w=4, PtrSet/FnPtr)` 到达，只要 `has_partial_write == true` 且含指针/函数指针分量即确定性求值/拓宽为 `Top`，纯标量字段保持 `Scalar` |
| **v2 P2-1** | §1.4 `Offset` 缺少 `off: OffsetExpr` 标注；`push`/`pop` 记法混用 `RegionId` 与 SSA 变量 | **已关闭**：§1.4 显式标注 `off: OffsetExpr`，并将 `push`/`pop` 修正为 `Store(esp', Const(0), x, 4)` 与 `Load(x, esp, Const(0), 4)` |
| **v2 P2-2** | §2.3 `lea [r1+r2+disp]` 单常量偏移与双 `PtrSet` 未精确定义；`Offset` 反向需求未覆盖 `Congruent` | **已关闭**：§2.3 明确单常量 `ConstVal({c})` 偏移 `Const(disp + c)`、双 `PtrSet` 降级 `Top`，并将反向 `UsedAsPtr` 传播扩展至 `Const` 与 `Congruent` |
| **v2 P2-3** | §3.2 未明示 `Store(Top, ...)` 对 `written_global_slots` 的语义；§3.3 `stack_arg_bytes` 步数上界未区分字节粒度 | **已关闭**：§3.2 明确 `Store(Top, ...)` 不向 `written_global_slots` 注入 `Any`（由 `ptrset_overflow`/`fn_ptr_arithmetic` 显式暴露）；§3.3 修正字节粒度上界为 `MAX_STACK_ARG_BYTES + 2`（4 字节对齐为 `/ 4 + 2`） |

---

## v1 → v2 问题关闭核验（全部关闭）

| v1 编号 | 原问题摘要 | v2 核验结论 |
|---|---|---|
| **v1 P0-1** | `Strided(c, s)` 双向匹配过合并与反向污染 | **已关闭**：拆分值格 `OffsetExpr` 与查询期 `AccessOffset`（支持有界 `StridedRange`），非定偏移写隔离至 `strided_writes[r]`，新增 `ConstVal` + 零污染 `Demand`（绝不将 `Scalar`/`PtrSet` 改写为 `FnPtr`） |
| **v1 P0-2** | 递减循环 `sub p, 4` 下 `Strided` 不收敛 | **已关闭**：`OffsetExpr` 改用同余格 `BottomOffset < Const(c) < Congruent(rem, s) < Any`（高度 `<= 66`，真结合/交换/单调/合流），递减循环与负索引均在 1 轮回边内收敛 |
| **v1 P1-1** | `GlobalData` 碰撞及 `written_abs_addrs` 漏记间接写 | **已关闭**：预置 IAT `locked` 事实；Pass 1 收集全量直接+间接（`Const`/`StridedRange`/`Congruent`/`Any`）全局写；Pass 2 按未写 `.data` 注入并单调回退（有限终止）；无界全局读禁止扫描 PE 字节 |
| **v1 P1-2** | 间接 `Call` 无条件合并 `ecx` 跨调用约定误合并 `Region` | **已关闭**：彻底移除 Union-Find `merge` 改用有界 `PtrSet`；`Eq` 改为有向 `Flow(dst, src)`；`ecx` 实参传播受 `(target.abi.reg_arg_mask & REG_BIT) != 0` 门控 |
| **v1 P2-1** | §6 `sub_402910` 将虚表地址误写为 `FnPtr(vtbl_A)` | **已关闭**：修正为 `ConstVal({vtbl_ea})` 经反向 `UsedAsPtr` 提升为 `PtrSet({GlobalData -> Const(vtbl_ea)})`，并与 `ecx`/`eax`、`fs:[0]` 豁免及 EH 块 `0x005136D0` 对齐 |
| **v1 P2-2** | §6 `sub_415640` 派发表边界与防污染说明不足 | **已关闭**：对齐 `0x00415E06` `rep stosd` + `sub_411900` 守卫导出 `StridedRange(0xA509C, 4, 0xA6098)`，`M_fn = 2048`，明确说明 `+0xAA514` 受范围与零污染双重保护 |

---

## 案例与对齐核验（v2.1 终审）

| 核验项 | 结论 |
|---|---|
| `sub_402910`（多继承 + EH + this-adjust thunk） | 通过（`ecx`/`eax`、`fs:[0]`、`0x005136D0`、`PtrSet` 零偏移破坏均自洽） |
| `sub_405730`（嵌子对象 `Reg` 虚表调用） | 通过（无盲目 `merge` + `reg_arg_mask` 门控 + 有向 `Flow`） |
| `sub_415640` + `sub_411900`（`0x00411A6F`）+ `0x00418FC0` | 通过（`0xA509C + 0xFFC = 0xA6098`、`strided_writes`、反向 `Demand` 逐槽提升 + `M_fn = 2048` 均成立） |
| `0x0051D524`（未加载 CRT 表） | 通过（无 `Load` 触发且禁止无界全局读扫 PE） |
| `apps/age-engine` Layer 3/4 对齐 | 通过（`AbiSummary`、TSV 产物、`RecordSource`、`RegArgMask`、9 个后置诊断码均闭环） |
