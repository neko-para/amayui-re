# render / math / audio 原型报告

> 注：本报告中的原型源码/测试/脚本/生成物是 2026-12-17 的临时验证资料，未入库；命令/路径仅记录当时过程。

日期：2026-12-17（Asia/Shanghai）
区域：`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/render-math-audio/`（只写了本目录；未改 corpus/docs/data/apps/tools；未提交）
目标：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（PE32 x86，imagebase 0x400000，sha256 与 `.lst` 头一致）
编译器：clang 22.1.2，target `x86_64-pc-windows-msvc`，`-std=c++17 -O2 -ffp-contract=off`

## 0. 结论摘要

- 方案 §1.1–§1.8 的低层 C++ 形态对这四个函数（含 4CF190 的 helper 4CF130）**全部可行**：成功编译、运行、测试（100 checks / 0 failures）。
- **没有发现“必须改策略”的反证**。x87 栈在本区全部可 SSA 化为局部 `double`，不需要 per-thread x87 栈/状态；`fcos/fpatan` 用宿主 `cos/atan2`；`fnstsw + test + jcc` 的比较分支可按 C0/C2/C3 精确折叠成条件；`fnstcw/or 0C00/fldcw/fistp` 截断序列可降成纯 helper（丢弃控制字状态）；MMX 用 `__m64` + `_m_*` 内建在 clang 22 x64 编译通过（实际 codegen 落到 XMM，仍发一条 `emms`）。
- 需要**细化/登记**的点见 §7；最关键的 3 条：
  1. **EA 0x4CF190**：IDA 标为 `void`，但唯一调用点 `0x4CDC56` 之后紧跟 `0x4CDC5B fstp [ebp-8]` —— 真实返回值是 ST(0) 的双精度值（本报告按 `double` 建模并验证）。函数签名必须从调用点/返回约定验证，不能只信反编译的 `void`。
  2. **EA 0x4B5A30 的 0x4B5A5D `jns`**：它紧跟 `fild`，但 `fild` 不改 EFLAGS —— SF 来自更早的 `0x4B5A53 test eax,eax`。翻译器必须让 EFLAGS 跨 `mov`/x87 指令做 SSA/活跃性，不能假设比较与分支相邻。
  3. **EA 0x4B5A30 的 x87 80→double 偏差可观测**：v=0xCB5C7427、arg=0x3E7D1BFB 时，lifted(double) 低 32 位 0xC4AF5852 vs x87 80 位精确截断低 32 位 0xC4AF5851（差 1）。EA 0x4C8D00 与高精度参考的最大绝对误差 8.3e-17（`|result|>=0.01` 时最大 15.9 ULP，接近 0 的抵消区相对误差放大）。这些偏差必须按显式裁决登记。

## 1. 选取的函数与证据

| 函数 | EA 区间 | 指令数（本区按 `.lst` 重数） | 代表形态 | 生成方式 |
|---|---|---:|---|---|
| `sub_4C8D00` | 0x4C8D00–0x4C8D3B | **28** | x87 栈 SSA、`fcos`、`fnstsw/test ah,5/jp`、`fsubrp`、st0 返回 | 手写（逐条转写） |
| `sub_44AD70` | 0x44AD70–0x44AF5C | **167** | 31 条 MMX（movq 10、pand 4、por 3、pmullw 3、psraw 3、psrlw 2、psllw 2、pcmpeqw 1、paddw 1、pandn 1、emms 1）+ `rep movsd` 1；arena 指针/几何运算 | 手写（逐条转写） |
| `sub_4B5A30` | 0x4B5A30–0x4B5A93 | **34** | 虚调用 + `fild`→`jns/fadd 2^32`→`fimul`、`fnstcw/or 0C00/fldcw/fistp qword`、恢复 CW | 手写（逐条转写） |
| `sub_4CF190`（+ helper `sub_4CF130`） | 0x4CF190–0x4CF1BA（helper 0x4CF130–0x4CF18E，**41** 条） | **17** | 两次 `fpatan` + 直接调用 helper；helper 内 `fcom/fnstsw` 比较与 ±2π 循环 | 手写（逐条转写） |

