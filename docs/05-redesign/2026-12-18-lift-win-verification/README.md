# 2026-12-18 lift redesign — win64 待验证项实测归档

> **性质**：对 `docs/05-redesign/2026-12-17-lift-verification/` 与
> `docs/05-redesign/2026-12-17-lift-module-design/` 中此前**因本机只有 macOS arm64 而遗留的 win64 验证项**
> 的实测记录。**不是实现报告**；不改既有方案/设计/核实正文，不实现新 lift。
> **日期**：2026-12-18（Asia/Shanghai）。**基线**：`HEAD 770570bf`（main）。
> **宿主**：Windows 11 家庭版中文版，NT 10.0.26300.0（build 26300），x64；
> AMD Ryzen 7 7735H（16 逻辑核）；页大小 4096 B、分配粒度 64 KiB。
> **工具链**：MSVC 14.51.36231（`cl` 19.51.36256 x64，VS Community 2026 18.9.2）与
> clang-cl 22.1.2（target `x86_64-pc-windows-msvc`）。

## 1. 方法与口径

- 本轮由 **6 个只读切片**并行完成（每个切片一个干净 subagent）：`win-stack`、`win-threads`、`win-fault`、
  `win-toolchain`、`win-memory`、`win-loader`。共用口径见 `.tmp/lift-win-verify/context.md`。
- 全部为**一次性探针/实验**：源码、构建产物与逐项日志在 `.tmp/lift-win-verify/<slice>/`（gitignored）；
  本目录只保存报告。**没有**改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、`saves/`、`dist/`、`links/`，
  **没有**继续实现新 lift，**没有**跑产品/全量测试/游戏，**没有**动 dev 工作树。
- 标签：`[已核·win64实测]` = 本次本机编译/运行；`[已核·本机文档/代码]` = 读文档/源码；
  `[推断]` = 由已核事实推出；`[待核]` = 未核到/需新 lift 或另一端。
- **shim 口径不变**：以下所有 Windows 宿主行为只用于核对设计假设与 shim 内部实现，
  **不是 guest 可见语义来源**（`decisions.md` D2）。

## 2. 先看这个：切片索引

| 报告 | 覆盖 | 结论摘要 |
|---|---|---|
| [stack-arena-win64.md](stack-arena-win64.md) | 05 W1–W12（4G arena、SP 切换 + host TEB、`__chkstk` 大帧、17 层 C++ EH、shim 帧、SEH、同栈回调、4 线程、guard/溢出、TEB 负控、跨 switch、host API） | **W1–W12 全部有实测**：W1–W9 正向通过，W10 负面对照按预期（TEB StackBase/Limit 必需；`DeallocationStack` 对 EH/SEH/大帧非必需），W11 跨手动切栈不能传播，W12 记录 host API。见 §4 跨切片发现。 |
| [threads-tls-win64.md](threads-tls-win64.md) | 05 W13–W17、FLS/TLS/PTD/translator、TEB 栈界、WinMM 回调栈、CreateThread 生命周期、`DLL_THREAD_*` | **W13–W17 全部有实测**（真实 WinMM `timeSetEvent` 可用）；附 FLS/TLS/TEB 宿主语义与两处设计表述冲突（§4）。 |
| [fault-bridge-win64.md](fault-bridge-win64.md) | 07 P0-2（win64 arena 栈 VEH/SEH、T-A 转移、mid-prologue、栈溢出、TEB）、P0-4（translator/SEH4 搜索顺序、真实 MSVC CRT 夹具） | P0-2 **可行但 T-A 必须动态处理 RSP 对齐**；P0-4 合成模型 14/14 按预期，真实 MSVC CRT 发现 translator/SEH 的关键反例（§4）。 |
| [toolchain-fp-win64.md](toolchain-fp-win64.md) | 12 T-COMPILER/T-FP/T-EH/T-RTTI/T-PROBE/T-SOURCE(可测部分)/T-LINK；生成形状；09 FP；02 host 签名/trampoline/varargs | 两套工具链均可用；`clang-cl` 的多个 GNU 风格参数被静默忽略；FMA/handler4/RTTI 符号/Stage0 `noexcept`/x87 线程初值等均有实测（§4）。 |
| [memory-arena-win64.md](memory-arena-win64.md) | 04 E1–E4/E8、W1/W9 相关（页/guard/fault 分类/VirtualAlloc 语义/代码页） | E1–E4/E8 通过（OS 事实）；发现 `VirtualAlloc` 未对齐 hint 向下取整等与设计措辞不一致处（§4）。 |
| [loader-win64.md](loader-win64.md) | 01/10 的 Windows loader/模块/线程通知宿主语义（32 位 PE、datafile/资源/版本、DllMain 线程通知） | 32 位 PE 不能作 64 位模块装载但要自建 guest loader；datafile 句柄不是 HMODULE；DllMain 线程通知有非对称行为（§4）。 |

