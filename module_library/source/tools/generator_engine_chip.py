"""The generator set's engine as a Python chip: Engine Sim on the panel's card.

The chip runs the generator-set engine (engines.py, a tank and a generator
head on the crank) one period per call. The pinout is the API:

    in     period_s     seconds this call advances
    in     start        the start contact (1 run, 0 stop)
    in     demand_w     the load the house asks the head for, watts at rated volts
    state  engine       the whole live sim as engine_state's span
    state  requested    the start contact as last seen (the starter's edge)

    out    rpm, crank_angle_deg, running, phase_v, line_v, frequency_hz,
           output_w, fuel_frac

The state pin carries the sim: each call restores the span into the chip's
own sim object, steps it, and packs it back. The load is negotiated inside
Engine Sim (generator_head.py); nothing outside pushes torque onto the crank.
"""

from __future__ import annotations

import math
import os

os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

import numpy as np

GENSET_ENGINE = "genset-420cc-ohv-single-5500w-split-phase"
#: the estate plant: the C18 with its 480Y/277 V three-phase head, on the backbone at the plant pad-mount
PLANT_ENGINE = "cat-c18-industrial-diesel-500kw-three-phase"

_SIMS: dict[str, tuple] = {}


def _sim(engine_id: str):
    """The chip's own sim object and the engine's span layout."""
    held = _SIMS.get(engine_id)
    if held is None:
        from engine_abi import engine_graph_abi
        from engine_cycle_sim import EngineCycleSim
        from engines import get

        engine = get(engine_id)
        sim = EngineCycleSim(engine)
        sim.stop()
        held = _SIMS[engine_id] = (sim, engine_graph_abi(engine))
    return held


def state_doubles(engine_id: str = GENSET_ENGINE) -> int:
    """The length of the ``engine`` state pin, in doubles."""
    _sim_object, abi = _sim(engine_id)
    return int(abi.state_stride)


def _step(engine_id, period_s, start, demand_w, engine, requested, demand_var=0.0):
    import engine_state

    sim, abi = _sim(engine_id)
    span = np.frombuffer(bytes(engine), dtype="<f8").copy()
    if span.size != abi.state_stride:
        raise ValueError(f"engine state pin holds {span.size} doubles, not {abi.state_stride}")
    if np.any(span):
        engine_state.unpack(sim, abi, span)
    else:
        # an empty card: the engine as built, stopped
        from engine_cycle_sim import EngineCycleSim
        from engines import get

        sim = EngineCycleSim(get(engine_id))
        sim.stop()
        _SIMS[engine_id] = (sim, abi)
    seconds = float(period_s)
    if not (math.isfinite(seconds) and seconds >= 0.0):
        raise ValueError("Invalid generator period")
    start = bool(start)
    was = bool(requested)
    if start and not was:
        sim.engage_starter()
    elif was and not start:
        sim.starter.release()
        sim.state.ignition_cut = True
    sim.generator_demand_w = max(0.0, float(demand_w)) if math.isfinite(float(demand_w)) else 0.0
    sim.generator_demand_var = float(demand_var) if math.isfinite(float(demand_var)) else 0.0
    if seconds > 0.0 and (start or sim.state.rpm > 0.0):
        sim.step(min(seconds, 0.1))
    state = sim.state
    running = start and not state.cranking and not state.stalled and not state.ignition_cut and state.rpm > 0.0
    head = sim.generator_head.reading
    out = np.zeros(abi.state_stride, dtype="<f8")
    engine_state.pack(sim, abi, out)
    fuel = float(getattr(sim, "_drivetrain_out", {}).get("fuel_fill_frac", 1.0))
    return (float(state.rpm), float(state.crank_angle_deg), int(running), float(head.phase_v),
            float(head.line_v), float(head.frequency_hz), float(head.output_w), fuel,
            out.tobytes(), int(start), float(head.output_var))


