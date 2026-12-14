# D 体静态跨分量 `jmp`/`jcc`/fallthrough → 同帧真转移（最小设计）

- 日期：2026-12-14（+08:00）
- 审计 HEAD：`a12c313922e3e4f9329edcf6a6a4e4d3028b77e3`（`git status --porcelain` 空；`node tools/experience.mjs status` = INACTIVE）
- 边界：⛔ 未改产品代码、未构建、未跑游戏、未 commit；只读源码 / `.tmp/v13-full/split1/lift_aot.ll` / `.tmp/**`；只写 `.tmp/tail/**`。
- 静态读数口径警告：真实 ON 的 `.ll` 当前未留档；下文的静态站点数来自旧 ON `.tmp/v13-full/split1/lift_aot.ll`（D→U 之前，sha256 `536d7154…`，见 `.tmp/lookup-gap/plan.md:9-13`）。本审计重解析复现了官方口径的 `1,822` 处跨分量 `jmp`/`jcc`/fallthrough（`1,340` D-root 目标 / `482` 非 root 目标），检测 `pushValue` 的启发式在“内联非 root”桶差 ±1 处。**精确当前 ON 数字需要下一次留 `.ll` 复核。**

> 本文件只给设计；`## Q1`–`## Q4` 的“必须回答”逐条给 `文件:符号` + 行号 + 证据；实现步骤按可独立绿的提交拆。

---

## 结论摘要

- **推荐形状**：只在 `dabi_closure_` 的 D 体里，把静态跨分量 `jmp` / `jcc` 臂 / fallthrough 的三处出口改走 `emitProtoTailTransfer`：**目标 ∈ `proto_dabi_eas`（D root）**⇒ 同帧真调用 `@g_<t>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<t>_in)`，把 callee 的 `%g_<t>_out` 逐字段重装成 `%g_<caller>_out` 后 `ret`；**目标是非 root / U entry** ⇒ `call %GuestOut @lift_call_guest(%host, %mem, ptr @lift_cc_<owner>, target, %ret_ea)`，status 0 时**写 canonical.eip = next** 再返回 caller out。**先用静态 SCC 闸口保留 81 个环上 D-root 站点为 HANDOFF**（`musttail` 当前确实不可达，见 Q2）；其余 1,259 D-root + 482 非 root 可转。
- **改动面**：`apps/emulator-lift/src/gen/lift_gen_emit.cpp`（新增资格判定 + 发射函数；接 `emitEdge` / `emitJcc` 的 closure 分支 / `emitTerminator` 的 `Op::Jmp`；`emitProtoHandoff` 作为 fallback 保留）；`lift_gen_emit.h`（静态计数 / 可选诊断开关）；可选 `src/aot/lift_abi.{h,cpp}` + `src/entry/run_app.cpp`（`LIFT_PROTO_DABI_STATS` 的按来源 handoff 计数）与 `lift_tick_host` 的 guard 探针；**不改** U 体 ABI / canonical 布局 / D→D 直呼 / D→U 真调用。
- **最大风险与缓解**：最大风险**不是单纯的“多一帧”**，而是把 guest 的**跨分量循环**变成无界宿主递归：旧 ON 静态图里 `jmp`/`jcc`/fallthrough 转出的 D-root 边上存在 **19 个非平凡 SCC / 69 个节点 / 81 个站点（全部 D-root 目标，占 1,340 个 D-root 站点的 6.0%）**；把全部 D-root 目标都变成普通 `call`，执行到这些循环就会无界增长宿主栈。首提交用**静态环闸口**把这 81 个站点继续留作 HANDOFF；后续若允许把 D 体类型统一成全局 `%DIn`/`%DOut`，再用 `musttail` 回收这 81 个（并消除全部 D-root 尾转的宿主帧）。宿主深度必须用 guard-ON 构建量：**现有 I6 探针在 `lift_tick`，而 D 体自己的 tick 走 `lift_tick_host`（无探针）**；纯 D→D 嵌套不会被采样（只有进入 U/旧体后才由对方的 `lift_tick` 采到，那时已经多了一层），所以当前没有可靠的 D-ABI 嵌套深度读数。

---

## Q1 · 语义正确性：`jmp` 与 `call` 的尾转怎么表达

### 1.1 现状：跨分量出口在哪里发、`%ret_ea` 从哪来

**三个静态出口都落到 `emitProtoHandoff`：**

- `emitTailCallTo()`（`src/gen/lift_gen_emit.cpp:5193-5213`）是**唯一**的老形状尾调用发射点；在 D 体里它立刻收口到 HANDOFF：
  ```cpp
  // lift_gen_emit.cpp:5200-5203
  if (dabi_) {
      emitProtoHandoff(target);
      return;
  }
  ```
- `emitEdge()`（`:5052-5122`）是**fallthrough / 退化 jcc** 的出口：先做块出口，然后 closure 分支：
  ```cpp
  // :5059-5062
  if (dabi_closure_ && !localBlockEdge(ea)) {
      emitProtoHandoff(ea);
      return;
  }
  ```
  单根 D 模式另有 `:5072-5074`（不在本批范围）。
- `emitJcc()` 的 closure 分支（`:5952-6029`，实际块 `:5976-6003`）：非本地臂各自发 `bb_exit_<EA>_<n>`，`br` 之后逐块 `emitProtoHandoff(x.ea)`（`:5999-6002`）。`tailCallEdge()` 对 `dabi_closure_` 明确返回 `false`（`:4954-4966`，`:4956`），所以 D 体的 jcc 臂**不会**走 `emitTailCallTo`，只走这里的 HANDOFF。
- `emitTerminator()` 的 `Op::Jmp`（`:6055-6163`）：单元内 `br`（`:6123-6129`）；`mustDispatchAt` 钩子 ⇒ HANDOFF（`:6131-6136`）；跨函数尾调用路径 `emitTailCallTo`（`:6143-6148`）在 D 体里又收口成 HANDOFF（`:5200-5203`）；其余 D 体兜底仍是 HANDOFF（`:6151-6155`）。

**必须保持 HANDOFF 的站点（本批不动）：**

- 钩子：`mustDispatchAt`（`:2362`，`hook_eas`），`emitTerminator` 的 `:6131-6136`；`emitJcc` 的 `protoExitTarget` 会把钩子算作出口（`:4983-4986`、`:5984-5987`）；`emitEdge` 的 closure 分支也在钩子之前直接 HANDOFF。
- 动态目标：`Op::Jmp` 的间接形式在 D 体里直接 `fail("computed jump is out of scope")`（`:6060-6068`）；动态 `call` 的 HANDOFF 在 `emitProtoCall` 的 S5/D（`:5550-5582`，`:5580`）。
- 分量外 call-resume：D→D 在 `emitProtoCall` 的 `pd_d2d_ok`（`:5370-5377`，`:5376`）；壳在 `emitProtoCallShell`（`:5658-5665`，`:5664`）；D→U 在 `emitProtoCallGuest`（`:5754-5762`，`:5761`）。

**`%ret_ea` 的取值点：**

