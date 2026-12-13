# AOT v13 待核 · Conv 表达不了 thiscall/fastcall ⇒ 取参方式与 stdcall_bytes 做生成期表

- id: REQ-01M9R2KA4KSY3GKPKN09NFSDCX
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 待核

`Conv` 只有 `Stdcall / Cdecl / Varargs`，**表达不了 thiscall / fastcall**（COM 槽把 `this` 当栈 arg0，
`this` 在 ECX 的 thiscall 站点无法声明）。栈清理也不能按 `Conv` 现算
（现有实现是 `4 + (Stdcall ? argc*4 : 0)`，实例 `timeGetTime` +4 / `GetSystemTime` +8 / COM `Present` +24）。

## 判据

选一条：扩 `Conv`，或把"每槽取参方式 + `stdcall_bytes`"做成**生成期表**（一次性审计、与 `ret imm16` 对账）。
⛔ 不留运行时推导。
