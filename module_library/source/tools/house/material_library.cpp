// The material library's rows (house/material_library.h): one duty each, on the fields of their table.
#include "material_library.h"
#include "record_out.h"

#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {

std::uint64_t item_bytes(const char* storage) {
    const std::string s = storage ? storage : "";
    if (s == "uint8" || s == "int8" || s == "bool") return 1;
    if (s == "int16" || s == "uint16" || s == "float16") return 2;
    if (s == "int32" || s == "uint32" || s == "float32") return 4;
    return 8;
}

// The library's fields, resolved from the table object.
class Shelves {
public:
    bool open(const ToolTableObject* object) {
        if (!object || !object->field) return false;
        auto get = [&](const char* name, std::uint8_t*& at, std::uint64_t& bytes) {
            std::uint64_t n{};
            const char* storage{};
            at = static_cast<std::uint8_t*>(object->field(object->host, name, &n, &storage));
            bytes = at ? n * item_bytes(storage) : 0;
            return at != nullptr;
        };
        std::uint8_t *head{}, *links{}, *physics{}, *assignments{};
        std::uint64_t head_bytes{}, links_bytes{}, physics_bytes{}, assignments_bytes{};
        static const char* const names[matlib_tables]{"pbr", "phong", "enamel", "texstack"};
        if (!get("header", head, head_bytes) || head_bytes < matlib_header_words * 8 || !get("names", names_, names_bytes_) ||
            !get("links", links, links_bytes) || !get("physics", physics, physics_bytes) ||
            !get("catalogue", catalogue_, catalogue_bytes_) || !get("assignments", assignments, assignments_bytes))
            return false;
        for (std::size_t k = 0; k < matlib_tables; ++k) {
            std::uint8_t* at{};
            if (!get(names[k], at, table_bytes_[k])) return false;
            table_[k] = reinterpret_cast<float*>(at);
        }
        head_ = reinterpret_cast<std::int64_t*>(head);
        links_ = reinterpret_cast<std::int64_t*>(links);
        physics_ = reinterpret_cast<double*>(physics);
        assignments_ = reinterpret_cast<MaterialAssignment*>(assignments);
        material_capacity_ = std::min<std::size_t>({names_bytes_ / matlib_name_bytes, links_bytes / 16,
                                                    physics_bytes / (8 * matlib_physics_floats)});
        assignment_capacity_ = assignments_bytes / sizeof(MaterialAssignment);
        return true;
    }
    std::int64_t& h(std::size_t i) { return head_[i]; }
    bool loaded() const { return head_[0] != 0; }
    std::size_t materials() const { return std::size_t(head_[3]); }
    std::size_t assignments() const { return std::size_t(head_[4]); }
    std::size_t render_records() const { return std::size_t(head_[5]); }
    std::uint32_t stride(std::size_t k) const { return std::uint32_t(head_[6 + k]); }
    std::size_t material_capacity() const { return material_capacity_; }
    std::size_t assignment_capacity() const { return assignment_capacity_; }
    std::size_t catalogue_capacity() const { return std::size_t(catalogue_bytes_); }
    std::size_t table_capacity(std::size_t k) const { return std::size_t(table_bytes_[k] / 4); }

    std::string name(std::size_t m) const {
        const char* at = reinterpret_cast<const char*>(names_ + m * matlib_name_bytes);
        return std::string(at, strnlen(at, matlib_name_bytes));
    }
    void set_name(std::size_t m, const std::string& n) {
        auto* at = reinterpret_cast<char*>(names_ + m * matlib_name_bytes);
        std::memset(at, 0, matlib_name_bytes);
        std::memcpy(at, n.data(), std::min(n.size(), matlib_name_bytes - 1));
    }
    // The material's index by name, or -1.
    long find(const char* n) const {
        const std::string key(n, strnlen(n, matlib_name_bytes));
        for (std::size_t m = 0; m < materials(); ++m)
            if (name(m) == key) return long(m);
        return -1;
    }
    std::int64_t& render(std::size_t m) { return links_[2 * m]; }
    std::int64_t& substrate(std::size_t m) { return links_[2 * m + 1]; }
    double* physics(std::size_t m) { return physics_ + m * matlib_physics_floats; }
    float* table(std::size_t k) { return table_[k]; }
    std::uint8_t* catalogue() { return catalogue_; }
    MaterialAssignment* assignment(std::uint32_t instance) {
        // assignments are kept in instance order (the file's order); a binary search finds one
        MaterialAssignment* begin = assignments_;
        MaterialAssignment* end = assignments_ + assignments();
        auto* at = std::lower_bound(begin, end, instance, [](const MaterialAssignment& a, std::uint32_t i) { return a.instance < i; });
        return at != end && at->instance == instance ? at : nullptr;
    }
    MaterialAssignment* assignment_at(std::size_t i) { return assignments_ + i; }

private:
    std::int64_t* head_{};
    std::int64_t* links_{};
    double* physics_{};
    float* table_[matlib_tables]{};
    std::uint64_t table_bytes_[matlib_tables]{};
    std::uint8_t *names_{}, *catalogue_{};
    std::uint64_t names_bytes_{}, catalogue_bytes_{};
    MaterialAssignment* assignments_{};
    std::size_t material_capacity_{}, assignment_capacity_{};
};