- `emitProtoWrapper()`（`:10604-10739`）在根入口只做**一次**：
  ```llvm
  ; lift_gen_emit.cpp:10639-10647（伪码）
  %esp   = load i32, ptr %cpu+16
  %ea_ptr = gep i8, ptr %mem, i64 (zext %esp)
  %ret_ea = load i32, ptr %ea_ptr
  ```
  然后 `:10648-10649` 用 `@lift_enter(ptr %host, ptr %mem, i32 %ret_ea, i32 %ea)` 交给 thunk；thunk（`:10539-10602`）的 `:10572-10574` 再把它当第三参传给 `@g_<root>_s`。所以 **D 体里的 `%ret_ea` = 本帧的返回地址**：根入口时由 wrapper 从 `[%cpu.esp]` 读出；D→D 调用时由 caller 的 `pushValue(ret)` 写入 guest 栈并作为参数传入（`:5333`、`:5342-5343`）。它是**入口时的一次取值**，不是运行期每次重读 `[esp]` 的值。
- D→D 调用点自己压返回地址：`pushValue(i32c(ret))`（`:5333`；实现 `:4501-4507`：`sub esp,4` + `store ret, [esp]`），然后**把常量 `ret` 当 callee 的 `%ret_ea`**（`:5342-5343`）。
- D→U 调用点同样先 `pushValue(i32c(ret))`（`:5523`），再 `emitProtoCallGuest(in, target)`（`:5525`），helper 收到的 `%ret_ea` 是常量 `ret`（`:5733-5735`）。
- **`jmp` 不压栈**：因此 tail transfer **不调用 `pushValue`**，直接把 caller 的 `%ret_ea` 作为 callee 的 `%ret_ea`。若 guest 在 `jmp` 前改过 ESP，`%ret_ea` 可能不等于当前 `[esp]`；这是**安全**的退化：callee 的 status 0 判据是 `ret_target == %ret_ea`（`dabiCommitAndReturn` `:10461-10466`）；不相等就返回 `BAIL|ret_target`（负 status），wrapper 的 `pd_bail`（`:10679-10697`）把 `status & 0x7fffffff` 当下一 EA 返回给宿主 —— 与 guest 那条 `ret` 的下一 EA 相同，只是少省一次 lookup。**不要为了“精确”在 tail transfer 重读 `[esp]`**：那会把一次 guest 内存读移到不同的点，可能引入新的 fault/时序差。
- 另一个安全前提：D 体**不从 canonical load 寄存器**。`loadReg` 在 `dabi_` 分支里用 `v1EntryValue` / phi SSA（`:2854-2881`），并且任何 helper 前 `syncBeforeHostCall()` 会物化**整份 9 槽**（`:2959-2983`，`:2966-2980`）；`emitProtoCallShell` 也先写 9 槽（`:5626-5630`）。因此绕过目标 root 的 wrapper、直接用 `%g_<t>_in` 传现场是成立的（与现有 D→D 直呼同一前提）。

### 1.2 目标资格（生成期判定，必须显式）

建议新成员函数 `protoTailTargetKind(ea)`，返回 `none / droot / uref`，判据顺序：

```
if ea == 0 → none
if mustDispatchAt(ea)          → none      // 钩子必须派发
if inShimPage(ea)              → none      // 桩页
if dropped_.count(ea)          → none      // 无块
if structure_.intrinsic_roots.count(ea) → none  // 内建根先保守保留（旧 ON 0 处）
if structure_.import_thunk_eas.count(ea) → none // 导入 thunk 保持 HANDOFF
if ir_target_.proto_dabi_eas.count(ea) → droot  // D root（同时应 ownerOf(ea)==ea）
if gpr_entries_.count(ea) && ownerOf(ea) != 0 → uref
else → none
```

- 这与 `emitProtoCall` 的 S5/B `dispatchable`（`:5496-5499`：`gpr_entries_ ∩ ownerOf ∖ dropped ∖ shim`）同源；`gpr_entries_` 是派发表入口集（含 D21 跳表 case），`entries_` 不是。
- **不需要** `selfStructured()` / `structuredRoot(owner)`：那是老 U-ABI「`ret` 能否当宿主 return」的证明（`:4949-4966`）。D-ABI 的返回语义由 `%g_out` 的 status/detail 承载，D→D 直呼（`:5319-5343`）也不看这两个谓词；D→U helper 已覆盖非 D-root/U entry。例外保留=上面 none 的几类。
- 目标在 `proto_dabi_eas` 但 `ownerOf(ea) != ea` 不应发生（root 自身是 owner）；如出现应当 `fail`（生成期不一致），不要悄悄落到 U 路径。
- 条件里的 `proto_dabi_eas` 必须是**过滤后**的集合（`emitBodies` 的 `proto_target`，`:11255-11314`）；否则会把已 skip 的 root 误判成 D root。
- `--proto-dabi-skip-unsupported` 的探测发射（`:11256-11313`）也走这份判据；探针失败/降级绝不能留下悬空的 `@g_<t>_s` 引用。

### 1.3 目标 = D root：IR 形状（普通 `call`，首提交用；环上站点除外）

caller 当前 SSA 的 9 槽 → 目标 `%g_<t>_in`；callee 的 out 原样重装为 caller 的 out（**字段 0=status、1=detail、2..10=9 槽**；两者是不同命名类型，不能直接 `ret` callee 的值）：

```llvm
; 进入某个 tail 出口块（jcc 臂 / fallthrough / jmp）
%in0 = insertvalue %g_<T>_in zeroinitializer, i32 %slot0, 0
... 9 条（slot0..8 从当前 SSA / loadReg）
%r = call %g_<T>_out @g_<T>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<T>_in %in8)

%st = extractvalue %g_<T>_out %r, 0
%dt = extractvalue %g_<T>_out %r, 1
%p0 = extractvalue %g_<T>_out %r, 2   ; ... %p8 = ..., 10
%o0 = insertvalue %g_<C>_out zeroinitializer, i32 %st, 0
%o1 = insertvalue %g_<C>_out %o0, i32 %dt, 1
... 9 条 insertvalue（%p0..p8 放 2..10）
ret %g_<C>_out %o10
```

- **尾转语义**：caller 这一帧结束，所以 callee 的 `%g_<T>_out` 的 status/detail/9 槽原样成为 caller 的 out。**不要**再把 status 0 当“回到 caller 的某个本地块”（那是 D→D call 的语义）；这里没有 `resume`，没有 `br bb_<ret>`。
- 对 `status == 0`：callee 已经由 `dabiCommitAndReturn` 写了 canonical.eip = callee 弹出的目标（`:10470-10477`）；callee 的 out detail 也是 0。caller 的 thunk（`:10585-10593`）会负责把 caller out 的 9 槽写回 canonical（status 0 路径）；wrapper 的 `pd_ok`（`:10702-10719`）读 canonical.eip 返回。**D 路径不需要 caller 额外写 eip**。
- 对 `status != 0`（HANDOFF / BAIL / 停机）：callee 已经在自己的出口提交 canonical（HANDOFF 的 `emitProtoHandoffImpl` `:5223-5268`；BAIL/停机的 `dabiCommitAndReturn` `:10479-10513`、`emitProtoStop` `:5270-5313`）；原样上抛 status/detail/9 槽即可（与 D→D 的 `pd_d2d_esc` `:5388-5406` 同形）。
- 与现有 D→D 直呼的差别只有两点：D→D **压返回地址 + 继续本地块**；tail transfer **不压返回地址 + 结束本帧**。两者都直接 `call @g_<t>_s`。
- `%st_gep_` 缓存必须在每个出口块之后清掉（`emitProtoHandoffImpl` 的 `:5228` / `:5267` 已有前例）；否则“同一分支的两个兄弟出口块”会引用不支配的 GEP（`:5264-5266` 的历史实测）。

