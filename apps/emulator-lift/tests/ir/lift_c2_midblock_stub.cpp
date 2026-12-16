// C2-2 lifted fixture 的缺工具链替身：CMake 在缺 clang/node 时链接本文件。
// 只提供 `g_401000` / `g_401100` / `g_401200` / `g_401300` / `g_401400` / `g_401600` / `g_401700` 符号让链接通过；
// `proto_c2_midblock_lifted.cpp` 不定义 `LIFT_C2_MIDBLOCK_LIFTED` ⇒ 测试体 `LIFT_SKIP(77)`，不会调用到这里。
#include <cstdint>

#include "aot/guest_state.h"

extern "C" lift::proto::GuestRet g_401000(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401100(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401200(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401300(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401400(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401600(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}

extern "C" lift::proto::GuestRet g_401700(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}
