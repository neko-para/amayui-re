// Hand-written host ("host_override") bodies for the CRT cmath family.
//
// Public cdecl entry points take their double arguments as the two 32-bit
// guest stack words (low word first, matching [esp+4], [esp+8], ...) and
// return the double result through the x87 ST0 return ABI rendered as a C++
// `double`.
//
// MSVC `__CI*` intrinsics take one or two doubles from the x87 stack
// (bottom-to-top: `st1, st0` for two-input forms) and return the result in
// ST0. `__ftol2_sse` / `__ftol2` consume ST0 and return a truncated integer
// in EAX / EDX:EAX with the x87/cvttsd2si indefinite-value sentinels.
//
// Private helpers that only existed to serve the bodies replaced here are
// emitted as loud traps (the `xtoa_s` precedent): reaching one means a stale
// guest caller bypassed the host implementation.

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace age::generated {
namespace {

double f64(std::uint32_t lo, std::uint32_t hi) {
    const std::uint64_t bits =
        static_cast<std::uint64_t>(lo) |
        (static_cast<std::uint64_t>(hi) << 32);
    return std::bit_cast<double>(bits);
}

[[noreturn]] void fail_guest_range(const char* name, const char* which,
                                   std::uint32_t address, std::uint32_t size) {
    std::fprintf(stderr,
                 "age-engine host_fn %s: invalid guest %s range "
                 "[0x%08X, +0x%08X)\n",
                 name, which, static_cast<unsigned>(address),
                 static_cast<unsigned>(size));
    std::fflush(stderr);
    std::abort();
}

void store_guest_double(const char* name, std::uint32_t address,
                        double value) {
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    if (!memory.range_writable(address, 8u)) {
        fail_guest_range(name, "output", address, 8u);
    }
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    std::memcpy(memory.base() + address, &bits, sizeof(bits));
}

void store_guest_int(const char* name, std::uint32_t address,
                     std::int32_t value) {
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    if (!memory.range_writable(address, 4u)) {
        fail_guest_range(name, "output", address, 4u);
    }
    std::memcpy(memory.base() + address, &value, sizeof(value));
}

[[noreturn]] void dead_helper(const char* name) {
    std::fprintf(stderr,
                 "age-engine host_fn %s is a superseded private helper and "
                 "must not be called\n",
                 name);
    std::fflush(stderr);
    std::abort();
}

// cvttsd2si r32: truncate toward zero; NaN / out-of-range -> 0x80000000.
std::uint32_t ftol32(double value) {
    constexpr double kMin = -2147483648.0;
    constexpr double kMax = 2147483648.0;
    if (!(value >= kMin && value < kMax)) return 0x80000000u;
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(value));
}

// x87 fistp qword: NaN / out-of-range -> 0x8000000000000000.
std::uint64_t ftol64(double value) {
    constexpr double kMin = -9223372036854775808.0;
    constexpr double kMax = 9223372036854775808.0;
    if (!(value >= kMin && value < kMax)) return 0x8000000000000000ull;
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(value));
}

}  // namespace

// ---- public cdecl cmath entry points (double stack arguments) ----

double guest_fn_004ED080(std::uint32_t arg0, std::uint32_t arg1) {
    // _floor(double)
    return std::floor(f64(arg0, arg1));
}

double guest_fn_004EA1E0(std::uint32_t arg0, std::uint32_t arg1) {
    // _ceil(double)
    return std::ceil(f64(arg0, arg1));
}

double guest_fn_004E7F84(std::uint32_t arg0, std::uint32_t arg1) {
    // _sqrt(double)
    return std::sqrt(f64(arg0, arg1));
}

double guest_fn_004E9C30(std::uint32_t arg0, std::uint32_t arg1) {
    // _cos(double)
    return std::cos(f64(arg0, arg1));
}

double guest_fn_004E9D60(std::uint32_t arg0, std::uint32_t arg1) {
    // _sin(double)
    return std::sin(f64(arg0, arg1));
}

double guest_fn_004ECDE0(std::uint32_t arg0, std::uint32_t arg1) {
    // _log(double)
    return std::log(f64(arg0, arg1));
}

double guest_fn_004ED410(std::uint32_t arg0, std::uint32_t arg1) {
    // _atan(double)
    return std::atan(f64(arg0, arg1));
}

