# win-toolchain — win x64 验证报告（2026-12-18）

> 范围：本机 Windows 11 x64 上的一次性探针（MSVC 14.51 / clang-cl 22.1.2），不构建/不运行新 lift 产品，
> 不改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、既有 docs。全部源码/构建/日志在
> `.tmp/lift-win-verify/toolchain/`。日期：2026-12-18（Asia/Shanghai）。
> 口径：`[已核·win64实测]` = 本机本日实测；`[推断]` = 由实测推出；`[待核]` = 本机无法验证或需新实现/另一端。

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据/读数 |
|---|---|---|
| **T-COMPILER** | 两编译器均可用；C++20/链接/PDB/varargs 均可 `[已核·win64实测]` | MSVC cl 19.51.36256（工具集 14.51.36231，x64）；clang-cl 22.1.2（target `x86_64-pc-windows-msvc`）；`_MSC_VER=1951` / `_MSC_FULL_VER=195136256`；`/Zi`+`/DEBUG` 两编译器都产 PDB；`/MD` 都链 `VCRUNTIME140.dll` + `api-ms-win-crt-*`；host `...` 可用 |
| **T-FP** | 默认基线（SSE2）无 FMA；FMA 只在选中 AVX2/FMA ISA 且未禁收缩时出现；**clang-cl 合同里 `-ffp-contract=off`/`-fno-fast-math` 会被静默忽略**，须 `/clang:`/`-Xclang` 或 `/fp:strict` `[已核·win64实测]` | MSVC `/fp:precise /arch:AVX2` FMA=0；MSVC `/fp:fast /arch:AVX2` FMA=1；clang-cl `-march=haswell` 默认 FMA=1；`/clang:-ffp-contract=off` 后 FMA=0；`/fp:precise -march=haswell` 仍 FMA=1，`/fp:strict -march=haswell` FMA=0；`sizeof(long double)=8`、`LDBL_MANT_DIG=53`（两者） |
| **T-EH Full** | 两编译器均可生成 host EH 元数据并跨 17 层展开/析构 `[已核·win64实测]` | 运行：`recurse caught=42 dtors=18`、`raii int=107 double=202 none=1 dtors=3`、`rethrow=55`（两者相同）；对象有 `.pdata/.xdata`、`_CxxThrowException`、catch func、`$cppxdata`、`_TI/_CTA`；handler 本体：MSVC `__CxxFrameHandler4`，clang-cl `__CxxFrameHandler3` |
| **T-EH 普通 Stage0** | 无 host C++ EH handler；`.pdata/.xdata` 仍在 `[已核·win64实测]` | 无 try 的 Stage0 样例对象：MSVC（不传 /EH）`.pdata=4 .xdata=4`、handler 相关符号 0；clang-cl `-fno-exceptions`（被警告忽略，默认本就关闭）`.pdata=3 .xdata=3`、handler 相关符号 0 |
| **T-EH S0-6B** | 单 TU 窄 host try 可表达 `[已核·win64实测]` | 同一编译选项下只有 S0-6B TU 有 handler：MSVC `__CxxFrameHandler4` + catch=4；clang-cl `__CxxFrameHandler3` + catch=1；Stage0 TU=0 |
| **T-EH `noexcept`/`extern "C"`** | `noexcept` 抛出 → fail-fast；`/EHsc` 下 `extern "C"` 抛出也 terminate；`/EHs` 或 `/EHa` 下可传播 `[已核·win64实测]` | 终止退出码 `-1073740791` = `0xC0000409`；`/EHs` 正常运行并 `caught-c-7 caught-c-ret-9`（exit 0）；MSVC `/EHsc` 警告 C4297，clang 警告 non-throwing specification |
| **T-RTTI** | host RTTI off 下 C++ EH 正常；但 **本探针的 typed catch 在两编译器下都带 `??_R0`/`_CT??_R0` 类型描述符**，RTTI 符号扫描需 allowlist `[已核·win64实测]` | `/GR-` 对象只有 `??_R0`/`_CT`（MSVC 4/2，clang 4/2），无 `??_R1..R4`/COL；`/GR` 对照另有 `??_R1..R4`/COL 各 2；`dynamic_cast`/`typeid` 在 `/GR-` 下 MSVC 仅 C4541 警告、clang 仅 `-Wrtti` 警告，仍编译；负例对象出现 `__RTtypeid`/`__RTDynamicCast` |
| **T-PROBE** | 256KiB/1MiB 大帧都生成 `__chkstk`（win64） `[已核·win64实测]` | 两编译器对象都有 UNDEF `__chkstk` 与 `IMAGE_REL_AMD64_REL32 __chkstk` 重定位；256KiB 样例运行 `big256k=3`；1MiB 样例在默认 1MiB 栈上 `0xC00000FD` 栈溢出 |
| **T-LINK** | 函数表/指针引用保持生成函数；release 默认 `/OPT:REF` 会裁剪仅“无人引用”的函数；缺符号链接失败可检出 `[已核·win64实测]` | map：默认（无 /DEBUG）`f_keep=1 f_drop=0`；`/DEBUG` 默认 `f_drop=1`；`/DEBUG /OPT:REF` `f_drop=0`；`/OPT:NOREF` / `/INCLUDE:f_drop` `f_drop=1`；缺符号 `LNK2019`+`LNK1120` exit 1120（两者相同） |
| **T-SOURCE（可测部分）** | SSE2 intrinsics、`__m64` 类型、`long double=8` 可测；**MSVC x64 不暴露 MMX intrinsics**（头文件在 `_M_IX86`/`__MACHINEX86` 保护），clang-cl x64 可用 `[已核·win64实测]` | 两者 `ptr=8 longdouble=8 LDBL_MANT_DIG=53 m64=8`、`sse2=10,10 cvtsd=2.25`；MSVC 编 MMX 样例报 C3861（`_mm_set1_pi16`/`_mm_mullo_pi16`/`_mm_cvtsi64_si32`），clang-cl 运行 `mmx=655370`。完整 T-SOURCE（平台 `#if`/host 指针/guest-varargs 头/identity-aware/IAT 生成物扫描）`[待核]`，需生成器实现 |
| **生成形状编译** | goto/switch 状态机 + try/catch + RAII + 状态续延在两编译器 O2 下可编译、可运行、可控制状态范围；**不能 goto 进入 try** `[已核·win64实测]` | 运行两者相同：`mode=0 r=33`、`mode=1 r=113`、`mode=2 r=114`，`live=0`；对象有 handler/catch/cppxdata/`.pdata/.xdata`；对照负例：MSVC C2705 `illegal jump into 'try' scope`、clang `cannot jump...` |
| **FP cast（win64）** | O2 下 `(int)`/`(int64_t)` 对 NaN/±inf/越界 → `0x80000000` / `0x8000000000000000`（`cvttsd2si`），两编译器一致 `[已核·win64实测]` | 例：NaN/±inf/1e30/1e300 均 `i32=0x80000000 i64=0x8000000000000000`；`2147483647.0→0x7fffffff`；`2147483648.0→i32 0x80000000, i64 0x0000000080000000`；无编译告警（UB） |
| **FP 线程初值** | 本机 x64：主线程与新建 raw/CRT 线程初始均为 x87 CW=`0x027F`（PC=53）、MXCSR=`0x1F80`；新线程**不继承**主线程改值 `[已核·win64实测]` | 主线程改 `fldcw=0x0E7F`/`ldmxcsr=0x7F80` 后，新建 raw `CreateThread` 与 `_beginthreadex` 线程仍读 `0x027F`/`0x1F80`；恢复后主线程 `0x027F`/`0x1F80`；两编译器相同。`IsProcessorFeaturePresent(10)=1`（host） |
| **host libm** | MSVC 与 clang-cl（同为 UCRT）297 条读数逐条相同；/MD 与 /MT 也相同；**跨平台（vs macOS）比较本轮不做** `[已核·win64实测]` | `sin(π)=3ca1a62633145c07`、`exp(1)=4005bf0a8b145769`、`log(0)=fff0000000000000 errno=ERANGE`、`pow(2,10)=4090000000000000`、`pow(-1,0.5)=fff8000000000000 errno=EDOM`、`fmod(1,0)=7ff8000000000000 errno=EDOM` |
| **host x87 事实** | `fistp` 的 nearest/trunc 与 NaN/越界不定值、PC=53/64 的 10 字节结果均可测 `[已核·win64实测]` | `2.9`：nearest/trunc→3/2；`-0.999`：nearest→-1、trunc→0；`2.5` nearest→2（ties-even）；NaN/1e30→`0x8000000000000000`；`1/3` tbyte near53 `3ffdaaaaaaaaaaaaa800` vs near64 `3ffdaaaaaaaaaaaaaaab`；`1e200*1e200` 在两 PC 下 80 位指数都不溢出 |
| **Host 签名/trampoline/invoker** | C-compatible 签名、`void(*)()` 表存、`reinterpret_cast` 类型化调用、无 RTTI、O2、尾调用均通过 `[已核·win64实测]` | u32/u64/ptr/float/double/i8/mixed 直接与 trampoline 结果相同；`host_fn` 经 `void*` 往返可用；`tail_via_table` 生成 `jmp *%rax`（MSVC 先 load 再 jmp，clang 直接内存 jmp）；`/guard:cf` 下同样通过；`/W4` 无警告 |
| **Host varargs（A7/A24）** | 固定前缀 2 + 0–7 个 host `u32` vararg 读取正确；wrapper 转发 `va_list` 与 `va_copy` 均正确；**Win64 每个 vararg 占 8 字节槽，`uint64_t`/指针/double 不会自动拆成两个 u32 槽** `[已核·win64实测]` | 0–7 槽样例均正确；`ws2(9,10, 0x55667788, 0x11223344)` 得两槽；原生 `uint64_t` 单 vararg 被当两 u32 读得 `lo=55667788 hi=00002042`（第二槽非高位）；`double`/指针同理。两编译器相同 |

