#include "house/panorama_places.h"
#include "house/archive_node.h"
#include <cstdio>
#include <deque>
#include <set>
#include <sstream>

namespace studio::machines {
namespace {
// Hands the listed places to the recorder's session, one at a time, and asks for the next when a picture is kept.
class PanoramaPlaces final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "panorama_places"; }
    const char* name_cstr() const noexcept override { return "Panorama places"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PanoramaPlacesSettings settings;
        if (!settings.deserialize(in)) return false;
        settings_=std::move(settings);
        load();
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (!pin) return {ToolPortKind::Return,1.f,.5f,"place request",sizeof(PanoramaRequest)};
        if (pin==1) return {ToolPortKind::Argument,0.f,.5f,"place receipt",sizeof(PanoramaReceipt)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports || places_.empty()) return;
        const auto& p=*context.row_ports;
        if (asked_) {
            PanoramaReceipt receipt{};
            std::size_t bytes{};
            if (!p.consume(p.host,1,&receipt,sizeof(receipt),&bytes)) return;
            if (bytes!=sizeof(receipt)) throw std::runtime_error("Invalid panorama place receipt");
            if (receipt.ticket!=places_.front().ticket) return;
            asked_=false;
            if (receipt.status) { ++taken_; refused_=0; }
            else {
                // The others first. A whole round without one picture ends the work until the next load.
                places_.push_back(places_.front());
                ++refused_;
            }
            places_.pop_front();
            if (places_.empty() || refused_>=places_.size()) {
                std::fprintf(stderr,"[panorama places] %zu taken, %zu not taken\n",taken_,places_.size());
                places_.clear();
                return;
            }
        }
        if (p.can_publish(p.host,0,1) && p.publish(p.host,0,&places_.front(),sizeof(PanoramaRequest))) asked_=true;
    }
private:
    // The list, less the places whose pictures are already kept: a stopped set goes on where it was.
    void load() {
        places_.clear();
        asked_=false;
        taken_=refused_=0;
        std::ifstream file(std::filesystem::u8path(settings_.list));
        if (!file) return;
        const auto kept=std::filesystem::u8path(settings_.directory)/"places";
        std::set<std::uint64_t> tickets;
        std::size_t line_number{},finished{};
        for (std::string line;std::getline(file,line);) {
            ++line_number;
            std::istringstream words(line);
            std::string word,rest;
            if (!(words>>word) || word.front()=='#') continue;
            PanoramaRequest place;
            place.width=settings_.width;
            place.height=settings_.width/2;
            place.standalone=panorama_place;
            if (word!="place" || !(words>>place.ticket>>place.room>>place.eye[0]>>place.eye[1]>>place.eye[2]) ||
                (words>>rest) || !place.ticket || place.room<0 || !archive_node_detail::finite(place.eye) ||
                !tickets.insert(place.ticket).second) {
                std::fprintf(stderr,"[panorama places] line %zu of %s is not a place; none are taken\n",line_number,settings_.list.c_str());
                places_.clear();
                return;
            }
            const auto pose=archive_node_detail::panorama(kept/panorama_place_name(place.ticket),place.ticket);
            if (!pose) places_.push_back(place);
            else if (pose->request.eye==place.eye && pose->request.room==place.room && pose->request.width==place.width) ++finished;
            else {
                std::fprintf(stderr,"[panorama places] ticket %llu already names another picture; none are taken\n",
                             static_cast<unsigned long long>(place.ticket));
                places_.clear();
                return;
            }
        }
        std::fprintf(stderr,"[panorama places] %zu to take, %zu already kept\n",places_.size(),finished);
    }
    PanoramaPlacesSettings settings_;
    std::deque<PanoramaRequest> places_;
    std::size_t taken_{},refused_{};
    bool asked_{};
};
}
ITool* make_panorama_places() { return new PanoramaPlaces(); }
}
HOUSE_ROW_PLUGIN(studio::machines::make_panorama_places())
