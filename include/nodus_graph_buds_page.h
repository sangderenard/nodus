// The graph page's buds (nodus_graph_edges_page.h draws the rest). A bud is a kit (kit_records.h): a group of tables compiled
// as one row for another instance, and it is drawn only as far as the kit has really got. Compiled here: the group's own
// branches, mirrored in the sphere's surface, closing to one stem, with a strand for each cable it has with the rest, open
// in a ring round the stem's foot. Its source on the way, then built there: the stem grows over to that instance's sphere.
// A kit of this instance curls back into its own sphere and ends at its table beside the group, once laid.
// Laid there: it goes in through that surface, and each root that is really linked runs on to the kit's own table there.
// Handed over: it turns gold, and what crosses its roots runs along it. A group that could become a kit has a label and no
// bud. A unit that stands for its tables in this instance (fused) is a whole bud made small, in a gold sphere.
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
// This instance's kits, each with the tables it clones and its ports: [table here, out, root linked, tensors across, root].
// A root is one link between the two instances; it carries one input to the kit, one output back, or both.
function rootsOf(ends){ return [...new Set(ends.map(e=>e.root))].sort((a,b)=>a-b).map(r=>{ const of=ends.filter(e=>e.root===r); return {up:of.every(e=>e.up),into:of.some(e=>!e.out),away:of.some(e=>e.out)}; }); }
function rootWords(ends){ const r=rootsOf(ends), both=r.filter(x=>x.into&&x.away).length, into=r.filter(x=>x.into&&!x.away).length, away=r.length-both-into, up=r.filter(x=>x.up).length;
  return r.length?', '+up+' of '+r.length+' root'+(r.length>1?'s':'')+' linked ('+[both&&both+' both ways',into&&into+' in',away&&away+' out'].filter(Boolean).join(', ')+')':', no roots needed'; }
function kitsOf(p){ if(p.kitted) return p.kitted; return p.kitted=(p.kits||[]).map(k=>{ const c=p.canvases[k.canvas], ts=c?k.tables.map(m=>c.tables[m]):[]; if(!ts.length||ts.some(t=>!t)) return null;
    const sum=out=>k.ends.reduce((a,e)=>a+(!!e[1]===out?e[3]:0),0), per=p.run>0?1/p.run:0;
    return {tables:ts,kit:k,unit:null,to:'',inst:null,moving:0,key:ts.map(t=>t.key).sort().join('|'),rate:[sum(false)*per,sum(true)*per],ends:k.ends.map(e=>({t:c.tables[e[0]],out:!!e[1],up:!!e[2],root:e[4]||0})).filter(e=>ts.includes(e.t))}; }).filter(Boolean); }
const kitName=(k,n)=>{ const to=k.to||'the other instance', up=k.ends.filter(e=>e[2]).length; return k.handed?n+(k.local?' tables running as one here':' tables running on '+to):k.stage===5?'kit of '+n+' refused'+(k.said?': '+k.said.slice(0,70):''):k.lifted||k.stage===6?'kit of '+n+' taken back'
  :k.stage===4&&k.local?'kit of '+n+' laid here, beside them':k.stage===4?'kit of '+n+' laid on '+to+rootWords(k.ends.map(e=>({out:!!e[1],up:!!e[2],root:e[4]||0}))):k.stage===3?'kit of '+n+' built on '+to:k.stage===2?'kit of '+n+': source on its way to '+to:'kit of '+n+' compiled here'; };
