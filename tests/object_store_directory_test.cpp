#include "module_library/source/tools/house/object_store.h"
#include "common/tensors/abstraction/tensor_abi.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <memory>
#include <string_view>

using namespace studio::machines;

namespace {
struct Directory {
    std::array<std::int32_t,3> classes{0,0,1}, columns{0,1,0};
    ToolTableObject object{this,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& self=*static_cast<Directory*>(host);
        *storage="int32";
        *count=self.classes.size();
        if (std::string_view(name)=="class") return self.classes.data();
        if (std::string_view(name)=="column") return self.columns.data();
        return nullptr;
    }};
};

struct Wires : house_test::Ports {
    std::array<bool,6> connected{};
    Wires() {
        access.connected=[](void* host,int pin)->int32_t {
            return static_cast<Wires*>(static_cast<Ports*>(host))->connected[pin];
        };
        access.carries=[](void* host,int pin,int output)->int32_t {
            return !output && static_cast<Wires*>(static_cast<Ports*>(host))->connected[pin];
        };
    }
};

struct PlacedClass {
    std::array<std::int32_t,2> bodies{0,32}, bolts{57,-1};
    std::array<std::uint64_t,2> textures{999,888}, revisions{777,666};
    ToolTableObject object{this,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& self=*static_cast<PlacedClass*>(host);
        *count=2;
        const std::string_view field(name);
        *storage="int32";
        if (field=="body") return self.bodies.data();
        if (field=="bolt") return self.bolts.data();
        *storage="uint64";
        if (field==object_texture_field) return self.textures.data();
        *storage="int64";
        if (field==object_texture_revision_field) return self.revisions.data();
        return nullptr;
    }};
};

std::uint64_t update(std::uint32_t cls,std::uint64_t size,std::uint64_t offset,
                     std::initializer_list<std::int32_t> values) {
    const ObjectChanges header{cls,1,size};
    const ObjectRun run{offset,values.size()*sizeof(std::int32_t)};
    const std::uint64_t bytes=sizeof(header)+sizeof(run)+run.bytes;
    const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(tensor);
    assert(nodus_tensor_write(tensor,0,&header,sizeof(header))==sizeof(header));
    assert(nodus_tensor_write(tensor,sizeof(header),&run,sizeof(run))==sizeof(run));
    assert(nodus_tensor_write(tensor,sizeof(header)+sizeof(run),values.begin(),run.bytes)==std::int64_t(run.bytes));
    return tensor;
}

std::vector<ObjectInstanceOrdinal> reply(Wires& wires,std::uint64_t ticket,bool expected) {
    const auto tensor=wires.take<std::uint64_t>(3);
    NodusTensorDesc desc{};
    assert(nodus_tensor_describe(tensor,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_U8 && desc.rank==1);
    ObjectInstanceReply header;
    assert(nodus_tensor_read(tensor,0,&header,sizeof(header))==sizeof(header));
    assert(header.ticket==ticket && header.ready==std::uint32_t(expected));
    assert(expected || header.entries==0);
    std::vector<ObjectInstanceOrdinal> entries(header.entries);
    const auto bytes=entries.size()*sizeof(ObjectInstanceOrdinal);
    assert(desc.total_bytes==sizeof(header)+bytes);
    if (bytes) assert(nodus_tensor_read(tensor,sizeof(header),entries.data(),bytes)==std::int64_t(bytes));
    nodus_tensor_destroy(tensor);
    return entries;
}
}

int main() {
    const ObjectClassSettings first{0,48,{{"body",2,4,0},{"bolt",2,4,8},
        {object_texture_field,2,8,16},{object_texture_revision_field,2,8,32}}};
    const ObjectClassSettings second{1,4,{{"frame",1,4,0}}};
    const ObjectStoreSettings settings{2,{first,second}};
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    MemoryInputArchive start(saved.bytes);
    auto store=std::unique_ptr<ITool>(make_object_store_row());
    assert(store->deserialize(start) && store->row_port_count()==6);
    assert(std::string_view(store->row_port(5).name)=="class changes 1");
    Directory directory;
    Wires wires;
    wires.connected[3]=wires.connected[4]=wires.connected[5]=true;
    wires.available[3]=true;
    const auto query=[&](std::uint64_t ticket,bool ready) {
        wires.send(2,ObjectInstanceQuery{ticket});
        wires.run(*store,&directory.object);
        return reply(wires,ticket,ready);
    };
    assert(query(1,false).empty());
    auto class_row=std::unique_ptr<ITool>(make_object_class_row());
    MemoryOutputArchive class_settings;
    assert(first.serialize(class_settings));
    MemoryInputArchive class_start(class_settings.bytes);
    assert(class_row->deserialize(class_start));
    PlacedClass placed;
    house_test::Ports class_wires;
    class_wires.available[1]=true;
    class_wires.run(*class_row,&placed.object);
    const auto first_delta=class_wires.take<std::uint64_t>(1);
    wires.send(4,first_delta);
    assert(query(2,false).empty());
    NodusTensorDesc discarded{};
    assert(nodus_tensor_describe(first_delta,&discarded)!=NODUS_OK);
    const auto second_delta=update(1,4,0,{8467});
    wires.connected[1]=wires.available[1]=true;
    wires.send(5,second_delta);
    const auto result=query(3,true);
    assert(result.size()==4 && result[0].ordinal==0 && result[1].field==1 && result[1].ordinal==57 &&
        result[2].column==1 && result[2].ordinal==32 && result[3].object_class==1 && result[3].ordinal==8467);
    assert(wires.take<std::uint64_t>(1)==second_delta);
    nodus_tensor_destroy(second_delta);
    wires.run(*store,&directory.object);
    assert(wires.outputs[3].empty());
    class_wires.send(0,ObjectOrder{0,1,1,0,58});
    class_wires.run(*class_row,&placed.object);
    const auto fitted=class_wires.take<std::uint64_t>(1);
    wires.send(4,fitted);
    const auto changed=query(10,true);
    assert(changed.size()==5 && changed[3].ordinal==58);
    assert(wires.take<std::uint64_t>(1)==fitted);
    nodus_tensor_destroy(fitted);

    wires.connected[5]=false;
    assert(query(4,false).empty());
    wires.connected[5]=true;
    assert(query(5,false).empty());
    wires.connected[1]=false;
    wires.available[3]=false;
    wires.send(2,ObjectInstanceQuery{6});
    wires.send(5,update(1,4,0,{93}));
    wires.run(*store,&directory.object);
    assert(wires.inputs[2].size()==1 && wires.outputs[3].empty());
    wires.available[3]=true;
    wires.run(*store,&directory.object);
    assert(reply(wires,6,true).back().ordinal==93);
    directory.columns[1]=0;
    assert(query(7,false).empty());
    directory.columns[1]=1;
    wires.send(5,update(1,4,0,{-1}));
    assert(query(8,false).empty());

    MemoryOutputArchive legacy;
    assert(ObjectStoreSettings{2}.serialize(legacy));
    MemoryInputArchive previous(legacy.bytes);
    assert(store->deserialize(previous) && store->row_port_count()==2);
    wires.connected[1]=true;
    const auto legacy_delta=update(0,48,0,{10,11});
    wires.send(0,legacy_delta);
    wires.run(*store,&directory.object);
    assert(wires.take<std::uint64_t>(1)==legacy_delta && wires.outputs[3].empty());
    nodus_tensor_destroy(legacy_delta);
}
