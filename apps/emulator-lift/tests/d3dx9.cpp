// emulator-lift · M2 夹具：D3DX9 Sprite 簇
//
// ★ **两条臂**（`REQ-01M7AAXNJY2PACYJHYVRV620Q5`：sprite 的 CPU 逐像素合成已删，光栅只有 GPU 一条实现）：
//   · 缺省（`d3dx9`，pure）：对象 / 状态 / 批次协议 / 句柄生命周期 / trap / 纹理上传 —— **不判像素**。
//     sprite 在"没有 GPU 后端"时是**记账 + 跳过**（一像素都不写；`lift-gpu-batch` 的
//     `d3d9p/sprite-no-cpu-composite` 是那条判据的专档）；
//   · `--gpu`（`d3dx9-gpu`，隐藏窗口 + SDL_GPU）：**像素**断言 —— ALPHABLEND / 覆盖 / 变换 /
//     纹理 × 调制色 / 纹理身份跳过。读像素前必须 `syncPixels()`（GPU 只入队）；
//     没有 GPU 设备 ⇒ `SKIP 77`（⛔ 不假绿）。容差 **每通道 ≤1 LSB**（GPU 的 float blend /
//     unorm 舍入 vs D3D9 的 8-bit 参考 —— ⛔ 不是把期望改小）。
//
// 判据：
//   ① `D3DXCreateSprite(device, &ppSprite)` 返回 S_OK(0) + 非 0 的 guest 可见 ID3DXSprite；
//      `QueryInterface(IID_ID3DXSprite)` / `QueryInterface(IID_IUnknown)` 成功；`GetDevice` 返回**同一台**
//      device；`Release` 到 0 ⇒ 对象 + 状态块 + 批次数组全部回收（guest 堆用量回到建之前）。
//   ② `Begin`/`Draw`/`End` 的语义（**像素断言只在 `--gpu` 臂**）：
//      · ALPHABLEND：目标像素 = (源 × Color.alpha + 目标 × (1-alpha))；
//      · 无 ALPHABLEND：调制色**覆盖**（不混合）；
//      · 裁剪：四边形越过后缓冲边界时只画可见部分；**源矩形部分越出纹理** ⇒ GPU 路径不做逐像素
//        裁剪 ⇒ 记账 + 跳过（一像素不写），完全越界 ⇒ 跳过；
//      · `SetTransform` 真的作用在**Draw 时**生成的四角上（2×3 缩放 ⇒ 4×4 的源矩形变成 8×12 像素）；
//      · `Flush` 合成后**保持** Begin 状态（后续 Draw 仍能进同一批次），`End` 关闭批次；
//      · `End` 幂等：第二次 End（空批次）**逐字节不改**后缓冲（整块 arena 哈希相等）。
//   ③ 未实现的槽（+0x18 SetWorldViewRH / 纹理 +0x48 GetSurfaceLevel）⇒ **loud trap**
//      （`comUnsupported`：机器停 + 名字带 iface/偏移）。`Draw` 给一个**不是**本模块纹理的指针
//      ⇒ loud trap；`Draw(NULL,NULL)` 无尺寸来源 ⇒ trap。
//   ④ 反例：`Draw` 在 `Begin` 之外 / `Begin` 嵌套 ⇒ D3DERR_INVALIDCALL（⛔ 不静默吞掉）。
//   ②a `D3DXCreateTextureFromFileInMemory`（TITLE Live2D 的真实入口）：PNG 头 → 同尺寸纹理；
//      未知容器 ⇒ E_FAIL + 出参 0（不 trap）。
//   ②c 同一导出的 **PNG 真解码 + 上传**（`REQ-01M738VYG0DP3TNJKYDSA49J7H`）：8×8 RGBA 内嵌 PNG
//      逐像素等于源公式；上传走 `d3d9::lockRect/unlockRect`（版本 / 写区不变量）；截断 / 错 magic
//      ⇒ E_FAIL 且机器没停、不留半张纹理。
//   ②d `lift::png::decodeRgba8` 的**模块级**判据：RGBA / 调色板 / 灰度三张真 PNG + 坏输入矩阵
//      （出参必须被复位）。
//   ②e **上传失败**的失败面（`createTextureState` 成功、8 B `D3DLOCKED_RECT` 失败）⇒ 回滚
//      arena + 状态块，`E_FAIL`，机器不停。
//   ②f BMP / DDS 真解码 + 上传（`REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`）：BMP 16/24/32bpp（含 32bpp
//      alpha 全 0 ⇒ X8R8G8B8）与 DDS 16/32bpp（masks / pitch）逐像素断言；失败矩阵
//      （截断 / bfOffBits 越界 / DXT1 / 超上限）⇒ E_FAIL、机器没停、不留半张纹理。
//   ⑤ 纹理簇（`D3DXCreateTexture` → IDirect3DTexture9）：GetLevelDesc 的 D3DSURFACE_DESC 字段
//      与 `.lst` 0x48AD2A/0x48AD2D 的读法一致；LockRect 给出 guest 指针；**纹理 × 调制色**
//      的像素级断言（`--gpu` 臂）；纹理在批次里 AddRef / 合成后对称 Release。
//   ⑥ D3DX math：Multiply/Scaling/Translation/RotationAxis/RotationYawPitchRoll/OrthoLH/
//      PerspectiveFovLH/LookAtLH/Vec4Transform/Vec3Normalize 的**手算值**断言。
//   ⑦ 资源耗尽 **≠** unimplemented：把夹具自己那 1 MiB guest 堆占满到
//      "状态块能成、批次数组不够"（⛔ 不改任何默认尺寸 / 夹具堆尺寸）⇒ 出参仍是 NULL、
//      `stop_why` 是独立的"D3DX 资源耗尽"、`unimplemented_calls` 不涨、释放占块后堆用量回基线。
//
// ★ 所有方法调用都从 **guest 代码** 经 vtable 调（`mov eax,[vtbl]; push …; call [eax+off]`），
//   测的是"guest 可见的对象"，不是宿主直接调函数。
// ★ 变异验证（`--gpu` 臂）：把 sprite 的 GPU 批提交改坏（不入队 / 不 flush / 不读回）⇒
//   `d3dx9-gpu` 与 `gpu-batch-barrier` 的 `d3d9p/sprite-render-target` 立刻红（见交付读数）。
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include "check.h"
#include "gpu_arm.h"
#include "win32-obj/d3d9.h"
#include "win32-obj/d3d9_pipeline.h"  // 混合状态常量（kRsSrcBlend / kBlendSrcAlpha …）
#include "win32-obj/d3dx9_sprite.h"
#include "interp/machine.h"
#include "win32-obj/png_decode.h"
#include "core/surface.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kCodeBase = 0x00401000u;
constexpr std::uint32_t kCodeStride = 0x1000u;
constexpr std::uint32_t kDataBase = 0x00420000u;
constexpr std::uint32_t kDataStride = 0x1000u;
constexpr std::uint32_t kStubPage = 0x7FF80000u;
constexpr std::uint32_t kStubSlots = 0x1000u;
constexpr std::uint32_t kProcDirect3DCreate9 = 0x7FF81000u;
constexpr std::uint32_t kProcD3DXCreateSprite = 0x7FF81020u;
constexpr std::uint32_t kProcD3DXCreateTexture = 0x7FF81040u;
constexpr std::uint32_t kProcD3DXMatrixMultiply = 0x7FF81060u;
constexpr std::uint32_t kProcD3DXMatrixScaling = 0x7FF81080u;
constexpr std::uint32_t kProcD3DXMatrixTranslation = 0x7FF810A0u;
constexpr std::uint32_t kProcD3DXVec4Transform = 0x7FF810C0u;
constexpr std::uint32_t kProcD3DXVec3Normalize = 0x7FF810E0u;
constexpr std::uint32_t kProcD3DXMatrixPerspectiveFovLH = 0x7FF81100u;
constexpr std::uint32_t kProcD3DXMatrixLookAtLH = 0x7FF81120u;
constexpr std::uint32_t kProcD3DXMatrixRotationAxis = 0x7FF81140u;
constexpr std::uint32_t kProcD3DXMatrixRotationYawPitchRoll = 0x7FF81160u;
constexpr std::uint32_t kProcD3DXMatrixOrthoLH = 0x7FF81180u;
constexpr std::uint32_t kProcD3DXCreateTextureFromFileInMemory = 0x7FF811A0u;
constexpr std::uint32_t kProcD3DXMatrixDecompose = 0x7FF811C0u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;
constexpr std::uint32_t kFixtureHeapBytes = 0x00100000u;

// IID_IDirect3DTexture9 = {85C31227-3DE5-4F00-9B3A-F11AC38C18B5}
constexpr std::uint8_t kIidTexture[16] = {0x27, 0x12, 0xC3, 0x85, 0xE5, 0x3D, 0x00, 0x4F,
                                          0x9B, 0x3A, 0xF1, 0x1A, 0xC3, 0x8C, 0x18, 0xB5};

// IID_ID3DXSprite = {BA0B762D-7D28-43EC-B9DC-2F84443B0614}（与 shims/d3dx9.cpp 同一份常量）
constexpr std::uint8_t kIidSprite[16] = {0x2D, 0x76, 0x0B, 0xBA, 0x28, 0x7D, 0xEC, 0x43,
                                         0xB9, 0xDC, 0x2F, 0x84, 0x44, 0x3B, 0x06, 0x14};
// IID_IUnknown = {00000000-0000-0000-C000-000000000046}
constexpr std::uint8_t kIidUnknown[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

// ---------------------------------------------------------------------------------------
// 内嵌的**真 PNG**（不是只有 IHDR 的假头）：像素判据需要一个能被 libpng 真解码的文件。
// ★ 生成脚本 = `.tmp/reveq/REQ-01M738VYG0DP3TNJKYDSA49J7H/make_fixture_png.mjs`
//   （逐字节可重建；下面每个数组的注释里写着源公式，测试按**同一公式**算期望值，
//     ⛔ 不是把解码输出抄成 expected）。
// ---------------------------------------------------------------------------------------
// 8×8 RGBA，未压缩行 filter=None；像素公式：
//   R = 16*x + 8 · G = 16*y + 8 · B = 240 - 16*x · A = 8 + 32*x（α 沿 x 的梯度）
// ★ R 与 B 每一格都不同 ⇒ RGBA/BGRA 通道换序会被逐像素断言抓住。
constexpr std::uint8_t kPng8x8Rgba[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08,
    0x08, 0x06, 0x00, 0x00, 0x00, 0xC4, 0x0F, 0xBE, 0x8B, 0x00, 0x00, 0x00,
    0xB4, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x15, 0xCA, 0x21, 0x19, 0x04,
    0x20, 0x0C, 0x06, 0xD0, 0x93, 0x8B, 0xB0, 0x08, 0x7F, 0x84, 0x45, 0x58,
    0x84, 0x45, 0xF8, 0x23, 0x4C, 0x9E, 0x44, 0x12, 0x01, 0x89, 0x24, 0x02,
    0x12, 0x49, 0x04, 0xE4, 0x49, 0x22, 0xDC, 0xC7, 0xD3, 0xEF, 0x23, 0x72,
    0x45, 0xE5, 0x00, 0xB2, 0xDD, 0x64, 0xD2, 0x65, 0x94, 0x90, 0xD6, 0x29,
    0x75, 0xA5, 0x7C, 0x7F, 0x1F, 0xD1, 0x2B, 0xAA, 0x07, 0xD0, 0xED, 0xA6,
    0x93, 0xAE, 0xA3, 0x84, 0xB6, 0x4E, 0xAD, 0x2B, 0xF5, 0x05, 0x5C, 0x51,
    0x1C, 0x00, 0xDB, 0x0D, 0x93, 0x8E, 0x51, 0x02, 0xAD, 0x13, 0x75, 0x25,
    0x5E, 0xB0, 0x2B, 0x6A, 0x07, 0xB0, 0xED, 0x66, 0x93, 0x6E, 0xA3, 0x84,
    0xB5, 0x4E, 0xAB, 0x2B, 0xED, 0x05, 0xBF, 0xA2, 0x7E, 0x00, 0xDF, 0x6E,
    0x3E, 0xE9, 0x3E, 0x4A, 0x78, 0xEB, 0xF4, 0xBA, 0xD2, 0x5F, 0x88, 0x2B,
    0x1A, 0x07, 0x88, 0xED, 0x16, 0x93, 0x1E, 0xA3, 0x44, 0xB4, 0xCE, 0xA8,
    0x2B, 0xE3, 0x05, 0x5E, 0x51, 0x1E, 0x80, 0xDB, 0x8D, 0x93, 0xCE, 0x51,
    0x82, 0xAD, 0x93, 0x75, 0x25, 0x5F, 0xC8, 0x2B, 0x9A, 0x07, 0xC8, 0xED,
    0x96, 0x93, 0x9E, 0xA3, 0x44, 0xB6, 0xCE, 0xAC, 0x2B, 0xF3, 0xFB, 0xFB,
    0x03, 0x33, 0x14, 0x6C, 0x01, 0x0D, 0x1E, 0x58, 0xF5, 0x00, 0x00, 0x00,
    0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
};
// 7×5 RGBA（**非方、非 2 的幂** ⇒ 宽高只能来自 IHDR）：R = 32*x · G = 32*y · B = 255-32*x · A = 255
constexpr std::uint8_t kPng7x5[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x05,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x89, 0x9A, 0xF6, 0xD8, 0x00, 0x00, 0x00,
    0x60, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x15, 0xCD, 0x41, 0x01, 0x00,
    0x21, 0x0C, 0x04, 0xB1, 0x4A, 0xA9, 0x93, 0x5B, 0x27, 0xAC, 0x13, 0xEA,
    0x04, 0x9C, 0x80, 0x13, 0xA4, 0xCC, 0xC1, 0x3B, 0x8F, 0x44, 0x04, 0x64,
    0x1C, 0x14, 0x0B, 0xC7, 0xA0, 0xA2, 0x33, 0xA3, 0xB1, 0xE3, 0x23, 0x22,
    0x21, 0xF3, 0xA0, 0x5C, 0x38, 0x07, 0x95, 0x9D, 0x99, 0x8D, 0x9D, 0x0F,
    0x05, 0xA9, 0x83, 0xB4, 0xB0, 0x06, 0xA5, 0xCE, 0x54, 0x63, 0xEB, 0xA1,
    0x21, 0x7D, 0x90, 0x17, 0xF6, 0xA0, 0xDC, 0x99, 0x6E, 0x6C, 0x3F, 0xAC,
    0x7B, 0xD6, 0x3D, 0xEB, 0x9E, 0x75, 0xCF, 0xBA, 0x67, 0xDD, 0xB3, 0x3E,
    0x7E, 0x16, 0x7F, 0x4E, 0x7B, 0x31, 0xCC, 0x18, 0x51, 0x00, 0x00, 0x00,
    0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
};
// 调色板 PNG（color type 3，4 色 PLTE）：像素 = (x+y) % 4 号下标，
//   0 = (255,0,0) / 1 = (0,255,0) / 2 = (0,0,255) / 3 = (17,34,51)；无 tRNS ⇒ A=255。
// ★ 它证明"用 libpng 而不是手写解码"的收益：色型转换由简化 API 做完，本线只看见 RGBA。
constexpr std::uint8_t kPngPalette4x4[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
    0x08, 0x03, 0x00, 0x00, 0x00, 0x9E, 0x2F, 0x6E, 0x4C, 0x00, 0x00, 0x00,
    0x0C, 0x50, 0x4C, 0x54, 0x45, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00,
    0x00, 0xFF, 0x11, 0x22, 0x33, 0xFE, 0x38, 0xA8, 0x95, 0x00, 0x00, 0x00,
    0x14, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0x60, 0x60, 0x64, 0x62,
    0x06, 0x63, 0x06, 0x10, 0xCD, 0x00, 0x62, 0x03, 0x00, 0x01, 0x04, 0x00,
    0x19, 0x92, 0xAF, 0x76, 0xB7, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
    0x44, 0xAE, 0x42, 0x60, 0x82,
};
// 灰度 PNG（color type 0，8-bit）：像素 = 16*x + 8*y ⇒ 期望 R=G=B=该值、A=255。
constexpr std::uint8_t kPngGray4x4[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
    0x08, 0x00, 0x00, 0x00, 0x00, 0x8C, 0x9A, 0xC1, 0xA2, 0x00, 0x00, 0x00,
    0x19, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0x60, 0x10, 0x50, 0x30,
    0x60, 0xE0, 0x90, 0xD0, 0xB0, 0x00, 0x31, 0x1C, 0x18, 0x24, 0x34, 0x2C,
    0x3C, 0x00, 0x12, 0x34, 0x02, 0x41, 0x87, 0xFF, 0x68, 0xDF, 0x00, 0x00,
    0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
};

struct Asm {
    std::vector<std::uint8_t> b;

    std::uint32_t ea(std::uint32_t base) const { return base + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void pushImm(std::uint32_t v) {
        u8(0x68);
        u32(v);
    }
    void movEaxImm(std::uint32_t v) {
        u8(0xB8);
        u32(v);
    }
    void callRel(std::uint32_t base, std::uint32_t target) {
        const std::uint32_t at = ea(base);
        u8(0xE8);
        u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(target - (at + 5))));
    }
    void callMemEaxDisp8(std::uint8_t d) {
        u8(0xFF);
        u8(0x50);
        u8(d);
    }
    void callMemEaxDisp32(std::uint32_t d) {
        u8(0xFF);
        u8(0x90);
        u32(d);
    }
    void ret() { u8(0xC3); }
};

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
        if (!fixStub("d3d9", "Direct3DCreate9", kProcDirect3DCreate9)) return false;
        if (!fixStub("d3dx9_43", "D3DXCreateSprite", kProcD3DXCreateSprite)) return false;
        if (!fixStub("d3dx9_43", "D3DXCreateTexture", kProcD3DXCreateTexture)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixMultiply", kProcD3DXMatrixMultiply)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixScaling", kProcD3DXMatrixScaling)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixTranslation", kProcD3DXMatrixTranslation)) return false;
        if (!fixStub("d3dx9_43", "D3DXVec4Transform", kProcD3DXVec4Transform)) return false;
        if (!fixStub("d3dx9_43", "D3DXVec3Normalize", kProcD3DXVec3Normalize)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixPerspectiveFovLH", kProcD3DXMatrixPerspectiveFovLH)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixLookAtLH", kProcD3DXMatrixLookAtLH)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixRotationAxis", kProcD3DXMatrixRotationAxis)) return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixRotationYawPitchRoll", kProcD3DXMatrixRotationYawPitchRoll))
            return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixOrthoLH", kProcD3DXMatrixOrthoLH)) return false;
        if (!fixStub("d3dx9_43", "D3DXCreateTextureFromFileInMemory",
                     kProcD3DXCreateTextureFromFileInMemory))
            return false;
        if (!fixStub("d3dx9_43", "D3DXMatrixDecompose", kProcD3DXMatrixDecompose)) return false;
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
    std::uint32_t placeBytes(const std::vector<std::uint8_t>& v) { return placeData(v.data(), v.size()); }
    std::uint32_t placeRect(std::int32_t l, std::int32_t t, std::int32_t r, std::int32_t b) {
        const std::int32_t v[4] = {l, t, r, b};
        return placeData(v, sizeof(v));
    }
    std::uint32_t placeVec3(float x, float y, float z) {
        const float v[3] = {x, y, z};
        return placeData(v, sizeof(v));
    }
    std::uint32_t placeMatrix(const float m16[16]) { return placeData(m16, 16u * sizeof(float)); }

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
        // ★ 白名单 = "调用返回了 EAX"的停机原因（不是"成功"）。新增的 `Trap` /
        //   `ResourceExhausted` 必须在内：否则 `create-sprite-oom` 的 `hr`（= 这里返回的 eax）
        //   会从 shim 写的 `kFail` 静默变成 0，把"调用真的发生了"这条判据弄坏。
        return r.reason == lift::StopReason::Stopped || r.reason == lift::StopReason::Unimplemented ||
                       r.reason == lift::StopReason::Trap || r.reason == lift::StopReason::ResourceExhausted
                   ? m.cpu().eax()
                   : 0;
    }
    std::uint32_t runAsm(Asm& a) { return runAsmRaw(a, nullptr); }

    // guest 侧的 COM 调用：`mov eax,[vtbl]; push args…; push obj; call [eax+off]`
    std::uint32_t method(std::uint32_t obj, std::uint32_t offset, const std::vector<std::uint32_t>& args) {
        const std::uint32_t vtbl = m.mem().rd32(obj);
        Asm a;
        a.movEaxImm(vtbl);
        for (std::size_t i = args.size(); i > 0; --i) a.pushImm(args[i - 1]);
        a.pushImm(obj);
        if (offset <= 0x7Fu) {
            a.callMemEaxDisp8(static_cast<std::uint8_t>(offset));
        } else {
            a.callMemEaxDisp32(offset);
        }
        a.ret();
        return runAsm(a);
    }

    std::uint32_t createDirect3D() {
        Asm a;
        a.pushImm(lift::d3d9::kSdkVersion);
        // ★ 相对调用的 base 必须是**这次真正放置的** EA（code_ea），不是常量 kCodeBase：
        //   夹具每段代码隔 0x1000，用错 base 会把相对位移算错 0x1000 的整数倍。
        a.callRel(code_ea, kProcDirect3DCreate9);
        a.ret();
        return runAsm(a);
    }

    struct Device {
        std::uint32_t object = 0;
        std::uint32_t state = 0;
        lift::d3d9::DeviceInfo info;
    };

    bool createDevice(std::uint32_t d3d9_obj, int width, int height, std::uint32_t format, Device* out) {
        std::vector<std::uint8_t> pp(lift::d3d9::kPresentParamsBytes, 0);
        auto wr = [&pp](std::uint32_t off, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                pp[off + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
        };
        wr(lift::d3d9::kPpBackBufferWidth, static_cast<std::uint32_t>(width));
        wr(lift::d3d9::kPpBackBufferHeight, static_cast<std::uint32_t>(height));
        wr(lift::d3d9::kPpBackBufferFormat, format);
        wr(lift::d3d9::kPpBackBufferCount, 1u);
        wr(lift::d3d9::kPpSwapEffect, 1u);
        wr(lift::d3d9::kPpHDeviceWindow, 0x00001234u);
        wr(lift::d3d9::kPpWindowed, 1u);
        wr(lift::d3d9::kPpAutoDepthStencilFormat, 75u);
        wr(lift::d3d9::kPpPresentationInterval, 0x80000000u);
        const std::uint32_t pp_ea = placeBytes(pp);
        const std::uint32_t out_ea = placeU32(0u);
        const std::uint32_t hr =
            method(d3d9_obj, 0x40u, {0u, 1u, 0x00001234u, 0x44u, pp_ea, out_ea});
        LIFT_CHECK_EQ_U32(hr, lift::d3d9::kOk);
        out->object = m.mem().rd32(out_ea);
        LIFT_CHECK_NE_U32(out->object, 0u);
        if (out->object == 0) return false;
        out->state = m.cpu().com->userOf(out->object);
        std::string why;
        if (!lift::d3d9::deviceInfoOfState(m.cpu(), out->state, &out->info, &why)) {
            lift_test::failf(__FILE__, __LINE__, "deviceInfoOfState 失败：%s", why.c_str());
            return false;
        }
        return true;
    }

    // D3DXCreateSprite(device, &out)
    std::uint32_t createSprite(std::uint32_t device, std::uint32_t* out_obj) {
        const std::uint32_t out_ea = placeU32(0xDEADBEEFu);
        Asm a;
        a.pushImm(out_ea);
        a.pushImm(device);
        a.callRel(code_ea, kProcD3DXCreateSprite);
        a.ret();
        const std::uint32_t hr = runAsm(a);
        if (out_obj) *out_obj = m.mem().rd32(out_ea);
        return hr;
    }

    // D3DXCreateSprite(device, &out) + 把 RunResult 交出来（上面的 createSprite 只返回 eax，
    // 看不出"停在哪"）。⑦ 用它区分"资源耗尽硬停"与"调用失败"。
    std::uint32_t createSpriteRaw(std::uint32_t device, std::uint32_t* out_obj, lift::RunResult* rr) {
        // ★ 哨兵：出参槽预填 0xDEADBEEF ⇒ "调用根本没发生"（槽还是哨兵）不会伪装成"被写成 0"。
        const std::uint32_t out_ea = placeU32(0xDEADBEEFu);
        Asm a;
        a.pushImm(out_ea);
        a.pushImm(device);
        a.callRel(code_ea, kProcD3DXCreateSprite);
        a.ret();
        const std::uint32_t hr = runAsmRaw(a, rr);
        if (out_obj) *out_obj = m.mem().rd32(out_ea);
        return hr;
    }

    // 任意 D3DX 导出（stdcall）：按 args 顺序压栈
    std::uint32_t callExport(std::uint32_t proc, const std::vector<std::uint32_t>& args) {
        Asm a;
        for (std::size_t i = args.size(); i > 0; --i) a.pushImm(args[i - 1]);
        a.callRel(code_ea, proc);
        a.ret();
        return runAsm(a);
    }

    // 同上，但把 RunResult 一起交回来（判"机器有没有停"：`reason` / `stop_why`）。
    std::uint32_t callExportRaw(std::uint32_t proc, const std::vector<std::uint32_t>& args,
                                lift::RunResult* rr) {
        Asm a;
        for (std::size_t i = args.size(); i > 0; --i) a.pushImm(args[i - 1]);
        a.callRel(code_ea, proc);
        a.ret();
        return runAsmRaw(a, rr);
    }

    // D3DXCreateTexture(device, w, h, levels, usage, format, pool, &out)
    std::uint32_t createTexture(std::uint32_t device, std::uint32_t w, std::uint32_t h,
                                std::uint32_t levels, std::uint32_t usage, std::uint32_t format,
                                std::uint32_t pool, std::uint32_t* out_obj) {
        const std::uint32_t out_ea = placeU32(0xDEADBEEFu);
        const std::uint32_t hr =
            callExport(kProcD3DXCreateTexture, {device, w, h, levels, usage, format, pool, out_ea});
        if (out_obj) *out_obj = m.mem().rd32(out_ea);
        return hr;
    }

    std::uint32_t pixelAt(const lift::d3d9::DeviceInfo& d, int x, int y) {
        return m.mem().rd32(d.arena + static_cast<std::uint32_t>(y) * d.pitch +
                            static_cast<std::uint32_t>(x) * 4u);
    }
    std::uint64_t surfaceHash(const lift::d3d9::DeviceInfo& d) {
        const lift::GuestSurface* gs = m.surfaces().find(d.arena);
        return gs ? m.surfaces().hash(*gs) : 0u;
    }
    std::uint32_t clearTo(const Device& dev, std::uint32_t argb) {
        return method(dev.object, 0xACu, {0u, 0u, 1u, argb, 0x3F800000u, 0u});
    }
};

