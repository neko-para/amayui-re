// amayui-cli · 入口 / CLI（Shape A）
//
// ★ 本文件是**新的** main：⛔ 不 include `machine.h`、⛔ 不实例化 `Machine`、⛔ 不调用
//   `Machine::run` / `BlockCache::get`（`Machine` / `BlockCache` 已随批次 4 —— 2026-12-10 —— 删除；
//   这条禁令现在的意思是"⛔ 不要把解释器执行路径装回来"）。它只做四件事：
//     ① 定位执行源（**照已退役解释器臂 `main.cpp` 的默认 / 环境变量口径**，⛔ 不自己编路径）；
//     ② 调 `AotHost` 做平台 bring-up（映射 PE、建 guest 栈 / 堆 / TEB、装配宿主服务、注册并 bind shim）；
//        —— 其中 `loadImage` **先核对构建期 pin**（D1：sha256 + entry），不一致 ⇒ 打印两个哈希 + exit 2；
//     ③ 调 `AotHost::run` 跑到停机判据（`--max-frames` / ·`--max-insns` / ·`--until` / 停因）；
//        ·= 只在 `LIFT_DEV_CONTROL=ON` 的构建里存在（记录项 4；OFF 档是**未知参数** + exit 2，
//        `--help` 里也不出现）。产品口径的停机面只有 `--max-frames` / `--time-limit` / guest 自己退出。
//     ④ 打印读数与运行摘要，按 `ok()` 给退出码（0 / 2，与解释器臂同一口径）。
//
// ★ 为什么执行源要跟解释器臂同一套解析：读数（base / entry / 节表 / 导入数）必须与
//   `emulator-lift` 报的是**同一份字节**，否则两边对不上时无法判断"是 lift 的问题还是喂了别的 exe"。
// ★ `getenv` 在 MSVC 口径里是 deprecated 警告（不是问题）；与已退役解释器臂 `main.cpp` 同一条处置。
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aot/aot_dispatch.h"
#include "aot/guest_state.h"  // P2a 单函数原型的读数（`protoDabiStats`；默认构建恒 0）
#include "aot/lift_abi.h"    // ★ S4a：同步调用接缝的启动探针（`guestSyncAvailable`）
#include "entry/run_app.h"
#include "entry/app_paths.h"
#include "entry/cli_config.h"  // `--cli-config [path]`：CLI 的 JSON 参数预设（CLI-only）
#include "aot/aot_host.h"
#include "plugin/plugin_host.h"      // C2a：QJS 插件（--plugin，可重复；一个 context + N 个自注册 module）
#include "plugin/plugin_index.h"     // 随包清单 / 用户脚本目录 / plugins.disabled 的纯决策（GUI 自动装载）
#include "plugin/plugin_search.h"    // S1：`--plugin <id|path>` 的**纯**解析器（id 只查两个白名单根）
#include "host/bundle_manifest.h"  // 发行 bundle 清单（`<bundle>/manifest.json`）缺件硬错
#include "win32-obj/capability.h"      // ★ 能力面（`caps=` 的**唯一真源**：与 hello 同一张表）
#if LIFT_DEV_CONTROL
#include "win32-obj/control.h"          // 控制层端点（`--control-root`；PIMPL，⛔ 不含 beast / nlohmann）
#endif
#include "core/lift_dev_control.h"  // `LIFT_DEV_CONTROL`：dev 命令面的编译期开关（记录项 4）
#include "entry/experience_lock.h"  // `--user-run`：机器级体验锁（header-only；⛔ 不加 CMake 源文件）
#include "core/guest_exit.h"       // guest 退出码 → 宿主退出码（与解释器臂**同一份**映射；纯头）
#include "host/font.h"             // `--baseline-lift` / `--baseline-lift-by-size`（任何 FontEngine 之前）
#include "host/age_insn_profile.h"  // `--age-profile`：逐 AGE 脚本指令 profile（缺省关）
#include "host/host_cursor.h"      // `--cursor-warp` 的平台闸门（与解释器臂同一条判据）
#include "core/host_encoding.h"
#if LIFT_DEV_CONTROL
#include "win32-obj/control_input.h"     // 控制层 `click` / `move` 的立即队列（guest 读点上施加）
#endif
#include "core/log.h"              // `--log-level`（缺省 warn；AOT 臂过去没有这个开关）
#include "core/lift_instrument.h"  // `LIFT_INSTRUMENT=OFF` 档的 `--profile` 响亮拒绝 / 读数口径
#include "core/memory.h"           // guest fault 的文本钩子（LIFT_FAULT_DUMP 等）
#include "entry/present_flags.h"    // `--cursor-warp` / `--sound` 的**唯一**一份判据 + 文案
#include "win32-obj/present_sdl.h"
#include "core/vfs.h"  // openHostFileUtf8（Windows 的 UTF-8 路径）
#include "host/window_scale.h"  // `--scale <auto|数值>` 的**唯一**一份口径（尺寸 / DPI / readout 文案）

