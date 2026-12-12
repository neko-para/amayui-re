# AOT 函数级真翻译：从派发器 ABI 到 guest ABI（设计契约 v2）

> **这是什么**：实施契约（目标 ABI / entry 退役 / 前置 / 验收 / 未做），给实现者与后来者。
> **v2 与 v1 的关系**：v1 = 已入库的 `docs/03-emulator/aot-function-abi-design.md`（commit `95234393`，166 行）。
> v2 按独立复审 `.tmp/radical-aot/07-design-review.md` 的 **7 blocker + 12 major + 13 minor** 逐条修订；
> 每条“复审条目 → 处置 → 证据”见 `.tmp/radical-aot/08-design-v2-changes.md`。
> **状态**：v2 设计契约（2026-12-13）· **未实现** · 已入库；本轮修订只读（未构建 / 未跑游戏）。
> **口径**：win32 / x64 / RelWithDebInfo / `split8-O2-lto-abi`；`out/aot/` 2026-12-13 00:47；
> HEAD `3beca5f6`（v1 标注）。证据 = `.tmp/radical-aot/04-lift-conflation.md` / `05-entry-return.md` /
> `06-crash-history.md` / `07-design-review.md`，以及本轮只读复算 `.tmp/radical-aot/classify-dynroots.json`。
> **读数纪律**：§2 / §5 的数字是**读数**，不是断言；换 HEAD / 换生成物后先重跑 §11 的命令再改数字。

## 0. 用户裁决（v2 原样保留，⛔ 不重新裁决）

1. **不为 x86 / ARM 各写一套实现**：同一个翻译器 → 同一份 **target-independent LLVM IR** → x86-64 / ARM64 两个后端；
   profile 用 guest/IR 级计数（`guest_ea` / `ir_block_id`），host PGO/BOLT 只作单端调优。
   **v2 含义**：IR 里不得出现宿主 `X86` 偏移、`sizeof(std::string)` skew、`long double` / `x86_fp80`；
   x87/SSE/FS/GS 走**定宽、定布局**的 guest 状态 + helper ABI（§3.4）。
2. **可以完全不支持任意 EA 的 resume**：正常业务是 call/return；`setjmp` / `longjmp` / `iret` /
   obfuscation / overlay 即使 crash 也可接受。**v2 含义**：入口表不承诺任意中段 EA；
   进入未承诺 EA ⇒ `entry_miss` **响亮停**（§4.2 / §5.3）。
3. **SEH 保留为 Quit 正确性路径**：Quit / ESC / 关窗必须正确；SEH 走冷路径、性能不重要；
   只保留 E5 的 2 个 **特殊入口**（`0x513B90` / `0x41389A`）。**v2 含义**：保留现有 `seh.cpp` 状态机、
   **不用 LLVM landingpad**；2 个根 + 6 个 U-ABI 内部 entry（这 6 个是分量内部 call resume/jz case，
   **不是新增特殊入口**，见 §5.2）。
4. **不做 host 栈深度守卫**：信任 guest；若实际爆栈，按缺陷处理。`musttail` 只作实现选择，
   不作正确性前置。**v2 含义**：验收不含栈深度阈值；`musttail` 失败退回 `tail` 并记录，不设守卫（§4.5）。
5. **shim typed ABI 推迟**：`timeGetTime` / `PeekMessageA` 快路径保留；本轮不动 shim 热路径。
   **v2 含义**：P5 才做 typed shim；P2 只做 shim **间接入口 ladder**（§4.2）。
6. **`%st` 的最终去向**：正常 guest call/return 不落 `%st`；`%st` 只在 shim / SEH /
   可观察指令（`pushad/popad`、`pushfd/popfd`、`int/iret`、**`rep`**）/ 未翻译 fallback。
   **v2 含义**：`%st` 是 GPR 的 36 B 窗口，不是 guest 状态全集；x87/SSE 不在 `%st`（§3.1 / §3.4）。

## 1. 一句话与 v2 修订摘要

**一句话**：把 `LiftFn` 从**派发器 ABI**（`i32(ptr cpu, ptr mem, i32 ea)`）换成 **guest ABI**
（`%GuestRetFull @g_F(ptr %host, ptr %mem, i32 %ret_ea, ptr byval(%GuestState) %in)`），
把入口表从 35,224 缩到 **5,500 个承诺表项**（D-ABI 函数入口 + U-ABI hook/SEH 入口；物理 **5,506**，含 6 个 SEH U-ABI 内部 entry），
让正常 call/return 走 host call/ret，`%st` 退出热路径；SEH 走现有 `seh.cpp` 冷路径。

**v2 相对 v1 的 7 组修订**（逐条证据见 changes 文件）：

| # | 修订 | 复审条目 | v2 落点 | 证据 |
|---:|---|---|---|---|
| 1 | ABI **v0 = `%GuestRetFull` 完整状态**；v1 只在 live-out 证明后特化；BAIL/SEH/STOP 回传完整状态；补 EDX/`__int64`/XMM/st0；`%host` 非空；补 guest ABI 表 | B1 / B7 / M1 / M8 | §3.1–§3.6 | 04 §7.1/§7.2；`lift_gen_emit.cpp` `emitRet`/`emitCall`；`aot-gpr-ssa-evaluation.md` ecx 2,910；`.lst` `sub_4EE040` 返回 `unsigned __int64` |
| 2 | entry 目标写成可复算式 **5,496 + 2 hooks + 2 SEH = 5,500**（物理 5,506）；SEH 3+5 逐项处置；4,570 / 61 分类；外部入口 inventory | B2 / B6 / M6 / M11 | §5 | `lift_table.inc` 行；05 §1/§2.2/§3.2；`entry-census.json`；`classify-dynroots.json` |
| 3 | 阶段重排 **P0 函数边界+跳表 devirt → P1 ABI v0+x87/seg+byval 测量 → P2 host call/ret+ladder+回调/feeder/winmm+fault → P3 缩表+S7 gate → P4 SEH/Quit → P5 typed shim → P6 31 偏移审计**；删除“P1 不动 ABI 缩表” | B3 / M2 / M3 / M4 / M5 | §7 | 05 §4.2/§7.3；`aot-s7-evaluation.md` 9,533；`lift_gen.cpp:2442-2529` |
| 4 | SEH：保留 `seh.cpp` 状态机，**不用 landingpad**；`0x513B90` 不返回；1,186 guest 异常“有 E5 handler ⇒ SEH，否则 `UnhandledException` 响亮停” | B6 / M9 | §6 | `seh.cpp:410-434`；`aot_run.cpp:184-279`；06 §3.1/§3.2；04 §6.4 |
| 5 | 验收：语义指纹（exit+frames+stop@EA+arena+table misses）；静态计数 + 显式 `host_call`/`host_ret`/`lift_dyn_miss`/`hot_st` 计数器；`boundary ns` 只作归因；Quit 具体 route | M10 | §8 | AGENTS §12.5/§12.6；`DispatchStats`；`ir_census.mjs` |
| 6 | 风险补记：byval 36 B、x87/seg target-dependent、hook/99/SEH entry 缺口、P1 顺序、shim 间接目标、fault side table；每条写“为什么接受 / 何时验证 / 失败症状” | M12 | §9 | B2/B3/B4/B5/M1/M5 的证据 |
| 7 | minor 修正：ret 41,270+219；56 张表；289 vs 286；status 闭集合；`lookup_entry` 新增/改名；rep 可观察；x87 交叉引用；P2/P4 Quit 分工；5,500 表项非行数；1,619 vs 1,683；61；ESP pre/post；`LiftRegs` 退役 | N1–N13 | §2 / §3 / §5.6 | 04 §0.5/§3.3；05 §2.2/§5.1；`aot_dispatch.h` `lookup` |

**数字对账**（v1 → v2，可逐行复算）：

```text
v1 目标 5,399 = 5,397（v1 函数入口：3,778 proc + 1,619 root 内 collapsed）+ 2（SEH 根）
                 + 99（IDA 起点但不在 root：35 proc + 64 collapsed）
                 + 2（host hooks：0x4BAA33 / 0x4BA718）
             = 5,500（承诺表：D-ABI 函数入口 + U-ABI hook/SEH 入口）
                 + 6（SEH U-ABI 内部 entry：0x513BA4/0x513BAE/0x4138A1/0x4138A8/0x4138C8/0x4138E0）
             = 5,506（物理表项）
```

