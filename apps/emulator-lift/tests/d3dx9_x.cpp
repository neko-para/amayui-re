// emulator-lift · binary `.x` 解析（`d3dx9/x-parse`，pure / host-only）
//
// ★ 判据（红了意味着什么）：
//   ① `d3dx9/x-parse`：本文件**自己写 token 流**合成一个 binary `.x`（1 帧 + 1 mesh：4 顶点 / 2 三角 /
//      4 条法线（逐面索引）+ 4 组纹理坐标 + 1 个材料 `t.bmp`），再断言解出来的 `Document` 的
//      **每个字段**都等于测试自己写进去的那份数据（⛔ 不拿实现输出当期望值）：
//      `roots` / 帧名 / 16 个矩阵 float / `num_vertices` / `num_faces` / `stride` / `fvf==0x112` /
//      `elements` 的 offset·type·usage / `vertex_bytes` 逐 float（位置+法线+UV 的交错布局）/
//      `indices` / `face_attrib` / 材料四个颜色 + power + 纹理名。
//   ② `bzip` 往返：同一份 token 流用 zlib `deflateRaw` 造 MSZip 块（16 B 头 + `u32=16+解压长` +
//      `u16 解压长 / u16 压缩长(含 CK) / "CK" + raw DEFLATE`）⇒ 必须解出**同一个** Document；
//      容器头里声明的总长是测试侧按格式算的（不是从实现里取的）。
//   ③ 反例（每条都断言 `false` + `why` 点名 + **不产生半成品**）：
//      短头 / 坏魔数 / 声明总长不符 / 文本 `.x`（`txt `）/ `Skin` 模板 / MSZip 块头不是 `CK` /
//      token 流截断 / 空指针。
//   ④（可选，要 `LIFT_D3DX_X_SAMPLE=<path>`）真实 `SAKURA1.X`：帧名 `Line001` / 1 个材料 /
//      纹理 `sakura1.BMP` / `fvf==0x112`。★ 只有**这一段**可跳过：未设 env ⇒ 打印一行并走
//      `finish()` 正常返回 0（合成段照跑、CTest 记 **Passed**）；设了 env 而样本断言失败 ⇒ 非 0。
//      ★ 抽取命令见 `.tmp/d3dx-mesh/contract.md` §6.1（⛔ 样本不进仓库）。
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <zlib.h>

#include "check.h"
#include "win32-obj/d3dx9_x.h"

namespace {

// =====================================================================================
// 二进制 `.x` 的 token 值（DirectX File Format · Binary Encoding；与实现里的常量**独立**抄一份，
// 这样"实现把 token 表写错"会当场红）
// =====================================================================================
constexpr std::uint16_t kTokName = 0x01;
constexpr std::uint16_t kTokString = 0x02;
constexpr std::uint16_t kTokInteger = 0x03;
constexpr std::uint16_t kTokGuid = 0x05;
constexpr std::uint16_t kTokIntegerList = 0x06;
constexpr std::uint16_t kTokFloatList = 0x07;
constexpr std::uint16_t kTokOBrace = 0x0A;
constexpr std::uint16_t kTokCBrace = 0x0B;
constexpr std::uint16_t kTokOBracket = 0x0E;
constexpr std::uint16_t kTokCBracket = 0x0F;
constexpr std::uint16_t kTokDot = 0x12;
constexpr std::uint16_t kTokSemicolon = 0x14;
constexpr std::uint16_t kTokTemplate = 0x1F;
constexpr std::uint16_t kTokDword = 0x29;
constexpr std::uint16_t kTokFloat = 0x2A;
constexpr std::uint16_t kTokStringType = 0x31;
constexpr std::uint16_t kTokArray = 0x34;

// =====================================================================================
// 测试自己写进去的那份数据（期望值就从这些常量来 —— ⛔ 不从实现里取）
// =====================================================================================
constexpr float kTransform[16] = {
    1.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 1.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 1.0f, 0.0f,
    1.5f, 2.0f, 3.0f, 1.0f,  // 平移在行主序矩阵的第 4 行
};
constexpr float kPositions[4][3] = {
    {1.5f, -2.25f, 3.0f},
    {-1.0f, 0.5f, 0.25f},
    {4.0f, 5.0f, -6.0f},
    {0.125f, 0.25f, 0.5f},
};
constexpr float kNormals[4][3] = {
    {0.0f, 0.0f, 1.0f},
    {0.0f, 1.0f, 0.0f},
    {1.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, -1.0f},
};
constexpr float kUvs[4][2] = {
    {0.0f, 0.0f},
    {1.0f, 0.0f},
    {0.0f, 1.0f},
    {1.0f, 1.0f},
};
constexpr std::uint32_t kFaces[2][3] = {{0, 1, 2}, {2, 1, 3}};
constexpr std::uint32_t kFaceNormals[2][3] = {{0, 1, 2}, {2, 1, 3}};
constexpr float kDiffuse[4] = {0.25f, 0.5f, 0.75f, 1.0f};
constexpr float kSpecular[3] = {0.1f, 0.2f, 0.3f};
constexpr float kEmissive[3] = {0.4f, 0.5f, 0.6f};
constexpr float kPower = 8.0f;
const char* const kTextureName = "t.bmp";

constexpr std::uint32_t kExpectedFvf = 0x112u;  // XYZ | NORMAL | TEX1（D3DFVF_*）
constexpr std::uint32_t kExpectedStride = 12u + 12u + 8u;

// =====================================================================================
// 写字节 / token 的小工具
// =====================================================================================
struct Blob {
    std::vector<std::uint8_t> bytes;

