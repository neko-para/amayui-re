# C1b-2 + C1b-3 实现报告（目标入口模型切换）

- 日期：2026-12-16（macOS arm64，单工作树 `main`，工作树干净起 / 未 commit）
- 范围：只做 C1b-2+3（目标模式、入口/表、D 控制流内化、测试/守卫/夹具、验证）；未混 C3 / S5 B5a / C1b-4 清理 / A-B / 全量 mutation。
- 日志目录：`.tmp/v13-c1b/c1b-2-3/`
- **未 commit**（工作树仍有未提交改动；未改 `data/requirements/**` / `docs/**` / `AGENTS.md` / `CTX.md` / `corpus/**` / `saves/**`；未新建 `out-*`；未碰 `out-user/`）。

## 1 · 结论 / 当前状态

产品目标形状已经能生成、能验证 IR、能编译链接（`emulator-lift-aot-generated` + 8 个 part obj + `amayui-cli`），
`lift-entry-model` / `lift-entry-abi` / 被改源码守卫 / `lift-emit-edges` / `lift-closure-imm32` /
`lift-s7-contagion` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook` 全部绿。

但有两个**必须由父级/用户裁决的实测发现**（本轮按纪律停下，没有静默改 split/cap、没有 promotion、没有加特例）：

1. **目标形状 max-part 超 30 MiB cap**：`split=8` 最大份 **41,737,590 B** > `31,457,280 B`；
   总 IR **333,704,171 B**（8 份）⇒ 至少需要 `split >= 11`（建议 12）或抬高 cap（≥ 41,737,590 B）。
   `--verify-split` / CTest `lift-aot-split-manifest` 因此红（**仅此一条**；其余 verify 绿）。
2. **目标形状 boot 命中 `@lift_entry_miss` 非 root 外部入口**：`stop @ eip=0050C764`，
   `target EA 0050C764 (kind=3)`。来源 = D 分量 `0x50C71C` 的静态边 `bb_50C735 -> 0x50C764`
   （IR `out/aot/lift_aot.part05.ll:860120-860122`）；`0x50C764` 是 D 分量 `0x50C75F` 的**非 root entry**
   （表里只有 `0x50C75F` 一行，没有 `0x50C764`；生成物里没有任何 `call i32 @lift_d_50C75F(...)`，
   所以不是 host-entry mismatch 调用，而是我们按 plan §1.2 e 生成的停站点）。
   按用户 2026-12-16 裁决：不 promotion、不新增 root、不扩 U 例外 ⇒ 已停下报告。
   ON / OFF 各跑一次 boot-240 读数一致（`frames=0`，`dispatch total=1`，`WARNING=0`，`raise=0`，
   `table misses=0`，`sync-call=0/0/0`）。SAVE10 因 boot 在第一帧前就停，未继续跑。

## 2 · 改动文件

产品代码：
- `apps/emulator-lift/src/gen/lift_gen_emit.h`：`GenIrTarget::proto_dabi_target_mode`；`AotEntryRow` +
  `buildAotEntryRows` / `aotTableEntryFunctionName` / `aotLookupEntryFunctionName`。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp`：
  - target mode 覆盖 eff `proto_dabi_eas` = 全部非 U 例外 root、强制 closure；`dabi_` 只看 target mode/probe；
    目标模式不支持 = coverage fail（不再 skip 回退）。
  - host D entry `@lift_d_<root>`：`%host` 先取、`%ea != root` ⇒ `@lift_entry_miss(host, ea, 3)` + `-2`；
    status 0/HANDOFF/BAIL(`& 0x7fffffff`)/halt 四支；直调 `@g_<root>`（不再 lookup / `@lift_enter`）。
  - 删除 `@lift_cc_` / `@lift_old_` / `@lift_enter` 的字面量发射与 split 扫描；`genFunctionName` 走 policy。
  - `uCallCallee`：U→D `@lift_d_`、U→U `@u_`；U 例外 U 体命名 `@u_<root>`。
  - D 控制流内化：`protoTailKindOf`（Boundary/DRoot/UException/DNonRoot/Unknown）；
    `emitProtoContinuation`（本地 / D root 尾转 / U 例外尾转 / 边界 HANDOFF / 其余停站点）；
    `emitProtoEntryMissStop` 点名 EA + status 1；静态外部 non-root / dropped / unknown 生成期不 fail；
    动态 call/jmp in-frame ladder（stub 页 → lookup kind0/kind1/miss；dynamic call 用调用点静态 ret，
    jmp 用 `%ret_ea`；kind0 canonical reload 9 槽，kind1 `%GuestOut`；`kSehDispatchEa` 显式 HANDOFF）；
    D→D / D→U / shell success 臂按 BAIL 匹配 ret 续接，BAIL detail=0 / HANDOFF detail=next；
    shell 非 0 出口保持；`@lookup_entry` kind0 `@g_` / kind1 `@u_`，table/pin/rows 同源。
  - D 体保留脚本派发点 `@lift_instr_hook` 注入（旧 U 路径消失后仍必须注入；本次生成 hook 站点=3）。
  - `emitProtoEntryMissStop` / 动态 miss 分支清 block-scope GEP/寄存器缓存并从 canonical reload，
    修掉 clang -O2 的 dominance 崩溃（`%t999` 定义在兄弟块）。
