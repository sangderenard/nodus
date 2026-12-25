"""Human labels for directed portal ordinals in a laid house's map export."""
from collections import defaultdict
import math
import shlex


COMPASS = (
    "North", "North North East", "North East", "East North East",
    "East", "East South East", "South East", "South South East",
    "South", "South South West", "South West", "West South West",
    "West", "West North West", "North West", "North North West",
)


def readable(name):
    return name.replace("_", " ").title()


def local_floor(floors, point):
    # Select the local support at the opening instead of the center of an
    # entire irregular room or garden. Distance is measured to its rectangle.
    def distance(surface):
        origin, u, v = surface
        delta = [point[i] - origin[i] for i in (0, 2)]
        axes = [[end[i] - origin[i] for i in (0, 2)] for end in (u, v)]
        closest = [origin[0], origin[2]]
        for axis in axes:
            length = sum(x * x for x in axis)
            if length:
                t = min(1., max(0., sum(a * b for a, b in zip(delta, axis)) / length))
                closest = [a + t * b for a, b in zip(closest, axis)]
        return math.hypot(point[0] - closest[0], point[2] - closest[1], point[1] - origin[1])

    def center(surface):
        return tuple((surface[1][i] + surface[2][i]) / 2 for i in range(3))

    return min(floors, key=lambda s: (distance(s), math.dist(center(s), point))) if floors else None


def floor_center(surface, point):
    return tuple((surface[1][i] + surface[2][i]) / 2 for i in range(3)) if surface else point


def floor_boundary(surface, point):
    if surface is None:
        return None
    origin, u, v = surface
    opposite = tuple(u[i] + v[i] - origin[i] for i in range(3))
    center = floor_center(surface, point)
    candidates = []
    for a, b in ((origin, u), (u, opposite), (opposite, v), (v, origin)):
        tx, tz = b[0] - a[0], b[2] - a[2]
        length = math.hypot(tx, tz)
        if not length:
            continue
        t = min(1., max(0., ((point[0] - a[0]) * tx + (point[2] - a[2]) * tz) / length**2))
        distance = math.hypot(point[0] - a[0] - t * tx, point[2] - a[2] - t * tz)
        nx, nz = -tz / length, tx / length
        if nx * (a[0] - center[0]) + nz * (a[2] - center[2]) < 0:
            nx, nz = -nx, -nz
        candidates.append((distance, nx, nz))
    return min(candidates) if candidates else None


def load_portal_catalog(path):
    rooms, floors, edges, hinges = [], defaultdict(list), [], {}
    door = None
    heading = 0.
    with path.open(encoding="utf-8") as stream:
        for line in stream:
            key = line.partition(" ")[0]
            if key not in {"map_place", "map_surface", "map_edge", "door", "hinge", "map_heavens"}:
                continue
            fields = shlex.split(line)
            if key == "map_place":
                rooms.append(fields[1])
            elif key == "map_surface":
                coords = tuple(map(float, fields[1:10]))
                floors[rooms[-1]].append((coords[:3], coords[3:6], coords[6:9]))
            elif key == "map_edge":
                coords = tuple(map(float, fields[4:]))
                edges.append((fields[1], fields[2], fields[3], coords))
            elif key == "door":
                door = fields[1]
            elif key == "hinge" and door:
                hinges[door] = tuple(map(float, fields[5:8]))
            elif key == "map_heavens":
                heading = math.radians(float(fields[2]))

    ids = {name: index for index, name in enumerate(rooms)}
    groups = defaultdict(list)
    for portal, (name, a, b, coords) in enumerate(edges):
        threshold = coords[:3]
        start, end = (coords[3:6], coords[6:9]) if len(coords) >= 10 else (threshold, threshold)
        floor_a, floor_b = local_floor(floors[a], start), local_floor(floors[b], end)
        center_a, center_b = floor_center(floor_a, start), floor_center(floor_b, end)
        dx, dz = end[0] - start[0], end[2] - start[2]
        if math.hypot(dx, dz) < 1e-6:
            dx, dz = center_b[0] - center_a[0], center_b[2] - center_a[2]
        if name in hinges:
            hinge = hinges[name]
            tx, tz = threshold[0] - hinge[0], threshold[2] - hinge[2]
            if math.hypot(tx, tz) > 1e-6:
                # The leaf's tangent determines the wall normal. The floors
                # determine which of its two directions leaves the room.
                nx, nz = -tz, tx
                if nx * dx + nz * dz < 0:
                    nx, nz = -nx, -nz
                dx, dz = nx, nz
        elif len(coords) < 10:
            candidates = []
            boundary_a, boundary_b = floor_boundary(floor_a, start), floor_boundary(floor_b, end)
            if boundary_a:
                candidates.append(boundary_a)
            if boundary_b:
                distance, nx, nz = boundary_b
                candidates.append((distance, -nx, -nz))
            if candidates:
                distance, nx, nz = min(candidates)
                if distance < .3:
                    dx, dz = nx, nz
        bearing = (math.atan2(-dx, dz) + heading) % math.tau
        sector = round(bearing / (math.tau / 16)) % 16
        for source, destination, point, direction in ((a, b, start, sector), (b, a, end, (sector + 8) % 16)):
            # Facing the named compass direction, project onto the observer's
            # right axis. Increasing projection gives left-to-right order.
            angle = direction * math.tau / 16 - heading
            lateral = -math.cos(angle) * point[0] - math.sin(angle) * point[2]
            groups[(source, direction)].append((lateral, portal, destination, name, point))

    catalog = {}
    for (source, direction), openings in groups.items():
        for ordinal, (_, portal, destination, name, point) in enumerate(sorted(openings), 1):
            catalog[(ids[source], portal)] = dict(
                source_name=readable(source), destination_name=readable(destination),
                direction=COMPASS[direction], doorway=ordinal, portal_name=readable(name),
                portal_threshold=point,
            )
    return catalog
