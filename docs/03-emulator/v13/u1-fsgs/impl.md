# U1 实现报告 · D-ABI `fs:` / `gs:` 内存操作数 + `0x45EAC0` 入口

> 入库说明（2026-12-16）：本文件是 `.tmp/v13-u1/impl/report.md` 的入库副本。文中 `impl\...` 指原始 `.tmp` 工作目录；关键日志已复制到本目录 `logs/`（`impl\on-...` ⇔ `logs/on-...`；`change-review\...` ⇔ `logs/change-review/...`）。完整 ON 8 份 `.ll` 与完整 SAVE10 日志体积大，未入库（ON 产物在 `.tmp/v13-u1/on-aot/`，可由生成器重建；SAVE10 只入库关键行摘录）。

- 日期：2026-12-15（win32）
- 工作树：代码/构建只在 `E:\Projects\amayui-re-dev`；起始 HEAD `ab63a3c1`（两树一致，clean）
- 写入范围：dev 代码；日志/报告/ON 产物只写 `E:\Projects\amayui-re\.tmp\v13-u1\`
- 未 commit、未改 `data/requirements/**`、`docs/**`、`AGENTS.md`、`CTX.md`、`corpus/**`、`saves/`；未 merge/reset/rebase
- 收尾 dev `out`：**OFF / split=8**（cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`）

## 0. 结论

- D 体 fs/gs 已按方案 A 实现：`%host` → `HostCtx.cpu`（`offsetof`）→ `X86.fs_base/gs_base`，U 体 `%cpu` 路径不变；fs/gs gate 已删，其余门保留。
- ON/split=8、1,332 根：`specialized=1003 skipped=329`（基线 `811/521`，**新增 +192**）；`fs:/gs: memory operand` **234 → 0**；`skip 0x45EAC0` 已消失。
- `0x45EAC0` 已进入 D 入口：`le_hit_45EAC0` → `{i32 0, ptr @g_45EAC0}`；`@g_45EAC0_s` 存在且 D body 是两级取址。
- **实测 `max-part = 21,376,838 B`**（超过旧 20 MiB / 20,971,520 B）。
- 新固定 cap：`max(20 MiB, (ceil(M/1 MiB)+1)*1 MiB)` = **22 MiB = 23,068,672 B**，已同步 `lift_gen.cpp` 与 `tests/cmake/lift_aot_split.cmake`。
- `--verify-split`：更新 cap 前按旧 cap 红（`part 0 is 21376410 B, above the 20 MB bound`），更新后 OK（`max-part=21376838 B`）。
- 具名 CTest（ON）：`lift-aot-split-manifest` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook` / `proto-fsgs-lifted` **4/4 绿**；手工 `lift_aot_split.cmake` OK。
- boot-240 / SAVE10 指纹符合预期；OFF 恢复后 `--verify-split` OK，新夹具 CTest 仍绿，纯守卫仍绿。
- 无 blocker。

## 1. 文件变更与 git 状态

`git -C E:\Projects\amayui-re-dev status --porcelain`：

```
 M apps/emulator-lift/CMakeLists.txt
 M apps/emulator-lift/src/gen/lift_gen.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.h
 M apps/emulator-lift/tests/cmake/lift_aot_split.cmake
?? apps/emulator-lift/tests/ir/lift_fsgs_stub.cpp
?? apps/emulator-lift/tests/ir/roots_fsgs.txt
?? apps/emulator-lift/tests/proto_fsgs_lifted.cpp
?? tools/make-fsgs-pe.mjs
?? tools/test/dabi-fsgs.test.mjs
```

`git -C E:\Projects\amayui-re status --porcelain`：空（只写了 gitignored 的 `.tmp/v13-u1/`）。

主要改动：
- `lift_gen_emit.cpp`
  - `FnEmit::eaOf`：fs/gs 分支加 `dabi_` 分叉；D 分支 `GEP %host + offsetof(lift::proto::HostCtx, cpu)` → `load ptr` → `GEP + xoff`（`x87l::kFsBase/kGsBase`）→ `load i32`；U 分支保持 `cpuGep(xoff)`；加法仍是 `bin("add","i32",...)`。新增 `#include <cstddef>`（`offsetof` 的显式来源；不新增 `guest_state.h` 依赖）。
  - `protoDabiNeedsCpuReason`：删除 fs/gs 内存操作数循环；保留 caller/SSE/x87/stop/div/shift/cmpxchg/atomic/rep 等全部既有判据。
  - 注释/文案同步：~92、~266、`protoDabiNeedsCpuReason` 头注、`emitProtoBody` 的 `fs-gs` 注释与两处 fail 文案已去掉 `fs-gs`。
- `lift_gen.cpp`
  - `kMaxPartBytes` 20971520 → **23068672**；`--verify-split` 头注、越界错误文案改为引用 `kMaxPartBytes`；`--proto-dabi-skip-unsupported` help 去掉 `fs-gs`。
- `tests/cmake/lift_aot_split.cmake`：上界字面量/注释/错误文案同步为 22 MiB（23,068,672 B）。
- `CMakeLists.txt`：上界注释 `≤ 20 MB` → `≤ 22 MiB`；新增 `lift-proto-fsgs-lifted` / `proto-fsgs-lifted`（顶层、pure 档、缺 clang/node 走 stub + SKIP 77）。
- 新增：`tools/test/dabi-fsgs.test.mjs`（纯源码形状守卫）、`tools/make-fsgs-pe.mjs`、`tests/ir/roots_fsgs.txt`、`tests/ir/lift_fsgs_stub.cpp`、`tests/proto_fsgs_lifted.cpp`。
- **未加** mutation 条目（按父级裁决默认不加）。

## 2. 纯守卫：先红后绿

命令（cwd = `E:\Projects\amayui-re-dev`）：`node --test tools/test/dabi-fsgs.test.mjs`

- 红：`E:\Projects\amayui-re\.tmp\v13-u1\impl\red-guard.log`
  - exit 1；`tests 4 / pass 1 / fail 3`
  - 红的 3 条：`eaOf` fs/gs 分支缺 `xoff = m.seg_fs ? x87l::kFsBase : x87l::kGsBase`（当时还没有 `dabi_` 分叉）；`protoDabiNeedsCpuReason` 仍含 `seg_fs/seg_gs` 拒因；`emitProtoBody` fail 文案仍含 `fs-gs`。
  - 当时已绿的 1 条：段寄存器操作数门 + 1/2/4 字节内存门（本来就在，符合预期）。
- 绿（实现后）：`...\impl\green-guard-after-fix.log`，以及收尾重跑 `...\impl\final-guard.log`
  - exit 0；`tests 4 / pass 4 / fail 0`。

守卫断言覆盖：
- `FnEmit::eaOf` 的 fs/gs 块：常量来源必须是 `offsetof(lift::proto::HostCtx, cpu)`（且 D 分支无裸 `272`）；`%host` GEP → `load ptr` → `xoff` GEP → `load i32` 次序；D 分支无 `cpuGep`/`%cpu`；无 `%host + 52/56` 直达；全块 `%host` GEP 恰一次；U 分支仍 `cpuGep(xoff)`；加法仍 `i32`。
- `protoDabiNeedsCpuReason` 函数体无 `seg_fs/seg_gs`、`fs:/gs`、`op.mem.seg_fs`。
- `dabiUnsupportedReason` 仍保留 `RegClass::Seg` 段寄存器操作数门与文案；`unsupportedReasonOf` 仍保留 1/2/4 字节大小门与文案。
- `emitProtoBody` 两处 fail 文案为 `guest call/shim/stop/SSE/x87 is out of scope`（不再含 `fs-gs`）。
- 测试文件首行有 `/** @env pure @kind gate @why ... */` pragma。

## 3. 运行期夹具（合成 PE + CTest）

新增：
- `tools/make-fsgs-pe.mjs`：合成 PE；`0x401000` = `mov eax, large fs:0` / `mov edx, eax` / `mov eax,11223344h` / `mov large fs:0, eax` / `ret`；`0x401100=ret`（强制 closure）。PE 头按字节写（与 `make-rep-pe.mjs` 一样规避 PE 签名字面量）。
- `tests/ir/roots_fsgs.txt`：`0x401000`、`0x401100`。
- `tests/ir/lift_fsgs_stub.cpp`：缺 clang/node 时的 `g_401000` 替身。
- `tests/proto_fsgs_lifted.cpp`：`X86.fs_base = kRight(0x403000)`（正确、已提交），`HostCtx.state.s.fs_base = kWrong(0x402000)`（不同、已提交），两处放不同哨兵；断言 EDX=从正确地址读到的值（≠错地址哨兵）、EAX=写入值、`mem[kRight]=0x11223344`、`mem[kWrong]` 哨兵不变、canonical `state.s.fs_base` 未被改写、EIP/ESP 返回形状。
- CMake target `lift-proto-fsgs-lifted` / CTest `proto-fsgs-lifted`（最外层注册）。

结果：
- ON：构建成功（`impl\fsgs-fixture-build.log`）；`ctest -R '^proto-fsgs-lifted$'` **Passed**（`impl\fsgs-fixture-run.log`）。
- 生成 IR 取证（复制件 `impl\fsgs_dabi.ll`）：`@g_401000_s` 内 `%host + 272` → `load ptr` → `+52` → `load i32`；`@g_401000_s(ptr %host, ptr %mem, i32 %ret_ea, %g_401000_in %ins)`。
- OFF：重新构建并跑 `proto-fsgs-lifted` **仍 Passed**（`impl\off-fixture-build.log` / `impl\off-fixture-run.log`）；它显式生成自己的 D-ABI IR，不依赖主 `out/aot` 的 ON 状态。
- 缺 clang/node 的 SKIP 77 分支代码路径保留（本机 clang/node 都存在，此分支未实际触发）。

## 4. ON / split=8 生成

配置（`impl\on-configure.log`）：`cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"`

