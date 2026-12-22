// Restore a configured native TCP row through the same saved canvas loader as the independent host.
#include "contract_listener.h"
#include "headless_rows.h"
#include "tcp_byte_stream_tool.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

int main(int argc,char** argv) {
    if(argc!=2)return 2;
    const auto folder=std::filesystem::path(argv[1]);
    std::filesystem::create_directories(folder);
    const auto id=headless_rows::build_named("tcp_byte_stream",folder/"module_library");
    if(id.empty())return 3;
    std::uint16_t port{};
    {nodus::contracts::ContractListener temporary(0);port=temporary.port();}
    nodus::net::TcpByteStreamConfig config;
    config.id="tcp_byte_stream";config.port=port;config.receive_bytes=4;config.maximum_frame_bytes=4;
    MemoryOutputArchive settings;
    if(!config.serialize(settings))return 4;
    auto* graph=nodus_headless_create();
    if(!graph)return 5;
    GP_CanvasModuleDesc desc{};desc.w=250;desc.h=250;
    std::snprintf(desc.label,sizeof(desc.label),"TCP restored row");
    const int table=nodus_headless_add_module(graph,&desc);
    const int row=nodus_headless_bind_plugin_tool(graph,table,id.c_str());
    const int out=nodus_headless_declare_canvas_port(graph,"received",GP_CANVAS_PORT_OUT,1);
    if(table<0||row<0||out<0||!nodus_headless_set_module_stack_contract(graph,table,1)||
       !nodus_headless_set_module_empty_input(graph,table,1)||
       !nodus_headless_set_row_state(graph,table,row,settings.bytes.data(),settings.bytes.size()))return 6;
    const GP_CanvasEdgeDesc ends{table,GP_CANVAS_ROW_PORT_CONTACT_BASE+row*GP_CANVAS_ROW_PORT_STRIDE+1,
                                  nodus_headless_canvas_root_module(graph),out};
    const int edge=nodus_headless_add_edge(graph,&ends,0);
    const NodusHeadlessFifoConfig fifo{4,2,0,-1,2,0,0};
    if(edge<0||!nodus_headless_configure_edge_fifo(graph,edge,&fifo))return 7;
    const auto saved=(folder/"tcp-row.canvas").string();
    if(!nodus_headless_save_file(graph,saved.c_str()))return 8;
    nodus_headless_destroy(graph);
    graph=nodus_headless_create();
    if(!graph||!nodus_headless_load_file(graph,saved.c_str()))return 9;
    // The owning graph schedules the restored row; no caller invokes its initializer or polls its socket.
    if(!nodus_headless_step(graph,1./60.))return 10;
    SOCKET peer=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    address.sin_port=htons(port);
    if(peer==INVALID_SOCKET||connect(peer,reinterpret_cast<sockaddr*>(&address),sizeof(address))!=0)return 11;
    nodus::contracts::WireMessage hello{};hello.kind=nodus::contracts::WireKind::Hello;
    hello.result.loan.work.id=1;hello.result.loan.work.engine=1;hello.result.loan.work.revision=2;
    const auto greeting=nodus::contracts::WireSocket::encode(hello);
    const std::array<std::uint8_t,12> raw{4,0,0,0,0,0,0,0,'r','o','w','!'};
    if(send(peer,reinterpret_cast<const char*>(greeting.data()),int(greeting.size()),0)!=int(greeting.size())||
       send(peer,reinterpret_cast<const char*>(raw.data()),int(raw.size()),0)!=int(raw.size()))return 12;
    std::array<std::uint8_t,4> received{};
    std::size_t written{};
    bool got=false;
    for(int i=0;i<120&&!got;++i) {
        if(!nodus_headless_step(graph,1./60.))return 13;
        got=nodus_headless_canvas_port_consume(graph,"received",received.data(),received.size(),&written)!=0;
    }
    nodus::contracts::WireSocket::close_socket(peer);
    nodus_headless_destroy(graph);
    if(!got||written!=4||received!=std::array<std::uint8_t,4>{'r','o','w','!'})return 14;
    std::printf("restored TCP row accepted its saved port and delivered one exact FIFO record\n");
}
