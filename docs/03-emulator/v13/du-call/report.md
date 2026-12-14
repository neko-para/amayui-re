# D→U 直接调用改真调用（A′）· 实施报告

> 提交 `8b1723a3`（`feat(lift): D->U static calls in D-ABI closure call @lift_call_guest instead of handoff`）。
> 工作树收尾：`git status --short` 为空；未改 `data/**` / `docs/**` / `corpus/**` / `out-user/**`。
> 开工时 `out/` = OFF / `SPLIT=8`；收工前已跑 `iterate.sh --restore-off`（OUT 已回 OFF 档），ON 跑完后另做了 OFF 回归。

## 改动（文件:符号）

- `apps/emulator-lift/src/aot/lift_abi.h`
  - `lift::proto::lift_call_guest` 声明（紧跟 `GuestOut` 布局断言之后；`extern "C"`，IR 符号 `lift_call_guest`）。
- `apps/emulator-lift/src/aot/lift_abi.cpp`
  - `lift_call_guest(void* host, void* mem, lift::LiftFn fn, uint32_t target, uint32_t ret_ea) -> GuestOut`
    实现（与 `lift_proto_step` 同块）。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp`
  - 类内声明 `FnEmit::emitProtoCallGuest`。
  - S5/B 分支（`emitProtoCall`，静态 guest call、非 D root）：闭包档 `dabi_closure_` 改走
    `emitProtoCallGuest(in, target)`；单根模式保持 `emitProtoHandoff(i32c(target))`（SSA 重载，同一份实现）。
  - `preds_` 清理按 `local_resume` 条件化：仅非本地（跨分量 / 钩子 / 内建根）沿用旧清理；本地成功臂是真实 `br`，保留 `preds_`。
  - 新实现 `FnEmit::emitProtoCallGuest`：`syncBeforeHostCall()` → `call %GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea)` → status 0 9 槽落回 + `bb_<ret>`（或非本地 `emitProtoHandoff(ret)`）；非 0 原样装 `%g_<root>_out` 上抛。
  - `FnEmit::emitProtoCallGuestSync`：在 `%GuestOut = type …` **之后** 发 `declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)`。
- `apps/emulator-lift/tests/proto_dabi.cpp`
  - `DuCallProbe` 假 `LiftFn` + G2 四组 case（normal / non-ret / kLiftHalt / kSehDispatchEa）。
- `tools/test/du-call.test.mjs`（新 G1，纯源码形状测试）。

## helper 契约摘要

`@lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 ret_ea) -> %GuestOut`

- 入向：canonical → cpu **36 B**（`r[8] + eflags`）；**不拷 eip**（D 体入口 canonical.eip 是陈旧的，OFF 的 in-frame U 调用也不改 eip）。
- 调用：`fn(&cpu, mem, target)`，`fn` 是生成期静态解析的 `@lift_cc_<owner>`；**不查 `liftDynLookup`**，无 miss 分支，无计数污染。
- 出向：cpu → canonical **40 B**（含 callee 最终 eip）；返回 `{status, next, 9 槽}`（复用 `%GuestOut`，无新 IR 类型）。
- 返回值闭集合只有 `{0x00000000, 0x40000000}`：
  - `next == ret_ea` ⇒ `status=0, next=ret_ea`；
  - 其余一切 `next`（含 `kLiftHalt=0xFFFFFFFE`、`kSehDispatchEa=0x7FFEF010`、任意 EA）⇒ `status=kProtoHandoff, next=next`。
- **不返回 status 3**（D wrapper 无 status-3 臂，会落 `pd_halt` 吞 SEH）；**不检查 `cpu.running`**（OFF 的 `emitCallReturnCheck` 不查，停机/SEH 由 D wrapper + trampoline 收口）。
- 不改 U 体 ABI / D→D / shim 薄壳 / U→D gate / `X86` 与 canonical 布局。

### owner / 非 root entry 核对（设计里的失败分支）

- `owner = ownerOf(target)`（`owner_ = entry_owner`：入口 EA → 分量根）；`@lift_cc_<owner>` 由 `genFunctionName(owner)` 得到。
- **U 分量**：`@lift_cc_<owner>` 是 U 体 `define i32 … (ptr %cpu, ptr %mem, i32 %ea)`，入口按 `%ea` `switch` 覆盖全部 entries ⇒ 非 root entry 有 case，不落 trap。
- **D 分量非 root entry**：闭包里每个 D 分量都有 `has_old_body_ = dabi_ && dabi_closure_`，wrapper 的 `pd_old` 调 `@lift_old_<owner>`（U 体）⇒ 单 entry D 分量也正确，不落 trap。
- **D root**：在更早的 `d2d` 分支（`ir_target_.proto_dabi_eas.count(target) != 0`）；`emitProtoCallGuest` 另有生成期 `fail()` 兜底（目标若是特化 D root）。
- **单根模式**：`!dabi_closure_` 保持 HANDOFF（已在代码注释与报告写明）。
- **本地判据**：`comp_.blocks.count(ret) != 0 && !mustDispatchAt(ret) && structure_.intrinsic_roots.count(ret) == 0`；否则成功臂仍 `emitProtoHandoff(ret)`（跨分量 / 钩子 / 内建根）。

## G1/G2 与红的原文

### G1（`tools/test/du-call.test.mjs`，源码形状）

守：S5/B 闭包档走 `emitProtoCallGuest(in, target)` 且不再出现 `emitProtoHandoff(target)`；单根 HANDOFF 保留；`syncBeforeHostCall()` 在 `@lift_call_guest` 之前；status 0 判定；成功臂 9 槽全部 `extractvalue %GuestOut` → `reg_cache_`；`snapshotExit` + `edge_src_label_`；非 0 原样装 `%g_<root>_out`；禁止写 canonical eip；`declare` 在 `%GuestOut` 类型之后。

实测红（临时改工作树，跑完已原样恢复）：

1. **改回 handoff**（把 `emitProtoCallGuest(in, target)` 换成 `emitProtoHandoff(target)`）：exit **1**
```
✖ S5/B：闭包档走 emitProtoCallGuest，不再 emitProtoHandoff(target)；单根保留 HANDOFF (1.081208ms)
ℹ tests 3  pass 2  fail 1
AssertionError [ERR_ASSERTION]: The input did not match the regular expression /emitProtoCallGuest\(\s*in\s*,\s*target\s*\)/.
```
2. **删 9 槽落回**（删成功臂 `reg_cache_[s] = v; reg_dirty_[s] = false;`）：exit **1**
```
✖ emitProtoCallGuest：syncBeforeHostCall → 真调用 → status 0 / 9 槽 / 非 0 原样上抛
ℹ tests 3  pass 2  fail 1
AssertionError [ERR_ASSERTION]: 成功臂必须 9 槽全部从 %GuestOut 落回 SSA（⛔ 漏槽 / ⛔ 从 canonical load）
```

### G2（`tests/proto_dabi.cpp`，helper 单测；CTest `proto-dabi`）

case：`du-call/normal`（`next==ret_ea` ⇒ 0）、`du-call/non-ret-handoff`（⇒ HANDOFF+原 next）、
`du-call/halt-handoff`（`kLiftHalt` 原样上抛）、`du-call/seh-handoff`（`kSehDispatchEa` 原样上抛）。
fake `LiftFn` 断言：入向 8 GPR + EFLAGS 来自 canonical、`cpu.eip` 保持调用前值（36 B in）；出向 canonical 40 B == cpu（含 eip）；返回 9 槽。

实测红（临时把入向 `offsetof(GuestRegs, eip)` 改成 `sizeof(GuestRegs)` = 40 B；跑完已恢复并重跑绿）：
```
FAIL [du-call/normal] .../tests/proto_dabi.cpp:392: CHECK failed: DuCallProbe::saw_eip
FAIL [du-call/non-ret-handoff] ...:392: CHECK failed: DuCallProbe::saw_eip
FAIL [du-call/halt-handoff] ...:392: CHECK failed: DuCallProbe::saw_eip
FAIL [du-call/seh-handoff] ...:392: CHECK failed: DuCallProbe::saw_eip
lift-proto-dabi: 217 checks, 4 failures
0% tests passed, 1 tests failed out of 1   (ctest exit 8)
```
恢复后：`proto-dabi` Passed（217 checks, 0 failures）。

## 具名回归（只跑改动面）

- 构建：`cmake --build out --target emulator-lift-gen lift-proto-rep-lifted`（OFF）；另单独构建 `lift-proto-dabi`（G2 修改）。
- CTest：
  - `ctest --test-dir out --output-on-failure -R '^(proto-rep-lifted|proto-dabi|seh-boundary|sync-call|lift-shim-outcome)$'`
  - 结果：5/5 Passed。
- Node：
  - `node --test tools/test/lift-ud-gate.test.mjs tools/test/root-proto-phi.test.mjs tools/test/du-call.test.mjs`
  - 结果：8 tests / 8 pass。
- 未跑全量 `ctest` / `pnpm test` / `pnpm verify` / `pnpm test:mutation`（按任务只跑指定面；未加 mutation 条目）。

## ON 全闭包 stats 改前/改后

命令（ON 全闭包一次，`--stats` 为抄 `proto-dabi:` 行）：

```
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt \
  --label du-full --split 1 --hard-timeout 3600 --stats
