// The graph page's buds (nodus_graph_edges_page.h draws the rest). A bud is a kit (kit_records.h): a group of tables compiled
// as one row for another instance, and it is drawn only as far as the kit has really got. Compiled here: the group's own
// branches, mirrored in the sphere's surface, closing to one stem, with a strand for each cable it has with the rest, open
// in a ring round the stem's foot. Its source on the way, then built there: the stem grows over to that instance's sphere.
// A kit of this instance curls back into its own sphere and ends at its table beside the group, once laid.
// Laid there: it goes in through that surface, and each root that is really linked runs on to the kit's own table there.
// Handed over: it turns gold, and what crosses its roots runs along it. A group that could become a kit has a label and no
// bud. A unit that stands for its tables in this instance (fused) is a whole bud made small, in a steel sphere.
// A copy of the whole instance (kit_records.h CopyStage) is a bud of the whole sphere: the shell of another sphere, a
// meridian for each row library built again from its source, closed when its canvas is written, tied to this one by the
// link hosted for it; once its graph is seen, the shell is round that instance's own sphere.
// A unit of many tables, or across canvases, is no bud: a steel shell round just the part of the sphere its tables are on,
// closed but for one opening for each cable it really has, that cable running from there. Inside it the tables and their
// cables are drawn in toward the middle and dim: stopped, and whole, so they can take over again at any time.
// Page source; the head's twin is module_library/source/tools/house/graph_view_buds.h.
#pragma once
namespace house_load {
inline constexpr const char* graph_buds_page = R"JS(
const BUDS_VS=`)JS"
#include "nodus_graph_buds_vs.inc"
R"JS(`, BUDS_FS=`precision highp float; )JS"
#include "nodus_graph_buds_fs.inc"
R"JS(`;
const GOLD=[255,196,62], STEEL=[191,207,224], MINT=[176,240,204], INTO=[112,200,255], AWAY=[255,164,120], BUDSTEPS=14;
const unitOf=v=>{ const l=len(v); return v.map(x=>x/l); }, plus=(a,b,s=1)=>a.map((v,i)=>v+b[i]*s), bend=(a,b,c,d,u)=>a.map((v,i)=>(1-u)**3*v+3*u*(1-u)**2*b[i]+3*u*u*(1-u)*c[i]+u**3*d[i]);
// The groups of a reading as tables of its own: [{tables, inside, across, cables, unit, to, key}], units first.
function groupsOf(p){ if(p.budding) return p.budding; const out=[], take=(list,at,inst)=>(list||[]).forEach(g=>{ const c=p.canvases[g[0]+at], ts=c?g[1].map(m=>c.tables[m]):[]; if(!ts.length||ts.some(t=>!t)) return;
    out.push({tables:ts,inside:g[2],across:g[3],cables:g[4],unit:g[5]>=0?c.tables[g[5]]:null,to:g[6],moving:g[7]||0,inst,key:ts.map(t=>t.key).sort().join('|')}); });
  // The units a reading lists itself: [its table, the tables inside, the canvas rows stopped with them, its cables].
  const units=(list,at,inst)=>(list||[]).forEach(([u,ms,hs,ports])=>{ const of=x=>{ const c=p.canvases[x[0]+at]; return c&&c.tables[x[1]]; }, unit=of(u), ts=ms.map(of), holders=hs.map(of).filter(Boolean); if(!unit||ts.some(t=>!t)) return;
    const shell=ts.length>24||ts.some(t=>t.canvas!==ts[0].canvas); out.push({tables:ts,holders,ports:ports.map(([c,m,o])=>({contact:c,t:ts[m],out:!!o})),shell,inside:0,across:0,cables:ports.length,unit,to:'',moving:0,inst,key:shell?'unit:'+unit.key:ts.map(t=>t.key).sort().join('|')}); });
  units(p.units,0,null); (p.instances||[]).forEach(i=>units(i.inst.q.units,i.at,i.inst));
  // The tables being compiled into one row, as far as that has really got: a shell that is not closed yet, round tables that still run.
  const forming=(f,at,inst)=>{ if(!f||!f.tables.length) return; const ts=f.tables.map(([c,m])=>{ const x=p.canvases[c+at]; return x&&x.tables[m]; }); if(ts.every(Boolean)) out.push({tables:ts,holders:[],ports:[],forming:f,inside:0,across:0,cables:0,unit:null,to:'',moving:0,inst,key:'forming:'+(inst?inst.name:'')}); };
  forming(p.fusing,0,null); (p.instances||[]).forEach(i=>forming(i.inst.q.fusing,i.at,i.inst));
  take(p.groups,0,null); (p.instances||[]).forEach(i=>take(i.inst.q.groups,i.at,i.inst)); return p.budding=out; }
// This instance's kits, each with the tables it clones and its ports: [table here, out, root linked, tensors across, root].
// A root is one link between the two instances; it carries one input to the kit, one output back, or both.
function rootsOf(ends){ return [...new Set(ends.map(e=>e.root))].sort((a,b)=>a-b).map(r=>{ const of=ends.filter(e=>e.root===r); return {up:of.every(e=>e.up),into:of.some(e=>!e.out),away:of.some(e=>e.out)}; }); }
function rootWords(ends){ const r=rootsOf(ends), both=r.filter(x=>x.into&&x.away).length, into=r.filter(x=>x.into&&!x.away).length, away=r.length-both-into, up=r.filter(x=>x.up).length;
  return r.length?', '+up+' of '+r.length+' root'+(r.length>1?'s':'')+' linked ('+[both&&both+' both ways',into&&into+' in',away&&away+' out'].filter(Boolean).join(', ')+')':', no roots needed'; }
function kitsOf(p){ if(p.kitted) return p.kitted; return p.kitted=(p.kits||[]).map(k=>{ const c=p.canvases[k.canvas], ts=c?k.tables.map(m=>c.tables[m]):[]; if(!ts.length||ts.some(t=>!t)) return null;
    const sum=out=>k.ends.reduce((a,e)=>a+(!!e[1]===out?e[3]:0),0), per=p.run>0?1/p.run:0;
    return {tables:ts,kit:k,unit:null,to:'',inst:null,moving:0,key:ts.map(t=>t.key).sort().join('|'),rate:[sum(false)*per,sum(true)*per],ends:k.ends.map(e=>({t:c.tables[e[0]],out:!!e[1],up:!!e[2],root:e[4]||0})).filter(e=>ts.includes(e.t))}; }).filter(Boolean); }
// A kit carried whole takes its row libraries' sources with it: how many are packed here, and built there, so far.
const kitParts=k=>{ const [all,packed,built]=k.parts||[0,0,0]; return !all?'':packed<all?': '+packed+' of '+all+' row sources packed'+(built?', '+built+' built on '+(k.to||'the other instance'):''):': '+built+' of '+all+' rows built on '+(k.to||'the other instance'); };
const kitName=(k,n)=>{ const to=k.to||'the other instance', up=k.ends.filter(e=>e[2]).length; if(k.parts&&k.stage<4&&!k.handed&&!k.lifted) return 'kit of '+n+kitParts(k); return k.handed?n+(k.local?' tables running as one here':' tables running on '+to):k.stage===5?'kit of '+n+' refused'+(k.parts?' with '+k.parts[2]+' of '+k.parts[0]+' rows built':'')+(k.said?': '+k.said.slice(0,160):''):k.lifted||k.stage===6?'kit of '+n+' taken back'
  :k.stage===4&&k.local?'kit of '+n+' laid here, beside them':k.stage===4?'kit of '+n+' laid on '+to+rootWords(k.ends.map(e=>({out:!!e[1],up:!!e[2],root:e[4]||0}))):k.stage===3?'kit of '+n+' built on '+to:k.stage===2?'kit of '+n+': source on its way to '+to:'kit of '+n+' compiled here'; };
// A kit of this instance (k.local) has its own table beside the group, in the same canvas: where it is, once it is laid.
const localAt=(g,p,lay)=>{ const k=g.kit, c=k&&k.local&&k.table>=0?p.canvases[k.canvas]:null, t=c&&c.tables[k.table], f=t&&lay.leaf.get(t.key); return f?f.p:null; };
// Tables one unit stands for, and the unit; and a kit's tables once another instance runs them: what gold bands mark.
// Inside a shell nothing is banded, being asleep: the shell and its own cables are.
const asleepOf=p=>{ if(p.asleep) return p.asleep; const s=new Set(); groupsOf(p).forEach(g=>{ if(g.shell){ g.tables.forEach(t=>s.add(t)); g.holders.forEach(t=>s.add(t)); } }); return p.asleep=s; };
// Where a unit's cable goes through its shell, or to its bud: over the table whose cable it was. A contact with no table inside has none.
const SHELL_OFF=.1;
function openingOf(p,lay,t,contact){ if(!p.openings){ p.openings=new Map(); groupsOf(p).forEach(g=>{ if(g.unit) g.ports.forEach(o=>p.openings.set(g.unit.key+'#'+o.contact,{...o,off:g.shell?SHELL_OFF:0})); }); }
  const o=p.openings.get(t.key+'#'+contact), leaf=o&&lay.leaf.get(o.t.key); if(!leaf) return null; const c=(leaf.on||ORIGIN).c; return {leaf,out:o.out,p:leaf.p.map((v,d)=>c[d]+(v-c[d])*(1+o.off))}; }
const fusionBands=p=>{ const marks=new Map();
  kitsOf(p).forEach(g=>{ if(g.kit.handed) g.tables.forEach(t=>marks.set(t,5)); });
  groupsOf(p).forEach(g=>{ if(g.unit){ marks.set(g.unit,1); if(!g.shell) g.tables.forEach(t=>marks.set(t,1)); } });
  return marks; };
// A unit's shell. The sphere's band is taken as a grid; the cells its tables lie on are the part it covers. Its rim is
// where those end, and lighter ribs go over them, round and across.
function shellOf(g,p,lay,ball){ const latitude=ball.sliceBand||BAND, strips=[], NL=180, NB=12, L0=-Math.PI/2, dl=2*Math.PI/NL, db=2*latitude/NB, R=ball.r*(1+SHELL_OFF), put=(l,b,r=R)=>plus(ball.c,[Math.cos(b)*Math.cos(l),Math.cos(b)*Math.sin(l),Math.sin(b)],r);
  const on=new Uint8Array(graphGeometry.memory.buffer,graphGeometry.nodus_graph_shell_mask(),NL*NB);
  on.fill(0);
  g.tables.concat(g.holders).forEach(t=>graphGeometry.nodus_graph_shell_patch(...lay.leaf.get(t.key).box,latitude));
  const has=(i,j)=>j>=0&&j<NB&&on[((i+NL)%NL)*NB+j]===1, line=(pts,f0,f1,col,w)=>strips.push({pts,b0:.05+.8*f0,b1:.05+.8*f1,col,w0:w,w1:w}), DIM=STEEL.map(v=>v*.72);
  // `kind`: 0 nothing here, 1 a rib, 2 the rim. Runs of one kind are one strip.
  const runs=(n,kind,at,f)=>{ for(let i=0;i<n;){ const k=kind(i); if(!k){ i++; continue; } let e=i+1; while(e<n&&kind(e)===k&&e-i<30) e++; const pts=[]; for(let q=i;q<=e;q++) pts.push(at(q)); if(pts.length<3) pts.splice(1,0,pts[0].map((v,d)=>(v+pts[1][d])/2)); line(pts,f(i),f(e),k===2?STEEL:DIM,k===2?2.6:1); i=e; } };
  for(let j=0;j<=NB;j++) runs(NL,i=>has(i,j-1)!==has(i,j)?2:has(i,j)&&j%3===0?1:0,i=>put(L0+i*dl,-latitude+j*db),i=>i/NL);
  for(let i=0;i<NL;i++) runs(NB,j=>has(i-1,j)!==has(i,j)?2:has(i,j)&&i%5===0?1:0,j=>put(L0+i*dl,-latitude+j*db),()=>i/NL);
  // Its openings, one a cable: into it, out of it.
  g.ports.forEach(o=>{ const at=openingOf(p,lay,g.unit,o.contact); if(!at) return; const d=unitOf(plus(at.p,ball.c,-1)), side=unitOf(cross(d,Math.abs(d[2])<.9?[0,0,1]:[1,0,0])), up=cross(d,side), pts=[]; for(let k=0;k<=8;k++) pts.push(plus(plus(at.p,side,ball.r*.012*Math.cos(k*Math.PI/4)),up,ball.r*.012*Math.sin(k*Math.PI/4))); line(pts,1.02,1.18,o.out?AWAY:INTO,1.8); });
  // The one table that runs, tied to the shell where that is nearest.
  const u=g.unit?lay.leaf.get(g.unit.key).p:plus(ball.c,[0,0,1],ball.r), du=unitOf(plus(u,ball.c,-1)); let best=-2, near=null; for(let i=0;i<NL;i++) for(let j=0;j<NB;j++) if(on[i*NB+j]){ const q=put(L0+(i+.5)*dl,-latitude+(j+.5)*db), c=unitOf(plus(q,ball.c,-1)), dot=c[0]*du[0]+c[1]*du[1]+c[2]*du[2]; if(dot>best){ best=dot; near=q; } }
  if(near&&g.unit){ const lift=plus(ball.c,du,R*1.02), pts=[]; for(let k=0;k<=BUDSTEPS;k++) pts.push(bend(u,lift,lift,near,k/BUDSTEPS)); line(pts,.95,1.18,STEEL,2.2); }
  const mid=near?plus(ball.c,unitOf(plus(near,ball.c,-1)),R*1.03):plus(ball.c,du,R);
  return {g,strips,dots:[],mid,seat:mid,ink:STEEL,called:g.tables.length,name:g.forming?fusingName(g.forming):g.tables.length+' tables run as one row, asleep inside'}; }
)JS"
R"JS(const fusingFor=s=>s<60?s+' s':Math.floor(s/60)+' min '+s%60+' s', fusingName=f=>f.now+', '+fusingFor(f.for);
// A unit's bud flowers out of the shell. What its tables were joined to it keeps: every cable that comes to one of them from
// outside goes on from where it ends, thinner and thinner, like a tendril. Together they are its soil: they lie on the shell round
// it and crest at the radius of the unit test's sphere (SOIL). From a ring round the bud they rise to its ball, which stands clear
// of them with the tables in it. The ring is as wide as so many need side by side, and they come to it in the order they lie
// round it, so none crosses another. They reach out while the bud draws in (way 2 to 3).
const SOIL=.055, BALL=.15, SEAT=SOIL+.05+BALL, STRAND=.012, TENDRILS=240, REACH=[2.02,2.98], sway=x=>{ x=Math.max(0,Math.min(1,x)); return x*x*(3-2*x); };
const dot3=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2], across=A=>{ const side=unitOf(cross(A,Math.abs(A[2])<.9?[0,0,1]:[1,0,0])); return [side,cross(A,side)]; };
// Once it runs, most of them hang on the unit's own table, each at the contact of the table inside whose cable it was.
const heldBy=(g,p,lay)=>{ const mine=new Set(g.tables), port=new Map(g.ports.map(o=>[o.contact,o.t])), of=(t,c)=>t===g.unit?port.get(c):mine.has(t)?t:undefined, out=[];
  for(const e of pathsOf(p)){ if(e.a===g.unit&&!port.has(e.ca)||e.b===g.unit&&!port.has(e.cb)) continue; const a=of(e.a,e.ca), b=of(e.b,e.cb), leaf=!a!==!b&&lay.leaf.get((a||b).key); if(leaf&&out.length<TENDRILS) out.push({away:!!a,p:leaf.p}); } return out; };
