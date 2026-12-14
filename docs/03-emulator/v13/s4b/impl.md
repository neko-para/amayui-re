# v13 S4b 实现报告：WndProc 生产者同步调用 + C2 + 6 槽入壳

- 日期：2026-12-15（win32）
- 工作树：`E:\Projects\amayui-re-dev`（branch `dev`，HEAD `105d6f5c`，未 commit / 未 push / 未 amend）
- 状态：`git status --porcelain` 只有 4 个预期文件修改；`git diff --check` exit 0。
- 日志落点：`E:\Projects\amayui-re\.tmp\v13-s4b\impl\*.log`（`boot240.log` / `save10.log` / 各构建与 ctest log）。
- 未改 `data/**` `docs/**` `corpus/**`；未碰 `out-user/`；未 kill 非本会话进程。

## 1. 改动文件 / 符号

### 1.1 `apps/emulator-lift/src/gen/lift_gen_emit.cpp`（C2，可独立前置提交）
- `emitProtoCall` 的 `OpKind::Mem` 静态已解析判据由
  `absoluteSlotEa(op, &slot)` 收紧为
  `absoluteSlotEa(op, &slot) && structure_.import_slots.count(slot) != 0`。
- 后果：未迁 IAT 槽仍是 `statically_resolved=true` ⇒ 末尾 S5 响亮 fail；非 IAT 绝对 call
  （`0x4B9A2E/6D/E1/F60` 等）落动态 HANDOFF。
- 同处注释更新为“不是 `import_slots` 中一项”的新口径。
- 未改 `kTakeControlImports` / `IatModel` / `shim_shell_slots` 构造。

### 1.2 `apps/emulator-lift/src/win32-shim/user32_window.cpp`（5 个生产者 + 共用 helper）
- 新增共用 helper `wndProcSyncCall(...)`：
  - 窗口/proc 可用性 → `guestSyncAvailable()` → `guestSyncSentinel` → `callGuestSync`；
  - Normal 才调用 `on_normal(cpu, call, r)`（各生产者的返回值 / 宿主副作用只在这里）；
  - Stop：`call.result=0, take_control=false`；Seh：`take_control=true, cpu.eip=kSehDispatchEa`；
    Redirect/Bail：`take_control=true, cpu.eip=r.next`（与 S4a `DispatchMessageA` 同形）；
  - **复审必须改 1**：取得哨兵后 `callGuestSync` 仍返回 `Unavailable`（栈不足 / 帧未提交 /
    `cpu.calls==nullptr` / 帧登记失败）⇒ `cpu.running=false`、`stop_kind=Trap`、`stop_why`
    点名 api，并打 `[sync-call] ⛔ ...` 响亮停；⛔ 不落回旧路。结构性缺席
    （`guestSyncAvailable()==false` / 哨兵 0）才返回 false 走旧路。
- `dispatchWndProcSync` 改为调用同一 helper（`api="DispatchMessageA/WndProc"`，Normal 结果 =
  `r.eax`），保留原有 S4a 行为与旧 `startWndProc` 兜底。
- 5 个生产者改为 sync-if-available，**OFF/结构不可用仍保留原 `startWndProc` + `finishShim(call,true)` 旧路**：
  - `CreateWindowExA`：`WM_CREATE`；Normal 回调 `0xFFFFFFFF` ⇒ `destroyWindow(hwnd)` 且结果 0，
    否则结果 hwnd；回调后不用旧 `win` 指针。
  - `DestroyWindow`：`WM_DESTROY`；Normal 回调返回后 `destroyWindow(hwnd)` 且结果 1。
  - `ShowWindow`：`WM_SIZE`；Normal 结果 = 回调前 `old?1:0`（忽略回调 EAX）；`visible` 仍在回调前写。
  - `UpdateWindow`：`WM_PAINT`；仅 Normal 在回调后重新 `find(hwnd)` 并 `validateAll`、结果 1；
    `!dirty` / `proc==0` 的短路路径未改。
  - `SendMessageA`：Normal 结果 = 回调 EAX；`proc==0` 的 `defWindowProcHost` 路径未改。
- 保留 `startWndProc` / `finishShim` / `kContinuationEa` 旧语义；顶部与 Dispatch 处过时注释更新。

### 1.3 `apps/emulator-lift/src/gen/lift_iat.h`（6 槽入壳）
- `shimShellMigrated` 42 → 48，新增：
  `user32!CreateWindowExA` / `DestroyWindow` / `ShowWindow` / `UpdateWindow` /
  `SendMessageA`（以上 5 个 S4b 迁同步）/ `DispatchMessageA`（S4a 已同步）。
