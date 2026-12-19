// The estate's 12.47 kV backbone. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "estate_backbone.h"

#include "row_settings.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

namespace studio::machines {

std::vector<std::string> BackbonePackage::boundaries() const {
    std::vector<std::string> order{"city", "recloser"};
    for (const auto& port : ports)
        if (std::ranges::find(order, port.boundary) == order.end()) order.push_back(port.boundary);
    return order;
}

bool read_backbone_package(const std::string& path, BackbonePackage& package, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = path + ": " + why;
        return false;
    };
    std::ifstream in(path);
    if (!in) return fail("cannot open");
    std::string line;
    if (!std::getline(in, line) || line != "estate-mv-backbone-v1") return fail("not an estate backbone package");
    std::vector<std::tuple<int, int, double, double>> entries;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string key;
        words >> key;
        if (key == "hz") {
            words >> package.hz;
        } else if (key == "port") {
            int index{};
            BackbonePort port;
            words >> index >> port.name >> port.boundary >> port.scale;
            if (index != int(package.ports.size())) return fail("ports out of order");
            package.ports.push_back(std::move(port));
        } else if (key == "y") {
            int i{}, j{};
            double re{}, im{};
            words >> i >> j >> re >> im;
            entries.emplace_back(i, j, re, im);
        } else if (key == "solver") {
            words >> package.library >> package.entry;
        } else if (key == "buffer") {
            int slot{};
            std::string name;
            std::size_t count{};
            words >> slot >> name >> count;
            if (slot != int(package.buffers.size())) return fail("buffers out of order");
            package.buffers.push_back(name);
            package.doubles.push_back(count);
        } else if (key == "extent") {
            std::int32_t value{};
            words >> value;
            package.extents.push_back(value);
        }
        if (words.fail()) return fail("bad line: " + line);
    }
    const auto n = package.ports.size();
    if (!n) return fail("no ports");
    package.admittance.assign(n * n, {});
    for (const auto& [i, j, re, im] : entries) {
        if (i < 0 || j < 0 || std::size_t(i) >= n || std::size_t(j) >= n) return fail("admittance entry out of range");
        package.admittance[std::size_t(i) * n + std::size_t(j)] = {re, im};
    }
    for (const char* name : {"matrix", "rhs"})
        if (std::ranges::find(package.buffers, name) == package.buffers.end())
            return fail(std::string("the solve has no buffer ") + name);
    return true;
}

