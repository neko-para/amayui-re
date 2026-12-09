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
//   `SurfaceArena`（默认**不 init**；要 `surfaces()` 的用例显式调 `initSurfaces()`）/ `Seh` / `Decoder` /
//   `InputScript`；`closeConfirmPolicy()` 可在
//   夹具侧 `setCloseConfirmPolicy()`。`hasNestedGuestExecutor()` 恒 **false**，`ownsCpu()` 只认本夹具
//   的 `cpu`。⇒ 那些“shim 从 `hostOf(cpu)` / `cpu.windows` 取宿主对象”的用例可以直调；
//   **默认仍未装配**：主 TEB / TLS / ComRegistry / AudioEngine（`GuestHeap` 有 opt-in 的 `initHeap()`，
//   见下面的 2B-1 增量）—— 用到时必须显式补。
//   ★ 2B-1 增量（gdi / gdi-width / gdi-font / gdi-font-fallback / gdi-font-charset-face）：
//     `fonts_`（`cpu.fonts` 恒接）+ `initSurfaces()` / `initHeap(...)` / `placeData(...)`（opt-in）
//     + `guest_calls_`（`initGuestCalls()` opt-in；只给"宿主侧驱动回调续延"的枚举用例）。
//   ★ 2B-B 增量（audio / aot-audio-flags / winmm-second-context / winmm-cs-block）：
//     `audio_`（`initAudio()` opt-in：四参 `attach` + `cpu.audio`；**默认仍是 nullptr**，
//     否则 dsound / winmm 那批已迁用例会突然走进"真音频"分支）+ `initMainTeb()`
//     （`setupProcessStructures` + `cpu.fs_base`，照 `Machine::prepare()`）+
//     `critical_sections_`（`initCriticalSections()` opt-in：`cpu.cs_table`）。
//     ⛔ 仍没有 `BlockCache` / run / pumpSeh / 真 feeder 线程。
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/clock.h"
#include "core/critical_sections.h"
#include "core/guest_call.h"
#include "core/handles.h"
#include "core/heap.h"
#include "core/image.h"
#include "core/memory.h"
#include "core/process_state.h"
#include "core/seh.h"
#include "core/shims.h"
#include "core/vfs.h"
#include "core/x86.h"
#include "host/audio.h"
#include "host/font.h"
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
//   默认**不装配**：`SurfaceArena` 用 opt-in `initSurfaces()`、`GuestHeap` 用 opt-in `initHeap()`、
//   `GuestCallStack` 用 opt-in `initGuestCalls()`、`AudioEngine` 用 opt-in `initAudio()`、
//   主 TEB 用 opt-in `initMainTeb()`、`CriticalSectionTable` 用 opt-in `initCriticalSections()`；
//   `FontEngine` 已**恒接**（`cpu.fonts = &fonts_`）。
//   仍未装配：桩页 commit / ComRegistry / 真 feeder 线程（用到时必须显式补，见 `p0b-plan.md` §2）。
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
    // ★ 2B-1 公共增量：`FontEngine` 与 `GuestCallStack`（与 `Machine::wire()` 同一组指针）。
    //   `fonts_` **恒在**（`cpu.fonts` 在 init() 里接上 —— gdi32 的字体 shim 从 `requireFonts(cpu)` 取）；
    //   `guest_calls_` 是 **opt-in**（`initGuestCalls()`）：只有需要"宿主侧驱动回调续延"的用例才接，
    //   默认 `cpu.calls == nullptr`（已迁的 21 个用例看到的可见状态一个字不变）。
    //   ⛔ 这里**没有** `BlockCache` / run loop / feeder：`guest_calls_` 也不执行 guest 指令。
    lift::FontEngine fonts_;
    lift::GuestCallStack guest_calls_;
    // ★ 2B-B 增量（opt-in）：音频引擎 + guest 临界区表。
    //   · `audio_` 声明在 `presenter_` **之后** ⇒ 析构先于 presenter（与 `machine.h:507` 同一条纪律：
    //     AudioEngine 必须在 presenter / SDL 收尾之前关流）。**默认不 attach**（`cpu.audio` 仍 nullptr，
    //     否则 dsound / winmm 那批已迁用例会突然走进"真音频"分支）；`initAudio()` 才四参 attach。
    //   · `critical_sections_` 也 opt-in（`initCriticalSections()`）：没有 `cpu.cs_table` 时
    //     `guestTryEnterCriticalSectionAs` 会走"guest 字段当锁"的退化路径。
    lift::AudioEngine audio_;
    lift::CriticalSectionTable critical_sections_;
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
        // `hostOf(cpu)` / `requireWindows(cpu, …)` 都读这两格）。`audio` 默认 nullptr（没有 feeder；
        // 要真音频的用例显式 `initAudio()`）。
        cpu.windows = &windows_;
        cpu.host = this;
        // 2B-1：字体层（gdi32 的字体 shim 只从 `requireFonts(cpu)` 取；`setSyntheticForTest` 由用例决定）。
        cpu.fonts = &fonts_;
        return true;
    }

    // ---- 2B-1 公共增量（全部 **opt-in**；默认 `init()` 不调用它们）-------------------------
    // `SurfaceArena::init`：与 `Machine::init()`（`interp/machine.cpp:380`）**同一前提、同一错误路径**
    // —— 基址 / 大小只从 `GuestLayout` 读，失败原因写 `err`。需要 `surfaces().create()/find()` 的
    // 用例（gdi / gdi-font）先调它；不需要的用例调了也只是多提交一段 arena。
    bool initSurfaces() {
        if (!surfaces_.init(&mem, layout.arena_base, layout.arena_size)) {
            ok = false;
            err = std::string("surface arena 初始化失败：") + surfaces_.lastError();
            return false;
        }
        return true;
    }
    // `GuestHeap::init`：`bytes == 0` ⇒ `GuestLayout::heap_size`；用例要旧夹具的 1 MiB 就显式给
    // （与 `tests/host_services_owns_cpu.cpp` / 旧 gdi 夹具同参）。
    bool initHeap(std::uint32_t bytes = 0) {
        const std::uint32_t n = bytes == 0 ? layout.heap_size : bytes;
        if (!heap.init(&mem, layout.heap_base, n)) {
            ok = false;
            err = heap.lastError();
            return false;
        }
        return true;
    }
    // `Machine::placeData` 的等价物：在**显式 EA** 上提交并写字节。
    // （只换执行面：本夹具没有 eip / run loop，所以 `placeCode` 的"顺手设 eip"没有对应面。）
    bool placeData(std::uint32_t ea, const void* p, std::size_t n) {
        if (!mem.commit(ea, n, lift::RegionKind::Image, "fixture-data")) {
            ok = false;
            err = mem.lastError();
            return false;
        }
        mem.writeBytes(ea, p, n);
        return true;
    }
    lift::FontEngine& fonts() { return fonts_; }
    const lift::FontEngine& fonts() const { return fonts_; }

    // ---- 2B-B 公共增量（全部 **opt-in**；默认 `init()` 不调用它们）-------------------------
    // 音频引擎：与 `Machine::wire()`（`machine.cpp:358/367`）**同一个四参 attach**
    // —— feeder 的 TEB / 专用栈只从 `GuestLayout` 读（唯一真源）。接上之后 `cpu.audio` 才非空。
    // ⛔ 不建 feeder 线程、⛔ 不开设备：`begin()` 与 `enableDeviceFreeMixForTest()` 由用例决定。
    void initAudio() {
        audio_.attach(&cpu, &mem, &clock, layout);
        cpu.audio = &audio_;
    }
    lift::AudioEngine& audio() { return audio_; }
    const lift::AudioEngine& audio() const { return audio_; }

    // 主 TEB / PEB / TLS 数组：走 `Machine::prepare()` 的**同一条生产路径**
    // （`setupProcessStructures`，`machine.cpp:542`），只把 `fs_base` 接上（同 `:560`）。
    // ★ 它会重新 `commitZeroed` 主栈（`commitZeroed` 对已提交区域是**静默清零**）⇒ 这里重铺
    //   栈顶哨兵，保持 `init()` 的可见状态。⛔ 不重抄 TEB 偏移（那会变成第二份布局真源）。
    bool initMainTeb() {
        lift::ProcessSetup setup;
        std::string setup_err;
        if (!lift::setupProcessStructures(mem, lift::PeImage{}, layout, vfs, &setup, &setup_err)) {
            ok = false;
            err = setup_err.empty() ? "setupProcessStructures 失败" : setup_err;
            return false;
        }
        cpu.fs_base = setup.teb;
        cpu.esp() = layout.stack_top - 4u;
        mem.wr32(cpu.esp(), kSentinel);
        return true;
    }

    // guest `CRITICAL_SECTION` 的宿主递归锁表：与 `Machine::wire()`（`machine.cpp:368`）同一条。
    // 只有跨线程抢同一 guest CS 的用例才需要；没有它时 `guestTryEnterCriticalSectionAs` 会退化。
    void initCriticalSections() { cpu.cs_table = &critical_sections_; }
    lift::CriticalSectionTable& criticalSections() { return critical_sections_; }
    const lift::CriticalSectionTable& criticalSections() const { return critical_sections_; }

    // 2B-1（`gdi.cpp` 的 `EnumFontFamiliesExA`）：把 `GuestCallStack` 接上（opt-in）。
    // ⛔ 这不是 run loop：下面 `resumeCallback()` 直接进 shim 的宿主续延，**一条 guest 指令都不执行**。
    void initGuestCalls() { cpu.calls = &guest_calls_; }
    // 把"当前 guest 回调帧"当成"回调刚 `ret` 且 EAX = result"来收口（= dispatcher 认出
    // `kContinuationEa` 之后做的那一步）。多回调枚举的续延会自己 `start()` 下一个回调 ⇒
    // 调用方按 `cpu.eip` 是否又回到回调 EA 来循环。
    bool resumeCallback(std::uint32_t result, std::string* err_out = nullptr) {
        cpu.eax() = result;
        cpu.eip = lift::GuestCallStack::kContinuationEa;
        return guest_calls_.resume(cpu, err_out != nullptr ? err_out : &err);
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
