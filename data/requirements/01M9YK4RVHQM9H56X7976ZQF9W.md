# C2-misc · D 覆盖其余类（div/atomic/SSE/packed/segment/D-D/intrinsic）

- id: REQ-01M9YK4RVHQM9H56X7976ZQF9W
- type: req
- status: done
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- done_reason: C2-1..7 全部落地（c4b692e3/bd263c7c+725fb214/5f36a64e/b8fa66a8/dd41d458/4f798565/ad2cb2ca；C2-2 含 string-shld bug 修复）。验证：proto-c2-{state,midblock,dcall,halt,atomic,sse,intrinsic}-lifted 与 C2-1..7 守卫；全量 7,828/503、control 1,211/121、ON 1,211/121、max-part 24,333,530 B。剩余 skip：S5 493/116（C2-S5 B2-B6）、direct-call 6（C2-8，C1b）、host-hook 2（政策 U）、other 2（C2 外待归类）。C2 parent 仍 doing；C1b-2+3 未解锁。
- tags: [emulator-lift, aot, coverage]

## 收什么

补齐除 x87 / S5 之外的 D 覆盖类：div/idiv、atomic RMW、cmpxchg、D-D canonical、MMX/SSE packed、SSE、segment、closure-register、intrinsic `_memcpy`。每类只补通用 D 体能力或修过宽判据，⛔ 不按 EA 开特例。**direct-call / data-range resume 4 项移出本单、折进 C1b 的外部非 root 停站点**（⛔ 不设 data-range 特例，`GenStructure` 不加信号；C2 收口不再包含这 4 项）。

## 现状（T0 首失败口径，按 2026-12-16 设计复审修正）

- T0 全分量 `1,492` skip − x87 `560` − S5 `561` − host-hook `2` = `369`；移出 direct-call resume `4` 后本单 **365** = atomic 139 + div/idiv 107 + cmpxchg 43 + D-D 35 + packed 32 + SSE 5 + segment 2 + closure-register 1 + intrinsic 1。首失败口径：修一类后根会落到下一类；验收看最终 skip 集合，不拿 365/1,490 当独立缺陷数。
- 根因：4 个通用 D 能力（`%host→HostCtx.cpu` 状态访问、mid-block canonical、D halt、D 形态 intrinsic 根入口）+ D-D 过宽判据；**intrinsic 是入口能力，不是纯门修正**；`cmpxchg 43` 混有 `lock cmpxchg`（如 `0x4EACA0`），删门后会落到 C2-4；ON SSE 根是 `0x50637E`（`0x4F111F` 是 `_memcpy` chunk）；`0x418CC0` 是 closure-root，ON 首因是 S5/B resume。`%cpu` 共享 flag owner 是 x87 已落的 `dabi_cpu_needed_` / `noteDabiCpuUse()`，C2-1 复用、不另造。
- 只读设计：`.tmp/v13-c2/misc-analysis.md`；独立设计复审：`.tmp/v13-c2/misc-design-review.md`（**NO-GO**；C2-1..7 修 P0/P1 后可分批，C2-8 硬冲突移出）。

## 批次（父级按复审调整）

| 批 | 内容 | 覆盖上限 | 依赖 / 关键修法 |
|---|---|---:|---|
| C2-1 | D 状态访问底座 + segment/packed 去门 | 34 | 复用 x87 共享 flag/prelude；`emitString::noteWriteAt` 已由 x87 置位；同步 `dabi-fsgs` 的段门断言/定位锚 |
| C2-2 | D mid-block canonical（cmpxchg + closure 1；含 latent shift/shld 门） | 44 | **P0**：每个 D invalidate 站点紧前 9 槽全量 spill、invalidate 后立即恢复 9 槽（放在后续 store/flags 之前）；不能只给 `loadReg` 加 lazy reload（块出口/phi/commit 会静默入口值）；保留未 spill fail 与 rep verify 同形检查 |
| C2-6 | D-D canonical 判据修正 | 35 | **先于 C2-3/4/5**（或隔离冷块计数）；删 touched fail，保留 `loadReg` 当前值-or-fail；真实 35 里 `0x40CD10→_memcpy` 还等 C2-7 |
| C2-3 | D halt 出口 + div/idiv | 107 | **P0**：单独 `emitProtoHaltExit(ea,kind)`，⛔ 不能直接内联 `emitProtoStop`（`trapped_`/`pending_ticks_`/store 计数/`put` 会污染）；保存/恢复，按 kind 决定 fault_commit；保留 `halt_labels_` 断言、D 分支不 push；夹具在 halt 站点后留 guest 指令 |
| C2-4 | atomic RMW | 139 | C2-1 + C2-3；RMW 前 gate；main/feeder 放行、其它停 |
| C2-5 | SSE | 5 | C2-1 + C2-2 + C2-3；C2-1 fixture 不含 SSE root；SSE 状态 + 对齐 halt + 恢复 |
| C2-7 | intrinsic `_memcpy` D 根入口 | 1 | **不依赖 C1b-2+3**（不形成环）；D 块状态复位、`used_intrinsic_memcpy`/`llvm.memmove` declare、`aot/intrinsics.txt` 注释 |

