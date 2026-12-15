# v13 S4b 只读设计：剩余回调生产者与回调 EA 入口面

- 日期：2026-12-15（win32；**只读**分析：未改产品代码、未构建、未跑测试、未 commit）
- 树：`E:\Projects\amayui-re` 与 `E:\Projects\amayui-re-dev`，两者 HEAD 均为 `105d6f5c`（`git status --porcelain` 均空）
- 范围：**不含** WndProc 家族 6 处（CreateWindowExA / DestroyWindow / ShowWindow / UpdateWindow /
  SendMessageA 及 DispatchMessageA 旧兜底，另一个 agent 在做）。只看
  font / DDraw / dshow / mesh / winmm / EnumSystemLocalesA 这 6 个生产者 + 回调 EA 入口面。
- 当前读数基线（现成产物/日志，不是本轮重跑）：
  - `proto-dabi: specialized=807 skipped=525 of 1332`；skip 直方图 `fs:/gs 234 · x87 152 ·
    S5: call site 91 · div/idiv 29 · D-D canonical 9 · atomic 4 · S5/B resume 1 · 其它 5`
    （`docs/03-emulator/v13/wndproc/impl-c1.md:112-128`）
  - `[shim-shell] slots=42`（C1 后；同文件 `:108-111`）
  - C1 ON split=8 boot-240：`sync-call=0 sync-call-ok=0 sync-call-stop=0`，font 回调 16 条
    （`.tmp/v13-wndproc/split8/boot240-on.log:262-263,3245`）
> **2026-12-16 入库追记**：本审计之后 U1（`3e2f3ef7`）已让 fs/gs 落地、`0x45EAC0` 成为 D 入口；U2（`cc196e82`）已把 font 生产者迁到同步调用（boot `sync-call=18/18/0`、SAVE10 `60/60/0`）。剩余 DDraw/dshow/mesh/winmm/locale 仍待入口面/扩根裁决；本文的旧读数 / 旧预期保留为当时记录。工作稿：`docs/03-emulator/v13/u2-font/`。

- 关键机制更正（先写在这里，下面反复引用）：
  1. **“不在 closure 根集” ≠ “不是分量”**。`0x43BEA0` / `0x4D5E40` / `0x4F80E0` / `0x47A1B0` 等
     已在派发表有 `LIFT_AOT_ENTRY(..., lift_cc_<EA>)` 行，是 soft-root **U 分量**（所以旧路
     `GuestCallStack::start` 能派发）；它们只是不在 `aot/closure.txt` 的 1,332 个**根**里，因此不在
     **D-ABI 选中集**（当前产品配置的 `--proto-dabi-file` 与 closure 根同集）。
     证据：`.tmp/v13-wndproc/split8/on-repro/lift_table.inc:7190`（43BEA0）、`:11884`（47A1B0）、
     `:22658`（4D5E40）、`:26602`（4F80E0）；`PIN_ROOTS 1332u` / `PIN_FUNCTIONS 8331u`
     （同目录 `lift_pin.h`）。
  2. `@lookup_entry` 只遍历 `ir_target.proto_dabi_eas`（= `--proto-dabi-file` 选中集），
     `lift_gen_emit.cpp:10336-10351`。选中一个非分量 EA 才会得到
     `not a component in this module`（`lift_gen_emit.cpp:11770-11773`）。
  3. 因此“让它成为 D 入口”的判据是 **被 D-ABI 选中 + 是分量根 + 发射器 specialized**；
     是否额外把它写进 `aot/closure.txt` 是“closure 根集 == D-ABI 选中集”这条现行治理口径的问题，
     不是 `@lookup_entry` 的技术前提（见 §2.2 的代价/裁决）。

---

## §1 剩余生产者清单与现状

| # | 生产者（文件:符号） | 回调 guest EA（来源） | closure 根 / D-ABI 现状 | 旧路（`start*` / `take_control` / 续延） | 能否只迁 shim |
|---|---|---|---|---|---|
| 7 | `gdi32_font.cpp:shimEnumFontFamiliesExA` `:538` | `proc` 运行期参数 `call.u32(2)`；引擎 = **`0x45EAC0`**（`closure.txt:431 # indirect-entry`） | **root=1；skip**：`fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0`（`on-repro-gen.log:132`） | `calls->start` 首个 `:667`、下一次 `:650`；`take_control=true :664`；`cleanup=4+call.stdcall_bytes`；续延 `:624`：EAX==0 停 + free(lf/tm) + result=0，否则 index++；完 -> free + result=最后一次回调 EAX，未完 -> 写下一 lf/tm 再 `start` | **否**：需 fs/gs 支持 + 宿主循环重写 |
| 8 | `ddraw.cpp:shimEnumDisplayModes` `:698` | `callback` 运行期参数 `argU32(call,4)`；引擎 = **`0x43BEA0`**（`ddraw.cpp:14` 注释；`.lst:93997`） | **root=0**；但派发表有 `lift_cc_43BEA0`（`lift_table.inc:7190`）；其 callee `0x43AFE0` 是 root（`closure.txt:352 # ida-fn-start`）且当前 **specialized**（不在 skip 直方图） | `calls->start` `:786`、下一次 `:774`；`take_control :784`；`cleanup=4+4*argc`；续延 `:755`：EAX==0 停 + free(desc) + result=kOk；否则 index++，完 -> free + kOk，未完 -> `fill` 下一 desc 再 `start`；回调返回 DDENUMRET（1 继续 / 0 取消） | **否**：需选中/根 + 重写为循环（+ 路由） |
| 9 | `win32-obj/dshow/guest_invoke.cpp:invokeGuest` `:53`；`graph.cpp:Graph::launch` `:488` / `continueChain` `:612` | **运行期** vtable 槽 `fn = rd32(this->vtable + off)`；19 个 `invokeGuest` 调用点（`graph.cpp:497-602`）；anchored 例：ReceiveConnection `0x4D0D00`、Ready/Pause/Run 等；完整并集见 §2.2 | **全部 root=0**（逐个：4D0D00/4D4730/4D1310/4D5860/4D5980/4D02B0/4D2C70/4D1060/4D30A0/4D3BB0/4CFCF0/4D5780/4CFD60 等）；均为分量/U 派发表项（`lift_table.inc` 有行） | `invokeGuest` 只铺帧 + tail 续延；`Graph::launch` 每次一个 `invokeGuest`，`continueChain` 决定下一步并返回；`quartz_video.cpp:297-298 finishGraphCall` 在 `suspended()` 时 `take_control=true`；结果在续延里取 EAX 写 `*result`；`callee_ecx=this_ea`（旧路） | **否**：且改动面最大（图/链状态机 + 多个 EA） |
| 10 | `d3dx9_mesh.cpp:startCallback` `:461`；`loadStep` `:738`；调用点 `:670/:702/:727`；`shimD3DXLoadMeshHierarchyFromXInMemory` `:1283` | 4 个 `ID3DXAllocateHierarchy` vtable 槽（vtable `0x526CD0`，`.lst:410371-410374`）：CreateFrame `0x47A1B0`、CreateMeshContainer `0x47A620`、DestroyFrame `0x479290`、DestroyContainer `0x47A220` | **全部 root=0**；均分量/派发表项（47A1B0 `lift_table.inc:11884`）。静态预期：`0x47A1B0` 字节含 `fs:0`、`0x47A620` 有 SEH（均需 fs/gs）；`0x479290`/`0x47A220` 无 fs/gs，调用 `sub_479FF0`/`sub_4792C0`（非 root，D→U 可走 `@lift_call_guest`）+ `operator delete` 目标 `0x4E6F18`（root，specialized） | `startCallback` `:461`：`calls->start(... loadStep)`；`loadStep` 状态机 `advanceForward`/`advanceRollback` 逐回调推进；`take_control :1470`；`stack_cleanup=4+call.argc*4`；返回 HRESULT（Create 检查 `hresultFailed`，Destroy 仅 warn 继续）；无 AOT 路由 | **否**：需选中/根（4 个）+ fs/gs（2 个）+ loader 循环 |
| 11 | `aot_winmm.cpp:AotWinmmRunner::run` `:170`；`win32-obj/winmm_context.cpp:WinmmContext::beginFrame` `:244` | `fire.proc` 运行期（`timeSetEvent` 的 `fptc`；`.lst:350140 push offset fptc`）；引擎 = **`0x4D5E40`**（`fptc proc near`，`.lst:350063`） | **root=0**；分量/派发表项（`lift_table.inc:22658`）。静态：无 fs/gs；4 条指令 `mov ecx,[ebp+10h]; call 0x4D4200; pop ebp; retn 14h`；`0x4D4200` 非 root（D→U） | **不走 `GuestCallStack`**：`beginFrame` 自写 5 参 + `return_ea=kTimerCallbackReturnEa`(0x7FFEF004，`core/x86.h:111`)；`run` 自循环到 `:204` 哨兵；回调内嵌套续延：`:213` 识别 `kContinuationEa` 调 `pumpContinuation`；`pumpSeh` `:112-114` 扫栈找 `kContinuationEa` | **否**（不是 shim）：需选中/根 + 第二上下文 runner 重写 + SEH 边界改登记 |
| 12 | `kernel32_string.cpp:shimEnumSystemLocalesA` `:789`，状态机 `startGuestCallback` `:716` / `finishGuestCallback` `:741` / `shimGuestCallbackReturn` `:761` | `callback` 运行期参数 `call.u32(0)`；引擎 = **`0x4F80E0`**（`LanguageEnumProc`，collapsed 0xC0，`.lst:384297`） | **root=0**；分量/派发表项（`lift_table.inc:26602`）。静态：无 fs/gs；但字节里有 **`call [0x51D094]` = kernel32!GetLocaleInfoA**（指令起 `0x4F8124`；IAT 槽见 `docs/03-emulator/residual-api/imports.md:338`），该槽**不在 42 个 shimShellMigrated 槽里** ⇒ 仅选中/加根后仍会 S5 skip；另有若干直接 call 本地函数 | 不走 `GuestCallStack`：`cpu.shim.callback` 单实例状态机；`startGuestCallback` 写注册表发号的 `lift!__guest_callback_return` 桩（`st.cont_ea`）并 `take_control=true`；回调 `ret` 到该桩后 dispatcher 调 `shimGuestCallbackReturn`；返回 FALSE 停止，否则铺下一帧；`finishGuestCallback` 填 `popped_bytes=st.cleanup_bytes`（`4+argc*4=12`）并 `call.result=1` | **否**：需选中/根 + **GetLocaleInfoA 入 shell** + 宿主循环 |

