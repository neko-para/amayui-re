// emulator-lift · **script global typed 读写**的 pure 守卫（顶层无条件注册 ⇒ pure 档）
//
// 分两层，夹具都**不碰** Control / socket / JSON 之外的传输（引擎层连 JSON 都不碰）：
//   ① AGE 引擎层（`runtime/script_globals.h`）：假 Engine + 假池基址 + 假 key 直接驱动
//      `readGlobal` / `writeGlobal`。这一层是**控制层用例**与**将来 QJS 用例**的共用底座
//      （⚠ 共用的是**同一份引擎层实现**，不是"跨引擎通用的原语"）。
//   ② 控制层形状（`runtime/control_global.h`）：JSON 请求 → 参数校验（含十六进制口径）→ 模块 →
//      `data.global` 文本。只断言形状 / 往返，⛔ 不断言"某个 global 当前的值"（AGENTS §9）。
//
// 判据（红了意味着什么）：
//   ① int 的 ENC→DEC 逐位回原值（含 0xFFFFFFFF / 0x7FFFFFFF / 0x80000000）——**槽里不是明文**；
//   ② float 往返：-0.0 / NaN 只断言**位模式**（⛔ 不断言 NaN == NaN）；
//   ③ 越界 id（容量边界 ±1 / engine 未发布 / 池基址 0 / 地址回绕）一律 `id_out_of_range`；
//   ④ kind 与"能判定的东西"不符时的行为：kind=String 的**读**已实现（合成记录：SSO / 堆 / 空串 /
//      坏记录）；**标量写**入口 `writeGlobal(String)` 仍 `type_mismatch` 且必须**在寻址前**就拒
//      （否则会把记录头 4 字节当 dword 改掉 = 静默内存损坏）；**记录级写**入口
//      `writeGlobalString` 是 POC（caseStringWrite）：SSO 原地 / SSO→grow / 堆原地 / 堆→grow /
//      坏记录 / CP932 编不出 / id 越界；
//      index / int-uint value 的**纯十进制**一律拒（只认 0x 十六进制，父级 2026-11-19 裁决）；
//   ⑤ JSON 请求 / 答复往返：`{kind,index,value,raw}` 的 value/raw 是 0x 位模式，不是十进制数。
//
// ★ 为什么这些能红：把 `script_globals.cpp` 的 ENC 换成明文写 ⇒ ① 的往返立刻红（见 mutate-check
//   的 `script-globals-int-enc-plaintext`）；把十六进制解析改回"自动识别十进制" ⇒ ④ 的十进制拒绝红
//   （`control-global-hex-only`）。
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "win32-obj/control_global.h"
#include "core/engine_marker.h"
#include "core/heap.h"       // string 记录级写：真 GuestHeap（分配/释放平衡）
#include "core/memory.h"
#include "ui/script_globals.h"
#include "host/value_codec.h"

