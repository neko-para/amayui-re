# scriptlet：运行期 `ops` 与构建期字节镜像（口径 / 设计 / 已实现边界）

> 日期：2026-12-06 · 工作树 `E:\Projects\amayui-re`（main）· win32
> 本文是**设计 / 口径文档**，不是 `scripts/<NAME>.md` 那四节脚本分析。
> 一句话：`tick.scriptlet(ops)` = **运行期**把白名单 ops 编码成 guest 字节；`tick.scriptletImage(bytes, opts?)` =
> **构建期**已编码的镜像，宿主只拷贝 + 可选回填 param + 追加尾条。两者共用**同一台**机器（arena / active /
> 入口 / one-shot / 回执），差别只在"字节是谁编码的"。
> ★ **复制 / 重定位（§3）与文本编译（§4）只是设计，未实现**；§6 只列**已跑**的读数与守卫；§7 逐项区分。
> 数字一律 **16 进制**（脚本视图 / 编码里的数就是 hex）。坐标口径：`pos = 0x3C + (pc − body)`。

---

## 0. 落点（改哪里）

| 面 | 落点 |
|---|---|
| JS 声明 | `apps/emulator-lift/scripts/plugins/plugin.d.ts:143-156`（`ScriptletOp`）· `:157-163`（`ScriptletImageOptions`）· `:175-193`（`Tick.scriptlet` / `Tick.scriptletImage`） |
| JS 入口 | `apps/emulator-lift/src/ui/script_quickjs.cpp:3842`（`jsTickScriptlet`）· `:4087`（`jsTickScriptletImage`）· 成员注册 `:4349-4350`；opts 严格字段解析 `:4018-4085` |
| 宿主 | `apps/emulator-lift/src/host/instr_hook.h:326-426`；`instr_hook.cpp:331-342`（入口校验）· `:355-375`（安装尾段）· `:762-826`（ops 编码器）· `:828-875`（ops 入口）· `:877-916`（image 入口）· `:282-324`（active 栈 / 槽分配） |
| 语言无关接口 | `src/ui/plugin.h:188-195` · `src/plugin/plugin_host.h:186-188` · `src/plugin/plugin_host.cpp:773-781` |
| 字节真源（已入库） | `apps/emulator-lift/scripts/plugins/lib/scriptlet-plans.ts`（`LOAD_STAGE_PLAN` + `LOAD_STAGE_PARAM_OFFSET`） |
| 守卫 | `tools/test/scriptlet-plans.test.mjs`（pure，3 条）· `tests/instr_hook.cpp:1699-1867`（`instr-hook/scriptlet-image`，注册 `:2037`）· `tests/plugin_runtime.cpp:4030-4099`（`plugin/scriptlet-image`，注册 `:5342`） |
| 第一个消费者 | `routes/scenario-save19-map-unit-query.ts`（读数与坑见 `map-units.md` §5 / §5.1） |
| 合同（TS 侧） | `plugin-runtime.md` §4.15a |

---

## 1. 两种输入（同一台机器）

### 1.1 对照

| | `tick.scriptlet(ops)` | `tick.scriptletImage(bytes, opts?)` |
|---|---|---|
| 输入 | 白名单 op 数组（4 种） | **字节数组**（已编码） |
| 谁编码 | **宿主**（运行期，`instrHookScriptletBuild`） | **构建期**（人 / 工具 / `.ts` 常量） |
| 上限 | 最多 **16** 条 op（`kScriptletMaxOps`） | 长度 4 的倍数、≤ **0x1F4 = 500** B |
| 结构错 | 非数组 / 未知 op / 未知字段 / 非 0..2^32−1 整数 / >16 条 ⇒ **TypeError** | 非数组 / 元素非 0..255 整数 / opts 非对象 / 未知字段 / 非 0..2^32−1 整数 ⇒ **TypeError** |
| param | ⛔ 无（value 写在 op 里） | `{paramOffset?, paramValue?}`：**裸 u32** 回填 |
| 尾条 | 宿主自动加 12 B | 宿主自动加 12 B（镜像本体**不含**尾条） |
| 回执 | `{accepted, applied, code?}` | 同左 |
| 语义 | 一组**结构性安全**的原语（`0x2 exit` / `0x9 exit-script` / `0x1 abort` 在 API 上不可表达） | **任意字节**（宿主不解析指令流，见 §2.5） |

