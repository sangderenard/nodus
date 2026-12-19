// house_power_rack_in: the house power machine, one rack strip's law inputs (house/house_power_core.cpp).
// Settings: the machine's structure, magic 'HPWR'.
#include "house/house_power_core.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_house_power(studio::machines::PowerStage::rack_in))
