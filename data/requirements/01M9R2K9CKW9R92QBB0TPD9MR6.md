# AOT v13 待核 · take_control 的 9 个站点归到 ShimOutcome 四档

- id: REQ-01M9R2K9CKW9R92QBB0TPD9MR6
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- verify: apps/emulator-lift/tests/lift_shim_outcome.cpp#lift-shim-outcome/outcome-normal-take-control

## 待核（原命题）

把 `rg 'take_control = true'` 的**每一个赋值站点**翻译成可判真假的命题：对每个站点，`invokePrepared` 的
`ShimOutcome.kind` 有唯一确定的值（Normal / Redirect / Stop / Seh），且不靠"比较 `cpu.eip` 反推返回语义"来解释。

## 站点表（11 处 = S4a 前 9 处 + S4a 新增 2 处；"9"是**赋值站点数**，不是槽数也不是生成期 10 条名单）

归属判据唯一收口点 = `src/core/shims.cpp` 的 `invokePrepared`：`!running ⇒ Stop` → `take_control && eip==kSehDispatchEa ⇒ Seh`
→ `take_control && eip==ret_ea ⇒ Normal` → 其余 `take_control ⇒ Redirect`。壳里**不比较 eip**。

| # | 站点 | 服务的槽 / 函数 | 档 |
|---|---|---|---|
| 1 | `win32-shim/ddraw.cpp` | COM `IDirectDraw2::EnumDisplayModes` | Redirect |
| 2 | `win32-shim/gdi32_font.cpp` | `gdi32!EnumFontFamiliesExA` | Redirect |
| 3 | `win32-shim/kernel32_bootstrap.cpp` | `kernel32!RaiseException` | Seh |
| 4 | 同上（紧邻） | `kernel32!RtlUnwind` | Seh |
| 5 | `win32-shim/kernel32_string.cpp` | `kernel32!EnumSystemLocalesA` 首个回调（`startGuestCallback`） | Redirect |
| 6 | 同上（`finishGuestCallback`） | 同一入口的**收尾** | **Normal**（`popped_bytes = st.cleanup_bytes`） |
| 7 | `win32-shim/quartz_video.cpp` | DShow `videoDispatch` 的 6 个分支 | Redirect |
| 8 | `win32-shim/user32_window.cpp`（`finishShim`） | 6 个导入：`CreateWindowExA` / `DestroyWindow` / `ShowWindow` / `UpdateWindow` / `DispatchMessageA` / `SendMessageA` | Redirect |
| 9 | `win32-shim/d3dx9_mesh.cpp` | `d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory` | Redirect |
| 10 | `win32-shim/user32_window.cpp`（S4a） | `DispatchMessageA` 同步调用的 SEH 出口 | Seh |
| 11 | 同上（S4a） | 同步调用的 Redirect / Bail 出口 | Redirect |

## 修掉的字段口径（`ba00ca4c`）

`ShimOutcome::cleanup` 的注释说"本次调用**实际**弹掉的 guest 栈字节"，而 `take_control` 分支恒报 0 —— 与
`finishGuestCallback` 实际弹掉的 `st.cleanup_bytes = 4 + argc*4`（`EnumSystemLocalesA` argc=2 ⇒ **12**）互斥。
今天静默：① 续延桩走 trampoline 的 `invokeById`（outcome 被丢）；② `shimShellMigrated()` 显式排除 `take_control` 生产者。

修法（**父级裁决 (i)**，⛔ 不走"改语义 + 把断言限定 `!take_control`"）：`ShimCall::popped_bytes`（缺省 0）由
`finishGuestCallback` 填 `st.cleanup_bytes`；`invokePrepared` 在 `take_control` 分支用它填 `cleanup`。
**壳的 esp 断言公式与 `ShimOutcome::cleanup` 的语义句都不动** ⇒ 两个分支对"实际弹了多少"同时成立。

## 守卫（新 CTest `lift-shim-outcome`，顶层无条件 = pure 档）

四档各一例：`outcome-normal-take-control`（走真生产者，断言 `kind=Normal` / `next=ret_ea` / **`cleanup=12`** /
`esp == 调用点 esp + cleanup`）· `outcome-seh` · `outcome-redirect` · `outcome-stop`。
变异实测红：`popped` 恒 0（`cleanup` 0≠12、esp 差 12）· Normal 判据换 false（落 Redirect）· 删 Seh 判据 · 删
`call.popped_bytes = st.cleanup_bytes`（同样红在 `cleanup`/`esp`）。

## 未做

- 未加 `tools/mutate-check.mjs` 条目（§5.3 默认不加；该清单头注也要求"只为本轮新 CTest 服务的条目先问用户"）。
- S5 把壳扩到"非 IAT 派发"尚未发生 ⇒ 这条字段今天没有第二个消费者（先在夹具上钉住）。
- `ShimOutcome` 注释末句"Stop ⇒ 0"对非 `take_control` 的 Stop 不成立（代码给 `def.cleanup`；壳只对 Normal 读它）。
