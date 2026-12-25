// HAL's lifecycle against this test executable as a harmless child.
// No model, Hermes, network request or account credentials are used.
#include "house/hal_model_service.h"
#include "house/hal_panel.h"
#include "house_row_test_ports.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#endif

using namespace studio::machines;
using house_test::Ports;
namespace fs=std::filesystem;
using namespace std::chrono_literals;

namespace {
void env(const char* name,const std::string& value) {
#if defined(_WIN32)
    assert(SetEnvironmentVariableA(name,value.c_str()));
#else
    assert(setenv(name,value.c_str(),1)==0);
#endif
}
void fixture_child() {
    std::cout<<"NOT_HAL_MODEL_READY\n"<<std::flush;
    std::ofstream("prefix-written")<<"1";
    const auto deadline=std::chrono::steady_clock::now()+4s;
    while (!fs::exists("allow-ready") && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(10ms);
    assert(fs::exists("allow-ready"));
    std::cout<<"HAL_MODEL_"<<std::flush;
    std::this_thread::sleep_for(30ms);
    std::cout<<"READY\n"<<std::flush;
    std::this_thread::sleep_for(5s);
}
void load(ITool& tool,const HalModelSettings& settings) {
    MemoryOutputArchive bytes;
    assert(settings.serialize(bytes));
    MemoryInputArchive in(bytes.bytes);
    assert(tool.deserialize(in));
}
HalModelOrder order(std::uint64_t ticket,HalModelOperation operation,const std::string& model={}) {
    HalModelOrder result{ticket,operation};
    assert(model.size()<result.model.size());
    std::copy(model.begin(),model.end(),result.model.begin());
    return result;
}
void expect(Ports& p,std::uint64_t ticket,HalModelState state,int code=0) {
    auto next=p.take<HalModelStatus>(2);
    assert(next.ticket==ticket && next.state==state && next.exit_code==code);
}
void run_until(Ports& p,ITool& row,HalModelState state,std::uint64_t ticket) {
    const auto deadline=std::chrono::steady_clock::now()+4s;
    while (std::chrono::steady_clock::now()<deadline) {
        p.run(row);
        while (!p.outputs[2].empty()) {
            const auto status=p.take<HalModelStatus>(2);
            assert(status.ticket==ticket);
            if (status.state==state) return;
        }
        std::this_thread::sleep_for(10ms);
    }
    assert(false && "HAL fixture state was not reached");
}
}

int main(int argc,char** argv) {
    if (argc>1 && std::string(argv[1])=="fixture-runner") {
        fixture_child();
        return 0;
    }
    const auto suffix=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root=fs::temp_directory_path()/("hal-model-row-test-"+suffix);
    fs::create_directories(root/"models");
    std::ofstream(root/"models"/"fixture.gguf")<<"fixture text, never a model";
    std::ofstream(root/"outside.gguf")<<"outside the model storage";
    env("NODUS_EXEC_CORE_ROOTS",(root/"core").string());
    env("NODUS_EXEC_WORK_ROOTS",root.string());
    HalModelSettings settings;
    settings.python=fs::absolute(argv[0]).string();
    settings.runner="fixture-runner";
    settings.llama="unused-fixture";
    settings.account="fixture";
    settings.device="fixture";
    settings.model_directory=(root/"models").string();
    settings.state_directory=(root/"state").string();
    settings.hermes_home=(root/"state"/"hermes").string();
    auto row=std::unique_ptr<ITool>(make_hal_model_service());
    load(*row,settings);
    Ports p;
    p.available[2]=true;
    p.run(*row);
    expect(p,0,HalModelState::stopped);
    p.send(1,order(1,HalModelOperation::load,"fixture.gguf"));
    p.run(*row);
    expect(p,1,HalModelState::failed,-1);
    p.send(0,HalSupply{1,0,0,0});
    p.send(1,order(2,HalModelOperation::load,"../outside.gguf"));
    p.run(*row);
    expect(p,2,HalModelState::failed,-2);
    p.send(1,order(3,HalModelOperation::load,(root/"models"/"fixture.gguf").string()));
    p.run(*row);
    expect(p,3,HalModelState::failed,-2);
    p.send(1,order(4,HalModelOperation::load,"fixture.gguf"));
    p.run(*row);
    expect(p,4,HalModelState::loading);
    const auto early=std::chrono::steady_clock::now()+4s;
    while (std::chrono::steady_clock::now()<early) {
        p.run(*row);
        assert(p.outputs[2].empty()); // a prefix is not a readiness line
        if (fs::exists(root/"state"/"prefix-written")) break;
        std::this_thread::sleep_for(5ms);
    }
    assert(fs::exists(root/"state"/"prefix-written"));
    p.run(*row);
    assert(p.outputs[2].empty());
    std::ofstream(root/"state"/"allow-ready")<<"1";
    run_until(p,*row,HalModelState::ready,4);
    p.available[2]=false;
    // Off and on arrive in one turn. Power loss still kills the child;
    // the restoration of power alone cannot start another one.
    p.send(0,HalSupply{0,0,0,0});
    p.send(0,HalSupply{1,0,0,0});
    p.run(*row);
    assert(p.outputs[2].empty());
    p.available[2]=true;
    p.run(*row);
    expect(p,4,HalModelState::unloading);
    run_until(p,*row,HalModelState::stopped,4);
    p.send(1,order(5,HalModelOperation::unload));
    p.run(*row);
    expect(p,5,HalModelState::stopped);
    row->shutdown();
    fs::remove(root/"models"/"fixture.gguf");
    fs::remove(root/"models");
    fs::remove(root/"outside.gguf");
    fs::remove(root/"state"/"prefix-written");
    fs::remove(root/"state"/"allow-ready");
    fs::remove(root/"state");
    fs::remove(root);
}
