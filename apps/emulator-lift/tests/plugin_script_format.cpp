// emulator-lift · `0x3F2 cmd=1 format-text` 的 pure 守卫（顶层无条件注册 ⇒ pure 档）
//
// 判据（红了意味着什么）：
//   ① 未构造记录（cap=0）+ `u"%d / %d"`(1,10) ⇒ `"１ / １０"` 的 UTF-8（12 B）/ size=12 / cap=15 / NUL；
//   ② 更短覆盖 ⇒ 原地、不分配、size 更新、cap 不变；
//   ③ 18 B ⇒ grow（`alloc(len+1)`、cap=len、`bytesInUse()` 平衡）；
//   ④ 再写更长 ⇒ 第二次 grow（**旧块 free**、`bytesInUse()` 平衡）；再写更短 ⇒ 不缩容；
//   ⑤ 六类失败（bad_target / bad_op(text≠type2) / bad_op(`%d` 不足) / too_long / out_of_memory /
//      bad_record）⇒ 记录 24 B、`bytesInUse()`、`allocCount()` 前后逐字节相同（**零字节改动**）。
// ★ 夹具 = 假 Engine + 假帧 + local string 池 + 真 `GuestHeap`（64 KiB）；⛔ 不读游戏 / LFS。
// ★ 记录 = `kLocalStringPool + 28*0`（`local-string 0`），初始是**未构造的零槽**（cap=0）——
//   这正是 HUD 帧里 `local-string 0` 第一次被 `cmd=1` 写到的形态。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "check.h"
#include "core/engine_marker.h"
#include "core/heap.h"
#include "core/memory.h"
#include "plugin/plugin_script_format.h"
#include "plugin/plugin_script_opcode.h"
#include "ui/guest_string.h"
#include "ui/script_globals.h"  // 池偏移（`kScriptGlobalStringBaseOffset` / key）

namespace {

using lift::GuestHeap;
using lift::GuestMemory;
using lift::plugin_text::FormatError;
using lift::plugin_text::OperandFrame;

constexpr std::uint32_t kBase = 0x00480000u;
constexpr std::uint32_t kBaseSize = 0x00200000u;  // [0x480000, 0x680000)
constexpr std::uint32_t kEngine = kBase;
constexpr std::uint32_t kBody = 0x00600000u;             // 内联模板（type 2，b ^ 0xFF）
constexpr std::uint32_t kPc = 0x004E1000u;                // 当前指令（操作数下标 1 起、含 cmd）
constexpr std::uint32_t kLocalStringPool = 0x004E2000u;   // `frame+0x28`（type 11）
constexpr std::uint32_t kGlobalStringPool = 0x004E3000u;  // `Engine+0x5D810`（type 5，bad_target 用）
constexpr std::uint32_t kHeapBegin = 0x00500000u;
constexpr std::uint32_t kHeapSize = 0x00010000u;  // 64 KiB（GuestHeap 的最小值）
constexpr std::uint32_t kKey = 0x1234ABCDu;

constexpr std::uint32_t kFrame = kEngine + lift::kEngineFrameBase;  // cur = 0
constexpr std::uint32_t kRecord = kLocalStringPool;                  // local-string 0（28 B）

// `writeGuestStringRecord` 的 grow 分配 `len+1`（含 NUL），GuestHeap 再加 8 B 块头并按 8 对齐。
// ★ 断言"堆平衡"时用它把"应该占多少"独立算出来（⛔ 不从实现里抄块大小）。
std::uint32_t blockBytes(std::uint32_t len) { return ((len + 1u) + 8u + 7u) & ~7u; }

bool put32(GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    if (!mem.committed(ea, 4u)) return false;
    mem.wr32(ea, v);
    return true;
}

// 操作数下标 **1 起、含 cmd**：type 在 pc+8n-4、raw 在 pc+8n。
void putOperand(GuestMemory& mem, unsigned index, std::uint32_t type, std::uint32_t raw) {
    put32(mem, kPc + 8u * index - 4u, type);
    put32(mem, kPc + 8u * index, raw);
}

// type 2 的内联串：脚本体里逐字节 `b ^ 0xFF`，终止符是 XOR 后的 0。
void putInlineTemplate(GuestMemory& mem, std::string_view utf8) {
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        mem.wr8(kBody + static_cast<std::uint32_t>(i),
                static_cast<std::uint8_t>(static_cast<std::uint8_t>(utf8[i]) ^ 0xFFu));
    }
    mem.wr8(kBody + static_cast<std::uint32_t>(utf8.size()), 0xFFu);
}

