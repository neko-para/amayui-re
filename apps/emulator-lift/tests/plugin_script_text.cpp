// emulator-lift · `0x3F2` 桥接的**通用操作数取值器** pure 守卫（顶层无条件注册 ⇒ pure 档）
//
// 判据（红了意味着什么）：
//   ① int 池编码：`decode(v) = ror(rol(v,11) ^ key, 25)` —— 用**独立写出的 64 位旋转**逐位核对
//      （`host/value_codec.h` 与测试里任一处写错都会红）；key 必须真的参与（⛔ 明文）。
//   ② int 表取值：type 0 raw 本身（⛔ 不是 `*(raw)`）、type 1 float 截断、type 3 全局 int（DEC）、
//      type 9 局部 int（DEC）、type 6/12 指针解引用、type 0x8003 数组句柄（空数组 ⇒ 0）、
//      抛异常 type（8 / 0x8005）与越界 ⇒ `ok=false`（作者错误）。
//   ③ str 表：type 2 内联 `b ^ 0xFF`、type 5/11 的 28 B 记录（cap>=16 ⇒ 解引用 / cap<16 ⇒ 就地）、
//      type 8/14 串指针池（14 = 名字行）、4096 B 上限、空串。
//   ④ 编码：UTF-8 坏字节 ⇒ U+FFFD 且**照画**（前进 1 B）、CP932 坏序列 ⇒ 跳 1 B（都不是失败）。
//   ⑤ 数字物化 + 模板：全角 ０-９ / 负号 U+FF0D / `.` 原样；`%d` 按顺序吃参数、`%%`、其它 `%` 原样、
//      参数不足 ⇒ 整条失败（作者错误）；模板**只作用于 type 2**（名字 / 记录里的 `%d` 是字面字符）。
//   ⑥ 边界：4096 B 是**内容**上限（NUL 可在第 4097 字节）；type 5/11 的 `28*raw` 按 64 位算（⛔ 回绕）；
//      `pc` 指向未提交内存 = 宿主不变量故障（`why = "pc-uncommitted"`，⛔ 作者错误 no-op）。
//   ⑨ 写侧：`readRecordOperand` 的 5/11/8/14 → 记录地址（只取地址、不解码文本）、2/0 → `ok=false`、
//      8/14 的 rec==0 → false、`28*raw` 64 位不回绕；`encodeUtf8` 的 ASCII / BMP / U+FF10 / 4 字节 /
//      孤立代理 → U+FFFD / >U+10FFFF → U+FFFD，且 `decodeText(encodeUtf8(s), Utf8) == s`。
//   ⑦ `cmd=0` 的 **face 选择**（`style` bit1）：bit1=1 ⇒ Host（Amayui CN）；bit1=0 ⇒ Std（可用时）/ Host；
//      bold（bit0）不换 face。⛔ 不断言字形（那是字体 cmap 的事）。
//   ⑧ 取值断言都经 `expectInt`（同时查 `ok`）—— 读取失败不能被当成成功的 0。
// ★ 夹具 = 假 Engine + 假池 + 假指令（全部合成；⛔ 不读游戏 / LFS）。布局照
//   `tests/control_globals.cpp` 的假 Engine，操作数下标口径见 `plugin/plugin_script_operands.h` 头注。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "plugin/plugin_script_operands.h"
#include "plugin/plugin_script_opcode.h"
#include "check.h"
#include "core/engine_marker.h"
#include "core/memory.h"
#include "host/value_codec.h"
#include "ui/script_globals.h"

namespace {

using lift::GuestMemory;
using lift::plugin_text::OperandFrame;
using lift::plugin_text::TextEncoding;

constexpr std::uint32_t kBase = 0x00480000u;      // [0x480000, 0x580000)
constexpr std::uint32_t kBaseSize = 0x00100000u;
constexpr std::uint32_t kEngine = kBase;
constexpr std::uint32_t kGlobalIntPool = 0x004A0000u;
constexpr std::uint32_t kGlobalPtrPool = 0x004A8000u;
constexpr std::uint32_t kGlobalFloatPool = 0x004B0000u;
constexpr std::uint32_t kGlobalFloatPtrPool = 0x004B8000u;
constexpr std::uint32_t kGlobalStringPool = 0x004C0000u;
constexpr std::uint32_t kGlobalStringPtrPool = 0x004C4000u;
constexpr std::uint32_t kLocalStringPool = 0x004C8000u;
constexpr std::uint32_t kScratchHeap = 0x004C9000u;  // 记录数据 / 4096 B 垃圾串
constexpr std::uint32_t kLocalIntPool = 0x004D0000u;
constexpr std::uint32_t kLocalPtrPool = 0x004D4000u;
constexpr std::uint32_t kLocalFloatPool = 0x004D8000u;
constexpr std::uint32_t kLocalFloatPtrPool = 0x004DC000u;
constexpr std::uint32_t kLocalStringPtrPool = 0x004CE000u;
constexpr std::uint32_t kBody = 0x004E0000u;
constexpr std::uint32_t kPc = 0x004F0000u;
constexpr std::uint32_t kKey = 0x1234ABCDu;

constexpr std::uint32_t kFrame = kEngine + lift::kEngineFrameBase;  // cur = 0

// 独立写出的旋转（64 位中间量；与 value_codec.h 的写法不同 ⇒ 抄错会红）。
std::uint32_t rol64(std::uint32_t v, unsigned n) {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(v) << n) |
                                      (static_cast<std::uint64_t>(v) >> (32u - n)));
}
std::uint32_t ror64(std::uint32_t v, unsigned n) {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(v) >> n) |
                                      (static_cast<std::uint64_t>(v) << (32u - n)));
}

