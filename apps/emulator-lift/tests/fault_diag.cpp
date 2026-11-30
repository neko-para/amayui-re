// emulator-lift · guest fault **追加现场**的格式化（pure：合成数据，不制造真 AV）
//
// ★ 判据（红了意味着什么）：
//   ① `printFaultDiag`（纯函数）把三块现场都打出来：`host ctx` / `script` / `local pool` / `slot infer`；
//   ② `<- fault` **只**落在 `value == fault_ea` 的那一格（不是第一格、不是全标）；
//   ③ 池超过 40 项非零 ⇒ 只打 40 行 + "还有 K 项非零（>40 行截断）"（⛔ 不静默少打）；
//   ④ 不可用项**如实说原因**（host ctx / 脚本 / 池），⛔ 不编 0；
//   ⑤ `collectFaultDiag` 的每一次 guest 读都先 `committed()`：池基址 / Engine 单例**未提交**时
//      collect + print 不崩（把它变成真 AV 的变异会让本用例红）。
// ★ 本文件**不**调用 `guestFault` / 不制造真平台异常：格式化面用合成 `FaultDiag`，
//   采集面用 `GuestMemory` 的已提交 / 未提交页。真 fault 的端到端面在 `fault-report`。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "runtime/engine_marker.h"  // kEngineSingletonGlobal（合成 Engine 单例的 EA）
#include "runtime/fault_diag.h"
#include "runtime/memory.h"
#include "runtime/regs.h"  // GprIndex（kEsi / kEdx）
#include "runtime/x86.h"