- 注释说明：回调生产者已迁同步 ⇒ Normal 不再 `take_control`，可入壳；OFF/结构不可用时 shim
  仍走旧路，但 OFF 没有 D 体/壳；`kTakeControlImports` 其余 4 项仍不入单。
- 更新头注中“回调生产者不在清单”的过时说明（含 C1 段注释）。
- 未改 `kTakeControlImports` 名单、`IatModel::modelled=false` 公式。

### 1.4 `apps/emulator-lift/tests/sync_call.cpp`（强 fake seam 守卫）
- fake seam 扩展：可回显**本次 shim 入口 ESP**（`s_echo_entry_esp`）；Stop 时把
  `cpu.running=false`（`s_stop_on_call`）；捕获 callee / argc / 4 个 args。
- 新增用例（不写调用次数/清单计数断言，不加 mutation）：
  - `sync-call/wndproc-destroy-normal` / `-stop` / `-redirect`：Normal 真销毁窗口 + 结果 1；
    Stop 不销毁；Redirect 不销毁、`take_control` 上行且不弹参。
  - `sync-call/wndproc-show-normal-old0` / `-normal-old1` / `-stop`：忽略回调 EAX=0x1234，
    结果 = 回调前 old；args = `{hwnd, WM_SIZE, 0, lparam}`；Stop 结果 0。
  - `sync-call/wndproc-create-normal-minus1` / `-normal-ok` / `-stop`：`0xFFFFFFFF` ⇒ 销毁 + 结果 0；
    否则结果 hwnd；Stop 不销毁。
  - `sync-call/wndproc-update-normal` / `-stop` / `-clean-short` / `-noproc-short`：
    Normal validateAll；Stop 不清无效区；`!dirty` / `proc==0` 不进 fake seam。
  - `sync-call/wndproc-send-normal`：Normal 结果 = 回调 EAX，args 正确。
  - `sync-call/wndproc-post-sentinel-unavailable-loud`：取得哨兵后
    `cpu.calls=nullptr` ⇒ 响亮停（`Stop` / Trap / stop_why 含 Unavailable 与 api），不销毁窗口。
- 断言为状态/值断言；未改现有 5 条 `sync-call/*` 用例的期望。

## 2. 分提交建议（父级执行；本轮未 commit）

1. `fix: tighten D-ABI Mem call static-resolution to import slots (C2)`
   - 只含 `apps/emulator-lift/src/gen/lift_gen_emit.cpp`（+ 注释）。
   - 安全前置：受影响根 `0x4B92F0` / `_WinMain@16` 本已因别的理由 skip；单独看预期不改变
     `specialized/skipped`（本轮用静态核对 + 后续 ON 全量生成验证）。
2. `feat: migrate WndProc callback producers to host->guest sync calls (S4b)`
   - 含 `src/win32-shim/user32_window.cpp` + `src/gen/lift_iat.h` + `tests/sync_call.cpp`
     （5 个 producer shim 迁移 + 6 个槽入壳 + 行为守卫，同一提交面；C2 需已在历史或同提交）。
   - ⛔ 不拆成“只迁 shim”或“只加槽”。

## 3. 命令与读数

### 3.1 OFF（dev out；本轮最终状态也是 OFF/split=8）
- 构建：
  `cmake --build out --target lift-sync-call lift-user32-window lift-seh-boundary lift-shim-outcome lift-s7-iat`
  ⇒ `build_exit=0`（默认并行）。
- CTest：
  `ctest --test-dir out -R '^(sync-call|user32-window|seh-boundary|lift-shim-outcome|lift-s7-iat)$' --output-on-failure`
  ⇒ **5/5 Passed**（exit 0）；日志 `off-ctest.log`。
  - 不改现有 OFF 测试期望；`user32-window` 仍走旧 `GuestCallStack` fallback（弱 stub ⇒
    `guestSyncAvailable()==false`）。
- `node --test tools/test/tail-handoff.test.mjs tools/test/dabi-jmp-handoff.test.mjs`
  ⇒ exit 0（13 tests，0 fail）。
- `pnpm test` ⇒ **303 tests / 303 pass / 0 fail**，exit 0（日志 `pnpm-test.log`）。

### 3.2 C2 验证
- 静态核对：`emitProtoCall` 的 Mem 分支只把 `import_slots` 中槽视为静态已解析；
  非 IAT 绝对 call 落动态 HANDOFF；未迁 IAT 槽走末尾 S5 fail。
