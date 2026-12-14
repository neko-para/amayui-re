# v13 S4b 变更复审（独立复审；只读 + 临时变异后逐字节还原）

- 日期：2026-12-15（win32）
- 对象：`E:\Projects\amayui-re-dev` 未提交的 4 个文件（HEAD `105d6f5c`）
  - `apps/emulator-lift/src/gen/lift_gen_emit.cpp`（C2）
  - `apps/emulator-lift/src/gen/lift_iat.h`（6 槽入壳 + 注释）
  - `apps/emulator-lift/src/win32-shim/user32_window.cpp`（5 个 producer 同步调用）
  - `apps/emulator-lift/tests/sync_call.cpp`（新 fake seam 用例）
- 性质：非实现者复审。未 commit / 未 push / 未改 `data/**` `docs/**` `corpus/**` / 未碰 `out-user/` / 未 kill 进程 / 未跑全量 test target、全量 ctest、全量 `pnpm test`。只跑具名用例（`sync-call` 及 5 条 OFF 具名 ctest）与 `--verify-split`。
- 基线 `git status --porcelain`：只有上述 4 个 `M`（复审前后一致）。

## 结论

**approve with changes（不 block）**。C2、5 个 WndProc 生产者同步化、6 槽入壳、fake seam 守卫的方向与主体实现逐项核对成立；OFF 路径由弱 stub 保护；ON 生成/指纹读数与日志一致；3 处实测变异全部变红并已还原。剩余 2 条小必须改（1 处注释仍与实现矛盾；Seh/Bail 分支的守卫缺失），均为局部修补，不动主体方案。

## 必须改（逐条）

1. **`apps/emulator-lift/src/gen/lift_iat.h:209` 注释仍与实现矛盾**：该行仍写“本清单不含回调”，但 S4b 已把 6 个回调槽加入同一清单（`:326-346`）。最小修法：改为“这五者不在 `kTakeControlImports`、`fastShimFor=None`…；清单后续 S4b 段的回调槽见下”，并顺手在 `:251` 的“判据同前：非 `kTakeControlImports`（回调生产者）”后注明“这是 C1 批的判据；S4b 段的回调槽见下”。（其余 `lift_iat.h:98-103`、`:157-166`、`:254-256`、`:326-333` 已与实现一致。）
2. **`apps/emulator-lift/tests/sync_call.cpp` 缺 producer helper 的 Seh / Bail 两个分支守卫**：设计复审 §8.2 的“至少”要求 DestroyWindow 覆盖 Seh/Redirect/Bail（`design-review.md:168`）；当前只有 Redirect（`:451-476`），没有 Seh、没有 Bail，未在 `impl.md` 明确写“不做”。最小修法：在 `caseWndProcDestroy()` 补两段（每段用新 `SyncFixture`）：
   - Seh：`beginFake(..., status=3, next=kSehDispatchEa)` ⇒ 断言 `oc.kind==Seh`、`oc.next==kSehDispatchEa`、窗口仍在、`guest_calls_.hasRetainedSehFrame()`（必要时 `popRetainedSehFrame`）；
   - Bail：`status=0x80000003` ⇒ 断言 `oc.kind==Redirect`、`oc.next==3`、窗口仍在、`esp==entry`（take_control 不弹参）。
   若确定不做，须在 `impl.md` 的 `## <待核>`/`## 未做` 明确登记，不能留空白。

## 1. 设计与复审必须改的落实

### 1.1 5 个 producer 的 Normal 等价性（逐项核）

| producer | 同步入口（dev 行号） | 旧续延行为 | 结论 |
|---|---|---|---|
| CreateWindowExA WM_CREATE | `user32_window.cpp:292-301` | 回调前形态/presenter 逻辑（`:274-286`）未挪；Normal 回调 `r.eax==0xFFFFFFFF` ⇒ `destroyWindow(hwnd)` + result 0，否则 result hwnd；回调后不用旧 `win` 指针 | 等价 |
| DestroyWindow WM_DESTROY | `:333-338` | Normal 回调后 `destroyWindow(hwnd)` + result 1；非 Normal 不销毁；无 proc 的直销毁路径不变（`:353-354`） | 等价 |
| ShowWindow WM_SIZE | `:372-376` | `old` 先存、`visible` 回调前写（`:364-365`）；lparam 由回调前 client_w/h 算（`:369-370`）；Normal 结果 = `old?1:0`，忽略回调 EAX | 等价 |
| UpdateWindow WM_PAINT | `:410-417` | `!dirty` / `proc==0` 短路未变（`:400-407`）；只有 Normal 重新 `find(hwnd)` 后 `validateAll` + result 1 | 等价 |
| SendMessageA | `:1059-1061` | Normal result = 回调 EAX；`proc==0` 的 `defWindowProcHost` 路径未变 | 等价 |

