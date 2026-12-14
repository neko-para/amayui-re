# v13 S4b 只读设计复审：`0x4B92F0` D 入口 + WndProc 生产者迁同步 + C2 + 槽入壳

- 复审对象：`.tmp/v13-s4b/design.md`（全文 467 行）
- 日期：2026-12-15（win32；只读）
- 基线：`main` = `E:\Projects\amayui-re` HEAD `105d6f5c`，工作树干净；`dev` = `E:\Projects\amayui-re-dev` 同一 HEAD，`out/CMakeCache.txt` 实测 `LIFT_AOT_PROTO_DABI=` 空 / `_FILE=` 空 / `_SKIP=OFF` / `_SPLIT=8`，`out/aot/lift_aot.split.txt` 为 OFF 形状（`max-bytes=19279084`）。⚠ 这是 dev 的 OFF 形状，**不是**文档里的 ON 读数。
- 性质：本轮只读。未改产品代码 / 测试 / docs / data，未构建、未跑 CTest / 游戏、未 commit、未 kill 进程。唯一写入 = 本文件。搜索用 `rg`，未用 `grep -r`。

**结论：approve with changes（不 stop）**。核心迁移（C2 + 两个 shim 同步 + 槽 + Tier C）方向正确，逐生产者 Normal 的宿主续延可逐项复刻；C2 判据与 `import_slots` 时点正确；`shim_shell_slots` 只看 `shimShellMigrated` + 导入表，`modelled=false` 不挡壳；壳的四档（含 status 3 经 S1 翻成 HANDOFF）在宿主侧仍泵 SEH。**但有三件事必须改/必须裁决**：① design 对 `Unavailable` 的“ON 下静默落回旧路”判断不成立（见 §3）；② 同步路径对 **WndProc 内 SEH** 与**嵌套同步帧 retain** 不保持旧 resume 语义，必须明说并决定是否接受（见 §1.4/§7）；③ 新行为测试的 fake seam 形状有硬坑（Normal 必须回显 shim-entry ESP；Stop 必须置 `cpu.running=false`），design 的 §6.2 没写（见 §8）。另外预期 808/809/810 只能当指示、不是判据；`max-part` 必须构建后 `--verify-split` 实测。

---

## 0. 必须改 / 必须裁决（汇总）

1. **§7.1-1 / §3.2 的 `Unavailable` 风险表述**：ON 下拿到哨兵后再 `Unavailable`，**不会**静默走成一趟可工作的旧路。`callGuestSync` 的 Unavailable 全部发生在调 IR 之前（`lift_abi.cpp:1600-1610, 1628-1631`）；对已通过前置检查（`callee=w->proc!=0`、非零哨兵、args 非空）的生产者，唯一剩下的前置失败（esp 不足 / 回调帧未提交 / `cpu.calls==nullptr`）会让旧 `startWndProc`（`user32_window.cpp:120-134`）以同样/更严的条件失败，调用方随即 `shimAbort`（`std::abort`，`register.h:142-150`）；`pushSyncFrame` 失败在哨兵非零且 `committed(frame_esp, need)` 已检查后实际不可达。⇒ 这不违反“非 D 入口响亮停 / 不静默回退”的口径。**建议**改设计措辞；实现上可把“取得哨兵后 `Unavailable`”在共用 helper 里升级成响亮 Stop（设 `running=false` + `stop_why` 点名 api；约 5–10 行），与结构性的 `!guestSyncAvailable()` / 哨兵==0 明确分开。**不要**改 `callGuestSync`/S4a 的结构性缺席契约。代价：仅把本会 `abort` 的分支变成命名 Trap；OFF 不变。
2. **SEH 等价性必须显式裁决**（最大风险）：Shell 的 status 3 翻 HANDOFF、宿主靠 `seh_.busy()` 泵，这一条本身成立（§5.3）；但旧 resume 帧的边界槽是 `kContinuationEa`，`pumpSeh` 能看见它（`guest_call.cpp:41`；`aot_run.cpp:275-287`），旧路径在回调内 SEH 能否处理完再续跑必须由夹具确认；而新同步路径在 status 3 返回时 **宿主 C++ 帧已经返回**，设计所依据的 S4a 代码注释明说“逃出后 guest 再 `ret` 到哨兵仍由哨兵 shim 按异常族响亮停”（`aot_run.cpp:252-253`）；且嵌套同步调用时 `retainSyncFrameForSeh` 只标 `frames_.back()`（`guest_call.cpp:224-239`），外层 sync 帧不会被 retain。⇒ 若需求要求“WndProc 内 SEH 处理并正常返回”也保持旧 resume 指纹，**这份设计不能过（停）**，需先做 sync-SEH 深度设计（至少：记录本次 sync 帧深度，status 3 时按深度处理/保留，而不是只 retain 顶帧；并定义回哨兵语义）。若只需保证“现有的 pumpSeh 边界判据不坏 + boot-240/SAVE10 无 WndProc raise 路由”，则可接受为 S4a 既定语义差，但必须在设计/需求单登记为明确偏差 + `<待核>`，并补具名夹具或路由，不能写成“逐项等价”。
3. **寄存器级语义差**：旧 `resume()` 在续延前把 `cpu.ecx` 恢复成 `start()` 前的 caller ECX（`guest_call.cpp:112-115`）；新 sync Normal 把 `callGuestSync` 回写的 9 槽（`lift_abi.cpp:1680-1681`）原样当现场，ECX 是 WndProc 返回时的值。其它 GPR/EFLAGS 旧路本来也是回调留下的，因此差别集中在 ECX（以及 Stop 档的 EIP/ESP/EAX）。要么在 Normal 续延里显式恢复 caller ECX 以求严格等价，要么在设计与交付里明确接受“标准 Win32 调用约定下 ECX 易失，sync 走 D-ABI 正常 9 槽语义”；不能声称“逐项等价”而不提。另：`Stop` 档新路按 S4a `take_control=false`，`invokePrepared` 会弹 `4+stdcall_bytes` 并写 `eip=ret_ea`（`shims.cpp:750-754`），旧路 `take_control=true` 不弹；这会让 WndProc 内停机/退出的 `stop @ eip`、栈现场与旧路不同（design §7.1-2 已点，但要按 `WM_CLOSE`/`ExitProcess` 路由实测或明确接受）。
4. **预期读数措辞**：808/524、809/523、810/522 只是**在当前 1,332 根下、且目标根没有其它静态阻挡、且没有别的根因新槽入单而连带解锁**时的推算。槽清单是全局的（`lift_gen.cpp:4879-4905`），新增 DestroyWindow/ShowWindow/SendMessageA/CreateWindowExA/UpdateWindow 会影响所有含这些槽的 D 体；除了 `0x4B92F0`/`0x4B99B7`/`0x4BA310`，还可能有别的根解锁（尤其 Tier B 的 SendMessageA 有 11 个调用点、但函数根检查显示仅 `0x4B99B7` 分量命中；仍应以构建日志为准）。`0x4BA310` 解锁是 `<待核>`；`0x4B92F0` 解锁后若仍有 S5/B 或 D-D canonical fail，则 Tier A 不是 808。⇒ 判据写“目标 skip 行消失 / S5 直方图下降 / 目标 le_hit 命中”，不要把具体数字当断言；`slots=` 44/45/47 是清单的确定性计数，但 quiet 日志看不到时以 part00 的 `@shim_p0_*` 数量或 non-quiet gen 核对。
5. **测试形状**（§6.2）必须补两点，否则新增“行为守卫”本身是错的（见 §8.1）：Normal 时 fake 回的 `regs[4]` 必须是本次 shim 入口的 ESP（`callGuestSync` 的 status 0 契约写回“入口值”，`lift_abi.h:594`），不能沿用现有 `arm()` 的固定 `stack_top-4`；Stop 时 fake 必须把 `host->cpu->running=false`（否则 shim 的 `take_control=false` + running 仍真会被 `invokePrepared` 归成 Normal，`shims.cpp:775-782`）。
6. **原子提交**（§4.2）：C2 可独立前置；**同一个 producer 的 shim 迁移与对应槽必须同提交**（design 已说）；补两条：① 迁移 shim 是**全局**的（U 体调用点也走新 shim），不是只影响 D 根——若 WndProc 仍未 D（例如先迁 shim 后落 C2/槽），U 体调用方会在 ON 下先 `@lift_proto_sync_not_dabi` 响亮停；② 若拆 Tier，Tier C 以 Tier A（0x4B92F0 已是 D）为前提，Tier B/C 都是累积集，不能单独先上。最小原子集 = C2（可先前置提交） + DestroyWindow/ShowWindow shim + 这两个槽（Tier A）；若一次交 Tier C，则同一条提交内含 5 个 shim + 5 个槽，且 C2 已在历史或同提交。
7. **注释/名单**：`lift_iat.h:155-158`、`:242-249` 的“回调生产者不能入壳”必须同提交更新；`lift_gen_emit.cpp:5805-5807` 的 C2 旧注释必须同提交更新。`kTakeControlImports` 与 `modelled` 公式建议**不动**（异常族仍可能 take_control）；只补一句“WndProc 族正常路已同步化”。
8. **`--verify-split` 不可省**：见 §7.2；超 20 MiB 即停由父级裁决，⛔ 不得放宽上界 / 改 split 数。

