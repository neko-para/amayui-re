# R4 review：函数边界 / 调用 / 取址 / shim-COM 边界（独立取证）

> 注：报告中的一次性分析脚本、工作上下文与生成物是 2026-12-17 的临时验证资料，未入库；相关路径仅记录当时使用位置。

日期：2026-12-17（Asia/Shanghai） · 工作树：`E:\Projects\amayui-re`（main）
范围：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F086…`）+ `corpus/assets/agerc/AGERC.DLL`，
语料 `corpus/disasm/files/{AGE.EXE__dumped.sectfix.EXE,AGERC.DLL}.{lst,c}`（只读）。
纪律：所有结论锚 **EA**；只写 `docs/05-redesign/2026-12-17-lift-plan-audit/`；本轮未开子代理、未构建产品、未跑全量测试、未 commit。

**结论一句话**：方案 A–E 的大方向没有硬反证；但 "**函数 = `proc near`**"、"**未知调用目标只来自 guest `offset` 取值**"、
"**唯一中段进入 = EH funclet**" 这三句话按字面都不够精确：目标里存在**非 proc 的函数入口**（adjustor/vcall thunk、
`jmp` thunk、`_atexit` 回调、runtime helper）、**非 `offset` 来源的函数指针**（GetProcAddress / EncodePointer /
COM vtable / 跨模块导出），以及**被多个函数共享的 EH chunk**。这些是"方案需细化/明确"而非推翻策略。

---

## 0. 方法 / 命令 / 口径

自写只读脚本（均在 `docs/05-redesign/2026-12-17-lift-plan-audit/tools/`，只读语料与 PE 字节）：

| 脚本 | 作用 |
|---|---|
| `lstlib.mjs` | `.lst` 解析（proc/label/insn/collapsed/注释；**只把 `.text`/`poly` 的指令行当指令**） |
| `pe.mjs` | PE 节表/字节/导入表读取 + `call/jmp` 机器码解码（E8/E9、FF15、FF D0…） |
| `scan01.mjs` | proc / COLLAPSED / label / 间接调用 / ret 形态计数 |
| `scan03.mjs` | 按**机器码**解码所有 call/jmp；直接/间接分类（IAT 槽 / reg / rel） |
| `scan05.mjs` / `scan06.mjs` | proc∪chunk∪collapsed 之外的"孤儿代码"覆盖统计与分类 |
| `scan07.mjs` | 代码/数据里所有 `offset X` 的目标分类（锚到 proc/chunk/collapsed/label） |
| `scan09.mjs` | 数据 `dd offset` 里"字符串字节被 IDA 误当 offset"的检测 |
| `scan10.mjs` | `offset loc_` 的上下文；switch `jpt_*` 表目标是否在所属函数内 |
| `scan11.mjs` | `call reg` 的来源（同函数回看 12 条：mem/import-slot/call 返回值/offset…） |

关键外部命令：
`node tools/disasm.mjs --at --ea <EA> --lines N --bytes N` · `node tools/disasm.mjs --cases --ea <EA>` ·
`node tools/disasm-fn.mjs summary`。

**工具诚实项 / 语料口径（先读）**
- [已核] `disasm-fn summary` 的 3124 是 `.lst` 里**解不出目标**的 `call`/`jmp` 点（`INDIRECT_CALL_RE` 含 `jmp`，
  且只统计落在 `proc near…endp` 内、不含 chunk/孤儿代码里的调用点）；7743 是"数据 item 里的 `dd offset`"，**不是**
  "函数指针表项"——它含 EH/RTTI/字符串误判；4488 是 `c-addr` + `table:` 的**去重目标集**（口径见
  `tools/lib/catalog.mjs` 的 `scanListing`/`collectTableTargets`）。
- [已核] `COLLAPSED` 块在 `.lst` 里**一行指令都没有**，但其**字节在 PE 里真实存在**（`--bytes` 可读），
  是 IDA 列表折叠，不是二进制里没有代码。
- [已核] IDA 会把**字符串字节**误显示成 `dd offset loc_*`（例如 `.data:00520DD8 off_520DD8 dd offset loc_494B4E`，
  实际字节是 `"NKI\0"`，前后是 `"TIMER_BUNKI\0TIMER_MESSKIP\0"`；`--at --ea 0x520DD8 --bytes 32` 可证）。
  ⇒ 不能把 `dd offset` 计数直接当"函数指针表项"。

---

## A. 函数边界

### A1. 数量与分布 [已核]
命令：`node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan01.mjs`

| | AGE.EXE | AGERC.DLL |
|---|---|---|
| `proc near` | **3813**（.text 3810，poly 3：`sub_5C3510/5C351F/5C3528`） | **221**（全 .text） |
| 有 `.c` | 3798；无 `.c` 15（`summary`） | — |
| `COLLAPSED FUNCTION` | **1683**：`j_*` import thunk **328**（poly 286 + .text 42）、非 j_ **1355**（`std::` 843 / 具名 511 / `sub_` 1） | **1478**（j_ 376、非 j_ 1102：std 297/具名 802/sub 3） |
| `COLLAPSED CHUNK` | **122**（全 .text） | 13 |
| `START OF FUNCTION CHUNK`（EH chunk） | **502**（`__unwind` 标签 485；总 29,785 B，4–640 B） | 4 |

- 具名 proc：AGE 只有 `StartAddress`(0x402380)、`Proc`(0x45EAC0)、`_GetClassObject@4`(0x4B52F0)、`_WinMain@16`(0x4BA890)、
  `fptc`(0x4D5E40)、`CompareFunction`(0x4D9AA0)。
- AGERC 导出 21 个（如 `_SetMapWallPX@20` 等）是**导出表**里的名字；其中很多导出地址是 5 字节 `E9` thunk。

### A2. 共享 chunk / 多入口（"同一函数体/中段"）[已核]
- EH chunk **97 个有多个 parent**，最多 **17 个 parent**；例：`.text:00401C90`（`START OF FUNCTION CHUNK FOR sub_401FA0`
  + 12 条 `ADDITIONAL PARENT FUNCTION`，13 个 parent，8 字节 `push ecx; call DeleteCriticalSection; retn`）。
  命令：`scan02.mjs`（chunks 段）与 `--at --ea 0x401C90`。⇒ 同一个 cleanup/handler 代码被多个函数共享，入口由 EH 元数据/
  返回地址决定，不是 proc start。
- **thunk proc**（`Attributes: thunk`）：11 个，均是 `jmp <target>`，例：`sub_4137D1`(0x4137D1)→`loc_4138C8`
  （目标在 `sub_412290` 的 chunk 中段，是该 catch funclets 的 continuation 共享尾）；`sub_453530`→`sub_453150` 等。
- **adjustor thunk**：
  - stdcall this-adjustor 形式（`sub [esp+arg_0], imm; jmp`）：38 处，其中 **36 个是 proc 入口**（例：`sub_403240`
    0x403240 `sub [esp+arg_0],18h; jmp sub_402990`）。
  - thiscall this-adjustor 形式（`sub/add ecx, imm; jmp`）：**348 对的粗计数**，其中 **15 个是 proc 入口**
    （例：`sub_403290` 0x403290 `sub ecx,8; jmp sub_403380`）；其余多数是函数内的 destructor tail-call。
  - **不是 proc 的 adjustor**：`loc_4D6E70`/`loc_4D6E80`（`sub [esp+arg_0],4; jmp sub_402990/sub_402970`，
    在 `sub_4D6E60` 的 proc 区间内）和 `loc_487BF0`（0x487BF0 `sub ecx,160h; jmp sub_488A50`，孤儿代码）。
  - 这些"非 proc 入口"确实被**函数指针表/虚表**引用：`.data:0052F7D4 ??_7CPosPassThru@@6B@_0 dd offset loc_4D6E80`、
    `.data:0052F7D8 dd offset loc_4D6E70`；`.data:005284D8 off_5284D8 dd offset loc_487BF0`
    （由 `0x487B24 mov dword ptr [esi+160h], offset off_5284D8` 写入对象）。
- **ICF/COMDAT 折叠**：`.lst` 里没有 `Alternate name` / `COMDAT` 标记（0 处）；是否有同体不同址的 ICF 折叠
  [待核]（需规范化指令序列比对）。

### A3. proc 之外的代码（函数边界不完整）[已核]
命令：`scan05.mjs`/`scan06.mjs`（按 proc∪chunk∪collapsed 覆盖统计）

- AGE：`.text/poly` 中 **783 条指令落在 proc/chunk/collapsed 之外**，分 90 块：65 块是嵌在 `.text` 的数据
  （`jpt_*`/`byte_*` 等），4 块单条 `jmp`，**21 块是真代码**。真代码里有：
  - **具名 runtime helper 但没有 `proc`**：`__ftol2_sse_excpt`(0x4E82DC)、`fFMOD`(0x4E8CC4)、`___endstdio`(0x4EDF42)、
    `__rttospopde`(0x4F2643)、`fFYTOX`(0x4F3470)、`__rtinfpop`(0x4F359F)；
  - **adjustor** `loc_487BF0`；
  - **无 label 的完整函数**：`0x4E40C0`（42 条，`push ebp; mov ebp,esp…`）、`0x4E6610`（130 条）、`0x4E68D0`（234 条）；
  - **静态初始化/析构回调函数**：`0x51C140`、`0x51C220`、`0x51C291`、`0x51C310`（见 A4）；
  - 其余是 **collapsed FUNCTION 之后露出的尾巴**（如 `_JumpToContinuation` 0x4E7007 collapsed 0x2D B，
    0x4E7034 却露出 `pop ebx; leave; retn 8`；`___initconout` 0x51307E 之后 0x51309D 露出 `mov eax, hConsoleOutput…`）。
  - 例：`_JumpToContinuation` 0x4E7007；`___initconout` 0x51307E。
- AGERC：孤儿代码 84 块（大量 5 字节 `jmp` thunk/exportthunk，如 `0x10095190: jmp ds:InitializeCriticalSectionAndSpinCount`）。
  `.text` 里 `loc_` 标签 926 个，其中 822 个在 proc/chunk/collapsed 之外（多数是 thunk 标签）。
- ⇒ **只用 `proc near` 切函数会漏**：AGE 至少 1683 collapsed + 502 chunk + 21 孤儿代码块 + 328 个 import thunk；
  这些不能都算"没有代码"。

### A4. 中段进入的形态（核实方案 "唯一规范化中段进入是 EH landing pad/funclet"）[已核]
命令：`scan03.mjs`、`scan07.mjs`、`scan10.mjs`、`--at`/`--cases`。

**(a) 直接 `call` 到中段：0**
- 机器码解码：AGE `.text/poly` 的 `call rel32` 目标类只有 `procStart`(11752) 与 `collapsed:FUNCTION`(4226)；
  **没有 `call rel32` 指向任何 proc 的中段**（`scan03.mjs`）。
- `call loc_*` 文本形式 0 处。

**(b) 直接 `jmp`（不是 tail call 到函数起点）**
- `jmp loc_*`（IDA 标签）：sameProc 4004、fromChunk 135、**chunk 18**、**otherProc 0**（AGE）；
  AGERC：sameProc 369、fromChunk 281、otherProc 1（0x10044296→loc_100442C4：源在 `sub_100441D0` 的 catch 路径，
  目标是 `sub_100442B5` 的 EH continuation 中段；`sub_100442AF` 0x100442AF `mov eax,offset sub_100442B5; retn`
  返回该 continuation，属 EH 机制）。
- 机器码解码的 rel32 `jmp`：target class `midSameProc` 1179、`procStart` 1150、`midOtherProc` **3**、`chunk` **111**、
  `collapsed` 521+34、noOwner 5。
  - 那 3 个 `midOtherProc`：0x41354C→loc_4123F0、0x4135BC→loc_4122E0、0x413895→loc_4122E0；源是 `sub_412290`
    的 EH chunk/其 `endp` 后紧跟的 catch 代码（0x41354C 在 `sub_412290` endp 之后，另外两个在 owner=sub_412290 的
    chunk 内），目标是 `sub_412290` 主函数体的 catch 续接标签。**属同一个逻辑函数的 EH 路径**，不是"跳到别的函数中段"。
- `jmp <chunk>` 的 111 个：从 proc/孤儿跳到 `START OF FUNCTION CHUNK` 标签（EH cleanup/catch/handler 路径、共享尾部）。
- **switch 跳转表跨函数：0**。`scan10.mjs`：56 个 `jmp ds:jpt_*[reg*4]` 站点、62 张 `jpt_*` 表、**473 个目标全部落在
  所属函数（proc 或 owner proc）内**。`node tools/disasm.mjs --cases --ea 0x418BC7` 例子：`sub_418CC0` 的
  `jpt_418CF8` 9 个 case 全在 `loc_418CFF…`（本函数内）。
- `jmp` 到共享尾部：`locret_*` 只是函数内的 `retn` 标签（如 `loc_409D1A`，无 `jmp locret_`）。

**(c) 取地址得到中段地址（`offset loc_*`）**
- 代码里 `offset loc_*`：**648 处**；按助记符：`mov` 36、`push` 5、其余是 `.text` 内数据（`dd` 548，主要是 switch 表）。
  - `mov eax, offset loc_X; retn`：**catch funclet 的 continuation 返回**（C++ EH 规范形态）。例：0x40A853
    `mov eax, offset loc_40A859; retn`（在 `sub_40A526` 的 catch 区，0x40A831 `; catch(...) // owned by 40A526`）。
    30 处 mov 在 proc 内（IDA 未把 catch 区切成 chunk）、6 处在 chunk 内。
  - `push offset loc_*`：**5 处**：
    - 3 处是 **`_atexit` 回调**（`0x51C171 push offset loc_51C310`、`0x51C191→loc_51C340`、`0x51C1B1→loc_51C370`，
      紧接着 `call _atexit`）；这些 `loc_*` 是**独立函数起点**（不在任何 proc/chunk 里，前面是 `align 10h`，
      函数体如 `0x51C310 cmp ds:dword_5505F8,10h…`），**不是中段**；
    - 2 处是 **SEH handler 地址**（`0x4D6E95 push offset loc_51B46B`、`0x4D7015 push offset loc_51B46B`，
      紧跟 `mov eax, large fs:0` 的 EH 注册序言，见 A5）。
  - **数据里 `dd offset loc_*`**（`scan07.mjs`）：1668 条中绝大多数是 EH 元数据（`UnwindMapEntry`→cleanup loc、
    `HandlerType`→catch loc、`TryFrame` 等）与 switch `jpt`（在 `.text`）。另有**假阳性**：字符串字节被 IDA
    当 offset（`scan09.mjs` 找到例如 `off_520DD8→loc_494B4E`，字节是 `"NKI\0"`，前后是 `TIMER_*` 字符串；
    AGERC 也有 `??_7File@@6B@` 附近 1 例；**不要把这类 `dd offset loc_*` 当成函数指针**）。

