# D→U 交接缺口审计（只读；2026-12-14）

> 范围：只读 `.tmp/**` 与 `apps/emulator-lift/src/**`、`corpus/disasm/files/**`、`out/CMakeCache.txt`；
> ⛔ 未改产品代码 / 未构建 / 未跑游戏 / 未 commit。本文件是唯一落盘物。
>
> 现场与产物：审计开始时 `HEAD = 9af0ff6a`；**18:26:29 另一个会话落地 `111bd0ba`**（把派发环挂到
> guest fault 报告：`lift::liftDispatchFaultDump` + `DispatchSnapshot`，fault 时追加
> `[dispatch]` 环 / 最后一个 shim / `lift_dyn` 三段）⇒ 现在**树是干净的**，本报告的源码引用已按
> `111bd0ba` 复核（引用的符号 / 行为以该提交为准）。崩溃运行（`m3-full`）用的是
> **干净树 `15c8475e`**，其 `.ll` 与 `.tmp/v13-full/split1/lift_aot.ll` 逐字节相同
> （`sha256=536d7154…`，见 `.tmp/v13-full/m2m3.md`）——下面所有 IR 引用都指**这份** `.ll`。

---

## 结论摘要

1. **最可疑的两条**：① **环外（in-frame）的 `call i32 @lift_cc_*` / `tail call i32 @lift_cc_*`** ——
   `emitCall` / `emitTailCallTo` 的默认档全开（`HOST_CALL_NONSTRUCT/EDGE_TAIL/RESUME_TAIL = ON`），
   进目标**不经过 trampoline ⇒ 派发环不记、`block_ea`/`eip` 都不更新**；② **`lift_dyn` 命中**
   （`return fn(...)` 尾调用，同样不记环、**不写 eip**）。判据：`_malloc = 0x4EA519` 在整份 `.ll` 里
   **只有 define、没有任何直接调用点**（出现次数 = 1）⇒ 它只能被**派发**、被 `lift_dyn`、或被
   `lift_proto_step`（同一张表）进；后者已由日志排除（`[msg]`=0，见 Q4-C5）。
2. **环能区分什么**：只区分「**trampoline 派发**」vs「**环外交接**」——前者必然留一行并更新
   `block_ea`，后者两者都不留。对环外交接，**环不能**区分直呼 / 尾调用 / `lift_dyn` 命中 /
   `lift_proto_step`（要区分得再加一个"环外入口环"）。本现场的 `block=0045A540` 与 `eip=004EA519`
   并存，本身已经落在"环外"这一侧（见 Q4-C1/C6）。
3. **下一步**：等派发环读数回来，只看 3 行：**末行 `ea/src`**、**最后一个 shim**、**`lift_dyn`
   计数**。若末行是 `ea=0045A540`（没有 `004EA519` 行）⇒ 环外的第一跳确定（`bb_45A56F` 的
   `call @lift_cc_4745A0`），再判断 `_malloc` 那一跳是 `lift_dyn` 还是 HANDOFF；若末行是
   `ea=004EA519` ⇒ 是派发，`block=` 行与 `eip=` 行必有一条陈旧（报告缺陷，不是交接缺口）。

---

## Q1 · `0x45A540` 在 ON 档里为什么没被特化

### 事实（不猜）

1. **`0x45A540` 不是根**：派发表把它映到**别人的分量**:
   ```
   .tmp/v13-full/split1/lift_table.inc:9760:  LIFT_AOT_ENTRY(0x0045A540u, lift_cc_459F40)
   .tmp/v13-full/split1/lift_table.inc:9721:  LIFT_AOT_ENTRY(0x00459F40u, lift_cc_459F40)
   ```
   所以故障报告的 `block: lift_cc_0045A540` 是 **`lift_cc_<块EA>` 的打印格式**（`core/fault_state.cpp:88`），
   不是函数名；真正执行的是 `lift_cc_459F40`（= `sub_459F40`，`.lst` 的 `0x459F40..0x45A6DC`）。
2. **skip 明细里没有 `0x45A540`**：`grep -c 'skip 0x45A540' m2-full.build.log = 0`。
   skip 是**按根**列的（`stats_->proto_dabi_skipped.push_back("0x"+hexEa(comp.root)+" "+why)`，
   `src/gen/lift_gen_emit.cpp:2110`）。
