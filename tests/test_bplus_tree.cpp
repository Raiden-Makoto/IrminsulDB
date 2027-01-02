#include "irminsul/storage/bplus_tree.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

using irminsul::BPlusTree;
using irminsul::CHUNK_SIZE;
using irminsul::ColumnPredicate;
using irminsul::CompareOp;
using irminsul::PhysicalValue;
using irminsul::ScanStats;
using irminsul::Schema;
using irminsul::make_world_records_schema;

std::array<PhysicalValue, 5> make_row(int64_t id, int64_t power_level) {
    return {
        PhysicalValue{id},
        PhysicalValue{static_cast<uint32_t>(id * 7 + 3)},
        PhysicalValue{static_cast<uint32_t>(id % 7)},
        PhysicalValue{power_level},
        PhysicalValue{static_cast<double>(id) * 0.25 + 1.0},
    };
}

std::array<PhysicalValue, 5> make_row(int64_t id) {
    return make_row(id, id * 10 + 5);
}

bool row_matches(const BPlusTree::LeafNode& leaf, uint16_t row_idx, const std::array<PhysicalValue, 5>& exp) {
    return leaf.chunk.column<int64_t>(0)[row_idx] == std::get<int64_t>(exp[0]) &&
           leaf.chunk.column<uint32_t>(1)[row_idx] == std::get<uint32_t>(exp[1]) &&
           leaf.chunk.column<uint32_t>(2)[row_idx] == std::get<uint32_t>(exp[2]) &&
           leaf.chunk.column<int64_t>(3)[row_idx] == std::get<int64_t>(exp[3]) &&
           leaf.chunk.column<double>(4)[row_idx] == std::get<double>(exp[4]);
}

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

bool check_multilevel_random_split_torture() {
    constexpr int64_t kNumKeys = 25000;
    BPlusTree tree(make_world_records_schema(), /*max_children=*/4);

    std::vector<int64_t> ids(kNumKeys);
    for (int64_t i = 0; i < kNumKeys; ++i) {
        ids[static_cast<std::size_t>(i)] = i;
    }
    std::mt19937_64 rng(0x5eed1234ULL);
    std::shuffle(ids.begin(), ids.end(), rng);

    for (int64_t id : ids) {
        if (!tree.insert(make_row(id))) {
            std::fprintf(stderr, "FAIL: insert rejected unique key %lld\n",
                         static_cast<long long>(id));
            return false;
        }
    }

    if (tree.height() < 3) {
        std::fprintf(stderr, "FAIL: expected height >= 3 for 25000 inserts, got %u\n",
                     tree.height());
        return false;
    }
    if (tree.physical_row_count() != static_cast<uint64_t>(kNumKeys) ||
        tree.count_live_rows() != static_cast<uint64_t>(kNumKeys)) {
        std::fprintf(stderr, "FAIL: unexpected row counts after 25000 inserts\n");
        return false;
    }

    tree.validate_invariants();

    const BPlusTree& ctree = tree;
    for (int64_t id = 0; id < kNumKeys; ++id) {
        const auto loc = ctree.find_key(id);
        if (!loc.has_value() || !row_matches(*loc->leaf, loc->row_idx, make_row(id))) {
            std::fprintf(stderr, "FAIL: find_key(%lld) missing or payload mismatch\n",
                         static_cast<long long>(id));
            return false;
        }
    }
    return true;
}

bool check_duplicate_rejection() {
    const Schema schema = make_world_records_schema();
    BPlusTree tree(schema, /*max_children=*/4);

    // Non-full leaf duplicate rejection
    for (int64_t id = 0; id < 10; ++id) {
        if (!tree.insert(make_row(id))) {
            std::fprintf(stderr, "FAIL: initial insert failed on non-full leaf\n");
            return false;
        }
    }
    if (tree.insert(make_row(5, 999999)) ||
        tree.leaf_count() != 1 ||
        tree.physical_row_count() != 10) {
        std::fprintf(stderr, "FAIL: duplicate insert on non-full leaf was not rejected cleanly\n");
        return false;
    }
    const auto loc5 = tree.find_key(5);
    if (!loc5.has_value() || !row_matches(*loc5->leaf, loc5->row_idx, make_row(5))) {
        std::fprintf(stderr, "FAIL: duplicate insert mutated existing row on non-full leaf\n");
        return false;
    }

    // Fill leaf to exact 2048 rows (CHUNK_SIZE)
    for (int64_t id = 10; id < CHUNK_SIZE; ++id) {
        if (!tree.insert(make_row(id))) {
            std::fprintf(stderr, "FAIL: fill insert failed at key %lld\n",
                         static_cast<long long>(id));
            return false;
        }
    }
    if (tree.leaf_count() != 1 ||
        !tree.leftmost_leaf()->chunk.is_full() ||
        tree.physical_row_count() != CHUNK_SIZE) {
        std::fprintf(stderr, "FAIL: expected single full 2048-row leaf\n");
        return false;
    }

    // Duplicate rejection at start, middle, and end of full 2048-row leaf
    for (int64_t dup_id : {int64_t{0}, int64_t{1024}, int64_t{CHUNK_SIZE - 1}}) {
        if (tree.insert(make_row(dup_id, 777777))) {
            std::fprintf(stderr, "FAIL: duplicate insert(%lld) succeeded on full leaf\n",
                         static_cast<long long>(dup_id));
            return false;
        }
        if (tree.leaf_count() != 1 || tree.physical_row_count() != CHUNK_SIZE) {
            std::fprintf(stderr, "FAIL: duplicate insert on full leaf triggered split or count drift\n");
            return false;
        }
        const auto loc = tree.find_key(dup_id);
        if (!loc.has_value() || !row_matches(*loc->leaf, loc->row_idx, make_row(dup_id))) {
            std::fprintf(stderr, "FAIL: duplicate insert on full leaf mutated row %lld\n",
                         static_cast<long long>(dup_id));
            return false;
        }
    }
    tree.validate_invariants();
    return true;
}