namespace {

// =====================================================================================
// 夹具：假 Engine + 假池基址 + 假 key（全部合成；⛔ 不读游戏 / LFS）
//   ★ 布局照 `tests/control_snapshot.cpp:32-73`：`kEngineSingletonGlobal`（0x55E1BC）本身
//     落在提交区里 ⇒ 写"Engine 指针"与"Engine 结构"可以用同一块假内存。
// =====================================================================================
constexpr std::uint32_t kBase = 0x00480000u;
constexpr std::uint32_t kBaseSize = 0x00100000u;  // [0x480000, 0x580000)
constexpr std::uint32_t kEngine = kBase;
constexpr std::uint32_t kIntPool = 0x004A0000u;    // 假 int 池（4 B / 元素）
constexpr std::uint32_t kFloatPool = 0x004B0000u;  // 假 float 池（4 B / 元素）
// 假 string 池（28 B / 元素）。★ 用**小池下标**：真实 raw `0x18e41` × 28 ≈ 2.8 MB，
// 塞不进 1 MiB 的夹具（design-review 的夹具约束）。
constexpr std::uint32_t kStringPool = 0x004E0000u;
constexpr std::uint32_t kStringCount = 0x40u;      // [0x4E0000, 0x4E0000 + 28*0x40 = 0x4E0700)
constexpr std::uint32_t kStringHeap = 0x004F0000u; // 假 guest 堆（堆串文本落这里）
constexpr std::uint32_t kKey = 0x1234ABCDu;
constexpr std::uint32_t kKey2 = 0x0BADF00Du;

// ★ 计数语义：fill 循环按 `count + 余量 + 1` 分配 ⇒ 从基址起可寻址 `0..count`（含 count）。
//   ⇒ 边界用例用 `index == count`（合法）/ `index == count + 1`（越界）。
//   count 取 `0xB1B6`（= 45494）是为了同一份夹具能端到端跑脚本里的真实 id：
//   池区 [0x4A0000, 0x4A0000 + 4*0xB1B6) = [0x4A0000, 0x4CC6D8) 仍在提交区 [0x480000, 0x580000) 内。
constexpr std::uint32_t kIntCount = 0xB1B6u;
constexpr std::uint32_t kFloatCount = 0xB1B6u;

bool put32(lift::GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    if (!mem.committed(ea, 4u)) return false;
    mem.wr32(ea, v);
    return true;
}

bool makeFakeEngine(lift::GuestMemory& mem) {
    if (!mem.reserve()) return false;
    if (!mem.commitZeroed(kBase, kBaseSize, lift::RegionKind::Heap, "fake-script-globals")) return false;
    if (!put32(mem, lift::kEngineSingletonGlobal, kEngine)) return false;
    if (!put32(mem, kEngine + lift::kScriptGlobalIntBaseOffset, kIntPool)) return false;
    if (!put32(mem, kEngine + lift::kScriptGlobalIntCountOffset, kIntCount)) return false;
    if (!put32(mem, kEngine + lift::kScriptGlobalFloatBaseOffset, kFloatPool)) return false;
    if (!put32(mem, kEngine + lift::kScriptGlobalFloatCountOffset, kFloatCount)) return false;
    // string 池的两个偏移也要落进**已提交区**（[0x480000, 0x580000) 覆盖它们）。
    if (!put32(mem, kEngine + lift::kScriptGlobalStringBaseOffset, kStringPool)) return false;
    if (!put32(mem, kEngine + lift::kScriptGlobalStringCountOffset, kStringCount)) return false;
    return put32(mem, kEngine + lift::kScriptGlobalIntKeyOffset, kKey);
}

std::uint32_t intAddr(std::uint32_t index) { return kIntPool + lift::kScriptGlobalSlotBytes * index; }
std::uint32_t floatAddr(std::uint32_t index) { return kFloatPool + lift::kScriptGlobalSlotBytes * index; }
std::uint32_t stringAddr(std::uint32_t index) {
    return kStringPool + lift::kScriptGlobalStringSlotBytes * index;  // ★ 28 B / 元素，⛔ 不是 4
}

// 摆一个**内联（SSO）**记录：cap = 15、size = 字节数、文本在元素自身 +0（⛔ 不是 `[addr]` 解引用）。
bool putInlineString(lift::GuestMemory& mem, std::uint32_t addr, const std::string& cp932) {
    if (cp932.size() >= lift::kScriptGlobalStringInlineThreshold) return false;
    mem.fillBytes(addr, 0, lift::kScriptGlobalStringValueBytes);  // 整个值本体清零（首字符 = NUL）
    if (!cp932.empty()) mem.writeBytes(addr, cp932.data(), cp932.size());
    if (!put32(mem, addr + lift::kScriptGlobalStringSizeOffset,
               static_cast<std::uint32_t>(cp932.size()))) {
        return false;
    }
    return put32(mem, addr + lift::kScriptGlobalStringCapacityOffset, 15u);
}

// 摆一个**堆**记录：cap ≥ 16（缺省 32；cap == 16 也走堆，EA 的 `cmp [+0x14],10h / jb` 是 <16 才内联）、
// 文本在 `heap`。
bool putHeapString(lift::GuestMemory& mem, std::uint32_t addr, std::uint32_t heap,
                   const std::string& cp932, std::uint32_t cap = 32u) {
    if (cap < lift::kScriptGlobalStringInlineThreshold) return false;  // 堆口径：cap >= 16
    if (!mem.committed(heap, cp932.size() == 0 ? 1u : cp932.size())) return false;
    if (!cp932.empty()) mem.writeBytes(heap, cp932.data(), cp932.size());
    if (!put32(mem, addr, heap)) return false;
    if (!put32(mem, addr + lift::kScriptGlobalStringSizeOffset,
               static_cast<std::uint32_t>(cp932.size()))) {
        return false;
    }
    return put32(mem, addr + lift::kScriptGlobalStringCapacityOffset, cap);
}

void expectError(bool ok, lift::GlobalError err, lift::GlobalError want, const char* what) {
    if (ok || err != want) {
        std::printf("[err] %s: ok=%d err=%s (want %s)\n", what, ok ? 1 : 0, lift::globalErrorName(err),
                    lift::globalErrorName(want));
    }
    LIFT_CHECK(!ok);
    LIFT_CHECK(err == want);
}

// =====================================================================================
// ① int 的 ENC → DEC 逐位回原值；② key 是运行期的、不是默认 0
// =====================================================================================
void caseIntCodec() {
    ::lift_test::g_current_case = "int-enc-dec-roundtrip";
    const std::vector<std::uint32_t> values = {
        0u, 1u, 2u, 0x10u, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0xDEADBEEFu, 0x0000B1B6u,
    };
    for (std::uint32_t v : values) {
        const std::uint32_t enc = lift::encodeInt(v, kKey);
        LIFT_CHECK_EQ_U32(lift::decodeInt(enc, kKey), v);
        // ★ `decodeInt` 是唯一公式（原 `native_overrides.cpp::sortKeyOf` 只是它的转发；
        //   native override 已整体删除）。
    }
    // ★ "不是明文写"的机制面：key 非 0 时码字必须与明文不同；换 key ⇒ 码字 / 解码都变。
    LIFT_CHECK_NE_U32(lift::encodeInt(0x10u, kKey), 0x10u);
    LIFT_CHECK_NE_U32(lift::encodeInt(0u, kKey), 0u);
    LIFT_CHECK_NE_U32(lift::encodeInt(0x10u, kKey), lift::encodeInt(0x10u, kKey2));
    LIFT_CHECK_NE_U32(lift::decodeInt(0x10u, kKey), lift::decodeInt(0x10u, kKey2));
    std::printf("[codec] enc/dec round-trip over %zu values; key-sensitive=1\n", values.size());
}

// =====================================================================================
// ③ 通过假 guest 内存写 int：槽里必须是 ENC，不是明文；读回原值
// =====================================================================================
void caseIntViaGuest() {
    ::lift_test::g_current_case = "int-via-guest";
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));

    // ---- 0xFFFFFFFF（int 语义 = -1 的二补码位模式）----
    lift::GlobalValue w;
    w.kind = lift::GlobalKind::Int;
    w.u32 = 0xFFFFFFFFu;
    lift::GlobalError err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobal(mem, 3u, lift::GlobalKind::Int, w, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    const std::uint32_t want_enc = lift::encodeInt(0xFFFFFFFFu, kKey);
    LIFT_CHECK_MEM_U32(mem, intAddr(3u), want_enc);  // ★ 槽里是 ENC(value, key)，⛔ 不是 0xFFFFFFFF
    LIFT_CHECK_NE_U32(want_enc, 0xFFFFFFFFu);

    lift::GlobalValue r;
    LIFT_CHECK(lift::readGlobal(mem, 3u, lift::GlobalKind::Int, &r, &err));
    LIFT_CHECK_EQ_U32(r.raw, want_enc);
    LIFT_CHECK_EQ_U32(r.u32, 0xFFFFFFFFu);
    std::printf("[int] index=3 raw=0x%08X value=0x%08X (plaintext would be 0xFFFFFFFF)\n", r.raw, r.u32);

    // ---- 边界 0x7FFFFFFF / 0x80000000（符号不参与编码）----
    for (std::uint32_t v : {0x7FFFFFFFu, 0x80000000u}) {
        w.u32 = v;
        LIFT_CHECK(lift::writeGlobal(mem, 4u, lift::GlobalKind::Int, w, &err));
        lift::GlobalValue rr;
        LIFT_CHECK(lift::readGlobal(mem, 4u, lift::GlobalKind::Int, &rr, &err));
        LIFT_CHECK_EQ_U32(rr.u32, v);
        LIFT_CHECK_EQ_U32(rr.raw, lift::encodeInt(v, kKey));
    }

    // ---- uint 与 int 是**同一个槽 / 同一份编码**（不是新类型）----
    w.kind = lift::GlobalKind::Uint;
    w.u32 = 0x80000000u;
    LIFT_CHECK(lift::writeGlobal(mem, 5u, lift::GlobalKind::Uint, w, &err));
    lift::GlobalValue ri;
    LIFT_CHECK(lift::readGlobal(mem, 5u, lift::GlobalKind::Int, &ri, &err));
    LIFT_CHECK_EQ_U32(ri.u32, 0x80000000u);
    LIFT_CHECK_EQ_U32(ri.raw, lift::encodeInt(0x80000000u, kKey));

    // ---- 容量边界：count 本身合法、count + 1 越界 ----
    w.kind = lift::GlobalKind::Int;
    w.u32 = 0x1234u;
    LIFT_CHECK(lift::writeGlobal(mem, kIntCount, lift::GlobalKind::Int, w, &err));
    err = lift::GlobalError::None;
    const bool over_write = lift::writeGlobal(mem, kIntCount + 1u, lift::GlobalKind::Int, w, &err);
    expectError(over_write, err, lift::GlobalError::IdOutOfRange, "int index > count (write)");
    lift::GlobalValue rr;
    err = lift::GlobalError::None;
    const bool over_read = lift::readGlobal(mem, kIntCount + 1u, lift::GlobalKind::Int, &rr, &err);
    expectError(over_read, err, lift::GlobalError::IdOutOfRange, "int index > count (read)");

    // ---- engine 未发布（空 GuestMemory）⇒ id 空间为空 ----
    lift::GuestMemory empty;
    lift::GlobalValue none;
    err = lift::GlobalError::None;
    const bool no_engine = lift::readGlobal(empty, 0u, lift::GlobalKind::Int, &none, &err);
    expectError(no_engine, err, lift::GlobalError::IdOutOfRange, "engine unpublished");

    // ---- 池基址为 0 ⇒ id 空间为空（⛔ 不要读 base+4*i 去撞未提交页）----
    lift::GuestMemory mem2;
    LIFT_CHECK(makeFakeEngine(mem2));
    LIFT_CHECK(put32(mem2, kEngine + lift::kScriptGlobalIntBaseOffset, 0u));
    err = lift::GlobalError::None;
    const bool no_base = lift::readGlobal(mem2, 0u, lift::GlobalKind::Int, &none, &err);
    expectError(no_base, err, lift::GlobalError::IdOutOfRange, "pool base == 0");

    // ---- 计数被写成 0xFFFFFFFF 且 id 也极大 ⇒ 地址回绕必须拒（⛔ 不允许静默回绕到低地址）----
    lift::GuestMemory mem3;
    LIFT_CHECK(makeFakeEngine(mem3));
    LIFT_CHECK(put32(mem3, kEngine + lift::kScriptGlobalIntCountOffset, 0xFFFFFFFFu));
    err = lift::GlobalError::None;
    const bool overflow = lift::readGlobal(mem3, 0xFFFFFFFFu, lift::GlobalKind::Int, &none, &err);
    expectError(overflow, err, lift::GlobalError::IdOutOfRange, "address overflow");
}

