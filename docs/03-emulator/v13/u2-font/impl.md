# U2 实现报告 · font `EnumFontFamiliesExA` 回调生产者同步化

> 入库说明（2026-12-16）：本文件是 `.tmp/v13-u2/impl/report.md` 的入库副本。文中 `impl\...` 指原始 `.tmp` 工作目录；关键日志已复制到本目录 `logs/`（`impl\on-...` ⇔ `logs/on-...`；`change-review\...` ⇔ `logs/change-review/...`）。完整 SAVE10 日志约 8.6 MB，未入库（只入库关键行摘录）；ON 生成物与 U1 相同，本轮未重新保留完整 8 份 `.ll`。

- 日期：2026-12-16（win32）
- 起始状态：main / dev 均 clean at `c99a747e`
- 写入范围：dev 代码；日志/报告/私有 appdata 只写 `E:\Projects\amayui-re\.tmp\v13-u2\impl\`
- 未 commit / merge / reset / rebase；未改 `data/requirements/**`、`docs/**`、`AGENTS.md`、`CTX.md`、`corpus/**`、`saves/**`
- 收尾 dev `out`：**OFF / split=8**（cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`）

## 0. 结论

- `shimEnumFontFamiliesExA` 在保留全部入口早退后探测同步接缝/哨兵：取得哨兵 ⇒ 宿主 `for` 循环逐条 `callGuestSync(..., proc, sentinel, {lf,tm,4,lparam}, 4)`；哨兵取不到 ⇒ 原样旧 `GuestCallStack` fallback。
- 入口 `cpu.calls == nullptr` 已拆分：旧路（`sentinel == 0`）仍 `shimAbort`；取得哨兵后不预 abort，由 `callGuestSync` 返回 `Unavailable` 并在生产者内**响亮停**（Trap + `stop_why` 点名 `EnumFontFamiliesExA` / `Unavailable` + `[sync-call] ⛔`）。
- Normal：EAX=0 停止枚举 ⇒ API 正常返回 0（Normal，不是 sync Stop）；EAX≠0 跑完全部回调 ⇒ API 返回最后一次 EAX；两个 Normal 出口 free `lf`/`tm` 各一次。`Normal && !cpu.running` 按父级规则防御：`result=0` / `take_control=false` / 不 free / 直接返回（`invokePrepared` 归 Stop）。
- Stop：`result=0` / `take_control=false` / 不 free；Seh：`take_control=true` / `eip=kSehDispatchEa`；Redirect/Bail：`take_control=true` / `eip=r.next`；均不 free、不继续。
- 未改：`shimShellMigrated` 功能清单、`kTakeControlImports`、roots/closure/selection、`callGuestSync` ABI、`core/guest_call.*`、`core/shims.*`、`user32_window.cpp`、`lift_abi.*`、CMake、mutation 清单。
- 无 blocker。

## 1. 文件变更与 git 状态

`git -C E:\Projects\amayui-re-dev status --porcelain`：

```
 M apps/emulator-lift/src/gen/lift_iat.h
 M apps/emulator-lift/src/win32-shim/gdi32_font.cpp
 M apps/emulator-lift/tests/gdi.cpp
 M apps/emulator-lift/tests/sync_call.cpp
```

`git -C E:\Projects\amayui-re status --porcelain`：空（只写了 gitignored 的 `.tmp/v13-u2/`）。

`git diff --stat`：4 files changed, 324 insertions(+), 15 deletions(-)。

变更明细：
- `src/win32-shim/gdi32_font.cpp`（**唯一功能改动**）：
  - 新增 include：`aot/lift_abi.h`、`core/seh.h`（`HostStopKind` 来自已 include 的 `core/x86.h`）。
  - `shimEnumFontFamiliesExA`：保留 `requireDc` / `hostThreadGate` / `requireFonts` / `proc==0` / `gdiTextMetrics` 早退；随后 `guestSyncAvailable()` → `guestSyncSentinel()`；`sentinel==0 && cpu.calls==nullptr` 仍原 `shimAbort`，`cpu.heap` null/not-ready 仍 abort；分配 lf/tm、准备 names、`writeTextMetricA`、`writeEnumLogFont(...,0)` 与旧路相同。
  - 新增同步循环（哨兵非 0）：Normal 按 `r.eax` 极性；API 返回值=最后 EAX；Normal 停止/完成出口 free；`!cpu.running` 防御；Stop/Seh/Redirect/Bail/Unavailable 按 outcome 表；Unavailable 用 `static thread_local char why_buf[256]`（不指向局部 std::string），stderr `[sync-call] ⛔`；不传 cleanup、不写 `popped_bytes`；所有同步出口 `return`，不落旧路。
  - 旧 `X86* cp` / `cont` / `calls->start` 保留为 `sentinel == 0` fallback。
  - 注释更新：`GuestCallStack` 机制说明改为测试/旧路 fallback + 同步主路；记录 caller-ECX 差异（S4b 同形、当前路径不可观察）；`EnumFontCtx::cleanup` 标明只服务旧 fallback。
- `src/gen/lift_iat.h`（**仅注释**）：`EnumFontFamiliesExA` 正常路已同步、因唯一调用点 `0x45F6C0` 仍在 U 体而仍不入 `shimShellMigrated`；未改任何返回语句。
- `tests/gdi.cpp`（**仅注释**）：头注从“唯一必须走 GuestCallStack”改为“旧 `GuestCallStack` 路仍由本文件覆盖（OFF/弱 seam）；正常路由 `tests/sync_call.cpp` 强 seam 用例覆盖”；未改任何用例/断言。
- `tests/sync_call.cpp`（**新增测试 + fake seam 扩展**）：
  - 强 fake seam 新增按调用序号返回不同 EAX 的开关（`s_seq_eax` / `s_seq_stop_at` / `s_last_fake_eax`），并记录首次参数 `s_first_args`；默认关闭，既有 WndProc 用例行为不变。
  - 新增 4 个用例：`sync-call/font-enum-complete`、`sync-call/font-enum-stop`、`sync-call/font-enum-sync-stop`、`sync-call/font-enum-post-sentinel-unavailable-loud`。
  - 未新增 CMake target / 登记 / mutation 条目。

## 2. 红 → 绿（`tests/sync_call.cpp`）

### 2.1 红（生产者仍是旧路时）

命令：
```
cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target lift-sync-call
ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out -R '^sync-call$' --output-on-failure
```
日志：`red-build-sync-call.log`（exit 0）、`red-ctest-sync-call.log`
- `sync-call` 1/1 **Failed**（exit 8）。
- `font-enum-complete`：`oc.kind` 实际 Redirect（eip=0x45EAC0, cleanup=0）、`s_calls==0`、堆残留 `0x88`。
- `font-enum-stop`：同上，`s_calls==0`、堆残留 `0x88`。
- `font-enum-sync-stop`：`oc.kind` 非 Stop、`s_calls==0`。
- `font-enum-post-sentinel-unavailable-loud`：旧入口 `cpu.calls==nullptr` 触发 `shimAbort`，进程 abort：`[error] [shim] gdi32!EnumFontFamiliesExA: guest 回调栈 / 堆没装配`（预期红，符合复审说明）。

### 2.2 绿（实现后）

命令：
```
cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target lift-sync-call
ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out -R '^sync-call$' --output-on-failure
E:\Projects\amayui-re-dev\apps\emulator-lift\out\tests\lift-sync-call.exe
```
日志：`green-build-sync-call.log`（exit 0）、`green-ctest-sync-call.log`（**1/1 Passed**）、`green-sync-call-direct.log`
- `lift-sync-call: 322 checks, 0 failures`（exit 0；含既有协议/WndProc 用例与新增 4 个 font 用例）。

### 2.3 OFF fallback 回归

命令：
```
cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target lift-gdi
ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out -R '^(sync-call|gdi)$' --output-on-failure
```
日志：`off-build-gdi.log`（exit 0）、`off-ctest-sync-call-gdi.log`
- **2/2 Passed**：`sync-call` Passed、`gdi` Passed。
- 为什么是这两条：`sync-call` 是改动的强 seam 面；`gdi` 在 OFF/弱 seam 下覆盖旧 `GuestCallStack` 路（`enum-font-families` / `-stop` / `-complete`），证明 fallback 未破坏。两条都是 pure 顶层注册。

## 3. ON / split=8 生成与运行期验证

### 3.1 配置与构建

```
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"
cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target emulator-lift-aot-generated amayui-cli
```
日志：`on-configure.log`（exit 0）、`on-build-aot-generated-cli.log`（exit 0）。

生成读数（`on-build-aot-generated-cli.log`）：
- `proto-dabi: specialized=1003 skipped=329 of 1332`（与 U1 一致，无变化）。
- `skip 0x45EAC0`：**0 条**。
- `le_hit_45EAC0` 存在（`out/aot/lift_aot.part00.ll:5459`）：
  ```
  le_hit_45EAC0:
    ret %LiftEntry { i32 0, ptr @g_45EAC0 }
  ```
  ⇒ 0x45EAC0 是 D 入口（kind=0），U1 前置满足。
- `skip 0x45F6C0` 现在的原因：`proto-dabi v13 S5: call site 0x45F767 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x0045F767`（唯一调用点仍在 U 体，符合设计与复审预测；未加任何壳槽）。

### 3.2 boot-240（私有 appdata `impl\appdata\boot240`）

命令（`LIFT_PROTO_DABI_STATS=1`）：
```
amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install --appdata E:\Projects\amayui-re\.tmp\v13-u2\impl\appdata\boot240 --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
```
日志：`on-boot240.log`
- exit **0**
- `stop : stopped @ eip=00498AE4（正常结局）— max-frames（shim com!IDirect3DDevice9::Present）`
- `frames : 240`
- `arena in_use=108595152 peak=108595152 surfaces=21`
- `table ... misses=0`
- `proto-dabi: ... shim-shell-esp-bad=0 ... sync-call=18 sync-call-ok=18 sync-call-stop=0`（基线 2/2/0 + 16 次 font 回调）
- font 回调：`EnumFontFamiliesExA: 回调 16 条族名` + `枚举完成：16 条族名（回调全部返回非 0 = 继续）`
- 无 `[sync-call] ⛔`（0 条）；`synthetic : 定时器回调=0 续延=0 SEH 派发(raise=0 handler=0 unhandled=0)`

### 3.3 SAVE10（私有 appdata `impl\appdata\save10`，saves 只复制、未改 `saves/`）

命令（`LIFT_PROTO_DABI_STATS=1`，cwd = dev `apps\emulator-lift`）：
```
amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install --appdata E:\Projects\amayui-re\.tmp\v13-u2\impl\appdata\save10 --present headless --skip-logo --audio off --time-limit 120 --log-level info --plugin scripts/plugins/routes/scenario-save10-field.ts
```
日志：`on-save10.log`
- exit **0**
- `[plugin scenario-save10-field] exit: scenario-save10: survived`
- `stop : plugin-exit @ eip=00498AE4（正常结局）— plugin: exit (code 0)`
- `proto-dabi: ... shim-shell-esp-bad=0 ... sync-call=60 sync-call-ok=60 sync-call-stop=0`（基线 44/44/0 + 16）
- font 回调：`回调 16 条族名` + `枚举完成：16 条族名`
- 无 `[sync-call] ⛔`；`synthetic : ... SEH 派发(raise=0 handler=0 unhandled=0)`（raise=0）
- 只作指纹，未做墙钟 A/B。

## 4. OFF / split=8 收尾恢复

```
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target amayui-cli
emulator-lift-gen.exe --verify-split E:\Projects\amayui-re-dev\apps\emulator-lift\out\aot --split 8
```
日志：`off-configure.log`（exit 0）、`off-cli.log`（exit 0）、`off-verify-split.log`（exit 0）
- cache：`LIFT_AOT_PROTO_DABI` 空、`LIFT_AOT_PROTO_DABI_FILE` 空、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`。
- `lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=19279084 B)`。
- manifest：`split=8 functions=8331 bytes=139166331 max-bytes=19279084`（与 U1 OFF 恢复一致）。

## 5. 测试执行口径（跑了哪些 / 为什么 / 没跑哪些）

已跑（均为改动面 / 父级指定）：
- `lift-sync-call` 构建 + `ctest -R '^sync-call$'`：红（实现前）与绿（实现后）。
- `lift-sync-call.exe` 直接运行：322 checks / 0 failures。
- `lift-gdi` 构建 + `ctest -R '^(sync-call|gdi)$'`：OFF fallback 回归，2/2 Passed。
- ON：`emulator-lift-aot-generated` + `amayui-cli` 构建；boot-240 / SAVE10 私有 appdata 运行。
- OFF 恢复：`amayui-cli` 重建 + `--verify-split`。

未跑（按 AGENTS §18 / 父级约束）：
- 全量 `ctest`、`pnpm test`、`pnpm verify`、全量 mutation、全量 test target 集、`-j1` 全量构建。
- 未跑 `mutate-check`（未新增 mutation 条目）。
- 未跑 ON 下具名 CTest 集（本轮只做 `aot-generated` + `amayui-cli` 构建与运行期指纹；U1 已覆盖生成物形状 CTest）。

## 6. 已知差异 / 残余风险

- **caller-ECX 差异（已接受）**：旧 `GuestCallStack::resume` 恢复 caller ECX；同步路保留回调最终 ECX。当前唯一调用点 `0x45F76D` 立刻重写 ECX、回调序言不读 ECX ⇒ 不可观察；代码注释已记录；未改 `callGuestSync` ABI。
- **Stop / 非 Normal 不 free**：`Stop/Seh/Redirect/Bail/Unavailable` 不释放 `lf_ea`/`tm_ea`（与旧续延净效果一致；父级已接受）。测试未断言 Stop 后堆保留。
- **Stop 现场差异（S4b 同形）**：`take_control=false` ⇒ `invokePrepared` 弹发起 shim 的 24 B 并写 `ret_ea`；已接受。
- **`callGuestSync` 通用文案**：`pushSyncFrame` 失败子情形会打印“本段保持旧路”，但本生产者取得哨兵后仍响亮停、不回旧路；实现注释已点明。boot/SAVE10 均未触发任何 `[sync-call] ⛔`，该子情形未实际出现。
- **未覆盖角落**：强 seam 存在但 `guestSyncSentinel()==0`（无桩页）回落旧路的用例未加；`Seh/Redirect/Bail` 的 font 专用不 free/不继续组合未单独加用例（共享 outcome 映射已由 WndProc 用例覆盖）；嵌套/重入 sync、真实 SEH 展开未验证。
- **U 体调 shim 内执行同步原语**：本轮 boot-240 的 16 次 font 回调证明该组合运行期可行。
- **`0x45F6C0`**：仍 skip（S5 站点 `0x45F767`）；`EnumFontFamiliesExA` 未入 `shimShellMigrated`（按裁决）。

## 7. 日志 / 产物位置（`E:\Projects\amayui-re\.tmp\v13-u2\impl\`）

- 红/绿：`red-build-sync-call.log`、`red-ctest-sync-call.log`、`green-build-sync-call.log`、`green-ctest-sync-call.log`、`green-sync-call-direct.log`
- OFF 回归：`off-build-gdi.log`、`off-ctest-sync-call-gdi.log`
- ON：`on-configure.log`、`on-build-aot-generated-cli.log`、`on-boot240.log`、`on-save10.log`
- OFF 恢复：`off-configure.log`、`off-cli.log`、`off-verify-split.log`
- 私有 appdata：`appdata\boot240\`、`appdata\save10\`
