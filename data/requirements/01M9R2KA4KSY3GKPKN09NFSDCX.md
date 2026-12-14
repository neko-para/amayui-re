# AOT v13 待核 · Conv 表达不了 thiscall/fastcall ⇒ 取参方式与 stdcall_bytes 做生成期表

- id: REQ-01M9R2KA4KSY3GKPKN09NFSDCX
- type: req
- status: dropped
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- dropped_reason: today 0 slots/sites need thiscall/fastcall: 890 registration points are Stdcall 889 + Varargs 1 (Cdecl/this/fast 0), COM 'this' is stack arg0 by ABI (com.cpp), and the ticket's +4/+8/+24 examples are exactly the existing 4+(Stdcall?argc*4:0); the generator-side mirror (IatRow.cleanup) is the same expression, so the premise has no counter-example. Reopen condition: a slot taking args via ECX/EDX (or shim-shell-esp-bad != 0).

## 待核（原命题）

可判命题：**注册表里存在"取参方式（ECX=this / ECX+EDX 传参）或清栈字节无法用现有 `Conv` 三值 + `argc` 表达"的槽。**

## 裁决：dropped —— 不是问题（2026-12-14 只读审计，`.tmp/v13-ks/plan.md` §K2）

- **`Conv` 分布**：890 个注册点（API `add*` 388 + COM 方法行 502）里 **Stdcall 889 / Varargs 1（`wsprintfA`）/
  Cdecl 0 / thiscall 0 / fastcall 0**；枚举本身只有 `Stdcall/Cdecl/Varargs`。
- **COM 不是 thiscall**：`ComRegistry::registerSlot` 登记 `Conv::Stdcall, argc+1`，`this` 是**栈上第 0 参**
  （`core/com.cpp`）；给 COM 加 thiscall 会**引入错误模型**。
- **单里举的三个实例全部由现有式子 `4+(Stdcall?argc*4:0)` 算出**（timeGetTime 4 / GetSystemTime 8 /
  Present 24）⇒ "清栈不能按 `Conv` 现算"在今天的槽上**没有反例**；生成期镜像 `IatRow.cleanup` 与运行期
  `prepareLocked` 是**同一条表达式**（S2 收敛后）。
- 生成物 1,824 个 `call [IAT 槽]` 站点（D 体内 250 站点 / 80 槽）里 **0 个**需要 ECX/EDX 取参。

**重开条件（写进判据、不占活节点）**：遇到 ECX=this（或 ECX+EDX）取参的槽，或 `shim-shell-esp-bad` 非 0 ⇒ 开新单。
⛔ 不另开 spike —— 本单就是那条 spike，答案已经出来（0 站点）。

## 未做

- "与 `ret imm16` 对账"这条判据对 **shim 槽**不适用（callee 是宿主函数，没有 guest 的 `ret imm16`）；
  跨单元 guest callee 的 `retn imm16` 对账已在 `gen/lift_struct.cpp` 做过。
