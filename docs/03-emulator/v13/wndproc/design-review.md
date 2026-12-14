# v13 Commit C 设计复审：C1（30 槽入单）+ C2（Mem 绝对槽收紧）

- 日期：2026-12-15（win32）
- 仓库：`E:\Projects\amayui-re`（`main`，HEAD `b971d6ec69b63960261ff101677a52028be98a3c`，工作树干净）
- 复审对象：`.tmp/v13-wndproc/analysis.md` 的结论与父级拟派的 C1/C2 实现计划
- 性质：**只读复审**。未改代码、未 commit、未构建、未跑测试。唯一写入 = 本文件（`.tmp` 是 gitignored）。未 kill 任何进程。
- 结论：**approve with changes**（不 stop；无逐槽硬反证，C2 方向正确；但验收判据有一处不可观察、C2 影响面比计划写的大、两处注释必须同步改）。

---

## 0. 必须改的点（先给清单）

1. **验收判据**：不要把“4 个非 IAT 绝对站点的 `call [mem]` 变成动态 HANDOFF、不在 skip”当成 C1+C2 这一提交可观察的判据。
   原因：`0x4B92F0` 在 C1+C2 后仍被 `0x4B967B call DestroyWindow` 挡住而 **skip**；探针只在第一个 fail 处记 `skip`（`lift_gen_emit.cpp:4608-4614` 的 `failed_` 锁存 + `11725-11727`），这 4 个站点在它之前就轮不到发射，skip 日志里不会出现它们。确认要等 S4b（`DestroyWindow`/`ShowWindow`）让 `0x4B92F0` 真能 specialized，或另一个含此类站点的 D 根被选中时看 IR / `proto-dabi-handoff-sites: dyn=`。
2. **C2 注释同步**：`lift_gen_emit.cpp:5783-5800` 的判据注释仍写“`call [mem]` 且操作数不是 `absoluteSlotEa`（纯绝对 IAT 槽；那种站点的槽已知，保持现状）”，C2 后不成立；必须改成“不是 `import_slots` 里的一项”与“未迁 IAT 槽仍静态解析并落最终 S5 fail”。`5835-5840` 的末段注释可一并核。
3. **C1 注释同步范围**：`lift_iat.h:98-104` 不只是“为什么不是 timeGetTime/PeekMessageA”，还含 S1b 判据 ②“无快速路径”；C1 把 `timeGetTime` 入单后 ② 与第 103-104 行都过时。按 2026-12-14 裁决把“壳清单是 D 体 / 快速路径是 U 体直呼叶子 / 二者独立”写清，并保留 `PeekMessageA` 不在本函数、本次不加。
4. **C2 影响面**：C2 不是 WndProc 专用改动。镜像里 `call ds:<绝对全局>` 共 13 个站点，其中 `0x4B92F0` 内 4 个、`_WinMain@16`（`0x4BA890`）内 2 个（`0x4BB0F7` / `0x4BB5C2`）；其余 7 个在非 closure 根之外（`0x4B929F` 在 `sub_4B9240`，其余在 `sub_4057B0` 等）。当前 `closure.txt` 下只有前两个是 closure 根，且两者本来就 skip（`0x4B92F0` S5；`_WinMain` 有 `fs:0` @0x4BB5FB）⇒ **C2 对当前 ON 的 `specialized/skipped` 可能完全没有可见变化**（`<待核>`，以 ON 构建为准）。不要把“C2 后 skip 直方图一定动”当判据。
5. **C2 判据本身不能改成 `shim_shell_slots`**：必须保留“`absoluteSlotEa(op,&slot) && import_slots.count(slot)!=0`”。若写成只认 `shim_shell_slots`，未迁 IAT 槽的 `call [IAT]` 会掉进动态 HANDOFF（绕过壳的 esp 口径/闸门），那才是真 bug。
6. **守卫**：建议 C1、C2 都**不加新守卫、不加 `tools/mutate-check.mjs` 条目**（理由见 §4）。若父级坚持形状锁，只扩既有 `tools/test/dabi-jmp-handoff.test.mjs`，不新建文件；它仍只是 L3 形状锁，不是 §10 守卫。
7. **提交**：C1、C2 分两条提交；C1 带 `lift_iat.h` 注释修正，C2 带 `lift_gen_emit.cpp` 注释修正。`docs/**`、`data/**`（含两个需求单的现状/进展段）只在 `main` 由父级改。

---

## 1. 30 槽逐槽核对（问题 1）

### 1.1 共用事实（先钉住）

