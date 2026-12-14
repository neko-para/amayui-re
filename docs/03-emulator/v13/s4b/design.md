# v13 S4b 只读设计：`0x4B92F0` D 入口 + WndProc 回调同步调用

- 日期：2026-12-15（win32；只读分析；未改产品代码、未构建、未跑测试、未 commit）
- 工作树：`E:\Projects\amayui-re` / `E:\Projects\amayui-re-dev`；分析时两者 HEAD 均为 `105d6f5c`（任务书给的 `70bf5001` 之后多了 `fc062813` / `105d6f5c` 两条无关的 CMake/test 提交），两树 `git status --porcelain` 均空。
- 输入：`docs/03-emulator/v13/wndproc/analysis.md` / `design-review.md`、`docs/03-emulator/v13/split8/`、`docs/03-emulator/v13/cb-migration/plan.md`、`docs/03-emulator/aot-function-abi-design.md` §13.3.4 / §13.9、当前源码。
- 读数基线（当前 artifact/日志，不是本轮重跑）：`specialized=807 skipped=525 of 1332`；`skip 0x4B92F0` 首因 `0x4B967B DestroyWindow`，`skip 0x4B99B7` 首因 `0x4B9A17 SendMessageA`，另有当前 skip 根 `0x4BA310` 首因 `0x4BA5CF CreateWindowExA`。证据：`docs/03-emulator/v13/split8/logs/on-repro-gen.log:1,269-271`。
- 本文的 `<待核>` 都是**必须实际 ON 构建/运行才知道**的，不把估算写成结论。
- 只读核对命令（本轮未写 `out/`）：`git -C ... status --short`、`rg`、`node tools/disasm-fn.mjs`；未 kill 任何进程，未改 dev 树。

---

## §1 结论与最小原子改动集

### 1.1 结论（先看）

1. **让 `0x4B92F0` 成为 D-ABI specialized 入口的最小集合**：
   - `C2`：`emitProtoCall` 的 `Mem` 静态已解析判据收紧为
     `absoluteSlotEa(op,&slot) && structure_.import_slots.count(slot) != 0`（`lift_gen_emit.cpp:5809-5816`）。
   - `DestroyWindow` / `ShowWindow` 两个 **shim** 改成 `sync-if-available`，并把这两个槽加入 `shimShellMigrated`（`0x4B92F0` 的 D 体内只有这两个 kTakeControl call 站点：`0x4B967B`、`0x4B9689`）。
   - 仅此三项（在 C2 已存在时）可让 `0x4B92F0` 去掉 S5 skip。
2. **`SendMessageA` 不是 `0x4B92F0` 的阻挡**：它只在独立 root `0x4B99B7`（`jpt_4B9869` case 2，`closure.txt:689`），站点 `0x4B9A17`。要让 `0x4B99B7` 特别化，再迁 `SendMessageA` shim + 把槽 `0x0051D3B0` 加入壳清单。
3. **`CreateWindowExA` / `UpdateWindow` 不是 `0x4B92F0` D 体的 call 站点，但它们是同一个 WndProc 生产者家族的宿主入口**：
   - `CreateWindowExA` 站点 `0x4BA5CF`、`ShowWindow` 站点 `0x4BA688`、`UpdateWindow` 站点 `0x4BA68F` 在 root `0x4BA310`（主窗口创建函数，`closure.txt:690`）；`0x4BA310` 当前首因正是 `0x4BA5CF CreateWindowExA`。把这两个 shim 也迁移并加槽，预计 `0x4BA310` 也可特别化。
   - `DispatchMessageA` 在 S4a 已有同步路径（`user32_window.cpp:945`），**旧路兜底 `:947` 必须继续保留**给 OFF / 无哨兵 / 帧登记失败；本次不需要再迁移它，也不应删兜底。
4. **严格最小与推荐批次**（提交前 C2 至少要已在历史里）：
   - **Tier A（只解锁 `0x4B92F0`）**：C2 + `DestroyWindow`/`ShowWindow` 同步 + 2 个槽 ⇒ 预计 `807→808`（`skipped 525→524`）。
   - **Tier B（+`0x4B99B7`）**：再加 `SendMessageA` 同步 + 槽 ⇒ 预计 `807→809`（`524→523`）。
   - **Tier C（推荐本轮 WndProc 家族批次）**：再加 `CreateWindowExA`/`UpdateWindow` 同步 + 槽 ⇒ 预计 `807→810`（`522`）；其中 `0x4BA310` 的解锁是 `<待核>`。
   - `DispatchMessageA` 的槽是否加入壳清单**不是本轮必需**；它当前没有 D 体站点，且旧兜底仍在。若以后加入，计数为 42+6=48 而非 47。
5. **原子性结论**：C2 可以单独作为前一条提交（它本身不改变当前 `specialized/skipped`，因为受影响的两个 root 本就 skip）；但 **同一个 producer 的 shim 迁移与对应槽加入 `shimShellMigrated` 必须同提交**（或 shim 迁移先于槽入壳，且该提交必须带 C2）。不能在 `0x4B92F0` 非 D 入口时把 WndProc 生产者 shim 改成无条件 sync：ON 下 boot/`ShowWindow` 会走到 `@lift_proto_sync_not_dabi` 响亮停。**不要**加“只在 `@lookup_entry.kind==0` 时走 sync”的静默旁路——那违反 §13.3.4 的响亮停判据。
6. **范围边界**：本轮只处理 WndProc 家族（5 个旧生产者 + 已 sync 的 Dispatch）。`REQ-01M9SD822...` 的其余 6 个生产者（font / DDraw / dshow / mesh / winmm / locale）仍需各自的前置（`0x45EAC0` fs/gs、callback EA 入根、状态机同步化等），本单仍不应因 WndProc 解锁而收口。

### 1.2 最小原子改动文件

- `src/gen/lift_gen_emit.cpp`：C2 判据 + 同步注释（`5805-5807` 的旧注释“只排除非 absoluteSlotEa”必须改；`5814-5816`）。
- `src/gen/lift_iat.h`：按 Tier 把 2/3/5 个槽追加到 `shimShellMigrated`；同步更新 `155-158`、`242-249` 的过时“回调生产者绝不能入壳”注释。
- `src/win32-shim/user32_window.cpp`：按 Tier 迁移 producer（共用 helper 见 §3）；保留 `startWndProc`/`finishShim` 作为 OFF/Unavailable fallback；`DispatchMessageA` 的 `dispatchWndProcSync`/旧兜底保持。
- 可选（本设计建议，见 §6）：一个纯 C++ 行为守卫（扩 `tests/sync_call.cpp` 或新小 target），测 Normal 副作用与非 Normal 不副作用；**不新增 mutation 条目**。
- **不需要改**：`kTakeControlImports`（`lift_iat.cpp:51-62`）、`IatModel` 的 `modelled` 公式（`:92`）、`lift_gen.cpp` 的槽筛选（`4884-4892`）、`core/guest_call.{h,cpp}`、`aot` 的同步帧/SEH 实现。目标态清理 `kTakeControlImports` 是后续事情。
- 提交建议：
  1. `fix: tighten D-ABI Mem call static-resolution to import slots (C2)`（可独立；含注释；可选扩 `dabi-jmp-handoff` 形状锁）。
  2. `feat: migrate WndProc callback producers to host→guest sync calls (S4b)`（Tier C；或 Tier A/B 拆成两条），同一条里包含 shim 与槽入壳；若 C2 尚未落，则把 C2 并进该条，不能只带槽/只带 shim。
  - Tier A/B 可作为安全中间态：C2 已在前，`0x4B92F0` 已是 D 后，后续再迁 `SendMessageA` 或 `CreateWindowExA`/`UpdateWindow`；它们不会让已解锁的 root 再坏。

---

## §2 逐生产者迁移表

### 2.1 站点与槽（当前 EA）

