// The Phong board's chips. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "house/video_profile.h"
#include "nodus_shell_contract.h"
#include "phong_board.h"
#include "archive_node.h"
#include "vcr_capture.h"
#include "object_store.h"
#include "phong_view_packet.h"
#include "gpu_work_row_tool.h"

#include "row_settings.h"
#include "tool_api.h"
#include "board_timing_card.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {

template<class T> T* columns(const ToolTableObject& table, const char* name, std::size_t n = 1, bool required = true) {
    std::uint64_t count{};
    const char* kind{};
    auto* data = table.field(table.host,name,&count,&kind);
    if (!data && !required) return nullptr;
    const std::string_view expected = std::is_same_v<T,double> ? "float64" : "int64";
    if (!data || count != n || !kind || kind != expected) throw std::runtime_error("Invalid Phong board field " + std::string(name));
    return static_cast<T*>(data);
}

std::uint64_t make_tensor(std::int32_t dtype, const void* data, std::uint64_t count, std::size_t element) {
    const std::uint64_t shape[1]{count};
    const auto h = nodus_tensor_create(dtype,1,shape);
    if (h && nodus_tensor_write(h,0,data,count*element) != static_cast<std::int64_t>(count*element)) {
        nodus_tensor_destroy(h);
        return 0;
    }
    return h;
}

// A tensor's F64 values (empty for anything else); the handle is destroyed.
std::vector<double> take_f64(std::uint64_t handle) {
    std::vector<double> values;
    NodusTensorDesc desc{};
    if (handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 && desc.rank == 1 &&
        desc.shape[0] && desc.shape[0] <= (1u<<20)) {
        values.resize(desc.shape[0]);
        const auto bytes = static_cast<std::int64_t>(values.size()*sizeof(double));
        if (nodus_tensor_read(handle,0,values.data(),bytes) != bytes) values.clear();
    }
    if (handle) nodus_tensor_destroy(handle);
    return values;
}