    void u16(std::uint16_t v) {
        bytes.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    }
    void f32(float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        u32(bits);
    }
    void raw(const void* p, std::size_t n) {
        const auto* q = static_cast<const std::uint8_t*>(p);
        bytes.insert(bytes.end(), q, q + n);
    }
    void text(const char* s) { raw(s, std::strlen(s)); }

    void nameTok(const char* s) {
        u16(kTokName);
        u32(static_cast<std::uint32_t>(std::strlen(s)));
        text(s);
    }
    void stringTok(const char* s) {
        u16(kTokString);
        u32(static_cast<std::uint32_t>(std::strlen(s)));
        text(s);
        u16(kTokSemicolon);  // 实测：字符串值后面跟一个分号
    }
    void intList(const std::uint32_t* values, std::size_t count) {
        u16(kTokIntegerList);
        u32(static_cast<std::uint32_t>(count));
        for (std::size_t i = 0; i < count; ++i) u32(values[i]);
    }
    void floatList(const float* values, std::size_t count) {
        u16(kTokFloatList);
        u32(static_cast<std::uint32_t>(count));
        for (std::size_t i = 0; i < count; ++i) f32(values[i]);
    }
    void oneInt(std::uint32_t v) {
        u16(kTokInteger);
        u32(v);
    }
    void oneFloat(float v) {
        u16(kTokFloat);
        f32(v);
    }
    void guid(std::uint8_t seed) {
        u16(kTokGuid);
        for (int i = 0; i < 16; ++i) bytes.push_back(static_cast<std::uint8_t>(seed + i));
    }
};

// ---- 模板定义 ----
void templateBegin(Blob& b, const char* name, std::uint8_t guid_seed) {
    b.u16(kTokTemplate);
    b.nameTok(name);
    b.u16(kTokOBrace);
    b.guid(guid_seed);
}
void templateEnd(Blob& b) { b.u16(kTokCBrace); }
void openRestriction(Blob& b) {
    b.u16(kTokOBracket);
    b.u16(kTokDot);
    b.u16(kTokDot);
    b.u16(kTokDot);
    b.u16(kTokCBracket);
}
void restrictedToMaterial(Blob& b) {
    b.u16(kTokOBracket);
    b.nameTok("Material");
    b.guid(0x90);
    b.u16(kTokCBracket);
}
void memberScalar(Blob& b, std::uint16_t type, const char* name) {
    b.u16(type);
    b.nameTok(name);
    b.u16(kTokSemicolon);
}
void memberArrayByLiteral(Blob& b, std::uint16_t type, const char* name, std::uint32_t dim) {
    b.u16(kTokArray);
    b.u16(type);
    b.nameTok(name);
    b.u16(kTokOBracket);
    b.u16(kTokInteger);
    b.u32(dim);
    b.u16(kTokCBracket);
    b.u16(kTokSemicolon);
}
void memberArrayByMember(Blob& b, std::uint16_t type, const char* name, const char* dim_ref) {
    b.u16(kTokArray);
    b.u16(type);
    b.nameTok(name);
    b.u16(kTokOBracket);
    b.nameTok(dim_ref);
    b.u16(kTokCBracket);
    b.u16(kTokSemicolon);
}
void memberRefType(Blob& b, const char* type_name, const char* name) {
    b.nameTok(type_name);
    b.nameTok(name);
    b.u16(kTokSemicolon);
}
void memberArrayOfRef(Blob& b, const char* type_name, const char* name, const char* dim_ref) {
    b.u16(kTokArray);
    b.nameTok(type_name);
    b.nameTok(name);
    b.u16(kTokOBracket);
    b.nameTok(dim_ref);
    b.u16(kTokCBracket);
    b.u16(kTokSemicolon);
}

// ---- 标准模板集（顺序 = 数据流里的依赖顺序：引用必须先定义）----
// 与 DirectX 的标准模板逐个同形；GUID 内容不参与判据（解析器只跳过 16 字节），用种子填充。
void writeTemplates(Blob& b) {
    templateBegin(b, "Frame", 0x10);
    openRestriction(b);
    templateEnd(b);

    templateBegin(b, "Matrix4x4", 0x20);
    memberArrayByLiteral(b, kTokFloat, "matrix", 16);
    templateEnd(b);

    templateBegin(b, "FrameTransformMatrix", 0x30);
    memberRefType(b, "Matrix4x4", "frameMatrix");
    templateEnd(b);

    templateBegin(b, "Vector", 0x40);
    memberScalar(b, kTokFloat, "x");
    memberScalar(b, kTokFloat, "y");
    memberScalar(b, kTokFloat, "z");
    templateEnd(b);

    templateBegin(b, "MeshFace", 0x50);
    memberScalar(b, kTokDword, "nFaceVertexIndices");
    memberArrayByMember(b, kTokDword, "faceVertexIndices", "nFaceVertexIndices");
    templateEnd(b);

    templateBegin(b, "Mesh", 0x60);
    memberScalar(b, kTokDword, "nVertices");
    memberArrayOfRef(b, "Vector", "vertices", "nVertices");
    memberScalar(b, kTokDword, "nFaces");
    memberArrayOfRef(b, "MeshFace", "faces", "nFaces");
    openRestriction(b);
    templateEnd(b);

    templateBegin(b, "MeshNormals", 0x70);
    memberScalar(b, kTokDword, "nNormals");
    memberArrayOfRef(b, "Vector", "normals", "nNormals");
    memberScalar(b, kTokDword, "nFaceNormals");
    memberArrayOfRef(b, "MeshFace", "faceNormals", "nFaceNormals");
    templateEnd(b);

    templateBegin(b, "Coords2d", 0x80);
    memberScalar(b, kTokFloat, "u");
    memberScalar(b, kTokFloat, "v");
    templateEnd(b);

    templateBegin(b, "MeshTextureCoords", 0x88);
    memberScalar(b, kTokDword, "nTextureCoords");
    memberArrayOfRef(b, "Coords2d", "textureCoords", "nTextureCoords");
    templateEnd(b);

    templateBegin(b, "ColorRGBA", 0x98);
    memberScalar(b, kTokFloat, "red");
    memberScalar(b, kTokFloat, "green");
    memberScalar(b, kTokFloat, "blue");
    memberScalar(b, kTokFloat, "alpha");
    templateEnd(b);

    templateBegin(b, "ColorRGB", 0xA8);
    memberScalar(b, kTokFloat, "red");
    memberScalar(b, kTokFloat, "green");
    memberScalar(b, kTokFloat, "blue");
    templateEnd(b);

    templateBegin(b, "Material", 0xB0);
    memberRefType(b, "ColorRGBA", "faceColor");
    memberScalar(b, kTokFloat, "power");
    memberRefType(b, "ColorRGB", "specularColor");
    memberRefType(b, "ColorRGB", "emissiveColor");
    openRestriction(b);
    templateEnd(b);

    templateBegin(b, "MeshMaterialList", 0xC0);
    memberScalar(b, kTokDword, "nMaterials");
    memberScalar(b, kTokDword, "nFaceIndexes");
    memberArrayByMember(b, kTokDword, "faceIndexes", "nFaceIndexes");
    restrictedToMaterial(b);
    templateEnd(b);

    templateBegin(b, "TextureFilename", 0xD0);
    memberScalar(b, kTokStringType, "filename");
    templateEnd(b);
}

// ---- 数据对象 ----
void objectBegin(Blob& b, const char* type, const char* instance_name) {
    b.nameTok(type);
    if (instance_name != nullptr) b.nameTok(instance_name);
    b.u16(kTokOBrace);
}
void objectEnd(Blob& b) { b.u16(kTokCBrace); }

void writeInlineVector(Blob& b, const float v[3]) { b.floatList(v, 3); }

void writeInlineMeshFace(Blob& b, const std::uint32_t idx[3]) {
    b.oneInt(3);
    b.intList(idx, 3);
}

void writeInlineColorRGBA(Blob& b, const float rgba[4]) { b.floatList(rgba, 4); }
void writeInlineColorRGB(Blob& b, const float rgb[3]) { b.floatList(rgb, 3); }

// 合成 `.x` 的 token 流（**不含** 16 字节容器头；`bin ` 与 `bzip` 两种容器共用这一份载荷）。
std::vector<std::uint8_t> syntheticTokenStream() {
    Blob b;
    writeTemplates(b);

    // Frame "Root" { FrameTransformMatrix { ... } Mesh { ... } }
    objectBegin(b, "Frame", "Root");
    {
        objectBegin(b, "FrameTransformMatrix", nullptr);
        b.floatList(kTransform, 16);
        objectEnd(b);

        objectBegin(b, "Mesh", nullptr);
        b.oneInt(4);
        for (int i = 0; i < 4; ++i) writeInlineVector(b, kPositions[i]);
        b.oneInt(2);
        for (int i = 0; i < 2; ++i) writeInlineMeshFace(b, kFaces[i]);
        {
            objectBegin(b, "MeshNormals", nullptr);
            b.oneInt(4);
            for (int i = 0; i < 4; ++i) writeInlineVector(b, kNormals[i]);
            b.oneInt(2);
            for (int i = 0; i < 2; ++i) writeInlineMeshFace(b, kFaceNormals[i]);
            objectEnd(b);

            objectBegin(b, "MeshTextureCoords", nullptr);
            b.oneInt(4);
            for (int i = 0; i < 4; ++i) b.floatList(kUvs[i], 2);
            objectEnd(b);

            objectBegin(b, "MeshMaterialList", nullptr);
            b.oneInt(1);                                  // nMaterials
            b.oneInt(2);                                  // nFaceIndexes
            const std::uint32_t faces_attrib[2] = {0, 0};
            b.intList(faces_attrib, 2);
            {
                objectBegin(b, "Material", nullptr);
                writeInlineColorRGBA(b, kDiffuse);
                b.oneFloat(kPower);
                writeInlineColorRGB(b, kSpecular);
                writeInlineColorRGB(b, kEmissive);
                {
                    objectBegin(b, "TextureFilename", nullptr);
                    b.stringTok(kTextureName);
                    objectEnd(b);
                }
                objectEnd(b);
            }
            objectEnd(b);
        }
        objectEnd(b);
    }
    objectEnd(b);
    return b.bytes;
}

// 大夹具：多块 MSZip 需要"解压后 > 32 KiB"的 token 流。1200 个顶点 / 1200 个三角 ⇒ ~110 KiB。
// 法线逐顶点相同（去重后 num_vertices 仍 = 1200），并且材料表只写 **1 个面索引**（复刻到所有面）。
constexpr std::uint32_t kLargeVertices = 1200;
constexpr std::uint32_t kLargeFaces = 1200;

std::vector<std::uint8_t> syntheticLargeTokenStream() {
    Blob b;
    writeTemplates(b);
    objectBegin(b, "Frame", "Root");
    {
        objectBegin(b, "FrameTransformMatrix", nullptr);
        const float identity[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                    0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        b.floatList(identity, 16);
        objectEnd(b);
        objectBegin(b, "Mesh", nullptr);
        b.oneInt(kLargeVertices);
        for (std::uint32_t i = 0; i < kLargeVertices; ++i) {
            const float p[3] = {static_cast<float>(i % 10u), static_cast<float>(i / 10u), 0.0f};
            b.floatList(p, 3);
        }
        b.oneInt(kLargeFaces);
        for (std::uint32_t f = 0; f < kLargeFaces; ++f) {
            const std::uint32_t idx[3] = {f % kLargeVertices, (f + 1u) % kLargeVertices,
                                          (f + 2u) % kLargeVertices};
            writeInlineMeshFace(b, idx);
        }
        {
            objectBegin(b, "MeshNormals", nullptr);
            b.oneInt(kLargeVertices);
            for (std::uint32_t i = 0; i < kLargeVertices; ++i) {
                const float n[3] = {0.0f, 0.0f, 1.0f};
                b.floatList(n, 3);
            }
            b.oneInt(kLargeFaces);
            for (std::uint32_t f = 0; f < kLargeFaces; ++f) {
                const std::uint32_t idx[3] = {f % kLargeVertices, (f + 1u) % kLargeVertices,
                                              (f + 2u) % kLargeVertices};
                writeInlineMeshFace(b, idx);
            }
            objectEnd(b);

            objectBegin(b, "MeshTextureCoords", nullptr);
            b.oneInt(kLargeVertices);
            for (std::uint32_t i = 0; i < kLargeVertices; ++i) {
                const float uv[2] = {static_cast<float>(i % 7u) / 7.0f, 0.5f};
                b.floatList(uv, 2);
            }
            objectEnd(b);

            objectBegin(b, "MeshMaterialList", nullptr);
            b.oneInt(1);  // nMaterials
            b.oneInt(1);  // nFaceIndexes = 1 ⇒ 复刻到所有面
            const std::uint32_t one[1] = {0};
            b.intList(one, 1);
            {
                objectBegin(b, "Material", nullptr);
                writeInlineColorRGBA(b, kDiffuse);
                b.oneFloat(kPower);
                writeInlineColorRGB(b, kSpecular);
                writeInlineColorRGB(b, kEmissive);
                objectBegin(b, "TextureFilename", nullptr);
                b.stringTok(kTextureName);
                objectEnd(b);
                objectEnd(b);
            }
            objectEnd(b);
        }
        objectEnd(b);
    }
    objectEnd(b);
    return b.bytes;
}

std::vector<std::uint8_t> makeHeader(const char* format) {
    Blob b;
    b.raw("xof 0303", 8);
    b.raw(format, 4);
    b.raw("0032", 4);
    return b.bytes;
}

// `bin ` 容器 = 16 字节头 + token 流（直通）。
std::vector<std::uint8_t> makeBin(const std::vector<std::uint8_t>& stream) {
    Blob b;
    b.raw("xof 0303", 8);
    b.raw("bin ", 4);
    b.raw("0032", 4);
    b.raw(stream.data(), stream.size());
    return b.bytes;
}

bool rawDeflate(const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>* out) {
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out->assign(in.size() + in.size() / 1000u + 64u, 0u);
    zs.next_in = const_cast<Bytef*>(in.data());
    zs.avail_in = static_cast<uInt>(in.size());
    zs.next_out = out->data();
    zs.avail_out = static_cast<uInt>(out->size());
    const int rc = deflate(&zs, Z_FINISH);
    const bool ok = (rc == Z_STREAM_END);
    out->resize(out->size() - zs.avail_out);
    deflateEnd(&zs);
    return ok;
}

// 多块 MSZip 的一块：deflate 前用 `deflateSetDictionary` 装入上一块解压数据（= 解码侧的 32 KiB 窗口）。
bool rawDeflateChunk(const std::uint8_t* in, std::size_t size, const std::vector<std::uint8_t>& dict,
                     std::vector<std::uint8_t>* out) {
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    if (!dict.empty() &&
        deflateSetDictionary(&zs, dict.data(), static_cast<uInt>(dict.size())) != Z_OK) {
        deflateEnd(&zs);
        return false;
    }
    out->assign(size + size / 1000u + 64u, 0u);
    zs.next_in = const_cast<Bytef*>(in);
    zs.avail_in = static_cast<uInt>(size);
    zs.next_out = out->data();
    zs.avail_out = static_cast<uInt>(out->size());
    const int rc = deflate(&zs, Z_FINISH);
    const bool ok = (rc == Z_STREAM_END);
    out->resize(out->size() - zs.avail_out);
    deflateEnd(&zs);
    return ok;
}

// `bzip` 容器 = 16 字节头 + u32(16 + 解压长) + [u16 解压长 + u16 压缩长(含 CK) + "CK" + raw DEFLATE]。
// `corrupt` 为真时把 `CK` 写坏（反例用）。
std::vector<std::uint8_t> makeBzip(const std::vector<std::uint8_t>& stream, bool corrupt_signature) {
    std::vector<std::uint8_t> deflated;
    if (!rawDeflate(stream, &deflated)) {
        std::fprintf(stderr, "rawDeflate 失败（夹具造不出来）\n");
        std::abort();
    }
    Blob b;
    b.raw("xof 0303", 8);
    b.raw("bzip", 4);
    b.raw("0032", 4);
    b.u32(static_cast<std::uint32_t>(16u + stream.size()));
    b.u16(static_cast<std::uint16_t>(stream.size()));
    b.u16(static_cast<std::uint16_t>(2u + deflated.size()));
    if (corrupt_signature) {
        b.raw("XK", 2);
    } else {
        b.raw("CK", 2);
    }
    b.raw(deflated.data(), deflated.size());
    return b.bytes;
}

// 多块 `bzip`：每块 ≤ 32768 字节解压数据，块间用上一块解压数据的最后 32 KiB 当 deflate 字典
// （= MSZip 的窗口续用）。返回的容器里块数 = ceil(stream.size() / 32768)。
std::vector<std::uint8_t> makeBzipMultiBlock(const std::vector<std::uint8_t>& stream) {
    constexpr std::size_t kBlock = 32768;
    Blob b;
    b.raw("xof 0303bzip0032", 16);
    b.u32(static_cast<std::uint32_t>(16u + stream.size()));
    std::vector<std::uint8_t> dict;  // 上一块解压数据（≤ 32768 ⇒ 就是解码侧要装的那份窗口）
    for (std::size_t at = 0; at < stream.size(); at += kBlock) {
        const std::size_t n = std::min(kBlock, stream.size() - at);
        std::vector<std::uint8_t> deflated;
        if (!rawDeflateChunk(stream.data() + at, n, dict, &deflated)) {
            std::fprintf(stderr, "rawDeflateChunk 失败（夹具造不出来）\n");
            std::abort();
        }
        b.u16(static_cast<std::uint16_t>(n));
        b.u16(static_cast<std::uint16_t>(2u + deflated.size()));
        b.raw("CK", 2);
        b.raw(deflated.data(), deflated.size());
        dict.assign(stream.begin() + static_cast<std::ptrdiff_t>(at),
                    stream.begin() + static_cast<std::ptrdiff_t>(at + n));
    }
    return b.bytes;
}

// =====================================================================================
// 断言：合成文档的每个字段
// =====================================================================================
void checkFloat(float actual, float expected, const char* what) {
    ++lift_test::g_checks;
    if (!(std::fabs(actual - expected) <= 1e-6f)) {
        lift_test::failf(__FILE__, __LINE__, "%s: expected %g, got %g", what, static_cast<double>(expected),
                         static_cast<double>(actual));
    }
}

void checkElements(const lift::d3dx9x::Mesh& mesh) {
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.elements.size()), 3u);
    if (mesh.elements.size() != 3) return;
    LIFT_CHECK_EQ_U32(mesh.elements[0].offset, 0u);
    LIFT_CHECK_EQ_U32(mesh.elements[0].type, 2u);   // D3DDECLTYPE_FLOAT3
    LIFT_CHECK_EQ_U32(mesh.elements[0].usage, 0u);  // D3DDECLUSAGE_POSITION
    LIFT_CHECK_EQ_U32(mesh.elements[0].usage_index, 0u);
    LIFT_CHECK_EQ_U32(mesh.elements[1].offset, 12u);
    LIFT_CHECK_EQ_U32(mesh.elements[1].type, 2u);   // FLOAT3
    LIFT_CHECK_EQ_U32(mesh.elements[1].usage, 3u);  // D3DDECLUSAGE_NORMAL
    LIFT_CHECK_EQ_U32(mesh.elements[1].usage_index, 0u);
    LIFT_CHECK_EQ_U32(mesh.elements[2].offset, 24u);
    LIFT_CHECK_EQ_U32(mesh.elements[2].type, 1u);   // D3DDECLTYPE_FLOAT2
    LIFT_CHECK_EQ_U32(mesh.elements[2].usage, 5u);  // D3DDECLUSAGE_TEXCOORD
    LIFT_CHECK_EQ_U32(mesh.elements[2].usage_index, 0u);
}

