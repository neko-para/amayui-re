// emulator-lift · **测试专用直调夹具**（pure 档；只给 tests/*.cpp 用，不进 runtime）
//
// ★ 这是什么：自己装配 `GuestMemory` / `GuestHeap` / `HandleTable` / `Clock` / `Vfs` /
//   `ProcessState` / `X86` / `GuestLayout` / `ShimRegistry`（与 `Machine::wire()` 同一组指针），
//   然后**直接把参数写到 guest 栈上**调 shim —— 不生成、不执行任何自造 guest 字节。
//   ⛔ 这里**不实例化** `Machine`、⛔ 不建 `BlockCache`、⛔ 没有 `run` / `runCode` / `placeCode`。
//   ⇒ 产品路径（AOT 臂 / 运行期库）完全不受影响：本头只被 CTest 的 .cpp include。
//
// ★ 为什么需要它：解释器退役后，旧的 `Machine` 夹具（`Machine` + 自造机器码 + 块缓存）不能再作为
//   “只调一次 shim / 只读写 guest 内存”的用例的执行面。这些用例要的东西其实只有四样：
//   ① 一块能 commit / 读写的 guest 内存；② 一个装了服务指针的 `X86`；③ 一个 `ShimRegistry`；
//   ④ 一次“按 x86 栈约定把参数交给 shim”的调用。`BareFixture` 就是这四样。
//
// ★ 与旧夹具的 `call`（`push 参数（逆序）→ call 桩 → ret 到哨兵`）的等价点：
//   · 调用前 `esp = stack_top - 8 - 4n`（n = 参数个数）；
//   · `[esp] = 0xFFFFFFFF`（返回地址哨兵），`[esp+4..]` = 参数（**源码顺序**）——
//     与旧路径 `call` 压返回地址之后的栈逐字节同形（`[esp]=ret, [esp+4]=arg0, [esp+8]=arg1, …`）；
//   · `ShimRegistry::invokePrepared` 自己按 `def.conv` 弹参（stdcall 弹 `4 + argc*4`，其余弹 `4`，
//     见 `src/core/shims.cpp`）⇒ 返回后 `esp` 回到 `stack_top - 4`，与旧夹具的收口一致；
//   · 返回值 = `cpu.eax()`。`shim.last_error` 仍由 shim 写在同一个 `X86::shim` 上。
//
// ★ `use()` 保留旧夹具 `use` 的发号语义（`findMutable` + 从桩页游标发一个 `stub_ea`），
//   但**不** `cache().installShim`（本夹具没有块缓存）。只有“shim 自己读 `def->stub_ea`”的用例
//   才需要先 `use()`；普通直调直接用 `invoke(module, name, {...})`（按模块+名字解析）。
//   `call(stub_ea, {…})` = 旧夹具“先 `use()` 拿号、再按号调”的形状（`use()` 记下 module+name）。
//
// ★ 批次 2b 扩展（messagebox / cursor_warp 需要）：本夹具**实现 `HostServices`**
//   （`cpu.host = this`），并装 `HeadlessPresenter` / `WindowManager`（`cpu.windows`）/
//   `SurfaceArena`（**未 init**）/ `Seh` / `Decoder` / `InputScript`；`closeConfirmPolicy()` 可在
//   夹具侧 `setCloseConfirmPolicy()`。`hasNestedGuestExecutor()` 恒 **false**，`ownsCpu()` 只认本夹具
//   的 `cpu`。⇒ 那些“shim 从 `hostOf(cpu)` / `cpu.windows` 取宿主对象”的用例可以直调；
//   **仍未装配** `GuestHeap::init` / 主 TEB / TLS / ComRegistry / FontEngine / AudioEngine。
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/clock.h"
#include "core/handles.h"
#include "core/heap.h"
#include "core/image.h"
#include "core/memory.h"
#include "core/process_state.h"
#include "core/seh.h"
#include "core/shims.h"
#include "core/vfs.h"
#include "core/x86.h"
#include "host/present.h"
#include "win32-obj/host_window.h"
#include "win32-obj/input_script.h"

namespace lift_fixture {

constexpr std::uint32_t kStubBase = 0x7FFE2000u;
constexpr std::uint32_t kDataBase = 0x00410000u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;

// ★ 批次 2b 扩展：messagebox / cursor_warp 需要 `presenter()` / `cpu.windows` / `closeConfirmPolicy()`，
//   而这些在 shim 里都**只从 `hostOf(cpu)` 取**（`runtime/host_services.h`）。⇒ 本夹具直接实现
//   那份接口（与 `Machine : HostServices` 同一角色），装配与 `Machine::wire()` 的裸最小集一致：
//   host 指针只接本夹具、`ownsCpu` 认本夹具的 `cpu`。**不做** `hasNestedGuestExecutor`（恒 false：
//   本夹具没有 run loop，嵌套 guest 回调本来就跑不了）。
//   ⛔ 仍未装配：`GuestHeap::init` / 桩页 commit / 主 TEB / TLS / ComRegistry / SurfaceArena::init /
//   FontEngine / AudioEngine —— 本批 8 个文件不需要（用到时必须显式补，见 `p0b-plan.md` §2）。
struct BareFixture : public lift::HostServices {
    lift::GuestMemory mem;
    lift::GuestHeap heap;
    lift::HandleTable handles;
    lift::Clock clock;
    lift::Vfs vfs;
    lift::ProcessState proc;
    lift::X86 cpu;
    lift::GuestLayout layout;
    lift::ShimRegistry shims;
    // 宿主服务对象（`HostServices` 的实现面；名字带 `_` 是为了让访问器叫 `presenter()` / `seh()` …）
    lift::HeadlessPresenter presenter_;
    lift::WindowManager windows_;
    lift::SurfaceArena surfaces_;
    lift::Seh seh_;
    lift::Decoder decoder_;
    lift::InputScript input_script_;
    lift::CloseConfirmPolicy close_confirm_ = lift::CloseConfirmPolicy::Ask;

