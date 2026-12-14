# `decode-error @ eip=00419261` · 静态溯源与下轮取证计划

> 只读审计（2026-12-14）。**没有**改产品代码 / 没构建 / 没跑游戏 / 没 commit；只写了本目录。
> 语料 = `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（只读）；
> 执行源 = `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`。
> **三者同像**（这条证据链是本文件全部结论的前提）：
> `sha256sum` = `1937f086…b134` = `.lst` 头部 `Input SHA256` = `out/aot/lift_pin.h:LIFT_AOT_PIN_SHA256`。
> 现场有活实例（`node tools/experience.mjs status` ⇒ `ACTIVE pid=64800 --user-run … --plugin alchemy-helper`），**未动**。

---

## 结论摘要

1. `0x419261` 是**合法指令边界**（`mov esi, ecx`，2 字节），但它在**整份 PE 里一次都不出现**（`0x419260` 只出现 1 次：`0x416470` 那条的立即数）；全库也**没有任何**代码写/算 `sub_419260+1`、`|1`。
2. `0xA52F4` 只有 **1 个写点**（`0x416470`，plain `offset sub_419260`，无标记位）；「读」只有 **3 个**按 opcode 索引的派发点（`0x411A66` / `0x412843` / `0x413464`），全部 `mov reg,[…]; call reg`、**没有任何去标记/加标记** ⇒ **这条通路产不出低位=1**。
3. ⇒ 不是「closure 缺一行」（该块**在**派发表里，`0x419260` 与 `0x419290` 都在），也不是 MSVC 虚 PMF 的 `偏移+1`；是**运行期把 `0x419261` 交给了 trampoline** 的 state 问题。下轮只能运行期取证 —— 而用户那棵 `out-user` 把 `LIFT_INSTRUMENT` / `LIFT_DEV_CONTROL` / `LIFT_WATCH_BUILD` **全编译成 OFF**，现有二进制**采不到任何一条派发证据**。

---

## Q1 · 这个 EA 在真实 x86 上的意义

### Q1.1 完整指令序列与边界（`.lst` 37399–37421）

```
node tools/disasm.mjs --at --ea 0x419260 --lines 25
```

读数（逐字节边界，长度 = 下一行地址 − 本行地址）：

| EA | 指令 | 长度 | 备注 |
|---|---|---|---|
| `0x419260` | `push esi` | 1 | **函数唯一 prologue**（组件入口） |
| `0x419261` | `mov esi, ecx` | 2 | `this`=ECX ⇒ **这是 0x419261 的全部语义** |
| `0x419263` | `mov eax,[esi+5D880h]` | 6 | 帧深度 |
| `0x419269` | `mov ecx,eax` | 2 | |
| `0x41926B` | `shl ecx,4` | 3 | |
| `0x41926E` | `sub ecx,eax` | 2 | `ecx = depth*15` |
| `0x419270` | `mov dword [esi+ecx*8+5D8F4h], 1` | 11 | **消费 1 字**（派发器 `0x41346D..0x413487` 乘 4 推进 pc） |
| `0x41927B` | `and dword [esi+0AAB44h], 0EFFFFFFFh` | 10 | 清 **bit28** |
| `0x419285` | `lea ecx,[esi+0CAC0h]` | 6 | |
| `0x41928B` | `call sub_403EF0` | 5 | **返回地址 = `0x419290`**（表里第二个入口） |
| `0x419290` | `cmp dword [esi+13F5Ch],0` | 7 | |
| `0x419297` | `jz 0x4192A5` | 2 | |
| `0x419299` | `mov dword [esi+13F5Ch],0` | 10 | |
| `0x4192A3` | `pop esi` | 1 | |
| `0x4192A4` | `retn` | 1 | |
| `0x4192A5` | `mov dword [esi+13F58h],1` | 10 | |
| `0x4192AF` | `pop esi` | 1 | |
| `0x4192B0` | `retn` | 1 | `endp` |

**`0x419261` 是合法指令边界 ⇒ 是**。它落在 `push esi` 与 `mov esi,ecx` 之间：真机从 `0x419261` 起解码**不会**崩在解码上。

⚠ 但「可执行」≠「可进入」：从 `0x419261` 进入会**跳过 `push esi`**，而函数尾部两条出口都 `pop esi`（`0x4192A3` / `0x4192AF`）——
那条 `pop` 会把**调用者的返回地址**弹进 ESI，随后的 `retn` 再弹一层 ⇒ 真机上这是**栈错位**，不是"多入口函数"。
本函数唯一合法的非起始入口是 `0x419290`（内部 `call sub_403EF0` 的 resume），**表里也只有这两条**：

```
rg -n "0x00419260|0x00419290" apps/emulator-lift/out/aot/lift_table.inc
# 2550:LIFT_AOT_ENTRY(0x00419260u, lift_cc_419260)
# 2551:LIFT_AOT_ENTRY(0x00419290u, lift_cc_419260)
rg -c "^LIFT_AOT_ENTRY" apps/emulator-lift/out/aot/lift_table.inc   # 35345  ← 与现场"表 35345 项"逐字对上
```

closure 侧（`aot/closure.txt`：`rg -c "^0x"` = **3376** 根；`0x419260` **不在**，最近的根是 `0x4192F0  # why: indirect-entry`）：
这**不是**「closure 缺一行」。`closure.txt` 只是**输入种子**；`0x419260` 最可能是生成期的**孤儿提升**产物
（**推断**，因为 `0x41925F retn` 之后的落点会成为 leader、建出块、但没有分量 claim 它；
机制见 `src/gen/lift_gen.cpp:2352 / 2397 / 2599 / 2613` 的 "orphan promotion"）。
⇒ 无论来源如何，块**已发射、可派发**（`lift_table.inc` 有行），缺的只是 `0x419261` 这个**块中部** EA。

