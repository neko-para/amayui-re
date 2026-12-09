// emulator-lift · `rep movs*` / `rep stos*` 的**宿主侧快路径**：闸门（本文件是它的唯一真源）
//
// ★ 它**不是** guest 语义的一部分：快路径在 AOT 生成物里由 `@lift_rep_bulk`（`lift_abi.cpp`）
//   发射 —— 优先级：
//       本快路径 > 逐元素臂（生成物里那对 DF 正向 / 反向的 IR 循环）
//   （2026-12-04 之前还有一层"函数级 native override"在块入口先拦；那套机制已整体删除，
//    所以旧读数里被 override 吃掉的 `_memcpy` / `_memcpy_0` 流量今天都会走这里。）
//   ★ 2026-12-10（P0b 批次 4）：解释器的 `execString` 入口已随 `Machine` 删除 ⇒ 上面"`execString`
//     里面"那句描述的是**当年**的解释器臂，今天只剩 AOT 一条（`execString` 本体已无调用方）。
//   规格与裁决：REQ-01M75XK0XRTSWCZ4G8A5W2GW8（"rep movs/stos 解释器快路径"）；
//   评估（落点 / 成本 / 299 站点 / 方向×重叠的风险）：`.tmp/audio-perf/rep.md`。
//
// ★ 为什么闸门单独一个可调用的函数（而不是埋在调用点的 if 里）：
//   其中两条闸门（`CrossBoundary` / `Uncommitted`）在**guest 可见状态上观察不到** —— 闸门失效时
//   逐元素臂会 fault / 读出界，那样"证明闸门在"的夹具自己先崩，红得没有信息量。
//   所以把**判定**提出来，让 `tests/rep_bulk.cpp` 直接断言"这个组合必须被判为退回"。
//   ⛔ 这不是给快路径开后门：改闸门 ⇒ 那份夹具当场红（变异实测见本单报告）。
#pragma once

#include <cstdint>

#include "core/x86.h"

namespace lift {

// 快路径为什么不能用（`Ok` = 可以用）。
enum class RepBulkWhy : std::uint8_t {
    Ok = 0,
    NotApplicable,   // 不是 `rep`+`movs/stos`、或 `ECX == 0`（没东西要搬）
    CrossBoundary,   // `ECX × 元素宽度` 或 `dst+` / `src+` 跨 4 GiB（宿主平坦映射只有 4 GiB）
    Uncommitted,     // safe mode 下源/目标的跨度里有未提交页 ⇒ 必须让逐元素臂去 fault
    ReverseOverlap,  // DF 与 dst/src 的相对位置给出"逆向涂抹"（4 B 分块会与逐字节不同）
};

// ★ 临时诊断（2026-11-24，`LIFT_MEMCPY_DIAG=1`）：`rep_bulk` 的**原因分布 / 字节数**。
//   目的只有一个：回答 `_memcpy` 里那几条 `rep movsl` 到底有没有走快路径、没走的话首因是哪个闸门。
//   ⛔ 缺省档零输出、零累加：`repBulkTry` 里只多一次 `g_rep_bulk_diag.on` 的 bool 判定。
//   ★ `mc_*` 只算 `_memcpy` 函数体 `[0x4E74B0, 0x4E7811)` 里的 rep 站点（按指令 EA 归属，
//     不按"当前在哪个派发块"归属 —— `_memcpy` 的 rep 站点分在入口块与三个 tail 块里）。
struct RepBulkDiag {
    bool on = false;
    // 全进程口径（只用于交叉核对；报告主口径是下面的 mc_*）
    std::uint64_t hits = 0;
    std::uint64_t declines = 0;
    std::uint64_t not_applicable = 0;
    std::uint64_t bytes_ok = 0;
    std::uint64_t bytes_declined = 0;
    std::uint64_t why[5] = {};  // 下标 = `RepBulkWhy`
    // `_memcpy` 函数体内（EA 区间）的 rep 站点
    std::uint64_t mc_sites = 0;
    std::uint64_t mc_hits = 0;
    std::uint64_t mc_declines = 0;
    std::uint64_t mc_not_applicable = 0;
    std::uint64_t mc_bytes_ok = 0;
    std::uint64_t mc_bytes_declined = 0;
    std::uint64_t mc_why[5] = {};
    // 8 个 rep 站点的命中数（0x4E7507 / 4E7564 / 4E758A / 4E75A8 / 4E768C / 4E76E7 / 4E7711 / 4E7743）
    std::uint64_t mc_site[8] = {};
};
extern RepBulkDiag g_rep_bulk_diag;

struct RepBulkPlan {
    RepBulkWhy why = RepBulkWhy::NotApplicable;
    std::uint64_t bytes = 0;   // `ECX × 元素宽度`（★ 64 位算出来的那个值，已过 4 GiB 闸门）
    // 两条**实际访问区间**的低端地址（区间 = `[lo, lo + bytes)`）。
    // ★ 不是 `ESI`/`EDI` 本身：DF=1 时起点在**高端**，块是 `[start-bytes+size, start+size)`。
    //   搬字节 / 判重叠 / 判 committed 全部用这两个值（见 `exec_string.cpp` 的 `bulkBlock`）。
    std::uint64_t dst_lo = 0;
    std::uint64_t src_lo = 0;
    bool overlap = false;      // 仅 `movs`：两条区间相交
};

// 闸门判定：**只判，不读写内存**（连 `committed()` 这种只读查询也是判定的一部分）。
// ★ 传进来的 `size` 必须是解码器归一化后的元素宽度（1 / 2 / 4，见 `decode.cpp`）。
RepBulkPlan repBulkPlan(const X86& cpu, const Insn& in, std::uint8_t size);

// ★ **判 + 执行 + 计数**的唯一入口（今天只有 AOT 臂的 `lift_rep_bulk` 走这里；当年解释器的
//   `execString` 也走这里，`execString` 已随批次 4 无调用方）。
//   返回 `true`  = 闸门放行 ⇒ 整段已搬完：guest 内存、ECX / ESI / EDI 都写好，**EFLAGS 一位未动**；
//   返回 `false` = 闸门拒绝（或形态不适用）⇒ 调用方**必须**退回逐元素臂。
//   ★ 拒绝路径**不写任何 guest 状态**：`repBulkPlan` 是 const，唯一的副作用是 `rep_bulk_declines`。
//     这一条是 AOT 发射器的形状前提之一（它在合并点之后才读到寄存器），所以写在这里而不是靠调用方自觉。
//   ★ 为什么把"判 + 执行"合成一个函数而不是分别导出：当年两臂各调一次 `repBulkPlan` 再各判一次
//     `why == Ok` ⇒ 计数口径迟早分叉（`rep_bulk_declines` 的"只算本来够格的"那条判据就散了）。
//     今天只剩一条臂，但"判 + 执行 + 计数"合成一个入口的理由不变（⛔ 不要拆开导出）。
bool repBulkTry(X86& cpu, const Insn& in, std::uint8_t size);

}  // namespace lift
