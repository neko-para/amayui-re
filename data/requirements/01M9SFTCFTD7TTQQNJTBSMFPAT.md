# 全闭包 3,376 根 rollout（M1–M6 绿；D-ABI 收益读数：lookups +51.6%、A/B 不可分辨）

- id: REQ-01M9SFTCFTD7TTQQNJTBSMFPAT
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, closure]

## 收什么

把「全闭包 3,376 根」在 v13 之后重新测（M1–M6，三态读数），并回答"D-ABI 到底有没有收益"。⛔ 不按 EA 前缀二分（第 11 轮已判"非单调"）。

## 里程碑（全部 ✅，2026-12-14）

| 步 | 做什么 | 判据 | 现状 |
|---|---|---|---|
| M1 生成 | `--split 1` + `--proto-dabi-file aot/closure.txt` | `exit 0` + `specialized+skipped==3376` + `.ll` | ✅ |
| M2 编译 | `clang -c -O2 -flto` | `build_exit=0` | ✅ |
| M3 跑 | boot-240 三态 oracle | `stop_ea=00498AE4` / `frames=240` / arena / `misses=0`（ON 与 OFF 都绿） | ✅ |
| M4 归因 | 失败形态 → 形状类 | 两条根因修掉（`320ea479` / `ad3934f7`） | ✅ |
| M5 具名 route | SAVE10（⛔ 只作指纹） | 并集 `0x4B92F0` ⇒ `sync-call=42 ok=42 stop=0`（续延 69） | ✅ |
| M6 形状 | 三个旧符号 0/0/0 · seam define 1 | ✅ |

## 读数（macOS arm64 · RelWithDebInfo · 全新 appdata · `specialized=2635 skipped=741 of 3376`）

- 同形状 `split=1`：OFF `.ll` 139,590,820 B / dylib 23,247,832 B / build 78 s；
  ON `.ll` 189,558,913 B（+35.8%）/ dylib 27,040,728 B（+16.3%）/ build 116 s。
- 指纹：ON 与 OFF 都 `stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `table misses=0`。
- ⚠ `split=8` 全闭包不可用（独立缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90`：空桶 `front()` 崩 + part00 109 MB ≫ 20 MB 上界）⇒ 必须 `split=1`。

## M4 根因（两条，都被先前崩溃遮住）

1. **rep 快路径寄存器往返**（`320ea479`）：D 体 helper 边界只 store dirty ⇒ `rep movsd` 前丢 `%st+8/+20/+32`（edx/ebp/eflags），
   `st_done_*` 整份 reload 9 槽 ⇒ `mov edx,ecx` 的 SSA 值被入口旧值 3 覆盖（fault ea 0x55B；真因是 **READ**）。
   修法：`syncBeforeHostCall()` 的 `dabi_` 分支物化整份 9 槽 + 生成期守卫 `verifyProtoRepStoresCoverReload`（store ⊇ reload）。
2. **D 体根块回边/自环不发 proto phi**（`ad3934f7`）：旧条件 `if (dabi_closure_ && block.ea != comp_.root)` 假设根块无前驱；
   `0x4942C0` 的 `mov cl,[eax]; inc eax; jnz` 根块自环 ⇒ 死循环（`lift_cc_4942C0 +332`，`run_exit=137`）。
   修法：根块也发 phi + incoming 补 `entry_pdabi` 边 + `ROOT-PHI` 硬守卫。

## 收益（A/B 10 对交错，boot-240，⚠ 本机 <5% 不可分辨）

- **初测**（D→U 之前）：OFF 2.456 s vs ON 2.5285 s（+2.95%；6/10 ON 更慢）⇒ 无可分辨收益。
- **结构**：`table lookups` ON **3.89M vs OFF 2.24M（+75%）** ⇒ trampoline 流量**增加**。原因 = D-ABI 只把 D→D（141k）+ 12 个 shim 槽（3.9k）变真调用；
  **D→U 仍是 HANDOFF**（设计 §13.3.3 的 `@lift_call_guest` 当时不存在）⇒ 每次 D→U = 2 次 trampoline 往返；OFF 里是 in-frame。
