# AOT 函数级真翻译：从派发器 ABI 到 guest ABI（设计契约）

> **这是什么**：实施契约（目标 ABI / entry 退役 / 前置 / 验收 / 未做），给实现者与后来者。
> ⛔ **不是读数文档**：§7 只列本轮读数的来源与复现命令；本轮完整证据在
> `.tmp/radical-aot/04-lift-conflation.md` / `05-entry-return.md` / `06-crash-history.md`（gitignored，不随本文件入库）。
> **状态**：设计契约（2026-12-13）· **未实现** · 先入库、独立复审，再逐阶段实施。
> 行号口径：全部取自 2026-12-13 的 HEAD（`3beca5f6`）与 `out/`（2026-12-13 00:47，5 个 AOT 选项 ON、`LIFT_S7_IAT=OFF`）。

## 0. 用户裁决（已定，⛔ 不重新裁决）

1. **不为 x86 / ARM 各写一套实现**：同一个翻译器 → 同一份 target-independent LLVM IR → x86-64 / ARM64 两个后端；profile 用 guest/IR 级计数（`guest_ea` / `ir_block_id`），host PGO/BOLT 只作单端调优。
2. **可以完全不支持任意 EA 的 resume**：正常业务是 call/return；`setjmp`/`longjmp`/`iret`/obfuscation/overlay 即使 crash 也可接受。
3. **SEH 保留为正确性路径**：Quit/ESC/关窗必须正确；SEH 走冷路径、性能不重要；只保留 E5 的 2 个 EA（`0x513B90` / `0x41389A`）。
4. **不做 host 栈深度守卫**：信任 guest 代码没有奇怪的深递归/DFS；若实际爆栈，按缺陷处理。`musttail` 作为实现选择，不作正确性前置。
5. **shim typed ABI 推迟**：`timeGetTime` / `PeekMessageA` 已有特殊快速路径；本轮不动 shim 热路径，shim 仍是 `%st` 的最后保留面之一。
6. **`%st` 的最终去向**：正常 guest call/return 不落 `%st`；`%st` 只在 shim / SEH / 可观察指令（`pushad/popad`、`pushfd/popfd`、`int/iret`）/ 未翻译 fallback。

## 1. 一句话

`LiftFn` 目前是**派发器 ABI**（`i32(ptr cpu, ptr mem, i32 ea)`）；把它换成**guest ABI**（`%GuestRet @g_F(...)`），把 35,224 个 entry 缩到 **5,399**（5,397 函数入口 + 2 SEH），让正常 call/return 走 host call/ret，`%st` 退出热路径。

## 2. 当前形状（读数，不是断言）

| 量 | 读数 | 来源 |
|---|---:|---|
| `lift_cc_*` 分量 | **10,979** | `out/aot/lift_pin.h` / IR |
| 其中函数起点 | **5,397**（3,778 `proc near` + 1,619 折叠函数起点） | 05 §2 |
| 其中中段/折叠/未识别 | **5,582** | 05 §2 |
| 派发 entry | **35,224 = 10,979 root + 24,245 call resume** | `lift_table.inc` / IR |
| call resume 占比 | **68.8%**；19,258 可逐条证明是 `call` 的下一条 | 05 §3 |
| root 本身是 call 返回点 | **1,013** | 05 §3 |
| `closure.txt` 2,320 个 `indirect-entry` 里是返回点 | **957** | 05 §3 |
| 95.1% 调用续接已本地 `br` | **21,055 / 22,135** | 04 §1 |
| 回派发器出口 | **5,700**（call 3,245 + ret 1,819 + jmp 636）= 控制转移 **20.3%** | 04 §1 |
| `ret i32` | **41,489**：escape 22,135（53.4%）/ guest ret 7,095（17.1%）/ tail 6,043 / const 4,306 / halt 1,691 | 04 §2 |
| `%st` store / load | **178,501 / 142,948** | 04 §3 |
| `%st` 热路径 | **3,566**（shim 2,258 全 esp + rep 1,249 + hook 3 + stop 56） | 04 §3 |
| `%st` sink 区间 / 紧挨真边界 | 82,885（46.4%）/ 3,580（2.0%） | 04 §3 |
| x87 访问 / x87 regs / xmm | **206,688 / 2,114 / 103** | 04 §4 |
| 硬编码 `%cpu` 偏移 | **31** | 04 §4 |
| `lift_stop` | **1,691**：1,186（70.1%）guest 异常 / 276 原子闸 / 113 `int` / 116 未实现 | 04 §9 |
| 历史 crash（目标没发现/没生成） | **6 起，0 起普通 call 目标缺口**；唯一真特殊跳转 = SEH（2 EA） | 06 §0 |