> 5,500 是**表项数**（`lift_table.inc` 一行一项），不是源码行数；v1 §3.3 的“5,399 行”措辞作废（N9）。
> 5,496 是 05 的 `proc near` 行数口径（3,813 + 1,683）；其中 3 条 `proc near` 是重复标签，
> 按唯一 EA 去重后为 5,493 —— P0 生成表时按唯一 EA 去重，差额 3 记入 `Δ`，不改 5,500 的目标口径（§5.1）。

## 2. 当前形状（读数，不是断言）

| 量 | 读数 | 来源 / 口径 |
|---|---:|---|
| `lift_cc_*` 分量 | **10,979** | IR |
| 其中函数起点（root ∩ IDA） | **5,397** = 3,778 `proc` + 1,619 root 内 collapsed | 05 §2.2；⚠ **总 collapsed 是 1,683**，1,619 只是“在 root 里”的那部分（N10） |
| IDA 认得出的函数起点 | **5,496** = 3,813 `proc near` + 1,683 collapsed | 05 §1；root 只覆盖 5,397 ⇒ 差 **99**（35 proc + 64 collapsed） |
| 其中中段 / 折叠 / 未识别 root | **5,582** | 05 §2.2（类别有重叠，不可相加） |
| 派发 entry | **35,224 = 10,979 root + 24,245 call resume** | `lift_table.inc` / IR |
| call resume 占比 | **68.8%**；19,258 可逐条证明是 `call` 下一条 | 05 §3 |
| root 本身是 call 返回点 | **1,013**（05）/ 1,085（IR 可见） | 05 §3 |
| `closure.txt` 2,320 个 `indirect-entry` 里是返回点 | **957** | 05 §2.3 |
| 95.1% 调用续接已本地 `br` | **21,055 / 22,135** | 04 §1 |
| 回派发器出口 | **5,700**（call 3,245 + ret 1,819 + jmp 636）= 控制转移 **20.3%** | 04 §1 |
| `ret i32` | **41,489 = 41,270 + ~219** | 04 §3.3：escape 22,135 / guest ret 7,095 / tail 6,043 / const 4,306 / halt 1,691 = **41,270**；余 ~219 是内联 x87/SSE 续接（N1） |
| `%st` store / load | **178,501 / 142,948** | 04 §3 |
| `%st` 热路径 | **3,566** = shim 2,258（全 esp）+ rep 1,249 + hook 3 + stop 56 | 04 §3；**rep 也是可观察指令**（读 ECX/ESI/EDI/EFLAGS）（N6） |
| `%st` sink 区间 / 紧挨真边界 | 82,885（46.4%）/ 3,580（2.0%） | 04 §1.2 / §4.3 |
| x87 访问 / x87 regs / xmm | **206,688 / 2,114 / 103** | 04 §4.4 |
| 硬编码 `%cpu` 偏移 | **31** | 04 §4.4 |
| `lift_stop` | **1,691** = 1,186 guest 异常 + 276 原子闸 + 113 `int` + 116 未实现 | 04 §6.4；guest 异常 = 665 + 386 + 107 + 28 |
| 历史 crash（目标没发现/没生成） | **6 起，0 起普通 call 目标缺口**；唯一真特殊跳转 = SEH（2 EA） | 06 §0 |
| 跳表 | **56 张表 / 601 条 `dd offset` / 598 个 root** | 05 §5.2（N2：写“56 张表”，不是“56 站点”） |
| `poly` 导入桩 | **289** 个 `j_*` 6 字节 `jmp [IAT]` 桩 + **3** 个 `poly:` 真实小函数（`sub_5C3510/351F/3528`）；1,619 collapsed 里 `j_*` 是 **286**（差 3 是 root 口径） | 05 §2.2 / §5.1（N3） |

**结论**：`LiftFn` 的 `ea` 只服务入口 `switch`（含 `%ea` 的 21,966 行里，除 define/switch/注释外 **0 行**其它用途）；
`ret i32` 是协程 yield；35,224 个 entry 里 68.8% 是 call resume。当前形状是“协程 + trampoline”，
不是 guest 函数调用。**v1 对“这是块/分量级解释器 ABI”的诊断成立，v2 不改这个判断**（复审 §5 同口径）。

## 3. 目标 ABI

### 3.1 类型与签名（v0 / v1）

> 本节 v0 / v1 指 **ABI 版本**；文档版本是 v1（已入库）/ v2（本文件）。⛔ 不要把两者混用。

```llvm
; ── guest 可见状态的 target-independent 表示（只有整数 / 数组，没有宿主布局）──
%GuestRegs = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }
;                    eax  ecx  edx  ebx  esp  ebp  esi  edi  eflags
%GuestFPU  = type { [8 x [10 x i8]], i16, i16, i16, i16, i32, [8 x i128] }
;                    st(0..7) 80-bit  cw   sw   tag  top  mxcsr  xmm0..7
%GuestSeg  = type { [6 x i16], i32, i32 }
;                    es cs ss ds fs gs  fs_base  gs_base
%GuestState = type { %GuestRegs, %GuestFPU, %GuestSeg }
%GuestRetFull = type { %GuestState, i32 }   ; v0：完整状态 + status

; ── v0 默认签名：正确性基线，所有函数先用它 ──
%GuestRetFull @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea,
                     ptr byval(%GuestState) %in)

; ── v1 特化：只有逐站点 live-out 证明后才允许；status != 0 时写 %full_out ──
%GuestRet_<F> @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea,
                     <live-in 标量...>, ptr nonnull %full_out)
```

- **v0 是默认**。`%GuestRetFull` 返回完整 `%GuestState`；BAIL / SEH / STOP / CALLBACK 一律带完整状态。
  这直接修 B1 / B7：不再用 `{eax, esp, status}` 丢掉 ebx/ecx/edx/esi/edi/ebp/eflags/x87/XMM。
- **v1 只能“已证明 live-out”**。live-out 集合必须包含 EAX、EDX（`__int64` 的 EDX:EAX）、ESP、
  被 callee 改过且 caller 会读的 callee-saved（EBX/ESI/EDI/EBP）、必要时 XMM0 / ST0 / EFLAGS。
  **未证明 ⇒ 用 v0**；不允许“默认只返回 eax”。
- **`status != 0` 时，v1 的 `%full_out` 必须写完整 `%GuestState`**；调用者不得读调用前的本地缓存。
- `%host` **必须非空**：x87/seg helper、fault、计数都经它；即使函数不读，也不允许传 null。
  `%host` 是不透明指针，IR **不得** `getelementptr` 宿主字段（B5）。
- `%mem` 是 guest 内存基址，非空、共享、不拷贝。
- `%ret_ea` 是**期望的 guest 返回地址令牌**；`0` = 没有宿主 caller（初始入口 / dispatcher 进入 / SEH），
  第一次 `ret` 必然 BAIL。正常 call 由 caller 传实际的 guest 返回地址。
- **粒度 = guest function**，不是全程序一个函数：避免 `indirectbr` / SROA / I-cache 反噬。

### 3.2 guest ABI 约定表（M8）