### 1.2 共用骨架（两条入口逐条同源，⛔ 不是两套执行器）

1. **入口容器**：本拍命中的指令必须是 **`0x8C jmp`**、操作数 1 的 `type == 0`、raw 可读、
   `body != 0 && pc >= body`；否则 `bad_entry`（`scriptletEntryRaw`，两条入口共用）。
2. **arena**：`0x39000000`，首次使用 `commitZeroed(0x39000000, 0x2000, "scriptlet")`；
   单槽 **0x200** B、共 **8** 槽（`kScriptletArenaEa` / `kScriptletArenaBytes` / `kScriptletSlotBytes` /
   `kScriptletSlotCount`）。
3. **payload 布局**：`[编码后的字节] + 尾条 12 B`；尾条 = `8C 00 00 00 · 00 00 00 00 · <入口 jmp 原 raw>`。
   镜像入口把尾条接在 `len` 之后；ops 入口由编码器写到末尾。
4. **入口改写**：`delta = (slot − body) >>> 2`，写进入口 `[pc+8]` 的是**私有单槽重定向**
   `ScriptletRedirect{armed, addr, raw, written}`（`addr = pc + 8`）：安装时只**武装**，probe 在
   `on_hits` **之后**应用，下一拍派发前 / `scriptletReleaseAll()` 按 CAS（`当前值 == written`）收回原 raw
   （`body` 必须可换算、`slot > body` 且 4 字节对齐，否则 `bad_entry`）。
5. **active 栈 / 隔离**：`scriptletInstall` 把 `{slot, start = slot, end = slot + len, frame_cur}` 压栈；
   probe 在**匹配插件之前**调 `scriptletSettle` —— pc 在 arena 内 ⇒ **不派发任何 handler**；pc 回脚本体 ⇒
   只弹"创建者帧自己"的层（`call-script` 切子帧时父层保留）。
6. **`pos` 在 scratch 无效**：probe 走到 `pc` 不在脚本体（`body == 0 || pc < body || pc − body > 16 MiB`）
   直接 return ⇒ `Tick.now.pos = 0`、`{script}` 形态不会误命中。观测只在**入口 / 出口**。
7. **回执口径**：`applied = true` 只表示"payload 写完 + param 写完 + 入口重定向已武装 + 压栈"，
   **不表示指令已经执行**（§5 #9）。

---

## 2. 镜像契约（**已实现**）

### 2.1 d.ts 形状

```ts
export interface ScriptletImageOptions {
    readonly paramOffset?: number;   // bytes 内字节偏移，4 对齐
    readonly paramValue?: number;    // 裸 u32（⛔ 不 ENC）
}
scriptletImage(bytes: readonly number[], opts?: ScriptletImageOptions): Receipt;
```

### 2.2 `bytes`

| 判据 | 失败 |
|---|---|
| 每个元素是 **0..255** 的整数（`d == floor(d)`，⛔ 不截断小数） | **TypeError** |
| 长度是 **4 的倍数** | 回执 `bad_bytes` |
| 长度 **≤ 0x1F4（500）**（= 槽 0x200 − 尾条 12） | 回执 `bad_bytes` |
| **不含**尾条 `jmp`（尾条由宿主加，因为 `resume_raw` 只有运行期知道） | —（构建期责任） |
| 长度 **0** 允许：槽里只有尾条 `jmp <入口原 raw>`（与 `scriptlet(ops = [])` 同形） | — |
| ⛔ 不校验镜像内部指令结构（argc / `exit` / 操作数 type / 是否落在指令边界） | —（见 §2.5） |

★ 长度非 4 倍数时 JS 层**不逐元素读**（只把真实长度交给宿主）⇒ 回执 `bad_bytes`，不是 TypeError。

### 2.3 `opts.param`

