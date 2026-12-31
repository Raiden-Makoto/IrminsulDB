# IrminsulDB

**IrminsulDB** is a hybrid quantum-classical columnar database engine written in **C++20** for **Apple Silicon (`arm64`)**, inspired by the cosmology of *Genshin Impact*.

It pairs a DuckDB/Velox-style vectorized OLAP execution engine with an Apple Accelerate-backed quantum decoherence simulator (acting as a physics-driven fault-injection engine) and hardware-accelerated out-of-band Merkle integrity verification.

---

## Architecture Overview

Every lore concept maps directly to a concrete database systems primitive:

| Lore Concept | Systems Component | Implementation Details |
| :--- | :--- | :--- |
| **Irminsul** | Immutable Columnar Store | 128-byte cache-aligned (`alignas(128)`) columnar `DataChunk` blocks holding **2,048 rows** per chunk. Raw columns are append-only/immutable after load. |
| **Ley Lines** | Push-Based Vectorized Engine | Push-based operator pipelines accelerated with explicit **128-bit ARM64 NEON SIMD** intrinsics (`<arm_neon.h>`). |
| **Memory Erasure** | Zero-Copy Visibility Masking | 256-byte persistent bitmask (`uint64_t live_mask[32]`) per chunk cleared via NEON `vbicq_u64`, paired with transient `SelectionVector` (`uint16_t[2048]`) indirection for selective operators. |
| **The Abyss** | Quantum Decoherence & Fault Engine | 6–10 qubit density-matrix simulator powered by Apple's **Accelerate** BLAS (`cblas_zgemm` / `cblas_cgemm`). Kraus channel entropy spikes govern bit-flip injection into live memory pages. |
| **Descenders** | Out-of-Band Integrity Layer | Two-tier hardware verification outside the execution path: ARMv8 **CRC32** (`__crc32cd`) for hot-path scrubbing and hardware **SHA-256** (`vsha256hq_u32`) Merkle trees over immutable raw pages. |

---

## Supported SQL Dialect

IrminsulDB uses a zero-dependency, hand-written **lexer → recursive-descent parser → binder → push pipeline planner** supporting a focused analytical subset plus integrity and erasure extensions:

```sql
-- Vectorized filter and projection
SELECT entity_id, region_id, power_level
FROM world_records
WHERE power_level >= 5000 AND region_id = 3;

-- Vectorized hash aggregation (pipeline breaker)
SELECT region_id, COUNT(*), SUM(power_level), AVG(power_level)
FROM world_records
WHERE power_level > 1000
GROUP BY region_id;

-- Zero-copy memory erasure (mutates 256-byte live_mask only; raw pages untouched)
ERASE FROM world_records
WHERE entity_id = 42;

-- Out-of-band Descender integrity audit (distinguishes intentional ERASE from Abyss bit-rot)
VERIFY world_records;

-- Advance Abyss decoherence step and inspect entropy / fault injection
ABYSS STEP 10;
```

---

## Requirements & Build

* **Hardware:** Apple Silicon Mac (`arm64` — M1/M2/M3/M4)
* **Toolchain:** Apple Clang with C++20 support, CMake 3.24+
* **Frameworks:** macOS `Accelerate` (`-framework Accelerate`)
* **Compiler Flags:** `-O3 -mcpu=native -std=c++20` (enables NEON, ARMv8 CRC32, and ARMv8 SHA-256 crypto extensions)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/irminsul_cli
```

---

## Repository Layout

```text
irminsul-db/
├── CMakeLists.txt
├── README.md
├── include/irminsul/
│   ├── storage/
│   │   ├── data_chunk.hpp        # 128B-aligned 2,048-row chunks, live_mask, SelectionVector
│   │   ├── schema.hpp            # Column types (INT64, DOUBLE, UINT32 dict IDs) & Table catalog
│   │   └── table.hpp             # Chunked columnar table container & synthetic data loader
│   ├── execution/
│   │   ├── simd_kernels.hpp      # ARM64 NEON predicates, bitmask ops, compaction
│   │   ├── operator.hpp          # Push-based PhysicalOperator & Pipeline interfaces
│   │   ├── hash_agg.hpp          # Flat open-addressed vectorized hash table for GROUP BY
│   │   └── pipeline_exec.hpp     # TableScan, SimdFilter, ProjectionSink, MaskEraseSink
│   ├── sql/
│   │   ├── lexer.hpp             # Tokenizer for SELECT/WHERE/GROUP BY/ERASE/VERIFY/ABYSS
│   │   ├── ast.hpp               # std::variant AST nodes
│   │   ├── parser.hpp            # Recursive-descent parser
│   │   ├── binder.hpp            # Resolves column names -> uint32_t indices & validates types
│   │   └── planner.hpp           # Deterministic AST -> push-pipeline lowering
│   ├── integrity/
│   │   ├── crc32_hw.hpp          # ARMv8 __crc32cd fast page scrubber
│   │   └── merkle_tree.hpp       # ARMv8 SHA-256 hardware Merkle tree (Descender witness)
│   └── abyss/
│       ├── quantum_register.hpp  # Density-matrix state (6–10 qubits) via Accelerate BLAS
│       ├── kraus_channels.hpp    # Depolarizing, amplitude damping, phase damping operators
│       └── fault_injector.hpp    # Maps purity/entropy drift -> chunk bit-flip rates
├── src/                          # Corresponding .cpp implementations & CLI entrypoint
├── tests/                        # Unit & integration tests per phase (Catch2 or lightweight assert)
└── benchmarks/                   # Throughput (GB/s), SIMD speedup, erase latency, chaos loop
```

---

## Step-by-Step Implementation Plan

Each phase is self-contained with explicit files and completion criteria so the engine can be built and verified incrementally.

### Phase 0: Project Scaffold & Build Verification
* **Goal:** Establish a clean CMake build that verifies ARM64 NEON, CRC32, SHA-256 intrinsics, and Apple Accelerate linking.
* **Deliverables:**
  * Root `CMakeLists.txt` enforcing `arm64`, C++20, `-mcpu=native`, and `-framework Accelerate`.
  * Smoke test verifying `#include <arm_neon.h>`, `#include <arm_acle.h>`, and `#include <Accelerate/Accelerate.h>` compile and run.
