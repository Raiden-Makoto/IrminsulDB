#pragma once
#include <irminsul/storage/schema.hpp>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <variant>
#include <vector>

namespace irminsul {
    inline constexpr uint16_t CHUNK_SIZE = 2048;
    inline constexpr std::size_t CACHE_LINE_SIZE = 128;  // Apple Silicon L1/L2 cache line
    inline constexpr std::size_t BITMASK_WORDS = CHUNK_SIZE / 64;  // 32 words = 256 bytes
    static_assert(CHUNK_SIZE % 64 == 0, "CHUNK_SIZE must be a multiple of 64");
    static_assert((CHUNK_SIZE / 2) % 64 == 0, "Half-chunk split must stay word-aligned");
    // Encoded storage value stored physically inside a DataChunk (STRING is already a uint32_t dict ID)
    using PhysicalValue = std::variant<int64_t, double, uint32_t>;
    // Transient indirection array used by low-selectivity operators (lives on stack/pipeline state)
    struct alignas(CACHE_LINE_SIZE) SelectionVector {
        uint16_t indices[CHUNK_SIZE]{};
        uint16_t count = 0;
        void reset() noexcept { count = 0; }
    };
    struct alignas(CACHE_LINE_SIZE) Bitmask {
        uint64_t words[BITMASK_WORDS]{};
        void clear_all() noexcept {
            std::memset(words, 0, sizeof(words));
        }
        // Sets bits [0 .. n-1] to 1 and zeroes tail bits [n .. 2047]
        void set_first_n(uint16_t n) noexcept {
            assert(n <= CHUNK_SIZE && "n must be <= CHUNK_SIZE");
            const std::size_t full_words = n / 64;
            const std::size_t rem_bits = n % 64;
            for (std::size_t i = 0; i < full_words; ++i) {
                words[i] = ~uint64_t{0};
            }
            if (full_words < BITMASK_WORDS) {
                words[full_words] = (rem_bits == 0) ? uint64_t{0} : ((uint64_t{1} << rem_bits) - 1);
                for (std::size_t i = full_words + 1; i < BITMASK_WORDS; ++i) {
                    words[i] = 0;
                }
            }
        }
        [[nodiscard]] bool test(uint16_t idx) const noexcept {
            assert(idx < CHUNK_SIZE && "idx must be < CHUNK_SIZE");
            return (words[idx >> 6] & (uint64_t{1} << (idx & 63))) != 0;
        }
        void set(uint16_t idx) noexcept {
            assert(idx < CHUNK_SIZE && "idx must be < CHUNK_SIZE");
            words[idx >> 6] |= (uint64_t{1} << (idx & 63));
        }
        void clear(uint16_t idx) noexcept {
            assert(idx < CHUNK_SIZE && "idx must be < CHUNK_SIZE");
            words[idx >> 6] &= ~(uint64_t{1} << (idx & 63));
        }
        // Inserts a live bit (1) at `pos`, shifting bits [pos .. 2046] up by 1
        // (used by B+ tree insert)
        void insert_live_bit(uint16_t pos) noexcept {
            assert(pos < CHUNK_SIZE && "pos must be < CHUNK_SIZE");
            const std::size_t w = pos >> 6;
            const std::size_t b = pos & 63;
            for (std::size_t i = BITMASK_WORDS - 1; i > w; --i) {
                words[i] = (words[i] << 1) | (words[i - 1] >> 63);
            }
            const uint64_t low_mask = (uint64_t{1} << b) - 1;
            const uint64_t low_bits = words[w] & low_mask;
            const uint64_t high_bits = (words[w] & ~low_mask) << 1;
            words[w] = low_bits | high_bits | (uint64_t{1} << b);
        }
        [[nodiscard]] uint16_t popcount() const noexcept {
            uint16_t total = 0;
            for (uint64_t w : words) {
                total += static_cast<uint16_t>(std::popcount(w));
            }
            return total;
        }
        [[nodiscard]] bool none() const noexcept {
            uint64_t acc = 0;
            for (uint64_t w : words) {
                acc |= w;
            }
            return acc == 0;
        }
        // Extracts set bit positions into a dense SelectionVector
        // (only iterates over surviving rows)
        void to_selection_vector(SelectionVector& out) const noexcept {
            uint16_t n = 0;
            for (std::size_t w = 0; w < BITMASK_WORDS; ++w) {
                uint64_t bits = words[w];
                const uint16_t base = static_cast<uint16_t>(w * 64);
                while (bits != 0) {
                    const uint16_t tz = static_cast<uint16_t>(std::countr_zero(bits));
                    out.indices[n++] = static_cast<uint16_t>(base + tz);
                    bits &= (bits - 1);
                }
            }
            out.count = n;
        }
    };
    struct AlignedDeleter {
        void operator()(std::byte* ptr) const noexcept {
            ::operator delete(ptr, std::align_val_t{CACHE_LINE_SIZE});
        }
    };
    // Owns a 128-byte aligned contiguous buffer sized for CHUNK_SIZE elements of one column
    class ColumnBuffer {
    public:
        explicit ColumnBuffer(COLUMN_TYPE type) : type_(type),
            elem_size_(column_type_size(type)),
            byte_capacity_(CHUNK_SIZE * elem_size_) {
            if (elem_size_ == 0) {
                throw std::invalid_argument("Invalid column type");
            }
            auto* raw = static_cast<std::byte*>(
                ::operator new(byte_capacity_, std::align_val_t{CACHE_LINE_SIZE})
            );
            std::memset(raw, 0, byte_capacity_);  // Keep unused tail slots zeroed for branchless NEON
            data_.reset(raw);
        }

