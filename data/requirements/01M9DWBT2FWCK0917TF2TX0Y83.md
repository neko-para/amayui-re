# 插件宿主 hook：{script} 订阅名字失配时每拍重解析（alchemy-helper 在 FIELD 尖峰 +36.8% / 5 帧 +608 ms）

- id: REQ-01M9DWBT2FWCK0917TF2TX0Y83
- type: req
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [plugin, perf, hook]

## 现象

SAVE23 → FIELD 点击后的第二尖峰与"点击后一簇 5 个绘制帧"在**只加载 `alchemy-helper`** 时明显变慢；不加载插件很快，
`hud + vortex-hud + adv-jp-hover` 三个一起几乎无影响。`alchemy-helper` 与 FIELD 无关 ⇒ 不是插件业务逻辑。

同机交替、每组 ≥3 跑、取中位（win32 · RelWithDebInfo · `--profile`；读数来自
`.tmp/plugin-profile/alchemy-lag-report.md`）：

| 组 | 第二尖峰（≈202.7 M insns） | 点击后 5 帧合计（≈0.612 B） |
|---|---:|---:|
| G0 无其它插件 | 578.0 ms | 2344 ms |
| G1 `alchemy-helper` | **790.9（+36.8% / +212.8 ms）** | **2952（+25.9% / +608 ms）** |
| G2 `hud+vortex-hud+adv-jp-hover` | 640.0（+10.7%） | 2587（+10.3%） |
| G3 只装一条 `{script}` no-op 临时插件 | 780.8（+35.1%） | 2887（+23.1%） |
| G4 同条目改 `{script,pos}` | 626.4（+8.4%） | 2350（+0.2%） |

`insns` 组间差 ≤0.01% ⇒ 不是 guest 语义变化。G1 的 `plugin-profile:` 全部 JS = **0.478 ms**
（`alchemy-helper` 在 FIELD 里 `at` 命中 0 次）⇒ 不是 JS 回调成本。

## 根因（已确认）

`ctx.at({script})`（`InstrHookForm::Script`，无 pos）在**名字不匹配**时每一条脚本指令都重新解析脚本身份：

1. `apps/emulator-lift/src/host/instr_hook.cpp:1198` 的 `Frame f;` 是每次 probe 的局部量；
   `:58` 的 `name_tried` 每拍重置。
2. `matchEntry`（`:444`）的 `Script` 分支没有 pos 前置判据；`e.script_id == 0` 时调
   `frameName`（`:428`）→ `resolveScriptName`（`:411`）。
3. 名字不等 ⇒ `return false`；`Entry::script_id` **唯一写回**在 `:1234`（`matchEntry` 返回 true 之后）
   ⇒ 不命中就永远不缓存。
4. 每次解析 = `MarkerSampler::sampleIdentity`（`core/engine_marker.cpp:256`，5 次读 + 页检查）+
   `resolveName`（`:360` → `resolveIdName` 的 CP932→UTF-16→UTF-8 两次堆分配）。
5. 量化：中间 5 帧 954,343 次派发，G3−G0 = +542 ms、G1−G0 = +608 ms ⇒ **0.57–0.64 µs/次**；
   全 run 1.109 M 次 ⇒ 约 0.6 s/run 的纯宿主税。

对照：`{script,pos}` 先比 `f.pos`，不匹配直接返回 ⇒ 不解析名字（G4 ≈ G0；hud/vortex/adv-jp 用的是
`{script,pos}` / `{opcode}` / 无 `at`）。

## 最小修法（候选，未实施）

**在 `Entry` 上加负缓存**：`script_miss_id` + `script_miss_known`，`matchEntry` 改收 `Entry&`，
在"解析成功且名字不等"时写入；后续同 id 直接 miss。与现有 `script_id` 互为镜像，命中语义逐位不变。

- ⛔ **只能缓存"解析成功且名字不等"**：`frameName` 失败（插件 START 早于名字表装载）必须不缓存，
  否则条目会被永久钉死。
- 同 id 换名字的失效风险与现有 `script_id` 同级（后者也从不失效）。
- 备选（更通用）：`frameName` 层做全局 `(engine, id) → name` 正缓存；键必须含引擎实例基址，
  且 `InstrHit::script` 不能指向 memo（生命周期只有本拍）。

## 守卫（必须能红）

`tests/instr_hook.cpp` 已有 `kScript` / `kOtherScriptId` / `dispatchAt(script_id)` 夹具。
给 `Entry` / `InstrHookStatus` 加只读计数 `name_resolves`，用例：
订阅不匹配脚本连打 100 拍 ⇒ 断言 **`name_resolves == 1`**（修复前 100 ⇒ 红）；
另加"先 id=3 miss、再 id=4 命中"与"名字降级那一拍不缓存、补上名字后必须命中"两条。

## 复现

```powershell
# 详见 .tmp/plugin-profile/alchemy-lag-report.md §1；G0/G1 命令只差 --plugin alchemy-helper
# 公共：SAVE23 私有 appdata + --plugin scenario-save23-field --profile --profile-slow-frames 32
```
