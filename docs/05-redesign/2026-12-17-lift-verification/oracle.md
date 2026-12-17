# oracle — 验收 oracle 核实报告（2026-12-17）

> 范围：只读核对「新 lift 翻译器用什么做差分 / 行为参考」。不改 tracked 文件，不构建产品，不跑全量测试，不 commit，不开子代理。
> 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，无 `dev` worktree）。
> HEAD：`75ba08b72170c202ffb785e9649f5a5af0f8ee4f`（2026-12-17 03:55:11 +0800，`docs: record lift plan audit and prototype validation`）。
> 本文所有「本次读数」日期 = **2026-12-17**（Asia/Shanghai）；历史读数的日期随文注明。标签：`[已核]` = 本次读到代码 / git / 文档 / 机械输出；`[推断]` = 从已核事实推出；`[待核]` = 本次没核到。
> 本报告只列事实、选项、影响，**不替用户裁决**。方案正文不改。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 现在还有什么能执行 guest x86？ | **只有 AOT 产品臂**（`amayui-cli` / `amayui` / `amayui-core`，构建期工具 `emulator-lift-gen` / `-closure`）；解释器 target 已于 2026-11-16 删、解释器库于 2026-12-10 删；其余 `emulator*` 都是脚本级 VM，不执行 x86 指令。 | `apps/emulator-lift/src/CMakeLists.txt:452/528`；`git show b6afe774`、`ab86e249`、`5662585d` |
| 旧解释器还能从 git 恢复吗？ | **源码在历史里完整存在**；但删除分三批（CLI target + 6 条 CLI CTest 11-16、解释器测试/两臂差分 12-09、解释器库/X86 脚手架 12-10）。恢复一个「完整解释器可执行 + 两臂差分」不是一次 revert：需要跨 P1/P2 两棵树合并；并回当前 HEAD 还要重放 4A/4B 的 X86 字段/布局改动。**本次未恢复、未构建**。 | `git cat-file -e` 成功；`b6afe774` 删 `src/main.cpp`（1022 行）+ 6 CLI CTest；`9b01cafe` 删 `ops_diff.cpp`（478）/`x87_diff.cpp`（343）等 15 个解释器测试；`ab86e249` 删 `machine.cpp`（2630）等 |
| `apps/emulator-cxx` 能当 oracle 吗？ | **不能当 guest x86 语义 oracle**。它是按 `data/spec` 重写的**脚本级 VM**（执行 AGE 脚本 opcode，不执行 `AGE.EXE` 机器码）；能作为**引擎级、脚本覆盖范围内**的对照实现，但已冻结、覆盖有限、有已登记的宿主策略偏差。 | `apps/emulator-cxx/src/core/vm.cpp` / `opcode_table.cpp`（无 x86 执行器）；`SCOPE.md` §0–§3；`REQ-01M5SZ3M7GCR0M23RSYBD7GEA5` = dropped |
| 旧 AOT 能否冻结成「测试专用差分参考」？ | **可作「次级差分参考」，不能作独立真值**。它能给出同目标、同 shim 面的另一路执行结果；但它与新方案共享 `X86` 语义源（若新翻译器复用）/ 共享 shim / 共同模型偏差，且缺通用 guest 线程、SMC、host EH 模型，CLI 也拿不到逐函数寄存器状态。 | AGENTS §12.5（共用 `X86` 语义真源）；`src/core/seh.h`；`docs/03-emulator/thread-model-feasibility.md`；`REQ-01M7JHTZRJ53W18HM9CFJTPCM6`；`tests/lift_fn_call.h` |
| 现有验证资产哪些能当新翻译器判据？ | **能当独立期望的**：shim 合同测试（微软文档/规范）、D3DX 像素 oracle、独立数学/标准锚（如 CRC32）、原型里的独立参考、真实存档（兼容性素材）、`emulator-cxx` 对覆盖脚本的引擎行为。**只是旧实现自洽读数的**：旧 AOT 的五项语义指纹、`insns`、`lastHash`、`table misses`、旧 `arena`、旧音频 PCM、旧截图；其中 `stop @` 在 `--max-frames` 下无证明力，逐帧 hash 已删、不可复现。 | `docs/03-emulator/observations.md` OBS-20261115-04 / OBS-20261116-04；AGENTS §12.6；`apps/emulator-lift/README.md` §4.1；`docs/03-emulator/p0b-retired-tests.md` |
| 真机 / Windows / Wine 能否当绝对参考？ | **真 Windows 能提供「外部可观察行为」的真值**（画面 / 存档 / 音频 / 退出路径 / 真实 GDI / 真实 x87），但仓库**没有**可复用的真机自动化 harness；`apps/inspector` 只有重写计划，M7 真机探针已 dropped。macOS arm64 不能原生跑 Win32，必须外部 Wine/CrossOver 类工具（本仓没有；且属于「第三条路线」）。 | `apps/inspector/README.md`（只有文档）；`pnpm tools requirements plan` 的 M7 节点为 dropped；`docs/03-emulator/platform-effort.md` §5.4；`saves/README.md` |
| 需求树里的相关 open/doing 节点？ | 有：`REQ-01M7FRY0M1RH5XCT8XD2MTFTSC`（M-lift-5，判据仍指向已删的 `lift-x87-diff`，**判据已不可执行**）、`REQ-01M7J6D62QFRZC2454GV7CKJDJ`（解释器退役后的 AOT 覆盖缺口，open + 3 子单）、`REQ-01M7JHTZRJ53W18HM9CFJTPCM6`（SMC 静默缺口）、`REQ-01M875NDRETPPNN68VCE3VMCT1`（`--input-plan` 退役）、`REQ-01M7HC1WJ9X0QCQ51Q9F01988W`（交互控制层 open）等。**没有**发现专门为「新 lift 的验收 oracle」开的新节点。 | `node tools/requirements.mjs --list --live --json` 过滤；`git log -1 -- data/requirements/01M7FRY0M1RH5XCT8XD2MTFTSC.md`（2026-11-17）；`grep -rln '05-redesign' data/requirements` 空 |
| 平台覆盖怎么理解？ | 旧 AOT 与 `emulator-cxx` 都有 **windows-x64 / macos-arm64** 预设，且文档里有两端运行读数；但**新方案正文 §0 仍写「宿主：x64」**，与本次用户更正「win x64 与 macOS arm64 同等重要」不一致，需要写进方案/裁决。原型五个区只在 **win32** 跑过。 | `apps/emulator-lift/CMakePresets.json`、`apps/emulator-cxx/CMakePresets.json`；`docs/03-emulator/aot-function-abi-design.md`（mac 12-14 读数）；OBS-20261115-01（win）；五个 prototype REPORT 均 win32 |
| 与审计不一致处？ | ① 审计 §5.1 说「AOT 侧目前只实现了 dsound 线程，其余（DShow/MF/winmm 等）未实现」——**当前 README + 源码显示 winmm 回调线程已是真 `std::thread`**（另有 feeder / mixer），DShow/MF 仍是伪线程。② 方案 §1.7「默认 fenv / 不模拟舍入模式」与 `OBS-20261114-14` 的「47 处 RC=向零必须复现」+ 原型把 `fldcw` 截断序列降 helper 不一致，需澄清。③ 审计 §4 的原型只有 win64，没有 mac 验证。 | 见 §1.6 |

## 1. 逐项核实

### 1.1 当前可执行 / 可参考的全部路径盘点

#### 1.1.1 `apps/emulator-lift`（AOT 产品臂）

- `[已核]` 当前产品 target = `amayui-cli`（CLI 薄壳，`src/entry/main.cpp`）、`amayui`（GUI，`src/entry/gui_main.cpp`）、`amayui-core`（共享 DLL，含生成的 IR）；构建期工具 = `emulator-lift-gen` / `emulator-lift-closure`。命令：
  ```
  grep -n '^add_executable(amayui\|^add_library(amayui-core' apps/emulator-lift/src/CMakeLists.txt
  # 452:add_executable(amayui-cli entry/main.cpp)
  # 528:add_executable(amayui entry/gui_main.cpp gui/config_ui.cpp gui/config_window.cpp)
  ```
- `[已核]` 当前树**没有**解释器可执行 target，也**没有** `src/interp` / `src/session` 目录：`src/` 只有 `aot core entry gen gui host plugin ui win32-obj win32-shim`；当前 CMake 中 `add_executable(emulator-lift …)` 零命中。
- `[已核]` `out/` 是本机 gitignored 生成物（2026-12-16 22:59 的 mac 构建，`RelWithDebInfo`、`LIFT_DEV_CONTROL=ON`、`LIFT_BUILD_TESTS=ON`），里面有 `amayui-cli` / `amayui.app` / `amayui-core.map`，也残留旧名 `emulator-lift-aot` / `emulator-lift-gui`；**旧名残留不是当前 target**。`out-user/` 是用户体验树（AGENTS §12.3，不作开发/harness 目标）。
- `[已核]` 当前 AOT 能执行 guest 机器码的唯一方式：构建期把被 pin 的 PE（`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`，sha256 `1937F086…B134`）抬升成 LLVM IR → 链进 `amayui-core`。运行期没有 guest 解释器；shim 之外只有 lifted IR。证据：AGENTS §12.5、§12.8；`src/CMakeLists.txt` 的 `amayui-core` target；`REQ-01M7HQ57XV66FZQA5ECGHWD71N` 的 done_reason。
- `[已核]` 当前 AOT 的驱动/观测面（对新 oracle 很重要）：
  - `--present headless|window`、`--skip-logo`、`--appdata`、`--max-frames` / `--max-insns` / `--until`（dev-control 档）、`--audio off --audio-dump`、`--dump-frame`、`--present-screenshot`、`--region-log`（需 `--log-level info` 的 readout 面）、`--profile`；
  - **输入**：旧的 `--input-script`（2026-11-16 退役）与 `--input-plan`（2026-11-27 整体退役）都不存在；现行驱动 = JS 插件路由（`scripts/plugins/routes/*.ts`，测试驱动）与 `--control-root` 控制层（`emu-ctl`：pause/sample/screenshot/click/move/resume/global-get/global-set/quit）。证据：`README.md` §4.2c/§4.2d、`docs/03-emulator/control-plane.md`、`CMakeLists.txt:570-581`、`tools/emu-ctl.mjs`。
  - **控制层只在 dev 构建**（`LIFT_DEV_CONTROL=ON`；三个 preset 都显式 ON）；`sample` 给 `paused / frame / insns / clock / script{name,pos,...}`，`global-*` 读写脚本 global，`screenshot` 给 guest 后缓冲；**没有**完整 GPR / x87 / 内存转储。`LIFT_WATCH` / `LIFT_FAULT_DUMP` 是窄诊断面。
