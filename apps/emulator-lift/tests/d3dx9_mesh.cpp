// emulator-lift · `D3DXLoadMeshHierarchyFromXInMemory` 的**守卫**（CTest `d3dx9/mesh-hierarchy`，pure）
//
// ★ 判据（红了意味着什么）：
//   ① 合成 binary `.x`（测试**自己写 token 流**：`Root`（带 mesh）+ 子帧 `Child` + 第二根
//      `Sibling` 共 3 帧 + 4 顶点 / 2 三角（逐面法线索引）+ 4 组纹理坐标 + 1 材料 `t.bmp`）
//      经导出 shim 加载：
//      · 返回 S_OK；`*ppAnimController == 0`；`*ppFrameHierarchy == Root 的预分配帧 EA`；
//      · guest `CreateFrame` 恰好 3 次、Name 按前序 == Root / Child / Sibling（在回调里当场
//        拷进测试缓冲 —— loader 按契约在回调返回后释放临时串）；
//      · `Root+0x04` 的 16 个 float == 文件里的 FrameTransformMatrix；
//        `Root+0x48==Sibling`、`Root+0x4C==Child`；`frame+0x44 != 0`（container 链）；
//      · `frame+0x00` 是 guest 写进去的 **Name 指针**（loader ⛔ 不写）；
//      · container `+0x20 == 0`；回调收到的 `D3DXMESHDATA.Type==1`、`pMesh!=0`；
//        `NumMaterials==1`；`pMaterials[0].pTextureFilename=="t.bmp"`。
//   ② 经 **guest 调用** `ID3DXMesh`：`+0x18 GetFVF==0x112`、`+0x14 GetNumVertices==4`、
//      `+0x10 GetNumFaces==2`、`+0x20 GetNumBytesPerVertex==32`、`+0x24 GetOptions==0x220`；
//      `+0x3C LockVertexBuffer` 拿到的 4*stride 字节 == 测试写进 `.x` 的源顶点（位置/法线/UV 交错）；
//      `+0x40 UnlockVertexBuffer`；`+0x44 LockIndexBuffer` 拿到的 `num_faces*3*2` 字节（INDEX16）
//      == 测试写进 `.x` 的 `faceVertexIndices` 逐字节；`+0x48 UnlockIndexBuffer`；
//      `+0x34/0x38 GetVertexBuffer/GetIndexBuffer` 非 0；
//      `+0x1C GetDeclaration` 的声明与 FVF 形态一致（含 D3DDECL_END）。
//   ③ 反例：坏 magic ⇒ **负数**、`CreateFrame` 调用 **0 次**、`*ppFrameHierarchy/*ppAnimController`
//      保持哨兵；`fvf==0` 的输入（9 套纹理坐标 > 上限 8）⇒ 负数 + stderr **点名 FVF**（响亮拒绝）。
//   ④ 未实现槽（`+0x58 GenerateAdjacency`）从 guest 真调一次 ⇒ `StopReason::Trap` +
//      `stop_why=="unimplemented COM vtable slot"` + 出参未被写；stub 名带 iface + 偏移 +
//      `GenerateAdjacency`，`fn == &comUnsupported`（⛔ 不野跳、⛔ 不静默返回 0）。
//   ⑤ ABI 边界（哨兵）：guest 桩在回调里先写 `frame+0x00`（Name 指针）/
//      `frame+0x50..0x5C` / `container+0x04..0x1C`；loader 返回后这些值必须**原样**
//      （loader 只许写 `frame+0x04/0x44/0x48/0x4C` 与 `container+0x20`）。
//   ⑥ `+0x00 QueryInterface`：经 guest 用 `IID_ID3DXBaseMesh` ⇒ `S_OK` + `*ppv==mesh` + AddRef；
//      随手一个 GUID ⇒ `E_NOINTERFACE(0x80004002)` + `*ppv==NULL` + 不加引用。
//   ⑦ vtable 上界：`+0x70 SetAttributeTable` 是真实实现；接口外 `+0x74` 是哨兵 stub
//      （`fn == &comUnsupported`、名带 `+0x74`），从 guest 真调 ⇒ `Trap` +
//      `stop_why=="unimplemented COM vtable slot"` + 传进去的出参未被写。
//   ⑧ `D3DXFrameFind`（真实导出，2 参 stdcall）沿 **guest** 帧树 (`+0x00 Name` 指针 /
//      `+0x4C` 子 / `+0x48` 兄弟) 先序查找：命中 root/child/sibling 各返回对应 EA；未命中
//      返回 NULL 且不停机；精确 strcmp（大小写/前缀不算）；重复名取先序第一个（本实现写死，
//      真 DLL 未对拍 ⇒ 待核）；空串 / NULL / 未提交 name、NULL root、子环超深度 ⇒
//      `Trap` + `stop_why=="invalid D3DX frame tree"`（⛔ 不静默返回 NULL）。
//   ⑨（可选，`LIFT_D3DX_X_SAMPLE=<path>`）真实 `SAKURA1.X`：帧 `Line001` / 1 材料 / 纹理
//      `sakura1.BMP` / 96 顶点 / 92 面 / FVF 0x112。★ 只有**这一段**可跳过：未设 env ⇒ 打印一行并走
//      `finish()` 正常返回 0（合成段照跑、CTest 记 **Passed**）；设了 env 而样本断言失败 ⇒ 非 0。
//   ⑩ `CloneMeshFVF` 的**加 NORMAL 加宽** + `D3DXComputeNormals`（P2）：
//      合成**无 MeshNormals** 的 `.x`（FVF 0x102 = XYZ|TEX1、stride 20）⇒ guest 依次
//      `GetFVF → CloneMeshFVF(options, 0x112)` → `D3DXComputeNormals(clone, 0)`；
//      · 克隆：`GetFVF==0x112`、`GetNumBytesPerVertex==32`、源 mesh 仍是 0x102/20（⛔ 不改源）；
//        `LockVertexBuffer` 逐字节：POSITION@0 / **NORMAL@12 全 0**（ComputeNormals 之前）/ TEXCOORD@24；
//      · 法线：平面四边形（绕序 ⇒ 每个顶点 +Z）；折面片（两个**面积不同**的面共享顶点 ⇒
//        平均法线 `normalize((0,0,1)+(0,-1,0))`，钉住"面法线先归一化 ⇒ 等权、⛔ 不是面积加权"）。
//        ★ 符号是本线的选择：逐面 `cross(p1-p0, p2-p0)`、LH + 默认 CW 前向（真 DLL 未对拍，
//        `residual-api/3d-gap.md` §6 #2 待核）—— 换叉乘顺序 / 换绕序 / 换成面积加权都会让这两条红；
//      · 负控：不是"加 NORMAL"的异 FVF 克隆仍 loud trap（点名两个 FVF）；
//        `D3DXComputeNormals` 直接作用在无 NORMAL 的 mesh ⇒ `D3DXERR_INVALIDDATA` + warn 点名；
//        退化面（面索引重复）⇒ 同一失败码 + warn 点名面号；`pAdjacency != 0` ⇒ 只 warn 记偏差、
//        结果仍是 S_OK（⛔ 不静默使用 adjacency）。
//
// ★ 所有 `ID3DXMesh` / `Id3DXAllocateHierarchy` 的调用都从 **guest 代码**发起（真机器码）；断言用
//   测试自己写进去的数据，⛔ 不拿实现输出当期望值。
// ★ `GetVertexBuffer/GetIndexBuffer` 的引用语义：SDK 页（ID3DXBaseMesh::GetVertexBuffer）**没有**
//   AddRef 的要求，D3DX 的 `Get*Buffer` 是借出内部指针 ⇒ 本实现不 AddRef。下面按"两次 Get 同一 EA、
//   引用数不变；对返回对象做一次 AddRef/Release 后回到 1；Release mesh 后缓冲一起回收"判（没有多余
//   引用泄漏）。⚠ 这是**待核**项（真 DLL 未直接观察），见交付报告。
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "core/com.h"
#include "win32-obj/d3d9.h"
#include "win32-obj/d3dx9_mesh.h"
#include "interp/machine.h"
#include "win32-shim/register.h"

namespace {

// =====================================================================================
// 夹具地址（与 `tests/d3dx9.cpp` 同一种布局）
// =====================================================================================
constexpr std::uint32_t kCodeBase = 0x00401000u;
constexpr std::uint32_t kCodeStride = 0x1000u;
constexpr std::uint32_t kDataBase = 0x00420000u;
constexpr std::uint32_t kDataStride = 0x1000u;
constexpr std::uint32_t kStubPage = 0x7FF80000u;
constexpr std::uint32_t kStubSlots = 0x1000u;
constexpr std::uint32_t kProcDirect3DCreate9 = 0x7FF81000u;
constexpr std::uint32_t kProcLoadMesh = 0x7FF81020u;
constexpr std::uint32_t kProcFrameFind = 0x7FF81040u;
constexpr std::uint32_t kProcComputeNormals = 0x7FF81060u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;
constexpr std::uint32_t kFixtureHeapBytes = 0x00100000u;
constexpr std::uint32_t kDeadBeef = 0xDEADBEEFu;
constexpr std::uint32_t kENoInterface = 0x80004002u;  // E_NOINTERFACE（winerror.h）

// IID_ID3DXBaseMesh = {7ED943DD-52E8-40B5-A8D8-76685C406330} /
// IID_ID3DXMesh     = {4020E5C2-1403-4929-883F-E2E849FAC195}（SDK d3dx9mesh.h:27-28 的 DEFINE_GUID）。
// ★ 测试**独立**抄一份（⛔ 不引用实现里的常量）：QI 的 GUID 表写错时这里当场红。
constexpr std::uint8_t kIidBaseMesh[16] = {0xDD, 0x43, 0xD9, 0x7E, 0xE8, 0x52, 0xB5, 0x40,
                                           0xA8, 0xD8, 0x76, 0x68, 0x5C, 0x40, 0x63, 0x30};
constexpr std::uint8_t kIidMesh[16] = {0xC2, 0xE5, 0x20, 0x40, 0x03, 0x14, 0x29, 0x49,
                                       0x88, 0x3F, 0xE2, 0xE8, 0x49, 0xFA, 0xC1, 0x95};
// 随手一个 16 字节 GUID（不是上面两个、也不是 IUnknown）。
constexpr std::uint8_t kJunkGuid[16] = {0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
                                        0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};

// 测试自己写进 `.x` 的数据（期望值全部从这里来）。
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
const char* const kFrameName = "Root";
const char* const kChildFrameName = "Child";
const char* const kSiblingFrameName = "Sibling";

constexpr std::uint32_t kExpectedFvf = 0x112u;  // D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1
constexpr std::uint32_t kExpectedStride = 12u + 12u + 8u;
constexpr std::uint32_t kExpectedOptions = 0x220u;  // D3DXMESH_VB_MANAGED | D3DXMESH_IB_MANAGED

// ⑩ 的夹具：**无 MeshNormals** 的 `.x` ⇒ 源 FVF = XYZ|TEX1 = 0x102、stride = 12 + 8 = 20；
// 加宽后 = 源|NORMAL = 0x112、stride = 12 + 12 + 8 = 32（NORMAL 插在 POSITION 之后、TEXCOORD 之前）。
constexpr std::uint32_t kNoNormalFvf = 0x102u;
constexpr std::uint32_t kNoNormalStride = 12u + 8u;
constexpr std::uint32_t kWidenedFvf = 0x112u;
constexpr std::uint32_t kWidenedStride = 12u + 12u + 8u;
constexpr std::uint32_t kWidenedNormalOffset = 12u;
constexpr std::uint32_t kWidenedUvOffset = 24u;
constexpr std::uint32_t kMeshInvalidData = 0x88760B59u;  // D3DXERR_INVALIDDATA

// 平面四边形：v0(0,0) v1(1,0) v2(1,1) v3(0,1)，两面 {0,1,2} / {0,2,3}。
// 按本线的 `cross(p1-p0, p2-p0)` 两个面法线都是 **+Z**（换顺序 / 换绕序 ⇒ 符号变）。
constexpr float kQuadPositions[4][3] = {
    {0.0f, 0.0f, 0.0f},
    {1.0f, 0.0f, 0.0f},
    {1.0f, 1.0f, 0.0f},
    {0.0f, 1.0f, 0.0f},
};
constexpr std::uint32_t kQuadFaces[2][3] = {{0, 1, 2}, {0, 2, 3}};

// 折面片：v0/v1 被两个面共享，两个面**不共面且面积不同** —— 共享顶点的期望值同时钉住
// "两面平均"与"**等权**平均（先归一化面法线，⛔ 不是面积加权）"。
// 面 {0,1,2}（XY 平面，面积 1/2）⇒ cross((1,0,0),(0,1,0)) = +Z（长度 1）；
// 面 {0,1,3}（XZ 平面，v3=(0,0,2) ⇒ 面积 1）⇒ cross((1,0,0),(0,0,2)) = (0,-2,0) ⇒ 归一化后 -Y。
// ⇒ 等权平均：v0/v1 = normalize((0,0,1)+(0,-1,0)) = (0, -1/√2, +1/√2)；v2 = +Z；v3 = -Y。
// ⚠ 面积加权会得到 normalize((0,0,1)+(0,-2,0)) = (0,-2/√5,+1/√5) ⇒ 两条期望可区分。
constexpr float kFoldPositions[4][3] = {
    {0.0f, 0.0f, 0.0f},
    {1.0f, 0.0f, 0.0f},
    {0.0f, 1.0f, 0.0f},
    {0.0f, 0.0f, 2.0f},
};
constexpr std::uint32_t kFoldFaces[2][3] = {{0, 1, 2}, {0, 1, 3}};
constexpr float kInvSqrt2 = 0.70710678118f;

// =====================================================================================
// 最小 x86 汇编器（只覆盖本文件用到的指令；相对位移一律按实际 EA 算）
// =====================================================================================
struct Asm {
    std::uint32_t base = kCodeBase;
    std::vector<std::uint8_t> b;