3. **它的 owner 0x459F40 被 skip**，原因 **x87**：
   ```
   .tmp/v13-onmac/m2-full.build.log:328:
   proto-dabi:   skip 0x459F40 proto-dabi: x87 @ insn 0x45A149 @ 0x00459F40
   ```
   `0x45A149` 是 `fld dbl_51D7F8`（`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:140982`）——
   同一函数里、**0x45A540 之前**的浮点度量代码。
4. 根候选表里确实有 0x459F40：`.tmp/v13-onmac/roots/prefix-3376.txt:932 = 0x00459F40`；
   入库闭包 `apps/emulator-lift/aot/closure.txt:948 = 0x00459F40  # why: call-target`。

### 判据（为什么"整分量"而非"这块"）

- 判据函数 = `FnEmit::dabiUnsupportedReason`（`src/gen/lift_gen_emit.cpp:2313-2345`）：它
  **遍历 `comp_.blocks` 的每一块、每一条 `Insn`**，命中即返回原因；skip 开关 ON 时构造函数把
  `dabi_ = false` 并记一行 skip（`lift_gen_emit.cpp:2102-2113`）。
- `x87` 一条来自 `protoDabiNeedsCpuReason`（`lift_gen_emit.cpp:10548-10598`）的 `opIsX87(in.op) → "x87"`：
  D 体没有 `%cpu`（live-in/out 只有 9 槽），而 x87 语义要碰 fpu 槽 / `@lift_x87_sem` ⇒ 生成期整类拒绝。
  `grep -rn 'lift_proto_x87' src` = **0** ⇒ 今天**没有** D-ABI 的 x87 桥。

### 结论

> **0x45A540 没被特化，不是"它这块被某个可修形状挡住"，而是两条独立的结构事实：**
> **(a)** 它所属的分量 0x459F40 在 **0x45A149** 有 x87 ⇒ 整分量被静态判据否掉（不是按块）；
> **(b)** **即使 0x459F40 特化，0x45A540 也永远不是 D 体**：非 root 入口在 `emitProtoWrapper` 里走
> `pd_old → call i32 @lift_old_<root>`（`lift_gen_emit.cpp:10339-10344`，`has_old_body_ = dabi_closure_
> && comp_.entries.size() > 1`，:2115）。D-ABI 的 `@g_<F>_s` 只服务 **root 入口**。
>
> ⇒ 要让它跑 D 体只有两条设计改动：给 x87 做 D-ABI 桥（不存在），或做**块级** D/U 混合（不存在）。
> 在这两条之前，问"为什么这块没被特化"没有可修的答案——**它不是被误挡的**。

---

## Q2 · 谁会把控制交给一个 U-ABI 分量（全形状）

> 记号：**环记** = 会不会在 `AotHost::run` 的派发环留一行（`src ∈ lifted/shim/lift_dyn/other`）；
> **block 更新** = `block_ea` 会不会变（`aot_run.cpp:922` 的 `cpu_.eip = ea` + 环）。
> 环外 = 两者都不发生。

### 1) trampoline 派发（**环记 · block 更新**）

| 源 | 文件:符号 | 形状 |
|---|---|---|
| D 体 HANDOFF | `gen/lift_gen_emit.cpp:FnEmit::emitProtoHandoffImpl`（5143-5188） | 9 槽+eip 提交 canonical → `%g_out{0x40000000, target}` |
| HANDOFF 的宿主落点 | `gen/lift_gen_emit.cpp:FnEmit::emitProtoWrapper` 的 `pd_handoff`（10382-10397） | 把 `%host` 的 9 槽+eip 抄回 `%cpu`，`ret i32 dt` |
| `ret i32 <EA>` | `emitRet`（5862）/ `emitTailCallTo` 的 `ret i32 %r`（5131）/ `emitEdge`（5037） | 宿主拿到 `next` |
| shim 交回 | `aot/aot_run.cpp:1149`（`src=Shim`） | `lift_shim_id` 的 `next` |
| `lift_dyn` **miss** | `aot/lift_abi.cpp:840-853`（`src=LiftDyn`） | 原样返回目标 EA 交回 trampoline |

### 2) D→D 直呼（**环外**，但目标一定是特化体）

- `gen/lift_gen_emit.cpp:FnEmit::emitProtoCall` 的 `d2d` 分支（5241-5326）：
  `%r = call %g_<t>_out @g_<t>_s(ptr %host, ptr %mem, i32 ret, %g_<t>_in payload)`。
- **live-in 怎么传**：`%g_<t>_in` 的 9 个字段，字段号 = **槽号**（5255-5260）；
  `ret` 由调用点 `pushValue` 写进 guest 栈（5253）。**0 canonical**（站点前有生成期硬判据，见 Q3）。

