# C2 · D-ABI 覆盖补齐（按类：x87 / S5 槽 / div / 其余小类）

- id: REQ-01M9YK0T409YE03WTSVTEVYPXC
- type: req
- status: doing
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- tags: [emulator-lift, aot, coverage]

## 收什么

v13 目标态的「补覆盖」阶段：把 T0 全分量探针下的非例外 skip 分量按类别补齐（x87 / S5 槽 / div / atomic / D-D canonical / SSE·packed / 其余入口形状），每类只补通用能力、⛔ 不按 EA 开特例；目标是把目标形状的 D 覆盖闭合，为 C3 删过渡面与最终 boot/SAVE 做前置。

## 现状（T0 首失败读数；x87 后的当前值见进展）

- 全量 8,331 components：D eligible=6,839 / skipped=1,492；扣掉 4 个 U 例外后目标口径 6,837 / 1,490（8,327 分量）。
- skip 直方图：S5 561 · x87 560 · atomic 139 · div/idiv 107 · cmpxchg 43 · D-D canonical 35 · packed 32 · SSE 5 · direct-call resume 4 · host hook 2 · segment 2 · closure-register 1 · intrinsic 1。
- 与 C1/C3 关系：C1 入口模型与 C2 覆盖可并行准备；C2 闭合前目标形状不能最终生成/boot（C1b 缩表后非 D 非例外分量没有 U 体可退）。

## 进展（2026-12-16）

