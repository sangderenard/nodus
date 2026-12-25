"""Managed-dt policy chip. The law board returns one measured simulation step."""

from src.common.dt_system.dt_controller import STController, Targets, step_with_dt_control_used
from src.common.dt_system.dt_scaler import Metrics

_controller = STController()
_targets = Targets(cfl=1.0, div_max=1.0, mass_max=1.0)


def steer(step_s, peak_speed, step_limit_s, reset):
    global _controller
    if reset:
        _controller = STController()
    if not step_s:
        return step_limit_s

    measured = Metrics(max_vel=peak_speed, max_flux=0.0, div_inf=0.0, mass_err=0.0,
                       dt_limit=step_limit_s, advanced_dt=step_s)

    def completed_step(_state, _dt):
        return True, measured

    _, next_dt, _ = step_with_dt_control_used(
        None, step_s, 1.0, _targets, _controller, completed_step, rollback=False)
    return float(next_dt)