namespace {

std::string capture(const lift::FaultDiag& diag) {
    std::FILE* const f = std::tmpfile();
    if (f == nullptr) {
        lift_test::failf(__FILE__, __LINE__, "std::tmpfile() 失败，无法收回格式化文本");
        return {};
    }
    lift::printFaultDiag(diag, f);
    std::fflush(f);
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string out;
    if (n > 0) {
        out.resize(static_cast<std::size_t>(n));
        const std::size_t got = std::fread(out.data(), 1, static_cast<std::size_t>(n), f);
        out.resize(got);
    }
    std::fclose(f);
    return out;
}

std::size_t countSubstr(const std::string& hay, const char* needle) {
    std::size_t n = 0;
    for (std::size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
    return n;
}

// ① + ② + ⑤（格式化面）：全字段可用的合成现场。
// ★ 单独抽成函数：`--echo-sample` 也用它（人工看样例 / 报告用），保证两处是**同一份**数据。
lift::FaultDiag sampleFaultDiag() {
    lift::FaultDiag d{};
    d.seed.fault_ea_known = true;
    d.seed.fault_ea = 0xAAB9437Cu;
    d.seed.host.available = true;
    d.seed.host.why = nullptr;
    d.seed.host.rip = 0x00007FF600001234ull;
    d.seed.host.rsp = 0x000000E000001000ull;
    d.seed.host.rax = 0x11111111ull;
    d.seed.host.rbx = 0x22222222ull;
    d.seed.host.rcx = 0x33333333ull;
    d.seed.host.rdx = 0x44444444ull;
    d.seed.host.rsi = 0x55555555ull;
    d.seed.host.rdi = 0x66666666ull;
    d.seed.host.rbp = 0x77777777ull;

    d.script.identities_available = true;
    d.script.engine = 0x100017E0u;
    d.script.slot = 3u;
    d.script.script_id = 0x1234u;
    d.script.name_available = true;
    std::snprintf(d.script.name, sizeof(d.script.name), "%s", "SC0400.BIN");
    d.script.pos_available = true;
    d.script.pos = 0x42Cu;
    d.script.pos_dwords = 0xFCu;
    d.script.record = 0x1005F1DCu;  // 0x100017E0 + 0x5D894 + 0x78*3
    d.script.record_available = true;
    d.script.pc = 0x1031F6B8u;
    d.script.pc_available = true;
    d.script.opcode = 505u;
    d.script.opcode_available = true;
    d.script.operand_count = 7u;  // argc = 3
    d.script.operand_count_available = true;

    d.pool.available = true;
    d.pool.base = 0x1031F000u;
    d.pool.count = 8u;
    d.pool.scanned = 9u;
    d.pool.nonzero_total = 3u;
    d.pool.fault_value_found = true;
    d.pool.shown = 3u;
    d.pool.rows[0] = {0u, 0x1031F100u};
    d.pool.rows[1] = {1u, 0xAAB9437Cu};
    d.pool.rows[2] = {2u, 0x10000000u};

    d.slot.available = true;
    d.slot.slot = 1u;
    d.slot.arg = 1u;
    d.slot.esi = 8u;
    d.slot.edx = 0x0Cu;
    d.slot.type = 0x0Cu;
    d.slot.value = 1u;
    return d;
}

void testFormatterFieldsAndMark() {
    const std::string out = capture(sampleFaultDiag());
    // ① host ctx：9 个寄存器 + 那句"可能是 guest / 也可能被复用"的标注
    LIFT_CHECK(out.find("  host ctx   : rip=00007FF600001234 rsp=000000E000001000") != std::string::npos);
    LIFT_CHECK(out.find("rbp=0000000077777777") != std::string::npos);
    LIFT_CHECK(out.find("(host 寄存器；AOT 下可能正是 guest 的活寄存器，也可能被复用)") != std::string::npos);
    // ② 脚本：名字 / id / slot / pos（hex + dword）/ engine 全在一行
    LIFT_CHECK(out.find("  script     : name=SC0400.BIN  id=0x00001234  slot=3  "
                        "pos=0x0000042C (dword 0x000000FC)  engine=0x100017E0") != std::string::npos);
    // 记录基址 / PC / opcode / len(argc)
    LIFT_CHECK(out.find("0x1005F1DC  (engine+0x5D894+0x78*3)  pc=0x1031F6B8  opcode=0x000001F9") !=
               std::string::npos);
    LIFT_CHECK(out.find("len=7 (argc=3)") != std::string::npos);
    // ③ 池头
    LIFT_CHECK(out.find("  local pool : base=0x1031F000  count=8  stride=4") != std::string::npos);
    LIFT_CHECK(out.find("scanned=9") != std::string::npos);
    // ④ `<- fault` 只落在第 1 格（不是第一格、不是每一格）
    LIFT_CHECK(out.find("  pool[1]    : 0xAAB9437C  <- fault") != std::string::npos);
    LIFT_CHECK(out.find("  pool[2]    : 0x10000000") != std::string::npos);
    LIFT_CHECK(out.find("pool[2]    : 0x10000000  <- fault") == std::string::npos);
    LIFT_CHECK(out.find("pool[0]    : 0x1031F100  <- fault") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countSubstr(out, "  pool[")), 3);
    // ⑤ 槽号推断单独一行，且带可复核的 esi/arg/type/value
    LIFT_CHECK(out.find("  slot infer : 1  (esi=0x00000008 ⇒ arg=1；[pc+8*arg-4]=0x0000000C (type=0xC)，"
                        "[pc+8*arg]=0x00000001；<待核>)") != std::string::npos);
    // ⑥ 没有"还有 K 项" / 未提交这类不该出现的注记
    LIFT_CHECK(out.find("还有") == std::string::npos);
    LIFT_CHECK(out.find("未提交") == std::string::npos);
}

// ③ 池超过 40 项非零：只打 40 行 + 截断注记（⛔ 不静默少打）。
void testPoolTruncation() {
    lift::FaultDiag d{};
    d.pool.available = true;
    d.pool.base = 0x1031F000u;
    d.pool.count = 130u;   // count+1 > 120 ⇒ clamped
    d.pool.scanned = 120u;
    d.pool.clamped = true;
    d.pool.nonzero_total = 43u;
    d.pool.shown = 40u;
    d.pool.truncated = 3u;
    for (std::uint32_t i = 0; i < lift::FaultDiagPool::kMaxRows; ++i) {
        d.pool.rows[i] = {i, 0x20000000u + i};
    }
    const std::string out = capture(d);
    LIFT_CHECK(out.find("count=130 超过上限 ⇒ 按 120 格扫（<待核>）") != std::string::npos);
    LIFT_CHECK(out.find("还有 3 项非零（>40 行截断）") != std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countSubstr(out, "  pool[")), 40);
}