- 30 个槽 = 35 个不同槽 − 已迁 2（`GetClientRect` / `MessageBoxA`）− `kTakeControlImports` 3（`DestroyWindow` / `ShowWindow` / `SendMessageA`）。这 35 个槽与 `.tmp/radical-aot/imports.json`（18 个 DLL）交叉核对：**本镜像里这 30 个名字每个只出现一个模块**，模块+名字键没有跨模块重名。
- 所有 30 个注册都是 `Stdcall`，`argc` 与导出签名一致（见下表注册行）；`fn` 全部非空（`add` / `addStub`；**没有** `addUnimplemented`）。`invokePrepared` 的清理式子唯一来源是 `prepareLocked` 的 `cleanup = 4 + Stdcall*argc*4`（`shims.cpp:576-579`），核到的 argc 与 `call` 站点压参一致。
- 返回值通道：全部只写 `ShimCall::result` → `invokePrepared` 写 `cpu.eax()`（`shims.cpp:731`）；**没有** EDX、ST0、XMM0、sret。壳的 `%ShimOut` 带 9 槽 + st0/xmm0，调用点只消费 9 槽（`lift_gen_emit.cpp:5892-5903`），本批不依赖浮点通道。
- **`take_control`**：30 个实现体都不写 `call.take_control`；其所在文件的 `take_control` 只出现在 `user32_window.cpp:136-138` 的 `finishShim`，而 `finishShim` 只在 `CreateWindowExA`(275)、`DestroyWindow`(300)、`ShowWindow`(330)、`UpdateWindow`(363)、`DispatchMessageA`(955)、`SendMessageA`(999) 被调用——**30 槽一个都不在其中**。
- **非 Normal 结果**：30 个实现体里不少调 `hostThreadGate`（`host_thread_gate.h:83-113`），它只能置 `cpu.running=false` + `stop_kind=Trap`（`host_thread_gate.h:73-79`）⇒ 四档里是 **Stop**，不是 take_control/SEH；另外 `requireWindow` / `requireVfs` / `requireMem` 等失败走 `shimAbort`（进程 abort，不是 ShimOutcome）。这两类在旧路与壳路是**同一个 shim 实现**，壳没有新语义；`invokePrepared` 的分类在 `shims.cpp:775-782`，`lift_proto_shim_shell` 的 0/1/0x40000000/3 四档在 `lift_abi.cpp:1354-1363` / `1381-1456`。
- **定时器/钩子**：`SetTimer` 的实现在 `user32_window.cpp:1067-1075`，调 `WindowManager::setTimer`（`host_window.cpp:348-365`）——**根本不接收 lpTimerFunc**，只登记 `HostTimer`；到期的 `WM_TIMER` 只由 `pumpTimers` 入队（`host_window.cpp:321-346`），由 `PeekMessageA` / `GetMessageA` / `WaitMessage` 等消息泵消费（`user32_window.cpp:750/1020`）；`KillTimer` 只删表（`host_window.cpp:367-374`）。WndProc 站点 `0x4B9BBB` 的 `lpTimerFunc` 确为 NULL（`.lst:294847-294852`），但即便非 NULL 该实现也不调 guest 回调。`SetWindowsHookEx` 根本没导入（`user32_input.cpp:445-453` 的注释与实现）。
- **`addStub`**：7 个菜单槽都是 `addStub`，`fn` 非空、SCOPE §1 故意 no-op（`user32_menu.cpp:279-300`）；壳路与旧路调同一个 `fn`，不是未实现。`GetSystemMenu` / `DrawMenuBar` 内部用 `findWindow` → `hostThreadGate`（可 LoudStop，仍只 Stop）；`LoadMenuA`/`GetSubMenu`/`TrackPopupMenu`/`DestroyMenu`/`RemoveMenu` 不碰宿主对象。
- **fastShim**：只有 `timeGetTime`（`FastShim::ClockMs`，`core/shim_fast.h:79-86`）。壳路走 `invokeByIdOutcome` → `invokePrepared` → `def.fn`（`shims.cpp:613-624`、`714`；`lift_abi.cpp:1429`），**不会**经过 `liftClockMsShimFast`（`aot/shim_clock_fast.h:40-59`）；`clock_direct_sites` 只由 `import_call_sites`（`call %reg`）筛出（`lift_gen.cpp:4936-4944`），`peek_direct_imports` 只由 `PeekDirect` 导入筛出（`4968-4972`），二者与 `shim_shell_slots`（`4859-4867`）独立。⇒ 入单 timeGetTime 不改这两个**集合**；D 体里若出现 timeGetTime 的 `call %reg` 站点，会先被前置 C（`lift_gen_emit.cpp:5714-5723`）认成壳（此前该站点会 S5 fail），U 体旧路的 `@lift_clock_ms_direct` 仍照发。

### 1.2 逐槽表