**结论**：`LiftFn` 的 `ea` 只服务入口 switch（21,966 行含 `%ea`，除 define/switch/注释外 0 行其它用途）；`ret i32` 是协程 yield；35,224 个 entry 里 68.8% 是 call resume。当前形状是"协程 + trampoline"，不是 guest 函数调用。

## 3. 目标 ABI

### 3.1 函数签名

```llvm
%GuestRet @g_F(%host, %mem, %ret_ea, byval %GuestRegs)
; %GuestRet = { i32 eax, i32 esp, i32 status }
```

- `%GuestRegs`：GPR + EFLAGS + ESP（**不是全局 `%st`**；`byval` 可被 LLVM 标量化到寄存器）。
- `%host`：宿主上下文，只在 shim / SEH / 钩子边界使用；正常 guest 函数可以传空/不读。
- `%mem`：guest 内存基址指针（共享，不拷贝）。
- `%ret_ea`：返回地址令牌（guest `ret` 核对用）。
- `status`：正常 / BAIL / SEH。
- **x87 是独立状态**，不进 `%GuestRegs`；走 FPU helper/指针（见 §6）。
- **粒度 = guest function / region**，不是全程序一个函数：避免 `indirectbr`/SROA/ICache 反噬。

### 3.2 控制转移

| guest | 降级 | `%st` |
|---|---|---|
| `call rel32` → 已知/可结构化 | **host call**（D-ABI） | 无 |
| `call r/m` → 可 devirt | `lookup_entry` + host call | 无 |
| `call r/m` → 未知 | `lookup_entry` miss ⇒ 响亮停 | 无 |
| `jmp rel32` 同函数 / 跨函数 | `br` / host tail call（`musttail` 可选） | 无 |
| `jmp r/m` → 可 devirt | 比较链 / `switch` + host jump | 无 |
| `ret` | 令牌校验 → host `ret`；不匹配 → BAIL | 无（BAIL 才全量 flush） |
| `push/pop` | guest 内存 + SSA esp | 无 |
| shim | typed thunk（推迟）或 `%st` 慢路径 | 仅 shim |
| SEH | landingpad + 2 个固定入口 | 仅 SEH（冷路径，全量） |

**响亮停机**沿用现有面：`AotStop::DecodeError` + 点名 EA（`aot_run.cpp:935-958`）；`lift_dyn` miss 原样返回 EA（`lift_abi.cpp:808-817`）。最小形状不新增停机机制，只是不把那些 EA 写进 `lookup_entry`。

### 3.3 entry 表

- `lookup_entry` = **5,399 行**：5,397 函数入口 + 2 SEH（`0x513B90`、`0x41389A`）。
- 正常 call 不再需要 `%ea`；`%ea` 只在 U-ABI / 派发器 / BAIL 后使用。
- `289` 个 `poly` 导入桩保留为 shim thunk；1 个 `memcpy` intrinsic 保留。

### 3.4 SEH

- 保留现有 `src/core/seh.cpp` 状态机 + `RaiseException` / `RtlUnwind`。
- `0x513B90`（handler chunk）/ `0x41389A`（catch landing pad）作为**唯一特殊入口**；U-ABI + 全量 `%st`；冷路径，性能不重要。
- `lift_stop` 里 1,186 个 guest 异常（`#DE`/商溢出/SSE 对齐）应进 SEH，不是停。
- Quit/ESC/关窗回归：退出码 / frames / stop 正确。

## 4. entry 退役

| 类别 | 现在 | 目标 | Δ |
|---|---:|---:|---:|
| 派发表行 | 35,224 | **5,399**（A）/ 5,397（B） | −29,827 / −29,825 |
| 分量 | 10,979 | 5,397 | −5,582 |
| 函数起点 | 5,397 | 5,397 | 0 |
| call 返回点 root | 1,013 | 0 | −1,013 |
| 非根 call resume label | 24,245 | 0 | −24,245 |
| 函数内跳表 case root | ~598 | 0（须先 devirt） | −598 |
| SEH/EH 中段 root | ~2,300（重叠） | 0（A 留 2） | ~−2,300 |
| 无证据中段 root | 898 | 0（并回函数/删重复） | −898 |
| 平均 entry/分量 | 3.21 | **1.0** | — |

