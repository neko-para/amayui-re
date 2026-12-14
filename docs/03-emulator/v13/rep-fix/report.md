# D 体 rep 快路径寄存器往返修复（REQ M4 根因）

- 仓库：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main` 单树）
- 修复提交：`320ea479 fix(lift): D-ABI helper 边界物化整份 canonical 并守卫 rep store⊇reload`
- 只改产品文件：`apps/emulator-lift/src/gen/lift_gen_emit.cpp`（`git status` 交付时干净）
- 验证时 HEAD（修复前）：`ae274d5b`（含 `9edc7aef` U→D gate、`eb8301f1` 环 ebx/esp）

## 根因

**位置**：`apps/emulator-lift/src/gen/lift_gen_emit.cpp` · `FnEmit::emitString`（D 体 rep 的
`syncBeforeHostCall()` → `@lift_proto_rep_bulk`）· 配合 `FnEmit::flushRegs` / `FnEmit::emitProtoPhi` /
`FnEmit::flushBlockExit`。

**机制**（不是 `mov edx,ecx` 没置 dirty，而是 dirty 在跨块 SSA 传播时被清掉、canonical 没被物化）：

1. `emitString` 的 rep 分支在调用 helper 前执行 `syncBeforeHostCall()`；它只调 `flushRegs()`（旧代码），
   `flushRegs()` 只写回 `reg_dirty_` 为真的槽。
2. D-ABI 闭包里 `flushBlockExit` 对 `dabi_` **直接 return**（现源码 `:3050`），块出口**不写 canonical**；
   跨块值靠 `emitProtoPhi()`（现源码 `:3440`）从前驱 `exit_cache_` 接 SSA，并把这些槽**标 clean**（`:3462`/`:3522`）。
3. 因此 `g_4745A0_s` 的 `bb_4745B5` 里，`mov edx,ecx`（0x4745A3）、`mov ebp,esp`（0x4745A1）和
   `bb_4745A0` 里算出的 flags 已经是「从前驱带来的 clean SSA」，`reg_dirty_` 为假；canonical 里仍是入口旧值。
   helper 前的 `flushRegs()` 只看到本块写过的 6 槽（eax/ecx/ebx/esp/esi/edi），漏了
   edx(%st+8)/ebp(%st+20)/eflags(%st+32)。
4. `st_done_0` 合并点又把 **9 槽全 reload**，于是把 `bb_4745A0` 的入口旧值（edx=3）盖回 SSA，
   `0x4745DA mov esi,[edx+558h]` 取 EA `3+0x558=0x55B` → fault。

**旧生成物逐行证据**（`.tmp/v13-full/split1/lift_aot.ll`）：

- `1579159–1579170`：rep 前 store 只有 `%st+0/+4/+12/+16/+24/+28`（eax/ecx/ebx/esp/esi/edi；
  `%t75/%t76/%t77/%t78/%t79/%t80`）。
- `1579171`：`call i1 @lift_proto_rep_bulk(...)`。
- `1579231–1579249`：`st_done_0:` 逐槽 load `%st+0..+32`（含 `+8/+20/+32`；`%t117` = 重载后的 edx）。
- `1579250`：`%t130 = add i32 1368, %t117` —— 用重载后的 edx 算 `[edx+558h]` ⇒ 就是 fault 指令的 SSA 来源。

## 修法

**选择 (a) store 全（与 reload 对称），并在 helper 屏障的根因处修**：

- `FnEmit::syncBeforeHostCall()`（现源码 `:2951`）新增 `if (dabi_)` 分支（`:2958–2973`）：
  helper 调用前按 host 契约把 **9 槽全部**用 `loadReg(s)` 物化到 canonical（空缓存取 `%g_<F>_in` 入口值，
  仍正确），并清 dirty。理由是 `@lift_proto_rep_bulk` 的 runtime 实现会把 canonical ↔ cpu 各 40 B 同步，
  canonical 必须是完整现场。
- 这条也同时覆盖 rep 的 **fast / slow 两条路径**：9 槽 store 在分支之前，两条路径都经过；慢路径随后只更新
  ecx/esi/edi 并到 `done` 合并。
- 不是只给 rep 补 3 槽的局部补丁：DABI 下所有经 `syncBeforeHostCall()` 的 helper 边界都会完整物化，
  后续同类点不会因为“跨块 clean SSA 不在 canonical”再踩。当前 D 体其它 helper 点本来已经显式 9 槽
  （见下），不是该缺陷形态。

**其它 helper 调用点审计（`rg` + 读发射器）**：

| 点 | 现状 | 是否同类 / 是否改 |
|---|---|---|
| `emitString` → `@lift_proto_rep_bulk` | 旧：store 子集、reload 9 | 同类，**已修**（全 9 store） |
| `emitProtoCallShell` → `@shim_p0_*` | helpers 前显式 `loadReg` 9 槽（`:5592–5595`）；status=0 用 `%ShimOut` 9 槽；status≠0 reload 9 槽（`:5655–5659`） | 对称，无需改 |
| `emitProtoHandoffImpl` | 非 helper；返回前显式 9 槽 store（`:5206–5210`） | 不适用 |
| `emitProtoStop` → `@lift_proto_fault_commit` / `@lift_proto_stop` | helper 后没有“整份 reload”；之后从 cache/入口值显式写 9 槽 | 不是“store 子集/reload 全量”类；未改（见风险） |
| `@lift_call_guest_sync`（support） | 调 `@lift_proto_step`/`@lift_proto_shim_stub` 后直接从 canonical load 9 槽形成 `%GuestOut`；helper 自己维护 canonical | 不是“store 子集/reload 全量”类；未改 |
| D→D `@g_<F>_s` 调用 | 参数是 `%g_in` 9 槽 SSA，回调 `%g_out` 9 槽 payload；不写/不 reload canonical | 不适用 |

## 守卫与变异红

**守卫**：`FnEmit::verifyProtoRepStoresCoverReload`（现源码 `:6974`），在 `emitString` 的 rep `st_done`
reload 后调用（取样区间 `:7160–7166`、`:7268–7278`）。

- 读**已发射的 IR 文本**（`body_` 的两个字节区间），不读发射器计数器：
  把 `%st` 的 `getelementptr i8, ptr %st, i64 4*s` 映射回 9 槽，收集 helper 前 `store i32` 槽集合与
  `st_done` 的 `load i32` 槽集合；要求 **store ⊇ reload**。
- 解析不到 `%st` GEP、reload 区间为空、或 store 缺任意 reload 槽 ⇒ 点名 `fail()`（`lift-gen` exit 1），
  不静默。
- 只在 `dabi_` 的 rep 分支运行；对夹具 `lift-proto-rep-lifted`（`tests/ir/roots_rep.txt`，`rep stosd`）
  和全闭包 2635 个 D 体的所有 rep 站点都生效。

**变异红（实测，未加 `tools/mutate-check.mjs` 条目）**：

- 变异：在 DABI helper 屏障循环中临时 `if (s == 2) continue;`（删掉 edx 的 store），保持 reload 9 槽。
- 结果：`cmake --build apps/emulator-lift/out --target emulator-lift-gen lift-proto-rep-lifted` **exit 1**：
  `emulator-lift-gen: hard error during flags emission: proto-dabi rep @ 0x40100F: canonical store set before @lift_proto_rep_bulk misses reloaded slots: edx(%st+8) @ 0x0040100F (component root 0x00401000)`
  （日志 `.tmp/rep-fix/mutation-build.log`）。
- 源文件用 `cmp` 校验逐字节还原；随后重新构建夹具并绿。
- 反向（保留子集 store、把 reload 加回 9 槽）走同一个 `missing = load_mask & ~store_mask`，
  例如真实 `g_4745A0_s` 的 6 槽 store + 9 槽 reload 会点名 `edx(%st+8), ebp(%st+20), eflags(%st+32)`。
  本修法下 reload 本来就是 9 槽；“reload 加回 9”不是回归，守卫守的是 store 不许再缩成子集。

## 夹具 `.ll` 形状（改前 / 改后）

夹具生成命令（OFF 产品档也显式 `--proto-dabi`）：
```bash
cmake --build apps/emulator-lift/out --target emulator-lift-gen lift-proto-rep-lifted
# 产物：apps/emulator-lift/out/aot/rep_stosd.ll
```
解析 D 体 `@g_401000_s`，rep 调用前 store 槽集合 vs `st_done_0` reload 槽集合：

| | store 槽（`%st+` 偏移） | reload 槽（`%st+` 偏移） | 缺槽 |
|---|---|---|---|
| 改前（`.tmp/rep-fix/rep_stosd-before.ll`） | `[0,1,7]` = `[0,4,28]` | `[0..8]` = `[0,4,8,12,16,20,24,28,32]` | `[2,3,4,5,6,8]`（edx/ebx/esp/ebp/esi/eflags） |
| 改后（`.tmp/rep-fix/rep_stosd-after.ll` / 最终 `out/aot/rep_stosd.ll`） | `[0..8]` = `[0,4,8,12,16,20,24,28,32]` | `[0..8]` = `[0,4,8,12,16,20,24,28,32]` | `[]` |

夹具行号：改前 D 体 `define` `:540`、rep call `:567`、`st_done_0` `:615`；改后 call `:579`、`st_done_0` `:627`。

## 具名回归（OFF 档）

```bash
cmake --build apps/emulator-lift/out --target emulator-lift-gen lift-proto-rep-lifted
ctest --test-dir apps/emulator-lift/out --output-on-failure \
  -R '^(proto-rep-lifted|proto-dabi|seh-boundary|sync-call|lift-shim-outcome)$'