| 槽 EA / 模块!名字 | 注册（文件:行） | 实现体（文件:行） | 调 guest？ | take_control / finishShim？ | 非 Normal 来源 | 备注（逐槽） |
|---|---|---|---|---|---|---|
| `0x0051D190` kernel32!FreeLibrary | `kernel32_process.cpp:1105` | `:1049-1053` | 否 | 否 | 无 | 恒返回 1 的 no-op |
| `0x0051D194` kernel32!LoadLibraryA | `:1103` | `:1008-1046` | 否 | 否 | 无（`shimAbort` 仅装配缺失） | 只改 `cpu.shim.agerc_loaded` / 返回假句柄，无回调 |
| `0x0051D1A0` kernel32!DeleteFileA | `kernel32_file.cpp:3041` | `:1922-1974` | 否 | 否 | 无（VFS 失败是返回值/`shimAbort`） | 宿主文件副作用，同一 `fn` |
| `0x0051D1AC` kernel32!OutputDebugStringA | `kernel32_process.cpp:1089` | `:805-815` | 否 | 否 | 无 | 只读 guest 串 + 日志 |
| `0x0051D2C8` kernel32!GetProcAddress | `:1102` | `:924-1001` | 否 | 否 | 无 | 返回 shim 桩 EA / 0；不改 eip/栈/寄存器 |
| `0x0051D330` user32!PostMessageA | `user32_window.cpp:1352` | `:958-974` | 否 | 否 | Stop（gate） | 只入队；`hostThreadGate` 可 LoudStop |
| `0x0051D334` user32!InvalidateRect | `:1336` | `:511-536` | 否 | 否 | Stop（gate） | 只改无效区 |
| `0x0051D338` user32!ValidateRect | `:1337` | `:538-561` | 否 | 否 | Stop（gate） | 只改无效区 |
| `0x0051D33C` user32!GetWindowLongA | `:1333` | `:448-465` | 否 | 否 | Stop（gate）；`shimAbort` 窗口不存在 | **会回读 `w->proc`**（GWL_WNDPROC ⇒ 返回 guest WndProc EA），只是数据，不调它 |
| `0x0051D340` user32!DefWindowProcA | `:1327` | `:366-371` | 否 | 否 | 无 | `defWindowProcHost` 纯 switch（`:103-117`），不调 WndProc |
| `0x0051D344` user32!IsIconic | `:1344` | `:685-689` | 否 | 否 | 无 | 恒 0 |
| `0x0051D350` user32!PostQuitMessage | `:1354` | `:1002-1011` | 否 | 否 | Stop（gate） | 只置队列 quit；不调回调 |
| `0x0051D354` user32!GetSystemMenu | `user32_menu.cpp:293` | `:102-114` | 否 | 否 | Stop（gate 经 `findWindow`） | 返回假 HMENU；找不到窗口返 0 |
| `0x0051D358` user32!RemoveMenu | `:295` | `:123-130` | 否 | 否 | 无 | 纯 no-op 返 1 |
| `0x0051D360` user32!SetTimer | `user32_window.cpp:1358` | `:1067-1075` | **否** | 否 | Stop（gate） | 见 §1.1：不存 lpTimerFunc，不调回调 |
| `0x0051D388` user32!GetSubMenu | `user32_menu.cpp:291` | `:92-100` | 否 | 否 | 无 | 恒 0 |
| `0x0051D38C` user32!TrackPopupMenu | `:283` | `:144-149` | 否 | 否 | 无 | 立即返 0，不阻塞 |
| `0x0051D390` user32!DestroyMenu | `:297` | `:116-121` | 否 | 否 | 无 | 纯 no-op 返 1 |
| `0x0051D394` user32!ShowCursor | `user32_input.cpp:463` | `:202-212` | 否 | 否 | Stop（gate） | 只改 `WindowManager::showCursor` 虚拟计数（`host_window.cpp:411-416`），不碰宿主光标 |
| `0x0051D398` user32!KillTimer | `user32_window.cpp:1359` | `:1077-1084` | 否 | 否 | Stop（gate） | 只删定时器 |
| `0x0051D3A0` user32!GetForegroundWindow | `:1342` | `:663-677` | 否 | 否 | 无 | 恒 0（明确声明不合成激活消息） |
| `0x0051D3B4` user32!SetWindowPos | `:1332` | `:424-446` | **否** | 否 | Stop（gate）；`shimAbort` | 只改几何 + 无效区；**不主动发 WM_SIZE / WM_WINDOWPOSCHANGED**（`:443` 注释，代码无 `startWndProc`） |
| `0x0051D3C4` user32!SetCursor | `user32_input.cpp:460` | `:89-100` | 否 | 否 | Stop（gate） | 只改虚拟 HCURSOR（`host_window.cpp:378-383`），不建宿主光标 |
| `0x0051D3DC` user32!ClientToScreen | `user32_window.cpp:1330` | `:394-407` | 否 | 否 | Stop（gate）；`shimAbort` | 写 guest rect，纯数学 |
| `0x0051D3E8` user32!SetWindowLongA | `:1334` | `:467-487` | 否 | 否 | Stop（gate）；`shimAbort` | **可写 `w->proc`**（GWL_WNDPROC），只改状态，不调新 WndProc；返回旧值 |
| `0x0051D3F0` user32!LoadMenuA | `user32_menu.cpp:279` | `:60-66` | 否 | 否 | 无 | 假句柄，纯 no-op |
| `0x0051D3F4` user32!DrawMenuBar | `:299` | `:132-142` | 否 | 否 | Stop（gate 经 `findWindow`） | 找不到窗口返 0 |
| `0x0051D418` user32!SetCursorPos | `user32_input.cpp:462` | `:140-197` | 否 | 否 | Stop（gate）/ Degrade | 永远写虚拟光标；**只有 `--cursor-warp` + 有 sink + 主线程**才写宿主光标（`:168-192`），缺省不碰宿主光标 |
| `0x0051D41C` user32!GetSystemMetrics | `user32_window.cpp:1340` | `:612-642` | 否 | 否 | 无 | 纯常量 switch |
| `0x0051D450` winmm!timeGetTime | `kernel32_time.cpp:386` | `:246-249` | 否 | 否 | `requireClock` → `shimAbort` | 壳走完整 shim，不走 fast 叶子；见 §1.1 |

> 绝对值：**绝不能进壳** = `DestroyWindow` / `ShowWindow` / `SendMessageA`（以及 `kTakeControlImports` 其余 7 项若出现）；更一般地，任何调用 `finishShim` / 写 `take_control` 的槽（`CreateWindowExA` / `UpdateWindow` / `DispatchMessageA` / `EnumFontFamiliesExA` / `EnumSystemLocalesA` / `RaiseException` / `RtlUnwind`）都不能。本 30 槽中没有这类槽；`startWndProc` 只在上述被排除的实现体与 `DispatchMessageA` 里出现（`user32_window.cpp:120-134` 的定义 + `262/291/322/353/947/991` 的调用点），30 槽的实现体不调用它。
>
> 需要额外 `<待核>` 的只有运行期语义，不是“能否入壳”：`SetTimer` 的 `lpTimerFunc` 不建模（本线已知偏差）、`SetWindowPos` 不发同步消息（偏差，非壳引入）、`SetCursorPos` 的 `--cursor-warp` 宿主副作用、以及 `GetProcAddress` 返回的桩 EA 之后被动态调用的运行期行为。

