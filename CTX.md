# CTX — 交接快照（2026-12-21 · Windows x64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（2026-12-18，WinMain/旧模块设计阶段）已整体替换。
> 代码/方案基线：`8a5dacc7`（`feat: rebuild age-engine around ABI-only prototype`，含清理后的代码、ABI-only 原型、当前方案/审计与 README/status）。本 CTX 更新单独提交；HEAD 以 `git log -1` 为准。
> 当前优先级：**先把 ABI-only 流程做成可复用的 ABI 探测前端；随后再做真 C++ 语义函数体生成**。当前不是 WinMain 可执行/完整函数体生成状态。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `E:\Projects\amayui-re`；Windows x64、单树 `main` |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja/clang-cl） |
| 当前代码 | 清理后的 ABI-only 前端 + 原型；保留 decoder/IR、CFG/统一分析、函数发现/extent、`AbiFacts`、ABI model/inference、`FunctionTable`、只读 PE 读取、最小 CLI |
| 已删除 | Action IR/P1–P7、guest 寄存器/flags 输出模型、静态 vtable/call-plan/对象归属、旧 x86-state 测试、本 app 的 EH/threads/memory/shim/CRT/旧 loader 运行期等 |
| 当前可运行 | `age_engine_abi_prototype`（ABI-only，不生成函数体）；`age-engine --version/--help`；契约探针 |
| 当前不能 | 生成真 C++ 函数体、执行 WinMain/PE entry、运行 guest、真 C++ 语义 emitter/runtime 均未实现 |
| 测试现状 | 只有 3 条 CTest：CLI、contracts、ABI 原型（资产门）；本次清理后具名 build 与这 3 条已通过，未跑全量 |
| 旧 x86 对照 | `apps/emulator-lift` 的 x86 AOT 保留不动；本线不改它，后续 shim/runtime 只按当前方案复制/适配 |

代码/头/测试保留约 42 文件、15,310 行；原 `apps/age-engine` 253 个 tracked 文件中删除 205 个（清理报告读数，`docs/05-redesign/2026-12-21-lift-evidence/cleanup.md`）。

## 2. 当前目标口径（2026-12-21 三审/当前）

- 产物是**真 C++ 语义**的 C++ 代码：**不生成** guest 寄存器/EFLAGS/FENV/x87/SSE 状态；C++ 不能直接表达的语义用**编译器 intrinsic 或项目 soft 实现**；识别而非模拟。
- 双架构：**win x64 + macOS arm64**；不使用 host x87；generated code/helper 不依赖 host x87/FENV 状态。
- 调用必须是 typed C++；vtable/函数指针使用动态 typed 分派（手动 vtable/typed function pointer）；不做静态目标/对象解析，不做 FFI/任意参数派发。
- `age-engine` 是这条真 C++ 语义线；`emulator-lift` 的 x86 AOT 是旧实现，不是 codegen 基线。
- 规模方向：大规模自动翻译 + 少量局部手动；手动只做函数内局部点，prologue/epilogue/CFG/ABI/frame 仍自动；**不设 90/95 固定门槛**；不是通用反汇编器。
- 当前已确认：清理/ABI-only 原型已授权；`age-engine` 为当前载体。未定设计项：目标集合/统计分母、typed 间接调用/vtable 契约、EH/SEH 结构语义、shim/runtime per-API 复用、varargs/sret/`this`、双架构 intrinsic/soft 实现策略。

## 3. ABI-only 原型现状

- seed：`WinMain@16`（`0x004BA890`）+ 深度 1 直接调用闭包，共 **53 个函数**。
- 流程：`PE 读取 → 函数发现 → extent → 解码/统一分析 → AbiFacts → generic ABI inference → ABI 报告`。
- 本次读数（清理报告/原型报告）：extent-ok 53、analysis-ok 28、body-only ABI-ok 24；约 7,313 条指令、349 个调用点；87 个 indirect call 保持 unresolved。
- seed ABI 是 **body-only inferred**：推断为 3 个 I32 栈参数（保留 hole）、`I32/EAX` 返回、callee cleanup 16；**未做调用点确认**，未生成任何函数体。
- 显式失败保留：25 个分析失败（op_unclassified、部分 frameless frame、legacy prefix、间接 jmp/import thunk 等）、4 个 ABI 失败（尾跳转、`ret_imm`/栈参数不一致）、14 个 extent incomplete；这些不能用 x86 状态或旧 pipeline 兜底。
- 原型 JSON/标准输出记录 `generated_function_bodies: 0`、`x86_state_cxx_emitted: false`；保留树没有 emitter 源码。

完整原型报告：`docs/05-redesign/2026-12-21-lift-evidence/abi-only-prototype.md`（归档快照）。清理报告：`docs/05-redesign/2026-12-21-lift-evidence/cleanup.md`。

## 4. 技术调研结论（反汇编/数据流）