double guest_fn_004EED00(std::uint32_t arg0, std::uint32_t arg1) {
    // _exp(double)
    return std::exp(f64(arg0, arg1));
}

double guest_fn_004EEE60(std::uint32_t arg0, std::uint32_t arg1) {
    // _acos(double)
    return std::acos(f64(arg0, arg1));
}

double guest_fn_00511116(std::uint32_t arg0, std::uint32_t arg1) {
    // _fabs(double)
    return std::fabs(f64(arg0, arg1));
}

double guest_fn_004E8030(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2, std::uint32_t arg3) {
    // _pow(double, double)
    return std::pow(f64(arg0, arg1), f64(arg2, arg3));
}

double guest_fn_004E8CB0(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2, std::uint32_t arg3) {
    // _fmod(double, double)
    return std::fmod(f64(arg0, arg1), f64(arg2, arg3));
}

double guest_fn_004E7D90(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2) {
    // _modf(double, double*)
    double int_part = 0.0;
    const double frac = std::modf(f64(arg0, arg1), &int_part);
    store_guest_double("_modf", arg2, int_part);
    return frac;
}

double guest_fn_004F1654(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2) {
    // __modf_default(double, double*)
    double int_part = 0.0;
    const double frac = std::modf(f64(arg0, arg1), &int_part);
    store_guest_double("__modf_default", arg2, int_part);
    return frac;
}

double guest_fn_004FA0B2(std::uint32_t arg0, std::uint32_t arg1) {
    // __ceil_default(double)
    return std::ceil(f64(arg0, arg1));
}

double guest_fn_00502D60(std::uint32_t arg0, std::uint32_t arg1) {
    // __floor_default(double)
    return std::floor(f64(arg0, arg1));
}

double guest_fn_004EEB4C(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2) {
    // _ldexp(double, int)
    return std::ldexp(f64(arg0, arg1), static_cast<std::int32_t>(arg2));
}

double guest_fn_004EED8B(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2) {
    // _frexp(double, int*)
    if (arg2 == 0u) {
        // CRT null-output-argument path: errno=EINVAL + invalid parameter
        // handler, value result is 0.0. The errno side effect is not modeled
        // by the host body; the non-null output path writes guest memory.
        return 0.0;
    }
    int exponent = 0;
    const double frac = std::frexp(f64(arg0, arg1), &exponent);
    store_guest_int("_frexp", arg2, static_cast<std::int32_t>(exponent));
    return frac;
}

double guest_fn_004F2929(std::uint32_t arg0, std::uint32_t arg1,
                         std::uint32_t arg2, std::uint32_t arg3) {
    // __pow_pentium4(double, double)
    return std::pow(f64(arg0, arg1), f64(arg2, arg3));
}

std::uint32_t guest_fn_004F2525() {
    // __setdefaultprecision: int __cdecl (void). The original executes
    // _controlfp_s(NULL, _PC_53, _MCW_PC) and returns its errno_t.
    //
    // Current emitter model: guest floating point always runs as IEEE-754
    // double, and the x87 control word is the fixed constant 0x027F
    // (PC=10b = 53-bit precision); fldcw is structurally ignored and fnstcw
    // always reads 0x027F. So the requested state is already in effect and
    // this call is a no-op that succeeds, matching
    // _controlfp_s(NULL, _PC_53, _MCW_PC) == 0.
    return 0u;
}

// ---- one-input x87 intrinsic entry points (ST0 -> double) ----

double guest_fn_004E7F70(double st0) {
    // __CIsqrt
    return std::sqrt(st0);
}

double guest_fn_004E9C70(double st0) {
    // __CIcos
    return std::cos(st0);
}

double guest_fn_004E9DA0(double st0) {
    // __CIsin
    return std::sin(st0);
}

double guest_fn_004ECE20(double st0) {
    // __CIlog
    return std::log(st0);
}

double guest_fn_004ED450(double st0) {
    // __CIatan
    return std::atan(st0);
}

double guest_fn_004EED3C(double st0) {
    // __CIexp
    return std::exp(st0);
}

double guest_fn_004F9AF0(double st0) {
    // __CIcos_pentium4
    return std::cos(st0);
}