---

## 2. C1 的完备性 / 副作用（问题 2）

### 2.1 完备性

- 函数内 **35 个不同槽** = 29 个 direct IAT 槽 + 4 个 thunk 槽 + 2 个 reg 来源槽（`0x51D41C` GetSystemMetrics、`0x51D394` ShowCursor）。注意 analysis §2.2B 表头写“9 站 / 5 槽”，表里实为 4 个不同 thunk 槽（OutputDebugStringA / DeleteFileA / FreeLibrary / MessageBoxA）；总槽数仍 = 35（`analysis.md:174-188` 的 5 是笔误，不影响 35/30 的结论）。
- 35 − 已迁 2（`GetClientRect` / `MessageBoxA`）− kTakeControl 3（`DestroyWindow` / `ShowWindow` / `SendMessageA`）= **30**；§7.1 的 30 行与 §3 的 30 个“可加”槽逐项一致，**无遗漏、无重复**。
- 12 个现有 `shimShellMigrated` 条件 + 30 个新槽 = **42** 个不同槽；12 个旧名字在 `.tmp/radical-aot/imports.json` 里也都存在，且新旧集合无交集。`lift_gen.cpp:4860-4866` 按 `PeImage::imports` 遍历、命中即插入 set，`4877-4878` 打 `[shim-shell] slots=%zu`。⇒ **预期读数 `slots=42`**（这是一个确定性槽集合计数；不是猜测）。
- `shim_shell_slots` 由名称清单从**导入表**生成；若同一 (module,name) 在镜像导入表只出现一次（本 35 个都是），同一槽不会因两行条件重复计数（set 去重）。12→42 的推法不受重复影响。

### 2.2 模块+名字键 / 跨模块同名

- `shimShellMigrated` 的键 = `normalizeModule(module)` + `lower(name)`（`lift_iat.h:158-160`）；注册表 `find` 同一套归一化（`shims.cpp` / `lift_iat.cpp:24-28`）。`register.cpp` 有 no-dup-registration 守卫（`register.cpp:52` 注释），且本 30 个名字在 `.tmp/radical-aot/imports.json` 中**只属于一个 DLL**（已逐名核对：kernel32 5 个 + user32 24 个 + winmm 1 个）。⇒ 没有跨模块同名冲突，也不存在“同一个槽别处是不同注册实现”（每个槽只有一条 `ShimDef`；旧路与壳路调的是同一个 `fn`）。
- `addStub` 的 7 个菜单槽仍用同一 `fn`，只是 `fn` 是按 SCOPE no-op 的实现；不是不同 ABI。

### 2.3 对其它根 / 其它路径的副作用

- **壳清单只影响 D 体**：`shim_shell_slots` 的消费者只有 `emitProtoCall` 的直呼/ thunk / reg 三条壳分支与 `emitProtoShimShells`（`lift_gen_emit.cpp:5665-5723`、`10669-10705`）；`emitCall`（U 体 / 老 body）完全不读它（`6064-6096` 只读 `import_slots` / `import_call_sites`）。`old_emit` 的 `old_body=true` 不会经过 `emitProtoCall` 的壳分支。⇒ 已 skip 根走 U 体的行为不变；只有**新被选中为 D 根**的根才可能变。
- **新解锁的根不限于 WndProc**：清单是全局槽清单，任何含这些槽的 D 体站点都会改走壳。原先 skip 的根若只卡在这些槽上，C1 后会变成 specialized（`[shim-shell] sites=` 也会从 `0`/旧值变化，`lift_gen.cpp:5179-5182`）。这是迁移的预期效果，但验证必须看全闭包 `specialized/skipped` 与 boot oracle，不能只看 `0x4B92F0`。
- 反例/边界：`_WinMain@16`（`0x4BA890`，closure root `aot/closure.txt:692`）含 `RegisterClassExA` 等大量导入，也有 `call ds:dword_55E1B8` @`0x4BB0F7`、`0x4BB5C2`；但它同时含 `fs:0` 访问 @`0x4BB5FB`（`.lst:296895`），按 D-ABI 的 fs/gs 静态判据仍 skip（`_WinMain` 不会因为 C1 就 specialized，`<待核>`）。其余 7 个非 IAT 绝对调用站点所在函数（`sub_4057B0` 等）当前不是 closure 根。
- 一个 **timeGetTime 的细微交互**：加槽后，若某 D 根里有 `mov reg, timeGetTime; call reg`（`import_call_sites` 且槽 ∈ 新集合），该站会从“S5 fail”变成壳（前置 C 在 `lift_gen_emit.cpp:5714-5723` 判在 D 分支之前）；U 体旧路的 `clock_direct_sites` / `@lift_clock_ms_direct` 不受影响（集合不变，见 §1.1）。这是覆盖提升，不是 fast 集合被改。但 **ON 运行期的 `clock_fast` 执行次数可能随新 specialized 根变化**（U 体入口变少），不要把它当“槽迁移不改计数”的运行时判据；要知道的是静态集合不变。

---

## 3. C2 的正确性 / 边界（问题 3）

