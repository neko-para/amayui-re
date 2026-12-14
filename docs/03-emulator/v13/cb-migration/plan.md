# 宿主→guest 回调旧路生产者迁移清单（`REQ-01M9SD822EK0PFE2X08YWET57S`）

> 只读审计，2026-12-14（Asia/Shanghai）。未改产品代码、未构建、未运行游戏、未 commit；只写了本目录。
> 前置：`node tools/experience.mjs status` = **INACTIVE**（exit 0）。
> 基线事实（已核）：S4a `2287fe57`；新 closure 3,376 → **1,332** 根；
> D-ABI 全闭包 `specialized=714 skipped=618 of 1332`；`0x4B92F0` 在新 closure 是 **skip**
> （`proto-dabi v1: computed jump is out of scope @ 0x004B9338`）。

## 结论摘要

1. **现在能新增迁 0 处**：12 处里没有一处能完整迁到 sync——每处至少有一个实际会走到的回调 EA 落在新 closure 的
   714 个 D-ABI specialized 之外（WndProc/font 是 root 但 skip；其余是 `root=0`；dshow 至少
   `ReceiveConnection 0x4D0D00` 在 SAVE10 实际走到且不是根）。唯一已迁的是 `DispatchMessageA → WndProc` 的同步
   路径（S4a），但它的旧路兜底仍在，且在新 closure 下它的第一次同步调用会响亮停。
2. **被挡 12 处**：最硬的是 **`0x4B92F0`（WndProc）在新 closure 变成 D-ABI skip（computed jump）**——它同时挡
   5 个 WndProc 旧入口 + `DispatchMessageA` 旧兜底，并让 S4a 已迁路径 `@lookup_entry.kind != 0` 而 STOP；
   其余：font `0x45EAC0` 是 root 但 `fs:/gs` skip；DDraw/dshow/mesh/winmm/locale 的回调 EA 不在 closure 根集
   （`@lookup_entry` 直接 miss）。
3. **下一步第一条命令**（只读确认）：
   `rg -n 'proto-dabi: specialized=|skip 0x4B92F0|skip 0x45EAC0' .tmp/v13-onmac/on-unsplit.build.log`
   → 再在 ON 新 closure 上跑 SAVE10 复现 `sync-call=1 ok=0 stop=1`（命令见附录 D），然后把
   「新 closure + WndProc skip」作为本单的**前置未决**登记。

> **12 处怎么数**：需求正文列 ①–⑦ 只数到 11（5 个 WndProc 旧入口 + font + DDraw + dshow + mesh + winmm + locale）。
> `.tmp/v13-s4b/plan.md` Q3 的表有 12 行，多出来的是 **`DispatchMessageA` 的旧路兜底**（`user32_window.cpp:947`）。
> 本清单按 12 行：5 WndProc 旧入口 + DispatchMessageA 旧兜底 + font + DDraw + dshow + mesh + winmm + locale。

---

## Q1 逐处清单（12 处）

### Q1.1 清单表

