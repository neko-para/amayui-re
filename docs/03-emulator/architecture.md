# 架构：执行模型边界、分层、目录职责与 target 归属

> 本文是**结构裁决**，不是状态表：它写"边界在哪、谁可以依赖谁、target 叫什么、按什么顺序搬"。
> 现状读数一律用 §9 的命令现查；本文不写"现在有几个 / 多大"。
> 需求真源：`data/requirements/01M90KQJEGZ32MG7AAQG0BEDW3.md`。
> 目标状态 = S1/S2 完成后的图；标了阶段的条目表示"S0 还没有、计划在哪一步有"。

## 1. 执行模型边界（唯一不可让渡的一条）

AOT 臂的 guest 指令执行**只有两个来源**：

1. 生成期发射的 IR（含 inline 展开）；
2. 按语义命名的 AOT 辅助函数（`lift_rep_bulk` / `lift_x87_sem` / …，参数是**已解析的操作数**）。

⛔ **没有第三个来源**：产品运行期不得再按 EA 解码一条指令并执行。
`lift_one` 删除（S0）；解释器 feeder（`runFeederGuest` + `BlockCache`）与 `Machine` 移出产品（S1a），
并在 **P0b 批次 4（2026-12-10）从本仓整套删除**（`src/interp/` · `src/session/` · `lift-interp` ·
`lift-session` 都不存在了；测试面改用 `tests/fake_x86.h` 的直调夹具 ⇒ 见 §7）。
⛔ 不允许为某个 EA 加"宿主重实现"（native override 已整套删除，`AGENTS.md` §12.8）。

**诊断例外**（用户 2026-12-04 裁决）：`Decoder` 可以作为**显式诊断依赖**留在产品，
唯一落点是 `core` 的 `decode.cpp`（只给 `dumpAtEa` / `dumpRecentInsns` 取文本）。
⛔ 执行路径不得调用它；`decode_cache`（只服务 `lift_one`）删除，不进任何产品闭包。

§1 的完整判据（三条都要，S1a 后成立）：

```powershell
rg -c 'call i1 @lift_one' apps/emulator-lift/out/aot -g '*.ll'   # 0（且无 declare i1 @lift_one）
llvm-pdbutil dump -modules apps/emulator-lift/out/amayui-core.pdb |
  Select-String 'lift_one|decodeCached|BlockCache|runFeederGuest|machine.cpp.obj'   # 无命中
rg -n 'decoder\(' apps/emulator-lift/src/aot/lift_abi.cpp    # 无命中
```

### 1.1 站点归属（拆 `lift_one` 时的逐类判据）

| 站点族 | 归属 |
|---|---|
| `lock xadd` / `lock cmpxchg` / `xchg [mem]` / `lock or` / `lock and` | **inline RMW + C2 闸**（`emitAtomicGate`）：闸只对 `guestAtomicKindOf` 命中的形态发射，winmm 第二上下文 ⇒ `lift_stop(..., kLiftStopAtomic)` |
| x87 超越函数 | `lift_x87_sem`（既有辅助函数） |
| 其余 `unsupportedReasonOf()` 分支（x87 env / tbyte、`lods`、`rcl`、非 Imm/Reg 的移位计数、非 Mem 的 `lea`、XMM 操作数、x87 寄存器操作数、64/80/128 位内存操作数） | **生成期 `fail()`**（当前语料 0 站点；⛔ 不退回运行时解释） |
| `Invalid` / `Other` | `lift_stop`（既有响亮停） |

> 归属表按**当前语料**给；换一份执行源后，若某个"0 站点"族出现，生成期会响亮失败并点名 EA。
> 站点数与按 op 的分布用 `rg -o '; lift_one @ ...'` / `.ll` 头读数现查（⛔ 不把数字写死进本文）。

## 2. 分层（单向；依赖只能向下）