    explicit Asm(std::uint32_t at = kCodeBase) : base(at) {}
    std::uint32_t ea() const { return base + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    }
    void pushImm(std::uint32_t v) {
        u8(0x68);
        u32(v);
    }
    void callRel(std::uint32_t target) {
        const std::uint32_t at = ea();
        u8(0xE8);
        u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(target) -
                                       static_cast<std::int32_t>(at + 5u)));
    }
    void callMemEaxDisp8(std::uint8_t d) {
        u8(0xFF);
        u8(0x50);
        u8(d);
    }
    void movEaxImm(std::uint32_t v) {
        u8(0xB8);
        u32(v);
    }
    void movEdxImm(std::uint32_t v) {
        u8(0xBA);
        u32(v);
    }
    // `mov eax, [disp32]`（A1）
    void movEaxMem(std::uint32_t ea) {
        u8(0xA1);
        u32(ea);
    }
    // `mov edx, [disp32]`（8B 15）
    void movEdxMem(std::uint32_t ea) {
        u8(0x8B);
        u8(0x15);
        u32(ea);
    }
    // `mov [disp32], edx`（89 15）
    void movMemEdx(std::uint32_t ea) {
        u8(0x89);
        u8(0x15);
        u32(ea);
    }
    void movEdxEax() {
        u8(0x8B);
        u8(0xD0);
    }
    // `mov edx, [edx+eax*4]`（8B 14 82）
    void movEdxMemEdxEax4() {
        u8(0x8B);
        u8(0x14);
        u8(0x82);
    }
    // `mov [eax], edx`（89 10）
    void movMemEaxEdx() {
        u8(0x89);
        u8(0x10);
    }
    // `shl eax, imm8`（C1 E0 imm8）
    void shlEaxImm8(std::uint8_t n) {
        u8(0xC1);
        u8(0xE0);
        u8(n);
    }
    // `add eax, imm32`（05 imm32）
    void addEaxImm(std::uint32_t v) {
        u8(0x05);
        u32(v);
    }
    // `mov ecx, [disp32]`（8B 0D）
    void movEcxMem(std::uint32_t ea) {
        u8(0x8B);
        u8(0x0D);
        u32(ea);
    }
    // `shl ecx, imm8`（C1 E1 imm8）
    void shlEcxImm8(std::uint8_t n) {
        u8(0xC1);
        u8(0xE1);
        u8(n);
    }
    // `add ecx, imm32`（81 C1 imm32）
    void addEcxImm(std::uint32_t v) {
        u8(0x81);
        u8(0xC1);
        u32(v);
    }
    // `mov [edx], ecx`（89 0A）
    void movMemEdxEcx() {
        u8(0x89);
        u8(0x0A);
    }
    void movEcxEspDisp8(std::uint8_t d) {
        u8(0x8B);
        u8(0x4C);
        u8(0x24);
        u8(d);
    }
    void movEaxEspDisp8(std::uint8_t d) {
        u8(0x8B);
        u8(0x44);
        u8(0x24);
        u8(d);
    }
    void movEcxEaxDisp8(std::uint8_t d) {
        u8(0x8B);
        u8(0x48);
        u8(d);
    }
    void movEaxEaxDisp8(std::uint8_t d) {
        u8(0x8B);
        u8(0x40);
        u8(d);
    }
    void movEcxEax() {
        u8(0x8B);
        u8(0x08);
    }
    void pushEax() { u8(0x50); }
    void callMemEcxDisp8(std::uint8_t d) {
        u8(0xFF);
        u8(0x51);
        u8(d);
    }
    void movMemEcx(std::uint32_t ea) {
        u8(0x89);
        u8(0x0D);
        u32(ea);
    }
    void movMemEax(std::uint32_t ea) {
        u8(0xA3);
        u32(ea);
    }
    // `mov dword ptr [eax], imm32`（eax 里是指针）
    void movMemEaxImm(std::uint32_t v) {
        u8(0xC7);
        u8(0x00);
        u32(v);
    }
    // `mov dword ptr [eax+disp8], imm32`（eax 里是指针；ABI 边界哨兵用）
    void movMemEaxDispImm8(std::uint8_t d, std::uint32_t v) {
        u8(0xC7);
        u8(0x40);
        u8(d);
        u32(v);
    }
    void incMem(std::uint32_t ea) {
        u8(0xFF);
        u8(0x05);
        u32(ea);
    }
    void xorEaxEax() {
        u8(0x31);
        u8(0xC0);
    }
    void ret() { u8(0xC3); }
    void retImm16(std::uint16_t n) {
        u8(0xC2);
        u8(static_cast<std::uint8_t>(n & 0xFFu));
        u8(static_cast<std::uint8_t>(n >> 8));
    }
    // ecx = 源串、edx = 目标；连同 NUL 一起拷贝（guest 侧真机器码，⛔ 不读宿主指针）。
    void copyCStringEcxToEdx() {
        const std::uint32_t loop = ea();
        u8(0x8A);  // mov al,[ecx]
        u8(0x01);
        u8(0x88);  // mov [edx],al
        u8(0x02);
        u8(0x41);  // inc ecx
        u8(0x42);  // inc edx
        u8(0x84);  // test al,al
        u8(0xC0);
        u8(0x75);  // jnz loop
        const std::uint32_t rel_pos = ea();
        u8(static_cast<std::uint8_t>(static_cast<std::int32_t>(loop) -
                                     static_cast<std::int32_t>(rel_pos + 1u)));
    }
};

// =====================================================================================
// 二进制 `.x` 的构造器（测试**自己写 token 流**；与 `tests/d3dx9_x.cpp` 同形但独立一份）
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
        u16(kTokSemicolon);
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
    b.u16(0x03);  // TOKEN_INTEGER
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

// `uv_sets`：写几套 MeshTextureCoords（1 = 正常资产；9 = 触发解析器的 "fvf==0" 拒绝档）。
std::vector<std::uint8_t> syntheticTokenStream(int uv_sets) {
    Blob b;
    writeTemplates(b);
    objectBegin(b, "Frame", kFrameName);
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
            for (int set = 0; set < uv_sets; ++set) {
                objectBegin(b, "MeshTextureCoords", nullptr);
                b.oneInt(4);
                for (int i = 0; i < 4; ++i) b.floatList(kUvs[i], 2);
                objectEnd(b);
            }
            objectBegin(b, "MeshMaterialList", nullptr);
            b.oneInt(1);  // nMaterials
            b.oneInt(2);  // nFaceIndexes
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
        // ★ 合成层级至少要有"根 + 子 + 兄弟"三档（`d3dx9/mesh-hierarchy · frame-find` 的夹具）：
        //   子帧嵌在 Root 里 ⇒ `Root+0x4C`；第二个顶层 Frame ⇒ `Root+0x48`（loader 用 last_root 串根）。
        objectBegin(b, "Frame", kChildFrameName);
        objectEnd(b);
    }
    objectEnd(b);
    objectBegin(b, "Frame", kSiblingFrameName);
    objectEnd(b);
    return b.bytes;
}

// `bin ` 容器 = 16 字节头 + token 流（⛔ 不压缩：压缩容器已由 `d3dx9/x-parse` 覆盖）。
std::vector<std::uint8_t> makeBin(const std::vector<std::uint8_t>& stream) {
    Blob b;
    b.raw("xof 0303", 8);
    b.raw("bin ", 4);
    b.raw("0032", 4);
    b.raw(stream.data(), stream.size());
    return b.bytes;
}

