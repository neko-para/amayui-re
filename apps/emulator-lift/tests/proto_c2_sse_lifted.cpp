// C2-5 lifted fixture：**生成物**的 SSE D 化（gate closure-only + 对齐失败 D halt + XMM 走活 X86）。
//
// 夹具来源：`tools/make-c2-sse-pe.mjs` 的合成 PE。五个 D root（`--proto-dabi` 列表）：
//   · 0x401000：`mov ebp,0x11223344 ; movaps xmm0,[0x00403000] ; mov edi,ebp ; ret`
//     （EA=0x401005）对齐 m128 源 → 成功搬进**活** `X86.xmm[0]`（不是 `HostCtx.state.x`）。
//   · 0x401100：`mov ebp,0x11223344 ; cmp ecx,ecx ; movdqa [0x00403010],xmm1 ; mov edi,ebp ; ret`
//     （EA=0x401107）对齐 m128 目的 → 从活 `X86.xmm[1]` 搬进内存；cmp 让当前 EFLAGS=0x246。
//   · 0x401200：`... mov ebx,0x55667788 ; cmp ecx,ecx ; movdqa xmm0,[0x00403004] ; mov edi,ebp ; ret`
//     （EA=0x40120C）**未对齐 m128 源** ⇒ 对齐失败 D halt（status=1、kind=8、当前 9 槽/EFLAGS、
//     无搬移副作用、`fault_state_store` +1、`fault_commit` 走 helper 的 SseAlign true 口径）。
//   · 0x401300：`mov ebp,0x11223344 ; cmp ecx,ecx ; movaps [0x00403024],xmm1 ; mov edi,ebp ; ret`
//     （EA=0x401307）**未对齐 m128 目的** ⇒ 对齐失败 D halt（内存一个字节不改）。
//   · 0x401400：`mov ebp,0x11223344 ; movsd xmm2,[0x00403034] ; mov edi,ebp ; ret`
//     （EA=0x401405）movsd 非对齐分支：无 16B 对齐门；m64 源 ⇒ 高 64 位清 0。
//
// 判据（红 = SSE D gate / 对齐 halt / XMM 路径 / mid-block 恢复错）：
//   · 对齐臂：搬移结果取**活** `cpu.xmm`（不是 stale `HostCtx.state.x`），SSE 之后同块 guest 指令
//     继续（EDI=当前 EBP，NOT 入口哨兵）；flags 不被 SSE 改；status=0、ret 弹栈。
//   · 未对齐臂：status=1、EIP=SSE EA、canonical 9 槽（含当前 EFLAGS=0x246，NOT 入口 0x202）与
//     EIP 当前；目的 XMM / 目的内存不变（无搬移副作用）；EDI 保持入口哨兵（halt 后不再执行）；
//     `fault_state_store` +1（`kLiftStopSseAlign` 是 helper 的真 fault 口径）；`X86.running=false`
//     且 `stop_why` 是 SseAlign 文案。
//   · 生成 IR（`LIFT_C2_SSE_LL`）：对齐 `movdqa/movaps + mem` 的 D 体各恰一处
//     `@lift_proto_stop(ptr %host, i32 <EA>, i32 8)` 与 `@lift_proto_fault_commit(ptr %host)`；
//     **无** `@lift_stop(ptr %cpu` / `ret i32 -2`；XMM 走 `%cpu`（prelude 从 `HostCtx.cpu` 派生），
//     不读 `%st`（= `HostCtx.state`）的 xmm 偏移。movsd root 无 halt 形状。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_sse_stub.cpp`（`LIFT_C2_SSE_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：单根（!closure）SSE 仍被门拒；C2-7 intrinsic / C1b。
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
extern "C" L::proto::GuestRet g_401400(void* host, void* mem, std::uint32_t ret_ea);