bool put32(GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    if (!mem.committed(ea, 4u)) return false;
    mem.wr32(ea, v);
    return true;
}

void putBytes(GuestMemory& mem, std::uint32_t ea, std::string_view bytes) {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        mem.wr8(ea + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(bytes[i]));
    }
}

// 假引擎 / 帧记录 / 池基址（全部合成；与 `control_globals.cpp` 同一形状）。
bool makeFakeEngine(GuestMemory& mem) {
    if (!mem.reserve()) return false;
    if (!mem.commitZeroed(kBase, kBaseSize, lift::RegionKind::Heap, "fake-plugin-script")) return false;
    if (!put32(mem, lift::kEngineSingletonGlobal, kEngine)) return false;
    // 帧记录：cur = 0；body / pc / 六种局部池基址 / key。
    put32(mem, kEngine + lift::kEngineCurOffset, 0u);
    put32(mem, kFrame + lift::kFrameBodyBaseOffset, kBody);
    put32(mem, kFrame + lift::kFramePcOffset, kPc);
    put32(mem, kFrame + 0x20u, kLocalIntPool);
    put32(mem, kFrame + 0x24u, kLocalFloatPool);
    put32(mem, kFrame + 0x28u, kLocalStringPool);
    put32(mem, kFrame + 0x2Cu, kLocalPtrPool);
    put32(mem, kFrame + 0x30u, kLocalFloatPtrPool);
    put32(mem, kFrame + 0x34u, kLocalStringPtrPool);
    // 全局池基址。
    put32(mem, kEngine + lift::kScriptGlobalIntBaseOffset, kGlobalIntPool);
    put32(mem, kEngine + lift::kScriptGlobalFloatBaseOffset, kGlobalFloatPool);
    put32(mem, kEngine + lift::kScriptGlobalStringBaseOffset, kGlobalStringPool);
    put32(mem, kEngine + 0x0005D818u, kGlobalPtrPool);
    put32(mem, kEngine + 0x0005D820u, kGlobalFloatPtrPool);
    put32(mem, kEngine + 0x0005D828u, kGlobalStringPtrPool);
    put32(mem, kEngine + lift::kScriptGlobalIntKeyOffset, kKey);
    put32(mem, kPc, lift::kPluginScriptOpcode);  // opcode 那一格（取值器不读它）
    return true;
}

// 操作数下标 **1 起、含 cmd**：type 在 pc+8n-4、raw 在 pc+8n。
void putOperand(GuestMemory& mem, unsigned index, std::uint32_t type, std::uint32_t raw) {
    put32(mem, kPc + 8u * index - 4u, type);
    put32(mem, kPc + 8u * index, raw);
}

void expectText(const char* what, const std::u32string& got, const std::u32string& want) {
    ++lift_test::g_checks;
    if (got == want) return;
    lift_test::failf(__FILE__, __LINE__, "%s: 文本不一致（got %zu cp, want %zu cp）", what, got.size(), want.size());
    std::string g;
    std::string w;
    for (char32_t c : got) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "U+%04X ", static_cast<unsigned>(c));
        g += buf;
    }
    for (char32_t c : want) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "U+%04X ", static_cast<unsigned>(c));
        w += buf;
    }
    std::fprintf(stderr, "  got : %s\n  want: %s\n", g.c_str(), w.c_str());
}

// ★ 取值断言必须**同时**查 `ok`：`IntOperand{ok=false, value=0}` 会让"期待 0"的断言假绿
//   （复核 M5：读取失败被当成成功的 0）。
void expectInt(const char* what, const lift::plugin_text::IntOperand& got, std::int32_t want) {
    ++lift_test::g_checks;
    if (!got.ok) {
        lift_test::failf(__FILE__, __LINE__, "%s: ok=false（读取失败不能当 0）", what);
        return;
    }
    if (got.value != want) {
        lift_test::failf(__FILE__, __LINE__, "%s: expected %d, got %d", what, static_cast<int>(want),
                         static_cast<int>(got.value));
    }
}

const char* faceName(lift::FontFace face) {
    return face == lift::FontFace::Host ? "Host" : "Std";
}

// `cmd=0` 的 **face 选择**守卫（不是"字符串会变成哈尔皮亚"——那是字体 cmap 的事）。
void expectFace(const char* what, lift::FontFace got, lift::FontFace want) {
    ++lift_test::g_checks;
    if (got == want) return;
    lift_test::failf(__FILE__, __LINE__, "%s: face 选错（got %s, want %s）", what, faceName(got), faceName(want));
}