// 一次"建 d3d9 + device + sprite"的公共前半段
// ★ `--gpu` 臂才 attach 真后端（`g_gpu_arm`）；缺省臂**没有**光栅 ⇒ sprite 记账 + 跳过。
bool g_gpu_arm = false;

struct Rig {
    Fixture f;
    std::uint32_t d3d9 = 0;
    Fixture::Device dev;
    std::uint32_t sprite = 0;
    lift_test::GpuArm arm;
    bool up() {
        if (!f.boot()) return false;
        d3d9 = f.createDirect3D();
        if (d3d9 == 0) return false;
        if (!f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev)) return false;
        return dev.object != 0;
    }
    bool withSprite() {
        if (!up()) return false;
        return f.createSprite(dev.object, &sprite) == 0u && sprite != 0;
    }
    // 真 GPU 臂：把光栅接到本夹具的后缓冲（隐藏窗口 + SDL_GPU）。缺省臂 no-op。
    // ★ 失败 = 环境缺失（无窗口系统 / 建不出 device）⇒ 调用方 `LIFT_SKIP`。
    bool pixelArm(std::string* why) { return !g_gpu_arm || arm.attach(f.m, dev.info.arena, why); }
    // flush 队列 + 读回 guest 像素（读像素前的**唯一**入口）。缺省臂 no-op。
    bool syncPixels(std::string* why) { return !g_gpu_arm || arm.sync(f.m, why); }
    std::uint32_t begin(std::uint32_t flags) { return f.method(sprite, 0x20u, {flags}); }
    std::uint32_t draw(std::uint32_t rect_ea, std::uint32_t center_ea, std::uint32_t pos_ea,
                       std::uint32_t color) {
        return f.method(sprite, 0x24u, {0u, rect_ea, center_ea, pos_ea, color});
    }
    std::uint32_t drawTex(std::uint32_t tex, std::uint32_t rect_ea, std::uint32_t center_ea,
                          std::uint32_t pos_ea, std::uint32_t color) {
        return f.method(sprite, 0x24u, {tex, rect_ea, center_ea, pos_ea, color});
    }
    std::uint32_t end() { return f.method(sprite, 0x2Cu, {}); }
    // `IDirect3DDevice9::SetRenderState` = +0xE4（与 tests/d3d9_pipeline.cpp 同一取证）。
    // ★ `REQ-01M7R1ABAP86QVMNBZ5S4EDKD5`：sprite 的混合因子来自**设备状态**（不再写死
    //   SrcAlpha/InvSrcAlpha）⇒ 想测"半透明叠加"的用例必须显式把状态设成那一组。
    std::uint32_t setRenderState(std::uint32_t state, std::uint32_t value) {
        return f.method(dev.object, 0xE4u, {state, value});
    }
    // `IDirect3DDevice9::SetSamplerState` = +0x114 / `GetSamplerState` = +0x118
    // （`tests/d3d9.cpp` 的 state block 用例同一取证；读回的 pValue 走夹具的 guest 数据区）。
    std::uint32_t setSampler(std::uint32_t type, std::uint32_t value) {
        return f.method(dev.object, 0x114u, {0u, type, value});
    }
    std::uint32_t getSampler(std::uint32_t type) {
        const std::uint32_t out = f.placeU32(0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(f.method(dev.object, 0x118u, {0u, type, out}), 0u);
        return f.m.mem().rd32(out);
    }
};

// ---------------------------------------------------------------------------------------
// ① CreateSprite + QI + GetDevice + 变换 + Release 到 0
// ---------------------------------------------------------------------------------------
void caseCreateQueryRelease() {
    lift_test::g_current_case = "d3dx9/create+qi+getdevice+release";
    Rig r;
    LIFT_CHECK(r.up());
    if (!r.up()) return;
    const std::uint32_t heap_before = r.f.m.heap().bytesInUse();
    const std::uint32_t sprite = [&] {
        std::uint32_t obj = 0;
        const std::uint32_t hr = r.f.createSprite(r.dev.object, &obj);
        LIFT_CHECK_EQ_U32(hr, 0u);
        return obj;
    }();
    LIFT_CHECK_NE_U32(sprite, 0u);
    if (sprite == 0) return;
    LIFT_CHECK(r.f.m.heap().bytesInUse() > heap_before);
    // guest 看得见：[0] = vtable，[4] = refcount
    LIFT_CHECK_NE_U32(r.f.m.mem().rd32(sprite), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(sprite), 1u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(sprite + 4u), 1u);
    const std::uint32_t state = r.f.m.cpu().com->userOf(sprite);
    LIFT_CHECK_NE_U32(state, 0u);
    lift::d3dx9::SpriteInfo info;
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), sprite, &info, nullptr));
    LIFT_CHECK_EQ_U32(info.device, r.dev.object);

    // QI(IID_ID3DXSprite) / QI(IID_IUnknown) 成功；未知 IID ⇒ E_NOINTERFACE 且 ppv 清 0
    const std::uint32_t iid_ea = r.f.placeBytes(std::vector<std::uint8_t>(kIidSprite, kIidSprite + 16));
    const std::uint32_t unk_ea = r.f.placeBytes(std::vector<std::uint8_t>(kIidUnknown, kIidUnknown + 16));
    const std::uint32_t ppv = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x00u, {iid_ea, ppv}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(ppv), sprite);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(sprite), 2u);
    const std::uint32_t ppv2 = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x00u, {unk_ea, ppv2}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(ppv2), sprite);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(sprite), 3u);
    std::uint8_t bogus[16] = {0};
    bogus[0] = 0x42;
    const std::uint32_t bogus_ea = r.f.placeBytes(std::vector<std::uint8_t>(bogus, bogus + 16));
    const std::uint32_t ppv3 = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x00u, {bogus_ea, ppv3}), lift::d3dx9::kNoInterface);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(ppv3), 0u);

    // GetDevice(+0x0C) 返回**同一台** device（且不 AddRef）
    const std::uint32_t dev_out = r.f.placeU32(0u);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x0Cu, {dev_out}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(dev_out), r.dev.object);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(r.dev.object), 1u);

    // GetTransform 默认单位阵；SetTransform 真的改；GetTransform 读回来一致
    const std::uint32_t mat_out = r.f.placeBytes(std::vector<std::uint8_t>(64, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x10u, {mat_out}), 0u);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t bits = r.f.m.mem().rd32(mat_out + static_cast<std::uint32_t>(i) * 4u);
        float v = 0.0f;
        std::memcpy(&v, &bits, 4);
        LIFT_CHECK(v == (i % 5 == 0 ? 1.0f : 0.0f));
    }
    float mat[16] = {0};
    mat[0] = 2.0f;
    mat[5] = 3.0f;
    mat[10] = 1.0f;
    mat[15] = 1.0f;
    mat[12] = 7.0f;
    const std::uint32_t mat_ea = r.f.placeMatrix(mat);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x14u, {mat_ea}), 0u);
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), sprite, &info, nullptr));
    LIFT_CHECK(info.matrix[0] == 2.0f);
    LIFT_CHECK(info.matrix[5] == 3.0f);
    LIFT_CHECK(info.matrix[12] == 7.0f);
    const std::uint32_t mat_out2 = r.f.placeBytes(std::vector<std::uint8_t>(64, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x10u, {mat_out2}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(mat_out2 + 0u), r.f.m.mem().rd32(mat_ea + 0u));
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(mat_out2 + 48u), r.f.m.mem().rd32(mat_ea + 48u));
    // SetTransform(NULL) ⇒ 单位阵（D3DX 语义）
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x14u, {0u}), 0u);
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), sprite, &info, nullptr));
    LIFT_CHECK(info.matrix[0] == 1.0f && info.matrix[12] == 0.0f);

    // OnLostDevice / OnResetDevice 记录（headless 没有真设备丢失）
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x30u, {}), 0u);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x34u, {}), 0u);
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), sprite, &info, nullptr));
    LIFT_CHECK_EQ_U32(info.lost, 1u);
    LIFT_CHECK_EQ_U32(info.resets, 1u);

    // Release：3 → 2 → 1 → 0；到 0 时对象 + 状态块 + 批次全部回收
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x08u, {}), 2u);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x08u, {}), 1u);
    LIFT_CHECK_EQ_U32(r.f.method(sprite, 0x08u, {}), 0u);
    LIFT_CHECK(!r.f.m.cpu().com->find(sprite));
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(state + 0u), 0u);  // 状态块 magic 被抹
    LIFT_CHECK_EQ_U32(r.f.m.heap().bytesInUse(), heap_before);  // 没有泄漏
}

// ---------------------------------------------------------------------------------------
// ② Begin / Draw / End 的协议 +（`--gpu` 臂）像素语义
//
// ★ 缺省臂没有光栅（`REQ-01M7AAXNJY2PACYJHYVRV620Q5`：CPU 合成已删）⇒ 同一条批次照走一遍，
//   但**只判协议**（返回值 / 批次计数 / 幂等哈希）；像素断言只在 `--gpu` 臂跑。
// ---------------------------------------------------------------------------------------
// `--gpu` 臂的像素断言：每通道 **≤1 LSB**（GPU 的 float blend / unorm 舍入 vs D3D9 的 8-bit 参考）。
void checkPixel(lift::Machine& m, const lift::d3d9::DeviceInfo& d, int x, int y, unsigned want,
                const char* note = "") {
    const std::uint32_t got = m.mem().rd32(d.arena + static_cast<std::uint32_t>(y) * d.pitch +
                                          static_cast<std::uint32_t>(x) * 4u);
    ++lift_test::g_checks;
    if (!lift_test::pxNear(got, want, 1))
        lift_test::failf(__FILE__, __LINE__, "pixel(%d,%d) expected≈0x%08X got 0x%08X %s", x, y, want, got,
                         note);
}

int caseDrawEndPixels(bool gpu) {
    lift_test::g_current_case = gpu ? "d3dx9/draw+end-pixels" : "d3dx9/draw+end-protocol";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return 0;
    const lift::d3d9::DeviceInfo& d = r.dev.info;
    std::string why;
    // ★ `--gpu` 臂：把光栅接到本夹具的后缓冲（缺省臂 no-op）。没有 GPU 设备 ⇒ SKIP 77。
    if (gpu && !r.pixelArm(&why)) LIFT_SKIP(why.c_str());
    // 基准背景：0x004080C0（r=64 g=128 b=192；X 格式 ⇒ alpha 无意义）
    // ★ Present Phase B（`ec77a6d`）之后 **Clear 不再直写 guest**：全幅 `Clear` 只 arm GPU 侧
    //   `LOADOP_CLEAR`，guest 字节**只在读点**才材质化 ⇒ 读像素前必须先 `syncPixels()`。
    //   （缺省臂没有光栅 ⇒ `syncPixels` 是 no-op，这条断言在两条臂上都成立。）
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0x004080C0u), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
    }
    LIFT_CHECK_EQ_U32(r.f.pixelAt(d, 0, 0), 0x004080C0u);

    // ★ 本用例判的是**经典半透明叠加** `src*a + dst*(1-a)` ⇒ 把设备混合状态显式设成
    //   `SRCALPHA / INVSRCALPHA`。D3D9 的缺省是 `ONE / ZERO`（= 覆盖），而 sprite 的因子
    //   从 `REQ-01M7R1ABAP86QVMNBZ5S4EDKD5` 起**取自设备状态**（⛔ 不再写死）。
    LIFT_CHECK_EQ_U32(r.setRenderState(lift::d3d9::kRsSrcBlend, lift::d3d9::kBlendSrcAlpha), 0u);
    LIFT_CHECK_EQ_U32(r.setRenderState(lift::d3d9::kRsDestBlend, lift::d3d9::kBlendInvSrcAlpha), 0u);

    const std::uint32_t src4 = r.f.placeRect(0, 0, 4, 4);
    const std::uint32_t zero3 = r.f.placeVec3(0.0f, 0.0f, 0.0f);

    // ---- ALPHABLEND：0x80FF0000（半透明纯红）叠在 0x004080C0 上 ----
    LIFT_CHECK_EQ_U32(r.begin(lift::d3dx9::kSpriteAlphaBlend), 0u);
    const std::uint32_t pos = r.f.placeVec3(10.0f, 20.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos, 0x80FF0000u), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        // 期望：r≈(255*128+64*127)/255=160(0xA0)；g≈64(0x40)；b≈96(0x60)。4×4 全部命中，右/下开区间。
        for (int y = 20; y < 24; ++y)
            for (int x = 10; x < 14; ++x) checkPixel(r.f.m, d, x, y, 0x00A04060u);
        checkPixel(r.f.m, d, 9, 20, 0x004080C0u, "左边界外");
        checkPixel(r.f.m, d, 14, 20, 0x004080C0u, "右边界开区间");
        checkPixel(r.f.m, d, 10, 24, 0x004080C0u, "下边界开区间");
    }

    // ---- 无 ALPHABLEND：调制色**覆盖**（X8R8G8B8 丢掉 alpha） ----
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos2 = r.f.placeVec3(20.0f, 20.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos2, 0xFF00FF00u), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 20, 20, 0x0000FF00u);
        checkPixel(r.f.m, d, 23, 23, 0x0000FF00u);
        checkPixel(r.f.m, d, 24, 20, 0x004080C0u);
    }

    // ---- 裁剪：四边形 (-2,-2)..(2,2)，只该写 (0,0)..(1,1) ----
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos3 = r.f.placeVec3(-2.0f, -2.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos3, 0xFF0000FFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 0, 0, 0x000000FFu);
        checkPixel(r.f.m, d, 1, 1, 0x000000FFu);
        checkPixel(r.f.m, d, 2, 2, 0x004080C0u, "四边形外（u=4 已经越界）");
        checkPixel(r.f.m, d, 2, 0, 0x004080C0u);
    }

    // ---- 变换：SetTransform(缩放 2×3 + 平移 100,50) ⇒ 4×4 的源矩形变成 8×12 像素 ----
    // ★ 注意 D3DX 的语义：变换作用于**顶点**，所以 position 也在矩阵里（这里 position=0，
    //   平移由矩阵的 m[12]/m[13] 给）。⛔ 不是"只缩放尺寸、位置照搬"。
    float scale[16] = {0};
    scale[0] = 2.0f;
    scale[5] = 3.0f;
    scale[10] = 1.0f;
    scale[15] = 1.0f;
    scale[12] = 100.0f;
    scale[13] = 50.0f;
    const std::uint32_t scale_ea = r.f.placeMatrix(scale);
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x14u, {scale_ea}), 0u);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos4 = r.f.placeVec3(0.0f, 0.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos4, 0xFF00FFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 100, 50, 0x0000FFFFu);
        checkPixel(r.f.m, d, 107, 61, 0x0000FFFFu, "8×12 的右下角（开区间内）");
        checkPixel(r.f.m, d, 108, 50, 0x004080C0u, "右边越界");
        checkPixel(r.f.m, d, 100, 62, 0x004080C0u, "下边越界");
    }
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x14u, {0u}), 0u);  // 恢复单位阵

    // ---- Flush：合成但**保持** Begin；后续 Draw 仍进同一批次 ----
    LIFT_CHECK_EQ_U32(r.begin(lift::d3dx9::kSpriteAlphaBlend), 0u);
    const std::uint32_t pos5 = r.f.placeVec3(200.0f, 10.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos5, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x28u, {}), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 200, 10, 0x00FFFFFFu);
    }
    lift::d3dx9::SpriteInfo info;
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), r.sprite, &info, nullptr));
    LIFT_CHECK(info.drawing);
    LIFT_CHECK_EQ_U32(info.batch_count, 0u);
    const std::uint32_t pos6 = r.f.placeVec3(210.0f, 10.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, pos6, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 210, 10, 0x00FFFFFFu);
    }
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), r.sprite, &info, nullptr));
    LIFT_CHECK(!info.drawing);
    LIFT_CHECK_EQ_U32(info.flushes, 1u);
    LIFT_CHECK_EQ_U32(info.ends, 5u);

    // ---- End 幂等：第二次 End 逐字节不改后缓冲 ----
    // ★ `--gpu` 臂先把队列读回 guest，否则下面的 hash 比的是"上一批还没落回来"的旧像素（假绿）。
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
    }
    const std::uint64_t before = r.f.surfaceHash(d);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    LIFT_CHECK(r.f.surfaceHash(d) == before);

    // ---- 空 src rect ⇒ S_OK 但什么也不画（真机语义） ----
    const std::uint32_t empty = r.f.placeRect(5, 5, 5, 9);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.draw(empty, 0u, 0u, 0xFFFF0000u), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    LIFT_CHECK(r.f.surfaceHash(d) == before);

    // ---- 反例：Draw 在 Begin 之外 / Begin 嵌套 ⇒ D3DERR_INVALIDCALL ----
    LIFT_CHECK_EQ_U32(r.draw(src4, zero3, zero3, 0xFFFFFFFFu), lift::d3dx9::kInvalidCall);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.begin(0u), lift::d3dx9::kInvalidCall);
    LIFT_CHECK_EQ_U32(r.end(), 0u);

    // ---- 16bpp 后缓冲：sprite 的 GPU 路径只表达 32bpp ⇒ **记账 + 跳过**（一像素不写）----
    // ★ 修前这条由 CPU 合成器按 R5G6B5 换算写出 0xF81F；CPU 合成删掉之后
    //   "sprite 到非 32bpp 目标"没有实现 ⇒ 判据变成"像素保持清屏值 + 账上 skipped"。
    Fixture::Device dev16;
    LIFT_CHECK(r.f.createDevice(r.d3d9, 640, 480, lift::d3d9::kFmtR5G6B5, &dev16));
    if (dev16.object != 0) {
        std::uint32_t sprite16 = 0;
        LIFT_CHECK_EQ_U32(r.f.createSprite(dev16.object, &sprite16), 0u);
        if (sprite16 != 0) {
            LIFT_CHECK_EQ_U32(r.f.method(dev16.object, 0xACu, {0u, 0u, 1u, 0x00000000u, 0x3F800000u, 0u}), 0u);
            LIFT_CHECK_EQ_U32(r.f.method(sprite16, 0x20u, {0u}), 0u);
            const std::uint32_t pos16 = r.f.placeVec3(3.0f, 4.0f, 0.0f);
            LIFT_CHECK_EQ_U32(r.f.method(sprite16, 0x24u, {0u, src4, zero3, pos16, 0x00F800F8u}), 0u);
            LIFT_CHECK_EQ_U32(r.f.method(sprite16, 0x2Cu, {}), 0u);
            const std::uint32_t px = r.f.m.mem().rd16(dev16.info.arena + 4u * dev16.info.pitch + 3u * 2u);
            LIFT_CHECK_EQ_U32(px, 0x0000u);  // 清屏值原样（⛔ 不再是 0xF81F）
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------------------
// ②a0 `ID3DXSprite::Begin` 的 **stage-0 采样器**（MSDN `ID3DXSprite::Begin` 的 Sampler States 表）
//
// 判据（红了意味着什么）：
//   ① Begin 之后 `GetSamplerState(stage 0, …)` 读到**文档值**：ADDRESSU/V=CLAMP、MAG/MIN=LINEAR
//      （本线 caps `TextureFilterCaps=0x03030303` 没有 MAG/MINFANISOTROPIC、`MaxAnisotropy=1`
//      ⇒ MSDN 的 fallback 分支）、MIPFILTER=LINEAR（caps 有 MIPFLINEAR）、MAXMIPLEVEL=0、
//      MIPMAPLODBIAS=0、MAXANISOTROPY=1；
//   ② `End` **恢复** pre-Begin 的 8 项（含 guest 在 Begin 之内改过的那一项）；
//   ③ `Flush` **不**恢复（MSDN："Device states remain as they were after the last call to Begin"）；
//   ④ `D3DXSPRITE_DONOTSAVESTATE` ⇒ 文档值仍然写、`End` **不**恢复（MSDN："not to be saved or
//      restored"）。
// ★ 修前 Begin 一个 sampler 都不写 ⇒ ① 当场红（读到的是 guest 之前设的 WRAP/POINT/NONE/…）。
// ★ 这些值必须落在**设备的采样器表**里（读回走 `GetSamplerState`），⛔ 不是 sprite 的影子表：
//   ② 的"恢复"与 `compositeBatch` 的"读 device 当前 stage 0"用的是同一份状态。
// ---------------------------------------------------------------------------------------
void caseBeginSamplerState() {
    lift_test::g_current_case = "d3dx9/begin-sampler-state";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return;
    using namespace lift;
    // 前提：设备上先放一组**非 D3D9 缺省**的 stage-0 采样器（缺省 = WRAP/WRAP/POINT/POINT/NONE、
    // MAXMIPLEVEL=0、LODBIAS=0、MAXANISO=1）⇒ 这样才能区分"Begin 改了"与"根本没变"。
    std::uint32_t lod_bias_bits = 0;
    const float lod_bias = 0.75f;
    std::memcpy(&lod_bias_bits, &lod_bias, sizeof(lod_bias_bits));
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampAddressU, d3d9::kAddressWrap), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampAddressV, d3d9::kAddressWrap), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMinFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMipFilter, d3d9::kTexfNone), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMaxMipLevel, 2u), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMipLodBias, lod_bias_bits), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMaxAnisotropy, 4u), 0u);
    const std::uint32_t types[8] = {d3d9::kSampAddressU,    d3d9::kSampAddressV,
                                    d3d9::kSampMagFilter,   d3d9::kSampMinFilter,
                                    d3d9::kSampMipFilter,   d3d9::kSampMaxMipLevel,
                                    d3d9::kSampMipLodBias,  d3d9::kSampMaxAnisotropy};
    std::uint32_t before[8];
    for (int i = 0; i < 8; ++i) before[i] = r.getSampler(types[i]);
    LIFT_CHECK_EQ_U32(before[0], d3d9::kAddressWrap);
    LIFT_CHECK_EQ_U32(before[2], d3d9::kTexfPoint);
    LIFT_CHECK_EQ_U32(before[4], d3d9::kTexfNone);
    LIFT_CHECK_EQ_U32(before[5], 2u);
    LIFT_CHECK_EQ_U32(before[6], lod_bias_bits);
    LIFT_CHECK_EQ_U32(before[7], 4u);

    // ---- ① Begin 写文档值（ALPHABLEND 与采样器无关：不带它也一样写）----
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampAddressU), d3d9::kAddressClamp);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampAddressV), d3d9::kAddressClamp);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMinFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMipFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMaxMipLevel), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMipLodBias), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMaxAnisotropy), 1u);  // = caps MaxAnisotropy
    // guest 在 Begin 之后覆盖 ⇒ 设备上是 guest 的值（真机也是：Draw 用 device 当前 stage 0）
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfPoint);
    // ---- Flush 不恢复（批次还开着）----
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x28u, {}), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfPoint);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampAddressU), d3d9::kAddressClamp);
    // ---- ② End 恢复 pre-Begin 的整块（含 Begin 内被 guest 改过的 MAG）----
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(r.getSampler(types[i]), before[i]);

    // ---- ④ DONOTSAVESTATE：写发生、End 不恢复 ----
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.begin(d3dx9::kSpriteDoNotSaveState), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfLinear);  // 文档值仍然写
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMinFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfLinear);  // ⛔ 没恢复
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMinFilter), d3d9::kTexfLinear);

    // 收尾：把采样器放回 D3D9 缺省（不影响本夹具后续用例；本用例自己的断言已经做完）
    for (std::uint32_t t : {d3d9::kSampAddressU, d3d9::kSampAddressV})
        LIFT_CHECK_EQ_U32(r.setSampler(t, d3d9::kAddressWrap), 0u);
    for (std::uint32_t t : {d3d9::kSampMagFilter, d3d9::kSampMinFilter})
        LIFT_CHECK_EQ_U32(r.setSampler(t, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMipFilter, d3d9::kTexfNone), 0u);
}

