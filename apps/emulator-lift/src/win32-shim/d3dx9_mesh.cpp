// emulator-lift · `d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory` + `ID3DXMesh`（D3DX mesh 簇）
//
// =====================================================================================
// 一、这个导出做什么（契约来源：`.tmp/d3dx-mesh/{design,contract,landing}.md`）
//
//   HRESULT D3DXLoadMeshHierarchyFromXInMemory(const void* pData, DWORD SizeOfData, DWORD MeshOptions,
//                                              IDirect3DDevice9* pD3DDevice,
//                                              ID3DXAllocateHierarchy* pAllocateHierarchy,
//                                              ID3DXLoadUserData* pLoadUserData,
//                                              D3DXFRAME** ppFrameHierarchy,
//                                              ID3DXAnimationController** ppAnimController);
//
//   ① **先在宿主侧把 `.x` 解析完**（`runtime/d3dx9_x.h`）：失败 ⇒ 负数 + 一行 warn，**零 guest 回调**
//      （"无半成品"由解析器保证；坏数据不会留下半棵帧树）。
//   ② 再经 **guest 的 4 槽 `ID3DXAllocateHierarchy`** 建帧树 / mesh container：
//      ABI = **`__stdcall`，`this` 是第 1 个栈参数**（不是 ECX）——
//      证据 = 原始 PE vtable @0x526CD0 的四个目标 + `retn 0xC / 0x24 / 8 / 8`
//      （`contract.md` §3.1/§3.2；`this` 计入 `retn` ⇒ 回调帧是 `[esp+4]=this`）。
//      ⇒ 本文件用 `GuestCallStack::start()` 铺 `{pAlloc, ...}`，`cleanup_bytes = 4 + retn 字节数`。
//   ③ 帧树 / 容器的**字段归属**（父级裁决，`design.md` §1.3 + `contract.md` §2.5/§5d）：
//      · loader **只写** `frame+0x04(TransformationMatrix)` / `+0x44(pMeshContainer)` /
//        `+0x48(pFrameSibling)` / `+0x4C(pFrameFirstChild)`；⛔ 不写 `frame+0x00(Name)`
//        （游戏 `CreateFrame` 自己 memcpy）、⛔ 不碰 `frame+0x50+`（游戏派生字段）。
//      · container 只写 `+0x20(pNextMeshContainer)`；⛔ 不写 `0x04..0x1C`（游戏自己清零/填）。
//   ④ `*ppFrameHierarchy = 根帧`、`*ppAnimController = 0`（本资产无 Animation；游戏 4 个读点都判空）。
//   ⑤ 回调次序（文档不规定；本实现在报告里显式声明）：**先建本帧 → 再建子帧（前序）→ 最后挂 container**。
//   ⑥ 失败回滚：构建期失败（回调返回负数 / 返回的 EA 非法 / 建对象失败）⇒ 逆序调
//      `DestroyMeshContainer` / `DestroyFrame`。⚠ 这条是**自洽选择**（真 DLL 是否回滚未取证）。
//
// =====================================================================================
// 二、`ID3DXMesh`（29 槽 = `ID3DXBaseMesh` 20 + `ID3DXMesh` 9）
//
//   槽序 = SDK `d3dx9mesh.h:309-382`（`DECLARE_INTERFACE_(ID3DXMesh, ID3DXBaseMesh)` 的**字面顺序**）：
//   0x00 QI / 0x04 AddRef / 0x08 Release / 0x0C DrawSubset / 0x10 GetNumFaces / 0x14 GetNumVertices /
//   0x18 GetFVF / 0x1C GetDeclaration / 0x20 GetNumBytesPerVertex / 0x24 GetOptions / 0x28 GetDevice /
//   0x2C CloneMeshFVF / 0x30 CloneMesh / 0x34 GetVertexBuffer / 0x38 GetIndexBuffer /
//   0x3C LockVertexBuffer / 0x40 UnlockVertexBuffer / 0x44 LockIndexBuffer / 0x48 UnlockIndexBuffer /
//   0x4C GetAttributeTable / 0x50 ConvertPointRepsToAdjacency / 0x54 ConvertAdjacencyToPointReps /
//   0x58 GenerateAdjacency / 0x5C UpdateSemantics / 0x60 LockAttributeBuffer / 0x64 UnlockAttributeBuffer /
//   0x68 Optimize / 0x6C OptimizeInplace / 0x70 SetAttributeTable。
//   ★ 已实现：IUnknown + DrawSubset · GetNumFaces/GetNumVertices/GetFVF · GetDeclaration ·
//     GetNumBytesPerVertex/GetOptions/GetDevice · CloneMeshFVF（**同 FVF + "加 NORMAL"加宽**，见下）·
//     GetVertexBuffer/GetIndexBuffer · Lock/Unlock VB/IB · GetAttributeTable · Lock/Unlock
//     AttributeBuffer · SetAttributeTable。
//   ★ 未实现（显式 `nullptr` ⇒ `comUnsupported` 的 loud trap）：CloneMesh · ConvertPointRepsToAdjacency ·
//     ConvertAdjacencyToPointReps · GenerateAdjacency · UpdateSemantics · Optimize · OptimizeInplace。
//   ★ **vtable 上界**：按 SDK 槽序实现到 `+0x70 SetAttributeTable`（真实接口的最后槽，已实现）；
//     `+0x74` 是**接口外**的一条显式哨兵（vtable 不提前结束；guest 越界 `call [vtbl+0x74]` 会打印
//     iface+偏移后停机器，而不是读到堆里的下一个 DWORD）。
//
//   `IID_ID3DXMesh` / `IID_ID3DXBaseMesh`：SDK `d3dx9mesh.h:27-28` 的 `DEFINE_GUID` **逐字段抄**
//   （`constexpr std::uint8_t[16]`，内存字节序），⛔ 不凭记忆。
// =====================================================================================
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/com.h"
#include "win32-obj/d3d9.h"
#include "win32-obj/d3d9_pipeline.h"
#include "win32-obj/d3dx9_mesh.h"
#include "win32-obj/d3dx9_sprite.h"  // kOk / kInvalidArg / kInvalidCall / kFail（同一套 HRESULT，⛔ 不重定义）
#include "win32-obj/d3dx9_x.h"
#include "core/exec.h"
#include "core/guest_call.h"
#include "core/heap.h"
#include "core/d3d_log.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/x86.h"
#include "win32-shim/d3d9_buffers.h"
#include "win32-shim/register.h"

