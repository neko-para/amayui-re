// age-engine · DirectX `.x` 解析（text / binary / MSZip → `Document`；port of lift parser)
//
// =====================================================================================
// 格式来源（2026-12-03 核对；⛔ 不按记忆写）
// =====================================================================================
// ① 容器头 / 模板定义 / 数据对象 / 标准模板 UUID：
//    <https://paulbourke.net/dataformats/directx/index.html>（DirectX File Format，SDK 文档镜像）
//    - 16 字节头：`xof ` + 版本 `0303` + 格式 `txt `/`bin `/`tzip`/`bzip` + 浮点宽度 `0032`/`0064`；
//    - 模板：`template <name> { <UUID> <member>;... [限制] }`；`[ ... ]` = 开放模板，
//      `[ Name <UUID>, ... ]` = 受限模板，缺省 = 封闭；
//    - 成员：`<type> <name>[<dim>]...;`；`array <type> <name>[...]`；维度可以是字面整数或**前面已读成员**
//      的名字（本资产里 `vertices[nVertices]` / `faces[nFaces]` / `faceVertexIndices[nFaceVertexIndices]`）。
// ② 二进制 token 编码（2 字节 WORD 小端）：
//    <https://learn.microsoft.com/en-us/windows/win32/directx9/dxfile-binary-encoding> 同族资料 +
//    Assimp `code/AssetLib/X/XFileParser.cpp`（token 表：0x01 NAME / 0x02 STRING / 0x03 INTEGER /
//    0x05 GUID / 0x06 INTEGER_LIST / 0x07 FLOAT_LIST / 0x0A..0x14 标点 / 0x1F TEMPLATE /
//    0x28..0x2F 内建标量 / 0x30 void / 0x31 string / 0x32 unicode / 0x33 cstring / 0x34 array）。
//    ★ 逐字节实测（本仓 `.tmp/d3dx-mesh/sakura1.bin.x`，= 游戏唯一 `.x` 解压后 7345 B）：
//      - 名字 token：`01 00` + u32 长度 + **恰好长度个字节**（无 NUL、无对齐填充）；
//      - 字符串 token：`02 00` + u32 长度 + 长度个字节 + 尾随 `14 00`（分号）；
//      - 数值：整型 `03 00`+u32（单值）或 `06 00`+u32 计数+计数×u32（表）；浮点 `2a 00`+f32 或
//        `07 00`+u32 计数+计数×f32（表）。一张表可以跨多个成员（如 Mesh 的 `nFaces` 与所有
//        `faces[k].faceVertexIndices` 共用一个 369 项的整数表）⇒ 用**全局剩余计数**读（同 Assimp）。
//      - 模板引用类型的成员（`Matrix4x4` / `Vector` / `MeshFace` / `Coords2d` / `ColorRGBA` / `ColorRGB`）
//        在数据里**内联成员**（没有 `{`/`}`）—— 实测 `FrameTransformMatrix { <16 floats> }`。
// ③ 压缩容器（`bzip`/`tzip`）：16 字节头 + 32 位"含 16 字节头的总长" + 若干 MSZip 块；
//    每块 = u16 解压长度 + u16 压缩长度（**含** 2 字节 `CK`）+ `CK` + raw DEFLATE；
//    块之间的窗口续用（字典 = 已解出数据的最后 32 KiB）。
//    来源：Wine `d3dxof` 补丁说明（"size with xof header (16 bytes) and a 0 value" /
//    "size (16-bit), packed_size (16-bit) and compressed data (with leading 16-bit CK signature)"）
//    <https://www.winehq.org/pipermail/wine-patches/2012-February/111629.html>；
//    实测本资产：声明 7361 = 16 + 7345、块头 `B1 1C 46 0E`（解压 7345 / 压缩 3654，含 `CK`）。
// =====================================================================================
// 本模块的边界（C1 == 解析器）
// =====================================================================================
// · host-only：输入是宿主指针，输出是 `std::vector` / `std::string`；⛔ 不认 guest EA、⛔ 不写 guest。
// · 先完整解析成功再返回：所有失败都在 `*out` 被写之前 ⇒ 调用方不需要回滚。
// · 顶点 → 规范 FVF：`XYZ` (+`NORMAL`) (+`TEX1..n`)；`.x` 的**位置索引**与**法线索引**是两套
//   （`MeshNormals.faceNormals` 逐面）⇒ 按 `(位置索引, 法线索引)` 去重拆点（见 d3dx9_x.h 的注释）。
//   `DIFFUSE`/`SPECULAR` 需要 `MeshVertexColors`，它不在白名单 ⇒ 含顶点色的 `.x` 被**点名拒绝**，
//   本模块不会产出带顶点色的 FVF（⛔ 不静默丢掉顶点色）。
// · ⛔ 不做：数据引用（`{ Name }`）、蒙皮、动画、多流、非三角形面。
//   遇到即失败并点名（见各处 `failf`）。
#include "runtime/d3dx9_x.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <zlib.h>

namespace age::runtime::d3dx9x {
namespace {

// =====================================================================================
// D3DFVF / D3DDECLTYPE / D3DDECLUSAGE（SDK d3d9types.h 的枚举值；本文件只做宿主侧换算）
// ★ 与 `runtime/d3d9_pipeline.h` 的 `kFvf*` 同值（同一份 d3d9types.h）；那边是 guest 侧流水线，
//   本模块刻意**不** include 它（host-only、无 X86 依赖）—— 测试里 `fvf == 0x112` 这条断言
//   就是两边同值的外部校准。
// =====================================================================================
constexpr std::uint32_t kFvfXyz = 0x0002u;
constexpr std::uint32_t kFvfNormal = 0x0010u;
constexpr std::uint32_t kFvfTexCountShift = 8u;

constexpr std::uint32_t kDeclFloat2 = 1;
constexpr std::uint32_t kDeclFloat3 = 2;

constexpr std::uint32_t kDeclUsagePosition = 0;
constexpr std::uint32_t kDeclUsageNormal = 3;
constexpr std::uint32_t kDeclUsageTexCoord = 5;

// D3D 的 FVF 纹理坐标套数上限（D3DFVF_TEXCOUNT 的 4 位只能表达 0..8）。
constexpr std::size_t kMaxUvSets = 8;

// =====================================================================================
// 二进制 token（DirectX File Format · Binary Encoding）
// =====================================================================================
enum : std::uint16_t {
    kTokName = 0x01,
    kTokString = 0x02,
    kTokInteger = 0x03,
    kTokGuid = 0x05,
    kTokIntegerList = 0x06,
    kTokFloatList = 0x07,
    kTokOBrace = 0x0A,
    kTokCBrace = 0x0B,
    kTokOParen = 0x0C,
    kTokCParen = 0x0D,
    kTokOBracket = 0x0E,
    kTokCBracket = 0x0F,
    kTokOAngle = 0x10,
    kTokCAngle = 0x11,
    kTokDot = 0x12,
    kTokComma = 0x13,
    kTokSemicolon = 0x14,
    kTokTemplate = 0x1F,
    kTokWord = 0x28,
    kTokDword = 0x29,
    kTokFloat = 0x2A,
    kTokDouble = 0x2B,
    kTokChar = 0x2C,
    kTokUchar = 0x2D,
    kTokSword = 0x2E,
    kTokSdword = 0x2F,
    kTokVoid = 0x30,
    kTokStringType = 0x31,
    kTokUnicode = 0x32,
    kTokCstring = 0x33,
    kTokArray = 0x34,
};

// 不可信输入的上限（超过即失败，⛔ 不按输入大小盲分配）。
constexpr std::size_t kMaxInflated = 64u * 1024u * 1024u;  // 解压后上限
constexpr std::uint32_t kMaxArrayItems = 1u << 22;         // 单个数组元素数上限
constexpr std::uint32_t kMaxMeshVertices = 1u << 20;       // nVertices 上限
constexpr std::uint32_t kMaxMeshFaces = 1u << 20;          // nFaces 上限
constexpr std::uint32_t kMaxStringLen = 4096;              // 名字 / 字符串长度上限
constexpr std::size_t kMszipWindow = 32768;                // MSZip 的 32 KiB 窗口

// =====================================================================================
// 模板 / 数据对象的**内部**表示（只在本 TU 里用；公开模型见 d3dx9_x.h）
// =====================================================================================
struct DimRef {
    bool literal = true;
    std::uint32_t value = 0;  // literal 时的整数
    std::string ref;          // 否则是前面某个成员的名字
};

struct MemberDef {
    std::uint16_t type = 0;  // 内建标量 token，或 `kTokName` 表示"模板引用"
    std::string type_name;   // type == kTokName 时引用到的模板名
    std::string name;
    bool array = false;
    std::vector<DimRef> dims;
};

struct TemplateDef {
    std::string name;
    std::array<std::uint8_t, 16> guid{};
    std::vector<MemberDef> members;
    bool open = false;                // `[ ... ]`
    std::vector<std::string> restrict;  // `[ Name, ... ]`
};

// 一个数据对象/成员值的通用树节点。数据量很小（本资产 7 KB），先建树再解释，
// 好处是"模板驱动读取"和"业务映射"是两段独立代码，各错各的、都能点名。
struct Value {
    enum class Kind { Scalar, Text, Array, Object };

    Kind kind = Kind::Scalar;
    bool is_float = false;  // Scalar：整型 or 浮点
    std::uint32_t i = 0;
    float f = 0.0f;
    std::string text;  // Text

    std::vector<Value> items;  // Array

    std::string type;  // Object：模板名；**空串 = 数据引用**（`{ Name }`）
    std::string name;  // Object：实例名 / 引用名
    std::vector<std::pair<std::string, Value>> members;  // Object：模板成员（按模板顺序）
    std::vector<Value> children;                         // Object：子数据对象 / 引用
};

// =====================================================================================
// 有界读取器 + 解析上下文
// =====================================================================================
class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }
    void seek(std::size_t pos) { pos_ = pos; }

