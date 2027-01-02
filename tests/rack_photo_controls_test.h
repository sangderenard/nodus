// Optional integration fixture for the existing sheet_motion_controls_test.
// --rack <exported map.sdl.txt> <photos directory> reads an actual single-face
// wired rack. No graph, game window, shelf writes or simulated camera.
#include "house/photo_shelf.cpp"
#include "house/work_view.cpp"

namespace {
int rack_photo(const char* scene, const char* album) {
    struct Knob {
        WorkControl face;
        ControlFace control;
        BoardPhotoState state;
        std::string board, field;
        double step{}, value{};
        WorkBox box;
    };
    std::map<std::string,Knob> knobs;
    std::ifstream source(scene);
    assert(source);
    for (std::string line; std::getline(source,line);) {
        std::istringstream in(line);
        std::string verb, board, id, field, kind;
        double step{};
        if (in>>verb && verb=="map_bench_scalar" &&
            in>>std::quoted(board)>>std::quoted(id)>>std::quoted(field)>>step>>kind && kind=="add") {
            auto& k=knobs[id];
            k.board=board; k.field=field; k.step=step;
        }
    }
    assert(!knobs.empty());
    source.clear(); source.seekg(0);
    for (std::string line; std::getline(source,line);) {
        std::istringstream in(line);
        std::string verb, owner, id, field, kind;
        if (!(in>>verb>>std::quoted(owner)>>std::quoted(id)) || !knobs.contains(id)) continue;
        auto& k=knobs.at(id);
        if (verb=="face_control") {
            auto& c=k.face;
            c.machine=owner; c.identity=id;
            std::string chip;
            in>>std::quoted(c.label)>>std::quoted(chip)>>std::quoted(field)>>c.drag;
            for (auto* v : {&c.center,&k.control.right,&k.control.up,&c.normal})
                for (double& x:*v) in>>x;
            in>>c.half[0]>>c.half[1];
            assert(in && c.drag && field==k.field);
        } else if (verb=="map_photo_state") {
            auto& state=k.state;
            in>>std::quoted(field)>>kind>>state.step>>state.keys>>state.visual.key;
            assert(in && kind=="add" && owner==k.board && field==k.field && state.step==k.step);
            assert(field.size()<state.field.size() && id.size()<state.visual.layer.size());
            std::ranges::copy(field,state.field.begin());
            std::ranges::copy(id,state.visual.layer.begin());
            state.kind=BoardPhotoState::add;
        }
    }

    WorkViewSettings settings;
    ControlDeskSettings wiring;
    wiring.local_hand=true;
    BoardPhotoSettings poses;
    Table table;
    for (auto& [id,k]:knobs) {
        assert(k.state.keys>1 && k.face.identity==id && k.step>0);
        settings.controls.push_back(k.face);
        auto& face=k.control;
        face.identity=id; face.field=k.field; face.center=k.face.center;
        face.normal=k.face.normal; face.half=k.face.half;
        face.steps=ControlSteps::real; face.steps_offset=offsetof(BoardControl,value);
        BoardControl order{};
        order.op=BoardControl::detent_add; order.field=k.state.field; order.lo=k.step;
        const auto* bytes=reinterpret_cast<const std::uint8_t*>(&order);
        face.native_packet.assign(bytes,bytes+sizeof(order));
        wiring.faces.push_back(face);
        poses.states.push_back(k.state);
        assert(table.columns.emplace(k.field,Table::Column{&k.value,1,"float64"}).second);
    }
    std::unique_ptr<ITool> view(make_work_view()),shelf(make_photo_shelf()),desk(make_control_desk()),board(make_board_controls());
    load(*view,settings); load(*desk,wiring); load(*board,poses);
    load(*shelf,PhotoAlbumSettings{album});
    const auto pin=[](ITool& row,std::string_view name) {
        for(int i=0;i<row.row_port_count();++i)
            if(row.row_port(i).name==name) return i;
        std::fprintf(stderr,"Missing port %s on %s\n",name.data(),row.id_cstr());
        std::abort();
    };
    const int aim=pin(*desk,"control aim"), use=pin(*desk,"photo controls");
    Ports v,s,d,b;
    v.available.fill(true); s.available.fill(true); d.available.fill(true); b.available.fill(true);
    const auto& first=knobs.begin()->second.face;
    InventoryPickupRay ray{};
    ray.eye=first.center;
    for (int axis=0;axis<3;++axis) {
        ray.eye[axis]+=first.normal[axis];
        ray.direction[axis]=-first.normal[axis];
    }
    constexpr int width=1280,height=2160;
    v.send(WorkView::in_info,NodusShellDisplayInfo{width,height,1,1,60});
    v.send(WorkView::in_aim,ray);
    NodusShellInputV2 sample{};
    sample.devices.mouse_captured=1;
    sample.devices.keys[0]=1ull<<studio::signals::key_v;
    v.send(WorkView::in_input,sample); v.run(*view);
    s.send(0,v.take<PhotoAsk>(WorkView::out_ask)); s.run(*shelf);
    const auto bundle=s.take<PhotoWorkPrint>(1);
    NodusTensorDesc map{},photo{};
    assert(bundle.control_map && nodus_tensor_describe(bundle.control_map,&map)==NODUS_OK);
    assert(nodus_tensor_describe(bundle.photo.image,&photo)==NODUS_OK);
    std::string text(map.total_bytes,'\0');
    assert(nodus_tensor_read(bundle.control_map,0,text.data(),text.size())==std::int64_t(text.size()));
    std::istringstream records(text);
    std::string id;
    assert(records>>id && id=="v1");
    WorkBox box{};
    while(records>>std::quoted(id)>>box.x>>box.y>>box.w>>box.h)
        if(knobs.contains(id)) knobs.at(id).box=box;
    v.send(WorkView::in_print,bundle);
    const auto end=s.take<PhotoWorkPrint>(1);
    assert(!end.photo.image);
    v.send(WorkView::in_print,end);
    while(!s.outputs[2].empty()) v.send(WorkView::in_patch,s.take<PhotoPatch>(2));
    const auto frame=[&] {
        std::uint64_t handle{};
        while (!v.outputs[WorkView::out_picture].empty()) {
            if(handle) nodus_tensor_destroy(handle);
            handle=v.take<std::uint64_t>(WorkView::out_picture);
        }
        std::vector<std::uint8_t> rgba(width*height*4);
        assert(handle && nodus_tensor_read(handle,0,rgba.data(),rgba.size())==std::int64_t(rgba.size()));
        nodus_tensor_destroy(handle);
        return rgba;
    };
    const auto hand=[&](double dx,double dy,bool held=false,bool press=false) {
        NodusShellInputV2 i{};
        i.devices.mouse_captured=held?nodus::shell::captured_with_primary:1.;
        i.devices.mouse_dx=dx; i.devices.mouse_dy=dy; i.mouse_presses[0]=press;
        v.send(WorkView::in_input,i); v.run(*view);
    };
    hand(0,0);
    for(std::size_t i=0;i<knobs.size();++i) {
        b.run(*board,&table.object);
        v.send(WorkView::in_pose,b.take<PhotoVisualState>(1));
    }
    hand(-width,-height);
    auto before=frame();
    const auto ph=double(height-34), pw=ph*photo.shape[1]/photo.shape[0];
    assert(pw<=1100.);
    int failures=0;
    for (const auto& [identity,k]:knobs) {
        assert(k.box.w>0 && k.box.h>0);
        const double x=(width-pw)*.5+pw*k.box.x, y=34.+ph*k.box.y;
        for(int sign:{1,-1}) {
            hand(x,y); hand(0,0,true,true);
            assert(v.outputs[WorkView::out_control].empty());
            hand(0,-6.*sign,true); hand(0,0);
            const auto command=v.take<PhotoControlUse>(WorkView::out_control);
            assert(command.identity.data()==identity && command.steps==sign && v.outputs[WorkView::out_control].empty());
            d.send(aim,ray); d.send(use,command); d.run(*desk);
            const auto order=d.take<BoardControl>(1);
            assert(order.field==k.state.field && order.value==sign);
            b.send(0,order); b.run(*board,&table.object);
            assert(k.value==(sign>0?k.step:0.));
            const auto visual=b.take<PhotoVisualState>(1);
            assert(visual.layer==k.state.visual.layer);
            v.send(WorkView::in_pose,visual);
            hand(-width,-height);
            const auto after=frame();
            // Cursor is parked outside the image and the status text is excluded.
            const bool changed=!std::equal(before.begin()+34*width*4,before.end(),after.begin()+34*width*4);
            std::printf("%s %+d value %.12g key %d changed %d\n",identity.c_str(),sign,k.value,visual.key,int(changed));
            std::fflush(stdout);
            if (changed!=(sign>0)) ++failures;
        }
    }
    std::printf("%zu controls tested, visual mismatches = %d\n",knobs.size(),failures);
    return failures ? 1 : 0;
}
}