补充（每条都有证据）：
- `kTakeControlImports`（`lift_iat.cpp:51-62`）仍是这 10 个回调生产者的旧名单；其中上述
  `EnumFontFamiliesExA` / `EnumSystemLocalesA` 仍是 `modelled=false`，本批不改它（`Modelled` 只影响 U/结构建模，不影响 D 壳；见 `.tmp/v13-s4b/design.md §4.1`）。
- 所有回调 EA 都是运行期参数 / vtable 槽，构建期枚举不到“引擎今天给的值”；今天只锚了引擎当前值
  （font/DDraw/locale/winmm 各一个；mesh 4 个固定 vtable 槽；dshow 一组 vtable 槽）。若 guest 传了别的
  EA，`@lift_call_guest_sync` 会响亮停（`lift_abi.cpp:1525-1546`），不会静默回退到旧路。
- `DispatchMessageA` 旧兜底（#6）本轮不在范围；它不挡上述 6 个生产者（各自独立入口）。

---

## §2 回调 EA 成为 D 入口的前提

### 2.1 在 closure 但被 `fs/gs` 拒的（`0x45EAC0`）

**实际形状（`.lst` 149006-149112，EA 锚）**：
- 只有 `fs:`，没有 `gs:`：读 `mov eax, large fs:0 @ 0x45EACA`，写
  `mov large fs:0, eax @ 0x45EAE5`（建立 SEH 帧）与 `mov large fs:0, ecx @ 0x45EB8D`（拆帧）。
- 都是 **32 位内存操作数**（`mov eax`/`mov [mem],reg`），无 1/2 字节、无 8/16 字节、无 gs。
- 函数是 `__stdcall Proc(LOGFONTA*, TEXTMETRICA*, DWORD, int*)`，`retn 10h`；另有
  `push offset Proc_SEH`（0x45EAC5）与 `__unwind { SEH_45EAC0 }`，SEH handler 在
  `0x515560`（`.lst` 的 `FUNCTION CHUNK AT .text:00515560`，是 `0x45EAC0` 的函数块，
  不是独立根 / 独立派发表项；异常时 SEH 机制怎么到达这个 handler 属既有 SEH 路径，本轮未验证）。

**当前 D-ABI 拒因（读码）**：
- `protoDabiNeedsCpuReason` 对每个 insn 的三个操作数扫描，
  `op.kind==Mem && (op.mem.seg_fs || op.mem.seg_gs)` ⇒ 返回 `"fs:/gs: memory operand"`
  （`lift_gen_emit.cpp:11186-11190`）。该返回**不看 `closure` 参数**，即使闭包也拒；
  `run()` 在 `:11262-11268` 把它变成整函数 skip。
- 另外段寄存器**操作数**（`mov ax, fs` 这类，不是 `fs:` 内存）在 `dabiUnsupportedReason`
  `:2383-2386` 返回 `"segment register access is out of scope"`；当前直方图另有 1 个这种 skip。
  两者是不同形状，本次 `0x45EAC0` 只撞前者。

**发射器现状（fs/gs lowering 已存在，但只在 U 体）**：
- `FnEmit::eaOf` `:4447-4468` 已有 fs/gs 处理：`if (m.seg_fs || m.seg_gs)` 从
  `%cpu` 的 `x87l::kFsBase` / `kGsBase` 加载基址并加到 EA。偏移在
  `src/core/x87_layout.h:50-51`（`kFsBase=52` / `kGsBase=56`，与 `X86` 的 `offsetof` 有
  `static_assert`，`lift_abi.cpp:84-87`）。语义与 `X86::eaOf` 同源；**这条路径引用 `%cpu`**。
- D-ABI 体里**没有 `%cpu`**：specialized define 的签名是
  `@g_<EA>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<EA>_in %ins)`（`lift_gen_emit.cpp:11085`），
  prelude 只发 `%st = getelementptr i8, ptr %host, i64 0`（`:11099`），`%host` 是 `HostCtx*`
  （`ProtoHost.state` 在 +0；`HostCtx.cpu` 在 +272，`guest_state.h:102-111` 有 static_assert）。