### 3) 壳（shim）真调用（**环外**，目标不是 guest `lift_cc_*`）

- `emitProtoCallShell`（5528-5616）→ `@shim_p0_<slot>`（`emitProtoShimShells` 10117-10139）→
  runtime `aot/lift_abi.cpp:lift_proto_shim_shell`（1310）。
- 它能把控制**交回 guest**：shim 内 `proto::callGuestSync`（见 7）。

### 4) U-ABI 体**直接** call `lift_cc_*`（**环外**；本现场第一跳）

- `gen/lift_gen_emit.cpp:FnEmit::emitCall` 的静态目标分支（5766-5775）：
  ```
  %r = call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 <target>)
  ```
  条件 = `selfStructured() || host_call_nonstruct` ∧ 非桩页 ∧ 非钩子 ∧ `ownerOf(target)!=0` ∧
  `structuredRoot(owner)`；默认 `LIFT_AOT_HOST_CALL_NONSTRUCT=ON`（`cmake/options.cmake:95`）。
- **live-in 怎么传**：隐式走 **canonical `%st`** —— 调用点先 `pushValue(ret)`（写 guest 栈 + ESP 槽）
  再 `flushRegs()`（5750-5752），`flushRegs` 只写 **dirty** 槽（2900-2917）；块入口继承来的 clean 槽
  靠"入口时 `%st` 里就是它"。
- 返回：`emitCallReturnCheck`（5052-5113）—— `%r == resume` ⇒ `br bb_<resume>`（**仍在同一宿主帧**）；
  否则 `ret i32 %r`（回 trampoline，这才留环）。
- **本现场**：`bb_45A56F`（非派发入口块，`0x45A56F` 不在表里）:
  ```
  .tmp/v13-full/split1/lift_aot.ll:1245056:
    %t5488 = call i32 @lift_cc_4745A0(ptr %cpu, ptr %mem, i32 4670880)   ; 0x4745A0
  ```
  前三条 store（1245048-1245056）：`%st+4 = ebx`（`mov ecx,ebx`）、`%st+16 = esp`、
  guest 栈写 0x45A576（返回地址）。

### 5) 尾调用 `lift_cc_*`（**环外**）

- `gen/lift_gen_emit.cpp:FnEmit::emitTailCallTo`（5115-5133）：
  `%r = tail call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 <EA>); ret i32 %r`。
- 三个发射点（默认全开）：
  - `emitEdge` 跨分量出口：`LIFT_AOT_EDGE_TAIL=ON`（`cmake/options.cmake:83`），判据 `tailCallEdge`
    （4876-4892），发射 5029-5035；
  - `emitCallReturnCheck` 的 resume 在外分量：`LIFT_AOT_RESUME_TAIL=ON`（`options.cmake:76`），
    发射 5102-5108；
  - `emitJcc` 两臂（5850-5858，同一 `tailCallEdge`）。
- **live-in**：与 4 相同（canonical，调用前已 `flushBlockExit`/`flushRegs`）。

### 6) `lift_dyn` 命中（**环外**，**不写 eip**）

- `emitCall` 的间接分支（5679-5748）与 `emitTerminator` 的间接 `jmp`（5900-5940）：
  `%r = call i32 @lift_dyn(ptr %cpu, i32 target)`（间接 `jmp` 是 `tail call @lift_dyn` + `ret i32 %r`；
  跳表 devirt 的**本地** case 是函数内 `switch → br bb_<case>`，不走 `lift_dyn`）。
- `aot/lift_abi.cpp:lift_dyn`（818-867）：查表命中 ⇒ `return fn(cpu, mem, ea)`（**尾调用**）；
  miss ⇒ 返回目标 EA + `liftDynPendingEa` 标记（让环把下一格标成 `lift_dyn`）。
- ⇒ 命中是**环外**且 `cpu.eip` **不被改写**（这正是 §"eip 不可当现场"的第二个来源）。

### 7) `@lift_call_guest_sync` 的 HANDOFF 续接（**环外**，会写 eip）

- `gen/lift_gen_emit.cpp:FnEmit::emitProtoCallGuestSync`（9844-10077）：`cs_ho → cs_cont_step`
  `@lift_proto_step(host, mem, cur, 1)`（9997）。
- `aot/lift_abi.cpp:protoStepOnce`（1093-1160）：40 B 同步 → `lookup(cur)` → `fn(&cpu, mem, cur)`，
  返回后 `cpu.eip = next`（1146）；miss ⇒ `kProtoNotDispatched`（响亮停）。