### Q1.2 谁会把 `sub_419260 + 1` 算出来 / 存下来？

```
rg -c "offset sub_[0-9A-F]+\+1" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 0
rg -c "lea +e[a-z]+, (offset )?sub_" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst  # 0
rg -c "or\s+\w+, 1$"             corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 10（全是 sar/or 的 bool 惯用法或 0x477609 的堆链位；0 处落在间接 call/jmp 前 4 条内）
# 32 位小端全镜像字节搜（BUG-40 同一手法；sha256 与 .lst / pin 同像）
node -e 'const fs=require("fs"),b=fs.readFileSync("corpus/assets/age/AGE.EXE__dumped.sectfix.EXE");
for(const v of [0x419260,0x419261]){const p=Buffer.alloc(4);p.writeUInt32LE(v,0);const h=[];
for(let i=0;;){const j=b.indexOf(p,i);if(j<0)break;h.push(j);i=j+1}
console.log("0x"+v.toString(16)+": "+h.length+" hit(s) @ "+h.map(x=>"0x"+x.toString(16)).join(","))}'
# 0x419260: 1 hit(s) @ 0x15876      ← VA 0x416476 = `0x416470` 那条的立即数
# 0x419261: 0 hit(s)
```

读数：`0x00419260` 全镜像 **1** 次（只作为 `0x416470` 的立即数）；`0x00419261` **0** 次。
⇒ **常量层没有 `+1`**；`sub_419260` 也没有任何 `call` / `jmp` / `lea` / 数据表引用
（`rg -n "419260"` 命中 8 行：1 个立即数 + `proc near`/`endp`/标签/注释；
`rg "call +sub_419260"` 唯一命中是 `; int __thiscall sub_419260` 那行注释，**不是调用**）。

### Q1.3 写 / 读 `[reg+0A52F4h]` 的全部站点

**写：1 个。**

| 站点 | 指令 | `.lst` |
|---|---|---|
| `0x416470` | `mov dword [esi+0A52F4h], offset sub_419260` | L34244 |

**读：字面位移 0 个；有效读者 3 个**（同一张 `handler[opcode]` 表的索引读，字面位移是**表基址** `0xA509C`，不是槽偏移）：

| 站点 | 指令 | 后续 | `.lst` |
|---|---|---|---|
| `0x411A66` | `mov eax,[esi+eax*4+0A509Ch]` | `0x411A6F call eax`（无 `and`/`test`/`inc`） | L28477 |
| `0x412843` | `mov edx,[esi+eax*4+0A509Ch]` | `0x41284A call edx` | L29581 |
| `0x413464` | `mov eax,[esi+eax*4+0A509Ch]` | `0x41346B call eax` | L30448 |

表结构证明（构造器，`0x415DF6` 起，L34076–34079）：

```
lea edi, [esi+0A509Ch]          ; 表基址
mov ecx, 400h                   ; 1024 项（派发器的界检查正是 cmp eax,400h）
mov eax, offset sub_418E30      ; 默认 handler
rep stosd
```

