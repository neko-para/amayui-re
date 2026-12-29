// Hand-written host ("host_override") body for the MSVC CRT image-section
// predicate:
//   __IsNonwritableInCurrentImage  0x00505240
//     (unsigned char const* pTarget) -> int (u32 EAX)
// and for the CRT initializer-table walker:
//   __initterm_e  0x004EE130
//     (int (__cdecl* const* pfbegin, int (__cdecl* const* pfend)) -> int
//   __cinit  0x004EE154
//     (std::uint32_t initFloatingPrecision) -> std::uint32_t
//
// The guest function validates the fixed AGE.EXE image at 0x00400000, resolves
// pTarget - ImageBase through the section table, and returns whether the
// section was found.  cdecl: one 32-bit stack argument, caller cleanup, EAX
// result.  Every header and section-table read goes through the checked
// MemoryArena helpers, so an invalid image or pointer returns 0 rather than
// faulting.
//
// Byte-faithful note: the original instructions at 0x005052AA / 0x005052AD are
// `shr eax, 0x1F` followed by `mov eax, 1` (raw bytes 8b 40 24 c1 e8 1f
// b8 01 00 00 00 at 0x005052A7).  The `mov eax, 1` overwrites the writable-bit
// shift result, so the real function returns 1 whenever a section matches --
// IMAGE_SCN_MEM_WRITE does not affect the result.  This body keeps that exact
// byte-level behavior (guard anchor: 0x005052A7).

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"
#include "runtime/os_state.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace age::generated {
namespace {

using ::age::runtime::MemoryArena;

constexpr std::uint32_t kImageBase = 0x00400000u;
constexpr std::uint16_t kDosMagic = 0x5A4Du;        // "MZ"
constexpr std::uint32_t kPeSignature = 0x00004550u; // "PE\0\0"
constexpr std::uint16_t kPe32Magic = 0x010Bu;
constexpr std::uint32_t kSectionHeaderSize = 40u;
constexpr std::uint32_t kSectionVirtualSizeOffset = 0x08u;
constexpr std::uint32_t kSectionVirtualAddressOffset = 0x0Cu;

// Reads through the checked guest-memory helpers; false when the header RVA
// does not wrap into the image base, is unmapped, or is unreadable.
bool read_header_u16(const MemoryArena& memory, std::uint32_t rva,
                     std::uint16_t* out) {
    if (rva > 0xFFFFFFFFu - kImageBase) return false;
    const auto value = memory.rd16(kImageBase + rva);
    if (!value.has_value()) return false;
    *out = *value;
    return true;
}

bool read_header_u32(const MemoryArena& memory, std::uint32_t rva,
                     std::uint32_t* out) {
    if (rva > 0xFFFFFFFFu - kImageBase) return false;
    const auto value = memory.rd32(kImageBase + rva);
    if (!value.has_value()) return false;
    *out = *value;
    return true;
}

// Mirrors __ValidateImageBase (0x005051B0): DOS magic, PE signature at
// e_lfanew, and OptionalHeader.Magic == PE32 (0x10B).
bool validate_image_base(const MemoryArena& memory) {
    std::uint16_t dos_magic = 0;
    if (!read_header_u16(memory, 0x00u, &dos_magic) ||
        dos_magic != kDosMagic) {
        return false;
    }
    std::uint32_t pe_rva = 0;
    if (!read_header_u32(memory, 0x3Cu, &pe_rva)) return false;
    std::uint32_t signature = 0;
    if (!read_header_u32(memory, pe_rva, &signature) ||
        signature != kPeSignature) {
        return false;
    }
    if (pe_rva > 0xFFFFFFFFu - 0x18u) return false;
    std::uint16_t optional_magic = 0;
    if (!read_header_u16(memory, pe_rva + 0x18u, &optional_magic) ||
        optional_magic != kPe32Magic) {
        return false;
    }
    return true;
}

// Mirrors __FindPESection (0x005051F0): section headers start at
// nt_headers + 0x18 + SizeOfOptionalHeader and match on the unsigned 32-bit
// range [VirtualAddress, VirtualAddress + VirtualSize).  The guest code uses
// 32-bit additions, so the range test below keeps that wrap behavior.
bool rva_in_section(const MemoryArena& memory, std::uint32_t rva) {
    std::uint32_t pe_rva = 0;
    if (!read_header_u32(memory, 0x3Cu, &pe_rva)) return false;
    if (pe_rva > 0xFFFFFFFFu - 0x18u) return false;
    std::uint16_t section_count = 0;
    if (!read_header_u16(memory, pe_rva + 0x06u, &section_count)) return false;
    std::uint16_t optional_size = 0;
    if (!read_header_u16(memory, pe_rva + 0x14u, &optional_size)) return false;

    const std::uint64_t table_rva64 =
        static_cast<std::uint64_t>(pe_rva) + 0x18u + optional_size;
    if (table_rva64 > 0xFFFFFFFFull) return false;
    const std::uint64_t table_rva = table_rva64;

    for (std::uint32_t index = 0; index < section_count; ++index) {
        const std::uint64_t header_rva64 =
            table_rva + static_cast<std::uint64_t>(index) * kSectionHeaderSize;
        if (header_rva64 > 0xFFFFFFFFull - 0x10u) return false;
        const std::uint32_t header_rva = static_cast<std::uint32_t>(header_rva64);
        std::uint32_t virtual_size = 0;
        std::uint32_t virtual_address = 0;
        if (!read_header_u32(memory, header_rva + kSectionVirtualSizeOffset,
                             &virtual_size) ||
            !read_header_u32(memory,
                             header_rva + kSectionVirtualAddressOffset,
                             &virtual_address)) {
            return false;
        }
        const std::uint32_t section_end = virtual_address + virtual_size;
        if (rva >= virtual_address && rva < section_end) return true;
    }
    return false;
}

std::uint32_t is_nonwritable_in_current_image(std::uint32_t p_target) {
    if (p_target < kImageBase) return 0u;
    const MemoryArena& memory = ::age::runtime::current_process().memory();
    if (!validate_image_base(memory)) return 0u;
    // The guest body applies `shr eax, 0x1F` to Characteristics and then
    // unconditionally overwrites EAX with 1 (0x005052AD); a matching section
    // therefore always returns 1 regardless of IMAGE_SCN_MEM_WRITE.
    if (!rva_in_section(memory, p_target - kImageBase)) return 0u;
    return 1u;
}

// Mirrors __initterm_e (0x004EE130): walk the 4-byte slots in
// [pf_begin, pf_end), skip null slots, call each non-null `u32 (void)` entry
// and stop at the first non-zero result.  The guest loop tests `cur < pf_end`
// with 32-bit pointer arithmetic; this keeps the same increment/wrap shape.
// A guest read fault has no guest exception channel here, so it aborts loudly
// with the faulting slot address instead of silently treating it as null.
std::uint32_t initterm_e(std::uint32_t pf_begin, std::uint32_t pf_end) {
    const MemoryArena& memory = ::age::runtime::current_process().memory();
    std::uint32_t ret = 0u;
    for (std::uint32_t cur = pf_begin; cur < pf_end && ret == 0u;
         cur += 4u) {
        const auto fn_ea = memory.rd32(cur);
        if (!fn_ea.has_value()) {
            std::fprintf(stderr,
                         "age-engine host_fn __initterm_e: unreadable guest "
                         "pointer slot at 0x%08X\n",
                         static_cast<unsigned>(cur));
            std::fflush(stderr);
            std::abort();
        }
        if (*fn_ea != 0u) {
            auto fn = ::age::runtime::dynamic_dispatch::resolve_fn<
                std::uint32_t()>(*fn_ea);
            ret = fn();
        }
    }
    return ret;
}

std::uint32_t read_global_u32(const MemoryArena& memory,
                               std::uint32_t address) {
    const auto value = memory.rd32(address);
    if (!value.has_value()) {
        std::fprintf(stderr,
                     "age-engine host_fn __cinit: unreadable guest dword "
                     "at 0x%08X\n",
                     static_cast<unsigned>(address));
        std::fflush(stderr);
        std::abort();
    }
    return *value;
}

}  // namespace