        ColumnBuffer(const ColumnBuffer&) = delete;
        ColumnBuffer& operator=(const ColumnBuffer&) = delete;
        ColumnBuffer(ColumnBuffer&&) noexcept = default;
        ColumnBuffer& operator=(ColumnBuffer&&) noexcept = default;
        [[nodiscard]] COLUMN_TYPE type() const noexcept { return type_; }
        [[nodiscard]] std::size_t elem_size() const noexcept { return elem_size_; }
        [[nodiscard]] std::size_t byte_capacity() const noexcept { return byte_capacity_; }
        template <typename T>
        [[nodiscard]] T* as() noexcept {
            assert(sizeof(T) == elem_size_);
            return std::assume_aligned<CACHE_LINE_SIZE>(reinterpret_cast<T*>(data_.get()));
        }
        template <typename T>
        [[nodiscard]] const T* as() const noexcept {
            assert(sizeof(T) == elem_size_);
            return std::assume_aligned<CACHE_LINE_SIZE>(reinterpret_cast<const T*>(data_.get()));
        }
        // Active raw bytes [0 .. count * elem_size) for CRC32 / SHA-256 Merkle hashing
        [[nodiscard]] std::span<const std::byte> active_bytes(uint16_t count) const noexcept {
            assert(count <= CHUNK_SIZE);
            return {data_.get(), static_cast<std::size_t>(count) * elem_size_};
        }
        // Mutable byte span for Abyss chaos fault injection
        [[nodiscard]] std::span<std::byte> mutable_active_bytes(uint16_t count) noexcept {
            assert(count <= CHUNK_SIZE);
            return {data_.get(), static_cast<std::size_t>(count) * elem_size_};
        }
        [[nodiscard]] std::byte* raw_data() noexcept { return data_.get(); }
        [[nodiscard]] const std::byte* raw_data() const noexcept { return data_.get(); }
    private:
        COLUMN_TYPE type_;
        std::size_t elem_size_;
        std::size_t byte_capacity_;
        std::unique_ptr<std::byte[], AlignedDeleter> data_;
    };
    // Columnar storage payload for one B+ tree leaf (up to 2048 rows)
    class DataChunk {
    public:
        explicit DataChunk(const Schema& schema) {
            columns_.reserve(schema.column_count());
            for (const auto& col : schema.columns()) {
                columns_.emplace_back(col.type);
            }
            live_mask_.clear_all();
        }
        DataChunk(const DataChunk&) = delete;
        DataChunk& operator=(const DataChunk&) = delete;
        DataChunk(DataChunk&& other) noexcept
            : columns_(std::move(other.columns_)),
              live_mask_(other.live_mask_),
              count_(other.count_) {
            other.live_mask_.clear_all();
            other.count_ = 0;
        }
        DataChunk& operator=(DataChunk&& other) noexcept {
            if (this != &other) {
                columns_ = std::move(other.columns_);
                live_mask_ = other.live_mask_;
                count_ = other.count_;
                other.live_mask_.clear_all();
                other.count_ = 0;
            }
            return *this;
        }
        [[nodiscard]] uint16_t size() const noexcept { return count_; }
        [[nodiscard]] uint16_t live_count() const noexcept { return live_mask_.popcount(); }
        [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
        [[nodiscard]] bool is_full() const noexcept { return count_ == CHUNK_SIZE; }
        [[nodiscard]] uint32_t column_count() const noexcept {
            return static_cast<uint32_t>(columns_.size());
        }
        [[nodiscard]] Bitmask& live_mask() noexcept { return live_mask_; }
        [[nodiscard]] const Bitmask& live_mask() const noexcept { return live_mask_; }
        [[nodiscard]] ColumnBuffer& column_buffer(uint32_t col_idx) { return columns_.at(col_idx); }
        [[nodiscard]] const ColumnBuffer& column_buffer(uint32_t col_idx) const {
            return columns_.at(col_idx);
        }
        template <typename T>
        [[nodiscard]] T* column(uint32_t col_idx) noexcept {
            assert(col_idx < columns_.size());
            return columns_[col_idx].as<T>();
        }
        template <typename T>
        [[nodiscard]] const T* column(uint32_t col_idx) const noexcept {
            assert(col_idx < columns_.size());
            return columns_[col_idx].as<T>();
        }
        // O(1) append used during bottom-up B+ tree bulk loading
        void append_row(std::span<const PhysicalValue> values) {
            if (is_full()) {
                throw std::overflow_error("DataChunk is full");
            }
            validate_row(values);
            for (uint32_t c = 0; c < columns_.size(); ++c) {
                write_value(c, count_, values[c]);
            }
            live_mask_.set(count_);
            ++count_;
        }
        // Sorted insertion at `pos` in [0 .. count_] used by B+ tree INSERT
        void insert_row_at(uint16_t pos, std::span<const PhysicalValue> values) {
            if (is_full()) {
                throw std::overflow_error("DataChunk is full; split leaf before inserting");
            }
            if (pos > count_) {
                throw std::out_of_range("Insert position exceeds current chunk size");
            }
            validate_row(values);
            const uint16_t tail_elems = static_cast<uint16_t>(count_ - pos);
            for (uint32_t c = 0; c < columns_.size(); ++c) {
                if (tail_elems > 0) {
                    const std::size_t es = columns_[c].elem_size();
                    std::byte* base = columns_[c].raw_data();
                    std::memmove(base + (pos + 1) * es, base + pos * es, tail_elems * es);
                }
                write_value(c, pos, values[c]);
            }
            live_mask_.insert_live_bit(pos);
            ++count_;
        }
        // Zero-copy logical erasure (raw column bytes untouched)
        void erase_row(uint16_t pos) noexcept {
            assert(pos < count_);
            live_mask_.clear(pos);
        }
        // Splits a full 2048-row chunk cleanly 1024 / 1024 into an empty `right` chunk
        void split_into(DataChunk& right) {
            if (!is_full()) {
                throw std::logic_error("split_into requires a full 2048-row chunk");
            }
            if (!right.empty() || right.column_count() != column_count()) {
                throw std::invalid_argument("Right split target must be empty with matching schema");
            }
            for (uint32_t c = 0; c < columns_.size(); ++c) {
                if (right.columns_[c].type() != columns_[c].type()) {
                    throw std::invalid_argument("Right split target column types do not match");
                }
            }
            constexpr uint16_t half = CHUNK_SIZE / 2;            // 1024 rows
            constexpr std::size_t half_words = BITMASK_WORDS / 2;    // 16 uint64_t words
            for (uint32_t c = 0; c < columns_.size(); ++c) {
                const std::size_t half_bytes = half * columns_[c].elem_size();
                std::byte* left_raw = columns_[c].raw_data();
                std::byte* right_raw = right.columns_[c].raw_data();

                std::memcpy(right_raw, left_raw + half_bytes, half_bytes);
                std::memset(left_raw + half_bytes, 0, half_bytes);  // Preserve clean zeroed tail
            }
            // Exact word-aligned split: words[16..31] -> right.words[0..15]
            for (std::size_t w = 0; w < half_words; ++w) {
                right.live_mask_.words[w] = live_mask_.words[half_words + w];
                right.live_mask_.words[half_words + w] = 0;
                live_mask_.words[half_words + w] = 0;
            }
            count_ = half;
            right.count_ = half;
        }
    private:
        void validate_row(std::span<const PhysicalValue> values) const {
            if (values.size() != columns_.size()) {
                throw std::invalid_argument("Row value count does not match chunk schema");
            }
            for (uint32_t c = 0; c < columns_.size(); ++c) {
                const bool ok = [&]() {
                    switch (columns_[c].type()) {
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
                        "Row value type mismatch at column " + std::to_string(c));
                }
            }
        }
        void write_value(uint32_t col_idx, uint16_t row_idx, const PhysicalValue& val) {
            auto& buf = columns_[col_idx];
            switch (buf.type()) {
                case COLUMN_TYPE::INT64:
                    buf.as<int64_t>()[row_idx] = std::get<int64_t>(val);
                    break;
                case COLUMN_TYPE::DOUBLE:
                    buf.as<double>()[row_idx] = std::get<double>(val);
                    break;
                case COLUMN_TYPE::UINT32:
                case COLUMN_TYPE::STRING:
                    buf.as<uint32_t>()[row_idx] = std::get<uint32_t>(val);
                    break;
            }
        }
        std::vector<ColumnBuffer> columns_;
        Bitmask live_mask_{};
        uint16_t count_ = 0;
    };
}