槽位算式：`opcode 0x96 → 0xA509C + 4*0x96 = 0xA52F4` ✓（与 `docs/02-engine/sn0000-triage/report-b-choice.md:285`
「`0x95`/`0x96` 的 handler = `0xA52F0`/`0xA52F4`」一致：`0x95→0xA52F0` 正是 `sub_420870`）。

**第二个写者（字面 grep 看不见，基址是算出来的）**：重填循环 `0x41795A..0x4179D0`（L34991+）

```
lea  ecx, [esi+0A30D8h]          ; = CreateObject 掩码表（1024 dword）
loc_417965:  eax=[ecx]; if (eax>0 && (eax & createObjectMask)!=eax) [ecx+1FC4h] = sub_418E30
             … +4 / +8 / +Ch 各一条； add ecx,10h; dec ebx; jnz
```

`ecx+1FC4h = 0xA30D8+0x1FC4 = 0xA509C` ⇒ **同一条表的第二类写**（把不匹配的槽**换回默认 handler**）。
`mask[0x96]` = `0xA3330`：全库无字面写（掩码表 `memset 0` 于 `0x417346`，随后 37 条 `mov [esi+0xA31xx],1`）⇒ **恒 0 ⇒ 永不关闭**。

⇒ **判读：哪个读法可能让低位置 1？一个都不可能。** 三个读者都是"装进来就 call"，没有任何掩码/移位/加一；
槽值只可能被上面两类写点写成 `0x419260` 或 `0x418E30`。若内存里真出现 `0x419261`，那是**外部把 4 字节写坏了**
（不是"读法"导致），或者根本不是从这条表来的。

---

## Q2 · MSVC 虚成员函数指针（`偏移+1`）假设

### 证据扫描（脚本 `.tmp/ea419261/scan_pmf.mjs`，只读 `.lst`）

```
node .tmp/ea419261/scan_pmf.mjs corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# insns parsed: 365102
# indirect call/jmp: 3069
# de-tag-like predecessors within 4 insns: 0
```

- **`and reg, 0FFFFFFFEh` 全库只有 5 处**，全部是 `neg/sbb/and ~1/add 2`（bool→1/2 的 `? 1 : 2` 惯用法），
  **没有一处**是"清指针低位"：`0x4142B0`、`0x42E2D0`、`0x42E2F3`、`0x433E9F`、`0x5141E5`。
- `test reg,1` 有 120 处，`add reg,0FFFFFFFFh` 只有 2 处 —— **0 处**落在间接 `call/jmp` 前 4 条内。
- 没有 `offset sub_X+1`、没有 `lea reg, sub_X`、没有把 `+1` 加在函数指针上的写法（见 Q1.2）。

### 「回调指针 + 启用标记」呢？

不是"指针低位"，而是**并排第二张表**：`0xA30D8`（1024 dword 掩码）+ 重填 `0x417965`（Q1.3）。
启用/关闭的动作 = `[slot] = sub_418E30`（写整张表的对应项），**不是**给指针置位/清位。
`mask[0x96] = 0` ⇒ 本槽永不被关。

### 结论：**不支持**（且是"有反证"，不是"证据不足"）

- 不是 MSVC 虚 PMF：PMF 的虚形态存的是 `vtable 字节偏移+1`（小整数），而这里存的是 **code EA**，且全二进制**没有去标记惯例**。
- 不是"指针|1"：写点是 plain 立即数，读者直接 call，常量层 `0x419261` 0 命中。
- **下一步该看哪条指令**：静态侧没有"下一条"，因为**生产者不在镜像里**。
  真要看，就看**返回链**这三条 `call` 的**返回现场**（都已在表里，`LIFT_AOT_ENTRY` 各 1 命中）：
  `0x411A6F→0x411A71`、`0x41284A→0x41284C`、`0x41346B→0x41346D`；以及 `0x419260` 块内
  `0x41928B call sub_403EF0` 的 resume `0x419290`（也在表里）。
  ⇒ 也就是说：**只剩"谁把 `next=0x419261` 交回 trampoline"这一个未知**（`lifted ret` / `lift_dyn` / shim 返回 三选一），
  只能运行期回答（Q4）。

---

## Q3 · 仿真器侧：这条 stop 是怎么产生的

### 发射点与判据链

