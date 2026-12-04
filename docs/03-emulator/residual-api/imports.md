# PE 导入（IAT）残留接口普查

> 只读分析（不改产品 / 测试 / 文档 / 需求；不构建、不跑游戏 / CTest）。
> 日期：**2026-12-03** · 平台：macOS arm64 · HEAD：`07f1f9a`（`07f1f9ad76983b86b6ca08100b43a5eb34e98014`）
> 口径来自 `docs/03-emulator/residual-api/context.md`（四种形态）；轴 = **A. PE 导入（IAT）**（COM 轴另见父级）。

## 0. 裁决

> ★ **2026-12-03 用户更正（分类回填）**：`CreateProcessA` 是**显式放弃**的（**自替换 / 重启启动路径**；
> `SCOPE.md:29`、`kernel32_process.cpp:1108`、`REQ-01M6K68YRBG3GB9ETF2P478VS1` 的 `done_reason`）。
> ★ **2026-12-04 口径收窄**：dump 的 entry 已是 `0x4EDBDE`（真 OEP）；packed 原件 entry `0x401000` 的
> 壳在 dump 里已被解包代码覆盖（`0x401000` 现为 memcmp，19 个正常调用方）；`IsDebuggerPresent` /
> `CreateProcessA` 都不在壳里（前者在引擎 `sub_415640` + CRT，后者在 WinMain 的自替换路径）。
> ⇒ 不再写“壳自身解压”；壳只在 `dist/install/AGE.EXE`（packed 原件）。
> 本文 §0/§3 把它列成 "P0 残留缺口" 是**分类错误**：它是 SCOPE 显式 hard trap。
> 同一结论适用于全部 7 条 unimplemented：`CreateProcessA` / 线程队列 3 条 / `ExitThread` /
> `FreeLibraryAndExitThread` / `Direct3DCreate9Ex` —— **导入轴没有"意外漏实现"**。
> 本文件的 `unimplemented` 清单只能读作"SCOPE trap 的调用面"，⛔ 不是待办。

**规模**（真源 = `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` 的导入表，本轮独立解析）：

- **310 个导入**，18 个模块组；IAT 重建区 `[0x51D000, 0x51D51C)`（310 槽 + 17 个空隙 dword = 327 dword）——与 `docs/03-emulator/call-sites-iat.md` §1 的 310 槽一致【已核】。
- 静态调用面（`.text` + `poly` 全扫，两层口径见 §1.3）：
  - **主扫**（`.lst` 的反汇编行）：call 站点 **2,181** = 直呼 1,457 + 经 `j_` 跳板 398 + `call reg`（来源可证）323，另 `jmp <IAT 符号>` 3；`mov reg, <IAT 符号>` **137**。
  - **补扫**（逐字节扫全段，只留 `.lst` **没有**反汇编出来的 EA）：call **326** / mov **65** —— 这些字节在 `COLLAPSED FUNCTION` 与 IDA 未解码的空洞里（抽样核对过是真指令，见 §1.3）。
  - ⇒ **上界：call 2,507 / mov 202**。**写槽 / 取地址 = 0**：把 `.text` + `poly` 里 310 个槽 EA 的**全部 2,316 次出现**按前导字节分类，只有 `FF 15`（call）1,783 / `FF 25`（jmp，含 328 个跳板）331 / `8B 3D`·`8B 35`·`8B 1D`·`A1`（mov 装载）202 —— **没有** `89`/`C7`/`A3`/`68`/`8D` 这类写或取地址形态【已核】。
- 补扫与 `call-sites-iat.md` §1 的"202 处 `mov reg,[槽]` 读"**正好对上**：137（主扫）+ 65（补扫）= **202**。那条 202 应是全字节口径，而 §1 的 `call 1,450 / mov 135 / jmp 3` 是 `.lst` 行口径——两者不矛盾，是两层【已核】。
- 290 个导入至少有一个引用（主扫或补扫）；20 个零引用。

**现状分布**（判据 = C++ 注册来源；`add⇒implemented` / `addStub⇒stub` / `addUnimplemented⇒unimplemented` / 无登记⇒bind-only）：

| 形态 | 条数 | 有引用（主扫或补扫） | call（主扫+补扫） | mov（主扫+补扫） |
|---|---:|---:|---:|---:|
| implemented（`add`，`fn != nullptr`） | **260** | 238 | 2,396 | 195 |
| stub（`addStub`，有 fn + reason） | **43** | 43（全部） | 101 | 5 |
| unimplemented（`addUnimplemented`，命中即 loud trap） | **7** | **7（全部）** | 8 | 2 |
| **bind-only（裸缺口，`declared=false`）** | **0** | 0 | 0 | 0 |
| 合计 | 310 | 290 | **2,507** | **202** |

**三条结论**：

1. **bind-only = 0【已核】**。310 个导入逐条都能在 `src/shims/*.cpp` 找到 `add` / `addStub` / `addUnimplemented` 登记（大小写 + `.dll` 归一化后匹配，`ShimRegistry` 的 `normalizeModule` / `equalsIgnoreCase`：`src/runtime/shims.cpp:158-164,292-299`）⇒ `bind()` 不会现场补 `declared=false` 的裸条目（`src/runtime/shims.cpp:440-453`）。派生缺口文件只剩 3 条（`src/shims/register_import_gaps.cpp:17-19`），且这 3 条本身也已登记 ⇒ 缺口面没有"漏登记"。
2. **52 条是"显式缺口"**：43 stub + 9 unimplemented，**全部有静态引用**。与仓库自己的只读报告逐条一致：`node tools/lift.mjs --report` ⇒ `导入 310 = 实现 258 + 显式 gap 52（noop 43 · trap 9）+ 裸缺口 0`【已核】；也与生成物 `data/lift/overrides.json`（47 条 `noop` + 11 条 `trap`，其中 6 条是非 IAT 条目）一致。
3. **9 条 trap 全部有站点**：6 条在主扫（直呼 / 跳板 / `call reg`），3 条定时器队列只在**补扫**里（`CreateTimerQueue` 1 call、`CreateTimerQueueTimer` 1 call、`DeleteTimerQueueTimer` 2 mov 装载）——即它们不是死导入，只是所在函数没被 IDA 反汇编出来。**43 条 stub 全部被调用**——"不 trap 但不真做"的面一直在被走。

**高危清单（P0 = 现在会 loud trap；按 call 站点数，主扫 + 补扫）**：

| # | 形态 | `module!name` | IAT EA | call 主扫 | call 补扫 | 站点 EA（主扫） | 证据 | 理由 |
|---:|---|---|---|---:|---:|---|---|---|
| 1 | unimplemented（trap） | `KERNEL32.dll!CreateProcessA` | `0x0051D1C8` | **3** | 0 | `0x47824D` `0x4BADF4` `0x4BAFA8` | `shims/kernel32_process.cpp:1108` | 自替换 / 重启路径；不属 M1 |
| 2 | unimplemented（trap） | `KERNEL32.dll!ExitThread` | `0x0051D25C` | 1 | 0 | `0x4EA315` | `shims/kernel32_sync.cpp:1554` | 伪线程不执行 start routine |
| 3 | unimplemented（trap） | `KERNEL32.dll!FreeLibraryAndExitThread` | `0x0051D240` | 1 | 0 | `0x4EC824` | `shims/kernel32_sync.cpp:1556` | CRT 卸载并退出线程 |
| 4 | unimplemented（trap） | `KERNEL32.dll!CreateTimerQueue` | `0x0051D21C` | 0 | **1** | ——（补扫 `0x4EF4D7`） | `shims/kernel32_sync.cpp:1558` | 定时器队列 = 服务线程；M1 不做 |
| 5 | unimplemented（trap） | `KERNEL32.dll!CreateTimerQueueTimer` | `0x0051D214` | 0 | **1** | ——（补扫 `0x4EF9ED`） | `shims/kernel32_sync.cpp:1560` | 同上 |
| 6 | unimplemented（trap） | `KERNEL32.dll!DeleteTimerQueueTimer` | `0x0051D218` | 0 | 0（2 mov 装载） | ——（补扫 `0x4EF669` / `0x4EF70B`） | `shims/kernel32_sync.cpp:1562` | 同上 |
| 7 | unimplemented（trap） | `d3d9.dll!Direct3DCreate9Ex` | `0x0051D490` | 1 | 0 | `0x47C95F` | `shims/register_import_gaps.cpp:17` | M3 D3D9 簇（SCOPE §1） |
| 8 | unimplemented（trap） | `d3dx9_43.dll!D3DXComputeNormals` | `0x0051D4B4` | 1 | 0 | `0x47A353` | `shims/register_import_gaps.cpp:18` | M3 D3DX 簇（SCOPE §1） |
| 9 | unimplemented（trap） | `d3dx9_43.dll!D3DXFrameFind` | `0x0051D4AC` | 1 | 0 | `0x479988` | `shims/register_import_gaps.cpp:19` | M3 D3DX 簇（SCOPE §1） |
| 10 | stub（+条件 trap） | `IMM32.dll!ImmAssociateContext` | `0x0051D080` | 1 | 0 | `0x4BB0C4` | `shims/shell32.cpp:167`（trap 在 `:150`） | hIMC==0 返 NULL；hIMC!=0 **硬 trap** |

**P1（stub 且调用多，返回"合理假值"、不 trap 但语义是偏差）**：`mciSendCommandA`(8)、`PropVariantClear`(8)、`RegQueryValueExA`(6)、`mciGetErrorStringA`(6)、`oleaut32!#7`=SysStringLen(5)、`joyGetPosEx`(5)。完整排序见 §3。

> ⚠ "站点数"是**静态引用数**（复现见 §1），不是运行期到达次数；补扫命中的字节虽然抽样核对是真指令，但仍可能落在**死代码**里 ⇒ 优先级只按"被 call 的次数"排，不按"跑起来一定会撞"排。

## 1. 方法 + 复现命令

**语料与 sha**（2026-12-03 实测）：

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
shasum -a 256 corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
# 1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134  ← 与 apps/emulator-lift/aot/intrinsics.txt 的 pe-sha256 逐字相同
shasum -a 256 corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# 7a7ba237ac22a9eb8469cace945530cdbe6a8230038a284e83118505e4b48a50
```

`git rev-parse HEAD` ⇒ `07f1f9ad76983b86b6ca08100b43a5eb34e98014`。

### 1.1 枚举导入（读 PE 导入表，不靠 IDA）

我实际跑的脚本（去掉调试打印，逻辑未改）——输出 `idx / module / name / IAT EA / 序号`：

```python
import struct
p='corpus/assets/age/AGE.EXE__dumped.sectfix.EXE'
d=open(p,'rb').read()
e=struct.unpack_from('<I',d,0x3c)[0]; coff=e+4
nsec=struct.unpack_from('<H',d,coff+2)[0]; opt=coff+20
irva=struct.unpack_from('<I',d,opt+104)[0]                      # PE32 import directory RVA
so=opt+struct.unpack_from('<H',d,coff+16)[0]
secs=[]
for i in range(nsec):
    o=so+i*40; name=d[o:o+8].rstrip(b'\0').decode(errors='replace')
    vs,va,rs,ra=struct.unpack_from('<IIII',d,o+8); secs.append((name,va,vs,ra,rs))
def r2o(r):
    for n,va,vs,ra,rs in secs:
        if va<=r<va+max(vs,rs): return ra+(r-va)
def cstr(o):
    en=d.index(b'\0',o); return d[o:en].decode('latin-1')
IB=0x400000
base=r2o(irva); idx=0; mi=0
while True:
    oft,ts,fc,nr,ft=struct.unpack_from('<IIIII',d,base+mi*20)
    if nr==0: break
    mod=cstr(r2o(nr)); to=r2o(oft or ft); j=0
    while True:
        t=struct.unpack_from('<I',d,to+j*4)[0]
        if t==0: break
        nm='#%d'%(t&0xffff) if t&0x80000000 else cstr(r2o(t)+2)
        print('%d\t%s\t%s\t0x%08X'%(idx,mod,nm,IB+ft+j*4))   # IAT 槽 EA = ImageBase + FirstThunk + 4*j
        idx+=1; j+=1
    mi+=1
```

⇒ 310 行；IAT 槽 EA 全在 `[0x51D000, 0x51D51C)`。`OLEAUT32.dll` 的 3 条是**按序号**导入（`#7/#8/#9`），host 侧必须也按 `#N` 登记才能被 `bind()` 找到（`src/runtime/shims.cpp:438`）。
`.lst` 里 IDA 把这 3 个序号解析成 `SysStringLen` / `VariantInit` / `VariantClear`（见 §2 表内括号）。

### 1.2 映射 host 登记

```bash
# add / addStub / addUnimplemented 的成员调用（接收者 shims|s|reg）——386 行
grep -rnE '(shims|s|reg)\.(add|addStub|addUnimplemented)\(' apps/emulator-lift/src --include=*.cpp | wc -l
# 派生缺口（生成物，只有 3 条）
sed -n '16,20p' apps/emulator-lift/src/shims/register_import_gaps.cpp
# 归一化与查表口径（判据不是"注册时抄对名字"）
sed -n '158,164p;292,299p;437,453p' apps/emulator-lift/src/runtime/shims.cpp
```

