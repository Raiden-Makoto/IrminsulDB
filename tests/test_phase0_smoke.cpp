#include <Accelerate/Accelerate.h>
#include <arm_acle.h>
#include <arm_neon.h>

#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Compile-time platform and instruction-set checks
static_assert(__cplusplus >= 202002L, "IrminsulDB requires C++20.");
#if !defined(__aarch64__)
#error "IrminsulDB requires AArch64 (arm64)."
#endif
#if !defined(__ARM_NEON)
#error "ARM64 NEON support is required."
#endif
#if !defined(__ARM_FEATURE_CRC32)
#error "ARMv8 CRC32 feature is required."
#endif
#if !defined(__ARM_FEATURE_SHA2)
#error "ARMv8 SHA-256 feature is required."
#endif

namespace {

bool check_alignment() {
    alignas(128) std::array<int64_t, 16> aligned_buf{};
    const auto addr = reinterpret_cast<std::uintptr_t>(aligned_buf.data());
    if (addr % 128 != 0) {
        std::fprintf(stderr, "FAIL: buffer address %#llx is not 128-byte aligned\n",
                     static_cast<unsigned long long>(addr));
        return false;
    }
    return true;
}

bool check_neon() {
    alignas(128) const int64_t lhs[2] = {10, 20};
    alignas(128) const int64_t rhs[2] = {5, 20};

    const int64x2_t vl = vld1q_s64(lhs);
    const int64x2_t vr = vld1q_s64(rhs);

    const uint64x2_t gt = vcgtq_s64(vl, vr);
    const uint64x2_t eq = vceqq_s64(vl, vr);

    const uint64_t all_ones = ~uint64_t{0};
    const uint64x2_t live = vdupq_n_u64(all_ones);
    const uint64x2_t anded = vandq_u64(live, gt);
    const uint64x2_t cleared = vbicq_u64(live, eq);

    alignas(128) uint64_t gt_out[2] = {};
    alignas(128) uint64_t eq_out[2] = {};
    alignas(128) uint64_t and_out[2] = {};
    alignas(128) uint64_t bic_out[2] = {};
    vst1q_u64(gt_out, gt);
    vst1q_u64(eq_out, eq);
    vst1q_u64(and_out, anded);
    vst1q_u64(bic_out, cleared);

    if (gt_out[0] != all_ones || gt_out[1] != 0 ||
        eq_out[0] != 0 || eq_out[1] != all_ones ||
        and_out[0] != all_ones || and_out[1] != 0 ||
        bic_out[0] != all_ones || bic_out[1] != 0) {
        std::fprintf(stderr, "FAIL: NEON predicate/bitmask outputs mismatch\n");
        return false;
    }
    return true;
}

uint32_t crc32c_hw(const uint8_t* data, std::size_t len) {
    uint32_t crc = ~uint32_t{0};
    std::size_t offset = 0;
    while (offset + sizeof(uint64_t) <= len) {
        uint64_t word = 0;
        std::memcpy(&word, data + offset, sizeof(word));
        crc = __crc32cd(crc, word);
        offset += sizeof(uint64_t);
    }
    while (offset < len) {
        crc = __crc32cb(crc, data[offset]);
        ++offset;
    }
    return ~crc;
}

bool check_crc32c() {
    constexpr std::array<uint8_t, 9> kCheckVec = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    constexpr uint32_t kExpectedCrc32c = 0xe3069283u;

    const uint32_t crc = crc32c_hw(kCheckVec.data(), kCheckVec.size());
    if (crc != kExpectedCrc32c) {
        std::fprintf(stderr, "FAIL: CRC32C(\"123456789\") = %#x, expected %#x\n",
                     crc, kExpectedCrc32c);
        return false;
    }

    auto flipped = kCheckVec;
    flipped[4] ^= 0x01u;
    const uint32_t flipped_crc = crc32c_hw(flipped.data(), flipped.size());
    if (flipped_crc == crc) {
        std::fprintf(stderr, "FAIL: CRC32C did not detect single-bit flip\n");
        return false;
    }
    return true;
}

bool check_sha256_hw() {
    static constexpr std::array<uint32_t, 64> kSha256K = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };

    const uint32_t init_abcd_arr[4] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au};
    const uint32_t init_efgh_arr[4] = {0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const uint32x4_t init_abcd = vld1q_u32(init_abcd_arr);
    const uint32x4_t init_efgh = vld1q_u32(init_efgh_arr);

    uint32x4_t state_abcd = init_abcd;
    uint32x4_t state_efgh = init_efgh;

    // Padded 64-byte block for the empty message "" in big-endian 32-bit word order.
    const uint32_t msg0_arr[4] = {0x80000000u, 0u, 0u, 0u};
    uint32x4_t m0 = vld1q_u32(msg0_arr);
    uint32x4_t m1 = vdupq_n_u32(0u);
    uint32x4_t m2 = vdupq_n_u32(0u);
    uint32x4_t m3 = vdupq_n_u32(0u);

    for (std::size_t round = 0; round < 64; round += 4) {
        const uint32x4_t wk = vaddq_u32(m0, vld1q_u32(&kSha256K[round]));
        const uint32x4_t prev_abcd = state_abcd;
        state_abcd = vsha256hq_u32(state_abcd, state_efgh, wk);
        state_efgh = vsha256h2q_u32(state_efgh, prev_abcd, wk);

        if (round + 16 < 64) {
            const uint32x4_t s0 = vsha256su0q_u32(m0, m1);
            const uint32x4_t m_next = vsha256su1q_u32(s0, m2, m3);
            m0 = m1;
            m1 = m2;
            m2 = m3;
            m3 = m_next;
        } else {
            m0 = m1;
            m1 = m2;
            m2 = m3;
        }
    }

    state_abcd = vaddq_u32(state_abcd, init_abcd);
    state_efgh = vaddq_u32(state_efgh, init_efgh);

    std::array<uint32_t, 8> digest{};
    vst1q_u32(&digest[0], state_abcd);
    vst1q_u32(&digest[4], state_efgh);

    constexpr std::array<uint32_t, 8> kExpectedEmptySha256 = {
        0xe3b0c442u, 0x98fc1c14u, 0x9afbf4c8u, 0x996fb924u,
        0x27ae41e4u, 0x649b934cu, 0xa495991bu, 0x7852b855u,
    };

    if (digest != kExpectedEmptySha256) {
        std::fprintf(stderr, "FAIL: SHA-256(\"\") mismatch\n");
        std::fprintf(stderr, "  got: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                     digest[0], digest[1], digest[2], digest[3],
                     digest[4], digest[5], digest[6], digest[7]);
        return false;
    }
    return true;
}

