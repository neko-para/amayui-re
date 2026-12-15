# U1 fs/gs 设计复审（只读）

- 复审日期：2026-12-15（win32）
- 树：`E:\Projects\amayui-re` / `E:\Projects\amayui-re-dev`；两树 HEAD 均为 `ab63a3c1`，`git status --porcelain` 均为空（C2 + S4b 已在 HEAD）。
- 性质：**只读复审**；未改产品代码 / 文档 / 需求，未构建、未跑测试、未 commit；只写本文件。
- 当前基线（读取 `docs/03-emulator/v13/s4b/logs/`，不是本轮重跑）：
  - `on-repro-gen.log:1`：`proto-dabi: specialized=811 skipped=521 of 1332`；`rg -c "fs:/gs: memory operand"` = **234**。
  - `on-repro-gen.log:132`：`skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0`。
  - `on-repro-verify-split.log:1`：`max-part=20461026 B`（上界 `20971520`，余量 510,494 B）。
  - 设计文档写的 `HEAD 105d6f5c`、`807/525`、`max-part=20341728 B` 是更早基线（`fsgs-design.md:4,8`），实现前必须换成本轮读数。

## 结论

**GO-with-fixes** — 方案 A（D 体 `%host → HostCtx.cpu → X86.fs_base/gs_base`）在现有 emitter/ABI 上**正确且可行**，所点到的 gate / 二次检查 / 段寄存器门 / 内存大小门 / split support / 单函数与闭包原型都核过，没有发现必须否定方案的代码事实。不能直接按设计原文施工：设计里的预算条款仍停留在“超 20 MiB 就停下等裁决 / 不要改 `kMaxPartBytes`”，与 2026-12-15 用户“保持 split=8、按实测提高上界”的裁决冲突；另外常量来源必须写成可钉住的 `offsetof` 或共享常量 + `static_assert`，校验必须用生成日志/IR 证明 `0x45EAC0` 真的成为 D 根（boot-240 绿不能证明）。补上下面 must-fix 后可以送实现。

## 已核事实

以下均为本次只读读代码/日志/语料得到的事实；未做任何构建或生成。

### 1. D-ABI lowering 与所有 touchpoint

- **`eaOf` 现状**：`lift_gen_emit.cpp:4447-4469`，fs/gs 分支在 `:4459-4467`，只有 `%cpu` 路径（`cpuGep(... kFsBase/kGsBase)` + `load i32`）。U 体和 D 体共用同一个 `eaOf`，D 体没有 `%cpu`（D 体签名与 prelude 在 `:11090-11104`，`%st` 由 `%host+0` 派生）。⇒ 只删 gate 不补 D 分支会生成引用未定义 `%cpu` 的 IR，是 clang 响亮红，不是静默；**D 分支必须加在 `eaOf` 里**，且加法仍必须是 `bin("add","i32",...)`（现有 `:4466` 形状）。
- **唯一 fs/gs 拒因**：`protoDabiNeedsCpuReason` (`lift_gen_emit.cpp:11146-11197`) 的 `:11191-11195` 循环是唯一来源。删这个循环即可同时影响：
  - 选择期静态 gate：`dabiUnsupportedReason` (`:2362-2394`) 在 `:2388` 调它；
  - 探针/主发射的二次硬检查：`emitProtoBody` (`:11252-11275`) 在 `:11268` 调它。
  - `emitProtoBody` 里**没有**独立的 fs/gs 判断；`:11255-11260` 的 block-level 检查只针对 shim 桩页 / host hook / plugin-init 入口。
  - ⇒ 设计说“改一处、二次检查同源”成立；但 `:11249` 注释、`:11262/:11269` 的 fail 文案仍列 `fs-gs`，属于过时口径，必须同步改。
- **要保留的门**：
  - 段寄存器**操作数**门仍应保留：`dabiUnsupportedReason` `:2379-2387`（`RegClass::Seg`），针对 `mov ax, fs` 这类，不是 `fs:` 内存。
  - 内存**大小**门仍应保留：`unsupportedReasonOf` `:265-269`（`op.mem.size != 1 && != 2 && != 4`）。它不是 `protoDabiNeedsCpuReason` 的一部分，但 D 体走 `checkSupported` (`:8554`，由 `emitInsn` 调用) 且探针会真的发射 body，所以仍会生效。若误删，`loadMemAt` 的 `default` 分支会把非 1/2 大小当 i32 load（`:4479-4492`），是静默错法。
