// Shared x87 mnemonic semantics (keyed by decoded mnemonic).
//
// Both the body ABI scanner (return-kind x87 net-depth evidence) and the body
// emitter (static fp0..fp7 stack-height analysis) consume this single table so
// the two views cannot drift.
#pragma once

#include <string>

#include "age/contracts/types.h"

namespace age::engine::codegen {

enum class X87Kind : u8 {
    Load,
    Store,
    Arith,
    Compare,
    Exchange,
    ControlLoad,
    ControlStore,
    Status,
    Wait,
    Constant,
    Unary,
    // Operandless control instructions (fnclex/fclex/fnop): no ST0 read, no
    // stack-height requirement and no depth delta.
    Control,
};

struct X87Desc {
    const char* mnemonic = nullptr;
    X87Kind kind = X87Kind::Unary;
    const char* helper = nullptr;
    bool pop = false;
    bool pop2 = false;
    bool integer = false;
    bool unordered = false;
};

inline const X87Desc* find_x87_desc(const std::string& mnemonic) {
    static const X87Desc kTable[] = {
        {"fld", X87Kind::Load, "load"},
        {"fild", X87Kind::Load, "load", false, false, true},
        {"fst", X87Kind::Store, "store"},
        {"fstp", X87Kind::Store, "store", true},
        {"fist", X87Kind::Store, "store", false, false, true},
        {"fistp", X87Kind::Store, "store", true, false, true},
        {"fadd", X87Kind::Arith, "add"},
        {"faddp", X87Kind::Arith, "add", true},
        {"fmul", X87Kind::Arith, "multiply"},
        {"fmulp", X87Kind::Arith, "multiply", true},
        {"fsub", X87Kind::Arith, "subtract"},
        {"fsubp", X87Kind::Arith, "subtract", true},
        {"fsubr", X87Kind::Arith, "subtract_reversed"},
        {"fsubrp", X87Kind::Arith, "subtract_reversed", true},
        {"fdiv", X87Kind::Arith, "divide"},
        {"fdivp", X87Kind::Arith, "divide", true},
        {"fdivr", X87Kind::Arith, "divide_reversed"},
        {"fdivrp", X87Kind::Arith, "divide_reversed", true},
        {"fiadd", X87Kind::Arith, "add", false, false, true},
        {"fimul", X87Kind::Arith, "multiply", false, false, true},
        {"fisub", X87Kind::Arith, "subtract", false, false, true},
        {"fisubr", X87Kind::Arith, "subtract_reversed", false, false, true},
        {"fidiv", X87Kind::Arith, "divide", false, false, true},
        {"fidivr", X87Kind::Arith, "divide_reversed", false, false, true},
        {"fcom", X87Kind::Compare, "compare"},
        {"fcomp", X87Kind::Compare, "compare", true},
        {"fcompp", X87Kind::Compare, "compare", false, true},
        {"fucom", X87Kind::Compare, "compare", false, false, false, true},
        {"fucomp", X87Kind::Compare, "compare", true, false, false, true},
        {"fucompp", X87Kind::Compare, "compare", false, true, false, true},
        {"fxch", X87Kind::Exchange, "exchange"},
        {"fldcw", X87Kind::ControlLoad, "load_control"},
        {"fnstcw", X87Kind::ControlStore, "store_control"},
        {"fstcw", X87Kind::ControlStore, "store_control"},
        {"fnstsw", X87Kind::Status, "status"},
        {"fstsw", X87Kind::Status, "status"},
        {"fwait", X87Kind::Wait, "wait"},
        {"wait", X87Kind::Wait, "wait"},
        {"fldz", X87Kind::Constant, "push_zero"},
        {"fld1", X87Kind::Constant, "push_one"},
        {"fldpi", X87Kind::Constant, "push_pi"},
        {"fldl2e", X87Kind::Constant, "push_log2_e"},
        {"fldlg2", X87Kind::Constant, "push_log10_2"},
        {"fldln2", X87Kind::Constant, "push_log_e_2"},
        {"fchs", X87Kind::Unary, "negate"},
        {"fabs", X87Kind::Unary, "abs"},
        {"fsqrt", X87Kind::Unary, "sqrt"},
        {"frndint", X87Kind::Unary, "round_integral"},
        {"fscale", X87Kind::Unary, "scale"},
        {"fsin", X87Kind::Unary, "sin"},
        {"fcos", X87Kind::Unary, "cos"},
        {"fsincos", X87Kind::Unary, "sincos"},
        {"fptan", X87Kind::Unary, "partial_tangent"},
        {"fpatan", X87Kind::Unary, "partial_arctangent"},
        {"fprem", X87Kind::Unary, "partial_remainder"},
        {"fprem1", X87Kind::Unary, "partial_remainder1"},
        {"f2xm1", X87Kind::Unary, "two_to_x_minus_one"},
        {"fyl2x", X87Kind::Unary, "y_times_log2_x"},
        {"fyl2xp1", X87Kind::Unary, "y_times_log2_x_plus_one"},
        {"ftst", X87Kind::Unary, "test"},
        {"fxam", X87Kind::Unary, "examine"},
        {"fnclex", X87Kind::Control, "clear_exceptions"},
        {"fclex", X87Kind::Control, "clear_exceptions"},
        {"fninit", X87Kind::Unary, "init"},
        {"finit", X87Kind::Unary, "init"},
        {"fnop", X87Kind::Control, "noop"},
        {"fdecstp", X87Kind::Unary, "dec_stack"},
        {"fincstp", X87Kind::Unary, "inc_stack"},
    };
    for (const X87Desc& desc : kTable) {
        if (mnemonic == desc.mnemonic) return &desc;
    }
    return nullptr;
}

inline int x87_stack_delta(const std::string& mnemonic, const X87Desc& desc) {
    switch (desc.kind) {
        case X87Kind::Load:
        case X87Kind::Constant:
            return 1;
        case X87Kind::Store:
        case X87Kind::Arith:
            return desc.pop ? -1 : 0;
        case X87Kind::Compare:
            if (desc.pop2) return -2;
            return desc.pop ? -1 : 0;
        case X87Kind::Exchange:
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore:
        case X87Kind::Status:
        case X87Kind::Wait:
        case X87Kind::Control:
            return 0;
        case X87Kind::Unary:
            if (mnemonic == "fptan" || mnemonic == "fsincos") return 1;
            if (mnemonic == "fpatan" || mnemonic == "fyl2x" ||
                mnemonic == "fyl2xp1") {
                return -1;
            }
            return 0;
    }
    return 0;
}

// Whether an x87 instruction reads the value stack's ST0 (as opposed to a
// pure push or a control/status instruction that never consumes the value).
inline bool x87_consumes_st0(const X87Desc& desc) {
    switch (desc.kind) {
        case X87Kind::Store:
        case X87Kind::Arith:
        case X87Kind::Compare:
        case X87Kind::Exchange:
        case X87Kind::Unary:
            return true;
        case X87Kind::Load:
        case X87Kind::Constant:
        case X87Kind::ControlLoad:
        case X87Kind::ControlStore:
        case X87Kind::Status:
        case X87Kind::Wait:
        case X87Kind::Control:
            return false;
    }
    return false;
}

}  // namespace age::engine::codegen
