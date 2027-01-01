#include "irminsul/storage/schema.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace {

using irminsul::COLUMN_TYPE;
using irminsul::ColumnDef;
using irminsul::ScalarValue;
using irminsul::Schema;
using irminsul::column_neon_lanes;
using irminsul::column_type_name;
using irminsul::column_type_size;
using irminsul::make_world_records_schema;
using irminsul::matches_type;
using irminsul::scalar_value_type;

constexpr auto kInvalidType = static_cast<COLUMN_TYPE>(255);

// Compile-time checks for type metadata and fallback handling
static_assert(column_type_size(COLUMN_TYPE::INT64) == 8);
static_assert(column_type_size(COLUMN_TYPE::DOUBLE) == 8);
static_assert(column_type_size(COLUMN_TYPE::UINT32) == 4);
static_assert(column_type_size(COLUMN_TYPE::STRING) == 4);
static_assert(column_type_size(kInvalidType) == 0);

static_assert(column_neon_lanes(COLUMN_TYPE::INT64) == 2);
static_assert(column_neon_lanes(COLUMN_TYPE::DOUBLE) == 2);
static_assert(column_neon_lanes(COLUMN_TYPE::UINT32) == 4);
static_assert(column_neon_lanes(COLUMN_TYPE::STRING) == 4);
static_assert(column_neon_lanes(kInvalidType) == 0);

static_assert(column_type_name(COLUMN_TYPE::INT64) == "INT64");
static_assert(column_type_name(COLUMN_TYPE::DOUBLE) == "DOUBLE");
static_assert(column_type_name(COLUMN_TYPE::UINT32) == "UINT32");
static_assert(column_type_name(COLUMN_TYPE::STRING) == "STRING");
static_assert(column_type_name(kInvalidType) == "UNKNOWN");

constexpr ScalarValue kConstInt{int64_t{42}};
constexpr ScalarValue kConstDouble{3.14};
constexpr ScalarValue kConstUint{uint32_t{7}};
static_assert(scalar_value_type(kConstInt) == COLUMN_TYPE::INT64);
static_assert(scalar_value_type(kConstDouble) == COLUMN_TYPE::DOUBLE);
static_assert(scalar_value_type(kConstUint) == COLUMN_TYPE::UINT32);
static_assert(matches_type(kConstInt, COLUMN_TYPE::INT64));
static_assert(!matches_type(kConstInt, COLUMN_TYPE::DOUBLE));
static_assert(matches_type(kConstDouble, COLUMN_TYPE::DOUBLE));
static_assert(!matches_type(kConstDouble, COLUMN_TYPE::UINT32));
static_assert(matches_type(kConstUint, COLUMN_TYPE::UINT32));
static_assert(!matches_type(kConstUint, COLUMN_TYPE::STRING));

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

bool check_scalar_values() {
    const ScalarValue v_int{int64_t{-99}};
    const ScalarValue v_double{2.718};
    const ScalarValue v_uint{uint32_t{123}};
    const ScalarValue v_str{std::string("Nahida")};

    if (scalar_value_type(v_int) != COLUMN_TYPE::INT64 ||
        !matches_type(v_int, COLUMN_TYPE::INT64) ||
        matches_type(v_int, COLUMN_TYPE::UINT32)) {
        std::fprintf(stderr, "FAIL: INT64 ScalarValue checks failed\n");
        return false;
    }
    if (scalar_value_type(v_double) != COLUMN_TYPE::DOUBLE ||
        !matches_type(v_double, COLUMN_TYPE::DOUBLE) ||
        matches_type(v_double, COLUMN_TYPE::INT64)) {
        std::fprintf(stderr, "FAIL: DOUBLE ScalarValue checks failed\n");
        return false;
    }
    if (scalar_value_type(v_uint) != COLUMN_TYPE::UINT32 ||
        !matches_type(v_uint, COLUMN_TYPE::UINT32) ||
        matches_type(v_uint, COLUMN_TYPE::STRING)) {
        std::fprintf(stderr, "FAIL: UINT32 ScalarValue checks failed\n");
        return false;
    }
    if (scalar_value_type(v_str) != COLUMN_TYPE::STRING ||
        !matches_type(v_str, COLUMN_TYPE::STRING) ||
        matches_type(v_str, COLUMN_TYPE::UINT32)) {
        std::fprintf(stderr, "FAIL: STRING ScalarValue checks failed\n");
        return false;
    }
    return true;
}