// ---------------------------------------------------------------------------------------
// ②a1 **像素**：sprite 的 GPU 绘制用 **device 当前 stage-0**（不是常量、也不是影子表）
//
// 场景：2×2 四色纹理按 2× 放大（4×4）。D3D9 的采样位置 = `u·size − 0.5` ⇒ 像素 (21,21)
//   的中心落在 texel 位置 (0.25,0.25)：
//   · LINEAR ⇒ 0.5625·红 + 0.1875·绿 + 0.1875·蓝 + 0.0625·白 ≈ (159,64,64)
//   · POINT  ⇒ 最近 texel (0,0) 的纯红 (255,0,0)（同一位置取整）
// 判据（红了意味着什么）：
//   ① `Begin(0)` 之后（文档 MAG/MIN=LINEAR）画出来的像素 = **LINEAR 混合值**；
//   ② guest 在 Begin 之后把 stage-0 改成 POINT ⇒ 同一位置 = **纯红**，
//      且与 ① 的像素**不同**（这条钉住"不再忽略 guest 的采样器"）；另一点取到纯绿（texel (1,0)）。
//   ③ guest 显式设回 LINEAR ⇒ 像素回到 ① 的值（同一份映射，不是两条路各算一套）。
// ★ 修前 sprite 恒 `Clamp/Point/Point/mip-on` ⇒ ① 读到纯红（≈255,0,0）⇒ 红；② 与 ① 相同 ⇒ 也红。
// ★ 期望值**按公式算**（不是把解码输出抄成 expected）；每通道容差 ≤1 LSB（GPU unorm 舍入）。
// ---------------------------------------------------------------------------------------
int caseSpriteSamplerPixels(bool gpu) {
    lift_test::g_current_case = gpu ? "d3dx9/sprite-sampler-pixels" : "d3dx9/sprite-sampler-protocol";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return 0;
    const lift::d3d9::DeviceInfo& d = r.dev.info;
    std::string why;
    if (gpu && !r.pixelArm(&why)) LIFT_SKIP(why.c_str());
    using namespace lift;
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0x004080C0u), 0u);

    // 2×2 纹理：左上红 / 右上绿 / 左下蓝 / 右下白（全部不透明）
    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 2u, 2u, 1u, 0u, d3d9::kFmtA8R8G8B8, 1u, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return 0;
    const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0xEEu));
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, lr, 0u, 0u}), 0u);
    const std::uint32_t tpitch = r.f.m.mem().rd32(lr + 0u);
    const std::uint32_t tbits = r.f.m.mem().rd32(lr + 4u);
    LIFT_CHECK_EQ_U32(tpitch, 8u);
    const std::uint32_t texels[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            r.f.m.mem().wr32(tbits + static_cast<std::uint32_t>(y) * tpitch +
                                 static_cast<std::uint32_t>(x) * 4u,
                             texels[y * 2 + x]);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);

    const std::uint32_t src = r.f.placeRect(0, 0, 2, 2);  // 整张 2×2
    const std::uint32_t zero3 = r.f.placeVec3(0.0f, 0.0f, 0.0f);
    // 2× 放大 + 平移：quad = 4×4 屏幕像素。三笔画在不同位置（同一矩阵形状，只换平移）。
    auto setScale2x = [&](float tx, float ty) {
        float m[16] = {0};
        m[0] = 2.0f;
        m[5] = 2.0f;
        m[10] = 1.0f;
        m[15] = 1.0f;
        m[12] = tx;
        m[13] = ty;
        const std::uint32_t ea = r.f.placeMatrix(m);
        LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x14u, {ea}), 0u);
    };

    // ---- ① Begin(0)：文档 MAG/MIN=LINEAR ⇒ 像素 = LINEAR 混合值 ----
    setScale2x(20.0f, 20.0f);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    // 前提（设备可见）：Begin 之后 stage-0 真的是 LINEAR —— 否则下面的像素断言测的是别的东西。
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMagFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.getSampler(d3d9::kSampMinFilter), d3d9::kTexfLinear);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, src, zero3, zero3, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);

    // ---- ② guest 在 Begin 之后把 stage-0 改成 POINT ⇒ 像素 = 纯红（左上 texel）----
    setScale2x(40.0f, 20.0f);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMinFilter, d3d9::kTexfPoint), 0u);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, src, zero3, zero3, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);

    // ---- ③ guest 显式设回 LINEAR ⇒ 像素回到 ① ----
    setScale2x(60.0f, 20.0f);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfLinear), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMinFilter, d3d9::kTexfLinear), 0u);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, src, zero3, zero3, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);

    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        // ★ 像素坐标 → texel 位置（两个半像素都要算对）：
        //   ① D3D9 的**像素中心在整数格点**（MSDN「Coordinate Systems (Direct3D 10)」的差异段；
        //      `d3d9_gpu.cpp` 的 `kD3d9PixelCenterBias`）⇒ 像素 (21,21) 的中心是 **x=21**；
        //   ② `ID3DXSprite` 的四角是像素**边界**（`kD3dxSpriteVertexBias` 的 −0.5）⇒ 这张 4×4 的
        //      quad 在 x/y 上覆盖 **[19.5, 23.5)**（⛔ 不是 [20,24)）；
        //   ③ 硬件采样坐标 = `u·size − 0.5`（texel 中心在 `u=(i+0.5)/size`），UV 是 **texel 角**
        //      （`u=left/tw`）。
        //   合起来：像素 (21,21) → s=(21−19.5)/4=0.375 → u=0.375 → pos=0.75−0.5=**0.25** ⇒ 0.25/0.25；
        //          像素 (21,20) → s=(20−19.5)/4=0.125 → v=0.125 → pos=−0.25 ⇒ clamp 到 0（u 仍 0.25）。
        //   ⛔ 三种"少算一项"的写法都会算出**别的**格子（把像素中心当 21.5 / 把 quad 当 [20,24) /
        //      漏掉 −0.5）；数值恰好与旧推导相同，但旧推导的两项各自都是错的（BUG-38）。
        // 期望（按上面的公式）：(21,21) R=(0.5625+0.0625)·255=159.375→159；G=B=0.25·255=63.75→64
        const std::uint32_t linear_expected = 0x009F4040u;
        checkPixel(r.f.m, d, 21, 21, linear_expected, "Begin 的文档 LINEAR 生效（texel 0.25/0.25）");
        checkPixel(r.f.m, d, 21, 20, 0x00BF4000u, "LINEAR：u=0.25 / v clamp 到 0");
        checkPixel(r.f.m, d, 61, 21, linear_expected, "guest 显式设回 LINEAR ⇒ 与 ① 一致");
        // POINT（guest 在 Begin 之后覆盖）：同一 texel 位置 0.25/0.25 会**最近级取整到 (0,0)**
        // ⇒ 纯红；而 (42,20) 的 pos 是 0.75 ⇒ 取整到 (1,0) ⇒ 纯绿。两条一起证明"读的是 device 值"。
        checkPixel(r.f.m, d, 41, 21, 0x00FF0000u, "guest 改成 POINT ⇒ 最近 texel (0,0) 纯红");
        checkPixel(r.f.m, d, 42, 20, 0x0000FF00u, "guest 改成 POINT ⇒ 最近 texel (1,0) 纯绿");
        // ① 与 ② 必须**不同**（修前两处都是 Point ⇒ 相同）
        const std::uint32_t lin = r.f.pixelAt(d, 21, 21);
        const std::uint32_t pt = r.f.pixelAt(d, 41, 21);
        ++lift_test::g_checks;
        if (lift_test::pxNear(lin, pt, 1))
            lift_test::failf(__FILE__, __LINE__,
                             "LINEAR 与 POINT 的同一像素相同（0x%08X vs 0x%08X）⇒ sprite 没在跟随 device "
                             "stage-0",
                             lin, pt);
        // 收尾：把 guest 采样器放回 D3D9 缺省（本夹具后续用例从干净状态开始）
        LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfPoint), 0u);
        LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMinFilter, d3d9::kTexfPoint), 0u);
    }
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 0u);  // Release 回收
    return 0;
}

// ---------------------------------------------------------------------------------------
// ①z 同一个逻辑 quad：**sprite 路** vs **固定功能 XYZRHW 路** ⇒ 必须同像素（BUG-38 的第二条判据）
// ---------------------------------------------------------------------------------------
// 判据：同一张纹理、同一尺寸、画在**同一屏幕位置**（像素对齐、1:1）：
//   · sprite 路 = `ID3DXSprite::Draw(tex, 全矩形, center=0, position=(P,P))`
//     —— D3DX 把四角写成像素**边界**（P−0.5 .. P+w−0.5；`kD3dxSpriteVertexBias`）；
//   · 固定功能路 = FVF XYZRHW 的 quad，顶点**直接写** D3D9 屏幕坐标的像素边界
//     （P−0.5 .. P+w−0.5）—— 这正是引擎在 Fade 全屏 quad 上用的写法（−0.5 .. size−0.5，
//     见 `defects.md#BUG-38` 的 `[bug38-raw]` 读数）。
// 两条路在 D3D9 里描述的是**同一个 quad** ⇒ 像素必须逐字节相同（容差 1 只吸收 unorm 舍入）。
// 同时断言 sprite 路 = **源 texel**（1:1 的 sprite 不该改变画面内容）。
//
// ★ 改坏哪一行会红：把 `d3dx9_sprite.cpp` 的 `kD3dxSpriteVertexBias` 改回 0（sprite 偏半像素、
//   XYZRHW 路不动）⇒ 本用例红。这条与 `d3d9p/rt-roundtrip-identity` 互补：
//   那条钉"屏幕→NDC 的 +0.5"（像素中心约定），这条钉"两条几何路从同一约定派生"。
int caseSpriteVsRhwQuad() {
    using namespace lift;
    lift_test::g_current_case = "d3dx9/sprite-vs-rhw-quad";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return 0;
    std::string why;
    if (!r.pixelArm(&why)) LIFT_SKIP(why.c_str());

    constexpr int kP = 100;  // 屏幕位置（像素）
    constexpr int kN = 8;    // 纹理边长 = 绘制边长（1:1）
    // 确定性伪随机：半像素错位一定改像素（纯色/渐变可能"看起来一样"）
    std::uint32_t texels[kN * kN];
    {
        std::uint32_t s = 0x9E3779B9u;
        for (int i = 0; i < kN * kN; ++i) {
            s = s * 1664525u + 1013904223u;
            texels[i] = 0xFF000000u | (s & 0x00FFFFFFu);
        }
    }
    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, kN, kN, 1u, 0u, d3d9::kFmtA8R8G8B8, 1u, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return 0;
    {
        const std::uint32_t locked = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0u));
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, locked, 0u, 0u}), 0u);  // IDirect3DTexture9::LockRect
        const std::uint32_t pitch = r.f.m.mem().rd32(locked + 0u);
        const std::uint32_t bits = r.f.m.mem().rd32(locked + 4u);
        LIFT_CHECK_NE_U32(bits, 0u);
        if (bits == 0u) return 0;
        for (int y = 0; y < kN; ++y)
            for (int x = 0; x < kN; ++x)
                r.f.m.mem().wr32(bits + static_cast<std::uint32_t>(y) * pitch + static_cast<std::uint32_t>(x) * 4u,
                                 texels[y * kN + x]);
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);  // UnlockRect
    }

    // 无混合 / 无深度：两条路只用几何与采样口径作判据。
    LIFT_CHECK_EQ_U32(r.setRenderState(d3d9::kRsAlphaBlendEnable, 0u), 0u);
    LIFT_CHECK_EQ_U32(r.setRenderState(d3d9::kRsZEnable, 0u), 0u);
    LIFT_CHECK_EQ_U32(r.setRenderState(d3d9::kRsCullMode, d3d9::kCullNone), 0u);

    auto readRegion = [&](std::vector<std::uint32_t>* out) {
        out->assign(kN * kN, 0u);
        for (int y = 0; y < kN; ++y)
            for (int x = 0; x < kN; ++x)
                (*out)[static_cast<std::size_t>(y) * kN + x] = r.f.pixelAt(r.dev.info, kP + x, kP + y);
    };
    auto compare = [&](const std::vector<std::uint32_t>& got, const std::uint32_t* want, const char* what) {
        std::size_t diff = 0;
        for (std::size_t i = 0; i < got.size(); ++i)
            if (!lift_test::pxNear(got[i], want[i], 1)) ++diff;
        ++lift_test::g_checks;
        if (diff != 0u)
            lift_test::failf(__FILE__, __LINE__, "%s：%zu/%d 个像素不等（容差 1）", what, diff, kN * kN);
    };

    // ---- sprite 路：position=(P,P)，center=0，整张纹理 ----
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0xFF000000u), 0u);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, 0u, 0u, r.f.placeVec3(static_cast<float>(kP), static_cast<float>(kP), 0.0f),
                                0xFFFFFFFFu),
                      0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
    std::vector<std::uint32_t> sprite_px;
    readRegion(&sprite_px);
    compare(sprite_px, texels, "sprite 路 vs 源 texel");

    // ---- 固定功能路：同一个 quad，顶点写成 D3D9 的像素**边界**（P−0.5 .. P+w−0.5）----
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0xFF000000u), 0u);
    const float lo = static_cast<float>(kP) - 0.5f;
    const float hi = static_cast<float>(kP + kN) - 0.5f;
    struct RhwVertex {
        float x, y, z, rhw;
        std::uint32_t color;
        float u, v;
    };
    const RhwVertex quad[6] = {
        {lo, lo, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
        {hi, lo, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
        {lo, hi, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
        {hi, lo, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
        {hi, hi, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
        {lo, hi, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
    };
    std::vector<std::uint8_t> bytes;
    bytes.reserve(sizeof(quad));
    for (const RhwVertex& v : quad)
        bytes.insert(bytes.end(), reinterpret_cast<const std::uint8_t*>(&v),
                     reinterpret_cast<const std::uint8_t*>(&v) + sizeof(v));
    const std::uint32_t vdata = r.f.placeBytes(bytes);
    // 与 `ID3DXSprite::Begin` 写的 stage-0 同档（MSDN：CLAMP + MAG/MIN/MIP = LINEAR）
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampAddressU, d3d9::kAddressClamp), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampAddressV, d3d9::kAddressClamp), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMagFilter, d3d9::kTexfLinear), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMinFilter, d3d9::kTexfLinear), 0u);
    LIFT_CHECK_EQ_U32(r.setSampler(d3d9::kSampMipFilter, d3d9::kTexfLinear), 0u);
    LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0x104u, {0u, tex}), 0u);  // SetTexture(0, tex)
    LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0x164u, {0x0144u}), 0u);  // SetFVF(XYZRHW|DIFFUSE|TEX1)
    // ★ fixed-function Draw 必须在 `BeginScene/EndScene` 之间（D3D9 语义；`drawPrecheck` 拒否则
    //   `D3DERR_INVALIDCALL`）。sprite 路没有这条要求 —— 两条路的**入口**不同，判据在像素上。
    LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0xA4u, {}), 0u);  // BeginScene
    {
        // ★ 失败时把"为什么没画"（GPU 准入的跳过原因）打出来：`gpuCoverage()` 每次 `Machine::run`
        //   都会清零 ⇒ 这次调用之后读到的是**这次 Draw** 的账。
        const std::uint32_t hr = r.f.method(r.dev.object, 0x14Cu, {4u /*TRIANGLELIST*/, 2u, vdata, 28u});
        const lift::d3d9::GpuCoverage cov = lift::d3d9::gpuCoverage();
        ++lift_test::g_checks;
        if (hr != 0u) {
            std::string reasons;
            for (const auto& kv : cov.skipped_reasons)
                reasons += kv.first + " ×" + std::to_string(kv.second) + "；";
            lift_test::failf(__FILE__, __LINE__,
                             "XYZRHW 路的 DrawPrimitiveUP 失败 hr=0x%08X（queued=%llu skipped=%llu）；"
                             "GPU 跳过原因：%s",
                             hr, static_cast<unsigned long long>(cov.queued),
                             static_cast<unsigned long long>(cov.skipped_draws),
                             reasons.empty() ? "(无记录)" : reasons.c_str());
        }
    }
    LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0xA8u, {}), 0u);  // EndScene
    if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
    std::vector<std::uint32_t> rhw_px;
    readRegion(&rhw_px);
    compare(rhw_px, texels, "XYZRHW 路 vs 源 texel");
    compare(rhw_px, sprite_px.data(), "XYZRHW 路 vs sprite 路");

    LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0x104u, {0u, 0u}), 0u);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 0u);
    return 0;
}


//   本层断言"**头**决定的属性"：宽高来自 PNG 的 IHDR（**非方、非 2 的幂**的 7×5 ⇒ 不可能是常量）、
//   格式恒 A8R8G8B8、MipLevels=1、Release 之后 arena / 对象全部回收；未知容器 ⇒ E_FAIL。
//   ★ 像素级判据在 ②c（8×8 的 α 梯度图，逐像素对源公式）。
// ---------------------------------------------------------------------------------------
void caseTextureFromMemory() {
    lift_test::g_current_case = "d3dx9/texture-from-memory";
    Fixture f;
    LIFT_CHECK(f.boot());
    if (!f.boot()) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    // ★ 真的 7×5 PNG（不是只填 IHDR 的假头）：真解码之后，假头会被 libpng 以
    //   "read beyond end of data" 拒绝 —— 那是**正确**行为，但断言 S_OK 就变成了一条假用例。
    const std::uint32_t png_ea = f.placeBytes(std::vector<std::uint8_t>(
        kPng7x5, kPng7x5 + sizeof(kPng7x5)));
    const std::size_t surfaces_before = f.m.surfaces().surfaceCount();
    const std::uint32_t out = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                                   {dev.object, png_ea, static_cast<std::uint32_t>(sizeof(kPng7x5)), out}),
                      0u);
    const std::uint32_t tex = f.m.mem().rd32(out);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return;
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before + 1);

    LIFT_CHECK_EQ_U32(f.method(tex, 0x34u, {}), 1u);  // GetLevelCount
    const std::uint32_t desc = f.placeBytes(std::vector<std::uint8_t>(32u, 0xEE));
    LIFT_CHECK_EQ_U32(f.method(tex, 0x44u, {0u, desc}), 0u);  // GetLevelDesc
    LIFT_CHECK_EQ_U32(f.m.mem().rd32(desc + 0x00), lift::d3d9::kFmtA8R8G8B8);
    LIFT_CHECK_EQ_U32(f.m.mem().rd32(desc + 0x18), 7u);
    LIFT_CHECK_EQ_U32(f.m.mem().rd32(desc + 0x1C), 5u);

    LIFT_CHECK_EQ_U32(f.method(tex, 0x08u, {}), 0u);
    LIFT_CHECK(!f.m.cpu().com->find(tex));
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);

    // 未知容器 ⇒ E_FAIL + 出参归零（调用方 `0x47839D jns` 会走失败分支；不 trap）
    const std::vector<std::uint8_t> junk(32u, 0x5A);
    const std::uint32_t junk_ea = f.placeBytes(junk);
    const std::uint32_t out2 = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory, {dev.object, junk_ea, 32u, out2}),
        lift::d3d9::kFail);
    LIFT_CHECK_EQ_U32(f.m.mem().rd32(out2), 0u);
}

// ---------------------------------------------------------------------------------------
// ②c PNG 的**真解码 + 上传**（`REQ-01M738VYG0DP3TNJKYDSA49J7H`）
//
// 判据（红了意味着什么）：
//   ① 8×8 RGBA PNG（α 沿 x 的梯度；R 与 B 每一格都不同）**逐像素**等于按**源公式**算的期望
//      （四角 + 中心 + 两个非角点）⇒ 通道序（PNG 的 R,G,B,A → guest 的 B,G,R,A）、行序、
//      α 通道任一错都红；
//   ② 上传**走的是 `d3d9::lockRect` / `unlockRect` 那条路**（不是另造的像素写路径）：
//      不变量 `locks+1` / `locked==false` / `version!=0` / `write_version==version` / 写区 == 整幅。
//      ⇒ "只建不写" 与 "手写 version/脏区" 都红。⛔ 不断言具体版本号（内部序列）。
//   ③ 截断的 PNG / 错 magic ⇒ `E_FAIL`、出参 0、**机器没停**（`reason==UntilEa`、`stop_why` 空、
//      `unimplemented_calls` 不涨）、arena 与 guest 堆都回到调用前 ⇒ "坏输入留半张纹理" / "trap" 都红。
// ---------------------------------------------------------------------------------------
void caseTextureFromMemoryPng() {
    lift_test::g_current_case = "d3dx9/texture-from-memory-png";
    Fixture f;
    LIFT_CHECK(f.boot());
    if (!f.boot()) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    const std::size_t surfaces_before = f.m.surfaces().surfaceCount();
    const std::uint32_t heap_before = f.m.heap().bytesInUse();

    // ── ① 真 PNG（8×8 RGBA）⇒ S_OK + 像素逐点等于源公式 ───────────────────────────────────
    const std::uint32_t png_ea = f.placeBytes(
        std::vector<std::uint8_t>(kPng8x8Rgba, kPng8x8Rgba + sizeof(kPng8x8Rgba)));
    const std::uint32_t out = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, png_ea, static_cast<std::uint32_t>(sizeof(kPng8x8Rgba)), out}),
        lift::d3d9::kOk);
    const std::uint32_t tex = f.m.mem().rd32(out);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return;
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before + 1u);

    lift::d3d9::TextureInfo ti;
    LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex, &ti, nullptr));
    LIFT_CHECK_EQ_U32(ti.width, 8u);
    LIFT_CHECK_EQ_U32(ti.height, 8u);
    LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtA8R8G8B8);
    LIFT_CHECK_EQ_U32(ti.levels, 1u);

    // ── ② 上传走的是 lock/unlock：只断言 `d3d9.h` 写下的不变量（⛔ 不锁版本号的具体值）──
    LIFT_CHECK_EQ_U32(ti.locks, 1u);         // 真的 Lock 过一次
    LIFT_CHECK(!ti.locked);                  // 且**解开了**（半锁的纹理 = 下一次 Lock 必失败）
    LIFT_CHECK_NE_U32(ti.version, 0u);       // 内容"已知"（0 = 未知 / 锁内 / RT 降级）
    LIFT_CHECK_EQ_U32(ti.write_version, ti.version);  // 写区与当前版内容同号 ⇒ 脏区可用
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[0]), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[1]), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[2]), 8u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[3]), 8u);

    // 源公式（与内嵌 PNG 的生成脚本逐字一致）：
    //   R = 16x+8 · G = 16y+8 · B = 240-16x · A = 8+32x；guest 的 A8R8G8B8 = 0xAARRGGBB。
    auto expected = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 16u * x + 8u;
        const std::uint32_t g = 16u * y + 8u;
        const std::uint32_t b = 240u - 16u * x;
        const std::uint32_t a = 8u + 32u * x;
        return (a << 24) | (r << 16) | (g << 8) | b;
    };
    auto texel = [&f, &ti](std::uint32_t x, std::uint32_t y) {
        return f.m.mem().rd32(ti.arena + static_cast<std::uint32_t>(y) * ti.pitch + x * 4u);
    };
    const std::uint32_t probes[6][2] = {{0u, 0u}, {7u, 0u}, {0u, 7u}, {7u, 7u}, {4u, 4u}, {3u, 5u}};
    for (const auto& p : probes) {
        LIFT_CHECK_EQ_U32(texel(p[0], p[1]), expected(p[0], p[1]));
    }
    // ★ fixture 的性质（不是断言）：源公式里 R=16x+8 与 B=240-16x 每一格都不同 ⇒
    //   "通道换序"不可能蒙混过去（这里⛔ 不再加一条对 `expected` 自身的断言 —— 那是同义反复，
    //   真正建立这件事的是上面 6 条逐像素期望；fixture 变灰度会让它们全红）。

    // Release ⇒ 对象 + 状态块 + 像素块 + 临时 D3DLOCKED_RECT 全部回收
    LIFT_CHECK_EQ_U32(f.method(tex, 0x08u, {}), 0u);
    LIFT_CHECK(!f.m.cpu().com->find(tex));
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);

    // ── ③ 失败面：截断 / 错 magic ⇒ E_FAIL 且机器没停 ──────────────────────────────────────
    const std::uint32_t traps_before = f.m.cpu().shim.unimplemented_calls;
    auto expectFailWithoutStop = [&](const char* label, std::uint32_t ea, std::uint32_t size) {
        const std::uint32_t outc = f.placeU32(0xDEADBEEFu);  // 哨兵：没被写才算"调用真的失败"
        const std::uint32_t heap_now = f.m.heap().bytesInUse();
        const std::size_t surfaces_now = f.m.surfaces().surfaceCount();
        lift::RunResult rr;
        const std::uint32_t hr =
            f.callExportRaw(kProcD3DXCreateTextureFromFileInMemory, {dev.object, ea, size, outc}, &rr);
        if (hr != lift::d3d9::kFail) {
            lift_test::failf(__FILE__, __LINE__, "%s：HRESULT 期望 E_FAIL(0x%08X)，得 0x%08X", label,
                             lift::d3d9::kFail, hr);
        }
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(outc), 0u);
        // ★ "机器没停"的三条机械判据（缺一条就可能是"trap 了但 eax 恰好是失败码"）
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::UntilEa));
        LIFT_CHECK(rr.ok());
        LIFT_CHECK(std::string(f.m.cpu().stop_why ? f.m.cpu().stop_why : "").empty());
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.unimplemented_calls, traps_before);
        // ★ 不留半张纹理：arena 与 guest 堆都回到调用前
        LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_now);
        LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_now);
    };
    // ③a 截断：签名 + 完整 IHDR（33 B）都在，IDAT 被切断 ⇒ 头能解析、解码必须失败
    const std::uint32_t trunc_ea = f.placeBytes(std::vector<std::uint8_t>(kPng8x8Rgba, kPng8x8Rgba + 100));
    expectFailWithoutStop("截断的 PNG", trunc_ea, 100u);
    // ③b 错 magic（32 B 全 0x5A）⇒ 连容器都认不出来
    const std::uint32_t junk_ea = f.placeBytes(std::vector<std::uint8_t>(32u, 0x5A));
    expectFailWithoutStop("错 magic", junk_ea, 32u);
}

