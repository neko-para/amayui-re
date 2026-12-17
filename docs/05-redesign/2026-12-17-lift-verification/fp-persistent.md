# fp-persistent — 核实报告（2026-12-17）

> 只读核实。工作树 `/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，`75ba08b7`）。
> 目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（PE32 x86；`.lst` 头 sha256 `7a7ba237…`，PE sha256 `1937f086…b134`）。
> 时间：2026-12-17（Asia/Shanghai）。平台口径：**win x64 与 macOS arm64 同等重要**。
> 本报告只写 `.tmp/redesign-verify/fp-persistent.md`；一次性脚本/产物在 `.tmp/redesign-verify/fp-persistent/`。
> 引用缩写：`OBS-20261114-14` = `docs/03-emulator/observations.md` 的浮点条目；`fp-rounding` = 同目录的 `fp-rounding.md`；`seh-bridge` = 同目录的 `seh-bridge.md`。
>
> **2026-12-17 FP 宽度更正（依据 `fp-width-audit.md`）**：47 对 `fistp` = **39 qword + 8 dword**（原写 41 int32 + 6 int64 错）；16 个 `+0.5` 站点 = **14 qword + 2 dword**（原写 12+4 错）；全部 `fistp` **52 = 40 qword + 12 dword**（展开 50 = 39 qword + 11 dword；collapsed 2 = 1 qword + 1 dword），3 个非成对全 dword；宽度只按 PE 字节（`DF /7`=qword、`DB /3`=dword），旧脚本按 `.lst` 文本 `'qword'` 判定（仅 6 行带 `qword ptr`）所致；consumer 的 32/8 位读取不能反推宽度。以下计数按此更正，结论方向不变。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| **1. 47 个 `fnstcw; or eax,0C00h; fldcw; fistp; fldcw` 序列是不是标准 C++ 强转样板？** | **[已核机器形态 / 推断源码语义] 是。** 47 个 `or eax,0C00h` 站点、47 对“临时置 RC=向零 → `fistp` → 恢复旧 CW”；分布在 **16 个业务 `sub_*` 函数**。`fistp` 宽度：**39 个 qword（int64）、8 个 dword（int32）**。全部是**向零截断**的整数转换；其中 **16 个站点**（14 个 int64 + 2 个 int32）的源码表达式先加 `0.5`，但 `+0.5` 的加法在 `fldcw` **之前**、按默认 nearest/PC=53 执行，窗口内只把 `fistp` 置于 RC=向零。**窗口内除该 `fistp` 外没有任何其他 x87/SSE/调用**（47/47 满足）；部分窗口内夹有整数指令。若按默认 nearest 执行，43 个非整数型站点会出现 1 或更多偏差（例：`(int)2.9`: 2 vs 3；`(int)(255*0.2+0.5)`: 51 vs 52；`(int)(0.5*255.0f)`: 127 vs 128），4 个 `sub_488070` 站点（`modf` 后的整数部分）正常范围内两者同值。 | 独立复建：`or sites 47 pairs 47 bad []`；宽度按 PE 字节 `width Counter({'qword': 39, 'dword': 8})`（`fp-width-audit.md`；旧 `pair-reconstruct.out` 按 `.lst` 文本给 41/6，已过期）。窗口检查：`windows.out` `TOTAL pairs 47 ... BAD []`。逐函数/EA 表见 §1.1；完整 save/or/set/fistp/restore 地址在 `fp-rounding/pair-cw.out`，本报告 Tsv 在 `pair-classification.tsv`。 |
| **2. 真正“持久”的 x87 CW/MXCSR/fenv 改动在做什么？** | **[已核] 运行期持久项只有启动时的“PC=53 + 清 FP 状态字”**：`__cinit(1)` @0x4EDB57/59 → `__fpmath` 0x4E7F38（间接槽 `[0x52FDA0]=0x4E7F38`）→ `__setdefaultprecision` 0x4F2525 → `__controlfp_s(0,0x10000,0x30000)` @0x506F28 → `__control87` 0x510D62，把 x87 CW 的 PC 设为 **53 位**（结果 0x027F）；随后 `__fpmath` 的 `fnclex` @0x4E7F4D 清异常标志。**MXCSR 启动时不改**：`__control87` 的 MXCSR 掩码 `mask & 0x308031F` 在 `mask=0x30000` 时为 0，比较相等后跳过 `___set_fpsr_sse2`。其余所有 `fldcw` 都是：47 个 cast 窗口、CRT 数学 helper 的临时窗口（全部恢复）、错误/NaN 路径（恢复调用者 CW）。**业务函数里没有第二个持久 CW 站点；没有任何业务代码调用 fenv API。** | 启动链：`__cinit` 0x4EE174 `call dword ptr [0x52FDA0]`；`__fpmath` 0x4E7F48 call 0x4F2525；0x4F2528/0x4F252D push 0x30000/0x10000；`__control87` 0x510EE2 `and edi,0x308031F`；0x510F9F `cmp edx,esi`、0x510FA1 `jne`，相等时 0x510FA5 `jmp` 0x51105A（跳过 `___set_fpsr_sse2`）。展开 `fldcw` 94/16 函数（47 设置+47 恢复）、`fnstcw` 48/17（47 保存+0x4E82E8 的 mask 检查）；展开 `fldenv/fstenv/finit/fstcw` 全 0。collapsed：`fldcw 16`、`fnstcw 32`、`fnsave/frstor/fnclex` 各 2、`ldmxcsr 3`/`stmxcsr 19`；无 `fstcw/fldenv/fstenv/finit`。 |
| **3. PC=53 是什么？PC=64 是什么？和 2^53 什么关系？** | **[已核] PC 是 x87 CW 位 8-9**：`00=24 位 significand`、`01=保留`、`10=53 位`、`11=64 位`。**53 是 binary64 的 significand 位数（52 个显式位 + 1 个隐含位）；2^53 只是其数值后果**（binary64 能连续精确表示整数的上界；通常说最大安全整数为 2^53-1）。**PC=64 是 x87 80-bit 格式的 64 位 significand，不是 2^64，也不是“double 能存的最大整数”**。PC=53 不会把指数变成 11 位；x87 仍用 15 位指数（80-bit 指数范围），这是 x87→double 的另一个偏差面。**在本二进制，PC=64 窗口在 collapsed CRT 数学 helper 内**：`start_11`（`or dx,0x300` @0x5061D0→fldcw @0x5061D9，恢复 @0x506237）、`__trandisp1/2`（0x4F2572/0x4F25D9 写 0x133F；本二进制 exp/fmod 表类型字节 `[table+0xE]=0x14/0x16`，不走 PC=53 分支）、`_ldexp`/`_frexp`/`_fabs`（写 0x133F）、`__ceil_default`/`__floor_default`（0x1B3F/0x173F）、**`__modf_default`（0x1F3F，fp-rounding 未列，本次补出）**。若忽略这些窗口，结果只在那些 helper 内由 64 位 significand 退化为 double 的 53 位；常见有限值上的差异通常很小，但**未做运行期 A/B，不能保证同值**；若把这些数学入口整体替换/转发 host helper，这些窗口随 guest 代码一起消失（PC=64 不再出现）。 | PC 编码与值：`0x027F`（PC=53/RC=nearest/mask 全 1）、`0x133F`（PC=64/nearest）、`0x1B3F`（PC=64/up）、`0x173F`（PC=64/down）、`0x1F3F`（PC=64/trunc）。常量字节：`0x530508=0x027F`、`0x55AD10=0x1B3F`、`0x55AF00=0x173F`、`0x55A3B0=0x1F3F`。表类型字节：`0x533ECA+0xE=0x14`、`0x52FE10+0xE=0x16`。 |
| **4. 标准/文档接口能否逐个实现/转发 host helper？** | **[已核事实 + 选项]** AGE **没有** C 标准 `fenv.h`（`fesetround/fegetround/feclearexcept/...` 在 `.lst`/`.c` 均 0 命中）也没有公共 `_control87`/`_controlfp`/`_controlfp_s`/`_fpreset`/`_statusfp`/`_clearfp` 符号；只有 CRT 内部 `__control87`/`__controlfp_s`/`__ctrlfp`/`__load_CW`/`__statfp`/`__clrfp`/`__set_statfp`/`__setdefaultprecision` 等。标准数学入口（`__CI*`/`_ceil`/`_floor`/`_modf`/`_ldexp`/`_frexp`/`_fabs` 等）**可在 x87→double 下逐个替换/转发 host CRT helper**；但 host `long double` 在 win x64 与 macOS arm64 都是 8 字节，二者都无 80-bit x87；host libm 的 `sin/cos/exp/log/pow` 可能逐位不同（跨两个宿主也可能不同），且 `errno`/`_matherr`/signal/FP 异常标志不是 guest 语义。`__ftol2`/`__ftol2_sse` 是 MSVC 内部 ABI helper，不能用裸 host C cast 代替（但用户允许 UB 自定义/crash；至少用显式 helper 定义边界）。 | 数学入口调用计数（expanded/collapsed 直接调用）：`__CIsqrt` 35/0、`__CIsin` 15/0、`__CIcos` 11/0、`__CIlog` 13/0、`__CIatan` 11/0、`__CIexp` 7/0、`__CIpow` 4/0、`__CIfmod` 1/0、`_ceil` 4/0、`_floor` 21/0、`_modf` 2/0、`_ldexp` 1/0、`_frexp` 1/0、`_fabs` 0/4、`_sqrt` 0/3、`_exp` 0/1、`__ftol2_sse` 386/0、`__ftol2` 2/3。`math-callers.tsv` / `mathowners.py`。本机 arm64 实测：`sizeof(long double)=8, LDBL_MANT_DIG=53`；host cast 饱和/NaN→0：`(int)1e30=0x7fffffff`、`(int)NaN=0`。 |
| **5. `fnstsw` 业务用法、FP 异常/SEH** | **[已核] 业务只用 AH 条件码**：expanded `fnstsw` 362 条（全部 `ax`）+ `fstsw` 2 条；AH 掩码 `41h×168`/`5×119`/`44h×46`/`1×39`；`sahf` 1 条。展开业务**没有**读状态字低字节（异常标志）；`fcomi/fucomi*` 0 条。CRT 错误/状态 helper（`__statfp`/`__clrfp`/`__set_statfp`/`__check_range_exit`/`cintrinexit`/`start_0` 等）会读完整状态字或在错误分支读写 CW，但默认 CW（掩码全 1）下正常路径不触发。**`__except1/2` 不是 SEH4 filter**：它们是 CRT 浮点数学错误 helper（调用 `__handle_exc`/`__raise_exc_ex`→`RaiseException` FP 码 @0x50567A），调用点在 `_ldexp`/`_frexp`/`_modf_default`/`__ceil_default`/`__floor_default`/`_fabs`。**`__XcptFilter` 才是 SEH4 过滤器里的 FP 映射**：filter `0x4EA33D`（`__callthreadstartex`）和 `0x4EDBA0`（`___tmainCRTStartup`）在 `0x4EA349`/`0x4EDBAC` 调 `__XcptFilter`，把 FP 异常码映射成 signal；这两个属于 SEH4/translator 成本 slice（`cost-eh`/`cost-fault`），不是普通 FP 实现。 | `fnstsw`/`fstsw`/掩码计数命令见 §3；`seh-bridge` §1.9.4/§1.9.5/§1.4；本次 `__XcptFilter` 0x4FA18A–0x4FA2D4 复核（0x4FA226 起比对 FP 异常码）。 |
| **6. 最小方案/工作量** | **[事实/选项，不裁决] 最小可行方向**：x87 值全部当 host double；去掉 per-thread CW/MXCSR 状态；识别 47 个 cast 窗口并降成截断 helper，识别 3 个非成对 nearest `fistp`（保留 nearest/表插值语义，或整体替换对应 helper），识别 `__ftol2`/`__ftol2_sse` 整体为转换 helper；把标准数学入口（至少 `__CIsqrt/__CIsin/__CIcos/__CIlog/__CIatan/__CIexp/__CIpow/__CIfmod/_ceil/_floor/_modf/_ldexp/_frexp/_fabs`）替换/转发为 host 或统一 double helper；`__setdefaultprecision` 的 PC=53 在 double 模型里自然成立（可 no-op/设模型常量），`fnclex`/状态标志可 no-op；PC=64 窗口若相关数学入口不再翻译则自动消失，否则登记为已知偏差（或者实现 64-bit 精度/保留 guest 数学代码，成本另计）。`IsProcessorFeaturePresent(10)` 建议**两端统一取 1**（前提：配套替换/实现被选中的 SSE2 CRT helper；否则 1 会要求处理 SSE2，0 会要求处理 x87 fallback）。**若按“替换/转发宿主 CRT”方案，不需要 per-thread CW/MXCSR 状态；若保留 guest CRT fenv/math 代码，则需要 per-thread 状态。**工作量粗估见 §1.6。 | 本报告 §1.1–§1.6；`IsProcessorFeaturePresent(10)` 两处调用 `0x4F1111/0x4F1646`；两个 CRT init 函数 `sub_4F110F`/`sub_4F1644` 的无条件调用（`_PIFV` 表 0x51D568–0x51D584）。 |

---

## 1. 逐项核实

### 1.1 47 对 = C++ FP→int 强制转换的编译器样板（是）

#### 1.1.1 机器形态与计数（独立复建）

- **展开 `.lst`**（`cwsites_exp.py` 按指令行解析）：
  - `fldcw` **94**（16 函数），`fnstcw` **48**（17 函数），`fstcw` 0，`fldenv/fstenv/finit/fstcw` 0。
  - `or eax,0C00h` **47**（全部 `eax`）。
- **独立复建 47 对**（`pair_reconstruct.py`：每个 `or eax,0C00h` 向前找最近 `fnstcw`、向后找 `fldcw`/`fistp`/`fldcw`）：
  ```
  or sites 47 pairs 47 bad []
  total width Counter({'qword': 39, 'dword': 8})   # 按 PE 字节（fp-width-audit.md）；旧脚本按 .lst 文本为 41/6，已过期
  ```
- 函数分布（16 函数）：`sub_404610` 1、`sub_4081B0` 1、`sub_44A630` 1、`sub_462040` 1、`sub_4634B0` 1、`sub_466000` 1、`sub_4675A0` 1、`sub_46F2D0` 1、`sub_471180` 3、`sub_4734F0` 2、`sub_488070` 4、`sub_499DF0` 8、`sub_4B06D0` 1、`sub_4B5A30` 1、`sub_4C1EA0` 10、`sub_4C3290` 10 = **47**。
- **保存/恢复槽**：47/47 的 restore `fldcw` 槽与 save `fnstcw` 槽相同（`pair-reconstruct.out` `CHK` 行、`pair-classification.tsv`）。
- **窗口内只影响该 `fistp`**：以 set→restore 之间所有指令计，`windows.py` 结果：
  ```
  TOTAL pairs 47, distinct inner-op signatures 10
  BAD []
  ```
  每一窗口内 **恰好 1 条 `fistp`**；其余是 `mov/imul/inc/and/or/shl/push/sub` 等整数指令；**没有其他 x87、SSE/MMX、call/jmp**。因此 RC=向零只作用于该 `fistp`。
- **`+0.5` 在设置之前**：例如 `sub_462040` 的 `fadd dbl_51D7F8` 在 0x462364，而 `fldcw` 在 0x46236A、`fistp` 在 0x462370；`sub_46F2D0` 的 `fadd` @0x46F71C 在 `fldcw` @0x46F722 之前。**不要把窗口当“整个表达式在向零模式下算”**。
- 展开里的第 48 个 `fnstcw` 是 `__ftol2_sse_excpt` @0x4E82E8（`and ax,7Fh; cmp ax,7Fh` 判断异常掩码），不是 cast pair。`fldcw` 没有非成对的。

#### 1.1.2 逐函数 / EA 对照 `.c`（转换类型、目标宽度）

说明：`.c` 是 Hex-Rays 改写，**不能按 `.c` 的 `(__int64)` 判定目标宽度**。2026-12-17 按 PE 字节复核（`fp-width-audit.md`）：旧稿所称“dword 站点 `.c` 仍显示 `(__int64)`”的例子（`sub_4081B0`、`sub_44A630`、`sub_499DF0`、`sub_4C1EA0` 等）实际都是 **qword** 站点（`DF /7`），`.c` 的 `(__int64)` 与机器一致；宽度判定仍**只以 PE 字节为准**（`DF /7`=qword、`DB /3`=dword）。`.lst` 的 `qword ptr` 限定符只在 6 行出现，不能用来计数——本二进制实际 **39 qword + 8 dword**。下表的“源码表达式”为 `.c` + `.lst` 对照的 **[推断]**；“宽度/窗口”是 **[已核]**。

| 函数 | 对数 | `fistp` 目标 | 源码表达式 / 语义（[推断]） | `+0.5` | `fistp` EAs |
|---|---:|---|---|---|---|
| `sub_404610` | 1 | **int64** | `float v18`（`v18 = (double)a2/dbl_51DD10 * v11`，先 `fstp dword` 再 `fld`）；`.c: v16=(__int64)v18`；mixer 参数缩放 | 否 | `0x4046B5` |
| `sub_4081B0` | 1 | **int64** | `double a2`；`.c` 把 `(__int64)a2` 作实参，机器是 `fistp qword`（`DF 7D F8`，consumer 读低 32 位）；给虚函数传 int 参数 | 否 | `0x408209` |
| `sub_44A630` | 1 | **int64** | `float v14 / dbl_525A40(≈√3)`；`.c` 写 `(__int64)`，机器是 `fistp qword`（`DF 7D F4`）；查表构造 | 否 | `0x44A6DE` |
| `sub_462040` | 1 | **int64** | `(double)(float * int) + 0.5`；`.c: *(_QWORD*)v158=(__int64)(v40+0.5)` | 是 | `0x462370` |
| `sub_4634B0` | 1 | **int64** | `(double)(int * float) + 0.5`；`.c: (__int64)(v26+0.5)` | 是 | `0x4636BE` |
| `sub_466000` | 1 | **int64** | `(double)(float * int) + 0.5`；`.c: (__int64)(v40+0.5)` | 是 | `0x466349` |
| `sub_4675A0` | 1 | **int64** | `(double)(int * float) + 0.5`；`.c: (__int64)(v25+0.5)` | 是 | `0x4677A4` |
| `sub_46F2D0` | 1 | **int64** | `v27 * (double)(unsigned int field) + 0.5`；`.c: v65=(__int64)(v27*v28+0.5)`；机器 `fistp qword`（`DF 7D A4`） | 是 | `0x46F725` |
| `sub_471180` | 3 | **int32 ×2 + int64 ×1**（`0x4713F8`/`0x471457` dword；`0x4719A3` qword） | ① `(double)int201684 * float` ② `(double)int218584 * float + 0.5` ③ `(double)short / float + 0.5`（`.c: a3 += (int)(v58+0.5)`） | ①②/③: 否/是/是 | `0x4713F8`, `0x471457`, `0x4719A3` |
| `sub_4734F0` | 2 | int32 | ① `(double)int201684 * float` ② `(double)int218584 * float + 0.5` | 否/是 | `0x473829`, `0x473894` |
| `sub_488070` | 4 | int32 | `(int)Y`；`Y` 是 `modf` 后的整数部分（`Y = modf(...,&Y)`），同一循环两分支共 4 站；正常范围数值为整数 | 否 | `0x4881CF`, `0x4881EC`, `0x4882F6`, `0x488313` |
| `sub_499DF0` | 8 | **int64 ×8** | `(float * 255.0 + 0.5)`；`.c` 全部 `(__int64)`，机器全部 `fistp qword`（`DF /7`）；颜色 0..1→0..255 | 是 | `0x499E41`, `0x499E82`, `0x499EC7`, `0x499F0A`, `0x499F6F`, `0x499FB5`, `0x499FF7`, `0x49A045` |
| `sub_4B06D0` | 1 | **int64** | `float * 255.0`（alpha 字节）；`.c: (__int64)(*(float*)&v383*255.0)`，机器 `fistp qword`（`DF BD 24 FF FF FF`） | 否 | `0x4B3F2C` |
| `sub_4B5A30` | 1 | **int64** | `(double)(unsigned int)v4 * a2 / 1000.0`；`.c: this[2331]=(__int64)(...)` | 否 | `0x4B5A80` |
| `sub_4C1EA0` | 10 | **int64 ×10** | float 表达式 `* flt_52EBFC(255.0f)`；源类型 float，但 x87 以 PC=53 求值；`.c` 多处 `(__int64)`，机器 `fistp qword`（`DF /7`） | 否 | `0x4C2087`, `0x4C20AF`, `0x4C20D3`, `0x4C20F4`, `0x4C2114`, `0x4C2134`, `0x4C21A0`, `0x4C21E4`, `0x4C220D`, `0x4C2235` |
| `sub_4C3290` | 10 | **int64 ×10** | 同上（同型颜色/缩放代码） | 否 | `0x4C3495`, `0x4C34BD`, `0x4C34E1`, `0x4C3502`, `0x4C3522`, `0x4C3542`, `0x4C35AE`, `0x4C35F2`, `0x4C361B`, `0x4C3643` |

**统计**：
- 16 函数、47 对；**8× int32（dword）+ 39× int64（qword）**（按 PE 字节，见 `fp-width-audit.md`）；全部为**有符号**整数转换（源操作数里出现的 unsigned 字段是先用 `fild/fadd 2^32` 转成 double，再转 signed，不是 unsigned target）。
- **16 个 `+0.5` 站点**（14 个 qword + 2 个 dword）；**31 个 plain**（25 qword + 6 dword）。plain 中 4 个是 `sub_488070` 的 `modf` 整数部分（正常范围与 nearest 同值）。
- 源类型：大多数为 double（float 实参/表达式被提升）；`sub_404610` 的源值先写回 **float**（`fstp dword`、`fstp dword [var_4]` 后 `fld dword`），`sub_44A630` 有 float 值，`sub_4C1EA0`/`sub_4C3290` 的表达式按 C++ 是 float 运算；但机器码在 PC=53 下用 x87（53-bit）算，**不应在 lowering 时强行把中间量降成 24-bit float**（除非原指令确实 `fstp dword`）。

#### 1.1.3 若按“默认 nearest”执行会得到什么错值

| 类型 | 例子（输入） | 正确（RC=向零） | 若按默认 nearest |
|---|---|---|---|
| plain int32/64 | `2.9` | `2` | `3` |
| plain int32/64 | `-2.9` | `-2` | `-3` |
| `+0.5` 后截断（int32/int64） | `x=2.2`，表达式 `x+0.5=2.7` | `2`（源码本意 round(2.2)=2） | `3`（对已加 0.5 的值再做 nearest，二次取整） |
| 颜色 `(int)(255*p+0.5)`（`sub_499DF0`） | `p=0.2`，`255*p=51.0000008`，`+0.5=51.5000008` | `51` | `52` |
| `(int)(x*255.0f)`（`sub_4C1EA0`/`sub_4C3290`/`sub_4B06D0`） | `x=0.5` | `127` | `128` |
| `sub_488070` `(int)Y`，`Y` 为 `modf` 整数部分 | `Y=3.0` | `3` | `3`（正常有限值无差异） |

注意：
- `+0.5` 站点（16 个）如果全局用 nearest，错误不只发生在“小数部分 ≥0.5”时；它把原本“先 +0.5 再截断”的语义变成“对 `x+0.5` 再 nearest”，会产生半整数/偶数舍入差异。`p=0.2` 是明确反例。
- `sub_488070` 的 4 个站点在正常输入下 `Y` 已是整数，差异只在 NaN/Inf/越界（x86 `fistp` 不定值，C++ UB；用户已允许自定义/crash）——**但它们的源码类型仍是 truncating cast，不能把它们并入“全部 fistp 都是 nearest”**。
- 宽度（PE 字节复核）：plain 31 = **25 qword + 6 dword**（39 qword + 8 dword 减去 16 个 `+0.5` 站点的 14+2）；上表示例对 int32/int64 两类宽度同样成立。
- **不能把“所有 `fistp` 都降成 nearest”或“都降成截断”**；必须按站点语义。

#### 1.1.4 三个非成对 `fistp` 与 `__ftol2` 的 nearest 初次取整

**（a）`sub_4E6B20` / `sub_4E6B70` / `sub_4E6BD0`（三个非成对 `fistp`）**

- `fistp` EAs：`0x4E6B3E`、`0x4E6B94`、`0x4E6BEB`（均为 dword），**没有任何 `fldcw`/`fnstcw`**，走默认 CW（RC=nearest、PC=53）。
- 结构与 `.c`：三个函数都是**查表插值 helper**（表 `flt_559538`/`flt_55953C`/`flt_559740`/`flt_559744`/`flt_5598D0`/`flt_559960` 等；例如 `sub_4E6B20` 的 `.c` 是 `v2=a1*dbl_52FA38; index=(int)(v2-0.5); frac=v2-index; table[index]+...`）。`sub_4E6C40` 调用它们（`0x4E6C40` 内 `call sub_4E6B20/70/BD0`），`0x4E6C40` 又被 `0x4E6AED` 所在例程调用；不是业务 `cast` 样板。
- **机器语义**：`fsub 0.5` 后 `fistp`，没有临时改 RC。即 `index = round_to_nearest(v2 - 0.5)`。在这种“先减 0.5、再取整、再用余差 `v2-index` 插值”的结构里，它实现了 floor-like 索引（对非半整数；对半整数/整数由余差修正）；**若把它降成 `trunc`，例如 `v2=3.2`：机器得 `nearest(2.7)=3`，trunc 得 `2`**，查表索引/余差都错（余差从 0.2 变 1.2）。所以这三个 site 必须保留 nearest；或者把整个 `sub_4E6B20/70/BD0`（或 `sub_4E6C40`）替换为等价的 host 表插值实现。
- **不是 `fldcw` pair**：这三处没有 CW 窗口，不能归入 47。

**（b）collapsed `__ftol2`（0x4E82F6）**

- `fistp qword [esp+0x10]` @0x4E8305 在 `fst dword [esp+0x18]` 之后，**没有 `fldcw`**；随后 `fild qword` @0x4E8309、`fsubp` 等做修正。它是 `__ftol2_sse` 在 `[0x55F2E8]==0` 时的 x87 fallback，整体是 **double→int64 的转换 helper**（2 个展开业务调用点 0x4BC539/0x4BC680，3 个 collapsed 调用；`__ftol2_sse` 负责 int32 快路径 386 个展开调用点）。
- 其内部的 `fistp qword` 依赖默认 RC=nearest 做**初次取整**，再用残差修正到向零结果；因此**不能**把这一个 `fistp` 当普通“nearest cast”或“trunc cast”孤立 lowering。正确做法是**把 `__ftol2` 整体替换为转换 helper**（in-range 向零；NaN/越界按用户允许的自定义/crash 策略）；若坚持逐指令翻译，就必须保留“默认 nearest 初次取整 + `fild`/`fsubp` 修正”整段序列。
- `__ftol2_sse`（0x4E82C0）用 `cvttsd2si eax, [esp]`，固定向零；`__ftol2_sse_excpt`@0x4E82E8 的 `fnstcw` 只是异常掩码检查（选择 `__ftol2_pentium4` 或 `__ftol2`），不是 cast pair。

**（c）补充**：collapsed `__set_statfp` @0x505CF5 还有 1 个 `fistp dword [ebp+8]`，是 fenv 状态标志模拟（`fld xword [0x55B068]; fistp`），不是 C++ cast；若保留 CRT fenv helper，需要按状态操作识别它（见 §1.2）。展开/collapsed 的 `fistp` 总计 **52 = 40 qword + 12 dword**（展开 50 = 39 qword + 11 dword；collapsed 2 = 1 qword + 1 dword）= 47 pair（39 qword + 8 dword）+ 3 非成对（全 dword）+ 2 collapsed（`0x4E8305` `__ftol2` qword、`0x505CF5` `__set_statpf` dword）——后 2 个都不是普通 cast（2026-12-17 更正：原写“50”，为算术笔误；与 `instruction-census` 的 `fistp(50+2)` 对账：展开 50 + collapsed 2 = 52；宽度按 PE 字节，见 `fp-width-audit.md`）。

---

### 1.2 真正持久的 fenv 设置清点

#### 1.2.1 启动：唯一持久的 x87 CW 改变（PC=53）

链路（只读 `.lst`/collapsed 复跑）：

```
start 0x4EDBDE → ___tmainCRTStartup 0x4EDA71
  0x4EDB57 push 1
  0x4EDB59 call __cinit 0x4EE154