- **single-function vs closure**：两种 D 体都有 `%host`（`:11090`、`:11104`）；wrapper 统一调用 `@lift_proto_host` (`:10951`) 与 `@lift_enter` (`:10970`)；thunk 把同一 `%host` 传给 `@g_<EA>_s` (`:10894`)。因此删 gate 对 `closure=false` 也成立，**不需要**加 closure 条件；设计“统一删除”的建议正确。
- **split / support header**：方案 A 只在 D body 内加 GEP/load，使用已有的 `%host`，**不新增符号、不新增 IR 类型/declare**。`emitProtoSupport` (`:10311`) / `emitModuleSplit` 的 support 与各份 header 都不需要改。**注意**：`@lookup_entry` 对所有实际 specialized root 固定发 `{i32 0, ptr @g_<EA>}`：`lift_gen_emit.cpp:10350-10364`（kind 0 在 `:10361`）；split 时用 effective selected 集（`:12668-12708`、`:12705`），所以只要 `0x45EAC0` 留在幸存集合，它就是 kind 0 D 根。
- **其它 fs/gs 相关代码**：`lift_struct.cpp:294,333,381` 和 `lift_iat.h:82` 也用 `seg_fs/seg_gs`，但它们是结构翻译 / IAT 槽识别谓词，**不是 D gate**；本次不需要改。全 `src` 搜 `seg_fs|seg_gs|fs:/gs` 后，除 `eaOf`、`protoDabiNeedsCpuReason`、上述分析谓词、decode 和 `x86.cpp` 语义外，没有第二个拒 D/拒 fsgs 的门。
- **过时口径散落点（代码/帮助文本）**：`lift_gen.cpp:449` 的 `--proto-dabi-skip-unsupported` 帮助仍把 `fs-gs` 列为不支持形状；`lift_gen_emit.h:639` 注释同；`lift_gen_emit.cpp:92,11144` 注释仍写 fs/gs 走 `%cpu`；`unsupportedReasonOf` 的 `:266-267` 注释也仍写 fs/gs 已内联到 `%cpu`。这些不是功能门，但 U1 后是错误口径，应改。

### 2. 常量/偏移与 `%host+52`（不能读）

- `lift_gen_emit.cpp:84` 已 `#include "aot/lift_abi.h"`；`aot/lift_abi.h:60-61` 无条件 include `core/x86.h` 与 `aot/guest_state.h`；`guest_state.h:11` 已 include `<cstddef>`；`HostCtx` 完整定义在 `guest_state.h:102-111`。⇒ **`offsetof(lift::proto::HostCtx, cpu)` 在 emitter TU 可直接使用**，不需要新增 include 依赖（这一点设计 §3.3(3) 的核实成立）。
- 布局断言：
  - `guest_state.h:110-111`：`offsetof(HostCtx,state)==0`、`offsetof(HostCtx,cpu)==272`；
  - `guest_state.h:62,68`：`GuestRegs==40`、`GuestState.s==+40`；
  - `lift_abi.cpp:84-87`：`kFsBase==offsetof(X86,fs_base)`、`kGsBase==offsetof(X86,gs_base)`；另有 `:1815-1829` 的整组 `offsetof(X86,...)` 断言（fs_base 52 / gs_base 56 / 268 之前无未归类字节等）。
  - `x87_layout.h:50-51`：`kFsBase=52`、`kGsBase=56`；**这两个偏移已被共享常量 + 运行时 static_assert 钉住**。
- `HostCtx.cpu` 目前只有 `guest_state.h:111` 的断言，没有 emitter 共享常量。**不要裸写 272**。可选：
  1. **推荐**：D 分支直接用 `offsetof(lift::proto::HostCtx, cpu)`（guest_state.h 已保证 272，生成物随布局自动跟随）；
  2. 若维持“字面量契约”风格：新增共享常量（新头或 `x87_layout.h` 旁）+ `lift_abi.cpp` 的 `static_assert(offsetof(HostCtx,cpu)==常量)`。
  - 备注：`x87_layout.h:12-15` 文件头说“发射器只依赖这份头”，但当前 `lift_gen_emit.cpp:84` 早已通过 `lift_abi.h` 拖入 `x86.h`/`guest_state.h`，所以用 `offsetof` 不是新增依赖；若想坚持显式契约，用方案 2 并让 assert 钉住。