* **Done when:** `cmake --build build && ctest --test-dir build` passes on Apple Silicon with zero warnings (`-Wall -Wextra`).

### Phase 1: Core Columnar Storage (`Irminsul`)
* **Goal:** Build the cache-aligned columnar memory layout and zero-copy masking primitives.
* **Deliverables:**
  * `schema.hpp`: Fixed-width types (`INT64`, `DOUBLE`, `UINT32` for dictionary-encoded enums/IDs).
  * `data_chunk.hpp`: `CHUNK_CAPACITY = 2048`, `alignas(128)` contiguous column arrays, persistent `uint64_t live_mask[32]` (256 bytes = 2 Apple Silicon cache lines), and transient `SelectionVector` (`uint16_t indices[2048]`, `uint16_t count`).
  * `table.hpp`: Multi-chunk in-memory table + deterministic synthetic world-record generator (e.g., 1M–10M rows for benchmarking).
* **Done when:** Unit tests verify 128-byte buffer alignment, bitmask-to-`SelectionVector` conversion, and zero-copy slicing across chunk boundaries.

### Phase 2: ARM64 NEON Kernels & Push Execution (`Ley Lines`)
* **Goal:** Implement vectorized operators and push-based pipeline execution without any SQL parser yet.
* **Deliverables:**
  * `simd_kernels.hpp`: Explicit NEON kernels (`vld1q_s64`, `vcgtq_s64`, `vceqq_s64`, `vandq_u64`, `vbicq_u64`) evaluating predicates directly into a 256-byte bitmask, plus a selectivity-aware helper that compacts sparse rows into a `SelectionVector` below a configurable threshold (e.g., 25% selectivity).
  * `operator.hpp` & `pipeline_exec.hpp`: Push interface (`Consume(DataChunk&, const BitMask&)`), `TableScan`, `SimdFilter`, `ProjectionSink`, and `MaskEraseSink`.
  * `hash_agg.hpp`: Pipeline-breaking `HashAggSink` + `HashAggSource` using a flat power-of-two open-addressed hash table supporting `COUNT`, `SUM`, `MIN`, `MAX`, and `AVG` over fixed-width `GROUP BY` keys.
* **Done when:** Programmatic C++ tests execute `SELECT/WHERE`, `GROUP BY`, and `ERASE` pipelines over 1M rows and match a scalar reference implementation bit-for-bit.

### Phase 3: Minimal SQL Frontend & Interactive CLI
* **Goal:** Wire the engine to a clean SQL interface with zero external parser dependencies.
* **Deliverables:**
  * `lexer.hpp` & `parser.hpp`: ~300–400 lines of hand-written C++20 recursive-descent parsing for `SELECT`, `WHERE` (`=`, `!=`, `<`, `<=`, `>`, `>=`, `AND`, `OR`), `GROUP BY`, `ERASE FROM ... WHERE ...`, `VERIFY <table>`, and `ABYSS STEP <n>`.
  * `binder.hpp` & `planner.hpp`: Resolves column identifiers to integer offsets, validates aggregate/group expressions, and lowers the bound AST straight into push pipelines.
  * `src/main.cpp`: Interactive `irminsul_cli` REPL with tabular output and per-query execution timing (microseconds / GB/s).