class PhongChip final : public ITool {
public:
    explicit PhongChip(int chip) : chip_(chip) {}
    ~PhongChip() override {
        for (const auto h : outbox_) nodus_tensor_destroy(h);
        for (const auto h : mirror_) nodus_tensor_destroy(h);
        if (slime_frame_) nodus_tensor_destroy(slime_frame_);
        if (pending_view_signal_) nodus_tensor_destroy(pending_view_signal_);
    }
    const char* id_cstr() const noexcept override { return phong_row_names[chip_]; }
    const char* name_cstr() const noexcept override { return phong_row_names[chip_]; }
    // Settings: the library addresses, the graphics workers and the digit glyph table (magic 'HPHG', version 2).
    bool serialize(OutputArchive& out) const override {
        PhongSettings s;
        s.addresses=a_;
        s.glyphs=glyphs_;
        s.scene_inputs=scene_inputs_;
        s.refinement_archive=refinement_archive_.generic_string();
        return s.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        PhongSettings s;
        if (!s.deserialize(in)) return false;
        a_=std::move(s.addresses);
        glyphs_=s.glyphs;
        scene_inputs_=s.scene_inputs;
        refinement_archive_=std::filesystem::u8path(s.refinement_archive);
        refinements_={};
        delivered_={};
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override {
        return chip_ == 0 ? 7 : chip_ == 1 ? 2 : chip_ == 2 ?
            (a_.panorama ? deferred_panorama_pin()+1 :
             !refinement_archive_.empty() ? phong_refinement_source_pin+1 : phong_delivery_pin+int(scene_inputs_)) : 5;
    }
    ToolRowPort row_port(int32_t i) const override {
        if (chip_ == 0) switch (i) {
            case 0: return {ToolPortKind::Argument,0.f,.5f,"view",8};
            case 1: return {ToolPortKind::Argument,0.f,.7f,"importance",8};
            case 2: return {ToolPortKind::Return,1.f,.5f,"context",8};
            case 3: return {ToolPortKind::Return,1.f,.7f,"importance out",8};
            case 6: return {ToolPortKind::Argument,0.f,.8f,"bake_view",8};
            case 5: return {ToolPortKind::Argument,0.f,.6f,"studio_view",8};   // the studio head's feed, its own fiber
            default: return {ToolPortKind::Return,1.f,.9f,"importance to resolve",8};
        }
        if (chip_ == 1) return i == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,.5f,"context",8}
                                      : ToolRowPort{ToolPortKind::Return,1.f,.5f,"linear",8};
        if(chip_==2 && !refinement_archive_.empty() && i>=phong_refinement_pin && i<phong_refinement_source_pin) {
            constexpr const char* labels[]{"user-near refinement","backbone refinement","slice refinement"};
            return {ToolPortKind::Argument,0.f,.97f,labels[i-phong_refinement_pin],sizeof(ArchiveRefinementRequest)};
        }
        if(chip_==2 && !refinement_archive_.empty() && i==phong_refinement_source_pin)
            return {ToolPortKind::Return,1.f,.97f,"archived refinement source",sizeof(ArchiveRefinementSource)};
        if (chip_==2 && a_.panorama && i==deferred_panorama_pin())
            return {ToolPortKind::Return,1.f,.98f,"panorama deferred",sizeof(PanoramaReceipt)};
        if (chip_==2 && a_.panorama && i==phong_panorama_pin)
            return {ToolPortKind::Argument,0.f,.98f,"panorama request",sizeof(PanoramaRequest)};
        if (chip_==2 && i>=phong_delivery_pin && i<phong_delivery_pin+int(scene_inputs_)) {
            constexpr const char* labels[]{"property delivered","mesh delivered","pbr delivered","phong delivered",
                                            "enamel delivered","texstack delivered"};
            const int k=i-phong_delivery_pin;
            return {ToolPortKind::Argument,0.f,.1f+.04f*k,scene_inputs_==3 && k==2?"materials delivered":labels[k],1};
        }
        if (chip_ == 2) switch (i) {
            case 0: return {ToolPortKind::Return,1.f,.5f,"gpu_work",8};
            case 1: return {ToolPortKind::Argument,0.f,.3f,"image 2",8};
            case 2: return {ToolPortKind::Argument,0.f,.6f,"image 3",8};
            case 3: return {ToolPortKind::Argument,0.f,.9f,"frame",sizeof(PhongRequest)};
            case 4: return {ToolPortKind::Argument,0.f,.75f,"scene 2",8};
            case 5: return {ToolPortKind::Argument,0.f,.6f,"linear",8};
            case 6: return {ToolPortKind::Argument,0.f,.15f,"screen 1",sizeof(PhongScreen)};
            case 7: return {ToolPortKind::Argument,0.f,.3f,"screen 2",sizeof(PhongScreen)};
            case 8: return {ToolPortKind::Argument,0.f,.95f,"shell gpu",sizeof(NodusShellGpu)};
            case 9: return {ToolPortKind::Argument,0.f,.85f,"settled",sizeof(PhongSettled)};
            case 10: return {ToolPortKind::Return,1.f,.85f,"work state",sizeof(PhongWorkState)};
            case phong_objects_pin: return {ToolPortKind::Argument,0.f,.97f,"objects",8};
            case phong_sent_pin: return {ToolPortKind::Argument,0.f,.96f,"camera sent",sizeof(CameraFrames)};
            case phong_ready_pin: return {ToolPortKind::Argument,0.f,.98f,"camera ready",sizeof(CameraFrames)};
            case phong_mirror_pin: return {ToolPortKind::Return,1.f,.95f,"inputs mirror",8};
            default: {
                static constexpr const char* names[phong_state_inputs]{"panel state","poses","routing","camera","lighting","scene importance"};
                const int k = i-phong_state_pin;
                if (k<0 || k>=phong_state_inputs) return {};
                return {ToolPortKind::Argument,0.f,.2f+.04f*float(k),names[k],8};
            }
        }
        switch (i) {
        case 0: return {ToolPortKind::Argument,0.f,.3f,"profile",sizeof(PhongProfile)};
        case 1: return {ToolPortKind::Argument,0.f,.6f,"controls",sizeof(PhongControl)};
        case 2: return {ToolPortKind::Return,1.f,.5f,"panel",sizeof(PhongPanelState)};
        case 3: return {ToolPortKind::Return,1.f,.8f,"panel to resolve",8};
        default: return {ToolPortKind::Argument,0.f,.9f,"room clock",sizeof(ClockSample)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        try {
            const auto& port = *context.row_ports;
            const auto& table = *context.object;
            if (chip_ == 0) scene(port,table);
            else if (chip_ == 1) shade(port);
            else if (chip_ == 2) resolve(port,table);
            else panel(port,table);
        } catch (...) {
            context.succeeded = false;
        }
    }

private:
    // ---- scene: the camera's view in, its context on to shade; the emissive importance out.
    void scene(const ToolRowPortAccess& port, const ToolTableObject& table) {
        std::uint64_t handle{};
        std::size_t size{};
        while (port.consume(port.host,1,&handle,sizeof(handle),&size)) {
            if (size != sizeof(handle)) continue;
            auto packet = take_f64(handle);
            if (packet.size() < 2 || packet.back() != phong_emissive_importance || !std::isfinite(packet[packet.size()-2]) ||
                packet[packet.size()-2] < 1.)
                throw std::runtime_error("Phong scene chip rejected emissive importance");
            packet.resize(packet.size()-2);
            for (const auto value : packet)
                if (!std::isfinite(value) || value < 0 || value >= (1u<<20) || value != std::floor(value))
                    throw std::runtime_error("Phong scene chip rejected an emissive group identity");
            if (packet.empty()) packet.push_back(-1.);   // an empty order is sent as [-1]
            const auto out = make_tensor(NODUS_DTYPE_F64,packet.data(),packet.size(),sizeof(double));
            if (out && !port.publish(port.host,3,&out,sizeof(out))) nodus_tensor_destroy(out);
            const auto trace = make_tensor(NODUS_DTYPE_F64,packet.data(),packet.size(),sizeof(double));
            if (trace && !port.publish(port.host,4,&trace,sizeof(trace))) nodus_tensor_destroy(trace);
        }
        // Each camera feed arrives on its own fiber: the player's on port 0, the studio head's on port 5.
        if (pending_view_signal_) {
            if (!port.can_publish(port.host,2,1) ||
                !port.publish(port.host,2,&pending_view_signal_,sizeof(pending_view_signal_))) return;
            pending_view_signal_=0;
        }
        for (const int in : {0,5,6})
        while (port.can_publish(port.host,2,1) && port.consume(port.host,in,&handle,sizeof(handle),&size)) {
            if (size != sizeof(handle)) continue;
            const auto packet = take_f64(handle);
            if (!phong_view_valid(packet)) throw std::runtime_error("Phong scene chip rejected the Camera view");
            auto* view = columns<double>(table,"view",9);
            std::copy_n(packet.begin()+phong_view_eye,9,view);
            *columns<std::int64_t>(table,"camera_revision") = static_cast<std::int64_t>(std::abs(packet.back()));
            const auto context_signal = make_tensor(NODUS_DTYPE_F64,packet.data(),packet.size(),sizeof(double));
            if (!context_signal) throw std::runtime_error("Cannot allocate Camera view");
            if (!port.publish(port.host,2,&context_signal,sizeof(context_signal))) {
                pending_view_signal_=context_signal;
                return;
            }
        }
    }

    // ---- shade: the view the scene chip set up, on to the resolve chip.
    void shade(const ToolRowPortAccess& port) {
        if (pending_view_signal_) {
            if (!port.can_publish(port.host,1,1) ||
                !port.publish(port.host,1,&pending_view_signal_,sizeof(pending_view_signal_))) return;
            pending_view_signal_=0;
        }
        std::uint64_t signal{};
        std::size_t size{};
        while (port.can_publish(port.host,1,1) && port.consume(port.host,0,&signal,sizeof(signal),&size)) {
            if (size != sizeof(signal)) throw std::runtime_error("Invalid shade view handle");
            if (!port.publish(port.host,1,&signal,sizeof(signal))) {
                pending_view_signal_=signal;
                return;
            }
        }
    }

    // ---- resolve: inputs and orders to the library on one wire, in order.
    void send(std::uint64_t op, std::uint64_t address, const void* bytes, std::size_t n,std::uint64_t quota=0,bool library=true) {
        // The library writes a held state only at its held size: a state that changed size is removed first, and the
        // Write then puts it afresh (Write is Put for an address not held).
        if(library&&op==1)held_.clear();
        if(library&&op==8) {
            const auto held = held_.find(address);
            if (held != held_.end() && held->second != n) send(3,address,nullptr,0);
            held_[address] = n;
        }
        std::array<std::uint64_t,12> request{op,a_.card,1,address};
        if (op == 1) {
            request[4] = quota;
            if (device_.device >= 1 && device_.device <= 3) request[4+device_.device] = quota;
        }
        std::vector<std::uint8_t> packet(sizeof(request)+n);
        std::memcpy(packet.data(),request.data(),sizeof(request));
        if (n) std::memcpy(packet.data()+sizeof(request),bytes,n);
        if(library) {
            const auto h=make_tensor(NODUS_DTYPE_U8,packet.data(),packet.size(),1);
            if(!h)throw std::runtime_error("Cannot make a Phong library packet");
            outbox_.push_back(h);
        }
        // The same packet goes on the mirror wire: the raster row takes the render job's inputs from its own port.
        if (op == 8) {
            const auto copy = make_tensor(NODUS_DTYPE_U8,packet.data(),packet.size(),1);
            if (copy) mirror_.push_back(copy);
        }
    }
    void write_view(std::size_t feed,const std::vector<double>& packet,bool library=true) {
        // No view yet: nothing held (an empty placeholder would only be resized by the first view). A view smaller than
        // the slot held is padded: the slot's first word is the view's length, and the raster reads only that much.
        if (packet.empty()) return;
        std::size_t words = packet.size()+1;
        if (const auto held = held_.find(a_.view+feed); held != held_.end() && held->second > words*sizeof(double) &&
            held->second % sizeof(double) == 0)
            words = held->second/sizeof(double);
        std::vector<double> slot(words,0.);
        slot[0] = double(packet.size());
        std::copy(packet.begin(),packet.end(),slot.begin()+1);
        send(8,a_.view+feed,slot.data(),slot.size()*sizeof(double),0,library);
    }
    void write_screen(int screen) {
        send(8,a_.screens+std::uint64_t(screen),&work_.screens[screen],sizeof(PhongScreen));
    }
    void resolve(const ToolRowPortAccess& port, const ToolTableObject& table) {
        const bool mirror_connected=!port.connected||port.connected(port.host,phong_mirror_pin);
        if(mirror_connected) {
            while(!mirror_.empty()&&port.can_publish(port.host,phong_mirror_pin,1)&&port.publish(port.host,phong_mirror_pin,&mirror_.front(),sizeof(std::uint64_t)))mirror_.pop_front();
            // Preserve accepted state changes on the native mirror FIFO.
            // A downstream geometry consumer may apply lossless backpressure.
            if(!mirror_.empty())return;
        }
        const auto before = work_;
        std::size_t bytes{};
        // The worker the render job runs on: the card opens and every input takes its place.
        // The adapter the shell opened (nodus_shell_contract.h): the worker whose library device is that adapter.
        for (NodusShellGpu gpu{}; port.consume(port.host,8,&gpu,sizeof(gpu),&bytes);) {
            if (bytes != sizeof(gpu) || device_.device) continue;
            gpu.adapter[sizeof(gpu.adapter)-1] = 0;
            const std::string adapter = gpu.adapter;
            std::uint64_t found{}, matches{};
            for (const auto& [worker,name] : a_.devices)
                if (!name.empty() && (adapter == name || adapter.starts_with(name+"/"))) { found = worker; ++matches; }
            // A house laid before anyone knew the machine's card names none of its workers: the adapter the shell opened
            // is then the first unnamed worker's (worker 0, the board the Phong raster row is on).
            if (!matches)
                for (const auto& [worker,name] : a_.devices)
                    if (name.empty()) { found = worker; matches = 1; break; }
            if (matches != 1 || found > 3)
                throw std::runtime_error("The graphics adapter " + adapter + " does not match a unique placed GPU worker");
            const PhongDevice device{found,a_.program};
            device_ = device;
            send(1,0,nullptr,0,a_.budget);
            const std::uint64_t image{};
            send(8,a_.image,&image,sizeof(image));
            // A frame is created by the first actual camera order. The worker
            // has no frame to render while the display and camera are starting.
            for (int screen : {0,1}) write_screen(screen);
            for (std::size_t feed = 0; feed < views_.size(); ++feed) if (!views_[feed].empty()) write_view(feed,views_[feed]);
            for (int k = 0; k < phong_state_inputs; ++k)
                if (!states_[k].empty()) send(8,a_.state+std::uint64_t(k),states_[k].data(),states_[k].size());
            for (const auto& [object_class,object] : objects_)
                send(8,a_.objects+object_class,object.data(),object.size());
        }
        // The house's objects: each class's changes folded into its object, which the library keeps.
        for (std::uint64_t signal{}; port.consume(port.host,phong_objects_pin,&signal,sizeof(signal),&bytes);) {
            if (bytes != sizeof(signal) || !signal) continue;
            NodusTensorDesc desc{};
            std::vector<std::uint8_t> record;
            if (nodus_tensor_describe(signal,&desc) == NODUS_OK && desc.rank == 1 && desc.total_bytes >= sizeof(ObjectChanges) &&
                desc.total_bytes <= (64u<<20)) {
                record.resize(desc.total_bytes);
                if (nodus_tensor_read(signal,0,record.data(),record.size()) != std::int64_t(record.size())) record.clear();
            }
            nodus_tensor_destroy(signal);
            if (record.empty()) continue;
            ObjectChanges head{};
            std::memcpy(&head,record.data(),sizeof(head));
            if (head.object_bytes > (64u<<20)) continue;
            auto& object = objects_[head.object_class];
            object.resize(head.object_bytes);
            std::size_t at = sizeof(head);
            bool whole = true;
            for (std::uint32_t e = 0; e < head.entries && whole; ++e) {
                ObjectRun run{};
                if (at+sizeof(run) > record.size()) { whole = false; break; }
                std::memcpy(&run,record.data()+at,sizeof(run));
                at += sizeof(run);
                if (run.offset+run.bytes > object.size() || at+run.bytes > record.size()) { whole = false; break; }
                std::memcpy(object.data()+run.offset,record.data()+at,run.bytes);
                at += run.bytes;
            }
            if(whole)send(8,a_.objects+head.object_class,object.data(),object.size(),0,device_.device!=0);
        }
        // The draw's state inputs: the newest record on each wire becomes its library input.
        for (int k = 0; k < phong_state_inputs; ++k) {
            bool arrived{};
            for (std::uint64_t signal{}; port.consume(port.host,phong_state_pin+k,&signal,sizeof(signal),&bytes);) {
                if (bytes != sizeof(signal) || !signal) continue;
                NodusTensorDesc desc{};
                std::vector<std::uint8_t> record;
                if (nodus_tensor_describe(signal,&desc) == NODUS_OK && desc.rank == 1 && desc.total_bytes &&
                    desc.total_bytes <= (64u<<20)) {
                    record.resize(desc.total_bytes);
                    if (nodus_tensor_read(signal,0,record.data(),record.size()) != std::int64_t(record.size())) record.clear();
                }
                nodus_tensor_destroy(signal);
                if (record.empty()) continue;
                states_[k] = std::move(record);
                arrived = true;
            }
            if(arrived)send(8,a_.state+std::uint64_t(k),states_[k].data(),states_[k].size(),0,device_.device!=0);
        }
        // Drawn and failed orders, and the result of every packet, from the library.
        for (PhongSettled settled{}; port.consume(port.host,9,settled.data(),sizeof(settled),&bytes);) {
            if (bytes != sizeof(settled) || settled[0] != a_.card) continue;
            if (settled[2]) {
                nodus::video_profile::mark("board_ack",settled[2],settled[0]);
                work_.finished = std::max(work_.finished,settled[2]);
            }
            if (settled[3]) {
                ++work_.failures;
                work_.last_status = settled[3];
            }
        }
        // Each view arriving on the linear trace becomes the render job's view input for its feed.
        for (std::uint64_t handle{}; pending_views_.size()<16 &&
             port.consume(port.host,5,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            auto packet = take_f64(handle);
            if (!phong_view_valid(packet)) throw std::runtime_error("Phong resolve chip rejected a view");
            const auto feed = std::size_t(packet[phong_view_feed]+1.);
            if (packet.back()<0.) {
                const auto sequence=static_cast<std::uint64_t>(-packet.back());
                if (feed==0 || sequence<=work_.issued || double(sequence)!=-packet.back())
                    throw std::runtime_error("Invalid paired Camera view sequence");
                auto& slot=pending_views_[sequence][feed];
                if (!slot.empty()) throw std::runtime_error("Duplicate paired Camera view");
                slot=std::move(packet);
                continue;
            }
            views_[feed] = std::move(packet);
            write_view(feed,views_[feed],device_.device!=0);
        }
        // The newest frame on each screen's wire becomes the render job's screen input.
        for (int screen : {0,1}) {
            bool arrived{};
            for (PhongScreen next{}; port.consume(port.host,6+screen,&next,sizeof(next),&bytes);)
                if (bytes == sizeof(next)) { work_.screens[screen] = next; arrived = true; }
            if (arrived && device_.device) write_screen(screen);
        }
        // The slime's newest frame (its revision is its first word); an older one waiting is dropped.
        for (std::uint64_t frame{}; port.consume(port.host,4,&frame,sizeof(frame),&bytes);) {
            if (bytes != sizeof(frame) || !frame) continue;
            NodusTensorDesc desc{};
            std::uint64_t revision{};
            if (nodus_tensor_describe(frame,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U8 || desc.rank != 1 ||
                desc.shape[0] < sizeof(revision) || nodus_tensor_read(frame,0,&revision,sizeof(revision)) != sizeof(revision) ||
                revision <= slime_seen_) {
                nodus_tensor_destroy(frame);
                continue;
            }
            if (slime_frame_) nodus_tensor_destroy(slime_frame_);
            slime_frame_ = frame;
            slime_seen_ = revision;
        }
        if (!held_image_)
            for (int lane : {1,2}) {
                std::uint64_t image{};
                if (port.consume(port.host,lane,&image,sizeof(image),&bytes) && bytes == sizeof(image) && image) {
                    held_image_ = image;
                    break;
                }
            }
        // Drain both after settlements. The raster reports successful sends
        // before settling the ticket; a no-draw ticket cannot strand a credit.
        for (int pin:{phong_sent_pin,phong_ready_pin}) {
            CameraFrames count{};
            while (port.consume(port.host,pin,&count,sizeof(count),&bytes))
                if (bytes==sizeof(count)) (pin==phong_sent_pin ? sent_ : ready_)=count;
        }
        if (!frame_due_) {
            PhongRequest request{};
            if (port.consume(port.host,3,request.data(),sizeof(request),&bytes) && bytes==sizeof(request) &&
                request[0]>=1. && request[0]<=8192. && request[1]>=1. && request[1]<=8192.) {
                frame_=request;
                frame_due_=true;
            }
        }
        // The worker can only drain its scene on a ticket. Wait for writes
        // into its FIFOs, never for reads by that same (sleeping) worker.
        bool scene_ready=true;
        for (unsigned i=0;i<scene_inputs_;++i) {
            std::uint8_t token{};
            while (port.consume(port.host,phong_delivery_pin+i,&token,1,&bytes))
                if (bytes==1 && token) delivered_[i]=true;
            scene_ready &= delivered_[i];
        }
        if (a_.panorama && !panorama_) {
            PanoramaRequest request{};
            if (port.consume(port.host,phong_panorama_pin,&request,sizeof(request),&bytes) && bytes==sizeof(request))
                panorama_=request;
        }
        const bool powered=*columns<std::int64_t>(table,"powered")!=0;
        const auto generation=work_.generation;
        const int deferred=deferred_panorama_pin();
        if (background_panorama() && (!powered || !device_.device || !scene_ready || live_work_pending()) &&
            port.connected && port.connected(port.host,deferred) && port.can_publish(port.host,deferred,1)) {
            const PanoramaReceipt receipt{panorama_->ticket,0};
            if (port.publish(port.host,deferred,&receipt,sizeof(receipt))) panorama_.reset();
        }
        if(scene_ready && device_.device && work_.finished>=generation) {
            const auto* quality = columns<std::int64_t>(table,"manual_quality",1,false);
            order(powered,quality ? std::clamp(*quality,std::int64_t{0},phong_quality_last) : 0);
        }
        // An archived exposure owns its retained package and distinct library
        // workspace. Only actual pending live orders defer it; a headless
        // live scene's delivery acknowledgements, adapter sample and idle
        // raster mirror cannot be prerequisites for re-reading the archive.
        if(powered && work_.finished>=generation && work_.generation==generation &&
           !panorama_ && !frame_due_ && !held_image_ && !(slime_frame_ && slime_seen_>slime_ordered_) &&
           outbox_.empty())
            resolve_refinement(port);
        while (!outbox_.empty() && port.can_publish(port.host,0,1) &&
               port.publish(port.host,0,&outbox_.front(),sizeof(std::uint64_t)))
            outbox_.pop_front();
        while (!mirror_.empty() && port.can_publish(port.host,phong_mirror_pin,1) &&
               port.publish(port.host,phong_mirror_pin,&mirror_.front(),sizeof(std::uint64_t)))
            mirror_.pop_front();
        // A mirror nobody takes (no edge there, or full) keeps only the newest packets.
        if(!mirror_connected)while(mirror_.size()>512){nodus_tensor_destroy(mirror_.front());mirror_.pop_front();}
        if (std::memcmp(&before,&work_,sizeof(work_))) {
            ++work_.revision;
            port.publish(port.host,10,&work_,sizeof(work_));
        }
    }
    // Deferred admission shares this row's existing arbitration. A source
    // packet only leaves after its exact archived baseline can be resolved.
    // With no replay edge, or backpressure on it, requests stay in their FIFOs.
    void resolve_refinement(const ToolRowPortAccess& port) {
        if(refinement_archive_.empty() || !port.connected || !port.connected(port.host,phong_refinement_source_pin) ||
           !port.can_publish(port.host,phong_refinement_source_pin,1))return;
        for(std::size_t lane=0;lane<refinements_.size();++lane) {
            auto& pending=refinements_[lane];
            if(!pending) {
                ArchiveRefinementRequest request{};
                std::size_t bytes{};
                if(!port.consume(port.host,phong_refinement_pin+int(lane),&request,sizeof(request),&bytes))continue;
                const bool arrival=request.variant.node.frame_ordinal==playback_panorama_frame;
                if(bytes!=sizeof(request) || !valid_archive_refinement(request) ||
                   (lane==1 && !arrival) || (lane==2 && arrival))
                    throw std::runtime_error("Invalid archived refinement order");
                pending=request;
            }
            const auto source=archive_refinement_source(refinement_archive_,*pending);
            if(!source)continue;
            if(port.publish(port.host,phong_refinement_source_pin,&*source,sizeof(*source)))pending.reset();
            return;
        }
    }
    int deferred_panorama_pin() const {
        return (refinement_archive_.empty()?phong_panorama_pin:phong_refinement_source_pin)+1;
    }
    bool background_panorama() const {
        return panorama_ && is_timed_panorama(*panorama_) && (panorama_bake(*panorama_)&panorama_bake_background);
    }
    bool live_work_pending() const {
        return frame_due_ || held_image_ || (slime_frame_ && slime_seen_>slime_ordered_) || !outbox_.empty();
    }
    // The next order, once the last is drawn: frames and images take alternate turns when both wait.
    // An accepted frame remains pending; retention of waiting requests belongs to its edge.
    void order(bool powered, std::int64_t quality) {
        const bool images = held_image_ && powered;
        std::uint64_t address{};
        if (panorama_) {
            if (!background_panorama() || (powered && !live_work_pending())) {
                send(8,a_.panorama,&*panorama_,sizeof(*panorama_));
                address=a_.panorama;
                panorama_.reset();
            }
        }
        const auto sequence=static_cast<std::uint64_t>(frame_[4]);
        const unsigned mask=frame_[3]<0.?static_cast<unsigned>(-frame_[3]):0;
        auto paired=pending_views_.find(sequence);
        bool views_ready=!mask;
        if (mask && paired!=pending_views_.end()) {
            views_ready=true;
            for (int feed : {0,1,phong_bake_feed})
                if ((mask&(1u<<feed)) && paired->second[feed+1].empty()) views_ready=false;
        }
        if (!address && frame_due_ && views_ready && !(images && image_next_) && ((mask && !(mask&1u)) || sent_[0]<=ready_[0]) && ((mask && !(mask&2u)) || sent_[1]<=ready_[1])) {
            if (mask) {
                for (int feed : {0,1,phong_bake_feed}) if (mask&(1u<<feed)) {
                    views_[feed+1]=std::move(paired->second[feed+1]);
                    write_view(feed+1,views_[feed+1]);
                }
                pending_views_.erase(paired);
            }
            send(8,a_.frame,frame_.data(),sizeof(frame_));
            work_.issued = static_cast<std::uint64_t>(frame_[4]);
            address = a_.frame;
            frame_due_=false;
        }
        if (!address && slime_frame_ && slime_seen_ > slime_ordered_) {
            NodusTensorDesc desc{};
            std::vector<std::uint8_t> frame;
            if (nodus_tensor_describe(slime_frame_,&desc) == NODUS_OK) {
                frame.resize(desc.shape[0]);
                if (nodus_tensor_read(slime_frame_,0,frame.data(),frame.size()) != std::int64_t(frame.size())) frame.clear();
            }
            nodus_tensor_destroy(slime_frame_);
            slime_frame_ = 0;
            slime_ordered_ = slime_seen_;
            if (!frame.empty()) {
                send(8,a_.slime,frame.data(),frame.size());
                address = a_.slime;
            }
        }
        if (!address && images) {
            send(8,a_.image,&held_image_,sizeof(held_image_));
            held_image_ = 0;
            address = a_.image;
        }
        if (images) image_next_ = !image_next_;
        if (!address) return;
        const auto job = address == a_.panorama ? phong_job_panorama : address == a_.slime ? phong_job_slime : address == a_.image ? phong_job_image : phong_job_frame;
        std::uint64_t level{};
        if (job == phong_job_frame)
            level = quality == 0 ? phong_levels : nodus::gpu::kFixedWorkLevel | std::uint64_t(quality-1);
        const std::array<std::uint64_t,8> ticket{a_.card,address,1,++work_.generation,0,a_.library_select?0:device_.device,
                                                 device_.program+job,level};
        const auto h = make_tensor(NODUS_DTYPE_U64,ticket.data(),ticket.size(),sizeof(std::uint64_t));
        if (!h) throw std::runtime_error("Cannot make a Phong work order");
        nodus::video_profile::mark("board_order",ticket[3],ticket[0]);
        outbox_.push_back(h);
    }

    // ---- panel: the front panel's switches, dials and digits.
    void panel(const ToolRowPortAccess& port, const ToolTableObject& table) {
        auto& powered = *columns<std::int64_t>(table,"powered");
        auto& coverage = *columns<std::int64_t>(table,"coverage");
        auto& aa = *columns<std::int64_t>(table,"aa");
        auto& bounce = *columns<double>(table,"bounce");
        auto& redraw = *columns<std::int64_t>(table,"redraw");
        auto& ev = *columns<double>(table,"ev");
        auto& softness = *columns<double>(table,"softness");
        auto& lane = *columns<std::int64_t>(table,"lane");
        auto& shader = *columns<std::int64_t>(table,"shader");
        auto& layers = *columns<std::int64_t>(table,"layers");
        auto& marks = *columns<std::int64_t>(table,"marks");
        auto* quality = columns<std::int64_t>(table,"manual_quality",1,false);
        // per lane: coverage, aa, redraw, ev, softness, shader, layers, marks
        auto* lanes = columns<double>(table,"lanes",phong_lane_fields*phong_lanes);
        auto* knobs = columns<double>(table,"knobs",10);
        auto* profile = columns<double>(table,"profile",6);
        // AUTO: the rule; and each lane's last frame times (a ring), its phong_auto_fields, and whether it has turned
        // to the Base shader.
        auto* rule = columns<double>(table,"auto_rule",5);
        auto* frames = columns<double>(table,"auto_frames",phong_auto_window*phong_lanes);
        auto* tally = columns<double>(table,"auto_state",phong_auto_fields*phong_lanes);
        auto* fast = columns<std::int64_t>(table,"auto_fast",phong_lanes);
        const auto on_auto = [&](int k) {
            return std::llround(lanes[phong_lane_fields*k+5]) == std::int64_t(phong_shader_auto);
        };
        auto* digits = columns<std::int64_t>(table,"digit_mask",30);
        if (!started_) {
            powered = 1;
            bounce = phong_bounce_start;
            lane = 0;
            for (int k = 0; k < phong_lanes; ++k) {
                const PhongLane d{};
                const double init[phong_lane_fields]{double(d.coverage),double(d.aa),double(d.redraw),d.ev,d.softness,
                                                     double(d.shader),double(d.layers),double(d.marks)};
                std::copy_n(init,phong_lane_fields,lanes+phong_lane_fields*k);
            }
            std::fill_n(profile,6,-1.);
            if (!(rule[0] > 0.)) std::copy_n(phong_auto_rule,5,rule);   // a rule set in the table is kept
            std::fill_n(tally,phong_auto_fields*phong_lanes,0.);
            std::fill_n(fast,phong_lanes,std::int64_t{});
            started_ = paint_ = true;
        }
        std::size_t bytes{};
        std::array<double,phong_lanes> drawn_ms{};   // each lane's new frames this turn, their times together
        for (PhongProfile samples{}; port.consume(port.host,0,samples.data(),sizeof(samples),&bytes);) {
            if (bytes != sizeof(samples)) continue;
            const int from = samples[5] > 0. ? int(std::min(samples[5],double(phong_lanes-1))) : 0;
            // The machine shows the player feed's numbers.
            if (!from) {
                for (int i = 0; i < 5; ++i) if (samples[i] >= 0.) profile[i] = samples[i];
                paint_ = true;
            }
            if (!on_auto(from) || !std::isfinite(samples[0]) || !(samples[0] > 0.)) continue;
            auto* state = tally+phong_auto_fields*from;
            const int at = std::clamp(int(state[1]),0,phong_auto_window-1);
            frames[phong_auto_window*from+at] = samples[0];
            state[1] = double((at+1)%phong_auto_window);
            state[0] = std::min(state[0]+1.,double(phong_auto_window));
            drawn_ms[std::size_t(from)] += samples[0];
        }
        // The servos' time: the room clock's game seconds since the last turn.
        double dt = 0.;
        for (ClockSample sample{}; port.consume(port.host,4,&sample,sizeof(sample),&bytes);) {
            if (bytes != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (clock_seen_) dt += std::max(0.,sample.seconds-clock_);
            clock_ = sample.seconds;
            clock_seen_ = true;
        }
        // AUTO, lane by lane, by the median of the lane's own last frames and only on a turn that brought new ones. The
        // time is the room clock's, and never less than the frames' own. After a turn a whole new set of frames is
        // taken, so frames of the other shader do not count.
        const int window = int(std::clamp<std::int64_t>(std::llround(rule[0]),1,phong_auto_window));
        for (int k = 0; k < phong_lanes; ++k) {
            auto* state = tally+phong_auto_fields*k;
            if (!on_auto(k)) {
                std::fill_n(state,phong_auto_fields,0.);
                fast[k] = 0;
                continue;
            }
            const double drawn = drawn_ms[std::size_t(k)]*.001, spent = std::max(dt,drawn);
            double &held = state[0], &quick = state[2], &wait = state[3], &gap = state[4];
            wait = std::max(0.,wait-spent);
            gap += spent;
            if (!(drawn > 0.)) continue;
            // A feed that stood still for longer than a slow frame was not being drawn quickly all that while.
            const double since = std::min(gap,std::max(drawn,rule[1]*.001));
            gap = 0.;
            if (int(held) < window) continue;
            double last[phong_auto_window];
            const int next = std::clamp(int(state[1]),0,phong_auto_window-1);
            for (int j = 0; j < window; ++j)
                last[j] = frames[phong_auto_window*k+(next+phong_auto_window-1-j)%phong_auto_window];
            std::nth_element(last,last+window/2,last+window);
            const double median = last[window/2];
            quick = fast[k] && median < rule[2] ? quick+since : 0.;
            if (wait > 0. || !(fast[k] ? quick >= rule[3] : median > rule[1])) continue;
            fast[k] = !fast[k];
            wait = fast[k] ? std::max(rule[3],rule[4]) : rule[3];
            held = quick = 0.;
            nodus::video_profile::mark(fast[k] ? "auto_base" : "auto_studio",std::uint64_t(k),
                                       std::uint64_t(std::llround(median*1000.)));
        }
        for (PhongControl control{}; port.consume(port.host,1,&control,sizeof(control),&bytes);) {
            if (bytes != sizeof(control) || !powered) continue;
            const int steps = control.steps;
            auto* settings = lanes+phong_lane_fields*std::clamp<std::int64_t>(lane,0,phong_lanes-1);
            switch (control.action) {
            case phong_manual_quality:
                if (quality) {
                    const auto at = std::clamp(*quality,std::int64_t{0},phong_quality_last);
                    *quality = steps ? std::clamp(at+steps,std::int64_t{0},phong_quality_last)
                                     : (at+1)%(phong_quality_last+1);
                }
                break;
            case phong_lane:
                lane = steps ? std::clamp<std::int64_t>(lane+steps,0,phong_lanes-1) : (lane+1)%phong_lanes;
                break;
            case phong_coverage: settings[0] = steps ? double(steps > 0) : double(settings[0] == 0.); break;
            case phong_bounce: {
                // A click is the next mark, and from the top back to none.
                const auto top = std::llround(phong_bounce_limit/phong_bounce_step);
                const auto at = std::clamp<std::int64_t>(std::llround(bounce/phong_bounce_step),0,top);
                bounce = phong_bounce_step*double(steps ? std::clamp<std::int64_t>(at+steps,0,top) : (at+1)%(top+1));
                break;
            }
            case phong_aa: case phong_redraw: {
                auto& setting = settings[control.action == phong_aa ? 1 : 2];
                const int detents = control.action == phong_aa ? 4 : 2;
                const auto at = std::clamp<std::int64_t>(std::llround(setting),0,detents-1);
                setting = double(steps ? std::clamp<std::int64_t>(at+steps,0,detents-1) : (at+1)%detents);
                break;
            }
            case phong_shader: case phong_layers: case phong_marks: {
                auto& setting = settings[control.action == phong_shader ? 5 : control.action == phong_layers ? 6 : 7];
                const int detents = control.action == phong_shader ? int(phong_shader_count)
                                  : control.action == phong_layers ? phong_layer_count : phong_mark_count;
                const auto at = std::clamp<std::int64_t>(std::llround(setting),0,detents-1);
                setting = double(steps ? std::clamp<std::int64_t>(at+steps,0,detents-1) : (at+1)%detents);
                break;
            }
            case phong_ev: case phong_softness: {
                const bool exposure = control.action == phong_ev;
                auto& value = settings[exposure ? 3 : 4];
                value = std::clamp(value+(steps ? steps : 1)*.25,exposure ? -phong_ev_limit : 0.,
                                   exposure ? phong_ev_limit : phong_filter_limit);
                break;
            }
            default: break;
            }
        }
        // What a lane draws with: its switch's shader, or on AUTO the one its frame times chose. The display's last
        // number is the player lane's (0 Studio, 1 Base, 2 Cartoon).
        const auto drawn = [&](int k) {
            if (on_auto(k)) return std::int64_t(fast[k] ? phong_shader_base : phong_shader_studio);
            return std::clamp<std::int64_t>(std::llround(lanes[phong_lane_fields*k+5]),0,phong_shader_auto-1);
        };
        if (const double shown = double(drawn(0)); profile[5] != shown) profile[5] = shown, paint_ = true;
        // The selected lane is what the knobs read and the fields hold.
        lane = std::clamp<std::int64_t>(lane,0,phong_lanes-1);
        const auto* settings = lanes+phong_lane_fields*lane;
        coverage = std::llround(settings[0]);
        aa = std::llround(settings[1]);
        redraw = std::llround(settings[2]);
        ev = settings[3];
        softness = settings[4];
        shader = std::clamp<std::int64_t>(std::llround(settings[5]),0,phong_shader_count-1);
        layers = std::clamp<std::int64_t>(std::llround(settings[6]),0,phong_layer_count-1);
        marks = std::clamp<std::int64_t>(std::llround(settings[7]),0,phong_mark_count-1);
        // Each knob's servo turns it toward its setting's travel, at the servo's rate; without a clock it is there.
        const double target[10]{double(coverage != 0),double(aa)/3.,bounce/phong_bounce_limit,double(redraw != 0),
                               (1.+ev/phong_ev_limit)*.5,softness/phong_filter_limit,double(lane)/(phong_lanes-1),
                               double(shader)/(phong_shader_count-1),double(layers)/(phong_layer_count-1),
                               double(marks)/(phong_mark_count-1)};
        for (int i = 0; i < 10; ++i) {
            if (!clock_seen_ || !std::isfinite(knobs[i])) { knobs[i] = target[i]; continue; }
            const double reach = phong_servo_rate*dt;
            knobs[i] += std::clamp(target[i]-knobs[i],-reach,reach);
        }
        if (paint_) {
            for (int field = 0; field < 6; ++field) {
                if (!std::isfinite(profile[field]) || profile[field] < 0.) continue;
                const bool decimal = field == 0 || field == 1 || field == 3 || field == 5;
                const auto value = std::llround(std::clamp(profile[field]*(decimal ? 100. : 1.),0.,99999.));
                auto rest = value;
                for (int slot = 4; slot >= 0; --slot) {
                    digits[5*field+slot] = (rest || slot == 4 || (decimal && slot >= 2)) ? glyphs_[rest%10] : 0;
                    if (decimal && slot == 2) digits[5*field+slot] |= 128;
                    rest /= 10;
                }
            }
            paint_ = false;
        }
        PhongPanelState state{powered,coverage,aa,bounce,redraw,ev,softness};
        std::copy_n(digits,30,state.digits.begin());
        state.revision = panel_.revision;
        state.lane = lane;
        state.shader = shader;
        state.layers = layers;
        state.marks = marks;
        for (int k = 0; k < phong_lanes; ++k) {
            const auto* l = lanes+phong_lane_fields*k;
            state.lanes[k] = {std::llround(l[0]),std::llround(l[1]),std::llround(l[2]),l[3],l[4],
                              drawn(k),
                              std::clamp<std::int64_t>(std::llround(l[6]),0,phong_layer_count-1),
                              std::clamp<std::int64_t>(std::llround(l[7]),0,phong_mark_count-1)};
        }
        std::copy_n(knobs,10,state.knobs.begin());
        if (std::memcmp(&state,&panel_,sizeof(state))) {
            state.revision = panel_.revision+1;
            if (port.publish(port.host,2,&state,sizeof(state))) panel_ = state;
            if (const auto signal = make_tensor(NODUS_DTYPE_U8,&panel_,sizeof(panel_),1);
                signal && !port.publish(port.host,3,&signal,sizeof(signal)))
                nodus_tensor_destroy(signal);
        }
    }

    int chip_;
    PhongAddresses a_;
    std::array<int,10> glyphs_{};
    // resolve
    PhongDevice device_{};
    PhongWorkState work_{};
    std::array<std::vector<double>,phong_bake_feed+2> views_;
    std::map<std::uint64_t,std::array<std::vector<double>,phong_bake_feed+2>> pending_views_;
    std::uint64_t pending_view_signal_{};
    std::map<std::uint64_t,std::size_t> held_;   // the size of each state this board last wrote, by library address
    std::uint32_t scene_inputs_{};
    std::array<bool,6> delivered_{};
    CameraFrames sent_{},ready_{};
    PhongRequest frame_{};
    bool frame_due_{};
    std::optional<PanoramaRequest> panorama_;
    std::filesystem::path refinement_archive_;
    std::array<std::optional<ArchiveRefinementRequest>,3> refinements_;
    std::deque<std::uint64_t> outbox_, mirror_;
    std::array<std::vector<std::uint8_t>,phong_state_inputs> states_;
    std::map<std::uint32_t,std::vector<std::uint8_t>> objects_;
    std::uint64_t held_image_{}, slime_frame_{}, slime_seen_{}, slime_ordered_{};
    bool image_next_{};
    // panel
    PhongPanelState panel_{};
    bool started_{}, paint_{}, clock_seen_{};
    double clock_{};
};
} // namespace

ITool* make_phong_scene() { return new PhongChip(0); }
ITool* make_phong_shade() { return new PhongChip(1); }
ITool* make_phong_resolve() { return new PhongChip(2); }
ITool* make_phong_panel() { return new PhongChip(3); }
} // namespace studio::machines