- 未单独跑“OFF out 的 gen 对 ON 根集生成到 .tmp”；改由下面的 ON/split=8 全量生成验证：
  目标根不再 skip、无新 S5/D-D/dispatchable fail、`lift-gen --check ... PASS`。

### 3.3 ON / split=8（产品形状）配置与生成
- 清理旧 split 产物后 configure：
  `-DLIFT_AOT_PROTO_DABI=` 空、
  `-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt`、
  `-DLIFT_AOT_PROTO_DABI_SKIP=ON`、`-DLIFT_AOT_SPLIT=8` ⇒ exit 0。
- `cmake --build out --target emulator-lift-aot-generated` ⇒ **exit 0**；日志 `on-gen.log`。
  - `proto-dabi: specialized=811 skipped=521 of 1332`（基线 807/525）。
  - `skip 0x4B92F0` / `skip 0x4B99B7` / `skip 0x4BA310` **全部消失**。
  - S5 skip 91 → 87；unskip 集合（对比 `docs/03-emulator/v13/split8/logs/on-repro-gen.log`）=
    `0x4B92F0`、`0x4B99B7`、`0x4BA310`、`0x4EE154`（多解锁 1 个根：槽清单全局生效，
    复核预测曾提示可能多于目标 3 个；未扩面）。
  - `lift-gen --check: roots=1332 ... entry=present => PASS`。
  - `proto-dabi-handoff-sites: ... dyn=374 ... total=374`。
- `out/emulator-lift-gen.exe --verify-split out/aot --split 8` ⇒ **OK**；
  `sum-functions=8331; max-part=20461026 B`（≤ 20,971,520 B；可用余量 510,494 B。
  上一轮 ON 基线 `20,341,728`，本轮 +119,298 B；未放宽上界）。
  - manifest：8 份 `functions` 分别 1043/1040/1041/1041/1042/1041/1042/1041（均 >0）。
  - `lift_aot.part00.ll` 含 `i32 4952816, label %le_hit_4B92F0`、`le_hit_4B92F0:`；
    另有 `4954551, label %le_hit_4B99B7`、`4956944, label %le_hit_4BA310` 及其 label。
    （由 `@lookup_entry` 命中 ⇒ `@lookup_entry(0x4B92F0)` 为 D 入口。）
  - 壳槽静态计数：`shimShellMigrated` 的 `if (m == ... && n == ...) return true;` = **48**。

### 3.4 ON / split=8 产品与具名测试
- `cmake --build out --target amayui-cli` ⇒ **exit 0**（日志 `on-cli-build.log`）。
- 重编具名测试 target（同 ON 配置）⇒ exit 0。
- `ctest ... -R '^(sync-call|user32-window|seh-boundary|lift-shim-outcome|lift-s7-iat)$'`
  ⇒ **5/5 Passed**（日志 `on-ctest.log`）。

### 3.5 ON / split=8 boot-240 指纹
- 命令：
  `out/amayui-cli.exe --game-dir ../../links/install --appdata <私有> --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info`，
  `LIFT_PROTO_DABI_STATS=1`；日志 `boot240.log`。
- 读数：**exit 0**；
  - `stop : stopped @ eip=00498AE4（正常结局） — max-frames`
  - `frames : 240`
  - `region : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6665`
  - `table : entries=34161 lookups=1746175 hits=1746175 misses=0`
  - `proto-dabi: ... shim-shell=4890 shim-shell-esp-bad=0 ... sync-call=2 sync-call-ok=2 sync-call-stop=0`
  - `synthetic : 定时器回调=0 续延=16 SEH 派发(raise=0 handler=0 unhandled=0)`
  - 无 `[sync-call] ⛔ ... 004B92F0`。
- 指纹未变；`sync-call>0`、`sync-call-stop=0`（仅读数，不作测试断言）。

### 3.6 ON / split=8 SAVE10 指纹
- 私有 appdata 复制 `saves/SAVE*.DAT` / `SAVE*.STH` / `SAVE.DAT` / `RT.DAT`；
  命令带 `--plugin scripts/plugins/routes/scenario-save10-field.ts --time-limit 120 --log-level info`；
  日志 `save10.log`。
- 读数：**exit 0**；
  - `stop : plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`
  - `[plugin scenario-save10-field] exit: scenario-save10: survived`
  - `proto-dabi: ... sync-call=44 sync-call-ok=44 sync-call-stop=0 shim-shell-esp-bad=0`
  - 无 `[sync-call] ⛔ ... EA 004B92F0`
  - `synthetic : ... SEH 派发(raise=0 handler=0 unhandled=0)`
  - （SAVE10 只作指纹，不作 A/B。）

