# AOT v13 Commit C1 实现与验证（`0x4B92F0` WndProc 的 30 个安全 shim 槽）

- 日期：2026-12-15（win32）
- 实现树：`E:\Projects\amayui-re-dev`（`dev`，起点 HEAD `b971d6ec69b63960261ff101677a52028be98a3c`）
- 本轮只做 **C1**；**未 commit / 未 push / 未 amend**。
- 当前状态：代码改动保留在工作树；dev 的 `out/` 停在 ON/split=1 半途（**未还原** OFF/split=8）；按父级 2026-12-15 01:07 裁决**停止 split=1 路线**，后续由父级用 split=8 重配。
- 日志（gitignored，父级可抽检）：
  - `E:\Projects\amayui-re\.tmp\v13-wndproc\c1\on-configure.log`
  - `E:\Projects\amayui-re\.tmp\v13-wndproc\c1\on-build.log`
  - `E:\Projects\amayui-re\.tmp\v13-wndproc\c1\on-build-retry.log`
  - `E:\Projects\amayui-re\.tmp\v13-wndproc\c1\on-build-target-audio-flags.log`
  - `E:\Projects\amayui-re\.tmp\v13-wndproc\c1\on-build-final.log`

---

## 1. 改动文件 / 符号 / diff 摘要

唯一源码改动：`apps/emulator-lift/src/gen/lift_iat.h`（`git diff --stat` = `1 file changed, 90 insertions(+), 8 deletions(-)`）。

### 1.1 注释修正（按 design-review §0-3 与 2026-12-14 裁决）

1. **S1b 判据块**（原 `lift_iat.h:98-104`）：
   - 判据去掉「② 无快速路径（`fastShimFor = None`）」；改为 ① stdcall / ② 无回调（不在 `kTakeControlImports`）/ ③ 无浮点返回 / ④ 不写 guest 内存 / ⑤ 在 D 体里有 `call [IAT 槽]` 站点。
   - 新增 2026-12-14 裁决段：`shim_shell_slots`（本清单）是 **D 体**壳清单；`clock_direct_sites` / `peek_direct_imports` 是 **U 体**直呼叶子（`lift_gen.cpp` 分别从 `import_call_sites` / `PeekDirect` 导入建，与本清单构造独立）⇒ 把 `timeGetTime` 加进壳清单**不改** `clock_fast` / `peek_fast`（U 体寄存器来源站点仍走 `@lift_clock_ms_direct`）。`PeekMessageA` 同理；本轮 `0x4B92F0` 站点集没有它，所以不加。
2. **S5 预备块头注**：把「不是回调生产者 / 不是快速路径 / 不是 x87·SSE 返回」中的「不是快速路径」删掉。
3. **原 `lift_iat.h:156-157` 的 `timeGetTime` / `PeekMessageA` 排除段**：替换为同一份 2026-12-14 裁决文字（D 体壳清单 vs U 体直呼叶子独立；`timeGetTime` 入单不改 `clock_fast`/`peek_fast`；`PeekMessageA` 本轮不加）。

### 1.2 新增 30 槽（`shimShellMigrated()` 末尾、`globalfree` 之后）

按现有注释风格追加带标题的批次（标题引用 `REQ-01M9TFPYF0ES3MT2QVAFP43GHA` / 目标态 `REQ-01M9TJXABC4XETHZWK6X9H229J`），逐槽一条 `if (m == "<module>" && n == "<name>") return true;`，每条注释含槽 EA、站点 EA、可迁理由（stdcall / 非 `kTakeControlImports` / 返回只走 EAX / `fn != nullptr`；7 个菜单槽标 `addStub (SCOPE no-op)`；`timeGetTime` 标 2026-12-14 裁决与快速路径独立）：

30 个槽（与原任务清单逐项一致；实现顺序）：