- **`%host+52` 不是 live fs_base**：`HostCtx` 的 `state` 在 +0；`GuestState.s` 在 +40（`guest_state.h:68`）；`GuestSeg` 的 `seg[6]` 12 B 后是 `fs_base`（+52）、`gs_base`（+56）（`:25-29`）。生产同步只搬 `GuestRegs` 40 B：`lift_abi.cpp:962-974`（`protoSyncIn/Out`），`:1255-1261` 明确注释“40..267 没有镜像值”，`:1725-1748` 的 rep 边界也只搬 40 B；`lift_proto_host` (`:1035-1047`) 只设 `cpu` 指针，不写 `state.s.fs_base`。全仓没有 `HostCtx.state.s.fs_base` 的生产写入（只看到 `guest_state.h` 的字段定义与测试里的 `GuestState` 引用）；`HostCtx.state.s.fs_base` 实际为 0 / 陈旧。测试 `tests/proto_dabi.cpp:303-356` 的 M45-5 也钉了“只同步 40 B、40..267 是活的非镜像区”。
  - ⇒ 设计中“必须两级取址、不能读 `%host+52`”的判断**正确**；`%host+56`（gs）同理，guard 应同时拒绝 52/56。
- `%host->cpu` 的生命周期：`lift_proto_host` 每次 wrapper 入口把 `g_proto_host.cpu = cpu` (`lift_abi.cpp:1044`)；`callGuestSync` 在 `:1615-1616` 也设 `h.cpu=&cpu`；D body 不使用 `%cpu`。所以每次 fs/gs 访问现读 `h.cpu->fs_base/gs_base` 是正确形状（不要 hoist/缓存到 entry）。设计 §4.3 的这一结论与代码一致。

### 3. `0x45EAC0` 与 boot-240 路径

- `0x45EAC0` 在根集中：`.tmp/v13-wndproc/roots-1332.txt:409`（小写 `0x0045eac0`，文件注释 1,332 根）；`aot/closure.txt:431` 是 `0x0045EAC0  # why: indirect-entry`。
- 当前 skip：`docs/03-emulator/v13/s4b/logs/on-repro-gen.log:132`；当前 `specialized/skipped` 仍是 811/521。`.lst` 的 `0x45EAC0` 函数（约 149006-149112 行）只含 `0x45EACA/0x45EAE5/0x45EB8D` 三个 `fs:0` `mov`；本次读到的 body 没有 x87/SSE/div/atomic/段寄存器操作数。
- 它的 5 个直接 call 目标都已核过：`aot/closure.txt` 的 `0x40C210`(109 行)、`0x457B90`(396)、`0x45E6C0`(429)、`0x4E6F18`(1000)、`0x4E73EB`(1003) 都是 closure 根，且不在当前 skip 日志中（只按 `skip 0x…` 搜过；不等于它们一定与 D 形状无关）。
- boot-240 确实会走到回调：`docs/03-emulator/v13/s4b/logs/boot240.log:258-259` 记录 `EnumFontFamiliesExA` 回调 **16 条族名**；`gdi32_font.cpp:650,667` 对每条族名调用 `cpu.calls->start(...)`，`start()` 把 `cpu.eip` 设成 `Proc`（`0x45EAC0`，`guest_call.cpp:14-67`）。当前 ON 产物的 `@lift_cc_45EAC0` 是纯 U body（旧 807 基线 `.tmp/v13-wndproc/split8/on-repro/lift_aot.part04.ll:146788`，无 `@g_45EAC0`）；若 U1 后 `dabi_` 为真，wrapper 的 root 分支会走 `@lift_enter` → `@g_45EAC0` D body。
- **但 U1 后是否真的 specialized、是否 `kind 0`，只读复审不能确认**：需要 ON 生成；可能还有 S5 call site、D-D canonical 等后续拒因。⇒ 标为 `<待核>`；不能把“0x45EAC0 在根集里”当成已 specialized。
- boot-240 只验证正常返回路径：不触发 SEH handler（`0x515560` function chunk），不验证异常展开路径；设计 §4.5 的这条判断正确。

### 4. 20 MiB / cap 与 manifest、测试