// =====================================================================================
// ② float 往返：-0.0 / NaN 只断言位模式（⛔ 不断言 NaN 相等）
// =====================================================================================
void caseFloatBits() {
    ::lift_test::g_current_case = "float-bits-roundtrip";
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    lift::GlobalError err = lift::GlobalError::None;

    struct Case {
        std::uint32_t bits;
        bool finite;
        double value;  // finite 时的期望语义值
    };
    const std::vector<Case> cases = {
        {0x00000000u, true, 0.0},                      // +0.0
        {0x80000000u, true, -0.0},                     // -0.0（符号位必须留住）
        {0x3F800000u, true, 1.0},                      // 1.0
        {0xBF800000u, true, -1.0},                     // -1.0
        {0x3FC00000u, true, 1.5},                      // 1.5
        {0x7F7FFFFFu, true, 3.4028234663852886e38},    // FLT_MAX
        {0x7FC00001u, false, 0.0},                     // NaN（只断言位模式）
    };
    for (const Case& c : cases) {
        // 写：走**裸位模式**入口（JSON 层另有 finite 校验；模块这一层不许丢位）。
        LIFT_CHECK(lift::writeGlobalFloatBits(mem, 0u, c.bits, &err));
        LIFT_CHECK(err == lift::GlobalError::None);
        LIFT_CHECK_MEM_U32(mem, floatAddr(0u), c.bits);  // float 不过编解码：槽里就是 IEEE 位模式
        lift::GlobalValue r;
        LIFT_CHECK(lift::readGlobal(mem, 0u, lift::GlobalKind::Float, &r, &err));
        LIFT_CHECK_EQ_U32(r.raw, c.bits);
        if (c.finite) {
            LIFT_CHECK(r.f64 == c.value);
            if (c.bits == 0x80000000u) LIFT_CHECK(std::signbit(r.f64));  // -0.0 的符号位
            if (c.bits == 0x00000000u) LIFT_CHECK(!std::signbit(r.f64));
        } else {
            LIFT_CHECK(std::isnan(r.f64));  // ★ 只到这里：⛔ 不断言 NaN == NaN
        }
    }
    // 写有限值走语义入口（JSON 层将来用这条）：1.5 → 0x3FC00000。
    lift::GlobalValue v;
    v.kind = lift::GlobalKind::Float;
    v.f64 = 1.5;
    LIFT_CHECK(lift::writeGlobal(mem, 1u, lift::GlobalKind::Float, v, &err));
    LIFT_CHECK_MEM_U32(mem, floatAddr(1u), 0x3FC00000u);

    // 容量边界同 int：count 合法、count + 1 越界。
    LIFT_CHECK(lift::writeGlobalFloatBits(mem, kFloatCount, 0u, &err));
    err = lift::GlobalError::None;
    const bool over = lift::writeGlobalFloatBits(mem, kFloatCount + 1u, 0u, &err);
    expectError(over, err, lift::GlobalError::IdOutOfRange, "float index > count");
    std::printf("[float] %zu bit patterns round-trip; NaN asserted by bits only\n", cases.size());
}