- `kernel32!LoadLibraryA` `0x0051D194`：0x4B9AA5 / 0x4B9F1E
- `kernel32!GetProcAddress` `0x0051D2C8`：0x4B9ABB / 0x4B9F36
- `user32!PostMessageA` `0x0051D330`：0x4B9373 / 0x4BA0C1
- `user32!InvalidateRect` `0x0051D334`：0x4B9420
- `user32!ValidateRect` `0x0051D338`：0x4B9482
- `user32!GetWindowLongA` `0x0051D33C`：0x4B94BF / 0x4B9E14
- `user32!DefWindowProcA` `0x0051D340`：0x4B94F1 / 0x4B95D3 / 0x4B97B4 / 0x4B9831 / 0x4B9B0E / 0x4B9F8D
- `user32!IsIconic` `0x0051D344`：0x4B9533
- `user32!PostQuitMessage` `0x0051D350`：0x4B9691
- `user32!GetSystemMenu` `0x0051D354`：0x4B98C2 / 0x4B9918（addStub）
- `user32!RemoveMenu` `0x0051D358`：0x4B98D0（addStub）
- `user32!SetTimer` `0x0051D360`：0x4B9BBB（`lpTimerFunc = NULL`）
- `user32!GetSubMenu` `0x0051D388`：0x4B9E6F（addStub）
- `user32!TrackPopupMenu` `0x0051D38C`：0x4B9E76（addStub）
- `user32!DestroyMenu` `0x0051D390`：0x4B9E7D（addStub）
- `user32!ShowCursor` `0x0051D394`：`mov esi,[槽]` @0x4BA082；站点 0x4BA092 / 0x4BA0A2（import_call_sites）
- `user32!KillTimer` `0x0051D398`：0x4B9674 / 0x4B981E / 0x4B9BD0 / 0x4B9D80 / 0x4B9DBF
- `user32!GetForegroundWindow` `0x0051D3A0`：0x4B9A02（注释标：在 `0x4B99B7` 分量，不在 `0x4B92F0` 分量）
- `user32!SetWindowPos` `0x0051D3B4`：0x4B93FF / 0x4B94E4
- `user32!SetCursor` `0x0051D3C4`：0x4B96F2
- `user32!ClientToScreen` `0x0051D3DC`：0x4B9E51
- `user32!SetWindowLongA` `0x0051D3E8`：0x4B94CE
- `user32!LoadMenuA` `0x0051D3F0`：0x4B9E1B（addStub）
- `user32!DrawMenuBar` `0x0051D3F4`：0x4B9A35（addStub）
- `user32!SetCursorPos` `0x0051D418`：0x4B93EC
- `user32!GetSystemMetrics` `0x0051D41C`：`mov esi,[槽]` @0x4B9743；站点 0x4B974B / 0x4B9758 / 0x4B9764 / 0x4B9774（import_call_sites）
- `kernel32!OutputDebugStringA` `0x0051D1AC`：thunk 站点 0x4B950F→0x5C33D8、0x4B9592→0x5C33DE、0x4B969C→0x5C33E4
- `kernel32!DeleteFileA` `0x0051D1A0`：thunk 站点 0x4B966B→0x5C334E
- `kernel32!FreeLibrary` `0x0051D190`：thunk 站点 0x4B9AEE→0x5C3306、0x4B9B00→0x5C330C、0x4B9F6D→0x5C3312、0x4B9F7F→0x5C3318
- `winmm!timeGetTime` `0x0051D450`：0x4B9BA9 / 0x4B9FF8（FastShim::ClockMs 与壳清单独立）

未加入：`DestroyWindow` / `ShowWindow` / `SendMessageA`（`kTakeControlImports` 回调生产者）；未重复已有 12 槽（`GetClientRect` / `MessageBoxA` 等）。

### 1.3 静态核对

- `shimShellMigrated()` 里 `if (m == ... && n == ...) return true;` 计数 = **42**，无重复键（12 旧 + 30 新）。
- 未改 `lift_iat.cpp` 的 `kTakeControlImports`；未改 `lift_gen.cpp` / `lift_gen_emit.cpp`；未加测试守卫、未加 `tools/mutate-check.mjs` 条目；未碰 `data/**` / `docs/**` / `corpus/**`。

---

## 2. 已执行命令与读数

### 2.1 前置 / roots provenance

