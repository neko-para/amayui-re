# BUG · no-ret 缺省 ON 后 host fault（PC/LR 落在数据段；疑似 host-call 帧泄漏）

- id: REQ-01M8R3ETJ451FNDEFPGP4VB2M6
- type: bug
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- repro: .tmp/aot-412290/crash-bug-body.md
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
