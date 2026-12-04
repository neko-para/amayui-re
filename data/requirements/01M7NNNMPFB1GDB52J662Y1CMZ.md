# N1 · 雪景真 run 可达性：找到走到 202（Snow）的配方

- id: REQ-01M7NNNMPFB1GDB52J662Y1CMZ
- type: req
- status: dropped
- parent: REQ-01M7MNPGETP2CQJ3ACMCGEHKF5
- dropped_reason: 用户 2026-12-04 确认真机同一点是落叶（weather 3 / i328 / Set3DEffectLeaf），不是雪；4fdb 全库无写点=2 ⇒ 202 雪分支现有语料不可达，'走到 202 的配方'这个目标不存在。落叶可见性另见 REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1 / REQ-01M8ZF6VJQK5KE3PJQBVXA58SF。
- tags: [emulator-lift, d3d9, recipe]

## 一句话（原）

找到一条能**真正走到 202（Snow）**的 run 配方（加载雪地图存档 + 推进），并用**派发块入口**的 `--until`
证明雪批已入队、位 21 0 次。

## 结论（2026-12-04 · 用户确认 ⇒ 本单 drop）

- **用户确认真机同一点是「落叶」表现，不是雪** ⇒ "这份存档是雪景"这个前提不成立。
- 语料侧：`global-int 4fdb`（天气型）全库 189 个写点**全是立即数（0×184 / 1×3 / 3×2）**，**没有一处写 2**；
  202 的唯一入口是 `SETWEATHER.BIN` 的 `4fdb==2` 分支（`i326` → `0x426E10` → `0x418340`，`push 0CAh`=202）
  ⇒ **雪（202）在现有语料里不可达**，"走到 202 的配方"不存在。
- 存档 018 实际走 **weather 3 = Leaf**：`i328` @`0x432300` → `0x4183F0` `Set3DEffectLeaf`；
  `i329` 的 `.x` loader 把 mesh 载进 `Scene+0xC614+4i`。
- 既有"雪=地图数据驱动（`SETL2DMOC` 的 `i341/i345`）"**已被推翻**：`i341`=L2D 模型（handler `0x427BA0`）、
  `i345`=L2D 纹理（`0x427CF0`）；旧证据里的 `4fdb` 是**字面量纹理 id `0x4FDB`**。
- 判据方法更正：AOT 臂把 guest `call` 编成直接 `lift_cc_<callee>` ⇒ `--until <函数入口 EA>` 恒不命中
  （负控 `0x415640` / 正控 `0x4EDBDE`）；本单原先的 `--until 0x418340` 0 命中证据作废（`gpu-perspective.md` §9 已标注）。
- 落叶可见性另有单：`REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`（BMP 纹理静默 stub）+ `REQ-01M8ZF6VJQK5KE3PJQBVXA58SF`
  （`ID3DXMesh::DrawSubset` 句柄错用，已修）。

## 未做

- 要验证"雪链本身能画"，只能做**取证实验**（`SETWEATHER` 生效前把 `4fdb` 置 2），不是产品配方；本单不做。
- 真机上雪是否在别的地图出现：没有输入面可判 ⇒ 不进本单。