| 槽 EA / 目标 | 站点 / 所在 root | 当前旧路续延 | 同步 Normal 直接结果 | 必须/应该 |
|---|---|---|---|---|
| `0x0051D35C` `user32!CreateWindowExA` | `0x4BA5CF`（root `0x4BA310`）；`CreateWindowExA` 自身在 `user32_window.cpp:258-276` 触发 `WM_CREATE` | `startWndProc(..., kWmCreate, 0,0, 4+call.stdcall_bytes, "CreateWindowExA/WM_CREATE", cont)`；cont：`hwnd` 的 WndProc 返回 `0xFFFFFFFF` ⇒ `destroyWindow(hwnd)`、`*out=0`；否则 `*out=hwnd`；`finishShim(call,true)` 置 `take_control` | 参数 `{hwnd,kWmCreate,0,0}`；Normal 时执行同一判定：`r.eax==0xFFFFFFFF` ⇒ `destroyWindow(hwnd)` 且 `call.result=0`，否则 `call.result=hwnd` | Tier C（解锁 `0x4BA310` 并完成 WndProc 旧路家族）；非 `0x4B92F0` 必需 |
| `0x0051D348` `user32!DestroyWindow` | `0x4B967B`（root `0x4B92F0`）；实现 `281-305` | `WM_DESTROY`；cont：`destroyWindow(hwnd)`、`*out=1`；`take_control` | 参数 `{hwnd,kWmDestroy,0,0}`；Normal ⇒ `destroyWindow(hwnd)`、`call.result=1` | **Tier A，`0x4B92F0` 必需** |
| `0x0051D34C` `user32!ShowWindow` | `0x4B9689`（root `0x4B92F0`）；`0x4BA688`（root `0x4BA310`）；实现 `307-334` | 回调前先写 `w->visible = cmd != 0`；仅 `proc!=0 && cmd!=0` 发 `WM_SIZE`，高 16 位 `client_h`、低 16 位 `client_w`（`lparam`）；cont：`*out = old ? 1 : 0`（忽略回调 EAX）；`take_control` | 参数 `{hwnd,kWmSize,0,lparam}`；Normal ⇒ `old ? 1 : 0`；`old` 仍是回调前的 `visible`；其余 outcome 不写结果 | **Tier A/C，`0x4B92F0` 必需** |
| `0x0051D32C` `user32!UpdateWindow` | `0x4BA68F`（root `0x4BA310`）；实现 `336-364` | 先 `!dirty ⇒ call.result=1`（不发回调）；`proc==0 ⇒ validateAll + result=1`；否则 `WM_PAINT` cont：`validateAll(*w)`、`*out=1`；`take_control` | 仅 dirty 且 `proc!=0` 时：参数 `{hwnd,kWmPaint,0,0}`；Normal ⇒（重新 `find(hwnd)` 后）`validateAll(*w)`、`call.result=1`；非 Normal 不 validate | Tier C（`0x4BA310`）；非 `0x4B92F0` 必需 |
| `0x0051D404` `user32!DispatchMessageA` | 实现 `917-956`；S4a `:945` 已 sync | 已 sync：`dispatchWndProcSync(..., "DispatchMessageA/WndProc", ...)` 的 Normal 为 `call.result=r.eax`；`:947-955` 只是 fallback：`startWndProc(..., cleanup=4+call.stdcall_bytes, cont 取 r)` | 已实现：`api="DispatchMessageA/WndProc"`、args 4、哨兵；Normal `call.result=r.eax` | 本轮**不需要再迁**；不要删 `:947` fallback |
| `0x0051D3B0` `user32!SendMessageA` | `0x4B9A17`（root `0x4B99B7`）；实现 `976-1000` | `proc==0 ⇒ defWindowProcHost`；否则 `WM_*` 当前消息，cont：`*out=EAX`；`take_control` | 参数 `{hwnd,msg,wp,lp}`；Normal ⇒ `call.result=r.eax`；`proc==0` 直接 `defWindowProcHost` | **Tier B，`0x4B99B7` 必需（不是 `0x4B92F0` 必需）** |

> `kTakeControlImports` 其余 4 项（`kernel32!EnumSystemLocalesA` / `RaiseException` / `RtlUnwind`、`gdi32!EnumFontFamiliesExA`）不在本 WndProc 批次；`RaiseException`/`RtlUnwind` 是 SEH 形状、`EnumSystemLocalesA`/`EnumFontFamiliesExA` 是其他生产者，仍按原样排除。
> `0x4B92F0` 的 4 个非 IAT 绝对 call 不属这张表（见 §4.3）。

### 2.2 旧路续延的细节（迁移时不能丢）

- `CreateWindowExA`：`win->proc != 0` 才走回调；窗口 style 的全屏/宿主形态判定在回调**之前**（`user32_window.cpp:238-257`），同步化不能移动它。Normal 尾部不要使用回调前的 `HostWindow* win`，只用 `hwnd`（回调可能销毁窗口）。
- `DestroyWindow`：`w->proc != 0` 才发 `WM_DESTROY`；无 `proc` 直接 `destroyWindow + result=1`（`:303-304`）。Normal 的 `destroyWindow` 是**回调返回后**的宿主副作用，不能提前到回调前。
- `ShowWindow`：`visible` 在回调前写入是既有语义（`:314-315`）；Normal 接续结果用 `old`（回调前的值）而不是回调 EAX。`cmd==0` 不发 `WM_SIZE`，直接 `old?1:0`（`:317`）。
- `UpdateWindow`：`!dirty` 时不发 `WM_PAINT`，结果 1（`:343-346`）；`proc==0` 时直接 `validateAll`（`:347-351`）；只有真正走回调的 Normal 才在返回后 `validateAll`。回调可能销毁窗口，Normal 接续要重新 `find(hwnd)`（旧 cont 就是这样做，`:357`）。
- `SendMessageA`：`proc==0` 的 `defWindowProcHost` 路径仍在（`:986-989`）；同步分支只替换 `startWndProc` 之后的路径。
- `DispatchMessageA`：现有同步分支已处理；旧 fallback 的 `startWndProc` 仍保留，OFF/无哨兵时行为不变。`dispatchWndProcSync` 的 `call.result=0`、`take_control`、SEH 映射照旧（§3）。

### 2.3 为什么 `0x4B92F0` 还需要 C2

当前 `0x4B92F0` 在 C1 后的首个 S5 fail 是 `0x4B967B DestroyWindow`（`split8/on-repro-gen.log:269`）；处理 DestroyWindow/ShowWindow 后，函数后半还有四个 `call [非 IAT 绝对全局]`：
`0x4B9A2E` / `0x4B9A6D`（`[0x0055E1B8]`）、`0x4B9AE1`（`[0x0055E1D0]`）、`0x4B9F60`（`[0x0055E1CC]`）。它们不是 PE 导入槽（`analysis.md` §2.2D）；当前 Mem 分支只判断 `absoluteSlotEa`，会误当静态已解析并落到最终 S5 fail（`lift_gen_emit.cpp:5809-5850`）。C2 把它们送到动态 HANDOFF，才不再挡 D 入口。它们与 `kTakeControlImports`/槽清单无关。

---

## §3 同步调用形状 / 边界

### 3.1 复用哪个形状

- **复用 `proto::callGuestSync` 的完整形状**：`guestSyncSentinel(cpu,&why)` 取得桩页发号的哨兵；`args` 固定 4 个 `std::uint32_t`；`argc=4`；`api` 用每个生产者的字面量帧名（见 §2 表的 `"X/WM_*"` / `"SendMessageA/WndProc"` / `"DispatchMessageA/WndProc"`）。不要写字面量哨兵（`AGENTS.md §12.8-2`）。
- **不要原样复用 `dispatchWndProcSync`**：它把 `api` 硬编码为 `"DispatchMessageA/WndProc"`，并且直接写 `call.result=r.eax`；`CreateWindowExA` 需要在 Normal 后先处理 `0xFFFFFFFF`、`ShowWindow` 要忽略回调 EAX、`UpdateWindow` 要 validate，且都要在 Normal 后才知道 kind。建议拆成两层：
  1. `bool callWndProcSync(X86&, hwnd, msg, wp, lp, const char* api, proto::GuestSyncResult* out)`：窗口/proc 可用性 + `guestSyncAvailable()` + `guestSyncSentinel` + `callGuestSync`，**只返回结果**；不使用 `ShimCall`。
  2. `void settleWndProcSync(X86&, ShimCall&, const GuestSyncResult&, ...)` 或一个共享 outcome 映射：Normal 留给调用方的 host continuation（返回该生产者算出的 result）；Stop/Seh/Redirect/Bail 统一按 §3.3 写 `call`/`cpu`。
  - `DispatchMessageA` 可继续用现有 `dispatchWndProcSync`，或者改为调用同一底层 helper 后再走 Normal `r.eax`，必须保持它的现有 `api`/结果/兜底行为逐字不变。