- `[已核]` `docs/03-emulator/p0b-retired-tests.md` 明列旧解释器测试删除后的「失去的守卫」；`README` 仍残留 `src/interp/` / `src/session/` 目录描述（文档漂移，不影响当前树事实）。

#### 1.1.2 `apps/emulator-cxx`（按 spec 重写的对照实现）

- `[已核]` 它**不是 guest x86 执行器**：`src/core/` 是 ALF/AGF/LZSS/脚本头/opcode 解码/VM（`vm.cpp` 取指按 opcode 分派，`opcode_table.cpp` 574 条 opcode），`src/boot.cpp` 从根脚本跑 boot；没有 x86 解码器、没有 `X86`/寄存器/guest 栈。它执行的是**脚本 opcode**，不是 `AGE.EXE` 机器码。
- `[已核]` 能执行、能做确定性 headless：`--install`、`--skip-logo`、`--play-headless`、`--input-script`（其自有语法，不等于 lift 的旧 `--input-script`）、`--tick-ms`、`--bmp`、`--dump-footprint`（同输入两次逐字节相同）、`--expect-script` / `--require-script` / `--anchor-script`；README 的覆盖表称已从真实 `SYSTEM4.BIN` 越过 LOGO 影片进入 `TITLE.BIN`（id 21092）。
- `[已核]` 覆盖/偏差（`SCOPE.md`、README）：
  - 已覆盖：启动链到 TITLE、TITLE→Option→CONFIG、设置界面命中/开关/分页、文本层、场景/绘制项/命令档、影片、存档族、输入派发、部分 3D 记录；
  - 显式不做：全屏、摇杆、任意字体（总用 Amayui CN）、GDI 默认不启用（仅 `EMULATOR_CXX_GLYPH_GDI=1` 的 Windows 路径）、离线 bake loader stub、非 Windows 无 GDI 档；主机策略会把字形/基线/字体名行为改掉；
  - `REQ-01M5SZ3M7GCR0M23RSYBD7GEA5` 的 dropped_reason：自 2026-11 起冻结的对照实现，剩余「按 spec 补 cxx / 对齐」全部 dropped，当前实现线 = `apps/emulator-lift`。`AGENTS §11`：仍可执行、可作语义对照，但新功能不落那里；spec 层自 2026-11-10 冻结。
- `[已核]` 平台：`CMakePresets.json` 有 windows-x64 / macos-arm64 / linux-x64；macOS 只开 text（不装 shadercross），默认 FreeType；Windows 可开 GDI 档。out 目录本机有 `out/emulator-cxx` 与 `out/emulator-core-selftest`，`out/CTestTestfile.cmake` 有 210 条 `add_test` 文本（未重跑，本报告不把它当当前注册数结论）。
- `[已核]` **作为 oracle 的边界**：它证明的是「按 spec 的脚本级行为」；不能证明机器码翻译、调用约定、SSA/栈/取地址、x87/SSE、C++ EH/SEH、varargs/alloca、shim ABI 等；且覆盖不含 audio/Live2D/完整 3D，已冻结、不能为新功能补覆盖。它对「引擎语义的理解」是与新翻译器相对独立的**第二实现**，但两者可能共享同一份 spec 的误解；`data/spec` 也不是执行真值。

#### 1.1.3 旧 TS / 其它 app

- `[已核]` `apps/emulator`（TS）：`README.md` 首行明写「⛔ 本目录已废弃：仅作架构参考」；根 `package.json` 仍保留 `emulator` 脚本并可跑 headless（`pnpm emulator --install …`），但它也是**脚本级模型**（`src/model`/`src/vm`），不是 x86；`apps/emulator` 仍在 `pnpm typecheck` 里（只为发现冻结件被改动）；`tools/test-frozen.json` 冻结了大量旧 TS 测试。
- `[已核]` `apps/emulator-new`（TS/Electron/Pixi）：已移出 pnpm workspace（`pnpm-workspace.yaml` 注释：2026-11-25 用户裁决 F2；目录原位保留，node_modules/dist 本机仍在，可手动跑），README 明写「已废弃，只读遗产」；它只读 `data/spec`，也是脚本级 VM，不是 x86。
- `[已核]` `apps/inspector`：**只有 `README.md` 重写计划，没有代码**；负责「真机探针」的 M7 批次在 `pnpm tools requirements plan` 里整个 dropped；旧仓 inspector 没有按新结构迁移。因此本仓没有可用的真机内存探针。
- `[已核]` `apps/workbench`：需求树 + AGE 脚本反汇编的 HTTP/浏览器视图（`server.ts`、`data/requirements` 模型消费），不是执行器。

#### 1.1.4 旧解释器从 git 历史恢复：删了什么、是否完整、代价

删除事实（本次 `git log` / `git show` 独立核对）：

1. **2026-11-16 `b6afe774`（`feat: emu ctl`）**：删除 `apps/emulator-lift/src/main.cpp`（1022 行）与 CMake 的 `add_executable(emulator-lift src/main.cpp)`；同时删 6 条 CLI 级 CTest（`cli-cursor-warp` / `cli-dump-frame` / `cli-time-limit` / `exit-code` / `host-encoding` / `stdout-quiet`）与 `--input-script` 入口。解释器**库**仍在（`src/runtime` 的 `Machine`）。
2. **2026-12-09 `9b01cafe`（P0b 批次 1）**：删除 15 个解释器测试文件，包括 `tests/ops_diff.cpp`（478 行）、`tests/x87_diff.cpp`（343 行）、`tests/conformance.cpp`（256 行）等。`ops_diff` / `x87_diff` 正是「解释器臂 vs lifted 臂逐位差分」的两个旧 oracle；`git show --stat 9b01cafe` 总计 10,331 行删除（含其它文件）。`docs/03-emulator/p0b-retired-tests.md` 逐条登记失去的守卫。
3. **2026-12-10 `ab86e249`（批次 4A）**：删除 `src/interp/{block_cache,exec,exec_control,exec_integer,machine}.{cpp,h}`（`machine.cpp` 2630 行）、`src/session/audio_interp_feeder.*`、`tests/{fixture.h,harness.h}`，以及 4 处相关 CMake/source 引用；`--stat` 20 files、4,863 deletions。
4. **2026-12-10 `5662585d`（批次 4B）**：删 `X86` 上的 `BlockCache` / `BlockCacheHooks` / `cache_hooks` / `Machine* machine` 字段与 helper、`rep_bulk` 开关等；`src/core/x86.h` 179 行变更、`x86.cpp` 84 行删除。这些正是旧 `Machine`/解释器库依赖的脚手架；4A/4B 之后 `X86` 的字段偏移与 `x87_layout.h` 的静态断言也随之改变。
5. **2026-12-10 `ae7aa28f`（4C）**：清理解释器退役注释并登记失去的守卫。

完整性 / 恢复点：

- `[已核]` 所有上述源码都能从 git 对象取出：`git cat-file -e ab86e249^:apps/emulator-lift/src/interp/machine.cpp`、`git cat-file -e b6afe774^:apps/emulator-lift/src/main.cpp` 均成功；`git show` 可读出源码；不是 LFS 指针。**历史内容完整**。
- `[已核]` 两个恢复点不同：
  - **P1 = `b6afe774^`（2026-11-16，afc29c42）**：有旧 `src/main.cpp`（可执行 CLI）和旧解释器库，但目录仍是 `src/runtime/*`，与当前 `src/core|host|win32-shim|...` 结构不同；P1→P2（2026-12-10 `ab86e249^`）之间 `apps/emulator-lift/src` 有 **385 files changed, 73,343 insertions(+), 19,225 deletions(-)** 的漂移（`git diff --stat P1 P2`）。
  - **P2 = `ab86e249^`（2026-12-10，d31f4ef1）**：有最新的解释器库（`machine.cpp` 2630 行等）但**没有** `src/main.cpp`（`git cat-file -e` 失败）；`tests/ops_diff.cpp` / `x87_diff.cpp` 已于 P2 之前的批次 1 删除；`tests/fixture.h` / `harness.h` 仍在 P2，4A 才删。
  - 因此「恢复完整 CLI + 全部两臂差分」要么取 P1 整棵旧树（一个月前的模拟器，不当前），要么取 P2 库 + 从 P1 恢复/改 `main.cpp` + 从批次 1 之前恢复 `ops_diff`/`x87_diff` + 重放 4A/4B 的 `X86` 改动。**这不是一条 revert**。
- `[推断]` 恢复成本：如果只想要一个**不并回当前产品的独立历史快照**（P2 库 + 自己写 driver + 从历史取测试），是「数天–1 周」量级；如果要**可执行 CLI** 或**并回当前 HEAD 共享当前 shim**，还要 `main.cpp` 适配、`X86` 字段/布局改动与当前 AOT 的静态断言/生成物共存，量级升到「1–3 周」；具体取决于「两臂差分」是否也要恢复。**本次没有实际恢复/构建，以上只是量级推断。**
- `[已核]` 用户裁决：解释器 target 2026-11-16 退役、库 2026-12-10 删除；`REQ-01M7HQ57XV66FZQA5ECGHWD71N` 的 done_reason 与 `REQ-01M7J6D62…` 明确把退役代价登记为已知债务。恢复解释器 = 重新打开一个已被用户退役的实现，需显式裁决（不是纯技术选择）。

