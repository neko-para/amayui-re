# v13 目标态：单一 ABI / 无遗留 U 体 / 无冗余运行时判定 / 清除渐进接入成本（诊断性脚手架保留）

- id: REQ-01M9TJXABC4XETHZWK6X9H229J
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- tags: [emulator-lift, aot, target-state]

## 收什么

**用户 2026-12-14 裁决**：本次 v13 重构是**目标状态**（不是测试/试验性质）。最终：
- 不存在任何"非新模型"的遗留函数（U-ABI 体 / `@lift_old_<root>` / `lift_cc_<root>` 旧 wrapper / 旧 shim 叶子…）；
- 运行时不再按 kind 分派（`@lift_enter` switch · `pd_old` · `uCallCallee` gate）；诊断/入口判据面（`@lookup_entry.kind`、`lift_entry_miss`、`lift_proto_sync_not_dabi`、响亮停点名 EA）按 2026-12-14 后裁保留；
- **每个函数的 ABI 唯一确定**（没有"这一只按 D 还是按 U"的编译期/运行期二义）；
- **所有渐进接入的成本清除**：`shimShellMigrated` 显式槽清单、`--proto-dabi*` 选择 / skip 探测、gate + old body 发射、`--proto-dabi-skip-unsupported` 等。

⛔ 因此"冻结为实验档 / 维持 OFF 默认"不是选项；当前所有渐进脚手架都是**待清除的债**，不是设计。

## 现状盘点（2026-12-16 更新；目标态差距）

1. **两套 ABI 并存**：D-ABI（`%g_<EA>_in/out`、`@g_<EA>_s`、D wrapper/thunk）与 U-ABI（`@lift_cc_<root>` 返回 i32）；
   闭包档里**每个** D 分量还发一份 U 旧体（`has_old_body_ = dabi_ && dabi_closure_`，`lift_gen_emit.cpp:2149-2152`；
   wrapper `pd_old → @lift_old_<root>`，`10878-10888`）。
2. **运行时 ABI 判定**：`@lookup_entry` 返回 `{kind, fn}`（kind 0=D / 1=U / -1=miss，`lift_gen_emit.cpp:10309-10340`）；
   `@lift_enter` 按 kind switch；`@lift_entry_miss`；同步调用入口 `@lookup_entry.kind != 0` ⇒ `lift_proto_sync_not_dabi`（`lift_abi.cpp:1524`）。
3. **渐进脚手架**：`shimShellMigrated` 显式 308 槽清单（B2 余 + B5b 后；B5a `EnumSystemLocalesA` / `D3DXLoadMeshHierarchyFromXInMemory` 2 槽未入；C3 删清单前）⇒ 当前 S5 call site 0；
   `--proto-dabi` / `--proto-dabi-file` / `--proto-dabi-skip-unsupported` / `_SKIP`；(U→D) gate `9edc7aef` + old body。
4. **覆盖缺口（全 D 之前必须补）**：目标模式（C1b-2+3，`84d79d19`）全分量 target-D **8,327/0**（8,327 D roots + 4 U 例外 168 entries；表 8,495）；旧 ON selection 仍 1,327/5（S5 0）。目标 IR 8 份 **333,704,171 B** / **max-part 41,737,590 B**（超 30 MiB cap，待裁决）；boot-240 停 **`0x0050C764`**（`@lift_entry_miss kind=3`，C1a N0 static-tail，待裁决）；`--verify-split`/`lift-aot-split-manifest` 仅因 cap 红。
   `timeGetTime`/`PeekMessageA` 的 direct 叶子按 2026-12-14 复核已不影响壳迁移）。
5. **U-ABI 的 shim 面**：`@lift_shim_import` / `@lift_shim_reg` / `@lift_clock_ms_direct` / `@lift_peek_direct` / `@lift_dyn` 等；
   目标态要么删，要么并入新模型。

## 收口判据

- 生成物里除 4 个 U 例外组件（4 组件 / 168 entry）外**不再有** `@lift_old_` / `@lift_cc_` 旧 ABI 体；`@lift_enter` 删除，`@lookup_entry` / `lift_entry_miss` 保留为入口判据与诊断；
- `shimShellMigrated` 清单、skip 探测、`--proto-dabi*` 开关消失（D 是正常组件唯一 ABI；4 U 例外保留）；
- entry 缩表（D roots 8,327 + 4 U 例外 168 entry = 8,495；**不 promotion**，`N_promoted=0`；外部非 root entry 命中按未知 EA 响亮停）与 boot-240 + SAVE10 指纹绿；A/B 不劣（效率是本轮的真实目标）。

## 顺序（建议）

1. **补覆盖**（fs/gs ✓ · x87 ✓ · div/idiv · atomic · S5 站点 · 全部 shim 槽）；2. **删旧体 / 旧 wrapper / 运行时 kind 判定**；
3. **删 flags / 清单 / 探测**；4. 指纹 + A/B 复核。