- `callWndProcSync` 对“无窗口/无 proc”应返回“不适用”而不是 `Unavailable`，否则生产者会把无回调路径误当同步不可用而走旧路。调用方在进入 helper 前已有 `!w || w->proc==0` 分支（见 §2 表）。
- **OFF 判据顺序必须照 S4a**：先 `!proto::guestSyncAvailable()` 直接返回 false（不占哨兵桩槽、不打周期日志），再看 `guestSyncSentinel` 是否为 0（无桩页/无注册表），最后才 callGuestSync。`:151-160` 的注释就是这条纪律。OFF 构建/无生成物必须继续走 `GuestCallStack` 的 resume 路径；OFF 行为不变是硬要求。
- **`--proto-dabi-skip-unsupported` 探针模式不会误判 skip**：probe 是**生成期**的 `FnEmit` 再发射（`lift_gen_emit.cpp:11721-11758`），`emit_support=false`，不链接也不执行生成的 IR；`callGuestSync` 是运行期链接期接缝，probe 不检查它。probe 也会经过同一份 `emitProtoCall`/C2/槽集合。若 WndProc 仍因漏槽/C2 被 skip，probe 会如实记 skip，而不是“因为 callGuestSync 不在场”误判。`+LIFT_AOT_PROTO_DABI_SKIP=ON` 的产品构建里，若仍有 skip，运行时 sync shim 会响亮停，这正是要避免的。

### 3.2 每个 `GuestSyncKind` 在 shim 里的写法（对照 S4a `dispatchWndProcSync`）

| kind | `call.result` | `call.take_control` | `cpu.eip` | 宿主副作用 / 备注 |
|---|---|---|---|---|
| `Normal` | 生产者自己的正常值（§2 表；`Dispatch`/`SendMessage` = `r.eax`） | `false` | 不写（之后 `invokePrepared` 弹 `4+call.stdcall_bytes` 并写 `ret_ea`） | **只有 Normal** 执行旧续延的副作用：CreateWindowExA 的 `-1` destroy、DestroyWindow 的 destroy、UpdateWindow 的 validateAll；ShowWindow 用 `old`；回调的 EAX 被 ShowWindow 忽略 |
| `Stop`（含 `callee` 入口 `kind!=0` 的 `@lift_proto_sync_not_dabi`） | `0` | `false` | 不写（`invokePrepared` 仍会弹参并写 `ret_ea`；`cpu.running=false` 使 outcome 为 `Stop`） | 不执行任何 host 续延/副作用；`cpu.stop_why` / `stop_kind` 由 IR/runtime 保留。入口非 D ⇒ 响亮停并点名 EA（`lift_abi.cpp:1525-1546`） |
| `Seh` | `0` | `true` | `kSehDispatchEa`（`r.next` 即它） | 不执行续延；sync 帧**保留**（`retainSyncFrameForSeh`），等 `AotHost::pumpSyntheticEas` 在 SEH 派发收口后 `popRetainedSehFrame`（`aot_run.cpp:246-260`） |
| `Redirect`（status `0x40000000`） | `0` | `true` | `r.next` | 不执行续延；帧已 pop；交给宿主按 `next` 继续；外层 `invokePrepared` 归 `ShimOutcome::Redirect` |
| `Bail`（status `0x80000000` 与 EA 的位或） | `0` | `true` | `r.next`（弹出的 `ret` 目标） | 同上；**注意**在 shim 出口与 `Redirect` 合并为 `ShimOutcome::Redirect`（见 §7 `<待核>`） |
| `Unavailable` | 不写 | 不写 | 不写 | 返回 false，走旧 `startWndProc` 路径。**结构性不可用**（OFF/无桩页）与 `callGuestSync` 前置失败（栈不足/帧登记失败等）都返回这个 kind（见 §7 风险） |

> `callGuestSync` 在 status 3 时已把 9 槽（含 ESP）写回 `cpu`，且不弹参（`lift_abi.cpp:1641-1660,1679-1702`）；shim 只在该映射里写 `cpu.eip`/`take_control`，不要重建帧。status 非 3 时它已 `popSyncFrame`（`:1661-1677`）。Frame 注销失败本身会置停并返回 `Stop`（`:1662-1676`）。

### 3.3 SEH / `GuestCallStack` 帧登记对每个生产者的要求

- 每个生产者只调用一次 `callGuestSync`（WndProc 一次回调）；**不要**自行 `pushSyncFrame`/`popSyncFrame`/`retainSyncFrameForSeh`。这些都在 `callGuestSync` 内（`lift_abi.cpp:1625-1677`），边界槽 = `frame_esp = cpu.esp() - 4*(4+1)`（WndProc 参数 4 个，含哨兵的 5 字）；`pushSyncFrame` 只接受已提交栈、`slot_value` 非零（`guest_call.cpp:162-191`）。
- 每个生产者的 `api` 标签必须是稳定字符串字面量（`GuestCallStack::Frame::api` 存的是指针，`guest_call.h:112`）；用 §2 表的逐生产者名字，便于 SEH 诊断点名。
- 可重入：WndProc 内再发 `SendMessage`/`ShowWindow`/`DestroyWindow` 时，每个同步调用各压一层同步帧（LIFO）；`pumpSeh` 用登记的最内层边界，不扫 `kContinuationEa`（`aot_run.cpp:275-287`）。`PushSyncFrame` 的 `boundary_esp` 是当前 guest 栈顶，嵌套调用压得更低；SEH 边界取最内层。**不要**在回调里 `push` 参数到 guest 栈（宿主 C++ 栈可嵌套）。
- `pumpSeh` 现有两条响亮停（SlotMismatch / 有帧但 NoBoundary）不变；`AotHost::pumpSyntheticEas` 只在 `!seh_.busy() && hasRetainedSehFrame()` 时 pop（`aot_run.cpp:254-260`）。如果 shim 走 shell 且 status 3 被 D 调用点转成 HANDOFF，保留帧仍在；SEH 泵和后续 pop 是同一套。
- 生产者不要调用 `startWndProc`、不要写 `kContinuationEa`；`kContinuationEa` 的旧语义只给 OFF/Unavailable 和其他未迁生产者保留。

### 3.4 `call.stdcall_bytes` / 清理字节：sync 与 resume 是否一致

- **字节数公式相同，但执行时机不同**。旧路 `startWndProc` 把 `4u + call.stdcall_bytes` 作为 `cleanup` 传给 `GuestCallStack::start`；`resume` 成功时执行 `cpu.esp = saved_esp + cleanup`、`cpu.eip = f.ret_ea`、`cpu.eax = shim_result`（`guest_call.cpp:148-151`）。其中 `saved_esp` 是发起 shim 入口的 esp（指向它的返回地址），所以是“发起 shim 的返回地址 + 它的 stdcall 参数”共 `4+stdcall_bytes`。
- 同步路**不把 `cleanup` 传给 `callGuestSync`**（接口本来就没有这个参数）：回调帧的 `argc` 个参数 + 哨兵由 guest 自己 `ret n` 弹掉；发起 shim 的 `4 + call.stdcall_bytes` 由 `invokePrepared` 在 `call.take_control == false` 时执行（`shims.cpp:750-754`）。`call.stdcall_bytes` 仍由 `prepareLocked` 的 `cleanup - 4` 得到（`shims.cpp:561-579,650-653`），**不要**在 shim 里改它，也不要填 `popped_bytes`（只有旧 `finishGuestCallback` 需要）。
- Normal：两边最终 esp/eip 相同（旧路 `saved_esp+4+bytes` / `ret_ea`；新路 `invokePrepared` 弹 `4+bytes` / 写 `ret_ea`）。Stop：新路照 S4a `take_control=false`，`invokePrepared` 仍会弹参并写 `ret_ea` 后按 `Stop` 收口；旧路 `take_control=true` 时由续延收尾，停止路径不执行续延。**这是一处可能的 stop 现场差异**（见 §7），但与本轮 S4a 的口径一致。
- Seh/Redirect/Bail：`take_control=true`，外层 `invokePrepared` **不弹**发起 shim 的参数（`shims.cpp:750`）；由 `cpu.eip=next`/`kSehDispatchEa` 原样上行。⛔ 不要为了“补干净”再加一次 `cleanup`（双弹栈）。

---

## §4 槽入壳与 C2

### 4.1 槽入壳后 `%ShimOut` 是否成立

