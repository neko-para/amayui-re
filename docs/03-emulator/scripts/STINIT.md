# STINIT.BIN

> 证据标签：**[静]** = 2026-12-06 只读核对 `dist/views/data/STINIT.BIN.txt`（行号 / `label_` 都可复现）；
> **[实]** = 2026-12-06 headless / window 实跑（命令见 `## 复现`，产物在 `.tmp/stinit-exec/`）；
> **[待核]** = 没有 run 读数、或语义未逐条取证。
> 视图里的数字一律**十六进制**（`67` = `0x67` = 103，不是十进制 67）。
> 单位 → 地图的静态索引、以及 `SELSTAGE` 的运行期过滤链**不在这里**：见 `../map-units.md`。
> 本文只回答四件事：**它是什么 / 哪段是什么 / 吃不吃输入 / 什么时候能碰**。

## 身份

- 清单：`dist/views/data/STINIT.BIN.txt`（**29465 行**；头 `signature = SYS4450`、`local_vars = { 2 1 1 1 1 1 }`，行 1–3）。
  同目录另有五份加装包变体 `$1$..$5$STINIT.BIN.txt`（块数见 `## 位置区间` 的扫描命令）。
- ALF：`0x522A` → **`STINIT.BIN`**（`length = 613140`）
  ```bash
  node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');for(const k of [0x510a,0x522a])console.log('0x'+k.toString(16),i.entries[k]&&i.entries[k].filename,i.entries[k]&&i.entries[k].length)})"
  # 读数（2026-12-06）：0x510a SETSTAGE.BIN 2004 · 0x522a STINIT.BIN 613140
  ```
- `script` 身份名怎么来的：运行期 marker 文件名匹配（ASCII 大小写不敏感、两侧剥 `.bin`；判定在
  `apps/emulator-lift/src/runtime/recipe.cpp` 的 `scriptNameMatches`）。★ **插件 trigger 侧是精确 `==`**
  （`trigger_runner.cpp`）⇒ 链里必须写 `STINIT.BIN`（带后缀）。
- 谁调它：**唯一**的调用点是 `SETSTAGE.BIN.txt:80` 的 `call-script (local-ptr 0)`（循环头 `label_000005A8`，
  数组 `0x708A56`；SETSTAGE = ALF `0x510A`）。`INIT2.BIN.txt:112` 把 `0x708A56` 写成 `0x522A` ⇒ 数组**元素 0 = STINIT**；
  `$1$..$5$AUTORUN.BIN.txt:51` 写 `0x708A57..0x708A5B`（元素 1..5）。⇒ 见 `SETSTAGE.md`。
- 进图链：`FIELD.BIN.txt:302-303` 连续 `call-script 5109`（SETFIELD）→ `call-script 510A`（SETSTAGE）
  ⇒ **STINIT 是 SETSTAGE 的子帧**，不是引擎直接拉起的屏脚本。
- 结构 = **102 个 per-map 条件块** + 一块共用 tail，每块形状固定：
  ```
  eq (local-int 0) (global-int b222) <mapNo>     ; 每块第一条
  jcc (local-int 0) ffffffff <下一块的 label>
  …
  jmp label_0008FAF8                             ; 每块最后一条
  ```
  `label_0008FAF8`（行 29464）+ `exit`（行 29465）是**唯一出口** ⇒ `exit` 是**子帧返回**（[实]：起点
  `pos=0x3C`，`exit` 后父帧 FIELD 从 `0x579C` 继续）。
- 它不是屏脚本：**没有输入、没有回调、没有轮询**（见 `## 输入点`）⇒ 只会被调用一次、顺序跑完、`exit`。

## 位置区间

★★ 建表口径：`label_%08x` 的 `XXXXXXXX` 就是**绝对偏移**（`pos`），与 `dist/views/data/` 同一坐标系；
`0x3C` = 第一条指令，`label = 0x3C + 字序号 × 4`（每行占 `1 + 2×操作数个数` 字；算法见 `README.md`）。

