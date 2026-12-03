// emulator-lift-aot · 入口 / CLI（Shape A）
//
// ★ 本文件是**新的** main：⛔ 不 include `machine.h`、⛔ 不实例化 `Machine`、⛔ 不调用
//   `Machine::run` / `BlockCache::get`。它只做四件事：
//     ① 定位执行源（**照已退役解释器臂 `main.cpp` 的默认 / 环境变量口径**，⛔ 不自己编路径）；
//     ② 调 `AotHost` 做平台 bring-up（映射 PE、建 guest 栈 / 堆 / TEB、装配宿主服务、注册并 bind shim）；
//        —— 其中 `loadImage` **先核对构建期 pin**（D1：sha256 + entry），不一致 ⇒ 打印两个哈希 + exit 2；
//     ③ 调 `AotHost::run` 跑到停机判据（`--max-frames` / `--max-insns` / `--until` / 停因）；
//     ④ 打印读数与运行摘要，按 `ok()` 给退出码（0 / 2，与解释器臂同一口径）。
//
// ★ 为什么执行源要跟解释器臂同一套解析：读数（base / entry / 节表 / 导入数）必须与
//   `emulator-lift` 报的是**同一份字节**，否则两边对不上时无法判断"是 lift 的问题还是喂了别的 exe"。
// ★ `getenv` 在 MSVC 口径里是 deprecated 警告（不是问题）；与已退役解释器臂 `main.cpp` 同一条处置。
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
#include "aot/aot_host.h"
#include "plugin/plugin_host.h"      // C2a：QJS 插件（--plugin，可重复；一个 context + N 个自注册 module）
#include "plugin/plugin_search.h"    // S1：`--plugin <id|path>` 的**纯**解析器（id 只查两个白名单根）
#include "runtime/capability.h"      // ★ 能力面（`caps=` 的**唯一真源**：与 hello 同一张表）
#include "runtime/control.h"          // 控制层端点（`--control-root`；PIMPL，⛔ 不含 beast / nlohmann）
#include "runtime/experience_lock.h"  // `--user-run`：机器级体验锁（header-only；⛔ 不加 CMake 源文件）
#include "runtime/guest_exit.h"       // guest 退出码 → 宿主退出码（与解释器臂**同一份**映射；纯头）
#include "runtime/font.h"             // `--baseline-lift` / `--baseline-lift-by-size`（任何 FontEngine 之前）
#include "runtime/host_cursor.h"      // `--cursor-warp` 的平台闸门（与解释器臂同一条判据）
#include "runtime/host_encoding.h"
#include "runtime/control_input.h"     // 控制层 `click` / `move` 的立即队列（guest 读点上施加）
#include "runtime/log.h"              // `--log-level`（缺省 warn；AOT 臂过去没有这个开关）
#include "runtime/lift_instrument.h"  // `LIFT_INSTRUMENT=OFF` 档的 `--profile` 响亮拒绝 / 读数口径
#include "runtime/lift_intrinsics.h"  // `--no-intrinsics` + `kMemcpyFastMaxBytes`（启动 readout）
#include "runtime/memory.h"           // guest fault 的文本钩子（LIFT_FAULT_DUMP 等）
#include "runtime/present_flags.h"    // `--cursor-warp` / `--sound` 的**唯一**一份判据 + 文案
#include "runtime/present_sdl.h"
#include "runtime/vfs.h"  // openHostFileUtf8（Windows 的 UTF-8 路径）
#include "runtime/window_scale.h"  // `--scale <auto|数值>` 的**唯一**一份口径（尺寸 / DPI / readout 文案）

