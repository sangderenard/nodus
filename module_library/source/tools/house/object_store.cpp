// The object store's rows. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "object_store.h"
#include "row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>

namespace studio::machines {
namespace {
std::uint64_t publish_bytes(const ToolRowPortAccess& ports, int pin, const std::vector<std::uint8_t>& bytes) {
    const std::uint64_t shape[]{bytes.size()};
    const auto handle = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if (!handle) return 0;
    if (nodus_tensor_write(handle,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size()) ||
        !ports.publish(ports.host,pin,&handle,sizeof(handle))) {
        nodus_tensor_destroy(handle);
        return 0;
    }
    return handle;
}

bool read_class(InputArchive& in, ObjectClassSettings& cls) {
    house::Reader r{in};
    std::uint64_t count{};
    if (!house::open_settings(r,house::magic("OCLS"),1) ||
        !r(cls.object_class)(cls.bytes)(count).ok || count > (1u << 20)) return false;
    cls.fields.resize(std::size_t(count));
    for (auto& field : cls.fields) {
        std::uint8_t fed{};
        if (!r(field.name)(field.count)(field.itemsize)(field.offset)(fed).ok || !field.itemsize || field.itemsize>cls.bytes ||
            field.offset > cls.bytes || field.count > (cls.bytes-field.offset)/field.itemsize) return false;
        field.fed = fed != 0;
    }
    return true;
}

class ObjectClassRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "object_class"; }
    // Settings: its class, its fields and the object's bytes (magic 'OCLS', version 1).
    bool serialize(OutputArchive& out) const override {
        return ObjectClassSettings{class_, bytes_, fields_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        ObjectClassSettings cls;
        if (!read_class(in,cls)) return false;
        class_ = cls.object_class; bytes_ = cls.bytes; fields_ = std::move(cls.fields);
        fed_.clear();
        for (std::size_t f = 0; f < fields_.size(); ++f) if (fields_[f].fed) fed_.push_back(f);
        bases_.clear(); pending_.clear(); texture_ = revision_ = -1; sent_ = false;
        return true;
    }
    const char* name_cstr() const noexcept override { return "Object class"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2+int32_t(fed_.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"orders",sizeof(ObjectOrder)};
        if (pin == 1) return {ToolPortKind::Return,1.f,.5f,"changes",sizeof(std::uint64_t)};
        const auto at = .6f+.35f*float(pin-2)/float(fed_.size());
        return {ToolPortKind::Argument,0.f,at,fields_[fed_[std::size_t(pin-2)]].name.c_str(),sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || !context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (bases_.empty()) {
            bases_.resize(fields_.size());
            for (std::size_t f = 0; f < fields_.size(); ++f) {
                std::uint64_t count{};
                const char* storage{};
                bases_[f] = static_cast<std::uint8_t*>(
                    context.object->field(context.object->host,fields_[f].name.c_str(),&count,&storage));
                if (!bases_[f] || count != fields_[f].count) { context.succeeded = false; return; }
            }
            texture_ = find(object_texture_field);
            revision_ = find(object_texture_revision_field);
        }
        std::vector<std::pair<std::uint64_t,std::uint64_t>> runs;   // offset, bytes
        if (!sent_) {
            for (std::size_t f = 0; f < fields_.size(); ++f)
                runs.emplace_back(fields_[f].offset,fields_[f].count*fields_[f].itemsize);
        }
        std::size_t used{};
        for (ObjectOrder order{}; ports.consume(ports.host,0,&order,sizeof(order),&used);) {
            if (used != sizeof(order) || order.object_class != class_ || order.field >= fields_.size()) continue;
            const auto& field = fields_[order.field];
            if (order.column >= field.count || field.itemsize > sizeof(order.value)) continue;
            std::memcpy(bases_[order.field]+order.column*field.itemsize,&order.value,field.itemsize);
            runs.emplace_back(field.offset+order.column*field.itemsize,field.itemsize);
            if (int(order.field) == texture_ && revision_ >= 0) {   // a new picture: its revision moves
                const auto& r = fields_[std::size_t(revision_)];
                auto* at = bases_[std::size_t(revision_)]+order.column*r.itemsize;
                std::int64_t value{};
                std::memcpy(&value,at,sizeof(value));
                ++value;
                std::memcpy(at,&value,sizeof(value));
                runs.emplace_back(r.offset+order.column*r.itemsize,r.itemsize);
            }
        }
        // A fed field's whole value, from the machine that owns the object; the newest one stands.
        for (std::size_t k = 0; k < fed_.size(); ++k) {
            const auto& field = fields_[fed_[k]];
            const auto want = field.count*field.itemsize;
            for (std::uint64_t handle{}; ports.consume(ports.host,2+int32_t(k),&handle,sizeof(handle),&used);) {
                if (used != sizeof(handle) || !handle) continue;
                NodusTensorDesc desc{};
                if (nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.total_bytes == want &&
                    nodus_tensor_read(handle,0,bases_[fed_[k]],want) == std::int64_t(want))
                    runs.emplace_back(field.offset,want);
                nodus_tensor_destroy(handle);
            }
        }
        if (runs.empty() || !ports.can_publish(ports.host,1,1)) {
            if (!runs.empty()) pending_.insert(pending_.end(),runs.begin(),runs.end());
            return;
        }
        runs.insert(runs.end(),pending_.begin(),pending_.end());
        pending_.clear();
        // Each run's bytes as the object holds them now; runs that touch are one.
        std::sort(runs.begin(),runs.end());
        std::vector<std::pair<std::uint64_t,std::uint64_t>> merged;
        for (const auto& [at,n] : runs)
            if (!merged.empty() && at <= merged.back().first+merged.back().second)
                merged.back().second = std::max(merged.back().second,at+n-merged.back().first);
            else merged.emplace_back(at,n);
        ObjectChanges head{class_,std::uint32_t(merged.size()),bytes_};
        std::vector<std::uint8_t> record(sizeof(head));
        std::memcpy(record.data(),&head,sizeof(head));
        for (const auto& [at,n] : merged) {
            const ObjectRun run{at,n};
            const auto start = record.size();
            record.resize(start+sizeof(run)+n);
            std::memcpy(record.data()+start,&run,sizeof(run));
            copy_out(at,n,record.data()+start+sizeof(run));
        }
        if (publish_bytes(ports,1,record)) sent_ = true;
        else pending_ = std::move(merged);
    }

private:
    int find(const char* name) const {
        for (std::size_t f = 0; f < fields_.size(); ++f) if (fields_[f].name == name) return int(f);
        return -1;
    }
    // The object's bytes [at, at+n): field by field, as each field lives at its own place in the table's object.
    void copy_out(std::uint64_t at, std::uint64_t n, std::uint8_t* out) const {
        std::memset(out,0,n);
        for (std::size_t f = 0; f < fields_.size(); ++f) {
            const auto& field = fields_[f];
            const auto lo = std::max(at,field.offset), hi = std::min(at+n,field.offset+field.count*field.itemsize);
            if (lo < hi) std::memcpy(out+(lo-at),bases_[f]+(lo-field.offset),hi-lo);
        }
    }
    std::uint32_t class_{};
    std::vector<ObjectField> fields_;
    std::uint64_t bytes_{};
    std::vector<std::uint8_t*> bases_;
    std::vector<std::size_t> fed_;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> pending_;
    int texture_{-1}, revision_{-1};
    bool sent_{};
};

class ObjectStoreRow final : public ITool {
public:
    ~ObjectStoreRow() override { discard_changes(); }
    const char* id_cstr() const noexcept override { return "object_store"; }
    bool serialize(OutputArchive& out) const override {
        return settings_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        ObjectStoreSettings settings;
        std::uint32_t magic{},version{};
        if (!r(magic)(version)(settings.classes).ok || magic!=house::magic("OSTO") ||
            (version!=1 && version!=2) || settings.classes>4096) return false;
        std::vector<ClassInstances> instances;
        if (version==2) {
            if (!settings.classes) return false;
            settings.instance_classes.resize(settings.classes);
            instances.resize(settings.classes);
            std::uint64_t cells{};
            for (std::uint32_t i=0;i<settings.classes;++i) {
                auto& schema=settings.instance_classes[i];
                auto& instance=instances[i];
                if (!read_class(in,schema) || schema.object_class!=i || schema.bytes>house::Reader::kMaxCount) return false;
                instance.port="class changes "+std::to_string(i);
                for (std::uint32_t f=0;f<schema.fields.size();++f) {
                    const auto& field=schema.fields[f];
                    if (field.itemsize!=sizeof(std::int32_t) || field.name==object_texture_field ||
                        field.name==object_texture_revision_field) continue;
                    cells+=field.count;
                    if (!field.count || cells>house::Reader::kMaxCount ||
                        (!instance.fields.empty() && field.count!=instance.fields.front().values.size())) return false;
                    instance.fields.push_back({f,field.offset,std::vector<std::int32_t>(field.count,unseen)});
                }
            }
        }
        discard_changes();
        settings_=std::move(settings);
        instances_=std::move(instances);
        pending_query_.reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Interior design"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { discard_changes(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return instances_.empty() ? 2 : 4+int32_t(instances_.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.3f,"class changes",sizeof(std::uint64_t)};
        if (pin == 1) return {ToolPortKind::Return,1.f,.7f,"changes",sizeof(std::uint64_t)};
        if (pin == 2) return {ToolPortKind::Argument,0.f,.45f,"instance query",sizeof(ObjectInstanceQuery)};
        if (pin == 3) return {ToolPortKind::Return,1.f,.45f,"instance reply",sizeof(std::uint64_t)};
        return {ToolPortKind::Argument,0.f,.55f,instances_[std::size_t(pin-4)].port.c_str(),sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const bool forward=!ports.connected || ports.connected(ports.host,1);
        if (!forward) discard_changes();
        // Each class's announcement is the reference copy's next delta, in the order they came.
        while (!changes_.empty() && ports.can_publish(ports.host,1,1) &&
               ports.publish(ports.host,1,&changes_.front(),sizeof(std::uint64_t)))
            changes_.pop_front();
        receive_changes(ports,0,forward);
        for (std::uint32_t i=0;i<instances_.size();++i) {
            const int pin=4+int(i);
            if (!ports.carries || ports.carries(ports.host,pin,0)!=1) {
                clear(instances_[i]);
                continue;
            }
            receive_changes(ports,pin,forward,i);
        }
        if (instances_.empty()) return;
        if (ports.connected && !ports.connected(ports.host,3)) { pending_query_.reset(); return; }
        while (ports.can_publish(ports.host,3,1)) {
            if (!pending_query_) {
                ObjectInstanceQuery query;
                std::size_t used{};
                if (!ports.consume(ports.host,2,&query,sizeof(query),&used)) break;
                if (used!=sizeof(query) || !query.ticket) continue;
                pending_query_=query;
            }
            if (!reply(ports,context.object,pending_query_->ticket)) break;
            pending_query_.reset();
        }
    }

private:
    static constexpr auto unseen=std::numeric_limits<std::int32_t>::min();
    struct OrdinalField {
        std::uint32_t index{};
        std::uint64_t offset{};
        std::vector<std::int32_t> values;
    };
    struct ClassInstances { std::string port; std::vector<OrdinalField> fields; };

    static void clear(ClassInstances& cls) {
        for (auto& field : cls.fields) std::ranges::fill(field.values,unseen);
    }

    void discard_changes() {
        for (auto handle : changes_) nodus_tensor_destroy(handle);
        changes_.clear();
    }

    void receive_changes(const ToolRowPortAccess& ports,int pin,bool forward,std::optional<std::uint32_t> cls={}) {
        std::size_t used{};
        for (std::uint64_t handle{};ports.consume(ports.host,pin,&handle,sizeof(handle),&used);) {
            if (used!=sizeof(handle) || !handle) continue;
            if (cls && !instances_[*cls].fields.empty() && !observe(*cls,handle)) clear(instances_[*cls]);
            if (!forward) nodus_tensor_destroy(handle);
            else if (!changes_.empty() || !ports.can_publish(ports.host,1,1) ||
                !ports.publish(ports.host,1,&handle,sizeof(handle))) changes_.push_back(handle);
        }
    }

    bool observe(std::uint32_t cls,std::uint64_t handle) {
        ObjectChanges header;
        NodusTensorDesc desc{};
        const auto bytes=settings_.instance_classes[cls].bytes;
        if (nodus_tensor_describe(handle,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=1 ||
            desc.total_bytes<sizeof(header) ||
            nodus_tensor_read(handle,0,&header,sizeof(header))!=sizeof(header) || header.object_class!=cls ||
            header.object_bytes!=bytes || header.entries>(desc.total_bytes-sizeof(header))/sizeof(ObjectRun) ||
            desc.total_bytes>sizeof(header)+header.entries*sizeof(ObjectRun)+bytes) return false;
        std::vector<std::uint8_t> record(desc.total_bytes);
        if (nodus_tensor_read(handle,0,record.data(),record.size())!=std::int64_t(record.size())) return false;
        std::size_t at=sizeof(header);
        std::uint64_t previous_end{};
        for (std::uint32_t i=0;i<header.entries;++i) {
            ObjectRun run;
            if (record.size()-at<sizeof(run)) return false;
            std::memcpy(&run,record.data()+at,sizeof(run));
            at+=sizeof(run);
            if (run.offset<previous_end || run.offset>bytes || run.bytes>bytes-run.offset || run.bytes>record.size()-at)
                return false;
            previous_end=run.offset+run.bytes;
            for (auto& field : instances_[cls].fields) {
                const auto first=std::max(field.offset,run.offset);
                const auto last=std::min(field.offset+field.values.size()*sizeof(std::int32_t),previous_end);
                if (first>=last) continue;
                if ((first-field.offset)%sizeof(std::int32_t) || (last-first)%sizeof(std::int32_t)) return false;
                std::memcpy(field.values.data()+(first-field.offset)/sizeof(std::int32_t),
                    record.data()+at+first-run.offset,last-first);
            }
            at+=std::size_t(run.bytes);
        }
        return at==record.size();
    }

    bool collect(const ToolTableObject* directory,std::vector<ObjectInstanceOrdinal>& result) const {
        if (!directory || !directory->field || instances_.empty()) return false;
        const auto column = [&](const char* name,std::uint64_t& count) -> const std::int32_t* {
            const char* storage{};
            const auto* data=directory->field(directory->host,name,&count,&storage);
            return storage && std::string_view(storage)=="int32" ? static_cast<const std::int32_t*>(data) : nullptr;
        };
        std::uint64_t count{},columns{};
        const auto* class_of=column("class",count);
        const auto* column_of=column("column",columns);
        if (!class_of || !column_of || !count || count!=columns) return false;
        std::vector<std::vector<bool>> listed(instances_.size());
        for (std::size_t i=0;i<instances_.size();++i)
            if (!instances_[i].fields.empty()) listed[i].resize(instances_[i].fields.front().values.size());
        for (std::uint64_t i=0;i<count;++i) {
            const auto cls=std::uint32_t(class_of[i]), col=std::uint32_t(column_of[i]);
            if (cls>=instances_.size() || column_of[i]<0) return false;
            if (instances_[cls].fields.empty()) continue;
            if (col>=listed[cls].size() || listed[cls][col]) return false;
            listed[cls][col]=true;
            const auto before=result.size();
            for (const auto& field : instances_[cls].fields) {
                const auto ordinal=field.values[col];
                if (ordinal < -1) return false;
                if (ordinal>=0) result.push_back({cls,col,field.index,ordinal});
            }
            if (before==result.size()) return false;
        }
        return !result.empty() && std::ranges::all_of(listed,[](const auto& cls) {
            return std::ranges::all_of(cls,[](bool present) { return present; });
        });
    }

    bool reply(const ToolRowPortAccess& ports,const ToolTableObject* directory,std::uint64_t ticket) const {
        std::vector<ObjectInstanceOrdinal> entries;
        const bool ready=collect(directory,entries);
        if (!ready) entries.clear();
        const ObjectInstanceReply header{ticket,std::uint32_t(ready),std::uint32_t(entries.size())};
        std::vector<std::uint8_t> bytes(sizeof(header)+entries.size()*sizeof(ObjectInstanceOrdinal));
        std::memcpy(bytes.data(),&header,sizeof(header));
        if (!entries.empty()) std::memcpy(bytes.data()+sizeof(header),entries.data(),entries.size()*sizeof(ObjectInstanceOrdinal));
        return publish_bytes(ports,3,bytes)!=0;
    }

    ObjectStoreSettings settings_;
    std::vector<ClassInstances> instances_;
    std::deque<std::uint64_t> changes_;
    std::optional<ObjectInstanceQuery> pending_query_;
};
} // namespace

ITool* make_object_class_row() { return new ObjectClassRow(); }
ITool* make_object_store_row() { return new ObjectStoreRow(); }
} // namespace studio::machines
