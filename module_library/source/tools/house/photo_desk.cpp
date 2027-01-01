// The Bright Studio's photo desk (photo_desk.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "photo_desk.h"

#include "house_map.h"
#include "inventory.h"
#include "pixel_canvas.h"
#include "tool_api.h"
#include "walk_signals.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <sstream>

namespace studio::machines {
namespace {

using studio_set::Place;
using studio_set::Pose;

constexpr int kScreenWidth = 960, kScreenHeight = 600;
constexpr double kMargin = .06;          // of the face, around it in the picture
constexpr double kFaceDensity = 8000.;  // pixels a metre for a control-face photograph
constexpr double kFaceLongest = 8192.; // assembled from sensor tiles
constexpr double kLongest = 4096.;     // ordinary handheld exposure
constexpr Pose kAsBuilt{1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.};

std::string lower(std::string text) {
    for (char& c : text) c = c == '_' || c == '-' ? ' ' : char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
std::string number(double value, int places) {
    char text[48]{};
    std::snprintf(text, sizeof(text), "%.*f", places, value);
    return text;
}

class PhotoDesk final : public ITool {
public:
    ~PhotoDesk() override { drop(); }
    const char* id_cstr() const noexcept override { return "photo_desk"; }
    const char* name_cstr() const noexcept override { return "Photo desk"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { drop(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        drop();
        stands_.clear();
        for (const auto& u : s_.units) if (u.pose > 0) stands_[u.pose] = kAsBuilt;
        for (const auto& c : s_.cords) for (const int pose : c.poses) stands_[pose] = kAsBuilt;
        chosen_ = 0;
        series_ = waiting_ = false;
        player_pose_.reset();
        hands_ = {};
        menu_ = {};
        sent_menu_.reset();
        picture_ = {};
        say(s_.subjects.empty() ? "The house lists no machine to photograph" : "Ready");
        return true;
    }
    int32_t row_port_count() const override { return 11; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .1f, "commands", sizeof(PhotoCommand)};
        case 1: return {ToolPortKind::Return, 1.f, .2f, "stands", sizeof(WalkEdit)};
        case 2: return {ToolPortKind::Return, 1.f, .4f, "camera head", 8};
        case 3: return {ToolPortKind::Return, 1.f, .6f, "photo order", 8};
        case 4: return {ToolPortKind::Argument, 0.f, .6f, "photo", sizeof(PhotoTaken)};
        case 5: return {ToolPortKind::Return, 1.f, .8f, "screen", 8};
        case 7: return {ToolPortKind::Argument, 0.f, .8f, "player pose", sizeof(PlayerPhotoPose)};
        case 8: return {ToolPortKind::Argument, 0.f, .88f, "player hands", sizeof(ActorHand)};
        case 9: return {ToolPortKind::Argument, 0.f, .96f, "camera use", sizeof(AdmittedFire)};
        case 10: return {ToolPortKind::Return, 1.f, .99f, "camera menu", sizeof(PlayerCameraMenu)};
        default: return {ToolPortKind::Return, 1.f, .95f, "print", sizeof(PhotoPrint)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoTaken taken{}; ports.consume(ports.host, 4, &taken, sizeof(taken), &used);)
            if (used == sizeof(taken)) receive(taken);
        for (PlayerPhotoPose pose{}; ports.consume(ports.host, 7, &pose, sizeof(pose), &used);)
            if (used == sizeof(pose) && pose.vertical_fov > 0. && pose.vertical_fov < 180. &&
                pose.aspect >= .125 && pose.aspect <= 8. &&
                std::ranges::all_of(pose.eye, [](double v) { return std::isfinite(v); }) &&
                std::abs(std::hypot(pose.direction[0], pose.direction[1], pose.direction[2]) - 1.) < .001)
                player_pose_ = pose;
        for (ActorHand hand{}; ports.consume(ports.host, 8, &hand, sizeof(hand), &used);)
            if (used == sizeof(hand)) hands_.hear(hand);
        if (!holding_camera()) menu_.open = false;
        for (PhotoCommand c{}; ports.consume(ports.host, 0, &c, sizeof(c), &used);)
            if (used == sizeof(c)) { c.text.back() = 0; command(c.text.data()); }
        for (AdmittedFire use{}; ports.consume(ports.host, 9, &use, sizeof(use), &used);) {
            if (used != sizeof(use) || !holding_camera() || hands_.here() != use.actor || menu_.open || !player_pose_)
                continue;
            auto pose = *player_pose_;
            pose.eye = use.eye;
            pose.direction = use.direction;
            shoot_here(pose, menu_.quality);
        }
        menu_.busy = waiting_ && std::string_view(what_.name.data()) == "player-camera";
        if (menu_ != sent_menu_ && ports.connected && ports.connected(ports.host, 10) &&
            ports.can_publish(ports.host, 10, 1) && ports.publish(ports.host, 10, &menu_, sizeof(menu_)))
            sent_menu_ = menu_;
        while (!moves_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &moves_.front(), sizeof(WalkEdit)))
            moves_.pop_front();
        send(ports, 2, camera_);
        // The order goes last: the raster holds it until the stands it names have arrived.
        if (moves_.empty()) send(ports, 3, order_);
        if (print_.image && ports.connected && !ports.connected(ports.host, 6)) drop_print();
        if (print_.image && ports.can_publish(ports.host, 6, 1) && ports.publish(ports.host, 6, &print_, sizeof(print_))) print_ = {};
        if (print_next_ && !print_.image) next_of_series();
        if (ports.connected && !ports.connected(ports.host, 5)) return;
        if (stale_ && !screen_) { screen_ = draw(); stale_ = false; }
        if (screen_ && ports.can_publish(ports.host, 5, 1) && ports.publish(ports.host, 5, &screen_, sizeof(screen_))) screen_ = 0;
    }

private:
    void drop_print() {
        if (print_.image) nodus_tensor_destroy(print_.image);
        print_ = {};
    }
    void drop() {
        drop_print();
        if (screen_) nodus_tensor_destroy(screen_);
        screen_ = 0;
        moves_.clear(); camera_.clear(); order_.clear();
    }
    void say(std::string text) {
        if (std::getenv("NODUS_HOUSE_PHOTO_TRACE")) {
            std::fprintf(stderr, "[photo desk] %s\n", text.c_str());
            std::fflush(stderr);
        }
        status_ = std::move(text);
        stale_ = true;
    }

    static bool send(const ToolRowPortAccess& ports, int pin, std::vector<double>& values) {
        if (values.empty() || !ports.can_publish(ports.host, pin, 1)) return false;
        const std::uint64_t shape = values.size();
        const auto tensor = nodus_tensor_create(NODUS_DTYPE_F64, 1, &shape);
        const auto bytes = values.size() * sizeof(double);
        if (!tensor) return false;
        if (nodus_tensor_write(tensor, 0, values.data(), bytes) != std::int64_t(bytes) || !ports.publish(ports.host, pin, &tensor, sizeof(tensor))) {
            nodus_tensor_destroy(tensor);
            return false;
        }
        values.clear();
        return true;
    }

    const PhotoSubject& subject() const { return s_.subjects[chosen_]; }
    // The first machine after the chosen one, forwards or back, that `fits`; the chosen one when there is none.
    template <class Fits> bool step(int by, Fits fits) {
        const int n = int(s_.subjects.size());
        for (int i = 1; i <= n; ++i) {
            const auto k = std::size_t(((int(chosen_) + by * i) % n + n) % n);
            if (!fits(s_.subjects[k])) continue;
            chosen_ = k;
            return true;
        }
        return false;
    }
    bool find(const std::string& words) {
        const auto fits = [&](const PhotoSubject& s) {
            const auto all = " " + lower(s.name + " " + s.title + " " + s.side);
            std::istringstream in(lower(words));
            for (std::string word; in >> word;) if (all.find(word) == std::string::npos) return false;
            return true;
        };
        // The closest name first: the one with the fewest letters the words do not account for.
        std::optional<std::size_t> best;
        for (std::size_t k = 0; k < s_.subjects.size(); ++k)
            if (fits(s_.subjects[k]) && (!best || s_.subjects[k].name.size() < s_.subjects[*best].name.size())) best = k;
        if (best) chosen_ = *best;
        return best.has_value();
    }

    void command(const std::string& line) {
        std::istringstream in(line);
        std::string word, words;
        in >> word;
        std::getline(in >> std::ws, words);
        if (word == "clear") { clear(); return; }
        if (word == "shoot-here") {
            if (player_pose_) shoot_here(*player_pose_);
            else say("Waiting for the player's camera pose");
            return;
        }
        if (word == "camera-menu") {
            if (holding_camera()) menu_.open = !menu_.open;
            return;
        }
        if (word == "camera-standard" || word == "camera-detail") {
            if (menu_.open && holding_camera()) menu_.quality = word == "camera-detail" ? 2 : 1;
            return;
        }
        if (s_.subjects.empty()) { say("The house lists no machine to photograph"); return; }
        series_ = false;
        if (word == "next" || word == "prev") {
            step(word == "next" ? 1 : -1, [&](const PhotoSubject& s) { return s.name != subject().name; });
            say("Chosen");
        } else if (word == "rack") {
            // A rack is what other machines are named under.
            const bool found = step(1, [&](const PhotoSubject& s) {
                return s.name != subject().name && std::ranges::any_of(s_.subjects, [&](const PhotoSubject& o) { return o.name.starts_with(s.name + "/"); });
            });
            say(found ? "Chosen" : "There is no other rack");
        } else if (word == "side") {
            step(1, [&](const PhotoSubject& s) { return s.name == subject().name; });
            say("Chosen");
        } else if (word == "find" || word == "place" || word == "shoot" ||
                   word == "shoot-fill" || word == "shoot-fill-floor") {
            if (!words.empty() && !find(words)) { say("No machine is called " + words); return; }
            if (word == "find") say("Chosen");
            else set_up(word != "place", word.starts_with("shoot-fill"), word == "shoot-fill-floor");
        } else if (word == "all") {
            series_ = true;
            shot_ = refused_ = 0;
            end_ = chosen_;
            set_up(true);
        } else say("I do not know the word " + word);
    }

    bool holding_camera() const { return s_.handheld > 0 && hands_.mine() == s_.handheld; }

    void shoot_here(const PlayerPhotoPose& pose, int quality = 0) {
        if (waiting_) { say("Exposure already in progress"); return; }
        PhotoOrder order;
        order.ticket = ++ticket_;
        order.eye = pose.eye;
        order.direction = pose.direction;
        order.vertical_fov = pose.vertical_fov;
        order.width = int(std::lround(kLongest * std::min(1., pose.aspect)));
        order.height = int(std::lround(kLongest * std::min(1., 1. / pose.aspect)));
        order.player_view = true;
        order.job = RenderJob::player_camera;
        order.player_quality = quality;
        order.subject = kAsBuilt;
        order_ = encode_photo_order(order);
        series_ = false;
        waiting_ = shooting_ = true;
        what_ = {};
        constexpr char name[] = "player-camera";
        constexpr char title[] = "Player camera";
        std::ranges::copy(name, what_.name.begin());
        std::ranges::copy(title, what_.title.begin());
        what_.middle = pose.eye;
        say("Player camera exposure in progress");
    }

    void move(const std::string& unit, const Pose& pose) {
        for (const auto& u : s_.units) if (u.name == unit && u.pose > 0) stands_[u.pose] = pose;
    }
    const PhotoUnit* unit(const std::string& name) const {
        for (const auto& u : s_.units) if (u.name == name) return &u;
        return nullptr;
    }
    // Each floor cord is laid to where its stand's cord comes down; that one hangs from the lamp, so it turns with the head.
    void trail_cords() {
        for (const auto& c : s_.cords) {
            const auto* head = unit(c.unit + "_head");
            const auto* u = head ? head : unit(c.unit);
            const auto at = u ? stands_.find(u->pose) : stands_.end();
            if (at == stands_.end() || at->second == kAsBuilt) continue;
            const auto poses = studio_set::cord_poses({c.anchor, c.foot, c.elbow}, studio_set::moved(at->second, c.foot),
                                                      {s_.room[2], s_.room[4]}, {s_.room[3], s_.room[5]});
            for (std::size_t i = 0; i < 2; ++i) stands_[c.poses[i]] = poses[i];
        }
    }
    // Sends every unit its place; one that is there already is sent nothing.
    void send_stands(const std::map<int, Pose>& before) {
        for (const auto& [pose, matrix] : stands_)
            if (const auto was = before.find(pose); was == before.end() || was->second != matrix)
                moves_.push_back(WalkEdit{WalkEdit::pose, pose, 0, matrix});
    }
    // A stand's head takes `pose`; its legs go with it and stay on the floor.
    void move_stand(const std::string& name, Pose pose) {
        move(name + "_head", pose);
        pose[13] = 0.;
        move(name, pose);
    }

    bool set_up(bool shoot, bool forward_fill = false, bool floor_shot = false) {
        const auto& who = subject();
        const auto& r = s_.room;
        const studio_set::Room room{r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12]};
        const studio_set::Lens lens{s_.lens[0], s_.lens[1], s_.lens[2], s_.lens[3], s_.lens[4]};
        const studio_set::Face face{{who.middle, who.yaw}, 2. * who.half[0], 2. * who.half[1], who.low, who.high};
        const auto set = studio_set::plan(room, lens, face, kMargin, !floor_shot);
        if (!set.why.empty()) {
            ++refused_;
            say("No picture: " + set.why);
            return next_of_series();
        }
        const auto* fill = forward_fill ? unit("fill_head") : nullptr;
        const auto lower_fill = studio_set::forward_fill_place(room.floor, set.camera);
        auto fill_place = lower_fill;
        // A low floor shot has no room under its lens. Keep the softbox in
        // front of the camera, just outside its ray cone on the roomier side.
        if (forward_fill && floor_shot && fill_place.at[1] + .26 >= set.camera.at[1]) {
            const double side = room.right - set.camera.at[0] >= set.camera.at[0] - room.left ? 1. : -1.;
            fill_place.at[0] += side * (face.width * .5 + .55);
            fill_place.yaw = std::atan2(set.machine.at[0] - fill_place.at[0],
                                        set.machine.at[2] - fill_place.at[2]) / studio_set::degrees;
        }
        if (forward_fill && (!fill || fill_place.at[2] - .24 <= set.machine.at[2] ||
                             fill_place.at[0] - .38 < room.left || fill_place.at[0] + .38 > room.right ||
                             (!floor_shot && fill_place.at[1] + .26 >= set.camera.at[1]))) {
            say("No picture: the lower fill cannot fit between the camera and the subject");
            return false;
        }
        const auto before = stands_;
        for (auto& [pose, matrix] : stands_) matrix = kAsBuilt;
        move("stage", studio_set::pose_between({{room.stage_x, room.floor, room.stage_z}, 0.}, set.table));
        const double built_yaw = std::atan2(s_.direction[0], s_.direction[2]) / studio_set::degrees;
        move_stand("camera", studio_set::pose_between({s_.eye, built_yaw}, set.camera));
        // At floor height the front leg crosses the level camera's rays.
        // Leave the tall tripod parked and bring only the head and plate down.
        if (floor_shot) move("camera", kAsBuilt);
        for (const auto& [name, to] : {std::pair{"key_left", set.lamp_left}, std::pair{"key_right", set.lamp_right}})
            if (const auto* head = unit(std::string(name) + "_head")) move_stand(name, studio_set::pose_between({head->at, head->yaw}, to));
        if (fill) move_stand("fill", studio_set::pose_between({fill->at, fill->yaw}, fill_place));
        trail_cords();
        send_stands(before);
        camera_ = {set.camera.at[0], set.camera.at[1], set.camera.at[2], 0., 0., -1., double(s_.head)};

        PhotoOrder order;
        order.ticket = ++ticket_;
        const double wide = face.width * (1. + 2. * kMargin), tall = face.height * (1. + 2. * kMargin);
        const double density = std::min(kFaceDensity, kFaceLongest / std::max(wide, tall));
        if (shoot) {
            order.width = std::max(16, int(std::lround(wide * density)));
            order.height = std::max(16, int(std::lround(tall * density)));
        }
        order.eye = set.camera.at;
        order.studio = {room.left, room.floor, room.back, room.right, room.ceiling, room.front};
        order.vertical_fov = 2. * std::atan(.5 * tall / set.distance) / studio_set::degrees;
        order.subject = studio_set::pose_between({who.middle, who.yaw}, set.machine);
        order.parts = who.parts;
        order.underlight_off = floor_shot;
        for (const auto& [pose, matrix] : stands_) order.stands.emplace_back(pose, matrix);
        order_ = encode_photo_order(order);
        waiting_ = true;
        shooting_ = shoot;
        what_ = {};
        const auto name = [](auto& to, const std::string& from) { std::ranges::copy_n(from.begin(), std::ptrdiff_t(std::min(from.size(), to.size() - 1)), to.begin()); };
        name(what_.name, who.name);
        name(what_.title, who.title);
        name(what_.side, who.side);
        what_.middle = who.middle;
        what_.yaw = who.yaw;
        what_.scale = order.height ? tall / order.height : 0.;
        what_.distance = set.distance;
        set_ = std::string(set.on_table ? "on the table" : "on the floor") + ", " + number(set.focal_mm, 0) + " mm at " + number(set.distance, 2) + " m";
        say(shoot ? "Setting up, then taking the picture" : "Setting up");
        return true;
    }
    void clear() {
        const auto before = stands_;
        for (auto& [pose, matrix] : stands_) matrix = kAsBuilt;
        send_stands(before);
        camera_ = {s_.eye[0], s_.eye[1], s_.eye[2], s_.direction[0], s_.direction[1], s_.direction[2], double(s_.head)};
        PhotoOrder order;
        order.ticket = ++ticket_;
        order_ = encode_photo_order(order);
        waiting_ = series_ = shooting_ = false;
        set_.clear();
        say("The studio is as it was built");
    }
    bool next_of_series() {
        print_next_ = false;
        if (!series_) return false;
        const auto next = (chosen_ + 1) % s_.subjects.size();
        if (next == end_) {
            series_ = false;
            say("All done: " + std::to_string(shot_) + " pictures, " + std::to_string(refused_) + " machines do not fit the studio");
            return false;
        }
        chosen_ = next;
        return set_up(true);
    }
    void receive(const PhotoTaken& taken) {
        const bool mine = waiting_ && taken.ticket == ticket_;
        if (mine) waiting_ = false;
        if (taken.image) {
            NodusTensorDesc d{};
            if (mine && nodus_tensor_describe(taken.image, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 3 && d.shape[2] == 3 &&
                d.shape[0] <= photo_largest && d.shape[1] <= photo_largest) {
                Picture p{int(d.shape[1]), int(d.shape[0]), std::vector<std::uint8_t>(std::size_t(d.shape[0] * d.shape[1] * 3)),
                          std::string(what_.title.data()) + (what_.side[0] ? ", " + std::string(what_.side.data()) : "")};
                if (nodus_tensor_read(taken.image, 0, p.rgb.data(), p.rgb.size()) == std::int64_t(p.rgb.size())) {
                    picture_ = std::move(p);
                    drop_print();
                    print_ = what_;
                    print_.image = taken.image;
                }
            }
            if (print_.image != taken.image) nodus_tensor_destroy(taken.image);
        }
        if (!mine) return;
        if (!shooting_) { say("Set up"); return; }
        if (!taken.image) { series_ = false; say("The renderer could not take the picture"); return; }
        ++shot_;
        say("Picture taken, " + std::to_string(picture_.width) + " x " + std::to_string(picture_.height));
        // The next of a series is set up once this one has left for the album.
        print_next_ = series_;
    }

    std::uint64_t draw() const {
        static constexpr PixelColor back{8, 14, 18}, rule{40, 70, 80}, dim{120, 150, 160}, bright{225, 245, 240}, lit{90, 230, 140}, warm{255, 190, 70};
        PixelCanvas c(kScreenWidth, kScreenHeight);
        c.clear(back);
        const auto fit = [](const std::string& text, float wide, float scale) {
            std::string out = text;
            while (out.size() > 1 && PixelCanvas::text_width(out) * scale > wide) out.pop_back();
            return out;
        };
        c.text(24, 18, "PHOTO DESK", 3.f, warm);
        c.box(20, 52, kScreenWidth - 40, 2, rule);
        if (!s_.subjects.empty()) {
            const auto& who = subject();
            c.text(24, 68, fit(who.title + ", " + who.side, 900, 4.f), 4.f, bright);
            c.text(24, 112, fit(who.name, 900, 2.f), 2.f, dim);
            c.text(24, 142, number(200. * who.half[0], 0) + " x " + number(200. * who.half[1], 0) + " cm" + (set_.empty() ? "" : "     " + set_), 2.f, lit);
            c.text(700, 142, std::to_string(chosen_ + 1) + " of " + std::to_string(s_.subjects.size()), 2.f, dim);
            // The machines that follow in the list.
            for (int i = 1; i <= 12; ++i) {
                const auto& other = s_.subjects[(chosen_ + std::size_t(i)) % s_.subjects.size()];
                c.text(24, 186.f + 28.f * float(i - 1), fit(other.title + ", " + other.side, 360, 2.f), 2.f, dim);
            }
        }
        // The last picture, whole, each of its pixels on the screen the mean of those it covers.
        if (picture_.width) {
            const double x0 = 420., y0 = 184., wide = 516., tall = 340., k = std::min(wide / picture_.width, tall / picture_.height);
            const int w = std::max(1, int(picture_.width * k)), h = std::max(1, int(picture_.height * k));
            const int left = int(x0 + .5 * (wide - w)), top = int(y0 + .5 * (tall - h));
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                const int a = x * picture_.width / w, b = std::max(a + 1, (x + 1) * picture_.width / w);
                const int e = y * picture_.height / h, f = std::max(e + 1, (y + 1) * picture_.height / h);
                std::array<std::uint64_t, 3> sum{};
                for (int j = e; j < f; ++j) for (int i = a; i < b; ++i)
                    for (int n = 0; n < 3; ++n) sum[std::size_t(n)] += picture_.rgb[(std::size_t(j) * std::size_t(picture_.width) + std::size_t(i)) * 3 + std::size_t(n)];
                const auto count = std::uint64_t(b - a) * std::uint64_t(f - e);
                c.plot(left + x, top + y, {std::uint8_t(sum[0] / count), std::uint8_t(sum[1] / count), std::uint8_t(sum[2] / count)});
            }
            c.text(424, 530, fit(picture_.title, 510, 2.f), 2.f, dim);
        }
        c.box(20, 552, kScreenWidth - 40, 2, rule);
        c.text(24, 564, fit(status_, 900, 3.f), 3.f, waiting_ ? warm : lit);
        return c.frame();
    }

    struct Picture { int width{}, height{}; std::vector<std::uint8_t> rgb; std::string title; };
    PhotoDeskSettings s_;
    std::size_t chosen_{}, end_{};
    std::map<int, Pose> stands_;                // where each unit was last sent
    std::optional<PlayerPhotoPose> player_pose_;
    ActorHands hands_;
    PlayerCameraMenu menu_;
    std::optional<PlayerCameraMenu> sent_menu_;
    std::deque<WalkEdit> moves_;
    std::vector<double> camera_, order_;        // to be sent, when not empty; a newer one takes its place
    std::uint64_t ticket_{}, screen_{};
    bool waiting_{}, shooting_{}, series_{}, print_next_{}, stale_{true};
    PhotoPrint what_, print_;                   // the picture being taken, and the one waiting to leave
    int shot_{}, refused_{};
    std::string status_{"Ready"}, set_;
    Picture picture_;
};

}  // namespace

ITool* make_photo_desk() { return new PhotoDesk(); }

}  // namespace studio::machines