    std::string err;
    bool ok = true;
    std::uint32_t stub_cursor = kStubBase;
    std::uint32_t data_cursor = kDataBase;
    // `use()` 发过号的桩 → (module, name)：给旧的 `call(stub_ea, …)` 形状做直调等价物。
    std::unordered_map<std::uint32_t, std::pair<std::string, std::string>> stub_defs_;

    BareFixture() { ok = init(); }

    // ---- HostServices（`runtime/host_services.h`）：shim 只从这里取宿主对象 ----
    lift::SurfaceArena& surfaces() override { return surfaces_; }
    const lift::SurfaceArena& surfaces() const override { return surfaces_; }
    lift::HeadlessPresenter& presenter() override { return presenter_; }
    const lift::HeadlessPresenter& presenter() const override { return presenter_; }
    lift::Seh& seh() override { return seh_; }
    const lift::Seh& seh() const override { return seh_; }
    lift::Decoder& decoder() override { return decoder_; }
    lift::GpuRaster* gpuRaster() override {
        lift::PresentSink* s = presenter_.sink();
        return s != nullptr ? s->gpuRaster() : nullptr;
    }
    const lift::GpuRaster* gpuRaster() const override {
        const lift::PresentSink* s = presenter_.sink();
        return s != nullptr ? const_cast<lift::PresentSink*>(s)->gpuRaster() : nullptr;
    }
    lift::CloseConfirmPolicy closeConfirmPolicy() const override { return close_confirm_; }
    // 夹具侧的 `--close-confirm` 注入（生产里只有 `Machine::setCloseConfirmPolicy`）。
    void setCloseConfirmPolicy(lift::CloseConfirmPolicy p) { close_confirm_ = p; }
    bool hasNestedGuestExecutor() const override { return false; }
    bool ownsCpu(const lift::X86& c) const override { return &cpu == &c; }

    // 与 `Machine::initBare()` + `prepareStack()` 的**同一组可见状态**（不载 PE、不建块缓存）：
    //   · 提交主栈（含 guard 标注）并铺栈顶哨兵；
    //   · 把 `X86` 的服务指针接到本夹具的成员上（`Machine::wire()` 的裸最小集）；
    //   · `X86::proc` 接上（旧夹具同样有，字段保持缺省 —— `Machine::initBare` 不走 `prepare`）。
    // ⛔ 不初始化 `GuestHeap`（旧夹具也不初始化；需要堆的用例显式 `heap.init(...)`）。
    bool init() {
        if (!mem.reserve()) {
            ok = false;
            err = mem.lastError();
            return false;
        }
        mem.setSafeMode(lift::GuestMemory::safeModeFromEnv());

        const std::uint32_t stack_lo = layout.stack_top - layout.stack_size;
        if (!mem.commitZeroed(stack_lo, layout.stack_size, lift::RegionKind::Stack, "fixture-stack")) {
            ok = false;
            err = mem.lastError();
            return false;
        }
        mem.annotate(stack_lo - layout.stack_guard, layout.stack_guard, lift::RegionKind::StackGuard,
                     "stack-guard");
        cpu.esp() = layout.stack_top - 4u;
        mem.wr32(cpu.esp(), kSentinel);

        cpu.mem = &mem;
        cpu.heap = &heap;
        cpu.handles = &handles;
        cpu.clock = &clock;
        cpu.shims = &shims;
        cpu.vfs = &vfs;
        cpu.proc = &proc;
        // 批次 2b：宿主服务 + 窗口管理器（`SetCursorPos` / `GetCursorPos` / `MessageBoxA` 的
        // `hostOf(cpu)` / `requireWindows(cpu, …)` 都读这两格）。`audio` 保持 nullptr（没有 feeder）。
        cpu.windows = &windows_;
        cpu.host = this;
        return true;
    }