### 1.4 目标 = 非 root / U entry：IR 形状（复用 `@lift_call_guest`）

与 `emitProtoCallGuest()`（`:5709-5783`）同一 helper：

```llvm
; 先物化当前 9 槽到 canonical（helper 入向只拷 36 B canonical）
call void @lift_tick_host(...)        ; ← syncBeforeHostCall() 里可能发的 tick（若挂账）
store i32 %slot0, ptr %st+0 ... 9 槽  ; syncBeforeHostCall():2966-2980

%r  = call %GuestOut @lift_call_guest(ptr %host, ptr %mem,
                                      ptr @lift_cc_<owner>, i32 <target>, i32 %ret_ea)
%st = extractvalue %GuestOut %r, 0
%nx = extractvalue %GuestOut %r, 1
%p0 = extractvalue %GuestOut %r, 2 ... %p8 = ..., 10

; ★ U 体的 ret 不更新 cpu.eip；helper 出向把 cpu 的 40 B 拷回 canonical（含陈旧 eip）。
;   caller 若 status 0 返回，wrapper 的 pd_ok 会读 canonical.eip（:10712-10718）⇒ 必须写。
%eip_ptr = getelementptr i8, ptr %st, i64 36
store i32 %nx, ptr %eip_ptr, align 4

; helper 只返回 {0, kProtoHandoff}；status 0 时 detail 用 0（与 dabiCommitAndReturn 同口径）
%is0 = icmp eq i32 %st, 0
%dt  = select i1 %is0, i32 0, i32 %nx
%o0  = insertvalue %g_<C>_out zeroinitializer, i32 %st, 0
%o1  = insertvalue %g_<C>_out %o0, i32 %dt, 1
... 9 条 insertvalue（%p0..p8 放 2..10）
ret %g_<C>_out %o10
```

- **`@lift_call_guest` 契约**（`src/aot/lift_abi.cpp:1173-1203`）：入 36 B（**不拷 eip**，`:1174-1176`）；`fn = @lift_cc_<owner>`，不查派发表；出 40 B（`:1195-1196`）；`next == ret_ea` ⇒ `{0, ret_ea}`，其余一切（含 `kLiftHalt` / SEH）⇒ `{kProtoHandoff, next}`（`:1198-1199`）；**不返回 status 3**。所以 status 只有 0 / `0x40000000` 两档，`select` 足够。
- **必须写 canonical.eip = `%nx`（独立于 `emitProtoCallGuest` 的现有行为）**：U 体的 `emitRet`（`:6031-6053`）只 `ret i32`，不写 cpu.eip；helper 把 cpu 的 40 B 拷回 canonical 时 eip 是陈旧的。对 tail transfer 而言 status 0 会直接经 caller 的 wrapper `pd_ok` 返回 canonical.eip。写 `%nx` 同时覆盖 status 0（`%nx == %ret_ea`）和 HANDOFF（`%nx` 是 next，等价于旧 `emitProtoHandoff` 写的 eip=target）。⛔ 不要因此顺手改 `emitProtoCallGuest` 的 esc 臂（本批保持 D→U 不变）。
- `syncBeforeHostCall()`（`:2959-2983`）必须在 helper 前调用：D 体 canonical 在块出口不物化（`flushBlockExit` 对 `dabi_` 直接 return，`:3055-3058`），helper 入向拷贝的是 canonical。`emitProtoCallGuest` 的 `:5730` 就是同一条纪律。exit 块在分支点前已经 `flushTick`，所以 `syncBeforeHostCall` 的 tick 通常为空；不要省略（它负责整份 9 槽）。
- helper 之后**不更新 `reg_cache_`**：tail transfer 的下一句是 `ret`，没有本地续接；直接构造 out 即可。
- 目标 `ownerOf(target) != 0` 由资格判定保证；helper 自身的 `fail` 前置（`:5716-5728`）继续作为第二道防线。

### 1.5 `jcc`：taken 臂 / not-taken 臂与“两个出口 ret 同一个 out”的冲突

- 现状 closure `emitJcc`（`:5976-6003`）对两臂**对称**：`labelForArm(ea)` 若不是本地块、但是 `protoExitTarget`（入口/dropped/钩子），就分配 `bb_exit_<EA>_<n>` 并加入 `exits`；否则 `fail`（`:5990-5992`）。两个臂都可能是非本地出口，也可能是“一个本地、一个出口”。
- 改造后：每个**可尾转**的臂各自得到独立的出口块（建议命名 `bb_tail_<EA>_<n>`；与保留 HANDOFF 的 `bb_exit_<EA>_<n>` 区分，便于形状测试与 `--verify-split`）；本地臂仍是 `%bb_<EA>`，`br i1 cond, label ..., label ...` 的选择不变。taken / not-taken 没有语义差别——guest `jcc` 的两条边都是 `eip := target`，不压栈。
- **没有“两个出口 ret 同一个 `%g_<C>_out`”的 SSA 冲突**：`%g_<C>_out` 是**类型**不是值；每个出口块各自 `extractvalue` callee 的 out、各自 `insertvalue` 出新的 `%g_<C>_out` 并 `ret`。分支点的 SSA 值（条件、9 槽）支配两个出口块；唯一要守的是**不要跨兄弟块复用 `%st` GEP 缓存**（清缓存，见 §1.3 的 `:5228`/`:5267`）。
- 如果两臂都可尾转：两个出口块分别 `call @g_<T1>_s` / `call @g_<T2>_s`（或 `@lift_call_guest`），各自 `ret %g_<C>_out`；没有 phi、没有 merge 块。若一臂本地、一臂尾转：本地臂 `br bb_<fall>` 参与原有 phi（`noteGuestEdge` 已在 `:5996-5997` 做）；尾转臂不登记本地边、也不产生 phi incoming。
- 退化 `jcc`（target == fall）在 `:5955-5958` 走 `emitEdge(target)`，因此自动被 §1.1 的 `emitEdge` 改造覆盖（它到底算 jmp 还是 fall 只影响计数桶）。

---

## Q2 · 宿主栈深度（最大风险）与 musttail 核实

### 2.1 先给“现状”读数：I6 探针对 D-ABI 是盲的