bool check_zero_copy_erase_and_descender_visibility() {
    const Schema schema = make_world_records_schema();
    BPlusTree tree(schema, /*max_children=*/4);

    constexpr int64_t kRows = 5000;
    for (int64_t id = 0; id < kRows; ++id) {
        tree.insert(make_row(id));
    }

    constexpr int64_t kTarget = 2500;
    if (!tree.erase_by_key(kTarget)) {
        std::fprintf(stderr, "FAIL: erase_by_key(%lld) returned false\n",
                     static_cast<long long>(kTarget));
        return false;
    }
    if (tree.erase_by_key(kTarget)) {
        std::fprintf(stderr, "FAIL: second erase_by_key(%lld) should return false\n",
                     static_cast<long long>(kTarget));
        return false;
    }

    const BPlusTree& ctree = tree;
    if (tree.find_key(kTarget).has_value() || ctree.find_key(kTarget).has_value()) {
        std::fprintf(stderr, "FAIL: erased key still visible to find_key\n");
        return false;
    }

    const auto mut_raw = tree.find_key(kTarget, /*include_erased=*/true);
    const auto const_raw = ctree.find_key(kTarget, /*include_erased=*/true);
    if (!mut_raw.has_value() || !const_raw.has_value() ||
        !row_matches(*mut_raw->leaf, mut_raw->row_idx, make_row(kTarget)) ||
        !row_matches(*const_raw->leaf, const_raw->row_idx, make_row(kTarget))) {
        std::fprintf(stderr, "FAIL: include_erased=true did not find intact raw row\n");
        return false;
    }

    if (tree.count_live_rows() != tree.physical_row_count() - 1) {
        std::fprintf(stderr, "FAIL: count_live_rows mismatch after single erase\n");
        return false;
    }
    tree.validate_invariants();
    return true;
}

bool check_bulk_load_and_zone_map_pruning() {
    constexpr int64_t kNumRows = 50000;
    constexpr int64_t kThreshold = 49000;
    const Schema schema = make_world_records_schema();

    std::vector<std::vector<PhysicalValue>> rows;
    rows.reserve(kNumRows);
    for (int64_t id = 0; id < kNumRows; ++id) {
        const auto r = make_row(id, /*power_level=*/id);
        rows.emplace_back(r.begin(), r.end());
    }
    std::mt19937_64 rng(0xabcdefULL);
    std::shuffle(rows.begin(), rows.end(), rng);

    BPlusTree tree(schema);
    tree.bulk_load_rows(std::move(rows));
    tree.validate_invariants();

    const uint64_t expected_leaves = (kNumRows + CHUNK_SIZE - 1) / CHUNK_SIZE;
    if (tree.physical_row_count() != kNumRows ||
        tree.count_live_rows() != kNumRows ||
        tree.leaf_count() != expected_leaves) {
        std::fprintf(stderr, "FAIL: bulk_load_rows count mismatch\n");
        return false;
    }

    // Prune via power_level >= 49000 (column 3)
    const ColumnPredicate pred{3, CompareOp::GE, PhysicalValue{kThreshold}};
    std::vector<bool> seen(kNumRows - kThreshold, false);
    uint64_t visited_matches = 0;

    const ScanStats stats = tree.scan_pruned(
        std::span<const ColumnPredicate>{&pred, 1},
        [&](const BPlusTree::LeafNode& leaf) {
            const auto* keys = leaf.chunk.column<int64_t>(0);
            const auto* power = leaf.chunk.column<int64_t>(3);
            const uint16_t n = leaf.chunk.size();
            for (uint16_t i = 0; i < n; ++i) {
                if (leaf.chunk.live_mask().test(i) && power[i] >= kThreshold) {
                    const std::size_t idx = static_cast<std::size_t>(keys[i] - kThreshold);
                    if (idx >= seen.size() || seen[idx]) {
                        visited_matches = static_cast<uint64_t>(-1);
                        return;
                    }
                    seen[idx] = true;
                    ++visited_matches;
                }
            }
        });

    if (stats.leaves_pruned == 0 ||
        stats.leaves_visited + stats.leaves_pruned != tree.leaf_count() ||
        visited_matches != static_cast<uint64_t>(kNumRows - kThreshold)) {
        std::fprintf(stderr, "FAIL: scan_pruned mismatch (visited=%llu, pruned=%llu, matches=%llu)\n",
                     static_cast<unsigned long long>(stats.leaves_visited),
                     static_cast<unsigned long long>(stats.leaves_pruned),
                     static_cast<unsigned long long>(visited_matches));
        return false;
    }

    // Cross-check scan_range over the same clustering-key range
    uint64_t range_matches = 0;
    const ScanStats rstats = tree.scan_range(kThreshold, kNumRows - 1,
        [&](const BPlusTree::LeafNode& leaf) {
            const auto* keys = leaf.chunk.column<int64_t>(0);
            const uint16_t n = leaf.chunk.size();
            for (uint16_t i = 0; i < n; ++i) {
                if (leaf.chunk.live_mask().test(i) && keys[i] >= kThreshold && keys[i] < kNumRows) {
                    ++range_matches;
                }
            }
        });
    if (rstats.leaves_pruned == 0 ||
        rstats.leaves_visited + rstats.leaves_pruned != tree.leaf_count() ||
        range_matches != static_cast<uint64_t>(kNumRows - kThreshold)) {
        std::fprintf(stderr, "FAIL: scan_range mismatch\n");
        return false;
    }
    return true;
}