bool makeFixture(GuestMemory& mem, GuestHeap& heap) {
    if (!mem.reserve()) return false;
    if (!mem.commitZeroed(kBase, kBaseSize, lift::RegionKind::Heap, "fake-plugin-format")) return false;
    if (!put32(mem, lift::kEngineSingletonGlobal, kEngine)) return false;
    put32(mem, kEngine + lift::kEngineCurOffset, 0u);
    put32(mem, kFrame + lift::kFrameBodyBaseOffset, kBody);
    put32(mem, kFrame + lift::kFramePcOffset, kPc);
    put32(mem, kFrame + 0x28u, kLocalStringPool);
    put32(mem, kEngine + lift::kScriptGlobalStringBaseOffset, kGlobalStringPool);
    put32(mem, kEngine + lift::kScriptGlobalIntKeyOffset, kKey);
    // 操作数：cmd=1 · dst=(local-string 0) · int0/int1（调用方经 args 传）· r0..r4=0 · text=(u"" type 2)
    put32(mem, kPc, lift::kPluginScriptOpcode);
    putOperand(mem, 1, 0u, lift::kPluginCmdFormat);
    putOperand(mem, 2, 11u, 0u);
    putOperand(mem, 3, 0u, 1u);
    putOperand(mem, 4, 0u, 10u);
    for (unsigned i = 5; i <= 9; ++i) putOperand(mem, i, 0u, 0u);
    putOperand(mem, 10, 2u, 0u);
    return heap.init(&mem, kHeapBegin, kHeapSize);
}

std::uint32_t recordData(const GuestMemory& mem, std::uint32_t rec) {
    const std::uint32_t cap = mem.rd32(rec + lift::kGuestStringCapacityOffset);
    return cap >= lift::kGuestStringInlineThreshold ? mem.rd32(rec) : rec;
}

std::string recordBytes(const GuestMemory& mem, std::uint32_t rec) {
    const std::uint32_t size = mem.rd32(rec + lift::kGuestStringSizeOffset);
    const std::uint32_t data = recordData(mem, rec);
    std::string out;
    out.reserve(size);
    for (std::uint32_t i = 0; i < size; ++i) out.push_back(static_cast<char>(mem.rd8(data + i)));
    return out;
}

struct RecordSnapshot {
    std::uint32_t words[6] = {};
    std::uint32_t in_use = 0;
    std::uint32_t allocs = 0;
};

RecordSnapshot snapshot(const GuestMemory& mem, const GuestHeap& heap) {
    RecordSnapshot s;
    for (std::uint32_t i = 0; i < 6; ++i) s.words[i] = mem.rd32(kRecord + 4u * i);
    s.in_use = heap.bytesInUse();
    s.allocs = heap.allocCount();
    return s;
}

void expectUnchanged(const char* what, const GuestMemory& mem, const GuestHeap& heap,
                     const RecordSnapshot& before) {
    ++lift_test::g_checks;
    const RecordSnapshot after = snapshot(mem, heap);
    bool same = after.in_use == before.in_use && after.allocs == before.allocs;
    for (std::uint32_t i = 0; i < 6; ++i) same = same && after.words[i] == before.words[i];
    if (same) return;
    lift_test::failf(__FILE__, __LINE__,
                     "%s: 失败路径改动了记录 / 堆（24 B / bytesInUse=%u->%u / allocCount=%u->%u）", what,
                     before.in_use, after.in_use, before.allocs, after.allocs);
}

void expectBytes(const char* what, const std::string& got, std::string_view want) {
    ++lift_test::g_checks;
    if (got.size() == want.size() && std::memcmp(got.data(), want.data(), got.size()) == 0) return;
    lift_test::failf(__FILE__, __LINE__, "%s: 记录文本不一致（got %zu B, want %zu B）", what, got.size(),
                     want.size());
    std::string hex;
    char buf[8];
    for (const unsigned char b : got) {
        std::snprintf(buf, sizeof(buf), "%02X ", static_cast<unsigned>(b));
        hex += buf;
    }
    std::fprintf(stderr, "  got : %s\n", hex.c_str());
}

FormatError runFormat(const OperandFrame& frame, GuestMemory& mem, GuestHeap& heap, std::int32_t arg0,
                      std::int32_t arg1, std::size_t arg_count = 2) {
    const std::int32_t args[2] = {arg0, arg1};
    return lift::plugin_text::formatTextToRecord(frame, args, arg_count, mem, heap);
}