template <class T> bool publish(const ToolRowPortAccess& ports, int pin, const T& packet) {
    return ports.publish && ports.publish(ports.host, pin, &packet, sizeof(T)) != 0;
}
bool room(const ToolRowPortAccess& ports, int pin) { return !ports.can_publish || ports.can_publish(ports.host, pin, 1) != 0; }

// A row of the library: with no table object it takes an empty turn.
class LibraryRow : public ITool {
public:
    LibraryRow(const char* id, const char* name, const char* tag)
        : id_(id), name_(name),
          tag_(std::uint32_t(std::uint8_t(tag[0])) | std::uint32_t(std::uint8_t(tag[1])) << 8 |
               std::uint32_t(std::uint8_t(tag[2])) << 16 | std::uint32_t(std::uint8_t(tag[3])) << 24) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return name_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, tag_, 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, tag_, 1);
    }
    int32_t row_port_count() const override { return 0; }
    ToolRowPort row_port(int32_t) const override { return {}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        Shelves s;
        if (!s.open(context.object)) return;
        work(s, context);
    }

protected:
    virtual void work(Shelves&, ToolStackContext&) = 0;
    const char *id_, *name_;
    std::uint32_t tag_;
};

// An order row: pin 0 its order in, pin 1 its receipt (or answer) out. Orders wait in their FIFO while the receipt's
// edge is full or the library is not loaded yet.
template <class Order, class Reply> class OrderRow : public LibraryRow {
public:
    // Its pins are named for the row (a cable names a pin by its name): "<duty> order", "<duty> receipt".
    OrderRow(const char* id, const char* name, const char* tag, const char* duty, const char* reply = "receipt")
        : LibraryRow(id, name, tag), order_(std::string(duty) + " order"), reply_(std::string(duty) + " " + reply) {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, order_.c_str(), std::uint32_t(sizeof(Order))};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .5f, reply_.c_str(), std::uint32_t(sizeof(Reply))};
        return {};
    }
private:
    std::string order_, reply_;
protected:
    void work(Shelves& s, ToolStackContext& context) override {
        if (!context.row_ports || !s.loaded()) return;
        const auto& ports = *context.row_ports;
        for (int n = 0; n < 256 && room(ports, 1); ++n) {
            Order order{};
            std::size_t used{};
            if (!ports.consume(ports.host, 0, &order, sizeof(order), &used)) break;
            Reply reply{};
            reply.ticket = order.ticket;
            if (used != sizeof(order)) reply.result = 3;
            else handle(s, order, reply);
            publish(ports, 1, reply);
        }
    }
    virtual void handle(Shelves&, const Order&, Reply&) = 0;
};

// The price of a material on an object: a coat by its area (USD per m2), a substance by its mass (USD per kg).
double cost_of(Shelves& s, std::size_t m, const MaterialAssignment& a) {
    const double* p = s.physics(m);
    namespace L = matlib_physics_layout;
    if (p[L::has_coat] != 0.) return p[L::coat + L::price] * a.area_m2;
    return p[L::price] * p[L::density] * a.volume_m3;
}
double mass_of(Shelves& s, const MaterialAssignment& a) {
    namespace L = matlib_physics_layout;
    const std::size_t m = a.material;
    const auto under = std::size_t(s.substrate(m));
    const double* p = s.physics(m);
    const double* body = s.physics(under < s.materials() ? under : m);
    double mass = body[L::density] * std::max(0., a.volume_m3 - a.worn_substrate_m3);
    if (p[L::has_coat] != 0.) mass += p[L::coat + L::density] * a.area_m2 * a.coat_m;
    return mass;
}