匹配规则按 host 自己的口径：module 小写 + 去尾部 `.dll`；name 大小写不敏感（`normalizeModule` / `equalsIgnoreCase`）。因此 `WINMM.dll!timeGetTime` ↔ `add("winmm","timeGetTime",…)` 能对上。
本轮的解析器不限接收者，按 `<receiver>.(add|addStub|addUnimplemented)(` 全量扫出 **407 个候选**（`overrides_.add` / `table.add` 那种句柄表、`lift_gen_emit.cpp` 的 IR 发射器成员函数也算在内）；其中 **384 个带字面量 module+name**（其余 23 个是这些非 shim 的同名成员，或 host 内部的 `lift` 续延桩）。用括号平衡 + 字符串字面量解析后，310 个导入逐条命中；`add`/`addStub` 的第 5 参**没有一条是 `nullptr`/`0`**。
`overrides.json` 的 `kind` 由注册来源机械派生（`tools/lift.mjs:629-643` 的 `kindForOrigin`：`add→replace / addStub→noop / addUnimplemented→trap / gap→trap`）⇒ 本报告的 `implemented/stub/unimplemented` 与它是同一个判据。

### 1.3 调用面（`.lst` 主扫 + 逐字节补扫）

关键事实：`.lst` 里**没有** `[0x51D...]` 原始寻址串（`grep -cE '\.text:.*\b51D[0-9A-F]{3}' <lst>` ⇒ 0）——IDA 把 IAT 槽访问渲染成符号名：

```text
.text:00412408 mov     ebx, timeGetTime        ; mov reg, <IAT 符号> = 装载
.text:00412417 call    ebx ; timeGetTime       ; IDA 已证来源的 call reg
.text:004CFB61 call    timeSetEvent            ; call <IAT 符号> = 直呼
poly:005C3414 j_CreateProcessA                  ; 6 字节跳板：FF 25 <IAT 槽>
```

我实际跑的统计脚本（去调试打印）：

```python
import re, struct, collections
lst='corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst'
d=open('corpus/assets/age/AGE.EXE__dumped.sectfix.EXE','rb').read()
# 1) 段表 → EA→文件偏移（读跳板 / 补扫都要）
e=struct.unpack_from('<I',d,0x3c)[0]; coff=e+4; nsec=struct.unpack_from('<H',d,coff+2)[0]
opt=coff+20; so=opt+struct.unpack_from('<H',d,coff+16)[0]
secs=[]
for i in range(nsec):
    o=so+i*40; nm=d[o:o+8].rstrip(b'\0').decode(errors='replace')
    vs,va,rs,ra=struct.unpack_from('<IIII',d,o+8); secs.append((nm,va,vs,ra,rs))
def ea2off(ea):
    r=ea-0x400000
    for nm,va,vs,ra,rs in secs:
        if va<=r<va+max(vs,rs): return ra+(r-va)
# 2) IAT 槽 → (module,name)（用 1.1 的 TSV）
imports=[l.rstrip().split('\t') for l in open('/tmp/iat/imports.tsv')]
slot2imp={int(x[3],16):(x[1],x[2]) for x in imports}
# 3) 跳板：.text / poly 里 "COLLAPSED FUNCTION j_*"，读 6 字节 FF 25 imm32
thunks={}
for l in open(lst,encoding='utf-8',errors='replace'):
    m=re.match(r'^[.\w]+:([0-9A-F]{8}) ; \[(\d+) BYTES: COLLAPSED FUNCTION ([\w@?$.]+)\.', l)
    if not m: continue
    ea=int(m.group(1),16); b=d[ea2off(ea):][:int(m.group(2))]
    if len(b)==6 and b[0]==0xff and b[1]==0x25: thunks[m.group(3)]=struct.unpack_from('<I',b,2)[0]
# 4) 符号名（.data 的 IAT 定义行）→ import
sym2imp={}
for l in open(lst,encoding='utf-8',errors='replace'):
    m=re.match(r'^\.data:(0051D[0-9A-F]{3}) ([A-Za-z_#@?$][\w@?$.]*) dd \?', l)
    if m and int(m.group(1),16) in slot2imp: sym2imp[m.group(2)]=slot2imp[int(m.group(1),16)]
# 5) 主扫：按 .lst 的反汇编行计（direct / thunk / regcall / movload）
REG=r'(eax|ebx|ecx|edx|esi|edi|ebp|esp)'
C=collections.defaultdict(collections.Counter)
for l in open(lst,encoding='utf-8',errors='replace'):
    m=re.match(r'^(\.text|poly):([0-9A-F]{8}) ([a-z]\w*)(?:\s+(.*))?$', l)
    if not m: continue
    mn,rest=m.group(3),(m.group(4) or '')
    ops=rest.split(';')[0].strip(); com=rest.split(';',1)[1].strip() if ';' in rest else ''
    if mn in ('call','jmp'):
        if ops in sym2imp: C[sym2imp[ops]]['direct_'+mn]+=1
        elif ops in thunks: C[slot2imp[thunks[ops]]]['thunk_'+mn]+=1
        elif re.fullmatch(REG,ops) and com in sym2imp: C[sym2imp[com]]['regcall_'+mn]+=1
    if mn=='mov':
        mm=re.fullmatch(REG+r'\s*,\s*([A-Za-z_#@?$][\w@?$.]*)',ops)
        if mm and mm.group(2) in sym2imp: C[sym2imp[mm.group(2)]]['movload']+=1
# 6) 补扫：整个 .text + poly 逐字节找 FF15/FF25/A1/8B05.. 且目标落在 IAT；只留"该 EA 不是 .lst 指令行"的命中
listed=set()
for l in open(lst,encoding='utf-8',errors='replace'):
    m=re.match(r'^[.\w]+:([0-9A-F]{8}) [a-z]', l)
    if m: listed.add(int(m.group(1),16))
MOVMOD={0x05:'eax',0x0d:'ecx',0x15:'edx',0x1d:'ebx',0x2d:'ebp',0x35:'esi',0x3d:'edi'}
for nm,va,vs,ra,rs in secs:
    if nm not in ('.text','poly'): continue
    start=0x400000+va; b=d[ra:ra+max(vs,rs)]; i=0
    while i < len(b)-6:
        ea=start+i; kind=t=None; ln=0
        if b[i]==0xff and b[i+1] in (0x15,0x25):
            t=struct.unpack_from('<I',b,i+2)[0]; kind='call' if b[i+1]==0x15 else 'jmp'; ln=6
        elif b[i]==0xa1:
            t=struct.unpack_from('<I',b,i+1)[0]; kind='mov'; ln=5
        elif b[i]==0x8b and b[i+1] in MOVMOD:
            t=struct.unpack_from('<I',b,i+2)[0]; kind='mov'; ln=6
        if kind and t in slot2imp:
            if ea not in listed and kind!='jmp': C[slot2imp[t]]['scan_'+kind]+=1
            i+=ln
        else: i+=1
```

口径与对账：

- `direct` = `call/jmp <IAT 符号>`（IDA 把 `call dword ptr ds:<槽>` 渲染成符号名）。
- `thunk` = `call/jmp j_<name>`，`j_` 是 `poly` / `.text` 里的 6 字节 `jmp dword ptr [IAT 槽]`（**328 个，全部落在 IAT 区间**，逐条读字节验证）。
- `regcall` = `call reg` 且 IDA 在行尾注明了 IAT 符号来源（`; timeGetTime`）——即 `call-sites-iat.md` §2 的"能静态证来源"那一类。
- `movload` = `mov reg, <IAT 符号>` 装载点。
- **补扫（`scan_*`）**：整段 `.text`（0x401000 起 0x11B600 B）+ `poly` 逐字节找 `FF 15 imm32`（call `[槽]`）/ `A1 imm32`、`8B 05|0D|15|1D|2D|35|3D imm32`（mov reg, `[槽]`），目标落在 IAT 区间才收；**只统计"该 EA 不是 `.lst` 指令行"的命中**（`FF 25` 的命中就是 `j_` 跳板本身，单独排除）。⇒ 补扫 = IDA **没有反汇编出来**的那部分字节里的站点。
- **对账**：主扫 `direct_call` = 1,457；其中 7 条是 OLEAUT32 序号别名（IDA 写 `VariantInit` 等，不是 `#8`）；按 IDA 符号名去重后 = **1,450 call + 3 jmp**、`mov` = **137**（含 2 条序号别名）⇒ 与 `call-sites-iat.md` §1 的 `call 1,450 / mov 135 / jmp 3` **完全吻合**【已核】。
- **补扫与 §1 的另一组数**：`mov` 137 + 65 = **202**，正是 §1 末尾那句"代码里还有 202 处 `mov reg,[槽]` 读"；`call` 1,457 + 326 = 1,783（§1 的 1,450 是 `.lst` 行口径，不含补扫）。
- 补扫命中的**抽样核对**（人工看字节，都是真指令，前后是 normal 的 mov/test/call）：
  `0x4EF4D7` = `ff 15 1c d2 51 00`（`call [0x51D21C]` = `CreateTimerQueue`，前面 `85 c0 75 18`/后面 `a3 58 e4 55 00`）；
  `0x4EF9ED` = `ff 15 14 d2 51 00`（`CreateTimerQueueTimer`，前面 `8d 46 10 50`）；
  `0x4EF669` = `8b 3d 18 d2 51 00`（`mov edi,[DeleteTimerQueueTimer]`，随后 `ff 15 60 d1 51 00`）。
  ⚠ 补扫没有做指令边界分析（没有反汇编器），命中位置理论上可能落在**立即数 / 数据**里；但 202 这个数与 §1 的独立读数逐字相同，且抽样都成立 ⇒ 当作**上界**用，逐条核不现实。
- **写 / 取地址的独立核对**：不按语义猜，直接把 310 个槽 EA 当作 4 字节立即数在 `.text`+`poly` 里全量搜"出现点"，再按前导字节分类 ⇒ 2,316 次 = `FF 15` 1,783 + `FF 25` 331 + mov 装载 202，**其余形态 0**（没有 `mov [槽],reg`（89 /r）、没有 `mov dword [槽],imm`（C7 05）、没有 `mov [槽],eax`（A3）、没有 `push imm32`（68）、没有 `lea`（8D））。⇒ "IAT 在代码里只被读、不被写 / 不取地址"这条在字节层成立，跳板 `j_` 也只会 `jmp [槽]`【已核】。
- **新增的一层**：§1 那组数字不含 `j_` 跳板；本轮把跳板算进来后 call 站点 398 条（≈18%），这些站点原先在"调用面"统计里是隐形的。

### 1.4 交叉核对（仓库自己的只读报告）

```bash
node tools/lift.mjs --report        # mutates:false（tools/lift.mjs:51）；只读、不写盘
# 导入 310 = 实现 258 + 显式 gap 52（noop 43 · trap 9）+ 裸缺口 0
# bareUnexecuted 30（AGERC.DLL，executed=false，不判红）
# not-referenced 2（CreateRemoteThread / _beginthreadex，不在任何导入表）
```

两边逐条一致 ⇒ §2 的 `implemented/stub/unimplemented/bind-only` 列**不是本 agent 的口径发明**，而是与 `data/lift/overrides.json` + `register_import_gaps.cpp` 同源【已核】。

## 2. 全表

**图例**：`call 直/跳板/reg` = 主扫的三类（直呼 / 经 `j_` 跳板 / 可证来源的 `call reg`）；`call 补扫` = 补扫里额外的 call 站点；`mov 主扫` / `mov 补扫` 同理。全零 ⇒ 静态零引用。
**排序** = PE 导入序号（`#` 列，与 `PeImage::imports` 下标同序，AOT 的 `byImportIndex` 用它）。
**证据列**省略前缀 `apps/emulator-lift/src/`；`IAT EA` 是重建 IAT 里的槽地址（`0x400000 + FirstThunk + 4j`）。

### 2.1 逐模块

| 模块 | 导入 | implemented | stub | unimplemented | bind-only | call 主扫 | call 补扫 | mov 主扫 | mov 补扫 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `IMM32.dll` | 1 | 0 | 1 | 0 | 0 | 1 | 0 | 0 | 0 |
| `WINMM.dll` | 20 | 11 | 9 | 0 | 0 | 85 | 0 | 3 | 0 |
| `VERSION.dll` | 3 | 3 | 0 | 0 | 0 | 9 | 0 | 0 | 0 |
| `d3dx9_43.dll` | 19 | 17 | 0 | 2 | 0 | 145 | 0 | 0 | 0 |
| `d3d9.dll` | 2 | 1 | 0 | 1 | 0 | 2 | 0 | 0 | 0 |
| `dxva2.dll` | 1 | 0 | 1 | 0 | 0 | 1 | 0 | 0 | 0 |
| `EVR.dll` | 1 | 0 | 1 | 0 | 0 | 1 | 0 | 0 | 0 |
| `MF.dll` | 7 | 0 | 7 | 0 | 0 | 10 | 0 | 0 | 0 |
| `MFPlat.DLL` | 6 | 0 | 6 | 0 | 0 | 8 | 0 | 0 | 0 |
| `KERNEL32.dll` | 145 | 139 | 0 | 6 | 0 | 1089 | 326 | 79 | 65 |
| `USER32.dll` | 62 | 53 | 9 | 0 | 0 | 314 | 0 | 24 | 0 |
| `GDI32.dll` | 23 | 23 | 0 | 0 | 0 | 443 | 0 | 27 | 0 |
| `ADVAPI32.dll` | 5 | 0 | 5 | 0 | 0 | 15 | 0 | 2 | 0 |
| `SHELL32.dll` | 1 | 1 | 0 | 0 | 0 | 5 | 0 | 0 | 0 |
| `ole32.dll` | 9 | 8 | 1 | 0 | 0 | 36 | 0 | 0 | 0 |
| `OLEAUT32.dll` | 3 | 0 | 3 | 0 | 0 | 11 | 0 | 2 | 0 |
| `SHLWAPI.dll` | 1 | 1 | 0 | 0 | 0 | 3 | 0 | 0 | 0 |
| `imagehlp.dll` | 1 | 1 | 0 | 0 | 0 | 3 | 0 | 0 | 0 |
| **合计** | **310** | **258** | **43** | **9** | **0** | **2181** | **326** | **137** | **65** |
### 2.2 逐条（310）