namespace lift {
namespace {

// HRESULT 常量：`kOk / kFail / kInvalidArg / kInvalidCall / kNoInterface` 来自
// `runtime/d3dx9_sprite.h`（同一套值，⛔ 不另定义）；`kMeshInvalidData / kMeshOutOfMemory` 来自
// `runtime/d3dx9_mesh.h`。这里一次引入，下面按短名用（同一命名空间内的既有写法）。
using d3dx9::kFail;
using d3dx9::kInvalidArg;
using d3dx9::kInvalidCall;
using d3dx9::kMeshInvalidData;
using d3dx9::kMeshOutOfMemory;
using d3dx9::kNoInterface;
using d3dx9::kOk;

// =====================================================================================
// 日志 / 响亮拒绝（本 TU 私有；语义与 `shims/d3dx9.cpp` 的 d3dxLog/d3dxTrap 同形）
// ★ 为什么不共享：那些 helper 在 `d3dx9.cpp` 的匿名 namespace 里（别的 TU 链接不到）。
//   复制的是**同一条停机语义**（stderr + 寄存器 + stop_why + stop_kind + 计数），不是业务规则。
// =====================================================================================
// ★ 逐调用日志 = **编译期开关** `LIFT_D3D9_LOG`（`core/d3d_log.h`），**默认 OFF**：
//   OFF 档调用点整体消失（实参不求值）；ON 档 + `--log-level debug` 才可见。
#if LIFT_D3D9_LOG_ON
[[maybe_unused]] void meshLogImpl(const char* method, const char* fmt, ...) {
    // ★ 逐调用日志在 Debug ⇒ 默认 warn 下不可见；先判可见性再拼前缀（同 `d3dxLog`）。
    if (!logVisible(LogLevel::Debug, LogD3dx9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3dx9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Debug, LogD3dx9, prefix, fmt, ap);
    va_end(ap);
}
#define meshLog(...) meshLogImpl(__VA_ARGS__)
#else
#define meshLog(...) ((void)sizeof(::lift::d3d_log_detail::discard(__VA_ARGS__)))
#endif

void meshWarn(const char* method, const char* fmt, ...) {
    if (!logVisible(LogLevel::Warn, LogD3dx9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3dx9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Warn, LogD3dx9, prefix, fmt, ap);
    va_end(ap);
}

void meshTrap(X86& cpu, const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== unimplemented D3DX9 call ===\n  %s\n  reason: ", method);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n  （⛔ 不静默返回 0；槽级缺口由 comUnsupported 报 iface+偏移）\n");
    dumpRegisters(cpu, stderr);
    dumpGuestStack(cpu, stderr, 24);
    cpu.running = false;
    cpu.stop_why = "unimplemented D3DX9 call";
    cpu.stop_kind = HostStopKind::Trap;
    ++cpu.shim.unimplemented_calls;
}

// 资源耗尽（**不是** unimplemented）：guest 堆不够。与 `shims/d3dx9.cpp` 的 d3dxResourceStop 同口径。
void meshResourceStop(X86& cpu, const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== D3DX 资源耗尽（不是 unimplemented）===\n  %s\n  reason: ", method);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr,
                 "\n  （真机语义 = E_OUTOFMEMORY；本线在此硬停：guest 的失败分支会 throw C++ 异常"
                 "（0xE06D7363）⇒ 撞上未实现的 kernel32!RaiseException）\n");
    dumpRegisters(cpu, stderr);
    dumpGuestStack(cpu, stderr, 24);
    cpu.running = false;
    cpu.stop_why = "D3DX 资源耗尽";
    cpu.stop_kind = HostStopKind::ResourceExhausted;
    // ⛔ 不 ++cpu.shim.unimplemented_calls：这不是缺口。
}

// `D3DXFrameFind` 的失败面：参数非法 / 帧树畸形（环 / 超上限）。
// ★ 真 DLL 对 NULL root / 坏帧树的行为未取证（大概率访问违例）；本线**响亮停**：
//   ⛔ 不返回 NULL 冒充"名字没找到"——正常未命中是 NULL + 不停机，帧树坏必须能区分。
void meshFrameFindStop(X86& cpu, const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== invalid D3DX frame tree ===\n  %s\n  reason: ", method);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n  （⛔ 不静默返回 NULL；正常未命中会返回 NULL 且不停机）\n");
    dumpRegisters(cpu, stderr);
    dumpGuestStack(cpu, stderr, 24);
    cpu.running = false;
    cpu.stop_why = "invalid D3DX frame tree";
    cpu.stop_kind = HostStopKind::Trap;
    // ⛔ 不 ++cpu.shim.unimplemented_calls：这不是"未实现"，是 guest 参数 / 帧树非法。
}

bool sameGuid(X86& cpu, std::uint32_t ea, const std::uint8_t (&want)[16]) {
    if (ea == 0 || !cpu.mem->committed(ea, 16)) return false;
    std::uint8_t got[16];
    cpu.mem->readBytes(ea, got, sizeof(got));
    for (int i = 0; i < 16; ++i)
        if (got[i] != want[i]) return false;
    return true;
}

// IID_ID3DXBaseMesh = {7ED943DD-52E8-40B5-A8D8-76685C406330}（SDK d3dx9mesh.h:27）
constexpr std::uint8_t kIidID3DXBaseMesh[16] = {0xDD, 0x43, 0xD9, 0x7E, 0xE8, 0x52, 0xB5, 0x40,
                                                0xA8, 0xD8, 0x76, 0x68, 0x5C, 0x40, 0x63, 0x30};
// IID_ID3DXMesh = {4020E5C2-1403-4929-883F-E2E849FAC195}（SDK d3dx9mesh.h:28）
constexpr std::uint8_t kIidID3DXMesh[16] = {0xC2, 0xE5, 0x20, 0x40, 0x03, 0x14, 0x29, 0x49,
                                            0x88, 0x3F, 0xE2, 0xE8, 0x49, 0xFA, 0xC1, 0x95};
// IID_IUnknown = {00000000-0000-0000-C000-000000000046}
constexpr std::uint8_t kIidUnknown[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

// ---- D3DXMESH_*（SDK d3dx9mesh.h:46-70）本线真正读的位 ----
constexpr std::uint32_t kD3dxMesh32Bit = 0x0001u;
constexpr std::uint32_t kD3dxMeshVbSystemMem = 0x0010u;
constexpr std::uint32_t kD3dxMeshVbManaged = 0x0020u;
constexpr std::uint32_t kD3dxMeshVbWriteOnly = 0x0040u;
constexpr std::uint32_t kD3dxMeshVbDynamic = 0x0080u;
constexpr std::uint32_t kD3dxMeshIbSystemMem = 0x0100u;
constexpr std::uint32_t kD3dxMeshIbManaged = 0x0200u;
constexpr std::uint32_t kD3dxMeshIbWriteOnly = 0x0400u;
constexpr std::uint32_t kD3dxMeshIbDynamic = 0x0800u;

// ---- D3D 常量（d3d9types.h）----
constexpr std::uint32_t kD3dPoolDefault = 0u;
constexpr std::uint32_t kD3dPoolManaged = 1u;
constexpr std::uint32_t kD3dPoolSystemMem = 2u;
constexpr std::uint32_t kD3dUsageWriteOnly = 0x0008u;
constexpr std::uint32_t kD3dUsageDynamic = 0x0200u;
constexpr std::uint32_t kD3dFmtIndex16 = 101u;
constexpr std::uint32_t kD3dFmtIndex32 = 102u;

// `.x` 输入上限（防一个坏 size 把宿主撑爆；游戏实际 3678 B）。
constexpr std::uint32_t kMaxXFileBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxNameBytes = 4096u;

// `CloneMeshFVF` 的 `pDevice == NULL` ⇒ 用源 mesh 的设备（D3DX 文档语义）。
constexpr std::uint32_t kNoParent = 0xFFFFFFFFu;

void bufferUsagePoolFor(std::uint32_t options, bool vertex, std::uint32_t* usage, std::uint32_t* pool) {
    if (vertex) {
        *pool = (options & kD3dxMeshVbSystemMem) ? kD3dPoolSystemMem
                : (options & kD3dxMeshVbManaged) ? kD3dPoolManaged
                                                 : kD3dPoolDefault;
        *usage = ((options & kD3dxMeshVbDynamic) ? kD3dUsageDynamic : 0u) |
                 ((options & kD3dxMeshVbWriteOnly) ? kD3dUsageWriteOnly : 0u);
    } else {
        *pool = (options & kD3dxMeshIbSystemMem) ? kD3dPoolSystemMem
                : (options & kD3dxMeshIbManaged) ? kD3dPoolManaged
                                                 : kD3dPoolDefault;
        *usage = ((options & kD3dxMeshIbDynamic) ? kD3dUsageDynamic : 0u) |
                 ((options & kD3dxMeshIbWriteOnly) ? kD3dUsageWriteOnly : 0u);
    }
}

// ---------------------------------------------------------------------------------------
// `ID3DXMesh` 方法表（定义在文件下半段）
// ---------------------------------------------------------------------------------------
const std::vector<ComMethod>& meshMethods();

// 从 `this` 取 mesh 状态块；不是我们的对象 / 状态坏 ⇒ loud trap（返回 0）。
std::uint32_t requireMesh(X86& cpu, ShimCall& call, const char* method) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        meshTrap(cpu, method, "this=0x%08X 不是本模块建的 ID3DXMesh 对象", self);
        return 0;
    }
    const std::uint32_t state = cpu.com->userOf(self);
    if (state == 0) {
        meshTrap(cpu, method, "ID3DXMesh 对象 0x%08X 的 obj+8 没有状态块", self);
        return 0;
    }
    d3dx9::MeshInfo info;
    std::string why;
    if (!d3dx9::meshInfoOfState(cpu, state, &info, &why)) {
        meshTrap(cpu, method, "ID3DXMesh 对象 0x%08X 的状态块不可用：%s", self, why.c_str());
        return 0;
    }
    return state;
}

std::uint32_t createMeshObject(X86& cpu, std::uint32_t state) {
    if (!cpu.com) return 0;
    const std::uint32_t obj = cpu.com->createObject(cpu, "ID3DXMesh", meshMethods(), state,
                                                    &d3dx9::destroyMeshState);
    if (obj == 0) d3dx9::destroyMeshState(cpu, state);  // 半成品不留在 guest 堆
    return obj;
}

// =====================================================================================
// 三、loader：宿主侧计划（解析结果 → 前序帧表 + container 表）
// =====================================================================================
struct FrameNode {
    std::uint32_t parent = kNoParent;
    const d3dx9x::Frame* source = nullptr;
    std::vector<std::uint32_t> children;
    std::vector<std::uint32_t> containers;  // ContainerPlan 下标
};

struct ContainerPlan {
    std::uint32_t frame = 0;  // FrameNode 下标
    const d3dx9x::Mesh* source = nullptr;
    std::uint32_t index_format = 0;  // D3DFMT_INDEX16(101) / INDEX32(102)
    std::uint32_t object = 0;        // ID3DXMesh guest EA（0 = 还没建/已释放）
};

struct LoadCtx {
    d3dx9x::Document doc;
    std::vector<FrameNode> frames;
    std::vector<ContainerPlan> containers;

    std::uint32_t alloc = 0;
    std::uint32_t pp_frame = 0;
    std::uint32_t pp_anim = 0;
    std::uint32_t out_slot = 0;

    std::uint32_t create_frame_fn = 0;
    std::uint32_t create_container_fn = 0;
    std::uint32_t destroy_frame_fn = 0;
    std::uint32_t destroy_container_fn = 0;
    // ★ 给 `GuestCallStack::start` 的 `cleanup_bytes` = **本导出 shim 返回时要抬的栈字节**
    //   （`4 + argc*4` = 36；`guest_call.h:40-41`），**不是** guest 回调的 `ret n`。
    //   `ret n` 由 guest 自己弹；`resume()` 只负责回到 shim 的调用点。整条回调链共用这一个值。
    std::uint32_t stack_cleanup = 0;

    enum class Phase { Forward, Rollback } phase = Phase::Forward;
    enum class Await { None, CreateFrame, CreateContainer, DestroyFrame, DestroyContainer } awaiting = Await::None;
    std::size_t awaiting_index = 0;
    std::size_t next_op = 0;

    // 建成功的对象（创建顺序）：`first` = 是不是帧；rollback 逆序弹。
    std::vector<std::pair<bool, std::uint32_t>> created;
    std::vector<std::uint32_t> frame_ea;
    std::vector<std::uint32_t> first_child;
    std::vector<std::uint32_t> last_child;
    std::vector<std::uint32_t> last_container;  // 每个帧的 container 链尾
    std::uint32_t last_root_ea = 0;
    std::vector<std::uint32_t> container_ea;