## 1. 环境与复现

### 1.1 环境

- OS：Windows 11（`ver` 报 `10.0.26300.10251`；`context.md` 记 `NT 10.0.26300.0`），x64。
- CPU：AMD Ryzen 7 7735H，8 核 16 逻辑处理器；系统页大小 4096。
- 默认 exe 栈 reserve：`0x100000`（1 MiB，`dumpbin /headers` 读数），与本报告 1MiB 帧栈溢出读数一致。
- 编译器/工具（`2026-12-18` 实测）：
  - MSVC 工具集 **14.51.36231**：`cl.exe` 版本 **19.51.36256**（x64），`link.exe` **14.51.36256.0**，`ml64.exe` 14.51.36256；VS 路径
    `C:\Program Files\Microsoft Visual Studio\18\Community`；环境由
    `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat` 提供（见 `.tmp/lift-win-verify/toolchain/ms.cmd`）。
  - clang-cl **22.1.2**（`clang version 22.1.2`, `Target: x86_64-pc-windows-msvc`），`InstalledDir=C:\Program Files\LLVM\bin`；
    使用 MSVC 14.51 的头/库（`/std:c++20`、`/EHsc`、`/GR-`、`/fp:precise` 等 cl 语法均接受）。
  - `llvm-objdump`/`llvm-nm`/`llvm-strings` LLVM 22.1.2；`dumpbin` 来自 VS。
  - 日志：`.tmp/lift-win-verify/toolchain/logs/`（下文只写文件名，均在此目录）。
- 构建类型：全部探针为 **/O2（或 -O2）、无 LTO、Release 风格**；未使用 `/Od`、`/GL`/`/LTCG`、`-flto`。
  编译选项按实验注明；未做产品构建。

### 1.2 复现命令

- MSVC 统一经包装：
  ```
  cmd /c E:\Projects\amayui-re\.tmp\lift-win-verify\toolchain\ms.cmd cl /nologo /std:c++20 /permissive- /O2 /EHsc /GR- /fp:precise /Zi /W4 /Fo:<out>\ /Fe:<out>\x.exe <src>\x.cpp
  ```
  （`ms.cmd` 内先 `call vcvars64.bat >nul`，再执行 `%*`；Stage0 见下。）
- clang-cl：
  ```
  "C:\Program Files\LLVM\bin\clang-cl.exe" /nologo /std:c++20 /permissive- /O2 /EHsc /GR- /fp:precise /Zi /W4 /Fo:<out>\ /Fe:<out>\x.exe <src>\x.cpp
  ```
- FP 合同（clang-cl）须写成：
  ```
  ... /O2 /clang:-ffp-contract=off -march=haswell ...     # 或 -Xclang -ffp-contract=off
  ```
- 反汇编/符号：
  ```
  llvm-objdump -d --no-show-raw-insn <x.obj>
  llvm-objdump -h <x.obj>
  llvm-objdump -r <x.obj>
  dumpbin /nologo /symbols <x.obj>
  dumpbin /nologo /unwindinfo <x.obj>
  dumpbin /nologo /imports <x.exe>
  ```
- 运行负例：`noexcept` 分支用 PowerShell `Start-Process -PassThru` + `WaitForExit(15000)`（超时则 kill 自己启动的进程）；
  探针进程内 `SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX)`。
- 所有源码在 `.tmp/lift-win-verify/toolchain/src/`；输出在 `out_msvc/`、`out_clang/`、`out_common/`。

### 1.3 关键日志对照

| 实验 | 主要日志（`logs/` 下） |
|---|---|
| T-COMPILER | `T-COMPILER_msvc_build.txt`、`T-COMPILER_msvc_run.txt`、`T-COMPILER_clang_build.txt`、`T-COMPILER_clang_run.txt`、`ENV_*` |
| T-FP | `T-FP_*_disasm.txt`、`T-FP_*_run.txt`、`T-FP_twotu_*`、`T-FP_hostfp_*` |
| T-EH | `T-EH_*_build.txt`、`T-EH_*_run.txt`、`T-EH_section_symbol_scan.txt`、`T-EH_clang_flagmatrix.txt` |
| T-RTTI | `T-RTTI_*_build.txt`、`T-RTTI_symbol_scan.txt` |
| T-PROBE | `T-PROBE_*_disasm.txt`、`T-PROBE_*_256k_run.txt` |
| T-LINK | `T-LINK_*_*.txt`、`out_*/link/link_*.map` |
| T-SOURCE | `T-SOURCE_*_build.txt` |
| 生成形状 | `T-GENSHAPE_*` |
| FP cast/线程/libm/x87 | `FP_conv_*`、`FP_thread_*`、`FP_pf_*`、`FP_libm_*`、`FP_x87_*` |
| ABI（签名/varargs） | `ABI_sig_*`、`ABI_varargs_*` |

## 2. 逐项结果

### 2.1 T-COMPILER `[已核·win64实测]`

- 实验：`src/t_compiler.cpp` 用同一份源在 MSVC/cl 与 clang-cl 下编译、链接、运行；打印版本宏、类型尺寸、C++20 特性（concepts/constexpr）、`snprintf`、C/C++ varargs、混合标量签名。
- 读数（`T-COMPILER_msvc_run.txt` / `T-COMPILER_clang_run.txt`）：
  ```
  MSVC: MSC_VER=1951 MSC_FULL_VER=195136256 MSC_BUILD=0 _MSVC_LANG=202002 __cplusplus=199711 CLANG=none
  clang-cl: MSC_VER=1951 MSC_FULL_VER=195136256 MSC_BUILD=1 _MSVC_LANG=202002 __cplusplus=202002 CLANG=22.1.2
  两者: _M_X64=100 _WIN64=1; size ptr=8 longdouble=8 double=8 float=4 int=4 ll=8
        LDBL_MANT_DIG=53 LDBL_MAX_EXP=1024 LDBL_MIN_EXP=-1021
        snprintf=v:42:4886718345:1.5; cpp_varargs=60 c_varargs=10 mix=7160 twice=42
  ```
  MSVC 默认不设 `__cplusplus` 为 C++20（199711），但 `_MSVC_LANG=202002` 且代码按 C++20 编译成功；clang-cl `__cplusplus=202002`。
