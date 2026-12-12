# AOT 函数级真翻译：target-independent guest ABI（设计契约 v3）

> **这是什么**：实施契约（目标 ABI / entry 退役 / 前置 / 验收 / 未做），给实现者与后来者。
> **v3 与 v2 的关系**：v2 = 已入库的 `docs/03-emulator/aot-function-abi-design.md`（commit `d8ce5e27`，664 行）；
> v3 按独立复审 `.tmp/radical-aot/09-design-review-v2.md` 的 **3 blocker（B8/B9/B10）+ 9 major（M13–M21）**
> 逐条修订；每条“复审条目 → 处置 → 证据”见 `.tmp/radical-aot/10-design-v3-changes.md`。
> **状态**：v3 设计契约（2026-12-13）· **未实现** · 已入库；本轮修订只读（未构建 / 未跑游戏）。
> **口径**：win32 / x64 / RelWithDebInfo / `split8-O2-lto-abi`；`out/aot/` 2026-12-13；HEAD `3beca5f6`。
> 证据 = `.tmp/radical-aot/04-lift-conflation.md` / `05-entry-return.md` / `06-crash-history.md` /
> `07-design-review.md` / `09-design-review-v2.md`，以及本轮只读复算（`%cpu` 偏移普查、`.lst` 计数、`lift_table.inc` 计数）。
> **读数纪律**：§2 / §5 的数字是**读数**，不是断言；换 HEAD / 换生成物后先重跑 §11 的命令再改数字。
> **v3 的一句话**：同一个翻译器发**同一份不含宿主布局**的 LLVM IR；D-ABI 与 U-ABI 都只认
> `%GuestState`（272 B 固定布局）+ `%mem` + 不透明 `%host`；`%cpu` / `X86` 偏移 / `kStringAbiSkew`
> 一个都不进 lifted IR，宿主适配只在 runtime adapter。

## 0. 用户裁决（v1/v2 原样保留，⛔ 不重新裁决）

1. **不为 x86 / ARM 各写一套实现**：同一个翻译器 → 同一份 **target-independent LLVM IR** → x86-64 / ARM64 两个后端；
   profile 用 guest/IR 级计数（`guest_ea` / `ir_block_id`），host PGO/BOLT 只作单端调优。
   **v3 含义**：IR 里不得出现宿主 `X86` 偏移、`sizeof(std::string)` skew、`long double` / `x86_fp80`、
   `%cpu` 指针；guest 状态只经 `%GuestState` 的**类型化** GEP 或 §3.5 的 helper ABI。
2. **可以完全不支持任意 EA 的 resume**：正常业务是 call/return；`setjmp` / `longjmp` / `iret` /
   obfuscation / overlay 即使 crash 也可接受。**v3 含义**：入口表不承诺任意中段 EA；
   进入未承诺 EA ⇒ `entry_miss` **响亮停**（§4.2 / §5.3）；BAIL 只做一次显式派发，不插回本地 CFG。
3. **SEH 保留为 Quit 正确性路径**：Quit / ESC / 关窗必须正确；SEH 走冷路径、性能不重要；
   只保留 E5 的 2 个 **特殊入口**（`0x513B90` / `0x41389A`）。**v3 含义**：保留现有 `seh.cpp` 状态机、
   **不用 LLVM landingpad**；2 个根 + 6 个 U-ABI 内部 entry（这 6 个是分量内部 call resume/jz case，
   **不是新增特殊入口**，见 §5.2）；`kSehDispatchEa` **必须保留**（§5.6 / §6）。
4. **不做 host 栈深度守卫**：信任 guest；若实际爆栈，按缺陷处理。`musttail` 只作实现选择，
   不作正确性前置。**v3 含义**：验收不含栈深度阈值；`musttail` 失败退回 `tail` 并记录（§4.6）。
5. **shim typed ABI 推迟**：`timeGetTime` / `PeekMessageA` 快路径保留；本轮不动 shim 热路径。
   **v3 含义**：P5 才做 typed shim；P2 只做 shim **间接入口 ladder**（§4.2 / §4.3）。
6. **`%st` 的最终去向**：正常 guest call/return 不落 `%st`；`%st` 只在 shim / SEH /
   可观察指令（`pushad/popad`、`pushfd/popfd`、`int/iret`、**`rep`**）/ 未翻译 fallback。
   **v3 含义**：`%st` 不再是参数、也不是 `%cpu` 的别名；它只是 `%GuestState` 的前 36 B
   （GPR + EFLAGS）在边界上的**物化值**。正常 call/return 用 v1 的 live-in/out 标量（§3.6），
   v0 的 byval 只是正确性基线（§3.1 / §3.6）。

## 1. v3 修订摘要（B8/B9/B10 + M13–M21）

| # | 修订 | 复审条目 | v3 落点 |
|---:|---|---|---|
| 1 | **U-ABI 改成 target-independent**：`i32 @u_F(ptr %state, ptr %mem, i32 %ea)`；`%state` 是 `%GuestState*`（固定布局），U-ABI 体只用 `%GuestState` 的类型化 GEP / helper，**不再有 `%cpu` / `%st`** | **B9** | §3.1 / §3.2 / §5.7 |
| 2 | **定义 U/D adapter**：`%LiftEntry {kind, fn}`、`lookup_entry`、D-ABI / U-ABI 精确签名、IR 级的 `@lift_dyn` / `@lift_dyn_u`、D↔U 的 runtime 桥；`lift_dyn` 不再收 `%cpu` | **B8** | §3.2 / §3.7 / §4.2 / §4.3 / §5.7 |
| 3 | **`kSehDispatchEa` 从“可退役”移到“必须保留”**；只退役 `kContinuationEa`（回调哨兵改桩页发号），并列出 5 个认它的站点 | **B10** | §5.6 / §6.1 / §4.5 |
| 4 | `%GuestState` **精确布局 272 B / align 8**（不是 36 B，也不是 v2 推断的 304 B）；`%GuestRetFull` 280 B / align 8；给出 byval/return 的 P1 测量与 v0b 回退签名 | **M13** | §3.1 / §3.3 / §3.6 |
| 5 | 定义 x87/seg/xmm 的 **helper ABI**（`@x87_load` / `@x87_store` / `@x87_arith` / `@x87_word_*` / `@xmm_*` / `@seg_*`），入参 `%GuestState*` + 固定索引 | **M14** | §3.5 / §3.7 |
| 6 | fault 点 **`%GuestState` 物化机制**：每 D 函数入口取 canonical `HostCtx.state` + 块入口提交 + `host_pc→guest_ea` side table；`GuestFaultSite` 不再持有 `cpu` / `LiftRegs` | **M15** | §4.5 |
| 7 | **`status=3` 的产生者**：D 侧 `@guest_exception(...) -> %GuestRetFull`；U 侧 `@guest_exit_u(...) -> i32`（`kLiftSeh`）；`@seh_probe` 是它们内部的**同一条**路径，不是没有代码的“先调一下” | **M16** | §6.4 / §3.2 |
| 8 | **`seh_bad_return` 收窄**：只判“handler 帧仍在时，U 返回了既不是 `kSehHandlerReturnEa` 也不是 `kSehDispatchEa` 的 EA”；正常经合成返回点的 `ret` 不是错 | **M17** | §6.3 |
| 9 | **删掉“3 条重复 `proc near` / 5,493 / Δ3”**：直接扫描得 3,813 + 1,683 = **5,496**，0 重复 / 0 交集；§11 给可复现命令 | **M18** | §1 / §5.1 / §11 |
| 10 | `0x4BB412` 临时行**计入**迁移期物理表：**5,507 = 5,506 + 1**；P3 先 inline 再删，之后验 5,506 | **M19** | §5.1 / §5.5 / §7 |
| 11 | `%GuestFPU.st` 保持 **8 B `double` 槽**；guest 可见的 10 B 扩展精度格式在**指令内**由 `doubleToM80` / `m80ToDouble` 与 guest 内存交换（现状，已实现的显式偏差），不把 10 B 塞进 `%GuestState` | **M20** | §3.5 / §9 R12 |
| 12 | 锁定布局 / datalayout：**不用 `i128`**、显式 pad 字段、`align 8`；给 win32/mac 同一份 `.ll` 的布局检查 | **M21** | §3.1 / §11 |
| 13 | **D1 / D11 / D12 / D13 在 P0/P1 前解决**（ABI 形状 / status 闭集合 / U-D 桥 / `%GuestState` 布局）；D2–D6 / D8 按 phase | **D1–D13** | §7 / §12 |

**与 v2 数字的关系（不是推翻，是重算）**：

- v2 的 `%GuestState ≈ 304 B` 是按 v2 的 `%GuestFPU`（`[8 x i128]` + 多个 `i16` 字段）**推断**的；
  v3 用类型化布局（无 `i128`、显式 pad）锁定为 **272 B**。**“不是 36 B”这条结论不变**。
- v2 的 `%GuestRetFull ≈ 320 B` 同理由；v3 是 **280 B**（272 + status + detail）。
- v2 的“31 个 `%cpu` 偏移”在 v3 拆成 **28 个 `%GuestState` 布局常量**（改成类型化 GEP / helper）
  + **3 个纯宿主常量**（`616` / `1664` / `1696`，进 helper）。P6 的 gate 因此从“31 = 0”改成
  “`%cpu` = 0；3 个宿主常量 = 0；`%state` 上不得出现 `i8` 字节常量 GEP”。

## 2. 当前形状（读数，不是断言）

| 量 | 读数 | 来源 / 口径 |
|---|---:|---|
| `lift_cc_*` 分量 | **10,979** | IR `define` |
| 其中函数起点（root ∩ IDA） | **5,397** = 3,778 `proc` + 1,619 root 内 collapsed | 05 §2.2；总 collapsed 是 1,683，1,619 只是“在 root 里”那部分 |
| IDA 认得出的函数起点 | **5,496** = 3,813 `proc near` + 1,683 collapsed | 05 §1；**0 重复 EA、0 交集**（§11 复算） |
| 其中中段 / 折叠 / 未识别 root | **5,582** | 05 §2.2（类别有重叠，不可相加） |
| 派发 entry | **35,224 = 10,979 root + 24,245 call resume** | `lift_table.inc`（35,224 项 + 4 行头注）/ IR |
| call resume 占比 | **68.8%**；19,258 可逐条证明是 `call` 下一条 | 05 §3 |
| root 本身是 call 返回点 | **1,013**（05）/ 1,085（IR 可见） | 05 §3 |
| 回派发器出口 | **5,700**（call 3,245 + ret 1,819 + jmp 636）= 控制转移 **20.3%** | 04 §1 |
| `ret i32` | **41,489 = 41,270 + ~219** | 04 §3.3 |
| `%st` store / load | **178,501 / 142,948**；≈ **1.36 store/call** | 04 §3 / §4.3 |
| `%st` 热路径 | **3,566** = shim 2,258 + rep 1,249 + hook 3 + stop 56 | 04 §3 |
| x87 访问 / x87 regs / xmm | **206,688 / 2,114 / 103** | 04 §4.4 |
| **`%cpu` GEP 出现次数 / distinct 偏移** | **234,004 / 31** | 本轮只读普查（§11 命令）；28 个是 `%GuestState` 布局量，3 个是纯宿主量 |
| 3 个纯宿主偏移的出现次数 | `1664` × **10,979** · `616` × **276** · `1696` × **276** | 同上；`1664` 是每个函数一次 `flushTick`，616/1696 是原子闸 |
| `lift_stop` | **1,691** = 1,186 guest 异常 + 276 原子闸 + 113 `int` + 116 未实现 | 04 §6.4；guest 异常 = 665 + 386 + 107 + 28 |
| 历史 crash（目标没发现/没生成） | **6 起，0 起普通 call 目标缺口**；唯一真特殊跳转 = SEH（2 EA） | 06 §0 |
| 跳表 | **56 张表 / 601 条 `dd offset` / 598 个 root** | 05 §5.2 |
| `poly` 导入桩 | **289** 个 `j_*` 6 字节桩 + **3** 个 `poly:` 真实小函数；1,683 collapsed 里 `j_*` 是 **286** | 05 §2.2 / §5.1 |
| 4 个 U 候选分量的 entry 数 | **168** = `4BA6B0` 17 + `4BA890` 143 + `41389A` 5 + `513B90` 3 | 本轮 `lift_table.inc` 只读计数；目标形状只保留其中 10 个（§5.7） |

