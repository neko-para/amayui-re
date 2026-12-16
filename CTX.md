# CTX — 交接快照（2026-12-16 · win32 · main + dev 双工作树）

> 本文件只在"换设备 / 看交接"时重建（用户要求）。真源 = git + `docs/` + 需求树（`node tools/requirements.mjs plan`）。
> 上一版（2026-12-15 · U1 之前）已被本版整体替换。本版覆盖：**U1 fs/gs → U2 font 同步 → sync-SEH → T0 → C1 设计 → C1a 审计** 之后的收尾状态。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **win32**（`E:\Projects\amayui-re` = `main` 真相 · `E:\Projects\amayui-re-dev` = `dev` 代码；两树各有 `out/`） |
| HEAD（本 CTX 写盘前） | `adc1bc5f`（`docs(aot): record the C1a entry audit readings; import its logs`）；本交接提交后以 `git log -1` 为准 |
| 构建树 | **dev `apps/emulator-lift/out`** = 新鲜 **OFF/split=8**（RelWithDebInfo；`LIFT_INSTRUMENT=ON` / `LIFT_DEV_CONTROL=ON` / `LIFT_WATCH_BUILD=ON`）；pin `ROOTS 1332 / ENTRIES 34161 / FUNCTIONS 8331`；`--verify-split OK ... max-part=19279084 B` |
| **main 的 `out` 陈旧** | pin `ROOTS 3376 / ENTRIES 35345 / FUNCTIONS 10510`；未重建，**别当读数** |
| 收尾档位 | `LIFT_AOT_PROTO_DABI=` 空 · `_FILE=` 空 · `_SKIP=OFF` · `LIFT_AOT_SPLIT=8` |
| 并行构建 | **最多 4 路**（用户 2026-12-16 要求；`cmake --build ... --parallel 4` 或 `CMAKE_BUILD_PARALLEL_LEVEL=4`；不要占满 16 逻辑核） |
| 体验锁 | 本 CTX 写盘时 **INACTIVE**（`node tools/experience.mjs status`） |
| 根集 | `aot/closure.txt` = **1,332 根**；ON 验证用根清单 = `E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt`（gitignored；丢了从 closure.txt 的 `0x` 行重建） |
| 两树状态 | 写盘前均在 `adc1bc5f`、工作区干净；main→dev 同步只允许 `git merge --ff-only main` |
| 最近 `/long-horizon` goal | 已按停止线 **complete**；C1b 等用户裁决，当前无 active goal |

## 1. 2026-12-15 交接之后的提交

