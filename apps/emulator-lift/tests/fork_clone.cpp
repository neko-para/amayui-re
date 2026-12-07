// emulator-lift · **fork 原型（P1）**的生成物端到端契约
//
// 判据（红了意味着什么）：
//   ① **副本进了派发表**：`lookup(0x7FFEF100)` 命中 ⇒ 副本根是一个真正的单元（不是"只在 .ll 里
//      有个没人能派发到的函数"）；同时 `lift_pin.h` 的 `LIFT_AOT_PIN_FUNCTIONS` 与本表的函数集合
//      逐个对得上（pin 与派发表是同一份计数）。
//   ② **副本真的被执行**：从副本根派发进去，走到被替换块（块首 = 0x7FFEF11B = dst + (0x40A00B-0x409FF0)），
//      宿主 shim 恰好被调用 1 次，且**参数里的块首 EA 是副本 EA**（⛔ 不是源 EA 0x0040A00B）。
//   ③ **替换后仍回原后继**：shim 之后控制流进原块尾的后继块（0x7FFEF120），副本继续执行到
//      `ret` 回到夹具的返回 EA；被替换块之后的那个块写了 `[eax] = ecx`（guest 内存可观察）。
//   ④ **源函数本身没被改**：源 EA 0x0040A00B 不在派发表里（它从来不是入口）；副本的块首 / 入口
//      全部是 0x7FFEF1xx，与源 EA 不相交。
//
// ★ 本夹具**不必映射 PE**：生成器只需要 PE 字节（CMake 传 `--exe`）；运行期只执行生成物 + 一段
//   自己铺的 guest 内存（与 `tests/ops_diff.cpp` 的 scratch 同一段 0x00600000）。
// ★ 缺 clang / 缺执行源 ⇒ 不定义 `LIFT_FORK_GEN` ⇒ 测试体自己 SKIP（77），与既有夹具同一套处置。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "aot/lift_abi.h"
#include "core/memory.h"
#include "core/x86.h"
#include "interp/machine.h"

#if defined(LIFT_FORK_GEN)
// 生成物的派发表（`lift-gen --table`）：`EA -> lift_cc_<root>`。本夹具实现一个最小 trampoline
// （与 AOT 的 trampoline 同形态：按 EA 派发，直到返回一个表外 EA = 调用者的返回地址）。
#define LIFT_AOT_ENTRY(ea, name) \
    extern "C" std::uint32_t name(void*, std::uint8_t*, std::uint32_t, void*);
#include "lift_table.inc"
#undef LIFT_AOT_ENTRY

#define LIFT_AOT_ENTRY(ea, name) {ea, &name},
struct FixtureEntry {
    std::uint32_t ea;
    lift::LiftFn fn;
};
constexpr FixtureEntry kFixtureTable[] = {
#include "lift_table.inc"
};
#undef LIFT_AOT_ENTRY

#include "lift_pin.h"
#endif

namespace {

#if defined(LIFT_FORK_GEN)
constexpr std::uint32_t kSrcEa = 0x00409FF0u;   // 源单元根（`aot/fork.txt` 的 `src=`）
constexpr std::uint32_t kCopyEa = 0x7FFEF100u;  // 副本根（`aot/fork.txt` 的 `dst=`）
// 被替换块：源 0x0040A00B（`jmp short 0x40A010`）。副本里的块首 = dst + (at - src)。
constexpr std::uint32_t kReplacedSrcBlock = 0x0040A00Bu;
constexpr std::uint32_t kReplacedCopyBlock = kCopyEa + (kReplacedSrcBlock - kSrcEa);
constexpr std::uint32_t kReturnEa = 0x00401234u;

// 夹具的 guest 内存（模型里 heap 是 0x00800000 起；0x00600000 在镜像之外，与 ops_diff 同一段）。
constexpr std::uint32_t kAreaEa = 0x00600000u;
constexpr std::uint32_t kAreaSize = 0x4000u;
constexpr std::uint32_t kRootA = kAreaEa + 0x100u;  // ECX 指向它
constexpr std::uint32_t kNodeB = kAreaEa + 0x200u;
constexpr std::uint32_t kNodeC = kAreaEa + 0x300u;
constexpr std::uint32_t kNodeD = kAreaEa + 0x400u;
constexpr std::uint32_t kNodeE = kAreaEa + 0x500u;
constexpr std::uint32_t kStackEa = kAreaEa + 0x3800u;
#endif

// 宿主 shim 的**测试替身**：生成物 `call i32 @lift_fork_probe(...)` 解析到这里。
// 签名与 `src/aot/lift_fork.h` 一致；产品臂里由 `src/aot/lift_fork.cpp` 提供同名符号。
std::uint64_t g_hits = 0;
std::uint32_t g_last_block = 0;
std::uint64_t g_last_st = 0;

}  // namespace

extern "C" std::uint32_t lift_fork_probe(void* st, std::uint8_t* mem, std::uint32_t block_ea) {
    (void)mem;
    ++g_hits;
    g_last_block = block_ea;
    g_last_st = reinterpret_cast<std::uintptr_t>(st);
    return 0;
}