- `apps/emulator-lift/src/gen/lift_gen.cpp`：产品路径打开 target mode（`--no-s7` 诊断形状保持旧 U ABI）；
  table/pin 使用 row builder（ENTRIES=rows、FUNCTIONS=唯一 fn）；`liftDefineNames` / `--verify-ir-target`
  接受 `lift_d_` / `u_`；probe/audit 仍走 selection。
- `apps/emulator-lift/src/aot/lift_abi.cpp`：`lift_call_guest` status 契约改 BAIL|next / SEH 显式 HANDOFF /
  负数 HANDOFF；`lift_entry_miss` 点名 target EA + kind + `Trap`。
- `apps/emulator-lift/CMakeLists.txt`：顶层新增 `lift-entry-abi`（链接 `amayui-runtime`）；未删 CMake
  `LIFT_AOT_PROTO_DABI(_FILE/_SKIP)` flag。

测试 / 守卫 / 夹具：
- `apps/emulator-lift/tests/lift_entry_abi.cpp`（新）：`lift_call_guest` 四支 / `lift_entry_miss` 点名 /
  D→U→D 多层 BAIL / sync kind1 拒绝 / 9 槽传递。
- `apps/emulator-lift/tests/entry_model.cpp`（`lift-entry-model` 扩展）：policy + row builder + host entry
  四支 + lookup kind0/1 + 静态外部/停站点 + 动态 call/jmp ladder + mixed 跳表 + D→U→D/U→D 形状。
- `apps/emulator-lift/tests/emit_edges.cpp`：改目标 D 形状；保留本地 jcc `br bb_<EA>` 断言（mutation 面）。
- `apps/emulator-lift/tests/closure_imm32.cpp`：0x4F80E0 找 `@lift_d_`；0x513B90/0x41389A 找 `@u_`。
- `apps/emulator-lift/tests/s7_contagion.cpp`：witness 改读 `@g_<root>_s` 的 D 调用边集合；旧 `ret i32`
  判据降级为诊断；保留 ON>OFF 的 W 与 criteria 差分。
- `apps/emulator-lift/tests/proto_dabi.cpp`：`lift_call_guest` 正数 next 断言改 BAIL|next。
- `apps/emulator-lift/tests/cmake/lift_aot_split.cmake`：`lift_d_` / `u_` 正则。
- `tools/test/{lift-ud-gate,du-call,tail-handoff,dabi-jmp-handoff}.test.mjs` 更新；`root-proto-phi` 无需改、仍绿。
- `tools/mutate-check.mjs`：只改既有 `to/from`（`lift-aot-ir-target-attrs` 改 `emitProtoHostEntry` 的
  `#0` 行；`lift-emit-edges` 改 `emitJcc` 的 local jcc 分支；未新增条目）。