- `LIFT_AOT_HOST_DEPTH_GUARD` **缺省 OFF**（`cmake/options.cmake:94-96`）；CMake 只在 guard ON 时把 `LIFT_AOT_HOST_DEPTH_GUARD=1` 编进 `aot` / `entry`（`src/CMakeLists.txt:309-310`、`:362-363`），并注册 `lift-aot-host-depth`（`CMakeLists.txt:2114-2132`）。
- 探针在 `lift_tick`（`src/aot/lift_abi.cpp:159-192`；`lift_tick` 的 probe 在 `:214-225`）。**但 D-ABI 的 `flushTick()` 发的是 `call void @lift_tick_host(ptr %host, i32 N)`**（`lift_gen_emit.cpp:6177-6187`，dabi 分支 `:6179-6187`），而 `lift_tick_host` 只有 `h.cpu->insns += n`（`lift_abi.cpp:1057-1061`），**没有探针**。
- ⇒ 缺省 guard-ON 构建的 `host-depth: max=`（`aot_host.cpp:638-653`）**不覆盖纯 D→D 嵌套的 tick 点**：D 体内部的块边界走 `lift_tick_host`（无探针）；只有从 D 体调到 U 体 / 旧体（`@lift_old` / U 分量）后，对方的 `lift_tick` 才会带探针被调用（此时已经叠了 D 层）。因此不能把现有读数当成 D-ABI 的最深链上界。`--host-depth` CLI 参数不存在；现有入口只有 `LIFT_AOT_HOST_DEPTH_LIMIT`（`aot_run.cpp:83-90`、`:735-766`）和上面的 CMake option。
- 历史读数是别的 shape，不能当 D-ABI 结论：`.tmp/aot-hostcall/REPORT.md:203-218` 的 guard-D = **56,448 B** / guard-E、OFF = **2,144 B**（limit 1 MiB，max EA 004E4C0C 等；报告自己声明“guard 会去掉 `--tick-inline`，是另一种生成形状”）；`.tmp/aot/hostcall-gate.md:208-209` 引用的 boot 60 帧 = **1,472 B**。这些只给量级，不是 D-ABI 闭包的深度。

**所以 Q2 的“怎么量”**：

1. 把 `lift_tick_host`（或 D 体每个 helper/transfer 入口）在 `#if LIFT_AOT_HOST_DEPTH_GUARD` 下也接上 `lift::hostCallDepthProbe(cpu->host_call_depth, LIFT_HOST_FRAME_ADDRESS(), cpu->eip)`；`ProtoHost/HostCtx` 的 `cpu` 指针已存在（`lift_tick_host` 已经解引用它）。这是**guard-only 的诊断改动**，缺省 OFF 不改变产品 `.ll` / `__text`。
2. 用 `-DLIFT_AOT_HOST_DEPTH_GUARD=ON` 构建，跑 boot-240 + 一条长帧 route（如 `.tmp` 里现有的 save23/FIELD 配方），读 `host-depth: max=... limit=... EA=...`（`aot_host.cpp:648-653`），P0 前后各一次；`max` 逼近限制/出现 `_Exit(70)` 就是红。
3. 也可把 `LIFT_AOT_HOST_DEPTH_LIMIT` 设低（如 64 KiB）做“响亮停”的快速定位，但 **max 读数**仍要看上面的 readout。

### 2.2 静态图：不是线性链风险，而是**环**

用 `python3 .tmp/tail/analyze_ll.py` / `analyze_sites.py` / `analyze_graph2.py` / `analyze_full_cycles.py` 重解析旧 ON `.ll`：

- 旧 ON 静态：`2,635` 个 D root；静态 HANDOFF（status 常量 `0x40000000`）`3,669`（jcc `1,251` + inline `1,784` + resume `380` 等；动态 detail `254`）。
- 其中跨分量 `jmp`/`jcc`/fallthrough：`1,822` = jcc `1,251` + 内联 `571`；目标 `1,340` D root（jcc `987` + inline `353`）/ `482` 非 root（jcc `264` + inline `218`）。
- **把 D-root 目标的 `jmp`/`jcc`/fallthrough 变成普通 `call` 后**，在 D-root 静态转移图上得到：
  - **19 个非平凡 SCC**（强连通分量），**69 个节点在环里**，**81 个站点**位于环上边（`65` 个 jcc + `16` 个 inline；**全部是 D-root 目标**；`81 / 1,340 ≈ 6.0%`）。
  - 最长无环凝聚链（condensation longest chain）= **17** 个 D-root 节点；最大出度 `12`。
  - 把 D→D 调用、D→U 静态 guest-call 转成的 helper 调用、U 体正常调用、wrapper/thunk 全部加进同一张正常调用图（`analyze_full_cycles.py`）：**新出现的环仍然只有这 19 个 SCC / 81 个站点**；旧图已有 1 个 U-only SCC（`lift_cc_47B590` ↔ `lift_cc_47BC80`，2 节点）与 10 个自环，不含新边。⇒ 就当前语料而言，**环闸口只挡新边即可**；这 81 个站点全 D-root。
  - 对照：**D 体静态调用图**（D→D 直接调用 `985` 处 + S5/B guest call `1,212` 处；不含新边）**没有环**（最长链 10）。所以“无环”不是既有安全假设；新引入的环是实打实的。
- 这不是说这些环一定会被执行；但静态上无法证明它们不可达，且它们是 guest 循环的可能性很高。**没有动态读数前，不能把“现在没炸”当判据**。用上述 I6 + 计数器确认。

### 2.3 为什么 `musttail` 当前不可达（核实结论）

- 当前 closure 的 D 体类型**按 root 命名**：`emitProtoSupport()` 为每个 selected root 发
  ```llvm
  %g_<EA>_in  = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }   ; :10018-10025
  %g_<EA>_out = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32 }
  ```
  `finalizeProtoV1()` 的函数签名（`:10769-10770`）：
  ```llvm
  define %g_<EA>_out @g_<EA>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<EA>_in %ins)
  ```
- LLVM 的**命名结构类型是名义类型**：`%g_A_in` 与 `%g_B_in`、`%g_A_out` 与 `%g_B_out` 即使字段逐位相同也不是同一类型。`musttail` 要求 caller/callee 原型匹配（并且调用结果必须在尾位置直接 `ret`）；当前两个 D root 的 return / 第四参类型不同，且 §1.3 的 out 包装让 call 不在尾位置 ⇒ **`musttail` 当前不可达，确认。**（设计文档 §4.7 也只说“v1 只有 live-in/out 结构逐字段相同的两函数可 musttail”，`docs/03-emulator/aot-function-abi-design.md:2030-2034`；它没有改命名类型。）
- **可达路线（后续提交）**：把 closure 的 D 体统一为两个全局类型（如 `%DIn = type { i32×9 }`、`%DOut = type { i32×11 }`），所有 `@g_<EA>_s` / thunk / D→D 调用点共用。然后 D-root 尾转可以直接：
  ```llvm
  %in = ... build %DIn ...
  %r = musttail call %DOut @g_<T>_s(ptr %host, ptr %mem, i32 %ret_ea, %DIn %in)
  ret %DOut %r
  ```
  不需要 out 包装，也没有宿主栈增长；`musttail` 还让环上的递归变成零栈。代价/待核：这是 D-ABI 内部 IR 形状的全局改动（所有 `%g_*_in/_out` 引用、thunk、D→D 站点、wrapper 的 out 构造），要重跑形状测试与 LTO；**44 B 结构返回在 SysV 上走 sret，`musttail` 与 sret 的组合要用最小 IR 夹具先核实**；split 下所有 D root 都在 part 0（见 Q3），原型匹配跨 part declare 也要核实。未在本只读审计中构建验证。

