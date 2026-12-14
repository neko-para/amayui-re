# CTX — 交接快照（2026-12-14 · win32 x64 · `main` 单工作树）

> 本文件只在"换设备 / 看交接"时重建，平时不维护。真源 = git + `docs/` + 需求树
> （`pnpm tools requirements plan`）。
> ★ 本版记录 **AOT 调用点 v13（shim = 真调用）S0–S5 + 四个前置** 的现状；
> 上一版（2026-12-04 · 插件链 + core DLL + 雪景取证）已被本版整体替换。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **win32 x64**（clang-cl + lld-link · Ninja · vcpkg · RelWithDebInfo） |
| 工作树 | `E:\Projects\amayui-re` = `main`（本版记录的树）；`out-user/` 是用户体感产物，⛔ agent 不碰 |
| HEAD | `0db6c878`（本快照写盘前 HEAD；之后若又提交，以 `git log -1` 为准） |
| 构建树 | `apps/emulator-lift/out`（**唯一**；`--preset windows-x64`） |
| 关键档（收尾状态） | `LIFT_AOT_PROTO_DABI=` 空 · `LIFT_AOT_PROTO_DABI_FILE=` 空 · `LIFT_AOT_PROTO_DABI_SKIP=OFF` · `LIFT_AOT_SPLIT=8` · `LIFT_AOT_LTO`/`LTO_ABI` 恒开（无开关） |
| 正在跑 | 无（`measure-st-abi` 被停止，未产出；见 §4.2） |

## 1. 这一轮做了什么（v13：调用点从"交回 next EA + 五分类"改成真调用）

设计真源 = `docs/03-emulator/aot-function-abi-design.md` **§13**（含 2026-12-14 复审后的 4 条 P0 修正）；
`docs/03-emulator/aot-function-abi-design.md` **§12 第 7 条** 第 16–21 轮是读数日志。

| 提交 | 内容 |
|---|---|
| `f802baeb` | **真根因**：`pd_cont_ok` 返 status 0 时没写 `canonical.eip`（wrapper 返回的正是它）⇒ 宿主重跑已 `retn` 的函数 ⇒ 弹 `__security_cookie`；补 eip + `protoStepOnce` 推进 eip；**删掉 `--proto-dabi-cont` 开关** |
| `911a158a` | stopgap：⑤ 的 64 步预算耗尽改 `HANDOFF %sp_cur`（不再冒称"没实现这条语义"） |
| `81f1a01d` | **S1**：`ShimRegistry::invokeByIdOutcome` + `%ShimOut` 薄壳；首个槽 `kernel32!CreateFileA`（354 次） |
| `230bc1e3` | **S0**：`call` 的 resume 在分量外 ⇒ `HANDOFF {0x40000000, resume}`（`plain`）；`specialized` 26 根 20→24、50 根 39→45；`wsprintfA` 热站点 3063 进 D 体 |
| `24aa68e2` | **S2**：`cleanup` 收敛成一份（唯一计算点 `prepareLocked`）；`wsprintfA` 的 `lpOut` 两趟 dump **逐字节相同**（`records=3077 bytes=95565`，`diff=0`） |
| `61068b99` | **S3a**：`%ShimOut` 6 槽 → **9 槽 + eflags**（13 字段 / 80 B / `align 16`）⇒ "shim 写不写 callee-saved"由**类型**保证 |
| `2287fe57` | **S4a**：同步回调 `@lift_call_guest_sync`（桩页哨兵 + `pushSyncFrame` + `pumpSeh` 边界判据）；唯一生产者 `DispatchMessageA → WndProc`；SAVE10 `sync-call=42 ok=42`、续延 **111→69** |
| `798449bd` | **S4b ①②**：`pumpSeh` 边界判据提成 `sehBoundaryOf` + 纯夹具（CTest `seh-boundary`，79 checks），两条变异都证明会红 |
| `7adca4b1` | **前置 B**：非特化 guest 调用 ⇒ 直接 `HANDOFF`（`shim-post` 75→56 / 3138→56 / 106→60） |
| `42331739` | **前置 A**：导入 thunk 形状站点走薄壳（`shim-post` 56→0 / 56→0 / 60→1） |
| `f446cebd` | **前置 C**：间接站点按 IAT 槽**唯一溯源**走薄壳（静态 `call %reg` 2/2/6 → 0/0/4） |
| `50c1717b` | **前置 D**：动态目标 ⇒ `emitProtoHandoff(<SSA>)`（`shim-post` 50 根 **1→0**；50 根 ON `.ll` 里 `@lift_shim_post(` = 0、`mode 0` = 0） |
| `e760fd96` | **S5a**：删掉 `@lift_shim_post` 五分类整套（adapter / ⑤ / 64 上界 / 独占 runtime 面 / 七列汇总） |
| `b13cc0a1` | **S5b**：删掉 `pd_cont_*` 真续接整族 ⇒ **status 0 只剩 `dabiCommitAndReturn` 的真 `ret` 站点** |
| `0db6c878` | 台账：S5 与前置 A 收口 |

