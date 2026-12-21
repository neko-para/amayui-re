# CTX — 交接快照（2026-12-21 · Windows x64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（同日早先的 ABI-only 原型快照）已整体替换。
> 代码/方案基线：`d12e6518`（`feat: classify import thunks in ABI prototype`）；本 CTX 更新单独提交，HEAD 以 `git log -1` 为准。
> 当前优先级：**先把 ABI-only 流程做成可复用的 ABI 探测前端；随后再做真 C++ 语义函数体生成**。当前不是 WinMain 可执行/完整函数体生成状态。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `E:\Projects\amayui-re`；Windows x64；当前活动车道 `main`（另有 `E:\Projects\amayui-re-dev` 工作树 `f507ed1d`，落后于 main、未用于本线） |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja/clang-cl） |
| 当前代码 | 清理后的 ABI-only 前端 + 原型；保留 decoder/IR、CFG/统一分析、函数发现/extent、`AbiFacts`、ABI model/inference、`FunctionTable`、只读 PE 读取、最小 CLI；并新增 import-thunk 分类（`src/analysis/thunk_classification.{h,cpp}`） |
| 已删除 | Action IR/P1–P7、guest 寄存器/flags 输出模型、静态 vtable/call-plan/对象归属、旧 x86-state 测试、本 app 的 EH/threads/memory/shim/CRT/旧 loader 运行期等 |
| 当前可运行 | `age_engine_abi_prototype`（ABI-only + import-thunk 分类，不生成函数体）；`age-engine --version/--help`；契约探针 |
| 当前不能 | 生成真 C++ 函数体、执行 WinMain/PE entry、运行 guest、真 C++ 语义 emitter/runtime 均未实现 |
| 测试现状 | 3 条 CTest：CLI、contracts、ABI 原型（资产门）；本轮具名构建与 3/3 测试已通过，未跑全量 |
| 旧 x86 对照 | `apps/emulator-lift` 的 x86 AOT 保留不动；本线不改它，后续 shim/runtime 只按当前方案复制/适配 |

按 `git ls-files apps/age-engine`（去掉 7 个顶层元数据/文档文件）当前为 44 个代码/头/测试文件、15,912 行；原 `apps/age-engine` 253 个 tracked 文件中删除 205 个（清理报告快照见 `docs/05-redesign/2026-12-21-lift-evidence/cleanup.md`）。

## 2. 当前目标口径（2026-12-21 三审/当前）

- 产物是**真 C++ 语义**的 C++ 代码：**不生成** guest 寄存器/EFLAGS/FENV/x87/SSE 状态；C++ 不能直接表达的语义用**编译器 intrinsic 或项目 soft 实现**；识别而非模拟。
- 双架构：**win x64 + macOS arm64**；不使用 host x87；generated code/helper 不依赖 host x87/FENV 状态。
- 调用必须是 typed C++；vtable/函数指针使用动态 typed 分派（手动 vtable/typed function pointer）；不做静态目标/对象解析，不做 FFI/任意参数派发。
- `age-engine` 是这条真 C++ 语义线；`emulator-lift` 的 x86 AOT 是旧实现，不是 codegen 基线。
- 规模方向：大规模自动翻译 + 少量局部手动；手动只做函数内局部点，prologue/epilogue/CFG/ABI/frame 仍自动；**不设 90/95 固定门槛**；不是通用反汇编器。
- 当前已确认：清理/ABI-only 原型已授权；`age-engine` 为当前载体；import-thunk 分类已实现（不推断 typed ABI）。
- **用户 2026-12-21 补充口径**：先前列出的“仍待定/未定设计项”本质是**尚未设计**，不是多个方案可选；按工程判断推进即可。**EH/SEH 结构语义延后**，后续可先跳过异常相关函数（其余函数仍很多）；实现跳过前需定义“异常相关”的范围（注意：当前 53 个 seed 闭包中 5 个函数、含 seed `0x004BA890`，`eh_frame_prologue=true`）。
- 尚未设计、当前不阻塞 ABI-only 前端的项：目标集合/统计分母、typed 间接调用/vtable 契约、EH/SEH 结构语义（延后）、shim/runtime per-API 复用、varargs/sret/`this`、双架构 intrinsic/soft 实现策略。

## 3. ABI-only 原型现状

- seed：`WinMain@16`（`0x004BA890`）+ 深度 1 直接调用闭包，共 **53 个函数**。
- 流程：`PE 读取 → 函数发现 → import-thunk 分类 → extent → 解码/统一分析 → AbiFacts → generic ABI inference → ABI 报告`。
- 本次读数（d12e6518 实测）：
  - 闭包 53 = **14 个 import thunk + 39 个 body 函数**；import thunk 为 13 个 `0x005C33xx`（poly 段）+ `0x004BC2A2`（.text 段，IMM32!ImmAssociateContext）。
  - `extent_ok=39`、`extent_complete=39`、`analysis_ok=28`、`abi_ok=24`。
  - `total_instructions=7313`（含 14 条 thunk jmp；`body_instructions=7299`）；call sites 349（direct 262、indirect unresolved 87）；direct targets：abi_failed 40、import_thunk 14、outside_closure 139。
  - JSON failures 55 = analysis 11 + ABI 4 + call_site_target_abi_failed 40；extent incomplete 0。剩余 analysis 11：op_unclassified 5、frameless frame_prologue 2、legacy prefix 2、frame epilogue 1、instruction form 1；ABI 4：`facts_ret_imm_bytes` 1（`0x004350E0`）+ `facts_tail_jump` 3（`0x00454920`、`0x0048E620`、`0x0048E720`）。
  - seed ABI 仍是 **body-only inferred**：推断为 3 个 I32 栈参数（保留 hole）、`I32/EAX` 返回、callee cleanup 16；**未做调用点确认**，未生成任何函数体。
  - `generated_function_bodies: 0`、`x86_state_cxx_emitted: false`；保留树没有 emitter 源码。
