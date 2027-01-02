#pragma once
#include <irminsul/storage/data_chunk.hpp>
#include <irminsul/storage/schema.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace irminsul {
    enum class CompareOp : uint8_t {
        EQ,   // ==
        NEQ,  // !=
        LT,   // <
        LE,   // <=
        GT,   // >
        GE,   // >=
    };
    // Bound, type-checked predicate against a single physical column
    struct ColumnPredicate {
        uint32_t col_idx = 0;
        CompareOp op = CompareOp::EQ;
        PhysicalValue value{int64_t{0}};
    };
    // Compact 24-byte [min, max] summary for one column across a leaf or subtree
    struct ColumnBounds {
        union RawBound {
            int64_t i64;
            double f64;
            uint32_t u32;
        };
        COLUMN_TYPE type = COLUMN_TYPE::INT64;
        bool initialized = false;
        bool has_nan = false;  // Only relevant for COLUMN_TYPE::DOUBLE
        RawBound min_val{.i64 = 0};
        RawBound max_val{.i64 = 0};
        explicit ColumnBounds(COLUMN_TYPE col_type = COLUMN_TYPE::INT64) noexcept
            : type(col_type) {}
        [[nodiscard]] bool empty() const noexcept { return !initialized && !has_nan; }
        void reset() noexcept {
            initialized = false;
            has_nan = false;
            min_val.i64 = 0;
            max_val.i64 = 0;
        }
        void update_i64(int64_t v) noexcept {
            assert(type == COLUMN_TYPE::INT64);
            if (!initialized) {
                min_val.i64 = max_val.i64 = v;
                initialized = true;
            } else {
                min_val.i64 = std::min(min_val.i64, v);
                max_val.i64 = std::max(max_val.i64, v);
            }
        }
        void update_u32(uint32_t v) noexcept {
            assert(type == COLUMN_TYPE::UINT32 || type == COLUMN_TYPE::STRING);
            if (!initialized) {
                min_val.u32 = max_val.u32 = v;
                initialized = true;
            } else {
                min_val.u32 = std::min(min_val.u32, v);
                max_val.u32 = std::max(max_val.u32, v);
            }
        }
        void update_f64(double v) noexcept {
            assert(type == COLUMN_TYPE::DOUBLE);
            if (std::isnan(v)) {
                has_nan = true;
                return;
            }
            if (!initialized) {
                min_val.f64 = max_val.f64 = v;
                initialized = true;
            } else {
                min_val.f64 = std::min(min_val.f64, v);
                max_val.f64 = std::max(max_val.f64, v);
            }
        }
        void update(const PhysicalValue& val) {
            switch (type) {
                case COLUMN_TYPE::INT64:
                    update_i64(std::get<int64_t>(val));
                    break;
                case COLUMN_TYPE::DOUBLE:
                    update_f64(std::get<double>(val));
                    break;
                case COLUMN_TYPE::UINT32:
                case COLUMN_TYPE::STRING:
                    update_u32(std::get<uint32_t>(val));
                    break;
            }
        }
        // Expands this bound to cover `other` (used when aggregating child subtrees into internal nodes)
        void merge(const ColumnBounds& other) noexcept {
            assert(type == other.type);
            has_nan = has_nan || other.has_nan;
            if (!other.initialized) {
                return;
            }
            if (!initialized) {
                min_val = other.min_val;
                max_val = other.max_val;
                initialized = true;
                return;
            }
            switch (type) {
                case COLUMN_TYPE::INT64:
                    min_val.i64 = std::min(min_val.i64, other.min_val.i64);
                    max_val.i64 = std::max(max_val.i64, other.max_val.i64);
                    break;
                case COLUMN_TYPE::DOUBLE:
                    min_val.f64 = std::min(min_val.f64, other.min_val.f64);
                    max_val.f64 = std::max(max_val.f64, other.max_val.f64);
                    break;
                case COLUMN_TYPE::UINT32:
                case COLUMN_TYPE::STRING:
                    min_val.u32 = std::min(min_val.u32, other.min_val.u32);
                    max_val.u32 = std::max(max_val.u32, other.max_val.u32);
                    break;
            }
        }
        // Returns false ONLY when it is mathematically impossible for any row in this range to match
        [[nodiscard]] bool may_match(CompareOp op, const PhysicalValue& target) const noexcept {
            if (empty()) {
                return false;
            }
            switch (type) {
                case COLUMN_TYPE::INT64: {
                    const auto* v = std::get_if<int64_t>(&target);
                    assert(v != nullptr);
                    return eval_ordered(op, min_val.i64, max_val.i64, *v);
                }
                case COLUMN_TYPE::UINT32: {
                    const auto* v = std::get_if<uint32_t>(&target);
                    assert(v != nullptr);
                    return eval_ordered(op, min_val.u32, max_val.u32, *v);
                }
                case COLUMN_TYPE::STRING: {
                    // Dictionary IDs are unordered; only equality / inequality pruning is valid
                    const auto* v = std::get_if<uint32_t>(&target);
                    assert(v != nullptr);
                    if (op == CompareOp::EQ) {
                        return *v >= min_val.u32 && *v <= max_val.u32;
                    }
                    if (op == CompareOp::NEQ) {
                        return !(min_val.u32 == max_val.u32 && min_val.u32 == *v);
                    }
                    return true;
                }
                case COLUMN_TYPE::DOUBLE: {
                    const auto* v = std::get_if<double>(&target);
                    assert(v != nullptr);
                    if (std::isnan(*v)) {
                        return op == CompareOp::NEQ;
                    }
                    if (!initialized) {
                        // All values are NaN (since empty() is false); only != matches
                        return op == CompareOp::NEQ;
                    }
                    if (has_nan && op == CompareOp::NEQ) {
                        return true;
                    }
                    return eval_ordered(op, min_val.f64, max_val.f64, *v);
                }
            }
            return true;
        }
    private:
        template <typename T>
        [[nodiscard]] static constexpr bool eval_ordered(CompareOp op, T lo, T hi, T v) noexcept {
            switch (op) {
                case CompareOp::EQ:  return v >= lo && v <= hi;
                case CompareOp::NEQ: return !(lo == hi && lo == v);
                case CompareOp::LT:  return lo < v;
                case CompareOp::LE:  return lo <= v;
                case CompareOp::GT:  return hi > v;
                case CompareOp::GE:  return hi >= v;
            }
            return true;
        }
    };
    // Per-table ZoneMap holding one ColumnBounds per schema column
    class ZoneMap {
    public:
        ZoneMap() = default;
        explicit ZoneMap(const Schema& schema) {
            bounds_.reserve(schema.column_count());
            for (const auto& col : schema.columns()) {
                bounds_.emplace_back(col.type);
            }
        }
        [[nodiscard]] uint32_t column_count() const noexcept {
            return static_cast<uint32_t>(bounds_.size());
        }
        [[nodiscard]] bool empty() const noexcept {
            return bounds_.empty() || bounds_[0].empty();
        }
        [[nodiscard]] const ColumnBounds& column(uint32_t col_idx) const {
            return bounds_.at(col_idx);
        }
        void reset() noexcept {
            for (auto& b : bounds_) {
                b.reset();
            }
        }
        // O(num_cols) incremental update called on every B+ tree INSERT
        void update_row(std::span<const PhysicalValue> values) {
            if (values.size() != bounds_.size()) {
                throw std::invalid_argument("ZoneMap::update_row column count mismatch");
            }
            for (uint32_t c = 0; c < bounds_.size(); ++c) {
                const bool ok = [&]() {
                    switch (bounds_[c].type) {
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
                        "ZoneMap::update_row type mismatch at column " + std::to_string(c));
                }
            }
            for (uint32_t c = 0; c < bounds_.size(); ++c) {
                bounds_[c].update(values[c]);
            }
        }
        // Merges a child's ZoneMap into this parent ZoneMap
        void merge(const ZoneMap& other) {
            if (bounds_.size() != other.bounds_.size()) {
                throw std::invalid_argument("ZoneMap::merge schema mismatch");
            }
            for (uint32_t c = 0; c < bounds_.size(); ++c) {
                if (bounds_[c].type != other.bounds_[c].type) {
                    throw std::invalid_argument(
                        "ZoneMap::merge column type mismatch at column " + std::to_string(c));
                }
            }
            for (uint32_t c = 0; c < bounds_.size(); ++c) {
                bounds_[c].merge(other.bounds_[c]);
            }
        }
        // Rebuilds tight bounds over currently live rows in a DataChunk (used on bulk load & leaf split)
        [[nodiscard]] static ZoneMap from_chunk(const Schema& schema, const DataChunk& chunk) {
            if (chunk.column_count() != schema.column_count()) {
                throw std::invalid_argument("ZoneMap::from_chunk column count mismatch");
            }
            for (uint32_t c = 0; c < schema.column_count(); ++c) {
                if (chunk.column_buffer(c).type() != schema.column(c).type) {
                    throw std::invalid_argument(
                        "ZoneMap::from_chunk column type mismatch at column " + std::to_string(c));
                }
            }
            ZoneMap zm(schema);
            const uint16_t n = chunk.size();
            const Bitmask& mask = chunk.live_mask();
            if (n == 0 || mask.none()) {
                return zm;
            }
            for (uint32_t c = 0; c < schema.column_count(); ++c) {
                auto& b = zm.bounds_[c];
                switch (b.type) {
                    case COLUMN_TYPE::INT64: {
                        const auto* data = chunk.column<int64_t>(c);
                        for (uint16_t r = 0; r < n; ++r) {
                            if (mask.test(r)) b.update_i64(data[r]);
                        }
                        break;
                    }
                    case COLUMN_TYPE::DOUBLE: {
                        const auto* data = chunk.column<double>(c);
                        for (uint16_t r = 0; r < n; ++r) {
                            if (mask.test(r)) b.update_f64(data[r]);
                        }
                        break;
                    }
                    case COLUMN_TYPE::UINT32:
                    case COLUMN_TYPE::STRING: {
                        const auto* data = chunk.column<uint32_t>(c);
                        for (uint16_t r = 0; r < n; ++r) {
                            if (mask.test(r)) b.update_u32(data[r]);
                        }
                        break;
                    }
                }
            }
            return zm;
        }
        [[nodiscard]] bool may_match(const ColumnPredicate& pred) const noexcept {
            assert(pred.col_idx < bounds_.size());
            return bounds_[pred.col_idx].may_match(pred.op, pred.value);
        }
        // Evaluates a conjunctive (AND) list of predicates; short-circuits as soon as one prunes
        [[nodiscard]] bool may_match_all(std::span<const ColumnPredicate> predicates) const noexcept {
            if (empty()) {
                return false;
            }
            for (const auto& pred : predicates) {
                if (!may_match(pred)) {
                    return false;
                }
            }
            return true;
        }
    private:
        std::vector<ColumnBounds> bounds_;
    };
}
