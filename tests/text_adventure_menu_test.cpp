#ifdef NDEBUG
#undef NDEBUG
#endif
#include "text_adventure_menu.h"
#include "fused_rows.h"
#include "house_row_test_ports.h"
#include "house/object_store.h"
#include "house/inventory.h"
#include "house/pose_change.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cassert>
#include <iostream>

extern "C" ITool* NODUS_PLUGIN_FACTORY_NAME();

using namespace nodus::oop;
using namespace studio::machines;
using house_test::Ports;

static const std::string tree = R"({"id":"bench","label":"Bench","children":[
    {"id":"scope","label":"Scope","children":[{"label":"Read value","action":"meter.read","permission":"object"}]},
    {"label":"Power","action":"mains.toggle","permission":"rack"}]})";

static PlayerTextOrder request(const PlayerJourneySeat& seat, std::uint64_t ticket, std::string_view text) {
    PlayerTextOrder packet{seat};
    packet.order.ticket = ticket;
    text.copy(packet.order.command.data(), packet.order.command.size()-1);
    return packet;
}

static void validate_tree(const PlayerJourneySeat& seat) {
    TextMenus menus;
    assert(menus.submit(tree));
    assert(!menus.submit(std::string(TextMenus::max_bytes+1, 'x')));
    assert(!menus.submit(R"({"id":"safe","label":"Fake","children":[{"label":"Pay","action":"pay"}]})"));
    assert(!menus.submit(R"({"id":"bench","label":"Bad","children":[]})"));
    assert(!menus.submit(R"({"id":"bench","label":"Bad","children":[{"label":"A","action":"x","children":[]}]})"));
    assert(!menus.submit(R"({"id":"bench","label":"Bad","children":[{"label":"A","action":"x"},{"label":"a","action":"y"}]})"));
    assert(!menus.submit(R"({"id":"bench","label":"Bad","children":[{"label":"A","action":"buy 2 plate"}]})"));
    auto nested = std::string(R"({"label":"End","action":"x"})");
    for (int i=0; i<10; ++i) nested = "{\"id\":\"m"+std::to_string(i)+"\",\"label\":\"More\",\"children\":["+nested+"]}";
    assert(!menus.submit(nested));
    auto command = [&](const std::string& text) { return menus.navigate({1,0,true}, request(seat, 1, text), text, true); };
    assert(command("menu bench").text.find("Scope") != std::string::npos);
    assert(command("1").text.find("Read value") != std::string::npos);
    for (auto bad : {"meter.read","1.1","0","40","1.","..1","1.9999999999999999999999","-1"})
        assert(command(bad).kind==TextMenus::Kind::display);
    assert(command("back").text.find("Scope") != std::string::npos);
    auto action = command("1.1");
    assert(action.kind == TextMenus::Kind::object && std::string_view(action.event.action.data())=="meter.read");
    auto relog = seat;
    ++relog.session;
    assert(menus.navigate({1,0,true}, request(relog,2,"1"), "1", true).kind==TextMenus::Kind::world);
    assert(command("menu 1.1").kind == TextMenus::Kind::display);
    assert(menus.submit(R"({"id":"bench","label":"Bench","children":[{"label":"Other","action":"different"}]})"));
    assert(command("1").kind == TextMenus::Kind::world);
}

// Exercise the real directory, including its per-class announcement cable.
// ObjectInstanceQuery is plain bytes even though it too occupies eight bytes.
struct LibraryPorts : Ports {
    bool query=true, reply=true, poses=true, changes=true;
    LibraryPorts() {
        access.connected=[](void* host,int pin)->int32_t {
            const auto& p=*static_cast<LibraryPorts*>(static_cast<Ports*>(host));
            return pin==26 ? p.query : pin!=1;
        };
        access.carries=[](void* host,int pin,int output)->int32_t {
            const auto& p=*static_cast<LibraryPorts*>(static_cast<Ports*>(host));
            return !output && ((pin==4 && p.changes) || (pin==24 && p.poses) || (pin==27 && p.reply) ||
                                pin==7 || pin==11 || pin==21);
        };
    }
};