| 位置 | 内容 |
|---|---|
| `src/aot/aot_run.cpp:1071` | `const LiftFn fn = lookup(ea, …)` |
| `src/aot/aot_run.cpp:1074` | `r.reason = AotStop::DecodeError` |
| `src/aot/aot_run.cpp:1080-1091` | `detail`：`EA %08X 既不在派发表里（closure 缺这一行？）也不是 shim 桩 EA ⇒ 响亮停（…；表 %zu 项）` |
| `src/aot/aot_run.cpp:118` | 名字 `"decode-error"` |
| `src/aot/aot_run.cpp:859` | 块边界：`cpu_.eip = ea` |
| `src/aot/aot_run.cpp:1214` | 收口：`r.ea = cpu_.eip` |
| `src/aot/aot_host.cpp:604` | `stop      : %s @ eip=%08X（…非正常结局 — %s）` |
| `src/entry/run_app.cpp:2547` | stderr 再响亮一次 |
| `src/aot/aot_dispatch.cpp:276` | `lookup()`：**按 EA 的精确哈希**（`tableSize()` = `:256`） |

⇒ 打印的 `eip` = **上一块 / 上一次 shim / 上一次 `lift_dyn` 交回来的 `next`**，不是"出错指令的地址"。
`lookup` 只认**精确 EA**，而表是**块 EA**键的 ⇒ **块中部 EA 必然 miss**（与 closure 无关）。

`lift_dyn`（`src/aot/lift_abi.cpp:807`）在目标不在表里时**原样返回该 EA**（`:818-828` 注释："请由 trampoline 裁决"），
所以间接 `call/jmp` 的坏目标 = 下一次 loop 的 `ea` = 这条 stop。**这是本停点最可能的入口。**

### 判据链能不能区分"EA 是块中部"？—— 不能

`lookup` miss 之后没有任何"这个 EA 是否落在某个已发射块的字节区间内"的判定（生成期有 spans，运行期没有）；
`detail` 里那句「closure 缺这一行？」在本例是**误导**。可用的廉价判别是**静态**的（见下）。

### 设计/文档里已有的条目（这是既有约定，不是新情况）

- `src/gen/lift_gen.cpp:16`：AOT 臂没有解释器兜底，`ret i32 <表外 EA>` 就是运行期 `decode-error`。
- `--verify-split` **判据 5**（`lift_gen.cpp:3727` 的 `checkExitTargetsDispatchable`）：每个 `bb_exit_<EA>` 必须可派发。
- `docs/03-emulator/defects.md:1166`（**BUG-40**，`0x00479050`）：同一类停机的完整先例与**取证手法**。

### coverage 缺口 还是 state 损坏？—— **state**。判据（三条，都可复跑）

1. **不是常量**：`0x00419261` 全镜像 0 命中（BUG-40 的第②条判据）。
2. **不是确定 CFG 边**：`0x419261` 不是任何 `call`/`jcc`/`jmp` 目标，也不是跳表项 —
   判据 = IDA 会给**任何**直接分支 / 跳表项目标起 `loc_<EA>` 名，而 `rg -c "loc_419261"` = **0**（`loc_419260` 也是 0）。
   （BUG-40 的 `0x479050` 恰恰**是** `0x47908D jl` 的目标 ⇒ 那一例才是 coverage。）
   交叉核：`node tools/disasm.mjs --cases --ea 0x419260` / `--ea 0x4192F0` ⇒ 各 `跳转表 0 个`（本族小函数只有 `jz`，无 `jmp ds:jpt`）。
3. **不是生成物的常量返回**：`node .tmp/ea419261/scan_ret_targets.mjs apps/emulator-lift/out-user` ⇒
   `distinct ret consts: 1091 / missing from table: 6`，**`IR contains ret i32 0x419261 : false`**。

### ⚠ 顺带查出的**另一类**（不属于本次，但是真缺口，建议登记）

`scan_ret_targets.mjs` 的 6 个"生成物常量返回 EA 不在表里"（全部是 S7 直呼的 resume，跟在不会返回的
`call __CxxThrowException@8` 后面 ⇒ 今天不会炸，**一旦那次调用返回就是确定性 decode-error**）：

| 常量返回 EA | 来源调用（`.lst`） |
|---|---|
| `0x418C93` | `0x418C8E call __CxxThrowException@8` |
| `0x418E00` | `0x418DFB` 同上 |
| `0x41B974` | `0x41B96F` 同上（resume 落在 `jpt_41B672` 跳表头上） |
| `0x434702` | `0x4346FD` 同上 |
| `0x441DB6` | `0x441DB1` 同上 |
| `0x4C777A` | `0x4C7775` 同上 |

