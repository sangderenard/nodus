"""flux_spring_step: the FluxSpring graph layout step as a Nodus row, compiled through Turing for CPU (LLVM) and GPU.

The physics of ``GpuResidentBoundSpringSimulation.step`` (``gpu_resident_bound_spring.py``) with Torch replaced by
AbstractTensor and the host-side choices replaced by columns, so the whole step is one function over arrays:

* the FluxSpring pump on edges and nodes (``dpsi = D0 psi``, ``q = w_e mix(raw, tanh raw)``, ``s = D0^T q``);
* edge springs whose stiffness rises with the edge's flux;
* repulsion through a neighbour table ``neighbors[n, k]`` (with ``self_rows[n, k]``, each node's own index) with weights ``neighbor_weight[n, k]`` (zero for self and
  padding). An all-pairs table gives the exact small-graph repulsion; a sampled table gives the large-graph one;
* the schedule pulse as per-edge columns: ``edge_pulse`` (active * pulse) drives flux and contracts rest length,
  ``edge_yank`` (2 hz impulse pulse active) yanks along the edge;
* the adaptive time step from the previous largest speed, damping, and the boundary sphere.

Unoccupied capacity is not state: ``node_weight`` 0 keeps a node where it is.
"""

from src.common.tensors.abstraction import AbstractTensor


def flux_spring_step(
    position,          # [n, 3] float64
    velocity,          # [n, 3]
    psi,               # [n] node potential
    rest,              # [e] current rest length
    base_rest,         # [e] resident rest length
    edge_source,       # [e] int64
    edge_target,       # [e] int64
    edge_weight,       # [e] edge membership
    edge_pulse,        # [e] schedule pulse on the edge (active * pulse), 0 without a schedule
    edge_yank,         # [e] schedule yank impulse on the edge, 0 without a schedule
    node_weight,       # [n] node occupancy and repulsion membership
    input_mask,        # [n] 1 on input nodes
    input_phase,       # [n]
    neighbors,         # [n, k] int64
    self_rows,         # [n, k] int64: each row's own index, k times
    neighbor_weight,   # [n, k]
    dt,                # nominal step
    elapsed,           # nominal clock
    spring_stiffness,
    repulsion_strength,
    damping,
    target_max_velocity,
    min_dt_scale,      # min = max = 1 turns the adaptive step off
    max_dt_scale,
    schedule_contraction,
    contraction_response,  # 1 - exp(-hz dt)
    boundary_radius,
    node_count,        # n, at least 1
):
    # Adaptive step from the completed previous state.
    speed = (velocity * velocity).sum(dim=1).sqrt()
    largest = speed.max().clamp_min(1.0e-6)
    step = dt * (target_max_velocity / largest).clamp(min_dt_scale, max_dt_scale)

    # FluxSpring pump.
    psi_next = psi * (1.0 - dt * 0.08)
    psi_next = AbstractTensor.where(input_mask > 0.0, (elapsed * 1.7 + input_phase).sin(), psi_next)
    edge_raw = psi_next[edge_target] - psi_next[edge_source] + 0.35 * edge_pulse
    edge_activation = (edge_raw.tanh() * 0.55 + edge_raw * 0.45) * edge_weight
    node_flux = psi.zeros_like()
    node_flux = AbstractTensor.scatter(node_flux, edge_source, -edge_activation, dim=0)
    node_flux = AbstractTensor.scatter(node_flux, edge_target, edge_activation, dim=0)
    psi_next = psi_next + (node_flux.tanh() * 0.55 + node_flux * 0.45) * (dt * 0.7 / node_count)

    # Rest length relaxes toward the scheduled contraction.
    target_rest = base_rest * (1.0 - schedule_contraction * edge_pulse)
    rest_next = rest + (target_rest - rest) * contraction_response

    # Edge springs, stiffened by flux, and the schedule's yank.
    displacement = position[edge_source] - position[edge_target]
    length = (displacement * displacement).sum(dim=1).sqrt().clamp_min(1.0e-6)
    direction = displacement / length.unsqueeze(1)
    flux_stiffness = edge_activation.abs().tanh() * 0.25 + 1.0
    magnitude = spring_stiffness * (length - rest_next) * edge_weight * flux_stiffness + edge_yank
    edge_force = direction * magnitude.unsqueeze(1)
    force = position.zeros_like()
    force = AbstractTensor.scatter(force, edge_source, -edge_force, dim=0)
    force = AbstractTensor.scatter(force, edge_target, edge_force, dim=0)

    # Repulsion through the neighbour table.
    apart = position[self_rows] - position[neighbors]
    distance2 = (apart * apart).sum(dim=2).clamp_min(1.0e-4)
    push = apart * (neighbor_weight / distance2).unsqueeze(2)
    force = force + repulsion_strength * push.sum(dim=1)

    # Integrate occupied nodes; the rest keep their state.
    occupied = (node_weight > 0.0).unsqueeze(1)
    force = AbstractTensor.where(occupied, force, 0.0)
    new_velocity = (velocity + force * step) * (-damping * step).exp()
    new_position = position + new_velocity * step
    new_velocity = AbstractTensor.where(occupied, new_velocity, velocity)
    new_position = AbstractTensor.where(occupied, new_position, position)

    # Boundary sphere: a node outside is put back on it and loses its outward speed.
    radius = (new_position * new_position).sum(dim=1).sqrt().unsqueeze(1)
    normal = new_position / radius.clamp_min(1.0e-6)
    escaped = radius > boundary_radius
    outward = (new_velocity * normal).sum(dim=1).unsqueeze(1).clamp_min(0.0)
    new_position = AbstractTensor.where(escaped, normal * boundary_radius, new_position)
    new_velocity = AbstractTensor.where(escaped, new_velocity - outward * normal, new_velocity)

    return new_position, new_velocity, psi_next, rest_next


__all__ = ["flux_spring_step"]
