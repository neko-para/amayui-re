// age_engine_cli: product CLI over the fixed in-repo PE and install tree.
//
//   age_engine_cli --appdata <path> [--present window|hidden]
//
// The PE path (corpus/assets/age/AGE.EXE__dumped.sectfix.EXE) and the
// read-only install root (links/install) are compiled in from the repository
// root; neither has a command-line override.  The only path-shaped knob is
// --appdata, which selects the writable VFS overlay.  It is resolved against
// the current working directory, created when missing, and rejected when it
// equals or overlaps the install tree (a write through the overlay must never
// be able to reach the install tree).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "functions.hpp"
#include "loader/pe_image.h"
#include "runtime/arena_stack.h"
#include "runtime/audio.h"
#include "runtime/audio_policy.h"
#include "runtime/boot_loader.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/shim_profile.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

#if defined(_WIN32)
void log_crash_report(const char* tag, PEXCEPTION_POINTERS info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    const auto base =
        reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto rip =
        reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    std::fprintf(stderr,
                 "\n[age_engine_cli] %s code=0x%08lX rip=0x%llX rva=0x%llX",
                 tag,
                 static_cast<unsigned long>(code),
                 static_cast<unsigned long long>(rip),
                 static_cast<unsigned long long>(rip - base));
    if (code == EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->NumberParameters >= 2) {
        std::fprintf(stderr, " access=%s addr=0x%llX",
                     info->ExceptionRecord->ExceptionInformation[0] == 0
                         ? "read"
                         : "write",
                     static_cast<unsigned long long>(
                         info->ExceptionRecord->ExceptionInformation[1]));
    }
    std::fprintf(stderr, "\n");
    void* frames[32] = {};
    const USHORT count = CaptureStackBackTrace(0, 32, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const auto addr = reinterpret_cast<std::uintptr_t>(frames[i]);
        HMODULE mod = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(addr), &mod) &&
            mod == reinterpret_cast<HMODULE>(base)) {
            std::fprintf(stderr, "  #%02u rva=0x%llX\n",
                         static_cast<unsigned>(i),
                         static_cast<unsigned long long>(addr - base));
        } else {
            std::fprintf(stderr, "  #%02u addr=0x%llX (ext)\n",
                         static_cast<unsigned>(i),
                         static_cast<unsigned long long>(addr));
        }
    }
    std::fflush(stderr);
}

LONG CALLBACK cli_crash_veh(PEXCEPTION_POINTERS info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_STACK_OVERFLOW) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    log_crash_report("crash", info);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

