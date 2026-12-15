# CTX — 交接快照（2026-12-15 · win32 · main + dev 双工作树）

> 本文件只在"换设备 / 看交接"时重建（用户 2026-12-15 要求）。真源 = git + `docs/` + 需求树（`node tools/requirements.mjs plan`）。
> 上一版（2026-12-14 · macOS arm64 · v13）已被本版整体替换；本版记录 **split=8 修复 → C1 槽 → S4b WndProc 同步 → 发射器 C2** 之后的收尾状态。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **win32**（`E:\Projects\amayui-re` = `main` 真相 · `E:\Projects\amayui-re-dev` = `dev` 代码；两树各有 `out/`） |
| HEAD（交接写盘前） | `f43a52fe`；本次交接提交（CTX + `.tmp` 增量文档入库 + 预算裁决记录）之后以 `git log -1` 为准 |
| 构建树 | **dev `apps/emulator-lift/out`** = 新鲜 **OFF/split=8**（RelWithDebInfo；`LIFT_INSTRUMENT=ON` / `LIFT_DEV_CONTROL=ON` / `LIFT_WATCH_BUILD=ON`）；**main 的 `out` 陈旧**（`LIFT_AOT_PIN_FUNCTIONS` 10510 vs 当前 8331，未重建，别当读数） |
| 收尾档位 | `LIFT_AOT_PROTO_DABI=` 空 · `_FILE=` 空 · `_SKIP=OFF` · `LIFT_AOT_SPLIT=8`（OFF 产品档） |
| 体验锁 | 交接时 **INACTIVE**（`node tools/experience.mjs status`） |
| 根集 | `aot/closure.txt` = **1,332 根**；ON 验证用的根清单 = `E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt`（gitignored，由 closure.txt 机械生成；丢了就从 `0x` 行重建） |
| 两树状态 | 交接提交前两树都在 `f43a52fe`、工作区干净；main→dev 同步只允许 `git merge --ff-only main` |

## 1. 2026-12-14 之后的提交（b971d6ec 之后）

| 提交 | 内容 |
|---|---|
| `31517791` | **C1**：30 个安全 shim 槽入 `shimShellMigrated`（12→42），修快速路径过时注释 |
| `ead92f79` | **split=8 全闭包修复**：空份 manifest `-` + `verifyAotSplit`/cmake 接受、support 拆 header/definitions、跨份 declare（`@lift_cc_`/`@lift_old_`/`@g_*_s`/`@g_` thunk/`@shim_p0_*`/`@lift_enter`）、LPT 分桶、shim 外部化 |
| `e25442cf` | 需求：`REQ-01M9SCS8A…`（split=8）done；记录 C1 / 目标态进展 |
| `70bf5001` | 文档：split=8 修复记录；`v13/wndproc/`、`v13/split8/` 工作稿入库 |
| `fc062813` | 修既有 `pnpm test` 红：CMake 打印字面量改 ASCII（`stage_gui.cmake`、`src/CMakeLists.txt`） |
| `105d6f5c` | 修既有 `pnpm test` 红：`src/plugin/` 12 个文件进 `CORE_FILES` |
| `fbf75de9` | **C2**：D 体 `call [mem]` 静态解析只认 `import_slots`（非 IAT 绝对 call 走动态 HANDOFF；未迁 IAT 槽仍 S5 fail） |
| `429cd2ca` | **S4b**：WndProc 家族 5 生产者（CreateWindowExA/DestroyWindow/ShowWindow/UpdateWindow/SendMessageA）迁 `callGuestSync`；6 槽入壳（42→48）；`tests/sync_call.cpp` 扩 fake seam（Normal/Stop/Seh/Bail/post-sentinel Unavailable） |
| `115fb802` | 需求：S4b 进展；新开 sync-SEH / split 预算 / U1 fs/gs 三单 |
| `f43a52fe` | 文档：S4b 记录；`v13/s4b/` 工作稿 + 关键日志 + 变异红入库 |
| 本次交接提交 | CTX；`.tmp` 增量入库（`gate-reds/report-20261215.md`、split8/s4b 增量日志、`fsgs-analysis/`、save10 摘录）；用户预算裁决记录（prereq 见 §3） |