// =====================================================================================
// ① int 池编码：DEC 公式逐位核对（key 参与；⛔ 明文）
// =====================================================================================
void caseIntCodec() {
    lift_test::g_current_case = "int-decode";
    const std::uint32_t values[] = {0u, 1u, 0x10u, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0xDEADBEEFu, 0x12345678u};
    for (std::uint32_t raw : values) {
        for (std::uint32_t key : {0u, kKey}) {
            const std::uint32_t expected = ror64(rol64(raw, 11u) ^ key, 25u);
            LIFT_CHECK_EQ_U32(lift::decodeInt(raw, key), expected);
        }
    }
    LIFT_CHECK_NE_U32(lift::decodeInt(0x10u, kKey), 0x10u);  // key 非 0 时不是明文
    LIFT_CHECK_NE_U32(lift::decodeInt(0x10u, kKey), lift::decodeInt(0x10u, 0u));
}

// =====================================================================================
// ② int 表取值
// =====================================================================================
void caseIntTypes() {
    lift_test::g_current_case = "int-types";
    GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    const OperandFrame f = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(f.ok);

    // type 0：raw **本身**（不是 *(raw)）。
    putOperand(mem, 2, 0u, 42u);
    expectInt("type0-raw", lift::plugin_text::readIntOperand(f, 2), 42);

    // type 1：float 立即数 → 向零截断（15.9 ⇒ 15、-2.9 ⇒ -2）。
    {
        float v = 15.9f;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        putOperand(mem, 2, 1u, bits);
        expectInt("type1-float-trunc", lift::plugin_text::readIntOperand(f, 2), 15);
        v = -2.9f;
        std::memcpy(&bits, &v, sizeof(bits));
        putOperand(mem, 2, 1u, bits);
        expectInt("type1-float-negative", lift::plugin_text::readIntOperand(f, 2), -2);
    }

    // type 3：global-int（池里是 ENC，⛔ 明文）。
    put32(mem, kGlobalIntPool + 4u * 2u, lift::encodeInt(77u, kKey));
    putOperand(mem, 2, 3u, 2u);
    {
        const auto r = lift::plugin_text::readIntOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_I64(r.value, 77);
    }

    // type 4：global-float（池里是裸 IEEE 位型）→ 截断。
    {
        float v = 3.75f;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        put32(mem, kGlobalFloatPool + 4u * 1u, bits);
        putOperand(mem, 2, 4u, 1u);
        expectInt("type4-global-float", lift::plugin_text::readIntOperand(f, 2), 3);
    }

    // type 9：local-int（DEC）。
    put32(mem, kLocalIntPool + 4u * 3u, lift::encodeInt(0xFFFFFFFBu, kKey));  // -5
    putOperand(mem, 2, 9u, 3u);
    expectInt("type9-local-int", lift::plugin_text::readIntOperand(f, 2), -5);

    // type 12：local-ptr（解引用后 DEC）。
    put32(mem, kLocalPtrPool + 4u * 1u, kLocalIntPool + 4u * 7u);
    put32(mem, kLocalIntPool + 4u * 7u, lift::encodeInt(1234u, kKey));
    putOperand(mem, 2, 12u, 1u);
    expectInt("type12-local-ptr", lift::plugin_text::readIntOperand(f, 2), 1234);

    // type 6：global-ptr（解引用后 DEC）。
    put32(mem, kGlobalPtrPool + 4u * 1u, kGlobalIntPool + 4u * 9u);
    put32(mem, kGlobalIntPool + 4u * 9u, lift::encodeInt(0xFFFFFFFFu, kKey));
    putOperand(mem, 2, 6u, 1u);
    expectInt("type6-global-ptr", lift::plugin_text::readIntOperand(f, 2), -1);

    // type 0x8003：数组句柄 —— `p = DEC(pool[raw])`；`p[1] == p[0]` ⇒ 0；否则 DEC(*(p[0]))。
    const std::uint32_t array_header = kScratchHeap + 0x400u;
    const std::uint32_t element = kScratchHeap + 0x440u;
    put32(mem, kGlobalIntPool + 4u * 4u, lift::encodeInt(array_header, kKey));
    put32(mem, array_header, element);
    put32(mem, array_header + 4u, element + 4u);  // 非空
    put32(mem, element, lift::encodeInt(99u, kKey));
    putOperand(mem, 2, 0x8003u, 4u);
    expectInt("type8003-array-first", lift::plugin_text::readIntOperand(f, 2), 99);
    // 空数组（begin == end）⇒ 0。
    put32(mem, kGlobalIntPool + 4u * 5u, lift::encodeInt(array_header, kKey));
    put32(mem, array_header + 4u, element);  // == begin
    putOperand(mem, 2, 0x8003u, 5u);
    {
        const auto r = lift::plugin_text::readIntOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_I64(r.value, 0);
    }

    // type 2：内联串 → atoi（引擎**不做** XOR 解码 ⇒ 原样字节里的 ASCII 数字才有效）。
    putBytes(mem, kBody + 4u * 1u, std::string_view("42\0", 3));
    putOperand(mem, 2, 2u, 1u);
    expectInt("type2-inline-atoi", lift::plugin_text::readIntOperand(f, 2), 42);
    // 前导空白超过旧的 64 B 上限仍要读到数字（引擎 `_atoi` 扫到 NUL；M4）。
    {
        std::string spaced(100, ' ');
        spaced += "42";
        putBytes(mem, kBody + 4u * 3u, spaced);
        putOperand(mem, 2, 2u, 3u);
        expectInt("type2-atoi-long-leading-space", lift::plugin_text::readIntOperand(f, 2), 42);
    }
    // 真实布局（字节都 XOR 过）⇒ atoi 读不到数字 ⇒ 0。
    const char encoded_digits[] = {static_cast<char>('4' ^ 0xFF), static_cast<char>('2' ^ 0xFF), 0};
    putBytes(mem, kBody + 4u * 2u, std::string_view(encoded_digits, 2));
    mem.wr8(kBody + 4u * 2u + 2u, 0xFFu);  // XOR 后 = 0 终止
    putOperand(mem, 2, 2u, 2u);
    expectInt("type2-xor-atoi", lift::plugin_text::readIntOperand(f, 2), 0);

    // type 5：全局串记录 → atoi（记录字节是明文）。
    const std::uint32_t grec_for_atoi = kGlobalStringPool + 28u * 6u;
    putBytes(mem, kScratchHeap + 0x300u, "42");
    mem.wr8(kScratchHeap + 0x302u, 0u);
    put32(mem, grec_for_atoi, kScratchHeap + 0x300u);
    put32(mem, grec_for_atoi + lift::kScriptGlobalStringCapacityOffset, 32u);
    putOperand(mem, 2, 5u, 6u);
    expectInt("type5-record-atoi", lift::plugin_text::readIntOperand(f, 2), 42);

    // 抛异常 type（8 = string-ptr、0x8005）⇒ 作者错误（ok=false）。
    putOperand(mem, 2, 8u, 0u);
    LIFT_CHECK(!lift::plugin_text::readIntOperand(f, 2).ok);
    putOperand(mem, 2, 0x8005u, 0u);
    LIFT_CHECK(!lift::plugin_text::readIntOperand(f, 2).ok);
    // 越界（池下标指向未提交内存）⇒ 作者错误。
    putOperand(mem, 2, 3u, 0x00400000u);
    LIFT_CHECK(!lift::plugin_text::readIntOperand(f, 2).ok);
    // type 5/11 的记录地址是 28*raw：32 位乘法会回绕到池前（M2）⇒ 必须按 64 位算并拒绝。
    putOperand(mem, 2, 5u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readIntOperand(f, 2).ok);
    putOperand(mem, 2, 11u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readIntOperand(f, 2).ok);
}