// =====================================================================================
// ④' string 记录解包（合成 guest 内存 + **小池下标**；⛔ 不用真实 raw 0x18e41，那要 2.8 MB）
//   判据：SSO 非空 / 堆非空 / 空串 / 坏记录 / CP932→UTF-8；写仍拒且**记录没被改**。
// =====================================================================================
void caseStringRecords() {
    ::lift_test::g_current_case = "string-records";
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    lift::GlobalError err = lift::GlobalError::None;
    lift::GlobalValue r;

    // ---- 内联（SSO）非空：cap=15，文本在**元素自身 +0** ----
    LIFT_CHECK(putInlineString(mem, stringAddr(1u), "Potion"));
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 1u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text == "Potion");
    LIFT_CHECK(r.kind == lift::GlobalKind::String);
    LIFT_CHECK_EQ_U32(r.index, 1u);
    LIFT_CHECK_EQ_U32(r.u32, 0u);  // ★ 数值字段恒 0（⛔ 不拿记录首 4 字节冒充值）
    LIFT_CHECK_EQ_U32(r.raw, 0u);
    LIFT_CHECK(r.f64 == 0.0);

    // ---- 内联 8 B 的 CP932 多字节串：青銅導鍵 = 90 C2 · 93 BA · 93 B1 · 8C AE ----
    const std::string aoikane_cp932 = "\x90\xC2\x93\xBA\x93\xB1\x8C\xAE";
    // 期望 UTF-8 = 青銅導鍵（E9 9D 92 · E9 8A 85 · E5 B0 8E · E9 8D B5）
    const std::string aoikane_utf8 = "\xE9\x9D\x92\xE9\x8A\x85\xE5\xB0\x8E\xE9\x8D\xB5";
    LIFT_CHECK(putInlineString(mem, stringAddr(2u), aoikane_cp932));
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 2u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text == aoikane_utf8);
    std::printf("[string] sso cp932 -> utf8: %s\n", r.text.c_str());

    // ---- 空串（构造器初值 cap=15 / size=0 / [+0]=0）：合法，读回 "" ----
    LIFT_CHECK(putInlineString(mem, stringAddr(3u), ""));
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 3u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text.empty());

    // ---- 堆（cap>=16）：[+0] 是**指针**，文本在指针处（不是元素自身）----
    LIFT_CHECK(putHeapString(mem, stringAddr(4u), kStringHeap, "Potion of Healing"));  // 17 B > 15
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 4u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text == "Potion of Healing");
    LIFT_CHECK_NE_U32(mem.rd32(stringAddr(4u)), 0u);  // 记录首 4 字节是堆指针，不是文本
    std::printf("[string] heap len=%zu\n", r.text.size());

    // ---- 正例·cap == 16 的**堆**边界：EA `0x41C0D7` 是 `cmp [+0x14],10h / jb` ⇒ <16 才内联，
    //      cap == 16 必须走堆指针（读成功，且首 4 字节是指针而不是文本）----
    LIFT_CHECK(putHeapString(mem, stringAddr(8u), kStringHeap + 0x100u, "0123456789abcdef", 16u));
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 8u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text == "0123456789abcdef");
    LIFT_CHECK_EQ_U32(mem.rd32(stringAddr(8u)), kStringHeap + 0x100u);  // cap=16 ⇒ 堆，不是内联

    // ---- 正例·内联**上限 15 字节**（size=15 / cap=15）：最长的内联串必须读成功 ----
    LIFT_CHECK(putInlineString(mem, stringAddr(9u), "0123456789abcde"));  // 15 B
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 9u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.text == "0123456789abcde");

    // ---- 坏记录：size > cap ----
    const std::uint32_t bad = stringAddr(5u);
    LIFT_CHECK(put32(mem, bad, 0u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringSizeOffset, 5u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringCapacityOffset, 2u));
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, 5u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);
    LIFT_CHECK(r.text.empty());  // ★ 失败路径不留上一次的串（调用方复用同一个 GlobalValue）

    // ---- 坏记录：cap > 1 MiB ----
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringSizeOffset, 4u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringCapacityOffset,
                     lift::kScriptGlobalStringMaxCapacity + 1u));
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, 5u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);

    // ---- 坏记录：cap >= 16 但堆指针为 0 ----
    LIFT_CHECK(put32(mem, bad, 0u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringSizeOffset, 1u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringCapacityOffset, 16u));
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, 5u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);

    // ---- 坏记录：cap < 16 但 size 超出内联容量（size > cap 先命中；两条校验同一判决）----
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringSizeOffset, 16u));
    LIFT_CHECK(put32(mem, bad + lift::kScriptGlobalStringCapacityOffset, 15u));
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, 5u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);

    // ---- 坏字节（CP932 解不出）：单个前导字节 0x81 ⇒ bad > 0 ⇒ BadRecord（⛔ 不静默 ?）----
    LIFT_CHECK(putInlineString(mem, stringAddr(7u), std::string("\x81", 1)));
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, 7u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);
    LIFT_CHECK(r.text.empty());

    // ---- 容量边界：count 合法、count + 1 ⇒ id_out_of_range ----
    LIFT_CHECK(putInlineString(mem, stringAddr(kStringCount), "edge"));
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, kStringCount, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(r.text == "edge");
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::readGlobal(mem, kStringCount + 1u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(err == lift::GlobalError::IdOutOfRange);

    // ---- 写 String 仍拒，且**记录一个字节都没动**（拒绝发生在 locateSlot 之前）----
    const std::uint32_t keep = stringAddr(6u);
    LIFT_CHECK(putInlineString(mem, keep, "Keep"));
    const std::uint32_t head_before = mem.rd32(keep);
    const std::uint32_t size_before = mem.rd32(keep + lift::kScriptGlobalStringSizeOffset);
    lift::GlobalValue w;
    w.kind = lift::GlobalKind::String;
    w.u32 = 0xDEADBEEFu;
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::writeGlobal(mem, 6u, lift::GlobalKind::String, w, &err));
    LIFT_CHECK(err == lift::GlobalError::TypeMismatch);
    LIFT_CHECK_MEM_U32(mem, keep, head_before);  // ★ 首 4 字节 = "Keep"，⛔ 没有被 encodeInt 改掉
    LIFT_CHECK_MEM_U32(mem, keep + lift::kScriptGlobalStringSizeOffset, size_before);
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 6u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(r.text == "Keep");
}

