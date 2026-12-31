"""The garage's dyno cell as a Python chip: Engine Sim, with a drum under each axle, on the desk console's card.

One call advances the cell by one period. The pinout is the API:

    in     period_s     seconds this call advances
    in     <control>    one flag for each control of the console (KNOBS, BUTTONS, STOP): 1 on the turn it is pressed
    out    readings     READOUT, in its order, as doubles
    state  engine       the whole live sim as engine_state's span
    state  held         what of the cell that span does not carry (HELD): the pull's step and what it puts back, the
                        two held speeds, the speed controllers and the idle control

A press of a knob steps it one detent up, and from its top back to its bottom; a held speed's bottom is no hold. The
gear is asked of Engine Sim's own shift. During a pull only STOP is taken: the pull has the throttle, the gears and
the brakes, and puts them back itself.

The absorbers' temperatures are what dyno_brakes.EddyCurrentBrake would settle at if it kept absorbing the power it is
absorbing now; Engine Sim's brakes are torques and have no temperature.
"""
from __future__ import annotations

import math
import os

os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

import numpy as np

#: the first engine of Engine Sim's own list: a Jeep's six, for a four-wheel-drive dyno
CELL_ENGINE = "amc-258-jeep-i6"
#: how the garage's cell sets Engine Sim up: a drum under each axle
CELL = {"object": "EngineCycleSim", "dyno_drums": 2}
#: the readings of Engine Sim's cell shown at the desk: fields of engine_cycle_sim.EngineCycleState. A drum's road
#: speed is its rpm on its radius (the readout's sum, not a reading of its own).
READINGS = ("rpm", "dyno_rpm", "dyno_torque_nm", "dyno_absorbed_kw", "dyno_rear_rpm", "dyno_front_rpm",
            "dyno_rear_torque_nm", "dyno_front_torque_nm", "dyno_rear_absorbed_kw", "dyno_front_absorbed_kw",
            "dyno_pull_state", "dyno_pull_peak_torque_nm", "dyno_pull_peak_torque_rpm", "dyno_pull_peak_power_kw",
            "dyno_pull_peak_power_rpm")
#: what the desk reads of each absorber, which Engine Sim does not have
PER_AXLE = ("absorber_temperature_front_k", "absorber_temperature_rear_k")
#: the knobs' settings as the cell has them now, and whether the engine runs
SETTINGS = ("brake_target_rpm", "brake_load_nm", "front_brake_load_nm", "throttle", "throttle_target_rpm",
            "gear_index", "axle_sync", "running")
READOUT = READINGS + PER_AXLE + SETTINGS
#: (name, label, the cell's setting, low, high, one detent, unit); the gear's top is the engine's own last gear
KNOBS = (("target", "HOLD RPM", "brake_target_rpm", 0., 9000., 500., "rpm"),
         ("load", "BRAKE LOAD", "brake_load_nm", 0., 3000., 100., "N*m"),
         ("front_load", "FRONT LOAD", "front_brake_load_nm", 0., 3000., 100., "N*m"),
         ("throttle", "THROTTLE", "throttle", 0., 1., .1, ""),
         ("throttle_target", "THROTTLE RPM", "throttle_target_rpm", 0., 9000., 500., "rpm"),
         ("gear", "GEAR", "gear_index", 0., 5., 1., ""))
#: (name, label, what it does to the cell, latched). START and PULL call the cell; RELEASE sets both held speeds to
#: None, which is the cell's manual control; SYNC gears the two drums together.
BUTTONS = (("start", "START", {"object": "EngineCycleSim", "command": "engage_starter"}, False),
           ("sync", "4WD SYNC", {"object": "EngineCycleSim", "setting": "axle_sync"}, True),
           ("pull", "PULL", {"object": "EngineCycleSim", "command": "start_wot_dyno_pull"}, False),
           ("release", "RELEASE", {"object": "EngineCycleSim", "clear": ["brake_target_rpm", "throttle_target_rpm"]},
            False))
#: STOP calls the cell's stop(): the crank is brought to rest, the starter reset and a pull ended. The desk's stop also
#: puts the gearbox in neutral and closes the throttle, or the drums would turn the engine over.
STOP = {"object": "EngineCycleSim", "command": "stop"}
CONTROLS = tuple(k[0] for k in KNOBS) + tuple(b[0] for b in BUTTONS) + ("stop",)
SPEEDS = ("brake_target_rpm", "throttle_target_rpm")      # settings whose bottom is None

PULL_STATES = (None, "settle", "shift", "pulling")
SHIFT_STATES = (None, "clutch_out", "clutch_in")
#: the held pin's columns; -1 is None where a column can be None
HELD = ("pull", "shift", "saved", "saved_throttle", "saved_brake_nm", "saved_front_brake_nm", "saved_gear",
        "saved_inertia", "brake_target_rpm", "throttle_target_rpm", "brake_integral", "brake_was_active",
        "throttle_integral", "throttle_was_active", "idle_map_integral")