std::uint32_t guest_fn_00505240(std::uint32_t arg0) {
    // __IsNonwritableInCurrentImage(unsigned char* pTarget)
    return is_nonwritable_in_current_image(arg0);
}

std::uint32_t guest_fn_004EE130(std::uint32_t arg0, std::uint32_t arg1) {
    // __initterm_e(int (__cdecl** pfbegin, int (__cdecl** pfend))
    return initterm_e(arg0, arg1);
}

// The generated prototype carries the modeled incoming ECX as its first C++
// parameter; `arg0` is the single stack argument ([ebp+8]).
std::uint32_t guest_fn_004EE154(std::uint32_t ecx, std::uint32_t arg0) {
    // __cinit(std::uint32_t initFloatingPrecision)
    const MemoryArena& memory = ::age::runtime::current_process().memory();

    // 0x004EE159 cmp dword ptr [0x0052FDA0], 0
    if (read_global_u32(memory, 0x0052FDA0u) != 0u) {
        // 0x004EE167 call __IsNonwritableInCurrentImage(0x0052FDA0)
        if (guest_fn_00505240(0x0052FDA0u) != 0u) {
            // 0x004EE171 push dword ptr [ebp+8]
            // 0x004EE174 call dword ptr [0x0052FDA0]
            const std::uint32_t target = read_global_u32(memory, 0x0052FDA0u);
            auto fn = ::age::runtime::dynamic_dispatch::resolve_fn<
                std::uint32_t(std::uint32_t)>(target);
            (void)fn(arg0);
            ecx = arg0;  // 0x004EE17A pop ecx (caller cleanup)
        }
    }

    // 0x004EE17B call __initp_misc_cfltcvt_tab (0x004F2502)
    (void)guest_fn_004F2502(ecx);

    // 0x004EE180 push 0x0051D588; 0x004EE185 push 0x0051D568;
    // 0x004EE18A call __initterm_e (0x004EE130)
    const std::uint32_t initterm_ret =
        guest_fn_004EE130(0x0051D568u, 0x0051D588u);
    if (initterm_ret != 0u) return initterm_ret;  // 0x004EE191 jne 0x4EE1E9

    // 0x004EE197 push 0x0050449E; 0x004EE19C call _atexit (0x004E873D)
    (void)guest_fn_004E873D(0x0050449Eu);

    // 0x004EE1A1..0x004EE1BF: inline _initterm over the C++ initializer
    // table [0x0051D520, 0x0051D564); NULL entries are skipped.
    for (std::uint32_t cur = 0x0051D520u; cur < 0x0051D564u; cur += 4u) {
        const std::uint32_t fn_ea = read_global_u32(memory, cur);
        if (fn_ea != 0u) {
            auto fn = ::age::runtime::dynamic_dispatch::resolve_fn<
                std::uint32_t()>(fn_ea);
            (void)fn();
        }
    }

    // 0x004EE1C1 cmp dword ptr [0x0055F2FC], 0;
    // 0x004EE1CC call __IsNonwritableInCurrentImage(0x0055F2FC);
    // 0x004EE1DB..0x004EE1E1 push 0; push 2; push 0; call dword ptr [0x55F2FC]
    if (read_global_u32(memory, 0x0055F2FCu) != 0u &&
        guest_fn_00505240(0x0055F2FCu) != 0u) {
        const std::uint32_t target = read_global_u32(memory, 0x0055F2FCu);
        auto fn = ::age::runtime::dynamic_dispatch::resolve_fn<
            std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t)>(
            target);
        (void)fn(0u, 2u, 0u);
    }

    // 0x004EE1E7 xor eax, eax
    return 0u;
}