| # | 生产者（文件:符号） | 回调 guest EA（来源 / 当前二进制值） | 旧路代码路径（`start` → 何时 `resume`） | 新 closure 的 D-ABI eligibility | 今天可触发的具名路由 |
|---|---|---|---|---|---|
| 1 | `CreateWindowExA/WM_CREATE`：`win32-shim/user32_window.cpp:shimCreateWindowExA` → `startWndProc` :262 | `w->proc`（**运行期**；boot = `0x4B92F0`，日志 `RegisterClassExA proc=004B92F0`） | `startWndProc`(:120) → `cpu.calls->start`(:133)；`finishShim(call,true)` 设 `take_control`；guest `ret` 到 `kContinuationEa` 后 `AotHost`(:224) 调 `resume`，续延体执行「回调返回 `0xFFFFFFFF` ⇒ destroyWindow，否则返回 hwnd」 | **root，但 skip**：`skip 0x4B92F0 proto-dabi v1: computed jump is out of scope @ 0x004B9338` | **boot-240**（`on-unsplit.log:162`，建主窗） |
| 2 | `DestroyWindow/WM_DESTROY`：`user32_window.cpp:shimDestroyWindow` → :291 | 同上（运行期；boot `0x4B92F0`） | 同上；续延体 = `destroyWindow(hwnd)` + `out=1` | 同上（skip `0x4B92F0`） | 日志无点名；`startWndProc` 只在 `w->proc != 0` 时走；需**关窗路由** |
| 3 | `ShowWindow/WM_SIZE`：`user32_window.cpp:shimShowWindow` → :322 | 同上（运行期；boot `0x4B92F0`） | 同上；续延体 = `out = old ? 1 : 0` | 同上（skip `0x4B92F0`） | **boot-240**（`on-unsplit.log:164`，cmd=10、visible=1） |
| 4 | `UpdateWindow/WM_PAINT`：`user32_window.cpp:shimUpdateWindow` → :353 | 同上（运行期；boot `0x4B92F0`） | 同上；续延体 = `validateAll(*w)` + `out=1` | 同上（skip `0x4B92F0`） | 该 shim **无日志**；boot/SAVE10 日志不能证明；需 `LIFT_AOT_SHIM_TRACE=1`/计数另跑 |
| 5 | `SendMessageA/WndProc`：`user32_window.cpp:shimSendMessageA` → :991 | 同上（运行期；boot `0x4B92F0`） | 同上；续延体 = `out = EAX` | 同上（skip `0x4B92F0`） | 该 shim **无日志**；需 guest 发消息的路由；`scripts/plugins/routes/*.ts` 0 命中 |
| 6 | `DispatchMessageA/WndProc` **旧路兜底**：`user32_window.cpp:shimDispatchMessageA` → :947（`:945` 是 S4a 同步分支） | 同上（运行期；boot `0x4B92F0`） | 仅 `guestSyncAvailable()==false` / 无哨兵时走旧路；续延体 = `out = EAX` | **root，但 skip**（同 #1） | **SAVE10**（`scenario-save10-field.ts`；旧 closure 并集档 `sync-call=42 ok=42 stop=0`）；新 closure 下预计第一次 DispatchMessageA 即 `sync-call=1 ok=0 stop=1` |
| 7 | `EnumFontFamiliesExA`：`win32-shim/gdi32_font.cpp:shimEnumFontFamiliesExA`，start :650（多回调）/ :667（首个） | `proc`（**运行期参数** `call.u32(2)`；boot = `0x45EAC0`，注释与 corpus 证实） | `start` 传 `{lf_ea,tm_ea,4,lparam}`；续延 `cont`(:624) 收 EAX：0 停止、非 0 继续并再次 `start` 下一个；`call.take_control=true`；每次 `ret` 到 `kContinuationEa` 后 `resume` | **root，但 skip**：`skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0` | **boot-240**（`on-unsplit.log:274-275`：16 条族名、全部回调返回非 0） |
| 8 | `IDirectDraw2::EnumDisplayModes`：`win32-shim/ddraw.cpp:shimEnumDisplayModes` :698，start :774/:786 | `callback`（**运行期参数** `argU32(call,4)`；引擎回调 = `0x43BEA0`，`:14` 注释与 `.lst`） | `start` 传 `{desc,context}`；续延 `cont`(:755) 非 0 继续、0 停止，再次 `start`；`take_control=true`；每次 `ret` 到 `kContinuationEa` 后 `resume` | **不在根集**（`0x43BEA0` 不是 `aot/closure.txt` 的 root；`0x43AFE0` 是其 callee 的根，别混） ⇒ `@lookup_entry` miss | 日志无点名；boot-240/SAVE10 **未触发**；routes 0 命中 |
| 9 | DirectShow：`win32-obj/dshow/guest_invoke.cpp:invokeGuest` :53（start :87），`win32-obj/dshow/graph.cpp:Graph::launch` :488 / `continueChain` :612（continuation :489） | `fn = rd32(vtable + vtbl_off)`（**运行期**从 guest COM vtable 读）；`graph.cpp` **19 个** `invokeGuest` 调用点（:497–:602）。已锚到的 EA 例：`0x4D0D00`(ReceiveConnection)、`0x4D4730`(Receive)、`0x4D1310`(NotifyAllocator)、`0x4D5860`/`0x4D5980`(Pause/Run)、`0x4D02B0`(JoinFilterGraph) 等 | `invokeGuest` 传 `tail` 续延；`Graph` 是链式状态机：每个 guest 方法返回后 `continueChain` 决定下一步，`start` 新回调时返回 false；`suspended()==true` ⇒ `quartz_video.cpp:297-298 finishGraphCall` 设 `take_control`；`ret` 到 `kContinuationEa` 后 `resume` | **不在根集**：以上所有文档化 EA 在 `aot/closure.txt` 都是 `root=0` ⇒ 不在 `proto_dabi_eas` ⇒ `@lookup_entry` miss | **SAVE10**（`scenario-save10-field.ts`）：`save10u2-saves.log:66443-66478`（Graph 建、ReceiveConnection、NotifyAllocator 等真实走到） |
| 10 | D3DX9 mesh：`win32-shim/d3dx9_mesh.cpp:startCallback` :461（start :467），`loadStep` :458/:738；调用点 :670/:702/:727 | 4 个 `ID3DXAllocateHierarchy` vtable 方法（**运行期**从 `alloc` 对象读，:1367-1370；vtable `0x526CD0` ⇒ `0x47A1B0`/`0x47A620`/`0x479290`/`0x47A220`） | `startCallback` 传 `loadStep` 续延；CreateFrame/CreateMeshContainer/Destroy* 逐回调推进状态机；`take_control=true`；每次 `ret` 到 `kContinuationEa` 后 `resume` 进 `loadStep` | **不在根集**：4 个 EA 都是 `root=0` ⇒ `@lookup_entry` miss | 无日志点名；无具名路由；`.x` 加载需专门路由 |
| 11 | winmm **自有帧**：`aot/aot_winmm.cpp:AotWinmmRunner::run` :170，`beginFrame` :182；`win32-obj/winmm_context.cpp:WinmmContext::beginFrame` :244 | `fire.proc`（**运行期**，`timeSetEvent` 的 `fptc` 参数；`.lst` `0x4D5EBF push offset fptc`；引擎回调 `0x4D5E40`） | 不走 `GuestCallStack::start` 铺定时器帧：`beginFrame` 自己写 5 参 + `return_ea=kTimerCallbackReturnEa`(=`0x7FFEF004`)，`eip=fire.proc`；`run` 自己的循环跑到 `0x7FFEF004`；回调内若有嵌套 host→guest，则 `run` 在 :213 识别 `kContinuationEa` 调 `pumpContinuation`(:86)，`pumpSeh`(:101) **扫栈找 `kContinuationEa`**（:112-114） | 回调 EA `0x4D5E40` **不在根集** ⇒ `@lookup_entry` miss | **boot/SAVE10 未 arm**（`synthetic: 定时器回调=0`；`winmm-thread.md` 明确正常播放不 arm `timeSetEvent`）；无具名路由 |
| 12 | `EnumSystemLocalesA` 自带状态机：`win32-shim/kernel32_string.cpp:shimEnumSystemLocalesA` :789，`startGuestCallback` :716，`shimGuestCallbackReturn` :761，`finishGuestCallback` :741 | `callback`（**运行期参数** `call.u32(0)`；引擎回调 = `0x4F80E0`，`defects.md:694` 与 `tests/closure_imm32.cpp:138`） | **不走 `GuestCallStack::start`**：`cpu.shim.callback` 单实例状态机；`startGuestCallback` 铺返回地址 = 注册表发号的 `lift!__guest_callback_return` 桩 EA（`st.cont_ea`）并 `take_control=true`；guest `ret` 到该桩后 dispatcher 调 `shimGuestCallbackReturn`（相当于 resume）；返回 FALSE 停止（2 条都返回 FALSE）、否则继续铺下一帧 | **不在根集**：`0x4F80E0` 是 `root=0`（`closure_imm32.cpp` 明确它不在 `aot/closure.txt`） ⇒ `@lookup_entry` miss | **SAVE10**（`scenario-save10-field.ts`）：`save10u2-saves.log:53062`（2/2 次回调） |

### Q1.2 逐处迁移到 `@lift_call_guest_sync` 的具体改法

> 共同原则（照 S4a `dispatchWndProcSync`，`user32_window.cpp:146-193`）：
> ① 先判 `guestSyncAvailable()` 与 `guestSyncSentinel(cpu)`；拿不到 ⇒ 保持旧路（OFF / 无桩页）。
> ② `proto::callGuestSync(cpu, api, callee, sentinel, args, argc)`；`args` 是**回调自身**的参数（不是旧 `start` 的
> `cleanup_bytes`；旧参数 `cleanup_bytes=4+shim_stdcall_bytes` 是**发起 shim** 返回时弹的字节，新路径里由
> `invokePrepared` 在 `take_control=false` 时弹）。
> ③ 结局映射：`Normal` ⇒ 执行旧续延体、`call.take_control=false`；`Stop` ⇒ `call.result=0`、`take_control=false`
> （照 S4a）；`Seh` ⇒ `take_control=true` + `cpu.eip=kSehDispatchEa` + `call.result=0`；`Redirect`/`Bail` ⇒
> `take_control=true` + `cpu.eip=r.next` + `call.result=0`；`Unavailable` ⇒ 回旧路。
> ④ **不返回的退出路径**（WM_CLOSE / 回调体里 `ExitProcess` / raise）**不执行旧续延体**——旧路里续延本来就不会被
> `resume`，所以 `Normal` 才做宿主副作用；`Stop`/`Seh`/`Redirect`/`Bail` 原样上行，⛔ 不当正常返回。
> ⑤ `callGuestSync` 不接收 `callee_ecx`；清单里全部是 stdcall / COM（`this` 是栈第 0 参），旧路 DDraw/font/
> WndProc/mesh/winmm/locale 本就不用 ECX；dshow 的 `callee_ecx=this_ea` 需要确认回调体不读 ECX 当 this
> （`guest_invoke.h` 头注已说这些是 stdcall，`this` 在栈上）。