__cinit 0x4EE154:
  0x4EE159 cmp dword ptr [0x52FDA0], 0
  0x4EE174 call dword ptr [0x52FDA0]   ; [0x52FDA0]=0x4E7F38 (__fpmath)
__fpmath 0x4E7F38:
  0x4E7F48 call __setdefaultprecision 0x4F2525   (arg=1)
  0x4E7F4D fnclex
__setdefaultprecision 0x4F2525:
  push 0x30000 (mask/_MCW_PC)
  push 0x10000 (new/_PC_53)
  push 0 (pCurrentControl=NULL)
  call __controlfp_s 0x506F28
__controlfp_s 0x506F28 → __control87 0x510D62 (new=0x10000, mask=0x30000)
```

- `[0x52FDA0]` 的 PE 字节 = `38 7F 4E 00` → `0x004E7F38`；`0x4EDB57` 为 `push 1`。`__setdefaultprecision` 的 `0x30000/0x10000/0` 已逐字节复核（0x4F2528/2D/34）。
- `__control87` 最终将 x87 CW 的 PC 位设为 53；**`__fpmath` 随后 `fnclex`** 清 x87 异常标志。OBS-20261114-14 在其 x86-32 探针上测得入口 CW=`0x027F`（PC=53、RC=nearest、mask 全 1）；本次没有 x86 真机，无法重跑该探针，但启动链和值字段一致。[已核-静态 / 引用 OBS 实测]
- **MXCSR 启动时不改**：`__control87` 的 MXCSR 掩码路径在 0x510EE2 `and edi, 0x308031F`；对 `mask=0x30000`，`0x30000 & 0x308031F = 0`，于是 0x510F9F 的 `cmp edx,esi` 相等，`jne` 不跳、0x510FA5 的 `jmp` 跳过 `___set_fpsr_sse2`。所以 startup 后 MXCSR 保持默认 `0x1F80`（mask 全 1、RC=nearest；按 SSE2 默认值，[推断]；本次未运行期测量）。`___set_fpsr_sse2` 的 `ldmxcsr` 只在 `__control87` 检测到 MXCSR 实际变化时才执行。
- `__cinit` 之后 `_PIFV` 表（0x51D568–0x51D584）里的 `sub_4F110F`/`sub_4F1644` 调 `IsProcessorFeaturePresent(10)` 写 `[0x55F2E8]`/`[0x55F2E4]`；这是特性标志，不是 CW/MXCSR。

**结论**：运行期“持久”的 fenv 状态只有两类：**主线程启动后的 x87 CW=PC=53（及异常标志清零）**；MXCSR 无写入。业务代码没有 fenv API 调用；所有其它 `fldcw` 都是下面表格中的临时窗口或错误路径。

#### 1.2.2 x87 CW 站点总表（排除 47 个一次性 cast 窗口）

**展开 `.lst`（业务）**：
- 展开+collapsed **合计**：`fldcw` **110**、`fnstcw` **80**、`fnsave/frstor/fnclex` 各 2；`MXCSR` 22 条（`ldmxcsr` 3 + `stmxcsr` 19）。**审计/OBS 的 `fldcw 94/16` 只是展开行口径**，不是全 `.text`；全量还需加上 collapsed 的 16 条。
- `fldcw` 94 / 16 函数 = 47 个设置 + 47 个恢复，**全部属于 47 对**；没有非成对的 `fldcw`。
- `fnstcw` 48 / 17 函数 = 47 个 pair save + `__ftol2_sse_excpt` @0x4E82E8（只读 mask，非 pair）。
- `fstcw`、`fldenv`、`fstenv`、`finit` 均 0；`fnsave/frstor/fnclex` 均 0。
- 因此：**展开业务函数中没有持久 CW 站点**（除 `__ftol2_sse_excpt` 的只读检查，且它不是业务）。

**collapsed（PE 字节重解码；全部在 CRT/数学 helper，未发现业务 `sub_*`）**：

| 站点/函数（EA） | 写入/条件 | 是否恢复 | 作用范围/备注 |
|---|---|---|---|
| `start_2` 0x4E9CD7、`start_3` 0x4E9E07、`start_4` 0x4ECE8B、`start_5` 0x4ED4B7 | 若保存 CW != `0x027F`，`fldcw [0x530508]`（值 `0x027F`：PC=53、RC=nearest、mask 全 1） | 由 `start_0` 0x4F281E / `__startOneArgErrorHandling` 0x4F2737 恢复保存 CW（若 !=0x027F） | x87 fallback 数学（cos/sin/log/atan）；当前默认 CW 下条件不成立，实际是空操作；只在非默认 fenv 下起保护作用 |
| `start_0` 0x4E7FA0；`start_1` 0x4E80DC；`_acos` 0x4EEF07 | 调 `__load_CW`，仅当保存 CW != `0x027F` | `start_0` 0x4F281E / `start_1` 0x4F281E / `_acos` 0x4F281E 或 error helper 恢复 | `__load_CW`：`(arg & 0x300) \| 0x7F` → **保留 PC**、强制 RC=nearest、mask 全 1；只在非默认 fenv 下执行 |
| `__load_CW` 0x4F27A7 | 上述 `new=(arg&0x300)\|0x7F` | 由调用者 | 通用 CRT 内部 helper；不是标准 API |
| `__startOneArgErrorHandling` 0x4F276E | `cmp word [ebp+8],0x27F`，非默认则 `fldcw [ebp+8]`（恢复调用者保存的 CW） | 自身即恢复 | 错误路径；调用 `__87except` 后恢复 CW |
| `__trandisp1` 0x4F2572、`__trandisp2` 0x4F25D9 | 表类型字节 `[edx+0xE]==5` 时：PC=53、保存 RC、mask 全 1；否则 **0x133F**（PC=64、RC=nearest、mask 全 1）。本二进制 `exp` 表 `[0x533ECA+0xE]=0x14`、`fmod` 表 `[0x52FE10+0xE]=0x16` → **总走 0x133F** | 调用者 `__cintrindisp*`/`__ctrandisp*` 保存旧 CW，`cintrinexit` 0x4F5C3B 恢复 `[ebp-0xA4]` | fmod/exp 的 x87 数学/错误分派；不是持久设置 |
| `start_11` 0x5061D9 / 0x506237 | `or dx,0x300` → PC=64（保留其余位）；0x506237 恢复保存 CW | 0x506237 恢复 | `__CIexp_pentium4` 的极端指数分支（0x5060B1 call start_11）；仅该 helper 内 |
| `__ctrlfp` 0x505CD7 | `new=(old & ~mask) \| (new & mask)`，写 CW；返回旧 CW | **自身不恢复**；调用者决定 | 通用 CRT fenv setter；被 `_ldexp/_frexp/_fabs/__ceil_default/__floor_default/__modf_default` 等使用 |
| `__ceil_default` 0x4FA0C7 | `__ctrlfp([0x55AD10]=0x1B3F,0xFFFF)`（PC=64、RC=up、mask 全 1） | 各退出路径 `__ctrlfp(old,0xFFFF)`；错误路径 `__except1` | 仅 `_ceil` 的 x87 fallback（SSE2 快速路径不满足时） |
| `__floor_default` 0x502D75 | `__ctrlfp([0x55AF00]=0x173F,0xFFFF)`（PC=64、RC=down、mask 全 1） | 同上 | 仅 `_floor` 的 x87 fallback |
| `__modf_default` 0x4F1654（**本次补出**） | 0x4F1662 `__ctrlfp(0,0)`（只读）；0x4F1675 `__ctrlfp([0x55A3B0]=0x1F3F,0xFFFF)`（PC=64、RC=trunc、mask 全 1） | 0x4F16F4/0x4F175A/`__except1` 恢复 old | 仅 `_modf` 的 x87 fallback（`_modf` 在 0x4E7DC8 条件失败时跳 0x4F1654）；**fp-rounding §1.5 未列此窗口** |
| `__ctrlfp` 调用者 `_ldexp` 0x4EEB5F、`_frexp` 0x4EEDBE/0x4EEE49、`_fabs` 0x51112F | `__ctrlfp(0x133F,0xFFFF)`（PC=64、RC=nearest、mask 全 1） | 各函数 `__ctrlfp(old,0xFFFF)`（错误路径经 `__except2`/`__except1`） | 标准数学 helper；`_ldexp` 有业务调用点 0x4D925F，`_frexp` 由 0x4E6D43（math helper）调用，`_fabs` 由 ConcRT 调用 |
| `__control87` 0x510E33 | 由 API 参数构造新 CW；可能改 PC/RC/掩码；MXCSR 经 `___set_fpsr_sse2` | 不恢复（API 语义）；仅有启动调用 | 本二进制只由 `__controlfp_s`（启动 `__setdefaultprecision`）调用；无业务直接调用 |
| `__controlfp_s` 0x506F28 | 参数校验后调用 `__control87`；非法位返回 errno=0x16 | — | 内部实现；仅启动 `__setdefaultprecision` 调用（以及可能的崩溃/错误路径） |
| `__setdefaultprecision` 0x4F2525 | `__controlfp_s(0,0x10000,0x30000)` → CW PC=53 | 无（持久） | 启动；见 §1.2.1 |
| `__fpmath` 0x4E7F4D | `fnclex` | — | 启动；清异常标志，不是 CW |
| `_ldexp`/`_frexp`/`_fabs`/`__ceil_default`/`__floor_default`/`__modf_default` 的 `__except1/__except2` 错误路径 | 恢复调用者 CW（`__except1` 5 点：0x4EEE2F/_frexp、0x4F171B/__modf_default、0x4FA17E/__ceil_default、0x502E2C/__floor_default、0x51117B/_fabs；`__except2` 1 点：0x4EEBE5/_ldexp） | 是 | 仅数学错误/NaN 路径 |
| `__umatherr` 0x50599A、`__handle_qnan1` 0x505A3A、`__handle_qnan2` 0x505A8F、`__87except` 0x506F87 | 以 `__ctrlfp(arg,0xFFFF)` 恢复调用者/错误参数中的 CW；`__handle_qnan*` 的另一分支调 `__umatherr` | 是 | FP 错误/NaN 支持；不是正常路径 |
| `start_0` 0x4F2826/0x4F2850、`__check_range_exit` 0x4F28B5、`cintrinexit` 0x4F5C3B | 从栈上保存的 CW `fldcw [esp]` / `[ebp-0xA4]`；`start_0`/`check_range_exit` 先比较 `0x27F` | 是（这些就是恢复站点） | 数学 helper 退出/错误退出 |
| `__statfp` 0x505C94、`__clrfp` 0x505CA4、`__set_statfp` 0x505CE0 | `__statfp` 只读状态；`__clrfp` 读状态+`fnclex`（清异常标志，不改 CW）；`__set_statfp` 通过 FP 运算模拟置异常标志（0x505CF5 的 `fistp` 不是 cast） | 无 CW 改变（clrfp 只清 flags） | CRT fenv/错误 helper；无业务直接调用 |
| `__fptrap` 0x506F1F | `push 2; call __amsg_exit`（0x4EE375） | — | 默认 cfltcvt 表中的 trap 指针（启动 `__cfltcvt_init` 覆盖）；不是运行期 fenv 设置 |
| `__check_range_exit` 0x4F2869 等 | 读状态字 PE 位、恢复 CW；`__startOneArgErrorHandling`/`__startTwoArgErrorHandling` 调用 | 是 | 数学错误路径 |

**启动后默认值**：`CW=0x027F`（PC=53、RC=nearest、mask 全 1）、`MXCSR=0x1F80`（mask 全 1、RC=nearest，未写入）、状态字启动 `fnclex` 清异常标志。

#### 1.2.3 MXCSR（22 条 = 3 `ldmxcsr` + 19 `stmxcsr`）

- **`ldmxcsr` 3 条**，全在 `___set_fpsr_sse2`：`0x505D5F`、`0x505D8F`、`0x505DA0`（都写参数 `[ebp+8]`，并清 bit6/DAZ 相关路径）。`___set_fpsr_sse2` 的唯一调用是 `__control87` @0x510FB3（有 SEH4 帧，filter `0x505D65` 捕获 AV/ILL，见 §1.5）；本二进制启动/正常路径不触发 `ldmxcsr`（见 §1.2.1）。
- **`stmxcsr` 19 条**：
  - 17 个 CRT 数学快速路径检查：`_modf` 0x4E7DA0、`_pow` 0x4E8040、`__CIpow` 0x4E807C、`_cos` 0x4E9C40、`__CIcos` 0x4E9C7C、`_sin` 0x4E9D70、`__CIsin` 0x4E9DAC、`_ceil` 0x4EA1F0、`_log` 0x4ECDF0、`__CIlog` 0x4ECE2C、`_floor` 0x4ED090、`_atan` 0x4ED420、`__CIatan` 0x4ED45C、`_exp` 0x4EED0C、`__CIexp` 0x4EED48、`_acos` 0x4EEE70/0x4EEEAC；
  - `__control87` 0x510EEB、0x510FB9。
- **快速路径条件**：`[0x55F2E4]!=0`、`(MXCSR & 0x7F80)==0x1F80`、`(CW & 0x7F)==0x7F`。默认 CW/MXCSR 满足时走 SSE2 快速路径；失败则走 x87 fallback（`start_N`/`__trandisp`/`__modf_default`/`__ceil_default`/`__floor_default`）。**这些 `stmxcsr` 都只读，不写**。
- **MXCSR 位/写入值**：位 7-12 = 6 个 SSE 异常掩码（IM/DM/ZM/OM/UM/PM），位 13-14 = RC（00 nearest/01 down/10 up/11 trunc），位 6 = DAZ，位 15 = FTZ（SSE3）。默认 `0x1F80` = 掩码位全 1 + RC=nearest；`___set_fpsr_sse2` 写整个 MXCSR（先清 bit6，必要时经 SEH4 处理 DAZ 不支持）；`__control87` 的 MXCSR 掩码为 `mask & 0x308031F`（再按内部位映射比较新旧），只有变化才调用 `___set_fpsr_sse2`。
- **可见运算**：MXCSR 影响 SSE2 数学快速路径/`cvtsd2si`（3 条：0x4F2B46 `__pow_pentium4`、0x4F9B39 `start_7`、0x4F9CE9 `start_8`；`cvttsd2si` 1 条 0x4E82D5 `__ftol2_sse`）；x87 运算不受 MXCSR 影响。默认下 RC=nearest 与 host double 默认一致。
- `___set_fpsr_sse2` 是内部 helper；`__control87` 是内部实现（`__controlfp_s` 调用它）；无业务调用点，无标准 C fenv API。

#### 1.2.4 业务 vs CRT、标准 vs 内部

| 面 | 业务（展开 `sub_*`） | CRT/数学 helper（collapsed 或内部函数） |
|---|---|---|
| CW 持久改变 | **无** | 仅启动 `__setdefaultprecision`（PC=53） |
| CW 临时窗口 | 47 个 cast pair（只在 `fistp` 生效） | `start_0/1/2/3/4/5`、`start_11`、`__trandisp1/2`、`_ldexp/_frexp/_fabs`、`__ceil_default/__floor_default`、`__modf_default`、`__ctrlfp` 调用者 |
| MXCSR 写 | **无** | 仅 `__control87`→`___set_fpsr_sse2`（正常启动不写） |
| MXCSR 读 | **无** | 17 个数学快路径检查 + `__control87` 2 条 |
| 标准数学入口 | `__CI*`、`_ceil/_floor/_modf/_ldexp/_frexp`（见 §1.4） | `_sin/_cos/_acos/_atan/_log/_pow/_fmod` 等公开入口多为实现/未被业务直接调用 |
| 标准 fenv API | **无** | 无公共符号；只有内部 `__control87/__controlfp_s/__ctrlfp/...` |
| 状态字低字节/异常标志 | 无（只读 AH 条件码） | `__statfp/__clrfp/__set_statfp/__check_range_exit/cintrinexit/start_0` 等错误/状态 helper |

**标准/内部性质**：
- 标准 C 库数学函数（MSVC C 名带下划线）：`_sin/_cos/_tan/_asin/_acos/_atan/_atan2/_exp/_log/_log10/_pow/_sqrt/_ceil/_floor/_fabs/_fmod/_modf/_ldexp/_frexp/_hypot/_sinh/_cosh/_tanh/_cabs/_copysign/_nextafter/_logb`（本二进制中存在部分；`_tan/_asin/_atan2/_log10/_hypot/_sinh/_cosh/_tanh/_cabs/_copysign/_nextafter/_logb` 未找到符号）。
- `__CIsin/__CIcos/__CIlog/__CIatan/__CIexp/__CIpow/__CIsqrt/__CIfmod` 是 MSVC 的 **intrinsic 数学入口**（C 标准函数语义；名字是 MSVC 内部入口）。
- `__ftol2`/`__ftol2_sse` 是 MSVC x86 ABI 的浮点→整数转换 helper（非标准 API）。
- `__control87/__controlfp_s/__setdefaultprecision/__ctrlfp/__load_CW/__statfp/__clrfp/__set_statfp/__87except/__except1/__except2/__XcptFilter/__trandisp*/start_*/__fpmath` 是 CRT 内部 helper；其中 `_control87/_controlfp/_controlfp_s/_fpreset` 是 MSVC 文档 API，但**本镜像未链接公共符号**（只保留内部实现）。C 标准 `fenv.h` 函数未出现。

---

### 1.3 PC 位核实（53 / 64 / 2^53）

#### 1.3.1 编码

x87 CW 位 8-9（PC，precision control）：
- `00` = 24-bit significand（single 精度）
- `01` = 保留
- `10` = 53-bit significand（double 精度）
- `11` = 64-bit significand（extended precision / 80-bit 格式）

本二进制可见值一致：`0x027F` 的 `(CW>>8)&3 = 2`；`0x133F`、`0x1B3F`、`0x173F`、`0x1F3F` 的 `(CW>>8)&3 = 3`；`start_11` 的 `or dx,0x300` 置 3；`__load_CW` 的 `arg & 0x300` 保留 PC。RC 位 10-11：`00` nearest、`01` down、`10` up、`11` toward zero；`or eax,0x0C00` 只置 RC=11。

- **PC 约束的是 x87 运算结果的 significand 位数**，不是寄存器宽度、不是对象存储宽度、不是指数范围。x87 寄存器/80-bit 格式仍是 1 符号 + 15 指数 + 64 significand（共 80 位）；PC=53 只是把运算尾数舍入到 53 位（像 double 的有效数字），指数仍是 15 位。
- **53 = binary64 的 significand 位数（52 显式 + 1 隐含）**。`2^53` 是“所有整数都能被 binary64 精确表示”的界（通常说最大安全整数 `2^53-1`）；它是 53 位有效数字的**数值后果**，不是 PC 字段的值，也不是 `_PC_53` 的编码含义。
- **PC=64 = 80-bit 扩展格式的 64 位 significand**，不是 64-bit double 存储，不是 2^64，也不是“最大安全整数”的另一种说法。
- 本二进制：启动后主线程 PC=53；**PC=64 窗口全部在 collapsed CRT 数学 helper**，没有业务函数直接写 PC=64；没有静态写 PC=24（`or/and` 型）站点。`__control87` 作为通用 API 理论上可由参数写任意 PC，但本二进制没有业务调用，只有启动 PC=53；[待核] 任意 API 调用下界见 §2。

#### 1.3.2 “忽略 PC=64 窗口”会怎样

| 窗口（EA） | 位置 | 何时进入 | 忽略的后果 / 备注 |
|---|---|---|---|
| `start_11` 0x5061D9（`or dx,0x300`）→0x506237 恢复 | `__CIexp_pentium4` 极端指数分支（0x5060B1 call start_11） | `_exp`/`__CIexp` 快速路径且指数极端 | 该 helper 内 x87 乘法/加法从 64-bit significand 退化为 double 53-bit；结果只在极端输入上可能不同 |
| `__trandisp1/2` 0x4F2572/0x4F25D9（总写 0x133F） | fmod/exp 的 x87 fallback/错误分派（`_fmod` 0x4E8CB0、`__CIfmod` 0x4E8CBA、`__CIexp` 0x4EED7C/86） | `_fmod`/`__CIfmod` 总是；exp 快路径条件失败或 `[0x55F2E4]==0` | fmod/exp 的 x87 运算精度从 64→53；若将 `_fmod`/`__CIfmod`/`__CIexp` 替换 host helper，窗口不再执行 |
| `_ldexp` 0x4EEB5F；`_frexp` 0x4EEDBE/0x4EEE49；`_fabs` 0x51112F（写 0x133F） | 标准数学 helper | 每次调用（无 SSE2 分支） | `_ldexp`：业务 0x4D925F；`_frexp`：math helper 0x4E6D43；`_fabs`：ConcRT 4 处。常见有限 double 结果通常一致（2 的幂缩放/拆分/清符号位对 double 是精确的），但极端指数/NaN/下溢上溢/异常标志可能不同；[待核] 未做 A/B |
| `__ceil_default` 0x4FA0C7（0x1B3F）；`__floor_default` 0x502D75（0x173F） | `_ceil`/`_floor` 的 x87 fallback | 快路径条件失败或 `[0x55F2E4]==0` | PC=64+RC up/down；对有限 double 输入，ceil/floor 通常精确；差异主要在 NaN/Inf/边界/异常标志；[待核] |
| `__modf_default` 0x4F1675（0x1F3F） | `_modf` 的 x87 fallback（0x4E7DC8） | `[0x55F2E4]==0` 或快路径条件失败 | PC=64+RC trunc；对有限 double，modf 的整数/小数部分通常精确；边界/NaN/异常标志可能不同；[待核] |

- **若选择“替换/转发数学入口”**（推荐的最小方向）：上表窗口随 guest CRT 数学代码一起退出执行，PC=64 问题消失（除业务自己的 x87 指令按默认 PC=53/nearest 处理）。
- **若保留并翻译 guest 数学代码**：PC=64 窗口需在方案中登记为已知偏差（x87→double 的 53-bit 呈现）；或投入软件 64-bit significand/保留 x87 状态（工作量另计）。
- **PC=53 的默认行为不需要额外模拟**：host double 的 53-bit significand 正好对应 PC=53；但 **指数范围**（x87 15-bit vs double 11-bit）仍然不同（例如 x87 的 `1e200*1e200` 可有限，host double → inf）。这是与 PC 无关的独立偏差，OBS-20261114-14 已列为边界。还有 `float` 槽必须真的按 `REAL4` 舍入（`fstp dword` 1,209 处展开）——不要把所有内存槽升成 double。

---

### 1.4 标准接口 / 转发 host helper 的可行性

#### 1.4.1 AGE 里出现的数学入口与直接调用点

以下计数来自 `math_callers.py`（expanded `.lst` + collapsed PE 重解码）和 `math-callers.tsv`；`[下界]` 表示间接调用/取址未穷尽。

| 入口（EA） | 性质 | 直接调用（expanded / collapsed） | 主要调用者/备注 |
|---|---|---:|---|
| `__CIsqrt` 0x4E7F70 | intrinsic `sqrt` | **35 / 0** | 业务：`sub_42D1A0`、`sub_44A630`、`sub_46FB90`（多）、`sub_471180`、`sub_488070`、`sub_4A62A0`、`sub_4DCE90`、`sub_4DCF60` 等；另有已登记的跨调用 EFLAGS.ZF helper 约定 |
| `__CIsin` 0x4E9DA0 | intrinsic `sin` | **15 / 0** | `sub_452940`、`sub_46ECC0`、`sub_48DFB0`、`sub_48E370`、`sub_4A0120`、`sub_4A62A0`、`sub_4B5550`、`sub_4DD9D0`、`sub_4DE700`、`sub_4DFDA0`、`sub_4E0030` 等 |
| `__CIcos` 0x4E9C70 | intrinsic `cos` | **11 / 0** | `sub_452940`、`sub_46ECC0`、`sub_48E370`、`sub_4A0120`、`sub_4A62A0`、`sub_4DD9D0`、`sub_4DE700`、`sub_4E0030`、`sub_4E6760` |
| `__CIlog` 0x4ECE20 | intrinsic `log` | **13 / 0** | `sub_4863C0`、`sub_4879E0`、`sub_4B6210`、`sub_4DA000`、`sub_4DAE30`、`sub_4E0030` |
| `__CIatan` 0x4ED450 | intrinsic `atan` | **11 / 0** | `sub_4A62A0`、`sub_4DAE30`、`sub_4E6760` |
| `__CIexp` 0x4EED3C | intrinsic `exp` | **7 / 0** | `sub_4DA000`、`sub_4DAE30` |
| `__CIpow` 0x4E8070 | intrinsic `pow` | **4 / 0** | `sub_488070`、`sub_4D9420`、`sub_4E3210` |
| `__CIfmod` 0x4E8CBA | intrinsic `fmod` | **1 / 0** | `sub_430BD0` @0x430C0F |
| `_ceil` 0x4EA1E0 | 标准 C `ceil` | **4 / 0** | `sub_4734F0`（0x47410C/0x474146）、`sub_4B5500`、`sub_4DA000` |
| `_floor` 0x4ED080 | 标准 C `floor` | **21 / 0** | `sub_4A2D50`（4 处）、`sub_4B5500`、`sub_4D9420`、`sub_4DA000`、`sub_4DAE30`、`sub_4DD3D0`、`sub_4DD680`、`sub_4E0030`、`sub_4E3210`、`sub_4E3780`、`sub_4E51F0`、`sub_4E6760` |
| `_modf` 0x4E7D90 | 标准 C `modf` | **2 / 0** | `sub_488070` 0x4881A1/0x4882C8 |
| `_ldexp` 0x4EEB4C | 标准 C `ldexp` | **1 / 0** | `sub_4D9230` @0x4D925F |
| `_frexp` 0x4EED8B | 标准 C `frexp` | **1 / 0** | `sub_4E6C40` @0x4E6D43 |
| `_fabs` 0x511116 | 标准 C `fabs` | **0 / 4** | 全在 ConcRT（`HillClimbing`）；业务未直接调用 |
| `_sqrt` 0x4E7F84 | 标准 C `sqrt` | **0 / 3** | ConcRT `HillClimbing` |
| `_exp` 0x4EED00 | 标准 C `exp` | **0 / 1** | ConcRT `HillClimbing` |
| `__ftol2_sse` 0x4E82C0 | MSVC int32 转换 helper | **386 / 0** | 大量业务 `sub_*`（见 `math-callers.tsv`） |
| `__ftol2` 0x4E82F6 | MSVC int64 转换 helper（`EDX:EAX`） | **2 / 3** | 业务 `sub_4BC500`/`sub_4BC550`；ConcRT 3 处 |
| `_sin` 0x4E9D60、`_cos` 0x4E9C30、`_acos` 0x4EEE60、`_atan` 0x4ED410、`_log` 0x4ECDE0、`_pow` 0x4E8030、`_fmod` 0x4E8CB0 | 标准 C 入口（公开/别名） | **0 / 0**（直接调用；[下界]） | 业务通过 `__CI*` 进入；本镜像的 `_fmod`/`_acos` 等入口保留但未发现直接调用 |

**合计**：expanded 直接调用上述标准数学入口约 **126 处**（`__CI*` 97 + `_ceil/_floor/_modf/_ldexp/_frexp` 29）；转换 helper `__ftol2_sse` 386 + `__ftol2` 5 = **391**；collapsed 的 `_fabs/_sqrt/_exp` 8 处是 ConcRT，另有 `__ftol2` 3 处。

**C 标准 fenv.h 与公共 fenv API**：
- `fesetround`、`fegetround`、`feclearexcept`、`feraiseexcept`、`fetestexcept`、`feholdexcept`、`feupdateenv`、`fesetenv`、`fegetenv`、`fegetexceptflag`、`fesetexceptflag`：`.lst` 0、`.c` 0。
- 公共 `_control87`、`_controlfp`、`_controlfp_s`、`_fpreset`、`_statusfp`、`_clearfp`：未找到公共符号（只有内部 `__control87`/`__controlfp_s`/`__setdefaultprecision`/`__statfp`/`__clrfp` 等）。
- 因此：**不需要为了本目标实现标准 `fenv.h` API**；若将来要支持 guest 调这些 API，只能自行建模或明确不做。

#### 1.4.2 逐个实现/转发 host helper 的可行性（x87→double 前提下）

**可直接按标准 C 语义替换/转发的（给 host C/C++ 函数）**：
- `__CIsqrt`→`sqrt`（注意已有的 EFLAGS.ZF helper 约定是独立问题；若替换整个 helper，调用点对 ZF 的依赖要按 `abi-signature` 处理）。
- `__CIsin`→`sin`、`__CIcos`→`cos`、`__CIlog`→`log`、`__CIatan`→`atan`、`__CIexp`→`exp`、`__CIpow`→`pow`、`__CIfmod`→`fmod`。
- `_ceil`→`ceil`、`_floor`→`floor`、`_modf`→`modf`、`_ldexp`→`ldexp`、`_frexp`→`frexp`、`_fabs`→`fabs`、`_sqrt`→`sqrt`、`_exp`→`exp`。
- 这些入口被业务调用（§1.4.1），是最小方案的主要替换对象。

**必须自己实现/按 ABI helper 处理，不能裸转发**：
- `__ftol2_sse`：`double→int32` 向零；x86 语义对 NaN/越界写 `0x80000000`。用户已允许不复现 x86 不定值、可自定义/crash；**但 in-range 必须向零**。实现一个显式 helper（而不是让 host `(int)` 承担 UB）即可。
- `__ftol2`：`double→int64`（`EDX:EAX`）向零；内部用 nearest 初次取整再修正。同样整体替换为 helper；in-range 向零，范围外选自定义策略。
- `__ftol2_sse_excpt`：浮点转换的异常掩码检查/分派；如果入口被替换/走不到，需保留等价选择或删除。
- `__control87`/`__controlfp_s`/`__ctrlfp`/`__load_CW`/`__statfp`/`__clrfp`/`__set_statfp`/`__setdefaultprecision`：非标准内部 helper；如果保留 CRT fenv 代码，需自己建 x87 CW/status 模型；如果替换/丢弃数学 helper，可 no-op/常量模型（用户已接受默认 fenv/UB 口径）。
- `__XcptFilter`、`__except1/2`、`__handle_exc`、`__raise_exc_ex`、`__87except`、`__fptrap`：错误/SEH 路径，不能当作标准数学 helper 转发（见 §1.5）。

**host 端差异与不能直接替代的东西**：
- **无 80-bit**：`sizeof(long double)=8`（macOS arm64 实测；MSVC x64 文档也为 8）。不能用 host `long double` 表示 guest 80-bit；PC=64 窗口、80-bit 指数范围（15 位）和 x87 精度无法在 host double 中保持。
- **RC/PC 语义**：host `fesetround` 改的是宿主 double 舍入，且编译器可重排/常量折叠（fp-rounding 的 mac 实测：`a*3` 随 mode 变、`1/3` 不变；`#pragma STDC FENV_ACCESS` 不可靠）；`fesetround` 不是逐站点 x87 RC 机制。PC=53 由 host double 自然提供；PC=64 无法提供。
- **x86 不定值/转换**：host `(int)`/`(int64_t)` 对越界/NaN 是 UB；macOS arm64 实测饱和/NaN→0；MSVC x64 也不应与 x86 `fistp`/`cvtt*` 等同。用户允许自定义/crash；实现 helper 时必须有明确策略（例如 in-range 向零；越界/NaN 返回 0x80000000/0x8000… 或 abort）。
- **host libm 不是逐位等价**：`sin/cos/exp/log/pow` 等 C 标准没有要求逐位舍入；MSVC CRT 的 guest x86 SSE2/x87 实现、win x64 MSVC CRT 和 macOS arm64 libm 可能给出不同的最后一位，NaN payload/符号/errno/`_matherr`/signal/FP 异常标志也不同。**若要求 win x64 与 macOS arm64 的 guest 可见数值一致，不能简单各转发各的 host libm**；要么接受跨宿主差异登记，要么选一个共同实现（自实现/统一库）。
- **SSE2/MMX intrinsics**：macOS arm64 的 Apple clang 17 对 `<emmintrin.h>`/`<mmintrin.h>` 直接 `#error "only meant for x86/x64"`（fp-rounding 实测）；若保留并翻译 guest SSE2 数学代码，必须写 NEON/scalar/中性 helper；win x64 可用 intrinsics 但 guest 位级语义仍要核。`_memcpy`/`_memset` 的 SSE2 chunks（18/10 条 SSE）不受 `[0x55F2E4]` 标志控制，**无论 `IsProcessorFeaturePresent(10)` 取 0 还是 1，都要处理**（或替换为 host memcpy/memset）。
- **FMA 收缩**：本机 Apple clang 17 arm64 默认对 `a*b+c` 生成 `fmadd/fmsub`（2 条）；必须给 `-ffp-contract=off`（fp-rounding 实测）；MSVC 侧需按 `/fp:precise` 实测生成汇编，禁 fast-math；`-ffast-math`/`/fp:fast` 不可用。
- **x87 特殊指令**：business 直接有 `fsin` 1 条（0x4CCC80）、`fcos` 2 条（0x4C8D2E、0x4CCC84）、`fpatan` 2 条（0x4CF1A1/0x4CF1AC），另有大量 `fdiv/fcom/fxch/fchs/fabs/fldz/fld1` 等；它们不在 47 个 cast 窗口内，运行在默认 PC=53/nearest 下。最小方案需要为这些直接 x87 特殊指令提供 host double/helper 等价（`sin/cos/atan2` 等）或按指令清点逐项处理；这属于 x87 instruction lowering，不属于 per-thread CW 状态。