### 2.4 缓解方案的成本比较与推荐

| 方案 | 成本 | 收益 | 风险 |
|---|---|---|---|
| **A. 普通 `call` + 静态环闸口（首提交推荐）** | 小：生成器加 SCC 判定与一个站点集合；81 个站点保持 HANDOFF | 1,259 D-root + 482 非 root 站点转成同帧；环上 81 个不转 | 环上 81 个站点仍多 1 lookups/次（若它们是热循环，目标可能不达标）；普通 `call` 在无环 DAG 上最多 17 层（再加现有调用深度），仍需 I6 量 |
| **B. 统一类型 + `musttail`（后续推荐）** | 中到大：所有 D 体类型/签名/调用点统一；形状测试、LTO 重验；musttail+sret 核实 | 所有 D-root 尾转零宿主帧，环也安全；可回收 81 个站点 | 改动面大；`musttail` 在 LLVM 上必须直接跟 `ret` 且原型完全匹配；需验证 sret 与跨 part |
| **C. 同帧尾循环（不递归）** | 大：需要在稳定的 thunk/wrapper 里做 dispatch 循环；要有统一签名或 per-root switch + 类型擦除/重建；还要决定 status 0 / BAIL / HANDOFF / canonical 同步的收口 | 也可零增长、能处理环 | 复杂度高于 B；对首提交不是最小；不建议本轮 |
| **D. 不闸口，全部普通 `call`** | 最小代码 | 收益最大（若环未执行） | **不可接受**：19 SCC 的循环会变成无界宿主递归（栈溢出）；与“静默把 guest 循环变成 crash”风险不成比例 |

**推荐**：先做 **A**（首提交），同时保留 **B** 为下一提交；只有在 A 做完、计数器证明 81 个环上站点确实热且目标不达标，或深度读数需要，才做 B。**不要**做 D。

> 注：A 的 81 个环上站点如果只是冷路径，目标 ≤ OFF×1.10 可能仍可达；如果它们是热循环，`handoff_cycle_keep` 的动态计数会直接给出证据。不要把静态的 81/1,340 比例当动态收益比例。

---

## Q3 · split=8 的跨 part 可见性

### 3.1 现状（代码事实）

- **所有被选中的 D root 都被钉在 part 0**：`emitModuleSplit()` 的桶分配在 `lift_gen_emit.cpp:12098-12106`，先把 `ir_target_.proto_dabi_eas` 命中项全部 `buckets[0].push_back(idx)`，其余未选中分量才贪心分桶。
- support chunk（`%GuestOut` 类型、`@lift_call_guest` declare、`%g_<EA>_in/_out` 类型、`@lookup_entry` 等）只发一次，在第一个被选中 root 的 chunk 里（`emitProtoSupport()` `:10010-10091`；`%GuestOut` + declare `:10118-10127`；闭包类型 `:10018-10025`）。既然选中 root 全在 part 0，这些定义与所有 D 体同 part。
- **D→D 直呼已经引用 `@g_<target>_s`**（`:5319`、`:5342-5343`），目标必须是 `proto_dabi_eas` 成员；因此目标也在 part 0。本设计新增的 D-root tail transfer 用的是**同一类符号**（target ∈ 同一个集合），没有引入新的跨 part 引用面。
- **非 root / U 目标走 `ptr @lift_cc_<owner>`**：owner 可能在别的 part。`emitModuleSplit()` 的 `referenced` 扫描对每份 body 里的**任意** `@lift_cc_<hex>` 子串补 `declare i32 @lift_cc_<root>(ptr, ptr, i32)`（`:12132-12151`）；`ptr @lift_cc_<owner>` 是被扫描到的。declare 的签名与 U wrapper 定义（`emitProtoWrapper` `:10610`）逐字一致。已有 D→U `@lift_call_guest` 站点（`:5733-5735`）也是同一个 owner 指针；本次改动不扩大这个面。
- `@lift_call_guest` 本身的 declare 在 support chunk（`:10125-10127`），只需 part 0 有；C++ 实现是链接期符号（`lift_abi.cpp:1184`），不是本 part IR 定义。

### 3.2 判据与守卫