- `HostCtx.state` 虽然是 272 B 的 `GuestState`（`guest_state.h:41-49`，`GuestState.s.fs_base`
  在 +52、gs 在 +56），但当前**只有 40 B `GuestRegs` 是活镜像**：`lift_abi.cpp:1256-1268`
  的 `lift_proto_shim_stub`、`callGuestSync` 的 `memcpy(&h.state,&cpu,sizeof(GuestRegs))`
  等都只同步 40 B；所以不能直接从 `%host+52` 读（会读到陈旧值）。

**最少改法（建议 A；两个选项需设计裁决）**：
- **A（最小、推荐）**：D 体的 fs/gs 基址从 `%host` 指向的 `HostCtx.cpu` 现读：
  `HostCtx*` +0 起是 state，+272 是 `X86*`（`guest_state.h:111`），`X86.fs_base` +52、
  `gs_base` +56（`x87_layout.h:50-51`）。在 `eaOf` 的 `m.seg_fs||m.seg_gs` 分支按 `dabi_`
  分叉：D 体发
  `%cpup = load ptr, ptr (%host + 272)` -> `load i32, ptr (%cpup + 52/56)` -> `add`；
  U 体照旧 `cpuGep(kFsBase/kGsBase)`。`h.cpu` 在每次宿主边界都指向活 `X86`
  （`callGuestSync` `lift_abi.cpp:1615-1616`；`lift_proto_host` `:1044`；
  `lift_proto_shim_stub :1267` 等已有 `h.cpu` 断言），且 `X86.fs_base` 始终是活值（D 体不能写
  段寄存器，仍被 `segment register access` 门拒绝）。只需把 `protoDabiNeedsCpuReason`
  的 fs/gs 拒绝在 `closure`（或统一有 `%host` 的 D 体）时放行，并给 `eaOf` 加这一条 D 分支。
  **代价**：D 体知道 `HostCtx.cpu` 的 +272 布局（已有 `static_assert` 契约；也可改成
  runtime helper，但会多一次宿主调用）。覆盖范围 = 所有 fs/gs **内存操作数**（1/2/4 字节；
  8/16/32 字节仍由 `dabiUnsupportedReason:268-269` 拒绝）；不覆盖段寄存器读写。
- **B（对齐 v14 268 B canonical，较贵）**：把 `HostCtx.state.s.fs_base/gs_base` 做成活镜像，
  在所有 host 边界加 8 B 同步（`callGuestSync`、`lift_proto_shim_stub`、`lift_call_guest`、
  `protoStepOnce`、`lift_proto_rep_bulk`、shim 壳 … 每处 2×40 B 的口径都要改），D 体 `eaOf`
  从 `%host+52/56` 读。与设计 §3.7 的 268 B canonical 方向一致，但触点远多于 A，且要把
  “40 B 活镜像”的读数/断言成批更新。
- **C**：把 fs/gs 基址加进 D-ABI 参数/`%g_*_in` — 会改所有 D 体与 thunk 的 ABI，不是最小改法。

**`0x45EAC0` 过了 fs/gs 之后还差什么（静态预期）**：
- 无 x87/SSE/div；无 computed jump；5 个直接 call 目标全部有闭包根且当前 specialized：
  `sub_40C210` / `sub_457B90` / `sub_45E6C0` / `sub_4E73EB` / operator delete 的本地目标
  `0x4E6F18`（所有 `closure.txt` root=1，均不在 skip 日志中）。所以 fs/gs 放行后**大概率直接
  specialized**（`<待核>`：需 ON 构建确认；`0x515560` 是同一函数的 chunk，不是独立根/派发表项，
  异常时如何进入现有 SEH 路径本轮未验证）。
- 它自己用 `fs:0` 建 SEH 帧；D 体支持后，这段写 TEB 的语义要由 `%host -> cpu.fs_base` 的活值
  保证；`Proc_SEH` 在 chunk 里，异常路径是否仍成立属 `<待核>`（本分析不模拟运行时异常）。

### 2.2 不在 closure 根集 / 不在 D-ABI 选中集的 EA

**逐 EA 的函数性证据**（`.lst` 行号/符号）：

| EA | `.lst` 证据（独立函数？） | closure 根 | 派发表/分量 | 若今天选中，静态预计 |
|---|---|---|---|---|
| `0x43BEA0` | `.lst:93997` `sub_43BEA0 proc near`；`push ebp/mov ebp,esp/mov ecx,ds:dword_55E1BC/add/pop/jmp sub_43AFE0`（`retn` 在 `0x43AFE0`，`retn 8`） | 否 | `lift_table.inc:7190` | 无 fs/gs/x87/SSE/call；尾跳到已 specialized 的 root `0x43AFE0`（D-root tail transfer；无回边，`<待核>` 环检查） ⇒ 预计 specialized |
| `0x4D5E40` | `.lst:350063` `fptc proc near`；6 条指令：`push ebp/mov ebp,esp/mov ecx,[ebp+10h]/call sub_4D4200/pop ebp/retn 14h` | 否 | `lift_table.inc:22658` | 无 fs/gs/x87/SSE；唯一 call 到非 root `0x4D4200`（D→U `@lift_call_guest`） ⇒ 预计 specialized |
| `0x4F80E0` | `.lst:384297` `COLLAPSED FUNCTION LanguageEnumProc(x)`（0xC0 B）；PE 字节 `64 A1/64 A3` 模式未出现；有 `FF 15 94 D0 51 00` = `call [0x51D094]`（指令起 `0x4F8124`） | 否 | `lift_table.inc:26602` | 无 fs/gs；但 `0x51D094`=GetLocaleInfoA 不在 42 壳槽 ⇒ 需把该槽入壳，否则选中后仍 S5 skip（另有本地直接 call） |
| `0x47A1B0` | `.lst:187967` `COLLAPSED FUNCTION`（0x6C B；IDA 符号错标为 `CheckStaticConstruction`，但即 vtable `0x526CD0` 槽 0 = CreateFrame） | 否 | `lift_table.inc:11884` | PE 字节 `64 A1 00 00 00 00` / `64 A3 ...` ⇒ `fs:0` SEH ⇒ 先撞 fs/gs skip |
| `0x47A620` | `.lst:188393` `sub_47A620 proc near`（CreateMeshContainer）；SEH `__unwind { SEH_47A620 }` | 否 | 分量/派发表（soft root） | 有 `fs:0`（3 处）⇒ fs/gs skip；需 fs/gs |
| `0x479290` | `.lst:186283` `sub_479290 proc near`（DestroyFrame）；`test esi; jz; mov ecx,esi; call sub_479FF0; push esi; call operator delete` | 否 | 分量/派发表 | 无 fs/gs；调用非 root `0x479FF0`（D→U）与 `operator delete` 目标 `0x4E6F18`（root/specialized） ⇒ 预计 specialized |
| `0x47A220` | `.lst:187974` `sub_47A220 proc near`（DestroyContainer）；结构同上，调 `sub_4792C0` + operator delete | 否 | 分量/派发表 | 无 fs/gs；同 0x479290 ⇒ 预计 specialized |