// =====================================================================================
// ③″ **记录级**原语（`writeGuestStringRecord`，`ui/guest_string.h`）：编码无关、只认
//   「记录地址 + 字节」。与 ③′ 的高层（global 槽 + UTF-8→CP932）是**两层**：
//   · 这里用**任意原始字节**（含非法 CP932 序列）证明这一层不编码；
//   · 三分支 / 坏记录 / 超上限 / 堆耗尽（OOM）都在这一层判。
// =====================================================================================
void caseGuestStringRecordWrite() {
    ::lift_test::g_current_case = "guest-string-record-write";
    // 独立夹具：不经过 Engine / global 池（记录级原语不认识它们）。
    lift::GuestMemory mem;
    LIFT_CHECK(mem.reserve());
    constexpr std::uint32_t kMemBase = 0x00480000u;
    constexpr std::uint32_t kMemSize = 0x00020000u;  // 128 KiB
    LIFT_CHECK(mem.commitZeroed(kMemBase, kMemSize, lift::RegionKind::Heap, "fake-guest-string"));
    constexpr std::uint32_t kHeapBegin = 0x00490000u;  // 与记录区不重叠
    constexpr std::uint32_t kHeapSize = 0x00010000u;   // 64 KiB（GuestHeap 的最小值）
    lift::GuestHeap heap;
    LIFT_CHECK(heap.init(&mem, kHeapBegin, kHeapSize));
    lift::GuestStringError err = lift::GuestStringError::None;

    // ① ctor 形态（cap=15/size=0）写 3 字节 ASCII：原地、不分配、cap 不变
    const std::uint32_t r0 = kMemBase;
    LIFT_CHECK(put32(mem, r0 + lift::kGuestStringSizeOffset, 0u));
    LIFT_CHECK(put32(mem, r0 + lift::kGuestStringCapacityOffset, 15u));
    LIFT_CHECK(lift::writeGuestStringRecord(mem, heap, r0, "abc", &err));
    LIFT_CHECK(err == lift::GuestStringError::None);
    LIFT_CHECK(mem.rd32(r0 + lift::kGuestStringSizeOffset) == 3u);
    LIFT_CHECK(mem.rd32(r0 + lift::kGuestStringCapacityOffset) == 15u);
    LIFT_CHECK(std::memcmp(mem.host(r0), "abc", 3u) == 0);
    LIFT_CHECK(mem.host(r0)[3] == 0);
    LIFT_CHECK(heap.allocCount() == 0u);

    // ② 零记录（未构造，cap=0）+ **非法 CP932 原始字节** ⇒ 逐字节落盘（★ 这一层不编码）
    const std::uint32_t r1 = kMemBase + 28u;
    const char raw[4] = {'\x81', '\x20', '\xFF', 'A'};
    LIFT_CHECK(lift::writeGuestStringRecord(mem, heap, r1, std::string_view(raw, 4u), &err));
    LIFT_CHECK(err == lift::GuestStringError::None);
    LIFT_CHECK(mem.rd32(r1 + lift::kGuestStringSizeOffset) == 4u);
    LIFT_CHECK(mem.rd32(r1 + lift::kGuestStringCapacityOffset) == 15u);  // ★ 内联归一
    LIFT_CHECK(std::memcmp(mem.host(r1), raw, 4u) == 0);
    LIFT_CHECK(heap.allocCount() == 0u);

    // ③ 零记录 + 21 字节 ⇒ grow（cap=0 < 21、len>=16）：alloc(22)、cap=21
    const std::uint32_t r2 = kMemBase + 28u * 2u;
    const std::string big(21, 'q');
    LIFT_CHECK(lift::writeGuestStringRecord(mem, heap, r2, big, &err));
    LIFT_CHECK(err == lift::GuestStringError::None);
    const std::uint32_t p2 = mem.rd32(r2);
    LIFT_CHECK(p2 != 0u);
    LIFT_CHECK(heap.owns(p2));
    LIFT_CHECK(heap.sizeOf(p2) == 22u);
    LIFT_CHECK(mem.rd32(r2 + lift::kGuestStringSizeOffset) == 21u);
    LIFT_CHECK(mem.rd32(r2 + lift::kGuestStringCapacityOffset) == 21u);
    LIFT_CHECK(heap.free(p2));

    // ④ 坏记录（cap=16 但指针 0）⇒ bad_record，记录不动
    const std::uint32_t r3 = kMemBase + 28u * 3u;
    LIFT_CHECK(put32(mem, r3, 0u));
    LIFT_CHECK(put32(mem, r3 + lift::kGuestStringSizeOffset, 1u));
    LIFT_CHECK(put32(mem, r3 + lift::kGuestStringCapacityOffset, 16u));
    LIFT_CHECK(!lift::writeGuestStringRecord(mem, heap, r3, "z", &err));
    LIFT_CHECK(err == lift::GuestStringError::BadRecord);
    LIFT_CHECK(mem.rd32(r3) == 0u);
    LIFT_CHECK(mem.rd32(r3 + lift::kGuestStringSizeOffset) == 1u);
    LIFT_CHECK(mem.rd32(r3 + lift::kGuestStringCapacityOffset) == 16u);

    // ⑤ 超过记录上限 ⇒ too_long（不分配、记录不动）
    const std::uint32_t r4 = kMemBase + 28u * 4u;
    LIFT_CHECK(put32(mem, r4 + lift::kGuestStringCapacityOffset, 15u));
    const std::string huge(lift::kGuestStringMaxCapacity + 1u, 'x');
    LIFT_CHECK(!lift::writeGuestStringRecord(mem, heap, r4, huge, &err));
    LIFT_CHECK(err == lift::GuestStringError::TooLong);
    LIFT_CHECK(mem.rd32(r4 + lift::kGuestStringSizeOffset) == 0u);

    // ⑥ 堆耗尽 ⇒ out_of_memory（记录不动）
    const std::uint32_t r5 = kMemBase + 28u * 5u;
    LIFT_CHECK(heap.alloc(kHeapSize - 8u) != 0u);  // 吃光（65528 + 8 字节块头 = 64 KiB）
    LIFT_CHECK(!lift::writeGuestStringRecord(mem, heap, r5, big, &err));
    LIFT_CHECK(err == lift::GuestStringError::OutOfMemory);
    LIFT_CHECK(mem.rd32(r5 + lift::kGuestStringSizeOffset) == 0u);
    LIFT_CHECK(mem.rd32(r5 + lift::kGuestStringCapacityOffset) == 0u);
    std::printf("[guest-string] raw bytes / in-place / inline / grow / bad_record / too_long / oom\n");
}

