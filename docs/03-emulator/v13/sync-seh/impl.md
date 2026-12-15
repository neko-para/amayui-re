# REQ-01M9V0ENYTWBNYF4HTQW875CNJ · sync 回调内 SEH / 嵌套 sync 帧保留 · 实现报告

> 入库说明（2026-12-16）：本文件是 `.tmp/v13-seh/impl/report.md` 的入库副本；关键日志在 `logs/impl/`（`on-save10-excerpt.txt` 为摘录，完整日志约 8.6 MB 未入库）。实现已提交为 `62aa5dcc`。

- 日期：2026-12-16（win32）
- 起点：main / dev 均 clean at `29dfc2bf`；dev `out` = OFF / split=8
- 写入范围：dev 代码 + 测试；日志/私有 appdata/报告只写 `E:\Projects\amayui-re\.tmp\v13-seh\impl\`
- 未 commit / merge / reset / rebase；未改 `data/requirements/**`、`docs/**`、`AGENTS.md`、`CTX.md`、`corpus/**`、`saves/**`
- 用户裁决（M4，已记录在需求单）：接受方案 A 的显式差异 —— SEH 处理后回 sync 哨兵时命名响亮停，不恢复旧 resume 续延、不补执行 producer Normal 副作用；若后续实证发现正常控制流依赖 SEH 后继续，停下重审。
- 收尾 dev `out`：**OFF / split=8**（cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`）
- 并行构建限制：中途收到父级通知后，**后续所有 cmake/ninja 构建都使用 `--parallel 4` 或 `CMAKE_BUILD_PARALLEL_LEVEL=4`**；通知之前的红相构建曾用默认并发。未杀任何无关/用户进程。

## 0. 结论

- 实现方案 A + 结构化修复：`GuestCallStack` 按 depth 保留整条 sync 链、链保留到哨兵被派发 / run reset、pending/resolved 跟踪、哨兵按最内层保留帧 + 哨兵槽 + 入口 ESP 分类、整链原子注销、reset 清链、`popSyncFrame` 拒弹 retained 顶帧；混合旧/sync 帧保留范围拒绝且不部分标记。
- `AotHost::pumpSyntheticEas` 不再在 `seh_.busy()` 转 false 时 pop；pending/resolved/no-pop 决策提成纯函数 `aot::sehPumpStartsEpisode` / `aot::sehPumpSettlement`（`aot/seh_boundary.{h,cpp}`，M1）。
- `shimGuestSyncReturn` 对 `PostSehResolved` / `PostSehPending` / `EspMismatch` 给出命名 Trap；只有无匹配保留帧时仍用原 generic 文案；有匹配保留帧时整链注销；不重建 Normal 返回。
- guest 可见 ABI 未变：`@lift_call_guest_sync` 签名、`%GuestOut`、`GuestSyncKind`、`kTakeControlImports`、`shimShellMigrated`、roots/closure/selection、FPU/XMM/ECX 语义均未改；`GuestCallStack` / `pumpSeh` / `sehBoundaryOf` 均保留。`lift_gen_emit.cpp` 只更新了一处契约注释，生成读数（`specialized=1003 skipped=329 of 1332`）与 U2 一致。
- 无 blocker。ON boot-240 / SAVE10 指纹与基线一致，`raise=0`，未触达本路径；OFF 恢复后具名测试全绿。

## 1. 文件变更与 git 状态

`git -C E:\Projects\amayui-re-dev status --porcelain`：

```
 M apps/emulator-lift/src/aot/aot_run.cpp
 M apps/emulator-lift/src/aot/lift_abi.cpp
 M apps/emulator-lift/src/aot/lift_abi.h
 M apps/emulator-lift/src/aot/seh_boundary.cpp
 M apps/emulator-lift/src/aot/seh_boundary.h
 M apps/emulator-lift/src/core/guest_call.cpp
 M apps/emulator-lift/src/core/guest_call.h
 M apps/emulator-lift/src/gen/lift_gen_emit.cpp
 M apps/emulator-lift/tests/seh_boundary.cpp
 M apps/emulator-lift/tests/sync_call.cpp
```

`git -C E:\Projects\amayui-re status --porcelain`：空（只写 gitignored 的 `.tmp/v13-seh/impl/`）。

变更明细：

- `src/core/guest_call.{h,cpp}`：
  - `Frame` 增加 `seh_resolved`；sync 帧 `saved_esp` 改为 `callGuestSync` 入口 ESP（`entry_esp`），与边界槽 `frame_esp` 分离；旧帧语义不变。
  - `pushSyncFrame(cpu, api, boundary_esp, entry_esp, slot_value, err)`（新增 `entry_esp`）。
  - `retainSyncFramesForSeh(from_depth, err)` 取代只标栈顶的 `retainSyncFrameForSeh`：范围是 `from_depth..top`，全 sync 校验，混合旧/sync ⇒ false+err 且不部分标记；base=min(已有 base, from_depth-1)；新 episode `seh_resolved=false`。
  - 新增 `noteSyncSehPending/Resolved`、`classifySyncSentinel`、`hasRetainedSehChain`、`retainedSehCount`；`hasRetainedSehFrame` 保留 top 语义并注明。
  - `popRetainedSehFrame` 改为 base..top 原子校验/注销（失败不部分 pop）；`popSyncFrame` 遇 retained 顶帧 false+err；`reset()` 清 `seh_chain_base_`。
- `src/aot/seh_boundary.{h,cpp}`：新增 M1 纯决策接缝 `sehPumpStartsEpisode(bool)` 与 `sehPumpSettlement(handled, busy_after, stopped) -> {mark_resolved, pop_retained=false}`；`sehBoundaryOf` 行为未动。
- `src/aot/aot_run.cpp`：`pumpSyntheticEas` 的 SEH 分支在 pump 前 `noteSyncSehPending`、pump 后按纯决策 `noteSyncSehResolved`；删除 busy false 时 `popRetainedSehFrame`；`pumpSeh` 边界查询 / `s.esp >= boundary` 判据未改；run 开头 `calls_.reset()` 现在同时清链状态。
- `src/aot/lift_abi.{h,cpp}`：
  - `callGuestSync` 记录 `entry_esp` 与 push 后 `own_depth`；status 3 调 `retainSyncFramesForSeh(own_depth)`；其它 status 映射不变。
  - `shimGuestSyncReturn` 按最内层保留帧分类（哨兵槽 + 入口 ESP + resolved）并输出准确命名 Trap；匹配到保留帧时注销整链；无匹配保留帧保持原 generic 文案；使用 `thread_local` 稳定缓冲。
  - 更新相关注释；ABI/签名/9 槽映射不变。
- `src/gen/lift_gen_emit.cpp`：仅更新 status 3 帧保留的契约注释（未改发射行为）。
- `tests/sync_call.cpp`：新增 `sync-seh/*` 7 个用例 + 嵌套 fake seam 重入开关；既有用例调用点 `retainSyncFrameForSeh` → `retainSyncFramesForSeh`；强 fake seam 保持。
- `tests/seh_boundary.cpp`：`pushSyncFrame` 7 处调用点补 `entry_esp`；新增 4 个用例（整链/混合拒绝、reset 清链、哨兵分类、M1 纯决策）。
- 未新增 CTest target / generator / memory mutation 条目；无新需求锚点（main 侧收口时如需补锚由父级处理）。

## 2. M1–M3 映射

### M1（AotHost wiring seam）
- 已加纯函数接缝：`aot::sehPumpStartsEpisode` / `aot::sehPumpSettlement`，`pumpSyntheticEas` 实际调用（`aot_run.cpp:259-266`）。
- 测试：`seh-boundary/pump-retention-decision` 覆盖 pending 门、Handled+busy false ⇒ resolved、仍在 busy / Stop / NotHandled ⇒ 不 resolved、`pop_retained` 恒 false，并把决策接到 `GuestCallStack` 验证 busy false 后 depth 仍为 1。
- **诚实边界**：`pumpSyntheticEas` 里的**两行调用点**本身仍无 pure 夹具覆盖（AotHost 不可在 pure 测试里直驱）。纯夹具证明的是"决策逻辑 + 接到栈上的语义会红"，不是"调用点不会被删"；该残余面见 §7。

### M2（行为红证据）
- 真实 HEAD（product 临时反向 apply 回 `29dfc2bf`、保留仅用旧 API 的新用例）行为红日志：`red-head-sync-call-direct.log` —— `lift-sync-call: 420 checks, 25 failures`（exit 1）。失败覆盖：嵌套链 depth 应为 0 实际 1；handler/WndProc/pending/EspMismatch 的 stop_why 仍 generic 且 depth 1；`popSyncFrame` 反而成功弹掉 retained 顶帧。`sync-seh/sentinel-without-retained-is-generic` 在 HEAD 与修复后均绿（反误报守卫，按设计不是红绿判据）。之后已 `git apply` 回实现补丁（`wip-product.patch`）。
- 新 API 相关用例在 HEAD 上是**编译红**（新方法/签名不存在），不冒充行为红；这些用例用定向临时变异证明会红（见 §3.2）。
- 每条行为红证据逐项：
  - `nested-retain-chain`：HEAD 行为红 + 变异 B 红。
  - `handler-continue-return-sentinel`：HEAD 行为红（命名文案 + depth）；最终版新增的 resolved/classify/纯决策断言在 HEAD 为编译红。
  - `wndproc-seh-return-sentinel`：HEAD 行为红（命名文案 + depth）；最终版新增 pending/resolved/classify 为编译红。
  - `post-seh-pending-sentinel`：HEAD 行为红（generic vs pending 文案 + depth）。
  - `esp-mismatch-sentinel`：HEAD 行为红（generic vs ESP 文案 + depth）。
  - `pop-sync-frame-refuses-retained`：HEAD 行为红（HEAD 成功 pop、depth 0）。
  - `sentinel-without-retained-is-generic`：HEAD/修复后均绿（守卫）。
  - `second-episode-boundary-survival`、`retain-chain-mixed-reject`、`reset-clears-chain`、`sentinel-classification`、`pump-retention-decision`：新 API ⇒ HEAD 编译红；用 §3.2 变异证明行为红（其中 reset 用例的 `reset` 本身是既有 API，但其链语义依赖新 API）。
- 变异日志（均使用 `--parallel 4` 重建并运行）：
  - 变异 A（M1 决策改回旧 "busy false ⇒ pop"）：`mutA-run.log` —— seh-boundary 206 checks, **6 failures**（`!s.pop_retained` 5 条 + depth/classify 各 1）。
  - 变异 B（`retainSyncFramesForSeh` 改回只标栈顶）：`mutB-seh-boundary.log` 206 checks, **9 failures**；`mutB-sync-call.log` 489 checks, **3 failures**（嵌套链 retainedSehCount/depth/active + mixed 拒收）。
  - 变异 C（`reset()` 不清 chain base）：`mutC-run.log` —— seh-boundary 206 checks, **3 failures**（reset 后新 run 的 retained 数/depth/边界）。
  - 变异 E（`noteSyncSehPending` 置空）：`mutE-sync-call.log` 489 checks, **1 failure**（second-episode pending 分类）；`mutE-seh-boundary.log` 206 checks, **1 failure**（sentinel-classification pending）。
- 所有变异均已恢复，最终源码无 `MUTATION` 标记。

### M3（缺失转移覆盖）
1. **第二次 SEH episode**：`sync-seh/second-episode-boundary-survival`（同一保留帧上两次 raise + handler ContinueExecution；第一次 busy false 后边界仍 Found、depth 1；第二次重新 pending→resolved；`sehBoundaryOf` 仍给出原槽）。
2. **PostSehPending / EspMismatch**：`sync-seh/post-seh-pending-sentinel`、`sync-seh/esp-mismatch-sentinel`，以及 `seh-boundary/sentinel-classification` 直接分类迁移矩阵（None / Pending / Resolved / EspMismatch / 槽值不符 / 旧帧）。
3. **混合旧/sync 保留拒绝**：`seh-boundary/retain-chain-mixed-reject`（旧帧在 base 之下合法；base 之上含旧帧 ⇒ false+err 且无部分标记；整链不越过新 in-flight 帧被部分 pop）。
4. **reset 清链状态**：`seh-boundary/reset-clears-chain`（旧 run 的 base 不得污染新 run；变异 C 证明会红）。
5. **`popSyncFrame` 拒弹 retained 顶帧**：`sync-seh/pop-sync-frame-refuses-retained`（HEAD 行为红）+ `seh-boundary/retain-chain-mixed-reject`（纯栈面）。
6. **无保留帧 generic 守卫**：`sync-seh/sentinel-without-retained-is-generic`（空栈 + 旧帧两类均 `None`，旧文案含 `callee 没有 \`ret\` 回哨兵 / guest 栈被动过`，不含 `SEH`）。

## 3. 精确命令与红/绿计数

### 3.1 红相（HEAD 行为红）

先把 product 改动存为 `wip-product.patch` 并 `git apply -R` 回 HEAD（仅保留旧 API 的新测试）：

```
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --build out --target lift-sync-call
& out\tests\lift-sync-call.exe
```

- `red-head-build-sync-call.log` / `red-head-build-sync-call-2.log`：build exit 0。
- `red-head-sync-call-direct.log`：**420 checks, 25 failures**（exit 1）。
- 之后 `git apply wip-product.patch` 恢复实现。

### 3.2 绿相 + 具名 CTest

```
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --build out --target lift-sync-call lift-seh-boundary lift-seh lift-guest-call --parallel 4
ctest --test-dir out -R '^(sync-call|seh-boundary|seh|guest-call)$' --output-on-failure
& out\tests\lift-sync-call.exe
& out\tests\lift-seh-boundary.exe
```

- `green-build-named-tests-final-p4.log`：build exit 0。
- `green-ctest-named-final.log`：**4/4 Passed**（seh / seh-boundary / sync-call / guest-call）。
- `green-sync-call-direct-final.log`：`lift-sync-call: 489 checks, 0 failures`（exit 0；基线 322 checks 被既有 + 新增覆盖扩到 489）。
- `green-seh-boundary-direct-final.log`：`seh-boundary: 206 checks, 0 failures`（exit 0；新用例并入既有 6 个）。
- 为什么是这四条：sync-call 与 seh-boundary 是改动面的强 seam/pure 夹具；seh 覆盖 Seh 状态机；guest-call 覆盖旧 resume 帧语义未回退。

### 3.3 变异红日志

- `mutA-build.log` / `mutA-run.log`
- `mutB-build.log` / `mutB-seh-boundary.log` / `mutB-sync-call.log`
- `mutC-build.log` / `mutC-run.log`
- `mutE-build.log` / `mutE-sync-call.log` / `mutE-seh-boundary.log`

## 4. ON / split=8 生成与运行期验证

### 4.1 配置与构建（`--parallel 4`）

```
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"
cmake --build out --target emulator-lift-aot-generated amayui-cli --parallel 4
```

- `on-configure.log` exit 0；`on-build-aot-generated-cli.log` exit 0。
- 生成读数：`proto-dabi: specialized=1003 skipped=329 of 1332`（与 U2 一致）；`out/aot/lift_aot.part00.ll:5459` 存在 `le_hit_45EAC0`；`skip 0x45EAC0` **0 条**。
- ON cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt`、`LIFT_AOT_PROTO_DABI_SKIP=ON`、`LIFT_AOT_SPLIT=8`。

### 4.2 boot-240（私有 appdata `impl\appdata\boot240`，`LIFT_PROTO_DABI_STATS=1`）

```
& out\amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install --appdata E:\Projects\amayui-re\.tmp\v13-seh\impl\appdata\boot240 --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
```

日志 `on-boot240.log`：
- exit **0**
- `stop : stopped @ eip=00498AE4（正常结局）— max-frames（shim com!IDirect3DDevice9::Present）`
- `frames : 240`
- `arena in_use=108595152 peak=108595152 surfaces=21`
- `table ... misses=0`
- `shim-shell-esp-bad=0` · `sync-call=18 sync-call-ok=18 sync-call-stop=0`
- `synthetic : 定时器回调=0 续延=0 SEH 派发(raise=0 handler=0 unhandled=0)`
- 无 `[sync-call] ⛔` 行。

### 4.3 SAVE10（私有 appdata `impl\appdata\save10`，saves 只复制、未改 `saves/`，`LIFT_PROTO_DABI_STATS=1`）

```
& out\amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install --appdata E:\Projects\amayui-re\.tmp\v13-seh\impl\appdata\save10 --present headless --skip-logo --audio off --time-limit 120 --log-level info --plugin scripts/plugins/routes/scenario-save10-field.ts
```

日志 `on-save10.log`：
- exit **0**
- `[plugin scenario-save10-field] exit: scenario-save10: survived`
- `stop : plugin-exit @ eip=00498AE4（正常结局）— plugin: exit (code 0)`
- `sync-call=60 sync-call-ok=60 sync-call-stop=0`
- `synthetic : ... SEH 派发(raise=0 handler=0 unhandled=0)`
- 无 `[sync-call] ⛔` 行；`shim-shell-esp-bad=0`。

> 说明：本路径 `raise=0`，boot/SAVE 未触达新的 sync-SEH 分支；这两条只证明默认路径指纹未变，**不**证明 SEH 路由真实工作。

## 5. OFF / split=8 收尾与最终复测

```
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
cmake --build out --target amayui-cli --parallel 4
& out\emulator-lift-gen.exe --verify-split E:\Projects\amayui-re-dev\apps\emulator-lift\out\aot --split 8
cmake --build out --target lift-sync-call lift-seh-boundary lift-seh lift-guest-call --parallel 4
ctest --test-dir out -R '^(sync-call|seh-boundary|seh|guest-call)$' --output-on-failure
& out\tests\lift-sync-call.exe
& out\tests\lift-seh-boundary.exe
```

- `off-configure.log` exit 0；`off-cli.log` exit 0；`off-verify-split.log`：`lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=19279084 B)`。
- cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`。
- `off-build-tests.log` exit 0；`off-ctest-named.log`：**4/4 Passed**。
- `off-sync-call-direct.log`：`489 checks, 0 failures`；`off-seh-boundary-direct.log`：`206 checks, 0 failures`。

## 6. 测试执行口径（跑了哪些 / 为什么 / 没跑哪些）

已跑：
- `lift-sync-call` / `lift-seh-boundary` 红相（HEAD 行为红）与绿相（含直接运行计数）。
- 具名 CTest：`sync-call`、`seh-boundary`、`seh`、`guest-call`（改动面的强 seam/pure 面 + Seh 状态机 + 旧 resume 帧回归）。
- 定向临时变异 A/B/C/E（验证 M1/M3 新 API 用例会红），全部恢复后重建绿。
- ON/split=8：`emulator-lift-aot-generated` + `amayui-cli` 构建；boot-240 / SAVE10 私有 appdata 运行。
- OFF/split=8 恢复：`amayui-cli` 重建、`--verify-split`、具名测试重建与复跑。

未跑（按 AGENTS §18 / 父级约束）：
- 全量 `ctest`、`pnpm test`、`pnpm verify`、全量 mutation、`mutate-check`、全量 test target 集、`-j1` 全量构建。
- 未新增 CTest / mutation 条目，因此无需 `mutate-check --match`。
- 未跑 ON 下具名 CTest 集（ON 运行期只做生成 + CLI + boot/SAVE 指纹）。
- 未做墙钟 A/B / 性能读数。

## 7. 残余风险 / 诚实边界

- **AotHost 调用点覆盖边界（最重要）**：`pumpSyntheticEas` 的接线是 `if (sehPumpStartsEpisode(seh_.busy())) calls_.noteSyncSehPending();` + `if (settle.mark_resolved) calls_.noteSyncSehResolved();` + 无 pop。纯函数决策与栈语义有守卫（`seh-boundary/pump-retention-decision`，变异 A 红）；但"这两行调用点有没有被删 / 条件写反"仍只有 code review。没有 pure 夹具直驱 AotHost，也没有 ON 合成 raise 路由（新生成器工作超出本单）。
- **没有真实游戏路由**：boot-240 / SAVE10 的 `raise=0`，没有任何真实游戏路径触发"WndProc / font 同步回调内 SEH 处理并继续 / 再抛 SEH"。新增夹具是协议层（fake seam + 裸 Seh 状态机 + 哨兵直调），不是真实 guest 指令执行。
- **入口 ESP 假设**：`saved_esp = callGuestSync` 进入时的 guest ESP（stdcall 压参/哨兵前）。它与"回调 `ret n` 弹完参数和哨兵后的 ESP"相等，由 x86 stdcall 布局推出并由协议夹具模拟；真实 handler/catch 若改栈会落入 `EspMismatch` 命名停（有意的响亮失败），但该假设未由真实路由实测。若实证显示正常控制流在 SEH 后继续，按用户裁决停下重审。
- **共享哨兵归因**：所有 sync 调用共用 `lift!__guest_sync_return`；分类依赖最内层保留帧 + 槽值 + 入口 ESP，不要求哨兵唯一。嵌套时只分类栈顶帧；外层留在链中，不会在当前栈顶被单独分类。极端栈巧合可能归因错误（已由 ESP/槽值/retained 三重条件尽量收紧）。
- **`PostSehPending` 停时也从链注销**：按复审 S6 建议，matched retained frame 的所有停因（Resolved / Pending / EspMismatch）统一整链注销；运行已停，下一次 run 也会 reset，不存在残留影响。
- **混合旧/sync 保留范围**：按设计响亮失败、不部分标记；旧帧在 base 之下合法。真实路由未验证；旧 resume 帧 + SEH + resume 的组合仍无基线夹具（沿用设计 `<待核>`）。
- **winmm / audio 第二上下文**：`AotWinmmRunner::pumpSeh` 的旧 `kContinuationEa` 扫描未动；`AudioEngine::audio_calls_` 无 SEH 泵；这些上下文当前没有 sync 调用，不在本单保证内。
- **未改的已知差异**：caller-ECX、FPU/XMM、`Seh` 非连续 / NestedException / Unwind 语义、`GuestSyncKind` 映射均按既有登记口径保持。
- **`lift_gen_emit.cpp`**：只改注释；ON 生成读数与 U2 一致，但未做逐份 `.ll` diff。

## 8. 复审后续（仅注释，无行为改动）

- 复审指出 `apps/emulator-lift/src/win32-shim/gdi32_font.cpp:661` 的 Seh 分支注释仍写"同步帧已 retain，等 pumpSyntheticEas 在 SEH 收口后 pop"（已过时）。
- 已更新为：整条 sync 链按 depth retain，活到哨兵被派发（命名 Trap）或 run reset；⛔ 不在 `seh_.busy()` 转 false 时 pop；SEH 已处理后回哨兵不恢复本 shim 的 Normal 续延（⛔ 不 free / ⛔ 不继续，显式差异）。
- 扫描 `src/win32-shim/gdi32_font.cpp` 的 Seh 分支及附近注释：无其它同义过时文案。全 `src` 扫描只剩 `aot/seh_boundary.{h,cpp}` 里描述"旧代码在 busy false 时 pop"的 M1 由来说明（有意保留，不是现行契约）。
- 仅改注释，未改行为；未改 docs/requirements，未 commit。
- 复核命令（OFF/split=8，`--parallel 4`）：
  ```
  cmake --build out --target lift-sync-call lift-seh-boundary --parallel 4
  ctest --test-dir out -R '^(sync-call|seh-boundary|seh|guest-call)$' --output-on-failure
  ```
  `followup-comment-build.log` exit 0（含 `gdi32_font.cpp.obj` 重编译）；`followup-comment-ctest.log` **4/4 Passed**。
- dev `out` 仍为 **OFF / split=8**（cache 空/空/OFF/8）；`git status` 新增 `src/win32-shim/gdi32_font.cpp` 修改（仅注释），其余同前。
