// emulator-lift · script global typed 读写的**AGE 引擎层实现**（控制层与将来的 QJS 侧共用同一份）
//
// ★ 口径见 `runtime/script_globals.h`（⚠ 是否被其它 AGE 作品复用 = 待证；本模块只承诺"可替换"）。
// ★ 三条硬纪律（在这个文件里逐条可见）：
//   ① **每次现读** `Engine` / 池基址 / 计数 / key —— `0x6d` 的 memflip 只对调 `+0/+4` 两个槽，
//      缓存基址就会在翻页后写错组（analysis §2.2 / §2.4）；
//   ② int/uint 槽里是 `ENC(value, key)`，**⛔ 不是明文**（写明文 ⇒ 引擎 DEC 出垃圾）；
//   ③ 所有 guest 读都先 `committed()`：`GuestMemory::rd32` 在非 safe mode 下**不检查**页是否提交
//      （`memory.h:331-337`）⇒ 少了这一句就是野指针崩溃，不是"读到 0"。
#include "ui/script_globals.h"

#include <cfloat>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "core/cp932.h"       // cp932ToWide + utf16ToUtf8 + utf8ToCp932（自有码表；⛔ 不借 MultiByteToWideChar）
#include "core/engine_marker.h"
#include "host/instr_hook.h"  // ★ S0：持久写赢过瞬时覆盖（见下面三处 `instrHookCancelPendingAt`）
#include "core/memory.h"
#include "host/value_codec.h"