// =====================================================================================
// ③′ string 的**记录级写**（POC：`tick.edit.global.set("string", …)` 的落点）
//   ★ 判据不是"写进去了一串字节"，而是四条**与引擎 assign 同形**的性质：
//     ① `len <= cap` ⇒ 原地覆盖：不分配、不换块、`cap` 不变；
//     ② `len > cap` ⇒ 用**同一个** guest 堆分配 `len + 1`、释放旧块、`cap = len`（MSVC `_Myres` 不含 NUL）；
//     ③ 失败面（坏记录 / 编不出 / 越界）⇒ 记录**一个字节都不动**；
//     ④ 全程分配/释放平衡（`bytesInUse()==0`）—— 漏一个 free 或 free 错块会在这里红。
// =====================================================================================
void caseStringWrite() {
    ::lift_test::g_current_case = "string-record-write";
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    // 真 guest 堆：fixture 已把 [0x480000, 0x580000) 提交；在这块里划 192 KiB。
    constexpr std::uint32_t kHeapBegin = 0x00540000u;
    constexpr std::uint32_t kHeapSize = 0x00030000u;
    lift::GuestHeap heap;
    LIFT_CHECK(heap.init(&mem, kHeapBegin, kHeapSize));

    lift::GlobalError err = lift::GlobalError::None;
    lift::GlobalValue v;
    v.kind = lift::GlobalKind::String;
    lift::GlobalValue r;

    // ---- ① SSO 原地写（len <= cap=15）：不分配、cap 不变、size / NUL 正确 ----
    const std::uint32_t rec0 = stringAddr(0u);
    LIFT_CHECK(putInlineString(mem, rec0, ""));
    const std::uint32_t alloc0 = heap.allocCount();
    v.text = "abcde";
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 0u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(heap.allocCount() == alloc0);  // ★ 没有分配
    LIFT_CHECK(mem.rd32(rec0 + lift::kScriptGlobalStringSizeOffset) == 5u);
    LIFT_CHECK(mem.rd32(rec0 + lift::kScriptGlobalStringCapacityOffset) == 15u);  // ★ 不缩不涨
    LIFT_CHECK(std::memcmp(mem.host(rec0), "abcde", 5u) == 0);
    LIFT_CHECK(mem.host(rec0)[5] == 0);
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 0u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(r.text == "abcde");

    // ---- ② SSO → grow（21 > 15）：alloc(22)、cap=21、旧内联不受影响 ----
    const std::uint32_t rec1 = stringAddr(1u);
    LIFT_CHECK(putInlineString(mem, rec1, ""));
    v.text = std::string(21, 'x');
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 1u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    const std::uint32_t p21 = mem.rd32(rec1);
    LIFT_CHECK(p21 != 0u);
    LIFT_CHECK(heap.owns(p21));
    LIFT_CHECK(heap.sizeOf(p21) == 22u);  // ★ cap + 1（NUL 在分配区内）
    LIFT_CHECK(mem.rd32(rec1 + lift::kScriptGlobalStringSizeOffset) == 21u);
    LIFT_CHECK(mem.rd32(rec1 + lift::kScriptGlobalStringCapacityOffset) == 21u);
    LIFT_CHECK(std::memcmp(mem.host(p21), v.text.data(), 21u) == 0);
    LIFT_CHECK(mem.host(p21)[21] == 0);
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 1u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(r.text == v.text);
    LIFT_CHECK(heap.free(p21));

    // ---- ③ 堆记录原地覆盖（len=3 <= cap=32）：指针不变、不分配 ----
    const std::uint32_t rec2 = stringAddr(2u);
    const std::uint32_t blk = heap.alloc(33u);  // cap + 1
    LIFT_CHECK(blk != 0u);
    LIFT_CHECK(putHeapString(mem, rec2, blk, "", 32u));
    const std::uint32_t alloc1 = heap.allocCount();
    const std::uint32_t inuse1 = heap.bytesInUse();
    v.text = "abc";
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 2u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(heap.allocCount() == alloc1);
    LIFT_CHECK(heap.bytesInUse() == inuse1);
    LIFT_CHECK(mem.rd32(rec2) == blk);  // ★ 不换块
    LIFT_CHECK(mem.rd32(rec2 + lift::kScriptGlobalStringSizeOffset) == 3u);
    LIFT_CHECK(mem.rd32(rec2 + lift::kScriptGlobalStringCapacityOffset) == 32u);
    LIFT_CHECK(std::memcmp(mem.host(blk), "abc", 3u) == 0);
    LIFT_CHECK(mem.host(blk)[3] == 0);

    // ---- ④ 堆记录 grow（100 > 32）：新块 + 释放旧块 + cap=100；最后释放，账归零 ----
    const std::uint32_t old_blk = mem.rd32(rec2);
    v.text = std::string(100, 'y');
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 2u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    const std::uint32_t new_blk = mem.rd32(rec2);
    LIFT_CHECK(new_blk != old_blk);
    LIFT_CHECK(!heap.owns(old_blk));  // ★ 旧块已释放
    LIFT_CHECK(heap.owns(new_blk));
    LIFT_CHECK(heap.sizeOf(new_blk) == 101u);
    LIFT_CHECK(mem.rd32(rec2 + lift::kScriptGlobalStringSizeOffset) == 100u);
    LIFT_CHECK(mem.rd32(rec2 + lift::kScriptGlobalStringCapacityOffset) == 100u);
    LIFT_CHECK(std::memcmp(mem.host(new_blk), v.text.data(), 100u) == 0);
    LIFT_CHECK(mem.host(new_blk)[100] == 0);
    LIFT_CHECK(heap.free(new_blk));
    LIFT_CHECK(heap.bytesInUse() == 0u);  // ★ 没有泄漏（③ 的块已在 ④ 里被释放）

    // ---- ⑤ 坏记录（cap>=16 但堆指针 0）⇒ bad_record，记录一个字节都不动 ----
    const std::uint32_t rec3 = stringAddr(3u);
    LIFT_CHECK(put32(mem, rec3, 0u));
    LIFT_CHECK(put32(mem, rec3 + lift::kScriptGlobalStringSizeOffset, 1u));
    LIFT_CHECK(put32(mem, rec3 + lift::kScriptGlobalStringCapacityOffset, 16u));
    v.text = "z";
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::writeGlobalString(mem, heap, 3u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::BadRecord);
    LIFT_CHECK(mem.rd32(rec3) == 0u);
    LIFT_CHECK(mem.rd32(rec3 + lift::kScriptGlobalStringSizeOffset) == 1u);
    LIFT_CHECK(mem.rd32(rec3 + lift::kScriptGlobalStringCapacityOffset) == 16u);

    // ---- ⑥ CP932 编不出（U+1F600）⇒ encode_failed，原内容不变 ----
    const std::uint32_t rec4 = stringAddr(4u);
    LIFT_CHECK(putInlineString(mem, rec4, "Keep"));
    v.text = "\xF0\x9F\x98\x80";  // UTF-8：U+1F600（CP932 无此字符）
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::writeGlobalString(mem, heap, 4u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::EncodeFailed);
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::readGlobal(mem, 4u, lift::GlobalKind::String, &r, &err));
    LIFT_CHECK(r.text == "Keep");

    // ---- ⑥′ 未构造的记录（整块零 ⇒ cap=0）：短串走**纯内联**、不分配；长串才 grow ----
    //   ★ 这条是 POC 的第一版真红点：按"len > cap ⇒ 分配"实现会在 len=8 时分配一个块，
    //     却把 cap 写成 8（< 16）⇒ 记录变成"cap<16 但 +0 是堆指针"的自相矛盾态（读回是垃圾）。
    const std::uint32_t rec5 = stringAddr(5u);
    const std::uint32_t alloc5 = heap.allocCount();
    v.text = "abc";
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 5u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(heap.allocCount() == alloc5);  // ★ 没有分配
    LIFT_CHECK(mem.rd32(rec5 + lift::kScriptGlobalStringSizeOffset) == 3u);
    LIFT_CHECK(mem.rd32(rec5 + lift::kScriptGlobalStringCapacityOffset) == 15u);  // ★ 归一
    LIFT_CHECK(std::memcmp(mem.host(rec5), "abc", 3u) == 0);
    LIFT_CHECK(mem.host(rec5)[3] == 0);
    v.text = std::string(21, 'q');
    err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobalString(mem, heap, 5u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::None);
    const std::uint32_t p5 = mem.rd32(rec5);
    LIFT_CHECK(p5 != 0u);
    LIFT_CHECK(heap.owns(p5));
    LIFT_CHECK(heap.sizeOf(p5) == 22u);
    LIFT_CHECK(mem.rd32(rec5 + lift::kScriptGlobalStringCapacityOffset) == 21u);
    LIFT_CHECK(heap.free(p5));

    // ---- ⑦ id 越界 ⇒ id_out_of_range ----
    v.text = "x";
    err = lift::GlobalError::None;
    LIFT_CHECK(!lift::writeGlobalString(mem, heap, kStringCount + 1u, v, &err));
    LIFT_CHECK(err == lift::GlobalError::IdOutOfRange);

    std::printf("[string-write] SSO in-place / SSO grow / heap in-place / heap grow / "
                "bad record / encode fail / id range\n");
}