- **C2-x87 done**（`09ecdfb8`；前置修复 `00083d14` / `fcadda5d` / `c254420d`；cap `39c1b7cf`）：ON split=8 `specialized=1144 skipped=188`，x87 原因桶 0；ON max-part `23,779,047 B`；boot-240 / SAVE10 指纹不变（`sync-call 18/18/0`、`60/60/0`）；OFF 已还原。
- **C2-misc 设计复审 NO-GO**（`.tmp/v13-c2/misc-design-review.md`）：C2-1..7 修 P0/P1 后可分批；**C2-8 移出 C2-misc、折进 C1b 的外部非 root 停站点**（`GenStructure` 不加 data-range 信号）；C2 余 365 按 C2-1 → C2-2 → C2-6 → C2-3 → C2-4 → C2-5 → C2-7。C2-2/3 的 P0 已写入子单。
- **C2-1 done（`c4b692e3`）**：Packed/segment D 门删除（共享 `%cpu` prelude 未变）；`proto-c2-state-lifted` 37 checks；全量 `7,510/821`、control `1,160/172`；ON max-part `23,855,092 B`、boot/SAVE 指纹一致；旧 packed 2/1→SSE、segment 2/1→S5（首失败迁移）。
- **C2-2 canonical（`bd263c7c`）+ rep/shld bug fix（`725fb214`）**：四站点 9 槽 spill/reload + 三门删除；全量 7,511/820、control 1,160/172 不变；43 个 cmpxchg 首因全为 lock → atomic（139→182）；ON D 集不变、bug fix 改 9 root/15 函数（max 23,854,160）。两个既有 bug 单已 done（verify CTest `proto-c2-midblock-lifted`）；语义覆盖限定到 probe/target-D 级；C2-4 仍需改 C2-2 guard 的 atomic 断言。
- **C2-6 done（`5f36a64e`）**：D-D touched fail 删除，判据 = `loadReg` 当前值-or-fail；全量 7,561/770、control 1,175/157；D-D canonical 52/17→0；ON 1,175/157、max 24,026,732。`0x40CD10` 的 `_memcpy` 在 C2-7 后目标 D 时走 D→D、0x4E74B0 eligible；C1b 交接 guard 不锁 direct-call resume。
- **C2-3 done（`b8fa66a8`）**：`emitProtoHaltExit` + div/idiv closure D；全量 7,667/664、control 1,204/128；div/idiv 131/37→0（106/29 eligible + 25/8 S5）；ON 1,204/128、max 24,297,956；boot/SAVE 指纹一致。D-only EFLAGS 表不改 U/OFF；C2-4/5 需同步 halt/full-flag 守卫；C2-4/5 后由后续批次关闭；C2-7 已落地。
- **C2-4 done（`dd41d458`）**：atomic 门 closure-only + D gate/helper；全量 7,820/511、control 1,208/124；atomic 182/5→0（153/4 eligible + 29/1 S5）；实际 ON 只 +4 closure root；ON 1,208/124、max 24,315,508；U/`lift-atomic-inline` 不变。C2-5 SSE 7/2（C2-5 已落地）、C2-7 intrinsic 1（C2-7 已落地）。
- **C2-5 done（`4f798565`）**：SSE 门 closure-only + D 对齐分支/helper/XMM/full-flag；全量 7,827/504、control 1,210/122；SSE 7/2→0 全 eligible；实际 ON 只 +2 closure root；ON 1,210/122、max 24,331,667；U/OFF 不变。C2-7 intrinsic 1、S5 493/116 仍 open。
- **C2-7 done（`ad2cb2ca`）**：intrinsic `_memcpy` D 根入口（closure-only）；全量 7,828/503、control 1,211/121；intrinsic 1/1→0；ON 1,211/121、max 24,333,530；实际 ON +1 closure root；0x40CD10 目标 D 时 D→D。**C2-misc C2-1..7 全部落地并收口**；C2 parent 仍 doing，剩 S5 B2-B6/C1b-2+3；C2-8/C1b 入口未解锁。
- **C2-S5 B2b done（`642f3166`）**：B2 余 43 槽（排除 CreateFontIndirectA）；全量 8,198/133（S5 123）、control 1,275/57（S5 52）；B2 只余 CreateFontIndirectA 的 12/8 首因根；ON 1,275/57、max 24,796,317、boot/SAVE 指纹一致；B3/B4/B5b/B6 仍 open，B5b 壳 SEH 出口/B2 12 未决。
- **C2-S5 B3 done（`373ad60f`）**：121 槽入壳（141→262）；全量 8,272/59（S5 49）、control 1,309/23（S5 18）；B3 首因 75/34→0（0x413DD0 转 B4）；ON 1,309/23、max 25,779,687；剩余 S5 B2 12/B4 31/B5b 4/B6 2；B5a 0（P2/P4）；B4/B5b/B6 仍 open。
- **C2-S5 B4 done（`03abd911`）**：36 stub 槽入壳（262→298）；全量 8,303/28（S5 18）、control 1,317/15（S5 10）；B4 首因 31/8→0；ON 1,317/15、max 25,941,648；剩余 S5 B2 12/B5b 4/B6 2；B6 可独立做，B2/B5b 仍等壳 SEH 出口设计。
- **C2-S5 B6 done（`7bfbeaef`）**：7 SCOPE trap 槽入壳（298→305）；shell trap stderr 点 `module!name`、`stop_why` 不变；新 `proto-shim-unimplemented-loud` 88 checks；全量 8,305/26（S5 16）、control 1,317/15（S5 10）；B6 首因 2→0；ON 1,317/15、max 25,941,248；剩余 S5 B2 12/B5b 4、B5a 0；C3 未做。B2/B5b 等壳 SEH 出口决定，C1b-2+3 仍不能开始。
- **C2-S5 SEH 政策 + B2 余/B5b done（`d5b109ee`）**：用户 2026-12-16 裁决（font 回调 Seh 不是已知业务路径 ⇒ `shimAbort`；已知 SEH 仅 WndProc + `RaiseException` / `RtlUnwind`，其余 SEH abort；不做 in-place pump）；`shimShellMigrated` 305→308（`CreateFontIndirectA` + `RaiseException` + `RtlUnwind`）、新 pure 守卫 `seh-policy-shape`；全量 **8,321/10**（S5 0）、control **1,327/5**（S5 0）、ON 1,327/5、max 26,142,050 B；boot/SAVE 指纹一致、raise=0；**B5a（P2/P4）、C3 仍未做**；C1b-2+3 的 S5 前置已满足。
- **C1b-2+3 代码（`84d79d19`，未独立复审）**：目标模式默认；target-D 8,327/0、表 8,495；目标 IR 333,704,171 B / max 41,737,590 B 超 30 MiB cap；boot 停 0x50C764（non-root static-tail）；两项待用户裁决，见 C1b 单与 `docs/03-emulator/v13/c1-entry/c1b/handoff.md`。
- **C2-S5 B1 done（`465a78c3`）**：六槽入壳；ON control `1,152/180`（S5 104）、全分量 `7,470/861`（S5 435）；ON max-part `23,826,809 B`；boot-240/SAVE10 指纹一致；ON 实际调用 B1 的 4/6 槽（另 2 个等 C3）。
- **C2-S5 B2a done（`ddd68251`）**：44 槽入壳（B2 共 88，B2a 第一批）；全量 8,055/276（S5 266）、control 1,251/81（S5 76）；B2a 首因 269/55 中 227/40 eligible、42/15 仍 S5；ON 1,251/81、max 24,639,899、boot/SAVE 指纹一致、+40 closure root；`PeekMessageA`/`EnumFontFamiliesExA` ON 仅定义无调用点；B2b 余 44 槽、B3/B4/B5/B6 与 SEH 壳依赖仍 open。
- **30 MiB cap**（`39c1b7cf`）：C2 每批仍实测 `--verify-split`；超限停下交用户。

## 判据（每类子节点各自收口）

- 该类在探针里的 skip 原因桶下降/归零；`eligible+skipped==requested` 且无静默丢行（读数是报告，不作永久断言）。
- 该类通用机制的源码形状守卫 + 合成夹具（改动前红、改动后绿）；按 AGENTS §18 只跑改动面具名用例。
- 不动的边界：`aot/closure.txt`、4 个 U 例外、回调专用根/选择清单、`--proto-dabi*` 选型语义（C3 才删）。

## 子节点

- 见派生（C2-x87 / C2-S5 / C2-其余 等）；子节点只收一类失效方式，不跨类打包。