```
  amayui (GUI 壳)        amayui-cli (CLI 壳)
        \                  /
         v                v
          amayui-core (SHARED)          ← 唯一 LTO 落点；导出 runApp + 配置 API
             |
   entry (runApp / config)               ← LIFT_CORE_EXPORTS 只在这一档
             |
   aot (AOT 执行: aot_* / lift_abi / exec_fpu / exec_string / fpu_bridge)
             |
   win32-shim (guest Win32 API 接口层: shims/** / register*)
             |
   win32-obj (guest 可见对象模型: d3d9* / ddraw / dshow / winmm ctx / host_window)
             |
   host (宿主平台: audio / video / input / present* / cursor / vfs / font 栅格)
             |
   core (执行核心: x86 / memory / token / seh / 编码 / op_class / shims 框架 / decode[diag])

   ui / plugin（游戏内 UI 与插件）→ core + host
```

规则（写死，不做"看起来单向"）：

- **core 是底层**：execution core + 小对象原语（`heap` / `handles` / `com` / `surface` / `region` /
  `critical_sections`）+ **shim 框架 `shims.{h,cpp}`** + `decode`（诊断）。
  ⛔ core 不 include `aot/`、`Machine`、`win32-obj` 的实现头。
  （历史：`BlockCache` 曾从 `x86.cpp` 拆到 `interp/block_cache.cpp`、`X86` 只留 `void* cache` + 函数指针钩子，
  避免 core 反向依赖 interp；块缓存与那个目录都已随 P0b 批次 4 删除 ⇒ 今天 core 里没有任何"块缓存"面。）
  `opIsControl` / `opIsX87` / `opImplemented` / `opName` 从 `exec.cpp` 拆到 `core/op_class.cpp`
  （gen / decode / 产品都要用；留在 `exec.cpp` 会把整个 hub 拖进构建期闭包）。
- **host → core**：宿主平台只经 core 的访存 / 时钟 / 日志原语；⛔ 不 include `win32-shim`。
- **win32-obj → host + core**：对象模型可以调宿主平台（D3D9 → present / GpuRaster、DShow → audio）；
  ⛔ host 不反向 include 对象模型（需要就上移该实现）。
- **win32-shim → win32-obj + host + core**：接口层只做参数搬运与 guest 语义；
  ⛔ 不 include `aot/`、⛔ 不 include `Machine`。
- **aot → win32-shim + win32-obj + host + core**：`AotHost` 是唯一装配点；
  它调 `registerAotShims`、持有 `AudioEngine` / `Presenter`，并注入自己的 `FeederGuestRunner`。
- **entry → aot + core**：`runApp` 与配置；`LIFT_CORE_EXPORTS` 只加在 `entry`。
- **构建期不共享 target**：`lift-build` 自带一份 core 源码（x86 / memory / …）+ gen TUs；
  `amayui-runtime` / `core` 是产品自己的 target。两份源码编进**两个不同二进制**是故意的；
  **同一个 exe 里仍只许一份**（ODR）：测试链 `amayui-runtime` 时只复用它的 core，另编 `interp`。
- **`LIFT_S7_IAT=ON` 是已知例外**：该档 `lift-gen` 会为了 IAT 捕获链 `win32-shim`（进而 core）。
  默认档 `lift-gen` 只链 `lift-build`；⛔ 不把"ON 档能链"当成默认档的许可。

## 3. 目录职责（目标状态）

