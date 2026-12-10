// emulator-lift · 插件脚本 `0x3F2` 的通用操作数取值器 —— 实现
//
// ★ 合同、失败分类与下标口径见头注 / `docs/03-emulator/utf8-text-bridge-design.md` §3。
// ★ 本文件**只读** guest 内存（⛔ 不写、⛔ 不碰引擎 scratch / 字体 / 缓存），所以纯档 CTest 能直接驱动。
#include "plugin/plugin_script_operands.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "core/cp932.h"        // cp932ToWide（自带码表；坏序列跳 1 B）
#include "core/engine_marker.h"  // cur / 帧记录 / 脚本体上界 / key 偏移
#include "core/memory.h"
#include "host/value_codec.h"  // decodeInt：int 池编码的**唯一**公式
#include "ui/script_globals.h" // 全局 int / float / string 池偏移与 28 B 记录布局（同一份常量）

namespace lift {
namespace plugin_text {
namespace {

// ---- 引擎侧偏移（EA 锚在设计 §3.1 / §3.2；`已核`）----
constexpr std::uint32_t kGlobalPtrPoolOffset = 0x0005D818u;           // type 6：全局指针池基址
constexpr std::uint32_t kGlobalFloatPtrPoolOffset = 0x0005D820u;      // type 7：全局浮点指针池基址
constexpr std::uint32_t kGlobalStringPtrPoolOffset = 0x0005D828u;     // type 8：全局串指针池基址
constexpr std::uint32_t kLocalIntPoolOffset = 0x00000020u;            // type 9：局部 int 池基址
constexpr std::uint32_t kLocalFloatPoolOffset = 0x00000024u;          // type 10：局部浮点池基址
constexpr std::uint32_t kLocalStringPoolOffset = 0x00000028u;         // type 11：局部串池基址
constexpr std::uint32_t kLocalPtrPoolOffset = 0x0000002Cu;            // type 12：局部指针池基址
constexpr std::uint32_t kLocalFloatPtrPoolOffset = 0x00000030u;       // type 13：局部浮点指针池基址
constexpr std::uint32_t kLocalStringPtrPoolOffset = 0x00000034u;      // type 14：局部串指针池基址

// 文本长度上限 = `kMaxPluginTextBytes`（设计 §3.2）：超限 = 作者错误（静默 no-op，⛔ 不截断半个字符）。
// ★ 4096 = **内容长度**上限；NUL 允许落在第 4097 字节（循环多读 1 B 只判终止符）。
// ★ 读侧与写侧（`cmd=1` 的 `too_long`）共用同一个常量 ⇒ 写进去的串必然读得回来。
// atoi 的扫描上限：引擎 `_atoi` 扫到 NUL；这里用文本上限兜底（防"没有 NUL 的垃圾串"跑飞）。
constexpr std::size_t kMaxAtoiBytes = kMaxPluginTextBytes;
// float → int 的截断：与 x86 `cvttss2si` 一致，越界 / NaN 给 INT_MIN。
constexpr float kIntMinAsFloat = -2147483648.0f;
constexpr float kIntMaxExclusive = 2147483648.0f;

bool addrOk(std::uint64_t ea, std::size_t bytes) {
    return ea <= 0xFFFFFFFFull && ea + bytes <= 0x100000000ull;
}

bool readU32(const OperandFrame& f, std::uint64_t ea, std::uint32_t* out) {
    if (f.mem == nullptr || !addrOk(ea, 4)) return false;
    const std::uint32_t at = static_cast<std::uint32_t>(ea);
    if (!f.mem->committed(at, 4)) return false;
    *out = f.mem->rd32(at);
    return true;
}

bool readU8(const OperandFrame& f, std::uint64_t ea, std::uint8_t* out) {
    if (f.mem == nullptr || !addrOk(ea, 1)) return false;
    const std::uint32_t at = static_cast<std::uint32_t>(ea);
    if (!f.mem->committed(at, 1)) return false;
    *out = f.mem->rd8(at);
    return true;
}

float bitsToFloat(std::uint32_t bits) {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

std::int32_t truncFloatToInt(float v) {
    if (!std::isfinite(v) || v < kIntMinAsFloat || v >= kIntMaxExclusive) return INT32_MIN;
    return static_cast<std::int32_t>(v);  // C++ 的 float→int 就是向零截断
}

// 池基址 **每次现读**（设计 §3.1：池指针会被换缓冲，⛔ 缓存）。0 = 池未装 ⇒ 作者错误。
bool readGlobalPool(const OperandFrame& f, std::uint32_t offset, std::uint32_t* base) {
    return readU32(f, static_cast<std::uint64_t>(f.engine) + offset, base) && *base != 0;
}

bool readLocalPool(const OperandFrame& f, std::uint32_t offset, std::uint32_t* base) {
    return readU32(f, static_cast<std::uint64_t>(f.frame) + offset, base) && *base != 0;
}

// 28 B 记录 / 指针池条目 → 记录地址。
enum class RecordPool { GlobalString, LocalString, GlobalStringPtr, LocalStringPtr };

bool recordAddress(const OperandFrame& f, RecordPool pool, std::uint32_t raw, std::uint32_t* rec) {
    std::uint32_t base = 0;
    switch (pool) {
        case RecordPool::GlobalString: {
            if (!readGlobalPool(f, kScriptGlobalStringBaseOffset, &base)) return false;
            // ★ 地址一律 64 位算并检查 ≤ 0xFFFFFFFF（设计 §3.1）：28*raw 在 32 位里会回绕，
            //   回绕后可能指向池前的已提交内存，把无关字节当记录读。
            const std::uint64_t at = static_cast<std::uint64_t>(base) +
                                     static_cast<std::uint64_t>(kScriptGlobalStringSlotBytes) * raw;
            if (at > 0xFFFFFFFFull) return false;
            *rec = static_cast<std::uint32_t>(at);
            return true;
        }
        case RecordPool::LocalString: {
            if (!readLocalPool(f, kLocalStringPoolOffset, &base)) return false;
            const std::uint64_t at = static_cast<std::uint64_t>(base) +
                                     static_cast<std::uint64_t>(kScriptGlobalStringSlotBytes) * raw;
            if (at > 0xFFFFFFFFull) return false;
            *rec = static_cast<std::uint32_t>(at);
            return true;
        }
        case RecordPool::GlobalStringPtr:
            if (!readGlobalPool(f, kGlobalStringPtrPoolOffset, &base)) return false;
            return readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, rec);
        case RecordPool::LocalStringPtr:
            if (!readLocalPool(f, kLocalStringPtrPoolOffset, &base)) return false;
            return readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, rec);
    }
    return false;
}

// 记录 → 原始字节（⛔ 不解码；编码是**该 cmd 的参数表**的事，见 `readTextOperand` 的调用方）。
//   `capacity = *(uint32*)(rec+0x14)`；`>= 0x10` ⇒ 数据 = `*(char**)rec`，否则 = `rec`；NUL 结尾。
bool readRecordBytes(const OperandFrame& f, std::uint32_t rec, std::string* out) {
    std::uint32_t capacity = 0;
    if (!readU32(f, static_cast<std::uint64_t>(rec) + kScriptGlobalStringCapacityOffset, &capacity)) {
        return false;
    }
    std::uint32_t data = rec;
    if (capacity >= kScriptGlobalStringInlineThreshold) {
        if (!readU32(f, rec, &data) || data == 0) return false;
    }
    out->clear();
    // ★ 内容上限 4096 B：i == kMaxPluginTextBytes 时只多读 1 B 判 NUL（NUL 落在第 4097 字节仍合法）。
    for (std::size_t i = 0; i <= kMaxPluginTextBytes; ++i) {
        std::uint8_t b = 0;
        if (!readU8(f, static_cast<std::uint64_t>(data) + i, &b)) return false;
        if (b == 0) return true;
        if (i == kMaxPluginTextBytes) break;  // 4096 B 内容 + 非 NUL ⇒ 超限 = 作者错误
        out->push_back(static_cast<char>(b));
    }
    return false;
}

// type 2 的内联串：`body + 4*raw`，逐字节 `b ^ 0xFF` 读到 `0x00`（v4 布局）。
bool readInlineXorBytes(const OperandFrame& f, std::uint32_t raw, std::string* out) {
    if (f.body == 0) return false;
    const std::uint64_t off = static_cast<std::uint64_t>(raw) * 4ull;
    if (off >= kScriptBodyMaxBytes) return false;
    const std::uint64_t ea = static_cast<std::uint64_t>(f.body) + off;
    out->clear();
    // ★ 同上：内容上限 4096 B，NUL 允许在第 4097 字节（多读 1 B 只判终止符）。
    for (std::size_t i = 0; i <= kMaxPluginTextBytes; ++i) {
        std::uint8_t b = 0;
        if (!readU8(f, ea + i, &b)) return false;
        const std::uint8_t decoded = static_cast<std::uint8_t>(b ^ 0xFFu);
        if (decoded == 0) return true;
        if (i == kMaxPluginTextBytes) break;
        out->push_back(static_cast<char>(decoded));
    }
    return false;
}

// 引擎的 `atoi`：前导空白 + 可选符号 + 十进制数字；遇非数字 / NUL 停。无数字 ⇒ 0（不是失败）。
bool guestAtoi(const OperandFrame& f, std::uint64_t ea, std::int32_t* out) {
    std::size_t i = 0;
    std::uint8_t b = 0;
    auto peek = [&](std::size_t at) { return readU8(f, ea + at, &b); };
    // 地址读不到 ⇒ 作者错误（⛔ 不把"读不到"当成 0）。
    // 前导空白
    while (i < kMaxAtoiBytes) {
        if (!peek(i)) return false;
        if (b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\v' || b == '\f') {
            ++i;
            continue;
        }
        break;
    }
    bool negative = false;
    if (i < kMaxAtoiBytes) {
        if (!peek(i)) return false;
        if (b == '+' || b == '-') {
            negative = b == '-';
            ++i;
        }
    }
    std::int64_t acc = 0;
    while (i < kMaxAtoiBytes) {
        if (!peek(i)) return false;
        if (b < '0' || b > '9') break;
        acc = acc * 10 + static_cast<std::int64_t>(b - '0');
        if (acc > 0x7FFFFFFFll) acc = 0x7FFFFFFFll;  // atoi 溢出是 UB；这里夹到 int32 上界
        ++i;
    }
    *out = static_cast<std::int32_t>(negative ? -acc : acc);
    return true;
}

// 已读出的字节串上的 `atoi`（记录路径：记录字节是**明文**，⛔ 不做 XOR 解码）。
std::int32_t atoiBytes(std::string_view bytes) {
    std::size_t i = 0;
    while (i < bytes.size()) {
        const char c = bytes[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
            ++i;
            continue;
        }
        break;
    }
    bool negative = false;
    if (i < bytes.size() && (bytes[i] == '+' || bytes[i] == '-')) {
        negative = bytes[i] == '-';
        ++i;
    }
    std::int64_t acc = 0;
    while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9') {
        acc = acc * 10 + static_cast<std::int64_t>(bytes[i] - '0');
        if (acc > 0x7FFFFFFFll) acc = 0x7FFFFFFFll;
        ++i;
    }
    return static_cast<std::int32_t>(negative ? -acc : acc);
}

bool readFloatValue(const OperandFrame& f, std::uint32_t type, std::uint32_t raw, float* out) {
    switch (type) {
        case 1:  // float 立即数（IEEE 位型）
            *out = bitsToFloat(raw);
            return true;
        case 4: {  // global-float(池里是裸位型)
            std::uint32_t base = 0;
            if (!readGlobalPool(f, kScriptGlobalFloatBaseOffset, &base)) return false;
            std::uint32_t bits = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &bits)) return false;
            *out = bitsToFloat(bits);
            return true;
        }
        case 10: {  // local-float(池里是裸位型)
            std::uint32_t base = 0;
            if (!readLocalPool(f, kLocalFloatPoolOffset, &base)) return false;
            std::uint32_t bits = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &bits)) return false;
            *out = bitsToFloat(bits);
            return true;
        }
        default:
            return false;
    }
}

