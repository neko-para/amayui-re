# REQ-01M9V0ENYTWBNYF4HTQW875CNJ · sync-SEH / 嵌套 sync 帧保留 · 设计复审

> 状态（2026-12-16 入库）：本复审针对 `design.md`；结论 GO-with-fixes，M1–M4 见正文。其后用户已落字批准显式差异，实现已提交为 `62aa5dcc`（见 `impl.md` / `change-review.md`）。

> 角色：只读复审子代理（非作者/实现者）。未改产品代码 / 文档 / 需求，未构建、未跑测试、未提交。
> 核对基线：两棵树 `git rev-parse --short HEAD` = `141f1382`，`git status --porcelain` 均空（本次复核确认）。
> 输入：需求 `data/requirements/01M9V0ENYTWBNYF4HTQW875CNJ.md`、设计 `.tmp/v13-seh/design.md`、上下文文档与当前代码（下文逐条给行）。

## 结论

**GO-with-fixes（方向正确；必须补测试覆盖/修正测试计划里的两处事实错误，且显式差异必须由父级/用户落字裁决后才能实现）。**

理由（简短）：

1. **技术方向成立**。当前代码确实把“SEH 状态机收口（`seh_.busy()==false`）”与“sync 回调的 guest 控制终点（回哨兵）”混成同一事件：`aot_run.cpp:246-261` 在 `busy()` 变 false 时 pop；而 `Seh::step` 的 `ContinueExecution` 分支在 `seh.cpp:544-551` 就 `pop_back` 层并返回 Transfer，`busy()` 随即为 false（`seh.h:119`），guest 回调却还可能继续执行 / 再抛 SEH。保留到哨兵被真正派发（或 run reset）是对的。
2. **只 retain 栈顶是真缺口**：`retainSyncFrameForSeh()` 只标 `frames_.back()`（`guest_call.cpp:224-240`）；嵌套时内层先 status 3、外层再 status 3，外层再次标到内层（`lift_abi.cpp:1647-1660` 每次只传 `frames_.back()`）。收口只弹一次内层，外层永久留在表里且 `seh_retained=false`（`guest_call.cpp:242-266`）。按深度 retain 整链是正确修法。
3. **哨兵 handler 当前无条件 generic**：`shimGuestSyncReturn`（`lift_abi.cpp:1479-1487`）不看任何帧，也没有任何测试派发过它（`rg __guest_sync_return|guestSyncSentinel tests/` 只命中 setup 取号）。按“保留帧 + 槽值 + 入口 ESP”分类、给命名停因，确实修掉“SEH 已处理却报 callee 没 ret / 栈被动过”的误报。
4. **“显式差异”在当前协议下不可回避**：`callGuestSync` 在 status 3 已把返回交给 producer shim（`lift_abi.cpp:1696-1702`），producer 的 C++ 续延已返回（`user32_window.cpp:199-204`、`gdi32_font.cpp:660-665`）；而 `@lift_call_guest_sync` 的调用已结束，D 体调用点的 SSA/宿主帧也不在。要恢复旧 resume 口径必须做“调用点同步 SEH 泵（⑤-3 类）”或“延迟续延协议”，都不是最小改动。**但这是设计内推论，不是用户已裁决**：`01M9R2K7WSF01NZ7FY34ZSXH1B.md:49-53` 只记了 ⑤-1，未记 sentinel-return。
5. **pure 范围不足以守到最关键的接线**（本次不通过的唯一“硬”问题）：设计把 `pumpSyntheticEas` 的“不再在 `busy()==false` 时 pop + pending/resolved 接线”列为改动点（design.md:195-200），但测试方案全部是**直接手调 `noteSyncSehPending/Resolved`**（design.md:285/305-306），没有任何测试调用 `pumpSyntheticEas`。因此 design.md:281-282 的“把 `pumpSyntheticEas` 的自动 pop 改回来必须导致期望失败”**按该测试方案不成立**。这不是“再加一条 CTest / ON 路线”的问题，可以只给纯函数接缝；但必须补，或由父级明确书面接受该接线只有 code review。见 §3。

---

## 已核事实（当前代码，file:line）

### A. status 3 / 帧 / 宿主续延