// ---- the library's file ------------------------------------------------------------------------------------------
// A canvas save keeps a table's class but not its fields' values: this row's saved settings are the fields' bytes,
// written from the table object the row last ran on and put back on the turn the machine comes on (the first BIOS row).
constexpr const char* kFields[] = {"header", "names", "links", "physics", "pbr", "phong", "enamel", "texstack",
                                   "catalogue", "assignments"};

class File final : public LibraryRow {
public:
    File() : LibraryRow("matlib_file", "Material library: its file", "MFIL") {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, tag_, 1)) return false;
        if (have_object_) {
            std::vector<std::pair<std::string, std::string>> fields;
            for (const char* name : kFields) {
                std::uint64_t count{};
                const char* storage{};
                const auto* data = static_cast<const char*>(object_.field(object_.host, name, &count, &storage));
                if (!data || !storage) { fields.clear(); break; }
                fields.emplace_back(name, std::string(data, std::size_t(count * item_bytes(storage))));
            }
            if (!fields.empty()) { write(w, fields); return w.ok; }
        }
        write(w, blob_);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t n{};
        if (!house::open_settings(r, tag_, 1) || !r(n).ok || n > 64) return false;
        std::vector<std::pair<std::string, std::string>> fields(static_cast<std::size_t>(n));
        for (auto& [name, bytes] : fields) r(name)(bytes);
        if (!r.ok) return false;
        blob_ = std::move(fields);
        return true;
    }
private:
    static void write(house::Writer& w, const std::vector<std::pair<std::string, std::string>>& fields) {
        w(std::uint64_t(fields.size()));
        for (const auto& [name, bytes] : fields) w(name)(bytes);
    }
    void work(Shelves&, ToolStackContext&) override {}
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || !context.object->field) return;
        object_ = *context.object;
        have_object_ = true;
        if (blob_.empty()) return;
        // all or nothing: every field there, at the size it was saved at
        for (const auto& [name, bytes] : blob_) {
            std::uint64_t count{};
            const char* storage{};
            const auto* data = object_.field(object_.host, name.c_str(), &count, &storage);
            if (!data || std::size_t(count * item_bytes(storage)) != bytes.size()) { blob_.clear(); return; }
        }
        for (const auto& [name, bytes] : blob_) {
            std::uint64_t count{};
            const char* storage{};
            std::memcpy(object_.field(object_.host, name.c_str(), &count, &storage), bytes.data(), bytes.size());
        }
        blob_.clear();
    }
    ToolTableObject object_{};
    bool have_object_ = false;
    std::vector<std::pair<std::string, std::string>> blob_;
};