// =====================================================================================
// ③ 文本表：内联 / 28 B 记录 / 串指针池（14 = 名字行）/ 4096 B 上限
// =====================================================================================
void putHeapRecord(GuestMemory& mem, std::uint32_t rec, std::uint32_t data, std::string_view bytes,
                   std::uint32_t capacity) {
    putBytes(mem, data, bytes);
    mem.wr8(data + static_cast<std::uint32_t>(bytes.size()), 0u);
    put32(mem, rec, data);
    put32(mem, rec + lift::kScriptGlobalStringSizeOffset, static_cast<std::uint32_t>(bytes.size()));
    put32(mem, rec + lift::kScriptGlobalStringCapacityOffset, capacity);
}

void putInlineRecord(GuestMemory& mem, std::uint32_t rec, std::string_view bytes) {
    putBytes(mem, rec, bytes);
    mem.wr8(rec + static_cast<std::uint32_t>(bytes.size()), 0u);
    put32(mem, rec + lift::kScriptGlobalStringSizeOffset, static_cast<std::uint32_t>(bytes.size()));
    put32(mem, rec + lift::kScriptGlobalStringCapacityOffset, 15u);  // < 16 ⇒ 就地
}

void caseTextTypes() {
    lift_test::g_current_case = "text-types";
    GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    const OperandFrame f = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(f.ok);

    // type 2：内联串（b ^ 0xFF），尾部 0xFF 解码成 NUL。
    {
        const std::string utf8 = "\xE5\x87\xBA %d";  // 出 %d
        for (std::size_t i = 0; i < utf8.size(); ++i) {
            mem.wr8(kBody + 4u * 1u + static_cast<std::uint32_t>(i),
                    static_cast<std::uint8_t>(static_cast<std::uint8_t>(utf8[i]) ^ 0xFFu));
        }
        mem.wr8(kBody + 4u * 1u + static_cast<std::uint32_t>(utf8.size()), 0xFFu);
        putOperand(mem, 2, 2u, 1u);
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 2u);  // 模板门（M3）用 type 区分内联文本 / 记录
        expectText("inline-utf8", r.text, std::u32string(U"\u51FA %d"));
    }

    // type 5：全局 28 B 记录（cap >= 16 ⇒ `*(char**)rec`）。
    const std::uint32_t grec = kGlobalStringPool;
    putHeapRecord(mem, grec, kScratchHeap, "\xE5\x87\xBA", 32u);
    putOperand(mem, 2, 5u, 0u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        expectText("record-heap", r.text, std::u32string(U"\u51FA"));
    }

    // type 11：局部 28 B 记录，cap < 16 ⇒ 就地（字符本体在 rec + 0）。
    const std::uint32_t lrec = kLocalStringPool + 28u * 1u;
    putInlineRecord(mem, lrec, "\xE5\x87\xBA");
    putOperand(mem, 2, 11u, 1u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        expectText("record-inline", r.text, std::u32string(U"\u51FA"));
    }

    // type 14：局部串指针池 → 记录（名字行的写法）。
    const std::uint32_t name_rec = kLocalStringPool + 28u * 2u;
    putHeapRecord(mem, name_rec, kScratchHeap + 0x100u, "\xE5\x90\x8D\xE5\x89\x8D", 32u);  // 名前
    put32(mem, kLocalStringPtrPool + 4u * 0u, name_rec);
    putOperand(mem, 2, 14u, 0u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 14u);  // 名字行：不进 `%d` 模板（M3）
        expectText("local-string-ptr/type14", r.text, std::u32string(U"\u540D\u524D"));
    }

    // type 8：全局串指针池 → 记录。
    const std::uint32_t global_ptr_rec = kGlobalStringPool + 28u * 3u;
    putHeapRecord(mem, global_ptr_rec, kScratchHeap + 0x200u, "ok", 32u);
    put32(mem, kGlobalStringPtrPool + 4u * 2u, global_ptr_rec);
    putOperand(mem, 2, 8u, 2u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        expectText("global-string-ptr", r.text, std::u32string(U"ok"));
    }

    // 空串记录：ok 且文本为空（照画 = 什么也不画，不是失败）。
    const std::uint32_t empty_rec = kGlobalStringPool + 28u * 4u;
    putInlineRecord(mem, empty_rec, "");
    putOperand(mem, 2, 5u, 4u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        LIFT_CHECK(r.text.empty());
    }

    // 4096 B 上限（M1）：**内容 4096 B 合法**（NUL 落在第 4097 字节，只多读 1 B 判终止符）。
    const std::uint32_t junk = kScratchHeap + 0x800u;
    for (std::uint32_t i = 0; i < 4096u; ++i) mem.wr8(junk + i, 'A');
    mem.wr8(kScratchHeap + 0x800u + 4096u, 0u);  // 第 4097 字节 = NUL
    const std::uint32_t exact_rec = kGlobalStringPool + 28u * 5u;
    put32(mem, exact_rec, junk);
    put32(mem, exact_rec + lift::kScriptGlobalStringSizeOffset, 4096u);
    put32(mem, exact_rec + lift::kScriptGlobalStringCapacityOffset, 32u);
    putOperand(mem, 2, 5u, 5u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.text.size()), 4096u);
    }

    // 4097 B 内容（NUL 在第 4098 字节）⇒ 超限 = 作者错误（⛔ 不截断半个字符）。
    const std::uint32_t junk2 = kScratchHeap + 0x1000u;
    for (std::uint32_t i = 0; i < 4097u; ++i) mem.wr8(junk2 + i, 'A');
    mem.wr8(kScratchHeap + 0x1000u + 4097u, 0u);
    const std::uint32_t over_rec = kGlobalStringPool + 28u * 7u;
    put32(mem, over_rec, junk2);
    put32(mem, over_rec + lift::kScriptGlobalStringSizeOffset, 4097u);
    put32(mem, over_rec + lift::kScriptGlobalStringCapacityOffset, 32u);
    putOperand(mem, 2, 5u, 7u);
    LIFT_CHECK(!lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8).ok);

    // type 5/11 的记录地址 28*raw 必须 64 位算（M2）：32 位回绕会读到池前的已提交内存。
    putOperand(mem, 2, 5u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8).ok);
    putOperand(mem, 2, 11u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8).ok);

    // 数字型操作数 ⇒ 物化成全角数字（type 9 = local-int）。
    put32(mem, kLocalIntPool + 4u * 2u, lift::encodeInt(12u, kKey));
    putOperand(mem, 2, 9u, 2u);
    {
        const auto r = lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8);
        LIFT_CHECK(r.ok);
        expectText("numeric-materialize", r.text, std::u32string(U"\uFF11\uFF12"));  // １２
    }

    // 7 / 13 / 0x8003 不在文本表 ⇒ 作者错误。
    putOperand(mem, 2, 7u, 0u);
    LIFT_CHECK(!lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8).ok);
    putOperand(mem, 2, 0x8003u, 0u);
    LIFT_CHECK(!lift::plugin_text::readTextOperand(f, 2, TextEncoding::Utf8).ok);
}