const ringOf=n=>Math.max(.2,Math.min(.6,n*STRAND/(2*Math.PI)));
function tendrilsOf(held,ball,A){ const [side,up]=across(A), n=held.length, R=ringOf(n), seat=plus(ball.c,A,ball.r*(1+SEAT)), way=q=>plus(side.map(v=>v*Math.cos(q)),up,Math.sin(q));
  const out=held.map(e=>{ const f=plus(e.p,ball.c,-1), d=len(f)>1e-4?unitOf(f):A; return {...e,far:Math.acos(Math.max(-1,Math.min(1,dot3(d,A)))),q:Math.atan2(dot3(d,up),dot3(d,side))}; }).sort((a,b)=>a.q-b.q);
  let sx=0,sy=0; out.forEach((t,i)=>{ const q=t.q-2*Math.PI*i/n; sx+=Math.cos(q); sy+=Math.sin(q); }); const turn=Math.atan2(sy,sx);
  return out.map((t,i)=>{ let by=2*Math.PI*i/n+turn-t.q; by-=2*Math.PI*Math.round(by/(2*Math.PI)); const wide=t.far>R?Math.min(t.far,4*R):t.far, high=SOIL*(.55+.15*(i%4)), pts=[t.p];
    for(let k=1;k<=26;k++){ const f=k/26, r=t.far+(R-t.far)*f, q=t.q+by*sway((wide-r)/((wide-R)||1e-6)); pts.push(plus(ball.c,plus(A.map(v=>v*Math.cos(r)),way(q),Math.sin(r)),ball.r*(1+high*sway(f*5)))); }
    const S=pts[26], round=way(t.q+by), lean=[.35,.8,-.1][i%3], L=plus(seat,plus(round.map(v=>v*Math.cos(lean)),A,-Math.sin(lean)),ball.r*BALL), k1=plus(plus(S,round,ball.r*.03),A,ball.r*.05), k2=plus(L,plus(L,seat,-1),.5);
    for(let k=1;k<=10;k++) pts.push(bend(S,k1,k2,L,k/10)); return {pts,b0:REACH[0],b1:REACH[1],col:t.away?AWAY:INTO,w0:1.7,w1:.35}; }); }
