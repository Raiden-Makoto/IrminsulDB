# IrminsulDB

**IrminsulDB** is a hybrid quantum-classical columnar database engine written in **C++20** for **Apple Silicon (`arm64`)**, inspired by the cosmology of *Genshin Impact*.

It stores data inside a **Chunked Columnar B+ Tree**—combining $O(\log N)$ key lookups and Zone Map pruning with full-bandwidth, cache-aligned **ARM64 NEON SIMD** vectorized execution—paired with an Apple Accelerate-backed quantum decoherence fault-injection engine and a hardware-accelerated out-of-band Merkle B+ Tree verifier.

---

## Architecture Overview

Every lore concept maps directly to a concrete database systems primitive:

| Lore Concept | Systems Component | Implementation Details |
| :--- | :--- | :--- |
| **Irminsul** | Chunked Columnar B+ Tree | Internal nodes route by `entity_id` separator keys and store per-column **Zone Maps** (`[min, max]` bounds). Each leaf node holds one `alignas(128)` columnar `DataChunk` (up to **2,048 rows**), linked horizontally via `next_leaf` pointers. |
| **Ley Lines** | Push-Based Vectorized Engine | Push-based operator pipelines accelerated with explicit **128-bit ARM64 NEON SIMD** intrinsics (`<arm_neon.h>`), streaming directly across contiguous leaf buffers. |
| **Memory Erasure** | Zero-Copy Visibility Masking | 256-byte persistent bitmask (`uint64_t live_mask[32]`) per leaf chunk cleared via NEON `vbicq_u64` (no B+ tree node underflow or merging), paired with transient `SelectionVector` (`uint16_t[2048]`) indirection for selective operators. |
| **The Abyss** | Quantum Decoherence & Fault Engine | 6–10 qubit density-matrix simulator powered by Apple's **Accelerate** BLAS (`cblas_zgemm` / `cblas_cgemm`). Kraus channel entropy spikes govern bit-flip injection into live leaf memory pages. |
| **Descenders** | Out-of-Band Merkle B+ Tree | Two-tier hardware integrity layer mirroring the B+ tree topology outside execution state: ARMv8 **CRC32** (`__crc32cd`) for fast leaf scrubbing and hardware **SHA-256** (`vsha256hq_u32`) Merkle hashes to pinpoint silent corruption or tampering. |

---

## Storage Model: Chunked Columnar B+ Tree

Traditional row-oriented B+ trees interleave columns inside leaf pages, destroying SIMD memory locality. IrminsulDB avoids this tradeoff by elevating the B+ tree leaf unit to an entire columnar chunk:

* **Internal Nodes:** Fixed fanout (e.g., $B = 64$), storing sorted `entity_id` separator keys, child pointers, and per-column `[min, max]` Zone Maps across each child subtree.
* **Leaf Nodes (`ColumnarLeaf`):** Stores up to `2,048` rows sorted by `entity_id` in separate `alignas(128)` contiguous column arrays, a 256-byte `live_mask`, an active physical row `count`, and a `next_leaf` pointer.
* **Access Paths:**
  * **Analytical scans (`GROUP BY`, broad `WHERE`):** Jump to the leftmost qualifying leaf (pruning irrelevant subtrees via Zone Maps) and stream sequentially along `next_leaf` at full NEON memory bandwidth.
  * **Point lookups & targeted `ERASE`:** Descend internal nodes in $O(\log_B(N / 2048))$ hops (2–3 hops for 10M rows), binary-search `entity_id` within the single leaf, and clear the row's visibility bit in nanoseconds.
  * **Inserts & Bulk Load:** Live `INSERT` splits full leaves (`1,024 / 1,024`) and propagates separator keys and Zone Maps upward; bulk loading constructs packed `2,048`-row leaves bottom-up in $O(N)$ time.

---

## Supported SQL Dialect

IrminsulDB uses a zero-dependency, hand-written **lexer → recursive-descent parser → binder → push pipeline planner** supporting a focused analytical subset plus erasure, audit, and chaos commands:

