# 全闭包 3,376 根 rollout（M1 生成已绿；M2 编译 / M3 跑未做）

- id: REQ-01M9SFTCFTD7TTQQNJTBSMFPAT
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, closure]

## 收什么

把「全闭包 3,376 根」在 v13 之后**重新测一遍**（三态读数），并回答"D-ABI 到底有没有收益"。
v13（S0–S5）改了调用点的形状 ⇒ 105 根之上的边界必须重测，不能引第 8 轮（v13 之前）的旧结论。

## 里程碑（每步一条判据；⛔ 不按 EA 前缀二分 —— 第 11 轮已判"非单调"）

| 步 | 做什么 | 判据 | 现状 |
|---|---|---|---|
| M1 生成 | `--split 1` + `--proto-dabi-file aot/closure.txt` | `exit 0` + `specialized+skipped==3376` + `.ll` | ✅ 绿 |
| M2 编译 | 同一份 `.ll` 走 `clang -c -O2 -flto` | `build_exit=0` | ✅ 绿 |
| M3 跑 | boot-240 三态 oracle | `stop_ea=00498AE4` / `frames=240` / arena / `misses=0` | ✅ **绿**（ON 与 OFF 都绿） |
| M4 归因 | 失败形态 → 形状类 | 两条根因修掉（`320ea479` / `ad3934f7`） | ✅ |
| M5 具名 route | SAVE10（⛔ 只作指纹） | 并集 `0x4B92F0` ⇒ `sync-call=42 ok=42 stop=0` | ✅（全闭包档也成立） |
| M6 形状 | 产物形状 | 三个旧符号 0/0/0 · seam define 1 | ✅ |

## 读数（2026-12-14 · macOS arm64 · RelWithDebInfo · 全新 appdata · `specialized=2635 skipped=741 of 3376`）

- **两个同形状二进制（都 `split=1`）**：OFF `.ll` 139,590,820 B / dylib 23,247,832 B / build 78 s；
  ON `.ll` 189,558,913 B（+35.8%）/ dylib 27,040,728 B（**+16.3%**）/ build 116 s。
- **M3**：ON 与 OFF **都** `stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `table misses=0`（指纹逐项相同）。
- **M5**：全闭包 ON + 并集 `0x004B92F0` 的 SAVE10：`exit=0` / `plugin-exit @ 00498AE4` / `sync-call=42 ok=42 stop=0`（续延 69）。
- ⚠ `split=8` 全闭包不可用（独立缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90`：空桶 `front()` 崩 + part00 109 MB ≫ 20 MB 上界）⇒ 里程碑**必须** `split=1`。

## M4 根因（两条，都被先前崩溃遮住）

1. **rep 快路径寄存器往返**（`320ea479`）：D 体 helper 边界只 store dirty ⇒ `rep movsd` 前丢了 `%st+8/+20/+32`（edx/ebp/eflags），
   `st_done_*` 又整份 reload 9 槽 ⇒ `mov edx,ecx` 的 SSA 值被入口旧值 3 覆盖（fault ea 0x55B，真因是 **READ** 不是写）。
   修法：`syncBeforeHostCall()` 的 `dabi_` 分支物化整份 9 槽 + 生成期守卫 `verifyProtoRepStoresCoverReload`（store ⊇ reload）。
2. **D 体根块有回边/自环时不发 proto phi**（`ad3934f7`）：旧条件 `if (dabi_closure_ && block.ea != comp_.root)` 假设根块无前驱；
   `0x4942C0` 的 `mov cl,[eax]; inc eax; jnz` 根块自环 ⇒ 死循环（`lift_cc_4942C0 +332`，`run_exit=137`）。
   修法：根块也发 phi + incoming 补 `entry_pdabi` 边 + `ROOT-PHI` 硬守卫。

## 收益（A/B，10 对交错，boot-240，⚠ 本机分辨不了 <5%）

OFF 中位 **2.456 s** vs ON 中位 **2.5285 s**（**+2.95%**；逐对 6/10 ON 更慢、4/10 OFF 更慢）⇒ **无可分辨收益、无一致方向**。
结构读数（ON）：`d2d-calls=141,685` / `d2d-ok=112,592.5` / `shim-bytes=313,200` / `shim-shell=3,915` / `dispatches=2,185,640.5`；
两侧 `table misses=0`。⇒ "调用点真的变成直接调用"成立，但**没转化成墙钟**。⛔ `insns` 不作判据。

## gate（`9edc7aef`，U in-frame→D root 改走 `lift_old_`）

带/不带都绿 ⇒ **已不是正确性必需**（前提被派发环推翻：不是 9 槽覆盖）。全量回滚实测代价 `.ll +2.19%` / `.o +5.57%` /
`dylib +1.94%`（早先 +16–20% 估计**未复现**）；只关 `uCallCallee` 两处条件几乎无差。保留理由仅剩"渐进启用的安全不变量"。

