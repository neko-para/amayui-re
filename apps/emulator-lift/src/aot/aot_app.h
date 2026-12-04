// emulator-lift · AOT 臂的**可复用入口**（CLI / GUI 共用同一份 core）
//
// ★ 形状（父级裁决 2026-12-02）：`aot_main.cpp` 只剩 `main()`；本头的 `runApp()` 是
//   "解析 → 分层 → 装配 → run → 退出码"的整段。GUI target 调同一个 `runApp()`，只是传
//   `require_game_dir=true` + `hooks`（配置载入 / 缺省 / 单窗口配置界面 / 写回只在 hooks 里）。
// ★ **CLI target 不读配置、不弹窗、不做 appdata 缺省**：那些只经 `AppOptions::hooks` 生效；
//   `hooks == nullptr` ⇒ 行为与今天的 CLI 逐字节相同。
#pragma once

#include <string>
#include <vector>

#include "aot/app_config.h"
#include "aot/app_plugin.h"

// ★ A2（2026-12-04 裁决）：重 LTO 部分收在 `emulator-lift-aot-core` DLL 里（8 份 AOT IR + app +
//   runtime 只链一次），`emulator-lift-aot` / `emulator-lift-gui` 变薄壳。
//   **导出面只有 `runApp`**：壳只导入这一个符号（+ CRT / SDL），⛔ 不要顺手导出别的。
//   · `LIFT_CORE_EXPORTS` 由**编译 `runApp` 定义**的那个 target（`emulator-lift-app`，见
//     CMakeLists 的 A2 块）定义（PRIVATE）⇒ 定义处是 `dllexport`；
//     ⚠ 不是"给 DLL target 加一个定义"就行：DLL 没有自己的 TU（只有 8 份生成物 + 静态库），
//       `__declspec(dllexport)` 是**编译期**属性，必须落在编 `aot_app.cpp` 的那一档上。
//   · `LIFT_CORE_IMPORT` 是 DLL target 的 INTERFACE 定义 ⇒ 两个壳自动拿到 `dllimport`
//     （⛔ 不在壳里手写，那样一旦壳与 DLL 的 `LIFT_CORE_*` 定义漂了，链接期才报错）；
//   · 其它平台 = `visibility("default")`（`-fvisibility=hidden` 时才需要；符号名不变）。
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

namespace lift::aot {

// GUI-only 的解析结果（`--config` / `--no-ui` 只在 GUI target 接受；CLI 上仍是未知参数 exit 2）。
struct AppGuiOptions {
    bool no_ui = false;
    bool config_set = false;
    std::string config_path;
};

// `runApp` 在**分层之后、GPU bring-up 之前**交给 GUI 的输入/输出。
struct AppPreflightInput {
    std::string exe_dir;    // `argv[0]` 的目录（含结尾分隔符；可能为空）
    std::string dist_root;  // 发行根（win = exe 目录；mac `.app/Contents/MacOS` ⇒ `.app` 的父目录）
    bool app_bundle = false;
    AppGuiOptions gui;
    // 分层后的生效值（CLI > env > config > 内置；GUI 缺省已填入 present=window / audio=sdl+sound）
    std::string game_dir;
    std::string appdata_dir;
    // 生效值的**来源**（写回时只写配置/对话框选出来的值，⛔ 不把 CLI/env 覆盖写进文件）。
    bool game_dir_from_override = false;  // CLI --game-dir 或 AMAYUI_GAME_DIR/AMAYUI_INSTALL
    bool appdata_from_override = false;   // CLI --appdata
    // 载入的配置（写回时以此为基础）
    AppConfig config;
    // ★ C2：插件清单 + 用户目录的**静态视图**（不装载、不执行）。由 `aot_app` 在 preflight 之前
    //   用 C1b 的 `loadPluginCatalog` / `scanUserPlugins` 填好；UI 只显示 / 切换。
    std::vector<AppPluginEntry> plugins;
    // 非空 ⇒ 发行包不完整 / 清单坏 / 缺件 / sha 不符（已由 `formatPluginIndexError` 格式化）。
    // preflight 只报错并失败（GUI 弹框 / `--no-ui` 只 stderr），⛔ 不再在 preflight 之前 exit。
    std::string plugins_fatal;
    // 可选一行（开发构建："没有发行插件清单 ⇒ 不自动装载"），给"没有插件"框用。
    std::string plugins_note;
};

struct AppPreflightResult {
    std::string game_dir;
    std::string appdata_dir;
    // ★ C2：最终启停表；preflight 顶部**无条件**从 `in.config` 抄入（`--no-ui` 也照此回传），
    //   界面里每次成功切换再同步。`aot_app` 在 preflight 之后、`collectPluginPaths` 之前写回
    //   `app_config` —— 这是"本次启动生效"的唯一接点。
    std::vector<std::string> plugins_disabled;
    std::vector<std::string> plugins_user_enabled;
};

// GUI 侧的配置/界面钩子。**只有** GUI target 会提供；CLI 传 nullptr。
class AppHooks {
public:
    virtual ~AppHooks() = default;
    virtual bool gui() const { return true; }

    // 在 `--help` 之后、env / seed 分层之前调用：发现/载入配置（严格校验）。
    // 失败 ⇒ 返回 false（hooks 自己打印 / 弹窗）；`runApp` 直接 exit 2。
    virtual bool loadConfig(const AppGuiOptions& gui, const std::string& exe_dir,
                            const std::string& dist_root, AppConfig* config, AppError* err) = 0;

    // 在分层之后、字体/GPU/`AotHost` 之前调用：appdata 缺省、game_dir 选择、包完整性、写回。
    // 失败 ⇒ 返回 false；`runApp` 直接 exit 2。
    virtual bool preflight(const AppPreflightInput& in, AppPreflightResult* out, AppError* err) = 0;
};

struct AppOptions {
    // GUI target = true：缺/无效 game_dir ⇒ exit 2（在 GPU bring-up 之前）。
    // CLI 保持 false（今天的 abort 链 / 行为一个字节不变）。
    bool require_game_dir = false;
    // dev 构建的硬编码安装树探测（`E:\Games\Eushully\天結`）：**只由 CLI target 传入**。
    // 发行版（GUI）传空 ⇒ ⛔ 发行版不猜路径。
    std::string dev_game_dir_probe;
    // GUI 的配置/界面钩子（CLI = nullptr）。
    AppHooks* hooks = nullptr;
};

// 进程入口：`main()` 只做 `return lift::aot::runApp(argc, argv);` 或（GUI）带 options。
// ★ core DLL 是**唯一形状**（2026-12-04 裁决）：它由 `emulator-lift-aot-core`
//   （SHARED，产物 `emulator-lift-aot-core.dll` / `.dylib` / `.so`）定义 / 导出，两个壳只**导入**
//   这一个符号；⛔ 没有"链进 exe 的 OFF 形状"了（`LIFT_AOT_CORE_DLL` 选项已删除）。
LIFT_CORE_API int runApp(int argc, char** argv, const AppOptions& options = {});

}  // namespace lift::aot
