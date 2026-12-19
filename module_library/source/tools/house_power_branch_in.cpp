// house_power_branch_in: the house power machine, one room feed's volts and ground-fault check (house/house_power_core.cpp).
// Settings: the machine's structure, magic 'HPWR'.
#include "house/house_power_core.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_house_power(studio::machines::PowerStage::branch_in))