## 3. 与 2026-12-17 待办清单的对应

- **win64 W1–W12**：完成（`stack-arena-win64.md`）。
- **win64 追加 W13–W17**：完成（`threads-tls-win64.md`）。
- **P0-2（win64 侧）**：完成最小实验（`fault-bridge-win64.md`）；真实 guest 帧/描述符仍待新 lift。
- **P0-4**：完成合成模型 + 真实 MSVC CRT 夹具（`fault-bridge-win64.md`）；目标 guest 行为仍待反汇编/WOW64/新 lift。
- **04 E1–E4/E8**：完成（`memory-arena-win64.md`）。
- **01 §6.4 可测部分**：完成宿主 loader/线程通知读数（`loader-win64.md`）；V6–V13/AGERC 等需新 lift。
- **02 §6.3/§6.4 host ABI**：完成签名/trampoline/invoker/host-varargs 实测（`toolchain-fp-win64.md`）。
- **09 win64 FP**：完成 FMA/`/fp:precise`/cast/`long double`/fenv/x87 线程初值/host libm 采样（`toolchain-fp-win64.md`）。
- **12 T-* 探针**：完成可独立编译的探针/生成形状/链接行为；完整构建门/真实 helper TU/产品符号扫描仍需实现（`toolchain-fp-win64.md` §3）。
- **05 FLS 回调/线程通知**：完成宿主语义与模拟路径（`threads-tls-win64.md`）。
- **仍需新 lift/真机/另一端（未冒充通过）**：目标运行期计数（DirectSound/DShow/winmm/MF/ConcRT/UMS、RTTI/exception_ptr/SEH4 路径、PC=64 窗口）、真实 guest x86-32 执行、AGERC DllMain 反向回调、guest 资源/版本自建解析、V6–V13、真实 CRT `__getptd`/`_threadstartex`/`_freefls`、目标 `TranslatorGuardHandler (0x4E71D4)` 行为、`__XcptFilter` 逐码 disposition、P0-1（SSA CONTEXT，平台无关）、P0-3（macOS signal）、macOS x64/Rosetta、跨端 host libm 对照、完整 T-* 构建门、真实生成函数表/产品 exe。各报告 §3 有逐项原因与前置。
- 本轮**没有**跑 `apps/age-engine` 现有工程（实现侧 Windows not_run 属另一任务面；用户要求不继续实现）。

## 4. 会改设计假设/需要后续修订的实测发现

> 只记录，**不改既有设计正文**；后续由设计 owner 按此修正方案或登记偏差。

1. **`GetCurrentThreadStackLimits` 在本 build 不是“永远返回 OS 栈”**（stack/threads/fault 三份报告一致）：
   设过 TEB 后返回 `[TEB.DeallocationStack(+0x1478), TEB.StackBase(+0x08)]`；只设 StackBase/Limit 时返回
   `[旧 OS dealloc, 新 StackBase]` 的混合界；三字段都设 arena 时返回 arena 区间。
   `stack-arena.md` §1.2.6 / 05 §3.3.4 的推断需修正；W12 的“host 库是否依赖系统栈”结论要改。
