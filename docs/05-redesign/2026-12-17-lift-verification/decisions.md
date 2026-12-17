# 2026-12-17 lift redesign — 用户口径、澄清与决策

> 本文件只记录**用户明确给出的口径/裁决/澄清**，以及由这些口径产生的边界。
> 不是评估正文：评估结论在 `summary.md` 与各报告；“评估结论/待定”另列，不冒充已定决策。
> 日期均为 2026-12-17（Asia/Shanghai）。
>
> **2026-12-17 FP 宽度更正（依据 `fp-width-audit.md`）**：下引 `fp-persistent.md` 事实行的 47 对 `fistp` 宽度应为 **8×int32 + 39×int64**（原写 41×int32 + 6×int64 错）；16 个 `+0.5` 站点为 **2 int32 + 14 int64**。D9 的口径/裁决本身不变。

## A. 已确定的用户口径/裁决

| # | 决定 | 说明 |
|---|---|---|
| D1 | **平台同等** | **win x64 与 macOS arm64 同样重要**；没有“优先 win64 / 优先 x64”的说法。方案/审计里的相关措辞按此理解；两端都要覆盖。 |
| D2 | **shim 不透传** | **所有 guest 可见的 Win32 接口都必须由 shim 实现，⛔ 不透传宿主系统**（两端皆然）。Windows 系统组件（DShow/MF/WinMM/User32/GDI…）不会因宿主是 Windows 就自动成为 guest 语义来源；平台差异只在 shim 内部如何用宿主设施。 |
| D3 | **RTTI 直接支持** | RTTI 是相对闭环的逻辑，直接支持问题不大（不再作为大决策项）。Live2D 正常路径需要它。 |
| D4 | **线程范围（当前）** | 目前只考虑支持 **DirectSound + WinMM**；**WinMM 需要 shim 侧解决回调堆栈问题**。MF/ConcRT/计时器队列/UMS 及 WMV/MP4 条件路径先不支持。真线程口径不变。 |
| D5 | **签名判定** | `.c` 与 `.lst` 都不完全可靠；需自行分析语料，**以标准 x86 ABI 为准**设计分类/判定机制，语料呈现不一致再特判。 |
| D6 | **验收** | **不再考虑验收 oracle**；后续主要通过**存档跑之前的已知测试路径**。**完全一致的状态比较不需要也不可能实现**（不要求 bit-identical 状态）。 |
| D7 | **IAT** | 预期**都是编译期已知**的。静态导入可在构建期绑定 `guest_fn32`；运行时注册只留给 `LoadLibrary`/`GetProcAddress`/COM 等真正动态的目标。 |
| D8 | **EFLAGS 跨函数** | 按 CRT/标准库 helper 的内部约定处理（可手动标识/判定）；**不影响业务代码侧的生成**。 |
| D9 | **FP 口径** | ① 47 个 `fldcw`/`fistp` 序列按“标准 C++ 强制转换的编译器样板”核实（无持久 CW 状态）；② **UB（如 float→int NaN/越界）可自行选择一个行为，难以简单实现时 crash 也可以**，不必复现 x86 不定值；③ 标准/文档定义的接口在 **x87→double** 前提下逐个按情况实现（例如转发 host CRT helper）；④ `IsProcessorFeaturePresent(10)` 可自行选择一个两端一致的值，属于实现细节；⑤ PC=53 是 binary64 的 53 位 significand 精度（2^53 只是整数精度后果），PC=64 是 x87 80-bit 的 64 位 significand。 |
| D10 | **实现落点/复用** | 后续预计在 `apps/` 下的**新目录**实现；**绝大部分 shim 代码可以考虑复用/复制 `apps/emulator-lift` 中的实现**。设计可参考现有代码，但 ⛔ 不能以“旧实现是这样写的 / 旧实现依赖了某物”作为新设计的前提或必须实现的理由；每条复用须按新方案重新论证。 |
| D11 | **x87→double**（既有裁决） | 2026-12-17 审计记录的用户裁决：x87 80→double 是预期；按偏差登记。 |
| D12 | **真线程**（既有裁决） | 2026-12-17 审计记录：线程采用真线程；“具体线程清单/范围”按 D4 收窄。 |
| D13 | **AGERC**（既有裁决） | 后续独立研究，本轮不阻塞；方案中不能默认为纯 stub。 |
| D14 | **`_sprintf_s`/`_printf` route** | 2026-12-17 确认：两者保持 **T**（翻译 guest CRT），不走 R/F；调用点用 guest `g32 arg_area`/`va_list`，保留 MSVC secure CRT 语义；`wsprintfA` 仍为 S（10）host-varargs 例外；F 不用于格式化族。 |

## B. 评估结论/方向（尚未作为最终裁决写死）

- **SEH/异常完整语义成本**（`cost-eh.md` + `cost-fault-bridge.md`，合并见 `summary.md` §7）：
  - C++ EH + SEH4 完整集 **50–90 人日**（点估 65–75）；硬件异常/translator 完整集 **40–71 人日**；
    两者有 10–18 人日重叠，净合计约 **72–151 人日（中位约 110）**；最低可用集约 41–74 人日；
    建议前置 P0 去风险实验 3–6 人日。
  - 这些是 `[估]`，不是承诺；按语料全部形态估计，未按运行期可达性打折。
  - **SEH4 真实存在 39 帧**（CRT/STL/ConcRT，含 `___tmainCRTStartup` 包住 `_WinMain`）；审计“AGE 无 `__try/__except`/`__finally`”被推翻。