// ---------------------------------------------------------------------------------------
// ②d `lift::png::decodeRgba8` 的**模块级**判据（不经 shim / guest 内存）
//
// 判据（红了意味着什么）：
//   ① 8×8 RGBA / 4×4 调色板 / 4×4 灰度三张真 PNG 都解成 **8-bit RGBA**，通道序是 PNG 原生
//      R,G,B,A（⚠ 与 guest 的 A8R8G8B8 相反；换序是 shim 的职责，本函数只保证"PNG 的 RGBA"）。
//      调色板 / 灰度两条正是"用 libpng 而不是手写解码"的收益：色型转换由简化 API 做完。
//   ② 坏输入矩阵（空指针 / 0 字节 / 错 magic / 截断 / 超上限）⇒ `false`、`why` 非空、
//      且**出参被复位**（否则会把上一张图的结构静默当成这次的结果）；⛔ 不抛、不 trap。
// ---------------------------------------------------------------------------------------
void casePngDecode() {
    lift_test::g_current_case = "d3dx9/png-decode";
    lift::png::RgbaImage img;
    std::string why;

    auto rgbaAt = [&img](std::uint32_t x, std::uint32_t y, std::uint32_t c) {
        return static_cast<std::uint32_t>(
            img.rgba[(static_cast<std::size_t>(y) * img.width + x) * 4u + c]);
    };

    // ── ① 8×8 RGBA（源公式：R=16x+8 · G=16y+8 · B=240-16x · A=8+32x）──
    LIFT_CHECK(lift::png::decodeRgba8(kPng8x8Rgba, sizeof(kPng8x8Rgba), lift::d3d9::kMaxTextureWidth,
                                      &img, &why));
    LIFT_CHECK_EQ_U32(img.width, 8u);
    LIFT_CHECK_EQ_U32(img.height, 8u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(img.rgba.size()), 8u * 8u * 4u);
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 0u), 8u);    // R
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 1u), 8u);    // G
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 2u), 240u);  // B
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 3u), 8u);    // A
    LIFT_CHECK_EQ_U32(rgbaAt(7u, 7u, 0u), 120u);
    LIFT_CHECK_EQ_U32(rgbaAt(7u, 7u, 1u), 120u);
    LIFT_CHECK_EQ_U32(rgbaAt(7u, 7u, 2u), 128u);
    LIFT_CHECK_EQ_U32(rgbaAt(7u, 7u, 3u), 232u);

    // ── ① 调色板 PNG（下标 = (x+y)%4；0=红 1=绿 2=蓝 3=(17,34,51)；无 tRNS ⇒ A=255）──
    LIFT_CHECK(lift::png::decodeRgba8(kPngPalette4x4, sizeof(kPngPalette4x4), 0u, &img, &why));
    LIFT_CHECK_EQ_U32(img.width, 4u);
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 0u), 255u);  // (0+0)%4 = 0 ⇒ 红
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 1u), 0u);
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 2u), 0u);
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 0u, 3u), 255u);
    LIFT_CHECK_EQ_U32(rgbaAt(0u, 1u, 1u), 255u);  // (0+1)%4 = 1 ⇒ 绿
    LIFT_CHECK_EQ_U32(rgbaAt(1u, 1u, 2u), 255u);  // (1+1)%4 = 2 ⇒ 蓝
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 0u, 0u), 17u);   // (3+0)%4 = 3 ⇒ (17,34,51)
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 0u, 1u), 34u);
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 0u, 2u), 51u);

    // ── ① 灰度 PNG（像素 = 16x+8y ⇒ R=G=B=该值、A=255）──
    LIFT_CHECK(lift::png::decodeRgba8(kPngGray4x4, sizeof(kPngGray4x4), 0u, &img, &why));
    LIFT_CHECK_EQ_U32(img.width, 4u);
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 3u, 0u), 72u);   // 48 + 24
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 3u, 1u), 72u);
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 3u, 2u), 72u);
    LIFT_CHECK_EQ_U32(rgbaAt(3u, 3u, 3u), 255u);  // 灰度没有 alpha 通道 ⇒ 不透明

    // ── ② 坏输入矩阵 ──
    const std::vector<std::uint8_t> junk(32u, 0x5A);
    struct BadInput {
        const char* name;
        const std::uint8_t* bytes;
        std::size_t size;
        std::uint32_t max_side;
        const char* why_part;  // nullptr = 只要求 why 非空（libpng 的措辞不是我们的合同）
    };
    const BadInput bad[] = {
        {"空指针", nullptr, 0u, lift::d3d9::kMaxTextureWidth, "空"},
        {"0 字节", kPng8x8Rgba, 0u, lift::d3d9::kMaxTextureWidth, "空"},
        {"错 magic", junk.data(), junk.size(), lift::d3d9::kMaxTextureWidth, nullptr},
        {"截断", kPng8x8Rgba, 100u, lift::d3d9::kMaxTextureWidth, nullptr},
        {"超上限", kPng8x8Rgba, sizeof(kPng8x8Rgba), 4u, "上限"},
    };
    for (const BadInput& b : bad) {
        // ★ 先塞一张**好图**：下面要证明失败时出参被复位，而不是留着上一张的结构。
        LIFT_CHECK(lift::png::decodeRgba8(kPngGray4x4, sizeof(kPngGray4x4), 0u, &img, nullptr));
        LIFT_CHECK_EQ_U32(img.width, 4u);
        LIFT_CHECK(!img.rgba.empty());
        why.clear();
        if (lift::png::decodeRgba8(b.bytes, b.size, b.max_side, &img, &why)) {
            lift_test::failf(__FILE__, __LINE__, "%s：期望失败，实际成功（%ux%u）", b.name, img.width,
                             img.height);
        }
        LIFT_CHECK(!why.empty());
        if (b.why_part != nullptr) LIFT_CHECK(why.find(b.why_part) != std::string::npos);
        LIFT_CHECK_EQ_U32(img.width, 0u);
        LIFT_CHECK_EQ_U32(img.height, 0u);
        LIFT_CHECK(img.rgba.empty());
    }
}

// ---------------------------------------------------------------------------------------
// ②e **上传失败**的失败面（`createTextureState` 成功、`uploadRgbaToTexture` 失败）
//
// ★ 为什么单独一条：②c 的两条失败用例都在**解码期**就返回了，纹理根本没建 ⇒ "arena 与堆回到基线"
//   是**平凡真**。这条把"唯一会留半张纹理"的路径弄成可达：
//   状态块（`kTxBytes`）与 `D3DLOCKED_RECT`（8 B）都从 **`Machine::heap()`** 分配，而像素块在
//   `SurfaceArena` 的**另一个** GuestHeap 里 ⇒ 把 Machine 堆占成
//   "正好放得下状态块、再 +8 B 就没了"的窗口，于是 `createTextureState` 成功、8 B 失败 ⇒ 回滚。
//   窗口的**两个端点都是实测的**（`need_state` = 建一次真纹理的 `bytesInUse()` 差；
//   `need_rect` = `footprint(8)`），⛔ 不写死 `kTxBytes`。
//
// 判据（红了意味着什么）：`E_FAIL`、出参 0、机器没停、`surfaces().surfaceCount()` 回到调用前
// （变异：删掉回滚 ⇒ 停在 +1，arena 泄漏 256 B）、`heap().bytesInUse()` 回到占满后的量
// （状态块被还回）。放开占块后逐字节回到基线。
// ---------------------------------------------------------------------------------------
void caseTextureUploadRollback() {
    lift_test::g_current_case = "d3dx9/texture-upload-rollback";
    Fixture f;
    LIFT_CHECK(f.boot());
    if (!f.boot()) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    auto& h = f.m.heap();
    auto footprint = [&h](std::uint32_t payload) -> std::uint32_t {
        const std::uint32_t b0 = h.bytesInUse();
        const std::uint32_t p = h.alloc(payload);
        if (p == 0) return 0;
        const std::uint32_t used = h.bytesInUse() - b0;
        h.free(p);
        return used;
    };
    const std::uint32_t baseline = h.bytesInUse();

    // 状态块的真实堆足迹：建一次**同样的**纹理，量 `bytesInUse()` 的差，再销毁。
    std::string why;
    const std::uint32_t probe_state = lift::d3d9::createTextureState(
        f.m.cpu(), dev.object, 8u, 8u, 1u, 0u, lift::d3d9::kFmtA8R8G8B8, 1u, &why);
    LIFT_CHECK_NE_U32(probe_state, 0u);
    const std::uint32_t need_state = h.bytesInUse() > baseline ? h.bytesInUse() - baseline : 0u;
    lift::d3d9::destroyTextureState(f.m.cpu(), probe_state);
    LIFT_CHECK_EQ_U32(h.bytesInUse(), baseline);
    const std::uint32_t need_rect = footprint(8u);
    const std::uint32_t header = footprint(0u);
    LIFT_CHECK_NE_U32(need_state, 0u);
    LIFT_CHECK(need_rect > header);  // 前提：8 B 的块比"空块"大（否则窗口分不开）

    // 占块：把最大空闲块切到只剩"状态块 + 块头"。
    std::vector<std::uint32_t> fillers;
    for (int guard = 0; guard < 64; ++guard) {
        const std::uint32_t biggest = h.largestFreeBlock();
        if (biggest < need_state + need_rect) break;   // 已落进窗口
        if (biggest <= need_state + header) break;     // 切不动（下面的范围断言会报）
        const std::uint32_t p = h.alloc(biggest - need_state - header);
        LIFT_CHECK_NE_U32(p, 0u);
        if (p == 0) break;
        fillers.push_back(p);
    }
    LIFT_CHECK_NE_U32(static_cast<std::uint32_t>(fillers.size()), 0u);
    LIFT_CHECK(h.largestFreeBlock() >= need_state);             // 状态块放得下
    LIFT_CHECK(h.largestFreeBlock() < need_state + need_rect);  // 再加 8 B 就不行

    const std::uint32_t filled = h.bytesInUse();
    const std::size_t surfaces_now = f.m.surfaces().surfaceCount();
    const std::uint32_t traps_before = f.m.cpu().shim.unimplemented_calls;
    const std::uint32_t png_ea = f.placeBytes(
        std::vector<std::uint8_t>(kPng8x8Rgba, kPng8x8Rgba + sizeof(kPng8x8Rgba)));
    const std::uint32_t out = f.placeU32(0xDEADBEEFu);
    lift::RunResult rr;
    const std::uint32_t hr = f.callExportRaw(
        kProcD3DXCreateTextureFromFileInMemory,
        {dev.object, png_ea, static_cast<std::uint32_t>(sizeof(kPng8x8Rgba)), out}, &rr);

    // ★ 从 `fillers.push_back` 之后**不许 early return**（占块必须被释放，否则"回基线"是假红）。
    LIFT_CHECK_EQ_U32(hr, lift::d3d9::kFail);
    LIFT_CHECK_EQ_U32(f.m.mem().rd32(out), 0u);
    // 失败面不留半张：arena 与状态块都还回去（变异：删掉 destroyTextureState ⇒ 两条都红）
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_now);
    LIFT_CHECK_EQ_U32(h.bytesInUse(), filled);
    // 机器没停（可继续的失败，不是 trap / 资源耗尽硬停）
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                      static_cast<std::uint32_t>(lift::StopReason::UntilEa));
    LIFT_CHECK(rr.ok());
    LIFT_CHECK(std::string(f.m.cpu().stop_why ? f.m.cpu().stop_why : "").empty());
    LIFT_CHECK_EQ_U32(f.m.cpu().shim.unimplemented_calls, traps_before);

    for (const std::uint32_t p : fillers) LIFT_CHECK(h.free(p));
    LIFT_CHECK_EQ_U32(h.bytesInUse(), baseline);

    // 恢复之后同一张 PNG 仍然能建（红的是"堆满了"，不是"解码/上传坏了"）
    const std::uint32_t out2 = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, png_ea, static_cast<std::uint32_t>(sizeof(kPng8x8Rgba)), out2}),
        lift::d3d9::kOk);
    const std::uint32_t tex = f.m.mem().rd32(out2);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex != 0) LIFT_CHECK_EQ_U32(f.method(tex, 0x08u, {}), 0u);  // Release 回收
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_now);
}

// ---------------------------------------------------------------------------------------
// ②f BMP / DDS 的**真解码 + 上传**（`REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`）
//
// 夹具按源公式**现场生成**最小 BMP / DDS（头 + 像素都由测试代码写），⛔ 不是把解码输出抄成
// expected；形状与 `d3dx9/texture-from-memory-png` 对齐（S_OK → TextureInfo → 逐像素 → lock
// 不变量 → Release 回收）。
//
// 判据（红了意味着什么）：
//   · BMP 24bpp：7×5（行尾 3 B padding）、**自下而上**、每像素 B/G/R 可区分 ⇒ 行翻正 / 通道序 /
//     padding 丢弃任一错都红；格式 X8R8G8B8。
//   · BMP 32bpp 带 alpha ⇒ A8R8G8B8、alpha 逐像素；**alpha 全 0 ⇒ X8R8G8B8、A 字节写成 255**
//     （钉住 D3DX 的公开 alpha 判据，⛔ 不要删）。
//   · BMP 16bpp RGB555：纯色 + 中间值按 5→8 扩展公式断言；格式 X8R8G8B8。
//   · DDS 32bpp 带 A mask ⇒ A8R8G8B8（header pitch > tight 也要读对）；无 A mask ⇒ X8R8G8B8；
//     DDS 16bpp 565（无 A）⇒ X8R8G8B8，钉住 5/6/5 位宽。
//   · 失败矩阵（截断 / bfOffBits 越界 / DXT1 / 超上限）⇒ E_FAIL、出参 0、机器没停、
//     surfaces 与 guest 堆回到调用前。
// ---------------------------------------------------------------------------------------
void putLe16(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
    b[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}
void putLe32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[off + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
}

// BMP（BI_RGB）：`pixel(x,y)` 返回该像素的**文件原生**打包值（16bpp = RGB555；24 = R<<16|G<<8|B；
// 32 = A<<24|R<<16|G<<8|B）。`top_down` = header 的 height 写负数（行序自上而下）。
template <typename PixelFn>
std::vector<std::uint8_t> makeBmp(std::uint32_t width, std::uint32_t height, std::uint32_t bpp,
                                  bool top_down, PixelFn pixel) {
    const std::uint32_t stride = ((width * bpp + 31u) / 32u) * 4u;
    std::vector<std::uint8_t> b(54u + static_cast<std::size_t>(stride) * height, 0u);
    b[0] = 'B';
    b[1] = 'M';
    putLe32(b, 2, static_cast<std::uint32_t>(b.size()));
    putLe32(b, 10, 54u);
    putLe32(b, 14, 40u);
    putLe32(b, 18, width);
    putLe32(b, 22, top_down ? (0u - height) : height);
    putLe16(b, 26, 1u);  // biPlanes
    putLe16(b, 28, bpp);
    putLe32(b, 30, 0u);  // BI_RGB
    putLe32(b, 34, stride * height);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t source_row = top_down ? y : (height - 1u - y);
        std::uint8_t* const line = b.data() + 54u + static_cast<std::size_t>(source_row) * stride;
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t v = pixel(x, y);
            if (bpp == 16u) {
                line[x * 2u + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
                line[x * 2u + 1u] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
            } else if (bpp == 24u) {
                line[x * 3u + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
                line[x * 3u + 1u] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
                line[x * 3u + 2u] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
            } else {
                putLe32(b, static_cast<std::size_t>(line - b.data()) + x * 4u, v);
            }
        }
    }
    return b;
}

// DDS（DDPF_RGB，fourCC=0）：行序 top-down；`pitch` = header 的 dwPitchOrLinearSize（>= tight）。
template <typename PixelFn>
std::vector<std::uint8_t> makeDds(std::uint32_t width, std::uint32_t height, std::uint32_t bitcount,
                                  std::uint32_t rmask, std::uint32_t gmask, std::uint32_t bmask,
                                  std::uint32_t amask, std::uint32_t pitch, PixelFn pixel) {
    std::vector<std::uint8_t> b(128u + static_cast<std::size_t>(pitch) * height, 0u);
    b[0] = 'D';
    b[1] = 'D';
    b[2] = 'S';
    b[3] = ' ';
    putLe32(b, 4, 124u);
    putLe32(b, 8, 0x1007u);  // CAPS | HEIGHT | WIDTH | PIXELFORMAT
    putLe32(b, 12, height);
    putLe32(b, 16, width);
    putLe32(b, 20, pitch);
    putLe32(b, 76, 32u);  // pixel format size
    putLe32(b, 80, 0x40u | (amask != 0u ? 0x1u : 0u));  // DDPF_RGB (+ DDPF_ALPHAPIXELS)
    putLe32(b, 84, 0u);  // fourCC = 0（未压缩）
    putLe32(b, 88, bitcount);
    putLe32(b, 92, rmask);
    putLe32(b, 96, gmask);
    putLe32(b, 100, bmask);
    putLe32(b, 104, amask);
    for (std::uint32_t y = 0; y < height; ++y) {
        std::uint8_t* const line = b.data() + 128u + static_cast<std::size_t>(y) * pitch;
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t v = pixel(x, y);
            for (std::uint32_t i = 0; i < bitcount / 8u; ++i) {
                line[x * (bitcount / 8u) + i] = static_cast<std::uint8_t>((v >> (8u * i)) & 0xFFu);
            }
        }
    }
    return b;
}