- 同步化后 **Normal 不再设 `take_control`**：shim 正常执行完，`invokePrepared` 弹发起 shim 的返回地址 + 参数并写 `ret_ea`，分类为 `ShimOutcome::Normal`；`%ShimOut.esp` 的断言要求 `out->r[4] == sp + oc.cleanup`（`lift_abi.cpp:1433-1454`），此时 `oc.cleanup = 4+stdcall_bytes`，成立。因此这些 kTakeControl 槽在同步化后可作为普通壳槽。
- **Normal / Stop / Seh / Redirect 都落在 `%ShimOut` 的闭集合内**（`shimShellStatus` `lift_abi.cpp:1354-1363`；壳调用点消费 9 槽和 status，`lift_gen_emit.cpp:5878-5966`）：
  - Normal ⇒ status 0，D 调用点把 9 槽落回 SSA 并 `br bb_<ret>`。
  - Stop ⇒ status 1；调用点非 0 出口交给上层/宿主停。
  - Seh ⇒ status 3；**当前壳调用点（S1 临时偏离）把 status 3 转成 HANDOFF `0x40000000` + next=`kSehDispatchEa`**（`lift_gen_emit.cpp:5936-5947`），不是就地泵；这是既有 S1 口径，本轮不改，宿主仍会在块边界看到 SEH pending。不要把“status 3 变成 HANDOFF”当作静默；它是已知的临时出口。
  - Redirect ⇒ status `0x40000000` + next；调用点非 0 出口 HANDOFF，宿主从 next 继续。
- **Redirect 在 sync 路径何时出现**：
  1. 回调 D 体在同步调用内部没有 `ret` 回哨兵，而是通过 HANDOFF（`@lift_proto_step`/`@lift_proto_shim_stub` 返回一个非哨兵的正 EA，或 `jmp`/尾转离开）离开；`@lift_call_guest_sync` 的 `cs_chk_ho`/`cs_cont_*` 循环把它收成 status `0x40000000`（`lift_gen_emit.cpp:10537-10633`），C++ `callGuestSync` 归 `Redirect`。
  2. `Bail`（回调 `ret` 弹出的返回地址不是哨兵）在 `dispatchWndProcSync` 风格的映射里同样 `take_control=true` + `cpu.eip=r.next`；外层 `invokePrepared` 只看 `take_control/eip`，因此也归 `ShimOutcome::Redirect`（丢失 Redirect/Bail 之分，见 §7）。
  - WndProc 自身正常 `ret 16` 回到哨兵 → Normal，不出现 Redirect。
- **槽数**：当前 `shimShellMigrated` 42（`lift_iat.h:163-318`；`rg "if \(m == .* && n == .*\) return true;"` 计 42）。Tier A +2=44，Tier B +3=45，Tier C +5=47；若再加 `DispatchMessageA` =48。每个新增槽会在 support 里发一个 `@shim_p0_<slot>` 壳（`lift_gen_emit.cpp:10693-10733`），split>1 时外部 linkage/其他份 declare（split8 已实现），adds 的字节量很小，但需重读 `max-part`。
- **`s7-iat` / `IatModel` 是否阻止壳或要同步改**：
  - `lift_gen.cpp:4884-4892` 的 `shim_shell_slots` **只看 `opt.s7 && opt.shim_import` + `shimShellMigrated(imp.module, nm)` + `PeImage::imports`**；`lift_gen.cpp:4844-4847` 的 `import_slots` 也是无条件按 PE imports 建。没有 `mayTakeControl` 过滤，也没有 `modelled` 过滤。
  - `lift_iat.cpp:51-62` 的 `kTakeControlImports` 只用于 `buildIatModel` 的 `row.modelled = (fn!=nullptr) && !mayTakeControl(...)`（`:92`）；`modelled=false` 的消费者是 `lift_struct.cpp:704-710` 的 U/结构调用 esp 建模，不是 D 壳发射。D 发射器读的是 `shim_shell_slots`（`lift_gen_emit.cpp:5673-5679` 等），不读 `IatModel`。
  - ⇒ **不需要为了“入壳”改 `modelled` 或 `kTakeControlImports`**；这些 shim 仍可能在异常族下置 `take_control`，`modelled=false` 仍正确。`[shim-meta]` 仍会把它们算作 unmodelled，这是预期读数，不是失败。`lift-s7-iat` 的 `modelled==false` 合成用例应保持绿。
  - 需要同步改的只是**注释**：`lift_iat.h:155-158`、`242-249` 现在说“回调生产者不在壳清单、壳会改续接形状”；同步化后这句在 Tier A/B/C 上不再成立，应改成“旧路径续接只作 OFF/Unavailable fallback；正常路走 sync，故可入壳”。`kTakeControlImports` 自身注释（`lift_iat.cpp:35-45`）仍是“可能 take_control 的名单”，保留但可补一句“其中 WndProc 族在正常路已同步化”。
- **不要**删除 `DispatchMessageA` 旧兜底；也**不要**为了“让清单干净”删掉 `finishShim`/`startWndProc`：它们仍是 OFF/Unavailable、测试夹具和未迁生产者的正确路径（`startWndProc` 仍是 `guest_call` 旧语义的唯一入口，见 `user32_window.cpp:120-138`）。

### 4.2 为什么加槽与迁 shim 必须配对

- 若**只把槽加入 `shimShellMigrated` 而 shim 仍是旧路**：旧 shim 的 `finishShim` 仍设 `take_control=true`，`invokePrepared` 会把“Take control + eip=WndProc”归成 `ShimOutcome::Redirect`（`shims.cpp:775-780`）；壳的调用点不是 Normal，而是 `0x40000000` 的 HANDOFF。这样 `0x4B92F0` 的 D 体不会按“真调用后继续”的 SSA 形状走，而是放弃本帧，并依赖旧 `GuestCallStack` 续延；这与目标态/壳契约相冲突，且会掩盖迁移遗漏。**不允许**把这种半迁移当中间态。
- 若**只把 shim 改成 sync-if-available 而还不是 D 入口**：ON 下 `callGuestSync` 的 `@lookup_entry.kind != 0` 会 `@lift_proto_sync_not_dabi` 置 `Stop`（`lift_abi.cpp:1525-1546`）；WndProc 的 `CreateWindowExA`/`ShowWindow` 在 boot 就会触发该 loud stop。若只迁 `DestroyWindow` 不迁 `ShowWindow`，boot 仍可能在 `ShowWindow` 走旧路；但只迁 `ShowWindow` 就会在 boot 炸。因此本批 producer 与 D 入口必须在同一个可验证提交里就绪。
- 若**只做 C2**：0x4B92F0 仍被 `DestroyWindow` 挡，`skip` 首因仍是 `0x4B967B`（或 `0x4B9689`），`specialized/skipped` 不变；C2 是安全的独立前置提交。C2 的其余站点在 `_WinMain`（2 个，fs/gs skip，不能特别化）和非 closure 函数（7 个，sub_4057B0 等），不影响当前读数。

### 4.3 C2 判据精确核对

- 当前代码（`lift_gen_emit.cpp:5809-5816`）：
  ```cpp
  if (op.kind == OpKind::Reg || op.kind == OpKind::Mem) {
      bool statically_resolved = false;
      if (op.kind == OpKind::Reg) {
          statically_resolved = structure_.import_call_sites.count(in.ea) != 0;
      } else {
          std::uint32_t slot = 0;
          statically_resolved = absoluteSlotEa(op, &slot);
      }
      if (!statically_resolved) { ... dynamic HANDOFF ... }
  }
  ```
- 改成：
  ```cpp
  std::uint32_t slot = 0;
  statically_resolved = absoluteSlotEa(op, &slot) &&
                        structure_.import_slots.count(slot) != 0;
  ```
