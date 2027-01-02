// The Bright Studio's photo desk (photo_desk.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "photo_desk.h"
#include "terminal.h"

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
constexpr int kListLeft = 24, kListTop = 186, kListWidth = 360, kListPitch = 28, kListRows = 12;
constexpr double kMargin = .06;          // of the face, around it in the picture
constexpr double kFaceDensity = 8000.;  // pixels a metre for a control-face photograph
constexpr double kFaceLongest = 8192.; // assembled from sensor tiles
constexpr double kLongest = 4096.;     // ordinary handheld exposure
constexpr auto kAsBuilt = PhotoSet::kAsBuilt;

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
        last_terminal_ = {};
        sent_menu_.reset();
        picture_ = {};
        lanes_.assign(s_.cameras.size(), {});
        eye_ = s_.eye;
        direction_ = s_.direction;
        say(s_.subjects.empty() ? "The house lists no machine to photograph" : "Ready");
        return true;
    }
    int32_t row_port_count() const override { return 12 + 2 * int(s_.cameras.size()); }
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
        case 6: return {ToolPortKind::Return, 1.f, .95f, "print", sizeof(PhotoPrint)};
        }
        if (pin == row_port_count()-1) return {ToolPortKind::Argument, 0.f, .98f, "terminal", sizeof(TerminalDelivery)};
        if (pin < 0 || pin >= row_port_count()) return {};
        static const char* orders[]{"camera order 0", "camera order 1", "camera order 2", "camera order 3",
                                    "camera order 4", "camera order 5", "camera order 6", "camera order 7"};
        static const char* photos[]{"camera photo 0", "camera photo 1", "camera photo 2", "camera photo 3",
                                    "camera photo 4", "camera photo 5", "camera photo 6", "camera photo 7"};
        const float at = float(pin) / float(row_port_count());
        if ((pin - 11) % 2) return {ToolPortKind::Argument, 0.f, at, photos[(pin - 11) / 2], sizeof(PhotoTaken)};
        return {ToolPortKind::Return, 1.f, at, orders[(pin - 11) / 2], 8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoTaken taken{}; ports.consume(ports.host, 4, &taken, sizeof(taken), &used);)
            if (used == sizeof(taken)) receive(taken);
        for (std::size_t k = 0; k < lanes_.size(); ++k)
            for (PhotoTaken taken{}; ports.consume(ports.host, 12 + 2 * int(k), &taken, sizeof(taken), &used);)
                if (used == sizeof(taken)) receive_from(k, taken);
        for (PlayerPhotoPose pose{}; ports.consume(ports.host, 7, &pose, sizeof(pose), &used);)
            if (used == sizeof(pose) && pose.vertical_fov > 0. && pose.vertical_fov < 180. &&
                pose.aspect >= .125 && pose.aspect <= 8. &&
                std::ranges::all_of(pose.eye, [](double v) { return std::isfinite(v); }) &&
                std::abs(std::hypot(pose.direction[0], pose.direction[1], pose.direction[2]) - 1.) < .001)
                player_pose_ = pose;
        for (ActorHand hand{}; ports.consume(ports.host, 8, &hand, sizeof(hand), &used);)
            if (used == sizeof(hand)) hands_.hear(hand);
        if (!holding_camera()) menu_.open = false;
        for (TerminalDelivery d{}; ports.consume(ports.host,row_port_count()-1,&d,sizeof(d),&used);) {
            if (used!=sizeof(d)) continue;
            d.action.back()=0;
            terminal_input(d);
        }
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
        for (std::size_t k = 0; k < lanes_.size(); ++k)
            if (s_.cameras[k].carried && !lanes_[k].jobs.empty()) menu_.busy = true;
        if (menu_ != sent_menu_ && ports.connected && ports.connected(ports.host, 10) &&
            ports.can_publish(ports.host, 10, 1) && ports.publish(ports.host, 10, &menu_, sizeof(menu_)))
            sent_menu_ = menu_;
        while (!moves_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &moves_.front(), sizeof(WalkEdit)))
            moves_.pop_front();
        send(ports, 2, camera_);
        // The order goes last: the raster holds it until the stands it names have arrived.
        if (moves_.empty()) {
            send(ports, 3, order_);
            for (std::size_t k = 0; k < lanes_.size(); ++k)
                while (!lanes_[k].orders.empty() && send(ports, 11 + 2 * int(k), lanes_[k].orders.front())) lanes_[k].orders.pop_front();
        }
        if (ports.connected && !ports.connected(ports.host, 6)) drop_prints();
        while (!prints_.empty() && ports.can_publish(ports.host, 6, 1) && ports.publish(ports.host, 6, &prints_.front(), sizeof(PhotoPrint)))
            prints_.pop_front();
        if (print_next_ && prints_.empty()) next_of_series();
        if (ports.connected && !ports.connected(ports.host, 5)) return;
        if (stale_ && !screen_) { screen_ = draw(); stale_ = false; }
        if (screen_ && ports.can_publish(ports.host, 5, 1) && ports.publish(ports.host, 5, &screen_, sizeof(screen_))) screen_ = 0;
    }