| # | `module!name` | IAT EA | call 直/跳板/reg | call 补扫 | mov 主扫 | mov 补扫 | 现状 | 证据（`apps/emulator-lift/src/` 前缀省略） | SCOPE / 理由 |
|---:|---|---|---:|---:|---:|---:|---|---|---|
| 0 | `IMM32.dll!ImmAssociateContext` | `0x0051D080` | 0/1/0 | 0 | 0 | 0 | stub（条件 trap：hIMC!=0） | shims/shell32.cpp:167 | SCOPE §1：IME 不做（真机可能在存档界面弹输入对话框）⇒ hIMC==0 摘除返回 NULL；hIMC!=0 硬 trap（2026-11-13 用户裁决：先拒绝，发现调用到了再说） |
| 1 | `WINMM.dll!timeSetEvent` | `0x0051D438` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:359 | — |
| 2 | `WINMM.dll!mciGetErrorStringA` | `0x0051D43C` | 6/0/0 | 0 | 0 | 0 | stub | shims/winmm_audio.cpp:282 | SCOPE §1 音频 no-op：mciGetErrorStringA 返回 FALSE（没有错误串） |
| 3 | `WINMM.dll!mciSendCommandA` | `0x0051D440` | 5/0/3 | 0 | 1 | 0 | stub | shims/winmm_audio.cpp:278 | SCOPE §1 音频 no-op：mciSendCommandA 接受命令并返回成功（不打开设备、不播放） |
| 4 | `WINMM.dll!mixerClose` | `0x0051D444` | 2/0/0 | 0 | 0 | 0 | stub | shims/winmm_audio.cpp:286 | SCOPE §1 音频 no-op：mixerClose 返回成功 |
| 5 | `WINMM.dll!mixerSetControlDetails` | `0x0051D448` | 2/0/0 | 0 | 0 | 0 | stub | shims/winmm_audio.cpp:288 | SCOPE §1 音频 no-op：mixerSetControlDetails 接受音量 / 控制设置但不作用于宿主 |
| 6 | `WINMM.dll!mixerOpen` | `0x0051D44C` | 2/0/0 | 0 | 0 | 0 | stub | shims/winmm_audio.cpp:284 | SCOPE §1 音频 no-op：mixerOpen 返回成功 + 非空假句柄 |
| 7 | `WINMM.dll!timeGetTime` | `0x0051D450` | 38/0/3 | 0 | 1 | 0 | implemented | shims/kernel32_time.cpp:354 | — |
| 8 | `WINMM.dll!timeBeginPeriod` | `0x0051D454` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:355 | — |
| 9 | `WINMM.dll!timeGetDevCaps` | `0x0051D458` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:361 | — |
| 10 | `WINMM.dll!joyGetPosEx` | `0x0051D45C` | 5/0/0 | 0 | 0 | 0 | stub | shims/winmm_joystick.cpp:41 | SCOPE §1 摇杆永久不做：joyGetPosEx 返回 JOYERR_UNPLUGGED(167) |
| 11 | `WINMM.dll!joyGetDevCapsA` | `0x0051D460` | 1/0/0 | 0 | 0 | 0 | stub | shims/winmm_joystick.cpp:39 | SCOPE §1 摇杆永久不做：joyGetDevCapsA 返回 MMSYSERR_NODRIVER(6) |
| 12 | `WINMM.dll!joyGetNumDevs` | `0x0051D464` | 1/0/0 | 0 | 0 | 0 | stub | shims/winmm_joystick.cpp:37 | SCOPE §1 摇杆永久不做：joyGetNumDevs 返回 0（系统里没有摇杆） |
| 13 | `WINMM.dll!mciSendStringA` | `0x0051D468` | 3/0/0 | 0 | 0 | 0 | stub | shims/winmm_audio.cpp:280 | SCOPE §1 音频 no-op：mciSendStringA 接受命令并返回成功、返回串为空 |
| 14 | `WINMM.dll!mmioClose` | `0x0051D46C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/winmm_audio.cpp:295 | — |
| 15 | `WINMM.dll!mmioAscend` | `0x0051D470` | 1/0/0 | 0 | 0 | 0 | implemented | shims/winmm_audio.cpp:296 | — |
| 16 | `WINMM.dll!mmioRead` | `0x0051D474` | 2/0/0 | 0 | 0 | 0 | implemented | shims/winmm_audio.cpp:294 | — |
| 17 | `WINMM.dll!mmioDescend` | `0x0051D478` | 0/0/3 | 0 | 1 | 0 | implemented | shims/winmm_audio.cpp:297 | — |
| 18 | `WINMM.dll!mmioOpenA` | `0x0051D47C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/winmm_audio.cpp:293 | — |
| 19 | `WINMM.dll!timeKillEvent` | `0x0051D480` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:360 | — |
| 20 | `WINMM.dll!timeEndPeriod` | `0x0051D484` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:356 | — |
| 21 | `VERSION.dll!VerQueryValueA` | `0x0051D428` | 0/3/0 | 0 | 0 | 0 | implemented | shims/kernel32_version.cpp:551 | — |
| 22 | `VERSION.dll!GetFileVersionInfoA` | `0x0051D42C` | 0/3/0 | 0 | 0 | 0 | implemented | shims/kernel32_version.cpp:550 | — |
| 23 | `VERSION.dll!GetFileVersionInfoSizeA` | `0x0051D430` | 0/3/0 | 0 | 0 | 0 | implemented | shims/kernel32_version.cpp:549 | — |
| 24 | `d3dx9_43.dll!D3DXCreateEffectFromResourceA` | `0x0051D498` | 0/4/0 | 0 | 0 | 0 | implemented | shims/d3dx9_effect.cpp:2350 | — |
| 25 | `d3dx9_43.dll!D3DXCreateTextureFromFileInMemory` | `0x0051D49C` | 0/3/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1725 | — |
| 26 | `d3dx9_43.dll!D3DXMatrixTranslation` | `0x0051D4A0` | 0/24/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1734 | — |
| 27 | `d3dx9_43.dll!D3DXMatrixRotationYawPitchRoll` | `0x0051D4A4` | 0/2/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1736 | — |
| 28 | `d3dx9_43.dll!D3DXMatrixScaling` | `0x0051D4A8` | 0/21/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1733 | — |
| 29 | `d3dx9_43.dll!D3DXFrameFind` | `0x0051D4AC` | 0/1/0 | 0 | 0 | 0 | unimplemented（trap） | shims/register_import_gaps.cpp:19 | M3 D3DX 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 30 | `d3dx9_43.dll!D3DXLoadMeshHierarchyFromXInMemory` | `0x0051D4B0` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9_mesh.cpp:1370 | — |
| 31 | `d3dx9_43.dll!D3DXComputeNormals` | `0x0051D4B4` | 0/1/0 | 0 | 0 | 0 | unimplemented（trap） | shims/register_import_gaps.cpp:18 | M3 D3DX 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 32 | `d3dx9_43.dll!D3DXLoadSurfaceFromSurface` | `0x0051D4B8` | 0/5/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1729 | — |
| 33 | `d3dx9_43.dll!D3DXCreateTexture` | `0x0051D4BC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1723 | — |
| 34 | `d3dx9_43.dll!D3DXMatrixLookAtLH` | `0x0051D4C0` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1740 | — |
| 35 | `d3dx9_43.dll!D3DXVec3Normalize` | `0x0051D4C4` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1742 | — |
| 36 | `d3dx9_43.dll!D3DXMatrixPerspectiveFovLH` | `0x0051D4C8` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1739 | — |
| 37 | `d3dx9_43.dll!D3DXMatrixRotationAxis` | `0x0051D4CC` | 0/16/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1735 | — |
| 38 | `d3dx9_43.dll!D3DXMatrixDecompose` | `0x0051D4D0` | 0/5/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1746 | — |
| 39 | `d3dx9_43.dll!D3DXCreateSprite` | `0x0051D4D4` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1721 | — |
| 40 | `d3dx9_43.dll!D3DXMatrixOrthoLH` | `0x0051D4D8` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1738 | — |
| 41 | `d3dx9_43.dll!D3DXVec4Transform` | `0x0051D4DC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1741 | — |
| 42 | `d3dx9_43.dll!D3DXMatrixMultiply` | `0x0051D4E0` | 0/55/0 | 0 | 0 | 0 | implemented | shims/d3dx9.cpp:1732 | — |
| 43 | `d3d9.dll!Direct3DCreate9` | `0x0051D48C` | 0/1/0 | 0 | 0 | 0 | implemented | shims/d3d9.cpp:2042 | — |
| 44 | `d3d9.dll!Direct3DCreate9Ex` | `0x0051D490` | 0/1/0 | 0 | 0 | 0 | unimplemented（trap） | shims/register_import_gaps.cpp:17 | M3 D3D9 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 45 | `dxva2.dll!DXVA2CreateDirect3DDeviceManager9` | `0x0051D4E8` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:130 | SCOPE §1 视频延期：DXVA2CreateDirect3DDeviceManager9 返回 E_FAIL + 空输出 |
| 46 | `EVR.dll!MFCreateVideoSampleFromSurface` | `0x0051D018` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:128 | SCOPE §1 视频延期：MFCreateVideoSampleFromSurface 返回 E_FAIL + 空输出 |
| 47 | `MF.dll!MFCreateTopologyNode` | `0x0051D2D0` | 0/2/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:120 | SCOPE §1 视频延期：MFCreateTopologyNode 返回 E_FAIL + 空输出 |
| 48 | `MF.dll!MFGetService` | `0x0051D2D4` | 0/3/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:124 | SCOPE §1 视频延期：MFGetService 返回 E_FAIL + 空输出 |
| 49 | `MF.dll!MFCreateVideoRendererActivate` | `0x0051D2D8` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:122 | SCOPE §1 视频延期：MFCreateVideoRendererActivate 返回 E_FAIL + 空输出 |
| 50 | `MF.dll!MFCreateAudioRendererActivate` | `0x0051D2DC` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:112 | SCOPE §1 音频 / 视频延期：MFCreateAudioRendererActivate 返回 E_FAIL + 空输出 |
| 51 | `MF.dll!MFCreateTopology` | `0x0051D2E0` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:118 | SCOPE §1 视频延期：MFCreateTopology 返回 E_FAIL + 空输出 |
| 52 | `MF.dll!MFCreateMediaSession` | `0x0051D2E4` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:114 | SCOPE §1 视频延期：MFCreateMediaSession 返回 E_FAIL + 空输出 |
| 53 | `MF.dll!MFCreateSourceResolver` | `0x0051D2E8` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:116 | SCOPE §1 视频延期：MFCreateSourceResolver 返回 E_FAIL + 空输出 |
| 54 | `MFPlat.DLL!MFInvokeCallback` | `0x0051D2F0` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:102 | SCOPE §1 视频 / 媒体延期：MFInvokeCallback 返回 S_OK（没有异步结果） |
| 55 | `MFPlat.DLL!MFCreateAsyncResult` | `0x0051D2F4` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:108 | SCOPE §1 视频 / 媒体延期：MFCreateAsyncResult 返回 E_FAIL + 空输出 |
| 56 | `MFPlat.DLL!MFCreateAttributes` | `0x0051D2F8` | 0/2/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:104 | SCOPE §1 视频 / 媒体延期：MFCreateAttributes 返回 E_FAIL + 空输出（⛔ 不返回假 COM 对象） |
| 57 | `MFPlat.DLL!MFShutdown` | `0x0051D2FC` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:100 | SCOPE §1 视频 / 媒体延期：MFShutdown 返回 S_OK |
| 58 | `MFPlat.DLL!MFStartup` | `0x0051D300` | 0/1/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:98 | SCOPE §1 视频 / 媒体延期：MFStartup 返回 S_OK（不初始化真实媒体栈） |
| 59 | `MFPlat.DLL!MFCreateMediaType` | `0x0051D304` | 0/2/0 | 0 | 0 | 0 | stub | shims/mf_video.cpp:106 | SCOPE §1 视频 / 媒体延期：MFCreateMediaType 返回 E_FAIL + 空输出 |
| 60 | `KERNEL32.dll!GetStringTypeW` | `0x0051D088` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1082 | — |
| 61 | `KERNEL32.dll!IsValidLocale` | `0x0051D08C` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1084 | — |
| 62 | `KERNEL32.dll!EnumSystemLocalesA` | `0x0051D090` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_string.cpp:936 | — |
| 63 | `KERNEL32.dll!GetLocaleInfoA` | `0x0051D094` | 0/0/0 | 2 | 0 | 2 | implemented | shims/kernel32_string.cpp:935 | — |
| 64 | `KERNEL32.dll!GetLocaleInfoW` | `0x0051D098` | 0/0/0 | 4 | 0 | 2 | implemented | shims/kernel32_string.cpp:934 | — |
| 65 | `KERNEL32.dll!HeapSize` | `0x0051D09C` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:674 | — |
| 66 | `KERNEL32.dll!IsValidCodePage` | `0x0051D0A0` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1078 | — |
| 67 | `KERNEL32.dll!GetOEMCP` | `0x0051D0A4` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1077 | — |
| 68 | `KERNEL32.dll!GetACP` | `0x0051D0A8` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1076 | — |
| 69 | `KERNEL32.dll!GetCPInfo` | `0x0051D0AC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1079 | — |
| 70 | `KERNEL32.dll!IsProcessorFeaturePresent` | `0x0051D0B0` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1099 | — |
| 71 | `KERNEL32.dll!IsDebuggerPresent` | `0x0051D0B4` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1091 | — |
| 72 | `KERNEL32.dll!SetUnhandledExceptionFilter` | `0x0051D0B8` | 1/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_process.cpp:1092 | — |
| 73 | `KERNEL32.dll!UnhandledExceptionFilter` | `0x0051D0BC` | 0/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_process.cpp:1094 | — |
| 74 | `KERNEL32.dll!TerminateProcess` | `0x0051D0C0` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1098 | — |
| 75 | `KERNEL32.dll!SetLastError` | `0x0051D0C4` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_error_tls.cpp:229 | — |
| 76 | `KERNEL32.dll!TlsFree` | `0x0051D0C8` | 1/0/0 | 4 | 0 | 1 | implemented | shims/kernel32_error_tls.cpp:233 | — |
| 77 | `KERNEL32.dll!TlsSetValue` | `0x0051D0CC` | 2/0/0 | 10 | 0 | 1 | implemented | shims/kernel32_error_tls.cpp:235 | — |
| 78 | `KERNEL32.dll!TlsAlloc` | `0x0051D0D0` | 0/0/0 | 6 | 0 | 0 | implemented | shims/kernel32_error_tls.cpp:232 | — |
| 79 | `KERNEL32.dll!LCMapStringW` | `0x0051D0D4` | 0/0/0 | 0 | 0 | 1 | implemented | shims/kernel32_bootstrap.cpp:1083 | — |
| 80 | `KERNEL32.dll!HeapCreate` | `0x0051D0D8` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:669 | — |
| 81 | `KERNEL32.dll!CreateFileW` | `0x0051D0DC` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_file.cpp:2896 | — |
| 82 | `KERNEL32.dll!SleepEx` | `0x0051D0E0` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1529 | — |
| 83 | `KERNEL32.dll!SignalObjectAndWait` | `0x0051D0E4` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1525 | — |
| 84 | `KERNEL32.dll!SetStdHandle` | `0x0051D0E8` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1072 | — |
| 85 | `KERNEL32.dll!WriteConsoleW` | `0x0051D0EC` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_process.cpp:1087 | — |
| 86 | `KERNEL32.dll!FlushFileBuffers` | `0x0051D0F0` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2899 | — |
| 87 | `KERNEL32.dll!GetConsoleMode` | `0x0051D0F4` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1105 | — |
| 88 | `KERNEL32.dll!GetConsoleCP` | `0x0051D0F8` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1086 | — |
| 89 | `KERNEL32.dll!GetCurrentProcessId` | `0x0051D0FC` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_error_tls.cpp:251 | — |
| 90 | `KERNEL32.dll!QueryPerformanceCounter` | `0x0051D100` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:347 | — |
| 91 | `KERNEL32.dll!GetFileType` | `0x0051D104` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1073 | — |
| 92 | `KERNEL32.dll!SetHandleCount` | `0x0051D108` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1074 | — |
| 93 | `KERNEL32.dll!GlobalFree` | `0x0051D10C` | 36/0/12 | 0 | 5 | 0 | implemented | shims/kernel32_mem.cpp:684 | — |
| 94 | `KERNEL32.dll!GetFileSize` | `0x0051D110` | 0/6/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2903 | — |
| 95 | `KERNEL32.dll!GlobalAlloc` | `0x0051D114` | 27/0/9 | 0 | 4 | 0 | implemented | shims/kernel32_mem.cpp:683 | — |
| 96 | `KERNEL32.dll!SetFilePointer` | `0x0051D118` | 17/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_file.cpp:2900 | — |
| 97 | `KERNEL32.dll!CreateFileA` | `0x0051D11C` | 22/0/10 | 0 | 4 | 0 | implemented | shims/kernel32_file.cpp:2895 | — |
| 98 | `KERNEL32.dll!FindClose` | `0x0051D120` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2922 | — |
| 99 | `KERNEL32.dll!FindNextFileA` | `0x0051D124` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2921 | — |
| 100 | `KERNEL32.dll!FindFirstFileA` | `0x0051D128` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2920 | — |
| 101 | `KERNEL32.dll!GetCurrentDirectoryA` | `0x0051D12C` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2915 | — |
| 102 | `KERNEL32.dll!ReadFile` | `0x0051D130` | 49/0/12 | 0 | 4 | 0 | implemented | shims/kernel32_file.cpp:2897 | — |
| 103 | `KERNEL32.dll!WriteFile` | `0x0051D134` | 0/8/5 | 0 | 2 | 0 | implemented | shims/kernel32_file.cpp:2898 | — |
| 104 | `KERNEL32.dll!LocalAlloc` | `0x0051D138` | 8/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_mem.cpp:677 | — |
| 105 | `KERNEL32.dll!InitializeCriticalSection` | `0x0051D13C` | 8/0/5 | 0 | 2 | 0 | implemented | shims/kernel32_sync.cpp:1489 | — |
| 106 | `KERNEL32.dll!DeleteCriticalSection` | `0x0051D140` | 17/0/11 | 2 | 5 | 1 | implemented | shims/kernel32_sync.cpp:1498 | — |
| 107 | `KERNEL32.dll!EnterCriticalSection` | `0x0051D144` | 106/0/4 | 4 | 2 | 0 | implemented | shims/kernel32_sync.cpp:1495 | — |
| 108 | `KERNEL32.dll!LeaveCriticalSection` | `0x0051D148` | 156/0/20 | 5 | 9 | 0 | implemented | shims/kernel32_sync.cpp:1496 | — |
| 109 | `KERNEL32.dll!SetEvent` | `0x0051D14C` | 27/0/0 | 29 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1504 | — |
| 110 | `KERNEL32.dll!WaitForSingleObject` | `0x0051D150` | 0/17/0 | 0 | 0 | 2 | implemented | shims/kernel32_sync.cpp:1521 | — |
| 111 | `KERNEL32.dll!ResetEvent` | `0x0051D154` | 9/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1505 | — |
| 112 | `KERNEL32.dll!CloseHandle` | `0x0051D158` | 38/0/6 | 13 | 4 | 9 | implemented | shims/kernel32_sync.cpp:1526 | — |
| 113 | `KERNEL32.dll!WaitForMultipleObjects` | `0x0051D15C` | 0/5/3 | 0 | 2 | 3 | implemented | shims/kernel32_sync.cpp:1523 | — |
| 114 | `KERNEL32.dll!GetLastError` | `0x0051D160` | 37/0/0 | 63 | 0 | 2 | implemented | shims/kernel32_error_tls.cpp:228 | — |
| 115 | `KERNEL32.dll!CreateThread` | `0x0051D164` | 2/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1543 | — |
| 116 | `KERNEL32.dll!LocalFree` | `0x0051D168` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_mem.cpp:678 | — |
| 117 | `KERNEL32.dll!GetFileAttributesA` | `0x0051D16C` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2906 | — |
| 118 | `KERNEL32.dll!GetVolumeInformationA` | `0x0051D170` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2927 | — |
| 119 | `KERNEL32.dll!GetDriveTypeA` | `0x0051D174` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2928 | — |
| 120 | `KERNEL32.dll!GetLogicalDrives` | `0x0051D178` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2929 | — |
| 121 | `KERNEL32.dll!InterlockedDecrement` | `0x0051D17C` | 26/0/2 | 10 | 2 | 4 | implemented | shims/kernel32_error_tls.cpp:257 | — |
| 122 | `KERNEL32.dll!InterlockedIncrement` | `0x0051D180` | 21/0/4 | 2 | 2 | 2 | implemented | shims/kernel32_error_tls.cpp:256 | — |
| 123 | `KERNEL32.dll!Sleep` | `0x0051D184` | 36/0/2 | 9 | 2 | 1 | implemented | shims/kernel32_sync.cpp:1528 | — |
| 124 | `KERNEL32.dll!GetCurrentThreadId` | `0x0051D188` | 0/18/0 | 0 | 0 | 0 | implemented | shims/kernel32_error_tls.cpp:250 | — |
| 125 | `KERNEL32.dll!WideCharToMultiByte` | `0x0051D18C` | 3/0/0 | 5 | 0 | 1 | implemented | shims/kernel32_bootstrap.cpp:1081 | — |
| 126 | `KERNEL32.dll!FreeLibrary` | `0x0051D190` | 0/28/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1104 | — |
| 127 | `KERNEL32.dll!LoadLibraryA` | `0x0051D194` | 19/0/2 | 0 | 1 | 0 | implemented | shims/kernel32_process.cpp:1102 | — |
| 128 | `KERNEL32.dll!GetVersionExA` | `0x0051D198` | 4/0/10 | 0 | 5 | 0 | implemented | shims/kernel32_process.cpp:1079 | — |
| 129 | `KERNEL32.dll!MoveFileA` | `0x0051D19C` | 0/1/4 | 0 | 3 | 0 | implemented | shims/kernel32_file.cpp:2909 | — |
| 130 | `KERNEL32.dll!DeleteFileA` | `0x0051D1A0` | 0/6/6 | 0 | 3 | 0 | implemented | shims/kernel32_file.cpp:2908 | — |
| 131 | `KERNEL32.dll!CopyFileA` | `0x0051D1A4` | 0/1/2 | 0 | 1 | 0 | implemented | shims/kernel32_file.cpp:2910 | — |
| 132 | `KERNEL32.dll!VirtualFree` | `0x0051D1A8` | 6/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:698 | — |
| 133 | `KERNEL32.dll!OutputDebugStringA` | `0x0051D1AC` | 0/27/8 | 0 | 3 | 0 | implemented | shims/kernel32_process.cpp:1088 | — |
| 134 | `KERNEL32.dll!VirtualLock` | `0x0051D1B0` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_mem.cpp:700 | — |
| 135 | `KERNEL32.dll!VirtualAlloc` | `0x0051D1B4` | 4/0/2 | 1 | 1 | 0 | implemented | shims/kernel32_mem.cpp:697 | — |
| 136 | `KERNEL32.dll!GetLocalTime` | `0x0051D1B8` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:350 | — |
| 137 | `KERNEL32.dll!GetUserDefaultLCID` | `0x0051D1BC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1085 | — |
| 138 | `KERNEL32.dll!GetSystemDefaultLCID` | `0x0051D1C0` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1086 | — |
| 139 | `KERNEL32.dll!CreateDirectoryA` | `0x0051D1C4` | 0/0/2 | 0 | 1 | 0 | implemented | shims/kernel32_file.cpp:2911 | — |
| 140 | `KERNEL32.dll!CreateProcessA` | `0x0051D1C8` | 0/3/0 | 0 | 0 | 0 | unimplemented（trap） | shims/kernel32_process.cpp:1108 | 不属 M1（自替换 / 重启路径；3 处调用，执行源已是拆壳后 exe）⇒ 本线不实现，命中即 trap |
| 141 | `KERNEL32.dll!lstrlenA` | `0x0051D1CC` | 0/3/0 | 0 | 0 | 0 | implemented | shims/kernel32_string.cpp:933 | — |
| 142 | `KERNEL32.dll!SetFilePointerEx` | `0x0051D1D0` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2902 | — |
| 143 | `KERNEL32.dll!CreateEventA` | `0x0051D1D4` | 0/4/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1501 | — |
| 144 | `KERNEL32.dll!InitializeCriticalSectionAndSpinCount` | `0x0051D1D8` | 6/0/2 | 6 | 1 | 0 | implemented | shims/kernel32_sync.cpp:1491 | — |
| 145 | `KERNEL32.dll!RaiseException` | `0x0051D1DC` | 1/0/0 | 3 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1121 | — |
| 146 | `KERNEL32.dll!MultiByteToWideChar` | `0x0051D1E0` | 2/0/0 | 3 | 0 | 2 | implemented | shims/kernel32_bootstrap.cpp:1080 | — |
| 147 | `KERNEL32.dll!GetComputerNameA` | `0x0051D1E4` | 0/5/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1082 | — |
| 148 | `KERNEL32.dll!SetFileAttributesA` | `0x0051D1E8` | 0/0/2 | 0 | 1 | 0 | implemented | shims/kernel32_file.cpp:2907 | — |
| 149 | `KERNEL32.dll!SetFileTime` | `0x0051D1EC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2933 | — |
| 150 | `KERNEL32.dll!GetFileTime` | `0x0051D1F0` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2932 | — |
| 151 | `KERNEL32.dll!GetModuleFileNameA` | `0x0051D1F4` | 0/4/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1068 | — |
| 152 | `KERNEL32.dll!SetThreadPriority` | `0x0051D1F8` | 0/5/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1545 | — |
| 153 | `KERNEL32.dll!ResumeThread` | `0x0051D1FC` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1544 | — |
| 154 | `KERNEL32.dll!GetTempFileNameA` | `0x0051D200` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2926 | — |
| 155 | `KERNEL32.dll!GetTempPathA` | `0x0051D204` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2925 | — |
| 156 | `KERNEL32.dll!GetStartupInfoA` | `0x0051D208` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1074 | — |
| 157 | `KERNEL32.dll!SetCurrentDirectoryA` | `0x0051D20C` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_file.cpp:2917 | — |
| 158 | `KERNEL32.dll!CreateSemaphoreA` | `0x0051D210` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1509 | — |
| 159 | `KERNEL32.dll!CreateTimerQueueTimer` | `0x0051D214` | 0/0/0 | 1 | 0 | 0 | unimplemented（trap） | shims/kernel32_sync.cpp:1560 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 160 | `KERNEL32.dll!DeleteTimerQueueTimer` | `0x0051D218` | 0/0/0 | 0 | 0 | 2 | unimplemented（trap） | shims/kernel32_sync.cpp:1562 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 161 | `KERNEL32.dll!CreateTimerQueue` | `0x0051D21C` | 0/0/0 | 1 | 0 | 0 | unimplemented（trap） | shims/kernel32_sync.cpp:1558 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 162 | `KERNEL32.dll!HeapReAlloc` | `0x0051D220` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:673 | — |
| 163 | `KERNEL32.dll!ExitProcess` | `0x0051D224` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_process.cpp:1097 | — |
| 164 | `KERNEL32.dll!GetModuleHandleW` | `0x0051D228` | 0/0/0 | 8 | 0 | 2 | implemented | shims/kernel32_process.cpp:1065 | — |
| 165 | `KERNEL32.dll!GetSystemTimeAsFileTime` | `0x0051D22C` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_time.cpp:346 | — |
| 166 | `KERNEL32.dll!GetStartupInfoW` | `0x0051D230` | 0/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_process.cpp:1075 | — |
| 167 | `KERNEL32.dll!HeapSetInformation` | `0x0051D234` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1063 | — |
| 168 | `KERNEL32.dll!GetCommandLineA` | `0x0051D238` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1072 | — |
| 169 | `KERNEL32.dll!GetThreadTimes` | `0x0051D23C` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_time.cpp:351 | — |
| 170 | `KERNEL32.dll!FreeLibraryAndExitThread` | `0x0051D240` | 0/1/0 | 0 | 0 | 0 | unimplemented（trap） | shims/kernel32_sync.cpp:1556 | CRT 卸载并退出线程（伪线程不执行 start routine） |
| 171 | `KERNEL32.dll!GetModuleFileNameW` | `0x0051D244` | 1/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_process.cpp:1069 | — |
| 172 | `KERNEL32.dll!LoadLibraryW` | `0x0051D248` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1103 | — |
| 173 | `KERNEL32.dll!SwitchToThread` | `0x0051D24C` | 3/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1530 | — |
| 174 | `KERNEL32.dll!TlsGetValue` | `0x0051D250` | 1/0/0 | 8 | 0 | 2 | implemented | shims/kernel32_error_tls.cpp:234 | — |
| 175 | `KERNEL32.dll!HeapAlloc` | `0x0051D254` | 0/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_mem.cpp:671 | — |
| 176 | `KERNEL32.dll!HeapFree` | `0x0051D258` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:672 | — |
| 177 | `KERNEL32.dll!ExitThread` | `0x0051D25C` | 0/1/0 | 0 | 0 | 0 | unimplemented（trap） | shims/kernel32_sync.cpp:1554 | 伪线程不执行 start routine；主线程 ExitThread 需单独裁决 |
| 178 | `KERNEL32.dll!DecodePointer` | `0x0051D260` | 1/0/5 | 14 | 1 | 5 | implemented | shims/kernel32_error_tls.cpp:245 | — |
| 179 | `KERNEL32.dll!EncodePointer` | `0x0051D264` | 0/0/5 | 8 | 1 | 2 | implemented | shims/kernel32_error_tls.cpp:244 | — |
| 180 | `KERNEL32.dll!RtlUnwind` | `0x0051D268` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1122 | — |
| 181 | `KERNEL32.dll!MulDiv` | `0x0051D26C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1085 | — |
| 182 | `KERNEL32.dll!GetCurrentProcess` | `0x0051D270` | 0/1/2 | 0 | 1 | 1 | implemented | shims/kernel32_error_tls.cpp:252 | — |
| 183 | `KERNEL32.dll!DuplicateHandle` | `0x0051D274` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1527 | — |
| 184 | `KERNEL32.dll!GetSystemInfo` | `0x0051D278` | 1/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_process.cpp:1081 | — |
| 185 | `KERNEL32.dll!ReleaseSemaphore` | `0x0051D27C` | 0/2/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1512 | — |
| 186 | `KERNEL32.dll!GetTickCount` | `0x0051D280` | 2/0/4 | 3 | 1 | 0 | implemented | shims/kernel32_time.cpp:344 | — |
| 187 | `KERNEL32.dll!GetCurrentThread` | `0x0051D284` | 0/2/2 | 0 | 1 | 0 | implemented | shims/kernel32_error_tls.cpp:253 | — |
| 188 | `KERNEL32.dll!GetThreadPriority` | `0x0051D288` | 1/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1531 | — |
| 189 | `KERNEL32.dll!GetEnvironmentStringsW` | `0x0051D28C` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1092 | — |
| 190 | `KERNEL32.dll!GetModuleHandleA` | `0x0051D290` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_process.cpp:1064 | — |
| 191 | `KERNEL32.dll!FreeEnvironmentStringsW` | `0x0051D294` | 0/0/0 | 2 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1094 | — |
| 192 | `KERNEL32.dll!SetThreadAffinityMask` | `0x0051D298` | 0/1/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1546 | — |
| 193 | `KERNEL32.dll!VirtualProtect` | `0x0051D29C` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_mem.cpp:699 | — |
| 194 | `KERNEL32.dll!GetProcessAffinityMask` | `0x0051D2A0` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1547 | — |
| 195 | `KERNEL32.dll!GetVersionExW` | `0x0051D2A4` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_process.cpp:1080 | — |
| 196 | `KERNEL32.dll!GetStdHandle` | `0x0051D2A8` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1071 | — |
| 197 | `KERNEL32.dll!InitializeSListHead` | `0x0051D2AC` | 3/0/0 | 3 | 0 | 2 | implemented | shims/kernel32_sync.cpp:1534 | — |
| 198 | `KERNEL32.dll!InterlockedPushEntrySList` | `0x0051D2B0` | 0/0/0 | 20 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1535 | — |
| 199 | `KERNEL32.dll!QueryDepthSList` | `0x0051D2B4` | 0/0/0 | 6 | 0 | 5 | implemented | shims/kernel32_sync.cpp:1540 | — |
| 200 | `KERNEL32.dll!CreateSemaphoreW` | `0x0051D2B8` | 0/0/0 | 1 | 0 | 0 | implemented | shims/kernel32_sync.cpp:1510 | — |
| 201 | `KERNEL32.dll!InterlockedPopEntrySList` | `0x0051D2BC` | 0/0/0 | 11 | 0 | 2 | implemented | shims/kernel32_sync.cpp:1537 | — |
| 202 | `KERNEL32.dll!InterlockedFlushSList` | `0x0051D2C0` | 0/0/2 | 10 | 1 | 4 | implemented | shims/kernel32_sync.cpp:1539 | — |
| 203 | `KERNEL32.dll!CreateEventW` | `0x0051D2C4` | 0/0/0 | 13 | 0 | 1 | implemented | shims/kernel32_sync.cpp:1502 | — |
| 204 | `KERNEL32.dll!GetProcAddress` | `0x0051D2C8` | 19/0/12 | 6 | 4 | 3 | implemented | shims/kernel32_process.cpp:1101 | — |
| 205 | `USER32.dll!UpdateWindow` | `0x0051D32C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:990 | — |
| 206 | `USER32.dll!PostMessageA` | `0x0051D330` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1016 | — |
| 207 | `USER32.dll!InvalidateRect` | `0x0051D334` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1000 | — |
| 208 | `USER32.dll!ValidateRect` | `0x0051D338` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1001 | — |
| 209 | `USER32.dll!GetWindowLongA` | `0x0051D33C` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:997 | — |
| 210 | `USER32.dll!DefWindowProcA` | `0x0051D340` | 6/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:991 | — |
| 211 | `USER32.dll!IsIconic` | `0x0051D344` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1008 | — |
| 212 | `USER32.dll!DestroyWindow` | `0x0051D348` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:988 | — |
| 213 | `USER32.dll!ShowWindow` | `0x0051D34C` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:989 | — |
| 214 | `USER32.dll!PostQuitMessage` | `0x0051D350` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1018 | — |
| 215 | `USER32.dll!GetSystemMenu` | `0x0051D354` | 2/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:293 | SCOPE §1 菜单整体 no-op：GetSystemMenu 返回非空假句柄（不建真系统菜单） |
| 216 | `USER32.dll!RemoveMenu` | `0x0051D358` | 1/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:295 | SCOPE §1 菜单整体 no-op：RemoveMenu 返回 TRUE（假菜单没有项可删） |
| 217 | `USER32.dll!CreateWindowExA` | `0x0051D35C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:987 | — |
| 218 | `USER32.dll!SetTimer` | `0x0051D360` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1022 | — |
| 219 | `USER32.dll!GetMenu` | `0x0051D364` | 1/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:289 | SCOPE §1 菜单整体 no-op：GetMenu 返回窗口的菜单句柄（没有菜单 = 0，Win32 真值） |
| 220 | `USER32.dll!RegisterClassExA` | `0x0051D368` | 0/1/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:986 | — |
| 221 | `USER32.dll!GetQueueStatus` | `0x0051D36C` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1021 | — |
| 222 | `USER32.dll!RegisterWindowMessageA` | `0x0051D370` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1025 | — |
| 223 | `USER32.dll!MsgWaitForMultipleObjects` | `0x0051D374` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:468 | — |
| 224 | `USER32.dll!wsprintfA` | `0x0051D378` | 61/0/7 | 0 | 6 | 0 | implemented | shims/kernel32_string.cpp:932 | — |
| 225 | `USER32.dll!SetRectEmpty` | `0x0051D37C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1010 | — |
| 226 | `USER32.dll!ScreenToClient` | `0x0051D380` | 6/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:995 | — |
| 227 | `USER32.dll!GetCursorPos` | `0x0051D384` | 3/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:461 | — |
| 228 | `USER32.dll!GetSubMenu` | `0x0051D388` | 1/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:291 | SCOPE §1 菜单整体 no-op：GetSubMenu 返回 NULL（假菜单没有子菜单项） |
| 229 | `USER32.dll!TrackPopupMenu` | `0x0051D38C` | 1/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:283 | SCOPE §1 菜单整体 no-op：TrackPopupMenu 立即返回 0（不阻塞） |
| 230 | `USER32.dll!DestroyMenu` | `0x0051D390` | 1/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:297 | SCOPE §1 菜单整体 no-op：DestroyMenu 返回 TRUE（假句柄，没有资源要释放） |
| 231 | `USER32.dll!ShowCursor` | `0x0051D394` | 0/0/2 | 0 | 1 | 0 | implemented | shims/user32_input.cpp:463 | — |
| 232 | `USER32.dll!KillTimer` | `0x0051D398` | 6/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1023 | — |
| 233 | `USER32.dll!LoadIconA` | `0x0051D39C` | 0/0/2 | 0 | 1 | 0 | implemented | shims/user32_resource.cpp:319 | — |
| 234 | `USER32.dll!GetForegroundWindow` | `0x0051D3A0` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1006 | — |
| 235 | `USER32.dll!MessageBoxA` | `0x0051D3A4` | 0/28/0 | 0 | 0 | 0 | implemented | shims/user32_menu.cpp:287 | — |
| 236 | `USER32.dll!GetClientRect` | `0x0051D3A8` | 5/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:992 | — |
| 237 | `USER32.dll!GetWindowPlacement` | `0x0051D3AC` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:999 | — |
| 238 | `USER32.dll!SendMessageA` | `0x0051D3B0` | 12/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1017 | — |
| 239 | `USER32.dll!SetWindowPos` | `0x0051D3B4` | 8/0/2 | 0 | 1 | 0 | implemented | shims/user32_window.cpp:996 | — |
| 240 | `USER32.dll!GetUpdateRgn` | `0x0051D3B8` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1002 | — |
| 241 | `USER32.dll!ValidateRgn` | `0x0051D3BC` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1003 | — |
| 242 | `USER32.dll!LoadCursorA` | `0x0051D3C0` | 3/0/0 | 0 | 0 | 0 | implemented | shims/user32_resource.cpp:320 | — |
| 243 | `USER32.dll!SetCursor` | `0x0051D3C4` | 6/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:460 | — |
| 244 | `USER32.dll!PostThreadMessageA` | `0x0051D3C8` | 3/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1024 | — |
| 245 | `USER32.dll!GetAsyncKeyState` | `0x0051D3CC` | 5/0/4 | 0 | 2 | 0 | implemented | shims/user32_window.cpp:1005 | — |
| 246 | `USER32.dll!GetParent` | `0x0051D3D0` | 1/0/2 | 0 | 1 | 0 | implemented | shims/user32_window.cpp:1007 | — |
| 247 | `USER32.dll!UnhookWindowsHookEx` | `0x0051D3D4` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:469 | — |
| 248 | `USER32.dll!SetRect` | `0x0051D3D8` | 30/0/4 | 0 | 2 | 0 | implemented | shims/user32_window.cpp:1009 | — |
| 249 | `USER32.dll!ClientToScreen` | `0x0051D3DC` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:994 | — |
| 250 | `USER32.dll!MonitorFromWindow` | `0x0051D3E0` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:465 | — |
| 251 | `USER32.dll!GetMonitorInfoA` | `0x0051D3E4` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:466 | — |
| 252 | `USER32.dll!SetWindowLongA` | `0x0051D3E8` | 4/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:998 | — |
| 253 | `USER32.dll!SetMenu` | `0x0051D3EC` | 3/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:281 | SCOPE §1 菜单整体 no-op：SetMenu 返回 TRUE（没有 Win32 菜单栏） |
| 254 | `USER32.dll!LoadMenuA` | `0x0051D3F0` | 3/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:279 | SCOPE §1 菜单整体 no-op：LoadMenuA 返回非空假句柄（不解析菜单资源） |
| 255 | `USER32.dll!DrawMenuBar` | `0x0051D3F4` | 3/0/0 | 0 | 0 | 0 | stub | shims/user32_menu.cpp:299 | SCOPE §1 菜单整体 no-op：DrawMenuBar 返回 TRUE（没有菜单栏可重画） |
| 256 | `USER32.dll!PeekMessageA` | `0x0051D3F8` | 3/0/4 | 0 | 2 | 0 | implemented | shims/user32_window.cpp:1012 | — |
| 257 | `USER32.dll!GetMessageA` | `0x0051D3FC` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1013 | — |
| 258 | `USER32.dll!TranslateMessage` | `0x0051D400` | 2/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1014 | — |
| 259 | `USER32.dll!DispatchMessageA` | `0x0051D404` | 3/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1015 | — |
| 260 | `USER32.dll!WaitMessage` | `0x0051D408` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1019 | — |
| 261 | `USER32.dll!IsDialogMessageA` | `0x0051D40C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_window.cpp:1020 | — |
| 262 | `USER32.dll!SystemParametersInfoA` | `0x0051D410` | 2/0/2 | 0 | 1 | 0 | implemented | shims/user32_input.cpp:467 | — |
| 263 | `USER32.dll!GetWindowRect` | `0x0051D414` | 2/0/2 | 0 | 1 | 0 | implemented | shims/user32_window.cpp:993 | — |
| 264 | `USER32.dll!SetCursorPos` | `0x0051D418` | 3/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:462 | — |
| 265 | `USER32.dll!GetSystemMetrics` | `0x0051D41C` | 6/0/22 | 0 | 6 | 0 | implemented | shims/user32_window.cpp:1004 | — |
| 266 | `USER32.dll!LoadCursorFromFileA` | `0x0051D420` | 1/0/0 | 0 | 0 | 0 | implemented | shims/user32_input.cpp:464 | — |
| 267 | `GDI32.dll!DeleteObject` | `0x0051D020` | 42/0/34 | 0 | 7 | 0 | implemented | shims/gdi32_object.cpp:266 | — |
| 268 | `GDI32.dll!AddFontMemResourceEx` | `0x0051D024` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:735 | — |
| 269 | `GDI32.dll!SelectObject` | `0x0051D028` | 143/0/28 | 0 | 16 | 0 | implemented | shims/gdi32_object.cpp:265 | — |
| 270 | `GDI32.dll!GetTextExtentPoint32A` | `0x0051D02C` | 31/0/1 | 0 | 1 | 0 | implemented | shims/gdi32_font.cpp:732 | — |
| 271 | `GDI32.dll!GetTextMetricsA` | `0x0051D030` | 45/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:730 | — |
| 272 | `GDI32.dll!GetGlyphOutlineA` | `0x0051D034` | 32/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:731 | — |
| 273 | `GDI32.dll!CreateFontIndirectA` | `0x0051D038` | 20/0/12 | 0 | 2 | 0 | implemented | shims/gdi32_font.cpp:729 | — |
| 274 | `GDI32.dll!PtInRegion` | `0x0051D03C` | 2/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:283 | — |
| 275 | `GDI32.dll!RemoveFontMemResourceEx` | `0x0051D040` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:736 | — |
| 276 | `GDI32.dll!DeleteDC` | `0x0051D044` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:267 | — |
| 277 | `GDI32.dll!EnumFontFamiliesExA` | `0x0051D048` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:734 | — |
| 278 | `GDI32.dll!CreateICA` | `0x0051D04C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:263 | — |
| 279 | `GDI32.dll!GetRegionData` | `0x0051D050` | 2/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:281 | — |
| 280 | `GDI32.dll!GetRgnBox` | `0x0051D054` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:282 | — |
| 281 | `GDI32.dll!CreateRectRgn` | `0x0051D058` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:277 | — |
| 282 | `GDI32.dll!GetStockObject` | `0x0051D05C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:264 | — |
| 283 | `GDI32.dll!CreatePolygonRgn` | `0x0051D060` | 3/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:279 | — |
| 284 | `GDI32.dll!CombineRgn` | `0x0051D064` | 3/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_region.cpp:280 | — |
| 285 | `GDI32.dll!CreateEllipticRgnIndirect` | `0x0051D068` | 2/0/1 | 0 | 1 | 0 | implemented | shims/gdi32_region.cpp:278 | — |
| 286 | `GDI32.dll!SetBkMode` | `0x0051D06C` | 1/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:269 | — |
| 287 | `GDI32.dll!TextOutA` | `0x0051D070` | 10/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_font.cpp:733 | — |
| 288 | `GDI32.dll!GetCurrentObject` | `0x0051D074` | 19/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:268 | — |
| 289 | `GDI32.dll!SetTextColor` | `0x0051D078` | 4/0/0 | 0 | 0 | 0 | implemented | shims/gdi32_object.cpp:270 | — |
| 290 | `ADVAPI32.dll!RegQueryValueExA` | `0x0051D000` | 0/4/2 | 0 | 1 | 0 | stub | shims/advapi32_registry.cpp:115 | SCOPE §1 注册表整体 no-op：RegQueryValueExA 恒返回 ERROR_FILE_NOT_FOUND(2)，调用方回落默认值 |
| 291 | `ADVAPI32.dll!RegOpenKeyExA` | `0x0051D004` | 0/2/0 | 0 | 0 | 0 | stub | shims/advapi32_registry.cpp:113 | SCOPE §1 注册表整体 no-op：RegOpenKeyExA 返回 ERROR_SUCCESS + 非空假句柄（不读真实注册表） |
| 292 | `ADVAPI32.dll!RegEnumValueA` | `0x0051D008` | 2/0/0 | 0 | 0 | 0 | stub | shims/advapi32_registry.cpp:121 | SCOPE §1 注册表整体 no-op：RegEnumValueA 恒返回 ERROR_NO_MORE_ITEMS(259)（空枚举） |
| 293 | `ADVAPI32.dll!RegSetValueExA` | `0x0051D00C` | 0/0/2 | 0 | 1 | 0 | stub | shims/advapi32_registry.cpp:117 | SCOPE §1 注册表整体 no-op：RegSetValueExA 返回成功但不落盘 |
| 294 | `ADVAPI32.dll!RegCreateKeyExA` | `0x0051D010` | 0/3/0 | 0 | 0 | 0 | stub | shims/advapi32_registry.cpp:119 | SCOPE §1 注册表整体 no-op：RegCreateKeyExA 返回成功 + 假句柄（不写真实注册表） |
| 295 | `SHELL32.dll!SHGetSpecialFolderPathA` | `0x0051D31C` | 0/5/0 | 0 | 0 | 0 | implemented | shims/shell32.cpp:161 | — |
| 296 | `ole32.dll!CoAddRefServerProcess` | `0x0051D4F8` | 0/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1116 | — |
| 297 | `ole32.dll!CoReleaseServerProcess` | `0x0051D4FC` | 1/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1117 | — |
| 298 | `ole32.dll!CoInitialize` | `0x0051D500` | 3/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1113 | — |
| 299 | `ole32.dll!PropVariantClear` | `0x0051D504` | 8/0/0 | 0 | 0 | 0 | stub | shims/quartz_video.cpp:1414 | M2/M4：PROPVARIANT 清零（复杂类型只记一行，不冒充释放） |
| 300 | `ole32.dll!CoUninitialize` | `0x0051D508` | 4/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1114 | — |
| 301 | `ole32.dll!CoCreateInstance` | `0x0051D50C` | 10/0/0 | 0 | 0 | 0 | implemented | shims/quartz_video.cpp:1413 | — |
| 302 | `ole32.dll!CoTaskMemAlloc` | `0x0051D510` | 5/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1111 | — |
| 303 | `ole32.dll!CoFreeUnusedLibraries` | `0x0051D514` | 2/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1115 | — |
| 304 | `ole32.dll!CoTaskMemFree` | `0x0051D518` | 3/0/0 | 0 | 0 | 0 | implemented | shims/kernel32_bootstrap.cpp:1112 | — |
| 305 | `OLEAUT32.dll!#8`（VariantInit） | `0x0051D30C` | 3/0/0 | 0 | 0 | 0 | stub | shims/quartz_video.cpp:1418 | M2/M4：oleaut32 序号 8 = VariantInit（16 字节清零） |
| 306 | `OLEAUT32.dll!#7`（SysStringLen） | `0x0051D310` | 1/0/4 | 0 | 2 | 0 | stub | shims/quartz_video.cpp:1416 | M2/M4：oleaut32 序号 7 = SysStringLen（按 BSTR 头读长度） |
| 307 | `OLEAUT32.dll!#9`（VariantClear） | `0x0051D314` | 3/0/0 | 0 | 0 | 0 | stub | shims/quartz_video.cpp:1420 | M2/M4：oleaut32 序号 9 = VariantClear（简单清零；复杂类型留日志） |
| 308 | `SHLWAPI.dll!PathRemoveFileSpecA` | `0x0051D324` | 0/3/0 | 0 | 0 | 0 | implemented | shims/shlwapi.cpp:111 | — |
| 309 | `imagehlp.dll!MakeSureDirectoryPathExists` | `0x0051D4F0` | 3/0/0 | 0 | 0 | 0 | implemented | shims/imagehlp.cpp:101 | — |

