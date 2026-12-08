// emulator-lift · 解释器臂的音频 feeder 执行器（S1a：从 `runtime/audio.cpp` 拆出）
//
// ★ 为什么在这里：`RunFeederGuest` 需要 `BlockCache` + `execInsn`（解释器的执行件），而
//   这两者都不许进产品（架构 §1 / §2）。⇒ 它归 `lift-session`，由 `Machine` 以
//   `FeederGuestRunner` 注入 `AudioEngine`；产品（AOT）注入自己的 IR 派发循环。
// ★ 语义逐字节不变：本文件是从 `audio.cpp` 的 `AudioEngine::runFeederGuest` 原样搬过来的，
//   唯一的结构改动是"私有 Decoder/BlockCache 从引擎成员变成这里的成员"。
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace lift {

class GuestMemory;
struct X86;
class Decoder;
class BlockCache;

namespace session {

// 一台 `Machine` 一份：`Decoder` + `BlockCache` 都是 **feeder 私有**的（与主线程分开）。
// ⛔ 不要把它接进产品：`run` 里会调 `execInsn`。
class InterpFeederGuest {
public:
    InterpFeederGuest();
    ~InterpFeederGuest();

    // 装配期：建 Decoder / BlockCache（`mem` 必须已 reserve）。失败 ⇒ false + `error()`。
    bool init(GuestMemory* mem);
    const std::string& error() const { return error_; }

    // `FeederGuestRunner::run` 的实现（契约见 `runtime/audio.h`）。
    bool run(X86& cpu, std::uint32_t entry_ea, std::uint32_t return_ea, std::string* err);
    // `FeederGuestRunner::installShim` 的实现（运行期新增的 COM vtable 桩）。
    void installShim(std::uint32_t stub_ea, std::uint32_t shim_id);

    static bool runThunk(void* ctx, X86& cpu, std::uint32_t entry_ea, std::uint32_t return_ea,
                         std::string* err);
    static void installShimThunk(void* ctx, std::uint32_t stub_ea, std::uint32_t shim_id);

private:
    std::mutex mu_;
    std::unique_ptr<Decoder> decoder_;
    std::unique_ptr<BlockCache> cache_;
    std::string error_;
};

}  // namespace session
}  // namespace lift