void checkSyntheticDocument(const lift::d3dx9x::Document& doc) {
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(doc.roots.size()), 1u);
    if (doc.roots.size() != 1) return;
    const lift::d3dx9x::Frame& root = doc.roots[0];
    LIFT_CHECK(root.name == "Root");
    for (int i = 0; i < 16; ++i) checkFloat(root.transform[i], kTransform[i], "Frame.transform[]");
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(root.children.size()), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(root.meshes.size()), 1u);
    if (root.meshes.size() != 1) return;
    const lift::d3dx9x::Mesh& mesh = root.meshes[0];

    LIFT_CHECK_EQ_U32(mesh.num_vertices, 4u);
    LIFT_CHECK_EQ_U32(mesh.num_faces, 2u);
    LIFT_CHECK_EQ_U32(mesh.stride, kExpectedStride);
    LIFT_CHECK_EQ_U32(mesh.fvf, kExpectedFvf);

    // 不变量：三个长度 / 索引上界 / 顶点字节数
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.indices.size()), mesh.num_faces * 3u);
    for (std::uint32_t index : mesh.indices) LIFT_CHECK(index < mesh.num_vertices);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.vertex_bytes.size()), mesh.num_vertices * mesh.stride);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.face_attrib.size()), mesh.num_faces);

    // 面索引逐值（测试自己写的两个三角形）
    const std::uint32_t expected_indices[6] = {0, 1, 2, 2, 1, 3};
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.indices.size()), 6u);
    if (mesh.indices.size() == 6) {
        for (std::size_t i = 0; i < 6; ++i) LIFT_CHECK_EQ_U32(mesh.indices[i], expected_indices[i]);
    }
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.face_attrib.size()), 2u);
    if (mesh.face_attrib.size() == 2) {
        LIFT_CHECK_EQ_U32(mesh.face_attrib[0], 0u);
        LIFT_CHECK_EQ_U32(mesh.face_attrib[1], 0u);
    }

    checkElements(mesh);

    // 顶点字节：测试写进去的 (位置, 法线, UV) 按 elements 的 offset 交错；本夹具里拆点后
    // 新顶点序号 i 恰好对应源顶点 i（面序 0,1,2 / 2,1,3 ⇒ 新点依次是 0,1,2,3）。
    if (mesh.vertex_bytes.size() == static_cast<std::size_t>(mesh.num_vertices) * mesh.stride) {
        for (std::uint32_t v = 0; v < mesh.num_vertices && v < 4; ++v) {
            const std::size_t base = static_cast<std::size_t>(v) * mesh.stride;
            for (int c = 0; c < 3; ++c) {
                float got = 0.0f;
                std::memcpy(&got, &mesh.vertex_bytes[base + static_cast<std::size_t>(c) * 4u], 4u);
                checkFloat(got, kPositions[v][c], "vertex_bytes position");
            }
            for (int c = 0; c < 3; ++c) {
                float got = 0.0f;
                std::memcpy(&got, &mesh.vertex_bytes[base + 12u + static_cast<std::size_t>(c) * 4u], 4u);
                checkFloat(got, kNormals[v][c], "vertex_bytes normal");
            }
            for (int c = 0; c < 2; ++c) {
                float got = 0.0f;
                std::memcpy(&got, &mesh.vertex_bytes[base + 24u + static_cast<std::size_t>(c) * 4u], 4u);
                checkFloat(got, kUvs[v][c], "vertex_bytes texcoord");
            }
        }
    }

    // 材质
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.materials.size()), 1u);
    if (mesh.materials.size() == 1) {
        const lift::d3dx9x::Material& material = mesh.materials[0];
        for (int c = 0; c < 4; ++c) checkFloat(material.diffuse[c], kDiffuse[c], "Material.diffuse");
        // `.x` 的 Material 没有 ambient 成员 ⇒ 契约是"ambient = diffuse"（见 d3dx9_x.h）。
        for (int c = 0; c < 4; ++c) checkFloat(material.ambient[c], kDiffuse[c], "Material.ambient");
        for (int c = 0; c < 3; ++c) checkFloat(material.specular[c], kSpecular[c], "Material.specular");
        checkFloat(material.specular[3], 1.0f, "Material.specular alpha");
        for (int c = 0; c < 3; ++c) checkFloat(material.emissive[c], kEmissive[c], "Material.emissive");
        checkFloat(material.power, kPower, "Material.power");
        LIFT_CHECK(material.texture == kTextureName);
    }
}