_CELL: list = []
#: the last cell at rest that a call gave back as it was handed: its two state pins and its readings
_REST: list = []


def absorber(axle: str):
    """The eddy-current absorber on `axle`'s drums, sized for a road car at the wheels (house_lab.dyno_train)."""
    from dyno_brakes import EddyCurrentBrake

    return EddyCurrentBrake(identity=f"chassis-dyno-eddy-current-{axle}", peak_torque_nm=3000., critical_rpm=1200.)


def _new_sim():
    from engine_cycle_sim import EngineCycleSim
    from engines import get

    sim = EngineCycleSim(get(CELL_ENGINE))
    sim.dyno_drums = CELL["dyno_drums"]
    sim.stop()
    return sim


def _stepped_sim():
    """A cell to restore a saved state into. Engine Sim makes some of its parts (the bay's air, the catalyst, the last
    firings) on its first step, so it is stepped once for them to be there."""
    sim = _new_sim()
    sim.engage_starter()
    sim.step(1. / 60.)
    return sim


def _cell():
    """The chip's own sim object, the engine's span layout and the two absorbers."""
    if not _CELL:
        from engine_abi import engine_graph_abi
        from engines import get

        abi = engine_graph_abi(get(CELL_ENGINE))
        _CELL[:] = [_stepped_sim(), abi, {axle: absorber(axle) for axle in ("front", "rear")}]
    return _CELL


def state_doubles() -> int:
    """The length of the ``engine`` state pin, in doubles."""
    return int(_cell()[1].state_stride)


def _held(sim):
    saved = sim._dyno_pull_saved
    none = lambda v: -1. if v is None else float(v)    # noqa: E731
    dyno = sim.dyno
    return np.array([PULL_STATES.index(sim._dyno_pull_state), SHIFT_STATES.index(sim._quick_shift_state),
                     saved is not None, *(saved or (0., 0., 0., 0)), none(sim._dyno_pull_saved_drum_inertia),
                     none(sim.brake_target_rpm), none(sim.throttle_target_rpm), dyno._brake_integral,
                     dyno._brake_was_active, dyno._throttle_integral, dyno._throttle_was_active,
                     sim.ecu._idle_map_integral], dtype="<f8")


def _hold(sim, held):
    h = dict(zip(HELD, held.tolist()))
    none = lambda v: None if v < 0. else v             # noqa: E731
    sim._dyno_pull_state = sim.state.dyno_pull_state = PULL_STATES[int(h["pull"])]
    sim._quick_shift_state = SHIFT_STATES[int(h["shift"])]
    sim._dyno_pull_saved = ((h["saved_throttle"], h["saved_brake_nm"], h["saved_front_brake_nm"],
                             int(h["saved_gear"])) if h["saved"] else None)
    sim._dyno_pull_saved_drum_inertia = none(h["saved_inertia"])
    sim.brake_target_rpm, sim.throttle_target_rpm = none(h["brake_target_rpm"]), none(h["throttle_target_rpm"])
    sim.dyno._brake_integral, sim.dyno._throttle_integral = h["brake_integral"], h["throttle_integral"]
    sim.dyno._brake_was_active, sim.dyno._throttle_was_active = bool(h["brake_was_active"]), bool(h["throttle_was_active"])
    sim.ecu._idle_map_integral = h["idle_map_integral"]


def _turned(value, low, high, detent):
    """The next detent above `value`, or `low` from the top."""
    step = math.floor((value - low) / detent + 1e-6) + 1
    following = low + step * detent
    return low if following > high + 1e-9 else following


def _press(sim, name):
    """One control pressed."""
    if name == "stop":
        sim.stop()
        sim.throttle, sim.gear_index, sim.clutch_frac = 0., 0, 1.
        sim._quick_shift_state = None
        sim.brake_target_rpm = sim.throttle_target_rpm = None
        return
    if sim._dyno_pull_state is not None:
        return
    for knob, _label, setting, low, high, detent, _unit in KNOBS:
        if knob != name:
            continue
        if knob == "gear":
            now = sim._quick_shift_target_gear if sim._quick_shift_state else sim.gear_index
            sim._request_quick_shift(int(_turned(now, low, len(sim.engine.transmission.gear_ratios), detent)))
            return
        value = _turned(float(getattr(sim, setting) or 0.), low, high, detent)
        setattr(sim, setting, None if setting in SPEEDS and value <= low else value)
        return
    does = next(b[2] for b in BUTTONS if b[0] == name)
    if "command" in does:
        getattr(sim, does["command"])()
    for setting in does.get("clear", ()):
        setattr(sim, setting, None)
    if "setting" in does:
        setattr(sim, does["setting"], not getattr(sim, does["setting"]))