namespace {

constexpr std::uint32_t kStackTop = 0x00410000u;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kData = 0x00403000u;
constexpr std::uint32_t kAlignedLoadSrc = 0x00403000u;
constexpr std::uint32_t kAlignedStoreDst = 0x00403010u;
constexpr std::uint32_t kMisalignedDst = 0x00403024u;
constexpr std::uint32_t kMovsdSrc = 0x00403034u;
constexpr std::uint32_t kEaAlignedLoad = 0x00401000u;
constexpr std::uint32_t kEaAlignedStore = 0x00401100u;
constexpr std::uint32_t kEaMisalignedSrc = 0x00401200u;
constexpr std::uint32_t kEaMisalignedDst = 0x00401300u;
constexpr std::uint32_t kEaMovsd = 0x00401400u;
constexpr std::uint32_t kSiteAlignedLoad = 0x00401005u;
constexpr std::uint32_t kSiteAlignedStore = 0x00401107u;
constexpr std::uint32_t kSiteMisalignedSrc = 0x0040120Cu;
constexpr std::uint32_t kSiteMisalignedDst = 0x00401307u;
constexpr std::uint32_t kSiteMovsd = 0x00401405u;

constexpr std::uint32_t kSentinelEsi = 0x66666666u;
constexpr std::uint32_t kSentinelEdi = 0x77777777u;
constexpr std::uint32_t kCurEbp = 0x11223344u;
constexpr std::uint32_t kCurEbx = 0x55667788u;
constexpr std::uint32_t kEflagsEntry = 0x00000202u;
constexpr std::uint32_t kEflagsCmpEq = 0x00000246u;

// `kLiftStopSseAlign` 的 `lift_stop` 文案（`aot/lift_abi.cpp`）。
constexpr const char* kSseWhy =
    "MOVAPS/MOVDQA 的 m128 操作数未按 16 字节对齐（SDM：对齐违例 #GP）";

// 活 XMM 与 stale `HostCtx.state.x` 的哨兵（必须不同）。
constexpr std::uint32_t kXmmLoadDwords[4] = {0x13121110u, 0x17161514u, 0x1B1A1918u, 0x1F1E1D1Cu};
constexpr std::uint32_t kXmmStoreDwords[4] = {0x93929190u, 0x97969594u, 0x9B9A9998u, 0x9F9E9D9Cu};
constexpr std::uint32_t kXmmSentinelDwords[4] = {0xDEADBEEFu, 0xCAFEBABEu, 0x0BADF00Du,
                                                 0xFEEDFACEu};
constexpr std::uint64_t kStaleXmm0Lo = 0x0123456789ABCDEFull;
constexpr std::uint64_t kStaleXmm0Hi = 0x1111222233334444ull;
constexpr std::uint64_t kStaleXmm1Lo = 0x2423222120191817ull;
constexpr std::uint64_t kStaleXmm1Hi = 0x3433323130292827ull;
constexpr std::uint64_t kStaleXmm2Lo = 0x4544434241403F3Eull;
constexpr std::uint64_t kStaleXmm2Hi = 0x5554535251504F4Eull;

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
    // HostCtx.state.x 是**陈旧 canonical**；XMM 活状态在 `X86.xmm`（经 `%cpu`）。
    h->state.x.q[0][0] = kStaleXmm0Lo;
    h->state.x.q[0][1] = kStaleXmm0Hi;
    h->state.x.q[1][0] = kStaleXmm1Lo;
    h->state.x.q[1][1] = kStaleXmm1Hi;
    h->state.x.q[2][0] = kStaleXmm2Lo;
    h->state.x.q[2][1] = kStaleXmm2Hi;
    h->state.f.cw = 0x037Fu;
    h->state.f.sw = 0x0000u;
    h->state.f.top = 0x00u;
    h->state.f.tag = 0xFFFFu;
}

void resetCall(L::proto::HostCtx* h, std::uint32_t eip) {
    resetState(h, eip);
    L::X86& cpu = *h->cpu;
    cpu.running = true;
    cpu.stop_kind = L::HostStopKind::None;
    cpu.stop_why = nullptr;
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j) cpu.xmm[i][j] = 0u;
    cpu.mxcsr = 0x1F80u;
}

void setXmm(L::proto::HostCtx* h, int reg, const std::uint32_t dwords[4]) {
    for (int i = 0; i < 4; ++i) h->cpu->xmm[reg][i] = dwords[i];
}