// =====================================================================================
// 用例
// =====================================================================================
void caseBin() {
    lift_test::g_current_case = "d3dx9-x/bin";
    const std::vector<std::uint8_t> stream = syntheticTokenStream();
    const std::vector<std::uint8_t> file = makeBin(stream);
    lift::d3dx9x::Document doc;
    std::string why;
    const bool ok = lift::d3dx9x::loadInMemory(file.data(), file.size(), &doc, &why);
    if (!ok) std::fprintf(stderr, "loadInMemory(bin) 失败：%s\n", why.c_str());
    LIFT_CHECK(ok);
    if (ok) checkSyntheticDocument(doc);
}

void caseBzip() {
    lift_test::g_current_case = "d3dx9-x/bzip";
    const std::vector<std::uint8_t> stream = syntheticTokenStream();
    std::vector<std::uint8_t> deflated;
    LIFT_CHECK(rawDeflate(stream, &deflated));
    const std::vector<std::uint8_t> file = makeBzip(stream, /*corrupt_signature=*/false);
    // 夹具自检：16 字节头 + u32 总长 + 4 字节块头 + "CK" + DEFLATE。
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(file.size()),
                      static_cast<std::uint32_t>(26u + deflated.size()));
    if (file.size() >= 20) {
        const std::uint32_t declared = static_cast<std::uint32_t>(file[16]) |
                                       (static_cast<std::uint32_t>(file[17]) << 8) |
                                       (static_cast<std::uint32_t>(file[18]) << 16) |
                                       (static_cast<std::uint32_t>(file[19]) << 24);
        LIFT_CHECK_EQ_U32(declared, static_cast<std::uint32_t>(16u + stream.size()));
    }
    lift::d3dx9x::Document doc;
    std::string why;
    const bool ok = lift::d3dx9x::loadInMemory(file.data(), file.size(), &doc, &why);
    if (!ok) std::fprintf(stderr, "loadInMemory(bzip) 失败：%s\n", why.c_str());
    LIFT_CHECK(ok);
    if (ok) checkSyntheticDocument(doc);
}

