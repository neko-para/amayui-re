// emulator-lift · P2b-6：`HostCtx` canonical 同步的**四组单测**（v14 §3.7 / §8.2 的 M45）
// + fault 冷块计数器 / canonical 兜底可达性（review m2 / m8）。
//
// 判据（红了意味着什么）：下面每组都先把 **canonical（HostCtx.state）** 与 **cpu** 的同一字段
// 设成**不同**值，再调 D-ABI 包装；断言 canonical 等于 **helper 写完的值**（⛔ 不是调用前的值）。
//   M45-1 clock/peek：canonical 的 EAX/ESP/EIP = 叶子后状态（入口同步生效）；peek 的 `kLiftHalt`
//          情形断言返回 `kLiftHalt` 且 `cpu.running == false`（`%GuestState` 没有 running 字段）。
//   M45-2 rep `stos`：canonical ECX==0 / EDI == b + n / **ESI == a 不变**（`stos` 不写 ESI）；
//          `movs` 另测 ESI 推进。`n = count × size`。⛔ 不改 `repBulkExecute` 的 `stos` 分支。
//   M45-3 host hook：先 `resetHostHookState(false)`；canonical EAX=X、cpu EAX=Y ⇒ recovery 后
//          canonical EAX==0、`recovery_prior_eax==X`、`cpu.eax()==0`。
//   M45-4 instr hook（只读）：装 `wants_dispatch` sink + 铺 engine/frame ⇒ `on_dispatch` 计数 ≥1，
//          且调用前后 canonical 的 8 GPR + eflags + esp + eip **逐字节相同**。
//
// ★ 顶层无条件注册 ⇒ **pure** 档（假 GuestMemory / X86 / ShimRegistry / Clock；零 AOT、零安装）。
// ★ 本原型 canonical 的活镜像是 40 B（`GuestRegs`）⇒ 同步口径 40 B，⛔ 不是 v14 的 2×268 B。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "aot/guest_state.h"
#include "aot/host_hook.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/aot_hook_ea.h"
#include "core/engine_marker.h"
#include "core/fault_state.h"
#include "core/memory.h"
#include "core/seh.h"
#include "core/shims.h"
#include "core/x86.h"
#include "fake_x86.h"
#include "host/instr_hook.h"
#include "win32-shim/register.h"

namespace {

namespace L = lift;

constexpr std::uint32_t kIatEa = 0x00410000u;
constexpr std::uint32_t kIatRva = 0x00010000u;
constexpr std::uint32_t kStubPage = 0x7FFE2000u;
constexpr std::uint32_t kShimSlots = 256u;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kMsgEa = 0x00420000u;  // WinMessage 28 B
constexpr std::uint32_t kRepDst = 0x00430000u;
constexpr std::uint32_t kRepSrc = 0x00431000u;
constexpr std::uint32_t kStackTop = L::GuestLayout{}.stack_top;

std::uint64_t fixedRawNow100ns() { return 12345678901234ull; }

// 合成导入表：0 = winmm!timeGetTime（ClockMs 快路径）、1 = user32!PeekMessageA（PeekDirect）。
bool setupImports(lift_fixture::Bare& m, L::PeImage* img, std::string* err) {
    if (!m.ok) {
        *err = m.err;
        return false;
    }
    L::registerTimeShims(m.shims);
    L::registerUser32WindowShims(m.shims);
    img->image_base = 0x00400000u;
    img->imports.resize(2);
    img->imports[0].module = "WINMM.dll";
    img->imports[0].name = "timeGetTime";
    img->imports[0].iat_rva = kIatRva + 0u;
    img->imports[1].module = "USER32.dll";
    img->imports[1].name = "PeekMessageA";
    img->imports[1].iat_rva = kIatRva + 4u;
    const std::uint32_t zeros[2] = {0, 0};
    if (!m.placeData(kIatEa, zeros, sizeof(zeros))) {
        *err = m.err;
        return false;
    }
    return m.shims.bind(m.mem, *img, kStubPage, kShimSlots, err);
}

void put32(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    LIFT_CHECK(mem.committed(ea, 4u));
    mem.wr32(ea, v);
}

// canonical / cpu 设成不同值（入口同步的判据）。`canonical_esp` 是**正确**的那一份。
void armCanonical(L::proto::HostCtx* h, L::X86& cpu, std::uint32_t canonical_esp, std::uint32_t canonical_eip) {
    std::memset(&h->state, 0, sizeof(h->state));
    h->state.r.r[0] = 0xAAAA0001u;  // EAX
    h->state.r.r[4] = canonical_esp;
    h->state.r.eflags = 0x246u;
    h->state.r.eip = canonical_eip;
    cpu.r[0] = 0xBBBB0002u;         // 与 canonical 不同：漏了入口同步就会读到它
    cpu.esp() = canonical_esp - 0x40u;
    cpu.eip = 0xCCCC0003u;
    cpu.eflags = 0x99u;
    cpu.running = true;
}

// ★ D→U 直接调用（`lift_call_guest`）的假 callee（G2）。静态量保证能直接当 `LiftFn` 传。
struct DuCallProbe {
    static bool saw_regs;
    static bool saw_eip;
    static bool saw_eflags;
    static std::uint32_t expect_r[8];
    static std::uint32_t expect_eip;
    static std::uint32_t expect_eflags;
    static std::uint32_t ret_value;
    static std::uint32_t wrote_r[8];
    static std::uint32_t wrote_eflags;
    static std::uint32_t wrote_eip;
    static std::uint32_t got_target;
    static int calls;