**结论**：`LiftFn` 的 `ea` 只服务入口 `switch`；`ret i32` 是协程 yield；35,224 个 entry 里 68.8% 是 call resume。
当前形状是“协程 + trampoline”，不是 guest 函数调用。v3 不改这个诊断，只改目标形状与 ABI。
**每个 `lift_cc_*` 都含 `%cpu` GEP**（`%st = gep %cpu, 0` + `flushTick` 的 `1664`）⇒ P6 不可能在
“函数仍收 `%cpu`”的前提下成立；v3 先把 `%cpu` 从函数签名里拿掉，再谈偏移审计。

## 3. 目标 ABI

### 3.1 `%GuestState` 的精确布局（M13 / M21）

**目标类型的唯一真源**（`.ll` 里只出现这一份；runtime 的 C++ 镜像逐字段 `static_assert` 对齐）：

```llvm
%GuestRegs  = type { [8 x i32], i32, i32 }                 ; +0   r[8], eflags, eip
%GuestSeg   = type { [6 x i16], i32, i32 }                 ; +40  seg[6], fs_base, gs_base
%GuestFPU   = type { [8 x double], i16, i16, i8, i16 }     ; +64  st[8], cw, sw, top, tag
%GuestXMM   = type { [8 x [2 x i64]] }                     ; +136 xmm0..7（16 B/个）
%GuestState = type { %GuestRegs, %GuestSeg, i32, %GuestFPU, %GuestXMM, i32, i32 }
;                     0..39       40..59   60(pad) 64..135   136..263   264(mxcsr) 268(pad)
; size = 272, align = 8
%GuestRetFull = type { %GuestState, i32, i32 }              ; size = 280, align = 8（status, detail）
%LiftEntry    = type { i32, ptr }                           ; size = 16,  align = 8（kind, fn）
```

**字节偏移表**（绝对偏移；`⛔` 不许在 IR 里写这些数字，见 §3.5 的访问规则）：

| off | size | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 32 | `r[0..7]` | EAX ECX EDX EBX ESP EBP ESI EDI |
| 32 | 4 | `eflags` | 真位位置 |
| 36 | 4 | `eip` | 只在停机 / fault / BAIL 的诊断面有意义 |
| 40 | 12 | `seg[0..5]` | ES CS SS DS FS GS（选择子） |
| 52 | 4 | `fs_base` | guest TEB；⛔ 不是宿主 fs |
| 56 | 4 | `gs_base` | guest 值 |
| 60 | 4 | `pad0` | 恒 0（与 `X86` 的 60..63 pad 同位置） |
| 64 | 64 | `st[0..7]` | **8 B `double` 槽**（M20，见 §3.5） |
| 128 | 2 | `cw` | x87 控制字 |
| 130 | 2 | `sw` | x87 状态字 |
| 132 | 1 | `top` | 0..7 |
| 133 | 1 | `pad1` | 结构体内部 pad（`i8` 后接 `i16`） |
| 134 | 2 | `tag` | tag word |
| 136 | 128 | `xmm[0..7]` | 每个 `[2 x i64]`，小端低 lane 在前 |
| 264 | 4 | `mxcsr` | 只建模 IE 位（现状） |
| 268 | 4 | `pad2` | 恒 0 |

- **为什么是 272 而不是 304**：v2 的 `%GuestFPU` 用 `[8 x i128]`（XMM）+ 多个裸 `i16`，在
  `i128:128` 的假设下推出 292→304（按 align 16 上取整）。v3 **不用 `i128`**、XMM 用 `[2 x i64]`、
  pad 显式写出 ⇒ 布局只由 `i32/i64/double/i16` 的 align（4/8/8/2，x86-64 与 ARM64 相同）决定。
  没有任何隐式 padding 依赖 datalayout。
- **字段偏移与当前 `X86` 的 guest 前缀一致**（`x86.h:177-201` + `x87_layout.h:29-57`）：
  `r@0 / eflags@32 / eip@36 / seg@40 / fs_base@52 / gs_base@56 / fpu(regs@64, cw@128, sw@130,
  top@132, tag@134) / xmm@136 / mxcsr@264`；**60..63 是两侧的 pad（不读）**，268..271 是
  `%GuestState` 的 pad2（`X86` 的 268..271 是 `ShimState` 之前的对齐 pad）。这是选定的固定布局，
  **不依赖**宿主；它让 adapter 的 `%GuestState ↔ X86` 转换在 0..267 是**一次 268 B memcpy**
  （`static_assert` 钉住字段偏移；pad 字节不参与语义），`X86` 的 268 之后（`insns` / 运行标志 /
  服务指针）永远不进 `%GuestState`。
- `align 8` 不是“约等于”：`%GuestState` 的最大字段 align 是 8（`double` / `[2 x i64]`），
  size 272 是 8 的倍数。`byval(%GuestState)` 的副本、canonical / 测试的 `%GuestState*` 都要求 8 对齐
  （LLVM 类型自身保证；不需要 16）。
- **P1 的布局门**（M21）：用 §11 的 C 镜像 + 两条 `clang --target=` 编译，`_Static_assert`
  `sizeof(GuestState)==272` 且每个字段 offset 与上表一致；win32 与 mac 两目标都必须绿。
  同一份 `.ll` 只需 `llvm-as` 能过；**P6 的 `.ll` diff 同时比 `%GuestState` 的 size/align**。

**为什么 `%GuestRetFull` 多一个 `detail` 字段**：v2 只有 `{state, status}`，status 非 0 时
`stop @ EA` / fault EA / CALLBACK 的 next EA 只能靠宿主另存。v3 加 `i32 detail` 后
`{272, i32, i32}` = 280 B，**与不加 detail 时按 align 8 上取整的 280 B 完全相同**（零字节成本），
却让 D-ABI 的返回值自带诊断/续延目标（§3.3）。

### 3.2 D-ABI / U-ABI 签名（B8 / B9）

```llvm
; ---- D-ABI：正常 guest 函数（5,496 个函数入口）----
%GuestRetFull @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea,
                     ptr byval(%GuestState) %in)

; ---- U-ABI：SEH 冷路径 / host hook（目标形状 4 个函数 / 10 个 entry）----
i32 @u_<F>(ptr nonnull %state, ptr nonnull %mem, i32 %ea)

; ---- 表项 ----
%LiftEntry @lookup_entry(i32 %ea)          ; kind: 0 = D-ABI, 1 = U-ABI, 0xFFFFFFFF = miss
```

- **D-ABI**：`%host` 不透明、非空；`%mem` 是 guest 基址、非空、共享不拷贝；`%ret_ea` 是期望的返回令牌
  （`0` = 没有宿主 caller：初始入口 / SEH / 迁移期 hook）。`%in` 是 **byval 的 `%GuestState` 副本**；
  `%GuestRetFull` 按值返回完整状态 + status + detail。
- **U-ABI**：`%state` 指向 adapter 的 **canonical `%GuestState`**（见 §4.3 的 `HostCtx.state` 约定），
  caller-owned、可原地改、8 对齐、非空；`%ea` 是本函数的入口 EA（switch 选择器）。
  **没有 `%host`、没有 `%cpu`、没有 `%st` 参数**。U-ABI 函数需要宿主时只经 `@u_host(%state)`（§4.3）。
- **`%cpu` 不在任何 lifted 签名里**：生成物里 `%cpu` 这个名字应为 0 次（§8.2 gate）。
- **粒度 = guest function**：`%GuestState` 让一个函数一个入口；不再有 `%ea` 入口 switch（D-ABI）。
  U-ABI 的 `%ea` switch 只保留给 SEH 分量的 3/5 个外部 entry 与 2 个 hook。
- **`%host` 不得 `getelementptr` 宿主字段**：`%host` 只转交 helper；IR 不知道 `X86` 的布局。
- **调用点按 kind 调用**：`lookup_entry` 返回 `%LiftEntry`；IR 只允许在 `@lift_enter` / `@lift_dyn` /
  `@lift_dyn_u` 三个**生成的 IR adapter** 里 `switch kind`（§3.7 / §4.2），⛔ 不在每个间接站点内联两套签名。

### 3.3 status / detail 闭集合（M16）

```text
status = 0                 OK（状态有效；detail = 0）
status = 1                 STOP（host 已置停 / stop_why 已写；detail = stop 站点 EA）
status = 2                 CALLBACK（shim take_control / guest 回调；detail = 下一个 guest EA）
status = 3                 SEH（异常已交给 seh.cpp；detail = fault 站点 EA；状态有效）
status = 0x8000_0000 | EA  BAIL（guest ret 的目标不是 %ret_ea；EA = 实际目标；detail = 0）
其它值                      响亮停（宿主自身 bug）
```

- **BAIL 是唯一允许把“动态 guest EA”当入口的慢路径**：调用者可以立即 `lookup_entry(target)` 做**一次**
  显式派发，也可以原样上抛；**不把 target 当 resume 插回本地 CFG**；miss ⇒ 响亮停。
- **status 2（CALLBACK）**：D-ABI 调用点的 shim 返回 `%next`，若 `%next` 既不是本地 resume、
  也不是 `kLiftHalt` / `kSehDispatchEa`，就构造成 `{state, 2, %next}` 上抛；宿主按 `%next` 调度回调。
  这是 v2 的 CALLBACK 语义（§3.3），只是改成 `%GuestRetFull` 携带。
- **`status != 0` 时状态有效**：`%GuestRetFull.state` 一定是最终状态；调用者不得读调用前的本地缓存。
- **U-ABI 的返回值**用同一套编码（i32）：正常 EA / `kLiftBail = 0x8000_0000|EA` / `kLiftSeh = 0xFFFFFFFD` /
  `kLiftHalt = 0xFFFFFFFE`（§4.3 的 `d_to_u` / `u_to_d` 表）。

### 3.4 guest ABI 约定表（v2 原样保留）

| 约定 | 参数 | `this` | 清栈 | 返回值 | callee-saved | 备注 |
|---|---|---|---|---|---|---|
| **cdecl** | 右到左压 guest 栈 | — | **caller** 在返回点后 `add esp, argc*4` | EAX（整数/指针）、EDX:EAX（`__int64`）、ST0（float/double/long double）、XMM0（`__m128`） | EBX / ESI / EDI / EBP | varargs 也是 cdecl；`ret` 的 imm16 = 0 |
| **stdcall** | 右到左压栈 | — | **callee** `ret imm16` | 同上 | 同上 | Win32 API 常见；`imm16 = argc*4` |
| **thiscall** | 右到左压栈 | **ECX** | **callee** `ret imm16` | 同上 | 同上 | MSVC C++ 成员；语料 2,910 处 `ecx=this` |
| **fastcall** | 前两个进 ECX / EDX，其余压栈 | — | **callee** `ret imm16` | 同上 | 同上 | 语料站点未单独统计；P2 若统计为 0 则标“未用” |
| **varargs** | cdecl；所有参数按栈传递（float 提升为 double） | — | caller | 同上 | 同上 | **x86-32 不用 AL**（AL = XMM 计数是 x64 约定） |
| **`__int64` 返回** | — | — | — | **EDX:EAX** | — | 已取证：`.lst` `sub_4EE040` 返回 `unsigned __int64` |
| **`__m128` 返回** | — | — | — | **XMM0** | — | v0 全量带 XMM；v1 只在 live-out 证明后才省 |
| **float / double 返回** | — | — | — | **ST0**（x87）或 XMM0（SSE 路径） | — | v0 两个都带；不按“只 eax”收窄 |
| **大结构返回（sret）** | caller 传隐藏指针 | — | — | callee 把该指针放 EAX | — | 在 lifted 代码里建模成**显式指针参数**，不依赖宿主 sret |
| **`ret imm16`** | — | — | **callee**：`esp += 4 + imm16` | — | — | 顺序固定：先弹返回地址（+4），再加 imm16 |
| **`ret`（无 imm）** | — | — | `esp += 4` | — | — | cdecl 的 `add esp,N` 是返回点后的普通 guest 指令，**不**由 callee 做 |
| **EFLAGS** | — | — | — | 按 callee 实际留下的值 | — | guest ABI 不保证 flags 跨调用；DF 必须在调用边界为 0 |

**ESP 的 pre/post 语义**（v2 保留）：

- `%GuestState.esp` = **callee 入口、caller 已压完参数和返回地址之后**的 ESP，**指向返回地址**。
- 正常返回：`%GuestState.esp` = **弹出返回地址并加上 `imm16` 之后**的值（callee cleanup 已做）；
  cdecl 的 caller 再执行自己的 `add esp,N`。
- BAIL：`%GuestState.esp` = **`ret` 站点的 ESP**（仍指向返回地址）；`bail_target = [mem+esp]`。

### 3.5 x87 / SSE / FS / GS：target-independent 表示与 helper ABI（M14 / M20）

**访问规则（写死，P6 按它审计）**：

