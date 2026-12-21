# age-engine

AGE 原机器码的 **x86→真 C++ 语义** lift 实验线。当前方向是**无 trampoline 的 C++ 执行模型**（win x64 + macOS arm64）、大规模自动翻译 + 少量局部手动；不生成 guest 寄存器/EFLAGS/FENV 等 x86 状态；C++ 能表达的用 C++，C++ 不能直接表达的语义用编译器 intrinsic 或项目 soft 实现；识别而非模拟。调用是 typed C++，虚函数/函数指针走 typed function pointer/vtable 或 opaque handle 表，不静态解析目标，不使用 FFI、不在调用点解析 EA、不经过 trampoline。90/95 不是固定门槛。

**对象/数据不重建类型**：guest memory 作为 opaque byte arena，对象指针/句柄以地址/宽度/偏移访问；不重建结构体、类、vtable 布局或高层 CFG/源结构。函数体允许**逐指令降低为 C++ 操作**（C++ 值/内存/分支/调用），不要求恢复到高层语义；但生成物仍不得出现 guest 寄存器/EFLAGS/FENV/x87/SSE 状态。需要保留的“类型”只在调用边界：函数 ABI 签名、调用点/函数指针/vtable 槽的 C++ 签名。

当前源码树是**前端 + ABI-only 原型**，不是完整 C++ 生成器：解码/函数发现/CFG/分析/ABI 推断与 ABI 报告在树内，真正的 C++ 函数体 emitter、runtime、EH/SEH、shim、CRT、内存/线程运行期均不在树内。现有两个骨架 driver：
- `age_engine_function_skeleton_gen`：旧 strict ABI 路径的签名+空体占位，analysis/ABI 失败的函数进 manifest/unsupported；
- `age_engine_body_skeleton_gen`：简化 body ABI 路径，支持函数组清单与 ABI manual override，生成签名+空体占位（不是函数体 emitter）。设计真源与当前边界：

- [`docs/05-redesign/2026-12-21-lift-technical-plan-revision.md`](../../docs/05-redesign/2026-12-21-lift-technical-plan-revision.md) — 当前目标/架构/边界
- [`docs/05-redesign/2026-12-21-lift-plan-audit.md`](../../docs/05-redesign/2026-12-21-lift-plan-audit.md) — 当前审计
- [`docs/05-redesign/2026-12-17-lift-module-design/README.md`](../../docs/05-redesign/2026-12-17-lift-module-design/README.md) — 2026-12-17 模块设计，历史/背景，与当前方案冲突处按当前方案为准

`apps/emulator-lift` 的 x86 AOT 不修改；其 shim/runtime 如后续需要，只能按当前方案复制/适配，代码生成不得沿用其 x86 寄存器物化模型。实现现状/未完成项见 [`IMPLEMENTATION_STATUS.md`](IMPLEMENTATION_STATUS.md)。

## 工程口径

- 命名空间 `age::engine`；C++20，`CXX_EXTENSIONS OFF`。
- 源码列表在 CMake 中显式列出，不用 `file(GLOB ...)`。
- 依赖：Zydis 4.1.1（MIT，经 vcpkg manifest）；当前没有 SDL/运行期依赖。
- 构建树固定为 `apps/age-engine/out`，不要新建 `out-*`。Windows 用 `windows-x64` 预设，macOS 用 `macos-arm64`。
- 测试只按改动面跑具名用例，不把全量测试当日常门禁；`ctest -N` 看当前注册项。

## 当前 target

- `age_engine_contracts` — `include/age/contracts/` 手写共享契约。
- `age_engine_core` — 版本号、只读 PE 读取、SHA-256、最小入口。
- `age_engine_analysis` — 解码/IR、CFG/统一分析、函数发现、函数 extent、`AbiFacts`、ABI model/inference/FunctionTable；不包含 C++ 函数体 emitter。
- `age-engine` — CLI 入口（当前只有 `--version`/`--help`）。
- `age_engine_abi_prototype` — ABI-only 原型（见下）。
- `age_engine_abi_liveness_guard` — ABI policy/liveness 合成守卫（纯合成字节，无资产；CTest `age-engine-abi-liveness`）。
- `age_engine_function_skeleton_gen` — 旧 strict ABI 函数骨架 driver（输入 PE + 函数清单 TSV；输出 `skeleton.cpp`/`manifest.tsv`/`unsupported.txt`；不是 CTest，也不改变 `age-engine` CLI）。
- `age_engine_body_skeleton_gen` — 简化 body ABI 骨架 driver（输入 PE + 函数组 TSV + 可选 manual override；输出同三件套；不是 CTest，也不改变 `age-engine` CLI）。
- `age_engine_body_abi_guard` — body ABI 合成守卫（CTest `age-engine-body-abi`）。
- `age_engine_group_corpus_guard` — 5,550 组冻结数据守卫（资产门控；需要 `.tmp/age-abi-all` 的 group/range sidecar）。
- `age_engine_contracts_probe` — 契约头编译检查。