namespace {

// ★ 与已退役解释器臂的 `fileExists` 同一口径：Windows 上窄 `fopen` 按 ANSI 码页解释路径，
//   日文目录会打不开 ⇒ 必须走宽字符版。
bool fileExists(const std::string& p) {
    std::FILE* f = lift::openHostFileUtf8(p, "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

// `argv[0]`（UTF-8）的**目录部分**，含结尾分隔符；没有分隔符（PATH 搜索 / 只有文件名）⇒ 空串。
// ★ 只做字符串切分：这里要的是"**发行布局**里脚本在哪"这一跳，⛔ 不解析符号链接 / 不查 cwd
//   （aot 臂拿到的 argv[0] 是 `$<TARGET_FILE:…>` 那种绝对路径，测试与发行都覆盖）。
std::string exeDirOf(const std::string& argv0) {
    const std::size_t at = argv0.find_last_of("/\\");
    if (at == std::string::npos) return std::string();
    return argv0.substr(0, at + 1);
}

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
std::string joinHostPath(const std::string& dir, const char* rel) {
    if (dir.empty()) return std::string();
    std::string out = dir;
    const char last = out[out.size() - 1];
    if (last != '/' && last != '\\') out.push_back('/');
    out += rel;
    return out;
}

// 只做**词法**规范化（`..` / 多余的 `.` / 分隔符）；⛔ 不 realpath、⛔ 不查文件系统。
std::string lexicalHostPath(const std::string& raw) {
    if (raw.empty()) return raw;
#ifdef _WIN32
    const std::wstring wide = lift::utf8ToWide(raw);
    if (wide.empty()) return raw;
    const std::wstring normalized = std::filesystem::path(wide).lexically_normal().wstring();
    return lift::wideToUtf8(normalized.c_str());
#else
    return std::filesystem::path(raw).lexically_normal().string();
#endif
}

// 目录里有没有索引清单（"这是不是一份 ADV 索引目录"的**唯一**判据）。
bool hasOverlayManifest(const std::string& dir) {
    return !dir.empty() && fileExists(joinHostPath(dir, "manifest.json"));
}

// 输入驱动（`ControlInput` / 插件 `IntentExecutor`）的**帧线**：`presenter.frameCount()` = 已完成
// guest 回调数（`present.cpp` 在 `++frame_count_` 同一刻 +1）。
// ★ 两个驱动**同一个计数源**（拉取，不再向 presenter 推事件）—— ⛔ 不另建第二份帧账、
//   ⛔ 不按插件/场景特判。
std::uint64_t presentFrameCount(void* ctx) {
    auto* host = static_cast<lift::aot::AotHost*>(ctx);
    return host != nullptr ? host->presenter().frameCount() : 0;
}

void usage() {
    std::printf(
        "emulator-lift-aot —— 执行构建期 lift 出来的 AGE.EXE 代码\n"
        "  --exe <path>            执行源 PE（缺省：env LIFT_AGE_EXE / AMAYUI_AGE_EXE → 仓库内入库件；\n"
        "                          须与构建期 pin 一致）\n"
        "  --game-dir <path>       guest 文件系统根（缺省 env AMAYUI_GAME_DIR / AMAYUI_INSTALL）\n"
        "  --guest-root <path>     guest 眼里的安装根文本（缺省 E:\\Games\\Eushully\\天結）\n"
        "  --appdata <path>        AppData 的宿主目录（缺省 = 不用 AppData）\n"
        "  --vfs-cache-mb N        只读安装树内容缓存 MiB（缺省 256；0 = 关；需 --appdata）\n"
        "  --vfs-dir-index 0|1     安装树目录索引（缺省 1；需 --appdata）\n"
        "  --max-frames N          Present N 帧后停（缺省 0 = 不限）\n"
        "  --max-insns N           guest 指令数上限（缺省 0 = 不限）\n"
        "  --until EA              跑到 EA（块边界）后停（hex；缺省关）\n"
        "  --time-limit SEC        墙钟上限（缺省 0 = 不限）\n"
        "  --skip-logo             把 T_Command + 0x5EB5C 写 0（一次性；缺省关）\n"
        "  --audio off|sdl         音频后端（缺省 off）\n"
        "  --audio-dump <path>     把交付缓冲写成 WAV（缺省不写；与 --audio 档位无关）\n"
        "%s"
        "  --log-level <L>         日志级别：quiet|error|warn|info|debug|trace（缺省 warn）\n"
        "  --dump-frame <path>     每次 Present 导出 guest 后缓冲 BMP（{frame} = 4 位帧号）\n"
        "  --profile               采样式内部 profile（缺省关；需要 LIFT_INSTRUMENT=ON 的构建）\n"
        "  --profile-slow-frames <ms>  慢帧的 shim 分桶（缺省 0 = 关；必须与 --profile 同用）\n"
        "  --frame-log             每次 Present 打一行帧号 + guest 后缓冲哈希"
        "（缺省关；需要 LIFT_INSTRUMENT=ON 的构建）\n"
        "  --region-log            启动 readout 末尾追加 guest 区域表（缺省关；需 --log-level info）\n"
        "  --no-intrinsics         关掉构建期库内建闸门（缺省 = 开；只给 A/B 与诊断）\n"
        "  --no-clipboard          不把 profile_end 的结论文本写系统剪贴板（测试 / A/B 用）\n"
        "  --no-shim-import        关掉 B2′ 导入直呼（运行期：每条直呼都退回\"读槽 + trampoline\"，\n"
        "                          执行与改动前等价；生成物不变。A/B 用）\n"
        "  --no-shim-clock-fast    关掉 M2′ 的 ClockMs 快路径（派发循环的 shim 分支回退 `lift_shim_id`；\n"
        "                          同一二进制内的 A/B，IR 不变）\n"
        "  --no-shim-peek-fast     关掉 M4 的 PeekMessageA 直呼快路径（派发循环的 shim 分支回退\n"
        "                          `lift_shim_id`；同一二进制内的 A/B，IR 不变）\n"
        "  --no-shim-direct        关掉 Peek direct（绝对 IAT 槽的 `@lift_peek_direct` 在 gate 命中后\n"
        "                          返回 stub，走 trampoline 的 M4；同一二进制内的 A/B，IR 不变）\n"
        "  --user-run              标记「用户本人正在体验」：写机器级体验锁；杀进程前先看这里。\n"
        "                          同时把 host fault 交给系统写崩溃报告（.ips；缺省关，见 memory.h）\n"
        "\n"
        "★ 控制层（缺省不启动；需显式 --control-root）：\n"
        "  --control-root <dir>      端点文件目录\n"
        "  --control-port N          端口（缺省 0 = 系统分配）\n"
        "  --control-idle-timeout S  暂停且无命令 S 秒后自行 quit（缺省 300）\n"
        "  --control-orphan-timeout S  客户端断开且仍暂停 S 秒后自行 quit（缺省 10）\n"
        "  --control-predicate-timeout S  resume --for-ms/--for frames 等不到谓词的超时秒数（缺省 30）\n"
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
        "  LIFT_WATCH=<spec>        观察 guest / shim 写入（spec 见 docs/03-emulator/measurement.md）\n"
        "  --help                   这份说明\n",
        lift::kAotSoundHelp, lift::kCursorWarpHelp);
}

// ★ 执行源定位**照抄**已退役解释器臂的四处顺序（--exe → env → 仓库内入库件 → 拒绝启动）。
//   ⛔ 不回退到游戏安装目录里的原版 exe（那是加壳件，节表未还原）。
bool resolveExePath(const std::string& explicit_path, std::string* out, std::vector<std::string>* tried) {
    if (!explicit_path.empty()) {
        *out = explicit_path;
        tried->push_back("--exe");
        return fileExists(*out);
    }
    // ★ main.cpp 的写法就是两个 env **拼起来**（只有同时设了两个才与"先后取一个"不同）；
    //   照抄是为了两处解析逐字一致。
    const std::string env = envOr("LIFT_AGE_EXE") + envOr("AMAYUI_AGE_EXE");
    if (!env.empty()) {
        *out = env;
        tried->push_back("env LIFT_AGE_EXE / AMAYUI_AGE_EXE");
        return fileExists(*out);
    }
    const char* candidates[] = {
        "corpus/assets/age/AGE.EXE__dumped.sectfix.EXE",
        "../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE",
    };
    for (const char* c : candidates) {
        tried->push_back(c);
        if (fileExists(c)) {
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

// `--std-font` 的路径判据：**绝对路径**（或空 = 不配置）—— ⛔ 不默认猜路径、不解析相对路径。
//   · win32：`X:\…` / `X:/…` / `\\server\…`（含 `\\?\`）；
//   · POSIX：`/…`。
//   ★ 不碰文件系统（不 canon / 不 `exists`）：这里只判**形状**；文件在不在由 `FontEngine`
//     首次使用时报（一行 warn + 退回 Host）。`--jp-font` 是同一个参数的别名（同一条判据）。
bool isAbsoluteHostPath(const std::string& path) {
    if (path.empty()) return false;
    if (path[0] == '/' || path[0] == '\\') return true;
    const unsigned char c0 = static_cast<unsigned char>(path[0]);
    const bool drive = (c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z');
    return drive && path.size() >= 3 && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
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
    if (fileExists(LIFT_STD_FONT_PATH)) return LIFT_STD_FONT_PATH;
#endif
#ifdef _WIN32
    std::string windir = envOr("WINDIR");
    if (windir.empty()) windir = envOr("SystemRoot");
    if (!windir.empty()) {
        const std::string fonts = joinHostPath(windir, "Fonts");
        for (const char* name : {"YuGothM.ttc", "msyh.ttc"}) {
            const std::string candidate = joinHostPath(fonts, name);
            if (fileExists(candidate)) return candidate;
        }
    }
#endif
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    // ★ 进程入口三件事，顺序与已退役解释器臂 `main.cpp` 相同（理由见 runtime/memory.h / host_encoding.h）：
    //   ① 关掉 Windows 上"崩了就弹模态框"的默认行为（无人值守的整轮会被挂死）；
    //   ② 控制台输出码页 → UTF-8；
    //   ③ argv 一律按 UTF-8 取（CRT 的 char** 是 ANSI 码页）。
    lift::suppressCrashDialogsOnce();
    lift::initConsoleUtf8();
    const std::vector<std::string> args = lift::argvUtf8(argc, argv);

    std::string exe_path;
    std::string game_dir;
    std::string appdata_dir;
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
    // ★ 控制层（`--control-*`；缺省全不给 ⇒ 控制层**完全不启动**，默认档逐字节不变）。
    std::string control_root;
    std::uint32_t control_port = 0;
    bool control_port_set = false;
    double control_idle_s = 300.0;
    double control_orphan_s = 10.0;
    double control_predicate_s = 30.0;
    bool control_idle_set = false;
    bool control_orphan_set = false;
    bool control_predicate_set = false;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto needValue = [&](const char* flag, std::string* dst) {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "emulator-lift-aot: %s 需要一个值\n", flag);
                return false;
            }
            *dst = args[++i];
            return true;
        };
        if (a == "--exe") {
            if (!needValue("--exe", &exe_path)) return 2;
        } else if (a == "--game-dir") {
            if (!needValue("--game-dir", &game_dir)) return 2;
        } else if (a == "--appdata") {
            if (!needValue("--appdata", &appdata_dir)) return 2;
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
                             "emulator-lift-aot: --vfs-cache-mb 需要非负整数（MiB，0 = 关）：`%s`\n",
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
                std::fprintf(stderr, "emulator-lift-aot: --vfs-dir-index 需要 0 或 1：`%s`\n", v.c_str());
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
                std::fprintf(stderr, "emulator-lift-aot: --max-frames 需要非负整数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.max_frames = static_cast<std::uint32_t>(n);
        } else if (a == "--max-insns") {
            std::string v;
            if (!needValue("--max-insns", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0') {
                std::fprintf(stderr, "emulator-lift-aot: --max-insns 需要非负整数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.max_insns = n;
        } else if (a == "--until") {
            std::string v;
            if (!needValue("--until", &v)) return 2;
            if (!parseU32Hex(v, &run_opts.until_ea)) {
                std::fprintf(stderr, "emulator-lift-aot: --until 需要一个 hex EA：`%s`\n", v.c_str());
                return 2;
            }
        } else if (a == "--time-limit") {
            std::string v;
            if (!needValue("--time-limit", &v)) return 2;
            char* endp = nullptr;
            const double d = std::strtod(v.c_str(), &endp);
            if (endp == v.c_str() || *endp != '\0' || d < 0.0) {
                std::fprintf(stderr, "emulator-lift-aot: --time-limit 需要非负数：`%s`\n", v.c_str());
                return 2;
            }
            run_opts.time_limit_sec = d;
        } else if (a == "--audio") {
            if (!needValue("--audio", &audio_mode)) return 2;
        } else if (a == "--audio-dump") {
            if (!needValue("--audio-dump", &audio_dump)) return 2;
            // ★ 空串不是"没有 dump"：argv 里给了 `""` 时静默当成没给会把"我要落盘"变成静默失效。
            if (audio_dump.empty()) {
                std::fprintf(stderr, "emulator-lift-aot: --audio-dump 需要一个非空路径\n");
                return 2;
            }
        } else if (a == "--sound") {
            // ★ `--sound` 只置一个 bool：它经 `host.configureAudio(...)` 进 `AudioEngine` 的静音门
            //   （`mute_ = !sound`），并由下面那条一次性说明与代码同形地报出来。
            sound = true;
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
                             "emulator-lift-aot: --baseline-lift 需要 0..64 的整数：`%s`\n",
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
                             "emulator-lift-aot: --baseline-lift-by-size 只收 0 / 1：`%s`\n",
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
                             "emulator-lift-aot: %s 需要**绝对路径**（收到 `%s`）⇒ exit 2"
                             "（--std-font 是主参数，--jp-font 是它的别名；⛔ 不猜路径 / 不解析相对路径；"
                             "不给这个参数 = 走缺省查找）\n",
                             a.c_str(), v.c_str());
                return 2;
            }
            if (std_font_set && v != std_font) {
                std::fprintf(stderr,
                             "emulator-lift-aot: %s 与 %s 给了两份不同的路径（`%s` / `%s`）⇒ exit 2"
                             "（--std-font 与 --jp-font 是同一个参数，⛔ 不静默取一个）\n",
                             std_font_flag.c_str(), a.c_str(), std_font.c_str(), v.c_str());
                return 2;
            }
            std_font = v;
            std_font_set = true;
            if (std_font_flag.empty()) std_font_flag = a;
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
                             "emulator-lift-aot: --log-level 的值非法：`%s`"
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
                             "emulator-lift-aot: --profile-slow-frames 需要非负整数（毫秒，0 = 关）：`%s`\n",
                             v.c_str());
                return 2;
            }
            run_opts.profile_slow_frames_ms = n;
            profile_slow_frames_set = true;
        } else if (a == "--frame-log") {
            // ★ 逐帧 `[frame] n=… hash=…`（**缺省关**；理由见 `AotRunOptions::frame_log`）。
            run_opts.frame_log = true;
        } else if (a == "--region-log") {
            // ★ 启动 readout 末尾的 guest 区域表 28 行（**缺省关**；理由见 `AotRunOptions::region_log`）。
            run_opts.region_log = true;
        } else if (a == "--no-intrinsics") {
            // ★ 构建期库内建（v1：`_memcpy`）只关运行期闸门（A/B 与诊断）。缺省 = 开。
            run_opts.no_intrinsics = true;
        } else if (a == "--no-clipboard") {
            // ★ 2026-12-03：测试 / A/B 不许覆盖用户剪贴板（profile_end 的产品默认仍写）。
            run_opts.no_clipboard = true;
        } else if (a == "--no-shim-import") {
            // ★ B2′（运行期）：每条导入直呼都"返回槽值" ⇒ 交回 trampoline 裁决（= 改动前的执行面）。
            //   ⛔ 生成物不变：要"生成也回到今天"用 `lift-gen --no-shim-import`（构建期决定）。
            lift::liftShimImportOff = true;
        } else if (a == "--no-shim-clock-fast") {
            // ★ M2′ 的同一二进制 A/B：关掉派发循环 shim 分支里的 ClockMs 快路径 ⇒ 回退 `lift_shim_id`。
            //   （B2′ 的直呼在 2026-11-29 收窄后**没有**快路径，所以这个开关只影响 M2′。）
            //   ★ direct-clock（2026-11-30）：它同时让 direct 返回 stub（快叶子被关 ⇒ direct 无意义）。
            run_opts.no_shim_clock_fast = true;
        } else if (a == "--no-clock-direct") {
            // ★ direct-clock 的同一二进制 A/B：只关 direct（IR 不变）⇒ helper gate 命中后返回 stub，
            //   走 trampoline 的 M2′。⛔ 不要拿 `--no-shim-clock-fast` 当 direct 的 A/B 开关：
            //   它同时关掉 M2′，会把两笔收益混在一起。
            run_opts.no_clock_direct = true;
        } else if (a == "--no-shim-peek-fast") {
            // ★ M4 的同一二进制 A/B：关掉派发循环 shim 分支里的 PeekMessageA 直呼 ⇒ 回退 `lift_shim_id`。
            run_opts.no_shim_peek_fast = true;
        } else if (a == "--no-shim-direct") {
            // ★ Peek direct 的同一二进制 A/B：只关 direct（IR 不变）⇒ helper 在 gate 命中后返回
            //   stub，走 trampoline 的 M4。⛔ 不要拿 `--no-shim-peek-fast` 当 A/B 开关：它同时关掉
            //   M4，会把两笔收益混在一起（与 `--no-clock-direct` 同一条）。
            run_opts.no_shim_direct = true;
        } else if (a == "--present") {
            if (!needValue("--present", &present_mode)) return 2;
        } else if (a == "--control-root") {
            if (!needValue("--control-root", &control_root)) return 2;
        } else if (a == "--control-port") {
            std::string v;
            if (!needValue("--control-port", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0' || n > 65535ull) {
                std::fprintf(stderr, "emulator-lift-aot: --control-port 需要 0..65535：`%s`\n", v.c_str());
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
                std::fprintf(stderr, "emulator-lift-aot: --control-idle-timeout 需要非负数：`%s`\n", v.c_str());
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
                std::fprintf(stderr, "emulator-lift-aot: --control-orphan-timeout 需要非负数：`%s`\n",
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
                std::fprintf(stderr, "emulator-lift-aot: --control-predicate-timeout 需要正数：`%s`\n",
                             v.c_str());
                return 2;
            }
            control_predicate_s = d;
            control_predicate_set = true;
        } else if (a == "--present-driver") {
            if (!needValue("--present-driver", &present_driver)) return 2;
            present_driver_set = true;
        } else if (a == "--present-vsync") {
            std::string v;
            if (!needValue("--present-vsync", &v)) return 2;
            char* endp = nullptr;
            const unsigned long long n = std::strtoull(v.c_str(), &endp, 10);
            if (endp == v.c_str() || *endp != '\0' || n > 0xFFFFFFFFull) {
                std::fprintf(stderr, "emulator-lift-aot: --present-vsync 需要 0 / 1：`%s`\n", v.c_str());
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
                             "emulator-lift-aot: --plugin 需要 id 或路径（收到空串）⇒ exit 2"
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
                std::fprintf(stderr, "emulator-lift-aot: --plugin-param 的值非法（exit 2）：%s\n",
                             why.c_str());
                return 2;
            }
            plugin_param_overlays.push_back(std::move(domains));
            ++plugin_param_count;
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
                std::fprintf(stderr, "emulator-lift-aot: --ui-input 的值非法：`%s`（%s）\n", v.c_str(),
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
                             "emulator-lift-aot: --present-screenshot-frame 需要非负整数：`%s`\n", v.c_str());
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
                std::fprintf(stderr, "emulator-lift-aot: --scale 的值非法：`%s`（%s）\n", v.c_str(),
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
                std::fprintf(stderr, "emulator-lift-aot: --scale-filter 的值非法：`%s`（%s）\n", v.c_str(),
                             parsed.error != nullptr ? parsed.error : "只能是 nearest 或 linear");
                return 2;
            }
            scale_spec.filter = parsed.filter;
        } else if (a == "--help" || a == "-h") {
            // ★ 只记下来、**不在这里 return**：`--user-run` 的锁要在"解析之后、打 usage 之前"写
            //   （见循环后的那一段）；否则 `--user-run --help` 根本证明不了锁的存在。
            help_requested = true;
        } else {
            std::fprintf(stderr, "emulator-lift-aot: 未知参数：%s\n", a.c_str());
            usage();
            return 2;
        }
    }
    // =====================================================================================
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
        //   写 `~/Library/Logs/DiagnosticReports/emulator-lift-aot-*.ips`（口径见 runtime/memory.h）。
        //   ⛔ 只影响 host fault；guest fault 的 `_Exit(3)` 不变。⛔ 非 `--user-run` 仍是 `_Exit(4)`
        //   （测试 / 自动化口径不变）；`LIFT_HOST_FAULT_CRASH=0` 可显式压掉这次自动开启。
        lift::setHostFaultCrashReport(true);
    }
    // ★ `--help` 放到锁之后：`--user-run --help` 也能证明"锁在进程存活期间存在、退出后消失"
    //   （本进程立刻退出，锁由 RAII / atexit 删掉）。其余参数的错误仍在前面就 exit 2。
    if (help_requested) {
        usage();
        return 0;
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

    // ★ S1：`--audio` 的值域判据**只有一份**（`runtime/audio_policy.h` 的 `parseAudioMode`）。
    //   ⛔ 不放宽成"认不出就当 off"：非法值仍 exit 2，并**点名合法值域**（人照它改）。
    const lift::AudioModeParse audio_parse = lift::parseAudioMode(audio_mode.c_str());
    if (!audio_parse.ok) {
        std::fprintf(stderr, "emulator-lift-aot: --audio 的值非法：`%s`（%s）\n", audio_mode.c_str(),
                     audio_parse.error != nullptr ? audio_parse.error : "值域 = off / sdl");
        return 2;
    }

    // ---- `LIFT_INSTRUMENT=OFF` 档：`--profile` / `--frame-log` **响亮拒绝**（⛔ 不许静默 no-op）----
    //   ★ 为什么是 exit 2：OFF 档的每派发 / 每 shim 采样、逐帧 hash 打印在编译期就不存在；
    //     接受 `--profile` 却打出一张全零的表 = "以为在量、其实没量"（设计 §3.2 / §3.6）。
    //     `--frame-log` 同一条纪律：帧体被 `if constexpr` 编译掉，接受了却 0 行 = 同样的静默失效。
    //   ★ `--profile-slow-frames` 离开 `--profile` 没有时间轴 ⇒ 一并拒绝，并点名编译开关。
    if constexpr (!lift::kInstrument) {
        if (run_opts.profile || profile_slow_frames_set) {
            std::fprintf(stderr,
                         "emulator-lift-aot: --profile / --profile-slow-frames 需要 LIFT_INSTRUMENT=ON 的"
                         "构建（当前二进制是 LIFT_INSTRUMENT=OFF：每派发 / 每 shim 仪器没有编译进来）\n");
            return 2;
        }
        if (run_opts.frame_log) {
            std::fprintf(stderr,
                         "emulator-lift-aot: --frame-log 需要 LIFT_INSTRUMENT=ON 的构建（当前二进制是 "
                         "LIFT_INSTRUMENT=OFF：逐帧帧体没有编译进来）\n");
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
                     "emulator-lift-aot: --profile-slow-frames 需要同时给 --profile"
                     "（它的 wall_ms 就是 --profile 的 `frame-ms` 帧间差；0 = 关）\n");
        return 2;
    }

    // ---- 控制层参数校验：`--control-*` 只要给了一个就必须有 `--control-root` ----
    //   ★ 缺省（一个都不给）⇒ 控制层**完全不启动** ⇒ 默认档逐字节不变（判据 1）。
    //   ⛔ 不静默忽略 `--control-port`：那会让人以为在控制、其实端点没起来。
    const bool control_any = !control_root.empty() || control_port_set || control_idle_set ||
                             control_orphan_set || control_predicate_set;
    if (control_any && control_root.empty()) {
        std::fprintf(stderr,
                     "emulator-lift-aot: --control-port / --control-idle-timeout / --control-orphan-timeout / "
                     "--control-predicate-timeout 需要同时给 --control-root <dir>\n");
        return 2;
    }

    // =====================================================================================
    // `--plugin`（C2a）：互斥 + `--plugin-param` 的消费者检查
    //   ★ 两条都**启动即 exit 2**（不是运行期拒绝）：两条命令行的冲突必须在 GPU bring-up 之前判，
    //     否则用户会先看到一整屏 readout 再看到拒绝（测绘 §3.1 第 4 条 / D-C2-2）。
    // =====================================================================================
    if (!plugin_specs.empty()) {
        if (control_any) {
            std::fprintf(stderr,
                         "emulator-lift-aot: --plugin 与 --control-root 互斥（控制层的 click/move 也走"
                         "输入写预算；C4 统一控制面之后再放开）⇒ exit 2\n");
            return 2;
        }
        // ★ S3：`--ui` 已从 CLI 面删除（⇒ 未知参数 exit 2）；这里只剩插件自己的语义。
    } else if (plugin_param_count > 0) {
        // ★ F6：`--plugin-param` 是给插件的 ⇒ 没有 `--plugin` 时它**没有消费者**。
        //   ⛔ 不静默忽略（那会让"我明明传了参数、插件却没收到"变成无症状的错）。
        //   ★ 判据是**给了几个 flag**（⛔ 不是 `plugin_params.empty()`：`{}` 是合法覆盖、但没有消费者）。
        std::fprintf(stderr,
                     "emulator-lift-aot: --plugin-param 需要同时给 --plugin <id|path>"
                     "（收到 %zu 个参数但没有插件）⇒ exit 2\n",
                     plugin_param_count);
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
                             "emulator-lift-aot: --plugin id `%s` 命中 %zu 处（exit 2，⛔ 不静默取第一个）：\n",
                             resolved.id.c_str(), resolved.hits.size());
                for (const std::string& hit : resolved.hits) std::fprintf(stderr, "  %s\n", hit.c_str());
                std::fputs("  ⇒ 用路径形式指定唯一一份（含 `.` / `/` / `\\` 的写法一律按路径）\n", stderr);
                return 2;
            }
            if (resolved.status == lift::plugin::PluginResolveResult::Status::ReservedShadowed) {
                // ★ S2：⛔ 不静默让用户文件被内置件遮住（哪怕保留根里那份真的存在）。
                std::fprintf(stderr,
                             "emulator-lift-aot: `hud` 是**保留 id**，但用户插件根里存在 hud.js"
                             "（exit 2；⛔ 不静默被内置件遮住）：\n");
                for (const std::string& hit : resolved.hits) std::fprintf(stderr, "  %s\n", hit.c_str());
                std::fputs("  ⇒ 给那份文件改名，或用**路径形式**指定你要装载的那一份\n", stderr);
                return 2;
            }
            if (resolved.status == lift::plugin::PluginResolveResult::Status::NotFound) {
                if (resolved.id == lift::plugin::kReservedHudId) {
                    std::fprintf(stderr,
                                 "emulator-lift-aot: 找不到保留 id `hud`（exit 2；`--plugin hud` 的"
                                 "唯一解析入口）。搜索过：\n");
                    for (const std::string& candidate : resolved.searched) {
                        std::fprintf(stderr, "  %s\n", candidate.c_str());
                    }
                    std::fputs("  （发行布局 = <exe 目录>/scripts/ui/hud.js；开发回退 = LIFT_UI_SCRIPT_DIR/hud.js）\n",
                               stderr);
                    return 2;
                }
                std::fprintf(stderr,
                             "emulator-lift-aot: --plugin 找不到 id `%s`（exit 2）。搜索过"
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
                    std::fprintf(stderr, "emulator-lift-aot: --plugin id=%s ⇒ %s\n", resolved.id.c_str(),
                                 resolved.path.c_str());
                }
            }
            plugin_paths.push_back(resolved.path);
        }
    }
    // ★ 跨 spec 去重 = **装载器**的事（`PluginHost::initFromFiles` 按 canonical realpath warn + skip）。
    //   ⛔ 不在 CLI 面 exit 2：用户显式重复同一份是"无操作"，不是启动错误。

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
            std::fprintf(stderr, "emulator-lift-aot: %s\n", dump_err);
            return 2;
        }
    }

    // ---- `LIFT_WATCH`：同一条启动期口径（**早于** `AotHost::init` / 音频线程）----
    // ★ 超限 / 语法错 ⇒ exit 2 并点名第几段与原因（⛔ 不静默截断 / 不静默当成普通段）。
    //   未设 / 空 ⇒ count=0 ⇒ 一条 watch 行都不打（热路径只剩一次 load + 分支）。
    {
        char watch_err[256] = {};
        if (!lift::initFaultWatchFromEnv(watch_err, sizeof(watch_err))) {
            std::fprintf(stderr, "emulator-lift-aot: %s\n", watch_err);
            return 2;
        }
    }

    // ---- 呈现后端参数校验（口径**逐条**照已退役解释器臂的参数校验；⛔ 不发明第三种语义）----
    // ★ `--cursor-warp` 是**平台**能力：Linux / 其它平台没有实现 ⇒ 启动即拒绝（exit 2）。
    //   判据与文案与解释器臂**同一处**（`runtime/present_flags.h`），⛔ 不在这里另写一句。
    if (cursor_warp && !lift::hostCursorPlatformSupported()) {
        std::fprintf(stderr, lift::kCursorWarpUnsupportedFormat, "emulator-lift-aot",
                     lift::hostCursorPlatformName());
        return 2;
    }
    if (present_mode != "headless" && present_mode != "window" && present_mode != "auto") {
        std::fprintf(stderr, "emulator-lift-aot: --present 只能是 headless / window / auto（收到 %s）\n",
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
                     "emulator-lift-aot: ⚠ --present-driver 含 software ⇒ 这是**软件渲染**，不是 GPU 路径"
                     "（只用于测试 / 诊断）\n");
    }

    // ---- 字体配置：`--baseline-lift` / `--baseline-lift-by-size` / `--std-font`（`--jp-font` 别名）----
    //   ★ 必须在**任何** `FontEngine` / `SdlWindow` 使用之前：`SdlWindow::init` 会为
    //     插件 render（`--plugin hud` 等）建 `FontEngine`（R5），`AotHost` 里也有引擎 ⇒ 晚于它就不再是"缺省配置"。
    //   ★ **标准 face 缺省装配**（用户口径 2026-11-28）：没给 `--std-font` / `--jp-font` 时，
    //     按 `defaultStdFontPath()` 找（LIFT_STD_FONT_PATH → YuGothM.ttc → msyh.ttc）。
    //     找到 ⇒ 写进 `cfg.std_path`；找不到 ⇒ 不写（`Std` 在首次使用时退回 Host + 一行 warn）。
    //     ★ `fontDefaultConfig()` **不改**（单测 / 直接构造 `FontEngine` 仍为空）⇒ 既有像素断言不变。
    //   ★ 只在"有东西要覆盖"时调用 `fontSetConfig`：baseline 两个 flag 或 std face（显式 / 缺省找到）。
    //     都没有 ⇒ 进程里生效的就是 `fontDefaultConfig()`（`kBaselineLift` + by_size=true + std 空）。
    //   ★ `fontSetConfig` 自己 bump 代际 ⇒ 已存在的引擎会在下次取字 / 度量时清缓存（`syncConfigEpoch`）。
    if (!std_font_set) {
        std_font = defaultStdFontPath();
        std_font_set = !std_font.empty();
    }
    if (baseline_lift_set || baseline_lift_by_size_set || std_font_set) {
        lift::FontConfig cfg = lift::fontDefaultConfig();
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
        wopt.title = "emulator-lift-aot";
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
                         "emulator-lift-aot: --present auto：可见窗口打不开（%s）⇒ 改用隐藏的离屏窗口\n",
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
                             "emulator-lift-aot: 拒绝启动 —— 窗口/字体初始化失败\n"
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
                         "emulator-lift-aot: 拒绝启动 —— 没有可用的 GPU 光栅化后端\n"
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
        if (!resolveExePath(exe_path, &resolved, &tried)) {
            std::fprintf(stderr, "emulator-lift-aot: 找不到执行源（拆壳件的字节）。找过：\n");
            for (const std::string& t : tried) std::fprintf(stderr, "  - %s\n", t.c_str());
            std::fprintf(stderr, "  用 --exe <path> 指定，或先 `git lfs pull`（入库件在 corpus/assets/age/）。\n");
            return 2;
        }
        exe_path = resolved;
    }

    // ---- guest 文件系统的根（口径同 main.cpp：--game-dir → env → 本机安装树探测）----
    if (game_dir.empty()) game_dir = envOr("AMAYUI_GAME_DIR");
    if (game_dir.empty()) game_dir = envOr("AMAYUI_INSTALL");
    if (game_dir.empty()) {
        const char* fallback = "E:\\Games\\Eushully\\天結";
        if (fileExists(std::string(fallback) + "\\AGE.EXE")) game_dir = fallback;
    }

    lift::aot::AotHost host;
    std::string err;

    // ---- ① 平台 + guest 地址空间 + 宿主服务装配 ----
    if (!host.init(&err)) {
        std::fprintf(stderr, "emulator-lift-aot: 宿主装配失败：%s\n", err.c_str());
        return 1;
    }
    // ---- ①' S1/S2：CLI 的音频三参数落到音频引擎（`init` 里的缺省是 `configure(off,"",false)`）----
    //   ★ 位置：`init()` 之后、`run()` 之前（`AudioEngine::configure` 要求"还没 begin"）。
    //   ★ 缺省档（不给 `--audio` / `--audio-dump` / `--sound`）⇒ 这里是 `configure(off,"",false)`，
    //     与 `init()` 里那次逐位相同 ⇒ 默认档输出逐字不变。
    if (!host.configureAudio(audio_parse.mode, audio_dump, sound, &err)) {
        std::fprintf(stderr, "emulator-lift-aot: 音频后端 configure 失败：%s\n", err.c_str());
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

    // ---- ② 载入 PE（**先核对 D1 的 pin**，再映射进 guest）----
    if (!host.loadImage(exe_path, &err)) {
        if (host.pinMismatch()) {
            // ★ D1：打印两个哈希 + exit 2（⛔ 不降级、不警告后继续）。
            std::fprintf(stderr, "emulator-lift-aot: exe pin 核对失败\n%s\n", err.c_str());
            return 2;
        }
        std::fprintf(stderr, "emulator-lift-aot: 载入 PE 失败（%s）：%s\n", exe_path.c_str(), err.c_str());
        return 1;
    }

    // ---- ③ 装配 guest 进程结构 + shim + cpu 初始寄存器 ----
    if (!host.prepare(&err)) {
        std::fprintf(stderr, "emulator-lift-aot: 平台 bring-up 失败：%s\n", err.c_str());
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
    lift::ControlInput control_input;
    if (control_any) {
        // ★ 暂停补偿：守卫钟 = 宿主单调毫秒 − 累计暂停毫秒（暂停不该把兜底窗口走掉）。
        control_input.attachClock(&host.clock());
        control_input.setFrameSource(&host, &presentFrameCount);
        control_input.requireCallbackBoundary();
        host.cpu().windows->setControlInput(&control_input);
    }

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

        // ★ ① `ctx.appdata`：根由宿主绝对化（`Vfs::setAppDataDir` 存的是 CLI 原串）。
        //   没有 `--appdata` ⇒ `available=false`（正常）；根不可用 / 落在安装树 ⇒ 一行 warn + 继续
        //   —— 插件能力缺失不是启动失败（⛔ 不 exit 2）。
        {
            std::string appdata_err;
            if (!plugin_host->attachAppData(appdata_dir, game_dir, &appdata_err)) {
                std::fprintf(stderr, "emulator-lift-aot: [plugin] ctx.appdata 不可用：%s\n",
                             appdata_err.c_str());
            }
        }
        // ★ ② `ctx.config`（2026-11-25）：`<--appdata>/plugin-config.json`（appdata 根；⛔ 不在 SAVE/）。
        //   ★ 必须在 `initFromFiles` **之前**读：配置文件的形状坏 = **装载失败**（exit 2，与
        //   `--plugin-param` 形状错误同口径），⛔ 不像 appdata 那样降级。
        {
            std::string config_err;
            if (!plugin_host->attachConfig(&config_err)) {
                std::fprintf(stderr, "emulator-lift-aot: --plugin 配置装载失败（exit 2）：%s\n",
                             config_err.c_str());
                return 2;
            }
        }
        // ★ ②' `--plugin-param` 的覆盖层：**attachConfig 之后、initFromFiles / start 之前**装进内存。
        //   多个 flag 按 CLI 出现顺序浅合并（`applyOverlay` 每次只改覆盖层，⛔ 不标脏 / 不写盘）。
        for (const auto& overlay : plugin_param_overlays) {
            std::string overlay_err;
            if (!plugin_host->applyConfigOverlay(overlay, &overlay_err)) {
                std::fprintf(stderr, "emulator-lift-aot: --plugin-param 覆盖失败（exit 2）：%s\n",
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
                std::fprintf(stderr, "emulator-lift-aot: --overlay-index ⇒ %s\n", patch_dir.c_str());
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
                                 "emulator-lift-aot: [plugin] ctx.patch 不可用：没给 --overlay-index，"
                                 "按 exe 目录 / 编译期根也没找到 manifest.json（available=false）\n");
                    for (const OverlayIndexCandidate& candidate : candidates) {
                        std::fprintf(stderr, "  [missing] %s（%s）\n", candidate.dir.c_str(),
                                     candidate.origin.c_str());
                    }
                } else {
                    std::fprintf(stderr, "emulator-lift-aot: --overlay-index ⇒ %s\n", patch_dir.c_str());
                }
                std::fflush(stderr);
            }
        }
        if (!patch_dir.empty()) {
            std::string patch_err;
            if (!plugin_host->attachPatchIndex(patch_dir, &patch_err)) {
                std::fprintf(stderr, "emulator-lift-aot: [plugin] ctx.patch 不可用：%s\n",
                             patch_err.c_str());
                std::fflush(stderr);
            } else {
                // 部分可用（manifest 有 mismatch）也要说出来：那是"有些脚本查不到"的唯一消息面。
                const std::string patch_note = plugin_host->patchReason();
                if (!patch_note.empty()) {
                    std::fprintf(stderr, "emulator-lift-aot: [plugin] ctx.patch：%s\n",
                                 patch_note.c_str());
                    std::fflush(stderr);
                }
            }
        }
        // ★ ④ 装载（**一个 context**：内置 settings 先求值，再按 CLI 顺序求值 entry）。
        //   任一失败 ⇒ 整体 exit 2（⛔ 不降级成"装了 N-1 个"）。
        std::string plugin_err;
        if (!plugin_host->initFromFiles(plugin_paths, plugin_params, host.uiHostOps(), &plugin_err,
                                        exeDirOf(args.empty() ? std::string() : args[0]))) {
            std::fprintf(stderr, "emulator-lift-aot: --plugin 装载失败（exit 2）：%s\n",
                         plugin_err.c_str());
            return 2;
        }
        // ★ Edit / EngineRead：`host.cpu().mem`（`init()` 之后才可读）。
        plugin_host->attachMemory(*host.cpu().mem);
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
            std::fprintf(stderr, "emulator-lift-aot: --plugin start 失败（exit 2）：%s\n",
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
                             "emulator-lift-aot: ⚠ AGERC.DLL 装载失败 ⇒ 继续（降级为\"没有 AGERC 镜像\"）\n"
                             "  %s\n  ⇒ LoadLibrary(\"AGERC.DLL\") 会返回 0 + 错误 126\n",
                             err.c_str());
            }
        } else {
            std::fprintf(stderr,
                         "emulator-lift-aot: ⚠ --game-dir 下没有可解析的 AGERC.DLL（%s）⇒ "
                         "LoadLibrary(\"AGERC.DLL\") 会返回 0 + 错误 126\n",
                         verr.c_str());
        }
    }

    // ---- ④ 生成物在不在场：**响亮**报告（⛔ 不许静默跑成空壳）----
    if (!lift::aot::generatedPresent()) {
        std::fprintf(stderr,
                     "\n"
                     "⛔ emulator-lift-aot: **没有生成物**\n"
                     "   构建期缺 `clang` / 执行源（corpus/assets/age/AGE.EXE__dumped.sectfix.EXE）/\n"
                     "   `aot/closure.txt` 的任一项 ⇒ 这个 exe 里**没有任何 lifted 函数**，派发表为空\n"
                     "   （构建仍然成功，但**不能执行**）。⛔ 不静默跑成空壳：只打 bring-up 读数后 exit 1。\n"
                     "   修：装上 clang（`clang --version`）并确认执行源在场后重新 configure / build。\n\n");
        std::printf("emulator-lift-aot: Shape A —— bring-up 读数（**没有生成物，未执行任何 guest 指令**）\n");
        host.printReadout(stdout, run_opts.region_log, readout_detail);
        std::fflush(stdout);
        return 1;
    }

    // ---- ④' AOT **形状**进二进制 + 启动第一屏一行（设计 §4.1-4）----
    //   `LIFT_AOT_SHAPE` 由 CMake 从 `LIFT_AOT_SPLIT` + `-O2`（+ LTO 档的 `-lto` / `-abi` …）派生：
    //   OFF 档是 `single-O2` / `splitN-O2`；LTO 档带 `-lto` 后缀（默认 mac = `split8-O2-lto-abi`）。
    //   ⇒ 横幅的 `-O2` 之后按 shape 里有没有 `-lto` 派生 ` · LTO`（⛔ 不写死，否则 LTO 档会变半句假话）。
    //   将来真有 dev 档，它的值必须带 `-NOT-A-JUDGE` ⇒ 这里同时打警示，让人**无法**在 dev 档上得出性能结论。
    {
        const char* shape = LIFT_AOT_SHAPE;
        const bool lto = std::strstr(shape, "-lto") != nullptr;
        // ★ 形状是**构建形状回显**（开发者读数）⇒ 只给 `--log-level info`。默认档不打。
        if (readout_detail) {
            std::printf("emulator-lift-aot: AOT 形状 LIFT_AOT_SHAPE=\"%s\"（split=%d · -O2%s）\n", shape,
                        static_cast<int>(LIFT_AOT_SPLIT), lto ? " · LTO" : "");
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
                             "emulator-lift-aot: --plugin 的 render 需要宿主字体（exit 2）：%s\n",
                             font_err.c_str());
                return 2;
            }
            // ★ 字体**在装载之后**才接线（装载时还不知道模块有没有 render）；所有注册项共享同一份。
            plugin_host->setFont(font);
            std::string adopt_err;
            if (!sdl_display->adoptOverlayScript(*render_script, &adopt_err)) {
                std::fprintf(stderr, "emulator-lift-aot: --plugin 的 render 接不进叠层（exit 2）：%s\n",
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
        std::printf("emulator-lift-aot: Shape A —— bring-up 完成，开始执行（派发表 %zu 项）\n",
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
    // ★ 构建期库内建的**启动 readout**（2026-11-27 默认档清理）：这一趟的二进制到底带了哪几个内建 EA
    //   （来自 `lift_pin.h` 的已校验列表，⛔ 不在运行期读表文件）是**构建形状回显**，一次 run 里不变
    //   ⇒ 只在 `--log-level info` 及以上打（收口的 `intrinsics: fast=/decline=/disabled=` 计数同理）。
    //   `--no-intrinsics` 只关闸门；IR 里的闸门块 / 快路径是构建期决定的 ⇒ 这里如实说 "off"。
    if (readout_detail) {
        const std::size_t ni = lift::aot::pinnedIntrinsicCount();
        std::string line = "intrinsics: ";
        if (ni == 0) {
            line += "none（本二进制没有构建期内建表）";
        } else {
            line += run_opts.no_intrinsics ? "off(--no-intrinsics)" : "on";
            line += "  table=";
            for (std::size_t i = 0; i < ni; ++i) {
                const lift::aot::AotIntrinsic it = lift::aot::pinnedIntrinsic(i);
                char b[96];
                std::snprintf(b, sizeof(b), "%s0x%08X/%s", i == 0 ? "" : ",",
                              static_cast<unsigned>(it.ea), it.name);
                line += b;
            }
            char b[64];
            std::snprintf(b, sizeof(b), "  fast-max=%u B  [A/B: --no-intrinsics]",
                          static_cast<unsigned>(lift::kMemcpyFastMaxBytes));
            line += b;
        }
        std::printf("%s\n", line.c_str());
    }
    std::fflush(stdout);

    // =====================================================================================
    // ⑤' 控制层端点（`--control-root`；缺省**完全不启动** ⇒ 默认档逐字节不变）
    //   ★ 起在 GPU bring-up / prepare / 生成物检查**之后**：没有可跑的东西就不该监听端口。
    //   ★ `exe_sha256` 取 `host.image().sha256`（与 pin 同源）；`present` 取 `windowHidden()`
    //     （⛔ 不由 `--present` 推：`auto` 会静默回落隐藏窗 —— `design-review.md` §2-2）。
    //   ★ 监听失败 ⇒ **exit 2 + 点名端口**（判据 12）；⛔ 不静默换端口、⛔ 不降级成"没有控制层"。
    // =====================================================================================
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
            std::fprintf(stderr, "emulator-lift-aot: 控制端点启动失败（exit 2）：%s\n", ctl_err.c_str());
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

    // ---- ⑥ 执行 ----
    const lift::aot::AotRunResult r = host.run(run_opts);
    // ★ 与已退役解释器臂同一条收口：先摘事件泵，再打摘要（⛔ 不让泵在收口后碰窗口）。
    if (present_window_active) host.cpu().windows->clearHostEventPump();
    // ---- ⑥'' 控制层收口：**摘要之前**（design-ws §2.3 第 6 条：⛔ 不先打摘要再 join，
    //   那会让"端点已消失"这句话晚于摘要出去，人就会读到假象）。
    //   `bye.reason` = run 的停机原因（⛔ 不等于命令名；`requested_by` 另有一格区分 client/idle/orphan）
    //   `bye` 先于摘要 ⇒ 判据 14 的"bye 先于摘要"。
    host.setControl(nullptr);
    if (control_started) {
        // ★ `bye` 两个字段各管一件事（父级裁决）：`reason` = run 为什么结束（窗口类停机用
        //   `window-closed`，⛔ 不等于命令名）；`requested_by` = 谁请求的（窗口关闭 = `client`）。
        const std::string run_reason =
            r.host_stop_reason.empty() ? lift::aot::aotStopName(r.reason) : r.host_stop_reason;
        const char* requested_by = r.host_stop_reason == "window-closed" ? "client" : nullptr;
        control.shutdown(run_reason, requested_by);
    }
    // ---- ⑥' 控制层输入队列收口：**跑结束前必须抬**（否则下一次 run 会看到"按钮一直按着"）----
    //   `releaseAll()` 抬起待办的按钮 + 把 Program 的电平交还 OS；不是 step、不推进入口。
    //   ★ 控制会话**不按会话收口**（没有 `closeSessionIfDone`）：所有权保持到这一句。
    if (control_any) control_input.releaseAll(*host.cpu().windows);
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
    // ★ B2′（2026-11-29）：**一次性**读数（⛔ 不周期打；`AGENTS.md` §12.8-3 允许一次性输出）。
    //   缺省档也打这一行：它是"导入直呼真的被走到 / 回退到哪"的唯一读面，收口后没有第二个观测点。
    //   · `fast`     = ClockMs 快路径（完全在宿主里跑完，没进 trampoline）
    //   · `generic`  = 命中表但返回桩 EA（交回 trampoline 跑 shim + 后置段）
    //   · `fallback` = 没命中 / 槽值被改写 / `--no-shim-import` ⇒ 返回**槽值**
    //   · `generic`  = 命中表且槽值 sane ⇒ 返回桩 EA（交回 trampoline 跑 shim + 后置段）
    //   · `fallback` = 没命中 / 槽值被改写 / `--no-shim-import` ⇒ 返回**槽值**
    //   · `clock_fast` = M2′：**trampoline 的 shim 分支**走 ClockMs 快路径的次数（`call reg` 站点）
    //   · `peek_fast`  = M4：同一分支走 PeekMessageA 直呼快路径的次数（**所有**到桩的调用形态：`call [IAT 槽]` 与 `call reg`）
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
    // ★ direct-clock（2026-11-30）：**一次性**行，只在 direct 真的走了一档时打 ⇒ 缺省档 /
    //   `--no-clock-direct` / `--no-shim-import` / `--no-s7` 的 stdout 逐字节不变。
    //   `hits` = 生成物 direct 站点执行快叶子的次数；`slow` = gate 命中但返回 stub（trace / off /
    //   clock=null / fast 降级）的次数。⛔ `clock_fast` **包含** `hits`，两者不可相加。
    {
        const lift::ShimImportReadout si = lift::shimImportReadout();
        if constexpr (lift::kInstrument) {
            if (si.clock_direct != 0 || si.clock_direct_slow != 0) {
                std::printf(
                    "clock-direct: hits=%llu slow=%llu（slow = trace/--no-shim-clock-fast/clock=null/"
                    "fast!=ClockMs；返回 stub）\n",
                    static_cast<unsigned long long>(si.clock_direct),
                    static_cast<unsigned long long>(si.clock_direct_slow));
            }
        } else if (si.clock_direct_slow != 0) {
            // ★ `hits` 是热路径计数（OFF 档没有）；`slow` 是冷路径、恒开 ⇒ n/a + 实数。
            std::printf(
                "clock-direct: hits=n/a slow=%llu（LIFT_INSTRUMENT=OFF；slow = trace/"
                "--no-shim-clock-fast/clock=null/fast!=ClockMs；返回 stub）\n",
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
    //   · `--no-shim-direct` / trace / windows=null / fast 降级会打 `hits=0 slow=…`；
    //   · 只有 `--no-shim-import` / `--no-s7` / 无 Peek 站点时**不打印**（stdout 与 B2′-only 相同）。
    //   `hits` = 绝对槽 direct 站点执行 `liftPeekShimFast` 的次数；`slow` = gate 命中但返回 stub
    //   （trace / off / windows=null / fast 降级 / LIFT_WATCH）的次数。
    //   ⛔ `peek_fast` **包含** `hits`，两者不可相加。
    {
        const lift::ShimImportReadout si = lift::shimImportReadout();
        if constexpr (lift::kInstrument) {
            if (si.peek_direct != 0 || si.peek_direct_slow != 0) {
                std::printf(
                    "peek-direct: hits=%llu slow=%llu（slow = trace/--no-shim-direct/"
                    "--no-shim-peek-fast/windows=null/fast!=PeekDirect/LIFT_WATCH；返回 stub）\n",
                    static_cast<unsigned long long>(si.peek_direct),
                    static_cast<unsigned long long>(si.peek_direct_slow));
            }
        } else if (si.peek_direct_slow != 0) {
            // ★ `hits` 是热路径计数（OFF 档没有）；`slow` 是冷路径、恒开 ⇒ n/a + 实数。
            std::printf(
                "peek-direct: hits=n/a slow=%llu（LIFT_INSTRUMENT=OFF；slow = trace/"
                "--no-shim-direct/--no-shim-peek-fast/windows=null/fast!=PeekDirect/LIFT_WATCH；"
                "返回 stub）\n",
                static_cast<unsigned long long>(si.peek_direct_slow));
        }
    }
    if (r.reason == lift::aot::AotStop::DecodeError) {
        // ★ "EA 不在表里 / 不是 shim" 这一类**必须**在 stderr 上也响亮一次（stdout 的摘要可能被管道吞）。
        std::fprintf(stderr, "emulator-lift-aot: ⛔ 停在一个派发表里没有的 EA：%s\n", r.detail.c_str());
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