### 表 A · 脚本内位置

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数（日期 / 证据） |
|---|---|---|---|
| `[0x00003C,0x0006A0)` | **第 1 个 map 块**（map `0x1`）：入口**没有** label，第一条就是 `eq … 1` @`0x3C`；块尾 `jmp` @`0x69C` | `rg -n '^eq \(local-int 0\) \(global-int b222\)' dist/views/data/STINIT.BIN.txt`（第 1 行 = 行 6） | 2026-12-06 / [静] |
| `[0x0006A0,0x001194)` | 第 2 个 map 块（map `0x2`，`label_000006A0`）；`jcc` 的"非本图"目标 = `label_00001194` = 下一块入口 | `rg -n -e label_000006a0 -e label_00001194 dist/views/data/STINIT.BIN.txt` | 2026-12-06 / [静] |
| `[0x01BC4C,0x01D098)` | **典型块** map `0x67`（`label_0001BC4C`，行 5687）：`jcc` 的"非本图"目标 = `label_0001D098` = 下一块入口；块内写点见下面表 C | `rg -n -e label_0001bc4c -e label_0001d098 dist/views/data/STINIT.BIN.txt`；块内写点 `rg -n -e 14dcc9 -e 14dd41 -e 14df43 -e 14dcf7 dist/views/data/STINIT.BIN.txt` | 2026-12-06 / [静] + [实]（`b222=0x67` 时逐值吻合，见下） |
| `0x0008FAF8` | **102 块共用 tail**：`label_0008FAF8` → `exit`；`^jmp` 全表 **102 条**全部指向它 | `rg -n '^jmp ' dist/views/data/STINIT.BIN.txt`（102 条）· `rg -n -e label_0008faf8 -e '^exit' dist/views/data/STINIT.BIN.txt`（行 29464/29465） | 2026-12-06 / [静]；[实] 子帧起点 `pos=0x3C`、`exit` 后回父帧 `0x579C` |

### 表 B · 102 个 map 块（⛔ 不列全 —— 用扫描命令）

```powershell
cd E:\Projects\amayui-re
node .tmp\stinit-exec\analyze.mjs | Select-Object -First 2
# 读数（2026-12-06）：map blocks: 102 / mapNos: 0x1 0x2 0xb 0xc … 0x396

rg -c -g '*STINIT.BIN.txt' 'eq \(local-int 0\) \(global-int b222\)' dist/views/data
# 读数（2026-12-06）：base 102 · $1$ 112 · $2$ 108 · $3$ 121 · $4$ 104 · $5$ 108 ⇒ 六份合计 655 块
# （655 块 → 145 个不同 mapNo；口径与读数见 ../map-units.md §3）

rg -n '^jmp '  dist/views/data/STINIT.BIN.txt        # 102 条，全部 label_0008faf8
rg -c '^set-string' dist/views/data/STINIT.BIN.txt    # 1632 = 102 块 × 16 条
```

- 块的识别键只有两条：`eq (local-int 0) (global-int b222) <mapNo>`（入口）与 `jmp label_0008faf8`（出口）。
- 块内 **0 条** `call` / `call-script` / `load-script`；除入口 `jcc` 与 tail `jmp` 外 **0 条**其它 `jmp`
  （`rg -c 'call' dist/views/data/STINIT.BIN.txt` ⇒ 0 命中；`^jcc` ⇒ 102 条）。
- `$N$` 变体**加块**（例：`0x24A` / `0x24B` 只由 `$3$STINIT` 写出）⇒ 六份取并集 ≠ 某一份安装的真值。

### 表 C · 块体写点（**global 地址，不是脚本位置**）

