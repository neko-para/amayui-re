// C2-6 lifted fixture：**生成物**的 D→D call live-in（canonical 触碰之后的 9 槽当前值）——
// 运行期语义断言。
//
// 夹具来源：`tools/make-c2-dcall-pe.mjs` 的合成 PE。三个 D root（`--proto-dabi` 列表）：
//   · 0x401000 = A1：`mov ebp,0x11223344 ; rep movsd ; call 0x401100 ; ret`
//     —— 同块先 `rep movsd`（`syncBeforeHostCall()` 9 槽写 canonical + `@lift_proto_rep_bulk` +
//        `st_done` 9 槽 reload），再 `call` 另一个 D root B。旧生成器在此站点命中
//        `D-D site in bb_401000 touches canonical before the call`；新判据要求 9 槽 live-in 是当前值。
//   · 0x401100 = B：`mov eax,[esp] ; mov ebx,esi ; mov edx,edi ; mov edi,ebp ; ret`
//     —— 被调 D root：读 A 的 call 压入的返回地址；把收到的 ESI/EDI/EBP 写进 A 能观察到的输出槽。
//   · 0x401200 = A2：`mov ebp,0x55667788 ; shl dword ptr [0x403300],cl ; call 0x401100 ; ret`
//     —— 同块 C2-2 invalidate（spill→invalidate→reload）之后再 call；EBP 当前值与 shl 后的
//        EFLAGS 必须传到 B。
//
// 判据（红 = D→D call 的 live-in 是 stale 入口值 / 返回地址 / ret / status / ESP / EIP 错）：
//   · A1：入口 ECX=2 / ESI=0x403100 / EDI=0x403200 / EBP 哨兵；`rep movsd` 之后 ECX=0、ESI=EDI=+8、
//     EBP=0x11223344。B 收到的 live-in 必须是这些**当前值**：
//     EBX=ESI+8、EDX=EDI+8、EDI=EBP=0x11223344，而不是入口哨兵；EAX 必须是 call 压入的返回地址
//     0x40100C（B 的 `mov eax,[esp]`）；ECX/ESI/EBP 逐项断言。
//   · A2：入口 EBP 哨兵、flags 哨兵；`mov ebp,0x55667788` + `shl [0x403300],cl`（CL=1、
//     [mem]=0x80000000 ⇒ 结果 0，CF=1、ZF=1、SF=0、PF=1、OF=1）之后 call B。B 收到的 EBP 当前值
//     和**当前 EFLAGS**必须经 live-in 传过去，再由 B 的 ret 原样回来（B 不写 flags）：
//     出口 EBP/EDI=0x55667788（≠入口哨兵）、出口 flags 是 shl 的（≠入口 flags）、EAX=call 返回地址
//     0x401210；ECX/ESI/EDI 的当前值（未改写）经 B 的 `mov ebx,esi` / `mov edx,edi` / 保留的
//     ECX 断言；内存 [0x403300] 被 shift 语义正确改写。
//   · A/B 的 status=0、ESP 回弹（call 压/ret 弹 + 最终 ret 弹 kResumeEa）、EIP=kResumeEa；
//     `HostCtx.state.s / .x / .f` 的无关字段不被误改。
// ⛔ 不放宽成"函数返回 0"之类；也不改发射器来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_dcall_stub.cpp`（`LIFT_C2_DCALL_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：C2-3/C2-4/C2-5/C2-7（div/atomic/SSE/intrinsic _memcpy）与 C1b 入口/resume 模型。
#include <cstdint>
#include <cstring>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/x86.h"
#include "fake_x86.h"

namespace L = lift;

extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);