- 指令数与 MMX 统计由本区脚本重数（读 `.lst`）：`sub_4C8D00` 28、`sub_44AD70` 167、`sub_4B5A30` 34、`sub_4CF130` 41、`sub_4CF190` 17；`sub_44AD70` 的 MMX 条数 = 31（含 `emms`）。
- 语义标签（Live2D/D3DX/音频）沿用 review 线索，**未由本区证明**；本区只按指令/调用形态做。
- 生成方式为**手写逐指令转写**（不是自动翻译）：`lifted.cpp` 每个函数内按 EA 注释逐条对照 `.lst` 行；`extract-disasm.ps1` 可复跑提取证据到 `disasm-ref.txt`。`.c` 只用于确认调用关系线索，未作为语义依据；常量全部取自 PE 字节（`node tools/disasm.mjs --at --ea ... --bytes`）。
- 从 PE 读取并实际用到的常量（seed 进 arena 后由 lifted 代码读取）：
  - 0x52EE4C = `0x40490E56` = **3.1415f**（3.1414999961853027，**不是** π；乘法常量用错会改变 4C8D00 的结果）；
  - 0x52928C = 0.5f；0x51FB50 = 1000.0；0x51FB58 = 4294967296.0（2^32）；0x526A80 = π；0x52F1C0 = 2π；0x52F1C8 = −π。
- 关键 `.lst` 摘录（完整见 `disasm-ref.txt`）：
  - 4C8D00：`fldz; fld [arg]; fcom st(1); fnstsw ax; test ah,5; jp ...; fstp st; ...; fld1; fcom st(1); fnstsw ax; test ah,5; jp ...; ...; fmul flt_52EE4C; fcos; fld flt_52928C; fmul st(1),st; fsubrp st(1),st`（`.lst` 323270–323301）。
  - 44AD70：`movq mm0,[var_24]`、`pcmpeqw mm5,mm7`、`pand`、`pmullw`、`psrlw`、`psraw`、`psllw`、`por`、`paddw`、`pandn`、`movq [edi],mm5`、`emms`（`.lst` 114595–114643）。
  - 4B5A30：`test eax,eax; jz; mov [var_4],eax; fild [var_4]; jns; fadd dbl_51FB58; fimul [arg_0]; fnstcw [arg_0+2]; movzx; or eax,0C00h; fdiv dbl_51FB50; fldcw [var_4]; fistp qword [ebp-8]; mov eax,[ebp-8]; mov [esi+246Ch],eax; fldcw [arg_0+2]`（`.lst` 287778–287793）。
  - 4CF190：`fld [eax+4]; fld [eax]; fpatan; fstp ...; fld [eax+4]; fld [eax]; fpatan; fstp ...; call sub_4CF130`（`.lst` 335441–335452）。
  - 唯一调用方：4B5A30 ← 0x4B6063；44AD70 ← 0x450E75；4C8D00 ← 4BDBBC / 4BDBFB / 4BDDD0 / 4BDE23 / 4C009F / 4C00D9；4CF190 ← 0x4CDC56。

## 2. 最小 runtime

文件：`runtime.h` / `runtime.cpp`。