| 提交 | 内容 |
|---|---|
| `3e2f3ef7` | **U1 fs/gs**：D 体 `eaOf` 走 `%host → HostCtx.cpu → X86.fs_base/gs_base`；删 fs/gs 内存操作数 gate；新增 `dabi-fsgs.test.mjs`、`proto-fsgs-lifted` 合成 PE 夹具；实测 `max-part=21,376,838 B` 后 `kMaxPartBytes` 由 20 MiB 上调 **22 MiB**（`lift_gen.cpp` + `tests/cmake/lift_aot_split.cmake` 两处） |
| `dcfb661f` / `c99a747e` | U1 需求收口 / U1 工作稿+日志入库（`docs/03-emulator/v13/u1-fsgs/`） |
| `cc196e82` | **U2 font 同步**：`EnumFontFamiliesExA` 取得哨兵后宿主循环 `callGuestSync`；旧 `GuestCallStack` 仅 fallback；boot-240 `sync-call=18/18/0`、SAVE10 `60/60/0` |
| `805b98b5` / `141f1382` | U2 需求收口 / U2 工作稿+日志入库（`docs/03-emulator/v13/u2-font/`）；新开 U2 单 `REQ-01M9XA3KMC66B6TG4GBM2S1SGJ`（done） |
| `29dfc2bf` | 用户裁决落字：sync-SEH 接受显式差异（SEH 仅退出路径）；剩余回调 EA 按目标形式推进 |
| `62aa5dcc` | **sync-SEH**：sync 帧按 depth 保留整链到哨兵 / run reset；`pumpSyntheticEas` 不再 busy false 即 pop；`shimGuestSyncReturn` 按保留帧 + 哨兵 + 入口 ESP 命名停；`aot::sehPumpStartsEpisode` / `sehPumpSettlement` 接缝 |
| `fa41e409` / `63808648` | sync-SEH 需求收口 / 工作稿+日志入库（`docs/03-emulator/v13/sync-seh/`）；cb-target 设计/复审入库（`docs/03-emulator/v13/cb-target/`） |
| `694ddcc4` | **T0**：生成器只读诊断 `--proto-dabi-probe`（探索当前生成器全部分量 D eligibility；不发射、不写 pin/table/ll） |
| `96b5ae20` / `442cf245` | T0 需求收口 / 工作稿+日志入库（`docs/03-emulator/v13/cb-target/t0.md`、`logs/t0/`） |
| `3bb872eb` / `d4b71549` | **C1 目标入口模型**设计+独立复审入库（`docs/03-emulator/v13/c1-entry/`）；新开 C1 `REQ-01M9XM0M05N4X0D33VFP1RG3KV`（doing）与 promotion 决策单 `REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH`（open，待用户） |
| `415773cf` | **C1a**：生成器只读诊断 `--c1a-audit`（entry origin / external target / N-promotion 不动点模拟） |
| `78c7d603` / `adc1bc5f` | C1a 需求收口（`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done）/ C1a 报告+日志入库（`docs/03-emulator/v13/c1-entry/c1a.md`） |

此前未列出的更早提交见 `git log`；2026-12-15 之前的 S4b/split8/WndProc 记录保留在旧提交与 `docs/03-emulator/v13/`。

## 2. 当前形状 / 直接读数

- **产品当前形状**：ON selection 仍为 **1,332 closure roots / 1,003 D roots**（U2 后 `specialized=1003 skipped=329`）；U1 fs/gs 234→0；`0x45EAC0` 是 D 入口（`le_hit_45EAC0`，kind 0）。**全分量 D 目标尚未实施**。
- **ON max-part**：`21,376,838 B`；固定上限 **22 MiB = 23,068,672 B**（split 仍 8）。当前 dev `out` 是 OFF，`max-part=19,279,084 B`。
- **boot-240 / SAVE10 最近 ON 指纹**（U2/sync-SEH 后，C1a/T0 仅诊断、默认产物字节一致，之后未重跑 ON boot）：boot exit 0 / stop `00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0 / `shim-shell-esp-bad=0` / `sync-call=18/18/0`；SAVE10 exit 0 / `scenario-save10: survived` / `sync-call=60/60/0` / `raise=0` / 无 loud stop。
- **sync-SEH 测试**：`sync-call` 489 checks / 0 fail、`seh-boundary` 206 / 0；CTest `sync-call` / `seh-boundary` / `seh` / `guest-call` 4/4；真实 SEH 路由仍 `raise=0` 未触发，AotHost 两行接缝调用点仍只有 code review 覆盖。
- **U1 夹具/守卫**：`proto-fsgs-lifted` Passed；`dabi-fsgs.test.mjs` 4/4（先红后绿）；OFF `--verify-split OK`；C1a 之前的 golden/具名门禁读数见 U1/U2 文档。
- **T0 全分量探针**（`--proto-dabi-probe`，不写产物）：8,331 components / 34,161 entries；**eligible=6,839 / skipped=1,492**；closure-root 1,332（1,012/320）、非 closure-root 6,999（5,827/1,172）；skip 直方图：S5 561 · x87 560 · atomic 139 · div/idiv 107 · cmpxchg 43 · D-D canonical 35 · packed 32 · SSE 5 · direct-call resume 4 · host hook 2 · segment 2 · closure-register 1 · intrinsic 1。4 个 U 例外之外的可 D 目标为 8,327（6,837 eligible / 1,490 skipped）。
- **51 个已知回调 EA**：全部是 component root（2 closure / 3 soft-jmptab / 46 soft-data）；2 已 D；剩余 49 = **33 eligible / 16 skipped**，16 个全是 S5 call site；N 贡献 0。
- **C1a entry/target 审计**（`--c1a-audit`）：
  - entry origins（34,161）：root 8,331；call-return 25,401；static-jcc/fallthrough 2,452；static-jmp 958；D21 6；folded jump-table-item 1,287；重叠 `1=30,340 / 2=3,379 / 3=431 / 4=11`。
  - 旧 `candidates-uref=225` 是站点数：110 sites / 13 distinct 非 root + 115 sites / 50 distinct 未选中 root。
  - **N0 = 76 distinct 非 root D entry**（static-tail 59 / call-return 1 / jump-table 16）；promotion 不动点 = **83 个提升 EA**（7 轮）；不动点后 8,414 components / 8,410 D roots / 168 U entries / 8,578 表行（8,495+83）。**这是模拟，不是当前形状；promotion 未实施**。
  - C1 依赖读数：25,101 local D call-return；135 root-resume；3,018 D dynamic-call + 166 D dynamic-jmp；328 import-thunk roots（98 in shell / 230 not）；70 jump tables（46 all-local / 19 mixed / 5 no-local；65 switches emitted）；6 D21；578 folded item 组件。
  - 默认 golden SHA-256 `C883C69F…FBE23` 不变；`out/aot` 30/30 文件未变；control audit 独立复跑字节一致；sanity 1003/329。
