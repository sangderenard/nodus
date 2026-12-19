// still_save: the HDR still's one system call, the program behind the declared exec row "exec.studio.still_save"
// (module_library/source/tools/house/hdr_board.h still_save_declaration). An exec row in span mode: it reads the rendered
// image's file bytes from standard input to the end, writes them to a new file <folder>/studio-hdr-<stamp>.bmp (the folder
// is its one argument), and prints the receipt text only when the file was written. It renders nothing and holds no scene:
// the Phong raster row's still job draws.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <system_error>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "still_save <folder>\n"); return 2; }
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    namespace fs = std::filesystem;
    const std::string bytes((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    if (bytes.size() < 2 || bytes[0] != 'B' || bytes[1] != 'M') { std::fprintf(stderr, "the input is not a BMP image\n"); return 3; }
    const fs::path folder = fs::u8path(argv[1]);
    std::error_code error;
    if (!fs::is_directory(folder, error)) { std::fprintf(stderr, "the still folder does not exist\n"); return 4; }
    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
    const fs::path target = folder / ("studio-hdr-" + std::to_string(stamp) + ".bmp");
    fs::path staging = target;
    staging += ".writing";
    {
        std::ofstream out(staging, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), std::streamsize(bytes.size()));
        if (!out) { std::fprintf(stderr, "the still could not be written\n"); return 5; }
    }
    fs::rename(staging, target, error);
    if (error) { fs::remove(staging, error); std::fprintf(stderr, "the still could not be named\n"); return 6; }
    std::fprintf(stderr, "HDR still saved %s\n", target.string().c_str());
    std::fputs("NODUS_STUDIO_STILL_COMPLETE", stdout);
    return 0;
}