## 2. 当前形状（可复现的读数）

- **默认产品路径 = OFF**：`LIFT_AOT_PROTO_DABI` 空 / `_FILE` 空 / `_SKIP=OFF` / `SPLIT=8`；
  `out/aot` 12 个文件对 `.tmp/radical-aot/p2a/offgen2` **12/12** SHA-256 全等（`off-sha.ps1`）。
- **ON 实验（`-D` 覆盖，不是产品默认）**：26 / 28 / 50 / 64 / 105 五档全绿，
  `specialized` = 24/26 · 26/28 · 45/50 · 52/64 · 79/105；指纹
  `exit 0` / `stopped @ 00498AE4` / frames 240 / arena `108595152/108595152/21` / `misses=0`。
- **计数（boot-240）**：`shim-shell` 564 / 3627 / 573、`shim-shell-esp-bad=0`、`shim-post=0`（三档）、
  `shim-bytes = 80×(shim-shell)`；`cont-ok` / `cont-fallback` 两列**已随 `pd_cont_*` 删除**。
- **已删除的机制**：`@lift_shim_post` 五分类 + ⑤ 迭代 + 64 步上界 + `pd_cont_*`（`rg` 均 0 命中；
  `rg 'lift_shim_post|shim_post|%sp_over|sp_handoff'` 只剩 5 行死泵 `_stop` 引用 + 6 行 Win32 同名导入）。
- **回调**：`@lift_call_guest_sync`（链接期符号 + `lift_sync_stub.cpp` 弱符号占位；缺接缝 ⇒ ON 启动 `exit 2` 点名）。
  `DispatchMessageA → WndProc`（回调 EA `0x004B92F0`）是唯一迁移的生产者；**其它 6 个生产者仍走旧 `resume`**。

## 3. 需求树位置

- 父单 `REQ-01M9R2K0TRR800XA2K0HMDYM10`「AOT · 调用点 v13：shim = 真调用」（在「lift 层 · 效率」
  `REQ-01M7JHSEZVMYB4XHEN32V7V6HJ` 下）。
- 子单：`S0` / `S1` / `S2` / `S3`（S3a 已交付，S3b 转单 `REQ-01M9RHFC9QPV6V8Z9SDPFX3P88`）/
  `S4`（**doing**）/ `S5`（done）/ `S5 前置 A`（done）/ 三条待核 `K1`–`K3`。
- 活节点 **89 / 100**（预算）；`pnpm tools requirements validate` 6/6 绿。

## 4. 没做的事（下一步的入口）

### 4.1 S4b 剩余（父单 S4 的 9 条里还有 7 条）
③ `popSyncFrame` 的静默 no-op 改断言；④ `cs_lost` 文案分档（"入口不可派发" vs "回调体内旧路生产者 / HANDOFF miss"）；
⑤ `status 3` 逃出同步调用时的哨兵 / ESP / 边界协议（需一条真 raise 的路由）；
⑥ **退役回调那套**（`@lift_proto_callback_pump` / `_is_cont` / `_cont_resume` / `_shim_post_stop` /
`callback_match` / `kContinuationEa` 的"下一个该跑谁"语义）；⑦ `guest_call.cpp` 末尾换行；
⑧ 接缝"链接红"档的取舍（157 个测试 target 没有共同 helper ⇒ 今天落在"启动响亮停"）；
⑨ 变异实验的 mtime 坑（已进纪律）。另有 ①（新原语 CTest 0 覆盖）与 ②（dynamic SEH 计数 0）已在 S4b ①② 里做完。

### 4.2 目标后半段（收口项）
1. **`%st` ABI = 0 的静态读数**：`measure-st-abi` 被**停止**、未产出 ⇒ 重派一次即可（读 `.ll` 快照或重建 ON 50 根，
   按"边界类别"分类统计 `%st` 的 GEP/load/store，并点名**任何非边界访问**）。