**dshow 的 EA 并集（不能只看 19 个调用点）**：
- `invokeGuest` 的 `fn` 是 `rd32(this_vtable + off)`（`guest_invoke.cpp:53-87`）；同一个逻辑步骤
  会因 `renderer_` / `source_` 对象不同而落不同 EA。从 `.lst` 的 vtable 可静态解出（例子）：
  - 渲染器 filter `0x52F43C`（`.lst:415703`）：`4D23F0/4D2410/487BC0`（QI/AddRef/Release）、
    `4CFCF0`、`4D5780`(Stop)、`4D5860`(Pause)、`4D5980`(Run)、`4D3BB0`(GetState)、
    `4CFD60`(SetSyncSource)、`4D30A0`(EnumPins)、`4D02B0`(JoinFilterGraph)
  - 源 filter `0x51D9A4`（`.lst:407392`）：同一组 QI/AddRef/Release、`4CFCF0`、**`4CFE70`(Stop)、
    `4CFF20`(Pause)、`4CFFF0`(Run)**、`4CFD30`(GetState)、`4CFD60`、`4D30A0`、`4D02B0`
    ⇒ 同一 `Stop/Pause/Run` 步骤因对象不同而落**不同 EA**。
  - IPin `0x52F57C`（`.lst:415788`）：`4D23F0/4D2410/487BC0`、`4D2C70`(Connect)、
    `4D0D00`(ReceiveConnection)、`4D1060`(QueryDirection)
  - IMemInputPin `0x52F53C`（`.lst:415770`）：`4D55E0/4D5610/4D5600`、`4D1250`、
    `4D1310`(NotifyAllocator)、`4D4730`(Receive)
  - IAsyncReader `0x51D95C`（`.lst:407374`）：`402970/402990/4D6E20`、`402C70/402DA0/403030/402EE0`、
    `403090`(SyncRead)、`4030C0`(Length)、`4030E0/403100`
  - CEnumPins `0x52F2C0`（`.lst:415603`）：`4D0460/4D04C0/4D04E0`、`4D2920`(Next)、
    `4D0510/4D0560/4D2870`
  - 合计约 **40 个** distinct EA（有些是共享 AddRef/Release，去重后仍远大于 19）。
  - 其中大量带 MSVC SEH `fs:0`：`4D0D00`/`4D4730`/`4D1310`/`4D5860`/`4D5980`/`4D02B0`/`4D2C70`/
    `4D30A0`/`4D5780`/`4CFD60` 已在 `.lst` 看到 `mov eax, large fs:0`；
    需在选中后逐个复核；无 fs 的一批（如 `4CFCF0`/`4D1060`/`4D3BB0`）可能先过。
  - **为什么不在根集**：这些 EA 只以 vtable 数据指针 / 运行期参数被引用，不在 census 的
    `call rel32` 目标里；closure_build 的派生根只有 pe-entry/call-target/indirect-entry（`:113-126`），
    不会从 `.data` vtable 反推函数起点。它们在 lift-gen 侧因数据指针/soft root 成了 U 分量，但不是
    closure 根 / D-ABI 选中项。

**把函数起点作为 closure 根：依据、机制、代价、裁决**：
- **依据**：以上 EA 全部是 IDA 的独立函数起点（`proc near` / `COLLAPSED FUNCTION`，不是函数中段、
  不是 `FUNCTION CHUNK`）。因此把它们加入根集是“给独立函数一个入口”，**不是**把函数切碎或给同一个
  函数做多入口 D 体——符合 `REQ-01M9TDEF4TFXSVFTRVEMNKVMTM` 的用户裁决
  （“不切碎；也不要多入口 D 体”，`:12-14`）及 unsplit 设计的“根 = 函数边界”口径。⛔ 不得用函数内部
  EA（如 call 返回地址、跳表落点、`0x515560` 这种 chunk）来凑。
- **机制**：
  - 严格说只需把它们放进 **D-ABI 选中集**（当前是 `--proto-dabi-file` 传给 `lift-gen` 的
    roots 文件）+ 它们是分量根（已满足，soft root）；如果保持“closure 根集 == D-ABI 选中集”，
    则在 `aot/closure.txt` 增加这些函数起点，并同步 roots 文件。
  - `closure_build` **不生成**这类根：现有非派生 tag 的机制是手工 overlay（`# why: ida-fn-start`），
    `--prune` 从**输入文件**读手工行，必须 `--keep-manual`，否则拒绝写入（`closure_build.cpp:430-460`；
    `:616-630`）。所以把新根写成 `# why: ida-fn-start` 后，今后的重生成要么用更新后的 closure 作为
    `--prune` 输入并带 `--keep-manual`，要么给它新增一个派生类（见下）。这些行可继续叫 `ida-fn-start`
    （它们确实是 IDA 函数起点）；不需要新 tag，但若想让语义显式，可新增 `callback-entry` tag
    （仍须作为手工 overlay 被带过）。
  - 新的根类（例如从 `.data` vtable / 已知 API 回调参数自动派生）需要改 `closure_build` 的输入与
    生成逻辑 + 守卫，成本高于手工 overlay；本轮不建议。
  - 代价：根/选中集从 1,332 增长（每加 1 个 +1）；每个新根进入 D-ABI probe，specialized 数上升
    （未过的仍在 skip 直方图里点名）；D 体 IR 变大，split=8 当前 `max-part=20,341,728 B` 离
    20 MiB 只有约 0.63 MB 余量（`aot-function-abi-design.md:3691`；`split8/design.md` §4），加根后
    必须重跑 `--verify-split`；以及 `@lookup_entry`/support 文本增大。
- **裁决点（必须）**：
  1. 是否接受把“运行期回调函数起点”扩进 closure 根 / D-ABI 选中集（这会增加 D 体数与构建面）；
  2. 接受哪一种记录方式：手工 `ida-fn-start` overlay 逐行入 `closure.txt`（最小），还是新增派生根类
     （可复现但成本高）；是否允许 D-ABI 选中集与 closure 根集解耦（不建议）；
  3. 若不接受：所有非 font 生产者都无法同步（font 只差 fs/gs）；只能走
     `REQ-01M9TFPYF...` 的路线 3（接受非 D 回调，重审 v13 同步回调前提）或旧 closure/切碎路线（与用户
     裁决冲突）。

---

## §3 同步形状、返回值与 helper 缺口

### 3.1 现有形状（只需复用，不必发明）
- `guestSyncSentinel(cpu,&why)`：懒登记 `lift!__guest_sync_return`，由 `ShimRegistry::addRuntime`
  发号；⛔ 不写字面量（`lift_abi.h:590-596`；`lift_abi.cpp:1508-1523`）。
- `callGuestSync(cpu, api, callee, sentinel, args, argc)`（`lift_abi.h:597-600`）：

  - 在当前 guest 栈压 `argc` 个参数 + 哨兵（`frame_esp = esp - 4*(argc+1)`），真调 `@g_<callee>`
    thunk 到它自己的 `ret`；`Normal` 时 9 槽（含 ESP=入口值）回写 `cpu`，`eax` 有效；
    `Stop/Seh/Redirect/Bail` 原样上行；`Unavailable`（OFF/无桩页）由发起方走旧路
    （`lift_abi.h:584-600`，`lift_abi.cpp:1595-1722`）。
  - **没有 `cleanup_bytes` 参数**：回调自己的 `ret n` 弹回调参数 + 哨兵；发起 shim 的
    `4 + call.stdcall_bytes` 由 `invokePrepared` 在 `take_control=false` 时弹（旧路与同步路的
    栈清理口径见 `.tmp/v13-s4b/design.md §3.4`）。清理由 `ret`/`invokePrepared` 完成，⛔ 不要加
    `cleanup`，⛔ 不要填 `popped_bytes`（那是旧 `take_control` 旁路的补偿）。
  - 入口判据：`@lift_call_guest_sync` 内 `@lookup_entry(%callee).kind == 0`；不是 ⇒
    `@lift_proto_sync_not_dabi` 响亮停并点名 EA（`lift_abi.cpp:1525-1546`）。⛔ 没有“退回旧路”
    的静默旁路；仅在 **OFF/无接缝/无桩页** 时 `Unavailable` 才让发起方保留旧路。
