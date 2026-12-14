#include "core/guest_call.h"

#include <cstdio>
#include <cstdlib>
#include <utility>

#include "core/guest_token.h"
#include "core/memory.h"
#include "core/watch.h"
#include "core/x86.h"

namespace lift {

bool GuestCallStack::start(X86& cpu, std::uint32_t fn, const std::vector<std::uint32_t>& args,
                           std::uint32_t cleanup_bytes, const char* api, GuestContinuation cont,
                           std::string* err, std::uint32_t callee_ecx) {
    if (!cpu.mem) {
        if (err) *err = std::string(api ? api : "guest-call") + ": cpu.mem 为空";
        return false;
    }
    if (fn == 0) {
        if (err) *err = std::string(api ? api : "guest-call") + ": 回调地址为 0";
        return false;
    }
    // 回调帧：[esp] = 续延桩，[esp+4..] = args。先确认整段在已提交栈里。
    const std::uint32_t need = 4u + static_cast<std::uint32_t>(args.size()) * 4u;
    if (cpu.esp() < need) {
        if (err) *err = std::string(api ? api : "guest-call") + ": esp 太小，铺不下回调帧";
        return false;
    }
    const std::uint32_t frame_esp = cpu.esp() - need;
    if (!cpu.mem->committed(frame_esp, need)) {
        if (err) *err = std::string(api ? api : "guest-call") + ": 回调帧落在未提交栈上";
        return false;
    }

    Frame f;
    f.ret_ea = cpu.mem->rd32(cpu.esp());
    f.saved_esp = cpu.esp();
    f.frame_esp = frame_esp;
    f.frame_value = kContinuationEa;  // 旧帧：槽里写的是续延哨兵
    f.sync = false;
    f.cleanup_bytes = cleanup_bytes;
    f.fn = fn;
    f.api = api;
    f.cont = std::move(cont);
    // ★ ECX 也是帧状态：`start()` 之后控制权立刻交回 dispatcher，中间可能插入定时器回调 /
    //   宿主消息泵（两者都会跑 guest 回调并改 ECX）。所以"callee 该看到的 this"记在帧上，
    //   由这里写进去；`resume()` 再把调用方的 ECX 还给续延。
    f.caller_ecx = cpu.ecx();
    f.callee_ecx = callee_ecx;
    // ★ 在续延里 start = 多回调枚举的第 2..N 次回调：子帧的“返回点”是父帧的续延，
    //   不是 guest 的调用点 ⇒ 打上 nested（resume() 会先把结果交回父帧续延）。
    f.nested = in_continuation_;

    frames_.push_back(std::move(f));

    cpu.mem->wr32(frame_esp, kContinuationEa);
    for (std::size_t i = 0; i < args.size(); ++i)
        cpu.mem->wr32(frame_esp + 4u + static_cast<std::uint32_t>(i) * 4u, args[i]);
    // ★ 观察口（`LIFT_WATCH_SAMPLE=1`）：把 watch 指向**本次回调帧的返回地址槽**，
    //   guest 调用期间任何改写都会在 `Machine::run` 的 block 边界被记下（含写者 shim 名）。
    if (std::getenv("LIFT_WATCH_SAMPLE") != nullptr) setWatchEa(frame_esp);
    cpu.esp() = frame_esp;
    cpu.eip = fn;
    if (callee_ecx != 0) cpu.ecx() = callee_ecx;
    return true;
}

bool GuestCallStack::resume(X86& cpu, std::string* err) {
    if (frames_.empty()) {
        if (err) *err = "guest-call 续延桩被调到，但没有活动帧";
        return false;
    }
    // ★ S4a：同步帧没有续延哨兵。走到这里说明 guest 跳进了 `kContinuationEa`（不是同步调用的
    //   正常出口）⇒ 响亮停（⛔ 不把同步帧当 resume 帧弹掉）。
    if (frames_.back().sync) {
        if (err) *err = std::string(frames_.back().api ? frames_.back().api : "guest-call") +
                        ": 同步调用帧被当成续延桩（guest 跳到了 kContinuationEa？）";
        return false;
    }
    // ★ 诊断：回调帧的返回地址槽（= kContinuationEa）是否还在。
    //   注意：帧下 4 字节在"续延里再 start"（嵌套帧）时属于父帧的参数区，**不能**当哨兵用。
    {
        const Frame& top = frames_.back();
        if (cpu.mem && top.frame_esp != 0) {
            const std::uint32_t slot = cpu.mem->rd32(top.frame_esp);
            if (slot != kContinuationEa) {
                std::fprintf(stderr, "[error] callback ret slot 0x%08X 被改成 0x%08X（api=%s）\n", top.frame_esp,
                             slot, top.api ? top.api : "?");
            }
        }
    }
    const std::uint32_t callback_result = cpu.eax();
    // ★ 子帧（nested）返回：弹出它，把这次结果交回**父帧的同一份续延**（多回调枚举）。
    //   子帧的 saved_esp == 父帧的 saved_esp，所以恢复到那里就够。
    if (frames_.back().nested) {
        const Frame child = frames_.back();
        frames_.pop_back();
        if (frames_.empty()) {
            if (err) *err = std::string(child.api ? child.api : "guest-call") +
                            ": 子回调帧没有父帧（帧栈被破坏）";
            return false;
        }
        cpu.esp() = child.saved_esp;
    }

    // ★ 复制一份再调 cont：续延里可能 `start()`（它会 push_back ⇒ vector 扩容会让引用失效）。
    const Frame f = frames_.back();
    const std::size_t depth_before = frames_.size();
    // 回调按 stdcall 弹完参后应回到 saved_esp；这里强制归位，防止 guest 畸形 ret 把栈留歪。
    cpu.esp() = f.saved_esp;
    // ★ 续延是**宿主 / native 代码**，它看到的 ECX 必须是 `start()` 之前的那一个
    //   （callee 只被允许改自己的 ECX）。这也让 resume 之后返回调用点的 guest 看到一个确定的 ECX。
    cpu.ecx() = f.caller_ecx;

    std::uint32_t shim_result = 0;
    in_continuation_ = true;
    // ★ 续延是**宿主代码**：它会碰 guest 可见的容器（`GuestHeap::alloc/free` 等），也可能 `start()`
    //   下一个 guest 回调。按 `guest_token.h` 的不变量，这些访问必须在令牌里 ⇒ 这段必须持令牌。
    //   - 解释器路径：`Machine::run` 每块已持令牌，`Guard` 可重入（只加深度）⇒ 零变化。
    //   - AOT 路径：块循环**不**每块持令牌（`aot_run.cpp` 的已知偏差）⇒ 这里就是唯一的补点。
    //     缺了它，`EnumFontFamiliesExA` 收尾的 free 与音频 feeder 的 alloc/free 并发，
    //     会把 `GuestHeap::free_offsets_` 红黑树写坏（`REQ-01M7SAHRTGZ760B35CQXASXT0R`，S1）。
    //   - 未 arm 的纯夹具：`Guard` 照旧取/放令牌，`check()` 恒真 ⇒ 无违规计数、无语义变化。
    bool done = false;
    {
        GuestToken::Guard token_guard(guestToken());
        done = f.cont(cpu, callback_result, &shim_result);
    }
    in_continuation_ = false;
    if (!done) {
        // 多回调枚举：续延必须自己 start() 了下一个回调；否则就是编程错误。
        if (frames_.size() <= depth_before) {
            if (err) *err = std::string(f.api ? f.api : "guest-call") +
                            ": continuation 返回 false，但没有 start() 下一个 guest 回调";
            return false;
        }
        return true;  // 控制权已经交给下一个 guest 回调（start 改了 eip/esp）
    }
    if (frames_.size() != depth_before) {
        // 续延既 start() 了新回调又说“完成了” ⇒ 状态自相矛盾
        if (err) *err = std::string(f.api ? f.api : "guest-call") +
                        ": continuation 既 start() 了新回调又返回 true";
        return false;
    }

    frames_.pop_back();
    cpu.esp() = f.saved_esp + f.cleanup_bytes;
    cpu.eip = f.ret_ea;
    cpu.eax() = shim_result;
    // ★ 观察口落点跟着"在飞的帧"走：链收尾/回落到父帧后，旧帧槽会被引擎自己的普通 call 复用 —— 
    //   继续盯着它只会得到一堆无关的 push/call 改写。
    if (std::getenv("LIFT_WATCH_SAMPLE") != nullptr)
        setWatchEa(frames_.empty() ? 0u : frames_.back().frame_esp);
    return true;
}

// =====================================================================================
// ★ S4a（设计 §13.3.4）：同步调用帧的登记 / 注销（⛔ 不是 resume 调度）
// =====================================================================================
bool GuestCallStack::pushSyncFrame(X86& cpu, const char* api, std::uint32_t boundary_esp,
                                   std::uint32_t slot_value, std::string* err) {
    const char* name = api != nullptr ? api : "guest-sync-call";
    if (cpu.mem == nullptr) {
        if (err) *err = std::string(name) + ": cpu.mem 为空";
        return false;
    }
    if (boundary_esp == 0 || slot_value == 0) {
        if (err) *err = std::string(name) + ": 边界槽 / 槽值非法（未发号的哨兵？）";
        return false;
    }
    if (!cpu.mem->committed(boundary_esp, 4u)) {
        if (err) *err = std::string(name) + ": 边界槽落在未提交栈上";
        return false;
    }
    Frame f;
    f.ret_ea = 0;
    f.saved_esp = boundary_esp;
    f.frame_esp = boundary_esp;
    f.frame_value = slot_value;
    f.cleanup_bytes = 0;
    f.fn = 0;
    f.api = api;
    f.nested = false;
    f.sync = true;
    f.caller_ecx = cpu.ecx();
    f.callee_ecx = 0;
    frames_.push_back(std::move(f));
    if (std::getenv("LIFT_WATCH_SAMPLE") != nullptr) setWatchEa(boundary_esp);
    return true;
}

bool GuestCallStack::popSyncFrame(std::string* err) {
    // ★ S4b / ③：失败必须**响亮**（⛔ 不是静默 no-op）。`assert` 在 RelWithDebInfo 里是死码
    //   （`-DNDEBUG`）⇒ 只有 bool + err 这条形态能在产品档里活下来。
    if (frames_.empty()) {
        if (err) *err = "popSyncFrame: 帧栈为空（同步帧没有登记 / 已被弹掉）";
        return false;
    }
    if (!frames_.back().sync) {
        // 旧 resume 帧没正常收尾（HANDOFF / 停机 / 报错）⇒ 同步帧不可能在被它压住的栈顶上。
        // ⛔ 不 pop、⛔ 不从中间抽：抽掉它会把一个活帧静默毁掉，之后 `innermostBoundary` 会指错。
        if (err) {
            *err = std::string("popSyncFrame: 最内层帧不是同步帧（api=") +
                   (frames_.back().api != nullptr ? frames_.back().api : "?") +
                   " depth=" + std::to_string(frames_.size()) + "）";
        }
        return false;
    }
    frames_.pop_back();
    if (std::getenv("LIFT_WATCH_SAMPLE") != nullptr)
        setWatchEa(frames_.empty() ? 0u : frames_.back().frame_esp);
    return true;
}

// =====================================================================================
// ★ S4b / ⑤-1（设计 §13.3.4 的 P0-4）：status 3 逃出同步调用时的**延后注销**
// =====================================================================================
//   `proto::callGuestSync` 拿到 status 3 ⇒ 不 pop，先 `retainSyncFrameForSeh()`；SEH 派发收口
//   （`AotHost::pumpSyntheticEas` 看到 `seh_.busy()` 转 false）之后才 `popRetainedSehFrame()`。
//   ⛔ 三个函数都不碰 guest 栈 / 不弹参：status 3 时 `%GuestOut` 的 9 槽是 canonical（含 ESP），
//      那条宿主 C++ 帧已经不在了（设计 §13.3.4）。
bool GuestCallStack::retainSyncFrameForSeh(std::string* err) {
    if (frames_.empty()) {
        if (err) *err = "retainSyncFrameForSeh: 帧栈为空（同步帧没有登记 / 已被弹掉）";
        return false;
    }
    Frame& f = frames_.back();
    if (!f.sync) {
        // 与 `popSyncFrame` 同一条判据：顶帧不是同步帧 ⇒ 不能把别人的帧标成 SEH 保留帧。
        if (err) {
            *err = std::string("retainSyncFrameForSeh: 最内层帧不是同步帧（api=") +
                   (f.api != nullptr ? f.api : "?") + " depth=" + std::to_string(frames_.size()) + "）";
        }
        return false;
    }
    f.seh_retained = true;
    return true;
}

bool GuestCallStack::hasRetainedSehFrame() const {
    return !frames_.empty() && frames_.back().sync && frames_.back().seh_retained;
}

bool GuestCallStack::popRetainedSehFrame(std::string* err) {
    if (frames_.empty()) {
        if (err) *err = "popRetainedSehFrame: 帧栈为空（SEH 保留帧没有登记 / 已被弹掉）";
        return false;
    }
    Frame& f = frames_.back();
    if (!f.sync || !f.seh_retained) {
        // ⛔ 不静默：只有"被 retain 过的同步帧"才该被这里注销。
        if (err) {
            *err = std::string("popRetainedSehFrame: 最内层帧不是 SEH 保留帧（api=") +
                   (f.api != nullptr ? f.api : "?") + " sync=" + (f.sync ? "1" : "0") +
                   " retained=" + (f.seh_retained ? "1" : "0") + " depth=" +
                   std::to_string(frames_.size()) + "）";
        }
        return false;
    }
    frames_.pop_back();
    if (std::getenv("LIFT_WATCH_SAMPLE") != nullptr)
        setWatchEa(frames_.empty() ? 0u : frames_.back().frame_esp);
    return true;
}

std::uint32_t GuestCallStack::innermostBoundary(std::uint32_t* slot_value) const {
    if (frames_.empty()) {
        if (slot_value != nullptr) *slot_value = 0;
        return 0;
    }
    if (slot_value != nullptr) *slot_value = frames_.back().frame_value;
    return frames_.back().frame_esp;
}

}  // namespace lift