// =====================================================================================
// ④ 编码：正常 / 坏字节（都不是失败）
// =====================================================================================
void caseDecode() {
    lift_test::g_current_case = "decode";
    expectText("utf8-valid", lift::plugin_text::decodeText("\xE5\xA4\xA9\xE7\xB5\x90", TextEncoding::Utf8),
               std::u32string(U"\u5929\u7D50"));  // 天結
    expectText("cp932-valid", lift::plugin_text::decodeText("\x82\xA0", TextEncoding::Cp932),
               std::u32string(U"\u3042"));  // あ
    // 截断的 3 字节 UTF-8 ⇒ U+FFFD（前进 1 B；⛔ 整行失败）。
    expectText("utf8-truncated", lift::plugin_text::decodeText("\xE3\x81", TextEncoding::Utf8),
               std::u32string(U"\uFFFD\uFFFD"));
    // 非法首字节 ⇒ U+FFFD，后面的合法字节继续解。
    expectText("utf8-bad-lead", lift::plugin_text::decodeText("\xFF" "A", TextEncoding::Utf8),
               std::u32string(U"\uFFFDA"));
    // 坏 CP932 序列 ⇒ 跳 1 B（不是失败、不打印）。
    expectText("cp932-bad", lift::plugin_text::decodeText("\x82", TextEncoding::Cp932), std::u32string());
    expectText("cp932-bad-then-ascii", lift::plugin_text::decodeText("\x82" "A", TextEncoding::Cp932),
               std::u32string(U"A"));
    // 空输入 ⇒ 空文本（照画 = 什么都不画）。
    expectText("empty", lift::plugin_text::decodeText("", TextEncoding::Utf8), std::u32string());
}

