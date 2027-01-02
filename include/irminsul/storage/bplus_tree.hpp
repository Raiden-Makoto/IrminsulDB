#pragma once
#include <irminsul/storage/data_chunk.hpp>
#include <irminsul/storage/schema.hpp>
#include <irminsul/storage/zone_map.hpp>
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace irminsul {
    struct ScanStats {
        uint64_t leaves_visited = 0;
        uint64_t leaves_pruned = 0;
    };
    class BPlusTree {
    public:
        static constexpr std::size_t DEFAULT_MAX_CHILDREN = 64;
        struct Node {
            uint64_t node_id = 0;
            bool is_leaf = false;
            uint64_t subtree_leaf_count = 0;
            ZoneMap zone_map;
            Node(uint64_t id, bool leaf, const Schema& schema)
                : node_id(id), is_leaf(leaf), zone_map(schema) {}
            virtual ~Node() = default;
        };
        struct LeafNode final : public Node {
            DataChunk chunk;
            LeafNode* next_leaf = nullptr;
            LeafNode(uint64_t id, const Schema& schema)
                : Node(id, true, schema), chunk(schema) {
                subtree_leaf_count = 1;
            }
            [[nodiscard]] int64_t min_key(uint32_t key_col_idx) const noexcept {
                assert(!chunk.empty());
                return chunk.column<int64_t>(key_col_idx)[0];
            }
            [[nodiscard]] int64_t max_key(uint32_t key_col_idx) const noexcept {
                assert(!chunk.empty());
                return chunk.column<int64_t>(key_col_idx)[chunk.size() - 1];
            }
        };
        struct InternalNode final : public Node {
            std::vector<int64_t> keys;  // keys.size() == children.size() - 1
            std::vector<std::unique_ptr<Node>> children;
            InternalNode(uint64_t id, const Schema& schema, std::size_t reserve_children)
                : Node(id, false, schema) {
                keys.reserve(reserve_children);
                children.reserve(reserve_children + 1);
            }
            void recompute_metadata(const Schema& schema) {
                zone_map = ZoneMap(schema);
                subtree_leaf_count = 0;
                for (const auto& child : children) {
                    zone_map.merge(child->zone_map);
                    subtree_leaf_count += child->subtree_leaf_count;
                }
            }
        };
        struct RowLocation {
            LeafNode* leaf = nullptr;
            uint16_t row_idx = 0;
        };
        struct ConstRowLocation {
            const LeafNode* leaf = nullptr;
            uint16_t row_idx = 0;
        };
        explicit BPlusTree(Schema schema, std::size_t max_children = DEFAULT_MAX_CHILDREN)
            : schema_(std::move(schema)),
              key_col_idx_(schema_.key_column_index()),
              max_children_(max_children) {
            if (schema_.column_count() == 0) {
                throw std::invalid_argument("BPlusTree requires a non-empty schema");
            }
            if (max_children_ < 4) {
                throw std::invalid_argument("BPlusTree max_children must be at least 4");
            }
        }
        BPlusTree(const BPlusTree&) = delete;
        BPlusTree& operator=(const BPlusTree&) = delete;
        BPlusTree(BPlusTree&& other) noexcept
            : schema_(std::move(other.schema_)),
              key_col_idx_(other.key_col_idx_),
              max_children_(other.max_children_),
              root_(std::move(other.root_)),
              leftmost_leaf_(other.leftmost_leaf_),
              height_(other.height_),
              leaf_count_(other.leaf_count_),
              physical_row_count_(other.physical_row_count_),
              next_node_id_(other.next_node_id_) {
            other.leftmost_leaf_ = nullptr;
            other.height_ = 0;
            other.leaf_count_ = 0;
            other.physical_row_count_ = 0;
            other.next_node_id_ = 1;
        }
        BPlusTree& operator=(BPlusTree&& other) noexcept {
            if (this != &other) {
                schema_ = std::move(other.schema_);
                key_col_idx_ = other.key_col_idx_;
                max_children_ = other.max_children_;
                root_ = std::move(other.root_);
                leftmost_leaf_ = other.leftmost_leaf_;
                height_ = other.height_;
                leaf_count_ = other.leaf_count_;
                physical_row_count_ = other.physical_row_count_;
                next_node_id_ = other.next_node_id_;
                other.leftmost_leaf_ = nullptr;
                other.height_ = 0;
                other.leaf_count_ = 0;
                other.physical_row_count_ = 0;
                other.next_node_id_ = 1;
            }
            return *this;
        }
        [[nodiscard]] const Schema& schema() const noexcept { return schema_; }
        [[nodiscard]] uint32_t key_column_index() const noexcept { return key_col_idx_; }
        [[nodiscard]] std::size_t max_children() const noexcept { return max_children_; }
        [[nodiscard]] uint32_t height() const noexcept { return height_; }
        [[nodiscard]] uint64_t leaf_count() const noexcept { return leaf_count_; }
        [[nodiscard]] uint64_t physical_row_count() const noexcept { return physical_row_count_; }
        [[nodiscard]] bool empty() const noexcept { return root_ == nullptr; }
        // Structural accessors for Phase 4 (Descender Merkle B+ Tree) & Phase 5 (Abyss Fault Injector)
        [[nodiscard]] const Node* root() const noexcept { return root_.get(); }
        [[nodiscard]] LeafNode* leftmost_leaf() noexcept { return leftmost_leaf_; }
        [[nodiscard]] const LeafNode* leftmost_leaf() const noexcept { return leftmost_leaf_; }
        [[nodiscard]] uint64_t count_live_rows() const noexcept {
            uint64_t total = 0;
            for (const LeafNode* leaf = leftmost_leaf_; leaf != nullptr; leaf = leaf->next_leaf) {
                total += leaf->chunk.live_count();
            }
            return total;
        }
        // Collects pointers to all leaves in key order (handy for Abyss fault injection & tests)
        [[nodiscard]] std::vector<LeafNode*> collect_leaves() noexcept {
            std::vector<LeafNode*> out;
            out.reserve(leaf_count_);
            for (LeafNode* leaf = leftmost_leaf_; leaf != nullptr; leaf = leaf->next_leaf) {
                out.push_back(leaf);
            }
            return out;
        }
        void clear() noexcept {
            root_.reset();
            leftmost_leaf_ = nullptr;
            height_ = 0;
            leaf_count_ = 0;
            physical_row_count_ = 0;
            next_node_id_ = 1;
        }
        // Live INSERT: returns false without mutating the tree if `entity_id` already exists
        bool insert(std::span<const PhysicalValue> values) {
            validate_row(values);
            const int64_t key = std::get<int64_t>(values[key_col_idx_]);
            if (!root_) {
                auto leaf = std::make_unique<LeafNode>(next_node_id_++, schema_);
                leaf->chunk.append_row(values);
                leaf->zone_map.update_row(values);
                leftmost_leaf_ = leaf.get();
                root_ = std::move(leaf);
                height_ = 1;
                leaf_count_ = 1;
                physical_row_count_ = 1;
                return true;
            }
            InsertResult res = insert_recursive(root_.get(), key, values);
            if (!res.inserted) {
                return false;
            }
            ++physical_row_count_;
            if (res.right_sibling != nullptr) {
                auto new_root = std::make_unique<InternalNode>(next_node_id_++, schema_, max_children_);
                new_root->keys.push_back(res.promoted_key);
                new_root->children.push_back(std::move(root_));
                new_root->children.push_back(std::move(res.right_sibling));
                new_root->recompute_metadata(schema_);
                root_ = std::move(new_root);
                ++height_;
            }
            return true;
        }
        // O(N) bottom-up bulk load from pre-packed, strictly sorted leaves (replaces existing data)
        void build_from_sorted_leaves(std::vector<std::unique_ptr<LeafNode>> leaves) {
            if (leaves.empty()) {
                clear();
                return;
            }
            // Validate all leaves upfront before mutating tree state (strong exception guarantee)
            int64_t prev_max = std::numeric_limits<int64_t>::min();
            bool has_prev = false;
            uint64_t total_rows = 0;
            for (const auto& leaf : leaves) {
                if (!leaf || leaf->chunk.empty()) {
                    throw std::invalid_argument("Bulk load leaves must be non-null and non-empty");
                }
                if (leaf->chunk.column_count() != schema_.column_count()) {
                    throw std::invalid_argument("Bulk load leaf schema mismatch");
                }
                for (uint32_t c = 0; c < schema_.column_count(); ++c) {
                    if (leaf->chunk.column_buffer(c).type() != schema_.column(c).type) {
                        throw std::invalid_argument(
                            "Bulk load leaf column type mismatch at column " + std::to_string(c));
                    }
                }
                const int64_t* keys = leaf->chunk.column<int64_t>(key_col_idx_);
                const uint16_t n = leaf->chunk.size();
                for (uint16_t r = 1; r < n; ++r) {
                    if (keys[r] <= keys[r - 1]) {
                        throw std::invalid_argument("Bulk load leaf keys must be strictly ascending");
                    }
                }
                if (has_prev && keys[0] <= prev_max) {
                    throw std::invalid_argument("Bulk load leaves must have strictly ascending key ranges");
                }
                prev_max = keys[n - 1];
                has_prev = true;
                total_rows += n;
            }
            clear();
            std::vector<std::pair<int64_t, std::unique_ptr<Node>>> current_level;
            current_level.reserve(leaves.size());
            for (std::size_t i = 0; i < leaves.size(); ++i) {
                auto& leaf = leaves[i];
                leaf->node_id = next_node_id_++;
                leaf->subtree_leaf_count = 1;
                leaf->zone_map = ZoneMap::from_chunk(schema_, leaf->chunk);
                leaf->next_leaf = (i + 1 < leaves.size()) ? leaves[i + 1].get() : nullptr;
            }
            leftmost_leaf_ = leaves.front().get();
            leaf_count_ = leaves.size();
            physical_row_count_ = total_rows;
            height_ = 1;
            for (auto& leaf : leaves) {
                const int64_t min_k = leaf->min_key(key_col_idx_);
                current_level.emplace_back(min_k, std::move(leaf));
            }
            // Build internal levels bottom-up with balanced fanout (guarantees >= 2 children per node)
            while (current_level.size() > 1) {
                const std::size_t total = current_level.size();
                const std::size_t num_parents = (total + max_children_ - 1) / max_children_;
                const std::size_t base_children = total / num_parents;
                const std::size_t extra = total % num_parents;
                std::vector<std::pair<int64_t, std::unique_ptr<Node>>> next_level;
                next_level.reserve(num_parents);
                std::size_t cursor = 0;
                for (std::size_t p = 0; p < num_parents; ++p) {
                    const std::size_t count = base_children + (p < extra ? 1 : 0);
                    auto parent = std::make_unique<InternalNode>(next_node_id_++, schema_, max_children_);
                    const int64_t subtree_min = current_level[cursor].first;
                    for (std::size_t c = 0; c < count; ++c) {
                        if (c > 0) {
                            parent->keys.push_back(current_level[cursor].first);
                        }
                        parent->children.push_back(std::move(current_level[cursor].second));
                        ++cursor;
                    }
                    parent->recompute_metadata(schema_);
                    next_level.emplace_back(subtree_min, std::move(parent));
                }
                current_level = std::move(next_level);
                ++height_;
            }
            root_ = std::move(current_level.front().second);
        }
        // Convenience bulk loader for row vectors (sorts by clustering key and packs 2048-row leaves)
        void bulk_load_rows(std::vector<std::vector<PhysicalValue>> rows) {
            if (rows.empty()) {
                clear();
                return;
            }
            for (const auto& row : rows) {
                validate_row(row);
            }
            std::sort(rows.begin(), rows.end(), [this](const auto& a, const auto& b) {
                return std::get<int64_t>(a[key_col_idx_]) < std::get<int64_t>(b[key_col_idx_]);
            });
            std::vector<std::unique_ptr<LeafNode>> leaves;
            leaves.reserve((rows.size() + CHUNK_SIZE - 1) / CHUNK_SIZE);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                if (i % CHUNK_SIZE == 0) {
                    leaves.push_back(std::make_unique<LeafNode>(0, schema_));
                }
                leaves.back()->chunk.append_row(rows[i]);
            }
            build_from_sorted_leaves(std::move(leaves));
        }
        // O(log_B(N / 2048)) key lookup; skips logically erased rows unless include_erased == true
        [[nodiscard]] std::optional<RowLocation> find_key(int64_t key,
                                                          bool include_erased = false) noexcept {
            LeafNode* leaf = descend_to_leaf(key);
            if (!leaf) {
                return std::nullopt;
            }
            const auto pos = binary_search_leaf(*leaf, key);
            if (!pos.has_value()) {
                return std::nullopt;
            }
            if (!include_erased && !leaf->chunk.live_mask().test(*pos)) {
                return std::nullopt;
            }
            return RowLocation{leaf, *pos};
        }
        [[nodiscard]] std::optional<ConstRowLocation> find_key(int64_t key,
                                                               bool include_erased = false) const noexcept {
            const LeafNode* leaf = descend_to_leaf(key);
            if (!leaf) {
                return std::nullopt;
            }
            const auto pos = binary_search_leaf(*leaf, key);
            if (!pos.has_value()) {
                return std::nullopt;
            }
            if (!include_erased && !leaf->chunk.live_mask().test(*pos)) {
                return std::nullopt;
            }
            return ConstRowLocation{leaf, *pos};
        }
        // O(log_B(N / 2048)) zero-copy logical erasure by clustering key
        bool erase_by_key(int64_t key) noexcept {
            auto loc = find_key(key, /*include_erased=*/false);
            if (!loc.has_value()) {
                return false;
            }
            loc->leaf->chunk.erase_row(loc->row_idx);
            return true;
        }
        // Sequential scan across all leaves via next_leaf chain
        template <typename Callback>
        ScanStats scan_all(Callback&& fn) const {
            ScanStats stats{};
            for (const LeafNode* leaf = leftmost_leaf_; leaf != nullptr; leaf = leaf->next_leaf) {
                ++stats.leaves_visited;
                fn(*leaf);
            }
            return stats;
        }
        template <typename Callback>
        ScanStats scan_all_mutable(Callback&& fn) {
            ScanStats stats{};
            for (LeafNode* leaf = leftmost_leaf_; leaf != nullptr; leaf = leaf->next_leaf) {
                ++stats.leaves_visited;
                fn(*leaf);
            }
            return stats;
        }
        // Clustering-key range scan [lo, hi] inclusive using tree descent + next_leaf chain
        template <typename Callback>
        ScanStats scan_range(int64_t lo, int64_t hi, Callback&& fn) const {
            ScanStats stats{};
            if (!root_ || lo > hi) {
                stats.leaves_pruned = leaf_count_;
                return stats;
            }
            const LeafNode* leaf = descend_to_leaf(lo);
            while (leaf != nullptr && leaf->min_key(key_col_idx_) <= hi) {
                if (leaf->max_key(key_col_idx_) >= lo) {
                    ++stats.leaves_visited;
                    fn(*leaf);
                }
                leaf = leaf->next_leaf;
            }
            stats.leaves_pruned = leaf_count_ - stats.leaves_visited;
            return stats;
        }
        template <typename Callback>
        ScanStats scan_range_mutable(int64_t lo, int64_t hi, Callback&& fn) {
            ScanStats stats{};
            if (!root_ || lo > hi) {
                stats.leaves_pruned = leaf_count_;
                return stats;
            }
            LeafNode* leaf = descend_to_leaf(lo);
            while (leaf != nullptr && leaf->min_key(key_col_idx_) <= hi) {
                if (leaf->max_key(key_col_idx_) >= lo) {
                    ++stats.leaves_visited;
                    fn(*leaf);
                }
                leaf = leaf->next_leaf;
            }
            stats.leaves_pruned = leaf_count_ - stats.leaves_visited;
            return stats;
        }
        // Zone Map-pruned traversal for arbitrary conjunctive (AND) column predicates
        template <typename Callback>
        ScanStats scan_pruned(std::span<const ColumnPredicate> predicates, Callback&& fn) const {
            ScanStats stats{};
            if (!root_) {
                return stats;
            }
            scan_pruned_impl(root_.get(), predicates, fn, stats);
            return stats;
        }
        template <typename Callback>
        ScanStats scan_pruned_mutable(std::span<const ColumnPredicate> predicates, Callback&& fn) {
            ScanStats stats{};
            if (!root_) {
                return stats;
            }
            scan_pruned_mutable_impl(root_.get(), predicates, fn, stats);
            return stats;
        }
        // Structural self-check for unit tests (throws std::logic_error on any violation)
        void validate_invariants() const {
            if (!root_) {
                if (leftmost_leaf_ != nullptr || height_ != 0 || leaf_count_ != 0 ||
                    physical_row_count_ != 0) {
                    throw std::logic_error("Empty BPlusTree has inconsistent metadata");
                }
                return;
            }
            uint64_t counted_leaves = 0;
            validate_node(root_.get(),
                          /*depth=*/1,
                          /*is_root=*/true,
                          std::nullopt,
                          std::nullopt,
                          counted_leaves);
            if (counted_leaves != leaf_count_) {
                throw std::logic_error("Tree leaf_count_ mismatch vs recursive traversal");
            }
            // Verify leftmost_leaf_ chain ordering, length, and physical row count
            uint64_t chain_leaves = 0;
            uint64_t chain_rows = 0;
            int64_t prev_max = std::numeric_limits<int64_t>::min();
            bool has_prev = false;
            for (const LeafNode* leaf = leftmost_leaf_; leaf != nullptr; leaf = leaf->next_leaf) {
                ++chain_leaves;
                chain_rows += leaf->chunk.size();
                const int64_t lo = leaf->min_key(key_col_idx_);
                const int64_t hi = leaf->max_key(key_col_idx_);
                if (has_prev && lo <= prev_max) {
                    throw std::logic_error("Leaf chain keys are not strictly ascending across siblings");
                }
                prev_max = hi;
                has_prev = true;
            }
            if (chain_leaves != leaf_count_) {
                throw std::logic_error("Leaf sibling chain length does not match leaf_count_");
            }
            if (chain_rows != physical_row_count_) {
                throw std::logic_error("Leaf sibling chain row count does not match physical_row_count_");
            }
        }
    private:
        struct InsertResult {
            bool inserted = false;
            std::unique_ptr<Node> right_sibling;
            int64_t promoted_key = 0;
            uint64_t added_leaves = 0;
        };
        void validate_row(std::span<const PhysicalValue> values) const {
            if (values.size() != schema_.column_count()) {
                throw std::invalid_argument("BPlusTree row column count mismatch");
            }
            for (uint32_t c = 0; c < schema_.column_count(); ++c) {
                const bool ok = [&]() {
                    switch (schema_.column(c).type) {
                        case COLUMN_TYPE::INT64:
                            return std::holds_alternative<int64_t>(values[c]);
                        case COLUMN_TYPE::DOUBLE:
                            return std::holds_alternative<double>(values[c]);
                        case COLUMN_TYPE::UINT32:
                        case COLUMN_TYPE::STRING:
                            return std::holds_alternative<uint32_t>(values[c]);
                    }
                    return false;
                }();
                if (!ok) {
                    throw std::invalid_argument(
                        "BPlusTree row type mismatch at column " + std::to_string(c));
                }
            }
        }
        InsertResult insert_recursive(Node* node,
                                      int64_t key,
                                      std::span<const PhysicalValue> values) {
            if (node->is_leaf) {
                auto* leaf = static_cast<LeafNode*>(node);
                const int64_t* key_col = leaf->chunk.column<int64_t>(key_col_idx_);
                const uint16_t n = leaf->chunk.size();
                const int64_t* it = std::lower_bound(key_col, key_col + n, key);
                const uint16_t pos = static_cast<uint16_t>(it - key_col);
                // Reject duplicate physical clustering key without mutating tree
                if (pos < n && key_col[pos] == key) {
                    return {false, nullptr, 0, 0};
                }
                if (!leaf->chunk.is_full()) {
                    leaf->chunk.insert_row_at(pos, values);
                    leaf->zone_map.update_row(values);
                    return {true, nullptr, 0, 0};
                }
                // Full leaf: split 1024 / 1024 and insert into the owning half
                auto right = std::make_unique<LeafNode>(next_node_id_++, schema_);
                leaf->chunk.split_into(right->chunk);
                constexpr uint16_t half = CHUNK_SIZE / 2;
                if (pos <= half) {
                    leaf->chunk.insert_row_at(pos, values);
                } else {
                    right->chunk.insert_row_at(static_cast<uint16_t>(pos - half), values);
                }
                leaf->zone_map = ZoneMap::from_chunk(schema_, leaf->chunk);
                right->zone_map = ZoneMap::from_chunk(schema_, right->chunk);
                right->next_leaf = leaf->next_leaf;
                leaf->next_leaf = right.get();
                ++leaf_count_;
                const int64_t promoted = right->min_key(key_col_idx_);
                return {true, std::move(right), promoted, 1};
            }
            auto* internal = static_cast<InternalNode*>(node);
            const auto it = std::upper_bound(internal->keys.begin(), internal->keys.end(), key);
            const std::size_t child_idx = static_cast<std::size_t>(it - internal->keys.begin());
            InsertResult res = insert_recursive(internal->children[child_idx].get(), key, values);
            if (!res.inserted) {
                return res;
            }
            if (res.right_sibling == nullptr) {
                internal->zone_map.update_row(values);
                internal->subtree_leaf_count += res.added_leaves;
                return {true, nullptr, 0, res.added_leaves};
            }
            // Child split: insert promoted separator key and right child
            internal->keys.insert(internal->keys.begin() + static_cast<std::ptrdiff_t>(child_idx),
                                  res.promoted_key);
            internal->children.insert(
                internal->children.begin() + static_cast<std::ptrdiff_t>(child_idx + 1),
                std::move(res.right_sibling));
            if (internal->children.size() <= max_children_) {
                internal->recompute_metadata(schema_);
                return {true, nullptr, 0, res.added_leaves};
            }
            // Internal node overflow: split and promote middle key
            const std::size_t mid = internal->keys.size() / 2;
            const int64_t promoted = internal->keys[mid];
            auto right = std::make_unique<InternalNode>(next_node_id_++, schema_, max_children_);
            right->keys.assign(internal->keys.begin() + static_cast<std::ptrdiff_t>(mid + 1),
                               internal->keys.end());
            right->children.reserve(internal->children.size() - (mid + 1));
            for (std::size_t i = mid + 1; i < internal->children.size(); ++i) {
                right->children.push_back(std::move(internal->children[i]));
            }
            internal->keys.resize(mid);
            internal->children.resize(mid + 1);
            internal->recompute_metadata(schema_);
            right->recompute_metadata(schema_);
            return {true, std::move(right), promoted, res.added_leaves};
        }
        [[nodiscard]] LeafNode* descend_to_leaf(int64_t key) noexcept {
            Node* curr = root_.get();
            while (curr != nullptr && !curr->is_leaf) {
                auto* internal = static_cast<InternalNode*>(curr);
                const auto it = std::upper_bound(internal->keys.begin(), internal->keys.end(), key);
                const std::size_t idx = static_cast<std::size_t>(it - internal->keys.begin());
                curr = internal->children[idx].get();
            }
            return static_cast<LeafNode*>(curr);
        }
        [[nodiscard]] const LeafNode* descend_to_leaf(int64_t key) const noexcept {
            const Node* curr = root_.get();
            while (curr != nullptr && !curr->is_leaf) {
                const auto* internal = static_cast<const InternalNode*>(curr);
                const auto it = std::upper_bound(internal->keys.begin(), internal->keys.end(), key);
                const std::size_t idx = static_cast<std::size_t>(it - internal->keys.begin());
                curr = internal->children[idx].get();
            }
            return static_cast<const LeafNode*>(curr);
        }
        [[nodiscard]] std::optional<uint16_t> binary_search_leaf(const LeafNode& leaf,
                                                                 int64_t key) const noexcept {
            const int64_t* key_col = leaf.chunk.column<int64_t>(key_col_idx_);
            const uint16_t n = leaf.chunk.size();
            const int64_t* it = std::lower_bound(key_col, key_col + n, key);
            const uint16_t pos = static_cast<uint16_t>(it - key_col);
            if (pos < n && key_col[pos] == key) {
                return pos;
            }
            return std::nullopt;
        }
        template <typename Callback>
        void scan_pruned_impl(const Node* node,
                              std::span<const ColumnPredicate> predicates,
                              Callback&& fn,
                              ScanStats& stats) const {
            if (!node->zone_map.may_match_all(predicates)) {
                stats.leaves_pruned += node->subtree_leaf_count;
                return;
            }
            if (node->is_leaf) {
                ++stats.leaves_visited;
                fn(*static_cast<const LeafNode*>(node));
                return;
            }
            const auto* internal = static_cast<const InternalNode*>(node);
            for (const auto& child : internal->children) {
                scan_pruned_impl(child.get(), predicates, fn, stats);
            }
        }
        template <typename Callback>
        void scan_pruned_mutable_impl(Node* node,
                                      std::span<const ColumnPredicate> predicates,
                                      Callback&& fn,
                                      ScanStats& stats) {
            if (!node->zone_map.may_match_all(predicates)) {
                stats.leaves_pruned += node->subtree_leaf_count;
                return;
            }
            if (node->is_leaf) {
                ++stats.leaves_visited;
                fn(*static_cast<LeafNode*>(node));
                return;
            }
            auto* internal = static_cast<InternalNode*>(node);
            for (auto& child : internal->children) {
                scan_pruned_mutable_impl(child.get(), predicates, fn, stats);
            }
        }
        void validate_node(const Node* node,
                           uint32_t depth,
                           bool is_root,
                           std::optional<int64_t> min_inclusive,
                           std::optional<int64_t> max_exclusive,
                           uint64_t& counted_leaves) const {
            if (!node) {
                throw std::logic_error("Null child encountered in BPlusTree");
            }
            if (node->is_leaf) {
                if (depth != height_) {
                    throw std::logic_error("Leaf node depth mismatch (tree is unbalanced)");
                }
                const auto* leaf = static_cast<const LeafNode*>(node);
                if (leaf->chunk.empty()) {
                    throw std::logic_error("Empty leaf node in non-empty BPlusTree");
                }
                if (leaf->subtree_leaf_count != 1) {
                    throw std::logic_error("Leaf subtree_leaf_count must be 1");
                }
                const int64_t* keys = leaf->chunk.column<int64_t>(key_col_idx_);
                const uint16_t n = leaf->chunk.size();
                for (uint16_t r = 0; r < n; ++r) {
                    if (r > 0 && keys[r] <= keys[r - 1]) {
                        throw std::logic_error("Leaf keys are not strictly ascending");
                    }
                    if (min_inclusive.has_value() && keys[r] < *min_inclusive) {
                        throw std::logic_error("Leaf key violates parent lower separator bound");
                    }
                    if (max_exclusive.has_value() && keys[r] >= *max_exclusive) {
                        throw std::logic_error("Leaf key violates parent upper separator bound");
                    }
                }
                ++counted_leaves;
                return;
            }
            const auto* internal = static_cast<const InternalNode*>(node);
            if (internal->children.size() != internal->keys.size() + 1) {
                throw std::logic_error("InternalNode children/keys count mismatch");
            }
            if (internal->children.size() > max_children_) {
                throw std::logic_error("InternalNode exceeds max_children_");
            }
            if (!is_root && internal->children.size() < 2) {
                throw std::logic_error("Non-root InternalNode has fewer than 2 children");
            }
            for (std::size_t i = 1; i < internal->keys.size(); ++i) {
                if (internal->keys[i] <= internal->keys[i - 1]) {
                    throw std::logic_error("InternalNode separator keys are not strictly ascending");
                }
            }
            uint64_t expected_leaves = 0;
            for (std::size_t i = 0; i < internal->children.size(); ++i) {
                const std::optional<int64_t> child_min =
                    (i == 0) ? min_inclusive : std::optional<int64_t>{internal->keys[i - 1]};
                const std::optional<int64_t> child_max =
                    (i == internal->keys.size()) ? max_exclusive
                                                 : std::optional<int64_t>{internal->keys[i]};
                expected_leaves += internal->children[i]->subtree_leaf_count;
                validate_node(internal->children[i].get(),
                              depth + 1,
                              /*is_root=*/false,
                              child_min,
                              child_max,
                              counted_leaves);
            }
            if (expected_leaves != internal->subtree_leaf_count) {
                throw std::logic_error("InternalNode subtree_leaf_count mismatch");
            }
        }
        Schema schema_;
        uint32_t key_col_idx_ = 0;
        std::size_t max_children_ = DEFAULT_MAX_CHILDREN;
        std::unique_ptr<Node> root_;
        LeafNode* leftmost_leaf_ = nullptr;
        uint32_t height_ = 0;
        uint64_t leaf_count_ = 0;
        uint64_t physical_row_count_ = 0;
        uint64_t next_node_id_ = 1;
    };
}