#### 1.1.5 真机 / Windows / Wine

- `[已核]` 目标执行源是 **PE32 x86** 的 `AGE.EXE`（拆壳件），是 Win32 程序；真实 Windows 上可以运行（本仓用户设备/存档有真机来源线索），但仓库没有把它接成自动 oracle。
- `[已核]` 仓库里没有 Wine 集成/工具：`grep` 只在 `README.md` §1.1、`docs/03-emulator/platform-effort.md` §5.4、`docs/plan-m1-cpu-base.md` 等**设计/路线说明**里出现 Wine；`app/emulator-lift/src`、`tools/` 没有 Wine 执行路径。`platform-effort.md` §5.4 把「用 Wine 系组件跑 Windows 二进制」列为**第三条路线**，与「机械翻译 + 自写 shim」分开；`apps/emulator-lift/README.md` §1.1 也明说不能把 Wine 的 DLL 当 shim。
- `[已核]` 真机探针：`apps/inspector` 只有重写计划；M7 真机探针批次（`REQ-01M3TCZ5A0D5ZYZQS47DZW2S3X` 及其子节点）在 plan 中是 dropped。旧 inspector 没有迁移。
- `[已核]` 仓库有**历史一次性真机/原生 x86-32 探针**的读数，但代码未入库：`docs/03-emulator/observations.md` OBS-20261114-14（Windows x64 本机 MSVC 编的 **x86-32** harness，真 x87 指令 + 真 `fldcw`，`.tmp/irshape/x87/`，不链接模拟器；测定 CW PC=53、47 处 RC=向零等）；`src/core/seh.cpp` 注释记 2026-11-14 本机 x86-32 原生探针（NONCONTINUABLE 行为）。它们是**语义取证**，不是可重复运行的验收 harness。
- `[已核]` 真机能提供的 oracle 类型：
  - 外部可见行为：画面（真 GDI/D3D9/D3DX）、存档、音频、输入、退出/崩溃/异常路径；
  - 特定语义：真 x87（80 位 / CW / 异常）、真 Win32 API/GDI/D3D9 接口合同、真平台时序；
  - **不能**提供：新翻译器的内部 host 函数/ABI 状态、逐函数 C++ 语义；旧 inspector（若重建）读的是旧引擎解释器的 `this`/全局表，与新方案没有 guest `X86`/解释器实例的结构不匹配。
- `[待核]` macOS arm64 上跑真机参考需要 Wine/CrossOver 类工具（外加 Rosetta/FEX 等 x86 兼容层），本仓没有已验证配置；32 位 Win32 程序在 Apple Silicon + Wine 的具体可行性未在本仓测试。Windows 上原程序可直接运行，但需要安装树、真实输入驱动；没有仓库内自动化，且时序/GPU/字体不保证确定。
- `[推断]` 因此真机是「外部行为真值」，不是「函数级语义 oracle」；成本主要在设备/安装/自动化/差异判定，不在写 C++。

### 1.2 现有验证资产：哪些可比较、哪些只是旧实现自洽

#### 1.2.1 资产盘点

| 资产 | 现状（本次核对） | 可作新翻译器判据？ |
|---|---|---|
| `docs/03-emulator/observations.md` 的读数 | 2026-11-14～12-14 的旧 AOT / 旧解释器 / 真机读数；OBS-20261115-04（20 次运行五项指纹逐位相同）、OBS-20261116-04（`region` 三数稳定且随屏而变；`stop @` 在 `--max-frames` 下无证明力；`lastHash` 不稳定）、OBS-20261115-01（AOT 跑 3000 帧到 TITLE）等 | 作**历史参照 / 回归回归读数**；多数是旧实现自洽，不能当新实现「正确」的证明。`region` 是稳定、随屏而变的**旧实现屏幕读数**，可作屏幕级差分的候选，但依赖旧分配器布局。 |
| AGENTS §12.6 语义指纹 | `exit` + `frames` + `stop @ EA` + arena 三元组 + `table misses` **逐位相同**；`insns` 抖动不作判据；逐帧 hash 已删 | **旧 AOT 的自洽门**。新方案的 model 没有 `table misses`（入口派发表不存在）、`frames`/`stop` 定义会变、arena 布局/宿主栈会变；不可直接复用。 |
| `lastHash` / 逐帧 `hash` | OBS-20261116-04：4 次 run 每次不同；OBS-20261115-01：帧 2 起逐帧 hash 跨 run 不同；AGENTS §12.6：逐帧整帧 hash 已删（2026-12-10） | **不能作判据**。仅曾用于第一帧 / 同 run 内对照（OBS-20261115-01 的 frame 1 与解释器臂 fnv 相同是历史特例，不是普遍可复现性）。 |
| `stop @ EA` | OBS-20261116-04：`--max-frames` 下恒同（`00498AE4`，停在 Present 桩，与画面无关）⇒ 无证明力 | **不能单独作行为判据**；可作为「是否走到某停点」的粗读数，且新方案停点语义会变。 |
| `--dump-frame` / `--present-screenshot` | 旧 AOT 提供 guest 前/后缓冲 BMP、窗口截图；README §4.1：「BMP 只是当前实现的零依赖格式；不声称等于真机像素」；GPU 逐像素黄金图守卫（`golden-image`/`golden-image-compare`）已按用户裁决移除 | 只能作**诊断/同条件差分**，不能当像素真值；受 GPU 驱动/时钟相位/字体影响。 |
| `region` 三数（`--region-log`） | OBS-20261116-04：`in_use / surfaces / heap_blocks` 同一命令多次逐位相同，且随屏而变；用法是 `--present headless --skip-logo --max-frames 400 --appdata <新鲜> --region-log`，两侧都必须带 | **候选屏幕级差分读数**；是旧 shim/allocator 的产物，不能跨分配器模型直接比；mac 端的稳定性未测（OBS 是 win32）。 |
| 旧音频 PCM（`--audio off --audio-dump`） | README §4.4 称「离线 PCM（确定性）」；`docs/audio-implementation.md` 是音频真源；`--audio=virtual` 已删 | 若新翻译器沿用同一音频/解码链，可作**波形差分**；它验证音频 shim/解码，不证明机器码翻译；跨平台/跨构建未证。 |
| `saves/` | 用户维护的复现素材；README 说 `.DAT`/`.STH` 成对、复制进私有 appdata；`observations.md` 有「真机容器」线索，但 README 未逐条标来源 | 可作**输入/兼容性**素材（加载、存档往返、屏幕状态）；不能当机器码语义真值，也不能全部视为真机输出。 |
| CTest（pure） | 186 处 `add_test(` 文本注册（含条件分支），12 处用 `$<TARGET_FILE:amayui-cli>`；`LIFT_STRESS` 才注册真游戏压力档；`tools/trusted.json` 当前 `{}`（没有子系统被 disable） | **shim 合同 / 纯逻辑**的独立期望（微软文档/公开规范）可移植给新 shim；多数不覆盖机器码翻译。 |
| D3DX 像素 oracle（`tests/d3dx9_effect.cpp` 等） | 用已知纹理 + Alpha 0/0.5/1 的逐通道期望（像素 oracle，含 GPU RTT 读回）；与 `golden-image` 那种整帧黄金图不同 | 可验证**渲染 shim 数学合同**；不验证 x86 指令翻译，且依赖 GPU。 |
| `tests/lift_ir_proto.cpp` 等 AOT 功能夹具 | 例如 `sub_436D00` 真字节 370 B 的外部锚 `EAX=0xCBF43926`（CRC-32/ISO-HDLC 标准值），不是从本仓 run 抄的；`tests/ir/*.ll` 是手写 golden（语法/形状参照） | **独立外部锚**的思想可复用：新翻译器可对已知算法/标准值做函数级 harness；它当前测的是旧 AOT 生成物，不是新翻译器。 |
| `tests/lift_fn_call.h` + `tests/fake_x86.h` | 测试专用适配器：`callLifted(fn, regs, mem, ea, cpu)` 把 `LiftRegs`/`X86` 映到旧 AOT `LiftFn`；`proto_x87_lifted.cpp` 用生成的 `g_401000...` 直接调；`fake_x86.h` 提供 `BareFixture` | 可直接作为**旧 AOT 函数级参考的调用胶水**的起点；但新翻译器是 host ABI 函数（无 `X86`），需新适配器。 |
| 已删的 `ops_diff.cpp` / `x87_diff.cpp` | 2026-12-09 删除；原先每个站点从同一受控状态出发，解释器臂 vs lifted 臂逐位比 8 GPR / EFLAGS / x87 槽 / top / tag / 状态字 / 控制字 / XMM / 内存；`x87_diff` 22 个真实 x87 站点；`ops_diff` 覆盖整数/字符串/MMX/SSE/原子等 | **旧项目曾有的唯一逐函数/逐指令级 oracle 模板**；内容在 git 历史（`9b01cafe^`）；当前没有对应 harness。可用于评估恢复成本，而不是现成判据。 |
| 审计五个 prototype 报告 | 2026-12-17 win32 手写 lowering + 独立检查；`system-lib` 135 checks（与 host `memset`/`sqrt`/独立 reference 比）、`render-math-audio` 100 checks（与 host `sqrt`/`atan2`/`cos` 等及硬编码位模式比）、`io-control` 135 checks、`eh-seh` 68 checks、`threads-dynamic` 5 组；**源码/脚本/构建物未入库**（报告自述） | **函数级 harness 的可行性证据**和部分期望值来源；不是可重跑 oracle。五个都只 win32；没有 mac。 |
| `emulator-cxx` 输出 | README：boot→TITLE、headless、脚本化输入、BMP/足迹；`--dump-footprint` 同输入逐字节相同；`REQ` dropped | 覆盖范围内的**独立脚本级实现**；不能给机器码/ABI/EH 语义；已冻结、不可扩展。 |
| 真机/原生探针 | 历史一次性 .tmp 探针（OBS-20261114-14、`seh.cpp` 注释）；没有可重跑 harness；`apps/inspector` 只有计划 | 真外部真值；需要另建自动化，Windows-only，mac 需外部 Wine。 |