- status 3 映射：`callGuestSync` 先写回 9 槽（含 ESP），再返回 `kind=Seh, next=kSehDispatchEa`（`src/aot/lift_abi.cpp:1679-1702`）；status 3 时只调 `retainSyncFrameForSeh()`、不 pop（`:1647-1660`）；其它 status 当场 `popSyncFrame()`（`:1661-1677`）。`GuestSyncResult`/`@lift_call_guest_sync` 6 参签名未变（`.h:597`、`.cpp:1595`）。
- 帧登记：`pushSyncFrame` 只存 `boundary_esp`、把 `saved_esp` 也写成边界槽（`src/core/guest_call.cpp:162-192`，`:179`）；`Frame` 只有 `sync / seh_retained / frame_esp / frame_value`（`guest_call.h:98-124`）。`saved_esp` 的所有读者都在 `resume()`（`guest_call.cpp:105,112,149`），且 `resume()` 先拒 sync 帧（`:75-81`）⇒ 改 sync 帧 `saved_esp` 语义不影响旧帧。
- producer C++ 帧在 status 3 之后已经返回：WndProc 的 Seh 分支只设 `take_control=true; eip=kSehDispatchEa`（`src/win32-shim/user32_window.cpp:199-204`）；font 的 Seh 分支同形（`gdi32_font.cpp:660-665`）。`callGuestSync` 的调用者只有这两处（`user32_window.cpp:169`、`gdi32_font.cpp:642`）。
- 正常 sync 返回时哨兵不被派发：IR 侧在 `cs_cont_body` 识别 `kSehDispatchEa` 并原样上行 status 3（`src/gen/lift_gen_emit.cpp:10591-10598,10645-10658`）；status 0 是 thunk 真 `ret` 弹出哨兵的事实（同文件 `:10430-10445`）。
- 哨兵 handler：`shimGuestSyncReturn`（`lift_abi.cpp:1479-1487`）无条件 `running=false; stop_kind=Trap; stop_why="…callee 没有 ret 回哨兵 / guest 栈被动过"`，不看帧、不 pop；哨兵由 `guestSyncSentinel` 经 `addRuntime("lift","__guest_sync_return",Stdcall,0,&shimGuestSyncReturn)` 发号（`:1508-1523`）。`call.def->stub_ea` 在 `invokePrepared` 里可用（`shims.cpp:649`、`shims.h:74,139-154`）。

### B. `pumpSeh` / `pumpSyntheticEas` / `Seh` 状态机

- `pumpSyntheticEas` 只在 `eip==kContinuationEa || seh_.busy()` 时进入（`aot_run.cpp:985-987`）。
- 当前 pop 时机：`if (seh_.busy()) { p = pumpSeh(r); if (!seh_.busy() && calls_.hasRetainedSehFrame()) calls_.popRetainedSehFrame(); return p; }`（`aot_run.cpp:246-261`）。
- `pumpSeh` 的边界只在 `eip==kSehDispatchEa` 时重算：先 `seh_guest_boundary_=0`，若 `calls_.active()` 用 `sehBoundaryOf` 取 `innermostBoundary()` 的槽值并三态校验（`aot_run.cpp:271-311`；纯函数 `aot/seh_boundary.cpp:19-40`）。跨宿主帧判据：`Transfer` 且 `s.esp >= seh_guest_boundary_` ⇒ UnhandledException Stop（`aot_run.cpp:324-338`）。
- `Seh::busy()` = `!levels_.empty() || !pending_stop_.empty()`（`seh.h:119`）。`ContinueExecution`（可继续、非 NONCONTINUABLE）会 `loadContext` + `levels_.pop_back()` + 返回 Transfer（`seh.cpp:482-551`），所以**返回后 busy 就是 false，而 guest 回调仍在继续**（设计此点属实）。
- 其它 disposition：`NestedException(2)` 记日志后按 ContinueSearch（`:553-557`）；ContinueSearch 走链尾 Stop（`:558-571`）；Unwind 相位 handler 返回值被忽略、由 `finishUnwind` 收口（`:573-579,392-407`）；非连续 + disposition=1 ⇒ `noncontinuable_violation` Stop（`:490-542`）。
- `Seh::reset()` 清 levels/pending_stop/pending_dispatch（`seh.cpp:142-146`）。
- run 起点清状态：`seh_.reset(); calls_.reset();`（`aot_run.cpp:414-415`）。`GuestCallStack::reset()` 只是 `frames_.clear()`（`guest_call.h:87`）⇒ 新增的链 base 等状态必须在这里清（设计未点明）。
- 触发 run reset 之外，`AotWinmmRunner::pumpSeh` 仍扫描 `kContinuationEa`（`aot_winmm.cpp:101-121`）；winmm 主上下文今天没有 sync 帧。另一个独立上下文 `AudioEngine::audio_calls_`（`host/audio.cpp:1534-1535`）在源码里没有 SEH 泵（`rg seh src/host/audio.cpp` 无泵）。

### C. 测试面 / 现有覆盖