## 3. 只列高危（其中 `unimplemented` 全部是 SCOPE 显式，不是待办）

判据：**现在会 loud trap 的排前（unimplemented，9 条全部有站点）**，然后是**被 call 的 stub**（返回假值、不 trap，但语义偏差），各自按"主扫 + 补扫"的 call 站点数降序，再按 mov 装载数。
`ImmAssociateContext` 的 call 只有 1 个站点（按次数排会落在 stub 中段），但它是**条件 trap**（hIMC!=0 就停）——按形态看比同次数的纯 stub 更该先处理。

| # | 形态 | `module!name` | IAT EA | call 主扫 | call 补扫 | mov 主+补 | 站点 EA（主扫，前 4 个） | 证据 | SCOPE / 理由 |
|---:|---|---|---:|---:|---:|---|---|---|---|
| 1 | unimplemented（trap） | `KERNEL32.dll!CreateProcessA` | `0x0051D1C8` | **3** | **0** | 0+0 | `0x47824d` `0x4badf4` `0x4bafa8` | shims/kernel32_process.cpp:1108 | 不属 M1（自替换 / 重启路径；3 处调用，执行源已是拆壳后 exe）⇒ 本线不实现，命中即 trap |
| 2 | unimplemented（trap） | `KERNEL32.dll!CreateTimerQueueTimer` | `0x0051D214` | **0** | **1** | 0+0 | （主扫无站点；补扫有，见左列） | shims/kernel32_sync.cpp:1560 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 3 | unimplemented（trap） | `KERNEL32.dll!CreateTimerQueue` | `0x0051D21C` | **0** | **1** | 0+0 | （主扫无站点；补扫有，见左列） | shims/kernel32_sync.cpp:1558 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 4 | unimplemented（trap） | `KERNEL32.dll!FreeLibraryAndExitThread` | `0x0051D240` | **1** | **0** | 0+0 | `0x4ec824` | shims/kernel32_sync.cpp:1556 | CRT 卸载并退出线程（伪线程不执行 start routine） |
| 5 | unimplemented（trap） | `KERNEL32.dll!ExitThread` | `0x0051D25C` | **1** | **0** | 0+0 | `0x4ea315` | shims/kernel32_sync.cpp:1554 | 伪线程不执行 start routine；主线程 ExitThread 需单独裁决 |
| 6 | unimplemented（trap） | `d3d9.dll!Direct3DCreate9Ex` | `0x0051D490` | **1** | **0** | 0+0 | `0x47c95f` | shims/register_import_gaps.cpp:17 | M3 D3D9 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 7 | unimplemented（trap） | `d3dx9_43.dll!D3DXFrameFind` | `0x0051D4AC` | **1** | **0** | 0+0 | `0x479988` | shims/register_import_gaps.cpp:19 | M3 D3DX 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 8 | unimplemented（trap） | `d3dx9_43.dll!D3DXComputeNormals` | `0x0051D4B4` | **1** | **0** | 0+0 | `0x47a353` | shims/register_import_gaps.cpp:18 | M3 D3DX 簇（SCOPE §1：3D 不做 / 走 stub；不属 M1） |
| 9 | unimplemented（trap） | `KERNEL32.dll!DeleteTimerQueueTimer` | `0x0051D218` | **0** | **0** | 0+2 | （主扫无站点；补扫有，见左列） | shims/kernel32_sync.cpp:1562 | 定时器队列 = 服务线程（README §2.5 / D5）；M1 不做 |
| 10 | stub | `WINMM.dll!mciSendCommandA` | `0x0051D440` | **8** | **0** | 1+0 | `0x4041d3` `0x40420d` `0x404273` `0x404295` | shims/winmm_audio.cpp:278 | SCOPE §1 音频 no-op：mciSendCommandA 接受命令并返回成功（不打开设备、不播放） |
| 11 | stub | `ole32.dll!PropVariantClear` | `0x0051D504` | **8** | **0** | 0+0 | `0x47cd08` `0x4804ad` `0x480584` `0x4808eb` | shims/quartz_video.cpp:1414 | M2/M4：PROPVARIANT 清零（复杂类型只记一行，不冒充释放） |
| 12 | stub | `ADVAPI32.dll!RegQueryValueExA` | `0x0051D000` | **6** | **0** | 1+0 | `0x4781d5` `0x4900ac` `0x492da3` `0x492de0` | shims/advapi32_registry.cpp:115 | SCOPE §1 注册表整体 no-op：RegQueryValueExA 恒返回 ERROR_FILE_NOT_FOUND(2)，调用方回落默认值 |
| 13 | stub | `WINMM.dll!mciGetErrorStringA` | `0x0051D43C` | **6** | **0** | 0+0 | `0x404220` `0x4042f2` `0x4043eb` `0x404492` | shims/winmm_audio.cpp:282 | SCOPE §1 音频 no-op：mciGetErrorStringA 返回 FALSE（没有错误串） |
| 14 | stub | `OLEAUT32.dll!#7` | `0x0051D310` | **5** | **0** | 2+0 | `0x4077a9` `0x4077b0` `0x4077c1` `0x407a84` | shims/quartz_video.cpp:1416 | M2/M4：oleaut32 序号 7 = SysStringLen（按 BSTR 头读长度） |
| 15 | stub | `WINMM.dll!joyGetPosEx` | `0x0051D45C` | **5** | **0** | 0+0 | `0x476f78` `0x47733d` `0x4774c7` `0x47754d` | shims/winmm_joystick.cpp:41 | SCOPE §1 摇杆永久不做：joyGetPosEx 返回 JOYERR_UNPLUGGED(167) |
| 16 | stub | `ADVAPI32.dll!RegCreateKeyExA` | `0x0051D010` | **3** | **0** | 0+0 | `0x478186` `0x49006e` `0x490697` | shims/advapi32_registry.cpp:119 | SCOPE §1 注册表整体 no-op：RegCreateKeyExA 返回成功 + 假句柄（不写真实注册表） |
| 17 | stub | `MF.dll!MFGetService` | `0x0051D2D4` | **3** | **0** | 0+0 | `0x481864` `0x4859b1` `0x485a3b` | shims/mf_video.cpp:124 | SCOPE §1 视频延期：MFGetService 返回 E_FAIL + 空输出 |
| 18 | stub | `OLEAUT32.dll!#8` | `0x0051D30C` | **3** | **0** | 0+0 | `0x40776d` `0x407a4f` `0x49820b` | shims/quartz_video.cpp:1418 | M2/M4：oleaut32 序号 8 = VariantInit（16 字节清零） |
| 19 | stub | `OLEAUT32.dll!#9` | `0x0051D314` | **3** | **0** | 0+0 | `0x407856` `0x407ad2` `0x4982ab` | shims/quartz_video.cpp:1420 | M2/M4：oleaut32 序号 9 = VariantClear（简单清零；复杂类型留日志） |
| 20 | stub | `USER32.dll!SetMenu` | `0x0051D3EC` | **3** | **0** | 0+0 | `0x414111` `0x41421a` `0x43aeed` | shims/user32_menu.cpp:281 | SCOPE §1 菜单整体 no-op：SetMenu 返回 TRUE（没有 Win32 菜单栏） |
| 21 | stub | `USER32.dll!LoadMenuA` | `0x0051D3F0` | **3** | **0** | 0+0 | `0x41420a` `0x4b9e1b` `0x4ba523` | shims/user32_menu.cpp:279 | SCOPE §1 菜单整体 no-op：LoadMenuA 返回非空假句柄（不解析菜单资源） |
| 22 | stub | `USER32.dll!DrawMenuBar` | `0x0051D3F4` | **3** | **0** | 0+0 | `0x414239` `0x4b9a35` `0x4bb0fe` | shims/user32_menu.cpp:299 | SCOPE §1 菜单整体 no-op：DrawMenuBar 返回 TRUE（没有菜单栏可重画） |
| 23 | stub | `WINMM.dll!mciSendStringA` | `0x0051D468` | **3** | **0** | 0+0 | `0x485dbb` `0x485dde` `0x485e07` | shims/winmm_audio.cpp:280 | SCOPE §1 音频 no-op：mciSendStringA 接受命令并返回成功、返回串为空 |
| 24 | stub | `ADVAPI32.dll!RegSetValueExA` | `0x0051D00C` | **2** | **0** | 1+0 | `0x490735` `0x49074e` `0x490769` | shims/advapi32_registry.cpp:117 | SCOPE §1 注册表整体 no-op：RegSetValueExA 返回成功但不落盘 |
| 25 | stub | `ADVAPI32.dll!RegOpenKeyExA` | `0x0051D004` | **2** | **0** | 0+0 | `0x4913b1` `0x492d90` | shims/advapi32_registry.cpp:113 | SCOPE §1 注册表整体 no-op：RegOpenKeyExA 返回 ERROR_SUCCESS + 非空假句柄（不读真实注册表） |
| 26 | stub | `ADVAPI32.dll!RegEnumValueA` | `0x0051D008` | **2** | **0** | 0+0 | `0x491402` `0x491529` | shims/advapi32_registry.cpp:121 | SCOPE §1 注册表整体 no-op：RegEnumValueA 恒返回 ERROR_NO_MORE_ITEMS(259)（空枚举） |
| 27 | stub | `MF.dll!MFCreateTopologyNode` | `0x0051D2D0` | **2** | **0** | 0+0 | `0x4807c5` `0x483b11` | shims/mf_video.cpp:120 | SCOPE §1 视频延期：MFCreateTopologyNode 返回 E_FAIL + 空输出 |
| 28 | stub | `MFPlat.DLL!MFCreateAttributes` | `0x0051D2F8` | **2** | **0** | 0+0 | `0x47ae0a` `0x47b606` | shims/mf_video.cpp:104 | SCOPE §1 视频 / 媒体延期：MFCreateAttributes 返回 E_FAIL + 空输出（⛔ 不返回假 COM 对象） |
| 29 | stub | `MFPlat.DLL!MFCreateMediaType` | `0x0051D304` | **2** | **0** | 0+0 | `0x47ce6f` `0x47d094` | shims/mf_video.cpp:106 | SCOPE §1 视频 / 媒体延期：MFCreateMediaType 返回 E_FAIL + 空输出 |
| 30 | stub | `USER32.dll!GetSystemMenu` | `0x0051D354` | **2** | **0** | 0+0 | `0x4b98c2` `0x4b9918` | shims/user32_menu.cpp:293 | SCOPE §1 菜单整体 no-op：GetSystemMenu 返回非空假句柄（不建真系统菜单） |
| 31 | stub | `WINMM.dll!mixerClose` | `0x0051D444` | **2** | **0** | 0+0 | `0x4046db` `0x404759` | shims/winmm_audio.cpp:286 | SCOPE §1 音频 no-op：mixerClose 返回成功 |
| 32 | stub | `WINMM.dll!mixerSetControlDetails` | `0x0051D448` | **2** | **0** | 0+0 | `0x4046d1` `0x40474f` | shims/winmm_audio.cpp:288 | SCOPE §1 音频 no-op：mixerSetControlDetails 接受音量 / 控制设置但不作用于宿主 |
| 33 | stub | `WINMM.dll!mixerOpen` | `0x0051D44C` | **2** | **0** | 0+0 | `0x404647` `0x40473f` | shims/winmm_audio.cpp:284 | SCOPE §1 音频 no-op：mixerOpen 返回成功 + 非空假句柄 |
| 34 | stub | `EVR.dll!MFCreateVideoSampleFromSurface` | `0x0051D018` | **1** | **0** | 0+0 | `0x47cbb4` | shims/mf_video.cpp:128 | SCOPE §1 视频延期：MFCreateVideoSampleFromSurface 返回 E_FAIL + 空输出 |
| 35 | stub（条件 trap：hIMC!=0） | `IMM32.dll!ImmAssociateContext` | `0x0051D080` | **1** | **0** | 0+0 | `0x4bb0c4` | shims/shell32.cpp:167 | SCOPE §1：IME 不做（真机可能在存档界面弹输入对话框）⇒ hIMC==0 摘除返回 NULL；hIMC!=0 硬 trap（2026-11-13 用户裁决：先拒绝，发现调用到了再说） |
| 36 | stub | `MF.dll!MFCreateVideoRendererActivate` | `0x0051D2D8` | **1** | **0** | 0+0 | `0x483bc0` | shims/mf_video.cpp:122 | SCOPE §1 视频延期：MFCreateVideoRendererActivate 返回 E_FAIL + 空输出 |
| 37 | stub | `MF.dll!MFCreateAudioRendererActivate` | `0x0051D2DC` | **1** | **0** | 0+0 | `0x483b80` | shims/mf_video.cpp:112 | SCOPE §1 音频 / 视频延期：MFCreateAudioRendererActivate 返回 E_FAIL + 空输出 |
| 38 | stub | `MF.dll!MFCreateTopology` | `0x0051D2E0` | **1** | **0** | 0+0 | `0x4849b6` | shims/mf_video.cpp:118 | SCOPE §1 视频延期：MFCreateTopology 返回 E_FAIL + 空输出 |
| 39 | stub | `MF.dll!MFCreateMediaSession` | `0x0051D2E4` | **1** | **0** | 0+0 | `0x484800` | shims/mf_video.cpp:114 | SCOPE §1 视频延期：MFCreateMediaSession 返回 E_FAIL + 空输出 |
| 40 | stub | `MF.dll!MFCreateSourceResolver` | `0x0051D2E8` | **1** | **0** | 0+0 | `0x48491c` | shims/mf_video.cpp:116 | SCOPE §1 视频延期：MFCreateSourceResolver 返回 E_FAIL + 空输出 |
| 41 | stub | `MFPlat.DLL!MFInvokeCallback` | `0x0051D2F0` | **1** | **0** | 0+0 | `0x47b334` | shims/mf_video.cpp:102 | SCOPE §1 视频 / 媒体延期：MFInvokeCallback 返回 S_OK（没有异步结果） |
| 42 | stub | `MFPlat.DLL!MFCreateAsyncResult` | `0x0051D2F4` | **1** | **0** | 0+0 | `0x47b188` | shims/mf_video.cpp:108 | SCOPE §1 视频 / 媒体延期：MFCreateAsyncResult 返回 E_FAIL + 空输出 |
| 43 | stub | `MFPlat.DLL!MFShutdown` | `0x0051D2FC` | **1** | **0** | 0+0 | `0x485438` | shims/mf_video.cpp:100 | SCOPE §1 视频 / 媒体延期：MFShutdown 返回 S_OK |
| 44 | stub | `MFPlat.DLL!MFStartup` | `0x0051D300` | **1** | **0** | 0+0 | `0x480424` | shims/mf_video.cpp:98 | SCOPE §1 视频 / 媒体延期：MFStartup 返回 S_OK（不初始化真实媒体栈） |
| 45 | stub | `USER32.dll!RemoveMenu` | `0x0051D358` | **1** | **0** | 0+0 | `0x4b98d0` | shims/user32_menu.cpp:295 | SCOPE §1 菜单整体 no-op：RemoveMenu 返回 TRUE（假菜单没有项可删） |
| 46 | stub | `USER32.dll!GetMenu` | `0x0051D364` | **1** | **0** | 0+0 | `0x4bb0ed` | shims/user32_menu.cpp:289 | SCOPE §1 菜单整体 no-op：GetMenu 返回窗口的菜单句柄（没有菜单 = 0，Win32 真值） |
| 47 | stub | `USER32.dll!GetSubMenu` | `0x0051D388` | **1** | **0** | 0+0 | `0x4b9e6f` | shims/user32_menu.cpp:291 | SCOPE §1 菜单整体 no-op：GetSubMenu 返回 NULL（假菜单没有子菜单项） |
| 48 | stub | `USER32.dll!TrackPopupMenu` | `0x0051D38C` | **1** | **0** | 0+0 | `0x4b9e76` | shims/user32_menu.cpp:283 | SCOPE §1 菜单整体 no-op：TrackPopupMenu 立即返回 0（不阻塞） |
| 49 | stub | `USER32.dll!DestroyMenu` | `0x0051D390` | **1** | **0** | 0+0 | `0x4b9e7d` | shims/user32_menu.cpp:297 | SCOPE §1 菜单整体 no-op：DestroyMenu 返回 TRUE（假句柄，没有资源要释放） |
| 50 | stub | `WINMM.dll!joyGetDevCapsA` | `0x0051D460` | **1** | **0** | 0+0 | `0x476eaf` | shims/winmm_joystick.cpp:39 | SCOPE §1 摇杆永久不做：joyGetDevCapsA 返回 MMSYSERR_NODRIVER(6) |
| 51 | stub | `WINMM.dll!joyGetNumDevs` | `0x0051D464` | **1** | **0** | 0+0 | `0x476e8b` | shims/winmm_joystick.cpp:37 | SCOPE §1 摇杆永久不做：joyGetNumDevs 返回 0（系统里没有摇杆） |
| 52 | stub | `dxva2.dll!DXVA2CreateDirect3DDeviceManager9` | `0x0051D4E8` | **1** | **0** | 0+0 | `0x47c9b6` | shims/mf_video.cpp:130 | SCOPE §1 视频延期：DXVA2CreateDirect3DDeviceManager9 返回 E_FAIL + 空输出 |