2. **TEB StackBase/Limit 必需，`DeallocationStack` 对 EH/SEH/大帧非必需**（W10/ P0-2 多档）：
   完全不改 TEB 时 SEH/C++ EH 失败（VEH 仍能捕获）；只设 Base/Limit 即通过；
   `DeallocationStack` 主要被 `GetCurrentThreadStackLimits` 读取。宿主 CRT `printf` 在 arena 栈上若
   Base/Limit 仍指 OS 栈会 `STATUS_STACK_OVERFLOW`（threads `probe18`）→ 05 的 `HostStackSwitch` 必须设 Base/Limit，
   且 win64 stub 需预留 32 字节 shadow space。**guard/溢出行为也强依赖 TEB 三字段**：只设 Base/Limit 且
   DeallocationStack 仍为 OS 值时，栈底 guard 访问被**静默清除且不产生异常**（fault §2.5）；三字段一致时才升级为
   `STATUS_STACK_OVERFLOW(0xC00000FD)`；未提交页始终 AV 且**不自动 commit**。
3. **T-A trampoline 不能假设故障点 RSP 对齐**（fault §2.3）：叶子/部分 prologue 故障 RSP 为 `8 mod 16`；
   naive 固定 `sub rsp,40` trampoline 会在 `ntdll!RtlCaptureContext` 二次 AV；必须用 frame pointer/动态对齐。
   mid-prologue（`push rbp` 后、`sub rsp` 前；`_alloca_probe` 读 `gs:[0x10]` 探未提交页）在原型中可被 SEH/T-A 捕获。
4. **`FlsFree` 在本机 Windows 会触发回调**（threads §2.6）：对调用者线程与其它线程的非 NULL 值，
   在调用 `FlsFree` 的线程上同步执行；与 05 §3.9.1“`FlsFree` 不自动跑回调”相反。
   另：进程退出/`ExitProcess` 会对调用者线程（主线程）执行 FLS 回调，存活 worker 不执行；`DLL_THREAD_ATTACH →
   FLS 回调 → DLL_THREAD_DETACH`；LoadLibrary 之前已存在的线程不补 ATTACH 但退出时会收到 DETACH。
5. **clang-cl 22.1.2 命令行的合同陷阱**（toolchain §2）：
   `-ffp-contract=off` / `-fno-fast-math` / `-fno-exceptions` / `-fno-rtti` / `-std=c++20` / `-fno-unwind-tables`
   会被静默忽略；须 `/clang:` 或 `-Xclang`，或 `/std:c++20`、`/GR-`、`/fp:strict`。`/fp:precise` 在 AVX2 下不收缩
   FMA，`/fp:fast` 会；clang-cl 默认 `-march=haswell` 会收缩，`/clang:-ffp-contract=off` 或 `/fp:strict` 可关。
   **T-FP/T-EH/T-RTTI 的 flags 检查必须验证实际生效而非只看命令行。**
6. **`__CxxFrameHandler4` vs `__CxxFrameHandler3`**（toolchain）：MSVC 14.51 生成 `__CxxFrameHandler4`，clang-cl 用
   `__CxxFrameHandler3`；设计只点名 3，需两者都接受。Stage0 下 MSVC 无 `/EH` 时若源含 `try` 仍会生成 handler
   （C4530）；`noexcept` 抛出 fail-fast（`0xC0000409`）；`extern "C"` 在 `/EHsc` 下也 terminate，`/EHs`/`/EHa` 可传播。
7. **host RTTI off 的符号扫描需要 allowlist**（toolchain）：`/GR-`/`-fno-rtti` 下 C++ typed catch 仍会带
   `??_R0`/`_CT??_R0`；只应禁 `__RTtypeid`/`__RTDynamicCast`/`??_R1..4`/COL/`_ZTI`/`typeinfo for` 等；
   实际符号大小写是 `__RTDynamicCast`（不是 `__RTdynamiccast`）。