- `tests/sync_call.cpp`：`SyncFixture` + 强符号 `lift_call_guest_sync`（`:85-122`）、`setupSync`（`:129-156`）、`arm`（`:161-181`）。status-3 用例只查边界还在并**手调** `popRetainedSehFrame()`（`:186-244`，`:242` 还调 `retainSyncFrameForSeh` 测空栈失败）；WndProc Seh 用例只查到 retain 再手 pop（`:517-544`，`:539-543`）；既有断言未覆盖哨兵 handler 被派发。
- `tests/seh_boundary.cpp`：只测 `pushSyncFrame/popSyncFrame/innermostBoundary/sehBoundaryOf/resume 拒 sync`（`:44-132,135-…,283-…`）；`pushSyncFrame` 调用点 7 处（`:59,113,146,177,238,265,318`）——改签名时必须同步改这些调用点（断言不必改）。
- `tests/seh.cpp`：裸 `Seh` 驱动 `Driver`（`:76-105`，`returnHandler` 手写 handler 返回）、TEB/record/真 bootstrap shim（`:116-145`），**不碰 `GuestCallStack`**。
- `tests/guest_call.cpp`：只测正常 resume；**没有**旧帧 + SEH + resume 的组合夹具。
- 结论性事实：**没有任何夹具组合 `GuestCallStack` 保留 + `Seh` handler disposition + 哨兵派发**（设计的此判断属实）。`shimGuestSyncReturn` 当前 0 测试覆盖。
- `sync-call` 是顶层无条件 `add_test`（`apps/emulator-lift/CMakeLists.txt:688-690`），`seh-boundary` 同（`:396-398`），均 pure。

### D. 需求 / 上下文登记

- 需求明确“或显式裁决差异”“`[sync-call] ⛔` 不误报”“不接受记录已知偏差替代判据”（`data/requirements/01M9V0ENYTWBNYF4HTQW875CNJ.md:11-14,25-27`）。
- 父级已裁决的只是 ⑤-1（延后 pop）：`data/requirements/01M9R2K7WSF01NZ7FY34ZSXH1B.md:49-53`；同文件 `:59-60` 把“嵌套 retain”列为风险。
- `docs/03-emulator/v13/v13-s4b/plan.md:198-207` 明说“逃出后正常 ret 到哨兵是否按异常族响亮停”需一并裁决，且未记用户选了它。设计对此**没有冒充已裁决**（design.md:5,340），正确。
- S4b 已登记偏差：`docs/03-emulator/v13/s4b/impl.md:164-168,181`；`change-review.md:99`；`design-review.md:15,55,64,195`。均与代码一致。
- 设计 §13.3.4：`docs/03-emulator/aot-function-abi-design.md:3695-3762`（哨兵须桩页发号 `:3720-3721`；保留 `GuestCallStack` 帧登记、`pumpSeh` 找最内层登记槽 `:3744-3747`）；§6.1 SEH 泵 `:2287-2334`。设计的引用属实。
- 读数：`docs/03-emulator/v13/u2-font/logs/on-boot240.log:3267` = `SEH 派发(raise=0 handler=0 unhandled=0)`、`:3268` = `sync-call=18 sync-call-ok=18 sync-call-stop=0`；SAVE10 excerpt `:14-15` = raise=0、`sync-call=60/60/0`。⇒ 真实路由未触发本路径；**不能用它们证明修复**（设计诚实）。

### E. 明确假设（不是已核事实；设计也列为待核）

1. “SEH 处理完、回调正常 `ret n` 后，`cpu.esp()` 正好回到 `callGuestSync` 入口 ESP（shim 入口，指向发起 shim 的 ret_ea）”：由 stdcall 栈布局推导（`frame_esp = entry - 4*(argc+1)`，回调 `ret argc*4` 后 ESP=entry），现有夹具没有真执行这一步。若真实 handler/catch 改变栈，`EspMismatch` 会响亮停（这是有意的），但需要实现后至少用一个合成分支或真实路由验证，否则“完全不误报”尚是 `<待核>`。
2. 旧 resume 帧“handler 返回后回 `kContinuationEa` 仍能 resume 续延”：**代码可推导**（resume 在 `guest_call.cpp:70-157`，旧帧槽 `guest_call.cpp:41`，`pumpSeh` 看得见 `aot_run.cpp:275-311`，`pumpSyntheticEas` 首分支会 resume `aot_run.cpp:224-241`），但没有组合夹具；设计把它单列 `<待核>` 是诚实且必要的。
3. 设计假定 `callGuestSync` 入口 ESP = producer shim 的入口 ESP；对当前两个调用点（WndProc/font）代码成立。
4. 设计假定 `noteSyncSehPending/Resolved` 的接线点 `pumpSyntheticEas` 可被 pure 夹具覆盖——**这一条实际不成立**（见下）。

---

## 设计问题 / 必须修 / 建议修

### 必须修（M）

