// emulator-lift · **guest `std::string` 记录的写**（记录级，唯一实现）
//
// ★ 这是一层**编码无关**的原语：只认「记录地址 + 字节」。⛔ 不知道 global 池 / kind / id，
//   ⛔ 不知道 CP932（编码是上层的事）。判据见 `script_globals.h` 的 `writeGlobalString`
//   （global 槽 + UTF-8→CP932）—— 两层分开是为了让别的消费者（例如 `0x3F2 cmd=1` 的
//   `dst:str`，它自己解析出记录地址）能直接用这一层，而不必背"global 池"的寻址知识。
//
// ★ 记录形状（EA 锚；与读侧 `readStringRecord` 同一份布局）：
//     rec+0x00  16 B：`cap < 16` 时是**内联字符本体**；`cap >= 16` 时是 guest 32 位指针
//     rec+0x10  `_Mysize`（长度，**不含** NUL）
//     rec+0x14  `_Myres`（容量，**不含** NUL；SSO/堆的**唯一**选择器）
//     rec+0x18..0x1B  尾部（引擎不读；本层不碰）
//   · 元素步长 28 B / 值本体 24 B：`0x415256`（`mov edx,1Ch`）/ `0x4152A9`
//     （`eh vector constructor iterator(...,1Ch,...)`）。
//   · SSO 判据 = `cap < 16`（无符号）：`0x41C0D7` 的 `cmp dword ptr [rec+14h],10h / jb`。
//   · 不 grow 的 assign：`0x40C2D6`（`_memcpy(dst,Src,Size)`）/ `0x40C2E2`（写 size）/
//     `0x40C2E9`（堆 NUL）/ `0x40C2F6`（内联 NUL）。
//   · grow：`0x40B57F`（`lea ecx,[edi+1]` ⇒ 分配 `cap+1`）/ `0x40B5E2`（拷旧内容）/
//     `0x40B5F6`（`operator delete(old)`）/ `0x40B606`（写 cap）/ `0x40B609`（写 size）。
//
// ★ 分配器 = **同一个** guest 堆：`operator new`（`0x4E7D0D`）→ `_malloc` → `HeapAlloc`
//   （`0x4EA519` 的 `call [51D254h]`）；`operator delete` → `_free` → `HeapFree`（`0x4EA462`
//   的 `call [51D258h]`）。两条导入都被 shim 落到 `GuestHeap`（`kernel32_mem.cpp` 的
//   "只有一个 guest 堆"）⇒ 宿主 `alloc/free` 与 guest `operator new/delete` 是同一分配器，
//   没有第二份簿记要同步。
#pragma once

#include <cstdint>
#include <string_view>

namespace lift {

class GuestMemory;
class GuestHeap;

// `std::string` 值本体（24 B）；记录元素步长（28 B）属于**池**的几何，不在这里。
inline constexpr std::uint32_t kGuestStringValueBytes = 0x18;
inline constexpr std::uint32_t kGuestStringSizeOffset = 0x10;      // `_Mysize`
inline constexpr std::uint32_t kGuestStringCapacityOffset = 0x14;  // `_Myres`
// 内联判别 = **capacity < 16（无符号）**；⛔ 不要用 size 判。最大内联长度 = 15。
inline constexpr std::uint32_t kGuestStringInlineThreshold = 16;
// 容量的合理上限（自定 1 MiB）：超过就是垃圾字段 ⇒ 坏记录；写侧也拒（否则读不回来）。
inline constexpr std::uint32_t kGuestStringMaxCapacity = 1u << 20;

// 记录级写只有这四类结果（`None` = 成功）。
enum class GuestStringError : std::uint8_t {
    None = 0,
    BadRecord,    // 记录自相矛盾（0x18 未提交 / size > cap / cap 超上限 / cap>=16 但指针为 0）
    OutOfMemory,  // grow 时 guest 堆分配失败（分配前记录不变）
    TooLong,      // 目标字节数超出记录上限（`kGuestStringMaxCapacity`；写进去也读不回来）
};
const char* guestStringErrorName(GuestStringError err);  // "none"/"bad_record"/"out_of_memory"/"too_long"

// 把**已编码**的字节写进 `record_ea` 处的引擎 `std::string`（三分支，与 `sub_40C210` 同形）：
//   · `len <= cap`：原地 memmove + `size=len` + NUL，**不缩容、不换块**；内联模式下 cap 归一到 15。
//   · `len > cap` 且 `len < 16`：纯内联写入记录、不分配（只服务未构造的槽；真实池元素 ctor 成 cap=15）。
//   · `len >= 16` 且 `len > cap`：`heap.alloc(len + 1)` → 写新块 → `heap.free(old)` → 写
//     `_Ptr/_Mysize/_Myres`（`cap = len`）。分配 `len + 1` 是硬要求：`_Myres` **不含** NUL。
// ★ 失败时记录**一个字节都不动**（alloc 成功后才 free 旧块 / 才写字段）。
// ★ 持久写赢过 one-shot 补丁：成功路径会 `instrHookCancelPendingAt(record_ea)`（记录头 4 字节
//   正是内联字符 / 堆指针，会被补丁覆盖后按 CAS 写回）。
// ★ ⛔ 不调 `noteGuestWrite`：那是**代码页** SMC 的失效记账（`cpu.cache`），字符串记录是数据。
bool writeGuestStringRecord(GuestMemory& mem, GuestHeap& heap, std::uint32_t record_ea,
                            std::string_view bytes, GuestStringError* err);

}  // namespace lift