private:
    // What a camera with a spool has been asked for: the orders still to be sent to it, and what each ticket is of.
    struct Lane { std::deque<std::vector<double>> orders; std::map<std::uint64_t, PhotoPrint> jobs; };

    void drop_prints() {
        for (const auto& print : prints_) nodus_tensor_destroy(print.image);
        prints_.clear();
    }
    void drop() {
        drop_prints();
        lanes_.assign(lanes_.size(), {});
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

    // The same list is visible through the glass and the terminal. Its rows
    // select individual faces, including the rear of a machine.
    void terminal_input(const TerminalDelivery& d) {
        const auto& e=d.event;
        const auto pressed=[&](int code) {
            const auto bit=std::uint64_t{1}<<(code%64);
            return (e.input.devices.keys[code/64]&bit) &&
                (e.session!=last_terminal_.session || !(last_terminal_.input.devices.keys[code/64]&bit));
        };
        const bool prev=pressed(82), next=pressed(81); // USB up and down
        last_terminal_=e;
        if(!e.session) return;
        if(d.action[0]) { command(d.action.data()); return; }
        if(prev || e.wheel>0.) command("prev");
        else if(next || e.wheel<0.) command("next");
        else if(e.input.mouse_presses[0] && e.x*kScreenWidth>=kListLeft && e.x*kScreenWidth<kListLeft+kListWidth &&
                e.y*kScreenHeight>=kListTop && e.y*kScreenHeight<kListTop+kListRows*kListPitch) {
            const auto by=1+std::size_t((e.y*kScreenHeight-kListTop)/kListPitch);
            if(by<s_.subjects.size()) {
                series_=false;
                chosen_=(chosen_+by)%s_.subjects.size();
                say("Chosen");
            }
        }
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
        if (word == "every") { shoot_every(); return; }
        if (word == "camera-menu") {
            if (holding_camera()) menu_.open = !menu_.open;
            return;
        }
        if (word == "camera-renderer" || word == "camera-phong" || word == "camera-spectral") {
            if (word == "camera-renderer" && !(menu_.open && holding_camera())) return;
            menu_.studio_phong = word == "camera-renderer" ? !menu_.studio_phong : word == "camera-phong";
            say(menu_.studio_phong ? "Studio Phong" : "Spectral camera");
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

    // A picture of the whole house from `pose`, with the studio's units where they now stand.
    PhotoOrder view_order(const PlayerPhotoPose& pose, int quality) {
        PhotoOrder order;
        order.studio_phong = menu_.studio_phong != 0;
        order.ticket = ++ticket_;
        order.eye = pose.eye;
        order.direction = pose.direction;
        // At the poles world Y is along the optical axis. Keep +X to the right
        // of the sensor, as when the camera pitches down from looking along -Z.
        if (order.studio_phong && pose.direction[0] == 0. && pose.direction[2] == 0.)
            order.up = {0., 0., std::copysign(1., pose.direction[1])};
        order.vertical_fov = pose.vertical_fov;
        const double longest = order.studio_phong ? (menu_.quality == 2 ? 1024. : 768.) : kLongest;
        order.width = int(std::lround(longest * std::min(1., pose.aspect)));
        order.height = int(std::lround(longest * std::min(1., 1. / pose.aspect)));
        order.player_view = true;
        order.job = RenderJob::player_camera;
        order.player_quality = quality;
        order.subject = kAsBuilt;
        for (const auto& [unit, matrix] : stands_) if (matrix != kAsBuilt) order.stands.emplace_back(unit, matrix);
        return order;
    }
    // One more picture for camera k's spool.
    void spool(std::size_t k, const PlayerPhotoPose& pose, int quality) {
        const auto order = view_order(pose, quality);
        PhotoPrint job{};
        const auto name = [](auto& to, const std::string& from) { std::ranges::copy_n(from.begin(), std::ptrdiff_t(std::min(from.size(), to.size() - 1)), to.begin()); };
        name(job.name, s_.cameras[k].name);
        name(job.title, s_.cameras[k].name);
        name(job.side, std::to_string(order.ticket));       // the album keeps each of a camera's pictures
        job.middle = pose.eye;
        lanes_[k].jobs.emplace(order.ticket, job);
        lanes_[k].orders.push_back(encode_photo_order(order));
    }
    std::size_t spooled() const {
        std::size_t count = 0;
        for (const auto& lane : lanes_) count += lane.jobs.size();
        return count;
    }
    void shoot_every() {
        const double wide = s_.lens[2], tall = s_.lens[3], shortest = s_.lens[0];
        if (!(wide > 0. && tall > 0. && shortest > 0.)) { say("The studio lens is not declared"); return; }
        std::size_t asked = 0;
        for (std::size_t k = 0; k < s_.cameras.size(); ++k) {
            const auto& c = s_.cameras[k];
            if (c.carried) continue;
            const bool studio = c.head == s_.head;          // this one moves with its stand
            spool(k, {studio ? eye_ : c.eye, studio ? direction_ : c.direction,
                      2. * std::atan(.5 * tall / shortest) / studio_set::degrees, wide / tall}, 0);
            ++asked;
        }
        say(asked ? std::to_string(spooled()) + " pictures in the cameras" : "No placed camera has a spool");
    }
    void receive_from(std::size_t k, const PhotoTaken& taken) {
        const auto job = lanes_[k].jobs.find(taken.ticket);
        if (job == lanes_[k].jobs.end()) {
            if (taken.image) nodus_tensor_destroy(taken.image);
            return;
        }
        const auto what = job->second;
        lanes_[k].jobs.erase(job);
        const bool shown = keep(what, taken.image);
        say(s_.cameras[k].name + (shown ? ": picture taken, " : ": no picture, ") + std::to_string(spooled()) + " waiting");
    }

    void shoot_here(const PlayerPhotoPose& pose, int quality = 0) {
        for (std::size_t k = 0; k < s_.cameras.size(); ++k)
            if (s_.cameras[k].carried) {
                spool(k, pose, quality);
                say(std::to_string(lanes_[k].jobs.size()) + " in the player camera");
                return;
            }
        if (waiting_) { say("Exposure already in progress"); return; }
        const auto order = view_order(pose, quality);
        set_ticket_ = order.ticket;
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

    // Sends every unit its place; one that is there already is sent nothing.
    void send_stands(const std::map<int, Pose>& before) {
        for (const auto& [pose, matrix] : stands_)
            if (const auto was = before.find(pose); was == before.end() || was->second != matrix)
                moves_.push_back(WalkEdit{WalkEdit::pose, pose, 0, matrix});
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
        const auto* fill = forward_fill ? PhotoSet{s_, stands_}.unit("fill_head") : nullptr;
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
        PhotoSet{s_, stands_}.arrange(room, set, fill ? &fill_place : nullptr, floor_shot);
        send_stands(before);
        camera_ = {set.camera.at[0], set.camera.at[1], set.camera.at[2], 0., 0., -1., double(s_.head)};
        eye_ = set.camera.at;
        direction_ = {0., 0., -1.};

        PhotoOrder order;
        order.studio_phong = menu_.studio_phong != 0;
        order.ticket = set_ticket_ = ++ticket_;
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
        eye_ = s_.eye;
        direction_ = s_.direction;
        PhotoOrder order;
        order.studio_phong = menu_.studio_phong != 0;
        order.ticket = set_ticket_ = ++ticket_;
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
    // Shows a finished picture and sends it to the album, which then owns it. False, and the picture gone, when it is not one.
    bool keep(const PhotoPrint& what, std::uint64_t image) {
        if (!image) return false;
        NodusTensorDesc d{};
        if (nodus_tensor_describe(image, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 3 && d.shape[2] == 3 &&
            d.shape[0] <= photo_largest && d.shape[1] <= photo_largest) {
            Picture p{int(d.shape[1]), int(d.shape[0]), std::vector<std::uint8_t>(std::size_t(d.shape[0] * d.shape[1] * 3)),
                      std::string(what.title.data()) + (what.side[0] ? ", " + std::string(what.side.data()) : "")};
            if (nodus_tensor_read(image, 0, p.rgb.data(), p.rgb.size()) == std::int64_t(p.rgb.size())) {
                picture_ = std::move(p);
                prints_.push_back(what);
                prints_.back().image = image;
                return true;
            }
        }
        nodus_tensor_destroy(image);
        return false;
    }
    void receive(const PhotoTaken& taken) {
        const bool mine = waiting_ && taken.ticket == set_ticket_;
        if (!mine) {
            if (taken.image) nodus_tensor_destroy(taken.image);
            return;
        }
        waiting_ = false;
        keep(what_, taken.image);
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
            for (int i = 1; i <= kListRows && std::size_t(i) < s_.subjects.size(); ++i) {
                const auto& other = s_.subjects[(chosen_ + std::size_t(i)) % s_.subjects.size()];
                c.text(kListLeft, kListTop + kListPitch * float(i - 1), fit(other.title + ", " + other.side, kListWidth, 2.f), 2.f, dim);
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
    TerminalInput last_terminal_{};
    std::optional<PlayerCameraMenu> sent_menu_;
    std::deque<WalkEdit> moves_;
    std::vector<double> camera_, order_;        // to be sent, when not empty; a newer one takes its place
    std::vector<Lane> lanes_;                   // the cameras with spools, as in the settings
    std::array<double, 3> eye_{}, direction_{}; // where the studio camera was last sent
    std::uint64_t ticket_{}, screen_{};
    std::uint64_t set_ticket_{};                // the order the studio camera was last given
    bool waiting_{}, shooting_{}, series_{}, print_next_{}, stale_{true};
    PhotoPrint what_;                           // the picture being taken
    std::deque<PhotoPrint> prints_;             // those waiting to leave
    int shot_{}, refused_{};
    std::string status_{"Ready"}, set_;
    Picture picture_;
};

}  // namespace

ITool* make_photo_desk() { return new PhotoDesk(); }

}  // namespace studio::machines
