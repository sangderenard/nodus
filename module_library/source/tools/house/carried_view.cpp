// The carried page (carried_view.h). It stands between the shell's ports and the wires to the house as the work view does:
// closed, everything passes through; open, the shell's input is this row's and its picture takes the camera's place.
// Machine code: compiled with STUDIO_MACHINE_ROW.
#include "carried_view.h"
#include "item_tile.h"
#include "machine_signals.h"
#include "nodus_shell_contract.h"
#include "pixel_canvas.h"
#include "pixel_frame.h"

#include "tool_api.h"

namespace studio::machines {
namespace {

class CarriedView final : public ITool {
public:
    enum Pin { in_input, in_info, in_wheel, in_picture, in_pointer, in_belongings, out_input, out_info, out_wheel, out_picture, out_pointer, out_order, in_link, pins };
    ~CarriedView() override { if (frame_) nodus_tensor_destroy(frame_); }
    const char* id_cstr() const noexcept override { return "carried_view"; }
    const char* name_cstr() const noexcept override { return "Carried things"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { fit_ = true; return s_.deserialize(in); }
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"input", "display info", "wheel", "picture", "pointer", "belongings", "input to house",
                                                 "info to house", "wheel to house", "picture out", "pointer out", "inventory order", "link up"};
        static constexpr int sizes[pins]{sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), 8,
                                         sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), sizeof(InventoryOrder), 4};
        if (pin < 0 || pin >= pins) return {};
        const bool out = pin >= out_input && pin <= out_order;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f, .08f + .13f * float(out ? pin - out_input : pin == in_link ? 6 : pin), names[pin], std::uint32_t(sizes[pin])};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        port_ = context.row_ports;
        // What passes through waits in its own queue while the other side is full.
        NodusShellDisplayInfo info{};
        while (can(out_info) && take(in_info, info)) {
            if (int(info.width) != width_ || int(info.height) != height_) { width_ = int(info.width); height_ = int(info.height); fit_ = true; }
            put(out_info, info);
        }
        // What was told before this link is gone: ask for it again.
        for (std::int32_t up = 0; take(in_link, up);) { tell_ = up != 0; if (!up) { known_ = false; learn({}); } }
        if (tell_ && put(out_order, InventoryOrder{0, s_.actor - 1, inventory_tell, 0})) tell_ = false;
        for (std::uint64_t told = 0; take(in_belongings, told);) receive(told);
        NodusShellInputV2 input{};
        while (can(out_input) && take(in_input, input)) {
            const auto pressed = [&](int key) { return held(input,key) && !held(before_,key); };
            const bool has_catalogue = s_.live_catalogue || !s_.developer_catalogue.empty();
            const bool save_keys = has_catalogue &&
                (held(input,signals::key_lctrl) || held(input,signals::key_rctrl)) && held(input,signals::key_s);
            if (has_catalogue) {
                if (save_keys && pressed(signals::key_s)) ask(inventory_save,0);
                else if (!open_ && pressed(key_g)) ask(inventory_drop,0);
            }
            if (has_catalogue && pressed(key_f8)) {
                developer_ = !developer_;
                open_ = developer_;
                if (open_) {
                    if (s_.live_catalogue) {
                        catalogue_.clear(); catalogue_known_ = false; catalogue_page_ = 0;
                        ask(inventory_catalogue,0);
                    }
                    begin();
                }
            } else if (pressed(key_i)) {
                developer_ = false;
                open_ = !open_;
                if (open_) begin();
            } else if (developer_) {
                if (catalogue_page_ && pressed(key_left)) { --catalogue_page_; dirty_ = true; }
                if ((catalogue_page_+1)*catalogue_page_size < catalogue_size() && pressed(key_right)) {
                    ++catalogue_page_; dirty_ = true;
                }
                const auto first = catalogue_page_*catalogue_page_size;
                for (std::size_t i=0; i<catalogue_page_size && first+i<catalogue_size(); ++i)
                    if (pressed(30 + int(i))) {
                        ask(inventory_spawn,s_.live_catalogue ? catalogue_[first+i].first : std::int64_t(first+i));
                        developer_ = open_ = false;
                        break;
                    }
            } else if (open_) hand(input);
            before_ = input;
            if (save_keys) input.devices.keys[0] &= ~(std::uint64_t{1} << signals::key_s);
            if (!open_) put(out_input, input);
        }
        double turned = 0;
        while ((open_ || can(out_wheel)) && take(in_wheel, turned)) { if (open_) scroll(-turned * 120); else put(out_wheel, turned); }
        NodusShellPointer dot{};
        while (can(out_pointer) && take(in_pointer, dot)) put(out_pointer, open_ ? NodusShellPointer{} : dot);
        std::uint64_t handle = 0;
        while ((open_ || can(out_picture)) && take(in_picture, handle)) { if (open_) nodus_tensor_destroy(handle); else put(out_picture, handle); }
        if (!asked_.empty() && put(out_order, asked_.front())) asked_.erase(asked_.begin());
        if (!open_) return;
        if (let_go_) {
            NodusShellInputV2 still{};
            still.devices.mouse_captured = 1;
            if (put(out_input, still)) let_go_ = false;
        }
        if (frame_ && put(out_picture, frame_)) frame_ = 0;
        if (!frame_ && (dirty_ || fit_)) { frame_ = compose(); if (frame_ && put(out_picture, frame_)) frame_ = 0; }
    }