void checkPreservedCanonical(const L::proto::HostCtx* h) {
    LIFT_CHECK_EQ_U32(h->state.s.seg[0], 0xA1A2u);
    LIFT_CHECK_EQ_U32(h->state.s.seg[1], 0xB3B4u);
    LIFT_CHECK_EQ_U32(h->state.f.cw, 0x037Fu);
    LIFT_CHECK_EQ_U32(h->state.f.sw, 0x0000u);
    LIFT_CHECK_EQ_U32(h->state.f.top, 0x00u);
    LIFT_CHECK_EQ_U32(h->state.f.tag, 0xFFFFu);
    // stale canonical XMM 一个 bit 都不动（活 XMM 在 `X86.xmm`）。
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[0][0] & 0xFFFFFFFFull),
                      static_cast<std::uint32_t>(kStaleXmm0Lo & 0xFFFFFFFFull));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[0][0] >> 32),
                      static_cast<std::uint32_t>(kStaleXmm0Lo >> 32));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[1][0] & 0xFFFFFFFFull),
                      static_cast<std::uint32_t>(kStaleXmm1Lo & 0xFFFFFFFFull));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[1][0] >> 32),
                      static_cast<std::uint32_t>(kStaleXmm1Lo >> 32));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[2][0] & 0xFFFFFFFFull),
                      static_cast<std::uint32_t>(kStaleXmm2Lo & 0xFFFFFFFFull));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(h->state.x.q[2][0] >> 32),
                      static_cast<std::uint32_t>(kStaleXmm2Lo >> 32));
}

void checkNormalRet(const L::proto::HostCtx* h, const L::proto::GuestRet& r) {
    LIFT_CHECK_EQ_U32(r.status, 0u);
    LIFT_CHECK_EQ_U32(r.detail, 0u);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
}

// SSE 对齐失败 D halt：status=1、EIP=EA、当前 9 槽（含 cmp 的当前 EFLAGS 0x246）、EDI 未继续。
void checkSseHalt(const L::proto::HostCtx* h, const L::proto::GuestRet& r, std::uint32_t site,
                  std::uint32_t ebx, std::uint32_t edi) {
    LIFT_CHECK_EQ_U32(r.status, 1u);
    // detail=EA 由生成 IR `insertvalue ..., i32 <site>, 1` 与 canonical EIP=EA 证明（%GuestRet
    // ABI 的 C 返回槽在 C++ 读不到 w1；既有形状）。
    LIFT_CHECK_EQ_U32(h->state.r.eip, site);
    LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x11111111u);
    LIFT_CHECK_EQ_U32(h->state.r.r[1], 0x22222222u);
    LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x33333333u);
    LIFT_CHECK_EQ_U32(h->state.r.r[3], ebx);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop - 4u);  // 没继续走 ret
    LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);         // 当前值，不是入口哨兵
    LIFT_CHECK_EQ_U32(h->state.r.r[6], kSentinelEsi);
    LIFT_CHECK_EQ_U32(h->state.r.r[7], edi);             // halt 后不可达 `mov edi,ebp`
    LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsCmpEq);  // 当前 cmp 值，不是入口 0x202
    checkPreservedCanonical(h);
    LIFT_CHECK(!h->cpu->running);
    LIFT_CHECK(h->cpu->stop_why != nullptr && std::strcmp(h->cpu->stop_why, kSseWhy) == 0);
}