    std::uint32_t fail_hr = 0;

    // 一次回调的临时 guest 内存（回调返回后释放；游戏回调是拷贝语义 —— 裁决 §7）
    std::uint32_t pending_name = 0;
    std::uint32_t pending_meshdata = 0;
    std::uint32_t pending_materials = 0;
    std::vector<std::uint32_t> pending_textures;
};

std::uint32_t allocGuestString(X86& cpu, const std::string& text) {
    const std::uint32_t bytes = static_cast<std::uint32_t>(text.size()) + 1u;
    const std::uint32_t ea = cpu.heap->alloc(bytes, /*zero=*/true);
    if (ea == 0) return 0;
    if (!text.empty()) cpu.mem->writeBytes(ea, text.data(), text.size());
    return ea;
}

void freeGuest(X86& cpu, std::uint32_t ea) {
    if (ea != 0 && cpu.heap) cpu.heap->free(ea);
}

bool hresultFailed(std::uint32_t hr) { return static_cast<std::int32_t>(hr) < 0; }

// ---- 计划：把解析后的树摊成"前序帧表 + container 表"（container 一律挂在自己的帧上）----
void appendFrame(const d3dx9x::Frame& frame, std::uint32_t parent, std::vector<FrameNode>* frames,
                 std::vector<ContainerPlan>* containers) {
    const std::uint32_t index = static_cast<std::uint32_t>(frames->size());
    FrameNode node;
    node.parent = parent;
    node.source = &frame;
    frames->push_back(node);
    // ★ 次序：先本帧 → 再子帧（前序）→ 最后 container（`design.md` §7 的自洽顺序）。
    for (const d3dx9x::Frame& child : frame.children) {
        const std::uint32_t before = static_cast<std::uint32_t>(frames->size());
        appendFrame(child, index, frames, containers);
        (*frames)[index].children.push_back(before);
    }
    for (const d3dx9x::Mesh& mesh : frame.meshes) {
        ContainerPlan plan;
        plan.frame = index;
        plan.source = &mesh;
        (*frames)[index].containers.push_back(static_cast<std::uint32_t>(containers->size()));
        containers->push_back(plan);
    }
}

// ---- `.x` 的语义校验（在**任何 guest 回调之前**做；失败 ⇒ D3DXERR_INVALIDDATA，零回调）----
std::string elementSummary(const d3dx9x::Mesh& mesh) {
    std::string out;
    for (const d3dx9x::Element& e : mesh.elements) {
        const char* usage = e.usage == 0u ? "POSITION" : e.usage == 3u ? "NORMAL"
                            : e.usage == 5u ? "TEXCOORD" : "usage?";
        out += out.empty() ? "" : " ";
        out += usage;
        out += std::to_string(e.usage_index);
    }
    return out;
}

bool validateMesh(const d3dx9x::Mesh& mesh, std::uint32_t options, ContainerPlan* plan, std::string* why) {
    if (mesh.num_vertices == 0 || mesh.num_faces == 0) {
        if (why) *why = "Mesh 的 nVertices / nFaces 为 0 ⇒ 拒绝（D3DXERR_INVALIDDATA）";
        return false;
    }
    if (mesh.stride == 0 || mesh.fvf == 0) {
        // ★ 这是**响亮拒绝**的一档：解析器把"映射不出规范 FVF"标成 fvf==0。成因不在这里硬编码
        //   （解析器没说死是哪一种），只点名要素；⛔ 不挑一个"差不多的" FVF 静默降级。
        if (why) {
            *why = "顶点声明未能映射到规范 FVF（要素：" + elementSummary(mesh) +
                   "）⇒ 拒绝（D3DXERR_INVALIDDATA）";
        }
        return false;
    }
    if (mesh.vertex_bytes.size() != static_cast<std::size_t>(mesh.num_vertices) * mesh.stride) {
        if (why) *why = "顶点字节数与 num_vertices*stride 不符";
        return false;
    }
    if (mesh.indices.size() != static_cast<std::size_t>(mesh.num_faces) * 3u) {
        if (why) *why = "索引数不是 num_faces*3（本线只接受三角形）";
        return false;
    }
    if (mesh.face_attrib.size() != mesh.num_faces) {
        if (why) *why = "face_attrib 数与 num_faces 不符";
        return false;
    }
    std::uint32_t max_index = 0;
    for (std::uint32_t index : mesh.indices) {
        if (index >= mesh.num_vertices) {
            if (why) *why = "索引 " + std::to_string(index) + " 越界（num_vertices=" +
                            std::to_string(mesh.num_vertices) + "）";
            return false;
        }
        if (index > max_index) max_index = index;
    }
    if ((options & kD3dxMesh32Bit) != 0) {
        plan->index_format = kD3dFmtIndex32;
    } else if (max_index > 0xFFFFu) {
        // D3DXMESH_32BIT 未置位 ⇒ D3DX 用 16 位索引；顶点数放不下 16 位索引时真机也建不出来。
        if (why) *why = "索引 " + std::to_string(max_index) +
                        " > 0xFFFF 但 MeshOptions 没有 D3DXMESH_32BIT ⇒ 拒绝（D3DXERR_INVALIDDATA）";
        return false;
    } else {
        plan->index_format = kD3dFmtIndex16;
    }
    return true;
}

bool validateDocument(const d3dx9x::Document& doc, std::uint32_t options,
                      const std::vector<FrameNode>& frames, std::vector<ContainerPlan>* containers,
                      std::string* why) {
    (void)frames;
    if (doc.roots.empty()) {
        if (why) *why = ".x 里没有 Frame 数据对象 ⇒ 没有可返回的帧层级";
        return false;
    }
    for (ContainerPlan& plan : *containers) {
        if (plan.source->num_vertices == 0) {
            if (why) *why = "Mesh 的 nVertices 为 0";
            return false;
        }
        if (!validateMesh(*plan.source, options, &plan, why)) return false;
    }
    // 名字长度（guest 堆上要分配）：解析器已经限制过输入总长，这里只兜底。
    for (const FrameNode& node : frames) {
        if (node.source->name.size() > kMaxNameBytes) {
            if (why) *why = "Frame 名超过 " + std::to_string(kMaxNameBytes) + " 字节";
            return false;
        }
    }
    return true;
}

// =====================================================================================
// 四、loader：回调链的状态机（续延驱动；见 runtime/guest_call.h）
// =====================================================================================
bool loadStep(X86& cpu, const std::shared_ptr<LoadCtx>& ctx, std::uint32_t callback_result,
              std::uint32_t* shim_result);

bool startCallback(X86& cpu, const std::shared_ptr<LoadCtx>& ctx, std::uint32_t fn,
                   const std::vector<std::uint32_t>& args, std::uint32_t cleanup_bytes, const char* api,
                   std::string* err) {
    auto continuation = [ctx](X86& c, std::uint32_t result, std::uint32_t* out) {
        return loadStep(c, ctx, result, out);
    };
    return cpu.calls->start(cpu, fn, args, cleanup_bytes, api, continuation, err);
}

void freePendingTemps(X86& cpu, LoadCtx& ctx) {
    freeGuest(cpu, ctx.pending_name);
    freeGuest(cpu, ctx.pending_meshdata);
    freeGuest(cpu, ctx.pending_materials);
    for (std::uint32_t ea : ctx.pending_textures) freeGuest(cpu, ea);
    ctx.pending_name = 0;
    ctx.pending_meshdata = 0;
    ctx.pending_materials = 0;
    ctx.pending_textures.clear();
}

void finishSuccess(X86& cpu, LoadCtx& ctx, std::uint32_t* shim_result) {
    // 成功：写根帧 + 空动画控制器（帧字段已在各回调的续延里写完）。
    if (!ctx.frames.empty()) cpu.mem->wr32(ctx.pp_frame, ctx.frame_ea[0]);
    cpu.mem->wr32(ctx.pp_anim, 0);
    freePendingTemps(cpu, ctx);
    freeGuest(cpu, ctx.out_slot);
    ctx.out_slot = 0;
    *shim_result = kOk;
}

void finishFailure(X86& cpu, LoadCtx& ctx, std::uint32_t* shim_result) {
    freePendingTemps(cpu, ctx);
    freeGuest(cpu, ctx.out_slot);
    ctx.out_slot = 0;
    // ★ 失败**不写** *ppFrameHierarchy / *ppAnimController（真机在此处的行为未取证；我们的契约是
    //   "失败 = 出参不动"，夹具按此断言）。
    *shim_result = ctx.fail_hr != 0 ? ctx.fail_hr : kFail;
}