**合计**：52 条显式缺口（43 stub + 9 unimplemented），**52 条全部有静态引用**（49 条在主扫、3 条定时器队列只在补扫）。

**读法（不是 bug 的那些）**：

- 音频 / 摇杆 / 菜单 / 注册表 / 视频（MF·MFPlat·EVR·dxva2）/ IME —— 都是 `SCOPE §1` 点名的**有意偏差**，`addStub` 有 reason、`overrides.json` 里 kind=`noop`。⛔ 不要把它们当"漏了"。
- D3D9Ex / D3DXComputeNormals / D3DXFrameFind —— SCOPE §1「3D 不做」，但它们是 **trap** 不是 noop：真被调到就停。三者各有 1 个主扫站点，都在 3D 资源加载 / 网格路径上（`0x47C95F` / `0x47A353` / `0x479988`）。
- `CreateProcessA` 是站点最多的 trap（3 个），但理由写明是**自替换 / 重启路径**；正常一局是否走到，本轮没有证明（见 §5）。
- 定时器队列三兄弟（`CreateTimerQueue` / `CreateTimerQueueTimer` / `DeleteTimerQueueTimer`）**不是死导入**：补扫分别在 `0x4EF4D7` / `0x4EF9ED` / `0x4EF669`+`0x4EF70B` 找到引用，且那段代码像"启动时建定时器队列"的初始化路径（`call [CreateTimerQueue]` → 存全局 `a3 58 e4 55 00`）。它们排进 trap 前列的理由是"命中即停"，不是"次数多"。