- 入口（C++）：`proto::callGuestSync`（`aot/lift_abi.cpp:1525`）← `dispatchWndProcSync`
  （`win32-shim/user32_window.cpp:146`）← `shimDispatchMessageA`（:945）。
- **本趟已排除**：`shimDispatchMessageA` 在 info 级打 `[msg] dispatch msg=…`（user32_window.cpp:937），
  而 m3 日志 `[msg]` = **0 行**（`[shim]` = 35 行）⇒ DispatchMessageA 没被调用。

### 8) 有没有"D 体**直接** call `lift_cc_*`"？

- **没有。** `emitCall` 在 `dabi_` 时第一行早退到 `emitProtoCall`（5619-5625）；`emitTailCallTo` 在
  `dabi_` 时改成 `emitProtoHandoff`（5122-5125）。D 体里不存在 `%cpu`，生成期也发不出 `i32 @lift_cc_*`。
- D 体唯一的宿主调用面：**D→D**（`@g_<t>_s`）、**壳**（`@shim_p0_*`）、**助手**
  （`@lift_proto_*`，canonical↔cpu）、**`@lift_call_guest_sync`**。

### 读数（2026-12-14，本机）

```bash
cd .tmp/v13-full/split1
grep -c 'call i32 @lift_cc_'       lift_aot.ll   # 19521
grep -c 'tail call i32 @lift_cc_'  lift_aot.ll   # 3380
grep -c 'call i32 @lift_dyn'       lift_aot.ll   # 3483
grep -c 'lift_cc_4EA519'           lift_aot.ll   # 1（只有 define；没有调用点）
```
`lift_cc_459F40` 自己（`lift_aot.ll:1238214..`）的环外入口：`456C90 / 459A20 / 459C50 / 508B27 /
4E6DB8 / 408050 / 4745A0` 七个直呼目标 + 2 个 `@lift_dyn` 站点。

---

## Q3 · 9 槽里 `eax`/`ecx` 是怎么过去的

### 槽布局

- `%st` = `LiftRegs`：`r[0..7]` @0..28 = **EAX ECX EDX EBX ESP EBP ESI EDI**，`eflags` @32，`eip` @36
  （`aot/lift_abi.h:67-74`；`aot/guest_state.h:20` 的 `GuestRegs` = 40 B，`kSyncBytes` = 40）。
- `ecx` = **槽 1**（偏移 +4）。

### 谁写哪几槽（**逐槽口径**）

| 出口 | 文件:符号 | 写 canonical 的槽 |
|---|---|---|
| D 体 HANDOFF | `lift_gen_emit.cpp:emitProtoHandoffImpl`（5149-5154） | **全部 9** + eip=target |
| D 体停机 | `emitProtoStop`（5211-5218） | **全部 9** + eip（fault 类先 `@lift_proto_fault_commit`） |
| D 体 `ret` status==0 | `dabiCommitAndReturn`（10194-10200） | **只写 eip** |
| D 体 `ret` status!=0 | `dabiCommitAndReturn`（10202-10236） | `protoLiveOutSlots()`（closure = **全 9**，10158-10167）+ eip |
| thunk status==0 | `emitProtoThunk`（10306-10316） | `outs`（closure = **全 9**） |
| wrapper 入口 | `emitProtoWrapper`（10355-10361） | `%cpu` → `%host` **全 9** |
| wrapper 四出口 | `emitProtoWrapper`（10382-10459） | `%host` → `%cpu` **全 9** + eip |
| 壳调用点 | `emitProtoCallShell`（5535-5601 / 5590-5613） | 调用前 **全 9**；status 0 从 `%ShimOut` 取回 **全 9**；非 0 从 canonical 取 **全 9** + eip=next |
| D→D 调用点 | `emitProtoCall`（5253-5273） | **0 槽**（payload 走 `%g_in` / `%g_out`） |
| U-ABI 体 | `flushRegs`（2900-2917）+ `emitCall`（5752） | **只写 dirty 槽**；块出口 mask 恒 0xFF（`GPR_LIVE_FLUSH` 默认 OFF，`options.cmake:33`；`blockExitGprMask` 2986-3000） |

### "只写部分槽 / 复用 GEP 没落盘"的审计

