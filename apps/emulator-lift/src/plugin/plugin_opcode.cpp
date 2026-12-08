// emulator-lift · 插件私有脚本 opcode 0x3F0 的宿主 shim（POC）—— 实现
//
// ★ 链路与判据见 `plugin/plugin_opcode.h` 的头注；本文件只做三件事：
//   ① `registerPluginTextOpcode`：`addRuntime("plugin-script","TextUtf8",Stdcall,0,shim)`
//      —— 桩 EA 由注册表发号（⛔ 不写字面量）。
//   ② `pluginTextOpcodeProbe`：把 `*(Engine + 0xA509C + 4*0x3F0)` 从引擎原值换成桩 EA（惰性、一次），
//      之后只每 4096 个块边界抽检一次（被重填 ⇒ 响亮 warn + 重写；POC 折中，报告里写明）。
//   ③ shim 本体：从 guest 现场取 Engine / pc / 4 个操作数 → 找纹理对象 → 把**固定 UTF-8 文本**
//      （含 `龘` U+9F98）用宿主 `FontEngine::glyph` + `raster.cpp` 的公式画进去 → 内容版本降级。
//
// ★ 纹理对象的取法（2026-12-07 静态复核，见 poc-report.md）：
//   `0x1F8`（sub_422C20）会把 `Engine + 0x5C740 + 4*id` 清 0，但**不一定**把新对象写回去；
//   更可靠的是 CTextureManager 的 wrapper：
//     manager = Engine + 0x4ED10
//     wrapper = *(manager + 0xA5D8 + 4*id) = *(Engine + 0x592E8 + 4*id)
//     object  = *(wrapper + 0x40C)                （sub_48AC40 的 this[259]）
//   ⇒ 先走 wrapper；slot 数组那格只作**旁证**打印（可能为 0），两个都失败才报错。
//
// ★ 文本是**固定** UTF-8 字节（本轮唯一允许的固定输入）：不含 ENC、不从 BIN / arena 取。
//   `龘` = U+9F98 = `E9 BE 98`（3 字节 UTF-8）；宿主 Amayui CN / Bold 有它的字形（gid 46042）。
#include "plugin/plugin_opcode.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/engine_marker.h"  // kEngineSingletonGlobal / kEngineCurOffset / kEngineFrameBase / kFrameStride
#include "core/memory.h"
#include "core/shims.h"
#include "core/x86.h"
#include "host/font.h"      // FontEngine / GlyphMask / HostTextMetrics
#include "win32-obj/d3d9.h"  // TextureInfo / textureInfo / markTextureContentUnknown

