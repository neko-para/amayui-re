// emulator-lift · **bundle 清单缺件 ⇒ exit 2**（CLI 级 + 真子进程；`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）
//
// 判据（红了意味着什么）：
//   ① 显式 `--bundle-dir resources` + 清单里列一个 bundle 里**不存在**的件 ⇒ 子进程 exit 2，
//      输出含**缺件名**与 `清单`，且**不是** `未知参数`（flag 真的被接受）。
//   ② 对照组：同一 argv 去掉 `--bundle-dir`（dev 形态，distRoot 下没有 `<distRoot>/resources`）⇒
//      输出**不含** `清单`，而是走到 pin 失败（同 exit 2、**不同原因**）。这一条证明"不是任何失败都
//      打印清单"（否则 ① 的绿只是"所有 exit 2 都长一样"）。
//   ③ 无 GPU 的机器：子进程在 GPU 段先 exit 2 ⇒ `LIFT_SKIP_IF_NO_GPU` 判 SKIP 77
//      （⛔ 不许把"无 GPU 的 exit 2"当成本用例通过）。
//
// ★ 夹具：临时 `dist/{resources/{manifest.json,keep.bin},fonts/Amayui-CN_cnjp.ttf}` +
//   `game/AGE.EXE` + 一份**自造的合法 PE** 当 `--exe`（pin 必然不符 ⇒ 对照组 exit 2）。
//   ⛔ 不依赖游戏资产 / 不读真包清单；⛔ 不断言真实文件名（keep / gone 都是夹具自造的）。
// ★ 子进程 = **复制到临时 dist 的产品 exe**（distRoot = 临时 dist ⇒ `--bundle-dir resources`
//   相对 distRoot 解析，且"bundle_dir 必须在资源根之下"成立；⛔ 不往 `out/` 写环境件）。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "check.h"
#include "runtime/sha256.h"
#include "support/subprocess.h"
#include "subprocess_skip.h"

namespace {

namespace fs = std::filesystem;

bool writeBytes(const fs::path& p, const void* data, std::size_t n) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(n));
    return out.good();
}

bool writeText(const fs::path& p, const std::string& text) {
    return writeBytes(p, text.data(), text.size());
}

std::string shaOf(const std::string& data) {
    return lift::toHex(lift::sha256(data.data(), data.size()));
}