- 目标：clang-cl `--version` 报 `Target: x86_64-pc-windows-msvc`；MSVC `cl /Bv` 报 x64 工具链、`_M_X64=100`；`dumpbin /headers` 报 `8664 machine (x64)`。
- 链接器/PDB：两编译器用 `/Zi` + `/link /DEBUG` 均生成 `.pdb`（`t_compiler.pdb`：MSVC 7,278,592 B；clang-cl 6,258,688 B）；MSVC 另生成 `.ilk`。**clang-cl 22.1.2 默认调用 `lld-link`**（`clang-cl -###` 读数：`C:\Program Files\LLVM\bin\lld-link`），不是 MSVC `link.exe`；T-LINK 的 map 实验我们另外显式用 MSVC `link.exe 14.51.36256.0` 各链接了一次，并与 clang-cl 直连（lld-link）对照（见 §2.6）。Windows 无 dSYM 产物，dSYM 属 macOS 侧，未测。
- 运行库：`cl` 不指定 `/MD` 时默认静态 CRT（`t_compiler.exe` 仅导入 `KERNEL32.dll`）；显式 `/MD` 时（`libm` 等）两编译器都导入
  `VCRUNTIME140.dll` + `api-ms-win-crt-stdio/runtime/math/locale/heap-l1-1-0.dll` + `KERNEL32.dll`；`/MT` 可用。
- 判定：通过。C++20 样例可编译运行；host C++ varargs 支持正常（详见 §2.14）；必要运行库为 UCRT（`/MD`）或静态 CRT。

### 2.2 T-FP `[已核·win64实测]`

探针 `src/t_fp.cpp`：`fma_candidate(a,b,c)=a*b+c`（a=b=`1+2^-52`，c=`-(1+2^-51)`：不收缩=0，收缩=`2^-104=0x3970000000000000`）；`reassoc=(1e30 + -1e30) + 1`（应 1.0）；`reassoc_alt=1e30 + (-1e30 + 1)`（应 0.0）；`1/3`。

| 工具链与选项 | FMA 指令数 | `fma_candidate` | `(a+b)+c` | `a+(b+c)` |
|---|---:|---|---|---|
| MSVC `/O2 /fp:precise`（SSE2 默认） | 0 | `0` | `1.0` | `0.0` |
| MSVC `/O2 /fp:precise /arch:AVX2` | 0 | `0` | — | — |
| MSVC `/O2 /fp:fast`（SSE2） | 0 | `0` | `1.0` | `0.0` |
| MSVC `/O2 /fp:fast /arch:AVX2` | 1（`vfmadd213sd`） | `3970000000000000` | `1.0` | `0.0` |
| clang-cl `/O2`（默认，SSE2） | 0 | `0` | `1.0` | `0.0` |
| clang-cl `/O2 -march=haswell`（默认） | 1（`vfmadd213sd`） | `3970000000000000` | `1.0` | `0.0` |
| clang-cl `/O2 /clang:-ffp-contract=off -march=haswell` | 0 | `0` | `1.0` | `0.0` |
| clang-cl `/O2 /fp:precise -march=haswell` | 1 | — | — | — |
| clang-cl `/O2 /fp:strict -march=haswell` | 0 | — | — | — |
| clang-cl `/O2 /fp:fast`（SSE2）或 `/clang:-ffast-math` | 0 | `0` | `1.0` | **`1.0`**（被重排） |
| MSVC `/O2 /fp:fast`（SSE2） | 0 | `0` | `1.0` | `0.0` |

- 结论：x64 基线（SSE2）没有 FMA 指令，所以默认编译不可能出现 FMA；一旦 /arch:AVX2 / -march=haswell，**MSVC `/fp:precise` 不会收缩，但 clang-cl 会（`/fp:precise` 也挡不住）**；必须 `/clang:-ffp-contract=off` 或 `-Xclang -ffp-contract=off` 或 `/fp:strict`。
- **clang-cl 参数陷阱**（`T-EH_clang_flagmatrix.txt`）：clang-cl 22.1.2 对 `-ffp-contract=off`、`-fno-fast-math`、`-fexceptions`/`-fno-exceptions`、`-fno-rtti`、`-fno-unwind-tables`、`-std=c++20` 都报
  `clang-cl: warning: unknown argument ignored in clang-cl: '...'` 并继续编译（静默忽略）；应使用 `/std:c++20`、`/EHsc`、`/EHs-`、`/GR-`、`/fp:precise`、`/clang:` / `-Xclang`。`-Xclang -fno-exceptions` 还会报错 `unknown argument`。
- 两份 TU 同合同（L6）：`gen_tu.cpp`（生成 TU 形状）与 `helper_tu.cpp`（helper/runtime TU 形状）分别以同一组 flags 编译后的 FMA 计数：
  - MSVC `/fp:precise /arch:AVX2`：gen=0 helper=0；
  - MSVC `/fp:fast /arch:AVX2`：gen=1 helper=1（负例）；
  - clang-cl `/clang:-ffp-contract=off -march=haswell`：gen=0 helper=0；
  - clang-cl 默认 `-march=haswell`：gen=2 helper=1（负例）。
  ⇒ 两 TU 确实都受同一合同影响，必须用同一组 flags。
- `sizeof(long double)`：两编译器均 8，`LDBL_MANT_DIG=53`；没有 80 位 host `long double`。
- `fesetround`（O2，`src/hostfp.cpp`；`mul3(x)=x*g_three`，`div3(x)=g_one/g_three`，输入 volatile 0.1）：
  - MSVC `/fp:precise` 与 clang-cl `/O2`（均无 pragma）读数完全相同：
    ```
    nearest    mul3=3fd3333333333334 div3=3fd5555555555555
    down       mul3=3fd3333333333333 div3=3fd5555555555555
    up         mul3=3fd3333333333334 div3=3fd5555555555556
    towardzero mul3=3fd3333333333333 div3=3fd5555555555555
    ```
    ⇒ 对运行时 volatile 输入，O2 下 `fesetround` 确实影响这两条运算（与 fp-rounding 在 macOS arm64 的“1/3 不变”不同，本机两编译器均变）。
  - 对纯常量表达式 `fma_cand(1+2^-52, 1+2^-52, -(1+2^-51))`：
    - MSVC `/fp:precise`（no pragma）：四模式均 `0`（编译期常量折叠，忽略运行时 RC）；
    - MSVC `/fp:precise` + `#pragma STDC FENV_ACCESS ON`：仍四模式 `0`，并报 `warning C4068: unknown pragma 'STDC'`（MSVC 14.51 不认识该 pragma）；
    - MSVC `/fp:strict` + 该 pragma：`nearest=0, down=8000000000000000(-0), up=3cb0000000000000(2^-52), towardzero=0`；
    - clang-cl 默认无 pragma：四模式 `0`（常量折叠）；加 `#pragma STDC FENV_ACCESS ON`（无警告）：`down=8000000000000000, up=3cb0000000000000`，即不再在编译期折叠。
  - ⇒ `#pragma STDC FENV_ACCESS`：MSVC 14.51 不支持（C4068，忽略）；clang-cl 22.1.2 支持且会改变常量折叠行为。**不能依赖它**；且 fenv 只对运行时 volatile 路径可观察。
- 判定：T-FP 通过的前提是 flags 写法修正（见 §2.15）。基线合同（不启用 FMA ISA；clang-cl 加 `/clang:-ffp-contract=off`；禁 `/fp:fast`/`-ffast-math`）可行。