// ⑩ 的夹具：**不带 MeshNormals** 的合成 `.x`（1 帧 / 1 mesh / 1 套纹理坐标 / 1 材料）。
// ★ 解析器按"有无法线"给出 FVF = 0x102（XYZ|TEX1）⇒ 这正是游戏 `sub_47A250` 走
//   `CloneMeshFVF(fvf|NORMAL)` + `D3DXComputeNormals` 的那条分支。
std::vector<std::uint8_t> syntheticNoNormalMesh(const float positions[4][3],
                                                const std::uint32_t faces[2][3], int face_count) {
    Blob b;
    writeTemplates(b);
    objectBegin(b, "Frame", "Normless");
    {
        objectBegin(b, "FrameTransformMatrix", nullptr);
        b.floatList(kTransform, 16);
        objectEnd(b);
        objectBegin(b, "Mesh", nullptr);
        b.oneInt(4);
        for (int i = 0; i < 4; ++i) writeInlineVector(b, positions[i]);
        b.oneInt(static_cast<std::uint32_t>(face_count));
        for (int i = 0; i < face_count; ++i) writeInlineMeshFace(b, faces[i]);
        {
            objectBegin(b, "MeshTextureCoords", nullptr);
            b.oneInt(4);
            for (int i = 0; i < 4; ++i) b.floatList(kUvs[i], 2);
            objectEnd(b);
            objectBegin(b, "MeshMaterialList", nullptr);
            b.oneInt(1);  // nMaterials
            b.oneInt(static_cast<std::uint32_t>(face_count));
            std::vector<std::uint32_t> faces_attrib(static_cast<std::size_t>(face_count), 0u);
            b.intList(faces_attrib.data(), faces_attrib.size());
            {
                objectBegin(b, "Material", nullptr);
                writeInlineColorRGBA(b, kDiffuse);
                b.oneFloat(kPower);
                writeInlineColorRGB(b, kSpecular);
                writeInlineColorRGB(b, kEmissive);
                {
                    // ★ 必须带纹理名：Harness 的 CreateMeshContainer 会从 pTextureFilename 拷串
                    //   （游戏回调的形状）；缺失 ⇒ 指针为 0，guest 桩会读 0。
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

// =====================================================================================
// stderr 捕获（**只**用于"响亮拒绝必须点名"这一条判据：拒绝路径对 guest 的唯一消息面就是日志）
// =====================================================================================
struct StderrCapture {
    std::FILE* tmp = nullptr;
    int saved = -1;

    bool begin() {
        std::fflush(stderr);
        tmp = std::tmpfile();
        if (!tmp) return false;
#if defined(_WIN32)
        saved = _dup(_fileno(stderr));
        if (saved < 0) return false;
        if (_dup2(_fileno(tmp), _fileno(stderr)) < 0) return false;
#else
        saved = dup(fileno(stderr));
        if (saved < 0) return false;
        if (dup2(fileno(tmp), fileno(stderr)) < 0) return false;
#endif
        return true;
    }

    std::string end() {
        std::fflush(stderr);
#if defined(_WIN32)
        if (saved >= 0) _dup2(saved, _fileno(stderr));
        if (saved >= 0) _close(saved);
#else
        if (saved >= 0) dup2(saved, fileno(stderr));
        if (saved >= 0) close(saved);
#endif
        saved = -1;
        std::string text;
        if (!tmp) return text;
        std::rewind(tmp);
        char buf[4096];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), tmp)) > 0) text.append(buf, n);
        std::fclose(tmp);
        tmp = nullptr;
        return text;
    }
};

// =====================================================================================
// 夹具
// =====================================================================================
struct Fixture {
    lift::Machine m;
    std::string err;
    std::uint32_t code_ea = kCodeBase;
    std::uint32_t data_ea = kDataBase;

    bool boot() {
        if (!m.initBare(&err)) return false;
        if (!m.prepareStack(&err)) return false;
        if (!m.heap().init(&m.mem(), m.layout().heap_base, kFixtureHeapBytes)) return false;
        m.shims().configureStubPage(kStubPage, kStubSlots);
        lift::registerD3D9Shims(m.shims());
        lift::registerD3DX9Shims(m.shims());
        // ★ 派生缺口（**改前** `D3DXFrameFind` 只在这里以 `addUnimplemented` 出现 ⇒ 本夹具必须
        //   注册它，改前的红才落在"未实现导入"而不是"找不到 def"）。实现后 sync 会删掉那一行，
        //   本调用仍保留（`Direct3DCreate9Ex` / `D3DXComputeNormals` 仍是显式缺口）。
        lift::registerImportGaps(m.shims());
        if (!fixStub("d3d9", "Direct3DCreate9", kProcDirect3DCreate9)) return false;
        if (!fixStub("d3dx9_43", "D3DXLoadMeshHierarchyFromXInMemory", kProcLoadMesh)) return false;
        // ★ 改前 `D3DXFrameFind` 在生成件里是 `addUnimplemented`（也有可 fix 的 def）⇒ 同一行
        //   在实现前后都成立：改前调用它会停在 `stop_why=="unimplemented import"`。
        if (!fixStub("d3dx9_43", "D3DXFrameFind", kProcFrameFind)) return false;
        // ★ 同上：`D3DXComputeNormals` 改前是生成件里的 `addUnimplemented`，P2 之后由
        //   `registerD3DX9MeshShims` 注册 ⇒ 这一行在实现前后都成立。
        if (!fixStub("d3dx9_43", "D3DXComputeNormals", kProcComputeNormals)) return false;
        return true;
    }

    bool fixStub(const char* module, const char* name, std::uint32_t ea) {
        lift::ShimDef* d = m.shims().findMutable(module, name);
        if (!d) return false;
        d->stub_ea = ea;
        m.cache().installShim(ea, d->id);
        return true;
    }

    std::uint32_t placeData(const void* p, std::size_t n) {
        const std::uint32_t ea = data_ea;
        const std::uint32_t aligned = (static_cast<std::uint32_t>(n) + 15u) & ~15u;
        if (!m.placeData(ea, p, n, &err)) return 0;
        data_ea += (aligned < kDataStride) ? aligned : kDataStride;
        return ea;
    }
    std::uint32_t placeU32(std::uint32_t v) { return placeData(&v, 4); }
    std::uint32_t placeZero(std::size_t n) {
        const std::vector<std::uint8_t> z(n, 0u);
        return placeData(z.data(), z.size());
    }
    std::uint32_t placeBytes(const std::vector<std::uint8_t>& v) { return placeData(v.data(), v.size()); }

    std::uint32_t placeCode(Asm& a) {
        const std::uint32_t ea = code_ea;
        if (!m.placeCode(ea, a.b.data(), a.b.size(), &err)) return 0;
        code_ea += kCodeStride;
        return ea;
    }

    std::uint32_t runAsmRaw(Asm& a, lift::RunResult* out) {
        const std::uint32_t ea = code_ea;
        if (!m.placeCode(ea, a.b.data(), a.b.size(), &err)) return 0;
        code_ea += kCodeStride;
        m.cpu().eip = ea;
        m.cpu().esp() = m.layout().stack_top - 4u;
        m.mem().wr32(m.cpu().esp(), kSentinel);
        m.cpu().running = true;
        lift::RunOptions o;
        o.until_ea = kSentinel;
        o.max_insns = 200000;
        const lift::RunResult r = m.run(o);
        if (out) *out = r;
        if (r.reason == lift::StopReason::UntilEa) return m.cpu().eax();
        return r.reason == lift::StopReason::Stopped || r.reason == lift::StopReason::Unimplemented ||
                       r.reason == lift::StopReason::Trap || r.reason == lift::StopReason::ResourceExhausted
                   ? m.cpu().eax()
                   : 0;
    }
    std::uint32_t runAsm(Asm& a) { return runAsmRaw(a, nullptr); }

    // guest 侧的 COM 调用：`mov eax,[vtbl]; push args…; push obj; call [eax+off]`
    std::uint32_t method(std::uint32_t obj, std::uint32_t offset, const std::vector<std::uint32_t>& args) {
        lift::RunResult r;
        return methodRaw(obj, offset, args, &r);
    }
    // 同上，但把 RunResult 交出来（判"机器有没有 trap"）。
    std::uint32_t methodRaw(std::uint32_t obj, std::uint32_t offset, const std::vector<std::uint32_t>& args,
                            lift::RunResult* out) {
        const std::uint32_t vtbl = m.mem().rd32(obj);
        Asm a(code_ea);
        a.movEaxImm(vtbl);
        for (std::size_t i = args.size(); i > 0; --i) a.pushImm(args[i - 1]);
        a.pushImm(obj);
        if (offset <= 0x7Fu) {
            a.callMemEaxDisp8(static_cast<std::uint8_t>(offset));
        } else {
            // 本文件只用到 ≤0x7F 的槽；越界 = 测试写错（⛔ 不静默）
            lift_test::failf(__FILE__, __LINE__, "method offset 0x%X > 0x7F（夹具不支持）",
                             static_cast<unsigned>(offset));
            return 0;
        }
        a.ret();
        return runAsmRaw(a, out);
    }

    std::uint32_t createDirect3D() {
        Asm a(code_ea);
        a.pushImm(lift::d3d9::kSdkVersion);
        a.callRel(kProcDirect3DCreate9);
        a.ret();
        return runAsm(a);
    }

    std::uint32_t createDevice(std::uint32_t d3d9_obj) {
        std::vector<std::uint8_t> pp(lift::d3d9::kPresentParamsBytes, 0u);
        auto wr = [&pp](std::uint32_t off, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                pp[off + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
        };
        wr(lift::d3d9::kPpBackBufferWidth, 64u);
        wr(lift::d3d9::kPpBackBufferHeight, 64u);
        wr(lift::d3d9::kPpBackBufferFormat, lift::d3d9::kFmtX8R8G8B8);
        wr(lift::d3d9::kPpBackBufferCount, 1u);
        wr(lift::d3d9::kPpSwapEffect, 1u);
        wr(lift::d3d9::kPpHDeviceWindow, 0x00001234u);
        wr(lift::d3d9::kPpWindowed, 1u);
        wr(lift::d3d9::kPpAutoDepthStencilFormat, 75u);
        wr(lift::d3d9::kPpPresentationInterval, 0x80000000u);
        const std::uint32_t pp_ea = placeBytes(pp);
        const std::uint32_t out_ea = placeU32(0u);
        const std::uint32_t hr = method(d3d9_obj, 0x40u, {0u, 1u, 0x00001234u, 0x44u, pp_ea, out_ea});
        if (hr != lift::d3d9::kOk) return 0;
        return m.mem().rd32(out_ea);
    }
};

// =====================================================================================
// Harness：guest 的 4 槽 ID3DXAllocateHierarchy + 设备 + 记录槽
// =====================================================================================
struct Harness {
    Fixture f;
    std::uint32_t device = 0;
    std::uint32_t alloc_obj = 0;
    std::uint32_t alloc_vtable = 0;

    std::uint32_t frame_ea = 0;          // Root：0xA0，测试预分配并清零
    std::uint32_t child_frame_ea = 0;    // Root 的 +0x4C 子帧
    std::uint32_t sibling_frame_ea = 0;  // 第二个顶层 Frame（Root 的 +0x48 兄弟）
    std::uint32_t frames_table = 0;      // DWORD[3] = {Root, Child, Sibling}（CreateFrame 按下标取）
    std::uint32_t container_ea = 0;  // 0x58，测试预分配并清零
    std::uint32_t counters = 0;      // [0]=CreateFrame,[4]=CreateMeshContainer,[8]=DestroyFrame,[12]=DestroyMeshContainer
    std::uint32_t name_scratch = 0;  // CreateFrame 的 Name 串（每帧一份，32 B；下标 = 调用次序）
    std::uint32_t rec = 0;           // [0]=Name,[4]=pMeshData,[8]=pMaterials,[12]=NumMaterials
    std::uint32_t md_scratch = 0;    // [0]=MeshData.Type,[4]=pMesh
    std::uint32_t tex_scratch = 0;   // pMaterials[0].pTextureFilename（回调里拷走，32 B）
    std::uint32_t pp_frame = 0;
    std::uint32_t pp_anim = 0;
    std::uint32_t load_data = 0;  // 当前 `.x` blob

    bool up() {
        if (!f.boot()) return false;
        const std::uint32_t d3d9 = f.createDirect3D();
        if (d3d9 == 0) return false;
        device = f.createDevice(d3d9);
        if (device == 0) return false;

        frame_ea = f.placeZero(0xA0u);
        child_frame_ea = f.placeZero(0xA0u);
        sibling_frame_ea = f.placeZero(0xA0u);
        container_ea = f.placeZero(0x58u);
        counters = f.placeZero(16u);
        name_scratch = f.placeZero(3u * 32u);
        rec = f.placeZero(20u);
        md_scratch = f.placeZero(8u);
        tex_scratch = f.placeZero(32u);
        pp_frame = f.placeU32(kDeadBeef);
        pp_anim = f.placeU32(kDeadBeef);
        if (frame_ea == 0 || child_frame_ea == 0 || sibling_frame_ea == 0 || container_ea == 0 ||
            counters == 0 || name_scratch == 0 || rec == 0 || md_scratch == 0 || tex_scratch == 0 ||
            pp_frame == 0 || pp_anim == 0)
            return false;
        const std::uint32_t frames[3] = {frame_ea, child_frame_ea, sibling_frame_ea};
        frames_table = f.placeData(frames, sizeof(frames));
        if (frames_table == 0) return false;

        // ---- CreateFrame(this, Name, ppNewFrame)：记录 Name 串 + 调用计数，按调用次序取预分配帧 ----
        // ★ 桩按**真实 guest 语义**把 Name 的 guest 自有副本指针写进 `frame+0x00`
        //   （游戏的 CreateFrame 是 new char[] + strcpy 再存指针；loader 自己 ⛔ 不写 Name）。
        //   名字同时拷进 `name_scratch[调用下标]` 供测试逐次断言。
        Asm cf(f.code_ea);
        cf.movEcxEspDisp8(0x08);  // ecx = Name（loader 的临时串）
        cf.movMemEcx(rec + 0x00u);
        cf.movEaxMem(counters + 0x00u);  // eax = 本次调用下标
        cf.shlEaxImm8(5);                // * 32
        cf.addEaxImm(name_scratch);
        cf.movEdxEax();
        cf.movEcxEspDisp8(0x08);
        cf.copyCStringEcxToEdx();  // name_scratch[idx] = Name 的**guest 自有副本**
        // D3DXFRAME.Name 是 **LPSTR 指针**（+0x00），不是内联字符数组 ⇒ 把自有副本的指针写进去
        // （真实游戏的 CreateFrame 也是 new char[] + strcpy；loader 的临时串回调后会被释放）。
        cf.movEcxMem(counters + 0x00u);
        cf.shlEcxImm8(5);
        cf.addEcxImm(name_scratch);
        cf.movEaxMem(counters + 0x00u);
        cf.movEdxImm(frames_table);
        cf.movEdxMemEdxEax4();       // edx = frames[idx]
        cf.movMemEdxEcx();           // frame+0x00(Name) = 自有副本
        cf.movMemEdx(rec + 0x10u);   // 暂存本帧 EA（后面写哨兵要用）
        cf.movEaxEspDisp8(0x0C);     // eax = ppNewFrame（指针）
        cf.movMemEaxEdx();           // *ppNewFrame = edx（本帧 EA）
        cf.incMem(counters + 0x00u);
        // ★ ABI 边界哨兵：guest 桩自己写游戏派生区 0x50..0x5C；
        //   loader ⛔ 不许写这些位置（§1.3）⇒ 返回后逐字断言未被改。
        cf.movEaxMem(rec + 0x10u);
        cf.movMemEaxDispImm8(0x50, kDeadBeef);
        cf.movMemEaxDispImm8(0x54, kDeadBeef);
        cf.movMemEaxDispImm8(0x58, kDeadBeef);
        cf.movMemEaxDispImm8(0x5C, kDeadBeef);
        cf.xorEaxEax();
        cf.retImm16(12);
        const std::uint32_t create_frame = f.placeCode(cf);

        // ---- CreateMeshContainer(9 个栈参数)：记录 MeshData / pMaterials / NumMaterials / 纹理名 ----
        Asm cmc(f.code_ea);
        cmc.movEaxEspDisp8(0x0C);  // pMeshData
        cmc.movMemEax(rec + 0x04u);
        cmc.movEcxEaxDisp8(0x00);  // MeshData.Type
        cmc.movMemEcx(md_scratch + 0x00u);
        cmc.movEcxEaxDisp8(0x04);  // MeshData.pMesh
        cmc.movMemEcx(md_scratch + 0x04u);
        // ★ 复刻游戏 `sub_47A250` 在 CreateMeshContainer **回调内部**就调 `pMesh->GetFVF()`
        //   这一事实：mesh 必须在这一刻已经完整可用（⛔ 不是回调返回后才补）。
        cmc.movEaxEaxDisp8(0x04);  // eax = MeshData.pMesh
        cmc.pushEax();             // `this`（COM 方法）
        cmc.movEcxEax();           // ecx = pMesh->vtable
        cmc.callMemEcxDisp8(0x18); // call [ecx+0x18] = GetFVF
        cmc.movMemEax(rec + 0x10u);  // rec[16] = 回调期间读到的 FVF
        // ★ 不要 `add esp,4`：COM 槽是 stdcall 的 **shim**，dispatcher 自己按
        //   `argc*4`（this 也算一个）弹参；再手动清一次会把回调帧的栈清歪。
        cmc.movEaxEspDisp8(0x10);  // pMaterials
        cmc.movMemEax(rec + 0x08u);
        cmc.movEcxEaxDisp8(0x44);  // pMaterials[0].pTextureFilename
        cmc.movEdxImm(tex_scratch);
        cmc.copyCStringEcxToEdx();
        cmc.movEaxEspDisp8(0x18);  // NumMaterials
        cmc.movMemEax(rec + 0x0Cu);
        cmc.incMem(counters + 0x04u);
        cmc.movEaxEspDisp8(0x24);  // ppNewMeshContainer（9 个参数 ⇒ this=+4 … ppNew=+36）
        cmc.movMemEaxImm(container_ea);
        // ★ 同上：container 的 0x04..0x1C 归 guest；loader 只许写 +0x20。
        cmc.movEaxImm(container_ea);
        cmc.movMemEaxDispImm8(0x04, kDeadBeef);
        cmc.movMemEaxDispImm8(0x08, kDeadBeef);
        cmc.movMemEaxDispImm8(0x0C, kDeadBeef);
        cmc.movMemEaxDispImm8(0x10, kDeadBeef);
        cmc.movMemEaxDispImm8(0x14, kDeadBeef);
        cmc.movMemEaxDispImm8(0x18, kDeadBeef);
        cmc.movMemEaxDispImm8(0x1C, kDeadBeef);
        cmc.xorEaxEax();
        cmc.retImm16(36);
        const std::uint32_t create_container = f.placeCode(cmc);

        Asm df(f.code_ea);
        df.incMem(counters + 0x08u);
        df.xorEaxEax();
        df.retImm16(8);
        const std::uint32_t destroy_frame = f.placeCode(df);

        Asm dmc(f.code_ea);
        dmc.incMem(counters + 0x0Cu);
        dmc.xorEaxEax();
        dmc.retImm16(8);
        const std::uint32_t destroy_container = f.placeCode(dmc);

        if (create_frame == 0 || create_container == 0 || destroy_frame == 0 || destroy_container == 0)
            return false;
        // vtable：**4 槽、无 IUnknown**（contract §3.1 的 PE 字节）；对象 = 一个指向 vtable 的 DWORD。
        const std::uint32_t vt[4] = {create_frame, create_container, destroy_frame, destroy_container};
        alloc_vtable = f.placeData(vt, sizeof(vt));
        alloc_obj = f.placeData(&alloc_vtable, 4u);
        return alloc_vtable != 0 && alloc_obj != 0;
    }

    void resetRecorders() {
        f.m.mem().fillBytes(counters, 0u, 16u);
        f.m.mem().fillBytes(rec, 0u, 20u);
        f.m.mem().fillBytes(md_scratch, 0u, 8u);
        f.m.mem().fillBytes(name_scratch, 0u, 3u * 32u);
        f.m.mem().fillBytes(tex_scratch, 0u, 32u);
        f.m.mem().wr32(pp_frame, kDeadBeef);
        f.m.mem().wr32(pp_anim, kDeadBeef);
    }

    std::uint32_t frameCalls() const { return f.m.mem().rd32(counters + 0x00u); }
    std::uint32_t meshCalls() const { return f.m.mem().rd32(counters + 0x04u); }
    std::uint32_t destroyFrameCalls() const { return f.m.mem().rd32(counters + 0x08u); }
    std::uint32_t destroyMeshCalls() const { return f.m.mem().rd32(counters + 0x0Cu); }
    std::uint32_t meshObject() const { return f.m.mem().rd32(md_scratch + 0x04u); }

    std::string guestString(std::uint32_t ea, std::size_t max_len) {
        std::vector<char> buf(max_len + 1u, 0);
        f.m.mem().readBytes(ea, buf.data(), max_len);
        buf[max_len] = '\0';
        return std::string(buf.data());
    }
    // `D3DXFRAME.Name`（+0x00 是 LPSTR 指针）→ 宿主串。
    std::string frameName(std::uint32_t frame) {
        const std::uint32_t name_ea = f.m.mem().rd32(frame + 0x00u);
        return name_ea ? guestString(name_ea, 32u) : std::string();
    }
    // 第 i 次 CreateFrame 收到的名字（桩按调用下标拷进 name_scratch[i]）。
    std::string callName(std::uint32_t index) {
        return guestString(name_scratch + index * 32u, 32u);
    }
    // 把宿主串摆进 guest 内存（FrameFind 的 pName）。
    std::uint32_t placeCString(const char* text) {
        return f.placeData(text, std::strlen(text) + 1u);
    }

    // 从 guest 调 D3DXLoadMeshHierarchyFromXInMemory（8 参 stdcall）
    std::uint32_t callLoad(std::uint32_t data_ea, std::uint32_t size, std::uint32_t options,
                           lift::RunResult* out = nullptr) {
        Asm a(f.code_ea);
        a.pushImm(pp_anim);  // 参数 8
        a.pushImm(pp_frame);  // 参数 7
        a.pushImm(0u);        // 参数 6 = pLoadUserData
        a.pushImm(alloc_obj);  // 参数 5
        a.pushImm(device);     // 参数 4
        a.pushImm(options);    // 参数 3
        a.pushImm(size);       // 参数 2
        a.pushImm(data_ea);    // 参数 1
        a.callRel(kProcLoadMesh);
        a.ret();
        return f.runAsmRaw(a, out);
    }

    // 从 guest 调 `D3DXFrameFind(pFrameRoot, pName)`（2 参 stdcall，返回 ID3DXFrame*）。
    std::uint32_t callFrameFind(std::uint32_t root, std::uint32_t name_ea, lift::RunResult* out = nullptr) {
        Asm a(f.code_ea);
        a.pushImm(name_ea);  // 参数 2
        a.pushImm(root);     // 参数 1
        a.callRel(kProcFrameFind);
        a.ret();
        return f.runAsmRaw(a, out);
    }

    // 从 guest 调 `D3DXComputeNormals(pMesh, pAdjacency)`（2 参 stdcall，返回 HRESULT）。
    std::uint32_t callComputeNormals(std::uint32_t mesh, std::uint32_t adjacency,
                                     lift::RunResult* out = nullptr) {
        Asm a(f.code_ea);
        a.pushImm(adjacency);  // 参数 2（可为 0）
        a.pushImm(mesh);       // 参数 1
        a.callRel(kProcComputeNormals);
        a.ret();
        return f.runAsmRaw(a, out);
    }

    std::uint32_t outFrame() const { return f.m.mem().rd32(pp_frame); }
    std::uint32_t outAnim() const { return f.m.mem().rd32(pp_anim); }
    std::uint32_t frameMeshContainer() const { return f.m.mem().rd32(frame_ea + 0x44u); }
};

// =====================================================================================
// 期望的顶点字节（位置/法线/UV 按解析器的规范 FVF 交错；⛔ 不从实现取）
// =====================================================================================
std::vector<std::uint8_t> expectedVertexBytes() {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(4) * kExpectedStride, 0u);
    for (int v = 0; v < 4; ++v) {
        const std::size_t base = static_cast<std::size_t>(v) * kExpectedStride;
        std::memcpy(&out[base + 0], kPositions[v], 12u);
        std::memcpy(&out[base + 12], kNormals[v], 12u);
        std::memcpy(&out[base + 24], kUvs[v], 8u);
    }
    return out;
}

// 期望的索引字节（INDEX16 = 每面 3 个 u16，小端；⛔ 不从实现取）
std::vector<std::uint8_t> expectedIndexBytes() {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(2) * 3u * 2u, 0u);
    for (std::size_t f = 0; f < 2; ++f) {
        for (std::size_t v = 0; v < 3; ++v) {
            const std::size_t at = (f * 3u + v) * 2u;
            const std::uint16_t index = static_cast<std::uint16_t>(kFaces[f][v]);
            out[at + 0] = static_cast<std::uint8_t>(index & 0xFFu);
            out[at + 1] = static_cast<std::uint8_t>((index >> 8) & 0xFFu);
        }
    }
    return out;
}