// A kit of this instance (k.local) has its own table beside the group, in the same canvas: where it is, once it is laid.
const localAt=(g,p,lay)=>{ const k=g.kit, c=k&&k.local&&k.table>=0?p.canvases[k.canvas]:null, t=c&&c.tables[k.table], f=t&&lay.leaf.get(t.key); return f?f.p:null; };
// Tables one unit stands for, and the unit; and a kit's tables once another instance runs them: what gold bands mark.
const goldOf=p=>{ const s=new Set(); groupsOf(p).forEach(g=>{ if(g.unit){ s.add(g.unit); g.tables.forEach(t=>s.add(t)); } }); kitsOf(p).forEach(g=>{ if(g.kit.handed) g.tables.forEach(t=>s.add(t)); }); return s; };
// One bud's strips. `ball` is the sphere it grows on, `bed` the one it roots in or null.
function budOf(g,p,lay,ball,bed){ const strips=[], n=g.tables.length, at=(d,h)=>plus(ball.c,d,ball.r*(1+h)), ink=g.unit||g.kit&&g.kit.handed?GOLD:g.kit&&g.kit.stage===5?[150,150,160]:MINT;
  const strip=(a,b,c,d,b0,b1,col,w0,w1=w0,m=BUDSTEPS)=>{ const pts=[]; for(let i=0;i<=m;i++) pts.push(bend(a,b,c,d,i/m)); strips.push({pts,b0,b1,col,w0,w1}); };
  const high=.2+.26*Math.sqrt(Math.min(1,n/12)); let nodes=g.tables.map((t,i)=>({d:unitOf(plus(lay.leaf.get(t.key).p,ball.c,-1)),n:1,h:.05,when:.06+.8*i/n,leaf:true})); const leaves=nodes.slice(), dots=[];
  // The table's own thread to its mirrored self, then branch by branch, the nearest two at a time, up to one stem.
  leaves.forEach((x,i)=>{ x.p=at(x.d,x.h); const f=at(x.d,0); strip(f,f,x.p,x.p,x.when-.05,x.when,ink,1.1); dots.push({p:x.p,born:x.when}); });
  while(nodes.length>1){ let best=[9,0,1]; for(let i=0;i<nodes.length;i++) for(let j=i+1;j<nodes.length;j++){ const q=len(plus(nodes[i].d,nodes[j].d,-1)); if(q<best[0]) best=[q,i,j]; }
    const [,i,j]=best, a=nodes[i], b=nodes[j], c={d:unitOf(plus(a.d.map(v=>v*a.n),b.d,b.n)),n:a.n+b.n,when:Math.max(a.when,b.when)+.07}; c.h=Math.max(a.h,b.h)+.02+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.7)*.5; c.h=Math.max(c.h,.05+(high-.05)*Math.pow((c.n-1)/Math.max(1,n-1),.6));
    c.p=at(c.d,c.h); [a,b].forEach(x=>strip(x.p,at(x.d,x.h+(c.h-x.h)*.6),at(c.d,c.h-(c.h-x.h)*.35),c.p,x.when,c.when,ink,1+.55*Math.sqrt(x.n),1+.55*Math.sqrt(c.n)));
    nodes=nodes.filter((_,k)=>k!==i&&k!==j).concat([c]); }
  const top=nodes[0], A=top.d, T=top.p, side=unitOf(cross(A,Math.abs(A[2])<.9?[0,0,1]:[1,0,0])), up=cross(A,side), fit=.62/top.when; strips.forEach(s=>{ s.b0*=fit; s.b1*=fit; }); dots.forEach(d=>d.born*=fit);
  // Every cable the kit has with the rest, one for each of its ports: a strand from its table up to the stem's foot. One way in and out closes; more stand open.
  const mine=new Set(g.tables), who=g.kit?g.ends.map(e=>e.out?{a:e.t,b:null,up:e.up}:{a:null,b:e.t,up:e.up}):[], clean=who.length<=2, ring=clean?0:ball.r*(.035+.0022*who.length);
  const foot=plus(T,A,ball.r*.03), mouth=[]; who.forEach((e,i)=>{ const x=leaves[g.tables.indexOf(mine.has(e.a)?e.a:e.b)], q=2*Math.PI*i/who.length, o=plus(plus(foot,side,ring*Math.cos(q)),up,ring*Math.sin(q)); mouth.push([o,mine.has(e.a)?AWAY:INTO,q]);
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
  const mid=at(A,top.h*.55), seat=at(A,.17);
  if(g.unit) [[A,side],[side,up],[up,A]].forEach(([x,y])=>{ const R=ball.r*.3*.5, f=.5523*R, P=(q,l)=>plus(plus(seat,x,R*Math.cos(q)-l*Math.sin(q)),y,R*Math.sin(q)+l*Math.cos(q)); for(let k=0;k<4;k++){ const c=k*Math.PI/2; strip(P(c,0),P(c,f),P(c+Math.PI/2,-f),P(c+Math.PI/2,0),2,2,GOLD,2.2,2.2,8); } });
  if(g.unit){ const u=lay.leaf.get(g.unit.key).p, k=at(unitOf(plus(u,ball.c,-1)),.1); strip(u,k,plus(seat,plus(k,seat,-1),.5),seat,2,2,GOLD,1.2); }   // the table that stands for them, tied to it
  return {g,strips,dots,mid,seat,ink,name:g.kit?kitName(g.kit,n):n+(g.to?' handed to '+g.to:' tables as one')}; }
)JS"
R"JS(// The spheres the instances sit on, this one first; each kit's bud, rooting in the sphere of the instance it is for, at its own
// table there once that is laid; each unit's; and for a group that could become a kit, its label.
function budsOf(p,lay){ const own=lay.root.own, balls=own&&own.length>1?own.map(x=>({...x.ball})):[{c:[0,0,0],r:1}], out=[], had=new Set();
  const instOf=g=>g.inst?1+p.instances.findIndex(i=>i.inst===g.inst):0, named=to=>p.instances&&to?1+p.instances.findIndex(i=>i.inst.link===to||i.inst.name.toLowerCase()===String(to).toLowerCase()):0;
  const there=(i,test)=>{ const x=p.instances&&p.instances[i-1], t=x&&p.all.find(t=>t.inst===x.inst&&test(t)); return t?lay.leaf.get(t.key).p:null; }, worker=i=>there(i,t=>t.rows.some(r=>r.startsWith('nodus.row.worker')));
  kitsOf(p).forEach(g=>{ had.add(g.key); const i=named(g.kit.peer), to=i>0&&balls[i]?there(i,t=>t.name.endsWith('kit '+g.kit.name))||worker(i):null; g.kit.to=i>0?p.instances[i-1].inst.name:''; out.push(budOf(g,p,lay,balls[0],to?{...balls[i],to}:null)); });
  groupsOf(p).forEach(g=>{ if(had.has(g.key)) return; const ball=balls[Math.min(instOf(g),balls.length-1)];
    if(g.unit){ const i=named(g.to), to=i>0&&balls[i]&&balls[i]!==ball?worker(i):null; out.push(budOf(g,p,lay,ball,to?{...balls[i],to}:null)); return; }
    const d=unitOf(g.tables.reduce((s,t)=>plus(s,unitOf(plus(lay.leaf.get(t.key).p,ball.c,-1))),[0,0,0])), mid=plus(ball.c,d,ball.r*1.07);
    out.push({g,strips:[],dots:[],mid,seat:mid,hint:true,ink:MINT,name:g.tables.length+(g.moving>0?' tables would do as one':' tables could be one, idle now')}); });
  return out; }
