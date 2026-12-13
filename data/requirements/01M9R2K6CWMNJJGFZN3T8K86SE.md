# AOT v13 S2 · cdecl + 写 guest 内存的槽迁到真调用（目标内存逐字节对照）

- id: REQ-01M9R2K6CWMNJJGFZN3T8K86SE
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 做什么

把**caller 清栈（`cleanup == 4`）**、**写 guest 内存**的槽迁到真调用形状。

## 2026-12-14 裁决（第一轮实测后）

1. **"cdecl" 不是硬判据**：本 PE **没有任何 `Conv::Cdecl` 槽**（`add`/`addStub`/`addRuntime` 全传 `Stdcall`，
   唯一非 stdcall 是 `wsprintfA` 的 `Varargs`）。判据改成**语义口径**：`cleanup == 4`（只弹返回地址，
   参数由 guest 自己的 `add esp,N` 清）；`wsprintfA` 满足（varargs 机械上就是 cdecl）。
2. **`cleanup` 只许有一份**：现在 `lift_proto_shim_shell` 用 `ShimDef.conv/argc` 现推，是 `shims.cpp` 里那条式子的
   第二份拷贝。裁决 = 给 `ShimCallDef` 加 `cleanup` 字段，在**唯一**计算它的地方填好，壳只读它
   （⛔ 不再按 `Conv` 现推：thiscall / fastcall 不可表达，见待核单）。
3. **热站点是前置**：`wsprintfA` 的 D 体站点在 boot-240 是冷的（3077 次全来自旧 ABI body `0x434FB2`），
   而热调用者进 D 体被 `dispatched call resume … is outside the component` 挡住 ⇒ 先做 S0。

## 判据（S0 完成后）

- `wsprintfA` 的站点进 D 体，`shim-shell ≥ 3000`（热的证明），`shim-shell-esp-bad = 0`；
- **目标 guest 内存逐字节对照**：新壳启用 vs 清单禁用，两趟 boot-240 的目标缓冲区 dump **逐字节相同**
  （⛔ 不许用"调用计数不变"顶替）；
- 26 根指纹（`exit 0` / `stopped @ 00498AE4` / frames 240 / arena `108595152/108595152/21`）+ OFF 12/12。

## 迁移前必须过的两道（S1 复审给的可执行判据）

1. **callee-saved / EFLAGS**：新调用点只回 6 个字段（`status/next/eax/edx/esp/st0/xmm0`），**不再**从 canonical
   重载 9 槽 ⇒ 迁任何槽前先做一次运行期 before/after 比 `r[1,3,5,6,7]` 与 `eflags`；不一致就不许迁。
   S1 已对 CreateFileA 487 次 / wsprintfA 3077 次等比过：`changed=0`。
2. **站点形状**：该槽必须在 D 体里有真站点。⚠ 判据不是 `@lift_shim_import`（它**不出现在 D 体里**，
   D 体是 `load + @lift_proto_step`）；要按 `emitProtoCall` 的结构判据数（`absoluteSlotEa` 那条）。

## 追加（S0 落地后）

S0 `REQ-01M9R8E746D8MJPTZY00TDRZ7P` 已让"call resume 在分量外"的根能进 D 体
（26 根 `specialized` 20→24、50 根 39→45、28 根 20→26；指纹不变），并把 `wsprintfA` 加进迁移清单：
28 根 boot-240 的 `shim-shell = 3417 = 354(CreateFileA) + 3063(wsprintfA@0x434FB2)`、`esp-bad=0`。

⚠ **S2 仍必须做的一件事**：把 `cleanup` 收敛成**一份**。S0 以"`wsprintfA` 的 `stdcall_bytes=0` ⇒ 与 cdecl 口径一致"
为由没有加 `ShimCallDef::cleanup` —— 那条理由只说明**这个槽**算出来相同，不解决"壳里按 `Conv` 现推"
与 `shims.cpp` 的式子两份并存的事实（thiscall / fastcall 不可表达，见待核单）。收口前必须收敛。
