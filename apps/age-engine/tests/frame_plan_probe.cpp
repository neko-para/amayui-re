// Module 05 05-FramePlan-1 probe: fixed EBP FramePlan pure build-time data.
//
// Synthetic facts only. The small shape mirrors design-05-frameplan §5.2 but
// deliberately does not copy any WinMain numbers; every expected value is
// derived from the documented rules. No 03 facts, no 06 EhEmitPlan, no 04
// arena/05 thread stack, no runtime frame_base/frame_materialize_arg, no real
// AGE asset and no .lst are read here.
//
// Covered: positive full frame (declared stack, EBP reads, LEA/AddressFormed,
// GS/state/node/ESP-capture materialized slots, stack-arg reads), local-only
// frame without materialization, alignment round-up and required_align rules,
// materialized dedupe/sort/order independence, envelope coverage (single slot,
// adjacent union, gap), EspCapture rules (unknown/outside/wrong purpose/absent
// slot/value conflict), AddressFormed coverage, overlap rejection, 0 span,
// arithmetic overflow, invalid identity/stack mode/dynamic stack/EspRelative,
// empty extent, failure output atomicity, success error clearing,
// determinism/idempotence.
//
// Usage: age_engine_frame_plan_probe

#include "threads/frame_plan.h"

#include <cstdint>
#include <cstdio>
#include <type_traits>
#include <vector>