1. `%GuestState` 内的字段访问**只许**用**类型化 GEP**（`getelementptr %GuestState, ptr %state, i32 0, i32 <field>, ...`）
   或 §3.5 的 helper。⛔ 不许 `getelementptr i8, ptr %state, i64 <常量>`（那会把布局常量写回 IR）。
2. `%host` 只给计数 / 闸门 / 停机 / SEH / shim；⛔ 不用来读 guest 状态。
3. helper 内部可用宿主类型（C++ `GuestState` 镜像、`double`、`memcpy`），但 **IR ABI 固定**；
   helper 必须能被 LTO 内联（它们与 `lift_tick` 同一条路径：`.ll` 里是调用，机器码里没有调用）。

**helper ABI（IR 侧唯一的 x87/seg/xmm 出口）**：

```llvm
double @x87_load(ptr %state, i32 %idx)              ; ST(idx)（按 top 折算后）
void   @x87_store(ptr %state, i32 %idx, double %v)
i32    @x87_word_get(ptr %state, i32 %which)        ; 0=cw 1=sw 2=top 3=tag（与 §3.1 的偏移同序）
void   @x87_word_set(ptr %state, i32 %which, i32 %v)
double @x87_arith(ptr %state, i32 %op, double %a, double %b)   ; op 是闭集合；⛔ 不传宿主枚举的裸值
i64    @xmm_get(ptr %state, i32 %idx, i32 %half)    ; half: 0=低 64 位 1=高 64 位
void   @xmm_set(ptr %state, i32 %idx, i32 %half, i64 %v)
i32    @seg_read(ptr %state, i32 %which)            ; 0..5 选择子
void   @seg_write(ptr %state, i32 %which, i32 %v)
i32    @seg_base(ptr %state, i32 %which)            ; 0=fs 1=gs
i32    @lift_x87_sem(ptr %host, ptr %state, ptr %mem, i32 %op)  ; 超越函数 / fprem / fscale / fxtract / fxam；返回 0=ok 1=stop
```

- **能内联的就内联**：简单的槽 / 字读写可以发射成等价的类型化 GEP（IR 里没有字节常量，
  由 LLVM 从类型算偏移）；**必须走 helper 的是**：超越函数族、`fprem/fscale/fxtract/fxam`、
  10 B 扩展精度内存格式的加宽/收窄、环境区保存/恢复、以及任何需要宿主语义的 x87 操作。
  两种写法都满足“IR 与后端无关”；helper 是硬缺口的安全出口。
  如果 P1 在某个后端发现类型化 GEP 的降级不符合预期，退路是把该字段也移进 helper
  （`@state_get_*` / `@state_set_*`），IR 仍然零字节常量；⛔ 退路不许变成 `%cpu` / 宿主偏移。
- **10 B 扩展精度只在 guest 内存里**（M20）：`%GuestFPU.st` 是 **8 B `double` 槽**；
  `fnstenv` / `fnsave` 的 10 B 槽由 `doubleToM80` 从 double **加宽**写出，`fldenv` / `frstor`
  由 `m80ToDouble` **收窄**读回（`lift_gen_emit.cpp:7952-7988` / `:7991-8019`；
  `fpu_bridge.h:57-58` 明确“加宽无损、收窄就是 double 的舍入”）。⇒ **不需要**把 `%GuestState` 的
  ST 槽改成 10 B；guest 可见的 80-bit 编码已经存在，只是寄存器精度仍是 double。
- **显式偏差（AGENTS §12.6，不是新裁决）**：尾数 80→53 位、PC 字段无效、PE 恒 0、超越函数用宿主 libm
  （`fpu_bridge.h:9-24`）。v3 **不改变**这个偏差；如果哪天要 80-bit 算术，那是**新的精度裁决 + ABI 修订**
  （`%GuestFPU.st` 10 B ×8 ⇒ `%GuestState` 尺寸变化，`x87_load/store/arith` 的 ABI 也要换），
  ⛔ 不能把它当实现细节混进 v3。
- **FS/GS 不碰宿主 `%fs` / `%gs`**：guest `fs:[x]` = `%mem + %GuestState.fs_base + x`；
  `fs_base/gs_base` 是 guest 值（`x86.cpp` 的 `eaOf` 同口径）。
- **`kStringAbiSkew` 不得出现在生成物里**：`sizeof(std::string)` 是宿主 ABI 细节；它只能出现在
  helper 的 C++ 实现里。`kGuestThreadIsMain` / `kAudioFeeder` / `kInsns` 三个偏移**只**在
  `@guest_atomic_gate` / `@lift_tick` 的实现里；`.ll` 里出现即 P6 红。

### 3.6 byval 的测量与 v0b 回退（M13 / M1）

- **v0 的搬运量（按 §3.1 精确布局）**：每次 call 的 byval 复制 **272 B**，返回 `%GuestRetFull` **280 B**；
  一次 call/return 合计 **552 B**。按 4 B 字约 **138** 次 store/load，按 8 B 约 **69** 次。
  与当前 `%st` 的 **1.36 store/call**（04 §4.3）比是 **~50–100×**，v2 的 1.5× 阈值**必然触发**。
- **v0 只作正确性基线**：它保证“状态不丢”，不承诺热路径成本。P1 的第一件事是量它，不是假设它能赢。
- **P1 的测量**（写死）：
  1. 写 3–5 个 `noinline` 原型（`%GuestRetFull` 返回 + byval 入参），`clang -O2 -S` 与
     `llvm-objdump -d` 数**每次 call 的 store/load**；
  2. 同一组原型用 v0b（下）再量一次；
  3. 判据：byval 的 store+load ≤ 当前 `%st` 的 **1.5×** ⇒ 保留 v0；否则切 **v0b**。
- **v0b（预批准的回退，签名现在就定死，不要在 P1 临时发明）**：

```llvm
%GuestRet = type { i32, i32 }        ; status, detail；8 B，寄存器返回
%GuestRet @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea,
                 ptr nonnull %in, ptr nonnull %out)   ; 两个 %GuestState*
```

  - `%in` / `%out` 允许指向同一块（callee 必须先读后写）；因此**不加 `noalias`**。
  - callee 在**所有** status 下都把最终状态写进 `%out`；caller 只读 `%out`。
  - v0b 的 `%GuestRet` 是 8 B，按寄存器返回，没有 sret；这是它相对 v0 的主要收益。
  - v0 → v0b 是**一次明确的 ABI 修订**（P1 读数触发），不是“实现细节”；切换时同步改
    `lookup_entry` 的 fn 类型与 `@lift_dyn` 的声明，并在 §8.2 记一次前后读数。
- **v1 才是热路径的终点**：逐站点 live-in / live-out 标量 + `ptr %full_out`（只在 status != 0 时写全量）。
  v0/v0b 只服务冷函数与迁移期；**正常 call/return 不落 `%st`** 靠 v1 兑现（用户裁决 #6）。

### 3.7 host boundary ABI（IR 能看到的全部 `extern "C"`，⛔ 无 `%cpu`）

**规则**：IR 只许调用下表的签名；新增 helper 必须同时进这张表与 §8.2 的审计。
`%host` 是不透明 `HostCtx*`；`%state` 是 `%GuestState*`；`%mem` 是 guest 基址。
**没有任何 helper 收 `X86*` / `%cpu`**；唯一的函数指针参数是 `@call_u` 的 `%fn`
（U-ABI 三参 `i32(ptr,ptr,i32)`，不是旧的 `LiftFn` 名字）。

| helper | 精确签名 | 语义 / 调用面 |
|---|---|---|
| `@lift_tick` | `void (ptr %host, i32 %n)` | `insns += n`；LTO 内联（替代 `1664` GEP） |
| `@guest_atomic_gate` | `i32 (ptr %host)` | 1 = 放行，0 = 停；读 `616`/`1696`（LTO 内联） |
| `@lift_stop_d` | `void (ptr %host, ptr %state, i32 %ea, i32 %kind)` | D 侧非 SEH 停机：置 `running=false` / `stop_why`；IR 随后返回 `{state,1,ea}` |
| `@guest_exception` | `%GuestRetFull (ptr %host, ptr %mem, i32 %ea, i32 %kind, ptr byval(%GuestState))` | D 侧 fault：`@seh_probe` → `status=3` 或 `status=1`（§6.4） |
| `@guest_exit_u` | `i32 (ptr %state, ptr %mem, i32 %ea, i32 %kind)` | U 侧 fault/停机：`kLiftSeh` / `kLiftHalt` |
| `@lift_x87_sem` | `i32 (ptr %host, ptr %state, ptr %mem, i32 %op)` | 超越函数 / fprem / fscale / fxtract / fxam；0 = ok，1 = stop |
| `@lift_shim_import` | `i32 (i32 %idx, i32 %slot_ea, ptr %host, ptr %state)` | 返回 next EA（§3.3 映射） |
| `@lift_shim_reg` | `i32 (i32 %idx, i32 %slot_ea, i32 %regv, ptr %host, ptr %state)` | 同上 |
| `@lift_clock_ms_direct` | `i32 (i32 %idx, i32 %slot_ea, i32 %regv, ptr %host, ptr %state)` | 同上 |
| `@lift_peek_direct` | `i32 (i32 %idx, i32 %slot_ea, ptr %host, ptr %state)` | 同上 |
| `@lift_rep_bulk` | `i1 (ptr %host, ptr %state, ptr %mem, i32 %ea, i32 %kind, i32 %size)` | `rep movs/stos` 快路径；true = 已整段完成 |
| `@lift_note_write` | `void (ptr %host, i32 %ea, i32 %n)` | 仅 `LIFT_WATCH` |
| `@lift_host_hook` | `void (i32 %id, ptr %host, ptr %state)` | recovery / skip-logo 注入点 |
| `@lift_instr_hook` | `void (ptr %host, ptr %state)` | 脚本派发点 |
| `@lift_plugin_opcode_init` | `void (ptr %host, ptr %state)` | `0x4BB412` 一次性安装（P3 inline 后删表行） |
| `@lookup_entry` | `%LiftEntry (i32 %ea)` | `{kind, fn}`；miss 用 kind=-1 |
| `@lift_enter` | `%GuestRetFull (ptr %host, ptr %mem, i32 %ret_ea, ptr %state, i32 %ea)` | **host 侧唯一入口**：lookup + 按 kind 调 D/U；`%state` 必须是 canonical `HostCtx.state`（`ptr`，不是 byval）；host 的 C++ 签名无 byval（§3.7 / §4.4） |
| `@guest_state` | `ptr (ptr %host)` | 返回 `&HostCtx.state`（LTO 内联）；D 函数入口取一次，块入口 / 调用点把状态提交到它 |
| `@u_host` | `ptr (ptr %state)` | canonical state → `HostCtx*`；runtime 用 **thread-local 当前 HostCtx** 校验 `&ctx->state == %state` 后返回，⛔ 不靠 offset 0 的指针算术 |
| `@call_u` | `i32 (ptr %fn, ptr %host, ptr %mem, ptr %state, i32 %ea)` | D→U 桥（同步 canonical state） |
| `@u_to_d` | `%GuestRetFull (ptr %host, ptr %state, i32 %uval)` | U→D 的返回映射 |
| `@d_to_u` | `i32 (ptr %host, i32 %status, i32 %detail)` | D→U 的状态码映射 |
| `@entry_miss` | `%GuestRetFull (ptr %host, ptr %state, i32 %target, i32 %kind)` | 响亮停（`status=1`；`stop_why` 已写） |
| `@entry_miss_u` | `i32 (ptr %host, ptr %state, i32 %target)` | 响亮停（`kLiftHalt`） |

**shim helper 的返回语义**：沿用 v2/现状的 i32“next EA”；D 调用点按 §3.3 映射成
`status=0/1/2/3`（`%next == resume` / `kLiftHalt` / 其它 / `kSehDispatchEa`）。
shim helper 的 `%state` 是当前调用点的 `%GuestState`（canonical 或 `@lift_dyn` 的 byval 副本）；
runtime 在 0..267 做 268 B memcpy 进/出 `X86`，
shim 体仍然只改 `X86`（宿主侧），**这一层永远不进 `.ll`**。

**`@lift_enter` 是 host 与 D-ABI 的唯一接缝**：host（`AotHost::run` / feeder / winmm / 回调桥）
不直接调用 `%GuestRetFull` 的 D 函数指针（那要求 C++ 侧按 byval 调），而是调 `@lift_enter`：
它的 `%state` 是 `ptr`，C++ 侧的签名是
`GuestRetFull (*)(void* host, uint8_t* mem, uint32_t ret_ea, GuestState* state, uint32_t ea)`；
只有返回值是 280 B 的按值 struct（平台 ABI 两侧都是 sret，clang 同源）。`@lift_enter` 的 IR 体：