1. **`CreateWindowExA/WM_CREATE`**（`user32_window.cpp:217`）
   - 把 :262 的 `startWndProc(hwnd,kWmCreate,...)` + `finishShim(call,true)` 换成同步分支：参数
     `{hwnd, kWmCreate, 0, 0}`，`api="CreateWindowExA/WM_CREATE"`。
   - `Normal` 时执行旧续延：`eax == 0xFFFFFFFF` ⇒ `windows->destroyWindow(hwnd)`、`call.result=0`；否则
     `call.result=hwnd`。`Stop/Seh/Redirect/Bail` 不执行 destroy/赋值，按 ③ 上行。
   - 保留返回 `false` 的旧路只给 `Unavailable`（OFF / 无桩页）。
2. **`DestroyWindow/WM_DESTROY`**（`user32_window.cpp:281`）
   - 换 :291：参数 `{hwnd,kWmDestroy,0,0}`；`Normal` ⇒ `destroyWindow(hwnd)`、`call.result=1`。
     `Stop/Seh/...` 不 destroy（旧续延不会跑）。
3. **`ShowWindow/WM_SIZE`**（`user32_window.cpp:307`）
   - 换 :322：参数 `{w->hwnd,kWmSize,0,lparam(client_w/client_h)}`；`Normal` ⇒ `call.result = old ? 1 : 0`
     （回调 EAX 被忽略，与旧续延相同）；`Stop/Seh/...` 上行。`visible` 在回调前已写，保持。
4. **`UpdateWindow/WM_PAINT`**（`user32_window.cpp:336`）
   - 换 :353：参数 `{hwnd,kWmPaint,0,0}`；`Normal` ⇒ `validateAll(*w)`、`call.result=1`；`Stop/Seh/...` 不 validate。
5. **`SendMessageA/WndProc`**（`user32_window.cpp:976`）
   - 换 :991：参数 `{hwnd,msg,wp,lp}`；`Normal` ⇒ `call.result = r.eax`；其余按 ③ 上行。
6. **`DispatchMessageA/WndProc` 旧兜底**（`user32_window.cpp:917`）
   - 已是同步路径（:945 → `dispatchWndProcSync`），本行不需要再迁。**但**若要满足"旧路入口 `rg` 归零"，
     需裁决是否删除 :947 的兜底（见 Q4.3）；在 ON 新 closure 下 `dispatchWndProcSync` 会先得到
     `Stop`（`callee` 非 D-ABI 入口），**不会**落到 :947 的旧路，⛔ 也不要把它当静默回退。
7. **字体 `EnumFontFamiliesExA`**（`gdi32_font.cpp:538`）
   - 先决：`0x45EAC0` 必须在 D-ABI specialized（现为 `fs:/gs` skip）。
   - 改法：保留 `lf_ea/tm_ea` 分配与 `EnumFontCtx`；删掉 :624 的 continuation 多重 `start` 与 :664 的
     `call.take_control=true`；改为**宿主循环**（`for i in names`）：`writeEnumLogFont(cpu,*ctx,i)` →
     `callGuestSync(cpu,"EnumFontFamiliesExA",proc,sentinel,{lf_ea,tm_ea,4,lparam},4)`。
     - `Normal`：`r.eax==0` ⇒ 停止循环并 `call.result=0`；否则继续；全部跑完 `call.result=最后回调 EAX`
       （文档：返回值 = 最后一次回调返回值）。
     - `Stop` / `Seh` / `Redirect` / `Bail`：**不继续下一次回调**，按 ③ 上行（旧路中这些路径不会触发续延，也
       不会执行 `heap->free`；为保持语义，非 `Normal` 时不要在循环里先行 double-free）。
     - 循环结束/停止时按旧路径释放 `lf_ea`/`tm_ea`；`call.take_control=false`。
   - 旧 `start` 的 `cleanup` 参数不再需要（`invokePrepared` 负责 shim 自身弹参）。
8. **DDraw `EnumDisplayModes`**（`ddraw.cpp:698`）
   - 改法：删 continuation（:755）与 :784 `take_control=true`；保留 `fill`；循环 `kModeCount`：填 desc →
     `callGuestSync(cpu,"IDirectDraw2::EnumDisplayModes",callback,sentinel,{scratch,context},2)`；
     `Normal` 且 `r.eax==0` ⇒ 提前终止；否则继续；结束时 `free(scratch)`、`call.result=ddraw::kOk`。
     `Stop/Seh/Redirect/Bail` 不继续、按 ③ 上行。
   - 先决：`0x43BEA0` 成为 D-ABI specialized 根（现不在根集）。
9. **dshow `invokeGuest` / `Graph` 链**（`guest_invoke.cpp:53`、`graph.cpp:488/612`）
   - 这是 12 处里**改动面最大**的一处：`invokeGuest` 的 `tail`/`GuestContinuation` 是 `Graph` 全部 19 个步骤的
     控制流骨架；`suspended_` + `finishGraphCall`（`quartz_video.cpp:297-298`）依赖"guest 回调未返回"。
   - 改法（建议一次把 dshow 链整体切同步，不做半同步半续延）：新增
     `bool invokeGuestSync(X86&, this_ea, vtbl_off, args, argc, api, uint32_t* result, std::string* err)`：
     `vtableSlot` 取 `fn` → `callGuestSync(cpu, api, fn, sentinel, args, argc)`。
     `Normal` ⇒ `*result = r.eax; return true`；`Unavailable` ⇒ 返回 false 让旧路；
     `Stop/Seh/Redirect/Bail` ⇒ 原样把结局交给 `Graph` 的宿主调用点（目前 `quartz_video` 只把 `take_control`
     交给 dispatcher，需要把这些结局也变成显式上行）。
   - 把 `Graph::launch` / `continueChain` 的 switch 状态机改成"每步同步调用后立即用 `continueChain` 的结果
     循环"，最终把 `*shim_result` 填成当前步的 HRESULT；`startChain`/`suspended_`/`finishGraphCall` 的
     "链在飞"分支随之消失（`Render`/`AddFilter`/`Run`/`Pause`/`Stop` 等 `quartz_video` 调用点保留原
     `call.result` 语义）。
   - 先决：`graph.cpp` 中所有 19 个调用点的 `fn` EA 必须是 D-ABI specialized（今天是 runtime vtable，
     全部 `root=0`）；`this` 在栈第 0 参（stdcall），无需 `callee_ecx`。
10. **mesh loader**（`d3dx9_mesh.cpp:461`）
   - `startCallback` 改为同步 helper：`Normal` 直接把 `r.eax` 喂给 `loadStep` 的对应处理
     （`handleCreateFrameResult` :575 / `handleCreateContainerResult` :605 / Destroy 返回检查 :756 一带）。
   - 把 `loadStep` 的"回调回来再决定下一步"改成宿主循环（创建/销毁帧与 container 的序列），删
     `call.take_control=true`；`Stop/Seh/Redirect/Bail` 不继续、按 ③ 上行。
   - 先决：`0x47A1B0`/`0x47A620`/`0x479290`/`0x47A220`（4 个 allocator vtable 方法）必须成为 D-ABI
     specialized 根；今天都是 `root=0`。
