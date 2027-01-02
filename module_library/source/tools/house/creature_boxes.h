#pragma once
// The creature trainer's screen, in two rows of the window's own canvas:
//
//   creature_boxes     draws the newest tries side by side, each in a treadmill box of its own: the body stays in the middle of its box and
//                      the ground runs away under it, as far as it likes either way. Beside it, dark, the example it copied.
//                      in 0 news (house/creature_news.h); out 1 boxes, a picture, 2 panes, what is in each box
//   creature_overlay   lays what there is to read over that picture: whose try it is, how it went, which layers are open, and every goal's loss
//                      and the pointer. in 0 boxes, 1 panes, 2 news, 4 input, the window's own mouse and keys, 6 window,
//                      whether it is to be seen; out 3 picture, 5 that input, sent on
//
// A picture is a U8 tensor [height, width, 4], top row first. The bodies and every name come from creature_bodies.bin (trainer/herd/bodies.cpp),
// read once, when the row is given its settings. Nothing here learns or orders. A row asks whether there is room before it draws, and what it has
// put on a cable stays there until it is taken.
#include "common/tensors/abstraction/tensor_abi.h"
#include "row_settings.h"
#include "tool_api.h"
#include "value_types.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio::machines {

// What a frame of the film holds, as trainer/herd/try_law.h says.
namespace creature_film { enum : std::size_t { along, shown, rig, example = rig + 480, gates = example + 480 }; }
// What is said of a box: a line of `said + gates` numbers, `who` below nought where it is empty.
namespace creature_pane { enum : std::size_t { who, goal, turn, loss, mark, identity, ran, example, said }; }
// What is told of a try (creature_trainer_out): whose it was, which goal and which try, Adam's steps, and then the try's own numbers.
namespace creature_told { enum : std::size_t { who, goal, turn, steps, first }; }

struct CreatureBodies {
    struct Body { std::string name; double dt{}, tall{}, high{}, middle{}, length{}; std::vector<float> points; std::vector<std::uint32_t> corners; };
    std::vector<Body> bodies;
    std::vector<std::string> goals, identities;

    static CreatureBodies read(const std::string& file, bool meshes) {
        std::ifstream in(std::filesystem::u8path(file), std::ios::binary);
        if (!in) throw std::runtime_error("No creature bodies at " + file);
        const auto take = [&](auto& v) { in.read(reinterpret_cast<char*>(&v), sizeof(v)); };
        const auto count = [&](std::uint32_t most) { std::uint32_t n{}; take(n); if (!in || n > most) throw std::runtime_error(file + " is not whole"); return n; };
        const auto name = [&] { std::string s(count(256), '\0'); in.read(s.data(), std::streamsize(s.size())); return s; };
        char magic[4]{};
        in.read(magic, 4);
        if (std::memcmp(magic, "HCRB", 4) || count(1) != 1) throw std::runtime_error(file + " is not a file of creature bodies");
        CreatureBodies all;
        all.bodies.resize(count(256));
        for (auto& b : all.bodies) {
            b.name = name();
            for (auto* v : {&b.dt, &b.tall, &b.high, &b.middle, &b.length}) take(*v);
            b.points.resize(std::size_t(count(4'000'000)) * 17);
            in.read(reinterpret_cast<char*>(b.points.data()), std::streamsize(b.points.size() * 4));
            b.corners.resize(count(12'000'000));
            in.read(reinterpret_cast<char*>(b.corners.data()), std::streamsize(b.corners.size() * 4));
            for (const auto c : b.corners) if (c >= b.points.size() / 17) throw std::runtime_error(file + " has a corner that is no point");
            if (!meshes) { b.points.clear(); b.points.shrink_to_fit(); b.corners.clear(); b.corners.shrink_to_fit(); }
        }
        for (auto* list : {&all.goals, &all.identities}) { list->resize(count(4096)); for (auto& s : *list) s = name(); }
        if (!in) throw std::runtime_error(file + " is not whole");
        return all;
    }
};

struct CreatureScreenSettings {
    std::string bodies;                                          // creature_bodies.bin, UTF-8
    std::uint32_t width{1360}, height{900}, bar{62}, side{290}, foot{};  // the whole screen; the strip along its top, the one down its right and the one along its foot, which the overlay fills
    std::uint32_t columns{3}, rows{2};                           // the boxes
    std::uint64_t frames{}, wide{}, told{36};                    // the film's shape, and how many numbers are told of a try
    double rate{30.};                                            // pictures a second
    std::uint32_t order_of_goals{0x32104}, goals{5};             // the goals from the top down, as CreatureTrainerSettings has them
    std::vector<std::string> cards;                              // what stands in each seat of the carousel (house/card_carousel.h), from seat 1; empty: no carousel
    std::vector<std::uint32_t> breeds;                           // the seats whose card learns by descent and not by a gradient

    std::uint32_t boxes_width() const { return width - side; }
    std::uint32_t boxes_height() const { return height - bar - foot; }
    std::uint64_t panes() const { return std::uint64_t(columns) * rows; }
    std::uint64_t gates() const { return wide - creature_film::gates; }
    std::uint64_t pane() const { return creature_pane::said + gates(); }
    bool valid() const {
        return !bodies.empty() && width <= 8192 && height <= 8192 && side < width && bar < height && foot < height - bar && breeds.size() <= 48 && boxes_width() >= 64 && boxes_height() >= 64 && columns && rows && panes() <= 24 && frames >= 2 && frames <= 4096 &&
            wide >= creature_film::gates && gates() <= 64 && told >= creature_told::first + 16 && told <= 1024 && rate > 0. && rate <= 240. && goals && goals <= 8 && (cards.empty() || cards.size() == 48);
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HCRS"), 2)) return false;
        return w(bodies)(width)(height)(bar)(side)(columns)(rows)(frames)(wide)(told)(rate)(order_of_goals)(goals)(cards)(foot)(breeds).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        r(magic)(version);
        if (!r.ok || magic != house::magic("HCRS") || version < 1 || version > 2) return false;
        r(bodies)(width)(height)(bar)(side)(columns)(rows)(frames)(wide)(told)(rate)(order_of_goals)(goals)(cards);
        foot = 0; breeds.clear();
        if (version > 1) r(foot)(breeds);
        return r.ok && valid();
    }
};

// The numbers of a tensor that came in on a cable, which is used up by it; none when it is not `many` doubles.
inline std::vector<double> creature_numbers(std::uint64_t tensor, std::uint64_t many) {
    std::vector<double> v;
    NodusTensorDesc d{};
    if (nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && std::uint64_t(d.total_bytes) == many * 8) {
        v.resize(std::size_t(many));
        if (nodus_tensor_read(tensor, 0, v.data(), std::int64_t(many * 8)) != std::int64_t(many * 8)) v.clear();
    }
    nodus_tensor_destroy(tensor);
    return v;
}
inline std::uint64_t creature_next(const ToolRowPortAccess& ports, int pin) {
    std::uint64_t tensor{}; std::size_t got{};
    return ports.consume(ports.host, pin, &tensor, sizeof(tensor), &got) && got == sizeof(tensor) ? tensor : 0;
}
inline bool creature_send(const ToolRowPortAccess& ports, int pin, std::uint64_t tensor) {
    if (tensor && ports.publish(ports.host, pin, &tensor, sizeof(tensor))) return true;
    if (tensor) nodus_tensor_destroy(tensor);
    return false;
}

}  // namespace studio::machines
