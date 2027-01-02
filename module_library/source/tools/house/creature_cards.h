#pragma once
// The network cards there are, read from what the trainer's bake leaves (engine_toy/creature/trainer/herd/board.py): board.txt for the herd's own network, and
// beside it a net_<name>.txt for each other. A card says how many weights it has, how they begin, which of them are connections that are there or not, and whether
// it learns by a gradient, through an Adam of its own length, or by descent (creature_breeder.h). Read while a canvas is laid or by a test; a row reads no file.
#include "house/creature_breeder.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace studio::machines {

struct CreatureCard {
    std::string name, title;                    // "" names the herd's own
    bool learns = true;                         // by a gradient; otherwise by descent
    std::vector<CreatureBreederSettings::Genes> genes;
    std::vector<double> w;

    std::string entry() const { return name.empty() ? "creature_try" : "creature_try_" + name; }      // in creature_try.dll
    std::string adam() const { return name.empty() ? "adam" : "adam_" + name; }                        // in nodus-products

    static CreatureCard read(const std::filesystem::path& folder, const std::string& name) {
        CreatureCard c;
        c.name = name;
        std::ifstream in(folder / (name.empty() ? "board.txt" : "net_" + name + ".txt"));
        std::string word;
        if (!name.empty()) { int learns{}; in >> word >> word >> learns; if (!in || word != name) throw std::runtime_error("no network card " + name); c.learns = learns != 0; }
        std::uint64_t parts{}, at{}, many{}, from{};
        in >> word >> parts;
        if (!in || word != "weights" || !parts || parts > 256) throw std::runtime_error("a network card without weights");
        while (parts--) {
            in >> word >> many;
            c.genes.push_back({at, many, word == "connections" || word == "neurons" || word.ends_with("_connections")});
            at += many;
        }
        in >> from;
        std::ifstream numbers(folder / "board.bin", std::ios::binary);
        c.w.resize(std::size_t(at));
        numbers.seekg(std::streamoff(from * 8));
        numbers.read(reinterpret_cast<char*>(c.w.data()), std::streamsize(at * 8));
        if (!in || !numbers) throw std::runtime_error("a network card is cut short");
        static const std::pair<const char*, const char*> titles[] = {{"", "herd network"}, {"linear", "one linear layer"}, {"layers", "two layers"}, {"gru", "gated memory"}, {"attention", "attention"}, {"rhythm", "rhythm"}, {"evolved", "evolved graph"}};
        c.title = name;
        for (const auto& [n, t] : titles) if (name == n) c.title = t;
        return c;
    }
    // Every card there is, in the order they take their seats.
    static std::vector<CreatureCard> all(const std::filesystem::path& folder) {
        std::vector<CreatureCard> cards{read(folder, "")};
        for (const char* name : {"linear", "layers", "gru", "attention", "rhythm", "evolved"}) if (std::filesystem::exists(folder / ("net_" + std::string(name) + ".txt"))) cards.push_back(read(folder, name));
        return cards;
    }
};

}  // namespace studio::machines
