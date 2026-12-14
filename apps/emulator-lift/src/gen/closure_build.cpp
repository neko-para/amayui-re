// emulator-lift · Shape A / T1b：`emulator-lift-closure`（构建期 host tool）
//
// 职责：**census（实际执行过的块 EA 集合） + PE 字节 → `closure.txt`（分量根，入库件）**。
//
// 为什么单独一个 target、不并进 `lift-gen` 的 `--census ... --emit-roots ...` 子模式：
//   ① 生命周期不同：`closure.txt` 是**入库件**，只在"重新跑一次 census"时变；`lift-gen` 是
//      **每次构建**都跑（roots → `.ll`）。把两者塞进一个二进制，会让"构建期工具"同时承担
//      "改写入库件"的能力 —— 那正是最容易被误触的写路径。
//   ② 输入不同：本工具吃 **census**（动态观测），`lift-gen` 吃 **roots**（静态声明）。
//      合在一起时两个 `--out` 语义会互相纠缠（谁覆盖谁）。
//   ③ 本工具**不发射 IR**，所以它不需要 clang、也不需要 `.ll` 约定；`lift-gen` 反过来不需要 census。
//   ★ 两者共用同一份 `.text` 判据与 hex 文法（`lift_aot_text.h`），⛔ 不写第二份。
//
// ★ 本工具**不改解释器、不改 PE**、只读 census + `--exe`。
// ★ **确定性**：输入相同 ⇒ 输出**逐字节**相同。做法：所有容器按 EA 升序迭代、输出格式固定、
//   ⛔ 文件里不写任何路径 / 时间戳 / 计数（那些都会随机器与运行变）。closure.txt 要能 `git diff`。
//
// CLI：
//   --exe <PE>        字节真源（`--check` / `lift-gen` 用的同一份）
//   --census <file>   census：一行一个 hex **块 EA**（`#` 起注释；严格 `0x` + 8 位）
//                     ★ **可重复给多次**：多份 census 取**并集**（D9：含 LOGO ∪ `--skip-logo`）。
//                     并集进 `std::set` ⇒ 与文件给的顺序、文件内部顺序**无关**（确定性）。
//   --out <file>      `closure.txt` 落点（入库件：`apps/emulator-lift/aot/closure.txt`）
//   --verbose         逐类读数（census 越界块 / 根的分类计数 / 覆盖块数 / 每份输入的增量）
//   --help
//
// 退出码：0 成功 · 2 参数或输入错 · 4 解码失败 · 1 内部不一致（不收敛）
//
// =====================================================================================
// 推导规则（确定性、可复现；与父级 D5 口径逐条对应）：
//   ① 必有 PE `entry`（`PeImage::entry_ea`）⇒ `# why: pe-entry`。
//   ② **census 块里的 `call rel32` 目标** 各是一个根 ⇒ `# why: call-target`。
//      只读 census 块自身解出来的指令（⛔ 不把"静态可达但 census 没跑到的块里的 call"也算进来：
//      那会把闭包扩到整张调用图，与本轮"先给出一份真实可达闭包"的口径相反）。
//   ③ `jmp rel32` 目标 / `jcc` 落点：凡**不能被任一已定根静态解码覆盖**的，补成根
//      ⇒ `# why: indirect-entry`。实现上它是 ④ 的子集（静态展开本来就走这些边），
//      但判据仍单独算一次，免得将来改了展开规则就静默丢掉这一类。
//   ④ census 里出现、但静态展开到不了的块（间接跳 / 跳表 / `push`+`ret` 跳板 / `call reg`
//      的落点 / 256 条分片的后半段）⇒ 补成根 ⇒ `# why: indirect-entry`。
//      ★ 这是"用动态观测补静态枚举的洞"的那一步：不做的话 boot 一定在第一次间接跳转处断。
//      ★ **一次只提升一个**（最小 EA 的 uncovered 种子），然后**重新展开到不动点**。
//      `Expand` 本来就跟随 `call` 的返回地址与 `jcc` 的两臂 ⇒ 函数入口被选作种子后，
//      同函数的 call 返回 / jcc 落点会被自然覆盖，**不再被批量提升成分量根**。
//      （旧做法一次插整批 uncovered ⇒ 函数被切碎：入口、call 返回、jcc 落点全是根。）
//      ★ **256 条分片**不算洞：它是解释器的块缓存把一条长直线切成两段，静态展开**已经**覆盖了
//      那段直线（判据 = 该 EA 是静态展开解出来的某条指令的 EA）⇒ 不补根（补了反而会让
//      `lift-gen` 的分区在同一块上冲突）。
//   ⑤ 重复 ①–④ 到不动点（补进来的根会覆盖更多 census 块）。
//   ⑥ `--prune <旧 closure>`（原 census 不在仓库时的可复现输入）：把旧 closure 的**全部根**当
//      覆盖目标；hard 根（pe-entry / call-target）与 `--keep-manual` 的手工 overlay 原样保留，
//      再用与 ④ 相同的单种子贪心补 `indirect-entry`，直到每个旧根都被静态展开覆盖。
//      ⇒ 旧根覆盖过的 census 块仍是新根闭包的子集（覆盖不退化）。
//      ⛔ 不把旧 `indirect-entry` 根全部加回去（那样等于没裁剪）。
// ⛔ 不写派生值（字节范围 / 指令数 / 函数名 / 调用点 EA 都能从 PE 重算）。
// ⛔ 不"为了计数好看"裁掉任何 census 块：落在**别的 guest 模块**（如 AGERC.DLL）的块
//    **不是**被裁掉，而是**本 PE 里根本不存在这些字节** ⇒ 明确计数并报告，不静默。
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gen/lift_aot_text.h"
#include "gen/lift_gen_emit.h"  // `genBranchTarget`：`jmp/jcc/call rel32` 目标只有这一份判据
#include "core/decode.h"
#include "core/op_class.h"
#include "core/host_encoding.h"
#include "core/image.h"
#include "core/memory.h"

