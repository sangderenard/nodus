#include "house/vcr_capture.h"
#include "house/pixel_frame.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <memory>

using namespace studio::machines;

int main() {
    auto tap=std::unique_ptr<ITool>(make_vcr_tap());
    MemoryOutputArchive saved;
    assert(VcrTapSettings{1}.serialize(saved));
    MemoryInputArchive settings(saved.bytes);
    assert(tap->deserialize(settings));
    house_test::Ports pins;
    const std::uint64_t shape[]{2,2,4};
    auto frame=[&](std::uint8_t value) {
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        std::array<std::uint8_t,16> bytes{};
        bytes.fill(value);
        assert(nodus_tensor_write(tensor,0,bytes.data(),bytes.size())==bytes.size());
        return tensor;
    };
    const auto first=frame(7), final=frame(8);
    pins.available[2]=true;
    pins.send(1,VcrOrder{41,0,VcrOperation::begin});
    pins.send(0,first);
    pins.run(*tap);
    assert(pins.inputs[0].size()==1 && pins.outputs[2].empty());
    pins.available[3]=true;
    pins.run(*tap);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::begin);
    assert(pins.outputs[3].empty() && pins.outputs[2].empty());
    pins.send(4,RecordedCameraPose{10,{1.,2.,3.},{0.,0.,1.},1,0});
    pins.run(*tap);
    auto order=pins.take<VcrOrder>(3);
    assert(order.ticket==41 && order.operation==VcrOperation::frame && order.pixels!=first);
    assert(order.camera.frame_order==10 && order.camera.eye[0]==1.);
    std::uint8_t pixel{};
    assert(nodus_tensor_read(order.pixels,0,&pixel,1)==1 && pixel==7);
    nodus_tensor_destroy(order.pixels);
    assert(pins.take<std::uint64_t>(2)==first);
    nodus_tensor_destroy(first);
    pins.send(1,VcrOrder{41,0,VcrOperation::finish});
    pins.run(*tap);
    assert(pins.outputs[3].empty());
    pins.send(0,final);
    pins.send(4,RecordedCameraPose{11,{4.,5.,6.},{1.,0.,0.},1,0});
    pins.run(*tap);
    order=pins.take<VcrOrder>(3);
    assert(order.operation==VcrOperation::frame);
    assert(order.camera.frame_order==11 && order.camera.eye[0]==4.);
    assert(nodus_tensor_read(order.pixels,0,&pixel,1)==1 && pixel==8);
    nodus_tensor_destroy(order.pixels);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::finish);
    assert(pins.take<std::uint64_t>(2)==final);
    nodus_tensor_destroy(final);
    tap->shutdown();
}