| 判据 | 失败 |
|---|---|
| `paramOffset` 是 **4 字节对齐** | `bad_param` |
| `offset + 4 ≤ bytes.length`（判据按**镜像本体**长度，⛔ 不按槽 0x200） | `bad_param` |
| 只给 `paramValue`、没给 `paramOffset` ⇒ `malformed`（⛔ 不猜 0 偏移写坏首 dword） | `bad_param` |
| `paramValue` 是 **0..2^32−1** 的整数；写进去的是**裸 u32 小端**（⛔ 不 `encodeInt`） | TypeError |

★ 典型用途 = `mov (global-int id) <立即数>` 的 value 字（`LOAD_STAGE_PLAN` 的偏移 **16**，§6.1）。

### 2.4 宿主顺序与回执码（image 入口）

顺序（前一步失败就不再走后面；**任一步失败都不写一个字节、不占槽**）：

`no_such_hook` → `once_tick` → `not_hit` → `bad_entry` → `bad_bytes` → `bad_param` →
分配槽（`no_slot`）→ 写 payload / 写 param（`bad_target`）→ 武装入口重定向（本窗口已有一次 ⇒ `no_slot`）
→ 压 active。

| 码 | 触发 |
|---|---|
| `no_such_hook` | handle 已不在条目表 |
| `once_tick` | 命中来自 `ctx.once` 的临时条目（没有落地的地方） |
| `not_hit` | 不在派发窗口 / 不是本拍命中（`hit_serial != probe_serial`） |
| `bad_entry` | 本拍不是 `0x8C jmp` / 操作数 1 `type != 0` / raw 读不出 / body 不可换算 |
| `bad_bytes` | 长度非 4 倍数 / > 0x1F4 / 非空指针为空 |
| `bad_param` | 未 4 对齐 / 越出镜像 / 只给值没给偏移 |
| `no_slot` | 8 个 active 槽全占；**或**同一次 `on_hits` 里已经有一次入口重定向在等应用（单槽 ⇒ 后到者拒绝，零副作用） |
| `bad_target` | param 写不进槽 |

`tick.scriptlet(ops)` 的 JS 可见码 = 上述去掉 `bad_bytes` / `bad_param`，加上 `bad_op` / `too_many_ops` /
`out_full`（编码器：未知 `ScriptletOpKind` / >16 条 / payload 超槽）。`null_out` / `null_ops` 是内部码，
JS 面到不了。

### 2.5 信任边界（★ 最容易被误解的一条）

`tick.scriptletImage` 是 **"构建期产物、运行期只 apply"** 的接口：

- 宿主**只**保证：长度 / 对齐 / 落槽 / 入口容器 / param 范围 / 尾条；
- 宿主**不**保证：镜像里的指令流能解码、argc 与指令表一致、没有 `exit`、没有换帧、没有登记型目标、
  没有指向载荷外部的 raw、`movLocal` 的槽号在当前帧内；
- 也**不**校验 `sha256` / 源脚本 / `pos` 区间 —— 它拿到的就是字节，没有 `SourceRef` 可核。

⇒ 字节正确性的责任在**构建期**（人 / 工具 / 守卫），与 §3 / §4 的设计口径一致；
⛔ 不要因为回执 `accepted/applied = true` 就认为"镜像语义正确"（§5 #9、`map-units.md` §5.1 的实测）。

---

## 3. 复制 / 重定位一段已有代码（**设计，未实现**）

> 本节是评估结论，不是现状：宿主**没有** `tick.scriptletCopy` / `scriptletPlan` / plan 注册表。
> 出处：`.tmp/scriptlet/copy-eval.md`（只读评估，未实现、未跑）。

### 3.1 控制流 raw 的坐标（先纠正一条常见误解）

`0x8C jmp` / `0x8F call` / `0xA0 jcc` 的 raw **不是 PC 相对，而是"body 内 dword 下标"**：

```text
PC  ← body + 4 × raw
raw = (target − body) >>> 2
pos = 0x3C + (target − body)          // 视图 label / InstrHit.pos 的坐标
```

（`data/spec/chapters/60-ops-frame.md:17,40,248`；经 `.tmp/scriptlet/copy-eval.md` §1.2 核对）