// 0x8003 / 0x8009：数组句柄。`p = decode(pool slot)`；`p == 0 || p[1] == p[0]` ⇒ 0；
// 否则 `decode(*(uint32*)p[0])`（首元素）。
bool readArrayHandle(const OperandFrame& f, std::uint32_t pool_base, std::uint32_t raw, std::int32_t* out) {
    std::uint32_t encoded = 0;
    if (!readU32(f, static_cast<std::uint64_t>(pool_base) + 4ull * raw, &encoded)) return false;
    const std::uint32_t p = decodeInt(encoded, f.key);
    if (p == 0) {
        *out = 0;
        return true;
    }
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    if (!readU32(f, p, &begin) || !readU32(f, static_cast<std::uint64_t>(p) + 4ull, &end)) return false;
    if (begin == end) {
        *out = 0;
        return true;
    }
    if (begin == 0) return false;
    std::uint32_t first = 0;
    if (!readU32(f, begin, &first)) return false;
    *out = static_cast<std::int32_t>(decodeInt(first, f.key));
    return true;
}

// `sub_41BF50` 的 int 表本体（`index` 已在外面读好 type/raw）。
bool readIntValue(const OperandFrame& f, std::uint32_t type, std::uint32_t raw, std::int32_t* out) {
    switch (type) {
        case 0:  // 立即数：raw **本身**（⛔ 不是 *(raw)）
            *out = static_cast<std::int32_t>(raw);
            return true;
        case 1: {  // float 立即数 → 截断
            *out = truncFloatToInt(bitsToFloat(raw));
            return true;
        }
        case 2: {  // 内联串 → atoi（引擎不对这些字节做 XOR 解码 ⇒ 实际恒 0）
            if (f.body == 0) return false;
            const std::uint64_t off = static_cast<std::uint64_t>(raw) * 4ull;
            if (off >= kScriptBodyMaxBytes) return false;
            return guestAtoi(f, static_cast<std::uint64_t>(f.body) + off, out);
        }
        case 3: {  // global-int（DEC）
            std::uint32_t base = 0;
            if (!readGlobalPool(f, kScriptGlobalIntBaseOffset, &base)) return false;
            std::uint32_t v = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &v)) return false;
            *out = static_cast<std::int32_t>(decodeInt(v, f.key));
            return true;
        }
        case 4: {  // global-float → 截断
            float v = 0.0f;
            if (!readFloatValue(f, 4, raw, &v)) return false;
            *out = truncFloatToInt(v);
            return true;
        }
        case 5: {  // global-string 记录 → atoi
            std::uint32_t rec = 0;
            if (!recordAddress(f, RecordPool::GlobalString, raw, &rec)) return false;
            std::string bytes;
            if (!readRecordBytes(f, rec, &bytes)) return false;
            *out = atoiBytes(bytes);
            return true;
        }
        case 6: {  // global-ptr（解引用后 DEC）
            std::uint32_t base = 0;
            if (!readGlobalPool(f, kGlobalPtrPoolOffset, &base)) return false;
            std::uint32_t p = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &p) || p == 0) return false;
            std::uint32_t v = 0;
            if (!readU32(f, p, &v)) return false;
            *out = static_cast<std::int32_t>(decodeInt(v, f.key));
            return true;
        }
        case 7: {  // global-float-ptr（解引用后裸位型）
            std::uint32_t base = 0;
            if (!readGlobalPool(f, kGlobalFloatPtrPoolOffset, &base)) return false;
            std::uint32_t p = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &p) || p == 0) return false;
            std::uint32_t bits = 0;
            if (!readU32(f, p, &bits)) return false;
            *out = truncFloatToInt(bitsToFloat(bits));
            return true;
        }
        case 9: {  // local-int（DEC）
            std::uint32_t base = 0;
            if (!readLocalPool(f, kLocalIntPoolOffset, &base)) return false;
            std::uint32_t v = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &v)) return false;
            *out = static_cast<std::int32_t>(decodeInt(v, f.key));
            return true;
        }
        case 10: {  // local-float → 截断
            float v = 0.0f;
            if (!readFloatValue(f, 10, raw, &v)) return false;
            *out = truncFloatToInt(v);
            return true;
        }
        case 11: {  // local-string 记录 → atoi
            std::uint32_t rec = 0;
            if (!recordAddress(f, RecordPool::LocalString, raw, &rec)) return false;
            std::string bytes;
            if (!readRecordBytes(f, rec, &bytes)) return false;
            *out = atoiBytes(bytes);
            return true;
        }
        case 12: {  // local-ptr（解引用后 DEC）
            std::uint32_t base = 0;
            if (!readLocalPool(f, kLocalPtrPoolOffset, &base)) return false;
            std::uint32_t p = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &p) || p == 0) return false;
            std::uint32_t v = 0;
            if (!readU32(f, p, &v)) return false;
            *out = static_cast<std::int32_t>(decodeInt(v, f.key));
            return true;
        }
        case 13: {  // local-float-ptr（解引用后裸位型）
            std::uint32_t base = 0;
            if (!readLocalPool(f, kLocalFloatPtrPoolOffset, &base)) return false;
            std::uint32_t p = 0;
            if (!readU32(f, static_cast<std::uint64_t>(base) + 4ull * raw, &p) || p == 0) return false;
            std::uint32_t bits = 0;
            if (!readU32(f, p, &bits)) return false;
            *out = truncFloatToInt(bitsToFloat(bits));
            return true;
        }
        case 0x8003u: {  // global 数组句柄
            std::uint32_t base = 0;
            if (!readGlobalPool(f, kScriptGlobalIntBaseOffset, &base)) return false;
            return readArrayHandle(f, base, raw, out);
        }
        case 0x8009u: {  // local 数组句柄
            std::uint32_t base = 0;
            if (!readLocalPool(f, kLocalIntPoolOffset, &base)) return false;
            return readArrayHandle(f, base, raw, out);
        }
        default:
            return false;  // 8 / 14 是串（int 表抛异常）、0x8005 / 0x800B 亦是作者错误
    }
}