### 2.3 T-EH `[已核·win64实测]`

探针：`src/t_eh_full.cpp`（RAII Guard、try/catch int/double/...、17 层递归、rethrow）、`src/t_eh_stage0.cpp`（无 try 的 Stage0 形状）、`src/t_eh_s06b.cpp`（窄 host try）、`src/t_noexcept.cpp`（`noexcept` 与 `extern "C"`）。

**Full（MSVC `/EHsc /GR-`、clang-cl `/EHsc /GR-`，O2）**
- 运行输出（两者完全相同）：
  ```
  recurse caught=42 dtors=18
  raii int=107 double=202 none=1 dtors=3
  rethrow=55
  ```
  `dtors=18` = 17 层 `recurse` 守卫 + `thrower` 守卫，跨 17 层展开成功。
- 对象检查（`T-EH_section_symbol_scan.txt`、`T-EH_*_full_syms.txt`）：
  - MSVC：`.pdata=12 .xdata=36`；`__CxxFrameHandler4`(UNDEF)、`_CxxThrowException`、catch func 24、`$cppxdata` 4、`??_R0` 4、`_CT??_R0` 2、`_TI1H/_CTA1H`、`_TI1N/_CTA1N`；
  - clang-cl：`.pdata=5 .xdata=11`；`__CxxFrameHandler3`(UNDEF)、`_CxxThrowException`、catch func 9、`$cppxdata` 4、`??_R0` 4、`_CT??_R0` 2、`_TI1H/_CTA1H`、`_TI1N/_CTA1N`。
  - **注意**：MSVC 14.51 生成的是 `__CxxFrameHandler4`，而 clang-cl 是 `__CxxFrameHandler3`；设计文本只点名 3，检查工具必须同时接受两者（handler map/CTA/ThrowInfo 均可见）。
- 判定：Full 通过（两种编译器都能生成宿主 unwind/异常表并跨帧展开）。

**普通 Stage0（MSVC 不传 /EH；clang-cl 默认 / `-fno-exceptions`）**
- `t_eh_stage0.cpp`（无 try/catch）：两者编译运行 `r=57 dtors=1`。
- 对象：MSVC `.pdata=4 .xdata=4`；clang-cl `.pdata=3 .xdata=3`；**无** `CxxFrameHandler`/`CxxThrowException`/catch func/`$cppxdata`/`??_R0`（`T-EH_section_symbol_scan.txt`）。
- `-fno-exceptions`：clang-cl 22.1.2 报 `unknown argument ignored`，但 clang-cl **默认就是 exceptions off**（不传 `/EHsc` 的 `t_eh_full.cpp` 编译直接报 `cannot use 'throw' with exceptions disabled`）。显式关闭可用 `/EHs-`（该选项下 try 报错）；`/EHsc-` 仍能编过 try 并生成 handler（不能当“关闭”用）。MSVC `-` 形式（`/EHs-`/`/EHsc-`）仍编过 try 并生成 handler，且 `/EHs-` 触发 C4530；**Stage0 的 MSVC 形态就是省略 `/EH*`**。
- **MSVC 无 /EH 但源含 try/catch**（对照 `t_eh_full.cpp`）：警告 C4530，但对象仍有 handler/catch/cppxdata（`CxxFrameHandler=1`、catch=24、`cppxdata=2`）；运行 catch 正常（`caught=42`），但跨函数展开时析构不执行（`dtors=0`）。⇒ “不传 /EH*” 不能仅凭 flag 判定 Stage0；必须检查生成源本身不含 try 且对象无 handler。
- 判定：Stage0 判据 = 对象无 host C++ EH landing pad/handler；`.pdata/.xdata` 仍存在不误判。`-fno-exceptions` 下 unwind 表仍在（MSVC 与 clang-cl 均如此）——这也正是设计 T-EH 判据所要求的。

**S0-6B 窄 host try（显式子配置）**
- `t_eh_s06b.cpp` 用 Full flags 单独编译：MSVC 对象 `CxxFrameHandler=1`、catch=4、cppxdata=1、R0=2、CT=1；clang-cl `CxxFrameHandler=1`、catch=1、cppxdata=1、R0=2、CT=1。运行 `s06b=101`。
- 同一次构建里普通 Stage0 TU 的 handler 计数为 0（上）。⇒ S0-6B 可作为显式单 TU 子配置单独检查（本机可表达）。

**`noexcept` / `extern "C"` 边界**
- 编译：MSVC `/EHsc` 警告 C4297（`extern "C"` 与 `noexcept` 函数假定不抛）；clang-cl 警告 `non-throwing exception specification but can still throw`。无错误。
- 运行（独立进程 15s 超时）：
  - `noexcept` 内 throw（`/EHsc` 与 `/EHs` 都测）：两编译器均 **无输出、exit `-1073740791`（0xC0000409 fail-fast）**；
  - `extern "C"` 内 throw：**`/EHsc` 下两编译器同样 terminate（0xC0000409）**；`/EHs` 或 `/EHa` 下正常输出 `caught-c-7 caught-c-ret-9`、exit 0。
- ⇒ `noexcept` 不能放在可传播 guest 异常的边界（与设计一致）；另外 **`/EHsc` 的 `/EHc` 语义把 `extern "C"` 当不抛**，若生成函数/边界是 `extern "C"` 且需要传播 C++ 异常，`/EHsc` 会 terminate，应改用 `/EHs` 或避免 extern "C" 传播路径。此为 06 §3.6/12 B7 需要记的实证差异。

### 2.4 T-RTTI `[已核·win64实测]`

探针 `src/t_rtti.cpp`（多态类 + 虚调用 + typed catch），`src/t_rtti_neg.cpp`（`dynamic_cast`/`typeid`）。

- RTTI off（MSVC `/GR-`、clang-cl `/GR-`）：
  - 运行：两者 `kind=2 caught-derived kind=2`（C++ EH 与虚调用正常）。
  - 对象符号（`T-RTTI_symbol_scan.txt`）：MSVC `??_R0=4, _CT??_R0=2, catch func=8, CxxFrameHandler=1`；clang-cl `??_R0=4, _CT??_R0=2, catch func=4, CxxFrameHandler=1`；**两者都没有 `??_R1..??_R4`/COL**。
  - 结论：**`??_R0` 与 `_CT??_R0` 是 typed catch 的 EH 类型描述符/CatchableType，在本探针的 RTTI off 下两编译器都出现**；T-RTTI 的符号扫描不能把这些统判为“host RTTI 泄漏”，应只禁 `__RTtypeid`/`__RTDynamicCast`/`??_R1..4`/COL（及 Itanium 的 `_ZTI`/`typeinfo for`）或对 catch 类型描述符开 allowlist（最小是 `GuestThrow` 等内部异常类型）。`_TI*`/`_CTA*` 是 ThrowInfo/CatchableTypeArray，属 EH 元数据，也不应算泄漏。
- RTTI on 对照（`/GR`）：对象在 `??_R0/_CT` 基础上多出 `??_R1..??_R4` 各 2、COL 2（两类）；运行同前。即开启 RTTI 的可辨差异是 `??_R1..4`/COL。
- 负例（`/GR-` 下 `typeid`/`dynamic_cast`）：
  - MSVC 仅警告 C4541（“unpredictable behavior”）、clang-cl 仅 `-Wrtti` 警告；**两者都编译成功**（不是错误）；
  - 该负例对象出现 UNDEF `__RTtypeid`、`__RTDynamicCast`（注意实际大小写：`__RTDynamicCast` 的 D/C 大写；设计文本写的 `__RTdynamiccast` 小写匹配不到）各 1。
  - ⇒ “dynamic_cast/typeid 禁用”不能只靠 `/GR-`；需 `/WX` + 禁止警告或源扫描/构建门。