// 建 container 回调的临时 guest 内存：Name / D3DXMESHDATA / D3DXMATERIAL[] / 纹理名串。
bool prepareContainerTemps(X86& cpu, LoadCtx& ctx, const d3dx9x::Mesh& mesh, std::uint32_t mesh_object,
                           std::string* why) {
    freePendingTemps(cpu, ctx);
    // ★ 解析模型不带 mesh 实例名（`d3dx9_x.h` 的 `Mesh` 没有 name 字段）⇒ 传空串。
    //   游戏的 `CreateMeshContainer` 只把它拷进 container+0x00（析构时 delete[]），没有消费者。
    ctx.pending_name = allocGuestString(cpu, std::string());
    if (ctx.pending_name == 0) {
        if (why) *why = std::string("分配 container Name 失败：") + cpu.heap->lastError();
        return false;
    }
    ctx.pending_meshdata = cpu.heap->alloc(8u, /*zero=*/true);
    if (ctx.pending_meshdata == 0) {
        if (why) *why = std::string("分配 D3DXMESHDATA 失败：") + cpu.heap->lastError();
        return false;
    }
    cpu.mem->wr32(ctx.pending_meshdata + 0x00u, 1u);  // Type = D3DXMESHTYPE_MESH
    cpu.mem->wr32(ctx.pending_meshdata + 0x04u, mesh_object);
    const std::uint32_t count = static_cast<std::uint32_t>(mesh.materials.size());
    if (count != 0) {
        ctx.pending_materials = cpu.heap->alloc(count * 0x48u, /*zero=*/true);
        if (ctx.pending_materials == 0) {
            if (why) *why = std::string("分配 D3DXMATERIAL[] 失败：") + cpu.heap->lastError();
            return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const d3dx9x::Material& m = mesh.materials[i];
            const std::uint32_t at = ctx.pending_materials + i * 0x48u;
            cpu.mem->writeBytes(at + 0x00u, m.diffuse, sizeof(m.diffuse));    // D3DMATERIAL9.Diffuse
            cpu.mem->writeBytes(at + 0x10u, m.ambient, sizeof(m.ambient));    // .Ambient
            cpu.mem->writeBytes(at + 0x20u, m.specular, sizeof(m.specular));  // .Specular
            cpu.mem->writeBytes(at + 0x30u, m.emissive, sizeof(m.emissive));  // .Emissive
            cpu.mem->writeBytes(at + 0x40u, &m.power, sizeof(m.power));       // .Power
            std::uint32_t texture = 0;
            if (!m.texture.empty()) {
                texture = allocGuestString(cpu, m.texture);
                if (texture == 0) {
                    if (why) *why = std::string("分配 TextureFilename 串失败：") + cpu.heap->lastError();
                    return false;
                }
                ctx.pending_textures.push_back(texture);
            }
            cpu.mem->wr32(at + 0x44u, texture);  // D3DXMATERIAL.pTextureFilename
        }
    }
    return true;
}

// 回调成功后，把帧的字段写上去（**只写** +0x04/+0x44/+0x48/+0x4C；⛔ 不写 +0x00、不碰 +0x50+）。
bool applyFrameFields(X86& cpu, LoadCtx& ctx, std::size_t index) {
    const std::uint32_t ea = ctx.frame_ea[index];
    if (ea == 0 || !cpu.mem->committed(ea, 0x50u)) return false;
    const d3dx9x::Frame& source = *ctx.frames[index].source;
    cpu.mem->writeBytes(ea + 0x04u, source.transform, sizeof(source.transform));
    cpu.mem->wr32(ea + 0x44u, 0u);  // pMeshContainer（container 建好后回填）
    cpu.mem->wr32(ea + 0x48u, 0u);  // pFrameSibling
    cpu.mem->wr32(ea + 0x4Cu, 0u);  // pFrameFirstChild
    const std::uint32_t parent = ctx.frames[index].parent;
    if (parent == kNoParent) {
        if (ctx.last_root_ea != 0) cpu.mem->wr32(ctx.last_root_ea + 0x48u, ea);
        ctx.last_root_ea = ea;
    } else {
        const std::uint32_t parent_ea = ctx.frame_ea[parent];
        if (parent_ea == 0) return false;
        if (ctx.first_child[parent] == 0) {
            ctx.first_child[parent] = ea;
            cpu.mem->wr32(parent_ea + 0x4Cu, ea);
        } else {
            cpu.mem->wr32(ctx.last_child[parent] + 0x48u, ea);
        }
        ctx.last_child[parent] = ea;
    }
    return true;
}

