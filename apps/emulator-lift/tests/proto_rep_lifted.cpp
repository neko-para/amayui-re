// M45-2 lifted fixture（P2b-0）：**生成物**里的 `rep stosd` 之后，canonical 的 ECX/EDI/ESI
// 是否来自 `st_done_` 合并块的**重载**（而不是调用前的旧值）。
//
// 与 `tests/proto_dabi.cpp` 的 M45-2 的区别：那条**直接调 `lift_proto_rep_bulk`**（helper 级），
// 证明不了生成的 `@g_<EA>` 体在 `rep` 之后回到合并块时重载的是**已更新**的 canonical。
//
// 夹具来源：`tools/make-rep-pe.mjs` 的合成 PE（0x401000 单 entry / 单 block / ret；
// 另一个 0x401100=ret 只为让 `--proto-dabi` 列表 >1、进入 P2b closure）。
// `lift-gen --proto-dabi 0x401000,0x401100` 生成 `@g_401000`，链接进本测试后直接调用。
//
// 判据（红 = 生成体的 `st_done_` 重载错）：
//   canonical ECX == 0；EDI == 0x402000 + 8*4；ESI == 0x403000（stos 不写 ESI）；
//   EAX == 0xAA（stosd 写的值）；EIP == 调用者的 ret_ea；目标内存 32 B 全是 0xAA。
//   ⛔ 不放宽成"函数返回 0"之类；也不改 `repBulkExecute` 的 stos 分支来通过。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_rep_stub.cpp`（`LIFT_REP_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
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

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "M45-2/lifted";
#ifdef LIFT_REP_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    constexpr std::uint32_t kEa = 0x00401000u;
    constexpr std::uint32_t kDst = 0x00402000u;
    constexpr std::uint32_t kSrc = 0x00403000u;
    constexpr std::uint32_t kStackTop = 0x00410000u;
    constexpr std::uint32_t kResumeEa = 0x00401456u;

    std::uint8_t zeros[64] = {};
    LIFT_CHECK(m.placeData(kDst, zeros, sizeof(zeros)));
    LIFT_CHECK(m.placeData(kSrc, zeros, sizeof(zeros)));
    std::uint8_t stack[0x100] = {};
    LIFT_CHECK(m.placeData(kStackTop - sizeof(stack), stack, sizeof(stack)));

    // canonical = 唯一真源；cpu 侧故意留另一组（入口同步/回写判据）。
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[4] = kStackTop - 4u;  // ESP
    h->state.r.r[6] = kSrc;            // ESI = a（stos 不写它）
    h->state.r.eip = kEa;
    cpu.r[1] = 0xDEADu;
    cpu.r[6] = 0xDEADu;
    cpu.r[7] = 0xDEADu;
    put32(m.mem, kStackTop - 4u, kResumeEa);  // [esp] = 返回地址

    const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);

    LIFT_CHECK_EQ_U32(r.status, 0u);
    LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);                // ECX == 0
    LIFT_CHECK_EQ_U32(h->state.r.r[7], kDst + 8u * 4u);    // EDI == b + n（n = 8 * 4）
    LIFT_CHECK_EQ_U32(h->state.r.r[6], kSrc);              // ★ stos 不写 ESI
    LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x000000AAu);       // EAX = stosd 写的值
    LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);         // ret 弹掉返回地址
    LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);          // 返回调用者
    for (int i = 0; i < 8; ++i) {
        LIFT_CHECK_MEM_U32(m.mem, kDst + 4u * static_cast<std::uint32_t>(i), 0x000000AAu);
    }
    LIFT_CHECK_MEM_U32(m.mem, kDst + 8u * 4u, 0u);  // 边界：第 9 个 dword 未写
#else
    LIFT_SKIP("synthetic PE M45-2 fixture not generated (clang/node missing)");
#endif
    return finish("lift-proto-rep-lifted");
}