- **需求树**：活节点 **93/100**；v13 父 `REQ-01M9R2K0TRR800XA2K0HMDYM10` doing；目标态 `REQ-01M9TJXABC4XETHZWK6X9H229J` open（80 行预算已满，新增内容要放子节点/文档）；C1 `REQ-01M9XM0M05N4X0D33VFP1RG3KV` doing。
- **当前 dev `out` 产品仍未包含 C1b 入口模型**；T0/C1a 只增加 CLI 诊断，默认生成/产品产物字节一致。

## 3. 当前裁决（用户 / 父级）

1. **split 预算**：保持 `LIFT_AOT_SPLIT=8`；不用 split=1 验证；U1 实测后固定上限 **22 MiB**（后续目标态 IR 若再增长，按实测用户裁决，不做无界/动态 cap）。
2. **测量暂停**：仍不做墙钟 A/B；结构计数可作进度尺。
3. **sync-SEH**：SEH 仅用于退出路径；接受显式差异——SEH 后回 sync 哨兵命名响亮停，不恢复旧 resume 续延、不补执行 producer Normal 副作用；已实现。若后续实证发现正常控制流依赖 SEH 后继续，停下重审。
4. **剩余回调 EA**：最终都成为 D ABI；按目标形式（Route C 全分量 D 化、分阶段）实现；允许破坏性改动（中间不构建也可），不设计临时兼容 / 额外选择方案；`aot/closure.txt` 不改。
5. **C1 scope**：4 个 U 例外按当前 **4 组件 / 168 entry** 保留（soft-root/函数级拆分延后）；entry 缩表纳入 scope；诊断面（kind/miss 响亮停、点名 EA）保留；**promotion 政策仍待用户裁决**。
6. **构建并行**：限制 4 路（用户 2026-12-16）。
7. **push**：仍不推送，需用户点头。

## 4. 需求树（重点节点）

- v13 父：`REQ-01M9R2K0TRR800XA2K0HMDYM10` **doing**；目标态：`REQ-01M9TJXABC4XETHZWK6X9H229J` **open**（80/80 行，预算满）。
- **C1**：`REQ-01M9XM0M05N4X0D33VFP1RG3KV` **doing**（设计+复审已提交；C1a done；C1b 未实现）。
- **promotion 决策**：`REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH` **open**（需用户；C1b 的硬前置）。
- **C1a**：`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` **done**（`--c1a-audit`；N0=76/不动点 83）。
- **T0**：`REQ-01M9XJXHENR046WZCJRR68VP2V` **done**。
- **U1**：`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K` **done**（verify `apps/emulator-lift/CMakeLists.txt#proto-fsgs-lifted`）。
- **U2**：`REQ-01M9XA3KMC66B6TG4GBM2S1SGJ` **done**（verify `apps/emulator-lift/CMakeLists.txt#sync-call`）。
- **sync-SEH**：`REQ-01M9V0ENYTWBNYF4HTQW875CNJ` **done**（verify `apps/emulator-lift/CMakeLists.txt#sync-call`）。
- **回调 EA 入口面**：`REQ-01M9TFPYF0ES3MT2QVAFP43GHA` **open**（目标形式；剩余 49 EA 33 eligible / 16 S5；不是 closure 根问题；禁止回调专用根/选择清单）。
- **回调生产者迁移**：`REQ-01M9SD822EK0PFE2X08YWET57S` **blocked**（blocked_by 回调 EA 入口面；WndProc 5 处 + font 已完成；剩 DispatchMessageA OFF 兜底、DDraw、dshow、mesh、winmm、`EnumSystemLocalesA`）。
- **fs/gs 残余**：`REQ-01M9X80AARHHXPTKR15KGSPVD0` **open**（LEA / rep-string 的 fs/gs 语义未实现/未声称）。
- **split 预算**：`REQ-01M9V0EQNKQK90HRYVGVRX171T` **done**（22 MiB 已落地）。
- 其它未收口见 `node tools/requirements.mjs plan`（93 live）。