⇒ 推论：

1. **外部目标**（同 body 里的别的 label）**逐字复制仍指向原位置**，不需要重算；
2. 只有指向**被复制区内部**的 raw 要重算：`raw ← slot_delta + (dstOff >>> 2)`，
   `slot_delta = (slot − body) >>> 2`；
3. 跨 body（跨脚本 / 换帧 / 换安装）时外部目标才失效 ⇒ 必须 `map` 或拒绝；
4. `label_XXXXXXXX` 的数值 **== 运行期 `pos`**（都是 `0x3C + raw*4`）⇒ 选段可以直接用视图标签写。

**长度槽不用复制也不用修**：直线指令的 handler 进门写 `2·argc + 1`，控制转移按自己的 argc 写；
复制顺序 / 边界不变 ⇒ 推进自动正确。唯一必须补的是**尾条 `jmp`**（让最后一条之后的分派器推进不越过载荷）。

### 3.2 最小模型

```ts
interface SourceRef { script: string; lo: number; hi: number; sha256: string; headerLen: number; }
interface Insn      { opcode: number; argc: number; args: {type: number; raw: number}[];
                      srcPos: number; dstOff: number; }
interface Reloc     { insn: number; arg: number; kind: "payloadDword"; add: number; }
type ExternPolicy   = { mode: "keep" } | { mode: "map"; map: Record<number, number> } | { mode: "reject" };

interface CopyPlan {
    source: SourceRef;                                  // lo/hi 是 pos；headerLen 必须 0x3C
    entry:  { containerPos: number };                    // 被劫持的那条 0x8C jmp
    resume: { kind: "container" } | { kind: "pos"; pos: number };
    insns: Insn[]; relocs: Reloc[]; extern: ExternPolicy;
    guard: { srcSha256: string; insnCount: number; byteLen: number };
}
```

- `lo/hi` 用 **pos**（配置者不需要换算）；`Insn` 只保留格式层五列，**不含语义名**；
- `Reloc` 只描述"载荷内目标"；外部目标同 body 时不动；
- `ExternPolicy` 是**一个计划一份**：`keep` 只对"执行帧脚本 == source.script"成立，`map` 必须逐条给。

### 3.3 闭环检查

**构建期**（有完整脚本 + `instruction-set.json`）：

1. **范围**：`lo >= 0x3C`、`hi > lo`、两者 4 对齐、`hi − 0x3C <= 16 MiB`、`headerLen == 0x3C`；
2. **解码**：按 `argc` 切分，要求最后一步**正好**落在 `hi`（越界 `decode_overrun`，未知 opcode `decode_unknown`）；
3. **边界集** `S = { insn.srcPos }`；
4. **逐个位置操作数**（`isLabelArgument` 的 10 个 opcode，`packages/age-format/src/asm/types.mts:116-128`）：
   - `raw == 0xFFFFFFFF` ⇒ 哨兵，原样保留，不加 reloc；
   - `targetPos = 0x3C + 4·raw ∈ [lo, hi)` ⇒ **内部目标**：必须是指令首（∈ `S`），且该指令属于**立即转移**族
     （`0x8C/0x8F/0xA0`）；登记型指令的内部目标 ⇒ `forbidden_op` / `dangling_payload_target`；
   - 外部目标 ⇒ 按 `ExternPolicy` 处理（`reject` ⇒ `external_unmapped`；`keep` ⇒ 运行期要求同脚本；
     `map` ⇒ 必须命中）；
5. **落空 / 尾条**：最后一条不是无条件转移（`jmp raw != 0xFFFFFFFF` / `ret`）就追加尾条；最后一条是 `jcc` 也**仍要尾条**
   （存在"不跳"的落空路径）；
6. **准入**：不在白名单的 opcode ⇒ `forbidden_op`（**报 opcode + srcPos**，不是只报"失败"）；
7. **大小**：`payloadLen <= 0x200`、指令数在推广上限内（超 ⇒ `out_full` / `too_many_ops`）。

**运行期**（host，先静态门再落盘）：