| 目录 | 放什么 | 谁编它 |
|---|---|---|
| `src/gen/` | `lift_gen*` / `lift_struct*` / `lift_iat*` / `closure_*` / `lift_aot_text.h` | `lift-build` |
| ~~`src/interp/`~~ | **已删**（P0b 批次 4，2026-12-10）：原放 `execInsn` 调度器（`exec.cpp` 的执行段）、`exec_integer`、`exec_control`、`machine`、`block_cache` | 无（`lift-interp` / `lift-session` 同批删除） |
| `src/core/` | `x86`、`memory`、`guest_token`、`seh`、`sha256`、`image`、`mnemonics`、`cp932`、`vfs`、`host_encoding`、`clock.h` / `log.h`、`fault_diag_seed`、`op_class`、`aot_hook_ea.h`、`lst_index`、`heap` / `handles` / `com` / `surface` / `region` / `critical_sections`、`shims.{h,cpp}` 框架、`decode` + `dumpAtEa`/`dumpRecentInsns`（诊断） | 产品与 `lift-build` 各一份 |
| `src/host/` | `audio`、`video/**`、`present*`、`cursor_map` / `window_scale` / `host_cursor`、`font` 栅格、`message_box`、`clipboard`、`bundle_manifest`、`instr_hook` / `budget`、`frame_blit`、`screen_sample` | `host` |
| `src/win32-obj/` | `d3d9*` / `d3dx9*`、`ddraw_surface`、`dshow/**`、`winmm_context` / `winmm_timers`、`host_window`、`input*`、`control_*` / `pointer_core`、`present_sdl`、`math`、`png_decode`、GDI 字体对象 | `win32-obj` |
| `src/win32-shim/` | `shims/**`、`register*`、`dynamic_exports`、`time_zone.h` | `win32-shim` |
| `src/aot/` | `aot_run` / `aot_host` / `aot_feeder` / `aot_winmm`、`lift_abi`、`exec_fpu` / `exec_string` / `fpu_bridge`、`call_diag` / `memcpy_diag` / `frame_bucket` / `window_prof` | `aot` |
| `src/entry/` | `run_app.*`、`app_config*`、`app_paths.h`、`app_plugin.h`、`export.h`；`main.cpp` 只给 `amayui-cli`、`gui_main.cpp` 只给 `amayui` | `entry`（两个 main 除外） |
| `src/gui/` | GUI 启动器（`config_ui` / `config_window`） | `amayui` 壳 |
| `src/ui/` | 游戏内 UI（display list / 光栅 / Present 合成 / 命中 / 脚本接口 / 插件面）+ UI 侧配置模型（`appdata` / `config` / `patch_view` / `intent` / `engine_*`） | `ui` |
| `src/plugin/` | 单插件运行时适配层（QJS）+ 注入引擎脚本派发表的 opcode 业务层（`plugin_opcode` = 0x3F0 POC / `plugin_script_opcode` = 0x3F2 / `plugin_script_operands` = 操作数取值器） | `plugin` |
| ~~`src/session/`~~ | **已删**（P0b 批次 4，2026-12-10）：原放 `Machine` 装配 + 解释器 feeder（`FeederGuestRunner` 实现）+ 诊断适配 | 无（`lift-session` 同批删除） |

> 目录名是**职责名**：`aot` 只放 AOT 执行（生成器在 `gen`）；`ui` 只放游戏内 UI（GUI 启动器在 `gui`）；
> `runtime` 这个名字**不再使用**（它把"对象模型 / host / 执行核心"混在一起，正是本单要拆的）。

## 4. target 归属（目标状态）

