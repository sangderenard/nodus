// What a chip's field takes from a cable: a tensor of its own size, or a window of a longer one, whole numbers or not.
#include "house/chip_rows.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace studio;
using house_test::Ports;
#define CHECK(c) do {if(!(c)){std::cerr<<"Failed line "<<__LINE__<<": "<<#c<<'\n';return 1;}}while(0)

namespace {
struct Kept final : OutputArchive, InputArchive {
    std::vector<char> bytes; std::size_t at{};
    bool write(const void* d, size_t n) override { const auto* c=static_cast<const char*>(d); bytes.insert(bytes.end(),c,c+n); return true; }
    bool read(void* d, size_t n) override { if (at+n>bytes.size()) return false; std::memcpy(d,bytes.data()+at,n); at+=n; return true; }
};
template <class T> void tensor(Ports& ports, int dtype, const std::vector<T>& values) {
    const std::uint64_t count=values.size();
    const auto handle=nodus_tensor_create(dtype,1,&count);
    nodus_tensor_write(handle,0,values.data(),std::int64_t(count*sizeof(T)));
    ports.send(0,handle);
}
}

int main() {
    std::map<std::string,std::vector<double>> fields{{"held",{9.}},{"held_came",{0.}},{"pair",{0.,0.}}};
    ToolTableObject table{};
    table.host=&fields;
    table.field=[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& all=*static_cast<std::map<std::string,std::vector<double>>*>(host);
        const auto found=all.find(name);
        if (found==all.end()) return nullptr;
        *count=found->second.size(); *storage="float64";
        return found->second.data();
    };
    const auto row=[](const std::string& field, std::uint32_t skip) {
        machines::FieldTensorsSettings settings;
        settings.fields={field};
        settings.skip=skip;
        Kept kept;
        std::unique_ptr<ITool> made(machines::make_field_tensors());
        if (!settings.serialize(kept) || !made->deserialize(kept)) made.reset();
        return made;
    };
    Ports ports;
    auto window=row("held",5);
    CHECK(window);
    tensor<std::int64_t>(ports,NODUS_DTYPE_I64,{8,32,10,1,0,2,0,7});
    ports.run(*window,&table);
    CHECK(fields["held"][0]==2. && fields["held_came"][0]==1.);
    ports.run(*window,&table);                 // nothing new: the last word stands
    CHECK(fields["held"][0]==2. && fields["held_came"][0]==0.);
    tensor<double>(ports,NODUS_DTYPE_F64,{0,0,0,0,0,3.5});
    ports.run(*window,&table);
    CHECK(fields["held"][0]==3.5);
    tensor<double>(ports,NODUS_DTYPE_F64,{1,2,3,4,5});          // it ends before the window does
    ports.run(*window,&table);
    CHECK(fields["held"][0]==3.5 && fields["held_came"][0]==0.);
    // Without a window only the field's own size will do, and only float64s.
    auto whole=row("pair",0);
    CHECK(whole);
    tensor<double>(ports,NODUS_DTYPE_F64,{1,2});
    ports.run(*whole,&table);
    CHECK((fields["pair"]==std::vector<double>{1.,2.}));
    tensor<double>(ports,NODUS_DTYPE_F64,{3,4,5});
    ports.run(*whole,&table);
    tensor<std::int64_t>(ports,NODUS_DTYPE_I64,{6,7});
    ports.run(*whole,&table);
    CHECK((fields["pair"]==std::vector<double>{1.,2.}));
    // A plain message: a byte a number (1 where it is not 0), or whole numbers of four bytes.
    ports.available[0]=true;
    const auto send=[&](std::uint32_t bytes) {
        machines::FieldTensorsSettings settings;
        settings.fields={"pair"};
        settings.out=true;
        settings.packet=bytes;
        Kept kept;
        std::unique_ptr<ITool> made(machines::make_field_tensors());
        if (settings.serialize(kept) && made->deserialize(kept)) ports.run(*made,&table);
    };
    fields["pair"]={19100.,0.};
    send(2);
    CHECK((ports.take<std::array<std::uint8_t,2>>(0)==std::array<std::uint8_t,2>{1,0}));
    send(8);
    CHECK((ports.take<std::array<std::int32_t,2>>(0)==std::array<std::int32_t,2>{19100,0}));
    std::cout<<"field tensors: passed\n";
}