| 约定 | 参数 | `this` | 清栈 | 返回值 | callee-saved | 备注 |
|---|---|---|---|---|---|---|
| **cdecl** | 右到左压 guest 栈 | — | **caller** 在返回点后 `add esp, argc*4` | EAX（整数/指针）、EDX:EAX（`__int64`）、ST0（float/double/long double）、XMM0（`__m128`） | EBX / ESI / EDI / EBP | varargs 也是 cdecl；`ret` 的 imm16 = 0 |
| **stdcall** | 右到左压栈 | — | **callee** `ret imm16` | 同上 | 同上 | Win32 API 常见；`imm16 = argc*4` |
| **thiscall** | 右到左压栈 | **ECX** | **callee** `ret imm16` | 同上 | 同上 | MSVC C++ 成员；语料 2,910 处 `ecx=this` |
| **fastcall** | 前两个进 ECX / EDX，其余压栈 | — | **callee** `ret imm16` | 同上 | 同上 | 语料站点未单独统计；P2 若统计为 0 则标“未用” |
| **varargs** | cdecl；所有参数按栈传递（float 提升为 double） | — | caller | 同上 | 同上 | **x86-32 不用 AL**（AL = XMM 计数是 x64 约定）；⛔ 不按 x64 口径建模 |
| **`__int64` 返回** | — | — | — | **EDX:EAX** | — | 已取证：`.lst` `sub_4EE040` 返回 `unsigned __int64` |
| **`__m128` 返回** | — | — | — | **XMM0** | — | v0 全量带 XMM；v1 只有在 live-out 证明后才省 |
| **float / double 返回** | — | — | — | **ST0**（x87）或 XMM0（SSE 路径） | — | v0 两个都带；不按“只 eax”收窄 |
| **大结构返回（sret）** | caller 传隐藏指针 | — | — | callee 把该指针放 EAX | — | 在 lifted 代码里建模成**显式指针参数**，不依赖宿主 sret |
| **`ret imm16`** | — | — | **callee**：`esp += 4 + imm16` | — | — | 顺序固定：先弹返回地址（+4），再加 imm16 |
| **`ret`（无 imm）** | — | — | `esp += 4` | — | — | cdecl 的 `add esp,N` 是返回点后的普通 guest 指令，**不**由 callee 做 |
| **EFLAGS** | — | — | — | 按 callee 实际留下的值 | — | guest ABI 不保证 flags 跨调用；DF 必须在调用边界为 0（x86 ABI） |

**ESP 的 pre/post 语义**（N12，B1）：

- `%GuestRegs.esp` = **callee 入口、caller 已压完参数和返回地址之后**的 ESP，**指向返回地址**。
  caller 的顺序是：压参数（右到左）→ 压返回地址 → 进入 callee；`%in.esp` 必须是这个 post-push 值。
- 正常返回时 `%GuestRet.esp` = **弹出返回地址并加上 `imm16` 之后**的值（callee cleanup 已做）；
  cdecl 的 caller 再执行自己的 `add esp,N`（它是 guest 指令，不在 ABI 里重复）。
- BAIL 时 `%GuestRetFull.regs.esp` = **`ret` 站点的 ESP**（仍指向返回地址）；`bail_target = [mem+esp]`。

### 3.3 状态宽度、返回寄存器与 BAIL / SEH / STOP

```llvm
; status 闭集合（N4）；任何其它值 = 响亮停
; 0                OK
; 1                STOP：host 置停（running=false / stop_why 已写）；状态有效
; 2                CALLBACK：shim take_control / guest 回调；状态有效
; 3                SEH：guest 异常路由进 SEH；状态有效
; 0x8000_0000|EA   BAIL：guest ret 的目标不是 %ret_ea；EA = 实际目标；状态有效
```

- **BAIL**：callee 在 `ret` 点 `load i32 [mem+esp]`，与 `%ret_ea` 比较；不等 ⇒ 返回
  `status = 0x8000_0000|target` + 完整状态。调用者可以立即 `lookup_entry(target)` 做**一次显式派发**，
  也可以原样上抛给更外层；无论哪种，都**不把 target 当 resume 插回本地 CFG**；miss ⇒ 响亮停。
  BAIL 是**唯一**允许把“动态 guest EA”当入口的慢路径，不是常规 resume。
- **SEH**：`status=3` 时完整状态交给 `seh.cpp`；D-ABI 的 `%ret_ea` 令牌**不用于** SEH handler/catch
  （它们由 `SehStep` 设 `eip` 进入，见 §6）。
- **STOP**：host 置停；完整状态用于诊断（`stop @ EA` / 寄存器 / 栈）。
- **EDX / `__int64` / `__m128` / st0**：v0 在 `%GuestState` 里全带；v1 的 live-out 必须显式包含
  实际返回寄存器（§3.1），不能只返回 EAX（B7）。
- **x87 栈顶 / tag 是 guest 可见状态**（`fstenv` / `fnstenv` / `fxsave` 会读）：
  任何触点 x87 的函数，其 v1 必须携带 `%GuestFPU`（或一个共享 `ptr`），不能只按 GPR live-out 省。

### 3.4 x87 / SSE / FS / GS 的 target-independent 表示（B5）

- **不在 IR 里用宿主 `%cpu` 偏移**：x87 的 `status/top/tag`、x87 寄存器槽、XMM、MXCSR、FS/GS base
  全部进 `%GuestFPU` / `%GuestSeg` 的**定宽定布局**字段；IR 只做 `%GuestState` 内的固定 GEP，
  或调 helper（`@x87_load` / `@x87_store` / `@x87_arith` / `@xmm_*` / `@seg_read` / `@seg_write`）。
- **不用 `x86_fp80` / `long double`**：`%GuestFPU.st` 是 `[8 x [10 x i8]]`；x87 算术经 helper，
  helper 的 ABI 用定宽整数 / 指针。这样同一份 `.ll` 可以在 x86-64 与 ARM64 后端编译；
  helper 的实现允许每后端不同（它是宿主边界），但**布局与 ABI 固定**。
- **FS/GS 不碰宿主 `%fs` / `%gs`**：guest `fs:[x]` = `%mem + %GuestSeg.fs_base + x`；
  `%GuestSeg.fs_base/gs_base` 是 guest 值。宿主 `%fs`/`%gs` 只服务宿主线程/TEB。
- **`kStringAbiSkew` 不得出现在生成物里**：`sizeof(std::string)` 是宿主 ABI 细节；它只能出现在
  helper 的 C++ 实现里。生成器不得把 `kGuestThreadIsMain` / `kAudioFeeder` / `kInsns` 等
  随 skew 平移的偏移写进 IR。
- **验证口径**：P1 之后，新增/修改的 IR 中 `getelementptr ... %cpu, i64 <常量>` 的 31 个偏移
  必须为 0（helper 内部除外）；同一份 `.ll` 在 win32 与 mac 各生成一次，diff 不得出现
  宿主布局相关常量（P6 收口；P1 先在原型上做到）。

### 3.5 `byval` 的测量与回退（M1）

- v0 先用 `ptr byval(%GuestState) %in`（正确性基线）；**byval 不是“寄存器标量化”**：
  36 B 以上的聚合在 x86-64 SysV / ARM64 都按内存传递，caller 至少要写一遍、callee 至少读一遍。
- P1 **必须测量**：写 3–5 个 `%GuestRetFull` 原型函数，`clang -O2` 后 `llvm-objdump -d` 数
  “每次 call 实际搬几个字”（store/load），与当前 `%st` 的 **1.36 store/call**
  （04 §4.3：22,862 / 16,822）对比。
- **决策规则**（写死，避免“以后再说”）：
  - 若 byval 的 store+load 次数 ≤ 当前 `%st` 的 1.5× ⇒ 保留 byval；
  - 若 > 1.5× ⇒ 改 `(ptr %in_state, ptr %out_state)`（caller-owned，`noalias`）或
    live-in/live-out 标量参数；
  - **v0 的返回也是大结构**（`%GuestRetFull` 可能 sret）：P1 同时量 caller/callee 的 return 搬运；
    若 return 的搬运也超过 1.5×，v0 同样改成 `ptr %out_state`，不按值返回；
  - 无论哪种，**v1 的 live-out 证明**都必须先做；byval 只是 v0 的搬运方式，不是卖点。
- 读数进 P1 的交付（“哪条命令 + 看到多少 + 日期”），⛔ 不写“可被标量化”这种未测结论。

## 4. 控制转移

### 4.1 降级表

| guest | 降级 | `%st` |
|---|---|---|
| `call rel32` → 已知 / 可结构化 | **host call**（D-ABI） | 无 |
| `call r/m` → shim 桩页 | `lookup_shim(stub_ea)` → thunk（同一 `%GuestRet` 形状） | 仅 shim 声明的 args |
| `call r/m` → 已 devirt | `lookup_entry(target)` + host call | 无 |
| `call r/m` → 未知 | **响亮停**（`entry_miss` / `AotStop::DecodeError` 点名 EA） | 无 |
| `jmp rel32` 同函数 / 跨函数 | `br` / `musttail`（可选）或 host call | 无 |
| `jmp r/m` → 可 devirt | 比较链 / `switch` + host jump | 无 |
| `ret` | 令牌校验 → host `ret`；不匹配 → BAIL（完整状态） | 无（BAIL 才全量） |
| `push/pop` | guest 内存 + SSA esp | 无 |
| shim | typed thunk（P5）或显式 args 慢路径 | 仅 shim |
| SEH | **U-ABI + `seh.cpp` 状态机**（不是 landingpad） | 仅 SEH（冷路径，全量） |
| guest 回调 | host call `g_<fn>`，续延 = C++ 栈；返回哨兵 = 桩页发号 | 无 |
| fault | side table + 在 fault 点物化 `%GuestState` | 仅 fault |

