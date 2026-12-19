// The generator card's link: a row in the card's own table. The house power machine's run and demand arrive on its
// wire and it writes them into the card's start and demand fields; after the chip runs it sends the card's reading
// back. Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include <string>

struct ITool;

namespace studio::machines {

// The row "generator_link", made with no arguments; no settings.
// Pins: 0 request in (GeneratorLinkRequest), 1 reading out (GeneratorLinkReading). See house_power_core.h.
ITool* make_generator_link();

} // namespace studio::machines