- **不需要按 split 加开关**：D-root 目标与现有 D→D 直呼同一个 part-0 不变量；非 root 引用与现有 D→U `@lift_cc_` 同一个 declare 扫描。按 split 禁用会毫无必要地丢掉 split>1 的收益。
- **需要加一个生成期不变量（可红）**：在 `emitModuleSplit()` 组装每份 `body` 后，扫描 `@g_[0-9A-F]+_s` 出现，并要求其函数名在本份 `defined` 集合里（或显式补 declare + 类型——但当前不变量下应恒在同份）。不在同份 ⇒ `fail("split: @g_<...>_s referenced in part N but not defined there; proto-dabi selected roots must stay in one part")`。这会防“分桶逻辑以后改坏时，`.ll` 里留一个未解析的 `@g_..._s`”。
- **split=1 是当前唯一可验收形状**：全闭包 `split=8` 仍被既有缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90` 挡着（空桶 `front()` 崩 + `part00` = 109,473,143 B ≫ 20 MB 上界；见 `data/requirements/01M9SFTCFTD7TTQQNJTBSMFPAT.md:29` 与 `.tmp/req-notes/full-closure-split8.md:11-44`）。本批先在 split=1 上做构建/指纹/读数；等 split=8 缺陷修好后再补验。**不要**把“split=8 未实测”误当成“需要在 split=1 永久禁用它”。
- 可选：若实施时不想同时碰 split，先把新 tail 站点限制为“target 与当前 component 在同一个 `proto_dabi_eas` 集合且无跨 part 引用”是多余的——集合本身保证同 part；真正需要的是上面的断言。

---

## Q4 · 守卫、计数器与目标

### 4.1 生成期硬判据 / 形状测试（能红的）

1. **资格与 fallback**：`emitEdge` / `emitJcc` / `emitTerminator` 在 `dabi_closure_` 下，若 `protoTailTargetKind(target)` 为 `droot`（且不在环闸口集合）或 `uref`，**必须**发 tail transfer；否则发 HANDOFF。实现上应在 `emitProtoTailTransfer` 内部对 `none` 返回 false，并且调用点**只在返回 false 时**落 HANDOFF；**不允许**“资格判断说可转、但发射分支悄悄落 HANDOFF”。可在发射后做 `fail` 计数断言（见下）。
2. **环闸口**（首提交 A）：在发射前（或发射后从 IR 文本/注释标记）计算静态转移图的强连通分量；只转换“源→目标不在同一非平凡 SCC”的站点；对于每个被判定为环上边的站点，保持 HANDOFF 并计入 `tail_skipped_cycle`。发射后断言：**任何已发射的 tail transfer 边都不在某非平凡 SCC 内**；若出现 ⇒ `fail`（点名 EA）。测试：合成两个 D root A/B 互相 `jmp`；断言两个站点都还是 HANDOFF（或若采用 B，则断言是 `musttail call` 且 IR 通过校验）。这个测试在 A 的闸口删掉/写错时能红。
3. **形状测试（纯文本，仿 `tools/test/du-call.test.mjs`）**：新增 `tools/test/tail-transfer.test.mjs`（或扩展已有形状测试）断言源码/生成 IR 形状：
   - D-root 路径：`call %g_<t>_out @g_<t>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<t>_in ...)` 后跟 11 个 `extractvalue` + 11 个 `insertvalue %g_<caller>_out` + `ret %g_<caller>_out`，且**没有** `i32 1073741824, 0` 在该出口块；
   - U 路径：有 `call %GuestOut @lift_call_guest(...)`、helper 前 `syncBeforeHostCall()` 的 9 槽 store、helper 后写 canonical.eip、status 0 的 detail=0 / 非 0 detail=next；
   - 反向断言：钩子/动态/`@lift_call_guest` 的现有站点/`emitProtoCallGuest` 的 esc 臂没有被改；`pushValue` 不出现在 tail transfer 块里（jmp 不压栈）。
   - 这类“源码形状”测试是源码级判据（不是运行期证明）；真运行期语义由下面的指纹与计数器兜。
4. **夹具/单位测试**：可在 `tests/proto_dabi.cpp` 的 G2（`lift_call_guest` 单测，`:96` 起假 callee，`:358` 起 G2）之外加一个小的 D-root 尾转恒等测试（callee 返回带哨兵槽的 out，caller 返回同值）；或新增 emit fixture 断言生成文本。夹具不能替代运行期 ON/OFF 指纹。
5. **语义指纹（ON vs OFF，boot-240）**：`exit`、`frames`、`stop @ <EA>`、arena 三元组、`table misses = 0` 逐位相同（基线见 `.tmp/measure2/report.md` / 本仓测量）；`table lookups == dispatch : lifted` 仍成立；`dispatch : shim` 不变。另跑一条非 boot 长帧 route（如 SAVE10 / FIELD）做指纹。
6. **钩子不静默失效**：`mustDispatchAt` 站点继续 HANDOFF；现有 `lift-gen-host-hook`（若当前名如此）与 `--verify-split` 的 `bb_exit_<EA>` 可派发判据（`src/gen/lift_gen.cpp:3718-3772`）保持绿。若新增 `bb_tail_` 标签，建议把同一“target dispatchable”判据也扩展过去（或让 tail 站点复用 `bb_exit_` 形状；推荐前者以便区分 HANDOFF）。
7. **I6 深度**（guard-ON 构建 + `lift_tick_host` 探针）：boot-240/长帧的 `host-depth: max=` 不超过约定上限（默认 1 MiB，80% 预警）；出现 `_Exit(70)` 即红。由于 D-ABI 当前没有探针（Q2），这条是**新增测量面**，不是既有回归。

### 4.2 计数器（建议；语义 + 递增点）

**A. 生成期静态计数（默认零运行期成本）**

放进 `GenEmitStats`（`lift_gen_emit.h:330-370` 一带），在 `emitProtoTailTransfer` / 资格判定处自增，随现有一致性报告打印（`finalizeProtoV1` 的 per-root 行 `:10806-10809` 或 `reportProtoDabiCoverage`）：

- `tail_transfer_droot_sites`：发射了 D-root 直呼的站点数（按 `jmp` / `jcc` / `edge` 可再分桶）。
- `tail_transfer_uref_sites`：发射了 `@lift_call_guest` 的站点数。
- `tail_skipped_cycle_sites`：因环闸口保留 HANDOFF 的站点数（首提交预期 81；若为 0 且没有 musttail，说明闸口没生效/语料变了，值得核对）。
- `tail_skipped_other_by_reason`：`hook` / `dynamic` / `dropped` / `shim` / `intrinsic` / `thunk`（可由现有 `proto_cross_exits_` 的文本升级，或单列计数）。
- 语义：这些是**站点数**，不是动态次数；用于证明形状覆盖与环闸口生效，不能当收益。

**B. 运行期按来源计数（opt-in）**

现有 `protoCount` / `LIFT_PROTO_DABI_STATS`（`lift_abi.cpp:936-950`、`:1016-1030`）以及 `ProtoDabiStats`（`src/aot/guest_state.h:121-166`）已经提供 opt-in 的原子计数与一次性打印（`run_app.cpp:2397-2432`）。建议：

- 给 `emitProtoHandoffImpl`（`:5223-5268`）加一个 `HandoffKind` 参数（默认 `Other`），并在**唯一 funnel** 处发：
  ```llvm
  call void @lift_proto_handoff(ptr %host, i32 <kind>)
  ```
  （在构建 out 之前/之后均可；必须在 `ret` 前）。运行时 helper 走 `protoCount` / 新计数器；只有 `LIFT_PROTO_DABI_STATS` 开时才写原子。**默认产品要不要发这个 call**：发的话每个 HANDOFF 多一次普通 call（与现有 `@lift_proto_d2d` 的先例相同）；若要产品零成本，加一个生成期开关（如 `--proto-dabi-handoff-stats`），只在诊断构建发。建议后者（形状差异由 CLI flag 显式进入，避免与产品读数混用）。
- `kind` 至少覆盖：`HOOK`、`DYN_CALL`、`RESUME_D2D`、`RESUME_SHELL`、`RESUME_DU`、`CYCLE_KEEP`、`STATIC_JMP/JCC/FALL`（若已转完应为 0）、`OTHER`；静态目标还可以带一个 `target_is_droot` 位（生成期已知），动态目标标记 `unknown`。
- 语义与递增点：
  - **`handoff_<kind>` = D 体经该来源返回 `kProtoHandoff` 的次数**（一次调用 = 一次“本帧放弃、交宿主”）。递增点=`emitProtoHandoffImpl` 的 helper 调用；与 `status = 0x40000000` 的 `insertvalue` 同站点。
  - **`handoff_total` = 所有 kind 之和**（也可另在 wrapper 的 `pd_handoff` `:10659-10674` 处加一个总计数器做对账；二选一，别重复计）。它不等于 `U = lookups - dispatches`：只有目标落到**非 D-root entry** 的 HANDOFF 才贡献 U（见下）。
  - **D-root 目标的 HANDOFF**（首提交环上 81 个站点）会进 `dispatches`（下一次是 D root entry），**不进** `U`；所以 `handoff_cycle_keep` 的 D-root 计数与 `U` 残差无关。别把 `handoff_total` 直接当 `U` 的解释项。
- **U 残差的完整解释（必须显式写进报告）**：
  - 记账关系：`U = lookups - dispatches` = 派发到**非 D-root entry**的次数。一次 D-root 目标的转换：旧路径有 `lookup(target) + dispatches(target)`，新路径两者都无 ⇒ **U 不变**；一次非 root 目标的转换：旧路径有 `lookup(target)`（无 dispatch），新路径无 ⇒ **U −1**。因此：
    ```
    lookups_after   ≈ lookups_now   − E_droot − E_uref
    dispatches_after ≈ dispatches_now − E_droot
    U_after         ≈ U_now          − E_uref
    ```
    其中 `E_droot` / `E_uref` 是成功转换且实际执行的 D-root / 非 root 站点动态次数（经环闸口的站点不计）。
  - 仅靠 `handoff_*` 计数**仍不能覆盖 U 的全部来源**（U 体的 `ret`/派发返回也可能产生 U 次派发）。若要逐项闭合 U，再在**派发环**加诊断计数：按“上一次派发到 D-root 还是非 D-root”二分（需生成一个 `@lift_proto_is_droot(i32)` 或等价判定；只在诊断构建启用），得到 `u_dispatch_after_droot`（由 D 体退出导致）与 `u_dispatch_after_other`（由 U 体/其它返回导致）。这是可选的第二层；首轮先用 `lookups` / `dispatches` 与按来源 handoff 计数看趋势即可。
  - 审计要求的 “`handoff_dyn + handoff_resume + 钩子`”：对应上面的 `DYN_CALL`、`RESUME_*`、`HOOK` 三类；它们都是 HANDOFF 来源。**加上 U 体返回**才是 U 残差的完整枚举；建议报告里写清这一点，避免把“残差没对上”误判成“P0 没覆盖”。
- **现有计数器不变**：`dispatches` 仍在 `lift_proto_host` 入口（`:1028`）；`d2d-calls/ok`（`:1071-1080`）仍由 D→D 站点调；`table lookups` 仍是 host 派发环的 `lookup`（`aot_run.cpp` / `aot_dispatch.cpp`）。本批不修改它们的语义。
- `proto-dabi` 打印行在 `run_app.cpp:2397-2432` 已有一次性汇总格式；新增字段追加在同一行/下一行，保持“一次性输出”口径（AGENTS §12.8-3）。

### 4.3 预期效果与复核目标

- 目标沿用父级：同一根集/配置，`table lookups` 的 **10 跑中位 ≤ OFF × 1.10 ≈ 2,470,000**（OFF 中位 `2,243,809.5`，见 `.tmp/lookup-gap/plan.md:183-188`）；`table lookups == dispatch : lifted`、`table misses = 0`、语义指纹（exit/frames/stop/arena/table misses）逐位一致。
- 首提交（A）预期：1,741 个可转站点实际执行为 `E_droot(环外) + E_uref` 时，`lookups` 按上式下降；`dispatches` 只按 `E_droot` 下降；`U` 只按 `E_uref` 下降。**不要把 `U` 不降当成 P0 失败**——D-root 目标转换本来就不改变 U 的定义（它们原本同时计 lookups 和 dispatches）。
- 如果目标未达且 `handoff_cycle_keep` 的动态次数大：81 个环上站点是嫌疑；转 B（统一类型 + musttail）或补一个尾循环。若目标未达而环计数很小：优先查是否 `E_uref` 太低（非root站点未执行）或剩余 HANDOFF 来源（`DYN_CALL` / `RESUME_*` / `HOOK`），不要把责任推给已被排除的 1,340 个 D-root 站点。
- 不以 `dispatches` 单独当收益判据（Q1 的记账关系说明它和 U 反向变化）；不以 `insns`/墙钟作本批判据（本机高负载 A/B 不可靠，AGENTS §12.6）。

---

## 实现步骤（按提交拆）

> 以下“独立绿”指该提交自己可以 build + 生成 + 语义指纹通过；不要求跑全量测试（AGENTS §18）。每个提交的验收命令只列该项的具名检查。

### 提交 0（可选，但建议先做）：诊断面（不改默认 IR 行为）

- 加生成期静态计数（`GenEmitStats` 字段 + 一次性报告）与 `@lift_proto_handoff(host, kind)` 的运行期按来源计数（**生成期开关关闭时不发 call**）；加 `lift_tick_host` 的 guard 探针（仅 `#if LIFT_AOT_HOST_DEPTH_GUARD`）。
- 文件：`src/gen/lift_gen_emit.h`（字段）、`src/gen/lift_gen_emit.cpp`（计数/可选 call/报告）、`src/aot/lift_abi.cpp`（helper + probe）、`src/entry/run_app.cpp`（打印）；若加生成期 flag，`src/gen/lift_gen.cpp` + `src/gen/CMakeLists.txt`（或复用环境变量）。
- 独立绿：OFF / ON 默认 `.ll` 形状与当前一致（无新 call / 无新 declare）；guard-ON 构建仍过；`lift-aot-host-depth` 仍绿；在现有 `LIFT_PROTO_DABI_STATS` 下能看到基线（P0 前 `handoff_*` 会显示现有 jmp/jcc/resume/hook/dyn 的真实分布，`table lookups` 不变）。此提交让“1.17M 残差”在 P0 前后都可解释，推荐先落。