namespace {

namespace threads = age::engine::threads;
using age::engine::guest_ea;

int g_failures = 0;

#define CHECK_AT(line, condition)                                          \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", (line),             \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)
#define CHECK(condition) CHECK_AT(__LINE__, condition)

// ---------------------------------------------------------------------------
// Compile-time shape claims.
// ---------------------------------------------------------------------------

template <typename T>
concept HasPlanFields = requires(const T& v) {
    v.function_ea;
    v.stack_mode;
    v.extent;
    v.align;
    v.handle_offset;
    v.host_frame_bytes;
    v.materialized;
};
template <typename T>
concept HasFh = requires(const T& v) { v.fh; };
template <typename T>
concept HasSsa = requires(const T& v) { v.ssa; };
template <typename T>
concept HasFrameSize = requires(const T& v) { v.frame_size; };

static_assert(HasPlanFields<threads::FramePlan>);
static_assert(!HasFh<threads::FramePlan>);
static_assert(!HasSsa<threads::FramePlan>);
static_assert(!HasFrameSize<threads::FramePlan>);
static_assert(std::is_same_v<threads::FrameHandle, std::uint32_t>);
static_assert(std::is_same_v<threads::FrameOffset, std::int32_t>);
static_assert(std::is_same_v<decltype(threads::FramePlan::align),
                             age::engine::u32>);
static_assert(std::is_same_v<decltype(threads::FramePlan::host_frame_bytes),
                             age::engine::u32>);

// ---------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------

threads::FrameSlot make_slot(std::int32_t disp, age::engine::u32 size,
                             threads::FrameSlotKind kind,
                             threads::FrameSlotPurpose purpose) {
    threads::FrameSlot slot;
    slot.ebp_disp = disp;
    slot.size_bytes = size;
    slot.kind = kind;
    slot.purpose = purpose;
    return slot;
}

threads::FramePlan make_sentinel_plan() {
    threads::FramePlan plan;
    plan.function_ea = 0xDEADBEEFu;
    plan.stack_mode = static_cast<threads::FrameStackMode>(3);
    plan.extent.lo = -0x1234;
    plan.extent.hi = 0x5678;
    plan.align = 7;
    plan.handle_offset = 0x222;
    plan.host_frame_bytes = 0x333;
    plan.materialized.push_back(make_slot(
        0x40, 8, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::Other));
    return plan;
}

threads::FramePlanError make_error_sentinel() {
    threads::FramePlanError error;
    error.kind = threads::FramePlanErrorKind::InvalidAlignment;
    error.site_ea = 0x111;
    error.ebp_disp = 0x222;
    return error;
}

bool same_plan(const threads::FramePlan& a, const threads::FramePlan& b) {
    return a.function_ea == b.function_ea &&
           a.stack_mode == b.stack_mode && a.extent.lo == b.extent.lo &&
           a.extent.hi == b.extent.hi && a.align == b.align &&
           a.handle_offset == b.handle_offset &&
           a.host_frame_bytes == b.host_frame_bytes &&
           a.materialized == b.materialized;
}

threads::FramePlanInputs base_inputs() {
    threads::FramePlanInputs inputs;
    inputs.function_ea = 0x70001000u;
    inputs.stack_mode = threads::FrameStackMode::FixedEbpHostStackInArena;
    inputs.declared_stack_bytes = 0;
    inputs.required_align = 16;
    inputs.has_dynamic_alloca = false;
    inputs.has_fuzzy_sp = false;
    return inputs;
}

threads::FrameAccessFact make_access(std::int32_t disp,
                                     age::engine::u32 span,
                                     threads::FrameAccessKind kind,
                                     guest_ea site) {
    threads::FrameAccessFact fact;
    fact.site_ea = site;
    fact.low_disp = disp;
    fact.span_bytes = span;
    fact.kind = kind;
    return fact;
}

threads::FrameMaterializeRequest make_request(
    std::int32_t disp, age::engine::u32 size,
    threads::FrameSlotKind kind, threads::FrameSlotPurpose purpose) {
    threads::FrameMaterializeRequest request;
    request.ebp_disp = disp;
    request.size_bytes = size;
    request.kind = kind;
    request.purpose = purpose;
    return request;
}

// Assert a named failure, the error fields and that *out is untouched.
#define EXPECT_FAIL(inputs, expected_kind, expected_site, expected_disp) \
    do {                                                                  \
        threads::FramePlan out__ = make_sentinel_plan();                  \
        const threads::FramePlan sentinel__ = out__;                      \
        threads::FramePlanError error__ = make_error_sentinel();          \
        CHECK(!threads::build_fixed_frame_plan((inputs), &out__,          \
                                               &error__));                \
        CHECK(error__.kind == (expected_kind));                           \
        CHECK(error__.site_ea == (expected_site));                        \
        CHECK(error__.ebp_disp == (expected_disp));                       \
        CHECK(same_plan(out__, sentinel__));                              \
    } while (false)

// ---------------------------------------------------------------------------
// Positive fixtures.
// ---------------------------------------------------------------------------

void test_full_fixed_shape() {
    std::vector<threads::FrameAccessFact> accesses;
    accesses.push_back(make_access(-0x40, 4, threads::FrameAccessKind::Read,
                                   0x70002000));
    accesses.push_back(make_access(-0x14, 4, threads::FrameAccessKind::Read,
                                   0x70002010));
    accesses.push_back(make_access(-8, 4,
                                   threads::FrameAccessKind::AddressFormed,
                                   0x70002020));
    accesses.push_back(make_access(-0x10, 4,
                                   threads::FrameAccessKind::EspCapture,
                                   0x70002030));
    accesses.back().esp_value_known = true;
    accesses.back().esp_value_disp = -0x40;
    accesses.push_back(make_access(8, 4, threads::FrameAccessKind::Read,
                                   0x70002040));
    accesses.push_back(make_access(0xC, 4, threads::FrameAccessKind::Read,
                                   0x70002050));

    std::vector<threads::FrameMaterializeRequest> materialize;
    materialize.push_back(make_request(
        -8, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::AddressTakenLocal));
    materialize.push_back(make_request(
        -0x14, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::GsCookie));
    materialize.push_back(make_request(
        -4, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::EhState));
    materialize.push_back(make_request(
        -0xC, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::EhRegistration));
    materialize.push_back(make_request(
        -0x10, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::EspCapture));

    threads::FramePlanInputs inputs = base_inputs();
    inputs.declared_stack_bytes = 0x40;
    inputs.accesses = accesses;
    inputs.materialize = materialize;

    threads::FramePlan plan = make_sentinel_plan();
    threads::FramePlanError error = make_error_sentinel();
    CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));

    // Success clears the error.
    CHECK(error.kind == threads::FramePlanErrorKind::None);
    CHECK(error.site_ea == 0);
    CHECK(error.ebp_disp == 0);

    CHECK(plan.function_ea == inputs.function_ea);
    CHECK(plan.stack_mode ==
          threads::FrameStackMode::FixedEbpHostStackInArena);
    // Declared 0x40 -> lo = -0x40. Stack arg +0xC, span 4 -> hi = 0x10
    // (already aligned). The design's illustrative 0x20 is reached only with
    // an access beyond +0x10; see test_alignment_rounding.
    CHECK(plan.extent.lo == -0x40);
    CHECK(plan.extent.hi == 0x10);
    CHECK(plan.align == 16);
    CHECK(plan.handle_offset == 0x40);
    CHECK(plan.host_frame_bytes == 0x50);

    CHECK(plan.materialized.size() == 5);
    const std::int32_t expected_disp[5] = {-0x14, -0x10, -0xC, -8, -4};
    const threads::FrameSlotPurpose expected_purpose[5] = {
        threads::FrameSlotPurpose::GsCookie,
        threads::FrameSlotPurpose::EspCapture,
        threads::FrameSlotPurpose::EhRegistration,
        threads::FrameSlotPurpose::AddressTakenLocal,
        threads::FrameSlotPurpose::EhState,
    };
    for (std::size_t i = 0; i < plan.materialized.size() && i < 5; ++i) {
        const threads::FrameSlot& slot = plan.materialized[i];
        CHECK(slot.ebp_disp == expected_disp[i]);
        CHECK(slot.size_bytes == 4);
        CHECK(slot.kind == threads::FrameSlotKind::Materialized);
        CHECK(slot.purpose == expected_purpose[i]);
    }

    // Sorted, non-overlapping, fully inside the extent.
    for (std::size_t i = 0; i < plan.materialized.size(); ++i) {
        const threads::FrameSlot& slot = plan.materialized[i];
        CHECK(slot.ebp_disp >= plan.extent.lo);
        CHECK(slot.ebp_disp + static_cast<std::int64_t>(slot.size_bytes) <=
              plan.extent.hi);
        if (i > 0) {
            const threads::FrameSlot& prev = plan.materialized[i - 1];
            CHECK(prev.ebp_disp < slot.ebp_disp);
            CHECK(static_cast<std::int64_t>(prev.ebp_disp) + prev.size_bytes <=
                  slot.ebp_disp);
        }
    }

    // Deterministic / idempotent.
    threads::FramePlan plan_again;
    threads::FramePlanError error_again = make_error_sentinel();
    CHECK(threads::build_fixed_frame_plan(inputs, &plan_again, &error_again));
    CHECK(error_again.kind == threads::FramePlanErrorKind::None);
    CHECK(same_plan(plan, plan_again));

    // Success with a null error pointer is allowed.
    threads::FramePlan plan_no_error;
    CHECK(threads::build_fixed_frame_plan(inputs, &plan_no_error, nullptr));
    CHECK(same_plan(plan, plan_no_error));
}