node --test tools/test/lift-ud-gate.test.mjs
```

读数（修复后、最终 OFF 还原后各跑一遍一致）：

- build：exit 0。
- CTest：**5/5 passed**（`proto-rep-lifted`、`proto-dabi`、`seh-boundary`、`sync-call`、`lift-shim-outcome`）。
- `lift-ud-gate.test.mjs`：**2 pass / 0 fail**。
- 为什么跑这几条：改动面 = D-ABI helper 边界（proto-dabi / rep / shim）与 rep 生成物；
  seh-boundary / sync-call / lift-shim-outcome 是 D-ABI 边界与 shim/sync 的具名回归。

## ON 两次对照

两次都用：
```bash
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt \
  --label <label> --split 1 --hard-timeout 3600
```
构建前 `node tools/experience.mjs status` = INACTIVE；跑完已 `--restore-off`。
**两次都不是绿，且都不是 fault，而是在同一个新的独立点挂死（下面给出采样与 IR）。**
两次都是我们确认挂死点后手动 SIGKILL 自己的子进程（`run_exit=137`），不是看门狗；因此 `oracle=wrong` /
`verdict=no-stop-line`，没有 stop_ea / frames / arena / misses 指纹（进程未收口，未产生那些行）。

| | 带 gate（`m3d-full`） | 不带 gate（`m3d-nogate-full`） |
|---|---|---|
| configure/build | exit 0 / 0（4s / 130s） | exit 0 / 0（4s / 138s） |
| `specialized / skipped` | `2635 / 741 of 3376` | `2635 / 741 of 3376` |
| shape | `single-O2-lto-abi` | `single-O2-lto-abi` |
| run_exit | `137`（手动终止） | `137`（手动终止） |
| oracle / verdict | `wrong` / `no-stop-line` | `wrong` / `no-stop-line` |
| stop_ea / frames / arena / misses | 空 / 空 / 空 / 空（未收口） | 空 / 空 / 空 / 空（未收口） |
| 挂死点 | `lift_cc_4942C0 +332`（main thread） | `lift_cc_4942C0 +332`（main thread） |
| 结果文件 | `.tmp/v13-onmac/m3d-full-result.txt`（副本 `.tmp/rep-fix/gate-result.txt`） | `.tmp/v13-onmac/m3d-nogate-full-result.txt`（副本 `.tmp/rep-fix/nogate-result.txt`） |
| 采样 | `.tmp/rep-fix/sample-gate-78313.txt` | `.tmp/rep-fix/sample-nogate-14423.txt` |

**关键结论**：

- 带 gate 与不带 gate **都越过了**旧的 `0x4745DA` rep 崩溃点（没有 exit 3 / 没有新 fault block），然后都停在同一个
  `lift_cc_4942C0 +332`；无 gate 的生成物里 `g_4745A0_s` 在 rep call（no-gate `.ll:1623169`）前已存 9 槽
  `[0,4,8,12,16,20,24,28,32]`。⇒ **rep 的寄存器往返修复生效**；带 gate / 不带 gate 在这里不是差别。
- 新现场是 **D-ABI 根块的自我回边缺 phi**：`g_4942C0_s`（根块 `bb_4942C0`，生成物 `:2140691` 起，
  自环分支 `:2140724`）在 `emitProtoPhi()` 调用点因 `block.ea != comp_.root` 被跳过（现源码 `emitBlock` `:9754–9755` 的
  `if (dabi_closure_ && block.ea != comp_.root)`）；根块被合成 entry `entry_pdabi` 和自环同时指向，
  却用 entry 的 `%t0`（eax）反复加载同一地址、不自增 ⇒ 字符串扫描死循环。`.tmp/v13-full/split1`
  的旧 `.ll` 里 `@g_4942C0_s` 同样没有 phi（旧产物 `:75253956` 起同样是根块自环），所以这是**先前被
  `0x4745DA` 崩溃遮住的独立缺陷**，不是本次修法引入。
- 因此本次没有“ON 两次都绿”；按失败分支如实停下报告，不改根集 / 开关 / 语义。

## 没做

- 没有修新发的 D-ABI 根块自环缺 phi（`g_4942C0_s`）——它是独立缺陷，超出本单（rep 寄存器往返）范围；
  需要改 `emitProtoPhi`/根块 emitter 的 SSA 设计并另验证。
- 没有做墙钟 A/B（按要求另派）。
- 没有为了绿改根集、闭包开关或任何 guest 语义。
- 没有新增 `tools/mutate-check.mjs` 条目（按要求）。
- 没有跑全量 CTest（只跑改动面具名 5 条 + `lift-ud-gate` 源码守卫）。
- 没有加独立的 `.ll` 形状测试文件：守卫是发射器内的生成期 `fail()`，夹具与全闭包生成都会触发它。
- 没有改 `data/**`、`docs/**`、`corpus/**`、`out-user/**`；没有动需求树。

## 风险与后续

1. **下一步 blocker（P0）**：修 D-ABI 根块自环/回边的 phi（`0x4942C0` 只是第一个被撞到的点）。
   建议把根块也纳入 `emitProtoPhi`（或让 synthetic entry block 与真实根块分开），incoming 至少包含
   `entry_pdabi` 的 `%g_<F>_in` 入口值和自环/回边前驱的 `exit_cache_` 值，并按 EA 顺序处理延迟 token；
   加一条生成期形状守卫：**D 体有回边的根块必须发 phi（或等价的值合并）**。旧 `.ll` 已经复现该形状，
   说明这是之前未触达的缺口，不是本次回归。
2. **U→D gate 去留建议**：本单证据说明 gate 不是 rep 崩溃的修复；带 gate / 不带 gate 都能越过
   `0x4745DA` 到达同一个独立挂死点。gate 可保留作为“U in-frame 调用不覆盖 caller 的独立不变量”，
   但不应再被当作 rep 修复的替代；去留可另开裁决（不要在本单里为了绿动用它）。
3. **其它 helper 边界的遗留审计**：
   - `emitProtoStop` 的 `@lift_proto_fault_commit` / `@lift_proto_stop` 在 9 槽写回**之前**调用；
     它不属于“store 子集/reload 全量”，但若 fault 现场依赖 canonical 完整，应按同一不变量再审计
     （本轮未改，避免动 fault 现场语义）。
   - 将来若新增 D 体 `syncBeforeHostCall` 之外的 helper 调用，要保证 helper 前 canonical 完整
     （或只 reload 存过的槽），并沿用本守卫的 store⊇reload 判据。
4. **性能**：DABI 每个 helper 屏障从“dirty 子集”变成“9 槽全量 store”；与 `emitProtoCallShell` /
   `emitProtoHandoff` 的现有口径一致，未做墙钟 A/B，性能结论另派。将来可只针对 helper 读写集合
   收窄，但必须有可验证的契约，不能退回“存 6 读 9”。
5. **守卫边界**：`verifyProtoRepStoresCoverReload` 是发射文本形状判据（按 `%st` GEP 与
   `store/load i32` 格式解析）；格式变化会走“解析不到指针 / reload 为空 ⇒ fail”的响亮失败，
   不会静默放行；若未来改 IR 写法（如直接 `store i32 ..., ptr %st` 偏移），需要同步更新解析器。