11. **winmm 定时器帧**（`aot_winmm.cpp:170`、`winmm_context.cpp:244`）
   - 改法（依赖最多，最后做）：在 `AotWinmmRunner::run` 之前/之内保持 `WinmmContext` 第二上下文，但不再
     `beginFrame(fire, kTimerCallbackReturnEa)` 自铺帧；改为对 `fire.proc` 调
     `callGuestSync(winmm_cpu, "winmm/timeProc", fire.proc, sentinel,
     {fire.id, 0, fire.user, 0, 0}, 5)`（5 参 stdcall）；`Normal` ⇒ 校验原有 `endFrame` 的 esp 预期
     （`retn 14h`），并返回该帧结果；`Stop/Seh/Redirect/Bail` 原样上行。
   - **边界协议必须同步改**：`AotWinmmRunner::pumpSeh`（:112-114）不再扫 `kContinuationEa`，要像主循环那样
     用 `winmm_calls_.innermostBoundary(&slot)` / `sehBoundaryOf(=AotHost 的那条)` 读登记；
     `kTimerCallbackReturnEa`（`x86.h:111`）与 `beginFrame` 的固定帧、`run` :204 的返回哨兵分支要随之删除或
     改造成"结果来自同步调用"。
   - `WinmmContext::prepare` 已把 `winmm_cpu_.calls=&winmm_calls_`（`winmm_context.cpp:177`）且转发 shims，
     这是同步调用可用的前置；但 `guestSyncSentinel` 用 `winmm_cpu_.shims->addRuntime`，需要保证第二上下文的
     桩页与登记表可用；`lift_call_guest_sync` 是线程局部 `HostCtx`，winmm 线程需先设 role（已有 `setHostCtxRole`）。
   - 先决：`0x4D5E40` 必须是 D-ABI specialized 根（今天 `root=0`）；且需要一个真正 arm 定时器的路由。
12. **`EnumSystemLocalesA`**（`kernel32_string.cpp:789`）
   - 改法：删 `cpu.shim.callback` 状态机、`startGuestCallback`(:716)/`shimGuestCallbackReturn`(:761)/
     `finishGuestCallback`(:741) 与内部 `lift!__guest_callback_return` 桩登记；保留 locale 串的准备
     （固定暂存页 `0x7FFFD000` 两串）。宿主循环 2 条：`callGuestSync(cpu,"EnumSystemLocalesA",callback,
     sentinel,{locale_str_ea},1)`。
     - `Normal`：`r.eax==0` ⇒ 停止（后续不再调）；否则继续；**无论停/完成，`call.result=1`**（旧
       `finishGuestCallback` 两条路径都是 1；MSDN：回调返回 FALSE 停止枚举，API 仍返回 TRUE）。
     - `Stop/Seh/Redirect/Bail`：按 ③ 上行，不继续发下一个 locale。
     - `Normal` 时 `call.take_control=false`，**不要**设置旧 `popped_bytes`（旧路 `finishGuestCallback`
       填 `popped_bytes=st.cleanup_bytes` 是 `take_control` 旁路的补偿；同步路径由 `invokePrepared` 弹参）。
   - 先决：`0x4F80E0` 必须是 D-ABI specialized 根（今天 `root=0`；`closure_imm32` 只证明它在派发表里，
     不证明在 D-ABI 选择集里）。

---

## Q2 阻塞与顺序

### Q2.1 现在就能迁的（0 处）

在 **新 closure** 的 D-ABI 全集里，`@lookup_entry` 只包含 714 个 specialized 的 closure root（`lift_gen_emit.cpp:10282`
的 switch 只遍历 `ir_target_.proto_dabi_eas`）。本单每处至少有一个实际会走到的回调 EA 不在该集合：

- `0x4B92F0`：在根集但 **skip**（computed jump @`0x4B9338`） ⇒ 5 个 WndProc 旧入口 + Dispatch 旧兜底全挡。
- `0x45EAC0`：在根集但 **skip**（`fs:/gs` @`0x45EACA`） ⇒ font 挡。
- `0x43BEA0`（DDraw）、`0x4D5E40`（winmm）、`0x4F80E0`（locale）、4 个 mesh EA、已锚 dshow EA（至少
  SAVE10 实际走到的 `ReceiveConnection 0x4D0D00`）：**不是 closure root** ⇒ 连 `proto_dabi_eas` 都进不去 ⇒
  `@lookup_entry` miss。dshow 的 19 个调用点没有全部解出 EA，但**只要有一个必走 EA 不是根，整个 dshow 链就不能
  同步化**。

> 旧 closure 下 `0x4B92F0` 曾是 specialized（`.tmp/v13-onmac/tail-s3.build.log:414` 的 2635 个里；该日志**没有**
> `skip 0x4B92F0`），所以 S4a 当年能 `sync-call=42`；新 closure 是当前入库件，不能拿旧闭包当迁移前提。

### Q2.2 逐条挡在哪 / 需要什么才能解锁

| # | 处 | 挡在哪 | 解锁条件 |
|---|---|---|---|
| 1–5 | WndProc 5 个旧入口 | `0x4B92F0` root + computed-jump skip；`@lookup_entry.kind != 0` | 在 **D-ABI 发射器**支持 computed jump（`lift_gen_emit.cpp:6294` 的硬拒）；或显式重审"带 computed jump 的函数 = U 体 / 同步回调前提"（不能静默回退 resume）。解锁后再按 #1–#5 逐入口迁。 |
| 6 | DispatchMessageA 旧兜底 | 同 `0x4B92F0`；且已迁的同步分支会先响亮停，不会落回旧路 | 同 #1–#5；同时决定 :947 旧兜底的去留（Q4.3）。 |
| 7 | font | `0x45EAC0` root + `fs:/gs` skip（`protoDabiNeedsCpuReason` 的 `fs:/gs: memory operand`） | D-ABI 支持 `fs:`/`gs:` 内存操作数（`lift_gen_emit.cpp:11108` 处的禁令）；或在闭包/D-ABI 选择上避免该函数进 D 体——但那等于放弃同步回调，需另裁。boot-240 路由已就绪。 |
| 8 | DDraw | `0x43BEA0` 不在根集；`--proto-dabi-file` 塞非根 EA 会得到 `not a component in this module`（`lift_gen_emit.cpp:11687-11694`），不会产 D 体 | 先把 `0x43BEA0` 变成 closure 根（重生成闭包 / 改根规则）并核实不在 skip 直方图；**再加具名路由**（今天没有）。 |
| 9 | dshow | 19 个 `invokeGuest` 的 runtime vtable EA（已锚 12 个）都不是根；`Graph` 链是续延状态机 | 逐个把实际会走到的 callback EA 加入 closure 根并查 skip（它们可能撞 x87/fs/computed-jump/S5）；把 `Graph::launch`/`continueChain` 改成同步循环；SAVE10 路由可用。 |
| 10 | mesh | 4 个 allocator vtable EA 都不是根；`loadStep` 续延状态机 | 4 个 EA 加根并通过 D-ABI；把 loader 状态机改同步；**需要具名路由**（今天没有 `.x` 加载的 boot/SAVE10 日志）。 |
| 11 | winmm | `0x4D5E40` 不在根；第二上下文的 `pumpSeh` 扫 `kContinuationEa` 而非登记；正常播放不 arm `timeSetEvent` | 0x4D5E40 加根 + D-ABI；改写 `WinmmContext::beginFrame`/`AotWinmmRunner::run`/`pumpSeh`；需要一个真的 arm 定时器的路由（今天 `synthetic: 定时器回调=0`）。 |
| 12 | locale | `0x4F80E0` 不在根；自带 `GuestCallbackState` 单实例状态机 | 0x4F80E0 加根 + D-ABI；把状态机改成宿主循环；SAVE10 路由可用（`:53062`）。 |

