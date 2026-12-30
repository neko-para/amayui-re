# Review: Unified Constraint Dataflow Design (`design.md`)

## v2.2 终审结论：通过（Pass）

`v2.1 → v2.2` 修订在数学单调性、有限终止性、内层合流性与全篇一致性上均无缺陷：
- **§1.3(c) 非标准 callee-saved 排除**（栈槽保存/恢复与 EH 序言/尾声帧）为 Phase 1 函数内静态过滤，不影响求解器单调性与合流性；
- **§1.4 / §2.4 全 6 GPR `arg_map` 绑定、callee 驱动门控与普通调用（`is_tail == false`）入口透传提升**严格基于静态未改写路径谓词并对 `caller.abi.reg_arg_mask` 执行单调 `|=`（每函数至多 6/32 次翻转），在直接/相互递归及间接调用多候选下均保持有限终止与严格合流；
- **§3.1(3) / §4 预置 `abi/host-overrides.tsv` 为 `locked` ABI 事实**在 Pass 1 之前一次性注入，遵循既定 `locked` 不可覆盖语义，干净阻断 `__security_check_cookie` → `__report_gsfailure` 等冷异常路径的 `0x3F` 反向污染；
- **§5.2 `missing_promoted_reg_arg` 触发条件**与普通调用透传提升及 `caller`/`callee` `locked` 冲突语义完全对齐。

**无 P0 / P1 问题**；仅附 1 条非阻塞实现提示（见下），规范可直接定稿进入实现。

### 非阻塞实现提示（Advisory）
- **§2.4 第 3 条普通调用透传提升中的括号表述**（*“且未被排除为 `caller` 自身的 callee-saved 现场保护”*）：实现时应确保 callee-saved 排除仅忽略序言/尾声保存/恢复指令本身作为 `r` 的直接读取，而**不**应屏蔽“序言先 `push esi` 保护、调用点前未改写 `esi`、调用要求 `esi` 的 callee 后再改写 `esi`”这类真实入口透传（`push esi; call usercall(esi); mov esi, 1; pop esi`）。

---

## v2.1 → v2.2 修订核验

| 修订点 | 位置 | 核验结论 |
|---|---|---|
| 非标准 callee-saved 现场保护排除（栈槽保存/恢复、EH 帧） | §1.3(c) | 通过（Phase 1 静态过滤，不破坏单调性/合流性） |
| `Call.arg_map` 绑定全部 6 GPR + callee 驱动门控理由 | §1.4 / §2.4 | 通过（避免 caller-saved 临时写误传播） |
| 普通调用（`is_tail == false`）入口寄存器透传提升 | §2.4 / §3.3 | 通过（单调 `|=`，有限高度，严格合流；附 1 条非阻塞实现提示） |
| 预置 `abi/host-overrides.tsv` 为 `locked` ABI 事实 | §3.1(3) / §4 | 通过（阻断 `__report_gsfailure` 等冷路径污染，与 `locked` 语义一致） |
| 收紧 `missing_promoted_reg_arg` 触发条件 | §5.2 | 通过（合法透传不误报，与 `caller`/`callee` `locked` 冲突闭环） |

---

## 历史修订关闭核验（v1 → v2 → v2.1，全部关闭）

### v2 → v2.1（全部关闭）