为什么闸门没红：`checkExitTargetsDispatchable` **只扫 `bb_exit_<EA>` 标签**，而这 6 处是
`s7_ok_N: ret i32 <const>` 的**内联常量返回**（形如 `out-user/aot/lift_aot.part00.ll:224782` 的 `ret i32 4295827`）。

---

## Q4 · 下一次复现该怎么取证

### 0）先说硬约束：**用户那棵 `out-user` 采不到证据**

```
rg -n "LIFT_DEV_CONTROL|LIFT_INSTRUMENT|LIFT_WATCH_BUILD" apps/emulator-lift/out-user/CMakeCache.txt
# LIFT_DEV_CONTROL:BOOL=OFF
# LIFT_INSTRUMENT:BOOL=OFF
# LIFT_WATCH_BUILD:BOOL=OFF
```

⇒ 用户二进制**没有**：`--until` / `--max-insns` / `--control-root`（原为未知参数 + exit 2）、
`--profile` / `--frame-log` / `--age-profile`（`run_app.cpp:1348` 起**响亮拒绝** exit 2）、`LIFT_WATCH` / `LIFT_FAULT_DUMP`（TU 不编）。
`out/`（dev 树）三项全 **ON**（`out/CMakeCache.txt`：`LIFT_DEV_CONTROL=ON` / `LIFT_INSTRUMENT=ON`），是唯一能取证的可执行。
⚠ 但它可能**比用户那棵旧**（`out/amayui-cli` mtime 13:34 vs `out-user/amayui-cli` 13:59）⇒ 下一轮要在 `out/` 里
**增量重建**一次（~10 min）再复现；本轮⛔ 不构建。

⚠ **不许拿用户正在跑的那份 `.appdata` 做复现**（`--user-run` 实例还活着，pid=64800）：每次取证都用
`cp -R .appdata .tmp/ea419261/appdata-runN` 的**私有副本** `--appdata`，且不要与活实例并行跑（同一 appdata 会互相写）。

**不改产品代码就能采的（用户二进制同样可用）**：

| 面 | 命令 / 变量 | 能给什么 |
|---|---|---|
| 收口读数 | `--log-level info` | `table : entries/lookups/hits/**misses**`、`insns`、`frames`、`region`（`aot_host.cpp:466`，闸门 `run_app.cpp:1324` = `level>=Info`） |
| 有界停止 | `--max-frames N` / `--time-limit S` | 把"跑多久才炸"变成读数 |
| 帧证据 | `--dump-frame <path>` / `--present-screenshot <path>` | 炸前最后一帧（"错子页面"的现场） |
| 插件读数 | `--plugin-profile`；`LIFT_PLUGIN_OPCODE_TRACE=1` | 每个插件 start/tick/render 墙钟；`0x3F2` handler 安装行（含 `old=`） |
| 别的 | `--region-log`（需 `--log-level info`）、`LIFT_SEH_TRACE`、`LIFT_SAFE_MEMORY`、`LIFT_HOST_FAULT_CRASH` | 区域表 / SEH / 内存安全 / 崩溃面 |

**只有 dev 树（`out/`）才有的**：`--until` / `--max-insns` / `--control-root` + `tools/emu-ctl.mjs pause|sample|global-get`、
`--profile`（`dispatch-top:`）、`--frame-log`、`--age-profile`、`LIFT_AOT_SHIM_TRACE=1`、`LIFT_WATCH`。

### 1）`--until` 把"崩点"变成"断点"（这是本轮最值钱的一条）

`aot_run.cpp` 的块边界顺序是：`cpu_.eip = ea`（`:859`）→ 控制层（`:886`）→ 合成 EA 泵 → **`--until`（`:922`）**
→ `lookup`（`:1071`）→ 崩（`:1074`）。⇒

```
# 完整 argv 见下面 P2（同一份命令，只是这条不一定要 shim trace）
apps/emulator-lift/out/amayui-cli <P2 的 argv> --until 0x419261
node tools/emu-ctl.mjs sample
```