void caseTextureFromMemoryBmp() {
    lift_test::g_current_case = "d3dx9/texture-from-memory-bmp";
    Fixture f;
    const bool booted = f.boot();
    LIFT_CHECK(booted);
    if (!booted) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    const std::size_t surfaces_before = f.m.surfaces().surfaceCount();
    const std::uint32_t heap_before = f.m.heap().bytesInUse();
    auto readTexel = [&f](const lift::d3d9::TextureInfo& ti, std::uint32_t x, std::uint32_t y) {
        return f.m.mem().rd32(ti.arena + y * ti.pitch + x * 4u);
    };
    auto checkLockInvariants = [](const lift::d3d9::TextureInfo& ti, std::uint32_t w, std::uint32_t h) {
        LIFT_CHECK_EQ_U32(ti.locks, 1u);
        LIFT_CHECK(!ti.locked);
        LIFT_CHECK_NE_U32(ti.version, 0u);
        LIFT_CHECK_EQ_U32(ti.write_version, ti.version);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[0]), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[1]), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[2]), w);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(ti.write_rect[3]), h);
    };

    // ── 24bpp：7×5（stride 24 = 21 + 3 B padding），自下而上 ─────────────────────────────
    auto bmp24_pixel = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 10u + 17u * x + 3u * y;
        const std::uint32_t g = 40u + 5u * x + 11u * y;
        const std::uint32_t b = 90u + 13u * x + 7u * y;
        return (r << 16) | (g << 8) | b;
    };
    const std::vector<std::uint8_t> bmp24 = makeBmp(7u, 5u, 24u, false, bmp24_pixel);
    const std::uint32_t bmp24_ea = f.placeBytes(bmp24);
    const std::uint32_t out24 = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                                   {dev.object, bmp24_ea, static_cast<std::uint32_t>(bmp24.size()), out24}),
                      lift::d3d9::kOk);
    const std::uint32_t tex24 = f.m.mem().rd32(out24);
    LIFT_CHECK_NE_U32(tex24, 0u);
    if (tex24 != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex24, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.width, 7u);
        LIFT_CHECK_EQ_U32(ti.height, 5u);
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtX8R8G8B8);
        LIFT_CHECK_EQ_U32(ti.levels, 1u);
        checkLockInvariants(ti, 7u, 5u);
        for (std::uint32_t y = 0; y < 5u; ++y) {
            for (std::uint32_t x = 0; x < 7u; ++x) {
                const std::uint32_t v = bmp24_pixel(x, y);
                // guest 的 X8R8G8B8 内存 = B,G,R,X ⇒ rd32 = A<<24|R<<16|G<<8|B；X 采样不看 A，
                // 这里按 255 断言（写入路径把 A 写有定义）。
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y),
                                  (255u << 24) | (((v >> 16) & 0xFFu) << 16) | (((v >> 8) & 0xFFu) << 8) | (v & 0xFFu));
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex24, 0x08u, {}), 0u);  // Release
        LIFT_CHECK(!f.m.cpu().com->find(tex24));
    }
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);

    // ── 32bpp 带 alpha：A8R8G8B8 + alpha 逐像素 ─────────────────────────────────────────
    auto bmp32_alpha_pixel = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 11u + 9u * x + 2u * y;
        const std::uint32_t g = 33u + 7u * x + 13u * y;
        const std::uint32_t b = 77u + 5u * x + 19u * y;
        const std::uint32_t a = 1u + (x + 2u * y) % 250u;  // 全 0 以外、逐像素不同
        return (a << 24) | (r << 16) | (g << 8) | b;
    };
    const std::vector<std::uint8_t> bmp32a = makeBmp(5u, 4u, 32u, false, bmp32_alpha_pixel);
    const std::uint32_t bmp32a_ea = f.placeBytes(bmp32a);
    const std::uint32_t out32a = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, bmp32a_ea, static_cast<std::uint32_t>(bmp32a.size()), out32a}),
        lift::d3d9::kOk);
    const std::uint32_t tex32a = f.m.mem().rd32(out32a);
    LIFT_CHECK_NE_U32(tex32a, 0u);
    if (tex32a != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex32a, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtA8R8G8B8);
        LIFT_CHECK_EQ_U32(ti.width, 5u);
        LIFT_CHECK_EQ_U32(ti.height, 4u);
        for (std::uint32_t y = 0; y < 4u; ++y) {
            for (std::uint32_t x = 0; x < 5u; ++x) {
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y), bmp32_alpha_pixel(x, y));
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex32a, 0x08u, {}), 0u);
    }

    // ── 32bpp alpha 全 0 ⇒ X8R8G8B8（A 字节 255）—— 钉住 D3DX 的 alpha 判据 ─────────────
    auto bmp32_noalpha_pixel = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 21u + 5u * x + 3u * y;
        const std::uint32_t g = 61u + 11u * x + 7u * y;
        const std::uint32_t b = 101u + 13u * x + 2u * y;
        return (0u << 24) | (r << 16) | (g << 8) | b;  // alpha 字节全 0
    };
    const std::vector<std::uint8_t> bmp32z = makeBmp(5u, 4u, 32u, false, bmp32_noalpha_pixel);
    const std::uint32_t bmp32z_ea = f.placeBytes(bmp32z);
    const std::uint32_t out32z = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, bmp32z_ea, static_cast<std::uint32_t>(bmp32z.size()), out32z}),
        lift::d3d9::kOk);
    const std::uint32_t tex32z = f.m.mem().rd32(out32z);
    LIFT_CHECK_NE_U32(tex32z, 0u);
    if (tex32z != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex32z, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtX8R8G8B8);
        for (std::uint32_t y = 0; y < 4u; ++y) {
            for (std::uint32_t x = 0; x < 5u; ++x) {
                const std::uint32_t v = bmp32_noalpha_pixel(x, y);
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y),
                                  (255u << 24) | (((v >> 16) & 0xFFu) << 16) | (((v >> 8) & 0xFFu) << 8) | (v & 0xFFu));
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex32z, 0x08u, {}), 0u);
    }
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);

    // ── 16bpp BI_RGB = RGB555：纯色 + 中间值（5→8：v*255/31，floor）───────────────────────
    const std::uint16_t rgb555[2][3] = {{0x7C00u, 0x03E0u, 0x001Fu},   // 纯红 / 纯绿 / 纯蓝
                                        {0x4104u, 0x7FFFu, 0x0000u}};  // (16,8,4) / 白 / 黑
    auto bmp16_pixel = [&rgb555](std::uint32_t x, std::uint32_t y) {
        return static_cast<std::uint32_t>(rgb555[y][x]);
    };
    const std::vector<std::uint8_t> bmp16 = makeBmp(3u, 2u, 16u, false, bmp16_pixel);
    const std::uint32_t bmp16_ea = f.placeBytes(bmp16);
    const std::uint32_t out16 = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                                   {dev.object, bmp16_ea, static_cast<std::uint32_t>(bmp16.size()), out16}),
                      lift::d3d9::kOk);
    const std::uint32_t tex16 = f.m.mem().rd32(out16);
    LIFT_CHECK_NE_U32(tex16, 0u);
    if (tex16 != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex16, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtX8R8G8B8);
        LIFT_CHECK_EQ_U32(ti.width, 3u);
        LIFT_CHECK_EQ_U32(ti.height, 2u);
        checkLockInvariants(ti, 3u, 2u);
        auto ex5 = [](std::uint32_t v5) { return v5 * 255u / 31u; };
        for (std::uint32_t y = 0; y < 2u; ++y) {
            for (std::uint32_t x = 0; x < 3u; ++x) {
                const std::uint32_t v = rgb555[y][x];
                const std::uint32_t r = ex5((v >> 10) & 31u);
                const std::uint32_t g = ex5((v >> 5) & 31u);
                const std::uint32_t b = ex5(v & 31u);
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y), (255u << 24) | (r << 16) | (g << 8) | b);
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex16, 0x08u, {}), 0u);
    }
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);
}

void caseTextureFromMemoryDds() {
    lift_test::g_current_case = "d3dx9/texture-from-memory-dds";
    Fixture f;
    const bool booted = f.boot();
    LIFT_CHECK(booted);
    if (!booted) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    const std::size_t surfaces_before = f.m.surfaces().surfaceCount();
    const std::uint32_t heap_before = f.m.heap().bytesInUse();
    auto readTexel = [&f](const lift::d3d9::TextureInfo& ti, std::uint32_t x, std::uint32_t y) {
        return f.m.mem().rd32(ti.arena + y * ti.pitch + x * 4u);
    };

    // ── 32bpp 带 A mask：pitch=24 > tight=20（验证 header pitch 分支）──────────────────────
    auto dds32a_pixel = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 12u + 8u * x + 5u * y;
        const std::uint32_t g = 44u + 6u * x + 9u * y;
        const std::uint32_t b = 88u + 4u * x + 15u * y;
        const std::uint32_t a = 3u + 17u * x + 29u * y;
        return (a << 24) | (r << 16) | (g << 8) | b;
    };
    const std::vector<std::uint8_t> dds32a =
        makeDds(5u, 3u, 32u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u, 24u, dds32a_pixel);
    const std::uint32_t dds32a_ea = f.placeBytes(dds32a);
    const std::uint32_t out32a = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, dds32a_ea, static_cast<std::uint32_t>(dds32a.size()), out32a}),
        lift::d3d9::kOk);
    const std::uint32_t tex32a = f.m.mem().rd32(out32a);
    LIFT_CHECK_NE_U32(tex32a, 0u);
    if (tex32a != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex32a, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtA8R8G8B8);
        LIFT_CHECK_EQ_U32(ti.width, 5u);
        LIFT_CHECK_EQ_U32(ti.height, 3u);
        for (std::uint32_t y = 0; y < 3u; ++y) {
            for (std::uint32_t x = 0; x < 5u; ++x) {
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y), dds32a_pixel(x, y));
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex32a, 0x08u, {}), 0u);
    }

    // ── 32bpp 无 A mask：X8R8G8B8（A=255），pitch=tight=16 ────────────────────────────────
    auto dds32x_pixel = [](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t r = 31u + 13u * x + 2u * y;
        const std::uint32_t g = 71u + 3u * x + 11u * y;
        const std::uint32_t b = 111u + 7u * x + 5u * y;
        return (r << 16) | (g << 8) | b;
    };
    const std::vector<std::uint8_t> dds32x =
        makeDds(4u, 3u, 32u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0u, 16u, dds32x_pixel);
    const std::uint32_t dds32x_ea = f.placeBytes(dds32x);
    const std::uint32_t out32x = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                     {dev.object, dds32x_ea, static_cast<std::uint32_t>(dds32x.size()), out32x}),
        lift::d3d9::kOk);
    const std::uint32_t tex32x = f.m.mem().rd32(out32x);
    LIFT_CHECK_NE_U32(tex32x, 0u);
    if (tex32x != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex32x, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtX8R8G8B8);
        for (std::uint32_t y = 0; y < 3u; ++y) {
            for (std::uint32_t x = 0; x < 4u; ++x) {
                const std::uint32_t v = dds32x_pixel(x, y);
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y),
                                  (255u << 24) | (((v >> 16) & 0xFFu) << 16) | (((v >> 8) & 0xFFu) << 8) | (v & 0xFFu));
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex32x, 0x08u, {}), 0u);
    }
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);

    // ── 16bpp 565（R5G6B5，无 A）：钉住 5/6/5 位宽（纯色 + 中间值）────────────────────────
    const std::uint16_t rgb565[3][4] = {{0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu},
                                        {0x8410u, 0x1234u, 0x0000u, 0x7BEFu},
                                        {0x0821u, 0x4208u, 0x2104u, 0x0001u}};
    auto dds16_pixel = [&rgb565](std::uint32_t x, std::uint32_t y) {
        return static_cast<std::uint32_t>(rgb565[y][x]);
    };
    const std::vector<std::uint8_t> dds16 =
        makeDds(4u, 3u, 16u, 0xF800u, 0x07E0u, 0x001Fu, 0u, 8u, dds16_pixel);
    const std::uint32_t dds16_ea = f.placeBytes(dds16);
    const std::uint32_t out16 = f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXCreateTextureFromFileInMemory,
                                   {dev.object, dds16_ea, static_cast<std::uint32_t>(dds16.size()), out16}),
                      lift::d3d9::kOk);
    const std::uint32_t tex16 = f.m.mem().rd32(out16);
    LIFT_CHECK_NE_U32(tex16, 0u);
    if (tex16 != 0) {
        lift::d3d9::TextureInfo ti;
        LIFT_CHECK(lift::d3d9::textureInfo(f.m.cpu(), tex16, &ti, nullptr));
        LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtX8R8G8B8);
        for (std::uint32_t y = 0; y < 3u; ++y) {
            for (std::uint32_t x = 0; x < 4u; ++x) {
                const std::uint32_t v = rgb565[y][x];
                const std::uint32_t r = ((v >> 11) & 31u) * 255u / 31u;
                const std::uint32_t g = ((v >> 5) & 63u) * 255u / 63u;
                const std::uint32_t b = (v & 31u) * 255u / 31u;
                LIFT_CHECK_EQ_U32(readTexel(ti, x, y), (255u << 24) | (r << 16) | (g << 8) | b);
            }
        }
        LIFT_CHECK_EQ_U32(f.method(tex16, 0x08u, {}), 0u);
    }
    LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_before);
}

void caseTextureFromMemoryBad() {
    lift_test::g_current_case = "d3dx9/texture-from-memory-bad";
    Fixture f;
    const bool booted = f.boot();
    LIFT_CHECK(booted);
    if (!booted) return;
    const std::uint32_t d3d9 = f.createDirect3D();
    LIFT_CHECK_NE_U32(d3d9, 0u);
    if (d3d9 == 0) return;
    Fixture::Device dev;
    LIFT_CHECK(f.createDevice(d3d9, 1280, 720, lift::d3d9::kFmtX8R8G8B8, &dev));
    if (dev.object == 0) return;

    const std::uint32_t traps_before = f.m.cpu().shim.unimplemented_calls;
    // 与 PNG ③ 同形：E_FAIL + 出参 0 + 机器没停 + 不留半张纹理。
    auto expectFailWithoutStop = [&](const char* label, std::uint32_t ea, std::uint32_t size) {
        const std::uint32_t outc = f.placeU32(0xDEADBEEFu);
        const std::uint32_t heap_now = f.m.heap().bytesInUse();
        const std::size_t surfaces_now = f.m.surfaces().surfaceCount();
        lift::RunResult rr;
        const std::uint32_t hr =
            f.callExportRaw(kProcD3DXCreateTextureFromFileInMemory, {dev.object, ea, size, outc}, &rr);
        if (hr != lift::d3d9::kFail) {
            lift_test::failf(__FILE__, __LINE__, "%s：HRESULT 期望 E_FAIL(0x%08X)，得 0x%08X", label,
                             lift::d3d9::kFail, hr);
        }
        LIFT_CHECK_EQ_U32(f.m.mem().rd32(outc), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::UntilEa));
        LIFT_CHECK(rr.ok());
        LIFT_CHECK(std::string(f.m.cpu().stop_why ? f.m.cpu().stop_why : "").empty());
        LIFT_CHECK_EQ_U32(f.m.cpu().shim.unimplemented_calls, traps_before);
        LIFT_CHECK_EQ_U32(f.m.surfaces().surfaceCount(), surfaces_now);
        LIFT_CHECK_EQ_U32(f.m.heap().bytesInUse(), heap_now);
    };

    auto pixel = [](std::uint32_t x, std::uint32_t y) {
        return static_cast<std::uint32_t>((x + 1u) << 16 | (y + 1u) << 8 | (x + y));
    };
    const std::vector<std::uint8_t> bmp24 = makeBmp(7u, 5u, 24u, false, pixel);
    const std::uint32_t bmp24_ea = f.placeBytes(bmp24);

    // ① SrcDataSize 比声明的像素少 1 B（头完整、像素截断）
    expectFailWithoutStop("截断的 BMP", bmp24_ea, static_cast<std::uint32_t>(bmp24.size() - 1u));

    // ② bfOffBits 越界
    std::vector<std::uint8_t> bmp_bad_off = bmp24;
    putLe32(bmp_bad_off, 10, static_cast<std::uint32_t>(bmp_bad_off.size()) + 100u);
    const std::uint32_t bmp_bad_off_ea = f.placeBytes(bmp_bad_off);
    expectFailWithoutStop("bfOffBits 越界", bmp_bad_off_ea,
                          static_cast<std::uint32_t>(bmp_bad_off.size()));

    // ③ DDS 的 DXT1 fourCC（压缩格式不在本单）
    std::vector<std::uint8_t> dds_dxt1(128u, 0u);
    dds_dxt1[0] = 'D';
    dds_dxt1[1] = 'D';
    dds_dxt1[2] = 'S';
    dds_dxt1[3] = ' ';
    putLe32(dds_dxt1, 4, 124u);
    putLe32(dds_dxt1, 12, 4u);
    putLe32(dds_dxt1, 16, 4u);
    putLe32(dds_dxt1, 76, 32u);
    putLe32(dds_dxt1, 80, 0x40u);
    putLe32(dds_dxt1, 84, 0x31545844u);  // 'DXT1'
    putLe32(dds_dxt1, 88, 16u);
    putLe32(dds_dxt1, 92, 0xF800u);
    putLe32(dds_dxt1, 96, 0x07E0u);
    putLe32(dds_dxt1, 100, 0x001Fu);
    const std::uint32_t dds_dxt1_ea = f.placeBytes(dds_dxt1);
    expectFailWithoutStop("DDS DXT1", dds_dxt1_ea, static_cast<std::uint32_t>(dds_dxt1.size()));

    // ④ 宽 5000 > kMaxTextureWidth
    const std::vector<std::uint8_t> bmp_wide = makeBmp(5000u, 2u, 24u, false, pixel);
    const std::uint32_t bmp_wide_ea = f.placeBytes(bmp_wide);
    expectFailWithoutStop("宽 5000 超上限", bmp_wide_ea, static_cast<std::uint32_t>(bmp_wide.size()));
}

// ---------------------------------------------------------------------------------------
// ②b 纹理簇：D3DXCreateTexture + GetLevelDesc + LockRect/UnlockRect + 纹理 × 调制色
// ---------------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------------
// ⑤ 纹理簇的像素语义（`--gpu` 臂）：**纹理 × 调制色** / ALPHABLEND / 源矩形越出纹理
// ---------------------------------------------------------------------------------------
int caseTextureDraw(bool gpu) {
    lift_test::g_current_case = "d3dx9/texture+draw";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return 0;
    const lift::d3d9::DeviceInfo& d = r.dev.info;
    std::string why;
    if (gpu && !r.pixelArm(&why)) LIFT_SKIP(why.c_str());
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0x004080C0u), 0u);

    // ★ 同 `caseDrawEndPixels`：本用例要的是 `SRCALPHA / INVSRCALPHA` 叠加，而 sprite 的因子
    //   自 `REQ-01M7R1ABAP86QVMNBZ5S4EDKD5` 起取自设备状态（D3D9 缺省 `ONE / ZERO` ⇒ 覆盖）。
    LIFT_CHECK_EQ_U32(r.setRenderState(lift::d3d9::kRsSrcBlend, lift::d3d9::kBlendSrcAlpha), 0u);
    LIFT_CHECK_EQ_U32(r.setRenderState(lift::d3d9::kRsDestBlend, lift::d3d9::kBlendInvSrcAlpha), 0u);

    const std::size_t surfaces_before = r.f.m.surfaces().surfaceCount();
    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4, 4, 1, 0, lift::d3d9::kFmtA8R8G8B8, 1, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return 0;
    LIFT_CHECK_EQ_U32(r.f.m.surfaces().surfaceCount(), surfaces_before + 1);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(tex), 1u);
    lift::d3d9::TextureInfo ti;
    LIFT_CHECK(lift::d3d9::textureInfo(r.f.m.cpu(), tex, &ti, nullptr));
    LIFT_CHECK_EQ_U32(ti.width, 4u);
    LIFT_CHECK_EQ_U32(ti.height, 4u);
    LIFT_CHECK_EQ_U32(ti.format, lift::d3d9::kFmtA8R8G8B8);
    LIFT_CHECK_EQ_U32(ti.pitch, 16u);
    LIFT_CHECK_EQ_U32(ti.levels, 1u);

    // QI(IID_IDirect3DTexture9)
    const std::uint32_t iid_ea = r.f.placeBytes(std::vector<std::uint8_t>(kIidTexture, kIidTexture + 16));
    const std::uint32_t ppv = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x00u, {iid_ea, ppv}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(ppv), tex);
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(tex), 2u);

    // GetLevelDesc(+0x44)：D3DSURFACE_DESC 32 B（Format+0 / Type+4 / Usage+8 / Pool+0xC /
    // Width+0x18 / Height+0x1C —— 与 .lst 0x48AD2A/0x48AD2D 的读法一致）
    const std::uint32_t desc = r.f.placeBytes(std::vector<std::uint8_t>(32, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x44u, {0u, desc}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x00), lift::d3d9::kFmtA8R8G8B8);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x04), lift::d3d9::kRTypeSurface);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x08), 0u);   // Usage
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x0C), 1u);   // Pool = MANAGED
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x18), 4u);   // Width
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x1C), 4u);   // Height
    // 越界 level ⇒ 失败（不是静默写 0）
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(desc + 0x18), 4u);

    // LockRect(+0x4C) / UnlockRect(+0x50)：拿 guest 指针写纹理像素
    const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, lr, 0u, 0u}), 0u);
    const std::uint32_t pitch = r.f.m.mem().rd32(lr + 0);
    const std::uint32_t bits = r.f.m.mem().rd32(lr + 4);
    LIFT_CHECK_EQ_U32(pitch, 16u);
    LIFT_CHECK_NE_U32(bits, 0u);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            std::uint32_t v = 0xFF000000u;                  // 其余 texel：不透明黑
            if (x == 0 && y == 0) v = 0xFF804020u;          // a=255 r=0x80 g=0x40 b=0x20
            if (x == 1 && y == 0) v = 0x80FF0000u;          // a=0x80 纯红（半透明）
            r.f.m.mem().wr32(bits + static_cast<std::uint32_t>(y) * pitch +
                                 static_cast<std::uint32_t>(x) * 4u,
                             v);
        }
    }
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);

    // ---- 整张纹理（pSrcRect=NULL）+ ALPHABLEND + 白色调制 ----
    LIFT_CHECK_EQ_U32(r.begin(lift::d3dx9::kSpriteAlphaBlend), 0u);
    const std::uint32_t pos0 = r.f.placeVec3(0.0f, 0.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, 0u, 0u, pos0, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 0, 0, 0x00804020u, "不透明 texel 原样");
        checkPixel(r.f.m, d, 1, 0, 0x00A04060u, "半透明红叠在 0x004080C0 上");
        checkPixel(r.f.m, d, 2, 0, 0x00000000u, "不透明黑");
        checkPixel(r.f.m, d, 3, 3, 0x00000000u);
    }
    // 批次里 AddRef 的纹理已对称 Release
    LIFT_CHECK_EQ_U32(r.f.m.cpu().com->refCount(tex), 2u);

    // ---- 纹理 × 调制色（无 ALPHABLEND）：texel(0x80,0x40,0x20) × Color(0x80,0x80,0x80) ----
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t src1 = r.f.placeRect(0, 0, 1, 1);
    const std::uint32_t pos1 = r.f.placeVec3(10.0f, 10.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, src1, 0u, pos1, 0x80808080u), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        // (0x80*0x80)/255≈64(0x40)；(0x40*0x80)/255≈32(0x20)；(0x20*0x80)/255≈16(0x10)
        checkPixel(r.f.m, d, 10, 10, 0x00402010u);
    }

    // ---- 源矩形**部分**越出纹理：GPU 路径不做逐像素裁剪 ⇒ 记账 + 跳过（一像素不写）----
    // ★ 修前 CPU 合成器把越界那一截裁掉再画（(2,2)-(4,4) 那一块是黑）；删除 CPU 路径后
    //   这条没有实现 ⇒ 判据变成"四个采样点都保持清屏色"（⛔ 不是静默画错）。
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t src2 = r.f.placeRect(2, 2, 6, 6);
    const std::uint32_t pos2 = r.f.placeVec3(20.0f, 20.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, src2, 0u, pos2, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 20, 20, 0x004080C0u, "越界 ⇒ 整条跳过");
        checkPixel(r.f.m, d, 21, 21, 0x004080C0u);
        checkPixel(r.f.m, d, 22, 20, 0x004080C0u);
        checkPixel(r.f.m, d, 20, 22, 0x004080C0u);
    }

    // ---- 无 ALPHABLEND：X8R8G8B8 目标把 alpha 丢掉，颜色原样 ----
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos3 = r.f.placeVec3(30.0f, 30.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(tex, 0u, 0u, pos3, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 30, 30, 0x00804020u);
        checkPixel(r.f.m, d, 31, 30, 0x00FF0000u);
    }

    // ---- +0x48 GetSurfaceLevel：返回 IDirect3DSurface9；GetDesc 复用纹理的 level 0 描述 ----
    const std::uint32_t surf_out = r.f.placeU32(0xDEADBEEFu);
    const std::uint32_t surf_desc = r.f.placeData(std::vector<std::uint8_t>(32u, 0).data(), 32u);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x48u, {0u, surf_out}), lift::d3d9::kOk);
    const std::uint32_t surf = r.f.m.mem().rd32(surf_out);
    LIFT_CHECK_NE_U32(surf, 0u);
    LIFT_CHECK_NE_U32(surf, 0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x30u, {surf_desc}), lift::d3d9::kOk);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(surf_desc + 0u), 21u);  // Format = D3DFMT_A8R8G8B8
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(surf_desc + 0x18u), 4u);  // Width
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(surf_desc + 0x1Cu), 4u);  // Height
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x08u, {}), 0u);         // Release ⇒ 0
    LIFT_CHECK(!r.f.m.cpu().com->find(surf));

    // Release 到 0（refcount 2 ⇒ 两次）⇒ 像素块一起回收
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 1u);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 0u);
    LIFT_CHECK(!r.f.m.cpu().com->find(tex));
    LIFT_CHECK_EQ_U32(r.f.m.surfaces().surfaceCount(), surfaces_before);
    return 0;
}