// MSVC CRT static initializer for
//   std::tr1::shared_ptr<__ExceptionPtr> __ExceptionPtr::m_badAllocExceptionPtr
// at 0x0055F170 (8 bytes: object pointer + refcount control block pointer).
// The guest thunk (0x0051C2A9) calls __ExceptionPtr::_InitBadAllocException and
// registers the atexit destructor 0x0051C423.  The host initializer only clears
// the shared_ptr; the normal path does not trigger bad_alloc.  Returns 0u.
std::uint32_t guest_fn_0051C2A9() {
    // 0x0055F170 = m_badAllocExceptionPtr._Ptr
    // 0x0055F174 = m_badAllocExceptionPtr._Rep
    rt::wr32(0x0055F170u, 0u);
    rt::wr32(0x0055F174u, 0u);
    return 0u;
}

// MSVC CRT stack-buffer overrun handler:
//   ___report_gsfailure  0x004F0F4F
// Tail-called by __security_check_cookie (0x004E73EB) when ecx differs from
// the global security cookie at 0x00559A68.  Prints a diagnostic and aborts.
std::uint32_t guest_fn_004F0F4F(std::uint32_t ecx, std::uint32_t edx,
                                std::uint32_t ebx, std::uint32_t esi,
                                std::uint32_t edi, std::uint32_t arg0) {
    (void)edx;
    (void)ebx;
    (void)esi;
    (void)edi;
    (void)arg0;
    const auto cookie =
        ::age::runtime::current_process().memory().rd32(0x00559A68u);
    std::fprintf(stderr,
                 "age-engine host_fn ___report_gsfailure (0x004F0F4F): "
                 "stack security check cookie mismatch "
                 "(ecx=0x%08X expected=0x%08X)\n",
                 static_cast<unsigned>(ecx),
                 static_cast<unsigned>(cookie.value_or(0u)));
    std::fflush(stderr);
    std::abort();
}

