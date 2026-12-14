# 闭包 root 集合不切碎 guest 函数（不引入多入口 D 体；--prune 最小种子）

- id: REQ-01M9TDEF4TFXSVFTRVEMNKVMTM
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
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