void test_local_only_frame() {
    std::vector<threads::FrameAccessFact> accesses;
    accesses.push_back(make_access(-0x20, 4, threads::FrameAccessKind::Read,
                                   0x70002100));

    threads::FramePlanInputs inputs = base_inputs();
    inputs.declared_stack_bytes = 0x20;
    inputs.accesses = accesses;

    threads::FramePlan plan;
    threads::FramePlanError error = make_error_sentinel();
    CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
    CHECK(error.kind == threads::FramePlanErrorKind::None);
    CHECK(plan.extent.lo == -0x20);
    CHECK(plan.extent.hi == 0);
    CHECK(plan.handle_offset == 0x20);
    CHECK(plan.host_frame_bytes == 0x20);
    CHECK(plan.align == 16);
    CHECK(plan.materialized.empty());
}

void test_alignment_rounding() {
    // A read at [ebp+0x14,0x18) pushes hi to 0x18, which rounds up to 0x20.
    std::vector<threads::FrameAccessFact> accesses;
    accesses.push_back(make_access(0x14, 4, threads::FrameAccessKind::Read,
                                   0x70002200));

    threads::FramePlanInputs inputs = base_inputs();
    inputs.declared_stack_bytes = 0x40;
    inputs.accesses = accesses;

    threads::FramePlan plan;
    threads::FramePlanError error;
    CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
    CHECK(plan.extent.lo == -0x40);
    CHECK(plan.extent.hi == 0x20);
    CHECK(plan.handle_offset == 0x40);
    CHECK(plan.host_frame_bytes == 0x60);

    // A negative, unaligned low byte rounds down (floor) to 16.
    std::vector<threads::FrameAccessFact> low_accesses;
    low_accesses.push_back(make_access(-0x41, 4,
                                       threads::FrameAccessKind::Write,
                                       0x70002210));
    threads::FramePlanInputs low_inputs = base_inputs();
    low_inputs.declared_stack_bytes = 0;
    low_inputs.accesses = low_accesses;
    threads::FramePlan low_plan;
    CHECK(threads::build_fixed_frame_plan(low_inputs, &low_plan, &error));
    CHECK(low_plan.extent.lo == -0x50);
    CHECK(low_plan.extent.hi == 0);
    CHECK(low_plan.handle_offset == 0x50);
    CHECK(low_plan.host_frame_bytes == 0x50);
}

