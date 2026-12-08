// emulator-lift · **AGE 引擎层：script global 的池布局 / 类型族 / ENC-DEC 读写**
//
// ⚠ 是否被其它 AGE 作品复用 = **待证**（需要第二部 AGE 的二进制或脚本来证）；本模块只承诺
//   "**可替换**"，不承诺"跨作品通用"。
// ★ 它是**与传输无关**的（不依赖 JSON / WebSocket / control 端点）—— 那只是**依赖方向**，
//   不是"跨引擎通用"的声明。放在 `src/runtime/` 是位置，不是"通用"的证明。
//
// ★ 这是什么（父级 2026-11-19 裁决）：script global 的「寻址 + ENC/DEC + 类型编码」只有这一份实现。
//   控制层（`global-get` / `global-set`）现在调它；QJS 侧将来也调**同一份引擎层实现**
//   （见 report 的 `## QJS 侧将来怎么接`）。⛔ 本模块里**没有** JSON / WebSocket / control 端点 /
//   `emu-ctl` / 暂停 / `serve()` 概念 —— 它只认 `GuestMemory` + `id` + `GlobalKind`。
//   ⇒ 将来要支持别的 AGE 作品 / 别的引擎，替换的正是**这一层**（上层不用动）。
//
// ★ 存储面 = **guest 内存**（AOT 臂没有宿主数组；见 `.tmp/emu-ctl-globals/analysis.md` §2.1）：
//     engine = rd32(kEngineSingletonGlobal)              // 0 ⇒ 未发布
//     base   = rd32(engine + 0x5D800 / 0x5D808 / 0x5D810) // **每次现读**（⛔ 不缓存：`0x6d` 会整体对调）
//     addr   = base + 4 * id（int / float）· base + 28 * id（string）
//     key    = rd32(engine + 0x5EC8C)
//     int/uint：槽里是 ENC(value, key)（**⛔ 不是明文**）；float：槽里就是 IEEE-754 裸 32 位；
//     string ：槽里是一个 MSVC `std::string`（24 B），文本按 CP932 存，本模块读成 UTF-8。
//
// ★ id 的语义：**raw 池下标**（脚本 token `(global-int b1b6)` 里的 `b1b6` 就是 hex raw，不是名字）；
//   ⛔ 没有「名 → id」映射。池容量是**运行期状态**（`Engine+0x5D7E8/0x5D7EC/0x5D7F0` 的计数），
//   可寻址范围 = `0..count`（含 count；fill 循环按 `count + 余量 + 1` 分配，详见 analysis §2.2）。
//
// ★ 哑原语纪律：⛔ 不猜类型（kind 由调用方给）、⛔ 不挑时机、⛔ 不重试、⛔ 不写后校验、
//   ⛔ 不为任何具体 global / 选项开特例。
//
// ★ 分层：`src/runtime/**` 不依赖 quickjs / `src/ui/**`；`src/ui/**` 可以依赖它。
//   ⚠ 这条只是**依赖方向**（runtime 不反向依赖 UI）；⛔ 不构成"跨引擎通用"的声明。
#pragma once

#include <cstdint>
#include <string>

#include "ui/guest_string.h"  // 记录级写（编码无关）+ 记录几何常量

