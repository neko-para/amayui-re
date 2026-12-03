// emulator-lift · PE 载入（节表 / 导入表 / 入口 / sha256）+ guest 进程结构
//
// ★ 镜像只能认 **PE 节表**（README §2.6；证据见 plan §3 F3：`.lst` 只出现 6 段，seg002 有 11065 行 `db ?`）
//   ⇒ ⛔ 不要从 `.lst` 复原因像，也不要把 `.c` 里的 `dword_XXXX` 当成 C 变量。
// ★ 执行源的字节由 sha256 自证：必须等于 `.lst` 头部的 `; Input SHA256 :`（plan §4 D1）。
//   不符 ⇒ **拒绝启动**并把两侧都打印出来（⛔ 不许自动改用另一份 exe）。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "runtime/memory.h"
#include "runtime/vfs.h"

namespace lift {

struct PeSectionInfo {
    char name[9] = {};
    std::uint32_t va = 0;          // RVA
    std::uint32_t vsize = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;
    bool executable() const { return (characteristics & 0x20000000u) != 0; }
    bool written() const { return (characteristics & 0x80000000u) != 0; }
};

struct PeImportInfo {
    std::string module;    // 大写还是原样？保持 PE 里的原样（对照 census 用原样）
    std::string name;      // 按名字导入时非空
    std::uint32_t iat_rva = 0;
    // ★ 2026-11-05（REQ-01M6KK2C6TKBA88M6EXG1H7E5B）：导入描述符的身份 = PE 里的**原始 RVA**，
    //   ⛔ 不是换算后的文件偏移。`original_first_thunk == 0` 是合法形态（部分链接器只填 FirstThunk），
    //   这时要**如实保留 0**，不能拿 FirstThunk 冒名顶替（A5 的诊断要能说清"坏在哪张表"）。
    std::uint32_t original_first_thunk = 0;  // 描述符 +0x00 OriginalFirstThunk
    std::uint32_t first_thunk = 0;           // 描述符 +0x10 FirstThunk
    // 描述符在导入表里的序号（0 起）。同一描述符的多个函数共用同一个序号 ⇒ 诊断能回查"是哪一张表"。
    std::uint32_t descriptor_index = 0;
    std::uint16_t ordinal = 0;
    bool by_ordinal = false;
};

struct PeImage {
    std::string path;
    std::vector<std::uint8_t> bytes;
    std::string sha256;            // 小写十六进制
    std::uint32_t image_base = 0;
    std::uint32_t entry_rva = 0;
    std::uint32_t entry_ea = 0;
    std::uint32_t size_of_image = 0;
    std::uint32_t size_of_headers = 0;
    std::uint32_t size_of_stack_reserve = 0;
    // ★ 资源目录（DataDirectory[2]）的**原始值**：只记录，不在载入阶段解析。
    //   解析归 `runtime/pe_resource.h` 的 `PeResources`（plan §4 D6 / §6 P0）。
    //   两者都为 0 ⇒ 这个镜像没有资源目录（不是错误：无资源的镜像照样能跑）。
    std::uint32_t resource_rva = 0;
    std::uint32_t resource_size = 0;
    std::vector<PeSectionInfo> sections;
    std::vector<PeImportInfo> imports;

