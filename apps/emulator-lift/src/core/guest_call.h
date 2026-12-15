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

// ★ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）：哨兵被**派发**时对最内层保留帧的分类。
//   · None            = 没有匹配的 retained sync 帧（空栈 / 旧帧 / 非 retained 同步帧 / 槽值不同）
//                       ⇒ 调用方使用原来的 generic 文案，⛔ 不误报成 SEH；
//   · PostSehResolved = 最内层保留帧的哨兵槽匹配，且 ESP 回到登记入口 ESP，SEH episode 已收口；
//   · PostSehPending  = 同上但 episode 未收口（pending）；
//   · EspMismatch     = 最内层保留帧的哨兵槽匹配，但 ESP ≠ 登记入口 ESP。
enum class SyncSentinelClass : std::uint8_t {
    None = 0,
    PostSehResolved = 1,
    PostSehPending = 2,
    EspMismatch = 3,
};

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
    // `entry_esp` = 本次 `callGuestSync` **进入时**的 guest ESP（shim 入口，指向发起 shim 的
    //   ret_ea；即参数 / 哨兵压栈**之前**的 ESP）。它与 `boundary_esp`（哨兵槽 = 压完参数后的
    //   帧底）是两件事：哨兵被 callee 的 `ret` 弹出后 ESP 回到 `entry_esp` ⇒ 哨兵 handler 用它
    //   区分"SEH 后正常回到哨兵"与"栈被动过"。
    bool pushSyncFrame(X86& cpu, const char* api, std::uint32_t boundary_esp,
                       std::uint32_t entry_esp, std::uint32_t slot_value, std::string* err);
    // ★ S4b / ③：注销同步帧。**返回 bool + 出参 err**，⛔ 不是静默 no-op。
    //   理由：`RelWithDebInfo` 带 `-DNDEBUG` ⇒ `assert` 是死码，所以失败必须能被调用方**看见**。
    //   · 帧栈为空（同步帧没有登记 / 已被弹掉）⇒ false + err，不 pop；
    //   · 最内层帧**不是**同步帧（旧 resume 帧没正常收尾）⇒ false + err（点名 api 与 depth），
    //     ⛔ 不 pop、⛔ 不从中间抽（抽掉它 = 把一个活帧静默毁掉，边界会指错）；
    //   · ★ sync-SEH：最内层同步帧是 **SEH 保留帧**（`seh_retained`）⇒ false + err、不 pop
    //     （⛔ 不静默截断保留链；整链只能由 `popRetainedSehFrame()` 原子注销）；
    //   · 成功 ⇒ pop_back + 刷新 watch，true。正常（非 retained）路径行为逐字不变。
    bool popSyncFrame(std::string* err = nullptr);
    // ★ S4b / ⑤-1 → sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）：status 3（SEH-PENDING）**逃出**
    //   同步调用时按**深度**保留整条同步链（不是只标栈顶）。
    //   为什么不能当场 pop：SEH 派发发生在 `@lift_call_guest_sync` 返回**之后**（`AotHost` 的块
    //   边界，C++ 帧已经没了），而 `pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据要在**整个展开
    //   期间**看见这条边界槽。
    //   · `retainSyncFramesForSeh(from_depth)`：`from_depth` = 本次 `callGuestSync` push 后的
    //     depth（1 起）；从它到栈顶必须**全是同步帧**（混合旧帧 ⇒ false + err 且**不部分标记**）。
    //     链 base = min(已有 base, from_depth-1)；`innermostBoundary` 语义不变（仍返回栈顶帧）。
    //   · 保留帧**不在** `seh_.busy()` 转 false 时 pop（见 `noteSyncSehPending/Resolved`）：
    //     生命周期 = 哨兵被派发（`shimGuestSyncReturn` 分类停）或 run reset。
    //   · `hasRetainedSehFrame()`：**top 语义**——最内层登记帧是不是 retained 同步帧
    //     （⛔ 不是"任意位置有 retained"；AotHost 不再依赖它做 pop）。
    //   · `hasRetainedSehChain()` / `retainedSehCount()`：链是否存在 / 长度（从 base 起连续的
    //     sync && retained 帧数；新压在其上的未保留同步帧不算）。
    //   · `popRetainedSehFrame()`：从 chain base 到栈顶**原子**校验并注销整链；失败 false + err、
    //     不部分 pop。⛔ 不弹参（那条 C++ 帧已经没了）；逃出后 guest 若再 `ret` 到哨兵 ⇒ 仍由
    //     哨兵 shim 按异常族响亮停（⛔ 不重建帧 / ⛔ 不伪造 Normal 续延）。
    bool retainSyncFramesForSeh(std::size_t from_depth, std::string* err = nullptr);
    bool hasRetainedSehFrame() const;
    bool hasRetainedSehChain() const;
    std::size_t retainedSehCount() const;
    // SEH episode 状态（只作用于当前 retained 链的帧；没有链 ⇒ no-op）：
    //   pending 把链上帧的 `seh_resolved` 清零；resolved 把它置位。⛔ 不 pop / 不碰 guest 栈。
    void noteSyncSehPending();
    void noteSyncSehResolved();
    // 哨兵 handler 的分类入口（只看**最内层**帧）：
    //   sync && seh_retained && frame_value == sentinel 且 ESP == 登记入口 ESP ⇒ PostSehResolved /
    //   PostSehPending（按该帧 `seh_resolved`）；槽值匹配但 ESP 不同 ⇒ EspMismatch；
    //   其余（空栈 / 旧帧 / 非 retained / 槽值不同）⇒ None（generic 文案）。
    //   `api` / `out_entry_esp` / `depth` 为诊断出参（匹配时填帧的稳定 api 字面量 / 入口 ESP / depth；
    //   不匹配时清 0 / nullptr）。注意：`api` 指向帧里的字面量，调用方要在 pop 链**之前**用掉。
    SyncSentinelClass classifySyncSentinel(std::uint32_t sentinel, std::uint32_t esp,
                                           const char** api = nullptr,
                                           std::uint32_t* out_entry_esp = nullptr,
                                           std::size_t* depth = nullptr) const;
    bool popRetainedSehFrame(std::string* err = nullptr);
    // 最内层已登记帧的边界槽（0 = 没有帧）；`*slot_value` = 该槽里应有的值（可为 nullptr）。
    std::uint32_t innermostBoundary(std::uint32_t* slot_value) const;

    bool active() const { return !frames_.empty(); }
    std::size_t depth() const { return frames_.size(); }
    // 清空帧栈**与** sync-SEH 保留链状态（run 边界用；⛔ 不清会留下悬垂 chain base）。
    void reset();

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
        // 原 shim 入口的 esp（指向 ret_ea；旧帧 = `start()` 时的 cpu.esp()）。
        // ★ sync-SEH：同步帧 = `callGuestSync` **进入时**的 guest ESP（shim 入口 / 参数与哨兵压栈
        //   之前；⛔ 不是 boundary_esp）。哨兵被 callee 的 `ret` 弹出后 ESP 应回到它 ⇒ 哨兵 handler
        //   用它分类 PostSeh* / EspMismatch。旧帧语义不变（`resume()` 唯一读者）。
        std::uint32_t saved_esp = 0;
        std::uint32_t frame_esp = 0;    // 回调帧的 [esp]（= kContinuationEa / 哨兵所在槽；诊断用）
        // ★ S4a：这个槽里**应有的值**（旧帧 = kContinuationEa；同步帧 = 桩页发号的哨兵）。
        //   `pumpSeh` 只读它做"登记槽没被改写"的校验，⛔ 不参与 resume。
        std::uint32_t frame_value = kContinuationEa;
        // ★ S4a：true = 这是**同步调用**的登记帧（没有续延 / 不可 resume）。
        bool sync = false;
        // ★ S4b / ⑤-1 → sync-SEH：这个同步帧是**status 3（SEH-PENDING）逃出**时留下的 ⇒ 属于
        //   保留链（`retainSyncFramesForSeh` / `popRetainedSehFrame`）。⛔ 非同步帧恒 false。
        bool seh_retained = false;
        // ★ sync-SEH：本 episode 的 SEH 状态机是否已收口（`noteSyncSehPending` 清 0，
        //   `noteSyncSehResolved` 置 1）。只对 retained 帧有意义；⛔ 不参与 resume / 边界。
        bool seh_resolved = false;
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
    // ★ sync-SEH 保留链：`[seh_chain_base_, frames_.size())` 是连续的 sync && seh_retained 帧。
    //   `kNoSehChain` = 当前没有保留链。`reset()` 必须清它（否则下一个 run 会看到悬垂 base）。
    static constexpr std::size_t kNoSehChain = static_cast<std::size_t>(-1);
    std::size_t seh_chain_base_ = kNoSehChain;
};

}  // namespace lift