bool floatsEqual(const float* a, const float* b, int n) {
    for (int i = 0; i < n; ++i)
        if (!(std::fabs(a[i] - b[i]) <= 1e-6f)) return false;
    return true;
}

// guest 内存里的 float（按位读，⛔ 不拿宿主指针）。
float readGuestFloat(lift::Machine& m, std::uint32_t ea) {
    const std::uint32_t bits = m.mem().rd32(ea);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// =====================================================================================
// 用例 ①：合成资产的成功路径（帧树 / 容器 / ID3DXMesh）
// =====================================================================================
void caseLoadSynthetic() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · load-synthetic";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    LIFT_CHECK_NE_U32(x_ea, 0u);
    h.resetRecorders();
    const std::uint32_t heap_before = h.f.m.heap().bytesInUse();
    const std::size_t objects_before = h.f.m.cpu().com->objectCount();

    lift::RunResult r;
    const std::uint32_t hr = h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions, &r);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);  // 没有 trap / 没有异常停机
    LIFT_CHECK_EQ_U32(hr, 0u);
    LIFT_CHECK_EQ_U32(h.outAnim(), 0u);
    LIFT_CHECK_EQ_U32(h.outFrame(), h.frame_ea);
    LIFT_CHECK_EQ_U32(h.frameCalls(), 3u);  // Root → Child（前序）→ Sibling（第二根）
    LIFT_CHECK_EQ_U32(h.meshCalls(), 1u);
    LIFT_CHECK_EQ_U32(h.destroyFrameCalls(), 0u);
    LIFT_CHECK_EQ_U32(h.destroyMeshCalls(), 0u);
    // ① Name（回调里当场拷贝；loader 已释放临时串）—— 次序 = 帧表前序
    LIFT_CHECK(h.callName(0) == kFrameName);
    LIFT_CHECK(h.callName(1) == kChildFrameName);
    LIFT_CHECK(h.callName(2) == kSiblingFrameName);

    // ② 帧字段
    float tm[16] = {0};
    h.f.m.mem().readBytes(h.frame_ea + 0x04u, tm, sizeof(tm));
    LIFT_CHECK(floatsEqual(tm, kTransform, 16));
    LIFT_CHECK_NE_U32(h.frameMeshContainer(), 0u);
    // ★ 层级：子帧走 +0x4C，第二根走 +0x48（loader 的 last_root 串根）。
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x48u), h.sibling_frame_ea);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x4Cu), h.child_frame_ea);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.child_frame_ea + 0x44u), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.child_frame_ea + 0x48u), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.child_frame_ea + 0x4Cu), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.sibling_frame_ea + 0x44u), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.sibling_frame_ea + 0x48u), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.sibling_frame_ea + 0x4Cu), 0u);
    // ★ ABI 边界：`frame+0x00` 是 **Name 指针**（guest 自有串；loader ⛔ 不写），
    //   派生区 +0x50..0x5C 是哨兵（loader ⛔ 不碰）。
    const std::uint32_t root_name_ptr = h.f.m.mem().rd32(h.frame_ea + 0x00u);
    LIFT_CHECK_NE_U32(root_name_ptr, 0u);
    LIFT_CHECK_NE_U32(root_name_ptr, kDeadBeef);
    LIFT_CHECK(h.guestString(root_name_ptr, 32u) == kFrameName);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x50u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x54u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x58u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.frame_ea + 0x5Cu), kDeadBeef);

    // ③ container 链 + 回调收到的 MeshData / 材质
    const std::uint32_t container = h.frameMeshContainer();
    LIFT_CHECK_EQ_U32(container, h.container_ea);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x20u), 0u);  // pNextMeshContainer
    // ★ ABI 边界：container 的 0x04..0x1C 归 guest（loader 只写 +0x20）⇒ 哨兵原样。
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x04u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x08u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x0Cu), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x10u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x14u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x18u), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(container + 0x1Cu), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.md_scratch + 0x00u), 1u);  // D3DXMESHTYPE_MESH
    const std::uint32_t mesh = h.meshObject();
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;
    LIFT_CHECK_NE_U32(h.f.m.mem().rd32(h.rec + 0x08u), 0u);  // pMaterials
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.rec + 0x0Cu), 1u);  // NumMaterials
    // ★ create 回调**内部**就调过 pMesh->GetFVF ⇒ 那一刻 mesh 已完整可用
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.rec + 0x10u), kExpectedFvf);
    LIFT_CHECK(h.guestString(h.tex_scratch, 32u) == kTextureName);

    // ④ 经 guest 调 ID3DXMesh
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x18u, {}), kExpectedFvf);          // GetFVF
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x14u, {}), 4u);                    // GetNumVertices
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x10u, {}), 2u);                    // GetNumFaces
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x20u, {}), kExpectedStride);       // GetNumBytesPerVertex
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x24u, {}), kExpectedOptions);      // GetOptions

    // GetDeclaration：第一个元素 = POSITION stream0 offset0 FLOAT3；末尾有 D3DDECL_END
    const std::uint32_t decl = h.f.placeZero(32u * 8u);
    LIFT_CHECK_NE_U32(decl, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x1Cu, {decl}), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd16(decl + 0x00u), 0u);  // Stream
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd16(decl + 0x02u), 0u);  // Offset
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd8(decl + 0x04u), 2u);   // D3DDECLTYPE_FLOAT3
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd8(decl + 0x06u), 0u);   // D3DDECLUSAGE_POSITION
    bool saw_end = false;
    for (std::uint32_t i = 0; i < 32u; ++i) {
        if (h.f.m.mem().rd16(decl + i * 8u) == 0x00FFu) {
            saw_end = true;
            break;
        }
    }
    LIFT_CHECK(saw_end);

    // LockVertexBuffer：4*stride 字节逐字节等于测试写进 `.x` 的源顶点
    const std::uint32_t vb_ptr_ea = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x3Cu, {0u, vb_ptr_ea}), 0u);
    const std::uint32_t vb_ptr = h.f.m.mem().rd32(vb_ptr_ea);
    LIFT_CHECK_NE_U32(vb_ptr, 0u);
    LIFT_CHECK_NE_U32(vb_ptr, kDeadBeef);
    if (vb_ptr != 0 && vb_ptr != kDeadBeef) {
        const std::vector<std::uint8_t> expected = expectedVertexBytes();
        std::vector<std::uint8_t> got(expected.size(), 0u);
        h.f.m.mem().readBytes(vb_ptr, got.data(), got.size());
        LIFT_CHECK(std::memcmp(got.data(), expected.data(), expected.size()) == 0);
    }
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x40u, {}), 0u);  // UnlockVertexBuffer

    // LockIndexBuffer：num_faces*3*2 字节（INDEX16）逐字节 == 测试写进 `.x` 的 faceVertexIndices。
    // ★ 这条单独打死"索引写反 / 写错顺序"的变异（源索引 0,1,2,2,1,3 的反序是 3,1,2,2,1,0）。
    const std::uint32_t ib_ptr_ea = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x44u, {0u, ib_ptr_ea}), 0u);  // LockIndexBuffer
    const std::uint32_t ib_ptr = h.f.m.mem().rd32(ib_ptr_ea);
    LIFT_CHECK_NE_U32(ib_ptr, 0u);
    LIFT_CHECK_NE_U32(ib_ptr, kDeadBeef);
    if (ib_ptr != 0 && ib_ptr != kDeadBeef) {
        const std::vector<std::uint8_t> expected = expectedIndexBytes();
        std::vector<std::uint8_t> got(expected.size(), 0u);
        h.f.m.mem().readBytes(ib_ptr, got.data(), got.size());
        LIFT_CHECK(std::memcmp(got.data(), expected.data(), expected.size()) == 0);
        for (int i = 0; i < 6; ++i) {
            LIFT_CHECK_EQ_U32(h.f.m.mem().rd16(ib_ptr + static_cast<std::uint32_t>(i) * 2u),
                              kFaces[i / 3][i % 3]);
        }
    }
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x48u, {}), 0u);  // UnlockIndexBuffer

    // GetVertexBuffer / GetIndexBuffer：非 0、同一 EA；不 AddRef（引用数不变）
    const std::uint32_t vb_out = h.f.placeU32(kDeadBeef);
    const std::uint32_t ib_out = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x34u, {vb_out}), 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x38u, {ib_out}), 0u);
    const std::uint32_t vb = h.f.m.mem().rd32(vb_out);
    const std::uint32_t ib = h.f.m.mem().rd32(ib_out);
    LIFT_CHECK_NE_U32(vb, 0u);
    LIFT_CHECK_NE_U32(ib, 0u);
    if (vb == 0 || ib == 0) return;
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x34u, {vb_out}), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(vb_out), vb);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(vb), 1u);  // mesh 自己那一份
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(ib), 1u);
    // 返回对象是**真 COM 对象**：guest 的 AddRef / Release 成对生效
    LIFT_CHECK_EQ_U32(h.f.method(vb, 0x04u, {}), 2u);
    LIFT_CHECK_EQ_U32(h.f.method(vb, 0x08u, {}), 1u);
    LIFT_CHECK_EQ_U32(h.f.method(ib, 0x04u, {}), 2u);
    LIFT_CHECK_EQ_U32(h.f.method(ib, 0x08u, {}), 1u);
    // mesh 自身的引用计数
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(mesh), 1u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x04u, {}), 2u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 1u);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->objectCount(), objects_before + 3u);  // mesh + vb + ib

    // ⑤ Release mesh ⇒ 状态块 + VB + IB 一起回收；guest 堆回到加载前基线
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 0u);
    LIFT_CHECK(!h.f.m.cpu().com->find(mesh));
    LIFT_CHECK(!h.f.m.cpu().com->find(vb));
    LIFT_CHECK(!h.f.m.cpu().com->find(ib));
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->objectCount(), objects_before);
    LIFT_CHECK_EQ_U32(h.f.m.heap().bytesInUse(), heap_before);
}