## 构建 / 运行

```powershell
cd apps/age-engine
cmake --preset windows-x64
cmake --build --preset windows-x64
out\bin\age-engine.exe --version
```

macOS 用 `macos-arm64` 预设。只构建需要的目标时：

```powershell
cmake --build out --target age_engine_abi_prototype --parallel 4
```

ABI-only 原型（不生成函数体、不执行 WinMain；seed 只是原型样本，不是最终分母）：

```powershell
out\bin\age_engine_abi_prototype.exe `
  corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  0x004BA890 | Out-Host
```

原型以 PE 字节/EA 为输入，走 `PE 读取 → 函数发现 → import-thunk 分类 → extent → 解码/统一分析 → AbiFacts → generic ABI 推断 → ABI 报告`；不产生 C++ 函数体。当前它的输入只取 seed 的直接调用闭包，ABI 是 body-only 推断，尚非调用点确认的最终 ABI。import-thunk 形入口（严格 6 字节 `FF 25 <PE import slot>`）单独分类、保留在闭包中但不推断 typed ABI（不读 IAT 槽值、不跟踪 DLL）；原型内的独立 raw-byte + PE imports 自检不一致时以非 0 退出。

全量 ABI 骨架（empty body；不是 body emitter）：

```powershell
out\bin\age_engine_body_skeleton_gen.exe ^
  corpus\assets\age\AGE.EXE__dumped.sectfix.EXE ^
  <groups.tsv> <out-dir> [<manual-overrides.tsv>]
```

输入 group/range sidecar 与 manual override 目前由语料分析产物提供（本机 `.tmp/`）；生成物不入库。`age_engine_function_skeleton_gen` 保留旧 strict 路径。

## 源码布局

- `src/abi/` — canonical ABI model、generic ABI inference、最小 `FunctionTable`、body ABI/骨架提取与 manual override。
- `src/analysis/` — 函数目标发现。
- `src/codegen/` — Zydis 解码、规范化 IR/指令事实、CFG、统一 analyzer、`AbiFacts` 投影、函数 extent；**没有** C++ 函数体生成/输出/writer。
- `src/loader/` — 只读 PE parser 与 SHA-256。
- `src/entry/` — 最小 CLI。
- `include/age/contracts/` — 手写共享契约。
- `tests/` — ABI-only 原型、ABI policy/liveness 与 body ABI 合成守卫、函数骨架 driver、冻结组守卫与契约编译检查。

Action IR/P1–P7、guest 寄存器/flags 输出模型、静态 vtable/call-plan、EH/threads/memory/shim/CRT 等旧内容已从本 app 删除；不要再以“保留旧 pipeline”的方式补回来。接口/分析复用仍按当前方案逐项评估。

## 生成物规则

- 生成物（构建产物、ABI 报告、函数骨架等本地产物）放 `out/` 或本机 `.tmp/`，不入库；当前函数骨架只有空体占位，没有函数体逻辑。
- 入库的是源码、构建元数据、测试/验证定义与必要的只读契约；生成的 C++/表/pin 头等后续按当前方案另行设计。

## 怎么查

- 当前测试：`ctest --test-dir apps/age-engine/out -N`
- 具名 ABI 原型/合成守卫测试（资产存在时）：`ctest --test-dir apps/age-engine/out -R '^(age-engine-abi-prototype|age-engine-abi-liveness|age-engine-body-abi)$' --output-on-failure`
- 冻结组守卫（需 `.tmp/age-abi-all` 的 sidecar）：`ctest --test-dir apps/age-engine/out -R '^age-engine-group-corpus$' --output-on-failure`
- 变更历史：`git log --oneline -- apps/age-engine`
- 当前实现阶段/未完成边界：[`IMPLEMENTATION_STATUS.md`](IMPLEMENTATION_STATUS.md)