std::u32string widenNumber(const char* ascii) {
    std::u32string out;
    for (const char* p = ascii; p != nullptr && *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= '0' && c <= '9') {
            out.push_back(static_cast<char32_t>(0xFF10u + static_cast<unsigned>(c - '0')));
        } else if (c == '-') {
            out.push_back(U'\uFF0D');  // 全角负号
        } else {
            out.push_back(static_cast<char32_t>(c));  // `.` / 指数符号 / nan / inf 原样
        }
    }
    return out;
}

// UTF-8 → 码位：与 `src/ui/raster.cpp` 的匿名 `nextCodepoint` **同一条规则**
// （非法首字节 / 截断 / 坏续字节 ⇒ U+FFFD，前进 1 B）。
std::u32string decodeUtf8Codepoints(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    std::size_t i = 0;
    const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(s[at]); };
    while (i < s.size()) {
        const unsigned char c0 = byte(i);
        if (c0 < 0x80) {
            out.push_back(c0);
            ++i;
            continue;
        }
        int extra = 0;
        char32_t cp = 0;
        if ((c0 & 0xE0) == 0xC0) {
            extra = 1;
            cp = c0 & 0x1Fu;
        } else if ((c0 & 0xF0) == 0xE0) {
            extra = 2;
            cp = c0 & 0x0Fu;
        } else if ((c0 & 0xF8) == 0xF0) {
            extra = 3;
            cp = c0 & 0x07u;
        } else {
            out.push_back(U'\uFFFD');
            ++i;
            continue;
        }
        if (i + static_cast<std::size_t>(extra) >= s.size()) {
            out.push_back(U'\uFFFD');
            ++i;
            continue;
        }
        bool bad = false;
        for (int k = 1; k <= extra; ++k) {
            const unsigned char c = byte(i + static_cast<std::size_t>(k));
            if ((c & 0xC0) != 0x80) {
                bad = true;
                break;
            }
            cp = (cp << 6) | (c & 0x3Fu);
        }
        if (bad) {
            out.push_back(U'\uFFFD');
            ++i;
            continue;
        }
        out.push_back(cp);
        i += static_cast<std::size_t>(extra) + 1u;
    }
    return out;
}