1. `source.script == 当前帧脚本`（否则 `external_body_mismatch`）；
2. `sha256(整本脚本体) == source.sha256`（**整本**，至少覆盖复制区 + 所有外部目标指令；只校验复制区会漏
   "外部目标被改"），否则 `src_drift`；
3. 入口：当前 `pc` 是 `0x8C` / `type 0` / 对应 `pos == entry.containerPos`，否则 `bad_entry`；
4. 校验 → 分配槽 → 写 payload → 写 reloc → patch 入口 → push active；
   任一步失败都**不 patch 入口、不消耗槽**（与现有 `scriptletInstall` 同序）。

### 3.4 v1 / v2 边界

**v1 = 形状 1（prologue）+ 目标全在复制区外**：

```text
容器 jmp（原 raw = R） ──patch──▶ scratch: [复制区 lo..hi] + 尾条 jmp R
```

- 复制区是**连续直线段**（可含 `jmp/jcc`，但**所有**位置目标必须 `∉ [lo, hi)`）；入口 = 容器 `0x8C jmp`；
- ⛔ **禁 `call`**：`scriptletSettle` 把"pc 不在 arena 且 `frame_cur == cur`"判为已离开 scratch ⇒ 同帧外部
  `call` 会在 helper 还没 `ret` 时就中途弹层，槽可被另一个 scriptlet 覆盖；
- ⛔ 禁 `ret` 收尾（空返回栈未定义）、禁 `0x03 call-script` / `0x6` / `0x8` / `0x9`（换 body / local 池）、
  禁登记型（`0x7B/0x90/0xA2/0xA3/0xCC/0xFB/0xD4`，把目标写进比载荷活得久的状态）、禁 `exit`；
- 判据是**可机械检查的**：「没有 label 操作数落在 `[lo,hi)`」比「没有控制流」更准确；
- ★ 复制 ≠ 建立调用上下文：被复制块的隐含前置（帧号 / local 池 / 返回栈 / 状态字）必须与运行现场一致。

**v2 = 内部闭环**：所有内部目标 ∈ `S`、逐条 `Reloc`、`call` 图环检测（有环 ⇒ `recursive_call`）、
外部 `call` 要先修 settle（跟踪返回点 / 以尾条为界）。v1.5 可先做"完整 leaf 函数（以 `ret` 收尾）"，
但它需要新 op（`0x8F` 指向 scratch）与返回栈语义的单独读数。

### 3.5 失败码（候选，未实现）

`src_range` / `src_unknown` / `src_drift` / `decode_overrun` / `decode_unknown` / `bad_entry` / `loop_open` /
`external_unmapped` / `external_body_mismatch` / `forbidden_op` / `out_full` / `too_many_ops` /
`recursive_call` / `bad_target` / `no_slot` / `plan_unknown`。

---

## 4. 文本 → 字节码子集（**设计，未实现**）

> 现状：**没有**编译器、没有 plan 注册表。已入库的"静态 plan"是**手写字节常量**
> （`lib/scriptlet-plans.ts`），不是编译产物。`tick.scriptletImage` 只是它的运行期 apply 口。

### 4.1 语法子集（v1）

```text
# 整行注释 # / ;
L0:                                  # 载荷内 label（可选）
  mov (global-int 708001) 3          # 助记符可省；operand type 必填
  jcc (global-int 16dc) ffffffff L1  # 外部 pos 用 label_XXXXXXXX；-1 哨兵
  call-script 51f1
L1:
  jmp -1
```

- **助记符可省**：`instructionForToken` 先查 name/aliases，再按 `iXXX` 反查 opcode
  （`packages/age-format/src/asm/opcodes.mts:127-133`）⇒ 无名指令也能用 `iXXX` 编；
- **operand `type` 不能省**：`instruction-set.json` 只有 `opcode/argc/name/aliases` 四列，**没有 type**
  ⇒ 裸 hex 一律按 `type 0`；`global-int` = **3**、`local-int` = **9**、float = **1**（由文本显式写，
  `types.mts:83-85`）；`argc` 来自表，文本操作数个数必须等于 `argc`，否则 `argc_mismatch`；