---

### 1.5 FP 异常/状态字读取与 SEH

#### 1.5.1 `fnstsw` 业务用法

- expanded：`fnstsw` **362** 条，全部 `fnstsw ax`；`fstsw` 2 条（0x4E8CC8 `fstsw ax`、0x4F34F0 `fstsw word ptr [ebp-0A0h]`，后者在 CRT helper）；`sahf` 1 条（0x4E8CCC，紧邻 0x4E8CC8）。
- 消费方式：`test ah,...`（掩码 `41h×168`、`5×119`、`44h×46`、`1×39`）或 `sahf`。AH 的 C0/C2/C3 条件码和 x87 比较标志被使用；**低字节（异常标志、stack fault）在展开业务中没有被读**。
- **结论**：业务对 x87 状态字的需求只是比较条件码（可由 host double 比较/helper 提供），不是 FP 异常标志。`fcomi/fucomi*` 展开/折叠均 0，比较都走 `fcom/fcomp/fnstsw/sahf` 路径。
- CRT 侧读到完整状态字的地方：`__statfp` 0x505C94 `fnstsw [ebp-4]`；`__clrfp` 0x505CAA 读状态后 `fnclex`；`__check_range_exit` 0x4F2895、`cintrinexit` 0x4F5C24、`start_0` 0x4F283C 读 PE 位；`__ffexpm1` 0x4F35E2/0x4F35F6、`__isintTOS` 等。它们全部在 CRT/数学 helper，默认 CW（掩码全 1）下正常路径不触发；如果保留这些代码且 CW/mask 被改，就会成为可见行为。

