// emulator-lift · 嵌套 guest 回调栈（P0 / G3）
//
// ★ 为什么需要：shim 是宿主函数，不能在自己的 C++ 栈里直接调 guest 代码。
//   消息泵（DispatchMessage / SendMessage / CreateWindowEx 的 WM_CREATE）以及
//   DDraw EnumDisplayModes / GDI EnumFontFamiliesExA 都需要“shim → guest 回调 → 回到 shim 继续”。
// ★ 机制：
//   ① shim 把 guest 栈铺成回调帧（[esp] = 续延桩 EA，[esp+4..] = 参数），eip 指向 guest 回调，
//      置 `ShimCall::take_control` ⇒ invoke() 不再改写 esp/eip；
//   ② 回调 `ret n` 落到续延桩（`kContinuationEa`，不是普通块）；dispatcher 认出它，
//      调 `resume()`：取 EAX、恢复 shim 的 esp/eip、执行 shim 的宿主续延；
//   ③ 续延可以再次 `start()`（嵌套 SendMessage / 多回调枚举），形成 LIFO 栈。
// ★ **多回调枚举**（P1 的 DDraw `EnumDisplayModes`）：续延在 `resume()` 里**再调一次 `start()`**
//   并返回 false ⇒ 控制权又交给下一个 guest 回调；该回调返回后会**再进同一个续延**
//   （收到的 `callback_result` 是这一次的 EAX），直到续延返回 true 收尾。
//   ⛔ 返回 false 却**没有** start() 新回调 = 编程错误（resume 会明确报错，⛔ 不静默）。
//   子回调帧（`nested`）的返回点是**父帧的续延**，不是 guest 的调用点。
// ★ 只支持 **stdcall 回调**（Win32 的 WndProc / COM 方法 / 枚举回调都是 stdcall）；
//   回调的 `ret n` 必须由 guest 自己弹参，`resume()` 只负责回到 shim 的调用点。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lift {

struct X86;

// 返回值：true = 这个 shim 调用已经完成（*shim_result 是它的 EAX）；
//         false = 续延自己又 `start()` 了一个 guest 回调（多回调枚举），dispatcher 继续跑 guest。
using GuestContinuation = std::function<bool(X86&, std::uint32_t callback_result, std::uint32_t* shim_result)>;

class GuestCallStack {
public:
    // 续延桩地址：与 winmm 定时器（0x7FFEF004）错开，且不在 shim 桩页里。
    static constexpr std::uint32_t kContinuationEa = 0x7FFEF008u;

    // 开始一次 guest 回调。
    // `cleanup_bytes` = 原 shim 返回时要抬的栈字节（stdcall 的 4 + argc*4；由调用方从 ShimCall 取）。
    // `callee_ecx` = 进入 callee 之前要写进 ECX 的值（thiscall 的 `this`）；0 = 不动 ECX。
    // 返回 false + err ⇒ 栈不够 / 已有帧状态坏。
    // ★ 在**续延里**调用 = 多回调枚举的下一次回调：压一个 `nested` 子帧（它的返回点是父帧续延）。
    bool start(X86& cpu, std::uint32_t fn, const std::vector<std::uint32_t>& args,
               std::uint32_t cleanup_bytes, const char* api, GuestContinuation cont, std::string* err,
               std::uint32_t callee_ecx = 0);

    // dispatcher 在 eip == kContinuationEa 时调用。
    // 返回 false + err ⇒ 没有活动帧 / 栈状态坏（调用方应停下并报错）。
    bool resume(X86& cpu, std::string* err);

