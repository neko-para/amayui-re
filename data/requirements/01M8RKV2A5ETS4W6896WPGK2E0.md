# AOT · S7 传染解除：删 ∀callee structured 闭包（模型 +10,387 宿主 call / 派发出口 −60.7%）

- id: REQ-01M8RKV2A5ETS4W6896WPGK2E0
- type: req
- status: done
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/s7_contagion.cpp#lift-s7-contagion
- tags: [emulator-lift, aot, perf, codegen, s7]

## 一句话

删掉 S7 结构翻译里的 **`∀callee structured` 传递闭包条款**（保留发射器按站点的 `structuredRoot(owner)` 判定），
让「自身能过判据」的单元不再因调用图传染而降级。`--no-contagion-relax` 逐字回退。

## 读数（2026-12-01 · `663ac67` · mac arm64 · 静态站点）

- 回派发器出口 **22,207** = ret 4,762 + call 16,049 + jmp 1,396（`repo:docs/03-emulator/aot-gpr-ssa-evaluation.md` §7）。
- **66.2%（14,697）来自「自身能过 S7 判据、只因传染降级」的单元**；2,184 个传染单元里 65% 的传染源自己也是被传染的，最长链 **8 层**。
- 单个 `004BEDC0`（对象头 → vtable → `call eax`，C++ 虚调用基建）毒化 **240** 个单元；热泵 `004BBAB0` 经 `004B60C0` 被传染。
- `[模型]` 只解除传染 ⇒ **+10,387 宿主 `call`**（call 16,049 → ~5,662、ret 4,762 → ~1,818、jmp → ~1,257），
  structured 单元 7,349 → ~9,533 ⇒ 22,207 → ~8,737。

## 裁决依据（`s7-poison/design.md`，`RELAX-SAFE`）

- 条款在防的是**成本**（宿主 call 快速通道会不会走空），**不是正确性**：
  D53 的"caller 宿主帧"前提已被 D3（`lift_dyn` 改普通 call）撤掉；callee 的 `ret_cleanup` 从来不是该条款的输入。
- 上抛链 6 条不变量里 5 条有守卫；**唯一没守卫的是 I6「宿主 call 深度」** ⇒ 那是落地前置（见任务 2）。
- 反例构造不出来：静态 esp 模型不流入任何值；派发出口就是放宽前形状；`emitRet` 的 IR 两种单元逐字相同。
- ⛔ 父级原提的「callee `ret imm16` 唯一可定」**方向反了不要做**（会丢掉 no-ret 刚解禁的那一类，且本语料 multi ret-imm = 0 实例）。

## 任务

1. `lift_struct.cpp` ③ 的 fixpoint 里去掉传染 erase（开关 `--s7-contagion-relax`，**CLI 缺省 ON**；API 缺省 `false`）。
2. **I6 守卫**：给「`lift_cc_*` 宿主 call 嵌套」加运行期深度计数 + 可配置上限；超限 **loud**（点名 depth/EA/上限，明确停机原因），⛔ 不许静默也不许崩栈。
3. 守卫：CTest `lift-s7-contagion`（4 单元合成夹具：F 有 guest ret、`call H`(self-ok) + `call G`(self-不过)；`on` 半边改动前红）；
   真闭包 witness 断言「structured 单元确实对非 structured 目标发宿主 `call`」；`mutate-check` 一条点名机制。

## 判据 / 守卫

- `--no-contagion-relax` 时 8 份 `.ll` 与冻结基线逐字节相同。
- 语义指纹：`exit` / `frames` / `stop @ eip` / arena 三元组 / `table misses` 逐位同 + slow-frame ④ `insns` ≤0.01%。
- `iter` 窗口 A/B：同插件 sha、同窗口、OFF/ON 背靠背 ≥3 对给配对差；⛔ 不跨构建比绝对 `iter`、⛔ 不线性外推、⛔ 不用墙钟当通过条件。
- ctest `-R 's7|aot|ir-gen|contagion'` 全绿。

## 未做 / 不在本单

- self 判据（间接 call / 动态返回）不放宽 —— 那是另一条（R-TAIL-EPI 形态另开单，且要单独开关与运行期读数）。
- 不做 per-EA 特判。
- 动态每 EA 派发次数仍不可得（`window-dispatch-top` 未接主程序）⇒ 收益只能用 `iter` 配对差表达。

## 收口（2026-12-01 实测 + 独立复审 CONDITIONAL PASS）

- `--no-contagion-relax` ⇒ 8 份 `.ll` 与放宽前逐字节相同（`same=8 diff=0`）。
- `structurable 7,349→9,533` · `contagion 2,184→0` · 收口数为**实测**：`回派发器 22,207→7,672`（ret 1,818 / call 5,216 / jmp 638）、
  宿主 call `4,017→14,850`（+10,833）；`__text 14,251,284→14,782,572`（+3.73%）、指令 +3.72%。
- 指纹：REIGN 六项 3/3 逐位同（④ `insns` 极差 0.00011%）；FELLOW 五项 3/3、6 窗 `insns` 极差 0.0016%。
- `iter`：`move −36.11%` / `place −35.26%`（3/3 同向）；**墙钟该时段不可判定**（load 3.47–6.73、符号不稳），如实记录。
- 守卫：CTest `lift-s7-contagion`（4 单元 + witness `W(on)=81 > W(off)=0`）；`mutate-check --match s7-contagion` 红并点名。
- **I6 宿主栈深**：`LIFT_AOT_HOST_DEPTH_GUARD` **缺省 OFF**（探针 ON 档 `__text` +21.09% ⇒ 不进默认档）；
  它的 CTest 只在 guard ON 档注册。实现者实测最大深度 **1,984 B** vs 缺省上限 1 MiB（528×）。
- **未验**：win32 `/W4 /WX`（本机 macOS）；I6 深度读数的第二人复算；`19` 个 structured→¬structured 的 jmp 尾巴实例
  （设计原断言 0，实测 19 ⇒ witness 改成 `ON > OFF`）。