清理旧 `out/aot/lift_aot.ll` / `.obj` / `.split.txt` / `lift_aot.part*.ll|obj` 后构建：
- `emulator-lift-gen`：exit 0（`impl\on-gen-build.log`）。
- `emulator-lift-aot-generated`：exit 0（`impl\on-aot-generated.log`）。
- `amayui-cli`：exit 0（`impl\on-cli.log`）。

### 4.1 生成读数

- `proto-dabi: specialized=1003 skipped=329 of 1332`（`impl\on-aot-generated.log:20`）。
- 基线 `specialized=811 skipped=521` ⇒ **新增 specialized = 192**。
- `skip 0x45EAC0`：**0 条**（已消失）。
- `fs:/gs: memory operand`：**234 → 0**。
- skip 直方图（329 条，分类求和 = 329）：
  - `x87` 170
  - `S5 call site` 104
  - `div/idiv` 31
  - `D-D canonical` 12
  - `guest atomic RMW (C2 gate)` 4
  - `host hook entry (@lift_host_hook)` 2
  - `S5/B resume` 1
  - `segment register access is out of scope` 1
  - `non-lock cmpxchg with memory destination` 1
  - `MMX/SSE packed` 1
  - `SSE` 1
  - `intrinsic root is out of scope` 1
- 对比基线，`fsgs 234 → 0`，其余类别有重排/增加（x87 152→170、S5 91→104、div 29→31 等），说明部分 fs/gs 根在删 gate 后落入第二拒因；没有为放行而放宽其它门。