## 4. 动态导入（`GetProcAddress`）

**扫法**：`.lst` 里 `call GetProcAddress` 19 条 + `call reg ; GetProcAddress` 12 条 = **31 个站点**；对每个站点回扫 60 条指令内的 `push offset aXxx`，把 `aXxx` 用 `.data` 的 `aXxx db '…',0` 解析成字符串。解出 **25 个不同的 `module!name`**，另 2 个站点解不出（§5）。

**host 侧判据**：`GetProcAddress` 的实现是"模块句柄 → 模块 key → **shim 注册表** `find(key,name)`"，找不到就 `0 + ERROR_PROC_NOT_FOUND(127)`（`src/shims/kernel32_process.cpp:923-1000`）；"这个 OS 本来就没有"由 `kAbsentExports` 单独点名（`src/shims/dynamic_exports.cpp:24-45`），日志区分两种"没有"。⛔ 不在表里也没登记的名字 = 静默回落 0。

| `.lst` 站点 EA | 解出的 `module!name` | host 现状 | 证据 |
|---|---|---|---|
| `0x407B5F`/`0x407B64` | `user32!RegisterTouchWindow` | 缺席表（真机 NULL+127） | `shims/dynamic_exports.cpp:27` |
| `0x407B90`/`0x407B95` | `user32!UnregisterTouchWindow` | 缺席表 | `:28` |
| `0x4088BF`/`0x4088D0`、`0x408B1F`/`0x408B30`、`0x409B1F`/`0x409B30`、`0x43520F`/`0x435220`、`0x4901C1`/`0x4901D2` | `shell32!SHGetFolderPathA`（5 站） | **已登记实现** | `shims/shell32.cpp:163` |
| `0x415A61`/`0x415A7C` | `kernel32!IsDebuggerPresent` | **已登记实现**（同时也是静态导入） | `shims/kernel32_process.cpp:1091` |
| `0x418161`/`0x418166` | `user32!SetGestureConfig` | 缺席表 | `:29` |
| `0x43AE32`/`0x43AE73` | `ddraw!DirectDrawCreate` | **已登记实现**（非 IAT） | `shims/ddraw.cpp:889` |
| `0x452F31`/`0x452F4E` | `dwmapi!DwmIsCompositionEnabled` | 模块不在可装载表 ⇒ `LoadLibraryA` 先返回 0，`GetProcAddress` **根本不执行** | `shims/kernel32_process.cpp:300-306`（无 dwmapi）+ `.lst:0x452F41` 的判空 |
| `0x452F63`/`0x452F69` | `dwmapi!DwmEnableComposition` | 同上 | 同上 |
| `0x477BD2`/`0x477BD7` | `user32!GetTouchInputInfo` | 缺席表 | `:30` |
| `0x477D29`/`0x477D2E` | `user32!GetGestureInfo` | 缺席表 | `:31` |
| `0x48E765`…`0x48E7A2` | `agerc!_GetInstance@0` | **已登记**（stub） | `shims/kernel32_agerc.cpp:484` |
| `0x48E765`…`0x48E7B4` | `agerc!_ShowDialog@12` | **已登记实现** | `:488` |
| `0x48E765`…`0x48E7C6` | `agerc!_OperateMenu@16` | **已登记**（stub） | `:489` |
| `0x4B5C64`/`0x4B5C9F` | `dsound!DirectSoundCreate` | **已登记实现**（非 IAT） | `shims/dsound.cpp:1481` |
| `0x4B9AB5` | `user32!CloseGestureInfoHandle` | 缺席表 | `:32` |
| `0x4B9F2E` | `user32!CloseTouchInputHandle` | 缺席表 | `:33` |
| `0x4BB450` | `kernel32!SetThreadExecutionState` | 缺席表 | `:43` |
| `0x4BB47C` | `comctl32!_TrackMouseEvent` | 缺席表 | `:40` |
| `0x4D6138`/`0x4D613E` | `oleaut32!LoadRegTypeLib` | **已实现**：`TYPE_E_LIBNOTREGISTERED(0x8002801D)` + 空输出 + 日志 | `quartz_video.cpp` 注册；2026-12-03 |
| `0x4D615B`/`0x4D6161` | `oleaut32!LoadTypeLib` | **已实现**：同上；`0x4D6167` 失败分支按显式失败走 | `quartz_video.cpp` 注册；2026-12-03 |
| `0x50811D`/`0x508123` | `user32!MessageBoxW` | **已实现**：UTF-16 有界读取 + MessageBoxA 的闸/spec/presenter；headless 返回默认键值 | `user32_window.cpp` 注册；2026-12-03 |
| `0x508136`/`0x508141` | `user32!GetActiveWindow` | **已实现**：有主窗口 ⇒ primaryWindow；无 ⇒ 0 | 同上 |
| `0x508146`/`0x508151` | `user32!GetLastActivePopup` | **已实现**：同 GetActiveWindow；本线无 popup | 同上 |
| `0x508156`/`0x508161` | `user32!GetUserObjectInformationW` | **已实现**：任意句柄 ⇒ 0 + `ERROR_INVALID_HANDLE(6)`，不写 pvInfo/长度 | 同上 |
| `0x50816F`/`0x508175` | `user32!GetProcessWindowStation` | **已实现**：headless 无 station ⇒ 0 + 6 | 同上 |
| `0x422AEE`/`0x422AF0` | **【待核】** proc 名来自 `sub_41B640` 的返回值（见 §5） | 无法判定 | —— |
| `0x42FFAF`/`0x42FFB1` | **【待核】** 同上 | 无法判定 | —— |

