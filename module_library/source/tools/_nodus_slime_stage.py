"""Slime law board. One RK4 stage of a requested step; the seated native law is a row of the same table.

The classical RK4 of ``src.common.dt_system.integrator.RK4Integrator`` split at its four law evaluations: the table runs
this row once a pass, a law row (its own, in the same table) answers between two calls, so each stage's derivatives come
from the law row in the same tick. State lives in the table's byte fields, nothing here:
    state    the step's start x0 (5 rows of ``lanes`` doubles, packed to the active lanes) and, after the last stage,
             the advanced state
    rk_x     the point the law is asked at this stage
    rk_d     the derivatives the law gave at the last stage's point (5 rows: dx, dy, dvx, dvy, dfill)
    rk_acc   k1 + 2 k2 + 2 k3 + k4 so far
    rk_stage evaluations asked so far (0 when the step is asked)
"""

import numpy as np

_PARTICLES = 65536


def _rows(buffer, lanes):
    return np.frombuffer(buffer, np.float64, 5 * lanes).reshape(5, lanes)


def _into(field, rows):
    out = bytearray(field)
    out[:rows.nbytes] = np.ascontiguousarray(rows, np.float64).tobytes()
    return bytes(out)


def stage(state, rk_x, rk_d, rk_acc, lanes, rk_stage, step_s):
    x0 = _rows(state, lanes)
    if rk_stage == 0:
        point, acc = x0, np.zeros_like(x0)
    else:
        k = _rows(rk_d, lanes)
        if rk_stage == 4:
            acc = _rows(rk_acc, lanes) + k
            advanced = x0 + (step_s / 6.0) * acc
            if not np.isfinite(advanced).all():
                raise FloatingPointError("Slime law produced non-finite state")
            peak_speed = max(float(np.hypot(*x0[2:4]).max()), float(np.hypot(*advanced[2:4]).max()))
            return (_into(state, advanced), bytes(rk_x), bytes(rk_acc), 0, 1, 0, 0, 0, peak_speed)
        acc = _rows(rk_acc, lanes) + (k if rk_stage == 1 else 2.0 * k)
        point = x0 + (0.5 if rk_stage < 3 else 1.0) * step_s * k
    batch = lanes == _PARTICLES
    return (bytes(state), _into(rk_x, point), _into(rk_acc, acc), rk_stage + 1, 0, 1, 0 if batch else 1, 1 if batch else 0, 0.0)