def split_phase_genset(period_s, start, demand_w, engine, requested):
    """The 420 cc genset with its 5.5 kW 120/240 V split-phase head."""
    return _step(GENSET_ENGINE, period_s, start, demand_w, engine, requested)[:10]


def three_phase_plant(period_s, start, demand_w, demand_var, engine, requested):
    """The estate plant: the C18 with its 500 kW 480Y/277 V three-phase head. Its load is what the plant's
    coupling row dispatches: real and reactive power, which the head delivers at the speed the crank turns."""
    *outputs, var = _step(PLANT_ENGINE, period_s, start, demand_w, engine, requested, demand_var)
    rpm, angle, running, phase_v, line_v, hz, output_w, fuel, state, seen = outputs
    return rpm, angle, running, phase_v, line_v, hz, output_w, var, fuel, state, seen


def generator_card(board: str, engine_id: str = GENSET_ENGINE):
    """The panel's card: one board carrying the engine chip, its pinout the chip's API. The plant's chip also
    takes a reactive demand and reports the vars its head delivers."""
    import pcb

    plant = engine_id == PLANT_ENGINE
    f64 = lambda meaning: pcb.Signal("f64", rate_hz=60., meaning=meaning)    # noqa: E731
    flag = lambda meaning: pcb.Signal("bool", rate_hz=60., meaning=meaning)  # noqa: E731
    pins = (pcb.Pin("period_s", "in", f64("seconds")),
            pcb.Pin("start", "in", flag("start contact")),
            pcb.Pin("demand_w", "in", f64("watts at rated volts")),
            *((pcb.Pin("demand_var", "in", f64("vars at rated volts, lagging positive")),) if plant else ()),
            pcb.Pin("rpm", "out", f64("crank rpm")),
            pcb.Pin("crank_angle_deg", "out", f64("degrees")),
            pcb.Pin("running", "out", flag("running")),
            pcb.Pin("phase_v", "out", f64("volts")),
            pcb.Pin("line_v", "out", f64("volts")),
            pcb.Pin("frequency_hz", "out", f64("hertz")),
            pcb.Pin("output_w", "out", f64("watts")),
            *((pcb.Pin("output_var", "out", f64("vars")),) if plant else ()),
            pcb.Pin("fuel_frac", "out", f64("tank fraction")),
            pcb.Pin("engine", "state", pcb.Signal("f64", state_doubles(engine_id), 1, 60., "engine state span")),
            pcb.Pin("requested", "state", flag("start contact seen")))
    source = "generator_engine_chip:" + ("three_phase_plant" if plant else "split_phase_genset")
    chip = pcb.Chip("engine", "python", pins, source=source)
    return pcb.Machine(board.replace("/", "."), [pcb.Board("card", [chip])])


def export_generator_card(engine_id: str, board: str, destination):
    """Write the card's Nodus row descriptor and table class; return the paths the package names."""
    import pathlib

    import pcb

    if engine_id not in (GENSET_ENGINE, PLANT_ENGINE):
        raise ValueError(f"A generator card runs {GENSET_ENGINE} or {PLANT_ENGINE}, not {engine_id}")
    destination = pathlib.Path(destination)
    folder = destination / ("plant-engine" if engine_id == PLANT_ENGINE else "generator-engine")
    machine = generator_card(board, engine_id)
    pcb.check_python_chips(machine)
    descriptor, = pcb.write_python_rows(machine, folder)
    storage = {"bool": "uint8", "i32": "int32", "i64": "int64", "f64": "float64"}
    chip = machine.chips()["engine"]
    fields = [f"field {pin.name} {storage[pin.signal.element]} {pin.signal.lanes}" for pin in chip.pins]
    schema = folder / "engine-card.class.txt"
    schema.write_text("nodus.table-class.v1\nclass GeneratorEngine\n" + "\n".join(fields) + "\n", encoding="utf-8")
    return {"board": board, "class": schema.relative_to(destination).as_posix(),
            "descriptor": descriptor.relative_to(destination).as_posix()}
