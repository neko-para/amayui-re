# U1 变更复审 · D-ABI `fs:`/`gs:` + 0x45EAC0（独立 change review）

- 日期：2026-12-16（win32）
- 复审者：独立 change-review subagent（非实现者）
- 复审对象：`E:\Projects\amayui-re-dev` 未提交改动；HEAD `ab63a3c1`；main 树 `E:\Projects\amayui-re` 干净
- 性质：未改产品代码 / 文档 / 需求 / saves，未 commit；临时 mutation 的原始字节已还原并核对 sha256。只写 main 的 `.tmp/v13-u1/change-review*`（gitignored）。
- 依据：实现报告 `.tmp/v13-u1/impl/report.md`、设计 `docs/03-emulator/v13/s4b/fsgs-design.md`、设计复审 `.tmp/v13-u1/design-review.md`

> 入库后记（2026-12-16）：本复审之后实现代码已提交为 `3e2f3ef7`；复审通过后、提交前另做了 `proto-fsgs-lifted` 的 finish 标签对齐（CTest 名）修复，见 `impl.md` §9.1。上文“未提交改动 / HEAD ab63a3c1”等是复审当时的状态。

## 结论

**ACCEPT（接受，无必须修复项）**。实现与设计/设计复审的 must-fix 一致，纯守卫与运行期夹具都在变异下真实变红，独立基线测试为绿；cap 按规则定在 22 MiB 且两处同步。发现的是残余覆盖缺口（已由实现报告登记），不是本单缺陷。

## 事实核查（file:line）

### 1. D 体 fs/gs lowering（`apps/emulator-lift/src/gen/lift_gen_emit.cpp`）

- `#include <cstddef>` 已加（:68），`offsetof(lift::proto::HostCtx, cpu)` 有显式来源（:4477），未新增头依赖。
- `FnEmit::eaOf` fs/gs 分支（:4471-4488）：`xoff = m.seg_fs ? x87l::kFsBase : x87l::kGsBase`（:4472）；`dabi_` 分支（:4474-4482）严格是
  `getelementptr i8, ptr %host, i64 std::to_string(offsetof(HostCtx, cpu))` → `load ptr` → `getelementptr i8, ptr %cpup, i64 xoff` → `load i32`。
- D 分支内无 `cpuGep(` / `%cpu`；无对 `%host` 直接 GEP 52/56；无裸 272。`else` 分支仍是 `load i32, ptr cpuGep(xoff)`（:4484）。
- 段基址加到 EA 仍是 `bin("add", "i32", ea, b)`（:4486），32 位回绕口径未动。
- `protoDabiNeedsCpuReason`（:11168-11217）：fs/gs 内存操作数循环已删除；Call/SSE/Packed/x87/stop/div/shift/cmpxchg/atomic/rep 等既有判据全部保留；只留下解释性注释（:11213-11215）。
- 段寄存器**操作数**门仍在 `dabiUnsupportedReason`（:2387-2391，`RegClass::Seg` + `"segment register access is out of scope"`）；1/2/4 字节内存门仍在 `unsupportedReasonOf`（:268-274）；`dabiUnsupportedReason` 仍调用 `protoDabiNeedsCpuReason`（:2392），`emitProtoBody` 二次检查仍调用同一函数（:11288-11294）。
- 文案同步：两处 fail 都是 `proto-dabi: guest call/shim/stop/SSE/x87 is out of scope`（:11283、:11290）；`:11266-11270` 注释更新；`unsupportedReasonOf` 注释（:269-271）、文件头注释（:92-94）、`lift_gen.cpp:449` 帮助文本、`lift_gen_emit.h:639` 注释同步。全 `src` 搜索 `fs-gs|fs:/gs` 只剩 `lift_gen_emit.cpp:94` 的非否定性说明，无“fs-gs 不支持”残留。
- 没有改 closure / roots / split 语义：diff 只含上述 emitter、cap/文案、CMake fixture 与注释；新增 fixture 是独立 target/CTest，不改 `--proto-dabi` 选择逻辑。

### 2. cap / manifest

- 实测（保留的 ON 产物）：`split=8 functions=8331 bytes=170975594 max-bytes=21376838`；最大份是 `lift_aot.part04.ll` = 21,376,838 B（M）。
- 规则：`ceil(21376838 / 1048576) = 21`；`(21+1)*1048576 = 23068672`；`max(20971520, 23068672) = 23068672` = 22 MiB。✔
- `lift_gen.cpp:3868` `kMaxPartBytes = 23068672`（固定常量，无动态推导）；注释（:3865-3867、:3586）与越界文案（:3926-3928）引用该常量。`tests/cmake/lift_aot_split.cmake:21,156-158` 同步为 22 MiB / 23068672。`CMakeLists.txt:165` 注释同步为 22 MiB。`LIFT_AOT_SPLIT` 仍为 8（cache 实测），未改 split。
- 未发现第三份 cap 副本；`lift-aot-split-manifest` 直接走 `emulator-lift-gen --verify-split`。