    const PeSectionInfo* sectionOfRva(std::uint32_t rva) const;
};

bool loadPeFile(const std::string& path, PeImage* out, std::string* err);
// 解析已经读进 `bytes` 的镜像（`loadPeFile` 内部调它；测试可以直接构造字节后用）
// ★ 坏输入一律**带原因返回 false**（⛔ 不许静默跳过：少读一条导入 ⇒ A5 的"静态缺口 = 0"假绿，
//   见 REQ-01M6JFZFCQ956CBFMKKQ37PCYK）。拒绝的形态：导入表 / thunk 表 RVA 解不出文件偏移、
//   thunk 表或描述符表没有 0 终止项、模块名 / 函数名读不到或没有 NUL 终止、FirstThunk 为 0、
//   IAT 槽位不落在任何节的虚拟范围里。
bool parsePeImage(PeImage& img, std::string* err);
// 把节按 `image_base + RVA` 映射进 guest（提交 + 清 .bss 部分）
// ★ "半载入"是不允许的：先**全量校验**（4 GiB 空间 / 头长度 / 每节的
//   `PointerToRawData + SizeOfRawData` 是否越出文件），再提交与拷贝 ⇒ 返回 false 时 guest 里**一个字节都没写**。
// ★ 要拷的字节 = `min(SizeOfRawData, VirtualSize)`（调用方自己填的结构也一样）：
//   `SizeOfRawData < VirtualSize` 是**合法的正常形态**（BSS 尾巴 / 资源虚拟尾部），⛔ 不是坏节。
// ★ 2026-11-05 加严：节头声明的**整个 raw 区间**必须落在文件里 —— 即使 `SizeOfRawData > VirtualSize`
//   的那段只是对齐填充、根本不会被拷进 guest，`PointerToRawData + SizeOfRawData > 文件长度` 也要拒绝。
//   取证与"为什么不会误杀真实 DLL"见 `image.cpp` 的 `mapPeImageAt` 第一遍注释。
bool mapPeImage(GuestMemory& mem, const PeImage& img, std::string* err);
// 同上，但映射到**指定的 guest 基址** `base`（不是 PE 头的 ImageBase）。
// ★ 2026-11-04 新口径：AGERC.DLL 作为**真实 guest 模块**装载 ⇒ 它的 ImageBase 可能与主镜像 /
//   堆 / 栈 / TEB / 桩页冲突，`Machine::loadAgercModule` 会先挑一个不冲突的 base 再调这里。
//   `mapPeImage` 等价于 `mapPeImageAt(mem, img, img.image_base, err)`（旧行为不变）。
bool mapPeImageAt(GuestMemory& mem, const PeImage& img, std::uint32_t base, std::string* err);

// guest 的地址布局（README §2.6 的布局建议，集中在结构里而不是散落成常量）
//
// ★ 口径（2026-12-02 重排）：下面每个字段都分开写"真机参考"与"模型选择"。
//   真机参考 = PE 头 / 公开文档 / 公开 trace 能给出的典型值；模型 = 本仓自定的区间 / 容量 / 排法。
//   ⛔ 本仓**没有**真机地址读数（0 条）⇒ 一律不写"真机实测"。
// ★ 引擎自己的 `VirtualAlloc` 随机窗 `0x30..0x4D`（`sub_414AC0`）是**真机用户态自由区**，不是禁区：
//   本布局**不**为它让路（arena 仍压掉 `0x30..0x37` 是自定 arena 的后果，另有单评估）。
struct GuestLayout {
    std::uint32_t image_base = 0x00400000u;   // 真机参考：PE 头 ImageBase；实际从 PE 头取，这里只作缺省
    // ---- 主线程栈（真机参考：PE `SizeOfStackReserve` = 1 MiB、保留区 base `0x00030000`、ESP 典型 0x0012FFxx）----
    // 真机保留区 = [0x00030000, 0x00130000)。模型：`stack_guard` 在保留区**下面**再留 1 页
    //   ⇒ `GuestMemory` 区间 = [stack_top-size-guard, stack_top) = [0x0002F000, 0x00130000)。
    //   TEB.StackBase = stack_top、TEB.StackLimit = stack_top-size = 0x00030000（与真机保留区下界
    //   逐位一致）；guard 只影响提交 / 区间标注，不进 TEB 字段。
    std::uint32_t stack_top = 0x00130000u;
    std::uint32_t stack_size = 0x00100000u;   // 真机参考：1 MiB（PE SizeOfStackReserve）
    std::uint32_t stack_guard = 0x00001000u;  // 模型：栈底再往下 1 页 guard（**不提交**）
    // ---- 进程堆（真机参考：堆在低位、从下往上长；模型：一整段连续区间 + 128 MiB 容量）----
    // 起点约束：① 必须在主镜像之上 —— 安装树 `AGE.EXE` 的 `SizeOfImage` = 0x26F000（末址 0x0066F000），
    //   本仓实际执行的是拆壳件（末址 0x005C4000）⇒ 按更保守的 0x00670000 之上取；
    //   ② 不得跨 AGERC.DLL 的 ImageBase 0x10000000 ⇒ 起点 + 0x08000000 ≤ 0x10000000。
    // 取 `0x00800000`（整齐、离镜像有余量）⇒ [0x00800000, 0x08800000)。
    // ★ 旧值 `0x10000000` 压在 AGERC 的 ImageBase 上，逼它换基址到 `0x40000000`（引擎窗里）⇒ 已改。
    std::uint32_t heap_base = 0x00800000u;
    std::uint32_t heap_size = 0x08000000u;
    // ---- surface arena（纹理像素 / 后缓冲 / 深度；**独立**的 `GuestHeap`，不并进主堆）----
    // ★ 容量是**自定模型**，不是真机上限：真机 D3D9 能同时驻留多少像素由驱动 / 显存（以及
    //   `D3DPOOL_MANAGED` 的换出策略）决定，**不可知**。书面依据 = `docs/03-emulator/external-docs.md`
    //   的偏离 #10 与 `docs/03-emulator/design-notes.md` 的 L3-arena-01（"只够一份屏工作集"的
    //   上限风险）。本值由 SAVE07 的战斗场景兑现：TITLE/FIELD 工作集已到 119,343,064 B，进战斗
    //   还要一张 2048×2048 页（含块头 16,777,224 B）⇒ 下限 136,120,288 B（129.81 MiB），
    //   128 MiB 差 1,902,560 B 装不下（`stop : resource-exhausted @ eip=0047839D`）。
    // ★ **仍是上限、不是保证**：256 MiB 只保证"一份屏工作集 + 这场战斗的装载"放得下；更大的工作集
    //   （更多常驻图集 / 更长的场景链）仍会耗尽。而且 128 MiB 时代它同时是"漏回收"的意外探测器
    //   （BUG-01 就是这么抓到的）—— 抬容量把那个探测器变钝了 ⇒ 换屏 `in_use` 不增长的守卫不能省。
    // ★ 基址**不动**（`0x28000000`）：`GuestHeap` 的 first-fit 从偏移 0 起扫 ⇒ 今天所有已存在的
    //   arena 分配地址一位都不变，只有"原来装不下的"才落进新增的高段。
    // ⛔ 不要把它与 AGERC 的 fallback base 搞成同一个数：两者必须**不相交**（见下一条）。
    std::uint32_t arena_base = 0x28000000u;
    std::uint32_t arena_size = 0x10000000u;  // 256 MiB ⇒ 上界 0x38000000
    // ---- AGERC.DLL 的 fallback base（PE 头里的 ImageBase 冲突时用它）----
    // ★ 真机参考：loader 尊重 PE 头里的 ImageBase（AGERC = `0x10000000`），放不下才按 `.reloc` 换基址。
    // ★ 这是**宿主常量 / 安全网**：heap 已移开 `0x10000000`（见上）⇒ 正常布局下**永不触发**；
    //   一旦触发就是布局 bug（说明 heap / arena / 栈 / 桩页 / bump 里又有东西占了 `0x10000000`；
    //   日志会点名"layout bug"）。
    // ★ 必须在 arena **之外**：arena 到 `0x38000000`，所以选 `0x40000000`（留 128 MiB 余量，
    //   也给 AGERC 的 `SizeOfImage`（实测 ≈0x1AC000）足够空间）。⛔ 不要挪回 `0x30000000`：那会落进
    //   arena ⇒ `loadAgercModule` 的 `fits()` 会拒 ⇒ **启动即响亮报错**（不是静默降级）。
    // ★ 两份消费者（`Machine::loadAgercModule` / `AotHost::loadAgercModule`）都引用本字段；
    //   关系不变量由 CTest `region-layout` 钉住。
    std::uint32_t agerc_fallback_base = 0x40000000u;
    std::uint32_t teb_ea = 0x7FFD0000u;
    std::uint32_t peb_ea = 0x7FFD1000u;
    std::uint32_t tls_array_ea = 0x7FFD2000u;  // TEB+0x2C 指向它（64 个槽）
    // ---- 导入桩页（模型）：不占真机的 KUSER_SHARED_DATA ----
    // ★ 真机参考：`0x7FFE0000` 是每进程固定映射的只读 OS 页（KUSER_SHARED_DATA）；真机
    //   `0x7FFF0000..0x7FFFFFFF` 也不可访问。⇒ 桩页从 `0x7FFE1000` 起，`0x7FFE0000` 那一页留给 KUSER。
    // ★ `0x2000` 槽 × 4 B = 32 KiB ⇒ [0x7FFE1000, 0x7FFE9000)（完全落在 `0x7FFF0000` 之下）。
    // 本游戏 `.lst` 0 处直接读 `0x7FFE0000` ⇒ 今天没有可见后果。
    std::uint32_t shim_page = 0x7FFE1000u;     // 导入桩页（每个导入一个唯一地址）
    std::uint32_t shim_slots = 0x2000u;        // 0x2000 = 8192 个槽（4 字节步进 = 32 KiB）
    std::uint32_t argv_block = 0x7FFD4000u;    // 命令行 / 环境块（CRT 启动读它）
    // ★ 音频 feeder（第二个 guest 线程）**自己的** TEB：真 Windows 每线程一个 TEB，`fs:[0]` 是
    //   **每线程**的 SEH 链头（`REQ-01M77MC1374HXC2JR7E0ZYSHQJ`：feeder 与主线程共用 TEB ⇒ Quit 的
    //   C++ throw 派发到 feeder 栈上已复用的 record ⇒ eip 落到 guest 堆）。
    //   **主进程布局不使用这一页**（TEB/PEB/TLS/argv/guest-text 的相对关系不变）⇒ 单独一个字段，
    //   只由 `AudioEngine::setupFeederContext()` 提交。落点已核为空页：0x7FFD3000 = guest-text（懒提交）、
    //   0x7FFD4000 = argv、0x7FFD5000 = 纯档夹具 argv、0x7FFFC000 = ddraw device、0x7FFFD000 = locale。
    //   ⛔ 不要在别处再抄一份这个地址：布局常量只留这里。
    std::uint32_t feeder_teb = 0x7FFD6000u;
    // ★ 音频 feeder 的**专用 guest 栈**（1 MiB，向下增长）：
    //   模型：放在主栈**之上**，并**保留与主栈顶 1 MiB 的间隔** `[0x00130000,0x00230000)`
    //   （与改动前的隔离量一致：旧布局 feeder 顶 `0x6FE00000` vs 主栈底 `0x6FF00000` 也是 1 MiB）。
    //   主栈 = [0x0002F000,0x00130000)（含 guard），feeder = [0x00230000,0x00330000)。
    //   feeder 顶 `0x00330000` 仍在主镜像 `0x00400000` 之下（之间留 0xD0000 = 832 KiB）。
    //   真机参考：第二个 1 MiB 栈会从低位再找一块空档（不像旧布局那样紧贴主栈下面排）。
    //   ★ 以前这个地址是 `audio.cpp` 里的字面量（`audio_stack_top_ = 0x6FE00000`）⇒ "feeder 从哪来"
    //     有两个答案，而 AGERC 选基址的冲突表（`AotHost::loadAgercModule` / `Machine::loadAgercModule`）
    //     也需要把这段算进"已用区间"。⇒ 搬进布局常量，**只留这一份**。
    //   ★ 判据：`feeder_stack_bottom - stack_top >= 0x100000`（1 MiB 间隔，见上），且与主栈 / guard 不重叠。
    std::uint32_t feeder_stack_top = 0x00330000u;
    std::uint32_t feeder_stack_size = 0x00100000u;  // 1 MiB（与主栈同尺寸）
    // ---- winmm 第二 guest 上下文的三页（设计 v2 §1.2 #5 / §2.5；P2 落布局，P3 提交）----
    // ★ 地址**不是**照抄设计 v2：那份写于 feeder 布局落地之前。这里按**当前**布局算：
    //   · TEB / TLS 两页：feeder TEB（`0x7FFD6000`）**之上**、KUSER_SHARED_DATA（`0x7FFE0000`）
    //     与桩页（`0x7FFE1000`）**之下**的空页 ⇒ `0x7FFD7000` / `0x7FFD8000`
    //     （`0x7FFD3000` = guest-text 懒提交、`0x7FFD4000` = argv、`0x7FFD5000` = 纯档夹具 argv
    //     都已占用；`0x7FFD7000` 起连续两个空页）。
    //   · 1 MiB 栈：放在**主镜像保守末** `0x0066F000`（`tests/region_layout.cpp` 的 ⑤）与
    //     heap 基址 `0x00800000` 之间 ⇒ `[0x006F0000, 0x007F0000)`；与主栈顶 `0x00130000`
    //     相距 0x5C0000、与 feeder 栈顶 `0x00330000` 相距 0x3C0000（都 ≥ 1 MiB）。
    // ★ 判据（`tests/region_layout.cpp`，CTest `region-layout`）：
    //   `winmm-disjoint`（与所有命名区间两两不相交、不倒扣、不越 4 GiB）+
    //   `winmm-stack-gap`（与主栈 / feeder 栈各 ≥ 1 MiB，方向不写死）。
    // ⛔ 不要在别处再抄一份这些地址：布局常量只留这里（`AotHost` / `Machine` 的 AGERC 冲突表
    //   都从这几个字段取）。
    std::uint32_t winmm_teb = 0x7FFD7000u;
    std::uint32_t winmm_tls_array = 0x7FFD8000u;
    std::uint32_t winmm_stack_top = 0x007F0000u;
    std::uint32_t winmm_stack_size = 0x00100000u;  // 1 MiB（与主栈 / feeder 栈同尺寸）
};

struct ProcessSetup {
    std::uint32_t stack_top = 0;      // 初始 esp 取这个值（8 字节对齐）
    std::uint32_t stack_bottom = 0;
    std::uint32_t teb = 0;
    std::uint32_t peb = 0;
    std::uint32_t cmdline_ea = 0;     // guest 里的命令行字符串
    std::uint32_t exe_path_ea = 0;
    std::uint32_t env_ea = 0;         // guest 里的环境块（UTF-16，NAME=VALUE\0…\0\0）
    // ★ A4 的**输入清单**（plan §5 A4）：这几项一变，执行路径就可能变 ⇒ trace 必须记下来。
    std::string exe_path;             // `--exe` 传进来的**宿主**原始路径串（只进 trace 输入清单）
    std::string guest_exe_path;       // guest 读到的 exe 全路径（`<guest 根>\AGE.EXE`）
    std::string cmdline;              // guest 读到的命令行
    std::string environment_ansi;     // 环境块的 ANSI 视图（人读 / 哈希用；分隔符 ';'）
};

// 建栈（1 MiB + guard 页）+ TEB/PEB + 命令行块 + 环境块。
// ★ fs 段基址指向 `teb`（由 CPU 的 `fsBase` 表示；⛔ 不是宿主的 fs）。
// ★ 2026-11-05 两个口径（都由 `vfs` 提供真源，⛔ 不在本函数里另写字符串）：
//   ① guest 的主模块路径 = `vfs.guestExePath()`（guest 根之下的 `AGE.EXE`）——引擎从 exe 路径
//      推导"安装目录"时必须得到游戏目录本身；宿主 `--exe` 字符串**不进 guest**。
//   ② 环境块 = `vfs.guestEnvironment()`（与 GetEnvironmentVariable* / 特殊目录同一份）。
bool setupProcessStructures(GuestMemory& mem, const PeImage& img, const GuestLayout& layout,
                            const Vfs& vfs, ProcessSetup* out, std::string* err);

}  // namespace lift