| 写点 | 是什么 | 规模 / 读数（2026-12-06） |
|---|---|---|
| `0x14D710..0x14E0F7`（7 组超集） | stage 初始化 int（"每图驻留"） | 并集 **1002 个 id / 227 段**；每块写 23～607 个（`node .tmp\stinit-exec\analyze.mjs` ⇒ `distinct write ids: 1002`） |
| `0x121D2..0x121E1`（16 个 string） | 战斗目标文本槽 | **每块写满 16 个**（102/102；`^set-string` = 1632 条） |
| `0x14DD41..0x14DD5D`（29 槽） | 单位 id（`0` = 空槽） | `0x14DD41` 被 87/102 块写；槽号**有空洞**（[实] map `0x2` 写 s0..s4 + s7..s11 = 10 槽；map `0xb` 写 6 槽） |
| `0x14DD22+s`（s=1..29 ⇒ `0x14DD23..0x14DD3F`） | 逐槽 spawn 旗；本脚本只写 `1` 或 `2` | 208 条 `mov`（`rg -c 'global-int 14dd2'`）；`0/1/2` 语义见 `## 待核` |
| `0x14DCC8[slot]` / `0x14DCE6[slot]`（slot 1..29；各自 `+slot`） | 逐槽位掩码：`SELSTAGE` 拿它判 `(mask & (1<<a9bb))==1` / `(mask & (1<<ba08[map]))==0` / `(mask & 4)` | 例 map `0x67`：slot 1 = `0x14DCC9 = 7`（行 5812）、slot 17 = `0x14DCF7 = 4`（行 5929） |
| `0x14DF3E[slot][k]`（k=0..4；`+5×slot+k`） | "要求旗 **!= 1**" 的 id 表（`SELSTAGE` 的 G 条） | 例 map `0x67`：slot 1 k0 = `0x14DF43 = 0x168B`（行 5818） |
| `0x14DE6C[slot][k]`（k=0..6；`+7×slot+k`） | "要求旗 **== 1**" 的 id 表（F 条） | 例 map `0x67` 只写 slot 5 / slot 6 的 k0（`0x14DE8F` / `0x14DE96`），slot 1 的 7 格不写 |
| `0x14DD04[slot]` | `SELSTAGE` 把它当 `7a19[uid]` 的 OR 位号 | 写入范围稀疏（`0x14DD05..0x14DD0E` / `0x14DD1C..0x14DD1F`）；语义见 `## 待核` |
| 否定 | **不写** `b222` / `b228` / `b229`；不写任何存档；不注册回调 | [静] `rg -n 'b222' STINIT.BIN.txt` = 102 条读（全是块入口的 `eq`），0 条写 |

- map `0x67` 块的逐值交叉核对（[实]，同一存档）：`b222=0x67` 时 `0x14DCC9=0x7`、`0x14DD41=0x16A`、
  `0x14DF43=0x168B`、`0x14DCE6[17]=0x4`、`0x14DD40[17]=0x2D5` —— 与块内写点逐值相同
  ⇒ **该块确实被装载/执行**（不是"没命中、被清"）。出处 `.tmp/allmap/verify-ulgar.md` §3/§5。

## 输入点

- **无输入**。全清单 0 条 `get-input-type` / `read-mouse-pos` / `mouse` / `callback` / `wait` / `sleep` / `poll`：
  ```bash
  rg -c 'input|mouse|callback|sleep|wait|poll' dist/views/data/STINIT.BIN.txt   # 0 命中
  rg -c 'call' dist/views/data/STINIT.BIN.txt                                    # 0 命中
  ```
- 它唯一的"输入"是 global **`0xB222`**（102/102 块的 `eq` 都读它）；触发条件 = **被 `SETSTAGE` 的循环调用**。
- 因此：⛔ 不要用它等屏（它不是轮询体）；位置门只能挂在它的**父帧**（`SETSTAGE` 的调用者）或子帧返回后的父帧读点。
  [实] 判"STINIT 起来了/回来了"的两条是 `once({script:"STINIT.BIN"})`（`pos=0x3C`）与
  `once({script:"FIELD.BIN", pos:0x579C})`。

## 输出 / 副作用

- 写 **1002 个 int + 16 个 string**；全部落在"每图驻留"区（`0x14D710..0x14E0F7` 的 7 组 + `0x121D2..0x121E1`）。
  **没有 per-map 副本**：同一份 global 被"当前这张图"的块覆盖 ⇒ 换图 = `SETSTAGE` 清 + 本脚本重填。
- 这些表就是 `SELSTAGE` 的 A–G 过滤链（`../map-units.md` §1.2）与 FIELD 的点位/单位/绘制表的**同一批地址**。
  ⇒ "本脚本写的槽" = "静态候选（超集）"，"当前存档能不能看到"由 `SELSTAGE` 按 `13D7` / `0x14DF3E` 等再过滤。
- 与存档的关系：**不写存档**；`SAVE` 的持久化口径见 `## 安全边界`。

## 安全边界（★ 这节最重要）

### 1) 在 FIELD 里主动执行 = 静默污染当前 stage

- 它写的正是 FIELD **正在消费**的表（[静]，行号见 `.tmp/stinit-exec/eval.md` §5.1）：literal 读点至少 11 个 ——
  `0x14D712`（`play-bgm` 的 BGM id）· `0x14D713` · `0x14D716/0x14D718`（`lookup-array` 基址）·
  `0x14D71F/0x14D720/0x14D721/0x14D723/0x14D727`（门 / 计数 / 比较）· `0x14D73D`/`0x14D76F`（列/行坐标）。