// ---- the load: an empty library filled from the package's files ---------------------------------------------------
std::vector<std::uint8_t> bytes_of(std::uint64_t handle) {
    std::vector<std::uint8_t> bytes;
    NodusTensorDesc desc{};
    if (handle && nodus_tensor_describe(handle, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8) {
        bytes.resize(std::size_t(desc.total_bytes));
        if (!bytes.empty() && nodus_tensor_read(handle, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) bytes.clear();
    }
    if (handle) nodus_tensor_destroy(handle);
    return bytes;
}

class Load final : public LibraryRow {
public:
    Load() : LibraryRow("matlib_load", "Material library: load the package", "MLOD") {}
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* const names[]{"pbr", "phong", "enamel", "texstack", "catalogue", "materials", "assignments"};
        if (pin >= 0 && pin < 7) return {ToolPortKind::Argument, 0.f, .1f + .12f * float(pin), names[pin], 8};
        return {};
    }
private:
    void work(Shelves& s, ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        for (int pin = 0; pin < 7; ++pin)
            for (std::uint64_t handle{}; ;) {
                std::size_t used{};
                if (!ports.consume(ports.host, pin, &handle, sizeof(handle), &used)) break;
                auto bytes = bytes_of(used == sizeof(handle) ? handle : 0);
                if (!s.loaded() && !bytes.empty()) files_[pin] = std::move(bytes);
            }
        if (s.loaded()) { for (auto& f : files_) f.clear(); return; }
        for (const auto& f : files_)
            if (f.empty()) return;
        fill(s);
        for (auto& f : files_) f.clear();
    }
    void fill(Shelves& s) {
        // the materials: "name" render substrate coat_m n numbers...
        std::istringstream in(std::string(files_[5].begin(), files_[5].end()));
        std::size_t m = 0, records = 0;
        for (std::string line; std::getline(in, line);) {
            if (line.empty()) continue;
            if (m >= s.material_capacity()) return;
            std::istringstream row(line);
            std::string name;
            long render{}, substrate{};
            double coat_m{};
            std::size_t n{};
            if (line[0] != '"') return;
            row.get();
            std::getline(row, name, '"');
            row >> render >> substrate >> coat_m >> n;
            if (!row || n > matlib_physics_floats || render < -1) return;
            s.set_name(m, name);
            s.render(m) = render;
            s.substrate(m) = substrate;
            double* p = s.physics(m);
            std::fill(p, p + matlib_physics_floats, 0.);
            for (std::size_t k = 0; k < n; ++k) row >> p[k];
            if (!row) return;
            if (render >= 0) records = std::max(records, std::size_t(render) + 1);
            ++m;
        }
        // the render tables: their strides are their size over the records the materials draw with
        std::size_t render_records = 0;
        for (std::size_t k = 0; k < matlib_tables; ++k) {
            const std::size_t floats = files_[k].size() / 4;
            if (floats > s.table_capacity(k)) return;
            std::memcpy(s.table(k), files_[k].data(), floats * 4);
        }
        // records: the pbr table's count is the shader's own (16 floats a record); the strides follow from it
        render_records = files_[0].size() / 4 / 16;
        if (render_records < records) return;
        for (std::size_t k = 0; k < matlib_tables; ++k) {
            if (files_[k].size() % (4 * render_records)) return;
            s.h(6 + k) = std::int64_t(files_[k].size() / 4 / render_records);
        }
        if (files_[4].size() > s.catalogue_capacity()) return;
        std::memcpy(s.catalogue(), files_[4].data(), files_[4].size());
        // the assignments, in instance order
        const std::size_t count = files_[6].size() / matlib_assignment_file_bytes;
        if (count > s.assignment_capacity()) return;
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* at = files_[6].data() + i * matlib_assignment_file_bytes;
            MaterialAssignment a{};
            std::memcpy(&a, at, matlib_assignment_file_bytes);
            if (a.material >= m) return;
            *s.assignment_at(i) = a;
        }
        std::sort(s.assignment_at(0), s.assignment_at(0) + count,
                  [](const MaterialAssignment& a, const MaterialAssignment& b) { return a.instance < b.instance; });
        s.h(3) = std::int64_t(m);
        s.h(4) = std::int64_t(count);
        s.h(5) = std::int64_t(render_records);
        s.h(10) = std::int64_t(files_[4].size());
        s.h(1) += 1;
        s.h(2) += 1;
        s.h(0) = 1;
    }
    std::vector<std::uint8_t> files_[7];
};

// ---- define: a material's record changed (hot), or a new material ------------------------------------------------
class Define final : public OrderRow<MaterialDefine, MaterialReceipt> {
public:
    Define() : OrderRow("matlib_define", "Material library: define a material", "MDEF", "define") {}
private:
    void handle(Shelves& s, const MaterialDefine& d, MaterialReceipt& r) override {
        long m = s.find(d.name);
        if (d.count > 32) { r.result = 3; return; }
        if (d.table == 5) {
            // a new material drawing with an existing render record; its physics follow with table 4 orders
            if (m >= 0) { r.result = 3; return; }
            if (s.materials() >= s.material_capacity()) { r.result = 4; return; }
            if (d.render >= s.render_records()) { r.result = 3; return; }
            m = long(s.materials());
            s.set_name(std::size_t(m), std::string(d.name, strnlen(d.name, matlib_name_bytes)));
            s.render(std::size_t(m)) = d.render;
            s.substrate(std::size_t(m)) = m;
            std::fill(s.physics(std::size_t(m)), s.physics(std::size_t(m)) + matlib_physics_floats, 0.);
            ++s.h(3);
            r.material = std::uint32_t(m);
            return;
        }
        if (m < 0) { r.result = 1; return; }
        r.material = std::uint32_t(m);
        if (d.table == 4) {
            if (d.first + d.count > matlib_physics_floats) { r.result = 3; return; }
            std::copy(d.values, d.values + d.count, s.physics(std::size_t(m)) + d.first);
            return;
        }
        if (d.table >= matlib_tables || s.render(std::size_t(m)) < 0) { r.result = 3; return; }
        const std::uint32_t stride = s.stride(d.table);
        if (d.first + d.count > stride) { r.result = 3; return; }
        float* record = s.table(d.table) + std::size_t(s.render(std::size_t(m))) * stride + d.first;
        for (std::uint32_t k = 0; k < d.count; ++k) record[k] = float(d.values[k]);
        ++s.h(1);
    }
};