**(d) 由 OS/运行时直接进入的 handler/funclet（不是 call、也不是 `offset` 取址后被 guest 调用）**
- EH 序言形态 [已核]：`push ebp; mov ebp,esp; push -1; push offset SEH_<fn>; mov eax,large fs:0; push eax;
  mov large fs:0,esp; …`（0x401100..0x401105 起）。age 里 `push offset SEH_*` **702 处**、`large fs:0` 读写
  **1587 写 / 706 读**、`mov large fs:0,...` 等。
- SEH handler thunk 本身是 chunk：如 `SEH_401100` 在 0x513426（chunk of sub_401100）：读 `[esp-4+arg_4]`（465 处）、
  `xor ecx,eax; call sub_4E73EB`（cookie 检查），最后 `mov eax, offset stru_543CD8; jmp ___CxxFrameHandler3`
  （0x513449）。`___CxxFrameHandler3` 本身就是 collapsed（0x4E7094，0x36 B）。
- `.data` 的 `HandlerType` 指向 catch funclets：`__catch$` 20 个只在 `.data` 出现（HandlerType 里的 offset），
  当前语料里**没有 `__catch$` 的 `.text` 标签**；对应代码实际是 `; catch(...) // owned by <EA>` 注释的 `loc_*`
  或 chunk 标签（例 0x40A831、0x40AEA5）。
