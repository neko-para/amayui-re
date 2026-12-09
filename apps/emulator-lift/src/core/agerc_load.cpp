// emulator-lift · AGERC.DLL 装载的纯函数体（见 `agerc_load.h` 的头部说明）
//
// ★ 逐字搬自 `src/interp/machine.cpp` 的 `Machine::loadAgercModule`（原 419-531 行）：
//   冲突表 / 选基址 / 错误文本一条都没改。`Machine` 侧现在只负责"把结果接回成员 + shim 三格"。
#include "core/agerc_load.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/memory.h"

namespace lift {

bool loadAgercModuleImage(GuestMemory& mem, const GuestLayout& layout, const PeImage* main_image,
                          std::uint32_t va_cursor, std::uint32_t va_limit, const std::string& path,
                          LoadedAgerc* out, std::string* err) {
    auto setErr = [err](const char* step, const std::string& why) {
        if (err) *err = std::string("AGERC 装载失败（") + step + "）：" + why;
    };
    PeImage img;
    std::string perr;
    if (!loadPeFile(path, &img, &perr)) {
        setErr("读/解析 PE", perr + "（路径 " + path + "）");
        return false;
    }
    if (img.size_of_image == 0) {
        setErr("校验 PE", "SizeOfImage 为 0（无法确定映射长度）");
        return false;
    }

    // ---- 选一个不与现有 guest 布局冲突的 base ----
    // ★ 优先用 PE 头里的 ImageBase（真机 loader 也尽量尊重它）；冲突 ⇒ 用 `GuestLayout::agerc_fallback_base`。
    //   冲突表 = 主镜像 / 堆 / 栈（含 guard）/ TEB·PEB·TLS / 命令行块 / 桩页 / VirtualAlloc 区间
    //   / **surface arena** + **已经提交或登记过的所有区域**（bare 夹具的 placeCode、上一份 AGERC 等）。
    //   ★ arena 必须显式在表里：它在 `init()` 里整段 commit ⇒ 通常也已出现在 `mem.regions()`，
    //     但"AGERC 的基址不许落进 arena"应是**结构**判断，⛔ 不依赖装配顺序。
    const std::uint32_t kFallbackBase = layout.agerc_fallback_base;
    struct Range {
        std::uint64_t begin = 0;
        std::uint64_t end = 0;
    };
    std::vector<Range> used;
    auto addRange = [&used](std::uint64_t begin, std::uint64_t end) {
        if (end > begin) used.push_back({begin, end});
    };
    if (main_image != nullptr) {
        addRange(main_image->image_base,
                 static_cast<std::uint64_t>(main_image->image_base) + main_image->size_of_image);
    }
    addRange(layout.heap_base, static_cast<std::uint64_t>(layout.heap_base) + layout.heap_size);
    addRange(layout.arena_base, static_cast<std::uint64_t>(layout.arena_base) + layout.arena_size);
    addRange(static_cast<std::uint64_t>(layout.stack_top) - layout.stack_size - layout.stack_guard,
             layout.stack_top);
    addRange(layout.teb_ea, static_cast<std::uint64_t>(layout.teb_ea) + 0x1000u);
    addRange(layout.peb_ea, static_cast<std::uint64_t>(layout.peb_ea) + 0x1000u);
    addRange(layout.tls_array_ea, static_cast<std::uint64_t>(layout.tls_array_ea) + 0x1000u);
    addRange(layout.argv_block, static_cast<std::uint64_t>(layout.argv_block) + 0x1000u);
    addRange(layout.shim_page, static_cast<std::uint64_t>(layout.shim_page) +
                                   static_cast<std::uint64_t>(layout.shim_slots) * 4u);
    // ★ 音频 feeder 的两页（`GuestLayout::feeder_teb` / `feeder_stack_top-size..top`）也算已用区间：
    //   `AudioEngine::setupFeederContext()` 会在运行中提交它们 ⇒ AGERC 的基址不能落进去。
    addRange(layout.feeder_teb, static_cast<std::uint64_t>(layout.feeder_teb) + 0x1000u);
    if (layout.feeder_stack_size != 0) {
        addRange(static_cast<std::uint64_t>(layout.feeder_stack_top) - layout.feeder_stack_size,
                 layout.feeder_stack_top);
    }
    // ★ winmm 第二 guest 上下文的 TEB / TLS / 1 MiB 栈（winmm 设计 v2 §1.2 #5）也算已用区间：
    //   P3 会在运行中提交它们 ⇒ AGERC 的基址不能落进去。★ 设计只写了 `AotHost`，`Machine` 也要，
    //   否则解释器夹具的 AGERC 可能换到 winmm 栈上。
    addRange(layout.winmm_teb, static_cast<std::uint64_t>(layout.winmm_teb) + 0x1000u);
    addRange(layout.winmm_tls_array, static_cast<std::uint64_t>(layout.winmm_tls_array) + 0x1000u);
    if (layout.winmm_stack_size != 0) {
        addRange(static_cast<std::uint64_t>(layout.winmm_stack_top) - layout.winmm_stack_size,
                 layout.winmm_stack_top);
    }
    addRange(va_cursor, va_limit);
    // 假模块句柄空间（kernel32_process.cpp 的 `0x7F000000 + 序号*64KiB`）：AGERC 的 base 不能落在
    // 里面，否则 `GetProcAddress` 的"句柄 → 模块"反查会与某个假句柄撞（同一个整数两种含义）。
    addRange(0x7F000000u, 0x7FF00000u);
    for (const Region& r : mem.regions()) addRange(r.begin, r.end);

    auto fits = [&](std::uint32_t base) {
        if (base == 0) return false;
        const std::uint64_t end = static_cast<std::uint64_t>(base) + img.size_of_image;
        if (end > GuestMemory::kSpace) return false;  // 越界（含 uint32 回绕）
        for (const Range& r : used) {
            if (static_cast<std::uint64_t>(base) < r.end && r.begin < end) return false;
        }
        return true;
    };

    std::uint32_t base = img.image_base;
    if (!fits(base)) {
        // ★ 正常布局下这里**不该发生**（heap 已移开 `0x10000000`）⇒ 一旦打出来就是布局 bug 的回声；
        //   仍按 Info 记（不是告警：行为不变、只是可查），默认 `--log-level warn` 静默、
        //   `--log-level info` / `-v` 时可见（⛔ 不删这个事实）。
        logAt(LogLevel::Info, LogGeneral, "[lift] ",
              "AGERC 的 ImageBase 0x%08X（+0x%X）与现有 guest 布局冲突 ⇒ 改用 0x%08X"
              "（layout bug：heap 移开后 fallback 应永不触发）",
              img.image_base, img.size_of_image, kFallbackBase);
        base = kFallbackBase;
        if (!fits(base)) {
            // ★ 基址写进文本（不写死字面量：它来自 `GuestLayout`，搬一次不该再漏一条旧地址）。
            char why[160];
            std::snprintf(why, sizeof(why),
                          "PE 的 ImageBase 冲突，备选 0x%08X 也冲突（没有可用的 guest 基址）",
                          kFallbackBase);
            setErr("选基址", why);
            return false;
        }
    }
    if (!mapPeImageAt(mem, img, base, &perr)) {
        setErr("映射镜像", perr);
        return false;
    }

    out->image = std::move(img);
    out->base = base;
    return true;
}

}  // namespace lift