// =====================================================================================
// ④ kind 的可判定部分 + 十六进制口径
// =====================================================================================
void caseKindAndHex() {
    ::lift_test::g_current_case = "kind-and-hex-literals";
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    lift::GlobalError err = lift::GlobalError::None;

    // kind=String：**读已实现**（合成记录见 caseStringRecords）；**标量写入口仍拒**（记录级写走 `writeGlobalString`，见 caseStringWrite）。
    // 这一槽是构造器初值（cap=15 / size=0 / [+0]=0）⇒ 合法空串，不是错误。
    lift::GlobalValue r;
    err = lift::GlobalError::None;
    const bool str_read = lift::readGlobal(mem, 0u, lift::GlobalKind::String, &r, &err);
    LIFT_CHECK(str_read);
    LIFT_CHECK(err == lift::GlobalError::None);
    LIFT_CHECK(r.kind == lift::GlobalKind::String);
    LIFT_CHECK(r.text.empty());
    lift::GlobalValue w;
    w.kind = lift::GlobalKind::String;
    err = lift::GlobalError::None;
    const bool str_write = lift::writeGlobal(mem, 0u, lift::GlobalKind::String, w, &err);
    expectError(str_write, err, lift::GlobalError::TypeMismatch, "kind=string write");

    // ★ 十六进制口径：index 与 int/uint 的 value **只认 0x 前缀**（父级 2026-11-19 追加裁决）。
    std::uint32_t out = 0;
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0xb1b6", &out) == lift::GlobalError::None);
    LIFT_CHECK_EQ_U32(out, 0xB1B6u);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0xB1B6", &out) == lift::GlobalError::None);
    LIFT_CHECK_EQ_U32(out, 0xB1B6u);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0x0000b1b6", &out) == lift::GlobalError::None);
    LIFT_CHECK_EQ_U32(out, 0xB1B6u);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0xFFFFFFFF", &out) == lift::GlobalError::None);
    LIFT_CHECK_EQ_U32(out, 0xFFFFFFFFu);
    // ⛔ 纯十进制一律拒（**这条就是追加裁决的守卫**）
    LIFT_CHECK(lift::parseGlobalIndexLiteral("45494", &out) == lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("b1b6", &out) == lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0x", &out) == lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0xGG", &out) == lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("0x100000000", &out) == lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseGlobalIndexLiteral("", &out) == lift::GlobalError::TypeMismatch);

    LIFT_CHECK(lift::parseGlobalValueLiteral("0x10", &out) == lift::GlobalError::None);
    LIFT_CHECK_EQ_U32(out, 0x10u);
    LIFT_CHECK(lift::parseGlobalValueLiteral("16", &out) == lift::GlobalError::TypeMismatch);
    std::printf("[hex] only 0x-prefixed literals accepted (decimal rejected)\n");
}