void handleCreateFrameResult(X86& cpu, LoadCtx& ctx, std::size_t index, std::uint32_t result) {
    freePendingTemps(cpu, ctx);
    if (hresultFailed(result)) {
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory",
                 "guest CreateFrame(帧 %zu) 返回 0x%08X ⇒ 逆序回滚（不写 *ppFrameHierarchy）", index, result);
        ctx.fail_hr = result;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
    const std::uint32_t ea = cpu.mem->rd32(ctx.out_slot);
    if (ea == 0 || !cpu.mem->committed(ea, 0x50u)) {
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory",
                 "guest CreateFrame(帧 %zu) 返回 S_OK 但 *ppNewFrame=0x%08X 不可用（未提交 / 太小）⇒ 回滚", index,
                 ea);
        ctx.fail_hr = kFail;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
    ctx.frame_ea[index] = ea;
    // ★ 先登记进 created（成功建出来的 guest 帧归我们管），再写字段：写字段失败时
    //   rollback 仍会调 DestroyFrame —— 否则那块 guest 帧就漏了。
    ctx.created.emplace_back(true, ea);
    if (!applyFrameFields(cpu, ctx, index)) {
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory", "写帧 %zu 的字段失败（frame=0x%08X）⇒ 回滚", index, ea);
        ctx.fail_hr = kFail;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
}

void handleCreateContainerResult(X86& cpu, LoadCtx& ctx, std::size_t index, std::uint32_t result) {
    const ContainerPlan& plan = ctx.containers[index];
    freePendingTemps(cpu, ctx);
    if (hresultFailed(result)) {
        // 回调失败 ⇒ mesh 的所有权没有转移：loader 自己释放它（否则 guest 堆漏一个 mesh）。
        if (plan.object != 0 && cpu.com) cpu.com->release(cpu, plan.object);
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory",
                 "guest CreateMeshContainer(container %zu) 返回 0x%08X ⇒ 逆序回滚", index, result);
        ctx.fail_hr = result;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
    const std::uint32_t ea = cpu.mem->rd32(ctx.out_slot);
    if (ea == 0 || !cpu.mem->committed(ea, 4u)) {
        if (plan.object != 0 && cpu.com) cpu.com->release(cpu, plan.object);
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory",
                 "guest CreateMeshContainer 返回 S_OK 但 *ppNewMeshContainer=0x%08X 不可用 ⇒ 回滚", ea);
        ctx.fail_hr = kFail;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
    // ★ 只写 container+0x20（pNextMeshContainer）；0x00/0x04..0x1C 归 guest。
    cpu.mem->wr32(ea + 0x20u, 0u);
    const std::uint32_t frame_ea = ctx.frame_ea[plan.frame];
    if (frame_ea == 0 || !cpu.mem->committed(frame_ea, 0x50u)) {
        meshWarn("D3DXLoadMeshHierarchyFromXInMemory", "container %zu 的宿主帧 EA 不可用 ⇒ 回滚", index);
        ctx.fail_hr = kFail;
        ctx.phase = LoadCtx::Phase::Rollback;
        return;
    }
    const std::uint32_t previous = ctx.last_container[plan.frame];
    if (previous == 0) {
        cpu.mem->wr32(frame_ea + 0x44u, ea);
    } else {
        cpu.mem->wr32(previous + 0x20u, ea);
    }
    ctx.last_container[plan.frame] = ea;
    ctx.container_ea[index] = ea;
    ctx.created.emplace_back(false, ea);
}

// 下一个前向操作：0 = 已开始回调；1 = 全部做完（写 *shim_result）
int advanceForward(X86& cpu, const std::shared_ptr<LoadCtx>& shared, std::uint32_t* shim_result,
                   std::string* err) {
    LoadCtx& ctx = *shared;
    const std::size_t total = ctx.frames.size() + ctx.containers.size();
    if (ctx.next_op >= total) {
        finishSuccess(cpu, ctx, shim_result);
        return 1;
    }
    const std::size_t op = ctx.next_op++;
    if (op < ctx.frames.size()) {
        // ---- CreateFrame(this, Name, ppNewFrame)；`ret 0xC` ⇒ cleanup = 4 + 12 ----
        const FrameNode& node = ctx.frames[op];
        ctx.pending_name = allocGuestString(cpu, node.source->name);
        if (ctx.pending_name == 0) {
            ctx.fail_hr = kMeshOutOfMemory;
            meshResourceStop(cpu, "D3DXLoadMeshHierarchyFromXInMemory",
                             "分配帧名串失败：%s", cpu.heap->lastError());
            finishFailure(cpu, ctx, shim_result);
            return 1;
        }
        ctx.awaiting = LoadCtx::Await::CreateFrame;
        ctx.awaiting_index = op;
        const std::vector<std::uint32_t> args = {ctx.alloc, ctx.pending_name, ctx.out_slot};
        if (!startCallback(cpu, shared, ctx.create_frame_fn, args, ctx.stack_cleanup,
                           "ID3DXAllocateHierarchy::CreateFrame", err)) {
            freePendingTemps(cpu, ctx);
            ctx.fail_hr = kFail;
            meshTrap(cpu, "ID3DXLoadMeshHierarchyFromXInMemory", "铺 CreateFrame 回调帧失败：%s", err->c_str());
            finishFailure(cpu, ctx, shim_result);
            return 1;
        }
        return 0;
    }
    // ---- CreateMeshContainer(this, Name, pMeshData, pMaterials, pEffects, NumMaterials, pAdjacency,
    //      pSkinInfo, ppNewMeshContainer)；`ret 0x24` ⇒ cleanup = 4 + 36 ----
    const std::size_t ci = op - ctx.frames.size();
    ContainerPlan& plan = ctx.containers[ci];
    ctx.awaiting = LoadCtx::Await::CreateContainer;
    ctx.awaiting_index = ci;
    if (!prepareContainerTemps(cpu, ctx, *plan.source, plan.object, err)) {
        ctx.fail_hr = kMeshOutOfMemory;
        meshResourceStop(cpu, "D3DXLoadMeshHierarchyFromXInMemory", "%s", err->c_str());
        finishFailure(cpu, ctx, shim_result);
        return 1;
    }
    const std::uint32_t num_materials = static_cast<std::uint32_t>(plan.source->materials.size());
    const std::vector<std::uint32_t> args = {ctx.alloc,
                                             ctx.pending_name,
                                             ctx.pending_meshdata,
                                             ctx.pending_materials,
                                             0u,  // pEffects（`.x` 本线不产 effect 实例）
                                             num_materials,
                                             0u,  // pAdjacency（本线不计算邻接）
                                             0u,  // pSkinInfo（无 Skin 模板 ⇒ NULL）
                                             ctx.out_slot};
    if (!startCallback(cpu, shared, ctx.create_container_fn, args, ctx.stack_cleanup,
                       "ID3DXAllocateHierarchy::CreateMeshContainer", err)) {
        freePendingTemps(cpu, ctx);
        ctx.fail_hr = kFail;
        meshTrap(cpu, "ID3DXLoadMeshHierarchyFromXInMemory", "铺 CreateMeshContainer 回调帧失败：%s",
                 err->c_str());
        finishFailure(cpu, ctx, shim_result);
        return 1;
    }
    return 0;
}

// 回滚：0 = 已开始一个 Destroy 回调；1 = 回滚完成（写 *shim_result）
int advanceRollback(X86& cpu, const std::shared_ptr<LoadCtx>& shared, std::uint32_t* shim_result,
                    std::string* err) {
    LoadCtx& ctx = *shared;
    if (ctx.created.empty()) {
        finishFailure(cpu, ctx, shim_result);
        return 1;
    }
    const std::pair<bool, std::uint32_t> item = ctx.created.back();
    ctx.created.pop_back();
    ctx.awaiting = item.first ? LoadCtx::Await::DestroyFrame : LoadCtx::Await::DestroyContainer;
    const std::uint32_t fn = item.first ? ctx.destroy_frame_fn : ctx.destroy_container_fn;
    const std::vector<std::uint32_t> args = {ctx.alloc, item.second};
    if (!startCallback(cpu, shared, fn, args, ctx.stack_cleanup,
                       item.first ? "ID3DXAllocateHierarchy::DestroyFrame"
                                  : "ID3DXAllocateHierarchy::DestroyMeshContainer",
                       err)) {
        meshTrap(cpu, "D3DXLoadMeshHierarchyFromXInMemory", "铺 Destroy 回调帧失败：%s", err->c_str());
        finishFailure(cpu, ctx, shim_result);
        return 1;
    }
    return 0;
}

bool loadStep(X86& cpu, const std::shared_ptr<LoadCtx>& shared, std::uint32_t callback_result,
              std::uint32_t* shim_result) {
    LoadCtx& ctx = *shared;
    std::string err;
    // ★ 续延是宿主代码；所有 guest 可见容器的访问都在这里（`GuestCallStack::resume` 已持令牌）。
    const LoadCtx::Await awaiting = ctx.awaiting;
    ctx.awaiting = LoadCtx::Await::None;
    switch (awaiting) {
        case LoadCtx::Await::None:
            break;
        case LoadCtx::Await::CreateFrame:
            handleCreateFrameResult(cpu, ctx, ctx.awaiting_index, callback_result);
            break;
        case LoadCtx::Await::CreateContainer:
            handleCreateContainerResult(cpu, ctx, ctx.awaiting_index, callback_result);
            break;
        case LoadCtx::Await::DestroyFrame:
        case LoadCtx::Await::DestroyContainer:
            if (hresultFailed(callback_result)) {
                meshWarn("D3DXLoadMeshHierarchyFromXInMemory", "guest Destroy* 返回 0x%08X（继续回滚）",
                         callback_result);
            }
            break;
    }
    if (ctx.phase == LoadCtx::Phase::Forward) return advanceForward(cpu, shared, shim_result, &err) != 0;
    return advanceRollback(cpu, shared, shim_result, &err) != 0;
}

// =====================================================================================
// 五、`ID3DXMesh` 的方法 shim
// =====================================================================================
void shimMeshQueryInterface(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t riid = call.u32(1);
    const std::uint32_t ppv = call.u32(2);
    if (ppv == 0 || !cpu.mem->committed(ppv, 4)) {
        meshLog("ID3DXMesh::QueryInterface", "ppvObj 为 NULL / 未提交 ⇒ E_INVALIDARG");
        call.result = d3dx9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(ppv, 0);
    if (riid == 0 || !cpu.mem->committed(riid, 16)) {
        meshLog("ID3DXMesh::QueryInterface", "riid 为 NULL / 未提交 ⇒ E_INVALIDARG");
        call.result = d3dx9::kInvalidArg;
        return;
    }
    const bool wanted = sameGuid(cpu, riid, kIidID3DXMesh) || sameGuid(cpu, riid, kIidID3DXBaseMesh) ||
                        sameGuid(cpu, riid, kIidUnknown);
    if (!wanted) {
        meshLog("ID3DXMesh::QueryInterface", "riid 不是 ID3DXMesh / ID3DXBaseMesh / IUnknown ⇒ E_NOINTERFACE");
        call.result = d3dx9::kNoInterface;
        return;
    }
    if (!cpu.com || !cpu.com->addRef(cpu, self)) {
        meshLog("ID3DXMesh::QueryInterface", "this=0x%08X 不是 ComRegistry 建出来的对象", self);
        call.result = d3dx9::kNoInterface;
        return;
    }
    cpu.mem->wr32(ppv, self);
    call.result = d3dx9::kOk;
}

void shimMeshAddRef(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->addRef(cpu, self)) {
        call.result = 0;
        return;
    }
    call.result = cpu.com->refCount(self);
}

// Release 到 0：状态块 / VB / IB 的回收由 `createObject` 的 `on_zero`（`destroyMeshState`）统一做。
void shimMeshRelease(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        meshLog("ID3DXMesh::Release", "this=0x%08X 不是本 ComRegistry 的对象（重复 Release / 野指针）⇒ 返回 0",
                self);
        call.result = 0;
        return;
    }
    const bool last = cpu.com->refCount(self) == 1u;
    if (!cpu.com->release(cpu, self)) {
        call.result = 0;
        return;
    }
    call.result = last ? 0u : cpu.com->refCount(self);
}

void shimMeshDrawSubset(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::DrawSubset(+0x0C)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshDrawSubset(cpu, state, call.u32(1), &why);
    if (hr != d3dx9::kOk) meshLog(method, "attribId=%u 失败：%s（0x%08X）", call.u32(1), why.c_str(), hr);
    call.result = hr;
}

void shimMeshGetNumFaces(X86& cpu, ShimCall& call) {
    const std::uint32_t state = requireMesh(cpu, call, "ID3DXMesh::GetNumFaces(+0x10)");
    call.result = state ? d3dx9::meshNumFaces(cpu, state) : 0u;
}

void shimMeshGetNumVertices(X86& cpu, ShimCall& call) {
    const std::uint32_t state = requireMesh(cpu, call, "ID3DXMesh::GetNumVertices(+0x14)");
    call.result = state ? d3dx9::meshNumVertices(cpu, state) : 0u;
}

void shimMeshGetFVF(X86& cpu, ShimCall& call) {
    const std::uint32_t state = requireMesh(cpu, call, "ID3DXMesh::GetFVF(+0x18)");
    call.result = state ? d3dx9::meshFvf(cpu, state) : 0u;
}

void shimMeshGetDeclaration(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::GetDeclaration(+0x1C)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshDeclaration(cpu, state, call.u32(1), &why);
    if (hr != d3dx9::kOk) meshLog(method, "%s", why.c_str());
    call.result = hr;
}

void shimMeshGetNumBytesPerVertex(X86& cpu, ShimCall& call) {
    const std::uint32_t state = requireMesh(cpu, call, "ID3DXMesh::GetNumBytesPerVertex(+0x20)");
    call.result = state ? d3dx9::meshStride(cpu, state) : 0u;
}

void shimMeshGetOptions(X86& cpu, ShimCall& call) {
    const std::uint32_t state = requireMesh(cpu, call, "ID3DXMesh::GetOptions(+0x24)");
    call.result = state ? d3dx9::meshOptions(cpu, state) : 0u;
}