### 提交 1：D-root 尾转 + 静态环闸口（首提交核心）

- `lift_gen_emit.cpp`：新增 `protoTailTargetKind` 与 `emitProtoTailTransfer`（D-root 分支先实现）；接入 `emitEdge`（`:5059-5062`）、`emitJcc` closure exits（`:5999-6002`）、`emitTerminator` 的 `Op::Jmp`（`:6143-6155` 前）；实现环闸口（站点集合/跳过）；`emitProtoHandoffImpl` 增加 `HandoffKind`（为提交 0/后续计数；默认 Other）。静态计数 + 环闸口断言。
- 未转：非 root/U 仍 HANDOFF（提交 2）。
- 独立绿：
  - `split=1` 生成：`specialized=2635 skipped=741 of 3376`，exit 0；`--verify-split`（`bb_exit_` 可派发）通过；
  - 新形状测试：无环 fixture 有 `call %g_<t>_out @g_<t>_s` + `ret`；环 fixture 两个站点仍 HANDOFF（证明闸口生效）；
  - boot-240 ON 语义指纹与基线逐位相同（exit/frames/stop/arena/misses）；`table lookups == dispatch : lifted`；`lookups` 下降（至少一个 D-root 热站点被执行时）；`handoff_cycle_keep == 81`（或实际静态数）且动态计数提供；
  - guard-ON（带提交 0 的 `lift_tick_host` 探针）读 `host-depth: max=` 不越限。
- 风险：如果环闸口的 81 个站点里包含当前 hot loop，`lookups` 可能降得不够；这正是提交 0 计数器的用途。

### 提交 2：非 root / U entry 尾转

- `emitProtoTailTransfer` 的 `uref` 分支：`syncBeforeHostCall()` → `call %GuestOut @lift_call_guest(...)` → 写 canonical.eip=`%nx` → status 0 detail 0 / 非 0 detail `%nx` → 重建 `%g_<caller>_out` 返回。
- 确认 `%GuestOut` / `@lift_call_guest` declare 的可见性（已存在，`:10018-10027`）；split=1 与（缺陷修复后）split=8 的 `@g_*_s` 同 part 断言。
- 独立绿：boot-240 指纹不变；`U = lookups - dispatches` 按 `E_uref` 下降；`handoff_*` 计数按来源可解释；形状测试（eip store / 9 槽 / status 映射）绿。

