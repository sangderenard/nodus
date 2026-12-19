// house_power_close: the house power machine, trips, panels, feeders after the rooms (house/house_power_core.cpp).
// Settings: the machine's structure, magic 'HPWR'.
#include "house/house_power_core.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_house_power(studio::machines::PowerStage::close))
