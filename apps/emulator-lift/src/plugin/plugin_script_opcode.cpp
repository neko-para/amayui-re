// emulator-lift · 插件私有脚本 opcode `0x3F2`（`cmd` 自解析）的宿主 shim —— 实现
//
// ★ 合同见 `plugin/plugin_script_opcode.h` 的头注与 `docs/03-emulator/utf8-text-bridge-design.md`。
// ★ 与 `0x3F0` POC 的分工：POC（`plugin/plugin_opcode.cpp`）**原样保留**、继续 patch 自己的表项；
//   本文件只新增 `0x3F2` 的桩 / probe / `cmd` 解析 / 文本绘制。两套状态互相独立。
// ★ 纹理取法沿用 POC（2026-12-07 静态复核）：
//     wrapper = *(Engine + 0x592E8 + 4*slot) → object = *(wrapper + 0x40C)；wrapper == 0 ⇒
//     退回槽数组 *(Engine + 0x5C740 + 4*slot)；两个都 0 / bpp != 32 / 非 32bpp ⇒ 作者错误。
#include "plugin/plugin_script_opcode.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "plugin/plugin_opcode.h"   // kPluginOpcodeTableOffset（与 POC 共用同一个表基址常量）
#include "plugin/plugin_script_operands.h"  // 通用 int / str 操作数取值器
#include "core/engine_marker.h"       // Engine 单例 / 帧记录 / key
#include "core/memory.h"
#include "core/shims.h"
#include "core/x86.h"
#include "host/font.h"        // FontEngine / GlyphMask / HostTextMetrics
#include "win32-obj/d3d9.h"   // TextureInfo / textureInfo / markTextureContentUnknown