- **`callee_ecx` 的位置更正**：它不在 `ShimCall`，而在
  `GuestCallStack::start(..., callee_ecx)` / `GuestCallStack::Frame::callee_ecx`
  （`core/guest_call.h:44,121-123`）。`callGuestSync` **没有** `callee_ecx` 参数；
  IR 的 `@lift_call_guest_sync` 形状也没有（`lift_gen_emit.cpp:10442-10443`），thunk 入口的
  ECX 来自 canonical 9 槽。
  - dshow 的 `invokeGuest` 旧路传 `callee_ecx=this_ea`（`guest_invoke.cpp:87`），但
    `guest_invoke.h:8-15` 明说这些是 **COM `__stdcall`，this 是第 0 个栈参数**，`.lst` 的
    `retn` 尺寸也支持（如 `4D0D00 retn 0Ch`、`4D4730 retn 8`、`4D5860 retn 4`、`4D5980 retn 0Ch`）。
    ⇒ 对已核的槽 **不需要 ECX**；callGuestSync 的 `args[0]=this` 与旧路一致，可去掉旧
    `callee_ecx` 依赖。**仍需**按 19 个调用点逐个核实现 EA 的 prologue 是否在覆盖 ECX 前读它
    （<待核>）。
  - 若发现某个 vtable 槽真是 thiscall/需要 ECX：必须给 helper 加可选 `callee_ecx`：
    在 `callGuestSync` 进 IR 前把 `h.state.r[1]`（canonical ECX）写成该值；**并且** `Normal`
    后要像旧 `GuestCallStack::resume` 那样把调用方 ECX 还回去（`guest_call.cpp:148-151` 恢复
    caller_ecx），否则调用 shim 返回的 ECX 现场会变。当前 helper 的 9 槽回写是“callee 最终现场”，
    不等价于“恢复 caller ECX”；这是潜在的 helper 缺口。
- **回调返回语义 / args（各生产者）**：

| 生产者 | 被调形状 | args（按声明顺序） | 返回 / 停止语义 |
|---|---|---|---|
| font `EnumFontFamiliesExA` | `__stdcall` 4 参 | `{lf_ea, tm_ea, 4(TRUETYPE_FONTTYPE), lparam}` | EAX 非 0 继续、0 停止；API 返回值 = 最后一次回调 EAX（`gdi32_font.cpp:588-600,624-662`） |
| DDraw `EnumDisplayModes` | `__stdcall` 2 参 | `{desc, context}` | EAX = DDENUMRET；1 继续 / 0 取消；API 返回 `kOk`（`ddraw.cpp:755-782`） |
| dshow vtable 方法 | COM `__stdcall`，this=args[0] | 1–5 参（this + 声明参数；如 ReceiveConnection 3、Pause 1、Run 3、SyncRead 5） | EAX = HRESULT；`invokeGuest` 续延写 `*result`，tail 继续 `continueChain`（`guest_invoke.cpp:65-78`；`graph.cpp:488-612`） |
| mesh allocator 方法 | `__stdcall`，this=args[0] | CreateFrame 3 / CreateMeshContainer 9 / Destroy* 2 | EAX = HRESULT；Create 检查 `hresultFailed`，Destroy 仅 warn；`loadStep` 状态机（`d3dx9_mesh.cpp:575-630,738-767,670-735`） |
| winmm `fptc` | `__stdcall` 5 参 | `{uTimerID, uMsg=0, dwUser, dw1=0, dw2=0}` | void；无返回值语义；`retn 14h`（`winmm_context.cpp:244-290`；`.lst:350063-350063`） |
| locale `LanguageEnumProc` | `__stdcall` 1 参 | `{locale_str_ea}` | EAX = BOOL；0 停止、非 0 继续；API 总返回 TRUE（`kernel32_string.cpp:761-784,895-920`） |

### 3.2 逐生产者改造与 helper 缺口
- **font**：把 `:624` 的续延再 `start` 改为宿主 `for` 循环；每次 `writeEnumLogFont` 后：
  `guestSyncAvailable()` + `guestSyncSentinel` → `callGuestSync(cpu,"EnumFontFamiliesExA",
  proc,sentinel,{lf,tm,4,lparam},4)`；`Normal` 时 `r.eax==0` 停止、否则继续；收尾 free 并写
  `call.result=最后 EAX`；`Stop/Seh/Redirect/Bail` 不继续、按 dispatcher 映射上行；`Unavailable`
  保留旧 `calls->start` 路径（OFF/夹具）。**只改 shim 不够**（0x45EAC0 目前非 D 入口）。
- **DDraw**：同样把 `:755` 续延改成 `for (i<kModeCount)`；`Normal` 且 `r.eax==0` 停；
  其余同上；先决是 `0x43BEA0` 进选中集且 specialized。**只改 shim 不够**。
- **dshow**：新增 `invokeGuestSync`（取 `vtableSlot` → `callGuestSync`，`Normal` 返回
  `*result=r.eax`；`Unavailable` 允许旧 invokeGuest fallback；非 Normal 显式上行）；把
  `Graph::launch/continueChain` 的 `suspended_` 链改成一次宿主调用内的循环/状态机（结果在返回后
  立即用）；`quartz_video` 的 `finishGraphCall`/`take_control` 和“链在飞”分支随之重审；
  `startChain` 的返回形状要改；OFF 下保留旧链。**只改 shim 不够**；且需所有实际 EA 进选中集 +
  specialized（大量fs/gs）+ 可能大量新壳/根。
- **mesh**：`startCallback` 改成 `callGuestSync`；`advanceForward`/`advanceRollback` 改为循环
  直接跑完（回调结果立即 `handleCreate*Result`/写结果），删 `take_control`；`Normal` 继续，
  非 Normal 原样上行（不继续 rollback 副作用）；args 已是声明顺序（含 this）。需要 4 个 EA
  选中 + specialized。
- **winmm**：`AotWinmmRunner::run` 不再 `beginFrame` 自铺固定帧：
  - 当前 `WinmmContext` 已有第二 `GuestCallStack`（`winmm_calls_`，`winmm_context.cpp:177`）
    且 shims 共享（`cpu.shims` 非空），`cpu.calls`/`cpu.shims` 可用；`setHostCtxRole(Winmm)`
    已有（`aot_winmm.cpp:179`）。
  - 把 `winmm_cpu.esp` 设到 `stack_top`（这样 `callGuestSync` 的
    `esp - 4*(5+1)` 正好是旧 `beginFrame` 的 `stack_top-24`，Normal 后 `retn 14h` 弹回
    `stack_top`，满足 `endFrame` 的 `esp==stack_top` 判据），调用
    `callGuestSync(winmm_cpu,"winmm/timeProc",fire.proc,sentinel,
    {fire.id,0,fire.user,0,0},5)`；`Normal` 后 `endFrame`（或等价 esp 断言）；
    `Stop/Seh/Redirect/Bail` 上行。
  - 删除/改造 `kTimerCallbackReturnEa` 的固定帧与 `run` 自循环的 `:204` 哨兵分支；
    `pumpContinuation`（`:86`）不再需要（若同步调用内部已把 HANDOFF 跑到哨兵）；
  - **SEH 边界协议**：`pumpSeh` `:112-114` 现在扫 `kContinuationEa`，同步帧槽里是桩页哨兵 ⇒
    必须改成 `winmm_calls_.innermostBoundary(&slot_value)`（与主 `pumpSeh` 同理），否则 SEH 判据
    找不到边界/误报。注意 `beginFrame` 的旧固定帧没有登记，迁同步后边界槽正常登记。
  - 先决：`0x4D5E40` 进选中 + specialized；且需一条**真的 arm `timeSetEvent`** 的路由（今天
    boot-240/SAVE10 都 `定时器回调=0`；正常播放走 EOS 直接 `EC_COMPLETE`，见
    `winmm-thread.md:56-67`）。