#ifdef LIFT_C2_SSE_LL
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
        bool halts;  // movdqa/movaps + mem ⇒ 对齐失败冷块；movsd 无
    };
    const Root roots[] = {
        {kEaAlignedLoad, kSiteAlignedLoad, true},
        {kEaAlignedStore, kSiteAlignedStore, true},
        {kEaMisalignedSrc, kSiteMisalignedSrc, true},
        {kEaMisalignedDst, kSiteMisalignedDst, true},
        {kEaMovsd, kSiteMovsd, false},
    };
    for (const Root& rt : roots) {
        const std::string body = dBody(text, rt.root);
        LIFT_CHECK(!body.empty());
        if (body.empty()) continue;
        // D 体不得退回 U 形状。
        LIFT_CHECK(body.find("@lift_stop(ptr %cpu") == std::string::npos);
        LIFT_CHECK(body.find("ret i32 -2") == std::string::npos);
        // `%cpu` prelude 由 `cpuGep` 触发；XMM 经活 `X86.xmm`（`%cpu`），不读 `%st` 的 xmm 偏移。
        LIFT_CHECK(body.find("%pd_cpu_host = getelementptr i8, ptr %host, i64 272") != std::string::npos);
        LIFT_CHECK(body.find("%cpu = load ptr, ptr %pd_cpu_host, align 8") != std::string::npos);
        char pat[160];
        for (int reg = 0; reg < 8; ++reg) {
            const std::uint64_t off =
                L::x87layout::kXmm + L::x87layout::kXmmStride * static_cast<std::uint64_t>(reg);
            std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%st, i64 %llu",
                          static_cast<unsigned long long>(off));
            LIFT_CHECK_EQ_U32(countOf(body, pat), 0u);
        }
        if (rt.halts) {
            // 对齐失败冷块：恰一处 proto_stop（kind=8）+ fault_commit + status 1。
            std::snprintf(pat, sizeof(pat), "call void @lift_proto_stop(ptr %%host, i32 %u, i32 8)",
                          rt.site);
            LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
            LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_stop(ptr %host"), 1u);
            LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_fault_commit(ptr %host)"), 1u);
            std::snprintf(pat, sizeof(pat), "insertvalue %%g_%X_out zeroinitializer, i32 1, 0",
                          rt.root);
            LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
            std::snprintf(pat, sizeof(pat), ", i32 %u, 1", rt.site);
            LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
        } else {
            LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_stop("), 0u);
            LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_fault_commit("), 0u);
        }
        // 正常臂仍在（至少一条 `ret %g_<root>_out`）。
        std::snprintf(pat, sizeof(pat), "ret %%g_%X_out", rt.root);
        LIFT_CHECK(countOf(body, pat) >= 1u);
    }
    // XMM 偏移确实经 `%cpu`：aligned load/store 两站点各有一处 `%cpu+136/152`。
    {
        const std::string b0 = dBody(text, kEaAlignedLoad);
        const std::string b1 = dBody(text, kEaAlignedStore);
        const std::string b2 = dBody(text, kEaMisalignedSrc);
        const std::string b3 = dBody(text, kEaMisalignedDst);
        const std::string b4 = dBody(text, kEaMovsd);
        char pat[160];
        std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%cpu, i64 %llu",
                      static_cast<unsigned long long>(L::x87layout::kXmm));
        LIFT_CHECK(countOf(b0, pat) >= 1u);
        LIFT_CHECK(countOf(b2, pat) >= 1u);
        std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%cpu, i64 %llu",
                      static_cast<unsigned long long>(L::x87layout::kXmm + L::x87layout::kXmmStride));
        LIFT_CHECK(countOf(b1, pat) >= 1u);
        LIFT_CHECK(countOf(b3, pat) >= 1u);
        std::snprintf(pat, sizeof(pat), "getelementptr i8, ptr %%cpu, i64 %llu",
                      static_cast<unsigned long long>(L::x87layout::kXmm +
                                                      2u * L::x87layout::kXmmStride));
        LIFT_CHECK(countOf(b4, pat) >= 1u);
    }
}
#endif