| target | 类型 | 产物 / 角色 | 消费者 | 备注 |
|---|---|---|---|---|
| `amayui` | EXECUTABLE | `amayui.exe` / `amayui.app` | 玩家 | GUI 产品入口；只 import DLL + `gui/` 代码 |
| `amayui-cli` | EXECUTABLE | `amayui-cli.exe` | 开发 / 诊断 | 薄壳；只 import DLL |
| `amayui-core` | SHARED | `amayui-core.dll` / `.dylib` / `.so` | 两个壳 | 唯一 LTO 落点；导出 `runApp` + 配置 API |
| `entry` | STATIC | `runApp` + 配置；`LIFT_CORE_EXPORTS` 只在这一档 | `amayui-core`（`WHOLE_ARCHIVE`） | `dllexport` 只有在成员被拉进 DLL 时才生效 |
| `core` | STATIC | 执行核心 + 对象原语 + shim 框架 + 诊断 decode | `host` / `aot` / `entry` / `lift-*`（测试） | **产品自己的**；构建期不链它 |
| `host` | STATIC | 宿主平台 | `win32-obj` / `aot` / `ui` / `plugin` | |
| `win32-obj` | STATIC | guest 可见对象模型 | `win32-shim` / `aot` | |
| `win32-shim` | STATIC | guest Win32 API 接口层 | `aot` | 用户裁决的边界名 |
| `amayui-runtime` | STATIC | 产品聚合：`aot` + `ui` + `plugin`（entry 另算） | `amayui-core` | 只 `target_link_libraries` 消费下层 |
| `lift-build` | STATIC | `lift_gen_emit` + `lift_struct` + `lift_iat` + **自己那份 core** + `decode` + `op_class`（⛔ 不含两个 `main`） | `emulator-lift-gen` / `-closure` / 生成器类测试 | 与产品**不共享 target** |
| `emulator-lift-gen` | EXECUTABLE | `emulator-lift-gen`（target 名与产物名都保持） | 构建 / CTest | 生成 `.ll` / 派发表 / pin |
| `emulator-lift-closure` | EXECUTABLE | `emulator-lift-closure`（同上） | 构建 / 工具 | 写 `aot/closure.txt` |
| ~~`lift-interp`~~ | ~~STATIC~~ | **已删**（P0b 批次 4，2026-12-10）：原放 `execInsn` / `exec_integer` / `exec_control` / `block_cache` | 无 | 当年与 `lift-build` 各自一份 |
| ~~`lift-session`~~ | ~~STATIC~~ | **已删**（P0b 批次 4，2026-12-10）：原放 `Machine` + 解释器 `FeederGuestRunner` + 诊断适配 | 无 | 测试面改用 `tests/fake_x86.h` + `amayui-runtime` |
| `lift-config` | STATIC（**只给测试**） | `app_config*` 的值类型 / 严格 JSON | `lift-gui-config` | 产品侧配置在 `entry`（`LIFT_CORE_API` 导出）；⛔ 不是第二个产品配置层 |
| `amayui-stage` | custom | `<build>/gui-stage`（**目录名保持 `gui-stage`**） | package / preflight | 原 `emulator-lift-gui-stage` |
| `amayui-resources` | custom | mac 图标资源 | `amayui` | 原 `emulator-lift-gui-resources` |

**被取消的 target**：`emulator-lift-core`（生成器与产品共链的全集）、`emulator-lift-app`、
`emulator-lift-app-config`。配置归 `entry`，GUI 经 `amayui-core` 的导出面使用。

**测试 target / CTest 名**：保持 `lift-*` 与现有 CTest 名不变（需求锚点有 300+ 条以
`apps/emulator-lift/…` 为前缀；⛔ 不为改名去动它们）。

- 7 个生成器类测试改链 `lift-build`（删掉 `add_executable` 里的生成器源），⛔ 不同时链 `amayui-runtime`。
  3 个**测试侧例外**（只为不产生两份 core；不影响产品闭包）：`lift-shim-import` / `lift-shim-import-reg`
  要拿生成器 TU 的符号 ⇒ 直接编生成器 TU（**不再**链 `lift-session` —— 它在 P0b 批次 4 已删除，
  两个用例现在用 `tests/fake_x86.h` 的 `BareFixture` 当容器）；`lift-s7-iat` 要编译期 `LIFT_S7_IAT=1`
  ⇒ 直接编 `lift_struct.cpp` + `lift_gen_emit.cpp`。⛔ 不要为这三条再造第二份 `lift-build`。
- 4 个 dispatch 测试（`lift-x87-diff` / `lift-ops-diff` / `lift-s7-structured` / `lift-s7-indirect`）
  仍各自编 `aot_dispatch.cpp` + `call_diag.cpp` + 自己的 `lift_table.inc`；`amayui-runtime` **不收**这两个 TU，
  产品侧把它们直接列进 `amayui-core` 的源（与 part obj 同一链接），否则会重复定义。

## 5. 文件名与发行面

