# emulator-lift · 拆除 lift_one 运行时重解析 + 源码/target 布局重构

- id: REQ-01M90KQJEGZ32MG7AAQG0BEDW3
- type: req
- status: done
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- verify: apps/emulator-lift/tests/atomic_inline.cpp#lift-atomic-inline
- done_reason: 2026-12-05：A 由 lift-atomic-inline 收口（改前红/改后绿；rg @lift_one out/aot = 0；产品 PDB/map 无 lift_one/decodeCached/BlockCache/runFeederGuest/machine/execInsn）。B 的结构裁决与实测见 docs/03-emulator/architecture.md（S0→S3 全走完；产品 target = amayui/amayui-cli/amayui-core，接口层 = win32-shim；core/app/app-config 三个共链中间层已拆）。具名 CTest 10/10、package 28/28、aot-quit-exit 通过；decode 只作诊断。SMC 缺口登记在 REQ-01M7JHTZRJ53W18HM9CFJTPCM6。
- tags: [emulator-lift, architecture, aot, lift-one, refactor]

## 一句话

生成期对每条 guest 指令直接发射语义（inline，或调用按语义命名、参数为已解析操作数的 AOT 辅助函数）；产品运行期不再有“按 EA 解码再执行一条”的第三条路径。同时按职责重排源码与 target：产物按用户裁决命名，取消“生成器与发行产物共链同一个全集库”的归类。

## 背景（可现查；不引用不存在的文档）

- 生成器对不 inline 的指令发 `call i1 @lift_one(ptr, ptr, i32)`；`lift_one` 在运行期用 `Decoder` 重解并 `execInsn`。这是 AOT 承诺之外的第三条执行路径。
- ★ 原文引用的 `docs/03-emulator/architecture.md` 与 `.tmp/arch/design.md` 曾**不存在**（2026-12-04 现查）⇒ 本单已按当前代码重新分析；结构裁决现落 `repo:docs/03-emulator/architecture.md`。
- 事实底稿（scratch，不入库）：`.tmp/arch/survey.md`、`.tmp/arch/atomics.md`。
- 站点怎么查（先按 `AGENTS.md` §12.2 构建）：
  `rg -c 'call i1 @lift_one' apps/emulator-lift/out/aot -g '*.ll'`；
  按 op 聚合：`rg -o '; lift_one @ [0-9A-F]+ \([^)]*\)' …` 后把 op 名分组。⛔ 不把某天数字写死进本单。

## 范围

### A. 拆除 `lift_one`

- 每条指令必须走三者之一：① 直接 inline 发射；② 直接 `call` 按语义命名的 AOT 辅助函数（参数 = 已解析操作数，⛔ 不传 EA 让宿主重解）；③ 生成期响亮失败。
- 当前实际站点集中在 guest 原子族：按 inline 发射 + **C2 闸**落地（`guest_atomic.h` 一份判据；AOT 侧表达成 `kLiftStopAtomic` + `lift_stop`）。⛔ 不因为“静态不可达”删闸。
- `unsupportedReasonOf()` 里非原子形态的分支改生成期 `fail()`（`Invalid` / `Other` 仍走 `lift_stop`）；x87 超越函数延续 `lift_x87_sem`。⛔ 不退回运行时解释。
- 删 `lift_one`、`decode_cache`、`liftOneDecodeCache()`、`--profile` 的 `liftone:` / `liftone-phase:` / `decode-cache:` 三组；`lift_one_sites` 保留为“必须为 0”的生成期后置条件。
- **诊断例外**（用户 2026-12-04 裁决）：decode 出于 diag 可以留在产品（唯一落点 = `core` 的诊断源组），但**执行路径**不得调用；`decode_cache` / `execInsn` / `Machine` / `BlockCache` / `runFeederGuest` 不得进产品。target 必须为此重设计（见 `repo:docs/03-emulator/architecture.md`）。

### B. 源码与 target 重排

