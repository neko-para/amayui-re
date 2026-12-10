// emulator-lift · `0x3F2 cmd=1 format-text` 的实现（口径 / EA 锚见头注与 `ui/guest_string.h`）
//
// ★ 顺序 = 读操作数 → 模板 → UTF-8 → 长度门 → 记录写（设计 §8-2）。前六步**只读**；
//   `writeGuestStringRecord` 自身 all-or-nothing（先 alloc 成功才 free 旧块 / 才写字段）
//   ⇒ 任一失败时记录与堆都不动。
// ★ ⛔ 不 include `host/font.h` / `win32-obj/d3d9.h`：本 cmd 不碰纹理 / 像素 / 字体。
#include "plugin/plugin_script_format.h"

#include <string>

#include "core/heap.h"
#include "core/memory.h"
#include "ui/guest_string.h"

namespace lift {
namespace plugin_text {

const char* formatErrorName(FormatError err) {
    switch (err) {
        case FormatError::None: return "none";
        case FormatError::BadTarget: return "bad_target";
        case FormatError::BadOp: return "bad_op";
        case FormatError::TooLong: return "too_long";
        case FormatError::BadRecord: return "bad_record";
        case FormatError::OutOfMemory: return "out_of_memory";
    }
    return "none";
}

FormatError formatTextToRecord(const OperandFrame& frame, const std::int32_t* args, std::size_t arg_count,
                               GuestMemory& mem, GuestHeap& heap) {
    // ① / ② dst = 操作数 2，且只接受 type 11（本帧 local string 池；政策留在这里，见头注）。
    const RecordOperand dst = readRecordOperand(frame, 2);
    if (!dst.ok || dst.type != 11u) return FormatError::BadTarget;

    // ③ / ④ text = 操作数 10，只接受 type 2（内联 `u"…"` / `"…"`；记录 / 数字物化 ⇒ bad_op）。
    const TextOperand text = readTextOperand(frame, 10, TextEncoding::Utf8);
    if (!text.ok || text.type != 2u) return FormatError::BadOp;

    // ⑤ 模板：沿用 `applyTemplate`（⛔ 不新增模板引擎；`%%` / 其它 `%` / 参数不足的行为不变）。
    std::u32string line;
    if (!applyTemplate(text.text, args, arg_count, &line)) return FormatError::BadOp;

    // ⑥ 编码 = UTF-8（写读同一份 `TextEncoding::Utf8`）。
    const std::string bytes = encodeUtf8(line);

    // ⑦ 长度门：编码后 > 4096 B（与读侧同一上限）⇒ too_long（⛔ 不截断）。
    if (bytes.size() > kMaxPluginTextBytes) return FormatError::TooLong;

    // ⑧ 唯一的写落点（记录级、编码无关、三分支 + 堆分配）。
    GuestStringError err = GuestStringError::None;
    if (!writeGuestStringRecord(mem, heap, dst.record, bytes, &err)) {
        switch (err) {
            case GuestStringError::TooLong: return FormatError::TooLong;
            case GuestStringError::OutOfMemory: return FormatError::OutOfMemory;
            case GuestStringError::BadRecord: return FormatError::BadRecord;
            case GuestStringError::None: break;
        }
        return FormatError::BadRecord;
    }
    return FormatError::None;
}

}  // namespace plugin_text
}  // namespace lift