### 4.2 `0x45EAC0` 的 IR 证据

从保留的 ON 产物 `E:\Projects\amayui-re\.tmp\v13-u1\on-aot\lift_aot.part00.ll`（已复制）检查：
- `le_hit_45EAC0`（line 5459）：
  ```
  le_hit_45EAC0:
    ret %LiftEntry { i32 0, ptr @g_45EAC0 }
  ```
- `@g_45EAC0_s` 定义：`define %g_45EAC0_out @g_45EAC0_s(ptr %host, ptr %mem, i32 %ret_ea, %g_45EAC0_in %ins) #0 {`（line 172687）。
- 其 D body 中（行 172687..173325）：
  - `getelementptr i8, ptr %host, i64 272` × 3
  - `load ptr, ptr` × 3
  - `getelementptr i8, ptr %tN, i64 52` × 3（对应 3 个 `fs:0` 站点）
  - `getelementptr i8, ptr %tN, i64 56` × 0
  - 对 `%host` 直接 `getelementptr ... i64 52/56` × 0
  - 片段（`impl\ir-45EAC0-snippet.txt`）：
    ```
    %t12 = getelementptr i8, ptr %host, i64 272
    %t13 = load ptr, ptr %t12, align 8
    %t14 = getelementptr i8, ptr %t13, i64 52
    %t11 = load i32, ptr %t14, align 4
    ```
