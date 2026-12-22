#pragma once
#include "house/render_package_archive.h"
#include <cassert>

namespace house_test {
inline studio::machines::RenderPackageArchive retained_render_fixture(const std::filesystem::path& home) {
    using namespace studio::machines;
    const auto source=home/"authored-render-fixture";
    std::filesystem::create_directories(source);
    for(const auto& asset:render_package_detail::assets) if(asset.required) {
        std::ofstream file(source/asset.name,std::ios::binary);
        file<<asset.name;
        assert(file);
    }
    {
        std::ofstream property(source/"studio-property.sdl.txt",std::ios::app);
        property<<"\ncurtain \"custom-curtain.f32\" 24 1 2 1 0\n";
        std::ofstream track(source/"custom-curtain.f32",std::ios::binary);
        track<<"exact authored track";
    }
    const auto retained=retain_render_package(source,home/"geometry-log");
    assert(verify_render_package(home/"geometry-log",retained.identity));
    // Removing old build names leaves the retained hardlinks (or copies).
    for(const auto& asset:render_package_detail::assets) if(asset.required)
        assert(std::filesystem::remove(source/asset.name));
    assert(std::filesystem::remove(source/"custom-curtain.f32"));
    assert(std::filesystem::remove(source));
    assert(std::filesystem::is_regular_file(retained.directory/"custom-curtain.f32"));
    assert(verify_render_package(home/"geometry-log",retained.identity));
    return retained;
}
}