// Where a unit's bud stands: over its tables, or as near as leaves the ones before it their ground.
function groundFor(A,n,ball,taken){ const R=Math.max(ringOf(n)+.02,.16); for(let k=0;k<40;k++){ let moved=false; for(const o of taken){ if(o.ball!==ball) continue; const c=Math.max(-1,Math.min(1,dot3(A,o.A))), need=R+o.R-Math.acos(c); if(need<=1e-4) continue;
      const off=plus(A,o.A,-c), w=len(off)>1e-4&&Math.abs(c)<1-1e-9?unitOf(off):across(A)[0]; A=unitOf(plus(A.map(v=>v*Math.cos(need)),unitOf(plus(w,A,-dot3(w,A))),Math.sin(need))); moved=true; } if(!moved) break; } taken.push({ball,A,R}); return A; }
// One bud's strips. `ball` is the sphere it grows on, `bed` the one it roots in or null.
function budOf(g,p,lay,ball,bed,taken=[]){ let n=g.tables.length, called=n; const strips=[], at=(d,h)=>plus(ball.c,d,ball.r*(1+h)), ink=g.unit?STEEL:g.kit&&g.kit.handed?GOLD:g.kit&&g.kit.stage===5?[150,150,160]:MINT;
  const strip=(a,b,c,d,b0,b1,col,w0,w1=w0,m=BUDSTEPS)=>{ const pts=[]; for(let i=0;i<=m;i++) pts.push(bend(a,b,c,d,i/m)); strips.push({pts,b0,b1,col,w0,w1}); };
  let high=.2+.26*Math.sqrt(Math.min(1,n/12)), nodes=g.tables.map((t,i)=>({d:unitOf(plus(lay.leaf.get(t.key).p,ball.c,-1)),n:1,h:.05,when:.06+.8*i/n,leaf:true}));
  // A table carried whole buds with the canvases it holds: a thread for each one, from the middle of its tables.
  if(g.kit&&g.kit.parts&&n===1){ const held=[]; (function under(t){ (t.kids||[]).forEach(c=>{ const cv=p.canvases[c]; if(!cv) return; const at=cv.tables.map(x=>lay.leaf.get(x.key)).filter(Boolean); if(at.length) held.push({d:unitOf(at.reduce((a,x)=>plus(a,plus(x.p,ball.c,-1),1),[0,0,0])),n:at.length}); cv.tables.forEach(under); }); })(g.tables[0]);
    if(held.length>1){ nodes=held.slice(0,160).map((x,i,all)=>({d:x.d,n:1,h:.05,when:.06+.8*i/all.length,leaf:true})); n=nodes.length; high=.2+.26*Math.sqrt(Math.min(1,n/12)); called=g.tables[0].name+' and its '+held.length+' canvases'; } }
  const leaves=nodes.slice(), dots=[];
  // The table's own thread to its mirrored self, then branch by branch, the nearest two at a time, up to one stem.
  leaves.forEach((x,i)=>{ x.p=at(x.d,x.h); const f=at(x.d,0); strip(f,f,x.p,x.p,x.when-.05,x.when,ink,1.1); dots.push({p:x.p,born:x.when}); });
  while(nodes.length>1){ let best=[9,0,1]; for(let i=0;i<nodes.length;i++) for(let j=i+1;j<nodes.length;j++){ const q=len(plus(nodes[i].d,nodes[j].d,-1)); if(q<best[0]) best=[q,i,j]; }
    const [,i,j]=best, a=nodes[i], b=nodes[j], c={d:unitOf(plus(a.d.map(v=>v*a.n),b.d,b.n)),n:a.n+b.n,when:Math.max(a.when,b.when)+.07}; c.h=Math.max(a.h,b.h)+.02+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.7)*.5; c.h=Math.max(c.h,.05+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.6));
    c.p=at(c.d,c.h); [a,b].forEach(x=>strip(x.p,at(x.d,x.h+(c.h-x.h)*.6),at(c.d,c.h-(c.h-x.h)*.35),c.p,x.when,c.when,ink,1+.55*Math.sqrt(x.n),1+.55*Math.sqrt(c.n)));
    nodes=nodes.filter((_,k)=>k!==i&&k!==j).concat([c]); }
  const top=nodes[0], A=top.d, T=top.p, side=unitOf(cross(A,Math.abs(A[2])<.9?[0,0,1]:[1,0,0])), up=cross(A,side), fit=.62/top.when; strips.forEach(s=>{ s.b0*=fit; s.b1*=fit; }); dots.forEach(d=>d.born*=fit);
  // Every cable the kit has with the rest, one for each of its ports: a strand from its table up to the stem's foot. One way in and out closes; more stand open.
  const mine=new Set(g.tables), who=g.kit?g.ends.map(e=>e.out?{a:e.t,b:null,up:e.up}:{a:null,b:e.t,up:e.up}):[], clean=who.length<=2, ring=clean?0:ball.r*(.035+.0022*who.length);
  const foot=plus(T,A,ball.r*.03), mouth=[]; who.forEach((e,i)=>{ const x=leaves[Math.min(leaves.length-1,g.tables.indexOf(mine.has(e.a)?e.a:e.b))], q=2*Math.PI*i/who.length, o=plus(plus(foot,side,ring*Math.cos(q)),up,ring*Math.sin(q)); mouth.push([o,mine.has(e.a)?AWAY:INTO,q]);
    strip(x.p,at(x.d,top.h*.8),plus(o,A,-ball.r*top.h*.3),o,.56,.7,mine.has(e.a)?AWAY:INTO,1.2); });
  if(!clean){ for(let k=0;k<4;k++){ const c=k*Math.PI/2, f=.5523*ring, P=(q,l)=>plus(plus(foot,side,ring*Math.cos(q)-l*Math.sin(q)),up,ring*Math.sin(q)+l*Math.cos(q)); strip(P(c,0),P(c,f),P(c+Math.PI/2,-f),P(c+Math.PI/2,0),.66,.7,ink,1.6,1.6,6); } }
  const back=bed?null:localAt(g,p,lay);
  if(bed){ // Over to the other sphere, landing at its own angle, and in through its surface.
    const over=unitOf(plus(ball.c,bed.c,-1)), lean=unitOf(plus(plus(over,[0,0,1],.75),cross([0,0,1],over),.45)), L=plus(bed.c,lean,bed.r), far=len(plus(L,T,-1)), k=.3*far, w=2+.4*Math.sqrt(n);
    strip(T,plus(T,A,k),plus(L,lean,k),L,.7,.88,ink,w,w,28); const s2=unitOf(cross(lean,[.3,.9,.2])), u2=cross(lean,s2), end=plus(L,lean,-bed.r*.12); strip(L,L,end,end,.86,.9,ink,w,1.4);
    // Each root a link of its own, drawn once it is open, ending at the kit's table over there: one strand in for an
    // input it carries, one out for an output, side by side when it carries both. A unit that is not a kit has the one.
    const roots=g.kit?rootsOf(g.ends).slice(0,10):[{up:true}];
    roots.forEach((r,i)=>{ if(!r.up) return; const q=2*Math.PI*i/roots.length+.4, away=plus(s2.map(v=>v*Math.cos(q)),u2,Math.sin(q)), fan=roots.length>1?1:0, by=cross(lean,away);
      const lay=(col,s)=>{ const o=x=>plus(x,by,bed.r*.016*s); strip(o(plus(L,lean,-bed.r*.04)),o(plus(plus(L,lean,-bed.r*.12),away,bed.r*.16*fan)),o(plus(plus(L,lean,-bed.r*.34),away,bed.r*.26*fan)),o(bed.to),.88,1,col,1.7,.8); };
      if(r.into&&r.away){ lay(INTO,1); lay(AWAY,-1); } else lay(r.into?INTO:r.away?AWAY:ink,0); });
  } else if(back){ // A kit of this instance: the stem curls back in through its own sphere's surface, to the kit's table.
    const d=unitOf(plus(back,ball.c,-1)), L=plus(ball.c,d,ball.r), k=.3*len(plus(L,T,-1)), w=2+.4*Math.sqrt(n); strip(T,plus(T,A,k),plus(L,d,k),L,.7,.88,ink,w,w,28); strip(L,plus(L,d,-ball.r*.05),plus(back,d,ball.r*.05),back,.86,1,ink,w,.8);
  } else strip(T,plus(T,A,ball.r*.03),plus(T,A,ball.r*.05),plus(T,A,ball.r*(clean?.09:.05)),.7,1,ink,1.6+.5*Math.sqrt(n),clean?.6:1.6);
  const held=g.unit?heldBy(g,p,lay):[], over=g.unit?groundFor(A,held.length,ball,taken):A, mid=at(A,top.h*.55), seat=at(over,g.unit?SEAT:.17);
  if(g.unit&&!g.unit.capsule) [[A,side],[side,up],[up,A]].forEach(([x,y])=>{ const R=ball.r*BALL, f=.5523*R, P=(q,l)=>plus(plus(seat,x,R*Math.cos(q)-l*Math.sin(q)),y,R*Math.sin(q)+l*Math.cos(q)); for(let k=0;k<4;k++){ const c=k*Math.PI/2; strip(P(c,0),P(c,f),P(c+Math.PI/2,-f),P(c+Math.PI/2,0),2,2,STEEL,2.2,2.2,8); } });
  if(g.unit){ const u=lay.leaf.get(g.unit.key).p, k=at(unitOf(plus(u,ball.c,-1)),.1); strip(u,k,plus(seat,plus(k,seat,-1),.5),seat,2,2,STEEL,1.2); strips.push(...tendrilsOf(held,ball,over)); }   // the table that stands for them, tied to it
  const pack=g.unit?Math.min(.26,ball.r*BALL*.82/Math.max(1e-6,...leaves.map(x=>Math.hypot(...plus(x.p,mid,-1))))):.26, lifted=g.unit?new Map(leaves.map((x,i)=>[g.tables[i],plus(seat,plus(x.p,mid,-1),pack)])):null;
  return {g,strips,dots,mid,seat,ink,called,lifted,pack,over,base:[...ball.c,ball.r],name:g.kit?kitName(g.kit,called):n+(g.to?' handed to '+g.to:' tables as one')}; }
)JS"
R"JS(// The middle of each instance's sphere: a clear ball for all of it at once. Size: the time its tables take in a game tick.
// Red: how many of its moving paths are full or refusing. Green: how near it is to 60 ticks a second. Blue: bytes a second.
// How solid: how many of its tables are awake. The comets are drawn over it, so they show on their way through.
const ballsOf=lay=>{ const own=lay.root.own; return own&&own.length>1?own.map(x=>({...x.ball})):[{c:[0,0,0],r:1}]; };
)JS"
R"JS(// The work stacked on an instance's tick: the time its top canvas's tables hold the tick for, those on their own clock left
// out, followed down through the canvases they hold to the tables that take it. Tables of one canvas that ran at the same time
// share the time their holder took.
const TICK=1e3/60;
function stackOf(p,inst){ const inner=new Set(p.all.flatMap(t=>t.kids)), took=new Map(), onTick=ts=>ts.filter(t=>t.mode!==3&&perTick(p,t)>0);
  const down=(t,ms)=>{ const kids=onTick(t.kids.flatMap(k=>p.canvases[k]?p.canvases[k].tables:[])), sum=kids.reduce((a,k)=>a+perTick(p,k),0), scale=sum>ms?ms/sum:1; took.set(t,ms-sum*scale); kids.forEach(k=>down(k,perTick(p,k)*scale)); };
  const top=onTick(p.canvases.filter(c=>!inner.has(c.id)).flatMap(c=>c.tables).filter(t=>t.inst===inst)), all=top.reduce((a,t)=>a+perTick(p,t),0); top.forEach(t=>down(t,perTick(p,t)));
  const free=p.all.filter(t=>t.inst===inst&&t.mode===3).reduce((a,t)=>a+perTick(p,t),0), most=[...took].sort((a,b)=>b[1]-a[1]), short=t=>t.name.split('/').pop().slice(0,24);
  return {all,most:most.slice(0,12).map(x=>x[1]),name:'on the tick '+ms(all)+' of '+ms(TICK)+(most.length?': '+most.slice(0,2).map(([t,v])=>short(t)+' '+ms(v)).join(', '):'')+(free>.005?'; off it '+ms(free):'')}; }