### Q2.3 建议顺序（按"有现成路由可验" × "依赖少"）

**先解锁发射器，再迁有路由的，最后迁要造路由的。** 具体建议：

1. **前置未决（先裁决/登记）**：新 closure 把 `0x4B92F0` skip ⇒ **S4a 已有同步回调路径失效**
   （SAVE10 第一次 `DispatchMessageA` 就响亮停）。这一条应先写进本单的"前置未决"，否则后面所有
   WndProc 迁移与 "SAVE10 指纹" 都没有可比较的基线。解锁建议：新立"**D-ABI：computed jump / jump table 支持**"；
   不要把 `0x4B92F0` 从 D-ABI 选择集移出后假装 S4a 还能跑。
2. **第 1 批（解锁即迁，路由现成）**：`CreateWindowExA/WM_CREATE` + `ShowWindow/WM_SIZE`
   （boot-240 必触发；同用 `0x4B92F0`）→ 然后 `DestroyWindow`/`UpdateWindow`/`SendMessageA`（需要先补
   关窗/重绘/发消息的具名路由或 shim trace 取证）。DispatchMessageA 兜底随本批决定去留。
3. **第 2 批（boot-240 路由现成，但需 fs/gs）**：`EnumFontFamiliesExA`（`0x45EAC0`）；需要先解 D-ABI 的
   `fs:/gs`。boot-240 的 16 条回调是现成验靶（迁完 boot-240 的 `sync-call` 应至少 +16）。
4. **第 3 批（SAVE10 路由现成，需补根）**：`EnumSystemLocalesA`（1 个 EA，2 次回调，状态机改写小）→
   dshow（19 个 runtime vtable EA，`Graph` 链改写大）。两者都能用 `scenario-save10-field.ts` 验证。
5. **第 4 批（无路由，需先造）**：DDraw（单回调，改动小）→ mesh（4 回调 + 状态机）→ winmm（第二上下文 +
   线程 + 边界协议；最后做）。给每处补一个能稳定触发其回调的具名路由（或先加 shim 侧 trace 取证），
   再做迁移。

> 与需求单建议顺序的差异：需求单把 winmm/dshow/DDraw/mesh 放在 WndProc 之后笼统排序；本审计按**可验证性**把
> 已有 SAVE10 路由的 locale/dshow 提前到 DDraw/mesh/winmm 之前——因为无路由的迁移等于"改完没验"。

---

## Q3 未迁移的 6 个"生产者"（字体 / DDraw / dshow / mesh / winmm / EnumSystemLocalesA）

### Q3.1 回调 guest EA 逐个查

| 生产者 | 回调 guest EA | 常量 / 运行期 | 新 closure 根集 | specialized? | 说明 / 证据 |
|---|---|---|---|---|---|
| 字体 `EnumFontFamiliesExA` | `0x0045EAC0` | **运行期**参数 `proc`（当前引擎给 `0x45EAC0`） | **是**（`closure.txt:431`） | **否**（skip） | `skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0` |
| DDraw `EnumDisplayModes` | `0x0043BEA0` | **运行期**参数 `callback`（当前引擎给 `0x43BEA0`） | **否** | 否（不在选择集） | `ddraw.cpp:14` 与 `.lst`（`0x43C482` 调用点）；`0x43AFE0` 是 callee 根（`closure.txt:352`），**不是**回调入口 |
| dshow | `fn` 从 guest vtable 槽读：例 `0x004D0D00` / `0x004D4730` / `0x004D1310` / `0x004D5860` / `0x004D5980` / `0x004D02B0` / `0x004D2C70` / `0x004D1060` / `0x004D30A0` / `0x004D3BB0` / `0x004CFCF0` … | **运行期**（`Graph::launch` 的 `vtbl_off` 查 guest vtable；不是编译期常量） | **全部否**（`aot/closure.txt` root=0） | 否 | `graph.cpp:29-66` 的 vtable 偏移注释；19 个 invokeGuest 调用点 `graph.cpp:497-602`；**需逐 EA 查，不能假定一个都不 specialized** |
| mesh | `0x0047A1B0`（CreateFrame；IDA 符号名被标成 `CheckStaticConstruction`）· `0x0047A620`（CreateMeshContainer）· `0x00479290`（DestroyFrame）· `0x0047A220`（DestroyContainer） | **运行期**（allocator 对象 vtable `0x526CD0` 的 4 槽，`d3dx9_mesh.cpp:1367-1370`） | **全部否** | 否 | `.lst` vtable `0x526CD0` = `0x47A1B0`/`0x47A620`/`0x479290`/`0x47A220`；`AGE.EXE__dumped...lst:410371` |
| winmm | `0x004D5E40` | **运行期**参数 `fptc`（`timeSetEvent` 的 `fptc`；`.lst` `0x4D5EBF push offset fptc`） | **否** | 否 | `aot_winmm.cpp:182` 的 `fire.proc`；`winmm-thread.md`：正常播放不 arm |
| `EnumSystemLocalesA` | `0x004F80E0` | **运行期**参数 `callback`（当前引擎给 `0x4F80E0`） | **否** | 否 | `defects.md:694`；`tests/closure_imm32.cpp:138`；`closure_imm32` 只证明派发表里有它 |

> 规则：`@lookup_entry` 的 switch 只遍历 `ir_target_.proto_dabi_eas`（`lift_gen_emit.cpp:10282-10298`），
> 该集合与 closure 根文件同源；**不是根 ⇒ miss**。`--proto-dabi-file` 里塞非根 EA 会在生成期点名
> `not a component in this module`（`lift_gen_emit.cpp:11687-11694`），不会有 D 体。

### Q3.2 旧路 vs 同步调用：参数 / 返回值 / `take_control` / 入口判据

