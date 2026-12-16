// C2-7 lifted fixture：**生成物**的 intrinsic `_memcpy` D 根入口。
//
// 夹具来源：`tools/make-c2-intrinsic-pe.mjs` 的合成 PE + `tests/ir/intrinsics_c2_intrinsic.txt`
// （专属 intrinsics 表：`pe-sha256` 匹配合成 PE；`ea 0x00401000` 是该 PE 的已发射单元根）。
// 三个 root（`--proto-dabi` 列表 > 1 ⇒ P2b closure）：
//   · 0x401000：intrinsic 单元根（真实 guest 体 `xor eax,eax ; ret` 只作目标形态；fresh entry
//                走 D 内建入口 `lintr_entry_401000`，不执行它）
//   · 0x401100 / 0x401200：普通 root，只为 root 数 > 1 ⇒ closure。
//
// 判据（红 = intrinsic D gate / D 入口形状 / memmove 顺序 / EAX-ESP 更新 / `%g_out` 形状）：
//   · 正常：memmove 生效；EAX=dst、ESP+=4、EIP=resume（= [esp]）；EFLAGS / 其它槽保持入口当前值；
//     status 0。
//   · 重叠：dst > src 的 16 B 重叠按 memmove 语义（不是前向 memcpy）；EAX/ESP/EIP/status 同正常。
//   · 返回地址被 dst 改写：`[esp]` 槽被 memmove 写成新 EA ⇒ `resume` 是**新值**，不是入口值；
//     status = BAIL|resume（非 0）、EIP=resume、EAX=dst、ESP+=4 仍成立（既有 intrinsics 契约）。
//   · 生成 IR（`LIFT_C2_INTRINSIC_LL`）：D 体 `@g_401000_s` 的 `entry_pdabi` 根分支去
//     `lintr_entry_401000`（不是 `bb_401000`；`bb_401000` 仍照发）、memmove 调用之后才 load `[esp]`、
//     无 U `ret i32`、`used_intrinsic_memcpy` 让 `llvm.memmove` declare 出现、走
//     `dabiCommitAndReturn`（`%g_401000_out` 返回）。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_c2_intrinsic_stub.cpp`（`LIFT_C2_INTRINSIC_LIFTED`
//   未定义），本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
// ★ 未覆盖：单根（!closure）intrinsic D 仍被门拒；real `_memcpy` 的其它调用点 / C1b。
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