    bool u16(std::uint16_t* out) {
        if (!has(2)) return false;
        *out = static_cast<std::uint16_t>(static_cast<std::uint16_t>(data_[pos_]) |
                                          (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }
    bool u32(std::uint32_t* out) {
        if (!has(4)) return false;
        *out = static_cast<std::uint32_t>(data_[pos_]) |
               (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
               (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16) |
               (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }
    bool f32(float* out) {
        std::uint32_t bits = 0;
        if (!u32(&bits)) return false;
        std::memcpy(out, &bits, sizeof(bits));
        return true;
    }
    bool bytes(std::size_t n, const std::uint8_t** out) {
        if (!has(n)) return false;
        *out = data_ + pos_;
        pos_ += n;
        return true;
    }
    bool skip(std::size_t n) {
        if (!has(n)) return false;
        pos_ += n;
        return true;
    }

private:
    bool has(std::size_t n) const { return pos_ <= size_ && n <= size_ - pos_; }

    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
};

struct Ctx {
    explicit Ctx(const std::uint8_t* data, std::size_t size) : r(data, size) {}

    Reader r;
    std::string why;
    bool failed = false;
    std::map<std::string, TemplateDef> templates;
    // 数值表的"还剩几个值"（`06`/`07` 表可以跨成员；同 Assimp 的 mBinaryNumCount）。
    std::uint32_t num_left = 0;
    bool num_is_float = false;

    bool fail(std::string text) {
        if (!failed) {
            failed = true;
            why = std::move(text);
        }
        return false;
    }

    bool failf(const char* fmt, ...) {
        if (failed) return false;
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        return fail(std::string(buf));
    }
};

bool nextToken(Ctx& c, std::uint16_t* tok) {
    if (c.failed) return false;
    if (!c.r.u16(tok)) {
        return c.failf("token 流在偏移 %zu 处截断（剩 %zu 字节）", c.r.pos(), c.r.remaining());
    }
    return true;
}

// 只看下一个 token，不前进；末尾不足 2 字节 ⇒ false（不置 failed，由调用方决定怎么报）。
bool peekToken(Ctx& c, std::uint16_t* tok) {
    const std::size_t save = c.r.pos();
    const bool ok = c.r.u16(tok);
    c.r.seek(save);
    return ok;
}

bool expectToken(Ctx& c, std::uint16_t want, const char* what) {
    std::uint16_t tok = 0;
    if (!nextToken(c, &tok)) return false;
    if (tok != want) return c.failf("%s：偏移 %zu 处期待 token 0x%04X，读到 0x%04X", what, c.r.pos() - 2, want, tok);
    return true;
}

// 名字 / 字符串 token 的**载荷**（token 已被消费）：u32 长度 + 恰好长度个字节。
bool readTextPayload(Ctx& c, std::string* out) {
    if (c.failed) return false;
    std::uint32_t len = 0;
    if (!c.r.u32(&len)) return c.failf("文本长度在偏移 %zu 处截断", c.r.pos());
    if (len > kMaxStringLen) return c.failf("文本长度 %u 超过上限 %u", len, kMaxStringLen);
    const std::uint8_t* p = nullptr;
    if (!c.r.bytes(len, &p)) return c.failf("文本（%u 字节）越过流尾（偏移 %zu）", len, c.r.pos());
    out->assign(reinterpret_cast<const char*>(p), len);
    return true;
}

bool takeName(Ctx& c, std::string* out) {
    if (c.failed) return false;
    std::uint16_t tok = 0;
    if (!nextToken(c, &tok)) return false;
    if (tok != kTokName) return c.failf("偏移 %zu 处期待名字 token 0x01，读到 0x%04X", c.r.pos() - 2, tok);
    return readTextPayload(c, out);
}

// =====================================================================================
// 模板定义
// =====================================================================================
bool isAllowedTemplateName(const std::string& name) {
    // 数据对象白名单（design §2/§4）+ 成员类型辅助模板（没有它们，Mesh/Material 的成员读不出来）。
    static const char* const kAllowed[] = {
        "Frame", "FrameTransformMatrix", "Mesh", "MeshNormals", "MeshTextureCoords",
        "MeshMaterialList", "Material", "TextureFilename",
        "Matrix4x4", "Vector", "MeshFace", "Coords2d", "ColorRGBA", "ColorRGB",
    };
    for (const char* allowed : kAllowed) {
        if (name == allowed) return true;
    }
    return false;
}

bool isSupportedPrimitive(std::uint16_t type, std::string* why_type) {
    switch (type) {
        case kTokWord:
        case kTokDword:
        case kTokChar:
        case kTokUchar:
        case kTokSword:
        case kTokSdword:
            *why_type = "整型";
            return true;
        case kTokFloat:
            *why_type = "FLOAT";
            return true;
        case kTokStringType:
            *why_type = "string";
            return true;
        case kTokDouble:
            *why_type = "DOUBLE（头里声明的浮点宽度是 32）";
            return false;
        case kTokVoid:
            *why_type = "void";
            return false;
        case kTokUnicode:
            *why_type = "unicode";
            return false;
        case kTokCstring:
            *why_type = "cstring";
            return false;
        default:
            *why_type = "未知";
            return false;
    }
}

// 已消费 `[`：读 `[ ... ]`（开放）或 `[ Name <GUID>, ... ]`（受限）。
bool parseTemplateRestriction(Ctx& c, TemplateDef* t) {
    bool all_dots = true;
    bool any = false;
    std::vector<std::string> names;
    for (;;) {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok == kTokCBracket) break;
        any = true;
        if (tok == kTokDot) {
            continue;  // `[ ... ]` 的 ". . ."
        }
        if (tok == kTokName) {
            all_dots = false;
            std::string n;
            if (!readTextPayload(c, &n)) return false;
            names.push_back(std::move(n));
            continue;
        }
        if (tok == kTokGuid) {
            if (!c.r.skip(16)) return c.failf("模板 \"%s\" 的限制列表在 GUID 处截断", t->name.c_str());
            continue;
        }
        if (tok == kTokComma) continue;
        return c.failf("模板 \"%s\" 的限制列表里出现意外 token 0x%04X（偏移 %zu）", t->name.c_str(), tok,
                       c.r.pos() - 2);
    }
    if (any && all_dots) {
        t->open = true;
    } else {
        t->restrict = std::move(names);
    }
    return true;
}

bool parseTemplateMember(Ctx& c, TemplateDef* t, std::uint16_t first_tok) {
    MemberDef m;
    std::uint16_t tok = first_tok;
    if (tok == kTokArray) {
        m.array = true;
        if (!nextToken(c, &tok)) return false;
    }
    if (tok == kTokName) {
        // 模板引用类型的成员（如 `Matrix4x4 frameMatrix;`）。
        m.type = kTokName;
        if (!readTextPayload(c, &m.type_name)) return false;
    } else {
        m.type = tok;
        std::string type_text;
        if (!isSupportedPrimitive(tok, &type_text)) {
            return c.failf("模板 \"%s\" 的成员类型 0x%04X 不支持（%s）", t->name.c_str(), tok, type_text.c_str());
        }
    }
    if (!takeName(c, &m.name)) return false;
    for (;;) {
        std::uint16_t peek = 0;
        if (!peekToken(c, &peek)) break;
        if (peek != kTokOBracket) break;
        (void)nextToken(c, &peek);
        DimRef dim;
        std::uint16_t inner = 0;
        if (!nextToken(c, &inner)) return false;
        if (inner == kTokInteger) {
            dim.literal = true;
            if (!c.r.u32(&dim.value)) return c.failf("模板 \"%s\" 的成员 \"%s\" 的数组维度截断", t->name.c_str(), m.name.c_str());
        } else if (inner == kTokName) {
            dim.literal = false;
            if (!readTextPayload(c, &dim.ref)) return false;
        } else {
            return c.failf("模板 \"%s\" 的成员 \"%s\" 的数组维度用了意外 token 0x%04X", t->name.c_str(),
                           m.name.c_str(), inner);
        }
        std::uint16_t close = 0;
        if (!nextToken(c, &close) || close != kTokCBracket) {
            return c.failf("模板 \"%s\" 的成员 \"%s\" 的数组维度期待 ]", t->name.c_str(), m.name.c_str());
        }
        m.dims.push_back(std::move(dim));
    }
    if (!m.array && !m.dims.empty()) {
        return c.failf("模板 \"%s\" 的成员 \"%s\" 有数组维度但不是 array", t->name.c_str(), m.name.c_str());
    }
    std::uint16_t semi = 0;
    if (peekToken(c, &semi) && semi == kTokSemicolon) (void)nextToken(c, &semi);
    t->members.push_back(std::move(m));
    return true;
}

bool parseTemplateDefinition(Ctx& c) {
    TemplateDef t;
    if (!takeName(c, &t.name)) return false;
    if (t.name.empty() || t.name.size() > 64) {
        return c.failf("模板名长度非法（%zu 字节）", t.name.size());
    }
    if (!isAllowedTemplateName(t.name)) {
        return c.failf("模板 \"%s\" 不在支持列表（只支持 Frame/FrameTransformMatrix/Mesh/MeshNormals/"
                       "MeshTextureCoords/MeshMaterialList/Material/TextureFilename 及成员类型 "
                       "Matrix4x4/Vector/MeshFace/Coords2d/ColorRGBA/ColorRGB）",
                       t.name.c_str());
    }
    if (c.templates.find(t.name) != c.templates.end()) {
        return c.failf("模板 \"%s\" 重复定义", t.name.c_str());
    }
    if (!expectToken(c, kTokOBrace, "模板定义")) return false;
    if (!expectToken(c, kTokGuid, "模板定义")) return false;
    if (!c.r.skip(16)) return c.failf("模板 \"%s\" 的 GUID 越过流尾", t.name.c_str());
    for (;;) {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok == kTokCBrace) break;
        if (tok == kTokOBracket) {
            if (!parseTemplateRestriction(c, &t)) return false;
            continue;
        }
        if (!parseTemplateMember(c, &t, tok)) return false;
    }
    c.templates.emplace(t.name, std::move(t));
    return true;
}

// =====================================================================================
// 数据对象（模板驱动）
// =====================================================================================
const Value* findMember(const Value& obj, const char* name) {
    for (const auto& kv : obj.members) {
        if (kv.first == name) return &kv.second;
    }
    return nullptr;
}

bool readIntValue(Ctx& c, std::uint32_t* out) {
    if (c.failed) return false;
    if (c.num_left == 0) {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok == kTokIntegerList) {
            std::uint32_t n = 0;
            if (!c.r.u32(&n)) return c.failf("整数表长度在偏移 %zu 处截断", c.r.pos());
            if (n > kMaxArrayItems) return c.failf("整数表 %u 项超过上限 %u", n, kMaxArrayItems);
            c.num_left = n;
            c.num_is_float = false;
        } else if (tok == kTokInteger) {
            c.num_left = 1;
            c.num_is_float = false;
        } else {
            return c.failf("偏移 %zu 处期待整数 token（0x03/0x06），读到 0x%04X", c.r.pos() - 2, tok);
        }
    } else if (c.num_is_float) {
        return c.failf("整型成员却读到了浮点数值表（模板与数据不符）");
    }
    --c.num_left;
    if (!c.r.u32(out)) return c.failf("整数值越过流尾（偏移 %zu）", c.r.pos());
    return true;
}

bool readFloatValue(Ctx& c, float* out) {
    if (c.failed) return false;
    if (c.num_left == 0) {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok == kTokFloatList) {
            std::uint32_t n = 0;
            if (!c.r.u32(&n)) return c.failf("浮点表长度在偏移 %zu 处截断", c.r.pos());
            if (n > kMaxArrayItems) return c.failf("浮点表 %u 项超过上限 %u", n, kMaxArrayItems);
            c.num_left = n;
            c.num_is_float = true;
        } else if (tok == kTokFloat) {
            c.num_left = 1;
            c.num_is_float = true;
        } else {
            return c.failf("偏移 %zu 处期待浮点 token（0x2A/0x07），读到 0x%04X", c.r.pos() - 2, tok);
        }
    } else if (!c.num_is_float) {
        return c.failf("浮点成员却读到了整数值表（模板与数据不符）");
    }
    --c.num_left;
    if (!c.r.f32(out)) return c.failf("浮点值越过流尾（偏移 %zu）", c.r.pos());
    return true;
}