### 3.1 `import_slots` 何时填、是否覆盖被选壳槽

- `gen_structure.import_slots` 在 `lift_gen.cpp:4819-4822` 从 `image.imports` 无条件（与 `--no-s7`/`--no-shim-import` 无关）填好，发生在模块发射（`5166/5172` 的 `emitModule*`）之前；`shim_shell_slots` 同一遍历 `4859-4867` 填、且是 `import_slots` 的子集（`emitProtoShimShells` 还会在 `10684-10688` 对不在 import_slots 的壳槽点名 fail）。
- `FnEmit` 拿到的是 `GenStructure` 的引用（`structure_`），`5801-5808` 的 C2 点读 `structure_.import_slots` 时表已齐。⇒ **正确**。

### 3.2 收紧后的分支路径：不会把未迁 IAT 槽放成动态 HANDOFF

当前顺序（`emitProtoCall`，`lift_gen_emit.cpp:5566-5843`）：

1. `call [IAT 槽]` 且槽 ∈ `shim_shell_slots` → 壳（`5665-5672`）；
2. `call <导入 thunk>` 且 thunk 槽 ∈ `shim_shell_slots` → 壳（`5687-5696`）；
3. `call %reg` 且站点 ∈ `import_call_sites` 且槽 ∈ `shim_shell_slots` → 壳（`5714-5722`）；
4. 静态 guest call（Imm、`dispatchable(target)`、非 thunk）→ `@lift_call_guest` / HANDOFF（`5751-5781`）；
5. Reg / Mem 的“静态已解析”判定（`5801-5808`）：C2 后 Mem 侧为 `absoluteSlotEa(op,&slot) && structure_.import_slots.count(slot)!=0`；未解析者走动态 HANDOFF（`5809-5832`）；
6. 其余 → `fail("proto-dabi v13 S5: call site … matches no migrated shape")`（`5841-5843`）。

对**未迁 IAT 槽**的 `call [IAT 槽]`：
- 分支 1 不命中（槽不在壳清单）；2/3 不适用；4 不适用（Mem 非 Imm）；
- 分支 5：`absoluteSlotEa` 真且 `import_slots.count(slot)` 真（IAT 槽就是 PE 导入表项）⇒ `statically_resolved=true` ⇒ **不进动态**；
- 落 6 的 S5 fail（响亮、点名站点）。
⇒ C2 **不会**把未迁 IAT 槽放成动态 HANDOFF。**应保留的判据正是 `import_slots.count(slot)!=0`，不是 `shim_shell_slots.count(slot)`**。若误改成后者：未迁 IAT 槽会掉进分支 5 的动态 HANDOFF（把 IAT 槽里的桩 EA 当运行期目标），绕过壳的栈清理/esp 断言与“未迁即响亮 fail”的口径——必须避免。

### 3.3 非 IAT 绝对 `call [mem]` 走动态 HANDOFF 后的语义

- 4 个站点 `0x4B9A2E`（`[0x0055E1B8]`）、`0x4B9A6D`（`[0x0055E1B8]`）、`0x4B9AE1`（`[0x0055E1D0]`）、`0x4B9F60`（`[0x0055E1CC]`）：在 0x4B92F0 的**本地跳表 case 块**里（`jpt_4B9869` 的 case 278/273/281 与 `jpt_4B9C42`/local 流；`0x4B9A22`/`0x4B9A40` 等是本地 case），不在 `0x4B99B7` 分量。
- 动态分支先检查 `dispatchable(ret)`（`5812-5816`）→ 4 个 ret（`0x4B9A34` / `0x4B9A73` / `0x4B9AE7` / `0x4B9F66`）都在本函数本地块，`ownerOf(ret)!=0`、非 dropped、非桩页 ⇒ `dispatchable` 成立；若不成立会响亮 fail（不会静默）。
- `readValue(op)` 在 `pushValue` 之前（`5824-5825`）：对绝对 mem 而言不依赖 esp 顺序，对 `[esp+x]` 仍在压栈前读；C2 不改这个次序。`pushValue(ret)` 后 `emitProtoHandoff(dyn_target, HandoffKind::Dyn)`（`5830-5831`）= 9 槽 + `eip=target`、返回 `{0x40000000,target}`，本帧放弃，宿主在 target 处派发；与 `aot-function-abi-design.md` §13.3.3（`3672-3681`）的“间接/动态目标仍 HANDOFF”一致。
- 目标为 `GetProcAddress` 返回值：本镜像里 `0x55E1D0` / `0x55E1CC` 的写者分别来自 `0x4B9AC1` / `0x4B9F3C` 的 `GetProcAddress`；`dynamic_exports.cpp:31-32` 明确把 `CloseGestureInfoHandle` / `GetGestureInfo` 记为 XP 不存在（返回 0 + 127），而调用点前有 `test eax,eax / jz`（`0x4B9AC6-0x4B9AE0`、`0x4B9F41-0x4B9F5F`）⇒ 这两处运行期不会调 0。`0x55E1B8` 来自 `sub_48E630` 的返回值（`0x4BA94C-0x4BA957`），是运行期函数指针，目标是否 D 入口/桩页需 `<待核>`；若目标不可派发，宿主的 `lift_entry_miss`/响亮停是设计中的失败面，不是放宽。
- 动态目标若是 shim 桩 EA，宿主派发循环按既有 shim 派发处理（= §13.3.3 的桩页语义）；若目标是 guest 代码，必须是派发表入口，否则响亮停。静态上不预判（这正是“运行期才知道”的含义）。