namespace lift {
namespace {

// ---------------------------------------------------------------------------------------
// 引擎侧常量（全部带 EA 锚；⛔ 不从语料行号推）
// ---------------------------------------------------------------------------------------
// `.lst` 0x412841/0x412843：`mov ecx,esi` / `mov edx,[esi+eax*4+0A509Ch]` ⇒ ecx = Engine。
constexpr std::uint32_t kTextureSlotArrayOffset = 0x0005C740u;  // `[esi+edi*4+5C740h]`（0x422C47）
// CTextureManager = Engine + 0x4ED10（0x422C9D `lea ecx,[esi+4ED10h]`）；wrapper 数组在 +0xA5D8。
constexpr std::uint32_t kTextureWrapperArrayOffset = 0x0004ED10u + 0x0000A5D8u;  // = 0x592E8
constexpr std::uint32_t kTextureWrapperObjectOffset = 0x0000040Cu;               // this[259]（sub_48AC40）
// 脚本帧记录：`pc = *(Engine + 0x5D898 + 0x78*cur)`（0x412825；0x5D898 = frame_base 0x5D894 + 4）。
constexpr std::uint32_t kEnginePcOffset = kEngineFrameBase + kFramePcOffset;
// ★ **指令长度字段**（handler 契约，不是可选优化）：派发器在 handler 返回后执行
//   0x41346D..0x413487：`size = *(Engine + 0x5D8F4 + 0x78*cur)`；`pc += size*4`。
//   ⇒ **每个 handler 自己写这一格**（0x422C31 的 0x1F8 写 9、0x422E91 的 0x1FB 写 0x11）。
//   ⛔ 我们的私有 opcode 也必须写，否则 pc 会按**上一条指令**的长度前进 ⇒ 下一条派发读错位（实测
//   会落 guest 的「このコマンドはサポートされていません」）。1 + 2*argc = 9 dwords = 36 B。
constexpr std::uint32_t kEngineInsnSizeOffset = kEngineFrameBase + 0x00000060u;  // = 0x5D8F4
// 操作数（引擎 `sub_41BF50`，EA 0x41BF50）：第 n 个（1 基）type 在 pc+8n-4、raw 在 pc+8n。
constexpr int kOperandCount = 4;  // 本轮私有 ABI：1=纹理槽、2=x、3=y、4=像素字号
constexpr std::uint32_t kInsnDwords = 1u + 2u * static_cast<std::uint32_t>(kOperandCount);  // 9

// 固定文本（UTF-8 字节显式写出：`天結 龘 UTF-8 POC`；⛔ 不依赖源文件编码）。
constexpr char kFixedText[] = "\xE5\xA4\xA9\xE7\xB5\x90 \xE9\xBE\x98 UTF-8 POC";

// 宿主画法的覆盖率二值门（与 `src/ui/raster.cpp` 的 `kCoverageThreshold` 同值同义）。
constexpr std::uint8_t kCoverageThreshold = 128;
constexpr std::uint32_t kInkColor = 0xFFFFFFFFu;  // 不透明白（A8R8G8B8）
// ★ 主 face = **标准字体**（`FontFace::Std`）：本构建的 `LIFT_STD_FONT_PATH` =
//   `corpus/assets/fonts/SarasaGothicSC/SarasaGothicSC-Regular.ttf`（更纱黑体 SC = Amayui CN 的基字体）。
//   用户 2026-12-07 口径：插件 / UI 绘制缺省就是 Std；Amayui CN（`Host`）只服务游戏文本。
//   ⛔ 不要改回 `Host`。Std 不可用时 `FontEngine` 会兜底退回 Host —— 那是兜底，不是正常路径（见下）。
constexpr FontFace kTextFace = FontFace::Std;

// ---------------------------------------------------------------------------------------
// 模块状态（POC：一台宿主一份；CLI 进程单实例，⛔ 这不是 guest 可见状态）
// ---------------------------------------------------------------------------------------
struct PluginOpcodeState {
    std::uint32_t stub_ea = 0;       // addRuntime 发号的桩 EA（0 = 还没登记）
    std::uint32_t engine = 0;        // 第一次 patch 时的 Engine
    std::uint32_t table_ea = 0;      // Engine + 0xA509C + 4*opcode
    bool installed = false;          // 表项已经写成桩 EA
    std::uint64_t blocks_since_check = 0;
    std::uint64_t refills = 0;       // 表项被引擎重填的次数（POC 抽检）
    std::uint64_t calls = 0;         // shim 被调用的次数
    std::uint64_t draws = 0;         // 成功画进纹理的次数
    std::uint64_t error_count = 0;
    bool logged_hit = false;
    bool logged_draw = false;
    bool logged_repeat = false;
    bool dumped = false;
    bool checked_std = false;    // 是否已经检查过 `FontFace::Std` 的可用性
    bool std_available = false;  // `Std` 文件在场且可解析（false ⇒ FontEngine 会退回 Host）
    std::uint32_t seen_error_mask = 0;
};
PluginOpcodeState g;

enum class PErr : int {
    NoMemory = 0,
    NoFont,
    NoEngine,
    BadCur,
    BadPc,
    BadOperand,
    EmptySlot,
    NoWrapper,
    NoObject,
    TexInfo,
    UnsupportedBpp,
    BadRect,
    FontMetrics,
    Glyph,
    PixelWrite,
    Count,
};

const char* errName(PErr k) {
    switch (k) {
        case PErr::NoMemory: return "no-guest-memory";
        case PErr::NoFont: return "no-font-engine";
        case PErr::NoEngine: return "no-engine";
        case PErr::BadCur: return "bad-cur";
        case PErr::BadPc: return "bad-pc";
        case PErr::BadOperand: return "bad-operand";
        case PErr::EmptySlot: return "empty-slot";
        case PErr::NoWrapper: return "no-texture-wrapper";
        case PErr::NoObject: return "no-texture-object";
        case PErr::TexInfo: return "texture-info";
        case PErr::UnsupportedBpp: return "unsupported-bpp";
        case PErr::BadRect: return "bad-rect";
        case PErr::FontMetrics: return "font-metrics";
        case PErr::Glyph: return "glyph";
        case PErr::PixelWrite: return "pixel-write";
        default: return "?";
    }
}

// 失败路径：**同类只打第一次** + 累计计数（⛔ 不逐帧刷屏，但也⛔ 不静默）。
void reportError(PErr kind, const char* fmt, ...) {
    ++g.error_count;
    const int idx = static_cast<int>(kind);
    if (idx < 0 || idx >= static_cast<int>(PErr::Count)) return;
    const std::uint32_t bit = 1u << idx;
    if ((g.seen_error_mask & bit) != 0) return;
    g.seen_error_mask |= bit;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[plugin-opcode] ERROR %s: %s（同类只打第一次；累计 error=%llu）\n", errName(kind),
                 msg, static_cast<unsigned long long>(g.error_count));
}

// UTF-8 → 码位。与 `src/ui/raster.cpp` 的匿名 `nextCodepoint` **同一条规则**（非法 ⇒ U+FFFD，
// 前进 1 字节；截断 ⇒ 前进 1 字节）。这里能解 4 字节；本轮文本的 `龘` 是 3 字节。
char32_t nextCodepoint(const char* s, std::size_t len, std::size_t* i) {
    const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(s[at]); };
    const unsigned char c0 = byte(*i);
    if (c0 < 0x80) {
        ++*i;
        return c0;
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
        ++*i;
        return 0xFFFDu;
    }
    if (*i + static_cast<std::size_t>(extra) >= len) {
        ++*i;
        return 0xFFFDu;
    }
    for (int k = 1; k <= extra; ++k) {
        const unsigned char c = byte(*i + static_cast<std::size_t>(k));
        if ((c & 0xC0) != 0x80) {
            ++*i;
            return 0xFFFDu;
        }
        cp = (cp << 6) | (c & 0x3Fu);
    }
    *i += static_cast<std::size_t>(extra) + 1u;
    return cp;
}