8. **P0-4 的真实 MSVC CRT 反例**（fault §2.9）：内层 C++ translator 抛异常后若本 frame 无匹配 catch，
   外层 SEH filter 看到的是**原始 AV**（不是 `0xE06D7363`）；若外层也是 C++ catch，translator 会被**调用 2 次**。
   `/EHs`（对应 guest `EHFlags=1`）frame 跳过 translator。目标 `TranslatorGuardHandler`（`0x4E71D4`，`.lst` 折叠）
   行为同源推断但 `[待核]`；clang-cl 的 translator 调用行为与 MSVC 不同（0 vs 2 次）。07 §3.5.2 的语义需按此补强。
9. **内存 API 细节**（memory）：`VirtualAlloc` 未对齐 hint 是**向下取整到 64 KiB 粒度**而非失败
   （04 §3.7 措辞不符）；`VirtualQuery` 的 `AllocationProtect` 是原始分配保护，不能由当前 `Protect` 反推；
   handler 看到时 `PAGE_GUARD` 位已被 OS 清除（不能靠 post-fault `VirtualQuery` 分类 Guard，需异常码/自有页表）；
   `PAGE_NOACCESS|PAGE_GUARD` 组合被拒绝（87）；本机 `PAGE_EXECUTE` 读页不 fault（不是跨版本承诺）。
10. **host libm/cast/x87 初值**（toolchain）：MSVC 与 clang-cl 的 `sin/cos/exp/log/pow/fmod` 297 条读数逐条相同
    （同一 UCRT）；NaN/`±inf`/越界 `(int)/(int64_t)` 两者均得 `0x80000000`/`0x8000000000000000`；
    main 与新建 raw/`_beginthreadex` 线程初始 x87 CW=`0x027F`（PC=53）、MXCSR=`0x1F80`，新线程不继承主线程改值；
    `IsProcessorFeaturePresent(10)` host=1。跨 macOS 的 libm 比较仍未做。
11. **Host varargs/ABI**（toolchain）：Win64 每个 vararg 占 8 字节槽；guest 64-bit/double 若走 host-varargs 例外必须
    按设计拆成两个 `u32` vararg，不能让 shim 按 u32 槽读单个 host `uint64_t`/`double`。C-compatible 签名、
    `void(*)()` 表存 + typed 调用、`/guard:cf`、O2 均可用；函数表引用的函数在 release `/OPT:REF` 下保留，
    完全无引用函数会被裁。
12. **32 位 PE/loader**（loader）：`LoadLibraryA`/`LoadLibraryExA(0)` 对 AGE/AGERC 均 `NULL+193`；
    `LOAD_LIBRARY_AS_DATAFILE`/`AS_IMAGE_RESOURCE` 可映射为只读数据/资源镜像，但句柄不是 HMODULE
    （`GetProcAddress`/`GetModuleHandle`/`GetModuleInformation` 失败）；版本/资源 API 可按文件/datafile 读，
    但这只是宿主能力，不是 guest 语义；D2 边界不变。
13. **clang-cl SEH 需 `/EHa`**（stack W6）：clang-cl `/EHsc` 下 `__try/__except` 不能捕获空指针 AV（RaiseException 可以），
    `/EHa` 才能捕获；MSVC 14.51 `/EHsc` 与 `/EHa` 都能捕获。T-EH/生成物构建合同要按工具链分别要求。

## 5. 报告与证据落点

- 逐项读数、命令、日志路径在各报告 §1/§2；未验证/阻塞在各报告 §3；边界说明在 §4。
- 一次性探针源码/二进制/日志（不入库）：`.tmp/lift-win-verify/{stack,threads,fault,toolchain,memory,loader}/`；
  共用口径：`.tmp/lift-win-verify/context.md`；父级覆盖台账：`.tmp/lift-win-verify/coverage.md`。
- 收口：本目录 7 份文件（6 份切片报告 + 本 README）与 `docs/05-redesign/README.md` 的索引行为本轮唯一新增/修改的
  tracked 内容；没有改 `apps/**`/`tools/**`/`data/**`/`corpus/**`/既有设计正文；没有改分支；没有留下根目录中间产物
  （`.pdb`/`.obj` 已清理）。本轮只提交文档（无实现代码），未推送。