- `RtlUnwind` 4 处（含 `j_RtlUnwind` thunk；直接调用点在折叠函数里 [待核]）、`RaiseException` 1 处、
  `SetUnhandledExceptionFilter` 4 处、`_set_se_translator` 1 处（见 D3）。

**小结**：`call` 到中段=0；`jmp` 到别函数中段只有 3 处且是同一逻辑函数的 EH 路径；switch 表全部函数内；
  `offset loc_*` 的中段引用**几乎全是 EH**（catch continuation / cleanup / handler），非 EH 的 `loc_*` 取址
  （`push offset loc_51C310` 等）实际是**独立函数入口（只是 IDA 没标 proc）**。
  ⇒ 方案"唯一规范化中段进入=EH landing pad/funclet"在**"按逻辑函数"**的口径下成立；但必须补：
  **"函数入口集合"≠ `proc` 集合**（见 A2/A3/A4 与 B）。

### A5. 返回地址改写 / `push offset loc_` 当函数指针 [已核，抽样]
- 没有 `[ebp+4]` 的直接读写（0 处）；`[esp]` 只有 `fstp/fnstcw`（把浮点结果写到临时栈槽）与 0x51C2B3
  `mov dword ptr [esp], offset ??__F…`（复用刚 `call` 的参数槽，给 `_atexit` 传参，**不是**改返回地址）。
- 无 `ret` 目标改写、无 `mov [ebp+4]`、无 `push sp`/`pop esp`/`xchg esp`/`mov esp,[mem]`。
- 但存在 **2 个 `fuzzy-sp` 函数**（见 C3）会读 `[ebx+4]`（IDA 标为 retaddr）并存进局部量；详见 C3/E。

---

## B. 间接调用/跳转 与 "函数地址来源"（§1.5、§3.1 第 4 项）

### B1. 间接控制转移的分类与计数 [已核]
命令：`scan03.mjs`（机器码解码）+ `scan11.mjs`（`call reg` 来源）

AGE（`.text/poly`，含 chunk/孤儿代码；`call` 总 20491、`jmp` 5984）：

| 形态（机器码解码） | 数量 | 说明 |
|---|---|---|
| `call rel32` → proc start | 11752 | 普通直接调用 |
| `call rel32` → collapsed function | 4226 | 含 `j_*` import thunk 与 std/CRT library 函数 |
| `call` 绝对间接（`FF 15`）→ PE IAT 槽 | **1457** | KERNEL32 734 / GDI32 367 / USER32 232 / WINMM 76 / ole32 36 / OLEAUT32 7 / imagehlp 3 / ADVAPI32 2 |
| `call` 绝对间接 → guest 数据全局（非 IAT） | 13 | `dword_55E1B4`(7) / `dword_55E1B8`(4) 等 |
| `call` 非绝对 r/m（`FF /2`：寄存器或 `[reg+disp]`/`[ebp+var]`） | 3043 | IDA 文本 = `call reg` 3028 + `call dword ptr …` 9 + `call [ebp+var]` 6；来源见 B2 |
| `jmp rel32` | 3003（另有 short jmp 2890 未解码） | 尾调用/局部跳转（分类见 A4） |
| `jmp` 绝对间接（`FF 25` 或 `FF /4` abs） | 59 | PE IAT 3 + **`jpt_*` switch 表 56**（`jmp ds:jpt_x[reg*4]` 解码成 abs disp32） |
| `jmp` 非绝对 r/m | 32 | IDA 文本 = `jmp reg` 26 + `jmp dword ptr [reg+off]` 6 |

AGERC（`.text`，call 2289、jmp 1210）：`call rel32` 1361（procStart 151 / collapsed 1210，含 `j_*` thunk）、
`call` 绝对间接 644（USER32 553 / KERNEL32 75 / ADVAPI32 7 / WINMM 5 / SHELL32 4）、`call` 非绝对 r/m 280；
`jmp rel32` 800（另有 short 259）、`jmp` 绝对间接 151（IAT 145 + `jpt` 6）。

**工具 3124 的口径**：= `.lst` 中 `call`/`jmp` 操作数为寄存器/`dword ptr`/`[`/`ds:`（不含 jpt? 含 ds:）且落在 proc 内；
  `scan03` 的独立解码给出 `call` 间接（reg + 非 IAT abs）≈ 3056、`jmp` 间接（reg + abs，去掉 jpt）≈ 88；
  与 3124 同量级，差异来自 chunk/孤儿代码与 short jmp 的解码口径。**3124 含 jmp，不只是 call**（[已核]）。

### B2. `call reg` 的来源（3028 个，同函数回看 12 条）[已核，抽样口径]
`scan11.mjs` 读数（AGE）：

| 最后写该寄存器的指令 | 数量 |
|---|---|
| `mov reg, [reg+disp]`（对象内存/vtable/结构体字段） | **2631** |
| 找不到写者（在更早的基本块/传参里） | 182 |
| `mov reg, <ImportName>`（IAT 槽） | 167 |
| **`call` 返回后直接 `call reg`** | **36**（其中 GetProcAddress→`call eax` 8 处：0x407B65/407B96/4088D6/408B36/409B36/435226/4901D8/4BB456；另 0x48E…） |
| 其它（lea/pop/or/xor/寄存器抄写） | 12 |

- 结论：**静态上绝大多数（≈ 87%）间接调用来自"从对象内存读一个函数指针"**（虚函数/结构体回调），
  而不是"从 `offset` 直接取"。
- `call reg` 的主形态证据：`0x4017B6 mov edx,[esi]; 0x4017B8 mov eax,[edx]; 0x4017BE call eax`
  （vptr→slot→call；`this` 在 ecx，参数 `push 1`）；即 `mov reg,[reg+disp]` 模式。
- `call [ds:global]`：`0x40597B call ds:dword_55E1B4`（7 处）等；`dword_55E1B4` 由
  `0x4BA947 mov ds:dword_55E1B4, eax` 写入，而 eax 来自 `0x4BA942 call sub_453870`（`mov eax,[ecx+0Ch]; retn`）
  —— **运行时从对象字段取出的函数指针**（不是 `offset` 字面量）。
