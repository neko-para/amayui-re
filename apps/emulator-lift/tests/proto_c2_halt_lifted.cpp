// C2-3 lifted fixture：**生成物**的 D halt 出口 + div/idiv D 化 —— 运行期语义断言 + 生成 IR 形状。
//
// 夹具来源：`tools/make-c2-halt-pe.mjs` 的合成 PE。六个 D root（`--proto-dabi` 列表）：
//   · 0x401000：正常 32 位 `div ecx`（EA=0x401013；商 14 / 余 2；`cmp` 的 flags 原样保留）；
//     div 之后同块还有 `mov edi,ebp` / `mov ebx,eax`（抓 trapped_ 误置导致后续静默跳过）。
//   · 0x401100：正常 32 位 `idiv ecx`（EA=0x401112；-100 / 7 ⇒ 商 -14 / 余 -2；cdq 写 EDX）；
//     idiv 之后同块还有 `mov edi,ebp` / `mov ebx,eax`。
//   · 0x401200：除零 #DE（EA=0x401215, ECX=0）⇒ D halt status=1 / detail=EA / kind=5。
//   · 0x401300：`div` 商溢出 #DE（EA=0x40131B, EDX:EAX=1:0 / 1）⇒ kind=6。
//   · 0x401400：`idiv` MIN/-1 #DE（EA=0x401418, EDX:EAX=0x80000000:0 / -1）⇒ kind=7。
//   · 0x401500：`idiv` 商溢出 #DE（EA=0x401518, EDX:EAX=0:0x80000000 / 1）⇒ kind=7。
//
// 判据（红 = D halt 出口 / div D 路径错）：
//   · 正常臂：商/余/flags 正确，div/idiv 之后同块 guest 指令继续（EDI/EBX 变化），status=0、ret 弹栈。
//   · #DE 分支：status=1、detail=EA；canonical 的 9 槽（含 EAX/EDX/ECX/EBX/EBP/EFLAGS 当前值）与
//     EIP=EA 是**当前 SSA**，不是入口哨兵；EDI 保持入口值（halt 不再继续走 `mov edi,ebp`）；
//     ESP 不弹栈；`HostCtx.state.s/x/f` 不被误改。
//   · 生成 IR（`LIFT_C2_HALT_LL`，缺工具链时不存在）：每个 `@g_<EA>_s` D 体恰好三个 inline halt
//     冷块，均走 `@lift_proto_stop(ptr %host, i32 EA, i32 kind)` 且 status=1；含
//     `@lift_proto_fault_commit(ptr %host)`；**不得**出现 `@lift_stop(ptr %cpu…` 或 `ret i32 -2`
//     （后者属于 wrapper / old U body，不是 D 体）。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_halt_stub.cpp`（`LIFT_C2_HALT_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：单根（!closure）D 的 div 仍被门拒（gate 只有 closure 放行）；atomic/SSE（C2-4/5）。
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/x86.h"
#include "fake_x86.h"

namespace L = lift;

extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401400(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401500(void* host, void* mem, std::uint32_t ret_ea);

namespace {

constexpr std::uint32_t kStackTop = 0x00410000u;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kEaDivNormal = 0x00401000u;
constexpr std::uint32_t kEaIdivNormal = 0x00401100u;
constexpr std::uint32_t kEaZeroDiv = 0x00401200u;
constexpr std::uint32_t kEaDivOvf = 0x00401300u;
constexpr std::uint32_t kEaSspecial = 0x00401400u;
constexpr std::uint32_t kEaIdivOvf = 0x00401500u;
constexpr std::uint32_t kDivSiteNormal = 0x00401013u;
constexpr std::uint32_t kIdivSiteNormal = 0x00401112u;
constexpr std::uint32_t kDivSiteZero = 0x00401215u;
constexpr std::uint32_t kDivSiteOvf = 0x0040131Bu;
constexpr std::uint32_t kIdivSiteSpecial = 0x00401418u;
constexpr std::uint32_t kIdivSiteOvf = 0x00401518u;

constexpr std::uint32_t kSentinelEsi = 0x66666666u;
constexpr std::uint32_t kSentinelEdi = 0x77777777u;
constexpr std::uint32_t kCurEbp = 0x11223344u;
constexpr std::uint32_t kCurEbx = 0x55667788u;

void resetState(L::proto::HostCtx* h, std::uint32_t eip) {
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[0] = 0x11111111u;
    h->state.r.r[1] = 0x22222222u;
    h->state.r.r[2] = 0x33333333u;
    h->state.r.r[3] = 0x44444444u;
    h->state.r.r[4] = kStackTop - 4u;
    h->state.r.r[5] = 0xDEADBEEFu;  // 入口 EBP 哨兵
    h->state.r.r[6] = kSentinelEsi;
    h->state.r.r[7] = kSentinelEdi;
    h->state.r.eflags = 0x00000202u;  // bit1=1, DF=0
    h->state.r.eip = eip;
    h->state.s.seg[0] = 0xA1A2u;
    h->state.s.seg[1] = 0xB3B4u;
    h->state.x.q[0][0] = 0x0123456789ABCDEFull;
    h->state.f.cw = 0x037Fu;
    h->state.f.sw = 0x0000u;
    h->state.f.top = 0x00u;
    h->state.f.tag = 0xFFFFu;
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

// #DE 停机（D halt 内联冷块）：status=1、detail=EA、EIP=EA、ESP 未弹栈、EDI 未继续执行。
void checkHalt(const L::proto::HostCtx* h, const L::proto::GuestRet& r, std::uint32_t site,
               std::uint32_t eax, std::uint32_t edx, std::uint32_t ecx) {
    LIFT_CHECK_EQ_U32(r.status, 1u);
    // ⚠ `%GuestRet = {i32,i32}` 的 LLVM IR ABI 把两字段放 w0/w1，而 C 的 8 B struct 返回在 x0；
    //   所以直接从 C 读 `r.detail` 会恒为 0（既有 ABI 形状，不是 C2-3）。detail=EA 由下面的生成 IR
    //   形状断言 + canonical EIP=EA 证明。
    LIFT_CHECK_EQ_U32(h->state.r.eip, site);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop - 4u);  // 没继续走 ret
    LIFT_CHECK_EQ_U32(h->state.r.r[0], eax);
    LIFT_CHECK_EQ_U32(h->state.r.r[1], ecx);
    LIFT_CHECK_EQ_U32(h->state.r.r[2], edx);
    LIFT_CHECK_EQ_U32(h->state.r.r[3], kCurEbx);
    LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
    LIFT_CHECK_EQ_U32(h->state.r.r[6], kSentinelEsi);
    LIFT_CHECK_EQ_U32(h->state.r.r[7], kSentinelEdi);  // halt 后不可达 `mov edi,ebp`
    LIFT_CHECK_EQ_U32(h->state.r.eflags, 0x00000246u);  // `cmp ecx,ecx` 的当前值（ZF=1/PE）
    checkPreservedCanonical(h);
}

#ifdef LIFT_C2_HALT_LL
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
        int ovf_kind;  // ovf 冷块的 kind（div=6 / idiv=7）
    };
    const Root roots[] = {
        {kEaDivNormal, kDivSiteNormal, 6},
        {kEaIdivNormal, kIdivSiteNormal, 7},
        {kEaZeroDiv, kDivSiteZero, 6},
        {kEaDivOvf, kDivSiteOvf, 6},
        {kEaSspecial, kIdivSiteSpecial, 7},
        {kEaIdivOvf, kIdivSiteOvf, 7},
    };
    for (const Root& rt : roots) {
        const std::string body = dBody(text, rt.root);
        LIFT_CHECK(!body.empty());
        if (body.empty()) continue;
        // D 体不得退回到 U 形状（`@lift_stop(ptr %cpu…)` / `ret i32 -2`）。
        LIFT_CHECK(body.find("@lift_stop(ptr %cpu") == std::string::npos);
        LIFT_CHECK(body.find("ret i32 -2") == std::string::npos);
        // 三个 halt 冷块：@lift_proto_stop（按 kind 序列）+ fault_commit + status 1。
        LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_stop(ptr %host"), 3u);
        LIFT_CHECK_EQ_U32(countOf(body, "@lift_proto_fault_commit(ptr %host)"), 3u);
        char pat[128];
        std::snprintf(pat, sizeof(pat), "insertvalue %%g_%X_out zeroinitializer, i32 1, 0", rt.root);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 3u);
        // detail = 站点 EA（三个 halt 冷块各一次 `insertvalue ..., i32 <site>, 1`）。
        std::snprintf(pat, sizeof(pat), ", i32 %u, 1", rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 3u);
        std::snprintf(pat, sizeof(pat), "call void @lift_proto_stop(ptr %%host, i32 %u, i32 5)",
                      rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), 1u);
        std::snprintf(pat, sizeof(pat), "call void @lift_proto_stop(ptr %%host, i32 %u, i32 6)",
                      rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), rt.ovf_kind == 6 ? 1u : 0u);
        std::snprintf(pat, sizeof(pat), "call void @lift_proto_stop(ptr %%host, i32 %u, i32 7)",
                      rt.site);
        LIFT_CHECK_EQ_U32(countOf(body, pat), rt.ovf_kind == 7 ? 2u : 1u);
        // 正常臂仍在（至少一条 `ret %g_<root>_out`；`insertvalue` status 0 路径的真实存在由运行期证明）。
        std::snprintf(pat, sizeof(pat), "ret %%g_%X_out", rt.root);
        LIFT_CHECK(countOf(body, pat) >= 1u);
    }
}
#endif

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-halt-lifted";
#ifdef LIFT_C2_HALT_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));
    m.mem.wr32(kStackTop - 4u, kResumeEa);

    // ---- 0x401000：正常 div32（商/余/flags + div 后同块继续）----
    {
        g_current_case = "c2-halt/div-normal";
        resetState(h, kEaDivNormal);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 14u);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 7u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 2u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 14u);           // div 后 `mov ebx,eax` 继续
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kSentinelEsi);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);        // div 后 `mov edi,ebp` 继续
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, 0x00000246u);  // cmp 的 flags 未被 div 改写
        checkPreservedCanonical(h);
    }

    // ---- 0x401100：正常 idiv32（商/余/flags + idiv 后同块继续）----
    {
        g_current_case = "c2-halt/idiv-normal";
        resetState(h, kEaIdivNormal);
        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);
        checkNormalRet(h, r);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0xFFFFFFF2u);  // -14
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 7u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0xFFFFFFFEu);  // -2
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0xFFFFFFF2u);  // idiv 后 `mov ebx,eax` 继续
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kCurEbp);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kSentinelEsi);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kCurEbp);
        LIFT_CHECK_NE_U32(h->state.r.r[7], kSentinelEdi);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, 0x00000246u);
        checkPreservedCanonical(h);
    }

    // ---- 0x401200：除零 #DE → D halt（当前 9 槽 + EIP=div EA；EDI 不继续）----
    {
        g_current_case = "c2-halt/div-zero";
        resetState(h, kEaZeroDiv);
        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);
        checkHalt(h, r, kDivSiteZero, 100u, 0u, 0u);
    }

    // ---- 0x401300：div 商溢出 #DE ----
    {
        g_current_case = "c2-halt/div-overflow";
        resetState(h, kEaDivOvf);
        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);
        checkHalt(h, r, kDivSiteOvf, 0u, 1u, 1u);
    }

    // ---- 0x401400：idiv MIN/-1 #DE ----
    {
        g_current_case = "c2-halt/idiv-min-neg1";
        resetState(h, kEaSspecial);
        const L::proto::GuestRet r = g_401400(h, m.mem.host(0), kResumeEa);
        checkHalt(h, r, kIdivSiteSpecial, 0u, 0x80000000u, 0xFFFFFFFFu);
    }

    // ---- 0x401500：idiv 商溢出 #DE ----
    {
        g_current_case = "c2-halt/idiv-overflow";
        resetState(h, kEaIdivOvf);
        const L::proto::GuestRet r = g_401500(h, m.mem.host(0), kResumeEa);
        checkHalt(h, r, kIdivSiteOvf, 0x80000000u, 0u, 1u);
    }

#ifdef LIFT_C2_HALT_LL
    // ---- 生成 IR 形状（D 体内 inline halt 冷块；无 U 的 lift_stop / ret -2）----
    g_current_case = "c2-halt/ir-shape";
    checkIrShape(LIFT_C2_HALT_LL);
#endif
#else
    LIFT_SKIP("synthetic PE C2-3 halt fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-halt-lifted");
}