double guest_fn_004F9CA0(double st0) {
    // __CIsin_pentium4
    return std::sin(st0);
}

double guest_fn_00502AF0(double st0) {
    // __CIlog_pentium4
    return std::log(st0);
}

double guest_fn_00503AD0(double st0) {
    // __CIatan_pentium4
    return std::atan(st0);
}

double guest_fn_005060A0(double st0) {
    // __CIexp_pentium4
    return std::exp(st0);
}

double guest_fn_00506360(double st0) {
    // __CIacos_pentium4
    return std::acos(st0);
}

// ---- two-input x87 intrinsic entry points (st1, st0 -> double) ----

double guest_fn_004E8070(double st1, double st0) {
    // __CIpow(base=st1, exponent=st0)
    return std::pow(st1, st0);
}

double guest_fn_004E8CBA(double st1, double st0) {
    // __CIfmod(dividend=st1, divisor=st0)
    return std::fmod(st1, st0);
}

double guest_fn_004F2910(double st1, double st0) {
    // __CIpow_pentium4(base=st1, exponent=st0)
    return std::pow(st1, st0);
}

// ---- float-to-integer conversion helpers (ST0 -> EAX / EDX:EAX) ----

std::uint32_t guest_fn_004E82C0(double st0) {
    // __ftol2_sse
    return ftol32(st0);
}

std::uint32_t guest_fn_004E82DC(double st0) {
    // __ftol2_sse_excpt (alternate entry; same truncating 32-bit result)
    return ftol32(st0);
}

std::uint64_t guest_fn_004E82F6(double st0) {
    // __ftol2 (64-bit integer in EDX:EAX)
    return ftol64(st0);
}

// ---- superseded private helpers: loud traps ----