```llvm
define %GuestRetFull @lift_enter(ptr %host, ptr %mem, i32 %ret_ea, ptr %state, i32 %ea) {
  %e    = call %LiftEntry @lookup_entry(i32 %ea)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %r  = call %GuestRetFull %fn(ptr %host, ptr %mem, i32 %ret_ea,
                               ptr byval(%GuestState) %state)
  ret %GuestRetFull %r
u:
  %uv = call i32 %fn(ptr %state, ptr %mem, i32 %ea)
  %r2 = call %GuestRetFull @u_to_d(ptr %host, ptr %state, i32 %uv)
  ret %GuestRetFull %r2
miss:
  %r3 = call %GuestRetFull @entry_miss(ptr %host, ptr %state, i32 %ea, i32 2)
  ret %GuestRetFull %r3
}
```

⇒ host 侧不再需要 `LiftFn` / `LiftEntry.fn` 的 C++ 函数指针类型；`@lift_enter` 是生成的 IR，
`%fn` 的 byval 调用只发生在 IR 内部。

**`@lift_tick` / `@guest_atomic_gate` 的 LTO 约束**：它们必须在带 `/Ob2`（win32）的 LTO TU 里
（与现状 `lift_tick` 同一条，AGENTS §12.8-3），否则每块一次真调用会把收益吃掉；
缺省档的 `.ll` 里只有调用，机器码里应该 0 次（P6 的读数之一）。

## 4. 控制转移

### 4.1 降级表

| guest | 降级 | 状态搬运 |
|---|---|---|
| `call rel32` → 已知 / 可结构化 | **D-ABI host call** | live-in/out（v1）或 `%GuestState`（v0） |
| `call r/m` → shim 桩页 | `lookup_shim(stub_ea)` → thunk（同一 `%GuestRetFull` 形状） | 仅 shim 声明的 args + `%GuestState` 边界 |
| `call r/m` → 已 devirt | `lookup_entry(target)`：kind 0 ⇒ D-ABI call；kind 1 ⇒ `@call_u` + `@u_to_d`（D→U 桥） | 同 D-ABI / 桥 |
| `call r/m` → 未知 | **响亮停**（`entry_miss` / `AotStop::DecodeError` 点名 EA） | — |
| `jmp rel32` 同函数 / 跨函数 | `br` / `musttail`（D-ABI，同签名） | 无额外 |
| `jmp r/m` → 可 devirt | 比较链 / `switch` + D-ABI `musttail` | 无额外 |
| `ret` | 令牌校验 → host `ret`；不匹配 → BAIL（完整状态） | BAIL 才全量 |
| `push/pop` | guest 内存 + SSA esp | 无 |
| shim | typed thunk（P5）或显式 args 慢路径 | 仅 shim |
| SEH | **U-ABI + `seh.cpp` 状态机**（不是 landingpad） | 仅 SEH（冷路径，全量） |
| guest 回调 | host call `g_<fn>`，续延 = C++ 栈；返回哨兵 = 桩页发号 | 无 |
| fault | `%state` 影子 + side table（§4.5） | 仅 fault |

### 4.2 间接入口 ladder 与两个间接 IR adapter（B8）

**唯一解析顺序**（`@lookup_entry` 是唯一入口；IR 不自己查表）：

1. **`target ∈ [stub_page, stub_page + slots*4)`** ⇒ shim ladder（`@lift_shim_*`，见 §4.3）；
   页内但注册表没有 ⇒ 响亮停。
2. 否则 `lookup_entry(target)`：
   - `kind == 0` ⇒ D-ABI；
   - `kind == 1` ⇒ U-ABI（**D 侧只允许在 `@lift_dyn` 里经 `@call_u` + `@u_to_d` 桥**；
     间接 `jmp` 命中 U ⇒ 响亮停，因为 U entry 不是尾调用目标）；
   - miss ⇒ `entry_miss` + 点名 EA，`table_misses++`。
3. **禁止**把 `target` 原样作为 next PC 返回、禁止任意 EA resume。

**`@lift_dyn`（生成的 IR adapter，D-ABI 间接 call 用）**：

```llvm
define %GuestRetFull @lift_dyn(ptr %host, ptr %mem, i32 %ret_ea,
                               ptr byval(%GuestState) %state, i32 %target) {
entry:
  %e    = call %LiftEntry @lookup_entry(i32 %target)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %r = call %GuestRetFull %fn(ptr %host, ptr %mem, i32 %ret_ea,
                              ptr byval(%GuestState) %state)
  ret %GuestRetFull %r
u:                                   ; D→U：只经 runtime 桥，不在 IR 里强转签名
  %uv = call i32 @call_u(ptr %fn, ptr %host, ptr %mem, ptr %state, i32 %target)
  %r2 = call %GuestRetFull @u_to_d(ptr %host, ptr %state, i32 %uv)
  ret %GuestRetFull %r2
miss:
  %r3 = call %GuestRetFull @entry_miss(ptr %host, ptr %state, i32 %target, i32 2)
  ret %GuestRetFull %r3
}
```

- **间接 `jmp` 不走 `@lift_dyn`**：它在尾位置，要求真尾调用。站点发**内联**的
  `lookup_entry` + `switch kind`；kind 0 分支用 `musttail call` + `ret`（签名与 caller 相同）；
  kind 1 / miss ⇒ 响亮停（U entry 不是 jmp 目标）。这样动态 jmp 不涨宿主栈。
  `musttail` 被 LLVM 拒绝时退回 `tail`（用户裁决 #4），记一条读数。
- **`@lift_dyn` 只做“一次派发”**；它不把 `%target` 当 resume 插回本地 CFG。

**`@lift_dyn_u`（生成的 IR adapter，U-ABI 内部 call 用）**：

```llvm
define i32 @lift_dyn_u(ptr %state, ptr %mem, i32 %ret_ea, i32 %target) {
entry:
  %host = call ptr @u_host(ptr %state)          ; U→host：只有这一条桥
  %e    = call %LiftEntry @lookup_entry(i32 %target)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %r  = call %GuestRetFull %fn(ptr %host, ptr %mem, i32 %ret_ea,
                               ptr byval(%GuestState) %state)
  %ns = extractvalue %GuestRetFull %r, 0
  %st = extractvalue %GuestRetFull %r, 1
  %dt = extractvalue %GuestRetFull %r, 2
  store %GuestState %ns, ptr %state
  %ok = icmp eq i32 %st, 0
  br i1 %ok, label %done, label %map
done:
  ret i32 %ret_ea
map:
  %u  = call i32 @d_to_u(ptr %host, i32 %st, i32 %dt)
  ret i32 %u
u:                                              ; U→U：直接调用，状态原地
  %uv = call i32 %fn(ptr %state, ptr %mem, i32 %target)
  ret i32 %uv
miss:
  %u2 = call i32 @entry_miss_u(ptr %host, ptr %state, i32 %target)
  ret i32 %u2
}
```

- U 分量的 call 站点只做 `%r = call i32 @lift_dyn_u(...)` + `%r == %ret_ea` 的本地比较；
  不等 ⇒ 把 `%r` 从 U 函数返回（上抛给 trampoline）。
- ⛔ U 分量里**不直接** `call %GuestRetFull @g_X`；所有出站调用都经 `@lift_dyn_u`。
  这是“U-ABI 体只用 `%GuestState` + helper”的具体落点。
- **关于任务书的 `(ptr %state, ptr %mem, i32 %ea)`**：`%state` / `%mem` / `%ea` 是 U 侧的核心三参；
  `@lift_dyn_u` 多一个 `%ret_ea`，因为 BAIL 令牌校验需要“期望的返回地址”，而它不该由 U 分量
  自己判 call/jmp。若坚持三参，也可以从 guest 栈 `[state.esp]` 读（call）或传 0（jmp）；
  v3 选显式传，语义更清楚，仍然**没有** `%host` / `%cpu`。D 侧的“统一入口”是
  `@lookup_entry` + `@lift_dyn`，`@lift_dyn` 的额外参数都是 D-ABI 本来就有的（`%host` / `%ret_ea`）。

### 4.3 D↔U 的精确桥（B8）

| 方向 | 入口 | 签名 | 转换 / 返回 |
|---|---|---|---|
| D→U | `@call_u` | `i32 @call_u(ptr %fn, ptr %host, ptr %mem, ptr %state, i32 %ea)` | runtime 把 `%state` 复制进 `HostCtx.state`（canonical），调用 `fn(state, mem, ea)`，再把结果写回 `%state`；返回 U 的 i32 |
| D→U | `@u_to_d` | `%GuestRetFull @u_to_d(ptr %host, ptr %state, i32 %uval)` | `uval` 是正常 EA ⇒ `status = BAIL|uval`；`kLiftHalt` ⇒ 1；`kLiftSeh` ⇒ 3；其它 ⇒ 响亮停；state 已由 `@call_u` 写回 |
| U→D | `@d_to_u` | `i32 @d_to_u(ptr %host, i32 %status, i32 %detail)` | status 1 ⇒ `kLiftHalt`；3 ⇒ `kLiftSeh`；`BAIL|EA` ⇒ EA；0 不应被调用（响亮停）；其它 ⇒ 响亮停 |
| U→host | `@u_host` | `ptr @u_host(ptr %state)` | 只接受 adapter 的 canonical state；runtime 用 thread-local 当前 `HostCtx*` + 指针相等校验返回；⛔ 不许对 D 帧的 byval 副本调用 |
| U→D | `@lift_dyn_u` + `@d_to_u` | 见 §4.2 | 正常 D 返回 ⇒ `ret_ea`（本地续接）；非 0 ⇒ `d_to_u` 上抛 |

**`HostCtx` 的约定（runtime 的私有布局，IR 不知道）**：

```cpp
struct HostCtx {            // 唯一一份；不进 .ll
    lift::GuestState state; // 第一个字段：canonical guest 状态（U-ABI 的 %state 指这里）
    lift::X86 cpu;          // 宿主执行上下文；0..267 与 state 同布局（static_assert）
    // … counters / shim / seh / fault / services …
};
```

- `@u_host(%state)` 的判据是 **thread-local 的当前 `HostCtx*`**（`run()` 入口设置、收口清除）
  加上 `&ctx->state == %state` 的指针相等校验；`state` 放第一个字段只是为了日志/复制方便，
  **正确性不押在 `reinterpret_cast` / offset 0 上**。这是 U-ABI 没有 `%host` 参数的全部代价。
- D-ABI 的 `%host` 就是 `HostCtx*`；D 函数的边界真源是 **canonical `HostCtx.state`**
  （块入口提交），`%in` 的 byval 只是把 canonical 复制给 callee，**不另开每帧槽**。
- `@call_u` 负责把它的 `%state`（canonical 或 `@lift_dyn` 的 byval 副本）复制进 canonical，
  调用 U，再写回 `%state`；U 返回后 D 侧继续用返回的状态。这条路径只在 D 间接调用 U entry 时发生。

### 4.4 调用点 / 返回点（D-ABI，v3 固定形状）

- **host 进入 D 函数一律经 `@lift_enter`**（§3.7）：host 的 C++ 侧只认 `ptr %state` +
  280 B 返回，不直接按 byval 调 `fn`；`@lift_enter` 负责 `lookup_entry` + 按 kind 调 D/U。
- **每个 D 函数在入口取一次 canonical 状态指针**：`%state = call ptr @guest_state(%host)`
  （返回 `&HostCtx.state`；LTO 内联）。**没有每帧 `alloca`**：块入口把 live GPR+eflags+eip
  （以及本块用到的 x87/XMM）提交到 `%state`（类型化 GEP）；调用点直接以 `ptr byval(%GuestState) %state`
  传；返回后 `status==0` 时把 `%r.state` 写回 `%state`。canonical 的“当前值”= 最内层函数
  最近一个**块入口**提交的值（这正是 fault 要读的那一份）。
- **调用点**：
  ```llvm
  %r  = call %GuestRetFull @g_C(ptr %host, ptr %mem, i32 <resume>, ptr byval(%GuestState) %state)
  %ns = extractvalue %GuestRetFull %r, 0
  %st = extractvalue %GuestRetFull %r, 1
  %ok = icmp eq i32 %st, 0
  br i1 %ok, label %keep, label %propagate
  keep:
  store %GuestState %ns, ptr %state
  br label %bb_<resume>
  propagate:
  ret %GuestRetFull %r
  ```
  `status == 0` 时把 `%r.state` 写回 `%state`，继续本地 CFG；
  非 0 时直接 `ret %r` 上抛（状态在 `%r` 里，不读本地缓存）。
