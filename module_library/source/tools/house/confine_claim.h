#pragma once
// A machine's claim on the space inside it: "within these bounds, contact and the picture are mine". The machine sends it on
// its own cables to the walker and to the renderer, when its own events say so (a door shut, an interior turned on), and
// sends it again with nothing held to give the space back. Power alone claims nothing.
//
// One F64 tensor: machine, contact, picture, the low corner x y z, the high corner x y z, the first of its panel_screens and
// how many it has. While contact is held, who is inside stands on the machine's ground alone (Confine, walk_world.h). While
// the picture is held, its screens show what the machine drew: to an eye inside exactly as drawn, untouched by the
// camera's exposure; to an eye outside as light its faces give off. While it is not held the faces that look into the space
// show their own glass, as the machine draws it, and the others show nothing.
//
// The walker sends it ten: the eye's place, its yaw and pitch, the speed of its own steps along x and z, where its foot is, and
// how far it has gone over the machine's ground along x and z.
// The contact the machine solves goes to the walker, fourteen numbers a pass: machine, the foot's x z it was solved for, the
// height there, the ground's slope along x and z, its speed along x and z, how far the foot may go along +x, -x, +z and -z
// before a face too high to step on, and how far the walker had gone when it was solved.
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace studio::machines {
struct ConfineClaim {
    int machine{};
    bool contact{}, picture{};
    std::array<double,3> low{}, high{};
    int first_panel{}, panels{};
    static constexpr std::size_t numbers=11;
    static std::optional<ConfineClaim> of(const std::vector<double>& v) {
        if (v.size()!=numbers) return {};
        ConfineClaim c{int(v[0]),v[1]!=0.,v[2]!=0.,{v[3],v[4],v[5]},{v[6],v[7],v[8]},int(v[9]),int(v[10])};
        for (std::size_t k=0;k<3;++k) if (!(c.low[k]<=c.high[k])) return {};
        return c;
    }
    bool holds(const std::array<double,3>& at) const {
        for (std::size_t k=0;k<3;++k) if (at[k]<low[k] || at[k]>high[k]) return false;
        return true;
    }
    bool has_panel(int k) const { return k>=first_panel && k<first_panel+panels; }
};
// The numbers of an F64 tensor of one or two dimensions. The handle is used up.
inline std::vector<double> claim_numbers(std::uint64_t handle) {
    NodusTensorDesc desc{};
    std::vector<double> out;
    if (nodus_tensor_describe(handle,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_F64 && desc.rank>=1 && desc.rank<=2) {
        out.resize(std::size_t(desc.shape[0]*(desc.rank==2?desc.shape[1]:1)));
        const auto bytes=std::int64_t(out.size()*sizeof(double));
        if (nodus_tensor_read(handle,0,out.data(),bytes)!=bytes) out.clear();
    }
    nodus_tensor_destroy(handle);
    return out;
}
} // namespace studio::machines
