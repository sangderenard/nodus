// No graph or desktop. Exercise the peer and host rows using their real ports and saved settings.
#include "house/terminal_view.cpp"
#include "house/terminal_switch.cpp"
#include "tools/house_build/terminal_layout.h"
#include "house_row_test_ports.h"
#include "house/png_image.h"
#include <fstream>
#include <memory>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
using namespace studio::machines;
using house_test::Ports;
namespace {
struct Archive final : OutputArchive, InputArchive {
    std::vector<std::uint8_t> bytes;
    std::size_t at{};
    bool write(const void* p,std::size_t n) override {
        auto* b=static_cast<const std::uint8_t*>(p); bytes.insert(bytes.end(),b,b+n); return true;
    }
    bool read(void* p,std::size_t n) override {
        if(n>bytes.size()-at) return false;
        std::memcpy(p,bytes.data()+at,n); at+=n; return true;
    }
};
std::vector<std::istringstream> records(const char* path,const std::string& key) {
    std::ifstream file(path);
    assert(file);
    std::vector<std::istringstream> result;
    for(std::string line;std::getline(file,line);)
        if(line.starts_with(key+" ")) result.emplace_back(line.substr(key.size()+1));
    return result;
}
InventoryPickupRay in_front(const TerminalScreen& s) {
    InventoryPickupRay ray{s.center,{},InventoryPickupRay::max_reach};
    for(int k=0;k<3;++k) {
        const int i=(k+1)%3,j=(k+2)%3;
        ray.direction[k]=s.up[i]*s.right[j]-s.up[j]*s.right[i];
        ray.eye[k]-=.4*ray.direction[k];
    }
    return ray;
}
NodusShellInputV2 keys(std::initializer_list<int> codes) {
    NodusShellInputV2 e{};
    for(int k:codes) e.devices.keys[k/64]|=std::uint64_t(1)<<(k%64);
    e.devices.mouse_captured=1;
    return e;
}
void discard_frames(Ports& p) {
    while(!p.outputs[9].empty()) nodus_tensor_destroy(p.take<std::uint64_t>(9));
}
}
int main(int argc,char** argv) {
    TerminalSettings s;
    if(argc>=3) {
        const auto layout=house_build::terminal_layout(records(argv[1],"panel_screen"),records(argv[2],"map_terminal"),
                                                       records(argv[2],"terminal_widget"));
        s=layout.settings;
        assert(s.screens.size()==11 && layout.applications.at(s.screens[0].feed)=="photo_desk");
    } else {
        TerminalScreen glass{"desk",raster_panel_pin,{0,1,0},{1,0,0},{0,1,0},{.24,.15},
            {{"window","action","MAXIMIZE","window.toggle",{.6,0,.2,.1}},
             {"leave","action","EXIT","window.leave",{.8,0,.2,.1}},
             {"glass","surface","","",{0,.1,1,.8}},
             {"shoot","action","SHOOT","shoot",{.625,.91,.125,.09}}}};
        s.screens.push_back(glass);
        glass.center[0]=3; glass.feed++; glass.glass="other"; glass.widgets.pop_back();
        s.screens.push_back(glass);
    }
    for(int k=0;k<int(s.screens.size());++k) {
        const auto& panel=s.screens[k];
        auto aim=in_front(panel);
        assert(s.aimed(aim)==k);
        aim.reach=.1;
        assert(!panel.hit(aim));
        aim=in_front(panel);
        for(int i=0;i<3;++i) { aim.eye[i]=panel.center[i]+.4*aim.direction[i]; aim.direction[i]*=-1.; }
        assert(!panel.hit(aim));
    }
    std::unique_ptr<ITool> view(make_terminal_view()),host(make_terminal_switch());
    Archive data;
    assert(s.serialize(data) && view->deserialize(data)); data.at=0;
    assert(host->deserialize(data));
    Ports peer,board;
    peer.available.fill(true); board.available.fill(true);
    const auto hand=[&](NodusShellInputV2 event) { peer.send(0,event); peer.run(*view); };
    const auto receive=[&] {
        const auto event=peer.take<TerminalInput>(11);
        board.send(0,event); board.run(*host);
        return board.take<TerminalDelivery>(3);
    };
    const auto ray=in_front(s.screens[0]);
    peer.send(1,NodusShellDisplayInfo{800,500,1,1,60});
    peer.send(14,std::int32_t(1));
    hand(keys({25})); // V stays with the existing work view
    assert(peer.take<NodusShellInputV2>(6).devices.keys[0]==(1ull<<25));
    peer.send(5,ray); board.send(2,ray);
    hand(keys({9,26}));
    assert(peer.take<int>(13)==1 && !peer.take<NodusShellInputV2>(6).devices.keys[0]);
    auto initial=receive();
    const TerminalFocus focus{initial.event.session,s.screens[0].feed};
    assert(focus.session && focus.session==initial.event.session && focus.feed==s.screens[0].feed);
    discard_frames(peer);
    hand(keys({26,41,25}));
    auto escaped=receive();
    assert(escaped.event.input.devices.keys[0]==((1ull<<41)|(1ull<<25)) && peer.outputs[6].empty());
    peer.send(2,2.);
    peer.run(*view);
    assert(receive().event.wheel==2. && peer.outputs[8].empty());
    const std::vector<std::uint8_t> pixels(4*4*2,137);
    peer.send(12,terminal_picture({focus.session+1,focus.feed},4,2,pixels));
    peer.send(12,terminal_picture({focus.session,focus.feed+1},4,2,pixels));
    peer.run(*view);
    assert(peer.outputs[9].empty());
    const auto present=[&](int w,int h,const std::vector<std::uint8_t>& rgba) {
        const std::uint64_t shape[]{std::uint64_t(h),std::uint64_t(w),4};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        assert(nodus_tensor_write(token,0,rgba.data(),rgba.size())==std::int64_t(rgba.size()));
        board.send(host->row_port_count()-1,TerminalGlass{token,focus.feed});
        board.run(*host);
        peer.send(12,board.take<std::uint64_t>(1));
        peer.run(*view);
    };
    present(4,2,pixels);
    auto image=peer.take<std::uint64_t>(9);
    std::uint8_t color{};
    assert(nodus_tensor_read(image,(200*800+200)*4,&color,1)==1 && color==137);
    assert(nodus_tensor_read(image,(42*800+200)*4,&color,1)==1 && color!=137);
    nodus_tensor_destroy(image);
    if(argc==5) { // Optional preview from the actual photo_desk_test framebuffer.
        std::vector<std::uint8_t> desktop(960*600*4);
        std::ifstream desk(argv[3],std::ios::binary);
        assert(desk.read(reinterpret_cast<char*>(desktop.data()),desktop.size()));
        peer.send(1,NodusShellDisplayInfo{1280,720,1,1,60});
        present(960,600,desktop);
        const auto output=peer.take<std::uint64_t>(9);
        std::vector<std::uint8_t> rgba(1280*720*4);
        assert(nodus_tensor_read(output,0,rgba.data(),rgba.size())==std::int64_t(rgba.size()));
        nodus_tensor_destroy(output);
        studio::png::Image preview{1280,720,{},{}};
        for(std::size_t i=0;i<rgba.size();i+=4) preview.rgb.insert(preview.rgb.end(),rgba.data()+i,rgba.data()+i+3);
        const auto bytes=studio::png::write(preview);
        std::ofstream file(argv[4],std::ios::binary);
        assert(file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
        peer.send(1,NodusShellDisplayInfo{800,500,1,1,60}); peer.run(*view);
        discard_frames(peer);
    }
    auto click=keys({});
    click.devices.mouse_dx=150; click.devices.mouse_dy=225; click.mouse_presses[0]=1;
    hand(click);
    auto shoot=receive();
    assert(std::string(shoot.action.data())=="shoot" && shoot.event.input.mouse_presses[0]==1);
    assert(shoot.event.y>1.); // the command bar is outside the live picture
    board.send(0,TerminalInput{focus.session,1,0}); board.run(*host);
    assert(board.outputs[4].empty());
    board.send(0,TerminalInput{focus.session,0,999}); board.run(*host);
    assert(board.take<TerminalDelivery>(3).action[0]==0);
    hand(keys({43})); receive(); hand(keys({40}));
    assert(peer.outputs[11].empty()); // Tab, Enter on the maximize button
    hand(keys({68}));
    discard_frames(peer);
    peer.available[11]=false;
    hand(keys({224,20,26}));
    assert(peer.take<int>(13)==0 && !peer.take<NodusShellInputV2>(6).devices.keys[0]);
    assert(peer.outputs[11].empty());
    peer.available[11]=true;
    hand(keys({26}));
    assert(!peer.take<NodusShellInputV2>(6).devices.keys[0]);
    assert(!receive().event.session && board.outputs[1].empty());
    hand(keys({})); peer.take<NodusShellInputV2>(6);
    hand(keys({26})); assert(peer.take<NodusShellInputV2>(6).devices.keys[0]==(1ull<<26));
    peer.send(5,in_front(s.screens[1])); hand(keys({9}));
    assert(peer.take<int>(13)==1);
    assert(peer.take<TerminalInput>(11).screen==1);
    peer.send(1,NodusShellDisplayInfo{800,500,0,1,60}); peer.run(*view);
    assert(peer.take<int>(13)==0 && !peer.take<TerminalInput>(11).session);
    discard_frames(peer);
    peer.send(1,NodusShellDisplayInfo{800,500,1,1,60});
    hand(keys({}));
    hand(keys({9,228})); // right Ctrl was already held when we took focus
    assert(peer.take<int>(13)==1 && peer.take<TerminalInput>(11).session);
    hand(keys({20,228}));
    assert(peer.take<int>(13)==0 && !peer.take<TerminalInput>(11).session);
    hand(keys({}));
    hand(keys({9}));
    assert(peer.take<int>(13)==1 && peer.take<TerminalInput>(11).session);
    peer.send(14,std::int32_t(0));
    peer.run(*view);
    assert(peer.take<int>(13)==0 && peer.outputs[11].empty());
    discard_frames(peer);
    // Every installed glass may have been static since boot. The switch keeps
    // its most recent tensor locally without sending idle traffic to the head.
    Ports feeds;
    feeds.available.fill(true);
    constexpr std::uint64_t rgb_shape[]{1,1,3};
    for(int i=0;i<int(s.screens.size());++i) {
        const auto id=nodus_tensor_create(NODUS_DTYPE_U8,3,rgb_shape);
        const std::uint8_t rgb[]{std::uint8_t(i+1),11,22};
        assert(nodus_tensor_write(id,0,rgb,sizeof(rgb))==sizeof(rgb));
        feeds.send(host->row_port_count()-1,TerminalGlass{id,s.screens[i].feed});
    }
    feeds.run(*host);
    assert(feeds.outputs[1].empty());
    for(int i=0;i<int(s.screens.size());++i) {
        const auto& panel=s.screens[i];
        const auto session=std::uint64_t(700+i);
        feeds.send(2,in_front(panel));
        feeds.send(0,TerminalInput{session,(i+1)%int(s.screens.size())});
        feeds.run(*host);
        assert(feeds.outputs[1].empty());
        feeds.available[1]=false; // a busy video link must not block the keyboard
        feeds.send(0,TerminalInput{session,i,-1,keys({41})});
        feeds.run(*host);
        assert(feeds.take<TerminalDelivery>(3+i).event.input.devices.keys[0]==(1ull<<41));
        feeds.available[1]=true;
        feeds.run(*host);
        const auto packet=feeds.take<std::uint64_t>(1);
        TerminalUpdate header{};
        std::uint8_t rgba[4]{};
        assert(nodus_tensor_read(packet,0,&header,sizeof(header))==sizeof(header));
        assert(header.session==session && header.feed==panel.feed && header.width==1 && header.height==1);
        assert(nodus_tensor_read(packet,sizeof(header),rgba,4)==4);
        assert(rgba[0]==i+1 && rgba[1]==11 && rgba[2]==22 && rgba[3]==255);
        nodus_tensor_destroy(packet);
        feeds.send(0,TerminalInput{});
        feeds.run(*host);
        assert(!feeds.take<TerminalDelivery>(3+i).event.session && feeds.outputs[1].empty());
    }
    std::printf("terminal_view_test ok (%zu monitors)\n",s.screens.size());
}