### 4.2 间接入口 ladder（B4，写死）

`lift_dyn` / 间接 `call` / 间接 `jmp` 的唯一解析顺序：

1. **`target ∈ [stub_page, stub_page + slots*4)`** ⇒ `lookup_shim(target)`；
   命中 ⇒ 用 shim thunk；页内但注册表没有 ⇒ 响亮停（“桩 EA 不在注册表”）。
2. 否则 **`lookup_entry(target)`** ⇒ 命中 D-ABI / U-ABI entry ⇒ 按 kind 调用。
3. 再 miss ⇒ **`AotStop::DecodeError` + 点名 EA**，`table_misses++`；
   **禁止**把 `target` 原样作为 next PC 返回、也禁止回退到任意 EA resume。

`poly` 段 289 个 6 字节 `jmp ds:[IAT]` 桩是**函数入口**（保留在 5,500 里）；它们的 IAT 槽由
`ShimRegistry` 绑定到桩页 EA，所以运行期走 ladder 的第 1 级。`lift_dyn` 不再“miss 原样返回 EA”
（`lift_abi.cpp:808-817` 的旧语义在 P2 删除）。

### 4.3 调用点 / 返回点

- **caller 仍把 guest 返回地址写进 guest 栈**：`call $+5; pop`、帧遍历、`pushad` 会看它；
  这与 host 返回地址是两回事。`%in.esp` 按 §3.2 的 post-push 语义。
- **正常返回**：`%r.status == 0`；caller 从 `%r` 读 live-out，续接是普通 CFG 边；
  不查表、不回 trampoline。
- **BAIL**：见 §3.3；调用者可立即 `lookup_entry(target)` 做一次显式派发，也可上抛；
  都不把 target 当 resume 插回本地 CFG。
- **不再有** `ret i32 <EA>`、`bb_exit_*`、trampoline 的 `ea = next`（P3 后）。
- **`%ea` 只保留在 U-ABI**：正常 D-ABI call 没有 `ea` 参数；`lookup_entry` 是 EA→函数指针的查表键，
  不是传给 callee 的值。

### 4.4 回调 / feeder / winmm / fault（M4 / M5）

- **guest 回调**（shim 调 guest）：桥在 guest 栈上压一个**桩页发号**的返回哨兵（⛔ 不写字面量，
  遵守 AGENTS §12.8-2），`%ret_ea` = 该哨兵；`call g_<fn>(%host, %mem, %ret_ea, ...)`；
  guest `ret` 匹配 ⇒ 桥返回 C++ 调用者；不匹配 ⇒ BAIL 上抛。**不再有 `kContinuationEa` / `pumpSyntheticEas`。**
- **feeder**：`runAotFeederGuest` 用同一个 `%GuestRet` wrapper，`return_ea` 作为哨兵；
  不再用 `LiftFn` / `lookupUncounted`；入口 EA 必须是函数起点（P2 登记）。
- **winmm 第二上下文**：`AotWinmmRunner` 用同一个 wrapper；第二份 `X86` 上下文只承载 guest 状态，
  不再通过旧 `LiftFn` 跑 IR。
- **fault**：release 生成 `host_pc → guest_ea/block` side table（每函数一张，或 DWARF）；
  debug 在块入口写 `guest_ea` 影子；fault 点物化 `%GuestState`，调
  `@guest_fault(ptr %host, i32 %ea, i32 %access)`；有 E5 handler ⇒ SEH，否则打印 + `_Exit(3)`
  （沿用现有 guest fault 退出码）。`GuestFaultSite` 不再需要 `cpu` / `regs_aliased_cpu` 判据。

### 4.5 `musttail` / host 栈（用户裁决 #4）

- `emitTailCallTo` 对**同签名 D-ABI** 用 `musttail`；U-ABI 仍用 `tail`（签名不同，不能 `musttail`）。
- `musttail` 只是**实现选择**，不是正确性前置；LLVM 拒绝时退回 `tail` 并记录，**不设**
  host 栈深度守卫。guest 深递归导致宿主栈溢出 ⇒ 按缺陷处理（用户裁决）。
- 不把 guest esp 映射成 host rsp：guest 栈是 guest 可见内存，shim 读 `[esp]`、`call $+5; pop` 可观察。

## 5. entry 表

### 5.1 可复算式（B2）

```text
5,496 = 3,813 proc near + 1,683 COLLAPSED FUNCTION      ; IDA 函数起点（05 §1）
        = 5,397（当前 root ∩ IDA 起点：3,778 proc + 1,619 collapsed）+ 99（补入：35 proc + 64 collapsed）
+   2 = host hooks：0x4BAA33（skip-logo resume EA）、0x4BA718（recovery checkpoint）
+   2 = SEH roots：0x513B90（handler chunk）、0x41389A（catch landing pad）
= 5,500  承诺表（D-ABI 函数入口 + U-ABI hook/SEH 入口）
+   6 = SEH U-ABI 内部 entry：0x513BA4 / 0x513BAE / 0x4138A1 / 0x4138A8 / 0x4138C8 / 0x4138E0
= 5,506  物理表项
```

- **`lookup_entry` 是新增/改名的入口**（N5）：当前符号是 `lookup` / `lookupUncounted`
  （`aot_dispatch.h:83`）；v2 把它们改成返回 `LiftEntry { kind, fn }` 的 `lookup_entry`（§5.7）。
- **5,500 不是“所有曾作为 root 的 EA”**：它只承诺函数入口 + 2 hook + 2 SEH 根（其中 **2 hook 与 2 SEH 根都是 U-ABI**，因为它们不是函数起点）；
  4,570 个 dynamic-only root 的处置见 §5.3，61 个非根常量目标见 §5.4。
- **5,496 的 3 条重复 `proc near`**：05 按行数计；按唯一 EA 去重后 5,493。P0 生成表时按唯一 EA，
  差额 3 记入 `Δ`；不影响 5,500 的目标口径。
- **2 个 host hook 不是函数起点**（`0x4BAA33` / `0x4BA718` 都是 call resume / 块）⇒ 它们是
  **U-ABI checkpoint**，不是 D-ABI 函数入口。P3 可以选择把 `mustDispatchAt` 改成块内 inline
  `@patch_hook` 后删这两行；v2 先保留（boot / `--skip-logo` 的最小风险路径）。
- **289 个 `j_*` 导入桩 + 3 个 `poly:` 真实小函数 + 1 个 `memcpy` intrinsic** 都在 5,496 里；
  1,619 collapsed 里 `j_*` 是 **286**（差 3 是 root 口径）；`289` 与 `286` **不是**“289 = 286 + 3”（N3）。

### 5.2 SEH 的 3 + 5 内部 entry 逐项处置（B6）

| EA | 当前是什么 | 进入方式 | 处置 | 证据 |
|---|---|---|---|---|
| `0x513B90` | `SEH_412290` handler chunk；`jmp ___CxxFrameHandler3` 收尾 | `seh.cpp` 设 `eip`（`SehStep::CallHandler`） | **保留为 SEH 根**（U-ABI）；**不返回** | 06 §3.1；`seh.cpp:410-434`；`lift_table.inc` |
| `0x513BA4` | `0x513B9F: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（保留，+1）**；P4 若证 `ret i32` 不指向它且 call 已本地化 ⇒ 可删 | 05 §5.2；`lift_table.inc` |
| `0x513BAE` | `0x513BA9: call` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x41389A` | catch 续延 / landing pad；`push 0; call _set_se_translator; …` | `SehStep::Transfer` 设 `eip`（`RtlUnwind` 后） | **保留为 SEH 根**（U-ABI） | 06 §3.2；`seh.cpp:398/470/545` |
| `0x4138A1` | `0x41389C: call _set_se_translator` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（+1）**；同条件可删 | 05 §5.2 |
| `0x4138A8` | `0x4138A3: call _set_new_handler` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x4138C8` | `0x4138C8: jz` 目标（catch 续延内部） | 同分量 `jz` | **U-ABI 内部 entry（+1）**；若 `entry-census` 证明无 `ret i32` 指向 ⇒ 并回 block、删 case | 07 B6；`classify-dynroots.json` |
| `0x4138E0` | `0x4138DB: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | 同上（+1） | 05 §5.2 |

