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
    // The live path carries older queued camera/frames before the exact
    // departure boundary, without placing any of them in the new take.
    const auto prior=frame(9), departure=frame(10);
    VcrOrder begin{42,0,VcrOperation::begin};
    begin.camera.panoramic=1;begin.camera.eye={10.,2.,3.};
    pins.send(1,begin);
    pins.send(0,prior);
    pins.send(4,RecordedCameraPose{12,{4.,5.,6.},{1.,0.,0.},1,0});
    pins.run(*tap);
    assert(pins.outputs[3].empty());
    assert(pins.take<std::uint64_t>(2)==prior);
    nodus_tensor_destroy(prior);
    pins.send(0,departure);
    pins.send(4,RecordedCameraPose{13,begin.camera.eye,{1.,0.,0.},1,0});
    pins.run(*tap);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::begin);
    order=pins.take<VcrOrder>(3);
    assert(order.operation==VcrOperation::frame && order.camera.frame_order==13 && order.sequence==1);
    nodus_tensor_destroy(order.pixels);
    assert(pins.take<std::uint64_t>(2)==departure);
    nodus_tensor_destroy(departure);
    tap->shutdown();

    // A dedicated recorder has no display attached. The one-slot record FIFO
    // admits begin and the held departure frame on successive turns.
    auto sink=std::unique_ptr<ITool>(make_vcr_tap());
    MemoryInputArchive sink_settings(saved.bytes);
    assert(sink->deserialize(sink_settings));
    house_test::Ports single;
    single.available[3]=true;
    single.access.connected=[](void*,int pin)->int32_t{return pin!=2;};
    single.access.can_publish=[](void* host,int pin,int count)->int32_t {
        auto& ports=*static_cast<house_test::Ports*>(host);
        return ports.available[pin] && ports.outputs[pin].size()+count<=1;
    };
    const auto queued=frame(14);
    single.send(0,queued);
    single.send(4,RecordedCameraPose{14,begin.camera.eye,{1.,0.,0.},1,0});
    single.run(*sink);
    assert(single.inputs[0].size()==1);
    single.send(1,begin);
    single.run(*sink);
    assert(single.take<VcrOrder>(3).operation==VcrOperation::begin);
    single.run(*sink);
    order=single.take<VcrOrder>(3);
    assert(order.operation==VcrOperation::frame && order.camera.frame_order==14 && order.sequence==1);
    nodus_tensor_destroy(order.pixels);
    single.send(1,VcrOrder{42,0,VcrOperation::finish});
    single.run(*sink);
    assert(single.take<VcrOrder>(3).operation==VcrOperation::finish);
    sink->shutdown();
}
