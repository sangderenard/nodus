"""Verify the wire layout and REST delivery independently of the house lay."""
from __future__ import annotations

from contextlib import closing
import gzip
import http.client
import json
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from house_remote import DECISION, PAGE_SIZE, RESULT, PLAYBACK_PRESENTED, PLAYBACK_TRIGGER, PLAYBACK_EVENT, OBJECT_REQUEST, HAL_ORDER, HAL_REPLY, GEOMETRY_HEADER, BROWSER_PREVIEW_JOIN, BROWSER_PREVIEW_GRANT, BROWSER_PREVIEW_PROGRAM, decode_browser_preview_grant, GeometryDelivery, GraphTransport, DataPort, decode_page, decode_result, handler_for, map_identities, archived_route, native_belongings, native_map_state
import house_remote
from house_play_gateways import GatewayDirectory
from house_play_identity import Portal
from house_text_terminal import PROGRESS, replies
from portal_catalog import load_portal_catalog
from http.server import ThreadingHTTPServer


class TransportFixture:
    def __init__(self, page, result):
        self.page = page
        self.results = {71: result}
        self.failure = None
        self.display = None
        self.display_sequence = 0
        self.respawns = {}
        self.portal_catalog = {}
        self.lock = threading.Lock()
        self.requests = []
        self.ports = {"playback_presented": None, "playback_trigger": None}
        self.published = []

    def publish(self, port, packet):
        self.published.append((port, packet))
        return True

    def submit(self, ticket, room, portal):
        self.requests.append((ticket, room, portal))
        return 202

    def respawn(self, ticket):
        self.respawns[ticket] = {"ticket":ticket,"result":0,"display_sequence":self.display_sequence}
        return 202