- 编码：`[u32 opcode] ( [u32 type] [u32 raw] ) × argc`，长度 `4 + 8·argc` 字节，全部小端；
- ⛔ v1 不做：字符串、数组块（`0x64` 的数组引用）、v5 字符串区、`[...]`。

### 4.2 构建期 vs 运行期

```text
构建期：text / .BIN ──compile─▶ { bytes, relocs, insns, sha256 }   （Node + packages/age-format）
运行期：planId / bytes ──host──▶ memcpy(slot, bytes) + 写 relocs + 回填 param + patch 入口
```

| 维度 | 构建期（Node + `age-format`） | 运行期 host | 运行期 JS |
|---|---|---|---|
| 文本解析 | ✅ 有 RegExp / JSON / 现成 `assemble.mts` 同源逻辑 | 需新 parser（不划算） | ⛔ 沙箱**没有** RegExp / JSON / TypedArrays（`script_quickjs.cpp:21-23`） |
| 指令表 | ✅ `instruction-set.json` 随包 | 只按 `relocs` 写，无需 argc 表 | ⛔ 不该把表塞进插件 |
| 可审计 | ✅ 产物可 diff / `sha256` / 离线反汇编 | ⚠ 只能靠日志 | ⛔ 不可审 |
| 源漂移 | ⚠ 快照会过期（见 §5 #1） | ✅ 可 live 读 | ⚠ 看不到 guest |

⇒ **建议的接口**：构建期纯函数 `compileFragment(text, opts)` / `compileCopyPlan({script,lo,hi,…})`；
插件安装期 `ctx.scriptlet.register(id)`；命中时 `tick.scriptletPlan(planId)`。三者都**未实现**。
⛔ 不要退化成"运行期在 JS 里拼字节 / 解析文本"。

---

## 5. 风险（按后果排序）

| # | 风险 | 机制 / 现状 |
|---|---|---|
| 1 | **源脚本漂移** | 脚本体是平坦 RW；帧重载 / 换安装 / 宿主或引擎写脚本体都会让**构建期快照过期**。⇒ 做复制必须 live 读 + **整本 sha256**（至少复制区 + 所有外部目标），失败 `src_drift`。**当前 image 接口不做任何 sha256**（§2.5）。 |
| 2 | **frame / local 绑定** | `local-int` 的 id 是**当前帧**的 int 槽号；换帧 / 换 body 后全部失效。镜像里若含 `mov (local-int id)` 而 `id >= int_count`，宿主不解析 ⇒ 引擎静默写坏相邻槽。⇒ 构建期按目标帧的 `int_count` 出计划；运行期只能靠 `tick.scriptlet` 的 `movLocal`（它**会**判 `bad_target`）。 |
| 3 | **0x200 槽太小** | 单槽 0x200 B，镜像本体 ≤ 0x1F4（500 B）；复制一个完整函数很容易超。⛔ 不静默截断：构建期必须 ≤ 500，超出就是"计划不成立"，要更大就另立大槽类并重算 arena。 |
| 4 | **头 0x44 vs 0x3C** | `pos = 0x3C + (pc − body)` 是编译期常量（`engine_marker.h:54`、`instr_hook.cpp:24`）；v5 头是 0x44（本语料**零出现**，`engine_marker.h:50`）。用 v5 坐标造出来的 `lo/hi` / `paramOffset` / `callGuest pos` 会整体偏 8 B ⇒ 复制 / 编译路径必须显式拒绝 `headerLen != 0x3C`（image 接口没有 `headerLen` 字段，风险落在**造字节的一方**）。 |
| 5 | **scratch 里 `pos` 无效** | probe 在 pc 不在脚本体时直接 return ⇒ `Tick.now.pos = 0`、`{script,pos}` / `{script}` 不会命中；scriptlet 期间的存档位置下标可能是 −1（前序评估 `.tmp/scriptlet/scriptlet.md` §6.5 #8）。⇒ 观测只在入口 / 出口，别在 scratch 内部等位置。 |
| 6 | **外部 `call` 的中途弹层** | `scriptletSettle` 判"pc 离开 arena 且 `frame_cur == cur`"为已离开 ⇒ 同帧外部 `call` 在 helper 未 `ret` 时弹层，槽可被覆盖。⇒ v1 禁外部 `call`；镜像接口**不会**替你拦（要支持得先修 settle）。 |
| 7 | **登记型指令的悬垂目标** | `0x7B/0x90/0xA2/0xA3/0xCC/0xFB/0xD4` 把位置写进帧 / 选项表 / 回调表（比载荷活得久）⇒ 载荷槽释放后是悬垂 code pointer。⇒ 复制白名单整条禁；镜像接口不检查。 |
| 8 | **u32 小端写反** | 镜像字节是"直接执行"的：`0xB222` 写成 `b2 22 00 00` = 0x22B2（另一个 global），`mov` 静默写错目标、回执仍 `accepted/applied = true`。已实测踩过（`map-units.md` §5.1），现有守卫 `tools/test/scriptlet-plans.test.mjs`。 |
| 9 | **回执 ≠ 语义生效** | `applied = true` 只到"写进 guest + 入口覆盖被接受"。镜像入口后面的条件分支可能跳过、`mov` 可能写错 global、`SETSTAGE` 可能没执行 ⇒ 必须用**副作用 / 入口 hits / 下一拍同点读数**证明（`map-units.md` §5.1 的"活口判据"就是这条）。 |