- exe 符号扫描：`llvm-nm`/`llvm-strings` 对 RTTI off/on exe 均未得到 `??_R`/`typeinfo for`（exe 符号被裁/该字符串扫描方式不足以证明）；**对象符号扫描才是本报告的有效判据**。也未发现 exe 导入 `__RTtypeid`/`__RTDynamicCast`。
- 判定：RTTI off + C++ EH 正常；符号扫描需按上述 allowlist 调整。

### 2.5 T-PROBE `[已核·win64实测]`

- 探针 `src/t_bigframe.cpp`：`char[256*1024]` 与 `char[1024*1024]` 函数（volatile 使用，O2），另有 256B 小帧对照。
- 两编译器对象：`__chkstk` UNDEF；`llvm-objdump -r` 对两个大帧都显示 `IMAGE_REL_AMD64_REL32 __chkstk`；反汇编为 `mov eax, 0x40008/0x100008; call __chkstk; sub rsp, rax`（MSVC/clang-cl 同形）。小帧无 chkstk。
- 运行：`src/t_bigframe256.cpp` 仅 256KiB 帧，两者 `big256k=3`；完整 `t_bigframe.exe` 在默认 1MiB 栈上 exit `-1073741571`（0xC00000FD STATUS_STACK_OVERFLOW）。静态 `__chkstk` 结论不受后一运行结果影响；运行时由 stack slice 的 W3 在 arena 栈上测。

### 2.6 T-LINK `[已核·win64实测]`

- 源：`t_link_funcs.cpp`（`f_keep`、`f_drop`、`f_ref_only` 三个 `extern "C"` 生成函数形状）、`t_link_table.cpp`（`fn_table` 数据表引用 `f_keep`，`main` 直接调 `f_ref_only` 并通过表调 `f_keep`）。对象由两编译器分别 `/O2 /EHsc /GR-` 编译。主要 map 实验统一用 MSVC `link.exe 14.51.36256.0`；另以 clang-cl 默认 `lld-link` 直连同样两个 clang 对象作对照，map 计数相同（`f_keep=1 f_drop=0 f_ref_only=1`，运行 `ref=8 tbl=4`）。
- map 读数（两者相同）：
  ```
  默认（无 /DEBUG、无 /OPT）: f_keep=1 f_drop=0 f_ref_only=1
  /OPT:REF                    : f_keep=1 f_drop=0 f_ref_only=1
  /DEBUG（无 /OPT）           : f_keep=1 f_drop=1 f_ref_only=1
  /DEBUG /OPT:REF             : f_keep=1 f_drop=0 f_ref_only=1
  /OPT:NOREF                  : f_keep=1 f_drop=1 f_ref_only=1
  /OPT:REF /INCLUDE:f_drop    : f_keep=1 f_drop=1 f_ref_only=1
  ```
  运行 `ref=8 tbl=4`（两者相同）。
- 缺符号链接（`t_link_missing.cpp`）：两编译器均 `LNK2019: unresolved external symbol missing_fn` + `LNK1120`，link exit 1120，可检出。
- 判定：函数表引用住的生成函数在 release/`/OPT:REF` 下不被裁；仅“完全无人引用”的 `f_drop` 被裁。`/DEBUG` 下 link 默认保留未引用函数（Release 默认 `/OPT:REF` 只在无 /DEBUG 时？本机实测 /DEBUG 默认不裁），因此若要用裁剪负例验证 T-LINK，需显式 `no /DEBUG` 或 `/DEBUG /OPT:REF`；默认 RelWithDebInfo（含 PDB/`/DEBUG`）不会误裁函数表引用项。符号跨 TU 可见正常。

### 2.7 T-SOURCE（本机可测部分）`[已核·win64实测]` + `[待核]`

- 可测事实（`src/t_source_sse2.cpp`、`src/t_source_mmx.cpp`）：
  - 两编译器 SSE2：`ptr=8 longdouble=8 LDBL_MANT_DIG=53 m64=8`，`_mm_set1_epi32/_mm_add_epi32/_mm_storeu_si128/_mm_set_sd/_mm_mul_sd` 可用，运行 `sse2=10,10 cvtsd=2.25`。
  - `__m64` 类型两编译器 sizeof=8。
  - **MSVC x64 的 `<mmintrin.h>` 不提供 MMX intrinsic 函数**（`_mm_set1_pi16`/`_mm_mullo_pi16`/`_mm_cvtsi64_si32` 报 C3861）；原因是头文件中这些声明在 `#if defined(_M_IX86)`（`mmintrin.h:47-183`），`intrin.h` 的 `_m_pmullw` 等用 `__MACHINEX86`（`intrin0.inl.h`：非 `_M_IX86` 时展开为空）。clang-cl x64 有这些 intrinsic（运行 `mmx=655370`）。`<immintrin.h>`/`<emmintrin.h>` 两者都可用。
  - 与 09 §3.12 的“`<emmintrin.h>`/`<mmintrin.h>`/`__m64` 可用（clang 22 win64 原型验证）”对照：clang 侧成立；MSVC x64 不能依赖 MMX intrinsic 函数（`__m64` 类型可声明，SSE2 可用）。
- 需生成器/源扫描才可验证的部分（**本报告不伪造**）：平台 `#if`/intrinsics/host long double/host 指针的生成源禁用扫描；生成头区分 guest-varargs 与 host-varargs；identity-aware（EA/函数名条件）扫描；T1 IAT 直调/无 `lookup_fn32`/IAT 按需物化；生成物符号扫描的 integrate。`[待核]` 需新 lift 生成器与构建门实现。本机只证明了“如果生成源违反这些约束，编译器不会拦”（例如 `#if`/intrinsics 可编过），所以必须以源扫描为门。

### 2.8 生成形状编译（CFG + EH + RAII + 状态机）`[已核·win64实测]`

- 源：`src/gen_shape.cpp`，函数内 `goto`/`switch` 状态分派（状态 0/1/2/3），`case 0` 内有 RAII Guard 与 `try { ... guest_throw ... } catch(int)`，catch 后 `goto dispatch` 从 try/catch 块**向外**跳（合法），模拟 landing pad 设置 state 后续延。
- 两编译器 `/O2 /EHsc /GR- /Zi`（Full 形状）编译通过；运行：
  ```
  mode=0 r=33 live=0
  mode=1 r=113 live=0
  mode=2 r=114 live=0
  ```
  Guard 计数归零，说明 try 外的 RAII 在正常路径、throw 路径、catch 后续延（goto 出块）都正确析构。
- 对象：MSVC `.pdata=6 .xdata=14`、`CxxFrameHandler=1`、`CxxThrowException`、catch=4、`cppxdata=1`、`??_R0=2`、`_CT=1`；clang-cl `.pdata=4 .xdata=7`、`CxxFrameHandler=1`、catch=1、`cppxdata=1`、`??_R0=2`、`_CT=1`。异常表/handler 随状态机保留。
- 负例（`src/gen_shape_neg.cpp`，`goto` 从 try 外跳入 try 内 label）：MSVC C2705 `illegal jump into 'try' scope`（exit 2，无对象）；clang-cl `error: cannot jump from this goto statement to its label`（exit 1）。⇒ **不能跳进 try 区**；生成器必须把 try 区做成结构化区域（catch/landing pad 控制状态范围），但“从 try/catch 向外跳到公共 dispatch、catch 里设 state 再续延”在 C++ 层可行（cost-eh E8/E3 的关键可行性正例）。真正的最低成本 landing pad 形态仍需在最终生成器形状上验证 `[待核]`。

### 2.9 FP cast：`(int)` / `(int64_t)`（O2）`[已核·win64实测]`

源 `src/conv.cpp`，`__declspec(noinline)` 的 `(int)d`/`(long long)d`，输入来自 `volatile double` 数组（避免常量折叠）；两编译器 `/O2 /fp:precise /EHsc /GR- /MD /W4`。disasm 两编译器都生成 `cvttsd2si`（`FP_conv_*_disasm.txt`）。结果两编译器逐行相同（`FP_conv_msvc_run.txt` / `FP_conv_clang_run.txt`）：