- `node tools/experience.mjs status`（dev）：`INACTIVE`（锁文件不存在）。
- `roots-1332.txt`（`E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt`）：首行注释 `# roots from apps/emulator-lift/aot/closure.txt (main b971d6ec) -- 1,332 inferred roots` + 1,332 个 EA。
- 在 dev 用 `apps/emulator-lift/aot/closure.txt` 提取 EA 对比：closure EAs = 1332、roots EAs = 1332、逐项相等；EA 列表（小写、`\n` 连接）SHA-256 = `ae7c91c8757c9e274a5e700702ded76766b961d23df134d0a16643563910eafd`。⇒ provenance 一致（父级从 `closure.txt` 生成，dev 复核同一集合）。

### 2.2 ON / split=1 configure（成功）

在 `E:\Projects\amayui-re-dev\apps\emulator-lift`：

```powershell
Remove-Item -Force .\out\aot\lift_aot.split.txt
Remove-Item -Force .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj
cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" `
  "-DLIFT_AOT_SPLIT=1"
```

- 结果：exit 0；`Configuring done (18.1s)` / `Generating done (1.6s)`。
- `out/CMakeCache.txt` 实测：
  - `LIFT_AOT_PROTO_DABI:STRING=`
  - `LIFT_AOT_PROTO_DABI_FILE:FILEPATH=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt`
  - `LIFT_AOT_PROTO_DABI_SKIP:BOOL=ON`
  - `LIFT_AOT_SPLIT:STRING=1`
- 日志：`c1/on-configure.log`。

### 2.3 ON / split=1 生成读数（已拿到）

`cmake --build out` 的生成步骤 `[347/491] lift-aot: closure-gate + roots/PE -> out/aot/lift_aot*.ll (split=1) ...` 已完成（日志 `c1/on-build.log`）：

- **`[shim-shell] slots=42`**（`c1/on-build.log:268`）：
  `lift-gen: [shim-shell] slots=42（0051D10C,0051D110,0051D118,0051D11C,0051D130,0051D16C,0051D170,0051D174,0051D178,0051D190,0051D194,0051D1A0,0051D1AC,0051D2C8,0051D330,0051D334,0051D338,0051D33C,0051D340,0051D344,0051D350,0051D354,0051D358,0051D360,0051D378,0051D388,0051D38C,0051D390,0051D394,0051D398,0051D3A0,0051D3A4,0051D3A8,0051D3B4,0051D3C4,0051D3DC,0051D3E8,0051D3F0,0051D3F4,0051D418,0051D41C,0051D450）`
  - ⚠ 该行来自同一次 build 中**非 quiet** 的 generator 调用（`lift-s7-structured` 的小根集模块，同一 PE 导入表 / 同一 allowlist）；产品 `lift-aot` 生成命令带 `--quiet`（见 `out/build.ninja`），所以产品那趟不打印 `slots=` 行。`slots` 是全局 allowlist × 导入表的确定性集合，42 与静态计数一致。
  - 因此 `[shim-shell] sites=` 行也未在产品日志中出现（`--quiet` 抑制）；本轮没有该读数。
- **`proto-dabi: specialized=807 skipped=525 of 1332`**（`c1/on-build.log:547`；重试日志同值）。
- **`proto-dabi:   skip 0x4B92F0 proto-dabi v13 S5: call site 0x4B967B matches no migrated shape ... @ 0x004B967B`**（`c1/on-build.log:815`）—— 首个 fail = `DestroyWindow`（`0x4B967B`）。
- **`proto-dabi:   skip 0x4B99B7 proto-dabi v13 S5: call site 0x4B9A17 matches no migrated shape ... @ 0x004B9A17`**（`c1/on-build.log:816`）—— 首个 fail = `SendMessageA`（`0x4B9A17`），符合 design-review 预期。
- **skip 直方图（525 条）**：
  - `fs:/gs: memory operand` 234
  - `x87` 152
  - `S5: call site` **91**（基线 101，-10）
  - `div/idiv #DE stop` 29
  - `D-D site ... touches canonical before the call` 9
  - `guest atomic RMW (C2 gate)` 4
  - `S5/B: guest-call resume 0x418E00 ... not a dispatchable entry` 1
  - `segment register access is out of scope` 1
  - `non-lock cmpxchg with memory destination` 1
  - `MMX/SSE packed` 1
  - `intrinsic root is out of scope` 1
  - `SSE` 1
  - 合计 525。