**必须保留**：函数入口 EA→func、shim thunk、跳表识别、未对齐 imm32 扫描、SEH 2 入口、响亮停机。
**可退役**：任意 EA resume、多入口 switch、`ea` 参数（normal call）、resume EA entry。

## 5. 前置 / 阶段

| 阶段 | 内容 | 判据 | 依赖 |
|---|---|---|---|
| **P0** | 跳表 devirt：56 站点 / 601 case / ~598 root 降成函数内 `switch`/比较链 | 不再 `jmp [table]` → `lift_dyn` miss；语义指纹不变 | — |
| **P1** | entry 表缩到 5,399（不动 ABI） | `lookup_entry` 5,399；`switch`/`%ea` 计数下降；语义指纹不变 | P0 |
| **P2** | 一个热函数的 `%GuestRet` + host call/ret 原型；Quit 回归 | `boundary ns/回合`、`dispatch/回合`、热路径 `%st`、Quit 退出码/frames | P1 |
| **P3** | 函数边界恢复 + 全量 host call/ret | 5,397 函数起点；99 个 IDA 起点补入；898 个无证据中段归类；语义指纹 | P2 |
| **P4** | SEH/guest 异常：2 入口 + 1,186 guest 异常路由 + Quit 回归 | Quit/ESC/关窗正确；`#DE`/SSE 对齐路径正确 | P1（可与 P2 并行） |
| **P5** | shim typed ABI（**推迟**；现有 `timeGetTime`/`PeekMessageA` 快路径保留） | 热 shim `%st` 清零；语义不变 | P3 |
| **P6** | x87 / 31 个硬编码 `%cpu` 偏移审计 | x87 独立状态；偏移表；语义指纹 | P3 |

**不设 host 栈深度守卫**（用户裁决）；`musttail` 作为实现选择，不作前置。若实际爆栈，按缺陷处理。

## 6. 非目标 / 接受的风险

**非目标**：
- 任意 EA resume；`setjmp`/`longjmp`/`iret`/obfuscation/overlay；
- E5 以外的 SEH chunk（469 个只被取地址，无崩溃史）；
- host 栈深度守卫（用户裁决）；
- 本轮 shim typed ABI（推迟；现有快路径保留）；
- x87 精度重写（沿用现状，AGENTS §12.6 的既有偏差）。

**接受的风险**：
- 函数边界恢复：99 个 IDA 起点不在 root、898 个无证据中段、1,619 折叠函数起点；
- 跳表 devirt 不完整会把 `jmp [table]` 变成响亮停；
- SEH/guest 异常路径未覆盖会停；
- `%ea` 从 normal call 删除需要 U/D-ABI 两档并存；
- `tail call` 只是 hint（非 `musttail`）时宿主栈会长；用户已裁决不考虑栈大小；
- x87 / 31 个偏移的既有偏差。

## 7. 读数与复现

```bash
# IR 普查（entry / switch / %ea / %st）
node apps/emulator-lift/tools/analysis/ir_census.mjs
# native 反汇编
llvm-objdump -d --no-show-raw-insn apps/emulator-lift/out/amayui-core.dll
# 跳表 / EA 描述
node tools/disasm.mjs --cases --ea 0x4B92F0
# 本轮的只读脚本与原始报告（gitignored）
# .tmp/radical-aot/04-lift-conflation.md
# .tmp/radical-aot/05-entry-return.md
# .tmp/radical-aot/06-crash-history.md
```

> 读数不是断言，不进 test；换 HEAD / 换生成物后先重跑 §7 的命令再改数字。

## 8. 未做 / 待核

1. 99 个 IDA 起点不在 root 集：补入函数边界恢复。
2. 898 个无证据中段 root 的机制：逐个归类（跳表/回调/折叠/产物）。
3. 1,619 个折叠函数起点的归属。
4. `%ea` U/D-ABI 两档的具体签名与迁移顺序。
5. `lift_stop` 1,186 guest 异常的 SEH 路由映射。
6. x87 独立状态的 ABI（指针/上下文）与 31 个硬编码偏移审计。
7. 跳表 devirt 的 `switch`/比较链形状与 `__text` 影响。
8. shim typed ABI 的元数据面（385 shim；本轮推迟）。