## 5. 下一步 / 已知偏差

- **首要下一步是用户裁决 promotion**：外部可达 D 非 root entry 是否提升为组件 root（C1a：N0=76，不动点 83；`8,331→~8,414`）。选项：
  1. 提升为组件 root（C1 设计推荐；不改 closure.txt、不造多入口 D 体；但会拆分 guest 函数，与既有“不切碎”及当前分量级模型冲突）；
  2. 重新打开 S4/function-only 折叠；
  3. 严格保持 8,331 分量并保留非 root 表项/多入口/额外例外（或目标不闭合）。
  C1b 在此之前不开工。
- **C1 设计复审 must-fix**（C1b 实现前）：D host 表 writer 用 `components[].entries`；host wrapper BAIL 映射 `status & 0x7fffffff`；动态 call/jmp ladder 含 shim 桩/import thunk；SEH 落点不能只靠 BAIL 匹配；混合跳表/未 devirt case；4 个 U 例外 168 entry 与诊断 kind；`@lift_d_<root>` 替换 `lift_cc_<root>`；`@lift_call_guest_sync`/`@lift_proto_step` HANDOFF continuation 目标未显式枚举。
- **C2 覆盖**：全分量目标仍 1,490 skipped（S5 561 / x87 560 / 其余）；目标形状在覆盖闭合前不能 boot；全分量 IR/`.ll` 大小和 22 MiB 是否足够未测（T0/C1a 只探针）。
- **剩余回调生产者**：DDraw/dshow/mesh/winmm/locale；`0x45F6C0`（font 调用点）仍 S5 skip；`EnumFontFamiliesExA` 已迁同步但未入 `shimShellMigrated`。
- **U1 残余**：运行期只覆盖 fs:0 32 位 mov；gs/非零 disp/回绕/SEH 异常路径未做运行期断言；`lea`/rep-string 另单。
- **sync-SEH 残余**：真实 SEH 路由未触发（raise=0）；AotHost 两个接缝调用点代码 review-only；入口 ESP / 共享哨兵归因 / 混合旧帧按报告登记。
- **构建/树偏差**：main `out` 陈旧（pin 3376/10510）；当前应使用 dev `out`（pin 1332/8331）。
- **未入库的 `.tmp` 大件**：完整 `on-save10.log`（约 8.6 MB）、ON 8 份 `lift_aot.part*.ll`（约 170 MB）、`appdata` 私有存档树、`*.orig` 备份、临时 reverse patch、`golden_new.ll`/`unsupported.txt`（生成物或空文件）、重复 audit/probe 日志、`dev-diff.patch`（与 git 提交重复）、`body-*.md`（需求正文草稿）。其余相关 work papers/logs 已入库；不要把它们当第二真源。

## 6. 跑法（win32 · dev 树）

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
$env:CMAKE_BUILD_PARALLEL_LEVEL = '4'          # 用户要求：最多 4 路

# OFF 产品构建 / 具名回归（不要全量 test target / 不要全量 ctest）
cmake --build out --target amayui-cli --parallel 4
ctest --test-dir out -R '^(sync-call|seh-boundary|seh|guest-call|proto-fsgs-lifted)$' --output-on-failure

# ON / split=8（产品形状验证；用当前 closure 根）
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"
cmake --build out --target emulator-lift-aot-generated --parallel 4
.\out\emulator-lift-gen.exe --verify-split out\aot --split 8
cmake --build out --target amayui-cli --parallel 4

# boot-240 指纹（期望 stop 00498AE4 / frames 240 / arena 108595152/108595152/21 / misses 0 / shim-shell-esp-bad=0 / sync-call=18/18/0）
.\out\amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install `
  --appdata <本次私有目录> --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info

# SAVE10（只作指纹；插件 scenario-save10-field.ts；期望 survived / sync-call=60/60/0 / raise=0）
.\out\amayui-cli.exe --game-dir E:\Projects\amayui-re-dev\links\install `
  --appdata <本次私有目录> --present headless --skip-logo --audio off --time-limit 120 `
  --log-level info --plugin scripts\plugins\routes\scenario-save10-field.ts

# 收尾还原 OFF / split=8
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
```

