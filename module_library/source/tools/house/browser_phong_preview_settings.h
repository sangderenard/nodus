#pragma once
#include "row_settings.h"
#include <algorithm>

namespace studio::machines {
inline constexpr const char* studio_browser_preview_prefix="studio-preview";
inline constexpr std::uint16_t studio_browser_preview_port=8769;
inline constexpr std::uint64_t studio_browser_preview_target=(std::uint64_t{1}<<63)+1;
inline constexpr std::uint64_t studio_browser_preview_program=0x535450524556ull;
inline constexpr std::uint64_t studio_browser_preview_card=10;
// The live and archival cards reserve 512 and 384 MiB in the placed 1 GiB library.
inline constexpr std::uint64_t studio_browser_preview_legacy_ram=120ull<<20;
inline constexpr std::uint64_t studio_browser_preview_ram=224ull<<20;
inline constexpr std::array<std::uint64_t,8> studio_browser_preview_legacy_limits{105ull<<20,4ull<<20,4ull<<20,256ull<<10,256ull<<10,256ull<<10,256ull<<10,2ull<<20};
inline constexpr std::array<std::uint64_t,8> studio_browser_preview_limits{206ull<<20,8ull<<20,4ull<<20,256ull<<10,256ull<<10,256ull<<10,256ull<<10,2ull<<20};
struct BrowserPreviewJoin {std::uint64_t request{},account{};std::array<char,64> identity{};};
struct BrowserLiveJoin {
    enum Mode : std::uint64_t { preview,live,live_from_presented };
    BrowserPreviewJoin join{};
    std::uint64_t mode{preview};
};
static_assert(sizeof(BrowserLiveJoin)==88);
struct BrowserPreviewGrant {
    std::uint64_t request{},account{};
    std::uint32_t port{},status{};
    std::array<std::uint8_t,128> control{},bulk{};
};
static_assert(sizeof(BrowserPreviewJoin)==80 && sizeof(BrowserPreviewGrant)==280);
struct BrowserPreviewHostSettings {
    std::string key_file,prefix,package;
    std::uint16_t port{};
    std::uint64_t target{},card{},program{};
    std::string archive;
    bool live_controls{};
    bool valid() const {
        return !prefix.empty() && prefix.size()<=64 && !package.empty() && port && card && program && (!live_controls||!archive.empty()) &&
            target>=(std::uint64_t{1}<<63) && target!=UINT64_MAX &&
            std::ranges::all_of(prefix,[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.';});
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};return valid() && house::open_settings(w,house::magic("BPH1"),live_controls?3:archive.empty()?1:2) && w(key_file)(prefix)(package)(port)(target)(card)(program).ok && (archive.empty()||w(archive).ok) && (!live_controls||w(live_controls).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};std::uint32_t magic{},version{};archive.clear();live_controls=false;
        return r(magic)(version).ok && magic==house::magic("BPH1") && (version>=1&&version<=3) &&
            r(key_file)(prefix)(package)(port)(target)(card)(program).ok && (version==1||r(archive).ok) && (version<3||r(live_controls).ok) && valid();
    }
};
}