- **4G arena**：`VirtualAlloc(0x100000000, 4 GiB, MEM_RESERVE)`，前 8 MiB `MEM_COMMIT`；实测 `arena base = 0x0000000100000000`、`low32 = 0x00000000`、`4g_aligned = yes`（`run.out` 第 1 行）。`gptr(handle) = base + handle`，所以 guest EA 就是 handle（低 32 位）。
- **PE 装载**：解析 PE32 section，把目标 PE 的 section 按 VA（imagebase 0x400000）拷进 arena；lifted 代码读常量就是读 arena 里的真实 PE 字节（`PE mapped: ... imagebase=0x00400000 sections=8`）。
- **宿主栈**：保持 OS 宿主栈；只有 guest 可见的取址对象才放 arena（本区 44AD70/4B5A30/4CF190 的指针参数、vtable、输出缓冲都是 arena handle；局部数组/标量用宿主局部变量/SSA）。
- **host ABI 签名**（本原型所用 lowering：栈参数→host 参数，`thiscall` 的 ECX→第一个参数，st0 返回→double 返回；无 guest ESP/EBP、无 callee 清栈语义）：
  - `double sub_4C8D00(float)`（guest cdecl，float 参数在栈，返回 long double/st0 → host double）
  - `void sub_44AD70(g32 self, g32 arg0, g32 arg4, g32 arg8, g32 argC, i32 arg10, g32 arg14)`（guest thiscall，retn 18h；EAX 残留返回值无调用方使用，建模为 void）
  - `void sub_4B5A30(g32 self, i32 arg0)`（thiscall，retn 4）
  - `double sub_4CF130(double, double)`
  - `double sub_4CF190(g32 pa, g32 pb)`（调用点 `0x4CDC5B fstp` 消费 ST(0)）
- **函数地址表**：`register_fn(ea, sig, fn)` + `lookup_fn`；`call_ea_this_u32(ea, self)` 检查签名标签 `"u32(g32 this)"`，查不到或不匹配就 `proto_abort`（不是入口派发表；只用于 guest 函数指针/vtable 间接调用，对应 §1.5）。4B5A30 的 `call edx`（vtable +0x1C）走这里。
- **x87 状态**：本区所有 x87 值都是 C++ 局部 `double` SSA；`runtime.h` 只保留纯 helper：
  - `x87_fcom(a,b)` → C0/C2/C3；`x87_fnstsw_ah` 组成 AH；
  - `x87_test5_jp/jnp`（`test ah,5; jp/jnp`）与 `x87_test41_jz`（`test ah,41h; jz`）按 PF/ZF 定义实现；
  - `x87_fcos`→`std::cos`、`x87_fpatan(y,x)`→`std::atan2(y,x)`；
  - `x87_fistp_qword_trunc`：默认 masked、RC=11（向零截断）；NaN/越界返回整数不定值 `0x8000000000000000`。
  - **没有 per-thread x87/控制字状态**（本区形态不需要；也未使用 `fenv`/MXCSR）。
- **FP 编译选项**：`-ffp-contract=off`（显式禁用 FMA 收缩），未用 `-ffast-math`；宿主 `long double` 在 win32 就是 8 字节，未用于表示 guest 值。
- **MMX**：`lifted.cpp` include `<mmintrin.h>`，用 `__m64` + `_m_pmullw/_m_pand/_m_pandn/_m_por/_m_paddw/_m_psrlwi/_m_psllwi/_m_psrawi/_m_pcmpeqw/_m_empty`；`movq` 内存操作数用 `memcpy` 的 `ld64/st64` 做。

## 3. 编译 / 运行（可复跑）

```powershell
cd E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\render-math-audio
powershell -ExecutionPolicy Bypass -File .\build.ps1
# 等价直接命令：
# clang++ -std=c++17 -O2 -ffp-contract=off -D_CRT_SECURE_NO_WARNINGS runtime.cpp lifted.cpp tests.cpp -o render-math-audio.exe
powershell -ExecutionPolicy Bypass -File .\run.ps1
# run.ps1 = 运行 render-math-audio.exe，然后 python verify_precision.py
powershell -ExecutionPolicy Bypass -File .\extract-disasm.ps1   # 重建 disasm-ref.txt
```

实际读数的关键行（完整输出见 `run.out`）：

```
built render-math-audio.exe
arena base = 0x0000000100000000  low32 = 0x00000000  4g_aligned = yes  committed = 0x800000
PE mapped: ..\..\..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE imagebase=0x00400000 sections=8
check .data: 0x52EE4C=40490e56 0x52928C=3f000000 0x51FB50=1000.0 0x51FB58=4294967296.0 0x526A80=3.1415926535897931
...
==== 100 checks, 0 failures ====
rows=1034
max |lifted - highprecision| = 8.305e-17
max ULP distance (|result|>=0.01) = 15.879 ULP
```

`run.ps1` 退出码 0。codegen 检查：

