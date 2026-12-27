import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import house_photos


def png(width, height, text):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (house_photos.MARK + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            b"".join(chunk(b"tEXt", key.encode() + b"\0" + value.encode()) for key, value in text.items()) +
            chunk(b"IDAT", zlib.compress(b"\0" * (height * (1 + 3 * width)))) + chunk(b"IEND", b""))


def control(machine, name, center, normal):
    axes = "1 0 0 0 1 0"
    return (f'face_control "{machine}" "{name}" "GAIN" "" "" 0 {" ".join(map(str, center))} {axes} '
            f'{" ".join(map(str, normal))} 0.01 0.02 0 0 0 0 1 1 0 0 -1\n')


class Photos(unittest.TestCase):
    def test_controls_are_where_the_picture_shows_them(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            (folder / "map.txt").write_text(
                control("lab/rack/amp", "amp.gain", (4., 1.1, 2.), (0, 0, 1)) +      # on the photographed plane
                control("lab/rack/amp", "amp.deep", (4.2, 1., 1.), (0, 0, 1)) +      # a metre behind it
                control("lab/rack/amp", "amp.back", (4., 1., 1.9), (0, 0, -1)) +     # on the other side
                control("lab/rack/amplifier", "other", (4., 1., 2.), (0, 0, 1)) +    # another machine
                control("lab/rack/amp", "amp.far", (9., 1., 2.), (0, 0, 1)), encoding="utf-8")   # outside
            (folder / "lab.rack.amp.front.png").write_bytes(png(1000, 500, {
                "name": "lab/rack/amp", "title": "amp", "side": "front", "place": "4 1 2 0",
                "metres-per-pixel": "0.001", "distance": "3"}))
            (folder / "broken.png").write_bytes(b"not a picture")
            (folder / "stranger.png").write_bytes(png(10, 10, {"title": "no place"}))
            album = house_photos.Album(folder, folder / "map.txt")
            photo, = album.photos()
            self.assertEqual((photo["file"], photo["title"], photo["width"], photo["height"]), ("lab.rack.amp.front.png", "amp", 1000, 500))
            self.assertEqual({c["id"]: c["at"] for c in photo["controls"]},
                             {"amp.gain": [.5, .3, .01, .04], "amp.deep": [.65, .5, .0075, .03]})
            self.assertEqual(album.photos(), [photo])

    def test_a_turned_side(self):
        # A side facing +x: its right hand is toward -z.
        photo = {"name": "m", "yaw": 90., "middle": [0., 1., 0.], "width": 100, "height": 100, "scale": .01, "distance": 5.}
        c = {"machine": "m", "center": [0., 1.25, -.25], "normal": [1., 0., 0.], "half": [.05, .05]}
        self.assertEqual(house_photos.place(photo, c), [.75, .25, .05, .05])

    def test_the_cameras_one_can_look_through(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            (folder / "map.txt").write_text(
                control("studio/camera", "studio/camera/studio-camera.button_finder", (5., 1., 4.), (0, 0, 1)) +
                control("studio/camera", "studio/camera/other", (5., 2., 4.), (0, 0, 1)), encoding="utf-8")
            (folder / "camera-heads.txt").write_text(
                '"studio/camera" "studio/camera/head" 5 1 3.8 0 0 -1\n"studio/gone" "studio/gone/head" 1 1 1 0 0 1\n', encoding="utf-8")
            controls = house_photos.read_controls(folder / "map.txt")
            camera, = house_photos.standing_cameras(folder / "camera-heads.txt", controls)   # one without a button is not offered
            self.assertEqual((camera["name"], camera["eye"], camera["direction"]), ("studio/camera", [5., 1., 3.8], [0., 0., -1.]))
            self.assertEqual((camera["press"]["center"], camera["press"]["normal"]), ([5., 1., 4.], [0., 0., 1.]))
            self.assertEqual(house_photos.standing_cameras(folder / "none.txt", controls), [])

    def test_no_album_yet(self):
        self.assertEqual(house_photos.Album(Path("nowhere-at-all")).photos(), [])

    def test_living_map_lists_authored_controls_without_photos(self):
        import house_objects

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "map.txt"
            path.write_text(
                'map_place "lab"\n'
                'photo_subject "lab/vcr" "Lab VCR" "front" ' + "0 " * 12 + '1 5 6 "lab"\n' +
                control("lab/vcr", "vcr.power", (4., 1., 2.), (0, 0, -1))
                    .replace('"GAIN" "" ""', '"POWER" "power" "on"')
                    .replace('0.01 0.02 0', '0.01 0.02 1') +
                control("lab/vcr", "unbound", (4., 1., 2.), (0, 0, 1)),
                encoding="utf-8")
            controls = house_photos.read_controls(path)
            house = house_objects.living_map(house_objects.read(path), controls)
        machine = house["world"]["objects"][1]
        self.assertEqual(machine["extensions"]["machine-sim"]["controls"], [
            {"id": "vcr.power", "label": "POWER", "action": "on", "drag": False, "rear": True}])

    def test_the_object_list(self):
        import house_objects
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "map.txt"
            box = " ".join(["0"] * 12)
            path.write_text('map_place "lab"\nmap_surface 0 0 0\nmap_place "hall"\nmap_edge "lab_hall" "lab" "hall" 1 2 3\n'
                            f'photo_subject "lab/rack" "Rack A" "front" {box} 1 5 6 "lab"\n'
                            f'photo_subject "lab/rack/amp" "amp" "rear" {box} 2 5 6 9 1 ""\n'
                            f'photo_subject "lab/rack/amp" "amp" "front" {box} 2 5 6 9 1 "lab"\n', encoding="utf-8")
            house = house_objects.read(path)
            self.assertEqual((house["rooms"], house["doors"]), (["lab", "hall"], [[0, 1]]))
            self.assertEqual([(o["object"], o["title"], o["of"], o["side"], o["room"]) for o in house["objects"]],
                             [(0, "Rack A", "", "front", 0), (2, "amp", "Rack A", "front", 0)])
            self.walked(house_objects.living_map(house))

    def walked(self, house):
        """The house's map, walked by the reader the Dungeon Master and the Living Data cursor use."""
        reader = Path(__file__).resolve().parents[2] / "turing/examples/meowdoku"
        if not (reader / "living_data_query.py").is_file():
            self.skipTest("no Turing checkout beside this one")
        sys.path.insert(0, str(reader))
        try:
            from living_data_query import GraphView
        finally:
            sys.path.remove(str(reader))
        for layer in ("layout", "world"):
            view = GraphView(house, layer)
            links = {(e["source"], e["target"], e["relationship"]) for e in view.edges}
            self.assertEqual(links, {("house:room:lab", "house:room:hall", "door"), ("house:room:hall", "house:room:lab", "door"),
                                     ("house:room:lab", "house", "contained-by"), ("house:room:hall", "house", "contained-by"),
                                     ("house:machine:lab/rack", "house:room:lab", "contained-by"),
                                     ("house:machine:lab/rack/amp", "house:machine:lab/rack", "contained-by")})
            self.assertTrue(all(view.node(i)["known"] for i in view.nodes))
        self.assertEqual(view.nodes["house:machine:lab/rack/amp"]["sides"], [{"object": 2, "side": "front", "middle": [0., 0., 0.], "yaw": 0.}])


if __name__ == "__main__":
    unittest.main()