---

## 1. 逐生产者同步版语义核对（问题 1）

### 1.1 旧路事实（源码逐条核）

| 生产者 | 旧路（`user32_window.cpp`） | 旧续延 | 同步 Normal 必须的输出 |
|---|---|---|---|
| `CreateWindowExA` | 全局形态判定在回调前（`:238-257`）；仅在 `win && win->proc!=0` 时 `startWndProc(:262)`；`finishShim(call,true)`（`:275`） | cont `:264-272`：`result==0xFFFFFFFF` ⇒ `destroyWindow(hwnd)`、`*out=0`；否则 `*out=hwnd` | 同样判断**回调 EAX**（`GuestSyncResult::eax`）；`call.result = 0 / hwnd`；Normal 才 destroy。**返回的是 hwnd，不是 0/1**（只有 -1 失败时 0）。回调后不要再用回调前的 `HostWindow* win`（可能已销毁）。|
| `DestroyWindow` | `requireWindow(:287)`；有 proc 才 `startWndProc(:291)`；`finishShim(:300)`；无 proc 直接 destroy + result=1（`:303-304`） | cont `:293-297`：`destroyWindow(hwnd)` + `out=1` | Normal：**回调返回后** `destroyWindow(hwnd)`、`call.result=1`；非 Normal 绝不 destroy。`destroyWindow` 幂等（不存在返回 false，`host_window.cpp:116-126`），WndProc 内再调 DestroyWindow 造成的外层二次 destroy 与旧路逐句相同；窗口从表里移除的时点都在回调之后（旧路的 `resume` 里）。|
| `ShowWindow` | `old = w->visible`（`:314`）**先**存；`w->visible = cmd!=0`（`:315`）；仅 `proc!=0 && cmd!=0` 时 `startWndProc(:322)`；否则直接 result=`old?1:0`（`:333`） | cont `:324-327`：`*out=old?1:0`（忽略 EAX） | 保留“先写 visible、后回调”的顺序与日志位置；lparam 由回调前 client_w/h 算（`:319-320`）；Normal 结果 = 回调前 `old?1:0`，**忽略回调 EAX**；非 Normal 仍已改 visible（旧语义）。|
| `UpdateWindow` | `!w->dirty` ⇒ result=1 不发回调（`:343-346`）；`w->proc==0` ⇒ validateAll + result=1（`:347-351`）；否则 `startWndProc(:353)` | cont `:355-359`：`find(hwnd)`（可空）→ validateAll → `out=1` | 仅 dirty 且 proc!=0 才回调；Normal：**重新 find(hwnd)**（回调可能销毁窗口）后 validateAll、`call.result=1`；非 Normal 不 validate。|
| `SendMessageA` | `!w || proc==0` ⇒ `defWindowProcHost`（`:986-987`）；否则 `startWndProc(:991)` | cont `:993-996`：`*out=r`（EAX） | Normal：`call.result = 回调 EAX`；无 proc 路径不变。|
| `DispatchMessageA` | S4a 已有 sync（`:945`）；`!w||proc==0` ⇒ defWindowProcHost（`:939-940`） | 旧兜底 `:947-955`（`startWndProc` + `out=r`） | **本轮不动**；:947 兜底保留。|

`dispatchWndProcSync`（`:146-193`）的映射是此次新 helper 的模板：Normal：`result=r.eax, take_control=false`；Stop：`result=0, take_control=false`；Seh：`result=0, take_control=true, eip=kSehDispatchEa`；Redirect/Bail：`result=0, take_control=true, eip=r.next`。新生产者逐项照抄即可（Normal 的结果换成上表各自的值）。

### 1.2 必须逐项保留的细节（design §2.2 已覆盖，核对结果）