#### 1.5.2 错误路径与 SEH 成本 slice

- **`__except1/2`**（0x505AF0/0x505BBA）：
  - 调用点：`_frexp` 0x4EEE2F、`__modf_default` 0x4F171B、`__ceil_default` 0x4FA17E、`__floor_default` 0x502E2C、`_fabs` 0x51117B（`__except1` 5 点）；`_ldexp` 0x4EEBE5（`__except2` 1 点）。
  - 行为：调用 `__handle_exc`（0x505755）计算/处理异常，再通过 `__raise_exc_ex`（0x505456）或 `__raise_exc`（0x505732）以 FP 异常码调用 `RaiseException`（0x50567A，码 `0xC000008E/8F/90/91/93...`），或调用 `_matherr` 类回调（`[0x55B1A0]` 控制）；最后 `__ctrlfp` 恢复调用者 CW。
  - **它们不是 SEH4 filter**；`seh-bridge` §1.9.5 已独立复核。
- **`__XcptFilter`**（0x4FA18A）：
  - 被两个 SEH4 filter 调用：`__callthreadstartex` 的 filter `0x4EA33D`（SEH4 prolog 0x4EA323；call 指令 0x4EA349）和 `___tmainCRTStartup` 的 filter `0x4EDBA0`（SEH4 prolog 0x4EDA78；call 指令 0x4EDBAC）。
  - 0x4FA226–0x4FA2B4 把 FP 异常码 `0xC000008D`（denormal operand）、`0xC000008E`（div0）、`0xC000008F`（inexact）、`0xC0000090`（invalid）、`0xC0000091`（overflow）、`0xC0000092`（stack check）、`0xC0000093`（underflow）、`0xC00002B4`/`0xC00002B5`（multiple faults/traps）等映射成 signal 号，再调用 `[ptd+0x64]` 中的 signal handler。它是 CRT 的 SEH4/信号桥，不是普通数学实现。
  - 启动时 `___tmainCRTStartup` 的 SEH4 帧一直在链上；`__callthreadstartex` 是 CRT 线程启动路径的帧。`__XcptFilter` 不会在正常数学运算中触发，除非硬件/显式 `RaiseException` 产生 FP 异常码。