**结论**：2 个根 + 6 个 U-ABI 内部 entry = 8 个 entry；物理表 5,506。
用户裁决 #3 的“只保留 E5 的 2 个 EA”指**特殊入口**只有 2 个；这 6 个是这两个分量内部的 call resume / jz case，**不是新增特殊入口**。它们不是任意 resume，只服务 E5 的两个分量；如果 P4 证明其中某个 call 已本地化且没有
`ret i32 <EA>` 指向，可按“证明死项”删，物理表回落到 5,500 —— **v2 不要求**这个回落。
反之，若把 SEH 分量改成 D-ABI host-call 单入口，必须重做 Quit 回归（风险高于收益，见 §6）。
**v2 的处置只用两种：保留 U-ABI / 证明死项；不采用 host-call 单入口（B6 的选项 2）**，
因为 `0x513B90` 不返回、且选项 2 会动 Quit 路径（§6.1 / §6.3）。

### 5.3 4,570 个 dynamic-only root 分类（B2 / M6）

口径：`entry-census.json` 的 `root_neither`（从未作为任何宿主 call 的实参、也未出现在
`ret i32 <const>` 里，只能经 `lift_dyn` / 动态返回进入）。分类由 `classify_dynroots.mjs` 复算
（按优先级：IDA 函数起点 > call resume > jumptable case > 地址被取方式），结果在
`classify-dynroots.json`：

| bucket | 计数 | 是否已在 5,500 | 处置 |
|---|---:|---|---|
| `function-start:proc` | **1,554** | 是（在 5,496） | 保留；正常函数入口 |
| `function-start:collapsed` | **224** | 是（在 5,496） | 保留；正常函数入口 |
| `jumptable-case` | **427** | 否 | **P0 devirt** 并回 owner 函数；devirt 后不再是 entry |
| `addr-taken:push(SEH)` | **470** | 仅 `0x513B90`（1 个） | 1 个是 E5 根（保留）；其余 **469 个不承诺**，进入即响亮停（P4 若发现 E5 可达再议） |
| `addr-taken:mov` | **77** | 仅 `0x41389A`（1 个） | 1 个是 E5 catch 根（保留）；其余 **76 个**是 EH 续延，不承诺 |
| `addr-taken:data` | **1,627** | 否 | 地址被 `.data` 取过的中段/回调候选；**P3 逐个审计**：若 `.lst` 证明是函数起点/正常回调 ⇒ 补入 5,496（记 `Δ`）；否则不承诺 |
| `addr-taken:text-dd` | **115** | 否 | 同上（`.text` 里的 dword 指向，含跳表/指令内 imm32） |
| `call-resume` | **35** | 否 | P3 host call/ret 后删（它们是 return-point root） |
| `no-static-evidence` | **41** | 否 | P3 审计；无证据 ⇒ 不承诺 |

**合计 4,570**。其中 **1,778 个是函数起点**（1,554 + 224，已在 5,496），**2 个是 E5 根**
（`0x513B90` / `0x41389A`，已在 5,500），**2,790 个不承诺**：

```text
2,790 = 427（跳表）+ 469（SEH 其它 chunk）+ 76（EH mov）+ 1,627（data）+ 115（text-dd）
        + 35（resume root）+ 41（无证据）
```

> 2,790 的“不承诺”= 进入即 `entry_miss` 响亮停，不是静默丢。
> P3 的判据不是“把这 2,790 全删掉”，而是“每一个都有 disposition（devirt / SEH / 证明死 / 补入 / 响亮停）”。
> 其中 1,627 + 115 必须抽样/证明不是正常回调；如果发现正常回调，按函数起点补入 5,496（记 `Δ`）。

### 5.4 61 个非根常量目标分类（M6 / N11）

口径：非根 entry 里，被 `ret i32 <const>` 或 `call ... i32 <literal>` 静态引用的入口。
`entry-census.json` 给 **31**（`nonroot_in_ret_const`）；按 i32 字面量再算 **30**（`argliteral`）；
两者不重叠（`classify-dynroots.json`）：

| 类别 | 计数 | 明细 | 处置 |
|---|---:|---|---|
| `retconst` | **31** | 24 个 `call-resume` + 7 个 `no-static-evidence` | 含 `0x4BAA33`（skip-logo hook）+ `0x4138C8`（SEH jz）；其余逐个 disposition |
| `argliteral` | **30** | 19 个 `call-resume` + 11 个 `no-static-evidence` | 多数是 EH/catch 的 `tail call`/跳转目标；P4 分流 |
| 合计 | **61** | 43 个与某条 `call` 相邻（多数是 **noreturn** 调用，如 `__CxxThrowException`）+ 18 个无静态证据 | 见下 |

- **`0x4BAA33`**：skip-logo 的 resume EA；**+1 host hook**（§5.1）。
- **`0x4138C8`**：SEH catch 内部的 `jz` 目标；**U-ABI 内部 entry**（§5.2）。
- **`0x40C9BA` 例子**：`.lst` 显示它是 `call __CxxThrowException`（noreturn）之后的 catch block，
  不是普通 call resume；“与 call 相邻”不等于“可当 resume 删”。这就是 61 不能按 24,214 一刀切的原因。
- 其余 59 个：P0/P4 逐项分流 —— EH/catch ⇒ SEH 或 U-ABI；真函数起点 ⇒ 补入 5,496；
  否则响亮停。**不允许**在 P3 的缩表里静默丢掉。

### 5.5 外部入口 inventory（M11）

| 类别 | 代表 EA / 来源 | 在 5,496 里？ | 发现面 | 验证方式 |
|---|---|---|---|---|
| PE entry | `0x4EDBDE`（`start`，collapsed） | 是 | `closure.txt` `pe-entry` | boot；`lift_pin.h` |
| CRT 初始化表（`.CRT$XCU` / `_initterm` 回调） | 函数起点（地址在 `.data`） | 是（预期；P2 验证） | D17 `data_dd` | boot；`_initterm` shim |
| DllMain | —（EXE 无） | — | — | — |
| guest 线程（`CreateThread`） | shim 参数给的入口 EA | 待 P2 验证 | `CreateThread` shim | P2 线程路由；未证实 |
| 窗口过程（WndProc） | `0x4B92F0`（`proc near`，`RegisterClassA` 注册） | 是 | 注册参数 / `.data` | WM_KEYDOWN 路由（E1） |
| 计时器 / 窗口钩子回调 | 函数起点 | 是（预期；P2 验证） | shim 参数 / `.data` | P2 回调桥 |
| COM / DS vtable thunk | 桩页 `0x7FFE1000..0x7FFE9000`（运行期发号） | **否**（0 行） | `ShimRegistry` | P2 ladder；COM 路由 |
| 脚本 VM 派发点 | `0x411A6F` / `0x41284A` / `0x41346B`（`call` 本身） | **否** | `aot_hook_ea.h` | 注入 `@lift_instr_hook`；脚本路由 |
| 插件 opcode 安装点 | `0x4BB412`（当前表行，interior） | 否（不是函数起点） | `mustDispatchAt` / plugin | P2/P3；插件路由 |
| host hooks | `0x4BAA33` / `0x4BA718` | **否**（+2，U-ABI checkpoint） | `aot_hook_ea.h` | boot + `--skip-logo` + recovery |
| shim 桩页 | `0x7FFE1000..0x7FFE9000` | **否**（0 行） | `ShimRegistry` | 任一 Win32 调用 |
| 回调续延 | `0x7FFEF008`（旧 `kContinuationEa`） | **否** | `guest_call.h` | EnumSystemLocalesA 路由（E4） |
| 音频 feeder | 引擎给的 `entry_ea`（函数起点） | 是（预期；P2 登记） | `aot_feeder.cpp` | 音频 fill 路由 |
| winmm 第二上下文 | 同上（第二 `X86`） | 是（预期；P2 登记） | `AotWinmmRunner` | winmm 路由 |
| SEH 根 | `0x513B90` / `0x41389A` | **否**（+2） | `seh.cpp` | Quit 路由（E5） |
| 进程退出 | `ExitProcess` shim | — | shim | Quit / exit |