- `CreateWindowExA`：形态/presenter 逻辑**不能**挪到回调后（design 点了 `:238-257`）；回调后不得使用 `win` 指针；`-1` 分支的 destroy 也在 Normal。
- `DestroyWindow`：无 proc 路径不回调、结果 1；有 proc 路径的 destroy 在 Normal 后；嵌套/二次 destroy 安全（幂等）。**没有“回调前就删表”**——同步版不能提前。
- `ShowWindow`：`old` 取值与 `visible` 写入顺序是既有语义（`:314-315`）；`cmd==0` 不发 `WM_SIZE`、直接 `old?1:0`；`proc==0` 也直接返回；正常回调只在 `proc!=0 && cmd!=0`。
- `UpdateWindow`：`!dirty` 与 `proc==0` 两条短路不回调（`:343-351`）；Normal 必须重新 find；validate 只在 Normal（回调可能销毁窗口 ⇒ find 为空就跳过）。
- `SendMessageA`：defWindowProcHost 短路与 Normal 返回 EAX。
- `DispatchMessageA`：现有 sync 的 `api`（`"DispatchMessageA/WndProc"`）、结果 EAX、兜底与 `call.result=0` 等行为不动。

**结论**：在 Normal 档，五个生产者的副作用顺序、返回值、`call.result`、`call.take_control`、`cpu.eip` 均与旧续延一致（除 §1.3 的寄存器差分）；没有把“回调返回后的宿主续延”漏掉或多做。重入的 DestroyWindow 二次 destroy 与旧路一致。

### 1.3 不在 design 表里的差分（必须记录）

1. **ECX**：旧 `resume` 恢复 caller ECX（`guest_call.cpp:112-115`）；sync Normal 带回的是 WndProc 的 ECX（`lift_abi.cpp:1680-1681`）。其它 GPR/EFLAGS 旧路不恢复，所以只有 ECX 差。标准 stdcall 下 ECX 易失，通常不可观察，但这是“逐项等价”之外的一处；要么接受并写明，要么在 Normal 续延里显式恢复。
2. **Stop/Redirect/Bail 的帧现场**：`Stop` 新路弹发起 shim 的 `4+stdcall_bytes` 并写 `eip=ret_ea`（`shims.cpp:750-754`），旧路 `take_control=true` 不弹，且停点 `eip` 由回调内停因决定；`Seh/Redirect/Bail` 新路 `take_control=true` 不弹参数（与旧 resume 的最终弹栈语义也不同，但那是异常族上行的 S4a 约定）。design §7.1-2/§7.1-4 已列风险；需实测 `WM_CLOSE`/退出路线（若覆盖 WndProc），不能默认 boot-240 没走到就等价。
3. **SEH**：见 §0-2。旧帧（槽 `kContinuationEa`）的边界登记能被 `pumpSeh` 看见（`guest_call.cpp:41`；`aot_run.cpp:275-287`），旧路径的完整 SEH 行为需夹具确认；新 sync 帧在 status 3 返回时 C++ 帧已返回，回哨兵由 `shimGuestSyncReturn` 响亮停（`lift_abi.cpp:1479-1487`；`aot_run.cpp:252-253` 注释）；嵌套 sync 时 `retainSyncFrameForSeh` 仅 retain 栈顶（`guest_call.cpp:224-239`）。这不是 S4a 之外的新问题，但本次把更多 WndProc 生产者送进这条路径，必须显式裁决。

---

## 2. 哨兵 / 帧 / 栈 / 清理字节（问题 2）

1. **Normal 的 esp 口径正确**：`callGuestSync` status 0 把 9 槽（含 ESP=入口值 `esp0`）写回 cpu（`lift_abi.cpp:1679-1688`；`lift_abi.h:592-595`；IR `cs_done` 从 canonical 取 9 槽，`lift_gen_emit.cpp:10660-10664`）。这里的 `esp0` 就是 shim 入口 `cpu.esp()`（= 壳传入的 `sp`，指向调用点压的返回地址；`lift_abi.cpp:1401` 设 `cpu.esp()=sp` 后进 `invokePrepared`）。`invokePrepared` 在 `take_control=false` 时加 `4+stdcall_bytes`，正好等于壳期望的 `sp + oc.cleanup`（`shims.cpp:750-753`；`lift_abi.cpp:1433-1454`），因此 `%ShimOut` 的 Normal esp 断言成立。`call.stdcall_bytes` 仍唯一来自 `prepareLocked` 的 `cleanup-4`（`shims.cpp:576-579, 650-653`），不要手改，也不要填 `popped_bytes`（它只给旧 `finishGuestCallback` 用）。
2. **`finishShim(call,true)` 的交互**：只应在 OFF/结构性 fallback 的旧路调用；sync 成功（Normal/Stop）后 `take_control=false`，不能再调 `finishShim`。Seh/Redirect/Bail 时 `take_control=true`（与 S4a 同），外层 `invokePrepared` 不弹，**不要**为了“补干净”再加 cleanup（会双弹）。`args` 固定 4 个 `uint32`、`argc=4`，边界帧 5 字（哨兵 + 4 参数）与 WndProc `ret 16` 匹配。
3. **四档写回**：`callGuestSync` 在 status 1/3/0x40000000/BAIL 都先写回 9 槽（status 3 不 pop，status 非 3 已 pop 同步帧；`lift_abi.cpp:1647-1681`）；shim 只按 §0 表写 `call.result / take_control / cpu.eip`。Stop/Seh/Redirect/Bail 与 `dispatchWndProcSync` 逐行同形（`:165-190`）。
4. **帧登记**：`pushSyncFrame` 的边界槽 = `cpu.esp()-4*(argc+1)`（`lift_abi.cpp:1607-1609`，`guest_call.cpp:162-191`）；嵌套同步调用各压一层、LIFO，`innermostBoundary` 取最内层（`guest_call.cpp:268-...`；`aot_run.cpp:275-287`）。`pumpSeh` 的 `sehBoundaryOf` 用最内层；SEH 收口后由 `pumpSyntheticEas` pop retained（`aot_run.cpp:246-262`）。**正常嵌套**匹配；**嵌套 + status 3** 有 §1.3-3 的 retain 深度问题（design 没写）。
5. **`guestSyncSentinel` 顺序**：必须先 `!guestSyncAvailable()` 再取哨兵，否则 OFF/夹具会白占桩槽（design §3.1 已强调；`user32_window.cpp:150-161` 是既有样板）。`user32-window` 夹具没有 bind 桩页（它手工给 `stub_ea`，见 `tests/user32_window.cpp:234-240`），顺序错的话测试**不一定红**（`addRuntime` 失败返回 0 后仍落旧路），所以这是 code-review 项，不能只靠现有测试。

---

## 3. `Unavailable` 的语义与裁决（问题 3）