namespace lift {

class GuestMemory;
class GuestHeap;

// =====================================================================================
// 存储几何（EA / spec 锚；常量集中放一处 ⇒ 测试夹具与实现用同一份偏移）
// =====================================================================================
// `packages/age-format/src/engine/layout.mts:29-38` 的 `GLOBAL_SLOTS`；取址 EA `0x42AF2F..35`
// （`layout.mts:260` 的 `mov edx,[esi+5D800h]` / `lea eax,[edx+ecx*4]`）。
inline constexpr std::uint32_t kScriptGlobalIntBaseOffset = 0x5D800;    // 全局整型池当前基址
inline constexpr std::uint32_t kScriptGlobalFloatBaseOffset = 0x5D808;  // 全局浮点池当前基址
inline constexpr std::uint32_t kScriptGlobalIntCountOffset = 0x5D7E8;   // int 计数槽
inline constexpr std::uint32_t kScriptGlobalFloatCountOffset = 0x5D7EC; // float 计数槽
inline constexpr std::uint32_t kScriptGlobalIntKeyOffset = 0x5EC8C;     // int 编码 key（唯一写点 EA 0x417359）
inline constexpr std::uint32_t kScriptGlobalSlotBytes = 4;              // int / float 元素宽度
                                                                        // ⛔ 不要拿它算 string（元素 28 B，见下）

// ---- 全局**字符串**池（第二期；同一份 `GLOBAL_SLOTS`）----
// base / count：`layout.mts:29-38`；EA 分配器 `0x415248`（`mov eax,[ebx+5D7F0h]`）+
// `0x415358`（`mov [esi-30h],eax` 写 `Engine+0x5D810`）；读原语 `0x41C0E2`（`mov eax,[ecx+5D810h]`）。
// 元素步长 28：EA `0x415256`（`mov edx,1Ch`）/ `0x4152A9`（`eh vector constructor iterator(...,1Ch,...)`）；
// 读原语的 `lea edx,[eax*8] / sub edx,eax`（7·idx ×4 = 28·idx）。
inline constexpr std::uint32_t kScriptGlobalStringBaseOffset = 0x5D810;   // 全局字符串池当前基址
inline constexpr std::uint32_t kScriptGlobalStringCountOffset = 0x5D7F0;  // string 计数槽
inline constexpr std::uint32_t kScriptGlobalStringSlotBytes = 28;         // **元素步长**（不是 sizeof(std::string)）

// ★ 元素 `+0` 是一个 MSVC `std::string`（24 B）；`+0x18..+0x1B`（28 − 24 的差额）引擎的 ctor /
//   dtor / 读 / 写**都不碰** ⇒ 本模块也不读。⚠「值本体 24 B」与「元素步长 28 B」是**两个数**。
//   ★ 记录本体的几何（size/cap 偏移、SSO 阈值、容量上限）**唯一真源**在 `ui/guest_string.h`
//     （记录级原语与这里共用一份；下面只是保留旧名，⛔ 不要在别处再写一遍字面量）。
inline constexpr std::uint32_t kScriptGlobalStringSizeOffset = kGuestStringSizeOffset;          // `_Mysize`
inline constexpr std::uint32_t kScriptGlobalStringCapacityOffset = kGuestStringCapacityOffset;  // `_Myres`
inline constexpr std::uint32_t kScriptGlobalStringValueBytes = kGuestStringValueBytes;          // 24 B
// 内联判别 = **capacity < 16（无符号）**（EA `0x41C0D7`：`cmp [+0x14],10h / jb`）；⛔ 不要用 size 判。
inline constexpr std::uint32_t kScriptGlobalStringInlineThreshold = kGuestStringInlineThreshold;
// 容量的合理上限（自定 1 MiB）：超了就是垃圾字段 ⇒ 坏记录，⛔ 不 clamp、⛔ 不截断。
inline constexpr std::uint32_t kScriptGlobalStringMaxCapacity = kGuestStringMaxCapacity;

// =====================================================================================
// 类型 / 错误 / 值
// =====================================================================================
// ★ 引擎的槽里**没有运行期类型标签**（标签在脚本操作数里，不在槽里：`40-pools.md:12, 52`）
//   ⇒ kind 只能是**调用方断言**；本模块能校验的是「请求值是否符合这个断言」，不是「槽是不是这个类型」。
//   四种 kind 都**已实现读**（String 读 = 记录解包 + CP932→UTF-8，见 `readGlobal`）。
//   写：int/uint/float 走标量入口 `writeGlobal`；String 走**记录级**入口 `writeGlobalString`。
enum class GlobalKind : std::uint8_t { Int = 0, Uint = 1, Float = 2, String = 3 };

// ⛔ 协议错误 reason 只有这五项（`None` = 没错误）。调用方负责把它们翻成自己的传输错误码；
//   本模块不认识 HTTP / WebSocket / JSON。
//   `BadRecord` 只由 string 产生（记录字段自相矛盾）。
//   `OutOfMemory` 只由 string **写**产生（记录增长时 guest 堆分配失败）—— 与"值编不出来"
//   （`EncodeFailed`）分开：一个是容量，一个是码页。
enum class GlobalError : std::uint8_t {
    None = 0,
    IdOutOfRange,
    TypeMismatch,
    EncodeFailed,
    BadRecord,
    OutOfMemory
};

const char* globalKindName(GlobalKind kind);   // "int" / "uint" / "float" / "string"
const char* globalErrorName(GlobalError err);  // "none" / "id_out_of_range" / "type_mismatch" /
                                               // "encode_failed" / "bad_record" / "out_of_memory"
// 给人看的一句话（**静态字面量**；调用方决定是否把它放进 message）。⛔ 客户端不许按它分支。
const char* globalErrorDetail(GlobalError err);

// 一次读 / 写携带的值。**只含值**（没有 guest 指针）⇒ 可跨线程拷贝。
//   · int / uint：`u32` = 32 位位模式（写：调用方填；读：模块填 DEC(raw)）
//   · float     ：`f64` = 语义值（写：调用方填；读：模块填 IEEE 位模式 → double）
//   · `raw`     ：槽里的**原始 32 位**（读：模块填；写：忽略）—— 诊断 / 逐位核对的唯一证据
//   · `text`    ：**只对 kind = String 有效**：已解码的文本（UTF-8）。其余 kind 恒为空串。
//                 ⛔ 不是 `string_view`（池内存随时会被 guest 改写 ⇒ 会悬垂）；值拷贝、没有 guest 指针。
struct GlobalValue {
    GlobalKind kind = GlobalKind::Int;
    std::uint32_t index = 0;  // 读：模块回显的 id（写：忽略）
    std::uint32_t u32 = 0;
    double f64 = 0.0;
    std::uint32_t raw = 0;
    std::string text;
};

// =====================================================================================
// 读写（每次调用都重新读 Engine / 池基址 / 计数 / key；⛔ 无缓存）
// =====================================================================================
// 成功 ⇒ true 且 `*err = None`；失败 ⇒ false 且 `*err` ∈ {IdOutOfRange, TypeMismatch, EncodeFailed, BadRecord}。
//   · IdOutOfRange = engine 未发布 / 池基址为 0 / `id > 运行期计数` / 地址回绕或未提交
//                    （string 的"记录本体 0x18 或堆文本 size 未提交"也归这条）；
//   · TypeMismatch = 写入值的 kind 与实参不符，或**写** String（写面未实现；读不再走这条）；
//   · EncodeFailed = int/uint 的 key 读不到（无法编码 / 解码）；
//   · BadRecord    = string 记录自相矛盾（`size > cap` / `cap > 1 MiB` / `cap >= 16 但 ptr == 0` /
//                    `cap < 16 但 size > 15` / 解出坏字节）—— ⛔ 不静默截断、⛔ 不当空串。
bool readGlobal(const GuestMemory& mem, std::uint32_t id, GlobalKind kind, GlobalValue* out, GlobalError* err);
// ★ 写面：标量入口 `writeGlobal` 只开 int / uint / float。`kind == String` **在寻址之前**显式返回
//   `TypeMismatch`：那条路是**一条 store**，把记录头 4 字节（内联串 = 前 4 个字符；堆串 = 堆指针）
//   当 dword 写 = 静默内存损坏。
bool writeGlobal(GuestMemory& mem, std::uint32_t id, GlobalKind kind, const GlobalValue& value, GlobalError* err);

// ★ **global 槽的 SJIS/CP932 写**（= 插件 `tick.edit.global.set("string", …)` 的落点）。
//   两层分开（⛔ 不要把编码塞进记录级）：
//     ① 本函数：`locateSlot(String, id)` → **UTF-8 → CP932**（`utf8ToCp932`，坏字符 ⇒ `EncodeFailed`）
//        → 调 `writeGuestStringRecord`（记录级、编码无关）。
//     ② `writeGuestStringRecord`（`ui/guest_string.h`）：只认「记录地址 + 字节」，做三分支
//        （原地 / 纯内联 / grow）与分配、释放、`cap` 归一。
//   ⇒ 别的消费者（例如 `0x3F2 cmd=1` 自己解析出的 `dst:str` 记录地址）直接用 ②，不必背
//     "global 池 + CP932" 这一层；只有要写 **global 槽** 的调用方才走 ①。
//   `value.kind` 必须是 String，`value.text` 是 UTF-8。
bool writeGlobalString(GuestMemory& mem, GuestHeap& heap, std::uint32_t id, const GlobalValue& value,
                       GlobalError* err);

// float 的**裸 32 位**写（NaN / -0.0 这类逐位往返；JSON 层走 `writeGlobal` 的 `f64` 那条）。
bool writeGlobalFloatBits(GuestMemory& mem, std::uint32_t id, std::uint32_t bits, GlobalError* err);

}  // namespace lift