namespace {

struct Options {
    std::string exe;
    std::vector<std::string> census_files;  // ★ 可多份（D9：并集）；顺序不影响输出
    std::string prune_file;                 // `--prune <old closure>`：旧根集当覆盖目标（无 census 时的可复现路径）
    std::string guard_file;                 // `--guard <closure>`：只读守卫（不写文件）
    std::string out;
    // ★ C3/M1：现有 `--out` 里**生成器不产**的 `# why:` 行（P0 的 `ida-fn-start` 手工 overlay）
    //   默认拒绝覆盖（静默丢失 = P0 成果无声回退）；`--keep-manual` ⇒ 原样带过去、且仍是根。
    bool keep_manual = false;
    bool verbose = false;
};

void usage() {
    std::printf(
        "emulator-lift-closure —— Shape A / T1b：census/旧根集 + PE → `closure.txt`（分量根；入库件）\n"
        "  --exe <PE>        字节真源\n"
        "  --census <file>   census：一行一个 hex 块 EA（`#` 起注释；严格 0x + 8 位）\n"
        "                    ★ 可重复给多次：多份 census 取并集（D9：含 LOGO ∪ skip-logo）\n"
        "  --prune <file>    以现有 closure.txt 的**根集**为覆盖目标（原 census 不可得时的唯一可复现路径）：\n"
        "                    保留它的 hard 根（pe-entry / call-target）与 `--keep-manual` 的手工 overlay，\n"
        "                    再按『一次只提升一个最小的 uncovered 目标、重新展开到不动点』补 `indirect-entry`\n"
        "                    种子，直到每个旧根都被静态展开覆盖。与 `--census` 二选一（⛔ 不能同时给）\n"
        "  --guard <file>    只读守卫（不写文件、不需要 `--out`）：若某个 `indirect-entry` 根被**其它根**的\n"
        "                    静态展开覆盖 ⇒ 失败（exit 1）。判据 = 被覆盖的 indirect-entry 根应为 0\n"
        "  --out <file>      closure.txt 落点（aot/closure.txt 是入库件；`--guard` 档不需要）\n"
        "  --keep-manual     保留手工 overlay（生成器不产的 `# why:` 行，如 `ida-fn-start`），\n"
        "                    原 tag 逐行带过去；不给时这类行会让本工具拒绝写入（exit 2，⛔ 不静默丢）\n"
        "                    · census 档：读现有 `--out` 里的手工行；\n"
        "                    · `--prune` 档：读 `--prune` 输入里的手工行（旧 closure 原样带过）\n"
        "  --verbose         逐类读数（含新提升的种子清单）\n"
        "  --help\n"
        "退出码：0 成功 · 2 参数/输入错 · 4 解码失败 · 1 内部不一致 / `--guard` 红\n");
}

enum class RootWhy { PeEntry = 0, CallTarget = 1, IndirectEntry = 2 };

const char* whyName(RootWhy why) {
    switch (why) {
        case RootWhy::PeEntry: return "pe-entry";
        case RootWhy::CallTarget: return "call-target";
        case RootWhy::IndirectEntry: return "indirect-entry";
    }
    return "?";
}

// ★ C3/M1：生成器**只产**上面三类 tag；其余（`ida-fn-start`）是手工 overlay。
bool isDerivedWhyTag(const std::string& tag) {
    return tag == "pe-entry" || tag == "call-target" || tag == "indirect-entry";
}

// 取一行 `# why:` 后面的 tag（单 token；没有则空）。
std::string whyTagOfLine(const std::string& line) {
    const std::string key = "# why:";
    const std::size_t p = line.find(key);
    if (p == std::string::npos) return std::string();
    std::string tag = line.substr(p + key.size());
    const std::size_t b = tag.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    const std::size_t e = tag.find_last_not_of(" \t\r\n");
    return tag.substr(b, e - b + 1);
}

// =====================================================================================
// ① 静态展开：从根出发"按 lift-gen 完全相同的规则"收集**已覆盖的指令 EA**
// ★ 为什么在这里重写一遍而不是复用 `lift_gen.cpp` 里的 `Explorer`：那份是匿名 namespace 的
//   TU 内部类，跨 TU 复用要把它提成库（本轮只许**插入** target，不做结构重构）。
//   ⇒ 代价是"展开规则有两份"；判据落在 T1b 报告里：closure.txt 的每个根都过
//   `lift-gen --check`，而 `--check` 的覆盖块数用的就是 `lift_gen.cpp` 的那一份
//   ⇒ 两边一旦漂，`--check` 的 blocks / 越界 / 不可解码计数就对不上（下一轮能立刻看见）。
// =====================================================================================
class Expand {
public:
    Expand(const lift::Decoder& decoder, const lift::GuestMemory& mem)
        : decoder_(decoder), mem_(mem) {}