### 3. 纯守卫（`tools/test/dabi-fsgs.test.mjs`）

- 首行 pragma `/** @env pure @kind gate @why ... */` 合规（:1）。
- 用注释剥离 + 花括号函数体抽取（非全文件 grep）；`eaOf` 的 fs/gs 分支带 `dabi_` 分叉（:111-198）：断言常量来源 `offsetof(lift::proto::HostCtx, cpu)` 且 D 分支无裸 272、断言两级取址次序与各条发射语句、D 分支无 `cpuGep(`/`%cpu`、无 `%host` 直接 52/56 且无 52/56 字面量、`%host` GEP 恰一次、U 分支仍 `cpuGep(xoff)`、加法仍 i32。
- gate 测试（:200-214）确认取到的是目标函数体（先锚 `if (opIsX87(in.op)) return "x87";`），并断言无 `seg_fs|seg_gs`、无 `fs:/gs|fs-gs` 文案。
- 保留门测试（:216-247）：`RegClass::Seg` 门/文案、`protoDabiNeedsCpuReason` 调用仍在、1/2/4 字节门/文案仍在。
- fail 文案测试（:249-257）：全文无旧 `guest call/shim/stop/SSE/fs-gs/x87` 串，新串恰 2 处。

### 4. 运行期夹具

- `tools/make-fsgs-pe.mjs`：合成 PE（0x401000：`mov eax,fs:0` / `mov edx,eax` / `mov eax,11223344h` / `mov fs:0,eax` / `ret`；0x401100=`ret` 促成 closure）。不引入 `readUInt32LE(0x3c)` 或 `'PE\0\0'` 字面量：已对 `tools/**/*.mjs`（除 `tools/test`）按 `ledger.test.mjs:1067` 的两个特征串扫描，唯一命中仍是 `tools/lib/ledger.mjs`；新文件两特征均 false。
- `tests/ir/roots_fsgs.txt`：`0x401000` + `0x401100`；`tests/ir/lift_fsgs_stub.cpp` 仅提供 `g_401000` 替身。
- `tests/proto_fsgs_lifted.cpp:79-81`：`h->state.s.fs_base = kWrong(0x402000)`（陈旧 canonical），`cpu.fs_base = kRight(0x403000)`（活值），两处都 `placeData` 提交且放不同哨兵（`kReadValue=0xAAAA0001` / `kWrongSentinel=0xBBBB0002`，:62-64）。
- 断言：读值 EDX 必须来自 kRight（:91-92）；EAX=写入值（:94）；写只落在 kRight（:95），kWrong 哨兵不变（:96）；canonical `state.s.fs_base` 未被改写（:98）；ESP/EIP 返回形状（:100-101）。没有放宽成“返回 0”。
- CMake（`CMakeLists.txt:1629-1678`）：`add_test` 在顶层（pure 档），缺 `LIFT_IR_CLANG`/`NODE_EXECUTABLE` 时链接 stub 并在测试内 `LIFT_SKIP(77)`，`SKIP_RETURN_CODE 77`（:1674-1678）。与 `proto-rep-lifted` 同模式。
- 未覆盖（与报告一致且不影响本单验收）：只测 `fs:0` 32 位 mov；不测 `gs:`、非零 disp、32 位回绕、SEH 异常路径；`lea`/rep-string 的 fs/gs 语义未实现也不声称支持。

## 独立测试与取证（本次实际执行）