| 输入 bits | `(int)` | `(long long)` | `(unsigned)` |
|---|---|---|---|
| `7ff8000000000000`（qNaN） | `0x80000000` | `0x8000000000000000` | `0x00000000` |
| `fff8000000000000`（-qNaN） | `0x80000000` | `0x8000000000000000` | `0x00000000` |
| `7ff0000000000001`（sNaN） | `0x80000000` | `0x8000000000000000` | `0` |
| `7ff0000000000000`（+inf） | `0x80000000` | `0x8000000000000000` | `0` |
| `fff0000000000000`（-inf） | `0x80000000` | `0x8000000000000000` | `0` |
| `1e30` / `-1e30` / `1e300` / `-1e300` | `0x80000000` | `0x8000000000000000` | `0` |
| `2147483647.0`（`41dfffffffc00000`） | `0x7fffffff` | `0x000000007fffffff` | `0x7fffffff` |
| `2147483648.0`（`41e0000000000000`） | `0x80000000` | `0x0000000080000000` | `0x80000000` |
| `-2147483648.0`（`c1e0000000000000`） | `0x80000000` | `0xffffffff80000000` | `0x80000000` |
| `-2147483649.0`（`c1e0000000200000`） | `0x80000000` | `0xffffffff7fffffff` | `0x7fffffff` |
| `2.5` / `-2.5` | `2` / `-2` | `2` / `-2` | `2` / `0xfffffffe` |
| `-0.0` / `+0.0` / `1e-320` | `0` | `0` | `0` |

- 无编译告警（`/W4`）。NaN/越界转换在 C++ 是 UB，但两编译器都选择 `cvttsd2si`（结果 INT_MIN/INT64_MIN 不定值）。与 macOS arm64 的饱和/NaN→0 行为不同（fp-rounding 已有记录；本报告未重测 mac）。⇒ 09 的“不用 host 裸 cast、显式范围检查 helper”仍正确；本机两编译器行为一致但仍是 UB 选择，不能当语义保证。

### 2.10 线程初始 x87 CW / MXCSR 与 `IsProcessorFeaturePresent(10)` `[已核·win64实测]`

- 源 `src/thread_init.cpp` + `src/x87.asm`（ml64 汇编 `fnstcw`/`stmxcsr`/`fldcw`/`ldmxcsr`；用 `ml64 14.51.36256` 汇编，x64 可执行 x87 读写）。两编译器运行输出相同（`FP_thread_msvc_run.txt` / `FP_thread_clang_run.txt`）：
  ```
  IsProcessorFeaturePresent(10)=1
  main initial cw=0x027F mxcsr=0x00001F80
  raw CreateThread thread cw=0x027F mxcsr=0x00001F80
  _beginthreadex thread cw=0x027F mxcsr=0x00001F80
  main after set(rc=trunc,pc53,mxrc=trunc) cw=0x0E7F mxcsr=0x00007F80
  raw CreateThread thread cw=0x027F mxcsr=0x00001F80
  _beginthreadex thread cw=0x027F mxcsr=0x00001F80
  main restored cw=0x027F mxcsr=0x00001F80
  ```
- 事实：本机 x64 主线程初始 CW=`0x027F`（PC 位=10，即 PC=53；不是 `0x037F`）、MXCSR=`0x1F80`；新建 raw `CreateThread` 与 `_beginthreadex` 线程初值同为 `0x027F`/`0x1F80`；**主线程改 CW/MXCSR 不影响新线程**（不继承）。`IsProcessorFeaturePresent(10)=1`（host；同时 3/6 也为 1）。guest shim 返回值仍由设计裁决（本轮不把 host 值当 guest 语义）。
- 与 fp-persistent §2 第 2 条关联：本机新线程初值事实已补上；若选 M2/per-thread 状态，必须由 guest 线程初始化自己设 CW/MXCSR（不能依赖继承）。

### 2.11 host libm 按位读数 `[已核·win64实测]`（跨端比较 `[待核]`）

- 源 `src/libm_probe.cpp`；返回结果经 volatile 函数指针调用以避免折叠；打印 `函数 输入bits 输出bits errno`。输入：±0、0.5、1、2、π、-1、0.1、10、100、1e300、1e-300、1e308、±inf、±NaN；二元对覆盖 pow/fmod/atan2 的 NaN/±inf/±0/普通值；一元函数 sin/cos/tan/asin/acos/atan/exp/log/log2/log10/sqrt/sinh/cosh/tanh。
- 计数：每个运行 297 行。**MSVC /MD 与 clang-cl /MD 逐行相同**；`/MT` 两者也相同；MSVC /MD 与 /MT 也相同（`FP_libm_*` 四份运行文件字节级内容相同，`Compare-Object` 无差异）。这与“两编译器链接同一 UCRT”一致；**本轮未做 macOS 对照**，因此不把它当跨端一致性证据。
- 代表读数（完整 297 行见 `FP_libm_msvc_MD_run.txt`）：
  ```
  sin in=0000000000000000 out=0000000000000000 errno=0
  sin in=8000000000000000 out=8000000000000000 errno=0
  sin in=400921fb54442d18 out=3ca1a62633145c07 errno=0
  cos in=3ff0000000000000 out=3fe14a280fb5068c errno=0
  exp in=3ff0000000000000 out=4005bf0a8b145769 errno=0
  exp in=7ff0000000000000 out=7ff0000000000000 errno=0
  exp in=fff0000000000000 out=0000000000000000 errno=0
  log in=0000000000000000 out=fff0000000000000 errno=ERANGE
  log in=3ff0000000000000 out=0000000000000000 errno=0
  sqrt in=0000000000000000 out=0000000000000000 errno=0
  sin in=7ff0000000000000 out=fff8000000000000 errno=EDOM
  pow a=4000000000000000 b=4024000000000000 out=4090000000000000 errno=0   (2^10)
  pow a=bff0000000000000 b=3fe0000000000000 out=fff8000000000000 errno=EDOM (-1^0.5)
  pow a=0000000000000000 b=0000000000000000 out=3ff0000000000000 errno=0   (0^0=1)
  fmod a=4016000000000000 b=4000000000000000 out=3ff8000000000000 errno=0  (5.5 mod 2)
  fmod a=3ff0000000000000 b=0000000000000000 out=7ff8000000000000 errno=EDOM
  ```
- 判定：记录供后续 macOS 对照；本轮不判定跨端相等。

### 2.12 x87 `fistp` 与 PC=53/64 硬件事实 `[已核·win64实测]`

源 `src/x87_probe.cpp` + `src/x87.asm`（`fnstcw`/`fldcw`/`fistp`/`fdiv`/`fmul`/`fstp tbyte`，ml64）。CW：`0x027F`=near/PC53，`0x037F`=near/PC64，`0x0E7F`=trunc/PC53，`0x0F7F`=trunc/PC64，`0x067F`=down/PC53，`0x0A7F`=up/PC53。两编译器运行相同（代码共用同一汇编）。

- `fistp`（qword/dword）读数节选（`FP_x87_msvc_run.txt`）：
  - `2.9`: near53/64 → q=3,d=3；trunc53/64 → q=2,d=2；down → 2；up → 3。
  - `-2.9`: near → -3；trunc → -2；down → -3；up → -2。
  - `-0.999`: near → -1；trunc → 0；down → -1；up → 0。
  - `2.5`: near → 2（ties-to-even）；trunc → 2；up → 3。
  - `3.5`: near → 4；trunc → 3。
  - `1e30` / `-1e30` / NaN: 六种 CW 都 → q=`0x8000000000000000`, d=`0x80000000`。
  - `2147483647.0`: q=`0x7fffffff`, d=`0x7fffffff`；`2147483648.0`: q=`0x80000000`, d=`0x80000000`。
  - **PC 位（53/64）不改变 `fistp` 整数结果**（测试值全部相同）；RC 位改变 nearest/trunc/down/up。
