#pragma once
// Rolling retention for an archive directory owned by one writer row.
//
// The writer that creates entries (VCR takes, geometry stream segments) is the
// only one that rolls them. Entries are the writer's own subdirectories named
// by its prefix. The oldest complete entries go first until the directory is
// within its byte cap. The entry the writer is using is never removed, nor is
// any entry still holding a ".part" file (a writer or encoder is still
// producing it). Other subdirectories (packages, assets) are not entries.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace studio::machines {

inline constexpr std::uint64_t archive_mebibyte=1024ull*1024ull;

inline void roll_archive(const std::filesystem::path& directory,std::string_view prefix,
                         std::uint64_t cap_bytes,const std::filesystem::path& in_use) {
    if(!cap_bytes || directory.empty())return;
    struct Entry {
        std::filesystem::path path;
        std::filesystem::file_time_type written;
        std::uint64_t bytes{};
    };
    std::vector<Entry> entries;
    std::uint64_t total{};
    std::error_code error;
    for(std::filesystem::directory_iterator it(directory,error),end;!error && it!=end;it.increment(error)) {
        std::error_code kind;
        if(!it->is_directory(kind) || kind)continue;
        const auto name=it->path().filename().string();
        if(!name.starts_with(prefix))continue;
        Entry entry{it->path(),{},0};
        bool producing=false,measured=true;
        std::error_code walk;
        for(std::filesystem::recursive_directory_iterator file(it->path(),walk),done;!walk && file!=done;file.increment(walk)) {
            std::error_code item;
            if(!file->is_regular_file(item) || item)continue;
            if(file->path().extension()==".part")producing=true;
            const auto bytes=std::filesystem::file_size(file->path(),item);
            if(item) { measured=false; continue; }
            entry.bytes+=bytes;
            const auto written=std::filesystem::last_write_time(file->path(),item);
            if(!item)entry.written=std::max(entry.written,written);
        }
        if(walk)measured=false;
        total+=entry.bytes;
        std::error_code same;
        if(producing || !measured || std::filesystem::equivalent(entry.path,in_use,same))continue;
        entries.push_back(std::move(entry));
    }
    // Free only the measured excess: the oldest entries whose sizes cover it.
    // A removal that fails (a reader still holds a file) ends this roll; the
    // next finished entry tries again. Nothing newer is taken in its place.
    std::ranges::sort(entries,{},&Entry::written);
    std::uint64_t freed{};
    for(const auto& entry:entries) {
        if(total<=cap_bytes || freed>=total-cap_bytes)break;
        std::error_code removed;
        std::filesystem::remove_all(entry.path,removed);
        if(removed)break;
        freed+=entry.bytes;
    }
}

}  // namespace studio::machines