1. **`dabiCommitAndReturn` status 0 只写 eip**：前提是"后续有人把 live-out 写回 canonical"——
   closure 里由 **thunk 的全 9 槽** 兜住（`protoLiveOutSlots` 对 closure 恒 9）。⚠ 只在 closure
   （`lift_gen.cpp:4295/4342`，`eas.size()>1`）成立；非 closure 时 live-out 是"写过才写"，
   D→D 的"字段号=槽号"约定也会失效（`%g_in` 不是 9 字段 ⇒ `insertvalue …,8` 越界 ⇒ 构建期红，
   **不会静默**）。
2. **`flushRegs` 只写 dirty**：块入口 seed 的槽是 clean ⇒ 不落盘。这条的兜底是 JOIN B 的 `esc`
   不动点（`lift_gen_emit.cpp:1653-1682`）：`if (wf.obs_all) e |= (0xFF & ~wf.predef)` ⇒
   "块内第一次宿主调用/停机之前读到的旧值"必须由前驱物化。`GPR_LIVE_FLUSH=OFF` 时 mask 恒 0xFF，
   不存在"被过滤掉的 store"。
3. **`st_gep_` 缓存**：只活一个块（`stGep` 2818-2826；`invalidateRegs` 2929；HANDOFF 5148/5187 清）。
   跨块复用 = 不支配 SSA ⇒ clang 硬红，**不是静默**。
4. **D→D 站点前 0 canonical**：生成期机器判据（5246-5251，`st_store_lines_`/`st_gep_lines_` 增量）；
   碰到就 `fail()`。⇒ 这条缺口是**被守住**的。

### 特别看 `ecx`：`0x45A540` 是 `__thiscall` 吗？

- `sub_459F40`（0x459F40）的入口是 `mov ebx, ecx`（`.lst:0x459F54`），函数体全部用 `[ebx+…]`：
  **`this` 入口在 `ecx`，之后常驻 `ebx`**（IDA 的 `__thiscall` 形状）。
- 0x45A540 是 `call ??_U@YAPAXI@Z`（0x45A53B）的 **resume**；此时 `this` 在 **ebx（槽 3）**，
  `ecx` 是临时值。块尾 `jnz` 落到 0x45A56F，那里 `mov ecx, ebx` 再 `call sub_4745A0`。
- IR 是**显式**写槽，不靠"其它槽"：
  ```
  lift_aot.ll:1245048-1245056（bb_45A56F）
    store i32 %t5443, ptr %st+4     ; %t5443 = load %st+12（ebx）  ⇒ slot 1 = this
    store i32 %t5484, ptr %st+16    ; esp（push 之后）
    store i32 4564342, [%mem + (%t5467-4)]   ; 返回地址 0x45A576
  ```
- ⇒ **"ecx 没进 canonical"在这个站点不成立**：slot 1 由这个块自己写。若现场 `ecx=0`，只可能是
  **(i) ebx 本身就是 0**（那 0x45A540 的 `mov [ebx+584h],eax` 会先在 0x584 炸，**不是 0x55B**），
  或 **(ii) 之后被嵌套路径改写**（本现场的 `ecx/ebx=0` 是"最后一次 flush 的 canonical"，
  不是 fault 指令的操作数——见 Q4-C6）。
- 结论：**不能拿现场 `ecx=0` 指证这个站点的 9 槽交接漏了槽**。

---

## Q4 · 哪个缺口与现场最吻合（候选强度 + 需要的读数）

现场复述：`fault ea=0x0000055B`（未登记低页；**整份 `.lst` 里 `55Bh` 字面量出现 0 次** ⇒ 地址是算出来的）·
`block=0045A540` · `eip=004EA519`（= `_malloc` 根）· `eax=00FFFFFF ecx=0 edx=3 ebx=0` ·
`esi=00803CEC`（堆内）· `edi=0012F898`（栈内）· `esp=0012F86C` · `ebp=0012FA9C` · eflags=0x206。

**先把两条硬交叉对上（很强）**：`sub_4E7D0D = operator new(uint)` 的 D 体里有一条
**HANDOFF {0x40000000, 0x4EA519}**，且在它之前往 guest 栈写了 **ret=0x4E7D2C** 与 size：