- **locale**：删 `startGuestCallback` / `finishGuestCallback` / `shimGuestCallbackReturn` /
  `GuestCallbackState` 的同步主路（OFF fallback 可保留旧状态机）；保留 locale 串准备与
  `kLocaleScratchEa`；宿主循环 2 条：`callGuestSync(cpu,"EnumSystemLocalesA",callback,sentinel,
  {ea},1)`；`Normal`：`r.eax==0` 停止，否则继续；全部/停止后 `call.result=1`；不要写
  `popped_bytes`。旧 `lift!__guest_callback_return` 内部桩若保留 fallback 则仍注册；新路径用
  `guestSyncSentinel` 的 `lift!__guest_sync_return`。
  - **额外**：回调体 `call [0x51D094]` = GetLocaleInfoA 需要加入 `shimShellMigrated`（或等价槽清单）
    并确认其 shim 形状（stdcall 4 参 / 返回 EAX / 不取控制权）；当前 42 槽不含它。
  - 先决：`0x4F80E0` 进选中 + specialized（若 selected 后仍 S5，则先解决其 IAT 槽/调用形状）。

**helper 结论**：对 font/DDraw/mesh/winmm/locale 的调用形状，`callGuestSync` 的现有签名**够用**
（参数压栈、返回值 EAX、无浮点/sret）。对 dshow 也够用**前提**是确认所有目标都是栈上 this 的
stdcall（已核样例支持）；否则给 `callGuestSync` 加可选 `callee_ecx` 并恢复 caller ECX。另需要：
（a）每个生产者的 outcome 映射（Normal 做旧续延副作用，Stop/Seh/Redirect/Bail 不继续、按
dispatcher 上行）；（b）winmm 第二上下文的 SEH 登记协议；（c）OFF/Unavailable 的旧路 fallback。
不需要改 `kTakeControlImports`；不需要改 `ShimCall`。

---

## §4 测试 / 路由

| 生产者 | boot-240 | SAVE10 (`scenario-save10-field.ts`) | 其它具名 route / 夹具 | 结论 |
|---|---|---|---|---|
| font | **必走**：当前 C1 ON split=8 日志 16 条族名回调（`.tmp/v13-wndproc/split8/boot240-on.log:262-263`） | 未见 | 纯夹具 `tests/gdi.cpp`（直调 shim + 宿主侧回调替身；含 EnumFontFamiliesExA 旧路） | 路由准确；迁移后 boot-240 可验 `sync-call=16` |
| DDraw | 未走 | 未走 | `tests/ddraw.cpp` 的 `EnumDisplayModes` case **已随 `Machine` 退役从 main 里消失**（文件头只留历史说明；main `case*` 无它）；无 AOT 路由 | **无路由**；需要新夹具/场景路由 |
| dshow | 未走 | **旧 closure 日志确实走到**：`[dshow] Graph 建` / `ReceiveConnection ... = S_OK`（`.tmp/radical-aot/p35/s4a-*-save10.err:23709/23742`）；当前 C1 未重跑 SAVE10 | 无 route 插件直接能替代；SAVE10 是唯一现成 route | 路由名仍准确（旧证据）；需当前 ON 重验；SAVE10 是**指纹**不是 A/B（8 s `t.delay`） |
| mesh | 未走 | 未走 | 纯 CTest `d3dx9/mesh-hierarchy`（`tests/d3dx9_mesh.cpp`，走旧 callbacks 链）；`.x` 加载由脚本 opcode 0x329 可达性 `<待核>`（`docs/03-emulator/residual-api/3d-gap.md:119` 说 ADV 足迹 0 次） | **无 AOT 路由**；纯夹具只能测 shim 旧路/新路逻辑 |
| winmm | 未走（`定时器回调=0`，`boot240-on.log:3244`） | 未走 | `winmm-timer-service`（`tests/winmm_timer.cpp` 用 FakeRunner，不执行 guest）；`winmm-second-context`（`tests/winmm_context.cpp`，测 beginFrame/endFrame 入口）；正常播放不 arm（`winmm-thread.md:56-67`） | **无 AOT 路由**；需要求延迟 ≥50ms 的场景或专用夹具 |
| locale | 未走 | **旧 closure 日志走到**：`EnumSystemLocalesA 2/2 次回调`（`cb-migration/plan.md:447-449` 引 `save10u2-saves.log:53062`）；当前未重跑 | `tests/locale_ext.cpp` 直调；`tests/lift_shim_outcome.cpp` **专门断言旧状态机**（`popped_bytes=12`，`tests/lift_shim_outcome.cpp:7,52,111`） | 路由准确；切换后要重跑 SAVE10，并处理旧状态机测试（若保留 OFF fallback 则旧测试仍走 fallback） |

- `cb-migration/plan.md` 的具名路由结论**名字上仍准确**：boot-240=font（+WndProc，本轮外）；
  SAVE10=locale/dshow（+DispatchMessageA）；DDraw/mesh/winmm 无。
- 当前 HEAD 的 C1 ON split=8 只取得了生成读数和 boot-240；SAVE10 的新读数未取得（<待核>）。
- 没有路由的补法（建议/成本）：
  - DDraw：先补一个 `ddraw` 纯夹具用例（可用强符号 `lift_call_guest_sync`/present 模拟 Normal；
    或像 `tests/sync_call.cpp` 那样测 C++ 侧协议），再找 `0x43C482` 的调用者（`.lst:94578`）
    对应游戏屏/模式枚举入口做 scenario route。**只改 shim 不值得在无触达的情况下宣称迁移完成**；
    至少要有一条“Normal/Stop/Unavailable”行为用例 + 生成期 specialized 证明。
  - mesh：已有 `d3dx9/mesh-hierarchy` 可扩展同步路径；AOT 路由需要能触发 `.x` 加载的脚本
    （opcode 0x329）或合成的 AOT 夹具；成本高，放后。
  - winmm：`timeSetEvent` 只有 L1 合同外的服务路由；要真走回调需构造 EOS 提前 ≥50ms 的
    影片/场景或使用 second-context 的 AOT 夹具。当前没有。
- **夹具注意**：这些 shim 的纯测试在 OFF/无桩页下 `guestSyncAvailable()==false`，会继续走
  `GuestCallStack` 旧路（只要保留 fallback，现有测试不改也应保持绿）；要测新 Normal 循环，必须
  提供一个“有生成物接缝”的夹具（如 `tests/sync_call.cpp` 那样定义强 `lift_call_guest_sync` /
  `present` 符号，或生成 IR 的 AOT 夹具）。⛔ 不能靠“改了编译绿”。