- **D→U 真调用（`8b1723a3`）之后**：`@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea) -> %GuestOut`；helper **36 B 入 / 40 B 出**
  （⛔ 不拷 eip）、只回 `0` / `HANDOFF+next`、不返回 3、不查表；闭包档 D→U **直接**调用走它（1,213 处 call）。
  守卫 `tests/proto_dabi.cpp` G2 + `tools/test/du-call.test.mjs` G1。ON 仍绿；**`table lookups` 3,899,901 → 3,400,948（−12.79%）**、
  对 OFF 差 +74.8% → **+51.6%**（仍差 1.16M）；`d2d-calls` 141,698 → 170,609；`shim-shell` 3,915 → 3,929。
  A/B 重测（`.tmp/measure2/report.md`）：OFF 3.9365 s vs ON 3.6630 s（中位 ON 快 6.95%；逐对差中位 2.73%；7/10 OFF 更慢），
  ⚠ 测时 load 105–136（无关 Xcode/bazel）⇒ 跨轮不可比、3/10 反向 ⇒ **不可下"有可分辨收益"的结论**，须静默重测。
- §13.9 第 1 条"不引入 `@lift_call_guest`"已补裁（`e692bfb3`）；§13.3.3 签名改为 5 参 `%GuestOut`。

## 剩余 1.16M lookups 的精确账（`.tmp/lookup-gap/plan.md`）

ON `table lookups` 3,401,693.5 = `dispatches` 2,227,211.5（D root entry）+ 残差 **U 1,174,482**；OFF 2,243,809.5 ⇒ 差几乎全在 U 残差。
**不是未迁 shim 槽**（D 体内未迁槽站点=0；12 槽壳只跑 3,929 次，占 0.68%）。最大来源 = **D 体非局部出口 HANDOFF**：
静态最大类是跨分量 `jmp`/`jcc`/fallthrough（1,822 处：jcc 1,251 + 内联 571；目标 1,340 D root / 482 非 root），其次动态调用 254 处。
**下一批**：D 体静态跨分量 `jmp`/`jcc`/fallthrough → 同帧真转移（D root 直调 `@g_<t>_s`；非 root/U 复用 `@lift_call_guest`）；
钩子 / 动态目标 / 分量外 call-resume 继续 HANDOFF。风险：宿主栈深度（不能保证 `musttail`）、`%ret_ea`/ESP 语义、split=8 跨 part 可见性。
目标：10 跑中位 `table lookups` ≤ OFF×1.10（≈2.47M）；残差由新增 `handoff_dyn + handoff_resume + 钩子` 计数解释。
**设计要点（`.tmp/tail/design.md`）**：`musttail` **不可达**（每 root 名义类型 `%g_<EA>_in/out`，签名不同；统一类型是后续）；
**环闸口**：跨分量 `jmp`/`jcc`/fallthrough 的 D-root 边图里有 **19 个非平凡 SCC / 69 节点 / 81 站点** ⇒ 这些**保留 HANDOFF**（否则无界宿主递归）；
现有 `lift_tick_host` 没有深度探针（对 D→D 嵌套是盲的）；**非 root 尾转必须写 `canonical.eip`**（status 0 ⇒ `%ret_ea`，HANDOFF ⇒ next）；
split 无需开关（选中的 D root 全在 part 0；加同 part 断言）。分步：S1 handoff 来源记账 → S2 D-root 尾转 + 环闸口 → S3 非 root/U 复用 `@lift_call_guest`。

## 尾转 S1–S3 已落（`c9ba7df5` / `fdf31d03` / `74b4b3bb`，2026-12-14）

HANDOFF 来源分类 + 计数 → D-root 跨分量 `jmp`/`jcc`/fallthrough 尾转（1,259 处）+ SCC 环闸口（19 SCC/69 节点/81 站点）→
非 root/U 尾转（482 处）复用 `@lift_call_guest` + 写 `canonical.eip`。三步 ON 全闭包都绿；
`table lookups` 3,400,948 → **2,452,255**（OFF 2,243,809.5；达到 ≤OFF×1.10）。动态 `cycle-keep=39,451`（81 站点是热的）。
守卫 `tools/test/tail-handoff.test.mjs`（环闸口/重装/`canonical.eip` 三处变异实测红）。
**用户裁决**：同函数内的 jmp/jcc/fallthrough 是 goto，**不该按尾调用模拟** ⇒ 根因是闭包把函数切碎，另立
`REQ-01M9TDEF4TFXSVFTRVEMNKVMTM`（闭包 root 集合不切碎 guest 函数）。S1–S3 代码保留给真跨函数尾跳。

## 未决 / 下一步

- **D-ABI 默认开 / gate 去留**：gate 带不带都绿、已不是正确性必需（保留代价 `.ll +2.19%` / `.o +5.57%` / `dylib +1.94%`）；收益待静默重测。
- `split=8` 形状工作、`REQ-01M9SD822EK0PFE2X08YWET57S`（12 处旧路回调）仍在。