bool readStringValue(Ctx& c, std::string* out) {
    if (!expectToken(c, kTokString, "字符串值")) return false;
    if (!readTextPayload(c, out)) return false;
    // 实测：字符串值后面跟一个分号（其余成员没有）。
    std::uint16_t tok = 0;
    if (peekToken(c, &tok) && tok == kTokSemicolon) (void)nextToken(c, &tok);
    return true;
}

bool parseDataObject(Ctx& c, const std::string& type, bool with_braces, Value* out);

bool readMemberValue(Ctx& c, const MemberDef& m, Value* v) {
    if (m.type == kTokName) {
        // 模板引用：数据里**内联成员**（没有 `{`/`}`；实测 FrameTransformMatrix 的 Matrix4x4）。
        return parseDataObject(c, m.type_name, /*with_braces=*/false, v);
    }
    switch (m.type) {
        case kTokFloat: {
            float f = 0.0f;
            if (!readFloatValue(c, &f)) return false;
            v->kind = Value::Kind::Scalar;
            v->is_float = true;
            v->f = f;
            return true;
        }
        case kTokStringType: {
            std::string s;
            if (!readStringValue(c, &s)) return false;
            v->kind = Value::Kind::Text;
            v->text = std::move(s);
            return true;
        }
        default: {
            std::uint32_t i = 0;
            if (!readIntValue(c, &i)) return false;
            v->kind = Value::Kind::Scalar;
            v->is_float = false;
            v->i = i;
            return true;
        }
    }
}

bool resolveDim(Ctx& c, const Value& obj, const MemberDef& m, const DimRef& dim, std::uint32_t* out) {
    if (dim.literal) {
        *out = dim.value;
        return true;
    }
    const Value* ref = findMember(obj, dim.ref.c_str());
    if (ref == nullptr) {
        return c.failf("成员 \"%s\" 的数组维度引用了未知成员 \"%s\"", m.name.c_str(), dim.ref.c_str());
    }
    if (ref->kind != Value::Kind::Scalar || ref->is_float) {
        return c.failf("成员 \"%s\" 的数组维度引用 \"%s\" 不是整型值", m.name.c_str(), dim.ref.c_str());
    }
    *out = ref->i;
    return true;
}

bool parseDataObject(Ctx& c, const std::string& type, bool with_braces, Value* out) {
    if (c.failed) return false;
    const auto it = c.templates.find(type);
    if (it == c.templates.end()) {
        return c.failf("数据对象用了未定义的模板 \"%s\"（偏移 %zu）", type.c_str(), c.r.pos());
    }
    const TemplateDef& tpl = it->second;
    *out = Value{};
    out->kind = Value::Kind::Object;
    out->type = type;

    if (with_braces) {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok == kTokName) {
            if (!readTextPayload(c, &out->name)) return false;
            if (!nextToken(c, &tok)) return false;
        }
        if (tok != kTokOBrace) {
            return c.failf("数据对象 \"%s\" 期待 {，读到 token 0x%04X（偏移 %zu）", type.c_str(), tok, c.r.pos() - 2);
        }
        if (!peekToken(c, &tok)) return c.failf("数据对象 \"%s\" 在 { 之后截断", type.c_str());
        if (tok == kTokGuid) {
            (void)nextToken(c, &tok);
            if (!c.r.skip(16)) return c.failf("数据对象 \"%s\" 的 GUID 越过流尾", type.c_str());
        }
    }

    for (const MemberDef& m : tpl.members) {
        Value v;
        if (m.array) {
            v.kind = Value::Kind::Array;
            std::uint32_t count = 1;
            for (const DimRef& dim : m.dims) {
                std::uint32_t n = 0;
                if (!resolveDim(c, *out, m, dim, &n)) return false;
                if (n != 0 && count > kMaxArrayItems / n) {
                    return c.failf("成员 \"%s\" 的数组元素数超过上限 %u", m.name.c_str(), kMaxArrayItems);
                }
                count *= n;
            }
            v.items.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                Value item;
                if (!readMemberValue(c, m, &item)) return false;
                v.items.push_back(std::move(item));
            }
        } else {
            if (!readMemberValue(c, m, &v)) return false;
        }
        out->members.emplace_back(m.name, std::move(v));
    }

    if (!with_braces) return true;

    if (tpl.open || !tpl.restrict.empty()) {
        for (;;) {
            std::uint16_t tok = 0;
            if (!nextToken(c, &tok)) return false;
            if (tok == kTokCBrace) break;
            if (tok == kTokName) {
                std::string child_type;
                if (!readTextPayload(c, &child_type)) return false;
                Value child;
                if (!parseDataObject(c, child_type, /*with_braces=*/true, &child)) return false;
                out->children.push_back(std::move(child));
                continue;
            }
            if (tok == kTokOBrace) {
                // 数据引用 `{ Name }`（type 留空 = 引用标记；解释阶段一律拒绝）。
                Value ref;
                ref.kind = Value::Kind::Object;
                std::uint16_t inner = 0;
                if (!nextToken(c, &inner)) return false;
                if (inner == kTokName) {
                    if (!readTextPayload(c, &ref.name)) return false;
                    std::uint16_t close = 0;
                    if (!nextToken(c, &close) || close != kTokCBrace) {
                        return c.failf("数据对象 \"%s\" 的数据引用期待 }（偏移 %zu）", type.c_str(), c.r.pos());
                    }
                } else if (inner != kTokCBrace) {
                    return c.failf("数据对象 \"%s\" 的数据引用里出现意外 token 0x%04X", type.c_str(), inner);
                }
                out->children.push_back(std::move(ref));
                continue;
            }
            return c.failf("数据对象 \"%s\" 的子对象位置出现意外 token 0x%04X（偏移 %zu）", type.c_str(), tok,
                           c.r.pos() - 2);
        }
    } else {
        std::uint16_t tok = 0;
        if (!nextToken(c, &tok)) return false;
        if (tok != kTokCBrace) {
            return c.failf("数据对象 \"%s\" 期待 }，读到 token 0x%04X（偏移 %zu）—— 成员表与模板不符或流损坏",
                           type.c_str(), tok, c.r.pos() - 2);
        }
    }
    return true;
}

// =====================================================================================
// 解释：通用树 → Document
// =====================================================================================
bool asU32(Ctx& c, const Value& v, const char* what, std::uint32_t* out) {
    if (v.kind != Value::Kind::Scalar || v.is_float) {
        return c.failf("%s 不是整型值", what);
    }
    *out = v.i;
    return true;
}

bool asFloat(Ctx& c, const Value& v, const char* what, float* out) {
    if (v.kind != Value::Kind::Scalar || !v.is_float) {
        return c.failf("%s 不是浮点值", what);
    }
    *out = v.f;
    return true;
}

bool readVector3(Ctx& c, const Value& v, const char* what, std::array<float, 3>* out) {
    if (v.kind != Value::Kind::Object || v.type != "Vector") {
        return c.failf("%s 不是 Vector 对象", what);
    }
    const Value* x = findMember(v, "x");
    const Value* y = findMember(v, "y");
    const Value* z = findMember(v, "z");
    if (x == nullptr || y == nullptr || z == nullptr) {
        return c.failf("%s 缺 Vector 的 x/y/z 成员", what);
    }
    return asFloat(c, *x, what, &(*out)[0]) && asFloat(c, *y, what, &(*out)[1]) &&
           asFloat(c, *z, what, &(*out)[2]);
}

bool readCoords2d(Ctx& c, const Value& v, const char* what, std::array<float, 2>* out) {
    if (v.kind != Value::Kind::Object || v.type != "Coords2d") {
        return c.failf("%s 不是 Coords2d 对象", what);
    }
    const Value* u = findMember(v, "u");
    const Value* w = findMember(v, "v");
    if (u == nullptr || w == nullptr) {
        return c.failf("%s 缺 Coords2d 的 u/v 成员", what);
    }
    return asFloat(c, *u, what, &(*out)[0]) && asFloat(c, *w, what, &(*out)[1]);
}

bool readColor(Ctx& c, const Value& v, const char* type, const char* what, float* rgb, float* alpha) {
    if (v.kind != Value::Kind::Object || v.type != type) {
        return c.failf("%s 不是 %s 对象", what, type);
    }
    const Value* r = findMember(v, "red");
    const Value* g = findMember(v, "green");
    const Value* b = findMember(v, "blue");
    if (r == nullptr || g == nullptr || b == nullptr) {
        return c.failf("%s 缺 %s 的 red/green/blue 成员", what, type);
    }
    if (!asFloat(c, *r, what, &rgb[0]) || !asFloat(c, *g, what, &rgb[1]) || !asFloat(c, *b, what, &rgb[2])) {
        return false;
    }
    if (alpha != nullptr) {
        const Value* a = findMember(v, "alpha");
        if (a == nullptr) return c.failf("%s 缺 %s 的 alpha 成员", what, type);
        if (!asFloat(c, *a, what, alpha)) return false;
    }
    return true;
}

// 三角形面：`MeshFace { nFaceVertexIndices; faceVertexIndices[n]; }`，本线只接受 n == 3。
bool readTriangleIndices(Ctx& c, const Value& face, std::uint32_t face_index, const char* owner,
                         std::uint32_t upper_bound, std::array<std::uint32_t, 3>* out) {
    if (face.kind != Value::Kind::Object || face.type != "MeshFace") {
        return c.failf("%s 的第 %u 个面不是 MeshFace 对象", owner, face_index);
    }
    const Value* n = findMember(face, "nFaceVertexIndices");
    const Value* idx = findMember(face, "faceVertexIndices");
    if (n == nullptr || idx == nullptr) {
        return c.failf("%s 的第 %u 个面缺 nFaceVertexIndices/faceVertexIndices", owner, face_index);
    }
    std::uint32_t count = 0;
    if (!asU32(c, *n, "nFaceVertexIndices", &count)) return false;
    if (idx->kind != Value::Kind::Array || idx->items.size() != count) {
        return c.failf("%s 的第 %u 个面的 faceVertexIndices 元素数与 nFaceVertexIndices 不符", owner, face_index);
    }
    if (count != 3) {
        return c.failf("%s 的第 %u 个面有 %u 个顶点（本线只支持三角形，⛔ 不做三角化）", owner, face_index, count);
    }
    for (std::size_t k = 0; k < 3; ++k) {
        std::uint32_t v = 0;
        if (!asU32(c, idx->items[k], "faceVertexIndices", &v)) return false;
        if (v >= upper_bound) {
            return c.failf("%s 的第 %u 个面的索引 %u 越界（上界 %u）", owner, face_index, v, upper_bound);
        }
        (*out)[k] = v;
    }
    return true;
}