    bool run(const std::set<std::uint32_t>& roots, std::string* err, std::uint32_t* err_ea) {
        leaders_ = roots;
        std::set<std::uint32_t> pending(roots.begin(), roots.end());
        std::set<std::uint32_t> scanned;
        while (!pending.empty()) {
            const std::uint32_t leader = *pending.begin();
            pending.erase(pending.begin());
            if (!scanned.insert(leader).second) continue;
            std::uint32_t cur = leader;
            bool reached_end = false;
            for (int guard = 0; guard < 1000000; ++guard) {
                const lift::Insn* insn = get(cur, err, err_ea);
                if (insn == nullptr) return false;
                const lift::Insn in = *insn;
                if (lift::opIsControl(in.op)) {
                    switch (in.op) {
                        case lift::Op::Call: {
                            const std::uint32_t ret = in.ea + in.length;
                            leaders_.insert(ret);
                            pending.insert(ret);
                            break;
                        }
                        case lift::Op::Jmp:
                            if (in.op0().kind == lift::OpKind::Imm) {
                                const std::uint32_t target = lift::aot::genBranchTarget(in);
                                leaders_.insert(target);
                                pending.insert(target);
                            }
                            break;  // `jmp reg/mem`：目标运行期才知道
                        case lift::Op::Jcc: {
                            const std::uint32_t target = lift::aot::genBranchTarget(in);
                            const std::uint32_t fall = in.ea + in.length;
                            leaders_.insert(target);
                            pending.insert(target);
                            leaders_.insert(fall);
                            pending.insert(fall);
                            break;
                        }
                        default:
                            break;  // ret / hlt / int3 / int：没有后继
                    }
                    reached_end = true;
                    break;
                }
                cur = in.ea + in.length;
                if (insns_.find(cur) != insns_.end()) {
                    reached_end = true;
                    break;
                }
            }
            if (!reached_end) {
                if (err != nullptr) *err = "直线扫描超过 1e6 条上限（可能落在数据里）";
                if (err_ea != nullptr) *err_ea = leader;
                return false;
            }
        }
        return true;
    }

    const std::map<std::uint32_t, lift::Insn>& insns() const { return insns_; }
    const std::set<std::uint32_t>& leaders() const { return leaders_; }

private:
    const lift::Insn* get(std::uint32_t ea, std::string* err, std::uint32_t* err_ea) {
        const auto it = insns_.find(ea);
        if (it != insns_.end()) return &it->second;
        lift::Insn in;
        std::string why;
        if (!decoder_.decode(mem_, ea, &in, &why)) {
            if (err != nullptr) *err = why;
            if (err_ea != nullptr) *err_ea = ea;
            return nullptr;
        }
        return &insns_.emplace(ea, in).first->second;
    }

    const lift::Decoder& decoder_;
    const lift::GuestMemory& mem_;
    std::map<std::uint32_t, lift::Insn> insns_;
    std::set<std::uint32_t> leaders_;
};

// census 文件：一行一个块 EA（严格 `0x` + 8 位十六进制）。
bool readCensus(const std::string& path, std::set<std::uint32_t>* eas, std::string* err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *err = "打不开 `" + path + "`";
        return false;
    }
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        const std::string token = lift::aot::stripCommentAndTrim(line);
        if (token.empty()) continue;
        std::uint32_t ea = 0;
        if (!lift::aot::strictParseEa(token, &ea)) {
            *err = "第 " + std::to_string(lineno) + " 行不是 `0x` + 8 位十六进制：`" + token + "`";
            return false;
        }
        eas->insert(ea);
    }
    return true;
}

// closure.txt：一行一个根 EA + `# why: <tag>`（`--prune` / `--guard` 共用的严格读取）。
bool readClosureTagged(const std::string& path, std::map<std::uint32_t, std::string>* eas,
                       std::string* err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *err = "打不开 `" + path + "`";
        return false;
    }
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        const std::string token = lift::aot::stripCommentAndTrim(line);
        if (token.empty()) continue;
        std::uint32_t ea = 0;
        if (!lift::aot::strictParseEa(token, &ea)) {
            *err = "第 " + std::to_string(lineno) + " 行不是 `0x` + 8 位十六进制：`" + token + "`";
            return false;
        }
        const std::string tag = whyTagOfLine(line);
        if (tag.empty()) {
            *err = "第 " + std::to_string(lineno) + " 行缺 `# why:` tag：`" + line + "`";
            return false;
        }
        if (!eas->emplace(ea, tag).second) {
            *err = "第 " + std::to_string(lineno) + " 行 EA 重复：`" + token + "`";
            return false;
        }
    }
    return true;
}

