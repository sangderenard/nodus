"""The page's work view: its press turns the player to the control exactly as WalkWorld::look turns, and it picks the
photographs of what the player stands before."""
import json
import re
import shutil
import subprocess
import unittest
from pathlib import Path

PAGE = Path(__file__).resolve().parents[1] / "tools" / "house_remote.html"

CHECK = """
const workReach=2.5,avatarIdentity='web-t',avatarCredential='c';let livePose,liveSession='1',livePlayer={},sent=null;
const WebSocket={OPEN:1},work={status:{}},request=()=>{throw Error('no request')},liveSocket={readyState:1,send:x=>{sent=x;}};
%s
const out={aim:[],photos:null};
for(const [yaw,pitch,eye,at] of [[0,0,[1,1.6,2],[2,1.2,2.5]],[3.1,.4,[0,1.6,0],[-1,2,-.4]],[-3,-1,[5,1.6,5],[4,1.6,5.2]]]) {
  const head=(y,p)=>[Math.cos(y)*Math.cos(p),Math.sin(p),Math.sin(y)*Math.cos(p)];
  livePose={eye,direction:head(yaw,pitch)};pressAt(at);
  const seen=head(yaw+sent[4],pitch-sent[5]),to=at.map((x,i)=>x-eye[i]),l=Math.hypot(...to);
  out.aim.push([Math.max(...seen.map((x,i)=>Math.abs(x-to[i]/l))),Math.abs(sent[4]),sent[6],sent.length]);
}
const p=(name,y,yaw=0,z=0)=>({name,yaw,middle:[0,y,z],width:600,scale:.001});
livePose={eye:[.1,1.6,1.2],direction:[0,0,-1]};
out.photos=workPhotos([p('r',1),p('r/low',.5),p('r/high',1.5),p('r/low',.5,180),p('far',1,0,-3),p('beside',1,90)]).map(x=>x.name);
livePose={eye:[.1,1.6,-1.2],direction:[0,0,1]};
out.behind=workPhotos([p('r/low',.5),p('r',1,180)]).map(x=>x.name);
console.log(JSON.stringify(out));
"""


@unittest.skipUnless(shutil.which("node"), "Node.js runs the page's own functions")
class WorkView(unittest.TestCase):
    def test_press_and_photographs(self):
        page = PAGE.read_text(encoding="utf-8")
        functions = "\n".join(re.search(rf"^  function {name}\(.*?^  }}$", page, re.S | re.M).group(0)
                              for name in ("pressAt", "workPhotos"))
        run = subprocess.run(["node", "-"], input=CHECK % functions, capture_output=True, text=True, encoding="utf-8")
        self.assertEqual(run.returncode, 0, run.stderr)
        out = json.loads(run.stdout)
        for error, turn, flags, count in out["aim"]:
            self.assertLess(error, 1e-9)
            self.assertLessEqual(turn, 3.1416)          # the short way round
            self.assertEqual((flags, count), (16, 8))
        self.assertEqual(out["photos"], ["r/high", "r/low"])     # top first; the machines instead of the whole rack
        self.assertEqual(out["behind"], ["r"])

    def test_text_finds_machines_and_the_way(self):
        page = PAGE.read_text(encoding="utf-8")
        functions = "\n".join(re.search(rf"^  function {name}\(.*?^  }}$", page, re.S | re.M).group(0)
                              for name in ("objectsNamed", "nextRoom"))
        plain = re.search(r"^  const plain=.*$", page, re.M).group(0)
        run = subprocess.run(["node", "-"], capture_output=True, text=True, encoding="utf-8", input=plain + functions + """
const rooms=['lab','equipment','hall'],o=(object,title,of,room,side='front')=>({object,title,of,room,side,name:`${of}/${title}`});
const list=[o(0,'server','Rack A',0),o(1,'server','Rack A',0,'rear'),o(2,'server','Rack B',1),o(3,'server clock','Rack B',1),o(4,'Rack A','',0)];
const said=(text,here)=>objectsNamed(text,list,here,rooms).map(x=>x.object);
console.log(JSON.stringify({a:said('server',0),b:said('server',2),c:said('Server CLOCK',0),d:said('server rear',0),e:said('rack b clock',0),f:said('teapot',0),g:said('rack a',1),
 way:[nextRoom(0,3,[[0,1],[1,2],[2,3],[0,4],[4,3]],new Set()),nextRoom(0,3,[[0,1],[1,2],[2,3],[0,4],[4,3]],new Set(['0 4'])),nextRoom(0,3,[[0,1]],new Set()),nextRoom(3,0,[[0,1],[1,3]],new Set())]}));""")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(json.loads(run.stdout), {"a": [0], "b": [0, 2], "c": [3], "d": [1], "e": [3], "f": [], "g": [4],
                                                  "way": [4, 1, -1, 1]})


if __name__ == "__main__":
    unittest.main()
