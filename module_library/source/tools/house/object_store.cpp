// The object store's rows. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "object_store.h"
#include "row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstring>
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

class ObjectClassRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "object_class"; }
    // Settings: its class, its fields and the object's bytes (magic 'OCLS', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("OCLS"), 1)) return false;
        w(class_)(bytes_)(std::uint64_t(fields_.size()));
        for (const auto& f : fields_) w(f.name)(f.count)(f.itemsize)(f.offset)(std::uint8_t(f.fed ? 1 : 0));
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t object_class{};
        std::uint64_t bytes{}, n{};
        if (!house::open_settings(r, house::magic("OCLS"), 1) || !r(object_class)(bytes)(n).ok || n > 4096) return false;
        std::vector<ObjectField> fields; fields.resize(std::size_t(n));
        for (auto& f : fields) {
            std::uint8_t fed{};
            if (!r(f.name)(f.count)(f.itemsize)(f.offset)(fed).ok) return false;
            f.fed = fed != 0;
            if (f.itemsize == 0 || f.count > bytes || f.itemsize > bytes || f.offset > bytes ||
                f.count * f.itemsize > bytes - f.offset) return false;
        }
        class_ = object_class; bytes_ = bytes; fields_ = std::move(fields);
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
    const char* id_cstr() const noexcept override { return "object_store"; }
    // Setting: the class count (magic 'OSTO', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("OSTO"), 1) && w(classes_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t classes{};
        if (!house::open_settings(r, house::magic("OSTO"), 1) || !r(classes).ok || classes > 4096) return false;
        classes_ = classes;
        return true;
    }
    const char* name_cstr() const noexcept override { return "Interior design"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.3f,"class changes",sizeof(std::uint64_t)};
        return {ToolPortKind::Return,1.f,.7f,"changes",sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        // Each class's announcement is the reference copy's next delta, in the order they came.
        while (!changes_.empty() && ports.can_publish(ports.host,1,1) &&
               ports.publish(ports.host,1,&changes_.front(),sizeof(std::uint64_t)))
            changes_.erase(changes_.begin());
        for (std::uint64_t handle{}; ports.consume(ports.host,0,&handle,sizeof(handle),&used);) {
            if (used != sizeof(handle) || !handle) continue;
            if (!changes_.empty() || !ports.can_publish(ports.host,1,1) || !ports.publish(ports.host,1,&handle,sizeof(handle)))
                changes_.push_back(handle);
        }
    }

private:
    std::uint32_t classes_{};
    std::vector<std::uint64_t> changes_;
};
} // namespace

ITool* make_object_class_row() { return new ObjectClassRow(); }
ITool* make_object_store_row() { return new ObjectStoreRow(); }
} // namespace studio::machines