// =====================================================================================
// ⑤ 数字物化 + 模板
// =====================================================================================
void caseFormatAndTemplate() {
    lift_test::g_current_case = "format";
    expectText("int-0", lift::plugin_text::formatInt(0), std::u32string(U"\uFF10"));
    expectText("int-123", lift::plugin_text::formatInt(123),
               std::u32string(U"\uFF11\uFF12\uFF13"));
    expectText("int-negative", lift::plugin_text::formatInt(-1),
               std::u32string(U"\uFF0D\uFF11"));  // －１
    expectText("int-min", lift::plugin_text::formatInt(INT32_MIN),
               std::u32string(U"\uFF0D\uFF12\uFF11\uFF14\uFF17\uFF14\uFF18\uFF13\uFF16\uFF14\uFF18"));
    // `%lf` 缺省 6 位小数；`.` 原样、负号全角。
    expectText("float-1.5", lift::plugin_text::formatFloat(1.5f),
               std::u32string(U"\uFF11.\uFF15\uFF10\uFF10\uFF10\uFF10\uFF10"));
    expectText("float-negative", lift::plugin_text::formatFloat(-2.25f),
               std::u32string(U"\uFF0D\uFF12.\uFF12\uFF15\uFF10\uFF10\uFF10\uFF10"));

    lift_test::g_current_case = "template";
    std::u32string out;
    const std::int32_t args[2] = {3, 5};
    LIFT_CHECK(lift::plugin_text::applyTemplate(U"出 %d / 上限 %d", args, 2, &out));
    expectText("template-two", out, std::u32string(U"出 \uFF13 / 上限 \uFF15"));
    // `%%` = 字面 `%`；其它 `%` 序列原样；结尾孤立 `%` 原样。
    LIFT_CHECK(lift::plugin_text::applyTemplate(U"100%% %d", args, 2, &out));
    expectText("template-percent", out, std::u32string(U"100% \uFF13"));
    LIFT_CHECK(lift::plugin_text::applyTemplate(U"%s %", args, 2, &out));
    expectText("template-other", out, std::u32string(U"%s %"));
    // 参数不足 ⇒ 作者错误（整条失败）。
    LIFT_CHECK(!lift::plugin_text::applyTemplate(U"%d %d", args, 1, &out));
    // 多个参数只用前两个（cmd=0 只声明 int0 / int1）。
    LIFT_CHECK(lift::plugin_text::applyTemplate(U"%d", args, 2, &out));
    expectText("template-first-arg", out, std::u32string(U"\uFF13"));

    // M3：模板只作用于 **type 2（内联文本）**；type 14 的名字里 `%d` 是字面字符。
    lift::plugin_text::TextOperand inline_text;
    inline_text.ok = true;
    inline_text.type = 2;
    inline_text.text = U"出 %d";
    LIFT_CHECK(lift::plugin_text::buildTextLine(inline_text, args, 2, &out));
    expectText("line-template-inline", out, std::u32string(U"出 \uFF13"));

    lift::plugin_text::TextOperand name_text;
    name_text.ok = true;
    name_text.type = 14;  // 名字行（CP932）—— 不做模板替换
    name_text.text = U"100%d";
    LIFT_CHECK(lift::plugin_text::buildTextLine(name_text, args, 2, &out));
    expectText("line-name-not-template", out, std::u32string(U"100%d"));
}