**核对 `callGuestSync` 的 Unavailable 全集**（`lift_abi.cpp:1600-1631`）：`!guestSyncAvailable()`；`cpu.calls==nullptr || callee==0 || ret_sentinel==0 || (argc!=0 && args==nullptr)`；`cpu.esp() < need`；`!committed(frame_esp, need)`；`pushSyncFrame` 失败（返回前打一行 `[sync-call] ... 帧登记失败`）。其中：
- 对五个生产者，调用前已确认 `w && w->proc!=0`、`args` 为固定数组、`sentinel!=0`（helper 已检查），因此 `callee/args/sentinel` 三维恒过。
- `cpu.calls==nullptr`、`esp<need`、未提交：旧 `startWndProc` 走 `GuestCallStack::start`（`guest_call.cpp:14-35`）对这些条件同样返回 false（或更严格），随后生产者 `shimAbort`（`user32_window.cpp:274/299/329/362` 等；`register.h:142-150`）⇒ **响亮的 abort**，不是静默旧路。
- `pushSyncFrame` 失败：其条件（`guest_call.cpp:165-176`）在 `callGuestSync` 已检查 `boundary_esp != 0`（哨兵非零、frame_esp 已在上面算出并 committed(need)）之后实际不可达；若真发生，它也打一行，且旧 `start` 会重算同一 frame（同样的 committed 条件）——可工作的旧路只存在于 `esp==20` 且低地址 20 B 已提交这种荒谬布局。
- 结构性的 `!guestSyncAvailable()`（OFF/无生成物）与哨兵 0（无桩页/无注册表）才是**合法** fallback 条件；design §3.1 的“先 available 再 sentinel”正确。

**裁决建议**：**不违反**“非 D 入口响亮停/不静默回退”；design 的 §7.1-1 需要改写。实现上推荐做最小显式化：在共用 producer helper 里，`!available` / `sentinel==0` → 走旧路；取得哨兵后 `callGuestSync` 若还返回 `Unavailable` → 设 `cpu.running=false`、`stop_kind=Trap`、`stop_why` 点名 api/EA（响亮停），不要再次 fallback。代价约 5–10 行，不碰 `callGuestSync`、不改 OFF、不改变现有测试；收益是把“依赖旧 start 的 abort”变成可归因的无歧义停。若父级要最小改动：保留 fallback 也可以，但交付必须写明“post-sentinel Unavailable 的每个可达分支都会在旧 start 里 abort”，并把 `pushSyncFrame` 失败按不可达处理/断言。

---

## 4. 原子性与提交（问题 4）

1. **C2 独立提交安全**：C2 只改 `emitProtoCall` 的 Mem 静态判据（`lift_gen_emit.cpp:5809-5816`）；`import_slots` 在 `lift_gen.cpp:4844-4847`（`analyzeStructure` 之后、壳清单/发射之前）无条件填好，`FnEmit` 读它时表已齐。当前 13 个 `call ds:<绝对>` 站点中，闭包根只落在 `0x4B92F0`（4 个）与 `_WinMain@16`（2 个，0x4BA890）；其余 7 个所在函数均不是 closure root（已逐条核 `.lst` 与 `aot/closure.txt`）；这两个根本来就各自因 DestroyWindow/fs·gs skip ⇒ C2 单独**预期**不改变 `specialized/skipped`（仍需 ON gen 日志确认；C2 也不会让未迁 IAT 槽变动态——见 §6）。C2 是安全前置提交。
2. **必须成对的原子集**：
   - 一个 producer 的 **shim 迁移 + 对应槽入 `shimShellMigrated`** 必须同一提交（否则：只入槽→旧 shim `take_control` 使 D 体壳站点变 Redirect、且 D 体内部 resume 可能落到非可派发内部 EA；只迁 shim→U 体调用方（迁移是全局的，不只 D 根）在 0x4B92F0 仍是 skip 的构建里会先撞 `@lift_proto_sync_not_dabi` 响亮停）。
   - Tier A 的原子集 = **C2（已在历史即可） + DestroyWindow/ShowWindow 两个 shim（含改动注释） + 槽 0x0051D348/0x0051D34C**。这是解锁 0x4B92F0 的最小集。
   - Tier B（SendMessageA + 槽 0x0051D3B0）与 Tier C（CreateWindowExA/UpdateWindow + 槽 0x0051D35C/0x0051D32C）是各自原子对；**Tier C 必须以 Tier A 在历史里为前提**（CreateWindowExA/UpdateWindow 的 shim 会同步调 0x4B92F0，若它仍 skip 就响亮停）。Tier B 同样以 0x4B92F0 已 D 且 C2 已在前为前提（SendMessageA 从 U 体调用也会进 sync）。
   - 若按 design 推荐的“一次 Tier C”：一条提交内放 5 个 shim + 5 个槽 + 注释，C2 要么已在历史要么同提交，最省心；若分 Tier，每个中间提交都必须自己过 boot-240/SAVE10（因为每个 shim 迁移都改变所有 U 体调用方的路由），不能只在最终 Tier 验一次。
3. **DispatchMessageA 槽**：本轮不必加。它的调用点在 0x4123DD/0x4128D4/0x4CF994，均不属于这三个目标 root 的 D 体；S4a sync 已在 shim 内，旧兜底保留即可。以后加它会是 48 槽，且是“只加槽、不迁 shim”的特例（需自行验证 U/D 体路由），不放进本批最小集。
4. **提交切分建议**：
   1. `fix: tighten D-ABI Mem call static-resolution to import slots (C2)`（含 `lift_gen_emit.cpp` 注释；不加守卫也行）。
   2. `feat: migrate WndProc callback producers to host->guest sync (S4b Tier A)`（DestroyWindow/ShowWindow shim + 2 槽 + `lift_iat.h` 注释；可带 §6 纯行为测试，但 CTest 名不变）。
   3. 可选 `Tier B`（SendMessageA + 槽）。
   4. 可选 `Tier C`（CreateWindowExA/UpdateWindow + 2 槽）。
   （Tier C 合进 2 也可；不要只交 shim 或只交槽。）

---

## 5. 槽入壳 / `IatModel` / 壳形态（问题 5）

