#pragma once

#include "generic_object.h"

namespace nodus::oop {

inline constexpr std::size_t text_adventure_choices = 8;
inline constexpr std::size_t text_adventure_label_bytes = 96;
inline constexpr std::size_t text_adventure_detail_bytes = 512;

// The faculty's class binding. It can own an object or view a table's
// existing TableObject using GenericObject's shared-storage constructor.
const ClassBinding& text_adventure_binding();

} // namespace nodus::oop
