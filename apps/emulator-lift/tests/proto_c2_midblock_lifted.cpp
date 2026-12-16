// C2-2 lifted fixture：**生成物**的 D 体 mid-block canonical（cmpxchg + mem-dest shift/shld + scas/cmps）——
// 运行期语义断言。
//
// 夹具来源：`tools/make-c2-midblock-pe.mjs` 的合成 PE。六个 D root（`--proto-dabi` 列表）：
//   · 0x401000：32 位非 lock `cmpxchg [0x403000], edx`；EBP 在前驱块写、经 phi 带到含 invalidate
//     的块，再在**下一块** `mov edi, ebp` 读它（P0-1 的静默 stale 反证：入口 EBP 故意设成不同哨兵）。
//   · 0x401100：8 位非 lock `cmpxchg byte [0x403010], dl`（等/不等两臂；不等臂 EAX 低字节 ← DST、
//     高 24 位保留；flags 来自 setSubFlags）。
//   · 0x401200：`shl dword [0x403020], cl`（mem-dest shift + 寄存器计数；CL=0 不写 / CL=31 写）。
//   · 0x401300：`shld [0x403030], ecx, cl`；`shrd [0x403034], ecx, cl`（mem-dest + 寄存器计数；
//     同一个块里连续两个 invalidate 站点；源/计数同取 ECX）。
//   · 0x401400：`repne scasb`（`_strrchr` 形状）；EBP 经前驱/phi 到 scas 块，下一块 `mov edx, ebp`
//     读它（closure register value lost 的 P0 反证）。
//   · 0x401600：`repne cmpsb`（scas/cmps 共用的 D invalidate 路径的 cmps 侧；用 F2 让现 decoder
//     识别为 rep；出口 flags 由 `test edx,edx` 覆盖）。
//   · 0x401700：同块 `mov ebp,imm` → `repne scasb` → `mov edx,ebp`（旧 D 体的 closure register
//     value lost 红面；新路径 reload 后读回当前 EBP）。
// 0x401500 (`lock cmpxchg`) 只在 PE/roots 里给 probe 演示 atomic skip，**不**在 D 列表里；本测试不调它。
//
// 判据（红 = D 体 mid-block canonical 恢复错）：
//   · 每个 invalidate 站点之前的 9 槽必须先物化到 canonical，之后立即 reload 回 SSA cache；
//     块出口快照 / 下一块 phi / 最终 commit 必须看到**当前 SSA/前驱值**，不是入口值（EBP 哨兵）。
//   · cmpxchg 条件写：相等才写内存、不等只写 EAX 低字节（高位保留）；flags = setSubFlags(ACC, DST)。
//   · shift/shld/shrd 的 mem 目的仅在"寄存器计数 != 0（shld/shrd 还 < 位宽）"时写；flags 条件更新。
//   · scas/cmps 的 ECX/ESI/EDI/flags 语义不变；live-out 寄存器（EBP/EDX 等）不丢。
//   · status / ESP / EIP / 相关 GPR / flags（代表位）与 `HostCtx.state` 的无关字段（s / x / f）不被误改。
// ⛔ 不放宽成"函数返回 0"之类；也不改发射器来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_midblock_stub.cpp`（`LIFT_C2_MIDBLOCK_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：lock cmpxchg（C2-4 atomic 门，probe 只演示 skip）、SSE / div / atomic（别批）；
//   非闭包单 root 的 D 体。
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
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401400(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401600(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401700(void* host, void* mem, std::uint32_t ret_ea);

namespace {

constexpr std::uint32_t kData = 0x00403000u;       // 0x403000..0x4033FF
constexpr std::uint32_t kStackTop = 0x00410000u;   // ESP 初值 = kStackTop - 4
constexpr std::uint32_t kResumeEa = 0x00401456u;   // ret 的返回目标（%ret_ea）
constexpr std::uint32_t kEaCmpXchg32 = 0x00401000u;
constexpr std::uint32_t kEaCmpXchg8 = 0x00401100u;
constexpr std::uint32_t kEaShift = 0x00401200u;
constexpr std::uint32_t kEaShldShrd = 0x00401300u;
constexpr std::uint32_t kEaScas = 0x00401400u;
constexpr std::uint32_t kEaCmps = 0x00401600u;
constexpr std::uint32_t kEaScasSameBlock = 0x00401700u;

constexpr std::uint32_t kMemCmpXchg32 = 0x00403000u;
constexpr std::uint32_t kMemCmpXchg8 = 0x00403010u;
constexpr std::uint32_t kMemShift = 0x00403020u;
constexpr std::uint32_t kMemShld = 0x00403030u;
constexpr std::uint32_t kMemShrd = 0x00403034u;
constexpr std::uint32_t kStrScas = 0x00403100u;
constexpr std::uint32_t kStrCmpsA = 0x00403200u;
constexpr std::uint32_t kStrCmpsB = 0x00403210u;

constexpr std::uint32_t kEbpSentinel = 0xDEADBEEFu;

// 公共入口状态：全部清零 + 栈/eflags + s/x/f 哨兵（用来证明无关 canonical 字段不被误改）。
void resetState(L::proto::HostCtx* h, std::uint32_t eip) {
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[4] = kStackTop - 4u;
    h->state.r.eflags = 0x00000002u;  // bit1=1, DF=0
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

void checkRetCommon(const L::proto::HostCtx* h, const L::proto::GuestRet& r,
                    const char* where) {
    (void)where;
    LIFT_CHECK_EQ_U32(r.status, 0u);
    LIFT_CHECK_EQ_U32(r.detail, 0u);
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);  // ret 已经弹掉返回地址
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-midblock-lifted";
#ifdef LIFT_C2_MIDBLOCK_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    std::uint8_t data[0x400] = {};
    LIFT_CHECK(m.placeData(kData, data, sizeof(data)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));
    m.mem.wr32(kStackTop - 4u, kResumeEa);

    // ---------------------------------------------------------------------------------
    // 0x401000：32 位非 lock cmpxchg，EBP 经前驱/phi 到含 invalidate 的块，下一块读 EBP
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/cmpxchg32-equal-phi-liveout";
        resetState(h, kEaCmpXchg32);
        h->state.r.r[0] = 0x12345678u;  // EAX = ACC
        h->state.r.r[1] = 0u;           // ECX = 0 ⇒ EBP = 0x11223344
        h->state.r.r[2] = 0xA1B2C3D4u;  // EDX = SRC
        h->state.r.r[3] = 0x0BADF00Du;  // EBX 不被改写
        h->state.r.r[5] = kEbpSentinel; // EBP 入口哨兵（错误实现会静默回这个值）
        h->state.r.r[6] = 0x11112222u;  // ESI 不被改写
        h->state.r.r[7] = 0x33334444u;
        m.mem.wr32(kMemCmpXchg32, 0x12345678u);  // DST == ACC ⇒ 相等臂

        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "cmpxchg32-equal");
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemCmpXchg32), 0xA1B2C3D4u);  // 相等 ⇒ DST := SRC
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x12345678u);            // EAX 不变
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0xA1B2C3D4u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0x0BADF00Du);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x11223344u);  // 当前前驱/phi 值
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel); // ⛔ 不是入口值（P0-1）
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x11112222u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x11223344u);  // 下一块 mov edi,ebp 读到当前值
        LIFT_CHECK_EQ_U32(h->state.r.r[7], h->state.r.r[5]);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x44u, 0x44u);  // ZF=1, PF=1（0 结果偶数奇偶）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 0u);     // CF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0u);     // SF=0
        checkPreservedCanonical(h);
    }
    {
        g_current_case = "c2-midblock/cmpxchg32-unequal-phi-liveout";
        resetState(h, kEaCmpXchg32);
        h->state.r.r[0] = 0x13579BDFu;  // ACC
        h->state.r.r[1] = 1u;           // ECX = 1 ⇒ EBP = 0x55667788
        h->state.r.r[2] = 0x55555555u;  // SRC
        h->state.r.r[3] = 0xCAFEBABEu;
        h->state.r.r[5] = kEbpSentinel;
        h->state.r.r[6] = 0x66667777u;
        h->state.r.r[7] = 0x88889999u;
        m.mem.wr32(kMemCmpXchg32, 0x2468ACE0u);  // DST != ACC

        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "cmpxchg32-unequal");
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemCmpXchg32), 0x2468ACE0u);  // 不等 ⇒ 内存不写
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x2468ACE0u);            // EAX := DST
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 1u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x55555555u);
        LIFT_CHECK_EQ_U32(h->state.r.r[3], 0xCAFEBABEu);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x55667788u);  // 另一条 phi 臂
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x66667777u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x55667788u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);  // ZF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);  // CF=1（borrow）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0x80u);  // SF=1
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401100：8 位 cmpxchg（EAX 低字节 / 高位保留）
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/cmpxchg8-equal";
        resetState(h, kEaCmpXchg8);
        h->state.r.r[0] = 0xDEAD0055u;  // AL == DST ⇒ 相等
        h->state.r.r[2] = 0x12345699u;  // DL = 0x99
        h->state.r.r[5] = 0x01020304u;
        h->state.r.r[7] = 0x0F0F0F0Fu;
        m.mem.wr8(kMemCmpXchg8, 0x55u);

        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "cmpxchg8-equal");
        LIFT_CHECK_EQ_U32(m.mem.rd8(kMemCmpXchg8), 0x99u);  // 相等 ⇒ 内存 := DL
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0xDEAD0055u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x12345699u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x01020304u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x01020304u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0x40u);  // ZF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 0u);     // CF=0
        checkPreservedCanonical(h);
    }
    {
        g_current_case = "c2-midblock/cmpxchg8-unequal-lowbyte-preserved";
        resetState(h, kEaCmpXchg8);
        h->state.r.r[0] = 0xDEAD0011u;  // AL=0x11 != DST=0x55
        h->state.r.r[2] = 0x12345699u;
        h->state.r.r[5] = 0x01020304u;
        m.mem.wr8(kMemCmpXchg8, 0x55u);

        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "cmpxchg8-unequal");
        LIFT_CHECK_EQ_U32(m.mem.rd8(kMemCmpXchg8), 0x55u);        // 不等 ⇒ 内存不写
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0xDEAD0055u);          // 低字节 ← DST
        LIFT_CHECK_EQ_U32(h->state.r.r[0] & 0xFFFFFF00u, 0xDEAD0000u);  // 高位保留
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x12345699u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x01020304u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x01020304u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);     // ZF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);     // CF=1（0x11 < 0x55）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0x80u);  // SF=1（0xBC）
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401200：mem-dest shift + 寄存器计数
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/shift-count0-no-write";
        resetState(h, kEaShift);
        h->state.r.r[0] = 0xAAAAAAAAu;
        h->state.r.r[1] = 0u;  // CL=0 ⇒ 不写内存、flags 不动
        h->state.r.r[5] = 0x44444444u;
        h->state.r.r[7] = 0x55555555u;
        h->state.r.eflags = 0x00000043u;  // CF=1, ZF=1, bit1=1
        m.mem.wr32(kMemShift, 0x00000010u);

        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "shift-count0");
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShift), 0x00000010u);  // 计数 0 ⇒ 不写
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x44444444u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x44444444u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);  // CF 保留
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0x40u);  // ZF 保留
        checkPreservedCanonical(h);
    }
    {
        g_current_case = "c2-midblock/shift-count31-write-flags";
        resetState(h, kEaShift);
        h->state.r.r[0] = 0xAAAAAAAAu;
        h->state.r.r[1] = 31u;  // CL=31 ⇒ 2 << 31 == 0，CF=1，ZF=1
        h->state.r.r[5] = 0x44444444u;
        h->state.r.r[7] = 0x55555555u;
        m.mem.wr32(kMemShift, 0x00000002u);

        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "shift-count31");
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShift), 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 31u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x44444444u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x44444444u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0x40u);  // ZF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);     // CF=1
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0u);     // SF=0
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401300：mem-dest shld/shrd + 寄存器计数（连续两个 invalidate 站点）
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/shld-shrd-count0-no-write";
        resetState(h, kEaShldShrd);
        h->state.r.r[1] = 0u;           // ECX=0 ⇒ src=0、CL=0 ⇒ 两条都不写
        h->state.r.r[2] = 0x0BADF00Du;  // EDX 不被改写
        h->state.r.r[5] = 0x77777777u;
        h->state.r.r[7] = 0x88888888u;
        h->state.r.eflags = 0x00000043u;  // CF=1, ZF=1
        m.mem.wr32(kMemShld, 0x12345678u);
        m.mem.wr32(kMemShrd, 0x89ABCDEFu);

        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "shld-shrd-count0");
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShld), 0x12345678u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShrd), 0x89ABCDEFu);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x0BADF00Du);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x77777777u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x77777777u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);  // CF 保留
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0x40u);  // ZF 保留
        checkPreservedCanonical(h);
    }
    {
        g_current_case = "c2-midblock/shld-shrd-count4";
        resetState(h, kEaShldShrd);
        h->state.r.r[1] = 4u;           // ECX=4 既是 src 也是 CL 计数
        h->state.r.r[2] = 0x0BADF00Du;  // EDX 不被改写
        h->state.r.r[5] = 0x77777777u;
        h->state.r.r[7] = 0x88888888u;
        m.mem.wr32(kMemShld, 0x12345678u);
        m.mem.wr32(kMemShrd, 0x12345678u);

        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "shld-shrd-count4");
        // shld: dst=0x12345678, src=4, c=4 ⇒ (dst<<4)|(src>>28) = 0x23456780
        // shrd: dst=0x12345678, src=4, c=4 ⇒ (src<<28)|(dst>>4) = 0x41234567
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShld), 0x23456780u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kMemShrd), 0x41234567u);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 4u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x0BADF00Du);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x77777777u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], 0x77777777u);
        // 后一条 shrd 覆盖 flags：CF=bit3(dst)=1；OF=0；ZF=0；SF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 1u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x800u, 0u);
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401400：repne scasb（phi + invalidate + 下一块读 EBP）
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/scas-find-phi-liveout";
        resetState(h, kEaScas);
        // ★ 只取 1 个元素后命中/耗尽（repne 在第一个元素就停）：覆盖 scas 的 D invalidate +
        //   closure register 恢复；**不**把既有 emitString 的 rep scas/cmps 多元素循环索引缺陷本
        //   批一起修（见报告"剩余风险"）。
        const std::uint8_t str[] = {'B', 'A', 'C', 'A', 0, 0, 0, 0};
        for (std::size_t i = 0; i < sizeof(str); i += 1) m.mem.wr8(kStrScas + static_cast<std::uint32_t>(i), str[i]);
        h->state.r.r[0] = 0x00000042u;  // AL='B'
        h->state.r.r[1] = 2u;           // ECX=2（第 1 个元素命中 ⇒ 停）
        h->state.r.r[2] = 0x0BADF00Du;  // EDX 入口值（会被 mov edx,ebp 覆盖）
        h->state.r.r[3] = 0u;           // EBX=0 ⇒ EBP=0x88776655
        h->state.r.r[5] = kEbpSentinel; // EBP 入口哨兵
        h->state.r.r[6] = 0x11223344u;  // ESI 不被 scasb 改写
        h->state.r.r[7] = kStrScas;     // EDI 起点

        const L::proto::GuestRet r = g_401400(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "scas-find");
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x00000042u);        // EAX 不变
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 1u);                // 第 1 个元素命中 ⇒ ECX=1
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x88776655u);        // 当前 phi 值
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);       // ⛔ 不是入口值（P0-1）
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x11223344u);        // ESI 不变
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kStrScas + 1u);      // EDI 前进 1
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x88776655u);        // 下一块 mov edx,ebp 读到当前值
        // 出口 flags 来自下一块的 `test edx,edx`（0x88776655 != 0）——本夹具只测 scas 的寄存器/内存
        // 语义；scas 自己的 flags 在出口前被 test 覆盖（不把 rep scas 的条件写旧值活性纳入本批）。
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);       // ZF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 0u);       // CF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0x80u);    // SF=1
        checkPreservedCanonical(h);
    }
    {
        g_current_case = "c2-midblock/scas-no-find-phi-liveout";
        resetState(h, kEaScas);
        const std::uint8_t str[] = {'A', 'B', 'C', 'D'};
        for (std::size_t i = 0; i < sizeof(str); i += 1) m.mem.wr8(kStrScas + static_cast<std::uint32_t>(i), str[i]);
        h->state.r.r[0] = 0x0000005Au;  // AL='Z' ⇒ 第 1 个元素不等，ECX=1 耗尽
        h->state.r.r[1] = 1u;
        h->state.r.r[2] = 0x0BADF00Du;
        h->state.r.r[3] = 1u;           // EBX=1 ⇒ EBP=0xCCBBAA99
        h->state.r.r[5] = kEbpSentinel;
        h->state.r.r[6] = 0x11223344u;
        h->state.r.r[7] = kStrScas;

        const L::proto::GuestRet r = g_401400(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "scas-no-find");
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x0000005Au);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);            // ECX 耗尽
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0xCCBBAA99u);
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], 0x11223344u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kStrScas + 1u);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0xCCBBAA99u);
        // 出口 flags 来自 `test edx,edx`（0xCCBBAA99 != 0）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);  // ZF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 0u);  // CF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0x80u);  // SF=1
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401700：同块写 EBP → repne scasb invalidate → 立刻读 EBP（closure lost 红面）
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/scas-same-block-closure-live";
        resetState(h, kEaScasSameBlock);
        const std::uint8_t str[] = {'B', 'A', 'B', 'C'};
        for (std::size_t i = 0; i < sizeof(str); i += 1) m.mem.wr8(kStrScas + static_cast<std::uint32_t>(i), str[i]);
        h->state.r.r[0] = 0x00000042u;  // AL='B'
        h->state.r.r[1] = 2u;           // ECX=2；第 1 个元素命中
        h->state.r.r[2] = 0x0BADF00Du;  // EDX 入口值（会被 mov edx,ebp 覆盖）
        h->state.r.r[5] = kEbpSentinel; // EBP 先被函数改写，旧 D 体在 invalidate 后被清
        h->state.r.r[7] = kStrScas;

        const L::proto::GuestRet r = g_401700(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "scas-same-block");
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 1u);
        LIFT_CHECK_EQ_U32(h->state.r.r[5], 0x44332211u);
        LIFT_CHECK_NE_U32(h->state.r.r[5], kEbpSentinel);
        LIFT_CHECK_EQ_U32(h->state.r.r[2], 0x44332211u);  // 同块 mov edx,ebp 读到当前值
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kStrScas + 1u);
        // 出口 flags 来自 `test edx,edx`（0x44332211 != 0）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0u);
        checkPreservedCanonical(h);
    }

    // ---------------------------------------------------------------------------------
    // 0x401600：repne cmpsb（cmps 侧 D invalidate 路径）
    // ---------------------------------------------------------------------------------
    {
        g_current_case = "c2-midblock/cmps-mismatch-liveout";
        resetState(h, kEaCmps);
        // ★ 第 1 个元素相等 ⇒ `repne` 立刻停（只跑 1 个元素）；同 scas 一样，不把既有 emitString
        //   的 rep cmps 多元素循环索引缺陷纳入本批断言（见报告"剩余风险"）。
        const std::uint8_t src[] = {'A', 'B', 'C', 'D'};
        const std::uint8_t dst[] = {'A', 'B', 'C', 'D'};
        for (std::size_t i = 0; i < sizeof(src); i += 1) m.mem.wr8(kStrCmpsA + static_cast<std::uint32_t>(i), src[i]);
        for (std::size_t i = 0; i < sizeof(dst); i += 1) m.mem.wr8(kStrCmpsB + static_cast<std::uint32_t>(i), dst[i]);
        h->state.r.r[1] = 2u;            // ECX=2；第 1 个元素相等 ⇒ repne 停，剩 1
        h->state.r.r[2] = 0x0BADF00Du;   // EDX 入口值（会被 mov edx,ebp 覆盖）
        h->state.r.r[5] = kEbpSentinel;  // EBP 入口哨兵
        h->state.r.r[6] = kStrCmpsA;     // ESI
        h->state.r.r[7] = kStrCmpsB;     // EDI

        const L::proto::GuestRet r = g_401600(h, m.mem.host(0), kResumeEa);

        checkRetCommon(h, r, "cmps-mismatch");
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 1u);               // 第 1 个相等 ⇒ repne 停，ECX=2-1
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kStrCmpsA + 1u);   // ESI 前进 1
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kStrCmpsB + 1u);   // EDI 前进 1
        LIFT_CHECK_EQ_U32(h->state.r.r[5], kEbpSentinel);     // EBP 未被写：保持入口值
        LIFT_CHECK_EQ_U32(h->state.r.r[2], kEbpSentinel);     // mov edx,ebp 读到当前（入口）值
        // 出口 flags 来自 `test edx,edx`（0xDEADBEEF != 0）
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x40u, 0u);     // ZF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x01u, 0u);     // CF=0
        LIFT_CHECK_EQ_U32(h->state.r.eflags & 0x80u, 0x80u);  // SF=1
        checkPreservedCanonical(h);
    }
#else
    LIFT_SKIP("synthetic PE C2-2 midblock fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-midblock-lifted");
}
