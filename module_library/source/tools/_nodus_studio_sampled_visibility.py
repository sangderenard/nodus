"""Geometry Filter chip using the retained Spectral ray pipeline."""

from pathlib import Path
from time import monotonic, sleep

import numpy as np

from _spectral_kernels import RayTracer
from camera_designer.studio_response_lineage import sampled_instance_hits
from camera_designer.studio_transport_parity import studio_pixel_rays
from material_db import MAX_SPECTRAL_BANDS, MaterialDatabase


class Scene:
    def __init__(self, folder, mesh, layout):
        self.layout = np.frombuffer(layout, "<f8").reshape(-1, 18).copy()
        self.mesh = np.frombuffer(mesh, "<f4").reshape(-1, 6)
        pbr = np.fromfile(folder / "pbr.f32", dtype="<f4").reshape(-1, 16)
        db = MaterialDatabase()
        self.material_ids = np.asarray([
            db.register(str(i), dict(albedo=row[:3].tolist(), roughness=float(row[3]),
                metallic=float(row[4]), transmission=float(row[5]), ior=float(row[6]),
                opacity=float(row[7])))
            for i, row in enumerate(pbr)
        ], np.int32)
        self.frequencies = np.array([299792458. / 587.5618e-9])
        self.materials = db.build_mat_buf(freq_hz=self.frequencies)
        self.pose_data = None
        self.allowed_data = None
        self.high = None
        self.tracer = None

    def prepare(self, pose_data, high, allowed):
        if self.pose_data == pose_data and self.high == high and self.allowed_data == allowed:
            return
        self.tracer = None
        self.pose_data = None
        poses = np.frombuffer(pose_data, "<f4").reshape(-1, 4, 4)
        ranges = self.layout[:, :6].astype(np.int64)
        first, count, detail_first, detail_count, pose_idx, material = ranges.T
        if high:
            first = np.where(detail_count > 0, detail_first, first)
            count = np.where(detail_count > 0, detail_count, count)
        # SDL hides inventory and unlit glyphs with a collapsed pose.
        model = poses[pose_idx]
        enabled = np.frombuffer(allowed, np.uint8)
        count = np.where(enabled & np.any(model[:, :3, :3], axis=(1, 2)), count, 0)
        capacity = int(count.sum() // 3)
        vertices = np.empty((capacity, 3, 3), dtype=np.float64)
        normals = np.empty((capacity, 3), dtype=np.float64)
        owners = np.empty(capacity, dtype=np.int32)
        materials = np.empty(capacity, dtype=np.int32)
        transforms = self.layout[:, 9:].reshape(-1, 3, 3)
        origins = self.layout[:, 6:9]
        used = 0
        for i in np.flatnonzero(count):
            xyz = self.mesh[first[i]:first[i]+count[i], :3].reshape(-1, 3, 3)
            world = (xyz @ transforms[i] + origins[i]) @ model[i, :3, :3] + model[i, 3, :3]
            normal = np.cross(world[:, 1] - world[:, 0], world[:, 2] - world[:, 0])
            length = np.linalg.norm(normal, axis=1)
            valid = length > 1e-12
            end = used + np.count_nonzero(valid)
            vertices[used:end] = world[valid]
            normals[used:end] = normal[valid] / length[valid, None]
            owners[used:end] = i
            materials[used:end] = self.material_ids[material[i]]
            used = end
        self.owners = owners[:used]
        self.tracer = (RayTracer(used, vertices[:used], normals[:used], materials[:used], self.materials,
            self.materials.size // (12 * MAX_SPECTRAL_BANDS), self.frequencies, 299792458.,
            np.zeros_like(self.frequencies)) if used else None)
        self.pose_data, self.high, self.allowed_data = pose_data, high, allowed

    def view(self, view_data):
        if self.tracer is None:
            return bytes(len(self.layout))
        x, y, z, dx, dy, dz, fov, width, height, _ = np.frombuffer(view_data, "<f8")
        width, height = int(width), int(height)
        # The Studio pinhole helper uses a square gate. Crop its center to
        # match the viewport aspect while preserving the vertical field of view.
        edge = max(width, height)
        field = np.degrees(2 * np.arctan(edge / height * np.tan(np.radians(fov) / 2)))
        eye, directions = studio_pixel_rays({
            "eye_m": (x, y, z), "target_m": (x+dx, y+dy, z+dz), "fov_degrees": field,
        }, (edge, edge))
        top, left = (edge-height)//2, (edge-width)//2
        directions = directions[top:top+height, left:left+width].reshape(-1, 3)
        self.tracer.submit_rays(np.repeat(eye[None, :], len(directions), axis=0),
                                directions, max_bounces=1)
        mask = np.zeros(len(self.layout), dtype=np.uint8)
        deadline = monotonic() + 60
        while True:
            in_flight = self.tracer.in_flight_count()
            records = self.tracer.drain_records_slim()
            mask[sampled_instance_hits(records, self.owners)] = 1
            if not in_flight and not len(records["kind"]):
                return mask.tobytes()
            if monotonic() >= deadline:
                raise RuntimeError("Spectral visibility sample did not finish")
            if not len(records["kind"]):
                sleep(.001)


_scene = None


def sample(folder, mesh, layout, poses, view, allowed):
    global _scene
    if len(layout) > 1:
        _scene = Scene(Path(folder.decode("utf-8")), mesh, layout)
    if _scene is None:
        raise ValueError("Blueprint geometry must arrive before Camera samples")
    _scene.prepare(poses, bool(np.frombuffer(view, "<f8")[-1]), allowed)
    return _scene.view(view)
