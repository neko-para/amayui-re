// Module 05 tracked synthetic fixture for run_on_guest_stack.
//
// Hand-written replacement for the old V1 generated leaf
// (mov eax,7; add eax,8; ret), preserving the symbol, signature, and return
// value 15. `base` stays unused, exactly as in the old synthetic leaf.
#include "run_on_guest_stack_fixture.h"

namespace age::engine::generated {

u32 lift_fn_65535_70001000(std::uint8_t* base) {
    (void)base;
    return 15u;
}

}  // namespace age::engine::generated