```powershell
clang++ -std=c++17 -O2 -ffp-contract=off -S lifted.cpp -o lifted.s
Select-String -Path lifted.s -Pattern "\bemms\b|\bmm[0-7]\b|\bfld\b|\bfstp\b|\bfistp\b|\bfcom\b|\bfnstsw\b|\bfldcw\b|\bfnstcw\b"
```

读数：仅 1 条匹配 `emms`（来自 `_m_empty()`）；`%mm0..7` 计数 0；无任何 x87 指令。`sub_44AD70` 的 64-bit 域运算被 clang 降到 `pand/por/pandn/pmullw...` 的 XMM 形式（`.s` 可见 `movdqa %xmm2, %xmm7; pand %xmm5, %xmm7; ... movq %xmm5,(%rbx,%r14)`）。

## 4. 验证断言与读数（期望 vs 实际）

### 4.1 `sub_4C8D00`（EA 0x4C8D00）

语义：`x<0 → 0`；`x>1 → 1`；`0<=x<=1 → 0.5 - 0.5*cos(x * 3.1415f)`；NaN 走 cos 路径 → NaN。

| 输入 | 期望 | 实测 |
|---|---|---|
| x=-1, -0, -1e30 | 0.0（精确） | 0（通过） |
| x=2, 1.5, +inf | 1.0（精确） | 1（通过） |
| x=-inf | 0.0 | 0（通过） |
| x=NaN | NaN | NaN（通过） |
| x=1.0f | 走 cos 路径（严格 `>1` 才 clamp） | 0.99999999785365135 ≠ 1（通过） |
| x=nextafter(1,2) | 1.0 | 1（通过） |
| grid 0..1（1025 点）+9 额外点 vs 宿主 cos 参考 | 误差 0 | 最大差 0（同一 double 算式；参考为 0.5-0.5*cos(x*(double)3.1415f)） |

- 高精度（`verify_precision.py`，80 位十进制、精确 float32 输入/常量、Taylor cos）：1034 行，最大绝对误差 **8.305e-17**；`|result|>=0.01` 时最大 **15.879 ULP**（x=0.0791015625 的 0.5-0.5cos 抵消区；x=0.966796875 处 0.748 ULP）。这就是允许的 x87 80→double + 宿主 libm 的偏差量级。
- 单调性：0..1 grid 非降（通过）。
- 关键点：`x=0 → 0.0` 精确；`x=0.5 → 0.49997683564888568`。

### 4.2 `sub_44AD70`（EA 0x44AD70）

独立参考 = 把 MMX 算法用标量 16-bit lane 重写的 `run_case_44`（无 intrinsics；见 `tests.cpp`），并构造了 4 组输入（含 key 命中的 lane、负 scale、0/256/300 的 s、`arg4[1]`/`argC[1]` 非零偏移）。输出区按字节全量比对，且哨兵 0xA5 校验“没有写到区外”。

| case | 参数 | 结果 |
|---|---|---|
| A | s=200, IW=8, IH=3, key=0x7E1F, B1=0x020100, B3=0x0B0600, off=0, W=0x7E66 | **MATCH**（首字 0x97EC，源 0x7FFF） |
| B | s=256, IW=5, IH=2, key=0x1234, B1=B3=0, offOut=1, offIn=1, W=0x0073 | **MATCH**（首字 0x0073；地址偏移经 arg4[1]/argC[1] 公式） |
| C | s=0, IW=4, IH=2, key=0, B3=0x0B0600, W=0 | **MATCH**（首字 0x7FDF） |
| D | s=300（负 scale，触发 psraw 符号），IW=4, IH=2, key=0xFFFF, W=0x007D | **MATCH**（首字 0x0077） |

### 4.3 `sub_4B5A30`（EA 0x4B5A30）

独立参考 = 精确整数有理数 `P = (uint64)v * (int32)arg; q = P / 1000`（C++ 截断）。理由：`fild`(+2^32) 与 `fimul int32` 的乘积 ≤63 bit，在 80-bit 尾数（64 bit）中精确；`fdiv 1000` 的 80-bit 舍入误差 < 0.0005，而精确商离整数边界最小 0.001（P 为整数）→ x87 的 `fistp` 截断必等于整数截断。