- **反例候选（不是 guest `offset` 来源）**：
  1. **GetProcAddress 返回值被直接调用**：`0x407B65 call GetProcAddress("RegisterTouchWindow")`
     → `0x407B6B mov ds:dword_55C398,eax` → `0x407B7A call eax`；另有 8 处同样（列表见 B2 表）。
  2. **EncodePointer/DecodePointer**：`0x50812D..0x508223`（在 `sub_5080CC`）：GetProcAddress 得到 host 函数指针
     → `call EncodePointer` → 存 `dword_55F138/13C/140/144/148` → 之后 `DecodePointer` → `0x5081E9 call eax`、
     `0x508203 call eax`、`0x508223 call eax`。这些是 host USER32 API（MessageBoxW/GetActiveWindow/…），
     **不是 guest 函数**，但 guest 把指针当普通 32 位值存/解码/调用。
  3. **COM/DirectX 对象 vtable**：`0x40759B call CoCreateInstance`（13 处）、`0x498D0F call j_Direct3DCreate9`
     （另有 Direct3DCreate9Ex `0x47C95F`）；返回对象在其 vtable 槽被读并 call（形态同 0x4017B6）。这些函数地址
     在 host DLL 代码里，guest 内存里只有 32 位 vptr/槽值。
  4. **跨模块 GetProcAddress**：`0x48E744 LoadLibraryA("AGERC.DLL")` → `0x48E7A8/0x48E7BA/0x48E7CC
     GetProcAddress("_GetInstance@0"/"_ShowDialog@12"/"_OperateMenu@16")` → 存 `[esi+8]/[esi+0Ch]/[esi+10h]`
     （对象字段）→ 以后间接调用（见 D4）。
  5. **`call` 返回值直接当函数指针**：除 GetProcAddress 外，`0x43C3B3 call sub_4034C0 → 0x43C3C7 call ecx`、
     `0x5081E3 call DecodePointer → 0x5081E9 call eax` 等（36 处）。
- **没有找到"纯算术算出代码地址再 call"的实例**：`call reg` 中 `lea`/`xor`/`or` 命中是线性回看跨基本块的误报
  （例 0x477BF0 `xor eax,eax; retn` 之后的 0x477C05 `call eax` 属另一分支；0x4D616F `or eax,80070000h` 之后
  0x4D6182 `call eax` 同理）—— [已核] 对 3028 个 `call reg` 的抽样；[待核] 完整数据流仍无法静态定论。
- `jmp reg` 26 个：多为虚函数尾调用/`jmp [reg+disp]`；无证据指向中段。

### B3. 函数指针表：内容 / 偏移 / 动态改写 [已核]
- **vftable 在可写 `.data`**：323 个 `??_7*` 定义（`scan07` 见 `vftable dd offset entries: 2427`）。
  目标分类：`procStart` 1584、`namedOther`(多名单 `?` mangled 方法名) 513、`mangled`(??/RTTI 等) 214、
  `dataSymbol` 112、**`midProc` 4**（就是 A2 的 `loc_4D6E80/4D6E70`，即 vtable 条目指向 proc 内的 adjustor 标签）。
  例：`.data:0051D95C ??_7CAsyncOutputPin@@6B@ dd offset sub_402970`。
- **`off_*`/其它数据 item**：`off_` 285 个 `offset`（84 procStart、7 mid、7 collapsed、131 dataSymbol、13 mangled、
  42 namedOther、1 codeOutside=`loc_487BF0`）；很多 `off_*` 实际是**字符串/数据指针表**（如 locale 表），不是函数指针表。
  另有 `dword_*/stru_*` 里的 `dd offset`（EH 元数据、RTTI）。
- **带偏移的指针**：没有找到 PMF（member function pointer）表 [待核]；但有大量 **adjustor thunk 地址**被放进表
  （A2 的 `??_7CPosPassThru@@6B@_0` 与 `off_5284D8`），这是"带 this 偏移的函数指针"的等价实现形态（thunk 内 `sub ecx`/
  `sub [esp+arg_0]`）。
- **动态改写**：能观察到的是**写对象/全局的 vptr 或函数指针字段**（`mov [obj], offset ??_7…` 1035 处；
  `dword_55F138…` 运行时写；`dword_55E1B4` 写）；**没找到写 vtable 表项本身**（`??_7` 只作为 `offset` 出现）。
  `.data` 是可写段（PE `Flags C0000040`），所以"表可被改写"在物理上成立，但当前没有 guest 代码写表的证据 [已核]。
- **switch 表**：62 张 `jpt_*` 在 `.text` 内，是数据不是函数指针；`dd offset loc_*` 548 处是这些表。

### B4. "未知目标都能追溯到先前取函数地址"的判断 [已核]
- 若"取函数地址"包含：**code/data `offset`** + **vtable 表项** + **结构体字段写 `offset`** +
  **shim 下发的 handle**（GetProcAddress/EncodePointer/COM/跨模块），则**观察到的来源可以覆盖**；
  - 但若只指 guest 的 `offset`，**不成立**（B2 的 1–4 是反例）。
- 方案 §1.5 的失败模式（"查不到就 abort"）需要区分：
  1. **guest 函数**：地址表 = proc starts ∪ 所有 `offset`/table/vtable 目标（含 adjustor thunk、`_atexit` 回调等
     非 proc 入口）；
  2. **shim/host 函数**：由 runtime 分配的 32 位 handle（GetProcAddress、COM vtable 槽、DLL 导出），
     不能靠静态 EA 表查，必须走运行时 handle→shim 表；
  3. **中段**：只有 EH landing pad/funclet（及 EH 返回 continuation 地址）与"非 proc 入口标签"；
     **"非 proc 入口"不等于中段**。
- 方案需把"取函数地址"与"未知目标"的定义扩到（2），并把（1）的入口集合从 proc 扩到 address-taken 目标。

---

## C. 调用约定 / 栈 / 取地址（§1.3、§1.2）

### C1. 调用约定与返回形态 [已核]
命令：`scan01.mjs`（ret 统计）、grep `.c` 签名（Hex-Rays 推断，仅作旁证；`#define __thiscall __cdecl` 垫片不计）。

- `ret` 形态（AGE，全 `.text` 指令）：**`retn`（0 清除）2617；`retn imm` 2971；合计 5588**。
  `retn imm` 占比 53.2% ⇒ stdcall/thiscall 大量；`retn` 0 清除 ⇒ cdecl/无栈参函数。最大 `retn 108h` 在 0x4B886E。
- `.c` 关键字计数（含原型，仅量级）：`__thiscall` 7282、`__stdcall` 3014、`__cdecl` 799、`__fastcall` 26、
  `__usercall/__userpurge` 122/42。
- 判定依据：
  - stdcall/thiscall：`retn imm` + 被调方清栈；thiscall 还看 `this` 在 `ecx`（例：0x4D6E60 `; char *__thiscall sub_4D6E60(int *this,char)`；
    `0x4D6E90` 处 `mov esi, ecx` 等）。
  - cdecl：`retn`（0 清除）+ 调用方 `add esp, N`（例：`0x4012A0 call ebx; add esp,4` 之后）。
  - fastcall：`.c` 26 处，未单列机器码验证 [待核]。
  - `__usercall/__userpurge` 122/42：**Hex-Rays 的非标准 ABI 建模**（寄存器传参/返回、custom frame），
    典型是 `sub_479A80`、`sub_4B0360`（fuzzy-sp，见 C3）与 `Proc`/`fptc` 等；需按每函数处理 [待核]。
- 返回结构体（sret）：`return_ptr` 在 `.c` 为 0；未做全量 sret 枚举 [待核]（建议在 §3.1 第 2/3 项加一条机械判据）。
- 浮点返回：`.c` 定义里 `double __` **51 个**（e.g. `sub_4080B0` 0x4080B0、`sub_418290` 0x418290）；
  x87 指令仍多（AGE `fld` 4514 / `fstp` 4735 / `fild` 934），浮点返回走 st(0) [已核 量级]。
- `.c` 有 `__thiscall __cdecl` 垫片、`unknown_libname_*` 等，说明 `.c` 只是改写视图，不能当 ABI 真源。

### C2. 可变参数 [已核]
- `.c` 中 `...` 68 处；代表：`sub_4BFD50`（0x4BFD50 `void(char *Format,...)`）、`sub_4BFDA0`、`sub_4BFE00`、
  `sub_4A1C50`（0x4A1C50）、`sub_408050`、`sub_4C8EE0`。
