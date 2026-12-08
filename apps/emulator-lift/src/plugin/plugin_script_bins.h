// emulator-lift · **插件脚本 BIN 注册**（`ctx.mountScriptBins` 的宿主侧）
//
// 做什么：把插件给的若干字节块合成一份 **zone-6 扩展索引**（`APPEND06.AAI`）+ 数据体
// （`APPEND06.ALF`），挂到 guest 根，让引擎 boot 时的 `*.AAI` 枚举看到它；之后
// `call-script 0x06000000+i` 就能装载 / 执行第 i 个 BIN。
//
// 两个后端（**同一个 JS API**，`opts.backend` 选）：
//   · `shadow`：把两个文件写进 `<--appdata>/Game/`（现有 VFS 读侧最高优先的影子层）。
//     插件运行期要写游戏目录时这是唯一不需要新 VFS 语义的路径。
//   · `virtual`：`Vfs::mountVirtualFile` 挂进内存（不落盘；见 `core/vfs.h` 的同名段）。
//   · `auto`：有 `--appdata` ⇒ shadow；否则 virtual。
//
// 合成口径（已核；见 `docs/03-emulator/plugin-script-bins/append-names.md` §7/§10）：
//   · AAI 头 268 B：`"S4AI"` + 0 + 标题（**逐字节** = `SYS4INI.BIN[+8..NUL)`）+ 0 填充 +
//     u32 zone = 6；TOC = `u32 archive_count=1` + 256B 归档名 + `u32 file_count=N` + N×80B 记录。
//   · ALF = 各 BIN 字节按 offset 顺序拼接（裸载荷，无头）。
//   · id = `(6 << 24) | fileIndex`。
//   · 文件名 = `$6$<name>`（引擎只把它当松散文件路径 / 反查键；唯一、NUL 在 64B 内、无分隔符）。
//
// ⛔ 本文件不 include `quickjs.h`（语言面在 `ui/`）；⛔ 不改三层读侧的优先级。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ui/plugin.h"

namespace lift {
class Vfs;
}  // namespace lift

namespace lift::plugin {

enum class ScriptBinBackend : std::uint8_t { Auto = 0, Virtual = 1, Shadow = 2 };

// `ctx.mountScriptFiles` 的字节上限（与 JS 侧 d.ts / `tools/plugin-bins.mjs` 同一个数）。
constexpr std::size_t kMaxScriptFileBytes = 64 * 1024;

// `"auto" | "virtual" | "shadow"`（大小写不敏感）；不认识 ⇒ false + error。
bool parseScriptBinBackend(const std::string& text, ScriptBinBackend* out, std::string* error);

// 按序在 `roots` 下找 `rel_path` 并读成字节（`roots` 里空串跳过）。
//
// 口径：① 命中即止（**第一个存在的文件**赢，⛔ 不合并内容）；② 大小 ≤ `max_bytes`（超 ⇒ false）；
// ③ 头必须是 v4 `SYS4450 `（8 字节签名逐个比；⛔ 不猜 v5 —— zone-6 ALF 只走 v4）。
// 失败 ⇒ false + `*error`，消息里带**试过的每个路径**（响亮：缺件要能一眼看出是哪个根没配）。
bool readScriptFileBytes(const std::vector<std::string>& roots, const std::string& rel_path,
                         std::size_t max_bytes, std::vector<std::uint8_t>* out, std::string* error);

// `<root>/bins`（宿主路径；去掉 root 的尾部分隔符）。给 `ctx.mountScriptFiles` 拼"插件模块目录"用。
std::string joinRootBins(const std::string& root);


// 只合成字节（不挂载）：读 `SYS4INI.BIN` 的标题并拼 AAI/ALF。失败 ⇒ false + error。
bool synthesizeAppend6(const Vfs& vfs, const std::vector<ui::PluginScriptBin>& bins,
                       std::vector<std::uint8_t>* aai, std::vector<std::uint8_t>* alf,
                       std::string* error);

// 合成 + 挂载；`ids` 回填 `0x06000000 + i`。失败 ⇒ false + error（**响亮**）。
bool mountScriptBins(Vfs& vfs, const std::string& appdata_dir,
                     const std::vector<ui::PluginScriptBin>& bins, ScriptBinBackend backend,
                     std::vector<std::uint32_t>* ids, std::string* error);

}  // namespace lift::plugin