- import-thunk 分类（d12e6518）：
  - 严格判定：入口在 executable/raw-backed 节；恰 6 字节 `FF 25 <disp32>`；decoded 为 `Op::Jmp`/`BranchKind::IndirectMem`、单 32 位绝对内存操作数、无 base/index/前缀；`disp32` 命中 `PeImage::imports[].slot_ea`。
  - 不读 IAT 槽值、不跟踪 DLL/符号、不按名字推断 ABI、不解析 vtable/对象；不改变 analyzer 对 `jmp [mem]` 的拒绝。
  - thunk 仍在 seed 闭包与 `functions[]` 中，并在 `import_thunks[]` 记录 import 身份；指向 thunk 的调用点绑定为 `import_thunk`（无 typed signature）；不再计入 extent/analysis/ABI 失败。
  - 原型内有独立 raw-byte + PE imports 自检（`IMPORT_THUNK_CLASSIFICATION_MISMATCH`），不一致时退出码非 0，`age-engine-abi-prototype` CTest 会失败。
- 显式失败/未解决仍保留：29 个 body 函数中 11 个 analysis 失败（明细见上）、4 个 ABI 失败、87 个 indirect call unresolved；这些不能用 x86 状态或旧 pipeline 兜底。

归档原型报告：`docs/05-redesign/2026-12-21-lift-evidence/abi-only-prototype.md` 是**清理后、import-thunk 分类前的快照**（53/28/24、25 analysis、14 extent）；当前读数以本节与 `apps/age-engine/IMPLEMENTATION_STATUS.md` 为准。清理报告：`docs/05-redesign/2026-12-21-lift-evidence/cleanup.md`。

## 4. 技术调研结论（反汇编/数据流）

调研报告：`docs/05-redesign/2026-12-21-lift-evidence/disasm-research.md`（归档快照，2026-12-21 只读调研）。

- ABI 探测是成熟数据流问题：最小集合为 CFG/函数边界、栈/帧 abstract interpretation、entry live-in、栈参数读、liveness、reaching definitions、normal return/`ret imm`、call-site/返回使用事实、caller+callee 约束式调用约定推断；**ABI-only 不需要全 SSA/dominators/源码类型推断/decompiler variable merging**。
- 后续函数体生成需要函数内 value/flag graph、flag liveness/condition fusion、idiom recognition；仍不需要通用 decompiler；SSA/寄存器分配/优化交给宿主 C++ 编译器；guest memory 作为不透明 helper；不做 memory SSA/points-to/源变量类型恢复。
- 复用现有 decoder 与 `AbiFacts → AbiEvidence/policy → AbiInference`；Ghidra/IDA/Binary Ninja/RetDec/angr 作为离线 oracle/算法来源，不嵌入；SoftFloat 等作为 x87 80-bit/舍入/异常的 value-level 参考，显式 mode/helper，不把全局 FENV 暴露为 guest 状态。
- 主要风险：间接/vtable typed 契约、EH/SEH funclet/filter、varargs/sret/`this`、x87/FP 异常、guest x86 与 host ABI/layout 差异、编译器优化削弱 liveness、C++ UB。
- 下一步自然增量：backward liveness/栈槽 reaching definitions、caller/callee 双侧佐证（unused/extra args、return use）、multi-signature variant；EH 隔离按用户口径延后/跳过；import/thunk 分类已完成（d12e6518）；间接调用没有 typed table/contract 时继续 unresolved；tail-jump/forwarder ABI 保持 fail-closed。

## 5. 下一步（按顺序）

1. 继续增强 ABI-only 前端：**backward liveness / 栈槽 reaching definitions**（为 call-site/return 佐证打底）→ **call-site/return 双侧佐证** → multi-signature variant；让原型失败集下降并保持 fail-closed。EH 隔离按用户口径延后/跳过（先定义“异常相关”范围，避免误跳过 seed）。
2. 尚未设计的项（按工程判断后续设计，不作为阻塞）：typed 间接调用/vtable 契约、shim/runtime per-API 复用、varargs/sret/`this`、双架构 intrinsic/soft 实现策略；EH/SEH 结构语义延后。
3. 再实现真 C++ 语义函数体 emitter：flags→C++ 条件、C++ 不能表达语义的 intrinsic/soft（x87/SSE/fenv/取整/进位）、typed 调用、手动 vtable/函数指针、host stack in arena/LEA；不重建旧 Action/out pipeline。
4. 目标集合/统计分母与 P0 覆盖清点随后定；不设 90/95 固定门槛。注意：`docs/05-redesign/2026-12-21-lift-technical-plan-revision.md` 与审计文本仍写“P0 覆盖清点优先”，与本交接的当前顺序不一致，后续需要同步或由用户重新定序。