    // ★ AOT v13 / S4a（设计 §13.3.4）：**同步调用**的帧登记（不是 resume 调度）。
    //   同步调用（`@lift_call_guest_sync`）在**当前 guest 栈**上压参数 + 桩页发号的哨兵，
    //   然后在宿主 C++ 栈里把 callee 跑到它自己的 `ret` ⇒ 这期间**没有**续延哨兵、没有 resume。
    //   但 `pumpSeh` 的"展开不跨宿主帧"判据需要知道"最内层的回调边界槽在哪"——
    //   旧实现靠**扫描**栈找 `kContinuationEa`；同步帧的槽里写的是**桩页哨兵**（不是
    //   `kContinuationEa`），扫描不到 ⇒ 本段把判据改成**登记**：`boundary_esp` = 那个槽，
    //   `slot_value` = 槽里应有的值（旧帧 = `kContinuationEa`；同步帧 = 桩页哨兵）。
    //   ⛔ 登记**不**改变 resume 语义（同步帧永远不会被 `resume()` 认领）。
    bool pushSyncFrame(X86& cpu, const char* api, std::uint32_t boundary_esp,
                       std::uint32_t slot_value, std::string* err);
    // ★ S4b / ③：注销同步帧。**返回 bool + 出参 err**，⛔ 不是静默 no-op。
    //   理由：`RelWithDebInfo` 带 `-DNDEBUG` ⇒ `assert` 是死码，所以失败必须能被调用方**看见**。
    //   · 帧栈为空（同步帧没有登记 / 已被弹掉）⇒ false + err，不 pop；
    //   · 最内层帧**不是**同步帧（旧 resume 帧没正常收尾）⇒ false + err（点名 api 与 depth），
    //     ⛔ 不 pop、⛔ 不从中间抽（抽掉它 = 把一个活帧静默毁掉，边界会指错）；
    //   · 成功 ⇒ pop_back + 刷新 watch，true。
    //   ⛔ 正常路径（顶帧是本函数的同步帧）行为逐字不变。
    bool popSyncFrame(std::string* err = nullptr);
    // ★ S4b / ⑤-1（设计 §13.3.4 的 P0-4）：status 3（SEH-PENDING）**逃出**同步调用时**延后注销**。
    //   为什么不能当场 pop：SEH 派发发生在 `@lift_call_guest_sync` 返回**之后**（`AotHost` 的块
    //   边界，C++ 帧已经没了），而 `pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据要在**整个展开
    //   期间**看见这条边界槽。⇒ 先把顶帧标成 `seh_retained`，等 `seh.busy()` 转 false 再注销。
    //   · `retainSyncFrameForSeh()`：顶帧必须是同步帧（否则 false + err，⛔ 不静默）；
    //     `innermostBoundary` 的语义不变（仍返回它）——这就是"延后 pop"要保住的东西。
    //   · `hasRetainedSehFrame()`：最内层登记帧是不是那个"留给 SEH 的"同步帧。
    //   · `popRetainedSehFrame()`：SEH 派发收口后注销它。⛔ 不弹参（那条 C++ 帧已经没了）；
    //     逃出后 guest 若再 `ret` 到哨兵 ⇒ 仍由哨兵 shim 按异常族响亮停（⛔ 不重建帧）。
    bool retainSyncFrameForSeh(std::string* err = nullptr);
    bool hasRetainedSehFrame() const;
    bool popRetainedSehFrame(std::string* err = nullptr);
    // 最内层已登记帧的边界槽（0 = 没有帧）；`*slot_value` = 该槽里应有的值（可为 nullptr）。
    std::uint32_t innermostBoundary(std::uint32_t* slot_value) const;

    bool active() const { return !frames_.empty(); }
    std::size_t depth() const { return frames_.size(); }
    void reset() { frames_.clear(); }

    // 诊断：当前帧的 API 名（空 = 没有）
    const char* currentApi() const { return frames_.empty() ? nullptr : frames_.back().api; }
    // ★ P2b-4（v14 §3.7 / M39 要求的那条**只读**访问器）：当前回调帧的 guest 入口。
    //   用途 = 回调的**入口校验**（`@callback_active` 只判"有活动帧"，不能判入口）；
    //   ⛔ 只读，⛔ 不改续延 / 栈 / 帧语义；0 = 没有活动帧。
    std::uint32_t currentFn() const { return frames_.empty() ? 0u : frames_.back().fn; }
    bool inContinuation() const { return in_continuation_; }

private:
    struct Frame {
        std::uint32_t ret_ea = 0;       // 原 shim 的返回地址（`nested` 帧不用它）
        std::uint32_t saved_esp = 0;    // 原 shim 入口的 esp（指向 ret_ea）
        std::uint32_t frame_esp = 0;    // 回调帧的 [esp]（= kContinuationEa 所在槽；诊断用）
        // ★ S4a：这个槽里**应有的值**（旧帧 = kContinuationEa；同步帧 = 桩页发号的哨兵）。
        //   `pumpSeh` 只读它做"登记槽没被改写"的校验，⛔ 不参与 resume。
        std::uint32_t frame_value = kContinuationEa;
        // ★ S4a：true = 这是**同步调用**的登记帧（没有续延 / 不可 resume）。
        bool sync = false;
        // ★ S4b / ⑤-1：这个同步帧是**status 3（SEH-PENDING）逃出**时留下的 ⇒ 等 SEH 派发收口
        //   才注销（`retainSyncFrameForSeh` / `popRetainedSehFrame`）。⛔ 非同步帧恒 false。
        bool seh_retained = false;
        std::uint32_t cleanup_bytes = 0;// 原 shim 完成后要抬的栈字节
        std::uint32_t fn = 0;           // guest 回调
        const char* api = nullptr;      // 诊断（字符串字面量；保持生命周期）
        GuestContinuation cont;         // 宿主续延
        // ★ true = 这个帧是在**续延里**压的（多回调枚举的第 2..N 次回调）：
        //   它返回时先把结果交回父帧的同一份续延，而不是恢复 guest 的调用点。
        bool nested = false;
        // ★ thiscall 的 `this`（ECX）**是帧的一部分**，不是"铺完帧顺手写一下"：
        //   铺帧之后本类立刻把控制权交回 dispatcher（调用方返回 false ⇒ suspended），
        //   下一个 block 边界上可能插入一个 **winmm 定时器回调**（真机上它跑在另一个线程）。
        //   只写一次 ECX 就会被那个回调改坏 ⇒ 这里把"callee 该看到的 ECX"记在帧上，
        //   `start()` 在交控制权之前写进去；`resume()` 再把**调用方**的 ECX 还给续延。
        std::uint32_t caller_ecx = 0;  // start() 时的 ECX（宿主 / native 调用的上下文）
        std::uint32_t callee_ecx = 0;  // 0 = 不动 ECX；否则 = 进入 callee 前的 ECX（thiscall 的 this）
    };
    std::vector<Frame> frames_;
    bool in_continuation_ = false;
};

}  // namespace lift