static nodus::TableClass parsed(const char* schema) {
    nodus::TableClass result;
    std::string error;
    assert(nodus::parse_table_class(schema,&result,&error));
    return result;
}

struct Library {
    nodus::TableObject placed{parsed("nodus.table-class.v1\nclass Parts\nfield grip int32 2\n")};
    nodus::TableObject directory{parsed("nodus.table-class.v1\nclass Objects\nfield class int32 2\nfield column int32 2\n")};
    std::unique_ptr<ITool> parts{make_object_class_row()}, store{make_object_store_row()};
    Ports announcements;
    LibraryPorts wires;
    Library() {
        static_cast<std::int32_t*>(placed.field("grip"))[1]=1;
        static_cast<std::int32_t*>(directory.field("column"))[1]=1;
        const auto& cls=placed.table_class();
        const ObjectClassSettings first{0,cls.bytes,{{"grip",2,4,cls.fields.front().offset}}};
        const ObjectStoreSettings settings{1,{first}};
        MemoryOutputArchive a,b;
        assert(first.serialize(a) && settings.serialize(b));
        MemoryInputArchive left(a.bytes),right(b.bytes);
        assert(parts->deserialize(left) && store->deserialize(right));
        announcements.available[1]=wires.available[3]=true;
    }
    void announce() {
        auto access=nodus::table_object_access(&placed);
        announcements.run(*parts,&access);
        wires.send(4,announcements.take<std::uint64_t>(1));
    }
    std::uint64_t answer(ObjectInstanceQuery request) {
        auto access=nodus::table_object_access(&directory);
        wires.send(2,request);
        wires.run(*store,&access);
        return wires.take<std::uint64_t>(3);
    }
};