- CLI：`amayui-cli.exe`；GUI：`amayui.exe`；共享库：`amayui-core.dll`（mac `.dylib` / linux `.so`）。
- mac bundle：`amayui.app`，`Contents/MacOS/amayui` + `libamayui-core.dylib`；
  `CFBundleDisplayName` 可保留 `AmayuiCN`（玩家可见名），但 `CFBundleExecutable` = `amayui`。
- install tree：**目录名保持 `<build>/gui-stage/`**（package / preflight 的缺省值）。
  `cmake/stage_gui.cmake` 的 `file(GLOB *.dll)` 必须**跳过旧 target 名的产物**并在 stage 落盘后
  硬闸一次（`emulator-lift-*` / `AGE-CN*` / `libemulator-lift-aot-core.dylib` 出现就 FATAL）；
  否则旧 `out/` 里残留的 DLL 会**静默**进发行包（改名后最危险的一类旧件）。
  若坚持改目录名，`tools/lib/package.mjs` / `tools/package.mjs` / `CMakeLists.txt` /
  `src/CMakeLists.txt` / `cmake/stage_gui.cmake` 必须同一提交全改。
- 用户可见前缀：`amayui-cli:` / `amayui:`（`emulator-lift-gui:` 也改成 `amayui:`）；
  `usage()` 首行、`tests/cli_aot_flags.cpp` 的 `--help` 断言同步。
- **GUI 壳自编一个 TU**：`app_paths.h` 的头内 inline 调 `utf8ToWide` / `wideToUtf8`，而导出它们会扩大
  `amayui-core` 的导出面 ⇒ 允许 `host_encoding.cpp` 编进壳（壳与 DLL 是两个二进制，无 ODR）。
  这是"薄壳只 import DLL"的唯一例外；⛔ 不要把它扩大成"壳可以静态链 runtime"。
- **改名必须同改的发行面**：`tools/lib/package.mjs`（`PRODUCT` / `APP_NAME` / `MAC_EXEC_NAME` /
  `WIN_EXEC_NAME` / `CORE_DYLIB_NAME` / `installEntryRel` / `gui-stage` 文案）、
  `tools/test/package.test.mjs`、`cmake/stage_gui.cmake:16`（bundle 名从变量取，⛔ 写字面量）、
  `assets/mac/Info.plist.in`、`assets/win/emulator.rc.in`、`src/host/bundle_manifest.h` 的 `product`、
  `tests/bundle_manifest_cli.cpp:157`、`release/安装说明-模拟器.md`、`release/amayui.json`。
- `release/CHANGELOG.md` / `release/安装说明.md` 跟改名同步；规格真源仍是 `release/README.md` §4。

## 6. 构建期面

- `lift-build` = gen TUs（无 `main`）+ **自己那份 core**（`x86` / `memory` / …）+ `decode` + `op_class`。
- 默认档 `lift-gen` 不链产品 target。`LIFT_S7_IAT=ON` 是显式例外（§2 末）；该档闭包扩大要登记读数。
- 生成物的 pin / 派发表 / `.ll` 落 `out/aot/`（gitignored）；`aot/closure.txt` 是入库件。

## 7. 测试面

- 测试**不再**有自己的解释器库：`lift-interp` / `lift-session` 已于 P0b 批次 4（2026-12-10）删除
  （原内容是 `execInsn` / `exec_integer` / `exec_control` / `block_cache` + `Machine` + 解释器
  `FeederGuestRunner` + 诊断适配）。
- 测试一律复用**产品那份** `core`（正常链 `amayui-runtime`；生成器类 / 上条那 3 个例外另算，
  见 §4）—— 同一个 exe 里只许一份 core，⛔ 不另编一份。
- 执行面用 `tests/fake_x86.h` 的 `BareFixture`（直接调 shim / 判定函数，**不跑 guest 机码**）；
  ⛔ 不再新建第二套解释器夹具。
- 唯一的执行臂是 AOT 臂；⛔ 不为覆盖率保留只为测试拆出来的 header / target。
  退役掉的那批判据（run-loop 停因 / 两臂差分 / 解释器 oracle）逐条登记在
  `docs/03-emulator/p0b-retired-tests.md`。

