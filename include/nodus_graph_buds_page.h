// The graph page's buds (nodus_graph_edges_page.h draws the rest): a group of tables that would do well as one, shown as its
// own branches mirrored in the sphere's surface, growing out table by table and closing to one stem. Cables that would cut
// stand open in a ring round the stem's foot, the graft; with a machine linked, the best bud bends over to its sphere
// and roots there, one root an open cable. A unit that stands for its tables is the same bud made small, in a gold sphere.
// Page source; the head's twin is module_library/source/tools/house/graph_view_buds.h.
#pragma once
namespace house_load {
inline constexpr const char* graph_buds_page = R"JS(
const BUDS_VS=`)JS"
#include "nodus_graph_buds_vs.inc"
R"JS(`, BUDS_FS=`precision highp float; )JS"
#include "nodus_graph_buds_fs.inc"
R"JS(`;
const GOLD=[255,196,62], MINT=[176,240,204], INTO=[112,200,255], AWAY=[255,164,120], BUDSTEPS=14;
const unitOf=v=>{ const l=len(v); return v.map(x=>x/l); }, plus=(a,b,s=1)=>a.map((v,i)=>v+b[i]*s), bend=(a,b,c,d,u)=>a.map((v,i)=>(1-u)**3*v+3*u*(1-u)**2*b[i]+3*u*u*(1-u)*c[i]+u**3*d[i]);
// The groups of a reading as tables of its own: [{tables, inside, across, cables, unit, to, key}], units first.
function groupsOf(p){ if(p.budding) return p.budding; const out=[], take=(list,at,inst)=>(list||[]).forEach(g=>{ const c=p.canvases[g[0]+at], ts=c?g[1].map(m=>c.tables[m]):[]; if(!ts.length||ts.some(t=>!t)) return;
    out.push({tables:ts,inside:g[2],across:g[3],cables:g[4],unit:g[5]>=0?c.tables[g[5]]:null,to:g[6],moving:g[7]||0,inst,key:ts.map(t=>t.key).sort().join('|')}); });
  take(p.groups,0,null); (p.peers||[]).forEach((q,i)=>{ if(p.instances&&p.instances[i]) take(q.groups,p.instances[i].at,p.instances[i].inst); }); return p.budding=out; }
// Tables a unit stands for, and the unit: what gold bands mark.
const goldOf=p=>{ const s=new Set(); groupsOf(p).forEach(g=>{ if(g.unit){ s.add(g.unit); g.tables.forEach(t=>s.add(t)); } }); return s; };
// One bud's strips. `ball` is the sphere it grows on, `bed` the one it roots in or null.
function budOf(g,p,lay,ball,bed){ const strips=[], n=g.tables.length, at=(d,h)=>plus(ball.c,d,ball.r*(1+h)), ink=g.unit?GOLD:MINT;
  const strip=(a,b,c,d,b0,b1,col,w0,w1=w0,m=BUDSTEPS)=>{ const pts=[]; for(let i=0;i<=m;i++) pts.push(bend(a,b,c,d,i/m)); strips.push({pts,b0,b1,col,w0,w1}); };
  const high=.2+.26*Math.sqrt(Math.min(1,n/12)); let nodes=g.tables.map((t,i)=>({d:unitOf(plus(lay.leaf.get(t.key).p,ball.c,-1)),n:1,h:.05,when:.06+.8*i/n,leaf:true})); const leaves=nodes.slice(), dots=[];
  // The table's own thread to its mirrored self, then branch by branch, the nearest two at a time, up to one stem.
  leaves.forEach((x,i)=>{ x.p=at(x.d,x.h); const f=at(x.d,0); strip(f,f,x.p,x.p,x.when-.05,x.when,ink,1.1); dots.push({p:x.p,born:x.when}); });
  while(nodes.length>1){ let best=[9,0,1]; for(let i=0;i<nodes.length;i++) for(let j=i+1;j<nodes.length;j++){ const q=len(plus(nodes[i].d,nodes[j].d,-1)); if(q<best[0]) best=[q,i,j]; }
    const [,i,j]=best, a=nodes[i], b=nodes[j], c={d:unitOf(plus(a.d.map(v=>v*a.n),b.d,b.n)),n:a.n+b.n,when:Math.max(a.when,b.when)+.07}; c.h=Math.max(a.h,b.h)+.02+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.7)*.5; c.h=Math.max(c.h,.05+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.6));
    c.p=at(c.d,c.h); [a,b].forEach(x=>strip(x.p,at(x.d,x.h+(c.h-x.h)*.6),at(c.d,c.h-(c.h-x.h)*.35),c.p,x.when,c.when,ink,1+.55*Math.sqrt(x.n),1+.55*Math.sqrt(c.n)));
    nodes=nodes.filter((_,k)=>k!==i&&k!==j).concat([c]); }
  const top=nodes[0], A=top.d, T=top.p, side=unitOf(cross(A,Math.abs(A[2])<.9?[0,0,1]:[1,0,0])), up=cross(A,side), fit=.62/top.when; strips.forEach(s=>{ s.b0*=fit; s.b1*=fit; }); dots.forEach(d=>d.born*=fit);
  // Every cable that crosses the surface: a strand from its table up to the stem's foot. One quiet way in and out closes; more stand open.
  const mine=new Set(g.tables), who=g.unit?[]:pathsOf(p).filter(e=>!e.link&&mine.has(e.a)!==mine.has(e.b)).slice(0,24), clean=who.length<=2, ring=clean?0:ball.r*(.035+.0022*who.length);
  const foot=plus(T,A,ball.r*.03), mouth=[]; who.forEach((e,i)=>{ const x=leaves[g.tables.indexOf(mine.has(e.a)?e.a:e.b)], q=2*Math.PI*i/who.length, o=plus(plus(foot,side,ring*Math.cos(q)),up,ring*Math.sin(q)); mouth.push([o,mine.has(e.a)?AWAY:INTO,q]);
    strip(x.p,at(x.d,top.h*.8),plus(o,A,-ball.r*top.h*.3),o,.56,.7,mine.has(e.a)?AWAY:INTO,1.2); });
  if(!clean){ for(let k=0;k<4;k++){ const c=k*Math.PI/2, f=.5523*ring, P=(q,l)=>plus(plus(foot,side,ring*Math.cos(q)-l*Math.sin(q)),up,ring*Math.sin(q)+l*Math.cos(q)); strip(P(c,0),P(c,f),P(c+Math.PI/2,-f),P(c+Math.PI/2,0),.66,.7,ink,1.6,1.6,6); } }
  if(bed){ // Over to the other sphere, landing at its own angle, and in through its surface.
    const over=unitOf(plus(ball.c,bed.c,-1)), lean=unitOf(plus(plus(over,[0,0,1],.75),cross([0,0,1],over),.45)), L=plus(bed.c,lean,bed.r), far=len(plus(L,T,-1)), k=.3*far, w=2+.4*Math.sqrt(n);
    strip(T,plus(T,A,k),plus(L,lean,k),L,.7,.88,ink,w,w,28); const s2=unitOf(cross(lean,[.3,.9,.2])), u2=cross(lean,s2), roots=clean?0:Math.min(10,who.length), end=plus(L,lean,-bed.r*.12); strip(L,L,end,end,.86,.9,ink,w,1.4);
    // Each root an open cable, all of them ending at the table there that runs rows sent to it; a clean bud has the one.
    for(let i=0;i<Math.max(roots,1);i++){ const q=2*Math.PI*i/Math.max(roots,1)+.4, away=plus(s2.map(v=>v*Math.cos(q)),u2,Math.sin(q)), fan=roots>1?1:0, col=roots?mouth[i][1]:ink;
      strip(plus(L,lean,-bed.r*.04),plus(plus(L,lean,-bed.r*.12),away,bed.r*.16*fan),plus(plus(L,lean,-bed.r*.34),away,bed.r*.26*fan),bed.to,.88,1,col,1.7,.8); }
  } else strip(T,plus(T,A,ball.r*.03),plus(T,A,ball.r*.05),plus(T,A,ball.r*(clean?.09:.05)),.7,1,ink,1.6+.5*Math.sqrt(n),clean?.6:1.6);
  const mid=at(A,top.h*.55), seat=at(A,.17);
  if(g.unit) [[A,side],[side,up],[up,A]].forEach(([x,y])=>{ const R=ball.r*.3*.5, f=.5523*R, P=(q,l)=>plus(plus(seat,x,R*Math.cos(q)-l*Math.sin(q)),y,R*Math.sin(q)+l*Math.cos(q)); for(let k=0;k<4;k++){ const c=k*Math.PI/2; strip(P(c,0),P(c,f),P(c+Math.PI/2,-f),P(c+Math.PI/2,0),2,2,GOLD,2.2,2.2,8); } });
  if(g.unit){ const u=lay.leaf.get(g.unit.key).p, k=at(unitOf(plus(u,ball.c,-1)),.1); strip(u,k,plus(seat,plus(k,seat,-1),.5),seat,2,2,GOLD,1.2); }   // the table that stands for them, tied to it
  return {g,strips,dots,mid,seat,name:g.unit?n+(g.to?' handed to '+g.to:' tables as one'):n+(g.moving>0?' tables would do as one':' tables could be one, idle now')}; }
)JS"
R"JS(// The spheres the instances sit on, this one first, and each group's bud; the best one here roots in the first linked machine
// that has a table to run rows sent to it (a row worker), at that table.
function budsOf(p,lay){ const own=lay.root.own, balls=own&&own.length>1?own.map(x=>({...x.ball})):[{c:[0,0,0],r:1}]; let rooted=false;
  (p.instances||[]).forEach((x,i)=>{ const t=p.all.find(t=>t.inst===x.inst&&t.rows.some(r=>r.startsWith('nodus.row.worker'))); if(t&&balls[i+1]) balls[i+1].to=lay.leaf.get(t.key).p; }); const able=balls.findIndex((b,i)=>i&&b.to);
  const inst=g=>g.inst?1+p.instances.findIndex(i=>i.inst===g.inst):0, named=to=>p.instances?1+p.instances.findIndex(i=>i.inst.name.toLowerCase()===to.toLowerCase()):0;
  return groupsOf(p).map(g=>{ const at=Math.min(inst(g),balls.length-1); let bed=null; if(g.unit&&g.to) bed=balls[named(g.to)||able]; else if(!g.unit&&!at&&!rooted&&able>0){ bed=balls[able]; rooted=true; } return budOf(g,p,lay,balls[at],bed&&bed.to&&bed!==balls[at]?bed:null); }); }