bool check_exception_safety_and_moves() {
    const Schema schema = make_world_records_schema();

    if (!expect_throws<std::invalid_argument>("empty schema", []() {
            (void)BPlusTree(Schema{});
        }) ||
        !expect_throws<std::invalid_argument>("max_children < 4", [&]() {
            (void)BPlusTree(schema, 3);
        })) {
        return false;
    }

    // Mid-row type mismatch on a full 2048-row leaf must preserve tree invariants
    BPlusTree full_tree(schema, /*max_children=*/4);
    for (int64_t i = 0; i < CHUNK_SIZE; ++i) {
        full_tree.insert(make_row(i * 2));
    }
    const std::array<PhysicalValue, 5> bad_row = {
        int64_t{1}, uint32_t{0}, uint32_t{0}, int64_t{1}, int64_t{999},  // col 4 expects double
    };
    if (!expect_throws<std::invalid_argument>("insert type mismatch on full leaf", [&]() {
            (void)full_tree.insert(bad_row);
        })) {
        return false;
    }
    full_tree.validate_invariants();
    if (full_tree.physical_row_count() != CHUNK_SIZE || full_tree.leaf_count() != 1) {
        std::fprintf(stderr, "FAIL: failed insert on full leaf mutated tree\n");
        return false;
    }

    // Failed build_from_sorted_leaves must leave prior tree untouched
    std::vector<std::unique_ptr<BPlusTree::LeafNode>> bad_leaves;
    auto leaf_a = std::make_unique<BPlusTree::LeafNode>(0, schema);
    leaf_a->chunk.append_row(make_row(10));
    auto leaf_b = std::make_unique<BPlusTree::LeafNode>(0, schema);
    leaf_b->chunk.append_row(make_row(5));  // out of order relative to leaf_a
    bad_leaves.push_back(std::move(leaf_a));
    bad_leaves.push_back(std::move(leaf_b));
    if (!expect_throws<std::invalid_argument>("build_from_sorted_leaves out of order", [&]() {
            full_tree.build_from_sorted_leaves(std::move(bad_leaves));
        })) {
        return false;
    }
    full_tree.validate_invariants();
    if (full_tree.physical_row_count() != CHUNK_SIZE || full_tree.leaf_count() != 1) {
        std::fprintf(stderr, "FAIL: failed build_from_sorted_leaves corrupted prior tree\n");
        return false;
    }

    // Move constructor and move assignment leave moved-from trees valid and empty
    BPlusTree moved_ctor(std::move(full_tree));
    full_tree.validate_invariants();
    moved_ctor.validate_invariants();
    if (!full_tree.empty() || full_tree.leftmost_leaf() != nullptr ||
        moved_ctor.physical_row_count() != CHUNK_SIZE) {
        std::fprintf(stderr, "FAIL: BPlusTree move constructor state mismatch\n");
        return false;
    }

    BPlusTree moved_assign(schema, /*max_children=*/4);
    moved_assign = std::move(moved_ctor);
    moved_ctor.validate_invariants();
    moved_assign.validate_invariants();
    if (!moved_ctor.empty() || moved_ctor.leftmost_leaf() != nullptr ||
        moved_assign.physical_row_count() != CHUNK_SIZE) {
        std::fprintf(stderr, "FAIL: BPlusTree move assignment state mismatch\n");
        return false;
    }
    return true;
}

}  // namespace

int main() {
    if (!check_multilevel_random_split_torture()) return EXIT_FAILURE;
    if (!check_duplicate_rejection()) return EXIT_FAILURE;
    if (!check_zero_copy_erase_and_descender_visibility()) return EXIT_FAILURE;
    if (!check_bulk_load_and_zone_map_pruning()) return EXIT_FAILURE;
    if (!check_exception_safety_and_moves()) return EXIT_FAILURE;

    std::printf("PASS: bplus_tree stress & unit tests\n");
    return EXIT_SUCCESS;
}
