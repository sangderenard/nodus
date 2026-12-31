#pragma once
// A camera's own spool (owner, 2026-12-30: "you can make the camera wifi a spooler itself not just a means of sending
// results back"): the row "camera_spool" on the camera's Wi-Fi card. Every requester's photo orders (photo_order.h) wait
// here, in the camera, and go to its shutter one at a time, round robin over the requesters; each picture goes back to
// the requester that ordered it. A requester may order while the camera is exposing.
//
// Two requesters may use the same ticket, so an order leaves under the spool's own serial and its picture returns under
// the ticket it came with. An order the spool has no room for stays in its requester's cable.
#include "photo_order.h"
#include "row_settings.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
// The spool as its monitors see it: orders waiting, whether the shutter has one, and the pictures that came back with an
// image and without one.
struct CameraSpoolState {
    std::int64_t waiting{}, exposing{}, taken{}, failed{};
    bool operator==(const CameraSpoolState&) const = default;
};

// The settings (magic 'HCSP', version 1): how many requesters (1 to 8), and how many orders each may have waiting.
struct CameraSpoolSettings {
    std::int64_t requesters{1}, capacity{256};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCSP"), 1) && w(requesters)(capacity).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        CameraSpoolSettings s;
        if (!house::open_settings(r, house::magic("HCSP"), 1) || !r(s.requesters)(s.capacity).ok ||
            s.requesters < 1 || s.requesters > 8 || s.capacity < 1 || s.capacity > 4096) return false;
        *this = s;
        return true;
    }
};
// Pins for n requesters: [0, n) order_i in (a photo order's tensor); n shutter out (the same); n+1 photo in (PhotoTaken);
// [n+2, 2n+2) taken_i out (PhotoTaken); 2n+2 state out (CameraSpoolState).
ITool* make_camera_spool();
}  // namespace studio::machines