- **功能代码里只有两处硬编码**（全仓 `rg "20971520|20 MiB|20MiB|kMaxPartBytes"`，排除 `out`/`.tmp`）：
  1. `apps/emulator-lift/src/gen/lift_gen.cpp:3865`：`constexpr std::uint64_t kMaxPartBytes = 20971520;`；判据在 `:3923-3925`。同一文件还有过时文字 `:3586`（`≤20 MB`）、`:3924`（`above the 20 MB bound`）、`:449`（CLI help 把 `fs-gs` 列为不支持形状）。
  2. `apps/emulator-lift/tests/cmake/lift_aot_split.cmake:157`：`if(_real_bytes GREATER 20971520)`；注释/错误文案在 `:21,156,158`。
- **manifest / CTest 是否复制 cap**：
  - CTest `lift-aot-split-manifest` 的命令是 `emulator-lift-gen --verify-split ...`（`apps/emulator-lift/CMakeLists.txt:172-173`），它直接用 `lift_gen.cpp` 的 `kMaxPartBytes`，**不复制**。
  - manifest 写出/校验不编码 cap 数值，只读各份实际 byte 数与 sha；`verifyAotSplit` 只在这一处比较 `kMaxPartBytes`；没有第二个数值副本。
  - `tests/cmake/lift_aot_split.cmake` 是手工诊断脚本，**不在 CTest**（文件头 `:2-9`；`tools/test/cmake-print-ascii.test.mjs:72-74` 将其列为手工脚本）；它自己复制了字面量，必须同步。
  - `tools/**` 和 `apps/emulator-lift/tests/**` 下除该 cmake 脚本外没有 `20971520` / `kMaxPartBytes` 副本。
- **其它 20 MiB 提及**：`apps/emulator-lift/CMakeLists.txt:165` 注释、`docs/03-emulator/**` 中很多设计/读数文档、`data/requirements/**` 中预算记录、`CTX.md`；这些是文档/历史读数，不是 verify 判据。按要求不能靠改文档“让绿”；但产品帮助/注释和诚实的实现记录应同步。
- 当前预算裁定在需求里已落：`data/requirements/01M9V0F5MZC2J9DAV6H2BKMY1K.md:15-16`（保持 split=8、按实测 max-part 定新上界、不做无界、不改 split）和 `01M9V0EQNKQK90HRYVGVRX171T.md:30`。

### 5. 既有守卫与相关测试

- 现有 DABI 源码形状守卫是 `tools/test/dabi-jmp-handoff.test.mjs`（首行 `@env pure @kind gate`，使用 `stripComments` + `braceBody`/`braceAt` 抽取函数体），同目录还有 `du-call.test.mjs` / `lift-ud-gate.test.mjs` / `root-proto-phi.test.mjs`。新 `tools/test/dabi-fsgs.test.mjs` 走同一套，会被 `node tools/test-run.mjs` 自动发现（`tools/test-run.mjs:90-94` 读目录，无清单文件）。
- `rg "fs:/gs|fs-gs|seg_fs|seg_gs|fs_base|gs_base" apps/emulator-lift/tests tools/test` 没有发现“断言 fs/gs 在 D 中必须被拒”的现有测试；命中 `fs_base/gs_base` 的是 audio / winmm / seh / loader 运行期测试。⇒ 删 gate 不会直接打破这些测试（只读搜索口径，未跑测试）。
- 现有 `proto_rep_lifted` 合成 PE 夹具模式：`tests/proto_rep_lifted.cpp` + `tools/make-rep-pe.mjs` + `apps/emulator-lift/CMakeLists.txt:1570-1625`；它链接生成的 `@g_401000`，缺 clang/node 时 SKIP 77。设计 §6.3 引用的这个模式存在。
- 现有 `proto_dabi.cpp` 的 M45-5 是 40 B 活镜像宽度测试（`tests/proto_dabi.cpp:303-356`），不是 fs/gs lowering 测试；没有现成 D 体 fs/gs 夹具。

## 必须修

1. **把设计中的预算指令更新为已裁口径，并按裁决实现 cap**（否则实现者按设计 §5.3 / §7.3 / §8.1 会停在“超过 20 MiB 请裁决”，甚至写“不要改 `kMaxPartBytes`”）。必须：
   - 保持 `LIFT_AOT_SPLIT=8`，**不**改 split；
   - 用实现后的实际 ON split=8 实测 `max-part = M`，把新 cap 写成一个**固定、有界**的常量，同步 `lift_gen.cpp:3865` 与 `tests/cmake/lift_aot_split.cmake:157`；
   - `fsgs-design.md:25,259,264,356-363,437` 以及 `:4,8` 的旧 HEAD/旧基线需要更新或由父级明确标注“已被 2026-12-15 用户裁决取代”；`REQ-01M9V0F5…:15-16` 已是新口径，实现交付记录要与它一致。