| 维度 | 旧路 `GuestCallStack::start` + `resume` | `proto::callGuestSync` / `@lift_call_guest_sync` |
|---|---|---|
| 函数签名 | `start(cpu, fn, vector<u32> args, u32 cleanup_bytes, api, GuestContinuation cont, err, u32 callee_ecx=0)`（`guest_call.h:44-46`） | `callGuestSync(cpu, api, callee, ret_sentinel, const u32* args, u32 argc)`（`lift_abi.h:597`）；IR 侧 `@lift_call_guest_sync(host,mem,callee,ret_sentinel,argc,args)` |
| 入口判据 | **无** D-ABI 入口检查；EA 只要 dispatcher/派发表能路由即可 | `@lookup_entry(callee).kind` 必须 0；否则 `@lift_proto_sync_not_dabi` + status 1 **响亮停**（`lift_abi.cpp:1529-1539`） |
| 调用时机 | `start` 只铺帧 + 设 eip，立即返回 false；guest 在后续 dispatcher 里跑；`ret` 到 `kContinuationEa` 后 `resume` | **宿主 C++ 内同步跑完**（`lift_call_guest_sync` 真调 `@g_<callee>` thunk 到自己的 `ret`） |
| 参数 | `std::vector<u32>`；`callee_ecx` 可设（thiscall）；`cleanup_bytes` = **发起 shim** 返回时弹的字节 | `args/argc` 是**被调回调**的参数；无 `callee_ecx`；无 `cleanup_bytes`；哨兵 + 参数压在**当前 guest 栈** |
| 返回值 | 续延收 `callback_result`(EAX)，写 `*shim_result`；`resume` 最后写 `cpu.eax/esp/eip` | `GuestSyncResult{eax, next, kind}`；`Normal` 时 `eax` 有效、9 槽已回写；非 0 原样上行 |
| 多次回调 / 嵌套 | continuation 可再次 `start()` 并返回 false（多回调枚举、LIFO 子帧，`nested`） | 没有 continuation 机制；多回调必须**宿主循环**逐次 `callGuestSync`；宿主可嵌套同步调用（C++ 栈上） |
| `take_control` | 旧路回调发起时设 true；`invokePrepared` 不弹参、不改 eip；由 `resume` 收尾 | `Normal` ⇒ 发起 shim 设 `take_control=false`，由 `invokePrepared` 弹自己参数；`Stop` false；`Seh`/`Redirect`/`Bail` true + 写 `cpu.eip`（照 `dispatchWndProcSync`） |
| SEH 边界 | 栈上写固定 `kContinuationEa`；`pumpSeh` 扫栈找它（winmm 今天就是扫） | 栈上写桩页发号的**哨兵**；登记到 `GuestCallStack`；边界读 `innermostBoundary`/`sehBoundaryOf`（winmm 必须改登记） |
| 栈清理 | `resume` 设 `esp = saved_esp + cleanup_bytes`（含 shim 返回地址 + 参数）；子回调自己的 `ret n` 先弹回调帧 | 被调回调的 `ret n` 自己弹 `argc` 个参数 + 哨兵（回 shim 入口 esp）；发起 shim 自身由 `invokePrepared` 在 `take_control=false` 时弹；⛔ 不要二次加 `cleanup_bytes` |
| 异常 / 不返回 | 回调不返回则续延永远不跑；`kContinuationEa` 语义就是"下一个该跑谁" | status 1 (`Stop`) / 3 (`Seh`) / `0x40000000` (`Redirect`) / `0x80000000|EA` (`Bail`) 显式上行；`Seh` 帧登记 retain 到 SEH 派发收口 |
| OFF / 无生成物 | 永远可用（`GuestCallStack` 本身） | `guestSyncAvailable()==false` ⇒ `callGuestSync` 返回 `Unavailable`；迁移后**必须**保留旧路 fallback，否则 OFF/测试炸 |

**逐生产者差异要点**：

- **font / DDraw / locale** 都是"多回调 + 回调返回 0 停止"型：旧路靠 `cont` 里再 `start` 并 false；
  同步后要改成宿主 `for` 循环，且不要在循环中提前释放共用缓冲（`lf/tm/desc` 只在收尾 free）。
- **dshow** 不是"一个回调"而是链：`Graph::launch` 19 个 `invokeGuest` 调用点，`continueChain` 决定下一步；
  同步化后 `suspended_`/`finishGraphCall` 的"链在飞"形状消失，改动面大于其余 5 处。
- **mesh**：`startCallback` 的 continuation 是 `loadStep` 的完整状态机；同步后要把 create/destroy 的序列
  改成循环，4 个 allocator vtable EA 都必须 specialized。
- **winmm**：回调帧不经过 `GuestCallStack`（`beginFrame` 自铺 + `kTimerCallbackReturnEa`）；且 `pumpSeh`
  对嵌套 guest 回调扫 `kContinuationEa`，迁移到同步帧后必须改用登记（`innermostBoundary`）——这是需求单
  `## 未做` 里点名的那条边界协议。
- **locale**：单实例 `GuestCallbackState` 会拒绝重入（`st.active`）；同步后改循环可去掉这个限制/状态；
  `finishGuestCallback` 的 `popped_bytes` 补偿只属于 `take_control` 路径，同步 `Normal` 不需要。

---

## Q4 迁移后的判据

### Q4.1 每迁一处的验收步骤

1. **先取改动前的基线**（同一 closure/arm 配置）：boot-240 的 `stop_ea` / `frames` / arena 三元组 /
   `table misses=0`；SAVE10 的 `exit` / `plugin-exit @ EA` / `sync-call` 计数（SAVE10 只作指纹，不作 A/B）。
2. **计数的读法**：用 `LIFT_PROTO_DABI_STATS=1` 跑目标路由；结束时读 `proto-dabi:` 汇总行的
   `sync-call` / `sync-call-ok` / `sync-call-stop`（文案与计数点见 `lift_abi.cpp` 的 `callGuestSync` 与
   汇总格式串：`sync-call` = 发起同步调用，**入口判据之前**；`ok` = status 0；`stop` = 非 0 上行）。
   - 每迁一处，`sync-call` 应**增加该处回调实际次数**（boot-240 的 font 是 16 次；WM_CREATE/ShowWindow 各 1 次；
     SAVE10 的 locale 是 2 条；其它按该路由日志计数）。
   - **`sync-call-stop` 必须保持 0**（新 closure 下 WndProc 是反例：预计得到 `1/0/1`，见 Q4.2）。
   - 若只看总数：总 `sync-call` 包含了既有 `DispatchMessageA` 的 42（旧 closure 并集）等，不能只比总数。
3. **旧路入口 `rg` 归零**：逐处删除生产者后跑
   `rg -n 'calls->start\(' <producer files>`、`rg -n 'startWndProc\(' user32_window.cpp`、
   `rg -n 'kContinuationEa' apps/emulator-lift/src/aot/aot_winmm.cpp`、
   `rg -n 'GuestCallbackState|startGuestCallback|shimGuestCallbackReturn' apps/emulator-lift/src/win32-shim/kernel32_string.cpp`。
   **注意**：只要保留 OFF/Unavailable fallback，`startWndProc`/`calls->start` 就不会归零；
   见 Q4.3 的裁决。
4. **指纹**：boot-240（240 帧，`00498AE4`，arena `108595152/108595152/21`，`misses=0`）与 SAVE10
   （`exit=0`，`plugin-exit @ 00498AE4`）不变；`sync-call` 计数增加但 `stop @ EA` 不应漂移。
5. **必须真的走到**：每处要在一条具名路由上证明触发了（见 Q1 表）；boot-240 / SAVE10 没触发的（DDraw/mesh/
   winmm，以及无日志的 UpdateWindow/SendMessageA/DestroyWindow）不能只凭"改完编译绿"算迁移完成。