## 8. 迁移阶段（每阶段独立验收；⛔ 不一次性全搬）

| 阶段 | 做什么 | 判据（具名） |
|---|---|---|
| S0a | 原子五类改 inline + C2 闸（`kLiftStopAtomic` + `lift_stop`）+ 其余 `unsupportedReasonOf` 分支改生成期 `fail()` | 新 `lift-atomic-inline` **改前红→改后绿**（无 `call i1 @lift_one`；五类站点有 inline RMW + `@lift_stop(..., i32 9)` 冷块；闸的条件来自 `cpu` 两个 bool）；`lift-ops-diff` / `winmm-no-atomic` 只作回归（不是红→绿） |
| S0b | 删 `lift_one` / `decode_cache` / `--profile` 的 `liftone:`+`decode-cache:`；删 `.ll` 头注释与 `declare` | `rg -c 'call i1 @lift_one' out/aot -g '*.ll'` = 0 且无 `declare i1 @lift_one`；`lift-decode-cache` CTest 与 mutate 条目已删；默认档 AOT e2e 指纹（`exit` / `frames` / `stop @ EA` / arena / `table misses`）不变 |
| S1a | 只重排库 / 闭包（**保留旧 target 名与 `--config`/`--no-ui`**）：建 `core` / `host` / `win32-obj` / `win32-shim` / `aot` / `entry` / `lift-build` / `lift-interp` / `lift-session`；删 `core` / `app` / `app-config` 旧结构；`BlockCache` 出 `x86.cpp`、`op_class` 出 `exec.cpp`；音频 feeder 出产品（★ `lift-interp` / `lift-session` / `src/interp/` / `src/session/` 又于 P0b 批次 4，2026-12-10，**删除**） | configure 通过（重写后的 `lift_assert_aot_shape`）；具名 target 构建；`lift-gui-config` 纯模型；`amayui-core` 的 PDB 里无 `lift_one`/`decodeCached`/`BlockCache`/`runFeederGuest`/`machine.cpp.obj` |
| S1b-1 | 改名 `amayui` / `amayui-cli` / `amayui-core`；RC / Info.plist / install / package / 用户可见前缀；**保留** `--config`/`--no-ui` | `llvm-readobj --coff-exports amayui-core.dll` = `runApp` + 配置 API；`gui-config-preflight` / `cli-aot-flags` / `bundle-manifest-exit2` / `package.test.mjs`；stage 里旧名 0 条 |
| S1b-2 | 删 `--config` / `--no-ui`；GUI 最小参数面；preflight 改纯模型 / 新见证；需求锚点同改 | `lift-gui-config` 纯模型；`pnpm tools requirements validate`（3 条 `gui_config` 锚已改）；`amayui --help` 不含开发开关 |
| S2 | 目录搬迁到 §3；include / CMake 路径 / 工具白名单 / 需求锚点**同一提交** | `pnpm tools requirements validate`；`node tools/mutate-check.mjs --list`；`node --test tools/test/core-shape.test.mjs`；`overrides.json` 的 `impl` 全部存在；`rg` 旧 include 归零 |
| S3 | 文档 / README / 工具 / 需求正文收口 | `pnpm tools requirements validate`；改动面 CTest（具名，不跑全量） |

**S1a / S1b-1 / S1b-2 必须分开**：拆库（语义面）· 改名（路径 / 发行面）· 删开发参数（preflight / 锚点）
是三类风险，混在一起红了分不清是哪类。
**S1b-1 的 same-commit 清单**：10 条 `$<TARGET_FILE:emulator-lift-aot>`、11 条 `add_dependencies`、
4 条 gen 命令、`tests/gui_config.cpp:83-91`、`tests/bundle_manifest_cli.cpp:157`、`CMakeLists.txt:2839-2845`
的告警正则（`^(lift|emulator-lift|amayui)(-|$)`，⛔ 不能只写 `amayui-`，裸 `amayui` 会漏）。

## 9. 怎么查（口径，不写数字）

