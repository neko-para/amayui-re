// emulator-lift · S7/IAT：`call *<IAT 槽>` 的**栈清理字节**（生成期专用）
//
// ★ 为什么要这张表（REQ-01M86NMT0YJ9V78XS2DZZV364Q 的 design §1 / §2）：
//   间接 `call` 之后 esp 能不能继续记账，取决于**callee 在返回地址之外多弹了多少字节**。
//   静态上那件事只有两种来源：① callee 的 `retn imm16`（跨单元已知时已在用，见
//   `lift_struct.cpp` 的 ①）；② **导入槽** —— 槽里是宿主 shim，它的清理字节由
//   `ShimDef::conv/argc` 决定（运行期 `invokePrepared` 的 `stdcall_bytes`）。
//   本文件做 ②：build 期把 PE 导入表 × `ShimRegistry` 交叉成 `槽 EA → IatRow`。
//
// ★ 单一真源：`cleanup = (conv == Conv::Stdcall) ? argc*4 : 0`
//   —— 与 `src/runtime/shims.cpp` 的 `invokePrepared` **同一条式子**（`ShimCall::stdcall_bytes`）。
//   ⇒ ⛔ 不按微软文档手写 `导入名 → conv/argc` 表（那会是第二份真源，漂了没人发现）；
//   ⛔ 也不解析 `add(...)` 的源码（跨行 / 宏 / 重载 / `registerImportGaps` 是生成物 ⇒ 必漂）。
//
// ★ 这是**生成期**的表：运行期**不用**它（运行期的事实源仍是 `ShimRegistry` 自己）。
//   `buildIatModel` 是纯函数：不读 `.text` / 不读 `.lst` / 不跑 `bind()` / 不发 stub EA。
//   ★ 为什么**不**跑 `bind()`：那需要 `GuestMemory` + 桩页，而且会让结果依赖"stub EA 的
//   发号顺序"（本机制**不需要** stub EA —— 判据只有槽 EA 与清理字节）。
//
// ★ `modelled == false` 的三种情形（都必须保守 ⇒ 调用点仍把 esp 标成未知）：
//   ① 该导入在注册表里查不到（`bind()` 现场补的"裸缺口"）或 `fn == nullptr`（执行即 trap
//      ⇒ 它不是一个"会返回的 callee"）；
//   ② 该 shim 会 `take_control`（自己安排下一条 esp / eip，`invokePrepared` **不**弹参）；
//   ③ 不是"纯绝对地址的 IAT 槽"（寄存器 / 基址 / 段前缀 / 表里没有的绝对地址）——
//      这一条由 `iatOf()` 返回 `nullptr` 表达，不建行。
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "core/insn.h"
#include "core/shims.h"