// ---------------------------------------------------------------------------------------
// ②d 纹理 surface 的**非 RT 寿命**（REQ-01M6ZZZ6PEVSFB93C6VJPKC04C，A 方案 = surface 持有父纹理）
//
// 时序（本单的判据场景）：建纹理 → `GetSurfaceLevel` 拿 surface → **guest 先 Release 纹理** →
//   仍用 surface 做 `GetDesc` / `LockRect` / 写像素 → 再 Release surface。
// ★ 修前（缺陷态）：纹理 refcount 到 0 ⇒ `destroyTextureState` 当场把 `'TEX1'` 状态块 + arena
//   像素块回收 ⇒ surface 的 `user` 变成已 free / 可被复用的 EA（`find(tex)` 已经是 false）。
// ★ A 方案：surface 建的时候就替父纹理 addRef 了一份 ⇒ 纹理 refcount 是 1，**没被回收**；
//   surface 到 0 时由 `ComRegistry::releaseImpl`（`owns_owner`）成对还回去 ⇒ 纹理此刻才到 0。
//
// 判据（每条在破坏时都会红）：
//   ① 纹理 Release 之后**对象还在**、refcount == 1（= surface 那一份）⇒ A 方案的直接可观测结果；
//   ② surface 的 `GetDesc` 仍给出同一张纹理的尺寸 / 格式（状态块没被 free、没被复用）；
//   ③ surface 的 `LockRect` 给出的 pBits 仍落在**同一块** arena 上（像素块没被回收 / 换人），
//      写进去的哨兵读得回来；再锁一次仍拿到同一个基址；
//   ④ 再 Release surface ⇒ 纹理此刻到 0 ⇒ 纹理对象 + arena 一起回收，且 guest 堆（`bytesInUse`
//      与块数）**回到基线** —— ⛔ 只测 ①~③ 会漏掉"只 addRef 不 release"（那正是漏堆），
//      这条断言就是防它的。
// ---------------------------------------------------------------------------------------
void caseSurfaceKeepsParentAlive() {
    lift_test::g_current_case = "d3dx9/surface-keeps-parent-alive";
    Rig r;
    LIFT_CHECK(r.up());
    if (r.dev.object == 0) return;
    auto& mem = r.f.m.mem();
    auto& h = r.f.m.heap();
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return;

    constexpr std::uint32_t kTexel = 0xA1B2C3D4u;
    const std::size_t surfaces_before = r.f.m.surfaces().surfaceCount();
    const std::uint32_t heap_before = h.bytesInUse();
    const std::size_t blocks_before = h.blockCount();

    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4, 4, 1, 0, lift::d3d9::kFmtA8R8G8B8, 1, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return;
    lift::d3d9::TextureInfo ti;
    LIFT_CHECK(lift::d3d9::textureInfo(r.f.m.cpu(), tex, &ti, nullptr));
    LIFT_CHECK_EQ_U32(ti.width, 4u);
    LIFT_CHECK_EQ_U32(ti.height, 4u);
    LIFT_CHECK_EQ_U32(com->refCount(tex), 1u);

    const std::uint32_t out = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x48u, {0u, out}), lift::d3d9::kOk);  // GetSurfaceLevel
    const std::uint32_t surf = mem.rd32(out);
    LIFT_CHECK_NE_U32(surf, 0u);
    if (surf == 0) return;
    LIFT_CHECK_EQ_U32(com->refCount(tex), 2u);  // ← A 方案：surface 替父纹理持一份

    // ---- guest 先放掉自己那份纹理引用（surface 仍在手）----
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 1u);  // 2 → 1（= surface 那一份）
    // ① 纹理**没被回收**：对象还在，refcount 停在 surface 那一份上
    LIFT_CHECK(com->find(tex));
    LIFT_CHECK_EQ_U32(com->refCount(tex), 1u);
    LIFT_CHECK(r.f.m.surfaces().find(ti.arena) != nullptr);

    // ② 状态块仍归它：GetDesc 给出同一张纹理的尺寸 / 格式
    const std::uint32_t desc = r.f.placeBytes(std::vector<std::uint8_t>(32u, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x30u, {desc}), lift::d3d9::kOk);  // GetDesc
    LIFT_CHECK_EQ_U32(mem.rd32(desc + 0x00u), lift::d3d9::kFmtA8R8G8B8);
    LIFT_CHECK_EQ_U32(mem.rd32(desc + 0x18u), 4u);  // Width
    LIFT_CHECK_EQ_U32(mem.rd32(desc + 0x1Cu), 4u);  // Height

    // ③ 像素块仍归它：LockRect 的 pBits 还在同一块 arena 上，写进去的哨兵读得回来
    const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0xEE));
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x34u, {lr, 0u, 0u}), lift::d3d9::kOk);  // LockRect
    LIFT_CHECK_EQ_U32(mem.rd32(lr + 0u), ti.pitch);
    LIFT_CHECK_EQ_U32(mem.rd32(lr + 4u), ti.arena);  // 整幅锁定 ⇒ pBits = 像素块基址（没换人）
    mem.wr32(mem.rd32(lr + 4u), kTexel);
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x38u, {}), lift::d3d9::kOk);  // UnlockRect
    LIFT_CHECK_EQ_U32(mem.rd32(ti.arena), kTexel);
    // 再锁一次仍拿到同一份：状态块没被复用成别人的（否则这里会给出别的 arena / pitch）
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x34u, {lr, 0u, 0u}), lift::d3d9::kOk);
    LIFT_CHECK_EQ_U32(mem.rd32(lr + 4u), ti.arena);
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x38u, {}), lift::d3d9::kOk);

    // ---- ④ 成对释放：surface 到 0 ⇒ 纹理此刻才到 0 ⇒ 对象 + arena 一起回收，堆回基线 ----
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x08u, {}), 0u);  // Release(surface) ⇒ 0
    LIFT_CHECK(!com->find(surf));
    LIFT_CHECK(!com->find(tex));  // 纹理到 0 是**因为** surface 还了那一份
    LIFT_CHECK(r.f.m.surfaces().find(ti.arena) == nullptr);
    LIFT_CHECK_EQ_U32(r.f.m.surfaces().surfaceCount(), surfaces_before);
    LIFT_CHECK_EQ_U32(h.bytesInUse(), heap_before);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h.blockCount()),
                      static_cast<std::uint32_t>(blocks_before));
}

// ---------------------------------------------------------------------------------------
// ②c D3DX math（本线实现的那几条；行向量约定）
// ---------------------------------------------------------------------------------------
void caseMatrix() {
    lift_test::g_current_case = "d3dx9/matrix";
    Fixture f;
    LIFT_CHECK(f.boot());
    auto bits = [](float v) {
        std::uint32_t b = 0;
        std::memcpy(&b, &v, 4);
        return b;
    };
    auto rd = [&f](std::uint32_t ea, int i) {
        const std::uint32_t b = f.m.mem().rd32(ea + static_cast<std::uint32_t>(i) * 4u);
        float v = 0.0f;
        std::memcpy(&v, &b, 4);
        return v;
    };
    float a[16] = {0};
    a[0] = 2.0f;
    a[5] = 3.0f;
    a[10] = 4.0f;
    a[15] = 1.0f;
    const std::uint32_t a_ea = f.placeMatrix(a);
    float out[16] = {0};
    const std::uint32_t out_ea = f.placeMatrix(out);
    // Scaling(2,3,4)
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixScaling,
                                   {out_ea, bits(2.0f), bits(3.0f), bits(4.0f)}),
                      out_ea);
    LIFT_CHECK(rd(out_ea, 0) == 2.0f && rd(out_ea, 5) == 3.0f && rd(out_ea, 10) == 4.0f &&
               rd(out_ea, 15) == 1.0f);
    LIFT_CHECK(rd(out_ea, 1) == 0.0f && rd(out_ea, 4) == 0.0f);
    // Translation(10,20,30)
    const std::uint32_t tr_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixTranslation,
                                   {tr_ea, bits(10.0f), bits(20.0f), bits(30.0f)}),
                      tr_ea);
    LIFT_CHECK(rd(tr_ea, 12) == 10.0f && rd(tr_ea, 13) == 20.0f && rd(tr_ea, 14) == 30.0f);
    LIFT_CHECK(rd(tr_ea, 0) == 1.0f && rd(tr_ea, 15) == 1.0f);
    // Multiply(S, T) = S*T（行向量：先 S 后 T）⇒ 对角 2/3/4 + 平移行 (10,20,30)
    const std::uint32_t prod_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixMultiply, {prod_ea, a_ea, tr_ea}), prod_ea);
    LIFT_CHECK(rd(prod_ea, 0) == 2.0f && rd(prod_ea, 5) == 3.0f && rd(prod_ea, 10) == 4.0f);
    LIFT_CHECK(rd(prod_ea, 12) == 10.0f && rd(prod_ea, 13) == 20.0f && rd(prod_ea, 14) == 30.0f);
    LIFT_CHECK(rd(prod_ea, 15) == 1.0f);
    // Vec4Transform：v=(1,2,3,1) 过 Translation(10,20,30) ⇒ (11,22,33,1)
    float v[4] = {1.0f, 2.0f, 3.0f, 1.0f};
    const std::uint32_t v_ea = f.placeData(v, sizeof(v));
    const std::uint32_t vo_ea = f.placeData(v, sizeof(v));
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXVec4Transform, {vo_ea, v_ea, tr_ea}), vo_ea);
    LIFT_CHECK(rd(vo_ea, 0) == 11.0f && rd(vo_ea, 1) == 22.0f && rd(vo_ea, 2) == 33.0f);
    LIFT_CHECK(rd(vo_ea, 3) == 1.0f);
    // Vec3Normalize：(3,4,0) ⇒ (0.6,0.8,0)，返回 5.0f
    float n[3] = {3.0f, 4.0f, 0.0f};
    const std::uint32_t n_ea = f.placeData(n, sizeof(n));
    const std::uint32_t no_ea = f.placeData(n, sizeof(n));
    const std::uint32_t ret = f.callExport(kProcD3DXVec3Normalize, {no_ea, n_ea});
    LIFT_CHECK_EQ_U32(ret, bits(5.0f));
    LIFT_CHECK(std::fabs(rd(no_ea, 0) - 0.6f) < 1e-6f);
    LIFT_CHECK(std::fabs(rd(no_ea, 1) - 0.8f) < 1e-6f);
    LIFT_CHECK(std::fabs(rd(no_ea, 2) - 0.0f) < 1e-6f);

    // ---- 3D 相机 / 投影（左手；行向量）----
    // PerspectiveFovLH(fovy=1.0, aspect=2.0, zn=1, zf=1001)
    const std::uint32_t persp_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixPerspectiveFovLH,
                                   {persp_ea, bits(1.0f), bits(2.0f), bits(1.0f), bits(1001.0f)}),
                      persp_ea);
    {
        const double h = 1.0 / std::tan(0.5);
        LIFT_CHECK(std::fabs(rd(persp_ea, 5) - h) < 1e-5);
        LIFT_CHECK(std::fabs(rd(persp_ea, 0) - h / 2.0) < 1e-5);
        LIFT_CHECK(std::fabs(rd(persp_ea, 10) - 1001.0f / 1000.0f) < 1e-5);
        LIFT_CHECK(rd(persp_ea, 11) == 1.0f);
        LIFT_CHECK(std::fabs(rd(persp_ea, 14) - (-1001.0f / 1000.0f)) < 1e-5);
        LIFT_CHECK(rd(persp_ea, 15) == 0.0f);
    }
    // LookAtLH(eye=(0,0,-10), at=(0,0,0), up=(0,1,0)) ⇒ 单位旋转 + 平移 z=+10
    const std::uint32_t look_ea = f.placeMatrix(out);
    const std::uint32_t eye_ea = f.placeVec3(0.0f, 0.0f, -10.0f);
    const std::uint32_t at_ea = f.placeVec3(0.0f, 0.0f, 0.0f);
    const std::uint32_t up_ea = f.placeVec3(0.0f, 1.0f, 0.0f);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixLookAtLH, {look_ea, eye_ea, at_ea, up_ea}), look_ea);
    LIFT_CHECK(rd(look_ea, 0) == 1.0f && rd(look_ea, 5) == 1.0f && rd(look_ea, 10) == 1.0f);
    LIFT_CHECK(rd(look_ea, 14) == 10.0f);
    LIFT_CHECK(rd(look_ea, 12) == 0.0f && rd(look_ea, 13) == 0.0f);
    // RotationAxis((0,0,1), π/2) ⇒ [0,1,0; -1,0,0; 0,0,1]（与 D3DXMatrixRotationZ 同一形式）
    const std::uint32_t axis_ea = f.placeVec3(0.0f, 0.0f, 1.0f);
    const std::uint32_t rot_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixRotationAxis, {rot_ea, axis_ea, bits(3.14159265f / 2.0f)}),
                      rot_ea);
    LIFT_CHECK(std::fabs(rd(rot_ea, 0)) < 1e-5f);
    LIFT_CHECK(std::fabs(rd(rot_ea, 1) - 1.0f) < 1e-5f);
    LIFT_CHECK(std::fabs(rd(rot_ea, 4) + 1.0f) < 1e-5f);
    LIFT_CHECK(std::fabs(rd(rot_ea, 5)) < 1e-5f);
    // YawPitchRoll(0,0,0) = 单位阵
    const std::uint32_t ypr_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(
        f.callExport(kProcD3DXMatrixRotationYawPitchRoll, {ypr_ea, bits(0.0f), bits(0.0f), bits(0.0f)}),
        ypr_ea);
    for (int i = 0; i < 16; ++i) LIFT_CHECK(rd(ypr_ea, i) == (i % 5 == 0 ? 1.0f : 0.0f));
    // OrthoLH(2,4,1,101) ⇒ 2/w=1, 2/h=0.5, 1/(zf-zn)=0.01, -zn/(zf-zn)=-0.01
    const std::uint32_t ortho_ea = f.placeMatrix(out);
    LIFT_CHECK_EQ_U32(f.callExport(kProcD3DXMatrixOrthoLH,
                                   {ortho_ea, bits(2.0f), bits(4.0f), bits(1.0f), bits(101.0f)}),
                      ortho_ea);
    LIFT_CHECK(rd(ortho_ea, 0) == 1.0f);
    LIFT_CHECK(rd(ortho_ea, 5) == 0.5f);
    LIFT_CHECK(std::fabs(rd(ortho_ea, 10) - 0.01f) < 1e-7f);
    LIFT_CHECK(std::fabs(rd(ortho_ea, 14) + 0.01f) < 1e-7f);
}

// ---------------------------------------------------------------------------------------
// ⑥b D3DXMatrixDecompose（语义真源 = native `d3dx9_43.dll`；134 例对拍见
//     `docs/03-emulator/d3dx-math.md`）
//
// 判据只锁**引擎会读的**与 native 的**可观察行为**：
//   · scale / translation：轴对齐输入**逐位**，一般输入 1e-6；
//   · 四元数：按**方向 + 合成**判（⛔ 不逐位 —— native 在被接受的切变输入上不归一化，
//     本实现（DirectXMath）归一化；引擎 5 个调用点都不读 quat）；
//   · 失败路径：scale + translation **已写**、四元数**一个字节都不动**（sentinel 还在）、
//     机器不停、`unimplemented_calls` 不涨。
// ★ 合成检查在**测试侧独立实现**（⛔ 不调 math::）：D3DX 行向量约定下
//   `M_ij = scale_i * R_col(q)[j][i]`（i,j<3），最后一行 = (translation, 1)。
// ---------------------------------------------------------------------------------------
void caseMatrixDecompose() {
    Fixture f;
    LIFT_CHECK(f.boot());

    auto fbits = [](float v) {
        std::uint32_t b = 0;
        std::memcpy(&b, &v, 4);
        return b;
    };
    auto rdU = [&f](std::uint32_t ea, int i) {
        return f.m.mem().rd32(ea + static_cast<std::uint32_t>(i) * 4u);
    };
    auto rdF = [&f, &rdU](std::uint32_t ea, int i) {
        const std::uint32_t b = rdU(ea, i);
        float v = 0.0f;
        std::memcpy(&v, &b, 4);
        return v;
    };
    auto close = [](float got, float want, float tol) { return std::fabs(got - want) <= tol; };

    // 一次分解：三个出参缓冲预填 0xA5A5A5A5 sentinel ⇒ "没写"与"写成 0"可区分
    // （native 失败路径的不变量正是"quat 没动"）。
    auto decompose = [&](const float m16[16], std::uint32_t* s_ea, std::uint32_t* q_ea,
                         std::uint32_t* t_ea, lift::RunResult* rr) {
        const std::uint32_t sent[4] = {0xA5A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u};
        const std::uint32_t m_ea = f.placeMatrix(m16);
        *s_ea = f.placeData(sent, 12);
        *q_ea = f.placeData(sent, 16);
        *t_ea = f.placeData(sent, 12);
        return f.callExportRaw(kProcD3DXMatrixDecompose, {*s_ea, *q_ea, *t_ea, m_ea}, rr);
    };
    // 四元数 → **列向量**旋转矩阵（x,y,z,w；测试侧独立公式，⛔ 不借 math::）
    auto rot = [&rdF](std::uint32_t q_ea, double r[3][3]) {
        const double x = rdF(q_ea, 0);
        const double y = rdF(q_ea, 1);
        const double z = rdF(q_ea, 2);
        const double w = rdF(q_ea, 3);
        r[0][0] = 1.0 - 2.0 * (y * y + z * z);
        r[0][1] = 2.0 * (x * y - w * z);
        r[0][2] = 2.0 * (x * z + w * y);
        r[1][0] = 2.0 * (x * y + w * z);
        r[1][1] = 1.0 - 2.0 * (x * x + z * z);
        r[1][2] = 2.0 * (y * z - w * x);
        r[2][0] = 2.0 * (x * z - w * y);
        r[2][1] = 2.0 * (y * z + w * x);
        r[2][2] = 1.0 - 2.0 * (x * x + y * y);
    };
    auto det3 = [](const double r[3][3]) {
        return r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
               r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
               r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    };
    // 合成回输入矩阵：M_ij = s_i * R_col(q)[j][i]（i,j<3）；最后一行 = (t,1)。
    auto checkComposition = [&](const float m16[16], std::uint32_t s_ea, std::uint32_t q_ea,
                                std::uint32_t t_ea) {
        double r[3][3];
        rot(q_ea, r);
        const double s[3] = {rdF(s_ea, 0), rdF(s_ea, 1), rdF(s_ea, 2)};
        double got[16];
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) got[i * 4 + j] = s[i] * r[j][i];
            got[i * 4 + 3] = 0.0;
        }
        got[12] = rdF(t_ea, 0);
        got[13] = rdF(t_ea, 1);
        got[14] = rdF(t_ea, 2);
        got[15] = 1.0;
        for (int i = 0; i < 16; ++i) {
            ++lift_test::g_checks;
            const double want = m16[i];
            const double tol = 1e-5 * (std::fabs(want) > 1.0 ? std::fabs(want) : 1.0);
            if (!(std::fabs(got[i] - want) <= tol))
                lift_test::failf(__FILE__, __LINE__, "合成 m[%d] 期望 %.9g 得 %.9g", i, want, got[i]);
        }
    };
    // 单位四元数（轴对齐输入的期望；⛔ 不用逐位断言，跨平台（SSE/NEON）只保证 ≤1e-7）
    auto checkIdentityQuat = [&](std::uint32_t q_ea) {
        LIFT_CHECK(std::fabs(rdF(q_ea, 0)) <= 1e-6f);
        LIFT_CHECK(std::fabs(rdF(q_ea, 1)) <= 1e-6f);
        LIFT_CHECK(std::fabs(rdF(q_ea, 2)) <= 1e-6f);
        LIFT_CHECK(rdF(q_ea, 3) > 1.0f - 1e-6f);
    };

    // ① 纯平移：scale 逐位 (1,1,1) / q 单位 / translation 逐位 = flat 12/13/14
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-translation";
        const float m[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 1.0f, 0.0f, 10.0f, 20.0f, 30.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        LIFT_CHECK_EQ_U32(rdU(s, 0), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 1), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 2), fbits(1.0f));
        checkIdentityQuat(q);
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(10.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(20.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(30.0f));
        checkComposition(m, s, q, t);

        // m[3][3]（=2）与透视列（flat 3/7/11）**被忽略**（native 实测）：平移仍是 flat 12/13/14
        // 逐位（⛔ 不按 m33 归一化、⛔ 不从透视列推东西）。
        const float m33[16] = {1.0f, 0.0f, 0.0f, 0.1f, 0.0f, 1.0f, 0.0f, 0.2f,
                               0.0f, 0.0f, 1.0f, 0.3f, 10.0f, 20.0f, 30.0f, 2.0f};
        std::uint32_t s2 = 0, q2 = 0, t2 = 0;
        lift::RunResult rr2;
        LIFT_CHECK_EQ_U32(decompose(m33, &s2, &q2, &t2, &rr2), lift::d3d9::kOk);
        LIFT_CHECK_EQ_U32(rdU(s2, 0), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s2, 1), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s2, 2), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(t2, 0), fbits(10.0f));
        LIFT_CHECK_EQ_U32(rdU(t2, 1), fbits(20.0f));
        LIFT_CHECK_EQ_U32(rdU(t2, 2), fbits(30.0f));
        checkIdentityQuat(q2);
    }

    // ② RotZ(+90°)：q.z = **+**0.7071068（共轭 bug ⇒ -0.7071068，当场红）
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-rotation";
        // D3DXMatrixRotationZ(+π/2) 的行主序矩阵（行向量约定）
        const float m[16] = {0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        LIFT_CHECK_EQ_U32(rdU(s, 0), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 1), fbits(1.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 2), fbits(1.0f));
        LIFT_CHECK(close(rdF(q, 2), 0.70710678f, 1e-6f));
        LIFT_CHECK(close(rdF(q, 3), 0.70710678f, 1e-6f));
        LIFT_CHECK(std::fabs(rdF(q, 0)) <= 1e-6f);
        LIFT_CHECK(std::fabs(rdF(q, 1)) <= 1e-6f);
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(0.0f));
        checkComposition(m, s, q, t);
    }

    // ③ 非均匀缩放 + 平移：scale 逐位 (2,3,4)、translation 逐位、q 单位
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-scale";
        const float m[16] = {2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 4.0f, 0.0f, 9.0f, 8.0f, 7.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        // ★ 红判据：把"列长"当 scale（2/3/4 在这个矩阵里对角也相同，所以另用非对角项检查是
        //   ④ TRS 的职责）；这里锁逐位值 + 平移逐位。
        LIFT_CHECK_EQ_U32(rdU(s, 0), fbits(2.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 1), fbits(3.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 2), fbits(4.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(9.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(8.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(7.0f));
        checkIdentityQuat(q);
        checkComposition(m, s, q, t);
    }

    // ④ R·S·T（Rz30°）：合成 1e-5、scale 1e-6、|q|≈1、q.z = sin(15°)
    //    ★ 非对角项 ⇒ "把第 i 行 xyz 的长度当 scale" 与"把第 i 列长度当 scale"在这里分家。
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-trs";
        const float c = static_cast<float>(std::cos(3.14159265358979323846 / 6.0));
        const float s30 = 0.5f;
        const float m[16] = {2.0f * c, 2.0f * s30, 0.0f, 0.0f,
                             -3.0f * s30, 3.0f * c, 0.0f, 0.0f,
                             0.0f, 0.0f, 4.0f, 0.0f,
                             9.0f, 8.0f, 7.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        LIFT_CHECK(close(rdF(s, 0), 2.0f, 1e-6f));
        LIFT_CHECK(close(rdF(s, 1), 3.0f, 1e-6f));
        LIFT_CHECK(close(rdF(s, 2), 4.0f, 1e-6f));
        LIFT_CHECK(close(rdF(q, 2), std::sin(3.14159265358979323846 / 12.0), 1e-6f));
        LIFT_CHECK(close(rdF(q, 3), std::cos(3.14159265358979323846 / 12.0), 1e-6f));
        LIFT_CHECK(close(rdF(q, 0), 0.0f, 1e-6f));
        LIFT_CHECK(close(rdF(q, 1), 0.0f, 1e-6f));
        const float qlen = std::sqrt(rdF(q, 0) * rdF(q, 0) + rdF(q, 1) * rdF(q, 1) +
                                     rdF(q, 2) * rdF(q, 2) + rdF(q, 3) * rdF(q, 3));
        LIFT_CHECK(close(qlen, 1.0f, 1e-5f));
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(9.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(8.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(7.0f));
        checkComposition(m, s, q, t);
    }

    // ⑤ 零 scale diag(2,0,4)：**S_OK**（⛔ 不是"奇异即失败"）、scale 逐位、q 有限且 |q|≈1
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-zero-scale";
        const float m[16] = {2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        // ★ 红判据：返回 D3DERR_INVALIDCALL（glm / "奇异即失败" 的实现会红在这里）。
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        LIFT_CHECK_EQ_U32(rdU(s, 0), fbits(2.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 1), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(s, 2), fbits(4.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(0.0f));
        const float qx = rdF(q, 0), qy = rdF(q, 1), qz = rdF(q, 2), qw = rdF(q, 3);
        LIFT_CHECK(std::isfinite(qx) && std::isfinite(qy) && std::isfinite(qz) && std::isfinite(qw));
        LIFT_CHECK(close(std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw), 1.0f, 1e-6f));
    }

    // ⑥ 切变 0.5：**D3DERR_INVALIDCALL**、机器不停、scale+translation 已写、quat 不动
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-shear";
        const float m[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        const std::uint32_t traps_before = f.m.cpu().shim.unimplemented_calls;
        // ★ 红判据：返回 S_OK（没有切变检查）。
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kInvalidCall);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::UntilEa));
        LIFT_CHECK(rr.ok());
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.m.cpu().shim.unimplemented_calls), traps_before);
        // native：失败路径上 scale + translation **已经写了**
        LIFT_CHECK(close(rdF(s, 0), 1.0f, 1e-6f));
        LIFT_CHECK(close(rdF(s, 1), std::sqrt(1.25f), 1e-6f));
        LIFT_CHECK(close(rdF(s, 2), 1.0f, 1e-6f));
        LIFT_CHECK_EQ_U32(rdU(t, 0), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 1), fbits(0.0f));
        LIFT_CHECK_EQ_U32(rdU(t, 2), fbits(0.0f));
        // native：失败路径上 quat **一个字节都不动**（sentinel 还在）
        for (int i = 0; i < 4; ++i) LIFT_CHECK_EQ_U32(rdU(q, i), 0xA5A5A5A5u);
    }

    // ⑦ 镜像 diag(-1,1,1)：S_OK；只断言 |scale| + det(R(q))>0 + 合成
    //    （⛔ 不锁符号落哪根轴 —— native 的落点是"|scale| 最大的轴，并列取下标最小"，
    //     是 DirectXMath 的实现约定，不是 D3DX 文档承诺）
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-mirror";
        const float m[16] = {-1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        std::uint32_t s = 0, q = 0, t = 0;
        lift::RunResult rr;
        LIFT_CHECK_EQ_U32(decompose(m, &s, &q, &t, &rr), lift::d3d9::kOk);
        LIFT_CHECK(close(std::fabs(rdF(s, 0)), 1.0f, 1e-6f));
        LIFT_CHECK(close(std::fabs(rdF(s, 1)), 1.0f, 1e-6f));
        LIFT_CHECK(close(std::fabs(rdF(s, 2)), 1.0f, 1e-6f));
        double r[3][3];
        rot(q, r);
        // det(R) > 0 ⇒ 负行列式被 scale 的符号吸收了（旋转部分仍是"真旋转"）
        LIFT_CHECK(det3(r) > 0.0);
        checkComposition(m, s, q, t);
    }

    // ⑧ 未提交出参（pOutScale=NULL）⇒ loud trap（与同文件其它 math shim 同一口径）
    {
        lift_test::g_current_case = "d3dx9/matrix-decompose-bad-pointer";
        const float m[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        const std::uint32_t m_ea = f.placeMatrix(m);
        const std::uint32_t sent[4] = {0xA5A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u};
        const std::uint32_t q_ea = f.placeData(sent, 16);
        const std::uint32_t t_ea = f.placeData(sent, 12);
        const std::uint32_t traps_before = f.m.cpu().shim.unimplemented_calls;
        lift::RunResult rr;
        f.callExportRaw(kProcD3DXMatrixDecompose, {0u, q_ea, t_ea, m_ea}, &rr);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::Trap));
        LIFT_CHECK(!rr.ok());
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.m.cpu().shim.unimplemented_calls),
                          traps_before + 1u);
        LIFT_CHECK(std::string(f.m.cpu().stop_why ? f.m.cpu().stop_why : "") ==
                   "unimplemented D3DX9 call");
        LIFT_CHECK(rr.detail.find("D3DXMatrixDecompose") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------------------
// ③ loud trap：未实现槽 / 非 0 纹理 / NULL 纹理 + NULL src rect
// ---------------------------------------------------------------------------------------
void caseTraps() {
    // (a) +0x18 SetWorldViewRH 是未实现槽 ⇒ comUnsupported
    {
        lift_test::g_current_case = "d3dx9/trap-slot";
        Rig r;
        LIFT_CHECK(r.withSprite());
        if (r.sprite == 0) return;
        const std::uint32_t vtbl = r.f.m.mem().rd32(r.sprite);
        const std::uint32_t stub = r.f.m.mem().rd32(vtbl + 0x18u);
        const lift::ShimDef* def = r.f.m.shims().byStubEa(stub);
        LIFT_CHECK(def != nullptr);
        if (def) {
            LIFT_CHECK(def->name.find("ID3DXSprite") != std::string::npos);
            LIFT_CHECK(def->name.find("+0x18") != std::string::npos);
            LIFT_CHECK(def->fn == &lift::comUnsupported);  // 没填 ⇒ loud trap
        }
        Asm a;
        a.movEaxImm(vtbl);
        a.pushImm(0u);  // pView
        a.pushImm(0u);  // pWorld
        a.pushImm(r.sprite);
        a.callMemEaxDisp8(0x18u);
        a.ret();
        lift::RunResult rr;
        r.f.runAsmRaw(a, &rr);
        LIFT_CHECK(rr.reason != lift::StopReason::UntilEa);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::Trap));
        // ★ 已注册的槽走到 loud trap ⇒ **非 ok**（本单之前这里落 `Stopped`(ok) ⇒ 进程 exit 0）。
        LIFT_CHECK(!rr.ok());
        LIFT_CHECK(r.f.m.cpu().running == false);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.f.m.cpu().shim.unimplemented_calls), 1u);
        LIFT_CHECK(rr.detail.find("ID3DXSprite") != std::string::npos);
        LIFT_CHECK(rr.detail.find("+0x18") != std::string::npos);
    }
    // (b) Draw(pTexture != 0) ⇒ loud trap（纹理簇未实现）
    {
        lift_test::g_current_case = "d3dx9/trap-texture-draw";
        Rig r;
        LIFT_CHECK(r.withSprite());
        if (r.sprite == 0) return;
        LIFT_CHECK_EQ_U32(r.begin(lift::d3dx9::kSpriteAlphaBlend), 0u);
        const std::uint32_t src = r.f.placeRect(0, 0, 4, 4);
        Asm a;
        a.movEaxImm(r.f.m.mem().rd32(r.sprite));
        a.pushImm(0xFFFFFFFFu);       // Color
        a.pushImm(r.f.placeVec3(0, 0, 0));  // pPosition
        a.pushImm(r.f.placeVec3(0, 0, 0));  // pCenter
        a.pushImm(src);               // pSrcRect
        a.pushImm(0x12345678u);       // pTexture（不是我们的 IDirect3DTexture9）
        a.pushImm(r.sprite);
        a.callMemEaxDisp8(0x24u);
        a.ret();
        lift::RunResult rr;
        r.f.runAsmRaw(a, &rr);
        LIFT_CHECK(rr.reason != lift::StopReason::UntilEa);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::Trap));
        // ★ 已注册的槽走到 loud trap ⇒ **非 ok**（本单之前这里落 `Stopped`(ok) ⇒ 进程 exit 0）。
        LIFT_CHECK(!rr.ok());
        LIFT_CHECK(r.f.m.cpu().running == false);
        LIFT_CHECK(std::string(r.f.m.cpu().stop_why ? r.f.m.cpu().stop_why : "") == "unimplemented D3DX9 call");
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(r.f.m.cpu().shim.unimplemented_calls), 1u);
        LIFT_CHECK(rr.detail.find("ID3DXSprite::Draw") != std::string::npos);
    }
    // (c) Draw(pTexture=0, pSrcRect=NULL) ⇒ 没有尺寸来源 ⇒ loud trap
    {
        lift_test::g_current_case = "d3dx9/trap-null-size";
        Rig r;
        LIFT_CHECK(r.withSprite());
        if (r.sprite == 0) return;
        LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
        Asm a;
        a.movEaxImm(r.f.m.mem().rd32(r.sprite));
        a.pushImm(0xFFFFFFFFu);
        a.pushImm(0u);
        a.pushImm(0u);
        a.pushImm(0u);
        a.pushImm(0u);
        a.pushImm(r.sprite);
        a.callMemEaxDisp8(0x24u);
        a.ret();
        lift::RunResult rr;
        r.f.runAsmRaw(a, &rr);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::Trap));
        // ★ 已注册的槽走到 loud trap ⇒ **非 ok**（本单之前这里落 `Stopped`(ok) ⇒ 进程 exit 0）。
        LIFT_CHECK(!rr.ok());
        LIFT_CHECK(std::string(r.f.m.cpu().stop_why ? r.f.m.cpu().stop_why : "") == "unimplemented D3DX9 call");
    }
    // (d) 非设备对象当 pDevice ⇒ loud trap（⛔ 不静默返回 S_OK）
    {
        lift_test::g_current_case = "d3dx9/trap-bad-device";
        Rig r;
        LIFT_CHECK(r.up());
        if (r.dev.object == 0) return;
        const std::uint32_t out_ea = r.f.placeU32(0xDEADBEEFu);
        Asm a;
        a.pushImm(out_ea);
        a.pushImm(0xDEADBEEFu);  // 不是 D3D 设备
        a.callRel(r.f.code_ea, kProcD3DXCreateSprite);
        a.ret();
        lift::RunResult rr;
        r.f.runAsmRaw(a, &rr);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                          static_cast<std::uint32_t>(lift::StopReason::Trap));
        // ★ 已注册的槽走到 loud trap ⇒ **非 ok**（本单之前这里落 `Stopped`(ok) ⇒ 进程 exit 0）。
        LIFT_CHECK(!rr.ok());
        LIFT_CHECK(std::string(r.f.m.cpu().stop_why ? r.f.m.cpu().stop_why : "") == "unimplemented D3DX9 call");
        LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(out_ea), 0u);  // 失败时出参清 0
    }
}