// =====================================================================================
// ①–④ 写路径（内联 → 原地 → grow → 第二次 grow / 不缩容）
// =====================================================================================
void caseFormatWrite() {
    lift_test::g_current_case = "format-write";
    GuestMemory mem;
    GuestHeap heap;
    LIFT_CHECK(makeFixture(mem, heap));
    const OperandFrame frame = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(frame.ok);

    // ① 未构造记录（cap=0）+ `%d / %d`(1,10) ⇒ `１ / １０`（UTF-8 12 B），纯内联 + cap 归一 15。
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 0u);
    putInlineTemplate(mem, "%d / %d");
    const std::string want12 = "\xEF\xBC\x91 / \xEF\xBC\x91\xEF\xBC\x90";  // １ / １０
    LIFT_CHECK(runFormat(frame, mem, heap, 1, 10) == FormatError::None);
    expectBytes("first-write", recordBytes(mem, kRecord), want12);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringSizeOffset), 12u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 15u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(mem.rd8(recordData(mem, kRecord) + 12u)), 0u);  // NUL
    LIFT_CHECK_EQ_U32(heap.allocCount(), 0u);  // 纯内联：不分配
    LIFT_CHECK_EQ_U32(heap.bytesInUse(), 0u);

    // ② 更短覆盖（9 B）⇒ 原地、不分配、size 更新、cap 不变。
    putInlineTemplate(mem, "%d / %d");
    const std::string want9 = "\xEF\xBC\x91 / \xEF\xBC\x91";  // １ / １
    LIFT_CHECK(runFormat(frame, mem, heap, 1, 1) == FormatError::None);
    expectBytes("overwrite-shorter", recordBytes(mem, kRecord), want9);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringSizeOffset), 9u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 15u);
    LIFT_CHECK_EQ_U32(heap.allocCount(), 0u);
    LIFT_CHECK_EQ_U32(heap.bytesInUse(), 0u);

    // ③ 18 B（`１０ / １００`）⇒ grow：alloc(19)、cap=18、记录指向 guest 堆。
    putInlineTemplate(mem, "%d / %d");
    const std::uint32_t in_use_1 = heap.bytesInUse();
    LIFT_CHECK(runFormat(frame, mem, heap, 10, 100) == FormatError::None);
    const std::string want18 =
        "\xEF\xBC\x91\xEF\xBC\x90 / \xEF\xBC\x91\xEF\xBC\x90\xEF\xBC\x90";  // １０ / １００
    expectBytes("grow-18", recordBytes(mem, kRecord), want18);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringSizeOffset), 18u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 18u);
    const std::uint32_t p1 = mem.rd32(kRecord);
    LIFT_CHECK(p1 != 0u);
    LIFT_CHECK(heap.owns(p1));
    LIFT_CHECK_EQ_U32(heap.sizeOf(p1), 19u);  // `len + 1`（不含 NUL 的 cap 18）
    LIFT_CHECK_EQ_U32(heap.allocCount(), 1u);
    LIFT_CHECK_EQ_U32(heap.bytesInUse() - in_use_1, blockBytes(18u));  // 堆平衡（只有新块）

    // ④ 24 B（`１００ / １０００`）⇒ 第二次 grow：alloc(25) + **旧块 free**、cap=24、平衡。
    putInlineTemplate(mem, "%d / %d");
    const std::uint32_t in_use_2 = heap.bytesInUse();
    LIFT_CHECK(runFormat(frame, mem, heap, 100, 1000) == FormatError::None);
    const std::string want24 =
        "\xEF\xBC\x91\xEF\xBC\x90\xEF\xBC\x90 / "
        "\xEF\xBC\x91\xEF\xBC\x90\xEF\xBC\x90\xEF\xBC\x90";  // １００ / １０００
    expectBytes("grow-24", recordBytes(mem, kRecord), want24);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringSizeOffset), 24u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 24u);
    const std::uint32_t p2 = mem.rd32(kRecord);
    LIFT_CHECK(p2 != 0u);
    LIFT_CHECK(p2 != p1);
    LIFT_CHECK(heap.owns(p2));
    LIFT_CHECK(!heap.owns(p1));  // 旧块已 free
    LIFT_CHECK_EQ_U32(heap.sizeOf(p2), 25u);
    LIFT_CHECK_EQ_U32(heap.allocCount(), 2u);
    LIFT_CHECK_EQ_U32(heap.bytesInUse(), in_use_2 - blockBytes(18u) + blockBytes(24u));

    // ④′ 再写更短（12 B ≤ cap=24）⇒ 原地覆盖、**不缩容**（cap 仍 24、不分配、不换块）。
    putInlineTemplate(mem, "%d / %d");
    const std::uint32_t in_use_3 = heap.bytesInUse();
    LIFT_CHECK(runFormat(frame, mem, heap, 1, 10) == FormatError::None);
    expectBytes("no-shrink", recordBytes(mem, kRecord), want12);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringSizeOffset), 12u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord + lift::kGuestStringCapacityOffset), 24u);
    LIFT_CHECK_EQ_U32(mem.rd32(kRecord), p2);
    LIFT_CHECK_EQ_U32(heap.allocCount(), 2u);
    LIFT_CHECK_EQ_U32(heap.bytesInUse(), in_use_3);
}