// Its ring: once round is a 60th of a second, the tables that take the most first, the rest as one. What is over goes round
// again outside, in red.
function tickRing(o,core,q,r,turn,alpha){ if(!(core.stack.all>0)||r<5) return 0; const wide=Math.max(2,r*.09), from=-Math.PI/2, full=2*Math.PI, unit=Math.min(1,turn), arc=(a,b,rr,col)=>{ if(b<=a) return; o.strokeStyle=col; o.beginPath(); o.arc(q[0],q[1],rr,from+a*full,from+b*full); o.stroke(); };
  o.lineWidth=wide; arc(0,1,r,'rgba(130,130,160,'+.2*alpha+')'); const warm=k=>'hsla('+(140-140*Math.max(0,Math.min(1,(turn-.5)/.5))).toFixed(0)+',75%,'+k+'%,'+alpha+')', gap=.8/r/full*2;
  let at=0; core.stack.most.concat(core.stack.all).forEach((v,i,l)=>{ const b=i===l.length-1?turn:at+v/core.stack.all*turn; arc(at,Math.min(unit,Math.max(at,b-gap)),r,warm(i===l.length-1?38:i%2?52:64)); at=b; });
  if(turn>1) arc(0,Math.min(1,turn-1),r+wide*1.5,'rgba(255,60,50,'+alpha+')'); return r+wide*(turn>1?2:.5); }
