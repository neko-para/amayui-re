// C2-4 lifted fixture：**生成物**的 atomic RMW D 化（gate closure-only + RMW 前 D halt）。
//
// 夹具来源：`tools/make-c2-atomic-pe.mjs` 的合成 PE。四个 D root（`--proto-dabi` 列表）：
//   · 0x401000：`lock xadd [0x403000], esi`（EA=0x40100F）；mem += esi，ESI 得旧 mem；
//     `mov edi,ebp` / `mov ebx,esi` 在原子后同块（抓 trapped_ 误置导致后续静默跳过）。
//   · 0x401100：`xchg [0x403004], esi`（EA=0x40110F）；隐式 lock，互换 mem/esi，不改 flags。
//   · 0x401200：`lock cmpxchg [0x403008], esi`（EA=0x40120F）；等/不等两臂 + C2-2 canonical。
//   · 0x401300：`cmp ecx,ecx ; lock or [0x40300C], esi`（EA=0x401311）；gate 之前有 lazy flags
//     （当前 0x246），halt 冷块不得把入口旧值 0x202 写进 EFLAGS。
//
// 判据（红 = atomic D gate / D halt / RMW 前后顺序错）：
//   · main（`guest_thread_is_main=1`）：四个 root 都执行 RMW，原子结果 / 后续 guest 指令 / flags /
//     canonical 9 槽 / 内存正确，status=0、ret 弹栈；feeder（`audio_feeder=1`, main=0）同样放行。
//   · 非 main 且非 feeder：**在 RMW 之前**停；status=1、EIP=原子 EA、当前 9 槽（含当前 EFLAGS）正确、
//     内存无 RMW 副作用、原子后 guest 指令未执行（EDI 保持入口哨兵）、`fault_state_store` 不增、
//     `X86.running=false` + `stop_kind=Trap` + `stop_why`/`atomic_stop_ea` 由 `guestAtomicGate` 写。
//   · 生成 IR（`LIFT_C2_ATOMIC_LL`）：每个 D 体恰一处 `@lift_proto_stop(ptr %host, i32 <EA>, i32 9)`
//     （`kLiftStopAtomic`）、**无** `@lift_proto_fault_commit`、**无** `@lift_stop(ptr %cpu` / `ret i32 -2`；
//     gate 读活 `X86` 的 `guest_thread_is_main`/`audio_feeder` 偏移，并保持 `or i8` 判据。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_atomic_stub.cpp`（`LIFT_C2_ATOMIC_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：单根（!closure）atomic 仍被门拒（gate 只有 closure 放行）；C2-5 SSE / C2-7 intrinsic。
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/x86.h"
#include "core/x87_layout.h"
#include "fake_x86.h"

namespace L = lift;

extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);