// CP932 → 码位：`cp932ToWide` 自带表与"坏序列跳 1 B"的语义（设计 §3.2）。代理对合成一个码位。
std::u32string decodeCp932Codepoints(std::string_view s) {
    std::size_t bad = 0;  // 坏字节**不诊断**（P0）；这里只要它的"跳 1 B"行为
    const std::u16string wide = cp932ToWide(s, &bad);
    (void)bad;
    std::u32string out;
    out.reserve(wide.size());
    for (std::size_t i = 0; i < wide.size(); ++i) {
        const char16_t u = wide[i];
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < wide.size()) {
            const char16_t low = wide[i + 1];
            if (low >= 0xDC00 && low <= 0xDFFF) {
                out.push_back(static_cast<char32_t>(0x10000u + ((static_cast<unsigned>(u) - 0xD800u) << 10) +
                                                    (static_cast<unsigned>(low) - 0xDC00u)));
                ++i;
                continue;
            }
        }
        out.push_back(static_cast<char32_t>(u));
    }
    return out;
}

}  // namespace

OperandFrame readOperandFrame(const GuestMemory& mem, std::uint32_t engine) {
    OperandFrame f;
    f.mem = &mem;
    f.engine = engine;
    if (engine == 0) {
        f.why = "engine-zero";
        return f;
    }
    std::uint32_t cur = 0;
    if (!readU32(f, static_cast<std::uint64_t>(engine) + kEngineCurOffset, &cur)) {
        f.why = "cur-unreadable";
        return f;
    }
    if (cur >= kFrameCount) {
        f.why = "cur-out-of-range";
        return f;
    }
    f.cur = cur;
    const std::uint64_t frame =
        static_cast<std::uint64_t>(engine) + kEngineFrameBase + static_cast<std::uint64_t>(kFrameStride) * cur;
    if (!addrOk(frame, 8) || !mem.committed(static_cast<std::uint32_t>(frame), 8)) {
        f.why = "frame-unreadable";
        return f;
    }
    f.frame = static_cast<std::uint32_t>(frame);
    f.body = mem.rd32(f.frame + kFrameBodyBaseOffset);
    f.pc = mem.rd32(f.frame + kFramePcOffset);
    if (f.pc == 0) {
        f.why = "pc-zero";
        return f;
    }
    // ★ I-4：`pc` 指向的指令必须已提交（opcode + 第 1 个操作数的 type/raw = 12 B）。
    //   `pc` 来自帧记录 / 派发器，不是作者能写出来的（汇编器不会产出半条指令）⇒ 这是**宿主不变量故障**，
    //   ⛔ 不能当作者错误静默 no-op（否则派发器按上一条的长度推进，VM 静默错位）。
    if (!addrOk(f.pc, 12) || !mem.committed(f.pc, 12)) {
        f.why = "pc-uncommitted";
        return f;
    }
    if (!readU32(f, static_cast<std::uint64_t>(engine) + kScriptGlobalIntKeyOffset, &f.key)) {
        f.why = "key-unreadable";
        return f;
    }
    f.ok = true;
    return f;
}