---

## 6. 已验证（读数与守卫）

### 6.1 `LOAD_STAGE_PLAN`：32 B 镜像（已入库，已跑）

`lib/scriptlet-plans.ts` = `mov (global-int 0xB222) <param>`（`0x55`，20 B）+ `call-script 0x510A`（`0x03`，12 B），
8 个 u32 小端：

| 偏移 | 字节 | u32 | 含义 |
|---|---|---|---|
| 0 | `55 00 00 00` | 0x00000055 | `mov` |
| 4 | `03 00 00 00` | 0x00000003 | 操作数 1 type = `global-int` |
| 8 | `22 b2 00 00` | 0x0000B222 | 操作数 1 id = `b222`（当前 / 预览地图号） |
| 12 | `00 00 00 00` | 0 | 操作数 2 type = raw |
| **16** | `00 00 00 00` | 0 | 操作数 2 value ⇒ **`paramValue` 写这里**（`LOAD_STAGE_PARAM_OFFSET = 16`） |
| 20 | `03 00 00 00` | 0x00000003 | `call-script` |
| 24 | `00 00 00 00` | 0 | 操作数 1 type = raw |
| 28 | `0a 51 00 00` | 0x0000510A | `SETSTAGE.BIN`（ALF 文件表下标） |

宿主再追加 12 B 尾条 `8C 00 00 00 · 00 00 00 00 · <入口原 raw>` ⇒ 正好 44 B（与
`tick.scriptlet([movGlobal, callScript])` 的编码逐字节相同）。消费方式与运行期证据见
`map-units.md` §5（`tick.scriptletImage(LOAD_STAGE_PLAN, {paramOffset: 16, paramValue: mapNo})`）。

### 6.2 守卫与读数

| 判据 | 命令 / 用例 | 读数（出处） |
|---|---|---|
| 8 个 u32 逐值 + `0xB222` 的**字节**是 `22 b2` + `paramOffset = 16` | `node --test tools/test/scriptlet-plans.test.mjs` | **3/3 pass**；把 `22 b2` 改回 `b2 22` ⇒ **2 条红**（`map-units.md` §3） |
| 32 B 镜像逐字节落槽 / param 裸 u32 / 尾条 / 入口 delta / active / 失败码 / 500 B 与 0 B 边界 | `instr-hook/scriptlet-image`（`tests/instr_hook.cpp:1699`） | `instr-hook: 846 checks, 0 failures`（2026-12-06 / win32，出处 `.tmp/scriptlet/impl-image.md` §3-4） |
| 变异：尾条 opcode 临时改成 `0x8D` | 同上 | **3 条 FAIL**（`slot+32` / `slot+500` / 0 B 的 `slot+0`）、`846 checks, 3 failures`、exit 1；还原后全绿 |
| JS 层真派发：image 与 ops 在同一 jmp / 同一 Tick 上**逐字节相同** | `plugin/scriptlet-image`（`tests/plugin_runtime.cpp:4030`） | `plugin-runtime: 1634 checks, 0 failures`；槽 = `55/3/B222/0/12 ‖ 03/0/510A`（偏移 16 = param 12）、尾条 `8C/0/0x53`、入口 `[pc+8] = (slot−body)>>2`、active 1→0 |
| 编译 / 回归闸门 | `ctest --test-dir out -R "instr-hook|plugin-runtime|quickts"` | **3/3 Passed**（2026-12-06 / win32；`quickts` 只作编译 / 回归闸门） |