// What a Free table's clock can follow besides (graph_policy.h follow_tick, follow_path): the ticks of any canvas, the packets
// of its own cables or of the cable last looked at.
const followTick=c=>-16-c, followPath=(c,i)=>-(2**24)-(c+1)*32768-i, cableName=e=>e.a.name.split('/').pop()+' \u2192 '+e.b.name.split('/').pop();
function followable(p,t,many,cable){ const mine=pathsOf(p).filter(e=>!e.link&&!e.a.inst&&!e.b.inst&&((!many&&(e.a===t||e.b===t))||cable&&e.canvas===cable[0]&&e.index===cable[1]));
  const holds=p.all.filter(x=>!x.inst&&x.kids.length&&!x.kids.includes(t.canvas)).sort((a,b)=>a.name.length-b.name.length);
  return mine.map(e=>['each packet of '+cableName(e)+' ('+metric(e.pps||0)+'/s)',followPath(e.canvas,e.index)]).concat(t.canvas?[['each tick of the whole house',followTick(0)]]:[],holds.flatMap(x=>x.kids.map(k=>['each tick of '+x.name,followTick(k)]))); }
function followed(p,v){ if(v>-(2**24)){ const h=p.all.find(x=>!x.inst&&x.kids.includes(-16-v)); return 'each tick of '+(h?h.name:'the whole house'); }
  const n=-(2**24)-v, c=Math.floor(n/32768)-1, e=pathsOf(p).find(e=>!e.link&&!e.a.inst&&e.canvas===c&&e.index===n%32768); return 'each packet of '+(e?cableName(e):'a cable'); }