**结论**：

- **25 个可解名 + 2 个待核 = 27 个不同动态名 / 31 个站点**。与 `call-sites-iat.md` §1 的"25 处"对不上：本轮的硬读数是 19 直呼 + 12 `call reg` = 31 站；若按"可解出的名字数"算恰好是 25——两种口径都写在上面，供父级取用【已核（站点数）/ 待核（§1 的 25 是哪种口径）】。
- **9 个名字走"缺席表"**（触摸 / 手势 7 + `_TrackMouseEvent` + `SetThreadExecutionState`）——这是**有意**的"XP 没有它"，不是漏。
- **7 个名字已补成显式 shim**（2026-12-03；headless 真值或明确失败，不再静默 127）：
  `oleaut32!LoadTypeLib` / `LoadRegTypeLib`、`user32!MessageBoxW` / `GetActiveWindow` / `GetLastActivePopup` /
  `GetUserObjectInformationW` / `GetProcessWindowStation`；守卫 `user32-window` 第七阶段。
  ⚠ 后 5 个挤在同一段（`0x507Fxx-0x5082xx`），用途是**异常 / 致命错误报告**（弹框前拿窗口站 / 活动窗口）；返回 0 只会让那段报告降级，不影响正常帧。前 2 个是 OLE 类型库加载，引擎会走 `GetLastError` 失败分支（`0x4D6167`）——**语义影响待核**。