- 另有三张**整表**被逐槽读：`0x14D73C[50]` / `0x14D76E[50]`（`DRAWOBJ.BIN.txt:21,23`）、
  `0x14D7A0[50]`（`FIELD.BIN.txt:317`）。
- [实] 在 FIELD 内执行后画面 8 s 内没坏，但那是"已 spawn 的 live 单位不重读 init 表"的结果
  ⇒ **⛔ 不能据此判"没副作用"**；污染是数据层的，且不能靠重跑原图完全还原（见下）。

### 2) 允许的执行时机：**不跑 FIELD 的屏**

- **允许**：`ALCHEMY`（已有验证过的 scriptlet 站点 `0xD50`，resume `0xD24`；见 `ALCHEMY.md` §scriptlet POC）·
  `ROOM` · `TITLE`。理由：这些屏不读这批 stage 表（literal 消费者普查里没有它们），下一次进图会清 + 重写。
- **TITLE / ROOM 的注入 jmp 未核**（`## 待核` 6）；实际可用的现成站点只有 ALCHEMY `0xD50`，
  或"在独立进程里跑、不污染正在玩的实例"。

### 3) 单独 STINIT ≠ SETSTAGE（残留）

- `SETSTAGE` 先清 **2532 个 id** 再调用本脚本；**单独调 STINIT 不会清** ⇒ 目标图块**没写**的槽保留旧值。
- [实] 残留示例（map `0xb` → `0x2` → 回 `0xb`）：恢复后仍有 **5 个 unit 槽**（s7..s11）是 map `0x2` 的值 ——
  `residue-count=5`，`s7:0x0→0x244` … `s11:0x0→0x23f`。
- [静] 两图写集差：map `0x2` 独有 **45 个 id**、map `0xb` 独有 **120 个 id**
  ⇒ "重跑原图 STINIT"**不是可逆操作**。
- 要"无残留恢复"：先把 `0x14DD40..0x14DD5D` 置 0 再跑原图块，其余 int 自己快照/写回；
  **16 个 string 写不回来**（`tick.edit.global.set` 只收 int/uint/float）⇒ 只能等下一次 STINIT。

### 4) 存档

- 存档块 0 = **全局整型池前缀**，块内计数是"**要保存的前缀长度**"，不是池容量
  （`data/spec/chapters/65-save.md` §持久化判据 / §条件）。
- `0x14D710..0x14E0F7` 这批 stage 表**是否落在写侧保存的前缀内 —— 未取证**。
- ⇒ **执行后不要存档**：这批表的污染可能被写进 SAVE；int/string 下一次进图会自愈，但**本次会话内不会**。

## 复现

读数口径：win32 / main / `apps/emulator-lift/out/amayui-cli.exe` + `amayui-core.dll`（2026-12-06 01:28）/ 无 `--overlay`。
⛔ 本实验**不 build、不 commit、不写 `saves/`**；存档是 `SAVE10` 的副本，落在私有 appdata 的**嵌套层**。

```powershell
cd E:\Projects\amayui-re
# 私有 appdata + 存档副本（必须落在 <appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/）
$dst='.tmp\stinit-exec\appdata-headless'
$game="$dst\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Path $game -Force | Out-Null
Copy-Item saves\SAVE*.DAT,saves\SAVE*.STH,saves\SAVE.DAT,saves\RT.DAT -Destination $game
'{"version":1,"domains":{"save":{"slot":10,"expect":["FIELD.BIN"]}}}' |
  Set-Content "$dst\plugin-config.json" -Encoding utf8NoBOM

apps\emulator-lift\out\amayui-cli.exe --game-dir links\install --appdata $dst `
  --present headless --skip-logo --audio off --time-limit 180 --log-level warn `
  --plugin load-save --plugin .tmp\stinit-exec\probe.ts
# 读数（2026-12-06）：baseline map=0xb b228=0x2 b229=0x1 …
#   inject target=0x2 set={accepted:true,applied:true} scriptlet={accepted:true,applied:true}
#   stinit-start pos=0x3c
#   stinit-return first FIELD pos=0x579c
#   after-target ids=[575,580,250,5,575,345,0,580,580,250,575,575,0,…]
#   restore-inject target=0xb → stinit-restore-start pos=0x3c → stinit-restore-return pos=0x579c
#   residue-count=5 residue=[s7:0x0->0x244 | s8:0x0->0x244 | s9:0x0->0xfa | s10:0x0->0x23f | s11:0x0->0x23f]
#   末门因点击被消费而 exit 2（核心实验在末门前已完成）；窗口档 exit 0 / frames=415，PROBE 行逐行一致。
#   ⚠ 本构建 --plugin 与 --control-root 互斥（同时给 ⇒ exit 2）；窗口抓屏用 --present-screenshot。
```