## 3 · 8 个 skip 根的处理（实施前 probe 定位 → 实施后 0 skip）

实施前（`.tmp/v13-c1b/c1b-2-3/probe-before-all.log`）：target-D 8,327 requested / 8,319 eligible / **8 skipped**：
- 6 个 direct-call resume（static call 成功臂 ret 在分量外且非 dispatchable）：
  `0x00418B90`（resume `0x418C93`）、`0x00418CC0`（`0x418E00`）、`0x0041B640`（`0x41B974`）、
  `0x004344A0`（`0x434702`）、`0x00441DAD`（`0x441DB6`）、`0x004C7220`（`0x4C777A`）。
- 2 个 deferred-phi label：`0x004EF1F6`、`0x004EF974`（动态 call 的本地 resume 边没有登记 IR 源 label）。
处理：6 个走 plan §1.2 e 的 `@lift_entry_miss` 停站点（生成期不 fail）；2 个由动态 call ladder 的本地
resume + `edge_src_label_` 登记解决（不再 deferred-phi 缺 label）。**没有 promotion / 新 root / 扩 U 例外**。
实施后（`.tmp/v13-c1b/c1b-2-3/probe-final-all.log`）：
`target-D coverage: requested=8327 eligible=8327 skipped=0`；raw `result=skip` = 0。

## 4 · 目标形状读数（ON split=8，`RelWithDebInfo`, `NOTE_WRITE=OFF`）

- `LIFT_AOT_PIN_ROOTS=1332`, `LIFT_AOT_PIN_ENTRIES=8495`, `LIFT_AOT_PIN_FUNCTIONS=8331`,
  `LIFT_AOT_PIN_INSTR_HOOK_SITES=3`。
- 表行：`LIFT_AOT_ENTRY` 共 **8,495** = **8,327** `lift_d_`（D root 一行）+ **168** `u_`（4 U 组件每 entry 一行）。
- `.ll` 定义：`define i32 @lift_d_*` = **8,327**；`define i32 @u_*` = **4**；
  `@lift_cc_` / `@lift_old_` / `@lift_enter` 行 = **0**。
- 8 份：总字节 **333,704,171**；`split=8 functions=8331`；**max-bytes 41,737,590**（超 30 MiB cap，
  见 §7 A）。
- `verify-split`：**FAIL**（`part 0 is 41,729,051 B, above 31,457,280 B`；`split-cmake.cmake` 同样只报 cap）。
- `--verify-ir-target`：**OK**（parts=8; defines=8331; cpu=apple-m1; features=252 chars）。
- `--verify-host-hook`：**OK**（parts=8; bb_4BA718 id0=1; bb_4BAA33 id1=1; total=2）。
- `opt -passes=verify` 8 份：**全部 0**（`/opt/homebrew/opt/llvm/bin/opt`）。
- 目标生成命令日志：`.tmp/v13-c1b/c1b-2-3/build-on-generated.log`；
  验证日志：`verify-split-on.log` / `verify-ir-on.log` / `verify-hh-on.log`；part 哈希：`on-aot.sha256`。

## 5 · OFF 对照与最终 cache

- ON configure flags：`-DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE=$PWD/../../.tmp/v13-onmac/roots/prefix-1332.txt -DLIFT_AOT_PROTO_DABI_SKIP=ON -DLIFT_AOT_SPLIT=8`
  （`configure-on.log`）。
- OFF configure flags：`-DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE= -DLIFT_AOT_PROTO_DABI_SKIP=OFF -DLIFT_AOT_SPLIT=8`
  （`configure-off.log`）。