1. **`shim_shell_slots` 生成**：只读 `opt.s7 && opt.shim_import` + `shimShellMigrated(imp.module, nm)` + `PeImage::imports`（`lift_gen.cpp:4884-4891`）；**没有** `mayTakeControl` / `modelled` 排除，也没有 `kTakeControlImports` 检查。`emitProtoShimShells` 只要求槽在 `import_slots` 里，否则 fail（`lift_gen_emit.cpp:10707-10712`）。因此把 5 个槽加进清单即可发壳；42→47（或 44/45）。
2. **`modelled=false` 的影响面**：`kTakeControlImports` 只进 `buildIatModel` 的 `row.modelled = fn && !mayTakeControl(...)`（`lift_iat.cpp:51-62, 92`）；`modelled` 的消费者是 `analyzeStructure` 里间接 `call *[IAT]` 的 esp 建模（`lift_struct.cpp:704-717`）与 `[shim-meta]` 读数（`lift_gen.cpp:4793-4804`）。D 壳发射器读 `shimShellSlots` 而不是 `IatModel`；派发/运行期也不读 `modelled`。⇒ **不挡壳、不影响运行期/派发**。保持 `kTakeControlImports` 与 `modelled=false` 是保守且正确的（异常族仍可能 take_control）；不要为“清单好看”删除名单。
3. **壳的四档形态**：
   - Normal：`%ShimOut` status 0、next=ret_ea（`shims.cpp:782`）；9 槽来自 canonical 的 cpu 现场；esp 断言成立（§2-1）；调用点 9 槽落回 SSA 后 `br bb_<ret>`（`lift_gen_emit.cpp:5893-5916`）。✓
   - Stop：status 1（`cpu.running` 已由回调内停因置 false，`lift_abi.h:574`）；shim 写 `result=0, take_control=false`，`invokePrepared` 在 `cpu.running==false` 时分类为 Stop，同时按 `take_control=false` 弹参/写 ret_ea；壳 status 1、next=0；根 wrapper 走 `pd_halt` 返回 kLiftHalt（`lift_gen_emit.cpp:11036-11053`）。✓（但停机现场与旧路有差，见 §1.3-2。）
   - Seh / Redirect / Bail：见下条。
4. **壳的 status 3 分支**：`emitProtoCallShell` 把 status 3 翻成 `0x40000000`，next 仍为 `kSehDispatchEa`（`lift_gen_emit.cpp:5936-5957`）。这**不是**本次新增的偏离（S1 临时口径），而且当前根 wrapper **没有** status 3 分支：`pd_handoff` 只认 `0x40000000`，`pd_check_bail` 认负数，`pd_ok` 认 0，status 3 会落 `pd_halt` 返回 -2（`lift_gen_emit.cpp:10970-11053`）。⇒ 在本批**不能**“顺手改成 3”，否则 wrapper 会把 SEH 误当停机。翻成 HANDOFF 后宿主循环在块边界检查 `seh_.busy()`（`aot_run.cpp:985-987`）并 `pumpSeh`；RaiseException 的 `beginRaise` 会置 `pending_dispatch_` 并（成功时）压 level /（失败时）置 `pending_stop_`，`busy()` 为真（`seh.cpp:251-300`；`seh.h:119`）。⇒ **SEH 语义不被壳破坏**，但“调用点立即泵”的终态要求仍未达成（会被当成一次 HANDOFF 回宿主后再泵；这是 S1 已登记临时偏离）。这点必须在设计里与“壳四档形态”一起说清：当前正确性依赖“status 3 一定伴随 seh_.busy()”，若将来出现 status 3 而 busy 假，会因 `kSehDispatchEa` 不在派发表而**响亮 decode-error**（不是静默）。
5. **注释**：`lift_iat.h:155-158` / `242-249` 过时；`lift_gen_emit.cpp` 的 C2 注释过时。`kTakeControlImports` 头注可补“WndProc 族正常路已同步化”。

---

## 6. C2 正确性（问题 6）

- **判据**：`Mem` 分支必须写成 `absoluteSlotEa(op,&slot) && structure_.import_slots.count(slot)!=0`（design 的写法）。**不能**换成 `shim_shell_slots.count(slot)`：未迁 IAT 槽若被丢进动态 HANDOFF 会绕过壳的栈清理/esp 断言与 S5 响亮 fail（`lift_gen_emit.cpp:5817-5850`）。
- **未迁 IAT 槽**：`absoluteSlotEa` 真且 `import_slots` 真 ⇒ `statically_resolved=true` ⇒ 不进动态分支；前面壳/thunk/reg/D→D 分支均不命中 ⇒ 末尾 `fail("...S5: call site... matches no migrated shape")`（`:5849-5850`）。未迁槽仍是生成期响亮 fail。✓
- **非 IAT 绝对 call**：`absoluteSlotEa` 真但 `import_slots` 假 ⇒ 动态分支；检查 `dispatchable(ret)`（`:5755-5758, 5820-5824`），`readValue(op)` 在 `pushValue` 之前（`:5832-5838`），`emitProtoHandoff(dyn_target, Dyn)`。4 个站点 0x4B9A2E/6D/E1/F60 的返回地址 0x4B9A34/73/E7/66 在本分量本地块（已核 `.lst`：0x4B9A22 起是 jpt_4B9869 case 278，不是独立 root 0x4B99B7 的 case 275 块）；若 `dispatchable(ret)` 不成立会生成期 fail（响亮），不会静默。**仍需构建确认**。
- **`import_slots` 填充时点**：`lift_gen.cpp:4844-4847` 在 `analyzeStructure`（`:4808-4811`）之后、`shim_shell_slots`（`:4884-4891`）与发射之前，无条件按 PE imports 填；`FnEmit` 读表时已完整。✓
- **目标为 GetProcAddress/全局指针**：`[0x55E1D0]`/`[0x55E1CC]` 由 0x4B9AC1/0x4B9F3C 的 GetProcAddress 写入，调用前有 `test/jz`；`[0x55E1B8]` 由 0x4BA94C 的 `sub_48E630` 返回值写入（设计/旧复审已核）。运行期目标若是 shim 桩 EA，宿主派发按 shim 处理；若是 guest 代码必须在派发表，否则宿主响亮停。若目标不可派发/为 0，按设计响亮停，不是放宽。design 的 `<待核>` 合理。
- **影响别的根**：当前闭包根只有 `0x4B92F0` 与 `_WinMain@16` 含非 IAT 绝对 call；两者当前都因别的理由 skip（DestroyWindow / fs:gs）⇒ C2 单独不改当前读数（期望；需 ON gen 日志确认）。其余 7 个站点所在函数不在 closure（已核）。
- **其它 `absoluteSlotEa` 消费者**：U 体 `emitCall` 本来就是 `absoluteSlotEa && import_slots`（`lift_gen_emit.cpp:6089-6091`）；C2 只是让 D 体对齐，不改 U 体。

---

## 7. 预期读数与 `max-part`（问题 7）

### 7.1 计数推算