// =====================================================================================
// 用例 ②：坏 magic ⇒ 负数、零回调、出参不动
// =====================================================================================
void caseBadMagic() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · bad-magic";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    file[0] = 'X';
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();
    const std::uint32_t heap_before = h.f.m.heap().bytesInUse();
    const std::size_t objects_before = h.f.m.cpu().com->objectCount();

    const std::uint32_t hr = h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions);
    LIFT_CHECK(static_cast<std::int32_t>(hr) < 0);
    LIFT_CHECK_EQ_U32(h.frameCalls(), 0u);
    LIFT_CHECK_EQ_U32(h.meshCalls(), 0u);
    LIFT_CHECK_EQ_U32(h.outFrame(), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.outAnim(), kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.m.heap().bytesInUse(), heap_before);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->objectCount(), objects_before);
}

// =====================================================================================
// 用例 ③：fvf==0（9 套纹理坐标）⇒ 负数 + **点名 FVF 的 warn**
// =====================================================================================
void caseUnsupportedFvf() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · fvf-zero";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(9));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();

    StderrCapture capture;
    LIFT_CHECK(capture.begin());
    const std::uint32_t hr = h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions);
    const std::string log = capture.end();
    LIFT_CHECK(static_cast<std::int32_t>(hr) < 0);
    LIFT_CHECK_EQ_U32(h.frameCalls(), 0u);
    LIFT_CHECK_EQ_U32(h.outFrame(), kDeadBeef);
    // ★ "响亮拒绝"的判据：日志里必须点名方法 + FVF 成因（⛔ 不静默降级）
    LIFT_CHECK(log.find("D3DXLoadMeshHierarchyFromXInMemory") != std::string::npos);
    LIFT_CHECK(log.find("FVF") != std::string::npos);
    LIFT_CHECK(log.find("TEXCOORD") != std::string::npos);
}

