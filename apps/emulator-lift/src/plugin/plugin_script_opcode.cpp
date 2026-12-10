// emulator-lift · 插件私有脚本 opcode `0x3F2`（`cmd` 自解析）的宿主 shim —— 实现
//
// ★ 合同见 `plugin/plugin_script_opcode.h` 的头注与 `docs/03-emulator/utf8-text-bridge-design.md`。
// ★ 表项的写入**只发生在** `lift_plugin_opcode_init`（生成物在 `0x4BB412` 的一次性调用点）；
//   派发路径上没有任何探测 / 没有每块边界的 guest 读（2026-12-09 用户裁决）。
// ★ 纹理取法（2026-12-07 静态复核）：
//     wrapper = *(Engine + 0x592E8 + 4*slot) → object = *(wrapper + 0x40C)；wrapper == 0 ⇒
//     退回槽数组 *(Engine + 0x5C740 + 4*slot)；两个都 0 / bpp != 32 / 非 32bpp ⇒ 作者错误。
#include "plugin/plugin_script_opcode.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/plugin_opcode_ea.h"             // 安装点 EA / 重填目标 / 默认 handler（唯一真源）
#include "plugin/plugin_script_opcode_install.h"  // 表项安装器（纯函数；测试也用它）
#include "plugin/plugin_script_operands.h"  // 通用 int / str 操作数取值器
#include "plugin/plugin_script_format.h"    // `cmd=1`：模板 → UTF-8 → local string 记录写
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

// `cmd=0` 的 `style` 位 / face 选择：唯一定义在 `plugin/plugin_script_opcode.h`
// （`kStyleBold` / `kStyleAmayuiCn` / `kStyleMask` / `fontFaceForStyle`），此处不再重复定义。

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
    NoStub,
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
    // ★ 一次性安装的 latch（生成物只在 `0x4BB412` 发一条 call；这里再兜一层 ⇒ 重复调用是 no-op）。
    bool init_done = false;
    std::uint64_t calls = 0;
    std::uint64_t draws = 0;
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
        case HostError::NoStub: return "no-plugin-stub";
        case HostError::BadFrame: return "bad-frame";
        case HostError::BadTable: return "bad-handler-table";
        case HostError::FontMetrics: return "font-metrics";
        case HostError::Glyph: return "glyph";
        case HostError::PixelWrite: return "pixel-write";
        default: return "?";
    }
}