namespace {
// A closed recloser pole's conductance, and every port's floor to ground (Electrofluid's GMIN), siemens: the same
// constants mv_backbone_model.port_system states.
constexpr double closed_s = 1e6;
constexpr double floor_s = 1e-12;

// Both backbone rows: the one set of settings, the package, and the one set of boundaries.
enum class BackboneStage { in, out };

class EstateBackbone final : public ITool {
public:
    explicit EstateBackbone(BackboneStage stage) : stage_(stage) { arrange(); }
    const char* id_cstr() const noexcept override {
        return stage_ == BackboneStage::in ? "estate_backbone_in" : "estate_backbone_out";
    }
    const char* name_cstr() const noexcept override {
        return stage_ == BackboneStage::in ? "Estate backbone in" : "Estate backbone out";
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the package (magic 'HEBB', version 1): hz, ports, admittance, and the solve's library, entry,
    // buffers, sizes and extents (the law row's, for whoever sets it up).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HEBB"), 1) || !w(package_.hz)(std::uint64_t(package_.ports.size())).ok)
            return false;
        for (const auto& port : package_.ports)
            if (!w(port.name)(port.boundary)(port.scale).ok) return false;
        w(std::uint64_t(package_.admittance.size()));
        for (const auto& y : package_.admittance) w(y.real())(y.imag());
        w(package_.library)(package_.entry)(package_.buffers);
        w(std::uint64_t(package_.doubles.size()));
        for (const auto n : package_.doubles) w(std::uint64_t(n));
        return w(package_.extents).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        BackbonePackage p;
        std::uint64_t count{};
        if (!house::open_settings(r, house::magic("HEBB"), 1) || !r(p.hz)(count).ok || count > 4096 ||
            !std::isfinite(p.hz) || p.hz <= 0.)
            return false;
        for (std::uint64_t k = 0; k < count; ++k) {
            BackbonePort port;
            if (!r(port.name)(port.boundary)(port.scale).ok || port.name.empty() || port.boundary.empty() ||
                !std::isfinite(port.scale) || port.scale == 0.)
                return false;
            p.ports.push_back(std::move(port));
        }
        if (!r(count).ok || count != std::uint64_t(p.ports.size()) * p.ports.size()) return false;
        p.admittance.resize(std::size_t(count));
        for (auto& y : p.admittance) {
            double re{}, im{};
            if (!r(re)(im).ok || !std::isfinite(re) || !std::isfinite(im)) return false;
            y = {re, im};
        }
        if (!r(p.library)(p.entry)(p.buffers)(count).ok || count != p.buffers.size()) return false;
        for (std::uint64_t k = 0; k < count; ++k) {
            std::uint64_t n{};
            if (!r(n).ok || n > (1u << 26)) return false;
            p.doubles.push_back(std::size_t(n));
        }
        if (!r(p.extents).ok) return false;
        if (!p.ports.empty())
            for (const char* name : {"matrix", "rhs"})
                if (std::ranges::find(p.buffers, name) == p.buffers.end()) return false;
        package_ = std::move(p);
        arrange();
        solved_ = false;
        return true;
    }
    int32_t row_port_count() const override {
        return stage_ == BackboneStage::in ? int32_t(inputs_.size() + 1) : int32_t(order_.size() + 1);
    }
    ToolRowPort row_port(int32_t pin) const override {
        if (stage_ == BackboneStage::in) {
            const auto in_count = int32_t(inputs_.size());
            if (pin < in_count) {
                names_[std::size_t(pin)] = "norton " + inputs_[std::size_t(pin)];
                return {ToolPortKind::Argument, 0.f, float(pin + 1) / float(in_count + 2), names_[std::size_t(pin)].c_str(),
                        std::uint32_t(sizeof(BoundaryNorton))};
            }
            return {ToolPortKind::Argument, 0.f, float(in_count + 1) / float(in_count + 2), "recloser",
                    std::uint32_t(sizeof(double))};
        }
        const auto out = std::size_t(pin);
        if (out == order_.size()) return {ToolPortKind::Return, 1.f, 1.f, "meter", std::uint32_t(sizeof(BackboneMeter))};
        names_[out] = "volts " + order_[out];
        return {ToolPortKind::Return, 1.f, float(out + 1) / float(order_.size() + 1), names_[out].c_str(),
                std::uint32_t(sizeof(BoundaryVolts))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object || package_.ports.empty()) return;
        Fields f{*context.object};
        if (!f.resolve(*this)) return;
        if (stage_ == BackboneStage::in) take_in(*context.row_ports, f);
        else give_out(*context.row_ports, f);
    }
private:
    // The table object's fields this row works on, resolved by name each turn: a table without them gets nothing done.
    struct Fields {
        const ToolTableObject& object;
        double* matrix = nullptr;
        double* rhs = nullptr;
        double* changed = nullptr;
        double* recloser_open = nullptr;
        std::vector<double*> norton, have, buffers;
        double* find(const std::string& name, std::uint64_t at_least) const {
            std::uint64_t count{};
            const char* storage{};
            auto* p = static_cast<double*>(object.field(object.host, name.c_str(), &count, &storage));
            return p && storage && std::string_view(storage) == "float64" && count >= at_least ? p : nullptr;
        }
        bool resolve(const EstateBackbone& row) {
            const auto& pk = row.package_;
            const auto n = std::uint64_t(pk.ports.size());
            changed = find("backbone_changed", 1);
            recloser_open = find("recloser_open", 1);
            for (std::size_t slot = 0; slot < pk.buffers.size(); ++slot) {
                buffers.push_back(find(pk.buffers[slot], std::max<std::uint64_t>(pk.doubles[slot], 1)));
                if (!buffers.back()) return false;
                if (pk.buffers[slot] == "matrix") matrix = buffers.back();
                if (pk.buffers[slot] == "rhs") rhs = buffers.back();
            }
            if (matrix && find("matrix", 4 * n * n) != matrix) return false;
            if (rhs && find("rhs", 2 * n) != rhs) return false;
            for (const auto& boundary : row.inputs_) {
                norton.push_back(find("norton_" + boundary, 12));
                have.push_back(find("norton_" + boundary + "_have", 1));
                if (!norton.back() || !have.back()) return false;
            }
            return changed && recloser_open && matrix && rhs;
        }
    };

    void arrange() {
        order_ = package_.boundaries();
        inputs_.clear();
        for (const auto& boundary : order_)
            if (boundary != "recloser") inputs_.push_back(boundary);
        names_.assign(std::max<std::size_t>(order_.size(), inputs_.size()) + 2, std::string());
        sent_.assign(order_.size(), true);
        volts_.assign(order_.size(), {});
        metered_ = true;
    }
    static BoundaryNorton norton_of(const double* p) {
        BoundaryNorton norton;
        std::memcpy(&norton, p, sizeof(norton));
        return norton;
    }

