# AOT · 内部 br 的 %st 回填按 live_in 过滤（块级回填的可证子集）

- id: REQ-01M8QZ0XZ80SGYA67JYF11YNVM
- type: req
- status: dropped
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- dropped_reason: 保守 entry-kill 实测 %st store −0.7%（2,117/296,036），低于 Gate 10%；全局 live_in 预计 ~2% 但需全局数据流、算错=静默丢 store，风险不划算。保守子集实现留在 .tmp/aot-412290/impl-gpr-live/failed.patch；不做。
- tags: [emulator-lift, aot, perf, codegen]

## 一句话

用户怀疑“块级 lift 为了能跳进函数中间，强制每个块反复 save/restore `%st`”。**场景存在**：`emitBlock` 每个 `bb_` 开头 `invalidateRegs()`，`flushRegs()` 在每个内部 `br`/`jcc`/`ret`/宿主调用前把**所有 dirty** 槽写回 `%st`；4122E0 的 IR `%st` 631 store/721 load → native 503/665，跨控制转移的 reload 保活 396 条。但单位是 **component** 不是 block；`switch` case 的 35,222 个里有 24,237 个是 **call resume EA**（callee 没 structured），不是每块一个 case。真正能安全省的是**内部 `br` 出口按目标 `live_in` 过滤**：只写目标块真的会读的寄存器；这不是“跨块保缓存”（那对 store 只是搬家，jcc 两臂还会变多）。

## 证据（2026-12-01，HEAD 820bb04 + no-ret 提交前，mac，静态 IR/native）

- 详见 `.tmp/aot-412290/block-save-restore.md` 与 `.tmp/aot-412290/reg-cache-analysis.md`。
- store 按出口：内部 br→非 case **60,769（33.2%）**；br→case 4,386（2.4%，契约）；`ret i32 <常量>` 59,374（32.4%）；`ret i32 %t` 32,062（17.5%）；宿主调用前 26,470（14.5%）。
- “目标非 case + 单前驱”的边 61,076 条，带 57,754 store + 29,730 load；LLVM 已替我们省掉约 1/3 的 `%st` 访问（4122E0：IR 721/626 → native 665/503）。
- 方案 B（内部 br 按 `live_in` 过滤 flush；宿主调用当屏障）= **25,425 store（13.9%）**；`ret i32 <常量>` 出口按目标活性再省 12,861（28%，需先裁决“trampoline 不观察 GPR”）。合计约 **2% 静态**，与 `aot-alloca-evaluation.md` 的 Cut A（`__text` −0.84% / 墙钟 −1.48%）同量级。
- `%st` = `cpu_.r[0]` 别名（`lift_abi.h:39-46` / `aot_run.cpp:1143`）；`loadReg` 是块内 lazy（`lift_gen_emit.cpp:1223-1231`）；`flushRegs` 只写 `reg_dirty_`（`:1239-1246`）；EFLAGS 已有 `computeFlagsLiveness`（`:717-832`）+ 位级 `materialize`（`:1548-1573`），块尾只物化 `need_out`。EFLAGS 的剩余是物化计算链，不是 store 数量（0.46%）。
- “caller-saved 所以不用回填”只在**内部 br** 成立；guest 寄存器真源是 `%st` 内存，`ret i32 <EA>`/宿主调用/entry 块的回填是契约。

## 判据（实现）

- 位置：`apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 `flushRegs`/`emitEdge`/`emitJcc`/`emitRet`，以及新增的 GPR `live_in` 分析（与 `computeFlagsLiveness` 同形，但 8 个 GPR）。
- 规则：只在**目标块不是 switch case 的内部 `br`**（单前驱或多前驱都先做保守版）上，`flushRegs(mask)` 只写目标 `live_in` 的槽；`jcc` 取两个后继 `live_in` 的并集；宿主调用前 / `ret i32` / entry 块仍写全部 dirty（先不改契约）。
- `live_in` 必须**保守**：把任何“可能读”都算 use（含 8/16 位 partial、隐式 esp/ebp、push/pop/call/ret、字符串/串操作、cpuid、shld/shrd 等）；不能确定 ⇒ 算 live。
- 开关：`LIFT_AOT_GPR_LIVE_FLUSH` 或 `lift-gen --gpr-live-flush`，缺省 **OFF**；OFF 时 8 份 `.ll` 与现状逐字节相同。
- ⛔ 不做“跨块保缓存”（方案 A 的 store 半边）与 `ret i32 <常量>` 的 target liveness（先不做，需另裁“trampoline 不观察 GPR”）。
- ⛔ 不动 `%st`/`%mem` 的 `noalias`：`%st` 是 `%cpu` 的子对象，`%st` 与 `%cpu` 不是 noalias；只给 `%mem` 加 `noalias` 也可能被 `%cpu` 可达的 shim 破坏。别名实验（单函数 35→15）只是方向，未证。

## 守卫

- 新 CTest `lift-gpr-live-flush`（顶层，pure 档）：合成/夹具块图，断言：
  1. OFF 时目标块出口的 `%st` store 数 = 现状；
  2. ON 时“目标 live_in 不含的寄存器”不再 store、`live_in` 含的仍 store；
  3. 与 `Machine` 的执行指纹逐位相同（或现有 AOT 语义用例仍绿）。
- `tools/mutate-check.mjs` 一条：把 live_in 过滤写成“全部不写”（或把 use 集合清空）⇒ CTest 红；`--match` 实测。
- IR/静态 Gate：全量生成 ON vs OFF 的 `%st` store **−≥10%**；`llvm-size __text` **−≥1.0%**；`ctest -R 'aot|lift-ir-gen|lift-ops-diff'` + 五项指纹逐位同。
- 若 Gate 不到，保留 OFF + `done_reason` 写“正确但本机 <1% 读数，不做默认”。

## 收口 / 未做

- 本单只做内部 br 的 live_in 过滤；跨块保缓存、ret 出口 liveness、`noalias`、薄 wrapper 均另单/不做。
- 不指望它是 4× 的杠杆：按现有静态/实测，它值 ~1–2%；4× 的大头仍是 boundary 派发（34%）与每指令 lift 体（57%）。