- OFF 重新生成后与 ON 保存的 8 份 `.ll` **逐字节相同**（`cmp` 全 identical）；`lift_pin.h` / `lift_table.inc`
  也逐字节相同。理由：target mode 下产品 D 集只由 components + policy 决定，`--proto-dabi*` 只作
  probe/audit 对照（plan §3 / M3）。因此 OFF 的 `--proto-dabi*` 不改变产品 D 集。
- 最终 `apps/emulator-lift/out` cache（已还原）：
  `CMAKE_BUILD_TYPE=RelWithDebInfo`, `LIFT_AOT_SPLIT=8`, `LIFT_AOT_NOTE_WRITE=OFF`,
  `LIFT_AOT_PROTO_DABI=`, `LIFT_AOT_PROTO_DABI_FILE=`, `LIFT_AOT_PROTO_DABI_SKIP=OFF`。
  `out/aot` 是同一份 target 形状（OFF 生成）；`amayui-cli` 已按 OFF cache 重新链接。

## 6 · boot / SAVE 读数

ON 目标构建（`LIFT_PROTO_DABI_STATS=1`，私有 `--appdata`）：
- `RUN_EXIT=2`；`stop : unimplemented-slot @ eip=0050C764（非正常结局） — proto-dabi: @lift_entry_miss target EA 0050C764 (kind=3: static external / host-entry mismatch)`。
- `frames=0`（`--max-frames=240`）；`dispatch total=1`；`table entries=8495 lookups=1 hits=1 misses=0`；
  `region arena in_use=0 peak=0 surfaces=0 heap_blocks=24`；`synthetic 定时器回调=0 续延=0 raise=0 handler=0 unhandled=0`；
  `proto-dabi: dispatches=1 d2d-calls=693 d2d-ok=688 shim-shell=370 shim-shell-esp-bad=0 sync-call=0 sync-call-ok=0 sync-call-stop=0`；
  `WARNING` 行数 0。日志：`boot240/boot240.log`。
- OFF 目标构建同样命令：**完全同一 stop / frames=0 / dispatch=1 / misses=0 / sync-call=0/0/0 / WARNING=0**；
  日志 `boot240-off/boot240.log`。
- **SAVE10 未跑**：boot 在第一帧前已按 plan §1.2 e 停在非 root 外部入口；按“命中非 root 外部入口就停下报告”的纪律不继续。
- 目标形状 boot 命中的不是 host-entry 参数错：IR 里无 `call i32 @lift_d_50C75F(...)`（只有定义），
  命中的是 D 分量 `0x50C71C` 的静态边停站点（`part05.ll:860120-860122`，target=0x50C764）。

## 7 · 阻塞 / 待父级裁决

**A. split/cap（plan §5.2）**
- `max-bytes=41,737,590` > `31,457,280`；总 bytes `333,704,171`。
- 选项（需显式裁决，本轮未改）：
  1) 保持 cap 30 MiB，把 `LIFT_AOT_SPLIT` 调到 ≥ 11（建议 12；当前 total/12 ≈ 27.8 MB，留余量）；
  2) 抬高 cap 到 ≥ 41,737,590 B（或按实际留余量，例如 43 MB）；
  3) 另开减体积单（不在本轮）。
- 在裁决前 `--verify-split` / CTest `lift-aot-split-manifest` 会红；其余目标验证全绿。

**B. 目标 boot 命中非 root 外部入口（plan §1.2 e / 用户 2026-12-16 裁决）**
- 目标：`0x0050C764`（非 root entry of D component `0x0050C75F`）；源：D component `0x0050C71C`
  的 `bb_50C735` 静态边；生成物已按 policy 发 `@lift_entry_miss(...,0x50C764,3)`，boot 实测停在 frame 0。
- 当前用户裁决禁止 promotion / 新 root / 扩 U 例外 ⇒ 没有改。选项：
  1) 接受这是目标形状的响亮 stop（登记为本轮发现，目标 boot 暂不可用）；
  2) 由用户/父级重新裁决该 EA 的入口模型（这是新语义裁决；不在 C1b-2+3 静默做）。
