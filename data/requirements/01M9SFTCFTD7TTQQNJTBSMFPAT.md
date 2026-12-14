# 全闭包 3,376 根 rollout（M1 生成已绿；M2 编译 / M3 跑未做）

- id: REQ-01M9SFTCFTD7TTQQNJTBSMFPAT
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, closure]

## 收什么

把「全闭包 3,376 根」在 v13 之后**重新测一遍**，产出可复核的三态读数（绿 / 停在别的 EA / 崩）。
v13（S0–S5）改了调用点的形状 ⇒ 105 根之上的边界必须**重测**，不能引第 8 轮（v13 之前）的旧结论。

## 里程碑（每步一条判据；⛔ 不按 EA 前缀二分 —— 第 11 轮已判"非单调"）

| 步 | 做什么 | 判据 | 现状 |
|---|---|---|---|
| **M1 生成** | `lift-gen --split 1 --proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported` | `exit 0` + `specialized+skipped==3376` + `.ll` 落盘 | ✅ 绿 |
| **M2 编译** | 同一份 `.ll` 走 `clang -c -O2 -flto` | `build_exit=0` | ✅ 绿 |
| **M3 跑** | boot-240（三态 oracle） | `stop_ea=00498AE4` / `frames=240` / arena / `misses=0` | ✅ **绿**（2026-12-14；见下） |
| **M4 归因** | 只在 M3 红时做：按**形状类**分层 | 失败形态点名到 `@g_<EA>_s` 的形状 | ✅ 两条根因已修（rep `320ea479` / root-phi `ad3934f7`） |
| **M5 具名 route** | SAVE10（⛔ 只作指纹，不作 A/B） | `sync-call=42 ok=42 stop=0`（回调 EA 需与根集取并集） | 未做（105 根档已验过） |
| **M6 形状** | 产物形状读数 | `rg 'lift_shim_post\|pd_cont_\|sp_over'` = 0 · seam define = 1 | ✅（M1 产物 0/0/0、seam 1） |

## 读数（2026-12-14 · macOS arm64 · 产品代码 = `d223d8a8`，HEAD `15c8475e`）

- **M1 绿**：`exit 0`、18 s、`specialized=2635 skipped=741 of 3376`、闭包五闸 PASS、
  `lift_aot.ll` = **185,475,417 B / 5,123,233 行**、`sha256 536d7154…`（两次生成逐字节相同）。
- **M2 绿**：`build_exit=0`、**288 s**（configure 8 s；win32 历史 278 s）、`.ll` sha 与 M1 逐字节相同、
  `libamayui-core.dylib` **26,458,472 B**（OFF 23,195,688 ⇒ **+14.07%**）、12/12 步 0 warning、无 OOM。
- **M3 红**（两次跑 32 行 fault block 逐行相同 ⇒ 可复现）：
  `run_exit=3`（guest fault）· `fault ea = 0x0000055B` · `eip=004EA519` · `block=lift_cc_0045A540` ·
  GPR **不是**全 0（`eax=00FFFFFF edx=00000003`）、`esp=0012F86C`、`ebp=0012FA9C`；
  无 `stop` 行 / frames / arena / table / insns（`_Exit(3)` 走不到收口 readout）。
  ⚠ 与 win32 第 10 轮的"全 GPR=0 / `fault ea 0x54`"**不是同一形态**，且那轮 `specialized=1864` ≠ 本机 2635
  （早于第 16/18–21 轮修复）⇒ ⛔ 不可直接归因。
- **OFF 还原**：27/27 文件 shasum 行全等；cache `PROTO_DABI=`/`_FILE=` 空、`SKIP=OFF`、`SPLIT=8`。
- ⚠ **时序**：M2/M3 用的是 pre-K1 代码（`ba00ca4c` 的 `popped_bytes` 只改 outcome 字段，不应影响本形态，
  但严格说 post-K1 未重跑）。
