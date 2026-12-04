// emulator-lift · **读侧 bundle 层 + 清单缺件硬错**（`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`，pure 档）
//
// 判据（红了意味着什么）：
//   ① `bundle-wins-install`：安装根与 bundle 同名 ⇒ **bundle 赢**（读到新字节），而不是玩家安装根
//      里的旧同名文件（那是"上一版汉化残留赢"的静默错）。
//   ② `shadow-beats-bundle`：再挂 `--appdata` 影子 ⇒ 影子仍压过 bundle；同时 `only_bundle` 仍从
//      bundle 读到、`only_install` 仍从安装根读到（证明是**层**，不是"整树切换"）。
//   ③ `find-merge`：三侧合并、无重名（ASCII 大小写不敏感）、按 UTF-8 字节序排序；同名项取影子那份。
//   ④ `manifest-missing-listing`：清单列 `resources/sub/a.bin`（在）+ `resources/sub/gone.bin`
//      （只在**安装根**有真文件）⇒ 仍报 **missing**。这一条钉"⛔ 不能用 `Vfs::resolve` 校验"：
//      走 resolve 的话安装根会把缺件补上 ⇒ 守卫假绿。
//   ⑤ `manifest-size-sha`：size 错 ⇒ kind=size 且不报 sha；sha 错（size 对）⇒ kind=sha256。
//   ⑥ `manifest-schema`：顶层数组 / files 缺 / `rel="../x"` / 大小写重复 / sha 非 64 hex / 空 files
//      ⇒ 各自 Fatal + fatal 非空。
//   ⑦ `bundle-not-enabled`：`setBundleDir("")` ⇒ 解析回安装根；`verifyBundleManifest` = NotEnabled。
//   ⑧ 写侧：`resolveForWrite` 对 bundle-only 文件 copy-up 的内容 = **bundle 字节**（不是空）；
//      删除 / 改名 / 建目录对 bundle-only ⇒ `install_tree=true`（shim 走既有拒绝判据）；无 appdata 的
//      旧行为分支**不**把 bundle 当写目标（`DeleteFileA` 不会删掉发行方只读件）。
//
// ★ 夹具全部自造（临时目录，照 tests/file_io.cpp 的 RAII cleanup）；⛔ 不断言真实包里的文件名 /
//   件数 / sha 字面量。`rel` 按父级裁决 = **相对 distRoot 的 POSIX 路径**（`resources/...`）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "runtime/bundle_manifest.h"
#include "interp/machine.h"
#include "runtime/sha256.h"
#include "runtime/vfs.h"
#include "win32-shim/register.h"

namespace lift {
void registerFileShims(ShimRegistry& shims);
}

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kCodeEa = 0x00401000u;
constexpr std::uint32_t kDataEa = 0x00402000u;
constexpr std::uint32_t kStubEa = 0x7FFE0200u;
constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;