function budScene(gl,build){ const prog=gl.createProgram(); gl.attachShader(prog,build(gl.VERTEX_SHADER,BUDS_VS)); gl.attachShader(prog,build(gl.FRAGMENT_SHADER,BUDS_FS)); gl.linkProgram(prog); if(!gl.getProgramParameter(prog,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
  const uni={}; ['turn','view','size','stage','mid','seat','flow'].forEach(k=>uni[k]=gl.getUniformLocation(prog,k)); const at=['p','t','way','ink'].map(k=>gl.getAttribLocation(prog,k)), vb=gl.createBuffer(), ib=gl.createBuffer(); let runs=[];
  return { shape(buds){ const v=[], x=[]; runs=buds.map(b=>{ const from=x.length; b.strips.forEach(s=>{ const m=s.pts.length-1, base=v.length/12; s.pts.forEach((c,i)=>{ const d=unitOf(plus(s.pts[Math.min(m,i+1)],s.pts[Math.max(0,i-1)],-1)), f=i/m;
          for(const e of [-1,1]) v.push(...c,...d,e,s.b0+(s.b1-s.b0)*f,s.col[0]/255,s.col[1]/255,s.col[2]/255,s.w0+(s.w1-s.w0)*f); if(i<m){ const k=base+i*2; x.push(k,k+1,k+2,k+2,k+1,k+3); } }); }); return [from,x.length-from,b]; });
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(v),gl.STATIC_DRAW); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,new Uint32Array(x),gl.STATIC_DRAW); },
    draw(w,h,cam,stage){ if(!runs.length) return; gl.useProgram(prog); gl.uniformMatrix3fv(uni.turn,false,cam.turn); gl.uniform4f(uni.view,cam.x,cam.y,cam.r,cam.k); gl.uniform2f(uni.size,w,h);
      gl.bindBuffer(gl.ARRAY_BUFFER,vb); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,ib); [[3,0],[3,3],[2,6],[4,8]].forEach(([n,o],i)=>{ gl.enableVertexAttribArray(at[i]); gl.vertexAttribPointer(at[i],n,gl.FLOAT,false,48,o*4); });
      runs.forEach(([from,n,b])=>{ if(!n) return; gl.uniform3fv(uni.stage,stage(b)); gl.uniform4fv(uni.flow,b.flow||[0,0,0,0]); gl.uniform3fv(uni.mid,b.mid); gl.uniform3fv(uni.seat,b.seat); gl.drawElements(gl.TRIANGLES,n,gl.UNSIGNED_INT,from*4); }); } }; }