- `[已核]` **「golden」字样现有资产**：`git ls-files | grep -i golden` 只见 `tests/ir/roots_golden.txt`（闭包 / 根清单）、`docs/03-emulator/v13/.../review-golden.log` 等历史日志与少数手写 `tests/ir/*.ll`（IR 形状 golden）；**没有**可作为新翻译器行为整帧/全状态黄金输出的入库件。旧 GPU 整帧守卫 `golden-image` / `golden-image-compare` 已被移除（`apps/emulator-lift/README.md` §4.1），逐帧 hash 已删（AGENTS §12.6）。旧 node 测试方面，`tools/test-frozen.json` 冻结的是旧 `emulator-*` / `emulator-new-*` 测试（永久不跑），不是可复用的新翻译器 oracle；`apps/emulator-cxx` 的 node 测试与 C++ selftest 仍存在但绑定其脚本级实现。

#### 1.2.2 哪些只是「旧实现自洽读数」

- `[已核]` AGENTS §12.6 的「语义指纹」是**旧 AOT 内部的回归门**：它证明同一实现改动前后没有变（在相同构型下），不证明相对真机/C++ 语义正确。OBS-20261115-04 的 20 次相同只证明旧 AOT 在 `--max-frames 300` 下结构读数稳定；OBS-20261116-04 进一步说明 `lastHash` 不稳定、`stop @` 在 `--max-frames` 下无证明力、只有 `region` 三数是随屏而变的稳定读数。
- `[已核]` `insns` 有约 0.2% 墙钟抖动（OBS-20261115-04），明确不作判据；`table misses` 是旧入口派发表的计数，新模型的「函数地址表 miss」不是同一个量；`arena` 三元组（surface arena）是旧 shim 分配器的自洽读数，新方案改栈/arena 后不能直接比。
- `[已核]` 旧 `audit §5.2` / `review-r1 §7` 也把「旧解释器」列为不可用、把「旧 AOT 的 exit/stop 指纹、arena 三元组」列为**谨慎复用**；本次核实与该判断一致，并补充了 `stop @` 无证明力、`lastHash` 不稳定、旧两臂差分已删。
- `[已核]` `ops_diff` / `x87_diff` 当年也是「解释器臂 vs lifted 臂」的**模型内**差分，不是对真机/C++ 标准的证明；`x87_diff` 头注明说「绿只证明生成代码 == 解释器模型，模型本身与真机的偏差见 `fpu_bridge.h`」。所以恢复旧解释器也只能得到「模型内逐位」，不是绝对真值。

#### 1.2.3 旧 AOT / 旧解释器与新方案语义差异会怎样影响比较

- **x87 精度** `[已核]`：旧解释器与旧 AOT 已经在 2026-11-15 的 D49 采用 **double 模型**（`X87State::regs` 从 `extF80` 改为 `double regs[8]`；`x87_diff` 的注释明说「不追 80 位逐位一致」；OBS-20261115-06）。因此「新方案统一 double」与旧 AOT 在**数值精度**上不是新增差异；但旧 AOT 还建模 x87 **控制字/状态字/top/tag**（`x87_diff` 逐位比这些），而方案 §1.7 写「使用默认 fenv（不模拟舍入模式/FP 异常标志）」。`OBS-20261114-14` 的真实 x86-32 x87 实验又明确硬约束：`0x4C8D00` 等场景有 47 处 `or reg,0C00h`（只改 RC=向零）必须复现、绝不能把 PC 当 64 位；原型正是把 `fldcw` 截断序列降成 helper。⇒ **比较时必须区分**：在默认 CW/默认舍入下的算数值可作比较；控制字、RC、状态字、异常位、NaN payload、80 位指数范围、超越函数站点不能逐位当新方案必须实现的目标（部分是对真机也不同的近似）。方案正文的「不模拟舍入模式」需要澄清为「不保留 per-thread 控制字状态，但 47 处 RC=向零的可见效果由 helper 复现 / 或显式接受偏差」，否则与旧 AOT / 真机无法对齐（见 §1.6）。
- **EFLAGS / x87 状态位精确性** `[已核]`：旧两臂差分比较全部 EFLAGS（`ops_diff` / `x87_diff` 注释）；新方案只承诺 C++ 可见语义、按需 SSA。⇒ 旧差分的 flags 位、x87 状态字、tag/top 逐位比较**不能直接继承**；只能比较 C++ 可见结果（返回值、guest 内存/对象、catch 结果）。
- **栈/ESP/EBP/arena** `[已核]`：旧 AOT 有 guest ESP/EBP/X86 guest 栈（`layout.stack_top`）；新方案 §1.3 要「host 栈在 4G arena，翻译后不存在 guest ESP/EBP 状态，只有取址对象物化」。⇒ 旧 AOT 的 ESP 值、栈内存布局、arena 地址/分配、`arena` 三数都不能逐字段比；函数级比较需只比返回值/guest 对象/内存副作用，且取址对象的位置需按新方案重新定义。
- **C++ EH / SEH** `[已核]`：旧 AOT 的 host 层只实现 `RaiseException` / `RtlUnwind` 两个 OS 原语的状态机（`src/core/seh.h`、`seh.cpp`），C++ EH 的 `FuncInfo`/TryBlockMap/RTTI/catch 对象拷贝由 **guest CRT 自己执行**；旧 AOT 不把 `___CxxFrameHandler3` 当宿主展开器。新方案 §1.6 要把 guest `throw`/catch/cleanup 翻译成宿主 C++ 异常/landing pad，**不再翻译 guest EH 运行时**。⇒ 旧 AOT 与旧解释器对 EH 函数/CRT 的逐函数结果**不能**作为新方案的函数级目标；只有「最终 catch/退出/析构结果」这类外部行为可比较；新方案的 host EH 机制没有旧 AOT 对应物。
- **函数边界 / 入口** `[已核]`：旧 AOT 是 root / component / 入口派发模型，支持从中段入口派发；新方案 §1.5 按真正函数边界、函数地址表，跳到函数中段（EH landing pad 之外）应 abort。⇒ 旧 AOT 的入口表/root 结果、对任意 EA 的 `--until`/函数级调用不能直接映射；新方案需要新的函数地址表校验与 abort 语义；旧函数 chunk 可能不属于新函数边界。
- **shim / COM / 平台** `[已核]`：旧 AOT 的 shim 是 `ShimFn(X86&, ShimCall&)` 形态，用 guest 栈/`X86`；新方案 §1.10 要 host ABI 的 shim、32 位 handle、guest 内存 helper。旧 shim 的**代码**不能原样复用；但旧 shim 的**Win32 合同测试**（按微软文档）可作为新 shim 的期望。若新旧 shim 实现不同，旧 AOT 与新翻译器的差异可能来自 shim，不是翻译。
- **线程** `[已核]`：旧 AOT 目前有主线程 + 音频 feeder/mixer + winmm 回调真线程；guest `CreateThread` 的通用服务线程（DShow/MF 等）仍是伪线程，TSO 未建模（README §2.5、`thread-model-feasibility.md`）。新方案 §1.4 以「目标只有唯一简单线程」为前提，但审计 §5.1/用户裁决要求真线程清单；⇒ 旧 AOT **不能**作为新方案通用线程/TSO/DShow/MF 路径的行为 oracle；它能覆盖的只是旧 AOT 已实现的那几条线程路径。
- **SMC** `[已核]`：旧 AOT 的 `lift_note_write` 是 no-op；guest 改写已发射代码页后仍执行旧 IR（open S2 bug `REQ-01M7JHTZRJ53W18HM9CFJTPCM6`）。新方案 §0 明确不要求模拟自修改代码，遇到不支持形态 abort。⇒ 两者在 SMC 上的行为模型不同（旧 AOT 静默旧 IR，新方案应响亮停/abort）；不能拿旧 AOT 的 SMC 结果当目标。

### 1.3 旧 AOT 作为「测试专用差分参考」的可行性

#### 1.3.1 冻结/运行形态

