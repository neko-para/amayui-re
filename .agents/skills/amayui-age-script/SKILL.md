---
name: amayui-age-script
description: 在本仓分析《天結いキャッスルマイスター》的 **AGE 脚本**（`dist/views/data/<NAME>.BIN.txt`）时用这条工作流：把「哪个脚本 / 哪段位置 / 哪段吃输入 / 数据从哪张 global 表来」逐层取证，并把结论落到 `docs/03-emulator/scripts/<NAME>.md` + `apps/emulator-lift/scripts/plugins/lib/engine/scene/<NAME>.ts` + `lib/engine/globals/<子系统>.ts`。**用途不限于"读脚本"**：只要你要**走通一条操作路径**（从 A 屏点到 B 屏、hover 触发、返回/退回、tab 跳转、面板/列表定位），或要**记录可点击位置 / 位置门 / 驱动 route**，也必须用它；先取证再写插件。当用户要求：读某个 `.BIN` 脚本 / 找某个界面的按钮或 hittest / 找某个点击的分派与换屏 / 找某块 UI 的数据来源（global 数组）/ 给插件定位可用的位置门或全局槽 / 研究"从某处点到某处"的路径 / 给 hover/返回/tab 做跳转 / 把脚本分析写成文档时使用。★ 铁律：**脚本里的数值一律十六进制**；`pos` = `label_%08x` 的指令网格地址；结论必须带「文件:行 / label / 复现命令」，没有读数的区间只能进 `## 待核`。真源：`docs/03-emulator/scripts/README.md`、`data/spec/chapters/60-ops-*.md`、`pnpm tools script-positions describe`。
---

# Amayui AGE 脚本分析（**位置 / 输入 / 数据**三层取证）

> 适用：`dist/views/data/*.BIN.txt`（反汇编视图）与宿主 marker 的 `<SCRIPT>.BIN`。
> ⛔ 不是二进制逆向（那是 `amayui-re-engine` 的 EA/`.lst` 面）；这里只读**脚本视图**。

## 0. 三条最常踩的

1. **数值全是十六进制**：`global-int 703e2e` 的 id、立即数（行高 `0x23`、坐标 `0xC0`）、
   `label_%08x` 地址都是 hex。`#33` 通常指 `0x33`（= 51 十进制）⇒ 写结论时永远带 `0x`，必要时括号注十进制。
2. **`pos` ≠ 行号 × 4**：`pos = 0x3C + Σ(4 + 8×操作数个数)`，助记符**不算**操作数，`label_…` 行 0 个字。
   用 `tools/script-positions.mjs` 的 `gridOf()` 现算（⛔ 不要手抄行号乘 4）。
3. **`jcc` 是三分支**：`cond≠0 → 第 2 个目标`、`cond==0 → 第 3 个`（不是"真/假两跳"）。
   读 `60-ops-frame.md`，⛔ 不要凭"看起来该跳"推。

## 1. 先判形状：你要回答哪一类问题

| 问题 | 落点 | 判据 |
|---|---|---|
| 这个脚本是谁 / 谁调它 | `## 身份`（ALF 条目 + 加载链） | `SYS4INI` 的 entries 下标（**随安装变**，只写脚本名） |
| 哪段是屏 / 哪段是轮询 / 哪段吃输入 | `## 位置区间` | 逐条 `label_0x…` + 网格算术 + 复现命令 |
| 哪个按钮 / 哪个 hittest | `## 输入点` | 框表 + 基准平面 + 项数；`0x12e` 的 8 操作数 |
| **从 A 屏怎么点到 B 屏 / hover 怎么触发 / 返回去哪** | `## 输入点` + **驱动 route** | 每个 click 前有门；hover 有"位置变化"条件；返回是"目的地变量"还是"帧栈" |
| 这块 UI 的数据从哪来 | `## 数据来源`（写在 `## 输入点` 后） | 逐表：基址 / 行宽 / 下标 / 写入者 |
| 哪些还没证 | `## 待核` | 没有 run 读数的一律在这里 |

★ **操作路径 = 一等公民**：本技能不只用来"读脚本"，**更是**用来把"从哪点到哪、记录哪些可点击位置"取证落地。
产出三件：① `<NAME>.md` 的 `## 输入点`（坐标 + 门 + 负对照）；② `lib/engine/scene/<NAME>.ts`（坐标真源）；
③ `routes/<driver>.ts`（可复跑的点击链）。**没有门/负对照的点击坐标只能进 `## 待核`**。

## 2. 三层工作流（顺序不可颠倒）

### ① 身份：脚本名 / 条目 / 加载链
```bash
rg -n '^signature|^local_vars|^==Binary' dist/views/data/<NAME>.BIN.txt
rg -n 'call-script|load-script' dist/views/data/<PARENT>.BIN.txt   # 谁调它
```
- ALF 条目：`node -e "…readAlf('dist/install/SYS4INI.BIN')…entries[0x…].filename"`（下标随补丁变 ⇒ 只写脚本名）。
- 换屏链写**脚本名**（REIGN → SYSTEM4 → STUDIO → ALCHEMY），⛔ 不写 `call-script 编号` 当锚。