**M1（最重要，测试范围 / 声明错误）：`pumpSyntheticEas` 的接线是本次修复的核心，却不被任何测试触达；design.md:281-282 的回归声称不成立。**
- 事实：测试方案 2/4 都“在测试中模拟调用 `noteSyncSehPending()/Resolved()`”（design.md:285,305-306），测试 1 也直接调这些新方法（:281）。没有任何用例进入 `AotHost::pumpSyntheticEas`，所以：
  - 把 `aot_run.cpp:254-260` 的自动 pop 改回旧行为，测试**不会红**；
  - 漏掉 `noteSyncSehPending()` / `noteSyncSehResolved()` 调用（或条件写错，例如把 `Stop` 也标 resolved），测试**不会红**；
  - 真实路由会出现“已处理却报 pending”或“busy false 就丢边界”的误报/失败，pure 夹具看不见。
- 必须处置（二选一，父级裁决）：
  - **（推荐，仍然 pure、无新 CTest/生成器）**：把 pump 后的“episode 收口/不 pop”决策提成不依赖 `AotHost` 的小纯函数（放 `aot/seh_boundary.{h,cpp}`，像 S4b 提 `sehBoundaryOf` 那样），由 `pumpSyntheticEas` 调用、由 `tests/seh_boundary.cpp`/`sync_call.cpp` 直驱；至少断言“busy 转 false 后不 pop；pending→resolved 迁移；Stop 不标 resolved”。注意：这仍**不能**捕获“调用点被删”本身，但能把语义逻辑变成会红的落点；交付里要诚实写明“调用点两行仍是 code-review 面”。
  - 或由父级明确书面接受“AotHost 接线无任何守卫”（并写进需求 `## 未做` / 交付边界）；那样 design.md:281-282 的句子必须改掉，且不能把该测试称作“证明不在 SEH 收口时 pop”。
- 另：若迟迟不做 M1，`noteSyncSehPending/Resolved` 这两个新 API 与 `seh_resolved` 复杂度的收益只剩“消息里 pending/handled 两档”，反而增加不可测状态。可考虑**去掉 resolved/pending**，让哨兵 handler 只按“匹配的 retained 帧 + ESP”给出统一命名停因（仍满足“不误报”）；这与父级当前“mark pending/resolved”的倾向相反，需要父级选一个并固定。保留两档不是错误，但必须被 M1 的可验证落点覆盖。

**M2（测试计划事实错误）：新用例无法在 HEAD 上“行为红”，且部分断言不能证明它声称的东西。**
- 用例 1/2/4 若直接调用 `noteSyncSehPending/Resolved`、`classifySyncSentinel`、改签名后的 `pushSyncFrame` 等新 API，在 HEAD 上是**编译失败**，不是行为红；design.md:295 的“当前 HEAD 红：消息/深度都失败”只对不使用新 API 的写法成立。
- 用例 1 的“调 `noteSyncSehResolved()` 后 depth 仍为 2（证明不在 SEH 收口时 pop）”是**循环论证**：`noteSyncSehResolved()` 由测试自己调，它本来就不 pop；把 `pumpSyntheticEas` 的自动 pop 改回来也不影响该断言。必须删掉这个因果声称（或按 M1 改为真跑收口逻辑）。
- 要求：每个具名用例至少写一条**用现有 API 就会在 HEAD 行为失败**的断言。可达写法举例：
  - 嵌套链：用 fake seam 让两层 `callGuestSync` 都返回 status 3（现有 `retainSyncFrameForSeh`/`popRetainedSehFrame` 即可）；HEAD 上 pop 一次后 `depth()==1`，新语义要求 `depth()==0`（整链注销）⇒ 真行为红。
  - 哨兵：先令 sync 帧 retained（现有 API），模拟回哨兵并派发哨兵 shim；HEAD 的 `stop_why` 含旧 generic 文案且不 pop（`depth()==1`），新语义要求命名 SEH/续延文案且 `depth()==0` ⇒ 真行为红。
- 新 API 相关断言可以保留作为“新合同”，但验收结论要写成“HEAD 编译红（新 API）+ 既有 API 路径行为红”，不能混写。