2. **钉住 HostCtx.cpu 常量的来源**：实现要么在 D 分支用 `offsetof(lift::proto::HostCtx, cpu)`（可用，推荐），要么新增共享常量并加 `static_assert`；**不得**裸写 272，**不得**在 `%host` 上直接用 `kFsBase/kGsBase`（52/56）。守卫必须检查“来源”而不只是看一个名字。
3. **清理所有把 fs/gs 说成 D 不支持/走 `%cpu` 的现行文本**：`lift_gen_emit.cpp:92,266-267,11144,11249,11262,11269`、`lift_gen.cpp:449`、`lift_gen_emit.h:639`。其中 `:11262/:11269` 是 fail 文案，属于产品行为输出，尤其不能留“fs-gs 仍拒绝”。
4. **验收必须证明 `0x45EAC0` 真的 specialized，不能只看 boot-240 绿**：
   - 从 ON / split=8 生成日志确认 `skip 0x45EAC0` 消失、`specialized/skipped` 与 fs/gs 直方图变化；
   - 从产物确认 `@lookup_entry` 有 `le_hit_45EAC0` 且返回 `{i32 0, ptr @g_45EAC0}`（或对应 `@g_45EAC0`），并确认生成的 D body 是两级取址而不是 `%host+52`；
   - 若 `0x45EAC0` 仍有第二个拒因（S5 / D-D canonical / 其它），按拒因处理，**不要**为了让它 specialized 放宽别的门。当前 U1 判据把“skip 0x45EAC0 消失”列为实现后判据；boot-240 只是冒烟。
5. **验证读数要落到可追溯位置**：设计 §7 把日志写到 `.tmp/v13-s4b/u1-*.log`；`.tmp` 是 gitignored。实现/验收必须把关键读数摘要（新 cap、`max-part`、`specialized/skipped`、fs/gs 直方图、`skip 0x45EAC0`、boot-240/SAVE10 指纹、具名测试命令）落到 `docs/03-emulator/v13/s4b/` 下新的 U1 实现/验收记录（或等价的 main 侧文档），并按 §14 由 main 侧更新需求单（不能只留 `.tmp`）。

## 建议修

1. **强烈建议加一个最小运行期夹具**（合成 PE + CTest，仿 `proto_rep_lifted`）：原因是 boot-240 不能作为语义判据（见“守卫结论”）。夹具至少让 `HostCtx.state.s.fs_base` 故意是**已提交且与正确答案不同**的值、`X86.fs_base` 是正确值，读/写各验证一次；若成本允许再覆盖 `gs:` 与 32 位回绕。设计 §6.3 的“可选后续”可以升级为“本轮建议完成”；若父级决定不新增 CTest，必须在交付里显式记录“只有源码形状守卫 + boot-240 冒烟，没有运行期语义断言”的残余风险。
2. **处理 gate 删除的广义性**：删掉 `:11191-11195` 后，凡是 D closure 原本允许的 op 都能带 `fs:/gs`，其中：
   - `Op::Lea` 走 `eaOf`，会按现有 U 体口径把段基址加进 LEA（`lift_gen_emit.cpp:8606`）；真机 x86 LEA 忽略段前缀，这是既有口径风险，设计 §8.9 已列。
   - `Op::Movs/Stos/Scas/Cmps` 的 rep 路径走隐式 ESI/EDI（`emitString`；D closure 走 `@lift_proto_rep_bulk`，`lift_gen_emit.cpp:7567-7585`；`exec_string.cpp:138-211` 的 `repBulkPlan` 不读段基址）。若出现 `rep movs` 带 `fs:`，U1 后 D 体会“支持”但不会加段基址。
   - 本批 234 根没有这些形态（设计 §2 的静态扫描）；不影响 U1 当前判据，但建议要么在 gate 里对 string 操作保留 fs/gs 拒绝（或确认并补语义），要么在 U1 文档的“未做/风险”里点名，不要把它写成“D 全面支持 fs/gs 内存操作数”。这是当前设计的**未覆盖点**。