    // Before the solve: take the boundaries' words, and when anything changed set the port equations into the law's
    // buffers (as mv_backbone_model.port_system builds them, on the real block form [[G,-B],[B,G]]).
    void take_in(const ToolRowPortAccess& ports, Fields& f) {
        const auto in_count = int32_t(inputs_.size());
        bool changed = !solved_;
        std::size_t used{};
        for (int32_t pin = 0; pin < in_count; ++pin)
            for (BoundaryNorton norton{}; ports.consume(ports.host, pin, &norton, sizeof(norton), &used);)
                if (used == sizeof(norton)) {
                    std::memcpy(f.norton[std::size_t(pin)], &norton, sizeof(norton));
                    *f.have[std::size_t(pin)] = 1.;
                    changed = true;
                }
        for (double closed{}; ports.consume(ports.host, in_count, &closed, sizeof(closed), &used);)
            if (used == sizeof(closed) && (closed != 0.) != (*f.recloser_open == 0.)) {
                *f.recloser_open = closed != 0. ? 0. : 1.;
                changed = true;
            }
        if (!changed) return;
        const auto n = package_.ports.size();
        std::vector<std::complex<double>> y = package_.admittance, current(n);
        for (std::size_t k = 0; k < n; ++k) {
            const auto& port = package_.ports[k];
            if (port.boundary != "city") y[k * n + k] += floor_s;
            const auto at = std::ranges::find(inputs_, port.boundary);
            if (at == inputs_.end()) continue;
            const auto slot = std::size_t(at - inputs_.begin());
            if (*f.have[slot] == 0.) continue;
            const auto phase = phase_of(k);
            const auto norton = norton_of(f.norton[slot]);
            const std::complex<double> admittance{norton.admittance_re[phase], norton.admittance_im[phase]};
            const std::complex<double> injected{norton.current_re[phase], norton.current_im[phase]};
            y[k * n + k] += admittance / (port.scale * port.scale);
            current[k] += injected / port.scale;
        }
        if (*f.recloser_open == 0.)
            for (const char phase : {'A', 'B', 'C'}) {
                const auto a = index_of(std::string("svc.") + phase), b = index_of(std::string("p1.") + phase);
                if (a >= n || b >= n) continue;
                y[a * n + a] += closed_s;
                y[b * n + b] += closed_s;
                y[a * n + b] -= closed_s;
                y[b * n + a] -= closed_s;
            }
        const auto real = 2 * n;
        for (std::size_t slot = 0; slot < f.buffers.size(); ++slot)
            std::fill_n(f.buffers[slot], package_.doubles[slot], 0.);
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j < n; ++j) {
                const auto value = y[i * n + j];
                f.matrix[i * real + j] = value.real();
                f.matrix[i * real + n + j] = -value.imag();
                f.matrix[(n + i) * real + j] = value.imag();
                f.matrix[(n + i) * real + n + j] = value.real();
            }
            f.rhs[i] = current[i].real();
            f.rhs[n + i] = current[i].imag();
        }
        *f.changed = 1.;
        solved_ = true;
    }

    // After the solve: when the law has answered, each boundary's port volts and the meter, held until they are sent.
    void give_out(const ToolRowPortAccess& ports, Fields& f) {
        if (*f.changed != 0.) {
            const auto n = package_.ports.size();
            volts_.assign(order_.size(), {});
            for (std::size_t k = 0; k < n; ++k) {
                const auto& port = package_.ports[k];
                const auto out = std::size_t(std::ranges::find(order_, port.boundary) - order_.begin());
                const auto phase = phase_of(k);
                volts_[out].re[phase] = f.rhs[k] / port.scale;
                volts_[out].im[phase] = f.rhs[n + k] / port.scale;
            }
            sent_.assign(order_.size(), false);
            // What each boundary takes from the backbone: S = V conj(Y V - I) per phase, its load |V|^2 conj(Y) and
            // its source V conj(I). The city's is what it delivers into the estate, with the sign turned.
            meter_ = {};
            for (std::size_t slot = 0; slot < inputs_.size(); ++slot) {
                if (*f.have[slot] == 0.) continue;
                const auto out = std::size_t(std::ranges::find(order_, inputs_[slot]) - order_.begin());
                const auto norton = norton_of(f.norton[slot]);
                for (int phase = 0; phase < 3; ++phase) {
                    const std::complex<double> v{volts_[out].re[phase], volts_[out].im[phase]};
                    const std::complex<double> y{norton.admittance_re[phase], norton.admittance_im[phase]};
                    const std::complex<double> i{norton.current_re[phase], norton.current_im[phase]};
                    const auto load = std::norm(v) * std::conj(y), source = v * std::conj(i);
                    if (inputs_[slot] == "city") {
                        meter_.service_w += (source - load).real();
                        meter_.service_var += (source - load).imag();
                    } else {
                        meter_.load_w += load.real();
                        meter_.load_var += load.imag();
                        meter_.generation_w += source.real();
                        meter_.generation_var += source.imag();
                    }
                }
            }
            metered_ = false;
            *f.changed = 0.;
        }
        for (std::size_t out = 0; out < order_.size(); ++out) {
            if (sent_[out] || !ports.can_publish(ports.host, int32_t(out), 1)) continue;
            ports.publish(ports.host, int32_t(out), &volts_[out], sizeof(BoundaryVolts));
            sent_[out] = true;
        }
        const auto meter_pin = int32_t(order_.size());
        if (!metered_ && ports.can_publish(ports.host, meter_pin, 1)) {
            ports.publish(ports.host, meter_pin, &meter_, sizeof(meter_));
            metered_ = true;
        }
    }
    std::size_t index_of(const std::string& name) const {
        for (std::size_t k = 0; k < package_.ports.size(); ++k)
            if (package_.ports[k].name == name) return k;
        return package_.ports.size();
    }
    // A port's phase within its boundary: the letter after its last '.', A B C.
    std::size_t phase_of(std::size_t k) const {
        const auto& name = package_.ports[k].name;
        const auto letter = name.back();
        return letter >= 'A' && letter <= 'C' ? std::size_t(letter - 'A') : 0;
    }

    BackboneStage stage_;
    BackbonePackage package_;
    std::vector<std::string> order_, inputs_;
    mutable std::vector<std::string> names_;
    // out: what a solve produced and what of it is still to be sent
    std::vector<BoundaryVolts> volts_;
    std::vector<bool> sent_;
    BackboneMeter meter_{};
    bool metered_ = true;
    // in: whether the first solve has been asked for
    bool solved_ = false;
};
class CityService final : public ITool {
public:
    CityService() { configure(); }
    const char* id_cstr() const noexcept override { return "city_service"; }
    const char* name_cstr() const noexcept override { return "City service"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the line kV, the short-circuit MVA and the X/R (magic 'HCTY', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCTY"), 1) && w(line_kv_)(mva_)(x_over_r_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        double kv{}, mva{}, xr{};
        if (!house::open_settings(r, house::magic("HCTY"), 1) || !r(kv)(mva)(xr).ok || !std::isfinite(kv) ||
            !std::isfinite(mva) || !std::isfinite(xr) || kv <= 0. || mva <= 0. || xr < 0.)
            return false;
        line_kv_ = kv;
        mva_ = mva;
        x_over_r_ = xr;
        configure();
        sent_ = false;
        return true;
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Return, 1.f, .5f, "norton", std::uint32_t(sizeof(BoundaryNorton))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (sent_ || !context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (!ports.can_publish(ports.host, 0, 1)) return;
        ports.publish(ports.host, 0, &norton_, sizeof(norton_));
        sent_ = true;
    }
private:
    void configure() {
        const double phase_v = line_kv_ * 1e3 / std::sqrt(3.);
        const double magnitude = line_kv_ * line_kv_ / mva_;   // ohms: (kV)^2 / MVA
        const std::complex<double> z = magnitude * std::complex<double>(1., x_over_r_) / std::hypot(1., x_over_r_);
        const auto admittance = 1. / z;
        constexpr double pi = 3.14159265358979323846;
        for (int k = 0; k < 3; ++k) {
            const auto source = std::polar(phase_v, -2. * pi * k / 3.);
            const auto injected = source * admittance;
            norton_.admittance_re[k] = admittance.real();
            norton_.admittance_im[k] = admittance.imag();
            norton_.current_re[k] = injected.real();
            norton_.current_im[k] = injected.imag();
        }
    }
    double line_kv_ = 12.47, mva_ = 100., x_over_r_ = 10.;
    BoundaryNorton norton_{};
    bool sent_ = false;
};
}  // namespace

ITool* make_city_service() { return new CityService(); }

ITool* make_estate_backbone_in() { return new EstateBackbone(BackboneStage::in); }
ITool* make_estate_backbone_out() { return new EstateBackbone(BackboneStage::out); }
}  // namespace studio::machines