- **`proto-dabi-handoff-sites: hook=0 dyn=335 resume-d2d=0 resume-shell=0 resume-du=0 cycle-keep=0 other=0 total=335`**（`c1/on-build.log:1073`）。
- **`lift-gen --check: roots=1332 ... => PASS`**（`c1/on-build.log:1075`）。
- 生成物检查（读 `out/aot/lift_aot.ll`）：`le_hit_4B92F0` = 0、`g_4B92F0` = 0、`le_hit_4B99B7` = 0、`; S5/D dynamic-call @ 4B9A2E` = 0。⇒ `0x4B92F0` / `0x4B99B7` 仍 skip（符合本轮只做 C1 的预期）。

### 2.4 build 失败 / 中止

- 第一次 `cmake --build out`（约 294 s，exit 1）：在 `[333/491] Linking CXX executable tests\lift-sync-call.exe` 失败：
  `The process cannot access the file because it is being used by another process.`（`c1/on-build.log:530`）。
  此前生成步骤已完成（上面读数都来自这次）。
- 重试 `cmake --build out`（约 221 s，exit 1）：在 `tests\lift-aot-audio-flags.exe` 链接失败：
  `Access is denied.`（`c1/on-build-retry.log:615`）。
- 失败特征：都是链接后的 `vcpkg.exe z-applocal --target-binary=...` 步骤（并行链接 test exe 时）对刚生成的 exe / 共享 DLL 的 OS 文件访问冲突；**不是编译错误**，与 `lift_iat.h` 改动无直接关系。单独执行 `cmake --build out --target lift-aot-audio-flags` 一次即 exit 0 成功（`c1/on-build-target-audio-flags.log`）。
- 之后按父级指示尝试 `cmake --build out --parallel 1` 串行化，跑约 1153 s 到 `[188/490]` 时被父级（用户 2026-12-15 01:07 裁决停止 split=1 路线）中止；`c1/on-build-final.log` 末行为 `[188/490] Building CXX object CMakeFiles\lift-guest-call.dir\tests\guest_call.cpp.obj`。
- 中止时 dev `out/` 的部分产物时间戳：`amayui-cli.exe` 2026-12-15 1:05:53、`amayui-core.dll` 1:05:44、`aot/lift_aot.obj` 1:03:21（串行构建已推进到的部分）；**整棵 out 的完整 build 未完成**。

### 2.5 未执行的验证

- **boot-240 指纹**：未跑（按父级 01:07 指示停止 split=1 路线，且 dev out 停在 ON/split=1 半途）。因此 `exit 0` / `stopped @ 00498AE4` / `frames 240` / arena `108595152/108595152/21` / `table misses=0`、`shim-shell-esp-bad=0`、`sync-call` 计数均**未取得**。
- **SAVE10**：未跑（本轮也不作判据）。
- **具名回归 / 测试**：未跑（本轮只改清单/注释；按 AGENTS §18 不跑全量 ctest/pnpm test）。
- **收尾还原 OFF/split=8**：**未执行**；dev `out/` 当前仍是 ON/split=1（`LIFT_AOT_PROTO_DABI=`空、`_FILE=roots-1332.txt`、`_SKIP=ON`、`_SPLIT=1`），按父级安排由父级后续改用 split=8 重配。

---

## 3. 与基线对比表

基线来源：`apps/emulator-lift` HEAD `b971d6ec`，`docs/03-emulator/v13/cjmp/report.md` 与目标态单 `REQ-01M9TJXABC4XETHZWK6X9H229J`（`specialized=797 skipped=535`；skip 直方图 `fs/gs 234 · x87 152 · S5 call site 101 · div/idiv 29 · D-D canonical 9 · atomic 4 · S5/B resume 1 · 其它 5`）。