// 把固定文本画进纹理：公式逐条照 `src/ui/raster.cpp` 的 `drawText()`：
//   baseline = origin_y + metrics.ascent；ink_x = pen + glyph.origin_x；
//   ink_y = baseline - glyph.origin_y；coverage[at] >= 128 才画；pen += glyph.advance。
struct TextDrawStats {
    std::uint32_t glyphs = 0;
    std::uint32_t missing = 0;  // 宿主 `glyphFallbackStats().notdefs` 的增量（缺字 ⇒ 不是 0）
    std::uint64_t ink = 0;      // 实际写进纹理的像素数
};

bool drawFixedText(X86& cpu, const d3d9::TextureInfo& tex, int x, int y, int size, TextDrawStats* stats) {
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) {
        reportError(PErr::NoMemory, "cpu.mem 为空，无法写纹理像素");
        return false;
    }
    FontEngine* fonts = cpu.fonts;
    if (fonts == nullptr) {
        reportError(PErr::NoFont, "cpu.fonts 为空（宿主字体层没装配）");
        return false;
    }
    // ★ 标准字体（`FontFace::Std` = Sarasa Gothic SC = Amayui CN 的基字体）的可用性：只查一次。
    //   `fontFileAvailable(Std)` == false ⇒ `FontEngine` 会**兜底退回 Host（Amayui CN）** ——
    //   那是兜底、不是正常路径，所以这里响亮 warn 一行（不冒充成功）。
    if (!g.checked_std) {
        g.checked_std = true;
        g.std_available = fonts->fontFileAvailable(/*bold=*/false, kTextFace);
        if (!g.std_available) {
            std::fprintf(stderr,
                         "[plugin-opcode] WARN face=Std 不可用（std-font=\"%s\"）⇒ FontEngine 会兜底退回 "
                         "Host（Amayui CN）；本轮不是正常字体路径\n",
                         fontConfig().std_path.c_str());
        }
    }
    if (tex.arena == 0 || tex.pitch == 0 || tex.width == 0 || tex.height == 0) {
        reportError(PErr::BadRect, "纹理 arena=%08X pitch=%u %ux%u（无法寻址）", tex.arena, tex.pitch, tex.width,
                    tex.height);
        return false;
    }
    if (size < 1) {
        reportError(PErr::BadRect, "像素字号 %d < 1", size);
        return false;
    }
    // 与 `FontEngine::glyph` 的 clamp 同界（1..512）；超界不猜。
    const int px = size > 512 ? 512 : size;

    HostTextMetrics metrics;
    if (!fonts->metrics(px, /*bold=*/false, &metrics, kTextFace)) {
        reportError(PErr::FontMetrics, "FontEngine::metrics(%d, face=Std) 失败（标准字体不可用？）", px);
        return false;
    }
    const FontEngine::GlyphFallbackStats before = fonts->glyphFallbackStats();

    const int baseline = y + static_cast<int>(metrics.ascent);
    int pen = x;
    const std::size_t text_len = sizeof(kFixedText) - 1u;  // 不含结尾 NUL
    std::size_t i = 0;
    while (i < text_len) {
        const char32_t cp = nextCodepoint(kFixedText, text_len, &i);
        GlyphMask glyph;
        if (!fonts->glyph(cp, px, /*bold=*/false, &glyph, kTextFace)) {
            reportError(PErr::Glyph, "FontEngine::glyph(U+%04X, %d, face=Std) 失败（字体后端不可用）",
                        static_cast<unsigned>(cp), px);
            return false;
        }
        ++stats->glyphs;
        const int ink_x = pen + glyph.origin_x;
        const int ink_y = baseline - glyph.origin_y;
        for (int gy = 0; gy < glyph.black_box_y; ++gy) {
            const int py = ink_y + gy;
            if (py < 0 || py >= static_cast<int>(tex.height)) continue;
            for (int gx = 0; gx < glyph.black_box_x; ++gx) {
                const std::size_t at = static_cast<std::size_t>(gy) * static_cast<std::size_t>(glyph.black_box_x) +
                                       static_cast<std::size_t>(gx);
                if (at >= glyph.coverage.size()) continue;
                if (glyph.coverage[at] < kCoverageThreshold) continue;
                const int pxi = ink_x + gx;
                if (pxi < 0 || pxi >= static_cast<int>(tex.width)) continue;
                const std::uint32_t addr = tex.arena + static_cast<std::uint32_t>(py) * tex.pitch +
                                           static_cast<std::uint32_t>(pxi) * 4u;
                if (!mem->committed(addr, 4u)) {
                    reportError(PErr::PixelWrite, "像素地址 %08X 未提交（arena=%08X %ux%u pitch=%u）", addr,
                                tex.arena, tex.width, tex.height, tex.pitch);
                    return false;
                }
                mem->wr32(addr, kInkColor);
                ++stats->ink;
            }
        }
        pen += glyph.advance;
    }
    const FontEngine::GlyphFallbackStats after = fonts->glyphFallbackStats();
    stats->missing = static_cast<std::uint32_t>(after.notdefs - before.notdefs);
    return true;
}