namespace {

constexpr std::uint32_t kStackTop = 0x00410000u;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kData = 0x00403000u;
constexpr std::uint32_t kMemXadd = 0x00403000u;
constexpr std::uint32_t kMemXchg = 0x00403004u;
constexpr std::uint32_t kMemCmpX = 0x00403008u;
constexpr std::uint32_t kMemOr = 0x0040300Cu;
constexpr std::uint32_t kEaXadd = 0x00401000u;
constexpr std::uint32_t kEaXchg = 0x00401100u;
constexpr std::uint32_t kEaCmpX = 0x00401200u;
constexpr std::uint32_t kEaLockOr = 0x00401300u;
constexpr std::uint32_t kSiteXadd = 0x0040100Fu;
constexpr std::uint32_t kSiteXchg = 0x0040110Fu;
constexpr std::uint32_t kSiteCmpX = 0x0040120Fu;
constexpr std::uint32_t kSiteLockOr = 0x00401311u;

constexpr std::uint32_t kSentinelEsi = 0x66666666u;
constexpr std::uint32_t kSentinelEdi = 0x77777777u;
constexpr std::uint32_t kCurEbp = 0x11223344u;
constexpr std::uint32_t kCurEbx = 0x55667788u;
constexpr std::uint32_t kEflagsEntry = 0x00000202u;
constexpr std::uint32_t kEflagsCmpEq = 0x00000246u;  // cmp ecx,ecx（相等）
constexpr std::uint32_t kEflagsXadd = 0x00000206u;   // 0x100 + 3 = 0x103（PF=1）
constexpr std::uint32_t kEflagsOr = 0x00000206u;     // 0x10 | 1 = 0x11（PF=1）
constexpr std::uint32_t kEflagsCmpNe = 0x00000287u;  // cmpxchg 不等臂：0x100 - 0x200

void resetState(L::proto::HostCtx* h, std::uint32_t eip) {
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[0] = 0x11111111u;
    h->state.r.r[1] = 0x22222222u;
    h->state.r.r[2] = 0x33333333u;
    h->state.r.r[3] = 0x44444444u;
    h->state.r.r[4] = kStackTop - 4u;
    h->state.r.r[5] = 0xDEADBEEFu;  // 入口 EBP 哨兵（root 先写当前值 0x11223344）
    h->state.r.r[6] = kSentinelEsi;
    h->state.r.r[7] = kSentinelEdi;
    h->state.r.eflags = kEflagsEntry;
    h->state.r.eip = eip;
    h->state.s.seg[0] = 0xA1A2u;
    h->state.s.seg[1] = 0xB3B4u;
    h->state.x.q[0][0] = 0x0123456789ABCDEFull;
    h->state.f.cw = 0x037Fu;
    h->state.f.sw = 0x0000u;
    h->state.f.top = 0x00u;
    h->state.f.tag = 0xFFFFu;
}

// 入口布尔只能来自活 `X86`（`HostCtx.state` 40 B 活镜像之外）；每次调用显式设置 / 清诊断面。
void resetCall(L::proto::HostCtx* h, std::uint32_t eip, bool is_main, bool feeder) {
    resetState(h, eip);
    L::X86& cpu = *h->cpu;
    cpu.running = true;
    cpu.stop_kind = L::HostStopKind::None;
    cpu.stop_why = nullptr;
    cpu.atomic_stop_ea = 0;
    cpu.atomic_stop_api = nullptr;
    cpu.guest_thread_is_main = is_main;
    cpu.audio_feeder = feeder;
}

void checkPreservedCanonical(const L::proto::HostCtx* h) {
    LIFT_CHECK_EQ_U32(h->state.s.seg[0], 0xA1A2u);
    LIFT_CHECK_EQ_U32(h->state.s.seg[1], 0xB3B4u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[0][0] & 0xFFFFFFFFull), 0x89ABCDEFu);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[0][0] >> 32), 0x01234567u);
    LIFT_CHECK_EQ_U32(h->state.f.cw, 0x037Fu);
    LIFT_CHECK_EQ_U32(h->state.f.sw, 0x0000u);
    LIFT_CHECK_EQ_U32(h->state.f.top, 0x00u);
    LIFT_CHECK_EQ_U32(h->state.f.tag, 0xFFFFu);
}

// 正常返回（status 0）：ret 弹掉返回地址，EIP=resume。
void checkNormalRet(const L::proto::HostCtx* h, const L::proto::GuestRet& r) {
    LIFT_CHECK_EQ_U32(r.status, 0u);
    LIFT_CHECK_EQ_U32(r.detail, 0u);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
}