- **异常路径作为独立早期阶段（Stage 0）**：用户提出方向（正常主路径不依赖异常，前期识别/忽略、触发即 terminate，类似 `noexcept`）。评估结论（`cost-eh.md` §9，`summary.md` §7.1）：
  - **可独立先做，但非零成本：16–30 人日（点估 ~20–22）**；不是“只识别元数据即可”。
  - 必须保留正常帧/prologue（707 标准 EH 序言、110 `__EH_prolog3*`/107 `__EH_epilog3`、38 `__SEH_prolog4`/36 `__SEH_epilog4`）、SEH4 共享 cleanup（27/38 函数、33 个直接 call）、启动 `_InitBadAllocException`/`__ExceptionPtr` 对象模型、正常 RTTI/stdio/locale 的 SEH4 帧。
  - **正常退出本身使用 C++ 异常**：`sub_412290` 在 `GetMessageA==0` 时抛 `Command_Exit_Exception`（`0x4123C4`），同函数 catch（`0x413551`）。若所有 throw 都 terminate，正常退出会 abort；需决定特判正常退出（S0-6，约 0–3 人日）或接受“退出即 abort”的偏差。
  - `cost-fault` 的 translator/ER/CONTEXT/`SE_Exception`/per-thread translator 在 Stage 0 不需要；只需两端最小宿主 fault 捕获（安全 terminate）约 2–5 人日（接受裸崩溃可 0–2）。
  - **是否把 Stage 0 作为首阶段实现**：待方案设计/排期确认（本文件只记录评估结论与方向）。
- **FP 持久设置/接口**（`fp-persistent.md`）：
  - 47 对 = 16 个业务 `sub_*` 的 C++ FP→int 强制转换样板（8×int32 + 39×int64，均向零）；不是持久 fenv。
  - 真正持久的 fenv 只有启动项：`__cinit` → `__setdefaultprecision` → `__control87` 把 x87 PC 设为 53（CW=0x027F）；启动时不写 MXCSR。
  - PC=64 窗口全在 collapsed CRT 数学 helper（`start_11`、`__trandisp1/2`、`_ldexp`/`_frexp`/`_fabs`、`__ceil_default`/`__floor_default`、`__modf_default`）；若替换这些数学入口则窗口消失，否则登记为 64→53 精度偏差。
  - 标准接口：AGE 没有公共 C `fenv.h`/`_control87`/`_controlfp` 符号，只有内部 helper；业务直接调用标准数学入口约 126 处（`__CI*` 97 + `_ceil`/`_floor`/`_modf`/`_ldexp`/`_frexp` 29），另有 `__ftol2_sse` 386、`__ftol2` 5。可逐个替换/转发 host helper。
  - FP/fenv 部分粗估 **10–20 人日**（点估 ~14）；若必须保留并模拟 guest x87/SSE 数学代码再追加约 15–35 人日（均不含 SEH 成本）。
  - 最小形状 M1：替换/转发数学/fenv helper、识别 47 pair + 3 个 nearest + `__ftol2*`、不保留 per-thread CW/MXCSR。`IsProcessorFeaturePresent(10)` 两端统一取 1（若选择 SSE2 路径）；否则需对应实现。
- **验收 oracle**：无独立 oracle；按 D6 走存档/已知路径（`oracle.md` 保留为背景调研，不再是待裁决项）。
- **旧实现复用**：按 D10，各模块设计需给出“复用/复制/改造”候选表，并列出“不继承的旧假设”；不得以旧实现推导新需求。

## C. 明确延后/取消/不作为本轮决策

- AGERC 的独立研究：延后（D13）。
- MF / ConcRT / 计时器队列 / UMS 线程及 WMV/MP4 条件路径：按 D4 先不支持。
- 精确状态比较/独立 oracle：按 D6 取消。
- 旧 AOT 的机制（`%st`/canonical、入口派发表、trampoline、旧 ABI `Conv` 三值、旧 TLS 共享等）：不自动成为新方案前提（D10 + 方案 §2）。

## D. 仍待决 / 待设计确认

- **Stage 0 是否作为首阶段**、正常退出（`Command_Exit_Exception`）是否特判或接受 abort。
- **FP 模型**：M1（不保留 per-thread CW/MXCSR + helper/转发）vs 保留 guest x87/SSE 数学代码（追加成本）；PC=64 窗口是登记偏差还是替换 CRT。
- **SEH4/异常完整实现范围**：哪些 SEH4 帧翻译、哪些替换 CRT、哪些 abort/偏差；是否按完整集投入或先 Stage 0。
- **完整 SEH/异常预算/排期**（合并约 72–151 人日；建议先 P0 3–6 人日）。
- **win64 arena 栈实验**（W1–W12）与 macOS x64（Rosetta）验证。
- **模块技术方案**：由后续设计 subagent 产出；本文件不预判。
- **实现目录名**（`apps/` 下新目录）与构建/包结构。
- **IAT/动态模块**：静态 IAT 编译期绑定（D7）；`LoadLibrary`/`GetProcAddress`/COM 等动态目标的运行时注册范围待设计。