// 每次调用前后 `fault_state_store` 的变化（SSE 对齐失败是真 fault ⇒ +1；正常臂 +0）。
struct FaultSnap {
    std::uint64_t v;
    explicit FaultSnap(const L::proto::HostCtx* h) : v(L::proto::protoDabiStats().fault_state_store) {
        (void)h;
    }
    void checkDelta(std::int64_t delta) const {
        LIFT_CHECK_EQ_I64(
            static_cast<std::int64_t>(L::proto::protoDabiStats().fault_state_store - v), delta);
    }
};

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-sse-lifted";
#ifdef LIFT_C2_SSE_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));
    LIFT_CHECK(h->cpu == &cpu);
    h->stats = true;  // fault_state_store 计数需要 opt-in

    std::uint8_t data[64] = {};
    for (int i = 0; i < 64; ++i) data[i] = static_cast<std::uint8_t>(0x10 + i);
    LIFT_CHECK(m.placeData(kData, data, sizeof(data)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));
    m.mem.wr32(kStackTop - 4u, kResumeEa);

    // ---- 0x401000：对齐 movaps 读 m128 → 活 X86.xmm[0]；SSE 后 guest 指令继续 ----
    {
        g_current_case = "c2-sse/aligned-movaps-load";
        std::uint8_t pattern[16] = {};
        for (int i = 0; i < 16; ++i) pattern[i] = static_cast<std::uint8_t>(0x10 + i);
        LIFT_CHECK(m.placeData(kAlignedLoadSrc, pattern, sizeof(pattern)));
        resetCall(h, kEaAlignedLoad);
        setXmm(h, 0, kXmmSentinelDwords);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        f.checkDelta(0);
        checkNormalRet(h, r);
        for (int i = 0; i < 4; ++i) LIFT_CHECK_EQ_U32(cpu.xmm[0][i], kXmmLoadDwords[i]);
        LIFT_CHECK_NE_U32(cpu.xmm[0][0], kXmmSentinelDwords[0]);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);  // SSE 后 `mov edi,ebp` 继续
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsEntry);  // movaps 不改 flags
        checkPreservedCanonical(h);
    }

    // ---- 0x401100：对齐 movdqa 写 m128 ← 活 X86.xmm[1]；flags 当前 0x246 ----
    {
        g_current_case = "c2-sse/aligned-movdqa-store";
        std::uint8_t sentinel[16] = {};
        for (int i = 0; i < 16; ++i) sentinel[i] = 0xAAu;
        LIFT_CHECK(m.placeData(kAlignedStoreDst, sentinel, sizeof(sentinel)));
        resetCall(h, kEaAlignedStore);
        setXmm(h, 1, kXmmStoreDwords);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);
        f.checkDelta(0);
        checkNormalRet(h, r);
        for (int i = 0; i < 4; ++i)
            LIFT_CHECK_EQ_U32(m.mem.rd32(kAlignedStoreDst + 4u * i), kXmmStoreDwords[i]);
        for (int i = 0; i < 4; ++i) LIFT_CHECK_EQ_U32(cpu.xmm[1][i], kXmmStoreDwords[i]);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsCmpEq);
        checkPreservedCanonical(h);
    }

    // ---- 0x401200：未对齐 m128 源 ⇒ 对齐失败 D halt（kind=8；当前 9 槽/EFLAGS；无搬移）----
    {
        g_current_case = "c2-sse/misaligned-source-halt";
        resetCall(h, kEaMisalignedSrc);
        setXmm(h, 0, kXmmSentinelDwords);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        f.checkDelta(1);  // kLiftStopSseAlign 走 helper 的 fault_commit 真 fault 口径
        checkSseHalt(h, r, kSiteMisalignedSrc, kCurEbx, kSentinelEdi);
        for (int i = 0; i < 4; ++i) LIFT_CHECK_EQ_U32(cpu.xmm[0][i], kXmmSentinelDwords[i]);
    }

    // ---- 0x401300：未对齐 m128 目的 ⇒ 对齐失败 D halt；内存一个字节不改 ----
    {
        g_current_case = "c2-sse/misaligned-dest-halt";
        std::uint8_t sentinel[16] = {};
        for (int i = 0; i < 16; ++i) sentinel[i] = 0xBBu;
        LIFT_CHECK(m.placeData(kMisalignedDst, sentinel, sizeof(sentinel)));
        resetCall(h, kEaMisalignedDst);
        setXmm(h, 1, kXmmStoreDwords);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);
        f.checkDelta(1);
        checkSseHalt(h, r, kSiteMisalignedDst, 0x44444444u, kSentinelEdi);
        for (int i = 0; i < 4; ++i)
            LIFT_CHECK_EQ_U32(m.mem.rd32(kMisalignedDst + 4u * i), 0xBBBBBBBBu);
        for (int i = 0; i < 4; ++i) LIFT_CHECK_EQ_U32(cpu.xmm[1][i], kXmmStoreDwords[i]);
    }

    // ---- 0x401400：movsd 非对齐分支（无 16B 对齐门；m64 源高 64 位清 0；活 XMM）----
    {
        g_current_case = "c2-sse/movsd-nonaligned-live";
        const std::uint8_t src8[8] = {0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B};
        LIFT_CHECK(m.placeData(kMovsdSrc, src8, sizeof(src8)));
        resetCall(h, kEaMovsd);
        setXmm(h, 2, kXmmSentinelDwords);
        const FaultSnap f(h);
        const L::proto::GuestRet r = g_401400(h, m.mem.host(0), kResumeEa);
        f.checkDelta(0);
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(cpu.xmm[2][0], 0x47464544u);
        LIFT_CHECK_EQ_U32(cpu.xmm[2][1], 0x4B4A4948u);
        LIFT_CHECK_EQ_U32(cpu.xmm[2][2], 0u);  // legacy m64 源 ⇒ DEST[127:64] 清 0
        LIFT_CHECK_EQ_U32(cpu.xmm[2][3], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, kEflagsEntry);
        checkPreservedCanonical(h);
    }

#ifdef LIFT_C2_SSE_LL
    // ---- 生成 IR 形状（D 体 SSE halt / XMM 经 %cpu / 无 U 形状）----
    g_current_case = "c2-sse/ir-shape";
    checkIrShape(LIFT_C2_SSE_LL);
#endif
#else
    LIFT_SKIP("synthetic PE C2-5 SSE fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-sse-lifted");
}