LONG WINAPI cli_unhandled_filter(PEXCEPTION_POINTERS info) {
    log_crash_report("unhandled", info);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

namespace fs = std::filesystem;

constexpr const char* kUsage =
    "usage: age_engine_cli --appdata <path> [--present window|hidden]\n"
    "                           [--audio off|sdl] [--sound]\n"
    "                           [--audio-dump <path>]\n"
    "\n"
    "  --appdata <path>   writable appdata overlay root (required; also\n"
    "                     accepted as --appdata=<path>)\n"
    "  --present <mode>   window (default): create and show the SDL window;\n"
    "                     hidden: create the SDL window but keep it hidden\n"
    "                     (also accepted as --present=<mode>)\n"
    "  --audio <mode>     off (default): no audio output; sdl: SDL3 audio\n"
    "                     device output (also accepted as --audio=<mode>)\n"
    "  --sound            unmute the audio delivery point (default muted)\n"
    "  --audio-dump <p>   write a 48 kHz/S16/2ch WAV to <p> (device-free path;\n"
    "                     also accepted as --audio-dump=<p>)\n"
    "  -h, --help         print this usage and exit\n";

void print_usage(std::FILE* stream) {
    std::fputs(kUsage, stream);
}

int usage_error(const char* reason) {
    std::fprintf(stderr, "age_engine_cli: %s\n", reason);
    print_usage(stderr);
    return 2;
}

int fatal(const char* what, const std::string& detail) {
    std::fprintf(stderr, "age_engine_cli: %s: %s\n", what, detail.c_str());
    std::fflush(stderr);
    return 1;
}

std::string path_text(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

#if defined(_WIN32)
std::wstring fold_case(std::wstring text) {
    for (wchar_t& ch : text) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return text;
}
#endif

bool same_component(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    return fold_case(a.native()) == fold_case(b.native());
#else
    return a.native() == b.native();
#endif
}

// True when `candidate` equals `base` or is a descendant of it.  Both paths
// are expected to be absolute and normalized already.
bool same_or_within(const fs::path& base, const fs::path& candidate) {
    auto base_it = base.begin();
    auto candidate_it = candidate.begin();
    for (; base_it != base.end(); ++base_it, ++candidate_it) {
        if (candidate_it == candidate.end()) {
            return false;
        }
        if (!same_component(*base_it, *candidate_it)) {
            return false;
        }
    }
    return true;
}

struct BootContext {
    std::uint32_t result = 0;
    bool returned = false;
    int exit_code = 0;
};

void boot_entry(void* raw) {
    auto* context = static_cast<BootContext*>(raw);
    try {
        age::runtime::GuestProfScope guest_root;
        context->result = age::generated::guest_fn_004EDBDE();
        context->returned = true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "\n[age_engine_cli] unhandled std::exception: %s\n",
                     e.what());
        std::fflush(stderr);
        context->exit_code = 4;
    } catch (...) {
        std::fprintf(stderr, "\n[age_engine_cli] unhandled unknown C++ exception\n");
        std::fflush(stderr);
        context->exit_code = 4;
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool have_appdata = false;
    std::string appdata_arg;
    bool have_present = false;
    bool present_window = true;
    age::runtime::AudioMode audio_mode = age::runtime::AudioMode::Off;
    bool sound = false;
    std::string dump_path;
    bool have_dump = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(stdout);
            return 0;
        }
        if (arg == "--appdata") {
            if (have_appdata) {
                return usage_error("duplicate --appdata");
            }
            if (i + 1 >= argc) {
                return usage_error("--appdata requires a path");
            }
            if (std::string_view(argv[i + 1]).starts_with("--")) {
                return usage_error("--appdata requires a path");
            }
            appdata_arg = argv[++i];
            if (appdata_arg.empty()) {
                return usage_error("--appdata must not be empty");
            }
            have_appdata = true;
            continue;
        }
        if (arg == "--present" || arg.starts_with("--present=")) {
            if (have_present) {
                return usage_error("duplicate --present");
            }
            std::string mode;
            if (arg == "--present") {
                if (i + 1 >= argc) {
                    return usage_error("--present requires window or hidden");
                }
                mode = argv[++i];
            } else {
                mode = arg.substr(std::string_view("--present=").size());
            }
            if (mode == "window") {
                present_window = true;
            } else if (mode == "hidden") {
                present_window = false;
            } else {
                return usage_error("--present must be window or hidden");
            }
            have_present = true;
            continue;
        }
        if (arg == "--audio" || arg.starts_with("--audio=")) {
            std::string value;
            if (arg == "--audio") {
                if (i + 1 >= argc) {
                    return usage_error("--audio requires off or sdl");
                }
                value = argv[++i];
            } else {
                value = arg.substr(std::string_view("--audio=").size());
            }
            const age::runtime::AudioModeParse parsed =
                age::runtime::parseAudioMode(value.c_str());
            if (!parsed.ok) {
                return usage_error(parsed.error != nullptr ? parsed.error
                                                           : "invalid --audio value");
            }
            audio_mode = parsed.mode;
            continue;
        }
        if (arg == "--sound") {
            sound = true;
            continue;
        }
        if (arg == "--audio-dump" || arg.starts_with("--audio-dump=")) {
            if (have_dump) {
                return usage_error("duplicate --audio-dump");
            }
            if (arg == "--audio-dump") {
                if (i + 1 >= argc || std::string_view(argv[i + 1]).starts_with("--")) {
                    return usage_error("--audio-dump requires a path");
                }
                dump_path = argv[++i];
            } else {
                dump_path = arg.substr(std::string_view("--audio-dump=").size());
            }
            if (dump_path.empty()) {
                return usage_error("--audio-dump requires a non-empty path");
            }
            have_dump = true;
            continue;
        }
        constexpr std::string_view kAppdataEquals = "--appdata=";
        if (arg.compare(0, kAppdataEquals.size(), kAppdataEquals) == 0) {
            if (have_appdata) {
                return usage_error("duplicate --appdata");
            }
            appdata_arg = arg.substr(kAppdataEquals.size());
            if (appdata_arg.empty()) {
                return usage_error("--appdata must not be empty");
            }
            have_appdata = true;
            continue;
        }
        return usage_error("unknown argument");
    }
    if (!have_appdata) {
        return usage_error("--appdata is required");
    }

    const fs::path repo_root = fs::path(AGE_ENGINE_REPO_ROOT);
    const fs::path exe_path =
        repo_root / "corpus/assets/age/AGE.EXE__dumped.sectfix.EXE";
    const fs::path install_dir = repo_root / "links/install";

    std::error_code ec;
    if (!fs::is_regular_file(exe_path, ec)) {
        const std::string reason = ec ? ec.message() : "missing or not a file";
        return fatal("PE asset unavailable",
                     path_text(exe_path) + " (" + reason + ")");
    }
    if (!fs::is_directory(install_dir, ec)) {
        const std::string reason = ec ? ec.message() : "missing or not a directory";
        return fatal("install root unavailable",
                     path_text(install_dir) + " (" + reason + ")");
    }

    fs::path appdata_abs = fs::absolute(fs::path(appdata_arg), ec);
    if (ec) {
        return fatal("cannot resolve --appdata", ec.message());
    }
    appdata_abs = appdata_abs.lexically_normal();

    // NOTE: on Windows std::filesystem::status(path, ec) may report a
    // missing path through ec, so use the non-error-code exists() (which
    // returns false for a missing path) and catch only real failures.
    bool appdata_exists = false;
    try {
        appdata_exists = fs::exists(appdata_abs);
    } catch (const fs::filesystem_error& error_fs) {
        return fatal("cannot inspect --appdata",
                     path_text(appdata_abs) + " (" + error_fs.what() + ")");
    }
    if (appdata_exists) {
        const bool appdata_is_dir = fs::is_directory(appdata_abs, ec);
        if (ec) {
            return fatal("cannot inspect --appdata",
                         path_text(appdata_abs) + " (" + ec.message() + ")");
        }
        if (!appdata_is_dir) {
            return fatal("--appdata exists and is not a directory",
                         path_text(appdata_abs));
        }
    }

    // Resolve the install root and the prospective overlay before creating
    // anything: a bad --appdata that points into the install tree must be
    // rejected without mkdir having already written there.
    const fs::path install_canon = fs::weakly_canonical(install_dir, ec);
    if (ec) {
        return fatal("cannot normalize install root", ec.message());
    }
    const fs::path appdata_canon = fs::weakly_canonical(appdata_abs, ec);
    if (ec) {
        return fatal("cannot normalize --appdata", ec.message());
    }
    if (same_or_within(install_canon, appdata_canon) ||
        same_or_within(appdata_canon, install_canon)) {
        return fatal("--appdata must not equal, contain, or live under the "
                     "read-only install root",
                     "appdata=" + path_text(appdata_canon) +
                         " install=" + path_text(install_canon));
    }

    if (!appdata_exists) {
        fs::create_directories(appdata_abs, ec);
        if (ec) {
            return fatal("cannot create --appdata",
                         path_text(appdata_abs) + " (" + ec.message() + ")");
        }
        if (!fs::is_directory(appdata_abs, ec)) {
            const std::string reason =
                ec ? ec.message() : "created path is not a directory";
            return fatal("--appdata unusable",
                         path_text(appdata_abs) + " (" + reason + ")");
        }
    }

    age::engine::loader::PeImage pe;
    std::string error;
    if (!age::engine::loader::load_pe_file(path_text(exe_path), pe, &error)) {
        return fatal("cannot load PE", path_text(exe_path) + ": " + error);
    }

    using namespace age::engine::boot;
    age::runtime::ProcessState process(kGuestHeapBase, kGuestHeapSize);
    process.host().set_show_window_enabled(present_window);
    process.set_guest_fn_lookup(
        &age::generated::dispatch::resolve_guest_call);
    process.vfs().set_install_root(install_canon);
    process.vfs().set_appdata_root(appdata_canon);

    const std::uint32_t heap = process.memory().virtual_alloc(
        kGuestHeapBase, kGuestHeapSize,
        age::runtime::MemoryArena::AllocMode::Reserve,
        age::runtime::MemoryProtection::ReadWrite);
    if (heap != kGuestHeapBase) {
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "want 0x%08X got 0x%08X",
                      static_cast<unsigned>(kGuestHeapBase),
                      static_cast<unsigned>(heap));
        return fatal("guest heap reserve failed", detail);
    }

    auto stack = age::runtime::HostStack::create(
        process.memory(), kHostStackHint,
        age::runtime::kDefaultHostStackUsableBytes);
    if (!stack.has_value()) {
        char detail[128];
        std::snprintf(detail, sizeof(detail), "hint=0x%08X usable=%u bytes",
                      static_cast<unsigned>(kHostStackHint),
                      static_cast<unsigned>(
                          age::runtime::kDefaultHostStackUsableBytes));
        return fatal("arena host stack creation failed", detail);
    }
    const age::runtime::HostStackSpec stack_spec = stack->spec();

    MappedPeImage mapped;
    if (!map_pe_image(pe, process.memory(), &mapped, &error)) {
        stack->release(process.memory());
        return fatal("PE mapping failed", error);
    }

    auto thread = process.create_thread();
    GuestTebInit teb;
    if (!initialize_guest_teb(process.memory(), mapped, stack_spec.hi_ea,
                              stack_spec.lo_ea, stack_spec.guard_ea, *thread,
                              &teb, &error)) {
        stack->release(process.memory());
        return fatal("guest TEB/PEB initialization failed", error);
    }
    thread->ensure_frame_stack();

    std::printf("[age_engine_cli] repo_root=%s\n",
                path_text(repo_root).c_str());
    std::printf("[age_engine_cli] pe_path=%s sha256=%s\n",
                path_text(exe_path).c_str(), pe.sha256.c_str());
    std::printf("[age_engine_cli] install_dir=%s\n",
                path_text(install_canon).c_str());
    std::printf("[age_engine_cli] appdata_dir=%s\n",
                path_text(appdata_canon).c_str());
    std::printf("[age_engine_cli] pe_entry=0x%08X\n",
                static_cast<unsigned>(mapped.entry_ea));
    std::printf("[age_engine_cli] image_base=0x%08X "
                "size_of_image=0x%08X\n",
                static_cast<unsigned>(mapped.image_base),
                static_cast<unsigned>(mapped.size_of_image));
    std::printf("[age_engine_cli] arena base=0x%llX stack=[0x%08X,0x%08X) "
                "guard=0x%08X\n",
                static_cast<unsigned long long>(
                    reinterpret_cast<std::uintptr_t>(process.memory().base())),
                static_cast<unsigned>(stack_spec.lo_ea),
                static_cast<unsigned>(stack_spec.hi_ea),
                static_cast<unsigned>(stack_spec.guard_ea));
    std::printf("[age_engine_cli] guest teb=0x%08X peb=0x%08X "
                "heap=[0x%08X,0x%08X)\n",
                static_cast<unsigned>(teb.teb_ea),
                static_cast<unsigned>(teb.peb_ea),
                static_cast<unsigned>(kGuestHeapBase),
                static_cast<unsigned>(kGuestHeapBase + kGuestHeapSize));
    std::printf("[age_engine_cli] present=%s\n",
                present_window ? "window" : "hidden");
    std::fflush(stdout);

    std::string audio_error;
    if (!process.audio().configure(audio_mode, dump_path, sound, &audio_error)) {
        return fatal("audio configure failed", audio_error);
    }
    if (!process.audio().begin(&audio_error)) {
        return fatal("audio begin failed", audio_error);
    }

#if defined(_WIN32)
    AddVectoredExceptionHandler(1, &cli_crash_veh);
    SetUnhandledExceptionFilter(&cli_unhandled_filter);
#endif
    BootContext context;
    const char* env_prof = std::getenv("AGE_SHIM_PROF");
    if (env_prof != nullptr && env_prof[0] != '\0' && env_prof[0] != '0') {
        age::runtime::init_shim_profile(true);
    }
    stack->run(*thread, &boot_entry, &context);
    age::runtime::finish_and_print_shim_profile();
    process.audio().end();
    if (process.audio().audioRequested()) {
        process.audio().dumpSummary(stderr);
        std::fflush(stderr);
    }
    if (context.returned) {
        std::printf("age_engine_cli: PE entry returned 0x%08X\n",
                    static_cast<unsigned>(context.result));
        std::fflush(stdout);
    }
    stack->release(process.memory());
    return context.exit_code;
}