- **`_set_se_translator`**：
  - 只在 `sub_412290` 主循环入口 0x4122CE 安装（`push offset sub_4539B0`），退出 0x41389C 复位为 0；worker 线程不安装（`seh-bridge` 已核）。translator 复制 guest x86 `EXCEPTION_RECORD`/`CONTEXT` 并抛 `SE_Exception`。
  - FP 异常码（由 `__raise_exc_ex` 或真实硬件 FP trap）若进入 C++ frame 搜索，可能经 foreign 分支到 translator；但 `__XcptFilter` 的 SEH4 帧（startup/thread）先于 C++ frame 搜索。正常默认 CW（mask 全 1）下 FP 异常被屏蔽、不会产生硬件异常；`__except1/2` 的显式 `RaiseException` 取决于数学错误路径是否触发。
  - **归属**：`_set_se_translator`、SEH4 帧、`__XcptFilter` 属于 **SEH/异常成本 slice（cost-eh / cost-fault）**；`__except1/2`/`__handle_exc`/`__raise_exc_ex` 属于 CRT FP 数学错误 helper，但其 `RaiseException` 出口与 SEH/translator 对接，也应按错误/SEH 成本登记，而不是普通 FP lowering。若最小方案将数学入口替换为 host libm，默认不会调用这些 helper，需在方案中写明“CRT 数学错误 `RaiseException`/signal/matherr 路径不保留或仅 abort”这一行为差异。