* **Done when:** All sample queries in the "Supported SQL Dialect" section run end-to-end in the REPL, and invalid syntax/columns produce clean error messages with token positions.

### Phase 4: Out-of-Band Integrity Verification (`Descenders`)
* **Goal:** Build hardware-accelerated corruption detection that distinguishes intentional `ERASE` operations from silent memory tampering or bit-rot.
* **Deliverables:**
  * `crc32_hw.hpp`: ARMv8 `__crc32cd` checksum per columnar buffer for ultra-fast hot-path scrubbing.
  * `merkle_tree.hpp`: Hardware ARMv8 SHA-256 (`vsha256hq_u32` / `vsha256h2q_u32` / `vsha256su0q_u32` / `vsha256su1q_u32`) Merkle tree built over the **immutable raw column buffers** of every chunk, stored out-of-band in a Descender registry.
  * Wire `VERIFY <table>` to recompute leaf hashes, pinpoint exact corrupted `(chunk_id, col_id)` pairs, and confirm that `ERASE` never breaks the raw Merkle root (because `ERASE` only mutates `live_mask`).
* **Done when:** Tests prove (1) `ERASE` leaves the raw Merkle root intact while hiding rows from `SELECT`, and (2) flipping a single bit in any raw column buffer is localized to the exact chunk and column by `VERIFY`.

### Phase 5: Quantum Decoherence & Chaos Engine (`The Abyss`)
* **Goal:** Connect the Accelerate-powered density-matrix simulator directly to live database fault injection and recovery.
* **Deliverables:**
  * `quantum_register.hpp`: $2^n \times 2^n$ complex density matrix $\rho$ ($n \in [6, 10]$) initialized to a pure state ($\text{Tr}(\rho^2) = 1$), evolving via Apple Accelerate `cblas_zgemm` (or `cblas_cgemm` with periodic $\text{Tr}(\rho) = 1$ trace renormalization to prevent single-precision drift).
  * `kraus_channels.hpp`: Parameterized depolarizing, amplitude-damping, and phase-damping Kraus channels ($\rho' = \sum_k E_k \rho E_k^\dagger$), plus purity $\gamma = \text{Tr}(\rho^2)$ and linear/von Neumann entropy readouts.
  * `fault_injector.hpp`: Couples decoherence rate ($1 - \gamma$) to bit-flip injection probability on random raw chunk words when `ABYSS STEP` runs, with an optional auto-quarantine mode that invokes `Descenders` to detect corrupted chunks and mask them out via `live_mask`.
* **Done when:** Stepping the Abyss drives purity down smoothly from `1.0` toward $1/2^n$, injects verifiable bit-flips proportional to decoherence, and triggers Descender detection + zero-copy quarantine without crashing active queries.

### Phase 6: Benchmarks & Telemetry
* **Goal:** Produce reproducible Apple Silicon performance numbers across every subsystem.
* **Deliverables:**
  * **SIMD vs. Scalar:** Filter + aggregation throughput in GB/s and rows/sec on 10M rows.
  * **Selectivity Crossover:** Dense NEON bitmask evaluation vs. `SelectionVector` compaction across 1%, 10%, 25%, 50%, and 90% selectivity.
  * **Erasure Latency:** Nanosecond-level latency of `ERASE` (`vbicq_u64` mask clear) vs. full column rewrite.
  * **Descender Throughput:** CRC32 vs. hardware SHA-256 Merkle verification bandwidth (GB/s).
  * **Abyss Scaling:** `cblas_zgemm` Kraus step latency across 6, 8, and 10 qubits on Apple Silicon AMX.
* **Done when:** A single `benchmarks/run_all.sh` script outputs a clean Markdown results table ready to paste into this README.

---

## Design Decisions & Constraints

* **128-Byte Cache Alignment:** Apple Silicon L1/L2 cache lines are 128 bytes (unlike x86's 64 bytes). All column vectors and visibility masks use `alignas(128)` to avoid false sharing and split cache-line loads.
* **CRC32 vs. SHA-256 Split:** CRC32 is linear and not cryptographically collision-resistant; it is strictly used for fast accidental bit-rot scrubbing, while hardware SHA-256 secures the Descender Merkle roots against tampering.
* **Fixed-Width First:** Keeping `GROUP BY` keys and columns fixed-width (`int64_t`, `double`, `uint32_t`) avoids premature string-arena complexity while maximizing NEON lane utilization.