- 10 字节 `fstp tbyte`（显示 PC 精度差异）：
  ```
  1/3        near53=3ffdaaaaaaaaaaaaa800  near64=3ffdaaaaaaaaaaaaaaab
             trunc53=3ffdaaaaaaaaaaaaa800 trunc64=3ffdaaaaaaaaaaaaaaaa
  1e200*1e200 near53=452fda763fc8cb9ff800  near64=452fda763fc8cb9ff62d
             trunc53=452fda763fc8cb9ff000 trunc64=452fda763fc8cb9ff62c
  ```
  两者都保持 80 位指数范围（`1e200*1e200` 在 80 位有限）。PC=53/64 的尾数差异真实可见（`1/3` 低 12 位不同）。
- 判定：仅记录硬件事实；guest x87 值模型/M1/M2 决策不在本轮（设计 D9 另定）。

### 2.13 Host 签名 / typed trampoline / invoker / 尾调用 `[已核·win64实测]`

源 `src/host_signatures.cpp`（附加任务，来自 02 §6.3/§6.4）。

- C-compatible 签名：`uint32_t f(uint32_t)`、`void f(void)`、`const void* f(const void*)`、`uint64_t f(uint64_t,uint64_t)`、`float f(float,float)`、`double f(double,double)`、8 个 int 参数、`uint64_t f(uint32_t,const void*,double,uint64_t,uint32_t)`。直接调用与经表调用结果逐项相同（`ABI_sig_*_run.txt`）：
  ```
  direct u32=16; direct u64=50331661; direct f32=7 f64=7; direct i8=204
  tramp  u32=16; tramp f32=7 f64=7; tramp u64=50331661; tramp i8=204
  invoker u32=19 u64=83886101; tail=28; counter=1; voidptr roundtrip=22
  ```
  （mixed 含指针地址故只是可运行，不作数值对照。）
- 表：`struct RawEntry { uint32_t id; const char* name; void(*)() fn; }` 存统一 `void(*)()`，运行时 `reinterpret_cast<u32_u32/f32_f32/...>(fn)` 调；`/GR-`（无 RTTI）、`/O2`、`/W4` 两编译器均无警告，运行通过。`void*` 存函数指针再拨回也通过。函数指针 cast 在 C++ 标准是条件支持/UB，但 MSVC 14.51 与 clang-cl 22.1.2 实际接受并可用（无 CFI 拒绝）。
- 尾调用：`tail_via_table` 反汇编为 `jmp *%rax`（MSVC：`movq 0x10(%rip),%rax; jmpq *%rax`；clang-cl：`jmpq *0x10(%rip)`）；`invoker_u32` 同样是 `jmp` 形状。无 LTO 下也成立（测试未开 LTO）。
- `/guard:cf`：两编译器加 `/guard:cf`（编译+链接）后反复运行通过；对这些“目标是实际函数入口”的 cast 无 CFG 拒绝。（更细的 CFI 类型检查本机未启用；Windows 默认不启用。）
- 未覆盖：host sret/聚合返回（设计明确不使用，本探针不测）；异常跨越函数指针调用的展开（另见 §2.3）；DLL 跨模块。

### 2.14 Host-owned varargs（A7/A24，win64）`[已核·win64实测]`

源 `src/host_varargs.cpp`（附加任务）：固定前缀 2（`uint32_t out, uint32_t fmt`）+ N 个 `unsigned` vararg（N=0..7），shim 形状 `int wsN(uint32_t,uint32_t,...)`；另测直接 `...`、wrapper → `vformat(..., va_list)`、`va_copy`、按类型读 `u32`/指针/`uint64_t`/`double`/`u32`。

- 两编译器运行相同（`ABI_varargs_*_run.txt`）：
  ```
  ws0 out=1 fmt=2 n=0 slots:
  ws1 out=1 fmt=2 n=1 slots: 11111111
  ws2 out=1 fmt=2 n=2 slots: 11111111 22222222
  ws3 out=1 fmt=2 n=3 slots: 11111111 22222222 33333333
  ws4..ws7: 各槽依次读取正确（0–7 全通过）
  vformat out=3 fmt=4 slots: aaaaaaaa bbbbbbbb cccccccc       (wrapper_forward)
  wrapper_copy out=5 fmt=6 first=12345678 copy=12345678,9abcdef0 (va_copy)
  typed tag=7 u=deadbeef p=<ptr> q=1122334455667788 d=3ff8000000000000 u2=0badf00d
  double_only a=1 b=2 d_bits=3ff8000000000000
  u32x2_from_double a=1 b=2 lo=00000000 hi=00002042       (不是 double bits)
  pointer_as_u32x2  a=1 b=2 lo=<低32位> hi=00002042
  u64_direct_read_as_two_u32 a=1 b=2 lo=55667788 hi=00002042 q=0000204255667788
  ```
- 结论/与设计假设对照：
  - 固定前缀（`out`/`fmt`）与可变参数位置正确；第 3 个整数实参起是第一个 vararg `[已核·win64实测]`；其落在 r8/r9 后转栈是 MS x64 ABI 的说明 `[推断]`（本探针未直接读寄存器，读数只证明取值正确）；0–7 槽均能由 `va_arg(ap, unsigned)` 读出 `[已核·win64实测]`。
  - Win64 的每个 vararg 占 **8 字节槽**（`va_arg(unsigned)` 以 8 字节步进）`[推断，由下两项读数支持]`；因此按设计“每个 guest 4 字节栈槽作为 host `u32` vararg 传入”是可行的：§ 末尾 `ws2(9,10,(uint32_t)guest64,(uint32_t)(guest64>>32))` 输出 `slots: 55667788 11223344`，可拼回 64 位 `[已核·win64实测]`。
  - 但**不要把 guest 64 位/double 值作为单个 host `uint64_t`/`double` vararg 传入再让 shim 按 u32 槽读**：单 `uint64_t` 只占一个 8 字节槽（读两 u32 得到低 32 位 + 下一个 8 字节槽的无关内容），单 `double` 的 u32 读取也不是其位模式（上例 `hi=00002042`）。设计文本“64-bit/double 两槽”指生成调用点在 host 侧拆成两个 u32 vararg，实测按此方式可行。
  - 直接 `...` 与 wrapper（host 调用方 → shim host 函数，内部 `va_list`→`vformat`/`va_copy`）两种形态都正常；无 per-arity wrapper 可用（本探针每个 arity 一个函数，只是为了测槽位；实际只需一个 `...` 函数 + 静态 arity 调用点）。
  - 两编译器一致。

### 2.15 对设计的影响（不改正文）`[已核·win64实测]` / `[推断]`

1. **12 §3.4 的 clang-cl flags 需改写**（`[已核·win64实测]`）：`WinX64ClangCl` 的合同必须用 clang-cl 接受的拼写：
   - C++20/异常/RTTI：`/std:c++20`、`/permissive-`、`/EHsc`（Stage0 默认不传或用 `/EHs-`）、`/GR-`。`-fno-exceptions`、`-fno-rtti`、`-std=c++20` 在本版本被静默忽略。
   - FP：`/fp:precise` 不阻止 FMA 收缩（有 FMA ISA 时）；必须加 `/clang:-ffp-contract=off`（或 `-Xclang -ffp-contract=off`）或 `/fp:strict`；`-fno-fast-math` 被忽略，默认即无 fast-math；`/fp:fast` 会启用 fast-math（可重排）。
   - 基线默认（SSE2）无 FMA 指令，但不应依赖指令集默认；应显式禁收缩。
