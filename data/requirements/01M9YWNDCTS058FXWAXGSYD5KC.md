# emitShldShrd 把 op1 同时当 src 与 count（既有语义缺陷）

- id: REQ-01M9YWNDCTS058FXWAXGSYD5KC
- type: bug
- status: done
- parent: REQ-01M9YK4RVHQM9H56X7976ZQF9W
- verify: apps/emulator-lift/tests/CMakeLists.txt#proto-c2-midblock-lifted
- repro: apps/emulator-lift/tests/proto_c2_midblock_lifted.cpp#c2-midblock/shld-shrd-count4-edx-src
- severity: S1
- tags: [emulator-lift, aot, semantic]

## 分歧（已复现，2026-12-16；C2-2 发现，属既有语义缺陷）

`emitShldShrd` 把 `in.op1()` 同时当 src 与 count；Zydis 操作数序为 `[dst, src, count]`（mem/reg 形态 `op1=src`、`op2=count`）。

- C2-2 报告 §10.2：`shld [mem], edx, cl` 在 `EDX=0x9ABCDEF0` 时，IR 用 `EDX & 31` 作计数（16），而不是 CL=0/4；mem/imm 形态都受影响。
- C2-2 夹具因此改用 `shld/shrd [mem], ecx, cl`（src=count）隔离 canonical；C2-2 不能把 mem-dest shld/shrd 作为真实语义覆盖。U 与 D 共用该 emitter。

## 判据

- count 改读正确操作数（`op2`）或等价修正；src 与 count 不同值时的 reg-count 形态与 imm-count 形态都要有运行期用例/差分；D/U 语义一致。
- 扩展具名 fixture/守卫（例如 `proto-c2-midblock-lifted` 增加 `shld [mem], edx, cl` 且 EDX≠CL 的用例）；不按 EA 特判；不改其它门或 canonical。
- 只跑改动面具名用例，不跑全量 / A-B；不改变 cap/split、closure、4 U、S5/C1b。

## 备注

- 本单是 C2-2 语义覆盖与 C1b all-D/boot 的前置；已由 `725fb214` 修复。C2-2 的 mem-dest shld/shrd 语义覆盖现在可按限定范围声明（probe/target-D 级）；C2-2 canonical 在 `bd263c7c`。
- 证据/日志：`.tmp/v13-c2/c2-2/`、`.tmp/v13-c2/c2-2-impl.md` §10；独立复审：`.tmp/v13-c2/c2-2-change-review.md`。

## 修复（2026-12-16，`725fb214`）

- `emitShldShrd` 的 `src=op1`、`count=op2`；`flagsWriteMaskOf`、`flagsRWOf`、`gprRWOf`、`insnInvalidatesRegs` 的计数判据同步看 `op2`。独立复审 ACCEPT：`.tmp/v13-c2/string-shld-change-review.md`。
- `proto-c2-midblock-lifted` 13 D roots / 475 checks（src≠count reg-count、imm 4、imm 0 早退）；具体 anchors：`c2-midblock/shld-shrd-count4-edx-src`、`shld-shrd-imm-count4`、`shld-imm-count0-early-out`、`shld-shrd-count0-no-write`；源码守卫 `tools/test/dabi-c2-midblock.test.mjs`。
