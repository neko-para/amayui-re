// emulator-lift · S4IC / LZSS 解压（纯函数，算法见 `runtime/lzss.h` 的头注）
//
// ★ 逐字迁自被删除的 native override 里的纯解码核（2026-12-04 搬出）。
//   ⛔ 这里**不**带任何按 EA 拦截的宿主实现 / `X86` / `GuestMemory` / EA 表。
#include "runtime/lzss.h"

#include <cstring>

namespace lift {
// sub_436A80：S4IC / LZSS 解压（this 持有 4096 B 环形字典；a4[0]=输出大小，a4[2]=压缩大小）。
// 算法逐字照 .lst / .c：N=4096、F=18、初始 r=4078、length=low_nibble+3。
bool lzssDecode(const std::uint8_t* src, std::uint32_t comp_size, std::uint8_t* dst, std::uint32_t out_size,
                std::uint8_t ring[4096]) {
    if (src == nullptr || dst == nullptr || ring == nullptr) return false;
    if (out_size == 0) return true;
    if (comp_size == out_size) {
        std::memcpy(dst, src, out_size);
        return true;
    }
    if (comp_size == 0) return false;
    std::memset(ring, 0, 4096);
    const std::uint8_t* in = src;
    const std::uint8_t* in_end = src + comp_size;
    std::uint8_t* out = dst;
    std::uint8_t* out_end = dst + out_size;
    std::uint32_t bits = 0;
    std::uint32_t r = 4078;
    while (out < out_end) {
        bits >>= 1;
        if ((bits & 0x100u) == 0) {
            if (in >= in_end) break;
            bits = static_cast<std::uint32_t>(*in++) | 0xFF00u;
        }
        if ((bits & 1u) != 0) {
            if (in >= in_end) break;
            const std::uint8_t v = *in++;
            *out++ = v;
            ring[r] = v;
            r = (r + 1u) & 0xFFFu;
        } else {
            if (in + 1 >= in_end) break;
            const std::uint8_t lo = *in++;
            const std::uint8_t hi = *in++;
            const std::uint32_t offset = (static_cast<std::uint32_t>(hi & 0xF0u) << 4) | lo;
            const std::uint32_t count = (hi & 0x0Fu) + 3u;
            for (std::uint32_t i = 0; i < count && out < out_end; ++i) {
                const std::uint8_t v = ring[(offset + i) & 0xFFFu];
                *out++ = v;
                ring[r] = v;
                r = (r + 1u) & 0xFFFu;
            }
        }
    }
    // ★ 结尾判据（REQ-01M77CMJGJ9EJVNPFS2TKMMHD1）：循环只有两个出口 ——
    //   `out == out_end`（正常填满）或 `break`（输入提前耗尽）。后者意味着"压缩流被截断 /
    //   comp_size 给错" ⇒ **必须返回 false**，⛔ 不许把失败折叠成"成功"（也不许把剩余缓冲区填 0 再返回 true）。
    return out == out_end;
}

}  // namespace lift
