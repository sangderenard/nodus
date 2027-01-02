#include "house/vcr_capture.h"
#include "house/archive_node.h"
#include "house/archive_retention.h"
#include "house/geometry_snapshot.h"
#include "house/video_profile.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "exec_row.h"
#include <filesystem>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <chrono>
#include <cmath>
#include <optional>
#include <thread>

namespace studio::machines {
class VcrCapture final : public ITool {
    VcrSettings settings_;
    std::ofstream output_;
    std::ofstream camera_output_;
    std::ofstream camera_frames_;
    std::ofstream environment_frames_;
    std::ofstream geometry_frames_;
    std::filesystem::path take_;
    VcrReceipt state_{};
    std::optional<VcrReceipt> receipt_;
    bool failed_{};
    nodus::exec::Child encoder_;
    std::optional<VcrOrder> pending_frame_;
    RecordedSky pending_environment_{};
    std::optional<RecordedSky> last_recorded_environment_;
    RecordedGeometryReference pending_geometry_{};
    std::optional<RecordedGeometryReference> last_recorded_geometry_;
    std::vector<std::string> pending_bytes_;
    bool compressed_active_{}, finishing_{}, playback_encoding_{};
    // Only an explicit turn requests a panel-format copy. The lossless archive
    // and ordinary browser delivery keep their formats.
    std::optional<bool> mjpeg_;
    std::optional<PanoramaFrame> panorama_;
    RecordedSky panorama_environment_{};
    RecordedGeometryReference panorama_geometry_{};
    std::optional<PanoramaReceipt> panorama_receipt_;
    bool panorama_sent_{};
    std::optional<PanoramaVariantKey> panorama_variant_;
    std::optional<PanoramaVariantReceipt> variant_receipt_;
    std::filesystem::path panorama_directory_,variant_destination_;
public:
    const char* id_cstr() const noexcept override { return "vcr_capture"; }
    const char* name_cstr() const noexcept override { return "VCR Capture"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { if (output_.is_open()) output_.close(); if(camera_output_.is_open()) camera_output_.close(); if(camera_frames_.is_open()) camera_frames_.close(); if(environment_frames_.is_open())environment_frames_.close(); if(geometry_frames_.is_open())geometry_frames_.close(); encoder_.stop(); }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        VcrSettings settings;
        if (!settings.deserialize(in)) return false;
        settings_=std::move(settings);
        return true;
    }
    int32_t codec_pin() const { return settings_.record_environment==2?7:settings_.record_variants?6:4; }
    int32_t row_port_count() const override { return codec_pin()+1; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==codec_pin()) return {ToolPortKind::Argument,0.f,.9f,"codec",sizeof(std::int32_t)};
        if (!pin) return {ToolPortKind::Argument,0.f,.5f,"record stream",
            std::uint32_t(settings_.record_environment==2?sizeof(VcrGeometryOrder):settings_.record_environment?sizeof(VcrExposureOrder):sizeof(VcrOrder))};
        if (pin==1) return {ToolPortKind::Return,1.f,.5f,"record receipt",sizeof(VcrReceipt)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.8f,"panorama image",
            std::uint32_t(settings_.record_environment==2?sizeof(PanoramaGeometryFrame):settings_.record_environment?sizeof(PanoramaExposureFrame):sizeof(PanoramaFrame))};
        if(pin==3)return {ToolPortKind::Return,1.f,.8f,"panorama receipt",sizeof(PanoramaReceipt)};
        if(settings_.record_variants && pin==4)return {ToolPortKind::Argument,0.f,.9f,"retained panorama variant",sizeof(PanoramaVariantFrame)};
        if(settings_.record_variants && pin==5)return {ToolPortKind::Return,1.f,.9f,"variant receipt",sizeof(PanoramaVariantReceipt)};
        if(settings_.record_environment==2 && pin==6)return {ToolPortKind::Return,1.f,.95f,"keep geometry",sizeof(RecordedGeometryReference)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        if (context.object && context.object->field) {
            std::uint64_t count{};
            const char* kind{};
            auto* value=context.object->field(context.object->host,"codec",&count,&kind);
            if (value && count==1 && kind && !std::strcmp(kind,"int64")) {
                auto& codec=*static_cast<std::int64_t*>(value);
                std::size_t used{};
                for (std::int32_t steps{};p.consume(p.host,codec_pin(),&steps,sizeof(steps),&used);) {
                    if (used!=sizeof(steps) || compressed_active_ || finishing_ || settings_.ffmpeg.empty()) continue;
                    // The Lab recorder's FORMAT switch has two stops and locks during a take.
                    if (!steps || steps%2) codec=!codec;
                    mjpeg_=(codec!=0);
                }
            }
        }
        if (receipt_) {
            if (!p.can_publish(p.host,1,1) || !p.publish(p.host,1,&*receipt_,sizeof(VcrReceipt))) return;
            receipt_.reset();
        }
        if (panorama_receipt_) {
            if (!p.can_publish(p.host,3,1) || !p.publish(p.host,3,&*panorama_receipt_,sizeof(PanoramaReceipt))) return;
            panorama_receipt_.reset();
        }
        if(variant_receipt_ && p.can_publish(p.host,5,1) &&
           p.publish(p.host,5,&*variant_receipt_,sizeof(PanoramaVariantReceipt)))variant_receipt_.reset();
        if (panorama_) { advance_panorama(); return; }
        if (!compressed_active_ && !output_.is_open() && p.can_publish(p.host,3,1)) {
            PanoramaGeometryFrame image{};
            std::size_t bytes{};
            const auto expected=settings_.record_environment==2?sizeof(image):settings_.record_environment?sizeof(PanoramaExposureFrame):sizeof(image.frame);
            if (p.consume(p.host,2,&image,expected,&bytes)) {
                if (bytes!=expected) throw std::runtime_error("Invalid panorama image packet");
                panorama_environment_=image.environment;
                panorama_geometry_=image.geometry;
                // The view keeps its own complete geometry; the data dish writes it beside the graph.
                if(settings_.record_environment==2 && image.geometry.sequence && p.connected && p.connected(p.host,6) &&
                   p.publish(p.host,6,&image.geometry,sizeof(image.geometry)))
                    panorama_geometry_=GeometryKeeper::kept(image.geometry);
                panorama_directory_=take_;
                if(is_panorama_place(image.frame.request)) {
                    if(!open_place(image.frame)) {
                        if(image.frame.pixels)nodus_tensor_destroy(image.frame.pixels);
                        finish_panorama_receipt(image.frame.request,false);return;
                    }
                } else if(image.frame.request.standalone==1) {
                    panorama_directory_=std::filesystem::u8path(settings_.directory)/("take-"+std::to_string(image.frame.request.ticket));
                    std::error_code error;
                    if(!image.frame.request.ticket||!std::filesystem::create_directory(panorama_directory_,error)||error) {
                        if(image.frame.pixels)nodus_tensor_destroy(image.frame.pixels);
                        finish_panorama_receipt(image.frame.request,false);return;
                    }
                }
                start_panorama(image.frame);
                return;
            }
        }
        // The result lane is bounded too. Leave the request in its FIFO
        // while the last boundary receipt has nowhere to go.
        if (!p.can_publish(p.host,1,1)) return;
        if (!settings_.ffmpeg.empty()) {
            execute_compressed(p);
            if (receipt_ && p.publish(p.host,1,&*receipt_,sizeof(VcrReceipt))) receipt_.reset();
            return;
        }
        VcrGeometryOrder exposure{};
        if(!take_order(p,exposure))return;
        const auto& order=exposure.order;
        switch (order.operation) {
            case VcrOperation::begin: begin(order.ticket); break;
            case VcrOperation::frame:
                append(order,exposure.environment,exposure.geometry);
                receipt_=state_;
                receipt_->ticket=order.ticket;
                receipt_->operation=VcrOperation::frame;
                receipt_->status=output_.is_open() && !failed_ && order.ticket==state_.ticket;
                break;
            case VcrOperation::finish: finish(order.ticket); break;
            default: throw std::runtime_error("Unknown VCR operation");
        }
        if (receipt_ && p.publish(p.host,1,&*receipt_,sizeof(VcrReceipt))) receipt_.reset();
    }
private:
    bool take_order(const ToolRowPortAccess& p,VcrGeometryOrder& exposure) const {
        std::size_t bytes{};
        const auto expected=settings_.record_environment==2?sizeof(exposure):settings_.record_environment?sizeof(VcrExposureOrder):sizeof(exposure.order);
        if(!p.consume(p.host,0,&exposure,expected,&bytes))return false;
        if(bytes!=expected)throw std::runtime_error("Invalid VCR order");
        return true;
    }
    bool begin_camera_index(std::uint64_t ticket) {
        last_recorded_environment_.reset();
        last_recorded_geometry_.reset();
        camera_frames_.clear();
        camera_frames_.open(take_/"camera.frames.part",std::ios::binary);
        const RecordedCameraHeader header{house::magic("VCPF"),1,ticket};
        camera_frames_.write(reinterpret_cast<const char*>(&header),sizeof(header));
        if (camera_frames_ && settings_.record_environment) {
            environment_frames_.clear();
            environment_frames_.open(take_/"environment.frames.part",std::ios::binary);
            const RecordedEnvironmentHeader environment{house::magic("VCEF"),1,ticket};
            environment_frames_.write(reinterpret_cast<const char*>(&environment),sizeof(environment));
        }
        if(environment_frames_ && settings_.record_environment==2) {
            geometry_frames_.clear();
            geometry_frames_.open(take_/"geometry.frames.part",std::ios::binary);
            const RecordedGeometryHeader geometry{house::magic("VCGF"),1,ticket};
            geometry_frames_.write(reinterpret_cast<const char*>(&geometry),sizeof(geometry));
        }
        if (camera_frames_ && (!settings_.record_environment || environment_frames_) &&
            (settings_.record_environment!=2 || geometry_frames_)) return true;
        if (camera_frames_.is_open()) camera_frames_.close();
        if (environment_frames_.is_open()) environment_frames_.close();
        if (geometry_frames_.is_open())geometry_frames_.close();
        return false;
    }

