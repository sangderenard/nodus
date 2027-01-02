#pragma once
#include "house/terminal.h"
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>

namespace house_build {
struct TerminalLayout {
    studio::machines::TerminalSettings settings;
    std::map<int,std::string> applications;
};
// Match panels by glass identity. Only the physical panel list determines the raster pin.
inline TerminalLayout terminal_layout(std::vector<std::istringstream> panels,
                                      std::vector<std::istringstream> screens,
                                      std::vector<std::istringstream> widgets) {
    using namespace studio::machines;
    TerminalLayout out;
    if(screens.empty()) return out;
    const std::map<std::string,int> feeds{{"lab_tv",17},{"console_overlay",18},{"console_roster",19},
        {"blueprint",22},{"light_profile",23},{"hdr_linear",24},{"hdr_display",25}};
    std::map<std::string,int> glass_pins;
    int pin=raster_panel_pin;
    for(auto& line:panels) {
        std::string glass,app;
        double skipped{};
        line>>std::quoted(glass);
        for(int i=0;i<13;++i) line>>skipped;
        if(!(line>>std::quoted(app)) || !glass_pins.emplace(glass,pin).second || pin>=raster_panel_pin+raster_panel_count)
            throw std::runtime_error("Invalid terminal panel "+glass);
        out.applications.emplace(pin++,app);
    }
    std::map<std::string,std::vector<TerminalWidget>> by_glass;
    for(auto& line:widgets) {
        TerminalWidget w;
        std::string glass;
        line>>std::quoted(glass)>>std::quoted(w.id)>>std::quoted(w.kind)>>std::quoted(w.label)>>std::quoted(w.destination);
        for(auto& value:w.bounds) line>>value;
        if(!line) throw std::runtime_error("Invalid terminal widget on "+glass);
        by_glass[glass].push_back(std::move(w));
    }
    for(auto& line:screens) {
        auto& s=out.settings.screens.emplace_back();
        std::string source;
        std::size_t count{};
        line>>std::quoted(s.glass)>>std::quoted(source);
        for(auto* axis:{&s.center,&s.right,&s.up}) for(auto& v:*axis) line>>v;
        line>>s.half[0]>>s.half[1]>>count;
        if(source=="panel" && glass_pins.contains(s.glass)) s.feed=glass_pins.at(s.glass);
        else if(feeds.contains(source)) s.feed=feeds.at(source);
        s.widgets=std::move(by_glass[s.glass]);
        by_glass.erase(s.glass);
        if(!line || s.widgets.size()!=count || !s.valid()) throw std::runtime_error("Invalid terminal "+s.glass);
    }
    if(!by_glass.empty()) throw std::runtime_error("No terminal for "+by_glass.begin()->first);
    return out;
}
} // namespace house_build