```
lift_aot.ll:4251128-4251141（@g_4E7D0D_s，bb_4E7D24）
  store i32 5143852, [%mem + %t53]     ; 5143852 = 0x4E7D2C（_malloc 的返回地址）
  store i32 5154073, ptr %st+36        ; 5154073 = 0x4EA519（eip）
  %g_4E7D0D_out{status=0x40000000, detail=0x4EA519, 9 槽}
```
故障栈里 `[0012F8AC]=004E7D2C`、`[0012F8B0]=00000310`、`[0012F8B4]=00000310` **逐一对应**
（0x310 = 784，与块里两次 `push <size>` 的实参同值）。⇒ 崩溃发生在 **operator new → `_malloc` 这段**
（`_malloc` 拿到 `ret_ea=0x4E7D2C`）。这段的入口只有三个门：**派发**、**`lift_dyn`**、
**`lift_proto_step`**（`_malloc` 没有直呼点）；第三个已由日志 `[msg]`=0 排除（C5）。

### C1（**强**）环外直呼 / 尾调用 —— `block` 停在只做一次 call 的块

- **可观测症状**：`block_ea` = 最后一次 trampoline 派发（一个**只负责 call** 的块）；fault 在别的分量
  的 body 里；`eip` 是最后一次被写入 canonical 的值（HANDOFF 写 eip / wrapper `pd_handoff` 抄回 /
  `shims.cpp:753` 写 `ret_ea` / `lift_proto_step` 写 `next`）⇒ **`block ≠ eip`**。寄存器 = 最内层
  frame 最后一次 flush 的 canonical（**不是** fault 指令的操作数）。
- **环会看到什么**：末行 `ea=0045A540 src=lifted|shim|other`，**之后没有任何行**；
  你预期的 `4745A0` / `4EA519` **都不在环里**。
- **现场交叉**：`bb_45A56F` 的 IR 就是直呼（`call i32 @lift_cc_4745A0`，见 Q2-4）⇒ 这条边**若执行过**，
  第一跳就是环外。⚠ 它是 `jnz`（0x45A56D）的 fallthrough，`[ebx+54Ch]!=1` 时走 `bb_45A576`；
  栈上 `[0012F8D0]=0045A576`（`sub_4745A0` 的返回址）支持这条边**被执行过**，但不能当必然。
  `lift_cc_4745A0` 是 DABI 根的 wrapper（`@g_4745A0_s` 存在），而它的 D 体
  （`lift_aot.ll:1579067-1581537`）里**没有任何 guest call**（只有 `lift_tick_host` / `lift_proto_rep_bulk`）
  ⇒ 这一跳会正常返回 0x45A576，**到不了 `_malloc`**。
- **排除需要**：环里若出现 `ea=004EA519`（或任何 `47xxxx` 行）⇒ C1 的"末跳环外"不成立。

### C2（**强**）`_malloc` 那一跳：HANDOFF（派发）还是 `lift_dyn`（环外）

- **事实**：`_malloc` 在 `.ll` 里 **0 个直接调用点**；operator new 用 **HANDOFF** 进它。
- 若走 HANDOFF ⇒ 宿主必然派发 `ea=4EA519` ⇒ 环末行 **应是** `ea=004EA519`，`block=` 行也应是
  `004EA519`。**这与报告的 `block=0045A540` 不相容**：两条读数必有一条陈旧/错位。
- 若环里**没有** `4EA519` ⇒ `_malloc` 是 `lift_dyn` 命中进的（环外，不写 eip，`block` 不变）——
  但 operator new 的 IR 是 HANDOFF 而非间接调用；这条成立的前提是"当前这次 0x310 分配**不是**
  0x45A53B 那次"（0x310 的分配点可能不止一处）。需要用栈上的返回地址 0x4E7D2C + 调用者的
  返回地址（0x45A540? 0x45A576?）区分。
- **排除/确认需要**：环末行 + `lift_dyn` 计数 + 最后一个 shim（见摘要-3）。

### C3（**弱**）部分槽提交（`dabiCommitAndReturn` status 0 只写 eip）

- **症状**：下一个 callee 读到 stale GPR（典型 = `this`/参数变 0/旧值）；fault 落在 `[reg+disp]` 低页。
- **环**：不会产生"环外"指纹——它的出口是 `ret i32 next` 或 HANDOFF，**宿主一定派发下一块**，
  环里有一行，`block` 会更新。⇒ 与 `block=0045A540` 的现场**不吻合**。
- **现场交叉**：崩溃站点的 slot 1 是**显式 store**（Q3），而 `_malloc` 的实参 0x310 也与栈对上
  ⇒ 这条**解释不了**本现场；只有当环末行是 `4EA519`（派发进 `_malloc`）时它才重新进入候选
  （那时 stale 的可能是别的槽）。

### C4（**排除**）D→D 站点前的 canonical 访问

- 生成期硬判据 `st_store_lines_ != at_block || st_gep_lines_ != at_block` ⇒ `fail()`（5246-5251）。
  **不可能静默**，也不产生本现场的 `block≠eip`。

