#include "irminsul/storage/data_chunk.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <vector>

namespace {

using irminsul::BITMASK_WORDS;
using irminsul::Bitmask;
using irminsul::CACHE_LINE_SIZE;
using irminsul::CHUNK_SIZE;
using irminsul::COLUMN_TYPE;
using irminsul::ColumnBuffer;
using irminsul::DataChunk;
using irminsul::PhysicalValue;
using irminsul::Schema;
using irminsul::SelectionVector;
using irminsul::make_world_records_schema;

// Compile-time layout and Phase 1 deliverable checks
static_assert(CHUNK_SIZE == 2048);
static_assert(CACHE_LINE_SIZE == 128);
static_assert(BITMASK_WORDS == 32);
static_assert(alignof(Bitmask) == 128);
static_assert(sizeof(Bitmask) == 256);
static_assert(alignof(SelectionVector) == 128);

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

bool check_all_zero(const std::byte* data, std::size_t len, const char* label) {
    for (std::size_t i = 0; i < len; ++i) {
        if (data[i] != std::byte{0}) {
            std::fprintf(stderr, "FAIL: %s non-zero byte at offset %zu\n", label, i);
            return false;
        }
    }
    return true;
}

bool check_bitmask_and_selection_vector() {
    Bitmask mask{};
    mask.clear_all();
    if (!mask.none() || mask.popcount() != 0) {
        std::fprintf(stderr, "FAIL: cleared Bitmask should be empty\n");
        return false;
    }

    const uint16_t counts[] = {0, 1, 63, 64, 65, 1024, 2047, 2048};
    for (uint16_t n : counts) {
        mask.set_first_n(n);
        if (mask.popcount() != n || mask.none() != (n == 0)) {
            std::fprintf(stderr, "FAIL: set_first_n(%u) popcount/none mismatch\n", n);
            return false;
        }
        for (uint16_t i = 0; i < CHUNK_SIZE; ++i) {
            if (mask.test(i) != (i < n)) {
                std::fprintf(stderr, "FAIL: set_first_n(%u) wrong bit at %u\n", n, i);
                return false;
            }
        }
    }

    // Exercise set/clear across 64-bit word boundaries
    mask.clear_all();
    const uint16_t boundary_bits[] = {0, 63, 64, 127, 128, 1023, 1024, 2047};
    for (uint16_t b : boundary_bits) {
        mask.set(b);
    }
    if (mask.popcount() != 8) {
        std::fprintf(stderr, "FAIL: boundary set popcount mismatch\n");
        return false;
    }
    mask.clear(64);
    mask.clear(1024);
    if (mask.test(64) || mask.test(1024) || !mask.test(63) || !mask.test(1023) ||
        mask.popcount() != 6) {
        std::fprintf(stderr, "FAIL: boundary clear mismatch\n");
        return false;
    }

    SelectionVector sel{};
    mask.to_selection_vector(sel);
    const uint16_t expected_sel[] = {0, 63, 127, 128, 1023, 2047};
    if (sel.count != 6) {
        std::fprintf(stderr, "FAIL: SelectionVector count = %u, expected 6\n", sel.count);
        return false;
    }
    for (uint16_t i = 0; i < 6; ++i) {
        if (sel.indices[i] != expected_sel[i]) {
            std::fprintf(stderr, "FAIL: SelectionVector[%u] = %u, expected %u\n",
                         i, sel.indices[i], expected_sel[i]);
            return false;
        }
    }
    sel.reset();
    if (sel.count != 0) {
        std::fprintf(stderr, "FAIL: SelectionVector::reset() did not clear count\n");
        return false;
    }

    // Exercise insert_live_bit across word boundaries with mixed live/erased bits
    std::array<bool, CHUNK_SIZE> model{};
    mask.clear_all();
    auto set_both = [&](uint16_t pos) {
        mask.set(pos);
        model[pos] = true;
    };
    auto insert_both = [&](uint16_t pos) {
        mask.insert_live_bit(pos);
        for (std::size_t i = CHUNK_SIZE - 1; i > pos; --i) {
            model[i] = model[i - 1];
        }
        model[pos] = true;
    };

    set_both(0);
    set_both(62);
    set_both(63);
    set_both(126);
    set_both(127);
    set_both(2046);
    insert_both(0);
    insert_both(63);
    insert_both(64);
    insert_both(2047);

    uint16_t expected_pop = 0;
    for (uint16_t i = 0; i < CHUNK_SIZE; ++i) {
        if (mask.test(i) != model[i]) {
            std::fprintf(stderr, "FAIL: insert_live_bit mismatch at bit %u\n", i);
            return false;
        }
        if (model[i]) ++expected_pop;
    }
    if (mask.popcount() != expected_pop) {
        std::fprintf(stderr, "FAIL: insert_live_bit popcount mismatch\n");
        return false;
    }
    return true;
}

bool check_column_buffer() {
    const COLUMN_TYPE types[] = {
        COLUMN_TYPE::INT64,
        COLUMN_TYPE::DOUBLE,
        COLUMN_TYPE::UINT32,
        COLUMN_TYPE::STRING,
    };
    const std::size_t sizes[] = {8, 8, 4, 4};

    for (std::size_t t = 0; t < 4; ++t) {
        ColumnBuffer buf(types[t]);
        const auto addr = reinterpret_cast<std::uintptr_t>(buf.raw_data());
        if (addr % CACHE_LINE_SIZE != 0) {
            std::fprintf(stderr, "FAIL: ColumnBuffer not 128-byte aligned\n");
            return false;
        }
        if (buf.type() != types[t] ||
            buf.elem_size() != sizes[t] ||
            buf.byte_capacity() != CHUNK_SIZE * sizes[t]) {
            std::fprintf(stderr, "FAIL: ColumnBuffer metadata mismatch\n");
            return false;
        }
        if (!check_all_zero(buf.raw_data(), buf.byte_capacity(), "ColumnBuffer init")) {
            return false;
        }
        if (buf.active_bytes(10).size() != 10 * sizes[t] ||
            buf.mutable_active_bytes(10).size() != 10 * sizes[t]) {
            std::fprintf(stderr, "FAIL: ColumnBuffer active_bytes size mismatch\n");
            return false;
        }
    }

    // Invalid COLUMN_TYPE must throw std::invalid_argument
    if (!expect_throws<std::invalid_argument>("ColumnBuffer invalid type", []() {
            (void)ColumnBuffer(static_cast<COLUMN_TYPE>(255));
        })) {
        return false;
    }

    // Move semantics preserve pointer and contents
    ColumnBuffer src(COLUMN_TYPE::INT64);
    src.as<int64_t>()[0] = 12345;
    const std::byte* orig_ptr = src.raw_data();
    ColumnBuffer moved(std::move(src));
    if (moved.raw_data() != orig_ptr || moved.as<int64_t>()[0] != 12345) {
        std::fprintf(stderr, "FAIL: ColumnBuffer move mismatch\n");
        return false;
    }
    return true;
}

std::array<PhysicalValue, 5> make_row(int64_t id) {
    return {
        PhysicalValue{id},
        PhysicalValue{static_cast<uint32_t>(id * 3 + 1)},
        PhysicalValue{static_cast<uint32_t>(id % 7)},
        PhysicalValue{id * 100},
        PhysicalValue{static_cast<double>(id) * 0.5},
    };
}

bool check_append_erase_and_exception_safety() {
    const Schema schema = make_world_records_schema();
    DataChunk chunk(schema);

    // Explicit 128-byte alignment check on every typed DataChunk::column<T>() pointer
    const std::uintptr_t col_addrs[] = {
        reinterpret_cast<std::uintptr_t>(chunk.column<int64_t>(0)),
        reinterpret_cast<std::uintptr_t>(chunk.column<uint32_t>(1)),
        reinterpret_cast<std::uintptr_t>(chunk.column<uint32_t>(2)),
        reinterpret_cast<std::uintptr_t>(chunk.column<int64_t>(3)),
        reinterpret_cast<std::uintptr_t>(chunk.column<double>(4)),
    };
    for (std::size_t c = 0; c < 5; ++c) {
        if (col_addrs[c] % 128 != 0) {
            std::fprintf(stderr, "FAIL: DataChunk::column(%zu) address %#llx not 128-byte aligned\n",
                         c, static_cast<unsigned long long>(col_addrs[c]));
            return false;
        }
    }

    if (!chunk.empty() || chunk.is_full() || chunk.size() != 0 ||
        chunk.live_count() != 0 || chunk.column_count() != 5) {
        std::fprintf(stderr, "FAIL: initial DataChunk state mismatch\n");
        return false;
    }

    // Wrong column count throws without mutating chunk
    const std::array<PhysicalValue, 2> short_row = {PhysicalValue{int64_t{1}}, PhysicalValue{uint32_t{2}}};
    if (!expect_throws<std::invalid_argument>("append_row wrong count", [&]() {
            chunk.append_row(short_row);
        })) {
        return false;
    }
    if (!chunk.empty() || chunk.live_count() != 0) {
        std::fprintf(stderr, "FAIL: append_row wrong count mutated chunk\n");
        return false;
    }

    // Append one valid row, then attempt a row with a mid-row type mismatch (col 4 expects double)
    const auto row0 = make_row(10);
    chunk.append_row(row0);
    const std::array<PhysicalValue, 5> bad_row = {
        PhysicalValue{int64_t{999}},
        PhysicalValue{uint32_t{888}},
        PhysicalValue{uint32_t{777}},
        PhysicalValue{int64_t{666}},
        PhysicalValue{int64_t{555}},  // wrong type for DOUBLE column 4
    };
    if (!expect_throws<std::invalid_argument>("append_row mid-row type mismatch", [&]() {
            chunk.append_row(bad_row);
        })) {
        return false;
    }
    if (chunk.size() != 1 || chunk.live_count() != 1 ||
        chunk.column<int64_t>(0)[1] != 0 ||
        chunk.column<uint32_t>(1)[1] != 0 ||
        chunk.column<uint32_t>(2)[1] != 0 ||
        chunk.column<int64_t>(3)[1] != 0) {
        std::fprintf(stderr, "FAIL: append_row type mismatch corrupted chunk or tail\n");
        return false;
    }

    // Erase row 0: clears live_mask bit while preserving raw column bytes
    chunk.erase_row(0);
    if (chunk.size() != 1 || chunk.live_count() != 0 ||
        chunk.live_mask().test(0) ||
        chunk.column<int64_t>(0)[0] != 10 ||
        chunk.column<int64_t>(3)[0] != 1000 ||
        chunk.column<double>(4)[0] != 5.0) {
        std::fprintf(stderr, "FAIL: erase_row should clear mask without touching raw bytes\n");
        return false;
    }

    // Fill to CHUNK_SIZE and verify overflow error
    for (uint16_t i = 1; i < CHUNK_SIZE; ++i) {
        chunk.append_row(make_row(static_cast<int64_t>(i) + 10));
    }
    if (!chunk.is_full() || chunk.size() != CHUNK_SIZE ||
        chunk.live_count() != CHUNK_SIZE - 1) {
        std::fprintf(stderr, "FAIL: full DataChunk counts mismatch\n");
        return false;
    }
    if (!expect_throws<std::overflow_error>("append_row on full chunk", [&]() {
            chunk.append_row(make_row(9999));
        })) {
        return false;
    }
    return true;
}

bool check_insert_row_at_and_exception_safety() {
    struct ModelRow {
        int64_t id;
        bool live;
    };

    const Schema schema = make_world_records_schema();
    DataChunk chunk(schema);
    std::vector<ModelRow> model;

    // Populate 70 sorted rows to span past the first 64-bit bitmask word
    for (int64_t i = 0; i < 70; ++i) {
        const int64_t id = i * 10;
        chunk.append_row(make_row(id));
        model.push_back({id, true});
    }
    for (uint16_t idx : {uint16_t{5}, uint16_t{62}, uint16_t{63}, uint16_t{64}}) {
        chunk.erase_row(idx);
        model[idx].live = false;
    }

    // Mid-row type mismatch before shifting must leave every column and mask untouched
    const std::array<PhysicalValue, 5> bad_row = {
        PhysicalValue{int64_t{777}},
        PhysicalValue{uint32_t{777}},
        PhysicalValue{uint32_t{777}},
        PhysicalValue{double{1.5}},  // wrong type for INT64 column 3
        PhysicalValue{double{2.5}},
    };
    if (!expect_throws<std::invalid_argument>("insert_row_at mid-row type mismatch", [&]() {
            chunk.insert_row_at(2, bad_row);
        })) {
        return false;
    }
    if (chunk.size() != 70 || chunk.live_count() != 66 ||
        chunk.column<int64_t>(0)[2] != 20 ||
        chunk.column<int64_t>(0)[3] != 30 ||
        chunk.live_mask().test(5) ||
        chunk.live_mask().test(62) ||
        chunk.live_mask().test(63) ||
        chunk.live_mask().test(64)) {
        std::fprintf(stderr, "FAIL: insert_row_at type mismatch partially shifted chunk\n");
        return false;
    }

    // Invalid insert position
    if (!expect_throws<std::out_of_range>("insert_row_at pos > count", [&]() {
            chunk.insert_row_at(71, make_row(999));
        })) {
        return false;
    }

    auto insert_both = [&](uint16_t pos, int64_t id) {
        chunk.insert_row_at(pos, make_row(id));
        model.insert(model.begin() + pos, {id, true});
    };

    // Sorted inserts at pos = 0, pos = 63, pos = 64 (crossing 64-bit word boundary), and end
    insert_both(0, -10);
    insert_both(63, 615);
    insert_both(64, 618);
    insert_both(chunk.size(), 700);

    uint16_t expected_live = 0;
    if (chunk.size() != model.size()) {
        std::fprintf(stderr, "FAIL: insert_row_at size mismatch\n");
        return false;
    }
    for (uint16_t i = 0; i < chunk.size(); ++i) {
        const auto exp = make_row(model[i].id);
        if (chunk.column<int64_t>(0)[i] != std::get<int64_t>(exp[0]) ||
            chunk.column<uint32_t>(1)[i] != std::get<uint32_t>(exp[1]) ||
            chunk.column<uint32_t>(2)[i] != std::get<uint32_t>(exp[2]) ||
            chunk.column<int64_t>(3)[i] != std::get<int64_t>(exp[3]) ||
            chunk.column<double>(4)[i] != std::get<double>(exp[4]) ||
            chunk.live_mask().test(i) != model[i].live) {
            std::fprintf(stderr, "FAIL: insert_row_at column/mask mismatch at row %u\n", i);
            return false;
        }
        if (i > 0 && chunk.column<int64_t>(0)[i] <= chunk.column<int64_t>(0)[i - 1]) {
            std::fprintf(stderr, "FAIL: insert_row_at broke sorted key order at row %u\n", i);
            return false;
        }
        if (model[i].live) ++expected_live;
    }
    if (chunk.live_count() != expected_live) {
        std::fprintf(stderr, "FAIL: insert_row_at live_count mismatch\n");
        return false;
    }
    for (uint16_t i = chunk.size(); i < CHUNK_SIZE; ++i) {
        if (chunk.live_mask().test(i)) {
            std::fprintf(stderr, "FAIL: insert_row_at tail bit %u is unexpectedly set\n", i);
            return false;
        }
    }

    // Full chunk overflow on insert_row_at
    while (!chunk.is_full()) {
        chunk.append_row(make_row(1000 + chunk.size()));
    }
    return expect_throws<std::overflow_error>("insert_row_at on full chunk", [&]() {
        chunk.insert_row_at(0, make_row(-20));
    });
}

bool check_split_into() {
    const Schema schema = make_world_records_schema();
    DataChunk left(schema);
    DataChunk right(schema);

    // Splitting non-full chunk throws std::logic_error
    if (!expect_throws<std::logic_error>("split_into non-full chunk", [&]() {
            left.split_into(right);
        })) {
        return false;
    }

    for (uint16_t i = 0; i < CHUNK_SIZE; ++i) {
        left.append_row(make_row(i));
    }

    // Erase rows in both halves (including boundaries)
    const uint16_t erased_indices[] = {0, 63, 64, 1023, 1024, 1500, 2047};
    std::array<bool, CHUNK_SIZE> expected_live{};
    expected_live.fill(true);
    for (uint16_t idx : erased_indices) {
        left.erase_row(idx);
        expected_live[idx] = false;
    }

    // Non-empty target throws std::invalid_argument
    DataChunk non_empty(schema);
    non_empty.append_row(make_row(1));
    if (!expect_throws<std::invalid_argument>("split_into non-empty target", [&]() {
            left.split_into(non_empty);
        })) {
        return false;
    }

    // Mismatched column count throws std::invalid_argument
    const Schema short_schema("short", {{"entity_id", COLUMN_TYPE::INT64}}, "entity_id");
    DataChunk wrong_count(short_schema);
    if (!expect_throws<std::invalid_argument>("split_into mismatched col count", [&]() {
            left.split_into(wrong_count);
        })) {
        return false;
    }

    // Same column count (5) but mismatched column types throws std::invalid_argument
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
    DataChunk wrong_types(mismatch_schema);
    if (!expect_throws<std::invalid_argument>("split_into mismatched col types", [&]() {
            left.split_into(wrong_types);
        })) {
        return false;
    }

    // Valid split 1024 / 1024
    left.split_into(right);
    if (left.size() != 1024 || right.size() != 1024 ||
        left.live_count() != 1020 || right.live_count() != 1021) {
        std::fprintf(stderr, "FAIL: split_into sizes/live_counts mismatch\n");
        return false;
    }

    for (uint16_t i = 0; i < 1024; ++i) {
        const auto exp_left = make_row(i);
        if (left.column<int64_t>(0)[i] != std::get<int64_t>(exp_left[0]) ||
            left.column<uint32_t>(1)[i] != std::get<uint32_t>(exp_left[1]) ||
            left.column<uint32_t>(2)[i] != std::get<uint32_t>(exp_left[2]) ||
            left.column<int64_t>(3)[i] != std::get<int64_t>(exp_left[3]) ||
            left.column<double>(4)[i] != std::get<double>(exp_left[4]) ||
            left.live_mask().test(i) != expected_live[i]) {
            std::fprintf(stderr, "FAIL: split_into left half mismatch at %u\n", i);
            return false;
        }
        const uint16_t orig = static_cast<uint16_t>(i + 1024);
        const auto exp_right = make_row(orig);
        if (right.column<int64_t>(0)[i] != std::get<int64_t>(exp_right[0]) ||
            right.column<uint32_t>(1)[i] != std::get<uint32_t>(exp_right[1]) ||
            right.column<uint32_t>(2)[i] != std::get<uint32_t>(exp_right[2]) ||
            right.column<int64_t>(3)[i] != std::get<int64_t>(exp_right[3]) ||
            right.column<double>(4)[i] != std::get<double>(exp_right[4]) ||
            right.live_mask().test(i) != expected_live[orig]) {
            std::fprintf(stderr, "FAIL: split_into right half mismatch at %u\n", i);
            return false;
        }
    }

    // Verify zeroed tails [1024..2047] for both data buffers, individual bits, and mask words [16..31]
    for (uint16_t i = 1024; i < CHUNK_SIZE; ++i) {
        if (left.live_mask().test(i) || right.live_mask().test(i)) {
            std::fprintf(stderr, "FAIL: split_into tail bit %u non-zero\n", i);
            return false;
        }
    }
    for (uint32_t c = 0; c < left.column_count(); ++c) {
        const std::size_t es = left.column_buffer(c).elem_size();
        const std::size_t half_bytes = 1024 * es;
        if (!check_all_zero(left.column_buffer(c).raw_data() + half_bytes, half_bytes, "left tail") ||
            !check_all_zero(right.column_buffer(c).raw_data() + half_bytes, half_bytes, "right tail")) {
            return false;
        }
    }
    for (std::size_t w = BITMASK_WORDS / 2; w < BITMASK_WORDS; ++w) {
        if (left.live_mask().words[w] != 0 || right.live_mask().words[w] != 0) {
            std::fprintf(stderr, "FAIL: split_into tail mask word %zu non-zero\n", w);
            return false;
        }
    }
    return true;
}

bool check_move_semantics() {
    const Schema schema = make_world_records_schema();
    DataChunk src(schema);
    src.append_row(make_row(1));
    src.append_row(make_row(2));
    src.erase_row(0);

    DataChunk moved_ctor(std::move(src));
    if (src.size() != 0 || src.live_count() != 0 || src.column_count() != 0 ||
        !src.live_mask().none()) {
        std::fprintf(stderr, "FAIL: move-constructed source not cleanly reset\n");
        return false;
    }
    if (moved_ctor.size() != 2 || moved_ctor.live_count() != 1 ||
        moved_ctor.column_count() != 5 || moved_ctor.column<int64_t>(0)[1] != 2) {
        std::fprintf(stderr, "FAIL: move-constructed destination mismatch\n");
        return false;
    }

    DataChunk moved_assign(schema);
    moved_assign.append_row(make_row(99));
    moved_assign = std::move(moved_ctor);
    if (moved_ctor.size() != 0 || moved_ctor.live_count() != 0 ||
        moved_ctor.column_count() != 0 || !moved_ctor.live_mask().none()) {
        std::fprintf(stderr, "FAIL: move-assigned source not cleanly reset\n");
        return false;
    }
    if (moved_assign.size() != 2 || moved_assign.live_count() != 1 ||
        moved_assign.column_count() != 5 || moved_assign.column<int64_t>(0)[1] != 2) {
        std::fprintf(stderr, "FAIL: move-assigned destination mismatch\n");
        return false;
    }
    return true;
}

}  // namespace

int main() {
    if (!check_bitmask_and_selection_vector()) return EXIT_FAILURE;
    if (!check_column_buffer()) return EXIT_FAILURE;
    if (!check_append_erase_and_exception_safety()) return EXIT_FAILURE;
    if (!check_insert_row_at_and_exception_safety()) return EXIT_FAILURE;
    if (!check_split_into()) return EXIT_FAILURE;
    if (!check_move_semantics()) return EXIT_FAILURE;

    std::printf("PASS: data_chunk unit tests\n");
    return EXIT_SUCCESS;
}
