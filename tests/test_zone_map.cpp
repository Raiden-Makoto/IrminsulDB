#include "irminsul/storage/zone_map.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace {

using irminsul::COLUMN_TYPE;
using irminsul::ColumnBounds;
using irminsul::ColumnPredicate;
using irminsul::CompareOp;
using irminsul::DataChunk;
using irminsul::PhysicalValue;
using irminsul::Schema;
using irminsul::ZoneMap;
using irminsul::make_world_records_schema;

static_assert(sizeof(ColumnBounds) == 24);

template <typename Ex, typename Fn>
bool expect_throws(const char* label, Fn&& fn) {
    try {
        fn();
    } catch (const Ex&) {
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s threw unexpected exception: %s\n", label, e.what());
        return false;
    }
    std::fprintf(stderr, "FAIL: %s did not throw expected exception\n", label);
    return false;
}

template <typename T>
bool check_ordered_range_ops(ColumnBounds b, T lo, T hi, T below, T mid, T above, const char* label) {
    b.update(PhysicalValue{lo});
    b.update(PhysicalValue{hi});

    // Must prune
    if (b.may_match(CompareOp::LT, PhysicalValue{lo}) ||
        b.may_match(CompareOp::GT, PhysicalValue{hi}) ||
        b.may_match(CompareOp::EQ, PhysicalValue{below}) ||
        b.may_match(CompareOp::EQ, PhysicalValue{above}) ||
        b.may_match(CompareOp::LE, PhysicalValue{below}) ||
        b.may_match(CompareOp::GE, PhysicalValue{above})) {
        std::fprintf(stderr, "FAIL: %s [100, 200] failed to prune impossible predicate\n", label);
        return false;
    }

    // Must keep
    if (!b.may_match(CompareOp::LE, PhysicalValue{lo}) ||
        !b.may_match(CompareOp::GE, PhysicalValue{hi}) ||
        !b.may_match(CompareOp::EQ, PhysicalValue{lo}) ||
        !b.may_match(CompareOp::EQ, PhysicalValue{hi}) ||
        !b.may_match(CompareOp::EQ, PhysicalValue{mid}) ||
        !b.may_match(CompareOp::LT, PhysicalValue{static_cast<T>(lo + 1)}) ||
        !b.may_match(CompareOp::GT, PhysicalValue{static_cast<T>(hi - 1)}) ||
        !b.may_match(CompareOp::NEQ, PhysicalValue{lo}) ||
        !b.may_match(CompareOp::NEQ, PhysicalValue{hi})) {
        std::fprintf(stderr, "FAIL: %s [100, 200] falsely pruned valid predicate\n", label);
        return false;
    }
    return true;
}

template <typename T>
bool check_constant_bound(ColumnBounds b, T val, T below, T above, const char* label) {
    b.update(PhysicalValue{val});

    if (b.may_match(CompareOp::NEQ, PhysicalValue{val}) ||
        b.may_match(CompareOp::LT, PhysicalValue{val}) ||
        b.may_match(CompareOp::GT, PhysicalValue{val}) ||
        b.may_match(CompareOp::EQ, PhysicalValue{below}) ||
        b.may_match(CompareOp::EQ, PhysicalValue{above})) {
        std::fprintf(stderr, "FAIL: %s [42, 42] failed to prune impossible predicate\n", label);
        return false;
    }
    if (!b.may_match(CompareOp::EQ, PhysicalValue{val}) ||
        !b.may_match(CompareOp::LE, PhysicalValue{val}) ||
        !b.may_match(CompareOp::GE, PhysicalValue{val}) ||
        !b.may_match(CompareOp::NEQ, PhysicalValue{below}) ||
        !b.may_match(CompareOp::NEQ, PhysicalValue{above})) {
        std::fprintf(stderr, "FAIL: %s [42, 42] falsely pruned valid predicate\n", label);
        return false;
    }
    return true;
}