## 已裁决（父级照此排活）

- 目标态 = 正常组件单一 ABI（4 个 U 例外组件保留），无遗留运行时判定 / 渐进成本；⛔ 不冻结、⛔ 不以"实验档"收尾。
- gate `9edc7aef` 归入"渐进脚手架"：**目标态必须删**；在 U-ABI 还在期间保留（撤掉会让 U→D in-frame 走 `lift_cc_ → pd_go`，
  旧闭包结构流量 13×；见 `.tmp/measure/report.md`）；是否提前删由测量（gate A/B）与本单进度决定。
- 壳迁移清单（`shimShellMigrated`）是临时显式清单：**目标态 = 全部站点真调用**；逐个槽先入单只是过渡。

## 追加裁决（2026-12-14 晚，用户）

- **脚手架去留的判据是"会不会影响后续开发时查问题"**，不是"能不能现在测"：
  为渐进推进期 crash 提供**堆栈/溯源**的东西（响亮停并点名 EA、`@lookup_entry.kind` 入口判据、`lift_entry_miss`、
  `lift_proto_sync_not_dabi` 这类诊断面）**保留**；⛔ 不要为了墙钟测量去移除必要的诊断工具。
  要删的仍是"纯过渡、且删了不影响定位"的（如 `@lift_enter`→`@lookup_entry` 在 wrapper 里那次**冗余**查询——它不提供任何诊断）。
- **测量暂停**：用户 2026-12-14 裁定 —— 当前中间态在理论上比 OFF **更糟**（见下），所以先不测；`measure3` 已取消
  （代理被停，工作树/`out` 已确认干净：OFF / split=8）。等临时成本清掉、理论不劣后再测；结构计数仍可当进度尺。
  · 账：新闭包 ON `table lookups 1,749,554` = **739,216 个 D 入口**（`dispatches`）+ 1,010,338 U 入口；OFF 1,832,237 入口。
    净省 82,683 个入口，却把 739,216 个入口换成带**入口链**的 D 入口（wrapper 判 ea + 9 槽 cpu→state 拷贝 + `lift_proto_host`
    + `@lift_enter` → `@lookup_entry`(797 项 switch) → thunk(9 load + call + 9 store) → status 分支 → 9 槽写回）。
    要打平，入口附加成本须 < 82,683/739,216 ≈ **11%** 的 U 入口成本 ⇒ 现在测只会测到"脚手架拖慢"。
  · 已真实存在的收益（但量级压不过）：`d2d-calls=77,970`、92 个尾转站点、`shim-shell=3,917`、净省 82,683 入口。
- **`timeGetTime` / `PeekMessageA`**：`lift_iat.h` 的"快速路径排除"注释**过时**（trampoline 快分支 2026-12-10 已删）；
  `shim_shell_slots`（D 体）与 `clock_direct_sites`/`peek_direct_imports`（U 体直呼叶子）互相独立
  （`lift_gen.cpp:4860-4875` vs `4942/4972`）⇒ 把槽迁进壳**不改 `clock_fast`/`peek_fast`**。壳清单是临时显式清单；
  目标 = 全 310 槽真调用、清单消失。（`timeGetTime` 的 U 体寄存器来源站点仍走 `@lift_clock_ms_direct`。）
- **D 入口链的可删项**（父级已核，未派实现）：wrapper 已判 `ea == root` ⇒ 那次 `@lift_enter→@lookup_entry(ea)→kind 0→@g_<root>`
  与直接 `call @g_<root>(host, mem, ret_ea)` 等价，属**冗余查询**（不是诊断）；9 槽拷贝属 canonical 模型（要等全 D / 改状态模型）。
  ⚠ 用户 2026-12-14："不要继续研究" ⇒ 设计审计 `entry-slim-design` 已停，不再派研究。

## 进展（2026-12-16）

