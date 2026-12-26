// A whole picture's light to screen bytes. The one costly step, a power for every colour, goes to the shared tensor math
// (Eigen for F32) in one call, instead of a std::pow for each. hdr_board.h's `encode` and `sample` are the same curve for one
// value; tests/display_curve_test.cpp compares the two.
#pragma once

#include "canonical_ops.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace studio::machines::hdr_display {

// v^exponent in place, for v in [0,1].
inline void raise(std::span<float> v, double exponent) {
    if (v.empty()) return;
    const std::uint64_t shape[]{v.size()}, bytes = v.size_bytes();
    const std::uint64_t in = nodus_tensor_create(NODUS_DTYPE_F32,1,shape), out = nodus_tensor_create(NODUS_DTYPE_F32,1,shape);
    const bool done = in && out && nodus_tensor_write(in,0,v.data(),bytes) == std::int64_t(bytes) &&
        nodus_tensor_scalar(std::int32_t(nodus::ops::CanonicalOp::POW),in,exponent,0,out) == NODUS_OK &&
        nodus_tensor_read(out,0,v.data(),bytes) == std::int64_t(bytes);
    if (in) nodus_tensor_destroy(in);
    if (out) nodus_tensor_destroy(out);
    if (!done) for (float& x : v) x = float(std::pow(double(x),exponent));
}
inline std::uint8_t byte_of(float shown) { return std::uint8_t(255.f*std::clamp(shown,0.f,1.f)+.5f); }

// sRGB bytes of display-linear light in [0,1].
inline void encode_all(std::span<const float> light, std::span<std::uint8_t> out) {
    std::vector<float> raised(light.begin(),light.end());
    raise(raised,1./2.4);
    for (std::size_t i = 0; i < light.size(); ++i)
        out[i] = byte_of(light[i] < .0031308f ? light[i]*12.92f : 1.055f*raised[i]-.055f);
}
// The filmic curve and then sRGB, of scene light at one scale.
inline void sample_all(std::span<const float> scene, double scale, std::span<std::uint8_t> out) {
    std::vector<float> light(scene.size());
    const float s = float(scale);
    for (std::size_t i = 0; i < scene.size(); ++i) {
        const float x = std::min(std::max(0.f,scene[i]*s),1e6f);   // the curve is at 1 long before
        light[i] = std::clamp((x*(2.51f*x+.03f))/(x*(2.43f*x+.59f)+.14f),0.f,1.f);
    }
    encode_all(light,out);
}

} // namespace studio::machines::hdr_display