// RMW 前的 D halt：status=1 / EIP=原子 EA / 当前 9 槽 / RMW 未执行 / 诊断面来自 guestAtomicGate。
void checkAtomicHalt(const L::proto::HostCtx* h, const L::proto::GuestRet& r, std::uint32_t site,
                     std::uint32_t eax, std::uint32_t ecx, std::uint32_t edx, std::uint32_t ebx,
                     std::uint32_t esi, std::uint32_t edi, std::uint32_t eflags) {
    LIFT_CHECK_EQ_U32(r.status, 1u);
    // detail=EA 由生成 IR `insertvalue ..., i32 <site>, 1` 与 canonical EIP=EA 证明（%GuestRet ABI
    // 的 C 返回槽在 C++ 读不到 w1；既有形状）。
    LIFT_CHECK_EQ_U32(h->state.r.eip, site);
    LIFT_CHECK_EQ_U32(h->state.r.r[0], eax);
    LIFT_CHECK_EQ_U32(h->state.r.r[1], ecx);
    LIFT_CHECK_EQ_U32(h->state.r.r[2], edx);
    LIFT_CHECK_EQ_U32(h->state.r.r[3], ebx);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop - 4u);  // 没继续走 ret
    LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);         // 当前值，不是入口哨兵
    LIFT_CHECK_EQ_U32(h->state.r.r[6], esi);
    LIFT_CHECK_EQ_U32(h->state.r.r[7], edi);             // halt 后不可达 `mov edi,ebp`
    LIFT_CHECK_EQ_U32(h->state.r.eflags, eflags);
    checkPreservedCanonical(h);
    // 停机诊断面：唯一生产者 `guestAtomicGate`（`lift_stop(kLiftStopAtomic)` case）。
    LIFT_CHECK(!h->cpu->running);
    LIFT_CHECK(h->cpu->stop_kind == L::HostStopKind::Trap);
    LIFT_CHECK(h->cpu->stop_why != nullptr &&
               std::strcmp(h->cpu->stop_why, "winmm: guest 原子指令/Interlocked 未建模") == 0);
    LIFT_CHECK_EQ_U32(h->cpu->atomic_stop_ea, site);
    LIFT_CHECK(h->cpu->atomic_stop_api == nullptr);
}

