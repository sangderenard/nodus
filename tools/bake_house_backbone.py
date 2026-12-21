"""Prebake the house through its public REST ports, retaining native VCR results.

The graph owns all route solving, walking and rendering. This client revisits
recorded arrival nodes and requests each available portal from that node.
"""
from __future__ import annotations

import argparse
from collections import deque
import json
import math
from pathlib import Path
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen


class Game:
    def __init__(self, base, token):
        self.base=base.rstrip("/")
        self.headers={"Authorization":"Bearer "+token,"Content-Type":"application/json"}

    def request(self, path, body=None):
        request=Request(self.base+path, headers=self.headers,
                        data=json.dumps(body).encode() if body is not None else None)
        try:
            with urlopen(request, timeout=30) as reply:
                return reply.status,json.load(reply)
        except HTTPError as error:
            return error.code,json.load(error)

    def wait(self, path):
        while True:
            status,result=self.request(path)
            if status==200:return result
            if status!=202:raise RuntimeError(result)
            time.sleep(1)

    def order(self, path, **body):
        ticket=time.time_ns()//1000
        while True:
            status,result=self.request(path,{"ticket":ticket,**body})
            if status==202:return self.wait(result["result"])
            if status not in (409,503):raise RuntimeError(result)
            time.sleep(2)

    def page(self):
        return self.wait("/api/decisions")

    def room_page(self,room):
        return self.order("/api/room_decisions",room=room)

    def restore(self, node):
        if node is None:self.order("/api/respawn")
        else:self.order("/api/relocate",recording=node["ticket"])
        for _ in range(100):
            page=self.page()
            if ((node is None and page.get("current_node")==0 and page["room"]==self.root_room) or
                (node is not None and page.get("current_node")==node["ticket"] and page["room"]==node["arrival_room"])):
                return page
            time.sleep(.1)
        raise RuntimeError("Native walker did not publish its restored room")


def key(record):
    return record["arrival_room"],record.get("request_portal",record["portal"])


def bake(game):
    _,archives=game.request("/api/traversals")
    nodes={key(record):record for record in archives if record.get("reached") and record.get("arrival_eye")}
    queue=deque([None,*nodes.values()])
    page=game.page()
    independent=page.get("room_decisions",False)
    root_record=next((r for r in archives if r.get("source_node")==0),None)
    game.root_room=root_record.get("request_room",root_record["room"]) if root_record else page["room"]
    visited=set()
    while queue:
        node=queue.popleft()
        identity=key(node) if node else None
        if identity in visited:continue
        visited.add(identity)
        page=game.room_page(node["arrival_room"] if node else -1) if independent else game.restore(node)
        for door in page["exits"]:
            if not door["available"]:continue
            matching=next((r for r in archives if r.get("departure_eye") and
                           r.get("request_room",r["room"])==page["room"] and
                           r.get("request_portal",r["portal"])==door["portal"] and
                           (r.get("source_node")== (node["ticket"] if node else 0) or
                            ("source_node" not in r and node and math.dist(r["departure_eye"],node["arrival_eye"])<1e-6)) and
                           r.get("reached") and r.get("panorama")),None)
            if matching:continue
            if not independent:
                current=game.restore(node)
                if current["room"]!=page["room"]:raise RuntimeError("Departure room changed")
            print(f'{page["name"]} to {door["name"]}: baking',flush=True)
            extra={"source_node":node["ticket"] if node else 0} if independent else {}
            result=game.order("/api/backbone" if independent or page.get("backbone_queue") else "/api/decisions",
                              room=page["room"],portal=door["portal"],**extra)
            archives.append(result)
            print(f'  {result["ticket"]}: {result.get("frames",0)} frames, reached={result.get("reached")}',flush=True)
            if result.get("action")==3:
                # The native recorder yielded this background route to a
                # player. Resume the unbaked node after that request.
                visited.discard(identity)
                queue.appendleft(node)
                break
            if result.get("reached") and result.get("arrival_eye") and key(result) not in nodes:
                nodes[key(result)]=result
                queue.append(result)
    print(f'Backbone bake visited {len(visited)} arrival nodes',flush=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("server")
    parser.add_argument("token_file",type=Path)
    args=parser.parse_args()
    bake(Game(args.server,args.token_file.read_text().strip()))