- 形态（0x4BFD50）：`lea eax, [ebp+ArgList]`（0x4BFD66，ArgList 是第一个栈上的变参槽）→ `push eax` →
  `call _vsprintf_s`（0x4BFD77）。即 **MSVC `va_list` 就是指向首个变参的 `char*`**，不是结构体；
  `va_start`/`va_end` 退化成 `lea`。
- `wsprintfA` 61 个调用点（varargs Win32 shim，cdecl）；`_vsprintf_s` 若干。
- 影响：宿主 ABI 化变参需要**在 arena 里物化连续参数区**（C++ 变参不能直接映射到 host 的 `...`），
  方案 §1.3 已列 `va_list` 待识别；这是具体形态证据。

### C3. `alloca` / stack probe / 显式 ESP·EBP [已核]
- `__alloca_probe`：**39 个调用点，22 个不同 proc**：`sub_401100, sub_43E9F0, sub_454A20, sub_457CE0, sub_45F1B0,
  sub_484760, sub_491060, sub_499290, sub_4B06D0, sub_4D9AC0, sub_4DA000, sub_4DB810, sub_4DBAE0, sub_4DC7D0,
  sub_4DC9C0, sub_4DD1B0, sub_4DD310, sub_4E0DC0, sub_4E16D0, sub_4E2130, sub_4E2A30, sub_4E3EE0`。
  没有 `_chkstk`/`__chkstk` 符号（0）。
- 巨型帧：`sub_401100` 有 `var_D45C`（-0xD45C ≈ 54 KB）且调用 `__alloca_probe`（0x401116）；说明栈分配与探测是真实存在的。
- 显式栈操作：
  - `mov esp, ebp` 2343（epilogue）、`leave` 33、`lea esp,[esp+0]` 210（MSVC NOP 填充，不是取址）。
  - `and esp, 0FFFFFFF0h` **2 处**：0x479A86（`sub_479A80`）与 0x4B0366（`sub_4B0360`）；`mov esp, ebx` 各 2 处
    （0x479E30 等）与 `mov ebp, [ebx+4]`（0x479A8D）。
  - 这两个是 **`Attributes: fuzzy-sp`** 函数（全 AGE 仅 2 个）：`sub_479A80`(0x479A80..0x479E33) 与
    `sub_4B0360`(0x4B0360..)；`.c` 明说 `bad sp value at call has been detected, the output may be wrong!`、
    `could not find valid save-restore pair for ebp/edi/esi`；函数体里把 **incoming ebp**（`v25[0]=a2`，a2@<ebp>）
    与 **retaddr**（`v25[1]=retaddr`）存到局部数组。**这是显式栈指针 + 读返回地址槽的实例**，超出"常规 MSVC 帧"，
    需在 §1.3 机械识别 / 单独评估（不是 setjmp，但形态接近 context save）。
- `mov esp, [mem]` / `pop esp` / `push esp` / `xchg esp`：0 处。

### C4. 栈上取地址 [已核]
- `lea reg, [ebp±…]` **7073 处**；其中 `lea reg, [ebp+arg_*]` **833 处**（取参数地址）。
- `lea reg, [esp+…]` 210 处全是 `lea esp,[esp+0]`（NOP），**不是取址**。
- 实例：0x4017A6 `lea ecx,[ebp+Buffer]; push ecx` 传给 `sub_436A80`（`&local` 传出到另一函数）；
  0x4BFD66 `lea eax,[ebp+ArgList]` 传出给 `_vsprintf_s`。
- 还有 `offset` 取函数地址 599 处（`mov` 553 + `push` 46）；`mov [obj+off], offset ??_7…` 670 处（vptr 写入）。
- ⇒ 取址局部/参数/`this` 的物化是**高频现实**（数千处），方案 §1.3 的 arena 物化必须覆盖 `&arg` 与
  `&local` 传到 shim/其它 guest 函数的情况；[已核] 存在 `&arg` 传入 guest 被调方（0x4BFD66）与 shim 被调方
  （0x4BFD6B 传 ArgList 给 `_vsprintf_s`——guest CRT 函数）。

### C5. 帧形态 / EH 序言 [已核]
- bp-based（含 `mov ebp,esp`）**2823** proc；不含 **990** proc（含 FPO、thunk、adjustor、fuzzy-sp）。
- FPO 例：`sub_401080`（0x401080，直接 `push esi; push edi; mov esi,ecx; …`，无 ebp 帧；this 在 ecx）。
- EH 序言：`push offset SEH_<fn>` 702 处；`mov eax,large fs:0` / `mov large fs:0,esp` 等 706/1587 处；
  序言形如 `push ebp; mov ebp,esp; push -1; push offset SEH_<fn>; mov eax,large fs:0; push eax; mov large fs:0,esp`
  （0x401100 起；0x40112C `mov large fs:0,eax`）。
- stack cookie：`call sub_4E73EB` **1145 处**（`__security_check_cookie` 等价），`xor reg,ebp` 1520 处，
  `dword_559A68` 954 处。**cookie 用 ebp/栈地址做 XOR** ⇒ 若丢弃 guest EBP，这些指令不能原样翻译（见 E）。

---

## D. shim / COM / 跨模块边界（§1.10、§3.1 第 5 项）

### D1. 导入表与调用形态 [已核]
- AGE：**310 个导入 / 18 个 DLL**：KERNEL32 145、USER32 62、GDI32 23、WINMM 20、d3dx9_43 19、ole32 9、MF 7、
  MFPlat 6、ADVAPI32 5、VERSION 3、OLEAUT32 3、d3d9 2、IMM32 1、dxva2 1、EVR 1、SHELL32 1、SHLWAPI 1、imagehlp 1。
- AGERC：**150 个导入 / 7 个 DLL**：KERNEL32 97、USER32 41、SHELL32 4、VERSION 3、ADVAPI32 3、WINMM 1、d3d9 1。
- 调用形态（三种并存）：
  1. **直接 IAT 槽** `call dword ptr [0x51xxxx]`（IDA 显示成 `call GlobalFree`）：AGE 1457 处。
     例：0x401278 `call GlobalFree` → `--bytes` 得 `FF 15 0C D1 51 00`，`.data:0051D10C GlobalFree dd ?`。
  2. **import thunk**：AGE 328 个 `j_*`（poly 286 + .text 42，6 字节 `jmp [IAT]`），`call j_*` 398 处；
     AGERC 376 个 `j_*`，`call j_*` 1210 处。
  3. **IAT 指针装进寄存器再 call**：`mov edi, GlobalFree; call edi`（0x4010CA/0x4010D5）；`call reg` 中来源为
     `mov reg,<ImportName>` 的 167 处。
- 结论：宿主要替换的 shim 面 = 上述 18/7 个 DLL 的导入（按 DLL 分组）；**两种调用形态都要被函数地址表覆盖**
  （IAT 槽本身是 guest 可写数据里的 32 位函数指针；`j_*` thunk 是 guest 代码但本体是 import 跳板）。

### D2. COM / DirectX [已核]
- 创建点：`CoCreateInstance` 13 处（例 0x40759B，`sub_407540`；`.data:0051D50C CoCreateInstance dd ?`）、
  `Direct3DCreate9`（`0x498D0F call j_Direct3DCreate9`）、`Direct3DCreate9Ex`（0x47C95F）、`D3DXCreate*`（j_ thunk）。
- 调用形态：`mov eax,[obj]; mov ecx,[eax+off]; call ecx` / `mov edx,[esi]; mov eax,[edx]; call eax`
  （例 0x4017B6–0x4017BE）；`jmp dword ptr [reg+off]` 6 处。