---

## §5 下一批可判定单元与顺序

> WndProc 家族（另一个 agent）完成后；以下按“阻塞链条 + 可验证性”排序。每个单元都可拆成单提交，
> 但“选中/根 + shim 迁移 + 对应壳槽/根”必须同批可验证（不能半迁移）。

### U1（先决，最高杠杆）：D-ABI `fs:/gs` 内存操作数支持
- 改：`src/gen/lift_gen_emit.cpp`：`eaOf` 的 D 体分叉（读 `HostCtx.cpu` 的 +272 / +52/+56）+
  `protoDabiNeedsCpuReason` 在闭包放行 fs/gs **内存**（保留 segment-register、8/16/32 字节内存的拒绝）；
  （若选 B：`src/aot/lift_abi.cpp` 各处 8 B 同步 + `guest_state.h` 口径；不建议本轮）。
- 判据（红→绿）：
  - **红**（当前）：`skip 0x45EAC0 proto-dabi: fs:/gs ... @ 0x45EACA`（`on-repro-gen.log:132`）。
  - **绿**：ON 全闭包生成日志不再有 `skip 0x45EAC0`；`0x45EAC0` 进 specialized；ON split=8
    `--verify-split` 仍绿、`max-part` 仍 < 20 MiB；boot-240 的 `frames=240` / `stop_ea=00498AE4` /
    arena / misses 不变（此单元不迁 shim，boot 仍是旧路 `sync-call=0`）。
  - 需新增/最小测试：D-ABI fs/gs 读写的生成期守卫（或 `proto_dabi` 夹具里扩展 base 不同值的对照）。
- 工作量：约 **1–2 人天**（+ 若选 B 则翻倍）。
- 卡点：设计裁决“基址从 `h.cpu` 现读（A）还是把 fs/gs 变活 canonical（B）”；需接受 D 体知道
  `HostCtx.cpu` 布局。

### U2（依赖 U1）：font `EnumFontFamiliesExA` 同步迁移
- 改：`src/win32-shim/gdi32_font.cpp`（`:624-690` 改为宿主循环 + `callGuestSync`；旧 `calls->start`
  仅留 `Unavailable` fallback）。
- 判据：
  - **红**：ON boot-240 `sync-call=0`（`boot240-on.log:3245`），且 0x45EAC0 若未 D 则首次
    `@lift_proto_sync_not_dabi` 响亮停 `EA 0045EAC0`。
  - **绿**：boot-240 `sync-call=16`、`sync-call-ok=16`、`sync-call-stop=0`；`frames=240` /
    `stop_ea=00498AE4` / arena `108595152/108595152/21` / `misses=0` 不变；`rg 'calls->start' gdi32_font.cpp`
    只剩 fallback 一处（ON 路径不走）；纯 `gdi` 测试在 OFF 仍绿。
- 工作量：约 **0.5 人天** + 跑一次 boot-240。
- 卡点：U1；若 U1 选 B 则依赖更大。

### U3（依赖用户裁决）：回调 EA 进选中/根 + `EnumSystemLocalesA` 同步（SAVE10）
- 改：`aot/closure.txt`（加 `0x004F80E0 # why: ida-fn-start`，并按需加 `0x43BEA0`/`0x4D5E40`/
  mesh 4 个；重生成 `--prune <updated> --keep-manual`，同步 `LIFT_AOT_PROTO_DABI_FILE` 的 roots）；
  `src/gen/lift_iat.h` 加 `kernel32!GetLocaleInfoA` 槽（48? 槽清单；需先确认它的 shim 资格）；
  `src/win32-shim/kernel32_string.cpp` 改写为宿主循环 + `guestSyncSentinel`/`callGuestSync`，
  `GuestCallbackState` 状态机仅保留 OFF fallback（或按裁决删除并改测试）。
- 判据：
  - **红**：`0x4F80E0` 不在 `@lookup_entry`；若仅选中不迁移，SAVE10 首次 locale 回调处
    `@lift_proto_sync_not_dabi`（EA 004F80E0）；若选中后仍 skip，日志点名
    `S5 call site`（预计 `0x4F8120 call [0x51D094]` GetLocaleInfoA）。
  - **绿**：生成日志 `0x4F80E0` 进入 specialized；SAVE10（`--plugin scenario-save10-field.ts`）
    `sync-call` 增加 2（locale 两次回调）、`sync-call-stop=0`；`exit=0`、`plugin-exit @ 00498AE4`
    指纹不变（SAVE10 只作指纹，不作 A/B）；`rg 'startGuestCallback|GuestCallbackState'` 只在 fallback 或归零。
  - 需更新/确认 `tests/lift_shim_outcome.cpp`（旧状态机断言）与 `winmm` 无关。
- 工作量：约 **0.5–1 人天**（不改 dshow/mesh；加根/壳槽是机械的）+ 一次 SAVE10（8 s delay）验证。
- 卡点：**用户裁决**（是否加 closure 根 / D-ABI 选中集；是否接受 GetLocaleInfoA 入壳槽；是否保留
  OFF 旧状态机）；若 U1 未做且 0x4F80E0 有 fs/gs（静态看无，但 collapsed 有本地函数可能间接）则需 U1。

**后续（不在前 3 个可判定单元里）**：
- DDraw（`0x43BEA0` 选中 + 循环 + 路由/夹具）：预计 0.5 人天代码 + 路由/夹具 0.5–1 人天；无现成路由。
- dshow：先做完整 EA 清单审计（~40 EA）与 `Graph` 链同步化；预计 **3–5 人天**，依赖 U1、根选中、SAVE10。
- mesh：4 EA 选中 + loader 循环 + `.x` 路由；预计 **1–2 人天** + 路由取证。
- winmm：runner/context/SEH 边界重写 + 真正 arm 路由；预计 **1–2 人天** + 路由/夹具。
- 需求单 `REQ-01M9SD822...` 的“先 WndProc 后按路由”建议与 `cb-migration/plan.md` 一致；本分析
  建议把 **U1/U2（font）** 提到 dshow/mesh/DDraw 之前（route 现成 + 单一 fs/gs 门）。

---

## §6 风险 / 预计读数 / `<待核>`

### 6.1 预计 `specialized/skipped`（1,332 根；除非另加根）
- 当前基线：**807 / 525 of 1,332**（C1）。
- 完成 **U1 fs/gs**：设 X = 234 个 `fs:/gs` 根中有多少在去掉该门后通过后续检查。
  - 上界 X=234 ⇒ 1041 / 291；下界 X≥1（`0x45EAC0` 静态看应过，除 SEH/handler 外）⇒
    808 / 524；**具体 X 必须 ON 构建读**（`<待核>`）。
  - 其余 skip 直方图会**重排**：原 `fs:/gs 234` 会减少，部分转到 `x87 152` / `S5 91` / `div 29`
    等（同一函数第二道门），⛔ 不能把“fs/gs=0”误读成“都变 specialized”。
  - `0x45EAC0` 预计 +1；其 5 个 call 目标都已是 root/specialized，无 x87/SSE/div。
- 完成 **U2 font shim**：**specialized/skipped 不变**（shim 改动不改变 D 选择）；boot-240
  `sync-call: 0 → 16`、`ok: 0 → 16`、`stop: 0`（预期；`<待核>` 运行）。