- `[已核]` 旧 AOT 当前是**在维护**的产品（HEAD 之后仍有 276 个提交、大量 active 需求），不是冻结件；若要作参考，必须 pin 源码提交 + PE sha（当前 pin `1937F086…B134`）+ 工具链（vcpkg / clang / CMake preset）+ 输入脚本/路由 + 构建配置。单冻结二进制也可，但要为 win x64 与 macOS arm64 各留一份构建，并记录 `exe_sha256`/构建形状；否则「哪一份旧 AOT」是隐变量。
- `[已核]` 当前可运行面：`--present headless`、`--skip-logo`、`--appdata <每次全新>`、`--max-frames` / `--max-insns` / `--until`、`--audio off`；输入用 **JS 插件路由**（如 `scripts/plugins/routes/quit-at-title.ts`、`scenario-*.ts`）或控制层 `click`/`move`/`resume`，**不是**已退役的 `--input-script` / `--input-plan`。`aot-quit-exit` CTest 就是「TITLE 门 + click + guest 自己的退出路径」的例子（README / CMake 570-581）。
- `[已核]` 确定性：同一构建/同一呈现档/同一输入下，`exit / frames / stop @ EA / arena 三数 / table misses` 有 20 次逐位相同的历史读数（OBS-20261115-04，win32，`--max-frames 300`）；`region` 三数 13 次稳定且随屏而变（OBS-20261116-04，win32，`--max-frames 400`，带 `--region-log`）。但 `insns` 有 ~0.22% 抖动、`lastHash` / 逐帧 hash 不稳定、`--time-limit` 下 stop EA 不稳定；`docs/03-emulator/measurement.md` 头注（2026-11-27）更明确「同一条命令跑两次的 `insns` / trace / 状态 hash 不承诺相同；跨次可比的判据只用输入清单与计数器，不用逐字节相同」。⇒ **只能对粗结构/输入清单/计数器做稳定比较；不能对逐帧内容/全状态做「逐位相同」要求**。两处文档口径的颗粒度见 §1.6。
- `[已核]` 观测能力：`--control-root` + `emu-ctl` 的 `sample` 给 `paused_at`、`frame`、`insns`、`clock.guest_ms`、`script{name,pos,pos_dwords,header_len,...}`；`global-get` / `global-set` 读写脚本 global；`screenshot` 给冻结的 guest 后缓冲；`--region-log` 给区域表；`LIFT_WATCH`/`LIFT_FAULT_DUMP` 给窄写/故障转储。**没有** GPR/x87/XMM/任意内存快照的远程接口；`sample` 不是 CPU 状态。
- `[已核]` 函数级接口：旧 AOT 的生成物 `LiftFn = fn(cpu, mem, ea)` 在测试里可直接调用（`tests/lift_fn_call.h`），但这需要把旧 AOT 的生成对象与测试链在一起；CLI 没有「按 EA 调单函数」的开关。`tests/lift_ir_proto.cpp` 手写 golden、`tests/proto_x87_lifted.cpp` 合成 PE 给生成物做函数级断言，证明这种 harness **可行**；但它当前测的是旧 AOT 自己的生成物，不是新翻译器。

#### 1.3.2 旧 AOT 当前缺的能力 / 不能覆盖的面

- `[已核]` 线程：主线程 + 音频 feeder + mixer + winmm 回调是宿主线程；guest `CreateThread` 通用服务线程（DShow 读文件、MF 回调）仍是伪线程；x86 TSO 没有全局软模拟；winmm 线程也有 C1–C4 限制（README §2.5、`thread-model-feasibility.md`、`winmm/design.md`）。**审计 §5.1 的「只有 dsound」与当前代码不一致，见 §1.6**。
- `[已核]` 图形/视频：有 D3D9/DDraw/D3DX/DShow 纹理影片；不做 MF/EVR/DXVA2、窗口影片族、影片音频；D3D9 点/线等还有未取证像素口径（`REQ-01M7ZFEVQP8YNSN46Z3GT0P516` open）。
- `[已核]` 异常：只做 guest `RaiseException`/`RtlUnwind` + guest CRT 自己展开；不做 VEH / 未处理异常过滤器 / `RtlUnwindEx` / `NtContinue` / 第二次派发；没有 host C++ EH 翻译模型。
- `[已核]` SMC：`lift_note_write` no-op（open S2）。
- `[已核]` CLI 缺口：`--font`/`--font-engine-name` 随解释器退役被删（`REQ-01M7Q9D7NMFVKAN4PY57B5Y5MM` open）；`--report`/`--lst`/native override 按用户裁决退役；`--input-script`/`--input-plan` 退役。
- `[已核]` 覆盖范围：AOT 只对当前 `aot/closure.txt` 的 roots 生成 IR（历史统计从 3,377→1,332 roots 等）；不在闭包内的函数没有 lifted 代码；语料/执行源 `0x450000+` 段 raw bytes 缺失（M-lift-5 / `x87_roots.txt` 说明），这些站点连旧 AOT/旧解释器都没有逐位差分证据。⇒ 旧 AOT 只能覆盖它已生成的子集，不能当全程序 3,810 个函数的完备参考。

#### 1.3.3 作为 oracle 的盲区

- `[已核]` **共同语义源**：AGENTS §12.5 明说旧 AOT 生成物与旧解释器共用同一个 `X86` 语义真源；旧 `ops_diff` / `x87_diff` 是「生成物 vs 解释器」的差分，不是 vs 真机。新方案若复用 `src/core` 的 decode / x86 helper（尚未在方案里决定），则新旧共同误解/bug 不会被差分发现。即使新方案重写 decode，旧 AOT 和新方案都依赖同一份 `.lst`/PE、同一套 shim 合同和同一批文档。
- `[已核]` **共同 shim/平台面**：旧 AOT 的 shim 是新方案要重写/迁移的对象；如果新 shim 沿用旧 shim 的 Win32 语义，共享 bug；若新 shim 重写，旧 AOT 差异会混入 shim 变化，不能直接归因到翻译。
- `[已核]` **旧 AOT 自身 bug**：SMC 静默旧 IR、通用线程缺失、无 TSO、仅有条件支持的 DShow/MF、SEH 限制、D3D9 像素口径未定、`--font` 缺失等；把旧 AOT 当 oracle，会把这些行为当成「正确」。
- `[已核]` **模型偏差**：旧 AOT 的 double x87 / 字体 Amayui 替换 / 平台 shim 近似（见 §1.2.3）；真实 80 位、真 GDI、真 D3D 不由它代表。
- `[已核]` **观测不到内部状态**：CLI 无法给逐函数寄存器/内存；控制层只有 script 位置/global/截图；要做函数级差分必须新增链接测试，且新翻译器 host ABI 与旧 AOT `X86` 状态不同，需要适配层。
- `[已核]` **平台/时间**：旧 AOT 的稳定读数来自 win32 历史（OBS），macOS 有 AOT 运行读数但「region / 稳定指纹」的跨平台一致性未做；墙钟驱动使逐帧内容/insns 不稳定；老结果不能直接跨构建/跨平台比。
- `[已核]` **语料范围**：`0x450000+` 的 raw bytes 缺失（M-lift-5 的记录）；即使新方案也执行同一 PE，无法从旧 AOT 得到这些站点的行为参考；真机可以补齐，但需要外部真机。

### 1.4 选项清单（事实 / 影响；不裁决）

> 说明：选项 a–f 与审计 §5.2 / review-r1 F15 的清单对应；下面「能证明/不能证明」只按**当前仓库事实**给，不替用户选。

| 选项 | 能证明什么 | 不能证明什么 | 代价 / 维护 | 风险 | win x64 | macos arm64 |
|---|---|---|---|---|---|---|
| **a. 冻结当前 AOT 为测试专用差分参考** | 同一输入下，新翻译器与旧模型在当前 AOT 支持的子集内产生一致的外部/结构行为；能抓住新翻译器相对旧模型的 lowering 回归；CLI/控制层/现有资产可用 | 不能证明相对真机/C++ 标准的真值；共享 `X86`/shim/模型偏差；无完整逐函数状态；旧 AOT 缺的线程/EH/SMC 面；非独立第二实现 | 冻结源码+PE+工具链+路由+两平台构建；需要差分 runner；现有 CLI 可变读；成本低–中；冻结后不随新功能修 | 把旧 bug 当正确；新旧共同误解；平台/时钟差异；旧 AOT 活跃开发导致「冻结哪一版」风险 | 有现成 preset / 历史读数；需 pin 构建 | 有 preset / 12-14 等读数；需 pin 构建并单独做 region/差异验证 |
| **b. 从 git 恢复解释器作测试专用参考** | 逐函数/逐指令可从同一受控状态起跑，能比较完整 GPR/EFLAGS/x87/内存（旧模型）；旧 `ops_diff`/`x87_diff` 是可复用模板；比旧 AOT 更适合函数级 harness | 仍是旧模型（double x87、同一 `X86` 语义源）；不等于真机/C++ 标准；没有新 host ABI/EH/真线程；旧快照不与当前 shim 同步 | 源码在 git 完整；需 `main.cpp`（1022 行）+ 库（6 文件 4,176 行）+ fixture/harness + 两臂测试 + X86 4A/4B 改动；P1→P2 385 files/73k 行漂移；数天–数周；还需用户重开退役裁决 | 重新引入被退役实现；维护/构建；旧测试与新代码不兼容；两臂测试的旧 AOT 版本也需 pin | 历史 CMake presets 支持 [推断]；当前无构建 | 历史 CMake presets 支持 [推断]；当前无构建；恢复后需验证 |
| **c. 用 `emulator-cxx` / spec 级期望** | 覆盖范围内，独立第二实现对引擎脚本行为的期望（TITLE/option/config/text/save 等）；headless 确定性；可做引擎级差分；两平台可用 | 不执行 guest x86；不证明指令/ABI/栈/EH/x87/函数级；音频/Live2D/完整 3D 缺口；已冻结；spec 只是静态规范，不是执行真值 | 已有可执行、已有测试；维护冻结；要扩展就违反 dropped/冻结口径；成本低（用现有） | cxx 与 spec 共享误解；宿主策略（字体/字形）偏差；不会发现翻译器对机器码的错译 | 有 preset/out；GDI 仅 Windows | 有 preset/out；无 GDI，默认 FT；需确认安装与像素差异 |
| **d. 函数级 harness（审计原型路线：逐函数输入/输出）** | 对选定函数，翻译形态/结果与独立参考（host 库、标准值、手写期望、真机探针）相符；能抓具体 lowering 错误；原型已示范并给出一批期望；可用于新翻译器回归 | 不覆盖未选函数、整程序路径、长链/环境；若用旧 AOT 当参考则回到 a 的共同偏差；不证明模型本身正确 | 原型只 win32、源码未入库、手工；逐函数成本线性；可结合合成 PE/标准值；低–中（按覆盖面） | 只测到代表性函数；硬编码期望/覆盖率偏差；需要持续维护；原型不可复跑 | 原型已跑；可扩展 | 需重新编译/重跑；审计未做（只有 win32 报告） |
| **e. 真机 / Windows / Wine 参考** | 外部可观察行为真值：真 x87/GDI/D3D9、画面/存档/音频/退出/异常路径；可验证我们的 shim/引擎语义假设；有真机存档素材 | 不给内部 C++/ABI/逐函数状态；无自动化 harness；真机不是每台设备都有；Wine 是不同平台层、不是真 Windows；Windows-only 本体 | 需要 Windows + 安装 + 输入/比较工具；仓库无自动化探针（inspector 只有计划）；macOS 需外部 Wine/CrossOver（未验证）；成本高/运维重 | 非确定性；许可/平台差异；不能进 mac-only 流程；旧 inspector 不适用新翻译器；外部依赖 | 可运行原程序；需建自动化 | 不能原生；Wine/CrossOver 可行性 [待核]；无仓库工具 |
| **f. 新写参考执行器（test-only）** | 可在选定语义模型下提供逐指令/逐函数完整状态参考；可控、可覆盖旧 AOT 缺的路径；两平台（若 C++） | 不是真机真值；自身也要被验证；完整 x86-32 + x87/SSE/MMX + SEH/C++ EH 范围大；重新引入第三实现；需要用户裁决 | 高（新项目/数周–数月）；可复用旧解释器（即 b）但需更新；测试专用可独立构建；维护长期 | 共同误解/循环验证；复杂度/范围失控；与「不保留第三执行路径」口径/用户退役裁决冲突 | 可编译 | 可编译（若纯 C++）；未建 |
| **补充：现成 x86 执行库/emulator** | 若允许外部依赖，可省去重写执行器，提供第三方指令语义 | 依赖许可/集成/平台/版本；仍是外部模型，不验证 C++ 语义；需引入新依赖 | 未在仓；需评估许可/维护 | 供应链/许可/平台支持；与「自写/可观测」路线冲突 | [待核] | [待核] |