bool materialFromObject(Ctx& c, const Value& obj, Material* out) {
    const Value* face = findMember(obj, "faceColor");
    const Value* power = findMember(obj, "power");
    const Value* specular = findMember(obj, "specularColor");
    const Value* emissive = findMember(obj, "emissiveColor");
    if (face == nullptr || power == nullptr || specular == nullptr || emissive == nullptr) {
        return c.failf("Material 对象缺 faceColor/power/specularColor/emissiveColor 成员");
    }
    float rgba[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (!readColor(c, *face, "ColorRGBA", "Material.faceColor", rgba, &rgba[3])) return false;
    for (int i = 0; i < 4; ++i) {
        out->diffuse[i] = rgba[i];
        // `.x` 的 Material 没有 ambient 分量 ⇒ 取漫反射（口径见文件头与报告）。
        out->ambient[i] = rgba[i];
    }
    if (!asFloat(c, *power, "Material.power", &out->power)) return false;
    float rgb[3] = {0.0f, 0.0f, 0.0f};
    if (!readColor(c, *specular, "ColorRGB", "Material.specularColor", rgb, nullptr)) return false;
    for (int i = 0; i < 3; ++i) out->specular[i] = rgb[i];
    out->specular[3] = 1.0f;
    if (!readColor(c, *emissive, "ColorRGB", "Material.emissiveColor", rgb, nullptr)) return false;
    for (int i = 0; i < 3; ++i) out->emissive[i] = rgb[i];
    out->emissive[3] = 1.0f;
    for (const Value& child : obj.children) {
        if (child.type.empty()) {
            return c.failf("Material 下出现数据引用 { %s }（本线不支持引用）", child.name.c_str());
        }
        if (child.type == "TextureFilename") {
            const Value* filename = findMember(child, "filename");
            if (filename == nullptr || filename->kind != Value::Kind::Text) {
                return c.failf("TextureFilename 缺 filename 字符串");
            }
            if (out->texture.empty()) out->texture = filename->text;
            continue;
        }
        return c.failf("Material 下的数据对象 \"%s\" 不在支持列表", child.type.c_str());
    }
    return true;
}

bool meshFromObject(Ctx& c, const Value& obj, Mesh* out);

bool buildFrame(Ctx& c, const Value& obj, Frame* out) {
    if (obj.type != "Frame") return c.failf("内部错误：buildFrame 收到 \"%s\"", obj.type.c_str());
    out->name = obj.name;
    for (const Value& child : obj.children) {
        if (child.type.empty()) {
            return c.failf("Frame 下出现数据引用 { %s }（本线不支持引用；请把对象内联）", child.name.c_str());
        }
        if (child.type == "FrameTransformMatrix") {
            const Value* matrix_obj = findMember(child, "frameMatrix");
            if (matrix_obj == nullptr || matrix_obj->kind != Value::Kind::Object ||
                matrix_obj->type != "Matrix4x4") {
                return c.failf("FrameTransformMatrix 缺 Matrix4x4 成员 frameMatrix");
            }
            const Value* matrix = findMember(*matrix_obj, "matrix");
            if (matrix == nullptr || matrix->kind != Value::Kind::Array || matrix->items.size() != 16) {
                return c.failf("FrameTransformMatrix.frameMatrix.matrix 不是 16 个 float");
            }
            for (std::size_t i = 0; i < 16; ++i) {
                if (!asFloat(c, matrix->items[i], "FrameTransformMatrix.frameMatrix.matrix", &out->transform[i])) {
                    return false;
                }
            }
            continue;
        }
        if (child.type == "Mesh") {
            Mesh mesh;
            if (!meshFromObject(c, child, &mesh)) return false;
            out->meshes.push_back(std::move(mesh));
            continue;
        }
        if (child.type == "Frame") {
            Frame frame;
            if (!buildFrame(c, child, &frame)) return false;
            out->children.push_back(std::move(frame));
            continue;
        }
        return c.failf("Frame 下的数据对象 \"%s\" 不在支持列表（Skin / Animation* / PatchMesh / PMesh / "
                       "未知模板一律拒绝）",
                       child.type.c_str());
    }
    return true;
}

bool meshFromObject(Ctx& c, const Value& obj, Mesh* out) {
    const Value* n_vertices = findMember(obj, "nVertices");
    const Value* vertices = findMember(obj, "vertices");
    const Value* n_faces = findMember(obj, "nFaces");
    const Value* faces = findMember(obj, "faces");
    if (n_vertices == nullptr || vertices == nullptr || n_faces == nullptr || faces == nullptr) {
        return c.failf("Mesh 对象缺 nVertices/vertices/nFaces/faces（模板不是标准 Mesh）");
    }
    std::uint32_t src_vertices = 0;
    std::uint32_t face_count = 0;
    if (!asU32(c, *n_vertices, "Mesh.nVertices", &src_vertices)) return false;
    if (!asU32(c, *n_faces, "Mesh.nFaces", &face_count)) return false;
    if (src_vertices > kMaxMeshVertices) {
        return c.failf("Mesh.nVertices=%u 超过上限 %u", src_vertices, kMaxMeshVertices);
    }
    if (face_count > kMaxMeshFaces) {
        return c.failf("Mesh.nFaces=%u 超过上限 %u", face_count, kMaxMeshFaces);
    }
    if (vertices->kind != Value::Kind::Array || vertices->items.size() != src_vertices) {
        return c.failf("Mesh.vertices 的元素数与 nVertices=%u 不符", src_vertices);
    }
    if (faces->kind != Value::Kind::Array || faces->items.size() != face_count) {
        return c.failf("Mesh.faces 的元素数与 nFaces=%u 不符", face_count);
    }

    std::vector<std::array<float, 3>> positions(src_vertices);
    for (std::uint32_t i = 0; i < src_vertices; ++i) {
        if (!readVector3(c, vertices->items[i], "Mesh.vertices[]", &positions[i])) return false;
    }
    std::vector<std::array<std::uint32_t, 3>> face_indices(face_count);
    for (std::uint32_t f = 0; f < face_count; ++f) {
        if (!readTriangleIndices(c, faces->items[f], f, "Mesh.faces", src_vertices, &face_indices[f])) {
            return false;
        }
    }

    // ---- 可选子对象：MeshNormals / MeshTextureCoords / MeshMaterialList ----
    const Value* normals_obj = nullptr;
    std::vector<const Value*> uv_objs;
    const Value* material_list = nullptr;
    for (const Value& child : obj.children) {
        if (child.type.empty()) {
            return c.failf("Mesh 下出现数据引用 { %s }（本线不支持引用）", child.name.c_str());
        }
        if (child.type == "MeshNormals") {
            if (normals_obj != nullptr) return c.failf("Mesh 下有多份 MeshNormals");
            normals_obj = &child;
            continue;
        }
        if (child.type == "MeshTextureCoords") {
            uv_objs.push_back(&child);
            continue;
        }
        if (child.type == "MeshMaterialList") {
            if (material_list != nullptr) return c.failf("Mesh 下有多份 MeshMaterialList");
            material_list = &child;
            continue;
        }
        return c.failf("Mesh 下的数据对象 \"%s\" 不在支持列表（SkinWeights / XSkinMeshHeader / "
                       "MeshVertexColors / FVFData / VertexDuplicationIndices / 未知模板一律拒绝）",
                       child.type.c_str());
    }

    // 法线：`normals[nNormals]` + 逐面 `faceNormals[nFaceNormals]`（两套索引 ⇒ 下面拆点）。
    std::vector<std::array<float, 3>> normals;
    std::vector<std::array<std::uint32_t, 3>> normal_face_indices;
    if (normals_obj != nullptr) {
        const Value* n_normals = findMember(*normals_obj, "nNormals");
        const Value* normals_arr = findMember(*normals_obj, "normals");
        const Value* n_face_normals = findMember(*normals_obj, "nFaceNormals");
        const Value* face_normals = findMember(*normals_obj, "faceNormals");
        if (n_normals == nullptr || normals_arr == nullptr || n_face_normals == nullptr ||
            face_normals == nullptr) {
            return c.failf("MeshNormals 缺 nNormals/normals/nFaceNormals/faceNormals");
        }
        std::uint32_t normal_count = 0;
        std::uint32_t normal_face_count = 0;
        if (!asU32(c, *n_normals, "MeshNormals.nNormals", &normal_count)) return false;
        if (!asU32(c, *n_face_normals, "MeshNormals.nFaceNormals", &normal_face_count)) return false;
        if (normal_count > kMaxMeshVertices) {
            return c.failf("MeshNormals.nNormals=%u 超过上限 %u", normal_count, kMaxMeshVertices);
        }
        if (normal_face_count != face_count) {
            return c.failf("MeshNormals.nFaceNormals=%u 与 Mesh.nFaces=%u 不符", normal_face_count, face_count);
        }
        if (normals_arr->kind != Value::Kind::Array || normals_arr->items.size() != normal_count) {
            return c.failf("MeshNormals.normals 的元素数与 nNormals=%u 不符", normal_count);
        }
        if (face_normals->kind != Value::Kind::Array || face_normals->items.size() != normal_face_count) {
            return c.failf("MeshNormals.faceNormals 的元素数与 nFaceNormals=%u 不符", normal_face_count);
        }
        normals.resize(normal_count);
        for (std::uint32_t i = 0; i < normal_count; ++i) {
            if (!readVector3(c, normals_arr->items[i], "MeshNormals.normals[]", &normals[i])) return false;
        }
        normal_face_indices.resize(normal_face_count);
        for (std::uint32_t f = 0; f < normal_face_count; ++f) {
            if (!readTriangleIndices(c, face_normals->items[f], f, "MeshNormals.faceNormals", normal_count,
                                     &normal_face_indices[f])) {
                return false;
            }
        }
    }

    // 纹理坐标：逐顶点（`nTextureCoords` 必须等于顶点数），每个 MeshTextureCoords = 一套。
    std::vector<std::vector<std::array<float, 2>>> texcoords;
    texcoords.reserve(uv_objs.size());
    for (const Value* uv : uv_objs) {
        const Value* n_coords = findMember(*uv, "nTextureCoords");
        const Value* coords = findMember(*uv, "textureCoords");
        if (n_coords == nullptr || coords == nullptr) {
            return c.failf("MeshTextureCoords 缺 nTextureCoords/textureCoords");
        }
        std::uint32_t coord_count = 0;
        if (!asU32(c, *n_coords, "MeshTextureCoords.nTextureCoords", &coord_count)) return false;
        if (coord_count != src_vertices) {
            return c.failf("MeshTextureCoords.nTextureCoords=%u 与 Mesh.nVertices=%u 不符", coord_count,
                           src_vertices);
        }
        if (coords->kind != Value::Kind::Array || coords->items.size() != coord_count) {
            return c.failf("MeshTextureCoords.textureCoords 的元素数与 nTextureCoords=%u 不符", coord_count);
        }
        std::vector<std::array<float, 2>> set(coord_count);
        for (std::uint32_t i = 0; i < coord_count; ++i) {
            if (!readCoords2d(c, coords->items[i], "MeshTextureCoords.textureCoords[]", &set[i])) return false;
        }
        texcoords.push_back(std::move(set));
    }

    // ---- 顶点声明（规范 FVF：POSITION (+NORMAL) (+TEXCOORD0..n)）----
    const bool has_normals = normals_obj != nullptr;
    std::uint32_t stride = 12u;
    std::vector<Element> elements;
    Element position;
    position.offset = 0;
    position.type = kDeclFloat3;
    position.usage = kDeclUsagePosition;
    position.usage_index = 0;
    elements.push_back(position);
    if (has_normals) {
        Element normal;
        normal.offset = stride;
        normal.type = kDeclFloat3;
        normal.usage = kDeclUsageNormal;
        normal.usage_index = 0;
        elements.push_back(normal);
        stride += 12u;
    }
    for (std::size_t k = 0; k < texcoords.size(); ++k) {
        Element tex;
        tex.offset = stride + static_cast<std::uint32_t>(k) * 8u;
        tex.type = kDeclFloat2;
        tex.usage = kDeclUsageTexCoord;
        tex.usage_index = static_cast<std::uint32_t>(k);
        elements.push_back(tex);
    }
    stride += static_cast<std::uint32_t>(texcoords.size()) * 8u;

    std::uint32_t fvf = 0;
    if (texcoords.size() <= kMaxUvSets) {
        fvf = kFvfXyz | (has_normals ? kFvfNormal : 0u) |
              (static_cast<std::uint32_t>(texcoords.size()) << kFvfTexCountShift);
    }
    // fvf == 0（纹理坐标套数 > 8）时 `elements` 仍然填满 ⇒ 由 C2 响亮拒绝。

    // ---- 拆点：`.x` 的位置索引与法线索引是两套 ⇒ 顶点键 = (位置索引, 法线索引) ----
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> seen;
    std::vector<std::uint8_t> vertex_bytes;
    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(face_count) * 3u);
    for (std::uint32_t f = 0; f < face_count; ++f) {
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t pos = face_indices[f][k];
            const std::uint32_t nrm = has_normals ? normal_face_indices[f][k] : 0u;
            const std::pair<std::uint32_t, std::uint32_t> key(pos, nrm);
            auto found = seen.find(key);
            std::uint32_t index = 0;
            if (found != seen.end()) {
                index = found->second;
            } else {
                index = static_cast<std::uint32_t>(seen.size());
                seen.emplace(key, index);
                const std::size_t base = vertex_bytes.size();
                vertex_bytes.resize(base + stride);
                std::memcpy(&vertex_bytes[base], positions[pos].data(), 12u);
                if (has_normals) {
                    std::memcpy(&vertex_bytes[base + 12u], normals[nrm].data(), 12u);
                }
                std::uint32_t tex_offset = 12u + (has_normals ? 12u : 0u);
                for (const auto& set : texcoords) {
                    std::memcpy(&vertex_bytes[base + tex_offset], set[pos].data(), 8u);
                    tex_offset += 8u;
                }
            }
            indices.push_back(index);
        }
    }

    // ---- 材质表（可选）：面 → 材质索引 ----
    std::vector<std::uint32_t> face_attrib(face_count, 0u);
    std::vector<Material> materials;
    if (material_list != nullptr) {
        const Value* n_materials = findMember(*material_list, "nMaterials");
        const Value* n_indexes = findMember(*material_list, "nFaceIndexes");
        const Value* indexes = findMember(*material_list, "faceIndexes");
        if (n_materials == nullptr || n_indexes == nullptr || indexes == nullptr) {
            return c.failf("MeshMaterialList 缺 nMaterials/nFaceIndexes/faceIndexes");
        }
        std::uint32_t material_count = 0;
        std::uint32_t index_count = 0;
        if (!asU32(c, *n_materials, "MeshMaterialList.nMaterials", &material_count)) return false;
        if (!asU32(c, *n_indexes, "MeshMaterialList.nFaceIndexes", &index_count)) return false;
        for (const Value& child : material_list->children) {
            if (child.type.empty()) {
                return c.failf("MeshMaterialList 下出现数据引用 { %s }（本线不支持引用）", child.name.c_str());
            }
            if (child.type != "Material") {
                return c.failf("MeshMaterialList 下的数据对象 \"%s\" 不在支持列表", child.type.c_str());
            }
            Material material;
            if (!materialFromObject(c, child, &material)) return false;
            materials.push_back(std::move(material));
        }
        if (materials.size() != material_count) {
            return c.failf("MeshMaterialList 的 Material 对象有 %zu 个，与 nMaterials=%u 不符", materials.size(),
                           material_count);
        }
        if (indexes->kind != Value::Kind::Array || indexes->items.size() != index_count) {
            return c.failf("MeshMaterialList.faceIndexes 的元素数与 nFaceIndexes=%u 不符", index_count);
        }
        if (index_count == face_count) {
            for (std::uint32_t f = 0; f < face_count; ++f) {
                std::uint32_t m = 0;
                if (!asU32(c, indexes->items[f], "MeshMaterialList.faceIndexes", &m)) return false;
                if (m >= materials.size()) {
                    return c.failf("MeshMaterialList.faceIndexes[%u]=%u 越界（材质 %zu 个）", f, m, materials.size());
                }
                face_attrib[f] = m;
            }
        } else if (index_count == 1) {
            // 有些导出器只写一个索引（表示整张 mesh 都用它）—— 复刻到所有面（同 Assimp 的做法）。
            std::uint32_t m = 0;
            if (!asU32(c, indexes->items[0], "MeshMaterialList.faceIndexes", &m)) return false;
            if (m >= materials.size()) {
                return c.failf("MeshMaterialList.faceIndexes[0]=%u 越界（材质 %zu 个）", m, materials.size());
            }
            for (std::uint32_t f = 0; f < face_count; ++f) face_attrib[f] = m;
        } else if (index_count != 0) {
            return c.failf("MeshMaterialList.nFaceIndexes=%u 既不是面数 %u 也不是 1", index_count, face_count);
        }
    }

    out->num_vertices = static_cast<std::uint32_t>(seen.size());
    out->num_faces = face_count;
    out->stride = stride;
    out->fvf = fvf;
    out->elements = std::move(elements);
    out->vertex_bytes = std::move(vertex_bytes);
    out->indices = std::move(indices);
    out->face_attrib = std::move(face_attrib);
    out->materials = std::move(materials);
    return true;
}