2. **T-EH 对象判据要接受 `__CxxFrameHandler3` 与 `__CxxFrameHandler4`**，并检查 catch func/`$cppxdata`/`.xdata` handler 数据，而不只看名字；MSVC 无 `/EH` 不保证没有 handler（源含 try 仍有）；Stage0 必须检查生成源/对象。`-fno-exceptions` 的判定在 clang-cl 需接受“默认关闭 + 警告忽略”的事实。
3. **`/EHsc` 下的 `extern "C"` 是隐式不抛边界**（C4297 警告；`/EHs`/`/EHa` 可传播）。若生成函数/边界用 C 链接且需要传播 host C++ 异常，Full 应选 `/EHs`（或保持生成函数 C++ 链接、避免跨 `extern "C"`）；`noexcept` 边界同理必须禁止。
4. **T-RTTI 扫描**：`??_R0`/`_CT??_R0`（以及 `_TI*`/`_CTA*`）是 EH 类型匹配所需，RTTI off 下也存在；禁止项应聚焦 `__RTtypeid`、`__RTDynamicCast`（大小写敏感）、`??_R1..4`、COL、`_ZTI`、`typeinfo for`；对 catch 类型描述符用 allowlist。`dynamic_cast`/`typeid` 在 `/GR-` 只警告不报错，需源扫描或 `/WX`。
5. **T-SOURCE/09**：MSVC x64 不可用 MMX intrinsics（`mmintrin.h` 函数声明被 `_M_IX86` 保护）；clang-cl x64 可用。helper 若选 intrinsics 需按此分端或全用 scalar；生成源禁 intrinsics 的约束不变。
6. **T-LINK**：默认 `/DEBUG` 下 link 默认不裁未引用函数；release（无 /DEBUG）默认 `/OPT:REF` 会裁，但函数表引用项保留。函数表必须进入链接图（数据引用）；缺符号可检。
7. **FP cast**：两 Win 编译器均 `cvttsd2si`→INT_MIN；仍属 UB，不改变“显式 helper”设计；macOS 差异已有记录。
8. **线程初值**：本机 x64 新线程默认 `0x027F`/`0x1F80`、不继承主线程；若走 M2 需自行初始化 per-thread 状态。
9. **host varargs**：Win64 每 vararg 8 字节槽、`va_arg(unsigned)` 8 字节步进；生成点必须把 guest 64-bit/double 拆成两个 u32 vararg（设计如此，实测可行）；不要依赖 host 聚合/`uint64_t` vararg 的槽拆法。
10. **`#pragma STDC FENV_ACCESS`**：MSVC 14.51 不支持（C4068），clang-cl 支持；不应作为合同基础。

## 3. 未验证 / 阻塞 / 需其他端或新实现

- **完整 T-* 构建门**：尚未在构建系统里实现 `build_config.json`、flags 记录、T-FP 覆盖实际 09 helper/runtime TU、T-EH/T-RTTI 自动符号扫描、T-SOURCE/identity-aware 生成物扫描、T-LINK 表引用检查。本轮只做一次性探针；`[待核]` 需新 lift 实现。
- **T-FP 的实际 09 helper/runtime 源**：只验证了两个合成 TU（gen/helper）；实际 helper/runtime 源未生成/未存在。`[待核]`。
- **T-EH/SEH4 真实 guest 语义**：玩具 C++ EH 与 17 层展开已测；real guest EH 元数据翻译、SEH4、`__CxxThrowException` 替换、DLL/CRT 边界未测，且本轮禁止实现新 lift。`[待核]`。
- **arena 栈/自定义栈上的异常展开**（W4/W5/W7/W11，05）：仅在默认 1MiB 栈上测玩具展开；arena 栈（4G 对齐）与手动 SP 切换后的 host unwind 未测。`[待核]`，归 stack slice。
- **W3 运行期**：只确认静态 `__chkstk` 生成与默认栈 1MiB 上 1MiB 帧溢出；arena 栈上的 `__chkstk` 行为由 stack slice 测。`[待核]`。
- **T-LINK 真实生成物**：未用真实生成函数表/大量符号/地址取用/回调表/ASLR/固定基址/`/LTCG`/`/GL`/`-flto` 测；只测 toy 跨 TU 表。`[待核]`。本轮未测 LTO（设计默认非前提下）。
- **T-RTTI exe 符号扫描**：`llvm-nm`/`llvm-strings` 对本机 PDB-less exe 无效；对象级扫描有效。真实产品的符号扫描工具/allowlist 格式未实现。`[待核]`。
- **host libm 与 macOS 的对照**：本轮只生成 Windows 侧 297 行读数；跨端比较（含 NaN payload/ULP/errno）未做；`HostLibmDifference` 的最终清单需两端同跑。`[待核]`。
- **guest FP 语义**：47 pair / 3 nearest / PC=64 窗口运行期/`__ftol2*`/`_strgtold12_l` 的影响未测（只有 host x87 与 host cast 事实；设计 D9/M1 另定）。`[待核]`。
- **`IsProcessorFeaturePresent(10)` 的 guest 值**：本机 host 返回 1；shim 应返回 1 还是 0 是设计/ shim 裁决，未在本轮决定，也不把 host 行为当 guest 语义。`[待核]`。
- **`#pragma STDC FENV_ACCESS`/fenv 的更广验证**：仅测了少数表达式与常量折叠；MSVC 不支持该 pragma 的结论来自 C4068；更多 fenv API、逐 op 顺序风险未测。`[待核]`。
- **dSYM/macOS 工具链**：Windows 无法产 dSYM；macOS 的 clang/FMA/fenv/新线程初值/arm64 行为已由 2026-12-17 报告记录，但本报告未重测，不能互相外推。`[待核]`（跨端）。
- **C++20 支持深度**：只编译了 concepts/constexpr/STL 样例，未逐个 C++20 特性扫；两编译器均以 C++20 模式成功。`[推断]` 足够满足“C++20 样例可编”，但非穷尽。
- **sret/聚合返回**：设计不使用，本探针未测；host `void*`/`void(*)()` 往返仅在 toy 表验证。`[待核]`（若未来改设计）。
- **`/guard:cf` 以外 CFI**：未启用 /fsanitize=cfi（Windows 也不常用），无 CFI 拒绝证据仅限本机默认与 `/guard:cf`。

## 4. 边界与未做

- 没有修改任何 tracked 文件；未 commit；未改分支；未动 `apps/**`、`tools/**`、`data/**`、`corpus/**`、既有 `docs/**`；未构建/运行新 lift 产品；未跑 `apps/emulator-lift`/`apps/age-engine`；未跑 `pnpm test`/`pnpm verify`/全量 `ctest`；未启动游戏、未动 `saves/`、`dist/`/`links/`。
- 所有源码、对象、exe、日志、map 均在 `.tmp/lift-win-verify/toolchain/`（`src/`、`out_msvc/`、`out_clang/`、`out_common/`、`logs/`、`ms.cmd`）。
- 探针运行中的一次 clang-cl 链接在仓库根产生了 `vc140.pdb`（未跟踪），已删除；收尾 `git status --porcelain` 仅显示本报告所在的未跟踪目录
  `docs/05-redesign/2026-12-18-lift-win-verification/`（该目录同时含其他 slice 的报告，本 slice 只新增
  `toolchain-fp-win64.md`）。
- 参考了：`.tmp/lift-win-verify/context.md`；`12-build-validation.md` §2.4/§3.4/§3.5/§6.2–6.4；`09-fp.md` §3.12/§6；
  `08-rtti-exceptionptr.md` §6.4；`06-eh-seh.md` §3.6；`02-function-abi.md` §6.3/§6.4；
  `2026-12-17-lift-verification/fp-rounding.md`、`fp-persistent.md`、`summary.md` §4、`decisions.md`。
- 日期/平台口径：2026-12-18、win x64 本机；所有 `[已核·win64实测]` 仅适用于本机/本工具链版本/本日，不外推其他 Windows 版本或 macOS。