### 提交 3（可选，后续）：统一 D 类型 + `musttail` 回收 81 个环上站点

- 把 closure 的 per-root `%g_<EA>_in/_out` 改为全局 `%DIn/%DOut`（所有 D body / thunk / D→D / wrapper 的引用）；D-root 尾转改为 `musttail call %DOut @g_<T>_s(...); ret %DOut %r`；移除 D-root 边的环闸口（保留 `musttail` 形状断言与 IR 验证）；验证 sret/跨 part/LTO。
- 独立绿（若 LLVM 接受）：全部 D-root 站点的 `musttail` 形状测试通过；环 fixture 变成 `musttail` 且无栈增长；boot-240 指纹不变；`lookups` 进一步下降（回收 81 站点）；guard 深度下降/持平。若 musttail 因 sret/ABI 被拒，退到 C（尾循环）或保留 A 的闸口并把 81 站点登记为已知缺口。

---

## 命令与证据附录

### A. 现场与边界

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
git rev-parse HEAD          # a12c313922e3e4f9329edcf6a6a4e4d3028b77e3
git status --porcelain      # 空
node tools/experience.mjs status   # INACTIVE
```

本审计未改产品代码 / `out/` / `out-user/` / `data/**` / `docs/**` / `corpus/**`；除 `.tmp/tail/` 外未写盘；未构建、未跑游戏、未 commit。

### B. 源码定位（行号为 HEAD `a12c3139`）

```bash
rg -n 'emitProtoHandoff|emitTailCallTo|emitEdge\(|emitJcc|emitProtoCallGuest|emitProtoWrapper|dabiCommitAndReturn|emitProtoHandoffImpl' \
  apps/emulator-lift/src/gen/lift_gen_emit.cpp
# 关键位置：
#   emitEdge:5052-5122（closure 5059-5062）
#   emitTailCallTo:5193-5213（dabi_ 5200-5203）
#   emitProtoHandoff/Impl:5215-5268（status 5263；clear GEP 5228/5267）
#   emitProtoCall:5315-5407（pushValue 5333；D→D call 5342；resume HANDOFF 5376）
#   emitProtoCallGuest:5709-5783（sync 5730；call 5733-5735；status 0 5742-5749；resume 5761）
#   emitJcc:5952-6029（closure 5976-6003）
#   emitTerminator:6055-6163（Jmp 6060-6160）
#   dabiCommitAndReturn:10446-10537（status 0 eip 10470-10478）
#   emitProtoThunk:10539-10602；emitProtoWrapper:10604-10739（ret_ea 10639-10647）
#   finalizeProtoV1:10741-10810（define 10769-10770）
#   emitProtoSupport:10010-10091（类型 10018-10025；GuestOut declare 10125-10127）
#   split 桶:12098-12106；跨 part declare 扫描:12132-12151
rg -n 'lift_call_guest' apps/emulator-lift/src/aot/lift_abi.cpp apps/emulator-lift/src/aot/lift_abi.h
#   lift_abi.cpp:1184-1203（status 1198；出向 1196）
#   lift_abi.h:547-558
rg -n 'lift_tick_host|LIFT_AOT_HOST_DEPTH_GUARD' apps/emulator-lift/src/aot/lift_abi.cpp \
  apps/emulator-lift/src/aot/aot_run.cpp apps/emulator-lift/src/aot/aot_host.cpp \
  apps/emulator-lift/cmake/options.cmake
#   lift_tick_host:1057-1061（无探针）；tick 探针 lift_abi.cpp:159-192/214-225
#   guard 默认 OFF: cmake/options.cmake:94-96；limit 1 MiB: aot_run.cpp:83-90
```

### C. 静态解析与环证据（可复算；只读旧 ON `.ll`）

脚本都在 `.tmp/tail/`（本审计新写）：

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
python3 .tmp/tail/analyze_ll.py
python3 .tmp/tail/analyze_sites.py
python3 .tmp/tail/analyze_graph2.py
python3 .tmp/tail/analyze_full_cycles.py
```

关键输出（可复核）：

- `analyze_ll.py`：`D roots: 2635`；`static(any) handoff sites: 3669`（dynamic 254 / static 3415）；`graph nodes 2938 edges 3434`；`SCCs 2888 nontrivial 19 cycle nodes 69 self-loop nodes 0`；`longest SCC-condensation chain 20`（这是所有静态边，含 D→D / guest call）。
- `analyze_sites.py`：`static sites 3415`；`guest_call nonD 1212`；`inline Droot 353`；`inline nonD 219`；`jcc Droot 987`；`jcc nonD 264`；`resume Droot 363`；`resume nonD 17`（与官方 1,213/218 差 1 是 `pushValue` 检测启发式；D-root 的 1,340 不变）。
- `analyze_graph2.py`：`new jmp/jcc/fall -> Droot only: nodes=1343 edges=1223 SCCs=1293 nontrivial=19 cycle_nodes=69 longest_condensation_chain=17`；`old ON` 的 D→D direct call sites 在 D 体内 = **985**（另有 2,635 个 thunk→body 调用；官方“3,620”把它们合并计数）。
- `analyze_full_cycles.py`：`new jump edges on cyclic union SCCs: 81 {('jcc','Droot'): 65, ('inline','Droot'): 16}`；`union graph ... nontrivial 20 cycle nodes 81`（19 个新 SCC + 1 个旧 U-only SCC + 10 个旧自环；新边只在 19 个新 SCC 内）。**81 个站点全部是 D-root 目标。**

### D. 既有读数（不是本审计实测）

- `.tmp/lookup-gap/plan.md:9-21`、`:183-188`：ON `table lookups` 3,401,693.5 / dispatches 2,227,211.5 / U 1,174,482.0；OFF 2,243,809.5；目标 ≤ 2,470,000。静态 1,822（1,340 D-root / 482 非 root）。
- `.tmp/aot-hostcall/REPORT.md:203-218`：guard-D 56,448 B / guard-E & OFF 2,144 B / limit 1 MiB；不同 shape（有 `--tick-inline` 差异），只是量级。
- `.tmp/req-notes/full-closure-split8.md:11-44`、`data/requirements/01M9SFTCFTD7TTQQNJTBSMFPAT.md:29`：全闭包 split=8 因 `REQ-01M9SCS8AKZ550C33N1R0FNG90` 不可用（空桶崩 + part00 109 MB > 20 MB）。

### E. 待核（本审计未做，实施时必须补）

1. 当前 ON 的精确静态站点数（需要留一份当前 `.ll`；本审计用旧 ON 数据）。
2. `LIFT_AOT_HOST_DEPTH_GUARD=ON` 下 D-ABI 的真实 `host-depth: max=`（先给 `lift_tick_host` 加探针）。
3. 19 个 SCC 的动态执行频率（`handoff_cycle_keep` / 静态站点对应的计数器）；决定是否必须转 musttail。
4. `musttail` + 44 B 结构返回（sret）+ 跨 part declare 的 LLVM 可行性（提交 3 的最小 IR 夹具）。
5. split=8 在全闭包修复后的可见性复验（本批先 split=1）。
