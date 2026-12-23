# 闭包 root 集合不切碎 guest 函数（不引入多入口 D 体；--prune 最小种子）

- id: REQ-01M9TDEF4TFXSVFTRVEMNKVMTM
- type: req
- status: done
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- verify: apps/emulator-lift/tests/CMakeLists.txt#lift-closure-unsplit
- tags: [emulator-lift, aot, closure]

## 收什么

让闭包的 root 集合/分量划分回到 **guest 函数边界**：`call` 返回地址、函数内 `jcc` 落点、`ret`/`jmp` 之后的顺序块不再成 root
（由 root 的静态展开覆盖）；同函数内的 `jmp`/`jcc`/fallthrough 在 D 体里是**局部 `br`**。
**用户裁决（2026-12-14）**：不切碎；也**不要**"多入口 D 体"（那等于又变成无意义的 EA 分发）。

## 读数（`.tmp/unsplit/design.md`，2026-12-14）

- 根 3,376：call-target 956 / indirect-entry 2,320 / ida-fn-start 99 / pe-entry 1。indirect-entry 里 967 是 `call` 返回地址、
  506 jcc fallthrough、247 after-ret、214 collapsed、180 after-jmp、206 其它。
- 跨分量 jmp/jcc/fallthrough 1,822 处：**1,786 同 guest 函数 / 36 真跨函数**（IDA span 口径）。切碎的根因 =
  `closure_build` 规则 ④ **整批提升**所有未被 `Expand` 覆盖的 census 块（`@463-472`）且从不回收；`Expand` 本来就跟着 call 返回与 jcc 两臂（`@151-172`）。
- S1–S3 尾转（`c9ba7df5` / `fdf31d03` / `74b4b3bb`）是在给切碎打补丁；**81 个环站点全在同一 IDA 函数内**。cycle-keep 动态 39,451。

## 改法（父级裁决，长程无人值守）

- `closure_build.cpp` 规则 ④ 改成"一次只提升一个 uncovered 种子 → 重展开 → 到不动点"（贪心最小种子；`Expand` 不动）。
- 新增 `--prune <old closure.txt>`：以旧根集为覆盖目标（census 原输入不在仓库），hard roots + `--keep-manual` 保留。
- 新根集 ≈ **1,308**（1,056 hard + ~252 种子；`uncovered old roots = 0`）。
- 本次**不做**严格 function-only / entry-only：残留多根 span（~20）与真动态间接入口仍留 root（记账）。
- S1–S3 尾转代码保留（真跨函数尾跳 / 软根边 / 动态 / resume 仍需要）。
- root 文件继续兼任 D-ABI 选择集；覆盖率下降（`specialized` 2,635 → 约 660–721 函数）是接受的结果。

## 判据

- 新 `aot/closure.txt` 覆盖旧根全部（uncovered=0），两次 `--prune` 逐字节相同；
- 守卫：被其它根静态覆盖的 promoted `indirect-entry` 根 = 0（变异：改回整批提升 ⇒ 红）；
- OFF boot-240 指纹不变；ON 全闭包 boot-240 绿（`stop_ea=00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0）；
  `lookups` 不回升（改前 2,452,255）、跨分量站点大降、环闸口 0 SCC。

## 未做

- 严格 function-only（移出 161 个 imm/jpt 种子 + 软根折叠）与 entry-only 动态入口（独立设计）。
- 新根集下的 `proto-dabi` 基线重钉（specialized 等）。
- 设计详版 `.tmp/unsplit/design.md`（只读审计，未入库）。

## 结果（2026-12-14 · `d34466ea` / `ca712329`）

- `closure_build` 规则 ④ = 单种子提升 + 重展开 + 最小性回收；`--prune` / `--guard` 已加。
  `--prune` 两次输出逐字节相同；`closure: prune-old-roots=3376 hard=1056 manual=99 seeds=276 roots=1332 uncovered-old-roots=0`。
- 新 `aot/closure.txt`：**1,332 根**（pe-entry 1 / call-target 956 / ida-fn-start 99 / indirect-entry **276**；旧 3,376/2,320）。
  新种子 276 形态：imm 127、after-ret 77、jpt 43、collapsed 18、span_start 6、after-jmp 5。
- 守卫 CTest **`lift-closure-unsplit`**（`emulator-lift-closure --guard`，顶层 pure）：新 closure PASS；旧 closure / 改回整批提升 ⇒ FAIL 2044。
- 五闸：`lift-gen --check: roots=1332 … => PASS`。
- **OFF boot-240**：`00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0（`table lookups=1,832,237`）。
- **ON 全闭包**：绿；`specialized=714 skipped=618 of 1332`；**`table lookups=1,749,554`**（旧 2,452,255；**已低于 OFF**）；
  `d2d-calls=77,970`；`shim-shell=3,917`。静态跨分量尾转候选 1,822 → **92**（D-root 13 + 非 root 79）；环闸口 19 SCC/81 站点 → **0/0/0**；
  运行期 handoff total 520,996 → 22,678、`cycle-keep` 39,451 → **0**、resume-* 全归零。
- 具名回归：`lift-closure-imm32` / `lift-aot-ir-verify` / `proto-rep-lifted` / `lift-closure-unsplit` 4/4。
- 残留记账：276 个 indirect-entry 种子仍留 root（170 imm/jpt + 6 span 起点 + ~100 静态不可判候选）；多根 IDA span 24 个；软根 7,132；pin funcs 8,331（旧 10,510）。

## 风险 / 后续发现（2026-12-14，父级复核）

**不切碎的代价**：函数合并后，"跳表 / computed-jump 在函数内"会让**整个函数**被 D-ABI skip（旧模型里它前面的片段还能特化）。
实测：**WndProc `0x4B92F0`**（S4a/S4b 同步回调的 EA）在旧 closure 是 specialized；新 closure 里
`skip 0x4B92F0 proto-dabi v1: computed jump is out of scope @ 0x4B9338`（`on-unsplit.build.log`）⇒ **不再是 D-ABI 入口**。
⇒ `@lift_call_guest_sync` 的入口判据（`lookup_entry(callee).kind == 0`）对 WndProc 会**响亮停** ⇒
**在该 closure 下 SAVE10/同步回调路径会退化**（旧 105 根+并集能 specialize 0x4B92F0，新 closure 不行）。
另 `0x45EAC0`（字体回调）一直是 `fs:/gs` skip。⇒ 后续要么在 D-ABI 里支持 computed jump（另立单），
要么接受"带 computed jump 的函数 = U 体"并重审 v13 同步回调的前提（`REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ`）。
