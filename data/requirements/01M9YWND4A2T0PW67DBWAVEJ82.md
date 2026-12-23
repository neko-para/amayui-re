# rep scas/cmps 多元素索引 / F3 repe / 条件 flags 活性（既有语义缺陷）

- id: REQ-01M9YWND4A2T0PW67DBWAVEJ82
- type: bug
- status: done
- parent: REQ-01M9YK4RVHQM9H56X7976ZQF9W
- verify: apps/emulator-lift/tests/CMakeLists.txt#proto-c2-midblock-lifted
- repro: apps/emulator-lift/tests/proto_c2_midblock_lifted.cpp#c2-midblock/scas-multi-element-advances
- severity: S1
- tags: [emulator-lift, aot, semantic, string]

## 分歧（已复现，2026-12-16；C2-2 发现，属既有语义缺陷）

`emitString` 的 rep scas/cmps D/U 路径及 decoder / flags 活性存在以下既有缺陷；C2-2 的 canonical 修复不包含它们，夹具用单元素、F2、`test edx,edx` 让 flags 死亡来隔离 canonical 断言：

1. **多元素 scas/cmps 的起始 EA 不前进**：循环体用 `loadElem(edi0)` / `loadElem(esi0)`，未加 `i_v * step`；只有退出点用 `off = i_v * step` 更新 ESI/EDI。复现（C2-2 报告 §10.1）：ECX=8、字符串 `ABCA`、`AL='B'` 的 `repne scasb` 实际跑满 8 次（ECX=0、EDI+8），应为 2 次（ECX=6、EDI+2）；`_strrchr`（`0x506A30`，ECX=-1 扫 NUL）若真执行会永不前进。这是 C2-2 不能把 `0x506A30` 算作语义覆盖的原因。
2. **decoder 不识别 F3 `repe`**：`decode.cpp` 只看 Zydis `HAS_REP` / `HAS_REPNE`；`F3 A6`（repe cmpsb）落入非 rep 单元素路径、ECX 不减；`F2 A6`（repne）才被识别。C2-2 夹具因此使用 F2。
3. **条件写 flags 的旧值活性**：`flagsRWOf(Scas/Cmps)` 只设 `conditional`、不设 `read=write`；scas/cmps 后 flags 在块出口仍活时，`deliver_guard_` 读旧位会撞 `Poison`；C2-2 夹具因此用块尾 `test edx,edx` 让 flags 死后才断言。
4. C2-2 的 scas/cmps runtime 只覆盖单元素；多元素、repe/F2+F3、flags 活性的运行期语义尚无 CTest 断言。

## 判据

- repne scasb/cmpsb 在 ECX>1 时每次迭代前进当前 ESI/EDI，退出后 ECX/ESI/EDI 与解释器语义一致；F3 repe 被正确识别为 rep；条件写的旧 flags 在 flags 仍活时不 Poison（D 与 U 一致）。
- 新增/扩展具名 CTest 与源码守卫，覆盖多元素、repne/repe、flags 活性；既有 `proto-rep-lifted` / `proto-c2-midblock-lifted` 保持绿；不按 EA 特判。
- 只跑改动面具名用例，不跑全量 / A-B；不改其它门、closure、4 U、cap/split、S5/C1b。

## 备注

- 本单是 C2-2 语义覆盖与 C1b all-D/boot 的前置；已由 `725fb214` 修复。C2-2 的 scas/shld 语义覆盖现在可按限定范围声明（probe/target-D 级；ON D 集仍 1,160/172、`0x506A30` 是非 closure），C2-2 的 43 个 lock cmpxchg 仍归 C2-4。C2-2 canonical 在 `bd263c7c`。
- 证据/日志：`.tmp/v13-c2/c2-2/`、`.tmp/v13-c2/c2-2-impl.md` §10；独立复审：`.tmp/v13-c2/c2-2-change-review.md`。

## 修复（2026-12-16，`725fb214`）

- `emitString` scas/cmps 循环体按 `i_v*step` 取当前 ESI/EDI（32 位回绕、DF 正负）；`decode.cpp` F3 `HAS_REPE` → rep=0xF3；`flagsRWOf(Scas/Cmps)` 补 `read=write` + conditional。
- `proto-c2-midblock-lifted` 扩为 13 D roots / 475 checks（含多元素 scas/cmps、F3 repe scas/cmps、flags-live）；`dabi-c2-midblock` 10 条、具名 CTest 7/7、node 24 pass；OFF/ON boot-240/SAVE10 指纹一致。独立复审 ACCEPT：`.tmp/v13-c2/string-shld-change-review.md`。
- 具体 anchors：`c2-midblock/scas-multi-element-advances`、`cmps-multi-element-advances`、`repe-scasb-multi-element`、`repe-cmpsb-multi-element`、`scas-flags-live-mismatch`、`cmps-flags-live-mismatch`；源码守卫 `tools/test/dabi-c2-midblock.test.mjs`。