// ---------------------------------------------------------------------------------------
// 纹理像素读回 / dump（**诊断**：证明"文字真的落在纹理里"，不依赖 0x1FB 的消费路径）
// ---------------------------------------------------------------------------------------
struct TextureReadback {
    std::uint64_t fill = 0;   // == 0xFF101820（面板底色）
    std::uint64_t white = 0;  // == 0xFFFFFFFF（文字墨迹）
    int min_x = -1, min_y = -1, max_x = -1, max_y = -1;
};

void readbackTexture(X86& cpu, const d3d9::TextureInfo& tex, TextureReadback* out) {
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) return;
    for (std::uint32_t y = 0; y < tex.height; ++y) {
        for (std::uint32_t x = 0; x < tex.width; ++x) {
            const std::uint32_t addr = tex.arena + y * tex.pitch + x * 4u;
            if (!mem->committed(addr, 4u)) continue;
            const std::uint32_t px = mem->rd32(addr);
            if (px == kInkColor) {
                ++out->white;
                if (out->min_x < 0) { out->min_x = out->max_x = static_cast<int>(x); out->min_y = out->max_y = static_cast<int>(y); }
                if (static_cast<int>(x) < out->min_x) out->min_x = static_cast<int>(x);
                if (static_cast<int>(y) < out->min_y) out->min_y = static_cast<int>(y);
                if (static_cast<int>(x) > out->max_x) out->max_x = static_cast<int>(x);
                if (static_cast<int>(y) > out->max_y) out->max_y = static_cast<int>(y);
            } else if (px == 0xFF101820u) {
                ++out->fill;
            }
        }
    }
}