- 完成 **U3 locale（加根）**：
  - 根/选中集从 1,332 变成 1,333（只加 0x4F80E0）；若 0x4F80E0 specialized，则
    specialized +1、skipped 不变（分母也 +1）；若被 GetLocaleInfoA 槽挡，则 `1,333` 中
    specialized 807(+X)、skip 526(-X) 并点名 `0x4F80E0`（`<待核>`）。
  - 若按 U3 批量加 DDraw/winmm/mesh 根：根 +3/+7（分别 1,335 / 1,339）；预计
    `0x43BEA0` +1、`0x4D5E40` +1、mesh `0x479290`/`0x47A220` 各 +1（`0x47A1B0`/`0x47A620`
    仍需 U1 fs/gs）；locale 视 U1/壳槽。具体见每项 <待核>。
  - dshow 若全加：约 +40 根；选中集/根数大幅增加，`@lookup_entry`/IR 体积和 split-part 都需
    重验；预计很多 EA 在 U1 后 specialized，但仍需逐 EA 审计（尤其 Source filter 与 CEnumPins 的
    额外 EA）⇒ `<待核>`，不建议与 locale 同提交。
- 根集变了以后 **`specialized/skipped of 1332` 这个分母不再适用**；报告须同时报 roots 数。

### 6.2 风险 / 待核清单
1. **U1 基址来源**：A（`%host+272 -> h.cpu -> fs_base`）依赖 `h.cpu` 在每次 D 体执行/嵌套/winmm
   第二上下文都有效；B（canonical 268/live）改动面大。两者都要专门测试；这是本轮最关键的
   设计裁决。`<待核>`。
2. **`0x45EAC0` SEH**：fs:0 帧 + handler `Proc_SEH`（0x515560，`FUNCTION CHUNK`，不是独立根）；D 体
   执行时异常进入现有 SEH 路径是否仍成立，需 boot/异常夹具验证；仅生成期 specialized 不能证明
   运行时异常路径。`<待核>`。
3. **locale 的隐藏 IAT/调用形状**：`GetLocaleInfoA`（0x51D094）不在 42 壳槽；`0x4F80E0`
   collapsed，还有若干直接 call（本地函数），选中后是否有别的 S5 / 不可派发 resume；需实际
   ON 构建或逐字节审计。`<待核>`。
4. **根/选中集治理**：加 closure 根（`ida-fn-start` 手工 overlay）后，未来 `closure_build`
   重生成必须保留（`--prune` 输入 + `--keep-manual`）；当前注释也承认根治需要 `--ida <lst>`。
   D-ABI 选中文件（roots-1332.txt）是外部文件，必须与 closure 同步；否则会“closure 没根但选中”。
   **需用户裁决**是否扩根/新建根类/是否接受 D-ABI 选中与 closure 解耦。`<待核>`。
5. **多入口 D 体约束**：上述建议只加独立函数起点，符合 `REQ-01M9TDEF...` 的“不切碎/不搞多入口
   D 体”；⛔ 若有人为了方便把回调中的内部 EA（call 返回、跳表、chunk）加根，就违反裁决。需在
   评审里检查新增根全部是 IDA 函数起点（本轮已逐个核对目标 EA）。
6. **dshow 并集**：19 个 `invokeGuest` 调用点不是 19 个 EA；同一步骤在源/渲染器 filter 上落不同
   EA（如 Run：`4D5980` vs `4CFFF0`），IEnumPins/IAsyncReader/IUnknown 槽还有一批；约 40 个；
   `invokeGuest` 的 `callee_ecx` 虽对已核 stdcall 冗余，仍需逐个核 prologue。**Graph 链状态机
   重写**（suspended/`finishGraphCall`/`take_control`）和 OFF 双路径是最大风险。`<待核>`。
7. **mesh 的 2/4**：`0x47A1B0`/`0x47A620` 依赖 U1；`0x479290`/`0x47A220` 依赖 `operator delete`
   目标 0x4E6F18（已 specialized）和非 root `0x479FF0`/`0x4792C0`（D→U）；需确认 D→U
   `@lift_call_guest` 路径对这些 owner 可解析。`<待核>`。
8. **winmm 第二上下文**：`beginFrame` 被测试直接断言（`tests/winmm_context.cpp`），迁移会改
   入口契约；`pumpSeh` 必须从扫 `kContinuationEa` 改为登记查找；`callGuestSync` 使用线程私有
   `HostCtx`（role=Winmm 已设）和共享 `ShimRegistry` 的 `addRuntime`（有 mutex）；`timeSetEvent`
   仍可能被其它回调 EA 调用（运行期 EA，不保证 0x4D5E40）。**无真实路由**：不造路由就只能做
   静态/夹具证明。`<待核>`。
9. **“旧路入口 rg 归零”**：与 S4a 同样，OFF/夹具必须保留 `GuestCallStack`/`GuestCallbackState`
   fallback（否则 `tests/gdi.cpp`、`tests/lift_shim_outcome.cpp`、`tests/d3dx9_mesh.cpp` 等会走不通，
   且违反设计“OFF 合法缺席同步原语”）。判据应写成“ON 路径不经过旧路；fallback 仅 Unavailable”。
   若要字面归零，需用户裁决删 fallback 与改夹具；本分析不建议。`<待核>`。
10. **路由空白**：DDraw/mesh/winmm 无 AOT 路由（`cb-migration/plan.md` 仍准确）；SAVE10 的
    locale/dshow 证据来自旧 closure 运行，当前 C1 未重跑 SAVE10。没有路由的迁移不能只凭生成绿
    宣称“该处触发得真的走到”。`<待核>`。
11. **split 20 MiB 余量**：当前 split=8 max-part 约 20,341,728 B（余量约 0.63 MB，
    `aot-function-abi-design.md:3691`）；加根/D 体后需要 `--verify-split` 实测，必要时再裁决
    是否要调整上界/SPLIT（本轮不建议贸然调）。

### 6.3 复现用只读命令（本分析实际用过的口径）
```bash
git -C E:/Projects/amayui-re log --oneline -3
rg -n 'specialized=|skip 0x45EAC0|skip 0x4B92F0' docs/03-emulator/v13/split8/logs/on-repro-gen.log
rg -n '0x0045EAC0|0x0043BEA0|0x004D5E40|0x004F80E0|0x0047A1B0' apps/emulator-lift/aot/closure.txt
rg -n '0043BEA0|0047A1B0|004D5E40|004F80E0' .tmp/v13-wndproc/split8/on-repro/lift_table.inc
rg -n 'skip 0x45EAC0|skip 0x4B92F0|skip 0x4B99B7' .tmp/v13-wndproc/split8/on-gen.log
rg -n 'EnumFontFamiliesExA|RegisterClassExA|ShowWindow|sync-call=' .tmp/v13-wndproc/split8/boot240-on.log
rg -n 'fs:/gs: memory operand|segment register access is out of scope' apps/emulator-lift/src/gen/lift_gen_emit.cpp
rg -n '0x51D094|GetLocaleInfoA|GetLocaleInfoA' docs/03-emulator/residual-api/imports.md apps/emulator-lift/src/gen/lift_iat.h
```
（另用 `node tools/disasm-fn.mjs show 0x45EAC0` 与 `node tools/disasm.mjs --at --ea <EA> --bytes <n>`
核对 collapsed 回调的原始字节；只读，不运行游戏、不 kill 进程。）
