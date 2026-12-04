// emulator-lift · `BlockCache` 的实现（S1a：从 `runtime/x86.cpp` 拆出）
//
// ★ 为什么在这里：块缓存**只服务解释器**（`Machine::run` 的执行循环 + 解释器音频 feeder）。
//   产品的 AOT 臂按设计没有它（`cpu.cache == nullptr`）⇒ 实现放在 `lift-interp`，
//   产品的 `core` 只经 `runtime/x86.h` 的 `BlockCacheHooks` 函数指针使用它。
//   ⛔ 不要把它挪回 `core`：那会让 `core` 反向依赖 `lift-interp`（架构 §2）。
// ★ 语义逐字节不变：本文件是从 `x86.cpp` 原样搬过来的，唯一的改动是**位置**。
#include "runtime/x86.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "runtime/decode.h"
#include "runtime/memory.h"

namespace lift {

Block* BlockCache::get(std::uint32_t ea) {
    // ★ 上次执行期间 guest 写过已解码的代码页：在这里（当前块已经执行完、回到 dispatcher）
    //   才真正丢块，避免执行循环拿着被 free 的 `Block*`。
    if (stale_) dropBlocks();
    // ★ shim 块先查：它**不参与 SMC 失效**（见 x86.h 的两张表）。⛔ 顺序不能反 ——
    //   一旦走下面的解码路径，就会把桩页字节当指令解出来。
    if (const auto sit = shim_blocks_.find(ea); sit != shim_blocks_.end()) {
        ++hits_;
        return sit->second.get();
    }
    const auto it = blocks_.find(ea);
    if (it != blocks_.end()) {
        ++hits_;
        return it->second.get();
    }
    ++misses_;
    auto block = std::make_unique<Block>();
    std::string why;
    if (!dec_->decodeBlock(*mem_, ea, block.get(), &why)) {
        last_error_ea_ = ea;
        std::snprintf(last_error_, sizeof(last_error_), "%s", why.c_str());
        return nullptr;
    }
    insn_count_ += block->insns.size();
    // ★ 记下这个块覆盖的 guest 页（SMC 失效用；跨页指令两端都记）
    for (const Insn& in : block->insns) {
        markCodePage(in.ea / GuestMemory::kPage);
        markCodePage((in.ea + static_cast<std::uint32_t>(in.length) - 1u) / GuestMemory::kPage);
    }
    Block* raw = block.get();
    blocks_.emplace(ea, std::move(block));
    return raw;
}

Block* BlockCache::installShim(std::uint32_t ea, std::uint32_t shim_id) {
    if (const auto it = shim_blocks_.find(ea); it != shim_blocks_.end()) return it->second.get();
    // ★ 同一个 EA 上如果已经躺着一条**解出来的 guest 块**（桩页字节被当代码解过：SMC 缺陷的后遗症，
    //   或调用方先执行到桩地址再登记），必须换掉它。否则 dispatcher 会把桩当 guest 代码跑，
    //   而这张 guest 块还会被 SMC 反复丢掉。"这个 EA 是 shim"以 installShim 为准。
    blocks_.erase(ea);
    auto block = std::make_unique<Block>();
    block->ea = ea;
    block->is_shim = true;
    block->shim_id = shim_id;
    block->terminated = true;
    Block* raw = block.get();
    shim_blocks_.emplace(ea, std::move(block));
    return raw;
}

Block* BlockCache::peek(std::uint32_t ea) const {
    if (const auto sit = shim_blocks_.find(ea); sit != shim_blocks_.end()) return sit->second.get();
    const auto it = blocks_.find(ea);
    return it == blocks_.end() ? nullptr : it->second.get();
}

void BlockCache::clear() {
    // ★ 这是**显式全清**（夹具换一段机器码时用），不是 SMC 失效 ⇒ shim 块也一起清。
    //   SMC 走的是 dropBlocks()：只清 guest 指令块。
    dropBlocks();
    shim_blocks_.clear();
    insn_count_ = 0;
    hits_ = 0;
    misses_ = 0;
}

void BlockCache::dropBlocks() {
    // ★ 只清 **guest 指令块**。⛔ 这里曾经是 `blocks_.clear()` —— 当 shim 块与 guest 块混在一张表里时，
    //   guest 写一个已解码的代码页就会把 shim 块一起丢掉；随后 `call 桩地址` 找不到 shim 记录，
    //   解码器去解桩页字节 ⇒ decode-error（看着像"解码器不认识这条指令"）或静默把数据当代码跑。
    blocks_.clear();
    // 位图保留分配（避免每次 clear 重新分配 128 KiB）；内容清零即可
    if (!code_page_bits_.empty()) code_page_bits_.assign(code_page_bits_.size(), 0);
    stale_ = false;
}

void BlockCache::markCodePage(std::uint32_t page) {
    if (code_page_bits_.empty()) {
        constexpr std::uint64_t kPages = GuestMemory::kSpace / GuestMemory::kPage;
        code_page_bits_.assign(static_cast<std::size_t>((kPages + 63u) / 64u), 0);
    }
    const std::size_t word = page / 64u;
    if (word < code_page_bits_.size()) code_page_bits_[word] |= (1ull << (page % 64u));
}

bool BlockCache::codePageMarked(std::uint32_t page) const {
    const std::size_t word = page / 64u;
    if (word >= code_page_bits_.size()) return false;
    return ((code_page_bits_[word] >> (page % 64u)) & 1u) != 0;
}

void BlockCache::noteWrite(std::uint32_t ea, std::size_t n) {
    if (n == 0 || code_page_bits_.empty()) return;
    const std::uint64_t first = static_cast<std::uint64_t>(ea) + n - 1u;
    if (first >= GuestMemory::kSpace) return;  // 越界写由内存层 fault，这里不处理
    const std::uint32_t p0 = ea / GuestMemory::kPage;
    const std::uint32_t p1 = static_cast<std::uint32_t>(first / GuestMemory::kPage);
    for (std::uint32_t p = p0; p <= p1; ++p) {
        if (codePageMarked(p)) {
            // ⛔ 不能当场 dropBlocks：当前块还在 `machine.cpp` 的 for 里执行（会拿到悬垂指针）。
            //   置脏，由下一次 `get()` 在 dispatcher 边界清。
            stale_ = true;
            return;
        }
    }
}

namespace {

Block* peekThunk(void* self, std::uint32_t ea) {
    return static_cast<BlockCache*>(self)->peek(ea);
}
Block* installShimThunk(void* self, std::uint32_t ea, std::uint32_t shim_id) {
    return static_cast<BlockCache*>(self)->installShim(ea, shim_id);
}
void noteWriteThunk(void* self, std::uint32_t ea, std::size_t n) {
    static_cast<BlockCache*>(self)->noteWrite(ea, n);
}

}  // namespace

const BlockCacheHooks* blockCacheHooks() {
    static const BlockCacheHooks kHooks{&peekThunk, &installShimThunk, &noteWriteThunk};
    return &kHooks;
}

}  // namespace lift
