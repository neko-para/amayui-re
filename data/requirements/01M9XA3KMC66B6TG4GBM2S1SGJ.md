# U2 · font EnumFontFamiliesExA 同步迁移（0x45EAC0 之后）

- id: REQ-01M9XA3KMC66B6TG4GBM2S1SGJ
- type: req
- status: done
- parent: REQ-01M9SD822EK0PFE2X08YWET57S
- verify: apps/emulator-lift/tests/CMakeLists.txt#sync-call
- tags: [emulator-lift, aot, callback]

## 收什么

把 font `EnumFontFamiliesExA` 的宿主→guest 回调生产者从旧 resume 路迁到同步调用（`@lift_call_guest_sync`），作为 `REQ-01M9SD822EK0PFE2X08YWET57S` 的一处。实现（2026-12-16，提交 `cc196e82`）：`src/win32-shim/gdi32_font.cpp` 在保留入口早退后探测哨兵；取得哨兵 ⇒ 宿主 `for` 循环逐条 `callGuestSync(cpu, "EnumFontFamiliesExA", proc, sentinel, {lf,tm,4,lparam}, 4)`；取不到哨兵 ⇒ 原旧 `GuestCallStack` fallback。依赖 U1 已把 `0x45EAC0` 变成 D 入口（`3e2f3ef7`）。

## 判据 / 读数

- ON/split=8 生成不变：`specialized=1003 skipped=329`、`skip 0x45EAC0` 0 条、`le_hit_45EAC0` kind 0；`0x45F6C0` 仍 S5 skip（`0x45F767`，调用点在 U 体，未动壳清单）。
- boot-240：exit 0 / stop `00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0 / shim-shell-esp-bad 0 / **`sync-call=18/18/0`**（U1 基线 2 + 16 font）；无 `[sync-call] ⛔`。
- SAVE10：exit 0 / survived / plugin-exit @ `00498AE4` / **`sync-call=60/60/0`**（44 + 16）/ raise 0 / 无 loud stop。
- 测试：`tests/sync_call.cpp` 新增 4 个 font 用例（complete / EAX=0 stop / sync Stop / post-sentinel Unavailable），红→绿（旧路下 3 项 fail + Unavailable 走旧 abort）；`sync-call` 322 checks 0 fail；`gdi` OFF fallback 仍绿；相关 CTest 2/2。
- 未改：`shimShellMigrated` / `kTakeControlImports` 功能清单、roots/closure/selection、`callGuestSync` ABI、`core/guest_call.*`、`core/shims.*`、`user32_window.cpp`、CMake / mutation。`lift_iat.h` / `tests/gdi.cpp` 仅注释。
- 工作稿：`docs/03-emulator/v13/u2-font/`。

## 未做 / 已接受差异

- 已接受：非 Normal（Stop/Seh/Redirect/Bail/Unavailable）不 free lf/tm；Stop 现场差异（take_control=false 弹 24 B / 写 ret_ea）；caller-ECX 差异（旧路恢复 caller ECX，新路保留回调最终 ECX；当前路径不可观察）。
- 未覆盖：`Normal && !cpu.running` 防御分支无独立用例；强 seam + sentinel==0 fallback 未测；font 专用 Seh/Redirect/Bail 未单测；嵌套 / 重入 / 真实 SEH 未验证。
