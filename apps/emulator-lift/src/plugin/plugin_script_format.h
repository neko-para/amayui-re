// emulator-lift · 插件私有脚本 opcode `0x3F2 cmd=1`（`format-text`）：模板 → UTF-8 → local string 记录
//
// ★ 合同 = `docs/03-emulator/utf8-text-bridge-design.md` §2.3 / §3.2 / §3.4 / §6 S4。
// ★ 这个 cmd **只做格式化**：读 `dst`（操作数 2）+ `text`（操作数 10）+ 调用方给的 `%d` 参数，
//   把结果写进 `dst` 指向的 28 B 记录。⛔ **不读 tex / 不碰纹理 / 不碰像素 / 不碰字体**
//   （渲染是 `cmd=2` 的事，本模块连 `host/font.h` 都不 include）。
// ★ 只接受 `dst` = **type 11（local-string）**：11 是本帧 `frame+0x28` 的插件私有池（子帧隔离、
//   帧退出即销毁），写它不碰引擎 global / 名字池。5 / 8 / 14（global string / 名字记录）的消费者是
//   **引擎**、必须 CP932；2（内联）在脚本体里、只读 ⇒ 一律 `bad_target`。将来要写引擎可见串 ⇒
//   另开一个 cmd + 显式 CP932（⛔ 不给本 cmd 加"按参数猜编码"）。
// ★ 编码 = **UTF-8**：模板是 `u"…"`（UTF-8），`cmd=2` 的 `style=0` 也按 UTF-8 读 ⇒ format→draw
//   逐码位无损（含全角数字 / CP932 编不出的字）。唯一写入口 = `ui/guest_string.h` 的
//   `writeGuestStringRecord`（记录级 / 编码无关 / 原地·内联·grow 三分支）。
// ★ 失败全静默 no-op（S3 已由调用方写）：前六步只读、第 7 步记录写 all-or-nothing
//   ⇒ 任一失败时记录 24 B、`_Ptr/_Mysize/_Myres`、文本字节全不动。
#pragma once

#include <cstddef>
#include <cstdint>

#include "plugin/plugin_script_operands.h"  // OperandFrame / readRecordOperand / readTextOperand / kMaxPluginTextBytes

namespace lift {

class GuestMemory;
class GuestHeap;

namespace plugin_text {

// 失败码（设计 §3.4）：全部是**作者错误** ⇒ 调用方静默 no-op；`None` = 成功。
enum class FormatError : std::uint8_t {
    None = 0,
    BadTarget,    // dst 不是记录操作数 / type ≠ 11 / 8·14 的 rec == 0
    BadOp,        // text 不是 type 2 / 文本读不到 / `%d` 参数不足
    TooLong,      // 编码后 > `kMaxPluginTextBytes`（4096 B）
    BadRecord,    // `writeGuestStringRecord` 返回 `BadRecord`
    OutOfMemory,  // grow 时 guest 堆分配失败（记录不变）
};
const char* formatErrorName(FormatError err);  // "none"/"bad_target"/"bad_op"/"too_long"/"bad_record"/"out_of_memory"

// `cmd=1 format-text` 的完整实现（位置固定：dst = 操作数 2、text = 操作数 10；
// `args` 是调用方按出现顺序给的 `%d` 值 —— `cmd=1` 传 `int0/int1`，保留位 r0..r4 由调用方校验）：
//   ① 解析 dst（`readRecordOperand`）→ ② 只接受 type 11
//   → ③ 读 text（`readTextOperand(…, Utf8)`）→ ④ 只接受 type 2 → ⑤ `applyTemplate`
//   → ⑥ `encodeUtf8` → ⑦ 长度门 → ⑧ `writeGuestStringRecord`。
// `mem` / `heap` 必须是同一个 guest 地址空间（`cpu.mem` / `cpu.heap`）；`heap` 空 ⇒ 调用方先报宿主故障、
// 不调用本函数（本函数不承担"宿主故障诊断"）。
FormatError formatTextToRecord(const OperandFrame& frame, const std::int32_t* args, std::size_t arg_count,
                               GuestMemory& mem, GuestHeap& heap);

}  // namespace plugin_text
}  // namespace lift