- 共用 `wndProcSyncCall`（`:151-214`）的 Normal/Stop/Seh/Redirect/Bail 映射与旧 `dispatchWndProcSync`（S4a）同形：Normal `take_control=false` 且只在此调 `on_normal`；Stop `result=0, take_control=false`；Seh `take_control=true, eip=kSehDispatchEa`；Redirect/Bail `take_control=true, eip=r.next`。
- `DispatchMessageA` 仅注释变化（`:216-222`、`:1010-1013`），`api="DispatchMessageA/WndProc"`、Normal 结果 `r.eax`、旧 `startWndProc` 兜底（`:1014+`）都保留；唯一有意变化是 post-sentinel `Unavailable` 改为响亮停（见 1.2）。
- OFF / 结构不可用：`!guestSyncAvailable()`（`:158`）与 `sentinel==0`（`:161-166`）返回 false；各 producer 随后仍走 `startWndProc` + `finishShim(call,true)`（`:303-318`、`:340-351`、`:378-388`、`:419-430`、`:1062+`）。

### 1.2 复审必须改 1（post-sentinel Unavailable）

`user32_window.cpp:171-187`：取得哨兵后 `callGuestSync` 仍返回 `Unavailable` ⇒ `cpu.running=false`、`stop_kind=HostStopKind::Trap`、`stop_why` 点名 api 并含“Unavailable（运行期前置失败…）⇒ 响亮停”，同时 `call.result=0, take_control=false` 并打 `[sync-call] ⛔ ...`。不是 `shimAbort`，但等价于“命名响亮停”，且不落回旧路。结构缺席仍走旧路（`:158` / `:161-166`）。对应新用例 `sync-call/wndproc-post-sentinel-unavailable-loud`（`sync_call.cpp:778-808`）断言 Stop / Trap / 文案含 Unavailable 与 api / 不销毁窗口。

### 1.3 复审必须改 2/3（登记与非侵入）

- SEH 偏差已登记：`impl.md` §4.1（status 3 后 C++ 帧已返回、`shimGuestSyncReturn` 响亮停、嵌套只 retain 栈顶；不改 `callGuestSync` SEH retain 语义）；ECX/Stop 差异已登记：`impl.md` §4.2（Normal ECX = WndProc 返回值；Stop 档弹参 + `eip=ret_ea`，接受）。
- 未偷偷改 `callGuestSync` / `guest_call` SEM / retain：`git status` 与 `git diff --name-only` 只有约定 4 文件，`src/aot/lift_abi.cpp`、`src/core/guest_call.*` 不在 diff；`sync_call.cpp` 只扩测试。

### 1.4 6 槽与名单

- `shimShellMigrated` 计数 = **48**（脚本数 `if (m == ... && n == ...) return true;` = 48）；新增正好 6 条：`createwindowexa` / `destroywindow` / `showwindow` / `updatewindow` / `sendmessagea` / `dispatchmessagea`（`lift_iat.h:335,337,339,341,343,346`），无其余 `kTakeControlImports` 混入。
- `kTakeControlImports`（`lift_iat.cpp:51` 区域）与 `IatModel::modelled` 公式（`lift_iat.cpp:92`）未改：`git diff -- src/gen/lift_iat.cpp` 为 0 行。
- 注释：`lift_iat.h:98-103`、`:157-166`、`:254-256`、`:326-333` 已更新；残留 `:209` 见必须改 1。

### 1.5 C2

- 判据只改一处：`lift_gen_emit.cpp:5819-5820` = `absoluteSlotEa(op,&slot) && structure_.import_slots.count(slot) != 0`；注释 `:5802-5810` 同步更新；`Reg` 分支与其余静态面未动。
- 未迁 IAT 槽：`absoluteSlotEa` 真且 `import_slots` 真 ⇒ `statically_resolved=true` ⇒ 不进动态 HANDOFF，落末尾 S5 fail；非 IAT 绝对 call（如 `0x55E1B8`）⇒ 动态 HANDOFF。`import_slots` 在 `lift_gen.cpp:4844-4847` 无条件填好，时点先于发射。未改 `kTakeControlImports` / `IatModel` / `shim_shell_slots` 构造。

## 2. 守卫质量

