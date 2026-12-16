# C2-S5 · 全部 import 槽入 %ShimOut 壳（S5 call site 归零）

- id: REQ-01M9YK4RE57BMQ0KWMVCJY5J92
- type: req
- status: doing
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- tags: [emulator-lift, aot, coverage, shim]

## 收什么

把 **S5 call site** 归零：全部 310 个 import 槽进 `%ShimOut` 壳（真调用），按槽补壳、⛔ 不按 EA 开特例；最终删 `shimShellMigrated` 显式清单（删符号属 C3 时机）。

## 现状（2026-12-16 只读分析 + 独立复审）

- T0 全分量 `S5 call site = 561`（492 个 `call [绝对 IAT 槽]` + 69 个 `call %reg` 可溯源槽；0 个导入来源的 thunk/静态目标首因）；closure control 的 104 与 all-component closure 的 94 是不同选择口径（t0 的 10 个 S5→eligible 翻转可对账）。
- 48 个已迁名与 310 个 import 48/48 命中；未迁 262 = **251 个机械**（215 implemented + 36 stub）+ **4 个 take_control 真阻塞**（locale/mesh 2 + SEH 2）+ **7 个 `fn == nullptr` SCOPE trap**。
- 剩余 49 个回调 EA 的 16 个 S5 skip 首因全落在 **B1 的 6 个槽**（`GetLocaleInfoA` / `EnterCriticalSection` / `LeaveCriticalSection` / `SetEvent` / `InterlockedIncrement` / `InterlockedDecrement`）；同函数里还有首因之后才暴露的 Leave/SetEvent ⇒ B1 必须 6 槽整批。
- 设计/清单：`.tmp/v13-c2/s5-analysis.md`、`.tmp/v13-c2/s5-slots.tsv`；独立设计复审：`.tmp/v13-c2/s5-design-review.md`（**GO-with-fixes，B1 可开工，无 NO-GO**）。
- 复审核实 B1 六槽：全部 `add` / `Stdcall` / `fast=None` / 不 `take_control` / 不调 guest 回调 / 不依赖 `GuestCallStack`；D 壳与 U 体同走 `invokePrepared`，9 槽/ESP cleanup/`LastError`/EFLAGS 语义一致；`GetLocaleInfoA` 的 `LastError` 在 `ShimState`，不被 40 B 壳覆盖。
- **157/349/24 是 T0 初始首因快照，不是总 S5 降幅**：至少 12 个 B1 根同函数还有非 B1 未迁槽（CloseHandle / ResetEvent / SetFilePointerEx 等），B1 后可能换首因；验收必须重探，⛔ 不写“下降 157”。

## 批次（建议实现顺序）

- **B1** 6 槽（T0 初始首因 157 / closure 9；含全部 16 回调 EA）；无依赖，先做；设计复审已 GO-with-fixes。
- **B2** 其余 implemented 首因槽 88（含 `PeekMessageA`、`EnumFontFamiliesExA`）；至少按槽拆 2 提交，每提交重探（closure 74 只是初始快照）。
- **B4** 36 个 stub 槽；**B3** 121 个其余 implemented 槽；**B5a** 2 个生产者同步槽（依赖 P2/P4）；**B5b** 2 个 SEH 槽（等壳 SEH 出口设计）；**B6/C3** 7 个 SCOPE trap 槽 + 删清单。

## 父级已定边界（含复审修正）

