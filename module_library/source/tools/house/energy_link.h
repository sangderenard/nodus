#pragma once
// The estate energy controller's link: the row between the controller's strategy chip and the house's wires, on the
// strategy's own board in the generator room's wall rack. Built in the machine target: it reads only its pins and its
// own board's fields.
//
// Ahead of the strategy chip each turn it puts what the controller is told into the chip's input fields: (a) the
// utility's service rate, (b) the plant's fuel price and its specific consumption, (c) the city's offer, (d) the estate
// load from the backbone's meter, and the fuel in the plant's day tank; and (f) a resupply when one arrives. From the
// chip's outputs (the turn before: the one-turn lag of a row ahead of its chip) it dispatches the plant and commands the
// recloser, and reports.
//
// The plant's coupling is grid-tied, so the recloser stays closed: an island decision dispatches the plant to carry
// the whole estate load with the city still connected, the exchange at the service point held near nothing. Opening
// the recloser waits for a plant that holds the estate's voltage itself.
#include "row_settings.h"

#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {
// The contract's terms and the plant's registration: what the controller starts from, and what a city or fuel
// supplier changes on its prices pin.
struct EnergyPrices {
    double service_rate{}, fuel_price{}, offer_rate{}, offer_kw{}, refill_l{}, registered_l_per_kwh{};
};
// A fuel resupply: the market price paid per litre and the litres delivered.
struct FuelDelivery { double market_price{}, delivered_l{}; };
struct EnergyReading {
    double mode{}, plant_w{}, grid_w{}, grid_rate{}, plant_rate{}, fuel_l{}, resupply_needed{}, last_error{},
        error_total{}, load_w{}, load_var{}, service_w{}, service_var{}, l_per_kwh{};
    // the plant as its coupling reported it
    double plant_rpm{}, plant_running{}, plant_synchronized{}, plant_frequency_hz{}, plant_output_w{},
        plant_output_var{}, plant_port_v{};
};
struct EnergyLinkSetup {
    EnergyPrices prices;
    double plant_kw{}, day_tank_l{};
    // The setup as the row saves it (magic 'HELK', version 1), for whoever lays the row; read back in energy_link.cpp.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HELK"), 1) && w(prices)(plant_kw)(day_tank_l).ok;
    }
};
// Pins: 0 the backbone's meter (BackboneMeter), 1 the plant's reading (PlantReading), 2 prices (EnergyPrices),
// 3 resupply (FuelDelivery); 4 the plant's dispatch (PlantDispatch), 5 the recloser (double, nonzero closed),
// 6 the controller's reading (EnergyReading).
// The row "energy_link", made with no arguments; its setting is the EnergyLinkSetup (prices, plant kW, day tank litres).
ITool* make_energy_link();
}