> 每一类都要在 P2/P3 的 gate 里有**最小复现**；没有复现的类别标“未证实”，⛔ 不能写成“已覆盖”。
> 这张表是 M11 的落点，不是“5,500 已覆盖所有外部入口”的证明。
>
> **迁移期临时行**：`0x4BB412`（plugin opcode init）当前是 interior 表行；在 P2/P3 把它改成
> inline `@plugin_opcode_init` 之前，按 U-ABI checkpoint 保留（+1 临时行，**不计入 5,500 目标**）。
> 3 个脚本派发点（`0x411A6F` / `0x41284A` / `0x41346B`）是 `call` 本身，不是 entry，不需要表行。

### 5.6 保留 / 退役清单

**必须保留**：函数入口 EA→func（5,496）· 2 个 host hooks（U-ABI checkpoint）· 2 个 SEH 根 · 6 个 SEH U-ABI 内部 entry ·
shim thunk（289 个 poly 桩 + 桩页发号）· 跳表识别（D21/D26）· 未对齐 imm32 扫描（D15/D17/D26）·
响亮停机 · fault/SEH 边界 · 插件/钩子显式点。

**可退役**：任意 EA resume · 24,245 个 call resume entry · 1,013 个“root = 返回点” ·
~598 个跳表 case root（devirt 后）· ~2,300 个 SEH/EH 中段（只留 E5 的 2 个 + 6 个内部）·
898 个无证据中段（并入函数/证明死）· `%ea`（normal call）· 多入口 `switch` ·
合成 `kContinuationEa` / `kSehDispatchEa`（保留 `kSehHandlerReturnEa` 作为 SEH 哨兵）·
`bb_exit_*` · `LiftRegs` 作为产品 ABI · `lift_tick` 在语义 IR 里 · 每块 `%st` 物化。

### 5.7 U-ABI / D-ABI 两档（M7）

```llvm
; D-ABI（正常 guest 函数）
%GuestRetFull @g_<F>(ptr %host, ptr %mem, i32 %ret_ea, ptr byval(%GuestState) %in)

; U-ABI（SEH 分量 / 迁移期回退面）
i32 @u_<F>(ptr %cpu, ptr %mem, i32 %ea)   ; 旧 LiftFn 形状；%st 由 %cpu 派生

; 表项带 kind
%LiftEntry = type { i32, ptr }            ; { kind, fn }；kind: 0 = D-ABI, 1 = U-ABI
```

- `lookup_entry` 返回 `LiftEntry`；调用点按 `kind` 选择签名；**不允许**把 `ptr` 强转成另一种签名。
- U-ABI 还包括 **2 个 host hook checkpoint**（`0x4BAA33` / `0x4BA718`，不是函数起点）与
  **2 个 SEH 根**；D-ABI 只用于真正的 guest 函数入口（5,496）。
- **迁移顺序**：P2 先让 1 个热函数走 D-ABI，并加一个 `LiftEntry` wrapper；P3 批量把可结构化函数
  切 D-ABI；P4 的 SEH 两个分量**保持 U-ABI**（用户裁决 #3 的冷路径），不强行切 D。
- `%ea` 只出现在 U-ABI / dispatcher / BAIL 后；D-ABI 的 `%ret_ea` 是返回令牌，不是“从哪开始执行”。

### 5.8 `LiftRegs` / `liftRegsView` 的去向（N13）

- `LiftRegs`（36 B：8 GPR + eflags）**不再是产品 ABI**；它只保留为测试/边界 DTO。
- `liftRegsToCpu` / `liftCpuToRegs` 只用于测试夹具与 shim 适配；正常 guest 函数用 `%GuestState`。
- `liftRegsView` 只作边界视图；fault/SEH 在 P2/P4 改成 `%GuestState`（§4.4 / §6）。

## 6. SEH / guest 异常（B6 / M9）

### 6.1 保留 `seh.cpp` 状态机，不用 LLVM landingpad

- 现有 `src/core/seh.cpp` 的 `dispatchHandler` 直接写 `cpu.eip = handler` 并铺合成 handler 帧
  （返回地址 = `kSehHandlerReturnEa`）；`aot_run.cpp` 的 `pumpSeh` 在**块边界**推进状态机。
  v2 **保留**这条路径；**不引入** `landingpad` / `invoke` / `catch ptr @GuestException`。
- 旧设计 §3.2 的“SEH | landingpad + 2 个固定入口”与 §3.4 的“保留现有 seh.cpp 状态机”互斥；
  v2 明确选**后者**（B6 的选项 1）。
- SEH 是**冷路径**：全量 `%st` / `%GuestState` 物化只发生在 handler/catch 入口，不计入热路径
  （04 §4.3 的 3,566 不含 SEH）。

### 6.2 两个根 + 六个内部 entry

- 根：`0x513B90`（handler chunk）、`0x41389A`（catch 续延）——U-ABI，表项 +2（§5.1）。
- 内部：`0x513BA4` / `0x513BAE` / `0x4138A1` / `0x4138A8` / `0x4138C8` / `0x4138E0`——
  U-ABI 分区，表项 +6（§5.2）。
- 其余 469 个 `push offset SEH_*` chunk **不进表**；异常链若找到它们 ⇒ `lookup_entry` miss ⇒
  `UnhandledException` 响亮停（不是静默）。

### 6.3 `0x513B90` 不返回

- `.lst`：`0x513B90` 以 `jmp ___CxxFrameHandler3` 收尾；它**没有正常 `ret` 出口**。
- U-ABI 入口把它当一次 handler 调用；`SehStep::CallHandler` 设 `eip` 后由执行循环跑；
  返回路径由 `RtlUnwind` / `___CxxFrameHandler3` 的宿主语义决定，**不是** guest `ret`。
- 如果它意外返回（U-ABI 的 `ret i32` 回到 trampoline）⇒ `seh_bad_return` 响亮停；
  **不允许**把 `kSehHandlerReturnEa` 当成普通 guest 返回地址做令牌校验。

### 6.4 1,186 个 guest 异常的路由（M9）

- 1,186 = kind 7（idiv 商溢出）665 + kind 5（除零）386 + kind 6（div 商溢出）107 +
  kind 8（SSE 对齐）28（04 §6.4）。
- **路由规则**（写死）：`lift_stop` 站点先调 `@seh_probe(fault_ea)` 沿 `fs:[0]` 走现有 SEH 链：
  - 命中 E5 的两个根/其 handler chunk ⇒ `status=3`，走 SEH；
  - 命中其它 handler chunk（469 个不在表里）或无 handler ⇒ `UnhandledException` **响亮停**
    （打印 EA / 异常码 / 现场；不是静默，也不是假装“进 SEH”）。
- **不再写“1,186 一律进 SEH”**（v1 §3.4 的措辞作废）。
- P4 的静态分类：对 1,186 个站点，按所在函数是否有 `push offset SEH_*` / catch 链分成
  “E5 可达 / 其它 handler / 无 handler”三类；动态 gate 用合成 `div 0` / 对齐夹具验证
  “有 E5 handler ⇒ SEH；无 ⇒ UnhandledException”。
- **降级为未做**：本设计不声称有游戏内 `#DE` 的可复现路径（没有证据）；只用合成夹具证明路由，
  ⛔ 不写“某条游戏路径会触发 #DE”。

### 6.5 Quit 具体 route（M10）

- Route：boot 完成到 **TITLE** → 点 **Quit**（或按 ESC / 关窗，三条都测）→
  `__CxxThrowException(Command_Exit_Exception)` → `RaiseException` → `seh.cpp` 沿 `fs:[0]` →
  `0x513B90` → `___CxxFrameHandler3` → `RtlUnwind` → `0x41389A` → 退出。
- 期望读数：`exit 0`；`frames` 与基线逐位相同；`stop @` 无；`table misses = 0`；
  `seh_enter ≥ 1`、`seh_unhandled = 0`。P4 的 gate；**P2 不能拿 Quit 当 ABI 证据**
  （P2 只做旧 U-ABI 的 smoke，证明没回归；真正 SEH 收口在 P4）。

## 7. 阶段（P0–P6，v2 重排）

