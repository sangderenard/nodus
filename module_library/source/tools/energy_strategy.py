"""The energy controller's strategy, as a Python chip whose pinout is its API.

Each tick it is told (a) the utility's service rate, (b) the registered
plant's fuel price and measured specific fuel consumption, (c) the city's
supply offer (rate and the load it covers), (d) the estate load, and the
fuel on hand. It (e) decides the supply mode:

* 0 grid: the city carries the estate; the plant is idle;
* 1 parallel: the plant runs at its economic loading, synchronised behind
  the recloser, the city carries the rest;
* 2 island: the recloser is opened, the plant carries the whole estate
  through the backbone, and the city is shut out,

with hysteresis so a price within the band does not toggle the recloser.
It burns fuel at the plant's own consumption and keeps the price it assumed
for every litre. When the drums fall below their refill mark it raises a
resupply call; (f) when the call is answered it is told the market price
actually paid and the litres delivered, and it records the cost of its
error: litres burned since the last delivery times the difference between
the price paid and the price it assumed when it chose to burn them.
"""
import pcb

GRID, PARALLEL, ISLAND = 0, 1, 2
HYSTERESIS = .05      # a cheaper source must win by 5 % to change mode
ECONOMIC_LOAD = .80   # the plant's economic loading in parallel
OM_PER_KWH = .02      # plant maintenance per kWh, in the same currency


def _step(period_s, service_rate, fuel_price, l_per_kwh, plant_kw, offer_rate, offer_kw, load_w,
          fuel_l, refill_l, resupply_answered, market_price, delivered_l,
          mode, assumed_l, assumed_cost, burned_l, error_sum, answered_seen):
    load_kw = max(0., load_w)/1e3
    grid_rate = service_rate
    if offer_rate > 0. and load_kw <= offer_kw:
        grid_rate = min(grid_rate, offer_rate)
    plant_rate = fuel_price*l_per_kwh+OM_PER_KWH
    have_fuel = fuel_l > refill_l*.25
    cheaper = plant_rate < grid_rate*(1.-HYSTERESIS if mode == GRID else 1.+HYSTERESIS)
    if not (have_fuel and plant_kw > 0. and cheaper):
        mode = GRID
    elif load_kw <= plant_kw*.90:
        mode = ISLAND
    else:
        mode = PARALLEL
    plant_kw_out = load_kw if mode == ISLAND else plant_kw*ECONOMIC_LOAD if mode == PARALLEL else 0.
    grid_kw = load_kw-plant_kw_out
    burn = plant_kw_out*period_s/3600.*l_per_kwh
    fuel_l = max(0., fuel_l-burn)
    burned_l += burn
    assumed_l += burn
    assumed_cost += burn*fuel_price
    need = int(fuel_l < refill_l)
    last_error = 0.
    if resupply_answered and not answered_seen:
        assumed_price = assumed_cost/assumed_l if assumed_l > 0. else market_price
        last_error = burned_l*(market_price-assumed_price)
        error_sum += last_error
        fuel_l += max(0., delivered_l)
        assumed_l = assumed_cost = burned_l = 0.
    answered_seen = int(bool(resupply_answered))
    return (int(mode), plant_kw_out*1e3, grid_kw*1e3, grid_rate, plant_rate, fuel_l, need, last_error,
            error_sum, int(mode), assumed_l, assumed_cost, burned_l, error_sum, answered_seen)


def strategy(period_s, service_rate, fuel_price, l_per_kwh, plant_kw, offer_rate, offer_kw, load_w,
             fuel_l, refill_l, resupply_answered, market_price, delivered_l,
             mode, assumed_l, assumed_cost, burned_l, error_sum, answered_seen):
    return _step(period_s, service_rate, fuel_price, l_per_kwh, plant_kw, offer_rate, offer_kw, load_w,
                 fuel_l, refill_l, resupply_answered, market_price, delivered_l,
                 mode, assumed_l, assumed_cost, burned_l, error_sum, answered_seen)


def strategy_card(board: str):
    f64 = lambda meaning: pcb.Signal("f64", rate_hz=1., meaning=meaning)    # noqa: E731
    flag = lambda meaning: pcb.Signal("bool", rate_hz=1., meaning=meaning)  # noqa: E731
    pins = (pcb.Pin("period_s", "in", f64("seconds")),
            pcb.Pin("service_rate", "in", f64("a: utility service cost per kWh")),
            pcb.Pin("fuel_price", "in", f64("b: registered plant fuel price per litre")),
            pcb.Pin("l_per_kwh", "in", f64("b: registered plant litres per kWh")),
            pcb.Pin("plant_kw", "in", f64("b: registered plant rating, kW")),
            pcb.Pin("offer_rate", "in", f64("c: city supply offer per kWh")),
            pcb.Pin("offer_kw", "in", f64("c: load the offer covers, kW")),
            pcb.Pin("load_w", "in", f64("d: estate load, W")),
            pcb.Pin("fuel_l", "in", f64("fuel on hand, L")),
            pcb.Pin("refill_l", "in", f64("refill mark, L")),
            pcb.Pin("resupply_answered", "in", flag("f: resupply delivered")),
            pcb.Pin("market_price", "in", f64("f: market price paid per litre")),
            pcb.Pin("delivered_l", "in", f64("f: litres delivered")),
            pcb.Pin("mode_out", "out", f64("e: 0 grid, 1 parallel, 2 island")),
            pcb.Pin("plant_w", "out", f64("e: plant dispatch, W")),
            pcb.Pin("grid_w", "out", f64("e: grid import, W")),
            pcb.Pin("grid_rate", "out", f64("price the grid is judged at")),
            pcb.Pin("plant_rate", "out", f64("price the plant is judged at")),
            pcb.Pin("fuel_left_l", "out", f64("fuel on hand after burn, L")),
            pcb.Pin("resupply_needed", "out", flag("call for resupply")),
            pcb.Pin("last_error", "out", f64("f: cost of error at last resupply")),
            pcb.Pin("error_total", "out", f64("f: cumulative cost of error")),
            pcb.Pin("mode", "state", f64("held mode")),
            pcb.Pin("assumed_l", "state", f64("litres burned at assumed prices")),
            pcb.Pin("assumed_cost", "state", f64("their assumed cost")),
            pcb.Pin("burned_l", "state", f64("litres since last delivery")),
            pcb.Pin("error_sum", "state", f64("cumulative cost of error")),
            pcb.Pin("answered_seen", "state", flag("delivery edge seen")))
    chip = pcb.Chip("strategy", "python", pins, source="energy_strategy:strategy")
    return pcb.Machine(board.replace("/", "."), [pcb.Board("card", [chip])])


def export_strategy_card(board: str, destination):
    """Write the strategy card's Nodus row descriptor and table class; return the paths the package names."""
    import pathlib

    destination = pathlib.Path(destination)
    folder = destination / "energy-strategy"
    machine = strategy_card(board)
    pcb.check_python_chips(machine)
    descriptor, = pcb.write_python_rows(machine, folder)
    storage = {"bool": "uint8", "i32": "int32", "i64": "int64", "f64": "float64"}
    chip = machine.chips()["strategy"]
    fields = [f"field {pin.name} {storage[pin.signal.element]} {pin.signal.lanes}" for pin in chip.pins]
    schema = folder / "strategy-card.class.txt"
    schema.write_text("nodus.table-class.v1\nclass EnergyStrategy\n" + "\n".join(fields) + "\n", encoding="utf-8")
    return {"board": board, "class": schema.relative_to(destination).as_posix(),
            "descriptor": descriptor.relative_to(destination).as_posix()}