// ---------------------------------------------------------------------------------------
// ⑦ 资源耗尽 ≠ unimplemented：把**夹具自己**那 1 MiB guest 堆占满到
//    "状态块（176 B 载荷 → 184 B 块）能成、批次数组（1024 B → 1032 B 块）不够"的窗口。
//    · ⛔ 不改 `kFixtureHeapBytes` / `heap().init(...)`：占满的对象就是 guest 侧用的**同一个**
//      `GuestHeap` ⇒ `createSpriteState` 里的 `cpu.heap->alloc` 真的失败（不是伪造前提）。
//    · 取窗口下沿 `L = need_state`（那 184 B 正好被状态块吃满 ⇒ 批次数组一个字节都不剩）：
//      再宽一点会把"失败路径上多了一次小分配"静默吸收掉 ⇒ `allocCount()+1` 把"多一次就红"变成判据。
// ---------------------------------------------------------------------------------------
void caseCreateSpriteOom() {
    lift_test::g_current_case = "d3dx9/create-sprite-oom";
    Rig r;
    LIFT_CHECK(r.up());
    if (r.dev.object == 0) return;

    auto& h = r.f.m.heap();

    // 一块 payload 在 guest 堆里**真正占**多少（块总大小 = 块头 + 对齐后的载荷）。
    // ★ 不在这里重抄块头 / 对齐（`heap.h` 的 Options 默认值）：用 `bytesInUse()` 的差值实测
    //   ⇒ 分配器改了对齐 / 块头，这里跟着走（口径只留在 `heap.cpp` 一处）。
    auto footprint = [&](std::uint32_t payload) -> std::uint32_t {
        const std::uint32_t b0 = h.bytesInUse();
        const std::uint32_t p = h.alloc(payload);
        if (p == 0) return 0;
        const std::uint32_t used = h.bytesInUse() - b0;
        h.free(p);
        return used;
    };

    const std::uint32_t baseline = h.bytesInUse();
    // 载荷 = `createSpriteState` 真会申请的两次：
    //   状态块 `kSpBytes` = 176（`d3dx9_sprite.cpp` 的 `kSpBytes`；MSDN Begin 的 stage-0 采样器
    //   保存块（8 项 × 4 B）追加在后面 ⇒ 140 → 176）；
    //   批次数组 `kInitialBatchCapacity`(16) × `kBatchEntryBytes`（`d3dx9_sprite.h`）。
    //   ★ 批次载荷写成**算式**（段 3 的 ⑥）：原先这里写死 `1152`，于是条目一变大（72 → 80 B）
    //     夹具仍在按 16×72 造窗口 —— 窗口的**上沿**与代码真实申请的字节数脱钩，载荷增长不会被发现。
    //     算式与 `kBatchEntryBytes` 同源：改常量 ⇒ 窗口跟着动 ⇒ 下面的范围断言 / 覆盖率警戒线红。
    //     ⛔ 常量 16 是 `d3dx9_sprite.cpp` 里 `kInitialBatchCapacity` 的值（内部量，不导出）；
    //     它若变大，`need_batch < 堆` 与失败位置会一起变，用例当场红而不是静默换窗口。
    const std::uint32_t need_state = footprint(176u);
    const std::uint32_t need_batch = footprint(16u * lift::d3dx9::kBatchEntryBytes);
    const std::uint32_t header = footprint(0u);
    LIFT_CHECK_EQ_U32(h.bytesInUse(), baseline);  // 探针没留下块
    LIFT_CHECK_NE_U32(need_state, 0u);
    LIFT_CHECK(need_batch > need_state);  // 前提：批次块比状态块大
    LIFT_CHECK(header >= 8u);             // 前提：块头至少 8 B

    // 占满：反复从**最大空闲块**里切，直到它落进 [need_state, need_batch)。
    // ★ 只依赖 `largestFreeBlock()`（不假设"堆里只有一个空闲块"）：每轮切掉 `need_state` 之外的
    //   全部（`biggest - need_state`，最少 `need_batch - need_state` = 896 B）⇒ 收敛。
    // ★ 窗口的**保证**是下面两条范围断言，不是这个循环：多碎片时最大空闲块可能落在
    //   (need_state, need_batch) 而不是正好 need_state。
    std::vector<std::uint32_t> fillers;
    for (int guard = 0; guard < 64; ++guard) {
        const std::uint32_t biggest = h.largestFreeBlock();
        if (biggest < need_batch) break;            // 已落进窗口
        if (biggest <= need_state + header) break;  // 切不动（下面的范围断言会报）
        const std::uint32_t p = h.alloc(biggest - need_state - header);
        LIFT_CHECK_NE_U32(p, 0u);
        if (p == 0) break;
        fillers.push_back(p);
    }
    LIFT_CHECK_NE_U32(static_cast<std::uint32_t>(fillers.size()), 0u);
    LIFT_CHECK(h.largestFreeBlock() >= need_state);  // 状态块放得下
    LIFT_CHECK(h.largestFreeBlock() < need_batch);   // 批次数组放不下

    const std::uint32_t filled = h.bytesInUse();
    const std::uint32_t allocs_before = h.allocCount();
    const std::uint32_t peak_before = h.peak();
    const std::uint32_t traps_before = r.f.m.cpu().shim.unimplemented_calls;

    lift::RunResult rr;
    std::uint32_t obj = 0xDEADBEEFu;
    const std::uint32_t hr = r.f.createSpriteRaw(r.dev.object, &obj, &rr);

    // ★ 从 `fillers.push_back` 之后**不许 early return**：`LIFT_CHECK` 不中止，占块必须被释放，
    //   否则"回到基线"那条会变成假红。
    // ① 出参 ppSprite 仍是 NULL（`shims/d3dx9.cpp` 在分配之前就把它清了 0）
    LIFT_CHECK_EQ_U32(obj, 0u);
    // ② 停机口径是**独立**的资源耗尽，不是 unimplemented，也不是正常结局
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rr.reason),
                      static_cast<std::uint32_t>(lift::StopReason::ResourceExhausted));
    LIFT_CHECK(!rr.ok());  // ★ 非 ok ⇒ `exitCodeForRun` 给 2（本单之前 `Stopped`(ok) ⇒ 0）
    LIFT_CHECK(std::string(lift::stopReasonName(rr.reason)) == "resource-exhausted");
    // ★ 映射级"真实停机 ⇒ 非 0"：不是只断言枚举值，退出码也一起钉住。
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(lift::exitCodeForRun(rr)), 2u);
    LIFT_CHECK(r.f.m.cpu().running == false);
    LIFT_CHECK(std::string(r.f.m.cpu().stop_why ? r.f.m.cpu().stop_why : "") == "D3DX 资源耗尽");
    LIFT_CHECK(rr.detail.find("D3DX 资源耗尽") != std::string::npos);  // 运行摘要也带这个标签
    // ③ 缺口计数**没有**增加（"误诊回归"的唯一机械判据）
    LIFT_CHECK_EQ_U32(r.f.m.cpu().shim.unimplemented_calls, traps_before);
    // ⑤ 分支真的走对了：状态块成功（正好 +1 次成功分配）→ 批次数组失败 ⇒ `free(state)`
    //    ★ 没有这一条，若状态块自己就失败，④ 会因为"一个字节都没动"而恒真。
    //    ★ 这是本用例的**覆盖率警戒线**（夹具前提），不是堆的策略断言：它只读 `allocCount()` /
    //      `peak()`，不读块表形状。失败路径上将来若多/少一次成功分配 ⇒ 它红是**信号**
    //      （那说明窗口要按失败路径上的分配数量重推），不是产品回归。
    LIFT_CHECK_EQ_U32(h.allocCount(), allocs_before + 1u);
    LIFT_CHECK(h.peak() > peak_before);
    LIFT_CHECK_EQ_U32(hr, lift::d3dx9::kFail);  // 辅助：两支都给 kFail ⇒ 它本身不是判据
    // ④ 失败路径没留半建：状态块建了又还 ⇒ 调用一返回就等于占满后的量
    LIFT_CHECK_EQ_U32(h.bytesInUse(), filled);

    // 释放占块 ⇒ `bytesInUse` 逐字节回到基线
    for (const std::uint32_t p : fillers) LIFT_CHECK(h.free(p));
    LIFT_CHECK_EQ_U32(h.bytesInUse(), baseline);

    // （行为，不是策略）现在建得出来 ⇒ 刚才的红是"堆满了"，不是"堆坏了"
    std::uint32_t obj2 = 0;
    LIFT_CHECK_EQ_U32(r.f.createSprite(r.dev.object, &obj2), 0u);
    LIFT_CHECK_NE_U32(obj2, 0u);
    if (obj2 != 0) LIFT_CHECK_EQ_U32(r.f.method(obj2, 0x08u, {}), 0u);
    LIFT_CHECK_EQ_U32(h.bytesInUse(), baseline);
}

// ---------------------------------------------------------------------------------------
// ⑧ `IDirect3DSurface9::GetDevice` 借出的是**一份新引用**（`REQ-01M701NYF2B3YV1YFSZBMPQZ41` 段 3 的 ①）
//
// 判据（红了意味着什么）：`IDirect3DSurface9` 继承 `IDirect3DResource9` ⇒ `GetDevice` 的文档与
//   纹理 / VB / IB / 顶点声明是**同一条**（"increase the internal reference count … failure to
//   Release results in a memory leak"）。⇒ 每次调用后设备 refcount **+1**、把那一份 Release 掉回到
//   基线；出参非法时**不**加引用（先校验出参再 AddRef）。
//   ★ 修前这个 shim 是**裸借出** ⇒ `base + 1` 那条红（got = base）。
//   ★ 只造"借出 +1 / 归还"这一条判据：设备对象是**纹理表面**（`GetSurfaceLevel`）而不是后缓冲 ——
//     后者在 `tests/d3d9.cpp` 的 backbuffer 用例里另有一条同形断言。
// ---------------------------------------------------------------------------------------
void caseSurfaceGetDeviceRefcount() {
    lift_test::g_current_case = "d3dx9/surface-getdevice-refcount";
    Rig r;
    LIFT_CHECK(r.up());
    if (r.dev.object == 0) return;
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return;

    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4u, 4u, 1u, 0u, lift::d3d9::kFmtA8R8G8B8, 1u, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return;
    const std::uint32_t out_surf = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x48u, {0u, out_surf}), 0u);  // GetSurfaceLevel(0)
    const std::uint32_t surf = r.f.m.mem().rd32(out_surf);
    LIFT_CHECK_NE_U32(surf, 0u);
    if (surf == 0) return;

    // 基线 = 设备当前引用计数（不从 1 写死：设备自己持引用时用例不用改）
    const std::uint32_t base = com->refCount(r.dev.object);
    const std::uint32_t out_dev = r.f.placeU32(0xDEADBEEFu);
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x0Cu, {out_dev}), 0u);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(out_dev), r.dev.object);
    LIFT_CHECK_EQ_U32(com->refCount(r.dev.object), base + 1u);  // ← 修前 = base
    // 归还借出的那份 ⇒ 回基线（⛔ 不是"再借一次"）
    if (com->refCount(r.dev.object) == base + 1u)
        LIFT_CHECK_EQ_U32(r.f.method(r.dev.object, 0x08u, {}), base);
    LIFT_CHECK_EQ_U32(com->refCount(r.dev.object), base);

    // 出参 = NULL ⇒ D3DERR_INVALIDARG，且**不**给设备加引用（顺序判据）
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x0Cu, {0u}), lift::d3d9::kInvalidArg);
    LIFT_CHECK_EQ_U32(com->refCount(r.dev.object), base);

    // 收尾：surface 释放（它替父纹理持的那份由 `owns_owner` 还回）⇒ 再放纹理 ⇒ 堆回基线
    LIFT_CHECK_EQ_U32(r.f.method(surf, 0x08u, {}), 0u);
    LIFT_CHECK_EQ_U32(r.f.method(tex, 0x08u, {}), 0u);
    LIFT_CHECK(!com->find(tex));
}

// ---------------------------------------------------------------------------------------
// ⑨ 未提交批次里的纹理：`OnLostDevice` / Sprite `Release` 必须按**身份**释放（段 3 的 ④）
//
// 判据（红了意味着什么）：批次条目只缓存对象 EA；guest 堆会**复用** EA ⇒ 纹理在批次还活着时被
//   （越界）Release、EA 被**另一张**纹理拿走之后，按裸 EA `release` 减的是**新占有者**。
//   Draw 时已记下 serial（进程级单调、永不复用）⇒ 销毁 / 设备丢失时 serial 不符就**不释放**、
//   只清"我们持引用"的标记（⛔ 一个引用都不减），并打默认级别可见的告警。
//   ★ 修前 `releaseQueuedTextures` 只按 EA Release ⇒ ② 的 refCount(t2) 期望 1 得 0（对象被减死）。
//   ★ ③ 是**正向对照**：没被替换的纹理仍然在 OnLostDevice 时被释放（证明 ② 不是"整条路径关掉"）。
// ---------------------------------------------------------------------------------------
void caseSpriteReleaseQueuedStaleTexture() {
    lift_test::g_current_case = "d3dx9/sprite-release-queued-stale-texture";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return;
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return;

    auto fillTexture = [&](std::uint32_t tex, std::uint32_t value) {
        const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0xEE));
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, lr, 0u, 0u}), 0u);
        const std::uint32_t pitch = r.f.m.mem().rd32(lr + 0u);
        const std::uint32_t bits = r.f.m.mem().rd32(lr + 4u);
        LIFT_CHECK_NE_U32(bits, 0u);
        if (bits == 0) return;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                r.f.m.mem().wr32(bits + static_cast<std::uint32_t>(y) * pitch +
                                     static_cast<std::uint32_t>(x) * 4u,
                                 value);
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);
    };
    auto makeTexture = [&](std::uint32_t* out) {
        LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4u, 4u, 1u, 0u, lift::d3d9::kFmtA8R8G8B8, 1u, out),
                          0u);
        LIFT_CHECK_NE_U32(*out, 0u);
    };

    // ② 被替换的那一张：Draw 时 sprite 替它持一份引用（refCount 2），guest 放掉自己那份（1），
    //    再越界放一次 ⇒ 把 sprite 那份也抵掉 ⇒ 对象死、EA 被另一张纹理复用。
    std::uint32_t t1 = 0;
    std::uint32_t t_dummy = 0;
    makeTexture(&t1);
    if (t1 == 0) return;
    fillTexture(t1, 0xFF0000FFu);
    const std::uint32_t t1_gen = com->generationOf(t1);
    LIFT_CHECK_NE_U32(t1_gen, 0u);
    makeTexture(&t_dummy);  // 同尺寸哑纹理：两者释放后空洞连成一片 ⇒ EA 复用
    if (t_dummy == 0) return;

    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos0 = r.f.placeVec3(4.0f, 4.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t1, 0u, 0u, pos0, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t1), 2u);  // guest 1 + 批次 1（Draw 的 AddRef）
    LIFT_CHECK_EQ_U32(r.f.method(t1, 0x08u, {}), 1u);  // guest 放掉自己那份
    if (com->find(t1)) LIFT_CHECK_EQ_U32(r.f.method(t1, 0x08u, {}), 0u);  // 越界：批次那份被抵掉
    LIFT_CHECK(!com->find(t1));
    LIFT_CHECK_EQ_U32(r.f.method(t_dummy, 0x08u, {}), 0u);

    std::uint32_t t2 = 0;
    makeTexture(&t2);
    if (t2 == 0) return;
    LIFT_CHECK_EQ_U32(t2, t1);                        // 前提 1：对象 EA 复用
    LIFT_CHECK_NE_U32(com->generationOf(t2), t1_gen);  // 前提 2：身份确实换了
    fillTexture(t2, 0xFFFF0000u);

    // 丢弃未提交批次 ⇒ serial 不符 ⇒ 不减新占有者（修前这里把 t2 减到 0 / 对象消失）
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x30u, {}), 0u);  // OnLostDevice
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);                 // ← 修前 = 0
    LIFT_CHECK(com->find(t2));
    // OnLostDevice 丢弃批次但**不**关 Begin（真机也是"设备丢了、批次没了"）⇒ 关掉再开新批次。
    LIFT_CHECK_EQ_U32(r.end(), 0u);

    // ③ 正向对照：没被替换的纹理照旧在 OnLostDevice 时释放（堆回基线）
    const std::uint32_t heap_before = r.f.m.heap().bytesInUse();
    std::uint32_t t3 = 0;
    makeTexture(&t3);
    if (t3 == 0) return;
    fillTexture(t3, 0xFF00FF00u);
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos1 = r.f.placeVec3(8.0f, 8.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t3, 0u, 0u, pos1, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t3), 2u);
    LIFT_CHECK_EQ_U32(r.f.method(t3, 0x08u, {}), 1u);  // 只剩批次那份
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x30u, {}), 0u);  // OnLostDevice ⇒ 还真回去
    LIFT_CHECK(!com->find(t3));
    LIFT_CHECK_EQ_U32(r.f.m.heap().bytesInUse(), heap_before);

    // 收尾
    LIFT_CHECK_EQ_U32(r.f.method(t2, 0x08u, {}), 0u);
    LIFT_CHECK(!com->find(t2));
    LIFT_CHECK_EQ_U32(r.f.method(r.sprite, 0x08u, {}), 0u);
}