```sql
-- Insert new world records (triggers leaf split when a chunk exceeds 2,048 rows)
INSERT INTO world_records VALUES (42, 3, 9500, 88.5);

-- Vectorized filter and projection (uses B+ tree routing / Zone Map pruning)
SELECT entity_id, region_id, power_level
FROM world_records
WHERE power_level >= 5000 AND region_id = 3;

-- Vectorized hash aggregation (pipeline breaker)
SELECT region_id, COUNT(*), SUM(power_level), AVG(power_level)
FROM world_records
WHERE power_level > 1000
GROUP BY region_id;

-- Zero-copy memory erasure (O(log N) tree descent for key predicates; mutates live_mask only)
ERASE FROM world_records
WHERE entity_id = 42;

-- Out-of-band Descender Merkle B+ Tree audit (distinguishes ERASE from Abyss bit-rot)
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
│   │   ├── schema.hpp            # Column types (INT64, DOUBLE, UINT32 dict IDs) & Table catalog
│   │   ├── data_chunk.hpp        # 128B-aligned 2,048-row columnar payload, live_mask, SelectionVector
│   │   ├── zone_map.hpp          # Per-column [min, max] statistics & predicate pruning helpers
│   │   ├── bplus_tree.hpp        # Chunked Columnar B+ Tree (internal routing, leaf splits, bulk load)
│   │   └── table.hpp             # Table wrapper over B+ tree & synthetic world-record generator
│   ├── execution/
│   │   ├── simd_kernels.hpp      # ARM64 NEON predicates, bitmask ops, compaction
│   │   ├── operator.hpp          # Push-based PhysicalOperator & Pipeline interfaces
│   │   ├── hash_agg.hpp          # Flat open-addressed vectorized hash table for GROUP BY
│   │   └── pipeline_exec.hpp     # IndexScan, ZoneMapLeafScan, SimdFilter, ProjectionSink, MaskEraseSink
│   ├── sql/
│   │   ├── lexer.hpp             # Tokenizer for SELECT/INSERT/WHERE/GROUP BY/ERASE/VERIFY/ABYSS
│   │   ├── ast.hpp               # std::variant AST nodes
│   │   ├── parser.hpp            # Recursive-descent parser
│   │   ├── binder.hpp            # Resolves column names -> uint32_t indices & validates types
│   │   └── planner.hpp           # Deterministic AST -> index/scan push-pipeline lowering
│   ├── integrity/
│   │   ├── crc32_hw.hpp          # ARMv8 __crc32cd fast leaf scrubber
│   │   └── merkle_tree.hpp       # Out-of-band ARMv8 SHA-256 Merkle B+ Tree (Descender witness)
│   └── abyss/
│       ├── quantum_register.hpp  # Density-matrix state (6–10 qubits) via Accelerate BLAS
│       ├── kraus_channels.hpp    # Depolarizing, amplitude damping, phase damping operators
│       └── fault_injector.hpp    # Maps purity/entropy drift -> leaf buffer bit-flip rates
├── src/                          # Corresponding .cpp implementations & CLI entrypoint
├── tests/                        # Unit & integration tests per phase
└── benchmarks/                   # Throughput (GB/s), SIMD speedup, B+ tree pruning, erase latency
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

### Phase 1: Chunked Columnar B+ Tree & Zone Maps (`Irminsul`)
* **Goal:** Build the cache-aligned columnar leaf storage, Zone Maps, and B+ tree index structure.
* **Deliverables:**
  * `schema.hpp` & `data_chunk.hpp`: Fixed-width types (`INT64`, `DOUBLE`, `UINT32`), `CHUNK_CAPACITY = 2048`, `alignas(128)` contiguous column buffers, persistent `uint64_t live_mask[32]` (256 bytes = 2 Apple Silicon cache lines), and transient `SelectionVector` (`uint16_t indices[2048]`).
  * `zone_map.hpp`: Per-column `[min, max]` structs updated on insert/split with predicate overlap checks (`may_match`).
  * `bplus_tree.hpp` & `table.hpp`: Chunked Columnar B+ Tree supporting:
    1. Bottom-up $O(N)$ **bulk loading** into 100%-packed 2,048-row leaves.
    2. Live **`insert()`** with sorted leaf placement, `1,024 / 1,024` leaf splitting, internal node splitting, and Zone Map propagation.
    3. Point lookup (`find_key`), range traversal (`scan_range`), and Zone Map-pruned leaf iteration (`scan_pruned`).
* **Done when:** Unit tests verify 128-byte buffer alignment, sorted key invariants across multi-level splits (100k+ random inserts), leaf sibling chain integrity, and accurate Zone Map subtree pruning.

### Phase 2: ARM64 NEON Kernels & Push Execution (`Ley Lines`)
* **Goal:** Implement vectorized operators and push-based pipelines running over B+ tree leaves without any SQL parser yet.
* **Deliverables:**
  * `simd_kernels.hpp`: Explicit NEON kernels (`vld1q_s64`, `vcgtq_s64`, `vceqq_s64`, `vandq_u64`, `vbicq_u64`) evaluating predicates directly into a 256-byte bitmask (respecting each leaf's actual `count <= 2048`), plus selectivity-aware compaction into a `SelectionVector` below a configurable threshold (e.g., 25%).
  * `operator.hpp` & `pipeline_exec.hpp`: Push interface (`Consume(DataChunk&, const BitMask&)`), `IndexScan` (B+ tree descent for `entity_id` predicates), `ZoneMapLeafScan` (pruned `next_leaf` traversal), `SimdFilter`, `ProjectionSink`, and `MaskEraseSink`.
  * `hash_agg.hpp`: Pipeline-breaking `HashAggSink` + `HashAggSource` using a flat power-of-two open-addressed hash table supporting `COUNT`, `SUM`, `MIN`, `MAX`, and `AVG` over fixed-width `GROUP BY` keys.
* **Done when:** Programmatic C++ tests execute key-routed `SELECT/WHERE`, pruned full-table `GROUP BY`, and $O(\log N)$ `ERASE` pipelines over 1M rows and match a scalar reference implementation bit-for-bit.

### Phase 3: Minimal SQL Frontend & Interactive CLI
* **Goal:** Wire the engine to a clean SQL interface with zero external parser dependencies.
* **Deliverables:**
  * `lexer.hpp` & `parser.hpp`: ~350–450 lines of hand-written C++20 recursive-descent parsing for `SELECT`, `INSERT INTO ... VALUES (...)`, `WHERE` (`=`, `!=`, `<`, `<=`, `>`, `>=`, `AND`, `OR`), `GROUP BY`, `ERASE FROM ... WHERE ...`, `VERIFY <table>`, and `ABYSS STEP <n>`.
  * `binder.hpp` & `planner.hpp`: Resolves column identifiers to integer offsets, detects when a `WHERE` predicate can use `IndexScan` (`entity_id` equality/range) vs. `ZoneMapLeafScan`, and lowers the bound AST straight into push pipelines.
  * `src/main.cpp`: Interactive `irminsul_cli` REPL with tabular output, query plan summary (e.g., leaves scanned vs. leaves pruned), and execution timing (microseconds / GB/s).
* **Done when:** All sample queries in the "Supported SQL Dialect" section run end-to-end in the REPL, and invalid syntax/columns produce clear errors with token positions.

### Phase 4: Out-of-Band Merkle B+ Tree Verification (`Descenders`)
* **Goal:** Build hardware-accelerated corruption detection mirroring the B+ tree hierarchy, distinguishing legitimate `ERASE` / `INSERT` operations from silent memory tampering or bit-rot.
* **Deliverables:**
  * `crc32_hw.hpp`: ARMv8 `__crc32cd` checksum per columnar buffer for ultra-fast hot-path scrubbing.
  * `merkle_tree.hpp`: Out-of-band **Merkle B+ Tree** using hardware ARMv8 SHA-256 (`vsha256hq_u32` / `vsha256h2q_u32` / `vsha256su0q_u32` / `vsha256su1q_u32`). Each leaf hash commits to the leaf's raw columnar buffers (`0..count-1`); internal witness nodes hash their children's digests up to a single root digest. Legitimate `INSERT` splits update the witness path; `ERASE` leaves the raw Merkle root untouched.
  * Wire `VERIFY <table>` to walk mismatched Merkle branches, pinpoint exact corrupted `(leaf_id, col_id)` pairs, and verify that erased records remain cryptographically intact in raw storage.
* **Done when:** Tests prove (1) `ERASE` keeps the raw Merkle root identical while hiding rows from `SELECT`, (2) `INSERT` + leaf splits cleanly update the Merkle root, and (3) flipping a single bit in any leaf column is localized to the exact `(leaf_id, col_id)` by `VERIFY`.

### Phase 5: Quantum Decoherence & Chaos Engine (`The Abyss`)
* **Goal:** Connect the Accelerate-powered density-matrix simulator directly to live B+ tree fault injection and quarantine.
* **Deliverables:**
  * `quantum_register.hpp`: $2^n \times 2^n$ complex density matrix $\rho$ ($n \in [6, 10]$) initialized to a pure state ($\text{Tr}(\rho^2) = 1$), evolving via Apple Accelerate `cblas_zgemm` (or `cblas_cgemm` with periodic $\text{Tr}(\rho) = 1$ trace renormalization).
  * `kraus_channels.hpp`: Parameterized depolarizing, amplitude-damping, and phase-damping Kraus channels ($\rho' = \sum_k E_k \rho E_k^\dagger$), plus purity $\gamma = \text{Tr}(\rho^2)$ and linear/von Neumann entropy readouts.
  * `fault_injector.hpp`: Couples decoherence ($1 - \gamma$) to bit-flip injection probability targeting random live B+ tree leaf buffers (bypassing the normal write path) when `ABYSS STEP` runs, with an optional auto-quarantine mode that invokes `Descenders` to isolate corrupted leaves and mask out affected rows via `live_mask`.
* **Done when:** Stepping the Abyss drives purity smoothly from `1.0` toward $1/2^n$, injects verifiable bit-flips proportional to decoherence, and triggers Descender branch localization + zero-copy quarantine without crashing active queries.

### Phase 6: Benchmarks & Telemetry
* **Goal:** Produce reproducible Apple Silicon performance numbers across every subsystem.
* **Deliverables:**
  * **SIMD vs. Scalar:** Filter + aggregation throughput in GB/s and rows/sec across 10M bulk-loaded rows.
  * **B+ Tree & Zone Map Impact:** Latency of `IndexScan` point `ERASE`/`SELECT` vs. full scan, and speedup from Zone Map subtree pruning on selective range queries.
  * **Selectivity Crossover:** Dense NEON bitmask evaluation vs. `SelectionVector` compaction across 1%, 10%, 25%, 50%, and 90% selectivity.
  * **Erasure Latency:** Nanosecond latency of `ERASE` (`vbicq_u64` mask clear) vs. full column rewrite.
  * **Descender Throughput:** CRC32 vs. hardware SHA-256 Merkle B+ Tree verification bandwidth (GB/s).
  * **Abyss Scaling:** `cblas_zgemm` Kraus step latency across 6, 8, and 10 qubits on Apple Silicon AMX.
* **Done when:** A single `benchmarks/run_all.sh` script outputs a clean Markdown results table ready to paste into this README.

---

## Design Decisions & Constraints

* **128-Byte Cache Alignment:** Apple Silicon L1/L2 cache lines are 128 bytes (unlike x86's 64 bytes). All leaf column vectors and visibility masks use `alignas(128)` to avoid false sharing and split cache-line loads.
* **Logical Masking Eliminates B+ Tree Underflow:** Because `ERASE` mutates only the 256-byte `live_mask`, the B+ tree never merges or rebalances underflowing leaves, keeping the implementation lean and preserving raw records for Descender audits.
* **Tail Masking on Split Leaves:** Leaves created via live `INSERT` splits hold between `1,024` and `2,048` physical rows (`count <= 2048`). Unused tail slots beyond `count` remain zeroed in `live_mask` so NEON kernels can safely execute branchless 128-bit vector loads across the full buffer without out-of-bounds reads or scalar tail loops.
* **CRC32 vs. SHA-256 Split:** CRC32 is linear and not cryptographically collision-resistant; it is used strictly for fast accidental bit-rot scrubbing, while hardware SHA-256 secures the Descender Merkle B+ Tree roots against tampering.
