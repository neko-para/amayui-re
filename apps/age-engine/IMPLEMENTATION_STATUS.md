# age-engine 实现状态

> 状态文档（非稳定契约）：只保留当前阶段、不可执行边界与“怎么查”。设计真源是 [2026-12-21 技术方案](../../docs/05-redesign/2026-12-21-lift-technical-plan-revision.md) 与 [审计](../../docs/05-redesign/2026-12-21-lift-plan-audit.md)；2026-12-17 模块设计是历史背景。构建/落点见 [README.md](README.md)。

## 当前阶段

- **2026-12-21 清理已完成**：删除了 Action IR/P1–P7/ActionLowerer、guest 寄存器/flags 输出模型、静态 vtable/call-plan、旧输出/生成校验、旧 x86-state 测试，以及本 app 的 EH/threads/memory/shim/CRT/旧 loader 运行期等非 ABI 原型所需模块。保留的是解码/IR、函数发现、extent、CFG/统一分析、`AbiFacts`、ABI model/inference/FunctionTable、只读 PE 读取和最小入口。**不保留旧 pipeline 作为兼容路径。**
- **ABI-only 原型已可运行**：seed 为 `WinMain@16`（`0x004BA890`）及其直接调用闭包，走 PE 读取 → 函数发现 → import-thunk 分类 → extent → 解码/统一分析 → `AbiFacts` → generic ABI 推断 → ABI 报告。原型不生成 C++ 函数体、不执行 WinMain。
- 原型的 ABI 是 **body-only inferred**，不是调用点确认的最终 ABI；不解析间接/vtable 目标，不引入 FFI/任意参数派发。当前简化规则：固定 EBP 帧的正偏移栈槽（读或写）是调用者参数，写入 `[ebp+8+4k]` 是参数赋值；`ret imm` 对 cleanup 权威（只要求各 normal return 一致，不再要求等于读槽跨度）；`written_before_read`/`stack_slot_analysis_unknown` 是诊断事实，不再是 shared ABI gate。ABI 失败保留尾跳转、entry live-in/ECX role、exit/EAX 返回等形态；分析失败（未统一分类指令、部分 frameless prologue、legacy prefix 等）也保留为显式失败。
- **import thunk 单独分类**：入口严格匹配 6 字节 `FF 25 <PE import slot>`（executable raw-backed 节、无任何前缀、disp32 命中 PE imports 的 slot）时，在 extent/analysis 之前分类为 import thunk；不读 IAT 槽值、不跟踪 DLL/符号、不推断 typed ABI（不生成 `GuestAbi`），也不改变 analyzer 对 `jmp [mem]` 的拒绝。thunk 仍保留在 seed 闭包与 `functions[]` 中，并另在 `import_thunks[]` 记录 import 身份；它们不再计入 extent/analysis/ABI 失败，指向 thunk 的调用点按 import 身份绑定（无 typed signature）。原型内另有独立 raw-byte + PE imports 自检，分类不一致时退出码非 0（CTest `age-engine-abi-prototype` 会失败）。
- **没有真 C++ 函数体 emitter；有 ABI 骨架 driver**：`age_engine_analysis` 只到解码/CFG/事实/ABI；`age_engine_body_skeleton_gen` 用简化 body ABI 路径 + 可选 manual override 生成签名+空体占位（不是函数体 emitter）；`age_engine_function_skeleton_gen` 保留旧 strict ABI 路径。仍没有 flags→C++ 条件、x87/SSE/fenv/进位溢出 intrinsic/soft、typed 调用/vtable 分派、host stack/LEA/地址分析、局部变量/函数体逻辑，也没有运行期。
- **ABI skeleton 已覆盖冻结目标全量**：whole-game **5,550 组**（game/entry 3,813 + library/collapsed 1,737）= 3,813 proc + 1,676 collapsed FUNCTION owner + 61 label-only；CHUNK 归 owner（122 个 CHUNK 不独立成组）。body ABI driver 生成 **5,550 个 skeleton 定义、5,550 行 manifest、0 unsupported**；自动 4,713、人工签名覆盖 837 个函数 / 87 个签名组（handler 544 函数为 1 组；非 handler 293 函数 / 86 组）。人工 override 数据与组/range sidecar 目前是 `.tmp/age-abi-all` 的本地输入，未入库。
- **当前方向澄清**：`age-engine` 就是无 trampoline 的 C++ 执行模型；**不重建高层 CFG、类型、对象/类布局**，不把 decompiler 式源结构恢复作为任务。对象/数据用 opaque byte arena + 句柄；函数体允许逐指令降低为 C++ 操作；需要的类型只在调用边界（函数 ABI 签名、调用点/函数指针/vtable 的 C++ 签名）；直接/typed 间接调用，无 FFI、无 trampoline。
- ABI-only 原型中仍有未解决形态和 body-only 局限；这些不能用 x86 状态/旧 pipeline 兜底。当前没有“WinMain 可执行”或“已生成全部/大部分真 C++ 函数体”的声称。

## 当前边界