- 宿主必须让 guest **按内存读取 vtable 槽**（guest 确实 `mov edx,[esi]; mov eax,[edx]`）⇒ COM 对象的 vptr 指向的
  vtable（即便方法在 host DLL）必须在 4G 可寻址的 guest 内存里，槽里放 32 位 shim handle。这是 §1.10 的具体要求。
- COM 对象生命周期/Release 级联（`CoUninitialize` 4、`CoFreeUnusedLibraries` 2、`CoTaskMemAlloc/Free` 5/3）也在导入里。

### D3. 回调路径 / ABI [已核]
- **WndProc**：`0x4BA973 mov [ebp+var_37C.lpfnWndProc], offset sub_4B92F0`（在 `_WinMain@16` 0x4BA890 内），
  随后 `0x4BA9FB lea ecx,[ebp+var_37C]; 0x4BAA02 call j_RegisterClassExA`。WndProc 是 guest 函数，OS 以
  stdcall 4 参回调（hwnd,msg,wparam,lparam）。
- **Enum 回调**：`0x45F75A push offset Proc ; lpProc` → `0x45F767 call EnumFontFamiliesExA`；
  `Proc` = 0x45EAC0，`.c`：`int __stdcall Proc(const LOGFONTA*, const TEXTMETRICA*, DWORD, int*)`（stdcall 4 参）。
- **winmm 定时回调**：`0x4CFB5E push edx ; fptc` → `0x4CFB61 call timeSetEvent`；`fptc` = 0x4D5E40，
  `.c`：`void __stdcall fptc(UINT,UINT,char*,DWORD_PTR,DWORD_PTR)`（stdcall 5 参）；
  注意这里 `fptc` 是**形参**（`[ebp+fptc]`）传来的。
- **RT/new handler**：`0x4122CE call _set_se_translator(sub_4539B0)`（`void(__cdecl*)(uint,_EXCEPTION_POINTERS*)`）、
  `0x4122D8 call _set_new_handler(sub_453A00)`（`int(__cdecl*)(uint)`）——均由 guest CRT 调用回调。
- **EH destructor iterator**：`0x40EAA8 call ??_M@YGXPAXIHP6EX0@Z@Z`，参数含 `push offset sub_40B3F0 ; void(__thiscall*)(void*)`
  ⇒ guest 把 thiscall 函数指针交给 EH 运行时（`__eh_vector_destructor_iterator`）。
- **`_atexit`**：11 处 `push offset …; call _atexit`，见 A4(c)；返回地址/回调是 guest 函数（含非 proc 的 `loc_51C310` 等）。
- **线程**：`CreateThread` 5 处（如 0x40261A、0x4B5FE4）、`SetTimer` 5 处；`_beginthreadex` 无。
  （单线程/线程事实不在本报告范围，仅列导入。）
- 结论：guest 结构里的 32 位函数指针/回调形态明确（`offset sub_*` 写入 vtable/全局/栈结构，或经参数传入），
  ABI 多样：stdcall（WndProc/Enum/winmm）、thiscall（析构迭代器）、cdecl（seh translator/new handler）。
  宿主回调 guest 必须按这些 ABI 发调用；栈清理（stdcall 的 callee-pop）由 host 生成函数承担。

### D4. AGE ↔ AGERC 跨模块 [已核]
- AGE **静态导入里没有 AGERC.DLL**（导入表 18 个 DLL 中无 AGERC）。
- 动态绑定（`sub_48E730`，0x48E730）：
  - `0x48E744 push offset tstrFilename ; "AGERC.DLL"; call LoadLibraryA` → `mov [esi+4],eax`；
  - `0x48E79C mov edi,GetProcAddress` → 逐条 `GetProcAddress(hModule, "_GetInstance@0")` / `"_ShowDialog@12"` /
    `"_OperateMenu@16"` → `mov [esi+8]/[esi+0Ch]/[esi+10h], eax`（**guest 对象字段里的 32 位跨模块函数指针**）；
  - 失败路径弹 `"AGERC.DLLのアドレス設定に失敗しました"`；另 `sub_48E640`(0x48E640) 用 GetFileVersionInfo 检查版本
    （`"AGERC.DLLのバージョンが異なります"`）。
- AGERC 导出表 21 个：`_FindClash@20, _GetEv@20, _GetInstance@0, _GetLand@20, _InitRect@20, _OperateMenu@16,
  _SetChParams@20, _SetMapEvPN/PX/PY@20, _SetMapLandIdx/PN/PX/PY@20, _SetMapParams@20, _SetMapWallCr/PN/PX/PY@20,
  _SetNameLenMax@20, _ShowDialog@12`。
  其中导出地址很多是 **5 字节 `E9` thunk**：`0x100320DC E9 EF 2F 00 00` → `0x100350D0`（`_SetMapWallCr@20_0`）；
  `0x100320E1 E9 1A 2E 00 00` → `0x10034F00`（`_SetMapWallPX@20_0`）。
  真正实现是 `_…@20_0` 这些 proc（0x10034CA0..0x100367D0 区，221 procs 里的一批）。
- 堆/全局：两模块都导入 `HeapAlloc/HeapCreate/HeapFree/GetProcessHeap/GlobalAlloc/VirtualAlloc`（AGE 有 VirtualAlloc，
  AGERC 无）⇒ guest 堆走 Win32 heap API（宿主 shim 落 4G arena 的入口）。
  共享全局：跨模块只通过**参数/返回的 guest 指针**（如 `_GetInstance@0` 返回对象指针、`_SetMap*` 接收 5 个参数）；
  未找到 AGERC 直接访问 AGE 全局的静态引用（各模块有自己的 `.data`）。是否共享同一 heap 实例 [待核]。
- 两模块都导入 `EncodePointer/DecodePointer`、`SetUnhandledExceptionFilter`、`RtlUnwind`、`RaiseException`；
  AGERC 还有 `_except_handler`(2)、`__CxxLongjmpUnwind`、`_seh_longjmp_unwind4`、`longjmp`(4)、`setjmp`(0)。

---

## E. 4G / handle 与栈物化可行性（§1.1、§1.3、§3.1 第 3 项）

### E1. 32 位地址与指针混用 [已核]
- 目标都是 PE32 (80386)、Imagebase 0x400000 / 0x10000000；指令与操作数最大 32 位，**没有 64 位指针**。
  所有 guest 指针/函数指针都是 32 位值；vtable 槽、IAT 槽、对象字段、`offset` 字面量都是 32 位。
- 但"低 32 位 = handle"的可行性依赖：**所有 guest 可见对象（含宿主 shim 对象及其 vtable 内存、IAT 槽指向的 thunk/
  shim）都必须在同一块 4G 对齐 arena 内**。证据：guest 把 vptr 当普通 32 位指针存/读（`mov [obj],offset ??_7…`；
  `mov edx,[esi]; mov eax,[edx]`），也会把 `&local`/`&arg` 传进 guest 和 shim（C4）。若宿主 COM vtable 留在 arena 外，
  这些读取会越界/不能按 handle 访问。⇒ §1.10 的"guest 对象/函数指针 32 位 handle"必须包含**vtable 内存物化**。
- 指针值不参与整数散列/编码？**发现了**：`EncodePointer/DecodePointer` 对 GetProcAddress 得到的函数指针做不透明变换
  （0x508134/0x5081E9 等；AGERC 也导入）；若宿主 shim 把 handle 当普通 32 位值做 encode（identity 或 cookie 映射），
  解码后需回到同一 handle。另 `dword_559A68` 栈 cookie 用 **ebp 数值** 做 XOR（见 E2）。
  没有发现对**普通数据指针**做位截断/移位运算（除上述 cookie/encoded-function-pointer）[已核，抽样]。