命令工作目录均为 `E:\Projects\amayui-re-dev`；日志在 `E:\Projects\amayui-re\.tmp\v13-u1\change-review\`。

1. **纯守卫基线**：`node --test tools/test/dabi-fsgs.test.mjs` → **exit 0**，`tests 4 / pass 4 / fail 0`（`baseline-guard.log`）。
2. **夹具基线**：`ctest --test-dir apps/emulator-lift/out -R '^proto-fsgs-lifted$' --output-on-failure` → **exit 0**，1/1 Passed（`baseline-ctest-fsgs.log`）。
3. **保留 ON 产物**：
   - 直接 `apps/emulator-lift/out/emulator-lift-gen.exe --verify-split E:\Projects\amayui-re\.tmp\v13-u1\on-aot --split 8` → exit 0 但**输出为 skip**（该目录只保留了 `.ll` + `split.txt`，缺 `lift_pin.h`/`lift_table.inc`；`lift_gen.cpp:3787-3793`）。这一点如实记录，不当作有效校验。
   - 在 main `.tmp` 做只读校验副本（复制 8 份 part + manifest，补入当前 out/aot 的 `lift_pin.h`/`lift_table.inc`；两形状函数集同为 8331），跑同一命令 → **exit 0**：
     `lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=21376838 B)`（`on-verify-split-with-pin.log`）。校验副本已删除。
   - manifest 核对：`split=8 functions=8331 bytes=170975594 max-bytes=21376838`；8 份字节数 21,376,410 / 21,370,814 / 21,370,322 / 21,374,942 / **21,376,838** / 21,365,948 / 21,370,072 / 21,370,248。
   - `le_hit_45EAC0` 在 `lift_aot.part00.ll:4107`（switch）与 `:5459`（label）；`g_45EAC0_s` 定义在 `part00.ll:172687`。其 D body 片段：`%t12 = getelementptr i8, ptr %host, i64 272` → `%t13 = load ptr, ptr %t12, align 8` → `%t14 = getelementptr i8, ptr %t13, i64 52` → `load i32`；全 part 中 `getelementptr i8, ptr %host, i64 52/56` 计数 **0**；45EAC0 段内 host272=3 / loadptr=3 / gep52=3 / gep56=0。
4. **状态/卫生**：`git -C E:\Projects\amayui-re-dev diff --check` exit 0；`git status --porcelain` dev 仅 5 个预期 M + 5 个预期 ??，main **空**；dev `out/CMakeCache.txt`：`LIFT_AOT_PROTO_DABI=` 空、`LIFT_AOT_PROTO_DABI_FILE=` 空、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`；`out/aot/lift_aot.split.txt` 仍是 OFF 读数 `max-bytes=19279084`。无 docs/requirements/AGENTS/CTX/corpus/saves 改动。

## 变异证明（均按要求还原并按 sha256 核对）

### (a) 纯守卫变异：把 fs/gs 拒因加回 `protoDabiNeedsCpuReason`

- 改动：把 `lift_gen_emit.cpp:11213-11216` 的 U1 注释 + `return nullptr;` 换回原 `for (int i = 0; i < 3; ++i) { ... if (op.kind == OpKind::Mem && (op.mem.seg_fs || op.mem.seg_gs)) return "fs:/gs: memory operand"; } return nullptr;`
- 命令：`node --test tools/test/dabi-fsgs.test.mjs`（`mut-a-guard-red.log`）
- 结果：**exit 1**；`tests 4 / pass 3 / fail 1`。唯一红的是 `protoDabiNeedsCpuReason 不再拒 fs:/gs 内存操作数（gate 删除）`，断言 `protoDabiNeedsCpuReason 不得再按 seg_fs/seg_gs 拒 fs/gs`（`dabi-fsgs.test.mjs:207`）。这正是静默 skip 回退的机制。
- 还原：`Copy-Item` 回原始备份；sha256 `5F6C0C579421EFF5D2F3B04D92F9E0FB94EDFBD78F14BA213914C73EAA9D3FBC`，与变异前一致。

### (b) 运行期夹具变异：D 分支改成直接读 `%host + xoff`（52/56）

- 改动：`eaOf` 的 `dabi_` 分支去掉 `HostCtx.cpu` 两级，改为 `getelementptr i8, ptr %host, i64 xoff` → `load i32, ptr ...`（读 `HostCtx.state.s.fs_base`）。补丁位于 `lift_gen_emit.cpp:4474-4482`。
- 命令：`cmake --build out --target emulator-lift-gen lift-proto-fsgs-lifted`（**exit 0**，无 `-j1`；生成器 + 夹具重编，夹具自生成 IR 重生成，`mut-b-build.log`）→ `ctest --test-dir apps/emulator-lift/out -R '^proto-fsgs-lifted$' --output-on-failure`（`mut-b-ctest-red.log`）
- 结果：**exit 8**，0/1 passed，`lift-proto-fsgs-lifted: 13 checks, 5 failures`，断言红（非崩溃）：
  - `:91 expected 0xAAAA0001, got 0xBBBB0002 (h->state.r.r[2])` —— 读到了陈旧 canonical（kWrong）的哨兵；
  - `:92 value 0xBBBB0002 should differ`；
  - `:95 mem[0x00403000] expected 0x11223344, got 0xAAAA0001` —— 正确地址未被写；
  - `:96 mem[0x00402000] expected 0xBBBB0002, got 0x11223344` —— 写落到了错误地址；
  - `:102 expected 0x11223344, got 0xAAAA0001 (get32(m.mem, kRight))`。