- `__fptrap` 0x506F1F 是 7 字节 `push 2; call __amsg_exit`（0x4EE375），是 cfltcvt 函数的默认 trap 指针（启动 `__cfltcvt_init` 覆盖 `0x55A3B4` 起的表）；不是 fenv API。

---

### 1.6 结论 / 选项 / 工作量粗估（只列事实、选项、影响，不裁决）

#### 1.6.1 最小 FP 实现方案（在给定前提下）

**前提（用户已定）**：x87 值统一按 host double；FP→int 的 NaN/越界 UB 允许自定义/crash；标准/文档接口可逐个实现或转发 host CRT helper；`IsProcessorFeaturePresent(10)` 两端可统一选值。**不含**：SEH/translator/EH 成本、基础翻译器的通用 x87→double 指令 lowering（但列出 FP 特有的 helper/特殊指令）。

**方案 M1（推荐的最小形状，全部替换/转发）**：
1. **表示**：guest x87 一律 double（float 写回时按 `REAL4` 舍入）；不保留 x87 寄存器栈/PC/RC/MXCSR 状态；不做 per-thread CW/MXCSR。
2. **默认 fenv**：逻辑默认 CW=0x027F（PC=53/nearest/mask 全 1）、MXCSR=0x1F80、状态字 0；`__setdefaultprecision`/`__fpmath` 可 no-op 或设模型常量；`fnclex` no-op。**host 编译合同**：`-ffp-contract=off`（或 MSVC 等价 `/fp:precise` 并检查汇编），禁 fast-math，不用 host `long double`。
3. **必须识别的 idiom**：
   - 47 个 cast pair：识别 `fnstcw; or eax,0C00h; fldcw; fistp; fldcw`（只看 set→restore 内仅一个 `fistp`），把 `fistp` 降为 `double→int32`/`double→int64` 的**向零** helper；删除 CW 指令。`+0.5` 表达式照常在默认 nearest 下计算。
   - 3 个非成对 `fistp`（0x4E6B3E/94/EB）：保留 nearest 语义，或整体替换 `sub_4E6B20/70/BD0`（或 `sub_4E6C40`）为等价的 host 表插值；不能当截断 cast。
   - `__ftol2`/`__ftol2_sse`：整体替换为 int64/int32 转换 helper（内部 nearest 初始取整不再需要）；`__ftol2_sse_excpt` 的 mask 检查入口按替换方案处理或不再可达。
