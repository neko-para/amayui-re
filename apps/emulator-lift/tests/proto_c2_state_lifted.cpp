// C2-1 lifted fixture：**生成物**的 D 体状态访问（segment 读/写 + packed XMM/MMX）—— 运行期语义断言。
//
// 夹具来源：`tools/make-c2-state-pe.mjs` 的合成 PE。四个 root：
//   · 0x401000：`mov word ptr [0x00403000], ss ; ret`（段寄存器写）
//   · 0x401100：`mov ax, fs ; ret`（段寄存器读）
//   · 0x401200：`movd eax, xmm0 ; movd xmm1, eax ; ret`（packed SSE 整数：读/写 XMM）
//   · 0x401300：`movd eax, mm0 ; movd mm1, eax ; ret`（packed MMX：读/写 MMX 槽）
// `lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 生成四个 `@g_*`，链接进本测试后直接调用。
//
// 判据（红 = D 体状态访问 lowering 错）：
//   · 活状态在 `X86`（`HostCtx.cpu`）：segment 在 `X86.seg`、XMM 在 `X86.xmm`、MMX 在
//     `X86.fpu.regs` 的低 64 位；`HostCtx.state.s / .x / .f` 是**陈旧 canonical**。
//     夹具把两侧设成不同的哨兵，断言结果取 **X86**：
//       - segment 写：`mov [mem], ss` 把活 `X86.seg[SS]` 写进 guest 内存（不是陈旧 `state.s.seg[SS]`）。
//       - segment 读：`mov ax, fs` 把活 `X86.seg[FS]` 写回 AX（高 16 保留），不是陈旧 `state.s.seg[FS]`。
//       - packed XMM：`movd eax, xmm0` 读活 `X86.xmm[0]`；`movd xmm1, eax` 写活 `X86.xmm[1]`（高字节清 0）。
//       - packed MMX：`movd eax, mm0` 读活 `X86.fpu.regs[0]` 低 32 位；`movd mm1, eax` 写活 `regs[1]`。
//   · `HostCtx.state` 的陈旧值在各次调用后保持不变（不被 guest 指令改写）。
//   · 9 槽 live-in/out 与返回形状不变（ESP 弹掉返回地址、EIP=ret_ea、status 0）。
//   ⛔ 不放宽成"函数返回 0"之类；也不改发射器来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_state_stub.cpp`（`LIFT_C2_STATE_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：Packed 的算术/饱和/移位族（本夹具只取状态读写代表形态）、SSE 浮点（C2-5）、
//   非默认段（只取 FS 读 + SS 写）、非闭包单 root 的 D 体。
#include <cstdint>
#include <cstring>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/x86.h"
#include "fake_x86.h"

namespace L = lift;

// 生成物符号（`@g_<EA>` 的 C 名）；返回 `%GuestRet`（8 B，寄存器返回）。
extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);

namespace {

std::uint64_t bitsOfDouble(double d) {
    std::uint64_t b = 0;
    std::memcpy(&b, &d, sizeof(b));
    return b;
}

void setDoubleBits(double& d, std::uint64_t b) { std::memcpy(&d, &b, sizeof(b)); }

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-state-lifted";
#ifdef LIFT_C2_STATE_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    constexpr std::uint32_t kEaSegWrite = 0x00401000u;
    constexpr std::uint32_t kEaSegRead = 0x00401100u;
    constexpr std::uint32_t kEaPackedXmm = 0x00401200u;
    constexpr std::uint32_t kEaPackedMmx = 0x00401300u;
    constexpr std::uint32_t kSegMem = 0x00403000u;  // mov [kSegMem], ss 的目标
    constexpr std::uint32_t kStackTop = 0x00410000u;
    constexpr std::uint32_t kResumeEa = 0x00401456u;

    std::uint8_t zeros[64] = {};
    LIFT_CHECK(m.placeData(kSegMem, zeros, sizeof(zeros)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));