- 还原：`Copy-Item` 回原始备份并核对 sha256 一致；重跑 `cmake --build out --target emulator-lift-gen lift-proto-fsgs-lifted`（**exit 0**，`mut-b-restore-build.log`）→ 夹具 CTest **exit 0**，1/1 Passed（`mut-b-restore-ctest-green.log`）；重新生成的 `out/aot/fsgs_dabi.ll`：host272=2、direct host+52=0。

## 残余风险 / 未独立复核的部分

- 未重做全量 ON/split=8 生成与 clang 编译（按任务与 §18 约束）；`specialized=1003 skipped=329 of 1332`、`fs:/gs` 234→0、`skip 0x45EAC0` 消失来自实现报告/其日志，本次独立复核的是保留的 ON 产物（manifest、part IR、`--verify-split` 校验）而非重新生成。
- `--verify-split` 对 ON 产物的成功校验借用当前 OFF 构建的 `lift_pin.h`/`lift_table.inc`（同为 8331 个函数）；未做 ON 全树重建。preserved 目录本身缺这两份文件，直接 verify 会 skip。
- 旧 20 MiB 下 `--verify-split` 会红这一点，本次只读了实现日志 `impl/on-verify-split-precap.log`（`part 0 is 21376410 B, above the 20 MB bound`），未用旧二进制重跑。
- 夹具仅覆盖 `fs:0` 32 位读写；`gs:`、非零 disp、32 位回绕、SEH 异常路径、`lea`/rep-string 的 fs/gs 未覆盖（登记在实现报告 §11）。缺 clang/node 的 SKIP 77 分支本机工具链齐全，未触发。
- `LIFT_AOT_NOTE_WRITE=ON` + D 体 `%cpu` 既有问题不在本单范围；U2（`gdi32_font.cpp`）未触碰。

## 最终树状态

- dev：HEAD `ab63a3c1`；`git status --porcelain` 恰为预期的 5 个 `M`（`apps/emulator-lift/CMakeLists.txt`、`src/gen/lift_gen.cpp`、`src/gen/lift_gen_emit.cpp`、`src/gen/lift_gen_emit.h`、`tests/cmake/lift_aot_split.cmake`）与 5 个 `??`（`tests/ir/lift_fsgs_stub.cpp`、`tests/ir/roots_fsgs.txt`、`tests/proto_fsgs_lifted.cpp`、`tools/make-fsgs-pe.mjs`、`tools/test/dabi-fsgs.test.mjs`）；无临时 `.orig`/补丁残留（dev 唯一的 `.orig` 是既有的 `.tmp/plug-click/scenario-fellow-switch.js.orig`）。
- main：`git status --porcelain` 空（只写 gitignored `.tmp/v13-u1/`）。
- 源文件 sha256（与原值逐位一致）：
  - `lift_gen_emit.cpp` `5F6C0C579421EFF5D2F3B04D92F9E0FB94EDFBD78F14BA213914C73EAA9D3FBC`
  - `lift_gen.cpp` `A33602350C269124208D3D06A65C8947CF468787CD1D5EE186E68BEA3A4B75B8`
  - `CMakeLists.txt` `F7C23EEC0DDB12E8590552E590067E5343C2C789ABE5C7C15F173495B8E881E5`
  - `tests/cmake/lift_aot_split.cmake` `4103A7FB4819C2FA2CA5DA7FB67CAFF466F4CA4D89EDD5C9F629BFDBFC6C5CD5`
  - `tools/test/dabi-fsgs.test.mjs` `F6A90D8A936D5A1A6E7D16E6D7C8C30A95496DE8A01A455D930E6C1629E551BB`
- dev `out` 仍为 OFF / split=8（cache 四格符合预期；OFF manifest `max-bytes=19279084`）；`proto-fsgs-lifted` 最终 **Passed**；纯守卫最终 **4/4 pass**（exit 0）。
- 日志目录：`E:\Projects\amayui-re\.tmp\v13-u1\change-review\`（基线 guard/ctest、ON verify-split、两次变异红/绿与构建日志、原始字节备份 `lift_gen_emit.cpp.orig`）。ON verify 的临时副本已删除，无其它遗留文件。