- `dwmapi` 两个名字**不是缺口**：模块不在 `kLoadableModules` ⇒ `LoadLibraryA` 先失败（`.lst:0x452F41` 判空即返回），与"XP 没有 dwmapi"自洽。

## 5. 待核

1. **两个解不出的动态 proc 名**：`0x422AF0`、`0x42FFB1`。名字来自 `sub_41B640`（`__thiscall`，把数据格式化成字符串，`.lst 0x41B640-0x41B96F`）的**返回值**，不是静态字符串；模块句柄也来自运行期（`[esi+77A58h]` / `ebx`）。⛔ 按纪律不猜：需要运行期断点或读 `sub_41B640` 的调用约定 + 上层表才能定名。
2. **可达性未证**：§3 的排序是"静态站点数（含补扫）"，不是"一局里一定会撞"。例如 `CreateProcessA` 的 3 个站点（`0x47824D` / `0x4BADF4` / `0x4BAFA8`）理由写的是自替换 / 重启路径；定时器队列三兄弟的站点在补扫区（IDA 未反汇编）。要不要把它们当 P0，取决于"这几条在正常通关路径上到不到"——本轮不做运行期验证。
3. **补扫的指令边界**：没有反汇编器 ⇒ 命中可能落在立即数 / 内嵌数据上。现有的两个独立读数（137+65=202 与 §1 的 202；主扫 1,450 与 §1 的 1,450）一致，抽样 3 处都是真指令，但**逐条核实没做**。若要做，得用 capstone 逐字节反汇编（§1 的作者做过一次：395,548 条 + 折叠区）。
4. **7 个动态导入的语义影响**：`LoadTypeLib`/`LoadRegTypeLib` 现在明确失败；5 个错误报告 API 有 headless 真值。⛔ 仍需一次带 `--report` 的 run 看它们在真实异常/报错路径上是否被走到（日志不再是 127）。
5. **`ImmAssociateContext` 的 hIMC!=0 分支**：静态只有 1 个站点（`0x4BB0C4`，启动路径、hIMC==0 那一臂），hIMC!=0 的调用点在本语料里**没有**找到（主扫 / 补扫都没有）。若将来在存档改名等 UI 上触发，会 loud trap —— 属已知裁决（`shell32.cpp:139-155`），不是漏。
6. **`not-referenced` 2 条** = `kernel32!CreateRemoteThread` / `kernel32!_beginthreadex`（`addUnimplemented`，但不在任何 guest 模块导入表）。它们不在 IAT 里、静态不可达，只影响 `overrides.json` 的计数（11 trap = 9 导入 + 这 2 条），不是缺口。
7. **AGERC.DLL 的 30 条 bare 导入**（`node tools/lift.mjs --report` 的 `bareUnexecuted`：`user32!CreateDialogParamA` / `SetWindowTextA` / `GetDlgItemTextA` 等）。它们属 `executed=false` 模块，**不在本轴**（AGE.EXE IAT）。注：模拟器只对 AGE.EXE 跑一次 `ShimRegistry::bind`（`src/runtime/machine.cpp:534`、`src/aot/aot_host.cpp:261`），AGERC 的导出由 host thunk / 真实导出表拦截；若哪天 AGERC 自己的代码被执行，这 30 条会变成真正的 bind-only 面——先记在这里，不扩写。
8. **`call reg` 的可证来源只认 IDA 注释**（323 条）。理论上还有"must 分析能证、但 IDA 没注释"的站点（`call-sites-iat.md` §4 那套 8 寄存器格尚未实现）；本轮数到 **323**，与 §2 的 317 差 6 条——没有逐条复算那 6 条是 IDA 注释口径不同还是真站点，标【待核】。
9. **`timeGetTime` 的站点数**：`call-sites-iat.md` §3 写 7 个站点（热站点 `0x412496` 占 99.996%），本轮静态数到 **41**（38 直呼 + 3 `call reg`；补扫 0）。两者不矛盾的前提是"§3 的 7 = 可达 / 热站点"——本轮没有做可达性分析，不做裁定，只标口径差异【待核】。