bool readOperandSlot(const OperandFrame& f, unsigned index, std::uint32_t* type, std::uint32_t* raw) {
    if (!f.ok || index == 0) return false;  // 下标 1 起、含 cmd（见头注）
    const std::uint64_t raw_ea = static_cast<std::uint64_t>(f.pc) + 8ull * index;
    if (raw_ea < 4) return false;
    return readU32(f, raw_ea - 4, type) && readU32(f, raw_ea, raw);
}

IntOperand readIntOperand(const OperandFrame& f, unsigned index) {
    IntOperand r;
    std::uint32_t type = 0;
    std::uint32_t raw = 0;
    if (!readOperandSlot(f, index, &type, &raw)) return r;
    std::int32_t value = 0;
    if (!readIntValue(f, type, raw, &value)) return r;
    r.ok = true;
    r.value = value;
    return r;
}

TextOperand readTextOperand(const OperandFrame& f, unsigned index, TextEncoding encoding) {
    TextOperand r;
    std::uint32_t type = 0;
    std::uint32_t raw = 0;
    if (!readOperandSlot(f, index, &type, &raw)) return r;
    r.type = type;  // 模板门（§3.3）要知道"这是内联文本还是记录 / 名字"
    switch (type) {
        case 2: {  // 内联（b ^ 0xFF 到 0x00）
            std::string bytes;
            if (!readInlineXorBytes(f, raw, &bytes)) return r;
            r.text = decodeText(bytes, encoding);
            r.ok = true;
            return r;
        }
        case 5:
        case 11: {  // 全局 / 局部 28 B 记录
            std::uint32_t rec = 0;
            if (!recordAddress(f, type == 5 ? RecordPool::GlobalString : RecordPool::LocalString, raw, &rec)) {
                return r;
            }
            std::string bytes;
            if (!readRecordBytes(f, rec, &bytes)) return r;
            r.text = decodeText(bytes, encoding);
            r.ok = true;
            return r;
        }
        case 8:
        case 14: {  // 全局 / 局部 串指针池 → 记录（14 = 名字行）
            std::uint32_t rec = 0;
            if (!recordAddress(f, type == 8 ? RecordPool::GlobalStringPtr : RecordPool::LocalStringPtr, raw, &rec)) {
                return r;
            }
            if (rec == 0) return r;
            std::string bytes;
            if (!readRecordBytes(f, rec, &bytes)) return r;
            r.text = decodeText(bytes, encoding);
            r.ok = true;
            return r;
        }
        case 0:
        case 3:
        case 6:
        case 9:
        case 12: {  // int 物化
            std::int32_t value = 0;
            if (!readIntValue(f, type, raw, &value)) return r;
            r.text = formatInt(value);
            r.ok = true;
            return r;
        }
        case 1:
        case 4:
        case 10: {  // float 物化（%lf）
            float value = 0.0f;
            if (!readFloatValue(f, type, raw, &value)) return r;
            r.text = formatFloat(value);
            r.ok = true;
            return r;
        }
        default:
            return r;  // 7 / 13 / 0x8003 一族 ⇒ 作者错误
    }
}