- **不会误放行未迁 IAT 槽**：IAT 槽 `absoluteSlotEa` 为真且 `import_slots.count(slot)` 为真 ⇒ `statically_resolved=true` ⇒ 不进动态分支；它前面也没命中壳/ thunk/reg 壳分支（被迁移清单排除） ⇒ 走到末尾 `fail("proto-dabi v13 S5: call site ...")`（`lift_gen_emit.cpp:5849-5850`），仍是响亮 S5 fail。**不要**把判据换成 `shim_shell_slots.count(slot)`；那会把未迁 IAT 槽丢进动态 HANDOFF，绕过壳的栈清理/闸门。
- **非 IAT 绝对 call**：`absoluteSlotEa` 真但 `import_slots.count(slot)==0` ⇒ `statically_resolved=false` ⇒ 动态 HANDOFF。4 个 WndProc 站点全部在 `0x4B92F0`（不在 `0x4B99B7`）：`0x4B9A2E`/`0x4B9A6D` 读 `[0x0055E1B8]`，`0x4B9AE1` 读 `[0x0055E1D0]`，`0x4B9F60` 读 `[0x0055E1CC]`；返回地址 `0x4B9A34` / `0x4B9A73` / `0x4B9AE7` / `0x4B9F66` 都在本函数本地块，按分析/设计复审 `dispatchable(ret)` 的 `ownerOf!=0/未 dropped/非桩页` 应成立（`analysis.md` §2.2D；设计复审 §3.3；构建日志确认，`<待核>`）。它们会走 `readValue(op)`（在 `pushValue` 前，`lift_gen_emit.cpp:5832-5839`）然后 `emitProtoHandoff(..., HandoffKind::Dyn)`。只要 `0x4B92F0` 特别化，发射器会读到 4 个站点；目标值仅在运行期读。若其中某个 `dispatchable(ret)` 不成立，会响亮 `fail`，不会静默。
- `import_slots` 填充时点：`lift_gen.cpp:4844-4847` 在 `analyzeStructure`（`:4808-4811`）之后、`shim_shell_slots` 构造（`:4884-4892`）之前、`emitBodies`/`emitModuleSplit` 之前；它无条件从 `PeImage::imports` 填入，与 `--no-s7`/`--no-shim-import` 无关。故 FnEmit 在 `:5809` 读 `structure_.import_slots` 时表已完整。
- 注释同步：`:5805-5807` 的“`call [mem]` 的操作数不是 `absoluteSlotEa`（纯绝对 IAT 槽；那种站点的槽已知，保持现状）”，C2 后应是“不是 `import_slots` 中的一项；未迁 IAT 槽仍静态已解析并落 S5 fail”；`:5835-5840` 的“本帧放弃”注释可按需核对，不改变判据。
- `absoluteSlotEa` 的其他使用者：`lift_gen.cpp:4835/4861`（导入 thunk 解析，后面都强制查 `import_slots`）、`lift_gen_emit.cpp:6081`（U 体本就 `absoluteSlotEa && import_slots`）等；C2 是让 D 体与 U 体对齐，不波及其他分支。

---

## §5 验证读数与命令计划

> 全部在 **dev** 树 `E:\Projects\amayui-re-dev\apps\emulator-lift` 做；不碰 main 的 `out/` 和任何 `out-user/`。
> 用户口径：当前产品形状 = **OFF / split=8**；验证用 **ON / split=8 / 全 1,332 根**（不再用 split=1 做题眼）。只构建 target，默认并行，⛔ 不用 `-j1`、⛔ 不跑全量 490 test target（z-applocal 竞态）；如遇偶发 `Access is denied`，对同一 target 重跑。

### 5.0 前置

```powershell
$root = 'E:\Projects\amayui-re-dev'
Set-Location "$root\apps\emulator-lift"
git -C $root status --short                 # 应为空（本次只读分析不写代码）
node "$root\tools\experience.mjs" status    # 期望 INACTIVE；⛔ 不 kill 任何进程
Test-Path "$root\links\install"             # 应 True
Test-Path "$root\saves\SAVE10.DAT"          # SAVE10 用
```

### 5.1 ON / split=8 配置与构建

```powershell
# 当前 dev out 是 OFF/split=8；切 ON 前清除同形状旧生成物，避免旧 part 混入（按 split8/design.md §5.3 口径）
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.split.txt, .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re-dev/apps/emulator-lift/aot/closure.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" `
  "-DLIFT_AOT_SPLIT=8"

# 只先生成（generator + --closure-gate），不编测试 target
cmake --build out --target emulator-lift-aot-generated 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-s4b\on-gen.log"
"gen_exit=$LASTEXITCODE"

# 只编产品 target（会编译 8 个 part obj 并链 amayui-cli）
cmake --build out --target amayui-cli 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-s4b\on-cli.log"
"cli_build_exit=$LASTEXITCODE"
```

- 产品生成命令带 `--quiet`（`src/gen/CMakeLists.txt`），所以 **`lift-gen: [shim-shell] slots=` / `sites=` 未必出现在产品 build log**；不要因此误判。`specialized/skipped` 与 skip 明细来自覆盖报告，仍应出现。
- `closure.txt` 是 1,332 行（`rg -c '^0x' aot/closure.txt` = 1332）；同 `roots-1332.txt` 口径。`import_slots`/shell 槽的槽 EA 必须与导入表一致。

### 5.2 生成读数（按当前 1,332 根）

```powershell
$g = "$root\.tmp\v13-s4b\on-gen.log"
rg -n "proto-dabi: specialized=|proto-dabi:   skip 0x4B92F0|proto-dabi:   skip 0x4B99B7|proto-dabi:   skip 0x4BA310|proto-dabi-handoff-sites" $g
rg -n "proto-dabi:   skip" $g | ForEach-Object { if ($_ -match 'S5: call site') {'S5'} elseif ($_ -match 'fs:/gs') {'fsgs'} elseif ($_ -match 'x87') {'x87'} elseif ($_ -match 'div/idiv') {'div'} elseif ($_ -match 'D-D canonical') {'canonical'} elseif ($_ -match 'atomic') {'atomic'} else {'other'} } | Group-Object | Sort-Object Name

# 若从非 quiet 的小根集 generator 调用或 build log 能读到：
rg -n "\[shim-shell\] slots=|\[shim-shell\] sites=" $g
```

期望（Tier C，`0x4BA310` 也解锁时）：

- `proto-dabi: specialized=810 skipped=522 of 1332`（Tier A/B 则分别 `808/524`、`809/523`）；**这是预计，必须实测；不要把它当测试断言**。
- `skip 0x4B92F0` / `skip 0x4B99B7` / `skip 0x4BA310` **不再出现**（Tier B 只前者两者；Tier A 只剩 `0x4BA310`）。
- S5 skip 91 → 88（Tier C；Tier B 89、Tier A 90），其它类别（fs/gs 234、x87 152、div 29、D-D 9、atomic 4、S5/B 1、其它 5）不应因本改动自行增加；新增 skip 类别应先查是否是 C2 动态 HANDOFF 的 `<待核>`。
- `[shim-shell] slots=` 期望 47（Tier C；Tier B 45；Tier A 44）；产品 quiet 日志看不到时，从非 quiet generator 或静态核对。`[shim-shell] sites=` 应随新特别化 root 增加。
- `proto-dabi-handoff-sites` 的 `dyn=` 可能增加（C2 的 4 个站点，以及其它新特别化 root 的动态调用）；以实际日志为准。

### 5.3 核 `@lookup_entry` 与 split manifest

```powershell
# split=8：@lookup_entry 在 part0；le_hit_4B92F0 生成条件是 0x4B92F0 ∈ eff_proto
rg -n "le_hit_4B92F0|le_hit_4B99B7|le_hit_4BA310" .\out\aot\lift_aot.part*.ll
# 期望：0x4B92F0（以及 Tier B/C 的 0x4B99B7）命中；@lookup_entry 的 switch 含
#   4952816 = 0x4B92F0 -> label %le_hit_4B92F0
rg -n "4952816, label %le_hit_4B92F0" .\out\aot\lift_aot.part*.ll

.\out\emulator-lift-gen.exe --verify-split .\out\aot --split 8
Get-Content .\out\aot\lift_aot.split.txt -Tail 1
# 期望：verify-split OK；max-part ≤ 20971520；当前基线 max-part=20341728，余量 629792 B；
#       本轮新增 2–5 个壳槽 + 预计 2–3 个 D root，必须重读实际 max-part（<待核>）。
```

- `0x4B92F0` 的 D 体内部 4 个动态 call 是否真的发射，读 `lift_aot.part*.ll` 中 `; S5/D dynamic-call @ 4B9A2E` 等注释（若 `0x4B92F0` 已特别化）。不要把 `le_hit` 与 `max-part` 读数写成测试断言。
- `lift-aot-ir-target-attrs` / `lift-gen-host-hook` 也应在同一形状通过（见 §5.4）。

### 5.4 具名 CTest / 纯测试（只跑改动面）

```powershell
# 先只构建需要的测试 target（不是全量 490 target）
cmake --build out --target lift-user32-window --target lift-sync-call --target lift-seh-boundary --target lift-shim-outcome
ctest --test-dir out -R "^(user32-window|sync-call|seh-boundary|lift-shim-outcome)$" --output-on-failure

# generator 形状用例不依赖上面测试 target 编译
ctest --test-dir out -R "^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook)$" --output-on-failure