- **返回点**：`load i32 [mem + state.esp]` 与 `%ret_ea` 比较；相等 ⇒ 构造 `{state, 0, 0}`；
  不等 ⇒ `{state, BAIL|target, 0}`；`state.esp` 按 §3.4 的 pre/post。
- **不再有** `ret i32 <EA>` / `bb_exit_*` / trampoline 的 `ea = next`（P3 后）。
- **`%ea` 只在 U-ABI / dispatcher / BAIL 后**；D-ABI 的 `%ret_ea` 是返回令牌，不是“从哪开始执行”。

### 4.5 回调 / feeder / winmm / fault（M4 / M15）

- **guest 回调**（shim 调 guest）：桥在 guest 栈上压一个**桩页发号**的返回哨兵（⛔ 不写字面量，
  AGENTS §12.8-2），`%ret_ea` = 该哨兵；`call g_<fn>(%host, %mem, %ret_ea, ...)`；
  guest `ret` 匹配 ⇒ 桥返回 C++ 调用者；不匹配 ⇒ BAIL 上抛。
  **退役 `kContinuationEa` 时要同时改 5 个认它的站点**：`aot_run.cpp:186/225/772`、
  `aot_winmm.cpp:111/209`、`guest_call.cpp:56`（写哨兵）——扫描条件从“等于 `kContinuationEa`”
  改成“落在桩页且是发号哨兵”；`pumpSyntheticEas` 随回调桥删除。
- **feeder**：`runAotFeederGuest` 用同一个 D-ABI wrapper，`return_ea` 作为哨兵；
  入口 EA 必须是函数起点（P2 登记）。
- **winmm 第二上下文**：`AotWinmmRunner` 用同一个 wrapper；第二份上下文承载 guest 状态，
  不再通过旧 `LiftFn` 跑 IR。
- **fault 的物化（M15，v3 新增）**：
  - `GuestFaultSite.state` 在 `run()` 入口登记一次，指向 **canonical `HostCtx.state`**；每个 D 函数
    在**块入口**把本块 live 的 GPR+eflags+eip 提交到同一块 canonical（x87/XMM 只在用到的块提交）。
    这是**always-on** 的（不是 debug-only），成本 = 每块一组 store（最多 10 个 4 B store）；
    P1 量它的指令数，必要时用 `LIFT_FAULT_STATE=0` 做 A/B。
  - **release 的 side table** 只负责 `host_pc → guest_ea`（每函数一张紧凑表）；fault 时用
    `host_pc` 查出**精确的 fault EA**。
  - **`GuestFaultSite` 改成不依赖 `cpu`**：
    ```cpp
    struct GuestFaultSite {
        const GuestState* state = nullptr;   // canonical HostCtx.state（块入口提交的影子）
        const uint32_t* block_ea = nullptr;  // 当前派发块（诊断）
        uint32_t stub_page = 0, stub_span = 0;
    };
    ```
    删除 `X86* cpu` / `const LiftRegs* regs` / `bool regs_aliased_cpu`。
  - `printGuestFaultSite` 从 `state` 打印 8 GPR + eflags + eip，从 side table 打印精确 EA；
    **显式偏差**：块内发生 fault 时，寄存器是**块入口**的值，不是 fault 指令处的值；EA 是精确的。
    fault 在 **shim 内部**时，canonical 是**进入 shim 前**的值（shim 的现场由 shim 自己的错误面负责），
    EA 仍精确。要精确寄存器就开 `LIFT_FAULT_STATE=exact`（在每条可能 fault 的指令前提交；诊断档）。
  - 同步 guest 故障（`#DE` / SSE 对齐）不走 `@guest_fault`，走 §6.4 的 `@guest_exception`；
    `@guest_fault(ptr %host, i32 %ea, i32 %access, ptr %state)` 是 **runtime-only** 的签名
    （`GuestMemory` 的 fault hook 调；IR 不 declare 它）。
  - `_Exit(3)` 保留为 guest fault 的退出码；有 E5 handler ⇒ SEH，否则打印 + 退出。

### 4.6 `musttail` / host 栈（用户裁决 #4）

- 同签名 D-ABI 的尾调用用 `musttail`；U-ABI 与 D-ABI 签名不同，不能互 `musttail`。
- `musttail` 只是实现选择；LLVM 拒绝时退回 `tail` 并记录，**不设** host 栈深度守卫。
- 不把 guest esp 映射成 host rsp：guest 栈是 guest 可见内存。
- 间接 `jmp` 的尾调用见 §4.2（内联 `switch` + `musttail`，不进 `@lift_dyn`），避免每个动态 jmp 多一帧。

## 5. entry 表

### 5.1 可复算式（M18 / M19）

```text
5,496 = 3,813 `proc near` + 1,683 `COLLAPSED FUNCTION`      ; IDA 函数起点；0 重复 / 0 交集
      = 5,397（当前 root ∩ IDA 起点：3,778 proc + 1,619 collapsed）+ 99（35 proc + 64 collapsed）
+   2 = host hooks：0x4BAA33（skip-logo）、0x4BA718（recovery）   ; 迁移期 U-checkpoint
+   2 = SEH roots：0x513B90（handler chunk）、0x41389A（catch landing pad）
= 5,500  承诺表（D-ABI 函数入口 + U-ABI hook/SEH 入口）
+   6 = SEH U-ABI 内部 entry：0x513BA4 / 0x513BAE / 0x4138A1 / 0x4138A8 / 0x4138C8 / 0x4138E0
= 5,506  物理表项（P3 gate；不含迁移期临时行）
+   1 = 迁移期临时行 0x4BB412（plugin opcode init；P3 先 inline，再删）
= 5,507  迁移期物理表项（P2/P3 之间；§5.5 / §7）
```

- **5,496 没有“3 条重复”**：复算见 §11；`3,813` 个 `proc near` 的 EA 全唯一，`1,683` 个 collapsed
  也全唯一，两个集合交集 0。05 §1 的“3,810 个唯一 EA”只是**不含 3 个 `poly:` 小函数**的口径，
  不是重复。⛔ 不要按“重复”去删 3 行 —— 那会丢 3 个真实函数。
- **5,500 是表项数**（`lift_table.inc` 一行一项），不是源码行数。
- **2 个 host hook 不是函数起点**：它们是 call resume / 块；在目标形状里可以改成 block 内 inline
  `@lift_host_hook`（§5.5），那时物理表落到 **5,504**；v3 的 P3 gate 仍按任务口径记 **5,506**
  （hook 保留为 U-checkpoint）。两种收口都合法，但交付必须报**实际值**并写明选的是哪种。
- **289 个 `j_*` 导入桩 + 3 个 `poly:` 真实小函数 + 1 个 `memcpy` intrinsic** 都在 5,496 里；
  1,619 collapsed 里 `j_*` 是 **286**；`289` 与 `286` **不是**“289 = 286 + 3”。

### 5.2 SEH 的 3 + 5 内部 entry 逐项处置（B6 / B10）

| EA | 当前是什么 | 进入方式 | 处置（v3） | 证据 |
|---|---|---|---|---|
| `0x513B90` | `SEH_412290` handler chunk；`jmp ___CxxFrameHandler3` 收尾 | `seh.cpp` 设 `eip`（`SehStep::CallHandler`） | **保留为 SEH 根**（U-ABI）；**不返回** | 06 §3.1；`seh.cpp:410-434`；`lift_table.inc` |
| `0x513BA4` | `0x513B9F: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（保留，+1）**；P4 若证 `ret i32` 不指向它且 call 已本地化 ⇒ 可删 | 05 §5.2 |
| `0x513BAE` | `0x513BA9: call` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x41389A` | catch 续延 / landing pad；`push 0; call _set_se_translator; …` | `SehStep::Transfer` 设 `eip`（`RtlUnwind` 后） | **保留为 SEH 根**（U-ABI） | 06 §3.2；`seh.cpp:398/470/545` |
| `0x4138A1` | `0x41389C: call _set_se_translator` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（+1）** | 05 §5.2 |
| `0x4138A8` | `0x4138A3: call _set_new_handler` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x4138C8` | `0x4138C8: jz` 目标（catch 续延内部） | 同分量 `jz` | **U-ABI 内部 entry（+1）**；若证无 `ret i32` 指向 ⇒ 并回 block、删 case | 07 B6 |
| `0x4138E0` | `0x4138DB: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | 同上（+1） | 05 §5.2 |

**结论**：2 个根 + 6 个 U-ABI 内部 entry = 8 个 entry；物理表 5,506。
用户裁决 #3 的“只保留 E5 的 2 个 EA”指**特殊入口**只有 2 个；这 6 个是这两个分量内部的 call resume / jz case，
**不是新增特殊入口**。它们能留的前提是 **SEH 分量保持 coroutine 形状**（`ret i32` 回 trampoline）——
这是 v3 对 SEH 冷路径的唯一妥协；D 函数与 U-hook 都不这样。
P4 若证明某个 call 已本地化且没有 `ret i32 <EA>` 指向，可按“证明死项”删，物理表回落到 5,500 —— **v3 不要求**这个回落。

### 5.3 4,570 个 dynamic-only root 分类（v2 原样保留）

口径：`entry-census.json` 的 `root_neither`（从未作为任何宿主 call 的实参、也未出现在
`ret i32 <const>` 里，只能经 `lift_dyn` / 动态返回进入）。分类由 `classify_dynroots.mjs` 复算：

| bucket | 计数 | 是否已在 5,500 | 处置 |
|---|---:|---|---|
| `function-start:proc` | **1,554** | 是（在 5,496） | 保留；正常函数入口 |
| `function-start:collapsed` | **224** | 是（在 5,496） | 保留；正常函数入口 |
| `jumptable-case` | **427** | 否 | **P0 devirt** 并回 owner 函数；devirt 后不再是 entry |
| `addr-taken:push(SEH)` | **470** | 仅 `0x513B90`（1 个） | 1 个是 E5 根（保留）；其余 **469 个不承诺**，进入即响亮停 |
| `addr-taken:mov` | **77** | 仅 `0x41389A`（1 个） | 1 个是 E5 catch 根（保留）；其余 **76 个**是 EH 续延，不承诺 |
| `addr-taken:data` | **1,627** | 否 | 地址被 `.data` 取过的中段/回调候选；**P3 逐个审计**：函数起点/正常回调 ⇒ 补入 5,496；否则不承诺 |
| `addr-taken:text-dd` | **115** | 否 | 同上 |
| `call-resume` | **35** | 否 | P3 host call/ret 后删 |
| `no-static-evidence` | **41** | 否 | P3 审计；无证据 ⇒ 不承诺 |

**合计 4,570**：1,778 个是函数起点（已在 5,496），2 个是 E5 根（已在 5,500），**2,790 个不承诺**：

```text
2,790 = 427 + 469 + 76 + 1,627 + 115 + 35 + 41
```

> “不承诺”= 进入即 `entry_miss` 响亮停，不是静默丢。
> P3 的判据不是“把这 2,790 全删掉”，而是“每一个都有 disposition（devirt / SEH / 证明死 / 补入 / 响亮停）”。
> 1,627 + 115 必须抽样/证明不是正常回调；发现正常回调 ⇒ 按函数起点补入 5,496。

### 5.4 61 个非根常量目标分类（v2 原样保留）

`entry-census.json` 给 **31**（`nonroot_in_ret_const`）；按 i32 字面量再算 **30**（`argliteral`）；
两者不重叠 ⇒ **61**：

| 类别 | 计数 | 明细 | 处置 |
|---|---:|---|---|
| `retconst` | **31** | 24 个 `call-resume` + 7 个 `no-static-evidence` | 含 `0x4BAA33`（skip-logo hook）+ `0x4138C8`（SEH jz）；其余逐个 disposition |
| `argliteral` | **30** | 19 个 `call-resume` + 11 个 `no-static-evidence` | 多数是 EH/catch 的 `tail call`/跳转目标；P4 分流 |
| 合计 | **61** | 43 个与某条 `call` 相邻（多数是 **noreturn** 调用）+ 18 个无静态证据 | 不允许在 P3 缩表里静默丢掉 |

### 5.5 外部入口 inventory（M11 / M19）