bool check_operator_boundaries() {
    if (!check_ordered_range_ops<int64_t>(ColumnBounds(COLUMN_TYPE::INT64), 100, 200, 99, 150, 201, "INT64") ||
        !check_ordered_range_ops<uint32_t>(ColumnBounds(COLUMN_TYPE::UINT32), 100, 200, 99, 150, 201, "UINT32") ||
        !check_ordered_range_ops<double>(ColumnBounds(COLUMN_TYPE::DOUBLE), 100.0, 200.0, 99.0, 150.0, 201.0, "DOUBLE")) {
        return false;
    }

    if (!check_constant_bound<int64_t>(ColumnBounds(COLUMN_TYPE::INT64), 42, 41, 43, "INT64") ||
        !check_constant_bound<uint32_t>(ColumnBounds(COLUMN_TYPE::UINT32), 42, 41, 43, "UINT32") ||
        !check_constant_bound<double>(ColumnBounds(COLUMN_TYPE::DOUBLE), 42.0, 41.0, 43.0, "DOUBLE")) {
        return false;
    }

    // DOUBLE NaN edge cases
    const double qnan = std::numeric_limits<double>::quiet_NaN();

    // All-NaN chunk: only NEQ can match
    ColumnBounds all_nan(COLUMN_TYPE::DOUBLE);
    all_nan.update_f64(qnan);
    if (all_nan.empty() ||
        all_nan.may_match(CompareOp::EQ, PhysicalValue{10.0}) ||
        all_nan.may_match(CompareOp::LT, PhysicalValue{10.0}) ||
        all_nan.may_match(CompareOp::LE, PhysicalValue{10.0}) ||
        all_nan.may_match(CompareOp::GT, PhysicalValue{10.0}) ||
        all_nan.may_match(CompareOp::GE, PhysicalValue{10.0}) ||
        !all_nan.may_match(CompareOp::NEQ, PhysicalValue{10.0}) ||
        !all_nan.may_match(CompareOp::NEQ, PhysicalValue{qnan}) ||
        all_nan.may_match(CompareOp::EQ, PhysicalValue{qnan})) {
        std::fprintf(stderr, "FAIL: all-NaN DOUBLE bounds mismatch\n");
        return false;
    }

    // Mixed finite + NaN chunk: ordered ops still prune via [min, max], NEQ is always true
    ColumnBounds mixed_nan(COLUMN_TYPE::DOUBLE);
    mixed_nan.update_f64(10.0);
    mixed_nan.update_f64(qnan);
    mixed_nan.update_f64(20.0);
    if (!mixed_nan.may_match(CompareOp::NEQ, PhysicalValue{15.0}) ||
        mixed_nan.may_match(CompareOp::LT, PhysicalValue{10.0}) ||
        mixed_nan.may_match(CompareOp::GT, PhysicalValue{20.0}) ||
        mixed_nan.may_match(CompareOp::EQ, PhysicalValue{5.0}) ||
        !mixed_nan.may_match(CompareOp::EQ, PhysicalValue{15.0}) ||
        !mixed_nan.may_match(CompareOp::NEQ, PhysicalValue{qnan}) ||
        mixed_nan.may_match(CompareOp::EQ, PhysicalValue{qnan})) {
        std::fprintf(stderr, "FAIL: mixed finite+NaN DOUBLE bounds mismatch\n");
        return false;
    }

    // Constant finite + NaN: NEQ target equal to the finite value must NOT prune (NaN != 42 is true)
    ColumnBounds const_plus_nan(COLUMN_TYPE::DOUBLE);
    const_plus_nan.update_f64(42.0);
    const_plus_nan.update_f64(qnan);
    if (!const_plus_nan.may_match(CompareOp::NEQ, PhysicalValue{42.0})) {
        std::fprintf(stderr, "FAIL: [42.0, NaN] falsely pruned != 42.0\n");
        return false;
    }

    return true;
}

bool check_string_inequality_conservatism() {
    ColumnBounds str_bounds(COLUMN_TYPE::STRING);
    str_bounds.update_u32(2);
    str_bounds.update_u32(5);

    // Must prune out-of-range equality
    if (str_bounds.may_match(CompareOp::EQ, PhysicalValue{uint32_t{1}}) ||
        str_bounds.may_match(CompareOp::EQ, PhysicalValue{uint32_t{6}})) {
        std::fprintf(stderr, "FAIL: STRING [2, 5] failed to prune == 1 or == 6\n");
        return false;
    }

    // Must keep in-range equality, inequality, and ALL ordered inequalities
    if (!str_bounds.may_match(CompareOp::EQ, PhysicalValue{uint32_t{2}}) ||
        !str_bounds.may_match(CompareOp::EQ, PhysicalValue{uint32_t{5}}) ||
        !str_bounds.may_match(CompareOp::NEQ, PhysicalValue{uint32_t{1}}) ||
        !str_bounds.may_match(CompareOp::NEQ, PhysicalValue{uint32_t{2}}) ||
        !str_bounds.may_match(CompareOp::LT, PhysicalValue{uint32_t{1}}) ||
        !str_bounds.may_match(CompareOp::LE, PhysicalValue{uint32_t{1}}) ||
        !str_bounds.may_match(CompareOp::GT, PhysicalValue{uint32_t{6}}) ||
        !str_bounds.may_match(CompareOp::GE, PhysicalValue{uint32_t{6}})) {
        std::fprintf(stderr, "FAIL: STRING [2, 5] falsely pruned predicate\n");
        return false;
    }

    // Constant STRING [3, 3]: prunes != 3, keeps != 4, never prunes < or >
    ColumnBounds const_str(COLUMN_TYPE::STRING);
    const_str.update_u32(3);
    if (const_str.may_match(CompareOp::NEQ, PhysicalValue{uint32_t{3}}) ||
        !const_str.may_match(CompareOp::NEQ, PhysicalValue{uint32_t{4}}) ||
        !const_str.may_match(CompareOp::LT, PhysicalValue{uint32_t{1}}) ||
        !const_str.may_match(CompareOp::GT, PhysicalValue{uint32_t{6}})) {
        std::fprintf(stderr, "FAIL: STRING [3, 3] pruning mismatch\n");
        return false;
    }
    return true;
}

