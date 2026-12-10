// emulator-lift · 插件脚本 `0x3F2` 的**通用操作数取值器**（`sub_41BF50` 的 int 表 + `sub_41B640` 的文本表）
//
// ★ 为什么单独一层：`0x3F2` 的每个 `cmd` 自己声明参数种类（`docs/03-emulator/utf8-text-bridge-design.md` §2 / §3），
//   handler 只负责"按声明消费"。取值规则（type 表 / 池编码 / 28 B 记录 / 编码解码 / 全角数字物化）是
//   **与 opcode 无关的引擎操作数语义** ⇒ 放这里，并且只依赖 `GuestMemory` ⇒ 纯档 CTest 能直接驱动
//   （`tests/plugin_script_text.cpp`；⛔ 不绑真游戏）。
//
// ★ 本模块**自己实现**取数，⛔ 不调 `sub_41BF50` / `sub_41B640`、⛔ 不碰引擎 scratch `0x55C8E0`：
//   桥接只读 guest 内存，不写引擎任何状态（设计 §4「明确不做」）。
//
// ★ 操作数下标口径（**以汇编器与引擎派发为准**）：`raw_addr = pc + 8*index`、`type` 在 `raw_addr-4`，
//   `index` 从 **1** 起、**含 `cmd`**。即 `cmd` 在 `pc+8`（type 在 `pc+4`）、第 k 个参数在 `pc+8k`。
//   `packages/age-format/src/asm/opcodes.mts`：一条指令 = `4 + argc*8` B（4 B opcode + 每操作数
//   type/raw 各 4 B）⇒ 第一个操作数**不可能**在 `pc` 上（那格是 opcode）。设计 §3 的 "n 从 0 起、
//   `raw_addr = pc + 8n`" 与它自己的 §2.2 表（cmd 是第 1 个参数）差一格，以本条为准。
//
// ★ 失败分类（设计 §3.4 / §6）：
//   · `OperandFrame::ok == false` ⇒ **宿主不变量故障**（Engine / 帧记录 / key 读不到；调用方可打一行诊断）；
//   · `readIntOperand` / `readTextOperand` 的 `ok == false` ⇒ **作者错误**（抛异常 type、越界 / 坏记录 /
//     文本超 4096 B / `%d` 参数不足）⇒ 调用方**静默 no-op**（⛔ 不 warn、⛔ 不特判）。
//   · 坏编码**不是**失败：UTF-8 坏字节 ⇒ U+FFFD 并前进 1 B、CP932 坏序列 ⇒ 跳 1 B（设计 §3.4 的
//     "单字级降级 ⇒ 照画"）。这两条在 `decodeText()` 里实现，调用方拿到的仍是完整文本。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace lift {

class GuestMemory;