namespace lift {
namespace {

// 一次寻址的结果：槽地址 + 它所属的 Engine（int/uint 还要用 engine 读 key）。
struct SlotLocation {
    std::uint32_t addr = 0;
    std::uint32_t engine = 0;
};

// `Engine + 0x5EC8C`（int 编码 key）是本模块用到的**最大**偏移；string 池基址 `0x5D810` /
// 计数槽 `0x5D7F0` 都在它下面。⛔ 旧注释写"string 池基址…本实现不读它"——已不成立（第二期读了）。
constexpr std::uint32_t kMaxEngineOffset = kScriptGlobalIntKeyOffset;  // 0x5EC8C 更大，取它
static_assert(kMaxEngineOffset >= kScriptGlobalFloatBaseOffset, "上界必须覆盖所有偏移");
static_assert(kMaxEngineOffset >= kScriptGlobalStringBaseOffset, "上界必须覆盖 string 池基址");
static_assert(kMaxEngineOffset >= kScriptGlobalStringCountOffset, "上界必须覆盖 string 计数槽");

bool readSlot32(const GuestMemory& mem, std::uint32_t ea, std::uint32_t* out) {
    // ★ 非 safe mode 下 `rd32` 不查提交位（memory.h）⇒ 这里必须自己先查。
    if (!mem.committed(ea, 4u)) return false;
    *out = mem.rd32(ea);
    return true;
}

// 寻址：engine 未发布 / 池基址 0 / `id > count` / 地址回绕 / 槽未提交 ⇒ IdOutOfRange。
// ★ 几何**按 kind 取局部值**（基址 / 计数 / 步长 / 提交长度）。⛔ 不要改 `kScriptGlobalSlotBytes`
//   （4 B 是 int/float 的基准，4 个测试文件按它算地址基准）：string 走 28 B + 整值本体 0x18 的提交检查。
GlobalError locateSlot(const GuestMemory& mem, GlobalKind kind, std::uint32_t id, SlotLocation* out) {
    std::uint32_t base_off = kScriptGlobalIntBaseOffset;
    std::uint32_t count_off = kScriptGlobalIntCountOffset;
    std::uint32_t stride = kScriptGlobalSlotBytes;      // int / uint / float = 4
    std::uint32_t committed_len = 4u;                   // 只提交了前 4 字节也算"在"
    switch (kind) {
        case GlobalKind::Int:
        case GlobalKind::Uint:
            break;  // 缺省就是 int 池
        case GlobalKind::Float:
            base_off = kScriptGlobalFloatBaseOffset;
            count_off = kScriptGlobalFloatCountOffset;
            break;
        case GlobalKind::String:
            base_off = kScriptGlobalStringBaseOffset;
            count_off = kScriptGlobalStringCountOffset;
            stride = kScriptGlobalStringSlotBytes;  // 28
            // ★ 必须查**整个值本体**（0x18）：只提交前 4 字节就放行 ⇒ `readStringRecord` 会读未提交页
            //   （`readBytes` 非 safe mode 不查提交位）。元素 +0x18..+0x1B 那 4 字节不读，所以不查。
            committed_len = kScriptGlobalStringValueBytes;
            break;
    }

    std::uint32_t engine = 0;
    if (!readSlot32(mem, kEngineSingletonGlobal, &engine) || engine == 0u) {
        return GlobalError::IdOutOfRange;  // boot 早期 / 退出后：id 空间为空
    }
    // 加偏移可能把 uint32 加回绕 ⇒ 先拒（否则会读到低地址的无关内存）。
    if (engine > 0xFFFFFFFFu - kMaxEngineOffset) return GlobalError::IdOutOfRange;

    std::uint32_t base = 0;
    std::uint32_t count = 0;
    if (!readSlot32(mem, engine + base_off, &base) || !readSlot32(mem, engine + count_off, &count)) {
        return GlobalError::IdOutOfRange;
    }
    if (base == 0u) return GlobalError::IdOutOfRange;  // 池没分配 ⇒ id 空间为空

    // ★ 计数语义：从基址起可寻址 `0..count`（含 count；fill 循环按 count + 余量 + 1 分配）。
    if (id > count) return GlobalError::IdOutOfRange;

    const std::uint64_t offset = static_cast<std::uint64_t>(stride) * id;
    if (static_cast<std::uint64_t>(base) + offset > 0xFFFFFFFFull) return GlobalError::IdOutOfRange;
    const std::uint32_t addr = base + static_cast<std::uint32_t>(offset);
    if (!mem.committed(addr, committed_len)) return GlobalError::IdOutOfRange;

    out->addr = addr;
    out->engine = engine;
    return GlobalError::None;
}

// string 记录解包：元素 = `base + 28*id` 处的一个 MSVC `std::string`（24 B 值本体）。
// ★ 两条 `committed()` 都不能省：① 记录本体 0x18（size/cap 在其中）；② 堆文本 `size` 字节。
//   `GuestMemory::readBytes` 在非 safe mode 下**不查提交位** ⇒ 少了就是读未提交页（不是"读到 0"）。
// ★ 内联（cap < 16，无符号；EA `0x41C0D7` 的 `cmp [+0x14],10h / jb`）时文本在 **addr 自身 +0**：
//   ctor `0x40B3D0` 只写 `[+0]=0`（首字符 NUL），**没有**"指向自身的指针"。
//   ⇒ 文本源 = `addr + 0 .. addr + size`，⛔ **不是** `[addr]` 解引用、⛔ **不是** `addr + 0x10`
//   （`data/shape/types.json` 的 `T_stdstring24` 注释说"SSO 时 +0 指向自身 +0x10"，EA 不支持那句）。
// ★ 坏字节口径：`cp932ToWide` / `utf16ToUtf8` 的 `bad` 计数 > 0 ⇒ `BadRecord`（响亮）。
//   ⛔ 不静默替换成 `?` 让调用方拿一串永远匹配不上的文本。
GlobalError readStringRecord(const GuestMemory& mem, std::uint32_t addr, std::string* text) {
    if (!mem.committed(addr, kScriptGlobalStringValueBytes)) return GlobalError::IdOutOfRange;
    const std::uint32_t size = mem.rd32(addr + kScriptGlobalStringSizeOffset);
    const std::uint32_t cap = mem.rd32(addr + kScriptGlobalStringCapacityOffset);
    if (size > cap) return GlobalError::BadRecord;                              // MSVC _Mysize <= _Myres
    if (cap > kScriptGlobalStringMaxCapacity) return GlobalError::BadRecord;    // 垃圾容量
    std::uint32_t p = addr;                                                     // 内联：文本就在元素自身 +0
    if (cap >= kScriptGlobalStringInlineThreshold) {                            // 堆：+0 是指针
        p = mem.rd32(addr);
        if (p == 0u) return GlobalError::BadRecord;
    } else if (size > kScriptGlobalStringInlineThreshold - 1u) {
        return GlobalError::BadRecord;  // 内联最多 15 字节可读
    }
    if (size != 0u && !mem.committed(p, size)) return GlobalError::IdOutOfRange;
    std::string bytes(size, '\0');
    if (size != 0u) {
        // `readBytes` 不是 const（本函数拿的是 `const GuestMemory&`）；提交位已在上面查过 ⇒ 直接按
        // host 视图拷（`host()` 是 base_ + ea，不做第二次判据，与 `readBytes` 同一份语义）。
        std::memcpy(bytes.data(), mem.host(p), size);
    }
    // CP932 → UTF-16 → UTF-8（宿主自有码表）。★ 两段的 `bad` 不共用：`cp932ToWide` 是**累加**
    //   （`++*bad`，`core/cp932.cpp:92`）；`utf16ToUtf8` 是 **`*bad = bad_count`（覆盖写）**
    //   （`core/cp932.cpp:247`）⇒ 必须两个计数器再相加，否则"CP932 有坏字节"会被第二段覆盖成 0
    //   （⛔ 变成静默替换）。
    std::size_t bad_cp932 = 0;
    const std::u16string wide = cp932ToWide(bytes, &bad_cp932);
    std::size_t bad_utf8 = 0;
    std::string utf8 = utf16ToUtf8(wide, &bad_utf8);
    if (bad_cp932 != 0u || bad_utf8 != 0u) return GlobalError::BadRecord;
    *text = std::move(utf8);
    return GlobalError::None;
}

// int / uint 的编码 key：每个引擎实例一份、运行期生成；读不到 ⇒ 编 / 解不了码。
GlobalError readIntKey(const GuestMemory& mem, std::uint32_t engine, std::uint32_t* key) {
    if (!readSlot32(mem, engine + kScriptGlobalIntKeyOffset, key)) return GlobalError::EncodeFailed;
    return GlobalError::None;
}

}  // namespace

const char* globalKindName(GlobalKind kind) {
    switch (kind) {
        case GlobalKind::Int: return "int";
        case GlobalKind::Uint: return "uint";
        case GlobalKind::Float: return "float";
        case GlobalKind::String: return "string";
    }
    return "int";
}

const char* globalErrorName(GlobalError err) {
    switch (err) {
        case GlobalError::None: return "none";
        case GlobalError::IdOutOfRange: return "id_out_of_range";
        case GlobalError::TypeMismatch: return "type_mismatch";
        case GlobalError::EncodeFailed: return "encode_failed";
        case GlobalError::BadRecord: return "bad_record";
        case GlobalError::OutOfMemory: return "out_of_memory";
    }
    return "none";
}

const char* globalErrorDetail(GlobalError err) {
    switch (err) {
        case GlobalError::None:
            return "ok";
        case GlobalError::IdOutOfRange:
            return "index 超出该 kind 的运行期池容量（或引擎未发布 / 池基址为 0 / 槽未提交）";
        case GlobalError::TypeMismatch:
            return "kind 与该 id 的类型族不符（只在能判定时报；string 的标量写入口仍拒，记录级写走 writeGlobalString）";
        case GlobalError::EncodeFailed:
            return "值在该 kind 的表示范围内无法编码（或 int 编码 key 读不到）";
        case GlobalError::BadRecord:
            return "string 记录自相矛盾（size > cap / cap 超上限 / 堆指针为 0 / 内联超 15 字节 / 有坏字节）";
        case GlobalError::OutOfMemory:
            return "guest 堆分配失败（string 记录增长时）";
    }
    return "internal";
}

bool readGlobal(const GuestMemory& mem, std::uint32_t id, GlobalKind kind, GlobalValue* out,
                GlobalError* err) {
    auto set = [err](GlobalError e) {
        if (err != nullptr) *err = e;
        return e == GlobalError::None;
    };
    if (out == nullptr) return set(GlobalError::TypeMismatch);
    // ★ 入口先清空：调用方会复用同一个 `GlobalValue`，失败路径**不许**留下上一次读到的串。
    out->text.clear();

    SlotLocation slot;
    const GlobalError located = locateSlot(mem, kind, id, &slot);
    if (located != GlobalError::None) return set(located);

    out->kind = kind;
    out->index = id;
    out->u32 = 0;
    out->f64 = 0.0;
    out->raw = 0;

    if (kind == GlobalKind::String) {
        // 文本走记录解包（CP932 → UTF-8）；u32 / f64 / raw 保持 0（诊断另走）。
        return set(readStringRecord(mem, slot.addr, &out->text));
    }

    std::uint32_t raw = 0;
    if (!readSlot32(mem, slot.addr, &raw)) return set(GlobalError::IdOutOfRange);

    out->raw = raw;
    if (kind == GlobalKind::Float) {
        // float 不过编解码：槽里就是 IEEE-754 裸 32 位（`CORE-POOL-FLOAT-VALUE`）。
        float f = 0.0f;
        std::memcpy(&f, &raw, sizeof(f));
        out->u32 = raw;  // 位模式（诊断；与 raw 相同）
        out->f64 = static_cast<double>(f);
    } else {
        std::uint32_t key = 0;
        const GlobalError keyed = readIntKey(mem, slot.engine, &key);
        if (keyed != GlobalError::None) return set(keyed);
        out->u32 = decodeInt(raw, key);
    }
    return set(GlobalError::None);
}

bool writeGlobal(GuestMemory& mem, std::uint32_t id, GlobalKind kind, const GlobalValue& value,
                 GlobalError* err) {
    auto set = [err](GlobalError e) {
        if (err != nullptr) *err = e;
        return e == GlobalError::None;
    };
    if (value.kind != kind) return set(GlobalError::TypeMismatch);
    // ★ String **必须在 locateSlot 之前**拒：一旦定位成功，下面的 int 分支会
    //   `readIntKey` + `encodeInt(value.u32, key)` + `wr32(slot.addr, …)`，把记录头 4 字节
    //   （内联串 = 前 4 个字符；堆串 = 堆指针）直接改掉 ⇒ **静默内存损坏**。
    //   记录级写要容量管理（assign / 扩容 / SSO 两态），是另一风险等级；本层不开。
    if (kind == GlobalKind::String) return set(GlobalError::TypeMismatch);

    SlotLocation slot;
    const GlobalError located = locateSlot(mem, kind, id, &slot);
    if (located != GlobalError::None) return set(located);

    if (kind == GlobalKind::Float) {
        // 语义值写：非有限 / 超出 float32 一律拒（位级写入走 `writeGlobalFloatBits`）。
        if (!std::isfinite(value.f64) || std::fabs(value.f64) > static_cast<double>(FLT_MAX)) {
            return set(GlobalError::EncodeFailed);
        }
        const float f = static_cast<float>(value.f64);
        std::uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        mem.wr32(slot.addr, bits);
        instrHookCancelPendingAt(slot.addr);  // ★ S0：持久写赢（同一地址的补丁不再写回）
        return set(GlobalError::None);
    }

    std::uint32_t key = 0;
    const GlobalError keyed = readIntKey(mem, slot.engine, &key);
    if (keyed != GlobalError::None) return set(keyed);
    mem.wr32(slot.addr, encodeInt(value.u32, key));  // ★ ENC，⛔ 不是明文
    // ★ S0（缺陷 2 的另一半）：这次是**持久写** ⇒ 若同一地址正挂着一条 hook 的临时覆盖，
    //   撤销那次待恢复（"持久写赢过瞬时覆盖"；⛔ 不要等下一拍 CAS 才保住这次写）。
    instrHookCancelPendingAt(slot.addr);
    return set(GlobalError::None);
}

// =====================================================================================
// global 槽的 **SJIS/CP932** 写（两层中的上层；下层 = `ui/guest_string.cpp` 的
// `writeGuestStringRecord`，编码无关）
// =====================================================================================
// ① 定位：`locateSlot`（每次现读 Engine / 池基址 / 计数 / 提交位，⛔ 不缓存）；
// ② 编码：UTF-8 → CP932（与读侧 `cp932ToWide` 对称）。坏字符 ⇒ `EncodeFailed`，⛔ 不落 `'?'`；
//    超记录上限（> 1 MiB）也走 `EncodeFailed`（写进去读侧也拒）；
// ③ 记录级写：`writeGuestStringRecord` 做三分支 / 分配 / 释放 / `cap` 归一 / 持久写撤销补丁。
bool writeGlobalString(GuestMemory& mem, GuestHeap& heap, std::uint32_t id, const GlobalValue& value,
                       GlobalError* err) {
    auto set = [err](GlobalError e) {
        if (err != nullptr) *err = e;
        return e == GlobalError::None;
    };
    if (value.kind != GlobalKind::String) return set(GlobalError::TypeMismatch);
    SlotLocation slot;
    const GlobalError located = locateSlot(mem, GlobalKind::String, id, &slot);
    if (located != GlobalError::None) return set(located);
    std::size_t bad = 0;
    const std::string bytes = utf8ToCp932(value.text, &bad);
    if (bad != 0u) return set(GlobalError::EncodeFailed);
    GuestStringError serr = GuestStringError::None;
    if (!writeGuestStringRecord(mem, heap, slot.addr, bytes, &serr)) {
        switch (serr) {
            case GuestStringError::BadRecord: return set(GlobalError::BadRecord);
            case GuestStringError::OutOfMemory: return set(GlobalError::OutOfMemory);
            case GuestStringError::TooLong: return set(GlobalError::EncodeFailed);
            case GuestStringError::None: break;
        }
        return set(GlobalError::BadRecord);
    }
    return set(GlobalError::None);
}

bool writeGlobalFloatBits(GuestMemory& mem, std::uint32_t id, std::uint32_t bits, GlobalError* err) {
    auto set = [err](GlobalError e) {
        if (err != nullptr) *err = e;
        return e == GlobalError::None;
    };
    SlotLocation slot;
    const GlobalError located = locateSlot(mem, GlobalKind::Float, id, &slot);
    if (located != GlobalError::None) return set(located);
    mem.wr32(slot.addr, bits);  // float 是裸 32 位：逐位写，不过 codec
    instrHookCancelPendingAt(slot.addr);  // ★ S0：与 `writeGlobal` 同一条口径
    return set(GlobalError::None);
}

}  // namespace lift