- 目标平台为双架构（win x64 + macOS arm64）；不使用 host x87 模拟；C++ 无法直接表达的语义用编译器 intrinsic 或项目 soft 实现，识别而非模拟。
- 不再生成 guest 寄存器/EFLAGS/FENV/x87/SSE 状态；调用必须是 typed C++，vtable/函数指针走动态 typed 分派，不做静态目标解析、不用 FFI。
- 当前树中**没有**：真 C++ 语义 emitter、flags→C++ 条件、x87/SSE/fenv/取整/进位语义的 intrinsic/soft 实现、typed 间接调用/vtable 契约、host stack in arena/LEA/地址分析、EH/SEH、Win32 shim、CRT、线程/TLS、guest memory/arena/runtime。这些不能从已删除的旧模块“顺便”恢复；后续按当前方案复制/适配或新实现。
- **不做**：高层 CFG 重建、类型/对象/类布局重建、decompiler 式源结构恢复；对象/数据用 opaque arena/句柄，函数体允许逐指令降低；需要保留的类型只在调用边界（ABI 签名、调用点/函数指针/vtable 的 C++ 签名），不做目标 EA 解析/多 ABI 派发/trampoline/FFI。
- 仍未定的设计项（不阻塞 ABI-only 原型，进入内部代码生成前要定）：目标统计/分列（whole-game 5,550 已确认纳入；无固定 90/95 门槛）；typed 间接调用/vtable 的精确契约；EH/SEH 结构性语义的识别/表达方式；shim/runtime 的 per-API 复用矩阵；双架构下 intrinsic/soft 的实现策略。

## 当前 ABI-only 原型的边界

- 输入：当前 AGE PE 文件与 seed EA；当前 seed 的直接调用闭包，不是最终目标分母。
- 流程：PE 读取 → 函数发现 → import-thunk 分类 → extent → 解码/统一分析 → `AbiFacts` → generic ABI 推断 → 诊断/签名报告。
- 输出：ABI facts/签名/失败诊断与 import-thunk 身份（`import_thunks[]`/`functions[]`）的文本与 JSON 报告；`generated_function_bodies: 0`，`x86_state_cxx_emitted: false`。骨架 driver：
  - `age_engine_function_skeleton_gen`（旧 strict ABI 路径）：输入 PE + 函数清单 TSV，输出 `skeleton.cpp`（仅成功函数的签名+空体占位）/`manifest.tsv`（覆盖全部输入）/`unsupported.txt`（失败清单）；
  - `age_engine_body_skeleton_gen`（当前简化 body ABI 路径）：输入 PE + 函数组 TSV + 可选 manual override，输出同三件套；5,550 组全量生成、0 unsupported。
  - 生成物由调用方指定目录（本机 `.tmp/`），不入库。
- 限制：body-only 推断、未做调用点签名确认、import thunk 只分类并绑定 import 身份而未建模 typed ABI/shim 契约、未做间接调用/函数指针解析、未覆盖 x87/SSE/fenv/取整/进位/typed vtable 等后续语义；函数骨架的栈参数/ECX this/EAX 返回暂为占位，byval/varargs 等 ABI 形状、返回宽度/策略、局部变量和函数体逻辑未做；`stack_slot_analysis_unknown` 只作诊断/形状标记，未建模 byval/varargs 形状；`ret imm` 不填空洞；部分未验证形态明确失败。**不重建对象类型/类布局；函数指针/vtable 的 typed handle 表与 body emitter/runtime 仍是后续工作。**

## 怎么查

```powershell
ctest --test-dir apps/age-engine/out -N
ctest --test-dir apps/age-engine/out -R '^(age-engine-cli-version|age-engine-contracts|age-engine-abi-liveness|age-engine-body-abi|age-engine-abi-prototype)$' --output-on-failure
# 需 .tmp/age-abi-all 的冻结 group/range sidecar 时才注册：
ctest --test-dir apps/age-engine/out -R '^age-engine-group-corpus$' --output-on-failure
git log --oneline -- apps/age-engine
```

- 原型命令/seed 与输出约定见 [`README.md`](README.md)。
- 函数骨架（旧 strict）：`out/bin/age_engine_function_skeleton_gen <PE> <functions.tsv> <out-dir>`；函数清单 TSV 当前由语料 `.lst` 的 proc 起点导出，生产函数发现后置。
- 全量 ABI 骨架（body ABI）：`out/bin/age_engine_body_skeleton_gen <PE> <groups.tsv> <out-dir> [manual-overrides.tsv]`；group/range sidecar 与 manual override 当前是 `.tmp/age-abi-all` 的本地输入，不入库；输出 `skeleton.cpp`/`manifest.tsv`/`unsupported.txt`。
- 原型/清理报告（归档快照，非稳定 truth）：`docs/05-redesign/2026-12-21-lift-evidence/abi-only-prototype.md`、`docs/05-redesign/2026-12-21-lift-evidence/cleanup.md`。
- 设计范围/审计见 [`2026-12-21 技术方案`](../../docs/05-redesign/2026-12-21-lift-technical-plan-revision.md) 与 [`审计`](../../docs/05-redesign/2026-12-21-lift-plan-audit.md)。