std::uint32_t processId() {
#if defined(_WIN32)
    return static_cast<std::uint32_t>(::_getpid());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

fs::path pathFromUtf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

bool writeHostFile(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

std::string readHostFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool pathUnder(const fs::path& root, const std::string& candidate) {
    const fs::path r = root.lexically_normal();
    const fs::path p = pathFromUtf8(candidate).lexically_normal();
    auto ri = r.begin();
    auto pi = p.begin();
    for (; ri != r.end(); ++ri, ++pi) {
        if (pi == p.end() || *ri != *pi) return false;
    }
    return true;
}

std::string shaOf(const std::string& data) {
    return lift::toHex(lift::sha256(data.data(), data.size()));
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    for (const char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string fileEntry(const std::string& rel, const std::string& sha, std::uint64_t size) {
    return "{\"rel\":\"" + jsonEscape(rel) + "\",\"sha256\":\"" + sha + "\",\"size\":" +
           std::to_string(size) + "}";
}

bool writeManifestRaw(const fs::path& bundle, const std::string& text) {
    return writeHostFile(bundle / "manifest.json", text);
}

bool writeManifest(const fs::path& bundle, const std::vector<std::string>& entries) {
    std::string files;
    for (const std::string& e : entries) {
        if (!files.empty()) files += ",";
        files += e;
    }
    return writeManifestRaw(bundle, "{\"schema\":1,\"product\":\"AmayuiCN\",\"version\":\"v-test\","
                                    "\"platform\":\"test\",\"files\":[" +
                                        files + "]}\n");
}

// ★ 最小 guest 调用夹具（只装 **DeleteFileA**）：证明无 `--appdata` 的写路径**不**把 bundle 当写目标。
//   照 tests/file_io.cpp 的 Fixture 裁到最小。
struct Asm {
    std::vector<std::uint8_t> b;
    std::uint32_t currentEa() const { return kCodeEa + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    }
    void pushImm(std::uint32_t v) {
        u8(0x68);
        u32(v);
    }
    void callRel(std::uint32_t target) {
        const auto at = static_cast<std::int32_t>(currentEa());
        const auto rel = static_cast<std::int32_t>(target) - (at + 5);
        u8(0xE8);
        u32(static_cast<std::uint32_t>(rel));
    }
    void ret() { u8(0xC3); }
};

struct ShimFixture {
    lift::Machine m;
    std::string err;
    bool ok = true;
    std::uint32_t data_cursor = kDataEa;

    explicit ShimFixture(const std::string& game_dir) {
        ok = m.initBare(&err) && m.prepareStack(&err);
        if (!ok) return;
        lift::registerFileShims(m.shims());
        lift::registerSyncShims(m.shims());
        lift::ShimDef* def = m.shims().findMutable("kernel32", "DeleteFileA");
        if (!def) {
            ok = false;
            err = "shim 没注册：kernel32!DeleteFileA";
            return;
        }
        def->stub_ea = kStubEa;
        m.vfs().setGameDir(game_dir);
        m.vfs().setGuestRoot("C:\\lift-game");
        m.vfs().setGuestCwd("C:\\lift-game");
        m.cache().installShim(kStubEa, def->id);
    }

    std::uint32_t put(const void* p, std::size_t n) {
        const std::uint32_t ea = data_cursor;
        data_cursor = (data_cursor + static_cast<std::uint32_t>(n) + 15u) & ~15u;
        ok = ok && m.placeData(ea, p, n, &err);
        return ea;
    }
    std::uint32_t cstr(const std::string& s) { return put(s.c_str(), s.size() + 1); }

    std::uint32_t call(const std::string& shim, const std::vector<std::uint32_t>& args) {
        if (!ok) return 0;
        if (shim != "DeleteFileA") {
            lift_test::failf(__FILE__, __LINE__, "本夹具只装 DeleteFileA（要的是 %s）", shim.c_str());
            return 0;
        }
        m.cache().clear();
        m.cache().installShim(kStubEa, m.shims().findMutable("kernel32", "DeleteFileA")->id);
        m.cpu().esp() = m.layout().stack_top - 4u;
        m.mem().wr32(m.cpu().esp(), 0xFFFFFFFFu);
        Asm a;
        for (auto it = args.rbegin(); it != args.rend(); ++it) a.pushImm(*it);
        a.callRel(kStubEa);
        a.ret();
        ok = ok && m.placeCode(kCodeEa, a.b.data(), a.b.size(), &err);
        m.cpu().eip = kCodeEa;
        if (!ok) return 0;
        lift::RunOptions o;
        o.until_ea = 0xFFFFFFFFu;
        o.max_insns = 10000;
        const lift::RunResult r = m.run(o);
        LIFT_CHECK(r.reason == lift::StopReason::UntilEa);
        return m.cpu().eax();
    }
};

}  // namespace

int main() {
    using namespace lift_test;

    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec) / ("lift-bundle-layer-" + std::to_string(processId()));
    if (ec) {
        std::fprintf(stderr, "[bundle-layer] 取宿主临时目录失败：%s\n", ec.message().c_str());
        return 1;
    }
    fs::remove_all(tmp, ec);
    ec.clear();
    if (!fs::create_directories(tmp, ec) || ec) {
        std::fprintf(stderr, "[bundle-layer] 建临时目录 \"%s\" 失败：%s\n", pathToUtf8(tmp).c_str(),
                     ec.message().c_str());
        return 1;
    }
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{tmp};

    const fs::path install = tmp / "install";
    const fs::path bundle = tmp / "resources";
    const fs::path appdata = tmp / "appdata";
    const std::string install_text = pathToUtf8(install);
    const std::string bundle_text = pathToUtf8(bundle);
    const std::string appdata_text = pathToUtf8(appdata);
    const std::string tmp_text = pathToUtf8(tmp);

    // 安装根（"玩家安装树"，只读来源）
    LIFT_CHECK(writeHostFile(install / "sub" / "a.bin", "OLD"));
    LIFT_CHECK(writeHostFile(install / "sub" / "c.bin", "INSTALL-C"));
    LIFT_CHECK(writeHostFile(install / "sub" / "only_install.bin", "INSTALL-ONLY"));
    // bundle（发行方只读件）
    LIFT_CHECK(writeHostFile(bundle / "sub" / "a.bin", "NEW"));
    LIFT_CHECK(writeHostFile(bundle / "sub" / "c.bin", "BUNDLE-C"));
    LIFT_CHECK(writeHostFile(bundle / "sub" / "only_bundle.bin", "BUNDLE-ONLY"));
    LIFT_CHECK(writeHostFile(bundle / "sub" / "only_bundle2.bin", "BUNDLE-ONLY-2"));
    LIFT_CHECK(writeHostFile(bundle / "sub" / "onlybundledir" / "x.bin", "DIR-ONLY"));
    // 影子（引擎自己写的）
    LIFT_CHECK(writeHostFile(appdata / "Game" / "sub" / "a.bin", "SHADOW"));
    LIFT_CHECK(writeHostFile(appdata / "Game" / "sub" / "only_shadow.bin", "SHADOW-ONLY"));
    // bundle **之外**的条目（方案 A：`fonts/…` ⇒ distRoot + rel 直接读）
    LIFT_CHECK(writeHostFile(tmp / "fonts" / "x.ttf", "FONT"));

    lift::Vfs vfs;
    vfs.setGameDir(install_text);
    vfs.setGuestRoot("C:\\lift-game");
    vfs.setGuestCwd("C:\\lift-game");
    vfs.setBundleDir(bundle_text);
    LIFT_CHECK(vfs.bundleEnabled());
    LIFT_CHECK(vfs.bundleDir() == pathToUtf8(bundle.lexically_normal()));

    // ---------------- ① bundle 赢安装根 ----------------
    {
        g_current_case = "bundle-wins-install";
        std::string host;
        std::string err;
        LIFT_CHECK(vfs.resolve("sub\\a.bin", &host, &err, /*must_exist=*/true, /*resolve_case=*/true));
        LIFT_CHECK(pathUnder(bundle, host));
        LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "NEW");
        LIFT_CHECK(readHostFile(install / "sub" / "a.bin") == "OLD");  // 安装根一个字节都没动
        if (!err.empty()) std::fprintf(stderr, "[case] %s: err=%s\n", g_current_case, err.c_str());
    }

    // ---------------- ② 影子仍压过 bundle；层不是整树切换 ----------------
    {
        g_current_case = "shadow-beats-bundle";
        vfs.setAppDataDir(appdata_text);
        std::string host;
        std::string err;
        LIFT_CHECK(vfs.resolve("sub\\a.bin", &host, &err, true, true));
        LIFT_CHECK(pathUnder(appdata / "Game", host));
        LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "SHADOW");
        LIFT_CHECK(vfs.resolve("sub\\only_bundle.bin", &host, &err, true, true));
        LIFT_CHECK(pathUnder(bundle, host));
        LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "BUNDLE-ONLY");
        LIFT_CHECK(vfs.resolve("sub\\only_install.bin", &host, &err, true, true));
        LIFT_CHECK(pathUnder(install, host));
        LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "INSTALL-ONLY");
        LIFT_CHECK(vfs.resolve("sub\\only_shadow.bin", &host, &err, true, true));
        LIFT_CHECK(pathUnder(appdata / "Game", host));
    }

    // ---------------- ③ find() 三侧合并 ----------------
    {
        g_current_case = "find-merge";
        std::vector<lift::HostDirEntry> entries;
        std::string err;
        LIFT_CHECK(vfs.find("sub\\*.*", &entries, &err));
        std::vector<std::string> names;
        for (const lift::HostDirEntry& e : entries) names.push_back(e.name);
        const std::vector<std::string> expected = {"a.bin", "c.bin", "only_bundle.bin",
                                                   "only_bundle2.bin", "only_install.bin",
                                                   "only_shadow.bin", "onlybundledir"};
        if (names != expected) {
            std::fprintf(stderr, "[case] find-merge names:");
            for (const std::string& n : names) std::fprintf(stderr, " \"%s\"", n.c_str());
            std::fprintf(stderr, "\n");
        }
        LIFT_CHECK(names == expected);  // 无重名 + 按 UTF-8 字节序
        for (const lift::HostDirEntry& e : entries) {
            if (e.name == "a.bin") {
                LIFT_CHECK(e.is_file);
                LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(e.size), 6u);  // 影子那份 "SHADOW"
            }
            if (e.name == "onlybundledir") LIFT_CHECK(e.is_dir);  // 只在 bundle 里存在的目录
        }
    }

    // 清单 helper：一个真实条目 = bundle 里的相对 rel（方案 A：相对 distRoot）
    const std::string a_entry = fileEntry("resources/sub/a.bin", shaOf("NEW"), 3);
    const std::string font_entry = fileEntry("fonts/x.ttf", shaOf("FONT"), 4);

    // ---------------- ④ 清单缺件必须走 bundle 专用解析 ----------------
    {
        g_current_case = "manifest-missing-listing";
        // 安装根里放一份"真文件"：走 `Vfs::resolve` 就会被它补上 ⇒ 这一条专门钉 ⛔ 不能用 resolve。
        LIFT_CHECK(writeHostFile(install / "sub" / "gone.bin", "GONE"));
        LIFT_CHECK(writeManifest(bundle, {a_entry, fileEntry("resources/sub/gone.bin", shaOf("GONE"), 4)}));
        const lift::BundleManifestReport rep = lift::verifyBundleManifest(vfs, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Fatal);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.entries), 2u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.problems.size()), 1u);
        if (rep.problems.size() == 1) {
            LIFT_CHECK(rep.problems[0].kind == "missing");
            LIFT_CHECK(rep.problems[0].rel == "resources/sub/gone.bin");
            LIFT_CHECK(rep.problems[0].detail.find("bundle") != std::string::npos);
        }
    }

    // ---------------- ⑤ size / sha256 的 kind 不混 ----------------
    {
        g_current_case = "manifest-size-sha";
        LIFT_CHECK(writeManifest(bundle, {fileEntry("resources/sub/a.bin", shaOf("NEW"), 999)}));
        lift::BundleManifestReport rep = lift::verifyBundleManifest(vfs, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Fatal);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.problems.size()), 1u);
        if (rep.problems.size() == 1) {
            LIFT_CHECK(rep.problems[0].kind == "size");
            LIFT_CHECK(rep.problems[0].detail.find("sha256") == std::string::npos);
        }
        LIFT_CHECK(writeManifest(bundle, {fileEntry("resources/sub/a.bin", shaOf("WRONG"), 3)}));
        rep = lift::verifyBundleManifest(vfs, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Fatal);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.problems.size()), 1u);
        if (rep.problems.size() == 1) LIFT_CHECK(rep.problems[0].kind == "sha256");
        // 正确清单（bundle 条目 + bundle 之外的 fonts 条目）⇒ Ok + 一行 readout 所需的读数。
        // ★ 两种 dist_root 写法（有 / 无尾分隔符）都必须 Ok：`lexically_normal()` 保留尾分隔符，
        //   前缀判定不去掉它会静默把 `fonts/…` 判成"在资源根之外"。
        LIFT_CHECK(writeManifest(bundle, {a_entry, font_entry}));
        rep = lift::verifyBundleManifest(vfs, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Ok);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.total_bytes), 7u);  // 3 + 4
        rep = lift::verifyBundleManifest(vfs, tmp_text + "/");
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Ok);
        // bundle 之外的缺件同样要报 missing
        LIFT_CHECK(writeManifest(bundle, {fileEntry("fonts/gone.ttf", shaOf("X"), 1)}));
        rep = lift::verifyBundleManifest(vfs, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::Fatal);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(rep.problems.size()), 1u);
        if (rep.problems.size() == 1) LIFT_CHECK(rep.problems[0].kind == "missing");
    }

    // ---------------- ⑥ schema 硬错 ----------------
    {
        g_current_case = "manifest-schema";
        const std::string sha = shaOf("X");
        auto expectFatal = [&](const std::string& label, const std::string& text) {
            LIFT_CHECK(writeManifestRaw(bundle, text));
            const lift::BundleManifestReport r = lift::verifyBundleManifest(vfs, tmp_text);
            const bool good = r.status == lift::BundleManifestStatus::Fatal && !r.fatal.empty();
            if (!good) {
                std::fprintf(stderr, "[case] manifest-schema/%s: status=%d fatal=\"%s\"\n",
                             label.c_str(), static_cast<int>(r.status), r.fatal.c_str());
            }
            LIFT_CHECK(good);
        };
        expectFatal("top-array", "[]\n");
        expectFatal("files-missing", "{\"schema\":1}\n");
        expectFatal("rel-dotdot",
                    "{\"schema\":1,\"files\":[{\"rel\":\"../x\",\"sha256\":\"" + sha +
                        "\",\"size\":0}]}\n");
        expectFatal("rel-dup-case",
                    "{\"schema\":1,\"files\":[" +
                        fileEntry("resources/sub/a.bin", sha, 3) + "," +
                        fileEntry("Resources/SUB/A.BIN", sha, 3) + "]}\n");
        expectFatal("sha-not-hex",
                    "{\"schema\":1,\"files\":[{\"rel\":\"resources/sub/a.bin\",\"sha256\":\"abc\","
                    "\"size\":3}]}\n");
        expectFatal("files-empty", "{\"schema\":1,\"files\":[]}\n");
        expectFatal("schema-bad", "{\"schema\":2,\"files\":[]}\n");
    }

    // ---------------- ⑦ setBundleDir("") 关闭 ----------------
    {
        g_current_case = "bundle-not-enabled";
        lift::Vfs off;
        off.setGameDir(install_text);
        off.setGuestRoot("C:\\lift-game");
        off.setGuestCwd("C:\\lift-game");
        off.setBundleDir("");
        LIFT_CHECK(!off.bundleEnabled());
        LIFT_CHECK(off.bundleDir().empty());
        std::string host;
        std::string err;
        LIFT_CHECK(off.resolve("sub\\a.bin", &host, &err, true, true));
        LIFT_CHECK(pathUnder(install, host));
        LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "OLD");
        const lift::BundleManifestReport rep = lift::verifyBundleManifest(off, tmp_text);
        LIFT_CHECK(rep.status == lift::BundleManifestStatus::NotEnabled);
        LIFT_CHECK(rep.path.empty());
        LIFT_CHECK(rep.problems.empty());
    }

    // ---------------- ⑧ 写侧：copy-up 来源 / bundle-only 的拒绝判据 ----------------
    {
        g_current_case = "write-side";
        lift::Vfs w;
        w.setGameDir(install_text);
        w.setGuestRoot("C:\\lift-game");
        w.setGuestCwd("C:\\lift-game");
        w.setBundleDir(bundle_text);
        const fs::path wapp = tmp / "wapp";
        w.setAppDataDir(pathToUtf8(wapp));

        // ① copy-up 的内容来源 = **bundle**（bundle 里有的文件，安装根没有）
        {
            lift::VfsWriteOptions opts;
            opts.copy_up = true;
            opts.create_parents = true;
            std::string host;
            bool install_tree = true;
            std::string err;
            LIFT_CHECK(w.resolveForWrite("sub\\only_bundle.bin", &host, &install_tree, &err, opts));
            LIFT_CHECK(!install_tree);
            LIFT_CHECK(pathUnder(wapp / "Game", host));
            LIFT_CHECK(readHostFile(pathFromUtf8(host)) == "BUNDLE-ONLY");  // ⛔ 不是空文件
        }
        // ② bundle-only 的删除 / 建目录 ⇒ install_tree=true（shim 的既有拒绝判据）
        {
            lift::VfsWriteOptions opts;
            std::string host;
            bool install_tree = false;
            std::string err;
            LIFT_CHECK(w.resolveForWrite("sub\\only_bundle2.bin", &host, &install_tree, &err, opts));
            LIFT_CHECK(install_tree);  // 只读来源 ⇒ shim 拒绝 / 按已存在处理
            bool ok_dir = w.resolveForWrite("sub\\onlybundledir", &host, &install_tree, &err, opts);
            LIFT_CHECK(ok_dir);
            LIFT_CHECK(install_tree);
        }
        // ③ 没有 appdata 的旧行为分支：⛔ 不把 bundle 当写目标（VfsAccess::Write）
        {
            lift::Vfs legacy;
            legacy.setGameDir(install_text);
            legacy.setGuestRoot("C:\\lift-game");
            legacy.setGuestCwd("C:\\lift-game");
            legacy.setBundleDir(bundle_text);
            std::string host;
            bool install_tree = false;
            std::string err;
            lift::VfsWriteOptions opts;
            LIFT_CHECK(legacy.resolveForWrite("sub\\only_bundle.bin", &host, &install_tree, &err, opts));
            LIFT_CHECK(install_tree);
            LIFT_CHECK(pathUnder(install, host));
            LIFT_CHECK(!pathUnder(bundle, host));
        }
    }
    // ④ shim 级：无 appdata 的 `DeleteFileA` 不能删掉 bundle 里的只读件
    {
        g_current_case = "write-shim-no-appdata";
        ShimFixture f(install_text);
        LIFT_CHECK(f.ok);
        if (!f.ok) std::fprintf(stderr, "[case] %s: 夹具失败：%s\n", g_current_case, f.err.c_str());
        f.m.vfs().setBundleDir(bundle_text);
        const fs::path victim = bundle / "sub" / "only_bundle.bin";
        LIFT_CHECK(fs::exists(victim));
        const std::uint32_t p = f.cstr("sub\\only_bundle.bin");
        LIFT_CHECK_EQ_U32(f.call("DeleteFileA", {p}), 0u);  // 安装根没有 ⇒ FileNotFound，不是"删掉 bundle"
        LIFT_CHECK(fs::exists(victim));                       // 发行方只读件还在
        LIFT_CHECK(!fs::exists(install / "sub" / "only_bundle.bin"));
    }

    return finish("bundle-layer");
}