RecordOperand readRecordOperand(const OperandFrame& f, unsigned index) {
    RecordOperand r;
    std::uint32_t type = 0;
    std::uint32_t raw = 0;
    if (!readOperandSlot(f, index, &type, &raw)) return r;
    std::uint32_t rec = 0;
    switch (type) {
        case 5:  // global-string：池基址 + 28*raw
            if (!recordAddress(f, RecordPool::GlobalString, raw, &rec)) return r;
            break;
        case 11:  // local-string：池基址 + 28*raw
            if (!recordAddress(f, RecordPool::LocalString, raw, &rec)) return r;
            break;
        case 8:  // global string-ptr：池解引用；0 = 空
            if (!recordAddress(f, RecordPool::GlobalStringPtr, raw, &rec) || rec == 0) return r;
            break;
        case 14:  // local string-ptr：池解引用；0 = 空
            if (!recordAddress(f, RecordPool::LocalStringPtr, raw, &rec) || rec == 0) return r;
            break;
        default:
            return r;  // 2（内联）/ 0（立即数）/ 数字物化 / 抛异常 type ⇒ 不是记录操作数
    }
    r.ok = true;
    r.type = type;
    r.record = rec;
    return r;
}

std::u32string decodeText(std::string_view bytes, TextEncoding encoding) {
    if (encoding == TextEncoding::Cp932) return decodeCp932Codepoints(bytes);
    return decodeUtf8Codepoints(bytes);
}