// 24bpp BMP（底向上；行 4 字节对齐）。`LIFT_PLUGIN_OPCODE_TEXDUMP=<path>` 才写（默认关）。
bool dumpTextureBmp(const char* path, X86& cpu, const d3d9::TextureInfo& tex) {
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) return false;
    const std::uint32_t w = tex.width, h = tex.height;
    const std::uint32_t row_bytes = w * 3u;
    const std::uint32_t pad = (4u - (row_bytes & 3u)) & 3u;
    const std::uint32_t stride = row_bytes + pad;
    const std::uint32_t data_bytes = stride * h;
    std::FILE* f = std::fopen(path, "wb");
    if (f == nullptr) return false;
    std::uint8_t hdr[54] = {};
    hdr[0] = 'B';
    hdr[1] = 'M';
    const auto put32 = [&hdr](int off, std::uint32_t v) {
        hdr[off] = static_cast<std::uint8_t>(v & 0xffu);
        hdr[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
        hdr[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
        hdr[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
    };
    put32(2, 54u + data_bytes);
    put32(10, 54u);
    put32(14, 40u);
    put32(18, w);
    put32(22, h);
    hdr[26] = 1;   // planes
    hdr[28] = 24;  // bpp
    put32(34, data_bytes);
    std::fwrite(hdr, 1, sizeof(hdr), f);
    std::vector<std::uint8_t> row(stride, 0u);
    for (int y = static_cast<int>(h) - 1; y >= 0; --y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t addr = tex.arena + static_cast<std::uint32_t>(y) * tex.pitch + x * 4u;
            const std::uint32_t px = mem->committed(addr, 4u) ? mem->rd32(addr) : 0u;
            row[x * 3u + 0u] = static_cast<std::uint8_t>(px & 0xffu);         // B
            row[x * 3u + 1u] = static_cast<std::uint8_t>((px >> 8) & 0xffu);  // G
            row[x * 3u + 2u] = static_cast<std::uint8_t>((px >> 16) & 0xffu); // R
        }
        std::fwrite(row.data(), 1, stride, f);
    }
    std::fclose(f);
    return true;
}

// ---------------------------------------------------------------------------------------
// shim 本体
// ---------------------------------------------------------------------------------------
void shimPluginTextUtf8(X86& cpu, ShimCall& /*call*/) {
    ++g.calls;
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) {
        reportError(PErr::NoMemory, "shim 进入时 cpu.mem 为空");
        return;
    }
    // ① Engine：dispatch 前 `mov ecx,esi`（0x412841）⇒ ecx = Engine；esi 是同一个值，作旁证。
    std::uint32_t engine = cpu.ecx();
    if (engine == 0) engine = cpu.esi();
    if (engine == 0) {
        reportError(PErr::NoEngine, "cpu.ecx / cpu.esi 都不是 Engine（ecx=%08X esi=%08X）", cpu.ecx(), cpu.esi());
        return;
    }
    // ② pc = *(Engine + 0x5D898 + 0x78*cur)；cur 越界 / pc 不可读 ⇒ 报错、不猜。
    if (!mem->committed(engine + kEngineCurOffset, 4u)) {
        reportError(PErr::BadPc, "Engine=%08X 的 cur 格未提交", engine);
        return;
    }
    const std::uint32_t cur = mem->rd32(engine + kEngineCurOffset);
    if (cur >= kFrameCount) {
        reportError(PErr::BadCur, "cur=%u 越界（帧记录数 %u）", cur, kFrameCount);
        return;
    }
    const std::uint32_t pc_field = engine + kEnginePcOffset + kFrameStride * cur;
    if (!mem->committed(pc_field, 4u)) {
        reportError(PErr::BadPc, "帧记录 %u 的 pc 格未提交（Engine=%08X）", cur, engine);
        return;
    }
    const std::uint32_t pc = mem->rd32(pc_field);
    if (pc == 0 || !mem->committed(pc, 4u + 8u * kOperandCount)) {
        reportError(PErr::BadPc, "pc=%08X 不可读（cur=%u）", pc, cur);
        return;
    }
    // ★ 先写**指令长度**（9 dwords），再读操作数：即使后面某条失败路径提前 return（空槽 / bpp 不支持 /
    //   字体不可用…），引擎也必须按 9 dwords 前进 —— 否则 pc 会错位、下一条派发落 guest 的
    //   「このコマンドはサポートされていません」。这一格是 handler 契约（见上面的常量注释）。
    const std::uint32_t size_field = engine + kEngineInsnSizeOffset + kFrameStride * cur;
    if (!mem->committed(size_field, 4u)) {
        reportError(PErr::BadCur, "帧记录 %u 的指令长度格（%08X）未提交", cur, size_field);
        return;
    }
    mem->wr32(size_field, kInsnDwords);

    // ③ 4 个操作数：type 在 pc+8n-4、raw 在 pc+8n。本轮私有 ABI 只接受 type == 0（立即数）。
    std::uint32_t types[kOperandCount] = {};
    std::uint32_t raws[kOperandCount] = {};
    bool all_type0 = true;
    for (int n = 1; n <= kOperandCount; ++n) {
        types[n - 1] = mem->rd32(pc + 8u * static_cast<std::uint32_t>(n) - 4u);
        raws[n - 1] = mem->rd32(pc + 8u * static_cast<std::uint32_t>(n));
        if (types[n - 1] != 0) all_type0 = false;
    }
    if (!g.logged_hit) {
        g.logged_hit = true;
        // M1 判据：一次就能看见 engine / pc / 4 个操作数（含 type）—— 证明派发与参数读取。
        std::printf(
            "[plugin-opcode] hit #1 engine=%08X cur=%u pc=%08X ops=(%u,%08X)(%u,%08X)(%u,%08X)(%u,%08X)\n",
            engine, cur, pc, types[0], raws[0], types[1], raws[1], types[2], raws[2], types[3], raws[3]);
    }
    if (!all_type0) {
        reportError(PErr::BadOperand, "操作数不是全 type 0（%u,%08X)(%u,%08X)(%u,%08X)(%u,%08X)", types[0],
                    raws[0], types[1], raws[1], types[2], raws[2], types[3], raws[3]);
        return;
    }

    // ④ 纹理对象：先走 CTextureManager wrapper，再退回槽数组（旁证打印；两个都失败才报错）。
    const std::uint32_t slot = raws[0];
    if (!mem->committed(engine + kTextureSlotArrayOffset + 4u * slot, 4u) ||
        !mem->committed(engine + kTextureWrapperArrayOffset + 4u * slot, 4u)) {
        reportError(PErr::EmptySlot, "纹理槽 0x%X 的槽数组 / wrapper 格不可读（Engine=%08X）", slot, engine);
        return;
    }
    const std::uint32_t slot_object = mem->rd32(engine + kTextureSlotArrayOffset + 4u * slot);
    const std::uint32_t wrapper = mem->rd32(engine + kTextureWrapperArrayOffset + 4u * slot);
    std::uint32_t object = 0;
    if (wrapper != 0 && mem->committed(wrapper + kTextureWrapperObjectOffset, 4u)) {
        object = mem->rd32(wrapper + kTextureWrapperObjectOffset);
    }
    if (wrapper == 0) {
        reportError(PErr::NoWrapper, "纹理槽 0x%X 的 CTextureManager wrapper 为 0（slot 数组=%08X）", slot,
                    slot_object);
    }
    if (object == 0) object = slot_object;  // 旁证路径：槽数组那格（可能为 0，所以只作 fallback）
    if (object == 0) {
        reportError(PErr::NoObject, "纹理槽 0x%X 没有可用的 IDirect3DTexture9 对象（wrapper=%08X slot=%08X）", slot,
                    wrapper, slot_object);
        return;
    }

    d3d9::TextureInfo tex;
    std::string why;
    if (!d3d9::textureInfo(cpu, object, &tex, &why)) {
        reportError(PErr::TexInfo, "textureInfo(obj=%08X) 失败：%s（wrapper=%08X slot=%08X）", object, why.c_str(),
                    wrapper, slot_object);
        return;
    }
    if (tex.bpp != 32u) {
        reportError(PErr::UnsupportedBpp, "纹理槽 0x%X obj=%08X bpp=%u（本轮只支持 32bpp）", slot, object, tex.bpp);
        return;
    }

    // ⑤ 画固定文本（x/y/size 来自操作数；越界像素在 drawFixedText 里被夹掉）。
    TextDrawStats stats;
    const int x = static_cast<int>(raws[1]);
    const int y = static_cast<int>(raws[2]);
    const int size = static_cast<int>(raws[3]);
    if (!drawFixedText(cpu, tex, x, y, size, &stats)) return;

    // ⑥ 宿主直写了像素 ⇒ 内容版本降级为"未知"（否则 GPU 后端可能继续用旧版本）。
    d3d9::markTextureContentUnknown(cpu, tex.state);
    ++g.draws;

    // ★ 一次性读回（诊断）：直接从 guest 像素数"底色 / 白墨迹 / 墨迹 bbox"——它证明文字**真的在纹理里**，
    //   ⛔ 不依赖 0x1FB 的消费路径（本轮实测该路径没把面板画上屏，见 poc-report.md）。
    //   `LIFT_PLUGIN_OPCODE_TEXDUMP=<path>` 再额外把这张纹理写成 24bpp BMP（默认不写）。
    if (!g.dumped) {
        g.dumped = true;
        TextureReadback rb;
        readbackTexture(cpu, tex, &rb);
        std::printf(
            "[plugin-opcode] texture-readback fill=%llu white=%llu white-bbox=(%d,%d)-(%d,%d)\n",
            static_cast<unsigned long long>(rb.fill), static_cast<unsigned long long>(rb.white), rb.min_x,
            rb.min_y, rb.max_x, rb.max_y);
        const char* dump = std::getenv("LIFT_PLUGIN_OPCODE_TEXDUMP");
        if (dump != nullptr && *dump != '\0') {
            if (dumpTextureBmp(dump, cpu, tex)) {
                std::printf("[plugin-opcode] texture-dump \"%s\" %ux%u\n", dump, tex.width, tex.height);
            } else {
                reportError(PErr::PixelWrite, "写纹理 dump 失败：%s", dump);
            }
        }
    }

    if (!g.logged_draw) {
        g.logged_draw = true;
        std::printf(
            "[plugin-opcode] draw slot=0x%X obj=%08X wrapper=%08X slotarr=%08X tex=%ux%u bpp=%u glyphs=%u "
            "missing=%u ink=%llu text_bytes=%zu face=Std std-font=\"%s\" std-available=%d\n",
            slot, object, wrapper, slot_object, tex.width, tex.height, tex.bpp, stats.glyphs, stats.missing,
            static_cast<unsigned long long>(stats.ink), sizeof(kFixedText) - 1u, fontConfig().std_path.c_str(),
            g.std_available ? 1 : 0);
    } else if (!g.logged_repeat && g.draws >= 2) {
        // 第二次成功 = "这条链路每帧都在跑"的**一次性**证据（⛔ 不逐帧刷）。
        g.logged_repeat = true;
        std::printf("[plugin-opcode] draw repeat ok slot=0x%X draws=%llu ink=%llu\n", slot,
                    static_cast<unsigned long long>(g.draws), static_cast<unsigned long long>(stats.ink));
    }
    if (stats.missing != 0) {
        reportError(PErr::Glyph, "固定文本里有 %u 个字形缺字（宿主文字体与后备都没有）", stats.missing);
    }
}

}  // namespace

