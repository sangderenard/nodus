#pragma once
// What a trainer's board starts from: the file the creature trainer's window keeps (engine_toy/creature/trainer/herd/school.h, School::save).
// Two numbers, how often Adam has stepped and how many tries were run, then the weights and Adam's two averages, all doubles. Read once, by
// whoever lays the level; the board's fields hold the rest of its life. Another network has another count of weights and is refused.
#include "field_init.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio::machines {

struct CreatureTrainerStart {
    double steps{}, tries{};
    std::vector<double> w, m, v;

    static CreatureTrainerStart read(const std::filesystem::path& file, std::uint64_t weights) {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        if (!in) throw std::runtime_error("No trained weights at " + file.string());
        const auto bytes = std::uint64_t(in.tellg());
        if (bytes != 16 + 24 * weights) throw std::runtime_error(file.string() + " was trained on another network: " + std::to_string(bytes) + " bytes, not " + std::to_string(16 + 24 * weights));
        in.seekg(0);
        CreatureTrainerStart s;
        in.read(reinterpret_cast<char*>(&s.steps), 8);
        in.read(reinterpret_cast<char*>(&s.tries), 8);
        bool sound = s.steps >= 0. && s.tries >= 0. && std::isfinite(s.steps) && std::isfinite(s.tries);
        for (auto* part : {&s.w, &s.m, &s.v}) {
            part->resize(weights);
            in.read(reinterpret_cast<char*>(part->data()), std::streamsize(weights * 8));
            for (const double x : *part) sound = sound && std::isfinite(x);
        }
        if (!in || !sound) throw std::runtime_error(file.string() + " is not whole");
        return s;
    }
    // The fields a laid board begins with. The tries already run count as dealt and answered, so their seeds do not come again.
    void put(FieldInitSettings& to) const {
        to.set("w", w).set("m", m).set("v", v).set_one("trainer_steps", steps).set_one("trainer_dealt", tries).set_one("trainer_answers", tries);
    }
};

}  // namespace studio::machines
