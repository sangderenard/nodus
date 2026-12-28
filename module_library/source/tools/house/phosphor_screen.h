#pragma once
// A cathode-ray screen's phosphor on the GPU: where the beam landed, sample by sample, becomes light that dies away.
//
// The laws are the tube's (engine_toy crt_screen.py): Turing writes them as GLSL functions and the row's settings carry that
// text. Each landing is drawn as the sweep from the landing before it, its energy adding up over the texels its spot reaches;
// once a packet the phosphor of every texel takes what fell on it, glows and ages; and the light goes out as a picture, as bright
// as its brightest part allows, the way the scope's own page shows it (crt_scope_web/scope_core.js).
#include "row_settings.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {
// Pins: 0-7 the landings, one packet of f64 [samples] each in the order of `landing`; 8 the picture (pixel_frame.h).
struct PhosphorScreenSettings {
    static constexpr int landings = 8, picture_pin = landings;
    static constexpr const char* landing[landings]{"screen_x", "screen_y", "sigma_x", "sigma_y", "stretch_x", "stretch_y",
                                                   "cos_incidence", "deposited_energy"};
    double sample_s{1. / 48000.};    // the beam's sample
    double span{.146};               // metres the texels cover, a side
    std::int32_t texels{512};        // a side
    std::int32_t frames{1};          // packets to a picture, at least
    double exposure{1.};
    double sweep_limit{.073};        // a longer jump between two samples is a spot, not a sweep
    std::int32_t graticule{1};       // 1: the glass's ruled divisions, faintly lit
    std::int32_t round{1};           // 1: the coat is the round face
    std::string functions;           // the laws, as Turing wrote them
    std::string texel_call, phosphor_call;                      // how the shader calls them, by their columns' names
    std::vector<std::pair<std::string, double>> parameters;     // the tube's columns that the shader is given
    std::vector<std::uint32_t> tensor_shader;                   // optional SPIR-V for the fitted screen's tensor job

    bool valid() const {
        return sample_s > 0. && span > 0. && texels >= 16 && texels <= 4096 && frames >= 1 && exposure > 0. && std::isfinite(exposure) &&
               !functions.empty() && !texel_call.empty() && !phosphor_call.empty() && parameters.size() <= 64;
    }
    template <class A> A& pass(A& a) {
        a(sample_s)(span)(texels)(frames)(exposure)(sweep_limit)(graticule)(round)(functions)(texel_call)(phosphor_call);
        auto count = std::uint32_t(parameters.size());
        a(count);
        if (count > 64) { a.ok = false; return a; }
        parameters.resize(count);
        for (auto& [name, value] : parameters) a(name)(value);
        return a;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        auto copy = *this;
        const auto version = tensor_shader.empty() ? 1u : 2u;
        return house::open_settings(w, house::magic("HPHO"), version) && copy.pass(w).ok &&
               (version == 1 || w(tensor_shader).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        tensor_shader.clear();
        return r(tag)(version).ok && tag == house::magic("HPHO") && (version == 1 || version == 2) &&
               pass(r).ok && (version == 1 || (r(tensor_shader).ok && !tensor_shader.empty())) && valid();
    }
};
ITool* make_phosphor_screen();
}  // namespace studio::machines