- **U1 fs/gs done（`3e2f3ef7`）**：D 体 `%host → HostCtx.cpu → X86`；ON split=8 `specialized=1003 skipped=329`、fs/gs 234→0、`0x45EAC0` 成为 D 入口（kind 0）；实测 `max-part=21,376,838 B` ⇒ 固定上限 **22 MiB**（两处同步，split 仍 8）；boot-240/SAVE10 指纹不变。工作稿 `docs/03-emulator/v13/u1-fsgs/`。
- **U2 font done（`cc196e82`，`REQ-01M9XA3KMC66B6TG4GBM2S1SGJ`）**：`EnumFontFamiliesExA` 同步；boot-240 `sync-call=18/18/0`、SAVE10 `60/60/0`、指纹不变；`0x45F6C0` 仍 S5 skip。工作稿 `docs/03-emulator/v13/u2-font/`。
- **sync-SEH done（`62aa5dcc`，`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`）**：sync 帧按 depth 保留整链到哨兵 / run reset；SEH 后回哨兵命名 Trap（用户裁决：SEH 仅退出路径、接受显式差异）；`sync-call` 489 / `seh-boundary` 206 checks；boot/SAVE 指纹不变。工作稿 `docs/03-emulator/v13/sync-seh/`。
- **x87 done（2026-12-16，`09ecdfb8`；前置 `00083d14` / `fcadda5d` / `c254420d`；cap `39c1b7cf`）**：ON `1144/188`、x87 桶 0、ON max-part `23,779,047 B`；boot-240 / SAVE10 指纹不变；C2-8 已折进 C1b；C2-misc 设计复审 NO-GO（C2-1..7 修后可分批）。
- **C1b-1 done（`6e666146`）/ C2-S5 B1 done（`465a78c3`）/ C2-1 done（`c4b692e3`）**：C1 policy + Local 诊断（`local-non-root=0` gate PASS，C1b-2+3 仍待 C2-1..7）；B1 六槽入壳（ON `1,152/180`、S5 104、max-part `23,826,809 B`，ON 实际调用 4/6 槽）；C2-1 删 Packed/segment D 门（ON `1,160/172`、max-part `23,855,092 B`，boot/SAVE 指纹一致；旧首因迁移 SSE/S5）；C2-2 canonical 四站点 9 槽 spill/reload + rep/shld bugfix `725fb214`（ON D 集不变 `1,160/172`、max-part `23,854,160 B`；43 个 cmpxchg 实为 lock → atomic 5；语义覆盖限定到 probe/target-D 级）。 C2-6 D-D canonical（`5f36a64e`；ON `1,175/157`、max `24,026,732 B`；D-D 桶 52/17→0；C2-7 后目标 D 时 `0x40CD10` 走 D→D、intrinsic `0x4E74B0` eligible）。 C2-3 D halt/div-idiv（`b8fa66a8`；ON `1,204/128`、max `24,297,956 B`；div/idiv 131/37→0，106/29 eligible + 25/8 S5）。 C2-4 atomic（`dd41d458`；ON `1,208/124`、max `24,315,508 B`；atomic 182/5→0，153/4 eligible + 29/1 S5，实际 ON 仅 +4 closure）。 C2-5 SSE（`4f798565`；ON `1,210/122`、max `24,331,667 B`；SSE 7/2→0 全 eligible，实际 ON 仅 +2 closure）。 C2-7 intrinsic（`ad2cb2ca`；ON `1,211/121`、max `24,333,530 B`；intrinsic 1/1→0，实际 ON +1 closure；C2-misc 收口）。 C2-S5 B2a（`ddd68251`；ON `1,251/81`、max `24,639,899 B`；S5 全量 493→266、control 116→76；B2b 余 44 槽未做）。 C2-S5 B2b（`642f3166`；ON `1,275/57`、max `24,796,317 B`；S5 123/52；B2 余 12/8 CreateFontIndirectA，B5b 壳 SEH 未决）。 C2-S5 B3（`373ad60f`；ON `1,309/23`、max `25,779,687 B`；S5 49/18；B4 31/B5b 4/B6 2）。 C2-S5 B4（`03abd911`；ON `1,317/15`、max `25,941,648 B`；S5 18/10；B2 12/B5b 4/B6 2）。 C2-S5 B6（`7bfbeaef`；ON `1,317/15`、max `25,941,248 B`；S5 16/10；B2 12/B5b 4/B6 0；B2/B5b 等壳 SEH 决定）。 C2-S5 SEH 政策 + B2 余/B5b（`d5b109ee`；用户 2026-12-16 裁决 font Seh→`shimAbort`、已知 SEH 仅 WndProc + `RaiseException`/`RtlUnwind`、其余 abort、不做 in-place pump；`shimShellMigrated` 305→308；全量 8,321/10（target-D 8,319/8，S5 0）、control 1,327/5（S5 0）；ON `1,327/5`、max `26,142,050 B`；boot/SAVE 指纹一致、raise=0；新守卫 `seh-policy-shape`；B5a P2/P4 与 C3 未做；C1b-2+3 的 S5 前置满足）。 **C1b-2+3（`84d79d19`）**：目标模式 / 8,327 D / 8,495 表行 / 旧符号 0；target-D 8,327/0；ON/OFF `.ll` 逐字节相同；目标 IR 333,704,171 B / max 41,737,590 B 超 cap；boot 停 0x50C764；未独立复审，两项待用户裁决。
- 仍 open：其余回调生产者（DispatchMessageA OFF fallback / DDraw / dshow / mesh / winmm / locale）——用户 2026-12-16 已裁按目标形式（全 D ABI；允许破坏性改动）推进，不设计临时兼容；设计/复审在 `.tmp/v13-cb-target`（待入库）。fs/gs LEA/rep-string 另单 `REQ-01M9X80AARHHXPTKR15KGSPVD0`。