function budScene(gl,build){ const prog=gl.createProgram(); gl.attachShader(prog,build(gl.VERTEX_SHADER,BUDS_VS)); gl.attachShader(prog,build(gl.FRAGMENT_SHADER,BUDS_FS)); gl.linkProgram(prog); if(!gl.getProgramParameter(prog,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
  const uni={}; ['turn','view','size','stage','mid','seat'].forEach(k=>uni[k]=gl.getUniformLocation(prog,k)); const at=['p','t','way','ink'].map(k=>gl.getAttribLocation(prog,k)), vb=gl.createBuffer(), ib=gl.createBuffer(); let runs=[];
  return { shape(buds){ const v=[], x=[]; runs=buds.map(b=>{ const from=x.length; b.strips.forEach(s=>{ const m=s.pts.length-1, base=v.length/12; s.pts.forEach((c,i)=>{ const d=unitOf(plus(s.pts[Math.min(m,i+1)],s.pts[Math.max(0,i-1)],-1)), f=i/m;
          for(const e of [-1,1]) v.push(...c,...d,e,s.b0+(s.b1-s.b0)*f,s.col[0]/255,s.col[1]/255,s.col[2]/255,s.w0+(s.w1-s.w0)*f); if(i<m){ const k=base+i*2; x.push(k,k+1,k+2,k+2,k+1,k+3); } }); }); return [from,x.length-from,b]; });
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(v),gl.STATIC_DRAW); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,new Uint32Array(x),gl.STATIC_DRAW); },
    draw(w,h,cam,stage){ if(!runs.length) return; gl.useProgram(prog); gl.uniformMatrix3fv(uni.turn,false,cam.turn); gl.uniform4f(uni.view,cam.x,cam.y,cam.r,cam.k); gl.uniform2f(uni.size,w,h);
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); [[3,0],[3,3],[2,6],[4,8]].forEach(([n,o],i)=>{ gl.enableVertexAttribArray(at[i]); gl.vertexAttribPointer(at[i],n,gl.FLOAT,false,48,o*4); });
      runs.forEach(([from,n,b])=>{ gl.uniform3fv(uni.stage,stage(b)); gl.uniform3fv(uni.mid,b.mid); gl.uniform3fv(uni.seat,b.seat); gl.drawElements(gl.TRIANGLES,n,gl.UNSIGNED_INT,from*4); }); } }; }
// How far a bud has come: six seconds to grow out, then, once it is a unit, two and a half to become small.
const settle=u=>{ u=Math.max(0,Math.min(1,u)); return u*u*(3-2*u); };
function budStage(b,now,calm){ const s=kept.buds.get(b.g.key); if(!s) return [1,b.g.unit?1:0]; if(calm) return [1,b.g.unit?1:0]; const grown=Math.min(1,(now-s.since)/6000); return [grown,b.g.unit?settle((now-Math.max(s.unit,s.since+6000))/2500):0]; }
function budsSeen(buds,now){ const next=new Map(); buds.forEach(({g})=>{ const o=kept.buds.get(g.key); next.set(g.key,{since:o?o.since:now,unit:g.unit?(o&&o.unit?o.unit:now):0}); }); kept.buds=next; }
)JS";
}  // namespace house_load
