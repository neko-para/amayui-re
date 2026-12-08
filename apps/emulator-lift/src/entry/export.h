// emulator-lift · 产品 DLL（`emulator-lift-aot-core`）的导出宏（S1a）
//
// ★ 形状（架构 §2 / §4）：`LIFT_CORE_EXPORTS` **只**加在编 `entry`（`runApp` + 配置 API）的
//   那一档；DLL 的 INTERFACE 定义 `LIFT_CORE_IMPORT` ⇒ 两个壳自动拿到 `dllimport`。
//   ⛔ 不要给 DLL target 本身加 `LIFT_CORE_EXPORTS`：DLL 没有自己的 TU，`__declspec(dllexport)`
//     是**编译期**属性，必须落在编那个符号的 TU 所继承到的定义上。
// ★ 为什么单独一个头：`aot_app.h`（`runApp`）与 `app_config.h`（配置 API）都要用同一个宏；
//   把宏挪到这里可以避免"配置 API 只在 aot_app.h 里可见"的隐式耦合。
#pragma once

#if defined(_WIN32)
#if defined(LIFT_CORE_EXPORTS)
#define LIFT_CORE_API __declspec(dllexport)
#elif defined(LIFT_CORE_IMPORT)
#define LIFT_CORE_API __declspec(dllimport)
#else
#define LIFT_CORE_API
#endif
#else
#define LIFT_CORE_API __attribute__((visibility("default")))
#endif