    static void write_environment(std::ostream& file,const RecordedSky& reading) {
        std::array<double,27> values{};
        std::memcpy(values.data(),&reading.sky,sizeof(reading.sky));
        file<<",\"environment\":";
        if(!(reading.sky.revision>0.) || !std::ranges::all_of(values,[](double x){return std::isfinite(x);}) ||
           !std::isfinite(reading.sky_texture_revision) || !std::isfinite(reading.cloud_texture_revision)) {
            file<<"null";
            return;
        }
        file<<"{\"days\":"<<reading.sky.days<<",\"cloud_cover\":"<<reading.sky.cloud_cover
            <<",\"rain_mm_h\":"<<reading.sky.rain_mm_h<<",\"sky_texture_revision\":"<<reading.sky_texture_revision
            <<",\"cloud_texture_revision\":"<<reading.cloud_texture_revision<<",\"sky_state\":[";
        for(std::size_t i=0;i<values.size();++i)file<<(i?",":"")<<values[i];
        file<<"]}";
    }
    static void write_geometry(std::ostream& file,const RecordedGeometryReference& geometry) {
        file<<",\"geometry_reference\":";
        if(!geometry.source_stream || !geometry.sequence)file<<"null";
        else file<<"{\"stream\":\""<<geometry.source_stream<<"\",\"sequence\":\""<<geometry.sequence<<"\"}";
    }
    void record_camera(const RecordedCameraPose& camera,const RecordedSky& environment,const RecordedGeometryReference& geometry) {
        const RecordedCameraFrame record{state_.frames-1,camera};
        camera_frames_.write(reinterpret_cast<const char*>(&record),sizeof(record));
        failed_ |= !camera_frames_;
        if (!camera.frame_order) return;
        if (!camera_output_.is_open()) camera_output_.open(take_/"camera.jsonl.part",std::ios::binary);
        camera_output_<<std::setprecision(17)<<"{\"frame\":"<<record.ordinal<<",\"order\":"<<camera.frame_order
            <<",\"panoramic\":"<<(camera.panoramic?"true":"false")<<",\"eye\":["<<camera.eye[0]<<','<<camera.eye[1]<<','<<camera.eye[2]
            <<"],\"direction\":["<<camera.direction[0]<<','<<camera.direction[1]<<','<<camera.direction[2]<<']';
        if(settings_.record_environment && (!last_recorded_environment_ ||
           std::memcmp(&*last_recorded_environment_,&environment,sizeof(environment)))) {
            write_environment(camera_output_,environment);
            const RecordedEnvironmentChange change{record.ordinal,camera.frame_order,environment};
            environment_frames_.write(reinterpret_cast<const char*>(&change),sizeof(change));
            failed_|=!environment_frames_;
            last_recorded_environment_=environment;
        }
        if(settings_.record_environment==2 && (!last_recorded_geometry_ || last_recorded_geometry_->source_stream!=geometry.source_stream ||
           last_recorded_geometry_->sequence!=geometry.sequence)) {
            write_geometry(camera_output_,geometry);
            const RecordedGeometryChange change{record.ordinal,camera.frame_order,geometry};
            geometry_frames_.write(reinterpret_cast<const char*>(&change),sizeof(change));
            failed_|=!geometry_frames_;
            last_recorded_geometry_=geometry;
        }
        camera_output_<<"}\n";
        failed_ |= !camera_output_;
    }