| 阶段 | 内容 | 判据 | 依赖 |
|---|---|---|---|
| **P0** | **函数边界恢复（至少含跳表 owner）+ 跳表 devirt**：56 张表 / 601 case / 598 root 降成 owner 分量内 `switch` / 比较链；99 个 IDA 起点、898 无证据、4,570/61 分类入账 | 不再 `jmp [table]` → `lift_dyn` miss；E1/E2 路由不回归；语义指纹不变 | — |
| **P1** | **ABI v0 原型 + x87/seg target-independent + byval codegen 测量**：3–5 个函数用 `%GuestRetFull`；`%host` 非空；x87/seg 走 `%GuestState` helper；31 个 `%cpu` 偏移在 P1 原型 IR 中为 0（P6 全量）；byval store/load 读数 | P1 原型能跑；`llvm-objdump` 的 byval 搬运读数 ≤ 当前 `%st` 1.5×（否则切指针/标量）；语义指纹不变 | P0（原型函数的边界已恢复） |
| **P2** | **host call/ret + shim ladder + 回调/feeder/winmm + fault side table**：直接 call 走 D-ABI；间接走 3 级 ladder；回调桥改 C++ 栈 + 桩页哨兵；feeder/winmm 用同一 wrapper；fault side table | `host_call`/`host_ret` 计数出现；`lift_dyn_miss=0`；EnumSystemLocalesA / WndProc / 音频 fill 不回归；语义指纹不变 | P1 |
| **P3** | **entry 缩表 + S7 gate 退役**：5,500 承诺表 + 6 U-ABI；删 24,245 resume / 1,013 root resume / 跳表 root；**删掉 `structuredRoot` 作为 host call 判据**；1,446 个非结构化函数有 BAIL/状态回退 | 表 5,506 项；`%ea`/switch 计数下降；`structuredRoot` 不再是 callee 判据；`entry_miss=0`；语义指纹不变 | P0 / P2 |
| **P4** | **SEH / guest 异常 + Quit route**：保留 `seh.cpp`；2 根 + 6 内部；1,186 路由；`0x513B90` 不返回；Quit/ESC/关窗 | Quit route `exit 0` / frames / `stop@` 无 / `table misses=0`；`seh_unhandled=0`；合成 `#DE` 路由正确 | P1（U-ABI 未变）；可与 P2/P3 并行，但 Quit gate 只在 P4 收口 |
| **P5** | **shim typed ABI（推迟）**：只做热 shim 的 typed thunk；`timeGetTime` / `PeekMessageA` 快路径保留 | 热 shim `%st` 静态站点清零（或只余声明 args）；语义不变 | P3 |
| **P6** | **31 个硬编码 `%cpu` 偏移审计**：x87/SSE/seg/insns 全部出 IR；`kStringAbiSkew` 只在 helper | 31 个偏移在生成物中为 0；win32/mac 各一份 `.ll` diff 无宿主布局常量；语义指纹 | P1 / P3 |

**v1 的 P1“entry 表缩到 5,399（不动 ABI）”已删除**（B3）：只要 `LiftFn` 还返回“下一个 EA”，
任何可能在 `next` 里的 EA 都必须是表行；删 24,245 个 resume 而不改 ABI ⇒ guest `ret` 弹到 resume 就 miss，
不是“语义指纹不变”。缩表必须在 P2 的 host call/ret 之后，放在 **P3**。

**P0 不是“只做跳表”**（M2）：跳表 case 当前是独立 root（如 `0x4B95EC` 有自己的 `lift_cc_`），
`partitionComponents` 按 root 切分量；要发“函数内 `switch`”，必须先把 case block 并回 owner 分量
（或 clone）——这就是函数边界恢复。P0 的依赖写成“函数边界恢复（至少对含跳表的 owner）”。

**P3 的“全量 host call/ret” = 删掉 `structuredRoot` gate**（M3）：当前 `emitCall` 的 callee 侧仍是
`structuredRoot(owner)`（`lift_gen_emit.cpp:4858-4860`；`HOST_CALL_NONSTRUCT=ON` 只放宽 caller 侧），
`structurable ≈ 9,533` / 10,979 ⇒ 1,446 个非结构化函数仍会 `ret i32`。P3 必须明确：
callee 用 `%GuestRet` 统一收口；1,446 个非结构化函数走 BAIL/状态回退，不再作为“不能 host call”的理由。

## 8. 验收

### 8.1 语义指纹（唯一语义门）

按 AGENTS §12.6：**`exit` + `frames` + `stop @ <EA>` + arena 三元组 + `table misses` 逐位相同**。

- `insns` 有 ~0.2% 墙钟抖动，**不作判据**。
- 每条 phase gate 的语义指纹都要在同一 route、同一 build 类型（RelWithDebInfo）下取；
  换 route 要单独记，不能拿 boot 的指纹代替 SAVE/Quit 的指纹。
- 逐帧整帧 hash 已删（2026-12-10），不要重新引入。

### 8.2 静态计数（IR / 表）

| 计数 | 口径 | 用途 |
|---|---|---|
| `lift_table.inc` 行数 / `lookup_entry` 表项 | 5,506（§5.1） | P3 缩表 |
| `define @lift_cc_*` / `switch i32 %ea` / `%ea` 非 switch 用途 | 10,979 / 35,224 / 0 | P3；`%ea` 退役 |
| `jmp ds:jpt` / `jmp [table]` 站点 | 56 张表 / 601 case | P0 devirt |
| `call @lift_cc_*` / `tail call @lift_cc_*` / `call @lift_dyn` | 16,822 / 5,551 / 3,541 | P2/P3 |
| `ret i32` / `ret i32 <const>` / `ret i32 %` | 41,489（41,270 + 219）/ 4,524 / 35,274 | P2/P3 |
| `%st` store/load；真边界 store | 178,501 / 142,948；3,580（热 3,566） | P5 / 回归 |
| 31 个 `%cpu` 偏移 | 31 | P1/P6 |

### 8.3 动态计数器（显式、opt-in、默认零成本）

在 `DispatchStats` / `HostContext` 增加只读计数器；默认关闭，打开时停机打一行：

| 计数器 | 含义 | 用于 |
|---|---|---|
| `host_call` | 实际执行的 D-ABI host call 次数 | P2/P3 |
| `host_ret` | guest `ret` 命中 `%ret_ea` 令牌的次数 | P2/P3 |
| `bail` | 令牌失配 / BAIL 次数 | P2/P3 |
| `lift_dyn_miss` | 间接目标不在 shim/entry 表 ⇒ 响亮停的次数 | P0/P2 |
| `entry_miss` | `lookup_entry` miss（含 BAIL target） | P3 |
| `hot_st` | shim/rep/hook/stop 边界的 `%st` store 次数 | P5 |
| `seh_enter` / `seh_unhandled` | SEH 进入 / 未处理 | P4 |
| `shim_miss` | 桩页内但注册表没有 | P2 |

> 计数器是**观察**，不是“断言当前取值”的 test；读数进文档，不进 test（AGENTS §10 / §12.6）。
> 没有计数器时，只能用静态 IR 计数；⛔ 不要用 `boundary ns` 代替 `host_call` 证据。

### 8.4 性能口径（`boundary ns` 只作归因）

- **`boundary ns/回合` 只作归因，不作判据**（AGENTS §12.5：profile 只是归因，⛔ 不进任何判据）。
- 若要做 A/B：release、同一台机器、交错 ≥3 对、取中位数；只报告“变了多少”，不设 pass/fail。
- 效率判据优先用**静态计数**（`llvm-objdump -d` 的指令行数）；`.ll` 行数不是效率指标。
- profile 的键是 **guest EA / `ir_block_id`**（用户裁决 #1）；host PGO/BOLT 只作单端调优。

### 8.5 Quit gate

- 只在 **P4** 收口；route 见 §6.5。
- P2 的 Quit smoke 只证明“旧 U-ABI 没回归”，**不能**证明 P2 的 D-ABI / SEH。
- P4 必须同时测 **Quit / ESC / 关窗** 三条；任何一条 `exit != 0` 或 `stop@` 出现 ⇒ 红。

### 8.6 每阶段 gate 一览