namespace {
// ★ 路径纯函数只有一份（`aot/app_paths.h`）：本文件与 GUI / 配置载入共用同一套口径。
using lift::aot::exeDirOf;
using lift::aot::hostFileExists;
using lift::aot::isAbsoluteHostPath;
using lift::aot::joinHostPath;
using lift::aot::lexicalHostPath;

std::string envOr(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// ---------------------------------------------------------------------------------------
// `--overlay-index` 的**缺省查找**（C：用户口径 2026-11-28）
//
//   优先级（第一个**存在 `manifest.json`** 的目录胜出）：
//     ① 显式 `--overlay-index <dir>`（最高；原样用，缺清单由 `attachPatchIndex` 报）
//     ② 编译期根 `LIFT_ADV_OVERLAY_DIR`（CMake 注入 `${CMAKE_CURRENT_SOURCE_DIR}/../../dist/adv-overlay`）
//     ③ `<exeDir>/../../../dist/adv-overlay`（开发树：out → <repo>/dist）
//     ④ `<exeDir>/../../dist/adv-overlay`
//     ⑤ `<exeDir>/../dist/adv-overlay`
//     ⑥ `<exeDir>/dist/adv-overlay`
//     ⑦ `<exeDir>/scripts/plugins/adv-overlay`（将来随包时的布局）
//
//   ⛔ 不查 cwd（"从哪跑就接哪个索引"是隐变量）、⛔ 不猜用户 appdata；
//   ⛔ 不改 `--plugin <id|path>` 的解析（那是 `plugin/plugin_search.cpp` 的事）。
//   全都没有 ⇒ 不 attach（插件侧 `ctx.patch.available=false`）+ 一行 reason，⛔ 不 exit。
// ---------------------------------------------------------------------------------------
// 目录里有没有索引清单（"这是不是一份 ADV 索引目录"的**唯一**判据）。
bool hasOverlayManifest(const std::string& dir) {
    return !dir.empty() && hostFileExists(joinHostPath(dir, "manifest.json"));
}

// 输入驱动（`ControlInput` / 插件 `IntentExecutor`）的**帧线**：`presenter.frameCount()` = 已完成
// guest 回调数（`present.cpp` 在 `++frame_count_` 同一刻 +1）。
// ★ 两个驱动**同一个计数源**（拉取，不再向 presenter 推事件）—— ⛔ 不另建第二份帧账、
//   ⛔ 不按插件/场景特判。
std::uint64_t presentFrameCount(void* ctx) {
    auto* host = static_cast<lift::aot::AotHost*>(ctx);
    return host != nullptr ? host->presenter().frameCount() : 0;
}

// ★ GUI 是**产品**，不是开发工具（父级裁决 2026-12-05）：参数面只有三个
//   （`--user-run` / `--appdata` / `--game-dir`）+ `--help`；`--config` / `--no-ui` / `--present` /
//   `--audio` / `--plugin` / `--control-root` / 调试开关**一律** `未知参数` + exit 2。
//   ★ CLI 的 `--help` 逐字节不变 ⇒ 这里只替换 GUI 分支的实际输出，CLI 的 printf 参数少一个空串。
const char* const kGuiUsage =
    "amayui —— 天結いキャッスルマイスター（产品 GUI；诊断 / 调试请用 amayui-cli）\n"
    "  --user-run              标记「用户本人正在体验」：写机器级体验锁；杀进程前先看这里。\n"
    "  --appdata <path>        AppData 的宿主目录（缺省 = <distRoot>/AppData）\n"
    "  --game-dir <path>       游戏安装目录（含 AGE.EXE；缺省按 <distRoot>/amayui.json）\n";

// ★ `LIFT_WATCH` 的帮助行**只存在于 `LIFT_WATCH_BUILD=ON` 档**：OFF（产品 / 体验档缺省）里
//   `runApp` 连这个 env 都不读、`memory.*` 的解析器也不编 ⇒ 帮助里不出现。
#if LIFT_WATCH_BUILD
constexpr const char* kWatchHelp =
    "  LIFT_WATCH=<spec>        观察 guest / shim 写入（spec 见 docs/03-emulator/measurement.md）\n";
#else
constexpr const char* kWatchHelp = "";
#endif

void usage(bool gui) {
    if (gui) {
        std::printf("%s", kGuiUsage);
        return;
    }
    std::printf(
        "amayui-cli —— 执行构建期 lift 出来的 AGE.EXE 代码\n"
        "  --exe <path>            执行源 PE（缺省：env LIFT_AGE_EXE / AMAYUI_AGE_EXE → 仓库内入库件；\n"
        "                          须与构建期 pin 一致）\n"
        "  --game-dir <path>       guest 文件系统根（缺省 env AMAYUI_GAME_DIR / AMAYUI_INSTALL）\n"
        "  --bundle-dir <path>     汉化资源 bundle（缺省 <distRoot>/resources；相对路径按 distRoot；\n"
        "                         显式给定 ⇒ 要求清单 + 全部件完整，否则 exit 2）\n"
        "  --guest-root <path>     guest 眼里的安装根文本（缺省 E:\\Games\\Eushully\\天結）\n"
        "  --appdata <path>        AppData 的宿主目录（缺省 = 不用 AppData）\n"
        "  --vfs-cache-mb N        只读安装树内容缓存 MiB（缺省 256；0 = 关；需 --appdata）\n"
        "  --vfs-dir-index 0|1     安装树目录索引（缺省 1；需 --appdata）\n"
        "  --max-frames N          Present N 帧后停（缺省 0 = 不限）\n"
        "%s"  // dev control：`--max-insns` / `--until`（OFF 档整段是空串 ⇒ 帮助里不出现）
        "  --time-limit SEC        墙钟上限（缺省 0 = 不限）\n"
        "  --skip-logo             把 T_Command + 0x5EB5C 写 0（一次性；缺省关）\n"
        "  --audio off|sdl         音频后端（缺省 off）\n"
        "  --audio-dump <path>     把交付缓冲写成 WAV（缺省不写；与 --audio 档位无关）\n"
        "%s"
        "  --log-level <L>         日志级别：quiet|error|warn|info|debug|trace（缺省 warn）\n"
        "  --dump-frame <path>     每次 Present 导出 guest 后缓冲 BMP（{frame} = 4 位帧号）\n"
        "  --profile               采样式内部 profile（缺省关；需要 LIFT_INSTRUMENT=ON 的构建）\n"
        "  --profile-slow-frames <ms>  慢帧的 shim 分桶（缺省 0 = 关；必须与 --profile 同用）\n"
        "  --age-profile <path>    逐 AGE 脚本指令（脚本 opcode，不是 x86 / shim）profile：每帧逐\n"
        "                          (脚本, opcode) 的 count / total_ns / avg_ns / max_ns 写 CSV\n"
        "                          （缺省关；需 LIFT_INSTRUMENT=ON 的构建）\n"
        "  --age-profile-min-frame-ms <ms>  只落 wall_ms ≥ 该值的帧（缺省 0 = 全部；计数仍精确；\n"
        "                          必须与 --age-profile 同用）\n"
        "  --frame-log             每次 Present 打一行帧号（逐帧整帧 hash 已删）"
        "（缺省关；需要 LIFT_INSTRUMENT=ON 的构建）\n"
        "  --region-log            启动 readout 末尾追加 guest 区域表（缺省关；需 --log-level info）\n"
        "  --no-clipboard          不把 profile_end 的结论文本写系统剪贴板（测试 / A/B 用）\n"
        "  --user-run              标记「用户本人正在体验」：写机器级体验锁；杀进程前先看这里。\n"
        "                          同时把 host fault 交给系统写崩溃报告（.ips；缺省关，见 memory.h）\n"
        "  --cli-config [path]     从 JSON 预置启动参数（CLI-only；缺省 <cwd>/amayui-cli.json）\n"
        "                          形状 {\"schema\":1,\"args\":[...]}；裸写 = 不跟路径；config args\n"
        "                          在显式 argv 之前展开 ⇒ 标量后写覆盖、--plugin 累积；⛔ GUI 不认\n"
        "%s"  // dev control：`★ 控制层` 整段（OFF 档空串 ⇒ 帮助里不出现）
        "\n"
        "★ 呈现（缺省 headless）：\n"
        "  --present headless|window|auto   headless = 隐藏窗口；auto = 可见窗口打不开则隐藏\n"
        "  --present-driver LIST      SDL 渲染驱动列表（只对 window/auto）\n"
        "  --present-vsync 0|1        垂直同步（缺省 0）\n"
        "  --present-hidden           强制隐藏窗口（需 --present window/auto）\n"
        "  --present-screenshot <path>  每次可见窗口 Present 后存一张窗口 BMP（{frame} 可用）\n"
        "  --present-screenshot-frame N 只回读第 N 帧（1 起；0 = 每帧）\n"
        "  --plugin hud               调试 HUD（保留 id，等价于 --plugin <exe>/scripts/ui/hud.js；\n"
        "                             只画在 --present window/auto 的窗口上）\n"
        "%s"
        "  --ui-input=consume|pass    注入点击是否也过叠层命中路由（缺省 consume；也收 --ui-input consume|pass）\n"
        "  --plugin <id|path>         装载一个 ES module 插件（可重复；全部在**同一个 QJS context**；\n"
        "                             模块顶层 registerPlugin；重复的同一份文件 ⇒ warn + 跳过）\n"
        "  （多个 --plugin：start / render 都按注册顺序；tick.input 全插件共享一个队列）\n"
        "  --plugin-param <json>      给插件的 JSON 覆盖（可重复；例 --plugin-param '{\"adv\":{\"x\":250}}'；\n"
        "                             逐 domain 的 key 浅合并、后写覆盖；只改内存视图、不落盘；多个 --plugin 共享）\n"
        "  --plugin-profile           每注册项 start / tick / render 的墙钟累计（缺省关；run 结束打一次性\n"
        "                             `plugin-profile:` 汇总；只归因、⛔ 不是性能判据；与 --profile（AOT 派发\n"
        "                             采样）不是一回事）\n"
        "  --overlay-index <dir>      ADV 日文反查索引目录（缺省 = 按 exe 目录自动找 dist/adv-overlay；\n"
        "                             命中时打一行 `--overlay-index ⇒ <path>`；⛔ 不猜 appdata）\n"
        "  --scale auto|数值          窗口客户区 = round(1280×s)×round(720×s)（缺省 1.0；headless 下不生效）\n"
        "  --scale-filter nearest|linear  放大滤波器（缺省 linear）\n"
        "  --baseline-lift <N>        基线补偿的默认字号像素（0..64；缺省 = 编译期 kBaselineLift）\n"
        "  --baseline-lift-by-size 0|1  1 = 按字号查表（缺省）；0 = 全字号固定 --baseline-lift\n"
        "  --std-font <绝对路径>     标准字体（插件 / UI 绘制的缺省 face；`--jp-font` 是同一个参数的别名）\n"
        "                           缺省按 LIFT_STD_FONT_PATH → 系统 YuGothM.ttc → msyh.ttc 查找；\n"
        "                           都没有 ⇒ 不配置（Std 退回宿主 face）；⛔ 不猜路径 / 不解析相对路径\n"
        "\n"
        "★ env（缺省不设 = 不做）：\n"
        "  LIFT_FAULT_DUMP=<spec>   guest fault 时 dump 内存（spec 见 docs/03-emulator/measurement.md）\n"
        "%s"  // `LIFT_WATCH` 帮助行：`LIFT_WATCH_BUILD=OFF` 档是空串 ⇒ 帮助里不出现
        "  --help                   这份说明\n",
        lift::kDevControlRunLimitUsage, lift::kAotSoundHelp, lift::kDevControlEndpointUsage,
        lift::kCursorWarpHelp, kWatchHelp);
}

// ★ 执行源定位**照抄**已退役解释器臂的四处顺序（--exe → env → 仓库内入库件 → 拒绝启动）。
//   ⛔ 不回退到游戏安装目录里的原版 exe（那是加壳件，节表未还原）。
// 执行源的来源（决定"找不到"时 `tried` 里点谁的名；CLI 的三条标签逐字不变）。
enum class ExeOrigin { None, Cli, Env, Config, Default };

bool resolveExePath(const std::string& explicit_path, ExeOrigin origin, std::string* out,
                    std::vector<std::string>* tried) {
    if (!explicit_path.empty()) {
        *out = explicit_path;
        switch (origin) {
            case ExeOrigin::Cli: tried->push_back("--exe"); break;
            case ExeOrigin::Env: tried->push_back("env LIFT_AGE_EXE / AMAYUI_AGE_EXE"); break;
            case ExeOrigin::Config: tried->push_back("amayui.json: exe"); break;
            case ExeOrigin::Default: tried->push_back("<distRoot>/resources/age/AGE.EXE（缺省）"); break;
            case ExeOrigin::None: break;
        }
        return hostFileExists(*out);
    }
    const char* candidates[] = {
        "corpus/assets/age/AGE.EXE__dumped.sectfix.EXE",
        "../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE",
    };
    for (const char* c : candidates) {
        tried->push_back(c);
        if (hostFileExists(c)) {
            *out = c;
            return true;
        }
    }
    return false;
}

bool parseU32Hex(const std::string& s, std::uint32_t* out) {
    const char* p = s.c_str();
    char* end = nullptr;
    const unsigned long long v = std::strtoull(p, &end, 16);
    if (end == p || *end != '\0' || v > 0xFFFFFFFFull) return false;
    *out = static_cast<std::uint32_t>(v);
    return true;
}

// `--std-font` **缺省**时的查找顺序（用户口径 2026-11-28；只装配，不改 `fontDefaultConfig()`）：
//   ① 编译期 `LIFT_STD_FONT_PATH`（CMake 注入；dev 指向
//      `corpus/assets/fonts/SarasaGothicSC/SarasaGothicSC-Regular.ttf`）
//   ② win32 `%WINDIR%/Fonts/YuGothM.ttc`（Yu Gothic Medium）
//   ③ win32 `%WINDIR%/Fonts/msyh.ttc`（Microsoft YaHei）
//   都没有 ⇒ 空串（= 不配置；`Std` 在 `FontEngine` 里退回 Host，首次使用时一行 warn）。
// ★ 只查文件在不在（不解析字体）：坏文件由 `FontEngine` 首次使用时一行 warn + 退回 Host。
std::string defaultStdFontPath() {
#ifdef LIFT_STD_FONT_PATH
    if (hostFileExists(LIFT_STD_FONT_PATH)) return LIFT_STD_FONT_PATH;
#endif
#ifdef _WIN32
    std::string windir = envOr("WINDIR");
    if (windir.empty()) windir = envOr("SystemRoot");
    if (!windir.empty()) {
        const std::string fonts = joinHostPath(windir, "Fonts");
        for (const char* name : {"YuGothM.ttc", "msyh.ttc"}) {
            const std::string candidate = joinHostPath(fonts, name);
            if (hostFileExists(candidate)) return candidate;
        }
    }
#endif
    return {};
}

}  // namespace

namespace lift::aot {

namespace {

// =====================================================================================
// ★ 读侧 bundle 的**启用 / 要求规则**（父级裁决 2026-12-03；⛔ 不要重新裁决）
//
//   · `--bundle-dir <path>`（CLI）或 config `bundle_dir`（GUI）⇒ **显式要求**：
//     目录 / 清单缺、清单坏、缺件 ⇒ exit 2；
//   · 否则缺省 `<distRoot>/resources`：**只有** `<distRoot>/resources/manifest.json` 在场 ⇒ 要求完整；
//   · mac `.app` 形态（GUI + exe 在 `Contents/MacOS`）且 `<distRoot>/resources` 缺 ⇒ exit 2「包不完整」；
//   · dev CLI（`out/`，无 manifest、非 .app）⇒ **不启用、零新增输出**（今天行为逐字节不变）。
//
//   ★ `bundle_dir` 必须在 `distRoot` 之下（方案 A 的 `rel` 前缀剥离前提）；显式给到外面 ⇒ exit 2。
//   ★ 相对路径按 **distRoot** 解析（⛔ 不按 cwd；`resolveAgainstDistRoot` 是配置键的唯一口径）。
// =====================================================================================
struct BundleStartup {
    std::string dir;    // 空 = 不启用
    bool require = false;
    std::string error;  // 非空 ⇒ exit 2
};

bool hostPathIsDirectory(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_directory(hostPathFromUtf8(path), ec) && !ec;
}

// 词法前缀判定（UTF-8 文本；`\` → `/`；ASCII 大小写不敏感 —— 与 Windows 的口径一致）。
// ⛔ 不 realpath、⛔ 不查 cwd（发行版的 cwd 不可预测）。
bool textIsUnderDir(const std::string& root, const std::string& path) {
    if (root.empty() || path.empty()) return false;
    std::string r = root;
    std::string p = path;
    for (char& c : r) {
        if (c == '\\') c = '/';
    }
    for (char& c : p) {
        if (c == '\\') c = '/';
    }
    if (r.back() != '/') r.push_back('/');
    if (p.size() < r.size()) return false;
    for (std::size_t i = 0; i < r.size(); ++i) {
        char a = r[i];
        char b = p[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// 资源根：词法规范化 + （若 argv[0] 是相对路径）按 cwd 变成绝对。
// ★ 为什么允许这一步吃 cwd：只有 `argv[0]` 本身是相对路径（`./dist/amayui`）时才会发生，
//   而那种调用的 cwd 本来就是"从哪跑"的显式输入；配置 / `--bundle-dir` 的相对值仍只按
//   distRoot 解析（⛔ 不另开"相对谁"的第二套规则）。
std::string absoluteHostText(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path cwd_path = std::filesystem::current_path(ec);
    const std::string cwd =
        ec ? std::string() : lift::experience::pathToUtf8(cwd_path);
    return lift::aot::absoluteHostTextAgainst(cwd, path);
}

BundleStartup resolveBundleStartup(const std::string& cli_value, bool cli_set,
                                   const std::string& config_value, bool app_bundle_required,
                                   const std::string& dist_root) {
    BundleStartup out;
    // 词法规范化（`./dist/` ⇒ `dist/`；⛔ 不 realpath、⛔ 不查 cwd）。
    // ★ 必须两边都规范化再做前缀判定：相对 argv[0]（`./dist/amayui-cli`）的 distRoot
    //   自带 `./`，而 `lexicalHostPath` 会把 join 出来的路径里的 `./` 去掉 ⇒ 不规范化会误判"不在之下"。
    const std::string root = absoluteHostText(dist_root);
    const bool explicit_set = cli_set || !config_value.empty();
    const std::string raw = cli_set ? cli_value : config_value;
    std::string dir;
    if (explicit_set) {
        if (!raw.empty()) dir = resolveAgainstDistRoot(root, raw);
    } else if (!root.empty()) {
        dir = lexicalHostPath(joinHostPath(root, "resources"));
    }
    if (explicit_set && dir.empty()) {
        out.error = "bundle_dir 解析失败：值不能为空（相对值需要可用的资源根）";
        return out;
    }
    if (dir.empty()) return out;  // 不启用（dev CLI：零新增输出）

    if (explicit_set) {
        if (root.empty()) {
            out.error = "无法确定资源根（argv[0] 没有目录部分），不能解析 bundle_dir";
            return out;
        }
        if (!textIsUnderDir(root, dir)) {
            out.error = "bundle_dir 必须在资源根之下：\"" + dir + "\" 不在 \"" + root + "\" 之下";
            return out;
        }
    }

    const bool dir_ok = hostPathIsDirectory(dir);
    const bool manifest_ok = dir_ok && hostFileExists(joinHostPath(dir, "manifest.json"));
    const bool require = explicit_set || manifest_ok || app_bundle_required;
    if (!require) return out;  // 既非显式、也没清单、也不是 .app ⇒ 不启用

    out.require = true;
    out.dir = dir;
    if (!dir_ok) {
        out.dir.clear();
        out.error = app_bundle_required ? "包不完整：缺兄弟目录 resources/（.app 必须与 fonts/ resources/ 一起分发）"
                                        : "bundle 目录不存在：" + dir;
        return out;
    }
    if (!manifest_ok) {
        out.dir.clear();
        out.error = app_bundle_required
                        ? "包不完整：resources/manifest.json 不存在（.app 必须与完整 resources/ 一起分发）"
                        : "bundle 清单不存在：" + joinHostPath(dir, "manifest.json");
        return out;
    }
    return out;
}

// 清单校验失败的**唯一**输出面（计数行 + 逐条 listing；⛔ 不是第一条就停）。
void printBundleFailure(const lift::BundleManifestReport& rep) {
    std::size_t missing = 0;
    std::size_t size = 0;
    std::size_t sha = 0;
    std::size_t unreadable = 0;
    for (const lift::BundleManifestProblem& p : rep.problems) {
        if (p.kind == "missing") {
            ++missing;
        } else if (p.kind == "size") {
            ++size;
        } else if (p.kind == "sha256") {
            ++sha;
        } else {
            ++unreadable;
        }
    }
    const std::size_t passed = rep.entries >= rep.problems.size() ? rep.entries - rep.problems.size() : 0;
    std::fprintf(stderr, "amayui-cli: bundle 清单校验失败：%s\n", rep.path.c_str());
    std::fprintf(stderr, "  件数 %zu：通过 %zu / 缺件 %zu / 大小不符 %zu / sha256 不符 %zu",
                 rep.entries, passed, missing, size, sha);
    if (unreadable != 0) std::fprintf(stderr, " / 读不出 %zu", unreadable);
    std::fprintf(stderr, "\n");
    for (const lift::BundleManifestProblem& p : rep.problems) {
        const char* label = "读不出";
        if (p.kind == "missing") {
            label = "缺件";
        } else if (p.kind == "size") {
            label = "大小不符";
        } else if (p.kind == "sha256") {
            label = "sha256 不符";
        }
        std::fprintf(stderr, "  · %s %s（%s）\n", label, p.rel.c_str(), p.detail.c_str());
    }
    std::fprintf(stderr,
                 "  ⇒ 拒绝启动（exit 2）：⛔ 不回退到玩家安装根里的日文 / 旧汉化文件\n");
}

void printBundleFatal(const lift::BundleManifestReport& rep) {
    std::fprintf(stderr, "amayui-cli: bundle 清单不可用：%s\n", rep.path.c_str());
    std::fprintf(stderr, "  %s\n", rep.fatal.c_str());
    std::fprintf(stderr, "  ⇒ 拒绝启动（exit 2）\n");
}

void printBundleOkOneLine(const lift::BundleManifestReport& rep) {
    const double mib = static_cast<double>(rep.total_bytes) / (1024.0 * 1024.0);
    std::printf("[bundle] %zu 件 / %.1f MiB / sha256 %.2f s ⇒ 全部一致\n", rep.entries, mib,
                rep.sha256_seconds);
    std::fflush(stdout);
}

}  // namespace

int runApp(int argc, char** argv, const AppOptions& options) {
#if LIFT_AOT_HAS_PROTO_DABI
    // ★ AOT v13 S4a · 复审 P0（`review-s4.md` §3.1 实验 C）：ON 构建（`LIFT_AOT_PROTO_DABI` /
    //   `_FILE` 非空）的生成物**必须**定义同步调用接缝（`@lift_call_guest_sync` +
    //   `@lift_call_guest_sync_present`）。缺接缝时 `callGuestSync` 会走弱符号 stub ⇒
    //   整条新路径**静默**退回旧 resume（构建绿 / 运行绿 / `sync-call=0`）——那是 P0。
    //   ⇒ 这里**启动即响亮停**（exit 2 + 点名），⛔ 不许再"跑绿 + sync-call=0"。
    //   OFF 不编这段（`LIFT_AOT_HAS_PROTO_DABI` 未定义 ⇒ 原语合法缺席，走旧路）。
    if (!lift::proto::guestSyncAvailable()) {
        std::fprintf(stderr,
                     "[sync-call] ⛔ ON 构建（LIFT_AOT_PROTO_DABI/_FILE 非空）的生成物里没有 "
                     "`@lift_call_guest_sync`（接缝缺失）⇒ 启动即停；"
                     "⛔ 不许静默退回旧 resume（复审 P0 / 实验 C）\n");
        return 2;
    }
#endif
    // ★ 进程级全局重置（父级裁决：GUI 若"改设置 → 再跑一次"调两次 runApp，必须从同一档起步）。
    //   v1 单次 run 也走这一遍（成本 = 一次赋值 + 一次配置代际自增；任何引擎都还没构造）。
    //   · 日志档：第二次不传 `--log-level` 不许继承上一次的 info/trace；
    //   · 字体配置：第二次不传 `--font-face` 不许静默用上一次的 face（最危险）；
    //   · host fault 崩溃报告：上一次 `--user-run` 不许留到下一次（env 仍可覆盖）。
    lift::logSetLevel("warn");
    lift::logSetCategories("");
    lift::fontSetConfig(lift::fontDefaultConfig());
    lift::setHostFaultCrashReport(false);
    // ★ 进程入口三件事，顺序与已退役解释器臂 `main.cpp` 相同（理由见 runtime/memory.h / host_encoding.h）：
    //   ① 关掉 Windows 上"崩了就弹模态框"的默认行为（无人值守的整轮会被挂死）；
    //   ② 控制台输出码页 → UTF-8；
    //   ③ argv 一律按 UTF-8 取（CRT 的 char** 是 ANSI 码页）。
    lift::suppressCrashDialogsOnce();
    lift::initConsoleUtf8();
    std::vector<std::string> args = lift::argvUtf8(argc, argv);
    // ★ `gui_target` 在参数展开**之前**定下来：`--cli-config` 只给 CLI，GUI 参数面零改动
    //   （GUI 拿到它仍是 `未知参数` + exit 2）。
    const bool gui_target = options.hooks != nullptr && options.hooks->gui();

    // =====================================================================================
    // ★ `--cli-config [path]`（CLI-only；父级裁决 2026-12-10）：**先展开、再解析**。
    //   · 展开顺序 = config args 在前、显式 argv 在后（`effective = [argv0] + config + argv[1:]`）；
    //     解析器是 last-wins ⇒ 显式标量覆盖 preset，`--plugin` / `--plugin-param` 累积；
    //   · 配置坏 ⇒ exit 2 且**不给 `--help`**（preset 写坏是这一档最想看见的事实）；
    //   · 不给这个 flag ⇒ 一行文件都不读（⛔ 无自动装载），`args` 逐字不变；
    //   · cwd 由这里注入（`expandCliConfigArgv` 是纯函数：纯测试可以给临时目录）。
    // =====================================================================================
    lift::aot::CliConfigExpand cli_config_info;
    if (!gui_target) {
        std::error_code cwd_ec;
        const std::filesystem::path cwd_path = std::filesystem::current_path(cwd_ec);
        const std::string cwd_text =
            cwd_ec ? std::string() : lift::experience::pathToUtf8(cwd_path);
        std::vector<std::string> expanded;
        lift::aot::CliConfigError cli_config_err;
        if (!lift::aot::expandCliConfigArgv(args, cwd_text, &expanded, &cli_config_info,
                                            &cli_config_err)) {
            std::fprintf(stderr, "%s\n", lift::aot::formatCliConfigError(cli_config_err).c_str());
            return 2;
        }
        args.swap(expanded);
    }

    std::string exe_path;
    std::string game_dir;
    std::string appdata_dir;
    // ★ 读侧 bundle（发行方只读件；`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）：CLI 覆盖入口。
    //   相对路径按 **distRoot** 解析（⛔ 不按 cwd）；缺省 = `<distRoot>/resources`。
    //   `bundle_dir_set` 单独记（⛔ 不用"变量是否空"判"给没给"）。
    std::string bundle_dir_arg;
    bool bundle_dir_set = false;
    // ★ B 片 / C：`--overlay-index <dir>`（ADV 日文反查索引目录；**可选**）。
    //   显式 = 最高优先级；缺省按 exe 目录 / 编译期根自动找（见 `hasOverlayManifest` 上方的顺序）。
    //   ⛔ 不猜 appdata；找到 / 找不到都不 exit。
    std::string overlay_index_dir;
    // ★ C7：`--vfs-cache-mb`（缺省 256 MiB；0 = 关）。`_set` 单独记：值 0 也是"给了这个 flag"。
    std::uint64_t vfs_cache_mb = 256;
    bool vfs_cache_mb_set = false;
    // ★ C5：`--vfs-dir-index 0|1`（缺省 1 = 开；0 只供 A/B 与守卫，⛔ 不是语义开关）。
    bool vfs_dir_index = true;
    std::string guest_root;
    // ★ `--user-run`（纯开关，缺省关）：标记「用户本人正在体验」—— 只在宿主侧写一个**机器级**
    //   锁文件（`runtime/experience_lock.h`），⛔ 不改任何模拟语义。读端 / 守卫 =
    //   `tools/experience.mjs`（杀进程前先认人；⛔ 不拦构建 / 测试）。
    bool user_run = false;
    // ★ `--help` 不在这里立刻 return：锁必须在**解析后立刻**写（`--user-run --help` 也要能证明
    //   "锁在进程存活期间存在"）⇒ 只记下来，解析循环结束后先写锁、再打 usage。
    bool help_requested = false;
    // ★ 分层用的 `_set`（父级裁决：⛔ 不许用"变量是否空"判"给没给"）。
    bool exe_set = false;
    bool game_dir_set = false;
    bool appdata_set = false;
    bool present_set = false;
    bool audio_set = false;
    bool sound_set = false;
    // ★ 主 face（宿主 Amayui CN）的运行期覆盖：CLI `--font-face` > config `font.face` > …
    std::string font_face;
    std::string audio_mode = "off";  // ★ 本臂缺省 off（不开设备 / 不跑混音：与改动前逐位相同）
    // ★ S1：`--audio-dump <path>`（缺省空 = 不写 WAV）。它**不是档位**：给了它而档位是 off ⇒
    //   引擎走"设备无关的 dump 路径"（墙钟游标；档位仍写 off、摘要 device=none）。
    //   ⛔ `--audio` 的值域只有 off / sdl（`virtual` 档已于 2026-11-22 移除）。
    std::string audio_dump;
    // ★ `--sound`（缺省关）：**真的**进 `AudioEngine` 的静音门（`mute_ = !sound`）—— 不再是
    //   `aot_host.cpp` 里的硬写 false（b-3）。文案与口径见 `runtime/present_flags.h`。
    bool sound = false;
    // ★ `--baseline-lift <N>` / `--baseline-lift-by-size <0|1>`（宿主视觉策略；⛔ 不是引擎语义）：
    //   随解释器退役被删过一次，本轮装回（`REQ-01M7Q9C16JR9ATFJK11A873B26`）。
    //   ★ 缺省**不覆盖**：`FontConfig` 的缺省值来自 `fontDefaultConfig()`（`kBaselineLift` + by_size=true）
    //     ⇒ 不给这两个参数时行为与"只改代码、不动配置"逐位相同。
    //   ★ 值在 `SdlWindow::init` / `AotHost` 之前落地（HUD 文本也会走 `FontEngine::glyph`）：
    //     见下面的 `fontSetConfig` 调用，位置在 GPU bring-up 之前。
    int baseline_lift = 0;
    bool baseline_lift_set = false;
    bool baseline_lift_by_size = true;
    bool baseline_lift_by_size_set = false;
    // ★ `--std-font <绝对路径>`（标准 face；插件 / UI 绘制的缺省值）。
    //   · 缺省：按 `defaultStdFontPath()` 找（LIFT_STD_FONT_PATH → 系统字体）；找不到 ⇒ 不配置
    //     （`Std` 在首次使用时退回 Host + 一行 warn）；
    //   · ⛔ 不默认猜路径（显式给时必须绝对路径）；相对路径 ⇒ exit 2（见下面的校验）；
    //   · `--jp-font` 是**同一个参数的别名**（同值；两者给不同值 ⇒ exit 2）；
    //   · 落点与 `--baseline-lift` 同一段（任何 `FontEngine` / `SdlWindow` 使用之前）。
    std::string std_font;
    bool std_font_set = false;
    std::string std_font_flag;  // 第一次给值的 flag（--std-font / --jp-font），只用于冲突诊断
    // ★ `--profile-slow-frames <ms>`（缺省不给 = 关；**必须与 `--profile` 同给** ⇒ 见下面的校验）。
    //   为什么单独记一个 bool：值 0 也是"给了这个 flag"（= 显式关），⛔ 不要靠 `!= 0` 判"给没给"。
    bool profile_slow_frames_set = false;
    // ★ `--age-profile <path>`（缺省关）：逐 AGE 脚本指令 profile 的落盘路径（CSV）。
    //   ⛔ 与 `--profile` / `--plugin-profile` 无关；`--age-profile-min-frame-ms` 只过滤**输出**，
    //   计数仍然精确（被过滤的帧只进全局账）。
    std::string age_profile_path;
    bool age_profile_set = false;
    std::uint64_t age_profile_min_frame_ms = 0;
    bool age_profile_min_frame_set = false;
    lift::aot::AotRunOptions run_opts;
    // ---- 呈现档位（取值 / 缺省 / 使用门槛**照已退役解释器臂 `main.cpp` 的同一条顺序**）----
    std::string present_mode = "headless";  // 与解释器同缺省
    std::string present_driver = lift::SdlWindowOptions{}.driver_list;
    bool present_driver_set = false;
    std::uint32_t present_vsync = 0;
    bool present_vsync_set = false;
    bool present_hidden = false;
    // ★ 窗口调试叠层（`SdlWindowOptions.overlay`）只改**宿主送显的窗口像素**
    //   （`--present-screenshot` 含它；`--dump-frame` / `arena.hash` 不含）。AOT 臂**没有**
    //   `--overlay` CLI 入口（2026-11-28）：HUD 是一个普通插件，用 `--plugin hud` 装载；
    //   窗口 sink 的内部 `overlay` 位只留给直接构造 `SdlWindowOptions` 的单测。
    // ★ `--plugin <id|path>`（C2a；缺省空 = 不装载插件）：ES module 插件。**可重复**
    //   （多插件 = N 个独立宿主，按 CLI 顺序调用；同一份 spec / 归一化后同路径重复 ⇒ exit 2）。
    //   · ⛔ 不隐含开窗（是否开窗由 `--present` 决定；`--present headless` 也能跑）；
    //   · 与 `--control-root` 互斥 ⇒ 启动即 exit 2（两套输入写预算不能共存）。
    std::vector<std::string> plugin_specs;
    // ★ `--plugin-param <json>`（可重复；JSON object：domain → key → 值）。
    //   · **覆盖**到 `<--appdata>/plugin-config.json` 的**内存视图**上（逐 domain 的 key；不落盘）；
    //   · 多个 flag 按出现顺序**浅合并**（同名 key 后写覆盖，其它 key 保留）；
    //   · `plugin_params` = 覆盖值的**扁平测试视图**（`ctx.params`；key = 域内 key，值统一 string）。
    std::vector<std::map<std::string, lift::plugin::ConfigValue>> plugin_param_overlays;
    std::map<std::string, std::string> plugin_params;
    std::size_t plugin_param_count = 0;
    // ★ `--plugin-profile`（per-plugin profile；缺省关）：只**转发给 `PluginHost`**，本函数不读任何账。
    //   ⛔ 与 `--profile`（AOT 派发采样）**不是一回事** —— 两个名字相近、含义无关（见 `--help`）。
    bool plugin_profile = false;
    // ★ S9 `--ui-input=consume|pass`（D2 / D6 / R3；缺省 Consume）：注入点击是否也过叠层的命中
    //   路由。值域的唯一一份在 `runtime/ui_input.h` 的 `parseUiInputMode`（⛔ 不在这里另写比较）。
    //   `ui_input_set` 只用于"它是窗口参数"这条判据（`--present headless` 的窗口参数拒绝）。
    lift::UiInputMode ui_input_mode = lift::UiInputMode::Consume;
    bool ui_input_set = false;
    // ★ 宿主真光标（`--cursor-warp`，缺省关；与已退役解释器臂同一个值）：只加宿主副作用，
    //   ⛔ 不改 guest 可见状态。只在 `--present window/auto` 且窗口可见时才真的挪（见
    //   `runtime/present_flags.h` 的 `cursorWarpState`）。
    bool cursor_warp = false;
    std::string present_screenshot;
    bool present_screenshot_set = false;
    std::uint64_t present_screenshot_frame = 0;
    // ★ `--scale <auto|数值>`（缺省 Fixed 1.0 = 1280×720，逐字节不变）+ `--scale-filter nearest|linear`
    //   （缺省 linear）：取值 / 拒绝 / readout 文案的唯一一份在 `runtime/window_scale.h`；
    //   本文件只做"解析 + 交给 sink + 打印"。两个 flag 落进**同一个** `ScaleSpec`（滤波器不是第二份真源）。
    lift::ScaleSpec scale_spec;
    std::string frame_dump;  // --dump-frame（guest 后缓冲 BMP；`cpu.shim.frame_dump`）
#if LIFT_DEV_CONTROL
    // ★ 控制层（`--control-*`；缺省全不给 ⇒ 控制层**完全不启动**，默认档逐字节不变）。
    //   ★ OFF 档这些**声明也不存在**（参数根本不认识）⇒ 不会留下"接受但静默忽略"的路径。
    std::string control_root;
    std::uint32_t control_port = 0;
    bool control_port_set = false;
    double control_idle_s = 300.0;
    double control_orphan_s = 10.0;
    double control_predicate_s = 30.0;
    bool control_idle_set = false;
    bool control_orphan_set = false;
    bool control_predicate_set = false;
#endif

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto needValue = [&](const char* flag, std::string* dst) {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "%s: %s 需要一个值\n", gui_target ? "amayui" : "amayui-cli",
                             flag);
                return false;
            }
            *dst = args[++i];
            return true;
        };
        // ★ 产品 GUI 的**最小参数面**（父级裁决 2026-12-05）：只认 `--user-run` /
        //   `--appdata <dir>` / `--game-dir <dir>`（+ `--help`）。其余一切（`--config` /
        //   `--no-ui` / `--present` / `--audio` / `--plugin` / `--control-root` / 调试开关）
        //   一律 `未知参数` + exit 2 —— GUI 是产品，不是另一个 CLI。
        //   ⛔ 不要在这里"顺手放行"某个 CLI 开关：产品面只有这三个。
        if (gui_target) {
            if (a == "--game-dir") {
                if (!needValue("--game-dir", &game_dir)) return 2;
                game_dir_set = true;
            } else if (a == "--appdata") {
                if (!needValue("--appdata", &appdata_dir)) return 2;
                appdata_set = true;
            } else if (a == "--user-run") {
                user_run = true;
            } else if (a == "--help" || a == "-h") {
                help_requested = true;
            } else {
                std::fprintf(stderr, "amayui: 未知参数：%s\n", a.c_str());
                usage(true);
                return 2;
            }
            continue;
        }
        if (a == "--exe") {
            if (!needValue("--exe", &exe_path)) return 2;
            exe_set = true;
        } else if (a == "--game-dir") {
            if (!needValue("--game-dir", &game_dir)) return 2;
            game_dir_set = true;
        } else if (a == "--bundle-dir") {
            // ★ 读侧 bundle 的显式覆盖（诊断 / 发行覆盖）：相对路径按 distRoot（见启动段）。
            if (!needValue("--bundle-dir", &bundle_dir_arg)) return 2;
            bundle_dir_set = true;
        } else if (a == "--appdata") {
            if (!needValue("--appdata", &appdata_dir)) return 2;
            appdata_set = true;
        } else if (a == "--overlay-index") {
            if (!needValue("--overlay-index", &overlay_index_dir)) return 2;
        } else if (a == "--vfs-cache-mb") {
            // ★ C7：只读安装树内容缓存的字节预算（MiB；0 = 关；缺省 256）。
            //   **只收十进制非负整数**：`strtoull("-1")` 会静默回绕成巨大值 ⇒ 负号 / 小数 / 垃圾一律 exit 2。
            std::string v;
            if (!needValue("--vfs-cache-mb", &v)) return 2;
            bool digits_only = !v.empty();
            for (const char c : v) {
                if (c < '0' || c > '9') {
                    digits_only = false;
                    break;
                }
            }
            if (!digits_only) {
                std::fprintf(stderr,
                             "amayui-cli: --vfs-cache-mb 需要非负整数（MiB，0 = 关）：`%s`\n",
                             v.c_str());
                return 2;
            }
            vfs_cache_mb = std::strtoull(v.c_str(), nullptr, 10);
            vfs_cache_mb_set = true;
        } else if (a == "--vfs-dir-index") {
            // ★ C5：安装树目录索引的开 / 关（只认 0 / 1；⛔ 缺省 1）。
            std::string v;
            if (!needValue("--vfs-dir-index", &v)) return 2;
            if (v != "0" && v != "1") {
                std::fprintf(stderr, "amayui-cli: --vfs-dir-index 需要 0 或 1：`%s`\n", v.c_str());
                return 2;
            }
            vfs_dir_index = (v == "1");
        } else if (a == "--guest-root") {
            if (!needValue("--guest-root", &guest_root)) return 2;
        } else if (a == "--user-run") {
            // ★ 纯开关（不带值）。锁在**解析循环之后立刻**写（那时 `game_dir` / `appdata` 才是
            //   解析后的值）；只置一个 bool，⛔ 不影响任何模拟语义、⛔ 不与任何参数互斥。
            user_run = true;
        } else if (a == "--max-frames") {
            std::string v;
            if (!needValue("--max-frames", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr, "amayui-cli: --max-frames 需要非负整数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.max_frames = static_cast<std::uint32_t>(n);
        }
#if LIFT_DEV_CONTROL
        else if (a == "--max-insns") {
            std::string v;
            if (!needValue("--max-insns", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr, "amayui-cli: --max-insns 需要非负整数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.max_insns = n;
        } else if (a == "--until") {
            std::string v;
            if (!needValue("--until", &v)) return 2;
            if (!parseU32Hex(v, &run_opts.until_ea)) {
                std::fprintf(stderr, "amayui-cli: --until 需要一个 hex EA：`%s`\n", v.c_str());
                return 2;
            }
        }
#endif
        else if (a == "--time-limit") {
            std::string v;
            if (!needValue("--time-limit", &v)) return 2;
            char* endp = nullptr;
            const double d = std::strtod(v.c_str(), &endp);
            if (endp == v.c_str() || *endp != '\0' || d < 0.0) {
                std::fprintf(stderr, "amayui-cli: --time-limit 需要非负数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.time_limit_sec = d;
        } else if (a == "--audio") {
            if (!needValue("--audio", &audio_mode)) return 2;
            audio_set = true;
        } else if (a == "--audio-dump") {
            if (!needValue("--audio-dump", &audio_dump)) return 2;
            // ★ 空串不是"没有 dump"：argv 里给了 `""` 时静默当成没给会把"我要落盘"变成静默失效。
            if (audio_dump.empty()) {
                std::fprintf(stderr, "amayui-cli: --audio-dump 需要一个非空路径\n");
                return 2;
            }
        } else if (a == "--sound") {
            // ★ `--sound` 只置一个 bool：它经 `host.configureAudio(...)` 进 `AudioEngine` 的静音门
            //   （`mute_ = !sound`），并由下面那条一次性说明与代码同形地报出来。
            sound = true;
            sound_set = true;
        } else if (a == "--baseline-lift") {
            // ★ 0..64 的十进制整数（范围与 `docs/03-emulator/fonts.md` 的文档口径一致）；
            //   非数字 / 越界 ⇒ exit 2 并**点名本参数**（⛔ 不静默当成缺省）。
            std::string v;
            if (!needValue("--baseline-lift", &v)) return 2;
            bool digits_only = !v.empty();
            for (const char c : v) {
                if (c < '0' || c > '9') {
                    digits_only = false;
                    break;
                }
            }
            char* endp = nullptr;
            const unsigned long long n = digits_only ? std::strtoull(v.c_str(), &endp, 10) : 0ull;
            if (!digits_only || endp == v.c_str() || *endp != '\0' || n > 64ull) {
                std::fprintf(stderr,
                             "amayui-cli: --baseline-lift 需要 0..64 的整数：`%s`\n",
                             v.c_str());
                return 2;
            }
            baseline_lift = static_cast<int>(n);
            baseline_lift_set = true;
        } else if (a == "--baseline-lift-by-size") {
            // ★ 只收 0 / 1（= 关 / 开按字号查表）；其它值 ⇒ exit 2 并点名（⛔ 不把垃圾当真）。
            std::string v;
            if (!needValue("--baseline-lift-by-size", &v)) return 2;
            if (v != "0" && v != "1") {
                std::fprintf(stderr,
                             "amayui-cli: --baseline-lift-by-size 只收 0 / 1：`%s`\n",
                             v.c_str());
                return 2;
            }
            baseline_lift_by_size = v == "1";
            baseline_lift_by_size_set = true;
        } else if (a == "--std-font" || a == "--jp-font") {
            // ★ 标准 face（插件 / UI 绘制的缺省）。`--std-font` 是主名，`--jp-font` 是别名：
            //   **同一个值**才能共存；不同值 ⇒ exit 2（⛔ 不静默取一个）。
            //   **只收绝对路径**（空串不是"关掉"；要关就不给这个参数）—— 相对路径的含义取决于
            //   cwd，会在"构建树 / exe 目录 / 用户目录"之间漂移，而字体来源必须是可复述的读数。
            //   ⛔ 不默认猜 `corpus/…/SarasaGothicSC/…`（缺省查找见 `defaultStdFontPath`）。
            std::string v;
            if (!needValue(a.c_str(), &v)) return 2;
            if (!isAbsoluteHostPath(v)) {
                std::fprintf(stderr,
                             "amayui-cli: %s 需要**绝对路径**（收到 `%s`）⇒ exit 2"
                             "（--std-font 是主参数，--jp-font 是它的别名；⛔ 不猜路径 / 不解析相对路径；"
                             "不给这个参数 = 走缺省查找）\n",
                             a.c_str(), v.c_str());
                return 2;
            }
            if (std_font_set && v != std_font) {
                std::fprintf(stderr,
                             "amayui-cli: %s 与 %s 给了两份不同的路径（`%s` / `%s`）⇒ exit 2"
                             "（--std-font 与 --jp-font 是同一个参数，⛔ 不静默取一个）\n",
                             std_font_flag.c_str(), a.c_str(), std_font.c_str(), v.c_str());
                return 2;
            }
            std_font = v;
            std_font_set = true;
            if (std_font_flag.empty()) std_font_flag = a;
        } else if (a == "--font-face") {
            // ★ **主 face**（宿主 Amayui CN；与 `--std-font` 是两条链，⛔ 不要合并）：
            //   `--font-face` > config `font.face` > `<distRoot>/fonts/Amayui-CN_cnjp.ttf` >
            //   `LIFT_HOST_FONT_PATH`（开发构建缺省）。显式给 ⇒ 必须绝对路径（同 --std-font 的
            //   cwd 漂移理由）；给了但不存在 ⇒ 启动期 exit 2（⛔ 不静默回落到别的 face）。
            std::string v;
            if (!needValue("--font-face", &v)) return 2;
            if (!isAbsoluteHostPath(v)) {
                std::fprintf(stderr,
                             "amayui-cli: --font-face 需要**绝对路径**（收到 `%s`）⇒ exit 2"
                             "（⛔ 不猜路径 / 不解析相对路径）\n",
                             v.c_str());
                return 2;
            }
            font_face = v;
        } else if (a == "--skip-logo") {
            // ★ 与已退役解释器臂同一条：只置一个 bool（一次性 latch，语义在 aot_run.cpp）。
            run_opts.skip_logo = true;
        } else if (a == "--dump-frame") {
            // ★ 与已退役解释器臂同一个字段（`cpu.shim.frame_dump`）；D3D9 Present 消费。
            if (!needValue("--dump-frame", &frame_dump)) return 2;
        } else if (a == "--log-level") {
            // ★ 日志级别（**缺省 warn** ⇒ 默认档只打这一次 run 的骨架；启动细节要 info）。
            //   AOT 臂过去没有这个开关，于是 `[audio] mode=…`（Info）与 `LIFT_AUDIO_TRACE` 的
            //   `play state=` 在 AOT 上永远看不见 —— 那会让音频验收的"读数面"假绿。值域 =
            //   `runtime/log.h` 的 `logParseLevel`（唯一一份），⛔ 不在这里另写一份字符串表。
            //   ★ 2026-11-27 起它同时是**启动细节的唯一门**（见下面 `readout_detail` 的定义）。
            std::string level;
            if (!needValue("--log-level", &level)) return 2;
            if (!lift::logSetLevel(level.c_str())) {
                std::fprintf(stderr,
                             "amayui-cli: --log-level 的值非法：`%s`"
                             "（只能是 quiet / error / warn / info / debug / trace）\n",
                             level.c_str());
                return 2;
            }
        } else if (a == "--profile") {
            // ★ 采样式内部 profile（缺省关；采样率与三条硬口径见 `aot_host.h` 的 `AotProfile`）。
            run_opts.profile = true;
        } else if (a == "--profile-slow-frames") {
            // ★ 按帧的 shim 分桶（缺省关；口径见 `aot/frame_bucket.h`）。**只收十进制非负整数**：
            //   `strtoull("-1")` 会静默回绕成巨大值 ⇒ 负号 / 小数 / 垃圾一律 exit 2 并点名。
            std::string v;
            if (!needValue("--profile-slow-frames", &v)) return 2;
            bool digits_only = !v.empty();
            for (const char c : v) {
                if (c < '0' || c > '9') {
                    digits_only = false;
                    break;
                }
            }
            char* endp = nullptr;
            const unsigned long long n = digits_only ? std::strtoull(v.c_str(), &endp, 10) : 0ull;
            if (!digits_only || endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr,
                             "amayui-cli: --profile-slow-frames 需要非负整数（毫秒，0 = 关）：`%s`\n",
                             v.c_str());
                return 2;
            }
            run_opts.profile_slow_frames_ms = n;
            profile_slow_frames_set = true;
        } else if (a == "--age-profile") {
            // ★ 逐 AGE 脚本指令 profile（缺省关；口径见 `host/age_insn_profile.h`）。
            //   路径 = CSV 落点；⛔ 不接受空串（那会让 `fopen` 失败在 GPU bring-up 之后才报）。
            if (!needValue("--age-profile", &age_profile_path)) return 2;
            if (age_profile_path.empty()) {
                std::fprintf(stderr, "amayui-cli: --age-profile 需要一个非空路径\n");
                return 2;
            }
            age_profile_set = true;
        } else if (a == "--age-profile-min-frame-ms") {
            // ★ 只保留慢帧（毫秒；缺省 0 = 全部）。只收十进制非负整数（与 `--profile-slow-frames`
            //   同一条解析纪律：`strtoull("-1")` 会静默回绕 ⇒ 负号 / 小数 / 垃圾一律 exit 2）。
            std::string v;
            if (!needValue("--age-profile-min-frame-ms", &v)) return 2;
            bool digits_only = !v.empty();
            for (const char c : v) {
                if (c < '0' || c > '9') {
                    digits_only = false;
                    break;
                }
            }
            char* endp = nullptr;
            const unsigned long long n = digits_only ? std::strtoull(v.c_str(), &endp, 10) : 0ull;
            if (!digits_only || endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr,
                             "amayui-cli: --age-profile-min-frame-ms 需要非负整数（毫秒，0 = 全部）："
                             "`%s`\n",
                             v.c_str());
                return 2;
            }
            age_profile_min_frame_ms = n;
            age_profile_min_frame_set = true;
        } else if (a == "--frame-log") {
            // ★ 逐帧 `[frame] n=<帧号>`（**缺省关**；理由见 `AotRunOptions::frame_log`）。
            run_opts.frame_log = true;
        } else if (a == "--region-log") {
            // ★ 启动 readout 末尾的 guest 区域表 28 行（**缺省关**；理由见 `AotRunOptions::region_log`）。
            run_opts.region_log = true;
        } else if (a == "--no-clipboard") {
            // ★ 2026-12-03：测试 / A/B 不许覆盖用户剪贴板（profile_end 的产品默认仍写）。
            run_opts.no_clipboard = true;
        } else if (a == "--present") {
            if (!needValue("--present", &present_mode)) return 2;
            present_set = true;
        }
#if LIFT_DEV_CONTROL
        else if (a == "--control-root") {
            if (!needValue("--control-root", &control_root)) return 2;
        } else if (a == "--control-port") {
            std::string v;
            if (!needValue("--control-port", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0' || n > 65535ull) {
                std::fprintf(stderr, "amayui-cli: --control-port 需要 0..65535：`%s`\n", v.c_str());
                return 2;
            }
            control_port = static_cast<std::uint32_t>(n);
            control_port_set = true;
        } else if (a == "--control-idle-timeout") {
            std::string v;
            if (!needValue("--control-idle-timeout", &v)) return 2;
            char* endp = nullptr;
            const double d = std::strtod(v.c_str(), &endp);
            if (endp == v.c_str() || *endp != '\0' || d < 0.0) {
                std::fprintf(stderr, "amayui-cli: --control-idle-timeout 需要非负数：`%s`\n", v.c_str());
                return 2;
            }
            control_idle_s = d;
            control_idle_set = true;
        } else if (a == "--control-orphan-timeout") {
            std::string v;
            if (!needValue("--control-orphan-timeout", &v)) return 2;
            char* endp = nullptr;
            const double d = std::strtod(v.c_str(), &endp);
            if (endp == v.c_str() || *endp != '\0' || d < 0.0) {
                std::fprintf(stderr, "amayui-cli: --control-orphan-timeout 需要非负数：`%s`\n",
                             v.c_str());
                return 2;
            }
            control_orphan_s = d;
            control_orphan_set = true;
        } else if (a == "--control-predicate-timeout") {
            std::string v;
            if (!needValue("--control-predicate-timeout", &v)) return 2;
            char* endp = nullptr;
            const double d = std::strtod(v.c_str(), &endp);
            if (endp == v.c_str() || *endp != '\0' || !(d > 0.0)) {
                std::fprintf(stderr, "amayui-cli: --control-predicate-timeout 需要正数：`%s`\n",
                             v.c_str());
                return 2;
            }
            control_predicate_s = d;
            control_predicate_set = true;
        }
#endif
        else if (a == "--present-driver") {
            if (!needValue("--present-driver", &present_driver)) return 2;
            present_driver_set = true;
        } else if (a == "--present-vsync") {
            std::string v;
            if (!needValue("--present-vsync", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0' || n > 0xFFFFFFFFull) {
                std::fprintf(stderr, "amayui-cli: --present-vsync 需要 0 / 1：`%s`\n", v.c_str());
                return 2;
            }
            present_vsync = static_cast<std::uint32_t>(n);
            present_vsync_set = true;
        } else if (a == "--present-hidden") {
            present_hidden = true;
        } else if (a == "--plugin") {
            // ★ C2a：ES module 插件（`export default { render?, start? }`）。
            //   · **可重复**：不同 spec ⇒ 追加（顺序 = 注册顺序；全部共享**一个** QJS context）。
            //   · 同一份文件重复（canonical realpath 相同）由 `PluginHost::initFromFiles` **warn +
            //     跳过**（⛔ 不再 exit 2）。不同文件一律照装。
            //   · ⛔ **不**设 `overlay`（D-C2-5：是否开窗由 `--present` 决定 ⇒ headless 也能跑）；
            //   · ⛔ **不**进 `present_window_flag`（见下面的注释）。
            std::string v;
            if (!needValue("--plugin", &v)) return 2;
            // ★ S1 复审：显式空串 ⇒ **exit 2**（⛔ 不静默当成"没有插件"）。
            if (v.empty()) {
                std::fprintf(stderr,
                             "amayui-cli: --plugin 需要 id 或路径（收到空串）⇒ exit 2"
                             "（空串不是 id：id 只匹配 ^[A-Za-z0-9_-]{1,64}$；路径见 --help）\n");
                return 2;
            }
            plugin_specs.push_back(v);
        } else if (a == "--plugin-param") {
            // ★ `--plugin-param <json>`（可重复；**JSON object**：domain → key → 任意 JSON 值）。
            //   ⛔ 不接受旧的 `k=v`：它不是 JSON object ⇒ exit 2 并点名（避免"我传了，插件读到的却是别的"）。
            //   多个 flag 在**应用期**按出现顺序浅合并；解析期只把扁平测试视图写进 `plugin_params`。
            std::string v;
            if (!needValue("--plugin-param", &v)) return 2;
            std::map<std::string, lift::plugin::ConfigValue> domains;
            std::string why;
            if (!lift::plugin::PluginConfig::parseOverlay(v, &domains, &plugin_params, &why)) {
                std::fprintf(stderr, "amayui-cli: --plugin-param 的值非法（exit 2）：%s\n",
                             why.c_str());
                return 2;
            }
            plugin_param_overlays.push_back(std::move(domains));
            ++plugin_param_count;
        } else if (a == "--plugin-profile") {
            // ★ per-plugin profile 的**唯一**开关（boolean，缺省关）⇒ `PluginHost::setPluginProfile(true)`。
            //   ⛔ 与 `--profile`（AOT 派发采样 / 按帧 shim 分桶，见 `--profile` 分支）无关：
            //   那一份读 guest 派发的成本，本开关读**每个注册项的三类 JS 入口**的墙钟。
            plugin_profile = true;
        } else if (a == "--ui-input" || a.rfind("--ui-input=", 0) == 0) {
            // ★ S9 / D2：注入点击的叠层路由模式。两种写法都收（help 里写明）：
            //   `--ui-input=consume|pass` 与 `--ui-input consume|pass`。
            //   值域的唯一一份在 `runtime/ui_input.h`（⛔ 这里不另写 consume/pass 比较）。
            std::string v;
            if (a == "--ui-input") {
                if (!needValue("--ui-input", &v)) return 2;
            } else {
                v = a.substr(std::string("--ui-input=").size());
            }
            const lift::UiInputModeParse parsed = lift::parseUiInputMode(v.c_str());
            if (!parsed.ok) {
                std::fprintf(stderr, "amayui-cli: --ui-input 的值非法：`%s`（%s）\n", v.c_str(),
                             parsed.error != nullptr ? parsed.error : lift::kUiInputModeValues);
                return 2;
            }
            ui_input_mode = parsed.mode;
            ui_input_set = true;
        } else if (a == "--cursor-warp") {
            // ★ 与已退役解释器臂同一条：只置一个 bool。窗口参数（headless 下 exit 2
            //   —— 没有可见窗口可映射）。
            cursor_warp = true;
        } else if (a == "--present-screenshot") {
            if (!needValue("--present-screenshot", &present_screenshot)) return 2;
            present_screenshot_set = true;
        } else if (a == "--present-screenshot-frame") {
            std::string v;
            if (!needValue("--present-screenshot-frame", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr,
                             "amayui-cli: --present-screenshot-frame 需要非负整数：`%s`\n", v.c_str());
                return 2;
            }
            present_screenshot_frame = n;
        } else if (a == "--scale") {
            // ★ 解析即判据（GPU bring-up 之前）：非 `auto` 且非正数 / NaN / Inf / 垃圾 ⇒ exit 2。
            //   拒绝口径与文案的唯一一份在 `runtime/window_scale.h`（⛔ 不在这里另写一套数字判断）。
            std::string v;
            if (!needValue("--scale", &v)) return 2;
            const lift::ScaleParse parsed = lift::parseScaleSpec(v.c_str());
            if (!parsed.ok) {
                std::fprintf(stderr, "amayui-cli: --scale 的值非法：`%s`（%s）\n", v.c_str(),
                             parsed.error != nullptr ? parsed.error : "只能是 auto 或正数");
                return 2;
            }
            scale_spec = parsed.spec;
        } else if (a == "--scale-filter") {
            // ★ 取值 / 拒绝口径的唯一一份在 `runtime/window_scale.h`（`parseScaleFilterSpec`）：
            //   `linear` / `nearest`、大小写敏感、整串精确匹配；其余 ⇒ exit 2 + 点名本参数。
            //   ⛔ 不放宽成"认不出就 linear"：那会让"以为在用 nearest 对照"变成静默的 linear。
            std::string v;
            if (!needValue("--scale-filter", &v)) return 2;
            const lift::ScaleFilterParse parsed = lift::parseScaleFilterSpec(v.c_str());
            if (!parsed.ok) {
                std::fprintf(stderr, "amayui-cli: --scale-filter 的值非法：`%s`（%s）\n", v.c_str(),
                             parsed.error != nullptr ? parsed.error : "只能是 nearest 或 linear");
                return 2;
            }
            scale_spec.filter = parsed.filter;
        } else if (a == "--help" || a == "-h") {
            // ★ 只记下来、**不在这里 return**：`--user-run` 的锁要在"解析之后、打 usage 之前"写
            //   （见循环后的那一段）；否则 `--user-run --help` 根本证明不了锁的存在。
            help_requested = true;
        } else {
            std::fprintf(stderr, "amayui-cli: 未知参数：%s\n", a.c_str());
            usage(false);
            return 2;
        }
    }
    // =====================================================================================
    // ★ 顺序（2026-12-10 起）：**展开 `--cli-config` → 解析 → `--user-run` 锁 → `--help`**。
    //   展开在解析循环之前（`effective args` 就是下面这一份 `args`）；配置坏在展开那一步就
    //   exit 2，⛔ 不会先给 help 再报"文件读不出来"。锁与插件解析都吃**展开后**的 argv
    //   （`tools/experience.mjs` 的 `argv` 才看得见 config 里的 `--user-run`）。
    // ★ 用户体验锁（`--user-run`）：**解析后立刻写**，在 `--help` / 任何校验 / bring-up 之前。
    //   ⇒ "用户正在体验"从进程一开始就在盘上（`tools/experience.mjs` 的 status / guard 与命令行
    //     兜底都认它），agent 哪怕只抢到一小段时间也能看见并避开。
    //   ★ 已有别的**活**锁 ⇒ 只 warn + 覆盖，⛔ 不拒绝启动（用户开第二个实例是用户的事）。
    //   ★ 退出删锁：RAII（栈上对象析构）+ `std::atexit` 兜底，**都核对 pid**（被覆盖后不删别人的）。
    //   ★ 写不进去不致命：打一行 warn 继续（锁是认人信号，⛔ 不是启动前提）。
    lift::experience::UserRunLock user_run_lock;
    if (user_run) {
        std::error_code cwd_ec;
        const std::string cwd_text =
            lift::experience::pathToUtf8(std::filesystem::current_path(cwd_ec));
        user_run_lock.acquire(args.empty() ? std::string() : args.front(), cwd_text, game_dir,
                              appdata_dir, args);
        // ★ 用户正常体验**无法预知何时崩**（随机 host fault，给不出复现步骤）⇒ 这里自动把 host fault
        //   交回系统：打印完现场（与缺省档逐字相同）后恢复 SIG_DFL 并 return，让 OS 用原始 fault PC
        //   写 `~/Library/Logs/DiagnosticReports/amayui-cli-*.ips`（口径见 runtime/memory.h）。
        //   ⛔ 只影响 host fault；guest fault 的 `_Exit(3)` 不变。⛔ 非 `--user-run` 仍是 `_Exit(4)`
        //   （测试 / 自动化口径不变）；`LIFT_HOST_FAULT_CRASH=0` 可显式压掉这次自动开启。
        lift::setHostFaultCrashReport(true);
    }
    // ★ `--help` 放到锁之后：`--user-run --help` 也能证明"锁在进程存活期间存在、退出后消失"
    //   （本进程立刻退出，锁由 RAII / atexit 删掉）。其余参数的错误仍在前面就 exit 2。
    if (help_requested) {
        usage(gui_target);
        return 0;
    }

    // =====================================================================================
    // ★ 配置载入 + 分层（父级裁决 2026-12-02/03）：`--flag` > 环境变量 > amayui.json > 内置缺省。
    //   · `hooks == nullptr`（CLI target）⇒ **一行都不跑**：不读配置、不弹窗、不做 appdata 缺省。
    //   · 位置：`--help` 之后（坏配置 / 未知参数不许遮 --help），audio/present 校验之前
    //     （config 的 `present` / `audio` 必须参与那两条校验）。
    // =====================================================================================
    const std::string exe_dir = exeDirOf(args.empty() ? std::string() : args[0]);
    bool app_bundle = false;
    const std::string dist_root = distRootOf(exe_dir, &app_bundle);
    lift::aot::AppConfig app_config;
    if (gui_target) {
        lift::aot::AppError cfg_err;
        if (!options.hooks->loadConfig(exe_dir, dist_root, &app_config, &cfg_err)) {
            return 2;
        }
    }

    // ★ C1b/C2：**插件 catalog 在 preflight 之前读**（C2 要在配置界面里列出随包清单 / 用户脚本）。
    //   这里只读 / 解析 / 核 sha；`app_config` 的启停过滤与用户目录拼路径留到 preflight 之后
    //   （`collectPluginPaths`），保证"界面里改的开关同一次启动生效"。
    //   ★ 失败面（C2）：不再在这里 `return 2` —— 把 `formatPluginIndexError` 的结果存进
    //     `in.plugins_fatal`，让 preflight 先弹框再失败；否则玩家双击
    //     发行包只能拿到 stderr 一行，而这是"最需要对话框"的错误。
    //   ★ CLI target（`gui_target == false`）⛔ 不读清单、不扫目录（行为逐字不变）。
    lift::plugin::PluginCatalog plugin_catalog;
    std::vector<lift::aot::AppPluginEntry> plugin_ui_entries;
    std::string plugin_ui_fatal;
    std::string plugin_ui_note;
    if (gui_target) {
        plugin_catalog = lift::plugin::loadPluginCatalog(dist_root);
        if (plugin_catalog.failed()) {
            plugin_ui_fatal = lift::plugin::formatPluginIndexError(plugin_catalog.error);
        } else {
            // `Ok` 时 `entries` / `resolved` 同序（`loadPluginCatalog` 的合同）；`DevBuild` 两者都空。
            plugin_ui_note = plugin_catalog.note;
            for (std::size_t i = 0; i < plugin_catalog.entries.size(); ++i) {
                const lift::plugin::PluginIndexEntry& entry = plugin_catalog.entries[i];
                const lift::plugin::ResolvedPluginEntry& resolved = plugin_catalog.resolved[i];
                lift::aot::AppPluginEntry ui_entry;
                ui_entry.id = entry.id;
                ui_entry.name = entry.name.empty() ? entry.id : entry.name;
                ui_entry.rel_path = entry.entry;
                ui_entry.path = resolved.path;
                ui_entry.source = lift::aot::AppPluginSource::Bundled;
                ui_entry.enabled =
                    !lift::aot::containsPluginId(app_config.plugins_disabled, entry.id);
                plugin_ui_entries.push_back(std::move(ui_entry));
            }
            // 用户来源只**列名**、不执行；`discovered` 已按配置形状过滤、同 stem 去重。
            const lift::plugin::UserPluginScan user_scan =
                lift::plugin::scanUserPlugins(dist_root, app_config.plugins_user_enabled);
            for (const std::string& path : user_scan.discovered) {
                const std::size_t slash = path.find_last_of("/\\");
                const std::string file_name =
                    slash == std::string::npos ? path : path.substr(slash + 1);
                const std::size_t dot = file_name.find_last_of('.');
                lift::aot::AppPluginEntry ui_entry;
                ui_entry.id = dot == std::string::npos ? file_name : file_name.substr(0, dot);
                ui_entry.name = file_name;
                ui_entry.rel_path = lift::aot::relativeToDistRootIfInside(dist_root, path);
                ui_entry.path = path;
                ui_entry.source = lift::aot::AppPluginSource::User;
                ui_entry.enabled =
                    lift::aot::containsPluginId(app_config.plugins_user_enabled, ui_entry.id);
                plugin_ui_entries.push_back(std::move(ui_entry));
            }
            plugin_ui_entries = lift::aot::dedupePluginEntries(std::move(plugin_ui_entries));
        }
    }

    // ---- env 层（只有 game_dir / exe 有 env；⛔ 不覆盖 CLI 显式值）----
    bool game_dir_env_set = false;
    if (!game_dir_set) {
        game_dir = envOr("AMAYUI_GAME_DIR");
        if (game_dir.empty()) game_dir = envOr("AMAYUI_INSTALL");
        game_dir_env_set = !game_dir.empty();
    }
    // ★ `exe` 的 env 也是**两个拼起来**（与 `--exe` 的缺省解析逐字同一口径；只有同时设了两个才不同）。
    ExeOrigin exe_origin = exe_set ? ExeOrigin::Cli : ExeOrigin::None;
    if (!exe_set) {
        const std::string env_exe = envOr("LIFT_AGE_EXE") + envOr("AMAYUI_AGE_EXE");
        if (!env_exe.empty()) {
            exe_path = env_exe;
            exe_origin = ExeOrigin::Env;
        }
    }

    // ---- config 层（仅当 CLI / env 都没给；相对路径按 distRoot，⛔ 不按 cwd）----
    if (app_config.has_game_dir && !game_dir_set && !game_dir_env_set) {
        game_dir = resolveAgainstDistRoot(dist_root, app_config.game_dir);
    }
    if (app_config.has_exe && exe_origin == ExeOrigin::None) {
        exe_path = resolveAgainstDistRoot(dist_root, app_config.exe);
        exe_origin = ExeOrigin::Config;
    }
    // ★ GUI 的 `exe` **文档缺省**（设计 `release-packaging.md` §4）：发行布局 =
    //   `<distRoot>/resources/age/AGE.EXE`。只在"CLI / env / config 都没给"时生效，
    //   且**仅 GUI** —— CLI 保持"不给 --exe 就按 cwd 候选"的既有链（⛔ 不改 CLI）。
    //   ★ 这条缺省必须存在：首启写出的配置即使暂时没有 `exe`，玩家机上也⛔ 不会回落到
    //     cwd 相对的 `corpus/...`（那是开发树的路径，发行包里必然不存在）。
    if (gui_target && exe_origin == ExeOrigin::None && exe_path.empty()) {
        exe_path = resolveAgainstDistRoot(dist_root, "resources/age/AGE.EXE");
        exe_origin = ExeOrigin::Default;
    }
    if (!appdata_set && app_config.appdata_mode == lift::aot::AppDataMode::Custom &&
        app_config.has_appdata_path && !app_config.appdata_path.empty()) {
        appdata_dir = resolveAgainstDistRoot(dist_root, app_config.appdata_path);
    }
    if (app_config.has_present && !present_set) {
        present_mode = app_config.present;
        present_set = true;
    }
    if (app_config.has_audio && !audio_set) {
        audio_mode = app_config.audio_mode;
        audio_set = true;
    }
    if (app_config.has_sound && !sound_set) {
        sound = app_config.sound;
        sound_set = true;
    }
    const std::string config_font_face =
        app_config.has_font_face ? app_config.font_face : std::string();
    // ★ GUI 内置缺省（发行入口双击要窗口 / 有声；CLI 缺省保持 headless / off / false）。
    if (gui_target) {
        if (!present_set) present_mode = "window";
        if (!audio_set) audio_mode = "sdl";
        if (!sound_set) sound = true;
    }

    // ★ GUI preflight（全部在字体 / GPU / `AotHost` 之前）：
    //   appdata 缺省（`<distRoot>/AppData`，缺目录就建、建不了 ⇒ exit 2）、game_dir 选择、
    //   mac `.app` 包完整性、写回 `amayui.json`。产品 GUI 没有 `--no-ui`：需要配置界面就弹。
    if (gui_target) {
        lift::aot::AppPreflightInput in;
        in.exe_dir = exe_dir;
        in.dist_root = dist_root;
        in.app_bundle = app_bundle;
        in.game_dir = game_dir;
        in.appdata_dir = appdata_dir;
        in.game_dir_from_override = game_dir_set || game_dir_env_set;
        in.appdata_from_override = appdata_set;
        in.config = app_config;
        in.plugins = std::move(plugin_ui_entries);
        in.plugins_fatal = std::move(plugin_ui_fatal);
        in.plugins_note = std::move(plugin_ui_note);
        lift::aot::AppPreflightResult out;
        lift::aot::AppError pf_err;
        if (!options.hooks->preflight(in, &out, &pf_err)) return 2;
        game_dir = out.game_dir;
        appdata_dir = out.appdata_dir;
        // ★ C2：界面里改完的启停表**立刻**写回 `app_config`（必须在本块之后、下面的
        //   `collectPluginPaths` 之前）—— 这是"本次启动生效"的唯一接点。
        app_config.plugins_disabled = out.plugins_disabled;
        app_config.plugins_user_enabled = out.plugins_user_enabled;
    }

    // ★ GUI 的 game_dir 硬校验（父级裁决：在 GPU bring-up 之前；CLI 不打开这条）。
    if (options.require_game_dir) {
        std::string why;
        if (!validateGameDir(game_dir, &why)) {
            std::fprintf(stderr,
                         "amayui: 没找到可用的游戏目录（%s）\n"
                         "  需要：游戏安装目录（含 AGE.EXE）。\n"
                         "  ⇒ 用 --game-dir <path>，或按 安装说明.md 填 %s\n",
                         why.c_str(), joinHostPath(dist_root, "amayui.json").c_str());
            return 2;
        }
    }

    // ★ **开发者读数的唯一门**（`--log-level info` 及以上；缺省 warn ⇒ 关）。
    //   为什么用 `--log-level` 而不是新开 `--readout`：那会与 `--log-level` 语义重叠
    //   （同一件事两个开关，且两者可以给出互相矛盾的"我现在要不要细节"）。`info` 本来就是
    //   "比 warn 多"的档；启动 readout（形状 / exe / PE 头与节表 / 导入模块表 / guest 地址空间 /
    //   vfs / 服务面 / probe / pin）与收口 readout（insns / frames / dispatch / table / region /
    //   present / recovery / window / skip-logo / synthetic / intrinsics / audio）都是**开发者读数**
    //   ⇒ 默认档只留"出错 / 警告（可操作）"、插件自己的日志，以及收口那 **1 行** `stop      :`
    //   （"这一跑怎么结束的"；判据允许的唯一一行）。
    const bool readout_detail = lift::logConfig().level >= lift::LogLevel::Info;

    // ★ `--cli-config` 的一行读数（**只在 `--log-level info` 及以上**；缺省档静默）：
    //   path = 实际读的文件；+N = 从 config 里拿到的 args 项数（不含 argv[0] / 显式 argv）。
    //   ⛔ 不改任何解析结果：这一行只回答"这一跑到底读了哪份 preset、展开出几条"。
    if (cli_config_info.triggered && readout_detail) {
        std::fprintf(stderr, "[cli-config] %s ⇒ +%zu args\n", cli_config_info.path.c_str(),
                     cli_config_info.arg_count);
    }

    // ★ S1：`--audio` 的值域判据**只有一份**（`runtime/audio_policy.h` 的 `parseAudioMode`）。
    //   ⛔ 不放宽成"认不出就当 off"：非法值仍 exit 2，并**点名合法值域**（人照它改）。
    const lift::AudioModeParse audio_parse = lift::parseAudioMode(audio_mode.c_str());
    if (!audio_parse.ok) {
        std::fprintf(stderr, "amayui-cli: --audio 的值非法：`%s`（%s）\n", audio_mode.c_str(),
                     audio_parse.error != nullptr ? audio_parse.error : "值域 = off / sdl");
        return 2;
    }

    // ---- `LIFT_INSTRUMENT=OFF` 档：`--profile` / `--frame-log` **响亮拒绝**（⛔ 不许静默 no-op）----
    //   ★ 为什么是 exit 2：OFF 档的每派发 / 每 shim 采样、逐帧 `[frame]` 打印在编译期就不存在；
    //     接受 `--profile` 却打出一张全零的表 = "以为在量、其实没量"（设计 §3.2 / §3.6）。
    //     `--frame-log` 同一条纪律：帧体被 `if constexpr` 编译掉，接受了却 0 行 = 同样的静默失效。
    //   ★ `--profile-slow-frames` 离开 `--profile` 没有时间轴 ⇒ 一并拒绝，并点名编译开关。
    if constexpr (!lift::kInstrument) {
        if (run_opts.profile || profile_slow_frames_set) {
            std::fprintf(stderr,
                         "amayui-cli: --profile / --profile-slow-frames 需要 LIFT_INSTRUMENT=ON 的"
                         "构建（当前二进制是 LIFT_INSTRUMENT=OFF：每派发 / 每 shim 仪器没有编译进来）\n");
            return 2;
        }
        if (run_opts.frame_log) {
            std::fprintf(stderr,
                         "amayui-cli: --frame-log 需要 LIFT_INSTRUMENT=ON 的构建（当前二进制是 "
                         "LIFT_INSTRUMENT=OFF：逐帧帧体没有编译进来）\n");
            return 2;
        }
        if (age_profile_set) {
            std::fprintf(stderr,
                         "amayui-cli: --age-profile 需要 LIFT_INSTRUMENT=ON 的构建（当前二进制是 "
                         "LIFT_INSTRUMENT=OFF：脚本派发钩子 / 帧边界没有编译进来）\n");
            return 2;
        }
    }

    // ---- `--profile-slow-frames`：**必须与 `--profile` 一起给**（⛔ 不静默忽略）----
    //   ★ 为什么是硬错而不是"自动打开 --profile"：那会让"我只想要这一张表"变成"整轮都背上采样
    //     profile 的取时税"，而这条表的墙钟读数是拿 `frame-ms`（`--profile` 的产物）当尺的
    //     ⇒ 两档不可分。⛔ 也不静默当没给：那正是"以为在量、其实没量"的失效形态。
    //   ★ 值 0 也算"给了"：显式关（与不给等价）仍必须带 `--profile`，判据只有一条。
    if (profile_slow_frames_set && !run_opts.profile) {
        std::fprintf(stderr,
                     "amayui-cli: --profile-slow-frames 需要同时给 --profile"
                     "（它的 wall_ms 就是 --profile 的 `frame-ms` 帧间差；0 = 关）\n");
        return 2;
    }
    // ★ `--age-profile-min-frame-ms` 离开 `--age-profile` 没有落点（它只过滤后者的输出行）。
    if (age_profile_min_frame_set && !age_profile_set) {
        std::fprintf(stderr,
                     "amayui-cli: --age-profile-min-frame-ms 需要同时给 --age-profile <path>"
                     "（0 = 不过滤，也仍然必须给 --age-profile）\n");
        return 2;
    }

#if LIFT_DEV_CONTROL
    // ---- 控制层参数校验：`--control-*` 只要给了一个就必须有 `--control-root` ----
    //   ★ 缺省（一个都不给）⇒ 控制层**完全不启动** ⇒ 默认档逐字节不变（判据 1）。
    //   ⛔ 不静默忽略 `--control-port`：那会让人以为在控制、其实端点没起来。
    //   ★ OFF 档整块不存在（`--control-*` 在解析循环里就是未知参数）。
    const bool control_any = !control_root.empty() || control_port_set || control_idle_set ||
                             control_orphan_set || control_predicate_set;
    if (control_any && control_root.empty()) {
        std::fprintf(stderr,
                     "amayui-cli: --control-port / --control-idle-timeout / --control-orphan-timeout / "
                     "--control-predicate-timeout 需要同时给 --control-root <dir>\n");
        return 2;
    }
#endif

    // =====================================================================================
    // `--plugin`（C2a）：互斥 + `--plugin-param` 的消费者检查
    //   ★ 两条都**启动即 exit 2**（不是运行期拒绝）：两条命令行的冲突必须在 GPU bring-up 之前判，
    //     否则用户会先看到一整屏 readout 再看到拒绝（测绘 §3.1 第 4 条 / D-C2-2）。
    // =====================================================================================
    if (!plugin_specs.empty()) {
#if LIFT_DEV_CONTROL
        if (control_any) {
            std::fprintf(stderr,
                         "amayui-cli: --plugin 与 --control-root 互斥（控制层的 click/move 也走"
                         "输入写预算；C4 统一控制面之后再放开）⇒ exit 2\n");
            return 2;
        }
#endif
        // ★ S3：`--ui` 已从 CLI 面删除（⇒ 未知参数 exit 2）；这里只剩插件自己的语义。
    } else if (plugin_param_count > 0) {
        // ★ F6：`--plugin-param` 是给插件的 ⇒ 没有 `--plugin` 时它**没有消费者**。
        //   ⛔ 不静默忽略（那会让"我明明传了参数、插件却没收到"变成无症状的错）。
        //   ★ 判据是**给了几个 flag**（⛔ 不是 `plugin_params.empty()`：`{}` 是合法覆盖、但没有消费者）。
        std::fprintf(stderr,
                     "amayui-cli: --plugin-param 需要同时给 --plugin <id|path>"
                     "（收到 %zu 个参数但没有插件）⇒ exit 2\n",
                     plugin_param_count);
        return 2;
    } else if (plugin_profile) {
        // ★ `--plugin-profile` 是给插件的 ⇒ 没有 `--plugin` 时它**没有消费者**（与 `--plugin-param`
        //   同一条 F6 口径）。⛔ 不静默忽略 —— 否则"我加了 flag、什么都没发生"是无症状的。
        std::fprintf(stderr,
                     "amayui-cli: --plugin-profile 是给插件的 ⇒ 必须同时给 --plugin <id|path>"
                     "（没有插件 ⇒ 没有可归因的入口）⇒ exit 2\n");
        return 2;
    }
    // =====================================================================================
    // S1：`--plugin <id|path>` 的解析（**parse 之后、GPU bring-up 之前**）
    //   ★ 路径形式原样交给 `initFromFile`（cwd 相对 / 绝对 / 装载失败 exit 2）；
    //     ⛔ id 只给 `--plugin`（`--ui` 已删，S3）。
    //   ★ id 只查两处**白名单根**（`<exeDir>scripts/plugins/` 与编译期 `LIFT_PLUGIN_DIR`）及其
    //     `routes/` 子目录（2026-11-28 插件布局 v2），⛔ 不查 `lib/`、⛔ 不递归其它子目录。
    //     ★ 保留 id `hud` 另查 `<exeDir>scripts/ui/hud.js` 与 `LIFT_UI_SCRIPT_DIR/hud.js`
    //       （`--overlay` 已删除；HUD 就是一个普通插件，见 help）。
    //   ★ 歧义 / 找不到都 exit 2（⛔ 不静默取第一个）；命中 ⇒ 换成**绝对路径**并打**一行**日志。
    // =====================================================================================
    // ★ 解析后的装载路径（顺序 = CLI 顺序；Path 形式 = spec 原样）。
    std::vector<std::string> plugin_paths;
    if (!plugin_specs.empty()) {
        lift::plugin::PluginResolveRoots roots;
        // ★ argv[0] 不含分隔符（PATH 搜索 / 裸命令名）⇒ `exeDirOf` 返回空 ⇒ **发行根整根跳过**，
        //   只查 `LIFT_PLUGIN_DIR`（开发回退；它由 CMake 注入、与 cwd 无关）。
        //   ⛔ 不回退到 cwd（那会让"从哪跑就装哪个脚本"变成隐变量）；纯解析器的
        //   `resolve/id-empty-exe-root` 用例钉住"空 exe 根 = 只剩 dev 根"。
        roots.exe_dir = exeDirOf(args.empty() ? std::string() : args[0]);
        roots.dev_dir = LIFT_PLUGIN_DIR;
        // ★ 保留 id `hud` 的开发回退根（`--plugin hud` 的解析根；发行侧由 exe_dir 派生）。
        roots.hud_dev_dir = LIFT_UI_SCRIPT_DIR;
        for (const std::string& spec : plugin_specs) {
            lift::plugin::PluginResolveResult resolved =
                lift::plugin::resolvePluginSpec(spec, roots);
            if (resolved.status == lift::plugin::PluginResolveResult::Status::Ambiguous) {
                std::fprintf(stderr,
                             "amayui-cli: --plugin id `%s` 命中 %zu 处（exit 2，⛔ 不静默取第一个）：\n",
                             resolved.id.c_str(), resolved.hits.size());
                for (const std::string& hit : resolved.hits) std::fprintf(stderr, "  %s\n", hit.c_str());
                std::fputs("  ⇒ 用路径形式指定唯一一份（含 `.` / `/` / `\\` 的写法一律按路径）\n", stderr);
                return 2;
            }
            if (resolved.status == lift::plugin::PluginResolveResult::Status::ReservedShadowed) {
                // ★ S2：⛔ 不静默让用户文件被内置件遮住（哪怕保留根里那份真的存在）。
                std::fprintf(stderr,
                             "amayui-cli: `hud` 是**保留 id**，但用户插件根里存在 hud.js"
                             "（exit 2；⛔ 不静默被内置件遮住）：\n");
                for (const std::string& hit : resolved.hits) std::fprintf(stderr, "  %s\n", hit.c_str());
                std::fputs("  ⇒ 给那份文件改名，或用**路径形式**指定你要装载的那一份\n", stderr);
                return 2;
            }
            if (resolved.status == lift::plugin::PluginResolveResult::Status::NotFound) {
                if (resolved.id == lift::plugin::kReservedHudId) {
                    std::fprintf(stderr,
                                 "amayui-cli: 找不到保留 id `hud`（exit 2；`--plugin hud` 的"
                                 "唯一解析入口）。搜索过：\n");
                    for (const std::string& candidate : resolved.searched) {
                        std::fprintf(stderr, "  %s\n", candidate.c_str());
                    }
                    std::fputs("  （发行布局 = <exe 目录>/scripts/ui/hud.js；开发回退 = LIFT_UI_SCRIPT_DIR/hud.js）\n",
                               stderr);
                    return 2;
                }
                std::fprintf(stderr,
                             "amayui-cli: --plugin 找不到 id `%s`（exit 2）。搜索过"
                             "（只查白名单根与它们的 routes/；⛔ 不查 lib/、不递归其它子目录）：\n",
                             resolved.id.c_str());
                for (const std::string& candidate : resolved.searched) {
                    std::fprintf(stderr, "  %s\n", candidate.c_str());
                }
                std::fputs("  （id 只匹配 ^[A-Za-z0-9_-]{1,64}$；候选 = <id>.js / <id>.ts / <id>.mts，"
                           "`.js` 优先；含 `.` / `/` / `\\` 的写法一律按路径，`.js` / `.ts` / `.mts` "
                           "后缀天然是路径）\n",
                           stderr);
                return 2;
            }
            if (resolved.kind == lift::plugin::PluginSpecKind::Id) {
                // ★ 一次性（⛔ 不周期）**开发者读数**：路径回显只在 `--log-level info` 时打。
                //   默认档一个字都不打（解析成功是正常路径，不是警告）；解析失败仍是 exit 2 +
                //   列出全部候选（那才是可操作的信息）。
                //   （保留 id `hud` 也走这一行，与普通 id 同形；用户口径 2026-11-25）。
                if (readout_detail) {
                    std::fprintf(stderr, "amayui-cli: --plugin id=%s ⇒ %s\n", resolved.id.c_str(),
                                 resolved.path.c_str());
                }
            }
            plugin_paths.push_back(resolved.path);
        }
    }
    // ★ 跨 spec 去重 = **装载器**的事（`PluginHost::initFromFiles` 按 canonical realpath warn + skip）。
    //   ⛔ 不在 CLI 面 exit 2：用户显式重复同一份是"无操作"，不是启动错误。

    // =====================================================================================
    // ★ C1b：**GUI target 的自动装载**（父级裁决 2026-12-03）
    //
    //   来源与顺序：CLI 显式（上面已解析）→ 随包清单（默认启用，`plugins.disabled` 稀疏禁用）
    //   → 用户脚本（`<distRoot>/plugins/*.ts|js|mts`，默认禁用，只有 `plugins.user_enabled` 命中才装）。
    //   去重 = `initFromFiles` 按 canonical realpath（上面那条注释）。
    //
    //   · 随包清单 = `<distRoot>/resources/plugins/index.json`（**唯一**枚举面；⛔ 不扫
    //     `resources/plugins/` 目录 —— 未列出的文件不会被执行）。
    //   · 用户脚本只**列名**、不执行；`<distRoot>/plugins/` 不存在是正常（开发机 / 没放脚本）。
    //   · 失败面：`resources/manifest.json` 在场 ⇒ 包必须完整；index 缺失 / 坏 / 缺件 / sha 不符
    //     ⇒ `fprintf` + exit 2（⛔ 不静默降级）。manifest 与 index 都缺 ⇒ 开发构建，一行说明、跳过。
    //   · **CLI target（`gui_target == false`）一个字节都不跑**：不读清单、不扫目录、行为逐字不变。
    //   · 顺序位置：CLI `plugin_paths` 解析完成之后、`PluginHost` 创建之前；preflight 已在这一段之前
    //     （C2 把界面改动写回 `app_config` 后，本段读到的就是**同一次启动**生效的状态）。
    // =====================================================================================
    if (gui_target) {
        const bool dev_build = plugin_catalog.devBuild();
        if (dev_build) {
            // 开发构建（`out/` 下没有 resources/）：**随包**来源不自动装载；显式 `--plugin` 行为不变。
            //   ★ 用户脚本来源与清单无关 ⇒ 仍走下面的 `collectPluginPaths`（设计 §1）。
            std::fprintf(stderr, "amayui: [plugin] %s\n", plugin_catalog.note.c_str());
            std::fflush(stderr);
        }
        if (dev_build || plugin_catalog.ok()) {
            for (const std::string& warning : plugin_catalog.warnings) {
                std::fprintf(stderr, "amayui: [plugin] 清单：%s\n", warning.c_str());
            }
            // ★ 过滤 + 拼路径（preflight 之后 ⇒ 读到的是**同一次启动**的 plugins.disabled /
            //   plugins.user_enabled；CLI 显式项已在 `plugin_paths` 里、排在最前）。
            const lift::plugin::PluginPathPlan plugin_plan = lift::plugin::collectPluginPaths(
                plugin_catalog, dist_root, app_config.plugins_disabled,
                app_config.plugins_user_enabled);
            for (const std::string& warning : plugin_plan.warnings) {
                std::fprintf(stderr, "amayui: [plugin] %s\n", warning.c_str());
            }
            for (const std::string& path : plugin_plan.paths) plugin_paths.push_back(path);

            // 一次性 readout（缺省档也不吵）：只在真的自动装了东西时打一行。
            if (!plugin_plan.bundle_ids.empty() || !plugin_plan.paths.empty()) {
                std::fprintf(stderr,
                             "amayui: [plugin] 自动装载：随包 %zu / 用户 %zu"
                             "（disabled %zu / user_enabled %zu）\n",
                             plugin_plan.bundle_ids.size(),
                             plugin_plan.paths.size() - plugin_plan.bundle_ids.size(),
                             app_config.plugins_disabled.size(),
                             app_config.plugins_user_enabled.size());
                std::fflush(stderr);
            }
        }
    }

    // ---- `--sound`：**接受**（⛔ 不 exit 2、⛔ 不改档位），默认档**一个字都不打** ----
    //   ★ 解释性文字（档位 / 读数在哪看 / WAV 口径 / 跟踪单号）只在 `--help`（`kAotSoundHelp`，
    //     `runtime/present_flags.h`）；运行期只在出错 / 警告时说话（用户的默认档判据）。
    //   ★ 硬事实仍由 `--sound` 自己成立：`configureAudio(…, sound)` ⇒ `AudioEngine` 的静音门
    //     （见下面 configureAudio 的调用点），判据是 CTest `aot-audio-wiring` 的 `muted=` 读数。

    // ---- `LIFT_FAULT_DUMP`：**解析在启动期**（早于 `AotHost::init` / 音频线程；fault 上下文只允许
    //   fprintf + committed() + memcpy）----
    // ★ 超限 ⇒ exit 2（⛔ 不静默截断：截断会让人以为 dump 完整）。未设 / 空 ⇒ count=0 ⇒ 零新增输出。
    {
        char dump_err[256] = {};
        if (!lift::initFaultDumpFromEnv(dump_err, sizeof(dump_err))) {
            std::fprintf(stderr, "amayui-cli: %s\n", dump_err);
            return 2;
        }
    }

#if LIFT_WATCH_BUILD
    // ---- `LIFT_WATCH`：同一条启动期口径（**早于** `AotHost::init` / 音频线程）----
    // ★ 只在 `LIFT_WATCH_BUILD=ON` 档存在（OFF 档解析器 / 观察点都不编 ⇒ 这个 env 根本不读）。
    // ★ 超限 / 语法错 ⇒ exit 2 并点名第几段与原因（⛔ 不静默截断 / 不静默当成普通段）。
    //   未设 / 空 ⇒ count=0 ⇒ 一条 watch 行都不打（ON 档热路径只剩一次 load + 分支）。
    {
        char watch_err[256] = {};
        if (!lift::initFaultWatchFromEnv(watch_err, sizeof(watch_err))) {
            std::fprintf(stderr, "amayui-cli: %s\n", watch_err);
            return 2;
        }
    }
#endif

    // ---- 呈现后端参数校验（口径**逐条**照已退役解释器臂的参数校验；⛔ 不发明第三种语义）----
    // ★ `--cursor-warp` 是**平台**能力：Linux / 其它平台没有实现 ⇒ 启动即拒绝（exit 2）。
    //   判据与文案与解释器臂**同一处**（`runtime/present_flags.h`），⛔ 不在这里另写一句。
    if (cursor_warp && !lift::hostCursorPlatformSupported()) {
        std::fprintf(stderr, lift::kCursorWarpUnsupportedFormat, "amayui-cli",
                     lift::hostCursorPlatformName());
        return 2;
    }
    if (present_mode != "headless" && present_mode != "window" && present_mode != "auto") {
        std::fprintf(stderr, "amayui-cli: --present 只能是 headless / window / auto（收到 %s）\n",
                     present_mode.c_str());
        return 2;
    }
    const bool present_window_flag = present_driver_set || present_vsync_set || present_hidden ||
                                     present_screenshot_set || cursor_warp || ui_input_set;
    if (present_screenshot_frame != 0 && present_screenshot.empty()) {
        std::fprintf(stderr, "--present-screenshot-frame 需要同时给 --present-screenshot <path>\n");
        return 2;
    }
    if (present_mode == "headless" && present_window_flag) {
        std::fprintf(stderr, lift::kHeadlessRejectsWindowFlagsFormat, lift::kWindowFlagsAot);
        return 2;
    }
    if (present_mode != "headless" && present_driver.find("software") != std::string::npos) {
        std::fprintf(stderr,
                     "amayui-cli: ⚠ --present-driver 含 software ⇒ 这是**软件渲染**，不是 GPU 路径"
                     "（只用于测试 / 诊断）\n");
    }

    // ---- 字体配置：`--baseline-lift` / `--baseline-lift-by-size` / `--std-font`（`--jp-font` 别名）----
    //   ★ 必须在**任何** `FontEngine` / `SdlWindow` 使用之前：`SdlWindow::init` 会为
    //     插件 render（`--plugin hud` 等）建 `FontEngine`（R5），`AotHost` 里也有引擎 ⇒ 晚于它就不再是"缺省配置"。
    //   ★ **标准 face 缺省装配**（用户口径 2026-11-28）：没给 `--std-font` / `--jp-font` 时，
    //     按 `defaultStdFontPath()` 找（LIFT_STD_FONT_PATH → YuGothM.ttc → msyh.ttc）。
    //     找到 ⇒ 写进 `cfg.std_path`；找不到 ⇒ 不写（`Std` 在首次使用时退回 Host + 一行 warn）。
    //     ★ `fontDefaultConfig()` **不改**（单测 / 直接构造 `FontEngine` 仍为空）⇒ 既有像素断言不变。
    //   ★ **主 face 的运行期解析**（子单 REQ-01M8S8T5…）：`--font-face` > config `font.face` >
    //     `<distRoot>/fonts/Amayui-CN_cnjp.ttf` > `LIFT_HOST_FONT_PATH`（开发构建缺省）。
    //     前两项"给了但不存在" ⇒ exit 2；全都不在 ⇒ exit 2 并列出试过的路径（⛔ 不静默无字）。
    //     ★ 位置在**任何** `FontEngine` / `SdlWindow` / `AotHost` 之前（GPU bring-up 之前）。
    {
        std::vector<std::string> font_tried;
        std::string font_why;
        const std::string compiled_default = lift::fontDefaultConfig().regular_path;
        const std::string resolved_face =
            resolveHostFontFace(font_face, config_font_face, dist_root, compiled_default, &font_tried,
                                &font_why);
        if (resolved_face.empty()) {
            std::fprintf(stderr, "amayui-cli: 找不到可用的主字体（%s）。试过：\n",
                         font_why.c_str());
            for (const std::string& candidate : font_tried) {
                std::fprintf(stderr, "  - %s\n", candidate.c_str());
            }
            std::fprintf(stderr,
                         "  ⇒ 用 --font-face <绝对路径>，或把主字体放到 %s，"
                         "或在 amayui.json 写 font.face\n",
                         joinHostPath(joinHostPath(dist_root, "fonts"), "Amayui-CN_cnjp.ttf").c_str());
            return 2;
        }
        if (!std_font_set) {
            std_font = defaultStdFontPath();
            std_font_set = !std_font.empty();
        }
        // ★ 落地：`regular_path = resolved` 且**清空** `bold_path`（让 `fontSetConfig` 按
        //   `-Bold.ttf` 重新派生；⛔ 不清就会继续指 `fontDefaultConfig()` 的旧粗体路径）。
        lift::FontConfig cfg = lift::fontDefaultConfig();
        cfg.regular_path = resolved_face;
        cfg.bold_path.clear();
        if (baseline_lift_set) cfg.baseline_lift = baseline_lift;
        if (baseline_lift_by_size_set) cfg.baseline_lift_by_size = baseline_lift_by_size;
        if (std_font_set) cfg.std_path = std_font;
        lift::fontSetConfig(cfg);
    }

    // =====================================================================================
    // 显示 / GPU 光栅化后端（真源是已退役解释器臂的**同一条**路径）
    //
    // ★ `--present headless` **不是"没有窗口"**：解释器也建一个**隐藏**窗口来拿 GPU device
    //   （已退役解释器臂的同一条），因为 GPU 是**唯一**的光栅实现 —— 拿不到它，`d3d9_pipeline.cpp:3983`
    //   会整批拒批，3D 一个像素都不画（W0 C10 Ⓐ）。⇒ 本臂两个档位都建窗口，只有 visible/hidden 之分。
    // ★ 无 GPU ⇒ **拒绝启动**（与解释器同一条硬失败，⛔ 没有"这一轮先不画"的降级）。
    // =====================================================================================
    std::unique_ptr<lift::SdlWindow> display;
    {
        lift::SdlWindowOptions wopt;
        wopt.title = "amayui-cli";
        wopt.driver_list = present_driver;
        wopt.vsync = present_vsync != 0;
        // headless / --present-hidden ⇒ 隐藏窗口（`--present headless` 不出现可见窗口）。
        wopt.hidden = present_mode == "headless" || present_hidden;
        wopt.screenshot_path = present_screenshot;
        wopt.screenshot_frame = present_screenshot_frame;
        // ★ 与解释器臂同一个字段（已退役解释器臂同一个字段）：缺这一行 ⇒ sink 恒 `cursor_warp=false`
        //   ⇒ `hostCursorWarpEnabled()` 恒假 ⇒ shim 只改虚拟光标（用户看到的"不会移动鼠标"）。
        wopt.cursor_warp = cursor_warp;
        // ★ 叠层只由插件 `render` 打开（`--plugin hud` / `--plugin adv-jp-hover` …）：
        //   AOT 臂**没有** `--overlay` CLI 入口（2026-11-28 删除）⇒ 内部 hud / `ui_script` 回退
        //   一律不开（字段缺省 = false / 空 ⇒ sink 不装默认 hud）。
        //   `--present headless` 已在上面按 `present_window_flag` 拒绝。
        // ★ S9：注入点击的叠层路由模式（`--ui-input=consume|pass`；缺省 Consume）。
        //   没有叠层脚本 ⇒ sink 那边根本不装 router ⇒ 两种模式都是无害 no-op。
        wopt.ui_input = ui_input_mode;
        // ★ `--scale` 只交给**窗口档**：`--present headless` 的隐藏离屏窗口保持 1280×720
        //   （= `--scale` 对 headless 无副作用；不设它 ⇒ 不查 DPI、不改窗口尺寸）。
        if (present_mode != "headless") wopt.scale = scale_spec;
        wopt.raster_gpu = true;
        auto sdl = std::make_unique<lift::SdlWindow>();
        std::string werr;
        bool ok = sdl->init(wopt, &werr);
        if (!ok && present_mode == "auto") {
            // `--present auto`：可见窗口打不开（无桌面）⇒ 退到隐藏的离屏窗口（GPU 仍必须成立）。
            std::fprintf(stderr,
                         "amayui-cli: --present auto：可见窗口打不开（%s）⇒ 改用隐藏的离屏窗口\n",
                         werr.c_str());
            if (!present_screenshot.empty()) {
                std::fprintf(stderr, "  ⚠ --present-screenshot 不会产出（没有可见窗口可抓）\n");
            }
            wopt.hidden = true;
            werr.clear();
            ok = sdl->init(wopt, &werr);
        }
        // ★ "我开了但没生效"必须响亮一次（与解释器臂同一句话、同一判据；见
        //   `runtime/present_flags.h`）：`--present-hidden` 与 auto 的隐藏回退走同一条 stderr warn。
        //   ⛔ 不改成 exit 2：隐藏窗口是有意的无窗口复现档（已退役解释器臂的同一裁决）。
        if (ok && lift::cursorWarpState(cursor_warp, lift::hostCursorPlatformSupported(), wopt.hidden) ==
                      lift::CursorWarpState::OnButHidden) {
            std::fputs(lift::kCursorWarpHiddenWarn, stderr);
        }
        if (!ok || !sdl->rasterActive()) {
            // ★ 标题按 `ok` 分（原因行照打，⛔ 不吞）：
            //   · `!ok` = `SdlWindow::init` 拒绝 ⇒ 窗口 / 字体（插件 render 的宿主字体，R5）/ GPU device；
            //   · `ok && !rasterActive` = device 建出来了但光栅后端没激活 ⇒ 这才是"没有可用的 GPU 后端"。
            //   ⛔ 不改 exit 2、不改判据（`lift/no-gpu-refuses-start` 仍靠"拒绝启动" + 原因里的 GPU 文案）。
            if (!ok) {
                std::fprintf(stderr,
                             "amayui-cli: 拒绝启动 —— 窗口/字体初始化失败\n"
                             "  原因：%s\n"
                             "  请检查：\n"
                             "    · 插件的 render（`--plugin hud` 等）需要宿主字体（`LIFT_HOST_FONT_PATH`，缺 ⇒ 硬错、\n"
                             "      ⛔ 不静默画空白）与可用的 HUD 脚本（hud.js 的语法错 / 找不到入口\n"
                             "      也走这一处）；\n"
                             "    · 窗口 / GPU device 是否建得出来（Windows: D3D12 / Vulkan；macOS: Metal）；\n"
                             "    · 是否在**没有桌面**的环境里跑（远程会话 / 服务 / `SDL_VIDEODRIVER=dummy`）。\n",
                             werr.empty() ? "窗口初始化失败（SDL 没有给出原因）" : werr.c_str());
                return 2;
            }
            std::fprintf(stderr,
                         "amayui-cli: 拒绝启动 —— 没有可用的 GPU 光栅化后端\n"
                         "  原因：GPU device 建出来了，但光栅化后端未激活（`rasterActive()==false`）\n"
                         "  本线只有 GPU 一个光栅实现（CPU 光栅已退休）；没有 GPU 就不启动。\n"
                         "  请检查：\n"
                         "    · 图形后端 / 驱动是否可用（Windows: D3D12 / Vulkan；macOS: Metal）；\n"
                         "    · 是否在**没有桌面**的环境里跑（远程会话 / 服务 / `SDL_VIDEODRIVER=dummy`）：\n"
                         "      SDL 必须先初始化视频子系统才能建 GPU device ⇒ 这种环境请换到有桌面的会话里跑。\n"
                         "  ⛔ 本线不提供无 GPU 时的降级路径（`--present headless` 也要 GPU）。\n");
            return 2;
        }
        display = std::move(sdl);
    }
    // ★ 指向那个窗口对象的**稳定**指针：window 档位稍后把 `display` move 进 presenter 的 sink，
    //   但对象本身仍活着（所有权转给 presenter）⇒ describe() / attachWindowManager / 事件泵都走它。
    lift::SdlWindow* const sdl_display = display.get();

    // ---- 定位执行源（与 emulator-lift 同一套顺序；⛔ 不回退到安装树里的加壳原件）----
    std::vector<std::string> tried;
    {
        std::string resolved;
        if (!resolveExePath(exe_path, exe_origin, &resolved, &tried)) {
            std::fprintf(stderr, "amayui-cli: 找不到执行源（拆壳件的字节）。找过：\n");
            for (const std::string& t : tried) std::fprintf(stderr, "  - %s\n", t.c_str());
            if (gui_target) {
                // ★ 发行入口的错误面：⛔ 不提 cwd / git lfs（玩家机上没有开发树）。
                std::fprintf(stderr,
                             "  发行包缺执行源：请确认 %s 随包分发，或在 amayui.json 写 exe。\n",
                             joinHostPath(joinHostPath(dist_root, "resources/age"), "AGE.EXE").c_str());
            } else {
                std::fprintf(stderr, "  用 --exe <path> 指定，或先 `git lfs pull`（入库件在 corpus/assets/age/）。\n");
            }
            return 2;
        }
        exe_path = resolved;
    }

    // ---- guest 文件系统的根：env / config 已在分层点填好；这里只剩 dev 构建的硬编码探测 ----
    // ★ 发行版（GUI）⛔ 不猜路径：`options.dev_game_dir_probe` 由 CLI target 显式传入
    //   （`E:\Games\Eushully\天結`），GUI 传空 ⇒ 探测链整条不跑。
    if (game_dir.empty() && !options.dev_game_dir_probe.empty()) {
        if (hostFileExists(options.dev_game_dir_probe + "\\AGE.EXE")) {
            game_dir = options.dev_game_dir_probe;
        }
    }

    lift::aot::AotHost host;
    std::string err;

    // ---- ① 平台 + guest 地址空间 + 宿主服务装配 ----
    if (!host.init(&err)) {
        std::fprintf(stderr, "amayui-cli: 宿主装配失败：%s\n", err.c_str());
        return 1;
    }
    // ---- ①' S1/S2：CLI 的音频三参数落到音频引擎（`init` 里的缺省是 `configure(off,"",false)`）----
    //   ★ 位置：`init()` 之后、`run()` 之前（`AudioEngine::configure` 要求"还没 begin"）。
    //   ★ 缺省档（不给 `--audio` / `--audio-dump` / `--sound`）⇒ 这里是 `configure(off,"",false)`，
    //     与 `init()` 里那次逐位相同 ⇒ 默认档输出逐字不变。
    if (!host.configureAudio(audio_parse.mode, audio_dump, sound, &err)) {
        std::fprintf(stderr, "amayui-cli: 音频后端 configure 失败：%s\n", err.c_str());
        return 1;
    }
    // ★ GPU 光栅化后端：**必须在第一条 guest 指令之前**接到宿主服务上（口径已退役解释器臂的
    //   `machine.setGpuRaster(display->gpuRaster())`）。d3d9 / DDraw 的第一件事就是查它；
    //   拿不到 ⇒ `d3d9_pipeline.cpp:3983` 整批拒批（3D 一个像素都不画，`~4544` 不再 CPU 重放）。
    host.setGpuRaster(sdl_display->gpuRaster());
    // ★ VFS 的三条配置必须在 loadImage/prepare 之前（prepare 里的 `setupProcessStructures` 会用
    //   `vfs.guestExePath()` 与 `vfs.guestEnvironment()` 造 guest 的命令行 / 环境块）。
    if (!game_dir.empty()) host.vfs().setGameDir(game_dir);
    if (!appdata_dir.empty()) host.vfs().setAppDataDir(appdata_dir);
    if (!guest_root.empty()) host.vfs().setGuestRoot(guest_root);
    // ★ C7：只读安装树内容缓存（口径见 `runtime/vfs.h` 的 C7 段）。`--vfs-cache-mb` 只改预算；
    //   "这条路径该不该缓存"的判据在 shim（纯读 + OPEN_EXISTING + 写覆盖层 + 安装树之下）。
    //   ⚠ 没有 `--appdata` 时缓存**天然不生效**（安装树那时是可写目标，只读前提不成立）。
    if (vfs_cache_mb_set) host.vfs().setReadCacheBudgetMb(vfs_cache_mb);  // 缺省已在 Vfs 里 = 256 MiB
    // ★ C5：安装树目录索引（口径见 `runtime/vfs.h` 的 C5 段）。`--vfs-dir-index 0` 只供 A/B 与守卫；
    //   "能不能用"还要看 `--appdata`（安装树只读那条前提在 `Vfs::dirIndexUsable()` 里）。
    host.vfs().setDirIndexEnabled(vfs_dir_index);

    // ---- ①'' 读侧 bundle（发行方只读件）+ 清单缺件硬错 ----
    //   `REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`：位置在 VFS 的三条根之后、`loadImage` / `prepare` 之前
    //   （guest 初始化会用到 VFS；此段不碰任何 guest 字节）。
    //   启用 / 要求规则见 `resolveBundleStartup`；缺目录 / 缺清单 / 清单坏 / 缺件 ⇒ exit 2，
    //   ⛔ 不静默回退到玩家安装根里的日文 / 旧汉化文件。
    {
        const std::string config_bundle_dir =
            app_config.has_bundle_dir ? app_config.bundle_dir : std::string();
        // ★ 清单里 `fonts/…` 这类"不在 bundle 之下"的条目按 **distRoot** 直接读 ⇒ 这里必须与
        //   `setBundleDir` 的绝对化口径一致（否则相对 argv[0] 时 verify 的 `lexically_relative` 失效）。
        const std::string bundle_dist_root = lift::aot::absoluteHostText(dist_root);
        const lift::aot::BundleStartup bs = lift::aot::resolveBundleStartup(
            bundle_dir_arg, bundle_dir_set, config_bundle_dir,
            /*app_bundle_required=*/options.hooks != nullptr && app_bundle, bundle_dist_root);
        if (!bs.error.empty()) {
            std::fprintf(stderr, "amayui-cli: %s\n  ⇒ 拒绝启动（exit 2）\n", bs.error.c_str());
            return 2;
        }
        if (!bs.dir.empty()) {
            host.vfs().setBundleDir(bs.dir);
            const lift::BundleManifestReport rep = lift::verifyBundleManifest(host.vfs(), bundle_dist_root);
            if (rep.status == lift::BundleManifestStatus::Fatal) {
                if (rep.problems.empty()) {
                    lift::aot::printBundleFatal(rep);
                } else {
                    lift::aot::printBundleFailure(rep);
                }
                return 2;
            }
            if (rep.status == lift::BundleManifestStatus::Ok) lift::aot::printBundleOkOneLine(rep);
        }
    }

    // ---- ② 载入 PE（**先核对 D1 的 pin**，再映射进 guest）----
    if (!host.loadImage(exe_path, &err)) {
        if (host.pinMismatch()) {
            // ★ D1：打印两个哈希 + exit 2（⛔ 不降级、不警告后继续）。
            std::fprintf(stderr, "amayui-cli: exe pin 核对失败\n%s\n", err.c_str());
            return 2;
        }
        std::fprintf(stderr, "amayui-cli: 载入 PE 失败（%s）：%s\n", exe_path.c_str(), err.c_str());
        return 1;
    }

    // ---- ③ 装配 guest 进程结构 + shim + cpu 初始寄存器 ----
    if (!host.prepare(&err)) {
        std::fprintf(stderr, "amayui-cli: 平台 bring-up 失败：%s\n", err.c_str());
        return 1;
    }

    // ---- ③'' 控制层输入队列的装配（`WindowManager` = 唯一状态源）----
    //   ★ **只在 `control_any` 时构造 / 装配** ⇒ 不给 `--control-*` 的运行读点只付一条判空、
    //     输出逐字节不变（`control_input` 的 `nullptr` = 没有输入队列）。
    //   ★ `click` / `move` 的施加点是它的 `atPoint`（guest 读点），控制线程与 `serve()` 都不碰 guest。
    //     代价：控制层运行时每个输入读点多两次计数器自增（⛔ 不打印、不改 guest 行为）。
    //   ★ ⛔ 不装在 `aot_run.cpp` / `machine.cpp` 里（守卫 ① 钉住那几个词 = 0 命中）。
    //   ★ **回调边界**（闸门 ②′）：帧线是**拉取** `presenter.frameCount()`（Present 完成计数）
    //     ⇒ 抬起必须在按下之后跨过一个完整 guest 回调。⛔ 缺了这条线 = 抬起永不放行
    //     （`frames` 恒 0），所以装配点必须同时 `setFrameSource` + `requireCallbackBoundary`。
#if LIFT_DEV_CONTROL
    lift::ControlInput control_input;
    if (control_any) {
        // ★ 暂停补偿：守卫钟 = 宿主单调毫秒 − 累计暂停毫秒（暂停不该把兜底窗口走掉）。
        control_input.attachClock(&host.clock());
        control_input.setFrameSource(&host, &presentFrameCount);
        control_input.requireCallbackBoundary();
        host.cpu().windows->setControlInput(&control_input);
    }
#endif

    // ---- ③''' `--plugin` 装配（C2a / 多插件）：编译 + 沙箱 → guest 内存 → 读点观察者 → 停止请求 ----
    //   ★ 位置与控制层输入队列的装配同一处（`init()` / `prepare()` 之后、`run()` 之前）：
    //     两条命令面互斥（D-C2-2），所以这里只有一条会装配。
    //   ★ 顺序照测绘 §3.3：`init`（= 编译 + 沙箱，⛔ 不调 start）→ `attachMemory`（Edit/Read）→
    //     `setReadPointObserver`（装配点必须在**循环外**）→ `stop_requested`。
    //   ★ **多 `--plugin`**（用户口径：所有插件共享**一个** QJS context；N 个自注册 module）：
    //     一个 `PluginHost` / 一份 queue / executor / config；`start` / `render` / `ctx.at` 都按
    //     注册顺序在同一个 context 里跑。
    //   ★ ⛔ 不装在 `aot_run.cpp` / `machine.cpp`（守卫：执行循环里 0 命中 pump 词）。
    //   ★ `plugin_quit` / `plugin_stop_source` / `plugin_exit_code` 声明在 `plugin_host` 之后 ⇒
    //     先于 host 析构（host 的 `stop_flag_` 等不悬垂）；
    //     窗口 sink 只持有 host 的指针，run 收口时已 `releaseOverlayScript`。
    // ★ **一个** `PluginHost`（一个 QJS context + N 个自注册 module）。全部 `--plugin` 共享它。
    std::unique_ptr<lift::plugin::PluginHost> plugin_host;
    bool plugin_quit = false;
    // ★ `ctx.quit()` / `ctx.exit()` 的**归因槽**（`AotRunOptions::stop_source` / `stop_code`）。
    //   0 = none / 1 = quit / 2 = exit；写点只有 `PluginHost::quit()` / `PluginHost::exit()`。
    std::uint8_t plugin_stop_source = lift::aot::kStopSourceNone;
    int plugin_exit_code = 0;
    if (!plugin_paths.empty()) {
        plugin_host = std::make_unique<lift::plugin::PluginHost>();

        // ★ per-plugin profile（`--plugin-profile`）：**必须在 `initFromFiles` 之前**设
        //   （装载期定值：`registerPlugin` 按它决定要不要建账；`start` 在 `startAll` 里更晚才跑）。
        plugin_host->setPluginProfile(plugin_profile);

        // ★ ⓪ `ctx.mountScriptBins` 的 VFS 接线（virtual 后端；非拥有）。必须在 `startAll` 之前：
        //   插件的 `start()` 要在引擎 boot / `*.AAI` 枚举之前把虚拟 AAI/ALF 挂进去。
        plugin_host->attachVfs(&host.vfs());
        // ★ ⓪-b `ctx.mountScriptFiles` 的分发文件根：`<distRoot>/plugin-bins`（开发树 / 发行树都是
        //   这一条 + 插件模块目录的 `bins/` 兜底）。同样必须在 `startAll` 之前。
        plugin_host->setScriptFileRoot(joinHostPath(dist_root, "plugin-bins"));

        // ★ ① `ctx.appdata`：根由宿主绝对化（`Vfs::setAppDataDir` 存的是 CLI 原串）。
        //   没有 `--appdata` ⇒ `available=false`（正常）；根不可用 / 落在安装树 ⇒ 一行 warn + 继续
        //   —— 插件能力缺失不是启动失败（⛔ 不 exit 2）。
        {
            std::string appdata_err;
            if (!plugin_host->attachAppData(appdata_dir, game_dir, &appdata_err)) {
                std::fprintf(stderr, "amayui-cli: [plugin] ctx.appdata 不可用：%s\n",
                             appdata_err.c_str());
            }
        }
        // ★ ② `ctx.config`（2026-11-25）：`<--appdata>/plugin-config.json`（appdata 根；⛔ 不在 SAVE/）。
        //   ★ 必须在 `initFromFiles` **之前**读：配置文件的形状坏 = **装载失败**（exit 2，与
        //   `--plugin-param` 形状错误同口径），⛔ 不像 appdata 那样降级。
        {
            std::string config_err;
            if (!plugin_host->attachConfig(&config_err)) {
                std::fprintf(stderr, "amayui-cli: --plugin 配置装载失败（exit 2）：%s\n",
                             config_err.c_str());
                return 2;
            }
        }
        // ★ ②' `--plugin-param` 的覆盖层：**attachConfig 之后、initFromFiles / start 之前**装进内存。
        //   多个 flag 按 CLI 出现顺序浅合并（`applyOverlay` 每次只改覆盖层，⛔ 不标脏 / 不写盘）。
        for (const auto& overlay : plugin_param_overlays) {
            std::string overlay_err;
            if (!plugin_host->applyConfigOverlay(overlay, &overlay_err)) {
                std::fprintf(stderr, "amayui-cli: --plugin-param 覆盖失败（exit 2）：%s\n",
                             overlay_err.c_str());
                return 2;
            }
        }
        // ★ ③ B / C（2026-11-28）：`ctx.patch` 的 ADV 日文反查索引。显式 `--overlay-index` **最高**；
        //   缺省按 `hasOverlayManifest` 上方那张顺序表自动找（第一个有 manifest.json 的目录胜出）。
        //   ★ **在 `initFromFile` 之前**装。目录只解析 / 打印**一次**，每个 host 各自 attach
        //   （独立实例、同一 dir；懒加载）。给了但清单缺失 / 坏 ⇒ 一行 warn + 继续
        //   （插件能力缺失不是启动失败，⛔ 不 exit 2 —— 与 appdata 同口径）；全都没找到 ⇒
        //   available=false + reason（同样不 exit）。
        std::string patch_dir;
        {
            patch_dir = overlay_index_dir;
            if (!patch_dir.empty()) {
                std::fprintf(stderr, "amayui-cli: --overlay-index ⇒ %s\n", patch_dir.c_str());
                std::fflush(stderr);
            } else {
                struct OverlayIndexCandidate {
                    std::string dir;
                    std::string origin;
                };
                std::vector<OverlayIndexCandidate> candidates;
#ifdef LIFT_ADV_OVERLAY_DIR
                candidates.push_back({lexicalHostPath(LIFT_ADV_OVERLAY_DIR), "LIFT_ADV_OVERLAY_DIR"});
#endif
                const std::string exe_dir = exeDirOf(args.empty() ? std::string() : args[0]);
                if (!exe_dir.empty()) {
                    const char* rel[] = {
                        "../../../dist/adv-overlay",
                        "../../dist/adv-overlay",
                        "../dist/adv-overlay",
                        "dist/adv-overlay",
                        "scripts/plugins/adv-overlay",
                    };
                    for (const char* r : rel) {
                        candidates.push_back(
                            {lexicalHostPath(joinHostPath(exe_dir, r)), std::string("<exeDir>/") + r});
                    }
                }
                for (const OverlayIndexCandidate& candidate : candidates) {
                    if (hasOverlayManifest(candidate.dir)) {
                        patch_dir = candidate.dir;
                        break;
                    }
                }
                if (patch_dir.empty()) {
                    std::fprintf(stderr,
                                 "amayui-cli: [plugin] ctx.patch 不可用：没给 --overlay-index，"
                                 "按 exe 目录 / 编译期根也没找到 manifest.json（available=false）\n");
                    for (const OverlayIndexCandidate& candidate : candidates) {
                        std::fprintf(stderr, "  [missing] %s（%s）\n", candidate.dir.c_str(),
                                     candidate.origin.c_str());
                    }
                } else {
                    std::fprintf(stderr, "amayui-cli: --overlay-index ⇒ %s\n", patch_dir.c_str());
                }
                std::fflush(stderr);
            }
        }
        if (!patch_dir.empty()) {
            std::string patch_err;
            if (!plugin_host->attachPatchIndex(patch_dir, &patch_err)) {
                std::fprintf(stderr, "amayui-cli: [plugin] ctx.patch 不可用：%s\n",
                             patch_err.c_str());
                std::fflush(stderr);
            } else {
                // 部分可用（manifest 有 mismatch）也要说出来：那是"有些脚本查不到"的唯一消息面。
                const std::string patch_note = plugin_host->patchReason();
                if (!patch_note.empty()) {
                    std::fprintf(stderr, "amayui-cli: [plugin] ctx.patch：%s\n",
                                 patch_note.c_str());
                    std::fflush(stderr);
                }
            }
        }
        // ★ ④ 装载（**一个 context**：内置 settings 先求值，再按 CLI 顺序求值 entry）。
        //   任一失败 ⇒ 整体 exit 2（⛔ 不降级成"装了 N-1 个"）。
        //   ★ 发行布局的 builtin `settings` 在 `<distRoot>/resources/plugins/settings.ts`（GUI target
        //     显式给根；候选顺序 = 显式根 → 旧 `<exeDir>/scripts/plugins` → `LIFT_PLUGIN_DIR`）。
        if (gui_target) {
            plugin_host->setPluginRoot(joinHostPath(joinHostPath(dist_root, "resources"), "plugins"));
        }
        std::string plugin_err;
        if (!plugin_host->initFromFiles(plugin_paths, plugin_params, host.uiHostOps(), &plugin_err,
                                        exeDirOf(args.empty() ? std::string() : args[0]))) {
            std::fprintf(stderr, "amayui-cli: --plugin 装载失败（exit 2）：%s\n",
                         plugin_err.c_str());
            return 2;
        }
        plugin_host->syncSettingsSchema();
        // ★ Edit / EngineRead：`host.cpu().mem`（`init()` 之后才可读）。
        // ★ `heap` 一并接上：`tick.edit.global.set("string", …)` 的记录级写要用**同一个** guest 堆
        //   （引擎 `operator new` → `HeapAlloc` → `GuestHeap`，见 `writeGlobalString` 的头注）。
        plugin_host->attachMemory(*host.cpu().mem, host.cpu().heap);
        // ★ **回调边界**（2026-11-22）：插件 executor 与控制层输入队列走**同一条**帧线 ——
        //   `presenter.frameCount()`（`present.cpp` 在 `++frame_count_` 同一刻 +1；拉取）。
        plugin_host->executor().setFrameSource(&host, presentFrameCount);
        // ★ ⑤ stop 汇总（**必须在 start 之前**：`start` 里就可能 `ctx.quit` / `ctx.exit`）。
        //   `setStopBridge` 一次给出三个槽：共享 stop 位 + 停因来源 + exit code。
        plugin_host->setStopBridge(&plugin_quit, &plugin_stop_source, &plugin_exit_code);
        if (plugin_host->script() != nullptr && plugin_host->script()->hasStart()) {
            run_opts.stop_requested = &plugin_quit;
            run_opts.stop_detail = "plugin: quit";
            run_opts.stop_source = &plugin_stop_source;
            run_opts.stop_code = &plugin_exit_code;
        }
        // ★ ⑥ 按注册顺序逐个 `start(ctx)`（**加载期**；任一失败 ⇒ exit 2，⛔ 不强行启动）。
        if (!plugin_host->startAll(&plugin_err)) {
            std::fprintf(stderr, "amayui-cli: --plugin start 失败（exit 2）：%s\n",
                         plugin_err.c_str());
            return 2;
        }
        // ★ ⑦ 读点观察者：**一个** host（`WindowManager` 只收一个观察者）。
        host.cpu().windows->setReadPointObserver(plugin_host.get());
        // ★ ⑨ D-C2-5：有 `render` 但 headless ⇒ **允许**执行（`render` 永不调用），一次性 stderr 说明。
        //   ⛔ 不 exit 2：CLI 阶段还不知道模块有没有 render；启动后知道了也只警告一次。
        if (present_mode == "headless" && plugin_host->script() != nullptr &&
            plugin_host->script()->hasRender()) {
            std::fputs("[plugin] render is defined but no window; it will not be called\n", stderr);
            std::fflush(stderr);
        }
        // ★ ⑩ D2（2026-11-25）：HUD（`--plugin hud`）的 `host.config` 也必须有桥（同一个 `PluginHost`）。
        host.setConfigBridge(plugin_host->config());
    }

    // ---- ③' AGERC.DLL：真实 guest 模块（口径同已退役解释器臂 `main.cpp`：`--game-dir` 下那份，走 VFS 解析）----
    //   ★ 缺它不是"可选项"：guest 启动早期就 `LoadLibraryA("AGERC.DLL")`，没有镜像 ⇒ 返回 0 + 126
    //     ⇒ guest 走错误对话框路径（实测停在 `poly:005C3627 = j_MessageBoxA_15`）。
    //   ⛔ 与解释器臂同口径：**降级但不假装成功**（打一行 warn，LoadLibrary 自己会返回 0 + 126）。
    if (host.vfs().ready()) {
        std::string agerc_host;
        std::string verr;
        if (host.vfs().resolve("AGERC.DLL", &agerc_host, &verr, true, true)) {
            if (!host.loadAgercModule(agerc_host, &err)) {
                std::fprintf(stderr,
                             "amayui-cli: ⚠ AGERC.DLL 装载失败 ⇒ 继续（降级为\"没有 AGERC 镜像\"）\n"
                             "  %s\n  ⇒ LoadLibrary(\"AGERC.DLL\") 会返回 0 + 错误 126\n",
                             err.c_str());
            }
        } else {
            std::fprintf(stderr,
                         "amayui-cli: ⚠ --game-dir 下没有可解析的 AGERC.DLL（%s）⇒ "
                         "LoadLibrary(\"AGERC.DLL\") 会返回 0 + 错误 126\n",
                         verr.c_str());
        }
    }

    // ---- ④ 生成物在不在场：**响亮**报告（⛔ 不许静默跑成空壳）----
    if (!lift::aot::generatedPresent()) {
        std::fprintf(stderr,
                     "\n"
                     "⛔ amayui-cli: **没有生成物**\n"
                     "   构建期缺 `clang` / 执行源（corpus/assets/age/AGE.EXE__dumped.sectfix.EXE）/\n"
                     "   `aot/closure.txt` 的任一项 ⇒ 这个 exe 里**没有任何 lifted 函数**，派发表为空\n"
                     "   （构建仍然成功，但**不能执行**）。⛔ 不静默跑成空壳：只打 bring-up 读数后 exit 1。\n"
                     "   修：装上 clang（`clang --version`）并确认执行源在场后重新 configure / build。\n\n");
        std::printf("amayui-cli: Shape A —— bring-up 读数（**没有生成物，未执行任何 guest 指令**）\n");
        // stub 档的 shape 也进启动 readout：它不谎报 `-O2/-lto`（那是"有生成物"的形状）。
        std::printf("amayui-cli: AOT 形状 LIFT_AOT_SHAPE=\"%s\"（split=%d；没有生成物）\n",
                    LIFT_AOT_SHAPE, static_cast<int>(LIFT_AOT_SPLIT));
        host.printReadout(stdout, run_opts.region_log, readout_detail);
        std::fflush(stdout);
        return 1;
    }

    // ---- ④' AOT **形状**进二进制 + 启动第一屏一行（设计 §4.1-4）----
    //   2026-12-04 起 LTO 是**唯一形状**：生成物档的 shape 由 CMake 固定成
    //   `splitN-O2-lto-abi[-rt]`（N=1 是 `single-O2-lto-abi[-rt]`）⇒ `-O2` / `-lto` 恒在；
    //   缺 clang / 执行源 / closure.txt 时是 `stub`（没有生成物，上面 ④ 已经 exit 1）。
    //   ⇒ 横幅按 shape 自己的子串回显 `-O2` / `LTO`，⛔ 不写死（stub 档不谎报这两项）。
    //   将来真有 dev 档，它的值必须带 `-NOT-A-JUDGE` ⇒ 这里同时打警示，让人**无法**在 dev 档上得出性能结论。
    {
        const char* shape = LIFT_AOT_SHAPE;
        const bool o2 = std::strstr(shape, "-O2") != nullptr;
        const bool lto = std::strstr(shape, "-lto") != nullptr;
        // ★ 形状是**构建形状回显**（开发者读数）⇒ 只给 `--log-level info`。默认档不打。
        if (readout_detail) {
            std::printf("amayui-cli: AOT 形状 LIFT_AOT_SHAPE=\"%s\"（split=%d%s%s）\n", shape,
                        static_cast<int>(LIFT_AOT_SPLIT), o2 ? " · -O2" : "", lto ? " · LTO" : "");
        }
        // ⚠ 非判据档是**警告**（在这上面得出的性能结论无效）⇒ 任何档都打。
        if (std::strstr(shape, "-NOT-A-JUDGE") != nullptr) {
            std::printf("⚠ 非判据档（⛔ 性能结论不可用）\n");
        }
    }

    // ---- 宿主诊断配置：帧导出 / 帧数上限（口径同已退役解释器臂 `main.cpp`；不进 guest 语义）----
    host.cpu().shim.frame_dump = frame_dump;
    host.cpu().shim.max_frames = run_opts.max_frames;
    if (!frame_dump.empty() && readout_detail) {
        std::printf("frame-dump: %s（每次 Present 导出 guest 后缓冲 BMP；{frame} = 4 位帧号）\n",
                    frame_dump.c_str());
    }

    // ---- ⑤ 窗口 sink 装配（只在 `--present window/auto`；口径同已退役解释器臂 `main.cpp`）----
    //   ★ 三件事缺一不可（W0 B7）：
    //     ① `presenter().setSink(...)`：像素真的送到窗口；
    //     ② `attachWindowManager`：SDL 事件才翻得成 guest 的 `WM_*`（没有它事件只更新 stop）；
    //     ③ `setHostEventPump`：宿主的**两个读点**代替它等事件 ——
    //        · `GetMessageA`（空队列）⇒ **阻塞泵** `pumpHostEvents(5)`（SDL_WaitEventTimeout(5ms)）；
    //        · `PeekMessageA` / `WaitMessage`（空队列）⇒ **非阻塞限频泵** `pumpHostEvents(0)`。
    //        ⛔ 不装 ⇒ `user32_window.cpp` 的 `shimAbort` → `std::abort()`（不可归因停机）。
    //        ★ AOT 产品臂**没有块边界宿主泵**了（设计 v2 §4.1）⇒ 这两个读点是唯一的事件入口。
    bool present_window_active = false;
    if (present_mode != "headless") {
        if (!sdl_display->isGpuRenderer() && readout_detail) {
            std::printf("present   : 注意：driver=%s 是 GPU API 路径，但不是 SDL_GPU（gpu driver）\n",
                        sdl_display->rendererName());
        }
        host.presenter().setSink(std::move(display));  // 所有权转给 presenter（与已退役解释器臂同）
        sdl_display->attachWindowManager(host.cpu().windows);
        // ---- ⑤' C2b-2：把插件的 `render` 接进**已有**的叠层 host（⛔ 不新开第二套 UI 运行时）----
        //   ★ 位置：必须在 `setSink` / `attachWindowManager` **之后**（sink 真能画、命中路由有 wm），
        //     在读数接线之前（`if (sdl_display->overlayEnabled())` 才能看到 adopt 打开的那一档）。
        //   ★ 同一个 `PluginScript` 实例既跑 Run 回调、又画本帧（它实现 `UiScript`）。
        //   ★ S2：`--overlay` 的 HUD **就是**这条 adopt（保留 id `hud` 的插件）⇒ 不再有"先装 hud.js、
        //     adopt 再丢掉"的那一段；同一时刻只有一个 QJS context（合同 §6 行 9 / 11）。
        //   ★ `--plugin`（有 render）**不隐含** `--overlay`（D-C2-5：headless 照样能跑）⇒ 窗口档由
        //     这里打开叠层；headless 走上面的 D-C2-5 警告，不 adopt、不建字体。
        //   ★ **一个 QJS context + N 个注册项**：`PluginScript` 自己按注册顺序逐个 render
        //     （每个单独 catch / 错误隔离）⇒ 直接 adopt **一次**，⛔ 不需要合成脚本。
        lift::ui::PluginScript* const render_script =
            plugin_host != nullptr ? plugin_host->script() : nullptr;
        std::size_t render_count = 0;
        if (plugin_host != nullptr) {
            for (const lift::ui::PluginFacet& facet : plugin_host->facets()) {
                if (facet.has_render) ++render_count;
            }
        }
        if (render_script != nullptr && render_count != 0) {
            std::string font_err;
            lift::FontEngine* const font = sdl_display->ensureOverlayFont(&font_err);
            if (font == nullptr) {
                std::fprintf(stderr,
                             "amayui-cli: --plugin 的 render 需要宿主字体（exit 2）：%s\n",
                             font_err.c_str());
                return 2;
            }
            // ★ 字体**在装载之后**才接线（装载时还不知道模块有没有 render）；所有注册项共享同一份。
            plugin_host->setFont(font);
            std::string adopt_err;
            if (!sdl_display->adoptOverlayScript(*render_script, &adopt_err)) {
                std::fprintf(stderr, "amayui-cli: --plugin 的 render 接不进叠层（exit 2）：%s\n",
                             adopt_err.c_str());
                return 2;
            }
            // ★ 多个 `--plugin` 的 render 全部接进**同一个**叠层 host（顺序 = 注册顺序）：
            //   要 HUD 就显式把 `--plugin hud` 也列进列表（`--overlay` 已删除，⛔ 没有隐含预设）。
        }
        // ★ 帧列表读数源（`game.local_frames()`）：叠层**真的开着**时接一次（脚本按需查询，⛔ 不每帧推表）。
        //   ★ 判据用 sink 自己的状态（`overlayEnabled()`）而不是 CLI 旗标：adopt 会在窗口档打开叠层
        //     （`--plugin` 有 render）⇒ 那一刻它必须也接上帧列表 / 宿主能力表，否则同一份
        //     RenderCtx 的成员表按 CLI 旗标分叉。
        //   `sink()` 可能为空（`setSink` 失败 / 被换掉）⇒ 判空。
        if (sdl_display->overlayEnabled()) {
            if (lift::PresentSink* sink = host.presenter().sink()) {
                sink->setUiFrameSource(host.frameSource());
                // ★ 宿主能力表（`host.profileBegin/End`；切片 3）：与 frame source 同一装配点。
                //   生命周期 = `AotHost` 成员；sink 由 `presenter()` 拥有 ⇒ 先于 host 析构。
                sink->setUiHostOps(host.uiHostOps());
            }
        }
        // ★ AOT 没有输入脚本 / 交互图（那是解释器臂的宿主控制面）⇒ 泵里只有 SDL 事件。
        //   ★ **透传 `wait_ms`**（设计 v2 §4.1）：`0` = Peek/Wait 的非阻塞泵，`5` = Get 的阻塞泵。
        //     ⛔ 不要写死 5：那会把非阻塞的 Peek 退化成"每次空队列最多阻塞 5 ms"。
        host.cpu().windows->setHostEventPump(
            [sdl_display](lift::X86& /*cpu*/, std::uint32_t wait_ms) {
                sdl_display->pumpHostEvents(static_cast<int>(wait_ms));
            });
        present_window_active = true;
    }

    // ★ 启动回声：三行都是**开发者读数**（启动骨架 / 后端名 / sink 描述）⇒ 只给
    //   `--log-level info`。默认档不打（玩家看得见窗口；看不见才是问题，而那是错误的判据面）。
    //   · `raster` = 真正的光栅后端名（GPU 是唯一实现）；
    //   · `present` = sink 的 `describe()`，其中 `window=visible|hidden` 是"这轮看得见吗"的机械判据
    //     （取自 `SDL_GetWindowFlags`；headless 也建隐藏窗口 ⇒ 这一行**两个档位都打**）。
    if (readout_detail) {
        std::printf("amayui-cli: Shape A —— bring-up 完成，开始执行（派发表 %zu 项）\n",
                    lift::aot::tableSize());
        std::printf("raster    : %s%s\n",
                    host.gpuRaster() != nullptr ? host.gpuRaster()->rasterName() : "(nullptr)",
                    present_mode == "headless" ? "（headless 离屏；**隐藏**窗口，不出现可见窗口）" : "");
        std::printf("present   : %s\n", sdl_display->describe().c_str());
    }
    // ★ C5/C8 的**启动细节**（2026-11-27 默认档清理）：这一行是**配置回显** —— "这一趟路径解析
    //   的两层记忆是开还是关"（读数**从 Vfs 自己的状态取**，⛔ 不抄 CLI 变量），一次 run 里不变
    //   ⇒ 只在 `--log-level info` 及以上打。
    //   `dir-index` 的 on/off 是**开关**；它是否真的生效还要看写覆盖层（`--appdata`）。
    if (readout_detail) {
        const lift::Vfs& vfs = host.vfs();
        std::printf("vfs-paths : dir-index=%s resolve-cache=%s（安装树目录索引 / 正解析缓存；"
                    "A/B: --vfs-dir-index 0）\n",
                    vfs.dirIndexEnabled() ? "on" : "off", vfs.positiveCacheEnabled() ? "on" : "off");
    }
    // ★ `--cursor-warp` 的**有效状态**一行：`on` / `off` / `on-but-hidden` / `unsupported`。
    //   与 `describe()` 里的 `cursor-warp=on|off`（sink 自己的开关）分工不同 —— 这一行回答
    //   "这轮真的会不会挪宿主光标"（含"开关开着但窗口是隐藏的"这种静默失效）。
    //   ★ 判据与四个状态名只有一份（`runtime/present_flags.h`），与解释器臂逐字相同。
    //   ★ 2026-11-27：这行归**开发者读数**（`--log-level info`）。
    if (readout_detail) {
        const lift::CursorWarpState st =
            lift::cursorWarpState(cursor_warp, lift::hostCursorPlatformSupported(), sdl_display->windowHidden());
        std::printf("cursor-warp: %s\n", lift::cursorWarpStateName(st));
    }
    // ★ `--scale` 的**一次性**启动 readout（开发者读数 ⇒ 只给 `--log-level info`）。
    //   · 窗口档：事实来自 sink —— 窗口**建完之后** `SDL_GetWindowSize` 回读的客户区尺寸
    //     （⛔ 不是把请求值抄回来；窗口管理器可能约束尺寸）；
    //   · headless：`--scale` **接受但不生效**（隐藏离屏窗口仍 1280×720、也不查 DPI）⇒ 把
    //     `applied` 置 false，由 `runtime/window_scale.h` 的**同一份**文案打出"不生效"。
    //   · `auto` 取不到 display content scale ⇒ 同一行里写明"SDL 返回 0 ⇒ 回 1.0"（⛔ 不静默）。
    if (readout_detail) {
        lift::ScaleReport scale_report = sdl_display->scaleReport();
        if (present_mode == "headless") {
            scale_report.applied = false;
            scale_report.auto_requested = scale_spec.kind == lift::ScaleSpec::Kind::Auto;
            scale_report.scale = scale_spec.value;
            scale_report.filter = scale_spec.filter;  // 不生效但仍如实填（⚠ readout 不印这一格）
            scale_report.window_w = lift::kBaseWindowW;
            scale_report.window_h = lift::kBaseWindowH;
        }
        std::printf("%s\n", lift::scaleReadoutLine(scale_report).c_str());
    }
    host.printReadout(stdout, run_opts.region_log, readout_detail);
    std::fflush(stdout);

    // =====================================================================================
    // ⑤' 控制层端点（`--control-root`；缺省**完全不启动** ⇒ 默认档逐字节不变）
    //   ★ 起在 GPU bring-up / prepare / 生成物检查**之后**：没有可跑的东西就不该监听端口。
    //   ★ `exe_sha256` 取 `host.image().sha256`（与 pin 同源）；`present` 取 `windowHidden()`
    //     （⛔ 不由 `--present` 推：`auto` 会静默回落隐藏窗 —— `design-review.md` §2-2）。
    //   ★ 监听失败 ⇒ **exit 2 + 点名端口**（判据 12）；⛔ 不静默换端口、⛔ 不降级成"没有控制层"。
    // =====================================================================================
#if LIFT_DEV_CONTROL
    lift::Control control;
    bool control_started = false;
    if (control_any) {
        lift::Control::Options copts;
        copts.root = control_root;
        copts.port = static_cast<std::uint16_t>(control_port);
        copts.idle_timeout_s = control_idle_s;
        copts.orphan_timeout_s = control_orphan_s;
        copts.predicate_timeout_s = control_predicate_s;
        copts.exe_sha256 = host.image().sha256;
        copts.shape = LIFT_AOT_SHAPE;
        copts.present = sdl_display->windowHidden() ? "hidden" : "visible";
        std::string ctl_err;
        if (!control.start(copts, &ctl_err)) {
            std::fprintf(stderr, "amayui-cli: 控制端点启动失败（exit 2）：%s\n", ctl_err.c_str());
            return 2;
        }
        control_started = true;
        host.setControl(&control);
        // ★ `present` 的事实来源只有一处（`windowHidden()`，⛔ 不由 `--present` 推：`auto` 会静默
        //   回落隐藏窗）。`hello.present` 与 `sample.present` 都读它。
        host.setPresentState(copts.present);
        // 一次性 readout（§12.8 第 3 条：一次性输出可以；⛔ 不是周期性）。
        // ★ `caps=` 从 `runtime/capability.h` 的**同一张表**生成（与 `hello.capabilities` 同源）：
        //   它曾经是手写字面量 ⇒ 长期只有 6 项（漏 move/global-get/global-set），而没有任何守卫看得见。
        //   （具名变量只是为了可读；临时 `std::string` 活到 full-expression 结束，直接传 `c_str()` 也安全。）
        const std::string control_caps = lift::plugin::controlCapabilitiesCsv();
        std::printf(
            "control   : ws://%s  file=%s  idle=%.1fs orphan=%.1fs predicate=%.1fs  caps=%s\n",
            control.localEndpoint().c_str(), control.controlFilePath().c_str(), control_idle_s,
            control_orphan_s, control_predicate_s, control_caps.c_str());
        std::fflush(stdout);
    }
#endif

    // ---- ⑥ 执行 ----
    // ★ `--age-profile`（缺省关）：开档在 run **之前**（第一帧的墙钟从这一刻算起，与
    //   `--profile-slow-frames` 的 `begin()` 同一条口径）。收档在 run 返回之后、插件收口之前。
    if (age_profile_set) {
        std::string aprof_err;
        if (!lift::ageInsnProfileBegin(age_profile_path, age_profile_min_frame_ms,
                                       lift::aot::profileProcessMs(), host.cpu().insns,
                                       &aprof_err)) {
            std::fprintf(stderr, "amayui-cli: --age-profile 无法开档（exit 2）：%s\n",
                         aprof_err.c_str());
            return 2;
        }
    }
    const lift::aot::AotRunResult r = host.run(run_opts);
    if (age_profile_set) {
        lift::ageInsnProfileFinish(lift::aot::profileProcessMs(), host.cpu().insns);
    }
    // ★ 与已退役解释器臂同一条收口：先摘事件泵，再打摘要（⛔ 不让泵在收口后碰窗口）。
    if (present_window_active) host.cpu().windows->clearHostEventPump();
    // ---- ⑥'' 控制层收口：**摘要之前**（design-ws §2.3 第 6 条：⛔ 不先打摘要再 join，
    //   那会让"端点已消失"这句话晚于摘要出去，人就会读到假象）。
    //   `bye.reason` = run 的停机原因（⛔ 不等于命令名；`requested_by` 另有一格区分 client/idle/orphan）
    //   `bye` 先于摘要 ⇒ 判据 14 的"bye 先于摘要"。
#if LIFT_DEV_CONTROL
    host.setControl(nullptr);
    if (control_started) {
        // ★ `bye` 两个字段各管一件事（父级裁决）：`reason` = run 为什么结束（窗口类停机用
        //   `window-closed`，⛔ 不等于命令名）；`requested_by` = 谁请求的（窗口关闭 = `client`）。
        const std::string run_reason =
            r.host_stop_reason.empty() ? lift::aot::aotStopName(r.reason) : r.host_stop_reason;
        const char* requested_by = r.host_stop_reason == "window-closed" ? "client" : nullptr;
        control.shutdown(run_reason, requested_by);
    }
#endif
    // ---- ⑥' 控制层输入队列收口：**跑结束前必须抬**（否则下一次 run 会看到"按钮一直按着"）----
    //   `releaseAll()` 抬起待办的按钮 + 把 Program 的电平交还 OS；不是 step、不推进入口。
    //   ★ 控制会话**不按会话收口**（没有 `closeSessionIfDone`）：所有权保持到这一句。
#if LIFT_DEV_CONTROL
    if (control_any) control_input.releaseAll(*host.cpu().windows);
#endif
    // ---- ⑥'` `--plugin` 收口：**一次性** readout（⛔ 不周期；§12.8 第 3 条）----
    //   ★ 顺序：先摘读点观察者（run 之后⛔ 不再有读点回调），再释放本 owner 的武装 / 输入状态，
    //     最后打一行。`releaseOwner` 只抬本 owner 的（⛔ 不 `releaseProgram` 全抬）。
    //   ★ 这一行是 C2a 的**可判面**：`run=done|failed|finished|quit` 与 `render=` / `callbacks=`。
    //   ★ C2b-2：adopt 是**非拥有**指针（插件 host 的析构早于窗口对象）⇒ run 收口后立刻从叠层
    //     host 摘掉（⛔ 不让窗口留一个指向已销毁 `PluginScript` 的指针）。之后不再提交帧。
    // ---- ⑥'` `--plugin` 收口：**一次性** readout（⛔ 不周期；§12.8 第 3 条）----
    //   ★ 顺序：先摘读点观察者（run 之后⛔ 不再有读点回调），再释放每个 owner 的武装 / 输入状态，
    //     最后**逐 host** 打一行。`releaseOwner` 只抬本 owner 的（⛔ 不 `releaseProgram` 全抬）。
    //   ★ 这一行是 C2a 的**可判面**：`run=done|failed|finished|quit` 与 `render=` / `callbacks=`。
    //   ★ C2b-2：adopt 是**非拥有**指针（插件 host 的析构早于窗口对象）⇒ run 收口后立刻从叠层
    //     host 摘掉（⛔ 不让窗口留一个指向已销毁 `PluginScript` 的指针）。之后不再提交帧。
    if (plugin_host != nullptr) {
        host.cpu().windows->setReadPointObserver(nullptr);
        // ★ readout = **每注册项一行 `plugin: <name>`**（名字来自 `registerPlugin`）；⛔ 没有
        //   host 状态行（run / callbacks / render 那些读数已删除）。
        const std::vector<std::string> plugin_readouts = plugin_host->readoutLines();
        plugin_host->releaseOwner(*host.cpu().windows);
        // ★ D2（2026-11-25）：config 桥的收口**必须在 host 还活着的时候**做 ——
        //   桥的实现 = `PluginHost`，而它比 `host` / 窗口 sink 后声明 ⇒ 先析构。
        if (present_window_active) {
            sdl_display->releaseOverlayConfig();
            sdl_display->releaseOverlayScript();
        }
        host.setConfigBridge(nullptr);
        for (const std::string& line : plugin_readouts) std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    }
    host.printRunSummary(r, stdout, readout_detail);
    // ★ P2a / P2b 原型的**一次性**读数（只在真的切过函数时出现；默认构建恒 0 ⇒ 一行都不打）。
    //   P2b v1：`copies` / `bytes` = 整块 268 B 同步次数 / 字节（正常 dispatch 应为 0）；
    //   live-in / live-out 的字段同步是生成 IR 的 static 计数，⛔ 不并入 `bytes`（分母不同）。
    if (readout_detail && lift::proto::protoStatsEnabled()) {
        const lift::proto::ProtoDabiStats ps = lift::proto::protoDabiStats();
        if (ps.dispatches != 0) {
            std::printf("proto-dabi: dispatches=%llu full-copies=%llu full-bytes=%llu d2d-calls=%llu"
                        " d2d-ok=%llu bridge-calls=%llu bridge-bytes=%llu"
                        " shim-post=%llu shim-stub=%llu shim-step=%llu shim-cb=%llu/%llu shim-stop=%llu"
                        " shim-bound=%llu shim-post-ok=%llu shim-bytes=%llu rep-bulk=%llu rep-bytes=%llu"
                        " shim-shell=%llu shim-shell-esp-bad=%llu"
                        " callback-pump=%llu callback-resume=%llu callback-not-entry=%llu"
                        " cont-ok=%llu cont-fallback=%llu fault-state-store=%llu"
                        " host-bytes=%llu host-in=%llu host-out=%llu"
                        " sync-call=%llu sync-call-ok=%llu sync-call-stop=%llu roles=%X"
                        "（P2b v1/P2b-4/P2b-5/P2b-6：正常 dispatch 0 次整块 268 B；d2d-calls=站点进入 / d2d-ok=status 0；"
                        "bridge=调用点第一次派发；shim-post=@lift_shim_post 进入 / shim-stub=③ / shim-step=⑤ /"
                        "shim-cb=④命中(进入泵)/④入口不匹配(降级⑤) / shim-post-ok=①回到 resume /"
                        "shim-bound=⑤的64步预算耗尽(交回宿主,⛔不是响亮停) /"
                        "shim-bytes=③的 2×40 B / rep-bulk=闭包 rep 快路径 / rep-bytes=2×40 B/次；"
                        "shim-shell=%%ShimOut 薄壳执行次数 / shim-shell-esp-bad=esp 断言失败次数(sp+4+stdcall_bytes)；"
                        "callback-pump=内联泵进入 / callback-resume=回调在同一宿主调用里跑完 /"
                        "cont-ok=跨分量真续接 / cont-fallback=交回宿主 / fault-state-store=fault 冷块提交 /"
                        "host-bytes=宿主边界单向 40 B 同步（⛔ 不是 268）/"
                        "sync-call=宿主→guest 同步调用（S4a；入口判据之前）/ sync-call-ok=status 0 /"
                        "sync-call-stop=非 0 上行（Stop/SEH/HANDOFF/BAIL）/ roles=已登记线程 role 位图"
                        "（0=主 1=feeder 2=winmm 3=SEH））\n",
                        static_cast<unsigned long long>(ps.dispatches),
                        static_cast<unsigned long long>(ps.copies),
                        static_cast<unsigned long long>(ps.bytes),
                        static_cast<unsigned long long>(ps.d2d_calls),
                        static_cast<unsigned long long>(ps.d2d_ok),
                        static_cast<unsigned long long>(ps.bridge_calls),
                        static_cast<unsigned long long>(ps.bridge_bytes),
                        static_cast<unsigned long long>(ps.shim_post),
                        static_cast<unsigned long long>(ps.shim_post_stub),
                        static_cast<unsigned long long>(ps.shim_post_step),
                        static_cast<unsigned long long>(ps.shim_post_cb),
                        static_cast<unsigned long long>(ps.shim_post_cb_deg),
                        static_cast<unsigned long long>(ps.shim_post_stop),
                        static_cast<unsigned long long>(ps.shim_post_bound),
                        static_cast<unsigned long long>(ps.shim_post_ok),
                        static_cast<unsigned long long>(ps.shim_bytes),
                        static_cast<unsigned long long>(ps.rep_bulk),
                        static_cast<unsigned long long>(ps.rep_bytes),
                        static_cast<unsigned long long>(ps.shim_shell),
                        static_cast<unsigned long long>(ps.shim_shell_esp_bad),
                        static_cast<unsigned long long>(ps.callback_pump),
                        static_cast<unsigned long long>(ps.callback_resume),
                        static_cast<unsigned long long>(ps.callback_not_entry),
                        static_cast<unsigned long long>(ps.cont_ok),
                        static_cast<unsigned long long>(ps.cont_fallback),
                        static_cast<unsigned long long>(ps.fault_state_store),
                        static_cast<unsigned long long>(ps.host_bytes),
                        static_cast<unsigned long long>(ps.host_syncs_in),
                        static_cast<unsigned long long>(ps.host_syncs_out),
                        static_cast<unsigned long long>(ps.sync_call),
                        static_cast<unsigned long long>(ps.sync_call_ok),
                        static_cast<unsigned long long>(ps.sync_call_stop),
                        static_cast<unsigned>(ps.roles));
            // ★ P2b-6：per-context 分栏（主 / feeder / winmm / SEH；只含关键列，一次性读数）。
            static const char* const kRoleName[4] = {"main", "feeder", "winmm", "seh"};
            for (int r = 0; r < 4; ++r) {
                std::printf("proto-dabi-ctx: role=%s dispatches=%llu shim-bytes=%llu rep-bulk=%llu"
                            " callback-pump=%llu fault-state-store=%llu\n",
                            kRoleName[r],
                            static_cast<unsigned long long>(ps.by_role[r].dispatches),
                            static_cast<unsigned long long>(ps.by_role[r].shim_bytes),
                            static_cast<unsigned long long>(ps.by_role[r].rep_bulk),
                            static_cast<unsigned long long>(ps.by_role[r].callback_pump),
                            static_cast<unsigned long long>(ps.by_role[r].fault_state_store));
            }
        }
    }
    // ★ B2′（2026-11-29）：**一次性**读数（⛔ 不周期打；`AGENTS.md` §12.8-3 允许一次性输出）。
    //   缺省档也打这一行：它是"导入直呼真的被走到 / 回退到哪"的唯一读面，收口后没有第二个观测点。
    //   · `generic`  = 命中表且槽值 sane ⇒ 返回桩 EA（交回 trampoline 跑 shim + 后置段）
    //   · `fallback` = 没命中 / 槽值被改写 / `LIFT_SHIM_IMPORT=OFF`（编译期）⇒ 返回**槽值**
    //   · `clock_fast` = ClockMs 叶子（`liftClockMsShimFast`）执行次数 = `clock-direct: hits`
    //     （2026-12-10 起 trampoline 的 M2′ 分支已删 ⇒ 唯一来源 = direct）
    //   · `peek_fast`  = Peek 叶子（`liftPeekShimFast`）执行次数 = `peek-direct: hits`
    //     （M4 trampoline 分支已删）
    {
        const lift::ShimImportReadout si = lift::shimImportReadout();
        if constexpr (lift::kInstrument) {
            std::printf("shim-import: generic=%llu fallback=%llu clock_fast=%llu peek_fast=%llu\n",
                        static_cast<unsigned long long>(si.generic),
                        static_cast<unsigned long long>(si.fallback),
                        static_cast<unsigned long long>(si.clock_fast),
                        static_cast<unsigned long long>(si.peek_fast));
        } else {
            // ★ 不静默给 0：`generic` / `clock_fast` / `peek_fast` 在 OFF 档**没有计数**；
            //   `fallback` 是冷路径、恒开 ⇒ 照打实数（它是"闸门真的在回退"的唯一信号）。
            std::printf(
                "shim-import: generic=n/a fallback=%llu clock_fast=n/a peek_fast=n/a"
                "（LIFT_INSTRUMENT=OFF）\n",
                static_cast<unsigned long long>(si.fallback));
        }
    }
    // ★ AOT v13 / S1b 判据 3（复审 P2）：`%ShimOut.esp` 断言的**响亮面**。
    //   · 计数是**无条件**的（`lift_proto_shim_shell` 直接写 `g_proto_ctr`，不过 stats 门）
    //     ⇒ 这里也不受 `LIFT_PROTO_DABI_STATS` / `--log-level` 门限；
    //   · 正常路径 0 次 ⇒ **一行都不打**（⛔ 不是周期性输出，也不是每 run 固定多一行）；
    //   · 非 0 ⇒ 栈已经不平衡，后续 guest 结果不可信 ⇒ 必须响亮（⛔ 不许静默）。
    {
        const lift::proto::ProtoDabiStats shell_stats = lift::proto::protoDabiStats();
        if (shell_stats.shim_shell_esp_bad != 0) {
            std::printf(
                "proto-dabi-shell: ⛔ esp 断言失败 %llu 次（%%ShimOut.esp != sp + 4 + stdcall_bytes；"
                "栈已不平衡 ⇒ 后续 guest 结果不可信；LIFT_PROTO_DABI_SHELL_ASSERT=1 可当场 abort）\n",
                static_cast<unsigned long long>(shell_stats.shim_shell_esp_bad));
            std::fflush(stdout);
        }
    }
    // ★ direct-clock（2026-11-30）：**一次性**行，只在 direct 真的走了一档时打 ⇒ 缺省档 /
    //   `LIFT_SHIM_IMPORT=OFF` / `--no-s7` 的 stdout 逐字节不变。
    //   `hits` = 生成物 direct 站点执行快叶子的次数；`slow` = gate 命中但返回 stub（trace（仅
    //   `LIFT_INSTRUMENT` 档）/ fast 降级）的次数。★ 2026-12-10 起 `clock_fast` 与 `hits` **同值**
    //   （M2′ 删除后没有第二条执行路径）⇒ 两栏互为自证，⛔ 不再有"子集/不可相加"的口径。
    {
        const lift::ShimImportReadout si = lift::shimImportReadout();
        if constexpr (lift::kInstrument) {
            if (si.clock_direct != 0 || si.clock_direct_slow != 0) {
                std::printf(
                    "clock-direct: hits=%llu slow=%llu（slow = trace（仅 LIFT_INSTRUMENT 档）/"
                    "fast!=ClockMs；返回 stub）\n",
                    static_cast<unsigned long long>(si.clock_direct),
                    static_cast<unsigned long long>(si.clock_direct_slow));
            }
        } else if (si.clock_direct_slow != 0) {
            // ★ `hits` 是热路径计数（OFF 档没有）；`slow` 是冷路径、恒开 ⇒ n/a + 实数。
            std::printf(
                "clock-direct: hits=n/a slow=%llu（LIFT_INSTRUMENT=OFF；slow = trace/"
                "fast!=ClockMs；返回 stub）\n",
                static_cast<unsigned long long>(si.clock_direct_slow));
        }
        // ★ 后置段量法（设计 §5.2，opt-in：`--profile` 或 `LIFT_CLOCK_DIRECT_GAP=1`）：
        //   只在真量到样本时打一行。`max_insns` = direct 命中到下一次 trampoline 边界的最大 guest 条数。
        const std::uint64_t gap_samples =
            lift::liftClockDirectMaxGapCount.load(std::memory_order_relaxed);
        if (gap_samples != 0) {
            std::printf("clock-direct-gap: max_insns=%llu samples=%llu\n",
                        static_cast<unsigned long long>(
                            lift::liftClockDirectMaxGapInsns.load(std::memory_order_relaxed)),
                        static_cast<unsigned long long>(gap_samples));
        }
    }
    // ★ Peek direct（2026-11-30）：**一次性**行，只在 direct 相关计数非零时打。
    //   · 缺省档（direct 命中）打 `peek-direct: hits=…`；
    //   · trace（仅 `LIFT_INSTRUMENT` 档）/ fast 降级 / `LIFT_WATCH` 会打 `hits=0 slow=…`；
    //   · 只有 `LIFT_SHIM_IMPORT=OFF`（编译期）/ `--no-s7` / 无 Peek 站点时**不打印**（stdout 与 B2′-only 相同）。
    //   `hits` = 绝对槽 direct 站点执行 `liftPeekShimFast` 的次数；`slow` = gate 命中但返回 stub
    //   （trace / fast 降级 / LIFT_WATCH）的次数。★ `peek_fast` 与 `hits` **同值**（M4 删除后
    //   没有第二条执行路径）。
    {
        const lift::ShimImportReadout si = lift::shimImportReadout();
        if constexpr (lift::kInstrument) {
            if (si.peek_direct != 0 || si.peek_direct_slow != 0) {
                std::printf(
                    "peek-direct: hits=%llu slow=%llu（slow = trace（仅 LIFT_INSTRUMENT 档）/"
                    "fast!=PeekDirect/LIFT_WATCH；返回 stub）\n",
                    static_cast<unsigned long long>(si.peek_direct),
                    static_cast<unsigned long long>(si.peek_direct_slow));
            }
        } else if (si.peek_direct_slow != 0) {
            // ★ `hits` 是热路径计数（OFF 档没有）；`slow` 是冷路径、恒开 ⇒ n/a + 实数。
            std::printf(
                "peek-direct: hits=n/a slow=%llu（LIFT_INSTRUMENT=OFF；slow = trace/"
                "fast!=PeekDirect/LIFT_WATCH；返回 stub）\n",
                static_cast<unsigned long long>(si.peek_direct_slow));
        }
    }
    if (r.reason == lift::aot::AotStop::DecodeError) {
        // ★ "EA 不在表里 / 不是 shim" 这一类**必须**在 stderr 上也响亮一次（stdout 的摘要可能被管道吞）。
        std::fprintf(stderr, "amayui-cli: ⛔ 停在一个派发表里没有的 EA：%s\n", r.detail.c_str());
    }
    std::fflush(stdout);
    std::fflush(stderr);
    // ★ 退出码口径与解释器臂逐字相同（`machine.cpp` 的 `exitCodeForRun` + `runtime/guest_exit.h`）：
    //   ① run 本身没有正常结束 ⇒ 2（= `exitCodeForRun`）；
    //   ② run 正常停下 ⇒ 再看 guest 自己有没有 `ExitProcess(n)` / `TerminateProcess(_, n)`：
    //      n == 0 ⇒ 0，n != 0 ⇒ 2。⛔ 漏掉 ② 就是 "guest 调 ExitProcess(3) 而宿主仍 exit 0"。
    //   本臂读 `host.cpu().shim.exit_code`（与解释器 `machine.guestExitCode()` 同一个字段）。
    // ★ `ctx.exit(code)` 的显式退出单独一支（自文档；⛔ 不落到 `exitCodeForGuestExit`：
    //   guest 的 `shim.exit_code` 在这一路上没有意义）。`exit(0)` ⇒ 0；`exit(n≠0)` ⇒ 2。
    if (r.reason == lift::aot::AotStop::PluginExit) return r.plugin_exit_code == 0 ? 0 : 2;
    if (!r.ok()) return 2;
    return lift::exitCodeForGuestExit(host.cpu().shim.exit_code);
}


}  // namespace lift::aot