| 类别 | 代表 EA / 来源 | 在 5,496 里？ | 发现面 | 验证方式 |
|---|---|---|---|---|
| PE entry | `0x4EDBDE`（`start`，collapsed） | 是 | `closure.txt` `pe-entry` | boot；`lift_pin.h` |
| CRT 初始化表 | 函数起点（地址在 `.data`） | 是（预期；P2 验证） | D17 `data_dd` | boot；`_initterm` shim |
| guest 线程（`CreateThread`） | shim 参数给的入口 EA | 待 P2 验证 | `CreateThread` shim | P2 线程路由；未证实 |
| 窗口过程（WndProc） | `0x4B92F0`（`proc near`） | 是 | 注册参数 / `.data` | WM_KEYDOWN 路由（E1） |
| 计时器 / 窗口钩子回调 | 函数起点 | 是（预期；P2 验证） | shim 参数 / `.data` | P2 回调桥 |
| COM / DS vtable thunk | 桩页 `0x7FFE1000..0x7FFE9000` | **否**（0 行） | `ShimRegistry` | P2 ladder；COM 路由 |
| 脚本 VM 派发点 | `0x411A6F` / `0x41284A` / `0x41346B`（`call` 本身） | **否** | `aot_hook_ea.h` | 注入 `@lift_instr_hook` |
| 插件 opcode 安装点 | `0x4BB412`（interior 表行） | 否（不是函数起点） | `mustDispatchAt` / plugin | **迁移期 +1 临时行**；P3 inline 后删（§7） |
| host hooks | `0x4BAA33` / `0x4BA718` | **否**（+2，U-ABI checkpoint） | `aot_hook_ea.h` | boot + `--skip-logo` + recovery |
| shim 桩页 | `0x7FFE1000..0x7FFE9000` | **否**（0 行） | `ShimRegistry` | 任一 Win32 调用 |
| 回调续延 | 桩页发号（旧 `0x7FFEF008` 退役） | **否** | `guest_call.h` | EnumSystemLocalesA 路由（E4） |
| 音频 feeder | 引擎给的 `entry_ea`（函数起点） | 是（预期；P2 登记） | `aot_feeder.cpp` | 音频 fill 路由 |
| winmm 第二上下文 | 同上（第二上下文） | 是（预期；P2 登记） | `AotWinmmRunner` | winmm 路由 |
| SEH 根 | `0x513B90` / `0x41389A` | **否**（+2） | `seh.cpp` | Quit 路由（E5） |
| 进程退出 | `ExitProcess` shim | — | shim | Quit / exit |

> 每一类都要在 P2/P3 的 gate 里有**最小复现**；没有复现的类别标“未证实”，⛔ 不能写成“已覆盖”。
> **迁移期临时行**：`0x4BB412`（plugin opcode init）当前是 interior 表行；在 P2/P3 把它改成
> inline `@plugin_opcode_init` 之前，**物理表 = 5,506 + 1 = 5,507**（§5.1）。
> P3 的 gate 顺序固定：**先 inline 并删掉这一行，再验 5,506**；不允许“保留着临时行报 5,506”。

### 5.6 保留 / 退役清单（B10）

**必须保留**：

- 函数入口 EA→func（5,496）· **2 个 host hooks（迁移期 U-checkpoint）** · **2 个 SEH 根** · **6 个 SEH U-ABI 内部 entry**；
- **`kSehDispatchEa = 0x7FFEF010`**（shim `RaiseException` / `RtlUnwind` 把 `cpu.eip` 设成它，
  `aot_run.cpp:217` / `aot_winmm.cpp:105` 的 `pumpSeh` 认领）· **`kSehHandlerReturnEa = 0x7FFEF014`**
  （合成 handler 帧的返回地址；`seh.cpp:423` 写、`:461` 认）；
- shim thunk（289 个 poly 桩 + 桩页发号）· 跳表识别（D21/D26）· 未对齐 imm32 扫描（D15/D17/D26）·
  响亮停机 · fault/SEH 边界 · 插件/钩子显式点。

**可退役**：任意 EA resume · 24,245 个 call resume entry · 1,013 个“root = 返回点” ·
~598 个跳表 case root（devirt 后）· ~2,300 个 SEH/EH 中段（只留 E5 的 2 个 + 6 个内部）·
898 个无证据中段（并入函数/证明死）· `%ea`（normal call）· 多入口 `switch`（D-ABI）·
**合成 `kContinuationEa`**（回调桥改桩页哨兵；必须同步改 §4.5 的 5 个站点）·
`bb_exit_*` · `LiftRegs` 作为产品 ABI · `lift_tick` 在语义 IR 里（改成 `@lift_tick(host, n)`）·
每块 `%st` 物化 · **`kSehDispatchEa` 不在本列表**（v2 §5.6 把它列入可退役是错误的，v3 修正）。

### 5.7 U-ABI / D-ABI 两档与迁移顺序（B8 / B9）

```llvm
; D-ABI（正常 guest 函数）
%GuestRetFull @g_<F>(ptr %host, ptr %mem, i32 %ret_ea, ptr byval(%GuestState) %in)

; U-ABI（SEH 分量 / host hook）
i32 @u_<F>(ptr %state, ptr %mem, i32 %ea)

; 表项带 kind
%LiftEntry = type { i32, ptr }            ; { kind, fn }；kind: 0 = D-ABI, 1 = U-ABI, -1 = miss
```

- `lookup_entry` 返回 `LiftEntry`；**只有 `@lift_dyn` / `@lift_dyn_u` 两个生成的 adapter 可以 `switch kind`**；
  ⛔ 不在每个站点把 `ptr` 强转成另一种签名。
- **目标形状 = 4 个 U 函数 / 10 个 entry**：2 个 U-hook（单入口、内部 call 本地续接；迁移期从当前
  混合分量切出来）+ 2 个 U-seh 分量（`41389A` 5 个 entry、`513B90` 3 个 entry；保留 coroutine 形状）。
  当前这 4 个 owner 是**混合分量**（`4BA6B0` 17 / `4BA890` 143 / `41389A` 5 / `513B90` 3 = **168** 个 entry）：
  P0/P3 的函数边界恢复必须把它们切成“D 函数 + 上述 4 个 U 函数”，否则物理表远不止 5,506。
- **迁移顺序**：
  - **P1**：1 个热函数 + 1 个冷函数走 D-ABI 原型（v0）；U-ABI 原型只做签名 / adapter 的单测；
  - **P2**：1 个热函数走 D-ABI 全链路（host call/ret + ladder + 回调/feeder/winmm + fault）；
    U-hook 先用“混合分量 + hook 单入口”的临时形状；SEH 仍走旧路径；
  - **P3**：批量切 D-ABI；切分 4 个混合分量；删 24,245 resume；先删 `0x4BB412` 行再验 5,506；
  - **P4**：SEH 分量保持 U-ABI；`status=3` 路径 + Quit；
  - **P6**：`%cpu` / 3 个宿主偏移全 0；两目标 `.ll` diff + `%GuestState` size/align。
- `%ea` 只出现在 U-ABI / dispatcher / BAIL 后；D-ABI 的 `%ret_ea` 是返回令牌，不是入口 EA。

### 5.8 `LiftRegs` / `liftRegsView` 的去向

- `LiftRegs`（36 B：8 GPR + eflags）**不再是产品 ABI**；只保留为测试/边界 DTO。
- `liftRegsToCpu` / `liftCpuToRegs` 只用于测试夹具与 shim 适配；正常 guest 函数用 `%GuestState`。
- `liftRegsView` 只作边界视图；fault/SEH 在 P2/P4 改成 `%GuestState`（§4.5 / §6）。
- **`LiftFn`（`i32(*)(void*, uint8_t*, uint32_t)`）不是产品入口**：它只作为迁移期 U-ABI 的
  **runtime 内部适配类型**（`@call_u` 的函数指针），不再出现在 `.ll` 的 D-ABI 路径里。

## 6. SEH / guest 异常（B6 / B10 / M16 / M17）

### 6.1 保留 `seh.cpp` 状态机，不用 LLVM landingpad

- 现有 `src/core/seh.cpp` 的 `dispatchHandler` 直接写 `cpu.eip = handler` 并铺合成 handler 帧
  （返回地址 = `kSehHandlerReturnEa`）；`aot_run.cpp` 的 `pumpSeh` 在**块边界**推进状态机。
  v3 **保留**这条路径；**不引入** `landingpad` / `invoke` / `catch ptr @GuestException`。
- **两种进入 SEH 的方式，同一个状态机**：
  1. **shim 交接**：`RaiseException` / `RtlUnwind` 的 shim 把 `cpu.eip = kSehDispatchEa`（`take_control`），
     `pumpSeh` 在块边界认领（`aot_run.cpp:217` / `aot_winmm.cpp:105`）。**`kSehDispatchEa` 必须保留**。
  2. **lifted 故障**：`@guest_exception` / `@guest_exit_u` 返回 `status=3` / `kLiftSeh`，宿主同步 state 后
     直接 `pumpSeh`（`seh_.busy()` 已是块边界的判据，`aot_run.cpp:208`），**不需要**伪造 `eip`。
- 旧设计“landingpad + 2 个固定入口”与“保留 `seh.cpp`”互斥；v3 明确选后者。
- SEH 是**冷路径**：全量状态物化只发生在 handler/catch 入口与故障出口，不计入热路径。

### 6.2 两个根 + 六个内部 entry

- 根：`0x513B90`（handler chunk）、`0x41389A`（catch 续延）——U-ABI，表项 +2。
- 内部：`0x513BA4` / `0x513BAE` / `0x4138A1` / `0x4138A8` / `0x4138C8` / `0x4138E0`——U-ABI，表项 +6。
- 其余 469 个 `push offset SEH_*` chunk **不进表**；异常链若找到它们 ⇒ `lookup_entry` miss ⇒
  `UnhandledException` 响亮停（不是静默）。

### 6.3 `0x513B90` 不返回；`seh_bad_return` 的窄判据（M17）

- `.lst`：`0x513B90` 以 `jmp ___CxxFrameHandler3` 收尾；它**没有正常 `ret` 出口**。
- `___CxxFrameHandler3` 是 **guest 代码**（`0x4E7094`，`COLLAPSED FUNCTION`），它最终可能：
  1. 走 `RtlUnwind`（shim）⇒ `kSehDispatchEa` ⇒ `Seh::step` 的 `Transfer`；或
  2. `ret` 到合成帧的 `kSehHandlerReturnEa` ⇒ `Seh::step` 读 EAX disposition。
  两条都是**正常投递**，不是“意外返回”。
- **`seh_bad_return` 的判据（写死）**：仅当 `Seh::awaitingHandler()` 为真，且 U 分量返回的 EA
  **既不是 `kSehHandlerReturnEa` 也不是 `kSehDispatchEa`** 时，才响亮停。
  ⇒ 正常的“handler `ret` 到合成返回点”**不会**触发；v2 的“任何 `ret i32` 都判红”是错的。
- `0x513B90` 自己永远不返回（它是 `jmp` 出去的），所以它的 entry 不会产生“意外返回”；
  可能的意外返回来自它调用的 handler 链 —— 由上面的窄判据兜住。
- P4 用 `LIFT_SEH_TRACE=1` 跑 Quit/ESC/关窗，确认 `___CxxFrameHandler3` 走的是 1 还是 2；
  读数之前，本判据是设计规则（不会误伤正常路径）。

### 6.4 `status=3` 的产生者（M16）

**D-ABI（有 `%host`）**：

```llvm
; fault 站点（kind 5/6/7/8）：
%full = call %GuestRetFull @guest_exception(ptr %host, ptr %mem, i32 %ea,
                                            i32 %kind, ptr byval(%GuestState) %state)
ret %GuestRetFull %full
```

`@guest_exception` 的 runtime 实现（**唯一**路径，`@seh_probe` 是它的内部步骤，不是 IR 里另一条调用）：

1. 把 `%state` 同步进 `HostCtx.cpu`（268 B）；
2. **`@seh_probe`**：沿 `%mem + fs_base` 读 `fs:[0]` 链，判“是否有 E5 的两个根可达”：
   - 命中 ⇒ `Seh::beginRaise(cpu, mem, code, flags, 0, 0, state.esp, %ea)`，
     用 Windows 的硬件异常码（`#DE` = `STATUS_INTEGER_DIVIDE_BY_ZERO` 0xC0000094；
     SSE 对齐 = `STATUS_DATATYPE_MISALIGNMENT` 0x80000002；nargs=0、flags=0），
     然后返回 `{state(读回), 3, %ea}`；
   - 不命中 ⇒ 写 `UnhandledException`（`running=false` / `stop_why`），返回 `{state, 1, %ea}`。
3. IR 只负责把 `%full` `ret` 出去；**status 是 helper 写的，不是“先调 probe 再猜”**。

**U-ABI（没有 `%host`）**：

```llvm
; U 分量的 fault / stop 站点：
%u = call i32 @guest_exit_u(ptr %state, ptr %mem, i32 %ea, i32 %kind)
ret i32 %u
```