### Q4.2 新 closure + WndProc skipped 的冲突：**要**作为前置未决登记

**要登记。** 这不是"以后有空再优化"，是本单的直接前提：

- 新 closure 的 `0x4B92F0` 是 skip；`@lookup_entry` 不再包含它 ⇒ **S4a 已经迁移的 `DispatchMessageA →
  WndProc` 在新 closure 上会在第一次 dispatch 时响亮停**（`@lift_proto_sync_not_dabi`，status 1）。
  - 同类症状的既有读数：旧 closure 105 根**不带并集**的 SAVE10：`sync-call=1 sync-call-ok=0
    sync-call-stop=1`，`stop @ eip=004123E3`（`.tmp/v13-on/save10b-stats.log:4583-4598`）；带并集才是 42/42/0。
  - 新 closure 下即使再给 `--proto-dabi` 并集也无效：它仍会因 `computed jump @0x4B9338` 被 skip。
- 因此本单的 5 个 WndProc 旧入口（以及 Dispatch 旧兜底）不是"现在没资源"，而是"**D-ABI 入口判据不成立**"；
  同时 S4a 的 `REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ` 同步回调读数在新 closure 上**不可复现**。已记录在
  UNSPLIT 单 `REQ-01M9TDEF4TFXSVFTRVEMNKVMTM` 的 `## 风险 / 后续发现`，但**尚未登记为本单前置**。
- 登记文字建议：
  > **前置未决**：新 closure（1,332 根）+ D-ABI 下 `0x4B92F0`（WndProc）是 skip（computed jump @`0x4B9338`）；
  > `@lookup_entry.kind != 0` ⇒ 同步回调（S4a `DispatchMessageA` 及本单 5 个 WndProc 旧入口）**必然响亮停**。
  > 解锁需新立"D-ABI computed jump/jump table 支持"单，或显式重审 v13 同步回调的前提；⛔ 不得用静默回退
  > `GuestCallStack` 绕过。**裁决前不进行任何 WndProc 迁移，也不把 SAVE10 读数列为已满足。**
- 另外两条也应一并登记为前置（不是本单可自行解决的）：**font 的 `fs:/gs` D-ABI 禁令**、以及
  **6 个生产者里除 font 外的回调 EA 都不在 closure 根集 / D-ABI 选择集**（`@lookup_entry` 对 runtime vtable EA
  天然不可枚举，必须先补根并逐个查 skip）。

### Q4.3 "旧路入口 `rg` 归零"的口径冲突（需先裁）

需求单判据写"该处的旧路入口在 `rg` 里归零"，但 S4a 的 `dispatchWndProcSync` 与所有已迁处都保留
`Unavailable`（OFF / 无哨兵）时的旧路 fallback；按字面执行意味着要删除 OFF fallback，这会破坏 OFF/测试夹具
（`GuestCallStack` 是它们的唯一回调栈），且与"OFF 合法缺席同步原语"的设计冲突（`lift_abi.h:518-524`）。
建议把判据拆成两档并明确：

- **ON 构建（有 `lift_call_guest_sync` 接缝）**：不许再走旧路（用 `sync-call` 与一次 `rg` 检查确认没有
  `guestSyncAvailable()` 的旁路；`startWndProc` fallback 只在 `Unavailable` 分支）。
- **OFF / 测试**：允许保留 fallback；此时 `rg` 应为"仅剩 fallback 一处/每个生产者一处"，不是 0。
- 若用户坚持字面归零，则需先裁决"删除 OFF fallback / 同步要求所有测试夹具改走 stub"（代价大）。

---

## 命令与读数附录

### A. 环境 / 边界读数

```bash
$ pwd
/Users/nekosu/Documents/Projects/amayui-re

$ node tools/experience.mjs status
INACTIVE —— 体验锁不存在（/var/folders/.../amayui-re-experience.json）   # exit 0
```

本轮未改产品文件；只写了 `.tmp/cb-migration/plan.md`（`.tmp` 已 ignore）。工作树里原有的
`M apps/emulator-lift/src/aot/lift_abi.cpp` 等改动不是本轮产生的。

### B. 源锚点命令（行号均来自当前 HEAD）

```bash
rg -n 'bool dispatchWndProcSync|bool startWndProc|void finishShim' \
  apps/emulator-lift/src/win32-shim/user32_window.cpp
# 120 startWndProc / 136 finishShim / 146 dispatchWndProcSync
rg -n 'startWndProc\(' apps/emulator-lift/src/win32-shim/user32_window.cpp
# 262 291 322 353 947 991（6 个旧入口）

rg -n 'shimEnumFontFamiliesExA|cp->calls->start|cpu.calls->start' \
  apps/emulator-lift/src/win32-shim/gdi32_font.cpp
# 538 函数；650（下一次）/ 667（首个）

rg -n 'shimEnumDisplayModes|cp->calls->start|take_control = true' \
  apps/emulator-lift/src/win32-shim/ddraw.cpp
# 698；774/786；784

rg -n 'bool invokeGuest|GuestContinuation cont|invokeGuest\(cpu_' \
  apps/emulator-lift/src/win32-obj/dshow/guest_invoke.cpp \
  apps/emulator-lift/src/win32-obj/dshow/graph.cpp
# guest_invoke.cpp:53/71/87；graph.cpp:489 及 497..602 的 19 个调用点

rg -n 'bool startCallback|startCallback\(cpu|allocatorMethod|create_frame_fn' \
  apps/emulator-lift/src/win32-shim/d3dx9_mesh.cpp
# 461/467；670/702/727；1367-1370

rg -n 'AotWinmmRunner::pumpContinuation|AotWinmmRunner::pumpSeh|AotWinmmRunner::run|beginFrame|kContinuationEa' \
  apps/emulator-lift/src/aot/aot_winmm.cpp
# 86 / 101 / 170 / 182 / 114 / 213；kTimerCallbackReturnEa = 0x7FFEF004（core/x86.h:111）

rg -n 'void startGuestCallback|void finishGuestCallback|void shimGuestCallbackReturn|void shimEnumSystemLocalesA' \
  apps/emulator-lift/src/win32-shim/kernel32_string.cpp
# 716 / 741 / 761 / 789
```

### C. D-ABI eligibility 读数

```bash
rg -n '0x004B92F0|0x0045EAC0' apps/emulator-lift/aot/closure.txt
# 431:0x0045EAC0  # why: indirect-entry
# 688:0x004B92F0  # why: indirect-entry

rg -n 'proto-dabi: specialized=|skip 0x4B92F0|skip 0x45EAC0' \
  .tmp/v13-onmac/on-unsplit.build.log
# 184: proto-dabi: specialized=714 skipped=618 of 1332
# 323: proto-dabi:   skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0
# 462: proto-dabi:   skip 0x4B92F0 proto-dabi v1: computed jump is out of scope @ 0x004B9338
```

**回调 EA 逐项扫描（root / skip；skip=1 即 D-ABI skipped；root=0 即连 `proto_dabi_eas` 都进不去）**：