// =====================================================================================
// 用例 ④：未实现槽 `+0x58 GenerateAdjacency` ⇒ loud trap + 出参未写
// =====================================================================================
void caseUnimplementedSlot() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · unsupported-slot";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;
    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();
    LIFT_CHECK_EQ_U32(h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions), 0u);
    const std::uint32_t mesh = h.meshObject();
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;

    // ① vtable[+0x58] 必须是**我们发的哨兵 stub**（不是堆里的下一个 DWORD）
    const std::uint32_t vtbl = h.f.m.mem().rd32(mesh);
    const std::uint32_t stub = h.f.m.mem().rd32(vtbl + 0x58u);
    const lift::ShimDef* def = h.f.m.shims().byStubEa(stub);
    LIFT_CHECK(def != nullptr);
    if (def) {
        LIFT_CHECK(def->name.find("ID3DXMesh") != std::string::npos);
        LIFT_CHECK(def->name.find("+0x58") != std::string::npos);
        LIFT_CHECK(def->name.find("GenerateAdjacency") != std::string::npos);
        LIFT_CHECK(def->fn == &lift::comUnsupported);
    }

    // ② 从 guest 真调一次：机器停在 loud trap 上，出参不动
    const std::uint32_t adjacency = h.f.placeU32(kDeadBeef);
    lift::RunResult r;
    h.f.methodRaw(mesh, 0x58u, {adjacency}, &r);
    LIFT_CHECK(r.reason != lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.reason), static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!r.ok());
    LIFT_CHECK(h.f.m.cpu().running == false);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") ==
               "unimplemented COM vtable slot");
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h.f.m.cpu().shim.unimplemented_calls), 1u);
    LIFT_CHECK(r.detail.find("ID3DXMesh") != std::string::npos);
    LIFT_CHECK(r.detail.find("+0x58") != std::string::npos);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(adjacency), kDeadBeef);
}

// =====================================================================================
// 用例 ⑤：`+0x00 QueryInterface`（机制真的被跑过，不只是人工核 IID）
// =====================================================================================
void caseQueryInterface() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · query-interface";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;
    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();
    LIFT_CHECK_EQ_U32(h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions), 0u);
    const std::uint32_t mesh = h.meshObject();
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;

    const std::uint32_t out = h.f.placeU32(kDeadBeef);
    // ① IID_ID3DXBaseMesh ⇒ S_OK、*ppv == mesh、引用数 +1（COM 约定：QI 成功必须 AddRef）
    const std::uint32_t base_iid = h.f.placeData(kIidBaseMesh, sizeof(kIidBaseMesh));
    LIFT_CHECK_NE_U32(base_iid, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x00u, {base_iid, out}), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(out), mesh);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(mesh), 2u);
    // ② IID_ID3DXMesh 同样接受
    const std::uint32_t mesh_iid = h.f.placeData(kIidMesh, sizeof(kIidMesh));
    LIFT_CHECK_NE_U32(mesh_iid, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x00u, {mesh_iid, out}), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(out), mesh);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(mesh), 3u);
    // ③ 随便一个 16 字节 GUID ⇒ E_NOINTERFACE；按 COM 约定 *ppv 置 NULL（⛔ 不留旧指针）
    const std::uint32_t junk = h.f.placeData(kJunkGuid, sizeof(kJunkGuid));
    LIFT_CHECK_NE_U32(junk, 0u);
    h.f.m.mem().wr32(out, kDeadBeef);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x00u, {junk, out}), kENoInterface);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(out), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.cpu().com->refCount(mesh), 3u);  // 失败不加引用
    // 收尾：还掉两次 QI 的引用 + 对象自己那份
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 2u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 1u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 0u);
    LIFT_CHECK(!h.f.m.cpu().com->find(mesh));
}

// =====================================================================================
// 用例 ⑥：vtable 上界 —— `+0x70` 是真实方法、接口外 `+0x74` 是 loud-trap 哨兵
// =====================================================================================
void caseVtableSentinel() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · vtable-sentinel";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;
    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();
    LIFT_CHECK_EQ_U32(h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions), 0u);
    const std::uint32_t mesh = h.meshObject();
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;

    const std::uint32_t vtbl = h.f.m.mem().rd32(mesh);
    LIFT_CHECK_NE_U32(vtbl, 0u);
    // ① +0x70 = SetAttributeTable（真实方法，⛔ 不是哨兵）
    const std::uint32_t slot70 = h.f.m.mem().rd32(vtbl + 0x70u);
    const lift::ShimDef* def70 = h.f.m.shims().byStubEa(slot70);
    LIFT_CHECK(def70 != nullptr);
    if (def70) {
        LIFT_CHECK(def70->name.find("ID3DXMesh") != std::string::npos);
        LIFT_CHECK(def70->name.find("SetAttributeTable") != std::string::npos);
        LIFT_CHECK(def70->fn != &lift::comUnsupported);
    }
    // ② +0x74 = 接口外哨兵：注册名带 iface + 偏移，fn = comUnsupported（⛔ 不野跳）
    const std::uint32_t slot74 = h.f.m.mem().rd32(vtbl + 0x74u);
    const lift::ShimDef* def74 = h.f.m.shims().byStubEa(slot74);
    LIFT_CHECK(def74 != nullptr);
    if (def74) {
        LIFT_CHECK(def74->name.find("ID3DXMesh") != std::string::npos);
        LIFT_CHECK(def74->name.find("+0x74") != std::string::npos);
        LIFT_CHECK(def74->fn == &lift::comUnsupported);
    }
    // ③ 从 guest 真调一次：机器停在 loud trap 上，传进去的出参未写
    const std::uint32_t out = h.f.placeU32(kDeadBeef);
    lift::RunResult r;
    h.f.methodRaw(mesh, 0x74u, {out}, &r);
    LIFT_CHECK(r.reason != lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.reason), static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!r.ok());
    LIFT_CHECK(h.f.m.cpu().running == false);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") ==
               "unimplemented COM vtable slot");
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h.f.m.cpu().shim.unimplemented_calls), 1u);
    LIFT_CHECK(r.detail.find("ID3DXMesh") != std::string::npos);
    LIFT_CHECK(r.detail.find("+0x74") != std::string::npos);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(out), kDeadBeef);
}

// =====================================================================================
// 用例 ⑦：`D3DXFrameFind`（真实导出）—— guest 帧布局 / 递归次序 / 未命中 / 失败面
//
// ★ 判据：帧树由 loader 经 guest CreateFrame 真建（Root + Child + Sibling），名字由 guest 桩
//   按真实语义写进 `frame+0x00`；FrameFind 从 guest 调用，沿 **guest 内存**走
//   `+0x00 Name` / `+0x4C FirstChild` / `+0x48 Sibling`。
// ★ 重复名口径（本实现写死，见 `runtime/d3dx9_mesh.cpp`）：**先序**（本节点 → 子树 → 兄弟）
//   第一个命中者胜 ⇒ 同一层里"子"先于"兄弟"；真 DLL 未对拍，登记为待核。
// ★ 失败面（参数非法 / 帧树环 / 超上限）必须是 **loud trap**：⛔ 不返回 NULL 冒充"没找到"。
// =====================================================================================
void caseFrameFind() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · frame-find";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    const std::vector<std::uint8_t> file = makeBin(syntheticTokenStream(1));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    LIFT_CHECK_NE_U32(x_ea, 0u);
    h.resetRecorders();
    lift::RunResult load_r;
    LIFT_CHECK_EQ_U32(h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions, &load_r),
                      0u);
    LIFT_CHECK(load_r.reason == lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(h.frameCalls(), 3u);
    LIFT_CHECK_EQ_U32(h.outFrame(), h.frame_ea);

    // 夹具自检：guest CreateFrame 已把三个帧的 `frame+0x00` 指向各自的 guest 自有名字串。
    LIFT_CHECK(h.frameName(h.frame_ea) == kFrameName);
    LIFT_CHECK(h.frameName(h.child_frame_ea) == kChildFrameName);
    LIFT_CHECK(h.frameName(h.sibling_frame_ea) == kSiblingFrameName);

    const std::uint32_t name_root = h.placeCString(kFrameName);
    const std::uint32_t name_child = h.placeCString(kChildFrameName);
    const std::uint32_t name_sibling = h.placeCString(kSiblingFrameName);
    const std::uint32_t name_missing = h.placeCString("NoSuchFrame");
    LIFT_CHECK_NE_U32(name_root, 0u);
    LIFT_CHECK_NE_U32(name_child, 0u);
    LIFT_CHECK_NE_U32(name_sibling, 0u);
    LIFT_CHECK_NE_U32(name_missing, 0u);

    // ① 命中 root / child / sibling：各自返回对应 guest 帧 EA，机器不 trap。
    lift::RunResult r;
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_root, &r), h.frame_ea);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
    LIFT_CHECK(h.f.m.cpu().running);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_child, &r), h.child_frame_ea);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_sibling, &r), h.sibling_frame_ea);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);

    // ② 未命中 ⇒ NULL，且**不是**错误（机器继续跑）。
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_missing, &r), 0u);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);

    // ③ 精确 strcmp：大小写不同 / 前缀都不算命中。
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, h.placeCString("root"), &r), 0u);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, h.placeCString("RootX"), &r), 0u);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);

    // ④ 重复名 = 先序第一个：Child 与 Sibling 都叫 "Dup" ⇒ 返回 Child（子树先于兄弟）。
    const std::uint32_t child_name_ptr = h.f.m.mem().rd32(h.child_frame_ea + 0x00u);
    const std::uint32_t sibling_name_ptr = h.f.m.mem().rd32(h.sibling_frame_ea + 0x00u);
    LIFT_CHECK_NE_U32(child_name_ptr, 0u);
    LIFT_CHECK_NE_U32(sibling_name_ptr, 0u);
    h.f.m.mem().writeBytes(child_name_ptr, "Dup", 4u);
    h.f.m.mem().writeBytes(sibling_name_ptr, "Dup", 4u);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, h.placeCString("Dup"), &r), h.child_frame_ea);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
    h.f.m.mem().writeBytes(child_name_ptr, kChildFrameName, std::strlen(kChildFrameName) + 1u);
    h.f.m.mem().writeBytes(sibling_name_ptr, kSiblingFrameName, std::strlen(kSiblingFrameName) + 1u);

    // ⑤ 空 name ⇒ 参数错误，loud trap（⛔ 不当成"没找到"）。
    lift::RunResult fail_r;
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, h.placeCString(""), &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!h.f.m.cpu().running);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "invalid D3DX frame tree");
    LIFT_CHECK(fail_r.detail.find("d3dx9_43!D3DXFrameFind") != std::string::npos);

    // ⑥ pName 为 NULL / 指向未提交内存 ⇒ 同一失败面（不静默）。
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, 0u, &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "invalid D3DX frame tree");
    constexpr std::uint32_t kUnreadableEa = 0x00000010u;  // 夹具没有提交这一页
    LIFT_CHECK(!h.f.m.mem().committed(kUnreadableEa, 1u));
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, kUnreadableEa, &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));

    // ⑦ 根帧为 NULL ⇒ 参数错误（⛔ 不沿 0 走）。
    LIFT_CHECK_EQ_U32(h.callFrameFind(0u, name_root, &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "invalid D3DX frame tree");

    // ⑧ 环：Child 的 FirstChild 指回 Root ⇒ 深度上限必须是 **loud trap**（⛔ 静默返回 NULL / 挂死）。
    h.f.m.mem().wr32(h.child_frame_ea + 0x4Cu, h.frame_ea);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_missing, &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!h.f.m.cpu().running);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "invalid D3DX frame tree");
    LIFT_CHECK(fail_r.detail.find("D3DXFrameFind") != std::string::npos);
    h.f.m.mem().wr32(h.child_frame_ea + 0x4Cu, 0u);

    // ⑨ 兄弟环：Sibling 的 +0x48 指回自己 ⇒ **节点上限**（loud trap，且兄弟链是循环遍历，
    //    ⛔ 不能把宿主栈打爆）。`Sibling` 名不匹配 `NoSuchFrame` ⇒ 一圈一圈走到上限。
    h.f.m.mem().wr32(h.sibling_frame_ea + 0x48u, h.sibling_frame_ea);
    LIFT_CHECK_EQ_U32(h.callFrameFind(h.frame_ea, name_missing, &fail_r), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(fail_r.reason),
                      static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!h.f.m.cpu().running);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "invalid D3DX frame tree");
    LIFT_CHECK(fail_r.detail.find("D3DXFrameFind") != std::string::npos);
    h.f.m.mem().wr32(h.sibling_frame_ea + 0x48u, 0u);
}

