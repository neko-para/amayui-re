// emulator-lift · D3DX9 mesh 簇的**状态层**（`ID3DXMesh` 的 guest 状态块 + 数据上传 + 查询）
//
// ★ 分工（与 D3DXSprite 同形）：本文件**不认 COM** —— 对象 / vtable / refcount 在 `runtime/com.h`，
//   方法 shim 在 `shims/d3dx9_mesh.cpp`；解析后的模型在 `runtime/d3dx9_x.h`。
// ★ 状态块落在 **guest 堆**（magic `'MSH1'`），EA 挂在对象的 `obj+8`（`ComRegistry::createObject(..., user)`）
//   ⇒ 生命周期跟 refcount 走（`on_zero` = `destroyMeshState`）。
// ★ **VB / IB 对象不在这里建**：本模块是 runtime，不认识 shims 的导出面。调用方
//   （`shims/d3dx9_mesh.cpp`）先用 `shims/d3d9_buffers.h` 的工厂把对象建出来，再把对象 EA 交给
//   `createMeshState`；本模块只按对象 EA 找回 `d3d9::*BufferInfoOfState` 的数据区并写字节。
// ★ 引用所有权：mesh **拥有** VB / IB 各一份引用（建对象时的 refcount 1）。`destroyMeshState`
//   用 `releaseIf(EA, 建对象那一刻的代际)` 还回去 —— 代际校验是为了不把 EA 被复用后的新占有者减掉。
// ★ 为什么是 FVF 形态而不是顶点声明形态：解析器把 `.x` 收成 `XYZ|NORMAL|TEX1..n` 的规范 FVF
//   （`d3dx9_x.h` 的契约）。`DrawSubset` 走 `d3d9_pipeline` 的 **FVF 路**（`setFVF/setStreamSource/
//   setIndices/drawIndexedPrimitive`），与游戏自己的渲染路同一条。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "win32-obj/d3dx9_x.h"