def _readout(sim, absorbers):
    from engine_cycle_sim import EXHAUST_TEMP_AMBIENT_K

    st = sim.state
    running = st.rpm > 0. and not (st.cranking or st.stalled or st.ignition_cut)
    values = {name: getattr(st, name) for name in READINGS}
    values["dyno_pull_state"] = PULL_STATES.index(st.dyno_pull_state)
    for axle, brake in absorbers.items():
        power_w = 1000. * getattr(st, f"dyno_{axle}_absorbed_kw")
        values[f"absorber_temperature_{axle}_k"] = EXHAUST_TEMP_AMBIENT_K + brake.rotor_temp_rise_k(power_w)
    values.update({name: getattr(sim, name) or 0. for name in SETTINGS if name != "running"}, running=running)
    return np.array([float(values[name]) for name in READOUT], dtype="<f8")


def dyno_cell(period_s, target, load, front_load, throttle, throttle_target, gear, start, sync, pull, release, stop,
              engine, held):
    """The cell, one period on."""
    return _step_cell(period_s, (target, load, front_load, throttle, throttle_target, gear, start, sync, pull,
                                 release, stop), engine, held)


def _step_cell(period_s, controls, engine, held):
    import engine_state

    seconds = float(period_s)
    if not (math.isfinite(seconds) and seconds >= 0.):
        raise ValueError("Invalid dyno cell period")
    pressed = dict(zip(CONTROLS, controls))
    engine, held, touched = bytes(engine), bytes(held), any(pressed.values())
    if _REST and not touched and _REST[0][:2] == (engine, held):
        return _REST[0][2], engine, held      # the same cell at rest: nothing in it to unpack, step or pack
    _sim, abi, absorbers = _cell()
    span = np.frombuffer(engine, dtype="<f8").copy()
    kept = np.frombuffer(held, dtype="<f8")
    if span.size != abi.state_stride or kept.size != len(HELD):
        raise ValueError(f"the dyno cell's state pins hold {span.size} and {kept.size} doubles, "
                         f"not {abi.state_stride} and {len(HELD)}")
    if np.any(span):
        sim = _sim
        engine_state.unpack(sim, abi, span)
        _hold(sim, kept)
    else:
        sim = _CELL[0] = _new_sim()      # an empty state span: the cell as built, its engine stopped
    for name in CONTROLS:
        if pressed[name]:
            _press(sim, name)
    turning = sim.state.rpm > 0. or sim.starter.engaged or sim._rear_drum_omega > 0. or sim._front_drum_omega > 0.
    moving = turning or sim._dyno_pull_state or sim._quick_shift_state
    if seconds > 0. and moving:
        sim.step(min(seconds, .1))
    out = np.zeros(abi.state_stride, dtype="<f8")
    engine_state.pack(sim, abi, out)
    results = _readout(sim, absorbers).tobytes(), out.tobytes(), _held(sim).tobytes()
    if not touched and not moving and results[1:] == (engine, held):
        _REST[:] = [(engine, held, results[0])]
    return results


CRYSTAL = "16 MHz"      # fitted on the card: the reference its timing card counts


def cell_card(name: str = "dyno-cell", parts: dict | None = None):
    """The console's card: one board with the cell chip. `parts` names the panel part of each control."""
    import pcb

    f64 = lambda lanes, meaning: pcb.Signal("f64", lanes, 1, 60., meaning)    # noqa: E731
    pins = (pcb.Pin("period_s", "in", f64(1, "seconds")),
            *(pcb.Pin(control, "in", pcb.Signal("bool", rate_hz=60., meaning="pressed")) for control in CONTROLS),
            pcb.Pin("readings", "out", f64(len(READOUT), "dyno readings")),
            pcb.Pin("engine", "state", f64(state_doubles(), "engine state span")),
            pcb.Pin("held", "state", f64(len(HELD), "pull and hold state")))
    chip = pcb.Chip("cell", "python", pins, source="dyno_cell_chip:dyno_cell",
                    settings={"xtal": True, "clock": CRYSTAL})
    return pcb.Machine(name, [pcb.Board("card", [chip])],
                       [pcb.Connector(control, f"cell.{control}", part, "panel-control")
                        for control, part in (parts or {}).items()])


def write_cell_class(machine, schema):
    storage = {"bool": "uint8", "f64": "float64"}
    fields = [f"field {pin.name} {storage[pin.signal.element]} {pin.signal.lanes}"
              for pin in machine.chips()["cell"].pins]
    schema.write_text("nodus.table-class.v1\nclass DynoCell\n" + "\n".join(fields) + "\n", encoding="utf-8")


def export_cell_card(board: str, destination):
    """Write the card's Nodus row descriptor and table class; return the paths the package names."""
    import pathlib

    import pcb

    destination = pathlib.Path(destination)
    folder = destination / "dyno-cell"
    machine = cell_card(board.replace("/", "."))
    pcb.check_python_chips(machine)
    descriptor, = pcb.write_python_rows(machine, folder)
    schema = folder / "cell-card.class.txt"
    write_cell_class(machine, schema)
    return {"board": board, "class": schema.relative_to(destination).as_posix(),
            "descriptor": descriptor.relative_to(destination).as_posix()}
