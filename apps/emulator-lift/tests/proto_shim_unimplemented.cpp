// C2-S5 B6 lifted fixture：**生成物**的 7 个 `fn == nullptr` SCOPE trap 槽经 `%ShimOut` 薄壳。
//
// 夹具来源：`tools/make-shim-unimplemented-pe.mjs` 的合成 PE（7 个真实 import：6 个 KERNEL32 +
// 1 个 d3d9，7 个 `call dword ptr [IAT 槽] ; ret` root），`lift-gen --proto-dabi
// 0x401000,...,0x401600` 生成 7 个 `@g_*` 与 7 个 `@shim_p0_*` 壳；本测试逐个调用 generation root。
//
// 判据（红 = B6 迁移的形状 / 运行期诊断错）：
//   · 7 个 root 必须真的经 `%ShimOut` 壳进入对应槽（生成物形状在构建期由 S5 硬红守住；只留任意
//     一个槽未入 `shimShellMigrated` ⇒ 构建该 target 失败）。
//   · 壳的 `def == nullptr || fn == nullptr` 分支必须把 **def 的真实 module/name** 写进
//     `trapUnimplemented` 的 **stderr** 诊断（至少 `kernel32!CreateProcessA`，本夹具覆盖全部 7 槽）；
//     旧行为只打 `(lift)!lift_proto_shim_shell` ⇒ 本条断言红。
//   · 失败分类**不变**：`stop_why == "unimplemented import"`（固定字面量，⛔ 不改；既有
//     `tests/user32_window.cpp` 的 `imm32!ImmAssociateContext` 断言依赖同一字面量）、
//     `stop_kind == Trap`、`running == false`、`unimplemented_calls` +1。
//   · 这 7 个槽均 `addUnimplemented`（`fn == nullptr` / `Conv::Stdcall` / `argc == 0`）：
//     trap 在 `invokeByIdOutcome` 之前；壳只负责诊断与 Stop 出口，不新增成功/静默路径。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_shim_unimplemented_stub.cpp`
//   （`LIFT_SHIM_UNIMPLEMENTED_LIFTED` 未定义），本测试 `LIFT_SKIP(77)`；CMake 侧
//   `SKIP_RETURN_CODE 77`。`proto-shim-shell`（B1 六槽）夹具不因此改动。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/image.h"
#include "core/shims.h"
#include "core/x86.h"
#include "fake_x86.h"
#include "win32-shim/register.h"

namespace L = lift;

extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401400(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401500(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401600(void* host, void* mem, std::uint32_t ret_ea);

namespace {

using RootFn = L::proto::GuestRet (*)(void*, void*, std::uint32_t);

// ---- stderr 捕获（与 `tests/user32_window.cpp` 同一写法；Windows 走 `_dup/_dup2`，POSIX 走 `dup/dup2`）----
#ifdef _WIN32
int dupFd(int fd) { return _dup(fd); }
int dup2Fd(int src, int dst) { return _dup2(src, dst); }
int filenoOf(std::FILE* f) { return _fileno(f); }
void closeFd(int fd) { _close(fd); }
#else
int dupFd(int fd) { return ::dup(fd); }
int dup2Fd(int src, int dst) { return ::dup2(src, dst); }
int filenoOf(std::FILE* f) { return ::fileno(f); }
void closeFd(int fd) { ::close(fd); }
#endif

struct StderrCapture {
    std::FILE* tmp = nullptr;
    int saved = -1;
    bool active = false;

    bool begin() {
        tmp = std::tmpfile();
        if (!tmp) return false;
        std::fflush(stderr);
        saved = dupFd(2);
        if (saved < 0) return false;
        if (dup2Fd(filenoOf(tmp), 2) < 0) return false;
        active = true;
        return true;
    }
    std::string end() {
        if (!active) return std::string();
        std::fflush(stderr);
        dup2Fd(saved, 2);
        closeFd(saved);
        active = false;
        std::fseek(tmp, 0, SEEK_END);
        const long n = std::ftell(tmp);
        std::fseek(tmp, 0, SEEK_SET);
        std::string out(n > 0 ? static_cast<std::size_t>(n) : 0u, '\0');
        if (n > 0) {
            const std::size_t got = std::fread(&out[0], 1, static_cast<std::size_t>(n), tmp);
            out.resize(got);
        }
        std::fclose(tmp);
        tmp = nullptr;
        return out;
    }
};

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-shim-unimplemented-loud";
#ifdef LIFT_SHIM_UNIMPLEMENTED_LIFTED
    lift_fixture::Bare m;
    LIFT_CHECK(m.ok);
    if (!m.ok) return finish("proto-shim-unimplemented-loud");
    L::X86& cpu = m.cpu;
    // 只注册这 7 个槽所在的族（不调 registerAotShims；这里要最小集）。
    L::registerSyncShims(m.shims);     // ExitThread / FreeLibraryAndExitThread / *TimerQueue*
    L::registerProcessShims(m.shims);  // CreateProcessA
    L::registerImportGaps(m.shims);    // d3d9!Direct3DCreate9Ex

    constexpr std::uint32_t kImageBase = 0x00400000u;
    constexpr std::uint32_t kIatK32Rva = 0x20A0u;
    constexpr std::uint32_t kIatD3dRva = 0x20D0u;
    constexpr std::uint32_t kStubPage = lift_fixture::kStubBase;
    constexpr std::uint32_t kStubSlots = 0x400u;
    static const char* const kNames[7] = {
        "CreateProcessA",         "ExitThread",             "FreeLibraryAndExitThread",
        "CreateTimerQueue",       "CreateTimerQueueTimer",  "DeleteTimerQueueTimer",
        "Direct3DCreate9Ex",
    };
    static const char* const kModules[7] = {
        "KERNEL32.dll", "KERNEL32.dll", "KERNEL32.dll", "KERNEL32.dll",
        "KERNEL32.dll", "KERNEL32.dll", "d3d9.dll",
    };
    static const char* const kExpect[7] = {
        "kernel32!CreateProcessA",       "kernel32!ExitThread",
        "kernel32!FreeLibraryAndExitThread", "kernel32!CreateTimerQueue",
        "kernel32!CreateTimerQueueTimer", "kernel32!DeleteTimerQueueTimer",
        "d3d9!Direct3DCreate9Ex",
    };
    static const char* const kCases[7] = {
        "proto-shim-unimplemented-loud/create-process-a",
        "proto-shim-unimplemented-loud/exit-thread",
        "proto-shim-unimplemented-loud/free-library-and-exit-thread",
        "proto-shim-unimplemented-loud/create-timer-queue",
        "proto-shim-unimplemented-loud/create-timer-queue-timer",
        "proto-shim-unimplemented-loud/delete-timer-queue-timer",
        "proto-shim-unimplemented-loud/direct3d-create9-ex",
    };
    // 合成 PeImage（与 PE 导入表同序；`bind()` 按这个顺序给槽发号）。
    m.image_.image_base = kImageBase;
    m.image_.imports.resize(7);
    for (int i = 0; i < 7; ++i) {
        m.image_.imports[i].module = kModules[i];
        m.image_.imports[i].name = kNames[i];
        m.image_.imports[i].iat_rva = i < 6 ? kIatK32Rva + 4u * static_cast<std::uint32_t>(i)
                                           : kIatD3dRva;
    }
    std::uint8_t zeros[0x100] = {};
    LIFT_CHECK(m.placeData(0x00402000u, zeros, sizeof(zeros)));  // IAT 槽页（0x4020A0..0x4020D4）
    LIFT_CHECK(m.placeData(0x0040FF00u, zeros, sizeof(zeros)));  // 栈窗口
    LIFT_CHECK(m.shims.bind(m.mem, m.image_, kStubPage, kStubSlots, &m.err));
    if (!m.err.empty()) std::fprintf(stderr, "bind: %s\n", m.err.c_str());
    for (int i = 0; i < 7; ++i) {
        const lift::ShimDef* d = m.shims.byImportIndex(i);
        LIFT_CHECK(d != nullptr && d->name == kNames[i]);
        LIFT_CHECK(d != nullptr && d->fn == nullptr);
        LIFT_CHECK(d != nullptr && d->conv == lift::Conv::Stdcall && d->argc == 0);
        const std::uint32_t slot = kImageBase +
                                   (i < 6 ? kIatK32Rva + 4u * static_cast<std::uint32_t>(i)
                                          : kIatD3dRva);
        LIFT_CHECK_EQ_U32(m.mem.rd32(slot), d != nullptr ? d->stub_ea : 0u);
    }

    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));
    constexpr std::uint32_t kEsp0 = 0x0040FF80u;
    constexpr std::uint32_t kResume = 0x00401456u;
    RootFn roots[7] = {&g_401000, &g_401100, &g_401200, &g_401300,
                       &g_401400, &g_401500, &g_401600};

    // 7 个槽都走同一个 `%ShimOut` 壳的 `fn == nullptr` 分支：每个 root 真实执行一次，
    // 断言 stderr 点名 **def 的 module!name**，并保留 stop_why / stop_kind 语义。
    for (int i = 0; i < 7; ++i) {
        g_current_case = kCases[i];
        StderrCapture cc;
        LIFT_CHECK(cc.begin());
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[4] = kEsp0;  // root 入口 esp；`call` 会再压 4 B 返回地址
        h->state.r.eip = 0x00401000u + 0x100u * static_cast<std::uint32_t>(i);
        cpu.running = true;
        cpu.stop_why = nullptr;
        cpu.stop_kind = L::HostStopKind::None;
        const std::uint32_t traps_before = cpu.shim.unimplemented_calls;
        const L::proto::GuestRet r = roots[i](h, m.mem.host(0), kResume);
        const std::string log = cc.end();
        LIFT_CHECK_EQ_U32(r.status, 1u);  // ShimOutcomeKind::Stop ⇒ status 1（不是成功返回）
        LIFT_CHECK(!cpu.running);
        LIFT_CHECK(cpu.stop_kind == L::HostStopKind::Trap);
        LIFT_CHECK(std::string(cpu.stop_why ? cpu.stop_why : "") == "unimplemented import");
        LIFT_CHECK_EQ_U32(cpu.shim.unimplemented_calls, traps_before + 1u);
        LIFT_CHECK(log.find(kExpect[i]) != std::string::npos);
        // 旧壳诊断是 `(lift)!lift_proto_shim_shell`；新行为必须已经点到真实导入名。
        LIFT_CHECK(log.find("(lift)!lift_proto_shim_shell") == std::string::npos);
    }

#else
    LIFT_SKIP("synthetic PE C2-S5 B6 shim-unimplemented fixture not generated (clang/node missing)");
#endif
    return finish("proto-shim-unimplemented-loud");
}
