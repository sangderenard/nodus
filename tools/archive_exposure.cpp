#include "house/archive_node.h"

#include <charconv>
#include <iostream>
#include <numeric>

namespace {
using namespace studio::machines;

std::uint64_t number(std::string_view text) {
    std::uint64_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("Expected an unsigned integer archive address");
    return value;
}

void export_slice(const std::filesystem::path& archive, ArchiveNodeReference frame,
                  const std::filesystem::path& destination) {
    const auto source = archived_node(archive, frame);
    if (!source || !source->camera || !source->geometry || !source->geometry_index)
        throw std::runtime_error("Frame has no retained camera and geometry");
    const auto& reference = *source->geometry;
    const auto log = archive.parent_path() / "geometry-log";
    const auto package = geometry_archive_package(log, {reference.source_stream, source->geometry_index->keyframe_sequence});
    if (!package) throw std::runtime_error("Frame has no retained render package");
    const auto stream = log / ("geometry-" + std::to_string(reference.source_stream)) / "packets.sgd";
    std::ifstream packet(stream, std::ios::binary);
    packet.seekg(std::streamoff(source->geometry_index->packet_offset + sizeof(std::uint64_t)));
    GeometryHeader header;
    if (!packet.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.pose_count > (1u << 24))
        throw std::runtime_error("Cannot read the exposure geometry header");
    std::vector<std::uint32_t> pose_ids(header.pose_count);
    std::iota(pose_ids.begin(), pose_ids.end(), 0u);
    const auto poses = geometry_archive_poses(log, reference, pose_ids);
    std::vector<ArchivedGeometryMeshRange> ranges;
    if (!poses || !geometry_archive_mesh_headers(log, reference, nullptr, &ranges))
        throw std::runtime_error("Cannot resolve poses and mesh ranges for the retained frame");
    if (!std::filesystem::create_directory(destination))
        throw std::runtime_error("The frame export directory already exists or its parent is missing");
    std::ofstream pose_file(destination / "poses.f32", std::ios::binary);
    for (const auto& [_, pose] : *poses) {
        pose_file.write(reinterpret_cast<const char*>(pose.data()), sizeof(pose));
    }
    // Preserve update order. A later overlapping range wins, as in native replay.
    std::ofstream changes(destination / "mesh-ranges.bin", std::ios::binary);
    std::array<char, 65536> buffer{};
    for (const auto& range : ranges) {
        changes.write(reinterpret_cast<const char*>(&range.header), sizeof(range.header));
        packet.seekg(std::streamoff(range.file_offset));
        std::uint64_t bytes = std::uint64_t(range.header.vertices) * 6 * sizeof(float);
        while (bytes) {
            const auto part = std::min<std::uint64_t>(bytes, buffer.size());
            if (!packet.read(buffer.data(), std::streamsize(part)))
                throw std::runtime_error("The retained mesh payload was incomplete");
            changes.write(buffer.data(), std::streamsize(part));
            bytes -= part;
        }
    }
    pose_file.close();
    changes.close();
    if (!pose_file || !changes) throw std::runtime_error("Cannot write the frame geometry");
    std::ofstream index(destination / "frame.txt");
    index.precision(17);
    index << std::string_view(package->data(), package->size()) << '\n'
          << reference.source_stream << ' ' << reference.sequence << ' ' << header.vertex_count << '\n'
          << frame.take_ticket << ' ' << frame.frame_ordinal << ' ' << source->camera->frame_order << '\n';
    for (const auto& vector : {source->camera->eye, source->camera->direction}) {
        for (const auto value : vector) index << value << ' ';
        index << '\n';
    }
    index.close();
    if (!index) throw std::runtime_error("Cannot write the frame identity");
}
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "Usage: nodus_archive_exposure VCR_DIRECTORY TICKET FRAME_ORDINAL NEW_DIRECTORY\n";
        return 2;
    }
    try {
        export_slice(std::filesystem::u8path(argv[1]), {number(argv[2]), number(argv[3])},
                     std::filesystem::u8path(argv[4]));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
