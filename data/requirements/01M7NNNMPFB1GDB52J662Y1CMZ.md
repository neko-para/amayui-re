# N1 · 雪景真 run 可达性：找到走到 202（Snow）的配方

- id: REQ-01M7NNNMPFB1GDB52J662Y1CMZ
- type: req
- status: open
- parent: REQ-01M7MNPGETP2CQJ3ACMCGEHKF5
- tags: [emulator-lift, d3d9, recipe]

## 一句话（原）

找到一条能**真正走到 202（Snow）**的 run 配方（加载雪地图存档 + 推进），并用**派发块入口**的 `--until`
证明雪批已入队、位 21 0 次。

## 现状（2026-12-04 · **本单从 dropped 回退为 open**）

★ 回退理由：上一版把"用户提供的存档不是雪景"当成了"雪不可达"，**过度推断**。现在把已证 / 未证分开写。

**已证（脚本面）**

- 941 份脚本里 `global-int 4fdb` 只有 **189 个 `mov … <立即数>`**（取值 0×184 / 1×3 / 3×2）+ **1 个 `jcc`**（`SETWEATHER.BIN:24-39` 的 `==2` 闸）。
- **没有"计算型全局目标"的写法**（`(global-int (` 在视图里 0 命中）⇒ **脚本本身写不出 2**。
- 202 的唯一入口 = `SETWEATHER.BIN` 的 `4fdb==2` 分支（`i326` → `0x426E10` → `0x418340`，`push 0CAh`=202）；
  `0x418340` 的调用者全集只有 `0x426E5C`（无 jmp / 无数据指针 / 无 vtable 项）。
- `SETL2DMOC` 的 `i341`/`i345` 不是天气记录（`i341`=L2D 模型 `0x427BA0`、`i345`=L2D 纹理 `0x427CF0`；
  旧证据里的 `4fdb` 是字面量纹理 id `0x4FDB`）。

**未证（所以现在不能写"雪不可达"）**

1. **引擎 native 代码是否会写这个全局**：脚本全局的寻址 / ENC-DEC 在 `runtime/script_globals.*` 里；
   若 native 侧按编码后的地址写，`.lst` 里不会出现字面量 `4FDBh`（只 grep 这个常量**不足以否证**）。
2. **存档 / 读档是否持久化脚本全局**：若持久化，某份存档可以带着 `4fdb=2` 进来。
3. **其它数据源**：地图表 / 配置 / 注册表 / `SETL2DMOC` 以外的数据文件是否喂 `4fdb`。

**已确认（用户 2026-12-04）**：真机同一点是**落叶**表现 ⇒ "用户给的这份存档是雪景"不成立。
⚠ 这只能关"这份存档"，**不能**关"雪"。

## 下一步（先答可达性，再谈配方）

1. 按 `script_globals` 的寻址与 ENC 形式，在 `.lst` 里穷举 `4fdb` 的 **native 写点**（含 `or`/`inc`/`mov [base+idx]` 等）。
2. 查存档格式：全局数组是否持久化（`docs/03-emulator/save-format.md` + 存档字段）。
3. 查配置 / 地图数据里是否有天气字段（含 `SYS4INI` / `SETL2DMOC` 之外的文件）。
4. 三项都否证 ⇒ 才能写"雪分支是死代码"并 drop（附三条证据）；任一项成立 ⇒ 找配方。

## 判据

- 若 `4fdb==2` 可达 ⇒ 一条 recipe 跑到 202 的 draw（停止点 / 计数证据），位 21 `kUnGpuVertexW` 0 次、`skipped_draws` 不增。
- 若不可达 ⇒ 三条否证证据 + 结论"雪是死分支"。
- 读数进 `repo:docs/03-emulator/gpu-perspective.md`；不进默认门禁。

## 未做

- 落叶这条（用户真机同一点的实际表现）已由 `REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`（BMP 纹理 stub）+ `REQ-01M8ZF6VJQK5KE3PJQBVXA58SF`（mesh DrawSubset，已修）承接，不是本单。
