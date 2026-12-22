// A freshly laid table keeps its new fields while selected native state is
// transferred through the ordinary canvas loader. No graph ticks are needed.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "nodus_headless_abi.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <cstdlib>
#include <chrono>
namespace fs=std::filesystem;
using Graph=std::unique_ptr<NodusHeadlessGraph,decltype(&nodus_headless_destroy)>;
const char* layout="nodus.table-class.v1\nclass learner\nfield weight float64 2\nfield iteration int32 1\nfield input float64 1\n";
const char* incompatible="nodus.table-class.v1\nclass learner\nfield weight float64 2\nfield iteration int32 1\nfield input float64 2\n";
int add(NodusHeadlessGraph* graph,int x,const char* identity,const char* declaration) {
    GP_CanvasModuleDesc d{};d.x=x;d.y=40;d.w=160;d.h=80;std::strcpy(d.label,"identical labels");
    const int table=nodus_headless_add_module(graph,&d);
    assert(table>=0&&nodus_headless_set_module_identity(graph,table,identity)&&nodus_headless_set_module_class(graph,table,declaration));
    return table;
}
void write(NodusHeadlessGraph* graph,int table,double value,int32_t iteration,double input) {
    auto* weights=static_cast<double*>(nodus_headless_module_object_field(graph,table,"weight",nullptr,nullptr));
    auto* step=static_cast<int32_t*>(nodus_headless_module_object_field(graph,table,"iteration",nullptr,nullptr));
    auto* data=static_cast<double*>(nodus_headless_module_object_field(graph,table,"input",nullptr,nullptr));
    assert(weights&&step&&data);weights[0]=value;weights[1]=-value;*step=iteration;*data=input;
}
void make(const fs::path& file,bool old,bool mismatch=false) {
    Graph graph(nodus_headless_create(),nodus_headless_destroy);assert(graph);
    // Reverse module order in the new canvas. Names, rather than indices or
    // identical visible labels, identify the specific state to transfer.
    int a{},b{};
    if(old){a=add(graph.get(),40,"room/learner-one",layout);b=add(graph.get(),240,"room/learner-two",layout);}
    else{b=add(graph.get(),40,"room/learner-two",layout);a=add(graph.get(),240,"room/learner-one",mismatch?incompatible:layout);}
    write(graph.get(),a,old?9.:1.,old?37:0,old?15.:3.);
    write(graph.get(),b,old?8.:2.,old?17:0,old?13.:4.);
    assert(nodus_headless_save_file(graph.get(),file.string().c_str()));
}
void verify(const fs::path& file,bool retained) {
    Graph graph(nodus_headless_create(),nodus_headless_destroy);assert(graph&&nodus_headless_load_file(graph.get(),file.string().c_str()));
    for(int i=0;i<2;++i){
        NodusHeadlessGraph* canvas=nullptr;
        const int table=nodus_headless_find_place(graph.get(),i?"@room/learner-two":"@room/learner-one",&canvas);
        assert(table>=0&&canvas);
        auto* weights=static_cast<double*>(nodus_headless_module_object_field(canvas,table,"weight",nullptr,nullptr));
        auto* step=static_cast<int32_t*>(nodus_headless_module_object_field(canvas,table,"iteration",nullptr,nullptr));
        auto* data=static_cast<double*>(nodus_headless_module_object_field(canvas,table,"input",nullptr,nullptr));
        assert(weights&&step&&data);
        const double expected=i?2.:(retained?9.:1.);
        assert(weights[0]==expected&&weights[1]==-expected&&*step==(i?0:retained?37:0)&&*data==(i?4.:3.));
    }
}
int main(int argc,char** argv) {
    if(argc!=3)return 2;
    const auto unique=std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path scratch=fs::absolute(argv[2])/("run-"+std::to_string(unique));fs::create_directories(scratch);
    const auto loader=fs::absolute(argv[1]);fs::current_path(scratch);
    make("old.canvas",true);make("new.canvas",false);make("mismatch.canvas",false,true);
    const auto run=[&](const std::string& args){
        const std::string command='"'+loader.string()+"\" "+args;
#ifdef _WIN32
        return std::system(('"'+command+'"').c_str());
#else
        return std::system(command.c_str());
#endif
    };
    const std::string options=" --retain-from=old.canvas --retain=room/learner-one:weight --retain=room/learner-one:iteration";
    assert(run("new.canvas"+options+" --save=retained.canvas")==0);
    verify("retained.canvas",true);verify("new.canvas",false);
    assert(run("mismatch.canvas"+options+" --save=refused.canvas")!=0&&!fs::exists("refused.canvas"));
    assert(run("new.canvas"+options+" --retain=room/learner-two:missing --save=refused.canvas")!=0&&!fs::exists("refused.canvas"));
    assert(run("new.canvas"+options+" --save=old.canvas")!=0);
    assert(run("new.canvas"+options+" --save=new.canvas")!=0);
}
