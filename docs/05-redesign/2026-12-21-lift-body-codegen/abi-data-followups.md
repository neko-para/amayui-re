# ABI 数据问题跟进清单 — `call_args_mismatch`（s1b-fix2）

来源：`.tmp/age-codegen/s1b-fix2-out-a/incompatible.tsv`（本轮 §17.2/§17.3 收窄后的实测产出）。
范围：只筛 `reason == "call_args_mismatch"`；**不在 emitter 加 heuristic**，以下全部保持 gate/manual，
供后续 ABI 数据 / 尾跳继承单逐项复核。计数与样例均来自 2026-12-21 的 `s1b-fix2-out-a`。

## 0. 总账

- `call_args_mismatch` 行：**4,282**
  - `pending stack args ... != declared slots ...`：**4,145**
  - `sparse stack offsets [...]`：**137**
- 这些行只描述“pending 栈实参与 callee 声明栈槽不一致 / 声明槽有洞”，**不**判断哪一侧是对的；
  当前 emitter 对它们只做 gate（`call_skipped`，push 全部 `call_args_unconsumed`，并有 incompatible 行）。

## 1. 明确点名/高频目标

| target_symbol | cm 行 | 主要原因（detail 计数） | 样例（func_ea / site_ea / kind） |
|---|---:|---|---|
| `sub_4E73EB` | 965 | `pending stack args 0 != declared slots 1` ×964；`2 != 1` ×1 | `0x004016C0 / 0x004017DF / call`；`0x004016C0 / 0x00513467 / call` |
| `___CxxFrameHandler3` | 442 | `0 != 4` ×442 | `0x004016C0 / 0x0051347B / tail_jmp`；`0x004017F0 / 0x005134A1 / tail_jmp` |
| `sub_4034C0` | 267 | `1 != 0` ×267 | `0x004041C0 / 0x0040423C / call`；`0x004042C0 / 0x0040430E / call` |
| `sub_4034D0` | 48 | `1 != 0` ×48 | `0x0041D6A0 / 0x0041D770 / call`；`0x0041D780 / 0x0041D853 / call` |
| `operator delete(void *)` | 563 | `1 != 0` ×554；`2 != 0` ×8；`3 != 0` ×1 | `0x004015B0 / 0x004015C2 / call`；`0x004016C0 / 0x00513454 / call` |
| `operator delete[](void *)` | 169 | `1 != 0` ×164；`2 != 0` ×5 | `0x004015F0 / 0x004015FE / call`；`0x004016C0 / 0x00401792 / call` |
| `operator new[](uint)` | 131 | `1 != 0` ×119；`2 != 0` ×6；`4 != 0` ×4；`3 != 0` ×2 | `0x004016C0 / 0x0040179E / call`；`0x00401AF0 / 0x00401B12 / call` |
| `operator new(uint)` | 2 | `2 != 1` ×1；`0 != 1` ×1 | `0x004027F0 / 0x0040283C / call`；`0x004E6DB8 / 0x004E6DBE / tail_jmp` |
| `_sprintf_s` | 133 | `3 != 4` ×48；`5 != 4` ×45；`2 != 4` ×30；`6 != 4` ×4；`8 != 4` ×3；`7 != 4` ×2；`12 != 4` ×1 | `0x00407540 / 0x0040765B / call`；`0x004078E0 / 0x004079B6 / call` |
| `operator new(uint,void *)` | 6 | sparse `[4] (declared slots 2, pending 2)` ×6 | `0x004BDFD0 / 0x004BE080 / call`；`0x004BEDE0 / 0x004BEE67 / call` |

候选归因（与父级线索一致，待 ABI 数据单确认）：

