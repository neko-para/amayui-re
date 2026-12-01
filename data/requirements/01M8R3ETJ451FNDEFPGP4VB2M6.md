# BUG · no-ret 缺省 ON 后 host fault（PC/LR 落在数据段；疑似 host-call 帧泄漏）

- id: REQ-01M8R3ETJ451FNDEFPGP4VB2M6
- type: bug
- status: dropped
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- repro: apps/emulator-lift/src/runtime/memory.cpp#captureHostFaultCtx
- dropped_reason: 与 REQ-01M7SAHRTGZ760B35CQXASXT0R 重复：崩溃是 GuestToken 令牌外 GuestHeap::alloc 与音频 feeder 并发写坏 free_offsets_；no-ret 已独立排除，证据并入该单。
- tags: [emulator-lift, aot, crash, s7]

## 现象

用户 mac 实测（`out-user`，2026-12-01 13:59 构建，含 no-ret 缺省 ON）出现 **host fault**：
`SIGSEGV @ host 0x6925A`（不在 guest 空间）。emulator 自己的 fault handler 打出：

```
why        : SIGSEGV @ host 0x6925A（不在 guest 空间）
host addr  : 0x6925A
guest range: 0x300000000-0x400000000（本次异常地址不在其中）
last guest : READ 0x10374068  size=8
host pc    : 0x0000000100E9DA54
host lr    : 0x0000000100E9D940
host sp/fp : 0x000000016EFD1850 / 0x000000016EFD18F0
host x0..x7: 0 0x101CCA40D 0 0x16EFD1A70 0xA375962B0 0 0xFFFFFFFFBFC007FF 0xFFFFF0003FFFF800
host bt    : 0x101042fcc 0x1010420ac 0x188921764 0x100e9d940 0x100f5ab60 0x100f63704
             0x100e5fe78 0x100e50108 0x100e51944 0x100e33978 0x18854dd54
```

## 初步归因（<待核>）

- `out-user`/`out` 的 `lift_cc_4122E0` 反汇编里有 **29 个 `bl _lift_cc_*` 宿主 call**（`408130`、`407EA0`、
  `4B51E0`、`4080B0`、`BBA90`、`4034F0`、`4E8A6E`、`4051E0` …）⇒ 该二进制是 no-ret 缺省 ON 的形态。
- 崩溃 PC/LR 在 map 里落在 `literal`/数据段，`host bt` 的前两帧落在 `g_slots` 数据段 ⇒ **不是普通代码段
  取指**，更像**宿主返回地址/栈被写坏后跳到数据**。
- no-ret 放宽只检查“单元没有 guest `ret`”，没有区分该单元**能否被宿主 `call`**。若一个 no-ret 单元
  被结构化 caller 宿主 `call`，而它随后用 `ret i32 <EA>` 派发出去，caller 的宿主帧不会被
  `emitCallReturnCheck` 收回；后续 resume 以新宿主帧进入，旧帧留在宿主栈上 ⇒ 帧泄漏 / 返回地址错配。
  s7-status 的“无 guest ret ⇒ 判定不承担正确性”没有覆盖这条 **host-call 帧**。
- 另一个候选：no-ret 把某些 **jump shell**（无 `ret`、esp 不平衡）标成 structured，跨 component `jmp`
  变成 host tail call，guest 栈上的值不是返回地址。
- 需要区分：崩溃是否由 no-ret ON 引入，还是旧路径本来就有。判据 = 同一场景用 OFF 二进制
  （`.tmp/aot-412290/ab-noret/emulator-lift-aot-off` 或 `--noret-relax` 关闭的新构建）是否消失。

## 止血

`fix(aot): no-ret 缺省回退 OFF（host fault 归因中）`：`lift-gen` 的 `Options::noret_relax = false`；
ON 仍可用 `--noret-relax`。用户重建 `out-user` 后不会再默认带这条路径。
## 待核

1. 崩溃时的 **scenario / save / 操作**（用户提供；当前报告没有）。
2. 精确二进制与 commit（`out-user` 13:59 是主要候选；用 `.map`/sha 对齐）。
3. 复现：同一场景 OFF vs ON；若 OFF 不崩、ON 崩 ⇒ 确认 no-ret 回归。
4. 修复方向：引入 **host_callable**（或类似）判据 —— no-ret 单元可以 `structured` 用于自己的调用点，
   但只有“所有出口都是 tail call / 不派发出去”的单元才允许被宿主 `call`；否则调用点保持 `ret i32`。
   或以 per-site 返回检查/帧恢复替代 all-or-nothing。

## 2026-12-01 14:xx · no-ret 排除（`noret-safety`，独立复核）

- **【事实】** 宿主 `call` 之后**永远**紧跟 `icmp eq` + `br`：非 resume ⇒ `s7_esc: ret i32 %r`，
  resume ⇒ `br bb_<resume>`；ON 生成物 5,312 个 “调用 lifted 函数”站点 **0 个缺 `icmp`**（4,017 个
  `@lift_cc_*`）。⇒ caller 宿主帧**会被**收回，之前的“帧泄漏”假设不成立。
- **【事实】** `out-user/aot/lift_aot.part00.ll` 与 `gen-on` 的 part00 **sha256 相同**（`39eb4374…`）
  ⇒ 13:59 的 out-user 编的确实是 no-ret ON 的 IR；`4122E0` 的 29 个宿主 call 里 7 个目标无 guest-ret
  （`444350`/`441E10`/`447810`/`4034F0`/`418E30`/`5C3360`/`5C3366`），链 `4122E0:164312 → 444350 → ret i32 0x445CEF`
  的**帧账是平的**，与 OFF 逐位相同，只多派发。
- **【推断】** 崩溃 PC/LR 先减 ASLR slide：用“返回地址前一条必须是 `bl`”拟合，`0..32 MB / 16 KB`
  唯一拟合 **`0xE28000`**（7/9；bt[0..1] = `captureHostFaultCtx ← segvHandler`）。减掉后：
  - `pc 0x100075A54 = lift::GuestHeap::alloc+0x150`，`ldr x12,[x12]`，`x12=0x6925A`；
  - 栈：`GuestHeap::alloc ← dshow::Graph::continueChain+0xCEC ← std::function<…invokeGuest…> ←
    GuestCallStack::resume ← AotHost::pumpSyntheticEas ← AotHost::run ← _main`；
  - 调用点 `0x100132B5C: bl GuestHeap::alloc` ⇒ `graph.cpp:738 read_buf_ = cpu_.heap->alloc(bytes,false)`。
- **⇒ 崩溃归因改为宿主 `GuestHeap::blocks_`（`std::map`）节点指针被写坏**，不是 no-ret；
  栈上**没有 `_lift_cc_*` 帧**；guest 写经 `%mem`，起点 `0x300000000`，写不到宿主容器。
  旁证：11-30 11:02 的 out-user（**no-ret 之前**）已报过 `host 0x0`。
## 下一步（堆损坏）
1. 等 `crash-symbolize` 独立确认 slide/PC；若一致，恢复 no-ret 缺省 ON（崩溃与它无关）。
2. 找 `blocks_` 的第一次越界写：`--assert-guest-token` + `blocks_` 一致性自检 / TSan / guard page；
   重点 `graph.cpp:738` 的 `read_buf_` 大小与 `GuestHeap` 的 alloc/free 配对。
3. 需要用户补：崩溃时的 **save / 操作**（dshow `continueChain` 暗示视频/播放链）；否则只能静态。
