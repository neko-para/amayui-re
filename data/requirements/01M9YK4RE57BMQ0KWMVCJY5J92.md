# C2-S5 · 全部 import 槽入 %ShimOut 壳（S5 call site 归零）

- id: REQ-01M9YK4RE57BMQ0KWMVCJY5J92
- type: req
- status: doing
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- tags: [emulator-lift, aot, coverage, shim]

## 收什么

把 **S5 call site** 归零：全部 310 个 import 槽进 `%ShimOut` 壳（真调用），按槽补壳、⛔ 不按 EA 开特例；最终删 `shimShellMigrated` 显式清单（删符号属 C3 时机）。

## 现状（2026-12-16 只读分析）

- T0 全分量 `S5 call site = 561`（492 个 `call [绝对 IAT 槽]` + 69 个 `call %reg` 可溯源槽；0 thunk/静态目标首因）；closure control 的 104 是不同选择口径，不可直接对账。
- 48 个已迁名与 310 个 import 48/48 命中；未迁 262 = **251 个机械**（215 implemented + 36 stub）+ **4 个 take_control 真阻塞**（locale/mesh 2 + SEH 2）+ **7 个 `fn == nullptr` SCOPE trap**。
- 剩余 49 个回调 EA 的 16 个 S5 skip 首因全落在 **B1 的 6 个槽**（`GetLocaleInfoA` / `EnterCriticalSection` / `LeaveCriticalSection` / `SetEvent` / `InterlockedIncrement` / `InterlockedDecrement`）；同函数里还有首因之后才暴露的 Leave/SetEvent ⇒ B1 必须 6 槽整批，不能只迁 4 个首因槽。
- 设计/清单（只读工作稿）：`.tmp/v13-c2/s5-analysis.md`、`.tmp/v13-c2/s5-slots.tsv`（稍后入库）。

## 批次（建议实现顺序）

- **B1** 6 槽（首因 157 根 / closure 9；含全部 16 回调 EA）；无依赖，先做。
- **B2** 其余 implemented 首因槽 88（含 `PeekMessageA`、`EnumFontFamiliesExA`）；按模块/首因拆 2 提交（closure 74 指纹风险最大）。
- **B4** 36 个 stub 槽；**B3** 121 个其余 implemented 槽（全槽完整性）；**B5a** 2 个生产者同步槽（依赖 P2/P4）；**B5b** 2 个 SEH 槽（等壳 SEH 出口设计）；**B6/C3** 7 个 SCOPE trap 槽 + 删清单。

## 父级已定边界

- **B6**：7 个 `fn == nullptr` 槽也入壳；壳 trap 必须点名 `module!name`（诊断保留），不保留显式例外。
- **B5b**：等壳 SEH 出口设计，不阻塞 B1–B4；不改“SEH 仅退出路径 / 显式差异”既有裁决。
- **快速路径**：不改 `fastShimFor`、`clock_direct_sites`、`peek_direct_imports` 的构造与生成期集合；D 覆盖扩大导致运行期 fast-leaf 计数变化按**读数**登记，不作断言；`timeGetTime` / `PeekMessageA` 不顺手改通用路径。
- **22 MiB**：每批实测 `--verify-split`/max-part；超限停下交用户裁决，不静默放宽。
- 已知文档偏差：`docs/03-emulator/residual-api/imports.md` 部分段落仍写 258+52 / 9 unimplemented（`D3DXFrameFind`/`D3DXComputeNormals` 已 `add`）；当前源码为 260 add / 43 stub / 7 unimplemented，实施时同步修正，不把旧数字当基线。

## 判据

- 每批：全分量探针该批 S5 首因下降/归零、`eligible+skipped==requested`、无 WARNING；16 个回调 EA 中对应的不再以 S5 为首因；不写死 48/561/310 等当前数字进 test。
- 守卫：新增 `proto-shim-shell` 合成夹具（B1 前 S5 fail 红 → 加槽后绿）；C3 结构守卫（源码 `shimShellMigrated`/`--proto-dabi` 归零 + 生成期 `shim_shell_slots == import_slots`）；B6 trap 点名测试；默认不加 mutation 条目。
- 具名回归只跑改动面（`proto-shim-shell` / `lift-shim-outcome` / `sync-call` 等）；产品 ON 指纹在可构建时按具名 run 登记，不预设不变。

## 不做

- 不改 `aot/closure.txt`、4 个 U 例外、回调专用根/选择清单、`fastShimFor`/快速路径；不按 EA 特判；不把 take_control 槽加“同步可用才走壳”的旁路。