### C5（**已排除**）`lift_proto_step` / `callGuestSync`

- 需要 `DispatchMessageA`；它在 info 级打 `[msg] dispatch msg=…`，m3 日志 **0 行** ⇒ 不在栈上。
  （这条是用**现有日志**就能排除的，不需要等环。）

### C6（**诊断缺陷**，不是崩溃成因）`eip` 被当成"当前块的 EA"

- `core/fault_state.cpp` 的 `eip` 行注明「AOT: 当前块的 EA」；`fault_state.h` 的 `block_ea` 注释才是
  「当前派发块 EA」。在环外交接下 **eip 不是当前块**：它只是**最后一次被写入 canonical 的值**
  （`emitProtoHandoffImpl` 的 `%st+36`、wrapper `pd_handoff`、`core/shims.cpp:753`、`lift_proto_step:1146`
  都会写）。本现场 `block=0045A540` 与 `eip=004EA519` 并存就是反例。
- ⇒ 报告判读顺序应是：**`block` + 环** 为权威；`eip` 只当"最后一次 eip 提交"；
  `regs` 只当"最后一次 flush 的 canonical"（块内 SSA 值不在里面）。
- **还有一层是环结构上给不了的**：`block_ea` 只到"这一次派发的入口"。同一次派发内的**局部边**
  （`br bb_<EA>`）和**内联续接**（`s7_ok_*` / inline 子块）都不派发 ⇒ 从 0x45A540 到 0x45A6DC
  之间任何一块（含字体壳站点、`bb_45A576+`）在环里都**只有一个 0x45A540**。
  ⇒ "哪个局部块把控制交出去"这件事，环 + `block` 都答不了，只能靠 fault 时的指令归属
  （建议：dev 档在每条 guest 内存访问前把 `eip=insn.ea` 落盘，或加块内 `last_label` 槽）。

### 候选强度一览

| 候选 | 强度 | 与现场吻合 | 环的签名 | 需要的读数 |
|---|---|---|---|---|
| C1 环外直呼/尾调用 | **强** | `block≠eip`、第一跳 IR 直证 | 末行 `0045A540`，无 `4745A0`/`4EA519` | 环末行 + 最后 shim |
| C2 `_malloc` 的门 | **强** | 栈常量 0x4E7D2C / 0x310 逐一对上 | 有 `4EA519` ⇒ 派发；没有 ⇒ 环外 | 环末行 + `lift_dyn` 计数 |
| C3 部分槽提交 | 弱 | 本现场 slot 1 是显式 store | 一定会派发（环有一行、block 更新） | 环末行是否 `4EA519` |
| C4 D→D 前 canonical | 排除 | — | — | 生成期 fail 已守 |
| C5 `lift_proto_step` | 排除 | — | — | 日志 `[msg]`=0 |
| C6 eip 语义 | 报告缺陷 | `block≠eip` 即反例 | — | — |

### 环**不能**区分的那一层（下一步要补的读数）

直呼 / 尾调用 / `lift_dyn` 命中 / `lift_proto_step` **四者都是环外**：环只能告诉你"没有派发"，
不能告诉你是哪一扇门。要一次定位，建议（**只读审计建议，未改**）在同一个 fault dump 里再加一个
**"环外入口环"**（固定 32 项 `{kind, ea, src_ea}`：`kind ∈ {direct,tail,lift_dyn_hit,proto_step}`），
写入点就是 `lift_dyn` 命中、`lift_gen_emit` 的 `call i32 @lift_cc_*` 前后（或 wrapper 入口）、
`protoStepOnce` 命中；成本与现有环同量级，且只在 fault/停机时打一次。这比再加计数器更能回答
"谁把控制交给了 U-ABI 分量"。

---

## 命令与读数附录

### 环境 / 一致性

```bash
git log --oneline -3          # 111bd0ba 把派发环挂到 fault 报告 / 9af0ff6a / ebe3bced 派发环
git status --porcelain        # 空（审计期间另一个会话把 111bd0ba 提交了）
shasum -a 256 .tmp/v13-full/split1/lift_aot.ll   # 185,475,417 B（= m2/m3 构建用的那份，m2m3.md 报 536d7154…）
```

### Q1