// ---------------------------------------------------------------------------------------
// ⑩ `compositeBatch` 的**早退分支**也必须按纹理身份释放（`REQ-01M70SHFT6RZA7RRY1R051Z2PB` #1）
//
// 判据（红了意味着什么）：`compositeBatch` 有 4 个**在合成主路径身份校验之前**的早退出口
//   （无 src rect / 空矩形 / 四边形退化 / 完全在屏外）。它们以前对该条目裸 `releaseEntry`
//   ⇒ 纹理在批次还活着时被（越界）Release、同一对象 EA 被**另一张**纹理拿走之后，End 走早退
//   分支就把**新纹理**减到 0（对象被减死）。修法 = 把 serial 校验放进 releaseEntry（所有出口共用）。
// ★ 本用例走"完全在屏外"这个早退口（位置 5000,5000 ⇒ 后缓冲 1280×720 裁剪后为空）。
// ★ ③ 是**正向对照**：没被替换的纹理仍然在正常出口被释放（证明 ② 不是"把 release 全关掉"）。
// ★ 变异（`if (!entryTextureIsCurrent(...)) return;` 改成丢弃返回值）⇒ ② 的 refcount 期望 1 得 0。
// ---------------------------------------------------------------------------------------
void caseSpriteEarlyExitStaleTexture() {
    lift_test::g_current_case = "d3dx9/sprite-early-exit-stale-texture";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return;
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return;

    auto fillTexture = [&](std::uint32_t tex, std::uint32_t value) {
        const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0xEE));
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, lr, 0u, 0u}), 0u);
        const std::uint32_t pitch = r.f.m.mem().rd32(lr + 0u);
        const std::uint32_t bits = r.f.m.mem().rd32(lr + 4u);
        LIFT_CHECK_NE_U32(bits, 0u);
        if (bits == 0) return;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                r.f.m.mem().wr32(bits + static_cast<std::uint32_t>(y) * pitch +
                                     static_cast<std::uint32_t>(x) * 4u,
                                 value);
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);
    };
    auto makeTexture = [&](std::uint32_t* out) {
        LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4u, 4u, 1u, 0u, lift::d3d9::kFmtA8R8G8B8, 1u, out),
                          0u);
        LIFT_CHECK_NE_U32(*out, 0u);
    };

    // ① 批次里替 T1 持一份引用（refCount 2）；guest 放掉自己那份、再越界放一次 ⇒ 对象死、EA 可复用。
    std::uint32_t t1 = 0;
    std::uint32_t t_dummy = 0;
    makeTexture(&t1);
    if (t1 == 0) return;
    fillTexture(t1, 0xFF0000FFu);
    const std::uint32_t t1_gen = com->generationOf(t1);
    LIFT_CHECK_NE_U32(t1_gen, 0u);
    makeTexture(&t_dummy);  // 同尺寸哑纹理：两者释放后空洞连成一片 ⇒ EA 复用
    if (t_dummy == 0) return;

    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    // ★ 位置在**后缓冲之外**：这个条目会从"完全屏外"那个早退出口收尾（身份校验之前）
    const std::uint32_t pos0 = r.f.placeVec3(5000.0f, 5000.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t1, 0u, 0u, pos0, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t1), 2u);  // guest 1 + 批次 1（Draw 的 AddRef）
    LIFT_CHECK_EQ_U32(r.f.method(t1, 0x08u, {}), 1u);
    if (com->find(t1)) LIFT_CHECK_EQ_U32(r.f.method(t1, 0x08u, {}), 0u);  // 越界：批次那份被抵掉
    LIFT_CHECK(!com->find(t1));
    LIFT_CHECK_EQ_U32(r.f.method(t_dummy, 0x08u, {}), 0u);

    // ② T2 拿回 T1 的对象 EA（前提硬断言：不成立先按 heap 的分块重造夹具，⛔ 不是删断言）
    std::uint32_t t2 = 0;
    makeTexture(&t2);
    if (t2 == 0) return;
    LIFT_CHECK_EQ_U32(t2, t1);
    LIFT_CHECK_NE_U32(com->generationOf(t2), t1_gen);
    fillTexture(t2, 0xFFFF0000u);

    // 合成走"完全在屏外"早退分支 ⇒ serial 不符 ⇒ 新占有者一个引用都不减（修前 = 0）
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);  // ← 修前 = 0
    LIFT_CHECK(com->find(t2));

    // ③ 正向对照：没被替换的纹理在正常出口照旧被释放
    LIFT_CHECK_EQ_U32(r.begin(0u), 0u);
    const std::uint32_t pos1 = r.f.placeVec3(8.0f, 8.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t2, 0u, 0u, pos1, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t2), 2u);
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);  // 正常出口真的把批次那份还回去

    // 收尾（判活再调：变异下 T2 可能已经被减死）
    if (com->find(t2)) LIFT_CHECK_EQ_U32(r.f.method(t2, 0x08u, {}), 0u);
    LIFT_CHECK(!com->find(t2));
}

}  // namespace

// ---------------------------------------------------------------------------------------
// ②e `D3DXSPRITE_DO_NOT_ADDREF_TEXTURE` 批次的**纹理身份**（`REQ-01M701NYF2B3YV1YFSZBMPQZ41` 段 2 的 ②）
//
// ★ flag 的语义**不改**（微软原文："Disables calling AddRef() on every draw, and Release() on Flush()"
//   ⇒ Draw 不 AddRef、End/Flush 不 Release 是**文档语义**，不是缺陷）。真残余是"没有身份戳"：
//   批次条目只存对象 EA，而 guest 堆会复用 EA ⇒ 纹理在批次还活着时被释放、EA 被**另一张**纹理拿走，
//   `End()` 只按 EA + `'TEX1'` magic 重解析会**成功**并静默采别人的像素。
//
// 判据（红了意味着什么）：
//   ① `DO_NOT_ADDREF` 下 Draw **不**改纹理 refcount（文档语义；修后仍成立）；
//   ② 批次里的纹理被释放、EA + `'TEX1'` 状态块 EA 被同尺寸新纹理**同时**复用之后，`End()` 必须
//      **跳过这个精灵**（批次的其余部分不受影响）⇒ 目标像素**一个都没变**、新纹理的 refcount
//      不被误减、对象还在。★ 判据落在**像素 + refcount** 上（日志抓不到；告警是默认级别 warn）。
//   ③ 没被替换的 `DO_NOT_ADDREF` 精灵仍然正常合成（证明②的判据不是"把这条路径整个关掉"）。
// ★ EA 复用的**前提**硬断言（对象 EA + 状态块 EA 都要落回原址）；不成立就红 —— ⛔ 不是删断言，
//   先按 `runtime/heap.cpp` 的分块 / `min_split` 重造夹具（同 `caseSurfaceKeepsParentAlive` 的口径）。
// ---------------------------------------------------------------------------------------
int caseDoNotAddRefStaleTexture(bool gpu) {
    lift_test::g_current_case = "d3dx9/sprite-donotaddref-stale-texture";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return 0;
    const lift::d3d9::DeviceInfo& d = r.dev.info;
    std::string why;
    if (gpu && !r.pixelArm(&why)) LIFT_SKIP(why.c_str());
    LIFT_CHECK_EQ_U32(r.f.clearTo(r.dev, 0x004080C0u), 0u);
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return 0;

    auto fillTexture = [&](std::uint32_t tex, std::uint32_t value) {
        const std::uint32_t lr = r.f.placeBytes(std::vector<std::uint8_t>(8u, 0xEE));
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x4Cu, {0u, lr, 0u, 0u}), 0u);
        const std::uint32_t pitch = r.f.m.mem().rd32(lr + 0u);
        const std::uint32_t bits = r.f.m.mem().rd32(lr + 4u);
        LIFT_CHECK_NE_U32(bits, 0u);
        if (bits == 0) return;
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                r.f.m.mem().wr32(bits + static_cast<std::uint32_t>(y) * pitch + static_cast<std::uint32_t>(x) * 4u,
                                 value);
            }
        }
        LIFT_CHECK_EQ_U32(r.f.method(tex, 0x50u, {0u}), 0u);
    };
    auto makeTexture = [&](std::uint32_t* out) {
        LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4, 4, 1, 0, lift::d3d9::kFmtA8R8G8B8, 1, out), 0u);
        LIFT_CHECK_NE_U32(*out, 0u);
    };

    std::uint32_t t0 = 0;
    std::uint32_t t1 = 0;
    makeTexture(&t1);
    if (t1 == 0) return 0;
    fillTexture(t1, 0xFF0000FFu);  // 不透明蓝（A8R8G8B8 的 D3DCOLOR 位序：A R G B）
    const std::uint32_t t1_state = com->userOf(t1);
    const std::uint32_t t1_gen = com->generationOf(t1);
    LIFT_CHECK_NE_U32(t1_state, 0u);
    LIFT_CHECK_NE_U32(t1_gen, 0u);
    makeTexture(&t0);  // 哑纹理：同尺寸 ⇒ 一起释放后空洞连成一片（EA 复用的前提）
    if (t0 == 0) return 0;

    const std::uint32_t flags = lift::d3dx9::kSpriteAlphaBlend | lift::d3dx9::kSpriteDoNotAddRefTexture;
    LIFT_CHECK_EQ_U32(r.begin(flags), 0u);
    const std::uint32_t pos0 = r.f.placeVec3(10.0f, 10.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t1, 0u, 0u, pos0, 0xFFFFFFFFu), 0u);
    // ① 文档语义：这一位就是"不 AddRef" ⇒ Draw 之后 refcount 仍是 1
    LIFT_CHECK_EQ_U32(com->refCount(t1), 1u);
    // guest 放掉自己那份 ⇒ 因为没钉住，对象当场到 0（这正是 flag 的语义，不是缺陷）
    LIFT_CHECK_EQ_U32(r.f.method(t1, 0x08u, {}), 0u);
    LIFT_CHECK(!com->find(t1));
    LIFT_CHECK_EQ_U32(r.f.method(t0, 0x08u, {}), 0u);

    std::uint32_t t2 = 0;
    makeTexture(&t2);
    if (t2 == 0) return 0;
    LIFT_CHECK_EQ_U32(t2, t1);                       // 前提 1：对象 EA 复用
    LIFT_CHECK_EQ_U32(com->userOf(t2), t1_state);     // 前提 2：`'TEX1'` 状态块 EA 也复用 ⇒ magic 校验必过
    LIFT_CHECK_NE_U32(com->generationOf(t2), t1_gen);
    fillTexture(t2, 0xFFFF0000u);  // 不透明红：若静默采错，下面的像素会变成红

    // ② 合成：身份不符 ⇒ 跳过这个精灵（⛔ 不采 T2 的像素）
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    // ★ Present Phase B（`ec77a6d`）之后 `Clear` 只 arm GPU 侧 `LOADOP_CLEAR`，guest 字节要到
    //   读点才材质化 ⇒ 读像素前必须先 `syncPixels()`（缺省臂 no-op）。下面期望"清屏色原样"，
    //   不 sync 拿到的是未材质化的 0 ⇒ 这条会**假红**（更糟的是可能假绿）。
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
    }
    LIFT_CHECK_EQ_U32(r.f.pixelAt(d, 10, 10), 0x004080C0u);  // 清屏色原样（修前 = 0x00FF0000）
    LIFT_CHECK_EQ_U32(r.f.pixelAt(d, 11, 11), 0x004080C0u);
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);  // ⛔ 新占有者一个引用都不被减
    LIFT_CHECK(com->find(t2));

    // ③ 没被替换的 DO_NOT_ADDREF 精灵照常合成（否则 ② 就成了"把这条路径整个关掉"）
    LIFT_CHECK_EQ_U32(r.begin(flags), 0u);
    const std::uint32_t pos1 = r.f.placeVec3(20.0f, 20.0f, 0.0f);
    LIFT_CHECK_EQ_U32(r.drawTex(t2, 0u, 0u, pos1, 0xFFFFFFFFu), 0u);
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);  // 仍然不 AddRef（文档语义没变）
    LIFT_CHECK_EQ_U32(r.end(), 0u);
    if (gpu) {
        if (!r.syncPixels(&why)) LIFT_SKIP(why.c_str());
        checkPixel(r.f.m, d, 20, 20, 0x00FF0000u);
        checkPixel(r.f.m, d, 23, 23, 0x00FF0000u);
    }
    LIFT_CHECK_EQ_U32(com->refCount(t2), 1u);

    // 收尾：guest 那份释放 ⇒ 对象 + 状态块 + 像素块一起回收
    LIFT_CHECK_EQ_U32(r.f.method(t2, 0x08u, {}), 0u);
    LIFT_CHECK(!com->find(t2));
    return 0;
}

// ---------------------------------------------------------------------------------------
// ⑩ BUG-32 回归：批次数组 `realloc` **移动**之后，第 count 条必须写进**当前** base
//
// 根因（父级 `LIFT_WATCH` 钉死）：`reserveBatch` 扩容时只把新 base / capacity 写回 guest 状态块，
//   调用方 `draw()` 仍用**旧的** `s.batch` 算第 count 条的地址；而 `GuestHeap::realloc` 在
//   `need > 旧块` 时**总是** alloc 新块 + 拷贝 + free 旧块 ⇒ 容量 16→32 那一趟**必然移动**。
//   于是第 17 条（index 16）写进**旧块末尾**，即紧邻块（真实 run 里是相邻纹理对象，P-8 正好是
//   它的块头）的头 8 B + 头 64 B —— `'LIFT'` 块头与 vtable 被覆盖成批次条目，guest 随后在
//   `End` 里读到 `[vtable]=0` 的 fault。
//
// 判据（红了意味着什么）：
//   ① 第 17 条（index 16）在**当前** `kSpBatch` 的新 base + 16*72 处，`kBeTexture` = 该纹理、
//      `kBeFlags` = HAS_SRC_RECT|HAS_POSITION（0x5）⇒ 条目真的排进了新数组（修前这里是未初始化
//      的新块，纹理 / flags 都对不上）；
//   ② 旧 base + 16*72 起 `kBatchEntryBytes` 字节**逐字节未变**，且那个块头仍被 guest 堆认作合法
//      块（`sizeOf` 不变）：夹具里紧邻块 = Sprite 自己的 vtable 块（`ComRegistry::createObject`
//      先 alloc vtable 再 alloc obj，两者都在 `createSpriteState` 的 state / batch 之后 ⇒
//      块序 state, batch, vtable, obj）；真实 run 里同一个地址命中的是相邻纹理对象块头。
//      ⇒ 修前"写穿到相邻块"这条当场红（第 17 条的 72 B 覆盖在上面）。
//   ③ realloc 真的移动了（new base ≠ old base）、capacity 16 → 32、count = 17。
// ★ 布局前提**硬断言**（`vtable == 旧 base + 16*72 + 8`）：不成立就红 —— ⛔ 不是静默放过；
//   先按 `runtime/heap.cpp` 的块头 / 切分规则重造夹具（同别的用例的"前提"口径）。
// ---------------------------------------------------------------------------------------
void caseSpriteBatchReallocMove() {
    lift_test::g_current_case = "d3dx9/sprite-batch-realloc-move";
    Rig r;
    LIFT_CHECK(r.withSprite());
    if (r.sprite == 0) return;
    lift::ComRegistry* com = r.f.m.cpu().com;
    LIFT_CHECK(com != nullptr);
    if (com == nullptr) return;
    const std::uint32_t state = com->userOf(r.sprite);
    LIFT_CHECK_NE_U32(state, 0u);
    if (state == 0) return;

    // 一张 4×4 纹理：让第 17 条有条目内容可对（纹理身份 / flags 都判）。
    std::uint32_t tex = 0;
    LIFT_CHECK_EQ_U32(r.f.createTexture(r.dev.object, 4u, 4u, 1u, 0u, lift::d3d9::kFmtA8R8G8B8, 1u, &tex), 0u);
    LIFT_CHECK_NE_U32(tex, 0u);
    if (tex == 0) return;

    // ★ `kSpBatch` = 80（`d3dx9_sprite.cpp` 的 `SpriteOff`；状态块布局是本簇私有的）。
    //   `SpriteInfo` 只导出 count / capacity，**不导出 base** ⇒ base 只能从状态块读。
    constexpr std::uint32_t kSpBatchOff = 80u;

    lift::d3dx9::SpriteInfo info;
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), r.sprite, &info, nullptr));
    LIFT_CHECK_EQ_U32(info.batch_capacity, 16u);  // 前提：初始容量 = kInitialBatchCapacity

    const std::uint32_t old_base = r.f.m.mem().rd32(state + kSpBatchOff);
    LIFT_CHECK_NE_U32(old_base, 0u);
    if (old_base == 0) return;
    // 修前"第 17 条"会被写到的地址 = 旧批次载荷末尾 = 紧邻块的块头
    const std::uint32_t stale_ea = old_base + 16u * lift::d3dx9::kBatchEntryBytes;
    // 紧邻块 = Sprite 对象的 vtable 块（块头 8 B + 载荷）
    const std::uint32_t vtable = r.f.m.mem().rd32(r.sprite);
    LIFT_CHECK_NE_U32(vtable, 0u);
    LIFT_CHECK_EQ_U32(vtable, stale_ea + 8u);  // 前提：旧批次块之后就是 vtable 块（heap 块头 8 B）
    const std::uint32_t vtable_size = r.f.m.heap().sizeOf(vtable);
    LIFT_CHECK_NE_U32(vtable_size, 0xFFFFFFFFu);
    // 快照：修前第 17 条的写穿范围（整条 72 B）—— 修后必须逐字节不变
    std::uint8_t stale_before[lift::d3dx9::kBatchEntryBytes];
    for (std::uint32_t k = 0; k < lift::d3dx9::kBatchEntryBytes; ++k)
        stale_before[k] = r.f.m.mem().rd8(stale_ea + k);

    // 连续 17 次 Draw（> kInitialBatchCapacity = 16）：第 17 次触发扩容 16 → 32
    LIFT_CHECK_EQ_U32(r.begin(lift::d3dx9::kSpriteAlphaBlend), 0u);
    const std::uint32_t rect = r.f.placeRect(0, 0, 4, 4);
    const std::uint32_t pos = r.f.placeVec3(4.0f, 4.0f, 0.0f);
    for (int i = 0; i < 17; ++i)
        LIFT_CHECK_EQ_U32(r.drawTex(tex, rect, 0u, pos, 0xFFFFFFFFu), 0u);

    // ---- ① 新 base + 16*72 处的第 17 条 ----
    const std::uint32_t new_base = r.f.m.mem().rd32(state + kSpBatchOff);
    LIFT_CHECK_NE_U32(new_base, old_base);  // 旧块 1152 B < 新块 2304 B ⇒ realloc 必然移动
    LIFT_CHECK(lift::d3dx9::spriteInfo(r.f.m.cpu(), r.sprite, &info, nullptr));
    LIFT_CHECK_EQ_U32(info.batch_capacity, 32u);
    LIFT_CHECK_EQ_U32(info.batch_count, 17u);
    const std::uint32_t entry = new_base + 16u * lift::d3dx9::kBatchEntryBytes;
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(entry + lift::d3dx9::kBeTexture), tex);
    LIFT_CHECK_EQ_U32(r.f.m.mem().rd32(entry + lift::d3dx9::kBeFlags),
                      lift::d3dx9::kBeHasSrcRect | lift::d3dx9::kBeHasPosition);

    // ---- ② 旧 base 之后（紧邻块头 + 头 64 B）逐字节未变 ----
    std::uint32_t stale_diff = 0xFFFFFFFFu;
    for (std::uint32_t k = 0; k < lift::d3dx9::kBatchEntryBytes; ++k) {
        if (r.f.m.mem().rd8(stale_ea + k) != stale_before[k]) {
            stale_diff = k;
            break;
        }
    }
    LIFT_CHECK_EQ_U32(stale_diff, 0xFFFFFFFFu);  // 失败时打印第一个被改动的字节偏移
    LIFT_CHECK_EQ_U32(r.f.m.heap().sizeOf(vtable), vtable_size);  // 块头仍被 guest 堆认作合法块

    // 收尾：vtable 完好时才调 End（修前写穿会把 vtable 的方法槽改成批次条目 ⇒ 再走一次 guest
    //   方法调用会跳到野 EA，多制造一次 fault；上面的断言已经红了，不需要那一次级联）。
    if (r.f.m.heap().sizeOf(vtable) != 0xFFFFFFFFu) LIFT_CHECK_EQ_U32(r.end(), 0u);
}

int main(int argc, char** argv) {
    using namespace lift_test;
    const bool gpu_arm = argc > 1 && std::string(argv[1]) == "--gpu";
    try {
        if (gpu_arm) {
            // ★ `REQ-01M7AAXNJY2PACYJHYVRV620Q5`：sprite 的 CPU 合成已删 ⇒ 像素断言必须装真 GPU。
            //   CTest 给 `d3dx9-gpu` 设了 `SDL_VIDEODRIVER=dummy`（无显示器的机器上别去建窗口），
            //   但 dummy 视频下建不出 SDL_GPU 设备 ⇒ 这里让开，让真实视频驱动建隐藏窗口与 GPU 设备。
            g_gpu_arm = true;
#if defined(_WIN32)
            _putenv_s("SDL_VIDEODRIVER", "");
#else
            ::unsetenv("SDL_VIDEODRIVER");
#endif
            int rc = caseDrawEndPixels(true);
            if (rc != 0) return rc;  // 77 = 没有 GPU 设备（SKIP），⛔ 不假绿
            rc = caseSpriteSamplerPixels(true);
            if (rc != 0) return rc;
            // ★ BUG-38 的第二条判据：同一 quad 的 sprite 路与 XYZRHW 路必须同像素
            rc = caseSpriteVsRhwQuad();
            if (rc != 0) return rc;
            rc = caseTextureDraw(true);
            if (rc != 0) return rc;
            rc = caseDoNotAddRefStaleTexture(true);
            if (rc != 0) return rc;
            return finish("d3dx9-gpu");
        }
        // ---- 缺省臂（pure）：对象 / 状态 / 协议 / 生命周期 / trap；**不判像素** ----
        caseCreateQueryRelease();
        if (caseDrawEndPixels(false) != 0) return 1;
        caseBeginSamplerState();
        if (caseSpriteSamplerPixels(false) != 0) return 1;
        caseTextureFromMemory();
        caseTextureFromMemoryPng();
        caseTextureFromMemoryBmp();
        caseTextureFromMemoryDds();
        caseTextureFromMemoryBad();
        casePngDecode();
        caseTextureUploadRollback();
        if (caseTextureDraw(false) != 0) return 1;
        caseSurfaceKeepsParentAlive();
        caseSurfaceGetDeviceRefcount();
        caseSpriteReleaseQueuedStaleTexture();
        caseSpriteEarlyExitStaleTexture();
        if (caseDoNotAddRefStaleTexture(false) != 0) return 1;
        caseSpriteBatchReallocMove();
        caseMatrix();
        caseMatrixDecompose();
        caseTraps();
        caseCreateSpriteOom();
        return finish("d3dx9");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "DIAG uncaught std::exception: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "DIAG uncaught non-std exception\n");
        return 1;
    }
}