- 基线：`specialized=807 skipped=525`（`docs/03-emulator/v13/split8/logs/on-repro-gen.log:1`）；`skip 0x4B92F0` 首因 0x4B967B，`0x4B99B7` 首因 0x4B9A17，`0x4BA310` 首因 0x4BA5CF（同日志 :269-271）。这三个 root 在 `aot/closure.txt:688-690`。
- **Tier A**（C2 + Destroy/Show shim + 2 槽）：预期只解锁 `0x4B92F0` ⇒ 808/524；但若它过了 Destroy/Show 之后仍撞其它 S5/B、D-D canonical 等，则仍是 807 且 skip 原因换行——**必须按实际日志处理**，不能把 808 当判据。`0x4B99B7`/`0x4BA310` 仍因 SendMessageA/CreateWindowExA 跳过。
- **Tier B**：多解锁 `0x4B99B7` ⇒ 若 Tier A 已绿则 809/523；同理 `<待核>`。
- **Tier C**：多解锁 `0x4BA310` ⇒ 若前两层都绿且 0x4BA310 无其它阻挡则 810/522；<待核>。**其它根**可能因新槽连带解锁（槽清单全局；SendMessageA 的 11 个调用点中只有 0x4B99B7 分量是闭包根，但 Destroy/Show/Create/Update 的全局影响仍需日志确认），所以实际可能**多于** 810；“至少”更稳妥。
- Skip 直方图：若 3 个 S5 根消失，S5 call site 91 → 88（Tier A 90、Tier B 89 若各自只解锁 1 个）；其它类别不应自行增加。若出现新类别/新 skip，先查是否是新解锁根的其它静态判据（例如 0x4B92F0 的 4 个非 IAT 站点 `dispatchable(ret)` fail、0x4B99B7/0x4BA310 的其它站点）。
- 壳槽：清单 42；Tier A 44、Tier B 45、Tier C 47。`[shim-shell] slots=` 只在 non-quiet 生成可见；产品生成带 `--quiet`，所以改从 part00 的 `@shim_p0_*`（47 个）或 non-quiet 探针核对（`lift_gen.cpp:4894-4903`；`src/gen/CMakeLists.txt` 的 quiet 注释）。**不要**因为 quiet 日志看不到 `slots=` 就判失败。
- `le_hit_4B92F0` / switch：`@lookup_entry` 对 `eff_proto` 的每个 root 发 `le_hit_<hx>`（`lift_gen_emit.cpp:10345-10360`）；若 0x4B92F0 在 eff_proto，应有 `4952816, label %le_hit_4B92F0`（0x4B92F0 = 4952816）以及 `le_hit_4B92F0` 定义（`ret {0, ptr @g_4B92F0}`）。Tier B/C 再加 0x4B99B7/0x4BA310（Tier A 只有前者；0x4BA310 只有 Tier C 后）。`--proto-dabi-skip-unsupported` 的 probe 会把仍不支持者剔除；若 0x4B92F0 仍 skip，根就不会有 le_hit，ON boot 会在第一次 sync 调用响亮停——不能把它当“测试环境问题”。

### 7.2 `max-part` 与 `--verify-split`（硬要求）