// MSVC CRT security cookie check:
//   __security_check_cookie  0x004E73EB
// Compares ecx against the global security cookie at 0x00559A68 and aborts
// via ___report_gsfailure on mismatch.  Returns 0u on match (or if the
// cookie slot is not yet mapped).
std::uint32_t guest_fn_004E73EB(std::uint32_t ecx) {
    const auto cookie =
        ::age::runtime::current_process().memory().rd32(0x00559A68u);
    if (!cookie.has_value() || ecx == *cookie) {
        return 0u;
    }
    return guest_fn_004F0F4F(ecx, 0u, 0u, 0u, 0u, 0u);
}

// Explicit fail-closed stubs for core MSVC CRT SEH/EH runtime primitives
// (crt_eh_runtime). Any call aborts loudly with reason=seh_unimplemented.
namespace {
[[noreturn]] void seh_unimplemented(std::uint32_t ea, const char* name) {
    std::fprintf(stderr, "func=0x%08X name=%s reason=seh_unimplemented\n",
                 static_cast<unsigned>(ea), name);
    std::fflush(stderr);
    std::abort();
}
}  // namespace

std::uint32_t guest_fn_00505AF0(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x00505AF0u, "__except1");
}

std::uint32_t guest_fn_004F1230() {
    seh_unimplemented(0x004F1230u, "__SEH_prolog4");
}

std::uint32_t guest_fn_00505F40() {
    seh_unimplemented(0x00505F40u, "__local_unwind4");
}

std::uint32_t guest_fn_004EFAF5() {
    seh_unimplemented(0x004EFAF5u, "__EH_prolog3_catch_GS");
}

std::uint32_t guest_fn_00506935() {
    seh_unimplemented(0x00506935u, "__local_unwind2");
}

std::uint32_t guest_fn_004EFABF() {
    seh_unimplemented(0x004EFABFu, "__EH_prolog3_GS");
}

std::uint32_t guest_fn_004EFA89() {
    seh_unimplemented(0x004EFA89u, "__EH_prolog3_catch");
}

std::uint32_t guest_fn_004EFA56() {
    seh_unimplemented(0x004EFA56u, "__EH_prolog3");
}

std::uint32_t guest_fn_004EFB2E() {
    seh_unimplemented(0x004EFB2Eu, "__EH_epilog3");
}

std::uint32_t guest_fn_004F1275() {
    seh_unimplemented(0x004F1275u, "__SEH_epilog4");
}

std::uint32_t guest_fn_004E7007(std::uint32_t arg0, std::uint32_t arg1) {
    (void)arg0;
    (void)arg1;
    seh_unimplemented(0x004E7007u, "_JumpToContinuation(void *,EHRegistrationNode *)");
}