void test_align_variants() {
    std::vector<threads::FrameAccessFact> accesses;
    accesses.push_back(make_access(-0x10, 4, threads::FrameAccessKind::Read,
                                   0x70002300));

    const age::engine::u32 supported_small[] = {1, 2, 4, 8, 16};
    for (age::engine::u32 align : supported_small) {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x10;
        inputs.accesses = accesses;
        inputs.required_align = align;
        threads::FramePlan plan;
        threads::FramePlanError error = make_error_sentinel();
        CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
        CHECK(error.kind == threads::FramePlanErrorKind::None);
        CHECK(plan.align == 16);
        CHECK(plan.extent.lo == -0x10);
        CHECK(plan.extent.hi == 0);
        CHECK(plan.handle_offset == 0x10);
        CHECK(plan.host_frame_bytes == 0x10);
    }

    const age::engine::u32 invalid_aligns[] = {0, 3, 17, 32};
    for (age::engine::u32 align : invalid_aligns) {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x10;
        inputs.accesses = accesses;
        inputs.required_align = align;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidAlignment, 0,
                    0);
    }
}

void test_materialize_dedupe_and_order() {
    std::vector<threads::FrameMaterializeRequest> materialize;
    materialize.push_back(make_request(
        8, 4, threads::FrameSlotKind::ArgMaterialized,
        threads::FrameSlotPurpose::StackArgument));
    materialize.push_back(make_request(
        -8, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::Other));
    materialize.push_back(make_request(
        8, 4, threads::FrameSlotKind::ArgMaterialized,
        threads::FrameSlotPurpose::StackArgument));
    materialize.push_back(make_request(
        -0x10, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::Other));
    materialize.push_back(make_request(
        -0x10, 4, threads::FrameSlotKind::Materialized,
        threads::FrameSlotPurpose::Other));

    threads::FramePlanInputs inputs = base_inputs();
    inputs.declared_stack_bytes = 0x20;
    inputs.materialize = materialize;

    threads::FramePlan plan;
    threads::FramePlanError error = make_error_sentinel();
    CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
    CHECK(error.kind == threads::FramePlanErrorKind::None);
    CHECK(plan.extent.lo == -0x20);
    CHECK(plan.extent.hi == 0x10);
    CHECK(plan.handle_offset == 0x20);
    CHECK(plan.host_frame_bytes == 0x30);
    CHECK(plan.materialized.size() == 3);
    if (plan.materialized.size() == 3) {
        CHECK(plan.materialized[0].ebp_disp == -0x10);
        CHECK(plan.materialized[1].ebp_disp == -8);
        CHECK(plan.materialized[2].ebp_disp == 8);
        CHECK(plan.materialized[2].kind ==
              threads::FrameSlotKind::ArgMaterialized);
        CHECK(plan.materialized[2].purpose ==
              threads::FrameSlotPurpose::StackArgument);
    }

    // Same facts in a different order produce the same plan.
    std::vector<threads::FrameMaterializeRequest> reversed(materialize.rbegin(),
                                                           materialize.rend());
    threads::FramePlanInputs reversed_inputs = base_inputs();
    reversed_inputs.declared_stack_bytes = 0x20;
    reversed_inputs.materialize = reversed;
    threads::FramePlan reversed_plan;
    CHECK(threads::build_fixed_frame_plan(reversed_inputs, &reversed_plan,
                                          &error));
    CHECK(same_plan(plan, reversed_plan));
}

