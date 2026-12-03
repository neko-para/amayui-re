// emulator-lift · guest 区域布局的**关系**不变量（真源 = `runtime/image.h` 的 `GuestLayout`）
//
// ★ 为什么有这条（**pure**：只算结构体里的数，不读资产 / 不用 GPU / 不起 Machine；顶层无条件注册）：
//   SAVE07 进战斗前的 `stop : resource-exhausted @ eip=0047839D` 的修法是"抬 SurfaceArena 容量"。
//   arena 的上界一抬就会吃掉 AGERC 的 fallback base（旧的 `0x30000000`，紧贴旧上界）⇒ 容量与
//   fallback base **必须同时动**，而且两份消费者（`Machine::loadAgercModule` /
//   `AotHost::loadAgercModule`）读的必须是同一份常量。
//   "写了守卫"与"守卫真会红"是两件事（`AGENTS.md` §5.3）⇒ 本用例只钉**关系**：
//     ① `GuestLayout` 里所有命名的 guest 区间两两**不相交**（含 arena / 堆 / 栈 / feeder 栈 /
//        TEB·PEB·TLS / argv / 桩页 / feeder TEB）；
//     ② AGERC 的 fallback base **不落在任何区间里**（尤其不在 arena 内），且 **≥ arena 的上界**；
//     ③ 每条区间的 `end` 由 `uint64` 计算 ⇒ 不倒扣 / 不回绕（越出 4 GiB 也算红）；
//     ④ 主栈与 feeder 栈不重叠，且 feeder 栈底与主栈顶之间**保留 1 MiB 间隔**；
//     ⑤ heap 与主镜像 / AGERC 的 ImageBase / VirtualAlloc bump 窗 / arena 都不相交；
//     ⑥ 桩页不占真机的 KUSER_SHARED_DATA（0x7FFE0000），且不越过真机不可访问的 0x7FFF0000。
//     ⑦（P2）winmm 第二上下文的 TEB / TLS / 1 MiB 栈与所有既有区间两两不相交（`winmm-disjoint`）；
//     ⑧（P2）winmm 栈与主栈 / feeder 栈各 ≥ 1 MiB 间隔（`winmm-stack-gap`）。
//   ⇒ 只把 `arena_size` 调大而**不搬** fallback base、或把它改回 arena 里 ⇒ ② 当场红。
//   ⛔ 不断言"容量够用"或"某个地址等于多少"：那些是读数，会随场景变（`AGENTS.md` §10 的文档纪律；
//      判据只允许是"变了就是 bug 且变了是静默的"那种关系）。
//   ⛔ 不断言与 `GuestLayout` 无关的常量（ddraw 设备页 / 假句柄空间…）：它们各自在别的文件里，
//      抄进本文件等于造第二份真源。例外只有 ⑤ 的判据边界（主镜像末 / AGERC ImageBase / bump 基址）
//      —— 它们是"heap 不许撞谁"的对照物，来源写在各自的常量注释里。
//   ⛔ 不把引擎的随机窗 `0x30..0x4D` 写成"禁区 / 保留区"：那是真机自由区，本布局不为它让路。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "check.h"
#include "runtime/image.h"