namespace lift {
namespace {

// ---------------------------------------------------------------------------------------
// 引擎侧常量（EA 锚；与 POC 同一组，⛔ 不从语料行号推）
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kTextureSlotArrayOffset = 0x0005C740u;                       // 0x422C47
constexpr std::uint32_t kTextureWrapperArrayOffset = 0x0004ED10u + 0x0000A5D8u;      // = 0x592E8
constexpr std::uint32_t kTextureWrapperObjectOffset = 0x0000040Cu;                   // this[259]（sub_48AC40）
// 指令长度槽：`frame + 0x60`（= Engine + 0x5D8F4 + 0x78*cur；派发器 0x41346D..0x413487 读它推进 pc）。
constexpr std::uint32_t kFrameInsnSizeOffset = 0x00000060u;

// `cmd=0` 的 style 位（设计 §2.4）：其它位保留、非 0 ⇒ 作者错误（整条静默 no-op）。
constexpr std::uint32_t kStyleBold = 1u << 0;       // Std face 无粗体档 ⇒ 对 Std 无视觉效果
constexpr std::uint32_t kStyleAmayuiCn = 1u << 1;   // 置 1 ⇒ CP932 + FontFace::Host；置 0 ⇒ UTF-8 + Std
constexpr std::uint32_t kStyleMask = kStyleBold | kStyleAmayuiCn;

// 宿主画法的覆盖率二值门（与 `src/ui/raster.cpp` 的 `kCoverageThreshold` 同值同义）。
constexpr std::uint8_t kCoverageThreshold = 128;

// `cmd` 表在头文件（`kPluginScriptCommands`）—— 汇编器是唯一静态真源，本表是它的镜像。
using CommandDef = PluginScriptCommand;

const CommandDef* findCommand(std::uint32_t cmd) {
    for (const CommandDef& def : kPluginScriptCommands) {
        if (def.cmd == cmd) return &def;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------
// 模块状态（一台宿主一份；CLI 进程单实例，⛔ 不是 guest 可见状态）
// ---------------------------------------------------------------------------------------
enum class HostError : int {
    NoMemory = 0,
    NoFont,
    NoEngine,
    BadFrame,
    BadTable,
    FontMetrics,
    Glyph,
    PixelWrite,
    Count,
};

struct ScriptOpcodeState {
    std::uint32_t stub_ea = 0;
    std::uint32_t engine = 0;
    std::uint32_t table_ea = 0;
    bool installed = false;
    std::uint64_t refills = 0;
    std::uint64_t calls = 0;
    std::uint64_t draws = 0;
    bool logged_patch = false;
    bool logged_refill = false;
    bool checked_std = false;
    bool std_available = false;
    std::uint32_t host_error_mask = 0;
    std::uint64_t host_errors = 0;
    bool logged_std = false;
};
ScriptOpcodeState g;

const char* hostErrorName(HostError k) {
    switch (k) {
        case HostError::NoMemory: return "no-guest-memory";
        case HostError::NoFont: return "no-font-engine";
        case HostError::NoEngine: return "no-engine";
        case HostError::BadFrame: return "bad-frame";
        case HostError::BadTable: return "bad-handler-table";
        case HostError::FontMetrics: return "font-metrics";
        case HostError::Glyph: return "glyph";
        case HostError::PixelWrite: return "pixel-write";
        default: return "?";
    }
}

// 一次性诊断的门（设计 §4 ⑥）：`LIFT_PLUGIN_OPCODE_TRACE=1` 才输出 patch / refill 行。
// ★ 只门控"每次 run 一次"的读数，⛔ 不门控宿主不变量错误（`reportHostError` 总是打第一次）。
bool pluginOpcodeTraceEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("LIFT_PLUGIN_OPCODE_TRACE");
        return v != nullptr && *v != '\0' && !(v[0] == '0' && v[1] == '\0');
    }();
    return enabled;
}

// **宿主不变量故障**：同类只打第一次（设计 §3.4「一次性诊断」）。作者错误⛔ 不走这里（静默 no-op）。
void reportHostError(HostError kind, const char* fmt, ...) {
    ++g.host_errors;
    const int idx = static_cast<int>(kind);
    if (idx < 0 || idx >= static_cast<int>(HostError::Count)) return;
    const std::uint32_t bit = 1u << idx;
    if ((g.host_error_mask & bit) != 0) return;
    g.host_error_mask |= bit;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[plugin-op] ERROR %s: %s（同类只打第一次；累计 host=%llu）\n", hostErrorName(kind), msg,
                 static_cast<unsigned long long>(g.host_errors));
}

// ---------------------------------------------------------------------------------------
// 纹理对象（与 POC 同一判据；失败一律是**作者错误** ⇒ 静默）
// ---------------------------------------------------------------------------------------
bool resolveTextureObject(X86& cpu, std::uint32_t engine, std::uint32_t slot, std::uint32_t* object,
                          std::uint32_t* slot_object_out, std::uint32_t* wrapper_out) {
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) return false;
    const std::uint64_t slot_ea = static_cast<std::uint64_t>(engine) + kTextureSlotArrayOffset + 4ull * slot;
    const std::uint64_t wrapper_ea = static_cast<std::uint64_t>(engine) + kTextureWrapperArrayOffset + 4ull * slot;
    if (slot_ea > 0xFFFFFFFFull || wrapper_ea > 0xFFFFFFFFull) return false;
    if (!mem->committed(static_cast<std::uint32_t>(slot_ea), 4u) ||
        !mem->committed(static_cast<std::uint32_t>(wrapper_ea), 4u)) {
        return false;
    }
    const std::uint32_t slot_object = mem->rd32(static_cast<std::uint32_t>(slot_ea));
    const std::uint32_t wrapper = mem->rd32(static_cast<std::uint32_t>(wrapper_ea));
    std::uint32_t resolved = 0;
    if (wrapper != 0) {
        const std::uint64_t object_ea = static_cast<std::uint64_t>(wrapper) + kTextureWrapperObjectOffset;
        if (object_ea <= 0xFFFFFFFFull && mem->committed(static_cast<std::uint32_t>(object_ea), 4u)) {
            resolved = mem->rd32(static_cast<std::uint32_t>(object_ea));
        }
    }
    if (resolved == 0) resolved = slot_object;  // 槽数组那格只作 fallback（0x1F8 不一定写回）
    *object = resolved;
    *slot_object_out = slot_object;
    *wrapper_out = wrapper;
    return resolved != 0;
}

// ---------------------------------------------------------------------------------------
// 文本绘制：公式逐条照 `src/ui/raster.cpp` 的 `drawText()`（设计 §5）
//   baseline = y + metrics.ascent；ink_x = pen + glyph.origin_x；ink_y = baseline - glyph.origin_y；
//   coverage >= 128 才落笔；pen += advance。像素裁剪到纹理矩形；墨迹 alpha 恒 0xFF。
// ---------------------------------------------------------------------------------------
struct TextDrawStats {
    std::uint64_t ink = 0;  // 实际写进纹理的像素数（S2 的判据）
};