| 阶段 | 语义门 | 静态门 | 动态门 |
|---|---|---|---|
| P0 | E1/E2 route 指纹 | 56 表/601 case devirt；无 `jmp [table]` 落到 `lift_dyn` | `lift_dyn_miss=0`（E1/E2） |
| P1 | 原型 route 指纹 | byval objdump 读数；31 偏移在 P1 原型 IR 为 0 | — |
| P2 | boot + SAVE 指纹 | host_call/host_ret 站点；ladder 3 级 | `host_call`/`host_ret`/`lift_dyn_miss`/`shim_miss` |
| P3 | boot + SAVE + Quit（旧路径）指纹 | 5,506 项；resume/switch 下降；`structuredRoot` 删除 | `entry_miss=0` |
| P4 | Quit/ESC/关窗指纹 | 2 根 + 6 内部；1,186 分类 | `seh_enter` / `seh_unhandled` |
| P5 | shim route 指纹 | 热 shim `%st` 为 0 | `hot_st` |
| P6 | 同 P3 | 31 偏移为 0；win32/mac `.ll` diff | — |

## 9. 风险 / 前置（接受，逐条写“为什么 / 何时验证 / 失败症状”）

| # | 风险 | 为什么接受 | 何时验证 | 失败症状 |
|---:|---|---|---|---|
| R1 | **byval 36 B 的搬运成本**（M1） | v0 先用完整状态换正确性；byval 只是搬运方式，不是卖点 | P1（objdump 读数） | 每次 call 的 store/load 明显高于当前 1.36 store/call；若 >1.5× 切指针/标量 |
| R2 | **x87/seg 的 target-dependent**（B5） | 当前 IR 直接 GEP `%cpu` + `kStringAbiSkew`；v2 用 `%GuestState` + helper 换 target-independent | P1 原型 / P6 审计 | 同一份 `.ll` 在另一后端编译失败/偏移错；`%host` null 解引用；x87 读写错槽 |
| R3 | **host hook / 99 / SEH entry 缺口**（B2） | 5,500 是承诺表；2,790 不承诺的进入即响亮停；99/2/6 有明确来源 | P0 补 99；P2/P3 hook；P4 SEH | skip-logo 静默失效（hook miss）；boot 停 `0x4BAA33`/`0x4BA718`；Quit 停 `0x513B90` |
| R4 | **P1 顺序 / 缩表不可提前**（B3） | 不改 ABI 就删 resume ⇒ 合法返回点 miss；缩表必须等 host call/ret | P3 | `guest ret` 弹到 resume 时 `entry_miss`；语义指纹变（响亮停） |
| R5 | **shim 间接目标**（B4） | poly 桩的 `jmp [IAT]` 槽是桩页 EA，不是 5,500 的函数入口；靠 ladder 分流 | P2 | 一启动就停（每个 Win32 调用都 miss）；`shim_miss` 涨 |
| R6 | **fault side table**（M5） | 正常 call 不再传 `%cpu`/`%st`；fault 需要 `(guest_ea, block, state)` | P2 | fault 只打 3 行、没有 EA/寄存器；`_Exit(3)` 诊断退化 |
| R7 | **S7 `structuredRoot` gate**（M3） | 只放宽 caller 侧时，1,446 个非结构化 callee 仍 `ret i32`；P3 必须删 callee 判据 | P3 | 表缩不到 5,506；1,446 个函数继续派发 |
| R8 | **回调 / feeder / winmm 仍绑旧 `LiftFn`**（M4） | P2 统一 wrapper；它们是真实重入/第二上下文，不能靠“改签名后编译过” | P2 | 回调不返回 / 音频 fill 停 / winmm 第二上下文崩 |
| R9 | **4,570 / 61 的未知项**（M6） | 2,790 不承诺；1,627+115 可能含正常回调，P3 抽样/证明 | P0/P3 | 玩家路径进入未承诺 EA ⇒ `entry_miss`；若发现正常回调，补入并记 Δ |
| R10 | **1,186 异常 vs 只有 2 个 handler**（M9） | 只有 E5 有崩溃史；其余 handler 不在表里，按设计响亮停 | P4 | `#DE`/SSE 对齐路径 `UnhandledException`；若高频，登记缺陷单，再按用户裁决决定是否扩 handler |
| R11 | **tail / host 栈**（用户裁决 #4） | 不设守卫；`musttail` 只作实现选择 | 里程碑抽检（可选） | 深递归宿主栈溢出；按缺陷处理，不改 ABI |
| R12 | **x87 精度**（既有） | 沿用现状；AGENTS §12.6 要求显式裁决 | P1/P6 | 浮点结果偏离；必须在需求单/文档写成显式裁决 |
| R13 | **U/D-ABI 并存**（M7） | SEH 冷路径保留 U-ABI；迁移期需要 kind 标签 | P2/P3 | 调用点按错签名调用；栈错位/崩溃 |
| R14 | **shim typed ABI 推迟**（用户裁决 #5） | `timeGetTime`/`PeekMessageA` 快路径已存在；本轮不动热 shim | P5 | 热 shim `%st` 未清零；性能收益未兑现（不是正确性） |

## 10. 非目标

- 任意 EA resume；`setjmp` / `longjmp` / `iret` / obfuscation / overlay；
- E5 以外的 SEH chunk（469 个只被取地址，无崩溃史）；
- host 栈深度守卫（用户裁决 #4）；
- 本轮 shim typed ABI（P5；`timeGetTime` / `PeekMessageA` 快路径保留）；
- x87 精度重写（沿用现状，AGENTS §12.6 的既有偏差）；
- 用 LLVM landingpad / `invoke` 替换 `seh.cpp`（v2 明确不做）。

## 11. 读数与复现

```bash
# IR 普查（entry / switch / %ea / %st / ret / call）
node apps/emulator-lift/tools/analysis/ir_census.mjs

# 05 的 `.lst` 口径：函数起点 / 99 / 4,570 / 61
node .tmp/radical-aot/final_numbers2.mjs
node .tmp/radical-aot/entry_census.mjs
node .tmp/radical-aot/classify_dynroots.mjs      # 本轮新增：4,570 分类 + 61 明细

# 跳表 / EA 描述
node tools/disasm.mjs --cases --ea 0x4B92F0
node tools/disasm.mjs --at --ea 0x513B90

# native 反汇编（byval / tail / 表）
llvm-objdump -d --no-show-raw-insn apps/emulator-lift/out/amayui-core.dll

# 原始报告（gitignored）
# .tmp/radical-aot/04-lift-conflation.md
# .tmp/radical-aot/05-entry-return.md
# .tmp/radical-aot/06-crash-history.md
# .tmp/radical-aot/07-design-review.md
# .tmp/radical-aot/entry-census.json
# .tmp/radical-aot/classify-dynroots.json
```

> 读数不是断言，不进 test；换 HEAD / 换生成物后先重跑上面的命令再改数字。

## 12. 未做 / 待核（按阶段归口）

1. **P1**：byval 的 objdump 读数（本轮只读，未构建）；v0 原型 3–5 个函数的签名落地。
2. **P0/P3**：2,790 个“不承诺”dynamic-only root 的逐个 disposition（尤其 1,627 data + 115 text-dd
   是否含正常回调）；61 个非根常量目标中的 59 个分流。
3. **P0**：99 个 IDA 起点的补入；3 条重复 `proc near` 的去重（5,493 vs 5,496，Δ3）。
4. **P2**：回调/feeder/winmm 的具体入口 EA 登记；fault side table 的生成形状（每函数表 / DWARF）。
5. **P2**：fastcall 在语料中的实际站点统计（若 0，标“未用”）。
6. **P3**：`structuredRoot` 删除后的 1,446 个非结构化函数的 BAIL/状态回退形状。
7. **P4**：1,186 个 guest 异常的逐站点 E5 可达性分类；Quit/ESC/关窗三条 route 的 frames 基线。
8. **P4**：合成 `#DE` / SSE 对齐夹具（不声称游戏内路径）。
9. **P6**：31 个 `%cpu` 偏移的逐项审计；win32/mac 两份 `.ll` 的 diff。
10. **P5**：shim typed ABI 的元数据面（385 shim；本轮推迟）。
11. **未证实**：`__m128` / SSE 标量返回在语料中的具体站点；v0 全量带 XMM，不依赖这个存在性。
12. **未证实**：外部入口 inventory 里的 COM / 计时器 / guest 线程 / winmm 最小复现；P2 逐类补，补不上就标“未证实”。