bool check_merge_and_rebuild() {
    const Schema schema = make_world_records_schema();
    DataChunk chunk(schema);

    // Row 0 and row 3 hold extreme min/max values that will be erased
    const std::array<PhysicalValue, 5> rows[] = {
        {int64_t{1},   uint32_t{0},  uint32_t{0}, int64_t{1},    double{-100.0}},
        {int64_t{100}, uint32_t{2},  uint32_t{1}, int64_t{500},  double{10.5}},
        {int64_t{200}, uint32_t{5},  uint32_t{4}, int64_t{800},  double{20.5}},
        {int64_t{999}, uint32_t{99}, uint32_t{9}, int64_t{9999}, double{500.0}},
    };
    for (const auto& r : rows) {
        chunk.append_row(r);
    }

    chunk.erase_row(0);
    chunk.erase_row(3);

    const ZoneMap rebuilt = ZoneMap::from_chunk(schema, chunk);
    if (rebuilt.empty() || rebuilt.column_count() != 5 ||
        rebuilt.column(0).min_val.i64 != 100 || rebuilt.column(0).max_val.i64 != 200 ||
        rebuilt.column(1).min_val.u32 != 2   || rebuilt.column(1).max_val.u32 != 5 ||
        rebuilt.column(2).min_val.u32 != 1   || rebuilt.column(2).max_val.u32 != 4 ||
        rebuilt.column(3).min_val.i64 != 500 || rebuilt.column(3).max_val.i64 != 800 ||
        rebuilt.column(4).min_val.f64 != 10.5 || rebuilt.column(4).max_val.f64 != 20.5) {
        std::fprintf(stderr, "FAIL: ZoneMap::from_chunk did not skip erased rows tightly\n");
        return false;
    }

    // Erase all remaining rows: from_chunk must be empty and prune everything
    chunk.erase_row(1);
    chunk.erase_row(2);
    const ZoneMap empty_zm = ZoneMap::from_chunk(schema, chunk);
    const ColumnPredicate pred{0, CompareOp::EQ, PhysicalValue{int64_t{100}}};
    if (!empty_zm.empty() ||
        empty_zm.may_match(pred) ||
        empty_zm.may_match_all(std::span<const ColumnPredicate>{}) ||
        empty_zm.may_match_all(std::span<const ColumnPredicate>{&pred, 1})) {
        std::fprintf(stderr, "FAIL: all-erased ZoneMap should be empty and prune all predicates\n");
        return false;
    }

    // Merge two child ZoneMaps and verify union across all 5 columns
    ZoneMap left(schema);
    const std::array<PhysicalValue, 5> left_row = {
        int64_t{10}, uint32_t{3}, uint32_t{2}, int64_t{400}, double{1.5},
    };
    left.update_row(left_row);

    ZoneMap right(schema);
    const std::array<PhysicalValue, 5> right_row = {
        int64_t{50}, uint32_t{1}, uint32_t{8}, int64_t{100}, double{9.5},
    };
    right.update_row(right_row);

    left.merge(right);
    if (left.column(0).min_val.i64 != 10  || left.column(0).max_val.i64 != 50 ||
        left.column(1).min_val.u32 != 1   || left.column(1).max_val.u32 != 3 ||
        left.column(2).min_val.u32 != 2   || left.column(2).max_val.u32 != 8 ||
        left.column(3).min_val.i64 != 100 || left.column(3).max_val.i64 != 400 ||
        left.column(4).min_val.f64 != 1.5 || left.column(4).max_val.f64 != 9.5) {
        std::fprintf(stderr, "FAIL: ZoneMap::merge union mismatch\n");
        return false;
    }

    // Merging empty into non-empty and non-empty into empty preserves bounds
    ZoneMap empty_child(schema);
    left.merge(empty_child);
    empty_child.merge(left);
    if (empty_child.empty() ||
        empty_child.column(0).min_val.i64 != 10 || empty_child.column(0).max_val.i64 != 50 ||
        empty_child.column(4).min_val.f64 != 1.5 || empty_child.column(4).max_val.f64 != 9.5) {
        std::fprintf(stderr, "FAIL: ZoneMap::merge with empty ZoneMap mismatch\n");
        return false;
    }

    // Reset clears bounds back to empty
    left.reset();
    if (!left.empty()) {
        std::fprintf(stderr, "FAIL: ZoneMap::reset did not clear bounds\n");
        return false;
    }

    return true;
}