namespace lift {
class ShimRegistry;
struct PeImage;
namespace aot {

// 一个导入槽的模型行。`slot_ea` 是**镜像里那 4 字节**的 guest EA。
struct IatRow {
    std::uint32_t slot_ea = 0;  // image_base + PeImportInfo::iat_rva（image.h 的 :32 + :48）
    std::uint32_t cleanup = 0;  // (conv == Conv::Stdcall) ? argc*4 : 0（= shims.cpp 的 stdcall_bytes）
    Conv conv = Conv::Stdcall;  // 只进报告 / 诊断（判据只用 cleanup）
    std::int32_t argc = 0;      // 同上
    bool modelled = false;      // false ⇒ 运行期会 trap 或 take_control ⇒ 调用点必须仍取 kUnknown
};

using IatModel = std::map<std::uint32_t, IatRow>;

// 纯函数：PE 导入表 × 注册表。（名字归一与 `ShimRegistry::bind()` 逐字相同：
// 按序号导入的条目在注册表里叫 `#<n>`，模块名 / 函数名大小写不敏感。）
IatModel buildIatModel(const ShimRegistry& shims, const PeImage& img);

// 读数（`[shim-meta]` 行；⛔ 只进读数、不进判据）：`imports` = 导入条目数，
// `modelled` = 可建模的槽数，`unmodelled` = 其余（缺口 / take_control）。
struct IatModelStats {
    std::uint64_t imports = 0;
    std::uint64_t modelled = 0;
    std::uint64_t unmodelled = 0;
};

inline IatModelStats iatModelStats(const IatModel& m) {
    IatModelStats s;
    s.imports = m.size();
    for (const auto& kv : m) {
        if (kv.second.modelled) ++s.modelled;
        else ++s.unmodelled;
    }
    return s;
}

// `call` 的操作数 → "纯绝对地址"的槽 EA（**唯一一份**判据；`iatOf` 与 B2′ 的直呼识别共用）。
// 判据**全部**来自 `Operand` / `MemOperand`：
//   ⛔ 不看助记符、⛔ 不看 `.lst`、⛔ 不看 EA 的数值是不是"像导入"。
// 只接受"纯绝对地址"（`absolute` ⇒ base/index 都空，见 `runtime/decode.cpp` 的 :427），
// 且不带 fs/gs 段前缀 —— 其余（`call *%eax` / `call *0x10(%ecx)` / `fs:`）都是运行期才知道的目标。
inline bool absoluteSlotEa(const Operand& op, std::uint32_t* ea) {
    if (op.kind != OpKind::Mem) return false;  // 寄存器间接
    const MemOperand& mo = op.mem;
    if (!mo.absolute || mo.index != Reg::None || mo.seg_fs || mo.seg_gs) return false;
    *ea = mo.disp;
    return true;
}

// `call` 的操作数 → 模型行。先过上面那条（行为逐字不变），再查表。
inline const IatRow* iatOf(const Operand& op, const IatModel& m) {
    std::uint32_t ea = 0;
    if (!absoluteSlotEa(op, &ea)) return nullptr;
    const auto it = m.find(ea);
    return it == m.end() ? nullptr : &it->second;
}

// =====================================================================================
// ★ AOT v13 / S1b（`REQ-01M9R2K5NYTBZAGJEP1G009TA1`）：**迁移清单**（构建期常量；发射器消费）
//
// 判据 = 需求单的硬约束 + 设计单 §13.7 的 S1：
//   ① stdcall；② 无回调（不在 `kTakeControlImports`，且实现不调 guest 回调）；③ 无浮点返回；
//   ④ （**历史限制，B1 起失效**）早期批次曾要求"不写 guest 内存"；S0 的 wsprintfA / S2 的
//      ReadFile / SetFilePointer 与 B1 六槽已确立"壳与 U 体调同一个 shim 实现"的口径 ⇒
//      壳不拦截 guest 写，写 guest 内存**不是**入单障碍（设计复审 P1-5）。现行判据 = 无 guest
//      回调 / 不 `take_control` / 不依赖 `GuestCallStack`；回归时不再按"写不写 guest 内存"筛。
//   ⑤ 在 **D 体**里有 `call [IAT 槽]` 站点（否则薄壳没有调用点可挂 —— 这是 S1b 的形状前提）。
//   ★ S4b 起：WndProc 家族的回调生产者已迁同步调用（Normal 不再改续接形状），按下方 S4b 段入单；
//     判据 ②（"无回调"）仍约束其余未迁的 `kTakeControlImports` 槽。
//
// ★ 2026-12-14 裁决（修订旧判据 ②「无快速路径」）：**不再按** `fastShimFor` 排除槽。
//   `shim_shell_slots`（本清单）是 **D 体**壳清单；`clock_direct_sites` / `peek_direct_imports`
//   是 **U 体**直呼叶子（`lift_gen.cpp` 分别从 `import_call_sites` / `PeekDirect` 导入建，
//   与本清单的构造互相独立）⇒ 把 `timeGetTime` 加进壳清单**不改** `clock_fast` / `peek_fast`
//   （U 体的寄存器来源站点仍走 `@lift_clock_ms_direct`）。
//   `PeekMessageA` 同理；本轮（`0x4B92F0` 站点集）没有它的站点，所以不加。
// ★ 为什么不是需求单的最初候选 `kernel32!GetCurrentThreadId`（读数见 S1 报告 §2）：
//   它在 boot-240 里**真被调用 4 次**，但调用点全部是 `jmp [IAT 槽]` 的导入 thunk
//   （`0x5C34FE`）—— D 体里**没有** `call [IAT 槽]` 站点 ⇒ 13.3.2 的形状挂不上。
//   按同一条判据在"**26 根的 D 体里真有 `call [IAT 槽]` 站点**"的 5 个导入里筛：
//     `GlobalFree`(1 参) / `SetFilePointer`(4 参) / `ReadFile`(5 参) / `wsprintfA`(varargs)
//     都会写 guest 内存（堆元数据 / `lpDistanceToMoveHigh` / 缓冲区）⇒ 只剩 `CreateFileA`
//     （7 参 stdcall，只读 guest 串；无回调 / 无浮点 / 无快速路径 / 不写 guest 内存）。
//   ⚠ 它**不是 0 参** ⇒ 需求单的 esp 断言是 `sp + 4 + 28`（不是 `sp + 4 + 0`）；见报告 §3。
//
// ★ S5 时**清空本清单**（"改成全量槽"由 S5 的收口单定）。
// ⛔ 本清单只决定"哪些槽的 `call [IAT 槽]` 站点换成真调用"；不在清单里的槽一个字节都不变。
//   入口 EA / 槽 EA 的口径 = `PeImage::imports`（与 `import_slots` / `bind()` 同一条遍历序）。
//
// ★ AOT v13 / S0（REQ-01M9R8E746D8MJPTZY00TDRZ7P）：第二个迁移槽 = `user32!wsprintfA`
//   （`Conv::Varargs` = 机械 cdecl / caller 清栈、写 `lpOut`、无快速路径 / 回调 / 浮点）。
//   为什么是它：boot-240 里 3077 次调用，**热站点全在 `0x434FA0` 的旧 ABI body** 里
//   （`ret = 0x434FB2` × 3063）；S0 的"call 的 resume 在分量外 ⇒ HANDOFF"让 `0x434FA0`
//   第一次能进 D 体 ⇒ 这个槽才第一次有一个**热**的 D 体站点（判据 = `shim-shell`）。
//   ⚠ 它不满足上面 S1b 的 ①/④（不是 stdcall、且写 guest 内存）：S1b 的判据是"S1 的零行为变化"，
//     本槽是 S0 的**判据载体**（`shim-shell ≥ 3000` 证明热站点真的进了 D 体），
//     而 cdecl 的栈口径与 S1b 同一条实现式子：`stdcall_bytes = 0` ⇒ `%ShimOut.esp = sp + 4`。
// =====================================================================================
namespace shim_shell_detail {
inline char lowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}
inline std::string lower(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (const char c : s) o.push_back(lowerAscii(c));
    return o;
}
// 与 `shims.cpp` 的 `normalizeModule` / `shim_fast.h` 的 `stripDll` **同一条规则**
// （小写 + 去掉尾部 `.dll`）：PE 写 `KERNEL32.dll`，注册表写 `kernel32`。
inline std::string normalizeModule(std::string_view m) {
    std::string o = lower(m);
    if (o.size() > 4 && o.compare(o.size() - 4, 4, ".dll") == 0) o.resize(o.size() - 4);
    return o;
}
}  // namespace shim_shell_detail

// 这个导入是不是**被选槽**（名字大小写不敏感，模块名按上面的归一规则）。
//
// ★ AOT v13 / S5 预备（2026-12-14）：把"**26/28/50 根里确有 D 体 `call [IAT 槽]` 站点、且不是
//   回调生产者 / 不是 x87·SSE 返回**"的槽**逐槽**迁到 `%ShimOut` 薄壳。
//   判据与取证（站点 / 调用次数）见 `.tmp/radical-aot/p35/migrate-report.md` §1 / §2。
//   ⛔ 这是**显式清单**，不是"全部槽"：清单外的槽一个字节都不变（S5 收口时才逐槽决定全量）。
//   ★ AOT v13 / S4b：WndProc 家族的 6 个回调生产者（CreateWindowExA / DestroyWindow /
//      ShowWindow / UpdateWindow / SendMessageA / DispatchMessageA）已把宿主→guest 回调迁到
//      **同步调用**（`@lift_call_guest_sync`；DispatchMessageA 是 S4a）⇒ Normal 不再改续接形状，
//      可以像普通壳槽一样入单（见下面 S4b 段）；OFF / 结构不可用时 shim 仍走旧
//      `GuestCallStack` 路径（fallback 保留），而 OFF 没有 D 体 / 壳，本清单只影响 ON 的 D 体。
//   ★ U2 起：`EnumFontFamiliesExA` 的**正常路**也已迁同步调用（`gdi32_font.cpp` 的宿主循环；
//      旧 `GuestCallStack` 仅作 OFF / 无哨兵 fallback）；**B2a（2026-12-16）已入本清单**
//      （ON 有哨兵 ⇒ D 壳走 Normal）。`0x45F6C0` 仍因同函数其它未入壳 GDI 槽留在 U 体，
//      本批只改壳清单 / D 覆盖，不解锁该调用方（见 `.tmp/v13-c2/s5-b2a-impl.md`）。
//   ⛔ 其余回调生产者：`kTakeControlImports` 的 `EnumSystemLocalesA`（B5a）还没迁同步，壳的
//      HANDOFF 语义会改掉那条续接形状；`RaiseException` / `RtlUnwind` 是已知 SEH 业务路径，
//      2026-12-16 用户裁决后按现有 D 壳 status3→HANDOFF 入壳（见文件末尾 B2余+B5b 段）。
//   ★ 2026-12-14 裁决：旧的"快速路径排除"不再是入单判据。`shim_shell_slots` 是 **D 体**壳清单，
//      `clock_direct_sites` / `peek_direct_imports` 是 **U 体**直呼叶子（`lift_gen.cpp` 的两处
//      构造与本清单独立）⇒ 把 `timeGetTime` 加进壳清单**不改** `clock_fast` / `peek_fast`。
//      `PeekMessageA`：**B2a（2026-12-16）已入本清单**（D 体站点）；`fastShimFor` = PeekDirect 的
//      U 体直呼叶子集合与 `clock_direct_sites` / `peek_direct_imports` 构造**不变**；`0x4B92F0`
//      当时无站点只是 2026-12-14 的说明，入单按 D 体实际站点逐槽决定。
inline bool shimShellMigrated(std::string_view module, std::string_view name) {
    const std::string m = shim_shell_detail::normalizeModule(module);
    const std::string n = shim_shell_detail::lower(name);
    // S1b：`kernel32!CreateFileA`（stdcall / 不写 guest 内存 ⇒ S1 的零行为变化）。
    if (m == "kernel32" && n == "createfilea") return true;
    // S0：`user32!wsprintfA`（varargs = cdecl；见上面的 S0 段）。
    if (m == "user32" && n == "wsprintfa") return true;
    // -----------------------------------------------------------------------------------
    // ★ S5 预备批次 1：26/28/50 根里**尚未**迁移、且满足全部判据的 4 个槽。
    //   逐槽理由（站点 / boot-240 调用次数 / 为什么可迁 → migrate-report §1 的表）：
    //   · `kernel32!SetFilePointer`（stdcall / argc 4）：1 个 D 体站点（0x4014BB），149 次；
    //     ⚠ 条件写 `lpDistanceToMoveHigh`（`kernel32_file.cpp:1734`）—— 写 guest 内存**不是**迁移
    //       障碍（S2 的 wsprintfA 已建立先例：壳与旧路是**同一个** shim 实现）。
    //   · `kernel32!ReadFile`（stdcall / argc 5）：26/28 根 1 个站点（0x40162D）5 次，
    //     50 根多一个站点（0x4036CC）6 次；写 `lpBuffer` / `lpNumberOfBytesRead`。
    //   · `kernel32!GetFileAttributesA`（stdcall / argc 1）：仅 50 根 1 个站点（0x404925），0 次。
    //   · `user32!GetClientRect`（stdcall / argc 2）：仅 50 根 1 个站点（0x404E74），0 次。
    //   四者**都**：不在 `kTakeControlImports`、`fastShimFor` = None、返回值只走 EAX、
    //   已实现（`fn != nullptr`）。
    // -----------------------------------------------------------------------------------
    if (m == "kernel32" && n == "setfilepointer") return true;
    if (m == "kernel32" && n == "readfile") return true;
    if (m == "kernel32" && n == "getfileattributesa") return true;
    if (m == "user32" && n == "getclientrect") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / S5 前置 A（`REQ-01M9RS451CP1XY2CZJ4BFABZE4`）：**经导入 thunk 的站点**所用的 5 个槽。
    //   它们**不是**上面那批 `call [IAT 槽]` 站点（`absoluteSlotEa` 命不中）—— 站点操作数是 poly 段的
    //   `j_<name>` thunk EA，thunk 的唯一指令才 `jmp [槽]`。逐槽证据（`.lst` 的 PE 原始字节 + 运行期
    //   `[step] mode=0` 直方图，见 `.tmp/radical-aot/p35/prereqA-report.md`）：
    //   · `kernel32!GetFileSize`（stdcall / argc 2；槽 `0x0051D110`，import#94）
    //     ← thunk `0x005C30AE` = `j_GetFileSize_0`（`FF 25 10 D1 51 00`）。26/28 根 56 次、50 根 56 次。
    //   · `kernel32!GetDriveTypeA`（stdcall / argc 1；槽 `0x0051D174`，import#119）
    //     ← thunk `0x005C31F8` = `j_GetDriveTypeA`（`FF 25 74 D1 51 00`）。仅 50 根 2 次。
    //   · `kernel32!GetLogicalDrives`（stdcall / argc 0；槽 `0x0051D178`，import#120）
    //     ← thunk `0x005C31FE` = `j_GetLogicalDrives`（`FF 25 78 D1 51 00`）。仅 50 根 1 次。
    //   · `kernel32!GetVolumeInformationA`（stdcall / argc 8；槽 `0x0051D170`，import#118）
    //     ← thunk `0x005C31F2` = `j_GetVolumeInformationA`（`FF 25 70 D1 51 00`）。50 根 1 个静态站点、
    //       本趟 **0 次执行**（`sub_404820` 的盘符探测分支）。
    //   · `user32!MessageBoxA`（stdcall / argc 4；槽 `0x0051D3A4`，import#235）
    //     ← thunk `0x005C35C1` = `j_MessageBoxA`（`FF 25 A4 D3 51 00`）。同上：1 个静态站点、0 次执行。
    //   五者**都**：不在 `kTakeControlImports`（`lift_iat.cpp` 的 10 项回调名单独兜；本批是回调迁移前
    //   的槽，清单后续 S4b 段才加入 WndProc 家族 6 个已迁同步的回调槽）、
    //   `fastShimFor` = None（快速路径 `clock_fast` / `peek_fast` 结构性未动）、返回值只走 EAX、已实现。
    //   ⛔ 这是**逐槽**显式清单，不是"全部导入 thunk"（328 个）：清单外的 thunk 槽**没有旧路可退**
    //      （S5a 删掉了 `mode 0` + 五分类）；想走壳就必须在这里逐槽入单，否则生成期响亮 fail。
    //   ⛔ 上面已经入单的槽（`createfilea` 等）不再重复写（判据是名字，重复行没有语义）。
    // -----------------------------------------------------------------------------------
    if (m == "kernel32" && n == "getfilesize") return true;
    if (m == "kernel32" && n == "getdrivetypea") return true;
    if (m == "kernel32" && n == "getlogicaldrives") return true;
    if (m == "kernel32" && n == "getvolumeinformationa") return true;
    if (m == "user32" && n == "messageboxa") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / S5 前置 C（父单 = S5 `REQ-01M9R2K8N6WDR7M2577GY3MGVA`）：**寄存器来源**
    //   （`mov r32,[槽]` + `call r`）的站点所用的 1 个槽。
    //   与上面两批不同：那些站点的操作数是 `call [IAT 槽]` / `call <导入 thunk>`，本批是
    //   `call %reg` —— 寄存器先把槽值搬了一次。归因不是"任何间接调用"，而是**既有**的
    //   `GenStructure::import_call_sites`（`lift_struct.cpp` 的 8-GPR must 格）：
    //   只有当 `%reg` 的**唯一到达定义**可证是 `mov %reg, [纯绝对地址]` 才记一行
    //   （任何别处写 ⇒ 清；join 上两臂事实不一致 ⇒ 清；槽不是纯绝对地址 ⇒ 不记）。
    //   站点证据（`.tmp/radical-aot/p35/prereqC-report.md` §2；`out/aot` 的 50 根 IR）：
    //   · `kernel32!GlobalFree`（stdcall / argc 1；槽 `0x0051D10C`，import#93）
    //     两个 D 体站点，都在 `sub_4010C0`：`0x4010D5`（resume `0x4010D7`）与
    //     `0x4010EC`（resume `0x4010EE`）；26/28/50 三档**都有**这两个静态站点。
    //     两者都是 `mov edi, GlobalFree`（= `mov edi,[0x51D10C]`）+ `call edi`。
    //     第二处的寄存器经过一次 join（`0x4010E1`）：另一条臂**没有**写 EDI ⇒ 唯一定义仍是
    //     同一条 `mov`（must 格在两臂上的事实都是同一个槽）；⛔ 不是"多定义/phi 不一致"。
    //   · 本趟 boot-240 三档里**执行 0 次**（`sub_4010C0` 的两个字段为 0 ⇒ 两条 free 分支都不进）。
    //     这与上面 `GetVolumeInformationA` / `MessageBoxA` 同一条口径：入单靠"静态形状 + 与既有槽
    //     同一个 shim 实现 + 同一个壳"，运行期证据留给能走到那条分支的 root 集（`## 未做` 点名）。
    //   · 判据同前：不在 `kTakeControlImports`（`lift_iat.cpp` 的 10 项回调名）、
    //     `fastShimFor` = None、返回值只走 EAX、已实现（`kernel32_mem.cpp:690`）。
    //     写 guest 内存（堆元数据）**不是**障碍 —— S2 的 `wsprintfA` / 批次 1 的 `SetFilePointer`
    //     / `ReadFile` 已建立先例（壳与旧路是**同一个** shim 实现）。
    //   ⛔ 这是**逐槽**显式清单：本批只加这一个槽；50 根里另外 4 个 `call %reg` 站点是
    //      `mov edx,[eax+2Ch]` / `[eax+4]` 的 **vtable 调用**（运行期才知道的 guest 函数），
    //      `import_call_sites` 里**没有**它们 ⇒ 走前置 D 的**动态目标 HANDOFF**（S5 不收这一类）。
    // -----------------------------------------------------------------------------------
    if (m == "kernel32" && n == "globalfree") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / Commit C1（`REQ-01M9TFPYF0ES3MT2QVAFP43GHA`；目标态 `REQ-01M9TJXABC4XETHZWK6X9H229J`）：
    //   `0x4B92F0`（WndProc）的 30 个安全 shim 槽（逐槽；站点 EA / 形态 / 资格见
    //   `.tmp/v13-wndproc/analysis.md` §2/§3 与 `.tmp/v13-wndproc/design-review.md` §1）。
    //   本批（C1）判据同前：stdcall / 非 `kTakeControlImports`（回调生产者）/ 返回只走 EAX /
    //   `fn != nullptr`；S4b 段的 6 个已迁同步回调槽另按 S4b 段判据（见下）；
    //   菜单族 7 槽是 `addStub`（按 SCOPE 故意 no-op，壳与旧路是同一个 `fn`）；
    //   `timeGetTime` 按 2026-12-14 裁决与快速路径独立（加槽不改 `clock_fast`/`peek_fast`）。
    //   ⚠ `DestroyWindow` / `ShowWindow` / `SendMessageA` 等回调生产者当时**不在**本清单
    //      （C1 身份）；S4b 把 WndProc 家族 6 槽迁同步后已入下面 S4b 段，不重复。
    //      `GetClientRect` / `MessageBoxA` 已在上面入单，不重复。
    //   · kernel32!LoadLibraryA（stdcall/1，槽 0x0051D194）：0x4B9AA5 / 0x4B9F1E。
    if (m == "kernel32" && n == "loadlibrarya") return true;
    //   · kernel32!GetProcAddress（stdcall/2，槽 0x0051D2C8）：0x4B9ABB / 0x4B9F36。
    if (m == "kernel32" && n == "getprocaddress") return true;
    //   · user32!PostMessageA（stdcall/4，槽 0x0051D330）：0x4B9373 / 0x4BA0C1。
    if (m == "user32" && n == "postmessagea") return true;
    //   · user32!InvalidateRect（stdcall/3，槽 0x0051D334）：0x4B9420。
    if (m == "user32" && n == "invalidaterect") return true;
    //   · user32!ValidateRect（stdcall/2，槽 0x0051D338）：0x4B9482。
    if (m == "user32" && n == "validaterect") return true;
    //   · user32!GetWindowLongA（stdcall/2，槽 0x0051D33C）：0x4B94BF / 0x4B9E14。
    if (m == "user32" && n == "getwindowlonga") return true;
    //   · user32!DefWindowProcA（stdcall/4，槽 0x0051D340）：0x4B94F1 / 0x4B95D3 / 0x4B97B4 /
    //     0x4B9831 / 0x4B9B0E / 0x4B9F8D。
    if (m == "user32" && n == "defwindowproca") return true;
    //   · user32!IsIconic（stdcall/1，槽 0x0051D344）：0x4B9533。
    if (m == "user32" && n == "isiconic") return true;
    //   · user32!PostQuitMessage（stdcall/1，槽 0x0051D350）：0x4B9691。
    if (m == "user32" && n == "postquitmessage") return true;
    //   · user32!GetSystemMenu（stdcall/2，槽 0x0051D354）：0x4B98C2 / 0x4B9918；addStub（SCOPE no-op）。
    if (m == "user32" && n == "getsystemmenu") return true;
    //   · user32!RemoveMenu（stdcall/3，槽 0x0051D358）：0x4B98D0；addStub（SCOPE no-op）。
    if (m == "user32" && n == "removemenu") return true;
    //   · user32!SetTimer（stdcall/4，槽 0x0051D360）：0x4B9BBB；站点 `lpTimerFunc = NULL`。
    if (m == "user32" && n == "settimer") return true;
    //   · user32!GetSubMenu（stdcall/2，槽 0x0051D388）：0x4B9E6F；addStub（SCOPE no-op）。
    if (m == "user32" && n == "getsubmenu") return true;
    //   · user32!TrackPopupMenu（stdcall/7，槽 0x0051D38C）：0x4B9E76；addStub（SCOPE no-op）。
    if (m == "user32" && n == "trackpopupmenu") return true;
    //   · user32!DestroyMenu（stdcall/1，槽 0x0051D390）：0x4B9E7D；addStub（SCOPE no-op）。
    if (m == "user32" && n == "destroymenu") return true;
    //   · user32!ShowCursor（stdcall/1，槽 0x0051D394）：`mov esi,[槽]` @0x4BA082；
    //     站点 0x4BA092 / 0x4BA0A2（import_call_sites）。
    if (m == "user32" && n == "showcursor") return true;
    //   · user32!KillTimer（stdcall/2，槽 0x0051D398）：0x4B9674 / 0x4B981E / 0x4B9BD0 /
    //     0x4B9D80 / 0x4B9DBF。
    if (m == "user32" && n == "killtimer") return true;
    //   · user32!GetForegroundWindow（stdcall/0，槽 0x0051D3A0）：0x4B9A02；
    //     注意该站点在 `0x4B99B7` 分量，不在 `0x4B92F0` 分量。
    if (m == "user32" && n == "getforegroundwindow") return true;
    //   · user32!SetWindowPos（stdcall/7，槽 0x0051D3B4）：0x4B93FF / 0x4B94E4。
    if (m == "user32" && n == "setwindowpos") return true;
    //   · user32!SetCursor（stdcall/1，槽 0x0051D3C4）：0x4B96F2。
    if (m == "user32" && n == "setcursor") return true;
    //   · user32!ClientToScreen（stdcall/2，槽 0x0051D3DC）：0x4B9E51。
    if (m == "user32" && n == "clienttoscreen") return true;
    //   · user32!SetWindowLongA（stdcall/3，槽 0x0051D3E8）：0x4B94CE。
    if (m == "user32" && n == "setwindowlonga") return true;
    //   · user32!LoadMenuA（stdcall/2，槽 0x0051D3F0）：0x4B9E1B；addStub（SCOPE no-op）。
    if (m == "user32" && n == "loadmenua") return true;
    //   · user32!DrawMenuBar（stdcall/1，槽 0x0051D3F4）：0x4B9A35；addStub（SCOPE no-op）。
    if (m == "user32" && n == "drawmenubar") return true;
    //   · user32!SetCursorPos（stdcall/2，槽 0x0051D418）：0x4B93EC。
    if (m == "user32" && n == "setcursorpos") return true;
    //   · user32!GetSystemMetrics（stdcall/1，槽 0x0051D41C）：`mov esi,[槽]` @0x4B9743；
    //     站点 0x4B974B / 0x4B9758 / 0x4B9764 / 0x4B9774（import_call_sites）。
    if (m == "user32" && n == "getsystemmetrics") return true;
    //   · kernel32!OutputDebugStringA（stdcall/1，槽 0x0051D1AC）：thunk 站点
    //     0x4B950F→0x5C33D8、0x4B9592→0x5C33DE、0x4B969C→0x5C33E4。
    if (m == "kernel32" && n == "outputdebugstringa") return true;
    //   · kernel32!DeleteFileA（stdcall/1，槽 0x0051D1A0）：thunk 站点 0x4B966B→0x5C334E。
    if (m == "kernel32" && n == "deletefilea") return true;
    //   · kernel32!FreeLibrary（stdcall/1，槽 0x0051D190）：thunk 站点 0x4B9AEE→0x5C3306、
    //     0x4B9B00→0x5C330C、0x4B9F6D→0x5C3312、0x4B9F7F→0x5C3318。
    if (m == "kernel32" && n == "freelibrary") return true;
    //   · winmm!timeGetTime（stdcall/0，槽 0x0051D450）：0x4B9BA9 / 0x4B9FF8；
    //     FastShim::ClockMs 与壳清单独立（2026-12-14 裁决；加槽不改 clock_fast/peek_fast）。
    if (m == "winmm" && n == "timegettime") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / S4b（`REQ-01M9TFPYF0ES3MT2QVAFP43GHA`）：WndProc 回调生产者 6 槽入壳。
    //   这 6 个槽的宿主→guest 回调已迁到**同步调用**（`@lift_call_guest_sync`；DispatchMessageA
    //   是 S4a）：Normal 直接返回、`call.take_control=false`，异常族按 S4a 同形上行 ⇒ 可以像
    //   普通壳槽一样进 `%ShimOut` 壳。OFF / 没有生成物时 shim 仍走旧 `GuestCallStack` 路径
    //   （fallback 保留），但 OFF 没有 D 体 / 壳 ⇒ 本清单只影响 ON 的 D 体站点。
    //   ⛔ 不是"回调生产者全部可入壳"：`kTakeControlImports` 里其余 3 项仍不进本清单——
    //      EnumSystemLocalesA（B5a）/ RaiseException、RtlUnwind（B5b，2026-12-16 用户 SEH 裁决后
    //      按 status3→HANDOFF 入壳）还没迁同步；EnumFontFamiliesExA（U2 起
    //      正常路已同步）已在 B2a（2026-12-16）入单：ON 有哨兵 ⇒ Normal，旧 fallback 留 OFF/无哨兵。
    //   ⛔ `kTakeControlImports` 名单与 `IatModel::modelled=false` 不动（异常族仍可能 take_control）。
    //   · user32!CreateWindowExA（stdcall/12，槽 0x0051D35C）：0x4BA5CF；WM_CREATE 同步回调。
    if (m == "user32" && n == "createwindowexa") return true;
    //   · user32!DestroyWindow（stdcall/1，槽 0x0051D348）：0x4B967B；WM_DESTROY 同步回调。
    if (m == "user32" && n == "destroywindow") return true;
    //   · user32!ShowWindow（stdcall/2，槽 0x0051D34C）：0x4B9689 / 0x4BA688；WM_SIZE 同步回调。
    if (m == "user32" && n == "showwindow") return true;
    //   · user32!UpdateWindow（stdcall/1，槽 0x0051D32C）：0x4BA68F；WM_PAINT 同步回调。
    if (m == "user32" && n == "updatewindow") return true;
    //   · user32!SendMessageA（stdcall/4，槽 0x0051D3B0）：0x4B9A17；WndProc 同步回调。
    if (m == "user32" && n == "sendmessagea") return true;
    //   · user32!DispatchMessageA（stdcall/1，槽 0x0051D404）：S4a 已同步（0x4123DD 等）；
    //     旧 `startWndProc` 兜底保留给 OFF / 结构不可用。
    if (m == "user32" && n == "dispatchmessagea") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B1（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：**16 个回调 EA 的 S5 首因
    //   6 槽整批入壳**。必须整批、不能只做 4 个首因槽：16 个回调 EA 的函数体里首因是
    //   13×`EnterCriticalSection` + 2×`Interlocked*` + 1×`GetLocaleInfoA`，但同一个函数里还有
    //   `LeaveCriticalSection`（13 个）与 `SetEvent`（`0x4D5780` / `0x4D5980`）—— 只迁首因槽，
    //   下一轮会再撞 Leave / SetEvent 的 S5 站点（逐槽取证：`.tmp/v13-c2/s5-design-review.md`）。
    //   · kernel32!GetLocaleInfoA（stdcall/4；写 `lpLCData` 与 `cpu.shim.last_error`；`LastError`
    //     在 `ShimState`，不在 40 B `GuestRegs` ⇒ 壳不覆盖它）。
    //   · kernel32!EnterCriticalSection（stdcall/1；写 guest CS 账本 / 宿主 `cs_table`）。
    //   · kernel32!LeaveCriticalSection（stdcall/1；同上，配对的 Leave）。
    //   · kernel32!SetEvent（stdcall/1；只改宿主事件对象，`noteEventSet` 是宿主钩子、不回调 guest）。
    //   · kernel32!InterlockedIncrement / InterlockedDecrement（stdcall/1；guest 4 B 读改写）。
    //   六者：`add`（`fn != nullptr`）/ `Conv::Stdcall` / `fastShimFor` = None / 不在
    //   `kTakeControlImports` / 不调 guest 回调 / 不依赖 `GuestCallStack`；壳与 U 体最终都走
    //   `invokePrepared` ⇒ 9 槽 / ESP cleanup / `LastError` / EFLAGS 语义一致。写 guest 内存
    //   是**允许面**（同一个 `fn`；S0/S2 先例；见上方判据 ④ 的历史注记）。
    // ⚠ B1 只加这 6 个槽；B2a 的逐槽审计与入单见下；B2b 见再下方（当时排除 B2 余
    //   `CreateFontIndirectA`，B5b / 壳 SEH 出口未定）；B3 见再下方（已另做）；B4 见再下方
    //   （已另做）；B6 见再下方（已另做）；B2 余 + B5b 已按 2026-12-16 用户 SEH 裁决另做
    //   （见末尾段）；B5a 仍未做（依赖 P2/P4）。
    if (m == "kernel32" && n == "getlocaleinfoa") return true;
    if (m == "kernel32" && n == "entercriticalsection") return true;
    if (m == "kernel32" && n == "leavecriticalsection") return true;
    if (m == "kernel32" && n == "setevent") return true;
    if (m == "kernel32" && n == "interlockedincrement") return true;
    if (m == "kernel32" && n == "interlockeddecrement") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B2a（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：44 槽 = B2 行里全部
    //   `first_blocker_callreg_roots > 0` 的 22 行（含 `PeekMessageA`）+ `EnumFontFamiliesExA` +
    //   TSV 顺序前 21 个 `callreg == 0` 且非 `EnumFontFamiliesExA` 的 B2 行；清单 / 逐槽证据见
    //   `.tmp/v13-c2/s5-b2a-impl.md`。与 B1 同判据：`add`（`fn != nullptr`）/ `Conv::Stdcall` /
    //   不在 `kTakeControlImports`（除 `EnumFontFamiliesExA`）/ 无同步 guest 回调 / 不依赖调用方
    //   `GuestCallStack` / 不设 `call.take_control`（除 `EnumFontFamiliesExA` 的非 Normal 出口）。
    //   · `PeekMessageA`：`fastShimFor` = PeekDirect（**U 体**直呼叶子）；本批不改 `fastShimFor` /
    //     `clock_direct_sites` / `peek_direct_imports` 的构造，D 壳只覆盖 D 体站点。
    //   · `EnumFontFamiliesExA`：`kTakeControlImports` 名单不动；U2 同步正常路（ON 有哨兵）⇒
    //     D 壳按 Normal 返回；旧 `GuestCallStack` + `take_control` 只在 OFF / 无哨兵 fallback。
    //   · `timeSetEvent`：TimeProc 由 winmm 服务线程的独立 `WinmmContext` 异步执行，不在本
    //     shim 调用的 continuation 上；shim 本身不设 `take_control`、不用调用方 `GuestCallStack`。
    //   · 写 guest 内存 / sret / `LastError` 由同一个 `fn` 与壳不拦截保证（见判据 ④ 历史注记）。
    //   ⛔ 本批只加这 44 个槽；B2b 余 44（B2b 已另做，见下）/ B3 / B4 / B5 / B6 不在本批。
    if (m == "kernel32" && n == "globalalloc") return true;
    if (m == "kernel32" && n == "writefile") return true;
    if (m == "kernel32" && n == "initializecriticalsection") return true;
    if (m == "kernel32" && n == "deletecriticalsection") return true;
    if (m == "kernel32" && n == "closehandle") return true;
    if (m == "kernel32" && n == "waitformultipleobjects") return true;
    if (m == "kernel32" && n == "sleep") return true;
    if (m == "kernel32" && n == "getversionexa") return true;
    if (m == "kernel32" && n == "movefilea") return true;
    if (m == "kernel32" && n == "copyfilea") return true;
    if (m == "kernel32" && n == "initializecriticalsectionandspincount") return true;
    if (m == "kernel32" && n == "setfileattributesa") return true;
    if (m == "kernel32" && n == "getcurrentprocess") return true;
    if (m == "kernel32" && n == "gettickcount") return true;
    if (m == "kernel32" && n == "interlockedflushslist") return true;
    if (m == "user32" && n == "getasynckeystate") return true;
    if (m == "user32" && n == "getparent") return true;
    if (m == "user32" && n == "peekmessagea") return true;
    if (m == "user32" && n == "systemparametersinfoa") return true;
    if (m == "gdi32" && n == "deleteobject") return true;
    if (m == "gdi32" && n == "selectobject") return true;
    if (m == "gdi32" && n == "createellipticrgnindirect") return true;
    if (m == "gdi32" && n == "enumfontfamiliesexa") return true;
    if (m == "winmm" && n == "timesetevent") return true;
    if (m == "winmm" && n == "mmioclose") return true;
    if (m == "winmm" && n == "mmioread") return true;
    if (m == "winmm" && n == "mmioopena") return true;
    if (m == "winmm" && n == "timekillevent") return true;
    if (m == "kernel32" && n == "getlocaleinfow") return true;
    if (m == "kernel32" && n == "heapsize") return true;
    if (m == "kernel32" && n == "setunhandledexceptionfilter") return true;
    if (m == "kernel32" && n == "tlsfree") return true;
    if (m == "kernel32" && n == "tlssetvalue") return true;
    if (m == "kernel32" && n == "tlsalloc") return true;
    if (m == "kernel32" && n == "heapcreate") return true;
    if (m == "kernel32" && n == "createfilew") return true;
    if (m == "kernel32" && n == "sleepex") return true;
    if (m == "kernel32" && n == "writeconsolew") return true;
    if (m == "kernel32" && n == "findfirstfilea") return true;
    if (m == "kernel32" && n == "localalloc") return true;
    if (m == "kernel32" && n == "resetevent") return true;
    if (m == "kernel32" && n == "getlasterror") return true;
    if (m == "kernel32" && n == "createthread") return true;
    if (m == "kernel32" && n == "localfree") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B2b（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：B2 剩余 44 槽中除
    //   `gdi32!CreateFontIndirectA` 外的 **43 槽**；清单 / 逐槽审计见 `.tmp/v13-c2/s5-b2b-impl.md`。
    //   与 B1/B2a 同判据：`add`（`fn != nullptr`）/ `Conv::Stdcall` / `fastShimFor` = None /
    //   不在 `kTakeControlImports` / 不设 `call.take_control` / 不调 guest 回调 / 不依赖
    //   `GuestCallStack`；写 guest 内存 / sret / `LastError` 由同一个 `fn` 与壳不拦截保证
    //   （见上方判据 ④ 的历史注记）。
    //   · `ExitProcess` 只置 `cpu.running = false`（既有 Stop 出口），不 take_control。
    //   · `GetCursorPos` / `ScreenToClient` / `GetWindowPlacement` / `GetTextMetricsA` /
    //     `GetGlyphOutlineA` / `MonitorFromWindow` 等的 `hostThreadGate` 只置停（LoudStop）或降级，
    //     不回调 guest（同 B2a 的 GetAsyncKeyState / GetParent / SystemParametersInfoA 口径）。
    //   ⛔ **排除 `gdi32!CreateFontIndirectA`**（B2 只剩这一槽）：`0x45F6C0` 因此仍留 S5、首因仍是
    //     它。`0x45F6C0` 是 `EnumFontFamiliesExA` 的唯一调用点；把 `CreateFontIndirectA` 入壳会让
    //     它变 D，把 `EnumFontFamiliesExA` 的 `take_control` 非 Normal 出口（旧 fallback / 同步路
    //     Seh / Redirect / Bail）暴露在 D 体；壳的 status 3 当前翻成 HANDOFF，B5b 的 SEH 壳出口
    //     尚未定 ⇒ 等 B5b / 壳 SEH 设计后再做。⛔ 不“接受风险”、不改壳 SEH 出口、不按哨兵加旁路。
    //     ★ 2026-12-16 用户 SEH 裁决已落地：font 回调 Seh 不是已知路径 ⇒ `shimAbort`；B2 余
    //       `CreateFontIndirectA` 与 B5b（`RaiseException` / `RtlUnwind`，沿用 D 壳 status3→
    //       HANDOFF）已在本文件末尾段入壳。
    //   ⛔ 本批只加这 43 个槽；B2 余 `CreateFontIndirectA` / B3 见下（已另做）/ B4 / B5 / B6 不在本批。
    if (m == "kernel32" && n == "widechartomultibyte") return true;
    if (m == "kernel32" && n == "virtualfree") return true;
    if (m == "kernel32" && n == "getlocaltime") return true;
    if (m == "kernel32" && n == "setfilepointerex") return true;
    if (m == "kernel32" && n == "multibytetowidechar") return true;
    if (m == "kernel32" && n == "heaprealloc") return true;
    if (m == "kernel32" && n == "exitprocess") return true;
    if (m == "kernel32" && n == "getmodulehandlew") return true;
    if (m == "kernel32" && n == "getstartupinfow") return true;
    if (m == "kernel32" && n == "getmodulefilenamew") return true;
    if (m == "kernel32" && n == "loadlibraryw") return true;
    if (m == "kernel32" && n == "tlsgetvalue") return true;
    if (m == "kernel32" && n == "heapalloc") return true;
    if (m == "kernel32" && n == "heapfree") return true;
    if (m == "kernel32" && n == "decodepointer") return true;
    if (m == "kernel32" && n == "encodepointer") return true;
    if (m == "kernel32" && n == "getenvironmentstringsw") return true;
    if (m == "kernel32" && n == "virtualprotect") return true;
    if (m == "kernel32" && n == "initializeslisthead") return true;
    if (m == "kernel32" && n == "querydepthslist") return true;
    if (m == "kernel32" && n == "createsemaphorew") return true;
    if (m == "kernel32" && n == "interlockedpopentryslist") return true;
    if (m == "kernel32" && n == "createeventw") return true;
    if (m == "user32" && n == "setrectempty") return true;
    if (m == "user32" && n == "screentoclient") return true;
    if (m == "user32" && n == "getcursorpos") return true;
    if (m == "user32" && n == "getwindowplacement") return true;
    if (m == "user32" && n == "loadcursora") return true;
    if (m == "user32" && n == "unhookwindowshookex") return true;
    if (m == "user32" && n == "setrect") return true;
    if (m == "user32" && n == "monitorfromwindow") return true;
    if (m == "user32" && n == "loadcursorfromfilea") return true;
    if (m == "gdi32" && n == "gettextmetricsa") return true;
    if (m == "gdi32" && n == "getglyphoutlinea") return true;
    if (m == "gdi32" && n == "createrectrgn") return true;
    if (m == "gdi32" && n == "createpolygonrgn") return true;
    if (m == "gdi32" && n == "getcurrentobject") return true;
    if (m == "ole32" && n == "coreleaseserverprocess") return true;
    if (m == "ole32" && n == "coinitialize") return true;
    if (m == "ole32" && n == "couninitialize") return true;
    if (m == "ole32" && n == "cocreateinstance") return true;
    if (m == "ole32" && n == "cotaskmemalloc") return true;
    if (m == "ole32" && n == "cotaskmemfree") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B3（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：TSV `batch == B3` 的
    //   **121 个其余 implemented 槽整批入壳**（`.tmp/v13-c2/s5-b3/b3-list.tsv`，121 个不同槽 /
    //   0 重复；逐槽审计与清单见 `.tmp/v13-c2/s5-b3-impl.md`）。与 B1/B2a/B2b 同判据：
    //   `add`（`fn != nullptr`）/ `Conv::Stdcall` / `fastShimFor` = None / 不在
    //   `kTakeControlImports` / 不设 `call.take_control` / 不调 guest 回调 / 不依赖
    //   `GuestCallStack`；写 guest 内存 / sret / `LastError` 由同一个 `fn` 与壳不拦截保证
    //   （见上方判据 ④ 的历史注记）。
    //   · `ResumeThread` 涉及 `audio->resumeFeeder()`（B2a 已登记的音频 feeder 异步 guest 上下文），
    //     不是调用方 continuation；shim 自身不设 `take_control`、不用 `GuestCallStack`。
    //   · `TerminateProcess` / D3DX 的 `d3dxTrap` / `d3dxResourceStop` 只置 `cpu.running=false`
    //     （既有 Stop 出口），不 take_control（同 B2b 的 ExitProcess 口径）。
    //   · `UnhandledExceptionFilter` 只返回 `EXCEPTION_EXECUTE_HANDLER`；`RegisterClassExA` /
    //     `GetMessageA` / `TranslateMessage` / `WaitMessage` / `IsDialogMessageA` /
    //     `PostThreadMessageA` / `MsgWaitForMultipleObjects` 只做窗口类 / 队列 / 宿主泵，
    //     不回调 guest。
    //   · 本批**不含** B5b（`RaiseException` / `RtlUnwind`）、`EnumFontFamiliesExA`（B2a）、
    //     `EnumSystemLocalesA` / `D3DXLoadMeshHierarchyFromXInMemory`（B5a）、
    //     `CreateFontIndirectA`（B2 剩余，等 B5b / 壳 SEH 出口）或 B4/B6 槽。
    //   ⛔ 本批只加这 121 个槽；B2 余 `CreateFontIndirectA` / B4 / B5 / B6 不在本批。
    if (m == "winmm" && n == "timebeginperiod") return true;
    if (m == "winmm" && n == "timegetdevcaps") return true;
    if (m == "winmm" && n == "mmioascend") return true;
    if (m == "winmm" && n == "mmiodescend") return true;
    if (m == "winmm" && n == "timeendperiod") return true;
    if (m == "version" && n == "verqueryvaluea") return true;
    if (m == "version" && n == "getfileversioninfoa") return true;
    if (m == "version" && n == "getfileversioninfosizea") return true;
    if (m == "d3dx9_43" && n == "d3dxcreateeffectfromresourcea") return true;
    if (m == "d3dx9_43" && n == "d3dxcreatetexturefromfileinmemory") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixtranslation") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixrotationyawpitchroll") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixscaling") return true;
    if (m == "d3dx9_43" && n == "d3dxframefind") return true;
    if (m == "d3dx9_43" && n == "d3dxcomputenormals") return true;
    if (m == "d3dx9_43" && n == "d3dxloadsurfacefromsurface") return true;
    if (m == "d3dx9_43" && n == "d3dxcreatetexture") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixlookatlh") return true;
    if (m == "d3dx9_43" && n == "d3dxvec3normalize") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixperspectivefovlh") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixrotationaxis") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixdecompose") return true;
    if (m == "d3dx9_43" && n == "d3dxcreatesprite") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixortholh") return true;
    if (m == "d3dx9_43" && n == "d3dxvec4transform") return true;
    if (m == "d3dx9_43" && n == "d3dxmatrixmultiply") return true;
    if (m == "d3d9" && n == "direct3dcreate9") return true;
    if (m == "kernel32" && n == "getstringtypew") return true;
    if (m == "kernel32" && n == "isvalidlocale") return true;
    if (m == "kernel32" && n == "isvalidcodepage") return true;
    if (m == "kernel32" && n == "getoemcp") return true;
    if (m == "kernel32" && n == "getacp") return true;
    if (m == "kernel32" && n == "getcpinfo") return true;
    if (m == "kernel32" && n == "isprocessorfeaturepresent") return true;
    if (m == "kernel32" && n == "isdebuggerpresent") return true;
    if (m == "kernel32" && n == "unhandledexceptionfilter") return true;
    if (m == "kernel32" && n == "terminateprocess") return true;
    if (m == "kernel32" && n == "setlasterror") return true;
    if (m == "kernel32" && n == "lcmapstringw") return true;
    if (m == "kernel32" && n == "signalobjectandwait") return true;
    if (m == "kernel32" && n == "setstdhandle") return true;
    if (m == "kernel32" && n == "flushfilebuffers") return true;
    if (m == "kernel32" && n == "getconsolemode") return true;
    if (m == "kernel32" && n == "getconsolecp") return true;
    if (m == "kernel32" && n == "getcurrentprocessid") return true;
    if (m == "kernel32" && n == "queryperformancecounter") return true;
    if (m == "kernel32" && n == "getfiletype") return true;
    if (m == "kernel32" && n == "sethandlecount") return true;
    if (m == "kernel32" && n == "findclose") return true;
    if (m == "kernel32" && n == "findnextfilea") return true;
    if (m == "kernel32" && n == "getcurrentdirectorya") return true;
    if (m == "kernel32" && n == "waitforsingleobject") return true;
    if (m == "kernel32" && n == "getcurrentthreadid") return true;
    if (m == "kernel32" && n == "virtuallock") return true;
    if (m == "kernel32" && n == "virtualalloc") return true;
    if (m == "kernel32" && n == "getuserdefaultlcid") return true;
    if (m == "kernel32" && n == "getsystemdefaultlcid") return true;
    if (m == "kernel32" && n == "createdirectorya") return true;
    if (m == "kernel32" && n == "lstrlena") return true;
    if (m == "kernel32" && n == "createeventa") return true;
    if (m == "kernel32" && n == "getcomputernamea") return true;
    if (m == "kernel32" && n == "setfiletime") return true;
    if (m == "kernel32" && n == "getfiletime") return true;
    if (m == "kernel32" && n == "getmodulefilenamea") return true;
    if (m == "kernel32" && n == "setthreadpriority") return true;
    if (m == "kernel32" && n == "resumethread") return true;
    if (m == "kernel32" && n == "gettempfilenamea") return true;
    if (m == "kernel32" && n == "gettemppatha") return true;
    if (m == "kernel32" && n == "getstartupinfoa") return true;
    if (m == "kernel32" && n == "setcurrentdirectorya") return true;
    if (m == "kernel32" && n == "createsemaphorea") return true;
    if (m == "kernel32" && n == "getsystemtimeasfiletime") return true;
    if (m == "kernel32" && n == "heapsetinformation") return true;
    if (m == "kernel32" && n == "getcommandlinea") return true;
    if (m == "kernel32" && n == "getthreadtimes") return true;
    if (m == "kernel32" && n == "switchtothread") return true;
    if (m == "kernel32" && n == "muldiv") return true;
    if (m == "kernel32" && n == "duplicatehandle") return true;
    if (m == "kernel32" && n == "getsysteminfo") return true;
    if (m == "kernel32" && n == "releasesemaphore") return true;
    if (m == "kernel32" && n == "getcurrentthread") return true;
    if (m == "kernel32" && n == "getthreadpriority") return true;
    if (m == "kernel32" && n == "getmodulehandlea") return true;
    if (m == "kernel32" && n == "freeenvironmentstringsw") return true;
    if (m == "kernel32" && n == "setthreadaffinitymask") return true;
    if (m == "kernel32" && n == "getprocessaffinitymask") return true;
    if (m == "kernel32" && n == "getversionexw") return true;
    if (m == "kernel32" && n == "getstdhandle") return true;
    if (m == "kernel32" && n == "interlockedpushentryslist") return true;
    if (m == "user32" && n == "registerclassexa") return true;
    if (m == "user32" && n == "getqueuestatus") return true;
    if (m == "user32" && n == "registerwindowmessagea") return true;
    if (m == "user32" && n == "msgwaitformultipleobjects") return true;
    if (m == "user32" && n == "loadicona") return true;
    if (m == "user32" && n == "getupdatergn") return true;
    if (m == "user32" && n == "validatergn") return true;
    if (m == "user32" && n == "postthreadmessagea") return true;
    if (m == "user32" && n == "getmonitorinfoa") return true;
    if (m == "user32" && n == "getmessagea") return true;
    if (m == "user32" && n == "translatemessage") return true;
    if (m == "user32" && n == "waitmessage") return true;
    if (m == "user32" && n == "isdialogmessagea") return true;
    if (m == "user32" && n == "getwindowrect") return true;
    if (m == "gdi32" && n == "addfontmemresourceex") return true;
    if (m == "gdi32" && n == "gettextextentpoint32a") return true;
    if (m == "gdi32" && n == "ptinregion") return true;
    if (m == "gdi32" && n == "removefontmemresourceex") return true;
    if (m == "gdi32" && n == "deletedc") return true;
    if (m == "gdi32" && n == "createica") return true;
    if (m == "gdi32" && n == "getregiondata") return true;
    if (m == "gdi32" && n == "getrgnbox") return true;
    if (m == "gdi32" && n == "getstockobject") return true;
    if (m == "gdi32" && n == "combinergn") return true;
    if (m == "gdi32" && n == "setbkmode") return true;
    if (m == "gdi32" && n == "textouta") return true;
    if (m == "gdi32" && n == "settextcolor") return true;
    if (m == "shell32" && n == "shgetspecialfolderpatha") return true;
    if (m == "ole32" && n == "coaddrefserverprocess") return true;
    if (m == "ole32" && n == "cofreeunusedlibraries") return true;
    if (m == "shlwapi" && n == "pathremovefilespeca") return true;
    if (m == "imagehlp" && n == "makesuredirectorypathexists") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B4（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：TSV `batch == B4` 的
    //   **36 个 stub 槽整批入壳**（`.tmp/v13-c2/s5-b4/b4-list.tsv`，36 个不同槽 / 0 重复；
    //   逐槽审计与清单见 `.tmp/v13-c2/s5-b4-impl.md`）。与 B1/B2a/B2b/B3 同判据：
    //   **均 `addStub` 且 `fn != nullptr`** / `Conv::Stdcall` / `fastShimFor` = None / 不在
    //   `kTakeControlImports` / 不设 `call.take_control` / 不调 guest 回调 / 不依赖
    //   `GuestCallStack`（`addStub` 的 SCOPE no-op 与壳是**同一个** `fn`；写 guest 内存 /
    //   `LastError` 由该 `fn` 与壳不拦截保证，见上方判据 ④ 的历史注记）。
    //   · `imm32!ImmAssociateContext` 是**条件 trap**：`hIMC == 0` 返回 NULL，`hIMC != 0`
    //     `trapUnimplemented` 硬停；壳调同一个 `fn`，trap 语义不变（⛔ 不改 trap / `stop_why`）。
    //   · WINMM 的 mci / mixer / joy 与 MF / MFPlat / EVR / DXVA2 是 SCOPE §1 延期 no-op 或
    //     `E_FAIL + 空输出`（`addStub`）；`MFInvokeCallback` 只是返回 S_OK 的 stub（没有异步
    //     结果），不调 guest 回调；`PropVariantClear` / OLEAUT32 的 `#7/#8/#9` 也是 no-op stub。
    //   · `user32!GetMenu` / `SetMenu` 与 `advapi32!Reg*` 是 no-op / 假值 stub（SCOPE §1）；
    //     无 `hostThreadGate` / `guestAtomicGate` / `shimAbort` / SEH / Redirect。
    //   · 本批**不含** B2 剩余 `CreateFontIndirectA`（当时等 B5b / 壳 SEH 出口；2026-12-16
    //     用户 SEH 裁决已落地，见末尾段）、B5a（`EnumSystemLocalesA` /
    //     `D3DXLoadMeshHierarchyFromXInMemory`）、B5b（`RaiseException` / `RtlUnwind`）、
    //     B6 的 `fn == nullptr` SCOPE trap 槽，也不含 `EnumFontFamiliesExA`
    //     （B2a）；B4 无 `take_control` / 无异步 guest 上下文。
    //   ⛔ 本批只加这 36 个槽；B2 余 `CreateFontIndirectA` / B5 / B6 不在本批。
    if (m == "imm32" && n == "immassociatecontext") return true;
    if (m == "winmm" && n == "mcigeterrorstringa") return true;
    if (m == "winmm" && n == "mcisendcommanda") return true;
    if (m == "winmm" && n == "mixerclose") return true;
    if (m == "winmm" && n == "mixersetcontroldetails") return true;
    if (m == "winmm" && n == "mixeropen") return true;
    if (m == "winmm" && n == "joygetposex") return true;
    if (m == "winmm" && n == "joygetdevcapsa") return true;
    if (m == "winmm" && n == "joygetnumdevs") return true;
    if (m == "winmm" && n == "mcisendstringa") return true;
    if (m == "dxva2" && n == "dxva2createdirect3ddevicemanager9") return true;
    if (m == "evr" && n == "mfcreatevideosamplefromsurface") return true;
    if (m == "mf" && n == "mfcreatetopologynode") return true;
    if (m == "mf" && n == "mfgetservice") return true;
    if (m == "mf" && n == "mfcreatevideorendereractivate") return true;
    if (m == "mf" && n == "mfcreateaudiorendereractivate") return true;
    if (m == "mf" && n == "mfcreatetopology") return true;
    if (m == "mf" && n == "mfcreatemediasession") return true;
    if (m == "mf" && n == "mfcreatesourceresolver") return true;
    if (m == "mfplat" && n == "mfinvokecallback") return true;
    if (m == "mfplat" && n == "mfcreateasyncresult") return true;
    if (m == "mfplat" && n == "mfcreateattributes") return true;
    if (m == "mfplat" && n == "mfshutdown") return true;
    if (m == "mfplat" && n == "mfstartup") return true;
    if (m == "mfplat" && n == "mfcreatemediatype") return true;
    if (m == "user32" && n == "getmenu") return true;
    if (m == "user32" && n == "setmenu") return true;
    if (m == "advapi32" && n == "regqueryvalueexa") return true;
    if (m == "advapi32" && n == "regopenkeyexa") return true;
    if (m == "advapi32" && n == "regenumvaluea") return true;
    if (m == "advapi32" && n == "regsetvalueexa") return true;
    if (m == "advapi32" && n == "regcreatekeyexa") return true;
    if (m == "ole32" && n == "propvariantclear") return true;
    if (m == "oleaut32" && n == "#8") return true;
    if (m == "oleaut32" && n == "#7") return true;
    if (m == "oleaut32" && n == "#9") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B6（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：TSV `batch == B6` 的
    //   **7 个 `addUnimplemented`（`fn == nullptr`）SCOPE trap 槽整批入壳**
    //   （`.tmp/v13-c2/s5-b6/b6-list.tsv`：7 个不同槽 / 0 重复；逐槽审计与清单见
    //   `.tmp/v13-c2/s5-b6-impl.md`）。与 B1–B4 的**唯一差别是 `fn == nullptr`**：
    //   7 个槽均 `addUnimplemented` / `Conv::Stdcall` / `argc == 0` / `fastShimFor` = None /
    //   不在 `kTakeControlImports` / 无 `take_control` / 无 guest 回调 / 无 SEH / 无异步
    //   guest 上下文；执行到 = `invokeByIdOutcome` 之前走**同一个** `trapUnimplemented`
    //   响亮停（`stop_kind = Trap` / `stop_why = "unimplemented import"`），不是成功路径。
    //   · `lift_proto_shim_shell` 的 `def == nullptr || fn == nullptr` 分支已改为把 **def 的真实
    //     module/name** 传给 `trapUnimplemented`（`def == nullptr` 保留 `(lift)` 诊断），
    //     `stop_why` / `stop_kind` 字面量与分类语义**不变**（`tests/user32_window.cpp` 的既有
    //     `imm32!ImmAssociateContext` 断言依赖同一字面量）；不改 `ShimDef` / 不加回传通道。
    //   · 本批**不含** B2 剩余 `CreateFontIndirectA`（当时等 B5b / 壳 SEH 出口；2026-12-16
    //     用户 SEH 裁决已落地，见末尾段）、B5a（`EnumSystemLocalesA` /
    //     `D3DXLoadMeshHierarchyFromXInMemory`）、B5b（`RaiseException` / `RtlUnwind`）。
    //     显式清单的删除 / `shim_shell_slots == import_slots` 结构守卫属 C3，
    //     本批不做（⛔ 不加 `shimShellMigrated` 成员数 shape guard）。
    //   · kernel32!CreateProcessA / CreateTimerQueue / CreateTimerQueueTimer /
    //     DeleteTimerQueueTimer / ExitThread / FreeLibraryAndExitThread；d3d9!Direct3DCreate9Ex。
    if (m == "d3d9" && n == "direct3dcreate9ex") return true;
    if (m == "kernel32" && n == "createprocessa") return true;
    if (m == "kernel32" && n == "createtimerqueuetimer") return true;
    if (m == "kernel32" && n == "deletetimerqueuetimer") return true;
    if (m == "kernel32" && n == "createtimerqueue") return true;
    if (m == "kernel32" && n == "freelibraryandexitthread") return true;
    if (m == "kernel32" && n == "exitthread") return true;
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / C2-S5 B2余 + B5b（`REQ-01M9YK4RE57BMQ0KWMVCJY5J92`）：
    //   **B2 剩余 1 槽 + B5b 2 槽整批入壳**（`.tmp/v13-c2/s5-slots.tsv` 的 `batch == B2` 余行
    //   `CreateFontIndirectA` 与 `batch == B5b` 2 行；`.tmp/v13-c2/s5-seh-policy-impl.md`）。
    //   逐槽审计与集合核对：3 个不同槽 / 0 重复，均 `add`（`fn != nullptr`）/ `Conv::Stdcall` /
    //   `fastShimFor` = None；本批**不改**这三个新入壳槽的 shim 实现（只入壳清单 + 注释/守卫）。
    //   · `gdi32!CreateFontIndirectA`（stdcall/1，槽 0x0051D038）：B2 最后一槽；`0x45F6C0` 因此
    //     变 D（其 `EnumFontFamiliesExA` 壳调用点在 D 体内）。该槽自身实现不调 guest 回调；回调
    //     发生在 `EnumFontFamiliesExA`，而它的 Seh 分支按 2026-12-16 用户裁决已改为 `shimAbort`
    //     （font 回调 SEH 不是已知业务路径，⛔ 不 take_control / ⛔ 不写 kSehDispatchEa）。
    //   · `kernel32!RaiseException` / `kernel32!RtlUnwind`（各 stdcall/4，槽 0x0051D1DC /
    //     0x0051D268）：B5b 的**已知 SEH 业务路径**（`kernel32_bootstrap.cpp`，`take_control` +
    //     `eip = kSehDispatchEa`）⇒ D 壳的 `emitProtoCallShell` 按现有 status3→HANDOFF 出口
    //     （`next` = `kSehDispatchEa`，宿主负责 SEH 泵）；**不做 in-place pump、不改语义**。
    //     已知 SEH 路径只剩 WndProc（`user32_window.cpp`）+ 这两个 shim（源码守卫
    //     `tools/test/seh-policy-shape.test.mjs`）；`stop_why` / `stop_kind` 分类不变。
    //   · 本批**不含** B5a（`EnumSystemLocalesA` / `D3DXLoadMeshHierarchyFromXInMemory`，依赖
    //     P2 / P4）、C3（删显式清单 / `shim_shell_slots == import_slots` 结构守卫）；也不改
    //     `kTakeControlImports` / `fastShimFor` / clock / peek / cap / split。
    if (m == "gdi32" && n == "createfontindirecta") return true;
    if (m == "kernel32" && n == "raiseexception") return true;
    if (m == "kernel32" && n == "rtlunwind") return true;
    return false;
}

}  // namespace aot
}  // namespace lift