- 基线 ON/split=8 `max-part=20,341,728 B`（`split8/impl.md:7,72-75`；`on-repro-gen.log` 的读数），上界 20,971,520 B，余量 **629,792 B**（约 3.1%）。本轮新增 3 个 D root（各自还可能有 wrapper/thunk/old body 与新增调用点）、5 个 shim 壳定义，同时 LPT 会因组件集合变化重新分桶 ⇒ **不能仅凭余量断言不超**；`629,792 B` 的余量相对一个 1141 行的 D 体/新旧体增量并不宽裕。
- **构建后必须**：ON/split=8 生成后跑 `out/emulator-lift-gen.exe --verify-split out/aot --split 8`，并读 `out/aot/lift_aot.split.txt` 的 `max-bytes`、确认 8 份 `functions>0`、8 份 define 集合一致（现有 split8 判据）。同时 `lift-aot-split-manifest` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook` 要过（design §5.4 已列）。
- 若超 20 MiB：**停**，交父级按 split8 设计裁决；⛔ 不放宽上界、⛔ 不改 SPLIT=8（用户口径）。不要把“808/810 没超”当预测；只有实测。

---

## 8. 测试 / 守卫（问题 8）

### 8.1 现有测试在 OFF 下的预期

| 用例 | 预期 | 依据 |
|---|---|---|
| `user32-window` | 绿（且是 OFF fallback 守卫） | 链接 runtime 的弱 `lift_call_guest_sync_present()==0`（`src/aot/lift_sync_stub.cpp:40`）；新 helper 应先 `guestSyncAvailable()` 返回 false ⇒ 走旧 `startWndProc`；夹具的 `call()` 仍用 `GuestCallStack` + `resumeCallback` 收口（`tests/user32_window.cpp:106-122`）。若误删 fallback/无条件 sync，它会红；但它**抓不到**“先 sentinel 再 available”的顺序错（夹具没 bind 桩页，`guestSyncSentinel` 可能返回 0 后仍落旧路），这是 code-review 项。|
| `sync-call` | 绿 | 本 TU 强定义接缝（`tests/sync_call.cpp:63-84,341-342`）；现有用例只考 `callGuestSync` 协议/帧/文案，不经过 user32 shim；新增行为用例若按 §8.2 写也不会改变现有 case。|
| `seh-boundary` | 绿，无需改 | 只测 `GuestCallStack` 的 push/pop/边界/resume 同步帧拒绝；本批不改 `guest_call`。status 3 嵌套的 §1.3-3 是已有实现的缺口，若本轮不修，不应假装由该测试覆盖。|
| `lift-shim-outcome` | 绿，无需改 | 只测 `invokePrepared` 四档/cleanup，且依赖 `take_control` 生产者（EnumSystemLocalesA）；本轮不迁移它、不改 `shims.cpp`。|
| `lift-s7-iat` | 绿，无需改 | `kTakeControlImports`/`IatModel` 公式不动，`modelled=false` 语义保留；槽新增不读 `modelled`。|
| `dabi-jmp-handoff` | 绿（若扩形态锁则按扩后） | C2 只改 `emitProtoCall` 的 Mem 判据，不改间接 jmp 动态 HANDOFF；非必需。|

**结论**：现有 OFF 用例无须因迁移改期望值；若实现 PR 改了 `tests/user32_window.cpp` 期望值，应视为可疑。

### 8.2 建议新增的最小行为守卫（可以红）

- **位置**：扩 `tests/sync_call.cpp`（复用其强接缝；不改 CTest 名/锚点；pure 档不变）。也可以考虑扩 `lift-shim-outcome`，但需要在那个 TU 同样强定义接缝并处理其现有 EnumSystemLocalesA 用例；扩 sync_call 更省。
- **fixture 形状**：需要注册 user32 shim（`registerUser32WindowShims`）、创建一个带非零 `proc` 的 `HostWindow`（直接 `Bare::windows_` 或通过 RegisterClassExA/CreateWindowExA，注意需要 guest 内存放 class/name 或直接建窗口）；`initGuestCalls()`；`shims.bind`/`guestSyncSentinel` 就绪（setupSync 已有）。用 `invokeByIdOutcome(cpu, id)` 或铺调用帧后调用，以便断言 `ShimOutcome.currentKind/next/cleanup`。
- **fake seam 的硬坑**：
  1. `callGuestSync` 的 status 0 契约是“ESP=入口值”（`lift_abi.h:594`）。现有 `arm()` 固定 `s_reply.regs[4]=stack_top-4`（`tests/sync_call.cpp:130-140`），而经 `Bare::invoke`/手动铺帧时 shim 入口 ESP 是 `stack_top-8-4*n` 或调用点值。测试必须把 `regs[4]` 设为**该次** shim-entry ESP（最简单：fake 里对 status 0 回 `out.r[4] = h.state.r.r[4]`，即 canonical 入口 ESP），否则 `invokePrepared` 的 esp 弹参计算会把栈指到错处、断言/后续调用全错。
  2. status 1 → Stop 的测试必须让 fake 把 `host->cpu->running=false`（并写 stop 原因可选）；否则 shim 的 `take_control=false` 会被 `invokePrepared` 判成 Normal（`shims.cpp:775-782`），测出的不是 Stop。
  3. `callGuestSync` 的 status 3 会 retain 帧；如果测 producer Seh，必须断言 `guest_calls_.hasRetainedSehFrame()` 并最后 `popRetainedSehFrame`（或每个 case 用新 fixture），否则会污染后续；另外 status 3 的 fake 不需要 `running=false`（Seh 不是停机）。
- **断言形状（至少）**：
  - DestroyWindow Normal：窗口从 `windows_.find` 消失、`oc.kind==Normal`、`call.result/eax==1`、`esp = entry + 4 + 4(argc=1)`、`eip=ret_ea`；Stop：窗口仍在、`oc.kind==Stop`、`cpu.eax==0`、`eip=ret_ea`、`esp=entry+4+4`（按 S4a 弹参）、`running==false`；Seh/Redirect/Bail：不 destroy、`take_control` 上行、next/eip 按 §0 表。
  - ShowWindow Normal：`visible` 在回调前已改为 `cmd!=0`；即使 fake 回 `r.eax=0x1234`，结果仍是 `old?1:0`（测试 old=false→0、old=true→1），且 fake 捕获的 args 为 `{hwnd, WM_SIZE, 0, lparam}`；Stop/Seh 不写结果（call.result=0）。
  - CreateWindowExA Normal：fake 回 `0xFFFFFFFF` ⇒ 窗口销毁且结果 0；回任意其它值（如 0/1/0x1234）⇒ 结果仍为 hwnd 且窗口仍在；Stop 不 destroy。
  - UpdateWindow Normal：dirty 窗口回调后 validateAll（无效区清零/dirty false）；!dirty 与 proc==0 的短路不调用 fake（可用 `s_calls==0` 断言）；Stop 不 validate。
  - SendMessageA Normal：结果等于 fake 回调 EAX；proc==0 走 defWindowProcHost（不调 fake）。
  - 上述断言是状态/值断言，不是计数/当前清单断言，不违反 §10/§16。
- **能红吗**：若把 Normal 的 `call.result` 映射写错（如 ShowWindow 用回调 EAX、CreateWindowExA 返回 1）、把宿主续延放到公共分支（Stop 也 destroy/validate）、或把 `take_control` 写回 true（`invokeByIdOutcome` 变 Redirect 而非 Normal）⇒ 断言当场红；足以覆盖新 sync 分支，而 `user32-window` 的 OFF 旧路抓不到这些。⇒ 三问（可见错/会静默/删掉会静默过）成立，值得加；不新增 mutation 条目（不是常量守卫；design 结论正确）。
- **`user32-window` 用例变化**：OFF 下 CreateWindowExA/ShowWindow/SendMessageA 继续走旧路，现有期望（`tests/user32_window.cpp:262-276` 等）不变；DestroyWindow/UpdateWindow **没有**现有独立用例（`rg` 无匹配），需要新守卫或接受覆盖缺口。不需要改 `seh-boundary`/`lift-shim-outcome`；`lift-s7-iat` 不动。是否加 mutation：默认**不加**；若父级坚持形状锁，只扩 `tools/test/dabi-jmp-handoff.test.mjs`（不要新建文件/不要 mutation），且它只是 L3 形状锁不是行为证明。

---

## 9. SAVE10 / boot-240 / OFF 还原（问题 9）

1. **ON 配置/构建**：design §5.1 的 `-DLIFT_AOT_PROTO_DABI=` 空 + `_FILE=.../aot/closure.txt` + `_SKIP=ON` + `_SPLIT=8` 正确；`--proto-dabi-file` 接受 `#` 行内注释（`lift_gen.cpp:4326-4372`），所以 closure.txt（含 `# why`）可直接用（`rg -c '^0x' = 1332` 同根集）。构建只 target（`emulator-lift-aot-generated` → `amayui-cli`），不加 `-j1`、不全量 test target；切 ON 前清 split 旧生成物（design §5.1；若 `lift_table.inc`/`unsupported.txt` 等也是生成物，确保生成 target 会重写，别留旧表）。
2. **boot-240（ON/split=8）**：关键指纹仍应不变（`exit 0`、`stop @ eip=00498AE4`、`frames=240`、arena `108595152/108595152/21`、`table misses=0`、`shim-shell-esp-bad=0`）。**新增**：由于 CreateWindowExA/ShowWindow/UpdateWindow（Tier C）的真路由会进入 WndProc 同步，`sync-call` / `sync-call-ok` 应 **>0**（不能再用旧的 0/0/0；design 已说）；`sync-call-stop` 期望 0，但注意它计的是**非 0 上行（Stop/SEH/HANDOFF/BAIL）**（`run_app.cpp:2413-2414`；`lift_abi.cpp:1690`），所以如果该路由合法出现 SEH/HANDOFF，也会非 0——先看 `[sync-call] ⛔` 与 stop 行，不要直接把非 0 当回归。第一次同步调用若 0x4B92F0 仍 skip，会打 `[sync-call] ⛔ ... EA 004B92F0 不是可派发的入口`（`lift_abi.cpp:1534-1536`）；这是判据，不是“环境问题”。
3. **SAVE10**：路由命令从 `apps/emulator-lift` 下用 `scripts/plugins/routes/scenario-save10-field.ts`（该文件在 `apps/emulator-lift/scripts/...`，design 的相对路径在 `Set-Location "$root\apps\emulator-lift"` 后成立）；`saves/SAVE10.DAT` 在 dev/main 均存在（只读检查 True），仍需私有 `--appdata`（AGENTS §14.5）。期望：无 `[sync-call] ⛔ ... EA 004B92F0`、`sync-call-stop=0`、插件走 `scenario-save10: survived`/`plugin-exit`、既有 stop/arena 指纹不变（SAVE10 只作指纹不作 A/B，末尾有 8 s delay）。若仍有 `skip 0x4B92F0`（无 le_hit）或 C2 动态目标不可派发，按设计定位，不要放宽 C2/回退。
4. **SEH/pump 验证**：boot-240/SAVE10 若未走 WndProc raise，只能证明“没有新 SEH 现场”；`pumpSeh` 边界由 `seh-boundary` 与既有 S4b 用例覆盖；嵌套 sync/SEH 的 §1.3-3 应进 `<待核>` 并补具名夹具/路由（现有 `seh-boundary` 不覆盖多 sync 帧 retain）。
5. **收尾 OFF/split=8**：按 design §5.7 清 split 旧产物、configure OFF（`_DABI`、`_FILE` 空、`_SKIP=OFF`、`_SPLIT=8`）、只构建 `amayui-cli`（其依赖会重生成 aot）。**额外核对**：cache 四格 + `out/aot` 为 OFF 形状（`le_hit_*` 无/`specialized=0` 或 OFF 生成物指纹），且 OFF 的 `guestSyncAvailable()` 由弱 stub 返回 0（`lift_sync_stub.cpp:40`），off boot/测试无 `[sync-call]`。⛔ 不动 `out-user/`。