## 为什么没有收益（结构读数，2026-12-14 复查）

D-ABI 只把**一部分** trampoline 调用变成了真调用；**D→U 没变**（设计 §13.3.3 的 `@lift_call_guest` **发射器里/IR 里都没有**，
`emitProtoCall` 的非 d2d 分支是 `emitProtoHandoff(target)`）：
- 真调用：**D→D** `d2d-calls=141,685`（/ `dispatches=2,185,640`，≈6.5%）+ **已迁移 shim 槽** `shim-shell=3,915`（`shim-bytes=313,200`）。
- **D→U**（741 个 skip 的根，含热 x87 `__ftol2`/`__CIpow`）仍是 HANDOFF ⇒ 一次调用 **2 次 trampoline 往返**；OFF 里同一调用是 in-frame。
- 净效应：ON `table lookups` **3.89M vs OFF 2.23M（+75%）** ⇒ trampoline 流量**增加**而不是减少。⇒ "没收益"的准确读法是**这次迁移只做了 D→D + 部分 shim**，
  不是"trampoline 改真调用没价值"。补完 D→U 真调用后再测才算数。

## D→U 真调用（`8b1723a3`，2026-12-14）

按 `.tmp/du-call/design.md` 的 **A′**：`@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea) -> %GuestOut`；
helper 36 B 入 / 40 B 出（⛔ 不拷 eip）、只返回 `0` / `HANDOFF+next`（`next==ret_ea` ⇒ 正常；含 `kLiftHalt`/`kSehDispatchEa` 原样上抛）、不返回 3、不查表。
闭包档的 D→U **直接**调用走它（1,213 处 call）；单根/间接/handoff 不变。守卫：`tests/proto_dabi.cpp` 的 G2 单测 + `tools/test/du-call.test.mjs` 的 G1 形状（改回 handoff / 删 9 槽落回 ⇒ 红）。
ON 全闭包仍绿（`00498AE4`/240/arena/`misses=0`/`specialized=2635`）；**`table lookups` 3,899,901 → 3,400,948（−12.79%）**；
`dispatches` 2,209,466 → 2,239,415、`d2d-calls` 141,698 → 170,609、`shim-shell` 3,915 → 3,929（如实记）。
⇒ lookups 仍比 OFF 高 51.6%（差 1.16M，见下）。
**A/B 重测（`.tmp/measure2/report.md`）**：OFF 中位 3.9365 s vs ON 3.6630 s（中位 ON 快 6.95%；逐对差中位 2.73%；7/10 OFF 更慢）；
⚠ 测时机器 load ≈105–136（无关的 Xcode/bazel 构建）⇒ 跨轮绝对值不可比、逐对翻转 3/10 ⇒ **不能下"有可分辨收益"的结论**；须静默重测。

## 剩余 1.16M lookups 的精确账（`.tmp/lookup-gap/plan.md`，2026-12-14）

ON `table lookups` 3,401,693.5 = `dispatches` 2,227,211.5（D root entry）+ 残差 **U 1,174,482.0**（old/U body entry）；
OFF 2,243,809.5 ⇒ 差 1,157,884 **几乎全在 U 残差**。**不是未迁 shim 槽**（D 体内未迁槽站点 = 0；12 个已迁槽的壳只跑 3,929 次，占差距 0.68%）。
最大来源 = **D 体的非局部出口 HANDOFF**：静态最大类是跨分量 `jmp`/`jcc`/fallthrough（旧 ON 静态 1,822 处：jcc 1,251 + 内联 571；
目标 1,340 个 D root、482 个非 root），其次 D 体动态调用 254 处。现有 stats 只能精确拆 D/U，**拆不了 HANDOFF 来源**。
**下一批**：D 体静态跨分量 `jmp`/`jcc`/fallthrough → 同帧真转移（D root 直调 `@g_<target>_s`；非 root/U 复用 `@lift_call_guest`）；
钩子 / 动态目标 / 分量外 call-resume 继续 HANDOFF。风险：宿主栈深度（不能保证 `musttail`）、`%ret_ea`/ESP 语义、split=8 跨 part 可见性。
目标：10 跑中位 `table lookups` ≤ OFF×1.10 ≈ 2,470,000；残差由新增 `handoff_dyn + handoff_resume + 钩子` 计数解释。

## 未决 / 下一步

- **D-ABI 要不要默认开**：读数说"无收益" ⇒ 不支持"默认开"；**gate 去留**也是开问题（data 在 `.tmp/measure/report.md`）。
- `split=8` 形状工作、`REQ-01M9SD822EK0PFE2X08YWET57S`（12 处旧路回调）仍在。