// =====================================================================================
// 文本 .x（xof 0302txt / 0303txt，以及 tzip 解压后的文本）
//
// 文本数据对象同样是模板驱动的：数据里只有值（没有成员类型/名字），因此先按模板
// 定义解析出与二进制相同的「值树」，再复用同一套 buildFrame / meshFromObject。
// 文本的表层语法：空白、`;`、`,` 是分隔符；`//` / `#` 到行尾为注释；字符串用
// "..." 包裹；模板 GUID 用 <...>。数字既可以是整数也可以是浮点，按模板成员类型解释。
// =====================================================================================
struct TextToken {
    enum class Kind { End, Ident, Number, String, Uuid, Punct };
    Kind kind = Kind::End;
    std::string text;
    char punct = 0;
};

class TextLexer {
public:
    TextLexer(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    bool next(TextToken* out) {
        if (out == nullptr) return false;
        if (!pushback_.empty()) {
            *out = std::move(pushback_.back());
            pushback_.pop_back();
            return true;
        }
        out->text.clear();
        out->punct = 0;
        out->kind = TextToken::Kind::End;
        skip_space();
        if (pos_ >= size_) return true;
        const unsigned char c = data_[pos_];
        if (c == '"') {
            ++pos_;
            std::string value;
            while (pos_ < size_) {
                const unsigned char ch = data_[pos_++];
                if (ch == '"') {
                    out->kind = TextToken::Kind::String;
                    out->text = std::move(value);
                    return true;
                }
                if (ch == '\\' && pos_ < size_) {
                    const unsigned char esc = data_[pos_++];
                    switch (esc) {
                        case 'n': value.push_back('\n'); break;
                        case 't': value.push_back('\t'); break;
                        case 'r': value.push_back('\r'); break;
                        case '"': value.push_back('"'); break;
                        case '\\': value.push_back('\\'); break;
                        default: value.push_back(static_cast<char>(esc)); break;
                    }
                } else {
                    value.push_back(static_cast<char>(ch));
                }
            }
            error_ = "text string is not terminated";
            return false;
        }
        if (c == '<') {
            ++pos_;
            const std::size_t begin = pos_;
            while (pos_ < size_ && data_[pos_] != '>') ++pos_;
            if (pos_ >= size_) {
                error_ = "text GUID is not terminated";
                return false;
            }
            out->kind = TextToken::Kind::Uuid;
            out->text.assign(reinterpret_cast<const char*>(data_ + begin), pos_ - begin);
            ++pos_;
            return true;
        }
        if (c == '{' || c == '}' || c == '[' || c == ']' || c == '(' || c == ')' ||
            c == '.' || c == '=') {
            ++pos_;
            out->kind = TextToken::Kind::Punct;
            out->punct = static_cast<char>(c);
            out->text.assign(1, static_cast<char>(c));
            return true;
        }
        if (is_number_start()) {
            const std::size_t begin = pos_;
            while (pos_ < size_ && is_number_char(data_[pos_])) ++pos_;
            out->kind = TextToken::Kind::Number;
            out->text.assign(reinterpret_cast<const char*>(data_ + begin), pos_ - begin);
            return true;
        }
        if (std::isalpha(c) || c == '_') {
            const std::size_t begin = pos_;
            while (pos_ < size_ &&
                   (std::isalnum(data_[pos_]) || data_[pos_] == '_' || data_[pos_] == '-')) {
                ++pos_;
            }
            out->kind = TextToken::Kind::Ident;
            out->text.assign(reinterpret_cast<const char*>(data_ + begin), pos_ - begin);
            return true;
        }
        // Unknown byte: consume it as a punctuation token so callers report it.
        ++pos_;
        out->kind = TextToken::Kind::Punct;
        out->punct = static_cast<char>(c);
        out->text.assign(1, static_cast<char>(c));
        return true;
    }

    bool peek(TextToken* out) {
        if (out == nullptr) return false;
        if (pushback_.empty()) {
            TextToken token;
            if (!next(&token)) return false;
            pushback_.push_back(std::move(token));
        }
        *out = pushback_.back();
        return true;
    }

    void put_back(TextToken token) {
        pushback_.push_back(std::move(token));
    }

    const std::string& error() const { return error_; }
    std::size_t pos() const { return pos_; }

private:
    static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
    static bool is_number_char(unsigned char c) {
        return is_digit(c) || std::isalpha(c) || c == '+' || c == '-' || c == '.' || c == '_';
    }
    bool is_number_start() const {
        const unsigned char c = data_[pos_];
        if (is_digit(c)) return true;
        if ((c == '+' || c == '-') && pos_ + 1u < size_) {
            const unsigned char n = data_[pos_ + 1u];
            return is_digit(n) || (n == '.' && pos_ + 2u < size_ && is_digit(data_[pos_ + 2u]));
        }
        if (c == '.' && pos_ + 1u < size_ && is_digit(data_[pos_ + 1u])) return true;
        return false;
    }
    void skip_space() {
        for (;;) {
            const std::size_t before = pos_;
            while (pos_ < size_) {
                const unsigned char c = data_[pos_];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ';' ||
                    c == '\f' || c == '\v' || c == '\0') {
                    ++pos_;
                } else {
                    break;
                }
            }
            if (pos_ + 1u < size_ && data_[pos_] == '/' && data_[pos_ + 1u] == '/') {
                pos_ += 2u;
                while (pos_ < size_ && data_[pos_] != '\n') ++pos_;
                continue;
            }
            if (pos_ < size_ && data_[pos_] == '#') {
                while (pos_ < size_ && data_[pos_] != '\n') ++pos_;
                continue;
            }
            if (pos_ + 1u < size_ && data_[pos_] == '/' && data_[pos_ + 1u] == '*') {
                pos_ += 2u;
                while (pos_ + 1u < size_ && !(data_[pos_] == '*' && data_[pos_ + 1u] == '/')) ++pos_;
                if (pos_ + 1u < size_) pos_ += 2u;
                continue;
            }
            if (pos_ == before) break;
        }
    }

    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
    std::vector<TextToken> pushback_;
    std::string error_;
};

