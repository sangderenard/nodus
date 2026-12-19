// house_power_publish: the house power machine, the meter's reading, the service Norton and the generator request (house/house_power_core.cpp).
// Settings: the machine's structure, magic 'HPWR'.
#include "house/house_power_core.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_house_power(studio::machines::PowerStage::publish))