// ---- assign: what an object is made of ----------------------------------------------------------------------------
class Assign final : public OrderRow<MaterialAssign, MaterialReceipt> {
public:
    Assign() : OrderRow("matlib_assign", "Material library: assign a material", "MASG", "assign") {}
private:
    void handle(Shelves& s, const MaterialAssign& o, MaterialReceipt& r) override {
        const long m = s.find(o.name);
        if (m < 0) { r.result = 1; return; }
        auto* a = s.assignment(o.instance);
        if (!a) { r.result = 2; return; }
        namespace L = matlib_physics_layout;
        a->material = std::uint32_t(m);
        a->coat_m = o.coat_m < 0. ? s.physics(std::size_t(m))[L::coat_m] : o.coat_m;
        a->worn_coat_m3 = 0.;
        r.material = a->material;
        r.coat_m = a->coat_m;
        r.cost_usd = cost_of(s, std::size_t(m), *a);
        ++s.h(2);
    }
};

// ---- wear: Archard's law on an object -----------------------------------------------------------------------------
// Worn volume V = K F s / H, H the hardness in Pa (Brinell HB x 9.807 MPa; a material without a Brinell number: three
// times its yield, the indentation hardness of a perfectly plastic solid). The volume comes off the coat first, over the
// contact; a coat worn through leaves the object its substrate, and the rest comes off the substrate.
double hardness_pa(const double* p) {
    namespace L = matlib_physics_layout;
    if (p[L::hardness_hb] > 0.) return p[L::hardness_hb] * 9.80665e6;
    return std::max(3. * p[L::yield], 1e6);
}
class Wear final : public OrderRow<MaterialWear, MaterialReceipt> {
public:
    Wear() : OrderRow("matlib_wear", "Material library: wear an object", "MWEA", "wear") {}
private:
    void handle(Shelves& s, const MaterialWear& o, MaterialReceipt& r) override {
        auto* a = s.assignment(o.instance);
        if (!a) { r.result = 2; return; }
        if (!(o.load_n >= 0.) || !(o.sliding_m >= 0.) || !(o.contact_m2 > 0.)) { r.result = 3; return; }
        namespace L = matlib_physics_layout;
        const double* p = s.physics(a->material);
        double depth = 0.;
        if (p[L::has_coat] != 0. && a->coat_m > 0.) {
            const double* c = p + L::coat;
            const double volume = c[L::wear_k] * o.load_n * o.sliding_m / hardness_pa(c);
            const double coat_depth = volume / o.contact_m2;
            if (coat_depth < a->coat_m) {
                a->coat_m -= coat_depth;
                a->worn_coat_m3 += volume;
                depth = coat_depth;
                r.coat_m = a->coat_m;
                r.material = a->material;
                a->worn_depth_m += depth;
                r.depth_m = depth;
                return;
            }
            // through: the coat is gone; the sliding left over wears the substrate
            const double used = a->coat_m / coat_depth;
            a->worn_coat_m3 += a->coat_m * o.contact_m2;
            depth = a->coat_m;
            a->coat_m = 0.;
            a->material = std::uint32_t(s.substrate(a->material));
            r.through = 1;
            ++s.h(2);
            const double* b = s.physics(a->material);
            const double rest = b[L::wear_k] * o.load_n * o.sliding_m * (1. - used) / hardness_pa(b);
            a->worn_substrate_m3 += rest;
            depth += rest / o.contact_m2;
        } else {
            const double volume = p[L::wear_k] * o.load_n * o.sliding_m / hardness_pa(p);
            a->worn_substrate_m3 += volume;
            depth = volume / o.contact_m2;
        }
        a->worn_depth_m += depth;
        r.material = a->material;
        r.depth_m = depth;
        r.coat_m = a->coat_m;
    }
};