const MIN_CORE_RADIUS=.06;
function coresOf(p,lay){ const asleep=asleepOf(p), moving=pathsOf(p).filter(e=>e.on&&e.pps>0), unit=v=>Math.max(0,Math.min(1,v));
  return ballsOf(lay).map((ball,i)=>{ const inst=i?p.instances[i-1].inst:undefined, clock=inst||p, ts=p.all.filter(t=>t.inst===inst&&!t.kids.length), of=moving.filter(e=>!e.link&&e.a.inst===inst), up=ts.filter(t=>!asleep.has(t)&&t.capsule!=='dormant'&&t.capsule!=='failed').length;
    const time=ts.reduce((a,t)=>a+perTick(p,t),0), rate=clock.run>0?clock.ticks/clock.run:0, bytes=of.reduce((a,e)=>a+e.bps,0), full=of.length?of.filter(e=>e.alert).length/of.length:0, awake=ts.length?up/ts.length:0;
    const stack=stackOf(p,inst); return {key:inst?inst.name:'',ball:lay.root.own?.[i]?.ball||ORIGIN,c:ball.c,r:ball.r,stack,look:[ball.r*(MIN_CORE_RADIUS+.18*unit(Math.sqrt(time/50))),unit(Math.sqrt(full)),unit(rate/60),unit(Math.log10(1+bytes)/9),awake,stack.all/TICK],
      name:ms(time)+' a tick, '+rate.toFixed(0)+' ticks/s, '+(100*full).toFixed(full&&full<.1?1:0)+'% full, '+metric(bytes)+'B/s, '+up+' of '+ts.length+' tables awake'}; }); }
