// Synthetic guard for Stage 1 MVP of the pure x86 type-dataflow lattice.
#include <cstdio>
#include <string>
#include <vector>

#include "dataflow/indirect_dataflow.h"
#include "dataflow/type_lattice.h"

using namespace age::engine::dataflow;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void test_join_basics() {
    std::vector<DataflowWarning> warnings;
    const Type bot = Type::make_bottom();
    const Type unk = Type::make_unknown();
    const Type sc = Type::make_scalar();

    check(join_types(bot, sc, &warnings).kind == TypeKind::Scalar,
          "join(Bottom, Scalar) == Scalar");
    check(join_types(sc, bot, &warnings).kind == TypeKind::Scalar,
          "join(Scalar, Bottom) == Scalar");
    check(join_types(sc, sc, &warnings).kind == TypeKind::Scalar,
          "join(Scalar, Scalar) == Scalar");
    check(join_types(sc, unk, &warnings).kind == TypeKind::Unknown,
          "join(Scalar, Unknown) == Unknown");

    // FnPtr union with compatible ABI.
    AbiSummary abi_this;
    abi_this.reg_arg_mask = 0x02;  // ecx
    BoundedEaSet s1;
    s1.insert(0x00401000u);
    BoundedEaSet s2;
    s2.insert(0x00402000u);
    const Type fp1 = Type::make_fn_ptr(abi_this, s1);
    const Type fp2 = Type::make_fn_ptr(AbiSummary{}, s2);
    const Type fp_join = join_types(fp1, fp2, &warnings);
    check(fp_join.kind == TypeKind::FnPtr, "FnPtr compatible join stays FnPtr");
    check(fp_join.abi.reg_arg_mask == 0x02, "FnPtr join keeps non-empty ABI");
    check(fp_join.targets.eas.size() == 2, "FnPtr join merges targets");
    check(warnings.empty(), "compatible FnPtr join emits no warnings");

    // BoundedUnion flattening and overflow -> Unknown.
    Type acc = Type::make_scalar();
    for (std::uint32_t i = 0; i < kMaxUnionMembers; ++i) {
        acc = join_types(acc, Type::make_ptr(i + 1, 0), &warnings);
    }
    check(acc.kind == TypeKind::Unknown,
          "BoundedUnion overflow degrades to Unknown");
    bool saw_overflow = false;
    for (const auto& w : warnings) {
        if (w.kind == WarningKind::UnionOverflow) {
            saw_overflow = true;
        }
    }
    check(saw_overflow, "BoundedUnion overflow emits union_overflow warning");
}

void test_record_join_cycle_guard() {
    std::vector<DataflowWarning> warnings;
    Type r1 = Type::make_record(1);
    r1.set_field(0, 4, Type::make_scalar());
    r1.set_field(4, 8, Type::make_ptr(1, 0));

    Type r2 = Type::make_record(1);
    r2.set_field(4, 8, Type::make_ptr(1, 0));
    r2.set_field(8, 12, Type::make_fn_ptr(AbiSummary{}));

    const Type merged = join_types(r1, r2, &warnings);
    check(merged.kind == TypeKind::Record && merged.record_id == 1,
          "Record join preserves record_id");
    check(merged.fields.size() == 3, "Record join merges all offsets");
    check(merged.fields.count(0) && merged.fields.count(4) &&
              merged.fields.count(8),
          "Record join keeps offsets 0, 4, 8");

    // Explicit visited cycle guard test.
    JoinContext ctx;
    ctx.visited_records.insert({1, 1});
    ctx.warnings = &warnings;
    const Type cyc = join_types(r1, r2, ctx);
    check(cyc.kind == TypeKind::Record && cyc.record_id == 1 &&
              cyc.fields.empty(),
          "Cycle guard terminates on visited (id1, id2)");
}

void test_locked_override_preservation() {
    std::vector<DataflowWarning> warnings;
    Type locked_ptr = Type::make_ptr(42, 0, true);
    const Type unk = Type::make_unknown();
    check(join_types(locked_ptr, unk, &warnings).structural_equals(locked_ptr),
          "locked LHS preserved against Unknown");
    check(join_types(unk, locked_ptr, &warnings).structural_equals(locked_ptr),
          "locked RHS preserved against Unknown");

    clear_if_unlocked(locked_ptr);
    check(locked_ptr.kind == TypeKind::Ptr && locked_ptr.target_type == 42,
          "clear_if_unlocked preserves locked override");

    Type unlocked = Type::make_scalar();
    clear_if_unlocked(unlocked);
    check(unlocked.kind == TypeKind::Unknown,
          "clear_if_unlocked clears unlocked slot");
}

void test_fn_ptr_arithmetic_warning() {
    std::vector<DataflowWarning> warnings;
    BoundedEaSet targets;
    targets.insert(0x00410000u);
    const Type fp = Type::make_fn_ptr(AbiSummary{}, targets);
    const Type after =
        apply_arithmetic(fp, 0x00420123u, "add", warnings, 0x00420000u);
    check(after.kind == TypeKind::Unknown,
          "apply_arithmetic on FnPtr degrades to Unknown");
    check(warnings.size() == 1 &&
              warnings[0].kind == WarningKind::FnPtrArithmetic &&
              warnings[0].site_ea == 0x00420123u,
          "apply_arithmetic emits fn_ptr_arithmetic warning");
}

void test_promote_abi_mask_chain() {
    std::uint8_t mask_a = 0x00;
    std::uint8_t mask_b = 0x00;
    const std::uint8_t mask_c = 0x02;  // ecx

    check(promote_abi_mask(mask_b, mask_c), "B promotes ecx from C");
    check(promote_abi_mask(mask_a, mask_b), "A promotes ecx from B");
    check(mask_a == 0x02 && mask_b == 0x02,
          "A -> B -> C chain propagates ecx");
    check(!promote_abi_mask(mask_a, mask_b),
          "promote_abi_mask returns false when already converged");
}

void test_tsv_serialization_deterministic() {
    std::vector<DataflowWarning> warnings{
        {0x00402000u, 0x00401000u, WarningKind::UnionOverflow, "ov"},
        {0x00401010u, 0x00401000u, WarningKind::FnPtrArithmetic, "op=add"},
    };
    const std::string w1 = serialize_dataflow_warnings_tsv(warnings);
    std::swap(warnings[0], warnings[1]);
    const std::string w2 = serialize_dataflow_warnings_tsv(warnings);
    check(w1 == w2, "dataflow_warnings.auto.tsv is deterministic");
    check(w1.find("code\tfunc_ea\tinsn_ea\tdetail\n") == 0,
          "dataflow_warnings.auto.tsv header matches design");

    Type r2 = Type::make_record(2);
    r2.set_field(4, 8, Type::make_ptr(3, 0));
    Type r1 = Type::make_record(1);
    r1.set_field(0, 4, Type::make_scalar());
    const std::string t1 = serialize_types_tsv({r2, r1});
    const std::string t2 = serialize_types_tsv({r1, r2});
    check(t1 == t2, "types.auto.tsv is deterministic");
    check(t1.find("type_id\toffset\tend_offset\tkind\ttarget\n") == 0,
          "types.auto.tsv header matches design");
}

}  // namespace

int main() {
    test_join_basics();
    test_record_join_cycle_guard();
    test_locked_override_preservation();
    test_fn_ptr_arithmetic_warning();
    test_promote_abi_mask_chain();
    test_tsv_serialization_deterministic();

    if (g_failures != 0) {
        std::fprintf(stderr, "dataflow_lattice_guard: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("dataflow_lattice_guard: PASS\n");
    return 0;
}