| v | arg | 期望(stored low32) | 实测 | 舍入参考 | 说明 |
|---|---|---|---|---|---|
| 1 | 2900 | 2 | 2 | 3 | 2.9：截断≠四舍五入 |
| 1 | -2900 | 0xFFFFFFFE | 0xFFFFFFFE | 0xFFFFFFFD | −2.9：截断(−2)≠四舍五入/floor(−3) |
| 1 | 2999 | 2 | 2 | 3 | 2.999 |
| 1 | 2500 | 2 | 2 | 3 | 2.5 |
| 1 | -999 | 0 | 0 | 0xFFFFFFFF | −0.999：截断 0≠floor −1 |
| 7 | 500 | 3 | 3 | 4 | 3.5 |
| 0x80000000 | 1 | 0x0020C49B | 0x0020C49B | 0x0020C49C | 无符号路径：2147483648/1000=2147483（若误当有符号会得 0xFFDF3B65） |
| 0xFFFFFFFF | 1000 | 0xFFFFFFFF | 0xFFFFFFFF | 同 | 4294967295 |
| 123456789 | 1000 | 123456789 | 同 | 同 | |
| 1 | 1000 | 1 | 1 | 同 | |
| 0xFFFFFFFF | -1000 | 1 | 1 | 同 | −4294967295 的低 32 位 |

- 早期返回路径：`[this+0x40C]==0`、`[this+0x247C]==0`、vfunc 返回 0（0x4B5A55 `jz`）均不写 `[this+0x246C]`（哨兵保持 0xA5A5A5A5）；vfunc 返回 0 时仍调用了一次 vfunc。
- `fistp` helper：2.9→2、−2.9→−2、0.999→0、−0.999→0、1e30→0x8000000000000000（越界不定值）、NaN→同；边界内 9223372036854774784.0 正常。
- **已知偏差（显式记录）**：v=0xCB5C7427、arg=0x3E7D1BFB 时，lifted(double) 低 32 位 **0xC4AF5852**，x87 80 位精确截断 **0xC4AF5851**（测试打印 `DEV-PROBE ...` 并断言两者不同）。原因是 double 的 `v*arg`（>2^53）先舍入再除 1000。**不需要改策略**，但必须作为“x87 80→double”的显式偏差登记；真实业务若出现 ~2^53 量级的乘积会有可见偏差（本区未证明实际游戏是否触发，[待核]）。

### 4.4 `sub_4CF130` / `sub_4CF190`

- `sub_4CF130(a,b) = wrap(a-b 到 [-pi,pi])`（`while d<-pi d+=2pi; while d>pi d-=2pi`；边界 `d==±pi` 不额外转）。14 组（含 ±pi、±10、±100 多圈、NaN）：与独立 host-double 循环参考最大差 **0**；`wrap(NaN,0)`/`wrap(0,NaN)` 均为 NaN。
- `sub_4CF190(a,b) = wrap(atan2(a[1],a[0]) - atan2(b[1],b[0]))`（float 指针参数，值从 arena 读取）。8 组（含四象限、单位向量、零向量 (0,0)）与 `std::atan2`+wrap 参考最大差 **0**；例：`a=(1,0), b=(0,1) → -1.5707963267948966`；`a=(0.6,0.8), b=(-0.8,0.6) → -1.5707963267948966`；`a=(0.3,-0.7), b=(0.9,0.2) → -1.3845734745958183`。
- 边界：±0/∞ 的 `fpatan` 特殊值未全面测（只测了 (0,0) → 0 与 NaN→NaN）[待核]。

## 5. 要求记录的四类形态

### 5.1 x87 栈如何处理（SSA/helper/per-thread 状态）

