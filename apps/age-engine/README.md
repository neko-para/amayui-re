# age-engine

AGE 原机器码的 lift 引擎项目。按 `docs/05-redesign/2026-12-17-lift-module-design/` 的设计，构建期把 guest x86-32 代码翻译成低层 C++，由宿主编译器编译；运行期只执行生成物 + runtime，不重新解码/翻译 guest 指令，不以 LLVM IR 为主产物，也不继承 `apps/emulator-lift` 的 AOT/LLVM IR 形状或旧假设。

设计真源（实现必须服从，不在此复述或改写 B1–B22）：

- [`docs/05-redesign/2026-12-17-lift-module-design/README.md`](../../docs/05-redesign/2026-12-17-lift-module-design/README.md) — 模块 01–12 切分
- [`docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md`](../../docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md) — 构建/生成/验证合同（B1–B22、生成物不入库、构建树、FP 合同、退出码）

## 工程口径

- **命名空间**：全部产品代码使用 `age::engine`。
- **语言/标准**：C++20，`CXX_EXTENSIONS OFF`（不使用编译器扩展）。
- **FP 合同**：禁止 fast-math；Clang/GNU 使用 `-ffp-contract=off -fno-fast-math`，MSVC 使用 `/fp:precise`。选项加在目录级，后续所有 runtime/生成 TU 目标一并继承（设计 12 §3.4.2 / B7）。
- **源码列表**：CMake 中显式列出，不用 `file(GLOB ...)`；生成 `.cpp` 的槽位等生成物规则由模块 12 定义。
- **依赖**：不引入外部库（无 vcpkg / 第三方依赖）；只用系统 C++ 工具链构建。
- **目标**：
  - `age_engine_contracts` — 手写共享契约的 INTERFACE 库，暴露 `include/`（头文件只有这一处定义）。
  - `age_engine_core` — 内部共享核心静态库（`src/core/`，命名空间 `age::engine`）；PUBLIC 链接 `age_engine_contracts`，消费者自动获得共享头。
  - `age_engine_contracts_probe` — 共享契约的编译期探针（`tests/`），不写业务断言，产物在 `out/bin/`。
  - `age-engine` — 产品入口可执行文件（`src/entry/`），产物在 `out/bin/`。
- **CLI 入口**：只提供 `--version` 与 `--help`；版本号取自 CMake `project(... VERSION ...)`。游戏/guest 运行逻辑不在入口实现。
- **CTest**：`age-engine-cli-version` 是最小 `--version` 可运行检查；`age-engine-contracts` 运行编译期契约探针。两者都注册在根 `CMakeLists.txt` 最外层无条件位置（pure 档）。

## 模块目录映射（01–12）

`src/core/` 是共享基础（命名空间、版本、公共工具）；`src/entry/` 是产品入口。其余按模块分目录，模块文档编号与目录的对应关系固定如下；目录在实现落地时创建，不预建空目录、不写占位实现。

| 模块 | 主题 | 目录 |
|---|---|---|
| 共享 | 手写共享契约（跨模块基础类型） | `include/age/contracts/` |
| 01 | 装载 / 模块 / 启动 | `src/loader/` |
| 02 | 函数发现 / ABI 签名 / 函数表 | `src/abi/` |
| 03 | 指令解码 / IR / 低层 C++ 生成 | `src/codegen/` |
| 04 | 地址空间 / arena / 堆 / 句柄 | `src/memory/` |
| 05 | 栈 / 线程 / TLS / PTD | `src/threads/` |
| 06 | C++ EH + SEH4 | `src/eh/` |
| 07 | 硬件异常 / translator 桥 | `src/fault/` |
| 08 | RTTI / exception_ptr | `src/rtti/` |
| 09 | FP / x87 / SSE / fenv | `src/fp/` |
| 10 | Win32 shim | `src/shim/` |
| 11 | CRT / STL 运行时与 helper 替换 | `src/crt/` |
| 12 | 构建 / 生成管线与验证 | `tools/`（构建期生成/校验工具，不进运行期产品）+ `tests/`（探针/验证定义）+ 根 `CMakeLists.txt`/`CMakePresets.json` |

模块编号与主题的权威定义见设计目录的 `README.md`；本文只落目录命名口径。

### 手写共享契约（`include/age/contracts/`）

`include/age/contracts/` 是**手写**的跨模块共享契约，不是 12 的生成物；生成头只能引用这里的类型，不拥有或改写它们。每个头可独立 include，不提供汇总所有头的 god header。owner 归属：

| 头 | 内容 | owner / 模块归属 |
|---|---|---|
| `types.h` | `u8`–`u64`、`g32`、`guest_ea`、`guest_fn32`、`ModuleId`、`FnId`、`AbiId`、`RootOwnerId` | 值类型/身份为共享契约；ABI 术语与规则归 02 |
| `mode.h` | `Mode`、`PlatformTarget`、`CheckPolicy` | 12（构建/模式/检查策略） |
| `diagnostic.h` | `Diagnostic` | 12（统一诊断；跨模块不另建第二套） |
| `module.h` | `RootKind`、`ModuleFnDesc`、`ModuleScope` | 01（`ModuleFnDesc` 是 01→02 的根种子；02 只消费） |

`g32` 与 guest 地址/函数值均为 32 位，契约中不出现宿主指针或 64 位 guest 地址。`ModuleScope::includes` 的重载接受模块名或另一个 `ModuleScope`；以 `ModuleManifest` 为参数的包含判断由 01 提供。

契约探针 target 为每个契约头各编译一个独立翻译单元，因此任一头的 include 依赖缺失都会让构建失败；`age_engine_core` 通过 PUBLIC 链接获得同一 `include/` 路径。

## 构建

构建树固定为 `apps/age-engine/out`（预设 `binaryDir` 为 `${sourceDir}/out`）；同一棵树增量重建，不新建 `out-*` 树。

```bash
cd apps/age-engine
cmake --preset macos-arm64
cmake --build --preset macos-arm64
./out/bin/age-engine --version
./out/bin/age-engine --help
ctest --test-dir out -R age-engine-cli-version --output-on-failure
ctest --test-dir out -R age-engine-contracts --output-on-failure
```

Windows x64：

```bash
cd apps/age-engine
cmake --preset windows-x64
cmake --build --preset windows-x64
out\bin\age-engine.exe --version
```

> Windows 口径：`windows-x64` 预设以 `clang-cl` 作为**初始、可改**的编译器选择；参考编译器尚未由用户冻结，且该预设尚未在 win 上实测，不得把 `clang-cl` 当成已冻结结论。冻结/实测后以预设与本节同步为准。

## 生成物规则

遵循设计 12 的 B5 与 §3.3：

- **不入库**：生成的低层 C++ 源/头/表/pin 头、生成清单/报告、对象文件、库、可执行文件、map、日志/运行记录原文。全部落在 `out/`（固定构建树）或本机 `.tmp/` 下。
- **入库**：输入 pin、override/策略、测试与验证定义、生成器源码与手写 runtime 源码。这些由 `apps/age-engine/.gitignore` 与设计 12 约束，不依赖根 `.gitignore` 的偶然匹配。
- 生成物规则由模块 12 定义；生成物的生成与校验归模块 12，不在入口或核心库里生成 guest 代码。