**M3（缺失的转移路径 / 用例；至少补一项、其余显式裁决）：**
1. **第二次 SEH episode**：`busy()==false` 后 guest 仍可能再抛 SEH（这正是“不在 busy false pop”的唯一理由）。设计没有用例在第一次收口后再次 raise 并断言 `calls_.active()` / `sehBoundaryOf==Found` / 边界仍是该帧。纯协议层可断言“不 pop 后 `innermostBoundary` 仍给出槽、`sehBoundaryOf==Found`、再 `noteSyncSehPending` 可用”；至少要有这条。
2. **`PostSehPending` 与 `EspMismatch` 两个新分支**（design.md:213-229）没有用例；它们是新分类器的整个区分逻辑。至少补 pending（保留帧、resolved=false）与 `EspMismatch`（saved_esp≠cpu.esp）各一条。
3. **混合旧帧 / sync 帧**：设计选了“retain 范围内遇非 sync 帧 ⇒ false+err 响亮停”（design.md:112,133-134）；没有用例，也没有说明同一条链里“旧帧在 base 之下”合法、“旧帧在 base 之上”非法。建议在 `seh_boundary.cpp` 直测 `retainSyncFramesForSeh` 的拒绝语义与不部分标记。
4. **`reset()` / 链清空**：新增 `seh_chain_base_` 等状态必须在 `GuestCallStack::reset()`（`guest_call.h:87`）清；建议加一条“pop 整链后 base 归零、再次 retain 正常”的用例。设计没写这个实现约束。
5. **`popSyncFrame` 与 retained 链的交叉**：正常 status 0 的帧不应落在 retained 帧之上返回（retained 帧的 C++ 帧已经返回，不可能再走 status 0 的 pop）。建议 `popSyncFrame` 遇 top 为 retained 时响亮失败（否则会静默截断链），并在设计中写明该不变量。这条设计完全没提，属于可实现性风险，不是必红项，但要在实现前定。

**M4（显式差异的落字裁决）**：设计已正确写明“需父级/用户批准、不假设已裁决”（design.md:5,340,354）。建议父级在实现前把一句裁决写进需求单（main 侧）——例如“接受 sync-SEH 后回哨兵按命名 Trap 停、不恢复 producer Normal 续延；旧 resume 口径仅作历史对照”。否则需求“或显式裁决差异”这一支不成立，后面的实现不应开始。**本条是裁决，不是设计缺陷**；若拒绝差异，就应停本单、另立 ⑤-3/延迟续延设计（见 §5）。

### 建议修（S）

- **S1（最小性）**：`seh_resolved` 每帧 bool + `noteSyncSehPending/Resolved` 两个 API + `pumpSyntheticEas` 两处调用，是为“pending vs handled 的文案差异”付的可测性代价。若按 M1 不去守它，可降成一个链级 bool（或干脆去掉，统一“SEH 逃出后回哨兵”命名停）；保留 per-frame 时至少保证“pending 清 resolved、resolve 只对 retained 链”语义写死。
- **S2（接口 / 机械影响）**：`pushSyncFrame` 增 `entry_esp` 会改 `tests/seh_boundary.cpp` 7 处调用点；把 `retainSyncFrameForSeh` 换成按深度版本会改 `tests/sync_call.cpp:242`。这些是调用点机械改动，断言可不动；设计里“现有 sync-call 322 checks 不需改写既有断言”与“旧测试可改调新接口”并不矛盾，但交付时应点名这两个文件的调用点变更。
- **S3（不变量要写进接口合同）**：`retainSyncFramesForSeh(from_depth)` 需明确：(a) `from_depth` 是 push 后的深度（1 起）；(b) 从 `from_depth` 到 top 必须全为 sync，否则 false+err 且**不部分标记**；(c) base = min(已有 base, from_depth)，但 base..top 必须连续且全 sync+retained，否则哨兵处的整链 pop 会截错；(d) `hasRetainedSehFrame()` 在 AotHost 不再使用后若保留，语义是“top 是 retained”还是“存在 retained”要定死（现有测试依赖 top 语义，建议保留 top 语义并在头注写清）。
- **S4（错误文案与归因边界）**：`shimGuestSyncReturn` 的 `classify` 只看 top；当 top 是**非 retained 的 sync 帧**或**旧帧**时回落 generic，这可能仍不是“callee 没 ret”的字面真相。建议文案写成“哨兵被派发（无法归属到已保留的 SEH 帧）”，不要再把 generic 文案断言为“只有无帧时才成立”。这对需求“不误报”是加分项，不是硬阻塞。
- **S5（第二上下文的残余风险）**：设计风险表提到 winmm（design.md:347），但没提 `AudioEngine::audio_calls_`（`host/audio.cpp:1534`，无 SEH 泵）与“feeder 的 guest 若走到 sync producer”的组合。建议加一行 `<待核>`：当前 feeder 无 SEH 泵、winmm 无 sync 调用；两者都不在本单保证内。
- **S6（哨兵派发后状态）**：`PostSehPending` 分支设计不 pop（design.md:224 只对 Resolved/EspMismatch pop）。运行已停（`running=false`），下一轮 run 起点会 `calls_.reset()`，所以不算错；但为了状态确定性，可在所有“匹配 retained 帧”的停因里统一注销整链（并断言 pop 失败不静默），避免“停后被谁读到残留链”。低优先级。
- **S7（耗时/无输入校验）**：`classifySyncSentinel` 的 `api` 出参指向帧里的字符串字面量（producer 都传字面量），设计提醒“pop 前先拼/复制”是对的；`depth` 出参只是诊断。实现时注意 `why` 缓冲线程局部（现有 thread_local 做法），这个设计已点。