```powershell
# 生成物里还有没有运行时重解析
rg '@lift_one' apps/emulator-lift/out/aot -g '*.ll'

# 产品 DLL 的导出面 / 是否 import 反汇编器
llvm-readobj --coff-exports apps/emulator-lift/out/amayui-core.dll
llvm-objdump -p apps/emulator-lift/out/amayui-core.dll | Select-String -Pattern 'Zydis|amayui'

# 产品闭包里到底有哪些 object（PDB compiland；与 §4 的归属表比对）
llvm-pdbutil dump -modules apps/emulator-lift/out/amayui-core.pdb |
  Select-String -Pattern 'Mod \d+ \| `(.*)`:'

# target 图（CMake 声明）
rg -n '^add_(library|executable|custom_target)' apps/emulator-lift/src apps/emulator-lift/CMakeLists.txt

# 构建与具名用例（平台按 AGENTS §2；⛔ 不跑全量）
cd apps/emulator-lift
cmake --preset windows-x64
cmake --build --preset windows-x64 --target amayui-cli amayui-core amayui
ctest --test-dir out -R '<本改动相关用例>' --output-on-failure
```

## 10. 非目标 / 已知取舍

- **SMC**：删 `lift_one` 后，那批地址与其他 AOT 指令一样按**生成期字节**执行；运行期不再有
  "按当前字节重解一条"的自愈点。若在具体 EA 上观察到 SMC，开缺陷单，⛔ 不恢复运行时重解析。
- **诊断解码**：`Decoder` 只经 `core` 的 `decode.cpp` 进产品，用于 `dumpAtEa` / `dumpRecentInsns`；
  它不是执行模型的一部分；`decode_cache` 不进产品。
- **GUI 参数面**：产品 GUI 只接受 `--user-run`（体验锁，`AGENTS.md` §17）与产品必需的
  `--appdata` / `--game-dir`；`--config` / `--no-ui` 与调试开关从产品入口移除（走 CLI 或测试夹具）。
  `runApp` 在 product_mode 下对未知参数 `exit 2`。
- **测试面**：测试没有自己的执行臂（`lift-session` 的解释器已于 P0b 批次 4 删除）；
  唯一的执行臂是 AOT，它也不构成"产品还有第三条执行路径"。
- **静态库环（已知）**：`ui → win32-obj`（`intent_executor` → `WindowManager`）与
  `win32-obj → ui`（`present_sdl` → 合成入口）互为依赖。win32（MSVC / lld-link 多趟）已验证；
  GNU ld / ld64 若报未定义，用 `$<LINK_GROUP:RESCAN,...>` 显式解，⛔ 不要靠调源顺序掩盖。
- **S2 之后仍在的越层边（登记，未修）**：
  - `core → host`：`core/com.cpp` include `host/audio.h`（调 `AudioEngine::installFeederShim`）；
    这是**链接期**依赖，不是头文件风格问题。要消掉需把 feeder-shim 注册改成函数指针 / 接口。
  - `core → aot`（仅头）：`core/fault_state.h` include `aot/lift_abi.h`；`gen` 与 `win32-shim` 也 include 它。
    最小修法是把 `lift_abi.h` 放到 `core/`（定义仍留 `aot/lift_abi.cpp`），待下一轮收。
  - `core/host_services.h → host/message_box.h`（`ModalSpec` / close 策略是 host 类型）。
  - `ui → win32-obj`：`intent_*` / `plugin.h` include `win32-obj/{input,pointer_core,host_window}.h`；
    CMake 的 `win32-obj → ui` 是另一条边（见上条静态库环）。
  - `host/gpu_raster.h` / `host/ui_readings.h` 的实现在 `win32-obj/d3d9_gpu.cpp`（头在 host、实现在上层）。
  - （已消除）`lift-interp` / `lift-session` 曾 include `aot/` / `win32-*`：那是测试面的越层边，
    随两条 target 在 P0b 批次 4（2026-12-10）删除**结构性消失**（不再是"登记未修"）。
