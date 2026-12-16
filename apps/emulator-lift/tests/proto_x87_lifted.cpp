// C2-x87 lifted fixture：**生成物**的 D 体 x87（inline / helper / loop+x87-push / stop-ghost）—— 运行期语义断言。
//
// 夹具来源：`tools/make-x87-pe.mjs` 的合成 PE。四个 root：
//   · 0x401000（inline）：`fld dword [0x403000] ; faddp st(1), st(0) ; fstp dword [0x403004] ;
//                          fnstsw ax ; ret`
//   · 0x401100（helper）：`fsin ; ret`（超越函数族 ⇒ `@lift_x87_sem(ptr %cpu, i32)`）
//   · 0x401200（loop+x87 push）：`fld dword [0x403000] ; test ecx, ecx ; jnz 0x401200 ;
//                          fstp dword [0x403004] ; ret`（ECX=0 走退出；自环 IR 出口 = x87p_cont_*）
//   · 0x401300（stop-ghost）：`test eax, eax ; jz 0x401340 ; movlpd xmm0,[esp+4] ;
//                          jmp 0x401340 ; ret`（EAX=0 走 jz；movlpd = Op::Other 让发射器早退）
// `lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 生成四个 `@g_*`，链接进本测试后直接调用。
//
// 判据（红 = D 体 x87 lowering 错）：
//   · 活状态在 `X86.fpu`（`HostCtx.cpu` → `X86`）；`HostCtx.state.f` 是**陈旧 canonical**，
//     两者物理偏移都是 +64，但权威面只有 `cpu.fpu`。夹具把 `h->state.f.st[0]` 设成哨兵
//     `999.0`、把活值 `10.0` 放进 `cpu.fpu.regs[0]`（top=0、tag valid）。
//     inline root 的 `faddp st(1), st(0)` 会读 ST(1)=旧 ST(0)：
//       读活 X86.fpu ⇒ 1.5 + 10.0 = 11.5；错读 `%host+64` / `HostCtx.state.f` ⇒ 1.5 + 999 = 1000.5。
//     结果经 `fstp dword` 落 guest 内存（判据），`fnstsw ax` 把活状态字写回 AX（D 的 GPR live-out）。
//   · helper root 的 `fsin` 只走 `@lift_x87_sem(ptr %cpu, i32)`：结果必须来自活 `cpu.fpu`，
//     `h->state.f` 的哨兵不得被当输入 / 被改写。
//   · `h->state.f.st[0]` 在各次调用后都保持 999.0；`cpu.fpu` 被正确更新（top / regs）。
//   · 9 槽 live-in/out 与返回形状不变（EAX 高 16 保留、ESP 弹掉返回地址、EIP=ret_ea）。
//   · loop root：`jns`/`jnz` 自环回边与 x87 `fld` 的 `x87p_cont_*` 出口必须形成合法 phi
//     （否则 `opt -passes=verify` 报 `PHI node entries do not match predecessors!` / clang 红）；
//     ECX=0 时退出并 `fstp` 把 1.5f 落 guest 内存。
//   · stop-ghost root：`movlpd`（Op::Other）让 `emitStop` 在块中途 `ret`，声明的 `jmp` 边是幽灵；
//     `buildSsaGraph` 不得把这条边收进 `preds_`（否则目标块 phi 多一个不存在的 `bb_401304` 前驱）。
//   ⛔ 不放宽成"函数返回 0"之类；也不改发射器来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_x87_stub.cpp`（`LIFT_X87_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：非闭包单 root 的 x87 D 体、`Fild/Fist/Fistp` 宽度门、x87 环境 / 保存区。
#include <cmath>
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