```

期望指纹全部满足：
`oracle=green`、`stop_ea=00498AE4`、`frames=240`、arena `108595152 / 108595152 / 21`、`heap_blocks=6665`、`table misses=0`、`dabi: specialized=2635 skipped=741 of 3376`、`ir_d_bodies=2635`、`ir_thunks=2635`、`ir_seam=1`、`shape=single-O2-lto-abi`。

| 读数（同一根集/配置；ON split=1） | 改前 `.tmp/v13-onmac/dabi-on-result.txt` | 改后 `.tmp/v13-onmac/du-full-result.txt` | 变化 |
|---|---:|---:|---:|
| `table lookups` | 3,899,901 | **3,400,948** | **−498,953（−12.79%）** |
| `table entries / hits / misses` | 35345 / 3899901 / 0 | 35345 / 3400948 / 0 | hits 同上，misses 仍 0 |
| `proto-dabi: dispatches` | 2,209,466 | 2,239,415 | +29,949 |
| `proto-dabi: d2d-calls` | 141,698 | 170,609 | +28,911 |
| `proto-dabi: d2d-ok` | 112,599 | 149,760 | +37,161 |
| `proto-dabi: shim-shell` | 3,915 | 3,929 | +14 |
| `proto-dabi: shim-bytes` | 313,200 | 314,320 | +1,120 |

- `table lookups` 是本次改动的收益面：**3.90M → 3.40M**（≈−0.50M）。早先 A/B 记录里 ON 中位数为 3,889,225（OFF 2,225,099.5），与这里同量级。
- `dispatches` / `d2d-calls` 未下降（略升）；没有据此声称墙钟收益（墙钟 A/B 另派，本轮未做）。
- 生成物（当时 ON `.ll`）：`call %GuestOut @lift_call_guest` **1,213 处**，对应 `pd_du_ok_` 分支/块/phi incoming；`declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)` 1 处且在 `%GuestOut = type` 之后。
- `run_seconds=6` / `build_seconds=159`（单次读数，不作判据）。

## 应改写的裁决

**`docs/03-emulator/aot-function-abi-design.md:3782-3787`（§13.9）现行条目**

> ★ **裁决（2026-12-14）：选 (a) 的强形式 (c) —— 不引入 `@lift_call_guest` 这个新兜底原语**：
> · 被调者是 **D-ABI** ⇒ **真调用**（`@g_<EA>` thunk / `@g_C_s` 直调，视站点而定）；
> · 被调者**不是** D-ABI ⇒ **HANDOFF `{0x4000_0000, target}`**（trampoline 继续，本帧明确放弃）；
> · 回调入口不是 D-ABI ⇒ **响亮停并点名 EA**（§13.3.4）。

**应改成**（父级落 docs）：

> ★ **裁决（2026-12-14，2026-12-14 实施修订）：引入静态 D→U 直接调用原语 `@lift_call_guest`**：
> · 被调者是 **D-ABI root** ⇒ 真调用（现有 D→D / `@g_<EA>` thunk / `@g_C_s` 直调路径不变）；
> · D 体的**静态直接 guest call**、目标不是特化 D root（涵盖 U 分量 root / 非 root entry、D 分量非 root entry、被 skip 的 D root）⇒ 闭包档走
>   `@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea) -> %GuestOut`：
>   canonical→cpu **36 B（不拷 eip）** → 调 `fn` → cpu→canonical **40 B**；
>   `next == ret_ea` ⇒ `{0, ret_ea}`（与 OFF 的 `emitCallReturnCheck` 同一条“回到返回到 ret 才算返回”判据），
>   其余一切 next（含 `kLiftHalt` / `kSehDispatchEa`）⇒ `{kProtoHandoff, next}` 交给现有 D wrapper/trampoline 收口；
>   **不返回 status 3**、**不查派发表**、**不检查 running**；
> · 单根模式（非闭包）保持 HANDOFF；间接 / 动态目标仍走 HANDOFF；回调入口不是 D-ABI 仍响亮停并点名 EA（§13.3.4）。
> 理由：§13.1 要消灭的是“用哨兵猜状态”的形状；对 U callee，OFF 的 U 体返回本来就是 `next == resume` 这条判据，且无 status 通道。
> 这不是把哨兵猜状态重新引入：helper 返回的 status 仍是显式通道，HANDOFF 只用于“本帧交出”的其余 next。

附带：同文档 §13.3.3（`:3642-3650`）的 `@lift_call_guest(host, mem, target, %ret_ea) -> %GuestRet` 草案应同步改为
`@lift_call_guest(host, mem, fn, target, ret_ea) -> %GuestOut`（5 参、`fn` 由生成期静态解析、返回 80 B `%GuestOut`），
否则与落地形状冲突。（本轮未改 `docs/**`。）

## 没做

- 未改 `data/**` / `docs/**` / `corpus/**` / `out-user/**`（§13.9 的改写只写在上面，等父级落盘）。
- 未加 mutation 条目（按 §5.3 / §10 与任务书默认；只实测了 G1/G2 会红）。
- 未做墙钟 A/B（另派）。
- 未加 `du_calls` 计数器（设计里可选项，读数面已由 `table lookups` 与 IR 计数证明）。
- 未把单根模式 / 间接目标的 HANDOFF 改成真调用（按设计边界）。
- 未造合成 PE 的端到端 IR fixture（设计 G3 可选项不作本轮）。
- 未跑全量回归（按任务只跑指定面）。

## 风险

1. **G1 是源码形状判据**（按标识符/字面量），换写法可绕过；它不是运行期证明。G2 只覆盖 helper 契约，不覆盖生成物站点；端到端证据 = ON 全闭包 boot-240 指纹（已绿）。
2. **helper 的 36+40 B 未计入既有 `host-bytes` 统计**（设计明确不用 `protoSyncIn/Out` 的 40 B 口径）；统计面低估这次宿主边界流量，但 `table lookups`/IR 计数是本次收益面。
3. **`local_resume` 沿用设计给的 d2d 判据**（不含 `structure_.enabled`）；`--no-s7` + proto-dabi 闭包组合未测。d2d 既有本地判据同样忽略该开关。
4. `dispatches` / `d2d-calls` 读数略升（非收益面下降），但语义指纹（oracle、stop_ea、frames、arena、misses、specialized）逐项一致；不据此推断性能。
5. 目标 owner 解析依赖既有的 `entry_owner` / `owner_` 映射与闭包档 `has_old_body_ = dabi_ && dabi_closure_`；若未来改 `owner_` 来源或关闭旧体发射，需同步改 `emitProtoCallGuest` 的前置检查（目前有生成期 `fail()` 兜底 owner==0 / 目标为特化 D root）。
6. ON 全闭包按任务书只跑了 **split=1**；split>1 时新增的 `ptr @lift_cc_<owner>` 跨份引用依赖现有 `@lift_cc_` 子串扫描自动补 `declare i32 @lift_cc_<owner>(ptr, ptr, i32)`，该跨份路径本轮未实测（OFF 回归与 ON split=1 均绿）。