#ifdef LIFT_C2_ATOMIC_LL
std::string readFile(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// 取 `@g_<ea>_s` 的完整定义体（从 define 行到紧跟的 `}`）。
std::string dBody(const std::string& text, std::uint32_t ea) {
    std::istringstream in(text);
    std::string line;
    char key[64];
    std::snprintf(key, sizeof(key), " @g_%X_s(", ea);
    bool in_fn = false;
    std::string body;
    while (std::getline(in, line)) {
        if (!in_fn) {
            if (line.rfind("define ", 0) == 0 && line.find(key) != std::string::npos) in_fn = true;
            continue;
        }
        if (line == "}") break;
        body += line;
        body += "\n";
    }
    return body;
}

std::size_t countOf(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}

void checkIrShape(const char* path) {
    const std::string text = readFile(path);
    LIFT_CHECK(!text.empty());
    if (text.empty()) return;
    struct Root {
        std::uint32_t root;
        std::uint32_t site;
    };
    const Root roots[] = {
        {kEaXadd, kSiteXadd},
        {kEaXchg, kSiteXchg},
        {kEaCmpX, kSiteCmpX},
        {kEaLockOr, kSiteLockOr},
    };
    for (const Root& rt : roots) {
        const std::string body = dBody(text, rt.root);
        LIFT_CHECK(!body.empty());
        if (body.empty()) continue;
        // D 体不得退回 U 形状，也不得为 atomic 提交 fault_state（atomic 不是 x86 fault）。
        LIFT_CHECK(body.find("@lift_stop(ptr %cpu") == std::string::npos);
        LIFT_CHECK(body.find("ret i32 -2") == std::string::npos);
        LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_fault_commit"), 0u);
        // 恰一处 atomic 闸：@lift_proto_stop(..., i32 <site>, i32 9)（kLiftStopAtomic）。
        char pat[160];
        std::snprintf(pat, sizeof(pat), "call void @lift_proto_stop(ptr %%host, i32 %u, i32 9)",
                      rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
        LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_stop(ptr %host"), 1u);
        // status 1 / detail=site 的 `%g_<root>_out`（halt 冷块）。
        std::snprintf(pat, sizeof(pat), "insertvalue %%g_%X_out zeroinitializer, i32 1, 0", rt.root);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
        std::snprintf(pat, sizeof(pat), ", i32 %u, 1", rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
        // gate 读活 X86 的两个 host-only bool（经 `%host → HostCtx.cpu → X86` 派生的 `%cpu`）。
        std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%cpu, i64 %llu",
                      static_cast<unsigned long long>(L::x87layout::kGuestThreadIsMain));
        LIFT_CHECK(countOf(body, pat) >= 1u);
        std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%cpu, i64 %llu",
                      static_cast<unsigned long long>(L::x87layout::kAudioFeeder));
        LIFT_CHECK(countOf(body, pat) >= 1u);
        LIFT_CHECK(body.find(" = or i8 ") != std::string::npos);
        LIFT_CHECK(body.find(" = icmp eq i8 ") != std::string::npos);
        // 正常臂仍在（至少一条 `ret %g_<root>_out`）。
        std::snprintf(pat, sizeof(pat), "ret %%g_%X_out", rt.root);
        LIFT_CHECK(countOf(body, pat) >= 1u);
    }
}
#endif

// 每次调用前后 `fault_state_store` 不增（atomic 不 fault_commit）。
struct FaultSnap {
    std::uint64_t v;
    explicit FaultSnap(const L::proto::HostCtx* h) : v(L::proto::protoDabiStats().fault_state_store) {
        (void)h;
    }
    void check() const {
        LIFT_CHECK_EQ_I64(
            static_cast<std::int64_t>(L::proto::protoDabiStats().fault_state_store - v), 0);
    }
};

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-atomic-lifted";
#ifdef LIFT_C2_ATOMIC_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));
    LIFT_CHECK(h->cpu == &cpu);
    h->stats = true;  // fault_state_store 计数需要 opt-in

    std::uint8_t data[16] = {};
    LIFT_CHECK(m.placeData(kData, data, sizeof(data)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));
    m.mem.wr32(kStackTop - 4u, kResumeEa);

    // ---- 0x401000：lock xadd（main 放行）----
    {
        g_current_case = "c2-atomic/xadd-main";
        m.mem.wr32(kMemXadd, 0x00000100u);
        resetCall(h, kEaXadd, /*is_main=*/true, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x11111111u);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0x22222222u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x33333333u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000100u);  // 原子后 `mov ebx,esi`（旧 mem）
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00000100u);  // xadd 旧值
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);      // 原子后 `mov edi,ebp`
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsXadd);
        LIFT_CHECK_MEM_U32(m.mem, kMemXadd, 0x00000103u);
        checkPreservedCanonical(h);
    }

    // ---- 0x401100：xchg [mem]（main 放行；隐式 lock）----
    {
        g_current_case = "c2-atomic/xchg-main";
        m.mem.wr32(kMemXchg, 0x12345678u);
        resetCall(h, kEaXchg, /*is_main=*/true, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x11111111u);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0x22222222u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x33333333u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x12345678u);  // 原子后 `mov ebx,esi`
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x12345678u);  // xchg 旧 mem
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsEntry);  // xchg 不改 flags
        LIFT_CHECK_MEM_U32(m.mem, kMemXchg, 0xCAFEBABEu);
        checkPreservedCanonical(h);
    }

    // ---- 0x401200：lock cmpxchg 等臂（main 放行；C2-2 canonical）----
    {
        g_current_case = "c2-atomic/cmpxchg-equal-main";
        m.mem.wr32(kMemCmpX, 0x00000100u);
        resetCall(h, kEaCmpX, /*is_main=*/true, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x00000100u);  // 相等臂 EAX 不变
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0x22222222u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x33333333u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000100u);  // 原子后 `mov ebx,eax`
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00000200u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsCmpEq);
        LIFT_CHECK_MEM_U32(m.mem, kMemCmpX, 0x00000200u);  // 相等臂写入 SRC
        checkPreservedCanonical(h);
    }

    // ---- 0x401200：lock cmpxchg 不等臂（EAX ← DST；mem 不写）----
    {
        g_current_case = "c2-atomic/cmpxchg-ne-main";
        m.mem.wr32(kMemCmpX, 0x00000200u);
        resetCall(h, kEaCmpX, /*is_main=*/true, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x00000200u);  // 不等臂 EAX ← DST
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000200u);  // 原子后 `mov ebx,eax`
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00000200u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsCmpNe);
        LIFT_CHECK_MEM_U32(m.mem, kMemCmpX, 0x00000200u);  // 不等臂不写
        checkPreservedCanonical(h);
    }

    // ---- 0x401300：cmp 写 lazy flags + lock or（main 放行）----
    {
        g_current_case = "c2-atomic/or-main";
        m.mem.wr32(kMemOr, 0x00000010u);
        resetCall(h, kEaLockOr, /*is_main=*/true, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x11111111u);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0x22222222u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x33333333u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000001u);  // 原子后 `mov ebx,esi`
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00000001u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsOr);
        LIFT_CHECK_MEM_U32(m.mem, kMemOr, 0x00000011u);
        checkPreservedCanonical(h);
    }

    // ---- 非 main 且非 feeder：RMW 前 D halt（四个 root 都停；无 RMW 副作用）----
    {
        g_current_case = "c2-atomic/halt-xadd";
        m.mem.wr32(kMemXadd, 0x00000100u);
        resetCall(h, kEaXadd, /*is_main=*/false, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        f.check();
        checkAtomicHalt(h, r, kSiteXadd, 0x11111111u, 0x22222222u, 0x33333333u, kCurEbx,
                        0x00000003u, kSentinelEdi, kEflagsEntry);
        LIFT_CHECK_MEM_U32(m.mem, kMemXadd, 0x00000100u);  // RMW 没执行
    }
    {
        g_current_case = "c2-atomic/halt-xchg";
        m.mem.wr32(kMemXchg, 0x12345678u);
        resetCall(h, kEaXchg, /*is_main=*/false, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);
        f.check();
        checkAtomicHalt(h, r, kSiteXchg, 0x11111111u, 0x22222222u, 0x33333333u, kCurEbx,
                        0xCAFEBABEu, kSentinelEdi, kEflagsEntry);
        LIFT_CHECK_MEM_U32(m.mem, kMemXchg, 0x12345678u);
    }
    {
        g_current_case = "c2-atomic/halt-cmpxchg";
        m.mem.wr32(kMemCmpX, 0x00000100u);
        resetCall(h, kEaCmpX, /*is_main=*/false, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        f.check();
        // 0x401200 没有在原子前写 EBX ⇒ 当前 EBX 仍是入口值 0x44444444。
        checkAtomicHalt(h, r, kSiteCmpX, 0x00000100u, 0x22222222u, 0x33333333u, 0x44444444u,
                        0x00000200u, kSentinelEdi, kEflagsEntry);
        LIFT_CHECK_MEM_U32(m.mem, kMemCmpX, 0x00000100u);
    }
    {
        // 关键：halt 冷块的 EFLAGS 是 gate 之前的 **cmp 当前值 0x246**，不是入口 0x202。
        g_current_case = "c2-atomic/halt-lazy-flags";
        m.mem.wr32(kMemOr, 0x00000010u);
        resetCall(h, kEaLockOr, /*is_main=*/false, /*feeder=*/false);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);
        f.check();
        checkAtomicHalt(h, r, kSiteLockOr, 0x11111111u, 0x22222222u, 0x33333333u, kCurEbx,
                        0x00000001u, kSentinelEdi, kEflagsCmpEq);
        LIFT_CHECK_MEM_U32(m.mem, kMemOr, 0x00000010u);
    }

    // ---- feeder 豁免（main=0, feeder=1）：gate 放行，RMW 执行 ----
    {
        g_current_case = "c2-atomic/feeder-xadd";
        m.mem.wr32(kMemXadd, 0x00000100u);
        resetCall(h, kEaXadd, /*is_main=*/false, /*feeder=*/true);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000100u);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00000100u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsXadd);
        LIFT_CHECK_MEM_U32(m.mem, kMemXadd, 0x00000103u);
    }
    {
        g_current_case = "c2-atomic/feeder-cmpxchg";
        m.mem.wr32(kMemCmpX, 0x00000100u);
        resetCall(h, kEaCmpX, /*is_main=*/false, /*feeder=*/true);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        f.check();
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x00000100u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00000100u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsCmpEq);
        LIFT_CHECK_MEM_U32(m.mem, kMemCmpX, 0x00000200u);
    }

#ifdef LIFT_C2_ATOMIC_LL
    // ---- 生成 IR 形状（D 体内一处 atomic D halt；无 fault_commit / U lift_stop / ret -2）----
    g_current_case = "c2-atomic/ir-shape";
    checkIrShape(LIFT_C2_ATOMIC_LL);
#endif
#else
    LIFT_SKIP("synthetic PE C2-4 atomic fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-atomic-lifted");
}