- 本区四个函数的所有 x87 栈值都能完全 **SSA 化为局部 `double`**：4C8D00 的 `[0,x]`/`[1,x]`/`[cos,0.5]` 是几个局部变量；4B5A30 的 `fild/fimul/fdiv` 是一条链；4CF130 的 `[2pi,-pi,d]` 可消成 `d`。
- 只有超越/比较/截断用 helper（§2）。**没有使用 per-thread x87 状态**；`fnstsw` 的 AH 由 C0/C2/C3 现场构造，比较分支直接化成 C++ 条件。
- 本区没有 `__CI*`/`__ftol2*` 这种 st0 跨函数 ABI（4CF130 返回 double，按 host double 传递；4CF190 的返回值是 st0 → 建模为 double 返回）。因此本区**不能**验证 st0 跨函数 per-thread 栈例外；那仍是别的区域的形态（review R3 的 485 调用点）。

### 5.2 MMX 的编译可验证性（clang 22 x64）

- 已实测：`clang++ -std=c++17 -O2`（默认 target x86_64-pc-windows-msvc）直接编过 `<mmintrin.h>` + `__m64` + `_m_*`；运行结果与标量参考 4 组 MATCH。
- codegen 观察：优化后 MMX 域运算落到 **XMM**（`pand/por/pandn/pmullw` 等 XMM 形式，`movq %xmm5,(...)`），`%mm0..7` 使用数 0；`_m_empty()` 仍发一条 `emms`。即：语义不依赖宿主 MMX 寄存器/x87-MMX tag 状态，`emms` 是显式保留的无害指令。
- `movq [mem]` 用 `memcpy` 的 `ld64/st64`，无对齐假设。arena 访存通过 `gptr(handle)`，并在 `tests.cpp` 以哨兵检验越界写。
- 来源形态：`sub_44AD70` 的 31 条 MMX 指令全部覆盖（4 loads + 4 reg movq + 1 store、pcmpeqw/pand/pandn/por/pmullw/psrlw/psllw/psraw/paddw/emms）。

### 5.3 控制字序列的处理

- 观察到的 4B5A30 序列（0x4B5A68–0x4B5A8C）：`fnstcw [arg_0+2] → movzx → or eax,0C00h → fdiv 1000.0 → fldcw → fistp qword → 恢复 fldcw`。`fdiv` 在 `fldcw` **之前**，即除法用默认舍入（round-to-nearest），只有 `fistp` 用 RC=11 截断。
- 降级：不模拟控制字读写，写成 `q = d/1000.0; r = x87_fistp_qword_trunc(q)`。`fnstcw`/`fldcw`/恢复三条都消失；无 per-thread CW、无 fenv。**注意** `fnstcw` 写的是 `[arg_0+2]`（栈参数槽的高半部，随后被当临时量读回）；我们把它当纯局部，不影响 arg 值（arg_0 在 `fimul` 已消费）——见 §7 第 3 条。
- 区分截断 vs 四舍五入：§4.3 的 2.9/−2.9/2.999/2.5/3.5 等都断言“截断值与 round 参考不同”；测试同时检查 lifted 与截断参考相等。

### 5.4 `fnstsw` 比较/分支形态

从 C0/C2/C3（`x87_fcom` 给出；C1=0，TOP 位被掩码掉）构造 AH，然后精确按 TEST 的 PF/ZF 计算：

| 指令模式 | 定义 | 等价条件 |
|---|---|---|
| `test ah,5; jp` | PF=1 ⇔ (ah&5) 低字节 1 的个数为偶数；ah&5 的位是 C0/C2 | `!(ST0 < ST1)`，即 ST0≥ST1 或 unordered |
| `test ah,5; jnp` | 上者的反 | 有序且 ST0<ST1 |
| `test ah,41h; jz` | (ah&0x41)==0，位是 C0/C3 | 有序且 ST0>ST1（NaN 是 C0=C2=C3=1 → 不跳） |

- 例：4C8D00 的 0x4C8D0A/0x4C8D1B 两处 `jp`；4CF130 的 0x4CF149 `test ah,41h; jz`、0x4CF15F `jnp`、0x4CF172 `jnp`、0x4CF187 `jz`。NaN 的 C0=C2=C3=1 使 4C8D00 进入 cos 路径返回 NaN、4CF130 原样返回 NaN，测试均验证。
- 以上由 Intel 定义的 x87 状态位逻辑推出并测试；**未在 32 位 x87 真机上做差分**（win32 宿主是 x64，无 x87 工具链），标 [待核-硬件]。