bool check_accelerate_blas() {
    // 1. cblas_zgemm: rho' = H * rho * H^dagger for rho = |0><0|
    const double inv_sqrt2 = 1.0 / std::sqrt(2.0);
    const std::array<std::complex<double>, 4> H = {
        std::complex<double>{inv_sqrt2, 0.0},
        std::complex<double>{inv_sqrt2, 0.0},
        std::complex<double>{inv_sqrt2, 0.0},
        std::complex<double>{-inv_sqrt2, 0.0},
    };
    const std::array<std::complex<double>, 4> rho = {
        std::complex<double>{1.0, 0.0},
        std::complex<double>{0.0, 0.0},
        std::complex<double>{0.0, 0.0},
        std::complex<double>{0.0, 0.0},
    };
    std::array<std::complex<double>, 4> tmp{};
    std::array<std::complex<double>, 4> rho_out{};
    std::array<std::complex<double>, 4> rho_sq{};

    const std::complex<double> alpha_z{1.0, 0.0};
    const std::complex<double> beta_z{0.0, 0.0};

    cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                2, 2, 2, &alpha_z, H.data(), 2, rho.data(), 2, &beta_z, tmp.data(), 2);
    cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasConjTrans,
                2, 2, 2, &alpha_z, tmp.data(), 2, H.data(), 2, &beta_z, rho_out.data(), 2);

    constexpr double kTolZ = 1e-12;
    for (std::size_t i = 0; i < 4; ++i) {
        if (std::abs(rho_out[i].real() - 0.5) > kTolZ || std::abs(rho_out[i].imag()) > kTolZ) {
            std::fprintf(stderr, "FAIL: cblas_zgemm rho_out[%zu] = (%g, %g), expected (0.5, 0)\n",
                         i, rho_out[i].real(), rho_out[i].imag());
            return false;
        }
    }

    const std::complex<double> trace = rho_out[0] + rho_out[3];
    if (std::abs(trace.real() - 1.0) > kTolZ || std::abs(trace.imag()) > kTolZ) {
        std::fprintf(stderr, "FAIL: Tr(rho') = (%g, %g), expected (1, 0)\n",
                     trace.real(), trace.imag());
        return false;
    }

    cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                2, 2, 2, &alpha_z, rho_out.data(), 2, rho_out.data(), 2, &beta_z, rho_sq.data(), 2);
    const std::complex<double> purity = rho_sq[0] + rho_sq[3];
    if (std::abs(purity.real() - 1.0) > kTolZ || std::abs(purity.imag()) > kTolZ) {
        std::fprintf(stderr, "FAIL: purity Tr(rho'^2) = (%g, %g), expected (1, 0)\n",
                     purity.real(), purity.imag());
        return false;
    }

    // 2. cblas_cgemm: 2x2 complex<float> identity multiplication
    const std::array<std::complex<float>, 4> A = {
        std::complex<float>{1.0f, 2.0f},
        std::complex<float>{-3.0f, 0.5f},
        std::complex<float>{4.0f, -1.0f},
        std::complex<float>{0.0f, 2.5f},
    };
    const std::array<std::complex<float>, 4> I = {
        std::complex<float>{1.0f, 0.0f},
        std::complex<float>{0.0f, 0.0f},
        std::complex<float>{0.0f, 0.0f},
        std::complex<float>{1.0f, 0.0f},
    };
    std::array<std::complex<float>, 4> C{};
    const std::complex<float> alpha_c{1.0f, 0.0f};
    const std::complex<float> beta_c{0.0f, 0.0f};

    cblas_cgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                2, 2, 2, &alpha_c, A.data(), 2, I.data(), 2, &beta_c, C.data(), 2);

    constexpr float kTolC = 1e-6f;
    for (std::size_t i = 0; i < 4; ++i) {
        if (std::abs(C[i].real() - A[i].real()) > kTolC ||
            std::abs(C[i].imag() - A[i].imag()) > kTolC) {
            std::fprintf(stderr, "FAIL: cblas_cgemm C[%zu] = (%g, %g), expected (%g, %g)\n",
                         i, C[i].real(), C[i].imag(), A[i].real(), A[i].imag());
            return false;
        }
    }

    return true;
}

}  // namespace

int main() {
    if (!check_alignment()) return EXIT_FAILURE;
    if (!check_neon()) return EXIT_FAILURE;
    if (!check_crc32c()) return EXIT_FAILURE;
    if (!check_sha256_hw()) return EXIT_FAILURE;
    if (!check_accelerate_blas()) return EXIT_FAILURE;

    std::printf("PASS: Phase 0 smoke checks (align128, NEON, CRC32C, SHA-256, Accelerate BLAS)\n");
    return EXIT_SUCCESS;
}