// =====================================================================================
// ⑤ 失败路径：六类失败都**不改记录 24 B / 不改堆**
// =====================================================================================
void caseFormatFailures() {
    lift_test::g_current_case = "format-failures";
    GuestMemory mem;
    GuestHeap heap;
    LIFT_CHECK(makeFixture(mem, heap));
    const OperandFrame frame = lift::plugin_text::readOperandFrame(mem, kEngine);
    LIFT_CHECK(frame.ok);

    // 先把记录搭成一个合法状态（cap=24 的堆块，文本 12 B）。
    putInlineTemplate(mem, "%d / %d");
    LIFT_CHECK(runFormat(frame, mem, heap, 1, 10) == FormatError::None);
    LIFT_CHECK(mem.rd32(kRecord) != 0u);

    // 失败码名字就是 ABI 里的码（文档 / 报告按它对齐）。
    LIFT_CHECK(std::strcmp(lift::plugin_text::formatErrorName(FormatError::BadTarget), "bad_target") == 0);
    LIFT_CHECK(std::strcmp(lift::plugin_text::formatErrorName(FormatError::BadOp), "bad_op") == 0);
    LIFT_CHECK(std::strcmp(lift::plugin_text::formatErrorName(FormatError::TooLong), "too_long") == 0);
    LIFT_CHECK(std::strcmp(lift::plugin_text::formatErrorName(FormatError::BadRecord), "bad_record") == 0);
    LIFT_CHECK(std::strcmp(lift::plugin_text::formatErrorName(FormatError::OutOfMemory), "out_of_memory") == 0);

    // ⑤-a bad_target：dst 是 type 5（global-string，引擎消费者）⇒ 拒绝。
    putOperand(mem, 2, 5u, 0u);
    putOperand(mem, 10, 2u, 0u);
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 1, 10) == FormatError::BadTarget);
        expectUnchanged("bad_target(type5)", mem, heap, before);
    }

    // ⑤-b bad_op：text 是 type 11（记录）而不是 type 2（内联模板）。
    putOperand(mem, 2, 11u, 0u);
    putOperand(mem, 10, 11u, 0u);
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 1, 10) == FormatError::BadOp);
        expectUnchanged("bad_op(text-type11)", mem, heap, before);
    }

    // ⑤-c bad_op：模板要 2 个 `%d`，只给 1 个参数。
    putOperand(mem, 10, 2u, 0u);
    putInlineTemplate(mem, "%d / %d");
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 1, 10, /*arg_count=*/1) == FormatError::BadOp);
        expectUnchanged("bad_op(one-arg)", mem, heap, before);
    }

    // ⑤-d too_long：模板 4093 B + `%d`(10) ⇒ 编码后 4097 B > 4096（⛔ 不截断、不写）。
    std::string long_template(4091, 'A');
    long_template += "%d";  // 4093 B
    putInlineTemplate(mem, std::string_view(long_template));
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 10, 0) == FormatError::TooLong);
        expectUnchanged("too_long", mem, heap, before);
    }

    // ⑤-e out_of_memory：先吃光最大空闲块（记录自己那块保持占用），再让 grow 分配失败。
    putInlineTemplate(mem, "%d / %d");
    const std::uint32_t big = heap.alloc(heap.largestFreeBlock() - 8u);
    LIFT_CHECK(big != 0u);
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 1000, 10000) == FormatError::OutOfMemory);
        expectUnchanged("out_of_memory", mem, heap, before);
    }

    // ⑤-f bad_record：cap=20 + ptr=0（自相矛盾）⇒ 失败发生在任何写之前。
    LIFT_CHECK(put32(mem, kRecord, 0u));
    LIFT_CHECK(put32(mem, kRecord + lift::kGuestStringSizeOffset, 0u));
    LIFT_CHECK(put32(mem, kRecord + lift::kGuestStringCapacityOffset, 20u));
    putInlineTemplate(mem, "abc");
    {
        const RecordSnapshot before = snapshot(mem, heap);
        LIFT_CHECK(runFormat(frame, mem, heap, 0, 0) == FormatError::BadRecord);
        expectUnchanged("bad_record", mem, heap, before);
    }
}

}  // namespace

int main() {
    caseFormatWrite();
    caseFormatFailures();
    return lift_test::finish("plugin-script-format");
}
