// emulator-lift · 机制夹具（B1：动态导出转发 / COM 对象 vtable / refcount）
//
// ★ 判据（plan §5 B1 / §6 P0 的 G1·G2）：
//   ① `ShimRegistry::addRuntime` 拿到的是桩页里的**唯一**地址（第二条不重复、同名幂等、耗尽即失败）；
//   ② COM 对象：vtable 槽里的桩 EA 真的能把 `this` + 参数送到方法 shim，EAX 是返回值；
//      未填的槽是 **loud trap**（不是静默返回 0）；`release` 到 0 后对象不再可用且 guest 堆归还；
//   ③ `GetProcAddress` 走**通用路径**：句柄 → 模块 key → shim 注册表 → 返回 thunk，按那个 thunk
//      能真的调到运行期登记的导出；找不到 = 127、句柄不认得 = 126（两条日志分开）。
//
// ★ 为什么这些用例放在 bare 夹具上：它们测的是**机制**，不需要游戏 / PE。
//   真链路上 `Machine::prepare()` 的 `bind()` 会给 ShimRegistry 桩页；bare 夹具没有 bind，
//   所以显式 `configureStubPage()` 给一页（`hPrepare` 用的 `GuestLayout::shim_page` 是 0x7FFE1000，这里用 0x7FF80000 分开）。
//
// ★ **执行面（2B-D，2026-12-10）**：解释器退役 ⇒ 这里不再生成 / 执行 guest 字节（没有块缓存、没有 run）。
//   旧判据的**执行面**逐条换成直调：
//     · "guest `call [eax+off]` 真的把 this + 参数送到方法 shim" ⇒ **读 vtable 槽 → 按桩 EA 直调**
//       （`method()`；⛔ 不生成机器码）；
//     · "GetProcAddress 的返回值 `call eax` 能调到运行期导出" ⇒ `invokeStub(thunk, …)`；
//     · 旧的 `RunResult` / `StopReason`（run loop 的产物）⇒ `X86::running` / `X86::stop_kind` /
//       `stop_why`（同一份置位点写的字段）。
//   ⚠ **删掉的两个 case**（都是 run loop 自己的语义，不是 shim 语义）：
//     · `stop-kind-reset-per-run`：`Machine::run` 每轮开头重置 `stop_kind`；
//     · `exit-code-for-run`：`RunResult` / `exitCodeForRun` / `stopReasonName` 全在
//       `interp/machine.h`（批次 4 删）；AOT 侧等价物 `aotStopOk` 会拉进生成派发表，
//       本组不为一条映射级断言造那棵树。⇒ 缺口登记在交付报告。
//
// ★ 本文件也顺带钉住 AGERC 的**新口径**（2026-11-04：真实 guest 模块；没有镜像 ⇒ 装不上）。
//   "有镜像 ⇒ 同一 base / thunk / _GetInstance=base" 由 tests/agerc_module.cpp 覆盖。
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "core/com.h"
#include "core/handles.h"
#include "core/log.h"
#include "fake_x86.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kStubPage = 0x7FF80000u; // bare 夹具的桩页（⛔ 与 GuestLayout::shim_page 分开）
constexpr std::uint32_t kStubSlots = 0x1000u;
// 页外桩 EA（**夹具直写 `ShimDef::stub_ea` 的形态**；地址取自 `tests/fixture.h` 的 `kStubBase`，
// 与上面 `kStubPage = 0x7FF80000` 不是同一页）⇒ COM 的按槽数组必然取不到，必须回落 `methods_.find`。
constexpr std::uint32_t kOutOfPageStub = 0x7FFE2000u;
constexpr std::uint32_t kFixtureHeap = 0x00100000u; // 1 MiB 足够，别为夹具 commit 128 MiB

// ---- stderr **tee**（"默认日志级别看得见"的判据用；形态照 `tests/dsound.cpp`）----
// ★ 为什么是 tee 而不是"最后一次性读出来"：本夹具的其他用例会故意走到 loud trap / abort，
//   只捕获不回显的话，一旦中途停住现场就全丢了。`pump()` 把新增的一段同时写进内存 log 与真 stderr。
#ifdef _WIN32
using FdT = int;
int dupFd(int fd) { return _dup(fd); }
int dup2Fd(int src, int dst) { return _dup2(src, dst); }
int filenoOf(std::FILE* f) { return _fileno(f); }
void closeFd(int fd) { _close(fd); }
int readFd(int fd, void* buf, unsigned n) { return _read(fd, buf, n); }
int writeFd(int fd, const void* buf, unsigned n) { return _write(fd, buf, n); }
#else
using FdT = int;
int dupFd(int fd) { return ::dup(fd); }
int dup2Fd(int src, int dst) { return ::dup2(src, dst); }
int filenoOf(std::FILE* f) { return ::fileno(f); }
void closeFd(int fd) { ::close(fd); }
int readFd(int fd, void* buf, unsigned n) { return static_cast<int>(::read(fd, buf, n)); }
int writeFd(int fd, const void* buf, unsigned n) { return static_cast<int>(::write(fd, buf, n)); }
#endif

struct StderrTee {
    std::FILE* tmp = nullptr;
    FdT saved = -1;
    bool active = false;
    std::size_t moved = 0;  // 已经从 tmp 搬走多少字节
    std::string log;

    bool begin() {
        tmp = std::tmpfile();
        if (!tmp) return false;
        std::fflush(stderr);
        saved = static_cast<FdT>(dupFd(2));
        if (saved < 0) return false;
        if (dup2Fd(filenoOf(tmp), 2) < 0) return false;
        active = true;
        return true;
    }

    void pump() {
        if (!active || !tmp) return;
        std::fflush(stderr);
        std::fseek(tmp, 0, SEEK_END);
        const long size = std::ftell(tmp);
        if (size < 0) return;
        const std::size_t total = static_cast<std::size_t>(size);
        if (total <= moved) return;
        std::fseek(tmp, static_cast<long>(moved), SEEK_SET);
        std::vector<char> chunk(total - moved);
        const std::size_t got = std::fread(chunk.data(), 1, chunk.size(), tmp);
        if (got == 0) return;
        log.append(chunk.data(), got);
        if (saved >= 0) {
            std::size_t off = 0;
            while (off < got) {
                const int n = writeFd(saved, chunk.data() + off, static_cast<unsigned>(got - off));
                if (n <= 0) break;
                off += static_cast<std::size_t>(n);
            }
        }
        moved += got;
    }

    std::string finish() {
        if (!active) return log;
        pump();
        dup2Fd(saved, 2);
        closeFd(saved);
        saved = -1;
        active = false;
        if (tmp) {
            std::fclose(tmp);
            tmp = nullptr;
        }
        return log;
    }
};

bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

// 一次直调（旧 `run` 的逐句等价物）：
//   · 先把"一轮 run 的起点"补上（`running=true` / `stop_kind=None`）—— 本夹具没有 run loop，
//     这两个字段不会被产品代码重置；照 `tests/d3dx9_load_surface.cpp` 同一条口径由调用点重置，
//     返回后由调用方用 `!cpu.running` / `cpu.stop_kind` / `stop_why` 判"响亮停"；
//   · 再按**桩 EA** 直调（`BareFixture::invokeEa` = `byStubEa` + `invokeById`，⛔ 不写块缓存）；
//   · ★ 复审 F6（夹具的**防假绿**，不是产品判据）：夹具侧失败（桩 EA 没登记 / stdcall argc 不符 /
//     def id 不存在）只会置 `ok=false` 并返回 0 ⇒ 若某步**期望正好是 0** 就会静默通过。下面三条
//     直调口统一 `LIFT_CHECK(m.ok)`。⚠ 负向用例不受影响：它们期望的是 **shim 返回值**
//     （0 / 126 / 127 / trap），那些路径 `ok` 仍为 true。`ok` 是粘性的 ⇒ 一次夹具失败会重复报。
std::uint32_t invokeStub(lift_fixture::Bare& m, std::uint32_t stub_ea,
                         std::initializer_list<std::uint32_t> args) {
    m.cpu.running = true;
    m.cpu.stop_kind = lift::HostStopKind::None;
    const std::uint32_t ret = m.invokeEa(stub_ea, args);
    LIFT_CHECK(m.ok);
    return ret;
}

