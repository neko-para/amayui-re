// emulator-lift · `LIFT_DEV_CONTROL` 的 C++ 面（**唯一**的编译期开关判据）
//
// ★ 口径（记录项 4；`.tmp/cleanup/boundary-design.md` §4）：
//   · ON  = dev / 验收档（三个 preset 显式 `-DLIFT_DEV_CONTROL=ON`）：`--until` / `--max-insns` /
//           `--control-*`、`Control` 端点、块边界上的 dev 闸门都在。
//   · OFF = 产品 / 体验档；**缺省就是这一档** ⇒ 这条命令面**根本不认识**（未知参数 + exit 2）、
//           帮助里不出现、`control_ws.cpp` / `control_input.cpp` 不进 target。
// ★ 门的写法统一 `if constexpr (lift::kDevControl)`（与 `kInstrument` 同一条纪律）；`#if` 只用于
//   **必须两种档都编不过**的分支（CLI 解析分支 / usage 行 / CMake 源列表）—— 那些地方被门住的
//   代码在 OFF 档**没有定义可引用**（`Control` / `ControlInput` 不进 target）。
// ★ 与 `LIFT_INSTRUMENT` **正交**：仪器是"看得见多少"，dev control 是"命令面在不在"；
//   ⛔ 不要合并这两个开关。
#pragma once

// ★ 直接编 .cpp（不经 CMake 的夹具）时的缺省：**OFF**（与产品 / 体验档一致）；
//   CMake 显式传的 `LIFT_DEV_CONTROL=ON/OFF` 优先（目录级 `add_compile_definitions`）。
//   ⛔ 不要反过来缺省 ON —— 那会让"忘了传宏"的构建静默背上控制层。
#ifndef LIFT_DEV_CONTROL
#  define LIFT_DEV_CONTROL 0
#endif

namespace lift {

inline constexpr bool kDevControl = (LIFT_DEV_CONTROL != 0);

// ★ `--help` 的两段 dev-control 文本：OFF 档是空串 ⇒ `usage()` 的格式串里对应 `%s` 不吐任何字符。
//   `usage()` 是一条 printf（不是逐行开关）⇒ 只把**段落**交给这里，⛔ 不在那里面写 `#if` 切碎格式串。
//   ★ 两段分开的理由 = 它们在 `--help` 里的位置不同（`--max-insns` / `--until` 跟着停机参数走，
//     `--control-*` 在自己的 `★ 控制层` 段里），合一段会挤错地方。
inline constexpr const char* kDevControlRunLimitUsage =
    kDevControl ? "  --max-insns N           guest 指令数上限（缺省 0 = 不限）\n"
                  "  --until EA              跑到 EA（块边界）后停（hex；缺省关）\n"
                : "";
inline constexpr const char* kDevControlEndpointUsage =
    kDevControl
        ? "\n"
          "★ 控制层（缺省不启动；需显式 --control-root）：\n"
          "  --control-root <dir>      端点文件目录\n"
          "  --control-port N          端口（缺省 0 = 系统分配）\n"
          "  --control-idle-timeout S  暂停且无命令 S 秒后自行 quit（缺省 300）\n"
          "  --control-orphan-timeout S  客户端断开且仍暂停 S 秒后自行 quit（缺省 10）\n"
          "  --control-predicate-timeout S  resume --for-ms/--for frames 等不到谓词的超时秒数（缺省 30）\n"
        : "";

}  // namespace lift
