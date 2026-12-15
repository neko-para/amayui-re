// U1 lifted fixture：**生成物**的 D 体 `fs:0` 读写 —— 运行期语义断言（补 boot-240 的不足）。
//
// 夹具来源：`tools/make-fsgs-pe.mjs` 的合成 PE（0x401000 读 fs:0 → 存 EDX → 写 fs:0 → ret；
// 另一个 0x401100=ret 只为让 `--proto-dabi` 列表 >1、进入 P2b closure）。
// `lift-gen --proto-dabi 0x401000,0x401100` 生成 `@g_401000`，链接进本测试后直接调用。
//
// 判据（红 = D 体 fs/gs lowering 错）：
//   · `X86.fs_base` = 正确且**已提交**的地址 `kRight`；`HostCtx.state.s.fs_base` 故意设为
//     **另一个已提交**地址 `kWrong`（陈旧 canonical，值不同）⇒ 生成体必须走
//     `%host → HostCtx.cpu → X86.fs_base`，⛔ 不能读 `%host+52`（HostCtx.state.s.fs_base）。
//     若读错地址，EDX 会是 `kWrong` 处 put 的哨兵（0xBBBB0002）而不是 `kRight` 的 0xAAAA0001。
//   · 写只落在 `kRight`（0x11223344）；`kWrong` 保持 0xBBBB0002 不变。
//   · canonical `h->state.s.fs_base` 不被 guest 指令改写（仍是 kWrong）。
//   · EAX=0x11223344、EDX=0xAAAA0001、EIP=ret_ea、ESP 弹掉返回地址。
//   ⛔ 不放宽成"函数返回 0"之类；也不改 `eaOf` 的 U 体路径来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_fsgs_stub.cpp`（`LIFT_FSGS_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖（U1 未做）：`lea` / rep-string 操作数的 fs/gs 语义、`gs:`、非零 disp / 32 位回绕、
//   异常展开路径（0x45EAC0 的 SEH handler）；见 U1 报告。
#include <cstdint>
#include <cstring>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/x86.h"
#include "fake_x86.h"

namespace L = lift;

// 生成物符号（`@g_401000` 的 C 名）；返回 `%GuestRet`（8 B，寄存器返回）。
extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);

namespace {

void put32(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    std::memcpy(mem.host(ea), &v, sizeof(v));
}

std::uint32_t get32(L::GuestMemory& mem, std::uint32_t ea) {
    std::uint32_t v = 0;
    std::memcpy(&v, mem.host(ea), sizeof(v));
    return v;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-fsgs-lifted";
#ifdef LIFT_FSGS_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    constexpr std::uint32_t kEa = 0x00401000u;
    constexpr std::uint32_t kRight = 0x00403000u;  // 活 X86.fs_base（正确）
    constexpr std::uint32_t kWrong = 0x00402000u;  // HostCtx.state.s.fs_base（陈旧 canonical）
    constexpr std::uint32_t kStackTop = 0x00410000u;
    constexpr std::uint32_t kResumeEa = 0x00401456u;
    constexpr std::uint32_t kReadValue = 0xAAAA0001u;
    constexpr std::uint32_t kWrongSentinel = 0xBBBB0002u;
    constexpr std::uint32_t kWriteValue = 0x11223344u;

    std::uint8_t zeros[64] = {};
    LIFT_CHECK(m.placeData(kRight, zeros, sizeof(zeros)));
    LIFT_CHECK(m.placeData(kWrong, zeros, sizeof(zeros)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));

    put32(m.mem, kRight, kReadValue);      // fs:0 的**正确**内容
    put32(m.mem, kWrong, kWrongSentinel);  // 错读 HostCtx.state.s.fs_base 时会读到这里

    // canonical = 唯一真源；cpu 侧故意留另一组（入口同步/回写判据）。
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[4] = kStackTop - 4u;  // ESP
    h->state.r.eip = kEa;
    // ★ 这就是本夹具的核心：live X86.fs_base 与陈旧 canonical fs_base 指向不同已提交地址。
    h->state.s.fs_base = kWrong;
    cpu.fs_base = kRight;
    cpu.r[0] = 0xDEADu;
    cpu.r[1] = 0xDEADu;
    cpu.r[2] = 0xDEADu;
    put32(m.mem, kStackTop - 4u, kResumeEa);  // [esp] = 返回地址

    const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

    LIFT_CHECK_EQ_U32(r.status, 0u);
    // 读侧：EDX = 从 fs:0 读到的值，必须来自 live X86.fs_base（kRight），不是陈旧 canonical（kWrong）。
    LIFT_CHECK_EQ_U32(h->state.r.r[2], kReadValue);
    LIFT_CHECK_NE_U32(h->state.r.r[2], kWrongSentinel);
    // 写侧：EAX = 写入值；只有 kRight 被改写，kWrong 保持哨兵不变。
    LIFT_CHECK_EQ_U32(h->state.r.r[0], kWriteValue);
    LIFT_CHECK_MEM_U32(m.mem, kRight, kWriteValue);
    LIFT_CHECK_MEM_U32(m.mem, kWrong, kWrongSentinel);
    // 写 guest memory 不得改 canonical state.s.fs_base（它不是活镜像，也不被 guest 写）。
    LIFT_CHECK_EQ_U32(h->state.s.fs_base, kWrong);
    // 返回形状。
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);  // ret 弹掉返回地址
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);   // 返回调用者
    LIFT_CHECK_EQ_U32(get32(m.mem, kRight), kWriteValue);
#else
    LIFT_SKIP("synthetic PE U1 fsgs fixture not generated (clang/node missing)");
#endif
    return finish("proto-fsgs-lifted");
}
