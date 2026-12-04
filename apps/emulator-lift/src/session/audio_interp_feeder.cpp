// emulator-lift · 解释器臂的音频 feeder 执行器（实现；契约见 audio_interp_feeder.h）
//
// ★ 本文件是从 `runtime/audio.cpp` 的 `AudioEngine::runFeederGuest` **原样搬过来**的
//   （S1a：解释器 feeder 出产品）。唯一的结构改动 = 私有 Decoder/BlockCache 从引擎成员
//   变成这里的成员；执行语义 / 早退理由 / lazy installShim 与搬之前逐字相同。
#include "session/audio_interp_feeder.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include "runtime/decode.h"
#include "runtime/exec.h"
#include "runtime/guest_token.h"
#include "runtime/memory.h"
#include "runtime/shims.h"
#include "runtime/x86.h"

namespace lift {
namespace session {

namespace {

// ★ 把私有块缓存临时接到这份 `X86` 上：`core` / `win32-shim` 只经 `cache_hooks` 用它，
//   跑完立刻摘掉（引擎里的 `audio_cpu_.cache` 恒为空）。
class CacheScope {
public:
    CacheScope(X86& cpu, BlockCache* cache) : cpu_(cpu) {
        cpu_.cache = cache;
        cpu_.cache_hooks = blockCacheHooks();
    }
    ~CacheScope() {
        cpu_.cache = nullptr;
        cpu_.cache_hooks = nullptr;
    }
    CacheScope(const CacheScope&) = delete;
    CacheScope& operator=(const CacheScope&) = delete;

private:
    X86& cpu_;
};

}  // namespace

InterpFeederGuest::InterpFeederGuest() = default;
InterpFeederGuest::~InterpFeederGuest() = default;

bool InterpFeederGuest::init(GuestMemory* mem) {
    decoder_ = std::make_unique<Decoder>();
    if (!decoder_->ok()) {
        error_ = std::string("feeder Decoder 初始化失败：") + decoder_->lastError();
        decoder_.reset();
        return false;
    }
    cache_ = std::make_unique<BlockCache>(decoder_.get(), mem);
    error_.clear();
    return true;
}

bool InterpFeederGuest::runThunk(void* ctx, X86& cpu, std::uint32_t entry_ea,
                                 std::uint32_t return_ea, std::string* err) {
    return static_cast<InterpFeederGuest*>(ctx)->run(cpu, entry_ea, return_ea, err);
}

void InterpFeederGuest::installShimThunk(void* ctx, std::uint32_t stub_ea, std::uint32_t shim_id) {
    static_cast<InterpFeederGuest*>(ctx)->installShim(stub_ea, shim_id);
}

void InterpFeederGuest::installShim(std::uint32_t stub_ea, std::uint32_t shim_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (cache_) cache_->installShim(stub_ea, shim_id);
}

bool InterpFeederGuest::run(X86& cpu, std::uint32_t entry_ea, std::uint32_t return_ea,
                            std::string* err) {
    if (!cache_) {
        if (err) *err = error_.empty() ? "解释器 feeder 没有块缓存（init 没做）" : error_;
        return false;
    }
    CacheScope scope(cpu, cache_.get());
    // 引擎在调用前已经把 `cpu.eip` 铺成 fill 入口；这里同样接受显式 `entry_ea`（同一值）。
    cpu.eip = entry_ea;
    const std::uint32_t page = cpu.shims ? cpu.shims->stubPage() : 0u;
    const std::uint32_t slots = cpu.shims ? cpu.shims->stubSlots() : 0u;
    for (;;) {
        // ★ 这里**不持令牌**：feeder 的 guest 指令执行与主线程并行；共享容器的互斥在
        //   `ShimRegistry::invoke`（每次 shim 调用）与 `guestEnterCriticalSectionAs`（CS 字段）里。
        //   ⛔ 不要在这里加 `guestToken().check` —— 它会把"合法的并行 guest 执行"判成违规。
        if (cpu.eip == return_ea) return true;
        if (!cpu.running) {
            if (err) *err = cpu.stop_why ? cpu.stop_why : "guest 主动停止";
            return false;
        }
        // ★ 诊断（只在 LIFT_SEH_TRACE）：观察 feeder 执行期间 `fs:[0]` 的变化。
        {
            static const bool seh_watch = std::getenv("LIFT_SEH_TRACE") != nullptr;
            static std::uint32_t last_head = 0;
            static bool seeded = false;
            if (seh_watch && cpu.fs_base != 0 && cpu.mem != nullptr && cpu.mem->committed(cpu.fs_base, 4u)) {
                const std::uint32_t head = cpu.mem->rd32(cpu.fs_base);
                if (!seeded) {
                    last_head = head;
                    seeded = true;
                } else if (head != last_head) {
                    std::fprintf(stderr,
                                 "[seh] feeder 的 fs:[0]：0x%08X -> 0x%08X（feeder eip=0x%08X，"
                                 "fs_base=0x%08X）\n",
                                 last_head, head, cpu.eip, cpu.fs_base);
                    std::fflush(stderr);
                    last_head = head;
                }
            }
        }
        // 运行期新增的 COM/DS vtable stub：第一次落到它时补进私有 cache。
        if (page != 0 && cpu.eip >= page && cpu.eip < page + slots * 4u) {
            bool missing = false;
            {
                std::lock_guard<std::mutex> lock(mu_);
                missing = cache_->peek(cpu.eip) == nullptr;
            }
            if (missing) {
                const std::uint32_t id = cpu.shims->idForStub(cpu.eip);
                if (id != 0) {
                    std::lock_guard<std::mutex> lock(mu_);
                    cache_->installShim(cpu.eip, id);
                }
            }
        }
        Block* b = nullptr;
        {
            std::lock_guard<std::mutex> lock(mu_);
            b = cache_->get(cpu.eip);
        }
        if (b == nullptr) {
            if (err) {
                std::lock_guard<std::mutex> lock(mu_);
                *err = cache_->lastError();
            }
            return false;
        }
        if (b->is_shim) {
            if (!cpu.shims->invokeById(cpu, b->shim_id)) {
                if (err) *err = "shim 块指向不存在的 id";
                return false;
            }
            continue;
        }
        for (const Insn& in : b->insns) {
            const bool control = opIsControl(in.op);
            cpu.eip = in.ea;
            if (!control) cpu.eip = in.ea + in.length;
            if (!execInsn(cpu, in)) {
                if (err) *err = cpu.stop_why ? cpu.stop_why : "指令执行失败";
                return false;
            }
            ++cpu.insns;
            if (control) break;
        }
    }
}

}  // namespace session
}  // namespace lift