    // 给一条**已注册**的 shim 分配唯一桩地址（返回 0 = 没注册）。
    // ★ 与旧夹具 `use` 的差别只有一处：不 `cache().installShim(ea, id)`（没有块缓存）。
    std::uint32_t use(const char* module, const char* name) {
        lift::ShimDef* def = shims.findMutable(module, name);
        if (!def) {
            ok = false;
            err = std::string("shim 没注册：") + module + "!" + name;
            return 0;
        }
        const std::uint32_t ea = stub_cursor;
        stub_cursor += 4u;
        def->stub_ea = ea;
        stub_defs_[ea] = {module, name};
        return ea;
    }
    // kernel32 的简写（大多数夹具只碰 kernel32）
    std::uint32_t use(const char* name) { return use("kernel32", name); }

    std::uint32_t data(const void* p, std::size_t n) {
        const std::uint32_t ea = data_cursor;
        data_cursor += ((static_cast<std::uint32_t>(n) + 15u) & ~15u);
        if (data_cursor > 0x004F0000u) {
            ok = false;
            err = "夹具数据区用尽";
            return 0;
        }
        if (!mem.commit(ea, n, lift::RegionKind::Image, "fixture-data")) {
            ok = false;
            err = mem.lastError();
            return 0;
        }
        mem.writeBytes(ea, p, n);
        return ea;
    }
    std::uint32_t cstr(const char* s) { return data(s, std::strlen(s) + 1u); }
    std::uint32_t u32(std::uint32_t v) { return data(&v, 4u); }
    std::uint32_t zero(std::size_t n) {
        const std::vector<std::uint8_t> z(n, 0);
        return data(z.data(), z.size());
    }
    std::uint32_t wide(const char16_t* s, std::size_t n_chars) { return data(s, n_chars * 2u); }

    // 一次直调（旧夹具 `call` 的逐句等价物，不生成机器码）：
    //   按模块 + 名字取 def → 铺栈（[esp]=哨兵，[esp+4..]=参数，源码顺序）→ shims.invoke → eax。
    std::uint32_t invoke(const char* module, const char* name, std::initializer_list<std::uint32_t> args) {
        lift::ShimDef* def = shims.findMutable(module, name);
        if (!def) {
            ok = false;
            err = std::string("shim 没注册：") + module + "!" + name;
            return 0;
        }
        const std::uint32_t n = static_cast<std::uint32_t>(args.size());
        // ★ stdcall 的 `argc` 就是弹参字节数：个数不符会让 invokePrepared 多弹 / 少弹 ×4，
        //   静默改写 esp（后续调用的参数位置全错）⇒ 在调用前响亮失败。
        if (def->conv == lift::Conv::Stdcall && def->argc != static_cast<int>(n)) {
            ok = false;
            err = std::string("stdcall 参数个数不符：") + module + "!" + name + "（argc=" +
                  std::to_string(def->argc) + "，给了 " + std::to_string(n) + "）";
            return 0;
        }
        cpu.esp() = layout.stack_top - 8u - 4u * n;
        mem.wr32(cpu.esp(), kSentinel);
        std::uint32_t at = cpu.esp() + 4u;
        for (const std::uint32_t a : args) {
            mem.wr32(at, a);
            at += 4u;
        }
        shims.invoke(cpu, *def);
        return cpu.eax();
    }

    // 旧夹具 `call(stub_ea, {…})` 的形状：`use()` 时记下 (module,name)，这里按桩 EA 直调。
    // ★ 只给"已经用 `use()` 拿过号、再按 EA 调用"的迁移文件用（file_io 之外的本批文件）；
    //   新写用例请直接用 `invoke(module, name, …)`。
    std::uint32_t call(std::uint32_t stub_ea, std::initializer_list<std::uint32_t> args) {
        const auto it = stub_defs_.find(stub_ea);
        if (it == stub_defs_.end()) {
            ok = false;
            err = "未知桩地址：" + std::to_string(stub_ea);
            return 0;
        }
        return invoke(it->second.first.c_str(), it->second.second.c_str(), args);
    }

    // ---- 指令式输入时间线（`runtime/input_script.h`）----
    // `Machine::loadInputScriptText` 的夹具等价物：只解析，不执行 guest。
    bool loadInputScriptText(const std::string& text, const std::string& origin, std::string* err_out) {
        if (!input_script_.loadText(text, origin, err_out)) return false;
        return true;
    }
    // `Machine::tickInputScript` 里**宿主动作交付**的那一段（`close_window` ⇒ `sink->requestClose()`）。
    // ★ 这是夹具侧的等价物（本夹具没有 run loop，块边界不会自己来）；`quit` / 观测窗 / profiler
    //   窗口都不在这里 —— 本批只用到 `close_window`。⛔ 不要靠它推进 guest 执行。
    void tickInputScript() {
        input_script_.tick(windows_, presenter_.frameCount(), clock.nowMs(), cpu.insns, 0);
        if (input_script_.takeCloseWindowPending()) {
            if (lift::PresentSink* sink = presenter_.sink()) sink->requestClose();
        }
    }
    lift::InputScript& inputScript() { return input_script_; }
};

// 迁移后的用例统一用短名 `Bare`（`BareFixture` 是它本身的名字）。
using Bare = BareFixture;

}  // namespace lift_fixture