- 结构裁决落 `repo:docs/03-emulator/architecture.md`：执行模型边界、分层方向、目录职责、target 归属、S0a→S3 迁移阶段。
- 产物名（用户裁决）：GUI `amayui`（`amayui.exe` / `amayui.app`）· CLI `amayui-cli` · 共享 DLL `amayui-core`；基建里的 Win32 接口层叫 `win32-shim`。
- 取消 `emulator-lift-core` / `emulator-lift-app` / `emulator-lift-app-config`：拆掉 `lift_one` 后产品不再需要执行核心；构建期与产品各用自己的闭包（⛔ 不再有“共链的全集”）。配置归 `entry`，GUI 经 `amayui-core` 导出面使用。
- 分层：`core`（执行核心 + 对象原语 + shim 框架 + 诊断 decode）· `host`（宿主平台）· `win32-obj`（guest 可见对象模型）· `win32-shim`（API 接口层）· `aot` · `entry` · `ui` / `plugin` · `gen` / `interp` / `session`。
- GUI 是产品不是开发工具：只接受 `--user-run` / `--appdata` / `--game-dir`，其余参数 `exit 2`；不暴露全部开关、不做点击 / 截图测试。
- `apps/emulator-lift` 路径本身不改（300+ 需求锚点以它作前缀）；测试 target 与 CTest 名保持 `lift-*`（⛔ 不改 `test-*`），只改命令里引用的产品 target。

## 判据

- 生成物：`rg -c 'call i1 @lift_one' out/aot -g '*.ll'` = 0 且无 `declare i1 @lift_one`；`lift_one_sites` 为 0。
- 执行模型：`lift_abi` 无 `lift_one` / `decodeCached` / `decoder()`；产品 PDB 无 `BlockCache` / `runFeederGuest` / `machine.cpp.obj`；反汇编器只出现在诊断调用点。
- 产品面：`amayui-core` 导出面 = `runApp` + 配置 API（`llvm-readobj --coff-exports`）；两个壳的 static 闭包里没有 `aot` / `host` / `win32-shim` / `exec*`。
- 行为：S0a 的 `lift-atomic-inline` 改前红、改后绿；`lift-ops-diff` / `winmm-no-atomic` 只作回归。e2e 指纹按 `AGENTS.md` §12.6：`exit` / `frames` / `stop @ EA` / arena / `table misses` 逐位相同；`insns` / `lastHash` 不作判据。
- 结构：`docs/03-emulator/architecture.md` §3/§4 与 CMake 声明一致；`emulator-lift-core` / `-app` / `-app-config` 不再存在。
- 构建：目标平台 configure + 具名 target 构建；只跑改动面 CTest，⛔ 不把全量 ctest / `pnpm test` / `pnpm verify` 当门禁（`AGENTS.md` §18）。

## 未做 / 风险

- 站点按 op 聚合后集中在原子族；逐类归属（inline / helper / 硬失败）写进架构文档或派生单，⛔ 不在本单堆表。
- SMC：删 `lift_one` 后那批地址按生成期字节执行，运行期不再自愈；若在具体 EA 上观察到 SMC，开缺陷单，⛔ 不恢复运行时重解析。
- 搬迁分阶段：S0a（inline + 闸）· S0b（删 `lift_one`/`decode_cache`）· S1a（拆库，保留旧名与旧参数）· S1b（改名 + 发行面，同一提交）· S2（目录搬迁 + 锚点/工具白名单，同一提交）· S3（文档收口）。⛔ 不一次性全搬。
- `LIFT_S7_IAT=ON` 档允许 `lift-gen` 链 `win32-shim`（已知例外）；默认档不链，读数登记。
- 删 `--config` / `--no-ui` 后，`tests/gui_config.cpp` 的 ①–⑤ 子进程段删除或改纯模型；`missing-game-dir-before-gpu` / `explicit-font-missing` 两个锚点要同时改到新见证。