- `sub_4E73EB`：`0 != 1` 占 964/965；与 `manual_043` 多报 1 个栈槽的线索一致。
- `___CxxFrameHandler3`：全部是 tail_jmp `0 != 4`；异常处理/尾跳包装函数少传 4 槽的候选。
- `sub_4034C0` / `sub_4034D0`：全部 `1 != 0`；callee 少报 1 槽，或调用点多压了非参数值。
- `operator delete(void *)` / `operator delete[](void *)` / `operator new[](uint)`：调用点多 1 槽、callee
  声明 0 槽；与冻结 ABI 对分配/释放函数的栈参建模不一致。
- `_sprintf_s`：调用点按可变参数压 2–12 槽，callee 固定声明 4 槽；需确认 varargs 调用点的 ABI 口径。
- `operator new(uint,void *)`：声明 offset 只有 `[4]`（缺 0），属 sparse-hole 类，见 §3。

## 2. 其他高频 `call_args_mismatch` 目标（未逐个归因）

| target_symbol | cm 行 | 主要原因（detail 计数） | 样例（func_ea / site_ea / kind） |
|---|---:|---|---|
| `sub_408050` | 83 | `3 != 4` ×36；`5 != 4` ×27；`2 != 4` ×8 | `0x00414AC0 / 0x00414BA7 / call` |
| `sub_4BC360` | 81 | `2 != 1` ×81 | `0x004BC720 / 0x005199E0 / call` |
| `sub_4BC380` | 77 | `2 != 1` ×77 | `0x004BC720 / 0x004BC76B / call` |
| `j_D3DXMatrixMultiply` | 50 | `3 != 0` ×47；`4 != 0` ×1；`1 != 0` ×1 | `0x00478990 / 0x00478A19 / call` |
| `nullsub_1` | 26 | `2 != 0` ×26 | `0x0040A160 / 0x00514098 / call` |
| `j_D3DXMatrixTranslation` | 23 | `1 != 0` ×20；`2 != 0` ×3 | `0x00478990 / 0x00478A06 / call` |
| `j_D3DXMatrixScaling` | 21 | `1 != 0` ×20；`2 != 0` ×1 | `0x00478990 / 0x004789C1 / call` |
| `sub_4BFDA0` | 20 | `1 != 2` ×19；`3 != 2` ×1 | `0x004BCDC0 / 0x004BCE1E / call` |
| `_CxxThrowException(x,x)` | 19 | `1 != 2` ×17；`3 != 2` ×1；`0 != 2` ×1 | `0x00418E60 / 0x00418E74 / call` |
| `std::exception::exception(char const * const &)` | 19 | `3 != 1` ×17；`2 != 1` ×2 | `0x004EC2F4 / 0x004EC308 / call` |
| `_strcpy_s` | 17 | `2 != 3` ×10；`0 != 3` ×5；`6 != 3` ×2 | `0x00401610 / 0x0040163F / call` |
| `sub_41B640` | 16 | `2 != 1` ×9；`3 != 1` ×6；`4 != 1` ×1 | `0x0041EB20 / 0x0041EB51 / call` |
| `j_D3DXMatrixRotationAxis` | 16 | `3 != 0` ×9；`1 != 0` ×7 | `0x0049A770 / 0x0049A7F7 / call` |
| `sub_441060` | 15 | `1 != 2` ×13；`3 != 2` ×2 | `0x0041D180 / 0x0041D277 / call` |
| `__errno` | 14 | `1 != 0` ×7；`2 != 0` ×5；`3 != 0` ×2 | `0x004E8950 / 0x004E896C / call` |

这些目标同时包含“调用点多压/少压”和“callee 栈槽声明不一致”两种可能，需逐目标看调用点
push 来源与 callee 的 `stack_offsets/stack_params`，不在 emitter 猜测。

## 3. sparse stack offsets（声明栈槽有洞）

**137** 行，detail 形如 `sparse stack offsets [4] (declared slots 2, pending 2)`；
其中 **62** 个在 s1b-fix1 里是 live（本轮新被稀疏门拦），**58** 个是旧 `caller_conflict_ecx`
候选（本轮即使 allowlist 也要因洞继续 gate），**17** 个是旧 `call_args_mismatch`（本轮 detail 改为 sparse）。
典型是 offset 缺 0 或中间槽：