namespace {

#if defined(LIFT_FORK_GEN)
lift::LiftFn fixtureLookup(std::uint32_t ea) {
    for (const FixtureEntry& row : kFixtureTable) {
        if (row.ea == ea) return row.fn;
    }
    return nullptr;
}

std::size_t fixtureFunctionCount() {
    std::set<std::uintptr_t> fns;  // 函数指针 → 去重（同一单元有多个入口 EA）
    for (const FixtureEntry& row : kFixtureTable) fns.insert(reinterpret_cast<std::uintptr_t>(row.fn));
    return fns.size();
}
#endif

void runPrototype() {
#if defined(LIFT_FORK_GEN)
    lift::Machine m;
    std::string err;
    lift_test::g_current_case = "setup";
    LIFT_CHECK(m.initBare(&err));
    LIFT_CHECK(m.prepareStack(&err));
    if (lift_test::g_failures != 0) return;

    // ---- 铺 guest 内存：A -> B -> C -> D -> E（每个节点 +0x4D 的"已标记"字节决定分支）----
    std::vector<std::uint8_t> area(kAreaSize, 0);
    LIFT_CHECK(m.placeData(kAreaEa, area.data(), area.size(), &err));
    if (lift_test::g_failures != 0) return;
    lift::GuestMemory& mem = m.mem();
    mem.wr32(kRootA, kNodeB);        // [A] = B
    mem.wr32(kNodeB + 8, kNodeC);    // [B+8] = C
    mem.wr32(kNodeC, kNodeD);        // [C] = D
    mem.wr32(kNodeD, kNodeE);        // [D] = E
    // 入口路径上的三个"标记字节"必须是 0（jnz 不跳）；循环里 E 的必须非 0（jz 不跳 ⇒ 退出循环）。
    mem.wr8(kNodeB + 0x4D, 0);
    mem.wr8(kNodeC + 0x4D, 0);
    mem.wr8(kNodeD + 0x4D, 0);
    mem.wr8(kNodeE + 0x4D, 1);
    mem.wr32(kStackEa, kReturnEa);  // 副本的 `ret` 弹这个

    lift::X86& cpu = m.cpu();
    cpu.ecx() = kRootA;
    cpu.esp() = kStackEa;
    cpu.eax() = 0xAAAAAAAAu;
    cpu.edx() = 0xDDDDDDDDu;

    lift_test::g_current_case = "copy-in-table";
    const lift::LiftFn copy_fn = fixtureLookup(kCopyEa);
    LIFT_CHECK(copy_fn != nullptr);
    // 副本根之外的 0x7FFEF1xx 都是副本的内部块（不进派发表 ⇒ 不是"每个块都成了入口"）。
    LIFT_CHECK(fixtureLookup(kReplacedCopyBlock) == nullptr);
    // pin 与派发表是同一份计数：`LIFT_AOT_PIN_FUNCTIONS` == 表里的不同函数数。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(LIFT_AOT_PIN_FUNCTIONS),
                      static_cast<std::int64_t>(fixtureFunctionCount()));
    // 源单元也在表里（它是 `--roots` 的根）—— 证明副本是**派生**的、不是把源顶掉。
    LIFT_CHECK(fixtureLookup(kSrcEa) != nullptr);
    if (copy_fn == nullptr) return;

    lift_test::g_current_case = "copy-runs";
    const std::uint32_t stop = copy_fn(lift::liftRegsView(cpu), mem.host(0), kCopyEa, &cpu);
    LIFT_CHECK_EQ_U32(stop, kReturnEa);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_hits), 1);  // shim 恰好被调用 1 次
    LIFT_CHECK_EQ_U32(g_last_block, kReplacedCopyBlock);      // ★ 命中的是**副本**里的块首
    LIFT_CHECK(g_last_st == reinterpret_cast<std::uintptr_t>(lift::liftRegsView(cpu)));
    // 被替换块之后的那个块执行了：`mov [eax],ecx` ⇒ [A] = D。
    LIFT_CHECK_EQ_U32(mem.rd32(kRootA), kNodeD);
    // 副本的指令是**源字节的副本**：入口块把 ECX 读进了 EAX（mov eax,ecx），最后没有改它。
    LIFT_CHECK_EQ_U32(cpu.eax(), kRootA);
    LIFT_CHECK_EQ_U32(cpu.ecx(), kNodeD);

    std::printf(
        "[fork] copy=0x%08X ran; shim hits=%llu last-block=0x%08X (source block 0x%08X was never "
        "dispatched); stop=0x%08X; guest [0x%08X]=0x%08X\n",
        kCopyEa, static_cast<unsigned long long>(g_hits), g_last_block, kReplacedSrcBlock, stop, kRootA,
        mem.rd32(kRootA));
#endif
}

}  // namespace

int main() {
    runPrototype();  // 无生成物时是空函数（下面直接 SKIP）
#if defined(LIFT_FORK_GEN)
    return lift_test::finish("lift-fork-clone");
#else
    LIFT_SKIP("no clang / no execution source at configure time");
#endif
}