## 2. 当前形状（可复现读数）

- **闭包**：`aot/closure.txt` = **1,332 根**。
- **ON split=8 全闭包（1,332 根）**：`specialized=811 skipped=521`（自 807/525；C1+WndProc 同步+C2 后）。
  skip 直方图：**fs/gs 234 · x87 152 · S5 call site 87 · div/idiv 29 · D-D canonical 9 · atomic 4 · S5/B resume 1 · 其它 5**。
  `skip 0x4B92F0` / `0x4B99B7` / `0x4BA310` 已消失（`0x4B92F0`=WndProc）；另解锁 `0x4EE154`（未单独归因）。
- **`0x4B92F0` 入口**：`@lookup_entry` 命中 `le_hit_4B92F0`（`on-repro/lift_aot.part00.ll`: `i32 4952816, label %le_hit_4B92F0`、`ret %LiftEntry { i32 0, ptr @g_4B92F0 }` ⇒ kind 0）。
- **槽**：`shimShellMigrated` **48** 槽（C1 30 + S4b 6 个 WndProc 家族槽：CreateWindowExA/DestroyWindow/ShowWindow/UpdateWindow/SendMessageA/DispatchMessageA 等；`kTakeControlImports` 仍 10 项未改，其余 4 项未入壳）。
- **ON manifest**：8 份 functions 均 >0；`split=8 functions=8331 bytes=163618199 max-bytes=20461026`；
  `--verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=20461026 B)`（20 MiB=20,971,520，余量 **510,494 B**）。
- **boot-240 指纹（ON）**：`exit 0` / `stopped @ 00498AE4` / frames 240 / arena `108595152/108595152/21` / table misses=0 / `shim-shell-esp-bad=0` / `sync-call=2 ok=2 stop=0`。
- **SAVE10（ON，只作指纹）**：`exit 0` / `plugin-exit @ 00498AE4` / `scenario-save10: survived` / `sync-call=44 ok=44 stop=0` / `raise=0` / 无 `[sync-call] ⛔`。
- **OFF 收尾**：dev out cache = `_DABI=`空 / `_FILE=`空 / `_SKIP=OFF` / `_SPLIT=8`；`--verify-split OK (sum-functions=8331; max-part=19279084 B)`；
  OFF 具名 CTest 5/5（`sync-call` / `user32-window` / `seh-boundary` / `lift-shim-outcome` / `lift-s7-iat`）。
- **门禁**：`pnpm test` **303/303**；`node tools/requirements.mjs --validate` **6/6**；`corpus validate` 9 断言 8 通过 / 0 失败 / 1 警告；活节点 **77/100**。

## 3. 当前裁决（用户 2026-12-15）

1. **不再用 split=1 做验证**：split=8 有问题就修 split=8（已修 `ead92f79`）；产品形状 = **split=8**。
2. **split 预算：接受边界扩大**（`REQ-01M9V0EQNKQK90HRYVGVRX171T` **done**）：保持 `LIFT_AOT_SPLIT=8`、**提高 `kMaxPartBytes`**（`lift_gen.cpp` 与 `tests/cmake/lift_aot_split.cmake` 两处同步），因为**后续 IR 会缩减回来**。新上界由 U1 实现后按实测 `max-part` 定；⛔ 不做无界、⛔ 不改 split。
3. **"回调 EA 扩根/扩选中集"用户尚不清楚** ⇒ **暂不裁决**；⛔ 不要把扩根/选中集当已定路线（可先准备解释/取证，但不实施）。
4. 测量暂停（2026-12-14 裁决延续）：只做正确性 / 结构计数，不做墙钟 A/B。

## 4. 需求树位置（`node tools/requirements.mjs plan`）