# 若 C2 按建议扩了现有形状锁（非必需）：
node --test tools/test/dabi-jmp-handoff.test.mjs
```

- `proto-dabi`（`tests/proto_dabi.cpp`）若改了 D 发射/壳期望，也可按需跑；`lift-s7-iat` 只在有人动 `IatModel`/槽清单时需要，本轮 `kTakeControlImports` 不改，预期不变。
- 现有测试在 OFF 下应全绿：
  - `user32-window` 在 OFF 构建由弱 `lift_sync_stub` 使 `guestSyncAvailable()==false`，走旧 `startWndProc`/`resumeCallback` 路径（`tests/user32_window.cpp:106-122,262-275`）；它同时是“OFF fallback 未删”的守卫。
  - `sync-call` 只测 `callGuestSync` 协议 + `lift_proto_sync_*` 文案，不执行游戏/构建物（`tests/sync_call.cpp`）。
  - `seh-boundary` 只测 `GuestCallStack` 登记/边界三态/`popSyncFrame`（`tests/seh_boundary.cpp`）。
  - `lift-shim-outcome` 只测 `ShimOutcome` 四档/`cleanup`（`tests/lift_shim_outcome.cpp`）。
  - `lift-s7-iat` 的 `modelled=false` 用例只跟 `kTakeControlImports` 有关；本轮不删该名单。
  - `dabi-jmp-handoff` 守间接 jmp 的动态 HANDOFF，C2 不修改它，预期不变。

### 5.5 boot-240（ON / split=8）

```powershell
$appdata = "$root\.tmp\v13-s4b\boot240\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $appdata | Out-Null
$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\boot240.log"
"run_exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$blog = "$root\.tmp\v13-s4b\boot240.log"
rg -n "^stop      : stopped @ eip=00498AE4|^frames    : 240|^region    : arena in_use=108595152 peak=108595152 surfaces=21|^table     : .*misses=0|^proto-dabi: .*sync-call=|shim-shell-esp-bad|\[sync-call\]" $blog
```

必须满足（指纹）：

- `exit 0`；
- `stop      : stopped @ eip=00498AE4`；
- `frames    : 240`；
- `region    : arena in_use=108595152 peak=108595152 surfaces=21`；
- `table     : ... misses=0`；
- `proto-dabi:` 行 `shim-shell-esp-bad=0`；不出现 `[sync-call] ⛔ ... 004B92F0`。
- `sync-call` / `sync-call-ok` **按实际路由读**：迁了 CreateWindowExA、ShowWindow、UpdateWindow 后，boot 至少会新增 WM_CREATE/WM_SIZE（可能还有 WM_PAINT）的同步调用；不得用旧 `0/0/0` 当断言。`sync-call-stop` 应为 0；若非 0，先看 stop 行和 `[sync-call] ⛔` 是否点名 `004B92F0`（那表示它仍是 kind!=0，或 C2/槽仍有遗漏）。

### 5.6 SAVE10（只作指纹，⛔ 不作 A/B）

需要 `saves/SAVE10.DAT` 等拷进私有 appdata 的 `%AppData%\Local\Eushully\天結いキャッスルマイスター\SAVE\`，使用现成路由 `scripts/plugins/routes/scenario-save10-field.ts`：

```powershell
$appdata = "$root\.tmp\v13-s4b\save10\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
$save = "$appdata\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Force $save | Out-Null
Copy-Item "$root\saves\SAVE*.DAT", "$root\saves\SAVE*.STH", "$root\saves\SAVE.DAT", "$root\saves\RT.DAT" -Destination $save

$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --time-limit 120 --log-level info `
  --plugin scripts/plugins/routes/scenario-save10-field.ts `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\save10.log"
"run_exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$slog = "$root\.tmp\v13-s4b\save10.log"
rg -n "scenario-save10|^proto-dabi: .*sync-call=|\[sync-call\]|^stop      :|sync-call-stop" $slog
```

- SAVE10 **要跑**：它覆盖 `DispatchMessageA → WndProc`（S4a 同步路径）和原 `0x4B92F0` skip 的 loud stop 现场；但不能作 A/B（路由末尾有 8 s `t.delay`，且是墙钟）。
- 判据：不再出现 `[sync-call] ⛔ ... EA 004B92F0 不是可派发的入口`（`lift_abi.cpp:1535-1536` 文案）；`sync-call-stop=0`；插件走到 `scenario-save10: survived` / `plugin-exit`；`stop @ 00498AE4` 或该路由的既有指纹不变。`sync-call` 具体数（旧闭包并集曾为 42）**不作断言**，按新闭包实际路由读。
- 若 `sync-call-stop` 非 0：先看是否还有 `skip 0x4B92F0`（`le_hit_4B92F0` 缺失），或 C2 动态目标在 `0x55E1B8` 指向不可派发项；不要用放宽 C2/静默回退来过关。

### 5.7 收尾还原 OFF / split=8（dev）

```powershell
Set-Location "$root\apps\emulator-lift"
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.split.txt, .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" `
  "-DLIFT_AOT_SPLIT=8"