- 栈帧物化：`&local`/`&arg` 7073/833 处；`alloca` 39 处；明确"取 host 地址低 32 位"需要进入 lifted 代码前把宿主栈
  也放进 arena（方案 §1.3 已述）。可行，但需注意 **fuzzy-sp 的 2 个函数**与 **EH funclet 的 `[esp-4+arg]` 帧访问**
  （它们按 esp/ebp 偏移读父帧，宿主编译器重排局部变量后这些偏移会失效，必须按 guest 帧布局物化/映射）。

### E2. 栈 cookie 用 EBP 数值（重要风险点）[已核]
- 模式：`mov eax, ds:dword_559A68; xor eax, ebp; mov [ebp-4], eax`（序言）与
  `mov ecx,[ebp-4]; xor ecx,ebp; call sub_4E73EB`（尾）。
  计数：`dword_559A68` 954 处、`xor reg,ebp` 1520 处、`call sub_4E73EB` 1145 处。
- 这是 GS cookie **用栈帧地址（ebp）参与运算**；若新方案丢弃 guest EBP（方案 §1.3 明确说"不存在 guest ESP/EBP 状态"），
  这些指令**不能原样翻译**；但它的值只在函数内自洽比较，**没有作为语义值传出**（[已核] 抽样：`[ebp-4]` 仅在本函数内
  写/读；`sub_4E73EB` 是 `__security_check_cookie` 等价）。⇒ 可机械识别后丢弃/cookie 用任意稳定值替换。
- 注意 `sub_479A80`/`sub_4B0360` 的 cookie/上下文更不标准（`v25` 与 `&v25 ^ cookie`），需单独看（[待核]）。

### E3. 栈扫描 / 展开 / 读返回地址 [已核]
- **guest 有效代码没有直接读返回地址**：`[ebp+4]` 0 处；`[esp]` 只在 `fstp/fnstcw` 与 0x51C2B3 的 atexit 参数槽
  （非返回地址读取）。
- 栈遍历/展开集中在 **EH 运行时**（方案 §1.6 已声明由宿主承担）：
  - SEH 链：`large fs:0` 写 1587 / 读 706；`push offset SEH_*` 702；SEH handler chunk 读 `[esp-4+arg_4]`（465 处）；
  - `___CxxFrameHandler3`（collapsed 0x4E7094，0x36 B；`.lst` 里 `jmp ___CxxFrameHandler3` **466 处**，如 0x513449）、
    `_UnwindNestedFrames`(0x4E7040 collapsed)、`__CreateFrameInfo`(0x4E72E6 collapsed)；
  - `RtlUnwind` 4 处、`RaiseException` 1 处、`SetUnhandledExceptionFilter` 4 处、`_set_se_translator` 1 处；
  - `_JumpToContinuation`（0x4E7007，collapsed 0x2D B；其后 0x4E7034 露出 tail）。
- **普通 guest 的返回地址值**：仅 fuzzy-sp 2 函数读 `[ebx+4]` 并存入 `v25[1]`（C3/C5）。若该值参与异常/续接，
  宿主帧无法提供；若只是保存，可在翻译时映射/丢弃。**建议单独审这 2 个函数** [待核]。
- `_ReturnAddress`/`_AddressOfReturnAddress` 内建：`[ebp+4]`=0、`[esp]` 仅在浮点/atexit 处，未发现该模式 [已核 抽样]。
- 结论：**"host ABI 栈帧维护信息不会被 guest 有效访问"** 在普通代码成立；漏点只在 EH runtime（由宿主替代）与
  fuzzy-sp 2 函数，需列入机械识别而非静默忽略。

### E4. handle / 低 32 位地址运算 [已核]
- 指针算术/取址都是 32 位（`lea`、`add`/`sub`）；未发现把 host 指针写进 guest 内存的形态（guest 根本看不到 host 指针）。
- 需要精确低 32 位 handle 的形态：`mov [obj], offset ??_7…`（vptr）、`call [IAT]`（IAT 槽值）、
  vtable 槽（`mov eax,[edx]`）、`offset loc_/sub_` 回调、`&local` 传出、`GetProcAddress` 返回值、
  `EncodePointer/DecodePointer`（把 handle 编码后存全局再解码调用）。
- 若 shim 返回的 handle 不在 arena，或 vtable 内存不在 arena，会出现"有效对象存在但不在 4G 里"的冲突；
  这是**实现前提**而非已发现反例 [待核 runtime]。

---

## 方案需要细化 / 明确的地方（期望不改策略）

1. **"函数"的定义**：不能等同 `proc near`。需显式定义入口集合 = proc starts ∪ address-taken 目标
   （`offset`/vtable/数据表/`push offset`）∪ EH funclet/chunk（含共享）∪ shim 下发的 handle；
   并明确"非 proc 入口"（adjustor thunk、`_atexit` 回调、runtime helper、`jmp` thunk）如何被翻译/登记。
   （A1–A4、B3）
2. **中段进入的措辞**：方案 §1.5 "唯一规范化中段进入是 C++ EH landing pad/funclet"应改为
   "**不在函数入口集合里的中段进入只有 EH 路径**"；并补：
   - 非 proc 入口（adjustor 标签 `loc_4D6E70/80` 被 vtable 指向、`loc_487BF0` 被数据表指向）；
   - catch funclet 通过 `mov eax, offset loc_X; retn` 返回 **continuation 中段地址**（36 处），这是 EH 的一部分；
   - EH handler `SEH_*`、`__catch$`、cleanup chunk 由 OS/runtime 进入，地址来自 `.data` EH 表/栈注册。
   （A4）
3. **函数地址表要含两类来源**：guest 代码/数据 EA → native，**以及 shim-issued 运行时 handle**
   （GetProcAddress、COM vtable、DLL 导出、Encode/DecodePointer）。方案 §1.5 的"查不到就 abort"若只查静态 EA 表，
   会在 B2 的 1–4 上误 abort。建议把"运行时 handle 表"写进 §1.5/§1.10。
4. **共享 EH chunk 的翻译**：97 个多 parent（最多 17）chunk 用父帧 `ebp` 偏移；per-function 降低时需克隆/带帧参数，
   不能把 chunk 当单一 host 函数；`__unwind` funclet 与其 parent 的帧映射要明确。（A2）
5. **shim/COM vtable 内存必须 guest 可寻址**：guest 直接对 vtable 槽做 32 位读；host COM 对象的 vtable 也要在 arena
   （或等价物化），否则 handle 读失败。（D2/E1）
6. **GS cookie / ebp**：1145 处 `__security_check_cookie` 模式用 ebp 数值；明确"识别后丢弃/替换"，纳入 §1.3 机械识别。
   EU 非标准 `fuzzy-sp` 2 函数、`__userpurge` 参数（ebp/edi/esi）需单独评估。（C5/E2/C3）
7. **va_list 形态**：MSVC x86 `va_list` = 指向首个变参的 32 位指针（`lea eax,[ebp+ArgList]`），需在 arena 物化连续变参区。
   （C2）
8. **alloca 22 个 proc / 39 点**（含 54 KB 帧 `sub_401100`）：明确动态栈/探测的处理边界（方案 §3.2 已提，仍需清点）。
9. **数据表假阳性**：`disasm-fn summary` 的 7743 "函数指针表项"含字符串误判与 EH/RTTI；清点应排除
   `scan09` 类（`off_520DD8` 等）并用 EA 锚定真实 vtable/表。（B3/§0）
10. **`.c` 的 ABI 仅为推断**：`__usercall/__userpurge` 122/42、`__thiscall __cdecl` 垫片；调用约定应以 `.lst` 的
    `ret imm`/`ret` + `ecx` this 传递为准，`.c` 只作旁证。（C1）

---

## 硬反证候选 / 可能推翻策略的地方