// The spheres the instances sit on, this one first; each kit's bud, rooting in the sphere of the instance it is for, at its own
// table there once that is laid; each unit's; and for a group that could become a kit, its label.
// The capsid sits inside the unit sphere. A standalone compiled table has the
// same unit radius around its table where it has no retained members to draw.
function capsuleSpheres(p,lay,buds){
  const unit=new Map(buds.filter(b=>b.g.unit).map(b=>[b.g.unit,b]));
  return p.all.filter(t=>t.capsule&&lay.leaf.has(t.key)).map(t=>{
    const leaf=lay.leaf.get(t.key), b=unit.get(t), ball=leaf.on||ORIGIN;
    return {t, center:b?.g.shell?ball.c:b?.seat||leaf.p,
            radius:b?.g.shell?ball.r*(1+SHELL_OFF):ball.r*.15};
  });
}
function paintSphere(o,x,y,r,ink,alpha,front=false){
  if(r<=0||alpha<=0) return;
  const g=o.createRadialGradient(x-r*.12,y-r*.14,0,x,y,r);
  [[0,.2],[.55,.26],[.82,.5],[.95,1],[1,0]].forEach(([d,f])=>{
    const opacity=alpha*f, face=opacity*.55;
    g.addColorStop(d,'rgba('+ink+','+(front?face:(opacity-face)/(1-face)).toFixed(3)+')');
  });
  o.fillStyle=g; o.beginPath(); o.arc(x,y,r,0,7); o.fill();
}
function budsOf(p,lay){ const balls=ballsOf(lay), out=[], had=new Set(), taken=[];
  const instOf=g=>g.inst?1+p.instances.findIndex(i=>i.inst===g.inst):0, named=to=>p.instances&&to?1+p.instances.findIndex(i=>i.inst.link===to||i.inst.name.toLowerCase()===String(to).toLowerCase()):0;
  const there=(i,test)=>{ const x=p.instances&&p.instances[i-1], t=x&&p.all.find(t=>t.inst===x.inst&&test(t)); return t?lay.leaf.get(t.key).p:null; }, worker=i=>there(i,t=>t.rows.some(r=>r.startsWith('nodus.row.worker')));
  kitsOf(p).forEach(g=>{ had.add(g.key); const i=named(g.kit.peer), to=i>0&&balls[i]?there(i,t=>t.name.endsWith('kit '+g.kit.name))||worker(i):null; g.kit.to=i>0?p.instances[i-1].inst.name:''; out.push(budOf(g,p,lay,balls[0],to?{...balls[i],to}:null)); });
  groupsOf(p).forEach(g=>{ if(had.has(g.key)) return;
    const first=g.tables[0]||g.holders?.[0]||g.unit, fitted=first&&lay.leaf.get(first.key)?.on;
    const ball=fitted?.sliceBand?fitted:balls[Math.min(instOf(g),balls.length-1)];
    if(g.shell||g.forming){ out.push(shellOf(g,p,lay,ball)); return; }
    if(g.unit){ const i=named(g.to), to=i>0&&balls[i]&&balls[i]!==ball?worker(i):null; out.push(budOf(g,p,lay,ball,to?{...balls[i],to}:null,taken)); return; }
    const d=unitOf(g.tables.reduce((s,t)=>plus(s,unitOf(plus(lay.leaf.get(t.key).p,ball.c,-1))),[0,0,0])), mid=plus(ball.c,d,ball.r*1.07);
    out.push({g,strips:[],dots:[],mid,seat:mid,hint:true,ink:MINT,name:g.tables.length+(g.moving>0?' tables would do as one':' tables could be one, idle now')}); });
  // An unseen copy hangs away from the other spheres, each a turn further round.
  let clear=[0,0,0], unseen=0; balls.slice(1).forEach(b=>{ clear=plus(clear,unitOf(plus(balls[0].c,b.c,-1)),1); }); const lean=len(clear)>.2?Math.atan2(clear[1],clear[0]):.67;
  (p.copies||[]).forEach(c=>{ const i=c.stage===5?named(c.name):0, bed=i>0&&balls[i]?balls[i]:null, q=lean+.9*(bed?0:unseen++); out.push(copyBud(c,balls[0],bed,[Math.cos(q),Math.sin(q),0])); });
  return out; }
// A whole-instance copy's bud. `bed` is its own sphere once it is seen as an instance; until then its shell hangs off this
// one towards `away`, in the plane the spheres lie in.
const copyName=c=>{ const w='copy '+c.name, of=c.built+' of '+c.rows+' row libraries built from source';
  return c.stage===6?w+' refused'+(c.said?': '+c.said.slice(0,70):''):c.stage===7?w+': its process ended':c.stage===5?w+' runs as an instance of its own ('+(c.child?'child process'+(c.pid?' '+c.pid:''):'independent process')+'; '+of+')'
    :c.stage===4?w+' has dialled in':c.stage===3?w+' started as a child'+(c.pid?' (process '+c.pid+')':''):c.stage===2?w+' written, '+of+'; it waits to be started':w+': '+c.done+' of '+c.rows+' row libraries done'; };
const copyWant=c=>c.stage===5?1:c.stage===4?.85:c.stage===3||c.stage===7?.7:c.stage===2?.62:.1+.45*(c.rows?Math.min(1,c.done/c.rows):0);
function copyBud(c,ball,bed,away){ const strips=[], ink=c.stage>=6?[150,150,160]:MINT, strip=(a,b,cc,d,b0,b1,col,w0,w1=w0,m=BUDSTEPS)=>{ const pts=[]; for(let i=0;i<=m;i++) pts.push(bend(a,b,cc,d,i/m)); strips.push({pts,b0,b1,col,w0,w1}); };
  const D=bed?unitOf(plus(bed.c,ball.c,-1)):away, R=bed?bed.r*1.04:ball.r*.34, C=bed?bed.c:plus(ball.c,D,ball.r+R*1.3), side=unitOf(cross(D,Math.abs(D[2])<.9?[0,0,1]:[1,0,0])), up=cross(D,side);
  const P=plus(ball.c,D,ball.r), near=plus(C,D,-R), k=.3*len(plus(near,P,-1)), f=.5523*R;
  // A circle of the shell through x and y, begun at -x (where the tie lands when x is the way over), a quarter at a time.
  const circle=(x,y,b0,b1,col,w)=>{ const Q=(q,l)=>plus(plus(C,x,R*Math.cos(q)-l*Math.sin(q)),y,R*Math.sin(q)+l*Math.cos(q)); for(let j=0;j<4;j++){ const q=Math.PI+j*Math.PI/2; strip(Q(q,0),Q(q,f),Q(q+Math.PI/2,-f),Q(q+Math.PI/2,0),b0+(b1-b0)*j/4,b0+(b1-b0)*(j+1)/4,col,w,w,10); } };
  strip(P,plus(P,D,k),plus(near,D,-k),near,0,.1,ink,1.5,1.5,20);                                    // the link hosted for it: there from the start
  const M=Math.max(3,Math.min(12,c.rows||3)); for(let i=0;i<M;i++){ const a=Math.PI*i/M; circle(D,plus(side.map(v=>v*Math.cos(a)),up,Math.sin(a)),.1+.45*i/M,.1+.45*(i+1)/M,ink,1.2); }   // a meridian a library
  circle(side,up,.56,.62,ink,1.7);                                                                  // written: the shell closes
  const by=side.map(v=>v*ball.r*.014), o=(x,s)=>plus(x,by,s);
  strip(o(P,1),o(plus(P,D,k),1),o(plus(near,D,-k),1),o(near,1),.62,.7,ink,1.5,1.5,20);              // started: its process holds the other end
  strip(o(P,-1),o(plus(P,D,k),-1),o(plus(near,D,-k),-1),o(near,-1),.7,.85,INTO,1.5,1.5,20);         // dialled in
  circle(plus(D.map(v=>v*.7071),up,.7071),side,.85,1,INTO,1.5);                                     // seen: an instance of its own
  const mid=plus(C,up,R*1.18); return {g:{copy:c,key:'copy:'+c.name,tables:[],kit:null,unit:null},strips,dots:[],mid,seat:mid,hint:true,ink,name:copyName(c)}; }