// Read-only test of an installed device's V settings and an actual album.
// For each fitted pointer, send a signed drag through the mapped photograph.
// Replay every authored key at the display input and compare adjacent
// pixels. Firmware response is checked separately in the running House.
namespace {
int check_album(const char* scene, const char* saved_view, const char* album) {
    std::ifstream input(saved_view,std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input),{}};
    MemoryInputArchive archive(bytes);
    WorkViewSettings installed;
    assert(installed.deserialize(archive));
    struct Dial { int key, other, count; };
    std::map<std::string,Dial> dials;
    std::ifstream source(scene);
    assert(source);
    for (std::string line; std::getline(source,line);) {
        if (!line.starts_with("map_photo_state ")) continue;
        std::istringstream in(line);
        std::string verb, board, id, field, kind;
        double step{};
        int keys{}, first{};
        assert(in>>verb>>std::quoted(board)>>std::quoted(id)>>std::quoted(field)>>kind>>step>>keys>>first);
        if (kind=="digit" || kind=="kilo" || keys<2) continue;
        dials[id]={first,first+1<keys?first+1:first-1,keys};
    }
    assert(!dials.empty());
    std::set<std::string> done;
    int failures{};
    for (const auto& face : installed.controls) {
        if (!dials.contains(face.identity) || done.contains(face.identity)) continue;
        InventoryPickupRay ray{};
        for(int i=0;i<3;++i) {
            ray.eye[i]=face.center[i]+face.normal[i];
            ray.direction[i]=-face.normal[i];
        }
        std::unique_ptr<ITool> view(make_work_view()), shelf(make_photo_shelf());
        load(*view,installed);
        load(*shelf,PhotoAlbumSettings{album});
        Ports v,s;
        v.available.fill(true); s.available.fill(true);
        constexpr int width=1280,height=2160;
        v.send(WorkView::in_info,NodusShellDisplayInfo{width,height,1,1,60});
        v.send(WorkView::in_aim,ray);
        NodusShellInputV2 open{};
        open.devices.mouse_captured=1;
        open.devices.keys[0]=1ull<<studio::signals::key_v;
        v.send(WorkView::in_input,open); v.run(*view);
        s.send(0,v.take<PhotoAsk>(WorkView::out_ask)); s.run(*shelf);
        std::map<std::string,WorkBox> marks;
        int pages{};
        double pw{},ph{},stack_height{};
        std::map<std::string,double> stack_y;
        std::set<std::string> duplicate;
        const double page_width=std::min(width-24,1100);
        while(!s.outputs[1].empty()) {
            const auto bundle=s.take<PhotoWorkPrint>(1);
            v.send(WorkView::in_print,bundle);
            if (!bundle.photo.image) break;
            ++pages;
            NodusTensorDesc map{},photo{};
            assert(bundle.control_map && nodus_tensor_describe(bundle.control_map,&map)==NODUS_OK);
            assert(nodus_tensor_describe(bundle.photo.image,&photo)==NODUS_OK);
            pw=std::min(1100.,double(height-34)*photo.shape[1]/photo.shape[0]);
            ph=pw*photo.shape[0]/photo.shape[1];
            std::string text(map.total_bytes,'\0');
            assert(nodus_tensor_read(bundle.control_map,0,text.data(),text.size())==std::int64_t(text.size()));
            std::istringstream records(text);
            std::string id;
            assert(records>>id && id=="v1");
            WorkBox box{};
            const double page_height=page_width*photo.shape[0]/photo.shape[1];
            while(records>>std::quoted(id)>>box.x>>box.y>>box.w>>box.h) {
                if (!dials.contains(id)) continue;
                if (!marks.emplace(id,box).second) duplicate.insert(id);
                stack_y[id]=stack_height+page_height*box.y;
            }
            stack_height+=page_height+6.;
        }
        std::map<std::string,std::set<int>> available;
        while (!s.outputs[2].empty()) {
            auto patch=s.take<PhotoPatch>(2);
            available[patch.layer.data()].insert(patch.key);
            v.send(WorkView::in_patch,patch);
        }
        const auto pose=[&](const std::string& id, int key){
            PhotoVisualState state{};
            assert(id.size()<state.layer.size());
            std::ranges::copy(id,state.layer.begin());
            state.key=key;
            v.send(WorkView::in_pose,state);
        };
        for(const auto& [id,box] : marks) pose(id,dials.at(id).key);
        const auto hand=[&](double x,double y,bool held=false,bool press=false){
            NodusShellInputV2 sample{};
            sample.devices.mouse_captured=held?nodus::shell::captured_with_primary:1.;
            sample.devices.mouse_dx=x; sample.devices.mouse_dy=y; sample.mouse_presses[0]=press;
            v.send(WorkView::in_input,sample); v.run(*view);
        };
        const auto frame=[&]{
            std::uint64_t handle{};
            while(!v.outputs[WorkView::out_picture].empty()) {
                if(handle) nodus_tensor_destroy(handle);
                handle=v.take<std::uint64_t>(WorkView::out_picture);
            }
            std::vector<std::uint8_t> rgba(width*(height-34)*4);
            assert(handle && nodus_tensor_read(handle,width*34*4,rgba.data(),rgba.size())==std::int64_t(rgba.size()));
            nodus_tensor_destroy(handle);
            return rgba;
        };
        hand(0,0); hand(-width,-height);
        auto before=frame();
        if (!marks.contains(face.identity) || duplicate.contains(face.identity)) {
            std::printf("missing or ambiguous rack for %s (%d pages)\n",face.identity.c_str(),pages);
            ++failures;
            continue;
        }
        for(const auto& [id,box]:marks) {
            // A second nearby face makes the view a scrollable stack. Test
            // the control we actually faced in that layout. Pan by dragging
            // the bare left margin, just as a player can.
            if (pages>1 && id!=face.identity) continue;
            if (!done.insert(id).second) continue;
            if (duplicate.contains(id)) { ++failures; continue; }
            double x=(width-pw)*.5+pw*box.x, y=34.+ph*box.y;
            if (pages>1) {
                const auto shift=std::clamp(stack_y.at(id)-(height-34)*.5,
                                            0.,std::max(0.,stack_height-(height-34)));
                hand(0,0,true,true);
                hand(0,-shift,true);
                hand(0,0);
                hand(-width,-height);
                before=frame();
                x=(width-page_width)*.5+page_width*box.x;
                y=34.+stack_y.at(id)-shift;
                std::printf("stack %d pages, pan %.3f for %s\n",pages,shift,id.c_str());
            }
            const auto [first,other,count]=dials.at(id);
            bool hit=true, changed=false, returned=false;
            for(int sign:{1,-1}) {
                hand(x,y); hand(0,0,true,true);
                hand(0,-6.*sign,true); hand(0,0);
                if(v.outputs[WorkView::out_control].size()!=1) hit=false;
                while(!v.outputs[WorkView::out_control].empty()) {
                    const auto cmd=v.take<PhotoControlUse>(WorkView::out_control);
                    if(cmd.identity.data()!=id || cmd.steps!=sign) hit=false;
                }
                pose(id,sign>0?other:first);
                hand(-width,-height);
                if (sign>0) changed=frame()!=before; else returned=frame()==before;
            }
            const bool both=available[id].contains(first) && available[id].contains(other);
            // A crop can change at sensor resolution but disappear when fitted.
            // Keep the cursor parked and compare the actual V frames in order.
            int shown = 0, transitions = 0;
            auto previous = before;
            for (int k=0; k<count; ++k) {
                if (available[id].contains(k)) ++shown;
                if (k==0 && first==0) continue;
                pose(id,k);
                v.run(*view);
                auto current=frame();
                if (k && current!=previous) ++transitions;
                previous=std::move(current);
            }
            if (first!=count-1) {
                pose(id,first);
                v.run(*view);
                previous=frame();
            }
            returned &= previous==before;
            if (!hit || !both || !changed || !returned || shown!=count || transitions!=count-1) ++failures;
            std::printf("%s signed=%d both=%d changed=%d returned=%d keys=%d/%d adjacent=%d/%d\n",
                        id.c_str(),int(hit),int(both),int(changed),int(returned),shown,count,transitions,count-1);
        }
    }
    std::printf("%zu/%zu mapped pointers, %d failures\n",done.size(),dials.size(),failures);
    return failures || done.size()!=dials.size();
}
}