std::uint32_t guest_fn_004E7F8D() { dead_helper("start_0"); }
std::uint32_t guest_fn_004E80CD() { dead_helper("start_1"); }
std::uint32_t guest_fn_004E9CC8() { dead_helper("start_2"); }
std::uint32_t guest_fn_004E9DF8() { dead_helper("start_3"); }
std::uint32_t guest_fn_004ECE78() { dead_helper("start_4"); }
std::uint32_t guest_fn_004ED4A8() { dead_helper("start_5"); }
std::uint32_t guest_fn_004F9B0E() { dead_helper("start_7"); }
std::uint32_t guest_fn_004F9CBE() { dead_helper("start_8"); }
std::uint32_t guest_fn_00502B0E() { dead_helper("start_9"); }
std::uint32_t guest_fn_00503AEE() { dead_helper("start_10"); }
std::uint32_t guest_fn_005060BE() { dead_helper("start_11"); }
std::uint32_t guest_fn_0050637E() { dead_helper("start_12"); }
std::uint32_t guest_fn_004E8CC4() { dead_helper("fFMOD"); }
std::uint32_t guest_fn_004F3635() { dead_helper("_usepowhlp"); }
std::uint32_t guest_fn_004F36D1() { dead_helper("__powhlp"); }
std::uint32_t guest_fn_004F5B20() { dead_helper("__cintrindisp2"); }
std::uint32_t guest_fn_004F5B5E() { dead_helper("__cintrindisp1"); }
std::uint32_t guest_fn_004F5B9B() { dead_helper("__ctrandisp2"); }
std::uint32_t guest_fn_004F5D2A() { dead_helper("__ctrandisp1"); }
std::uint32_t guest_fn_004F5D5D() { dead_helper("__fload"); }
std::uint32_t guest_fn_004F27C5() { dead_helper("__fload_withFB"); }
std::uint32_t guest_fn_004F2808() { dead_helper("__checkTOS_withFB"); }
std::uint32_t guest_fn_004F27AC() { dead_helper("__convertTOStoQNaN"); }
std::uint32_t guest_fn_004F2869() { dead_helper("__check_range_exit"); }
std::uint32_t guest_fn_004F1769() { dead_helper("__libm_error_support"); }
std::uint32_t guest_fn_004E8292() { dead_helper("_test_whether_TOS_is_int"); }
std::uint32_t guest_fn_004F2550() { dead_helper("__trandisp1"); }
std::uint32_t guest_fn_004F25B7() { dead_helper("__trandisp2"); }
std::uint32_t guest_fn_004F2643() { dead_helper("__rttospopde"); }
std::uint32_t guest_fn_004F264D() { dead_helper("__rtnospopde"); }
std::uint32_t guest_fn_004F2654() { dead_helper("__rtzeropop"); }
std::uint32_t guest_fn_004F2662() { dead_helper("__tosnan1"); }
std::uint32_t guest_fn_004F267F() { dead_helper("_tossnan1"); }
std::uint32_t guest_fn_004F268D() { dead_helper("__nosnan2"); }
std::uint32_t guest_fn_004F26AD() { dead_helper("_tossnan2"); }
std::uint32_t guest_fn_004F26B7() { dead_helper("__nan2"); }
std::uint32_t guest_fn_004F26EC() { dead_helper("_snan2"); }
std::uint32_t guest_fn_004F26F6() { dead_helper("__rtindfpop"); }
std::uint32_t guest_fn_004F2720() { dead_helper("__startTwoArgErrorHandling"); }
std::uint32_t guest_fn_004F2737() { dead_helper("__startOneArgErrorHandling"); }
std::uint32_t guest_fn_004F2780() { dead_helper("__twoToTOS"); }
std::uint32_t guest_fn_004F2855() { dead_helper("__check_overflow_exit"); }
std::uint32_t guest_fn_004F3470() { dead_helper("fFYTOX"); }
std::uint32_t guest_fn_004F3481() { dead_helper("__fFEXP"); }
std::uint32_t guest_fn_004F34B6() { dead_helper("negYTOX"); }
std::uint32_t guest_fn_004F34CE() { dead_helper("_rtfor0to0"); }
std::uint32_t guest_fn_004F34D8() { dead_helper("__rtinfpopse"); }
std::uint32_t guest_fn_004F34EA() { dead_helper("__fFLN"); }
std::uint32_t guest_fn_004F3504() { dead_helper("_rtforln0"); }
std::uint32_t guest_fn_004F3514() { dead_helper("_rtforloginf"); }
std::uint32_t guest_fn_004F3519() { dead_helper("fFLOGm"); }
std::uint32_t guest_fn_004F351D() { dead_helper("fFLNm"); }
std::uint32_t guest_fn_004F3528() { dead_helper("_rtforyto0"); }
std::uint32_t guest_fn_004F352D() { dead_helper("_rtfor0tox"); }
std::uint32_t guest_fn_004F3562() { dead_helper("tranzeropop"); }
std::uint32_t guest_fn_004F3569() { dead_helper("tranindfpop"); }
std::uint32_t guest_fn_004F359F() { dead_helper("__rtinfpop"); }
std::uint32_t guest_fn_004F35B1() { dead_helper("_rtforexpinf"); }
std::uint32_t guest_fn_004F35BE() { dead_helper("__ffexpm1"); }
std::uint32_t guest_fn_004F3601() { dead_helper("_isintTOS"); }
std::uint32_t guest_fn_004F5BE3() { dead_helper("cintrinexit"); }
std::uint32_t guest_fn_00505755() { dead_helper("__handle_exc"); }
std::uint32_t guest_fn_00505CE0() { dead_helper("__set_statfp"); }
std::uint32_t guest_fn_00510D62() { dead_helper("__control87"); }
std::uint32_t guest_fn_00505D38() { dead_helper("___set_fpsr_sse2"); }
std::uint32_t guest_fn_004F2709(std::uint32_t ecx) {
    (void)ecx;
    dead_helper("__rttosnpopde");
}
std::uint32_t guest_fn_004F2795() { dead_helper("__load_CW"); }
std::uint32_t guest_fn_004F34D3() { dead_helper("negYTOXerror"); }
std::uint32_t guest_fn_004F5BDC() { dead_helper("ctranexit"); }
// Direct calls to __alldvrm / __aulldvrm are lowered inline to
// rt::sdivmod64 / rt::udivmod64 (4-register output: EDX:EAX, EBX:ECX).
std::uint64_t guest_fn_00506E20(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2, std::uint32_t arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    dead_helper("__alldvrm");
}
std::uint64_t guest_fn_004EE9D0(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2, std::uint32_t arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    dead_helper("__aulldvrm");
}

}  // namespace age::generated