// How far a bud is drawn: as far as its kit has really got, and a step there shows here as growth. A unit is whole, then small.
const settle=u=>{ u=Math.max(0,Math.min(1,u)); return u*u*(3-2*u); }, budWant=b=>b.g.kit?(k=>k.stage===4?1:k.stage===3?.88:k.stage===2?.79:.7)(b.g.kit):b.g.unit?1:0;
function budStage(b,now,calm){ const s=kept.buds.get(b.g.key), want=budWant(b); if(!s||calm) return [want,b.g.unit?1:0];
  const dt=Math.max(0,Math.min(.25,(now-s.at)/1000)); s.at=now; s.shown+=Math.max(-dt*.4,Math.min(dt*.11,want-s.shown)); if(b.g.unit&&s.shown>=1&&!s.unit) s.unit=now; return [s.shown,b.g.unit&&s.unit?settle((now-s.unit)/2500):0]; }
const budMoving=(b,now,calm)=>{ const [g,u]=budStage(b,now,calm); return Math.abs(g-budWant(b))>1e-3||!!b.g.unit&&u<1; };
function budsSeen(buds,now){ const next=new Map(); buds.forEach(({g})=>next.set(g.key,kept.buds.get(g.key)||{shown:0,at:now,unit:0})); kept.buds=next; }
// What crosses a handed-over kit's roots runs along its bud: out to it and back, each as fast as it really goes.
const budPhase=new Map();
function budFlow(b,now){ const g=b.g; if(!g.kit||!g.kit.handed) return [0,0,0,0]; const f=budPhase.get(g.key)||{ph:[0,0],at:now}; budPhase.set(g.key,f); const dt=Math.max(0,Math.min(.1,(now-f.at)/1000)); f.at=now;
  g.rate.forEach((r,i)=>{ if(r>0) f.ph[i]=(f.ph[i]+dt*Math.min(2.4,.3+r*.03))%1; }); return [f.ph[0],f.ph[1],g.rate[0]>0?1:0,g.rate[1]>0?1:0]; }
)JS";
}  // namespace house_load