### 3.4 影响面（`rg` 的 13 个绝对 `call ds:` 站点）

| 站点 | 目标全局 | 所在函数 | 是否 closure 根 |
|---|---|---|---|
| `0x4B9A2E` / `0x4B9A6D` | `0x0055E1B8` | `0x4B92F0`（WndProc） | 是（当前 S5 skip） |
| `0x4B9AE1` | `0x0055E1D0` | `0x4B92F0` | 是（同上） |
| `0x4B9F60` | `0x0055E1CC` | `0x4B92F0` | 是（同上） |
| `0x4BB0F7` | `0x0055E1B8` | `_WinMain@16`（`0x4BA890`） | 是（fs/gs skip） |
| `0x4BB5C2` | `0x0055E1B4` | `_WinMain@16` | 是（同上） |
| `0x40597B` / `0x405E86` | `0x0055E1B4` | `sub_4057B0` | 否 |
| `0x4086B1` | `0x0055E1B4` | `sub_408620` | 否 |
| `0x41422C` | `0x0055E1B8` | `sub_413DD0` | 否 |
| `0x42FCB8` | `0x0055E1B4` | `sub_42FBC0` | 否 |
| `0x433BAE` | `0x0055E1B4` | `sub_433AB0` | 否 |
| `0x4B929F` | `0x0055E1B4` | `sub_4B9240` | 否 |

⇒ C2 影响的**D 体站点**目前只可能落在 `0x4B92F0` 与 `_WinMain`（两者都 skip），所以本提交的 ON skip 直方图**可能不变**；`<待核>`。这与“4 个站点变成动态 HANDOFF 而不在 skip”不同：它们**本来就在 skip 根里，不会被发射**；只有将来根可 specialized 时才会在 `.ll` 里看到 `; S5/D dynamic-call @ 4B9A2E` 等（代码在 `5829` 写注释）。

### 3.5 其它 `absoluteSlotEa` 使用者（`rg`）

- `lift_iat.h:88-93` 的 `iatOf`（只对 `IatModel` 查表，模型来自 `PeImage::imports`）；
- `lift_gen.cpp:4835` 导入 thunk 识别（随后强制 `import_slots.count(thunk_slot)`，`4836`）；
- `lift_struct.cpp:151`（must 格 `mov r,[任意绝对]`，随后 `lift_gen.cpp:4892-4899` 再用 `import_slots` 映射；非导入槽被丢弃）与 `:709`（`iatOf` 只用模型行；`modelled` 之外保持 `kUnknown`）；
- `lift_gen_emit.cpp:5667`（壳槽；壳槽 ⊆ `import_slots`）、`:6081`（U 体 `emitCall` 本来就 `absoluteSlotEa` + `import_slots` 双判，C2 只是把 D 体对齐到它）、`:5735` 仅注释（thunk 集合已是 `absoluteSlotEa`+`import_slots`）。
⇒ **除 `5807` 外没有别处依赖“任意纯绝对地址 = 静态已解析”的旧语义**；C2 不会波及其它发射分支。唯一需要同步的是 `5783-5800` / `5835-5840` 的注释。

---

## 4. 守卫建议（问题 4）

- **C1：不加新守卫、不加 mutation 条目**（与 analysis §5 一致）。遗漏槽在生成期会响亮 fail 并点名站点；改坏清单/计数属状态性断言，违反 §10 / §16；“把 kTakeControl 加进清单”这类策略面已由 `s7-iat` 的 `modelled==false`（`tests/s7_iat.cpp`）、`lift-shim-outcome`、运行时槽一致性闸与 `%ShimOut.esp` 断言兜住，不需要把当前清单再钉一条测试（且 S4b 后 `kTakeControlImports` 本身会变）。
- **C2：建议也不加新守卫**。按 AGENTS §10 三问与 `docs/03-emulator/README.md` §0.1：
  - (a) 回退 C2 的后果是“非 IAT 绝对调用站点重新被当静态已解析 → 该根 S5 skip（退回 U 体，或在目标态不进 D）”，不是用户可见错或数据损坏；且在 C1+C2 的当前树里 `0x4B92F0` 本来仍被 `DestroyWindow` 挡住，`_WinMain` 被 fs/gs 挡住 ⇒ **无当前可见行为变化**；
  - (b) skip 行 (`proto-dabi:   skip 0x…`) 与 `specialized/skipped` 计数是可见的；不是“没人发现”；
  - (c) 删守卫不会让某个错误静默通过——它只守住一个迁移期的发射器形状。
  - 另外 §0.1(f) 明确把“断言源码里还有这句话”列为不算守卫；`dabi-jmp-handoff.ok` 是项目已有的 L3 形状锁，但按现行 §16 不宜再复制一条。
- **如果父级坚持要形状锁**：只**扩** `tools/test/dabi-jmp-handoff.test.mjs`（不要新建文件），在 `FnEmit::emitProtoCall` 的 D 分支里断言 `Mem` 的 `statically_resolved` 同时依赖 `structure_.import_slots.count(slot)`（并断言它不是只写 `absoluteSlotEa(op, &slot)`）；把 `5807` 改回裸 `absoluteSlotEa` ⇒ 该用例红。**不要**配 `tools/mutate-check.mjs` 条目（默认不加；即使加也要 CTest/命令实测红，而它是源码形状、非用户可见面）。若只做行为验收，C2 只能由 ON 构建/运行读数确认，不要把形状测试当行为证明。
- `tools/test-frozen.json` / `tools/trusted.json`：前者无 `dabi-jmp` 条目，后者为 `{}`；不会因这些文件冻结/禁用而失效。