void registerPluginTextOpcode(ShimRegistry& shims) {
    if (g.stub_ea != 0) return;
    ShimDef* def = shims.addRuntime("plugin-script", "TextUtf8", Conv::Stdcall, 0, &shimPluginTextUtf8);
    if (def == nullptr) {
        std::fprintf(stderr, "[plugin-opcode] ERROR register: addRuntime 失败（桩页未配置 / 槽位耗尽）\n");
        return;
    }
    g.stub_ea = def->stub_ea;
}

void pluginTextOpcodeProbe(X86& cpu) {
    if (g.stub_ea == 0) return;  // 没登记（非 AOT 装配 / addRuntime 失败）
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) return;

    if (g.installed) {
        // 已装：常态只付一次 bool。每 4096 个块边界抽检一次表项是否被引擎重填（POC 折中）。
        ++g.blocks_since_check;
        if (g.blocks_since_check < 4096u) return;
        g.blocks_since_check = 0;
        if (g.table_ea == 0 || !mem->committed(g.table_ea, 4u)) return;
        const std::uint32_t now = mem->rd32(g.table_ea);
        if (now != g.stub_ea) {
            ++g.refills;
            mem->wr32(g.table_ea, g.stub_ea);
            // ★ POC 口径：被重填就**响亮 warn + 重写**。生产口径应是"响亮失败"（见 poc-report.md）。
            std::fprintf(stderr,
                         "[plugin-opcode] WARN handler table refilled: table=%08X was=%08X ⇒ re-patch to stub=%08X "
                         "(refills=%llu)\n",
                         g.table_ea, now, g.stub_ea, static_cast<unsigned long long>(g.refills));
        }
        return;
    }

    const std::uint32_t engine = mem->rd32(kEngineSingletonGlobal);
    if (engine == 0) return;  // Engine 还没发布（boot 早期 / 退出后）
    const std::uint32_t table = engine + kPluginOpcodeTableOffset + 4u * kPluginTextOpcode;
    if (!mem->committed(table, 4u)) {
        reportError(PErr::BadPc, "handler 表项 %08X 未提交（Engine=%08X）", table, engine);
        return;
    }
    const std::uint32_t old = mem->rd32(table);
    if (old != g.stub_ea) {
        mem->wr32(table, g.stub_ea);
        if (mem->rd32(table) != g.stub_ea) {
            reportError(PErr::BadPc, "handler 表项 %08X 写入后回读不一致（stub=%08X）", table, g.stub_ea);
            return;
        }
    }
    g.installed = true;
    g.engine = engine;
    g.table_ea = table;
    g.blocks_since_check = 0;
    std::printf("[plugin-opcode] handler table patched engine=%08X table=%08X old=%08X new=%08X\n", engine,
                table, old, g.stub_ea);
}

}  // namespace lift
