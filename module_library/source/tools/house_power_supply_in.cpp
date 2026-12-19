// house_power_supply_in: the house power machine, the supply law's inputs (house/house_power_core.cpp).
// Settings: the machine's structure, magic 'HPWR'.
#include "house/house_power_core.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_house_power(studio::machines::PowerStage::supply_in))