| v2 编号 | 原问题摘要 | v2.1 核验结论 |
|---|---|---|
| **v2 P1-1** | §2.2 子字/重叠 `Store` 降级规则依赖到达顺序，破坏内层合流性 | **已关闭**：§1.1 / §2.2 / §3.3 引入单调槽位标记 `has_partial_write: bool`（`false → true`，格高 1），任意顺序下含指针/函数指针分量的局部重叠写确定性拓宽为 `Top`，纯标量字段保持 `Scalar` |
| **v2 P2-1** | §1.4 `Offset` 缺少 `off: OffsetExpr` 标注；`push`/`pop` 记法混用 `RegionId` 与 SSA 变量 | **已关闭**：§1.4 显式标注 `off: OffsetExpr`，`push`/`pop` 修正为 `Store(esp', Const(0), x, 4)` 与 `Load(x, esp, Const(0), 4)` |
| **v2 P2-2** | §2.3 `lea [r1+r2+disp]` 单常量偏移与双 `PtrSet` 未精确定义；`Offset` 反向需求未覆盖 `Congruent` | **已关闭**：§2.3 明确 `Const(disp + c)`、双 `PtrSet` 降级 `Top`，反向 `UsedAsPtr` 覆盖 `Const` 与 `Congruent` |
| **v2 P2-3** | §3.2 未明示 `Store(Top, ...)` 对 `written_global_slots` 的语义；§3.3 `stack_arg_bytes` 步数上界未区分字节粒度 | **已关闭**：§3.2 明确 `Store(Top, ...)` 不注入 `Any`；§3.3 修正字节粒度上界为 `MAX_STACK_ARG_BYTES + 2`（4 字节对齐为 `/ 4 + 2`） |

### v1 → v2（全部关闭）

| v1 编号 | 原问题摘要 | v2 核验结论 |
|---|---|---|
| **v1 P0-1** | `Strided(c, s)` 双向匹配过合并与反向污染 | **已关闭**：拆分 `OffsetExpr` 与 `AccessOffset`（有界 `StridedRange`），隔离 `strided_writes[r]`，新增 `ConstVal` + 零污染 `Demand` |
| **v1 P0-2** | 递减循环 `sub p, 4` 下 `Strided` 不收敛 | **已关闭**：`OffsetExpr` 同余格 `BottomOffset < Const(c) < Congruent(rem, s) < Any`（高度 `<= 66`，真结合/交换/单调/合流） |
| **v1 P1-1** | `GlobalData` 碰撞及 `written_abs_addrs` 漏记间接写 | **已关闭**：预置 IAT `locked` 事实 + 分层两趟不可变公理（收集全量直接/间接写 + 单调回退 + 禁止无界全局读扫 PE） |
| **v1 P1-2** | 间接 `Call` 无条件合并 `ecx` 跨调用约定误合并 `Region` | **已关闭**：移除 Union-Find 改用有界 `PtrSet`，有向 `Flow(dst, src)`，`reg_arg_mask` 门控 |
| **v1 P2-1** | §6 `sub_402910` 将虚表地址误写为 `FnPtr(vtbl_A)` | **已关闭**：修正为 `ConstVal({vtbl_ea})` 经反向 `UsedAsPtr` 提升为 `PtrSet` |
| **v1 P2-2** | §6 `sub_415640` 派发表边界与防污染说明不足 | **已关闭**：对齐 `rep stosd` + `StridedRange(0xA509C, 4, 0xA6098)`，`M_fn = 2048` |

---

## 案例与对齐核验（v2.2 终审）

| 核验项 | 结论 |
|---|---|
| `sub_402910`（多继承 + EH + this-adjust thunk） | 通过（`ecx`/`eax`、`fs:[0]`、`0x005136D0`、`PtrSet` 零偏移破坏均自洽） |
| `sub_405730`（嵌子对象 `Reg` 虚表调用） | 通过（无盲目 `merge` + `reg_arg_mask` 门控 + 有向 `Flow`） |
| `sub_415640` + `sub_411900`（`0x00411A6F`）+ `0x00418FC0` | 通过（`0xA509C + 0xFFC = 0xA6098`、`strided_writes`、反向 `Demand` 逐槽提升 + `M_fn = 2048` + 全 6 GPR 透传提升） |
| `0x0051D524`（未加载 CRT 表） | 通过（无 `Load` 触发且禁止无界全局读扫 PE） |
| `apps/age-engine` Layer 3/4 对齐 | 通过（`AbiSummary`、TSV 产物、`RecordSource`、`RegArgMask`、`host-overrides.tsv`、9 个后置诊断码均闭环） |
