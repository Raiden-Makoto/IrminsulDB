#pragma once
#include<cstddef>
#include<cstdint>
#include<optional>
#include<stdexcept>
#include<string>
#include<string_view>
#include<utility>
#include<variant>
#include<vector>

namespace irminsul{
    enum class COLUMN_TYPE : uint8_t{
        INT64,   // 8 bytes, 2 lanes per 128-bit NEON register (int64x2_t)
        DOUBLE,  // 8 bytes, 2 lanes per 128-bit NEON register (float64x2_t)
        UINT32,  // 4 bytes, 4 lanes per 128-bit NEON register (uint32x4_t) — dict/enum IDs
        STRING,  // 4 bytes physically (uint32_t dictionary ID), 4 NEON lanes
    };

    [[nodiscard]] constexpr std::size_t column_type_size(COLUMN_TYPE type) noexcept{
        switch(type){
            case COLUMN_TYPE::INT64: return sizeof(int64_t);
            case COLUMN_TYPE::DOUBLE: return sizeof(double);
            case COLUMN_TYPE::UINT32: return sizeof(uint32_t);
            case COLUMN_TYPE::STRING: return sizeof(uint32_t); // dictionary ID
        }
        return 0;
    }
    [[nodiscard]] constexpr std::size_t column_neon_lanes(COLUMN_TYPE type) noexcept{
        const std::size_t sz = column_type_size(type);
        return sz == 0 ? 0 : 16 / sz; // 128-bit NEON register = 16 bytes
    }
    [[nodiscard]] constexpr std::string_view column_type_name(COLUMN_TYPE type) noexcept {
        switch (type) {
            case COLUMN_TYPE::INT64:  return "INT64";
            case COLUMN_TYPE::DOUBLE: return "DOUBLE";
            case COLUMN_TYPE::UINT32: return "UINT32";
            case COLUMN_TYPE::STRING: return "STRING";
        }
        return "UNKNOWN";
    }
    using ScalarValue = std::variant<int64_t, double, uint32_t, std::string>;
    [[nodiscard]] constexpr COLUMN_TYPE scalar_value_type(const ScalarValue& val) noexcept {
        if (std::holds_alternative<int64_t>(val))  return COLUMN_TYPE::INT64;
        if (std::holds_alternative<double>(val))   return COLUMN_TYPE::DOUBLE;
        if (std::holds_alternative<uint32_t>(val)) return COLUMN_TYPE::UINT32;
        if (std::holds_alternative<std::string>(val)) return COLUMN_TYPE::STRING;
        return COLUMN_TYPE::UINT32;
    }
    [[nodiscard]] constexpr bool matches_type(const ScalarValue& val, COLUMN_TYPE expected) noexcept {
        return scalar_value_type(val) == expected;
    }

    struct ColumnDef {
        std::string name;
        COLUMN_TYPE type;
        uint32_t index = 0; // assigned automatically by the schema
    };

    class Schema {
        public:
            Schema() = default;
            // key_column_name identifies the INT64 clustering key used by the Chunked Columnar B+ Tree.
            Schema(std::string table_name,
                std::vector<ColumnDef> columns,
                std::string_view key_column_name
            ) : table_name_(std::move(table_name)), columns_(std::move(columns)) {
                if (table_name_.empty()) {
                    throw std::invalid_argument("Table name must not be empty");
                }
                if (columns_.empty()) {
                    throw std::invalid_argument("Schema must contain at least one column");
                }
                std::optional<uint32_t> found_key;
                for (uint32_t i = 0; i < static_cast<uint32_t>(columns_.size()); ++i) {
                    if (columns_[i].name.empty()) {
                        throw std::invalid_argument("Column name must not be empty");
                    }
                    columns_[i].index = i;
                    // Reject duplicate column names (linear check is fast for typical column counts)
                    for (uint32_t j = 0; j < i; ++j) {
                        if (columns_[j].name == columns_[i].name) {
                            throw std::invalid_argument("Duplicate column name: " + columns_[i].name);
                        }
                    }
                    if (columns_[i].name == key_column_name) {
                        found_key = i;
                    }
                }
                if (!found_key.has_value()) {
                    throw std::invalid_argument("Key column not found in schema: " + std::string(key_column_name));
                }
                if (columns_[*found_key].type != COLUMN_TYPE::INT64) {
                    throw std::invalid_argument("B+ tree clustering key column must be INT64");
                }
                key_col_idx_ = *found_key;
            }
            [[nodiscard]] const std::string& table_name() const noexcept { return table_name_; }
            [[nodiscard]] uint32_t column_count() const noexcept {
                return static_cast<uint32_t>(columns_.size());
            }
            [[nodiscard]] uint32_t key_column_index() const noexcept { return key_col_idx_; }
            [[nodiscard]] const std::vector<ColumnDef>& columns() const noexcept { return columns_; }
            [[nodiscard]] const ColumnDef& column(uint32_t idx) const {
                return columns_.at(idx);
            }
            // Used by binder.hpp to resolve SQL identifiers -> uint32_t offsets.
            // Linear scan over contiguous ColumnDef structs beats std::unordered_map for < 32 columns.
            [[nodiscard]] std::optional<uint32_t> find_column(std::string_view name) const noexcept {
                for (const auto& col : columns_) {
                    if (col.name == name) { return col.index; }
                }
                return std::nullopt;
            }
            [[nodiscard]] std::size_t row_byte_width() const noexcept {
                std::size_t total = 0;
                for (const auto& col : columns_) {
                    total += column_type_size(col.type);
                }
                return total;
            }
        private:
            std::string table_name_;
            std::vector<ColumnDef> columns_;
            uint32_t key_col_idx_ = 0;
    };
    inline Schema make_world_records_schema() {
        return Schema(
            "world_records",
            {
                {"entity_id",   COLUMN_TYPE::INT64},   // B+ tree clustering key
                {"entity_name", COLUMN_TYPE::STRING},  // Dictionary-encoded -> uint32_t
                {"region",      COLUMN_TYPE::STRING},  // Dictionary-encoded -> uint32_t
                {"power_level", COLUMN_TYPE::INT64},
                {"resonance",   COLUMN_TYPE::DOUBLE},
            },
            "entity_id"
        );
    }
}