### 5.5 无法表达的地方

- 本区**没有**无法表达的函数/形态。
- 未做的边界：`fcos` 的 |x|≥2^63 时 C2 置位/参数归约（4C8D00 的输入被 clamp 到 [0,1]，不会进入该区间）；`fpatan` 的 ±0/∞ 特例；`tbyte` 内存操作数（本区无）；x87 异常标志/精度异常（默认 masked；`fistp` 越界按不定值，未模拟异常）。
- 宿主没有 x87 80 位临时精度，所有中间值都是 double；`libm cos/atan2` 与 x87 助手函数的误差见 §4。

## 6. 与方案条款的对应

- §1.1/§1.3：4G 对齐 base 0x100000000 实测可用；handle = EA；局部只物化需要取址/被观察的对象；无 guest ESP/EBP。**成立**。
- §1.2/§1.5：真正的 host 函数 + 直接调用（4CF190→4CF130）；vtable 间接调用走函数地址表 + 签名标签；未知目标 abort。**成立**（本区只有一个间接调用点，使用合成 EA 0x7F00001C 测试表）。
- §1.4/§1.7：x87 全 SSA double；无反证；偏差见 §7。
- §1.8：低层 C++（局部值/条件/循环/辅助 `gptr` 访存）；MMX 内建可用。**成立**。
- §1.6/线程/shim/EH：本区函数不涉及（仅 4B5A30 的无栈参数虚调用）。

## 7. 方案需细化 / 明确 / 登记（期望不改策略）

1. **签名必须从调用点验证（EA 0x4CF190）**：IDA 写 `void __cdecl sub_4CF190(float*,float*)`，但唯一 caller 在 `0x4CDC56 call` 后执行 `0x4CDC5B fstp [ebp-8]`，实际返回 ST(0)→double。生成器不能只信反编译签名；需用返回点/调用点的 st0 使用情况推导返回类（R1 F1 的落地证据）。同理 **EA 0x44AD70** 的 `__m64*` 返回类型是 EAX 残留推断，唯一 caller 0x450E75 后未使用 EAX，应建模 void。
2. **EFLAGS 跨指令活跃性（EA 0x4B5A30 0x4B5A5D `jns`）**：`fild`/`mov` 不改 EFLAGS；该 `jns` 用 0x4B5A53 `test eax,eax` 的 SF。翻译器应把 EFLAGS 当 SSA 值保留跨 x87 指令的活跃性；只匹配“前一条指令是比较”的局部模式会生成错误条件（这里对应 `(int32)v < 0` 决定是否 `+2^32`）。
3. **栈槽复用/参数槽被写（EA 0x4B5A30 0x4B5A68 `fnstcw [ebp+arg_0+2]`）**：写的是栈参数槽的高 16 位（arg_0 已在 `fimul` 消费）。把栈参数降成 host 参数/不可变局部后，这类写入必须识别为“仅局部 scratch”并丢弃；若别处有参数槽写后被读，需保留局部物化。本区按前者处理。
4. **x87 80→double 偏差登记（AGENTS §12.6）**：本区给出可复现读数（EA 0x4B5A30 0xCB5C7427×0x3E7D1BFB 低 32 位差 1；EA 0x4C8D00 最大绝对误差 8.3e-17 / 抵消区 15.9 ULP）。建议把“统一 double”写成显式裁决并在需求单/文档留痕；对 4C8D00 这类返回值接近 0 的 cos 差值函数，相对误差在抵消区会放大，但绝对误差保持 ~1e-16。
5. **宿主 FP 合同**：本区用 `-ffp-contract=off` 实测一致；建议生成代码固定 `-ffp-contract=off`（或 `/fp:precise` 等价物）、禁止宿主 `long double` 透传、禁止 fast-math（R1 A8）。
6. **控制字序列的识别规则**：本区验证了 `fnstcw; movzx; or 0C00h; fldcw; fistp qword; fldcw` 可降为“除法在默认 RC 下 + 纯截断 helper”；`fistp` 越界/NaN 的不定值（0x8000…）和“默认 masked”应作为 helper 合同写死（若将来遇到未识别 CW 使用者才改策略；AGE 的 94 条已由 review 归为同类）。
7. **MMX 的语义/状态**：本区实测 clang 22 x64 把 `__m64` intrinsics 降到 XMM、无 `%mm` 寄存器，`emms` 仍由 `_m_empty()` 发出；因此无需 per-thread MMX 状态，`emms` 可按 no-op 处理（若担心宿主编译器选择 MMX 寄存器，可继续保留 `_m_empty()`）。建议方案把 MMX 与 SSE/SSE2 一起列入“可用宿主向量内建/helper”，并明确 guest 可见的 x87/MMX 状态在函数内 SSA 化。
8. **`fnstsw` 比较形态的规则**：`test ah,5; jp/jnp` 与 `test ah,41h; jz` 是 MSVC 固定模式；本区给出 C0/C2/C3 的精确真值表（§5.4），可作为翻译器规则并配单元用例（NaN/unordered、±0）。注意 AH 含 TOP 位，但这些掩码不使用 TOP；不能把整个 AH 当语义值。

