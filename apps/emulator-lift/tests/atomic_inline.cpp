// emulator-lift · guest 原子 RMW 的 **inline + C2 闸** 的纯 IR 断言（CTest `lift-atomic-inline`）
//
// 红了意味着什么（判据）：
//   ① 生成物里**还有** `@lift_one`（单指令宿主原语已拆除，⛔ 不许任何站点再退回去）；
//   ② 五个真实站点（xadd / cmpxchg / xchg[mem] / or / and）附近**没有** inline RMW 的形状
//      （内存读 + 内存写 + 本 op 的运算）；
//   ③ C2 闸的形状不对：站点前必须是
//        load i8, ptr %cpu + <kGuestThreadIsMain>
//        load i8, ptr %cpu + <kAudioFeeder>
//        or i8 / icmp eq i8 …, 0 / br i1 …  → 函数尾的 `lift_stop(ptr %cpu, i32 <EA>, i32 9)`
//      并且那个冷块必须 `ret i32 -2`（`kLiftHalt`）。
//   ⇒ 任一条不成立 = "winmm 第二上下文碰到原子 RMW 会静默按单线程语义执行"（C2 要消掉的形状），
//     或"生成物又长出了第三个执行来源"。
//
// ★ 为什么是**纯 IR**：`lift-ops-diff` 的两臂差分只覆盖主线程语义（`guest_thread_is_main` 缺省
//   true ⇒ 闸放行）；`winmm-no-atomic` 只覆盖解释器路径。AOT 内联臂的闸唯一能在 pure 档钉住的
//   地方就是生成物 IR（本文件）。⛔ 不要把它换成"跑一条真游戏看有没有停"。
// ★ 路径：编译期 `LIFT_ATOMIC_INLINE_LL`（CMake 指向 `${LIFT_OPS_DIR}/lift_aot.ll`）；
//   运行时可用 `LIFT_ATOMIC_LL=<path>` 覆盖（只给"改前红"取证用，⛔ 不进门禁配方）。
// ★ 文件不存在（缺 clang / 缺 AGE.EXE）⇒ SKIP(77)，与 `lift-ops-diff` 同一套处置。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "runtime/x87_layout.h"

namespace {

// 注册名与源内用例名必须逐字一致（`tools/test/cmake-test-entry.test.mjs` 的守卫）。
const char* g_current_case = "lift-atomic-inline";

int g_checks = 0;
int g_fails = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_fails;
    std::fprintf(stderr, "FAIL [%s] %s\n", g_current_case, what.c_str());
}

bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

std::string hexEa(std::uint32_t ea) {
    char b[16];
    std::snprintf(b, sizeof(b), "%X", ea);
    return b;
}

// 窗口 [from, to)：从 `comment_line` 到**下一个 guest 块 label / 函数尾**。
//   `bb_*` / `bb_exit_*` 是 guest 块；`}` 是函数尾。内联子块（`ag_*` / `cx_*` / `x87p_*` …）不算边界。
std::size_t windowEnd(const std::vector<std::string>& lines, std::size_t comment_line) {
    for (std::size_t i = comment_line + 1; i < lines.size(); ++i) {
        const std::string& s = lines[i];
        if (s == "}") return i;
        if (s.rfind("bb_", 0) == 0 || s.rfind("bb_exit_", 0) == 0) return i;
    }
    return lines.size();
}

struct Site {
    std::uint32_t ea;
    const char* op_token;  // inline RMW 的运算（生成物里的 SSA 行片段）
    bool need_two_loads;   // `xchg [mem]` 是 load/load/store/store
};

}  // namespace