逐项补充影响：

- **a** 的适用比较面：应用级可比较 `exit`、`region`、存档/音频（若 shim 相同）等；函数级须新增链接 harness（旧 AOT 生成物 vs 新翻译器），并以返回值/guest 内存/外部副作用为比较对象；`stop @` 在 `--max-frames` 下无证明力、`lastHash` 不稳定，不能作为主判据（§1.2）。冻结版本必须记录 pin，因为当前 AOT 仍在快速变化（HEAD 到 4A 后 276 commits）。
- **b** 的「完整」需要三套历史：P1 的 `main.cpp` + P2 的 `interp`/`session` + `9b01cafe^` 的 `ops_diff`/`x87_diff` 等测试；P2 没有 `main.cpp`，P1 没有当前目录结构。恢复后若只做函数级，`main.cpp` 可不要，但仍要 `fixture/harness` 与 X86 字段；如果做 CLI，需要适配 P1 的 `runtime/` include 路径到当前 `core|host|...`。**未实际尝试**。
- **c** 的「独立」程度只在**脚本级实现**：它不读取机器码，因此对翻译器对 x86 的误译无能为力；但它能独立给出 `TITLE.BIN` 等覆盖路径的引擎行为期望，且 `--play-headless` 用仿真 tick，确定性比旧 AOT 更好（README：`--dump-footprint` 同输入两次逐字节相同）。
- **d** 的原型实际检查是**独立参考**（system-lib 对 host `memset`/`sqrt`，render 对 host `sqrt`/`atan2`/硬编码位型，IO 对已知 vtable/COM 形态，EH/SEH 对手工/已验证记录）；它们不是自动差分工具，且全部 win32。`audit §4` 说源码/测试/脚本/日志均未入库，无法复跑。
- **e** 的 Windows 真机可覆盖 `0x450000+` 等旧 AOT 无 raw bytes / 无法生成的区域，也可验证真 x87/GDI/D3D9；但需要另行构建输入与采集；仓库没有。Wine 的路线在 `platform-effort.md` 被明确归为第三条路线，**不能与「自写 shim」路线混算成本**。
- **f** 若做，应先明确「只测 C++ 可见语义」还是「完整 x86 状态」；前者可只做 C++-pattern interpreter，后者范围大。旧解释器是现成的 x86 执行器但被退役；新写参考器与 b 的区别是「更新到新模型 / 当前语义」，不是「是否存在」。

### 1.5 需求树里与验收 / oracle / 差分相关的 open / doing 节点

本次只读过滤（`node tools/requirements.mjs --list --live --json` 后按正文/标题关键词筛选），相关节点如下：

| 节点 | 状态 | 与 oracle 的关系 / 判据现状 |
|---|---|---|
| `REQ-01M7FRY0M1RH5XCT8XD2MTFTSC` **M-lift-5 · 合成 snippet PE：补 fsub/fsubp/fsubrp/fcom 的逐位证据** | **open**（文件最后改 2026-11-17） | 判据第 1 条明确要求 `lift-x87-diff`（或新用例）覆盖四个 op、**两臂逐位相同**（8 double / top / tag / 状态字 / 控制字 / GPR / EFLAGS / 内存）。但 `tests/x87_diff.cpp` 已在 2026-12-09 删、解释器库已在 2026-12-10 删 ⇒ **判据当前没有可执行载体**；文字未同步。该节点本身也指出这四个 op 因 `0x450000+` 无 raw bytes 没有逐位证据。 |
| `REQ-01M7J6D62QFRZC2454GV7CKJDJ` **AOT 侧覆盖缺口（解释器退役的代价）** | **open**（3 子单均 open：`01M7JN4ZPCFN5Y161JK8YTNNAP`、`01M7JN537B988Z15YP3XX90RV4`、`01M7JN5Z1GZ8BTB9FVY8AVY381`） | 明确登记「解释器退役后 AOT 臂上没有端到端断言的几个面」，其中「起子进程 + 合成 PE + 断言 CLI」在 AOT 上结构性不可用（PE pinned、IR 构建期生成）；判据不是可补的守卫，而是「只能代码审阅 / 需真安装 assets / 已知债务」。与 oracle 空白直接相关。 |
| `REQ-01M7JHTZRJ53W18HM9CFJTPCM6` **🐞S2 AOT 臂 SMC 失效静默缺口** | **open** | 旧 AOT 的 `lift_note_write` no-op；旧 AOT 自身的行为参考在 SMC 路径上不可信；新方案 §0 不要求模拟 SMC / 遇不支持形态 abort ⇒ 两者的 SMC 行为不同，不能拿旧 AOT 的 SMC 结果当新目标。 |
| `REQ-01M875NDRETPPNN68VCE3VMCT1` **废弃 plan：`--input-plan` 与 `.plan` 配方整体退役** | **open**（文件最后改 2026-12-04；README 2026-11-27 已称退役） | 输入驱动口径：旧 AOT 的固定输入不能再用 `--input-plan`；现行为 JS 插件路由 + 控制层。若冻结旧 AOT 作参考，必须 pin 路由脚本/控制方案，而不是旧配方。 |
| `REQ-01M7HC1WJ9X0QCQ51Q9F01988W` **交互式控制层（AOT inspect 式）+ DSH tool** | **open**（4 个未收口子节点：截图失败假成功、探索手感、陈旧关窗、局部/全局槽读数等） | 控制层是当前唯一能把旧 AOT 停在执行点、sample 脚本位置 / global / 截图的自动化接口；但 `sample` 只给脚本位置/帧/insns/clock，不是 GPR/内存快照，故不足以做函数级 oracle。 |
| `REQ-01M7ZFEVQP8YNSN46Z3GT0P516` **D3D9 点/线像素选择缺像素 oracle** | **open** | 说明像素 oracle 缺口在渲染 shim 一侧；不是 lift 翻译器 oracle，但说明「现有像素黄金图/GPU 读数」不能冒充独立真值；新方案若继续用旧 shim 也不能靠它证明像素。 |
| `REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z` **spike · S7 的 ret esp 归因** | **open** | 判据写「必须 IR 差分 + 五项指纹」——是旧 AOT 的自洽读数，不是外部 oracle；另一例说明当前需求里的「差分」词可能指旧模型内差。 |
| `REQ-01M7G7EJF062NKQ0D40RF3BZ4Z` **组装输入：外部数据投递到 shim 输入分发点** | **open** | 正文仍写「两臂共有……`src/runtime/machine.cpp`」；`machine.cpp` 已删 ⇒ 该节点的部分描述与当前树不对应（非 oracle 节点，但同属退役后遗留）。 |

- `[已核]` **没有**发现为 `docs/05-redesign` 新方案/新 oracle 开的新需求单：`grep -rln '05-redesign\|新 lift\|新方案' data/requirements` 无命中；live 列表中也没有对应标题。审计 §5.2 的「验收 oracle」仍是文档层的未决项，尚未落成需求节点。
- `[已核]` `docs/03-emulator/p0b-retired-tests.md` 另登记了 17 条「失去的守卫」（批次 2/2C/§5），其中 `ops_diff`/`x87_diff` 属批次 1；这些是守卫损失清单，不是 open 需求。

### 1.6 与审计 / 其他文档不一致或需澄清处