- **B1 scope**：只改 `shimShellMigrated` + 新夹具/CMake/tool；不改 producer/runtime、`protoDabiNeedsCpuReason`、`dabi-fsgs`、`fastShimFor` / 快速路径集合。
- **B6**：7 个 `fn == nullptr` 槽也入壳；trap 的 **stderr** 点名 `module!name`；**不改 `stop_why`**（`trapUnimplemented` 固定写 `"unimplemented import"`，`tests/user32_window.cpp:939` 依赖）；`def == nullptr` 保留 `(lift)`。
- **B5b**：等壳 SEH 出口设计，不阻塞 B1–B4；不改“SEH 仅退出路径 / 显式差异”既有裁决。
- **快速路径**：不改 `fastShimFor`、`clock_direct_sites`、`peek_direct_imports` 的构造与生成期集合；D 覆盖扩大导致运行期 fast-leaf 计数变化按**读数**登记，不作断言；`timeGetTime` / `PeekMessageA` 不顺手改通用路径。
- **30 MiB**（`39c1b7cf`，用户裁决）：每批实测 `--verify-split`/max-part；超限停下交用户裁决，不静默放宽。
- **文档/注释**：修 `docs/03-emulator/residual-api/imports.md` 的 258/43/9 与 `D3DXFrameFind` / `D3DXComputeNormals` 过时行（当前 260 add / 43 stub / 7 unimplemented）；`lift_iat.h` 头部过时判据 ④（“不写 guest 内存”）与 B1 批注；历史 `design-review.md:65` 等加时点注记；CTX 的 1003/329 / boot-240 / SAVE10 指纹 B1 后重登记（CTX 只在交接时重建）。
- **夹具**：新增 `proto-shim-shell` 必须新建带 import 目录的合成 PE，**覆盖全部 6 槽**；不能用 `lift_shim_import` 的合成 `GenStructure` 或假 shim 绕过 PE 名字过滤；顶层无条件注册、缺 clang/node 时 77 skip。B1 前的红是**构建 `lift-proto-shim-shell` target 时生成器 S5 fail（非 0）**，不是 `ctest -R`；77 skip 不能当红证据。
- C3 结构守卫（源码 `shimShellMigrated` / `--proto-dabi` 归零 + 生成期 `shim_shell_slots == import_slots`）；B6 测试断言 **stderr**；默认不加 mutation。`proto-shim-shell` 是构建期合同夹具（§10 三问答不全，按显式要求加）。

## 进展（2026-12-16）

