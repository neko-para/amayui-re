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
  `and reg,~1` 全库 5 处全是 bool→1/2；`or reg,1` 10 处全是堆链位。本引擎的"启用标记"是**第二张掩码表**，不是指针低位。
- **发射点**：`aot_run.cpp` 的 `lookup → DecodeError`；打的是 `cpu_.eip` = **上一块 / 上一次 shim / 上一次 `lift_dyn`
  交回的 `next`**；`lookup` 是精确 EA 哈希 ⇒ 块中部 EA **必然** miss。`lift_dyn` 未命中**原样返回 EA**
  ⇒ 这是最可能的入口。

## 结论

**state（guest 状态在此之前已被写坏），不是 coverage。** 判据三条：不是常量（0 命中）、不是确定 CFG 边
（`loc_419261` = 0、该族跳转表 0 个；对照 BUG-40 的 `0x479050` 恰是 `jl` 目标）、不是生成物常量返回
（1,091 个 `ret const` 里没有它）。`detail` 里那句"closure 缺这一行？"在本例**是误导**。

⇒ 这条停点是**症状**；真因在更早的某处写坏了内存/栈（`0x419261` 最可能是"被当作 EA 的坏值"）。

## 下一次复现要采什么（⛔ 不改产品语义）

- **用户二进制 `out-user` 采不到**：`LIFT_DEV_CONTROL=OFF` / `LIFT_INSTRUMENT=OFF` / `LIFT_WATCH_BUILD=OFF`
  ⇒ 无 `--until` / `--max-insns` / `--control-root`，`--profile` / `--frame-log` 会 **exit 2**，`LIFT_WATCH` 不编。
  可用只有 `--log-level info`（`table:` 的 hits/misses）、`--max-frames`、`--dump-frame`、`--plugin-profile`。
- **最值钱的一步**：用**三项全 ON 的 `out/`** 跑同一 argv + `--until 0x419261` —— 它能在 **lookup 之前**停，
  把崩点变成断点，`emu-ctl sample` 直接给出**脚本身份 + 脚本位置**（"错子页面"的现场读数），**不用改一行代码**。
- 若仍要"崩了就自证"：在 `LIFT_INSTRUMENT` 档加一个"最近 N 次 `next` + 来源（lifted / shim / dyn）"环，
  在 `DecodeError` 一次性打出（产品档零成本、不进产品语义）。
- 决定性读数：停点那一刻读 `[[T_Command]+0xA52F4]`（`T_Command` 指针由 `--skip-logo --log-level info` 打印）
  ⇒ 是 `0x419261` 则表项被写坏（`LIFT_WATCH` 点名写者）；仍是 `0x419260` 则"handler+1"只是形状巧合。

## 未做

- 没有复现（用户侧不可复现；本轮只读，未跑）。
- 真因未定位（需要上面那条 `--until` / `LIFT_WATCH` 读数）。
- 与本单**无关**但同批查出的一个真缺口 → `REQ-01M9SM32AQCZFMQ8GX2E3V1ETH`（6 个 `ret i32 <常量>` 不在派发表、
  `--verify-split` 判据 5 扫不到）。