1. **审计 §5.1 的线程口径**：审计正文写「**AOT 侧目前只实现了 dsound 线程**，其余（DShow/MF/winmm 等）未实现（用户口径；`thread-model-feasibility.md` 也说明通用真线程/TSO 未实施、只开了音频相关线程）」；但当前 `apps/emulator-lift/README.md` §2.5 明列 **4 条宿主线程**（主线程 / 音频 feeder / mixer / winmm 回调），并说 winmm 回调「只在首次 `timeSetEvent` 时懒启动，有自己的 `X86` / guest 栈 / TEB / TLS / `Seh`」；源码 `src/win32-obj/winmm_timers.cpp:121` 确有 `thread_ = std::thread([this] { threadMain(); });`，`git log -S 'thread_ = std::thread' -- apps/emulator-lift/src` 显示该实现早在 2026-12-03 `503999cc`（winmm P1）进入（`thread-model-feasibility.md` 头注的「winmm 尚未落地」也已过时）。⇒ 至少 **winmm 已不是「未实现」**；DShow/MF 仍伪线程，TSO 未全局建模。「只有 dsound」是**过时/不准确**。`[已核]`
2. **审计 §4 原型平台**：五个 prototype REPORT 都写「win32 / `E:\Projects\amayui-re`」；审计正文也说「五个原型均为 win64（clang 22.1.2）真实可执行」。⇒ 审计的「源码级可编译可运行」证据没有 mac arm64 侧；mac 的宿主 ABI/编译器/4G arena/host 栈需要另测。`[已核]`
3. **方案 §1.7 与 x87 控制字证据**：方案写「浮点语义统一退化为 double；不再保留 x87 80 位扩展精度/控制字差异；使用默认 fenv（不模拟舍入模式/FP 异常标志）」。但 `OBS-20261114-14`（真 x86-32 harness）登记了 `0x4C8D00` 等 **47 处 `or reg,0C00h`（只改 RC=向零）必须复现**，并说「⛔ 绝不能把 PC 当 64 位」；原型 `render-math-audio` 也把 `fldcw` 截断序列降成 helper，且报告说 `fldcw` 截断序列可降 helper。⇒ 需要明确「不模拟舍入模式」是否仅指「不保留 per-thread 控制字状态」，而 47 处 RC=向零的可见效果是否仍由 helper 复现；否则旧 AOT/真机比较会在这些站点失败。`[已核]` 的文档矛盾 / 需裁决。
4. **宿主平台**：方案 §0「宿主：x64」、review-r1 F16「支持哪些宿主平台未定义」；本次用户更正明确 **win x64 与 macOS arm64 同等重要、没有优先 x64**。方案/审计没有明确写 mac arm64 的 4G arena、host 栈、TEB/栈界、异常展开与 ABI 合同。需要写进方案/裁决。`[已核]`
5. **确定性口径**：`AGENTS §12.6` 的语义指纹（`exit`/`frames`/`stop @ EA`/arena/`table misses` 逐位相同）与 `docs/03-emulator/measurement.md` 头注（2026-11-27：同命令两次 `insns`/trace/状态 hash 不承诺相同；跨次只比输入清单+计数器）颗粒度不同；`OBS-20261116-04` 又说明 `stop @` 在 `--max-frames` 下无证明力、`lastHash` 不稳定。⇒ 用旧 AOT 作 oracle 时必须先定义**哪几个字段**、在哪个 stop 方式下才逐位比；不能笼统说「旧 AOT 是确定性的」。`[已核]`
6. **需求 `REQ-01M7FRY…`（M-lift-5）** 判据仍引用 `lift-x87-diff`（已删）和「两臂逐位相同」（解释器已删），而文件自 2026-11-17 未更新。⇒ 需求树与当前守卫状态不一致；不修它会让后续实现者去找不存在的 oracle。`[已核]`
7. **README/注释的残留**：`apps/emulator-lift/README.md` 目录段仍列 `src/interp/`、`src/session/`，而当前 `src/` 已无这两个目录；`docs/03-emulator/measurement.md` 的旧 `--input-script` / `--input-plan`/`emulator-lift` 命令示例仍有历史段。⇒ 是文档漂移，不影响上述 oracle 事实，但会让「照着旧命令构建 oracle」踩坑。`[已核]`

### 1.7 对方案的含意（只列需写进方案/裁决的点，不改正文）

- 需要显式选定 oracle 层级：**外部行为**（真机 / 旧 AOT / cxx）vs **函数级语义**（旧解释器 / 新参考器 / 旧 AOT 生成物 harness）vs **shim 合同**（微软文档测试）是三件事；当前没有任何单一现有资产同时满足「独立」+「函数级」+「两平台」。
- 需要定义比较面与掩码：返回值/guest 对象/内存副作用（可设）vs EFLAGS/x87 控制字/状态字/top/tag/ESP/arena/entrance（新方案不要求或已变更）；需要把 §1.2.3 的差异写成**显式裁决/掩码表**（尤其 x87 RC、EH、栈、函数边界、SMC）。
- 需要处理 x87 RC=向零的 47 处（或明确接受偏差）与 §1.7 的「默认 fenv」措辞；这会影响旧 AOT/真机对比是否成立。
- 需要把「新方案 §0 x64」补成 **win x64 + macOS arm64** 的合同（两平台 host ABI/4G/host 栈/异常展开/线程/TLS）。
- 需要为旧 AOT/解释器/新参考器的「pin」写进方案：源码提交、PE sha、工具链、构建 preset、输入路由/控制方案、平台构建物；否则读数不可复现。
- 如果继续使用「旧 AOT 冻结」为差分参考，需承认它是**旧模型**的参考不是真值，并与 shim 变更分开归因；如果要求逐函数语义，需决定是否恢复解释器（重新打开退役）或新写参考器。

## 2. 仍未核 / 需要别的设备或运行期验证的

1. `[待核]` **当前 HEAD 的旧 AOT 在两平台上的实际稳定性**：本报告只读历史读数（win OBS-20261115-04 / OBS-20261116-04；mac 2026-12-14 ABI 设计读数）与当前 `out/` 存在性，没有在当前 HEAD 运行 `amayui-cli`。需要分别在 win x64 与 macOS arm64 用固定输入（插件路由/控制层）、新鲜 appdata、`--skip-logo`、`--audio off`、固定 `--max-frames` 重测 `exit/frames/stop/region/table misses` 与逐帧可复现性。
2. `[待核]` **macOS arm64 的 `region` 三数是否稳定**：OBS-20261116-04 只在 win32 做；需要 mac 端同命令重复 run；同时确认 mac 的 Present/headless 路径没有额外线程/时钟差异。
3. `[待核]` **旧 AOT 从 pin 提交在 mac/win 重新构建**：未做；需要确认 vcpkg/clang 版本、4G arena 预留、host 栈/编译产物的可构建性（尤其未来若从当前树 pin 后回退 4A/4B 的 X86 改动）。
4. `[待核]` **恢复解释器的真实成本**：未恢复/未构建；需要用一个独立 worktree 试 P2 库 + P2 fixture/harness，以及 P1 `main.cpp` 的 API 适配；观察 `x87_layout.h`/`X86` 布局 static_assert 是否会因恢复 `BlockCache` 字段而冲突。任何恢复都需用户重开 2026-11-16 退役裁决。
5. `[待核]` **`emulator-cxx` 当前在两平台实际 boot→TITLE / 输入链**：本报告只读 README/代码/out 存在；没有在 mac/win 运行；需要确认 install 可用、`--play-headless` 的 `--input-script` 与 BMP / footprint 读数；其 audio/Live2D 覆盖不在范围内。
6. `[待核]` **macOS arm64 上的 Wine/CrossOver 运行 Win32 `AGE.EXE`**：本仓没有；未测试 32 位 Win32 在 Apple Silicon 上的可行性和平台行为；按 `platform-effort.md` §5.4 属第三条路线，需外部工具/许可评估。
7. `[待核]` **真机自动化 / 内部观测**：`apps/inspector` 只有 README，M7 dropped；需要另行设计真机输入/截图/存档/内存探针；旧 inspector（若从旧仓恢复）读的是引擎解释器 `this`，不一定适用于新翻译器的 host C++ 状态。
8. `[待核]` **`0x450000+` raw bytes 缺失的语义**：M-lift-5 / `x87_roots.txt` 说明该段无法从执行源取字节；旧 AOT/新翻译器都无法为这些站点做基于 PE 的差分；需要真机或另一份有字节的 dump 才能取得证据（且不得改语料）。
9. `[待核]` **新方案是否复用旧 `X86`/decode 语义源**：方案没有写；若复用，旧 AOT 作为 oracle 会有共同 bug 盲区；若不复用，需要先验证新 decode/指令语义与 `.lst` 的一致性（有 `decode_crosscheck` 等旧测试可参考）。
10. `[待核]` **旧 AOT 的通用线程/TSO**：winmm/audio 真线程已存在（代码/README），但审计/旧 `thread-model-feasibility.md` 的「只开了音频」叙述与现状不一致；需要实际运行确认 winmm 回调线程路径；DShow/MF 伪线程与新方案的真实线程要求之间的差距未实测。
11. `[待核]` **旧 AOT 的 `--control-root` sample/截图能否作功能级差分**：控制层只给脚本位置/global/截图；没有逐寄存器/内存；`sample` 在暂停态是否足够稳定、`screenshot` 是否与同帧 `--dump-frame` 一致只在文档有读数；未在本次重跑。
12. `[待核]` **音频 PCM 跨平台/跨构建确定性**：README 称离线 PCM 确定性；本次没有验证 mac/win 之间、旧 AOT 与新翻译器之间是否可比；需要固定 `--audio off --audio-dump`、同输入、同格式后再判。
13. `[待核]` **真实的 `AGE.EXE` 80 位 x87 / 超越函数行为**：OBS-20261114-14 只是历史原生探针；`fsub/fsubp/fsubrp/fcom` 等仍无逐位证据（M-lift-5）；新方案 double 与真机 PC=53 的关系、RC=向零站点、`fsin/fcos/fpatan` 偏差都需在真机或独立参考上再判。
14. `[待核]` **新方案自身**：方案顶部明确「尚未实现」；本报告没有新翻译器产物，无法做任何实际差分；所有选项的实际可行性还需原型/试做验证。

## 3. 复跑命令与读数清单

> 以下均为 2026-12-17 本次只读命令（cwd = `/Users/nekosu/Documents/Projects/amayui-re`）；没有构建、ctest、pnpm test、git 写入。

### 3.1 当前路径 / 目标