// =====================================================================================
// ⑨ 写侧：`readRecordOperand`（只取记录地址）+ `encodeUtf8`（码位 → UTF-8）
// =====================================================================================
void caseRecordOperand() {
    lift_test::g_current_case = "record-operand";
    GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    const OperandFrame f = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(f.ok);

    // type 11：本帧 local-string 池基址 + 28*raw。
    putOperand(mem, 2, 11u, 3u);
    {
        const auto r = lift::plugin_text::readRecordOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 11u);
        LIFT_CHECK_EQ_U32(r.record, kLocalStringPool + 28u * 3u);
    }
    // type 5：global-string 池基址 + 28*raw。
    putOperand(mem, 2, 5u, 2u);
    {
        const auto r = lift::plugin_text::readRecordOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 5u);
        LIFT_CHECK_EQ_U32(r.record, kGlobalStringPool + 28u * 2u);
    }
    // type 8：全局串指针池解引用（槽里是记录地址）。
    put32(mem, kGlobalStringPtrPool + 4u * 1u, kGlobalStringPool + 28u * 4u);
    putOperand(mem, 2, 8u, 1u);
    {
        const auto r = lift::plugin_text::readRecordOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 8u);
        LIFT_CHECK_EQ_U32(r.record, kGlobalStringPool + 28u * 4u);
    }
    // type 14：局部串指针池解引用（名字行）。
    put32(mem, kLocalStringPtrPool + 4u * 2u, kLocalStringPool + 28u * 5u);
    putOperand(mem, 2, 14u, 2u);
    {
        const auto r = lift::plugin_text::readRecordOperand(f, 2);
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_U32(r.type, 14u);
        LIFT_CHECK_EQ_U32(r.record, kLocalStringPool + 28u * 5u);
    }
    // 8 / 14 的 rec == 0 ⇒ 不是记录（ok=false）。
    put32(mem, kGlobalStringPtrPool + 4u * 3u, 0u);
    putOperand(mem, 2, 8u, 3u);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
    put32(mem, kLocalStringPtrPool + 4u * 3u, 0u);
    putOperand(mem, 2, 14u, 3u);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
    // type 2（内联）/ type 0（立即数）不是记录操作数。
    putOperand(mem, 2, 2u, 0u);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
    putOperand(mem, 2, 0u, 0u);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
    // 28*raw 必须按 64 位算：32 位回绕会落到池前的已提交内存。
    putOperand(mem, 2, 11u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
    putOperand(mem, 2, 5u, 0x3FFFFFFDu);
    LIFT_CHECK(!lift::plugin_text::readRecordOperand(f, 2).ok);
}

void expectBytes(const char* what, const std::string& got, std::string_view want) {
    ++lift_test::g_checks;
    if (got.size() == want.size() && std::memcmp(got.data(), want.data(), got.size()) == 0) return;
    lift_test::failf(__FILE__, __LINE__, "%s: UTF-8 字节不一致（got %zu B, want %zu B）", what, got.size(),
                     want.size());
    std::string hex;
    char buf[8];
    for (const unsigned char b : got) {
        std::snprintf(buf, sizeof(buf), "%02X ", static_cast<unsigned>(b));
        hex += buf;
    }
    std::fprintf(stderr, "  got : %s\n", hex.c_str());
}

void caseEncodeUtf8() {
    lift_test::g_current_case = "encode-utf8";
    using lift::plugin_text::encodeUtf8;
    expectBytes("ascii", encodeUtf8(U"Ab1"), std::string_view("Ab1"));
    expectBytes("bmp", encodeUtf8(U"\u5929\u7D50"),
                std::string_view("\xE5\xA4\xA9\xE7\xB5\x90"));  // 天結
    expectBytes("fullwidth-digit", encodeUtf8(U"\uFF10"), std::string_view("\xEF\xBC\x90"));  // １０
    expectBytes("non-bmp", encodeUtf8(U"\U0001F600"), std::string_view("\xF0\x9F\x98\x80"));  // 😀
    // 孤立代理 / 超出 Unicode 范围 ⇒ U+FFFD（EF BF BD），⛔ 不抛、⛔ 不截断。
    expectBytes("lone-surrogate", encodeUtf8(std::u32string(1, static_cast<char32_t>(0xD800))),
                std::string_view("\xEF\xBF\xBD"));
    expectBytes("lone-low-surrogate", encodeUtf8(std::u32string(1, static_cast<char32_t>(0xDFFF))),
                std::string_view("\xEF\xBF\xBD"));
    expectBytes("out-of-range", encodeUtf8(std::u32string(1, static_cast<char32_t>(0x110000))),
                std::string_view("\xEF\xBF\xBD"));
    // 往返：对解码器产出的合法码位，decodeText(encodeUtf8(s), Utf8) == s。
    const std::u32string roundtrip[] = {std::u32string(), std::u32string(U"ASCII"),
                                        std::u32string(U"\u5929\u7D50"),
                                        std::u32string(U"\uFF11 / \uFF11\uFF10"),
                                        std::u32string(U"\U0001F600")};
    for (const std::u32string& s : roundtrip) {
        expectText("utf8-roundtrip", lift::plugin_text::decodeText(encodeUtf8(s), TextEncoding::Utf8), s);
    }
}