// ★ GetDevice **不** AddRef（与本仓 `ID3DXSprite::GetDevice` 同口径：D3DX 文档没有要求，
//   真机返回的是 mesh 自己持有的指针）。
void shimMeshGetDevice(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::GetDevice(+0x28)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        meshTrap(cpu, method, "ppDevice=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3dx9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(out_ea, d3dx9::meshDevice(cpu, state));
    call.result = d3dx9::kOk;
}

// CloneMeshFVF：本线实现两档 ——
//   ① 同 FVF：复制数据 + 新 VB/IB（`duplicateMeshState`）；
//   ② **加 NORMAL 加宽**：源无 `D3DFVF_NORMAL`、请求 FVF == 源|NORMAL ⇒ dst FVF = 源|NORMAL、
//      dst stride = 源+12，逐顶点按属性顺序搬源字段、新 NORMAL 置 0（`cloneMeshAddNormal`）。
//      ★ 这是游戏 `sub_47A250`（无 NORMAL 的 `.x`）在 `D3DXComputeNormals` **之前**的那一步。
//   其它异 FVF（顶点语义重排）仍 loud trap（⛔ 不返回一个看起来成功、实际没换布局的 clone）。
void shimMeshCloneMeshFVF(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::CloneMeshFVF(+0x2C)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    const std::uint32_t options = call.u32(1);
    const std::uint32_t fvf = call.u32(2);
    const std::uint32_t device = call.u32(3);
    const std::uint32_t out_ea = call.u32(4);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        meshTrap(cpu, method, "ppCloneMesh=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3dx9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    d3dx9::MeshInfo info;
    std::string why;
    if (!d3dx9::meshInfoOfState(cpu, state, &info, &why)) {
        meshTrap(cpu, method, "源状态块不可用：%s", why.c_str());
        call.result = d3dx9::kFail;
        return;
    }
    const bool add_normal = fvf == (info.fvf | d3dx9::kD3dFvfNormal) &&
                            (info.fvf & d3dx9::kD3dFvfNormal) == 0;
    if (fvf != info.fvf && !add_normal) {
        meshTrap(cpu, method,
                 "只实现同 FVF 克隆与\"加 NORMAL\"加宽：源 FVF=0x%X、请求 0x%X（顶点语义重排未实现）",
                 info.fvf, fvf);
        call.result = d3dx9::kFail;
        return;
    }
    const std::uint32_t use_device = device != 0 ? device : info.device;
    if (use_device != info.device) {
        meshTrap(cpu, method, "跨设备克隆未实现（源设备 0x%08X、请求 0x%08X）", info.device, use_device);
        call.result = d3dx9::kFail;
        return;
    }
    std::uint32_t vb_length = 0;
    std::uint32_t vb_data = 0;
    std::uint32_t ib_length = 0;
    std::uint32_t ib_data = 0;
    if (!d3dx9::meshVertexBufferData(cpu, state, &vb_length, &vb_data, &why) ||
        !d3dx9::meshIndexBufferData(cpu, state, &ib_length, &ib_data, &why)) {
        meshTrap(cpu, method, "读源缓冲失败：%s", why.c_str());
        call.result = d3dx9::kFail;
        return;
    }
    const std::uint32_t dst_fvf = add_normal ? fvf : info.fvf;
    const std::uint32_t dst_stride = add_normal ? info.stride + 12u : info.stride;
    std::uint32_t new_vb_length = vb_length;
    if (add_normal) {
        // 加宽后的 VB 必须按**dst** stride 建；源长度对不上说明状态块与数据区已不一致。
        if (vb_length != info.num_vertices * info.stride) {
            meshTrap(cpu, method, "源 VB 长度 %u 与 num_vertices*stride（%u）不符，无法加宽", vb_length,
                     info.num_vertices * info.stride);
            call.result = d3dx9::kFail;
            return;
        }
        new_vb_length = info.num_vertices * dst_stride;
    }
    std::uint32_t usage = 0;
    std::uint32_t pool = 0;
    bufferUsagePoolFor(options, /*vertex=*/true, &usage, &pool);
    const std::uint32_t vb =
        d3d9::createVertexBufferObject(cpu, info.device, new_vb_length, usage, dst_fvf, pool, &why);
    if (vb == 0) {
        meshTrap(cpu, method, "建克隆 VB 失败：%s", why.c_str());
        call.result = d3dx9::kFail;
        return;
    }
    bufferUsagePoolFor(options, /*vertex=*/false, &usage, &pool);
    const std::uint32_t ib =
        d3d9::createIndexBufferObject(cpu, info.device, ib_length, usage, info.index_format, pool, &why);
    if (ib == 0) {
        if (cpu.com) cpu.com->release(cpu, vb);
        meshTrap(cpu, method, "建克隆 IB 失败：%s", why.c_str());
        call.result = d3dx9::kFail;
        return;
    }
    bool oom = false;
    const std::uint32_t new_state = add_normal
                                        ? d3dx9::cloneMeshAddNormal(cpu, state, vb, ib, options, &why, &oom)
                                        : d3dx9::duplicateMeshState(cpu, state, vb, ib, options, &why, &oom);
    if (new_state == 0) {
        // 两个克隆函数（duplicateMeshState / cloneMeshAddNormal）都不拥有 vb/ib ⇒ 这里还回去。
        if (cpu.com) cpu.com->release(cpu, ib);
        if (cpu.com) cpu.com->release(cpu, vb);
        if (oom) {
            meshResourceStop(cpu, method, "%s", why.c_str());
            call.result = kMeshOutOfMemory;
        } else {
            meshTrap(cpu, method, "%s", why.c_str());
            call.result = d3dx9::kFail;
        }
        return;
    }
    const std::uint32_t clone = createMeshObject(cpu, new_state);
    if (clone == 0) {
        meshTrap(cpu, method, "建克隆 ID3DXMesh 对象失败");
        call.result = d3dx9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, clone);
    if (add_normal) {
        meshLog(method, "加 NORMAL 加宽克隆 0x%X → 0x%X（stride %u → %u）⇒ ID3DXMesh 0x%08X（状态块 0x%08X）",
                info.fvf, dst_fvf, info.stride, dst_stride, clone, new_state);
    } else {
        meshLog(method, "同 FVF 克隆 ⇒ ID3DXMesh 0x%08X（状态块 0x%08X）", clone, new_state);
    }
    call.result = d3dx9::kOk;
}

// ★ GetVertexBuffer / GetIndexBuffer **不** AddRef（SDK d3dx9mesh.h 的方法注释没有 AddRef 要求；D3DX
//   的 Get*Buffer 是"借出 mesh 自己持有的指针"）。夹具按"引用数不变 + Release mesh 后缓冲一起回收"判。
void shimMeshGetVertexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::GetVertexBuffer(+0x34)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        meshTrap(cpu, method, "ppVertexBuffer=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3dx9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(out_ea, d3dx9::meshVertexBuffer(cpu, state));
    call.result = d3dx9::kOk;
}

void shimMeshGetIndexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::GetIndexBuffer(+0x38)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        meshTrap(cpu, method, "ppIndexBuffer=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3dx9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(out_ea, d3dx9::meshIndexBuffer(cpu, state));
    call.result = d3dx9::kOk;
}

void shimMeshLockVertexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::LockVertexBuffer(+0x3C)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshLockVertexBuffer(cpu, state, call.u32(1), call.u32(2), &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshUnlockVertexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::UnlockVertexBuffer(+0x40)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshUnlockVertexBuffer(cpu, state, &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshLockIndexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::LockIndexBuffer(+0x44)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshLockIndexBuffer(cpu, state, call.u32(1), call.u32(2), &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshUnlockIndexBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::UnlockIndexBuffer(+0x48)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshUnlockIndexBuffer(cpu, state, &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshGetAttributeTable(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::GetAttributeTable(+0x4C)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshGetAttributeTable(cpu, state, call.u32(1), call.u32(2), &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s（0x%08X）", why.c_str(), hr);
    call.result = hr;
}

void shimMeshLockAttributeBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::LockAttributeBuffer(+0x60)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshLockAttributeBuffer(cpu, state, call.u32(1), call.u32(2), &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshUnlockAttributeBuffer(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::UnlockAttributeBuffer(+0x64)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshUnlockAttributeBuffer(cpu, state, &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s", why.c_str());
    call.result = hr;
}

void shimMeshSetAttributeTable(X86& cpu, ShimCall& call) {
    const char* method = "ID3DXMesh::SetAttributeTable(+0x70)";
    const std::uint32_t state = requireMesh(cpu, call, method);
    if (state == 0) {
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3dx9::meshSetAttributeTable(cpu, state, call.u32(1), call.u32(2), &why);
    if (hr != d3dx9::kOk) meshLog(method, "失败：%s（0x%08X）", why.c_str(), hr);
    call.result = hr;
}

// ---------------------------------------------------------------------------------------
// 方法表：29 槽 = SDK d3dx9mesh.h:309-382 的**字面顺序**（文件头有逐槽清单）。
// ★ 未实现的槽给 `nullptr` ⇒ `createObject` 装 `comUnsupported`（loud trap）。
// ★ `+0x74` 是**接口外**哨兵：真实接口到 +0x70 为止；多这一槽是为了让"越界 call [vtbl+0x74]"
//   也落到 loud trap 而不是读堆里的下一个 DWORD（见文件头"vtable 上界"）。
// ---------------------------------------------------------------------------------------
const std::vector<ComMethod>& meshMethods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimMeshQueryInterface},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimMeshAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimMeshRelease},
        {0x0Cu, "DrawSubset", Conv::Stdcall, 1, &shimMeshDrawSubset},
        {0x10u, "GetNumFaces", Conv::Stdcall, 0, &shimMeshGetNumFaces},
        {0x14u, "GetNumVertices", Conv::Stdcall, 0, &shimMeshGetNumVertices},
        {0x18u, "GetFVF", Conv::Stdcall, 0, &shimMeshGetFVF},
        {0x1Cu, "GetDeclaration", Conv::Stdcall, 1, &shimMeshGetDeclaration},
        {0x20u, "GetNumBytesPerVertex", Conv::Stdcall, 0, &shimMeshGetNumBytesPerVertex},
        {0x24u, "GetOptions", Conv::Stdcall, 0, &shimMeshGetOptions},
        {0x28u, "GetDevice", Conv::Stdcall, 1, &shimMeshGetDevice},
        {0x2Cu, "CloneMeshFVF", Conv::Stdcall, 4, &shimMeshCloneMeshFVF},
        {0x30u, "CloneMesh", Conv::Stdcall, 4, nullptr},
        {0x34u, "GetVertexBuffer", Conv::Stdcall, 1, &shimMeshGetVertexBuffer},
        {0x38u, "GetIndexBuffer", Conv::Stdcall, 1, &shimMeshGetIndexBuffer},
        {0x3Cu, "LockVertexBuffer", Conv::Stdcall, 2, &shimMeshLockVertexBuffer},
        {0x40u, "UnlockVertexBuffer", Conv::Stdcall, 0, &shimMeshUnlockVertexBuffer},
        {0x44u, "LockIndexBuffer", Conv::Stdcall, 2, &shimMeshLockIndexBuffer},
        {0x48u, "UnlockIndexBuffer", Conv::Stdcall, 0, &shimMeshUnlockIndexBuffer},
        {0x4Cu, "GetAttributeTable", Conv::Stdcall, 2, &shimMeshGetAttributeTable},
        {0x50u, "ConvertPointRepsToAdjacency", Conv::Stdcall, 2, nullptr},
        {0x54u, "ConvertAdjacencyToPointReps", Conv::Stdcall, 2, nullptr},
        {0x58u, "GenerateAdjacency", Conv::Stdcall, 2, nullptr},
        {0x5Cu, "UpdateSemantics", Conv::Stdcall, 1, nullptr},
        {0x60u, "LockAttributeBuffer", Conv::Stdcall, 2, &shimMeshLockAttributeBuffer},
        {0x64u, "UnlockAttributeBuffer", Conv::Stdcall, 0, &shimMeshUnlockAttributeBuffer},
        {0x68u, "Optimize", Conv::Stdcall, 6, nullptr},
        {0x6Cu, "OptimizeInplace", Conv::Stdcall, 5, nullptr},
        {0x70u, "SetAttributeTable", Conv::Stdcall, 2, &shimMeshSetAttributeTable},
        // 接口外哨兵（vtable 不提前结束；越界调用 = loud trap 而不是野跳）。
        {0x74u, "unsupported", Conv::Stdcall, 0, nullptr},
    };
    return methods;
}

// =====================================================================================
// 六、导出 shim：D3DXFrameFind（2 参 stdcall）
//
//   ID3DXFrame* D3DXFrameFind(ID3DXFrame* pFrameRoot, LPCSTR pName);
//
//   ★ `.lst` 唯一站点 `0x479988`（`sub_479980` 内 `call D3DXFrameFind`，2 参数；`0x4799C7` 是 wrapper 调用点）。
//   ★ 帧树在 **guest 侧**：只读 `Frame+0x00 Name` / `+0x4C FirstChild` / `+0x48 Sibling`
//     （布局见 `runtime/d3dx9_mesh.h`）；命中返回该 frame EA，未命中返回 NULL 且**不停机**。
//   ★ 参数非法 / 节点不可读 / 环或超上限 ⇒ loud trap（见 `meshFrameFindStop`）。
// =====================================================================================
void shimD3DXFrameFind(X86& cpu, ShimCall& call) {
    const char* method = "D3DXFrameFind";
    const std::uint32_t root = call.u32(0);
    const std::uint32_t name_ea = call.u32(1);
    if (root == 0) {
        meshFrameFindStop(cpu, method, "pFrameRoot 为 NULL（非法参数，⛔ 不是\"没找到\"）");
        call.result = 0;
        return;
    }
    std::uint32_t found = 0;
    std::string why;
    if (!d3dx9::frameFind(cpu, root, name_ea, &found, &why)) {
        meshFrameFindStop(cpu, method, "%s", why.c_str());
        call.result = 0;
        return;
    }
    meshLog(method, "root=0x%08X name=0x%08X ⇒ 0x%08X%s", root, name_ea, found, found ? "" : "（未命中）");
    call.result = found;
}

// =====================================================================================
// 六.5、导出 shim：D3DXComputeNormals（2 参 stdcall）
//
//   HRESULT D3DXComputeNormals(ID3DXMesh* pMesh, const DWORD* pAdjacency);
//
//   ★ `.lst` 唯一站点 `0x47A353`（`sub_47A250` 的 CreateMeshContainer：无 NORMAL 的 `.x` 先
//     `CloneMeshFVF(fvf|NORMAL)`，再在这里补法线；该站点的 pAdjacency 恒 0）。
//   ★ 参数：pMesh 必须非 0 / 是本模块建的 ID3DXMesh；pAdjacency **可为 0**（非 0 时本线忽略 + warn）。
//   ★ 失败面：pMesh 为 0 ⇒ E_INVALIDARG；不是我们的对象 ⇒ loud trap；数据面失败（无 NORMAL /
//     FVF 布局不符 / 索引越界 / 退化面）⇒ D3DXERR_INVALIDDATA + warn 点名（⛔ 不静默返回 S_OK）。
// =====================================================================================
void shimD3DXComputeNormals(X86& cpu, ShimCall& call) {
    const char* method = "D3DXComputeNormals";
    const std::uint32_t mesh = call.u32(0);
    const std::uint32_t adjacency = call.u32(1);
    if (mesh == 0) {
        meshWarn(method, "pMesh 为 NULL ⇒ E_INVALIDARG（pAdjacency=0x%08X 可为 NULL）", adjacency);
        call.result = d3dx9::kInvalidArg;
        return;
    }
    if (!cpu.com || !cpu.com->find(mesh)) {
        meshTrap(cpu, method, "pMesh=0x%08X 不是本模块建的 ID3DXMesh 对象", mesh);
        call.result = d3dx9::kInvalidCall;
        return;
    }
    const std::uint32_t state = cpu.com->userOf(mesh);
    std::string why;
    const std::uint32_t hr = d3dx9::computeNormals(cpu, state, adjacency, &why);
    if (hr != d3dx9::kOk) meshWarn(method, "pMesh=0x%08X 失败（0x%08X）：%s", mesh, hr, why.c_str());
    call.result = hr;
}

// =====================================================================================
// 七、导出 shim：D3DXLoadMeshHierarchyFromXInMemory（8 参 stdcall）
// =====================================================================================
bool readAllocator(X86& cpu, std::uint32_t alloc, std::uint32_t* vtable, std::string* why) {
    if (alloc == 0 || !cpu.mem->committed(alloc, 4)) {
        if (why) *why = "pAllocateHierarchy=0x" + std::to_string(alloc) + " 为 NULL / 未提交";
        return false;
    }
    const std::uint32_t vt = cpu.mem->rd32(alloc);
    if (vt == 0 || !cpu.mem->committed(vt, 16u)) {
        if (why) *why = "ID3DXAllocateHierarchy 的 vtable 指针（this+0）为 NULL / 未提交 / 不足 4 槽";
        return false;
    }
    *vtable = vt;
    return true;
}

std::uint32_t allocatorMethod(X86& cpu, std::uint32_t vtable, std::uint32_t offset) {
    const std::uint32_t fn = cpu.mem->rd32(vtable + offset);
    return cpu.mem->committed(fn, 1u) ? fn : 0u;
}

void shimD3DXLoadMeshHierarchyFromXInMemory(X86& cpu, ShimCall& call) {
    const char* method = "D3DXLoadMeshHierarchyFromXInMemory";
    const std::uint32_t p_data = call.u32(0);
    const std::uint32_t size = call.u32(1);
    const std::uint32_t options = call.u32(2);
    const std::uint32_t device = call.u32(3);
    const std::uint32_t alloc = call.u32(4);
    const std::uint32_t user_data = call.u32(5);
    const std::uint32_t pp_frame = call.u32(6);
    const std::uint32_t pp_anim = call.u32(7);

    if (!cpu.mem || !cpu.heap) {
        meshTrap(cpu, method, "cpu.mem / cpu.heap 为空（装配问题）");
        call.result = d3dx9::kFail;
        return;
    }
    if (pp_frame == 0 || !cpu.mem->committed(pp_frame, 4) || pp_anim == 0 ||
        !cpu.mem->committed(pp_anim, 4)) {
        meshWarn(method, "ppFrameHierarchy=0x%08X / ppAnimController=0x%08X 为 NULL / 未提交 ⇒ D3DERR_INVALIDCALL",
                 pp_frame, pp_anim);
        call.result = d3dx9::kInvalidCall;
        return;
    }
    if (p_data == 0 || size == 0 || size > kMaxXFileBytes || !cpu.mem->committed(p_data, size)) {
        meshWarn(method, "pData=0x%08X SizeOfData=%u（NULL / 空 / 超上限 / 未提交）⇒ D3DXERR_INVALIDDATA",
                 p_data, size);
        call.result = kMeshInvalidData;
        return;
    }
    if (user_data != 0) {
        // ★ 本线不实现 `ID3DXLoadUserData` 的三个回调。可观测边界：解析器白名单**只**接受标准
        //   Frame/Mesh 族模板 —— 任何 user data 对象都会在解析阶段被点名拒绝 ⇒ 这里不是"静默丢掉
        //   一个回调"，而是"该回调在本线不可能被触发"。
        meshLog(method, "pLoadUserData=0x%08X 非 NULL：本线不实现 ID3DXLoadUserData 回调"
                        "（解析器白名单里没有 user data 模板 ⇒ 不会被触发）",
                user_data);
    }
    // ---- 1) 解析（宿主侧；失败 ⇒ 零 guest 回调）----
    std::vector<std::uint8_t> bytes(size, 0u);
    cpu.mem->readBytes(p_data, bytes.data(), bytes.size());
    auto ctx = std::make_shared<LoadCtx>();
    ctx->alloc = alloc;
    ctx->pp_frame = pp_frame;
    ctx->pp_anim = pp_anim;
    ctx->stack_cleanup = 4u + 4u * static_cast<std::uint32_t>(call.argc);  // 8 参 stdcall ⇒ 36
    std::string why;
    if (!d3dx9x::loadInMemory(bytes.data(), bytes.size(), &ctx->doc, &why)) {
        meshWarn(method, "%s ⇒ D3DXERR_INVALIDDATA(0x%08X)", why.c_str(), kMeshInvalidData);
        call.result = kMeshInvalidData;
        return;
    }
    // ---- 2) 计划 + 语义校验（fvf==0 / 非三角 / 越界索引 / 32 位索引位 …）----
    for (const d3dx9x::Frame& root : ctx->doc.roots) appendFrame(root, kNoParent, &ctx->frames, &ctx->containers);
    if (!validateDocument(ctx->doc, options, ctx->frames, &ctx->containers, &why)) {
        meshWarn(method, "%s ⇒ D3DXERR_INVALIDDATA(0x%08X)", why.c_str(), kMeshInvalidData);
        call.result = kMeshInvalidData;
        return;
    }
    // ★ `MeshOptions` 只建模这几类位（其余位本线不改变 mesh 形态 ⇒ **点名记录**，⛔ 不静默吞掉）。
    constexpr std::uint32_t kModeledOptions =
        kD3dxMesh32Bit | kD3dxMeshVbSystemMem | kD3dxMeshVbManaged | kD3dxMeshVbWriteOnly |
        kD3dxMeshVbDynamic | kD3dxMeshIbSystemMem | kD3dxMeshIbManaged | kD3dxMeshIbWriteOnly |
        kD3dxMeshIbDynamic;
    if ((options & ~kModeledOptions) != 0) {
        meshLog(method,
                "MeshOptions=0x%08X 里未建模的位 0x%08X（只按 pool/usage 透传 managed/systemmem/"
                "dynamic/writeonly/32bit）",
                options, options & ~kModeledOptions);
    }
    // ---- 3) 设备 / allocator 形态 ----
    d3d9::DeviceInfo device_info;
    std::string device_why;
    if (device == 0 || !d3d9::deviceInfo(cpu, device, &device_info, &device_why)) {
        meshWarn(method, "pD3DDevice=0x%08X 不是本模块建的 IDirect3DDevice9（%s）⇒ D3DERR_INVALIDCALL", device,
                 device_why.c_str());
        call.result = d3dx9::kInvalidCall;
        return;
    }
    std::uint32_t vtable = 0;
    if (!readAllocator(cpu, alloc, &vtable, &why)) {
        meshWarn(method, "%s ⇒ D3DERR_INVALIDCALL", why.c_str());
        call.result = d3dx9::kInvalidCall;
        return;
    }
    ctx->create_frame_fn = allocatorMethod(cpu, vtable, 0x00u);
    ctx->create_container_fn = allocatorMethod(cpu, vtable, 0x04u);
    ctx->destroy_frame_fn = allocatorMethod(cpu, vtable, 0x08u);
    ctx->destroy_container_fn = allocatorMethod(cpu, vtable, 0x0Cu);
    if (ctx->create_frame_fn == 0 || ctx->create_container_fn == 0 || ctx->destroy_frame_fn == 0 ||
        ctx->destroy_container_fn == 0) {
        meshWarn(method, "ID3DXAllocateHierarchy 的 4 槽 vtable @0x%08X 有空槽 / 未提交 ⇒ D3DERR_INVALIDCALL",
                 vtable);
        call.result = d3dx9::kInvalidCall;
        return;
    }
    if (!cpu.calls) {
        meshTrap(cpu, method, "cpu.calls 为空（Machine 没装配 GuestCallStack）");
        call.result = d3dx9::kFail;
        return;
    }
    // 出参槽（guest 堆；所有回调共用一个 4 字节槽，回调返回后立刻读走）
    ctx->out_slot = cpu.heap->alloc(4u, /*zero=*/true);
    if (ctx->out_slot == 0) {
        meshResourceStop(cpu, method, "分配回调出参槽失败：%s", cpu.heap->lastError());
        call.result = kMeshOutOfMemory;
        return;
    }
    // ---- 4) 建 ID3DXMesh 对象（在**任何 guest 回调之前**；失败 ⇒ 零回调）----
    ctx->frame_ea.assign(ctx->frames.size(), 0u);
    ctx->first_child.assign(ctx->frames.size(), 0u);
    ctx->last_child.assign(ctx->frames.size(), 0u);
    ctx->last_container.assign(ctx->frames.size(), 0u);
    ctx->container_ea.assign(ctx->containers.size(), 0u);
    std::uint32_t create_hr = kOk;
    for (std::size_t i = 0; i < ctx->containers.size(); ++i) {
        ContainerPlan& plan = ctx->containers[i];
        const d3dx9x::Mesh& mesh = *plan.source;
        const std::uint32_t vb_length = mesh.num_vertices * mesh.stride;
        const std::uint32_t index_bytes = (plan.index_format == kD3dFmtIndex16) ? 2u : 4u;
        const std::uint32_t ib_length = static_cast<std::uint32_t>(mesh.indices.size()) * index_bytes;
        std::uint32_t usage = 0;
        std::uint32_t pool = 0;
        bufferUsagePoolFor(options, /*vertex=*/true, &usage, &pool);
        const std::uint32_t vb =
            d3d9::createVertexBufferObject(cpu, device, vb_length, usage, mesh.fvf, pool, &why);
        if (vb == 0) {
            meshWarn(method, "建 VB 失败（%u 字节）：%s ⇒ D3DXERR_INVALIDDATA", vb_length, why.c_str());
            create_hr = kMeshInvalidData;
            break;
        }
        bufferUsagePoolFor(options, /*vertex=*/false, &usage, &pool);
        const std::uint32_t ib =
            d3d9::createIndexBufferObject(cpu, device, ib_length, usage, plan.index_format, pool, &why);
        if (ib == 0) {
            if (cpu.com) cpu.com->release(cpu, vb);
            meshWarn(method, "建 IB 失败（%u 字节）：%s ⇒ D3DXERR_INVALIDDATA", ib_length, why.c_str());
            create_hr = kMeshInvalidData;
            break;
        }
        bool oom = false;
        const std::uint32_t state = d3dx9::createMeshState(cpu, device, vb, ib, plan.index_format, mesh,
                                                           options, &why, &oom);
        if (state == 0) {
            if (cpu.com) cpu.com->release(cpu, ib);
            if (cpu.com) cpu.com->release(cpu, vb);
            if (oom) {
                meshResourceStop(cpu, method, "%s", why.c_str());
                create_hr = kMeshOutOfMemory;
            } else {
                meshWarn(method, "建 mesh 状态块失败：%s ⇒ D3DXERR_INVALIDDATA", why.c_str());
                create_hr = kMeshInvalidData;
            }
            break;
        }
        if (!d3dx9::uploadMeshData(cpu, state, mesh, &why)) {
            d3dx9::destroyMeshState(cpu, state);  // 会连 VB/IB 的引用一起还回去
            meshWarn(method, "上传 mesh 数据失败：%s ⇒ D3DXERR_INVALIDDATA", why.c_str());
            create_hr = kMeshInvalidData;
            break;
        }
        const std::uint32_t object = createMeshObject(cpu, state);
        if (object == 0) {
            // `createObject` 自己已打日志（guest 堆 / 槽位问题）⇒ 不宣称是 OOM，按 E_FAIL 报。
            meshWarn(method, "在 guest 内存里建 ID3DXMesh 对象失败 ⇒ E_FAIL");
            create_hr = kFail;
            break;
        }
        plan.object = object;
    }
    if (create_hr != kOk) {
        // 已建好的 mesh 对象全部回收（此刻还没有 guest 回调 ⇒ 无帧树要回滚）。
        for (ContainerPlan& plan : ctx->containers) {
            if (plan.object != 0) {
                if (cpu.com) cpu.com->release(cpu, plan.object);
                plan.object = 0;
            }
        }
        freeGuest(cpu, ctx->out_slot);
        ctx->out_slot = 0;
        call.result = create_hr;
        return;
    }
    // ---- 5) 跑 guest 回调链（take_control；返回值由续延写进 EAX）----
    // ★ `loadStep` 返回 true = 已经收尾（成功 / 失败都可能，`call.result` 已写好）；
    //   false = 已经 `start()` 了第一个 guest 回调（esp/eip 由 GuestCallStack 接管）。
    const bool finished = loadStep(cpu, ctx, 0u, &call.result);
    if (finished) return;
    call.take_control = true;
    call.result = kOk;  // 真正的 HRESULT 由续延收尾时写
}

}  // namespace

// =====================================================================================
// 八、注册（由 `registerD3DX9Shims` 末尾调用；一处名字只能注册一次）
// =====================================================================================
namespace d3dx9 {

void registerD3DX9MeshShims(ShimRegistry& shims) {
    // 8 参 stdcall（`.lst` 0x47A16C `call j_D3DXLoadMeshHierarchyFromXInMemory`，调用后无 add esp
    //  ⇒ callee 清栈）。★ 静态导入 ⇒ 走 `add`（IAT 桩页）。
    shims.add("d3dx9_43", "D3DXLoadMeshHierarchyFromXInMemory", Conv::Stdcall, 8,
              &shimD3DXLoadMeshHierarchyFromXInMemory);
    // 2 参 stdcall：`ID3DXFrame* D3DXFrameFind(ID3DXFrame*, LPCSTR)`（`.lst` 0x479988 唯一站点）。
    shims.add("d3dx9_43", "D3DXFrameFind", Conv::Stdcall, 2, &shimD3DXFrameFind);
    // 2 参 stdcall：`HRESULT D3DXComputeNormals(ID3DXMesh*, const DWORD* pAdjacency)`（`.lst` 0x47A353）。
    shims.add("d3dx9_43", "D3DXComputeNormals", Conv::Stdcall, 2, &shimD3DXComputeNormals);
}

}  // namespace d3dx9
}  // namespace lift