3. **守卫写法**：复用 `dabi-jmp-handoff.test.mjs` 的注释剥离与花括号函数体抽取，不要全文件 grep；D 分支检查要限定在 `FnEmit::eaOf` 的 fs/gs 块内，避免把 U 分支的 `cpuGep` 或其它 `load ptr` 当证据。若实现把两级取址抽成 helper，守卫应跟到 helper，否则应失败（显式重写，不是静默）。
4. **更新设计行号/排序事实**：`protoDabiNeedsCpuReason` 现在在 `:11146-11197`（fs/gs 循环 `:11191-11195`），`emitProtoBody` 二次检查 `:11252-11275`，`dabiUnsupportedReason` `:2362-2394`；设计中的 `:11188-11189` / `:11253-11268` 已偏移。实现提交/报告引用当前行即可，不必为此改设计。

## 守卫结论

**必需：`tools/test/dabi-fsgs.test.mjs`（纯源码形状守卫）**。它对本单元的两类静默失效是**有意义**的：

- **gate 回退**（把 fs/gs 拒因加回来）：234 根会静默退回 U 旧体；boot-240 反而仍能过（旧 U 体照常执行回调），只有 `skip 0x45EAC0`/直方图能看出。源码守卫断言 `protoDabiNeedsCpuReason` 无 `seg_fs/seg_gs`/`fs:/gs` 能抓住它。
- **读错 base**（D 分支改成 `%host+52/56` 或 `%host` 直接取址）：若把 `state.s.fs_base`（通常为 0）当成 fs 基址，可能写到地址 0 / 读到错误内存；若页 0 恰好已提交或该值非 0，就是静默内存错。源码守卫断言“两级取址 + 常量来源 + 不用 `%host` 直接取 52/56”能抓住设计点名的错法。
- **误删其它门**：段寄存器操作数门、`:265-269` 的非 1/2/4 字节内存门必须仍在；守卫应同时断言，避免为删 fsgs gate 顺手削弱 D 语义。
- **常量来源**：守卫应断言使用了 `offsetof(lift::proto::HostCtx, cpu)`（或共享常量 + `static_assert` 的定义），且 D 分支不出现裸 272。只看名字会让 `kHostCtxCpuOff` 写错也蒙混；如果实现用 `offsetof`，这一条最干净。
- 它**不能**证明运行期语义（`h.cpu` 是否非空、是否真读到 live `X86.fs_base`、`gs:`/回绕是否正确）；它只是“已发生的源码改写”的机械判据。

**boot-240 不充分**，理由：
1. 它要等 `0x45EAC0` 真的 specialized 才有 D 体；如果第二个拒因还在，boot-240 会走旧 U body 并照样绿。
2. 即使执行了 D body，boot-240 的 16 次 font 回调只走正常返回；不触发 SEH 展开，也不验证异常路径。
3. 它只覆盖 `fs:0`，不覆盖 `gs:` / 非零 disp / 32 位回绕；对“读错 base”的观察，只有在错误地址导致 fault / 明显改坏停点时才是硬红；若错误页已提交，可能只是静默读了另一个值。
4. 它的判据是帧数/停点/arena 等最终指纹，不是“本次 fs 降级走对了哪一条地址”。所以必须同时读生成日志/IR；若父级想用自动化测试守运行期语义，**建议加** §6.3 的合成 PE CTest（把错误 canonical fs_base 指向已提交的不同地址，断言读/写都只在正确地址，比 boot-240 可靠得多）。

**最小合理组合**：源码守卫（必须，含常量来源 / 两级取址 / 门保留）+ 生成日志与 IR 形状的验收记录（必须，证明 specialized）+ 若父级要运行期语义断言则加合成 PE CTest（强烈建议；不加则在收口记录残余）。mutation 条目按 §5.3 默认**不加**；若父级要实测守卫会红，只对一处机制（如 D 分支改成 `%host+52`/`cpuGep`）做一次 `--match` 单条，不要全量扫、不要给每个常量配条目。

## 预算结论

**必须同步的两处（功能判据）**：
1. `apps/emulator-lift/src/gen/lift_gen.cpp:3865` 的 `kMaxPartBytes`（并同步本文件 `:3586/:3924` 的 20 MB 文案/错误输出；`:449` 的 fs-gs help 文案按 U1 修）。
2. `apps/emulator-lift/tests/cmake/lift_aot_split.cmake:157` 的字面量（以及 `:21/:156/:158` 文案）。

