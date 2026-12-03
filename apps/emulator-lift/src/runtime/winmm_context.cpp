// emulator-lift · winmm 第二 guest 上下文的实现（P3 · C-1）
//
// ★ 逐项来源与"为什么"全在头注 + `docs/03-emulator/winmm/design.md` §1.2 / §1.5 / §2.5；
//   本文件只落实现，并在每个"容易静默串线"的字段旁写清不清它会怎样。
#include "runtime/winmm_context.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "runtime/image.h"          // GuestLayout（三页）
#include "runtime/memory.h"         // committed / commitZeroed / Region
#include "runtime/winmm_timers.h"   // WinmmTimerFire

namespace lift {
namespace {

constexpr std::uint32_t kTebExceptionListOff = 0x00u;
constexpr std::uint32_t kTebStackBaseOff = 0x04u;
constexpr std::uint32_t kTebStackLimitOff = 0x08u;
constexpr std::uint32_t kTebSelfOff = 0x18u;
constexpr std::uint32_t kTebUniqueThreadOff = 0x24u;
constexpr std::uint32_t kTebTlsArrayOff = 0x2Cu;

constexpr std::uint32_t kPageSize = 0x1000u;
// TimeProc 的帧：返回地址 4 + 5 个参数 20 = 24 字节（设计 §1.5；`fptc` 的 `retn 14h`）。
constexpr std::uint32_t kTimerFrameBytes = 24u;
// ShimOnlyRunner 的临时帧：4 字节对齐即可（shim 不要求 16），留出参数空间。
constexpr std::uint32_t kShimFrameBytes = 0x40u;

}  // namespace

bool WinmmContext::fail(const char* what, std::string* err) {
    failure_ = what;
    if (err) *err = failure_;
    return false;
}

bool WinmmContext::prepare(X86& source, const GuestLayout& layout, GuestMemory& mem,
                           const void* teb_page, WinmmTimerService* service, std::string* err) {
    // 幂等：首次成功后不再重复提交页面 / 再发一个线程 id。
    // ★ service 允许从 nullptr 变成真的服务（P3 的测试传 nullptr，P4 才接服务）⇒ 这里只更新指针。
    if (prepared_) {
        winmm_cpu_.winmm = service;
        return true;
    }
    if (!failure_.empty()) {
        if (err) *err = failure_;
        return false;
    }

    // ---- 硬前置（每一条都是"缺了会静默错"的：见头注 / p3-design §1.5）----
    if (source.proc == nullptr) return fail("winmm 上下文没有 source.proc（进程级标量会各 bump 一份）", err);
    if (source.host == nullptr) return fail("winmm 上下文没有 source.host（RaiseException 的前置不成立）", err);
    if (source.shims == nullptr) return fail("winmm 上下文没有 source.shims", err);
    if (source.mem == nullptr || source.mem != &mem) {
        return fail("winmm 上下文的 source.mem 与传入的 GuestMemory 不是同一份", err);
    }
    if (source.fs_base == 0) {
        return fail("winmm 上下文的 source.fs_base 为 0（没有主 TEB 的地址；"
                    "initBare 夹具要先自己铺主 TEB）",
                    err);
    }
    // ★ `teb_page != nullptr`（P4 · B-1）⇒ **只读快照**，不再碰主 TEB 的活内存。
    //   `nullptr` 是旧口径（测试 / 旧夹具）：要求活页已提交才可整页拷。
    if (teb_page == nullptr && !mem.committed(source.fs_base, kPageSize)) {
        return fail("winmm 上下文没有可拷贝的主 TEB（source.fs_base 指向的页未提交；"
                    "initBare 夹具要先自己铺主 TEB，或传 teb_page 快照）",
                    err);
    }
    if (layout.winmm_teb == 0 || layout.winmm_tls_array == 0 || layout.winmm_stack_top == 0 ||
        layout.winmm_stack_size == 0) {
        return fail("winmm 布局三页不全（winmm_teb / winmm_tls_array / winmm_stack_*）", err);
    }

    winmm_teb_ = layout.winmm_teb;
    winmm_tls_array_ = layout.winmm_tls_array;
    stack_top_ = layout.winmm_stack_top;
    stack_size_ = layout.winmm_stack_size;
    const std::uint32_t stack_bottom = stack_top_ - stack_size_;

    // ---- 三页提交：先 `committed()` 预检（P3 的响亮冲突判据）----
    // ★ `commitZeroed` 对已提交页是**静默清零**（memory.cpp）⇒ 不预检就是"布局冲突被静默覆盖"。
    //   与 `AudioEngine::setupFeederContext`（audio.cpp:1495-1508 / :1589-1600）同一口径。
    struct RegionPlan {
        std::uint32_t begin;
        std::uint32_t size;
        RegionKind kind;
        const char* name;
        const char* label;
    };
    const RegionPlan plans[] = {
        {stack_bottom, stack_size_, RegionKind::Stack, "winmm-stack", "winmm 栈"},
        {winmm_teb_, kPageSize, RegionKind::Teb, "winmm-teb", "winmm TEB 页"},
        {winmm_tls_array_, kPageSize, RegionKind::Teb, "winmm-tls", "winmm TLS 数组页"},
    };
    for (const RegionPlan& p : plans) {
        if (mem.committed(p.begin, p.size)) {
            const Region* r = mem.regionOf(p.begin);
            char buf[240];
            std::snprintf(buf, sizeof(buf), "%s 0x%08X..0x%08X 已被占用（\"%s\"）⇒ 布局冲突", p.label,
                          p.begin, p.begin + p.size, r ? r->name : "(未登记)");
            return fail(buf, err);
        }
    }
    for (const RegionPlan& p : plans) {
        if (!mem.commitZeroed(p.begin, p.size, p.kind, p.name)) {
            const std::string msg = std::string(p.label) + "提交失败：" + mem.lastError();
            return fail(msg.c_str(), err);
        }
    }

    // ---- 整份拷贝 + 私有清场（P3-1 / P3-5）----
    winmm_cpu_ = source;

    // 线程私有、但会被整份拷贝带过来的东西（照 audio.cpp:1552-1567 的逐项清单，再加 P2 的字段）。
    // ⛔ 不清 = 第二线程继续用主线程的枚举续延 / 定时器表 / 错误码 / 诊断环。
    winmm_cpu_.shim.callback = GuestCallbackState{};
    winmm_cpu_.shim.timers.clear();
    winmm_cpu_.shim.timer_firing = false;
    winmm_cpu_.shim.timer_resume_ea = 0;
    winmm_cpu_.shim.timer_saved_esp = 0;
    winmm_cpu_.shim.timer_firing_id = 0;
    winmm_cpu_.shim.timer_saved_regs = TimerSavedRegs{};
    winmm_cpu_.shim.last_error = 0;
    winmm_cpu_.shim.warned_alertable = false;
    winmm_cpu_.shim.unimplemented_calls = 0;
    winmm_cpu_.shim.critical_section_count = 0;
    winmm_cpu_.shim.frame_dump.clear();
    winmm_cpu_.shim.max_frames = 0;
    // ★ 伪句柄常量：`GetCurrentThread()` 返回 `(HANDLE)-2`，它的含义按**调用线程**解释
    //   ⇒ 每线程一个不同的 handle 反而是错的（设计 §1.2 #3 的 ★）。这里显式写回，防未来 source 被改。
    winmm_cpu_.shim.thread_handle = 0xFFFFFFFEu;

    // 寄存器 / 浮点现场：回调入口必须是 §1.5 的初值，而不是"最后一次 arm 时的主线程现场"。
    for (std::uint32_t& reg : winmm_cpu_.r) reg = 0;
    winmm_cpu_.eflags = 0x202u;  // IF=1（与 X86 缺省同值）
    winmm_cpu_.eip = 0;
    winmm_cpu_.gs_base = 0;
    winmm_cpu_.fpu.reset();
    std::memset(winmm_cpu_.xmm, 0, sizeof(winmm_cpu_.xmm));
    winmm_cpu_.mxcsr = 0x1F80u;

    // 运行状态 / 诊断环（指向主线程上一轮的停机与最近指令）。
    winmm_cpu_.insns = 0;
    winmm_cpu_.running = true;
    winmm_cpu_.stop_why = nullptr;
    winmm_cpu_.stop_kind = HostStopKind::None;
    winmm_cpu_.host_stop_reason = nullptr;
    // C2 原子硬闸的诊断面（P3 · C-3）：与 `stop_why` 同生命周期，⛔ 不把上一轮的 EA / API 带进来。
    winmm_cpu_.atomic_stop_ea = 0;
    winmm_cpu_.atomic_stop_api = nullptr;
    for (int i = 0; i < X86::kLastInsns; ++i) {
        winmm_cpu_.last_eip[i] = 0;
        winmm_cpu_.last_mnemonic[i] = nullptr;
        winmm_cpu_.last_flags[i] = 0;
    }
    winmm_cpu_.last_count = 0;
    winmm_cpu_.last_head = 0;
    winmm_cpu_.rep_bulk_hits = 0;
    winmm_cpu_.rep_bulk_declines = 0;

    // ★★ `host_call_depth = {}`（P3 的 I6 假故障）：`lift_tick` 用 `base/limit_addr` 判宿主栈深度；
    //   把主线程的宿主栈水位带进 winmm 线程 ⇒ `frame < limit_addr` 可能为真 ⇒ `_Exit(70)`。
    //   音频靠 `aot_run.cpp:404-409/637-645` 的"先清、begin 之后再装"时序避开；winmm 是**运行中懒启动**
    //   （P4 才在 `timeSetEvent` 里 prepare），那一装已经发生 ⇒ 必须自己清。
    winmm_cpu_.host_call_depth = HostCallDepth{};

    // ★ P3-1：`BlockCache` 的 `blocks_ / shim_blocks_` 是裸 `unordered_map`（x86.h:492-493）⇒
    //   第二线程查它就是数据竞争。与 AOT 档的 `audio_cpu_.cache` 同一处置（audio.cpp:1548-1552）。
    winmm_cpu_.cache = nullptr;
    // 主线程独占的对象（WindowManager / presenter / GPU / 字体）与段级 override 诊断面：第二上下文不碰。
    winmm_cpu_.windows = nullptr;
    winmm_cpu_.native_overrides = nullptr;
    winmm_cpu_.native_blocks = nullptr;
    winmm_cpu_.current_override = nullptr;
    // `audio_feeder` 是 feeder 私有副本的诊断位：winmm 既不是主线程也不是音频 feeder。
    winmm_cpu_.audio_feeder = false;
    winmm_cpu_.guest_thread_is_main = false;

    // ---- 每线程状态机的接缝 ----
    // `proc` / `host` / `mem` / `shims` / `cs_table` / `clock` / `heap` / `handles` / `com` / `vfs`
    // 保持整份拷贝带来的**同一个指针**（设计 §1.2 #1）；下面只换每线程 / 每上下文的那几项。
    winmm_cpu_.proc = source.proc;  // 共享进程级标量（显式写回，防未来 source 字段被改）
    winmm_cpu_.seh = &winmm_seh_;
    winmm_cpu_.calls = &winmm_calls_;
    winmm_cpu_.winmm = service;
    winmm_seh_.reset();
    winmm_calls_.reset();

    // ---- thread id：唯一发号器（与 CreateThread / 音频 feeder 共用）----
    winmm_cpu_.shim.thread_id = source.proc->allocGuestThreadId();
    const std::uint32_t thread_id = winmm_cpu_.shim.thread_id;

    // ---- TEB：整页拷主 TEB → 改每线程字段 ----
    // ★ 位图**不搬**：TLS 槽位表是进程级的（`ProcessState::tls_bitmap_ea`）；winmm 的 TLS 数组
    //   只放**值**（设计 §2.5）。
    // ★ P4 · B-1：`teb_page != nullptr` ⇒ 从**调用方的 4 KiB 快照**读（不碰主 TEB 的活内存）。
    //   AOT 的首次 arm 可能来自 audio feeder 线程，而 AOT 主循环不每块持令牌 ⇒ 读活页会与主线程
    //   的 `fs:[…]` 写并发（UB）。`nullptr` = 旧口径（测试 / 旧夹具，单线程）。
    {
        const auto* teb_snapshot = static_cast<const std::uint8_t*>(teb_page);
        for (std::uint32_t off = 0; off < kPageSize; off += 4u) {
            std::uint32_t word = 0;
            if (teb_snapshot != nullptr) {
                std::memcpy(&word, teb_snapshot + off, sizeof(word));
            } else {
                word = mem.rd32(source.fs_base + off);
            }
            mem.wr32(winmm_teb_ + off, word);
        }
    }
    mem.wr32(winmm_teb_ + kTebExceptionListOff, 0xFFFFFFFFu);  // 自己的 SEH 链末端
    mem.wr32(winmm_teb_ + kTebStackBaseOff, stack_top_);       // StackBase
    mem.wr32(winmm_teb_ + kTebStackLimitOff, stack_bottom);    // StackLimit
    mem.wr32(winmm_teb_ + kTebSelfOff, winmm_teb_);            // Self
    mem.wr32(winmm_teb_ + kTebUniqueThreadOff, thread_id);     // UniqueThread
    mem.wr32(winmm_teb_ + kTebTlsArrayOff, winmm_tls_array_);  // ThreadLocalStoragePointer
    // `+0x20 UniqueProcess` / `+0x30 PEB` 保留拷贝来的进程级值（⛔ 不改）。

    winmm_cpu_.fs_base = winmm_teb_;
    // esp 落在 winmm 栈内（`beginFrame` 会把它重新铺到 `top-24`）；这里给一个可断言的初值。
    winmm_cpu_.esp() = stack_top_ - 4u;

    stop_text_.clear();
    prepared_ = true;
    return true;
}

void WinmmContext::resetRun() {
    if (!prepared_) return;
    winmm_seh_.reset();
    winmm_calls_.reset();
    winmm_cpu_.insns = 0;
    for (std::uint32_t& reg : winmm_cpu_.r) reg = 0;
    winmm_cpu_.eflags = 0x202u;
    winmm_cpu_.fpu.reset();
    std::memset(winmm_cpu_.xmm, 0, sizeof(winmm_cpu_.xmm));
    winmm_cpu_.mxcsr = 0x1F80u;
    winmm_cpu_.running = true;
    winmm_cpu_.stop_why = nullptr;
    winmm_cpu_.stop_kind = HostStopKind::None;
    winmm_cpu_.host_stop_reason = nullptr;
    winmm_cpu_.atomic_stop_ea = 0;
    winmm_cpu_.atomic_stop_api = nullptr;
    winmm_cpu_.host_call_depth = HostCallDepth{};
    winmm_cpu_.cache = nullptr;  // 防有人在 prepare 之后把它接回去（P3-1）
    // esp 回到 prepare 的初值（在 winmm 栈内；beginFrame 会重新铺到 top-24）。
    winmm_cpu_.esp() = stack_top_ - 4u;
    stop_text_.clear();
}

bool WinmmContext::beginFrame(const WinmmTimerFire& fire, std::uint32_t return_ea, std::string* err) {
    if (!prepared_) {
        if (err) *err = "winmm 上下文还没 prepare";
        return false;
    }
    if (fire.proc == 0) {
        if (err) *err = "winmm 定时器回调的 proc 为 0";
        return false;
    }
    const std::uint32_t frame = stack_top_ - kTimerFrameBytes;
    if (!winmm_cpu_.mem->committed(frame, kTimerFrameBytes)) {
        char buf[200];
        std::snprintf(buf, sizeof(buf), "winmm 回调帧 0x%08X..0x%08X 未提交（stack_top=0x%08X）⇒ 铺不了帧",
                      frame, frame + kTimerFrameBytes, stack_top_);
        if (err) *err = buf;
        return false;
    }
    // 每次 run 进入回调前显式给初值（设计 §1.5 的 P1-7）。
    for (std::uint32_t& reg : winmm_cpu_.r) reg = 0;
    winmm_cpu_.eflags = 0x202u;
    winmm_cpu_.fpu.reset();
    std::memset(winmm_cpu_.xmm, 0, sizeof(winmm_cpu_.xmm));
    winmm_cpu_.mxcsr = 0x1F80u;
    winmm_cpu_.running = true;
    winmm_cpu_.stop_why = nullptr;
    winmm_cpu_.stop_kind = HostStopKind::None;
    stop_text_.clear();

    winmm_cpu_.esp() = frame;
    winmm_cpu_.mem->wr32(frame + 0u, return_ea);
    winmm_cpu_.mem->wr32(frame + 4u, fire.id);   // uTimerID
    winmm_cpu_.mem->wr32(frame + 8u, 0u);        // uMsg（保留）
    winmm_cpu_.mem->wr32(frame + 12u, fire.user);  // dwUser
    winmm_cpu_.mem->wr32(frame + 16u, 0u);       // dw1（保留）
    winmm_cpu_.mem->wr32(frame + 20u, 0u);       // dw2（保留）
    winmm_cpu_.eip = fire.proc;
    return true;
}

bool WinmmContext::endFrame(std::string* err) {
    if (!prepared_) {
        if (err) *err = "winmm 上下文还没 prepare";
        return false;
    }
    if (winmm_cpu_.esp() == stack_top_) return true;

    char buf[200];
    std::snprintf(buf, sizeof(buf),
                  "winmm 回调返回 esp=0x%08X != winmm_stack_top=0x%08X（差 %d 字节）⇒ `retn 14h` 没弹齐",
                  winmm_cpu_.esp(), stack_top_,
                  static_cast<int>(static_cast<std::int32_t>(winmm_cpu_.esp() - stack_top_)));
    stop_text_ = buf;
    winmm_cpu_.running = false;
    winmm_cpu_.stop_kind = HostStopKind::Trap;
    winmm_cpu_.stop_why = stop_text_.c_str();
    if (err) *err = stop_text_;
    return false;
}

bool WinmmContext::layShimFrame(std::initializer_list<std::uint32_t> args, std::uint32_t return_ea,
                                std::string* err) {
    if (return_ea == 0) {
        if (err) *err = "ShimOnlyRunner：return_ea 为 0";
        return false;
    }
    const std::uint32_t frame = stack_top_ - kShimFrameBytes;
    const std::size_t need = 4u + 4u * args.size();
    if (!winmm_cpu_.mem->committed(frame, need)) {
        if (err) *err = "ShimOnlyRunner：winmm 栈上的临时帧未提交";
        return false;
    }
    winmm_cpu_.esp() = frame;
    winmm_cpu_.mem->wr32(frame, return_ea);
    std::uint32_t at = frame + 4u;
    for (const std::uint32_t v : args) {
        winmm_cpu_.mem->wr32(at, v);
        at += 4u;
    }
    return true;
}

bool WinmmContext::runShimOnly(ShimDef& def, std::initializer_list<std::uint32_t> args,
                               std::uint32_t return_ea, std::string* err) {
    // ⛔ 测试专用：不跑真 guest，只调一个 shim 桩（产品路径是 P4 的 `AotWinmmRunner`）。
    if (!prepared_) {
        if (err) *err = "winmm 上下文还没 prepare";
        return false;
    }
    if (winmm_cpu_.shims == nullptr) {
        if (err) *err = "winmm 上下文没有 shims";
        return false;
    }
    if (!layShimFrame(args, return_ea, err)) return false;
    winmm_cpu_.eip = def.stub_ea;
    winmm_cpu_.shims->invoke(winmm_cpu_, def);
    return true;
}

bool WinmmContext::runShimOnlyById(std::uint32_t shim_id, std::initializer_list<std::uint32_t> args,
                                   std::uint32_t return_ea, std::string* err) {
    if (!prepared_) {
        if (err) *err = "winmm 上下文还没 prepare";
        return false;
    }
    if (winmm_cpu_.shims == nullptr) {
        if (err) *err = "winmm 上下文没有 shims";
        return false;
    }
    const ShimDef* def = winmm_cpu_.shims->byId(shim_id);
    if (def == nullptr) {
        if (err) *err = "ShimOnlyRunner：shim id 不存在";
        return false;
    }
    if (!layShimFrame(args, return_ea, err)) return false;
    winmm_cpu_.eip = def->stub_ea;
    if (!winmm_cpu_.shims->invokeById(winmm_cpu_, shim_id)) {
        if (err) *err = "ShimOnlyRunner：invokeById 失败";
        return false;
    }
    return true;
}

}  // namespace lift