本轮**没有发现"必须推翻策略"的硬反证**；以下是把方案按字面执行时会撞上的**硬边界**，需显式处理：

1. **若"guest 函数入口 = `proc near`"**（或"由 `proc` 切分函数"）——
   则 vtable 里的 `loc_4D6E80/loc_4D6E70`（在 `sub_4D6E60` 的 proc 内）、`off_5284D8→loc_487BF0`（proc 外）、
   `_atexit` 回调 `loc_51C310/51C340/51C370`（proc 外）会被当成"中段进入"而 abort，或漏掉 1683 个 collapsed 函数。
   ⇒ 入口集合必须按 A 的定义重建；这是**策略的输入变了**，不是措辞问题。
2. **若"未知调用目标只来自 guest `offset` 取值"**——
   则 B2 的 GetProcAddress/EncodePointer/COM vtable/跨模块导出四处是直接反例（运行期才产生地址/在 host 侧）。
   方案 §1.10 已有 shim handle 的口径；只要把它并进 §1.5 的"函数地址来源"，就不是反证；否则是实现时必然失败的假设。
3. **若"函数体可由 `.lst` 指令直接翻译"**——
   则 1683 个 collapsed FUNCTION（含 `___CxxFrameHandler3`、`_JumpToContinuation`、`std::vector` 等）没有指令行；
   需要么约定从 PE 字节重新反汇编/重新取指，要么把这些库函数归到 handle-aware 等价运行时。这是**管线输入范围**
   的硬边界（不是策略不可行）。
4. **"host ABI 栈帧维护信息不会被 guest 有效访问"** 在 EH 路径不成立（这是方案已接受的：EH 由宿主承担）；
   但 `fuzzy-sp` 2 函数读 retaddr、SEH `fs:0` 链、`[esp-4+arg]` 465 处是实际存在的栈帧耦合点，
   保证它们只在 EH/机制内且被宿主替代，需要**逐点识别**而非"普通代码不会碰"。

---

## 原型候选函数（系统库 / 业务各类型）

| EA | 名称 | 为什么有代表性 | 需要覆盖的形态 |
|---|---|---|---|
| 0x4BFD50 | `sub_4BFD50` | **变参 + GS cookie + 栈缓冲**（`char *Format, ...`） | `lea [ebp+ArgList]` 传给 `_vsprintf_s`；`dword_559A68` cookie；`add esp,10h` |
| 0x4BFDA0 | `sub_4BFDA0` | 同类变参，且调用 `OutputDebugStringA`（host shim） | 变参 + 导入槽 call reg（`mov esi, OutputDebugStringA`） |
| 0x401100 | `sub_401100` | **alloca + 54KB 帧 + EH/共享 chunk** | `__alloca_probe`(0x401116)、`var_D45C`、`push offset SEH_401100`、chunk 0x513410+、`fs:0` |
| 0x412290 | `sub_412290` | **大业务函数 + 多个 catch/cleanup funclet + 共享 chunk + catch 续接中段跳转** | `try/catch(Command_*_Exception)`、chunk 0x413551/0x4137D6、`jmp loc_4123F0`、`sub_479A50` 类 this 调整 |
| 0x403240 | `sub_403240` | **stdcall this-adjustor thunk**（vtable 目标） | `sub [esp+arg_0],18h; jmp sub_402990`；`.data ??_7CAsyncOutputPin@@6B@` 指向 |
| 0x4D6E60 | `sub_4D6E60`（含 loc_4D6E70/80） | **thiscall adjustor proc + proc 内嵌 stdcall adjustor + vtable 指向中段** | `sub ecx,8; jmp loc_4D6E90`；vtable 0x52F7D4/8 指向 loc_4D6E80/70 |
| 0x479A80 | `sub_479A80` | **fuzzy-sp**、`and esp,-16`、读 `[ebx+4]`（retaddr）、`&savedregs` | 显式 esp/ebp、`__userpurge` 参数、cookie、SSE 对齐 |
| 0x5080CC | `sub_5080CC` | **GetProcAddress + EncodePointer/DecodePointer + call reg**（host API 动态绑定） | 0x508134/0x5081E9 等；全局 `dword_55F138..148` |
| 0x48E730 | `sub_48E730` | **跨模块 LoadLibraryA("AGERC.DLL") + GetProcAddress 3 导出存对象字段** | 0x48E744/0x48E7A8/…；对象字段函数指针；失败路径 MessageBox |
| 0x407540 | `sub_407540` | **CoCreateInstance + COM vtable 调用** | 0x40759B；`mov edx,[obj]; call [edx]` 形态 |
| 0x4BA890 | `_WinMain@16` | **WndProc 注册 + 消息循环 + 多导入** | 0x4BA973 `mov [WNDCLASSEX.lpfnWndProc], offset sub_4B92F0`；0x4BAA02 `j_RegisterClassExA` |
| 0x401080 | `sub_401080` | **FPO（无 ebp）this 调用** | `push esi/edi; mov esi,ecx; …`；`mov [esi], offset off_51D6B8` |
| 0x10034F00 | `_SetMapWallPX@20_0`（AGERC） | **AGERC 真实实现 proc** | 导出 thunk 0x100320E1→真实实现；stdcall 20 字节参数；跨模块调用 |
| 0x10034CA0 | `_DllMain@12_0`（AGERC） | AGERC 模块入口 | CRT/EH；`_except_handler`/`longjmp` 相关 |

---

## 待核（缺证据 / 需运行期或更全数据流）

- **sret（结构体返回）** 全量枚举：`.c` 无 `return_ptr`，未建立机械判据；建议在 §3.1 第 2/3 项补。
- **PMF（成员函数指针）表**：未发现明确 PMF {ptr, adj} 数据形态；adjustor thunk 已覆盖 this 偏移的实现侧。是否还有
  编译器生成的 PMF 表，待核。
- **ICF/COMDAT 同体不同址**：无 `.lst` 标记；未做规范化 body 比对。
- **动态写 vtable 表项**：只观察到写对象 vptr/字段，没有写表项；`.data` 可写，需运行期确认。
- **`call reg` / `call [mem]` 的完整数据流**：`scan11` 是 12 条线性回看、可能跨基本块；"来源分类"是抽样下界。
  特别是 `call-return` 36 处中部分样本（如 0x43C3B3 `sub_4034C0`、0x4BA788 `sub_408050`）需人工核实是否真为
  返回函数指针。
- **AGERC**：是否与 AGE 共享同一 heap 实例、是否访问 AGE 全局；`__CxxLongjmpUnwind/_seh_longjmp_unwind4` 的调用上下文；
  单线程/多线程（另单）。
- **`sub_479A80` / `sub_4B0360`** 的精确语义（为何保存 retaddr/ebp、是否参与异常/上下文恢复）——`.c` 自报
  "bad sp value / could not find valid save-restore pair"，需读汇编级数据流。
- **4G arena 的基址对齐/宿主栈放置/vtable 物化**：纯静态无法验证，需要 §3.1 第 3 项的运行期原型。
- **EH 元数据全量清点**（FuncInfo/TryBlockMap/HandlerType 等）不在本报告范围（另单），本报告只取与边界相关的读数。
- 未做「call 目标为 `[IAT]` 且 IAT 槽被 guest 自己改写」的逐一核对（IAT 槽在 `.data` 可写，理论上可被写；未发现写 IAT 的代码）。

---

### 附：本报告用到的关键命令（可复现）
```powershell
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan01.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan03.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan05.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan06.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan07.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan09.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan10.mjs
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/scan11.mjs
node tools/disasm.mjs --at --ea 0x401100 --lines 30 --bytes 32
node tools/disasm.mjs --at --ea 0x520DD8 --bytes 32
node tools/disasm.mjs --cases --ea 0x418BC7
```