- `@guest_exit_u` 的内部逻辑与 `@guest_exception` **同一份**（`u_host(state)` 拿 host → 同步 →
  `@seh_probe` → `Seh::beginRaise` 或置停），返回：
  - `kLiftSeh = 0xFFFFFFFD`（命中 E5，已 `beginRaise`）；
  - `kLiftHalt = 0xFFFFFFFE`（未处理 / 非 SEH 停机）。
- 宿主 adapter 看到 `kLiftSeh` ⇒ 把 state 同步到 `X86`，`pumpSeh`；看到 `kLiftHalt` ⇒ 收口。
- **非 SEH 的停机**（`hlt/int3/int/Other/Invalid/Atomic`）走 `@lift_stop_d(host, state, ea, kind)`
  （置 `running=false` / `stop_why`），D 侧随后返回 `{state, 1, ea}`；U 侧走 `@guest_exit_u`（返回 `kLiftHalt`）。
  `lift_stop` 本身仍是 runtime 的 C++ 实现，**但不再出现在 `.ll` 的 declare 里**（v2 的 `void` 返回不再被 IR 直接调用）。

### 6.5 Quit 具体 route（v2 保留）

- Route：boot 到 **TITLE** → 点 **Quit**（或 ESC / 关窗，三条都测）→
  `__CxxThrowException(Command_Exit_Exception)` → `RaiseException` → `seh.cpp` 沿 `fs:[0]` →
  `0x513B90` → `___CxxFrameHandler3` → `RtlUnwind` → `0x41389A` → 退出。
- 期望读数：`exit 0`；`frames` 与基线逐位相同；`stop @` 无；`table misses = 0`；
  `seh_enter ≥ 1`、`seh_unhandled = 0`。P4 的 gate；**P2 不能拿 Quit 当 ABI 证据**。

## 7. 阶段（P0–P6）

| 阶段 | 内容 | 判据 | 依赖 |
|---|---|---|---|
| **P0** | **函数边界恢复（至少含跳表 owner）+ 跳表 devirt**：56 张表 / 601 case / 598 root 降成 owner 分量内 `switch` / 比较链；99 个 IDA 起点、898 无证据、4,570/61 分类入账 | 不再 `jmp [table]` → `lift_dyn` miss；E1/E2 路由不回归；语义指纹不变 | — |
| **P1** | **ABI v0 原型 + 布局锁 + byval 测量**：`%GuestState` 272 B 的 C 镜像两目标 `_Static_assert`；3–5 个函数用 `%GuestRetFull`；`%host` 非空；x87/seg 走类型化 GEP / helper；`%cpu` GEP 在原型 IR 为 0；byval vs v0b 的 objdump 读数 | 布局 probe 绿；原型能跑；byval ≤ 1.5× 当前 `%st` ⇒ 留 v0，否则切 v0b；语义指纹不变 | P0 |
| **P2** | **host call/ret + ladder + 回调/feeder/winmm + fault 影子**：D-ABI 直接 call；间接走 `lookup_entry` + `@lift_dyn`；回调桥改 C++ 栈 + 桩页哨兵；feeder/winmm 同一 wrapper；`GuestFaultSite` 改 `%state` + side table | `host_call`/`host_ret` 计数出现；`lift_dyn_miss=0`；EnumSystemLocalesA / WndProc / 音频 fill 不回归；fault 报告有 EA + 块入口寄存器；语义指纹不变 | P1 |
| **P3** | **entry 缩表 + S7 gate 退役 + 4 个混合分量切分**：5,500 承诺 + 6 U-ABI = 5,506；删 24,245 resume / 1,013 root resume / 跳表 root；删 callee 侧 `structuredRoot`；**先 inline `0x4BB412` 并删行**，再验 5,506；切出 2 个 U-hook + 2 个 U-seh | 表 **5,506**（迁移期含临时行时 5,507）；`%ea`/switch 下降；`structuredRoot` 不再是 callee 判据；`entry_miss=0`；语义指纹不变 | P0 / P2 |
| **P4** | **SEH / guest 异常 + Quit route**：保留 `seh.cpp`；2 根 + 6 内部；1,186 路由（`@guest_exception` / `@guest_exit_u`）；`0x513B90` 不返回；`seh_bad_return` 窄判据；Quit/ESC/关窗 | Quit route `exit 0` / frames / `stop@` 无 / `table misses=0`；`seh_unhandled=0`；合成 `#DE` 路由正确 | P1（U-ABI 未变） |
| **P5** | **shim typed ABI（推迟）**：只做热 shim 的 typed thunk；`timeGetTime` / `PeekMessageA` 快路径保留 | 热 shim `%st` 静态站点清零；语义不变 | P3 |
| **P6** | **`%cpu` / 宿主偏移审计**：`%cpu` GEP = 0；`616/1664/1696` 在 `.ll` = 0；`%GuestState` size/align 两目标一致；win32/mac `.ll` diff | 三条 gate 全 0；布局 probe 绿；语义指纹 | P1 / P3 |

**v1 的 P1“entry 表缩到 5,399（不动 ABI）”已删除**：只要 `LiftFn` 还返回“下一个 EA”，
任何可能在 `next` 里的 EA 都必须是表行；缩表必须在 host call/ret 之后，放在 **P3**。

**P0 不是“只做跳表”**：跳表 case 当前是独立 root，`partitionComponents` 按 root 切分量；
要发“函数内 `switch`”，必须先把 case block 并回 owner 分量（或 clone）——这就是函数边界恢复。

**P3 的“全量 host call/ret” = 删掉 `structuredRoot` gate**：当前 `emitCall` 的 callee 侧仍是
`structuredRoot(owner)`（`lift_gen_emit.cpp:4858-4860`；`HOST_CALL_NONSTRUCT=ON` 只放宽 caller 侧），
`structurable ≈ 9,533` / 10,979 ⇒ 1,446 个非结构化函数仍会 `ret i32`。P3 必须让它们走
`%GuestRetFull` + BAIL/状态回退（D7 的具体形状在 P3 实现时定，见 §12）。

**P0/P1 前必须先解决的 4 件事（D1 / D11 / D12 / D13）**：

| # | 项 | v3 的解决位置 | 状态 |
|---|---|---|---|
| D1 | byval / `%GuestState` 的实际读数、v0 用 byval 还是 `(ptr,ptr)` | §3.1 / §3.6（v0b 签名已定） | **设计层已解决**；P1 实测决策 |
| D11 | `@seh_probe` / `lift_stop`→`status=3` 的协议 | §6.4（`@guest_exception` / `@guest_exit_u`） | **已解决**；P4 实现 |
| D12 | U/D-ABI 的 adapter / `lift_dyn` 签名 | §3.2 / §4.2 / §4.3 / §5.7 | **已解决** |
| D13 | `%GuestState` 的 size/align / `%GuestFPU` 10 B vs double | §3.1 / §3.5 | **已解决** |

## 8. 验收

### 8.1 语义指纹（唯一语义门）

按 AGENTS §12.6：**`exit` + `frames` + `stop @ <EA>` + arena 三元组 + `table misses` 逐位相同**。
`insns` 有 ~0.2% 墙钟抖动，**不作判据**；逐帧整帧 hash 已删（2026-12-10），不要重新引入。

### 8.2 静态计数（IR / 表）

| 计数 | 口径（目标） | 用途 |
|---|---|---|
| `lift_table.inc` 行数 / `lookup_entry` 表项 | **5,506**（P3 gate；迁移期含临时行 5,507） | P3 |
| `define @g_*` / `define @u_*` / `switch i32 %ea` | 5,496 个 D 函数 / 4 个 U 函数（10 个 U entry） | P3 |
| `getelementptr i8, ptr %cpu, i64 *` | **0** | P1/P6 |
| `.ll` 里的 `1664` / `616` / `1696` | **0**（只许在 helper 的 C++ 实现里） | P1/P6 |
| `getelementptr i8, ptr %state, i64 <N>` | **0**（只许类型化 GEP / helper） | P1/P6 |
| `@lift_stop(` 的 declare | **0**（改 `@lift_stop_d` / `@guest_exit_u`） | P2 |
| `call @lift_cc_*` / `tail call` / `call @lift_dyn` | 随 P3 下降；D-ABI 不以 `i32` 为返回 | P2/P3 |
| `ret i32` / `ret %GuestRetFull` | 目标 `ret i32` 只在 4 个 U 函数（10 个 entry）里 | P2/P3 |
| `%st` store/load；真边界 store | 178,501 / 142,948；3,580（热 3,566）→ 随 v1 下降 | P5 / 回归 |
| `%GuestState` size / align | **272 / 8**（两目标一致） | P1/P6 |

### 8.3 动态计数器（显式、opt-in、默认零成本）

在 `DispatchStats` / `HostContext` 增加只读计数器；默认关闭，打开时停机打一行：

| 计数器 | 含义 | 用于 |
|---|---|---|
| `host_call` / `host_ret` | 实际执行的 D-ABI host call / 令牌命中 | P2/P3 |
| `bail` | 令牌失配 / BAIL | P2/P3 |
| `lift_dyn_miss` | 间接目标不在 shim/entry 表 ⇒ 响亮停 | P0/P2 |
| `entry_miss` | `lookup_entry` miss（含 BAIL target） | P3 |
| `u_entry` / `u_bridge` | U 入口调用 / D↔U 桥次数 | P4 |
| `fault_state` | `LIFT_FAULT_STATE` 下提交 / 读取次数 | P2 |
| `hot_st` | shim/rep/hook/stop 边界的 `%st` store 次数 | P5 |
| `seh_enter` / `seh_unhandled` | SEH 进入 / 未处理 | P4 |
| `shim_miss` | 桩页内但注册表没有 | P2 |

> 计数器是**观察**，不是“断言当前取值”的 test；读数进文档，不进 test（AGENTS §10 / §12.6）。

### 8.4 性能口径（`boundary ns` 只作归因）

- **`boundary ns/回合` 只作归因，不作判据**（AGENTS §12.5）。
- 效率判据优先用**静态计数**（`llvm-objdump -d` 的指令行数）；`.ll` 行数不是效率指标。
- profile 的键是 **guest EA / `ir_block_id`**（用户裁决 #1）；host PGO/BOLT 只作单端调优。
- v0 的 byval / `%GuestRetFull` 成本必须用 P1 的 objdump 读数说话；⛔ 不写“可被标量化”。

### 8.5 Quit gate

- 只在 **P4** 收口；route 见 §6.5。
- P2 的 Quit smoke 只证明“旧路径没回归”，**不能**证明 P2 的 D-ABI / SEH。
- P4 必须同时测 **Quit / ESC / 关窗** 三条；任何一条 `exit != 0` 或 `stop@` 出现 ⇒ 红。

### 8.6 每阶段 gate 一览

| 阶段 | 语义门 | 静态门 | 动态门 |
|---|---|---|---|
| P0 | E1/E2 route 指纹 | 56 表/601 case devirt；无 `jmp [table]` 落到 `lift_dyn` | `lift_dyn_miss=0`（E1/E2） |
| P1 | 原型 route 指纹 | 布局 probe（272/8，两目标）；byval/v0b 读数；`%cpu`=0（原型） | — |
| P2 | boot + SAVE 指纹 | `@lift_dyn` / `lookup_entry` / `@lift_stop_d` 签名齐；`1664/616/1696`=0 | `host_call`/`host_ret`/`lift_dyn_miss`/`shim_miss`/`fault_state` |
| P3 | boot + SAVE + Quit（旧路径）指纹 | 5,506（临时行先删）；resume/switch 下降；`structuredRoot` 删除；4 个混合分量切分 | `entry_miss=0` |
| P4 | Quit/ESC/关窗指纹 | 2 根 + 6 内部；`@guest_exception`/`@guest_exit_u`；`seh_bad_return` 窄判据 | `seh_enter`/`seh_unhandled`/`u_entry`/`u_bridge` |
| P5 | shim route 指纹 | 热 shim `%st` 为 0 | `hot_st` |
| P6 | 同 P3 | `%cpu`=0；`616/1664/1696`=0；`%state` 字节常量=0；两目标 `.ll` diff + 布局 | — |

## 9. 风险 / 前置（接受，逐条写“为什么 / 何时验证 / 失败症状”）