namespace {

using lift::GuestLayout;
using lift_test::failf;

// ---- ⑤ / ⑥ 的对照物（各自在别的文件里有真源；这里只取"heap 不许撞谁"的边界）----
// 主镜像末：安装树 `AGE.EXE` 的 ImageBase + SizeOfImage = 0x00400000 + 0x0026F000 = 0x0066F000
// （本仓实际执行的是拆壳件，末址 0x005C4000；取更保守的那份 ⇒ 对两份 PE 都成立）。
constexpr std::uint64_t kMainImageEnd = 0x0066F000ull;
// AGERC.DLL 的 PE ImageBase（真机 loader 尊重它；heap 不该跨过去）。
constexpr std::uint64_t kAgercImageBase = 0x10000000ull;
// `kernel32_mem.cpp` 的 `kVaBase` = VirtualAlloc bump 窗下界（窗 = [kVaBase, arena_base)）。
// ⚠ 不把 bump 的实现搬进本文件；这里只断言"heap 的 end 低于窗底"这条关系。
constexpr std::uint64_t kVirtualAllocBumpBase = 0x20000000ull;
// 真机：0x7FFE0000 = KUSER_SHARED_DATA；0x7FFF0000..0x7FFFFFFF 不可访问。
constexpr std::uint64_t kKuserSharedData = 0x7FFE0000ull;
constexpr std::uint64_t kUserSpaceReservedBegin = 0x7FFF0000ull;
// feeder 栈底与主栈顶之间要留的间隔（模型选择，见 `image.h` 的字段注释）。
// ★ 1 MiB：与改动前的隔离量一致（旧布局主栈底 0x6FF00000 / feeder 顶 0x6FE00000 也是 1 MiB）。
constexpr std::uint64_t kFeederStackGap = 0x00100000ull;

struct Region {
    const char* name;
    std::uint64_t begin;
    std::uint64_t end;
};

// `GuestLayout` 里的**全部**命名区间（页级常量各占一页）。
std::vector<Region> regionsOf(const GuestLayout& l) {
    std::vector<Region> out;
    auto add = [&out](const char* name, std::uint64_t begin, std::uint64_t size) {
        out.push_back(Region{name, begin, begin + size});
    };
    add("heap", l.heap_base, l.heap_size);
    add("arena", l.arena_base, l.arena_size);
    add("stack",
        static_cast<std::uint64_t>(l.stack_top) - l.stack_size - l.stack_guard, l.stack_size + l.stack_guard);
    add("feeder-stack",
        static_cast<std::uint64_t>(l.feeder_stack_top) - l.feeder_stack_size, l.feeder_stack_size);
    add("teb", l.teb_ea, 0x1000u);
    add("peb", l.peb_ea, 0x1000u);
    add("tls-array", l.tls_array_ea, 0x1000u);
    add("argv-block", l.argv_block, 0x1000u);
    add("shim-page", l.shim_page, static_cast<std::uint64_t>(l.shim_slots) * 4u);
    add("feeder-teb", l.feeder_teb, 0x1000u);
    // ★ P2：winmm 第二 guest 上下文的三页（TEB / TLS 数组 / 1 MiB 栈）。地址真源 = `image.h`。
    add("winmm-teb", l.winmm_teb, 0x1000u);
    add("winmm-tls-array", l.winmm_tls_array, 0x1000u);
    add("winmm-stack",
        static_cast<std::uint64_t>(l.winmm_stack_top) - l.winmm_stack_size, l.winmm_stack_size);
    return out;
}

const Region* findContaining(const std::vector<Region>& regions, std::uint32_t ea) {
    for (const Region& r : regions) {
        if (ea >= r.begin && ea < r.end) return &r;
    }
    return nullptr;
}

// ① 每条区间的形状：非空、且不越出 32 位 guest 地址空间（`uint64` 算 ⇒ 回绕不可达）
void caseShape() {
    lift_test::g_current_case = "region-layout/shape";
    const GuestLayout l;
    const std::vector<Region> regions = regionsOf(l);
    std::printf("region-layout: %zu 个命名区间（GuestLayout 唯一真源 = runtime/image.h）\n", regions.size());
    for (const Region& r : regions) {
        std::printf("  %-12s [0x%08llX,0x%08llX)  %llu B\n", r.name,
                    static_cast<unsigned long long>(r.begin), static_cast<unsigned long long>(r.end),
                    static_cast<unsigned long long>(r.end - r.begin));
        LIFT_CHECK(r.end > r.begin);                     // 非空（size 为 0 / 减法倒扣都算红）
        LIFT_CHECK(r.end <= 0x100000000ull);             // 不越出 4 GiB guest 空间
    }
    LIFT_CHECK(!regions.empty());
}

// ② 两两不相交（含"相等 begin"也算相交 ⇒ 同址两个身份不可接受）
void casePairwiseDisjoint() {
    lift_test::g_current_case = "region-layout/pairwise-disjoint";
    const GuestLayout l;
    const std::vector<Region> regions = regionsOf(l);
    for (std::size_t i = 0; i < regions.size(); ++i) {
        for (std::size_t j = i + 1; j < regions.size(); ++j) {
            const Region& a = regions[i];
            const Region& b = regions[j];
            const bool overlap = a.begin < b.end && b.begin < a.end;
            if (overlap) {
                failf(__FILE__, __LINE__,
                      "区间重叠：%s [0x%08llX,0x%08llX) ∩ %s [0x%08llX,0x%08llX)", a.name,
                      static_cast<unsigned long long>(a.begin), static_cast<unsigned long long>(a.end),
                      b.name, static_cast<unsigned long long>(b.begin),
                      static_cast<unsigned long long>(b.end));
            }
            LIFT_CHECK(!overlap);
        }
    }
}

// ③ AGERC 的 fallback base：不在任何区间里（尤其不在 arena 内），且在 arena 上界之上。
//    ★ 这就是"只抬 arena 不搬 base"会红的那一条：旧 base `0x30000000` 会落进新 arena
//      `[0x28000000,0x38000000)` ⇒ `findContaining` 命中 ⇒ 两条断言同时红。
void caseAgercFallbackBase() {
    lift_test::g_current_case = "region-layout/agerc-fallback-outside";
    const GuestLayout l;
    const std::vector<Region> regions = regionsOf(l);
    const std::uint64_t arena_end = static_cast<std::uint64_t>(l.arena_base) + l.arena_size;

    const Region* hit = findContaining(regions, l.agerc_fallback_base);
    if (hit != nullptr) {
        failf(__FILE__, __LINE__, "AGERC fallback base 0x%08X 落进了 %s [0x%08llX,0x%08llX)",
              l.agerc_fallback_base, hit->name, static_cast<unsigned long long>(hit->begin),
              static_cast<unsigned long long>(hit->end));
    }
    LIFT_CHECK(hit == nullptr);                              // 不在任何命名区间里（含 arena）
    LIFT_CHECK(l.agerc_fallback_base >= arena_end);           // 在 arena 上界之上（有先后关系，不是"碰巧不重叠"）
    LIFT_CHECK(l.agerc_fallback_base >= l.arena_base);        // 不倒扣
    std::printf("region-layout: AGERC fallback base = 0x%08X，arena 上界 = 0x%08llX（余量 %llu B）\n",
                l.agerc_fallback_base, static_cast<unsigned long long>(arena_end),
                static_cast<unsigned long long>(l.agerc_fallback_base - arena_end));
}

// ④ 主栈与 feeder 栈不重叠，且中间**保留 1 MiB 间隔**。
//    ★ 方向不写死（feeder 可以在主栈上或下）：只算两段之间的空隙；重叠由 ② 报，这里报"贴太近"。
void caseFeederStackGap() {
    lift_test::g_current_case = "region-layout/feeder-stack-gap";
    const GuestLayout l;
    const std::uint64_t main_bottom =
        static_cast<std::uint64_t>(l.stack_top) - l.stack_size - l.stack_guard;
    const std::uint64_t main_top = l.stack_top;
    const std::uint64_t feeder_bottom =
        static_cast<std::uint64_t>(l.feeder_stack_top) - l.feeder_stack_size;
    const std::uint64_t feeder_top = l.feeder_stack_top;
    const std::uint64_t gap = feeder_bottom >= main_top   ? feeder_bottom - main_top
                              : main_bottom >= feeder_top ? main_bottom - feeder_top
                                                          : 0u;  // 重叠 ⇒ 0（② 也会红）
    std::printf("region-layout: 主栈 [0x%08llX,0x%08llX] / feeder 栈 [0x%08llX,0x%08llX] ⇒ 间隔 %llu B\n",
                static_cast<unsigned long long>(main_bottom), static_cast<unsigned long long>(main_top),
                static_cast<unsigned long long>(feeder_bottom), static_cast<unsigned long long>(feeder_top),
                static_cast<unsigned long long>(gap));
    if (gap < kFeederStackGap) {
        failf(__FILE__, __LINE__, "主栈与 feeder 栈的间隔只有 %llu B（要求 ≥ %llu B）",
              static_cast<unsigned long long>(gap),
              static_cast<unsigned long long>(kFeederStackGap));
    }
    LIFT_CHECK(gap >= kFeederStackGap);
}

// ⑤ heap 的 end 必须同时低于四道边界：主镜像末 / AGERC 的 ImageBase / bump 窗底 / arena 基址。
//    ★ 这里钉的是"heap 不跨过去"，不是"heap 等于 0x00800000"。
void caseHeapSeparation() {
    lift_test::g_current_case = "region-layout/heap-separation";
    const GuestLayout l;
    const std::uint64_t heap_begin = l.heap_base;
    const std::uint64_t heap_end = heap_begin + l.heap_size;
    std::printf("region-layout: heap [0x%08llX,0x%08llX) 对照：镜像末 0x%08llX / AGERC 0x%08llX / "
                "bump 0x%08llX / arena 0x%08llX\n",
                static_cast<unsigned long long>(heap_begin), static_cast<unsigned long long>(heap_end),
                static_cast<unsigned long long>(kMainImageEnd),
                static_cast<unsigned long long>(kAgercImageBase),
                static_cast<unsigned long long>(kVirtualAllocBumpBase),
                static_cast<unsigned long long>(l.arena_base));
    LIFT_CHECK(heap_end > heap_begin);                         // 非空 / 不倒扣
    LIFT_CHECK(heap_begin >= kMainImageEnd);                   // 不与主镜像相交
    LIFT_CHECK(heap_end <= kAgercImageBase);                   // 不跨 AGERC 的 ImageBase
    LIFT_CHECK(heap_end <= kVirtualAllocBumpBase);             // 不与 bump 窗相交（窗底 = kVaBase）
    LIFT_CHECK(heap_end <= l.arena_base);                      // 不与 arena 相交
    LIFT_CHECK(kVirtualAllocBumpBase <= l.arena_base);         // bump 窗非空（[kVaBase, arena_base)）
}

// ⑥ 桩页：不占真机的 KUSER_SHARED_DATA（0x7FFE0000），且整体落在不可访问的 0x7FFF0000 之下。
void caseShimPage() {
    lift_test::g_current_case = "region-layout/shim-page-vs-kuser";
    const GuestLayout l;
    const std::uint64_t begin = l.shim_page;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(l.shim_slots) * 4u;
    std::printf("region-layout: 桩页 [0x%08llX,0x%08llX)（KUSER = 0x%08llX，保留区起 = 0x%08llX）\n",
                static_cast<unsigned long long>(begin), static_cast<unsigned long long>(end),
                static_cast<unsigned long long>(kKuserSharedData),
                static_cast<unsigned long long>(kUserSpaceReservedBegin));
    LIFT_CHECK(l.shim_page != kKuserSharedData);                              // 页首不是 KUSER
    LIFT_CHECK(!(begin <= kKuserSharedData && kKuserSharedData < end));       // KUSER 页不落在桩页区间里
    LIFT_CHECK(end <= kUserSpaceReservedBegin);                               // 不越过 0x7FFF0000
    LIFT_CHECK(end > begin);
}

// ⑦ winmm 第二 guest 上下文的 TEB / TLS / 1 MiB 栈（`image.h` 的 `winmm_*`，P2）：
//    与**所有**既有命名区间两两不相交；begin/end 用 `uint64` 算 ⇒ 不倒扣 / 不回绕。
//    ★ 这是变异 `winmm-layout` 的具名判据：把 `winmm_stack_top` 挪进主栈 ⇒ 这里点名"与主栈重叠"。
//    ⛔ 不断言"某个地址等于多少"（那是读数）。
void caseWinmmDisjoint() {
    lift_test::g_current_case = "region-layout/winmm-disjoint";
    const GuestLayout l;
    const std::vector<Region> regions = regionsOf(l);
    std::size_t winmm_regions = 0;
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const Region& a = regions[i];
        if (std::strncmp(a.name, "winmm-", 6) != 0) continue;  // 只看本用例新增的三条
        ++winmm_regions;
        std::printf("region-layout: %-14s [0x%08llX,0x%08llX)  %llu B\n", a.name,
                    static_cast<unsigned long long>(a.begin), static_cast<unsigned long long>(a.end),
                    static_cast<unsigned long long>(a.end - a.begin));
        LIFT_CHECK(a.end > a.begin);            // 非空 / 不倒扣
        LIFT_CHECK(a.end <= 0x100000000ull);    // 不越出 4 GiB guest 空间
        for (std::size_t j = 0; j < regions.size(); ++j) {
            if (i == j) continue;
            const Region& b = regions[j];
            const bool overlap = a.begin < b.end && b.begin < a.end;
            if (overlap) {
                failf(__FILE__, __LINE__,
                      "winmm 区间重叠：%s [0x%08llX,0x%08llX) ∩ %s [0x%08llX,0x%08llX)", a.name,
                      static_cast<unsigned long long>(a.begin), static_cast<unsigned long long>(a.end),
                      b.name, static_cast<unsigned long long>(b.begin),
                      static_cast<unsigned long long>(b.end));
            }
            LIFT_CHECK(!overlap);
        }
    }
    LIFT_CHECK(winmm_regions == 3);  // 三条都在 regionsOf 里（漏一条 ⇒ 这里也红）
}