cmake --build out --target amayui-cli 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-s4b\off-restore.log"
"off_build_exit=$LASTEXITCODE"
rg -n "^LIFT_AOT_PROTO_DABI|^LIFT_AOT_SPLIT" .\out\CMakeCache.txt
# 期望：_DABI 空 / _FILE 空 / _SKIP=OFF / _SPLIT=8
```

- 收尾必须是产品形状 **OFF / split=8**；没有必要时不要删/改别人的 `out` 或 `out-user`。改完代码后提交由父级在对应工作树按 §14 处理；本设计只读。

---

## §6 守卫与测试影响

### 6.1 现有测试会不会红

**按 OFF 视角：没有应因迁移而变红的现有用例**（只要保留 fallback）：

| 用例/文件 | 是否受迁移影响 | 原因 / 证据 |
|---|---|---|
| `user32-window`（`tests/user32_window.cpp`） | 预期绿 | 链接 `amayui-runtime`，无强 `lift_call_guest_sync`；`lift_sync_stub.cpp` 弱 symbol 使其 `present()==0` ⇒ `guestSyncAvailable()==false` ⇒ 新 helper 返回 fallback，旧 `GuestCallStack` + `resumeCallback` 仍执行。若误删 fallback/无条件 sync，它会红——这是现有 OFF 兜底守卫。 |
| `sync-call`（`tests/sync_call.cpp`） | 预期绿 | 本 TU 定义强 `lift_call_guest_sync`/`present`，只测 `callGuestSync` 的 status 映射/帧语义/文案；不经过 user32 shim，也不依赖生成物。 |
| `seh-boundary`（`tests/seh_boundary.cpp`） | 预期绿 | 只测 `GuestCallStack::push/popSyncFrame` / `sehBoundaryOf` / `resume` 同步帧拒绝；新生产者复用同一 API，不改其实现。 |
| `lift-shim-outcome`（`tests/lift_shim_outcome.cpp`） | 预期绿 | 只测 `invokePrepared` 的四档/`cleanup`；新 shim Normal 仍归 Normal，异常族仍同源。 |
| `lift-s7-iat`（`tests/s7_iat.cpp`） | 预期绿 | 本轮不改 `kTakeControlImports`/`IatModel` 公式；槽入壳不读 `modelled`。 |
| `dabi-jmp-handoff`（`tools/test/...`） | 预期绿 | C2 改的是 `emitProtoCall` 的 Mem 静态判据，不改 `emitTerminator` 的间接 jmp；若扩测试则按扩展后的守。 |
| `lift-aot-split-manifest` / `ir-target-attrs` / `host-hook` | 需重读 | 新增 3 个 D root（尤其 `0x4BA310`）与更多壳定义后，`max-part`/manifest 必须仍过；这是构建期形状，不是逻辑测试。 |

- 没有现有测试直接断言 `startWndProc` 的 `take_control` 参数；`user32_window` 只断言旧路运行结果。因此“旧路断言”不会阻止迁移，但也没有任何现有用例覆盖**新的 ON sync 分支**。`sync_call` 的夹具覆盖 C++ 协议，不覆盖 `user32_window` 的 shim 接线。
- `tests/user32_window.cpp` 当前覆盖 `CreateWindowExA`/`ShowWindow`/`SendMessageA`/`DispatchMessageA` 等阶段，但**没有 `DestroyWindow`/`UpdateWindow` 的独立用例**；这两个 producer 的 Normal 副作用在新 sync 分支上没有任何现有纯测试兜底（除非 §6.2 的新增行为守卫）。
- `user32_window.cpp` 顶部注释仍说 WndProc 由 `GuestCallStack` 收口（`:10`、`:106-108`）；这是 OFF 视角，可在注释里补“ON 下 producer 先走 sync-if-available；OFF 才走这里”，避免误读；不影响测试逻辑。

### 6.2 §10 三问与建议守卫

**C2 本身：不建议加新守卫**（与 `wndproc/design-review.md` 一致）：

1. C2 回退会让 `0x4B92F0` 回到 S5 skip，生成日志/`skip` 明确点名，ON 下 sync 入口会响亮停；不是“没症状”的静默数据损坏。
2. 这与“当前迁移期发射器形状”相关，不改变用户可见的 guest 语义；`skip`/`le_hit` 读数可观察。
3. 删掉形状测试不会让一个用户可见错误静默通过；它只防未来改坏迁移判据。
⇒ 默认不加。若父级坚持形状锁，**只扩现有** `tools/test/dabi-jmp-handoff.test.mjs`，断言 `Mem` 的 `statically_resolved` 同时含 `import_slots.count(slot)`；**不要**新建文件/不要 mutation。

**同步 producer 的 Normal/非 Normal 映射：建议加一个最小行为守卫**（与现有 `sync-call` 的强 symbol 技巧同形）：

- 三问：① Normal 续延漏做 or 在 Stop 上做了 destroy/validate ⇒ 窗口生命周期/无效区状态错（guest 可见）；② `DestroyWindow`/`UpdateWindow`/`SendMessageA` 没有像 boot-240 那样稳定的具名路由，错了可能静默；③ 不写测试则 `user32-window` 只跑 OFF 旧路，ON 映射坏了可以全绿。⇒ 三问全“是”，可加。
- **最小形状**：在一个纯 C++ test（建议扩 `tests/sync_call.cpp`，复用其强 `lift_call_guest_sync`/`present` 夹具；不要为此改 CTest 名/锚）里，配置 fake seam 返回：
  - `Normal` + 指定 `r.eax`：验证 `DestroyWindow` 确实 `windows_.destroyWindow(hwnd)` 且结果 1；`ShowWindow` 结果 = 回调前 `old?1:0`（忽略 EAX）；`CreateWindowExA` 回调 `0xFFFFFFFF` ⇒ 窗口销毁且结果 0，否则 hwnd；`UpdateWindow` 的 dirty ⇒ validate；`SendMessageA` 结果 = `r.eax`。
  - `Stop`（或 `Seh`/`Redirect`/`Bail`）返回：验证 **不**执行 destroy/validate，且 `invokeByIdOutcome` 的 kind/next（Seh ⇒ `cpu.eip==kSehDispatchEa`，Redirect ⇒ next）符合 §3 表。
  - 至少覆盖 `DestroyWindow` + `ShowWindow`（Tier A 必需）的 Normal/Stop；若做 Tier C，再加 `CreateWindowExA`/`UpdateWindow`/`SendMessageA` 的 Normal 结果。断言值/状态，不是计数。
  - 可选再加一条 `present()==0` 的 fallback 用例（`initGuestCalls` + `resumeCallback` 可复用 `user32_window` 的写法），确认无哨兵时不调用 fake seam 而走旧 `GuestCallStack`；这也验证“OFF 行为不变”。
- **不要**为 `shimShellMigrated` 当前成员/计数写测试（状态断言，随迁移漂，违反 §10/§16）。**不要**新增 `kTakeControlImports ∩ shimShellMigrated = ∅` 守卫：同步化后它正好要变假，且 S4b 后该名单本身要删。
- **mutation**：**默认不加**。若加上述行为守卫，它不守可替换的关键常量，也不满足“删掉就静默用户可见错”的唯一代表选择；不必加 `tools/mutate-check.mjs` 条目。C2 若扩形状锁也不加 mutation（源码形状锁不是用户可见语义）。
- 若父级不想要新守卫：至少保留 `user32-window` 的 OFF fallback 覆盖，并在 `on-gen`/boot/SAVE10 中实测 `sync-call-stop=0`；但 `DestroyWindow`/`UpdateWindow`/`SendMessageA` 的 Normal 映射将没有独立行为守卫，这是一个明确的覆盖缺口，应在需求单/交付里写明。

---

## §7 风险 / `<待核>`

### 7.1 会静默坏或容易漏的点

1. **`callGuestSync` 的 `Unavailable` 不只在 OFF 出现**：它还在 `cpu.calls==nullptr`、`callee==0`、`ret_sentinel==0`、`cpu.esp()<need`、帧未提交、`pushSyncFrame` 失败时返回（`lift_abi.cpp:1600-1630`）。`pushSyncFrame` 失败会打一行，但栈不足/未提交等是静默的；若新 helper 一律 `Unavailable ⇒ 旧路`，ON 下可能静默走 resume，尤其 WndProc 已经在壳清单里时，旧 shim 的 `take_control` 会以 `Redirect` 形式穿出去。**建议**：在 helper 里把 `!guestSyncAvailable()`/哨兵 0 视作结构不可用；在已取得哨兵后得到 `Unavailable` 时，至少不要无痕；是否把它升级为 `Stop`/响亮失败需要与父级确认（会改 S4a 的现有 fallback 口径）。这是 `Unavailable` 的唯一真正风险面，不应通过 `kind==0` 判断绕过。
2. **Stop 路径的清理/停点差异**：sync 路径在 `Stop` 时按 S4a `take_control=false`，`invokePrepared` 会弹发起 shim 的参数并写 `ret_ea`；旧 resume 路径在停止时可能由续延/旧帧收尾。`boot-240`/SAVE10 若没有 WndProc stop 路由，不暴露；若 `WM_CLOSE`/退出路由走 WndProc，`stop @ eip` 指纹可能不同。`<待核>`：跑 `aot-quit-exit` / close 路径（若存在）或至少确认 SAVE10 的 exit 路径不受影响。
3. **Bail 与 Redirect 合并**：shim 出口只写 `take_control` + `cpu.eip`，`invokePrepared` 的 `take_control && eip!=kSehDispatchEa && eip!=ret_ea` 一律归 `ShimOutcome::Redirect`（`shims.cpp:777-780`）。因此 `GuestSyncKind::Bail` 的 `0x80000000|EA` 语义在壳/宿主侧会变成 `0x40000000` HANDOFF。这是 S4a 已有口径；若 WndProc 的 `ret` 目标（Bail）需要保留逐帧 BAIL 语义，这会是静默降级。`<待核>`：是否 ABI 设计/调用方要求在 shim 边界保留 Bail 区分；本轮按现有 S4a 形状不扩展。
4. **`call.result=0` 对非 Normal 的副作用**：Seh/Redirect/Bail 时 `call.result=0` 会经 `invokePrepared` 覆盖 `cpu.eax`（`shims.cpp:731`）。SEH handler/改道目标看到的 EAX 可能不是回调现场值；S4a 已如此。`<待核>`：SEH 路径的 handler 是否依赖 EAX；如需保留，需要另裁（不要在本次顺手改 S4a 的契约）。
5. **非 Normal 时宿主副作用必须不做**：`ShowWindow` 的 `visible` 在回调前已改（旧语义），但 `old` 结果、`CreateWindowExA` 的 `-1` 销毁、`DestroyWindow` 的销毁、`UpdateWindow` 的 `validateAll` 都只能在 Normal 后执行；若把其中一个误放到公共分支，会在 Stop/SEH 上修改窗口状态。应让每个 producer 的 Normal continuation 明确包在 `case Normal` 内。
6. **重入/嵌套**：WndProc 内再 `SendMessageA`/`ShowWindow`/`DestroyWindow` 会在宿主 C++ 栈上嵌套 sync 调用；`PostMessageA` 只是入队、不触发同步回调，不在此面。`g_proto_host` 是 `thread_local`（`lift_abi.cpp:905`），同一线程嵌套依赖每层 IR 帧与 shell 的 sync-out 恢复 canonical。理论上是设计允许（§13.3.4），但**没有具名路由/测试**验证深层嵌套（尤其 `HostCtx` 复用、host 栈深度）。`<待核>`：造一条 WndProc→SendMessage/ShowWindow 的重入夹具，或记录当前路由未走到。`LIFT_AOT_HOST_DEPTH_GUARD` 保持 OFF（用户裁决），不要用它兜。
7. **SEH 嵌套/保留帧**：`status 3` 时 `callGuestSync` retain；`AotHost::pumpSyntheticEas` 在 `seh_.busy()` 转 false 后 pop（`aot_run.cpp:246-260`）。如果 WndProc 的 SEH 从壳路径以 status 3 返回，再由 D 调用点转 HANDOFF，保留帧直到主循环泵收口；若宿主在泵前停/退出，帧可能残留（下次 run 会 `calls_.reset()`）。`<待核>`：需要真 raise 在 WndProc 同步回调内的夹具/路由；现有 `sync-call` 只证明协议，不证明 shim/壳路径。
8. **`@lift_call_guest_sync` 入口非 D**：若 `0x4B92F0` 仍 skip，任何迁移后的 producer 在 ON 下第一个 sync 回调会 `@lift_proto_sync_not_dabi`（`lift_abi.cpp:1525-1546`）并 Stop，属于响亮失败；不要把它当“测试环境问题”静默回退。这正是 C2/槽/shim 必须成组的原因。
9. **`--proto-dabi-skip-unsupported` 探针**：不会因为 `callGuestSync` 不在 probe IR 里而误判（probe 只跑生成期发射且 `emit_support=false`，`lift_gen_emit.cpp:11746-11754`）。但若 probe 仍把 `0x4B92F0` skip，必须查 C2/槽/静态判据，而不是查运行期接缝；probe 的“通过”不等于运行期 `@lift_lookup.kind` 成功，最终仍要 `le_hit`/ON boot。
10. **`IatModel` 仍把 6 个生产者算 unmodelled**：这是保持 `take_control` 例外路径的必要保守性（`kTakeControlImports` 保留）。不要为了让 `[shim-meta] modelled` 好看而把它们移出名单；否则 U 体/旧结构的 esp 建模会错误假设“总是返回并弹参”。若未来目标态删除异常路径/重做建模，另开单。
11. **Producer 中已销毁窗口**：`CreateWindowExA`/`UpdateWindow` 的 Normal continuation 必须用 `hwnd` 重新查窗口（旧代码就是），不要持有回调前的 `HostWindow*`；回调可能 `DestroyWindow`。`DestroyWindow` continuation 二次 `destroyWindow(hwnd)` 是否安全（旧 cont 就是如此）需保持。
12. **壳清单是全局的**：添加这 5 个槽会改变任何包含这些 import 的 D 体（不只 `0x4B92F0`/`0x4B99B7`/`0x4BA310`）；需看 `[shim-shell] sites=` 与 `skip` 直方图。`0x4BA310` 是当前 S5 skip 的第一个；其它 root 可能在别处已失败，所以预计增量是 3，但不能排除新特别化 root 暴露出的其它 `<待核>`。
13. **20 MiB split8 余量**：当前 `max-part=20,341,728 B`，余量 `629,792 B`（`split8/impl.md:7,72-75`）；新增 3 个 D root 与 2–5 个壳定义会增大，虽预计足够，但必须用 `--verify-split` 实测。若超界，按 `split8/design.md §4.3` 走父级裁决，不要静默放宽上界或改 split 数。
14. **`shimShellMigrated` 注释/文档过时**：`lift_iat.h:155-158`、`:242-249` 的“不能入壳”说明必须在同提交更新；否则后来人会按旧注释撤掉正确迁移。`wndproc/analysis.md` 的旧结论（“这三个不能入壳”）对**同步化后**不再适用，应在 main 侧文档更新（本设计不改 docs/data）。

### 7.2 `<待核>` 清单（需实际构建/运行）

- [ ] C2 + Tier A/B/C 后实际 `specialized/skipped`：`0x4B92F0`、`0x4B99B7`、`0x4BA310` 是否都消失 skip；Tier C 是否为 810/522（或 0x4BA310 仍被其它条件挡 ⇒ 809/523）。
- [ ] `lift_aot.part*.ll` 中 `le_hit_4B92F0`（及 `4952816` switch）、`[shim-shell] slots=47`、`max-part` 与 8 份 `functions>0`。
- [ ] `0x4B92F0` 内 4 个 `call [0x55E1B8/E1D0/E1CC]` 是否都按 `S5/D dynamic-call` 发射；`0x55E1B8` 运行期目标是否可派发（`dispatchable` / 派发表），否则宿主会按设计响亮停。
- [ ] boot-240：`exit 0` / stop `00498AE4` / 240 帧 / arena `108595152/108595152/21` / `misses=0` / `shim-shell-esp-bad=0`；`sync-call` 实际值、`sync-call-stop=0`。
- [ ] SAVE10：无 `[sync-call] ⛔ EA 004B92F0`、`sync-call-stop=0`、`scenario-save10: survived`；SAVE10 只作指纹不作 A/B。
- [ ] 各 producer 的 Normal 副作用（`CreateWindowExA` -1、`DestroyWindow`、`UpdateWindow` validate、`ShowWindow` old?）在 ON 真路由上被走到；`DestroyWindow`/`UpdateWindow`/`SendMessageA` 没有现成 boot/SAVE10 日志时，用 §6 行为测试或 shim trace 取证。
- [ ] WndProc 内嵌套 `SendMessageA`/`ShowWindow` 的重入、WndProc 内 raise（SEH）及保留帧收口；若没有具名路由，至少确认未被 boot/SAVE10 走到，并补夹具。
- [ ] Stop/退出路径（`WM_CLOSE`/ExitProcess）的 `stop @ eip`/栈清理是否与旧路指纹一致；原 `aot-quit-exit` 等退出路由若覆盖 WndProc，需重跑。
- [ ] `Unavailable` 前置失败在 ON 下是否会造成静默旧路（尤其壳槽已加入时）；决定是否要把它升级为响亮停（需父级确认是否改 S4a fallback 口径）。
- [ ] `Bail` 在 shim/壳口的 `0x80000000` 区分是否需要保留；当前 S4a 会合并到 Redirect。
- [ ] `--proto-dabi-skip-unsupported` 探针是否仍把 0x4B92F0 判 skip（应查 C2/槽，不查运行期 `callGuestSync`）；若 probe 通过但 ON runtime stop，按 `le_hit` 反查。
- [ ] dev out 最终还原 `OFF/split=8`：cache 两空 + `_SKIP=OFF`、`LIFT_AOT_SPLIT=8`；只构建 target，不跑全量 490 test target、不用 `-j1`；如遇 z-applocal 偶发竞态对同一 target 重跑。

---

## 附录 A：本轮只读核对的实际命令/读数（摘要）

```text
git -C E:\Projects\amayui-re rev-parse --short HEAD      → 105d6f5c
git -C E:\Projects\amayui-re status --short               → 空
git -C E:\Projects\amayui-re-dev rev-parse --short HEAD   → 105d6f5c
git -C E:\Projects\amayui-re-dev status --short           → 空
git -C ... log --oneline 70bf5001..105d6f5c:
  105d6f5c test(tools): register the plugin script files in CORE_FILES
  fc062813 fix(cmake): keep printed CMake literals ASCII