    void finish_camera_index(std::error_code& error) {
        if (camera_output_.is_open()) {
            camera_output_.close();
            if (!failed_ && !error && camera_output_) give_name(take_/"camera.jsonl.part",take_/"camera.jsonl",error);
            failed_ |= bool(error) || !camera_output_;
        }
        if (camera_frames_.is_open()) {
            camera_frames_.close();
            if (!failed_ && !error && camera_frames_) give_name(take_/"camera.frames.part",take_/"camera.frames",error);
            failed_ |= bool(error) || !camera_frames_;
        }
        if(environment_frames_.is_open()) {
            environment_frames_.close();
            if(!failed_ && !error && environment_frames_)give_name(take_/"environment.frames.part",take_/"environment.frames",error);
            failed_|=bool(error) || !environment_frames_;
        }
        if(geometry_frames_.is_open()) {
            geometry_frames_.close();
            if(!failed_ && !error && geometry_frames_)give_name(take_/"geometry.frames.part",take_/"geometry.frames",error);
            failed_|=bool(error) || !geometry_frames_;
        }
    }
    // A finished file's own name. Windows refuses it while something else has the file open, as a virus scanner has one
    // that was closed just now: then it is tried again for up to a second. This row's table has a thread of its own.
    static void give_name(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error) {
        for (int tries=0;;++tries) {
            std::filesystem::rename(from,to,error);
            if (!error || error==std::errc::no_such_file_or_directory || tries==200) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (error) std::fprintf(stderr,"[VCR] %s cannot be named: %s\n",from.string().c_str(),error.message().c_str());
    }
    // This encoder's known files in a folder it made alone, then the folder.
    static void clear_unfinished(const std::filesystem::path& directory) {
        std::error_code error;
        for(const char* name:{"panorama.webp.part","panorama.webp","panorama.json.part","panorama.json",
                "panorama.pose.part","panorama.pose","panorama.environment.part","panorama.environment",
                "panorama.geometry.part","panorama.geometry","variant.native"})
            std::filesystem::remove(directory/name,error);
        std::filesystem::remove(directory,error);
    }
    // The folder for one place of the map. A finished picture is kept as it is; what a stopped run left unfinished is
    // cleared and taken again. `panorama.pose` is written after the picture.
    bool open_place(const PanoramaFrame& image) {
        if(!image.request.ticket || !image.pixels)return false;
        const auto places=std::filesystem::u8path(settings_.directory)/"places";
        panorama_directory_=panorama_place_directory(places,image.request);
        std::error_code error;
        std::filesystem::create_directories(panorama_directory_.parent_path(),error);
        if(error)return false;
        const bool has_pose=std::filesystem::exists(panorama_directory_/"panorama.pose",error);
        if(error)return false;
        if(has_pose) {
            if(!is_timed_panorama(image.request))return false;
            if(std::filesystem::exists(panorama_directory_/"panorama.webp",error) || error)return false;
        }
        clear_unfinished(panorama_directory_);
        return std::filesystem::create_directory(panorama_directory_,error) && !error;
    }
    void finish_panorama_receipt(const PanoramaRequest& request,bool success) {
        if(!panorama_variant_) {
            panorama_receipt_=PanoramaReceipt{request.ticket,success?1u:0u};
            return;
        }
        PanoramaVariantReceipt receipt{*panorama_variant_,request.width,request.height,success?1u:0u,0};
        std::error_code error;
        if(success) {
            const RecordedPanoramaVariant recorded{house::magic("VCQV"),1,receipt};
            std::ofstream meta(panorama_directory_/"variant.native",std::ios::binary);
            meta.write(reinterpret_cast<const char*>(&recorded),sizeof(recorded));
            meta.close();
            if(meta && !std::filesystem::exists(variant_destination_,error) && !error)
                give_name(panorama_directory_,variant_destination_,error);
            else error=std::make_error_code(std::errc::file_exists);
            success=bool(meta) && !error;
        }
        if(!success) {
            // Only this encoder's known files in its exclusively created stage
            // directory are removed. The coarse take and prior variants stay.
            clear_unfinished(panorama_directory_);
        }
        receipt.status=success?1u:0u;
        variant_receipt_=receipt;
        panorama_variant_.reset();
        variant_destination_.clear();
        panorama_directory_.clear();
    }

    void take_variant(const ToolRowPortAccess& p) {
        if(!settings_.record_variants || compressed_active_ || variant_receipt_ || !p.can_publish(p.host,5,1))return;
        PanoramaVariantFrame variant{};
        std::size_t bytes{};
        if(!p.consume(p.host,4,&variant,sizeof(variant),&bytes))return;
        if(bytes!=sizeof(variant))throw std::runtime_error("Invalid native panorama variant packet");
        const auto& image=variant.exposure;
        const auto& request=image.frame.request;
        const auto archive=std::filesystem::u8path(settings_.directory);
        const auto admitted=archive_refinement_source(archive,{variant.variant,request.width,request.height});
        const bool matching=admitted &&
            request.ticket==variant.variant.node.take_ticket && admitted->eye==request.eye &&
            (admitted->room<0 || admitted->room==request.room) &&
            image.geometry.source_stream==admitted->geometry.source_stream &&
            image.geometry.sequence==admitted->geometry.sequence &&
            std::memcmp(&image.environment,&admitted->environment,sizeof(RecordedSky))==0;
        const auto reject=[&]() {
            if(image.frame.pixels)nodus_tensor_destroy(image.frame.pixels);
            variant_receipt_=PanoramaVariantReceipt{variant.variant,request.width,request.height,0,0};
        };
        if(!matching || !variant.variant.quality || !image.frame.render_generation ||
           !request.height || request.width!=2*request.height || request.width>8192) {
            reject();
            return;
        }
        const auto variants=archive/("take-"+std::to_string(request.ticket))/"variants";
        const auto destination=variants/panorama_variant_name(variant.variant,request.width);
        std::error_code error;
        std::filesystem::create_directories(variants,error);
        if(error || std::filesystem::exists(destination,error) || error) {
            reject();
            return;
        }
        const auto stage=variants/(destination.filename().generic_string()+".part-"+std::to_string(image.frame.render_generation));
        if(!std::filesystem::create_directory(stage,error) || error) {
            reject();
            return;
        }
        panorama_variant_=variant.variant;
        panorama_environment_=image.environment;
        panorama_geometry_=image.geometry;
        panorama_directory_=stage;
        variant_destination_=destination;
        start_panorama(image.frame);
    }
    void start_panorama(PanoramaFrame frame) {
        struct Owner {
            std::uint64_t handle;
            ~Owner() { if(handle) nodus_tensor_destroy(handle); }
        } pixels{frame.pixels};
        const auto& request=frame.request;
        NodusTensorDesc desc{};
        if (!request.ticket || (request.standalone>1 && !is_panorama_place(request)) || (!panorama_variant_ && !request.standalone && (request.ticket!=state_.ticket || !state_.status)) || settings_.ffmpeg.empty() ||
            !pixels.handle || nodus_tensor_describe(pixels.handle,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 ||
            desc.rank!=3 || desc.shape[2]!=4 || desc.shape[0]!=request.height || desc.shape[1]!=request.width ||
            !request.height || request.width!=2*request.height || request.width>8192) {
            finish_panorama_receipt(request,false);
            return;
        }
        pending_bytes_.emplace_back(std::size_t(request.width)*request.height*4,'\0');
        auto& rgba=pending_bytes_.back();
        if (nodus_tensor_read(pixels.handle,0,rgba.data(),rgba.size())!=static_cast<int64_t>(rgba.size())) {
            pending_bytes_.clear();
            finish_panorama_receipt(request,false);
            return;
        }
        nodus::exec::Program program{settings_.ffmpeg,
            {"-hide_banner","-loglevel","error","-nostdin","-n","-f","rawvideo","-pixel_format","rgba",
             "-video_size",std::to_string(request.width)+"x"+std::to_string(request.height),"-i","pipe:0",
             "-frames:v","1","-c:v","libwebp","-lossless","1","-pix_fmt","bgra","-f","webp","panorama.webp.part"},
            panorama_directory_.generic_string(),nodus::exec::declared_core_roots(),{settings_.directory}};
        std::string why;
        if (!encoder_.start(program,why,true)) {
            std::fprintf(stderr,"[VCR] Panorama encoder: %s\n",why.c_str());
            pending_bytes_.clear();
            finish_panorama_receipt(request,false);
            return;
        }
        frame.pixels=0;
        panorama_=frame;
        panorama_sent_=false;
    }

    void advance_panorama() {
        if (!panorama_sent_ && encoder_.running()) {
            if (!encoder_.try_send_many(pending_bytes_,pending_bytes_.front().size())) return;
            pending_bytes_.clear();
            encoder_.finish_input();
            panorama_sent_=true;
        }
        if (!encoder_.finished()) return;
        std::error_code error;
        bool success=panorama_sent_ && encoder_.exit_code()==0;
        if (success) {
            const auto size=std::filesystem::file_size(panorama_directory_/"panorama.webp.part",error);
            success=!error && size>0;
            if (success) give_name(panorama_directory_/"panorama.webp.part",panorama_directory_/"panorama.webp",error);
            success=success && !error;
        }
        if (success) {
            const auto& request=panorama_->request;
            const auto partial=panorama_directory_/"panorama.json.part";
            std::ofstream file(partial,std::ios::binary);
            file<<std::setprecision(17)<<"{\"ticket\":"<<request.ticket<<",\"room\":"<<request.room
                <<",\"eye\":["<<request.eye[0]<<","<<request.eye[1]<<","<<request.eye[2]<<"]"
                <<",\"render_generation\":"<<panorama_->render_generation<<",\"width\":"<<request.width
                <<",\"height\":"<<request.height;
            if(settings_.record_environment)write_environment(file,panorama_environment_);
            if(settings_.record_environment==2)write_geometry(file,panorama_geometry_);
            file<<"}\n";
            file.close();
            if (file) give_name(partial,panorama_directory_/"panorama.json",error);
            success=bool(file) && !error;
            if (success) {
                const RecordedPanoramaPose pose{house::magic("VCPP"),1,request,panorama_->render_generation};
                const auto native_partial=panorama_directory_/"panorama.pose.part";
                std::ofstream native(native_partial,std::ios::binary);
                native.write(reinterpret_cast<const char*>(&pose),sizeof(pose));
                native.close();
                if (native) give_name(native_partial,panorama_directory_/"panorama.pose",error);
                success=bool(native) && !error;
            }
            if(success && settings_.record_environment) {
                const RecordedPanoramaEnvironment environment{house::magic("VCEP"),1,request.ticket,
                    panorama_->render_generation,panorama_environment_};
                const auto native_partial=panorama_directory_/"panorama.environment.part";
                std::ofstream native(native_partial,std::ios::binary);
                native.write(reinterpret_cast<const char*>(&environment),sizeof(environment));
                native.close();
                if(native)give_name(native_partial,panorama_directory_/"panorama.environment",error);
                success=bool(native) && !error;
            }
            if(success && settings_.record_environment==2) {
                const RecordedPanoramaGeometry geometry{house::magic("VCPG"),1,request.ticket,
                    panorama_->render_generation,panorama_geometry_};
                const auto native_partial=panorama_directory_/"panorama.geometry.part";
                std::ofstream native(native_partial,std::ios::binary);
                native.write(reinterpret_cast<const char*>(&geometry),sizeof(geometry));
                native.close();
                if(native)give_name(native_partial,panorama_directory_/"panorama.geometry",error);
                success=bool(native) && !error;
            }
        }
        finish_panorama_receipt(panorama_->request,success);
        encoder_.stop();
        panorama_.reset();
        pending_bytes_.clear();
        panorama_sent_=false;
    }

    void complete_encoded() {
        if (finishing_ && !encoder_.finished()) return;
        if (playback_encoding_) {
            std::error_code error;
            const auto size=std::filesystem::file_size(take_/"playback.mp4.part",error);
            if (!error && size && encoder_.exit_code()==0)
                give_name(take_/"playback.mp4.part",take_/"playback.mp4",error);
            if (error || !size || encoder_.exit_code()!=0)
                std::fprintf(stderr,"[VCR] Browser delivery encode failed for %llu\n",static_cast<unsigned long long>(state_.ticket));
            if (mjpeg_ && encoder_.exit_code()==0) {
                const char* file=*mjpeg_ ? "recording.avi" : "recording.png";
                std::error_code delivery;
                give_name(take_/(std::string(file)+".part"),take_/file,delivery);
                if (delivery) std::fprintf(stderr,"[VCR] Cannot publish the requested panel format\n");
            }
            encoder_.stop();
            playback_encoding_=finishing_=compressed_active_=false;
            state_.operation=VcrOperation::finish;
            state_.status=1;  // the authoritative FFV1 archive is already complete
            receipt_=state_;
            roll_takes();
            return;
        }
        std::error_code error;
        failed_=failed_ || !state_.frames || !finishing_ || encoder_.exit_code()!=0;
        if (!failed_) {
            const auto size=std::filesystem::file_size(take_/"frames.mkv.part",error);
            if (!error && size) give_name(take_/"frames.mkv.part",take_/"frames.mkv",error);
            else failed_=true;
        }
        finish_camera_index(error);
        encoder_.stop();
        if (!(failed_ || error) && state_.width%2==0 && state_.height%2==0) {
            // A presentation copy is made once, after the ordered lossless
            // recording exists. Both files remain available for retrieval.
            nodus::exec::Program program{settings_.ffmpeg,
                {"-hide_banner","-loglevel","error","-nostdin","-n","-i","frames.mkv","-an","-c:v","libx264",
                 "-preset","medium","-crf","16","-pix_fmt","yuv420p","-movflags","+faststart","-f","mp4","playback.mp4.part"},
                take_.generic_string(),nodus::exec::declared_core_roots(),{settings_.directory}};
            if (mjpeg_) {
                // Same APNG/MJPEG output settings as the desktop VideoRecorder.
                program.arguments.insert(program.arguments.end(),{"-map","0:v:0","-an","-threads","1",
                    "-c:v",*mjpeg_ ? "mjpeg" : "apng","-pix_fmt",*mjpeg_ ? "yuvj444p" : "rgb24",
                    *mjpeg_ ? "-q:v" : "-plays",*mjpeg_ ? "3" : "0","-f",*mjpeg_ ? "avi" : "apng",
                    *mjpeg_ ? "recording.avi.part" : "recording.png.part"});
            }
            std::string why;
            if (encoder_.start(program,why,true)) {
                encoder_.finish_input();
                playback_encoding_=true;
                return;
            }
            std::fprintf(stderr,"[VCR] Browser delivery encoder: %s\n",why.c_str());
        }
        finishing_=compressed_active_=false;
        state_.operation=VcrOperation::finish;
        state_.status=!(failed_ || error);
        receipt_=state_;
        roll_takes();
    }

    void accept_encoded_frame() {
        if (!pending_frame_) return;
        if (!failed_ && encoder_.running()) {
            // One frame of pending input; the existing exec pipe refuses
            // the next one until the child makes room for its bytes.
            if (!encoder_.try_send_many(pending_bytes_,pending_bytes_.front().size())) return;
            ++state_.frames;
            record_camera(pending_frame_->camera,pending_environment_,pending_geometry_);
            nodus::video_profile::mark("vcr_written",pending_frame_->pixels,state_.frames);
        } else failed_=true;
        receipt_=state_;
        receipt_->ticket=pending_frame_->ticket;
        receipt_->operation=VcrOperation::frame;
        receipt_->status=compressed_active_ && !failed_;
        pending_frame_.reset();
        pending_bytes_.clear();
    }

    void prepare_encoded_frame(const VcrOrder& order,const RecordedSky& environment,const RecordedGeometryReference& geometry) {
        struct Owner {
            std::uint64_t handle;
            ~Owner() { if(handle) nodus_tensor_destroy(handle); }
        } pixels{order.pixels};
        pending_frame_=order;
        pending_environment_=environment;
        pending_geometry_=geometry;
        NodusTensorDesc desc{};
        if (!compressed_active_ || order.ticket!=state_.ticket || failed_ ||
            (order.sequence && order.sequence!=state_.frames+1) || !pixels.handle ||
            nodus_tensor_describe(pixels.handle,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 ||
            desc.rank!=3 || desc.shape[2]!=4 || !desc.shape[0] || !desc.shape[1] ||
            desc.shape[0]>16384 || desc.shape[1]>16384) {
            failed_=true;
            accept_encoded_frame();
            return;
        }
        const auto height=static_cast<std::uint32_t>(desc.shape[0]);
        const auto width=static_cast<std::uint32_t>(desc.shape[1]);
        if (state_.frames && (width!=state_.width || height!=state_.height)) {
            failed_=true;
            accept_encoded_frame();
            return;
        }
        if (!state_.frames) {
            state_.width=width;
            state_.height=height;
            nodus::exec::Program program{settings_.ffmpeg,
                {"-hide_banner","-loglevel","error","-nostdin","-n","-f","rawvideo","-pixel_format","rgba",
                 "-video_size",std::to_string(width)+"x"+std::to_string(height),"-framerate","25","-i","pipe:0",
                 "-an","-c:v","ffv1","-level",width<16 || height<16 ? "1" : "3","-coder","1","-context","1","-g","1"},
                take_.generic_string(),nodus::exec::declared_core_roots(),{settings_.directory}};
            // FFmpeg's level-3 sliced encoder cannot faithfully represent
            // very small frames. Level 1 preserves their full BGRA bytes.
            if (width>=16 && height>=16) program.arguments.insert(program.arguments.end(),{"-slicecrc","1"});
            program.arguments.insert(program.arguments.end(),{"-pix_fmt","bgra","-f","matroska","frames.mkv.part"});
            std::string why;
            if (!encoder_.start(program,why,true)) {
                std::fprintf(stderr,"[VCR] FFmpeg: %s\n",why.c_str());
                failed_=true;
                accept_encoded_frame();
                return;
            }
        }
        pending_bytes_.emplace_back(std::size_t(width)*height*4,'\0');
        auto& rgba=pending_bytes_.back();
        if (nodus_tensor_read(pixels.handle,0,rgba.data(),rgba.size())!=static_cast<int64_t>(rgba.size())) failed_=true;
        accept_encoded_frame();
    }

    void execute_compressed(const ToolRowPortAccess& p) {
        if (finishing_) { complete_encoded(); return; }
        if (pending_frame_) { accept_encoded_frame(); return; }
        VcrGeometryOrder exposure{};
        if(!take_order(p,exposure)) { take_variant(p); return; }
        const auto& order=exposure.order;
        switch (order.operation) {
            case VcrOperation::begin: {
                if (!order.ticket || compressed_active_) {
                    receipt_=VcrReceipt{order.ticket,0,0,0,VcrOperation::begin,0};
                    return;
                }
                std::error_code error;
                const auto dir=std::filesystem::u8path(settings_.directory);
                std::filesystem::create_directories(dir,error);
                take_=dir/("take-"+std::to_string(order.ticket));
                camera_output_.clear();
                compressed_active_=!error && std::filesystem::create_directory(take_,error) && begin_camera_index(order.ticket);
                failed_=!compressed_active_;
                state_={order.ticket,0,0,0,VcrOperation::begin,compressed_active_?1u:0u};
                receipt_=state_;
                return;
            }
            case VcrOperation::frame: prepare_encoded_frame(order,exposure.environment,exposure.geometry); return;
            case VcrOperation::finish:
                if (!compressed_active_ || order.ticket!=state_.ticket) {
                    receipt_=VcrReceipt{order.ticket,0,0,0,VcrOperation::finish,0};
                    return;
                }
                if (!state_.frames) { complete_encoded(); return; }
                encoder_.finish_input();
                finishing_=true;
                complete_encoded();
                return;
            default: throw std::runtime_error("Unknown VCR order");
        }
    }

    void begin(std::uint64_t ticket) {
        if (!ticket || output_.is_open()) {
            receipt_=VcrReceipt{ticket,0,0,0,VcrOperation::begin,0};
            return;
        }
        std::error_code error;
        const auto dir=std::filesystem::u8path(settings_.directory);
        std::filesystem::create_directories(dir,error);
        take_=dir/("take-"+std::to_string(ticket));
        const bool created=!error && std::filesystem::create_directory(take_,error);
        output_.clear();
        camera_output_.clear();
        if (created) output_.open(take_/"frames.rgba.part",std::ios::binary);
        failed_=!output_.is_open() || !begin_camera_index(ticket);
        if (failed_ && output_.is_open()) output_.close();
        state_={ticket,0,0,0,VcrOperation::begin,failed_?0u:1u};
        receipt_=state_;
    }
    void append(const VcrOrder& order,const RecordedSky& environment,const RecordedGeometryReference& geometry) {
        struct Owner {
            std::uint64_t handle;
            ~Owner() { if(handle) nodus_tensor_destroy(handle); }
        } pixels{order.pixels};
        if (order.ticket!=state_.ticket || !output_.is_open() || failed_) return;
        if (order.sequence && order.sequence!=state_.frames+1) {
            failed_=true;
            return;
        }
        NodusTensorDesc desc{};
        if (!pixels.handle || nodus_tensor_describe(pixels.handle,&desc)!=NODUS_OK ||
            desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=3 || desc.shape[2]!=4 ||
            !desc.shape[0] || !desc.shape[1] || desc.shape[0]>16384 || desc.shape[1]>16384) {
            failed_=true;
            return;
        }
        const auto height=static_cast<std::uint32_t>(desc.shape[0]);
        const auto width=static_cast<std::uint32_t>(desc.shape[1]);
        if (state_.frames && (width!=state_.width || height!=state_.height)) {
            failed_=true;
            return;
        }
        state_.width=width;
        state_.height=height;
        std::vector<std::uint8_t> rgba(std::size_t(width)*height*4);
        if (nodus_tensor_read(pixels.handle,0,rgba.data(),rgba.size())!=static_cast<int64_t>(rgba.size())) {
            failed_=true;
            return;
        }
        output_.write(reinterpret_cast<const char*>(rgba.data()),static_cast<std::streamsize>(rgba.size()));
        failed_=!output_;
        if (!failed_) {
            ++state_.frames;
            record_camera(order.camera,environment,geometry);
            nodus::video_profile::mark("vcr_written",order.pixels,state_.frames);
        }
    }
    void finish(std::uint64_t ticket) {
        if (ticket!=state_.ticket || !output_.is_open()) {
            receipt_=VcrReceipt{ticket,0,0,0,VcrOperation::finish,0};
            return;
        }
        output_.close();
        std::error_code error;
        failed_=failed_ || !output_ || !state_.frames;
        if (!failed_) give_name(take_/"frames.rgba.part",take_/"frames.rgba",error);
        finish_camera_index(error);
        state_.operation=VcrOperation::finish;
        state_.status=!failed_ && !error;
        receipt_=state_;
        roll_takes();
    }
    // The take just finished is the newest; it and any take still being
    // written or encoded stay. Older finished takes go first.
    void roll_takes() {
        roll_archive(std::filesystem::u8path(settings_.directory),"take-",
                     std::uint64_t(settings_.retain_mib)*archive_mebibyte,take_);
    }
};
ITool* make_vcr_capture() { return new VcrCapture(); }
}
HOUSE_ROW_PLUGIN(studio::machines::make_vcr_capture())