- 顺序：**C2-1 → C2-2 → C2-6 → C2-3 → C2-4 → C2-5 → C2-7**。C2-1 可先开工；C2-2 必须先补 P0 恢复；C2-6 提前以隔离 C2-3/4/5 的冷块计数漂移。
- **30 MiB cap**（`39c1b7cf`，用户裁决）：每批实测 `--verify-split`/max-part；超限停下交用户；每批（或每次 ON D 集变化）跑 boot-240/SAVE10 指纹并登记（`sync-call` 数字不作 C2 硬断言）。
- 守卫 owner：x87 guard 只守 x87（`tools/test/dabi-x87.test.mjs` 跨类别门断言已删、SSE 文案计数留给 C2-5）；C2-1 同步 `dabi-fsgs` 段门，C2-5 同步 fail 文案/定位锚；每批自己的源码/夹具断言，不互相改门。
- 红面：改前是构建 target / 生成器非 0（不是 `ctest`）；改后 build + 具名 ctest。新 fixture 顶层 pure、缺 clang/node 77 skip、直接调 `@g_*` 前先 `lift_proto_host`；合成 PE 按字节写。
- 不加 mutation 条目（§5.3 默认）；不跑全量 ctest / A/B。

## 进展（2026-12-16）

- **C2-1 done（`c4b692e3`）**：删 `Op::Packed` 与 `RegClass::Seg` 两个 D 门；共享 `%cpu` prelude/flag 未变；`proto-c2-state-lifted` 4 roots（`mov [mem],ss`、`mov ax,fs`、packed XMM/MMX）运行期 37 checks；`dabi-fsgs` 段门断言更新 + `dabi-c2-state` 源码守卫；5/5 具名 CTest、14/14 node、ledger/CMake 测试通过。
- 读数（B1 后 → C2-1）：全分量 7,470/861 → **7,510/821**；control 1,152/180 → **1,160/172**；packed 首因 42→0（全量）/9→0（control），segment 2→0/1→0；旧 packed 2/1 落到 SSE，旧 segment 2/1 落到 S5（S5 435→437 / 104→105，SSE 5→7 / 1→2）。ON split=8 `specialized=1160 skipped=172`、`max-part=23,855,092 B`、`--verify-split`/verifier 8/8、Apple clang 产品构建通过；boot-240/SAVE10 指纹一致；默认 OFF 8 份逐字节不变。
- 残余：夹具的 segment 是 `mov [mem],ss` + `mov ax,fs`（都是读 segment register；`writeRegValue(Seg)` 的 `mov ss,ax` 只有源码守卫，无运行期用例）；Packed 只代表 `movd` XMM/MMX 状态读写，未覆盖算术/饱和/移位族及 SSE（C2-5）；“34”是 T0 基数，B1 后该桶为 packed 42 + segment 2，按首失败迁移记录，不承诺降幅。