bool drawScriptText(X86& cpu, const d3d9::TextureInfo& tex, const std::u32string& text, int x, int y, int pixel_size,
                    bool bold, FontFace face, std::uint32_t color, TextDrawStats* stats) {
    GuestMemory* mem = cpu.mem;
    FontEngine* fonts = cpu.fonts;
    if (mem == nullptr) {
        reportHostError(HostError::NoMemory, "cpu.mem 为空，无法写纹理像素");
        return false;
    }
    if (fonts == nullptr) {
        reportHostError(HostError::NoFont, "cpu.fonts 为空（宿主字体层没装配）");
        return false;
    }
    HostTextMetrics metrics;
    if (!fonts->metrics(pixel_size, bold, &metrics, face)) {
        reportHostError(HostError::FontMetrics, "FontEngine::metrics(%d, bold=%d) 失败", pixel_size, bold ? 1 : 0);
        return false;
    }
    const int baseline = y + static_cast<int>(metrics.ascent);
    const std::uint32_t ink_color = (color & 0x00FFFFFFu) | 0xFF000000u;
    int pen = x;
    for (const char32_t cp : text) {
        GlyphMask glyph;
        if (!fonts->glyph(cp, pixel_size, bold, &glyph, face)) {
            reportHostError(HostError::Glyph, "FontEngine::glyph(U+%04X, %d) 失败", static_cast<unsigned>(cp),
                            pixel_size);
            return false;
        }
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
                const std::uint64_t addr = static_cast<std::uint64_t>(tex.arena) +
                                           static_cast<std::uint64_t>(py) * tex.pitch +
                                           static_cast<std::uint64_t>(pxi) * 4u;
                if (addr > 0xFFFFFFFFull || !mem->committed(static_cast<std::uint32_t>(addr), 4u)) {
                    reportHostError(HostError::PixelWrite, "像素地址 %llX 不在已提交纹理内存（arena=%08X）",
                                    static_cast<unsigned long long>(addr), tex.arena);
                    return false;
                }
                mem->wr32(static_cast<std::uint32_t>(addr), ink_color);
                ++stats->ink;
            }
        }
        pen += glyph.advance;
    }
    return true;
}