- `@g_45EAC0` wrapper 定义在 line 173326。

## 5. cap 更新与 `--verify-split`

- ON 实测 manifest（更新 cap 前后生成内容一致）：
  - `split=8 functions=8331 bytes=170975594 max-bytes=21376838`
  - 8 份 functions/bytes（`lift_aot.part00..07.ll`）：
    - part 0: 1,043 fns / 21,376,410 B
    - part 1: 1,040 / 21,370,814
    - part 2: 1,041 / 21,370,322
    - part 3: 1,041 / 21,374,942
    - part 4: 1,041 / **21,376,838**（M）
    - part 5: 1,041 / 21,365,948
    - part 6: 1,042 / 21,370,072
    - part 7: 1,042 / 21,370,248
- 旧 cap 下 `--verify-split`（`impl\on-verify-split-precap.log`）：exit 1，`part 0 is 21376410 B, above the 20 MB bound`。
- 计算：`M=21,376,838`；`ceil(M/1,048,576)=21`；`(21+1)*1,048,576=23,068,672`（22 MiB）；`max(20,971,520, 23,068,672)=23,068,672`。**新 cap = 23,068,672 B**。
- 已同步：
  - `apps/emulator-lift/src/gen/lift_gen.cpp` 的 `kMaxPartBytes = 23068672`（固定常量，非动态），注释/帮助/错误文案同步。
  - `apps/emulator-lift/tests/cmake/lift_aot_split.cmake` 的 `if(_real_bytes GREATER 23068672)` 与注释/错误文案。
  - `apps/emulator-lift/CMakeLists.txt` 的 stale `≤ 20 MB` 注释改为 `≤ 22 MiB`。
- 更新 cap 后重建 `emulator-lift-gen` / `emulator-lift-aot-generated` / `amayui-cli`：均 exit 0（`impl\postcap-gen-build.log` / `impl\postcap-aot-generated.log` / `impl\postcap-cli.log`）。
- 更新后 `--verify-split`（`impl\on-verify-split.log`）：exit 0
  ```
  lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=21376838 B)
  ```
- 手工诊断脚本（`impl\on-manual-split-cmake.log`）：exit 0
  ```
  -- lift_aot_split: OK（LIFT_AOT_SPLIT=8；Σfunctions=8331；最大份=21376838 B）
  ```

## 6. 具名 CTest（ON）

命令：`ctest --test-dir out -R '^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook|proto-fsgs-lifted)$' --output-on-failure`

结果（`impl\on-ctest-named.log`）：**4/4 Passed**
- `lift-aot-split-manifest` 4.51s
- `lift-aot-ir-target-attrs` 3.81s
- `lift-gen-host-hook` 3.65s
- `proto-fsgs-lifted` 0.19s

## 7. 运行期指纹（ON / split=8）

私有 `--appdata` 放在 `E:\Projects\amayui-re\.tmp\v13-u1\impl\appdata\{boot240,save10}`（未触碰 `saves/`）。

### boot-240（`impl\on-boot240.log`）