- 三条必要 fake seam 形状已落实（`sync_call.cpp:64-95`）：`s_echo_entry_esp` 时 Normal 回写 `out.r[4]=s_canonical_esp_seen`（本次 shim 入口 ESP）；`s_stop_on_call` 时 fake 置 `cpu.running=false, stop_kind=Trap`；`s_last_callee/argc/args` 捕获真实调用参数。
- 断言为状态/值断言（窗口在/不在、`oc.kind/next/cleanup`、`cpu.eax/eip/esp`、`s_last_args`、`dirty`、`visible`），**没有调用次数/当前清单计数断言**；`s_canonical_esp_seen==0` 只用于“未进 fake seam”的短路检查。
- 新用例覆盖：Destroy Normal/Stop/Redirect；Show Normal old0/old1 + Stop；Create Normal -1/ok + Stop；Update Normal/Stop/!dirty/proc==0；Send Normal；post-sentinel Unavailable 响亮停。无假绿风险点：Stop 用例断言 `oc.kind==Stop` 且 `!cpu.running`，fake 已置 `running=false`；Normal 用例回显入口 ESP，不会因固定 `stack_top-4` 误过。
- 缺口：Seh/Bail（必须改 2）；另外 SendMessageA 的 Stop、Create/Show/Update 的 Redirect/Bail 未覆盖（helper 共用分支，Destroy 的 Redirect + 上述必须改可覆盖主体，可后置）。`if (f.sentinel==0) return;` 这类早退由 `setupSync` 返回 false + `LIFT_CHECK` 兜住，不是静默 skip。

## 3. 实测变异（全部已还原；日志在 `.tmp/v13-s4b/change-review/`）

备份/原文 SHA-256：`user32_window.cpp` = `9E150CA6…F61D`，`lift_gen_emit.cpp` = `17075848…DB16`（`.tmp/v13-s4b/change-review/orig-sha256.txt`）。构建命令均为 `cmake --build out --target lift-sync-call`（默认并行，未 `-j1`），测试命令为 `ctest --test-dir out -R '^sync-call$' --output-on-failure`。

| # | 变异 | 构建/ctest | 红在 | 日志 |
|---|---|---|---|---|
| A | DestroyWindow Normal 去掉 `destroyWindow(hwnd)` 副作用 | build exit 0；ctest exit 8 | `sync-call/wndproc-destroy-normal`，`sync_call.cpp:438: CHECK failed: f.m.windows_.find(hwnd) == nullptr` | `change-review/mut-a.log` |
| B | 取得哨兵后 `Unavailable` 改回 `return false`（旧路） | build exit 0；ctest exit 8 | 最后一例 `wndproc-post-sentinel-unavailable-loud` 触发旧路 `shimAbort`（`[error] [shim] user32!DestroyWindow: 启动 WM_DESTROY 失败：cpu.calls 为空`），进程 abort | `change-review/mut-b.log` |
| C | ShowWindow 的 sync 分支改成 `if (false && wndProcSyncCall(...))` | build exit 0；ctest exit 8 | `wndproc-show-normal-old0` / `-old1` / `-stop`（`sync_call.cpp:509+` 等 12 条失败） | `change-review/mut-c.log` |

- 还原：每次 `Copy-Item` 原文回写；A/B/C 还原后 `user32_window.cpp` SHA-256 与原文一致（`9E150CA6…F61D`）；`git diff --check` exit 0；最终 `git status --porcelain` 仅原 4 文件。
- 还原后重建 `lift-sync-call`（exit 0）并重跑 `sync-call` ⇒ **Passed，exit 0**（`change-review/final-green.log`）。

## 4. 读数可信度（对照 `impl.md` 与日志）

已复核（命令 / 读数）：
- 当前 dev `out/CMakeCache.txt`：`LIFT_AOT_PROTO_DABI=` 空、`_FILE=` 空、`_SKIP=OFF`、`_SPLIT=8`；`out/aot/lift_aot.split.txt` 尾行 `split=8 functions=8331 bytes=139166331 max-bytes=19279084`。
- 我复跑 OFF：`ctest --test-dir out -R '^(sync-call|user32-window|seh-boundary|lift-shim-outcome|lift-s7-iat)$'` ⇒ 5/5 Passed（exit 0）；`out/emulator-lift-gen.exe --verify-split out/aot --split 8` ⇒ `OK (… max-part=19279084 B)`（exit 0）。
- `impl/on-gen.log`：`proto-dabi: specialized=811 skipped=521 of 1332`；skip 行 521；“skip 0x4B92F0 / 0x4B99B7 / 0x4BA310”各 0 次；S5 skip 87；`lift-gen --check … entry=present => PASS`。
- 与基线 `docs/03-emulator/v13/split8/logs/on-repro-gen.log` 比较：基线 525 skip，新 521 skip；unskip 集合 = `4B92F0`、`4B99B7`、`4BA310`、`4EE154`（正好 4 个）；no newly skipped。
- `impl/on-verify-split.log`：`OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=20461026 B)`。
- `impl/pnpm-test.log`：`tests 303 / pass 303 / fail 0`（按约束未复跑全量）。
- `impl/boot240.log` 含：`stop : stopped @ eip=00498AE4 … max-frames`、`frames : 240`、`region : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6665`、`table : … misses=0`、`shim-shell=4890 shim-shell-esp-bad=0 sync-call=2 sync-call-ok=2 sync-call-stop=0`、无 `[sync-call] ⛔`。
- `impl/save10.log` 含：`scenario-save10: survived`、`stop : plugin-exit @ eip=00498AE4`、`sync-call=44 sync-call-ok=44 sync-call-stop=0`、`shim-shell-esp-bad=0`、无 `[sync-call] ⛔`。