---

## 测试计划评估（red / green 真实性、缺项、范围）

### 夹具可行性（结论：可以，现有 seam 够用，不需要 ON/generator）
- `tests/sync_call.cpp` 已有强 `lift_call_guest_sync` fake、`SyncFixture`、`setupUser32`、user32/gdi32 生产者夹具。嵌套场景可在 fake 的第一次调用里再调一次 `callGuestSync`（用 `cpu.esp()` 下移模拟更内层栈），两层都回 status 3——可做。
- 哨兵派发：`setupSync` 已 bind 桩页并 `guestSyncSentinel` 取号（`:136-152`）；测试可 `shims.find("lift","__guest_sync_return")` 取 id，`shims.invokeByIdOutcome(cpu, id)` 直接派发（需把 `cpu.esp` 放到 entry ESP，并在 `[esp]` 写一个 ret_ea）。现有 find/invoke 接口具备（`shims.h` `invokeByIdOutcome`）。
- `Seh` 直驱：`tests/seh.cpp` 的 `Driver`/`prepare`/`makeRecord`/`raiseViaShim`（`:76-145`）可搬进 `sync_call.cpp`（或把组合用例放进 `seh.cpp` 并加 `GuestCallStack` + stub 绑定）。但必须补 `initMainTeb` + `registerBootstrapShims`（`seh.cpp:117-122`）。设计说“用 seh.cpp 的裸 Seh 驱动方式”可行，但漏说了这段 TEB/record 样板与 `Driver` 需要在目标 TU 复制；应写进设计/实现清单。
- **不需要**真实 guest 指令执行 / ON AOT 生成物 / 新 CTest。对协议+消息足够。

### 逐用例 red/green 逐条判断

1. **`sync-seh/nested-retain-chain`**：可行，但按前述（M2）应选“现有 API 即可行为红”的断言。HEAD：两层 status 3 后一次 `popRetainedSehFrame` 只弹内层，`depth==1`（外层 `seh_retained=false`），再 pop 失败 ⇒ 新语义 `depth==0` 失败。✅ 真红。`innermostBoundary/sehBoundaryOf` 断言在 HEAD 与修后都成立，不具判别力（只能当背景）。`retainedSehCount()==2` 需新 accessor（可不加，用整链 pop 的 depth 行为代替）。not pop at `noteSyncSehResolved` 的断言（design.md:281-282）**不成立**，见 M1/M2。
2. **`sync-seh/handler-continue-execution-return-sentinel`**：Seh 状态机部分可做（`Driver.returnHandler(1)`；`busy()` 需可观测——`Seh` 已有 `busy()` 公有）。HEAD 行为红可写：派发哨兵后 `stop_why` 含旧 generic、`depth` 仍 1；修后要求含 SEH/宿主/续延/api 且 `depth==0`。⚠ 但“handler 返回 ContinueExecution”的真实 guest handler 并不执行，`notePending/Resolved` 是测试手调（M1）；且 design.md:285 说“必要时让 fake seam 走真实 RaiseException”——不需要，手动 handler 返回已与 `tests/seh.cpp` 同口径；若坚持走真 shim，只是多一层 `RaiseException` 交接，不增加本需求的证明力。
3. **`sync-seh/sentinel-without-retained-is-generic`**：HEAD/修后都绿，是防“把所有哨兵派发都误标 SEH”的守卫；有价值但**不是红/绿判据**。注意设计说“或只建普通帧”，普通帧（old）下 top 是旧帧，分类 None ⇒ generic，符合预期；建议同时覆盖“有 retained 帧但 ESP 不匹配”应是 EspMismatch，不是 generic（与 case 3 区分）。
4. **`sync-seh/wndproc-seh-return-sentinel`**：可行，复用 `caseWndProcDestroy`（`:438-544`）。HEAD 可写行为红：Seh 分支后窗口仍在（HEAD 也仍在，不判别）、`stop_why` generic、不 pop；修后命名文案 + 整链注销。⚠ 该用例“不是真实 WndProc/ handler 指令执行”，只是 producer 分支 + 协议夹具；设计与要求的“WndProc 内 SEH 处理并正常返回”在字面上仍有距离（见范围判断）。
- **额外必补**：第二次 episode、PostSehPending、EspMismatch、mixed 旧/sync retain 失败、reset 后 base 归零、`popSyncFrame` 遇 retained 的不变量。这些设计没有覆盖（M3）。