命令：`amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install --appdata ... --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info`（`LIFT_PROTO_DABI_STATS=1`）
- exit 0
- `stop : stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）`
- `frames : 240`
- `arena in_use=108595152 peak=108595152 surfaces=21`
- `table ... misses=0`
- `proto-dabi: ... shim-shell-esp-bad=0 ... sync-call=2 sync-call-ok=2 sync-call-stop=0`
- 无 `[sync-call] ⛔`
- `synthetic : 定时器回调=0 续延=16 SEH 派发(raise=0 handler=0 unhandled=0)`

### SAVE10（`impl\on-save10.log`）

命令：`amayui-cli.exe --game-dir ... --appdata ... --present headless --skip-logo --audio off --time-limit 120 --log-level info --plugin scripts/plugins/routes/scenario-save10-field.ts`（`LIFT_PROTO_DABI_STATS=1`；saves 复制进私有 appdata）
- exit 0
- `scenario-save10: survived`；`stop : plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`
- `proto-dabi: ... sync-call=44 sync-call-ok=44 sync-call-stop=0`
- `synthetic : ... SEH 派发(raise=0 handler=0 unhandled=0)`
- 无新 loud stop；仅做指纹，未做墙钟 A/B。

## 8. OFF / split=8 收尾恢复

- 清理旧 `lift_aot` 产物后配置：`-DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE= -DLIFT_AOT_PROTO_DABI_SKIP=OFF -DLIFT_AOT_SPLIT=8`（`impl\off-configure.log`）
- Cache 核对：`_DABI` 空、`_FILE` 空、`_SKIP=OFF`、`_SPLIT=8`。
- 重建 `amayui-cli`：exit 0（`impl\off-cli.log`）。
- OFF `--verify-split`（`impl\off-verify-split.log`）：
  ```
  lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=19279084 B)
  ```
  manifest：`split=8 functions=8331 bytes=139166331 max-bytes=19279084`。
- OFF 下构建并跑 `proto-fsgs-lifted`：**Passed**（`impl\off-fixture-build.log` / `impl\off-fixture-run.log`）。
- 收尾纯守卫重跑（`impl\final-guard.log`）：4/4 pass。
- 未删除 `out-user/`，未动别人的树。

## 9. 测试执行口径（跑了哪些 / 为什么 / 没跑哪些）

已跑（都是改到面/父级指定）：
- `node --test tools/test/dabi-fsgs.test.mjs`：新守卫，先红后绿（实现前后各一次 + 收尾一次）。
- `ctest -R '^proto-fsgs-lifted$'`：新运行期夹具，ON 与 OFF 各一次。
- ON 具名 `ctest -R '^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook|proto-fsgs-lifted)$'`：生成物/形状面 + 新夹具。
- `cmake -DLIFT_AOT_DIR=... -DLIFT_AOT_SPLIT=8 -P tests/cmake/lift_aot_split.cmake`：手工诊断，确认两处 cap 副本一致。
- `emulator-lift-gen --verify-split out/aot --split 8`：ON（更新 cap 前后）与 OFF。

未跑（按 AGENTS §18 / 父级约束）：
- 全量 `ctest`、`pnpm test`、`pnpm verify`、全量 mutation、`-j1` 全量构建、全量 test target 构建。
- 未跑 `mutate-check`（默认不加 mutation 条目）。
- 缺 clang/node 的 SKIP 77 路径未实际触发（本机工具链齐全）。

### 9.1 change-review 补丁：`proto-fsgs-lifted` 的 finish 标签与 CTest 名对齐

- 父级在独立 change review 之后追加运行纯门禁时发现：`node --test tools/test/cmake-test-entry.test.mjs` 在"没有 flag 的 `add_test` 与源文件里的用例名对得上"处红 —— `tests/proto_fsgs_lifted.cpp` 的 `finish("lift-proto-fsgs-lifted")` 与 CTest 名 `proto-fsgs-lifted` 不一致（既有 `proto-rep-lifted` 有 exception，本用例不应加 exception）。
- 修复：`apps/emulator-lift/tests/proto_fsgs_lifted.cpp` 的 `g_current_case` 与 `finish(...)` 都改为 `"proto-fsgs-lifted"`；**未添加** exception 条目。
- 重建夹具 target（OFF/split=8）：exit 0（`impl\fix-finish-label-build.log`）。
- `node --test tools/test/cmake-test-entry.test.mjs tools/test/dabi-fsgs.test.mjs`（cwd = dev）：**7/7 pass**，exit 0（`impl\fix-cmake-test-entry-and-guard.log`）。
- `ctest --test-dir apps/emulator-lift/out -R '^proto-fsgs-lifted$' --output-on-failure`：**1/1 Passed**，exit 0（`impl\fix-proto-fsgs-ctest.log`）。
- 复跑后 dev `out` 仍为 OFF/split=8；工作树仍只有预期 U1 文件改动/未跟踪。