namespace {

constexpr std::uint32_t kData = 0x00403000u;       // 0x403000..0x4033FF
constexpr std::uint32_t kStackTop = 0x00410000u;   // ESP 初值 = kStackTop - 4
constexpr std::uint32_t kResumeEa = 0x00401456u;   // ret 的返回目标（%ret_ea）
constexpr std::uint32_t kEaA1 = 0x00401000u;
constexpr std::uint32_t kEaA2 = 0x00401200u;

constexpr std::uint32_t kRepSrc = 0x00403100u;
constexpr std::uint32_t kRepDst = 0x00403200u;
constexpr std::uint32_t kShiftMem = 0x00403300u;

constexpr std::uint32_t kA1Ret = 0x0040100Cu;  // A1 的 call 返回地址
constexpr std::uint32_t kA2Ret = 0x00401210u;  // A2 的 call 返回地址
constexpr std::uint32_t kEbpSentinel = 0xDEADBEEFu;

// 公共入口状态：全部清零 + 栈/eflags + s/x/f 哨兵（用来证明无关 canonical 字段不被误改）。
void resetState(L::proto::HostCtx* h, std::uint32_t eip, std::uint32_t eflags) {
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[4] = kStackTop - 4u;
    h->state.r.eflags = eflags;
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

void checkRetCommon(const L::proto::HostCtx* h, const L::proto::GuestRet& r) {
    LIFT_CHECK_EQ_U32(r.status, 0u);
    LIFT_CHECK_EQ_U32(r.detail, 0u);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);  // call 压/ret 弹 + 最终 ret 弹掉返回地址
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-dcall-lifted";
#ifdef LIFT_C2_DCALL_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    std::uint8_t data[0x400] = {};
    LIFT_CHECK(m.placeData(kData, data, sizeof(data)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));
    m.mem.wr32(kStackTop - 4u, kResumeEa);

    // ---------------------------------------------------------------------------------
    // 0x401000 = A1：rep movsd 触碰 canonical 后 call B，B 看到的 9 槽 live-in 是当前值
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-dcall/rep-movsd-call-livein";
        resetState(h, kEaA1, 0x00000246u);  // IF=1, ZF=1, PF=1, bit1=1；DF=0
        h->state.r.r[0] = 0xAAAAAAAAu;       // EAX 入口哨兵（被 B 的 mov eax,[esp] 覆盖）
        h->state.r.r[1] = 2u;                // ECX = rep 计数
        h->state.r.r[2] = 0xBBBBBBBBu;       // EDX 入口哨兵（被 B 的 mov edx,edi 覆盖）
        h->state.r.r[3] = 0xCCCCCCCCu;       // EBX 入口哨兵（被 B 的 mov ebx,esi 覆盖）
        h->state.r.r[5] = kEbpSentinel;      // EBP 入口哨兵（A1 的 mov ebp 覆盖）
        h->state.r.r[6] = kRepSrc;           // ESI = rep 源
        h->state.r.r[7] = kRepDst;           // EDI = rep 目的
        m.mem.wr32(kRepSrc, 0x11223344u);
        m.mem.wr32(kRepSrc + 4u, 0x55667788u);
        m.mem.wr32(kRepDst, 0xDEADBEEFu);
        m.mem.wr32(kRepDst + 4u, 0xDEADBEEFu);

        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r);
        // rep movsd 真的搬了 8 字节（当前 ECX/ESI/EDI 语义的旁证）
        LIFT_CHECK_EQ_U32(m.mem.rd32(kRepDst), 0x11223344u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kRepDst + 4u), 0x55667788u);
        // B 的 `mov eax,[esp]` = A 的 call 压入的返回地址
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kA1Ret);
        LIFT_CHECK_NE_U32(h->state.r.r[0], 0xAAAAAAAAu);
        // 当前 9 槽 live-in（不是入口值）
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);                // ECX：rep 之后 = 0（入口 2）
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kRepSrc + 8u);      // ESI：B 保留收到的当前值
        LIFT_CHECK_EQ_U32(h->state.r.r[2], kRepDst + 8u);      // EDX = B 收到的 EDI
        LIFT_CHECK_EQ_U32(h->state.r.r[3], kRepSrc + 8u);      // EBX = B 收到的 ESI
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x11223344u);       // EBP：A1 本块的 mov
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x11223344u);       // EDI = B 收到的 EBP
        LIFT_CHECK_NE_U32(h->state.r.r[7], kRepDst + 8u);      // 不是 rep 之后的 EDI
        LIFT_CHECK_EQ_U32(h->state.r.eflags, 0x00000246u);     // movs/B 不改 flags（当前 = 入口）
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401200 = A2：shl [mem],cl（C2-2 invalidate）后 call B，EFLAGS/EBP 当前值传到 B
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-dcall/shl-call-livein-flags";
        resetState(h, kEaA2, 0x00000202u);  // CF=0, ZF=0, SF=0, PF=0, OF=0, IF=1, bit1=1
        h->state.r.r[0] = 0xAAAAAAAAu;       // EAX 入口哨兵（被 B 的 mov eax,[esp] 覆盖）
        h->state.r.r[1] = 1u;                // ECX：CL=1（shift 计数；不被改写）
        h->state.r.r[2] = 0xBBBBBBBBu;       // EDX 入口哨兵（被 B 的 mov edx,edi 覆盖）
        h->state.r.r[3] = 0xCCCCCCCCu;       // EBX 入口哨兵（被 B 的 mov ebx,esi 覆盖）
        h->state.r.r[5] = kEbpSentinel;      // EBP 入口哨兵（A2 的 mov ebp 覆盖）
        h->state.r.r[6] = 0x00403110u;       // ESI 当前值（未被改写）
        h->state.r.r[7] = 0x00403210u;       // EDI 当前值（未被改写）
        m.mem.wr32(kShiftMem, 0x80000000u);

        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kShiftMem), 0u);  // 0x80000000 << 1 == 0
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kA2Ret);    // B 的 mov eax,[esp]
        LIFT_CHECK_NE_U32(h->state.r.r[0], 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 1u);                // ECX 当前值
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x00403110u);       // ESI 当前值
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x00403110u);       // EBX = B 收到的 ESI
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x00403210u);       // EDX = B 收到的 EDI
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x55667788u);       // EBP：A2 本块的 mov
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x55667788u);       // EDI = B 收到的 EBP
        // 出口 flags 必须是 shl 后的当前值（不是入口 0x202）：
        // result=0 ⇒ ZF=1、PF=1、SF=0；a=0x80000000、c=1 ⇒ CF=1；OF = MSB(r) XOR CF = 1。
        LIFT_CHECK_NE_U32(h->state.r.eflags, 0x00000202u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);    // CF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x04u, 0x04u); // PF=1（结果 0）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0x40u); // ZF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0u);    // SF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x800u, 0x800u); // OF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x10u, 0u);    // AF 未被写（入口 0）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x200u, 0x200u); // IF 保留
        checkPreservedCanonical(h);
    }
#else
    LIFT_SKIP("synthetic PE C2-6 dcall fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-dcall-lifted");
}