void caseBzipMultiBlock() {
    lift_test::g_current_case = "d3dx9-x/bzip-multiblock";
    const std::vector<std::uint8_t> stream = syntheticLargeTokenStream();
    // 先钉住"这份夹具真的需要多块"（否则这条用例退化成单块、续窗口机制没被测到）。
    LIFT_CHECK(stream.size() > 32768u);
    const std::vector<std::uint8_t> file = makeBzipMultiBlock(stream);
    lift::d3dx9x::Document doc;
    std::string why;
    const bool ok = lift::d3dx9x::loadInMemory(file.data(), file.size(), &doc, &why);
    if (!ok) std::fprintf(stderr, "loadInMemory(bzip-multiblock) 失败：%s\n", why.c_str());
    LIFT_CHECK(ok);
    if (!ok) return;
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(doc.roots.size()), 1u);
    if (doc.roots.size() != 1) return;
    const lift::d3dx9x::Frame& root = doc.roots[0];
    LIFT_CHECK(root.name == "Root");
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(root.meshes.size()), 1u);
    if (root.meshes.size() != 1) return;
    const lift::d3dx9x::Mesh& mesh = root.meshes[0];
    LIFT_CHECK_EQ_U32(mesh.num_faces, kLargeFaces);
    LIFT_CHECK_EQ_U32(mesh.num_vertices, kLargeVertices);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.indices.size()), kLargeFaces * 3u);
    for (std::uint32_t index : mesh.indices) LIFT_CHECK(index < mesh.num_vertices);
    LIFT_CHECK_EQ_U32(mesh.stride, kExpectedStride);
    LIFT_CHECK_EQ_U32(mesh.fvf, kExpectedFvf);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.vertex_bytes.size()), mesh.num_vertices * mesh.stride);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.face_attrib.size()), kLargeFaces);
    // `nFaceIndexes=1` 复刻到所有面（测试写的是索引 0）。
    for (std::uint32_t attrib : mesh.face_attrib) LIFT_CHECK_EQ_U32(attrib, 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.materials.size()), 1u);
    if (mesh.materials.size() == 1) LIFT_CHECK(mesh.materials[0].texture == kTextureName);
    // 第 0 个顶点的交错字节（位置 / 法线 / UV 与测试写的一致）
    if (mesh.vertex_bytes.size() >= mesh.stride) {
        const float expected[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.5f};
        for (int c = 0; c < 8; ++c) {
            float got = 0.0f;
            std::memcpy(&got, &mesh.vertex_bytes[static_cast<std::size_t>(c) * 4u], 4u);
            checkFloat(got, expected[c], "large vertex_bytes");
        }
    }
}