- T0/C1a 诊断（只读；不写 `.ll`/pin/table）：
  - 全分量：`out\emulator-lift-gen.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --roots apps\emulator-lift\aot\closure.txt --closure-gate --proto-dabi-probe`（T0）或 `--c1a-audit`（C1a），再接 `--ir-target-cpu x86-64 --ir-target-features +cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87 --intrinsics ...` 与 U1/U2 用的 `--tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct --devirt-jmptab --quiet`；加 `--proto-dabi-file apps\emulator-lift\aot\closure.txt` 是 1,332-root control。完整命令见 `docs/03-emulator/v13/cb-target/t0.md` / `docs/03-emulator/v13/c1-entry/c1a.md`。
- 进度/门禁：`node tools/requirements.mjs plan`、`node tools/requirements.mjs --validate`；只跑具名测试（AGENTS §18）；体验锁 `node tools/experience.mjs status`。

## 7. 陷阱（这一阶段踩过的）

1. **split=1 不是验收形状**；产品形状 = split=8。当前固定上限 **22 MiB**（`lift_gen.cpp` + `tests/cmake/lift_aot_split.cmake` 两处），不是 20 MiB。
2. **main 的 `out` 陈旧**（pin 3376/10510）；读数一律取 dev `out`（当前 pin 1332/34161/8331，OFF/split=8）。
3. **构建限 4 路**（`--parallel 4` / `CMAKE_BUILD_PARALLEL_LEVEL=4`）；不要 `-j1` 全量、不要一次性全量 test target（vcpkg z-applocal 可能 `Access is denied`）；只建需要 target。
4. **T0/C1a 是诊断，不是产品选择**：`--proto-dabi-probe` / `--c1a-audit` 只读、不写产物；默认 golden 字节一致性已由 C1a 验证；不要把全分量 D 的 6,839 当成当前产品 specialized（当前仍 1,003）。
5. **C1a 不是已实施的形状**：不动点 83 / 8,414 是模拟；当前仍 8,331 components / 34,161 entries / 5,311 multi-entry / max 242；N=76/83 待用户 promotion 裁决。
6. **4 个 U 例外是组件级**：0x41389A / 0x513B90 / 0x4BA6B0 / 0x4BA890，合计 4 components / 168 entries（164 非 root）；没有 4 函数/10 entry 的拆分；按 C1 设计保留。
7. **目标单预算满**：`REQ-01M9TJX...` 80/80 行；新信息写子节点 / docs，别硬加正文。
8. **sync-SEH 真实路由未验证**（boot/SAVE raise=0）；AotHost 两行接缝调用点当前只有 code review 覆盖；若未来实证显示正常控制流依赖 SEH 后继续，按用户裁决停下重审。
9. **U1 残余**：仅 fs:0 32 位 mov 运行期夹具；gs/非零 disp/回绕/SEH 异常路径未做运行期断言；`lea`/rep-string 未实现；`REQ-01M9X80AARHH...` open。
10. **回调 EA 目标面**：49 剩余 EA 33 eligible/16 S5；它们已经是 component root；不要再做“扩 closure 根 / 回调专用选择清单”临时方案；等 C1/C2 目标态自然覆盖。
11. **`.tmp` 不入 git**：长期证据已在 `docs/03-emulator/v13/{u1-fsgs,u2-font,sync-seh,cb-target,c1-entry,...}/`；剩余 `.tmp` 大件/生成物/重复日志/备份不要当第二真源（详见 §5）。
12. **测量暂停**：没有墙钟 A/B；`insns` 不作判据；只做结构计数与指纹。
13. **`.githooks` / 双树**：真相件只在 main 改；code 两树可改；main→dev 仅 `--ff-only`；不 amend/rebase/force；push 需用户点头。
14. **体验锁**：本 CTX 时 INACTIVE；`--user-run` 锁只用于杀进程前认人，⛔ 宽匹配 kill（只杀本会话自己起的 pid）。

## 8. 第一条命令

```bash
cd E:\Projects\amayui-re
git status --porcelain                                  # 应为空
git log --oneline -5
node tools/experience.mjs status                        # ACTIVE ⇒ 先认人，别 kill
node tools/requirements.mjs plan
node tools/requirements.mjs show 01M9XM0V4ZXW7HK7TPBBHYTQXH # promotion 决策（当前首要待决）
node tools/requirements.mjs show 01M9XM0M05N4X0D33VFP1RG3KV # C1 状态（C1a done，C1b 未实现）
node tools/requirements.mjs show 01M9TJXABC4XETHZWK6X9H229J # v13 目标态
```
