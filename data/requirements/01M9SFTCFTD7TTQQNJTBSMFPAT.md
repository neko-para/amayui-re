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
| **M3 跑** | boot-240（三态 oracle） | `stop_ea=00498AE4` / `frames=240` / arena / `misses=0` | ❌ **崩** |
| **M4 归因** | 只在 M3 红时做：按**形状类**分层 | 失败形态点名到 `@g_<EA>_s` 的形状 | 🔜 **进行中**（见文末 `M3 现场`） |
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

## 下一步（按审计的 M4）

失败是**集合级交互**（第 11 轮已判非单调）⇒ 归因只能按**形状类**分层，⛔ 不要按 EA 前缀二分。
起点：`eip=004EA519` 所属 root / `block=lift_cc_0045A540`（最近派发块）的 9 槽 live-in → 块内写 → commit/handoff 回写；
`fault ea 0x55B` 是**被当 EA 用的值**（wild jump / 栈被改写），先查它从哪来。

## 未做

- M4（形状类归因）、M5（全闭包 SAVE10）、post-K1 重跑。
- `split=8` 的形状工作（散开选中分量 / support chunk 只发一份 / 重新裁决 20 MB 上界）。

## M3 现场（第二版：派发环挂到 guest fault 后，2026-12-14）

诊断面 = `111bd0ba`（环挂到 guest fault，一次性、产品档生效）。同一份全闭包配置重跑 ⇒ 同一处崩、现场逐行相同：
环末 `… → 004E7D2C(src=lifted) → 0045A540(src=lifted) → 崩`（32 格 = lifted 30 + shim 2，`lift_dyn` 0 格）；
最后 shim = `kernel32!HeapAlloc` → `0x4EA564`（stub 7FFE12BC）；栈里 `.text` 值 `[+0x44]=004E7D2C` / `[+0x5C]=0045A540` / `[+0x68]=0045A576`。

**映射（纠正第一版读法）**：`0x45A540` 归属分量 `lift_cc_459F40`（**根 0x459F40，因 x87 被 skip**）——它不是根，
而是 `0x45A53B call operator new[]` 的**返回地址块**；`0x4E7D2C` 归属 `lift_cc_4E7D0D`（= `operator new(uint)`）；
`0x4EA519/0x4EA564` 归属 `lift_cc_4EA519`（`_malloc` 区段）。

**定性**：崩在 `sub_459F40` 的块 `0x45A540`（`mov [ebx+584h], eax`），**`ebx=0`** ⇒ this 为空的写（fault ea `0x55B` 是同分量里
对 null 基址的访问）。**不是**"EA 不在表里"（那是另一条单）。归因不能只看环：U 分量里的 in-frame `call @lift_cc_*`、
尾调用、`lift_dyn` 命中、`proto_step` **都不经 trampoline** ⇒ 环只覆盖"派发"这一层。
⚠ 诊断文案缺陷：fault 报告的 `eip` 行写"当前块的 EA"，但在"返回地址被当 EA 派发"时 `eip` 陈旧（本现场 `block≠eip` 即反例）。

**下一步（进行中）**：沿 `0x45A53B` 那条链查"为什么续接块 `ebx=0`"，重点对比 **callee 被特化（D 体 `dabiCommitAndReturn`
写全 9 槽）** 与 **caller 仍是 U 体（按 U 的 canonical 假设续接）** 的语义落差。