- **C2-2 canonical done（`bd263c7c`）**：新增唯一 `spillAllRegsToCanonical()` / `reloadAllRegsFromCanonical()`，在 shift/shld/cmpxchg/scas-cmps 四个 D invalidate 站点 `spill→invalidate→reload`；`verifyProtoRepStoresCoverReload(...,"midblock")` 推广；三门删除，lock cmpxchg 仍由 atomic 门拒。`proto-c2-midblock-lifted` 最终 13 D roots + 独立 lock probe（475 checks），node 24、具名 CTest 7、source guard 10。
- C2-2 读数：全量 7,510/821 → **7,511/820**；control 1,160/172 不变；43 个旧 cmpxchg 首因根 **43/43 都是 lock cmpxchg**，全部转 atomic（全量 atomic 139→182、control 4→5），C2-2 **没有清掉这 43**；旧 `closure register value lost` 根 `0x506A30` 是非 closure，仅转 probe eligible；mem-dest shift/shld 首因前后 0。ON control 仍 1,160/172；C2-2 的 canonical-only ON IR 曾与 C2-1 相同，bug fix `725fb214` 后 ON IR 15 函数/9 root 变化（D 体仅 `g_4D7100_s`、`g_4F27C5_s`），max-part 23,854,160，ON D 集不变。
- **语义覆盖（限定）**：两个既有 bug 已由 `725fb214` 修复并复核（`REQ-01M9YWND4A2T0PW67DBWAVEJ82` / `REQ-01M9YWNDCTS058FXWAXGSYD5KC` 均 done，verify = CTest `proto-c2-midblock-lifted`）；C2-2 的 scas/shld 语义覆盖现在可声明，但只到 probe/target-D 级（`0x506A30` 是非 closure；ON D 集不变），43 个 lock cmpxchg 仍归 C2-4。C2-2 的 C2-4 atomic 门仍被其 source guard 锁定，C2-4 必须同步更新该守卫。
- **C2-6 done（`5f36a64e`）**：删除 D→D 的 `st_store_lines_`/`st_gep_lines_` touched-canonical fail 及块内基线；判据 = 9 槽逐项 `loadReg` 当前值-or-fail（closure/live-out lost 保留）。`proto-c2-dcall-lifted` 3 D root（A1 `rep movsd`→call B、A2 `shl [mem],cl`→call B、B 被调 root）57 checks；guard 5 条，C1b 交接（不锁 direct-call resume 文案，C1b 必须保留 loadReg/closure/live-out 判据）。
- C2-6 读数：全量 **7,561/770**（target-D 7,559/768）、control **1,175/157**；D-D canonical **52/17 → 0**（50/15 eligible；2/2 迁 S5，`0x438120`/`0x459F40` 与 `0x459F40`/`0x4AEEA0`）；ON control 1,175/157、max-part 24,026,732 B；boot/SAVE 指纹一致。**C2-6 只清 D-D 首因桶**：`0x40CD10`（non-closure）D-D 首因已解但实际 `call _memcpy @0x40D5FD` 走 S5/B 的 D→U `@lift_call_guest(@lift_cc_4E74B0, …)`；intrinsic root `0x4E74B0` 仍 skip（C2-7；C2-7 后 eligible）；不能声称清 intrinsic / C2-7 完成 / 全部 35 个 D-D。C2-4 的 43 lock cmpxchg 与 C2-3/4/5/7 仍 open。
- **C2-3 done（`b8fa66a8`）**：唯一 `emitProtoHaltExit`（保存/恢复 `trapped_`、`pending_ticks_`，冷块 tick 恢复，按 kind `fault_commit`：div/SSE true、atomic false，9 槽当前值+eip+status1/detail，D 不 push `halt_labels_`、run 断言保留）；div/idiv 门 closure-only，D 路径三条 #DE inline 冷块 + C2-2 spill/invalidate/reload；D-only 完整 EFLAGS 活性表（仅含 Div/Idiv 的 D 块，旧 U/OFF 不变）。`proto-c2-halt-lifted` 186 checks，guard 7；C2-2 的 `"midblock"` 计数改 `>=5`。
- C2-3 读数：全量 **7,667/664**（target-D 7,665/662）、control **1,204/128**；div/idiv **131/37 → 0**，其中 **106/29 eligible、25/8 迁 S5**（S5 439/107→464/115）；atomic 182/5、SSE 7/2、intrinsic 1、U 4/168 不变；单根 div 仍门拒；ON 1,204/128、max-part 24,297,956 B；boot/SAVE 指纹一致，`fault-state-store=0`（本轮无 #DE）。C2-3 只清 div/idiv 首因桶；C2-4/5/7 仍 open，C2-4 43 lock cmpxchg 未清。D→D caller 的 flags 边界与 tick 无运行期覆盖（27 个既有 D caller 因调用新 D root 变化，非 flags 误伤）；C2-4/5 owner 需同步 `dabi-c2-halt` 的 atomic/full-flag 守卫交接。
- **C2-4 done（`dd41d458`）**：atomic 门 closure-only；D gate 在 RMW 前读 `X86.guest_thread_is_main`/`audio_feeder`，`materialize(kAllBits)` + 9 槽 spill，失败臂 `emitProtoHaltExit(kLiftStopAtomic)`（不 fault_commit、无 U `@lift_stop`/`ret i32 -2`、D 不 push `halt_labels_`），成功臂 RMW；`guestAtomicKindOf` 仍唯一分类器，U/`lift-atomic-inline` 形状不变。`proto-c2-atomic-lifted` 288 checks，guard 5；C2-2/C2-3 守卫按交接更新。C2-5 需扩 `dabi-c2-atomic` full-flag 条件与 `kLiftStopSseAlign` 交接。
- C2-4 读数：全量 **7,820/511**（target-D 7,818/509）、control **1,208/124**；atomic **182/5 → 0**，其中 **153/4 eligible、29/1 迁 S5**（S5 464→493 / 115→116）；43 个 lock cmpxchg 的**首因**已清（36 eligible + 7 S5），但**实际 ON 只 +4 个 closure D root**（`4E7039`/`4FC665`/`4FD063`/`50B43B`），不是 182/5 全变 D；ON 1,208/124、max-part 24,315,508 B；boot/SAVE 指纹一致（未触发 atomic 冷块，`fault-state-store=0`）；单根 atomic 仍门拒。C2-5 SSE 7/2、C2-7 intrinsic 1（后由 C2-7 关闭）、剩余 S5 仍 open；probe 的 closure 是请求根集>1 的全局标志，不等于实际 ON 选择。
- **C2-5 done（`4f798565`）**：SSE 门 closure-only；D 对齐分支 `materialize(kAllBits)` + 9 槽 spill，失败 `emitProtoHaltExit(kLiftStopSseAlign)`（fault_commit true、无 U `@lift_stop`/`ret i32 -2`、D 不 push `halt_labels_`/不置 `used_lift_stop`），成功 `invalidate→reload` + midblock IR 检查；XMM 经 `%cpu`/`cpuGep` 的 `X86.xmm`（不读 `HostCtx.state.x`）；D-only full-flag 扩 SSE；U/OFF 不变。`proto-c2-sse-lifted` 249 checks，guard；C2-2 `"midblock"` 计数 `>=6`、C2-4 full-flag 条件扩 SSE、`dabi-fsgs` SSE 锚更新。
- C2-5 读数：全量 **7,827/504**（target-D 7,825/502）、control **1,210/122**；SSE **7/2 → 0** 且全部 eligible（无 S5 迁移）；ON 1,210/122、max-part 24,331,667 B，**实际 ON 只 +2 个 closure root**（`4E7400`/`50637E`）；boot/SAVE 指纹一致（`fault-state-store=0` 因未触发未对齐，夹具覆盖 true fault）；单根 SSE 仍门拒。C2-7 intrinsic 1（`0x4E74B0`）、C2-6 `0x40CD10` 仍 D→U、S5 493/116 仍 open；C2-7 若需 full-flag 须同步 C2-4/C2-5 条件。
- **C2-7 done（`ad2cb2ca`）**：intrinsic 根 closure-only 放行；`entry_pdabi` 分支 `lintr_entry_<root>`，D intrinsic 块复位（trapped_/seeded_/written_this_block_/cache/fb/cur_index）、memmove 后读 `[esp]`、storeReg EAX/ESP + `dabiCommitAndReturn`、无 U `ret i32`；`used_intrinsic_memcpy`/declare；`aot/intrinsics.txt` 只改注释。`proto-c2-intrinsic-lifted` 111 checks，guard 6。
- C2-7 读数：全量 **7,828/503**（target-D 7,826/501）、control **1,211/121**；intrinsic **1/1 → 0**（`0x4E74B0` eligible）；ON 1,211/121、max-part 24,333,530 B，实际 ON 只 +1 closure root；`0x40CD10` 在目标 `_memcpy` 为 D 时走 D→D（`@g_4E74B0_s`），ON control 中仍 non-closure。C2-1..7 全部落地；剩余 skip **S5 493/116、direct-call 6（含 S5/B 3）、host 2（政策 U）、other 2（C2 外待归类）**；C2-8 已折 C1b；C2 parent 仍 doing（C2-S5 B2-B6）；C1b-2+3 未解锁。
- 证据：C2-2 的 out-user 旧二进制 red 已被独立复审用 HEAD pre-C2-2 重建取代；不再引用 out-user。

## 不做

- 不把 host-hook 2 根 D 化；不改 4 U 例外 / closure / 回调选择清单 / 快速路径；不把“跳过的是 CRT”当不做的理由；不做 C2-8 data-range 特例（归 C1b）。