namespace plugin_text {

// 文本编码：由**该 `cmd` 的参数表**指定（设计 §3.2）。`cmd=0` 用 `style` bit1：
//   0 ⇒ UTF-8、1 ⇒ CP932。⛔ 宿主不嗅探字节（用户 2026-12-08 口径：编码是作者的合同）。
enum class TextEncoding : std::uint8_t { Utf8 = 0, Cp932 = 1 };

// 文本**编码后**的字节上限（读侧 4096 B 内容上限的同一条：设计 §3.2 / §3.4）。
// 写侧（`cmd=1 format-text`）的 `too_long` 与读侧的 `ok=false` 共用这一个数 ⇒ 写进去的串一定读得回来。
inline constexpr std::size_t kMaxPluginTextBytes = 4096;

// 一条脚本指令的取数现场（只读快照；池指针仍然**每次现读**，不在这里缓存）。
struct OperandFrame {
    const GuestMemory* mem = nullptr;
    std::uint32_t engine = 0;
    std::uint32_t cur = 0;    // *(Engine + 0x5D880)（< 40；帧记录下标）
    std::uint32_t frame = 0;  // Engine + 0x5D894 + 0x78*cur（`kEngineFrameBase` + `kFrameStride`*cur）
    std::uint32_t body = 0;   // *(frame + 0x00) 脚本体缓冲基址
    std::uint32_t pc = 0;     // *(frame + 0x04) 当前指令（opcode 那一格）
    std::uint32_t key = 0;    // *(Engine + 0x5EC8C) int 编码 key
    bool ok = false;
    const char* why = nullptr;  // ok=false 的原因（静态字面量；只进日志）
};

// 读 `cur` → 帧记录 → `body` / `pc` → key，并确认 `pc` 起的第 1 条指令（12 B）已提交。
// 失败 ⇒ `ok=false` 且 `why` 点名（宿主不变量故障；`pc-uncommitted` 也算这一类）。
OperandFrame readOperandFrame(const GuestMemory& mem, std::uint32_t engine);

// 读第 `index` 个操作数（1 起、含 cmd）的 type / raw 两格。false ⇒ 地址不可读（作者错误 / 坏 BIN）。
bool readOperandSlot(const OperandFrame& f, unsigned index, std::uint32_t* type, std::uint32_t* raw);

struct IntOperand {
    bool ok = false;
    std::int32_t value = 0;
};
// `sub_41BF50` 的 int 表（设计 §3.1）：type 0/1/2/3/4/5/6/7/9/10/11/12/13/0x8003/0x8009。
// type 2 是**内联串的 atoi**（引擎不对这些字节做 XOR 解码 ⇒ 实际恒 0）；8/14/0x8005/0x800B 等 ⇒ false。
IntOperand readIntOperand(const OperandFrame& f, unsigned index);

struct TextOperand {
    bool ok = false;
    std::uint32_t type = 0;  // 原始操作数 type（2 = 内联文本；5/11/8/14 = 记录 / 名字；数字物化见 §3.3）
    std::u32string text;     // 已按 `encoding` 解码；数字型操作数已物化成全角数字
};
// `sub_41B640` 的文本表（设计 §3.2）：type 2/5/11/8/14 是文本；0/3/6/9/12 是 int 物化、
// 1/4/10 是 float 物化（`%lf`，6 位小数）；7/13/0x8003/5/9/B 等 ⇒ false。
TextOperand readTextOperand(const OperandFrame& f, unsigned index, TextEncoding encoding);

// 记录操作数**只取记录地址**（⛔ 不解码文本；编码是调用方的事）：
//   type 5（global-string）/ 11（local-string）= 池基址 + 28*raw；type 8 / 14 = 指针池解引用、
//   `rec == 0` 算失败。type 2（内联）/ 0（立即数）/ 数字物化 / 抛异常 type ⇒ `ok = false`。
// ★ 复用 `recordAddress()`（⛔ 不复制寻址知识）；"只接受哪种 type" 的政策留在调用方
//   （`cmd=1` 只接受 11，见 `plugin/plugin_script_format.h`）。
struct RecordOperand {
    bool ok = false;
    std::uint32_t type = 0;    // 原始操作数 type（5 / 11 / 8 / 14）
    std::uint32_t record = 0;  // 28 B 记录地址
};
RecordOperand readRecordOperand(const OperandFrame& f, unsigned index);

// 把文本操作数变成一行：**只有 type 2（内联文本）做 `%d` 模板替换**；type 5/11/8/14 是记录 / 名字，
// 原样输出 —— CP932 名字里的 `%d` 是字符，不是模板（设计 §3.3 / §7）。false = 模板参数不足（作者错误）。
bool buildTextLine(const TextOperand& text, const std::int32_t* args, std::size_t arg_count, std::u32string* out);

// ---- 纯函数（无 guest 内存；CTest 直接驱动）----
// 编码 → 码位。坏字节 / 坏序列按设计 §3.4 的**单字级降级**处理（U+FFFD / 跳 1 B，⛔ 不整行失败）。
std::u32string decodeText(std::string_view bytes, TextEncoding encoding);

// 码位 → **UTF-8**（设计 §3.2 的写侧；`cmd=1` 的记录编码）。孤立代理 / > U+10FFFF ⇒ U+FFFD
// （⛔ 不抛、⛔ 不截断半个字符）。与 `decodeText(…, Utf8)` 成对：解码器产出的合法码位满足
// `decodeText(encodeUtf8(s), Utf8) == s`（全角数字 / BMP / 非 BMP 都逐码位往返）。
std::string encodeUtf8(const std::u32string& text);

// 数字物化（设计 §3.3）：十进制；int 按 int32、float 按 `%lf`；数字 → U+FF10..19、负号 → U+FF0D，
// `.` 与指数符号原样。⛔ 不覆盖 `0x193` 的 `A-Z/a-z/+/#` 加宽（本桥接只产出数字与负号）。
std::u32string formatInt(std::int32_t value);
std::u32string formatFloat(float value);

// 模板替换（设计 §3.3）：`%d` 按出现顺序吃掉 `args`；`%%` = 字面 `%`；其它 `%` 序列原样输出。
// false = `%d` 个数超过 `arg_count`（作者错误 ⇒ 整条静默 no-op）。
bool applyTemplate(const std::u32string& tmpl, const std::int32_t* args, std::size_t arg_count,
                   std::u32string* out);

}  // namespace plugin_text
}  // namespace lift