| 读数 | 基线（b971d6ec） | C1（ON/split=1） | 变化 |
|---|---:|---:|---:|
| `[shim-shell] slots=` | 12 | **42** | +30（符合预期） |
| `proto-dabi: specialized=` | 797 | **807** | +10 |
| `proto-dabi: skipped=` | 535 | **525** | -10 |
| skip `S5: call site` | 101 | **91** | -10 |
| skip `fs:/gs` | 234 | 234 | 0 |
| skip `x87` | 152 | 152 | 0 |
| skip `div/idiv` | 29 | 29 | 0 |
| skip `D-D canonical` | 9 | 9 | 0 |
| skip `guest atomic RMW` | 4 | 4 | 0 |
| skip `S5/B resume` | 1 | 1 | 0 |
| skip 其它 | 5 | 5（segment register access / non-lock cmpxchg / MMX·SSE packed / intrinsic root / SSE） | 0 |
| `skip 0x4B92F0` 首个 fail | `0x4B9373`（PostMessageA） | **`0x4B967B`（DestroyWindow）** | 符合 design-review §5-3 预期 |
| `skip 0x4B99B7` 首个 fail | （未在基线注中给出） | **`0x4B9A17`（SendMessageA）** | 符合 design-review §5-4 预期 |
| `le_hit_4B92F0` | 0 | 0 | 仍 skip（C1 不放行 WndProc） |
| `proto-dabi-handoff-sites dyn=` | （基线未取） | 335 | — |
| boot-240 指纹 | 基准值（见任务） | **未跑** | — |

说明：
- 30 槽里不含 `DestroyWindow` / `ShowWindow` / `SendMessageA`，所以 `0x4B92F0` 仍被 `DestroyWindow` 挡；`0x4B99B7` 仍被 `SendMessageA` 挡。与 design-review「C1 只改清单/注释、不足以让 `0x4B92F0` specialized」一致。
- `0x4B9A02`（GetForegroundWindow）已在槽清单，`0x4B99B7` 首个 fail 因而落在 `0x4B9A17`（SendMessageA）而不是 `0x4B9A02`。

---

## 4. 意外 / `<待核>`

1. **`[shim-shell] slots=` / `sites=` 行的可见性**：产品 `lift-aot` 生成命令带 `--quiet`，所以产品日志没有 `slots=` / `sites=`；`slots=42` 来自同构建中非 quiet 的小根集 generator 调用。若需要产品那趟的直接 `slots=` / `sites=` 读数，可在父级重配 split=8 后从同一条非 quiet generator 调用或去掉 `--quiet` 复核。
2. **build 的 OS 文件访问失败**：并行链接 test exe 时 `vcpkg z-applocal` 报 `The process cannot access the file ...` / `Access is denied`；单 target 重跑成功。是否为并行 `z-applocal` 竞态尚未用受控实验证实（`<待核>`）；与 C1 的 `lift_iat.h` 改动无因果关系（生成已完成且读数为预期）。
3. **split=1 路线被用户裁决停止**：dev `out/` 的 OFF/split=8 还原未做；父级后续会改用 split=8 重配。split=8 下 `specialized/skipped` 与 skip 直方图的读数**尚未取得**（`<待核>`）。
4. **boot-240 / `shim-shell-esp-bad=0` / `sync-call` 计数**：均未跑（`<待核>`）。
5. **`0x4B92F0` 仍 skip**：符合预期；`@lookup_entry(0x4B92F0).kind != 0` 意味着 SAVE10 中 `[sync-call] ⛔ ... EA 004B92F0` 不会因 C1 变绿（design-review §5-8）。
6. **未发现 30 槽中任一实现调 guest / take_control / 写非 EAX 返回通道**：本实现未复核 30 槽 shim 体（依赖 analysis §3 与 design-review §1 的逐槽结论）；实现动作只是按清单加入 `shimShellMigrated`，未改 `lift_iat.cpp` / 发射器。

---

## 5. 未做清单

- 未 commit / push / amend（按任务要求；改动留给父级复审后提交）。
- 未完成 ON/split=1 的**全量** `cmake --build out`（被 OS 文件访问失败 / 父级中止；产品 target 部分产物已更新但整树未完成）。
- 未执行 boot-240 指纹（`--present headless --skip-logo --audio off --max-frames 240 --time-limit 180`）。
- 未执行 SAVE10（本轮不作判据）。
- 未执行收尾还原 OFF/split=8（清 split=1 产物、重 configure + build）。
- 未加测试守卫、未加 `tools/mutate-check.mjs` 条目（按 design-review 结论）。
- 未改 `data/**` / `docs/**` / `corpus/**` / `CMakeLists.txt` / `lift_gen.cpp` / `lift_gen_emit.cpp` / `lift_iat.cpp`。
- 未复核 C2（本轮只做 C1）。
- 未在 main 树构建、未写 main 的 `out` / `out-user`。