## 8. 硬反证 / 可能改策略

**未发现。** 四个函数都可按方案 §1.1–§1.8 直译；唯一需要跨函数携带的宿主值是 4CF190 的 st0 返回值（按 §1.2 的返回值类映射成 host double 即可），没有 guest 寄存器隐式状态、没有中段入口、没有 EH/线程依赖。R3 里提到的 st0 跨函数 helper 例外（`__CI*`/`__ftol2*` 485 点）不在本区，未由本区覆盖。

## 9. 未做 / 限制

- 只覆盖上述函数；`sub_4C1EA0`（615 条，fldcw 20）**未做**；其代表性截断片段与 4B5A30 的序列同型，如需可后续按同样规则切 0x4C2073–0x4C2087 片段。
- 4B5A30 的虚调用目标用合成表项（EA 0x7F00001C → `vfunc_4B5A30`）模拟；真实 vtable/被调函数未翻译。
- 44AD70 的 `rep movsd` 用 8 次 u32 arena 读取代替；语义相同（本函数只拷贝 32 字节到局部）。
- 没有在 32 位真机上对 x87 标志/比较做硬件差分；x87 语义依据 Intel 定义 + MSVC 模式。
- 未测试 x87 异常标志、精度异常、`fpatan` 的 ±0/∞、`fcos` 大参数归约。
- 没有线程/EH/shim/COM；未跑 `apps/emulator-lift` 构建或全量 ctest；未提交 git。

## 10. 交付文件

| 文件 | 内容 |
|---|---|
| `REPORT.md` | 本报告 |
| `runtime.h` / `runtime.cpp` | 4G arena、PE 装载、handle 访存、函数表+签名标签、x87 比较/截断 helper |
| `lifted.h` / `lifted.cpp` | 手写 lifted 函数（4C8D00、44AD70、4B5A30、4CF130、4CF190），逐指令 EA 注释 |
| `tests.cpp` | 100 条断言 + 独立参考 + 偏差探针；写 `out_4c8d00.csv` |
| `verify_precision.py` | 4C8D00 的高精度（80 位十进制）参考与偏差读数 |
| `build.ps1` / `run.ps1` | 编译 / 测试+精度检查的不依赖 cmake 的复跑脚本 |
| `extract-disasm.ps1` / `disasm-ref.txt` | 从 `.lst`/PE 提取本区证据的脚本与输出 |
| `run.out` | 一次完整运行输出（100 checks / 0 failures + 精度检查读数） |
| `out_4c8d00.csv` | 4C8D00 grid 输入/输出（float 位模式, double 结果）供精度脚本 |
| `lifted.s` | `clang++ -O2 -S` 的宿主汇编（验证无 x87、XMM 降级、单条 `emms`） |
