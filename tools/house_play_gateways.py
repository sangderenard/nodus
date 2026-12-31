"""Route Marble Studio to the gateway of a registered Nodus instance."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import http.client
import json
from pathlib import Path
import re
import select
import socket
from urllib.parse import parse_qs, urlsplit


KEY = re.compile(r"[a-z0-9][a-z0-9-]{0,63}")
PREFIX = "/instances/"
MAX_OFFER_BYTES = 16384
ORIGIN_HEADERS = ("Host", "X-Speaktome-Front-Host", "Origin", "Sec-Fetch-Site")
CLIENT_HEADERS = (*ORIGIN_HEADERS, "Accept", "Accept-Encoding", "Content-Type", "Cookie",
                  "Referer", "If-None-Match", "Range", "Idempotency-Key")
RESPONSE_HEADERS = ("Content-Type", "Content-Encoding", "Cache-Control", "ETag", "Vary",
                    "Content-Range", "Accept-Ranges", "Cross-Origin-Embedder-Policy",
                    "Cross-Origin-Opener-Policy", "Cross-Origin-Resource-Policy",
                    "X-Content-Type-Options", "Set-Cookie")
RESPONSE_HEADER_NAMES = {name.lower() for name in RESPONSE_HEADERS}
LOCAL_ONLY = ("/api/graph", "/api/backbone", "/api/environment/clock", "/api/hal", "/mcp")


class GatewayDirectory:
    """The local service registry supplies the sockets, never an HTTP client."""

    def __init__(self, file, own_port):
        self.file = Path(file)
        self.own_port = own_port

    def entries(self):
        records = json.loads(self.file.read_bytes())
        if not isinstance(records, dict) or any(
            not KEY.fullmatch(key) or type(port) is not int or not 1024 <= port <= 65535
            or port == self.own_port for key, port in records.items()
        ) or len(set(records.values())) != len(records):
            raise ValueError("Invalid local player gateway registry")
        return records

    @staticmethod
    def headers(request):
        # Let the selected gateway validate the same authority the browser
        # reached. The registry still decides which loopback socket to open.
        if (not request.headers.get("Host")
                or any(len(request.headers.get_all(name, [])) > 1 for name in ORIGIN_HEADERS)):
            return None
        return {name: request.headers[name] for name in CLIENT_HEADERS if name in request.headers}

    def offers(self, request):
        headers = self.headers(request)
        if headers is None:
            return []
        headers.pop("Accept-Encoding", None)

        def offer(entry):
            key, port = entry
            try:
                with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=2)) as connection:
                    connection.request("GET", "/api/play", headers=headers)
                    response = connection.getresponse()
                    body = response.read(MAX_OFFER_BYTES + 1)
                    if response.status != 200 or len(body) > MAX_OFFER_BYTES:
                        return None
                    play = json.loads(body)
                    if not isinstance(play, dict) or not isinstance(play.get("graph"), str):
                        return None
                    if key:
                        play["gateway"] = key
                    return play
            except (ValueError, OSError, http.client.HTTPException):
                return None

        routes = [("", self.own_port), *self.entries().items()]
        with ThreadPoolExecutor(max_workers=min(len(routes), 16)) as pool:
            results = [item for item in pool.map(offer, routes) if item is not None]
        counts = {}
        for item in results:
            counts[item["graph"]] = counts.get(item["graph"], 0) + 1
        return [item for item in results if counts[item["graph"]] == 1]

    def forward_socket(self, request, target):
        query = parse_qs(target.query, keep_blank_values=True)
        if target.path != "/api/live/ws" or not query:
            return False
        incoming = query.get("instance", [])
        try:
            port = self.entries().get(incoming[0]) if set(query) == {"instance"} and len(incoming) == 1 else None
        except (ValueError, OSError):
            port = None
        incoming_headers = self.headers(request)
        if (port is None or request.command != "GET"
                or incoming_headers is None
                or request.headers.get("Upgrade", "").lower() != "websocket"
                or not request.headers.get("Sec-WebSocket-Key")):
            request.json(400, {"error": "Invalid instance socket request"})
            return True
        try:
            upstream = socket.create_connection(("127.0.0.1", port), timeout=5)
        except OSError:
            request.json(503, {"error": "The selected player gateway is unavailable"})
            return True
        request.close_connection = True
        with upstream:
            headers = [("Connection", "Upgrade"), ("Upgrade", "websocket")]
            for name in (*ORIGIN_HEADERS, "Cookie", "Sec-WebSocket-Key", "Sec-WebSocket-Version"):
                value = incoming_headers.get(name, request.headers.get(name, ""))
                if value and not any(mark in value for mark in ("\r", "\n")):
                    headers.append((name, value))
            opening = "GET /api/live/ws HTTP/1.1\r\n" + "".join(f"{k}: {v}\r\n" for k, v in headers) + "\r\n"
            try:
                upstream.sendall(opening.encode("latin-1"))
                client = request.connection
                client.settimeout(10)
                peers = {upstream: client, client: upstream}
                while ready := select.select([upstream, client], [], [], 90)[0]:
                    for source in ready:
                        packet = source.recv(65536)
                        if not packet:
                            return True
                        peers[source].sendall(packet)
            except OSError:
                pass
        return True

    def forward(self, request):
        target = urlsplit(request.path)
        if target.path == "/api/live/ws":
            return self.forward_socket(request, target)
        if not request.path.startswith(PREFIX):
            return False
        key, slash, path = target.path[len(PREFIX):].partition("/")
        path = "/" + path
        if not slash or not KEY.fullmatch(key) or path.startswith("//") or "%" in path or any(
            part in (".", "..") for part in path.split("/")
        ) or any(path == blocked or path.startswith(blocked + "/") for blocked in LOCAL_ONLY):
            request.json(404, {"error": "No such player route"})
            return True
        try:
            port = self.entries().get(key)
        except (ValueError, OSError):
            port = None
        if port is None:
            request.json(404, {"error": "No such player gateway"})
            return True
        headers = self.headers(request)
        if headers is None:
            request.json(400, {"error": "Invalid player origin headers"})
            return True
        body = None
        if request.command == "POST":
            lengths = request.headers.get_all("Content-Length", [])
            if (request.headers.get("Transfer-Encoding") or len(lengths) != 1
                    or not re.fullmatch(r"[0-9]{1,5}", lengths[0]) or int(lengths[0]) > 16384):
                request.json(400, {"error": "Invalid player request length"})
                return True
            body = request.rfile.read(int(lengths[0]))
        if target.query:
            path += "?" + target.query
        with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=30)) as connection:
            try:
                connection.request(request.command, path, body=body, headers=headers)
                response = connection.getresponse()
            except (OSError, http.client.HTTPException):
                request.json(503, {"error": "The selected player gateway is unavailable"})
                return True
            request.send_response(response.status)
            for name, value in response.getheaders():
                if name.lower() in RESPONSE_HEADER_NAMES:
                    request.send_header(name, value)
            request.send_header("Connection", "close")
            request.end_headers()
            request.close_connection = True
            try:
                while chunk := response.read1(65536):
                    request.wfile.write(chunk)
            except (OSError, http.client.HTTPException):
                pass
        return True