`--until 0x419261` 会在**致命的那个 EA 上、lookup 之前**停（`stop : until-ea @ eip=00419261` 而不是 `decode-error`）。
停下后 `emu-ctl sample` 给的是**脚本身份 + 脚本位置**（人读一行 `TITLE.BIN:0x039C paused_at=… frame=…`）——
这正好是"错子页面"那一刻的**直接读数**；`global-get --kind … --index 0x…` 只能读 **script global 槽**。
⚠ 但 `[engine+0xA52F4]` / `+5D880` 这种**引擎对象偏移**没有 CLI 读取面（`global-get` 不读任意地址）⇒ 那两项只能靠 P4 的环或 `LIFT_WATCH`。
**这条不需要改一行代码**（`--until` 本来就是 dev 档的产品面）。

### 2）万一是"内存被写坏"，用 `LIFT_WATCH` 抓写者

`LIFT_WATCH` 会在 **guest fault** 时 dump 指定区间（`core/memory.cpp:66` 的口径；`follow` 只支持 LEN=4 且会**追指针**，`:609`）。
需要 `-DLIFT_WATCH_BUILD=ON` 的构建 —— `out/` 现在是 OFF，**在同一棵树里** `cmake -DLIFT_WATCH_BUILD=ON` 重配再增量重建
（⚠ `AGENTS.md §12.3`：⛔ 不开新 `out-<名字>`），而且它**只在 fault 时打印**、decode-error 不是 fault
⇒ 与"decode-error 前一刻"并不同源，优先级低于 1。⚠ 收工要把这项重配回去（否则 `out/` 里留着一棵带 watch 的树）。

具体怎么拿到地址（**这条在用户二进制上也能做**）：`LIFT_PLUGIN_OPCODE_TRACE=1` 会在 `0x3F2` handler 安装时打
`[plugin-op] handler table installed @ … engine=%08X table=%08X old=%08X new=%08X`（`plugin_script_opcode.cpp:478`）
⇒ `engine` 有了，`0xA52F4` 是常量偏移。语法（`memory.cpp:565`）：`LIFT_WATCH=0x<engine+0xA52F4>:4`（`>follow` 只对 LEN=4）。

### 3）若必须补诊断（⛔ 现在不做，只写进计划）

**最小改法**：把"最近 N 次 `next` 与其来源"记成一个环，只在 `LIFT_INSTRUMENT` 档编进来（产品档零成本）：

- 位置：`aot_run.cpp` 块边界（`:859` 之后），`if constexpr (lift::kInstrument)` 内 —— 与每派发计数同档；
- 内容：`{prev_ea, next_ea, src}`，`src ∈ {lifted_ret, shim, lift_dyn, synthetic}`（`lift_dyn` 的 miss 在
  `lift_abi.cpp:818` 就能标，shim 在 `aot_run.cpp:1020` 的 `lift_shim_id` 调用点标）；
- 输出：`DecodeError` 分支（`:1074`）**一次性**打 16 行 —— 符合 `AGENTS.md §12.8-3`（一次性输出不许收）；
- **属不属于产品语义**：不属于。它不改 guest 可见语义，也不进默认档（`LIFT_INSTRUMENT=OFF` 时整段不编）；
  但**不能**做成默认档的每派发一次 store —— 那是热路径成本，得 opt-in。

---

## 可执行的下一轮取证步骤（按优先级）

**P1（≤5 分钟，现在就能跑，不改任何东西）· 把"哪一次 run、多大读数"钉住**

```bash
cd <repo>
git rev-parse --short HEAD && git status --porcelain | head
shasum -a 256 apps/emulator-lift/out-user/amayui-cli apps/emulator-lift/out/amayui-cli
node tools/experience.mjs status        # 只读；ACTIVE 就别碰那个 pid（现在 pid=64800 活着）
# 复跑同一条 argv（来自锁文件 / amayui-cli.json），只加一个开关，且 appdata 换成私有副本：
cp -R .appdata .tmp/ea419261/appdata-run1
cd apps/emulator-lift
./out-user/amayui-cli --user-run --appdata ../../.tmp/ea419261/appdata-run1 \
  --game-dir ../../links/install --present window --audio sdl --skip-logo --cursor-warp --sound \
  --plugin hud --plugin field-point-visible --plugin adv-jp-hover --plugin alchemy-helper --plugin vortex-hud \
  --log-level info
```

要抄下来的三行：`stop …` / `table : entries=… misses=…` / `insns :`+`frames :`。
**判据**：若 `misses == 1` 且 `entries == 35345`，则表与本次静态证据同形（本仓 `out/` 也是 35345）；
若 `entries != 35345`，说明用户的二进制不是当前源 ⇒ **先对齐构建再谈语义**。

