"""Bind native seats to an existing Meowdoku cookie, never to a browser-supplied key."""

from dataclasses import dataclass
import hashlib
import http.client
import json
import re
import secrets
from urllib.parse import urlsplit


def cookie(headers, reserved):
    name = "meowdoku_account" if reserved else "__Host-meowdoku_play"
    values = []
    for line in headers.get_all("Cookie", []):
        for part in line.split(";"):
            field, _, value = part.strip().partition("=")
            if field.strip() == name:
                values.append(value)
    if len(values) == 1 and re.fullmatch(r"[a-zA-Z0-9_-]{43}", values[0]):
        return name + "=" + values[0]
    return None


@dataclass(frozen=True)
class Player:
    identity: bytes
    reserved: bool
    fingerprint: bytes
    graph: str

    def matches(self, headers):
        held = cookie(headers, self.reserved)
        return bool(held and secrets.compare_digest(self.fingerprint, hashlib.sha256(held.encode()).digest()))


class Portal:
    def __init__(self, origin, *, context=None, player_scope=None):
        target = urlsplit(origin)
        if (target.scheme != "https" or not target.hostname or target.username or target.password or
                target.path not in ("", "/") or target.query or target.fragment):
            raise ValueError("Expected the trusted HTTPS Meowdoku account origin")
        self.authority = target.netloc
        self.context = context
        self.player_scope = player_scope

    def same_origin(self, headers):
        hosts = headers.get_all("Host", [])
        fronts = headers.get_all("X-Speaktome-Front-Host", [])
        if len(hosts) != 1 or not hosts[0] or (fronts and fronts != [self.authority]):
            return False
        # The front proxy rewrites Host. Direct HTTPS clients keep their port.
        expected = fronts[0] if fronts else hosts[0]
        return (len(hosts) == 1 and bool(hosts[0]) and
                headers.get_all("Origin", []) in (["https://" + expected], ["https://" + self.authority]) and
                headers.get_all("Sec-Fetch-Site", ["same-origin"]) == ["same-origin"])

    def account_admin(self, headers):
        held = cookie(headers, True)
        if not held:
            return False
        profile = self.profile(held, True)
        if not profile or profile.get("role") != "admin":
            return False
        account = profile.get("account")
        return (isinstance(account, dict) and type(account.get("id")) is int
                and account["id"] > 0 and not account.get("temporary"))

    def profile(self, held, reserved):
        # A fixed HTTPS destination, no redirects, no forwarded bearer, no
        # other browser cookies. Never wait for this while holding a port lock.
        conn = http.client.HTTPSConnection(self.authority, timeout=4, context=self.context)
        try:
            conn.request("GET", "/api/account/me" if reserved else "/api/play/identity",
                         headers={"Cookie": held})
            response = conn.getresponse()
            if response.status != 200:
                return None
            profile = json.loads(response.read(65536))
            return profile if isinstance(profile, dict) else None
        except (http.client.HTTPException, OSError, ValueError, AttributeError):
            return None
        finally:
            conn.close()

    def verify(self, headers, reserved, graph):
        held = cookie(headers, reserved)
        if not held or not graph:
            return None
        profile = self.profile(held, reserved)
        if profile is None:
            return None
        try:
            if reserved:
                account = profile.get("account") or {}
                subject = account.get("id")
                if (type(subject) is not int or subject <= 0 or account.get("temporary") or
                        profile.get("role") in (None, "guest", "trial")):
                    return None
            else:
                subject = profile.get("subject")
                if profile.get("guest") is not True or not isinstance(subject, str) or not re.fullmatch("[a-f0-9]{32}", subject):
                    return None
        except (http.client.HTTPException, OSError, ValueError, AttributeError):
            return None
        pool = "account" if reserved else "guest"
        try:
            instance = self.player_scope(graph) if self.player_scope else graph
        except (OSError, ValueError, TypeError):
            return None
        scope = json.dumps([pool, instance, subject], separators=(",", ":")).encode()
        identity = b"web-live-" + hashlib.sha256(scope).hexdigest()[:32].encode()
        return Player(identity, reserved, hashlib.sha256(held.encode()).digest(), graph)