    static std::uint32_t run(void* cpu_ptr, std::uint8_t* mem, std::uint32_t target) {
        (void)mem;
        L::X86& c = *static_cast<L::X86*>(cpu_ptr);
        ++calls;
        got_target = target;
        saw_regs = true;
        for (int i = 0; i < 8; ++i)
            if (c.r[i] != expect_r[i]) saw_regs = false;
        saw_eflags = (c.eflags == expect_eflags);
        // 入口只拷 36 B ⇒ cpu.eip 必须仍是调用前的值（D canonical.eip 是陈旧的，不能拿它覆盖）。
        saw_eip = (c.eip == expect_eip);
        for (int i = 0; i < 8; ++i) c.r[i] = wrote_r[i];
        c.eflags = wrote_eflags;
        c.eip = wrote_eip;  // 出向 40 B 必须把它带回 canonical
        return ret_value;
    }
};

bool DuCallProbe::saw_regs = false;
bool DuCallProbe::saw_eip = false;
bool DuCallProbe::saw_eflags = false;
std::uint32_t DuCallProbe::expect_r[8] = {};
std::uint32_t DuCallProbe::expect_eip = 0;
std::uint32_t DuCallProbe::expect_eflags = 0;
std::uint32_t DuCallProbe::ret_value = 0;
std::uint32_t DuCallProbe::wrote_r[8] = {};
std::uint32_t DuCallProbe::wrote_eflags = 0;
std::uint32_t DuCallProbe::wrote_eip = 0;
std::uint32_t DuCallProbe::got_target = 0;
int DuCallProbe::calls = 0;

bool saveOnStats() {
#ifdef _WIN32
    return _putenv_s("LIFT_PROTO_DABI_STATS", "1") == 0;
#else
    return setenv("LIFT_PROTO_DABI_STATS", "1", 1) == 0;
#endif
}

}  // namespace