### ② 位置：`label` → `pos`（唯一可信算法）
```powershell
node --input-type=module -e 'const fs=await import("node:fs"); const m=await import("file:///E:/Projects/amayui-re/tools/script-positions.mjs"); const p=await import("file:///E:/Projects/amayui-re/tools/lib/patch.mjs"); const buf=new Uint8Array(fs.readFileSync("E:/Projects/amayui-re/dist/install/<NAME>.BIN")); const g=m.gridOf(p.disassemble(buf)); for(const w of [0x1234,0x1250]){const i=g.addr.indexOf(w); console.log(w.toString(16), i>=0?("ok len="+g.len[i]+" | "+g.rows[i]):"NOT-FOUND");}'
```
- 已有常量进 `lib/engine/positions/<SCRIPT>.ts`（**生成物**）：新位置必须改 `tools/script-positions.json` 的锚表再 `gen --write`；
  ⛔ 不要手改生成物、⛔ 不要在消费方裸写 `0x…`（`tools/test/script-map.test.mjs` 会红）。
- 新增一条位置的门槛：**有读数**（门命中 / 动作被消费 / 负对照）才进 `## 位置区间`；
  纯静态只能进 `## 待核` 或"候选表（未过 run）"。

### ③ 输入：`0x12e` 命中 / 鼠标回调 / 固定 UI
- 命中查找：`60-ops-input.md` 的 `CORE-INPUT-HIT-TEST-12E`：
  `[结果/起始下标][补偿四元组][x][y][框表(4 int/项)][横基准(1 int/项)][纵基准(1 int/项)][项数]`；
  命中判据 = 4 个闭区间同时成立；返回首个下标，未命中 `-1`。
- 固定 UI 的读法：框表每项 `[l,r,t,b]` **相对**两个基准平面；`dx = x - bx[i]`、`dy = y - by[i]`。
  例：REIGN 底排 9 按钮，按钮 7 `bx=0x442/by=0x28b`、框 `[0,0x4f,0,0x3b]` ⇒ `(0x465,0x2A8)` 命中 7。
- `mouse-callback` 只在**读点**跑；点击是否被消费看**回调体的读输入段**，⛔ 不要拿主轮询体当点击门。

### ④ 数据：global 表 / `lookup-array` / 行宽
- `lookup-array`（`0x61`）= **元素地址** = `取址(base) + 4×下标`（字符串族 28）⇒ `base[index]` 的池下标 = `base + index`。
- `lookup-array-2d`（`0x12c`）= `取址(base) + 4×(行×行宽 + 列)`；**行宽是操作数**，不是常量。
- 表基址一旦确认，写下：`基址 / 行宽 / 行是否 1-based / row 0 是否空 / 空洞`；
  三张以上表（类型 / 成品 / 材料 / 数量 / 库存）要列成表并给**写入者**（哪个脚本 `mov` 的）。
- 库存类：`8cebb[itemId]` = 持有数（`ADDSTOCK` 加、封顶 `0x63`；`USEITEM` 减）；
  `10b2b` 这种 **local 工作表** 常 `fill-zero` 后只读（恒 0）⇒ 插件读不到，⛔ 不要假装读。

## 3. 知识落点（**一份结论只写一处**）

| 内容 | 落点 | 规则 |
|---|---|---|
| 屏 / 位置区间 / 输入点 / 待核 | `docs/03-emulator/scripts/<NAME>.md` | 四节；区间带复现命令 + 读数日期；没读数进待核 |
| 界面坐标（按钮 / 面板 / hover 点） | `scripts/plugins/lib/engine/scene/<NAME>.ts` | 1280×720；只列有来源的点；⛔ 不写 `0x…` |
| guest global id / 库存表 / 配方表 | `scripts/plugins/lib/engine/globals/<子系统>.ts` | 数字只在这里写一次；读失败不吞 |
| 脚本内位置常量 | `lib/engine/positions/<SCRIPT>.ts`（生成） | 改 `tools/script-positions.json` 锚表后再 gen |
| 旧仓口径 / 离线元数据 | 只作对照 | ⛔ 不当运行期真源 |

## 4. 复现 / 验证

```powershell
# 控制层：停在读点看当前 (script,pos)
node tools/emu-ctl.mjs sample --json
# 场景插件：`--plugin <route>` + 断言日志；窗口档 render 抓屏
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有> --present window `
  --skip-logo --audio off --plugin <route> --plugin <helper>
```
- 插件沙箱：**没有 `RegExp` / `JSON`**（装载期 exit 2）；日志 100 行 + 连续去重；`render` 只在窗口档。
- 值门优先于位置门（面板"显示/隐藏"常常没有专属位置块，只能看 global 变 0）。

## 5. 反模式

- ❌ 拿视图行号乘 4 当 `pos`。
- ❌ 把 `call-script` 编号 / ALF 下标写进插件或锚（随安装变）。
- ❌ 用旧仓 `metadata.json` / `src/*.txt` 当运行期真源（它是离线并集，单存档可能只有一部分）。
- ❌ 把 `6` 份 ALINIT 的并集条数当"这一份表的行数"。
- ❌ 在消费方裸写 `0x…`（位置/global 都有唯一真源）。
- ❌ 没有 run 读数就把候选区间写进 `## 位置区间`。
