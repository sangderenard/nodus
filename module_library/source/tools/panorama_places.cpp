#include "house/panorama_places.h"
#include "house/archive_node.h"
#include "house/map_places.h"
#include "common/tensors/abstraction/tensor_abi.h"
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
    int32_t row_port_count() const override { return settings_.timed?4:3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (!pin) return {ToolPortKind::Return,1.f,.5f,"place request",sizeof(PanoramaRequest)};
        if (pin==1) return {ToolPortKind::Argument,0.f,.5f,"place receipt",sizeof(PanoramaReceipt)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.8f,"map places",sizeof(std::uint64_t)};
        if (pin==3 && settings_.timed) return {ToolPortKind::Argument,0.f,.95f,"house environment",sizeof(EnvironmentReading)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        if (settings_.timed) {
            std::size_t bytes{};
            for (EnvironmentReading reading{}; p.consume(p.host,3,&reading,sizeof(reading),&bytes);)
                if (bytes==sizeof(reading) && reading.sky.revision>0. && std::isfinite(reading.sky.days))
                    days_=reading.sky.days;
        }
        if (!asked_ && !timed_request_) {                       // a picture under way is waited for first
            std::uint64_t set{};
            std::size_t bytes{};
            while (p.consume(p.host,2,&set,sizeof(set),&bytes)) take_set(set);
        }
        if (timed_map_) { bake_map(p); return; }
        if (places_.empty()) return;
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
    void take_set(std::uint64_t tensor) {
        NodusTensorDesc d{};
        std::vector<MapPlace> set;
        if (nodus_tensor_describe(tensor,&d)==NODUS_OK && d.dtype==NODUS_DTYPE_U8 && d.rank==1 && d.total_bytes%sizeof(MapPlace)==0) {
            set.resize(std::size_t(d.total_bytes/sizeof(MapPlace)));
            if (nodus_tensor_read(tensor,0,set.data(),d.total_bytes)!=std::int64_t(d.total_bytes)) set.clear();
        }
        if (tensor) nodus_tensor_destroy(tensor);
        if (set.empty()) throw std::runtime_error("Invalid set of map places");
        places_.clear();
        taken_=refused_=0;
        if (settings_.timed) { load_timed_map(set); return; }
        const auto kept=std::filesystem::u8path(settings_.directory)/"places";
        std::set<std::string> names;
        std::size_t finished{},gone{};
        for (const auto& m:set) {
            PanoramaRequest place;
            place.ticket=m.ticket;place.room=m.room;place.eye=m.eye;
            place.width=settings_.width;place.height=settings_.width/2;place.standalone=panorama_place;
            if (!(m.ticket&map_place_mark) || m.room<0 || !archive_node_detail::finite(m.eye)) throw std::runtime_error("Invalid map place");
            if (!names.insert(panorama_place_name(m.ticket)).second) continue;
            const auto pose=archive_node_detail::panorama(kept/panorama_place_name(m.ticket),m.ticket);
            if (pose && pose->request.width==place.width) ++finished;
            else places_.push_back(place);
        }
        std::error_code error;
        for (const auto& entry:std::filesystem::directory_iterator(kept,error)) {
            const auto name=entry.path().filename().string();
            if (!name.starts_with("place-") || names.contains(name)) continue;
            if (std::strtoull(name.c_str()+6,nullptr,10)&map_place_mark) gone+=std::filesystem::remove_all(entry.path(),error)>0;
        }
        std::fprintf(stderr,"[panorama places] the map's own: %zu to take, %zu already kept, %zu of an earlier map gone\n",places_.size(),finished,gone);
    }
    using Queue=std::deque<PanoramaRequest>;
    struct Slot { Queue base, extra, full; };
    void load_timed_map(const std::vector<MapPlace>& set) {
        timed_map_=true;
        slots_={};
        retry_at_.reset();
        first_slot_.reset();
        std::set<std::uint64_t> tickets;
        for (const auto& m:set) {
            if (!(m.ticket&map_place_mark) || m.room<0 || !archive_node_detail::finite(m.eye))
                throw std::runtime_error("Invalid timed map place");
            if (!tickets.insert(m.ticket).second) continue;
            for (unsigned i=0;i<slots_.size();++i) {
                auto& slot=slots_[i];
                const auto code=(unsigned(settings_.longitude_minutes+720)<<4)|i;
                PanoramaRequest base{m.ticket,m.eye,m.room,settings_.width,settings_.width/2,panorama_timed_place|(code<<4)};
                queue_if_missing(m.tier==map_place_extra?slot.extra:slot.base,base);
                const auto full_width=std::max(settings_.width,4096u);
                PanoramaRequest full{m.ticket,m.eye,m.room,full_width,full_width/2,panorama_timed_place|((code|panorama_bake_full_quality)<<4)};
                queue_if_missing(slot.full,full);
            }
        }
        for (unsigned i=0;i<slots_.size();++i)
            std::fprintf(stderr,"[panorama places] slot %02u: %zu base, %zu extra, %zu full-quality captures pending\n",
                i*6,slots_[i].base.size(),slots_[i].extra.size(),slots_[i].full.size());
    }
    void queue_if_missing(Queue& queue,const PanoramaRequest& request) const {
        const auto path=panorama_place_directory(std::filesystem::u8path(settings_.directory)/"places",request);
        const auto pose=archive_node_detail::panorama(path,request.ticket);
        if (!pose || pose->request.width!=request.width || pose->request.eye!=request.eye ||
            pose->request.room!=request.room || !std::filesystem::is_regular_file(path/"panorama.webp"))
            queue.push_back(request);
    }
    void bake_map(const ToolRowPortAccess& p) {
        if (timed_request_) {
            PanoramaReceipt receipt{};
            std::size_t bytes{};
            if (!p.consume(p.host,1,&receipt,sizeof(receipt),&bytes)) return;
            if (bytes!=sizeof(receipt)) throw std::runtime_error("Invalid timed panorama receipt");
            if (receipt.ticket!=timed_request_->front().ticket) return;
            if (!receipt.status) {
                timed_request_->push_back(timed_request_->front());
                if (days_) retry_at_=*days_+5./86400.;
            } else if (timed_request_->size()==1) {
                const unsigned hour=panorama_bake(timed_request_->front())&3;
                const auto& slot=slots_[hour];
                const char* stage=timed_request_==&slot.base?"base":timed_request_==&slot.extra?"extra places":"full quality";
                std::fprintf(stderr,"[panorama places] slot %02u: %s complete\n",hour*6,stage);
            }
            timed_request_->pop_front();
            timed_request_=nullptr;
            return;
        }
        if (!days_ || (retry_at_ && *days_<*retry_at_)) return;
        const auto now=panorama_day_slot(*days_,settings_.longitude_minutes);
        if (!first_slot_) first_slot_=now;
        auto& slot=slots_[now];
        auto* queue=&slot.base;
        if (queue->empty()) {
            if (std::ranges::any_of(slots_,[](const Slot& other){return !other.base.empty();})) return;
            queue=slot.extra.empty()?&slot.full:&slot.extra;
        }
        if (queue->empty()) return;
        auto request=queue->front();
        if (now!=*first_slot_ || queue!=&slot.base) request.standalone|=panorama_bake_background<<4;
        if (p.can_publish(p.host,0,1) && p.publish(p.host,0,&request,sizeof(request))) timed_request_=queue;
    }
    // The list, less the places whose pictures are already kept: a stopped set goes on where it was.
    void load() {
        places_.clear();
        asked_=false;
        timed_map_=false;
        timed_request_=nullptr;
        days_.reset();
        first_slot_.reset();
        retry_at_.reset();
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
    bool asked_{},timed_map_{};
    std::array<Slot,4> slots_;
    Queue* timed_request_{};
    std::optional<double> days_,retry_at_;
    std::optional<unsigned> first_slot_;
};
}
ITool* make_panorama_places() { return new PanoramaPlaces(); }
}
HOUSE_ROW_PLUGIN(studio::machines::make_panorama_places())