void test_envelope_coverage() {
    // Envelope [ebp-0x20, ebp-0x10) fully covered by one slot.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x20, 0x10, threads::FrameAccessKind::Read,
                        0x70002400);
        fact.span_is_envelope = true;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x20, 0x10, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::IndexedFrameRange));

        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x30;
        inputs.accesses = accesses;
        inputs.materialize = materialize;

        threads::FramePlan plan;
        threads::FramePlanError error;
        CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
        CHECK(plan.extent.lo == -0x30);
        CHECK(plan.extent.hi == 0);
        CHECK(plan.materialized.size() == 1);
        if (plan.materialized.size() == 1) {
            CHECK(plan.materialized[0].ebp_disp == -0x20);
            CHECK(plan.materialized[0].size_bytes == 0x10);
        }
    }

    // Envelope covered by the union of two adjacent materialized slots.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x20, 0x10, threads::FrameAccessKind::Read,
                        0x70002410);
        fact.span_is_envelope = true;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x20, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::IndexedFrameRange));
        materialize.push_back(make_request(
            -0x18, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::IndexedFrameRange));

        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x30;
        inputs.accesses = accesses;
        inputs.materialize = materialize;

        threads::FramePlan plan;
        threads::FramePlanError error;
        CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
        CHECK(plan.materialized.size() == 2);
        if (plan.materialized.size() == 2) {
            CHECK(plan.materialized[0].ebp_disp == -0x20);
            CHECK(plan.materialized[1].ebp_disp == -0x18);
        }
    }

    // Envelope with a gap in the materialized coverage fails closed.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x20, 0x10, threads::FrameAccessKind::Read,
                        0x70002420);
        fact.span_is_envelope = true;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x20, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::IndexedFrameRange));
        materialize.push_back(make_request(
            -0x14, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::IndexedFrameRange));

        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x30;
        inputs.accesses = accesses;
        inputs.materialize = materialize;

        EXPECT_FAIL(inputs,
                    threads::FramePlanErrorKind::EnvelopeNotMaterialized,
                    0x70002420, -0x20);
    }
}

void test_address_formed() {
    // LEA target absent from materialized -> AddressNotMaterialized.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(-8, 4,
                                       threads::FrameAccessKind::AddressFormed,
                                       0x70002500));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::AddressNotMaterialized,
                    0x70002500, -8);
    }

    // LEA target in a materialized slot -> success.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(-8, 4,
                                       threads::FrameAccessKind::AddressFormed,
                                       0x70002510));
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -8, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::AddressTakenLocal));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        threads::FramePlan plan;
        threads::FramePlanError error;
        CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
        CHECK(plan.materialized.size() == 1);
        if (plan.materialized.size() == 1) {
            CHECK(plan.materialized[0].ebp_disp == -8);
        }
    }

    // Materialized slot exists, but not covering the LEA low byte.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(-2, 4,
                                       threads::FrameAccessKind::AddressFormed,
                                       0x70002520));
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -8, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::AddressTakenLocal));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::AddressNotMaterialized,
                    0x70002520, -2);
    }
}

