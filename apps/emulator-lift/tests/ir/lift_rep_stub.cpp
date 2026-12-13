// M45-2 lifted fixture 的缺工具链替身：CMake 在缺 clang/node 时链接本文件。
// 只提供 `g_401000` 符号让链接通过；`proto_rep_lifted.cpp` 不定义 `LIFT_REP_LIFTED`
// ⇒ 测试体 `LIFT_SKIP(77)`，不会调用到这里。
#include <cstdint>

#include "aot/guest_state.h"

extern "C" lift::proto::GuestRet g_401000(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}
