# 插件宿主 hook：{script} 订阅名字失配时每拍重解析（alchemy-helper 在 FIELD 尖峰 +36.8% / 5 帧 +608 ms）

- id: REQ-01M9DWBT2FWCK0917TF2TX0Y83
- type: req
- status: done
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- verify: apps/emulator-lift/tests/CMakeLists.txt#instr-hook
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

## 修法（按序；Phase 1 已落 = `d22a8748`）

1. **形态校验（已做）**：`AtWhereAt` 只留 pos/script+opcode/opcode；`at` 注册期拒绝 `{script}` 与 lo/hi，`once`/`waitAny` 保留五形态；`range_too_wide` 上限 0x1000。
2. **启动索引（已做）**：`startAll` 前建根+APPEND、start 期 mount 追加、末尾 `freeze`；`SYS4INI` 21,109 + `APPEND01..05` 3,971 = 25,080 条；`AtWhere` 登记期解析，未命中 TypeError；probe 只比 `(id,pos/opcode)`。
3. **`{script}` 全指令路径（已做）**：`InstrHookWhere`/`Entry` 带 `script_id`，`matchEntry` 有 id 时只比 `f.id`；`frameName` 只在 `kNoScriptId`（Phase 2b 的哨兵；根 id 0 是合法 id）回退。
4. **alchemy-helper / field-point（已做）**：删整本订阅，mode/hover 移到 0xD50 + 输入读点；field-point 的 `tick.patch` 改 0x3BC + `edit.local.set(12,1)`。
5. **验证**：`scenario-save17-alchemy-*` + SAVE23 G0/G1/G2（已跑：G1≈G2，spikeB −3.3%/mid5 −3.8%）；AGENTS §16/§18，不新增单测。
6. **Phase 2b（已收口）**：删 `tick.patch`/`InstrPatchKind`/pending 链（scriptlet 留窄 redirect）+ O(1) BIN/opcode 门；由 `REQ-01M9EBPVAG7P4F0CYE9ANNH5GY` 落地，见 `repo:docs/03-emulator/plugin-hook-gate-design.md` §13。
## 风险

- 启动索引需要一个索引读取器（S4 头 / LZSS 目录 / 区表）；必须用真实安装树 + 合成 zone-6 两种输入各测一次。
- `startAll` 的顺序：索引必须在所有 `start()` 的 mount 之后、引擎 boot 之前构建。
- 名字大小写 / CP932：索引比较口径必须与 `MarkerSampler` 的名字一致（脚本名是 ASCII 文件名，仍需定口径）。
- 删 `{script}` 形态是 **API 破坏**：仓库内先 `rg 'at\(\{ *script'` 清理；发行插件若用到，按"必须给触发点"改。
- 设计稿：`repo:docs/03-emulator/plugin-hook-gate-design.md`（O(1) 门 / 采样序列表 / 删 patch 的 §13）。