// =====================================================================================
// ⑥ 帧现场：Engine / 帧记录 / key 读不到 ⇒ 宿主不变量故障（⛔ 作者错误）
// =====================================================================================
void caseFrameInvariants() {
    lift_test::g_current_case = "frame-invariants";
    GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    LIFT_CHECK(lift::plugin_text::readOperandFrame(mem, kEngine).ok);
    LIFT_CHECK(!lift::plugin_text::readOperandFrame(mem, 0u).ok);
    // cur 越界（>= 40）。
    put32(mem, kEngine + lift::kEngineCurOffset, 40u);
    const OperandFrame bad = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(!bad.ok);
    LIFT_CHECK(bad.why != nullptr);
    // 指令下标口径：cmd 是第 1 个操作数（pc+8）。
    put32(mem, kEngine + lift::kEngineCurOffset, 0u);
    // I-4：`pc` 指向未提交内存 ⇒ 宿主不变量故障（why 点名；⛔ 不能当作者错误静默 no-op）。
    put32(mem, kFrame + lift::kFramePcOffset, 0x60000000u);
    {
        const OperandFrame bad_pc = lift::plugin_text::readOperandFrame(mem, kEngine);
        LIFT_CHECK(!bad_pc.ok);
        LIFT_CHECK(bad_pc.why != nullptr && std::strcmp(bad_pc.why, "pc-uncommitted") == 0);
    }
    put32(mem, kFrame + lift::kFramePcOffset, kPc);
    putOperand(mem, 1, 0u, 0u);
    const OperandFrame f = lift::plugin_text::readOperandFrame(mem, kEngine);
    std::uint32_t type = 0xFFFFFFFFu;
    std::uint32_t raw = 0xFFFFFFFFu;
    LIFT_CHECK(lift::plugin_text::readOperandSlot(f, 1, &type, &raw));
    LIFT_CHECK_EQ_U32(type, 0u);
    LIFT_CHECK_EQ_U32(raw, 0u);
    LIFT_CHECK(!lift::plugin_text::readOperandSlot(f, 0, &type, &raw));  // 下标 0 不是操作数
}

// =====================================================================================
// ⑦ `cmd=0` 的 face 选择（`style` bit1）：纯函数判据，⛔ 不依赖字体 / guest
// =====================================================================================
// ★ 只断言**选哪个 face**（设计 §2.4）：bit1=1 ⇒ Host（CP932 / Amayui CN）；bit1=0 ⇒ Std（可用时），
//   缺 Std 才退回 Host；bold（bit0）不换 face。
// ⛔ 不断言"字符串会变成哈尔皮亚"—— 那是字体 cmap 的映射，不是 shim 的决策。
void caseFontFace() {
    lift_test::g_current_case = "font-face";
    // 名字行（HUD.asm.txt:162 的 `style=2`）：bit1=1 ⇒ 永远 Host，与 Std 是否可用无关。
    expectFace("style-2-std-available", lift::fontFaceForStyle(2u, /*std_available=*/true),
               lift::FontFace::Host);  // ← 修前（只看 std 可用性）必红
    expectFace("style-2-std-missing", lift::fontFaceForStyle(2u, /*std_available=*/false),
               lift::FontFace::Host);
    // 数量 / 状态行（`style=0`）：Std 可用就用 Std，缺了才退回 Host。
    expectFace("style-0-std-available", lift::fontFaceForStyle(0u, /*std_available=*/true),
               lift::FontFace::Std);
    expectFace("style-0-std-missing", lift::fontFaceForStyle(0u, /*std_available=*/false),
               lift::FontFace::Host);
    // bold（bit0）**不**改变 face 选择。
    expectFace("style-1-bold-only", lift::fontFaceForStyle(1u, /*std_available=*/true), lift::FontFace::Std);
    expectFace("style-3-bold-and-cn", lift::fontFaceForStyle(3u, /*std_available=*/true),
               lift::FontFace::Host);
    // 常量本身（唯一定义在 `plugin_script_opcode.h`）：bit 口径不许漂。
    LIFT_CHECK_EQ_U32(lift::kStyleBold, 1u);
    LIFT_CHECK_EQ_U32(lift::kStyleAmayuiCn, 2u);
    LIFT_CHECK_EQ_U32(lift::kStyleMask, 3u);
}

}  // namespace

int main() {
    caseIntCodec();
    caseIntTypes();
    caseTextTypes();
    caseRecordOperand();
    caseEncodeUtf8();
    caseDecode();
    caseFormatAndTemplate();
    caseFrameInvariants();
    caseFontFace();
    return lift_test::finish("plugin-script-text");
}