只有报告文字 / `<待核>`（当前 out 为 OFF，需重跑 ON 才能确认）：
- `<待核>` `le_hit_4B92F0` 与 `le_hit_4B99B7` / `le_hit_4BA310`、`4952816` 标签：所有 impl 日志里搜不到 `le_hit_4B92F0` / `4952816`，只有 `impl.md` 文字；当前 `out` 是 OFF 形状，不含 ON part00。需 ON 生成后核 `out/aot/lift_aot.part00.ll`。
- `<待核>` boot-240 与 SAVE10 的 **exit 0**：日志只有 stop/指纹行，没有进程退出码记录；报告写 exit 0。
- `<待核>` `[shim-shell] slots=48` 的 runtime/生成期日志读数：静态数 `if (m == ...)` = 48 已核；quiet 生成不打印 `slots=`。

## 5. 残余 / 风险

- sync-SEH 偏差：WndProc 内真正 raise 并处理完再正常返回的路径没有具名路由/夹具；`shimGuestSyncReturn` 响亮停、嵌套只 retain 栈顶；boot-240/SAVE10 的 `SEH 派发(raise=0 handler=0 unhandled=0)` 未触发。此偏差只在 `.tmp/v13-s4b/impl.md` 登记，尚未进需求单 / `docs/`（main 侧收口时补登记）。
- ECX（WndProc 返回时值）与 Stop（弹参 + `eip=ret_ea`）与旧 resume 不同，已作为显式偏差接受；若未来有依赖 caller ECX 或旧 Stop 栈现场的 WndProc 路由，可能行为不同。
- `0x4EE154` 额外解锁未归因（槽清单全局生效；不是 3 个目标根之一）；ON 生成无新增 skip 且 boot/save 指纹未变，但该根没有专门路由证据。
- 剩余 6 个回调生产者（font / DDraw / dshow / mesh / winmm / EnumSystemLocalesA）未迁；`kTakeControlImports` 其余 4 项（EnumSystemLocalesA / RaiseException / RtlUnwind / EnumFontFamiliesExA）仍不入壳。DispatchMessageA 是“只加槽、S4a 已同步”的特例，其 D 体站点带入壳清单；U/D 体路由整体由 ON 生成 + boot/SAVE 覆盖，无专门新路由。
- `max-part` 余量 510,494 B（20,971,520 − 20,461,026，约 2.4%）：后续放开 fs/gs 或更多根可能超上界，必须每次 `--verify-split`，⛔ 不放宽上界 / 不改 split=8。
- OFF 路径：产品 OFF 的 `lift_call_guest_sync_present()` 由弱 stub 返回 0 ⇒ helper 先 `guestSyncAvailable()` 返回 false，落 `startWndProc`；OFF `user32-window` 通过即该 fallback 的证据（`sync-call` 的 OFF 用例是强符号故意走新路径，不是产品 OFF）。
- 其他 WndProc EA：新同步路径要求 proc 是 D-ABI 入口；若运行期出现非 `0x4B92F0` 的 WndProc EA 且不在 D 根集 ⇒ 会按 `@lift_proto_sync_not_dabi` 响亮停（设计上是响亮失败，不是静默）。
- 不会静默坏掉的面已收口：post-sentinel Unavailable 已从旧路改为命名 Trap；结构缺席才有合法旧路 fallback；C2 未迁 IAT 槽落 S5 生成期 fail；6 槽只有明确名单。

## 6. 提交切分建议

1. `fix: tighten D-ABI Mem call static-resolution to import slots (C2)` — 只含 `apps/emulator-lift/src/gen/lift_gen_emit.cpp`。
2. `feat: migrate WndProc callback producers to host->guest sync calls (S4b)` — 一条提交含 `src/win32-shim/user32_window.cpp` + `src/gen/lift_iat.h` + `tests/sync_call.cpp`（5 producer shim + 6 槽 + 守卫；⛔ 不拆 shim 与槽）。
   建议先做上述 2 条必须改后提交；需求单 / docs 的 SEH/ECX 偏差登记与锚点在 main 侧收口时补（dev 不改 `data/**`/`docs/**`）。