- 探针 `probe.ts` / `probe-win.ts` **未入库**（`.tmp/` 是临时区）⇒ 要重做这条 run 得重建探针；
  文件头/要点：`once(FIELD [0x579C,0x5860))` → 读 baseline → `at(FIELD 0x5854)` 同拍
  `set(b222, target)` + `scriptlet([{op:"callScript", id:0x522A}])` → `once(STINIT.BIN)` → `once(FIELD 0x579C)`
  → 读表 → 再在同一个 jmp 上写回原图 + 再跑一遍 → 算 residue。
- **durable 旁证**（入库件、不靠 `.tmp`）：`--plugin scenario-save19-map-unit-query` 会逐图
  `set b222` + `call-script SETSTAGE`（⇒ 内含 STINIT），读数 = 每张图「每图驻留」表被正确装载；
  命令与读数见 `../map-units.md` §5.1（2026-12-06：exit 0 / 9.6 s / 10 张候选 / 日志 `.tmp/map-unit/run-headless.stderr.txt`）。
- 静态侧：`node .tmp\stinit-exec\analyze.mjs`（块/读写/控制流）、`residue.mjs`（SETSTAGE 清 vs STINIT 写）、
  `consumers.mjs`（literal 消费者普查）—— 都是**只读**脚本。

## 待核

1. **`0x14DD04[slot]` 的精确语义**：`SELSTAGE` 用 `7a19[uid] |= 1 << 14DD04[slot]`，显示侧 `(7a19&3)==1`
   才出真名 ⇒ "`0` = 已知 / `1` = 未知"是**按代码形状推的**，没有 run 读数。
2. **`0x14DCE6[slot]` 的位义**：三条读法已知（`& (1<<ba08[map])` 必须为 0、`& 4` 用于 E 否决、
   `ba08`/`a9bb` 是位号），但**位号由谁定、值从哪来**未取证。
3. **`0x14DF3E[slot][k]`（G 条，`!= 1`）与 `0x14DE6C[slot][k]`（F 条，`== 1`）方向为何相反**、
   5 列 / 7 列各自的槽义，均未取证。
4. **`0x13D7` 谁写**：静态写点只有 `SC0000.BIN.txt:1282`（元素 0 = `1`）与 FIELD 的 `memcpy`
   （`FIELD.BIN.txt:12201` / `:12396`，`0x2710`=10000 词，与 `0xA8B89` 互拷）；**全量写者 / 语义 /
   是否落存档**未取证（另见 `FIELD.md` 待核 5）。
5. **`0x14DD22+s` 的 `0/1/2` 语义**：本脚本只写 `1` / `2`；旧分析把 `2` 叫"疑似出击旗"（自己标了"待验证"），
   `1` 的含义同样没有读数 —— 文档只保留原始值，不解释。
6. **TITLE / ROOM 上可用的注入 `jmp`**：本实验只验证了 FIELD `0x5854`（不建议的站点）与 ALCHEMY `0xD50`
   （`ALCHEMY.md`）；TITLE / ROOM 未核。
7. **`0x14D710`（89/102 块写）**：消费者是 `SETMAPTEX` 一类、不是 FIELD；13 张不写它的图下一次进图会不会残留。
8. **BGM**：`--audio off` 下 `0x14D712`（BGM id）被改写没有声音判据 ⇒ `--audio sdl` 下是否真的切歌未取证。
9. **`b228/b229` 相对目标图是否陈旧**：本脚本不写它们；改 `b222` 后它们仍是旧图的值，
   目标图的 `0x14E4E0[map]` / `0x14E8C8[map]` 未读。
10. **六份变体的并集**不是"某一份安装"：`$N$` 加装包会加块 / 加图（见 `../map-units.md` §1 / §6）。