class RemoteTransportTest(unittest.TestCase):
    def test_registered_gateway_preserves_the_browser_authority_for_join_and_text(self):
        fixture = TransportFixture(None, None)
        portal = Portal("https://play.example")
        terminal = house_remote.TextTerminal(18761, seated=True)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            registry = root / "gateways.json"
            with (
                ThreadingHTTPServer(("127.0.0.1", 0), handler_for(
                    fixture, root, portal=portal, text_terminal=terminal)) as world,
                ThreadingHTTPServer(("127.0.0.1", 0), handler_for(
                    fixture, root, portal=portal, gateways=GatewayDirectory(registry, 0))) as front,
            ):
                registry.write_text(json.dumps({"house": world.server_port}), encoding="utf-8")
                servers = (world, front)
                for server in servers:
                    threading.Thread(target=server.serve_forever, daemon=True).start()
                try:
                    with closing(http.client.HTTPConnection("127.0.0.1", front.server_port, timeout=3)) as connection:
                        for origin, extra, status, error in (
                            ("https://direct.example:8766", {}, 503, "No live player graph"),
                            ("https://play.example", {"X-Speaktome-Front-Host": "play.example"}, 503,
                             "No live player graph"),
                            ("https://unrelated.example", {}, 403, "Same-origin HTTPS required"),
                        ):
                            with self.subTest(origin=origin):
                                headers = {"Host": "direct.example:8766", "Origin": origin,
                                           "Content-Type": "application/json", **extra}
                                connection.request("POST", "/instances/house/api/live/join", body="{}",
                                                   headers=headers)
                                response = connection.getresponse()
                                self.assertEqual(response.status, status)
                                self.assertEqual(json.loads(response.read()), {"error": error})
                                connection.request("POST", "/instances/house/api/play/text",
                                                   body='{"command":"look","session":""}',
                                                   headers=headers)
                                response = connection.getresponse()
                                expected = (403, error) if status == 403 else (400, "Invalid player session")
                                self.assertEqual(response.status, expected[0])
                                self.assertEqual(json.loads(response.read()), {"error": expected[1]})
                finally:
                    for server in servers:
                        server.shutdown()

    def test_text_gateway_is_capability_gated_and_rejects_cross_origin_commands(self):
        fixture = TransportFixture(None, None)
        for terminal in (None, house_remote.TextTerminal(18761)):
            with tempfile.TemporaryDirectory() as folder:
                server = ThreadingHTTPServer(("127.0.0.1", 0),
                    handler_for(fixture, Path(folder), text_terminal=terminal))
                thread = threading.Thread(target=server.serve_forever, daemon=True)
                thread.start()
                connection = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=3)
                try:
                    connection.request("GET", "/api/play")
                    response = connection.getresponse()
                    self.assertEqual(json.loads(response.read()), {"shaders": False, "text": terminal is not None})
                    connection.request("POST", "/api/play/text", body='{"command":"look"}',
                        headers={"Content-Type":"application/json", "Origin":"https://unrelated.example"})
                    response = connection.getresponse()
                    self.assertEqual(response.status, 404 if terminal is None else 403)
                    response.read()
                finally:
                    connection.close()
                    server.shutdown()
                    server.server_close()
                    thread.join()

    def test_text_terminal_preserves_native_progress_and_final_reply(self):
        reader, writer = socket.socketpair()
        with reader, writer:
            for ticket, text in ((7 | PROGRESS, b"Waiting for narration."), (7, b"You face the terminal.")):
                writer.sendall(struct.pack("<QQ16384s", 16392, ticket, text))
            self.assertEqual(list(replies(reader, 7)), [
                {"text": "Waiting for narration.", "done": False},
                {"text": "You face the terminal.", "done": True},
            ])

    def test_open_slots_come_from_the_keyed_native_map(self):
        def packet(occupied):
            values = [0.] * (14 + 4 * 7)
            values[3], values[12], values[13] = occupied, 4., 2.
            values.extend([float(0x31434d48), 1., 0.])
            return struct.pack("<8sIIIIQQ", b"NFRM001\0", 2, 1, 0, 0, len(values) * 8, len(values)) + \
                struct.pack(f"<{len(values)}d", *values)

        self.assertEqual(house_remote.native_new_player_slots({"playback_events": None}, packet(1.)), 3)
        self.assertEqual(house_remote.native_new_player_slots({"playback_events": None}, packet(4.)), 0)
        self.assertIsNone(house_remote.native_new_player_slots({}, packet(1.)))

    def test_no_fitted_seat_is_offered_without_a_portal(self):
        import hashlib
        fixture = TransportFixture(None, None)
        fixture.ports["playback_events"] = SimpleNamespace(socket=object())
        fixture.geometry_delivery = SimpleNamespace(packets=[b"geometry"])
        fixture.browser_actor_sessions = {}
        state = [0.] * (14 + 16 * 69)
        state[3], state[12], state[13] = 1., 16., 64.
        state.extend([float(0x31434d48), 2., 0., 8., 4.])
        fixture.map_state_packet = (
            struct.pack("<8sIIIIQQ", b"NFRM001\0", 2, 1, 0, 0, len(state)*8, len(state))
            + struct.pack(f"<{len(state)}d", *state)
        )
        with tempfile.TemporaryDirectory() as folder:
            server = ThreadingHTTPServer(("127.0.0.1", 0),
                handler_for(fixture, Path(folder), True))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            client = http.client.HTTPConnection("127.0.0.1", server.server_port)
            try:
                client.request("GET", "/api/play")
                reply = client.getresponse()
                offer = json.loads(reply.read())
                self.assertEqual((offer["public_slots"], offer["reserved_slots"]), (0,0))
                credential = "01"*32
                identity = "web-live-"+hashlib.sha256(bytes.fromhex(credential)).hexdigest()[:32]
                request = {"identity": identity, "credential": credential}
                for extra, headers, status in (
                    ({"guest": True}, {}, 403),
                    ({"reserve": True}, {}, 403),
                    ({"reserve": True}, {"Cookie":"test-account=valid"}, 403),
                ):
                    client.request("POST", "/api/live/join", json.dumps(request | extra), headers)
                    reply = client.getresponse()
                    self.assertEqual(reply.status,status)
                    reply.read()
                packets = [struct.unpack_from("<Q", raw, 120)[0] for port, raw in fixture.published
                           if port == "playback_events"]
                self.assertEqual(packets,[])
            finally:
                client.close()
                server.shutdown()
                server.server_close()

    def test_native_actor_health_is_a_public_observation(self):
        fixture=TransportFixture({"room":3,"exits":[]},decode_result(RESULT.pack(71,3,9,1,1,71,2,2,1,3,1)))
        fixture.ports["avatar_health"]=None
        fixture.avatar_health={2:{"actor":2,"volume_fraction":.6,"pressure":.3,"unconscious":True},
                               3:{"actor":3,"volume_fraction":1.,"pressure":1.,"unconscious":False}}
        identity_bytes=16
        state=[0.] * 14
        state[3],state[12],state[13]=3,4,identity_bytes
        for identity in (b"Player",b"Resident",b"NN-1",b""):
            state.extend([0.] * 5)
            state.extend(identity.ljust(identity_bytes,b"\0"))
        body=struct.pack(f"<{len(state)}d",*state)
        fixture.map_state_packet=struct.pack("<8sIIIIQQ",b"NFRM001\0",2,1,0,0,len(body),len(state))+body
        with tempfile.TemporaryDirectory() as folder:
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(fixture,Path(folder),"admin-token",True))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                connection.request("GET","/api/map/health")
                reply=connection.getresponse()
                self.assertEqual(reply.status,200)
                self.assertEqual(json.loads(reply.read()),{"actors":[{**fixture.avatar_health[2],"identity":"NN-1"}]})
                connection.request("GET","/api/decisions")
                reply=connection.getresponse()
                self.assertTrue(json.loads(reply.read())["avatar_health"])
            finally:
                connection.close();server.shutdown();server.server_close();thread.join()
    def test_public_game_needs_no_token_and_leaves_hal_and_admin_to_the_house(self):
        fixture=TransportFixture({"room":3,"exits":[]},decode_result(RESULT.pack(71,3,9,1,1,71,2,2,1,3,1)))
        with tempfile.TemporaryDirectory() as folder:
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(fixture,Path(folder),True))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                connection.request("GET","/")
                reply=connection.getresponse()
                self.assertEqual(reply.status,200)
                self.assertIn(b'<body data-public-game="true">',reply.read())
                connection.request("GET","/api/decisions")
                reply=connection.getresponse()
                self.assertEqual(reply.status,200)
                self.assertEqual(json.loads(reply.read())["room"],3)
                connection.request("POST","/api/decisions",body=json.dumps(dict(ticket=72,room=3,portal=9)))
                reply=connection.getresponse()
                self.assertEqual(reply.status,202)
                reply.read()
                self.assertEqual(fixture.requests,[(72,3,9)])
                connection.request("POST","/api/presented",body=json.dumps(dict(
                    identity="web-public",recording=71,frame=0,direction=[0.,0.,1.])))
                reply=connection.getresponse()
                self.assertEqual(reply.status,202)
                reply.read()
                before=list(fixture.requests)
                for method,path in (("POST","/api/backbone"),("POST","/api/environment/clock"),("POST","/mcp/hal"),
                                    ("POST","/api/hal/navigation"),("GET","/api/hal/navigation/71")):
                    for passed_on in ({"X-Forwarded-For":"203.0.113.9"},{"Host":"house.example"},
                                      {"Origin":"https://elsewhere.example"}):
                        connection.request(method,path,body="{}" if method=="POST" else None,headers=passed_on)
                        reply=connection.getresponse()
                        self.assertEqual(reply.status,403,(path,passed_on))
                        reply.read()
                    if method=="GET":continue  # this fixture keeps no HAL replies to read
                    connection.request(method,path,body="{}")
                    reply=connection.getresponse()
                    self.assertNotEqual(reply.status,403,path)  # this machine's own call gets past the door
                    reply.read()
                self.assertEqual(fixture.requests,before)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_live_browser_controls_use_native_playback_fifo(self):
        import hashlib
        fixture=TransportFixture({"room":0,"exits":[]},{})
        fixture.ports.update(playback_events=None,data_map_state=None)
        fixture.browser_actor_sessions={}
        credential="01"*32
        identity="web-live-"+hashlib.sha256(bytes.fromhex(credential)).hexdigest()[:32]
        def map_packet(session=None):
            state=[0.]*14
            state[3],state[12],state[13]=(2 if session is not None else 1),2,64
            for occupant in (b"Player",identity.encode() if session is not None else b""):
                state.extend([0.,3.,7.,0.,8.]);state.extend(occupant.ljust(64,b"\0"))
            state.extend([0x31434d48,1,int(session is not None)])
            if session is not None:state.extend([1,session&0xffffffff,session>>32,1,7.,1.65,8.,0.,0.,1.])
            body=struct.pack(f"<{len(state)}d",*state)
            return struct.pack("<8sIIIIQQ",b"NFRM001\0",2,1,0,0,len(body),len(state))+body
        fixture.map_state_packet=map_packet()
        fixture.changed=threading.Condition(fixture.lock);fixture.generation=0
        fixture.geometry_delivery=GeometryDelivery()
        fixture.live_camera=lambda session,identity:GraphTransport.live_camera(
            SimpleNamespace(live_cameras=native_map_state(fixture.map_state_packet)[1] or {}),session,identity)
        inspector = SimpleNamespace(latest=lambda: (gzip.compress(b'{"id":"admitted-graph"}'), "1"))
        with tempfile.TemporaryDirectory() as folder:
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(fixture,Path(folder),True,inspector=inspector))
            thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            def post(path,body):
                connection.request("POST",path,body=json.dumps(body));reply=connection.getresponse();return reply.status,json.loads(reply.read())
            try:
                connection.request("GET","/api/decisions");reply=connection.getresponse();self.assertTrue(json.loads(reply.read())["browser_live"])
                body={"identity":identity,"credential":credential}
                self.assertEqual(post("/api/live/join",dict(body,credential="02"*32))[0],403)
                self.assertEqual(post("/api/live/join",dict(body,graph="other-graph"))[0],409)
                self.assertEqual(post("/api/render/volunteer",dict(body,mode=1))[0],400)
                self.assertFalse(fixture.published)
                status,result=post("/api/live/join",dict(body,graph="admitted-graph"));self.assertEqual(status,202)
                request_id=int(result["session"])
                port,packet=fixture.published.pop();self.assertEqual(port,"playback_events")
                self.assertEqual(PLAYBACK_EVENT.unpack(packet)[:7],(3,0,0,2**64-1,0.,0.,0.))
                self.assertEqual(PLAYBACK_EVENT.unpack(packet)[7].rstrip(b"\0").decode(),identity)
                self.assertEqual(struct.unpack_from("<Q",packet,112)[0],request_id)
                connection.request("GET",f"/api/live/state/{request_id}");reply=connection.getresponse();self.assertEqual(reply.status,202);reply.read()
                fixture.map_state_packet=map_packet(request_id)
                connection.request("GET",f"/api/live/state/{request_id}");reply=connection.getresponse();self.assertEqual(reply.status,200)
                camera=json.loads(reply.read());self.assertEqual(camera["eye"],[7.,1.65,8.]);self.assertEqual(camera["direction"],[0.,0.,1.]);self.assertEqual(camera["actor_slot"],1)
                status,retry=post("/api/live/join",dict(body,ticket=71,ordinal=4,direction=[0.,0.,1.]));self.assertEqual(status,202);self.assertEqual(retry["session"],result["session"])
                self.assertEqual(PLAYBACK_EVENT.unpack(fixture.published.pop()[1])[:7],(3,0,71,4,0.,0.,1.))
                body.update(session=result["session"],control=[1.,0.,0.,0.,0.,0.,16.,1.])
                self.assertEqual(post("/api/live/control",dict(body,credential="02"*32))[0],403)
                self.assertFalse(fixture.published)
                self.assertEqual(post("/api/live/control",body)[0],202)
                port,packet=fixture.published.pop();self.assertEqual(port,"playback_events")
                self.assertEqual(struct.unpack("<II64s8dQ",packet)[-1],request_id)
                # A slot of the inventory, 1 to 10, travels above the action flags; the finder's flag and a slot 11 do not.
                self.assertEqual(post("/api/live/control",dict(body,control=[0.,0.,0.,0.,0.,0.,10*128+32.,1.]))[0],202)
                self.assertEqual(struct.unpack("<II64s8dQ",fixture.published.pop()[1])[9],10*128+32.)
                # So does a carried item, from 16 up.
                self.assertEqual(post("/api/live/control",dict(body,control=[0.,0.,0.,0.,0.,0.,(16+388)*128.,1.]))[0],202)
                self.assertEqual(struct.unpack("<II64s8dQ",fixture.published.pop()[1])[9],(16+388)*128.)
                for flags in (64.,11*128.,15*128.,(16+2**20)*128.,128.5,-1.):
                    self.assertEqual(post("/api/live/control",dict(body,control=[0.,0.,0.,0.,0.,0.,flags,1.]))[0],400)
                self.assertFalse(fixture.published)
                self.live_socket(fixture,server.server_port,dict(identity=identity,credential=credential,session=result["session"]),
                                 request_id,map_packet(request_id))
                self.assertEqual(post("/api/live/leave",dict(body,ticket=123))[0],202)
                port,packet=fixture.published.pop();self.assertEqual(port,"playback_events")
                self.assertEqual(PLAYBACK_EVENT.unpack(packet)[:4],(5,0,123,2**64-1))
                self.assertIn(123,fixture.results);self.assertFalse(fixture.requests)
                self.assertEqual(post("/api/live/leave",dict(body,ticket=0))[0],202)
                self.assertEqual(PLAYBACK_EVENT.unpack(fixture.published.pop()[1])[:4],(5,0,0,2**64-1))
                self.assertNotIn(0,fixture.results)
            finally:
                connection.close();server.shutdown();server.server_close();thread.join()

    def live_socket(self,fixture,port,player,session,map_packet):
        with socket.create_connection(("127.0.0.1",port),timeout=5) as peer:
            peer.sendall(b"GET /api/live/ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         b"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n")
            stream=peer.makefile("rb")
            self.assertIn(b"101",stream.readline())
            headers=[]
            while (line:=stream.readline())!=b"\r\n":headers.append(line.strip())
            self.assertIn(b"Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",headers)
            def send(opcode,payload):
                mask=b"\1\2\3\4"
                size=bytes([0x80|len(payload)]) if len(payload)<126 else bytes([0x80|126])+struct.pack(">H",len(payload))
                peer.sendall(bytes([0x80|opcode])+size+mask+bytes(b^mask[i%4] for i,b in enumerate(payload)))
            def receive():
                first,size=stream.read(2)
                if size==126:size=struct.unpack(">H",stream.read(2))[0]
                return first&15,stream.read(size)
            send(1,json.dumps(player).encode())
            opcode,camera=receive()
            self.assertEqual((opcode,camera[:4]),(2,b"CAM1"))
            self.assertEqual(struct.unpack("<4sI6d",camera)[1:],(1,7.,1.65,8.,0.,0.,1.))
            # What the players carry: this page hears its own player's and nobody else's.
            v=[2,3,3, 1,2, 5,0,0, 0,9,0, 1,5,5, 2,9,7, 2,8,7]
            packet=struct.pack("<8sIIIIQQ",b"NFRM001\0",6,1,0,0,len(v)*8,len(v))+struct.pack(f"<{len(v)}q",*v)
            with fixture.lock:
                fixture.belongings=native_belongings(packet);fixture.generation+=1;fixture.changed.notify_all()
            opcode,told=receive()
            self.assertEqual((opcode,json.loads(told)),(1,{"belongings":{"selected":2,"slots":[0,9,0],"carried":[[9,7],[8,7]]}}))
            self.assertIsNone(native_belongings(packet[:-8]))
            send(2,struct.pack("<8d",1.,0.,3.,0.,0.,0.,2*128.,1.))
            keyframe=struct.pack("<4sIIIQQQQQ",b"SGD1",1,1,0,5,0,0,0,0)
            with fixture.lock:
                fixture.geometry_delivery.accept(keyframe);fixture.generation+=1;fixture.changed.notify_all()
            send(1,b'{"geometry_after":0}')
            self.assertEqual(receive(),(2,keyframe))
            deadline=time.monotonic()+5
            while not fixture.published and time.monotonic()<deadline:time.sleep(.01)
            name,packet=fixture.published.pop()
            self.assertEqual(name,"playback_events")
            self.assertEqual(struct.unpack("<II64s8dQ",packet)[3:],(1.,0.,3.,0.,0.,0.,2*128.,1.,session))
            send(8,b"")

    def test_browser_volunteer_relays_only_native_grant_and_frame(self):
        import base64
        fixture=TransportFixture({"room":0,"name":"Fixture","exits":[]}, {})
        fixture.browser_preview_grants={}
        fixture.browser_preview_frame=None
        with tempfile.TemporaryDirectory() as folder:
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(fixture,Path(folder),"fixture-token"))
            thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            auth={"Authorization":"Bearer fixture-token"}
            try:
                join_body=json.dumps({"identity":"web-fixture"})
                connection.request("POST","/api/render/volunteer",body=join_body)
                reply=connection.getresponse();self.assertEqual(reply.status,404);reply.read()   # no token asked; no volunteer port yet
                self.assertFalse(fixture.published)
                connection.request("GET","/api/decisions",headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,200);self.assertFalse(json.loads(reply.read())["browser_preview"])
                connection.request("POST","/api/render/volunteer",body=join_body,headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,404);reply.read()
                self.assertFalse(fixture.published)
                fixture.ports.update(browser_preview_join=None,browser_preview_grant=None,browser_preview_frame=None)
                connection.request("POST","/api/render/volunteer",body=join_body,headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,202);result=json.loads(reply.read())["result"]
                port,packet=fixture.published.pop();request_id,account,identity=BROWSER_PREVIEW_JOIN.unpack(packet)
                self.assertEqual(port,"browser_preview_join");self.assertEqual(account,1)
                self.assertEqual(identity.rstrip(b"\0"),b"web-fixture")
                connection.request("GET",result,headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,202);reply.read()
                control=bytes(range(128));bulk=bytes(reversed(range(128)))
                received,grant=decode_browser_preview_grant(BROWSER_PREVIEW_GRANT.pack(request_id,account,8769,1,control,bulk))
                self.assertEqual(received,request_id)
                with fixture.lock:fixture.browser_preview_grants[request_id]=(fixture.browser_preview_grants[request_id][0],grant)
                connection.request("GET",result,headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,200);body=json.loads(reply.read())
                self.assertEqual(body["program"],BROWSER_PREVIEW_PROGRAM)
                self.assertEqual(base64.b64decode(body["control_ticket"]),control)
                self.assertEqual(base64.b64decode(body["bulk_ticket"]),bulk)
                self.assertEqual(body["control_path"],"/ws/link/studio-preview/control")
                connection.request("GET","/api/render/volunteer/frame",headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,204);reply.read()
                fixture.browser_preview_frame=b"native frame bytes"
                connection.request("GET","/api/render/volunteer/frame",headers=auth)
                reply=connection.getresponse();self.assertEqual(reply.status,200);self.assertEqual(reply.read(),fixture.browser_preview_frame)
            finally:
                connection.close();server.shutdown();server.server_close();thread.join()

    def test_retained_route_requires_matching_native_map_identities(self):
        with tempfile.TemporaryDirectory() as folder:
            home=Path(folder)
            root=home/"vcr"
            take=root/"take-71"
            take.mkdir(parents=True)
            package="a"*64
            retained=home/"geometry-log"/"packages"/package
            retained.mkdir(parents=True)
            (retained/"render-package.manifest").write_text("studio-render-package 1\n")
            old_map=retained/"studio-property.sdl.txt"
            old_map.write_text('map_place "home"\nmap_place "garden"\nmap_edge "gate" "home" "garden"\n')
            current=home/"new-map.txt"
            current.write_text('map_place "home"\nmap_place "bay"\nmap_place "garden"\nmap_edge "gate" "home" "garden"\n')
            stream=home/"geometry-log"/"geometry-100"
            stream.mkdir()
            header=struct.pack("<4sIQ",b"SGAR",1,100)
            (stream/"packets.index").write_bytes(header+struct.pack("<QQQ",100,16,100))
            payload=(GEOMETRY_HEADER.pack(0x31444753,2,1,1,100,0,1,1,0)+bytes(72)
                     +struct.pack("<QQQ",1,5<<32,64)+package.encode())
            (stream/"packets.sgd").write_bytes(header+struct.pack("<Q",len(payload))+payload)
            (take/"panorama.json").write_text(json.dumps(dict(ticket=71,width=2,height=1,room=1,
                 eye=[1.,2.,3.],geometry_reference={"stream":"100","sequence":"100"})))
            (take/"panorama.webp").write_bytes(b"recorded panorama")
            (take/"decision.json").write_text(json.dumps(dict(ticket=71,request_room=0,request_portal=0)))
            result=decode_result(RESULT.pack(71,0,0,1,1,71,2,2,1,3,1))
            (take/"frames.rgba").write_bytes(bytes(16))
            self.assertTrue(archived_route(take,map_identities(old_map))[0])
            self.assertEqual(archived_route(take,map_identities(current)),(False,
                 {"source_name":"Home","destination_name":"Garden","portal_name":"gate"}))
            fixture=TransportFixture({},result)
            fixture.recording_route=lambda ticket:archived_route(root/f"take-{ticket}",map_identities(current))
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(fixture,root,None))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                connection.request("GET","/api/panorama/71")
                reply=connection.getresponse()
                self.assertEqual(reply.status,200)
                self.assertEqual(reply.read(),b"recorded panorama")
                connection.request("POST","/api/presented",body=json.dumps(dict(
                    identity="web-test",recording=71,frame=None,direction=[0.,0.,1.])))
                reply=connection.getresponse()
                self.assertEqual(reply.status,409)
                reply.read()
                self.assertFalse(fixture.published)
                connection.request("POST","/api/decisions",body=json.dumps(dict(ticket=72,room=1,portal=0,source_node=71)))
                reply=connection.getresponse()
                self.assertEqual(reply.status,409)
                reply.read()
                self.assertFalse(fixture.requests)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_native_order_detects_disconnected_reader_before_enqueue(self):
        sender=DataPort(dict(port=18770,bytes=200,slots=4,outgoing=False))
        reader,writer=socket.socketpair()
        try:
            writer.setblocking(False)
            sender.socket=writer
            sender.poll()
            self.assertIs(sender.socket,writer)
            reader.close()
            sender.poll()
            self.assertIsNone(sender.socket)
            self.assertFalse(sender.publish(HAL_ORDER.pack(91,b"look")))
        finally:
            reader.close()
            sender.close()

    def test_hal_text_is_transmitted_as_native_order(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            transport=GraphTransport(root/"house.canvas",root/"data-ports.json")
            sender=DataPort(dict(port=18770,bytes=200,slots=4,outgoing=False))
            receiver=DataPort(dict(port=18771,bytes=560,slots=1,outgoing=True))
            sender.socket=receiver.socket=object()
            receiver.received_this_connection=True
            transport.ports.update(hal_navigation_order=sender,hal_navigation_reply=receiver)
            self.assertEqual(HAL_REPLY.size,560)
            self.assertEqual(transport.submit_hal(91,b"go entry gallery"),202)
            self.assertEqual(bytes(sender.pending[0])[8:],HAL_ORDER.pack(91,b"go entry gallery"))
            self.assertEqual(transport.submit_hal(91,b"go entry gallery"),202)
            self.assertEqual(transport.submit_hal(91,b"look"),409)
            self.assertIsNone(transport.hal_replies[91])

    def test_disconnected_inflight_route_reports_interruption(self):
        with tempfile.TemporaryDirectory() as folder:
            transport=TransportFixture({}, {})
            transport.results[72]=None
            transport.interrupted={72}
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(transport,Path(folder),None))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                connection.request("GET","/api/results/72")
                response=connection.getresponse()
                self.assertEqual(response.status,409)
                self.assertEqual(json.loads(response.read())["error"],"House connection interrupted before recording completed")
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_hal_mcp_uses_same_authorized_native_order_and_result(self):
        # The deployed gateway's PYTHONPATH includes the existing SpeakToMe
        # MCP dispatcher. Use that same package for this transport fixture.
        sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"speaktome"))
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            transport=GraphTransport(root/"house.canvas",root/"data-ports.json")
            sender=DataPort(dict(port=18770,bytes=200,slots=4,outgoing=False))
            receiver=DataPort(dict(port=18771,bytes=560,slots=1,outgoing=True))
            sender.socket=receiver.socket=object()
            receiver.received_this_connection=True
            transport.ports.update(hal_navigation_order=sender,hal_navigation_reply=receiver)
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(transport,root,"fixture-token"))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            def call(method, params, authorized=True):
                headers={"Authorization":"Bearer fixture-token"} if authorized else {}
                connection.request("POST","/mcp/hal",json.dumps({"jsonrpc":"2.0","id":1,"method":method,"params":params}),headers)
                response=connection.getresponse()
                return response.status,json.loads(response.read())
            try:
                self.assertEqual(call("tools/list",{},False)[0],200)   # the gateway asks for no token
                status,hello=call("initialize",{"protocolVersion":"2025-06-18"})
                self.assertEqual(status,200)
                self.assertEqual(hello["result"]["serverInfo"]["name"],"Marble Studio HAL")
                _,listed=call("tools/list",{})
                self.assertEqual({tool["name"] for tool in listed["result"]["tools"]},{"hal_navigation_order","hal_navigation_reply"})
                _,accepted=call("tools/call",{"name":"hal_navigation_order","arguments":{"ticket":91,"command":"go 7"}})
                self.assertFalse(accepted["result"]["isError"])
                self.assertEqual(bytes(sender.pending[0])[8:],HAL_ORDER.pack(91,b"go 7"))
                _,pending=call("tools/call",{"name":"hal_navigation_reply","arguments":{"ticket":91}})
                self.assertEqual(json.loads(pending["result"]["content"][0]["text"])["http_status"],202)
                with transport.lock:
                    transport.hal_replies[91]={"ticket":91,"status":2,"room":3,"eye":[1,2,3]}
                _,completed=call("tools/call",{"name":"hal_navigation_reply","arguments":{"ticket":91}})
                result=json.loads(completed["result"]["content"][0]["text"])
                self.assertEqual((result["http_status"],result["status"],result["room"]),(200,2,3))
            finally:
                connection.close();server.shutdown();server.server_close();thread.join()

    def test_object_route_transport_uses_the_presented_node_and_ray(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            transport=GraphTransport(root/"house.canvas",root/"data-ports.json")
            # The retained-map admission is exercised by its own native
            # packet fixture; this test begins with a verified source node.
            transport.recording_route=lambda ticket:(ticket==71,None)
            sender=DataPort(dict(port=18770,bytes=56,slots=4,outgoing=False))
            receiver=DataPort(dict(port=18771,bytes=4,slots=1,outgoing=True))
            sender.socket=receiver.socket=object()
            receiver.received_this_connection=True
            transport.ports.update(object_decision=sender,state=receiver)
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(transport,root,None))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                body={"ticket":91,"source_node":71,"room":3,"side":1,"direction":[0.,0.,1.]}
                connection.request("POST","/api/object_decisions",json.dumps(body))
                response=connection.getresponse()
                self.assertEqual(response.status,202)
                response.read()
                self.assertEqual(bytes(sender.pending[0])[8:],OBJECT_REQUEST.pack(91,71,3,1,0.,0.,1.,-1,0))
                self.assertEqual(transport.requests[91],(3,-1,71,1,(0.,0.,1.)))
                body["side"]=0
                connection.request("POST","/api/object_decisions",json.dumps(body))
                response=connection.getresponse()
                self.assertEqual(response.status,409)
                response.read()
                named={"ticket":93,"source_node":0,"room":3,"object":7}
                connection.request("POST","/api/object_decisions",json.dumps(named))
                response=connection.getresponse()
                self.assertEqual(response.status,202)
                response.read()
                self.assertEqual(transport.requests[93],(3,-1,0,"object",7))
                for bad in ({"object":-1},{"object":True},{"object":None,"side":0,"direction":[0.,0.,1.]}):
                    connection.request("POST","/api/object_decisions",json.dumps({**named,"ticket":94,**bad}))
                    response=connection.getresponse()
                    self.assertEqual(response.status,400)
                    response.read()
                body["ticket"]=92
                body["direction"]=[0.,0.,2.]
                connection.request("POST","/api/object_decisions",json.dumps(body))
                response=connection.getresponse()
                self.assertEqual(response.status,400)
                response.read()
                self.assertEqual(len(sender.pending),2)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_builder_listener_is_not_a_running_house(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            transport=GraphTransport(root/"house.canvas",root/"data-ports.json")
            sender=DataPort(dict(port=18770,bytes=4,slots=1,outgoing=False))
            receiver=DataPort(dict(port=18771,bytes=4,slots=1,outgoing=True))
            sender.socket=receiver.socket=object()
            transport.ports.update(command=sender,state=receiver)
            self.assertFalse(transport.publish("command",b"test"))
            receiver.received_this_connection=True
            self.assertTrue(transport.publish("command",b"test"))
            self.assertEqual(len(sender.pending),1)

    def test_native_environment_clock_transport(self):
        with tempfile.TemporaryDirectory() as folder:
            transport=TransportFixture({}, {})
            transport.ports.update(environment_clock=None,environment_state=None)
            transport.environment_state_packet=struct.pack("<29d", *range(29))
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(transport,Path(folder),None))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                connection.request("GET","/api/environment/state")
                response=connection.getresponse()
                self.assertEqual(response.status,200)
                self.assertEqual(response.read(),transport.environment_state_packet)
                connection.request("POST","/api/environment/clock",json.dumps({"seconds":42.5,"opportunity":0}))
                response=connection.getresponse()
                self.assertEqual(response.status,202)
                response.read()
                self.assertEqual(transport.published,[("environment_clock",struct.pack("<dd",42.5,0))])
                connection.request("POST","/api/environment/clock",json.dumps({"seconds":float("nan"),"opportunity":0}))
                response=connection.getresponse()
                self.assertEqual(response.status,400)
                response.read()
                self.assertEqual(len(transport.published),1)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_native_map_snapshot_is_served_without_modification(self):
        with tempfile.TemporaryDirectory() as folder:
            transport = TransportFixture({}, {})
            transport.ports["data_map_state"] = None
            transport.map_state_packet = None
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler_for(transport, Path(folder), None))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port)
            try:
                connection.request("GET", "/api/map/state")
                response = connection.getresponse()
                self.assertEqual(response.status, 204)
                response.read()
                payload = struct.pack("<14d", *range(14))
                packet = struct.pack("<8s4IQQ", b"NFRM001\0", 2, 1, 0, 0, len(payload), 14) + payload
                with transport.lock:
                    transport.map_state_packet = packet
                connection.request("GET", "/api/map/state")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), packet)
                transport.ports["data_map_frame"] = None
                pixel = bytes([11, 22, 33, 255])
                frame = struct.pack("<8s4I4Q", b"NFRM001\0", 16, 3, 1, 0, len(pixel), 1, 1, 4) + pixel
                with transport.lock:
                    transport.map_frame_packet = frame
                connection.request("GET", "/api/map/frame")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), frame)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_native_geometry_packets_are_delivered_to_independent_readers(self):
        def message(sequence, base, key):
            return GEOMETRY_HEADER.pack(0x31444753, 1, key, 1, sequence, base, 6, 0, 0)
        first = message(10, 0, 1)
        delta = message(11, 10, 0)
        next_key = message(12, 0, 1)
        bounded = GeometryDelivery(maximum_bytes=len(first))
        bounded.accept(first)
        bounded.accept(delta)
        self.assertIsNone(bounded.after(0))
        bounded.accept(next_key)
        self.assertEqual(bounded.after(0), (12, next_key))
        with tempfile.TemporaryDirectory() as folder:
            transport = TransportFixture({}, {})
            transport.ports["data_geometry"] = None
            transport.geometry_delivery = GeometryDelivery()
            transport.geometry_delivery.accept(first)
            transport.geometry_delivery.accept(delta)
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler_for(transport, Path(folder), None))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port)
            try:
                for after, expected in [(0, first), (0, first), (10, delta), (10, delta)]:
                    connection.request("GET", f"/api/render/geometry/{after}")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), expected)
                connection.request("GET", "/api/render/geometry/11")
                response = connection.getresponse()
                self.assertEqual(response.status, 204)
                response.read()
                with transport.lock:
                    transport.geometry_delivery.accept(next_key)
                connection.request("GET", "/api/render/geometry/10")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), next_key)
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_authenticated_browser_shader_products(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            shader = root / "studio.vert.glsl"
            shader.write_bytes(b"#version 300 es\nvoid main() {}\n")
            transport = TransportFixture({}, {})
            transport.render_shaders = root
            transport.render_assets = root
            geometry = root / "geometry.f32"
            geometry.write_bytes(bytes(range(64)))
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler_for(transport, root, "fixture-token"))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port)
            try:
                path = "/api/render/shaders/studio.vert.glsl"
                connection.request("GET", path)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)   # the gateway asks for no token
                response.read()
                connection.request("GET", path, headers={"Authorization": "Bearer fixture-token"})
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), shader.read_bytes())
                # The live shaders ride beside Studio Phong's; nothing else in the folder is served.
                (root / "live_cel_ink.frag.glsl").write_text("live", encoding="utf-8")
                (root / "other.frag.glsl").write_text("other", encoding="utf-8")
                for name, status in (("live_cel_ink.frag.glsl", 200), ("live_missing.vert.glsl", 404), ("other.frag.glsl", 404)):
                    connection.request("GET", "/api/render/shaders/" + name, headers={"Authorization": "Bearer fixture-token"})
                    response = connection.getresponse()
                    self.assertEqual(response.status, status, name)
                    response.read()
                connection.request("GET", "/api/render/assets/geometry.f32", headers={
                    "Authorization": "Bearer fixture-token", "Range": "bytes=12-23"})
                response = connection.getresponse()
                self.assertEqual(response.status, 206)
                self.assertEqual(response.getheader("Content-Range"), "bytes 12-23/64")
                self.assertEqual(response.read(), geometry.read_bytes()[12:24])
                connection.request("GET", "/api/render/assets/geometry.f32", headers={
                    "Authorization": "Bearer fixture-token", "Range": "bytes=60-80"})
                response = connection.getresponse()
                self.assertEqual(response.status, 416)
                response.read()
                # The page's own finder reads the Player Camera's lens table.
                (root / "camera-optics.txt").write_text("studio-camera-optics-v1", encoding="utf-8")
                connection.request("GET", "/api/render/assets/camera-optics.txt")
                response = connection.getresponse()
                self.assertEqual((response.status, response.read()), (200, b"studio-camera-optics-v1"))
                connection.request("GET", "/api/render/assets/studio-property.sdl.txt", headers={
                    "Authorization": "Bearer fixture-token"})
                response = connection.getresponse()
                self.assertEqual(response.status, 404)
                response.read()
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_public_address_edits_nothing(self):
        from house_graph import GraphInspector
        with tempfile.TemporaryDirectory() as folder:
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(TransportFixture({}, {}),Path(folder),
                                       inspector=GraphInspector(Path(folder)/"missing.html")))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            try:
                for path in ("/api/graph/contract","/api/graph/row","/api/graph/kit"):
                    for headers in ({"X-Forwarded-For":"203.0.113.9"},{"Host":"house.example"}):
                        connection.request("POST",path,"{",headers={"Content-Type":"application/json",**headers})
                        response=connection.getresponse()
                        self.assertEqual(response.status,403,(path,headers))
                        response.read()
                    # The same request from this machine is let in, and refused only for what it says.
                    connection.request("POST",path,"{",headers={"Content-Type":"application/json"})
                    response=connection.getresponse()
                    self.assertEqual(response.status,400,path)
                    response.read()
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_live_page_switches_and_sky(self):
        with tempfile.TemporaryDirectory() as folder:
            transport=TransportFixture({}, {})
            transport.phong_panel=None
            server=ThreadingHTTPServer(("127.0.0.1",0),handler_for(transport,Path(folder)))
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            connection=http.client.HTTPConnection("127.0.0.1",server.server_port)
            def get(path):
                connection.request("GET",path)
                response=connection.getresponse()
                return response.status,response.read()
            try:
                # A house laid before these lanes has neither.
                self.assertEqual(get("/api/render/panel")[0],404)
                self.assertEqual(get("/api/render/sky/0")[0],404)
                transport.ports.update(phong_panel=None,environment_state=None,sky_texture=None,cloud_texture=None)
                state=[1,3,4,.25,0,0.,1.]+[8]*30+[5,1]+[1,2,0,0.,1.,1,3,9]+[0,2,0,0.,1.,2,0,0]*3+[0.]*10+[3,0,0]
                self.assertEqual(house_remote.PHONG_PANEL.size,84*8)
                transport.phong_panel=house_remote.phong_panel(house_remote.PHONG_PANEL.pack(*state))
                status,body=get("/api/render/panel")
                self.assertEqual((status,json.loads(body)["panel"]),
                                 (200,{"powered":True,"shader":1,"layers":3,"marks":9,"full_shadows":True,"bounce":.25}))
                transport.environment_state_packet=None
                transport.sky_pictures,transport.sky_serial={},0
                self.assertEqual(get("/api/render/sky/0")[0],204)   # nothing has come yet
                transport.environment_state_packet=bytes([1])*232
                transport.sky_pictures["sky_texture"]=bytes([2])*24632
                transport.sky_serial=7
                status,body=get("/api/render/sky/0")
                self.assertEqual((status,body),(200,struct.pack("<Q",7)+bytes([1])*232+bytes([2])*24632))
                transport.sky_pictures["cloud_texture"]=bytes([3])*65552
                self.assertEqual(len(get("/api/render/sky/3")[1]),8+232+24632+65552)
                self.assertEqual(get("/api/render/sky/7"),(204,b""))
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_compass_door_order(self):
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "map.txt"
            source.write_text('''map_place "hall"
map_surface 0 0 0 4 0 0 0 0 2
map_place "left_room"
map_surface 2 0 2 4 0 2 2 0 4
map_place "right_room"
map_surface 0 0 2 2 0 2 0 0 4
map_edge "right_door" "hall" "right_room" 1 0 2
map_edge "left_door" "hall" "left_room" 3 0 2
map_heavens "sky" 22.5 40 -75
''')
            catalog = load_portal_catalog(source)
            self.assertEqual(catalog[(0, 1)]["direction"], "North North East")
            self.assertEqual(catalog[(0, 1)]["doorway"], 1)
            self.assertEqual(catalog[(0, 0)]["doorway"], 2)
            self.assertEqual(catalog[(1, 1)]["direction"], "South South West")
            self.assertEqual(catalog[(0, 1)]["destination_name"], "Left Room")

    @unittest.skipUnless(shutil.which("ffmpeg"), "FFmpeg is required")
    def test_lossless_archive_delivery(self):
        frames = bytes(i % 256 for i in range(30 * 8))
        result = decode_result(RESULT.pack(71, 3, 9, 1, 1, 71, 30, 2, 1, 3, 1))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            take = root / "take-71"
            take.mkdir()
            archive = take / "frames.mkv"
            subprocess.run([shutil.which("ffmpeg"), "-v", "error", "-f", "rawvideo", "-pixel_format", "rgba",
                            "-video_size", "2x1", "-framerate", "25", "-i", "pipe:0", "-c:v", "ffv1",
                            "-level", "1", "-g", "1", "-pix_fmt", "bgra", str(archive)],
                           input=frames, check=True)
            metadata = dict(result, request_room=3, request_portal=9, codec="ffv1")
            (take / "decision.json").write_text(json.dumps(metadata))
            transport = GraphTransport.__new__(GraphTransport)
            transport.results, transport.requests = {}, {}
            transport._load_recordings(root)
            self.assertEqual(transport.results[71]["codec"], "ffv1")
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler_for(TransportFixture({}, result), root, None))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port)
            try:
                for index in (0, 24, 25, 29, 26):
                    connection.request("GET", f"/api/frames/71/{index}")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), frames[index * 8:(index + 1) * 8])
                connection.request("GET", "/api/video/71")
                response = connection.getresponse()
                self.assertEqual(response.getheader("Content-Type"), "video/x-matroska")
                self.assertEqual(response.read(), archive.read_bytes())
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()

    def test_recording_catalog(self):
        transport = GraphTransport.__new__(GraphTransport)
        transport.results, transport.requests = {}, {}
        transport.respawns = {}
        transport.lock = threading.Lock()
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            take = root / "take-71"
            take.mkdir()
            metadata = dict(ticket=71, request_room=3, request_portal=9, room=4,
                            portal=9, reached=True, action=1, recording=True,
                            frames=2, width=2, height=1)
            (take / "decision.json").write_text(json.dumps(metadata))
            (take / "frames.rgba").write_bytes(bytes(16))
            transport._load_recordings(root)
            self.assertEqual(transport.submit(71, 3, 9), 202)
            self.assertEqual(transport.submit(71, 4, 9), 409)
            self.assertEqual(transport.results[71]["video"], "/api/video/71")

    def test_wire_and_delivery(self):
        page = struct.pack("<ii44s", 3, 1, b"rear_path") + DECISION.pack(9, 4, 1, b"entry_gallery")
        decoded = decode_page(page.ljust(PAGE_SIZE, b"\0"))
        self.assertEqual(decoded["exits"][0]["portal"], 9)
        self.assertEqual(decoded["name"], "rear_path")
        result = decode_result(RESULT.pack(71, 3, 9, 1, 1, 71, 2, 2, 1, 3, 1))
        self.assertEqual(result["frames"], 2)
        frames = bytes(range(16))
        fixture = TransportFixture(decoded, result)
        fixture.portal_catalog[(3, 9)] = dict(source_name="Rear Path", destination_name="Entry Gallery", direction="North", doorway=1)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "take-71").mkdir()
            (root / "take-71" / "frames.rgba").write_bytes(frames)
            (root / "take-71" / "playback.mp4").write_bytes(b"prepared video")
            (root / "take-71" / "panorama.webp").write_bytes(b"prepared panorama")
            panorama_metadata=dict(ticket=71,width=1024,height=512,eye=[1.,2.,3.],room=4,
                                   environment={"days":1.},geometry_reference={"stream":"10","sequence":"12"})
            (root / "take-71" / "panorama.json").write_text(json.dumps(panorama_metadata))
            server = ThreadingHTTPServer(("127.0.0.1", 0), handler_for(fixture, root, "test-token"))
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port)
            headers = {"Authorization": "Bearer test-token"}
            try:
                connection.request("GET", "/api/decisions")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)   # the gateway asks for no token
                response.read()
                connection.request("GET", "/api/decisions", headers=headers)
                response = connection.getresponse()
                self.assertEqual(json.loads(response.read())["room"], 3)
                for frame in (1, None):
                    presentation = dict(identity="web-test", recording=71, frame=frame, direction=[0., 0., 1.])
                    connection.request("POST", "/api/presented", body=json.dumps(presentation), headers=headers)
                    response=connection.getresponse()
                    self.assertEqual(response.status,202)
                    response.read()
                    port,packet=fixture.published[-1]
                    self.assertEqual(port,"playback_presented")
                    self.assertEqual(PLAYBACK_PRESENTED.unpack(packet),
                                     (71,frame if frame is not None else 2**64-1,0.,0.,1.,b"web-test".ljust(64,b"\0")))
                presentation["direction"]=[0.,0.,2.]
                connection.request("POST", "/api/presented", body=json.dumps(presentation), headers=headers)
                response=connection.getresponse()
                self.assertEqual(response.status,400)
                response.read()
                presentation.update(direction=[1.,0.,0.],calibre="9mm",frame=1)
                connection.request("POST", "/api/trigger", body=json.dumps(presentation), headers=headers)
                response=connection.getresponse()
                self.assertEqual(response.status,202)
                response.read()
                port,packet=fixture.published[-1]
                self.assertEqual(port,"playback_trigger")
                self.assertEqual(PLAYBACK_TRIGGER.unpack(packet),
                                 (71,1,1.,0.,0.,b"web-test".ljust(64,b"\0"),b"9mm".ljust(32,b"\0")))
                connection.request("POST", "/api/use", body=json.dumps(presentation), headers=headers)
                response=connection.getresponse()
                self.assertEqual(response.status,404)
                response.read()
                fixture.ports["playback_events"]=None
                for kind,path in enumerate(("/api/presented","/api/use","/api/trigger")):
                    connection.request("POST",path,body=json.dumps(presentation),headers=headers)
                    response=connection.getresponse()
                    self.assertEqual(response.status,202)
                    response.read()
                    port,packet=fixture.published[-1]
                    self.assertEqual(port,"playback_events")
                    calibre=b"9mm" if kind==2 else b""
                    self.assertEqual(PLAYBACK_EVENT.unpack(packet),(kind,0,71,1,1.,0.,0.,b"web-test".ljust(64,b"\0"),calibre.ljust(32,b"\0")))
                connection.request("GET", "/api/display", headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 202)
                response.read()
                fixture.display = (2, 1, frames[:8])
                connection.request("GET", "/api/display", headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("X-Frame-Width"), "2")
                self.assertEqual(response.getheader("X-Frame-Height"), "1")
                self.assertEqual(response.read(), frames[:8])
                connection.request("GET", "/api/traversals", headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                record = json.loads(response.read())[0]
                self.assertEqual(record["source_name"], "Rear Path")
                self.assertEqual(record["direction"], "North")
                self.assertEqual(record["doorway"], 1)
                self.assertEqual(record["playback"], "/api/playback/71")
                connection.request("GET", record["playback"], headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("Content-Type"), "video/mp4")
                self.assertEqual(response.read(), b"prepared video")
                self.assertEqual(record["panorama"], "/api/panorama/71")
                connection.request("GET", record["panorama"], headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("Content-Type"), "image/webp")
                coarse_etag=response.getheader("ETag")
                self.assertEqual(response.read(), b"prepared panorama")
                connection.request("GET", record["panorama"], headers={**headers,"If-None-Match":coarse_etag})
                response = connection.getresponse()
                self.assertEqual(response.status,304)
                self.assertEqual(response.read(),b"")
                variants=root/"take-71"/"variants"
                def variant(quality,width,**metadata):
                    directory=variants/f"arrival-q{quality}-e0-w{width}"
                    directory.mkdir(parents=True)
                    receipt=struct.pack("<IIQQIIIIII",int.from_bytes(b"VCQV","little"),1,71,2**64-1,
                                        quality,0,width,width//2,1,0)
                    (directory/"variant.native").write_bytes(receipt)
                    (directory/"panorama.json").write_text(json.dumps({**panorama_metadata,
                        "width":width,"height":width//2,**metadata}))
                    (directory/"panorama.webp").write_bytes(f"native q{quality}".encode())
                variant(1,2048)
                variant(2,4096,eye=[9.,9.,9.])  # unrelated geometry/camera is ineligible
                connection.request("GET", record["panorama"], headers={**headers,"If-None-Match":coarse_etag})
                response = connection.getresponse()
                self.assertEqual(response.status,200)
                refined_etag=response.getheader("ETag")
                self.assertNotEqual(refined_etag,coarse_etag)
                self.assertEqual(response.read(),b"native q1")
                connection.request("GET", record["panorama"], headers={**headers,"If-None-Match":refined_etag})
                response = connection.getresponse()
                self.assertEqual(response.status,304)
                response.read()
                connection.request("GET", "/api/results/71",headers=headers)
                response=connection.getresponse()
                refreshed=json.loads(response.read())
                self.assertEqual(refreshed["arrival_eye"],panorama_metadata["eye"])
                self.assertEqual(refreshed["arrival_room"],panorama_metadata["room"])
                connection.request("GET", "/assets/house_panorama.js")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertIn(b"fieldAngle",response.read())
                body = json.dumps(dict(ticket=72, room=3, portal=9))
                connection.request("POST", "/api/decisions", body=body, headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 202)
                self.assertEqual(json.loads(response.read())["ticket"], 72)
                self.assertEqual(fixture.requests, [(72, 3, 9)])
                connection.request("POST", "/api/respawn", body=json.dumps({"ticket":73}), headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 202)
                self.assertEqual(json.loads(response.read())["result"], "/api/respawn/73")
                connection.request("GET", "/api/respawn/73", headers=headers)
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(json.loads(response.read())["result"],0)
                connection.request("GET", "/api/video/71", headers={**headers, "Range": "bytes=8-15"})
                response = connection.getresponse()
                self.assertEqual(response.status, 206)
                self.assertEqual(response.read(), frames[8:])
                connection.request("GET", "/api/frames/71/0", headers={**headers, "Accept-Encoding": "gzip"})
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(gzip.decompress(response.read()), frames[:8])
            finally:
                connection.close()
                server.shutdown()
                server.server_close()
                thread.join()


if __name__ == "__main__":
    unittest.main()
