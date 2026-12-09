// emulator-lift · GetMessageA + 宿主事件源（P3；pure）
//
// 判据（红了意味着什么）：
//   ① 未安装事件源 ⇒ `WindowManager::get` 仍是旧的"空队列返回 false"；
//   ② 安装假事件源后，guest 的 `GetMessageA` 不再 abort；事件源依次注入
//      WM_KEYDOWN / WM_MOUSEMOVE / WM_CLOSE，guest 按顺序收到；最后 postQuit ⇒ GetMessageA 返回 0。
//   ③ WM_KEYDOWN/UP 与 `GetAsyncKeyState` 共用 WindowManager 的影子键状态（⛔ 两套状态）。
//   ④ 关窗消息的 hwnd = primaryWindow()（本作单窗口）。
// ★ 执行面（P0b 2B-8）：`BareFixture` 直调（`invoke()` 把参数铺到 guest 栈上再调 shim）；
//   ⛔ 不生成、不执行任何 guest 字节。原来"连调 GetMessageA ×4 + GetAsyncKeyState"的合成小程序
//   逐句换成直调；返回值照旧写回同一批 guest 槽，断言不变。
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "check.h"
#include "fake_x86.h"
#include "win32-obj/host_window.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kMsgBase = 0x00402000u;
constexpr std::uint32_t kResBase = 0x00403000u;

}  // namespace

int main() {
    using namespace lift_test;
    lift_fixture::Bare fx;
    g_current_case = "setup";
    LIFT_CHECK(fx.ok);
    if (!fx.ok) return lift_test::finish("window-events");
    lift::registerUser32WindowShims(fx.shims);

    std::vector<std::uint8_t> zeros(28u * 3u, 0u);
    LIFT_CHECK(fx.placeData(kMsgBase, zeros.data(), zeros.size()));
    LIFT_CHECK(fx.placeData(kResBase, zeros.data(), 20u));

    lift::WindowManager* wm = fx.cpu.windows;
    LIFT_CHECK(wm != nullptr);
    if (wm == nullptr) return lift_test::finish("window-events");
    const std::uint32_t hwnd = wm->createWindow("WindowEvents", 0x10000000u, 0, 0, 0, 1280, 720, 0);
    LIFT_CHECK_EQ_U32(wm->primaryWindow(), hwnd);

    std::deque<lift::WinMessage> seq;
    lift::WinMessage key;
    key.hwnd = hwnd;
    key.message = 0x0100u;  // WM_KEYDOWN
    key.wparam = 0x41u;     // 'A'
    key.lparam = 0x001E0001u;
    seq.push_back(key);
    lift::WinMessage move;
    move.hwnd = hwnd;
    move.message = 0x0200u;  // WM_MOUSEMOVE
    move.lparam = (360u << 16) | 640u;
    seq.push_back(move);
    lift::WinMessage close;
    close.hwnd = hwnd;
    close.message = 0x0010u;  // WM_CLOSE
    seq.push_back(close);

    std::size_t pumped = 0;
    wm->setHostEventPump([&](lift::X86&, std::uint32_t /*wait_ms*/) {
        if (pumped < seq.size()) {
            wm->post(seq[pumped++]);
        } else {
            wm->postQuit(0);
        }
    });
    LIFT_CHECK(wm->hasHostEventPump());

    // ③ 影子键状态：WM_KEYDOWN 的设置端与 GetAsyncKeyState 的读取端必须同源。
    wm->setKeyDown(0x41u, true);
    LIFT_CHECK(wm->keyDown(0x41u));

    // 原来的合成小程序：4 次 `GetMessageA(&msg[i], 0, 0, 0)` + `GetAsyncKeyState('A')`。
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t ret = fx.invoke(
            "user32", "GetMessageA",
            {kMsgBase + static_cast<std::uint32_t>(i) * 28u, 0u, 0u, 0u});
        fx.mem.wr32(kResBase + static_cast<std::uint32_t>(i) * 4u, ret);
    }
    fx.mem.wr32(kResBase + 16u, fx.invoke("user32", "GetAsyncKeyState", {0x41u}));

    g_current_case = "run";
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kResBase + 0u), 1u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kResBase + 4u), 1u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kResBase + 8u), 1u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kResBase + 12u), 0u);  // WM_QUIT ⇒ GetMessageA 返回 0
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kResBase + 16u), 0x8000u);  // GetAsyncKeyState('A') = 按下

    g_current_case = "messages";
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 0u + 0u), hwnd);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 0u + 4u), 0x0100u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 0u + 8u), 0x41u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 28u + 4u), 0x0200u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 28u + 12u), (360u << 16) | 640u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kMsgBase + 56u + 4u), 0x0010u);  // WM_CLOSE
    LIFT_CHECK_EQ_U32(pumped, seq.size());
    wm->clearKeys();
    LIFT_CHECK(!wm->keyDown(0x41u));

    // ① 未安装事件源：get 保持旧语义（false；调用方仍可 abort）。
    lift::WindowManager plain;
    lift::WinMessage out;
    LIFT_CHECK(!plain.get(fx.cpu, &out));
    LIFT_CHECK(!plain.hasHostEventPump());

    return lift_test::finish("window-events");
}
