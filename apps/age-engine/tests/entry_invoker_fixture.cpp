// 01-S1 tracked synthetic fixture implementation. See entry_invoker_fixture.h
// for the non-WinMain / non-product boundary.
#include "entry_invoker_fixture.h"

#include "core/mem_helper.h"

namespace age::engine::entry_invoker_fixture {

u32 tracked_no_arg_entry(std::uint8_t* base) {
    (void)base;
    return kNoArgReturn;
}

u32 tracked_three_arg_entry(std::uint8_t* base,
                            u32 arg0,
                            u32 arg1,
                            u32 arg2) {
    // Observable guest u32 writes; values are guest parameters, never host
    // pointers. The formula is deliberately asymmetric so parameter order and
    // the exact returned u32 are both observable.
    mem::wr32(base, kGuestWriteEa + 0u, arg0);
    mem::wr32(base, kGuestWriteEa + 4u, arg1);
    mem::wr32(base, kGuestWriteEa + 8u, arg2);
    const u32 result = (arg0 + (arg1 * 3u)) ^ (arg2 * 5u) ^ 0x5A5A5A5Au;
    mem::wr32(base, kGuestWriteEa + 12u, result);
    return result;
}

}  // namespace age::engine::entry_invoker_fixture