bool check_default_schema() {
    const Schema empty{};
    if (!empty.table_name().empty() ||
        empty.column_count() != 0 ||
        !empty.columns().empty() ||
        empty.find_column("entity_id").has_value() ||
        empty.row_byte_width() != 0) {
        std::fprintf(stderr, "FAIL: default-constructed Schema state unexpected\n");
        return false;
    }
    return expect_throws<std::out_of_range>("default Schema::column(0)", [&]() {
        (void)empty.column(0);
    });
}

bool check_custom_schema() {
    const Schema s(
        "characters",
        {
            {"name",      COLUMN_TYPE::STRING, 99},
            {"element",   COLUMN_TYPE::UINT32, 42},
            {"entity_id", COLUMN_TYPE::INT64,  7},
            {"crit_rate", COLUMN_TYPE::DOUBLE, 13},
        },
        "entity_id"
    );

    if (s.table_name() != "characters" ||
        s.column_count() != 4 ||
        s.key_column_index() != 2 ||
        s.row_byte_width() != 4 + 4 + 8 + 8) {
        std::fprintf(stderr, "FAIL: custom Schema metadata mismatch\n");
        return false;
    }

    for (uint32_t i = 0; i < s.column_count(); ++i) {
        if (s.column(i).index != i) {
            std::fprintf(stderr, "FAIL: column %u index was %u (expected overwritten)\n",
                         i, s.column(i).index);
            return false;
        }
    }

    if (s.find_column("name") != 0 ||
        s.find_column("element") != 1 ||
        s.find_column("entity_id") != 2 ||
        s.find_column("crit_rate") != 3 ||
        s.find_column("nonexistent").has_value()) {
        std::fprintf(stderr, "FAIL: custom Schema find_column mismatch\n");
        return false;
    }

    return expect_throws<std::out_of_range>("custom Schema::column(4)", [&]() {
        (void)s.column(4);
    });
}

bool check_invalid_schemas() {
    if (!expect_throws<std::invalid_argument>("empty table name", []() {
            (void)Schema("", {{"id", COLUMN_TYPE::INT64}}, "id");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("empty columns", []() {
            (void)Schema("t", {}, "id");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("empty column name", []() {
            (void)Schema("t", {{"", COLUMN_TYPE::INT64}}, "");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("duplicate column names", []() {
            (void)Schema("t", {{"id", COLUMN_TYPE::INT64}, {"id", COLUMN_TYPE::DOUBLE}}, "id");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("missing key column", []() {
            (void)Schema("t", {{"id", COLUMN_TYPE::INT64}}, "other");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("DOUBLE key column", []() {
            (void)Schema("t", {{"id", COLUMN_TYPE::DOUBLE}}, "id");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("UINT32 key column", []() {
            (void)Schema("t", {{"id", COLUMN_TYPE::UINT32}}, "id");
        })) {
        return false;
    }
    if (!expect_throws<std::invalid_argument>("STRING key column", []() {
            (void)Schema("t", {{"id", COLUMN_TYPE::STRING}}, "id");
        })) {
        return false;
    }
    return true;
}

bool check_world_records_schema() {
    const Schema s = make_world_records_schema();
    if (s.table_name() != "world_records" ||
        s.column_count() != 5 ||
        s.key_column_index() != 0 ||
        s.row_byte_width() != 32) {
        std::fprintf(stderr, "FAIL: world_records schema summary mismatch\n");
        return false;
    }

    const ColumnDef expected[] = {
        {"entity_id",   COLUMN_TYPE::INT64,  0},
        {"entity_name", COLUMN_TYPE::STRING, 1},
        {"region",      COLUMN_TYPE::STRING, 2},
        {"power_level", COLUMN_TYPE::INT64,  3},
        {"resonance",   COLUMN_TYPE::DOUBLE, 4},
    };
    for (uint32_t i = 0; i < 5; ++i) {
        const auto& col = s.column(i);
        if (col.name != expected[i].name ||
            col.type != expected[i].type ||
            col.index != expected[i].index ||
            s.find_column(expected[i].name) != i) {
            std::fprintf(stderr, "FAIL: world_records column %u mismatch\n", i);
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    if (!check_scalar_values()) return EXIT_FAILURE;
    if (!check_default_schema()) return EXIT_FAILURE;
    if (!check_custom_schema()) return EXIT_FAILURE;
    if (!check_invalid_schemas()) return EXIT_FAILURE;
    if (!check_world_records_schema()) return EXIT_FAILURE;

    std::printf("PASS: schema unit tests\n");
    return EXIT_SUCCESS;
}