- SAVE10 以及 OFF boot 的后续验证在本发现裁决前停下。

## 8 · 已跑测试 / 命令与结果（具名，非全量）

- 生成器构建：`cmake --build apps/emulator-lift/out --target emulator-lift-gen --parallel 4` → 0。
- `lift-entry-model`（新 IR 形状）→ Passed；`lift-entry-abi`（新 runtime ABI）→ Passed。
- `proto-dabi`（更新旧预期）→ Passed。
- `lift-emit-edges` / `lift-closure-imm32` / `lift-s7-contagion` / `lift-aot-ir-target-attrs` /
  `lift-gen-host-hook` → Passed（`ctest-named-final.log`）。
- `lift-aot-split-manifest` → **Failed（仅 cap）**；`verify-split` 同上。
- `node --test` 五个源码守卫 → 24/24 pass（`node-guards.log`）。
- `node tools/lift.mjs --check` → 绿（`lift-check.log`）。
- `node tools/requirements.mjs --validate` → 6/6 通过（`requirements-validate.log`；未改 requirement 文件）。
- `node tools/mutate-check.mjs --list --match`：4 条既有条目静态检查通过（`from` 恰好 1 次；未跑 mutation 全量/条目执行）。
- 未跑全量 ctest / pnpm / mutation / A-B。

## 9 · 红 → 绿证据（真实旧形状 / 旧行为）

1) **源码守卫旧源快照红**：把新 5 个 `tools/test/*.test.mjs` 放到只含 HEAD 版 `lift_gen_emit.cpp/.h`、
   `lift_abi.cpp`、`run_app.cpp` 的临时根（`.tmp/v13-c1b/c1b-2-3/red-old`）运行：
   **14 fail / 10 pass**（红的是目标符号/目标 D 控制流/旧 gate/split 扫描/HANDOFF 形状等）；
   同步到新源后 **24/24 pass**（`node-guards.log`）。
2) **runtime ABI 旧行为红**：临时把 `src/aot/lift_abi.cpp` 换成 HEAD 版重编 `lift-entry-abi`：
   **7 failures / 50 checks**（`call-guest-bail-positive` 旧 HANDOFF、`entry-miss-names-ea` 旧 stop_kind/文案、
   `du-d-multilayer-bail-*` 旧 HANDOFF 上抛等）；换回新实现后 **0 failures**。
   日志：`red-entry-abi-run.log` / `green-entry-abi-run.log`。
3) C++ IR 形状测试（`lift-entry-model`）本身使用新 policy/IR 形状 API；其旧形状/旧符号的红由 (1) 的旧源
   snapshot 覆盖（旧 emitter 没有 `@lift_d_`/`@u_`、旧 row/host entry/动态 jmp HANDOFF 等），
   没有把“旧代码不编译新 API”当作红证据。

## 10 · 剩余项（不属于本批，留给 C1b-4 / C3）

- C1b-4：旧 ABI 残留测试（例如 `tests/lift_ir_proto.cpp` / `lift_ir_shim.cpp` / 手写 golden 的
  `lift_cc_` test-owned 符号更新）、`--no-s7` 旧形状夹具与 `--proto-dabi` 生成命令的清理、旧 ABI 注释/usage
  字符串、`old_body_` 参数/成员的最终删除、`@lift_cc_`/`@lift_old_` 相关文档与 mutation/测试名整理。
- C3：删除 CMake `LIFT_AOT_PROTO_DABI(_FILE/_SKIP)` 与 `LIFT_AOT_HAS_PROTO_DABI` 门（本轮保留；
  ON/OFF 生成物已证明与 flag 无关）。
- 本轮未改 `data/requirements/**`、`docs/**`、`AGENTS.md`、`CTX.md`、`corpus/**`、`saves/**`。