- ⚠ **`split=8` 在全闭包上不可用**（独立缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90`）：`exit 4`、part00 = **109,473,143 B**
  （≫ `lift-aot-split-manifest` 的 20 MB 上界）⇒ 语义里程碑**必须** `split=1`。

## 未做

- M4（形状类归因）、M5（全闭包 SAVE10）、post-K1 重跑。
- `split=8` 的形状工作（散开选中分量 / support chunk 只发一份 / 重新裁决 20 MB 上界）。

## M3 绿（2026-12-14 · 全闭包 3,376 根 / split=1）

两次对照（**带 U→D gate `9edc7aef`** 与 **不带 gate**，后者临时关 `uCallCallee` 改道并逐字节还原）**都绿**：
`oracle=green`、`run_exit=0`、`stop_ea=00498AE4`、`frames=240`、arena `108595152/108595152/21`、`table misses=0`、
`specialized=2635 skipped=741 of 3376`、`build_exit=0`（119 / 128 s）、`insns≈697–699M`。
⇒ 全闭包 now 能跑满 240 帧。**gate 已不是正确性必需**（两次都绿）；它的去留 = 代价（.ll +16–20%） vs "渐进启用的安全不变量"，待测量后裁决。

## M3 现场 / M4 归因（2026-12-14，两轮读数）

派发环读数（`111bd0ba` 挂到 guest fault；**`eb8301f1` 加 ebx/esp 快照**）在同一配置下逐行复现崩溃，并**推翻了第一版的 U→D 覆盖假设**：

- 环 32 格**没有一格 `ebx=0`**（`0x45A540` 派发时 `ebx=00816510`，与 `0x4E7D2C` 同）；D 往返（`0x4E6DB8/0x4E7D0D/0x4EA519`）期间 ebx 不变 ⇒ **不是 9 槽覆盖**。
- 真正的 fault = **READ** `0x4745DA mov esi,[edx+558h]`，当时 `edx=3`（= D 体 `g_4745A0_s` 的**入口值**）⇒ EA `3+0x558=0x55B`；
  前一跳是 `0x45A571 call sub_4745A0`（in-frame 进 D 体）。
- **根因（D 体 rep 快路径的寄存器往返）**：`g_4745A0_s` 在 `rep movsd` 前只把 eax/ecx/ebx/esp/esi/edi 存进 `%st`
  （`+0/+4/+12/+16/+24/+28`），**不存 `%st+8`(edx) / `%st+20`(ebp) / `%st+32`(eflags)**；`st_done_0` 又把 9 槽**全 load** 回来
  （`.ll:1579237` 读 `%st+8`）⇒ `mov edx,ecx`（0x4745A3）的 SSA 值被**入口旧值 3** 覆盖。
  ⇒ 修复面 = rep 快路径的"存/读"集合一致（存全 live/dirty，或只读回存过的槽）；**不是** U→D 契约。
- 诊断文案：`eip` 行在"返回地址被当 EA 派发"时陈旧（`block≠eip` 即反例）。

**rep 修复（`320ea479`）**：`syncBeforeHostCall()` 的 `dabi_` 分支在 helper 前**物化整份 9 槽**（根因 = `flushBlockExit` 对 dabi 直接 return +
`emitProtoPhi` 把跨块值标 clean ⇒ `reg_dirty_` 只表示"本块写过"）；生成期守卫 `verifyProtoRepStoresCoverReload`（store ⊇ reload）。
夹具 D 体 store `[0,1,7]`→`[0..8]`、reload `[0..8]`。**ON 两次对照（带 gate / 不带 gate）都越过了旧的 0x4745DA 崩溃**。

**下一个阻塞（独立，旧缺口被遮住）**：`lift_cc_4942C0 +332` 挂死（`run_exit=137`，无 fault）——
`0x4942C0` 是 `mov cl,[eax]; inc eax; test cl,cl; jnz` 的**根块自环**；`lift_gen_emit.cpp` 的 `if (dabi_closure_ && block.ea != comp_.root) emitProtoPhi(...)`
⇒ **根块永远不调 proto phi**（"根块无前驱"的假设在自环时不成立）。⇒ 修法 = 根块有回边时也发 phi（incoming 补一条来自 synthetic entry 的 `%g_<root>_in`）。

**已落的 gate（`9edc7aef`）**：U 分量 in-frame 调 D root ⇒ 改走 `@lift_old_<root>`（闭包档每个 D 分量补 U 体；发射器 `fail()` +
`tools/test/lift-ud-gate.test.mjs` 守）。⚠ 它**不是**本崩溃的修复 —— 它让 U→D 调用绕开 D 体，**遮住**上面这条 rep 缺陷；
D 体经 trampoline 派发时仍会踩到。保留它的理由只剩"渐进启用的安全不变量"，而要决定去留需先修 rep 路径。