void wr16(std::vector<std::uint8_t>& b, std::size_t off, std::uint16_t v) {
    b[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void wr32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
}

// 最小但**能被 `parsePeImage` 接受**的 32 位 PE（无节 / 无导入）。
// ★ 为什么不用空文件：`loadImage` **先解析 PE 再核对 pin**；空文件会 exit 1（"载入 PE 失败"），
//   而对照组要的是一条 **exit 2 的 pin 失败**（与缺件 exit 2 区分）。
std::vector<std::uint8_t> makeMinimalPe() {
    std::vector<std::uint8_t> b(0x200, 0);
    b[0] = 'M';
    b[1] = 'Z';
    wr32(b, 0x3C, 0x40);  // e_lfanew
    b[0x40 + 0] = 'P';
    b[0x40 + 1] = 'E';
    b[0x40 + 2] = 0;
    b[0x40 + 3] = 0;
    wr16(b, 0x40 + 4, 0x014Cu);   // Machine = i386
    wr16(b, 0x40 + 6, 0);         // NumberOfSections
    wr16(b, 0x40 + 20, 0x00E0u);  // SizeOfOptionalHeader（PE32 标准）
    const std::size_t opt = 0x40 + 24;
    wr16(b, opt + 0, 0x010Bu);    // PE32
    wr32(b, opt + 16, 0x1000u);   // AddressOfEntryPoint
    wr32(b, opt + 28, 0x00400000u);  // ImageBase
    wr32(b, opt + 56, 0x2000u);   // SizeOfImage
    wr32(b, opt + 60, 0x200u);    // SizeOfHeaders
    wr32(b, opt + 72, 0x100000u); // SizeOfStackReserve
    return b;
}

std::string fileEntry(const std::string& rel, const std::string& sha, std::uint64_t size) {
    return "{\"rel\":\"" + rel + "\",\"sha256\":\"" + sha + "\",\"size\":" + std::to_string(size) +
           "}";
}

lift_test::ChildResult spawn(const fs::path& exe, const fs::path& cwd,
                             const std::vector<std::string>& argv) {
    lift_test::ChildOptions opts;
    opts.cwd = cwd;
    opts.timeout = std::chrono::milliseconds(60000);
    return lift_test::runChild(exe, argv, opts);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;

    if (argc < 2) {
        LIFT_SKIP("需要 CTest 传 <emulator-lift-aot>（见 CMakeLists 的 bundle-manifest-exit2）");
    }
    const fs::path exe_src = fs::path(argv[1]);
    LIFT_CHECK(fs::exists(exe_src));

    std::error_code ec;
    const fs::path root =
        fs::temp_directory_path(ec) / ("lift-bundle-cli-" + std::to_string(processId()));
    fs::remove_all(root, ec);
    ec.clear();
    fs::create_directories(root, ec);
    if (ec) {
        std::fprintf(stderr, "[bundle-cli] 建临时目录失败：%s\n", ec.message().c_str());
        return 1;
    }
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{root};

    // ---- 夹具：dist（资源根）+ game + 自造 PE ----
    const fs::path dist = root / "dist";
    const fs::path resources = dist / "resources";
    const fs::path game = root / "game";
    // ★ BIN/AGF 摊平在 bundle 根（与 `tools/package.mjs` 的发行布局一致；⛔ 不再有 BIN/AGF 子目录）。
    LIFT_CHECK(fs::create_directories(resources / "age", ec) || !ec);
    LIFT_CHECK(fs::create_directories(dist / "fonts", ec) || !ec);
    LIFT_CHECK(fs::create_directories(game, ec) || !ec);

    const std::string keep = "KEEP";
    LIFT_CHECK(writeText(resources / "keep.bin", keep));
    const std::string font = "NOT-A-REAL-TTF";
    LIFT_CHECK(writeText(dist / "fonts" / "Amayui-CN_cnjp.ttf", font));
    LIFT_CHECK(writeText(game / "AGE.EXE", "GAME"));

    // 清单：keep.bin（在）+ gone.bin（**不在**）+ 字体（在，且不在 bundle 之下 ⇒ distRoot + rel）。
    const std::string manifest =
        "{\"schema\":1,\"product\":\"AmayuiCN\",\"version\":\"v-test\",\"platform\":\"test\","
        "\"files\":[" +
        fileEntry("resources/keep.bin", shaOf(keep), keep.size()) + "," +
        fileEntry("fonts/Amayui-CN_cnjp.ttf", shaOf(font), font.size()) + "," +
        fileEntry("resources/gone.bin", shaOf("GONE"), 4) + "]}\n";
    LIFT_CHECK(writeText(resources / "manifest.json", manifest));

    // `--exe`：自造的合法 PE（pin 必然不符）。
    const std::vector<std::uint8_t> pe = makeMinimalPe();
    LIFT_CHECK(writeBytes(resources / "age" / "FAKE.EXE", pe.data(), pe.size()));

    // 产品 exe 复制到 dist ⇒ distRoot = dist（不是 out/）。
    const fs::path copied_exe = dist / "emulator-lift-aot";
    fs::copy_file(exe_src, copied_exe, fs::copy_options::overwrite_existing, ec);
    LIFT_CHECK(!ec);
    fs::permissions(copied_exe, fs::status(exe_src, ec).permissions(), ec);
    LIFT_CHECK(!ec);

    const std::string fake_exe = lift_test::pathToUtf8(resources / "age" / "FAKE.EXE");
    const std::string game_dir = lift_test::pathToUtf8(game);
    const std::string font_arg = lift_test::pathToUtf8(dist / "fonts" / "Amayui-CN_cnjp.ttf");

    // ---------------- ① 缺件 ⇒ exit 2 + 缺件名 + `清单` ----------------
    {
        g_current_case = "bundle-manifest-exit2";
        const std::vector<std::string> args = {
            "--exe", fake_exe, "--game-dir", game_dir, "--bundle-dir", "resources",
            "--font-face", font_arg, "--present", "headless"};
        const ChildResult r = spawn(copied_exe, root, args);
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_SKIP_IF_NO_GPU(r.exit_code, r.text());
        const std::string text = r.text();
        if (r.exit_code != 2) std::fprintf(stderr, "[case] exit=%d\n%s\n", r.exit_code, text.c_str());
        LIFT_CHECK_EQ_I64(r.exit_code, 2);
        LIFT_CHECK(text.find("gone.bin") != std::string::npos);
        LIFT_CHECK(text.find("清单") != std::string::npos);
        LIFT_CHECK(text.find("未知参数") == std::string::npos);
        LIFT_CHECK(text.find("拒绝启动") != std::string::npos);
    }

    // ---------------- ② 对照组：不给 --bundle-dir ⇒ 不含 `清单`（pin 失败，同 exit 2）----------------
    {
        g_current_case = "bundle-manifest-control";
        const std::vector<std::string> args = {"--exe", fake_exe, "--game-dir", game_dir,
                                               "--font-face", font_arg, "--present", "headless"};
        // ★ 用**原始**产品 exe（distRoot = out/，没有 `out/resources/manifest.json`）⇒ dev 形态：
        //   bundle 未启用、零新增输出；随后 loadImage 因 pin 不符 exit 2。
        const ChildResult r = spawn(exe_src, root, args);
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_SKIP_IF_NO_GPU(r.exit_code, r.text());
        const std::string text = r.text();
        if (r.exit_code != 2) std::fprintf(stderr, "[case] exit=%d\n%s\n", r.exit_code, text.c_str());
        LIFT_CHECK_EQ_I64(r.exit_code, 2);
        LIFT_CHECK(text.find("清单") == std::string::npos);
        LIFT_CHECK(text.find("pin") != std::string::npos);
    }

    return finish("bundle-manifest-cli");
}