---

## 5. 验证判据（问题 5）

**构建**：dev 树（`E:\Projects\amayui-re-dev`）用 **split=1**（不是 8；`split=8` 有 open 单 `REQ-01M9SCS8AKZ550C33N1R0FNG90` 的 NULL 问题），`-DLIFT_AOT_PROTO_DABI=`、`-DLIFT_AOT_PROTO_DABI_FILE=.../aot/closure.txt`、`-DLIFT_AOT_PROTO_DABI_SKIP=ON`、`-DLIFT_AOT_SPLIT=1`；先清 split>1 生成物（按 analysis §6.1 / `iterate.sh` 口径）。ON 结束还原 `OFF/split=8`（清 split=1 产物后 configure/build）。

**预期读数（形状，不猜数字）**：

1. `lift-gen: [shim-shell] slots=42（…）`（12+30；旧 12 见 `lift_iat.h:158-237`）。`[shim-shell] sites=`（`lift_gen.cpp:5179-5182`）是**D 体已发射站点**数：C1 若解锁新根则增加；C2 不直接改站点数。
2. `proto-dabi: specialized=<N'> skipped=<M'> of 1332`：`N' >= 797`、`M' <= 535`（当前基线 `specialized=797 skipped=535`，CTX §2）。C1 可能解锁不止 WndProc 的根，N' 可能上升；C2 可能不改变它（原因见 §3.4）。**不要**把 N'=797 还是 798 当断言。
3. `proto-dabi:   skip 0x4B92F0 …` **仍应出现**，原因应为 `proto-dabi v13 S5: call site 0x4B967B matches no migrated shape`（`DestroyWindow`，`0x4B967B`；若报 `0x4B9689 ShowWindow` 说明 DestroyWindow 不再是第一失败，需解释）——**不是** 0x4B9373 PostMessageA / 0x4B981E KillTimer / 0x4B9BA9 timeGetTime。
4. `proto-dabi:   skip 0x4B99B7 …` **仍应出现**，原因应为 `… call site 0x4B9A17 …`（`SendMessageA`；`GetForegroundWindow` 0x4B9A02 已入槽）。若 `0x4B99B7` 没出现在 skip，按 `<待核>` 重核分量归属，不要硬套。
5. 4 个非 IAT 站点：**本提交不要求**它们在 skip 行消失（0x4B92F0 仍 skip，探针只记第一个 fail）。若某新 specialized 根的 IR 里出现 `; S5/D dynamic-call @ 4B9A2E` / `4B9A6D` / `4B9AE1` / `4B9F60`，或 `proto-dabi-handoff-sites:` 的 `dyn=` 增加，可作 C2 生效的正证据；`<待核>`。`le_hit_4B92F0` / `@lookup_entry.kind==0` **仍不应命中**。
6. S5 直方图：`skip` 原因里 `S5 call site` 数量应下降（下降量只来自 C1 解锁/推进的根；C2 只改变“非 IAT 绝对 call”不再命中 S5，但若根仍被别的 S5 挡住则看不到）。其它类别（fs/gs、x87、div、canonical、atomic、resume）不应因本改动增加；若有新类别出现，先看是不是新 specialized 根暴露出别的静态判据（`<待核>`）。
7. boot-240 指纹（`LIFT_PROTO_DABI_STATS=1`，`--max-frames 240`）：`exit 0`、`stop : stopped @ eip=00498AE4`、`frames : 240`、`region : arena in_use=108595152 peak=108595152 surfaces=21`、`table : … misses=0` 逐位不变；`proto-dabi:` 行 `shim-shell-esp-bad=0`。`shim-shell=` / `table lookups` / `sync-call=` 是结构性计数，可变化，不作指纹。若指纹变或出现 `[host-gate]`/`[sync-call] ⛔` 新 EA，**停**回去看是不是某个新 specialized 根触发了新的动态目标（尤其 C2 的 HANDOFF 到 `0x55E1B8` 等）。
8. SAVE10：**本提交不需要跑**（`0x4B92F0` 仍非 D 入口，`@lift_call_guest_sync` 的入口判据在它上面仍会 `lift_proto_sync_not_dabi`；预期待 `[sync-call] ⛔ … EA 004B92F0`/`sync-call-stop>0` 与改动前一致，不会因 C1+C2 变绿）。若父级为了回归仍跑，判据 = “没有出现**新的** stop EA / 插件没有比改动前更早失败”；**不要**用 `sync-call-stop=0` 或 `scenario-save10: survived` 当本提交判据（那是 S4b 之后的判据）。
9. 测试：按 §18 不跑全量 `ctest`/`pnpm test`。若 C2 没加测试，本提交的具名回归只有 ON 构建读数；若扩了 `dabi-jmp-handoff`，跑 `node --test tools/test/dabi-jmp-handoff.test.mjs`（改坏 C2 那行应红）。`REQ-01M9TFPYF0…` / `REQ-01M9TJX…` 的 `progress`/现状段需在 main 由父级更新（Skip 原因从 PostMessageA 变为 DestroyWindow、清单 12→42 等）；在 dev 不改 `data/**`。

---

## 6. 提交建议（问题 6）

