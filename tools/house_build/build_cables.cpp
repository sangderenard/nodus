// build_cables: see house_build.h. Every cable the house declares, laid last, when every machine stands: each
// map_cable line is a port pair and its contract (and, for a plug the house pulls and reseats, its name), laid by
// Nodus by its ends' places and port names (nodus_headless_lay_cable) as the old MapMachine::lay_declared_cables did
// after its machines booted. The plug a named cable has is the wire itself: it is saved seated, and whoever pulls it
// finds it by its cable.
//
// map_edge lines are the map's crossings. The traversal canvas the compiler printed (laid by build_machines) already
// holds them as its edges; each line is checked against the edge of its number, as the old boot did: the places it
// joins must be the places the canvas joins, in that order.
#include "house_build.h"
#include "port_empty.h"
#include "house/phong_board.h"
#include "house/data_dish.h"
#include "house/vcr_capture.h"

#include <iomanip>
#include <stdexcept>
#include <string>
#include <iostream>
#include <set>
#include <vector>

namespace house_build {
namespace {

// Finalize after all cables exist. Only a complete input sample advances
// movement. Scene state, display credits and library replies can arrive alone.
void interactive_tables(HouseBuild& h, NodusHeadlessGraph* g) {
    for (int m=0;m<nodus_headless_get_module_count(g);++m) {
        for (int r=0;r<nodus_headless_get_module_row_count(g,m);++r) {
            if (auto* child=nodus_headless_row_canvas(g,m,r)) interactive_tables(h,child);
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (!nodus_headless_get_module_row(g,m,r,&info,id,sizeof(id))) continue;
            std::string tool(id);
            if (const auto at=tool.find("_ver_");at!=std::string::npos) tool.resize(at);
            const bool walk=tool=="walk_collide", controller=tool=="game_controller";
            const bool phong=tool=="phong_resolve", camera=tool=="rack_camera";
            const bool recording=h.has("map_video_lab_vcr") && h.has("map_video_matrix");
            const bool render_gate=tool=="render_timing_card";
            const bool recorder=tool=="vcr_tap" || tool=="vcr_capture";
            const bool decision=tool=="remote_session";
            const auto native_raster=h.job_rows.find({g,m,"phong_raster"});
            const bool raster_job=native_raster!=h.job_rows.end()&&native_raster->second==r;
            if (recording && (tool=="phong_raster"||raster_job)) {
                const bool browser_live=h.has("map_occupancy")&&h.has("map_avatar_pose")&&h.has("map_walk_board")&&h.has("map_joystick_reader")&&h.has("map_data_dish")&&h.pather_installed()&&raster_job;
                if(browser_live) {
                    // This existing GPU work row also accepts native geometry
                    // input before any work slot. Any real input can wake its
                    // empty pass; no assigned GPU ticket is manufactured.
                    if(!nodus_headless_set_module_empty_input(g,m,1)||!nodus_headless_set_port_empty(g,m,0,nodus::kPortEmptyAny))
                        throw std::runtime_error("Cannot admit browser geometry without a draw");
                    if(!nodus_headless_set_port_empty(g,m,GP_CANVAS_ROW_PORT_CONTACT_BASE+r*GP_CANVAS_ROW_PORT_STRIDE+studio::machines::raster_data_geometry_pin,nodus::kPortEmptyWait))
                        throw std::runtime_error("Cannot retain browser geometry output under backpressure");
                    const auto wake=[&](int contact) {
                        if(!nodus_headless_set_port_empty(g,m,contact,nodus::kPortEmptyAny))throw std::runtime_error("Cannot schedule incoming raster geometry");
                    };
                    for(int e=0;e<nodus_headless_get_edge_count(g);++e) {
                        GP_CanvasEdgeDesc edge{};int type{};
                        if(nodus_headless_get_edge(g,e,&edge,&type)&&edge.b_module==m)wake(edge.b_contact_idx);
                    }
                    for(int w=0;w<nodus_headless_wire_count(h.top);++w) {
                        NodusHeadlessGraph *a=nullptr,*z=nullptr;int am,ac,zm,zc;
                        if(nodus_headless_wire_ends(h.top,w,&a,&am,&ac,&z,&zm,&zc)&&z==g&&zm==m)wake(zc);
                    }
                }
                if(browser_live) {
                    // The live display and independent bake are optional
                    // results of particular assigned jobs. A full output
                    // cannot prohibit the empty-stack geometry pass. The
                    // existing raster ticket preflights its required feeds
                    // and retains that ticket under lossless DVI pressure.
                    const int first=GP_CANVAS_ROW_PORT_CONTACT_BASE+r*GP_CANVAS_ROW_PORT_STRIDE;
                    for(int pin:{0,studio::machines::raster_bake_video_pin,studio::machines::raster_recorded_pose_pin})
                        if(!nodus_headless_set_port_empty(g,m,first+pin,nodus::kPortEmptySkip))
                            throw std::runtime_error("Cannot separate optional raster video readiness");
                    continue;
                }
                const int output=GP_CANVAS_ROW_PORT_CONTACT_BASE+r*GP_CANVAS_ROW_PORT_STRIDE;
                if (!nodus_headless_set_port_empty(g,m,output,nodus::kPortEmptyWait))
                    throw std::runtime_error("Cannot set raster DVI backpressure");
                for (int e=0;e<nodus_headless_get_edge_count(g);++e) {
                    GP_CanvasEdgeDesc edge{};
                    int type{};
                    if (!nodus_headless_get_edge(g,e,&edge,&type) || edge.a_module!=m || edge.a_contact_idx!=output) continue;
                    NodusCableContract cable{};
                    if (!nodus_headless_get_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot read raster DVI contract");
                    cable.fifo.slots=1; cable.fifo.top_k=0;
                    if (!nodus_headless_set_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot configure raster DVI FIFO");
                }
                continue;
            }
            if (!walk && !controller && !phong && !camera && tool!="rack_pose" && tool!="joystick_reader" &&
                tool!="render_timing_card" && tool!="video_switch" && !recorder && !decision) continue;
            const int first=GP_CANVAS_ROW_PORT_CONTACT_BASE+r*GP_CANVAS_ROW_PORT_STRIDE;
            int triggers=0;
            auto input=[&](int contact) {
                if (contact<GP_CANVAS_ROW_PORT_CONTACT_BASE) return;
                const int pin=contact-first;
                bool wake=pin>=0 && pin<GP_CANVAS_ROW_PORT_STRIDE;
                if (controller) wake=pin==1; // mouse follows keyboard in a dump, pad is optional
                if (walk) {
                    int32_t configured=nodus::kPortEmptyTable;
                    nodus_headless_get_port_empty(g,m,contact,&configured,nullptr);
                    // Pin 6 is player control. Pin 18 is the Resident's entry from the map.
                    // Either can wake the board before the camera has its first pose.
                    wake=pin==6 || pin==18 || configured==nodus::kPortEmptyAny;
                }
                if (camera) wake=pin==10 || pin==11 || pin==24 || pin==25 || pin==1 || (!recording && pin==13);
                // A render card keeps an accepted order across its timing
                // turns. Its next turn must not require another order.
                if (recording && render_gate) wake=false;
                // The existing capture row may be finishing its asynchronous
                // encoder after consuming the last packet of a take.
                if (recording && tool=="vcr_capture") wake=false;
                if (recording && decision && pin==6) {
                    if (!nodus_headless_set_port_empty(g,m,contact,nodus::kPortEmptyWait))
                        throw std::runtime_error("Cannot require the decision clock");
                    return;
                }
                if (phong) {
                    const int stride=GP_CANVAS_ROW_PORT_STRIDE;
                    wake=pin==3 || pin==4 || pin==8 || pin==9 || pin==studio::machines::phong_sent_pin ||
                         pin==studio::machines::phong_ready_pin ||
                         pin==studio::machines::phong_panorama_pin ||
                         (pin>=studio::machines::phong_delivery_pin && pin<studio::machines::phong_delivery_pin+6) ||
                         pin==-2*stride || pin==-2*stride+5 ||
                         pin==stride+4 || pin==stride+1 || pin==stride;
                }
                if (wake) ++triggers;
                if (!nodus_headless_set_port_empty(g,m,contact,wake?nodus::kPortEmptyAny:nodus::kPortEmptySkip))
                    throw std::runtime_error("Cannot set Free input on "+tool);
            };
            for (int e=0;e<nodus_headless_get_edge_count(g);++e) {
                GP_CanvasEdgeDesc edge{};
                int type{};
                if (!nodus_headless_get_edge(g,e,&edge,&type)) continue;
                if (edge.b_module==m) {
                    input(edge.b_contact_idx);
                    // Display metadata describes a device, not a new view.
                    // Repeated identical reports must not wake the camera.
                    if (recording && camera && edge.b_contact_idx==first+10 &&
                        !nodus_headless_set_edge_on_change(g,e,1))
                        throw std::runtime_error("Cannot set display metadata on-change");
                }
                if (recording && recorder &&
                    ((edge.a_module==m && edge.a_contact_idx==first+(tool=="vcr_tap"?3:1)) ||
                     (edge.b_module==m && edge.b_contact_idx==first))) {
                    NodusCableContract cable{};
                    if (!nodus_headless_get_edge_contract(g,e,&cable))
                        throw std::runtime_error("Cannot read VCR contract");
                    cable.fifo.slots=1;
                    cable.fifo.top_k=0;
                    if (!nodus_headless_set_edge_contract(g,e,&cable))
                        throw std::runtime_error("Cannot configure VCR FIFO");
                }
                if (recording && decision && edge.b_module==m && edge.b_contact_idx==first+6) {
                    NodusCableContract cable{};
                    if (!nodus_headless_get_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot read decision clock contract");
                    cable.fifo.slots=1; cable.fifo.top_k=0;
                    cable.empty=nodus::kPortEmptyWait;
                    if (!nodus_headless_set_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot configure decision clock FIFO");
                }
                if (recording && phong && edge.b_module==m &&
                    (edge.b_contact_idx==first+studio::machines::phong_sent_pin ||
                     edge.b_contact_idx==first+studio::machines::phong_ready_pin)) {
                    NodusCableContract cable{};
                    if (!nodus_headless_get_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot read video receipt contract");
                    cable.fifo.slots=4; cable.fifo.top_k=0;
                    if (!nodus_headless_set_edge_contract(g,e,&cable)) throw std::runtime_error("Cannot configure video receipt FIFO");
                }
            }
            for (int w=0;w<nodus_headless_wire_count(h.top);++w) {
                NodusHeadlessGraph *a=nullptr,*z=nullptr;
                int am,ac,zm,zc;
                if (nodus_headless_wire_ends(h.top,w,&a,&am,&ac,&z,&zm,&zc) && z==g && zm==m) input(zc);
                if (recording && decision && a==g && am==m && ac==first+7) {
                    NodusCableContract cable{};
                    if (!nodus_headless_get_wire_contract(h.top,w,&cable)) throw std::runtime_error("Cannot read journey tick contract");
                    cable.fifo.slots=1; cable.fifo.top_k=0;
                    if (!nodus_headless_set_wire_contract(h.top,w,&cable)) throw std::runtime_error("Cannot configure journey tick FIFO");
                }
                if (recording && phong && z==g && zm==m &&
                    (zc==first+studio::machines::phong_sent_pin || zc==first+studio::machines::phong_ready_pin)) {
                    NodusCableContract cable{};
                    if (!nodus_headless_get_wire_contract(h.top,w,&cable)) throw std::runtime_error("Cannot read video receipt contract");
                    cable.fifo.slots=4; cable.fifo.top_k=0;
                    if (!nodus_headless_set_wire_contract(h.top,w,&cable)) throw std::runtime_error("Cannot configure video receipt FIFO");
                }
            }
            if (recording && (camera || walk || render_gate || recorder || decision)) {
                // Require room on the existing lossless returns before
                // scheduling another production turn.
                const auto output=[&](int pin) {
                    if (!nodus_headless_set_port_empty(g,m,first+pin,nodus::kPortEmptyWait))
                        throw std::runtime_error("Cannot set lossless return on "+tool);
                };
                if (camera) output(18);
                // The live snapshot may be coalesced; the bake FIFO is lossless.
                if (render_gate) output(1);
                if (tool=="vcr_tap") { output(2); output(3); }
                if (tool=="vcr_capture") { output(1); output(3); }
                if (decision) { output(3); output(4); output(5); output(7); output(8); output(13); }
            }
            if (!decision && (triggers || (recording && render_gate)) && !nodus_headless_set_module_exec_mode(g,m,3))
                throw std::runtime_error("Cannot run "+tool+" Free");
        }
    }
}

// Recording runs on the graph's scheduled ticks. Apply the same general
// path-policy operation as an operator switching a logical route, once all
// nested edges and direct cables exist. Shared scene feeds retain their
// own input contracts; the recorded path's inter-table FIFOs are lossless.
void recording_path_policy(HouseBuild& h) {
    if (!h.has("map_video_lab_vcr") || !h.has("map_video_matrix")) return;
    using Table = std::pair<NodusHeadlessGraph*,int>;
    std::set<Table> scheduled, polling, decision, walker, own;   // `own`: runs Free, since in the tick a picture on the card would hold the whole house
    std::vector<NodusHeadlessGraph*> canvases;
    const auto raster=h.raster_board();
    const auto visit=[&](auto&& self,NodusHeadlessGraph* g)->void {
        canvases.push_back(g);
        for(int m=0;m<nodus_headless_get_module_count(g);++m) {
            char identity[1024]{};
            nodus_headless_module_identity(g,m,identity,sizeof(identity));
            if(!raster.empty() && raster==identity){scheduled.emplace(g,m);own.emplace(g,m);}
            for(int r=0;r<nodus_headless_get_module_row_count(g,m);++r) {
                GP_CanvasModuleRowInfo info{};char id[512]{};
                if(nodus_headless_get_module_row(g,m,r,&info,id,sizeof(id))) {
                    std::string tool(id);
                    if(const auto at=tool.find("_ver_");at!=std::string::npos)tool.resize(at);
                    const bool capture=tool=="vcr_capture", session=tool=="remote_session", tap=tool=="vcr_tap";
                    const bool archive=tool=="archive_workspace" || tool=="archive_replay" ||
                        tool=="archive_gl_replay_dispatch" || tool=="archive_refinement_candidates" ||
                        tool=="panorama_places";
                    if(capture || session || tap || archive || tool=="render_timing_card" || tool=="rack_camera" || tool=="walk_collide")polling.emplace(g,m);
                    if(session)decision.emplace(g,m);
                    if(tool=="walk_collide")walker.emplace(g,m);
                    // In the tick each of these would add a tick to every picture: the plan, its poses and the board that orders it.
                    if(tool=="nodus.tensor.state.library" || tool=="archive_library_session" || tool=="rack_filter" || tool=="rack_pose" || tool=="phong_resolve") {
                        own.emplace(g,m);
                        if(!nodus_headless_set_module_exec_mode(g,m,3))throw std::runtime_error("Cannot run a step of the picture Free");
                    }
                    if(capture || session || tap || archive || tool=="render_timing_card" || tool=="walk_collide" ||
                       tool=="rack_camera" || tool=="rack_pose" || tool=="rack_filter" ||
                       tool=="nodus.studio.geometry.sampled_visibility" || tool=="phong_resolve" ||
                       (tool=="nodus.tensor.state.library" || tool=="archive_library_session") || tool=="video_switch")scheduled.emplace(g,m);
                }
                if(auto* child=nodus_headless_row_canvas(g,m,r))self(self,child);
            }
        }
    };
    visit(visit,h.top);
    std::vector<NodusPathSegmentPolicy> path;
    const auto select=[&](NodusHeadlessGraph* owner,int index,int wire,NodusHeadlessGraph* a,int am,
                          NodusHeadlessGraph* b,int bm,int bc) {
        const Table from{a,am},to{b,bm};
        const bool source=scheduled.contains(from),target=scheduled.contains(to);
        if(!source&&!target)return;
        NodusCableContract contract{};
        const bool configured=wire?nodus_headless_get_wire_contract(owner,index,&contract):
                                   nodus_headless_get_edge_contract(owner,index,&contract);
        if(!configured||!contract.plugged||contract.fifo.slots<=0)return;
        int input=-1;
        if(polling.contains(to)) {
            int existing{};
            if(!nodus_headless_get_port_empty(b,bm,bc,&existing,nullptr))
                throw std::runtime_error("Cannot inspect recording input");
            // Retain the decision's clock and the inputs that wake the walker.
            const bool required_clock=decision.contains(to) && existing==nodus::kPortEmptyWait;
            const bool wakes_walker=walker.contains(to) && existing==nodus::kPortEmptyAny;
            if(!required_clock && !wakes_walker)input=nodus::kPortEmptySkip;
        }
        path.push_back({owner,index,wire,source&&target?0:-1,input,source&&!own.contains(from)?0:-2,target&&!own.contains(to)?0:-2});
    };
    for(auto* g:canvases)for(int e=0;e<nodus_headless_get_edge_count(g);++e) {
        GP_CanvasEdgeDesc edge{};int type{};
        if(nodus_headless_get_edge(g,e,&edge,&type))select(g,e,0,g,edge.a_module,g,edge.b_module,edge.b_contact_idx);
    }
    for(int w=0;w<nodus_headless_wire_count(h.top);++w) {
        NodusHeadlessGraph *a=nullptr,*b=nullptr;int am{},ac{},bm{},bc{};
        if(nodus_headless_wire_ends(h.top,w,&a,&am,&ac,&b,&bm,&bc))select(h.top,w,1,a,am,b,bm,bc);
    }
    if(path.empty() || !nodus_headless_apply_path_policy(h.top,path.data(),int32_t(path.size())))
        throw std::runtime_error("Cannot apply the recording path policy");
}

// The boards that asked for a clock of their own, in every map: whatever else it has.
void give_own_clocks(HouseBuild& h) {
    // The recorder's machine runs once a frame on a thread of its own, whether a frame came or not: it waits for encoders, and
    // it goes on to the next of the map's places when one has finished.
    for (auto& line : h.lines_of("map_video_lab_vcr")) line >> std::quoted(h.own_clocks.emplace_back());
    for (const auto& name : h.own_clocks) {
        NodusHeadlessGraph* g = nullptr;
        const int m = nodus_headless_find_place(h.top, ("@" + name).c_str(), &g);
        if (m < 0 || !g) throw std::runtime_error(name + " is not laid and has no clock to be given");
        const auto skip = [&](int contact) {
            if (!nodus_headless_set_port_empty(g, m, contact, nodus::kPortEmptySkip)) throw std::runtime_error("Cannot let a board with its own clock run without input");
        };
        for (int e = 0; e < nodus_headless_get_edge_count(g); ++e) {
            GP_CanvasEdgeDesc edge{}; int type{};
            if (nodus_headless_get_edge(g, e, &edge, &type) && edge.b_module == m) skip(edge.b_contact_idx);
        }
        for (int w = 0; w < nodus_headless_wire_count(h.top); ++w) {
            NodusHeadlessGraph *a = nullptr, *b = nullptr; int am{}, ac{}, bm{}, bc{};
            if (nodus_headless_wire_ends(h.top, w, &a, &am, &ac, &b, &bm, &bc) && b == g && bm == m) skip(bc);
        }
        if (!nodus_headless_set_module_exec_mode(g, m, 3) || !nodus_headless_set_module_free_clock(g, m, 1))
            throw std::runtime_error("Cannot give " + name + " its clock");
    }
}

void check_crossings(HouseBuild& h) {
    if (!h.has("map_edge")) return;
    auto machine = h.lines_of("map_machine");
    if (machine.size() != 1) throw std::runtime_error("The map's crossings have no single map machine");
    std::string circuit;
    machine.front() >> std::quoted(circuit);
    NodusHeadlessGraph* holder = nullptr;
    const int table = nodus_headless_find_place(h.top, ("@" + circuit).c_str(), &holder);
    auto* canvas = table < 0 || !holder ? nullptr : nodus_headless_row_canvas(holder, table, 0);
    if (!canvas) throw std::runtime_error("The house has no map machine " + circuit);

    std::vector<std::string> places;
    for (auto& row : h.lines_of("map_place")) {
        std::string name;
        row >> std::quoted(name);
        places.push_back(std::move(name));
    }
    const auto place = [&](const std::string& name) {
        for (std::size_t i = 0; i < places.size(); ++i) if (places[i] == name) return static_cast<int>(i);
        throw std::runtime_error("Unknown map place " + name);
    };
    int index = 0;
    for (auto& row : h.lines_of("map_edge")) {
        std::string name, from, to;
        row >> std::quoted(name) >> std::quoted(from) >> std::quoted(to);
        if (!row) throw std::runtime_error("Invalid map crossing");
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (!nodus_headless_get_edge(canvas, index, &edge, &type) || edge.a_module != place(from) || edge.b_module != place(to))
            throw std::runtime_error("Compiler-emitted traversal differs from " + name);
        // A crossing carries a visit, not the clock of the room it enters.
        // No visit must still let the room's canvas row forward its tick.
        // A cycle of unoccupied passages otherwise sleeps the entire wing.
        if (!nodus_headless_set_port_empty(canvas,edge.b_module,edge.b_contact_idx,nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot set empty crossing input " + name);
        ++index;
    }
    // The crossings are the edges from place to place; the map machine's own tables (its chip, its wires) add edges of
    // their own after the places, which are not crossings.
    const int places_count = static_cast<int>(places.size());
    int crossings = 0;
    for (int e = 0, n = nodus_headless_get_edge_count(canvas); e < n; ++e) {
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (nodus_headless_get_edge(canvas, e, &edge, &type) && edge.a_module >= 0 && edge.a_module < places_count &&
            edge.b_module >= 0 && edge.b_module < places_count)
            ++crossings;
    }
    if (index != crossings) throw std::runtime_error("Compiled canvas does not match the map machine's traversal graph");
}

}  // namespace

void restore_raster_job_rows(HouseBuild& h);

// A card with Inputs none of which has a cable, now that every cable is laid, has nothing to work on: it would work out the
// same answer from nothing at every tick, for nobody. It is laid switched off, and named, for whoever wires it to see
// (owner, 2026-12-24: "a lot of packets for something i bet doesnt need to be running constant updates").
void rest_unfed_cards(HouseBuild& h) {
    for (auto& s : h.lines_of("map_socketed_board")) {
        std::string identity;
        NodusHeadlessGraph* g = nullptr;
        if (!(s >> std::quoted(identity))) continue;
        const int table = nodus_headless_find_place(h.top, ("@" + identity).c_str(), &g);
        if (table < 0 || !g) continue;
        std::set<int> inputs;
        for (int r = 0, n = nodus_headless_get_module_row_count(g, table); r < n; ++r) {
            GP_CanvasModuleRowInfo row{};
            char id[512] = {};
            if (gp_canvas_get_declared_module_row(nodus_headless_canvas_context(g), table, r, &row, id, sizeof(id)) >= 0 && row.kind == 0) inputs.insert(row.contact_idx);
        }
        bool fed = inputs.empty();
        for (int e = 0, n = nodus_headless_get_edge_count(g); e < n && !fed; ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            fed = nodus_headless_get_edge(g, e, &d, &type) && d.b_module == table && inputs.count(d.b_contact_idx);
        }
        for (int w = 0; w < nodus_headless_wire_count(h.top) && !fed; ++w) {
            NodusHeadlessGraph *a = nullptr, *b = nullptr;
            int32_t am = -1, ac = -1, bm = -1, bc = -1;
            fed = nodus_headless_wire_ends(h.top, w, &a, &am, &ac, &b, &bm, &bc) && b == g && bm == table && inputs.count(bc);
        }
        if (fed) continue;
        if (!nodus_headless_set_module_paused(g, table, 1)) throw std::runtime_error(identity + ": cannot be switched off");
        std::fprintf(stderr, "house build: %s is laid switched off: none of its inputs has a cable\n", identity.c_str());
    }
}

void build_cables(HouseBuild& h) {
    restore_raster_job_rows(h);
    check_crossings(h);
    h.check_places();
    // The House Clock is not laid by this build (build_timing.cpp): a cable with an end on its board waits for it, and is
    // listed, not laid.
    std::string clock;
    for (auto& r : h.lines_of("map_room_timing")) r >> std::quoted(clock);
    const auto on_clock = [&](const std::string& pair) {
        if (clock.empty()) return false;
        const std::string at = "@" + clock + ".";
        return pair.rfind(at, 0) == 0 || pair.find("> " + at) != std::string::npos;
    };
    // Every declared cable is tried; the ones refused are reported together, so one build shows them all.
    std::vector<std::string> refused;
    for (auto& row : h.lines_of("map_cable")) {
        std::string pair, contract, name;
        if (!(row >> std::quoted(pair) >> std::quoted(contract))) throw std::runtime_error("Invalid declared cable");
        if (row >> std::ws && !row.eof()) row >> std::quoted(name);
        if (on_clock(pair)) {
            std::cerr << "house build: waits for the House Clock, not laid: " << pair << "\n";
            continue;
        }
        try {
            // Older exported houses named the bake source as the sole walker
            // input. Seat it on its own input and retain the ordinary player.
            const auto bake_source=pair.find(":bake camera > ");
            if (h.has("map_video_lab_vcr") && bake_source!=std::string::npos && pair.ends_with(":walker")) {
                auto live=pair;
                live.replace(bake_source,std::string_view(":bake camera").size(),":walker");
                h.cable(live,"bytes 8 slots 2 keep 0 type abstract-tensor dtype 16 medium invisible empty skip");
                pair.replace(pair.size()-std::string_view(":walker").size(),std::string_view(":walker").size(),":bake walker");
            }
            if (h.has("map_video_lab_vcr") && h.has("map_video_matrix") &&
                (name=="camera_view" || name=="camera_plan" || name=="camera_backup" ||
                 name=="walk_override" || name=="camera_groups" || name=="shadow_views" ||
                 name=="shadow_masks" || name=="emissive_importance" || name=="phong_importance" ||
                 pair.find(":frame_orders > ")!=std::string::npos ||
                 pair.find(":phong > ")!=std::string::npos || pair.find(":phong_studio > ")!=std::string::npos || pair.find(":phong_bake > ")!=std::string::npos ||
                 (pair.find(":poses > ")!=std::string::npos && pair.find("phong-renderer")!=std::string::npos) ||
                 (pair.find(".render_timing.")!=std::string::npos && pair.find(":frame > ")!=std::string::npos) ||
                 (pair.find(".walk_board.")!=std::string::npos && (pair.find(":walker > ")!=std::string::npos ||
                    pair.find(":bake camera > ")!=std::string::npos)))) {
                NodusCableContract settings{};
                settings.fifo.type_id=-1;
                settings.fifo.layout=2;
                settings.plugged=1;
                char error[256]{}, formatted[512]{};
                if (!nodus_cable_contract_parse(contract.c_str(),&settings,error,sizeof(error)))
                    throw std::runtime_error(error);
                settings.fifo.slots=1;
                settings.fifo.top_k=0;
                // An accepted walker snapshot is also the first sample of
                // a new journey, even if the actor is still at the landing.
                if (pair.find(":walker > ")!=std::string::npos || pair.find(":bake camera > ")!=std::string::npos) settings.on_change=0;
                if (nodus_cable_contract_format(&settings,formatted,sizeof(formatted))<=0)
                    throw std::runtime_error("Cannot format lossless video contract");
                contract=formatted;
            }
            std::fprintf(stderr,"[declared cable] %s\n",pair.c_str());
            h.cable(pair, contract);
        } catch (const std::exception& e) {
            refused.push_back(e.what());
        }
    }
    // Laying a cable without an explicit empty setting installs the table default,
    // even when its port was configured before the cable was laid. Finalize the
    // Free Geometry Filter after both the scene's fibers and the mesh fan exist.
    for (auto& rack : h.lines_of("map_view_rack")) {
        std::string camera, filter;
        if (!(rack >> std::quoted(camera) >> std::quoted(filter)) || filter.empty()) continue;
        NodusHeadlessGraph* graph=nullptr;
        const int table=nodus_headless_find_place(h.top,("@"+filter).c_str(),&graph);
        int32_t mode=-1;
        if (table<0 || !graph || !nodus_headless_get_module_exec_mode(graph,table,&mode) || mode!=3) continue;
        for (int i=0;i<nodus_headless_wire_count(h.top);++i) {
            NodusHeadlessGraph *a=nullptr,*b=nullptr;
            int32_t am=-1,ac=-1,bm=-1,bc=-1,setting=-1;
            if (!nodus_headless_wire_ends(h.top,i,&a,&am,&ac,&b,&bm,&bc) || b!=graph || bm!=table) continue;
            if (!nodus_headless_get_port_empty(graph,table,bc,&setting,nullptr) ||
                (setting==nodus::kPortEmptyTable && !nodus_headless_set_port_empty(graph,table,bc,nodus::kPortEmptyAny)))
                throw std::runtime_error("Cannot finalize the Geometry Filter input contract");
        }
    }
    wire_rocker_circuits(h);
    h.report_doubled_cables();
    rest_unfed_cards(h);
    interactive_tables(h,h.top);
    recording_path_policy(h);
    give_own_clocks(h);
    if (!refused.empty()) {
        std::string all = std::to_string(refused.size()) + " declared cables refused:";
        for (const auto& r : refused) all += "\n  " + r;
        throw std::runtime_error(all);
    }
}

}  // namespace house_build