function budScene(gl,build){ const prog=gl.createProgram(); gl.attachShader(prog,build(gl.VERTEX_SHADER,BUDS_VS)); gl.attachShader(prog,build(gl.FRAGMENT_SHADER,BUDS_FS)); gl.linkProgram(prog); if(!gl.getProgramParameter(prog,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
  const uni={}; ['turn','view','size','stage','mid','seat','flow','capsid','base','rise'].forEach(k=>uni[k]=gl.getUniformLocation(prog,k)); const at=['p','t','way','ink'].map(k=>gl.getAttribLocation(prog,k)), vb=gl.createBuffer(), ib=gl.createBuffer(); let runs=[];
  return { shape(buds){ const v=[], x=[]; runs=buds.map(b=>{ const from=x.length; b.strips.forEach(s=>{ const m=s.pts.length-1, base=v.length/12; s.pts.forEach((c,i)=>{ const d=unitOf(plus(s.pts[Math.min(m,i+1)],s.pts[Math.max(0,i-1)],-1)), f=i/m;
          for(const e of [-1,1]) v.push(...c,...d,e,s.b0+(s.b1-s.b0)*f,s.col[0]/255,s.col[1]/255,s.col[2]/255,s.w0+(s.w1-s.w0)*f); if(i<m){ const k=base+i*2; x.push(k,k+1,k+2,k+2,k+1,k+3); } }); }); return [from,x.length-from,b]; });
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(v),gl.STATIC_DRAW); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,new Uint32Array(x),gl.STATIC_DRAW); },
    draw(w,h,cam,stage,capsid){ if(!runs.length) return; gl.useProgram(prog); gl.uniformMatrix3fv(uni.turn,false,cam.turn); gl.uniform4f(uni.view,cam.x,cam.y,cam.r,cam.k); gl.uniform2f(uni.size,w,h);
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); [[3,0],[3,3],[2,6],[4,8]].forEach(([n,o],i)=>{ gl.enableVertexAttribArray(at[i]); gl.vertexAttribPointer(at[i],n,gl.FLOAT,false,48,o*4); });
      runs.forEach(([from,n,b])=>{ if(!n) return; gl.uniform3fv(uni.stage,stage(b)); gl.uniform4fv(uni.flow,b.flow||[0,0,0,0]); gl.uniform3fv(uni.mid,b.mid); gl.uniform3fv(uni.seat,b.seat); gl.uniform4fv(uni.capsid,capsid(b)); gl.uniform4fv(uni.base,b.base||[0,0,0,0]); gl.uniform2f(uni.rise,b.up||0,b.pack||.26); gl.drawElements(gl.TRIANGLES,n,gl.UNSIGNED_INT,from*4); }); } }; }
// How far a bud is drawn: as far as its kit has really got, and a step there shows here as growth. A unit is whole, then small.
const settle=u=>{ u=Math.max(0,Math.min(1,u)); return u*u*(3-2*u); }, budWant=b=>b.g.copy?copyWant(b.g.copy):b.g.kit?(k=>k.stage===4?1:k.parts?(k.parts[1]<k.parts[0]?.04+.58*k.parts[1]/k.parts[0]:.7+.26*k.parts[2]/k.parts[0]):k.stage===3?.88:k.stage===2?.79:.7)(b.g.kit):b.g.forming?(b.g.forming.stage>=3?.8:b.g.forming.stage===2?.5:.2):b.g.unit?1:0;
function budStage(b,now,calm){ const s=kept.buds.get(b.g.key), want=budWant(b); if(!s||calm) return [want,b.g.unit&&!b.g.shell?1:0];
  const dt=Math.max(0,Math.min(.25,(now-s.at)/1000)); s.at=now; s.shown+=Math.max(-dt*.4,Math.min(dt*.11,want-s.shown)); if(b.g.unit&&!b.g.shell&&s.shown>=1&&!s.unit) s.unit=now; return [s.shown,b.g.unit&&s.unit?settle((now-s.unit)/2500):0]; }
// Once it stands its stem goes on growing, very slowly, till the ball stands up a little: RISE of the shell's radius in a minute.
const RISE=.14; function budRise(b,now,calm){ if(!b.lifted||b.g.unit.capsule) return 0; const s=kept.buds.get(b.g.key); return RISE*(!s||calm?1:s.unit?settle((now-s.unit-2500)/60000):0); }
const budMoving=(b,now,calm)=>{ const [g,u]=budStage(b,now,calm); return Math.abs(g-budWant(b))>1e-3||!!b.g.unit&&!b.g.shell&&(u<1||!b.g.unit.capsule&&budRise(b,now,calm)<RISE); };
function budsSeen(buds,now){ const next=new Map(); buds.forEach(({g})=>next.set(g.key,kept.buds.get(g.key)||{shown:0,at:now,unit:0})); kept.buds=next; }
// What crosses a handed-over kit's roots runs along its bud: out to it and back, each as fast as it really goes.
const budPhase=new Map();
function budFlow(b,now){ const g=b.g; if(!g.kit||!g.kit.handed) return [0,0,0,0]; const f=budPhase.get(g.key)||{ph:[0,0],at:now}; budPhase.set(g.key,f); const dt=Math.max(0,Math.min(.1,(now-f.at)/1000)); f.at=now;
  g.rate.forEach((r,i)=>{ if(r>0) f.ph[i]=(f.ph[i]+dt*Math.min(2.4,.3+r*.03))%1; }); return [f.ph[0],f.ph[1],g.rate[0]>0?1:0,g.rate[1]>0?1:0]; }
)JS";
}  // namespace house_load
