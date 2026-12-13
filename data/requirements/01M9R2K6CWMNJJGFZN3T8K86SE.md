# AOT v13 S2 · cdecl + 写 guest 内存的槽迁到真调用（目标内存逐字节对照）

- id: REQ-01M9R2K6CWMNJJGFZN3T8K86SE
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 做什么

把 cdecl + **写 guest 内存**的槽（`GetSystemTime` 一类）迁到真调用形状。

## 判据

- ⛔ 不用"调用计数不变"当判据（那证明不了参数取对）；
- 改成**目标 guest 内存字节与 OFF 逐字节对照**；
- `esp` 断言：cdecl 的 `add esp,N` 是 caller 的 guest 指令——迁完后 caller 的 `%esp` 必须与 OFF 相同；
- 26 根指纹 + OFF 12/12。

## 迁移前必须过的两道（S1 复审给的可执行判据）

1. **callee-saved / EFLAGS**：新调用点只回 6 个字段（`status/next/eax/edx/esp/st0/xmm0`），**不再**从 canonical
   重载 9 槽 ⇒ 迁任何一个槽之前先做一次运行期 before/after 比 `r[1,3,5,6,7]` 与 `eflags`；不一致就不许迁。
   S1 的 `CreateFileA` 已比过：`src/win32-shim` 对 ECX/EBX/ESI/EDI/EBP/EFLAGS 的写 = 0 命中。
2. **站点形状**：该槽必须在 D 体里有 `call [IAT 槽]` 站点（`@lift_shim_import` 计数 ≥1）。
   ⚠ "被调用过" ≠ "有 call 站点"：`GetCurrentThreadId` 在 boot-240 被调用 4 次，但只有 `jmp [IAT]` thunk ⇒ 挂不上。