int main() {
    using namespace lift_test;
    saveOnStats();
    lift_fixture::Bare m;
    std::string err;
    L::PeImage img;
    g_current_case = "M45-1/setup";
    LIFT_CHECK(setupImports(m, &img, &err));
    if (!err.empty()) std::fprintf(stderr, "setup: %s\n", err.c_str());
    L::X86& cpu = m.cpu;
    cpu.clock = &m.clock;
    m.clock.setRawNowForTest(&fixedRawNow100ns);
    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));

    const L::ShimDef* clock = m.shims.byImportIndex(0);
    const L::ShimDef* peek = m.shims.byImportIndex(1);
    LIFT_CHECK(clock != nullptr && peek != nullptr);
    LIFT_CHECK(clock->fast == L::FastShim::ClockMs);
    LIFT_CHECK(peek->fast == L::FastShim::PeekDirect);
    put32(m.mem, kIatEa + 0u, clock->stub_ea);
    put32(m.mem, kIatEa + 4u, peek->stub_ea);

    // ---- M45-1a：ClockMs 快路径（canonical EAX/ESP/EIP → 叶子后状态）----
    g_current_case = "M45-1/clock-ms-canonical";
    {
        armCanonical(h, cpu, kStackTop - 4u, 0u);
        put32(m.mem, kStackTop - 4u, kResumeEa);
        cpu.insns = 100;
        const std::uint32_t ret =
            L::lift_proto_clock_ms_direct(h, 0u, kIatEa, clock->stub_ea);
        LIFT_CHECK_EQ_U32(ret, kResumeEa);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop);         // ESP += 4（叶子弹返回地址）
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
        LIFT_CHECK(h->state.r.r[0] != 0xAAAA0001u);            // 叶子写了 EAX
        LIFT_CHECK_EQ_U32(h->state.r.r[0], cpu.r[0]);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], cpu.esp());
        LIFT_CHECK_EQ_U32(h->state.r.eip, cpu.eip);
    }

    // ---- M45-1b：PeekMessageA 快路径（空队列）+ kLiftHalt 情形 ----
    g_current_case = "M45-1/peek-canonical";
    {
        static const std::uint8_t kZeroMsg[28] = {};
        LIFT_CHECK(m.placeData(kMsgEa, kZeroMsg, sizeof(kZeroMsg)));
        armCanonical(h, cpu, kStackTop - 0x20u, 0u);
        put32(m.mem, kStackTop - 0x20u, kResumeEa);
        put32(m.mem, kStackTop - 0x1Cu, kMsgEa);  // lpMsg
        put32(m.mem, kStackTop - 0x18u, 0u);      // hWnd
        put32(m.mem, kStackTop - 0x14u, 0u);      // min
        put32(m.mem, kStackTop - 0x10u, 0u);      // max
        put32(m.mem, kStackTop - 0x0Cu, 1u);      // PM_REMOVE
        const std::uint32_t ret = L::lift_proto_peek_direct(h, 1u, kIatEa + 4u);
        LIFT_CHECK_EQ_U32(ret, kResumeEa);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kStackTop - 8u);  // esp += 4 + 5*4
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResumeEa);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0u);              // 空队列 ⇒ 0
        LIFT_CHECK_EQ_U32(h->state.r.r[0], cpu.r[0]);
        LIFT_CHECK(cpu.running);  // 正常路径仍在跑
        // kLiftHalt 情形：叶子不看清 running，direct 包装负责把置停翻成 kLiftHalt。
        armCanonical(h, cpu, kStackTop - 0x20u, 0u);
        put32(m.mem, kStackTop - 0x20u, kResumeEa);
        put32(m.mem, kStackTop - 0x1Cu, kMsgEa);
        put32(m.mem, kStackTop - 0x18u, 0u);
        put32(m.mem, kStackTop - 0x14u, 0u);
        put32(m.mem, kStackTop - 0x10u, 0u);
        put32(m.mem, kStackTop - 0x0Cu, 1u);
        cpu.running = false;
        const std::uint32_t halt_ret = L::lift_proto_peek_direct(h, 1u, kIatEa + 4u);
        LIFT_CHECK_EQ_U32(halt_ret, ::kLiftHalt);
        LIFT_CHECK(!cpu.running);
        cpu.running = true;
    }

    // ---- M45-2：rep stos（ESI 不变 / ECX==0 / EDI 推进）；rep movs（ESI 也推进）----
    g_current_case = "M45-2/rep-stos-canonical";
    {
        static const std::uint8_t kDst[64] = {};
        LIFT_CHECK(m.placeData(kRepDst, kDst, sizeof(kDst)));
        LIFT_CHECK(m.placeData(kRepSrc, kDst, sizeof(kDst)));
        // canonical = 正确的一组；cpu = 另一组（入口同步的判据）。
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[1] = 8u;          // ECX
        h->state.r.r[6] = kRepSrc;     // ESI = a
        h->state.r.r[7] = kRepDst;     // EDI = b
        h->state.r.eflags = 0u;        // DF=0
        cpu.r[1] = 0xDEADu;
        cpu.r[6] = 0xDEADu;
        cpu.r[7] = 0xDEADu;
        const bool done = L::lift_proto_rep_bulk(h, 0u, ::kLiftRepStos, 1u);
        LIFT_CHECK(done);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);            // ECX == 0
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kRepDst + 8u);  // EDI == b + n（n = count*size = 8）
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kRepSrc);       // ★ stos 不写 ESI
        g_current_case = "M45-2/rep-movs-canonical";
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[1] = 8u;
        h->state.r.r[6] = kRepSrc;
        h->state.r.r[7] = kRepDst;
        cpu.r[1] = 0xDEADu;
        cpu.r[6] = 0xDEADu;
        cpu.r[7] = 0xDEADu;
        const bool done2 = L::lift_proto_rep_bulk(h, 0u, ::kLiftRepMovs, 1u);
        LIFT_CHECK(done2);
        LIFT_CHECK_EQ_U32(h->state.r.r[1], 0u);
        LIFT_CHECK_EQ_U32(h->state.r.r[6], kRepSrc + 8u);
        LIFT_CHECK_EQ_U32(h->state.r.r[7], kRepDst + 8u);
    }

    // ---- M45-3：host hook（recovery 写 EAX=0，prior = 入口同步后的 canonical EAX）----
    g_current_case = "M45-3/host-hook-canonical";
    {
        L::aot::resetHostHookState(false);
        armCanonical(h, cpu, kStackTop - 4u, 0u);
        h->state.r.r[0] = 0x11223344u;  // canonical X
        cpu.r[0] = 0x55667788u;         // cpu Y（漏了入口同步 ⇒ prior 会是 Y）
        L::lift_proto_host_hook(h, static_cast<std::uint32_t>(L::aot::kHostHookRecovery));
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0u);
        LIFT_CHECK_EQ_U32(L::aot::hostHookState().recovery_prior_eax, 0x11223344u);
        LIFT_CHECK_EQ_U32(cpu.r[0], 0u);
    }

    // ---- M45-4：instr hook（只读 0 B）—— 铺 engine / frame / body / pc，装 dispatch sink ----
    g_current_case = "M45-4/instr-hook-zero-sync";
    {
        constexpr std::uint32_t kBase = 0x00480000u;  // 与 tests/instr_hook.cpp 同一块
        constexpr std::uint32_t kBaseSize = 0x00100000u;
        LIFT_CHECK(m.mem.commitZeroed(kBase, kBaseSize, L::RegionKind::Heap, "proto-dabi-engine"));
        const std::uint32_t engine = kBase;
        const std::uint32_t frame = kBase + L::kEngineFrameBase;
        const std::uint32_t body = 0x004C0000u;
        const std::uint32_t pc = body + L::kScriptHeaderLen;
        put32(m.mem, L::kEngineSingletonGlobal, engine);
        put32(m.mem, engine + L::kEngineCurOffset, 0u);
        put32(m.mem, frame + L::kFrameBodyBaseOffset, body);
        put32(m.mem, frame + L::kFramePcOffset, pc);
        static std::uint32_t dispatch_calls = 0;
        dispatch_calls = 0;
        L::InstrHookSink sink;
        sink.user = &dispatch_calls;
        sink.wants_dispatch = true;
        sink.on_dispatch = [](void* user) { ++*static_cast<std::uint32_t*>(user); };
        L::instrHookAddSink(sink);
        armCanonical(h, cpu, kStackTop - 4u, 0u);
        const L::proto::GuestRegs before = h->state.r;
        L::lift_proto_instr_hook(h);
        LIFT_CHECK(dispatch_calls >= 1u);  // 只装 sink 不铺 frame = 空转 ⇒ 这里会红
        LIFT_CHECK(std::memcmp(&h->state.r, &before, sizeof(before)) == 0);
        L::instrHookRemoveSink(&dispatch_calls);
        L::instrHookClear();
    }

    // ---- M45-5：边界同步的**宽度** = 40 B 活镜像（⛔ 不是 268 B 全镜像）----------------
    //   canonical 只维护 `GuestRegs`（8 GPR + eflags + eip = 40 B）：生成的 IR 对 `%st` 的访问
    //   **只有字节偏移 0..36**（`p2b0-v17/ll-on/lift_aot.part00.ll` 里 41,160 条
    //   `getelementptr i8, ptr %st, i64 N`，min 0 / max 36；D 体 `%st = %host+0`、
    //   thunk `%st = %cpu+0`，窗口相同）；段 / x87 / XMM / mxcsr 的
    //   **权威面在 `cpu`**。⇒ 把 `protoSyncIn/Out` 加宽到 268 B 会把 canonical 里**从未维护**
    //   的这些字节写进 `cpu`（clobber）。本组就是那条不变量：加宽即红。
    g_current_case = "M45-5/sync-width-40-not-268";
    {
        armCanonical(h, cpu, kStackTop - 4u, 0u);
        put32(m.mem, kStackTop - 4u, kResumeEa);
        // cpu = 非活窗口（40..267）的权威值
        cpu.seg[0] = 0x2Bu;              // ES（`X86` 偏移 40 = 非活窗口的第一个字）
        cpu.fpu.regs[0] = 1.5;           // 物理槽 0（ST(0)，top = 0）
        cpu.xmm[3][0] = 0x11223344u;     // XMM3 最低 dword
        cpu.mxcsr = 0x1F81u;
        // canonical 的非活窗口 = 垃圾（本原型从不维护它们）
        h->state.s.seg[0] = 0xDEADu;
        h->state.f.st[0] = 0.0;
        h->state.x.q[3][0] = 0xFFFFFFFFFFFFFFFFull;
        h->state.mxcsr = 0u;
        // ★ 整块快照（比逐字段更强）：**任何** > 40 B 的加宽都会红 —— 41/42 B 只碰到 `seg[0]`
        //   的那一点点也逃不掉。`X86` 40..267 = 228 B；`GuestState` 40..271 = 232 B。
        std::uint8_t cpu_tail[228] = {};
        std::uint8_t canon_tail[232] = {};
        std::memcpy(cpu_tail, reinterpret_cast<const std::uint8_t*>(&cpu) + 40, sizeof(cpu_tail));
        std::memcpy(canon_tail, reinterpret_cast<const std::uint8_t*>(&h->state) + 40, sizeof(canon_tail));
        const std::uint32_t ret = L::lift_proto_clock_ms_direct(h, 0u, kIatEa, clock->stub_ea);
        LIFT_CHECK_EQ_U32(ret, kResumeEa);
        // 入方向：cpu 的非活窗口一个字节都不许变 …
        LIFT_CHECK(std::memcmp(reinterpret_cast<const std::uint8_t*>(&cpu) + 40, cpu_tail,
                               sizeof(cpu_tail)) == 0);
        LIFT_CHECK(cpu.seg[0] == 0x2Bu);     // 可读的 canary（失败时一眼看出是谁被覆盖）
        LIFT_CHECK(cpu.fpu.regs[0] == 1.5);
        // … 出方向：canonical 的非活窗口同理。
        LIFT_CHECK(std::memcmp(reinterpret_cast<const std::uint8_t*>(&h->state) + 40, canon_tail,
                               sizeof(canon_tail)) == 0);
        LIFT_CHECK(h->state.f.st[0] == 0.0);
        // ★ 出方向单独测（否则入口方向的加宽会把它掩盖掉）：`fault_commit` **只**做
        //   cpu → canonical，没有入口同步 ⇒ 这一段能把"只加宽出方向"单独判红。
        cpu.seg[0] = 0x2Bu;
        cpu.fpu.regs[0] = 1.5;
        cpu.xmm[3][0] = 0x11223344u;
        cpu.mxcsr = 0x1F81u;
        h->state.s.seg[0] = 0xBEEFu;
        h->state.f.st[0] = 0.0;
        h->state.x.q[3][0] = 0ull;
        h->state.mxcsr = 0u;
        std::memcpy(canon_tail, reinterpret_cast<const std::uint8_t*>(&h->state) + 40, sizeof(canon_tail));
        L::lift_proto_fault_commit(h);
        LIFT_CHECK(std::memcmp(reinterpret_cast<const std::uint8_t*>(&h->state) + 40, canon_tail,
                               sizeof(canon_tail)) == 0);
        LIFT_CHECK(h->state.s.seg[0] == 0xBEEFu);
    }

    // ---- G2：D→U 直接调用 helper（`lift_call_guest`）的单测 ------------------------------
    //   判据：入向只拷 36 B（8 GPR + EFLAGS；⛔ 不碰 cpu.eip）、出向拷 40 B（含 callee 最终 eip）、
    //   返回 9 槽；`next == ret_ea` ⇒ status 0；`next == kSehDispatchEa`（正数哨兵）或负 next
    //   ⇒ HANDOFF + 原 next；其它正数且 != ret ⇒ BAIL|next（C1b-2+3 M4；⛔ 不检查 running）。
    {
        constexpr std::uint32_t kDuTarget = 0x00401000u;
        constexpr std::uint32_t kDuRet = kResumeEa;
        auto runDu = [&](std::uint32_t ret_value, const char* case_name) {
            g_current_case = case_name;
            std::memset(&h->state, 0, sizeof(h->state));
            for (int i = 0; i < 8; ++i) {
                h->state.r.r[i] = 0xA0000000u + static_cast<std::uint32_t>(i);
                DuCallProbe::expect_r[i] = h->state.r.r[i];
                DuCallProbe::wrote_r[i] = 0xC0000000u + static_cast<std::uint32_t>(i);
                cpu.r[i] = 0xB0000000u + static_cast<std::uint32_t>(i);
            }
            h->state.r.eflags = 0x246u;
            h->state.r.eip = 0xDEAD0001u;  // 陈旧：⛔ 不许被拷进 cpu.eip
            cpu.eflags = 0x99u;
            cpu.eip = 0x00E1E1E0u;         // 调用前 eip（⛔ 不入向覆盖）
            cpu.running = true;
            DuCallProbe::expect_eflags = 0x246u;
            DuCallProbe::expect_eip = 0x00E1E1E0u;
            DuCallProbe::wrote_eflags = 0x287u;
            DuCallProbe::wrote_eip = 0x00BEEF00u;
            DuCallProbe::ret_value = ret_value;
            DuCallProbe::got_target = 0;
            DuCallProbe::calls = 0;
            const L::proto::GuestOut out =
                L::proto::lift_call_guest(h, m.mem.host(0), &DuCallProbe::run, kDuTarget, kDuRet);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(DuCallProbe::calls), 1u);
            LIFT_CHECK_EQ_U32(DuCallProbe::got_target, kDuTarget);
            LIFT_CHECK(DuCallProbe::saw_regs);     // 36 B 入向：8 GPR 全部来自 canonical
            LIFT_CHECK(DuCallProbe::saw_eflags);   // 36 B 入向：EFLAGS 来自 canonical
            LIFT_CHECK(DuCallProbe::saw_eip);      // ⛔ 入向不覆盖 eip
            for (int s = 0; s < 8; ++s) {
                LIFT_CHECK_EQ_U32(out.r[s], DuCallProbe::wrote_r[s]);
                LIFT_CHECK_EQ_U32(h->state.r.r[s], DuCallProbe::wrote_r[s]);
                LIFT_CHECK_EQ_U32(cpu.r[s], DuCallProbe::wrote_r[s]);
            }
            LIFT_CHECK_EQ_U32(out.r[8], DuCallProbe::wrote_eflags);  // 返回 9 槽
            LIFT_CHECK_EQ_U32(h->state.r.eflags, DuCallProbe::wrote_eflags);
            LIFT_CHECK_EQ_U32(h->state.r.eip, DuCallProbe::wrote_eip);  // 40 B 出向含 eip
            // 出向 40 B：canonical == cpu 的活镜像（含 eip）。
            LIFT_CHECK(std::memcmp(&h->state.r, &cpu, sizeof(L::proto::GuestRegs)) == 0);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out.st0), 0u);
            return out;
        };
        {
            const L::proto::GuestOut out = runDu(kDuRet, "du-call/normal");
            LIFT_CHECK_EQ_U32(out.status, 0u);
            LIFT_CHECK_EQ_U32(out.next, kDuRet);
        }
        {
            // C1b-2+3：正数 next 且 != ret ⇒ BAIL|next（target 在 status 低位），不再是 HANDOFF。
            const L::proto::GuestOut out = runDu(0x00401234u, "du-call/non-ret-bail");
            LIFT_CHECK_EQ_U32(out.status, 0x80000000u | 0x00401234u);
            LIFT_CHECK_EQ_U32(out.next, 0x00401234u);
        }
        {
            const L::proto::GuestOut out = runDu(::kLiftHalt, "du-call/halt-handoff");
            LIFT_CHECK_EQ_U32(out.status, ::kProtoHandoff);
            LIFT_CHECK_EQ_U32(out.next, ::kLiftHalt);
        }
        {
            const L::proto::GuestOut out = runDu(L::kSehDispatchEa, "du-call/seh-handoff");
            LIFT_CHECK_EQ_U32(out.status, ::kProtoHandoff);
            LIFT_CHECK_EQ_U32(out.next, L::kSehDispatchEa);
        }
    }

    // ---- fault 冷块：`lift_proto_fault_commit` 精确提交 + 真计数器 ----
    g_current_case = "fault/fault-state-store";
    {
        const L::proto::ProtoDabiStats s0 = L::proto::protoDabiStats();
        std::memset(&h->state, 0, sizeof(h->state));
        for (int i = 0; i < 8; ++i) cpu.r[i] = 0x1000u + static_cast<std::uint32_t>(i);
        cpu.eflags = 0x202u;
        cpu.eip = 0x00F00D00u;
        L::lift_proto_fault_commit(h);
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x1000u);
        LIFT_CHECK_EQ_U32(h->state.r.r[4], 0x1004u);
        LIFT_CHECK_EQ_U32(h->state.r.eflags, 0x202u);
        LIFT_CHECK_EQ_U32(h->state.r.eip, 0x00F00D00u);
        const L::proto::ProtoDabiStats s1 = L::proto::protoDabiStats();
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(s1.fault_state_store - s0.fault_state_store), 1);
    }

    // ---- canonical 兜底（review m8）：cpu=nullptr + state 指向 canonical ⇒ 打印可达 ----
    g_current_case = "fault/canonical-fallback";
    {
        L::proto::GuestState st{};
        for (int i = 0; i < 8; ++i) st.r.r[i] = 0xA0u + static_cast<std::uint32_t>(i);
        st.r.eflags = 0x246u;
        st.r.eip = 0x00C0FFEEu;
        L::GuestFaultSite site;
        site.cpu = nullptr;
        site.state = &st;
        std::FILE* f = std::tmpfile();
        LIFT_CHECK(f != nullptr);
        if (f != nullptr) {
            L::printGuestFaultSite(site, f);
            std::rewind(f);
            char buf[4096] = {};
            const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            const std::string out(buf, n);
            LIFT_CHECK(out.find("canonical") != std::string::npos);
            LIFT_CHECK(out.find("00C0FFEE") != std::string::npos);
            LIFT_CHECK(out.find("000000A4") != std::string::npos);  // esp 来自 canonical
        }
        L::clearGuestFaultSite();
    }

    L::proto::setHostCtxRole(L::proto::HostCtxRole::Main);
    return lift_test::finish("lift-proto-dabi");
}