### 6.3 已踩过的坑（u32 小端）

第一次运行期查询 10 张图全部 `not-slotted`：`LOAD_STAGE_PLAN` 把 `0xB222` 写成 `b2 22 00 00`
（= 0x22B2，另一个 global）⇒ `mov` 写错目标、`b222` 一直是 0、`SETSTAGE` 装的是 0 号图。
**正确 = `22 b2 00 00`**（最低有效字节在前）。细节与两道守卫见 `map-units.md` §5.1。

---

## 7. 已实现 vs 设计 / 建议（逐项）

| 项 | 状态 |
|---|---|
| `tick.scriptlet(ops)`：4 种 op、≤16 条、宿主编码、12 B 尾条、共用 arena / active | **已实现**（C++ + d.ts） |
| `tick.scriptletImage(bytes, opts?)`：字节镜像、param 裸 u32、宿主追尾条、回执码 | **已实现**（C++ + d.ts） |
| `LOAD_STAGE_PLAN`（32 B 手写镜像）+ `submitLoadStage` | **已实现**（`.ts` 常量 + 运行期 apply 口） |
| 字节 / 小端 / paramOffset 守卫；`instr-hook/scriptlet-image`；`plugin/scriptlet-image` | **已实现并已跑**（§6） |
| 复制 / 重定位：`SourceRef` / `Insn` / `Reloc` / `ExternPolicy` / `CopyPlan` / 闭环检查 / v1 白名单 / 失败码 | **设计（未实现）** |
| 文本编译：`compileFragment` / `compileCopyPlan` / 构建期产物 `sha256` / plan 注册表 / `tick.scriptletPlan(id)` | **设计（未实现）** |
| 运行期源漂移校验（`src_drift`）/ 整本 `sha256` / 跨 body `map` | **设计（未实现）**；当前 image 接口不校验（§2.5） |
| v2 内部闭环 / call 环检测 / 外部 `call`（修 settle） | **设计（未实现）** |
| v5 脚本（头 0x44） | **不支持**（坐标是 0x3C；本语料零出现） |

---

## 8. 怎么查 / 怎么改

```powershell
# 字节正确性（pure；改 LOAD_STAGE_PLAN 后必须跑）
node --test tools/test/scriptlet-plans.test.mjs

# 宿主镜像入口（32 B / param / 尾条 / 失败码 / 500 B 与 0 B 边界）
cd apps/emulator-lift
ctest --test-dir out -R "instr-hook" --output-on-failure

# JS 层真派发（image vs ops 逐字节对照）
ctest --test-dir out -R "plugin-runtime" --output-on-failure
```

| 想改什么 | 改哪里 |
|---|---|
| 镜像字节 / `paramOffset` | `lib/scriptlet-plans.ts`；改完跑上面的 pure 守卫 |
| 回执词表 / 入口校验 / 安装顺序 | `src/host/instr_hook.{h,cpp}`（两条入口共用 `scriptletEntryRaw` / `scriptletInstall`，⛔ 不要各写一套） |
| JS 面的字段集 / TypeError 口径 | `src/ui/script_quickjs.cpp`（`jsTickScriptlet` / `jsTickScriptletImage`）+ `plugin.d.ts` |
| 复制 / 编译的设计口径 | 本文件 §3 / §4（实现前先补计划产物与守卫） |
| 运行期消费者 / 读数 | `map-units.md` §5（`routes/scenario-save19-map-unit-query.ts`） |