// ---------------------------------------------------------------------------------------
// shim 本体（`cmd` 自解析；一个指令槽用 `cmd` 分发，⛔ 不新增 opcode 号）
// ---------------------------------------------------------------------------------------
void shimPluginScript(X86& cpu, ShimCall& /*call*/) {
    ++g.calls;
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) {
        reportHostError(HostError::NoMemory, "shim 进入时 cpu.mem 为空");
        return;
    }
    // ① Engine：派发器在 0x412841 做 `mov ecx,esi`（ecx = Engine）；单例是同一个值，作兜底。
    std::uint32_t engine = 0;
    if (mem->committed(kEngineSingletonGlobal, 4u)) engine = mem->rd32(kEngineSingletonGlobal);
    if (engine == 0) engine = cpu.ecx();
    if (engine == 0) {
        reportHostError(HostError::NoEngine, "Engine 单例与 ecx 都读不到（ecx=%08X）", cpu.ecx());
        return;
    }
    // ② 帧记录 / 脚本体 / pc / key（宿主不变量；读不到 ⇒ 一次性诊断）。
    const plugin_text::OperandFrame frame = plugin_text::readOperandFrame(*mem, engine);
    if (!frame.ok) {
        reportHostError(HostError::BadFrame, "Engine=%08X 的帧现场读不到（%s）", engine,
                        frame.why != nullptr ? frame.why : "?");
        return;
    }

    // ③ `cmd` 固定为操作数 1、必须是 type 0（设计 §2.0；派发在解析其它参数之前确定）。
    std::uint32_t cmd_type = 0;
    std::uint32_t cmd_raw = 0;
    if (!plugin_text::readOperandSlot(frame, 1, &cmd_type, &cmd_raw)) {
        // I-4：`readOperandFrame` 已保证 `pc` 起的 12 B 已提交 ⇒ 到这里的失败只可能是宿主状态被破坏
        // （pc / 帧记录在两次读之间变化）。这不是作者错误：报一次宿主诊断，⛔ 不静默 no-op。
        reportHostError(HostError::BadFrame, "pc=%08X 的 cmd 槽不可读（帧记录已通过，属宿主不变量故障）", frame.pc);
        return;
    }
    if (cmd_type != 0) {
        return;  // `cmd` 不是立即数 = 损坏 BIN（汇编器不会产出）⇒ 行为不定义（设计 §2.5-3）
    }
    const CommandDef* def = findCommand(cmd_raw);
    if (def == nullptr) {
        return;  // 运行时未知 cmd = 损坏 BIN：⛔ 不承诺 no-op / S3 / pc 推进（设计 §2.5-3）
    }

    // ④ S3：进入该 cmd 的解析器后**立刻**写长度槽（早于参数解析 / 绘制失败）。
    //    `cmd=0` ⇒ 1 + 2*10 = 21 dwords。引擎派发器 0x41346D..0x413487 按它推进 pc。
    const std::uint64_t size_ea = static_cast<std::uint64_t>(frame.frame) + kFrameInsnSizeOffset;
    if (size_ea > 0xFFFFFFFFull || !mem->committed(static_cast<std::uint32_t>(size_ea), 4u)) {
        reportHostError(HostError::BadFrame, "帧记录 %u 的指令长度格（%08X）未提交", frame.cur,
                        static_cast<std::uint32_t>(size_ea));
        return;
    }
    mem->wr32(static_cast<std::uint32_t>(size_ea), 1u + 2u * def->argc);

    if (def->cmd != 0u) return;  // 本轮只装 cmd=0（设计 §2.1 / §8）

    // ⑤ `cmd=0`（draw-text）的 9 个参数：tex · x · y · size · color · style · int0 · int1（int）
    //    再是 text（str）。取数失败 = 作者错误 ⇒ 静默 no-op（S3 已写）。
    std::int32_t values[8] = {};
    for (unsigned i = 0; i < 8; ++i) {
        const plugin_text::IntOperand operand = plugin_text::readIntOperand(frame, /*index=*/2u + i);
        if (!operand.ok) return;
        values[i] = operand.value;
    }
    const std::int32_t tex_slot = values[0];
    const std::int32_t x = values[1];
    const std::int32_t y = values[2];
    const std::int32_t size = values[3];
    const std::int32_t color = values[4];
    const std::int32_t style = values[5];
    const std::int32_t int0 = values[6];
    const std::int32_t int1 = values[7];

    // style 保留位必须 0（设计 §2.4）；非 0 ⇒ 作者错误（静默）。
    if ((static_cast<std::uint32_t>(style) & ~kStyleMask) != 0u) return;
    const bool bold = (static_cast<std::uint32_t>(style) & kStyleBold) != 0u;
    const plugin_text::TextEncoding encoding = (static_cast<std::uint32_t>(style) & kStyleAmayuiCn) != 0u
                                                   ? plugin_text::TextEncoding::Cp932
                                                   : plugin_text::TextEncoding::Utf8;

    const plugin_text::TextOperand text = plugin_text::readTextOperand(frame, /*index=*/10, encoding);
    if (!text.ok) return;

    // ⑥ 文本 → 一行（`%d` 按出现顺序吃 int0 / int1；`%%`；其它 `%` 原样）。参数不足 ⇒ 作者错误。
    //   ★ 只对 type 2（内联文本）做模板；名字 / 记录（type 14/8/5/11）原样输出 —— 见 `buildTextLine`。
    const std::int32_t args[2] = {int0, int1};
    std::u32string line;
    if (!plugin_text::buildTextLine(text, args, 2, &line)) return;

    // ⑦ 纹理：坏槽 / 非 32bpp / 寻址失败都是作者错误 ⇒ 静默 no-op。
    std::uint32_t object = 0;
    std::uint32_t slot_object = 0;
    std::uint32_t wrapper = 0;
    if (tex_slot < 0 ||
        !resolveTextureObject(cpu, engine, static_cast<std::uint32_t>(tex_slot), &object, &slot_object, &wrapper)) {
        return;
    }
    d3d9::TextureInfo tex;
    std::string why;
    if (!d3d9::textureInfo(cpu, object, &tex, &why)) return;
    if (tex.bpp != 32u) return;
    if (tex.arena == 0u || tex.pitch == 0u || tex.width == 0u || tex.height == 0u) return;

    // ⑧ 字体：`style` bit1 只换解释表与 face（字号 / 颜色 / 布局公式对两个 face 相同，设计 §2.4）。
    FontEngine* fonts = cpu.fonts;
    if (fonts == nullptr) {
        reportHostError(HostError::NoFont, "cpu.fonts 为空（宿主字体层没装配）");
        return;
    }
    if (!g.checked_std) {
        g.checked_std = true;
        g.std_available = fonts->fontFileAvailable(/*bold=*/false, FontFace::Std);
        if (!g.std_available && !g.logged_std) {
            g.logged_std = true;
            // 设计 §5：Std 缺失 ⇒ 退回 Host（Amayui CN）继续画，⛔ 不冒充成功；只打一行。
            std::fprintf(stderr,
                         "[font] std face: path=\"%s\" available=0 ⇒ 文本退回 Host（Amayui CN）\n",
                         fontConfig().std_path.c_str());
        }
    }
    const FontFace face = g.std_available ? FontFace::Std : FontFace::Host;

    // 与 `FontEngine::glyph` 的 clamp 同界（1..512）。
    int pixel_size = static_cast<int>(size);
    if (pixel_size < 1) pixel_size = 1;
    if (pixel_size > 512) pixel_size = 512;

    TextDrawStats stats;
    if (!drawScriptText(cpu, tex, line, x, y, pixel_size, bold, face, static_cast<std::uint32_t>(color), &stats)) {
        // S2：写过 ≥1 像素就降级内容版本（即使随后某个字形失败）。
        if (stats.ink > 0u) d3d9::markTextureContentUnknown(cpu, tex.state);
        return;
    }
    if (stats.ink > 0u) {
        d3d9::markTextureContentUnknown(cpu, tex.state);
        ++g.draws;
    }
    // 空文本 / 全空白：不动纹理、不 mark（S1/S2 都无副作用）。
}

}  // namespace