private:
    static constexpr int key_i = 12;                  // USB usage, as the other keys (machine_signals.h)
    static constexpr int key_g = 10, key_f8 = 65;
    static constexpr int key_right = 79, key_left = 80;
    static constexpr std::size_t catalogue_page_size = 9;
    static constexpr int bar = 34;

    template<class T> bool take(int pin, T& v) { std::size_t n = 0; return port_->consume(port_->host, pin, &v, sizeof(v), &n) && n == sizeof(v); }
    template<class T> bool put(int pin, const T& v) { return can(pin) && port_->publish(port_->host, pin, &v, sizeof(v)) != 0; }
    bool can(int pin) const { return port_->can_publish(port_->host, pin, 1) != 0; }
    static bool held(const NodusShellInputV2& i, int code) { return ((i.devices.keys[code >> 6] >> (code & 63)) & 1u) != 0; }
    void ask(std::int64_t action, std::int64_t target) { asked_.push_back({0,s_.actor-1,action,target}); }

    void begin() { let_go_ = dirty_ = true; x_ = width_ / 2.; y_ = height_ / 2.; scroll_ = 0; point(); }
    void learn(std::vector<CarriedKind> kinds) { if (kinds != kinds_) { kinds_ = std::move(kinds); fit_ = true; } dirty_ = true; }
    std::size_t catalogue_size() const { return s_.live_catalogue ? catalogue_.size() : s_.developer_catalogue.size(); }
    void learn_catalogue(const std::vector<std::int64_t>& packet) {
        if (packet.size() < 2) return;
        std::vector<std::pair<std::int64_t,std::string>> entries;
        for (std::size_t at=2; at<packet.size();) {
            if (packet.size()-at < 2) return;
            const auto target = packet[at++], length = packet[at++];
            if (target < 0 || length < 1 || length > 400 || std::uint64_t(length) > packet.size()-at) return;
            auto& title = entries.emplace_back(target,std::string{}).second;
            for (int i=0; i<length; ++i) title.push_back(char(packet[at++]));
        }
        catalogue_ = std::move(entries);
        catalogue_unavailable_ = packet[1] != 0;
        catalogue_known_ = dirty_ = true;
        if (catalogue_page_*catalogue_page_size >= catalogue_.size()) catalogue_page_ = 0;
    }
    void receive(std::uint64_t told) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(told, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_I64 && d.rank == 1) {
            std::vector<std::int64_t> v(std::size_t(d.shape[0]));
            if (nodus_tensor_read(told, 0, v.data(), v.size() * 8) == std::int64_t(v.size() * 8)) {
                if (!v.empty() && v.front() == inventory_catalogue_packet) learn_catalogue(v);
                else { known_ = true; learn(carried_kinds(v, s_.actor)); }
            }
        }
        nodus_tensor_destroy(told);
    }
    void scroll(double by) {
        const double to = std::clamp(scroll_ + by, 0., std::max(0., double(page_.height - (high_ - bar))));
        if (to != scroll_) { scroll_ = to; dirty_ = true; point(); }
    }
    int left() const { return (wide_ - page_.width) / 2; }
    void point() {                                    // the thing under the pointer
        int now = -1;
        const int px = int(x_) - left(), py = int(y_ - bar + scroll_);
        if (y_ >= bar && px >= 0 && py >= 0 && columns_ && px / cell_w_ < columns_) {
            const int k = py / cell_h_ * columns_ + px / cell_w_;
            if (k < int(kinds_.size())) now = k;
        }
        if (now != hover_) { hover_ = now; dirty_ = true; }
    }
    void hand(const NodusShellInputV2& input) {
        if (input.devices.mouse_dx != 0 || input.devices.mouse_dy != 0) {
            x_ = std::clamp(x_ + input.devices.mouse_dx, 0., double(width_ - 1));
            y_ = std::clamp(y_ + input.devices.mouse_dy, 0., double(height_ - 1));
            dirty_ = true;
            point();
        }
        if (input.mouse_presses[0] && hover_ >= 0) asked_.push_back({0, s_.actor - 1, inventory_hold, kinds_[std::size_t(hover_)].item - 1});
    }
    std::string name(const CarriedKind& k) const { return k.look > 0 && std::uint64_t(k.look) <= s_.names.size() ? s_.names[std::size_t(k.look - 1)] : "Part"; }

    // Every tile, drawn when what is carried changes, or the display's size does.
    void lay_out() {
        wide_ = std::clamp(width_, 320, 3840); high_ = std::clamp(height_, 240, 2160);
        const float s = std::max(1.f, std::min(float(high_) / 720.f, float(wide_) / 900.f));
        const float letters = std::max(1.f, std::round(1.5f * s));
        cell_w_ = int(176 * s); cell_h_ = int(142 * s);
        columns_ = std::max(1, std::min(wide_ - 24, int(1100 * s)) / cell_w_);
        const int rows = (int(kinds_.size()) + columns_ - 1) / columns_;
        page_ = PixelCanvas(columns_ * cell_w_, rows * cell_h_);
        page_.clear(ground);
        const float gap = std::floor(5 * s), tw = float(cell_w_) - 2 * gap, th = std::floor(108 * s);
        for (std::size_t k = 0; k < kinds_.size(); ++k) {
            const auto& kind = kinds_[k];
            const float x = float(int(k) % columns_ * cell_w_) + gap, y = float(int(k) / columns_ * cell_h_) + gap;
            if (kind.held) page_.box(x - 3, y - 3, tw + 6, th + 6, gold);
            page_.box(x, y, tw, th, tile);
            item_picture(page_, s_, kind.look, x, y, tw, th, tile);
            if (kind.slot) {
                page_.text(x + 6, y + 6, std::to_string(kind.slot % 10), letters + 1, kind.held ? gold : pale);
                if (kind.slot == 8) page_.box(x + 6, y + 6 + 4 * (letters + 1), letters + 1, 2 * (letters + 1), kind.held ? gold : pale);   // as in hotbar.cpp
            }
            if (kind.count > 1) {
                const auto many = "x " + std::to_string(kind.count);
                page_.text(x + tw - PixelCanvas::text_width(many) * letters - 6, y + 6, many, letters, pale);
            }
            auto label = name(kind);
            while (label.size() > 1 && PixelCanvas::text_width(label) * letters > tw) label.pop_back();
            page_.text(x, y + th + 5 * s, label, letters, pale);
        }
        fit_ = false;
        scroll_ = std::clamp(scroll_, 0., std::max(0., double(page_.height - (high_ - bar))));
        hover_ = -1;
        point();
    }
    std::uint64_t compose() {
        if (fit_) lay_out();
        PixelCanvas c(wide_, high_);
        c.clear(ground);
        if (developer_) {
            c.text(14,12,"Developer placement",2,gold);
            const auto first = catalogue_page_*catalogue_page_size;
            c.text(14,36,s_.live_catalogue && !catalogue_known_ ? "Loading object catalogue..." :
                         catalogue_unavailable_ ? "Meowdoku permissions are unavailable." :
                         catalogue_size() == 0 ? "No approved objects for this map and account." :
                         "Pick an item to place on the floor ahead.",1,pale);
            for (std::size_t i=0; i<catalogue_page_size && first+i<catalogue_size(); ++i) {
                const auto& title = s_.live_catalogue ? catalogue_[first+i].second : s_.developer_catalogue[first+i];
                c.text(14,float(63+24*i),std::to_string(i+1) + "  " + title,2,pale);
            }
            c.text(14,float(high_-22),catalogue_size() > catalogue_page_size ?
                   "Left / Right changes page   F8 closes" : "F8 closes   Ctrl+S saves the map",1,gold);
            dirty_ = false;
            return c.frame();
        }
        const int from = int(std::lround(scroll_)), at = left();
        for (int y = 0; y < page_.height - from && bar + y < high_; ++y)
            std::copy_n(&page_.rgba[std::size_t(from + y) * std::size_t(page_.width) * 4], std::size_t(page_.width) * 4,
                        &c.rgba[(std::size_t(bar + y) * std::size_t(wide_) + std::size_t(at)) * 4]);
        if (hover_ >= 0) {
            const float x = float(at + hover_ % columns_ * cell_w_), y = float(bar + hover_ / columns_ * cell_h_ - from), w = float(cell_w_ - 1), h = float(cell_h_ - 1);
            c.line(x, y, x + w, y, gold); c.line(x, y + h, x + w, y + h, gold); c.line(x, y, x, y + h, gold); c.line(x + w, y, x + w, y + h, gold);
        }
        c.box(0, 0, float(wide_), float(bar), dark);
        c.text(10, 9, !known_ ? "The house has not said what you carry yet" : kinds_.empty() ? "You carry nothing. E takes what is in front of you." :
                      hover_ >= 0 ? "Click: take in the hand - " + name(kinds_[std::size_t(hover_)]) : "What you carry. Click a thing to have it in the hand.", 2, pale);
        c.text(float(wide_) - PixelCanvas::text_width("I closes") * 2 - 10, 9, "I closes", 2, gold);
        if (page_.height > high_ - bar) {
            const float room = float(high_ - bar), size = std::max(24.f, room * room / float(page_.height));
            c.box(float(wide_) - 7, float(bar) + (room - size) * float(scroll_ / (page_.height - room)), 5, size, gold);
        }
        for (int i = 0; i < 16; ++i) c.line(float(x_), float(y_) + float(i), float(x_) + float(std::min(i, 16 - i) * 2 / 3 + i / 4), float(y_) + float(i), i < 14 ? pale : dark);
        dirty_ = false;
        return c.frame();
    }

    static constexpr PixelColor ground{11, 16, 19, 255}, tile{29, 42, 50, 255}, gold{230, 186, 115, 255}, pale{214, 226, 224, 255}, dark{16, 22, 27, 255};
    HotbarSettings s_;
    const ToolRowPortAccess* port_{};
    bool open_{}, developer_{}, dirty_{}, fit_{true}, let_go_{}, tell_{}, known_{};
    int width_{1280}, height_{720}, wide_{1280}, high_{720}, columns_{}, cell_w_{1}, cell_h_{1}, hover_{-1};
    double x_{}, y_{}, scroll_{};
    std::uint64_t frame_{};
    NodusShellInputV2 before_{};
    std::vector<CarriedKind> kinds_;
    std::vector<std::pair<std::int64_t,std::string>> catalogue_;
    std::size_t catalogue_page_{};
    bool catalogue_known_{}, catalogue_unavailable_{};
    std::vector<InventoryOrder> asked_;
    PixelCanvas page_;
};

}  // namespace

ITool* make_carried_view() { return new CarriedView(); }

}  // namespace studio::machines
