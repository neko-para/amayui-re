# P0b 批次 1：退役的解释器夹具（2026-12-09）

> 本文件只记录 **P0b 批次 1 删除的解释器测试**及其历史证据，供 `data/requirements` 的锚点迁移使用。
> 不是当前守卫清单；当前守卫看 `ctest -N` 与各需求单的 `verify`。

## 删除的 15 个文件

| 文件 | target | 原 CTest | 处置 |
|---|---|---|---|
| `tests/dispatch.cpp` | `lift-dispatch` | `dispatch` | 解释器 BlockCache 语义；P0b 删除 |
| `tests/dispatch_tax.cpp` | `lift-dispatch-tax` | `dispatch-tax`（LIFT_STRESS） | 解释器派发成本；P0b 删除 |
| `tests/bench.cpp` | `lift-bench` | 无 | 解释器吞吐；P0b 删除 |
| `tests/insn_cost.cpp` | `lift-insn-cost` | `insn-cost` | 解释器块时钟；P0b 删除 |
| `tests/boot_trace.cpp` | `lift-boot-trace` | `boot-trace`（LIFT_STRESS） | 解释器启动 trace；P0b 删除 |
| `tests/profile_window.cpp` | `lift-profile-window` | `profile-window` | 解释器窗口 profile；P0b 删除 |
| `tests/shim_abi.cpp` | `lift-shim-abi` | `shim-abi` | 解释器 trampoline 清栈；P0b 删除 |
| `tests/conformance.cpp` | `lift-conformance` | `conformance` / `conformance-safe` / `conformance-rejects-hollow-case` | 解释器 `exec_*` 语义；P0b 删除 |
| `tests/conformance_cases.cpp` | `lift-conformance` | 同上 | 解释器 `exec_*` 用例；P0b 删除 |
| `tests/input_marker.cpp` | `lift-input-marker` | `input-marker` | 解释器输入脚本调度；P0b 删除 |
| `tests/input_anchor.cpp` | `lift-input-anchor` | `input-anchor` | 解释器输入锚；P0b 删除 |
| `tests/input_expect.cpp` | `lift-input-expect` | `input-expect` | 解释器输入 expect；P0b 删除 |
| `tests/input_unfinished.cpp` | `lift-input-unfinished` | `input-unfinished` | 解释器输入收尾；P0b 删除 |
| `tests/ops_diff.cpp` | `lift-ops-diff` | `lift-ops-diff` | 解释器 vs AOT 逐站点 oracle；P0b 删除 |
| `tests/x87_diff.cpp` | `lift-x87-diff` | `lift-x87-diff` | 解释器 x87 oracle；P0b 删除 |

## 需要新 repro 锚的缺陷

### 01M6JFZ7CCH5DVX510W92VVRHK

- 原标题：A4 的 trace 逐字节判据没有真的比对：boot-trace 只哈希寄存器 / 不跑 `--trace-shims`。
- 历史 repro：`tests/boot_trace.cpp#fnv(h, cpu.r, sizeof(cpu.r))`（随批次 1 删除）。
- 历史证据：`boot-trace` 的两份 `--trace-shims` 输出字节相等且非空（`run1=108914 / run2=108914`）。
- 当前：解释器退役，`--trace-shims` 的 Machine 路径不存在；修复点在 `Machine`/trace 写入路径，随解释器一并退役。
  没有等价 AOT 夹具。本缺陷不再作为活缺陷跟踪；若将来补 AOT trace 合同，另开单。

### 01M6KJWSAVXZ2MHS8E4JA5YBAN

- 原标题：SMC 把 shim 桩块一起丢掉 ⇒ `_memcpy` 调用在桩页上 decode error。
- 历史 repro：`tests/dispatch.cpp#smc-preserves-shim-blocks`（随批次 1 删除）。
- 历史证据：修前停在桩 EA `7FFE0000`、shim 调用 0；修后 `until-ea`、shim 返回值 `0xBEEF0001`。
- 当前：`BlockCache`/SMC 是解释器专属；AOT 的 SMC 面由 `lift_note_write` 与真实 run 覆盖，
  没有等价的“桩块保留”夹具。本缺陷随解释器退役关闭。

### 01M7T8MKYFNV1FR1SQAMXBANYT

- 原标题：win32 全量构建的三处 C 警告（`_CRT_SECURE_NO_WARNINGS` 等）。
- 历史 repro：`tests/insn_cost.cpp#_CRT_SECURE_NO_WARNINGS`（随批次 1 删除；另两处
  `tests/native_override.cpp` 已随 native override 退役、`tests/ddraw.cpp` 仍在）。
- 当前：`tests/ddraw.cpp` 的 `static_cast` 修复仍在；`insn_cost.cpp` 载体不存在。
  win32 全量构建读数需在 win32 会话复核；本单不再有可跑的 repro 夹具。

## 批次 4（解释器库删除）后失去载体的缺陷锚

### 01M701PEB38VDQJD4QR2JEBA74

- 原标题：修区间 profiler 的运行期 arm：图脚本经 appendText 追加的 `profile_begin/end` 不重新 arm ⇒ 静默全 0 残表。
- 历史 repro：`apps/emulator-lift/src/interp/machine.cpp#window_prof_.setArmed`（随批次 4 删除）。
- 当前：`setArmed` 的 AOT 实现在 `apps/emulator-lift/src/aot/window_profile.h`；解释器臂 `Machine::prepare()`
  的“只 arm 一次”点位不存在。重开条件 = 若 AOT 的 `runApp` / `aot_run` 也只在 prepare 期 arm、运行期
  `appendText` 追加的 `profile_begin/end` 不重新 arm（窗口表仍全 0）⇒ 重开。
- 没有等价 CTest：`tests/profile_window.cpp` 随批次 1 删除；本单不再有可跑的 repro 夹具。

## 说明

- 这些测试的删除依据是 `.tmp/age-insn-profile/interp-test-audit.md` 与需求
  `REQ-01M9DB7CDZ7EX2422D89DPBR3V` 的 P0 测试面。
- 历史读数留在各需求单正文与 `git log`；本文件只把“原 repro 锚 → 已删载体”这件事显式化，
  ⛔ 不伪造新的等价守卫。