// guest 的 `mov eax,[vtbl]; push args…; push this; call [eax+off]` 的直调等价物：
// **读槽拿桩 EA**（⛔ 不按名字猜、⛔ 不生成机器码），参数 = `this` + args（源码顺序）。
std::uint32_t method(lift_fixture::Bare& m, std::uint32_t obj, std::uint32_t offset,
                     std::initializer_list<std::uint32_t> args) {
    const std::uint32_t vtbl = m.mem.rd32(obj);
    const std::uint32_t slot = m.mem.rd32(vtbl + offset);
    std::vector<std::uint32_t> all;
    all.push_back(obj);
    for (const std::uint32_t a : args) all.push_back(a);
    m.cpu.running = true;
    m.cpu.stop_kind = lift::HostStopKind::None;
    const std::uint32_t ret = m.invokeEaV(slot, all);
    LIFT_CHECK(m.ok);
    return ret;
}

// 同一条槽、但**跳过 stdcall argc 校验**：只给"未实现的 COM 槽"（`comUnsupported`）用
// （`registerSlot` 对这种槽登记 `argc = 0`：trap 之后机器就停，栈不需要平衡）。
std::uint32_t methodTrap(lift_fixture::Bare& m, std::uint32_t obj, std::uint32_t offset,
                         std::initializer_list<std::uint32_t> args) {
    const std::uint32_t vtbl = m.mem.rd32(obj);
    const std::uint32_t slot = m.mem.rd32(vtbl + offset);
    std::vector<std::uint32_t> all;
    all.push_back(obj);
    for (const std::uint32_t a : args) all.push_back(a);
    m.cpu.running = true;
    m.cpu.stop_kind = lift::HostStopKind::None;
    const std::uint32_t ret = m.invokeEaUnguarded(
        slot, std::initializer_list<std::uint32_t>(all.data(), all.data() + all.size()));
    LIFT_CHECK(m.ok);
    return ret;
}

// ---------------------------------------------------------------------------------------
// ① addRuntime：唯一地址 / 幂等 / 耗尽
// ---------------------------------------------------------------------------------------
void shimPing(lift::X86&, lift::ShimCall& call) {
    call.result = 0xABCD0001u;
}
void shimPong(lift::X86&, lift::ShimCall& call) {
    call.result = 0xABCD0002u;
}
// ---------------------------------------------------------------------------------------
// ② COM 对象：方法调用 / 参数顺序 / 未填槽 loud trap / refcount
// ---------------------------------------------------------------------------------------
std::uint32_t g_com_this = 0;
std::uint32_t g_com_arg0 = 0;
std::uint32_t g_com_arg1 = 0;
int g_get_value_calls = 0;
int g_add_calls = 0;

void shimGetValue(lift::X86&, lift::ShimCall& call) {
    ++g_get_value_calls;
    g_com_this = call.u32(0);  // ★ COM 的 this 是第 0 个栈参数
    call.result = 0x1111u;
}

void shimAdd(lift::X86&, lift::ShimCall& call) {
    ++g_add_calls;
    g_com_this = call.u32(0);
    g_com_arg0 = call.u32(1);
    g_com_arg1 = call.u32(2);
    call.result = g_com_arg0 + g_com_arg1;
}

// ---------------------------------------------------------------------------------------
// ③ 运行期导出（模拟 ddraw!DirectDrawCreate）
// ---------------------------------------------------------------------------------------
std::uint32_t g_ddraw_guid = 0;
int g_ddraw_calls = 0;

void shimDirectDrawCreate(lift::X86&, lift::ShimCall& call) {
    ++g_ddraw_calls;
    g_ddraw_guid = call.u32(0);  // lpGUID
    call.result = 0x88760000u;   // 假 HRESULT（非 0 ⇒ 调用方会走失败分支，但这里只看它被调到）
}

}  // namespace

