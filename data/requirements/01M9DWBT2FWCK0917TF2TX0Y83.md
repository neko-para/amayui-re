# 插件宿主 hook：{script} 订阅名字失配时每拍重解析（alchemy-helper 在 FIELD 尖峰 +36.8% / 5 帧 +608 ms）

- id: REQ-01M9DWBT2FWCK0917TF2TX0Y83
- type: req
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [plugin, perf, hook]

## 现象

SAVE23 → FIELD 点击后的第二尖峰与"点击后一簇 5 个绘制帧"在**只加载 `alchemy-helper`** 时明显变慢；
不加载插件很快，`hud + vortex-hud + adv-jp-hover` 三个一起几乎无影响。`alchemy-helper` 与 FIELD 无关。
同机交替、每组 ≥3 跑、取中位（win32 · RelWithDebInfo · `--profile`）：

| 组 | 第二尖峰（≈202.7 M insns） | 点击后 5 帧合计 |
|---|---:|---:|
| G0 无其它插件 | 578.0 ms | 2344 ms |
| G1 `alchemy-helper` | **790.9（+36.8%）** | **2952（+608 ms）** |
| G2 `hud+vortex+adv-jp` | 640.0（+10.7%） | 2587（+10.3%） |
| G3 只装一条 `{script}` no-op | 780.8（+35.1%） | 2887（+23.1%） |
| G4 同条目改 `{script,pos}` | 626.4（+8.4%） | 2350（+0.2%） |

`insns` 组间差 ≤0.01%；G1 的 `plugin-profile:` 全部 JS = **0.478 ms** ⇒ 不是 JS 回调成本。

## 根因（已确认）

`ctx.at({script})`（`InstrHookForm::Script`，无 pos）在**名字不匹配**时每一条脚本指令都重新解析身份：

1. `src/host/instr_hook.cpp:1198` 的 `Frame f;` 是每次 probe 的局部量，`name_tried` 每拍重置；
2. `matchEntry`（`:444`）的 `Script` 分支没有 pos 前置判据；`e.script_id == 0` 时调
   `frameName`（`:428`）→ `resolveScriptName`（`:411`）；
3. 名字不等就 `return false`；`Entry::script_id` **唯一写回**在匹配成功之后（`:1234`）⇒ 不命中永不缓存；
4. 每次解析 = `MarkerSampler::sampleIdentity`（`core/engine_marker.cpp:256`，5 次读 + 页检查）+
   `resolveName`（`:360` → CP932→UTF-16→UTF-8 两次堆分配）；
5. 中间 5 帧 954,343 次派发，G1−G0 = +608 ms ⇒ **0.57–0.64 µs/次**；全 run 1.109 M 次 ≈ 0.6 s/run。

`{script,pos}` 不走坏路径：`matchEntry` **先比 `f.pos`**，不等直接返回 ⇒ 名字解析只在 pos 命中的少数拍发生。
`{script,pos}` 也不是"永不解析"：pos 在别的脚本里恰好撞上时会解析一次，但那最多每轮一次，不是每指令一次。

## 用户裁决（2026-12-10）

1. **拒绝 `ctx.at({script})` 只给脚本的形态**：没有合理场景要在**每条**脚本指令上无条件执行；
   必须给真实触发点（`pos` / `lo,hi` / `opcode`，或 `script+opcode`）。`alchemy-helper` 的
   `{script:"ALCHEMY.BIN"}` 就是错误用法——它的模式判定应挂在**模式切换的实际写点**
   （`ALCHEMY.BIN` 的 `label_000026cc` = `mov (local-int 11ad3) (local-int 3f7)`），
   或已有的循环尾 jmp（`ALCHEMY_SCRIPTLET_JMP_POS` = 0xD50）上，而不是全指令订阅。
2. **完全固定的数据在启动阶段准备好，不用运行时 cache**：`SYS4INI.BIN`（根索引）+ `APPEND0N.AAI`
   （区索引）+ `start()` 期 `mountScriptBins` 合成的 zone-6（`0x06000000 + i`）是完整集合；
   不支持运行期追加 / 重载。`ctx.at` 的 `script` 名在这里解析成 id，之后只比整数。
   （更正：`DATA1.AAI` 不存在；DATA1..8 是 ALF 数据体，索引在 `SYS4INI.BIN`。）
3. `vortex-hud` 的"动态 BIN"也是**启动时** `start()` 里 mount，之后不再变 ⇒ 不构成运行期例外；
   索引在 `startAll` 之后（mount 全部完成、引擎 boot 之前）构建即可。

## 修法（按序）

1. **形态校验**：从 `AtWhere` 删掉 `{script}` 单键（`plugin.d.ts`）。`pnpm typecheck` 已经包含
   `apps/emulator-lift/scripts/plugins/tsconfig.json` 与 `examples/tsconfig.json` ⇒ **类型拒绝本身就是门禁**，
   ⛔ 不再为它加运行期测试（那只是把同一条声明再断一遍）。QuickJS binding 若保留一句运行期拒绝，
   只为防外部 JS，同样不需要守卫用例。
2. **启动索引**：`startAll` 之后构建一次 `name → id`（根 + APPEND*.AAI + 已 mount 的 zone-6）；
   已注册 / 之后注册的 `AtWhere` 在**登记时**解析成 `script_id`，未命中 ⇒ **注册失败**（名字打错不能静默永不命中）。
   `{script,pos}` / `{script,opcode}` 之后只比 `(id, pos/opcode)`，⛔ 不在 probe 里解析名字。
3. **删 `{script}` 全指令路径**：`matchEntry` 的 `Script` 分支与 `frameName` 热路径一起消失；
   `InstrHookStatus` 的 `name_resolves` 只作诊断（正常 0）。
4. **改 `alchemy-helper`**：删 `ctx.at({script})`；把 mode / hover 读移到已有的
   `{script,pos:ALCHEMY_SCRIPTLET_JMP_POS}` 与输入读点；面板清屏 / 模式门仍按键或 jmp 拍推进。
5. **验证（不新增单测）**：AGENTS §16/§18 —— 新增测试默认"不写"；这里没有新的用户可见不变量值得一条永久
   守卫。验证用已有产品路径：`scenario-save17-alchemy-*` 跑 ALCHEMY（索引解析 / 模式门 / 材料跳转），
   SAVE23 G0/G1/G2 复跑（卡顿回到 G2 水平，同机交替 ≥3 跑）。`name_resolves` 只作一次性诊断读数，⛔ 不进 test。
6. **验证**：G0/G1/G2 复跑（命令见 `.tmp/plugin-profile/alchemy-lag-report.md` §1）；
   期望 G1 ≈ G2；读数写进报告，⛔ 不把单次墙钟当断言。

## 风险

- 启动索引需要一个索引读取器（S4 头 / LZSS 目录 / 区表）；必须用真实安装树 + 合成 zone-6 两种输入各测一次。
- `startAll` 的顺序：索引必须在所有 `start()` 的 mount 之后、引擎 boot 之前构建。
- 名字大小写 / CP932：索引比较口径必须与 `MarkerSampler` 的名字一致（脚本名是 ASCII 文件名，仍需定口径）。
- 删 `{script}` 形态是 **API 破坏**：仓库内先 `rg 'at\(\{ *script'` 清理；发行插件若用到，按"必须给触发点"改。
- 设计稿：`repo:docs/03-emulator/plugin-hook-gate-design.md`（O(1) 门 / 采样序列表 / 删 patch 的 §13）。
