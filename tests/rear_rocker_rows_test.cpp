// The rows beside a machine's rear rocker: what a screen shows, and what a question to a card does, while the power is off.
#include "house/card_asker.h"
#include "house/card_asker.cpp"
#include "house/pixel_hold.cpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"

#include <memory>

using namespace studio::machines;
using house_test::Ports;

namespace {
std::int64_t powered = 1;
void* field(void*, const char* name, std::uint64_t* count, const char** storage) {
    if (std::strcmp(name, "powered")) return nullptr;
    *count = 1;
    *storage = "int64";
    return &powered;
}
std::uint64_t picture(std::uint8_t value) {
    const std::uint64_t shape[3]{2, 3, 4};
    const std::vector<std::uint8_t> bytes(24, value);
    const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
    assert(nodus_tensor_write(t, 0, bytes.data(), bytes.size()) == 24);
    return t;
}
std::vector<std::uint8_t> pixels(std::uint64_t t) {
    assert(pixel_frame_valid(t));
    std::vector<std::uint8_t> bytes(24);
    assert(nodus_tensor_read(t, 0, bytes.data(), 24) == 24);
    nodus_tensor_destroy(t);
    return bytes;
}

void screen() {
    std::unique_ptr<ITool> row(make_pixel_hold());
    const ToolTableObject table{nullptr, nullptr, field};
    Ports ports;
    ports.available[1] = true;
    powered = 0;
    ports.run(*row, &table);
    assert(ports.outputs[1].empty());                               // never lit, nothing to darken
    powered = 1;
    ports.send(0, picture(200));
    ports.run(*row, &table);
    assert(pixels(ports.take<std::uint64_t>(1))[0] == 200);
    powered = 0;
    ports.available[1] = false;
    ports.run(*row, &table);
    ports.available[1] = true;
    ports.run(*row, &table);
    const auto dark = pixels(ports.take<std::uint64_t>(1));         // once there is room, and once only
    for (std::size_t k = 0; k < dark.size(); ++k) assert(dark[k] == (k % 4 == 3 ? 255 : 0));
    ports.send(0, picture(90));
    ports.send(0, picture(120));
    ports.run(*row, &table);
    assert(ports.outputs[1].empty() && ports.inputs[0].empty());    // the programme is not held up by a dark screen
    powered = 1;
    ports.run(*row, &table);
    assert(pixels(ports.take<std::uint64_t>(1))[0] == 120 && ports.outputs[1].empty());
    ports.send(0, picture(7));
    ports.run(*row);                                                // a table with no power board is always lit
    assert(pixels(ports.take<std::uint64_t>(1))[0] == 7);
}

double value(std::uint64_t t) {
    double v{};
    assert(nodus_tensor_read(t, 0, &v, sizeof(v)) == std::int64_t(sizeof(v)));
    nodus_tensor_destroy(t);
    return v;
}
std::uint64_t number(double v) {
    const std::uint64_t shape[1]{1};
    const auto t = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
    assert(nodus_tensor_write(t, 0, &v, sizeof(v)) == std::int64_t(sizeof(v)));
    return t;
}

void question() {
    std::unique_ptr<ITool> row(make_card_asker());                  // one input at pin 2, one result at 3, power at 4
    assert(row->row_port_count() == 5 && std::string(row->row_port(4).name) == "card power");
    Ports ports;
    ports.available[1] = ports.available[2] = true;
    ports.send(0, CardAsk{1, {5.}});
    ports.run(*row);                                                // with no power line the card is taken to be on
    assert(value(ports.take<std::uint64_t>(2)) == 5.);
    ports.send(4, std::int32_t(0));
    ports.send(0, CardAsk{2, {6.}});
    ports.send(3, number(50.));                                     // a result that comes too late answers nothing
    ports.run(*row);
    ports.run(*row);
    assert(ports.outputs[1].empty() && ports.outputs[2].empty());
    ports.send(4, std::int32_t(1));
    ports.run(*row);
    assert(value(ports.take<std::uint64_t>(2)) == 5. && ports.outputs[2].empty());   // the lost question first, again
    ports.send(3, number(55.));
    ports.run(*row);
    const auto first = ports.take<CardAnswer>(1);
    assert(first.ticket == 1 && first.values[0] == 55. && value(ports.take<std::uint64_t>(2)) == 6.);
    ports.send(3, number(66.));
    ports.run(*row);
    const auto second = ports.take<CardAnswer>(1);
    assert(second.ticket == 2 && second.values[0] == 66.);
}
}  // namespace

int main() {
    screen();
    question();
    std::puts("rear rocker rows: ok");
}
