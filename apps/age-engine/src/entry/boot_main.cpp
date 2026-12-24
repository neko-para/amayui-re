// age_engine_boot: M0 standard CRT entry driver.
//
//   age_engine_boot <AGE.EXE path>
//
// Loads the PE at its fixed image_base into the 4 GiB MemoryArena, reserves
// the guest heap, creates the arena-backed host stack, initializes the minimal
// guest TEB/PEB, binds a ThreadCtx, switches to the arena stack, and calls the
// PE entry point (0x004EDBDE `start`) — the standard CRT startup chain, not a
// direct WinMain shortcut.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "functions.hpp"
#include "loader/pe_image.h"
#include "runtime/arena_stack.h"
#include "runtime/boot_loader.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace {

struct BootContext {
    age::runtime::ThreadCtx* thread = nullptr;
};

void boot_entry(void* raw) {
    auto* context = static_cast<BootContext*>(raw);
    const std::uint32_t result = age::generated::guest_fn_004EDBDE();
    std::fprintf(stderr, "age-engine boot: PE entry returned 0x%08X\n",
                 static_cast<unsigned>(result));
    std::fflush(stderr);
}

[[noreturn]] void boot_fatal(const char* what, const std::string& detail) {
    std::fprintf(stderr, "age-engine boot: %s: %s\n", what, detail.c_str());
    std::fflush(stderr);
    std::abort();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 &&
        (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
        std::printf("usage: age_engine_boot <AGE.EXE path>\n");
        return 0;
    }
    if (argc != 2) {
        std::fprintf(stderr, "usage: age_engine_boot <AGE.EXE path>\n");
        return 2;
    }

    const char* const exe_path = argv[1];
    age::engine::loader::PeImage pe;
    std::string error;
    if (!age::engine::loader::load_pe_file(exe_path, pe, &error)) {
        std::fprintf(stderr, "age-engine boot: cannot load '%s': %s\n",
                     exe_path, error.c_str());
        return 1;
    }

    using namespace age::engine::boot;
    age::runtime::ProcessState process(kGuestHeapBase, kGuestHeapSize);
    process.set_guest_fn_lookup(
        &age::generated::dispatch::resolve_guest_call);
    const std::uint32_t heap = process.memory().virtual_alloc(
        kGuestHeapBase, kGuestHeapSize,
        age::runtime::MemoryArena::AllocMode::Reserve,
        age::runtime::MemoryProtection::ReadWrite);
    if (heap != kGuestHeapBase) {
        char detail[96];
        std::snprintf(detail, sizeof(detail), "want 0x%08X got 0x%08X",
                      static_cast<unsigned>(kGuestHeapBase),
                      static_cast<unsigned>(heap));
        boot_fatal("guest heap reserve failed", detail);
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
        boot_fatal("arena host stack creation failed", detail);
    }
    const age::runtime::HostStackSpec stack_spec = stack->spec();

    MappedPeImage mapped;
    if (!map_pe_image(pe, process.memory(), &mapped, &error)) {
        std::fprintf(stderr, "age-engine boot: %s\n", error.c_str());
        return 1;
    }

    auto thread = process.create_thread();
    GuestTebInit teb;
    if (!initialize_guest_teb(process.memory(), mapped, stack_spec.hi_ea,
                              stack_spec.lo_ea, stack_spec.guard_ea, *thread,
                              &teb, &error)) {
        boot_fatal("guest TEB/PEB initialization failed", error);
    }
    thread->ensure_frame_stack();

    std::printf("[age-engine] exe=%s sha256=%s\n", exe_path,
                pe.sha256.c_str());
    std::printf("[age-engine] image_base=0x%08X entry=0x%08X "
                "size_of_image=0x%08X\n",
                static_cast<unsigned>(mapped.image_base),
                static_cast<unsigned>(mapped.entry_ea),
                static_cast<unsigned>(mapped.size_of_image));
    std::printf("[age-engine] arena base=0x%llX stack=[0x%08X,0x%08X) "
                "guard=0x%08X\n",
                static_cast<unsigned long long>(
                    reinterpret_cast<std::uintptr_t>(process.memory().base())),
                static_cast<unsigned>(stack_spec.lo_ea),
                static_cast<unsigned>(stack_spec.hi_ea),
                static_cast<unsigned>(stack_spec.guard_ea));
    std::printf("[age-engine] guest teb=0x%08X peb=0x%08X "
                "heap=[0x%08X,0x%08X)\n",
                static_cast<unsigned>(teb.teb_ea),
                static_cast<unsigned>(teb.peb_ea),
                static_cast<unsigned>(kGuestHeapBase),
                static_cast<unsigned>(kGuestHeapBase + kGuestHeapSize));
    std::printf("[age-engine] entry=crt ea=0x%08X\n",
                static_cast<unsigned>(mapped.entry_ea));
    std::fflush(stdout);

    BootContext context;
    context.thread = thread.get();
    stack->run(*thread, &boot_entry, &context);
    stack->release(process.memory());
    return 0;
}