4. **数学入口替换/转发**：至少覆盖业务直接调用的 126 处（§1.4.1）：`__CIsqrt/__CIsin/__CIcos/__CIlog/__CIatan/__CIexp/__CIpow/__CIfmod/_ceil/_floor/_modf/_ldexp/_frexp`；可选 `_fabs/_sqrt/_exp`（ConcRT）。用 host libm 或统一 double 实现。**替换后**：PC=64 窗口、MXCSR 快速路径检查、x87 特殊数学指令、x87 fallback 代码都不再执行。
5. **直接 x87 特殊指令**：business 的 `fsin/fcos/fpatan` 等（§1.4.2）需映射到 host 函数/helper；它们运行在默认 PC=53/nearest，未使用 CW 窗口。
6. **`IsProcessorFeaturePresent(10)`**：两端 shim 返回同一常量。**建议取 1**（SSE2 可用），前提是上面第 4 步已把会走 SSE2 快速路径的 CRT 数学/转换 helper 替换或实现；否则 1 需要翻译 SSE2，0 需要 x87 fallback/PC=64（`__ftol2`/start_11/trandisp 等）——见 §1.6.2。
7. **明确登记偏差**：
   - x87 80-bit 指数范围 → double 11-bit 指数范围（`1e200*1e200` 等边界）；
   - 若无条件保留 guest 数学代码，PC=64 窗口（§1.3.2）是 64→53 significand 偏差；M1 替换后消失；
   - host libm vs guest CRT 的逐位/NaN/errno/signal 差异；win x64 MSVC vs macOS arm64 libm 的跨宿主差异；
   - 若丢弃 CRT 数学错误路径：`__except1/2`→`RaiseException`/`_matherr`/signal、`__XcptFilter` FP 映射不保留（默认 CW 掩码全 1 时正常路径本就不触发；错误路径为行为差异/待定）；
   - FP 状态字只保留条件码语义，异常标志/低字节不模拟；业务不读它们。

**方案 M2（保留 guest CRT 数学代码，若要求更接近原始实现）**：
- 需要 per-thread x87 CW/MXCSR 状态（或至少 per-thread CW + status；MXCSR 仅 `__control87`/SSE2 快路径），按默认初始化；`start_N`/`__trandisp`/PC=64 窗口必须被模拟为临时窗口，否则接受偏差；`__ctrlfp`/`__load_CW` 等要真实实现。工作量和风险明显更大；还需要处理 x87 特殊指令/SSE2 数学代码。
- 若选择 M2，`IsProcessorFeaturePresent(10)=0` 可避免一部分 SSE2 数学快路径，但 x87 特殊指令/PC=64 仍会增加；`_memcpy/_memset` 的 SSE2 不受该标志控制。

**方案 M3（保持 x87 64-bit 精度）**：host double 不够，需软件扩展精度/双 double 等；本任务按用户已接受 x87→double 不推荐/不需展开。

#### 1.6.2 `IsProcessorFeaturePresent(10)` 取值与后果（选项）

- `10` 是 `PF_SSE2_INSTRUCTIONS_AVAILABLE`；两个 CRT init `sub_4F110F`/`sub_4F1644` 分别写 `[0x55F2E8]`/`[0x55F2E4]`；[0x55F2E8] 还控制 `__ftol2_sse_excpt`（0x4E82DC 的 `jz __ftol2`），[0x55F2E4] 控制 17 个数学快路径检查（§1.2.3）。**必须由 shim 返回同一个值；不能沿用宿主 API（win 宿主会返 1，mac 会返 0）**。
- **取 1（SSE2）**：
  - 需要：`stmxcsr`/`fnstcw` 快路径检查返回默认 MXCSR=0x1F80、CW=0x027F（或替换整个数学函数）；`__ftol2_sse` 用 x86 `cvttsd2si` 语义（向零，越界/NaN 按用户策略）；若保留 guest CRT 数学代码，需要实现/翻译 SSE2（arm64 用 NEON/scalar/helper）；`start_11`/`__trandisp` 等 PC=64 窗口仍在某些路径（exp extreme、fmod、ldexp/frexp/fabs、ceil/floor/modf fallback）或随替换消失。
  - 优点：与典型现代 x86 目标行为一致；`__ftol2_sse` 386 个业务转换走预期快路径；避免 x87 fallback 特殊指令。
- **取 0（x87 fallback）**：
  - 需要：实现/翻译 x87 fallback 数学（`start_0..5`、`__trandisp`、`__modf_default`、`__ceil_default`/`__floor_default` 等），实现 x87 特殊指令（`fsin/fcos/fpatan/fyl2x/f2xm1/fscale/fprem` 等）或替换函数；PC=64 窗口更常走；`__ftol2_sse_excpt` 直接跳 `__ftol2`；`_memcpy/_memset` 的 SSE2 仍需处理。
  - 优点：避免部分 SSE2 数学代码；缺点：x87 特殊指令/PC=64 的难度并不低，且与真实现代目标路径不同。
- **建议（选项，不裁决）**：在“替换/转发 CRT 数学”的方案里取 **1**，两端统一；这样可把数学/转换 helper 全部从 guest 机器码中换成 host/统一 helper，SSE2 与 x87 fallback 的差异都不进入正常路径，只保留 x87→double 的已登记偏差。若决定保留 guest CRT 数学代码，则 1/0 的选择应和 SSE2/x87 翻译能力一起裁决；不要仅因为 mac 无 SSE2 intrinsics 就选 0（0 仍要处理 SSE2 `_memcpy/_memset` 和 x87 特殊指令）。

#### 1.6.3 是否还需要 per-thread CW/MXCSR 状态

- **按 M1（替换/转发数学与 fenv helper）**：**不需要**。唯一持久 CW 改变是启动主线程 PC=53；本方案本就以 host double（53-bit significand）呈现全部 x87 值，默认 RC=nearest；47 个 cast 窗口降成显式向零 helper；所有 CRT 数学 helper 不再执行；没有业务 fenv API；MXCSR 无业务写。
- **按 M2（保留 guest CRT fenv/math 代码）**：**需要 per-thread x87 CW（至少）和 MXCSR（若保留 SSE2/`__control87`）状态**，因为 x87 CW/MXCSR 是 per-thread 硬件状态，`start_N`/`__trandisp` 等会读写；且新线程的初始 CW/MXCSR 值取决于 OS/线程创建（不是目标代码设置），需要定义（[待核]，见 §2）。
- **注意**：`__setdefaultprecision` 只由主线程的 `__cinit` 调用；目标用 raw `CreateThread` 创建 DirectSound/DShow 线程（`_beginthreadex` 的 MF 线程另论）。若采用 per-thread 状态，worker 线程的初始 CW/MXCSR 不能假定与主线程相同；若不采用，等于把全部线程都按 53-bit double 呈现，需登记为已接受偏差。

#### 1.6.4 需写进方案/裁决的条目（不裁决）

1. §1.7 的“默认 fenv（不模拟舍入模式/FP 异常标志）”应补充：**47 个 cast pair 按显式向零 helper lowering；3 个非成对 `fistp` 保留 nearest；`__ftol2`/`__ftol2_sse` 整体替换；PC=64 窗口（含本次补出的 `__modf_default`）在替换数学入口后消失，否则登记偏差**。
2. `IsProcessorFeaturePresent(10)` 的 guest 值（建议 1，前提是替换 SSE2 数学 helper；或按 M2 的翻译能力选）。
3. 是否保留 guest CRT 数学错误路径（`__except1/2`/`__raise_exc_ex`/`_matherr`/signal/`__XcptFilter`）；若丢弃，写明默认掩码下正常路径不触发、错误路径为差异/abort。
4. 是否接受 host libm 与 guest CRT 的逐位差异、以及 win x64/macOS arm64 宿主之间的差异；若要求跨宿主一致，需共同实现/统一库。
5. 是否保留 guest CRT 数学代码/是否引入 per-thread CW/MXCSR；若 M1，明确“不需要 per-thread 状态”。
6. 记录 x87 80-bit 指数范围、PC=64、NaN/errno/异常标志、`REAL4` 存储舍入等已知偏差（AGENTS §12.6 要求显式留痕）。
7. 直接 x87 特殊指令（`fsin/fcos/fpatan` 等）的 helper 覆盖在指令清点/翻译方案中的归属（本 slice 只指出其存在与默认 CW 环境）。

#### 1.6.5 工作量粗估（[估]，单工程师，含实现+自测，不含 SEH/translator 成本）

**范围**：在本 slice 的 FP/fenv 面上，假设基础 x87→double 指令翻译（算术/比较/load/store）由基础翻译器承担；**不含**通用 x87/SSE/MMX 指令翻译器本身、不含 SEH、不含 AGERC、不含产品级游戏路径验收。

| 工作项 | 人日 [估] | 说明 |
|---|---:|---|
| FP/fenv 模型、启动默认（CW/MXCSR/状态）、host 编译合同 | 1–2 | 默认常量、`__setdefaultprecision`/`__fpmath`/`fnclex` 处理；`-ffp-contract=off` 等 |
| 47 cast pair + 3 nearest + `__ftol2*` 识别/lowering 与 UB helper 合同 | 2–4 | 静态识别 + 截断/最近 helper；in-range 语义 + 范围外策略；测试 |
| 标准数学入口替换/转发（至少 §1.4.1 的 14 个入门、126 个调用点；含 `_modf/_ldexp` 等） | 3–6 | host libm/统一实现、异常/errno/NaN 边界；两端 |
| 业务直接 x87 特殊指令（`fsin/fcos/fpatan` 等）helper/映射 | 1–3 | 若不含在基础编译器；`fpatan` 顺序/边界 |
| 两端验证 + 自测（含 cast/nearest/PC 边界/示例回归、汇编检查、与 fp-rounding 目录的 host 实验） | 2–4 | 含已知测试路径的抽检；非全量 |
| **合计（点估约 14，范围约 9–19）** | **10–20** | 置信度中低；取决于转发范围与是否已有其它 slice 覆盖 |

- **若必须保留并翻译 guest x87/SSE 数学代码**（M2/M3）：追加约 **15–35 人日**（SSE2/NEON 数学、x87 特殊指令/状态模拟、per-thread 状态、PC=64 处理）；若要求软件 64-bit 精度，再多。
- **不确定项**：[估] 不是承诺；实际取决于 (a) 数学入口替换是否被方案接受；(b) 统一/共同数学实现还是各宿主 libm；(c) win x64 MSVC 的 FMA/转换行为（未实测）；(d) `IsProcessorFeaturePresent(10)` 选择；(e) 是否保留 CRT 错误路径；(f) 其他 slice 对 CRT helper/装载/线程/TLS 的替换是否已经覆盖部分工作。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **[待核] PC=64 窗口的运行期可见性**：`start_11`、`__trandisp1/2`、`_ldexp/_frexp/_fabs`、`__ceil_default/__floor_default`、`__modf_default` 在正常游戏/音频路径是否触发、结果与 host double 差多少；需要 win x64 / macOS arm64 的同一函数级 harness + 游戏路径 A/B（或与真实 x86-32 探针比较）。本报告只有静态事实/可达调用点，没有数值 A/B。
2. **[待核] 新线程的初始 x87 CW/MXCSR**：`__setdefaultprecision` 只在主线程 `__cinit` 调用；DirectSound/DShow 用 raw `CreateThread`、MF 用 `_beginthreadex`。若不选 M1，需要确认 Windows 新线程的 CW/MXCSR 初始值/继承行为，以及线程是否执行 x87 数学；本机 macOS arm64 无法验证 win32 线程行为。
3. **[待核] `__ftol2_sse_excpt`/`__ftol2` 运行期可达性**：`__ftol2_sse` 386 个调用点的主要路径、`__ftol2` 的 5 个调用点（含业务 2 处）是否在正常存档路径触发；如果选择替换，需确认无间接/函数指针引用旧 helper。
4. **[待核] 间接/取址调用**：本报告用 `.lst`/collapsed 的直接 `call/jmp` 和 `offset` 扫描；未发现 fenv helper 的 data 取址（`__fptrap` 有 10 个但被 `__cfltcvt_init` 覆盖），但 x86 间接调用/运行时构造的函数指针仍是下界；需要动态/更完整闭包确认。
5. **[待核] 错误/SEH 路径**：`__except1/2`→`__raise_exc_ex`→`RaiseException` 在默认 CW（mask 全 1）下是否会被数学输入触发（`[0x55B1A0]`/`_matherr` 控制），`__XcptFilter` 两个 SEH4 帧在正常/错误路径是否命中；属于运行期/SEH slice 验证。
6. **[待核] 跨宿主数学结果**：win x64 MSVC CRT vs macOS arm64 libm 的 `sin/cos/exp/log/pow/fmod` 最后一位/NaN/errno 差异；未在两平台运行同一组输入。MSVC 侧 FMA/`/fp:precise` 行为也未实测（本报告只跑过 macOS arm64 的 `hostfp`/`fma` 实验）。
7. **[待核] 目标真机 `IsProcessorFeaturePresent(10)` 值与原目标路径**：OBS 是历史 x86-32 探针；本机不能运行 win32 x86 目标。原目标在用户机器上的 SSE2 标志/实际走 SSE2 或 x87 fallback 未重测（我们可以自行选值，但若要复现原行为需确认）。
8. **[待核] SSE2 剩余代码**：即使选择 M1 替换数学入口，`_memcpy`/`_memset` 等 CRT 函数仍含 SSE2 chunks；是否全部替换/用 host CRT、或需要 translation，必须在 CRT/指令 slice 收口；本报告只指出其存在与 `[0x55F2E4]` 无关。
9. **[待核] AGERC**：按 context 延后独立研究；若纳入，AGERC 自身有 fenv/FP helper（fp-rounding 提到 AGERC `__set_statfp/__control87/__statusfp` 等），需按同一清点口径补做。
10. **[待核] 47 pair 的源码语义极端情况**：`.c` 对 inline x87 cast 的类型标注不可靠；本报告的源码类型/`+0.5` 分类来自 `.c`+asm 对照，未逐行恢复原始源码；若某站点源码并非显式 cast（例如内联的优化模式），当前只是 [推断]，但机器形态/目标宽度/窗口事实已 [已核]。