（仅 stage_gui.cmake / src/CMakeLists.txt / tools/test/core-shape.test.mjs，不涉及本次设计面）

rg -c '^0x' apps/emulator-lift/aot/closure.txt → 1332
docs/03-emulator/v13/split8/logs/on-repro-gen.log:
  :1  proto-dabi: specialized=807 skipped=525 of 1332
  :269 skip 0x4B92F0 ... call site 0x4B967B ...
  :270 skip 0x4B99B7 ... call site 0x4B9A17 ...
  :271 skip 0x4BA310 ... call site 0x4BA5CF ...
skip 直方图（只读分组）：S5 call site 91；fs/gs 234；x87 152；div/idiv 29；D-D canonical 9；atomic 4；S5/B 1；其它 5

rg "kTakeControlImports|mayTakeControl" src/gen/lift_iat.cpp → 51-62 / 64-70 / 92
rg "shimShellMigrated\(imp.module|shim_shell_slots.insert|import_slots.emplace" src/gen/lift_gen.cpp → 4845 / 4889-4890
rg "shimShellMigrated" src/gen/lift_iat.h → 163; 42 条 `if (m == ... && n == ...) return true;`
rg "absoluteSlotEa\(op, &slot\)" src/gen/lift_gen_emit.cpp → 5815（C2 尚未落）
EA 站点：0x4B967B DestroyWindow / 0x4B9689 ShowWindow / 0x4B9A17 SendMessageA / 0x4BA5CF CreateWindowExA /
         0x4BA688 ShowWindow / 0x4BA68F UpdateWindow；槽 EA 0x0051D348/0x0051D34C/0x0051D35C/0x0051D3B0/0x0051D32C/0x0051D404
当前 dev out cache（未改）: LIFT_AOT_PROTO_DABI= 空 / _FILE 空 / _SKIP=OFF / _SPLIT=8
```

> 本轮没有运行 `ctest`、没有构建、没有运行游戏、没有写 `out/`；只写了本文件。所有“期望读数”均为待实现后的验收目标，不是既有读数。