void registerPluginScriptOpcode(ShimRegistry& shims) {
    if (g.stub_ea != 0) return;
    ShimDef* def = shims.addRuntime("plugin-script", "PluginOp", Conv::Stdcall, 0, &shimPluginScript);
    if (def == nullptr) {
        std::fprintf(stderr, "[plugin-op] ERROR register: addRuntime 失败（桩页未配置 / 槽位耗尽）\n");
        return;
    }
    g.stub_ea = def->stub_ea;
}

void pluginScriptOpcodeProbe(X86& cpu) {
    if (g.stub_ea == 0) return;  // 没登记（非 AOT 装配 / addRuntime 失败）
    GuestMemory* mem = cpu.mem;
    if (mem == nullptr) return;

    if (g.installed) {
        // S0：**每块边界**读 + 比较（设计 §6）；被引擎重填 ⇒ 重写 + 计数。
        if (g.table_ea == 0 || !mem->committed(g.table_ea, 4u)) return;
        const std::uint32_t now = mem->rd32(g.table_ea);
        if (now != g.stub_ea) {
            ++g.refills;
            mem->wr32(g.table_ea, g.stub_ea);
            if (!g.logged_refill) {
                g.logged_refill = true;
                if (pluginOpcodeTraceEnabled()) {
                    std::fprintf(stderr,
                                 "[plugin-op] WARN handler table refilled: table=%08X was=%08X ⇒ re-patch to stub=%08X "
                                 "（后续重填只计数，refills=%llu）\n",
                                 g.table_ea, now, g.stub_ea, static_cast<unsigned long long>(g.refills));
                }
            }
        }
        return;
    }

    const std::uint32_t engine = mem->committed(kEngineSingletonGlobal, 4u) ? mem->rd32(kEngineSingletonGlobal) : 0;
    if (engine == 0) return;  // Engine 还没发布（boot 早期 / 退出后）
    const std::uint64_t table64 = static_cast<std::uint64_t>(engine) + kPluginOpcodeTableOffset + 4ull * kPluginScriptOpcode;
    if (table64 > 0xFFFFFFFFull) {
        reportHostError(HostError::BadTable, "handler 表项地址溢出（Engine=%08X）", engine);
        return;
    }
    const std::uint32_t table = static_cast<std::uint32_t>(table64);
    if (!mem->committed(table, 4u)) {
        reportHostError(HostError::BadTable, "handler 表项 %08X 未提交（Engine=%08X）", table, engine);
        return;
    }
    const std::uint32_t old = mem->rd32(table);
    if (old != g.stub_ea) {
        mem->wr32(table, g.stub_ea);
        if (mem->rd32(table) != g.stub_ea) {
            reportHostError(HostError::BadTable, "handler 表项 %08X 写入后回读不一致（stub=%08X）", table, g.stub_ea);
            return;
        }
    }
    g.installed = true;
    g.engine = engine;
    g.table_ea = table;
    if (!g.logged_patch) {
        g.logged_patch = true;
        if (pluginOpcodeTraceEnabled()) {
            std::printf("[plugin-op] handler table patched engine=%08X table=%08X old=%08X new=%08X opcode=3F2\n",
                        engine, table, old, g.stub_ea);
        }
    }
}

}  // namespace lift