| # | 风险 | 为什么接受 | 何时验证 | 失败症状 |
|---:|---|---|---|---|
| R1 | **byval 272 B 的搬运成本**（M13） | v0 用完整状态换正确性；byval 只作基线，v1 才上热路径 | P1（objdump 读数） | 每次 call 的 store/load 远高于 1.36 store/call（预计 ~50–100×）⇒ 切 v0b |
| R2 | **x87/seg 的 target-dependent**（B5） | 当前 IR 直接 GEP `%cpu` + `kStringAbiSkew`；v3 用 `%GuestState` + helper | P1 原型 / P6 审计 | 同一份 `.ll` 在另一后端编译失败/偏移错；`%host` null 解引用；x87 读写错槽 |
| R3 | **host hook / 99 / SEH entry 缺口**（B2） | 5,500 是承诺表；2,790 不承诺的进入即响亮停 | P0 补 99；P2/P3 hook；P4 SEH | skip-logo 静默失效；boot 停 `0x4BAA33`/`0x4BA718`；Quit 停 `0x513B90` |
| R4 | **P1 顺序 / 缩表不可提前**（B3） | 不改 ABI 就删 resume ⇒ 合法返回点 miss | P3 | `guest ret` 弹到 resume 时 `entry_miss` |
| R5 | **shim 间接目标**（B4） | poly 桩的 `jmp [IAT]` 槽是桩页 EA，靠 ladder 分流 | P2 | 一启动就停（每个 Win32 调用都 miss） |
| R6 | **fault 影子成本 / 陈旧**（M15） | 块入口提交是诊断面，不是语义；块内寄存器是块入口值 | P2 | fault 报告显示块入口寄存器（EA 仍精确）；`LIFT_FAULT_STATE=exact` 可否 |
| R7 | **S7 `structuredRoot` gate**（M3） | 只放宽 caller 侧时，1,446 个非结构化 callee 仍 `ret i32` | P3 | 表缩不到 5,506；1,446 个函数继续派发 |
| R8 | **回调 / feeder / winmm 仍绑旧 `LiftFn`**（M4） | P2 统一 wrapper；真实重入/第二上下文 | P2 | 回调不返回 / 音频 fill 停 / winmm 第二上下文崩 |
| R9 | **4,570 / 61 的未知项**（M6） | 2,790 不承诺；1,627+115 可能含正常回调 | P0/P3 | 玩家路径进入未承诺 EA ⇒ `entry_miss` |
| R10 | **1,186 异常 vs 只有 2 个 handler**（M9） | 只有 E5 有崩溃史；其余 handler 不在表里 | P4 | `#DE`/对齐路径 `UnhandledException`；高频则登记缺陷单 |
| R11 | **tail / host 栈**（用户裁决 #4） | 不设守卫；`musttail` 只作实现选择；间接 jmp 走内联 switch 避免多帧 | 里程碑抽检（可选） | 深递归宿主栈溢出；按缺陷处理 |
| R12 | **x87 精度**（M20，既有） | 8 B double 槽 + 10 B 内存格式转换；偏差见 `fpu_bridge.h` §3 | P1/P6 | 浮点结果偏离；必须在文档写成显式裁决（本文件 §3.5） |
| R13 | **U/D-ABI 并存**（M7） | SEH 冷路径保留 U-ABI；迁移期需要 kind 标签 | P2/P3 | 调用点按错签名调用；栈错位/崩溃 |
| R14 | **shim typed ABI 推迟**（用户裁决 #5） | `timeGetTime`/`PeekMessageA` 快路径已存在 | P5 | 热 shim `%st` 未清零（不是正确性） |
| R15 | **4 个混合分量的 168 个 entry**（B8/M18） | 目标只留 10 个 U entry；其余是 IDA 起点（进 5,496）或 resume（P3 删） | P0/P3 | P3 表项远大于 5,506；U entry 与 D 函数重复 |
| R16 | **`u_host(state)` 的 canonical 约定**（B8） | U-ABI 没有 `%host`；用 thread-local 当前 `HostCtx*` + `&ctx->state == state` 校验 | P2/P4 | 对 D 帧 byval 副本调 `u_host` ⇒ 指针校验失败（响亮停）；单测钉住 |
| R17 | **`%GuestState` 与 `X86` 前缀漂移**（M21） | 0..267 有意同布局；`static_assert` 钉住 | 每次改 `X86` 字段顺序 | 改 `X86` 未同步 ⇒ 构建红（不是静默） |
| R18 | **hook 的迁移形状**（B10/M19） | 2 个 hook 是函数中段 block；迁移期 U-hook 单入口，目标可 inline | P2/P3 | 切分代价过高 ⇒ P3 改 inline，表 5,504（必须报实际值） |

## 10. 非目标

- 任意 EA resume；`setjmp` / `longjmp` / `iret` / obfuscation / overlay；
- E5 以外的 SEH chunk（469 个只被取地址，无崩溃史）；
- host 栈深度守卫（用户裁决 #4）；
- 本轮 shim typed ABI（P5；`timeGetTime` / `PeekMessageA` 快路径保留）；
- x87 精度重写（8 B double 现状，AGENTS §12.6 的既有偏差）；
- 用 LLVM landingpad / `invoke` 替换 `seh.cpp`；
- 为 x86 / ARM 各写一套翻译器或 helper 实现（helper 允许每后端实现，但 ABI / 布局固定）。

## 11. 读数与复现

```bash
# ── M18：5,496 / 3,813 / 1,683 / 0 重复 / 0 交集（直接扫 .lst，不依赖 .tmp 脚本）
node -e "const fs=require('fs');const L=fs.readFileSync('corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst','utf8').split(/\r?\n/);const p=[],c=[];for(const l of L){const m=/^[A-Za-z0-9_.]+:([0-9A-F]{8})\s/.exec(l);if(!m)continue;const ea=parseInt(m[1],16);if(/ proc near\s*$/.test(l))p.push(ea);if(l.includes('COLLAPSED FUNCTION'))c.push(ea)}const u=a=>new Set(a);const P=u(p),C=u(c);let i=0;for(const x of P)if(C.has(x))i++;console.log({proc:p.length,procUniq:P.size,collapsed:c.length,collapsedUniq:C.size,intersection:i,sum:P.size+C.size})"
# 读数（2026-12-13）：{proc:3813, procUniq:3813, collapsed:1683, collapsedUniq:1683, intersection:0, sum:5496}

# ── 当前 31 个 %cpu 偏移的普查（P6 的基线；28 个 state + 3 个 host）
node -e "const fs=require('fs'),p='apps/emulator-lift/out/aot';const m=new Map();for(const f of fs.readdirSync(p).filter(x=>/^lift_aot\.part\d+\.ll$/.test(x))){for(const l of fs.readFileSync(p+'/'+f,'utf8').split('\n')){const g=/getelementptr i8, ptr %cpu, i64 ([0-9]+)/.exec(l);if(g)m.set(+g[1],(m.get(+g[1])||0)+1)}}const a=[...m].sort((x,y)=>x[0]-y[0]);console.log('distinct',a.length,'total',a.reduce((s,x)=>s+x[1],0));console.log(a.map(x=>x[0]+':'+x[1]).join(' '))"
# 读数（2026-12-13）：distinct 31 total 234004
# 0:10987 40:2 42:2 44:2 46:2 48:2 50:2 52:2331 64:193 72:627 80:415 88:233 96:213 104:191
# 112:133 120:109 128:238 130:75428 132:89624 134:41636 136:42 152:15 168:11 184:9 200:13
# 216:3 232:6 248:4 616:276 1664:10979 1696:276
# ⇒ 28 个是 %GuestState 布局量（0/40..264），3 个是纯宿主量（616/1664/1696）

# ── 表项 / 4 个混合分量的 entry 数
node -e "const fs=require('fs');const L=fs.readFileSync('apps/emulator-lift/out/aot/lift_table.inc','utf8').split(/\r?\n/);const c={};for(const l of L){const m=/LIFT_AOT_ENTRY\(0x[0-9A-F]+u, lift_cc_([0-9A-F]+)\)/.exec(l);if(m)c[m[1]]=(c[m[1]]||0)+1}for(const k of ['4BA6B0','4BA890','41389A','513B90'])console.log(k,c[k]||0)"
# 读数（2026-12-13）：17 / 143 / 5 / 3（合计 168）

# ── P1 的布局 probe（把这段写进 .tmp 后用两条 target 编译；两目标都必须绿）
#   struct GuestRegs { unsigned r[8]; unsigned eflags; unsigned eip; };
#   struct GuestSeg  { unsigned short seg[6]; unsigned fs_base; unsigned gs_base; };
#   struct GuestFPU  { double st[8]; unsigned short cw, sw; unsigned char top; unsigned short tag; };
#   struct GuestXMM  { unsigned long long q[8][2]; };
#   struct GuestState { struct GuestRegs r; struct GuestSeg s; unsigned pad0;
#                       struct GuestFPU f; struct GuestXMM x; unsigned mxcsr; unsigned pad1; };
#   _Static_assert(sizeof(struct GuestState) == 272, "");
#   _Static_assert(offsetof(struct GuestState, s) == 40, "");
#   _Static_assert(offsetof(struct GuestState, f) == 64, "");
#   _Static_assert(offsetof(struct GuestState, x) == 136, "");
#   _Static_assert(offsetof(struct GuestState, mxcsr) == 264, "");
# clang --target=x86_64-pc-windows-msvc -fsyntax-only guest_state_probe.c
# clang --target=aarch64-apple-darwin  -fsyntax-only guest_state_probe.c

# ── 既有工具（v2 保留）
node apps/emulator-lift/tools/analysis/ir_census.mjs
node .tmp/radical-aot/entry_census.mjs
node .tmp/radical-aot/classify_dynroots.mjs
node tools/disasm.mjs --at --ea 0x513B90
node tools/disasm.mjs --at --ea 0x4BAA33
node tools/disasm.mjs --cases --ea 0x4B92F0
llvm-objdump -d --no-show-raw-insn apps/emulator-lift/out/amayui-core.dll
```

> ⚠ `.tmp/radical-aot/final_numbers2.mjs` 的 `COLLAPSED FUNCTION` 正则要求名字以 `.` 结尾，
> **漏掉 422 个名字含 `(`/`)`/空格的行**（例如 `std::vector<void *>::_Xlen(void)`），只报 1,261；
> 不要再用它当 5,496 的证据。M18 的复算用上面第一条命令（直接扫 `.lst`）。
> 读数不是断言，不进 test；换 HEAD / 换生成物后先重跑上面的命令再改数字。

## 12. 未做 / 待核（按阶段归口）

1. **P1**：byval vs v0b 的 objdump 读数（本轮只读，未构建）；布局 probe 的两目标实跑。
2. **P0/P3**：2,790 个“不承诺”dynamic-only root 的逐个 disposition（尤其 1,627 data + 115 text-dd）；
   61 个非根常量目标中的 59 个分流。
3. **P0**：99 个 IDA 起点的补入；**4 个混合分量（168 entry）切成 4 个 U 函数 / 10 entry**。
4. **P2**：回调/feeder/winmm 的具体入口 EA 登记；`kContinuationEa` 的 5 个识别站点改桩页判据；
   fault side table 的生成形状（每函数表 / DWARF）；`GuestFaultSite` 的字段迁移。
5. **P2**：fastcall 在语料中的实际站点统计（若 0，标“未用”）。
6. **P3**：`structuredRoot` 删除后的 1,446 个非结构化函数的 BAIL/状态回退形状（D7）；
   `0x4BB412` 先 inline 再删；2 个 hook 的迁移形状（U-hook 单入口 vs block 内 inline，见 R18）。
7. **P4**：1,186 个 guest 异常的逐站点 E5 可达性分类；Quit/ESC/关窗三条 route 的 frames 基线；
   `___CxxFrameHandler3` 走 `RtlUnwind` 还是合成返回点（M17 的动态确认）。
8. **P4**：合成 `#DE` / SSE 对齐夹具（不声称游戏内路径）；`@guest_exception` / `@guest_exit_u`
   的假 E5 handler 单测（强制走 status=3）。
9. **P6**：`%cpu` / `616/1664/1696` / `%state` 字节常量的三项审计；win32/mac 两份 `.ll` 的 diff
   + `%GuestState` size/align。
10. **P5**：shim typed ABI 的元数据面（385 shim；本轮推迟）。
11. **未证实**：`__m128` / SSE 标量返回在语料中的具体站点；v0 全量带 XMM，不依赖这个存在性。
12. **未证实**：外部入口 inventory 里的 COM / 计时器 / guest 线程 / winmm 最小复现；P2 逐类补，
    补不上就标“未证实”。
13. **未决（计数口径）**：P3 的 5,506 含 2 个 hook U-checkpoint；若 P3 直接把它们改成 block 内 inline，
    表为 **5,504**。两种收口都合法，但 P3 交付必须报**实际形状 + 实际表项**，不能混报。