// ④ 不可用项：host ctx / 脚本 / 池都只能说原因，⛔ 不编 0。
void testUnavailableReasons() {
    lift::FaultDiag d{};
    d.seed.host.available = false;
    d.seed.host.why = "TEST：没有 ContextRecord";
    d.script.identities_available = false;
    d.script.why = "engine-unpublished";
    d.script.engine = 0u;
    d.pool.why = "帧槽未知（身份不可读）";
    d.slot.why = "帧槽未知（身份不可读）";
    const std::string out = capture(d);
    LIFT_CHECK(out.find("  host ctx   : 不可用（TEST：没有 ContextRecord）") != std::string::npos);
    LIFT_CHECK(out.find("  script     : 不可用（engine-unpublished）  engine=(未发布)") != std::string::npos);
    LIFT_CHECK(out.find("  local pool : 不可用（帧槽未知（身份不可读））") != std::string::npos);
    LIFT_CHECK(out.find("  slot infer : 不可用（帧槽未知（身份不可读））") != std::string::npos);
}

// ⑤ 采集面：未提交的 Engine 单例 / 池基址 ⇒ 全部"不可用"，collect + print 不崩。
void testCollectorGuarded() {
    lift::GuestMemory mem;
    if (!mem.reserved()) {
        lift_test::failf(__FILE__, __LINE__, "GuestMemory 预留失败：%s", mem.lastError());
        return;
    }
    lift::X86 cpu{};
    cpu.mem = &mem;

    // (a) 什么都不提交：Engine 单例都读不到 ⇒ 身份 / 池 / 槽号全不可用。
    lift::HostFaultRegs host;
    host.why = "TEST：没有平台上下文";
    lift::noteHostFaultRegs(host);
    lift::noteFaultDiagEa(0xAAB9437Cu);
    const lift::FaultDiag a = lift::collectFaultDiag(mem, cpu);
    LIFT_CHECK(!a.script.identities_available);
    LIFT_CHECK(!a.pool.available);
    LIFT_CHECK(!a.slot.available);
    LIFT_CHECK(a.seed.fault_ea_known);
    std::string text = capture(a);
    LIFT_CHECK(text.find("  host ctx   : 不可用（TEST：没有平台上下文）") != std::string::npos);
    LIFT_CHECK(text.find("  script     : 不可用（engine-unpublished）") != std::string::npos);

    // (b) 提交 Engine 单例页 + 帧记录 + 脚本体；池基址**指向未提交页**。
    constexpr std::uint32_t kEngineSingletonPage = 0x0055E000u;
    constexpr std::uint32_t kEngine = 0x100017E0u;
    constexpr std::uint32_t kRec = 0x1005F074u;  // Engine + 0x5D894
    constexpr std::uint32_t kBody = 0x10100000u;
    constexpr std::uint32_t kPc = 0x10100010u;
    LIFT_CHECK(mem.commit(kEngineSingletonPage, 0x1000u, lift::RegionKind::Heap, "fault-diag-engine"));
    LIFT_CHECK(mem.commit(kRec, 0x1000u, lift::RegionKind::Heap, "fault-diag-record"));
    LIFT_CHECK(mem.commit(kBody, 0x1000u, lift::RegionKind::Heap, "fault-diag-body"));
    mem.wr32(lift::kEngineSingletonGlobal, kEngine);
    mem.wr32(kRec + 0x00u, kBody);   // 记录 +0x00 = 脚本体基址
    mem.wr32(kRec + 0x04u, kPc);     // 记录 +0x04 = PC
    mem.wr32(kRec + 0x14u, 3u);      // ptr 池计数
    mem.wr32(kRec + 0x2Cu, 0x20000000u);  // ptr 池基址 → **未提交**
    mem.wr32(kRec + 0x3Cu, 7u);      // 统一文件 id（名字表未装载 ⇒ 名字不可用）
    mem.wr32(kPc, 505u);             // opcode = 505（set-texture）
    mem.wr32(kPc + 4u, 0x0Cu);       // 操作数 1 的类型 = 0xC（local-ptr）
    mem.wr32(kPc + 8u, 1u);          // 操作数 1 的值 = 下标 1
    cpu.r[lift::kEsi] = 8u;          // 派发快照：8*arg ⇒ arg=1
    cpu.r[lift::kEdx] = 0x0Cu;       // 类型标签交叉核对
    const lift::FaultDiag b = lift::collectFaultDiag(mem, cpu);
    LIFT_CHECK(b.script.identities_available);
    LIFT_CHECK_EQ_U32(b.script.engine, kEngine);
    LIFT_CHECK_EQ_U32(b.script.slot, 0u);  // Engine+0x5D880 未写 ⇒ cur=0
    LIFT_CHECK_EQ_U32(b.script.pos, 0x004Cu);  // 0x3C + (pc - body)
    LIFT_CHECK(b.script.pc_available);
    LIFT_CHECK_EQ_U32(b.script.opcode, 505u);
    LIFT_CHECK(!b.pool.available);       // 池基址未提交
    LIFT_CHECK(b.slot.available);        // 但槽号推断仍可读（pc 在已提交页）
    LIFT_CHECK_EQ_U32(b.slot.slot, 1u);
    text = capture(b);
    LIFT_CHECK(text.find("  local pool : 不可用（ptr 池基址未提交）") != std::string::npos);
    LIFT_CHECK(text.find("  slot infer : 1  (esi=0x00000008 ⇒ arg=1；") != std::string::npos);

    // (c) 池换成已提交页：fault 标记落在正确的格。
    constexpr std::uint32_t kPool = 0x10200000u;
    LIFT_CHECK(mem.commit(kPool, 0x1000u, lift::RegionKind::Heap, "fault-diag-pool"));
    mem.wr32(kRec + 0x2Cu, kPool);
    mem.wr32(kPool + 0u, 0u);             // 0 ⇒ 不打印
    mem.wr32(kPool + 4u, 0xAAB9437Cu);    // 池第 1 格 = fault 值
    mem.wr32(kPool + 8u, 0x1031F200u);
    const lift::FaultDiag c = lift::collectFaultDiag(mem, cpu);
    LIFT_CHECK(c.pool.available);
    LIFT_CHECK_EQ_U32(c.pool.count, 3u);
    LIFT_CHECK_EQ_U32(c.pool.scanned, 4u);  // count + 1
    LIFT_CHECK_EQ_U32(c.pool.shown, 2u);    // 只有第 1 / 2 格非零
    LIFT_CHECK(c.pool.fault_value_found);
    LIFT_CHECK_EQ_U32(c.pool.rows[0].index, 1u);
    LIFT_CHECK_EQ_U32(c.pool.rows[0].value, 0xAAB9437Cu);
    text = capture(c);
    LIFT_CHECK(text.find("  pool[1]    : 0xAAB9437C  <- fault") != std::string::npos);
    LIFT_CHECK(text.find("  pool[2]    : 0x1031F200") != std::string::npos);
    LIFT_CHECK(text.find("pool[2]    : 0x1031F200  <- fault") == std::string::npos);

    // (d) 池里**没有** fault 值 ⇒ 如实说"没有"（⛔ 不假装标记了）
    mem.wr32(kPool + 4u, 0x11111111u);
    const lift::FaultDiag e = lift::collectFaultDiag(mem, cpu);
    LIFT_CHECK(!e.pool.fault_value_found);
    text = capture(e);
    LIFT_CHECK(text.find("池里没有等于 fault_ea(0xAAB9437C) 的值") != std::string::npos);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;

    // 人工看样例（不进任何断言；报告 / 复核用）：同一份合成现场 ⇒ 同一份文本。
    if (argc > 1 && argv[1] != nullptr && std::strcmp(argv[1], "--echo-sample") == 0) {
        const std::string sample = capture(sampleFaultDiag());
        std::fwrite(sample.data(), 1, sample.size(), stdout);
        return 0;
    }

    g_current_case = "formatter-fields-and-fault-mark";
    testFormatterFieldsAndMark();

    g_current_case = "pool-truncation";
    testPoolTruncation();

    g_current_case = "unavailable-reasons";
    testUnavailableReasons();

    g_current_case = "collector-committed-guard";
    testCollectorGuarded();

    return finish("fault-diag");
}