bool textToU32(const std::string& text, std::uint32_t* out) {
    if (text.empty() || out == nullptr) return false;
    char* end = nullptr;
    errno = 0;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 0);
    if (end == text.c_str()) return false;
    if (end != nullptr && (*end == 'f' || *end == 'F')) ++end;
    if (end == nullptr || *end != '\0') return false;
    *out = static_cast<std::uint32_t>(value);
    return true;
}

bool textToFloat(const std::string& text, float* out) {
    if (text.empty() || out == nullptr) return false;
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str()) return false;
    if (end != nullptr && (*end == 'f' || *end == 'F')) ++end;
    if (end == nullptr || *end != '\0') return false;
    *out = static_cast<float>(value);
    return true;
}

std::uint16_t textBuiltinType(const std::string& name) {
    if (name == "WORD" || name == "word") return kTokWord;
    if (name == "DWORD" || name == "dword") return kTokDword;
    if (name == "FLOAT" || name == "float") return kTokFloat;
    if (name == "DOUBLE" || name == "double") return kTokDouble;
    if (name == "CHAR" || name == "char") return kTokChar;
    if (name == "UCHAR" || name == "uchar") return kTokUchar;
    if (name == "SWORD" || name == "sword") return kTokSword;
    if (name == "SDWORD" || name == "sdword") return kTokSdword;
    if (name == "void" || name == "VOID") return kTokVoid;
    if (name == "string" || name == "STRING") return kTokStringType;
    if (name == "UNICODE") return kTokUnicode;
    if (name == "CSTRING") return kTokCstring;
    return 0;
}

bool textSkipRestriction(TextLexer& lex, Ctx& c, const char* what) {
    int depth = 1;
    for (;;) {
        TextToken t;
        if (!lex.next(&t)) return c.failf("%s：%s", what, lex.error().c_str());
        if (t.kind == TextToken::Kind::End) return c.failf("%s 未结束（缺 ]）", what);
        if (t.kind == TextToken::Kind::Punct && t.punct == '[') ++depth;
        if (t.kind == TextToken::Kind::Punct && t.punct == ']') {
            if (--depth == 0) return true;
        }
    }
}

bool textParseTemplateMember(TextLexer& lex, Ctx& c, TemplateDef* t, TextToken tok) {
    MemberDef m;
    if (tok.kind == TextToken::Kind::Ident && tok.text == "array") {
        m.array = true;
        if (!lex.next(&tok) || tok.kind != TextToken::Kind::Ident) {
            return c.failf("模板 \"%s\" 的 array 成员缺类型", t->name.c_str());
        }
    }
    if (tok.kind != TextToken::Kind::Ident) {
        return c.failf("模板 \"%s\" 的成员类型不是标识符（偏移 %zu）", t->name.c_str(), lex.pos());
    }
    const std::uint16_t builtin = textBuiltinType(tok.text);
    if (builtin != 0u) {
        std::string type_text;
        if (!isSupportedPrimitive(builtin, &type_text)) {
            return c.failf("模板 \"%s\" 的成员类型 %s 不支持（%s）", t->name.c_str(), tok.text.c_str(),
                           type_text.c_str());
        }
        m.type = builtin;
    } else {
        m.type = kTokName;
        m.type_name = tok.text;
    }
    TextToken name_tok;
    if (!lex.next(&name_tok) || name_tok.kind != TextToken::Kind::Ident) {
        return c.failf("模板 \"%s\" 的成员缺名字", t->name.c_str());
    }
    m.name = name_tok.text;
    for (;;) {
        TextToken peek;
        if (!lex.peek(&peek)) return c.failf("模板 \"%s\" 的成员维度：%s", t->name.c_str(), lex.error().c_str());
        if (!(peek.kind == TextToken::Kind::Punct && peek.punct == '[')) break;
        TextToken open;
        (void)lex.next(&open);
        TextToken inner;
        if (!lex.next(&inner)) return c.failf("模板 \"%s\" 的成员维度截断", t->name.c_str());
        if (inner.kind != TextToken::Kind::Number &&
            inner.kind != TextToken::Kind::Ident) {
            // `[...]` is the template restriction list, not another array
            // dimension.  Put both tokens back for the template loop.
            lex.put_back(std::move(inner));
            lex.put_back(std::move(open));
            break;
        }
        DimRef dim;
        if (inner.kind == TextToken::Kind::Number) {
            if (!textToU32(inner.text, &dim.value)) {
                return c.failf("模板 \"%s\" 的成员数组维度的整数非法：%s", t->name.c_str(), inner.text.c_str());
            }
            dim.literal = true;
        } else if (inner.kind == TextToken::Kind::Ident) {
            dim.literal = false;
            dim.ref = inner.text;
        } else {
            return c.failf("模板 \"%s\" 的成员数组维度用了意外 token kind=%d text=\"%s\"", t->name.c_str(),
                           static_cast<int>(inner.kind), inner.text.c_str());
        }
        TextToken close;
        if (!lex.next(&close) || close.kind != TextToken::Kind::Punct || close.punct != ']') {
            return c.failf("模板 \"%s\" 的成员数组维度期待 ]", t->name.c_str());
        }
        m.dims.push_back(std::move(dim));
    }
    if (!m.array && !m.dims.empty()) {
        return c.failf("模板 \"%s\" 的成员 \"%s\" 有数组维度但不是 array", t->name.c_str(), m.name.c_str());
    }
    t->members.push_back(std::move(m));
    return true;
}

bool textParseTemplate(TextLexer& lex, Ctx& c) {
    TemplateDef t;
    TextToken name;
    if (!lex.next(&name) || name.kind != TextToken::Kind::Ident) {
        return c.failf("template 关键字后缺模板名");
    }
    t.name = name.text;
    if (t.name.empty() || t.name.size() > 64) {
        return c.failf("模板名长度非法（%zu 字节）", t.name.size());
    }
    if (!isAllowedTemplateName(t.name)) {
        return c.failf("模板 \"%s\" 不在支持列表（只支持 Frame/FrameTransformMatrix/Mesh/MeshNormals/"
                       "MeshTextureCoords/MeshMaterialList/Material/TextureFilename 及成员类型 "
                       "Matrix4x4/Vector/MeshFace/Coords2d/ColorRGBA/ColorRGB）",
                       t.name.c_str());
    }
    if (c.templates.find(t.name) != c.templates.end()) {
        return c.failf("模板 \"%s\" 重复定义", t.name.c_str());
    }
    TextToken brace;
    if (!lex.next(&brace) || brace.kind != TextToken::Kind::Punct || brace.punct != '{') {
        return c.failf("模板 \"%s\" 定义期待 {", t.name.c_str());
    }
    TextToken first;
    if (!lex.peek(&first)) return c.failf("模板 \"%s\"：%s", t.name.c_str(), lex.error().c_str());
    if (first.kind == TextToken::Kind::Uuid) (void)lex.next(&first);
    for (;;) {
        TextToken tok;
        if (!lex.next(&tok)) return c.failf("模板 \"%s\"：%s", t.name.c_str(), lex.error().c_str());
        if (tok.kind == TextToken::Kind::End) return c.failf("模板 \"%s\" 定义未结束（缺 }）", t.name.c_str());
        if (tok.kind == TextToken::Kind::Punct && tok.punct == '}') break;
        if (tok.kind == TextToken::Kind::Punct && tok.punct == '[') {
            if (!textSkipRestriction(lex, c, "模板限制列表")) return false;
            t.open = true;  // standard templates use [...] (open); restricted lists also allow children
            continue;
        }
        if (tok.kind != TextToken::Kind::Ident) {
            return c.failf("模板 \"%s\" 定义里出现意外 token（偏移 %zu）", t.name.c_str(), lex.pos());
        }
        if (!textParseTemplateMember(lex, c, &t, tok)) return false;
    }
    c.templates.emplace(t.name, std::move(t));
    return true;
}