namespace {

constexpr std::uint32_t kStackTop = 0x00410000u;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kBadRetEa = 0x00401567u;
constexpr std::uint32_t kEaIntrinsic = 0x00401000u;
constexpr std::uint32_t kSrc = 0x00403000u;
constexpr std::uint32_t kDst = 0x00403100u;
constexpr std::uint32_t kData = 0x00403200u;

constexpr std::uint32_t kSentinelEbx = 0x55667788u;
constexpr std::uint32_t kSentinelEcx = 0x22222222u;
constexpr std::uint32_t kSentinelEdx = 0x33333333u;
constexpr std::uint32_t kSentinelEsi = 0x66666666u;
constexpr std::uint32_t kSentinelEdi = 0x77777777u;
constexpr std::uint32_t kSentinelEbp = 0x11223344u;
constexpr std::uint32_t kSentinelEflags = 0x00000246u;

void resetState(L::proto::HostCtx* h, std::uint32_t eip) {
    std::memset(&h->state, 0, sizeof(h->state));
    // 入口 9 槽：EAX/ESP 会被 intrinsic 改写；其余槽 + EFLAGS 必须保持（当前入口值）。
    h->state.r.r[0] = 0x11111111u;
    h->state.r.r[1] = kSentinelEcx;
    h->state.r.r[2] = kSentinelEdx;
    h->state.r.r[3] = kSentinelEbx;
    h->state.r.r[4] = kStackTop - 4u;  // ESP 指向返回地址槽
    h->state.r.r[5] = kSentinelEbp;
    h->state.r.r[6] = kSentinelEsi;
    h->state.r.r[7] = kSentinelEdi;
    h->state.r.eflags = kSentinelEflags;
    h->state.r.eip = eip;
    h->state.s.seg[0] = 0xA1A2u;
    h->state.s.seg[1] = 0xB3B4u;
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
}

void checkPreservedCanonical(const L::proto::HostCtx* h) {
    LIFT_CHECK_EQ_U32(h->state.s.seg[0], 0xA1A2u);
    LIFT_CHECK_EQ_U32(h->state.s.seg[1], 0xB3B4u);
    LIFT_CHECK_EQ_U32(h->state.f.cw, 0x037Fu);
    LIFT_CHECK_EQ_U32(h->state.f.sw, 0x0000u);
    LIFT_CHECK_EQ_U32(h->state.f.top, 0x00u);
    LIFT_CHECK_EQ_U32(h->state.f.tag, 0xFFFFu);
}

// 入口其它槽 + EFLAGS 必须原样（intrinsic 只写 EAX / ESP）。
void checkOtherSlots(const L::proto::HostCtx* h) {
    LIFT_CHECK_EQ_U32(h->state.r.r[1], kSentinelEcx);
    LIFT_CHECK_EQ_U32(h->state.r.r[2], kSentinelEdx);
    LIFT_CHECK_EQ_U32(h->state.r.r[3], kSentinelEbx);
    LIFT_CHECK_EQ_U32(h->state.r.r[5], kSentinelEbp);
    LIFT_CHECK_EQ_U32(h->state.r.r[6], kSentinelEsi);
    LIFT_CHECK_EQ_U32(h->state.r.r[7], kSentinelEdi);
    LIFT_CHECK_EQ_U32(h->state.r.eflags, kSentinelEflags);
    checkPreservedCanonical(h);
}

#ifdef LIFT_C2_INTRINSIC_LL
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
    // 整份生成物：`llvm.memmove` declare 出现（`used_intrinsic_memcpy` 必须置位）。
    LIFT_CHECK(text.find("declare void @llvm.memmove.p0.p0.i32(ptr, ptr, i32, i1 immarg)") !=
               std::string::npos);
    const std::string body = dBody(text, kEaIntrinsic);
    LIFT_CHECK(!body.empty());
    if (body.empty()) return;
    // D 体不得退回 U 形状（U 的 `ret i32` / `@lift_stop(ptr %cpu`）。
    LIFT_CHECK(body.find("ret i32 ") == std::string::npos);
    LIFT_CHECK(body.find("@lift_stop(ptr %cpu") == std::string::npos);
    // root entry 分支：`entry_pdabi` → `lintr_entry_401000`；guest 根块仍照发。
    LIFT_CHECK(body.find("entry_pdabi:") != std::string::npos);
    LIFT_CHECK(body.find("br label %lintr_entry_401000") != std::string::npos);
    LIFT_CHECK(body.find("lintr_entry_401000:") != std::string::npos);
    LIFT_CHECK(body.find("bb_401000:") != std::string::npos);
    // 无 `entry_pdabi → bb_401000`（intrinsic 根 branch 去内建入口）。
    LIFT_CHECK(body.find("br label %bb_401000") == std::string::npos);
    // memmove 调用出现；`resume`（读 `[esp]`）必须在 memmove **之后**。
    const std::size_t iMove = body.find("call void @llvm.memmove.p0.p0.i32(");
    LIFT_CHECK(iMove != std::string::npos);
    if (iMove != std::string::npos) {
        const std::size_t iLoad = body.find("load i32, ptr ", iMove);
        const std::size_t iIcmp = body.find("icmp eq i32 ", iMove);
        LIFT_CHECK(iLoad != std::string::npos);
        LIFT_CHECK(iIcmp != std::string::npos);
        LIFT_CHECK(iLoad < iIcmp);
    }
    // 走 `dabiCommitAndReturn`：`%g_401000_out` 返回 + status 0/BAIL 选择。
    LIFT_CHECK(body.find("ret %g_401000_out") != std::string::npos);
    LIFT_CHECK(body.find("%g_401000_out zeroinitializer") != std::string::npos);
    LIFT_CHECK(body.find("pd_v1_commit_") != std::string::npos);
    // 内建块只发一次 memmove。
    LIFT_CHECK_EQ_U32(countOf(body, "call void @llvm.memmove.p0.p0.i32("), 1u);
}
#endif

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-c2-intrinsic-lifted";
#ifdef LIFT_C2_INTRINSIC_LIFTED
    lift_fixture::Bare m;
    L::X86& cpu = m.cpu;
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));
    LIFT_CHECK(h->cpu == &cpu);
    h->stats = false;

    std::uint8_t stack[0x40] = {};
    // 覆盖 [kStackTop-0x20, kStackTop+0x20)：返回地址槽 + 参数槽 dst/src/n 都可写。
    LIFT_CHECK(m.placeData(kStackTop - 0x20u, stack, sizeof(stack)));
    std::uint8_t data[0x100] = {};
    for (int i = 0; i < 0x100; ++i) data[i] = static_cast<std::uint8_t>(0x10 + i);
    LIFT_CHECK(m.placeData(kData, data, sizeof(data)));

    // ---- 正常：memmove 生效；EAX=dst、ESP+=4、EIP=resume；其它槽 / flags 当前 ----
    {
        g_current_case = "c2-intrinsic/normal";
        const std::uint8_t src16[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
        LIFT_CHECK(m.placeData(kSrc, src16, sizeof(src16)));
        std::uint8_t sentinel[16];
        std::memset(sentinel, 0xAA, sizeof(sentinel));
        LIFT_CHECK(m.placeData(kDst, sentinel, sizeof(sentinel)));
        resetCall(h, kEaIntrinsic);
        m.mem.wr32(kStackTop - 4u, kResumeEa);  // [esp] = 返回地址
        m.mem.wr32(kStackTop, kDst);            // [esp+4] = dst
        m.mem.wr32(kStackTop + 4u, kSrc);       // [esp+8] = src
        m.mem.wr32(kStackTop + 8u, 16u);        // [esp+12] = n
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kDst);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
        for (int i = 0; i < 16; ++i)
            LIFT_CHECK_EQ_U32(m.mem.rd8(kDst + static_cast<std::uint32_t>(i)),
                              static_cast<std::uint32_t>(0x10 + i));
        LIFT_CHECK_EQ_U32(m.mem.rd32(kDst + 12u), 0x1F1E1D1Cu);
        checkOtherSlots(h);
    }

    // ---- 重叠：dst > src 的 16 B 重叠 ⇒ memmove 语义（不是前向 memcpy）----
    {
        g_current_case = "c2-intrinsic/overlap";
        // 源区 20 B：0x10..0x23；dst = src+4、n = 16 ⇒ 结果是原 0x10..0x1F 落到 +4..+19。
        for (int i = 0; i < 20; ++i) m.mem.wr8(kData + static_cast<std::uint32_t>(i),
                                               static_cast<std::uint8_t>(0x10 + i));
        resetCall(h, kEaIntrinsic);
        m.mem.wr32(kStackTop - 4u, kResumeEa);
        m.mem.wr32(kStackTop, kData + 4u);
        m.mem.wr32(kStackTop + 4u, kData);
        m.mem.wr32(kStackTop + 8u, 16u);
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kData + 4u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
        for (int i = 0; i < 16; ++i)
            LIFT_CHECK_EQ_U32(m.mem.rd8(kData + 4u + static_cast<std::uint32_t>(i)),
                              static_cast<std::uint32_t>(0x10 + i));
        LIFT_CHECK_EQ_U32(m.mem.rd32(kData + 16u), 0x1F1E1D1Cu);
        checkOtherSlots(h);
    }

    // ---- 返回地址被 dst 改写：resume 读的是 memmove **之后**的 `[esp]` ----
    {
        g_current_case = "c2-intrinsic/return-address-overwritten";
        LIFT_CHECK(m.placeData(kData, &kBadRetEa, 4u));
        resetCall(h, kEaIntrinsic);
        m.mem.wr32(kStackTop - 4u, kResumeEa);
        m.mem.wr32(kStackTop, kStackTop - 4u);  // dst 指向返回地址槽
        m.mem.wr32(kStackTop + 4u, kData);      // src = kBadRetEa 的字节
        m.mem.wr32(kStackTop + 8u, 4u);         // n = 4
        const L::proto::GuestRet r = g_401000(h, m.mem.host(0), kResumeEa);
        // resume != 入口 ret_ea ⇒ BAIL|resume（非 0）；EIP 仍是改写后的返回值。
        LIFT_CHECK_EQ_U32(r.status, 0x80000000u | kBadRetEa);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kBadRetEa);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], kStackTop - 4u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kStackTop - 4u), kBadRetEa);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kData), kBadRetEa);
        checkOtherSlots(h);
    }

#ifdef LIFT_C2_INTRINSIC_LL
    // ---- 生成 IR 形状（D 入口分支 / memmove 后读 [esp] / 无 U ret i32 / dabiCommitAndReturn）----
    g_current_case = "c2-intrinsic/ir-shape";
    checkIrShape(LIFT_C2_INTRINSIC_LL);
#endif
#else
    LIFT_SKIP("synthetic PE C2-7 intrinsic fixture not generated (clang/node missing)");
#endif
    return finish("proto-c2-intrinsic-lifted");
}