void expectFailure(const std::vector<std::uint8_t>& file, const char* what, std::string* why_out) {
    lift::d3dx9x::Document doc;
    std::string why;
    const bool ok = lift::d3dx9x::loadInMemory(file.empty() ? nullptr : file.data(), file.size(), &doc, &why);
    ++lift_test::g_checks;
    if (ok) {
        lift_test::failf(__FILE__, __LINE__, "%s：坏输入被接受了", what);
    }
    ++lift_test::g_checks;
    if (why.empty()) {
        lift_test::failf(__FILE__, __LINE__, "%s：失败但没有 why", what);
    }
    if (why_out != nullptr) *why_out = why;
    // 失败不产生半成品
    LIFT_CHECK(doc.roots.empty());
}

void expectWhy(const std::vector<std::uint8_t>& file, const char* what, const char* needle) {
    std::string why;
    expectFailure(file, what, &why);
    ++lift_test::g_checks;
    if (why.find(needle) == std::string::npos) {
        lift_test::failf(__FILE__, __LINE__, "%s：why 里没有 \"%s\"（实际：%s）", what, needle, why.c_str());
    }
}

void caseNegatives() {
    lift_test::g_current_case = "d3dx9-x/rejects";
    const std::vector<std::uint8_t> stream = syntheticTokenStream();

    // ① 短头
    {
        std::vector<std::uint8_t> file = {'x', 'o', 'f'};
        expectWhy(file, "短头", "16 字节");
    }
    // ② 坏魔数
    {
        std::vector<std::uint8_t> file = makeBin(stream);
        file[0] = 'X';
        expectWhy(file, "坏魔数", "魔数");
    }
    // ③ 声明总长不符（bzip：把 16 + 解压长 改大 1）
    {
        std::vector<std::uint8_t> file = makeBzip(stream, false);
        if (file.size() >= 20) {
            const std::uint32_t declared = static_cast<std::uint32_t>(file[16]) |
                                           (static_cast<std::uint32_t>(file[17]) << 8) |
                                           (static_cast<std::uint32_t>(file[18]) << 16) |
                                           (static_cast<std::uint32_t>(file[19]) << 24);
            const std::uint32_t bumped = declared + 1u;
            file[16] = static_cast<std::uint8_t>(bumped & 0xFFu);
            file[17] = static_cast<std::uint8_t>((bumped >> 8) & 0xFFu);
            file[18] = static_cast<std::uint8_t>((bumped >> 16) & 0xFFu);
            file[19] = static_cast<std::uint8_t>((bumped >> 24) & 0xFFu);
        }
        expectWhy(file, "声明总长不符", "声明总长");
    }
    // ④ 文本 .x
    {
        std::vector<std::uint8_t> file = makeHeader("txt ");
        file.push_back('\n');
        expectWhy(file, "txt", "文本 .x 不支持");
    }
    // ⑤ Skin 模板（不支持的模板定义 ⇒ 点名）
    {
        Blob b;
        templateBegin(b, "Skin", 0xE0);
        memberScalar(b, kTokDword, "nBones");
        templateEnd(b);
        expectWhy(makeBin(b.bytes), "Skin 模板", "Skin");
    }
    // ⑥ MSZip 块头不是 CK
    {
        std::vector<std::uint8_t> file = makeBzip(stream, /*corrupt_signature=*/true);
        expectWhy(file, "坏 CK", "CK");
    }
    // ⑦ token 流截断（只留模板 + 一个数据对象名，后面的 { ... } 没了）
    {
        std::vector<std::uint8_t> file = makeHeader("bin ");
        file.insert(file.end(), stream.begin(), stream.end());
        // 直接截到"数据对象名"之后：定位最后一个 'Root' 名字串（数据段从模板之后开始）。
        // 更简单也更稳：在完整文件末尾砍掉 1 字节 ⇒ 最后的 `}` token 不完整。
        file.pop_back();
        expectWhy(file, "截断 token", "截断");
    }
    // ⑧ 空指针
    {
        lift::d3dx9x::Document doc;
        std::string why;
        const bool ok = lift::d3dx9x::loadInMemory(nullptr, 0, &doc, &why);
        ++lift_test::g_checks;
        if (ok) lift_test::failf(__FILE__, __LINE__, "空指针被接受了");
        LIFT_CHECK(why.find("空指针") != std::string::npos);
        LIFT_CHECK(doc.roots.empty());
    }
}