// =====================================================================================
// ⑤ JSON 请求 / 答复往返
// =====================================================================================
void caseJsonRoundTrip() {
    ::lift_test::g_current_case = "json-request-reply-roundtrip";

    // ---- 请求：index 是**字符串**（0x 十六进制；线上没有"JSON number 的十进制坐标"这回事）----
    lift::ControlGlobalRequest get =
        lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"int","index":"0xb1b6"})", false);
    LIFT_CHECK(get.error == lift::GlobalError::None);
    LIFT_CHECK(get.kind == lift::GlobalKind::Int);
    LIFT_CHECK_EQ_U32(get.index, 0xB1B6u);
    LIFT_CHECK(!get.has_value);

    lift::ControlGlobalRequest dec =
        lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"int","index":"45494"})", false);
    LIFT_CHECK(dec.error == lift::GlobalError::TypeMismatch);  // ★ 纯十进制 ⇒ bad_request
    LIFT_CHECK(!dec.detail.empty());
    std::printf("[json] decimal index rejected: %s\n", dec.detail.c_str());

    lift::ControlGlobalRequest set = lift::parseControlGlobalRequest(
        R"({"op":"global-set","kind":"int","index":"0xb1b6","value":"0x80000010"})", true);
    LIFT_CHECK(set.error == lift::GlobalError::None);
    LIFT_CHECK(set.has_value);
    LIFT_CHECK_EQ_U32(set.u32, 0x80000010u);
    LIFT_CHECK_EQ_U32(set.index, 0xB1B6u);

    // int 的 value 是字符串 hex；JSON number / 十进制字符串都拒。
    LIFT_CHECK(lift::parseControlGlobalRequest(
                   R"({"op":"global-set","kind":"int","index":"0x1","value":16})", true).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(
                   R"({"op":"global-set","kind":"uint","index":"0x1","value":"16"})", true).error ==
               lift::GlobalError::TypeMismatch);

    // float 的 value 是**十进制 JSON number**（唯一例外）；字符串 / 溢出 / 非有限都拒。
    lift::ControlGlobalRequest f = lift::parseControlGlobalRequest(
        R"({"op":"global-set","kind":"float","index":"0x2","value":1.5})", true);
    LIFT_CHECK(f.error == lift::GlobalError::None);
    LIFT_CHECK(f.kind == lift::GlobalKind::Float);
    LIFT_CHECK(f.f64 == 1.5);
    LIFT_CHECK(lift::parseControlGlobalRequest(
                   R"({"op":"global-set","kind":"float","index":"0x2","value":"1.5"})", true).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(
                   R"({"op":"global-set","kind":"float","index":"0x2","value":1e40})", true).error ==
               lift::GlobalError::EncodeFailed);

    // kind 缺失 / 未知 / string 未实现；index 缺失 / 不是字符串。
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-get","index":"0x1"})", false).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"int32","index":"0x1"})", false).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"string","index":"0x1"})", false).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"int"})", false).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-get","kind":"int","index":1})", false).error ==
               lift::GlobalError::TypeMismatch);
    LIFT_CHECK(lift::parseControlGlobalRequest(R"({"op":"global-set","kind":"int","index":"0x1"})", true).error ==
               lift::GlobalError::TypeMismatch);

    // ---- 端到端：解析 → 写（ENC）→ 读（DEC）→ `data.global` 文本 ----
    lift::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    lift::GlobalValue wv;
    wv.kind = lift::GlobalKind::Int;
    wv.u32 = set.u32;
    lift::GlobalError err = lift::GlobalError::None;
    LIFT_CHECK(lift::writeGlobal(mem, set.index, set.kind, wv, &err));
    lift::GlobalValue rv;
    LIFT_CHECK(lift::readGlobal(mem, set.index, set.kind, &rv, &err));
    const std::string text = lift::controlGlobalJson(rv);
    std::printf("[json] data.global = %s\n", text.c_str());
    LIFT_CHECK(text.find("\"kind\":\"int\"") != std::string::npos);
    LIFT_CHECK(text.find("\"index\":\"0x0000B1B6\"") != std::string::npos);
    LIFT_CHECK(text.find("\"value\":\"0x80000010\"") != std::string::npos);  // ★ 往返回原值（hex）
    LIFT_CHECK(text.find("\"raw\":\"0x") != std::string::npos);
    LIFT_CHECK(text.find("\"value\":2147483664") == std::string::npos);  // ⛔ 不是十进制数

    // float 的答复：value 是 number，raw 是 0x 位模式。
    lift::GlobalValue fv;
    fv.kind = lift::GlobalKind::Float;
    fv.f64 = 1.5;
    LIFT_CHECK(lift::writeGlobal(mem, 2u, lift::GlobalKind::Float, fv, &err));
    lift::GlobalValue fr;
    LIFT_CHECK(lift::readGlobal(mem, 2u, lift::GlobalKind::Float, &fr, &err));
    const std::string ft = lift::controlGlobalJson(fr);
    std::printf("[json] float data.global = %s\n", ft.c_str());
    LIFT_CHECK(ft.find("\"value\":1.5") != std::string::npos);
    LIFT_CHECK(ft.find("\"raw\":\"0x3FC00000\"") != std::string::npos);
}

}  // namespace

int main() {
    caseIntCodec();
    caseIntViaGuest();
    caseFloatBits();
    caseStringRecords();
    caseGuestStringRecordWrite();
    caseStringWrite();
    caseKindAndHex();
    caseJsonRoundTrip();
    return lift_test::finish("lift-control-globals");
}