```bash
for ea in 4B92F0 45EAC0 43BEA0 4CFCF0 4D02B0 4D0D00 4D1060 4D1310 4D2C70 \
          4D30A0 4D3BB0 4D4730 4D5780 4D5860 4D5980 47A1B0 47A620 479290 \
          47A220 4D5E40 4F80E0; do
  inroot=$(rg -c "0x00$ea" apps/emulator-lift/aot/closure.txt || true)
  skip=$(rg -c "skip 0x$ea" .tmp/v13-onmac/on-unsplit.build.log || true)
  printf '%-8s root=%s skip=%s\n' "$ea" "${inroot:-0}" "${skip:-0}"
done
```

读数（2026-12-14）：

```text
4B92F0   root=1 skip=1
45EAC0   root=1 skip=1
43BEA0   root=0 skip=0
4CFCF0   root=0 skip=0
4D02B0   root=0 skip=0
4D0D00   root=0 skip=0
4D1060   root=0 skip=0
4D1310   root=0 skip=0
4D2C70   root=0 skip=0
4D30A0   root=0 skip=0
4D3BB0   root=0 skip=0
4D4730   root=0 skip=0
4D5780   root=0 skip=0
4D5860   root=0 skip=0
4D5980   root=0 skip=0
47A1B0   root=0 skip=0
47A620   root=0 skip=0
479290   root=0 skip=0
47A220   root=0 skip=0
4D5E40   root=0 skip=0
4F80E0   root=0 skip=0
```

### D. 路由证据（boot-240 / SAVE10）

**未来复现用的 SAVE10 命令（本轮未跑）**——需先处于 ON 新 closure 构建，且私有 appdata 放好
`SAVE.DAT` / `SAVE10.DAT`（`saves/README`；当前工作树收尾是 OFF 配置，`out/CMakeCache.txt` 的
`LIFT_AOT_PROTO_DABI` 为空）：

```bash
LD=$(mktemp -d /tmp/ama-cb-save10-XXXX)
ID="天結いキャッスルマイスター"; SAVE="$LD/Local/Eushully/$ID/SAVE"; mkdir -p "$SAVE"
cp saves/SAVE.DAT saves/RT.DAT saves/SAVE*.DAT saves/*.STH "$SAVE/"
LIFT_PROTO_DABI_STATS=1 ./out/amayui-cli --game-dir ../../links/install --appdata "$LD" \
  --present headless --skip-logo --audio off --time-limit 120 --log-level info \
  --plugin scripts/plugins/routes/scenario-save10-field.ts
```

```bash
# boot-240（ON 全闭包，新 closure）：
rg -n 'RegisterClassExA|CreateWindowExA|ShowWindow|EnumFontFamiliesExA|window    : guest primary|synthetic :|sync-call=' \
  .tmp/v13-onmac/on-unsplit.log
# 79  proc=004B92F0
# 162 CreateWindowExA（⇒ WM_CREATE 旧路）
# 164 ShowWindow（⇒ WM_SIZE 旧路）
# 274-275 EnumFontFamiliesExA 16 条族名（旧路）
# 3206 window ... wndproc=004B92F0 in-dispatch-table=yes
# 3208 synthetic : 定时器回调=0 续延=18
# 3209 sync-call=0 sync-call-ok=0 sync-call-stop=0
```

```bash
# SAVE10（旧 closure 105 根 + 并集 0x4B92F0；sync-call=42）：
rg -n 'EnumSystemLocalesA|\[dshow\] Graph|\[dshow\] ReceiveConnection|\[msg\] dispatch|sync-call=' \
  .tmp/v13-on/save10u2-saves.log
# 53062 EnumSystemLocalesA 2/2 次回调（旧状态机）
# 66443-66478 dshow Graph / ReceiveConnection / NotifyAllocator（真实走到）
# 69656 sync-call=42 sync-call-ok=42 sync-call-stop=0
```

```bash
# 旧 closure 105 根、无并集：WndProc 入口判据响亮停（本单冲突的既有实证）
rg -n 'sync-call=|EA 004B92F0|stop      :' .tmp/v13-on/save10b-stats.log
# 4583 [sync-call] ... EA 004B92F0 不是可派发的入口
# 4587 stop : unimplemented-slot @ eip=004123E3 ... 响亮停（shim user32!DispatchMessageA）
# 4598 sync-call=1 sync-call-ok=0 sync-call-stop=1
```

```bash
# routes 里没有任何一处提到这些回调触发器（0 命中）：
rg -n 'DestroyWindow|UpdateWindow|SendMessage|EnumDisplayModes|EnumFontFamiliesExA|EnumSystemLocalesA|timeSetEvent|D3DXLoadMesh|dshow|movie' \
  apps/emulator-lift/scripts/plugins/routes/*.ts | wc -l
# 0
```

补充：`on-unsplit.log:239/256` 只显示 winmm 的 `joyGetNumDevs` / `timeGetDevCaps`；`:3208` `定时器回调=0`。
`.tmp/v13-on/save10u2-saves.log:69655` 也 `定时器回调=0`、`:69659` `role=winmm dispatches=0`。
`docs/03-emulator/winmm-thread.md:57-67` 说明正常播放不 arm `timeSetEvent`（EOS 距当前 clock < 50ms 走直接
`EC_COMPLETE` 分支）。

### E. 统计 / 指纹口径（不重跑时可引用的既有读数）

- `LIFT_PROTO_DABI_STATS=1` 的汇总行（`run_app.cpp` 格式串）字段：`sync-call=宿主→guest 同步调用（S4a；
  入口判据之前）`、`sync-call-ok=status 0`、`sync-call-stop=非 0 上行（Stop/SEH/HANDOFF/BAIL）`。
- boot-240（新 closure ON，`.tmp/unsplit/report.md`）：`run_exit=0`、`stop_ea=00498AE4`、`frames=240`、
  arena `108595152/108595152/21`、`table_misses=0`、`sync-call=0`。
- SAVE10（旧 closure 并集）：`sync-call=42 ok=42 stop=0`；不带并集：`1/0/1`。
- `sync-call-stop` 非 0 时必须看 `stop` 行/`[sync-call] ⛔` 文案；本单尤其要看是否 `EA 004B92F0`。

### F. 已知“未做 / 待取证”（诚实边界）

- `UpdateWindow`、`DestroyWindow`、`SendMessageA` 的 shim 自身没有 `shimLog`；boot-240/SAVE10 日志不能证明
  它们"没触发"，也不能证明"触发了"。要判需 `LIFT_AOT_SHIM_TRACE=1`（或临时计数器）另跑；本轮只读未跑。
- dshow 的 19 个 `invokeGuest` 调用点并非每个都已列出 guest EA；`graph.cpp` 的 vtable 槽偏移与 `.lst`
  可逐条查，但本审计没有把 19 个全部静态解出（Q3 的 EA 是已锚样例）。迁移前必须补完整 EA 清单。
- DDraw / mesh / winmm 今天没有具名路由；要迁移必须先补路由或先在 shim 侧加 trace 取证。
- 未跑 `pnpm requirements validate`（改需求单不在本审计权限内），未构建/未跑游戏/未 commit。