    // ---- segment 写：`mov [mem], ss` ⇒ 结果取活的 X86.seg[SS]，不是 HostCtx.state.s ----
    {
        g_current_case = "c2-state/segment-write-live";
        constexpr std::uint16_t kLiveSs = 0x8899u;
        constexpr std::uint16_t kStaleSs = 0x1234u;  // HostCtx.state.s.seg[SS] 的陈旧值
        constexpr std::uint16_t kMemSentinel = 0xCCCCu;
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[4] = kStackTop - 4u;  // ESP
        h->state.r.eip = kEaSegWrite;
        h->state.s.seg[2] = kStaleSs;      // ES=0 CS=1 SS=2
        cpu.seg[2] = kLiveSs;              // 活 X86.seg（权威面）
        m.mem.wr16(kSegMem, kMemSentinel);
        m.mem.wr32(kStackTop - 4u, kResumeEa);  // [esp] = 返回地址

        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(m.mem.rd16(kSegMem), kLiveSs);   // 写的是活的 SS
        LIFT_CHECK_NE_U32(m.mem.rd16(kSegMem), kStaleSs);  // 不是陈旧 canonical
        LIFT_CHECK_EQ_U32(h->state.s.seg[2], kStaleSs);    // canonical 一个字节不动
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);     // ret 弹掉返回地址
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }

    // ---- segment 读：`mov ax, fs` ⇒ 返回活的 X86.seg[FS]，不是陈旧的 HostCtx.state.s ----
    {
        g_current_case = "c2-state/segment-read-live";
        constexpr std::uint16_t kLiveFs = 0x5A5Au;
        constexpr std::uint16_t kStaleFs = 0x1B1Bu;
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[0] = 0xDEAD0000u;  // EAX 高 16 必须保留（`mov ax` 只写 AX）
        h->state.r.r[4] = kStackTop - 4u;
        h->state.r.eip = kEaSegRead;
        h->state.s.seg[4] = kStaleFs;   // FS = 4
        cpu.seg[4] = kLiveFs;
        m.mem.wr32(kStackTop - 4u, kResumeEa);

        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0] & 0xFFFFu, kLiveFs);   // 读的是活的 FS
        LIFT_CHECK_NE_U32(h->state.r.r[0] & 0xFFFFu, kStaleFs);  // 不是陈旧 canonical
        LIFT_CHECK_EQ_U32(h->state.r.r[0] & 0xFFFF0000u, 0xDEAD0000u);
        LIFT_CHECK_EQ_U32(h->state.s.seg[4], kStaleFs);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }

    // ---- packed（XMM）：读活 X86.xmm[0]、写活 X86.xmm[1] ----
    {
        g_current_case = "c2-state/packed-xmm-live";
        constexpr std::uint32_t kLiveXmm = 0x0BADF00Du;
        constexpr std::uint64_t kStaleXmm0 = 0x11111111DEADBEEFull;  // 低 32 位 ≠ kLiveXmm
        constexpr std::uint64_t kStaleXmm1 = 0x22222222CAFEBABEull;
        constexpr std::uint32_t kStaleXmm0Low = 0xDEADBEEFu;
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[0] = 0xDEAD0000u;  // `movd eax, xmm0` 会整写 EAX
        h->state.r.r[4] = kStackTop - 4u;
        h->state.r.eip = kEaPackedXmm;
        h->state.x.q[0][0] = kStaleXmm0;  // HostCtx.state.x（陈旧 canonical；低 dword 是 kStaleXmm0Low）
        h->state.x.q[1][0] = kStaleXmm1;
        cpu.xmm[0][0] = kLiveXmm;
        cpu.xmm[0][1] = 0x11111111u;
        cpu.xmm[0][2] = 0x22222222u;
        cpu.xmm[0][3] = 0x33333333u;
        for (int i = 0; i < 4; ++i) cpu.xmm[1][i] = 0xFFFFFFFFu;
        m.mem.wr32(kStackTop - 4u, kResumeEa);

        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kLiveXmm);       // 读活 XMM0 的低 dword
        LIFT_CHECK_NE_U32(h->state.r.r[0], kStaleXmm0Low);  // 不是陈旧 canonical
        LIFT_CHECK_EQ_U32(cpu.xmm[1][0], kLiveXmm);         // 写活 XMM1（movd 零扩展）
        LIFT_CHECK_EQ_U32(cpu.xmm[1][1], 0u);
        LIFT_CHECK_EQ_U32(cpu.xmm[1][2], 0u);
        LIFT_CHECK_EQ_U32(cpu.xmm[1][3], 0u);
        LIFT_CHECK_EQ_U32(h->state.x.q[0][0] & 0xFFFFFFFFu, kStaleXmm0Low);  // canonical 不动
        LIFT_CHECK_EQ_U32(h->state.x.q[0][0] >> 32, static_cast<std::uint32_t>(kStaleXmm0 >> 32));
        LIFT_CHECK_EQ_U32(h->state.x.q[1][0] & 0xFFFFFFFFu, static_cast<std::uint32_t>(kStaleXmm1 & 0xFFFFFFFFu));
        LIFT_CHECK_EQ_U32(h->state.x.q[1][0] >> 32, static_cast<std::uint32_t>(kStaleXmm1 >> 32));
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }

    // ---- packed（MMX）：读活 X86.fpu.regs[0] 低 32 位、写活 X86.fpu.regs[1] ----
    {
        g_current_case = "c2-state/packed-mmx-live";
        constexpr std::uint32_t kLiveMmx = 0xA1B2C3D4u;
        constexpr std::uint64_t kLiveMmx0Bits = 0x00000000A1B2C3D4ull;
        constexpr std::uint64_t kStaleSt0 = 0x11111111DEADBEEFull;  // 低 32 位 ≠ kLiveMmx
        constexpr std::uint64_t kStaleSt1 = 0x22222222CAFEBABEull;
        constexpr std::uint32_t kStaleSt0Low = 0xDEADBEEFu;
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[4] = kStackTop - 4u;
        h->state.r.eip = kEaPackedMmx;
        setDoubleBits(h->state.f.st[0], kStaleSt0);  // HostCtx.state.f（陈旧 canonical）
        setDoubleBits(h->state.f.st[1], kStaleSt1);
        setDoubleBits(cpu.fpu.regs[0], kLiveMmx0Bits);  // 活 X86.fpu（MMX 槽 = 低 64 位）
        setDoubleBits(cpu.fpu.regs[1], 0xFFFFFFFFFFFFFFFFull);
        m.mem.wr32(kStackTop - 4u, kResumeEa);

        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kLiveMmx);       // 读活 MM0 的低 dword
        LIFT_CHECK_NE_U32(h->state.r.r[0], kStaleSt0Low);   // 不是陈旧 canonical
        LIFT_CHECK_EQ_U32(bitsOfDouble(cpu.fpu.regs[0]) == kLiveMmx0Bits ? 0u : 1u, 0u);
        LIFT_CHECK_EQ_U32(bitsOfDouble(cpu.fpu.regs[1]) == static_cast<std::uint64_t>(kLiveMmx) ? 0u : 1u, 0u);
        LIFT_CHECK_EQ_U32(bitsOfDouble(h->state.f.st[0]) == kStaleSt0 ? 0u : 1u, 0u);
        LIFT_CHECK_EQ_U32(bitsOfDouble(h->state.f.st[1]) == kStaleSt1 ? 0u : 1u, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }
#else
    LIFT_SKIP("synthetic PE C2-1 state fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-state-lifted");
}