namespace lift {

struct X86;

namespace d3dx9 {

// D3DXERR_INVALIDDATA = MAKE_DDHRESULT(2905) = 0x88760B59（`_FACDD = 0x876`；SDK d3dx9.h）
constexpr std::uint32_t kMeshInvalidData = 0x88760B59u;
// E_OUTOFMEMORY（winerror.h）
constexpr std::uint32_t kMeshOutOfMemory = 0x8007000Eu;

// ---- D3DFVF_*（SDK d3d9types.h 的枚举值；本模块只按**字节布局**解释，不碰流水线）----
// 位置分量：XYZ=3 float / XYZRHW=4 float / XYZB1..B5=3+N float；NORMAL/PSIZE/DIFFUSE/SPECULAR
// 跟在位置之后，TEXCOORD0..n 在最后（低 16 位是位标志，纹理坐标套数在 8..11 位、每套的大小
// 在 16+2i 的两位）。★ 这是"加 NORMAL"加宽唯一需要的布局知识：新 NORMAL 插在 POSITION 之后。
constexpr std::uint32_t kD3dFvfPositionMask = 0x00Eu;
constexpr std::uint32_t kD3dFvfXyz = 0x002u;
constexpr std::uint32_t kD3dFvfNormal = 0x010u;
constexpr std::uint32_t kD3dFvfPSize = 0x020u;
constexpr std::uint32_t kD3dFvfDiffuse = 0x040u;
constexpr std::uint32_t kD3dFvfSpecular = 0x080u;
constexpr std::uint32_t kD3dFvfTexCountMask = 0xF00u;

// guest 状态块（'MSH1'）。布局是本簇**私有**的簿记，guest 只通过方法拿到值。
constexpr std::uint32_t kMeshMagicValue = 0x3148534Du;  // 'MSH1'
constexpr std::uint32_t kMeshStateBytes = 72u;
enum MeshStateOff : std::uint32_t {
    kMsMagic = 0,
    kMsDevice = 4,
    kMsNumVertices = 8,
    kMsNumFaces = 12,
    kMsStride = 16,
    kMsFvf = 20,
    kMsOptions = 24,
    kMsVertexBuffer = 28,
    kMsVertexGeneration = 32,
    kMsIndexBuffer = 36,
    kMsIndexGeneration = 40,
    kMsIndexFormat = 44,   // D3DFMT_INDEX16(101) / D3DFMT_INDEX32(102)
    kMsAttribTable = 48,   // D3DXATTRIBUTERANGE[attrib_count]（0x14 B 一项）
    kMsAttribCount = 52,
    kMsAttrBuffer = 56,    // DWORD[num_faces]（逐面 material id）
    kMsDecl = 60,          // D3DVERTEXELEMENT9[decl_count]（末尾含 D3DDECL_END）
    kMsDeclCount = 64,
    kMsAttrLocked = 68,
};

// `D3DXATTRIBUTERANGE`（0x14 = 20 B）：AttribId / FaceStart / FaceCount / VertexStart / VertexCount。
struct AttributeRange {
    std::uint32_t attrib_id = 0;
    std::uint32_t face_start = 0;
    std::uint32_t face_count = 0;
    std::uint32_t vertex_start = 0;
    std::uint32_t vertex_count = 0;
};

struct MeshInfo {
    std::uint32_t state = 0;
    std::uint32_t device = 0;
    std::uint32_t num_vertices = 0;
    std::uint32_t num_faces = 0;
    std::uint32_t stride = 0;
    std::uint32_t fvf = 0;
    std::uint32_t options = 0;
    std::uint32_t vertex_buffer = 0;
    std::uint32_t index_buffer = 0;
    std::uint32_t index_format = 0;
    std::uint32_t attrib_count = 0;
    std::uint32_t decl_count = 0;
    bool attr_locked = false;
};

// ---------------------------------------------------------------------------------------
// 建 / 销毁 / 查询
// ---------------------------------------------------------------------------------------
// 建状态块 + 属性缓冲 + 属性范围表 + 顶点声明块（**不建 COM 对象、不写 VB/IB 数据**）。
// 前置（调用方保证）：`mesh.num_vertices/num_faces > 0`、`mesh.stride > 0`、`mesh.fvf != 0`、
// `mesh.vertex_bytes.size() == num_vertices*stride`、`mesh.indices.size() == num_faces*3`、
// `mesh.face_attrib.size() == num_faces`、`index_format ∈ {101,102}`、VB/IB 对象 EA 非 0。
// 失败 ⇒ 0 + `*why`；`*oom`（可空）= true 表示 guest 堆不够（调用方必须报"资源耗尽"，⛔ 不是缺口）。
std::uint32_t createMeshState(X86& cpu, std::uint32_t device_object, std::uint32_t vertex_buffer_object,
                              std::uint32_t index_buffer_object, std::uint32_t index_format,
                              const d3dx9x::Mesh& mesh, std::uint32_t options, std::string* why,
                              bool* oom = nullptr);

bool meshInfoOfState(X86& cpu, std::uint32_t state, MeshInfo* out, std::string* why);
bool meshInfo(X86& cpu, std::uint32_t object, MeshInfo* out, std::string* why);

// 释放状态块 + 属性缓冲 + 范围表 + 声明块，并把 VB/IB 各一份引用还回去（重复调用安全）。
void destroyMeshState(X86& cpu, std::uint32_t state);

// 把 `mesh.vertex_bytes` / `mesh.indices`（uint32 序列，按 `index_format` 落 16/32 位）写进
// 已经建好的 VB / IB（数据区由 `d3d9::*BufferInfoOfState` 取）。失败 ⇒ false + why。
bool uploadMeshData(X86& cpu, std::uint32_t state, const d3dx9x::Mesh& mesh, std::string* why);

// 同布局克隆（`CloneMeshFVF` 的"同 FVF"那一档）：从 `src_state` 读出顶点 / 索引 / 属性字节，
// 写进**调用方已建好**的新 VB/IB，并建一个新状态块。⛔ 不建 COM 对象（调用方建）。
std::uint32_t duplicateMeshState(X86& cpu, std::uint32_t src_state, std::uint32_t vertex_buffer_object,
                                 std::uint32_t index_buffer_object, std::uint32_t options, std::string* why,
                                 bool* oom = nullptr);

// `CloneMeshFVF` 的**加 NORMAL 加宽**（源无 NORMAL、目标 = 源|D3DFVF_NORMAL）：
// dst FVF = src.fvf | NORMAL、dst stride = src.stride + 12（NORMAL 插在 POSITION 之后）；
// 逐顶点按 FVF 属性顺序把源字段拷到目标布局的同一 (usage, usage_index)，新 NORMAL 置 0；
// 索引 / 逐面 material id 原样复制，属性范围表也从源**逐项**复制（⛔ 不按 face_attrib 重新分组：
// 加宽的语义是"换顶点布局、其余不动"）。
// 前置：源 FVF 无 NORMAL（否则 why 点名，⛔ 不静默把它当同布局克隆）；VB/IB 由调用方按
// **dst** stride/长度建好（本函数不接管它们的引用；失败时由调用方 release）。
// 失败 ⇒ 0 + why；`*oom` 同 `duplicateMeshState`。
std::uint32_t cloneMeshAddNormal(X86& cpu, std::uint32_t src_state, std::uint32_t vertex_buffer_object,
                                 std::uint32_t index_buffer_object, std::uint32_t options, std::string* why,
                                 bool* oom = nullptr);

// `D3DXComputeNormals(pMesh, pAdjacency)` 的数据面：读 VB/IB，逐面
// `normalize(cross(p1-p0, p2-p0))`（★ 本线的选择：LH + 默认 CW 前向；先归一化**面**法线再加权
// ⇒ 等权、⛔ 不按面积加权；真 DLL 未对拍 ⇒ `residual-api/3d-gap.md` §6 #2 待核），
// 按**顶点号**累加后再归一化写回 NORMAL 分量。
// `adjacency_ea != 0` ⇒ 本线**忽略**（warn 记偏差，⛔ 不静默使用 adjacency / point reps）。
// 返回 HRESULT：成功 = kOk；状态 / 数据不可用 = kInvalidCall；
// 无 NORMAL / FVF 布局与 stride 不符 / 索引越界 / 退化面 = kMeshInvalidData（`why` 点名）。
std::uint32_t computeNormals(X86& cpu, std::uint32_t state, std::uint32_t adjacency_ea, std::string* why);

// ---- 单字段查询（状态坏 ⇒ 0；调用方负责先 requireMesh）----
std::uint32_t meshNumVertices(X86& cpu, std::uint32_t state);
std::uint32_t meshNumFaces(X86& cpu, std::uint32_t state);
std::uint32_t meshFvf(X86& cpu, std::uint32_t state);
std::uint32_t meshStride(X86& cpu, std::uint32_t state);
std::uint32_t meshOptions(X86& cpu, std::uint32_t state);
std::uint32_t meshDevice(X86& cpu, std::uint32_t state);
std::uint32_t meshVertexBuffer(X86& cpu, std::uint32_t state);
std::uint32_t meshIndexBuffer(X86& cpu, std::uint32_t state);

// VB / IB 的数据区（对象 → 状态块 → 数据 EA）；失败 ⇒ false + why。
bool meshVertexBufferData(X86& cpu, std::uint32_t state, std::uint32_t* length, std::uint32_t* data_ea,
                          std::string* why);
bool meshIndexBufferData(X86& cpu, std::uint32_t state, std::uint32_t* length, std::uint32_t* data_ea,
                         std::string* why);

// ---- 属性表 ----
bool meshAttributeTable(X86& cpu, std::uint32_t state, std::vector<AttributeRange>* out, std::string* why);
// `GetAttributeTable`：`table_ea == 0` ⇒ 只回填数量（S_OK）；`*size < count` ⇒ D3DXERR_INVALIDDATA。
std::uint32_t meshGetAttributeTable(X86& cpu, std::uint32_t state, std::uint32_t table_ea,
                                    std::uint32_t size_ea, std::string* why);
std::uint32_t meshSetAttributeTable(X86& cpu, std::uint32_t state, std::uint32_t table_ea, std::uint32_t count,
                                    std::string* why);

// `GetDeclaration`：把状态块里的 D3DVERTEXELEMENT9[]（含末尾 D3DDECL_END）拷到 `out_ea`。
std::uint32_t meshDeclaration(X86& cpu, std::uint32_t state, std::uint32_t out_ea, std::string* why);

// ---- 锁定（转发到既有 d3d9 缓冲锁定语义；属性缓冲是本簇自己的一块 guest 内存）----
std::uint32_t meshLockVertexBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                   std::string* why);
std::uint32_t meshUnlockVertexBuffer(X86& cpu, std::uint32_t state, std::string* why);
std::uint32_t meshLockIndexBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                  std::string* why);
std::uint32_t meshUnlockIndexBuffer(X86& cpu, std::uint32_t state, std::string* why);
std::uint32_t meshLockAttributeBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                      std::string* why);
std::uint32_t meshUnlockAttributeBuffer(X86& cpu, std::uint32_t state, std::string* why);