// ---- query ----------------------------------------------------------------------------------------------------------
class Query final : public OrderRow<MaterialQuery, MaterialAnswer> {
public:
    Query() : OrderRow("matlib_query", "Material library: query", "MQRY", "query", "answer") {}
private:
    void handle(Shelves& s, const MaterialQuery& q, MaterialAnswer& r) override {
        long m = -1;
        if (q.by == 1) {
            auto* a = s.assignment(q.instance);
            if (!a) { r.result = 2; return; }
            r.assignment = *a;
            m = long(a->material);
            r.mass_kg = mass_of(s, *a);
        } else if (q.by == 0) {
            m = s.find(q.name);
            if (m < 0) { r.result = 1; return; }
        } else { r.result = 3; return; }
        const auto i = std::size_t(m);
        r.material = std::uint32_t(m);
        r.render = std::uint32_t(s.render(i));
        r.substrate = std::uint32_t(s.substrate(i));
        const auto n = s.name(i);
        std::memcpy(r.name, n.data(), std::min(n.size(), matlib_name_bytes - 1));
        std::copy(s.physics(i), s.physics(i) + matlib_physics_floats, r.physics);
    }
};

// ---- publish: the render tables and the instance materials, to every raster, when they change ----------------------
class Publish final : public LibraryRow {
public:
    Publish() : LibraryRow("matlib_publish", "Material library: publish to the rasters", "MPUB") {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, tag_, 1) && w(rasters_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t n{};
        if (!house::open_settings(r, tag_, 1) || !r(n).ok || n == 0 || n > 16) return false;
        rasters_ = n;
        sent_render_.clear(); sent_assign_.clear(); announced_=false;
        return true;
    }
    int32_t row_port_count() const override { return int32_t(6 * rasters_+1); }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* const names[]{"pbr", "phong", "enamel", "texstack", "catalogue", "instance materials"};
        if (pin < 0 || pin >= row_port_count()) return {};
        if (pin==row_port_count()-1) return {ToolPortKind::Return,1.f,.99f,"materials delivered",1};
        return {ToolPortKind::Return, 1.f, .05f + .9f * (float(pin) + .5f) / float(row_port_count()), names[pin % 6], 8};
    }
private:
    void work(Shelves& s, ToolStackContext& context) override {
        if (!context.row_ports || !s.loaded()) return;
        const auto& ports = *context.row_ports;
        sent_render_.resize(rasters_);
        sent_assign_.resize(rasters_, 0);
        for (std::uint32_t k = 0; k < rasters_; ++k) {
            const int base = int(6 * k);
            // Each cable advances only on its own successful write. A full
            // catalogue cable cannot hold back the four required tables.
            for (int t=0;t<5;++t) {
                auto& sent=sent_render_[k][t];
                if (sent==s.h(1) || !room(ports,base+t)) continue;
                const bool accepted=t==4 ?
                    publish_record(ports,base+t,s.catalogue(),std::size_t(s.h(10))) :
                    publish_record(ports,base+t,s.table(t),s.render_records()*s.stride(t)*4);
                if (accepted) sent=s.h(1);
            }
            // Only live inputs participate. A sleeping still worker must
            // never prevent the window from receiving its first frame.
            if (!k && !announced_ && s.h(1)>0 && std::all_of(sent_render_[k].begin(),sent_render_[k].begin()+4,
                    [&](auto v){return v==s.h(1);})) {
                const int pin=row_port_count()-1;
                announced_=!ports.connected || !ports.connected(ports.host,pin) ||
                    (room(ports,pin) && publish(ports,pin,std::uint8_t{1}));
            }
            if (sent_assign_[k] != s.h(2) && room(ports, base + 5)) {
                std::vector<std::uint32_t> pairs;
                pairs.reserve(2 * s.assignments());
                for (std::size_t i = 0; i < s.assignments(); ++i) {
                    const auto* a = s.assignment_at(i);
                    if (s.render(a->material) < 0) continue;   // drawn by the optics, not by its library material
                    pairs.push_back(a->instance);
                    pairs.push_back(std::uint32_t(s.render(a->material)));
                }
                if (pairs.empty() || publish_record(ports, base + 5, pairs.data(), pairs.size() * 4)) sent_assign_[k] = s.h(2);
            }
        }
    }
    bool announced_{};
    std::uint32_t rasters_ = 1;
    std::vector<std::array<std::int64_t,5>> sent_render_;
    std::vector<std::int64_t> sent_assign_;
};

} // namespace

ITool* make_matlib_file() { return new File(); }
ITool* make_matlib_load() { return new Load(); }
ITool* make_matlib_define() { return new Define(); }
ITool* make_matlib_assign() { return new Assign(); }
ITool* make_matlib_wear() { return new Wear(); }
ITool* make_matlib_query() { return new Query(); }
ITool* make_matlib_publish() { return new Publish(); }

} // namespace studio::machines