### 放在哪个文件
- 纯 `GuestCallStack` 的“按深度 retain / 整链 pop / reset / mixed 帧拒收”放 `tests/seh_boundary.cpp` 最贴（它已测 push/pop/LIFO/边界三态）。
- `Seh` 状态机 + 生产者 + 哨兵 handler 的协议链放 `tests/sync_call.cpp`（它已有 producer 夹具与强 seam）。
- 不要为同一个 Seh `Driver` 造第三份复制；若放 `sync_call.cpp`，直接复制 `seh.cpp:76-145` 的片段并在头注写明来源 TA。若放 `seh.cpp`，需要给 `Bare` 加 `initGuestCalls()` + bind 桩页（一行 setup），也可行。设计二选一即可，但不要把 Seh 夹具也塞进 `seh_boundary.cpp`（该文件声明“不执行 guest 指令”，但 Seh 是 C++ 状态机，仍可做——只是职责会更混）。

### 纯范围能否满足需求 / 是否必须 ON AotHost 路线
- **协议 + 消息（“不误报”）**：pure 夹具足够（在父级批准差异的前提下）；不需要 ON 路线。
- **AotHost 接线（不提前 pop / pending-resolved）**：当前测试方案不够（M1）。最小补齐是**纯函数接缝**，不需要 ON AOT / 生成器 / 新 CTest；若父级不愿加接缝，就只能把这条列为“仅 code review”，并明确写进需求未做/交付边界（但需求说“不接受记录已知偏差替代判据”，需父级明示这一条是例外还是扩大范围）。
- **“指纹不变”**：pure 夹具不能证明。实现后必须按设计最后一节在 ON/split=8 上重跑 boot-240 + SAVE10 读数（当前 raise=0、sync-call-stop=0 是前提），确认 `stop @ 00498AE4`、arena 等既有指纹不变。本次设计不要求现在跑，但验收必须含；否则“指纹不变”就只是推断。
- **“真实 WndProc 内 SEH 处理并正常返回”的端到端路由**：目前不存在（raise=0）。要它就必须合成回调/PE 或游戏内触发（新生成器/ON 工作）。是否强求取决于父级如何解释需求中“路径没有路由验证”：若要求端到端路由，则 pure 范围不够，需新设计；若接受“显式差异 + 协议夹具 + 实现后 ON 指纹读数”，则 pure + 接缝足够。

---

## 风险 / `<待核>` / 需要父级或用户裁决

| 项 | 内容 | 处置 |
|---|---|---|
| **显式差异未裁决** | 旧 resume（OFF/历史）能续延; sync（ON）SEH 后回哨兵必停；`01M9R2K7WSF...:49-53` 只裁了 ⑤-1 | **父级/用户落字**：接受差异（推荐），或停本单改 ⑤-3/延迟续延 |
| **旧 resume 基线未夹具化** | “handler 后回 `kContinuationEa` 仍 resume”仅代码推导，无组合夹具 | 新增旧帧+SEH+resume 基线（可选）或明写基于代码读；不要称“与旧 resume 逐项一致” |
| **AotHost 接线无 pure 落点** | 见 M1；当前测试手调 note，不跑 `pumpSyntheticEas` | 加纯接缝并测（推荐）或父级书面豁免；同步修正 design.md:281-282 的声称 |
| **入口 ESP 假设** | post-SEH 回哨兵时 `cpu.esp()==saved_esp` 仅由栈布局推导；若真实 handler/catch 改栈，`EspMismatch` 会停 | 实现后合成/真实路由验证；写进 `<待核>` |
| **共享哨兵归因** | 所有 sync 共用同一哨兵，只靠 top + 槽值 + ESP 匹配；极端栈巧合可能误归因 | 可接受为残余风险；错误文案避免绝对断言；补 ESP mismatch 用例 |
| **第二上下文** | winmm 仍扫 `kContinuationEa`（`aot_winmm.cpp:101-121`），无 sync 调用；audio feeder `audio_calls_` 无 SEH 泵 | 保持不动，写进风险；将来迁移时同改登记边界 |
| **混合旧帧 / sync 帧** | 设计选“响亮停”，但无夹具；旧帧在 base 之下/之上的语义未写死 | 加 `seh_boundary` 用例；明写只支持纯 sync 链 |
| **非 `kSehDispatchEa` 入口** | `pumpSeh` 只在 `eip==kSehDispatchEa` 重算边界；若新 producer 不写该 eip，会沿用旧 `seh_guest_boundary_` | 明确所有 sync producer 的 Seh 出口契约（当前两处都写）；新 producer review 必查 |
| **指纹 / 真实路由** | 当前 raise=0，改动应在未触达分支；但未实测 | 实现后 ON/split=8 boot-240 + SAVE10 读数；本次未跑（按任务不跑） |
| **要求“新需求锚点”** | 新用例是否作为 `verify:` 锚、差异/未做写哪一行 | main 侧 `requirements --set` 补锚；dev 不改 data |