bool readWholeFile(const char* path, std::vector<std::uint8_t>* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) return false;
    in.seekg(0, std::ios::beg);
    out->assign(static_cast<std::size_t>(size), 0u);
    in.read(reinterpret_cast<char*>(out->data()), size);
    return in.good() || in.eof();
}

void caseSample(const char* path) {
    lift_test::g_current_case = "d3dx9-x/sample";
    std::vector<std::uint8_t> file;
    if (!readWholeFile(path, &file)) {
        lift_test::failf(__FILE__, __LINE__, "读不到样本 %s", path);
        return;
    }
    std::printf("sample: %s（%zu 字节）\n", path, file.size());
    lift::d3dx9x::Document doc;
    std::string why;
    const bool ok = lift::d3dx9x::loadInMemory(file.data(), file.size(), &doc, &why);
    if (!ok) std::fprintf(stderr, "loadInMemory(sample) 失败：%s\n", why.c_str());
    LIFT_CHECK(ok);
    if (!ok) return;

    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(doc.roots.size()), 1u);
    if (doc.roots.size() != 1) return;
    const lift::d3dx9x::Frame& root = doc.roots[0];
    LIFT_CHECK(root.name == "Line001");
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(root.meshes.size()), 1u);
    if (root.meshes.size() != 1) return;
    const lift::d3dx9x::Mesh& mesh = root.meshes[0];
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.materials.size()), 1u);
    if (mesh.materials.size() == 1) LIFT_CHECK(mesh.materials[0].texture == "sakura1.BMP");
    // 资产是 XYZ|NORMAL|TEX1（contract §6.3：有 MeshNormals + MeshTextureCoords）⇒ 规范 FVF 必须是 0x112。
    LIFT_CHECK_EQ_U32(mesh.fvf, 0x112u);

    // 不变量（与合成用例同一组）
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.indices.size()), mesh.num_faces * 3u);
    for (std::uint32_t index : mesh.indices) LIFT_CHECK(index < mesh.num_vertices);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.vertex_bytes.size()), mesh.num_vertices * mesh.stride);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mesh.face_attrib.size()), mesh.num_faces);

    std::printf(
        "sample readings: frame=\"%s\" meshes=%u materials=%u texture=\"%s\" "
        "num_vertices=%u num_faces=%u stride=%u fvf=0x%03X indices=%u vertex_bytes=%u face_attrib=%u\n",
        root.name.c_str(), static_cast<unsigned>(root.meshes.size()),
        static_cast<unsigned>(mesh.materials.size()),
        mesh.materials.empty() ? "" : mesh.materials[0].texture.c_str(), mesh.num_vertices, mesh.num_faces,
        mesh.stride, mesh.fvf, static_cast<unsigned>(mesh.indices.size()),
        static_cast<unsigned>(mesh.vertex_bytes.size()), static_cast<unsigned>(mesh.face_attrib.size()));
    std::printf("sample transform[12..15] = %g %g %g %g\n", static_cast<double>(root.transform[12]),
                static_cast<double>(root.transform[13]), static_cast<double>(root.transform[14]),
                static_cast<double>(root.transform[15]));
}

}  // namespace

int main() {
    using namespace lift_test;
    caseBin();          // ① 合成 bin
    caseBzip();         // ② bzip 往返（单块）
    caseBzipMultiBlock();  // ②b 多块 MSZip（32 KiB 窗口续用）
    caseNegatives();    // ③ 反例矩阵

    const char* sample = std::getenv("LIFT_D3DX_X_SAMPLE");
    if (sample == nullptr || *sample == '\0') {
        // ★ 只跳过"真资产段"：合成断言已经跑完 ⇒ 这里必须走 finish（Passed），⛔ 不是 LIFT_SKIP(77)。
        std::printf("sample 未设置（LIFT_D3DX_X_SAMPLE），跳过真资产段；合成用例 ①②③ 已跑\n");
        return finish("d3dx9-x");
    }
    caseSample(sample);  // ④ 真实 SAKURA1.X
    return finish("d3dx9-x");
}