- v13 父单 `REQ-01M9R2K0TRR800XA2K0HMDYM10` **doing**；目标态 `REQ-01M9TJXABC4XETHZWK6X9H229J` **open**。
- **下一步 U1 fs/gs**：`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K` **open**（预算已裁、解阻）；设计在 `docs/03-emulator/v13/s4b/fsgs-design.md`；实现时按裁决一并提高 `kMaxPartBytes`（实测 `max-part` 定新值），并加 `tools/test/dabi-fsgs.test.mjs` 源码形状守卫。
- **sync-SEH 遗留**：`REQ-01M9V0ENYTWBNYF4HTQW875CNJ` **open**（`retainSyncFrameForSeh` 只栈顶、`shimGuestSyncReturn` 响亮停；boot-240/SAVE10 `raise=0` 未触发；要设计+具名夹具，⛔ 不得用"记录偏差"替代判据）。
- **回调 EA 入口面**：`REQ-01M9TFPYF0ES3MT2QVAFP43GHA` **open**（`0x4B92F0`/`0x4B99B7`/`0x4BA310` 已恢复；`0x45EAC0` 仍 fs/gs skip；`0x43BEA0`/`0x4D5E40`/`0x4F80E0`/`0x47A1B0` 不在 closure 根集但已是派发表 U 分量——扩根/选中集**待用户澄清**）。
- **12 处回调迁移**：`REQ-01M9SD822EK0PFE2X08YWET57S` **blocked**（WndProc 5 处已迁；剩余 DispatchMessageA 的 OFF 兜底、font（依赖 U1）、DDraw、dshow、mesh、winmm、`EnumSystemLocalesA`）。
- **已 done**：`REQ-01M9SCS8AKZ550C33N1R0FNG90`（split=8 全闭包）、`REQ-01M9V0EQNKQK90HRYVGVRX171T`（预算裁决）。
- 其它 open（未动）见 requirements plan。

## 5. 下一步 / 已知偏差

- **U1 fs/gs（下一步）**：设计复审 → 实现（D 体 `eaOf` 的 fs/gs 分支经 `%host` → `HostCtx.cpu` → `X86.fs_base/gs_base`；删 `protoDabiNeedsCpuReason` 的 `fs:/gs` 拒因；保留 8/16/32 字节与段寄存器门；⛔ 不读 `%host+52`）→ 加守卫 → **同时按裁决提高 `kMaxPartBytes` 两处** → dev ON/split=8 全闭包验证（`skip 0x45EAC0` 消失、`--verify-split`、boot-240/SAVE10 指纹）→ 还原 OFF/split=8 → 提交。
- **U2 font 同步**：依赖 U1 把 `0x45EAC0` 变成 D 入口（`rest-producers.md`）。
- **剩余回调生产者**：dshow 约 40 个 EA；mesh / winmm / DDraw / locale 见 `docs/03-emulator/v13/s4b/rest-producers.md`；locale 还要 `GetLocaleInfoA` 入壳。
- **sync-SEH 偏差**：`boot-240`/`SAVE10` 已 `raise=0`，不代表 SEH 路径正确；见上单。
- **ECX/Stop 差异**：Normal 回写 9 槽（ECX）与旧 resume 恢复 caller ECX、Stop 档停点差异，按 S4a 口径**接受并已登记**（`s4b/impl.md`、`change-review.md`）。
- **`0x4EE154`** 额外解锁未单独归因。
- **`max-part` 余量** 仅 510,494 B（S4b 后）；U1 预计明显超过 20 MiB，按裁决提高上界后仍需复测并记录新值。

## 6. 跑法（win32 · dev 树）

```powershell
# 到 dev 树（代码/产物都在这里；main 的 out 陈旧）
cd E:\Projects\amayui-re-dev\apps\emulator-lift

# OFF 构建（只建需要的 target；⛔ -j1 全量、⛔ 全量 490 test target）
cmake --build out --target amayui-cli
ctest --test-dir out -R '^(sync-call|user32-window|seh-boundary|lift-shim-outcome|lift-s7-iat)$' --output-on-failure

# ON / split=8（产品形状验证）
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:\Projects\amayui-re\.tmp\v13-wndproc\roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"
cmake --build out --target emulator-lift-aot-generated
out\emulator-lift-gen.exe --verify-split out\aot --split 8
cmake --build out --target amayui-cli

# boot-240（指纹：exit 0 / stop 00498AE4 / frames 240 / arena 108595152/108595152/21 / misses 0 / shim-shell-esp-bad=0）
out\amayui-cli.exe --game-dir ..\..\links\install --appdata <本次私有目录> --present headless --skip-logo --audio off --max-frames 240 --time-limit 180

# ON 跑完还原 OFF / split=8（cache 四格 + 重新生成/构建产品）
# cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
```