### 需要父级/用户裁决的点（按优先级）
1. **接受或拒绝“SEH 后回哨兵命名停、无法恢复旧 resume 续延”的显式差异**。证据支持“接受”（当前设计下不可回避，且设计没有伪造 Normal 续延）；拒绝则停本单，另立 ⑤-3/延迟续延。
2. **是否要求 AotHost 接线的可验证落点（M1）**：推荐加纯函数接缝（仍 pure、无新 CTest）；若拒绝，须书面接受无守卫并改正 design.md:281-282。
3. **是否接受纯协议夹具作为需求“具名夹具”**，还是要求 ON 合成路由 / 真实 WndProc-SEH 端到端（后者需新生成器或游戏内触发，超出最小范围）。
4. **pending/resolved 是否保留**（父级倾向保留；若不按 M1 测，建议简化）。
5. **新用例是否设为需求 `verify:` 锚**（主树侧改 data）。

---

## 对“显式差异”的独立评估（回应第 4 问）

- **不可避免性（在“status 3 = 宿主 C++ 帧已返回”的现有协议下）**：成立。`callGuestSync` 返回 `Seh` 时 producer 续延已在 status 3 处离开（`lift_abi.cpp:1696-1702`、`user32_window.cpp:199-204`、`gdi32_font.cpp:660-665`），`@lift_call_guest_sync` 也已返回，D 体调用点的 SSA/宿主帧不存在；仅给 sync 帧补 `ret_ea` 并写回 EIP 会丢掉 Normal 副作用、shim 结果与调用点状态（design.md:250-257 的论证与代码一致）。**我认为“旧 resume 能继续宿主续延”不只是一个可能性，而是旧路径的代码事实**（resume 在 `guest_call.cpp:70-157`，`pumpSeh` 的边界是旧帧槽 `guest_call.cpp:41`，`pumpSyntheticEas` 首分支 resume `aot_run.cpp:224-241`）；只是无组合夹具，故不能写成已实测。
- **更小改动能恢复旧行为吗**：在“保留 status 3 上行、不内联泵”的前提下不能；要恢复必须把 SEH 泵放进 `@lift_call_guest_sync`/`callGuestSync` 的活帧里（⑤-3），或给每个 producer 登记延迟续延（远大于本单）。故“显式差异 + 命名停”是最小诚实行为。
- **是否足以满足需求“或显式裁决差异” + “不误报”**：
  - “不误报”的文件内含义（不再把 SEH 后回哨兵说成 callee 没 ret / 栈被动过）由分类文案满足；但 **当前 pure 测试不能证明 pending/resolved 被正确接线**（M1），所以“不误报”的端到端保证还差一步。
  - “显式裁决差异”目前**未落字**；设计没有冒充已裁决。父级/用户签字后足够；如果只记进文档不签字，不成立。
- **可能高估正确性的点（需要在设计/交付里改口径）**：
  1. design.md:281-282 关于“改回 pop 会让该用例红”的说法（M2）。
  2. design.md:295 若使用新 API，则“HEAD 红”是编译红而非行为红（M2）。
  3. 不要把“保留帧到哨兵”说成“已覆盖真实 WndProc 内 SEH”——它只覆盖协议层（design.md:326-330 已诚实，保持）。
  4. 不要把 `noteSyncSehResolved` 的“已处理”当成“SEH handler 真的跑过”；它只表示“AotHost 观察到 busy 转 false”。（消息/注释可写“SEH 派发收口”，不要写“handler 已执行”。）
  5. `PostSehPending` 文案“SEH 尚未收口”在“SEH 已处理但 resolved 因接线漏掉”时就是误报——这正是 M1 要防的。

---

## 结语 / 给父级的一句话

设计对现状的代码事实核对准确，方向（深度 retain、保留到哨兵、命名停、不改 ABI）正确，且**正确地没有把“显式差异”当作已裁决**；**GO-with-fixes**：先落字裁决显式差异，并修 M1/M2（AotHost 接线可验证落点 + 修正测试计划的错误声称），补 M3 的第二个 episode/pending/mismatch/reset 等用例，再把 M4 的不变量写进接口合同；pure 范围本身足够，无需 ON 生成器/新 CTest，但需实现后另行 ON/split=8 的 boot-240 + SAVE10 指纹验证。