// Fallback definitions for the whitelisted standard templates.  Real .x
// files normally declare them at the top, but minimal files (including
// tests) may omit the declarations; the member names/types are fixed by the
// DirectX file standard so the same template-driven reader can proceed.
bool install_text_builtin_template(Ctx& c, const std::string& name) {
    if (!isAllowedTemplateName(name)) return false;
    TemplateDef t;
    t.name = name;
    auto literal = [](std::uint32_t value) {
        DimRef dim;
        dim.literal = true;
        dim.value = value;
        return dim;
    };
    auto reference = [](const char* ref) {
        DimRef dim;
        dim.literal = false;
        dim.ref = ref;
        return dim;
    };
    auto add = [&t](const char* member, std::uint16_t type, const char* type_name,
                    bool array, std::vector<DimRef> dims) {
        MemberDef m;
        m.name = member;
        m.type = type;
        if (type == kTokName) m.type_name = type_name == nullptr ? "" : type_name;
        m.array = array;
        m.dims = std::move(dims);
        t.members.push_back(std::move(m));
    };
    if (name == "Matrix4x4") {
        add("matrix", kTokFloat, nullptr, true, {literal(16)});
    } else if (name == "Vector") {
        add("x", kTokFloat, nullptr, false, {});
        add("y", kTokFloat, nullptr, false, {});
        add("z", kTokFloat, nullptr, false, {});
    } else if (name == "MeshFace") {
        add("nFaceVertexIndices", kTokDword, nullptr, false, {});
        add("faceVertexIndices", kTokDword, nullptr, true,
            {reference("nFaceVertexIndices")});
    } else if (name == "Coords2d") {
        add("u", kTokFloat, nullptr, false, {});
        add("v", kTokFloat, nullptr, false, {});
    } else if (name == "ColorRGBA") {
        add("red", kTokFloat, nullptr, false, {});
        add("green", kTokFloat, nullptr, false, {});
        add("blue", kTokFloat, nullptr, false, {});
        add("alpha", kTokFloat, nullptr, false, {});
    } else if (name == "ColorRGB") {
        add("red", kTokFloat, nullptr, false, {});
        add("green", kTokFloat, nullptr, false, {});
        add("blue", kTokFloat, nullptr, false, {});
    } else if (name == "Frame") {
        t.open = true;
    } else if (name == "FrameTransformMatrix") {
        add("frameMatrix", kTokName, "Matrix4x4", false, {});
    } else if (name == "Mesh") {
        add("nVertices", kTokDword, nullptr, false, {});
        add("vertices", kTokName, "Vector", true, {reference("nVertices")});
        add("nFaces", kTokDword, nullptr, false, {});
        add("faces", kTokName, "MeshFace", true, {reference("nFaces")});
        t.open = true;
    } else if (name == "MeshNormals") {
        add("nNormals", kTokDword, nullptr, false, {});
        add("normals", kTokName, "Vector", true, {reference("nNormals")});
        add("nFaceNormals", kTokDword, nullptr, false, {});
        add("faceNormals", kTokName, "MeshFace", true, {reference("nFaceNormals")});
        t.open = true;
    } else if (name == "MeshTextureCoords") {
        add("nTextureCoords", kTokDword, nullptr, false, {});
        add("textureCoords", kTokName, "Coords2d", true,
            {reference("nTextureCoords")});
    } else if (name == "MeshMaterialList") {
        add("nMaterials", kTokDword, nullptr, false, {});
        add("nFaceIndexes", kTokDword, nullptr, false, {});
        add("faceIndexes", kTokDword, nullptr, true, {reference("nFaceIndexes")});
        t.open = true;
    } else if (name == "Material") {
        add("faceColor", kTokName, "ColorRGBA", false, {});
        add("power", kTokFloat, nullptr, false, {});
        add("specularColor", kTokName, "ColorRGB", false, {});
        add("emissiveColor", kTokName, "ColorRGB", false, {});
        t.open = true;
    } else if (name == "TextureFilename") {
        add("filename", kTokStringType, nullptr, false, {});
    } else {
        return false;
    }
    c.templates.emplace(name, std::move(t));
    return true;
}

bool textParseObjectAfterType(TextLexer& lex, Ctx& c, const std::string& type, bool with_braces,
                              Value* out);

bool textReadMemberValue(TextLexer& lex, Ctx& c, const MemberDef& m, Value* v) {
    if (m.type == kTokName) {
        return textParseObjectAfterType(lex, c, m.type_name, /*with_braces=*/false, v);
    }
    TextToken tok;
    if (!lex.next(&tok)) return c.failf("成员 \"%s\"：%s", m.name.c_str(), lex.error().c_str());
    if (tok.kind == TextToken::Kind::End) return c.failf("成员 \"%s\" 的值在文本中截断", m.name.c_str());
    if (m.type == kTokFloat) {
        if (tok.kind != TextToken::Kind::Number) {
            return c.failf("成员 \"%s\" 期待浮点值，读到 \"%s\"", m.name.c_str(), tok.text.c_str());
        }
        float f = 0.0f;
        if (!textToFloat(tok.text, &f)) {
            return c.failf("成员 \"%s\" 的浮点值非法：%s", m.name.c_str(), tok.text.c_str());
        }
        v->kind = Value::Kind::Scalar;
        v->is_float = true;
        v->f = f;
        return true;
    }
    if (m.type == kTokStringType) {
        if (tok.kind != TextToken::Kind::String) {
            return c.failf("成员 \"%s\" 期待字符串值，读到 \"%s\"", m.name.c_str(), tok.text.c_str());
        }
        v->kind = Value::Kind::Text;
        v->text = tok.text;
        return true;
    }
    if (tok.kind != TextToken::Kind::Number) {
        return c.failf("成员 \"%s\" 期待整数值，读到 \"%s\"", m.name.c_str(), tok.text.c_str());
    }
    std::uint32_t value = 0;
    if (!textToU32(tok.text, &value)) {
        return c.failf("成员 \"%s\" 的整数值非法：%s", m.name.c_str(), tok.text.c_str());
    }
    v->kind = Value::Kind::Scalar;
    v->is_float = false;
    v->i = value;
    return true;
}

bool textParseObjectAfterType(TextLexer& lex, Ctx& c, const std::string& type, bool with_braces,
                              Value* out) {
    auto it = c.templates.find(type);
    if (it == c.templates.end() && install_text_builtin_template(c, type)) {
        it = c.templates.find(type);
    }
    if (it == c.templates.end()) {
        return c.failf("数据对象用了未定义的模板 \"%s\"（偏移 %zu）", type.c_str(), lex.pos());
    }
    const TemplateDef& tpl = it->second;
    *out = Value{};
    out->kind = Value::Kind::Object;
    out->type = type;

    if (with_braces) {
        TextToken tok;
        if (!lex.next(&tok)) return c.failf("数据对象 \"%s\"：%s", type.c_str(), lex.error().c_str());
        if (tok.kind == TextToken::Kind::Punct && tok.punct == '{') {
            // no instance name
        } else if (tok.kind == TextToken::Kind::Ident || tok.kind == TextToken::Kind::String) {
            out->name = tok.text;
            if (!lex.next(&tok) || tok.kind != TextToken::Kind::Punct || tok.punct != '{') {
                return c.failf("数据对象 \"%s\" 期待 {，读到 \"%s\"", type.c_str(), tok.text.c_str());
            }
        } else {
            return c.failf("数据对象 \"%s\" 的类型后出现意外 token", type.c_str());
        }
        TextToken peek;
        if (!lex.peek(&peek)) return c.failf("数据对象 \"%s\"：%s", type.c_str(), lex.error().c_str());
        if (peek.kind == TextToken::Kind::Uuid) (void)lex.next(&peek);
    }

    for (const MemberDef& m : tpl.members) {
        Value v;
        if (m.array) {
            v.kind = Value::Kind::Array;
            std::uint32_t count = 1;
            for (const DimRef& dim : m.dims) {
                std::uint32_t n = 0;
                if (dim.literal) {
                    n = dim.value;
                } else {
                    const Value* ref = findMember(*out, dim.ref.c_str());
                    if (ref == nullptr || ref->kind != Value::Kind::Scalar || ref->is_float) {
                        return c.failf("成员 \"%s\" 的数组维度引用了未知/非整型成员 \"%s\"", m.name.c_str(),
                                       dim.ref.c_str());
                    }
                    n = ref->i;
                }
                if (n != 0u && count > kMaxArrayItems / n) {
                    return c.failf("成员 \"%s\" 的数组元素数超过上限 %u", m.name.c_str(), kMaxArrayItems);
                }
                count *= n;
            }
            v.items.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                Value item;
                if (!textReadMemberValue(lex, c, m, &item)) return false;
                v.items.push_back(std::move(item));
            }
        } else {
            if (!textReadMemberValue(lex, c, m, &v)) return false;
        }
        out->members.emplace_back(m.name, std::move(v));
    }

    if (!with_braces) return true;

    if (tpl.open || !tpl.restrict.empty()) {
        for (;;) {
            TextToken tok;
            if (!lex.next(&tok)) return c.failf("数据对象 \"%s\"：%s", type.c_str(), lex.error().c_str());
            if (tok.kind == TextToken::Kind::End) {
                return c.failf("数据对象 \"%s\" 未结束（缺 }）", type.c_str());
            }
            if (tok.kind == TextToken::Kind::Punct && tok.punct == '}') break;
            if (tok.kind == TextToken::Kind::Uuid) continue;
            if (tok.kind == TextToken::Kind::Punct && tok.punct == '{') {
                TextToken inner;
                if (!lex.next(&inner)) return c.failf("数据对象 \"%s\" 的数据引用截断", type.c_str());
                Value ref;
                ref.kind = Value::Kind::Object;
                if (inner.kind == TextToken::Kind::Ident || inner.kind == TextToken::Kind::String) {
                    ref.name = inner.text;
                    TextToken close;
                    if (!lex.next(&close) || close.kind != TextToken::Kind::Punct || close.punct != '}') {
                        return c.failf("数据对象 \"%s\" 的数据引用期待 }", type.c_str());
                    }
                } else if (!(inner.kind == TextToken::Kind::Punct && inner.punct == '}')) {
                    return c.failf("数据对象 \"%s\" 的数据引用内容非法", type.c_str());
                }
                out->children.push_back(std::move(ref));
                continue;
            }
            if (tok.kind == TextToken::Kind::Ident) {
                Value child;
                if (!textParseObjectAfterType(lex, c, tok.text, /*with_braces=*/true, &child)) return false;
                out->children.push_back(std::move(child));
                continue;
            }
            return c.failf("数据对象 \"%s\" 的子对象位置出现意外 token（偏移 %zu）", type.c_str(), lex.pos());
        }
    } else {
        TextToken tok;
        if (!lex.next(&tok) || tok.kind != TextToken::Kind::Punct || tok.punct != '}') {
            return c.failf("数据对象 \"%s\" 期待 }（成员表与模板不符或文本损坏）", type.c_str());
        }
    }
    return true;
}