| target_symbol | 行 | 主要 sparse detail | 样例 |
|---|---:|---|---|
| `sub_40CAD0` | 24 | `[4] (slots 2, pending 2)` | `0x0040E520 / 0x0040E535 / call` |
| `sub_45CB20` | 13 | `[4] (slots 2, pending 2)` | `0x004323C0 / 0x004323D5 / call` |
| `sub_40A160` | 6 | `[4,8] (slots 3, pending 3)` | `0x0040C780 / 0x0040C7B8 / call` |
| `sub_47A6C0` | 6 | `[4,8] (slots 3, pending 3)` | `0x0047AA20 / 0x0047AA49 / call` |
| `operator new(uint,void *)` | 6 | `[4] (slots 2, pending 2)` | `0x004BDFD0 / 0x004BE080 / call` |
| `sub_438120` | 4 | `[0,8,12] (slots 4, pending 4)` | `0x0042D700 / 0x0042D79B / call` |
| `sub_45CA30` | 4 | `[4] (slots 2, pending 2)` | `0x0045D860 / 0x0045D875 / call` |
| `sub_45CAC0` | 4 | `[4] (slots 2, pending 2)` | `0x0045D890 / 0x0045D8A5 / call` |
| `sub_48A440` | 4 | `[4] (slots 2, pending 2)` | `0x0048A610 / 0x0048A625 / call` |
| `sub_40B660` | 3 | `[4,8] (slots 3, pending 3)` | `0x00414AC0 / 0x00415036 / call` |
| `___FrameUnwindToState` | 3 | `[0,8,12] (slots 4, pending 4)` | `0x004F0354 / 0x004F038C / call` |
| `___crtGetStringTypeA` | 3 | `[0,4,8,12,16,20,28] (slots 8, pending 8)` | `0x004F388F / 0x004F392D / call` |
| `sub_4D2B70` | 2 | `[0,4,8,16,20] (slots 6, pending 6)` | `0x004032E0 / 0x00403323 / call` |
| `sub_457A20` | 2 | `[0,4,8,16,20] (slots 6, pending 4)` | `0x0042D510 / 0x0042D559 / call` |
| `sub_428810` | 2 | `[4,8] (slots 3, pending 3)` | `0x0042E940 / 0x0042EA48 / call` |

这类应优先检查 **stack_offsets/stack_params 生成**（是否漏了 offset 0 或中间槽），以及 callee 的
`stack_params` 是否只保留了部分参数；不要恢复旧的“只比 max 槽数”行为。

## 4. 不在本清单的 top targets

当前 `incompatible.tsv` 中 top target 里 `sub_41BF50`(982)、`sub_42B4B0`(204)、`_memset`(178)、
`_memcpy`(174)、`__ftol2_sse`(158)、`sub_41C300`(140) 等**不是** `call_args_mismatch`：它们仍是
`callee_abi_unsupported`（其它 blocking token / `width_unconfirmed` / `type_unconfirmed` 等）。
它们属于 ABI 签名确认问题，不在本 `call_args_mismatch` 数据单的范围；本轮也没有为它们加 emitter heuristic。

## 5. 建议

1. 建 ABI 数据单：先处理本轮点名的 `sub_4E73EB`、`___CxxFrameHandler3`、`sub_4034C0/D0`、
   `operator delete/new[]`、`_sprintf_s`，再按 §2 高频顺序推进。
2. 优先验证 `manual_043` 与 `sub_4E73EB` 的“多报 1 槽”是否同源；确认后改数据/override，不改 emitter。
3. `___CxxFrameHandler3` 的 tail_jmp 0 槽需和尾跳继承/异常处理 ABI 一起看。
4. sparse offset 单列：先查 stack_offsets 生成是否有洞；这是本轮新增 gate 的主要新增阻塞来源
   （62 个原先 live 的调用被它拦住）。