int main() {
    const char* path = std::getenv("LIFT_ATOMIC_LL");
#if defined(LIFT_ATOMIC_INLINE_LL)
    if (path == nullptr || *path == '\0') path = LIFT_ATOMIC_INLINE_LL;
#else
    if (path == nullptr || *path == '\0') {
        std::printf("lift-atomic-inline: 没有生成物路径（缺 clang / 缺 AGE.EXE）⇒ SKIP\n");
        return 77;
    }
#endif
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::printf("lift-atomic-inline: 打不开 %s（缺生成物）⇒ SKIP\n", path);
        return 77;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string text = ss.str();
    std::vector<std::string> lines;
    {
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }

    // ---- ① `@lift_one` 必须一个字节都没有（含 declare / 注释）----
    std::size_t lift_one_hits = 0;
    std::string first_lift_one;
    for (const std::string& l : lines) {
        if (contains(l, "@lift_one")) {
            ++lift_one_hits;
            if (first_lift_one.empty()) first_lift_one = l;
        }
    }
    check(lift_one_hits == 0,
          "生成物里仍有 " + std::to_string(lift_one_hits) + " 处 @lift_one（首个：" + first_lift_one +
              "）—— 单指令宿主原语已拆除，⛔ 不许任何站点退回去");

    // ---- ② / ③ 五个真实站点 ----
    const Site sites[] = {
        {0x00480038u, " = add i32 ", false},  // lock xadd [eax], ecx
        {0x004EACA0u, " = sub i32 ", false},  // lock cmpxchg [edi], esi
        {0x004EC6BBu, nullptr, true},         // xchg eax, [esi]
        {0x004EAC6Cu, " = or i32 ", false},   // lock or [eax], ecx
        {0x004FA92Au, " = and i32 ", false},  // lock and [esi], eax
    };
    for (const Site& site : sites) {
        const std::string tag = hexEa(site.ea);
        const std::string comment = "; atomic @ " + tag + " ";
        // 找站点注释（生成器在闸的 br 之前一行发它）。
        std::size_t ci = lines.size();
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (contains(lines[i], comment)) {
                ci = i;
                break;
            }
        }
        check(ci != lines.size(), "缺少 `" + comment + "` 注释（站点没有 inline 闸）");
        if (ci == lines.size()) continue;

        // ③-a 闸的条件：两个 bool 的 load + or + icmp eq 0（在注释前 12 行内）。
        const std::size_t gate_begin = ci >= 12 ? ci - 12 : 0;
        std::string gate;
        for (std::size_t i = gate_begin; i <= ci; ++i) gate += lines[i] + "\n";
        check(contains(gate, "getelementptr i8, ptr %cpu, i64 " +
                                 std::to_string(lift::x87layout::kGuestThreadIsMain)),
              "站点 " + tag + " 的闸没读 `cpu.guest_thread_is_main`（偏移 " +
                  std::to_string(lift::x87layout::kGuestThreadIsMain) + "）");
        check(contains(gate, "getelementptr i8, ptr %cpu, i64 " +
                                 std::to_string(lift::x87layout::kAudioFeeder)),
              "站点 " + tag + " 的闸没读 `cpu.audio_feeder`（偏移 " +
                  std::to_string(lift::x87layout::kAudioFeeder) + "）");
        check(contains(gate, " = or i8 "), "站点 " + tag + " 的闸不是 `main || feeder`（缺 or i8）");
        check(contains(gate, " = icmp eq i8 ") && contains(gate, ", 0"),
              "站点 " + tag + " 的闸不是 `(main||feeder) == 0`（缺 icmp eq i8 …, 0）");

        // ③-b br 指向的冷块名。
        std::size_t br_line = lines.size();
        for (std::size_t i = ci + 1; i < lines.size(); ++i) {
            if (contains(lines[i], "br i1 ")) {
                br_line = i;
                break;
            }
            if (lines[i].rfind("bb_", 0) == 0) break;  // 已经出了本块
        }
        check(br_line != lines.size(), "站点 " + tag + " 的闸后面没有条件分支");
        std::string halt_label;
        if (br_line != lines.size()) {
            const std::string& br = lines[br_line];
            const std::size_t pos = br.find("%ag_halt_");
            check(pos != std::string::npos,
                  "站点 " + tag + " 的闸分支不指向 `%ag_halt_*`（实际：" + br + "）");
            if (pos != std::string::npos) {
                const std::size_t end = br.find_first_of(" ,", pos);
                halt_label = br.substr(pos + 1, (end == std::string::npos ? br.size() : end) - pos - 1);
                if (!halt_label.empty() && halt_label.back() == ':') halt_label.pop_back();
            }
        }
        if (!halt_label.empty()) {
            std::size_t def_line = lines.size();
            for (std::size_t i = ci + 1; i < lines.size(); ++i) {
                if (lines[i] == halt_label + ":") {
                    def_line = i;
                    break;
                }
            }
            check(def_line != lines.size(), "站点 " + tag + " 的冷块 `" + halt_label + ":` 不存在");
            if (def_line != lines.size()) {
                std::string cold;
                for (std::size_t i = def_line + 1; i < lines.size() && i <= def_line + 8; ++i)
                    cold += lines[i] + "\n";
                check(contains(cold, "call void @lift_stop(ptr %cpu, i32 " +
                                          std::to_string(site.ea) + ", i32 9)"),
                      "站点 " + tag + " 的冷块没发 `lift_stop(ptr %cpu, i32 " +
                          std::to_string(site.ea) + ", i32 9)`（kLiftStopAtomic）");
                check(contains(cold, "ret i32 -2"),
                      "站点 " + tag + " 的冷块没 `ret i32 -2`（kLiftHalt）");
            }
        }

        // ② inline RMW 本体：从注释到本块结束。
        const std::size_t wend = windowEnd(lines, ci);
        std::string body;
        for (std::size_t i = ci; i < wend; ++i) body += lines[i] + "\n";
        check(contains(body, "getelementptr i8, ptr %mem"),
              "站点 " + tag + " 的块里没有 guest 内存地址计算（getelementptr i8, ptr %mem）");
        check(contains(body, "store i32 ") || contains(body, "store i16 ") ||
                  contains(body, "store i8 "),
              "站点 " + tag + " 的块里没有把结果写回 guest 内存（store i32/i16/i8）");
        if (site.need_two_loads) {
            std::size_t n = 0;
            for (std::size_t p = body.find("load i32, ptr "); p != std::string::npos;
                 p = body.find("load i32, ptr ", p + 1))
                ++n;
            check(n >= 2, "站点 " + tag + " 的 xchg 没有两侧各读一次（load i32 出现 " +
                              std::to_string(n) + " 次）");
        } else {
            check(contains(body, site.op_token),
                  "站点 " + tag + " 的 inline RMW 缺少 `" + site.op_token + "`");
        }
    }

    std::printf("lift-atomic-inline: %d 项断言，%d 项失败（IR=%s）\n", g_checks, g_fails, path);
    return g_fails == 0 ? 0 : 1;
}