---

## 10. 停的判据（问题 10）

**未发现“必停”的硬反证**（Normal 逐项可复刻、C2 判据正确、壳四档与 `%ShimOut` esp 成立、`Unavailable` 不产生可工作的静默旧路、OFF 形状可保持、`max-part` 只待实测）。以下任一出现 ⇒ **停 + 最小修法**：

1. 实现把 C2 写成 `shim_shell_slots.count(slot)`，或改坏 `import_slots` 时点/判据 ⇒ 停；改回 `absoluteSlotEa && import_slots.count(slot)`。未迁 IAT 槽必须继续 S5 fail。
2. 任一 producer 的 shim 先于其槽（或反之）落成独立可运行提交，导致 ON 下首次回调 `@lift_proto_sync_not_dabi` / 壳站点 Redirect / D 体内 resume 到不可派发 EA ⇒ 停；把 shim+槽（+C2；Tier C 还要 Tier A）合并成原子提交重做。
3. 需求要求 WndProc 内 SEH “处理后正常返回”保持旧 resume 行为 ⇒ 停；当前 sync 路径的 C++ 帧在 status 3 已返回（`aot_run.cpp:252-253`），嵌套 sync 的 retain 只标顶帧（`guest_call.cpp:224-239`）；需先设计 sync-SEH 深度语义/修复 retain，不能只靠壳翻 HANDOFF。
4. `--verify-split` 报 `max-part > 20,971,520` 或 8 份有 `functions==0` ⇒ 停，父级按 split8 设计裁决；不得放宽上限/改 SPLIT。`le_hit_4B92F0` 仍缺且 skip 仍在 ⇒ 停并定位其余静态阻挡（不是放宽 C2/槽）。
5. OFF 构建/测试行为变化（`guestSyncAvailable()` 为假却走到 sync、`user32-window` 失败、OFF aot 出现 `le_hit`/sync 产物）⇒ 停；先修 `available` 顺序与 fallback。
6. 实测发现 post-sentinel `Unavailable` 真落到一套可工作的旧 resume（尤其 WndProc 已在壳清单时以 Redirect 穿出）⇒ 停；按 §3 在 helper 中把它升级为响亮停/修前置条件，不允许静默回退。
7. 目标根 skip 消除后出现新的 S5/B、D-D canonical、`dispatchable(ret)` fail 或运行期新停点（含 `0x55E1B8` 目标）⇒ 停并先查清根因；不能把 808/810 当成功、也不能用改指纹/放宽判据过关。
8. 4 个非 IAT 站点任一 `dispatchable(ret)` 失败 ⇒ 生成期 fail（设计上响亮）；停增补对应静态面（不要把 ret 硬编码/放宽）。
9. SAVE10/boot-240 出现 `[sync-call] ⛔` 点名 004B92F0 且对应根确实已 le_hit ⇒ 查入口/槽/C2，不得回退为“环境问题”。

---

## 附录 A：本轮只读核对（命令/读数摘要）

```text
git -C E:\Projects\amayui-re rev-parse --short HEAD      → 105d6f5c
git -C E:\Projects\amayui-re status --short               → 空
git -C E:\Projects\amayui-re-dev rev-parse --short HEAD    → 105d6f5c
git -C E:\Projects\amayui-re-dev status --short            → 空
dev out/CMakeCache.txt: LIFT_AOT_PROTO_DABI= / _FILE= / _SKIP=OFF / _SPLIT=8
dev out/aot/lift_aot.split.txt tail: split=8 functions=8331 bytes=139166331 max-bytes=19279084（OFF 形状；不是 ON 读数）
docs/03-emulator/v13/split8/logs/on-repro-gen.log:1  → specialized=807 skipped=525 of 1332
同日志 :269-271 skip 0x4B92F0/0x4B99B7/0x4BA310 首因
aot/closure.txt:688-690 三个 root
rg "call ds:" .lst → 13 站点；函数根检查仅 0x4B92F0（4）/0x4BA890（2）为 closure root
SendMessageA 12 个调用点 → 仅 0x4B99B7 分量（site 0x4B9A17）是 closure root 分量；函数 0x4B92F0 其他调用点所在函数非 root
.lst 0x4B99B7 = jpt_4B9869 case 275 独立 root；0x4B9A22 起是 case 278 本地块（0x4B92F0 分量）
未构建、未跑 ctest/game、未改 dev/main、未 kill 进程
```

> 本文件所有 `<待核>` 都必须由实际 ON 构建/运行确认；本文不把估算写成结论。最大风险 = WndProc 内 SEH/嵌套同步语义差（§1.3-3、§0-2）与 split8 20 MiB 余量（§7.2）。