**不需要**新增/修改 CTest 的 cap：`lift-aot-split-manifest` 直接调用 `emulator-lift-gen --verify-split`（`CMakeLists.txt:172-173`），自动跟 `lift_gen.cpp` 常量。`tools/**` 和 `tests/**` 暂无第三份 cap 数值（只读 `rg` 结论）。`apps/emulator-lift/CMakeLists.txt:165` 的 `≤ 20 MB` 只是注释；若要维持注释真实，一并改成新值/改掉“20 MB”。**不要**在 verify 时从 manifest 动态推导 cap（那会是自证/无界校验）；cap 必须是测量后钉死的常量。

**建议 cap 规则（有界、够用即可）**：
- 令 `M` = 实现完成后，1,332 根 / ON / split=8 的实际 `--verify-split` 输出 `max-part`（字节）。
- 令 `1 MiB = 1,048,576 B`。推荐：
  `new_cap = max(20 MiB, (ceil(M / 1 MiB) + 1) * 1 MiB)`
  即“把实测最大份向上取整到下一个整 MiB，再加 1 MiB 余量”；相对 M 的余量是 1–2 MiB，明确有界，不做无界放宽。之后 IR 缩减再把 cap 回收，按既有预算口径处理。若 `M` 落在 22–23 MB（十进制）量级，即约 21–22 MiB，按此规则新 cap 会落在约 22–23 MiB（23–24 MB 十进制），而不是放任大幅放宽。
- 实测值 `M`、新 cap、8 份 functions/bytes、`--verify-split` 命令与输出、`max-part` 余量必须写进 U1 实现/验收记录和需求读数（main 侧需求单按 §14 更新）；设计 `§5` 的旧预算数字不要当作实现后的读数。

**构建成本**：提高 cap 只放宽 `verify-split` 的判据，不改变生成分桶；但单份 `.ll` 更大 ⇒ clang 单 TU 编译时间/内存上升，且 ON 全量 8 份编译更长。实现后必须构建 `emulator-lift-aot-generated` 与 `amayui-cli`，确认 8 份都能 `clang -c -O2` 通过；本阶段仍在“测量暂停”，不要把墙钟当判据，只记录/报告明显成本变化。`lift-aot-ir-verify` 在 win32 当前 cache 可能是 SKIP（`LIFT_LLVM_OPT` 未找到类情况，设计/历史文档已记），不能替代实际 clang 编译。

**文档/真相落点（不是构建判据）**：
- 需求真源只在 main：U1 单 `data/requirements/01M9V0F5MZC2J9DAV6H2BKMY1K.md`（记录实测 X、`0x45EAC0` 结果、新 cap、读数）；预算裁决单 `01M9V0EQNKQK90HRYVGVRX171T.md` 已有裁决，可补最终 cap 读数。
- U1 实现/验收摘要落 `docs/03-emulator/v13/s4b/` 下新的实现记录（例如 `u1-impl.md`）；`CTX.md` 是交接快照，按 §14.6 不在日常维护，不要顺手改。
- 历史设计/读数文档（`v13/split8/**`、`aot-function-abi-design.md`、`observations.md`、`v13-full/**`、`tail/design.md`、`s4b/design*.md` 等）里的“20 MiB”是当时读数/设计，**不要批量回写历史**；需要更新的是当前活设计 `fsgs-design.md` 的预算裁决文字（或其 addendum）与实现记录。

## 风险 / 待核

