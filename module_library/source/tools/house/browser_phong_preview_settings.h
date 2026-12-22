#pragma once
#include "row_settings.h"
#include <algorithm>

namespace studio::machines {
inline constexpr const char* studio_browser_preview_prefix="studio-preview";
inline constexpr std::uint16_t studio_browser_preview_port=8769;
inline constexpr std::uint64_t studio_browser_preview_target=(std::uint64_t{1}<<63)+1;
inline constexpr std::uint64_t studio_browser_preview_program=0x535450524556ull;
inline constexpr std::uint64_t studio_browser_preview_card=10;
struct BrowserPreviewJoin {std::uint64_t request{},account{};};
struct BrowserPreviewGrant {
    std::uint64_t request{},account{};
    std::uint32_t port{},status{};
    std::array<std::uint8_t,128> control{},bulk{};
};
static_assert(sizeof(BrowserPreviewJoin)==16 && sizeof(BrowserPreviewGrant)==280);
struct BrowserPreviewHostSettings {
    std::string key_file,prefix,package;
    std::uint16_t port{};
    std::uint64_t target{},card{},program{};
    bool valid() const {
        return !prefix.empty() && prefix.size()<=64 && !package.empty() && port && card && program &&
            target>=(std::uint64_t{1}<<63) && target!=UINT64_MAX &&
            std::ranges::all_of(prefix,[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.';});
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};return valid() && house::open_settings(w,house::magic("BPH1"),1) && w(key_file)(prefix)(package)(port)(target)(card)(program).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};return house::open_settings(r,house::magic("BPH1"),1) && r(key_file)(prefix)(package)(port)(target)(card)(program).ok && valid();
    }
};
}