- **两条提交**：
  1. **C1**：`lift_iat.h` 的 30 行入单 + 修正 `:98-104` / `:156-157` 的过时快速路径注释（含 S1b 判据 ② 的说明）。这是“配置/清单迁移”；不提发射器。
  2. **C2**：`lift_gen_emit.cpp:5806-5807` 的 `Mem` 静态解析收紧 + 同步 `:5783-5800`（及 `:5835-5840` 若需要）注释。最好单独一条（`fix:` 或 `feat:`）便于 revert/审读；“一条提交一件事”。
- 若扩 `dabi-jmp-handoff` 测试，跟 C2 同一条（它守 C2 的形状），不要单独一条；但按 §4 建议不加。
- **文档 / 需求单**：`docs/**`、`data/**`、`AGENTS.md`、`CTX.md` 只在 main 由父级改；C1/C2 不碰。当前 `REQ-01M9TFPYF0…` 的“POSTMESSAGE 首个 skip”和 `REQ-01M9TJX…` 的“12 槽清单/当前 skip”会在 C1 后过时，父级收口时更新即可（不要在 dev 同步）。`.tmp` 报告 gitignored，不入这两条代码提交。
- 没有新增/改名 CTest，所以无 CTest 锚点变更；若在 main 侧把新 JS 测试挂到需求单，需父级 `--set` 锚点（不是 dev 的事）。

---

## 7. 是否应当先停（问题 7）

**不 stop。** 逐槽没有发现“调 guest / take_control / 改 eip/栈/EDX/浮点/sret / 非 stdcall 却按 stdcall 清栈”的槽；C2 也不会放行未迁 IAT 槽（判据保留 `import_slots`）。

会触发“停 + 最小修法”的条件（实现/验收时注意）：

- 若实现把 C2 写成 `shim_shell_slots.count(slot)` 而不是 `import_slots.count(slot)` ⇒ **停**，改回 `import_slots`（否则未迁 IAT 槽变动态 HANDOFF）。
- 若实现把 `DestroyWindow`/`ShowWindow`/`SendMessageA` 任一加入了清单 ⇒ **停**，删除该行（它们必须走 S4b 同步调用；`kTakeControlImports` 是权威名单，`lift_iat.cpp:51-62`）。
- 若某槽实现里发现 `finishShim` / `take_control` / `startWndProc` 调用（当前 30 个没有）⇒ **停**，该槽转 S4b 同步调用。
- 若 ON 构建后 boot-240 指纹变化或出现新的运行期停点（尤其是新 specialized 根里的 C2 动态 HANDOFF 目标）⇒ **停** 并定位是哪个新 specialized 根/哪个动态目标；不要用刷 skip 或改指纹来过关。最小修法是把该根排除/等 S4b 或修对应动态目标面，不要放宽 C2 判据。

---

## 附录：本次只读核对用到的命令 / 读数

```text
git rev-parse HEAD  → b971d6ec69b63960261ff101677a52028be98a3c
git status --porcelain → （空）
# 只读命令（未构建、未跑测试、未改代码）
node tools/cli.mjs disasm-at at --ea 0x4B9A2E --bytes 24
node tools/cli.mjs disasm-at at --ea 0x4B9A6D --bytes 16
node tools/cli.mjs disasm-at at --ea 0x4B9AE1 --bytes 16
node tools/cli.mjs disasm-at at --ea 0x4B9F60 --bytes 16
node tools/cli.mjs disasm-at at --ea 0x4BA957 --bytes 24     # 0x55E1B8 写者：sub_48E630 返回值
node tools/cli.mjs disasm-at at --ea 0x4B9AC1 --bytes 24     # 0x55E1D0 写者：GetProcAddress
node tools/cli.mjs disasm-at at --ea 0x4B9F3C --bytes 24     # 0x55E1CC 写者：GetProcAddress
node tools/cli.mjs disasm-at at --ea 0x4BB0F7 --bytes 8      # _WinMain 内 call ds:dword_55E1B8
node tools/cli.mjs disasm-at at --ea 0x4BB5C2 --bytes 8      # _WinMain 内 call ds:dword_55E1B4
node tools/cli.mjs disasm-at at --ea 0x4B99F8 --bytes 0x4C   # 0x4B9A22/0x4B9A40 本地 case
node tools/cli.mjs disasm-at cases --ea 0x4B9869 / 0x4B9338 / 0x4B9C42
# 语料里 call ds: 全量 = 13 个（见 §3.4 表；其余 7 个在非 closure 根函数）
# 文本核对（grep 工具 / 阅读）：lift_iat.h / lift_iat.cpp / lift_gen.cpp /
#   lift_gen_emit.cpp / lift_abi.cpp / shims.cpp / shim_clock_fast.h / host_window.cpp /
#   host_thread_gate.h / user32_window.cpp / user32_input.cpp / user32_menu.cpp /
#   kernel32_process.cpp / kernel32_file.cpp / kernel32_time.cpp / dynamic_exports.cpp
# 计数：lift_iat.h 里现有 `if (m == ... && n == ...) return true;` = 12 行
#        .tmp/radical-aot/imports.json 中 35 个相关名字均只属于一个 DLL
```

> `<待核>` 汇总：C1 解锁其它根的数量/是哪些根；C2 对当前 ON skip 的零效果是否成立；`0x55E1B8` 运行期目标是否可派发；`0x4B99B7` 分量归属（沿用 analysis 附录 B #1）；`_WinMain` 的 fs/gs 归属要以 ON 构建 skip 行确认（本复审按 `.lst:296895` 的 `fs:0` 判断它当前 skip，未构建验证）。