### 3.7 收尾还原 OFF / split=8（dev out）
- 清 split 产物 → configure：
  `_DABI=` 空 / `_FILE=` 空 / `_SKIP=OFF` / `_SPLIT=8`（CMakeCache 已核对）。
- `cmake --build out --target amayui-cli` ⇒ **exit 0**；日志 `off-restore-build.log`。
- `emulator-lift-gen.exe --verify-split out/aot --split 8` ⇒ **OK**；
  `split=8 functions=8331 bytes=139166331 max-bytes=19279084`（OFF 形状）。
- 重建具名测试 target ⇒ exit 0；CTest 5 条 ⇒ **5/5 Passed**（日志 `off-restore-ctest.log`）。

## 4. 偏差登记（复审必须改 2/3）

### 4.1 SEH（明确偏差，不改 `callGuestSync` 语义）
- WndProc 内 SEH 处理后的 **sync 边界语义**未在本轮做深度设计/修复：
  - status 3 返回后 C++ 同步帧已返回；哨兵重入仍由 `shimGuestSyncReturn` 响亮停；
  - 嵌套同步调用时 `retainSyncFrameForSeh` 只标栈顶（外层 sync 帧不被 retain）。
- 本轮**不改** `callGuestSync` 的 SEH retain 语义（按要求保留为已知偏差 / `<待核>`）。
- 现有路由未触发：boot-240 与 SAVE10 的 `synthetic` 行均 `SEH 派发(raise=0 handler=0 unhandled=0)`。

### 4.2 ECX / Stop（接受并登记）
- Normal 回写 9 槽（含 `ECX`）= WndProc 返回时的值；旧 resume 会把 `cpu.ecx` 恢复为 caller ECX。
  按标准 Win32 调用约定 ECX 是 caller-saved，且与 S4a 的 D-ABI 9 槽语义一致 ⇒ **接受**。
- Stop 档新路按 S4a `take_control=false`，`invokePrepared` 会弹 `4+stdcall_bytes` 并写 `eip=ret_ea`；
  旧路 `take_control=true` 不弹、停点/栈现场可能不同 ⇒ **接受并登记**（不改 helper）。
- 接受依据：本轮 boot-240 指纹（含 `stop @ 00498AE4` / arena / table / frames）未变；
  SAVE10 亦为 `plugin-exit @ 00498AE4`、`sync-call-stop=0`。

## 5. `<待核>`

- WndProc 内**真正 raise 并处理完再正常返回**的 sync-SEH 路径（含嵌套 sync 帧 retain 深度）没有具名路由/夹具；
  现有 `sync-call` / `seh-boundary` 只覆盖协议与单层边界。
- WndProc → `SendMessageA` / `ShowWindow` / `DestroyWindow` 的深层嵌套同步调用没有专门夹具/路由。
- 额外解锁根 `0x4EE154` 未单独归因（仅由槽清单全局生效导致；不扩面）。
- `--proto-dabi-skip-unsupported` 探针未单独跑；判断依据是生成期 ON 全量结果与运行时 boot/SAVE10。

## 6. 未做

- 其余 6 个回调生产者（font / DDraw / dshow / mesh / winmm / locale）未迁。
- 未改 `callGuestSync` 全局语义、`kTakeControlImports`、`IatModel`。
- 未加 CTest 条目 / mutation 条目；未改 `data/**` `docs/**` `corpus/**` / `out-user/`。
- 未跑全量 490 test target；未 commit / push / amend。

---

## 7. 变更复审 follow-up（2026-12-15；仍未 commit；out 保持 OFF/split=8）

### 7.1 复审必须改 1：注释一致性
- `apps/emulator-lift/src/gen/lift_iat.h:209` 的“本清单不含回调”改为：该批是回调迁移前的槽，清单后续 S4b 段才加入 WndProc 家族 6 个已迁同步的回调槽（其余回调生产者仍不入单）。
- `lift_iat.h:252` 的“判据同前”限定为 **C1 批**判据；注明 S4b 段的 6 个已迁同步回调槽另按 S4b 段判据。
- 其余已一致的注释未动（`:98-103`、`:157-166`、`:254-256`、`:326-333`）。