void put32(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    std::memcpy(mem.host(ea), &v, sizeof(v));
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-x87-lifted";
#ifdef LIFT_X87_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    constexpr std::uint32_t kEaInline = 0x00401000u;
    constexpr std::uint32_t kEaHelper = 0x00401100u;
    constexpr std::uint32_t kEaLoop = 0x00401200u;
    constexpr std::uint32_t kEaStopGhost = 0x00401300u;
    constexpr std::uint32_t kMemIn = 0x00403000u;   // fld dword [kMemIn]
    constexpr std::uint32_t kMemOut = 0x00403004u;  // fstp dword [kMemOut]
    constexpr std::uint32_t kStackTop = 0x00410000u;
    constexpr std::uint32_t kResumeEa = 0x00401456u;

    constexpr std::uint32_t kInputBits = 0x3FC00000u;   // 1.5f
    constexpr std::uint32_t kLoopBits = 0x3FC00000u;    // 1.5f（loop root 的 fstp）
    constexpr std::uint32_t kLiveBits = 0x41380000u;    // 11.5f（1.5 + 活 ST(0)=10）
    constexpr std::uint32_t kStaleBits = 0x447A2000u;   // 1000.5f（1.5 + 陈旧 999）
    constexpr double kLiveSt0 = 10.0;
    constexpr double kStaleSt0 = 999.0;

    std::uint8_t zeros[64] = {};
    LIFT_CHECK(m.placeData(kMemIn, zeros, sizeof(zeros)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));

    put32(m.mem, kMemIn, kInputBits);   // fld 的输入 = 1.5f
    put32(m.mem, kMemOut, 0xDEADBEEFu); // 输出槽先铺哨兵
    put32(m.mem, kStackTop - 4u, kResumeEa);  // [esp] = 返回地址

    // ---- inline root（`fld` / `faddp` / `fstp` + `fnstsw ax`）----
    {
        g_current_case = "x87-inline/live-fpu";
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[0] = 0xDEAD0000u;   // EAX 高 16 必须保留（`fnstsw ax` 只写 AX）
        h->state.r.r[4] = kStackTop - 4u;  // ESP
        h->state.r.eip = kEaInline;
        // 陈旧 canonical FPU：与活值不同，且状态字 / top 都是已定义的哨兵。
        h->state.f.st[0] = kStaleSt0;
        h->state.f.cw = 0x037Fu;
        h->state.f.sw = 0x5432u;
        h->state.f.top = 0;
        h->state.f.tag = 0xFFFCu;  // slot 0 valid、其余 7 槽 empty（否则 fld 走栈上溢臂）
        // 活 X86.fpu：权威面。
        cpu.fpu = L::X87State{};
        cpu.fpu.regs[0] = kLiveSt0;
        cpu.fpu.control = 0x037Fu;
        cpu.fpu.status = 0;
        cpu.fpu.top = 0;
        cpu.fpu.tag = 0xFFFCu;  // slot 0 valid、其余 7 槽 empty

        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        // guest 内存结果必须来自活 X86.fpu（11.5f），⛔ 不是陈旧 canonical 的 1000.5f。
        LIFT_CHECK_MEM_U32(m.mem, kMemOut, kLiveBits);
        LIFT_CHECK_NE_U32(m.mem.rd32(kMemOut), kStaleBits);
        // `fnstsw ax`：低 16 = 活状态字（`x87SyncTop` 后 TOP=1 ⇒ 0x0800），高 16 保留。
        LIFT_CHECK_EQ_U32(h->state.r.r[0] & 0xFFFF0000u, 0xDEAD0000u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0] & 0xFFFFu, cpu.fpu.status & 0xFFFFu);
        LIFT_CHECK_NE_U32(h->state.r.r[0] & 0xFFFFu, h->state.f.sw);
        // 活 X86.fpu 被更新（fstp 后 top=1、ST(0) 物理槽 regs[0]=11.5）；陈旧 canonical 一个字节不动。
        LIFT_CHECK_EQ_U32(cpu.fpu.top, 1u);
        LIFT_CHECK(cpu.fpu.regs[0] == 11.5);
        LIFT_CHECK(h->state.f.st[0] == kStaleSt0);
        LIFT_CHECK_EQ_U32(h->state.f.sw, 0x5432u);
        // 返回形状（9 槽 live-out + ret）。
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }

    // ---- helper root（`fsin` ⇒ `@lift_x87_sem(ptr %cpu, i32)`）----
    {
        g_current_case = "x87-helper/fsin";
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[0] = 0x12340000u;
        h->state.r.r[4] = kStackTop - 4u;
        h->state.r.eip = kEaHelper;
        h->state.f.st[0] = kStaleSt0;
        h->state.f.cw = 0x037Fu;
        h->state.f.sw = 0x4321u;
        h->state.f.top = 0;
        h->state.f.tag = 0xFFFCu;
        put32(m.mem, kStackTop - 4u, kResumeEa);

        cpu.fpu = L::X87State{};
        cpu.fpu.regs[0] = 0.5;
        cpu.fpu.control = 0x037Fu;
        cpu.fpu.status = 0;
        cpu.fpu.top = 0;
        cpu.fpu.tag = 0xFFFCu;
        cpu.running = true;

        const L::proto::GuestRet r = g_401100(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        // helper 结果必须来自活 cpu.fpu（sin(0.5)），⛔ 不是陈旧 canonical 的 sin(999)。
        LIFT_CHECK(std::fabs(cpu.fpu.regs[0] - std::sin(0.5)) < 1e-12);
        LIFT_CHECK(cpu.fpu.regs[0] != kStaleSt0);
        LIFT_CHECK(h->state.f.st[0] == kStaleSt0);
        LIFT_CHECK_EQ_U32(h->state.f.sw, 0x4321u);
        LIFT_CHECK(cpu.running);
        // 9 槽 live-in/out 与返回形状不变。
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x12340000u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }
    // ---- loop root（`fld` 内联续接 + 自环 `jnz`；ECX=0 走退出）----
    {
        g_current_case = "x87-loop/self-edge-label";
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[1] = 0u;               // ECX = 0 ⇒ jnz 不取，走退出
        h->state.r.r[4] = kStackTop - 4u;   // ESP
        h->state.r.eip = kEaLoop;
        h->state.f.st[0] = kStaleSt0;
        h->state.f.cw = 0x037Fu;
        h->state.f.sw = 0x5321u;
        h->state.f.top = 0;
        h->state.f.tag = 0xFFFCu;
        put32(m.mem, kMemOut, 0xDEADBEEFu);
        put32(m.mem, kStackTop - 4u, kResumeEa);

        cpu.fpu = L::X87State{};
        cpu.fpu.regs[0] = kLiveSt0;
        cpu.fpu.control = 0x037Fu;
        cpu.fpu.status = 0;
        cpu.fpu.top = 0;
        cpu.fpu.tag = 0xFFFCu;
        cpu.running = true;

        const L::proto::GuestRet r = g_401200(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_MEM_U32(m.mem, kMemOut, kLoopBits);
        LIFT_CHECK_EQ_U32(cpu.fpu.top, 0u);
        LIFT_CHECK_EQ_U32(h->state.f.sw, 0x5321u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
    }

    // ---- stop-ghost root（`movlpd` = Op::Other 的停路径不执行；EAX=0 走 jz）----
    {
        g_current_case = "x87-stop-ghost/preds";
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[0] = 0u;               // EAX = 0 ⇒ test 置 ZF=1 ⇒ jz 到 0x401340
        h->state.r.r[4] = kStackTop - 4u;
        h->state.r.eip = kEaStopGhost;
        h->state.f.st[0] = kStaleSt0;
        h->state.f.sw = 0x6123u;
        h->state.f.top = 0;
        h->state.f.tag = 0xFFFCu;
        put32(m.mem, kStackTop - 4u, kResumeEa);

        cpu.fpu = L::X87State{};
        cpu.fpu.control = 0x037Fu;
        cpu.fpu.status = 0;
        cpu.fpu.top = 0;
        cpu.fpu.tag = 0xFFFCu;
        cpu.running = true;

        const L::proto::GuestRet r = g_401300(h, m.mem.host(0), kResumeEa);

        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
        LIFT_CHECK(cpu.running);
    }
#else
    LIFT_SKIP("synthetic PE C2-x87 fixture not generated (clang/node missing)");
#endif
    return finish("proto-x87-lifted");
}
