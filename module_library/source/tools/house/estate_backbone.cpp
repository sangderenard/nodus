// The estate's 12.47 kV backbone. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "estate_backbone.h"

#include "row_settings.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <utility>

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

class EstateBackbone final : public ITool {
public:
    EstateBackbone(std::string id, BackbonePackage package) : id_(std::move(id)), package_(std::move(package)) {
        order_ = package_.boundaries();
        for (const auto& boundary : order_)
            if (boundary != "recloser") inputs_.push_back(boundary);
        held_.resize(inputs_.size());
        have_.assign(inputs_.size(), false);
        for (std::size_t slot = 0; slot < package_.buffers.size(); ++slot) {
            storage_.emplace_back(package_.doubles[slot], 0.);
            if (package_.buffers[slot] == "matrix") matrix_ = slot;
            if (package_.buffers[slot] == "rhs") rhs_ = slot;
        }
        pointers_.resize(storage_.size());
        for (std::size_t slot = 0; slot < storage_.size(); ++slot) pointers_[slot] = storage_[slot].data();
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Estate backbone"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return int32_t(inputs_.size() + 1 + order_.size() + 1); }
    ToolRowPort row_port(int32_t pin) const override {
        const auto in_count = int32_t(inputs_.size());
        if (pin < in_count) {
            names_[std::size_t(pin)] = "norton " + inputs_[std::size_t(pin)];
            return {ToolPortKind::Argument, 0.f, float(pin + 1) / float(in_count + 2), names_[std::size_t(pin)].c_str(),
                    std::uint32_t(sizeof(BoundaryNorton))};
        }
        if (pin == in_count)
            return {ToolPortKind::Argument, 0.f, float(in_count + 1) / float(in_count + 2), "recloser",
                    std::uint32_t(sizeof(double))};
        const auto out = std::size_t(pin - in_count - 1);
        if (out == order_.size())
            return {ToolPortKind::Return, 1.f, 1.f, "meter", std::uint32_t(sizeof(BackboneMeter))};
        names_[std::size_t(pin)] = "volts " + order_[out];
        return {ToolPortKind::Return, 1.f, float(out + 1) / float(order_.size() + 1), names_[std::size_t(pin)].c_str(),
                std::uint32_t(sizeof(BoundaryVolts))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !package_.solve) return;
        const auto& ports = *context.row_ports;
        const auto in_count = int32_t(inputs_.size());
        bool changed = !solved_;
        std::size_t used{};
        for (int32_t pin = 0; pin < in_count; ++pin)
            for (BoundaryNorton norton{}; ports.consume(ports.host, pin, &norton, sizeof(norton), &used);)
                if (used == sizeof(norton)) {
                    held_[std::size_t(pin)] = norton;
                    have_[std::size_t(pin)] = true;
                    changed = true;
                }
        for (double closed{}; ports.consume(ports.host, in_count, &closed, sizeof(closed), &used);)
            if (used == sizeof(closed) && (closed != 0.) != closed_) {
                closed_ = closed != 0.;
                changed = true;
            }
        if (changed) solve();
        for (std::size_t out = 0; out < order_.size(); ++out) {
            const auto pin = in_count + 1 + int32_t(out);
            if (sent_[out] || !ports.can_publish(ports.host, pin, 1)) continue;
            ports.publish(ports.host, pin, &volts_[out], sizeof(BoundaryVolts));
            sent_[out] = true;
        }
        const auto meter_pin = in_count + 1 + int32_t(order_.size());
        if (!metered_ && ports.can_publish(ports.host, meter_pin, 1)) {
            ports.publish(ports.host, meter_pin, &meter_, sizeof(meter_));
            metered_ = true;
        }
    }
private:
    // The port equations, as mv_backbone_model.port_system builds them, on the real block form [[G,-B],[B,G]].
    void solve() {
        const auto n = package_.ports.size();
        std::vector<std::complex<double>> y = package_.admittance, current(n);
        for (std::size_t k = 0; k < n; ++k) {
            const auto& port = package_.ports[k];
            if (port.boundary != "city") y[k * n + k] += floor_s;
            const auto at = std::ranges::find(inputs_, port.boundary);
            if (at == inputs_.end()) continue;
            const auto slot = std::size_t(at - inputs_.begin());
            if (!have_[slot]) continue;
            const auto phase = phase_of(k);
            const auto& norton = held_[slot];
            const std::complex<double> admittance{norton.admittance_re[phase], norton.admittance_im[phase]};
            const std::complex<double> injected{norton.current_re[phase], norton.current_im[phase]};
            y[k * n + k] += admittance / (port.scale * port.scale);
            current[k] += injected / port.scale;
        }
        if (closed_)
            for (const char phase : {'A', 'B', 'C'}) {
                const auto a = index_of(std::string("svc.") + phase), b = index_of(std::string("p1.") + phase);
                if (a >= n || b >= n) continue;
                y[a * n + a] += closed_s;
                y[b * n + b] += closed_s;
                y[a * n + b] -= closed_s;
                y[b * n + a] -= closed_s;
            }
        const auto real = 2 * n;
        auto& matrix = storage_[matrix_];
        auto& rhs = storage_[rhs_];
        for (auto& buffer : storage_) std::ranges::fill(buffer, 0.);
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j < n; ++j) {
                const auto value = y[i * n + j];
                matrix[i * real + j] = value.real();
                matrix[i * real + n + j] = -value.imag();
                matrix[(n + i) * real + j] = value.imag();
                matrix[(n + i) * real + n + j] = value.real();
            }
            rhs[i] = current[i].real();
            rhs[n + i] = current[i].imag();
        }
        package_.solve(pointers_.data(), package_.extents.empty() ? nullptr : package_.extents.data());
        volts_.assign(order_.size(), {});
        for (std::size_t k = 0; k < n; ++k) {
            const auto& port = package_.ports[k];
            const auto out = std::size_t(std::ranges::find(order_, port.boundary) - order_.begin());
            const auto phase = phase_of(k);
            volts_[out].re[phase] = rhs[k] / port.scale;
            volts_[out].im[phase] = rhs[n + k] / port.scale;
        }
        sent_.assign(order_.size(), false);
        // What each boundary takes from the backbone: S = V conj(Y V - I) per phase, its load |V|^2 conj(Y) and its
        // source V conj(I). The city's is what it delivers into the estate, with the sign turned.
        meter_ = {};
        for (std::size_t slot = 0; slot < inputs_.size(); ++slot) {
            if (!have_[slot]) continue;
            const auto out = std::size_t(std::ranges::find(order_, inputs_[slot]) - order_.begin());
            const auto& norton = held_[slot];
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
        solved_ = true;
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

    std::string id_;
    BackbonePackage package_;
    std::vector<std::string> order_, inputs_;
    mutable std::vector<std::string> names_ = std::vector<std::string>(64);
    std::vector<BoundaryNorton> held_;
    std::vector<bool> have_, sent_;
    std::vector<BoundaryVolts> volts_;
    std::vector<std::vector<double>> storage_;
    std::vector<void*> pointers_;
    std::size_t matrix_{}, rhs_{};
    BackboneMeter meter_{};
    bool closed_ = true, solved_ = false, metered_ = true;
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

ITool* make_estate_backbone(std::string id, BackbonePackage package) {
    return new EstateBackbone(std::move(id), std::move(package));
}
}  // namespace studio::machines