std::string encodeUtf8(const std::u32string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char32_t raw : text) {
        std::uint32_t cp = static_cast<std::uint32_t>(raw);
        // 孤立代理 / 超出 Unicode 范围 ⇒ U+FFFD（与读侧的单字级降级同一口径，⛔ 不抛、⛔ 不截断）。
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = 0xFFFDu;
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

std::u32string formatInt(std::int32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d", value);
    return widenNumber(buf);
}

std::u32string formatFloat(float value) {
    // `%f` == `%lf`（printf 里两者同义），缺省 6 位小数 = 引擎同款（设计 §3.3）。
    // 512 B 足以容纳 `%f` 对 float 的最大输出（1e38 ≈ 45 位 + 6 小数）。
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%f", static_cast<double>(value));
    return widenNumber(buf);
}

bool applyTemplate(const std::u32string& tmpl, const std::int32_t* args, std::size_t arg_count,
                   std::u32string* out) {
    std::u32string result;
    result.reserve(tmpl.size());
    std::size_t used = 0;
    for (std::size_t i = 0; i < tmpl.size(); ++i) {
        if (tmpl[i] != U'%') {
            result.push_back(tmpl[i]);
            continue;
        }
        if (i + 1 >= tmpl.size()) {  // 结尾孤立的 `%`：原样
            result.push_back(U'%');
            break;
        }
        const char32_t next = tmpl[i + 1];
        if (next == U'%') {  // `%%` = 字面 `%`
            result.push_back(U'%');
            ++i;
            continue;
        }
        if (next == U'd') {  // 按出现顺序吃 args
            if (used >= arg_count) return false;
            result.append(formatInt(args[used++]));
            ++i;
            continue;
        }
        // 其它 `%` 序列原样输出（作者错误，不诊断 —— 设计 §3.3）
        result.push_back(U'%');
        result.push_back(next);
        ++i;
    }
    *out = std::move(result);
    return true;
}

bool buildTextLine(const TextOperand& text, const std::int32_t* args, std::size_t arg_count,
                   std::u32string* out) {
    // ★ 只对 type 2（内联 `u"…"` / `"…"`）做模板替换。type 5/11/8/14 是 28 B 记录 / 名字行
    //   （CP932 名字里出现 `%d` 是字面字符，不是占位符）；数字物化（0/1/3/4/…）只产出数字，无需替换。
    if (text.type != 2u) {
        *out = text.text;
        return true;
    }
    return applyTemplate(text.text, args, arg_count, out);
}

}  // namespace plugin_text
}  // namespace lift