- **B1 done（`465a78c3`）**：`shimShellMigrated` 加且仅加六槽（`GetLocaleInfoA` / `EnterCriticalSection` / `LeaveCriticalSection` / `SetEvent` / `InterlockedIncrement` / `InterlockedDecrement`）；新 `make-shim-pe.mjs` + 6-root `proto-shim-shell` 夹具（真实 PE import directory；6 个 root 运行期全执行，51 checks；删任意一槽构建红）；`lift_iat.h` 判据 ④ 历史化；`imports.md` 改 260 add / 43 stub / 7 unimplemented 并修 D3DX 行；9 条具名 CTest 通过。
- B1 后读数：全分量 7,470/861，S5 435；control 1,152/180，S5 104；B1 首因根 162（direct 153 + call-reg 9）→ 150 eligible、12 转非 B1 S5；control 10 个 closure B1 首因根 → 8 变 D、2 仍 S5；16 回调 EA 全 eligible。ON `max-part=23,826,809 B`、`--verify-split` 与 verifier 8/8、Apple clang 产品构建通过；boot-240/SAVE10 的 stop/arena/misses/sync-call 指纹与 x87 基线一致（`specialized` 1,144→1,152；shim-shell 计数随覆盖变化）。**ON boot/SAVE IR 只实际调用 B1 的 4/6 槽（GetLocaleInfoA、SetEvent 仅定义、无 call site，等 C3）**；夹具层六槽全执行。
- OFF 已还原/重生成，默认 OFF 8 份与改前逐字节一致。CTX 未更新（交接快照，AGENTS §14.6）。
- **B2a done（`ddd68251`）**：按 TSV B2a 规则加 44 槽（22 个 callreg>0 的 B2 行 + `EnumFontFamiliesExA` + 前 21 个 callreg=0 的 B2 行；44 个不同槽、0 重复；B1 六槽保留）；`[shim-shell] slots` 54→98。逐槽审计：44 槽均 `add`/stdcall/fn != nullptr；43 槽无 `take_control`；`PeekMessageA` 是 U 体 fast leaf（构造未改）；`EnumFontFamiliesExA` 的 take_control 只在旧 fallback/非 Normal，ON 哨兵正常路为 Normal；`timeSetEvent` 与 `CreateThread` 的异步 guest 上下文不是本次调用 continuation（后者音频 feeder 登记；若按“任何 guest 回调不许”字面需统一裁决）。生成期 `[IAT call-reg]` 486 / `[Clock direct]` 3 / `[Peek direct]` 1 前后不变。
- B2a 读数：全量 **8,055/276**（target-D 8,053/274）、control **1,251/81**；S5 **493→266 / 116→76**；B2a 首因根全量 269（227 eligible / 42 S5）、control 55（40 / 15）；B2a 槽在改后首因命中 0；剩余 S5 全量 B2 194 / B3 41 / B4 26 / B5b 3 / B6 2，control B2 44 / B3 26 / B4 5 / B5b 1；ON 1,251/81、max-part 24,639,899 B；boot-240/SAVE10 指纹与 C2-7 一致，ON 新增 40 个 closure root、无反向 skip；`PeekMessageA`/`EnumFontFamiliesExA` 在 ON D 体只有定义无壳调用点，`0x45F6C0` 仍 S5 新首因 `CreateFontIndirectA`；OFF 8 份与 C2-7 逐字节一致；具名 CTest 9/9、node 48。**B2b 余 44 槽未做**；B2b/后续让 `0x45F6C0` 变 D 前须先定/接受 EnumFontFamiliesExA 非 Normal 出口与 B5b SEH 壳出口；B5a 依赖 P2/P4、B5b 依赖 SEH 壳、B6 的 7 个 SCOPE trap/C3 仍 open。
- **B2b done（`642f3166`）**：B2 剩余 44 槽中排除 `gdi32!CreateFontIndirectA`（0x0051D038）后加 43 槽；`shimShellMigrated` 98→141（+43/−0，B1/B2a 保留）；43/43 `add`/stdcall/fn、无 take_control/回调；`[IAT call-reg]`486 / `[Clock direct]`3 / `[Peek direct]`1 不变。全量 **8,198/133**（target-D 8,196/131，S5 123）、control **1,275/57**（S5 52）；B2b 首因 189/41 中 143/24 eligible、46/17 仍 S5；B2b 槽改后首因 0。B2 只余 `CreateFontIndirectA`（12/8 首因根），`0x45F6C0` 仍 S5；ON 1,275/57、max-part 24,796,317、boot/SAVE 指纹一致、无 font Redirect/Seh；OFF 8 份与 B2a 逐字节。剩余 S5 全量 **B2 12 / B3 75 / B4 30 / B5b 4 / B6 2**、control B2 8 / B3 34 / B4 8 / B5b 2 / B6 0；B5a 0。**B5b 壳 SEH 出口 / B2 12 仍在未决前置**；B3/B4/B6 与 B5a/B5b/B6/C3 交接见报告。
- **B3 done（`373ad60f`）**：B3 121 槽全部入壳；`shimShellMigrated` 141→262（+121/−0）；121/121 add/stdcall/fn、fast None、无 take_control/回调；`ResumeThread` 音频 feeder 异步上下文已点名。全量 **8,272/59**（target-D 8,270/57，S5 49）、control **1,309/23**（S5 18）；B3 首因 75/34→0/0，0x413DD0 转 B4；剩余 S5 全量 **B2 12 / B3 0 / B4 31 / B5a 0 / B5b 4 / B6 2**，control B2 8 / B4 8 / B5b 2；ON 1,309/23、max-part 25,779,687；boot/SAVE 指纹一致；OFF 8 份与 B2b 逐字节。B5a 0 仅表示当前未暴露（依赖 P2/P4）；B5b 壳 SEH/EnumFont 非 Normal 与 B2 CreateFontIndirectA 仍阻塞；B4/B6 待。
- **B4 done（`03abd911`）**：B4 36 个 `addStub` 槽全部入壳；`shimShellMigrated` 262→298（+36/−0）；36/36 addStub/stdcall/fn、fast None、无 take_control/回调；`ImmAssociateContext` hIMC!=0 条件 trap 保持（同 fn）。全量 **8,303/28**（target-D 8,301/26，S5 18）、control **1,317/15**（S5 10）；B4 首因 31/8→0；剩余 S5 全量 **B2 12 / B4 0 / B5a 0 / B5b 4 / B6 2**，control B2 8 / B5b 2；ON 1,317/15、max-part 25,941,648；boot/SAVE 指纹一致；OFF 8 份与 B3 逐字节；298 壳定义/562 调用点。B6 可独立做；B2 CreateFontIndirectA + B5b 4 仍等壳 SEH 出口设计；B5a 0（P2/P4）。
- **B6 done（`7bfbeaef`）**：B6 7 个 `addUnimplemented` 槽入壳（305）；shell trap 在 `def != nullptr` 传 `def->module`/`def->name`，`def==nullptr` 保留 `(lift)`；`stop_why` 仍固定 `"unimplemented import"`、`stop_kind=Trap`；新顶层 `proto-shim-unimplemented-loud`（7 真实 import、88 checks，旧诊断 14 fails）。全量 **8,305/26**（target-D 8,303/24，S5 16）、control **1,317/15**（S5 10）；B6 首因 2→0（CreateTimerQueue/CreateTimerQueueTimer）；剩余 S5 全量 **B2 12 / B5b 4 / B6 0 / B5a 0**，control B2 8 / B5b 2；ON 1,317/15、max-part 25,941,248；305 壳定义/562 调用点（B6 7 定义 0 调用）；boot/SAVE 指纹一致；OFF 与 B4 逐字节。**B2 CreateFontIndirectA + B5b RaiseException/RtlUnwind 的 16/10 根仍等壳 SEH 出口决定**；B5a 0 依赖 P2/P4；C3 删清单/`shim_shell_slots == import_slots` 未做。
- **SEH 政策 + B2 余 / B5b done（`d5b109ee`）**：用户 2026-12-16 裁决（font 回调 Seh 不是已知业务路径 ⇒ `shimAbort`；SEH 支持只在已知业务路径：WndProc + `RaiseException` / `RtlUnwind`；其余 SEH 直接 abort；不 in-place pump）。`gdi32_font.cpp` 的 `EnumFontFamiliesExA` Seh 改 `shimAbort`（删 `core/seh.h`；无 take_control / `kSehDispatchEa`）；`shimShellMigrated` **305→308**（+3/−0：`CreateFontIndirectA` / `RaiseException` / `RtlUnwind`）；B5b 沿用 D 壳 status3→HANDOFF（无 in-place pump、`stop_why` 不变）。新 pure 守卫 `tools/test/seh-policy-shape.test.mjs`（5 条：`GuestSyncKind::Seh` 引用文件白名单 / 已知路径形状 / font abort / 壳 HANDOFF / self-probe）。探针：全量 **8,321/10**（target-D 8,319/8，S5 **0**）、control **1,327/5**（S5 **0**）；0 反向、`0x45F6C0` skip→eligible；U 仍 4/168、B5a 仍 0；剩余 skip 全量 direct-call 6 / host-hook 2 / deferred-phi 2、control S5/B resume 3 + host-hook 2。ON split=8 `1,327/5`、`--verify-split` max-part **26,142,050 B**（cap 31,457,280）、opt 8/8、`[shim-shell] slots` 308、ON IR 308 壳定义 / 682 调用点；boot-240 / SAVE10 指纹一致、`raise=0`、无 abort / font SEH；OFF 8 份与改前逐字节一致；具名 CTest 17/17、node 53、lift check 绿、requirements 6/6。**SEH-only 边界**：font 的 `Redirect` / `Bail` 未改（非 SEH，`take_control + cpu.eip=r.next`）；`0x45F6C0` 变 D 后由 D 壳按既有 Redirect→HANDOFF 语义收取（接受）；**B5b 的运行期证据 = 源码守卫 + 生成物每槽 1 callsite + 组件级既有 SEH 具名测试，不是 D 体 `%ShimOut` 端到端**（boot/SAVE `raise=0`）；`docs/03-emulator/v13/sync-seh/design.md:347` 的 font 旧行留 C1b-4 清理。**B5a（P2/P4）、C3（删清单 / `shim_shell_slots == import_slots` 结构守卫）仍未做**；C1b-2+3 的 S5 前置已满足（S5 0/0）。
- 残余：夹具只覆盖直接 `[IAT]` 形态（未覆盖真实语料的 call-reg/thunk 形态）；运行期未对其余 6 GPR/EFLAGS 加哨兵；`shimShellMigrated` 只按名字、`ShimDef` ABI 检查靠人工，B2+ 仍须逐槽核 `fn` / `take_control` / `fast` / 回调。

## 判据

- 每批：重探后该批槽不再作为首因；总 S5 按重探值记录（⛔ 不写 157/349/24 为降幅）；16 个回调 EA 中对应的不再以 S5 为首因；`eligible+skipped==requested`；无 WARNING；不写死 48/561/310 进 test。
- 具名回归只跑改动面（`proto-shim-shell` / `lift-shim-outcome` / `sync-call` 等）；B1 后 closure 根可能变 D，ON 的 IR/`max-part`/boot-240/SAVE10 指纹在可构建时实测登记，不预设不变。
- B1 红证据：`cmake --build <out> --target lift-proto-shim-shell` 非 0 且 stderr 含 `proto-dabi v13 S5: call site`；改后绿。

## 不做

- 不改 `aot/closure.txt`、4 个 U 例外、回调专用根/选择清单、`fastShimFor`/快速路径；不按 EA 特判；不把 take_control 槽加“同步可用才走壳”的旁路。