## 6. 构建 / 验证

```powershell
cd E:\Projects\amayui-re
cmake --build apps/age-engine/out --target age_engine_abi_prototype age-engine age_engine_contracts_probe --parallel 4
ctest --test-dir apps/age-engine/out -R '^(age-engine-cli-version|age-engine-contracts|age-engine-abi-prototype)$' --output-on-failure
apps/age-engine/out/bin/age_engine_abi_prototype.exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x004BA890
```

- 只跑改动面具名测试；不把全量 CTest 当日常门禁。d12e6518 上具名 3 条测试 3/3 通过；未跑全量。
- 原型自检：`classification_ok=yes expected_import_thunks=14 classified_import_thunks=14`；guard 不一致时退出非 0。
- 当前树没有全量 suite；旧 `out/bin` 可能有 gitignored 历史二进制，不作为当前 target/结论。
- 本轮已提交：`d855bdfc`（归档 6 份 `.tmp` 报告到 `docs/05-redesign/2026-12-21-lift-evidence/`）、`daddafa4`（归档 README 的源/HEAD/工作区 sha256 与行尾说明）、`d12e6518`（import-thunk 分类 + 文档）；本 CTX 更新单独提交。

## 7. 关键链接

- 当前方案：[docs/05-redesign/2026-12-21-lift-technical-plan-revision.md](docs/05-redesign/2026-12-21-lift-technical-plan-revision.md)
- 当前审计：[docs/05-redesign/2026-12-21-lift-plan-audit.md](docs/05-redesign/2026-12-21-lift-plan-audit.md)
- 代码/构建/测试：[apps/age-engine/README.md](apps/age-engine/README.md)
- 当前实现边界：[apps/age-engine/IMPLEMENTATION_STATUS.md](apps/age-engine/IMPLEMENTATION_STATUS.md)
- import-thunk 分类接口：[apps/age-engine/src/analysis/thunk_classification.h](apps/age-engine/src/analysis/thunk_classification.h) · 实现：[thunk_classification.cpp](apps/age-engine/src/analysis/thunk_classification.cpp)
- 调研/评审/语料/原型报告已归档到 [docs/05-redesign/2026-12-21-lift-evidence/README.md](docs/05-redesign/2026-12-21-lift-evidence/README.md)（归档快照，不作为稳定 truth）；相关原始产物仍在 `.tmp/lift-*`。
- 本轮子代理分析/复审（gitignored，不作稳定 truth）：`.tmp/age-engine-abi-next/analysis.md`、`decisions.md`、`impl-report.md`、`review.md`。

## 8. 交接口径

- 不要复活已删除的 Action IR/pass、guest-register/flags 输出、静态 vtable/call-plan、旧 x86-state 测试。
- 不要把 ABI-only 原型说成真 C++ 函数体生成，不要说 WinMain 可执行；当前没有运行期/EH/shims/CRT/内存/线程。
- 不要修改/复用 emulator-lift 的 x86 AOT codegen；其 shim/runtime 只按当前方案复制/适配。
- import-thunk 只做结构分类与身份绑定：不读 IAT 槽值、不跟踪 DLL、不按名字推断 typed ABI、不修改 analyzer 拒绝、不把它静默丢出闭包；分类自检必须保持会让 CTest 红。
- tail-jump/forwarder ABI 保持 fail-closed；EH/SEH 结构语义延后，不能把“有 EH prologue”直接当作可跳过条件（seed 本身也有）。
- 后续代码生成前先定 typed 间接调用/vtable 契约；“尚未设计”项按工程判断推进，发现真正的硬反证/需要产品取舍时停下汇报；不用 FFI 或 x86 状态兜底。

## 9. 当前待确认 / 文档漂移

- `git worktree list` 有 `main`（`d12e6518`）与 `dev`（`f507ed1d`，落后 75 个提交，age-engine 仍是旧树）；本轮只在 `main` 工作。若后续代码要走 dev 车道，先按 `AGENTS.md §14` 做 `git -C E:\Projects\amayui-re-dev merge --ff-only main` 并处理 dev 的构建/资产。
- 方案/审计文本仍写 P0-first；当前 CTX/本轮按 ABI-only 前端优先推进，需后续同步或重新定序。
- 方案 §2.2 要求调用点 ABI 探测，§3 又写“不做 call-arg 语义归属”；若下一轮做 call-site/return 佐证，按“允许机械 ABI/布局事实、禁止对象/vtable 目标语义归属”理解并同步措辞。
- `docs/05-redesign/README.md` 末尾仍写“目前只有方案口径，没有实现”（陈旧，未改）。
- EH/SEH“跳过异常相关函数”尚未定义具体判定（当前 seed 闭包 5/53 有 `eh_frame_prologue=true`，含 seed）。