// `--guard`：读 closure.txt + PE，对每个 `indirect-entry` 根检查它是否被**其它根**的静态展开覆盖。
// 判据 = 0。用法：任何不在 0 的覆盖都意味着该根不是最小种子（旧规则"整批提升"的产物）。
int runGuard(const lift::Decoder& decoder, const lift::GuestMemory& mem, const std::string& path) {
    std::map<std::uint32_t, std::string> closure;
    std::string err;
    if (!readClosureTagged(path, &closure, &err)) {
        std::fprintf(stderr, "emulator-lift-closure: --guard 读不了：%s\n", err.c_str());
        return 2;
    }
    std::set<std::uint32_t> all;
    std::set<std::uint32_t> non_indirect;
    std::set<std::uint32_t> indirect;
    for (const auto& kv : closure) {
        all.insert(kv.first);
        if (kv.second == "indirect-entry") {
            indirect.insert(kv.first);
        } else {
            non_indirect.insert(kv.first);
        }
    }
    // ① 先从非 indirect 根展开一次：整批提升时代的旧根大面积在这一步就红（快）。
    Expand base(decoder, mem);
    std::uint32_t err_ea = 0;
    if (!base.run(non_indirect, &err, &err_ea)) {
        std::fprintf(stderr, "emulator-lift-closure: --guard 静态展开解码失败 @ %08X：%s\n", err_ea,
                     err.c_str());
        return 4;
    }
    std::set<std::uint32_t> covered;
    for (const std::uint32_t ea : indirect) {
        if (base.insns().find(ea) != base.insns().end()) covered.insert(ea);
    }
    // ② 剩下的：逐个别除自己后展开（= 被其它根覆盖？）。最小种子应全部不可达。
    for (const std::uint32_t ea : indirect) {
        if (covered.count(ea) != 0) continue;
        std::set<std::uint32_t> without = all;
        without.erase(ea);
        Expand ex(decoder, mem);
        if (!ex.run(without, &err, &err_ea)) {
            std::fprintf(stderr, "emulator-lift-closure: --guard 静态展开解码失败 @ %08X：%s\n", err_ea,
                         err.c_str());
            return 4;
        }
        if (ex.insns().find(ea) != ex.insns().end()) covered.insert(ea);
    }
    if (!covered.empty()) {
        std::fprintf(stderr,
                     "emulator-lift-closure: --guard FAIL —— %zu 个 `indirect-entry` 根被其它根的静态展开"
                     "覆盖（例：",
                     covered.size());
        std::size_t shown = 0;
        for (const std::uint32_t ea : covered) {
            if (shown++ == 16) {
                std::fprintf(stderr, " …");
                break;
            }
            std::fprintf(stderr, " %08X", ea);
        }
        std::fprintf(stderr, "）\n");
        return 1;
    }
    std::printf("closure-guard: roots=%zu hard=%zu indirect=%zu covered-indirect-roots=0 => PASS\n",
                all.size(), non_indirect.size(), indirect.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    lift::suppressCrashDialogsOnce();
    lift::initConsoleUtf8();
    const std::vector<std::string> args = lift::argvUtf8(argc, argv);

    Options opt;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto needValue = [&](const char* flag, std::string* dst) -> bool {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "emulator-lift-closure: %s 需要一个值\n", flag);
                return false;
            }
            *dst = args[++i];
            return true;
        };
        if (a == "--exe") {
            if (!needValue("--exe", &opt.exe)) return 2;
        } else if (a == "--census") {
            std::string file;
            if (!needValue("--census", &file)) return 2;
            opt.census_files.push_back(file);
        } else if (a == "--prune") {
            if (!needValue("--prune", &opt.prune_file)) return 2;
        } else if (a == "--guard") {
            if (!needValue("--guard", &opt.guard_file)) return 2;
        } else if (a == "--out") {
            if (!needValue("--out", &opt.out)) return 2;
        } else if (a == "--keep-manual") {
            opt.keep_manual = true;
        } else if (a == "--verbose") {
            opt.verbose = true;
        } else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else {
            std::fprintf(stderr, "emulator-lift-closure: 未知参数：%s\n", a.c_str());
            usage();
            return 2;
        }
    }
    const bool guard_mode = !opt.guard_file.empty();
    const bool prune_mode = !opt.prune_file.empty();
    if (guard_mode) {
        // 只读守卫：不要 --out，也不要 census/prune 输入（避免把"写路径"和"判据路径"混在一个调用里）。
        if (!opt.census_files.empty() || prune_mode || !opt.out.empty()) {
            std::fprintf(stderr,
                         "emulator-lift-closure: --guard 是只读模式：⛔ 不能和 --census / --prune / --out 同用\n");
            usage();
            return 2;
        }
        if (opt.exe.empty()) {
            std::fprintf(stderr, "emulator-lift-closure: --guard 需要 --exe <PE>\n");
            usage();
            return 2;
        }
    } else {
        if (opt.exe.empty() || opt.out.empty()) {
            std::fprintf(stderr, "emulator-lift-closure: --exe / --out 都是必需的\n");
            usage();
            return 2;
        }
        if (opt.census_files.empty() == opt.prune_file.empty()) {
            std::fprintf(stderr,
                         "emulator-lift-closure: --census 与 --prune 必须**二选一**（现在%s）\n",
                         opt.census_files.empty() ? "两个都没给" : "两个都给了");
            usage();
            return 2;
        }
    }

    // ---- ③′ 手工 overlay（C3/M1）----
    // ★ `aot/closure.txt` 里有生成器**不产**的 `# why:` 行（P0 的 99 个 `ida-fn-start`，函数边界恢复的根）。
    //   ⛔ 直接 `--out` 覆盖会**静默丢掉**它们：下次 census 重建 ⇒ 那些函数被并进邻居、P0 成果无声回退，
    //   而 `--check` 仍然绿（它只校验格式/升序/可解码/在 .text/entry 在）⇒ 这是静默失效。
    //   ⇒ 现有 `--out` 里出现非派生 tag 时：要么 `--keep-manual`（原 tag 逐行带过、且仍是根），
    //     要么**拒绝写入**（exit 2）。根治办法是给本工具加 `--ida <lst>`（见 p0-review M1）。
    std::map<std::uint32_t, std::string> manual;  // EA -> 原 tag（只收生成器不产的那类）
    std::map<std::uint32_t, std::string> prune_roots;  // `--prune` 的全部旧根（EA -> 原 tag；覆盖目标）
    if (prune_mode) {
        std::string err;
        if (!readClosureTagged(opt.prune_file, &prune_roots, &err)) {
            std::fprintf(stderr, "emulator-lift-closure: --prune 读不了：%s\n", err.c_str());
            return 2;
        }
        if (prune_roots.empty()) {
            std::fprintf(stderr, "emulator-lift-closure: --prune 里一个根都没有：%s\n",
                         opt.prune_file.c_str());
            return 2;
        }
        for (const auto& kv : prune_roots) {
            if (!isDerivedWhyTag(kv.second)) manual[kv.first] = kv.second;
        }
        if (!manual.empty() && !opt.keep_manual) {
            std::fprintf(stderr,
                         "emulator-lift-closure: `%s`（--prune 输入）里有 %zu 行**手工 overlay**"
                         "（`# why:` 是生成器不产的 tag，如 `%s`）\n"
                         "  => 直接重生成会静默丢掉这些根（P0 的函数边界恢复依赖它们）；拒绝写入（exit 2）\n"
                         "  => 要保留：加 `--keep-manual`（原 tag 逐行带过、且仍是根）\n",
                         opt.prune_file.c_str(), manual.size(), manual.begin()->second.c_str());
            return 2;
        }
    }
    if (!guard_mode && !prune_mode) {
        std::error_code ec;
        const std::filesystem::path out_path(opt.out);
        if (std::filesystem::exists(out_path, ec)) {
            std::ifstream in(out_path, std::ios::binary);
            if (!in) {
                std::fprintf(stderr, "emulator-lift-closure: 读不了现有 `%s`（判断手工 overlay 用）\n",
                             opt.out.c_str());
                return 2;
            }
            std::string line;
            while (std::getline(in, line)) {
                const std::size_t first = line.find_first_not_of(" \t\r\n");
                if (first == std::string::npos || line[first] == '#') continue;
                const std::string tag = whyTagOfLine(line);
                if (tag.empty() || isDerivedWhyTag(tag)) continue;
                const std::string token = lift::aot::stripCommentAndTrim(line);
                std::uint32_t ea = 0;
                if (token.empty() || !lift::aot::strictParseEa(token, &ea)) {
                    std::fprintf(stderr,
                                 "emulator-lift-closure: 现有 `%s` 有一行不是 `0x` + 8 位十六进制：`%s`\n",
                                 opt.out.c_str(), line.c_str());
                    return 2;
                }
                manual[ea] = tag;
            }
            if (!manual.empty() && !opt.keep_manual) {
                std::fprintf(stderr,
                             "emulator-lift-closure: `%s` 里有 %zu 行**手工 overlay**"
                             "（`# why:` 是生成器不产的 tag，如 `%s`）\n"
                             "  => 直接覆盖会静默丢掉这些根（P0 的函数边界恢复依赖它们）；拒绝写入（exit 2）\n"
                             "  => 要保留：加 `--keep-manual`（原 tag 逐行带过、且仍是根）；"
                             "确认要删：先删掉这些行再重生成\n",
                             opt.out.c_str(), manual.size(), manual.begin()->second.c_str());
                return 2;
            }
        }
    }

    // ---- 输入 ①：census（**多份取并集**；D9）----
    // ★ 并集落在 `std::set` ⇒ 输出与"文件给的顺序 / 文件内部顺序"无关 ⇒ 确定性。
    std::set<std::uint32_t> census;
    std::vector<std::pair<std::string, std::size_t>> census_notes;  // (文件名, 该份的 EA 数)
    std::vector<std::pair<std::string, std::size_t>> census_added;  // (文件名, 该份新增的 EA 数)
    for (const std::string& path : opt.census_files) {
        std::set<std::uint32_t> one;
        std::string err;
        if (!readCensus(path, &one, &err)) {
            std::fprintf(stderr, "emulator-lift-closure: --census 读不了：%s\n", err.c_str());
            return 2;
        }
        if (one.empty()) {
            std::fprintf(stderr, "emulator-lift-closure: --census 里一个 EA 都没有：%s\n", path.c_str());
            return 2;
        }
        std::size_t added = 0;
        for (const std::uint32_t ea : one) {
            if (census.insert(ea).second) ++added;
        }
        census_notes.emplace_back(path, one.size());
        census_added.emplace_back(path, added);
    }

    // ---- 输入 ②：PE 字节（与 lift-gen 同一份解码器）----
    lift::GuestMemory mem;
    if (!mem.reserve()) {
        std::fprintf(stderr, "emulator-lift-closure: 预留 guest 地址空间失败：%s\n", mem.lastError());
        return 2;
    }
    lift::PeImage image;
    {
        std::string err;
        if (!lift::loadPeFile(opt.exe, &image, &err)) {
            std::fprintf(stderr, "emulator-lift-closure: 载入 PE 失败（%s）：%s\n", opt.exe.c_str(), err.c_str());
            return 2;
        }
        if (!lift::mapPeImage(mem, image, &err)) {
            std::fprintf(stderr, "emulator-lift-closure: 映射 PE 失败（%s）：%s\n", opt.exe.c_str(), err.c_str());
            return 2;
        }
    }
    lift::Decoder decoder;
    if (!decoder.ok()) {
        std::fprintf(stderr, "emulator-lift-closure: 解码器初始化失败：%s\n", decoder.lastError());
        return 4;
    }

    const std::vector<lift::aot::ExecRange> ranges = lift::aot::execRanges(image);
    if (ranges.empty()) {
        std::fprintf(stderr, "emulator-lift-closure: PE 里没有一个可执行节（%s）\n", opt.exe.c_str());
        return 2;
    }

    // ---- `--guard`：只读守卫（不写文件）----
    if (guard_mode) return runGuard(decoder, mem, opt.guard_file);

    // ---- ② 把 census 分成"本 PE 的 .text 内"与"别的 guest 模块"----
    std::set<std::uint32_t> in_text;
    std::size_t outside = 0;
    std::uint32_t outside_min = 0xFFFFFFFFu;
    std::uint32_t outside_max = 0;
    for (const std::uint32_t ea : census) {
        if (lift::aot::execRangeOf(ranges, ea) != nullptr) {
            in_text.insert(ea);
        } else {
            ++outside;
            outside_min = std::min(outside_min, ea);
            outside_max = std::max(outside_max, ea);
        }
    }

    // ---- ③ 根：entry + census 块里的 `call rel32` 目标 ----
    std::map<std::uint32_t, RootWhy> why;
    why[image.entry_ea] = RootWhy::PeEntry;

    std::size_t call_targets = 0;
    std::size_t call_outside = 0;
    std::size_t census_undecodable = 0;
    for (const std::uint32_t ea : in_text) {
        lift::Block block;
        std::string err;
        if (!decoder.decodeBlock(mem, ea, &block, &err)) {
            // census 的块 EA 是**解释器真的装过块**的地址；这里解不出来 ⇒ 解码器与 census 不一致 ⇒ 响亮失败。
            std::fprintf(stderr, "emulator-lift-closure: census 块 %08X 解码失败：%s\n", ea, err.c_str());
            ++census_undecodable;
            continue;
        }
        for (const lift::Insn& in : block.insns) {
            if (in.op != lift::Op::Call) continue;
            if (in.op0().kind != lift::OpKind::Imm) continue;
            const std::uint32_t target = lift::aot::genBranchTarget(in);
            if (lift::aot::execRangeOf(ranges, target) == nullptr) {
                // `call rel32` 的目标不在本 PE 的可执行节里：⛔ 不能当根（lift-gen 解不了那字节），
                // 但**必须报出来**，不静默。
                ++call_outside;
                if (opt.verbose) {
                    std::fprintf(stderr, "  [call-outside] %08X -> %08X（不在本 PE 的可执行节）\n", in.ea,
                                 target);
                }
                continue;
            }
            if (why.find(target) == why.end()) {
                why[target] = RootWhy::CallTarget;
                ++call_targets;
            }
        }
    }
    if (census_undecodable != 0) {
        std::fprintf(stderr, "emulator-lift-closure: census 里有 %zu 个块解不出来 ⇒ 不能派生闭包\n",
                     census_undecodable);
        return 4;
    }

    std::set<std::uint32_t> roots;
    if (prune_mode) {
        // `--prune`：旧 closure 的 hard 根（pe-entry / call-target）原样保留；手工 overlay 已在
        // `manual` 里（`--keep-manual` 带过）；旧 `indirect-entry` 根只是**覆盖目标**，不是根。
        for (const auto& kv : prune_roots) {
            if (kv.second == "pe-entry") {
                why.emplace(kv.first, RootWhy::PeEntry);
            } else if (kv.second == "call-target") {
                why.emplace(kv.first, RootWhy::CallTarget);
            }
        }
    }
    for (const auto& kv : why) roots.insert(kv.first);
    // ★ C3/M1：手工 overlay 行**仍然是根**（它们参与覆盖；丢了会让被覆盖的指令变成 IndirectEntry
    //   提升 ⇒ 整个输出被改写，不只是少 99 行）。
    for (const auto& kv : manual) roots.insert(kv.first);

    // ---- ④ 不动点：静态展开 ⇒ 每次只提升**一个**最小的 uncovered 种子 ⇒ 重展开 ----
    // ★ 不是"整批提升"：Expand 已经跟随 call 返回地址与 jcc 两臂，所以函数入口一旦成为种子，
    //   同函数的 call 返回 / jcc 落点随后被自然覆盖，不会再被提升成分量根。
    std::size_t promotions = 0;
    std::size_t covered_blocks = 0;
    std::size_t covered_insns = 0;
    std::size_t uncovered_targets = 0;
    std::size_t redundant_seeds = 0;
    std::vector<std::uint32_t> promoted_seeds;
    std::vector<std::uint32_t> dropped_seeds;
    for (;;) {
        Expand expand(decoder, mem);
        std::string err;
        std::uint32_t err_ea = 0;
        if (!expand.run(roots, &err, &err_ea)) {
            std::fprintf(stderr, "emulator-lift-closure: 静态展开解码失败 @ %08X：%s\n", err_ea, err.c_str());
            return 4;
        }
        covered_blocks = expand.leaders().size();
        covered_insns = expand.insns().size();

        // 选**最小的** uncovered 目标（⛔ 一次只提升一个；确定性）。
        std::uint32_t seed = 0;
        bool found = false;
        if (prune_mode) {
            for (const auto& kv : prune_roots) {
                if (expand.insns().find(kv.first) == expand.insns().end()) {
                    seed = kv.first;
                    found = true;
                    break;
                }
            }
        } else {
            // `in_text` 是 std::set（升序）；第一个 uncovered 就是最小 EA。
            for (const std::uint32_t ea : in_text) {
                if (expand.insns().find(ea) == expand.insns().end()) {
                    seed = ea;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            // 收敛：再数一遍（prune 档要报 `uncovered-old-roots=0`；应为 0，否则是内部不一致）。
            if (prune_mode) {
                for (const auto& kv : prune_roots) {
                    if (expand.insns().find(kv.first) == expand.insns().end()) ++uncovered_targets;
                }
                if (uncovered_targets != 0) {
                    std::fprintf(stderr,
                                 "emulator-lift-closure: --prune 收敛后仍有 %zu 个旧根未被覆盖 ⇒ 内部不一致\n",
                                 uncovered_targets);
                    return 1;
                }
            }
            break;
        }
        why[seed] = RootWhy::IndirectEntry;
        roots.insert(seed);
        promoted_seeds.push_back(seed);
        ++promotions;
        if (promotions > (prune_mode ? prune_roots.size() : census.size())) {
            std::fprintf(stderr, "emulator-lift-closure: 提升次数超过覆盖目标数 ⇒ 推导不收敛\n");
            return 1;
        }
    }

    // ---- ④′ 最小性：后补的种子可能覆盖先补的种子 ⇒ 逐个试删（仍覆盖全部目标才删）----
    // ★ 判据：被其它根静态覆盖的 `indirect-entry` 根应为 0（`--guard`）。贪心按最小 EA 顺序提升，
    //   晚补的种子可以回连到早补的种子 ⇒ 不做这一步 `--guard` 会红在那一个冗余种子上。
    //   确定性：按提升顺序（= EA 升序）试删；覆盖率只随根集缩小而单调不增 ⇒ 一次扫描即不可约。
    for (const std::uint32_t seed : promoted_seeds) {
        std::set<std::uint32_t> without = roots;
        without.erase(seed);
        Expand probe(decoder, mem);
        std::string err;
        std::uint32_t err_ea = 0;
        if (!probe.run(without, &err, &err_ea)) {
            std::fprintf(stderr, "emulator-lift-closure: 静态展开解码失败 @ %08X：%s\n", err_ea, err.c_str());
            return 4;
        }
        bool all_covered = true;
        if (prune_mode) {
            for (const auto& kv : prune_roots) {
                if (probe.insns().find(kv.first) == probe.insns().end()) {
                    all_covered = false;
                    break;
                }
            }
        } else {
            for (const std::uint32_t ea : in_text) {
                if (probe.insns().find(ea) == probe.insns().end()) {
                    all_covered = false;
                    break;
                }
            }
        }
        if (!all_covered) continue;
        roots.erase(seed);
        why.erase(seed);
        dropped_seeds.push_back(seed);
        ++redundant_seeds;
    }
    {
        std::vector<std::uint32_t> kept;
        for (const std::uint32_t seed : promoted_seeds) {
            if (why.find(seed) != why.end() && why[seed] == RootWhy::IndirectEntry) kept.push_back(seed);
        }
        promoted_seeds = std::move(kept);
    }
    // 最终读数用**删冗余后**的根集重新展开一次（确定性；覆盖块 / 指令数取最终值）。
    {
        Expand final_expand(decoder, mem);
        std::string err;
        std::uint32_t err_ea = 0;
        if (!final_expand.run(roots, &err, &err_ea)) {
            std::fprintf(stderr, "emulator-lift-closure: 静态展开解码失败 @ %08X：%s\n", err_ea, err.c_str());
            return 4;
        }
        covered_blocks = final_expand.leaders().size();
        covered_insns = final_expand.insns().size();
        if (prune_mode) {
            for (const auto& kv : prune_roots) {
                if (final_expand.insns().find(kv.first) == final_expand.insns().end()) ++uncovered_targets;
            }
            if (uncovered_targets != 0) {
                std::fprintf(stderr,
                             "emulator-lift-closure: --prune 删冗余后仍有 %zu 个旧根未被覆盖 ⇒ 内部不一致\n",
                             uncovered_targets);
                return 1;
            }
        }
    }

    // ---- ⑤ 落盘（确定性：按 EA 升序 + 固定文法；⛔ 不写路径/计数/时间戳）----
    std::string text;
    text += "# closure.txt —— Shape A 静态 lift 的**分量根**（一行一个 hex 入口 EA，升序）。\n";
    text += "#\n";
    text += "# ★ 本文件是**入库件**（可 review、可 diff、可复现），不是构建产物；派生部分的生成器 =\n";
    text += "#   `apps/emulator-lift/src/gen/closure_build.cpp`（target `emulator-lift-closure`）：\n";
    text += "#   census（实际执行过的块 EA）或 `--prune` 的旧根集（覆盖目标）+ PE 字节 ⇒ 本文件。\n";
    text += "# ★ 一行一个根 EA；`# why:` = 它为什么是根：\n";
    text += "#   · pe-entry / call-target / indirect-entry —— 生成器**派生**的三类；\n";
    text += "#   · ida-fn-start —— **手工 overlay**（P0 函数边界恢复的根）：\n";
    text += "#     由旧 closure 经 `--keep-manual` 原样带过。⛔ `closure_build` **不生成**这一类。\n";
    text += "# ★ 提升规则（`Expand` 跟随 `call` 的返回地址与 `jcc` 的两臂）：\n";
    text += "#   静态展开到不了的块 / `--prune` 目标 ⇒ **一次只提升一个最小 EA 的种子**（indirect-entry）\n";
    text += "#   并重新展开到不动点。⇒ 函数入口成为种子后，同函数的 call 返回 / jcc 落点被自然覆盖，\n";
    text += "#   不再被批量提升成分量根（旧规则会把一个函数切成入口 + 返回 + 落点多个根）。\n";
    text += "# ★ ⚠ 重生成必须**保留** `ida-fn-start` 行：加 `--keep-manual`（原 tag 逐行带过、且仍是根）；\n";
    text += "#   不加时本工具**拒绝写入**（exit 2）而不是静默丢掉。\n";
    text += "# ★ 为什么手工行必须在：P0 的函数边界恢复（跳表 case 并回 owner / S7 形状）依赖它们是\n";
    text += "#   **分量根**；丢了它们 ⇒ 那些函数被并进邻居、边界恢复静默回退，而 `--check` 仍绿。\n";
    text += "# ★ 校验：`emulator-lift-gen --check aot/closure.txt`（格式 / 升序 / 可解码 / 在 .text / entry 必在）；\n";
    text += "#   守卫：`emulator-lift-closure --guard aot/closure.txt --exe <PE>`（被其它根静态覆盖的\n";
    text += "#   `indirect-entry` 根必须为 0）。\n";
    text += "# ★ 原 census 不在仓库 ⇒ 重生成走 `--prune aot/closure.txt`：旧根集当覆盖目标、只保留 hard 根\n";
    text += "#   （pe-entry / call-target）+ 手工 overlay、贪心补最小种子，直到每个旧根都被静态展开覆盖。\n";
    text += "#   ⛔ 不写派生值（字节范围 / 指令数 / 函数名 / 调用点 EA 都能从 PE 重算）。\n";
    // ★ C3/M1：派生行 + 手工 overlay 行按 EA 升序合并（overlay 行的原 tag 逐字保留）。
    std::map<std::uint32_t, std::string> out_why;
    for (const auto& kv : why) out_why[kv.first] = whyName(kv.second);
    for (const auto& kv : manual) out_why.emplace(kv.first, kv.second);
    char line[128];
    for (const auto& kv : out_why) {
        std::snprintf(line, sizeof(line), "0x%08X  # why: %s\n", kv.first, kv.second.c_str());
        text += line;
    }
    {
        const std::filesystem::path out_path(opt.out);
        const std::filesystem::path out_dir =
            out_path.has_parent_path() ? out_path.parent_path() : std::filesystem::path(".");
        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);
        std::ofstream file(out_path, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::fprintf(stderr, "emulator-lift-closure: 写不了 `%s`\n", out_path.string().c_str());
            return 2;
        }
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        if (!file) {
            std::fprintf(stderr, "emulator-lift-closure: 写 `%s` 失败\n", out_path.string().c_str());
            return 2;
        }
    }

    // ---- ⑥ 读数 ----
    std::size_t indirect = 0;
    for (const auto& kv : why) {
        if (kv.second == RootWhy::IndirectEntry) ++indirect;
    }
    if (prune_mode) {
        std::size_t hard = manual.size();
        for (const auto& kv : why) {
            if (kv.second != RootWhy::IndirectEntry) ++hard;
        }
        std::printf(
            "closure: prune-old-roots=%zu hard=%zu manual=%zu seeds=%zu roots=%zu "
            "uncovered-old-roots=%zu redundant-seeds-dropped=%zu covered-blocks=%zu covered-insns=%zu\n",
            prune_roots.size(), hard, manual.size(), indirect, roots.size(), uncovered_targets,
            redundant_seeds, covered_blocks, covered_insns);
    } else {
        std::printf(
            "closure: census=%zu in-text=%zu outside=%zu call-target=%zu call-outside=%zu indirect=%zu "
            "roots=%zu manual=%zu redundant-seeds-dropped=%zu covered-blocks=%zu covered-insns=%zu "
            "promotions=%zu\n",
            census.size(), in_text.size(), outside, call_targets, call_outside, indirect, roots.size(),
            manual.size(), redundant_seeds, covered_blocks, covered_insns, promotions);
    }
    if (opt.verbose) {
        if (prune_mode) {
            std::printf("  prune-input=%s old-roots=%zu（全部是覆盖目标；hard 根 + 手工 overlay 保留）\n",
                        opt.prune_file.c_str(), prune_roots.size());
        } else {
            std::printf("  census-inputs=%zu（并集 %zu 个块 EA；★ 并集 ⇒ 输出与给定顺序无关）\n",
                        census_added.size(), census.size());
            for (std::size_t i = 0; i < census_added.size(); ++i) {
                std::printf("    [%zu] %s：%zu 个 EA（其中新增 %zu）\n", i, census_added[i].first.c_str(),
                            census_notes[i].second, census_added[i].second);
            }
        }
        if (manual.empty()) {
            std::printf("  manual-overlay=0（输入里没有生成器不产的 `# why:` 行）\n");
        } else {
            std::printf("  manual-overlay=%zu（`--keep-manual` 原 tag 带过；仍是根）\n", manual.size());
            for (const auto& kv : manual) {
                std::printf("    [manual] %08X  # why: %s\n", kv.first, kv.second.c_str());
            }
        }
        for (const std::uint32_t ea : promoted_seeds) {
            std::printf("    [seed] %08X  # why: indirect-entry\n", ea);
        }
        for (const std::uint32_t ea : dropped_seeds) {
            std::printf("    [seed-dropped-redundant] %08X（被其它根静态覆盖 ⇒ 不写）\n", ea);
        }
    }
    if (opt.verbose) {
        std::printf("  entry=%08X sections=", image.entry_ea);
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            std::printf("%s%s[%08X,%08X)", i == 0 ? "" : ",", ranges[i].name.c_str(), ranges[i].begin,
                        ranges[i].end);
        }
        std::printf("\n");
        if (outside != 0) {
            std::printf("  outside-range=[%08X,%08X]（别的 guest 模块；本 PE 里没有这些字节 ⇒ 不进闭包）\n",
                        outside_min, outside_max);
        }
    }
    return 0;
}
