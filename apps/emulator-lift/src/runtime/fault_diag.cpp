// emulator-lift · guest fault 追加现场（实现；口径与"为什么"见 `runtime/fault_diag.h`）
//
// ★ 本文件在**平台异常 / 信号上下文**里执行（`guestFault` 的钩子）⇒ 只许 `fprintf` + 读已提交页：
//   ⛔ 不构造 `std::string`、⛔ 不查 `.lst` / 注册表 / 加锁、⛔ 不改任何 guest 可见状态。
//   ★ 名字走 `readScriptNameAscii`（零分配）；⛔ 不走控制层 `resolveName`（它会分配）。
#include "runtime/fault_diag.h"

#include <cstdio>
#include <cstring>

#include "runtime/engine_marker.h"  // 帧记录 / 池槽的唯一布局常量 + 位置读数
#include "runtime/memory.h"         // GuestMemory::committed / rd32
#include "runtime/regs.h"           // GprIndex（kEsi / kEdx）
#include "runtime/x86.h"            // X86（cpu.r[]）

namespace lift {
namespace {

// ★ 线程级种子（`g_seed` / `noteHostFaultRegs` / `noteFaultDiagEa`）在 `fault_diag_seed.cpp`：
//   那份 TU 落在 `emulator-lift-core`（`memory.cpp` 要链它），本文件依赖 `engine_marker`
//   ⇒ 只能在 runtime。⛔ 不要在这里再定义一份 thread_local。

// 所有 fault 侧 guest 读的**唯一入口**：先 `committed()` 再 `rd32`。
// ⛔ 不许在别处裸解引用（fault 处理器里的二次 fault 会覆盖掉真正要看的现场）。
bool readU32(const GuestMemory& mem, std::uint64_t ea, std::uint32_t* out) {
    if (ea > 0xFFFFFFFFull - 3ull) return false;
    const std::uint32_t a = static_cast<std::uint32_t>(ea);
    if (!mem.committed(a, 4u)) return false;
    *out = mem.rd32(a);
    return true;
}

// 帧记录里 fault 诊断用到的三格（记录基址 = `engine_marker.h` 的 `kEngineFrameBase + 0x78*slot`）。
// ★ `+0x14` / `+0x2C` 与 `LOCAL_POOL_SLOTS.ptr` 的 count/base 逐字相同（`layout.mts`），不是新结论。
// <待核> `+0x60` = `[record+0x5D8F4]`（crash-forensics §3，`0x5D8F4 − 0x5D894`）：操作数个数
//        = `2*argc+1`。目前**只用于输出**（槽号推断直接看 `esi/8`），没有它也不影响其它行。
constexpr std::uint32_t kFramePoolCountOffset = 0x14u;
constexpr std::uint32_t kFramePoolBaseOffset = 0x2Cu;
constexpr std::uint32_t kFrameOperandCountOffset = 0x60u;

// 池扫描上界：crash-forensics 给的 `N=0..119`（120 格）。<待核>
constexpr std::uint32_t kMaxPoolSlots = 120u;

void collectPool(const GuestMemory& mem, const FaultDiagSeed& seed, std::uint64_t rec, FaultDiagPool* p) {
    std::uint32_t count = 0;
    std::uint32_t base = 0;
    if (!readU32(mem, rec + kFramePoolCountOffset, &count)) {
        p->why = "记录 +0x14（ptr 池计数）未提交";
        return;
    }
    if (!readU32(mem, rec + kFramePoolBaseOffset, &base)) {
        p->why = "记录 +0x2C（ptr 池基址）未提交";
        return;
    }
    p->count = count;
    if (base == 0) {
        p->why = "ptr 池基址为 0（记录字段未装载）";
        return;
    }
    p->base = base;
    if (!mem.committed(base, 4u)) {
        p->why = "ptr 池基址未提交";
        return;
    }
    // ★ 装载器 `sub_40ED40` 的 `memset(base, 0, 4*(count+1))` ⇒ 分配了 count+1 格。
    //   多扫一格最多多看到一个 0（不打印），但不会漏掉最大下标。
    if (count >= kMaxPoolSlots) {
        p->scanned = kMaxPoolSlots;
        p->clamped = true;
    } else {
        p->scanned = count + 1u;
    }
    p->available = true;
    for (std::uint32_t i = 0; i < p->scanned; ++i) {
        std::uint32_t v = 0;
        if (!readU32(mem, static_cast<std::uint64_t>(base) + 4ull * i, &v)) {
            ++p->uncommitted;
            continue;
        }
        if (v == 0) continue;
        ++p->nonzero_total;
        if (seed.fault_ea_known && v == seed.fault_ea) p->fault_value_found = true;
        if (p->shown < FaultDiagPool::kMaxRows) {
            p->rows[p->shown].index = i;
            p->rows[p->shown].value = v;
            ++p->shown;
        }
    }
    if (p->nonzero_total > p->shown) p->truncated = p->nonzero_total - p->shown;
}

// case 12 的槽号推断：`cpu.r[kEsi] = 8*arg`（派发块尾写回）；类型在 `pc+8*arg-4`，值在 `pc+8*arg`。
void inferLocalSlot(const GuestMemory& mem, const X86& cpu, const FaultDiagScript& s, FaultDiagSlotInfer* out) {
    out->esi = cpu.r[kEsi];
    out->edx = cpu.r[kEdx];
    if (!s.pc_available) {
        out->why = "PC 不可读（记录 +0x04）";
        return;
    }
    if (out->esi == 0u || (out->esi % 8u) != 0u || (out->esi / 8u) > 4u) {
        out->why = "esi 不是 8*arg 形态（块内快照可能已被改写）";
        return;
    }
    const std::uint32_t arg = out->esi / 8u;
    out->arg = arg;
    std::uint32_t type = 0;
    std::uint32_t value = 0;
    if (!readU32(mem, static_cast<std::uint64_t>(s.pc) + 8ull * arg - 4ull, &type) ||
        !readU32(mem, static_cast<std::uint64_t>(s.pc) + 8ull * arg, &value)) {
        out->why = "操作数 type/value 未提交";
        return;
    }
    out->type = type;
    out->value = value;
    if (type != 0x0Cu) {
        out->why = "该 arg 的操作数类型不是 0xC（local-ptr）";
        return;
    }
    out->available = true;
    out->slot = value;
}

void printEngine(std::FILE* out, std::uint32_t engine) {
    if (engine == 0) {
        std::fputs("engine=(未发布)", out);
        return;
    }
    std::fprintf(out, "engine=0x%08X", static_cast<unsigned>(engine));
}

}  // namespace

FaultDiag collectFaultDiag(const GuestMemory& mem, const X86& cpu) {
    FaultDiag d;
    d.seed = currentFaultDiagSeed();

    // ---- ① 身份：复用控制层 `sample` 的同一条读法（`MarkerSampler::sampleIdentity`，零分配）----
    //   ★ 用**本地**采样器（不读 `AotHost::control_marker_`）：fault 上下文不许改采样器状态
    //     / 触发它的一次性告警；`sampleIdentity` 只读 u32，没有分配。
    MarkerSampler probe;
    const MarkerSample identity = probe.sampleIdentity(mem);
    std::uint32_t engine = 0;
    const bool engine_ok = readU32(mem, kEngineSingletonGlobal, &engine) && engine != 0u;
    d.script.engine = engine_ok ? engine : 0u;
    if (!identity.valid || !engine_ok) {
        d.script.why = identity.valid ? "engine-singleton-unpublished（两次读之间消失）" : identity.why;
        d.pool.why = "帧槽未知（身份不可读）";
        d.slot.why = "帧槽未知（身份不可读）";
        return d;
    }
    d.script.identities_available = true;
    d.script.slot = identity.cur;
    d.script.script_id = identity.id;

    // ---- ② 名字（零分配 ASCII 直拷；与 `resolveName` 共用"id → 条目 EA"）----
    char name_buf[sizeof(d.script.name)] = {};
    const char* name_why = nullptr;
    if (readScriptNameAscii(mem, identity, name_buf, sizeof(name_buf), &name_why)) {
        std::memcpy(d.script.name, name_buf, sizeof(d.script.name));
        d.script.name_available = true;
    } else {
        d.script.name_why = name_why;
    }

    // ---- ③ 位置（唯一公式 `readScriptPositionAt`；⛔ 本文件不重写 pos 公式）----
    const ScriptPositionSample pos = readScriptPositionAt(mem, engine, identity.cur);
    d.script.pos_available = pos.valid;
    if (pos.valid) {
        d.script.pos = pos.pos;
        d.script.pos_dwords =
            (pos.pos >= kScriptHeaderLen) ? (pos.pos - kScriptHeaderLen) / 4u : 0u;
    } else {
        d.script.pos_why = pos.why;
    }

    // ---- ④ 记录基址 / PC / opcode ----
    const std::uint64_t rec = static_cast<std::uint64_t>(engine) + kEngineFrameBase +
                              static_cast<std::uint64_t>(kFrameStride) * identity.cur;
    d.script.record = static_cast<std::uint32_t>(rec);
    std::uint32_t pc = 0;
    if (readU32(mem, rec + kFramePcOffset, &pc)) {
        d.script.record_available = true;
        d.script.pc = pc;
        d.script.pc_available = true;
        std::uint32_t opcode = 0;
        if (readU32(mem, pc, &opcode)) {
            d.script.opcode = opcode;
            d.script.opcode_available = true;
        } else {
            d.script.opcode_why = "PC 指向未提交页";
        }
    } else {
        d.script.record_why = "记录 +0x04（PC）未提交";
    }
    // <待核> 操作数个数（`2*argc+1`；`+0x60`）：只作输出，读不到就明说，⛔ 不猜。
    std::uint32_t operand_count = 0;
    if (readU32(mem, rec + kFrameOperandCountOffset, &operand_count)) {
        d.script.operand_count = operand_count;
        d.script.operand_count_available = true;
    }

    // ---- ⑤ local-ptr 池 ----
    collectPool(mem, d.seed, rec, &d.pool);

    // ---- ⑥ 槽号推断（case 12 形状；`<待核>`）----
    inferLocalSlot(mem, cpu, d.script, &d.slot);

    return d;
}

void printFaultDiag(const FaultDiag& d, std::FILE* out) {
    if (out == nullptr) return;

    // ---- ① host 异常上下文 ----
    if (d.seed.host.available) {
        std::fprintf(out,
                     "  host ctx   : rip=%016llX rsp=%016llX rax=%016llX rbx=%016llX rcx=%016llX "
                     "rdx=%016llX rsi=%016llX rdi=%016llX rbp=%016llX\n",
                     static_cast<unsigned long long>(d.seed.host.rip),
                     static_cast<unsigned long long>(d.seed.host.rsp),
                     static_cast<unsigned long long>(d.seed.host.rax),
                     static_cast<unsigned long long>(d.seed.host.rbx),
                     static_cast<unsigned long long>(d.seed.host.rcx),
                     static_cast<unsigned long long>(d.seed.host.rdx),
                     static_cast<unsigned long long>(d.seed.host.rsi),
                     static_cast<unsigned long long>(d.seed.host.rdi),
                     static_cast<unsigned long long>(d.seed.host.rbp));
        std::fputs("               (host 寄存器；AOT 下可能正是 guest 的活寄存器，也可能被复用)\n", out);
    } else {
        std::fprintf(out, "  host ctx   : 不可用（%s）\n",
                     d.seed.host.why != nullptr ? d.seed.host.why : "未登记原因");
    }

    // ---- ② 脚本现场 ----
    if (!d.script.identities_available) {
        std::fprintf(out, "  script     : 不可用（%s）  ",
                     d.script.why != nullptr ? d.script.why : "未登记原因");
        printEngine(out, d.script.engine);
        std::fputc('\n', out);
    } else {
        std::fputs("  script     : ", out);
        if (d.script.name_available) {
            std::fprintf(out, "name=%s", d.script.name);
        } else {
            std::fprintf(out, "name=(不可用: %s)",
                         d.script.name_why != nullptr ? d.script.name_why : "未登记原因");
        }
        std::fprintf(out, "  id=0x%08X  slot=%u  ", static_cast<unsigned>(d.script.script_id),
                     static_cast<unsigned>(d.script.slot));
        if (d.script.pos_available) {
            std::fprintf(out, "pos=0x%08X (dword 0x%08X)  ",
                         static_cast<unsigned>(d.script.pos),
                         static_cast<unsigned>(d.script.pos_dwords));
        } else {
            std::fprintf(out, "pos=(不可用: %s)  ",
                         d.script.pos_why != nullptr ? d.script.pos_why : "未登记原因");
        }
        printEngine(out, d.script.engine);
        std::fputc('\n', out);

        // ---- ③ 记录 / PC / opcode ----
        std::fprintf(out, "  frame rec  : 0x%08X  (engine+0x5D894+0x78*%u)  ",
                     static_cast<unsigned>(d.script.record),
                     static_cast<unsigned>(d.script.slot));
        if (d.script.pc_available) {
            std::fprintf(out, "pc=0x%08X  ", static_cast<unsigned>(d.script.pc));
            if (d.script.opcode_available) {
                std::fprintf(out, "opcode=0x%08X", static_cast<unsigned>(d.script.opcode));
            } else {
                std::fprintf(out, "opcode=(不可用: %s)",
                             d.script.opcode_why != nullptr ? d.script.opcode_why : "未登记原因");
            }
        } else {
            std::fprintf(out, "pc=(不可用: %s)",
                         d.script.record_why != nullptr ? d.script.record_why : "未登记原因");
        }
        if (d.script.operand_count_available) {
            const std::uint32_t len = d.script.operand_count;
            std::fprintf(out, "  len=%u", static_cast<unsigned>(len));
            if (len >= 1u) {
                std::fprintf(out, " (argc=%u)", static_cast<unsigned>((len - 1u) / 2u));
            }
            std::fputs("；<待核>", out);
        }
        std::fputc('\n', out);
    }

    // ---- ④ local-ptr 池 ----
    if (!d.pool.available) {
        std::fprintf(out, "  local pool : 不可用（%s）\n",
                     d.pool.why != nullptr ? d.pool.why : "未登记原因");
    } else {
        std::fprintf(out,
                     "  local pool : base=0x%08X  count=%u  stride=%u  "
                     "(record+0x2C / +0x14；<待核>)  scanned=%u\n",
                     static_cast<unsigned>(d.pool.base), static_cast<unsigned>(d.pool.count),
                     static_cast<unsigned>(d.pool.stride), static_cast<unsigned>(d.pool.scanned));
        for (std::uint32_t i = 0; i < d.pool.shown && i < FaultDiagPool::kMaxRows; ++i) {
            char label[16] = {};
            std::snprintf(label, sizeof(label), "pool[%u]", static_cast<unsigned>(d.pool.rows[i].index));
            const bool is_fault = d.seed.fault_ea_known && d.pool.rows[i].value == d.seed.fault_ea;
            std::fprintf(out, "  %-11s: 0x%08X%s\n", label,
                         static_cast<unsigned>(d.pool.rows[i].value), is_fault ? "  <- fault" : "");
        }
        if (d.pool.clamped) {
            std::fprintf(out, "  pool note  : count=%u 超过上限 ⇒ 按 %u 格扫（<待核>）\n",
                         static_cast<unsigned>(d.pool.count), static_cast<unsigned>(kMaxPoolSlots));
        }
        if (d.pool.uncommitted != 0u) {
            std::fprintf(out, "  pool note  : %u 格未提交（已跳过，⛔ 未硬读）\n",
                         static_cast<unsigned>(d.pool.uncommitted));
        }
        if (d.pool.truncated != 0u) {
            std::fprintf(out, "  pool note  : 还有 %u 项非零（>%u 行截断）\n",
                         static_cast<unsigned>(d.pool.truncated),
                         static_cast<unsigned>(FaultDiagPool::kMaxRows));
        }
        if (d.pool.nonzero_total == 0u && d.pool.uncommitted == 0u) {
            std::fputs("  pool note  : 扫到的格全为 0（⛔ 不是\"没有池\"）\n", out);
        }
        if (d.seed.fault_ea_known && !d.pool.fault_value_found) {
            std::fprintf(out,
                         "  pool note  : 池里没有等于 fault_ea(0x%08X) 的值（可能不在本帧 / 下标越界 / "
                         "候选 B）\n",
                         static_cast<unsigned>(d.seed.fault_ea));
        }
    }

    // ---- ⑤ 槽号推断（单独一行；`<待核>`）----
    if (d.slot.available) {
        std::fprintf(out,
                     "  slot infer : %u  (esi=0x%08X ⇒ arg=%u；[pc+8*arg-4]=0x%08X (type=0xC)，"
                     "[pc+8*arg]=0x%08X；<待核>)\n",
                     static_cast<unsigned>(d.slot.slot), static_cast<unsigned>(d.slot.esi),
                     static_cast<unsigned>(d.slot.arg), static_cast<unsigned>(d.slot.type),
                     static_cast<unsigned>(d.slot.value));
    } else {
        std::fprintf(out, "  slot infer : 不可用（%s）  esi=0x%08X edx=0x%08X；<待核>\n",
                     d.slot.why != nullptr ? d.slot.why : "未登记原因",
                     static_cast<unsigned>(d.slot.esi), static_cast<unsigned>(d.slot.edx));
    }
}

void printFaultDiagAtFault(const GuestMemory& mem, const X86& cpu, std::FILE* out) {
    const FaultDiag diag = collectFaultDiag(mem, cpu);
    printFaultDiag(diag, out);
}

}  // namespace lift
