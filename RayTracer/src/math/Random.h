// Small, fast, deterministic random number generator (PCG32).
// Every pixel gets its own seeded stream, so renders are reproducible
// regardless of how tiles are distributed over threads.
#pragma once

#include <cstdint>

#include "Vec3.h"

namespace rt {

class Rng {
public:
    explicit Rng(uint64_t seed = 0x853c49e6748fea9bULL, uint64_t stream = 0xda3e39cb94b95bdbULL) {
        inc_ = (stream << 1u) | 1u;
        next();
        state_ += seed;
        next();
    }

    uint32_t next() {
        const uint64_t old = state_;
        state_ = old * 6364136223846793005ULL + inc_;
        const uint32_t xorshifted = static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u);
        const uint32_t rot = static_cast<uint32_t>(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
    }

    // Uniform double in [0, 1).
    double uniform() { return (next() >> 8) * (1.0 / 16777216.0); }

private:
    uint64_t state_ = 0;
    uint64_t inc_ = 0;
};

// Uniform point on the unit disk (concentric mapping keeps strata intact).
inline void sampleDisk(double u, double v, double& dx, double& dy) {
    const double a = 2 * u - 1, b = 2 * v - 1;
    if (a == 0 && b == 0) { dx = dy = 0; return; }
    double r, phi;
    if (std::fabs(a) > std::fabs(b)) { r = a; phi = (kPi / 4) * (b / a); }
    else { r = b; phi = (kPi / 2) - (kPi / 4) * (a / b); }
    dx = r * std::cos(phi);
    dy = r * std::sin(phi);
}

// Uniform direction on the unit sphere.
inline Vec3 sampleSphere(double u, double v) {
    const double z = 1 - 2 * u;
    const double r = std::sqrt(std::max(0.0, 1 - z * z));
    const double phi = 2 * kPi * v;
    return {r * std::cos(phi), r * std::sin(phi), z};
}

}  // namespace rt