static void exercise(bool fused, bool fitted=false, bool library=false) {
    // Obtain the actual admission tensor from HouseMap with the same ordinary
    // table fields as the installed map. No graph or timing loop is involved.
    HouseMapSettings settings{0,4,64};
    settings.keyed_live_actors = true;
    settings.player_journeys = library;
    settings.keyed_spawn_room = 0;
    settings.keyed_spawn_eye = {0.,1.65,0.};
    settings.keyed_spawn_direction = {0.,0.,1.};
    settings.seat_limits = HouseMapSettings::SeatLimits{1,2};
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    MemoryInputArchive input(saved.bytes);
    std::unique_ptr<ITool> map(make_house_map());
    assert(map->deserialize(input));
    std::string schema = "nodus.table-class.v1\nclass HouseMap\n";
    for (auto name : {"at","revision","step_pending","occupant_count","occupant_selected","occupant_seek",
                      "monitor_floor","monitor_floors","monitor_zoom","monitor_pan_x","monitor_pan_y",
                      "monitor_follow","panel_command","panel_value","panel_result"})
        schema += "field " + std::string(name) + " int64 1\n";
    schema += "field occupant_room int64 4\nfield occupant_flags int64 4\n"
              "field occupant_identity int64 256\nfield occupant_feet float64 12\n";
    nodus::TableClass layout;
    std::string error;
    assert(nodus::parse_table_class(schema, &layout, &error));
    nodus::TableObject registry(layout);
    *static_cast<std::int64_t*>(registry.field("occupant_count")) = 1;
    std::ranges::copy(std::string_view("Player"),static_cast<std::int64_t*>(registry.field("occupant_identity")));
    auto source = nodus::table_object_access(&registry);
    Ports host;
    const auto edits=map->row_port_count()-(library?6:4);
    host.available[edits] = true;
    const int network = map_console::pins+9;
    host.available[network] = true;
    const auto enter = [&](const char* name, std::uint64_t session, MapLiveMode::SeatKind kind) {
        MapLiveMode mode{};
        std::strcpy(mode.identity.data(),name);
        mode.session=session;
        mode.seat_kind=kind;
        host.send(map_console::pins+10,map_mode_event(MapPlaybackEvent::live_enter,mode));
        host.run(*map,&source);
        return PlayerJourneySeat{mode.identity,session};
    };
    const auto a=enter("web-guest-one",0xfedcba9876543210ull,MapLiveMode::public_guest);
    const auto b=enter("web-member-two",0x8123456789abcdefull,MapLiveMode::authenticated);
    validate_tree(a);
    LibraryPorts ports;
    ports.available[10]=ports.available[15]=ports.available[22]=true;
    assert(*static_cast<std::int64_t*>(registry.field("occupant_count"))==3);
    assert(!host.outputs[network].empty());
    while (!host.outputs[network].empty()) {
        const auto h=host.take<std::uint64_t>(network);
        NodusTensorDesc shape{};
        assert(nodus_tensor_describe(h,&shape)==NODUS_OK);
        std::vector<double> state(shape.element_count);
        assert(nodus_tensor_read(h,0,state.data(),shape.total_bytes)==std::int64_t(shape.total_bytes));
        if (host.outputs[network].empty()) {
            assert(admitted_text_slot(state,4,1,a)->guest);
            assert(!admitted_text_slot(state,4,1,b)->guest);
        }
        ports.send(11,h);
    }
    auto binding = player_text_adventure_binding(4,2,fitted,library ? tree.size() : 0);
    nodus::TableObject table(binding.table_class());
    *static_cast<std::uint32_t*>(table.field("room_count"))=1;
    auto* labels=static_cast<char*>(table.field("item_labels"));
    std::strcpy(labels,"Room editor");
    std::strcpy(labels+text_adventure_label_bytes,"Placement tool");
    auto* access=static_cast<std::uint8_t*>(table.field("item_access"));
    access[0]=std::uint8_t(ControlPermission::object);
    access[1]=std::uint8_t(ControlPermission::rack);
    if (library) {
        std::memcpy(table.field("machine_interfaces"),tree.data(),tree.size());
        *static_cast<std::uint32_t*>(table.field("instance_count"))=2;
        static_cast<std::int32_t*>(table.field("item_instance"))[1]=1;
        auto* poses=static_cast<std::int32_t*>(table.field("item_pose"));
        poses[0]=1; poses[1]=4;
        std::strcpy(labels+text_adventure_label_bytes,"Top left bolt");
        std::strcpy(static_cast<char*>(table.field("item_identities")),"Service cabinet/Room editor/room-tool.grip");
        std::strcpy(static_cast<char*>(table.field("item_identities"))+128,"Service cabinet/map-service-cabinet.front_bolt_top_left");
        std::strcpy(static_cast<char*>(table.field("service_words"))+text_adventure_command_bytes,
                    "remove\tloosen\nservice_install_words\ttighten\n");
        ports.available[26]=true;
    }
    if (fitted) {
        TextAdventureRoom room{};
        std::strcpy(room.label.data(),"Plane");
        std::strcpy(room.objects.data(),"Service cabinet");
        std::strcpy(room.objects.data()+text_adventure_label_bytes,"Safe");
        room.object_count=2;
        std::memcpy(table.field("rooms"),&room,sizeof(room));
        std::strcpy(static_cast<char*>(table.field("object_details")),
            "Plane\tService cabinet\tmachine\tSafe\nPlane\tSafe\tfront panel\tACME Safe\n");
        auto* targets=static_cast<std::int32_t*>(table.field("object_targets"));
        targets[0]=targets[1]=3;
        ports.available[12]=true;
    }
    auto target=nodus::table_object_access(&table);
    std::unique_ptr<ITool> terminal(NODUS_PLUGIN_FACTORY_NAME());
    // Run the very same port suite a second time with the real fuse keeper's
    // Held object and a lent table, as happens to a narrator already in play.
    using namespace nodus::fused;
    std::vector<Field> fields;
    const auto& cls = table.table_class();
    for (auto& f : cls.fields)
        fields.push_back({f.name.c_str(),f.storage.c_str(),f.count,f.itemsize,f.offset});
    const Object object{cls.identity.c_str(),fields.data(),int(fields.size()),cls.bytes};
    const Row row{NODUS_PLUGIN_FACTORY_NAME, [](ITool* tool) {delete tool;}};
    const Step step{0,Do::Run,0};
    std::vector<Pin> pins;
    std::vector<ToolRowPort> contacts;
    std::vector<Cable> cables;
    const int n = terminal->row_port_count();
    for (int i=0; i<n; ++i) {
        auto pin = terminal->row_port(i);
        pins.push_back({0,i,i,pin.kind==ToolPortKind::Return});
        contacts.push_back(pin);
        cables.push_back({i,pin.token_bytes,32,i==7 || i==11 || i==21 || i==24 || i==27});
    }
    const Plan plan{"test.text","Narrator",&row,1,cables.data(),n,&step,1,pins.data(),n,contacts.data(),n,1,&object};
    FusedRow group(plan);
    if (fused) {
        group.initialize({});
        group.lend_object(0,table.data());
        std::unique_ptr<ITool,std::function<void(ITool*)>> member(terminal.release(),row.end);
        group.exchange(0,member);
    }
    const std::uint64_t length=tree.size();
    const auto handle=nodus_tensor_create(NODUS_DTYPE_U8,1,&length);
    assert(handle && nodus_tensor_write(handle,0,tree.data(),length)==std::int64_t(length));
    ports.send(21,handle);
    ports.send(17,std::int32_t{1});
    auto run = [&] { if (fused) ports.run(group); else ports.run(*terminal,&target); };
    ports.available[19]=true;
    MapLiveMode incoming{};
    incoming.identity=a.identity;
    incoming.session=a.session;
    incoming.seat_kind=MapLiveMode::public_guest;
    for (auto kind : {MapPlaybackEvent::live_enter,MapPlaybackEvent::live_leave}) {
        const auto sent=map_mode_event(kind,incoming);
        ports.send(18,sent);
        run();
        const auto received=ports.take<MapPlaybackEvent>(19);
        assert(!std::memcmp(&sent,&received,sizeof(sent)));
    }
    std::uint64_t ticket{};
    const auto submit = [&](const auto& seat, const std::string& text) {
        auto order=request(seat,++ticket,text);
        ports.send(9,order); run();
        return order;
    };
    const auto read = [&](const auto& seat, std::string_view expected) {
        auto packet=ports.take<PlayerTextReply>(10);
        assert(packet.seat==seat && packet.reply.ticket==ticket);
        if (std::string_view(packet.reply.paragraph.data()).find(expected)==std::string_view::npos) {
            std::cerr << "Ticket " << ticket << ", expected " << expected << ", got " << packet.reply.paragraph.data() << '\n';
            std::abort();
        }
        assert(packet.reply.paragraph.back()==0);
    };
    const auto guest_safe = [&](const std::string& line) {
        const auto sent=submit(a,line);
        const auto actual=ports.take<PlayerTextOrder>(15);
        assert(!std::memcmp(&actual,&sent,sizeof(sent)));
        PlayerTextReply reply{a,{ticket}};
        std::strcpy(reply.reply.paragraph.data(),"Fun Bucks");
        ports.send(16,reply); run(); read(a,"Fun Bucks");
    };
    if (library) {
        namespace script = narrator_script;
        Library objects;
        const auto begin=[&](const auto& seat,const char* words) {
            submit(seat,words);
            assert(ports.outputs[10].empty() && ports.outputs[19].empty());
            const auto q=ports.take<ObjectInstanceQuery>(26);
            assert(q.ticket);
            return q;
        };
        const auto answer=[&](ObjectInstanceQuery q) {
            ports.send(27,objects.answer(q));
            run();
        };
        const auto ask=[&](const auto& seat,const char* words) { answer(begin(seat,words)); };
        const auto pose=[&](std::vector<PoseChange> changes) {
            const auto h=pose_changes_tensor(std::move(changes));
            assert(h);
            ports.send(24,h);
        };
        // Do not infer directory membership from the narrator's saved labels.
        ask(a,"look"); read(a,script::registry_missing);
        objects.announce();
        const auto wanted=begin(a,"look");
        answer({wanted.ticket+1});
        assert(ports.outputs[10].empty());
        answer(wanted); read(a,"Service cabinet");
        if (!fused) {
            ports.query=false;
            submit(a,"look"); read(a,script::registry_missing);
            assert(ports.outputs[26].empty());
            ports.query=true;
            const auto delayed=begin(b,"loosen top left bolt");
            ports.reply=false;
            run(); read(b,script::registry_missing);
            ports.reply=true;
            ports.send(27,objects.answer(delayed));
        }
        // A broken class feed withdraws the register, even after a good read.
        objects.wires.changes=false;
        ask(a,"look"); read(a,script::registry_missing);
        objects.wires.changes=true;
        ask(a,"look"); read(a,script::registry_missing);
        for (const std::uint64_t ordinal : {0,1}) {
            objects.announcements.send(0,ObjectOrder{0,1,0,0,ordinal});
            objects.announce();
            // An updated column alone cannot revalidate the unseen first one.
            ask(a,"look"); read(a,script::registry_missing);
        }
        objects.announcements.send(0,ObjectOrder{0,0,0,0,0});
        objects.announce();
        ask(a,"look"); read(a,"Service cabinet");
        objects.announcements.send(0,ObjectOrder{0,1,0,0,0});
        objects.announce();
        ask(a,"look"); read(a,script::registry_missing);
        objects.announcements.send(0,ObjectOrder{0,1,0,0,1});
        objects.announce();
        ask(b,"loosen Top left bolt"); read(b,script::awaiting);
        pose({});
        ask(a,"examine Top left bolt"); read(a,"loosen Top left bolt");
        ask(a,"loosen Top left bolt"); read(a,rack_refusal);
        ask(a,"take Top left bolt"); read(a,rack_refusal);
        assert(ports.outputs[19].empty() && ports.outputs[12].empty());
        ask(b,"tighten Top left bolt"); read(b,script::wrong_pose);
        pose({{4,pose_replace,pose_hidden()}});
        ask(b,"examine Top left bolt"); read(b,"tighten Top left bolt");
        ask(b,"loosen Top left bolt"); read(b,script::wrong_pose);
        if (!fused) {
            const auto before_loss=begin(b,"tighten Top left bolt");
            ports.poses=false;
            // A queued sample from before disconnection has no live owner.
            pose({{4,pose_replace,pose_hidden()}});
            answer(before_loss);
            assert(ports.outputs[19].empty());
            read(b,script::awaiting);
            ports.poses=true;
            ask(b,"tighten Top left bolt"); read(b,script::awaiting);
        }
        pose({});
        // The Map sees a request to use a particular part, never an aim ray.
        // It supplies the actor from the real admitted identity and session.
        for (const auto& seat : {a,b}) {
            const auto e=host.take<WalkEdit>(edits);
            assert(e.kind==WalkEdit::keyed_seat && keyed_edit_value<KeyedActorSeat>(e).identity==seat.identity);
        }
        const auto through_map=[&](const MapPlaybackEvent& event) {
            host.send(map_console::pins+10,event);
            host.run(*map,&source);
        };
        ask(b,"loosen the top left bolt");
        assert(ports.outputs[10].empty());
        const auto use=ports.take<MapPlaybackEvent>(19);
        assert(use.kind==MapPlaybackEvent::player_service);
        const auto action=map_service(use);
        assert(action.seat==b && action.target==1 && action.ticket);
        auto stale=b; ++stale.session;
        through_map(map_service_event({a,action.ticket,action.target}));
        through_map(map_service_event({stale,action.ticket,action.target}));
        assert(host.outputs[edits].empty());
        through_map(use);
        const auto edit=host.take<WalkEdit>(edits);
        assert(edit.kind==WalkEdit::keyed_service);
        const auto act=keyed_edit_value<KeyedActorService>(edit);
        assert(act.identity==b.identity && act.session==b.session && act.actor.slot==2 && !act.actor.guest);
        assert(act.ticket==action.ticket && act.target==action.target);
        ports.send(25,InventoryReceipt{action.ticket+1,1}); run();
        assert(ports.outputs[10].empty() && ports.outputs[19].empty());
        ports.send(25,InventoryReceipt{action.ticket,-1}); run();
        read(b,script::service_result(-1,"Top left bolt"));
        ask(stale,"loosen top left bolt"); read(stale,"no active seat");
        assert(ports.outputs[19].empty());
        while (!host.outputs[network].empty()) nodus_tensor_destroy(host.take<std::uint64_t>(network));
        if (fused) group.shutdown();
        std::cout << (fused?"Fused":"Native") << " narrator passed actual directory, disconnect, pose, guest denial, player control and receipt filtering.\n";
        return;
    }
    if (fitted) {
        submit(a,"look around"); read(a,"Service cabinet");
        submit(a,"help"); read(a,"examine");
        submit(a,"inspect the cabinet"); read(a,"Safe");
        submit(a,"examine Room editor"); read(a,"Room editor");
        submit(a,"pick up the cabinet"); read(a,"fixed in place");
        submit(a,"open the cabinet"); read(a,"menu");
        submit(a,"use Safe"); read(a,rack_refusal);
        submit(a,"use Room editor"); read(a,"take Room editor");
        submit(a,"menu"); read(a,"2. Service cabinet");
        submit(a,"Player"); read(a,"Walk to");
        submit(a,"Walk to"); read(a,"Service cabinet");
        submit(a,"back"); read(a,"What I carry");
        submit(a,"Take"); read(a,"Room editor");
        submit(a,"menu cabinet"); read(a,"Fitted machines");
        submit(a,"3"); read(a,"1. Safe");
        submit(a,"Safe"); read(a,"ACME Safe");
        submit(b,"menu"); read(b,"menu safe");
        submit(a,"menu 2.3.1"); read(a,"ACME Safe");
        guest_safe("menu safe");
        guest_safe("balance");
        assert(ports.outputs[12].empty() && ports.outputs[15].empty() && ports.outputs[19].empty());
        submit(a,fused ? "menu 2.1" : "walk to the cabinet");
        const auto progress=ports.take<PlayerTextReply>(10);
        assert(progress.seat==a && progress.reply.ticket==(ticket | text_adventure_progress));
        assert(std::string_view(progress.reply.paragraph.data()).find("Service cabinet")!=std::string_view::npos);
        const auto trip=ports.take<MapPlayerJourney>(12);
        assert(trip.seat==a && trip.destination.room==0 && trip.destination.object==2);
        assert(ports.outputs[15].empty() && ports.outputs[19].empty());
        if (fused) group.shutdown();
        std::cout << (fused?"Fused":"Native") << " cabinet discovery, inspection, guest restrictions and seated PATHER request passed.\n";
        return;
    }
    submit(a,"menu"); read(a,"2. Bench");
    submit(a,"list vocabulary"); read(a,"Vocabulary");
    assert(ports.outputs[12].empty() && ports.outputs[15].empty() && ports.outputs[22].empty());
    submit(a,"2"); read(a,"1. Scope");
    submit(b,"menu"); read(b,"1. Player");
    submit(b,"1"); read(b,"What I carry");
    submit(a,"Scope"); read(a,"Read value");
    submit(a,"meter.read"); read(a,"No such menu choice");
    assert(ports.outputs[22].empty());
    auto original=submit(a,"Read value");
    auto action=ports.take<TextMenuAction>(22);
    assert(!std::memcmp(&action.original,&original,sizeof(original)));
    assert(std::string_view(action.object.data())=="bench" && std::string_view(action.action.data())=="meter.read");
    TextMenuReceipt receipt{{a,{ticket}},action.object,action.action};
    std::strcpy(receipt.response.reply.paragraph.data(),"Read receipt");
    auto forged=receipt;
    forged.response.seat=b;
    ports.send(23,forged);
    forged=receipt; forged.action[0]='X'; ports.send(23,forged);
    forged=receipt; forged.object[0]='X'; ports.send(23,forged);
    forged=receipt; ++forged.response.reply.ticket; ports.send(23,forged);
    run(); assert(ports.outputs[10].empty());
    ports.send(23,receipt); run(); read(a,"Read receipt");
    submit(b,"back"); read(b,"2. Bench");
    submit(a,"back"); read(a,"2. Power");
    submit(a,"exit"); read(a,"closed");
    submit(a,"go to"); read(a,"does not match a command");
    submit(a,"look closely cabinet"); read(a,"does not match a command");
    submit(a,"take Room editor and go north"); read(a,"does not match a command");
    assert(ports.outputs[12].empty() && ports.outputs[15].empty() && ports.outputs[19].empty() && ports.outputs[22].empty());
    for (auto cmd : {"safe", "MeNu SaFe", "balance", "accounts", "deposit 3", "withdraw 2"})
        guest_safe(cmd);
    for (auto cmd : {"stock", "buy 1 pine", "choose growth",
                     "market", "btc buy 0.001", "menu 2.2", "take Placement tool", "take 3"}) {
        submit(a, cmd); read(a, rack_refusal);
        assert(ports.outputs[15].empty() && ports.outputs[22].empty() && ports.outputs[12].empty());
    }
    submit(a, "menu bench"); read(a,"Power");
    submit(a, "Power"); read(a, rack_refusal);
    submit(a, "take Room editor"); read(a,"Waiting for the inventory board");
    for (auto grant : {ControlPermission::unclassified, ControlPermission::walk}) {
        access[0]=std::uint8_t(grant);
        submit(a,"take Room editor"); read(a,rack_refusal);
        assert(ports.outputs[12].empty());
    }
    access[0]=std::uint8_t(ControlPermission::object);
    submit(b,"menu"); read(b,"menu safe");
    const auto safe = [&](std::string line, bool retain) {
        auto sent=submit(b,line);
        auto actual=ports.take<PlayerTextOrder>(15);
        assert(!std::memcmp(&actual,&sent,sizeof(sent)));
        PlayerTextReply response{b,{ticket}};
        std::strcpy(response.reply.paragraph.data(),"Safe receipt");
        response.reply.paragraph.back()=retain;
        ports.send(16,response); run(); read(b,"Safe receipt");
    };
    safe(" MeNu SaFe ",true);
    submit(a,"menu 2.1"); read(a,"Read value");
    safe("2.3.1",true);
    safe("unmodified prompt data  ",true);
    safe("back",false);
    safe("market",true);
    safe("market  BTC  ",true);
    submit(b,"menu"); read(b,"1. Player");
    safe("btc balance",false);
    safe("choose savings",false);
    safe("safe",true);
    submit(b,"exit"); read(b,"closed");
    safe("market",true);
    submit(b,"inventory"); read(b,"Waiting for the inventory board");
    auto stale=a; stale.session^=1ull<<48;
    submit(stale,"menu 2.1.1"); read(stale,"no active seat");
    assert(ports.outputs[15].empty() && ports.outputs[22].empty());
    if (fused) group.shutdown();
    std::cout << (fused?"Fused":"Native") << " narrator passed enter and leave forwarding, nested menus, two isolated HouseMap seats, action receipts and original Safe packets.\n";
}

int main() {
    exercise(false);
    exercise(true);
    exercise(false,true);
    exercise(true,true);
    exercise(false,true,true);
    exercise(true,true,true);
}