bool textParseAll(const std::uint8_t* data, std::size_t size, Ctx& c, std::vector<Value>* roots,
                  std::string* why) {
    TextLexer lex(data, size);
    for (;;) {
        TextToken tk;
        if (!lex.next(&tk)) {
            if (why != nullptr) *why = lex.error();
            return false;
        }
        if (tk.kind == TextToken::Kind::End) break;
        if (tk.kind == TextToken::Kind::Punct && tk.punct == '\0') continue;
        if (tk.kind == TextToken::Kind::Ident && tk.text == "template") {
            if (!textParseTemplate(lex, c)) {
                if (why != nullptr) *why = c.why;
                return false;
            }
            continue;
        }
        if (tk.kind != TextToken::Kind::Ident) {
            (void)c.failf("文本 .x 顶层期待 template 或数据对象类型，读到 \"%s\"", tk.text.c_str());
            if (why != nullptr) *why = c.why;
            return false;
        }
        Value object;
        if (!textParseObjectAfterType(lex, c, tk.text, /*with_braces=*/true, &object)) {
            if (why != nullptr) *why = c.why;
            return false;
        }
        roots->push_back(std::move(object));
    }
    return true;
}

// =====================================================================================
// 容器层
// =====================================================================================
bool decodeMszip(const std::uint8_t* payload, std::size_t size, std::vector<std::uint8_t>* out,
                 std::string* why) {
    auto bad = [why](const std::string& text) {
        if (why != nullptr) *why = text;
        return false;
    };
    out->clear();
    if (size < 4) return bad("bzip 容器不足 4 字节（缺总长）");
    const std::uint32_t declared =
        static_cast<std::uint32_t>(payload[0]) | (static_cast<std::uint32_t>(payload[1]) << 8) |
        (static_cast<std::uint32_t>(payload[2]) << 16) | (static_cast<std::uint32_t>(payload[3]) << 24);
    if (declared < 16) return bad("bzip 容器声明的总长 " + std::to_string(declared) + " < 16（含头长度）");

    // payload 偏移 4 起就是块序列：u16 解压长度 + u16 压缩长度（含 CK）+ "CK" + raw DEFLATE。
    // ★ 16 字节头之后的 u32 = 16 + 解压总长；它后面**没有**额外的标志字段（实测：
    //   `... 0032 | C1 1C 00 00 | B1 1C 46 0E 43 4B ...` ⇒ 7361 总长 / 7345 本块解压 / 3654 含 CK 块长）。
    std::size_t pos = 4;

    z_stream zs{};
    if (inflateInit2(&zs, -15) != Z_OK) return bad("zlib inflateInit2(-15) 失败");
    bool ok = true;
    std::string error;
    std::vector<std::uint8_t> dict;

    while (pos < size && ok) {
        if (pos + 4 > size) {
            ok = false;
            error = "MSZip 块头在偏移 " + std::to_string(pos) + " 处截断";
            break;
        }
        const std::uint32_t unpacked = static_cast<std::uint32_t>(payload[pos]) |
                                       (static_cast<std::uint32_t>(payload[pos + 1]) << 8);
        const std::uint32_t packed = static_cast<std::uint32_t>(payload[pos + 2]) |
                                     (static_cast<std::uint32_t>(payload[pos + 3]) << 8);
        pos += 4;
        if (packed < 2) {
            ok = false;
            error = "MSZip 块长 " + std::to_string(packed) + " < 2（至少要放 CK）";
            break;
        }
        if (pos + packed > size) {
            ok = false;
            error = "MSZip 块越界：偏移 " + std::to_string(pos) + " + 块长 " + std::to_string(packed) +
                    " 超过载荷 " + std::to_string(size);
            break;
        }
        if (payload[pos] != 0x43 || payload[pos + 1] != 0x4B) {
            ok = false;
            error = "MSZip 块头不是 \"CK\"（偏移 " + std::to_string(pos) + "）";
            break;
        }
        if (unpacked > kMszipWindow) {
            ok = false;
            error = "MSZip 块声明解压 " + std::to_string(unpacked) + " 字节（超过 32 KiB 窗口）";
            break;
        }
        if (out->size() + unpacked > kMaxInflated) {
            ok = false;
            error = "解压后超过上限 " + std::to_string(kMaxInflated) + " 字节";
            break;
        }
        if (!dict.empty()) {
            const int rc = inflateSetDictionary(&zs, dict.data(), static_cast<uInt>(dict.size()));
            if (rc != Z_OK) {
                ok = false;
                error = "zlib inflateSetDictionary 失败（rc=" + std::to_string(rc) + "）";
                break;
            }
        }
        std::vector<std::uint8_t> block(unpacked);
        zs.next_in = const_cast<Bytef*>(payload + pos + 2);
        zs.avail_in = packed - 2;
        zs.next_out = block.empty() ? nullptr : block.data();
        zs.avail_out = unpacked;
        int rc = Z_OK;
        while (zs.avail_out > 0 && zs.avail_in > 0) {
            rc = inflate(&zs, Z_SYNC_FLUSH);
            if (rc == Z_STREAM_END) break;
            if (rc == Z_BUF_ERROR) break;
            if (rc != Z_OK) break;
        }
        const std::size_t produced = unpacked - zs.avail_out;
        if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
            ok = false;
            error = std::string("zlib inflate 失败（rc=") + std::to_string(rc) + "）";
            break;
        }
        if (produced != unpacked) {
            ok = false;
            error = "MSZip 块解出 " + std::to_string(produced) + " 字节，块头声明 " + std::to_string(unpacked);
            break;
        }
        out->insert(out->end(), block.begin(), block.end());
        // 下一块的续窗口 = **zlib 自己维护的**滑动字典（最后 ≤32 KiB；⛔ 不自己按输出重算）：
        // `inflateGetDictionary` 取走，`inflateReset` 清窗口，下一块 inflate 前 `inflateSetDictionary` 装回。
        uInt dict_len = 0;
        (void)inflateGetDictionary(&zs, nullptr, &dict_len);
        dict.resize(dict_len);
        if (dict_len != 0) (void)inflateGetDictionary(&zs, dict.data(), &dict_len);
        pos += packed;
        inflateReset(&zs);
    }
    inflateEnd(&zs);
    if (!ok) return bad(error);
    if (pos != size) return bad("MSZip 数据结束后还有 " + std::to_string(size - pos) + " 字节未消费");
    if (out->size() + 16u != declared) {
        return bad("解压得到 " + std::to_string(out->size()) + " 字节，但容器头声明总长 " +
                   std::to_string(declared) + "（应为 16 + 解压长）");
    }
    return true;
}

// 读 16 字节头 + （tzip/bzip 时）解压。`*is_text` 指示解出的载荷是文本还是二进制
// token 流。支持 03.02 / 03.03 两种头版本与 32 位浮点。
bool openContainer(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>* plain,
                   std::vector<std::uint8_t>* payload, bool* is_text, std::string* why) {
    auto bad = [why](const std::string& text) {
        if (why != nullptr) *why = text;
        return false;
    };
    if (data == nullptr) return bad(".x 输入为空指针");
    if (size < 16) return bad(".x 头不足 16 字节（实际 " + std::to_string(size) + " 字节）");
    if (std::memcmp(data, "xof ", 4) != 0) return bad(".x 魔数不是 \"xof \"（不是 DirectX .x 文件）");
    std::string version(reinterpret_cast<const char*>(data + 4), 4);
    if (version != "0303" && version != "0302") {
        return bad("只支持 03.02 / 03.03 版本的 .x（头里是 \"" + version + "\"）");
    }
    std::string format(reinterpret_cast<const char*>(data + 8), 4);
    std::string float_size(reinterpret_cast<const char*>(data + 12), 4);
    if (float_size != "0032") {
        return bad("只支持 32 位浮点的 .x（头里是 \"" + float_size + "\"）");
    }
    if (format == "txt ") {
        payload->assign(data + 16, data + size);
        *is_text = true;
        return true;
    }
    if (format == "bin ") {
        payload->assign(data + 16, data + size);
        *is_text = false;
        return true;
    }
    if (format != "tzip" && format != "bzip") {
        return bad("未知 .x 容器格式 \"" + format + "\"（只支持 txt / bin / tzip / bzip）");
    }
    if (size <= 16) return bad(".x 压缩容器缺数据");
    std::string error;
    if (!decodeMszip(data + 16, size - 16, plain, &error)) return bad(std::move(error));
    *payload = std::move(*plain);
    *is_text = format == "tzip";
    return true;
}

}  // namespace

bool loadInMemory(const std::uint8_t* data, std::size_t size, Document* out, std::string* why) {
    if (why != nullptr) why->clear();
    if (out == nullptr) {
        if (why != nullptr) *why = "loadInMemory 的 Document* 为空";
        return false;
    }
    std::vector<std::uint8_t> plain;
    std::vector<std::uint8_t> payload;
    bool is_text = false;
    std::string error;
    if (!openContainer(data, size, &plain, &payload, &is_text, &error)) {
        if (why != nullptr) *why = std::move(error);
        return false;
    }

    Ctx ctx(payload.data(), payload.size());
    std::vector<Value> root_objects;
    if (is_text) {
        if (!textParseAll(payload.data(), payload.size(), ctx, &root_objects, why)) return false;
    } else {
        // ① 模板定义段（连续若干 TEMPLATE；到第一个非 TEMPLATE token 为止）。
        for (;;) {
            std::uint16_t tok = 0;
            if (!peekToken(ctx, &tok)) break;
            if (tok != kTokTemplate) break;
            (void)nextToken(ctx, &tok);
            if (!parseTemplateDefinition(ctx)) {
                if (why != nullptr) *why = std::move(ctx.why);
                return false;
            }
        }
        // ② 数据段：一串顶层数据对象（`类型 [实例名] { ... }`）。
        while (ctx.r.remaining() > 0 && !ctx.failed) {
            std::uint16_t tok = 0;
            if (!nextToken(ctx, &tok)) break;
            if (tok != kTokName) {
                (void)ctx.failf("数据段偏移 %zu 处期待数据对象名，读到 token 0x%04X", ctx.r.pos() - 2, tok);
                break;
            }
            std::string type;
            if (!readTextPayload(ctx, &type)) break;
            Value obj;
            if (!parseDataObject(ctx, type, /*with_braces=*/true, &obj)) break;
            root_objects.push_back(std::move(obj));
        }
    }
    if (!ctx.failed) {
        if (root_objects.empty()) {
            (void)ctx.fail("没有数据对象（空 token 流 / 只有模板定义）");
        } else {
            Document doc;
            for (const Value& obj : root_objects) {
                if (obj.type.empty()) {
                    (void)ctx.failf("顶层的 { %s } 是数据引用（本线不支持）", obj.name.c_str());
                    break;
                }
                if (obj.type != "Frame") {
                    (void)ctx.failf("顶层数据对象是 \"%s\"（本线只支持 Frame 根；一个 .x 可含多个根）",
                                    obj.type.c_str());
                    break;
                }
                Frame frame;
                if (!buildFrame(ctx, obj, &frame)) break;
                doc.roots.push_back(std::move(frame));
            }
            if (!ctx.failed) {
                *out = std::move(doc);  // ★ 只在**完全成功**时写 out
                return true;
            }
        }
    }
    if (why != nullptr) *why = std::move(ctx.why);
    return false;
}

}  // namespace age::runtime::d3dx9x