```bash
git log -1 --format='%H %ad %s' --date=iso
# 75ba08b7... 2026-12-17 03:55:11 +0800 docs: record lift plan audit and prototype validation

grep -n '^add_executable(amayui\|^add_library(amayui-core' apps/emulator-lift/src/CMakeLists.txt
# src/CMakeLists.txt:452:add_executable(amayui-cli entry/main.cpp)
# src/CMakeLists.txt:528:add_executable(amayui entry/gui_main.cpp ...)

grep -rn 'add_executable(emulator-lift\b\|add_executable(emulator-lift ' \
  apps/emulator-lift/CMakeLists.txt apps/emulator-lift/src/CMakeLists.txt
# 无输出（当前没有解释器 target）

ls apps/emulator-lift/src
# CMakeLists.txt aot core entry gen gui host plugin ui win32-obj win32-shim  （无 interp / session）

ls apps/emulator-lift/out | grep -E '^(amayui|emulator-lift)'
# amayui-cli / amayui-core.map / amayui.app / ... / emulator-lift-aot / emulator-lift-gui（旧名残留）
grep -E 'CMAKE_BUILD_TYPE|LIFT_DEV_CONTROL|LIFT_BUILD_TESTS' apps/emulator-lift/out/CMakeCache.txt
# CMAKE_BUILD_TYPE:STRING=RelWithDebInfo
# LIFT_DEV_CONTROL:BOOL=ON
# LIFT_BUILD_TESTS:BOOL=ON
```

### 3.2 解释器删除 / 历史完整性

```bash
git log --all --format='%h %ad %s' --date=iso --diff-filter=D -- 'apps/emulator-lift/src/interp/*'
# ab86e249 2026-12-10 03:15:27 +0800 refactor(aot): 批次 4A —— 删解释器库 + decode 迁出 lift-session

git log --all --format='%h %ad %s' --date=short -S'add_executable(emulator-lift ' -- \
  apps/emulator-lift/CMakeLists.txt apps/emulator-lift/src/CMakeLists.txt | head
# b6afe774 2026-11-16 feat: emu ctl
# 0ee9285a 2026-11-04 feat: m1a

git show --stat --oneline b6afe774 | head -30
# src/main.cpp | 1022 - ...；tests/cli_*.cpp 6 条删除；CMake 删 target

git show --stat --oneline 9b01cafe | head
# 39 files changed, 10331 deletions(-)；tests/ops_diff.cpp 478、tests/x87_diff.cpp 343、tests/conformance.cpp 256 ...

git show --stat --oneline ab86e249 | head -25
# 20 files changed, 73 insertions(+), 4863 deletions(-)；machine.cpp 2630、machine.h 589 ...

git show --stat --oneline 5662585d | head -5
# refactor(aot): 批次 4B —— 删 X86 解释器脚手架 / BlockCache / 布局常量 / rep_bulk 开关

git diff --stat $(git rev-parse b6afe774^) $(git rev-parse ab86e249^) -- apps/emulator-lift/src | tail -2
# 385 files changed, 73343 insertions(+), 19225 deletions(-)

P2=$(git rev-parse ab86e249^); P1=$(git rev-parse b6afe774^)
git cat-file -e "$P2:apps/emulator-lift/src/interp/machine.cpp" && echo machine_ok
git cat-file -e "$P1:apps/emulator-lift/src/main.cpp" && echo main_ok
# machine_ok / main_ok（内容在 git 历史中）

git cat-file -e "$P2:apps/emulator-lift/src/main.cpp" 2>/dev/null && echo exists || echo main_missing_at_P2
# main_missing_at_P2
```

### 3.3 旧 AOT 语义 / 线程 / 确定性 / 测试资产

```bash
grep -n '4 条宿主线程\|winmm 回调\|RunOptions' apps/emulator-lift/README.md | head
# README.md:144 当前有 4 条宿主线程（主线程 / 音频 feeder / mixer / winmm 回调）

grep -n 'thread_ = std::thread' apps/emulator-lift/src/win32-obj/winmm_timers.cpp
# :121  thread_ = std::thread([this] { threadMain(); });

grep -n 'table misses\|语义指纹' AGENTS.md | head
# AGENTS.md:317 语义指纹 = exit + frames + stop @ <EA> + arena 三元组 + table misses 逐位相同

sed -n '1,14p' docs/03-emulator/measurement.md
# ...同一条命令跑两次的 insns / trace / 状态 hash 不承诺相同；跨次可比的判据只用输入清单与计数器...

grep -n 'OBS-20261116-04\|OBS-20261115-04' docs/03-emulator/observations.md
# 1178 附近 OBS-20261115-04（20 次指纹相同，insns 0.22% 抖动）
# 1367 附近 OBS-20261116-04（region 稳定；stop @ 无证明力；lastHash 不稳定）

grep -n 'lift-fn-call\|lift_fn_call' apps/emulator-lift/tests/lift_ir_proto.cpp
# 旧 AOT 生成物函数级 harness 的引用
```

### 3.4 旧两臂差分 / P0b 失去的守卫

```bash
git show 9b01cafe^:apps/emulator-lift/tests/x87_diff.cpp | sed -n '1,45p'
# 头注：两臂（lifted / 解释器）逐位比 8 x87 槽 / top / tag / 状态字 / 控制字 / 8 GPR / EFLAGS / 内存；
# 「绿只证明生成代码 == 解释器模型，模型本身与真机的偏差见 fpu_bridge.h」

git show 9b01cafe^:apps/emulator-lift/tests/ir/x87_roots.txt | sed -n '1,80p'
# fsub / fsubp / fsubrp / fcom 的 0x450000+ 无 raw bytes，未覆盖；M-lift-5 的依据

sed -n '1,60p' docs/03-emulator/p0b-retired-tests.md
# 15 个删除文件表；ops_diff / x87_diff 列在其中；17 条失去的守卫
```

### 3.5 `emulator-cxx` / 旧 TS / 其它

```bash
head -5 apps/emulator/README.md
# ⛔ 本目录已废弃：仅作架构参考...

grep -n 'emulator-new.*移出 workspace\|仅移出 workspace' pnpm-workspace.yaml
# apps/emulator-new 已废弃（2026-11-25 F2）：目录原位保留，移出 workspace

ls apps/inspector
# README.md（只有重写计划，无代码）

grep -n 'emulator-cxx' data/requirements/01M5SZ3M7GCR0M23RSYBD7GEA5.md
# dropped_reason：apps/emulator-cxx 自 2026-11 起是冻结的对照实现...

grep -n '^add_executable(emulator-cxx\|^add_executable(emulator-core-selftest' apps/emulator-cxx/CMakeLists.txt
# :79 / :94；CMakePresets.json 有 windows-x64 / macos-arm64 / linux-x64
```

### 3.6 需求 / 审计 / 平台口径

```bash
node tools/requirements.mjs --show 01M7FRY0M1RH5XCT8XD2MTFTSC
# status: open；判据仍写 lift-x87-diff 两臂逐位；最后修改 2026-11-17（git log）

node tools/requirements.mjs --show 01M7J6D62QFRZC2454GV7CKJDJ
# status: open；AOT 侧覆盖缺口；3 个子单均 open

node tools/requirements.mjs --show 01M7JHTZRJ53W18HM9CFJTPCM6
# status: open；SMC lift_note_write no-op

node tools/requirements.mjs --show 01M875NDRETPPNN68VCE3VMCT1
# status: open；--input-plan/配方退役

node tools/requirements.mjs --show 01M7HC1WJ9X0QCQ51Q9F01988W
# status: open；控制层（sample 只到脚本位置，不是 CPU 状态）

grep -rln '05-redesign\|新 lift\|新方案' data/requirements/*.md
# 无输出（没有红移新方案节点）

grep -n 'AOT 侧目前只实现了 dsound 线程' docs/05-redesign/2026-12-17-lift-plan-audit.md
# §5.1 原句；与 README §2.5 / winmm_timers.cpp 对照（见 §1.6）

grep -rn '47.*RC\|RC=向零\|0C00' docs/03-emulator/observations.md | head
# OBS-20261114-14 的 47 处 or reg,0C00h（RC=向零）
```

### 3.7 结束状态

```bash
git status --porcelain
# 无输出（工作树干净；只在 .tmp/redesign-verify/ 写本报告，该路径已被 .gitignore 忽略）
git check-ignore -v .tmp/redesign-verify/oracle.md
# .gitignore:19:/.tmp    .tmp/redesign-verify/oracle.md
```

## 4. 边界与未做

- **没有改任何 tracked 文件**；`git status --porcelain` 结束时与开始时一致（空）。本报告只在 `.tmp/redesign-verify/oracle.md`；没有创建脚本目录（所有命令为内联只读命令，没有落临时分析脚本）。
- **没有构建产品、没有跑全量测试、没有 ctest、没有 commit、没有开子代理**；也没有恢复/构建旧解释器。所有「旧 AOT 可运行」「旧解释器可恢复」的判断都是基于现有代码/git/文档的只读核实，除本次命令输出外没有新的运行期读数。
- **没有读/改 AGERC 语义**；没有研究 AGERC 模块；`apps/emulator-cxx` 只读 README/SCOPE/CMake/src 目录与入口，不构建、不运行；`apps/emulator` / `emulator-new` 只读 README/package/目录，不运行。
- **没有替用户决定**哪个选项；本报告给的是事实、选项、代价与风险。特别地，「恢复旧解释器」与「冻结旧 AOT」都触碰既有用户裁决 / 维护口径，需用户明确裁决。
- 报告中「旧 AOT 可作次级差分参考」「恢复成本量级」属 `[推断]`；「历史内容完整」「当前树无解释器 target」「cxx 不是 x86 执行器」「审计线程说法与代码不一致」「M-lift-5 判据已无载体」属 `[已核]`；未在两平台实际跑新/旧产物、未做 Wine 测试、未做真实 80 位 x87 新测，均记在 §2 的 `[待核]`。
