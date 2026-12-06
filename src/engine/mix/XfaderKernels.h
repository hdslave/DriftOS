// The crossfader's sample loops (engine/mix/Xfader.h). Each has a scalar reference (`scalar::`) and a base::simd
// version (`vector::`: NEON on the unit, where the compiler keeps float loops scalar on its own), equal bit for bit
// (tests/unit/engine/test_xfader.cpp). Xfader::process calls the vector ones. Real-time safe, any n ≥ 0.
//
//   highPass   a group's high-pass over one track, in place: per channel
//              y = b0·x + b1·x1 + b2·x2 − a1·y1 − a2·y2 (summed in that order), |y| < 1e-20 → 0. The vector version
//              runs left and right as the two lanes of one F32x2
//   highPassPair  two tracks' high-passes over the same frames, each with its own coefficients and state: what two
//              highPass calls give. The vector version runs the four channels as the lanes of one F32x4, so the two
//              filters' sample-to-sample dependence is paid once
//   ramp       the group's gain: k += step, then l[i] *= k and r[i] *= k (k starts at `from`; one rounded add a frame)
#pragma once

namespace engine::mix::xfk
{
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
};
struct State // [0] left, [1] right
{
    float x1[2] {}, x2[2] {}, y1[2] {}, y2[2] {};
};

#define APP_XFK_DECLARE                                                                                               \
    void highPass(const Biquad& q, State& s, float* l, float* r, int n) noexcept;                                    \
    void highPassPair(const Biquad& qa, State& sa, float* la, float* ra, const Biquad& qb, State& sb, float* lb,     \
                      float* rb, int n) noexcept;                                                                    \
    void ramp(float from, float step, float* l, float* r, int n) noexcept;
namespace scalar
{
APP_XFK_DECLARE
} // namespace scalar
namespace vector
{
APP_XFK_DECLARE
} // namespace vector
#undef APP_XFK_DECLARE
} // namespace engine::mix::xfk
