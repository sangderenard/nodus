// The whole-picture curve (house/display_curve.h) against the curve for one value (house/hdr_board.h): no byte more than
// 1 of 255 apart, few apart at all, and faster on a monitor's picture.
#include "house/hdr_board.h"
#include "house/display_curve.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace studio::machines;
template<class F> double best_ms(F f) {
    double b = 1e30;
    for (int i = 0; i < 12; ++i) {
        const auto t = std::chrono::steady_clock::now();
        f();
        b = std::min(b,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count());
    }
    return b;
}
int main() {
    int failures = 0;
    std::vector<float> all;
    for (std::uint32_t w = 0x38000000u; w < 0x42000000u; w += 64) { float v; std::memcpy(&v,&w,4); all.push_back(v); }
    for (float v : {0.f,-1.f,1e9f,1e30f,.0031308f,1.f}) all.push_back(v);
    std::vector<std::uint8_t> got(all.size());
    const auto compare = [&](const char* name, auto&& one) {
        std::size_t apart = 0; int most = 0;
        for (std::size_t i = 0; i < all.size(); ++i) { const int d = std::abs(int(one(all[i]))-int(got[i])); apart += d != 0; most = std::max(most,d); }
        const bool ok = most <= 1 && apart*10000 < all.size();
        std::printf("%s: %zu of %zu bytes apart, at most by %d%s\n",name,apart,all.size(),most,ok ? "" : "  FAIL");
        failures += !ok;
    };
    for (double scale : {1.,.37}) { hdr_display::sample_all(all,scale,got); compare("scene to screen",[&](float v) { return hdr_display::sample(v,scale); }); }
    std::vector<float> light(all);
    for (float& v : light) v = std::clamp(v,0.f,1.f);
    hdr_display::encode_all(light,got);
    compare("light to screen",[](float v) { return hdr_display::encode(std::clamp(v,0.f,1.f)); });
    std::vector<float> gamma(light);
    hdr_display::raise(gamma,1./2.2);
    for (std::size_t i = 0; i < gamma.size(); ++i) got[i] = hdr_display::byte_of(gamma[i]);
    compare("a still's gamma",[](float v) { return std::uint8_t(std::lround(255.*std::pow(std::clamp(double(v),0.,1.),1./2.2))); });
    std::vector<float> picture(hdr_monitor_width*hdr_monitor_height*3);
    for (std::size_t i = 0; i < picture.size(); ++i) picture[i] = float((i*7919)%100003)/40000.f;
    std::vector<std::uint8_t> a(picture.size()), b(picture.size());
    const double one = best_ms([&] { for (std::size_t i = 0; i < a.size(); ++i) a[i] = hdr_display::sample(picture[i],.8); });
    const double whole = best_ms([&] { hdr_display::sample_all(picture,.8,b); });
    std::printf("a monitor's picture: %.2f ms one by one, %.2f ms whole\n%d failures\n",one,whole,failures);
    return failures != 0;
}