## 10. 失败 / blocker / 发现

- 无 blocker。
- 预期失败：新纯守卫在实现前红（3/4）；旧 cap 下 `--verify-split` 红（实测 M > 20 MiB，正是裁决点）。
- change-review 补丁：`proto-fsgs-lifted` 的 finish 标签与 CTest 名不一致导致 `cmake-test-entry` 红；已改标签（不加 exception）并复跑 7/7 绿，见 §9.1。
- 新增 specialized 为 +192（不是静态上界的 210）：`0x45EAC0` 已通过，但部分 fs/gs 根仍被第二拒因挡住（S5 call site 等）；未放宽这些门。
- `proto-fsgs-lifted` 生成 IR 的 `lift-gen --check` 日志出现 `traps=2(0 unsupported + 2 bad)`（合成 PE 的 decode 计数；与 rep 夹具同类合成形状，非产品叶子；不影响 D 体生成与测试断言）。
- 构建成本：cap 更新后按依赖关系重新生成并重编了 8 份 IR（`emulator-lift-aot-generated` + `amayui-cli`）均成功；未测墙钟。

## 11. 残余风险 / 未做

- 未实现也不声称支持 `lea` / rep-string（`movs/stos/scas/cmps`）带 fs/gs 前缀的语义（本批 234 根无此形态）。
- 运行期夹具只覆盖 `fs:0` 读写（32 位 `mov`）；`gs:`、非零 disp、32 位回绕、异常展开路径（`0x45EAC0` 的 SEH handler `0x515560`）均未做运行期语义断言；静态 guard 覆盖 D 分支的 gs 偏移选择路径。
- `LIFT_AOT_NOTE_WRITE=ON` + D 体的既有 `%cpu` 问题不在 U1 范围，未触碰。
- 未改 docs（按本任务合同，docs 不归实现者改）；实现/验收读数已落本报告与 `.tmp/v13-u1/impl/`。ON `lift_aot.split.txt` + 8 份 `part*.ll` 已保留在 `.tmp/v13-u1/on-aot/` 供复审。
- 未 commit、未改需求单、未改 saves。

## 12. 日志 / 产物位置（主树 `.tmp/v13-u1/`）

- `impl\red-guard.log`、`impl\green-guard-after-fix.log`、`impl\final-guard.log`
- `impl\on-configure.log`、`impl\on-gen-build.log`、`impl\on-aot-generated.log`、`impl\on-cli.log`
- `impl\on-verify-split-precap.log`、`impl\on-verify-split.log`、`impl\on-ctest-named.log`、`impl\on-manual-split-cmake.log`
- `impl\postcap-gen-build.log`、`impl\postcap-aot-generated.log`、`impl\postcap-cli.log`
- `impl\on-boot240.log`、`impl\on-save10.log`、`impl\appdata\{boot240,save10}\`
- `impl\fsgs-fixture-build.log`、`impl\fsgs-fixture-run.log`、`impl\fsgs_dabi.ll`、`impl\ir-45EAC0-snippet.txt`
- `impl\off-configure.log`、`impl\off-cli.log`、`impl\off-verify-split.log`、`impl\off-fixture-build.log`、`impl\off-fixture-run.log`
- `impl\fix-finish-label-build.log`、`impl\fix-cmake-test-entry-and-guard.log`、`impl\fix-proto-fsgs-ctest.log`
- `on-aot\lift_aot.split.txt`、`on-aot\lift_aot.part00..07.ll`