2. **host/guest 2–3× 比**（判据是 host/guest 指令比，⛔ 不是 ON/OFF 墙钟）。
3. **ARM64 同源 IR**（x86-64 与 ARM64 同一份 IR 可编译）。
4. **20 根 ON/OFF 墙钟 A/B**：≥3 对、中位数、只用量有界（`--max-frames`）的 run；⚠ 这台机器分辨不了 <5%。

### 4.3 独立缺陷 / 已知边界
- **全闭包 3,376 根**：105 之后没再往上测（**105 已绿**，`0x08800000` 的写故障在 S0–S5a 之间消失）；
- `split=8` 全闭包**生成器空指针**（`part_roots[i].front()` 空桶嫌疑）未修；
- `ledger.test.mjs` **53/54** 的既有红：`tools/make-rep-pe.mjs` 触发"工具侧不许第二处 PE 节表解析"守卫
  —— **无单跟踪**，需要给一个落点；
- **S3b 遗留**（浮点 / `__m128` / sret 返回值通道）被"D 体在生成期拒绝 x87/SSE"挡着；
- 6 个回调生产者未迁移（字体回调 `0x0045EAC0` 被 `fs:` 拒；其余两趟 run 没触发）。

## 5. 跑法与判据（照抄可用）

```powershell
cd E:\Projects\amayui-re\apps\emulator-lift
cmake --preset windows-x64 "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
cmake --build out

# 一次 ON 迭代（configure + build + 跑 + 写 it-<Label>-result.txt）
pwsh -NoProfile -File .tmp\radical-aot\p35\iterate-info.ps1 -Roots 'E:/Projects/amayui-re/.tmp/radical-aot/p35/r-g26.txt' -Label x26
# OFF 产物核对
pwsh -NoProfile -File .tmp\radical-aot\p35\off-sha.ps1      # 期望 === total=12 match=12 diff=0 ===
```

- **指纹 oracle**：`exit 0` + `stopped @ 00498AE4` + frames 240 + arena `108595152/108595152/21` + `misses=0`。
- **根集文件**：`r-g26.txt` / `r-g26-plus-434FA0-FB2.txt`（⚠ **不是** `r-g28.txt`）/ `r-g50.txt` / `r-g64.txt` / `r-105a.txt`。
- **计数**：`LIFT_PROTO_DABI_STATS=1`（汇总行）；站点面直方图用 `LIFT_PROTO_DABI_TRACE=1` 的 `[step] mode=0`。
- **回调相关 run**：boot-240 无输入 ⇒ `sync-call=0`；要用 SAVE10 具名路由才能看到 `sync-call=42`。

## 6. 陷阱（每条都咬过一次）

1. **`r-g28.txt` ≠ S0 的 28 根**（含 `0x434FA0`/`0x434FB2` 的是 `r-g26-plus-434FA0-FB2.txt`）⇒ 用错会假红。
2. **`Copy-Item` 还原保留旧 mtime** ⇒ Ninja 不重编 ⇒ 跑的是旧二进制 ⇒ 假读数；还原后必须 touch。
3. **`clock_fast` / `peek_fast` 是跑次抖动**（同二进制 3 趟 131682–132091 / 43894–44031）
   ⇒ ⛔ 不能拿"两次 run 相等"当判据；快速路径未动是**结构性**事实（清单不含它们、两个 fast 叶子未改）。
4. **`LIFT_AOT_SHIM_TRACE` 对 D 体站点是盲的**（③ 走 `lift_proto_shim_stub`）⇒ 站点面必须用 `[step] mode=0`。
5. **SAVE10 只作指纹/计数，⛔ 不作 A/B**（它结尾有 8 s `t.delay`，会把差异稀释）。
6. **IR 探针 ≠ 能编译**：S0 有两处（label 丢、`%st` GEP 不支配）只有真 clang 构建才红。
7. **删 runtime 符号后若测试 exe 仍 `declare` 它 ⇒ 链接红**——那是要抓的，不是要绕的。
8. **宿主文件锁**会让 `vs_link_exe` 偶发失败（`tests/*.exe` 被占用）⇒ 原样重试，⛔ 别改代码。

## 7. 第一条命令

```powershell
cd E:\Projects\amayui-re
git status --porcelain                                   # 应为空
git log --oneline -3
node tools/requirements.mjs show 01M9R2K0TRR800XA2K0HMDYM10   # v13 子树
node tools/requirements.mjs plan                          # 活节点 89/100
```
