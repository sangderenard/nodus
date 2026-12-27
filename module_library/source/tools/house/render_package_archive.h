#pragma once
// A render exposure references an immutable, retained set of authored files.
// Hashing and retention happen at lay time, before the existing file rows read.
#include "nodus_link.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iomanip>
#include <set>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio::machines {
struct RenderPackageArchive {
    std::filesystem::path directory;
    std::string identity;
};
namespace render_package_detail {
struct RenderAsset { const char* name; bool required; };
inline constexpr RenderAsset assets[]{
    {"studio-property.sdl.txt",true},{"geometry.f32",true},
    {"pbr.f32",true},{"phong.f32",true},{"enamel.f32",true},{"texstack.f32",true},
    {"inventory-materials.txt",true},{"material-library.txt",false},{"material-assignments.bin",false},
    {"studio.vert.glsl",true},{"studio.frag.glsl",true},
    {"camera-optics.txt",false},{"studio-camera-dof.vert.glsl",false},{"studio-camera-dof.frag.glsl",false},
    // The live shaders the Phong panel's SHADER switch draws with (spectral-analyzer live_*.glsl); a package may have none.
    {"live_base.vert.glsl",false},{"live_base.frag.glsl",false},{"live_cel.frag.glsl",false},{"live_cel_ink.frag.glsl",false},
    {"live_fullscreen.vert.glsl",false},{"live_lamps.frag.glsl",false},{"live_screen.vert.glsl",false},
    {"live_screen_copy.frag.glsl",false},{"live_screen_linear.frag.glsl",false},{"live_screen_layers.frag.glsl",false},
    {"map-screen.bmp",false},{"map-player.bmp",false},{"blueprint-projection.bmp",false},
    // Exact native geometry filter inputs for later arbitrary archived views.
    {"blueprint-geometry-bounds.f64",false},{"blueprint-geometry-layout.f64",false},
    {"blueprint-geometry-occluders.f64",false},{"blueprint-geometry-group-members.f64",false},
    {"blueprint-geometry-groups.txt",false},{"blueprint-geometry-excluded-labels.txt",false},
    {"blueprint-geometry-rooms.txt",false}
};
inline std::string hex(const std::array<std::uint8_t,32>& digest) {
    std::string value;
    value.reserve(64);
    constexpr char digit[]="0123456789abcdef";
    for(auto byte:digest) { value.push_back(digit[byte>>4]); value.push_back(digit[byte&15]); }
    return value;
}
inline std::optional<std::string> file_digest(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary);
    if(!file)return {};
    std::array<std::uint8_t,64*1024> block;
    std::array<std::uint8_t,32> digest{};
#if defined(_WIN32)
    static const auto provider=nodus::link::detail::provider(BCRYPT_SHA256_ALGORITHM,false);
    BCRYPT_HASH_HANDLE hash{};
    if(!BCRYPT_SUCCESS(BCryptCreateHash(provider,&hash,nullptr,0,nullptr,0,0)))return {};
    struct Owner { BCRYPT_HASH_HANDLE hash; ~Owner(){BCryptDestroyHash(hash);} } owner{hash};
    const auto update=[&](std::size_t n){return BCRYPT_SUCCESS(BCryptHashData(hash,block.data(),ULONG(n),0));};
    const auto finish=[&](){return BCRYPT_SUCCESS(BCryptFinishHash(hash,digest.data(),ULONG(digest.size()),0));};
#else
    const auto hash=EVP_MD_CTX_new();
    if(!hash)return {};
    struct Owner { EVP_MD_CTX* hash; ~Owner(){EVP_MD_CTX_free(hash);} } owner{hash};
    if(EVP_DigestInit_ex(hash,EVP_sha256(),nullptr)!=1)return {};
    const auto update=[&](std::size_t n){return EVP_DigestUpdate(hash,block.data(),n)==1;};
    const auto finish=[&](){unsigned n{};return EVP_DigestFinal_ex(hash,digest.data(),&n)==1 && n==digest.size();};
#endif
    while(file.read(reinterpret_cast<char*>(block.data()),block.size()) || file.gcount()) {
        if(!update(std::size_t(file.gcount())))return {};
    }
    if(!file.eof() || file.bad() || !finish())return {};
    return hex(digest);
}
inline bool same_file(const std::filesystem::path& path,std::uintmax_t size,const std::string& digest) {
    std::error_code error;
    return std::filesystem::file_size(path,error)==size && !error && file_digest(path)==digest;
}
struct AssetRecord { std::string name,digest; std::uintmax_t size{}; };
inline std::optional<std::vector<AssetRecord>> records(const std::filesystem::path& folder) {
    std::vector<AssetRecord> result;
    std::set<std::string> names;
    const auto add=[&](const std::string& name,bool required) {
        if(names.contains(name))return true;
        const auto path=folder/name;
        std::error_code error;
        const bool present=std::filesystem::is_regular_file(path,error);
        if(!present)return !required && (!error || error==std::errc::no_such_file_or_directory);
        const auto size=std::filesystem::file_size(path,error);
        const auto digest=file_digest(path);
        if(error || !digest)return false;
        result.push_back({name,*digest,size});
        names.insert(name);
        return true;
    };
    for(const auto& asset:assets)if(!add(asset.name,asset.required))return {};
    // Studio's property parser references authored curtain pose products by
    // filename. Retain the exact referenced products, including custom names,
    // rather than assuming a fixed number of curtain tracks.
    std::ifstream property(folder/"studio-property.sdl.txt");
    if(!property)return {};
    std::set<std::string> tracks;
    for(std::string line;std::getline(property,line);) {
        const auto first=line.find_first_not_of(" \t");
        if(first==std::string::npos || line.size()<=first+7 || line.compare(first,7,"curtain")!=0 ||
           (line[first+7]!=' ' && line[first+7]!='\t'))continue;
        std::istringstream row(line);
        std::string key,name;
        if(!(row>>key>>std::quoted(name)) || name.empty() || std::filesystem::path(name)!=std::filesystem::path(name).filename())return {};
        tracks.insert(name);
    }
    if(!property.eof() || property.bad())return {};
    for(const auto& name:tracks)if(!add(name,true))return {};
    return result;
}inline std::string manifest(const std::vector<AssetRecord>& records) {
    std::ostringstream out;
    out<<"studio-render-package 1\n";
    for(const auto& asset:records)out<<asset.name<<' '<<asset.size<<' '<<asset.digest<<'\n';
    return out.str();
}
inline std::string identity(const std::string& manifest) {
    return hex(nodus::link::sha256(manifest.data(),manifest.size()));
}
inline bool retain_file(const std::filesystem::path& source,const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::create_hard_link(source,target,error);
    if(!error)return true;
    // Different filesystems need the same immutable bytes, not a symlink to
    // an old build path that can disappear.
    error.clear();
    return std::filesystem::copy_file(source,target,std::filesystem::copy_options::none,error) && !error;
}
}
inline std::optional<RenderPackageArchive> verify_render_package(const std::filesystem::path& log,const std::string& identity) {
    using namespace render_package_detail;
    if(identity.size()!=64 || !std::ranges::all_of(identity,[](char c){return (c>='0' && c<='9') || (c>='a' && c<='f');}))return {};
    const auto directory=log/"packages"/identity;
    const auto actual=records(directory);
    if(!actual)return {};
    const auto canonical=manifest(*actual);
    if(render_package_detail::identity(canonical)!=identity)return {};
    std::ifstream stored(directory/"render-package.manifest",std::ios::binary);
    if(!stored || std::string((std::istreambuf_iterator<char>(stored)),{})!=canonical)return {};
    return RenderPackageArchive{directory,identity};
}
inline RenderPackageArchive retain_render_package(const std::filesystem::path& source,const std::filesystem::path& log) {
    using namespace render_package_detail;
    const auto current=records(source);
    if(!current)throw std::runtime_error("Cannot read authored render package");
    const auto canonical=manifest(*current);
    const auto id=identity(canonical);
    const auto objects=log/"assets", packages=log/"packages", destination=packages/id;
    std::filesystem::create_directories(objects);
    std::filesystem::create_directories(packages);
    if(std::filesystem::exists(destination)) {
        if(auto verified=verify_render_package(log,id))return *verified;
        throw std::runtime_error("Retained render package content no longer matches its identity");
    }
    std::random_device random;
    const auto stage=packages/(id+".part-"+std::to_string(random()));
    if(!std::filesystem::create_directory(stage))throw std::runtime_error("Cannot create render package archive stage");
    try {
        for(const auto& asset:*current) {
            const auto blob=objects/asset.digest;
            if(!std::filesystem::exists(blob) && !retain_file(source/asset.name,blob) && !std::filesystem::exists(blob))
                throw std::runtime_error("Cannot retain authored render asset "+asset.name);
            if(!same_file(blob,asset.size,asset.digest))
                throw std::runtime_error("Retained render asset bytes changed "+asset.name);
            if(!retain_file(blob,stage/asset.name))
                throw std::runtime_error("Cannot retain render asset reference "+asset.name);
        }
        std::ofstream file(stage/"render-package.manifest",std::ios::binary);
        file.write(canonical.data(),std::streamsize(canonical.size()));
        file.close();
        if(!file)throw std::runtime_error("Cannot write render package manifest");
        std::error_code error;
        std::filesystem::rename(stage,destination,error);
        if(error)throw std::runtime_error("Cannot publish retained render package");
    } catch(...) {
        // The stage directory was exclusively created above; only known
        // asset names and this manifest can have been created within it.
        std::error_code ignored;
        for(const auto& asset:*current)std::filesystem::remove(stage/asset.name,ignored);
        std::filesystem::remove(stage/"render-package.manifest",ignored);
        std::filesystem::remove(stage,ignored);
        if(auto verified=verify_render_package(log,id))return *verified;
        throw;
    }
    return {destination,id};
}
}
