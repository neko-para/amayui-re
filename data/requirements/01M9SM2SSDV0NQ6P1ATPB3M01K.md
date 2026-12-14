# 🐞S2 decode-error @ 0x00419261（sub_419260+1）：不是闭包缺口，是 guest 状态已被写坏（不可复现）

- id: REQ-01M9SM2SSDV0NQ6P1ATPB3M01K
- type: bug
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- repro: corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst#00419261
- severity: S2
- tags: [emulator-lift, aot, state]

## 症状（2026-12-14 · 用户 `out-user` 自建运行，带 `alchemy-helper` + `--cursor-warp`）

```
stop : decode-error @ eip=00419261（非正常结局） — EA 00419261 既不在派发表里（closure 缺这一行？）
       也不是 shim 桩 EA ⇒ 响亮停（表 35345 项）
```
**用户复现不了**；同一次运行里 `alchemy-helper` 还出现了"跳到错误子页面"。

## 已核事实（2026-12-14 只读审计，`.tmp/ea419261/plan.md`）

- `0x00419261` = `sub_419260` 的**第二条指令**（`push esi` / `mov esi, ecx`），是**合法指令边界**；但整份 PE 里
  **0 命中**（32 位小端全镜像扫：`0x00419260` 只有 1 处 = `0x416470` 的立即数，`0x00419261` = 0）；也没有
  `offset sub_X+1` / `lea reg, sub_X` 写法，`loc_419261` 标签 0 ⇒ **不是常量、不是任何分支/跳表目标**。
- `sub_419260` 是**脚本 VM opcode `0x96` 的 handler**：`Command` 构造器把 0x400 项分派表装进 `+0xA509C`
  （`0x96*4 = 0xA52F4`）；该槽**唯一写点** = `0x416470` 的 plain `offset sub_419260`；真读者是 3 处
  `mov reg,[esi+eax*4+0A509C]; call reg`，**没有掩码/移位/加一**；重填写路径（`0x41795A..`）按 `0xA30D8` 的掩码表
  把不匹配槽换回默认 `0x418E30`，`mask[0x96]=0xA3330` 无字面写 ⇒ **该槽恒 `0x419260`**。
- **不是闭包缺口**：`0x419260` / `0x419290` 都在派发表里（`lift_table.inc`；`^LIFT_AOT_ENTRY` = **35,345**，
  与"表 35345 项"逐字对上）；`closure.txt` 只是输入种子（3,376 根，不含 `0x419260`）。
- **PMF/低位标记假设被反证**：365,102 条指令 / 3,069 个间接 `call/jmp` / **0** 个"前 4 条内有去标记"；
  `and reg,~1` 全库 5 处全是 bool→1/2；`or reg,1` 10 处全是堆链位。
- **发射点**：`aot_run.cpp` 的 `lookup → DecodeError`；打的是 `cpu_.eip` = **上一块 / 上一次 shim / 上一次 `lift_dyn`
  交回的 `next`**；`lookup` 是精确 EA 哈希 ⇒ 块中部 EA **必然** miss。`lift_dyn` 未命中**原样返回 EA**。

## 结论

**state（guest 状态在此之前已被写坏），不是 coverage。** 判据三条：不是常量（0 命中）、不是确定 CFG 边
（`loc_419261` = 0、该族跳转表 0 个；对照 BUG-40 的 `0x479050` 恰是 `jl` 目标）、不是生成物常量返回
（1,091 个 `ret const` 里没有它）。`detail` 里那句"closure 缺这一行？"在本例**是误导**。

## 诊断面已就绪（`ebe3bced`，2026-12-14）

**下一次它一发生，产品构建自己会把现场打出来**（⛔ 不需要 `--until` / debugger / instrumented 构建）：

- **派发环**：`AMAYUI_DISPATCH_RING`（缺省 **ON**、N=32、`=0` 关），记最近 32 次派发的 `{EA, src}`，
  `src ∈ {lifted, shim, lift_dyn, other}`；在 `AotHost::run` 的 `cpu_.eip = ea` 旁（2 store + 索引自增）。
- **decode-error 时一次性 dump**（7 段）：头行 · 环 · **最近表项**（`tableNeighbors` 二分，指出"落在哪两块之间"）·
  最后一个 shim（`module!name` + 交回的 EA）· `[0x0055E1BC]` 与 `[engine+0xA52F4]`（opcode 0x96 handler 槽）·
  guest 栈 32 words + ebp 链 · `lift_dyn` lookups/misses。同一个 dump 也挂到 `kProtoNotDispatched` 那类停点。
- **成本**：boot-240 环开/关各 3 趟（+3 对）：中位 2.47 vs 2.40 s（+2.9%），逐对差值符号 3/3 但**在噪声内**
  （本机 <5% 不可分辨）⇒ 不声称 0 成本、也不因此关掉。
- **人造停点验过**（dev 档注入 `0x419261`，`.tmp/disp-diag/report.md` §3）：表 35,345 项、环里 `src=lift_dyn` 真的出现、
  最近表项 `00419260 / 00419290`、**`[engine+0xA52F4] = 00419260`（槽没被写坏）**、最后一个 shim
  `kernel32!GlobalAlloc → 00414DC2`、栈与 ebp 链完整。⚠ 那是**人造**停点 ⇒ 它的 `src=other` / `insns` **不是**事故现场。

## 还缺什么

- **真实事故的一次复现**（现在只需要用户重跑 `out-user` 的新构建；出事故就会带诊断）。
- 两条判读规则：① 环里坏 EA 的 `src` 是谁交的（`lifted` 块 / `shim` / `lift_dyn` / `other`）；
  ② `[engine+0xA52F4]` 是不是 `0x419260`（不是 ⇒ handler 槽被写坏，写者可用 `LIFT_WATCH` 抓）。

## 未做

- 真因未定位（需要一次带诊断的复现）。
- 与本单无关但同批查出：`REQ-01M9SM32AQCZFMQ8GX2E3V1ETH`（6 个 `ret i32 <常量>` 不在表）、
  `REQ-01M9SRSGSKGHVAFZGDDV0GTJV5`（`lift-abi-shape` 基线 2 条红）。