void test_esp_capture() {
    // Matching EspCapture-purpose slot and a value inside the extent succeeds
    // (covered by the full shape too); a same-slot conflict fails.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact first =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002600);
        first.esp_value_known = true;
        first.esp_value_disp = -0x40;
        accesses.push_back(first);
        threads::FrameAccessFact second =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002610);
        second.esp_value_known = true;
        second.esp_value_disp = -0x30;
        accesses.push_back(second);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::EspCapture));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x40;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidAccess,
                    0x70002610, -0x10);
    }

    // Unknown ESP value.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(-0x10, 4,
                                       threads::FrameAccessKind::EspCapture,
                                       0x70002620));
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::EspCapture));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::EspValueUnknown,
                    0x70002620, -0x10);
    }

    // ESP value above the extent.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002630);
        fact.esp_value_known = true;
        fact.esp_value_disp = 0x100;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::EspCapture));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::EspValueOutsideExtent,
                    0x70002630, -0x10);
    }

    // ESP value below the extent.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002640);
        fact.esp_value_known = true;
        fact.esp_value_disp = -0x30;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::EspCapture));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::EspValueOutsideExtent,
                    0x70002640, -0x10);
    }

    // Slot at the capture offset but with the wrong purpose.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002650);
        fact.esp_value_known = true;
        fact.esp_value_disp = -0x20;
        accesses.push_back(fact);
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::EhFrameBlob));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::AddressNotMaterialized,
                    0x70002650, -0x10);
    }

    // No slot at all for the capture offset.
    {
        std::vector<threads::FrameAccessFact> accesses;
        threads::FrameAccessFact fact =
            make_access(-0x10, 4, threads::FrameAccessKind::EspCapture,
                        0x70002660);
        fact.esp_value_known = true;
        fact.esp_value_disp = -0x20;
        accesses.push_back(fact);
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::AddressNotMaterialized,
                    0x70002660, -0x10);
    }
}

void test_materialize_overlap() {
    // Partial overlap.
    {
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        materialize.push_back(make_request(
            -0xC, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::GsCookie));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::SlotOverlap, 0, -0xC);
    }

    // Same range, different purpose -> overlap (not a duplicate).
    {
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::GsCookie));
        materialize.push_back(make_request(
            -0x10, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::SlotOverlap, 0,
                    -0x10);
    }

    // Adjacent (touching) slots are not an overlap.
    {
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        materialize.push_back(make_request(
            -0xC, 4, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.materialize = materialize;
        threads::FramePlan plan;
        threads::FramePlanError error;
        CHECK(threads::build_fixed_frame_plan(inputs, &plan, &error));
        CHECK(plan.materialized.size() == 2);
    }
}

void test_invalid_access_and_overflow() {
    // Zero-span access.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(-0x10, 0, threads::FrameAccessKind::Read,
                                       0x70002700));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidAccess,
                    0x70002700, -0x10);
    }

    // Zero-size materialize request.
    {
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            -0x10, 0, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidAccess, 0,
                    -0x10);
    }

    // Access range overflows i32.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(0x7FFFFFFC, 8,
                                       threads::FrameAccessKind::Read,
                                       0x70002710));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::Overflow, 0x70002710,
                    0x7FFFFFFC);
    }

    // Materialize range overflows i32.
    {
        std::vector<threads::FrameMaterializeRequest> materialize;
        materialize.push_back(make_request(
            0x7FFFFFFC, 8, threads::FrameSlotKind::Materialized,
            threads::FrameSlotPurpose::Other));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.materialize = materialize;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::Overflow, 0,
                    0x7FFFFFFC);
    }

    // hi rounds up past i32 max.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(0x7FFFFFF0, 8,
                                       threads::FrameAccessKind::Read,
                                       0x70002720));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::Overflow, 0, 0);
    }

    // Declared stack cannot be represented: lo below i32 min.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x80000001u;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidDeclaredStack,
                    0, 0);
    }

    // Declared stack at i32 min is representable in extent.lo but
    // handle_offset = -lo no longer fits FrameOffset -> Overflow.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x80000000u;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::Overflow, 0, 0);
    }

    // Empty extent: nothing declared/accessed/materialized.
    {
        threads::FramePlanInputs inputs = base_inputs();
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::EmptyExtent, 0, 0);
    }
}