### 7.2 复审必须改 2：补齐 helper 的 Seh / Bail 守卫
- `tests/sync_call.cpp` 的 `caseWndProcDestroy()` 新增（各用新 `SyncFixture`）：
  - `sync-call/wndproc-destroy-seh`：fake return status 3 + next=`kSehDispatchEa`；
    断言 `oc.kind==Seh`、`oc.next==kSehDispatchEa`、`oc.cleanup==0`、`cpu.eip==kSehDispatchEa`、
    `cpu.esp==entry`、窗口仍在（没被销毁）、`guest_calls_.hasRetainedSehFrame()`，
    并 `popRetainedSehFrame` 收口。
  - `sync-call/wndproc-destroy-bail`：fake return status `0x80000003`；
    断言出口归 `Redirect`、`oc.next==3`、`oc.cleanup==0`、`cpu.eip==3`、`cpu.esp==entry`
    （take_control 不弹参）、窗口仍在。
- 未改实现来迁就测试；Seh/Bail 在 producer helper 中结构可达，已实测覆盖。
- 重建与测试（OFF，默认并行）：
  `cmake --build out --target lift-sync-call lift-user32-window` ⇒ exit 0；
  `ctest --test-dir out -R '^(sync-call|user32-window)$' --output-on-failure` ⇒ **2/2 Passed**（exit 0）；
  日志 `impl/followup-build-tests.log`、`impl/followup-ctest.log`。

### 7.3 复审证据缺口：ON/split=8 生成到临时目录（不覆盖 out）
- 复用当前 `out/emulator-lift-gen.exe` 与 `out/build.ninja` 的 generator 参数（`--roots aot/closure.txt`、
  `--closure-gate --split 8 --split-prefix lift_aot`、`--tick-inline --gpr-ssa --gpr-ssa-join
  --resume-tail --edge-tail --host-call-nonstruct --devirt-jmptab`），
  加 ON 选项 `--proto-dabi-file E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt
  --proto-dabi-skip-unsupported`，仅把 `--out-dir/--pin/--table` 指向
  `E:\Projects\amayui-re\.tmp\v13-s4b\on-repro\`；未 clang / 链接 / 跑 exe。
- 落盘：`on-repro/on-repro-gen.log`、`on-repro/on-repro-verify-split.log`、`on-repro/lift_aot.split.txt`。
- 生成读数（`on-repro-gen.log`）：exit 0；`specialized=811 skipped=521 of 1332`；
  `lift-gen --check ... entry=present => PASS`；`skip 0x4B92F0/0x4B99B7/0x4BA310` 无命中。
- `--verify-split on-repro --split 8` ⇒ **OK**；
  `sum-functions=8331; max-part=20461026 B`；manifest 8 份 functions =
  1043/1040/1041/1041/1042/1041/1042/1041（均 >0）。
- 证据（文件/行）：
  - `on-repro/lift_aot.part00.ll:3638`: `i32 4952816, label %le_hit_4B92F0`
  - `on-repro/lift_aot.part00.ll:4847`: `le_hit_4B92F0:`
  - `on-repro/lift_aot.part00.ll:4848`: `ret %LiftEntry { i32 0, ptr @g_4B92F0 }`
    ⇒ `@lookup_entry(0x4B92F0).kind == 0`（D-ABI specialized 入口）。
  - 同法：`part00.ll:3639/4849` 命中 `le_hit_4B99B7`；`part00.ll:3640/4851` 命中 `le_hit_4BA310`。
- `out/` 未被本次 on-repro 修改；复验 `out/CMakeCache.txt` 仍是 OFF/split=8
  （`_DABI=` 空 / `_FILE=` 空 / `_SKIP=OFF` / `_SPLIT=8`）。

### 7.4 boot-240 / SAVE10 退出码确认
- 来自本轮 ON/split=8 实际运行（命令与日志见 §3.5 / §3.6）：
  - boot-240：进程 **exit 0**（运行输出 `run_exit=0`）；`impl/boot240.log` 末尾
    `stop : stopped @ eip=00498AE4 ... max-frames`、`frames : 240` 等指纹一致。
  - SAVE10：进程 **exit 0**（运行输出 `run_exit=0`）；`impl/save10.log` 末尾
    `stop : plugin-exit @ eip=00498AE4`、`scenario-save10: survived`、`sync-call=44 ok=44 stop=0`。
- 说明：日志本身只记录 stop / 指纹行，进程退出码来自当时运行输出（未在 OUT 已还原后重跑 ON）。

### 7.5 收尾卫生
- `git status --porcelain` 仍只有 4 个 `M`（`lift_gen_emit.cpp`、`lift_iat.h`、`user32_window.cpp`、`sync_call.cpp`）。
- `git diff --check` exit 0。
- 未 commit / 未 push / 未 amend；`out` 仍为 OFF/split=8，未翻 ON。