- SAVE10 命令/插件/指纹：`docs/03-emulator/v13/s4b/impl.md`（只作指纹，不作 A/B；`saves/SAVE10.DAT` + `scripts/plugins/routes/scenario-save10-field.ts`）。
- 只跑具名测试（AGENTS §18）；`pnpm test` 纯门禁 303/303。
- 根清单重生成：从 `aot/closure.txt` 取 `0x` 行，按 EA 升序去重、一行一个 `0x%08X`（格式见 `docs/03-emulator/v13/wndproc/analysis.md`）。
- 不推送（push 需用户点头）。

## 7. 陷阱（这一阶段踩过的）

1. **split=1 不是验收形状**（用户 2026-12-15 裁决）；ON 验证一律 split=8。
2. **构建**：⛔ `-j1` 全量串行；⛔ 一次性全量 490 个 test target 的重链接（并发时 `vcpkg z-applocal` 会报 `Access is denied`，偶发就重跑同一 target）。只建 `emulator-lift-aot-generated` / `amayui-cli` / 具名测试 target。
3. **20 MiB 上界两处副本**：`lift_gen.cpp` 的 `kMaxPartBytes` 与 `tests/cmake/lift_aot_split.cmake`；按裁决提高后两处同步，并复测 `--verify-split` 的 `max-part`。当前余量仅 510,494 B。
4. **main 的 `out` 陈旧**（pin 10510 vs 8331）；所有读数取 dev `out`。
5. **`.tmp` 不入 git**：长期证据已在 `docs/03-emulator/v13/{wndproc,split8,s4b,gate-reds}/`；新工作稿交接前要入库。`.tmp` 里 `body-*.md` 只是需求单正文草稿。
6. **门禁**：`pnpm test` 现在 303/303（两条既有红 `fc062813`/`105d6f5c` 已修）；`requirements validate` 6/6。
7. **WndProc 同步的 OFF 路径**：测试里 `guestSyncAvailable()` 是弱 stub=0 ⇒ 走旧 `startWndProc`；ON 同步路径由 `tests/sync_call.cpp` 的强 fake seam 守（Normal 副作用 / Stop 无副作用 / Seh / Bail / post-sentinel Unavailable）。取得哨兵后 `Unavailable` 是**响亮停**，不是静默旧路。
8. **变更复审**：S4b 做过 3 处变异实测红并逐字节还原（`docs/03-emulator/v13/s4b/change-review/`）；守卫要能红，但默认不加 mutation 条目。
9. **`0x45EAC0`** 字体回调仍 fs/gs skip；非根集回调 EA 扩根/选中集**用户未裁**。
10. 两树：truth 只在 main 改（需求单/`AGENTS.md`/`CTX.md`/`corpus/**`）；代码两边可改；主→dev 仅 `--ff-only`；不 amend/rebase；hooks 在 `.githooks`。
11. 测量暂停；结构计数（`specialized/skipped`）可当进度尺；`insns` 不作判据；⛔ 不把单次读数当墙钟结论。
12. 体验锁交接时 INACTIVE；`--user-run` 锁只用于杀进程前认人，⛔ 宽匹配 kill（只杀本会话自己起的 pid）。

## 8. 第一条命令

```bash
cd E:\Projects\amayui-re
git status --porcelain                                  # 应为空
git log --oneline -5
node tools/experience.mjs status                        # 用户是否在体验（ACTIVE ⇒ 别 kill）
node tools/requirements.mjs show 01M9V0F5MZC2J9DAV6H2BKMY1K   # U1 fs/gs（下一步）
node tools/requirements.mjs show 01M9V0ENYTWBNYF4HTQW875CNJ   # sync-SEH 遗留
node tools/requirements.mjs show 01M9TFPYF0ES3MT2QVAFP43GHA   # 回调 EA 入口面（扩根待用户澄清）
node tools/requirements.mjs show 01M9SD822EK0PFE2X08YWET57S   # 12 处回调迁移（blocked）
node tools/requirements.mjs show 01M9TJXABC4XETHZWK6X9H229J   # v13 目标态
```