void test_identity_stack_mode_dynamic() {
    // Invalid identity.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.function_ea = 0;
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::InvalidIdentity, 0, 0);
    }

    // Unsupported stack mode.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x10;
        inputs.stack_mode = static_cast<threads::FrameStackMode>(7);
        EXPECT_FAIL(inputs, threads::FramePlanErrorKind::UnsupportedStackMode,
                    0, 0);
    }

    // Dynamic alloca flag.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x10;
        inputs.has_dynamic_alloca = true;
        EXPECT_FAIL(inputs,
                    threads::FramePlanErrorKind::UnsupportedDynamicStack, 0, 0);
    }

    // Fuzzy-sp flag.
    {
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x10;
        inputs.has_fuzzy_sp = true;
        EXPECT_FAIL(inputs,
                    threads::FramePlanErrorKind::UnsupportedDynamicStack, 0, 0);
    }

    // EspRelative access.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(4, 4,
                                       threads::FrameAccessKind::EspRelative,
                                       0x70002800));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        EXPECT_FAIL(inputs,
                    threads::FramePlanErrorKind::EspRelativeAccessUnsupported,
                    0x70002800, 4);
    }

    // Dynamic flag is rejected before an EspRelative access is inspected.
    {
        std::vector<threads::FrameAccessFact> accesses;
        accesses.push_back(make_access(4, 4,
                                       threads::FrameAccessKind::EspRelative,
                                       0x70002810));
        threads::FramePlanInputs inputs = base_inputs();
        inputs.declared_stack_bytes = 0x20;
        inputs.accesses = accesses;
        inputs.has_dynamic_alloca = true;
        EXPECT_FAIL(inputs,
                    threads::FramePlanErrorKind::UnsupportedDynamicStack, 0, 0);
    }
}

void test_failure_atomicity_after_success() {
    std::vector<threads::FrameAccessFact> accesses;
    accesses.push_back(make_access(-0x10, 4, threads::FrameAccessKind::Read,
                                   0x70002900));
    threads::FramePlanInputs good = base_inputs();
    good.declared_stack_bytes = 0x10;
    good.accesses = accesses;

    threads::FramePlan plan;
    threads::FramePlanError error;
    CHECK(threads::build_fixed_frame_plan(good, &plan, &error));
    const threads::FramePlan good_plan = plan;

    // A following failed call must leave the previously successful plan
    // completely untouched.
    threads::FramePlanInputs bad = good;
    bad.function_ea = 0;
    error = make_error_sentinel();
    CHECK(!threads::build_fixed_frame_plan(bad, &plan, &error));
    CHECK(error.kind == threads::FramePlanErrorKind::InvalidIdentity);
    CHECK(same_plan(plan, good_plan));
}

}  // namespace

int main() {
    test_full_fixed_shape();
    test_local_only_frame();
    test_alignment_rounding();
    test_align_variants();
    test_materialize_dedupe_and_order();
    test_envelope_coverage();
    test_address_formed();
    test_esp_capture();
    test_materialize_overlap();
    test_invalid_access_and_overflow();
    test_identity_stack_mode_dynamic();
    test_failure_atomicity_after_success();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_frame_plan_probe: ok\n");
    return 0;
}