// 一次性诊断的门（设计 §4 ⑥）：`LIFT_PLUGIN_OPCODE_TRACE=1` 才输出**安装成功**那行（带 `old=`）。
// ★ 只门控"每次 run 一次"的读数，⛔ 不门控宿主不变量错误（`reportHostError` 总是打第一次）。
//   ★ 安装失败 / `old` 不是默认 handler 一律**无条件**出声（见 `lift_plugin_opcode_init`）。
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
// 渲染一条 `cmd=0 draw-text-legacy` / `cmd=2 draw-text` —— **唯一一套**渲染路径
//   `legacy_template = true`  ⇒ cmd0 旧语义（**逐字节不变**）：第 8/9 操作数 = int0/int1，
//                                type 2 的文本走 `%d` 模板（`buildTextLine`）。
//   `legacy_template = false` ⇒ cmd2：第 8/9 操作数是保留位（调用方已校验为 0），
//                                `line = text.text` —— ⛔ 不做模板。
//   编码（`style` bit1）/ face（`fontFaceForStyle`）/ 布局公式（`drawScriptText`）两者逐项相同。
// ---------------------------------------------------------------------------------------
void renderText(X86& cpu, const plugin_text::OperandFrame& frame, bool legacy_template) {
    // ⑤ `tex · x · y · size · color · style · int0/int1`（操作数 2..9，全是 int）。
    //    取数失败 = 作者错误 ⇒ 静默 no-op（S3 已由调用方写）。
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

    // style 保留位必须 0（设计 §2.4）；非 0 ⇒ 作者错误（静默）。
    if ((static_cast<std::uint32_t>(style) & ~kStyleMask) != 0u) return;
    const bool bold = (static_cast<std::uint32_t>(style) & kStyleBold) != 0u;
    const plugin_text::TextEncoding encoding = (static_cast<std::uint32_t>(style) & kStyleAmayuiCn) != 0u
                                                   ? plugin_text::TextEncoding::Cp932
                                                   : plugin_text::TextEncoding::Utf8;

    const plugin_text::TextOperand text = plugin_text::readTextOperand(frame, /*index=*/10, encoding);
    if (!text.ok) return;

    // ⑥ 文本 → 一行。只有 cmd0（legacy）做 `%d` 模板（`%d` 按出现顺序吃 int0 / int1；`%%`；其它 `%`
    //   原样；参数不足 ⇒ 作者错误）；cmd2 **不做模板**（`line = text.text`，记录里的 `%d` 是字面字符）。
    std::u32string line;
    if (legacy_template) {
        const std::int32_t args[2] = {values[6], values[7]};
        if (!plugin_text::buildTextLine(text, args, 2, &line)) return;
    } else {
        line = text.text;
    }

    // ⑦ 纹理：坏槽 / 非 32bpp / 寻址失败都是作者错误 ⇒ 静默 no-op。
    std::uint32_t object = 0;
    std::uint32_t slot_object = 0;
    std::uint32_t wrapper = 0;
    if (tex_slot < 0 ||
        !resolveTextureObject(cpu, frame.engine, static_cast<std::uint32_t>(tex_slot), &object, &slot_object,
                              &wrapper)) {
        return;
    }
    d3d9::TextureInfo tex;
    std::string why;
    if (!d3d9::textureInfo(cpu, object, &tex, &why)) return;
    if (tex.bpp != 32u) return;
    if (tex.arena == 0u || tex.pitch == 0u || tex.width == 0u || tex.height == 0u) return;

    // ⑧ 字体：`style` bit1 决定**解释表 + face**（字号 / 颜色 / 布局公式对两个 face 相同，设计 §2.4）；
    //   Std 的可用性**只影响 bit1=0 的行**（缺 Std 才退回 Host）。
    FontEngine* fonts = cpu.fonts;
    if (fonts == nullptr) {
        reportHostError(HostError::NoFont, "cpu.fonts 为空（宿主字体层没装配）");
        return;
    }
    // 一次性探测 / latch：只对 bit1=0（本来要 Std）的第一次调用生效 —— 只画名字行（bit1=1）的 run
    // 既不需要查 Std，也不该打那条误导性的 `available=0`。
    if ((static_cast<std::uint32_t>(style) & kStyleAmayuiCn) == 0u && !g.checked_std) {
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
    const FontFace face = fontFaceForStyle(static_cast<std::uint32_t>(style), g.std_available);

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
    //    三个 cmd 的 `argc` 都是 10 ⇒ 1 + 2*10 = 21 dwords。引擎派发器 0x41346D..0x413487 按它推进 pc。
    const std::uint64_t size_ea = static_cast<std::uint64_t>(frame.frame) + kFrameInsnSizeOffset;
    if (size_ea > 0xFFFFFFFFull || !mem->committed(static_cast<std::uint32_t>(size_ea), 4u)) {
        reportHostError(HostError::BadFrame, "帧记录 %u 的指令长度格（%08X）未提交", frame.cur,
                        static_cast<std::uint32_t>(size_ea));
        return;
    }
    mem->wr32(static_cast<std::uint32_t>(size_ea), 1u + 2u * def->argc);

    // ⑤ 按 `cmd` 分发（S3 已在上面写；三个 cmd 的长度都是 21 dwords）。
    if (def->cmd == kPluginCmdFormat) {
        // `cmd=1 format-text`：保留位 r0..r4（操作数 5..9）必须 0；`%d` 参数 = int0/int1（操作数 3/4）。
        // 取数失败 / 保留位非 0 = 作者错误 ⇒ 静默 no-op。
        for (unsigned i = 5; i <= 9; ++i) {
            const plugin_text::IntOperand r = plugin_text::readIntOperand(frame, i);
            if (!r.ok || r.value != 0) return;
        }
        const plugin_text::IntOperand int0 = plugin_text::readIntOperand(frame, /*index=*/3u);
        const plugin_text::IntOperand int1 = plugin_text::readIntOperand(frame, /*index=*/4u);
        if (!int0.ok || !int1.ok) return;
        if (cpu.heap == nullptr) {
            // `cpu.heap` 空 = 宿主状态故障（不是作者错误）：报一次、不写（设计 §3.4 / §6 S4）。
            reportHostError(HostError::NoMemory, "cpu.heap 为空，cmd=1 format-text 无法写 local string 记录");
            return;
        }
        const std::int32_t args[2] = {int0.value, int1.value};
        (void)plugin_text::formatTextToRecord(frame, args, 2, *mem, *cpu.heap);
        return;
    }
    if (def->cmd == kPluginCmdDraw) {
        // `cmd=2 draw-text`：第 8/9 操作数（r0/r1）是保留位，必须 0；非 0 = 作者错误 ⇒ 静默 no-op。
        for (unsigned i = 0; i < 2; ++i) {
            const plugin_text::IntOperand r = plugin_text::readIntOperand(frame, /*index=*/8u + i);
            if (!r.ok || r.value != 0) return;
        }
        renderText(cpu, frame, /*legacy_template=*/false);
        return;
    }
    // `cmd=0 draw-text-legacy`：**逐字节冻结**的旧路径（含 `%d` 模板）。
    renderText(cpu, frame, /*legacy_template=*/true);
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

// 安装入口的实现体（内部链接：状态 `g` 与错误面都留在本 TU；只有文件尾的 `extern "C"` 是指定名）。
namespace {

void lift_plugin_opcode_init_impl(void* cpu_ptr) {
    // ★ 一次性：生成物只在 `0x4BB412` 发一条 call；latch 让"万一被调第二次"变成 no-op
    //   （⛔ 不是"每块边界探测"的残余 —— 派发路径上没有任何调用者）。
    if (g.init_done) return;
    g.init_done = true;

    X86* cpu = static_cast<X86*>(cpu_ptr);
    if (cpu == nullptr || cpu->mem == nullptr) {
        reportHostError(HostError::NoMemory, "lift_plugin_opcode_init: cpu / cpu->mem 为空（安装点 @%08X）",
                        lift::aot::kPluginOpcodeInitEa);
        return;
    }
    GuestMemory* mem = cpu->mem;
    const std::uint32_t engine =
        mem->committed(kEngineSingletonGlobal, 4u) ? mem->rd32(kEngineSingletonGlobal) : 0;
    const PluginOpcodeInstallResult r = installScriptOpcodeEntry(*mem, engine, g.stub_ea);
    switch (r.status) {
        case PluginOpcodeInstallStatus::Ok:
            break;
        case PluginOpcodeInstallStatus::NoStub:
            reportHostError(HostError::NoStub,
                            "lift_plugin_opcode_init @%08X: 桩 EA 未发号（registerPluginScriptOpcode 没跑？）",
                            lift::aot::kPluginOpcodeInitEa);
            return;
        case PluginOpcodeInstallStatus::NoEngine:
            reportHostError(HostError::NoEngine,
                            "lift_plugin_opcode_init @%08X: Engine 单例（%08X）还没发布 ⇒ 装不了",
                            lift::aot::kPluginOpcodeInitEa, kEngineSingletonGlobal);
            return;
        case PluginOpcodeInstallStatus::BadTable:
            reportHostError(HostError::BadTable,
                            "lift_plugin_opcode_init @%08X: 表项 %08X 不可用（Engine=%08X / 溢出或未提交）",
                            lift::aot::kPluginOpcodeInitEa, r.table, engine);
            return;
        case PluginOpcodeInstallStatus::WriteMismatch:
            reportHostError(HostError::BadTable,
                            "lift_plugin_opcode_init @%08X: 表项 %08X 写入后回读不一致（stub=%08X）",
                            lift::aot::kPluginOpcodeInitEa, r.table, g.stub_ea);
            return;
    }
    g.engine = r.engine;
    g.table_ea = r.table;
    // ★ `old` 是"装前那一格到底是什么"的**证据**：正常路径下安装点在 `sub_417800` 重填**之后**
    //   ⇒ 那一格应当已回到默认 handler `0x418E30`。不是它 ⇒ 安装点被提前（会被重填覆盖）或 PE 变了。
    //   ⛔ 不静默：无条件打一行（整 run 最多一次；缺省档也因此只在**异常**时多一行）。
    if (r.wrote && r.old != lift::aot::kPluginOpcodeDefaultHandlerEa) {
        std::fprintf(stderr,
                     "[plugin-op] WARN lift_plugin_opcode_init @%08X: old=%08X != default handler %08X"
                     "（安装点或 PE 变了？表项已换成 stub=%08X）\n",
                     lift::aot::kPluginOpcodeInitEa, r.old, lift::aot::kPluginOpcodeDefaultHandlerEa, g.stub_ea);
    }
    if (pluginOpcodeTraceEnabled()) {
        std::printf("[plugin-op] handler table installed @ %08X engine=%08X table=%08X old=%08X new=%08X wrote=%d "
                    "opcode=3F2\n",
                    lift::aot::kPluginOpcodeInitEa, r.engine, r.table, r.old, g.stub_ea, r.wrote ? 1 : 0);
    }
}

}  // namespace

// ★ `extern "C"`：生成物（`gen/lift_gen_emit.cpp` 的 `declare void @lift_plugin_opcode_init(ptr)`）
//   直接按这个名字 call。实现体留在本 TU 的匿名命名空间里（状态 `g` 也在这里，⛔ 不额外暴露）。
extern "C" void lift_plugin_opcode_init(void* cpu) { lift_plugin_opcode_init_impl(cpu); }

}  // namespace lift