```bash
grep -c 'skip 0x45A540' .tmp/v13-onmac/m2-full.build.log          # 0
grep -n  'skip 0x459F40' .tmp/v13-onmac/m2-full.build.log         # 328: x87 @ insn 0x45A149
grep -n  '0x00459F40' .tmp/v13-onmac/roots/prefix-3376.txt        # 932
grep -n  'LIFT_AOT_ENTRY(0x0045A540u\|LIFT_AOT_ENTRY(0x00459F40u' \
     .tmp/v13-full/split1/lift_table.inc                          # 9760 / 9721
grep -n  '0045A149' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 140982 fld dbl_51D7F8
grep -rn 'lift_proto_x87' apps/emulator-lift/src                  # 0（没有 D-ABI 的 x87 桥）
```
源码：`gen/lift_gen_emit.cpp:2102-2113`（skip 落点）、`:2313-2345`（整分量扫）、
`:10548-10598`（`x87` 判据）、`:10339-10344`（非 root 入口 → `@lift_old_`）、`:2115`（`has_old_body_`）。

### Q2

```bash
grep -c 'call i32 @lift_cc_'      .tmp/v13-full/split1/lift_aot.ll   # 19521
grep -c 'tail call i32 @lift_cc_' .tmp/v13-full/split1/lift_aot.ll   # 3380
grep -c 'call i32 @lift_dyn'      .tmp/v13-full/split1/lift_aot.ll   # 3483
grep -c 'lift_cc_4EA519'          .tmp/v13-full/split1/lift_aot.ll   # 1（define only）
grep -n 'call i32 @lift_cc_4745A0' .tmp/v13-full/split1/lift_aot.ll  # 2 站（其中 1245056 在 bb_45A56F）
sed -n '1244985,1245075p' .tmp/v13-full/split1/lift_aot.ll           # bb_45A540 / bb_45A56F / bb_45A576
```
开关默认（`apps/emulator-lift/cmake/options.cmake`）：`RESUME_TAIL=ON`:76 · `EDGE_TAIL=ON`:83 ·
`HOST_CALL_NONSTRUCT=ON`:95 · `GPR_LIVE_FLUSH=OFF`:33 · `GPR_SSA/JOIN=ON`:54/59（并有 `lift_gpr_defaults` 断言）。
`out/CMakeCache.txt` 同值（OFF 还原后的树仍是这些默认）。

### Q3

```bash
grep -n 'r\[8\]\|offsetof(LiftRegs, eflags)' apps/emulator-lift/src/aot/lift_abi.h   # 67-74（eflags@32）
grep -n 'struct GuestRegs' -A8 apps/emulator-lift/src/aot/guest_state.h              # 20
grep -n '0045A54[0-9A-F]\|loc_45A56F\|0045A576' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst | head
# 0x459F54 mov ebx,ecx（this）· 0x45A56F mov ecx,ebx · 0x45A571 call sub_4745A0
```

### Q4

```bash
# 现场（逐字）
LC_ALL=C awk '/=== guest memory fault ===/{p=1} p' .tmp/v13-onmac/m3-full.log | head -14
# 故障栈与 operator new 的常量对账：0x4E7D2C / 0x310
sed -n '4251010,4251145p' .tmp/v13-full/split1/lift_aot.ll | grep -n '4E7D2C\|5154073\|5143852\|310' 
# 0x55B 不是静态位移：整份 .lst 里 0 次
grep -c '55Bh' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst    # 0
# 排除 sync-call / proto_step：日志里没有 DispatchMessageA 的证据行
grep -a -c '\[msg\]'  .tmp/v13-onmac/m3-full.log                      # 0
grep -a -c '\[shim\]' .tmp/v13-onmac/m3-full.log                      # 35
```
命令/读数：`core/shims.cpp:753`（`cpu.eip = ret_ea`）· `aot/lift_abi.cpp:1146`（`cpu.eip = next`）·
`aot/aot_run.cpp:922`（`cpu_.eip = ea`）· `:1202/1222`（dispatch / `ea = next`）· `:775`（`block_ea=&ea`）·
`core/fault_state.cpp:77-88`（`eip` / `block` 两行）· `core/fault_state.h:40`（`block_ea` 口径）。

### 待取读数（本审计**没有**跑任何东西）

1. 派发环 fault dump（`111bd0ba` 已落地，重跑即得）——末行 `ea/src`、最后一个 shim、`lift_dyn` 计数。
2. 若末行是 `0045A540`：需要"环外入口环"才能定位到具体门（见 Q4 末段）。
3. `LIFT_PROTO_DABI_SHELL_ASSERT` / `LIFT_PROTO_DABI_TRACE` 只在重跑时才有意义；⛔ 本审计未启用。