std::uint32_t guest_fn_004E7039(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    seh_unimplemented(0x004E7039u, "sub_4E7039");
}

std::uint32_t guest_fn_004E7094(std::uint32_t eax, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)eax;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x004E7094u, "___CxxFrameHandler3");
}

std::uint32_t guest_fn_004E70CA(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x004E70CAu, "CatchGuardHandler(EHExceptionRecord *,CatchGuardRN *,void *,void *)");
}

std::uint32_t guest_fn_004E70FD(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3, std::uint32_t arg4, std::uint32_t arg5, std::uint32_t arg6) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    (void)arg5;
    (void)arg6;
    seh_unimplemented(0x004E70FDu, "_CallSETranslator(EHExceptionRecord *,EHRegistrationNode *,void *,void *,_s_FuncInfo const *,int,EHRegistrationNode *)");
}

std::uint32_t guest_fn_004E71D4(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x004E71D4u, "TranslatorGuardHandler(EHExceptionRecord *,TranslatorGuardRN *,void *,void *)");
}

std::uint32_t guest_fn_004E7273(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3, std::uint32_t arg4) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    seh_unimplemented(0x004E7273u, "_GetRangeOfTrysToCheck(_s_FuncInfo const *,int,int,uint *,uint *)");
}

std::uint32_t guest_fn_004E7339(std::uint32_t arg0) {
    (void)arg0;
    seh_unimplemented(0x004E7339u, "__FindAndUnlinkFrame");
}

std::uint32_t guest_fn_004E7480(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x004E7480u, "__alloca_probe");
}

std::uint32_t guest_fn_004EEB20(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x004EEB20u, "__alloca_probe_16");
}

std::uint32_t guest_fn_004EEB36(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x004EEB36u, "__alloca_probe_8");
}

std::uint32_t guest_fn_004EFD38(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x004EFD38u, "___FrameUnwindToState");
}

std::uint32_t guest_fn_004EFEE8(std::uint32_t edi, std::uint32_t arg0) {
    (void)edi;
    (void)arg0;
    seh_unimplemented(0x004EFEE8u, "IsInExceptionSpec(EHExceptionRecord *,_s_ESTypeList const *)");
}

std::uint32_t guest_fn_004EFF5E(std::uint32_t arg0) {
    (void)arg0;
    seh_unimplemented(0x004EFF5Eu, "CallUnexpected(_s_ESTypeList const *)");
}

std::uint32_t guest_fn_004F0143(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x004F0143u, "___BuildCatchObjectHelper");
}

std::uint32_t guest_fn_004F02C2(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x004F02C2u, "___BuildCatchObject");
}

std::uint32_t guest_fn_004F03C2(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3, std::uint32_t arg4, std::uint32_t arg5, std::uint32_t arg6, std::uint32_t arg7) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    (void)arg5;
    (void)arg6;
    (void)arg7;
    seh_unimplemented(0x004F03C2u, "FindHandlerForForeignException(EHExceptionRecord *,EHRegistrationNode *,_CONTEXT *,void *,_s_FuncInfo const *,int,int,EHRegistrationNode *)");
}

std::uint32_t guest_fn_004F04C9(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3, std::uint32_t arg4, std::uint32_t arg5, std::uint32_t arg6, std::uint32_t arg7) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    (void)arg5;
    (void)arg6;
    (void)arg7;
    seh_unimplemented(0x004F04C9u, "FindHandler(EHExceptionRecord *,EHRegistrationNode *,_CONTEXT *,void *,_s_FuncInfo const *,uchar,int,EHRegistrationNode *)");
}

std::uint32_t guest_fn_004F0F00(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x004F0F00u, "_CallSettingFrame(x,x,x)");
}

std::uint32_t guest_fn_004F1290(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x004F1290u, "SEH_505240");
}

std::uint32_t guest_fn_004F142E(std::uint32_t esi, std::uint32_t edi, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)esi;
    (void)edi;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x004F142Eu, "__call_reportfault");
}