// =====================================================================================
// 用例 ⑩：`CloneMeshFVF` 的"加 NORMAL"加宽 + `D3DXComputeNormals`
//
// ★ 判据（红了意味着什么）：
//   ① 加宽克隆：源 0x102/20 → 目标 0x112/32，源 mesh 不变；POSITION / TEXCOORD 原样搬过去，
//      新 NORMAL 全 0（ComputeNormals 之前）⇒ 属性错位 / 少拷 / 忘记清 0 都会红。
//   ② 法线：平面四边形每个顶点 +Z；折面片的共享顶点是两面法线的**平均**再归一化
//      （只算一个面 / 不归一化 / 求和后不除都会红）。
//   ③ 失败面：不是"加 NORMAL"的异 FVF 克隆 ⇒ loud trap（点名两个 FVF）；无 NORMAL 的 mesh
//      直接 ComputeNormals ⇒ D3DXERR_INVALIDDATA + warn 点名；退化面 ⇒ 同一失败码 + 点名面号。
//   ④ `pAdjacency != 0` ⇒ 只 warn 记偏差、结果仍是 S_OK（⛔ 不静默使用 adjacency）。
// ★ 本线法线符号的选择：逐面 `cross(p1-p0, p2-p0)`、LH + 默认 CW 前向。真 DLL 未对拍
//   （`residual-api/3d-gap.md` §6 #2 待核）⇒ 期望值按本线写死，换叉乘顺序 / 换绕序都会红。
// =====================================================================================
std::uint32_t loadNoNormalMesh(Harness& h, const float positions[4][3], const std::uint32_t faces[2][3],
                               int face_count) {
    const std::vector<std::uint8_t> file = makeBin(syntheticNoNormalMesh(positions, faces, face_count));
    const std::uint32_t x_ea = h.f.placeBytes(file);
    if (x_ea == 0) return 0;
    h.resetRecorders();
    lift::RunResult r;
    if (h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions, &r) != 0) return 0;
    if (r.reason != lift::StopReason::UntilEa) return 0;
    return h.meshObject();
}

// guest 的加宽克隆：`CloneMeshFVF(GetOptions(), GetFVF()|0x10, device, &out)`（游戏 `sub_47A250` 的形状）。
std::uint32_t cloneAddNormalMesh(Harness& h, std::uint32_t src) {
    const std::uint32_t out_ea = h.f.placeU32(kDeadBeef);
    if (out_ea == 0) return 0;
    if (h.f.method(src, 0x2Cu, {kExpectedOptions, kWidenedFvf, h.device, out_ea}) != 0) return 0;
    return h.f.m.mem().rd32(out_ea);
}

// 加宽后顶点的三块：POSITION@0 / NORMAL@12 / TEXCOORD@24（NORMAL 按参数要求的值）。
bool widenedVertexOk(Harness& h, std::uint32_t vb, const float positions[4][3]) {
    for (int v = 0; v < 4; ++v) {
        const std::uint32_t base = vb + static_cast<std::uint32_t>(v) * kWidenedStride;
        for (int k = 0; k < 3; ++k)
            if (!(std::fabs(readGuestFloat(h.f.m, base + static_cast<std::uint32_t>(k) * 4u) - positions[v][k]) <=
                  1e-6f))
                return false;
        for (int k = 0; k < 3; ++k)
            if (readGuestFloat(h.f.m, base + kWidenedNormalOffset + static_cast<std::uint32_t>(k) * 4u) != 0.0f)
                return false;
        for (int k = 0; k < 2; ++k)
            if (!(std::fabs(readGuestFloat(h.f.m,
                                           base + kWidenedUvOffset + static_cast<std::uint32_t>(k) * 4u) -
                            kUvs[v][k]) <= 1e-6f))
                return false;
    }
    return true;
}

// LockVertexBuffer 读 4 个顶点的 NORMAL 分量（边锁边读再 Unlock）。
bool readNormals(Harness& h, std::uint32_t mesh, float out[4][3]) {
    const std::uint32_t out_ea = h.f.placeU32(kDeadBeef);
    if (out_ea == 0) return false;
    if (h.f.method(mesh, 0x3Cu, {0u, out_ea}) != 0) return false;
    const std::uint32_t vb = h.f.m.mem().rd32(out_ea);
    if (vb == 0) return false;
    for (int v = 0; v < 4; ++v) {
        const std::uint32_t base =
            vb + static_cast<std::uint32_t>(v) * kWidenedStride + kWidenedNormalOffset;
        for (int k = 0; k < 3; ++k) out[v][k] = readGuestFloat(h.f.m, base + static_cast<std::uint32_t>(k) * 4u);
    }
    if (h.f.method(mesh, 0x40u, {}) != 0) return false;
    return true;
}

void caseCloneAddNormal() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · clone-add-normal";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    const std::uint32_t mesh = loadNoNormalMesh(h, kQuadPositions, kQuadFaces, 2);
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;

    // 源：无 NORMAL 的规范布局（0x102 / 20）
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x18u, {}), kNoNormalFvf);     // GetFVF
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x20u, {}), kNoNormalStride);  // GetNumBytesPerVertex
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x10u, {}), 2u);               // GetNumFaces

    // ★ guest 的加宽路径：`CloneMeshFVF(options, GetFVF()|NORMAL, device, &out)`
    const std::uint32_t out_ea = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_NE_U32(out_ea, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x2Cu, {kExpectedOptions, kWidenedFvf, h.device, out_ea}), 0u);
    const std::uint32_t clone = h.f.m.mem().rd32(out_ea);
    LIFT_CHECK_NE_U32(clone, 0u);
    LIFT_CHECK_NE_U32(clone, mesh);
    if (clone == 0 || clone == mesh) return;

    // 目标 = 0x112 / 32；源**不变**（加宽是克隆，⛔ 不改源布局）
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x18u, {}), kWidenedFvf);
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x20u, {}), kWidenedStride);
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x10u, {}), 2u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x18u, {}), kNoNormalFvf);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x20u, {}), kNoNormalStride);

    // 顶点字节：POSITION / TEXCOORD 原样，新 NORMAL 全 0（ComputeNormals 之前）
    const std::uint32_t vb_out = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_NE_U32(vb_out, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x3Cu, {0u, vb_out}), 0u);
    const std::uint32_t vb = h.f.m.mem().rd32(vb_out);
    LIFT_CHECK_NE_U32(vb, 0u);
    if (vb != 0) LIFT_CHECK(widenedVertexOk(h, vb, kQuadPositions));
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x40u, {}), 0u);  // UnlockVertexBuffer

    // 索引缓冲原样（加宽不改面序：0,1,2 / 0,2,3）
    const std::uint32_t ib_out = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_NE_U32(ib_out, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x44u, {0u, ib_out}), 0u);
    const std::uint32_t ib = h.f.m.mem().rd32(ib_out);
    LIFT_CHECK_NE_U32(ib, 0u);
    if (ib != 0) {
        const std::uint32_t expect[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        for (int i = 0; i < 6; ++i)
            LIFT_CHECK_EQ_U32(h.f.m.mem().rd16(ib + static_cast<std::uint32_t>(i) * 2u), expect[i]);
    }
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x48u, {}), 0u);  // UnlockIndexBuffer

    // 属性表原样（连续同 id 的面 ⇒ 1 段）
    const std::uint32_t attr_size = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_NE_U32(attr_size, 0u);
    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x4Cu, {0u, attr_size}), 0u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(attr_size), 1u);

    // 负控：**不是**"加 NORMAL"的异 FVF（0x202 = XYZ|TEX2）仍 loud trap，点名两个 FVF。
    const std::uint32_t bad_out = h.f.placeU32(kDeadBeef);
    LIFT_CHECK_NE_U32(bad_out, 0u);
    StderrCapture capture;
    LIFT_CHECK(capture.begin());
    lift::RunResult r;
    const std::uint32_t hr =
        h.f.methodRaw(mesh, 0x2Cu, {kExpectedOptions, 0x202u, h.device, bad_out}, &r);
    const std::string log = capture.end();
    LIFT_CHECK_EQ_U32(hr, 0x80004005u);  // E_FAIL（shim 的返回值）
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.reason), static_cast<std::uint32_t>(lift::StopReason::Trap));
    LIFT_CHECK(!h.f.m.cpu().running);
    LIFT_CHECK(std::string(h.f.m.cpu().stop_why ? h.f.m.cpu().stop_why : "") == "unimplemented D3DX9 call");
    LIFT_CHECK(log.find("CloneMeshFVF") != std::string::npos);
    LIFT_CHECK(log.find("0x102") != std::string::npos);
    LIFT_CHECK(log.find("0x202") != std::string::npos);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(bad_out), 0u);  // ⛔ 不返回半成品
    // 停机后可继续跑 guest：源 mesh 仍然可用（trap 前没有改任何状态）
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x18u, {}), kNoNormalFvf);

    LIFT_CHECK_EQ_U32(h.f.method(clone, 0x08u, {}), 0u);
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 0u);
}