// ⑧ winmm 栈与主栈 / feeder 栈各保留 ≥ 1 MiB 间隔（方向不写死；重叠由 ② / ⑦ 报）。
void caseWinmmStackGap() {
    lift_test::g_current_case = "region-layout/winmm-stack-gap";
    const GuestLayout l;
    auto gapOf = [](std::uint64_t a_bottom, std::uint64_t a_top, std::uint64_t b_bottom,
                    std::uint64_t b_top) {
        if (b_bottom >= a_top) return b_bottom - a_top;  // b 在上
        if (a_bottom >= b_top) return a_bottom - b_top;  // b 在下
        return 0ull;                                     // 重叠 ⇒ 0（② / ⑦ 也会红）
    };
    const std::uint64_t main_bottom =
        static_cast<std::uint64_t>(l.stack_top) - l.stack_size - l.stack_guard;
    const std::uint64_t main_top = l.stack_top;
    const std::uint64_t feeder_bottom =
        static_cast<std::uint64_t>(l.feeder_stack_top) - l.feeder_stack_size;
    const std::uint64_t feeder_top = l.feeder_stack_top;
    const std::uint64_t winmm_bottom =
        static_cast<std::uint64_t>(l.winmm_stack_top) - l.winmm_stack_size;
    const std::uint64_t winmm_top = l.winmm_stack_top;
    const std::uint64_t gap_main = gapOf(winmm_bottom, winmm_top, main_bottom, main_top);
    const std::uint64_t gap_feeder = gapOf(winmm_bottom, winmm_top, feeder_bottom, feeder_top);
    std::printf("region-layout: winmm 栈 [0x%08llX,0x%08llX] ⇒ 距主栈 %llu B / 距 feeder 栈 %llu B"
                "（要求各 ≥ %llu B）\n",
                static_cast<unsigned long long>(winmm_bottom),
                static_cast<unsigned long long>(winmm_top),
                static_cast<unsigned long long>(gap_main),
                static_cast<unsigned long long>(gap_feeder),
                static_cast<unsigned long long>(kFeederStackGap));
    if (gap_main < kFeederStackGap) {
        failf(__FILE__, __LINE__, "winmm 栈与主栈的间隔只有 %llu B（要求 ≥ %llu B）",
              static_cast<unsigned long long>(gap_main),
              static_cast<unsigned long long>(kFeederStackGap));
    }
    if (gap_feeder < kFeederStackGap) {
        failf(__FILE__, __LINE__, "winmm 栈与 feeder 栈的间隔只有 %llu B（要求 ≥ %llu B）",
              static_cast<unsigned long long>(gap_feeder),
              static_cast<unsigned long long>(kFeederStackGap));
    }
    LIFT_CHECK(gap_main >= kFeederStackGap);
    LIFT_CHECK(gap_feeder >= kFeederStackGap);
}

}  // namespace

int main() {
    caseShape();
    casePairwiseDisjoint();
    caseAgercFallbackBase();
    caseFeederStackGap();
    caseHeapSeparation();
    caseShimPage();
    caseWinmmDisjoint();
    caseWinmmStackGap();
    return lift_test::finish("region-layout");
}