1. **`0x45EAC0` 是否 post-U1 specialized / kind 0**：<待核>。只读不能执行生成；需要 ON/split=8 生成日志与 part IR（`skip 0x45EAC0` 消失、`@lookup_entry` 命中、`@g_45EAC0_s` 存在）。S5 call site / D-D canonical 等依赖生成器站点分析，静态扫描不能定。
2. **boot-240 是否真的走到 D 体 fs/0**：<待核>，以第 1 条为前提；当前 boot 日志是 U 体基线。不要用 boot 绿反推 U1 代码被执行。
3. **`X`（真正新增 specialized 的数量）**：<待核>；设计静态上界 210 根不是读数；实际以 skip 直方图和 `specialized/skipped` 为准。7 个 collapsed 根、interior 根、S5/D-D canonical 都不能静态定。
4. **`lea` / rep string op 的 fs/gs**：见“建议修 2”。真机 LEA 段前缀语义与现有 `X86::eaOf` 真源可能不一致（既有口径）；`rep` 路径忽略段基址。本批 234 根没有这些形态，不阻塞 U1，但 gate 删除后是未来会遇到的语义面；需裁定“保留窄 gate”还是“列入未做/另开单”。
5. **`LIFT_AOT_NOTE_WRITE=ON` + D 体**：既有组合下 `storeMemAt` 的 `:4511` 会发 `ptr %cpu`（D 体没有 `%cpu`）；不是 U1 引入，产品默认 OFF。U1 验证不要开 note_write，除非另行处理。
6. **同线程多个 X86 / `HostCtx.cpu` 覆盖**：设计 §4.3/§8.3 已列；当前主 / feeder / winmm 各线程各 `thread_local HostCtx`，未发现 U1 新风险，但 `%host->cpu` 的裸 load 没有 assert，直接调用 `@g_<EA>_s` 的夹具必须先 `lift_proto_host(&cpu)`。生产 wrapper 保证 `lift_proto_host` 在 D 入口前调用。
7. **0x45EAC0 的 SEH 异常路径**：handler `0x515560` 是 function chunk，不是 root/component；U1 不改变该既有问题，boot-240 正常路径不覆盖。若要验收异常展开需专门夹具/场景（设计已列 <待核>）。
8. **设计/代码基线偏移**：设计中的旧 HEAD、旧 `807/525`、旧 `max-part` 与当前不符；实现提交必须以 `ab63a3c1` 之后的当前 dev 树、实际 811/521 / 20,461,026 基线重新记录（或 C2 后最新读数）。这不是阻塞，但错引会污染读数。

## 实现必须验证与读数落点（给实现者的最小清单）

- 前置：dev 干净（当前 `ab63a3c1`，无其它在途同文件改动）；重读当前 ON/split=8 基线；不加 `-j1` 全量构建、不跑全量 ctest/pnpm。
- 生成验证（ON/split=8，1,332 根）：
  - `proto-dabi: specialized/skipped` 与 skip 直方图（fs/gs 计数下降）；
  - `skip 0x45EAC0` 消失或改为具体第二拒因；
  - part IR：`le_hit_45EAC0` 且 `{i32 0, ptr @g_45EAC0}`；`@g_45EAC0_s` 存在；D 分支含 `getelementptr i8, ptr %host, i64 272`（或 `offsetof` 生成的等价值）→ `load ptr` → GEP `52/56` → `load i32`；不存在对 `%host` 直接取 52/56 的形态。
- `--verify-split --split 8`：读取实际 `max-part`、8 份 functions；按上述规则改 cap 后，`--verify-split` 与 CTest `lift-aot-split-manifest` 绿；手工 `cmake -D… -P tests/cmake/lift_aot_split.cmake` 也同步绿（防两处副本脱节）。
- 具名 CTest：`lift-aot-split-manifest` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook`（按设计 §7.3）；仅改到相关面才跑具名回归，不跑全量。
- 纯守卫：`node --test tools/test/dabi-fsgs.test.mjs`（若加运行期夹具，另跑其 CTest，并检查 OFF 下不误伤/SKIP 77 口径）。
- 产品构建与运行：ON/split=8 构建 `emulator-lift-aot-generated` + `amayui-cli`；boot-240（`exit 0` / stop `00498AE4` / frames 240 / arena `108595152/108595152/21` / misses=0 / shim-shell-esp-bad=0，不出现新的 `[sync-call] ⛔`）；SAVE10 只作指纹（`sync-call=44/44/0`、`survived`、stop/插件退出不变）；私有 `--appdata`，不碰 `saves/`，不杀非本会话进程。
- 收尾：还原 OFF/split=8（cache 四格空/OFF/8），重建产品，`--verify-split` OFF 读数与具名测试按需复测；不删 `out-user/`。
- 读数落点：`docs/03-emulator/v13/s4b/` 的 U1 实现/验收记录（新文件或新节）；main 侧需求单更新；关键日志不要只放 `.tmp/v13-s4b/u1-*.log`。代码注释/错误文案与 cap 同步更新（见“必须修”）。