void caseComputeNormals() {
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · normals";
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;

    // ① 负控：没有 NORMAL 的 mesh 直接被算 ⇒ D3DXERR_INVALIDDATA + warn 点名（⛔ 不是静默 no-op）
    const std::uint32_t plain = loadNoNormalMesh(h, kQuadPositions, kQuadFaces, 2);
    LIFT_CHECK_NE_U32(plain, 0u);
    if (plain == 0) return;
    {
        StderrCapture capture;
        LIFT_CHECK(capture.begin());
        lift::RunResult r;
        const std::uint32_t hr = h.callComputeNormals(plain, 0u, &r);
        const std::string log = capture.end();
        LIFT_CHECK_EQ_U32(hr, kMeshInvalidData);
        LIFT_CHECK(r.reason == lift::StopReason::UntilEa);  // 失败码而不是停机
        LIFT_CHECK(h.f.m.cpu().running);
        LIFT_CHECK(log.find("D3DXComputeNormals") != std::string::npos);
        LIFT_CHECK(log.find("NORMAL") != std::string::npos);
    }
    LIFT_CHECK_EQ_U32(h.f.method(plain, 0x08u, {}), 0u);

    // ② 平面四边形：加宽 → ComputeNormals ⇒ 每个顶点 (0, 0, 1)
    {
        const std::uint32_t src = loadNoNormalMesh(h, kQuadPositions, kQuadFaces, 2);
        LIFT_CHECK_NE_U32(src, 0u);
        if (src == 0) return;
        const std::uint32_t clone = cloneAddNormalMesh(h, src);
        LIFT_CHECK_NE_U32(clone, 0u);
        if (clone == 0) return;
        {
            StderrCapture capture;
            LIFT_CHECK(capture.begin());
            lift::RunResult r;
            const std::uint32_t hr = h.callComputeNormals(clone, 0u, &r);
            const std::string log = capture.end();
            LIFT_CHECK_EQ_U32(hr, 0u);
            LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
            LIFT_CHECK(log.find("D3DXComputeNormals") == std::string::npos);  // 成功不 warn
        }
        float n[4][3] = {};
        LIFT_CHECK(readNormals(h, clone, n));
        for (int v = 0; v < 4; ++v) {
            const float want[3] = {0.0f, 0.0f, 1.0f};  // 本线 cross(p1-p0,p2-p0) + 该绕序 ⇒ +Z
            LIFT_CHECK(floatsEqual(n[v], want, 3));
        }

        // ③ `pAdjacency != 0` 被忽略：只 warn 记偏差、结果仍 S_OK，法线不变
        const std::uint32_t adjacency = h.f.placeU32(0u);
        LIFT_CHECK_NE_U32(adjacency, 0u);
        {
            StderrCapture capture;
            LIFT_CHECK(capture.begin());
            lift::RunResult r;
            const std::uint32_t hr = h.callComputeNormals(clone, adjacency, &r);
            const std::string log = capture.end();
            LIFT_CHECK_EQ_U32(hr, 0u);
            LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
            LIFT_CHECK(log.find("pAdjacency") != std::string::npos);
            LIFT_CHECK(log.find("D3DXComputeNormals") != std::string::npos);
        }
        float again[4][3] = {};
        LIFT_CHECK(readNormals(h, clone, again));
        for (int v = 0; v < 4; ++v) {
            const float want[3] = {0.0f, 0.0f, 1.0f};
            LIFT_CHECK(floatsEqual(again[v], want, 3));
        }

        // ④ 退化面（面 0 的索引改成 0,0,1 ⇒ 零面积）⇒ 同一失败码 + 点名面号，且不停机
        const std::uint32_t ib_out = h.f.placeU32(kDeadBeef);
        LIFT_CHECK_NE_U32(ib_out, 0u);
        LIFT_CHECK_EQ_U32(h.f.method(clone, 0x44u, {0u, ib_out}), 0u);
        const std::uint32_t ib = h.f.m.mem().rd32(ib_out);
        LIFT_CHECK_NE_U32(ib, 0u);
        if (ib != 0) {
            h.f.m.mem().wr16(ib + 0u, 0u);
            h.f.m.mem().wr16(ib + 2u, 0u);
            h.f.m.mem().wr16(ib + 4u, 1u);
        }
        LIFT_CHECK_EQ_U32(h.f.method(clone, 0x48u, {}), 0u);
        {
            StderrCapture capture;
            LIFT_CHECK(capture.begin());
            lift::RunResult r;
            const std::uint32_t hr = h.callComputeNormals(clone, 0u, &r);
            const std::string log = capture.end();
            LIFT_CHECK_EQ_U32(hr, kMeshInvalidData);
            LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
            LIFT_CHECK(h.f.m.cpu().running);
            LIFT_CHECK(log.find("退化") != std::string::npos);
            LIFT_CHECK(log.find("第 0 面") != std::string::npos);  // 点名面号（⛔ 不静默跳过）
        }

        LIFT_CHECK_EQ_U32(h.f.method(clone, 0x08u, {}), 0u);
        LIFT_CHECK_EQ_U32(h.f.method(src, 0x08u, {}), 0u);
    }

    // ⑤ 平均法线：折面片 v0/v1 被两面共享 ⇒ normalize((0,0,1)+(0,-1,0)) = (0, -1/√2, +1/√2)
    {
        const std::uint32_t src = loadNoNormalMesh(h, kFoldPositions, kFoldFaces, 2);
        LIFT_CHECK_NE_U32(src, 0u);
        if (src == 0) return;
        const std::uint32_t clone = cloneAddNormalMesh(h, src);
        LIFT_CHECK_NE_U32(clone, 0u);
        if (clone == 0) return;
        const std::uint32_t hr = h.callComputeNormals(clone, 0u);
        LIFT_CHECK_EQ_U32(hr, 0u);
        float n[4][3] = {};
        LIFT_CHECK(readNormals(h, clone, n));
        const float shared[3] = {0.0f, -kInvSqrt2, kInvSqrt2};
        const float face0[3] = {0.0f, 0.0f, 1.0f};
        const float face1[3] = {0.0f, -1.0f, 0.0f};
        LIFT_CHECK(floatsEqual(n[0], shared, 3));  // 两面共享
        LIFT_CHECK(floatsEqual(n[1], shared, 3));  // 两面共享
        LIFT_CHECK(floatsEqual(n[2], face0, 3));   // 只被面 0 引用
        LIFT_CHECK(floatsEqual(n[3], face1, 3));   // 只被面 1 引用
        LIFT_CHECK_EQ_U32(h.f.method(clone, 0x08u, {}), 0u);
        LIFT_CHECK_EQ_U32(h.f.method(src, 0x08u, {}), 0u);
    }
}

// =====================================================================================
// 用例 ⑧（可选）：真实 SAKURA1.X
// =====================================================================================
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
    lift_test::g_current_case = "d3dx9/mesh-hierarchy · sample";
    std::vector<std::uint8_t> file;
    if (!readWholeFile(path, &file)) {
        lift_test::failf(__FILE__, __LINE__, "读不到样本 %s", path);
        return;
    }
    std::printf("sample: %s（%zu 字节）\n", path, file.size());
    Harness h;
    LIFT_CHECK(h.up());
    if (h.device == 0 || h.alloc_obj == 0) return;
    const std::uint32_t x_ea = h.f.placeBytes(file);
    h.resetRecorders();
    const std::uint32_t heap_before = h.f.m.heap().bytesInUse();
    lift::RunResult r;
    const std::uint32_t hr = h.callLoad(x_ea, static_cast<std::uint32_t>(file.size()), kExpectedOptions, &r);
    LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
    LIFT_CHECK_EQ_U32(hr, 0u);
    LIFT_CHECK_EQ_U32(h.frameCalls(), 1u);
    LIFT_CHECK_EQ_U32(h.meshCalls(), 1u);
    LIFT_CHECK_EQ_U32(h.outAnim(), 0u);
    LIFT_CHECK(h.guestString(h.name_scratch, 32u) == "Line001");
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.rec + 0x0Cu), 1u);
    LIFT_CHECK_EQ_U32(h.f.m.mem().rd32(h.rec + 0x10u), 0x112u);  // 回调内部读到的 GetFVF
    LIFT_CHECK(h.guestString(h.tex_scratch, 32u) == "sakura1.BMP");
    const std::uint32_t mesh = h.meshObject();
    LIFT_CHECK_NE_U32(mesh, 0u);
    if (mesh == 0) return;
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x18u, {}), 0x112u);
    const std::uint32_t verts = h.f.method(mesh, 0x14u, {});
    const std::uint32_t faces = h.f.method(mesh, 0x10u, {});
    LIFT_CHECK_EQ_U32(verts, 96u);
    LIFT_CHECK_EQ_U32(faces, 92u);
    std::printf("sample readings: frame=\"%s\" materials=%u texture=\"%s\" vertices=%u faces=%u fvf=0x%03X\n",
                h.guestString(h.name_scratch, 32u).c_str(),
                static_cast<unsigned>(h.f.m.mem().rd32(h.rec + 0x0Cu)),
                h.guestString(h.tex_scratch, 32u).c_str(), verts, faces,
                h.f.method(mesh, 0x18u, {}));
    LIFT_CHECK_EQ_U32(h.f.method(mesh, 0x08u, {}), 0u);
    LIFT_CHECK(!h.f.m.cpu().com->find(mesh));
    LIFT_CHECK_EQ_U32(h.f.m.heap().bytesInUse(), heap_before);
}

}  // namespace

int main() {
    using namespace lift_test;
    caseLoadSynthetic();      // ① 合成资产：帧树 / 容器 / ID3DXMesh（含 ABI 哨兵 + IB 内容）
    caseBadMagic();           // ② 坏 magic：零回调 + 出参不动
    caseUnsupportedFvf();     // ③ fvf==0：负数 + log 点名
    caseUnimplementedSlot();  // ④ 未实现槽：loud trap + 出参未写
    caseQueryInterface();     // ⑤ QI：两个 IID 接受、随手 GUID 拒绝
    caseVtableSentinel();     // ⑥ +0x70 真实 / +0x74 哨兵
    caseFrameFind();          // ⑦ D3DXFrameFind：布局 / 次序 / 未命中 / loud 失败面
    caseCloneAddNormal();     // ⑩-a CloneMeshFVF 的加 NORMAL 加宽：布局 / 新 NORMAL 置 0 / 异 FVF trap
    caseComputeNormals();     // ⑩-b D3DXComputeNormals：面法线 / 平均 / adjacency 偏差 / 失败面

    const char* sample = std::getenv("LIFT_D3DX_X_SAMPLE");
    if (sample == nullptr || *sample == '\0') {
        // ★ 只跳过"真资产段"：合成断言已经跑完 ⇒ 这里必须走 finish（Passed），⛔ 不是 LIFT_SKIP(77)。
        std::printf("sample 未设置（LIFT_D3DX_X_SAMPLE），跳过真资产段；合成用例已跑\n");
        return finish("d3dx9-mesh");
    }
    caseSample(sample);  // ⑦ 真实资产
    return finish("d3dx9-mesh");
}