---

## 3. 复跑命令与读数清单

> 以下命令均在 `/Users/nekosu/Documents/Projects/amayui-re` 执行，2026-12-17（Asia/Shanghai）；只读，除 `.tmp/redesign-verify/fp-persistent/` 下的脚本/产物。脚本均为本次新建（保留在 `.tmp/redesign-verify/fp-persistent/`，不入库）。

### 3.1 47 对/窗口/源码分类

```bash
# 展开计数
grep -c 'or      eax, 0C00h' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# 47
awk -F'\t' '$3=="fldcw"{n++} $3=="fnstcw"{m++} END{print n,m}' \
  .tmp/redesign-verify/fp-persistent/cw-sites-expanded.tsv
# 94 48

# 本次独立复建 47 对 + 槽匹配 + 宽度
python3 .tmp/redesign-verify/fp-persistent/pair_reconstruct.py > .tmp/redesign-verify/fp-persistent/pair-reconstruct.out
head -5 .tmp/redesign-verify/fp-persistent/pair-reconstruct.out
# or sites 47 pairs 47 bad []
# total width Counter({'qword': 39, 'dword': 8})   ← PE 字节口径（fp-width-audit.md）；旧脚本按 .lst 文本仍会打 41/6（已过期）
grep -c '^CHK' .tmp/redesign-verify/fp-persistent/pair-reconstruct.out
# 47

# 窗口内指令检查
python3 .tmp/redesign-verify/fp-persistent/windows.py > .tmp/redesign-verify/fp-persistent/windows.out
tail -3 .tmp/redesign-verify/fp-persistent/windows.out
# TOTAL pairs 47 distinct inner-op signatures 10
# BAD []

# 分类表（基于 .c + PE 字节宽度；生成脚本）
python3 .tmp/redesign-verify/fp-persistent/pair_class.py \
  > .tmp/redesign-verify/fp-persistent/pair-classification.tsv
# 47 数据行；width qword 39 / dword 8；half 16 / plain 31
# ⚠ pair_class.py 的 width 列仍同源于 .lst 文本（旧值 41/6，已过期），需重生成；宽度以 fp-width-audit.md 为准

# 关键 .c 对照命令（例）
node tools/disasm.mjs --at --ea 0x4E6B20 --lines 18
node tools/disasm.mjs --at --ea 0x4E82F6 --lines 18   # collapsed 显示不足时用 PE 反汇编
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x4E82F6 0x4E836B ftol2
```

### 3.2 CW/MXCSR 清点

```bash
# collapsed 全量 CW/MXCSR（本次脚本）
python3 .tmp/redesign-verify/fp-persistent/cwsites.py \
  > .tmp/redesign-verify/fp-persistent/cw-sites-collapsed.tsv
# 表头 + 76 条：fnstcw 32、stmxcsr 19、fldcw 16、ldmxcsr 3、fnclex 2、fnsave 2、frstor 2

# 展开全量
python3 .tmp/redesign-verify/fp-persistent/cwsites_exp.py \
  > .tmp/redesign-verify/fp-persistent/cw-sites-expanded.tsv
# 表头 + 142 条：fldcw 94、fnstcw 48

# 关键常量/表类型
node tools/disasm.mjs --at --ea 0x530508 --bytes 2   # 7f 02 -> 0x027F
node tools/disasm.mjs --at --ea 0x55ad10 --bytes 4   # 3f 1b 00 00 -> 0x1B3F
node tools/disasm.mjs --at --ea 0x55af00 --bytes 4   # 3f 17 00 00 -> 0x173F
node tools/disasm.mjs --at --ea 0x55a3b0 --bytes 4   # 3f 1f 00 00 -> 0x1F3F
node tools/disasm.mjs --at --ea 0x533eca --bytes 20  # +0xE = 0x14
node tools/disasm.mjs --at --ea 0x52fe10 --bytes 20  # +0xE = 0x16

# 启动链
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x4EDB4A 0x4EDB62 cinitcall  # push 1; call __cinit
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x4EE154 0x4EE1EB cinit
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x4E7F38 0x4E7F70 fpmath
node tools/disasm.mjs --at --ea 0x52fda0 --bytes 4   # 38 7f 4e 00 -> 0x4E7F38
node tools/disasm.mjs --at --ea 0x4F2525 --bytes 40  # __setdefaultprecision: 0x30000/0x10000/0
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x506F28 0x506F87 controlfp_s
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x510D62 0x511000 control87
```

### 3.3 数学入口调用点

```bash
python3 .tmp/redesign-verify/fp-persistent/math_callers.py \
  > .tmp/redesign-verify/fp-persistent/math-callers.tsv
awk -F'\t' 'NR>1{n[$1]++} END{for(k in n) print k,n[k]}' \
  .tmp/redesign-verify/fp-persistent/math-callers.tsv | sort
# __CIsqrt 35; __CIsin 15; __CIcos 11; __CIlog 13; __CIatan 11; __CIexp 7; __CIpow 4;
# __CIfmod 1; _ceil 4; _floor 21; _modf 2; _ldexp 1; _frexp 1; _fabs 4; _sqrt 3; _exp 1;
# __ftol2 5; __ftol2_sse 386
```

### 3.4 `fnstsw`/SEH 相关

```bash
grep -c fnstsw corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 362
grep -c fstsw  corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 2
grep -oE 'test +ah, *[0-9A-Fa-f]+h?' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | sort | uniq -c
# 39 test ah, 1; 168 test ah, 41h; 46 test ah, 44h; 119 test ah, 5
grep -c 'fcomi\|fcomip\|fucomi\|fucomip' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst  # 0
python3 .tmp/redesign-verify/fp-persistent/dump.py 0x4FA18A 0x4FA2D4 xcptfilter
# 0x4FA226.. 比对 FP 异常码并映射 signal

# 本次已读文档（仅作交叉）
# .tmp/redesign-verify/fp-rounding.md、seh-bridge.md、summary.md、context.md
# docs/05-redesign/2026-12-17-lift-technical-plan.md §1.7
# docs/05-redesign/2026-12-17-lift-plan-audit.md §5.2
```

### 3.5 本机宿主实验（macOS arm64，非产品构建）

```bash
# 复用 fp-rounding 目录已有的只读实验二进制
.tmp/redesign-verify/fp-rounding/hostfp
# sizeof(long double)=8 LDBL_MANT_DIG=53 LDBL_MAX_EXP=1024
# (int)NaN=0; (int)1e30=0x7fffffff; (int)-1e30=0x80000000; (ll)1e30=0x7fffffffffffffff
# a*3 nearest=1 towardzero=0.99999999999999988898 equal=0
# 1/3 nearest/towardzero 相同；nearbyint(2.5)=2.0
```

### 3.6 本次新建的一次性脚本/产物（均在 `.tmp/redesign-verify/fp-persistent/`，不入库）

- `extract_fn.py`：按函数提取 `.c`/`.lst` 段落（`fn_<fn>.txt`）
- `pairctx.py` / `pair-classification.tsv`：47 pair 窗口上下文与分类（`pair_class.py`）
- `pair_reconstruct.py` / `pair-reconstruct.out`：从 `.lst` 独立复建 47 对、宽度、槽（**`width` 读 `.lst` 操作数文本，2026-12-17 已证过期；宽度以 PE 字节审计 `fp-width-audit.md` 为准**）
- `windows.py` / `windows.out`：set→restore 窗口内容检查
- `cwsites.py` / `cw-sites-collapsed.tsv`；`cwsites_exp.py` / `cw-sites-expanded.tsv`
- `fenv_list.py` / `fenv-list.out`：所有 CW/MXCSR 指令的上下文
- `dump.py`：按 EA 范围 dump collapsed-dis（不依赖 `.lst` 折叠行）
- `xrefs2.py` / `xrefs2.out`：fenv/math helper 的 collapsed 直接调用边
- `math_callers.py` / `math-callers.tsv`；`mathxrefs.py` / `mathowners.py`
- 其他：`classify.py`、`casts.py` / `casts.out` 等只读分析产物

---

## 4. 边界与未做

- **没有改任何 tracked 文件**；`git status --porcelain` 收口应为空（见末尾读数）。只读语料 `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`、PE 字节、`docs/05-redesign/*`、`.tmp/redesign-verify/{context,summary,fp-rounding,seh-bridge}.md` 与本目录报告。
- **没有构建产品、没有跑全量测试/ctest、没有 commit、没有起子代理**；没有运行游戏或用新翻译器做 A/B；没有在 win x64 或 macOS arm64 上跑目标程序。
- **没有复跑 OBS-20261114-14 的 x86-32 数值探针**（当前树无 `.tmp/irshape/x87/`）；PC=53 入口值、47 个 RC=向零的数值行为来自 OBS 历史 x86 记录，本次只重跑了静态指令/PE 解码与本机宿主实验。
- **没有研究 AGERC**（按 context 延后）；没有展开 AGERC 的 fenv/FP。
- **没有修改方案/审计正文**；涉及方案文字修正的条目见 §1.6.4（只列事实/选项）。
- 对 `.c` 的引用只用于源码语义的 [推断]；所有结论的锚是 EA（及本报告脚本的可复跑读数）。
- 未做的进一步取证：真实运行期路径/线程初始 CW、win64 MSVC FMA/转换实测、两平台 host libm 对比、目标 `IsProcessorFeaturePresent(10)` 原机实测、完整间接调用闭包。

---

**一句话给父级**：47 个 `or 0C00h` 序列是 MSVC 对 C/C++ 浮点→整数（int32 8 个、int64 39 个，全部向零；16 个源码先 `+0.5`）的 cast 样板，窗口内只有对应 `fistp` 使用临时 RC；真正持久的 fenv 只有启动 `__setdefaultprecision`→`__control87` 把 x87 PC 设为 53（0x027F）以及 `fnclex`，MXCSR 启动不写，业务没有持久 CW/MXCSR；PC=53 是 53 位 significand（不是 2^53 本身），PC=64 是 64 位 significand、只出现在 collapsed CRT 数学 helper（含本次补出的 `__modf_default`）；在 x87→double 下可把标准数学入口替换/转发 host helper、把 47 pair/3 nearest/`__ftol2*` 作为必须识别的 idiom，M1 替换方案不需要 per-thread CW/MXCSR（保留 guest 数学代码则需要）；FP/fenv 部分粗估约 10–20 人日（若保留并模拟 guest x87/SSE 数学代码再追加约 15–35 人日），均不含 SEH 成本。