bool check_may_match_all_and_validation() {
    const Schema schema = make_world_records_schema();
    ZoneMap zm(schema);
    const std::array<PhysicalValue, 5> r1 = {
        int64_t{100}, uint32_t{2}, uint32_t{1}, int64_t{500}, double{10.0},
    };
    const std::array<PhysicalValue, 5> r2 = {
        int64_t{200}, uint32_t{5}, uint32_t{4}, int64_t{800}, double{20.0},
    };
    zm.update_row(r1);
    zm.update_row(r2);

    const std::array<ColumnPredicate, 2> matching_preds = {
        ColumnPredicate{0, CompareOp::GE, PhysicalValue{int64_t{150}}},
        ColumnPredicate{3, CompareOp::LE, PhysicalValue{int64_t{600}}},
    };
    const std::array<ColumnPredicate, 2> pruning_preds = {
        ColumnPredicate{0, CompareOp::GE, PhysicalValue{int64_t{150}}},
        ColumnPredicate{3, CompareOp::GT, PhysicalValue{int64_t{800}}},
    };
    if (!zm.may_match_all(matching_preds) || zm.may_match_all(pruning_preds)) {
        std::fprintf(stderr, "FAIL: ZoneMap::may_match_all mismatch\n");
        return false;
    }

    // update_row wrong count
    const std::array<PhysicalValue, 2> short_row = {int64_t{1}, uint32_t{2}};
    if (!expect_throws<std::invalid_argument>("update_row wrong count", [&]() {
            zm.update_row(short_row);
        })) {
        return false;
    }

    // update_row mid-row type mismatch must NOT mutate earlier columns
    const std::array<PhysicalValue, 5> bad_row = {
        int64_t{1}, uint32_t{0}, uint32_t{0}, int64_t{1}, int64_t{999},  // col 4 expects double
    };
    if (!expect_throws<std::invalid_argument>("update_row mid-row type mismatch", [&]() {
            zm.update_row(bad_row);
        })) {
        return false;
    }
    if (zm.column(0).min_val.i64 != 100 || zm.column(3).min_val.i64 != 500) {
        std::fprintf(stderr, "FAIL: update_row type mismatch partially mutated ZoneMap\n");
        return false;
    }

    // merge schema mismatch (different count and same count with different column types)
    const Schema short_schema("short", {{"entity_id", COLUMN_TYPE::INT64}}, "entity_id");
    ZoneMap wrong_count_zm(short_schema);
    if (!expect_throws<std::invalid_argument>("merge mismatched column count", [&]() {
            zm.merge(wrong_count_zm);
        })) {
        return false;
    }

    const Schema mismatch_schema(
        "mismatch",
        {
            {"entity_id",   COLUMN_TYPE::INT64},
            {"entity_name", COLUMN_TYPE::INT64},  // differs from STRING
            {"region",      COLUMN_TYPE::STRING},
            {"power_level", COLUMN_TYPE::INT64},
            {"resonance",   COLUMN_TYPE::DOUBLE},
        },
        "entity_id"
    );
    ZoneMap wrong_type_zm(mismatch_schema);
    if (!expect_throws<std::invalid_argument>("merge mismatched column types", [&]() {
            zm.merge(wrong_type_zm);
        })) {
        return false;
    }

    // from_chunk schema mismatch
    DataChunk wrong_count_chunk(short_schema);
    DataChunk wrong_type_chunk(mismatch_schema);
    if (!expect_throws<std::invalid_argument>("from_chunk mismatched column count", [&]() {
            (void)ZoneMap::from_chunk(schema, wrong_count_chunk);
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("from_chunk mismatched column types", [&]() {
            (void)ZoneMap::from_chunk(schema, wrong_type_chunk);
        })) {
        return false;
    }

    return true;
}

}  // namespace

int main() {
    if (!check_operator_boundaries()) return EXIT_FAILURE;
    if (!check_string_inequality_conservatism()) return EXIT_FAILURE;
    if (!check_merge_and_rebuild()) return EXIT_FAILURE;
    if (!check_may_match_all_and_validation()) return EXIT_FAILURE;

    std::printf("PASS: zone_map unit tests\n");
    return EXIT_SUCCESS;
}