std::uint32_t guest_fn_004FA18A(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    seh_unimplemented(0x004FA18Au, "__XcptFilter");
}

std::uint32_t guest_fn_00505BBA(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint64_t arg2, std::uint64_t arg4, std::uint64_t arg6, std::uint32_t arg8) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg4;
    (void)arg6;
    (void)arg8;
    seh_unimplemented(0x00505BBAu, "__except2");
}

std::uint32_t guest_fn_00506016() {
    seh_unimplemented(0x00506016u, "_seh_longjmp_unwind4(x)");
}

std::uint32_t guest_fn_00506032(std::uint32_t ecx, std::uint32_t edx) {
    (void)ecx;
    (void)edx;
    seh_unimplemented(0x00506032u, "_EH4_CallFilterFunc(x,x)");
}

std::uint32_t guest_fn_00506049(std::uint32_t ecx, std::uint32_t edx) {
    (void)ecx;
    (void)edx;
    seh_unimplemented(0x00506049u, "_EH4_TransferToHandler(x,x)");
}

std::uint32_t guest_fn_0050607B(std::uint32_t ecx, std::uint32_t edx) {
    (void)ecx;
    (void)edx;
    seh_unimplemented(0x0050607Bu, "_EH4_LocalUnwind(x,x,x,x)");
}

std::uint32_t guest_fn_005068D0(std::uint32_t arg0) {
    (void)arg0;
    seh_unimplemented(0x005068D0u, "__global_unwind2");
}

std::uint32_t guest_fn_005068F0() {
    seh_unimplemented(0x005068F0u, "__unwind_handler");
}

std::uint32_t guest_fn_005069DC(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x005069DCu, "__NLG_Notify1");
}

std::uint32_t guest_fn_005069E5(std::uint32_t ecx, std::uint32_t eax, std::uint32_t arg0) {
    (void)ecx;
    (void)eax;
    (void)arg0;
    seh_unimplemented(0x005069E5u, "__NLG_Notify");
}

std::uint32_t guest_fn_00506A04() {
    seh_unimplemented(0x00506A04u, "__NLG_Call");
}

std::uint32_t guest_fn_00506F87(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x00506F87u, "__87except");
}

std::uint32_t guest_fn_0050C2BA(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x0050C2BAu, "__ExceptionPtr::_CallCopyCtor(void *,void *,uint,_s_CatchableType const * const)");
}

std::uint32_t guest_fn_0050C46C(std::uint32_t ecx) {
    (void)ecx;
    seh_unimplemented(0x0050C46Cu, "__ExceptionPtr::~__ExceptionPtr(void)");
}

std::uint32_t guest_fn_0050C87B(std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2) {
    (void)ecx;
    (void)arg0;
    (void)arg1;
    (void)arg2;
    seh_unimplemented(0x0050C87Bu, "std::tr1::shared_ptr<__ExceptionPtr>::reset<__ExceptionPtr,void (*)(__ExceptionPtr *),_DebugMallocator<int>>(__ExceptionPtr *,void (*)(__ExceptionPtr *),_DebugMallocator<int>)");
}

std::uint32_t guest_fn_0050CA1F(std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    seh_unimplemented(0x0050CA1Fu, "__ExceptionPtr::_CopyException(void const *,_s_ThrowInfo const *,bool)");
}

// 0x004EC889: cmp ds:dword_55E3FC, 0; jz locret_4EC897;
// jmp CheckOneShotStaticDestruction(void) (0x004FA907)
std::uint32_t guest_fn_004EC889() {
    constexpr std::uint32_t kFlagEa = 0x0055E3FCu;
    const MemoryArena& memory = ::age::runtime::current_process().memory();
    const auto flag = memory.rd32(kFlagEa);
    if (!flag.has_value()) {
        std::fprintf(stderr,
                     "age-engine host_fn 0x004EC889: invalid guest dword at "
                     "0x%08X\n",
                     static_cast<unsigned>(kFlagEa));
        std::fflush(stderr);
        std::abort();
    }
    if (*flag != 0u) {
        return guest_fn_004FA907(0u);
    }
    return 0u;
}
}  // namespace age::generated
