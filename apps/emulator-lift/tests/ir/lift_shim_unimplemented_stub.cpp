// C2-S5 B6 lifted fixture 的缺工具链替身：CMake 在缺 clang/node 时链接本文件。
// 只提供 7 个 `@g_*` 符号让链接通过；`proto_shim_unimplemented.cpp` 不定义
// `LIFT_SHIM_UNIMPLEMENTED_LIFTED` ⇒ 测试体 `LIFT_SKIP(77)`，不会调用到这里。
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
extern "C" lift::proto::GuestRet g_401500(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}
extern "C" lift::proto::GuestRet g_401600(void*, void*, std::uint32_t) {
    return lift::proto::GuestRet{0u, 0u};
}