// `ID3DXMesh::DrawSubset`：按属性范围设 FVF / stream / indices 并走 `d3d9::drawIndexedPrimitive`。
// 找不到该 attrib_id 的范围 ⇒ S_OK（什么也不画，真机同义）。返回 HRESULT。
std::uint32_t meshDrawSubset(X86& cpu, std::uint32_t state, std::uint32_t attrib_id, std::string* why);

// ---------------------------------------------------------------------------------------
// `D3DXFrameFind`（`D3DXFRAME` 帧树在 **guest 侧**，loader 只写链接字段）
// ---------------------------------------------------------------------------------------
// 布局（SDK `d3dx9anim.h:107-114` 的 D3DXFRAME）：Name = **LPSTR 指针** @+0x00、
//   TransformationMatrix = +0x04..+0x43、pMeshContainer = +0x44、pFrameSibling = +0x48、
//   pFrameFirstChild = +0x4C。loader（`shims/d3dx9_mesh.cpp`）只写 +0x04/+0x44/+0x48/+0x4C；
//   Name 由 guest 的 CreateFrame 自己分配 + 写指针。
// 遍历次序 = **本节点 → `+0x4C` 子树 → `+0x48` 兄弟**（先序）；精确 `strcmp`（区分大小写、不做前缀）。
// ★ 上限是**本线的偏差**（真 DLL 对环 / 畸形树的行为未取证）：超限 ⇒ false + why
//   （shim 侧升级为 loud trap），⛔ 不静默返回 0 —— "没找到"与"帧树坏了"必须分开。
constexpr std::uint32_t kFrameNameOff = 0x00u;
constexpr std::uint32_t kFrameSiblingOff = 0x48u;
constexpr std::uint32_t kFrameFirstChildOff = 0x4Cu;
constexpr std::uint32_t kFrameBytes = 0x50u;  // D3DXFRAME 的最小可用前缀
constexpr std::uint32_t kFrameFindMaxNameBytes = 256u;
constexpr std::uint32_t kFrameFindMaxDepth = 64u;      // 子帧嵌套深度（根 = 0）
constexpr std::uint32_t kFrameFindMaxNodes = 100000u;  // 访问节点总数（防兄弟环）

// `D3DXFrameFind(root, name)`：命中 ⇒ `*out = frame EA`、true；未命中 ⇒ `*out = 0`、true。
// 参数错误（root / name 为空、字符串不可读或超过 `kFrameFindMaxNameBytes`、帧节点不可读）
// 或超限 ⇒ false + why（`*out` 置 0）。
bool frameFind(X86& cpu, std::uint32_t root_ea, std::uint32_t name_ea, std::uint32_t* out,
               std::string* why);

}  // namespace d3dx9
}  // namespace lift