int main() {
    using namespace lift_test;

    // =====================================================================================
    // ① addRuntime：每个条目一条**唯一**地址；同名幂等；槽位耗尽返回 nullptr
    // =====================================================================================
    {
        g_current_case = "addRuntime-unique-stub";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        m.shims.configureStubPage(kStubPage, kStubSlots);
        LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), 0u);
        LIFT_CHECK_EQ_U32(m.shims.stubPage(), kStubPage);

        lift::ShimDef* a = m.shims.addRuntime("test", "Ping", lift::Conv::Stdcall, 0, &shimPing);
        LIFT_CHECK(a != nullptr);
        // ⚠ 之后再加 def 会让这个指针可能失效（defs_ 是 vector）⇒ 先把要断言的都取成局部值
        const std::uint32_t ea_a = a ? a->stub_ea : 0;
        const std::uint32_t id_a = a ? a->id : 0;
        if (a) {
            LIFT_CHECK_NE_U32(a->stub_ea, 0u);
            LIFT_CHECK_EQ_U32(a->stub_ea, kStubPage);  // 第一个空闲槽 = 槽 0
            LIFT_CHECK(a->declared);                   // host 侧显式登记过
            LIFT_CHECK(!a->imported);                  // IAT 里没有它
            LIFT_CHECK(a->reason == nullptr);           // 不是"未实现的导入"
            LIFT_CHECK(a->fn == &shimPing);
            LIFT_CHECK(a->module == "test" && a->name == "Ping");
        }
        LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), 1u);
        // byStubEa 能反查回来（dispatcher 走的就是这条）
        const lift::ShimDef* found = m.shims.byStubEa(ea_a);
        LIFT_CHECK(found != nullptr);
        if (found) {
            LIFT_CHECK(found->name == "Ping");
            LIFT_CHECK_EQ_U32(found->id, id_a);
        }
        LIFT_CHECK(m.shims.byId(id_a) != nullptr);

        // 第二条：EA 不重复（桩页按 4 字节步进）
        lift::ShimDef* b = m.shims.addRuntime("test", "Pong", lift::Conv::Stdcall, 1, &shimPong);
        LIFT_CHECK(b != nullptr);
        if (b) {
            LIFT_CHECK_NE_U32(b->stub_ea, ea_a);
            LIFT_CHECK_EQ_U32(b->stub_ea, ea_a + 4u);
        }
        LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), 2u);

        // 幂等：同名再登记 ⇒ 同一个 stub（⛔ 不覆盖已有 EA、不占新槽）
        lift::ShimDef* again = m.shims.addRuntime("test", "Ping", lift::Conv::Stdcall, 0, &shimPing);
        LIFT_CHECK(again != nullptr);
        if (again) LIFT_CHECK_EQ_U32(again->stub_ea, ea_a);
        LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), 2u);
        // 模块名 / 方法名归一化：`TEST!ping` 也查得到
        LIFT_CHECK(m.shims.find("TEST", "ping") != nullptr);
        LIFT_CHECK(m.shims.find("test", "nope") == nullptr);
        // 运行期 def 不该出现在"导入表里有、但没实现"的缺口清单里
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.shims.importedButUnimplemented().size()), 0u);

        // 槽位耗尽：返回 nullptr，⛔ 不覆盖已发的 EA
        lift::ShimRegistry tiny;
        tiny.configureStubPage(0x7FF90000u, 2u);
        // ⚠ addRuntime 返回的指针会被下一次 addRuntime 作废（defs_ 是 vector）⇒ 立刻取 EA
        lift::ShimDef* t1 = tiny.addRuntime("test", "A", lift::Conv::Stdcall, 0, &shimPing);
        const std::uint32_t t1_ea = t1 ? t1->stub_ea : 0;
        lift::ShimDef* t2 = tiny.addRuntime("test", "B", lift::Conv::Stdcall, 0, &shimPing);
        const std::uint32_t t2_ea = t2 ? t2->stub_ea : 0;
        LIFT_CHECK(t1 != nullptr && t2 != nullptr);
        LIFT_CHECK_EQ_U32(t1_ea, 0x7FF90000u);
        LIFT_CHECK_EQ_U32(t2_ea, 0x7FF90004u);
        LIFT_CHECK(tiny.addRuntime("test", "C", lift::Conv::Stdcall, 0, &shimPing) == nullptr);
        // 耗尽之后再失败，也不许动别人已占的地址
        const lift::ShimDef* still_a = tiny.byStubEa(t1_ea);
        LIFT_CHECK(still_a != nullptr);
        if (still_a) LIFT_CHECK(still_a->name == "A");
        LIFT_CHECK(tiny.byStubEa(0x7FF90008u) == nullptr);  // 第三个槽从没发出去

        // 没有桩页（bind 没跑过、也没 configureStubPage）⇒ 响亮失败，不发地址
        lift::ShimRegistry no_page;
        LIFT_CHECK(no_page.addRuntime("test", "A", lift::Conv::Stdcall, 0, &shimPing) == nullptr);
        LIFT_CHECK_EQ_U32(no_page.nextStubSlot(), 0u);
    }

    // =====================================================================================
    // ② COM 对象：vtable / this / 参数顺序 / 未填槽 loud trap / refcount / 释放
    // =====================================================================================
    {
        g_current_case = "com-object-vtable";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        lift::ComRegistry com;
        LIFT_CHECK(m.initHeap(kFixtureHeap));
        m.shims.configureStubPage(kStubPage, kStubSlots);
        // ★ 装配点：x86.h 里是 `X86::com`（不是 ShimState::com）；主代理会指向本用例持有的实例
        m.cpu.com = &com;

        const std::uint32_t heap_before = m.heap.bytesInUse();
        const std::vector<lift::ComMethod> methods = {
            {0u, "GetValue", lift::Conv::Stdcall, 0, &shimGetValue},
            {8u, "Add", lift::Conv::Stdcall, 2, &shimAdd},
            // ⚠ +4 故意不填 ⇒ 应该是 loud trap（见下面的 "com-unsupported-slot-traps"）
        };
        const std::uint32_t obj = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_NE_U32(obj, 0u);
        LIFT_CHECK(com.find(obj));
        LIFT_CHECK_EQ_U32(com.refCount(obj), 1u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 1u);
        LIFT_CHECK(m.heap.bytesInUse() > heap_before);  // 对象 + vtable 都在 guest 堆上

        // 布局：obj+0 = vtable EA，obj+4 = refcount
        const std::uint32_t vtbl = m.mem.rd32(obj);
        LIFT_CHECK_NE_U32(vtbl, 0u);
        LIFT_CHECK_EQ_U32(vtbl, com.vtableOf(obj));
        LIFT_CHECK_EQ_U32(m.mem.rd32(obj + 4), 1u);
        LIFT_CHECK(com.ifaceOf(obj) != nullptr);
        if (const char* face = com.ifaceOf(obj)) LIFT_CHECK(std::string(face) == "ITest");

        // 方法槽 = 桩页里的唯一地址；+4 是未填槽（也是唯一地址，指向 loud trap）
        const std::uint32_t get_ea = m.mem.rd32(vtbl + 0u);
        const std::uint32_t hole_ea = m.mem.rd32(vtbl + 4u);
        const std::uint32_t add_ea = m.mem.rd32(vtbl + 8u);
        LIFT_CHECK_NE_U32(get_ea, 0u);
        LIFT_CHECK_NE_U32(hole_ea, 0u);
        LIFT_CHECK_NE_U32(add_ea, 0u);
        LIFT_CHECK(get_ea != add_ea && get_ea != hole_ea && hole_ea != add_ea);
        LIFT_CHECK(m.shims.byStubEa(get_ea) != nullptr);
        LIFT_CHECK(m.shims.byStubEa(add_ea) != nullptr);
        LIFT_CHECK(m.shims.byStubEa(hole_ea) != nullptr);
        // 注册名：`com!<iface>::<method>` / `com!<iface>::unsupported+0xNN`
        if (const lift::ShimDef* d = m.shims.byStubEa(get_ea)) {
            LIFT_CHECK(d->module == "com");
            LIFT_CHECK(d->name == "ITest::GetValue");
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(d->argc), 1u);  // 0 参数 + this
        }
        if (const lift::ShimDef* d = m.shims.byStubEa(add_ea)) {
            LIFT_CHECK(d->name == "ITest::Add");
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(d->argc), 3u);  // 2 参数 + this
        }
        if (const lift::ShimDef* d = m.shims.byStubEa(hole_ea)) {
            LIFT_CHECK(d->name == "ITest::unsupported+0x4");
            LIFT_CHECK(d->fn != nullptr);  // 它也有一条**会响**的 thunk（不是"不存在"）
        }

        // ---- 直调槽 +0：`mov eax,[vtbl]; push this; call [eax+0]` 的等价物（读槽 → 桩 EA → 直调）----
        // ★ stdcall 收口：参数（含 this）被被调方弹掉 ⇒ esp 回到夹具基线（`stack_top - 4`，哨兵那一格）。
        const std::uint32_t esp_baseline = m.layout.stack_top - 4u;
        LIFT_CHECK_EQ_U32(method(m, obj, 0u, {}), 0x1111u);
        LIFT_CHECK_EQ_U32(g_get_value_calls, 1);
        LIFT_CHECK_EQ_U32(g_com_this, obj);  // ★ 方法 shim 收到的是对象自己的 EA
        LIFT_CHECK_EQ_U32(m.cpu.eax(), 0x1111u);
        LIFT_CHECK_EQ_U32(m.cpu.esp(), esp_baseline);

        // ---- 直调槽 +8：Add(this, 1, 2)（参数源码顺序 = [esp+4]=this / [esp+8]=arg0 / [esp+C]=arg1）----
        LIFT_CHECK_EQ_U32(method(m, obj, 8u, {1u, 2u}), 3u);
        LIFT_CHECK_EQ_U32(g_add_calls, 1);
        LIFT_CHECK_EQ_U32(g_com_this, obj);
        LIFT_CHECK_EQ_U32(g_com_arg0, 1u);
        LIFT_CHECK_EQ_U32(g_com_arg1, 2u);
        LIFT_CHECK_EQ_U32(m.cpu.eax(), 3u);
        LIFT_CHECK_EQ_U32(m.cpu.esp(), esp_baseline);

        // ---- 未填的 +4 槽：loud trap（⛔ 不是"静默返回 0"）----
        g_current_case = "com-unsupported-slot-traps";
        const std::uint32_t traps_before = m.cpu.shim.unimplemented_calls;
        LIFT_CHECK_EQ_U32(methodTrap(m, obj, 4u, {}), 0u);
        // ★ 已注册的槽（thunk 的 fn 就是 comUnsupported）⇒ **非正常结局**：`Trap`（非 ok）。
        //   本单之前这里落 `Stopped`(ok) ⇒ 进程 exit 0，正是要消掉的缝。
        //   ★ 判据的执行面：解释器退役后 run loop 不再存在 ⇒ 直接读**置位点写的同一份字段**
        //     （`comUnsupported` 自己写 running / stop_why / stop_kind）+ 产品侧的停因映射。
        LIFT_CHECK(!m.cpu.running);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(m.cpu.stop_kind),
                          static_cast<std::uint32_t>(lift::HostStopKind::Trap));
        LIFT_CHECK_EQ_U32(m.cpu.shim.unimplemented_calls, traps_before + 1u);
        LIFT_CHECK(m.cpu.stop_why != nullptr);

        // ---- refcount：addRef / release / 到 0 释放 ----
        g_current_case = "com-refcount-release";
        LIFT_CHECK(com.addRef(m.cpu, obj));
        LIFT_CHECK_EQ_U32(com.refCount(obj), 2u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(obj + 4), 2u);  // guest 可见的副本同步
        LIFT_CHECK(com.release(m.cpu, obj));
        LIFT_CHECK(com.find(obj));                     // 还没到 0
        LIFT_CHECK_EQ_U32(com.refCount(obj), 1u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(obj + 4), 1u);
        LIFT_CHECK(com.release(m.cpu, obj));          // 到 0 ⇒ 释放 vtable + 对象
        LIFT_CHECK(!com.find(obj));
        LIFT_CHECK_EQ_U32(com.refCount(obj), 0u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
        LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);  // guest 堆归还（vtable + 对象）
        LIFT_CHECK_EQ_U32(m.mem.rd32(obj), 0u);               // 对象头被抹掉（残留指针看得出"不是对象"）
        // 重复 release / 未知对象 / addRef 未知对象 ⇒ false（⛔ 不静默），且不再动堆
        LIFT_CHECK(!com.release(m.cpu, obj));
        LIFT_CHECK(!com.addRef(m.cpu, obj));
        LIFT_CHECK(!com.release(m.cpu, 0x1234u));
        LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);

        // ---- 同一 iface 的第二个对象：复用同一批 stub（⛔ 不占新槽、不串线）----
        g_current_case = "com-second-object-reuses-stubs";
        const std::uint32_t slots_before = m.shims.nextStubSlot();
        const std::uint32_t obj2 = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_NE_U32(obj2, 0u);
        // ⚠ 地址可能与 obj 相同：guest 堆是首次适配，刚释放的块会被复用（确定性，不是 bug）
        const std::uint32_t vtbl2 = m.mem.rd32(obj2);
        LIFT_CHECK_NE_U32(vtbl2, 0u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(vtbl2 + 0u), get_ea);
        LIFT_CHECK_EQ_U32(m.mem.rd32(vtbl2 + 8u), add_ea);
        LIFT_CHECK_EQ_U32(m.mem.rd32(vtbl2 + 4u), hole_ea);
        LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), slots_before);  // 没有新占槽
        LIFT_CHECK_EQ_U32(com.refCount(obj2), 1u);
        LIFT_CHECK(com.release(m.cpu, obj2));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
        LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);

        // ---- 对象表代际：EA 被复用后，**陈旧持有者**的释放不许动新对象 ----
        //   （REQ-01M6X4NFHCW1Y6YDJ4DYFA92PS）guest 堆是首次适配 ⇒ `create A → release A → create B`
        //   之后 B **一定**拿到 A 的 EA（同一个 8 B 对象块 + 同一个 vtable 块，见上面那条 ⚠）。
        //   Release shim 只拿得到 `this` 这个 EA ⇒ guest 路径**不可校验**（那是 guest 自己的
        //   use-after-release，真机同样 UB）；宿主侧缓存必须自己带代际。
        g_current_case = "com-generation-stale-holder";
        const std::uint32_t gen_obj_a = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_NE_U32(gen_obj_a, 0u);
        const std::uint32_t gen_a = com.generationOf(gen_obj_a);
        LIFT_CHECK_NE_U32(gen_a, 0u);  // 代际非 0（0 保留给"没有代际"）
        LIFT_CHECK(com.release(m.cpu, gen_obj_a));  // 到 0 ⇒ 删表 + 归还 guest 堆
        LIFT_CHECK(!com.find(gen_obj_a));
        LIFT_CHECK_EQ_U32(com.generationOf(gen_obj_a), 0u);  // 表里没有 ⇒ 0（不是"记住旧代际"）

        const std::uint32_t gen_obj_b = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_NE_U32(gen_obj_b, 0u);
        // ★ 前提必须**硬断言**：否则下面的 releaseIf 会因为"表里没这个 EA"而返回 false，
        //   代际校验被短路也照样绿（恒真守卫）。★ 前提红了 ⇒ 先按 `runtime/heap.cpp` 的分配策略
        //   重造夹具，⛔ 不是删断言。
        LIFT_CHECK_EQ_U32(gen_obj_b, gen_obj_a);  // EA 被复用（判据本身）
        const std::uint32_t gen_b = com.generationOf(gen_obj_b);
        LIFT_CHECK_NE_U32(gen_b, 0u);
        LIFT_CHECK_NE_U32(gen_b, gen_a);  // 同一个 EA、**不同的代际**

        // ① 陈旧持有者按 (EA, 旧代际) 释放 ⇒ 拒绝，且新对象一个引用都不掉
        LIFT_CHECK(!com.releaseIf(m.cpu, gen_obj_b, gen_a));
        LIFT_CHECK(com.find(gen_obj_b));
        LIFT_CHECK_EQ_U32(com.refCount(gen_obj_b), 1u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(gen_obj_b + 4), 1u);  // guest 可见的镜像也没被动
        LIFT_CHECK_EQ_U32(com.ifaceOf(gen_obj_b) != nullptr ? 1u : 0u, 1u);
        // ② 代际对得上 ⇒ 真的减（校验不是"永远拒绝"）
        LIFT_CHECK(com.releaseIf(m.cpu, gen_obj_b, gen_b));
        LIFT_CHECK(!com.find(gen_obj_b));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
        LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);

        // ③ `owner`（宿主表里唯一**不持引用**的 EA 缓存）把"建它时的父代际"一起固化
        const std::uint32_t gen_parent = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_NE_U32(gen_parent, 0u);
        const std::uint32_t gen_child = com.createObject(m.cpu, "ITest", methods, /*user=*/0u,
                                                         /*on_zero=*/nullptr, /*owner=*/gen_parent);
        LIFT_CHECK_NE_U32(gen_child, 0u);
        LIFT_CHECK_EQ_U32(com.ownerOf(gen_child), gen_parent);
        LIFT_CHECK_EQ_U32(com.ownerGenerationOf(gen_child), com.generationOf(gen_parent));
        LIFT_CHECK_NE_U32(com.ownerGenerationOf(gen_child), 0u);
        LIFT_CHECK_EQ_U32(com.ownerGenerationOf(gen_parent), 0u);  // 没有 owner ⇒ 0（不编一个）
        // 父对象被复用后，子对象固化的代际**仍然指向建它时那个**（这正是 releaseIf 的判据）
        const std::uint32_t gen_parent_gen = com.generationOf(gen_parent);
        LIFT_CHECK(com.release(m.cpu, gen_child));
        LIFT_CHECK(com.find(gen_parent));  // 释放子对象**不**释放 owner（不是所有权转移）
        LIFT_CHECK(com.release(m.cpu, gen_parent));
        const std::uint32_t gen_parent2 = com.createObject(m.cpu, "ITest", methods);
        LIFT_CHECK_EQ_U32(gen_parent2, gen_parent);       // 同 EA
        LIFT_CHECK_NE_U32(com.generationOf(gen_parent2), gen_parent_gen);  // 不同代际
        LIFT_CHECK(com.release(m.cpu, gen_parent2));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
        LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);

        // ---- C1：每 (iface, methods) 一份槽计划缓存（命中路径也是**逐槽同一个 stub**）----
        //   ★ 为什么要有这一条：命中路径是**新增的第二条建对象路径**。"命中"只许省重复计算；
        //     vtable 的每个槽必须仍与慢路径逐个相同 —— 写错槽 = guest 调用串到别的方法上
        //     （静默行为错，不崩、不黑屏），与 `registerSlot` 的冲突校验要防的是同一类。
        //   ★ 前序用例已经让这张表进过 plan ⇒ 这里两个对象都走命中路径。
        g_current_case = "com-slot-plan-hit-and-conflict";
        {
            const std::uint32_t slots_before_plan = m.shims.nextStubSlot();
            const std::uint32_t plan_obj_a = com.createObject(m.cpu, "ITest", methods);
            const std::uint32_t plan_obj_b = com.createObject(m.cpu, "ITest", methods);
            LIFT_CHECK_NE_U32(plan_obj_a, 0u);
            LIFT_CHECK_NE_U32(plan_obj_b, 0u);
            LIFT_CHECK_NE_U32(plan_obj_a, plan_obj_b);                      // 两个对象同时在表里
            LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), slots_before_plan);  // 命中不新占桩号
            const std::uint32_t plan_vt_a = m.mem.rd32(plan_obj_a);
            const std::uint32_t plan_vt_b = m.mem.rd32(plan_obj_b);
            LIFT_CHECK_NE_U32(plan_vt_a, 0u);
            LIFT_CHECK_NE_U32(plan_vt_b, 0u);
            LIFT_CHECK_NE_U32(plan_vt_a, plan_vt_b);  // 各自 vtable（C8 未做池化）
            // `methods` 的最大 offset = 8 ⇒ 3 槽；逐槽与**已知 stub**（前序用例取到的
            // `get_ea` / `hole_ea` / `add_ea`，按 offset 0/4/8）比 —— 两个对象都比。
            // ★ 为什么不能只比"两个对象逐槽相等"：命中路径若把每个槽都写成 slot 0 的 stub，
            //   两个对象会**同样错**，互等断言照样绿（真红就只剩前序 case）。对已知 stub 比
            //   ⇒ 这个变异在本 case 里当场红。
            const std::uint32_t plan_known[3] = {get_ea, hole_ea, add_ea};  // offset 0 / 4 / 8
            bool plan_slots_known = true;
            for (std::uint32_t slot = 0; slot < 3u; ++slot) {
                const std::uint32_t ea_a = m.mem.rd32(plan_vt_a + slot * 4u);
                const std::uint32_t ea_b = m.mem.rd32(plan_vt_b + slot * 4u);
                if (ea_a != plan_known[slot] || ea_b != plan_known[slot]) plan_slots_known = false;
                // ★ 命中路径也必须**可调用**：桩 EA 在宿主桩表里反查得到（解释器时代的
                //   "逐槽 installShim 进块缓存"在直调夹具里就是这条；本夹具没有块缓存）。
                if (m.shims.byStubEa(ea_b) == nullptr) plan_slots_known = false;
            }
            LIFT_CHECK(plan_slots_known);

            // 冲突表：同 iface / 同方法名 / **不同实现** ⇒ 仍必须响亮拒绝（plan 不许吞掉它）。
            std::vector<lift::ComMethod> conflicting = methods;
            conflicting[0].fn = &shimAdd;  // GetValue 的位置换成 Add 的实现
            lift::logSetLevel("info");      // 冲突拒绝走 comLog（Info）；这里要看见那行
            LIFT_CHECK(lift::logConfig().level == lift::LogLevel::Info);
            StderrTee cap;
            LIFT_CHECK(cap.begin());
            const std::uint32_t conflict_obj = com.createObject(m.cpu, "ITest", conflicting);
            const std::string conflict_log = cap.finish();
            LIFT_CHECK_EQ_U32(conflict_obj, 0u);
            LIFT_CHECK(contains(conflict_log, "⇒ 拒绝（两个对象会串线）"));
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 2u);  // 没有多建
            LIFT_CHECK_EQ_U32(m.shims.nextStubSlot(), slots_before_plan);        // 也没有新占桩号
            lift::logSetLevel("warn");  // 恢复默认（下面的 ④ 也显式设 warn）

            LIFT_CHECK(com.release(m.cpu, plan_obj_b));
            LIFT_CHECK(com.release(m.cpu, plan_obj_a));
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
            LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);
        }

        // ---- ④ 响亮拒绝的**默认级别可见性**（`REQ-01M70FP71PWDFKGQ06QE37EQJY` #2）----
        // 缺陷形态：两处"响亮拒绝"走 `comLog`（`LogLevel::Info`），而默认 `--log-level` 是 `warn`
        //   ⇒ 默认跑法下这两行**根本看不见**（`ddrawWarn` / `d3dxWarn` / `pipeWarn` / `spriteWarn`
        //   都是 Warn，只有它低一级）。判据：在**默认级别**（warn）下造出该拒绝，stderr 里必须有那行。
        // ★ 变异（把 `comWarn` 改回 `logV(LogLevel::Info, …)`）⇒ 捕获到的 log 里没有这行 ⇒ 红。
        g_current_case = "com-rejection-visible-at-default-level";
        {
            lift::logSetLevel("warn");  // 默认级别；⛔ 不许用 info 把断言混过去
            LIFT_CHECK(lift::logConfig().level == lift::LogLevel::Warn);
            StderrTee cap;
            LIFT_CHECK(cap.begin());
            // `owns_owner=true` 但 `owner=0` ⇒ 没有可持引用的父对象 ⇒ 拒绝建对象（两处之一）
            LIFT_CHECK_EQ_U32(com.createObject(m.cpu, "ITest", methods, /*user=*/0u,
                                               /*on_zero=*/nullptr, /*owner=*/0u, /*owns_owner=*/true),
                              0u);
            const std::string log = cap.finish();
            LIFT_CHECK(contains(log, "[warn] [shim] com!ITest:"));
            LIFT_CHECK(contains(log, "owns_owner=true 但 owner=0"));
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
            LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);  // 拒绝路径不分配
        }

        // ---- ⑤ dispatch 的诊断：`this` 不是**本 registry** 建出来的对象 ⇒ 仍转发 + 那行 Info ----
        //   ★ 为什么需要这条（`REQ-01M86NP8R79FE25CSMMV86JE31` C4）：本单把 `known_this` 的查表
        //     按 `logVisible(Info, LogCom)` 门控了。门控只许省掉"看不见时的锁 + 哈希"，
        //     **不许**把这条诊断变成"永远打不出来"——而它默认就看不见（`warn`），删掉它没有任何
        //     行为用例会红。所以判据必须是"**那行日志真的出现在 stderr 里**"。
        //   ★ ⛔ 不只断言计数器：`known_this` 对 `fn` 的转发 / 返回值**一无所知**，计数器删掉整条
        //     诊断照样是 1 ⇒ 恒真的"守卫"。
        //   ★ 形态：registry A 建对象（`this` 的来源），registry B 用**同一批方法表**建自己的对象
        //     （`addRuntime` 幂等 ⇒ 同一个 stub），然后对 **B** 调 dispatch 而 `this` 传 **A** 的对象
        //     ⇒ B 的对象表里没有它（"非本 registry 的 this"，比"编一个野 EA"更贴近真机形态：
        //     两个 registry 共用同一个 ShimRegistry 的桩页，正是"registry 与 ShimRegistry 不是一对"
        //     那条 missing 分支的反面）。
        //   ★ 捕获方式 = 本文件的 `StderrTee`（`tmpfile` + `_dup2(2)`，读回后 tee 到真 stderr）：
        //     与 `tests/dispatch_tax.cpp` 的 `StderrMute` 同一套系统调用，但多了"读回"。
        g_current_case = "com-dispatch-unknown-this";
        {
            lift::ComRegistry com_b;
            const std::uint32_t obj_b = com_b.createObject(m.cpu, "ITest", methods);
            LIFT_CHECK_NE_U32(obj_b, 0u);
            const std::uint32_t obj_a = com.createObject(m.cpu, "ITest", methods);
            LIFT_CHECK_NE_U32(obj_a, 0u);
            LIFT_CHECK(com_b.find(obj_b));
            // ★ 前提必须硬断言：`obj_a` 是**另一个** registry 建出来的（否则下面的诊断根本不该出现，
            //   用例会假绿）。`methods` 相同 ⇒ 两边拿到同一批 stub（`addRuntime` 幂等）。
            LIFT_CHECK(!com_b.find(obj_a));

            // 手工构造一次 dispatch 的现场：`def` 是热路径 POD 视图，guest 栈上 [esp+4] = this。
            lift::ShimCallDef def;
            def.module = "com";
            def.name = "ITest::GetValue";
            def.stub_ea = get_ea;  // 与 `com_b` 的 methods_ 里那条同键（同一个 ShimRegistry 桩页）
            lift::ShimCall call;
            call.cpu = &m.cpu;
            call.conv = lift::Conv::Stdcall;
            call.argc = 1;  // this + 0 个声明参数
            call.def = &def;
            const std::uint32_t saved_esp = m.cpu.esp();
            m.cpu.esp() = m.layout.stack_top - 8u;  // [esp] 返回地址，[esp+4] this
            m.mem.wr32(m.cpu.esp(), 0xFFFFFFFFu);
            m.mem.wr32(m.cpu.esp() + 4u, obj_a);
            m.cpu.running = true;
            const int calls_before = g_get_value_calls;

            // ① 显式 `info`（诊断走 `comLog` = `LogLevel::Info`；默认 `warn` 下它与改动前一样看不见）
            LIFT_CHECK(lift::logSetLevel("info"));
            LIFT_CHECK(lift::logConfig().level == lift::LogLevel::Info);
            StderrTee cap;
            LIFT_CHECK(cap.begin());
            com_b.dispatch(m.cpu, call);
            const std::string log = cap.finish();
            // ② 默认级别下**不能**出现那行（诊断是 Info；⛔ 不许被顺手升成 Warn 混过 ①）
            lift::logSetLevel("warn");  // 恢复默认
            LIFT_CHECK(lift::logConfig().level == lift::LogLevel::Warn);
            StderrTee quiet;
            LIFT_CHECK(quiet.begin());
            com_b.dispatch(m.cpu, call);
            const std::string quiet_log = quiet.finish();
            m.cpu.esp() = saved_esp;

            // ★ 转发没变：两次都真的调到了方法体（返回值 / 计数 / 不停机）
            LIFT_CHECK_EQ_U32(call.result, 0x1111u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_get_value_calls - calls_before), 2u);
            LIFT_CHECK(m.cpu.running);
            // ★ 判据：`info` 档下那行**逐字**在（名字 + 偏移 + "不是 ComRegistry 建出来的对象"+转发）
            LIFT_CHECK(contains(log, "[shim] com!ITest: "));
            LIFT_CHECK(contains(log, "ITest::GetValue(+0x0)"));
            LIFT_CHECK(contains(log, "不是 ComRegistry 建出来的对象"));
            LIFT_CHECK(contains(log, "仍转发"));
            // 反过来：`warn` 档下同一调用**没有**这行（证明 ① 的可见性来自级别门，不是常开输出）
            LIFT_CHECK(!contains(quiet_log, "不是 ComRegistry 建出来的对象"));

            // 收尾：两个对象都还回去（不影响后面的用例 / 堆记账）
            LIFT_CHECK(com_b.release(m.cpu, obj_b));
            LIFT_CHECK(com.release(m.cpu, obj_a));
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com.objectCount()), 0u);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(com_b.objectCount()), 0u);
            LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);
        }

        // ---- ⑥ 页外 stub ⇒ dispatch 必须**回落 `methods_.find`**（⛔ 不是"路由表里没有"）----
        //   ★ 为什么需要这条：C1 的快路径按 `slot = (stub - stub_page_) >> 2` 取数组 ⇒ 页外 / 未对齐
        //     的 stub 一定取不到。那条路**必须**落回哈希表；⛔ **不能**返回 missing —— 后者会把
        //     "夹具直写 `stub_ea`"的形态打成 loud trap（`stop_kind = Trap` + `unimplemented_calls++`
        //     + 停机器），而 `ShimRegistry::byStubEa` 的注记明说夹具会直写 `stub_ea`
        //     （`tests/fixture.h` 的 `kStubBase` 与 `configureStubPage` 就是两个不同的页）。
        //   ★ 变异（把 `methodByStubLocked` 的慢路径删掉 / 改成恒 `nullptr`）⇒ 这里当场红：
        //     返回值不会被写、`running` 变 false、`unimplemented_calls` +1。
        g_current_case = "com-dispatch-out-of-page-stub";
        {
            // 先登记一条实现过的方法（拿到桩页内的 EA），再把它的 `stub_ea` **直写成页外地址**。
            // `addRuntime` 的幂等分支（已有 stub_ea ⇒ 原样返回）不会重跑"形状断言" ⇒ 这正是夹具形态。
            lift::ShimDef* raw = m.shims.addRuntime("com", "IBad::Foo", lift::Conv::Stdcall, 1, &shimGetValue);
            LIFT_CHECK(raw != nullptr);
            if (raw != nullptr) {
                raw->stub_ea = kOutOfPageStub;
                const std::vector<lift::ComMethod> bad = {
                    {0u, "Foo", lift::Conv::Stdcall, 0, &shimGetValue},
                };
                const std::uint32_t obj = com.createObject(m.cpu, "IBad", bad);
                LIFT_CHECK_NE_U32(obj, 0u);

                lift::ShimCallDef def;
                def.module = "com";
                def.name = "IBad::Foo";
                def.stub_ea = kOutOfPageStub;  // ★ 页外（数组必然 miss）
                lift::ShimCall call;
                call.cpu = &m.cpu;
                call.conv = lift::Conv::Stdcall;
                call.argc = 1;
                call.def = &def;
                const std::uint32_t saved_esp = m.cpu.esp();
                m.cpu.esp() = m.layout.stack_top - 8u;
                m.mem.wr32(m.cpu.esp(), 0xFFFFFFFFu);
                m.mem.wr32(m.cpu.esp() + 4u, obj);  // 真对象 ⇒ 不会走那条 Info 诊断
                m.cpu.running = true;
                const std::uint32_t traps_before = m.cpu.shim.unimplemented_calls;
                const int calls_before = g_get_value_calls;
                com.dispatch(m.cpu, call);
                m.cpu.esp() = saved_esp;

                LIFT_CHECK_EQ_U32(call.result, 0x1111u);  // fn 真的跑到了（不是 missing 的 0）
                LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_get_value_calls - calls_before), 1u);
                LIFT_CHECK(m.cpu.running);  // ⛔ 不是 loud trap
                LIFT_CHECK_EQ_U32(m.cpu.shim.unimplemented_calls, traps_before);  // missing 分支没被走到
                LIFT_CHECK(com.release(m.cpu, obj));
                LIFT_CHECK_EQ_U32(m.heap.bytesInUse(), heap_before);
            }
        }
    }

    // =====================================================================================
    // ③ GetProcAddress 的通用路径（运行期登记 → 按名字查到 thunk → 按 thunk 直调）
    // =====================================================================================
    {
        g_current_case = "getprocaddress-runtime-export";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        // 先 configureStubPage ⇒ 下面的 addRuntime 才有桩页可用
        m.shims.configureStubPage(kStubPage, kStubSlots);
        lift::registerProcessShims(m.shims);
        const std::uint32_t mod_ea = m.cstr("DDRAW.DLL");
        const std::uint32_t proc_ea = m.cstr("DirectDrawCreate");

        // 运行期登记一个"导出"（真链路上这是 ddraw.cpp 自己 addRuntime 的东西）
        lift::ShimDef* exp = m.shims.addRuntime("ddraw", "DirectDrawCreate", lift::Conv::Stdcall, 3,
                                                 &shimDirectDrawCreate);
        LIFT_CHECK(exp != nullptr);
        if (exp == nullptr) return finish("mechanism");
        LIFT_CHECK_NE_U32(exp->stub_ea, 0u);
        const std::uint32_t thunk_ea = exp->stub_ea;
        // 同一模块键的**另一个**名字不存在 ⇒ 127（模块认得、导出没有）
        LIFT_CHECK(m.shims.find("ddraw", "Nope") == nullptr);

        // 旧的"guest 代码连调三条"的直调等价物：
        //   LoadLibraryA → GetProcAddress → `call eax`（thunk）
        const std::uint32_t hmod = m.invoke("kernel32", "LoadLibraryA", {mod_ea});
        LIFT_CHECK_NE_U32(hmod, 0u);
        const std::uint32_t resolved = m.invoke("kernel32", "GetProcAddress", {hmod, proc_ea});
        LIFT_CHECK_EQ_U32(resolved, thunk_ea);  // = addRuntime 发的那个桩 EA
        // ★ 动态导出真的被调到了：参数顺序 / 返回值 / 记录
        //   （DirectDrawCreate(lpGUID, lplpDD, pUnkOuter) —— 旧的 guest 代码最后压 lpGUID
        //    ⇒ 它是**第 0 个**栈参数；直调按源码顺序给。）
        LIFT_CHECK_EQ_U32(invokeStub(m, resolved, {0x1234u, 0u, 0u}), 0x88760000u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_ddraw_calls), 1u);
        LIFT_CHECK_EQ_U32(g_ddraw_guid, 0x1234u);  // 参数按 stdcall 顺序送到（lpGUID 是第 3 个实参）
        LIFT_CHECK_EQ_U32(m.cpu.eax(), 0x88760000u);
        LIFT_CHECK_EQ_U32(m.cpu.shim.last_error, 0u);  // 成功路径不该改 GetLastError
    }

    // ---- ③b：句柄认得、但模块没有这个导出 ⇒ 0 + 127 ----
    {
        g_current_case = "getprocaddress-proc-not-found";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        m.shims.configureStubPage(kStubPage, kStubSlots);
        lift::registerProcessShims(m.shims);
        const std::uint32_t mod_ea = m.cstr("DDRAW.DLL");
        const std::uint32_t proc_ea = m.cstr("NotAnExport");
        const std::uint32_t hmod = m.invoke("kernel32", "LoadLibraryA", {mod_ea});
        LIFT_CHECK_NE_U32(hmod, 0u);
        LIFT_CHECK_EQ_U32(m.invoke("kernel32", "GetProcAddress", {hmod, proc_ea}), 0u);
        LIFT_CHECK_EQ_U32(m.cpu.shim.last_error, 127u);  // ERROR_PROC_NOT_FOUND
    }

    // ---- ③c：句柄不认得 ⇒ 0 + 126（与"没有这个导出"分开）----
    {
        g_current_case = "getprocaddress-bad-handle";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        m.shims.configureStubPage(kStubPage, kStubSlots);
        lift::registerProcessShims(m.shims);
        const std::uint32_t proc_ea = m.cstr("DirectDrawCreate");
        LIFT_CHECK_EQ_U32(m.invoke("kernel32", "GetProcAddress", {0x00DEAD00u, proc_ea}), 0u);
        LIFT_CHECK_EQ_U32(m.cpu.shim.last_error, 126u);  // ERROR_MOD_NOT_FOUND
    }

    // ---- ③d：AGERC 没有镜像 ⇒ 按**真实模型**失败（⛔ 不假装成功）----
    // ★ 2026-11-04 改口径：AGERC.DLL 是**真实 guest 模块**；没有镜像时 LoadLibrary 返回 0 + 126，
    //   GetProcAddress(0, …) 也返回 0 + 126（句柄不认得）。
    //   真实的"有镜像 ⇒ 同一 base / thunk / _GetInstance=base"由 tests/agerc_module.cpp 覆盖。
    {
        g_current_case = "getprocaddress-agerc-no-image";
        lift_fixture::Bare m;
        LIFT_CHECK(m.ok);
        if (!m.ok) return finish("mechanism");
        m.shims.configureStubPage(kStubPage, kStubSlots);
        lift::registerProcessShims(m.shims);
        lift::registerAgercShims(m.shims);  // 三个导出登记了也没用：镜像不在就装不上
        const std::uint32_t mod_ea = m.cstr("AGERC.DLL");
        const std::uint32_t proc_ea = m.cstr("_GetInstance@0");

        // ① LoadLibraryA("AGERC.DLL") ⇒ 0 + ERROR_MOD_NOT_FOUND
        LIFT_CHECK_EQ_U32(m.invoke("kernel32", "LoadLibraryA", {mod_ea}), 0u);
        LIFT_CHECK_EQ_U32(m.cpu.shim.last_error, 126u);
        LIFT_CHECK(!m.cpu.shim.agerc_loaded);

        // ② GetProcAddress(0, "_GetInstance@0") ⇒ 0 + 126（句柄不认得）
        LIFT_CHECK_EQ_U32(m.invoke("kernel32", "GetProcAddress", {0u, proc_ea}), 0u);
        LIFT_CHECK_EQ_U32(m.cpu.shim.last_error, 126u);
    }

    // ---- ④ 句柄表：**下标查找的语义**（值 = kFirst + kStep*下标；槽位只增不减）----
    //   ★ 为什么这条要存在：`get()` 从"线性扫描"改成"按下标反算"是性能修复（DeleteObject 的
    //     O(N²) 热点），但**判据是行为等价** —— 合法 / 已关闭 / 非法形状 / 越界 四类句柄必须
    //     与旧实现给出同一答案。⛔ 这条不测快慢（墙钟断言会变成 flaky）。
    {
        g_current_case = "handle-table-index-lookup";
        lift::HandleTable table;
        const std::uint32_t a = table.add(lift::HandleKind::Event, "a", nullptr);
        const std::uint32_t b = table.add(lift::HandleKind::File, "b", nullptr);
        const std::uint32_t c = table.add(lift::HandleKind::Timer, "c", nullptr);
        LIFT_CHECK_EQ_U32(lift::HandleTable::kFirst, 0x100u);
        LIFT_CHECK_EQ_U32(a, 0x100u);
        LIFT_CHECK_EQ_U32(b, 0x104u);
        LIFT_CHECK_EQ_U32(c, 0x108u);
        LIFT_CHECK(table.get(a) != nullptr);
        LIFT_CHECK(table.get(b) != nullptr);
        LIFT_CHECK(table.get(c) != nullptr);
        LIFT_CHECK(table.get(a)->kind == lift::HandleKind::Event);
        LIFT_CHECK(table.get(c)->kind == lift::HandleKind::Timer);
        LIFT_CHECK(table.get(b)->name == "b");
        // 关闭一个 ⇒ 只有它消失，别的槽仍是它自己的那一条（下标反算不许串号）
        LIFT_CHECK(table.close(b));
        LIFT_CHECK(table.get(b) == nullptr);
        LIFT_CHECK(table.get(a) != nullptr);
        LIFT_CHECK(table.get(c) != nullptr);
        // 非法形状：kFirst 以下 / 不是 kStep 的整数倍 / 超出已分配槽数 ⇒ 一律 nullptr
        LIFT_CHECK(table.get(0u) == nullptr);
        LIFT_CHECK(table.get(lift::HandleTable::kFirst - 4u) == nullptr);
        LIFT_CHECK(table.get(lift::HandleTable::kFirst + 1u) == nullptr);
        LIFT_CHECK(table.get(c + 4u) == nullptr);
        LIFT_CHECK(table.get(0xFFFFFFFCu) == nullptr);  // 不因为 (h - kFirst) 溢出而回绕进表
        // ★ `close()` 的判据必须与 `get()` 逐条等价（旧实现是"存在 value==h 且 used 的槽"，
        //   新实现是下标反算 + 值核对）⇒ 非法形状一律 false，且**不许误伤**别的活句柄。
        //   ⛔ 这条不测快慢（同上面那条纪律）。
        LIFT_CHECK(!table.close(0x102u));  // `kFirst + 2`：不是 kStep 的整数倍
        LIFT_CHECK(!table.close(c + 4u));  // 越界（槽位只增不减 ⇒ 还没有这一条）
        LIFT_CHECK(!table.close(0u));
        LIFT_CHECK(!table.close(lift::HandleTable::kFirst - 4u));
        LIFT_CHECK(!table.close(0xFFFFFFFCu));  // 不因为 (h - kFirst) 溢出而回绕进表
        LIFT_CHECK(table.get(a) != nullptr);
        LIFT_CHECK(table.get(c) != nullptr);
        // 重复 close ⇒ false（已经不是活句柄），且仍然不误伤邻居
        LIFT_CHECK(!table.close(b));
        LIFT_CHECK(table.get(a) != nullptr);
        LIFT_CHECK(table.get(c) != nullptr);
        // 新加的槽接在末尾，旧下标仍然命中自己那一条
        const std::uint32_t d = table.add(lift::HandleKind::Mutex, "d", nullptr);
        LIFT_CHECK_EQ_U32(d, 0x10Cu);
        LIFT_CHECK(table.get(a)->kind == lift::HandleKind::Event);
        LIFT_CHECK(table.get(c)->kind == lift::HandleKind::Timer);
        LIFT_CHECK(table.get(d)->kind == lift::HandleKind::Mutex);
        LIFT_CHECK(table.get(b) == nullptr);
        // 合法 close：只让目标消失（下标反算不许串号）
        LIFT_CHECK(table.close(d));
        LIFT_CHECK(table.get(d) == nullptr);
        LIFT_CHECK(table.get(a) != nullptr);
        LIFT_CHECK(table.get(c) != nullptr);
    }

    // ---- ④a 句柄表：**payload 的销毁时机**（C：用引用计数代替"再扫一遍全表"） ----
    //   ★ 判据是**语义**：同一 payload 的多个句柄（`DuplicateHandle` 的形态）关一个**不销毁**、
    //     **最后一个**才销毁一次。⛔ 不断言引用计数的内部数字（实现细节）。
    //   ★ 为什么这条必须存在：引用计数写错的两个方向都会静默 —— 提前 destroy = 共享句柄留野指针；
    //     漏减 = payload 永不销毁（泄漏）。而"无条件 destroy"那一个变异会让这条**当场红**。
    {
        g_current_case = "handle-table-payload-refcount";
        lift::HandleTable table;
        int destroyed = 0;
        const auto count_destroy = [](void* p) { ++*static_cast<int*>(p); };
        const std::uint32_t h1 = table.add(lift::HandleKind::Event, "p1", &destroyed);
        const std::uint32_t h2 = table.add(lift::HandleKind::Event, "p2", &destroyed);
        const std::uint32_t h3 = table.add(lift::HandleKind::Event, "p3", &destroyed);
        for (const std::uint32_t h : {h1, h2, h3}) {
            lift::HandleEntry* e = table.get(h);
            LIFT_CHECK(e != nullptr);
            LIFT_CHECK(e->payload == &destroyed);  // 三条指向**同一个**对象
            if (e != nullptr) e->destroy = count_destroy;
        }
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 0u);  // add 不销毁
        LIFT_CHECK(lift::releasePayload(table, h1));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 0u);  // 还有两条活句柄 ⇒ 不销毁
        LIFT_CHECK(table.close(h1));
        LIFT_CHECK(lift::releasePayload(table, h2));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 0u);  // 还剩一条 ⇒ 不销毁
        LIFT_CHECK(table.close(h2));
        LIFT_CHECK(lift::releasePayload(table, h3));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 1u);  // 最后一个 ⇒ 销毁**一次**
        // 已释放的句柄再 release ⇒ true 且不再销毁（payload 已被置空）
        LIFT_CHECK(lift::releasePayload(table, h3));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 1u);
        LIFT_CHECK(table.close(h3));
        // `payload = nullptr`（`AddFontMemResourceEx` 的形态）**不进计数**：release 返回 true、不销毁
        const std::uint32_t n1 = table.add(lift::HandleKind::GdiFontMem, "n1", nullptr);
        const std::uint32_t n2 = table.add(lift::HandleKind::GdiFontMem, "n2", nullptr);
        LIFT_CHECK(lift::releasePayload(table, n1));
        LIFT_CHECK(lift::releasePayload(table, n2));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(destroyed), 1u);
        LIFT_CHECK(table.close(n1));
        LIFT_CHECK(table.close(n2));
    }

    // ---- ④b 句柄表：**活 DC 索引**（B：`selectedAnywhere` 只扫活 DC，不再按句柄值扫全表） ----
    //   ★ 判据：索引与"`kind == GdiDc` 且仍活着的槽"这个集合**恒等**。
    //     `DeleteObject` 每次都要问"这个对象还被某个 DC 选中吗"；旧实现按句柄值扫全表，
    //     而槽位只增不减 ⇒ 单次 O(槽数)。索引漏维护的两种失效（add 漏记 / close 漏删）
    //     都在这条里：前者让 `DeleteObject` 看不见活 DC（错删被选中的对象），后者让索引留下
    //     已关的值（白扫；`get()` 兜得住，但那就退化成"扫死槽"了）。⛔ 这条不测快慢。
    {
        g_current_case = "handle-table-live-dcs";
        lift::HandleTable table;
        // ★ `liveDcs()[0]` 一律经过这个口子：断言失败不中止（`LIFT_CHECK` 只记失败）⇒
        //   size 断言失手时**不许**直接下标越界（那会把"红"变成"崩"）。
        const auto first_live_dc = [&table]() -> std::uint32_t {
            return table.liveDcs().empty() ? 0xFFFFFFFFu : table.liveDcs()[0];
        };
        LIFT_CHECK(table.liveDcs().empty());
        const std::uint32_t dc1 = table.add(lift::HandleKind::GdiDc, "dc1", nullptr);
        const std::uint32_t font = table.add(lift::HandleKind::GdiFont, "font", nullptr);
        const std::uint32_t dc2 = table.add(lift::HandleKind::GdiDc, "dc2", nullptr);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.liveDcs().size()), 2u);
        bool has_dc1 = false;
        bool has_dc2 = false;
        bool has_font = false;
        for (const std::uint32_t value : table.liveDcs()) {
            if (value == dc1) has_dc1 = true;
            if (value == dc2) has_dc2 = true;
            if (value == font) has_font = true;
        }
        LIFT_CHECK(has_dc1);
        LIFT_CHECK(has_dc2);
        LIFT_CHECK(!has_font);  // 只有 DC 进索引
        // 关一个 DC ⇒ 索引里只剩另一个（已关的值不许留：那会让 `DeleteObject` 白扫死槽）
        LIFT_CHECK(table.close(dc1));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.liveDcs().size()), 1u);
        LIFT_CHECK(!table.liveDcs().empty());
        LIFT_CHECK(first_live_dc() != dc1);
        LIFT_CHECK_EQ_U32(first_live_dc(), dc2);
        // 非 DC 的 close 不动索引
        LIFT_CHECK(table.close(font));
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.liveDcs().size()), 1u);
        LIFT_CHECK_EQ_U32(first_live_dc(), dc2);
        // clear() ⇒ 表与索引一起清（⛔ 不许分叉）
        table.clear();
        LIFT_CHECK(table.liveDcs().empty());
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.size()), 0u);
        int dc3_payload = 0;
        const std::uint32_t dc3 = table.add(lift::HandleKind::GdiDc, "dc3", &dc3_payload);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.liveDcs().size()), 1u);
        LIFT_CHECK_EQ_U32(first_live_dc(), dc3);
        // ★ 边界形态（复审建议①）：DC 先走 `releasePayload`（payload 被置空）**但不 close**
        //   ⇒ 它仍是**活 DC**（索引里必须在），而 `selectedAnywhere` 会因为 `payload == nullptr` 跳过它。
        //   ⇒ 之后 `close` 仍必须从 `live_dcs_` 里正确移除（索引删除只看 kind + 句柄值，不读 payload）。
        LIFT_CHECK(lift::releasePayload(table, dc3));
        LIFT_CHECK(table.get(dc3) != nullptr);                             // release 不 close ⇒ 仍活着
        LIFT_CHECK(table.get(dc3)->payload == nullptr);                    // …但 payload 已断开
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(table.liveDcs().size()), 1u);
        LIFT_CHECK_EQ_U32(first_live_dc(), dc3);
        LIFT_CHECK(table.close(dc3));
        LIFT_CHECK(table.liveDcs().empty());  // ⛔ 索引里不许留一条 payload 已空的死 DC
        LIFT_CHECK(table.get(dc3) == nullptr);
    }

    // =====================================================================================
    // ⑤ 退出码映射（**删了**，2026-12-10 / 2B-D）
    //   ★ 原判据：`RunResult`（ResourceExhausted / Trap / Stopped）+ `stopReasonName` +
    //     `exitCodeForRun` ⇒ 2 / 0。这四个符号**全部在 `interp/machine.h`**（解释器，批次 4 整体删）
    //     ⇒ 本文件不能再 include 它。
    //   ★ 没有搬成 AOT 版：纯判据要调 `aotStopOk`，它拉进 `aot_run.cpp` → `aot_host.cpp` →
    //     `aot_dispatch.cpp` / `call_diag.cpp`（那两份要各自的生成表 `lift_table.inc`）⇒ 为了
    //     一条映射级断言在一个机制夹具里造一棵 AOT 生成树，成本与判据不成比例。
    //   ⇒ 覆盖缺口登记在交付报告（`stop_kind` 的**置位面**仍由上面的 COM trap 用例逐字段钉住；
    //     `HostStopKind → AotStop` 的映射只在 AOT run loop 里被消费）。
    // =====================================================================================

    return finish("mechanism");
}