调研报告：`docs/05-redesign/2026-12-21-lift-evidence/disasm-research.md`（归档快照，2026-12-21 只读调研）。

- ABI 探测是成熟数据流问题：最小集合为 CFG/函数边界、栈/帧 abstract interpretation、entry live-in、栈参数读、liveness、reaching definitions、normal return/`ret imm`、call-site/返回使用事实、caller+callee 约束式调用约定推断；**ABI-only 不需要全 SSA/dominators/源码类型推断/decompiler variable merging**。
- 后续函数体生成需要函数内 value/flag graph、flag liveness/condition fusion、idiom recognition；仍不需要通用 decompiler；SSA/寄存器分配/优化交给宿主 C++ 编译器；guest memory 作为不透明 helper；不做 memory SSA/points-to/源变量类型恢复。
- 复用现有 decoder 与 `AbiFacts → AbiEvidence/policy → AbiInference`；Ghidra/IDA/Binary Ninja/RetDec/angr 作为离线 oracle/算法来源，不嵌入；SoftFloat 等作为 x87 80-bit/舍入/异常的 value-level 参考，显式 mode/helper，不把全局 FENV 暴露为 guest 状态。
- 主要风险：间接/vtable typed 契约、EH/SEH funclet/filter、varargs/sret/`this`、x87/FP 异常、guest x86 与 host ABI/layout 差异、编译器优化削弱 liveness、C++ UB。
- 下一步自然增量：backward liveness/栈槽 reaching definitions、caller/callee 双侧佐证（unused/extra args、return use）、EH 隔离、import/thunk 分类、多签名 variant；间接调用没有 typed table/contract 时继续 unresolved。

## 5. 下一步（按顺序）

1. 增强 ABI-only 前端：liveness/reaching definitions、call-site/return 双侧 corroboration、EH 隔离、import/thunk 分类、multi-signature variant；让原型失败集下降并保持 fail-closed。
2. 在这之前/并行定下 typed 间接调用/vtable 契约、EH/SEH 结构语义、varargs/sret/`this`；不得用静态对象解析或 FFI 兜底。
3. 再实现真 C++ 语义函数体 emitter：flags→C++ 条件、C++ 不能表达语义的 intrinsic/soft（x87/SSE/fenv/取整/进位）、typed 调用、手动 vtable/函数指针、host stack in arena/LEA；不重建旧 Action/out pipeline。
4. 目标集合/统计分母与 P0 覆盖清点随后定；不设 90/95 固定门槛。

## 6. 构建 / 验证

```powershell
cmake --build apps/age-engine/out --target age_engine_abi_prototype age-engine age_engine_contracts_probe --parallel 4
ctest --test-dir apps/age-engine/out -R '^age-engine-(cli-version|contracts|abi-prototype)$' --output-on-failure
out\bin\age_engine_abi_prototype.exe corpus\assets\age\AGE.EXE__dumped.sectfix.EXE 0x004BA890
```

- 只跑改动面具名测试；不把全量 CTest 当日常门禁；3 条具名测试本次已通过。
- 当前树没有全量 suite；旧 `out/bin` 可能有 gitignored 历史二进制，不作为当前 target/结论。
- 不 commit 未复审改动；本次代码/方案已在 `8a5dacc7` 提交；本 CTX 提交单独记录。

## 7. 关键链接

- 当前方案：[docs/05-redesign/2026-12-21-lift-technical-plan-revision.md](docs/05-redesign/2026-12-21-lift-technical-plan-revision.md)
- 当前审计：[docs/05-redesign/2026-12-21-lift-plan-audit.md](docs/05-redesign/2026-12-21-lift-plan-audit.md)
- 代码/构建/测试：[apps/age-engine/README.md](apps/age-engine/README.md)
- 当前实现边界：[apps/age-engine/IMPLEMENTATION_STATUS.md](apps/age-engine/IMPLEMENTATION_STATUS.md)
- 调研/评审/语料/原型报告（`lift-disasm-research`、`lift-plan-review`、`lift-corpus-shape`、`lift-cleanup`、`lift-abi-prototype`）已归档到 [docs/05-redesign/2026-12-21-lift-evidence/README.md](docs/05-redesign/2026-12-21-lift-evidence/README.md)（归档快照，不作为稳定 truth）；相关原始产物仍在 `.tmp/lift-*`。

## 8. 交接口径

- 不要复活已删除的 Action IR/pass、guest-register/flags 输出、静态 vtable/call-plan、旧 x86-state 测试。
- 不要把 ABI-only 原型说成真 C++ 函数体生成，不要说 WinMain 可执行；当前没有运行期/EH/shims/CRT/内存/线程。
- 不要修改/复用 emulator-lift 的 x86 AOT codegen；其 shim/runtime 只按当前方案复制/适配。
- 后续代码生成前先定 typed 间接调用/vtable 与 EH/SEH 结构语义；保持 fail-closed，不用 FFI 或 x86 状态兜底。