**P2（复现时）· `--until 0x419261` 当断点**（dev 树；见 Q4-1）—— 一次 run 就能拿到"停之前那一刻的完整帧状态"。

```bash
cd apps/emulator-lift
cmake --build --preset <本机 preset>            # out/ 可能比 out-user 旧（13:34 vs 13:59）⇒ 先增量重建
cp -R ../../.appdata ../../.tmp/ea419261/appdata-run2
LIFT_AOT_SHIM_TRACE=1 ./out/amayui-cli \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --game-dir ../../links/install --appdata ../../.tmp/ea419261/appdata-run2 \
  --present window --audio sdl --skip-logo --cursor-warp --sound \
  --plugin hud --plugin field-point-visible --plugin adv-jp-hover --plugin alchemy-helper --plugin vortex-hud \
  --log-level info --profile --frame-log --until 0x419261 \
  --control-root ../../.tmp/emu-ctl --time-limit 300
# 另一终端（停在 until-ea 之后）：
node ../../tools/emu-ctl.mjs list && node ../../tools/emu-ctl.mjs sample
```

判读：`stop : until-ea @ eip=00419261` ⇒ 复现成功，且 `sample` 里的帧状态就是"错子页面"那一刻；
`stop : decode-error @ eip=00419261` ⇒ `--until` 没生效（`LIFT_DEV_CONTROL=OFF` 的二进制 / 该 EA 没被派发过）。
⚠ 若这次 run 里它**压根没出现** ⇒ 不可复现成立，转 P3/P4（不要为了凑一次复现去改产品代码）。

**P3（P2 拿到 `eip` 是 `0x419261` 之后）· 判"从哪来"**：P2 的 run 已经开了 `LIFT_AOT_SHIM_TRACE=1`，
先看停下前**最后 5 行** `[aot-shim]` —— 是不是"某个 shim 返回了一个怪 EA"（若最后一条 shim 的 `next` 就是 0x419261，
那就不是 `lift_dyn` 也不是 `lifted ret`）。再对照 `--profile` 的 `dispatch-top:` 看 0x4192xx 段的派发份额
（`profile` 只是归因、⛔ 不进判据）。`[engine+0xA52F4]` 的**值**靠 Q4-2 的 `LIFT_WATCH` 或 P4 的环。

**P4（只有 P1–P3 都无解才做）· 加 `LIFT_INSTRUMENT` 档的"最近 N 次派发"环**（Q4-3），一次 run 定案。

**顺带（与本停点无关、但建议立单）**：`scan_ret_targets.mjs` 那 6 个"表外常量返回"是
`--verify-split` 判据 5 的**形状漏洞**（只扫 `bb_exit_`，不扫内联 `ret i32 <const>`）；
它们今天不炸是因为前面那条 `call __CxxThrowException@8` 不返回 —— 属于"静默等踩"。

---

## 附：本次用到的可复跑命令（全部只读）

```bash
node tools/disasm.mjs --at --ea 0x419260 --lines 25          # Q1.1 指令序列
node tools/disasm.mjs --at --ea 0x4192F0 --fn                # Q3 该族函数区间
rg -n "0x00419260|0x00419290" apps/emulator-lift/out/aot/lift_table.inc
rg -c "^LIFT_AOT_ENTRY"      apps/emulator-lift/out/aot/lift_table.inc
rg -c "^0x" apps/emulator-lift/aot/closure.txt
node .tmp/ea419261/scan_pmf.mjs corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
node .tmp/ea419261/scan_ret_targets.mjs apps/emulator-lift/out-user
rg -n "0A509Ch|0A52F4h|0A30D8h" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
```

## 待核（本轮没答的）

1. `0x419260` 到底是哪条 leader 让它变成孤儿并提升的（推断是 `0x41925F retn` 之后的落点）——
   可核：`emulator-lift-gen --stats` 的 `orphan promotions=` 读数（`lift_gen.cpp:5662`）。
2. `0x419261` 在真机上到底会不会被踩到（如果 guest 真有 `+1` 的写法，应该在**某个插件 scriptlet 注入的 opcode**
   里，而不是 guest 静态代码里）—— 待 P2 的 `sample` 读数。
3. 6 个表外常量返回是否需要一条 `bb_exit_` 形状以外的闸门 —— 待裁决（属需求/缺陷登记，不在本次边界内）。
