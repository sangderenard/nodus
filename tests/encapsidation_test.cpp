#include "encapsidation.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>

using namespace std::chrono_literals;

int main(int argc, char** argv) {
    // The frame and its expected reply come from the existing compiled-table DLL.
    if (argc != 4) return 1;
    const auto bytes = [](const char* path) {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto input = bytes(argv[2]);
    const auto expected = bytes(argv[3]);
    if (input.empty() || input.size() != expected.size()) return 2;

    using Capsule = nodus::exec::Encapsidation;
    Capsule capsule;
    const Capsule::Timing timing{20, 180, 650};
    const auto path = std::filesystem::absolute(argv[1]);
    nodus::exec::Program program{path.string(), {}, path.parent_path().string(), {}, {}};
    const auto poll = [&] { capsule.poll(program, input.size(), timing, Capsule::Clock::now()); };
    const auto wait = [&](auto done) {
        const auto until = Capsule::Clock::now() + 5s;
        while (!done() && Capsule::Clock::now() < until && capsule.state() != Capsule::State::Failed) {
            poll();
            std::this_thread::sleep_for(2ms);
        }
        return done();
    };
    const auto reply = [&] { return capsule.reply(input.size()); };
    poll();
    if (capsule.state() != Capsule::State::Dormant) return 3;
    capsule.accept(input, Capsule::Clock::now(), timing);
    poll();
    if (capsule.state() != Capsule::State::Waking || !wait(reply) || *reply() != expected) return 4;

    // Let the warm connection see sparser traffic, then give it a burst.
    capsule.delivered();
    std::this_thread::sleep_for(280ms);
    capsule.accept(input, Capsule::Clock::now(), timing);
    if (!wait(reply) || *reply() != expected) return 5;
    capsule.delivered();
    capsule.accept(input, Capsule::Clock::now(), timing);
    const auto burst = Capsule::Clock::now();
    while (Capsule::Clock::now() - burst < 33ms) {
        poll();
        if (reply()) return 6;
        std::this_thread::sleep_for(2ms);
    }
    if (!wait(reply) || *reply() != expected) return 7;

    // A full graph output keeps ownership of the result and prevents shutdown.
    std::this_thread::sleep_for(700ms);
    poll();
    if (capsule.state() != Capsule::State::Running || !reply() || *reply() != expected) return 8;
    capsule.delivered();
    if (!wait([&] { return capsule.state() == Capsule::State::Dormant; })) return 9;
    capsule.accept(input, Capsule::Clock::now(), timing);
    poll();
    if (capsule.state() != Capsule::State::Waking || !wait(reply) || *reply() != expected) return 10;
    capsule.delivered();
    if (!wait([&] { return capsule.state() == Capsule::State::Dormant; })) return 11;
    std::cout << "Four matching turns; rate limit, output hold, process exit, and wake passed\n";
}
