// The graph page's edge view (nodus_graph_dump.h): the binary tree of canvases and tables on a band around a sphere, every
// metered edge and wire drawn along its branches by a WebGL shader. Colour is packets a second, width bytes a second, comets the
// packets themselves, red a full or refusing queue; against another run, colour is the change. Page source only: it
// runs in the browser, inside the page's one script element, on the readings write_snapshot put there.
#pragma once
namespace house_load {
// Several literals: MSVC takes at most 16,380 bytes in one.
inline constexpr const char* graph_edges_page = "const GRAPH_GEOMETRY_WASM='"
#include "nodus_graph_geometry_wasm.inc"
"';\n" R"JS(
const graphGeometry = new WebAssembly.Instance(new WebAssembly.Module(
  Uint8Array.from(atob(GRAPH_GEOMETRY_WASM), c => c.charCodeAt(0)))).exports;
// ---- Edges: the binary tree of canvases and tables, every metered path drawn along its branches by a shader --------
// An edge is [from,to] or, metered, [from,to,contact,contact,R]; a wire [fc,fm,tc,tm] or [...,contact,contact,R].
const EMPTY=['as the table','zero','wait','hold','skip','any'];
const TRAFFIC=[[0,[92,60,170]],[.3,[60,110,245]],[.6,[30,195,225]],[.82,[110,235,150]],[1,[255,245,140]]];
const CHANGE=[[0,[60,150,255]],[.5,[96,96,96]],[1,[255,170,50]]];
// A table's time is all it used in a game tick of the house, however many passes it made: a Free one's too.
const COST=[[0,[96,92,96]],[.35,[176,92,52]],[.7,[255,140,40]],[1,[255,236,190]]];
// A linked instance's tables count over its own ticks and seconds.
const clockOf=(p,t)=>t.inst||p, perTick=(p,t)=>clockOf(p,t).ticks?1e3*t.s/clockOf(p,t).ticks:0, runsATick=(p,t)=>clockOf(p,t).ticks?t.runs/clockOf(p,t).ticks:0, costShade=ms=>Math.log10(1+100*ms)/3;   // 10 ms is the brightest
const ms=v=>v>=10?v.toFixed(1)+' ms':v>=.0995?v.toFixed(2)+' ms':(1e3*v).toFixed(v>=.00995?0:1)+' us';
const IDLE=[78,78,88], ONLYB=[200,120,255], ALERT=[235,55,60];
function mix(x,stops){ x=Math.max(0,Math.min(1,x));
  for(let i=1;i<stops.length;i++) if(x<=stops[i][0]){ const [a,p]=stops[i-1],[b,q]=stops[i],f=(x-a)/(b-a||1); return p.map((v,k)=>v+(q[k]-v)*f); }
  return stops[stops.length-1][1]; }
const css=c=>'rgb('+c.map(v=>Math.round(v)).join(',')+')';
const metric=n=>n>=1e9?(n/1e9).toFixed(1)+'G':n>=1e6?(n/1e6).toFixed(1)+'M':n>=1e3?(n/1e3).toFixed(1)+'k':n>=100||n===Math.round(n)?n.toFixed(0):n.toFixed(1);
// A contact's name: a row port is 20000 + row*64 + port; below that it is the row's own cell.
function port(t,c){ const row=c>=20000?Math.min(Math.max(0,(t.rows||[]).length-1),Math.floor((c-20000)/64)):c, pin=c>=20000?':'+((c-20000)-row*64):'';
  return (t.rows&&t.rows[row]?t.rows[row].replace(/_ver_.*/,''):'row '+row)+pin; }
function pathsOf(p){ if(p.paths) return p.paths; const out=[], count={};
  const add=(a,b,ca,cb,r,wire,canvas,index,plugged=1,link=false)=>{ if(!a||!b||!r) return; const run=(a.inst||b.inst||p).run||0, per=v=>run>0?v/run:0;
    let key=a.key+'|'+ca+'>'+b.key+'|'+cb; count[key]=(count[key]||0)+1; if(count[key]>1) key+='#'+count[key];
    out.push({a,b,ca,cb,wire,link,key,canvas,index,plugged,on:!!(r[0]&1),tensor:!!(r[0]&2),joined:!!(r[0]&4),unread:!!(r[0]&8),ssbo:!!(r[0]&16),feeds:r[1],writes:r[2],reads:r[3],bytes:r[4],refused:r[5],
      dropped:r[6],mean:r[7],full:r[8],now:r[9],slots:r[10],keep:r[11],change:r[12],empty:r[13],delay:r[14],
      turns:r[15]||0,several:r[16]||0,left:r[17]||0,found:r[18]||0,taken:r[19]||0,most:r[20]||0,
      pps:per(r[2]),bps:per(r[4]),
      // Full is a queue that would refuse the next packet; one kept at its latest few never does, its loss is `dropped`.
      fullShare:r[1]?r[8]/r[1]:0, alert:r[5]>0||(r[1]>0&&r[8]/r[1]>.5&&r[2]>0&&!r[11])}); };
  p.canvases.forEach(c=>c.edges.forEach((e,i)=>add(c.tables[e[0]],c.tables[e[1]],e[2],e[3],e[4],false,c.id,i)));
  p.wires.forEach((w,i)=>add(p.canvases[w[0]]&&p.canvases[w[0]].tables[w[1]],p.canvases[w[2]]&&p.canvases[w[2]].tables[w[3]],w[4],w[5],w[6],true,-1,w[7]===undefined?i:w[7],w[8]));
  (p.crossing||[]).forEach(x=>add(...x,true,-2,-1,1,true));
  p.pathBy={}; out.forEach(e=>p.pathBy[e.key]=e); return p.paths=out; }
// How a table takes its queue, by its own runs and not by the house's tick: a run that finds several packets waiting and
// takes them all is greedy; one that leaves some, run after run, works through them serially.
const habit=e=>!e.turns?'':e.several<8?'rarely more than one waiting':e.left<=.05*e.several?'greedy':e.most===1?'one at a time':e.left>=.5*e.several?'takes some, leaves some':'mostly greedy';
const queueText=e=>e.unread?'nobody reads it':!e.turns?(e.mean>0?'no run took from it, though packets wait':'no run took from it'):(e.found/e.turns).toFixed(1)+' waiting at a run, takes '+(e.taken/e.turns).toFixed(1)+' (most '+e.most+')'+
  (e.several?', leaves some '+(100*e.left/e.several).toFixed(0)+'% of the times several wait':'')+': '+habit(e);
const passed=e=>Math.max(0,e.found-e.taken);   // packets found waiting and left, summed over runs
const metered=p=>!!p&&pathsOf(p).some(e=>e.on);
)JS"
R"JS(// The work gradient: how far each table is from the inputs, in milliseconds, by the graph's Laplacian. A cable pushes with
// w = bytes a second x packets a root tick (`push`), and going along it takes d = the wait on it (packets waiting over
// packets a second) and one run of its reader (`step`). The distances h are those that agree best with every cable by its
// push, the least sum of w (h[reader] - h[writer] - d)^2, which is L h = div(w d), L the Laplacian weighted by w. Each part
// of the graph joined by moving cables starts at 0 and has the whole rainbow. `fit`: the share of w d^2 the distances
// account for; what is left is loops and ways of unlike length that meet.
const RAINBOW=[[0,[128,70,240]],[.2,[45,125,255]],[.4,[20,205,195]],[.6,[115,220,70]],[.8,[255,190,40]],[1,[255,70,50]]];
function gradient(p){ if(p.grad) return p.grad; const at=new Map(), E=[], id=t=>{ if(!at.has(t)) at.set(t,at.size); return at.get(t); };
  pathsOf(p).forEach(e=>{ const c=clockOf(p,e.b); e.push=c.ticks?e.bps*e.writes/c.ticks:0; e.step=e.pps>0?1e3*e.mean/e.pps+(e.b.runs?1e3*e.b.s/e.b.runs:0):0; if(e.on&&e.push>0&&e.a!==e.b) E.push([id(e.a),id(e.b),e.push,e.step]); });
  const n=at.size, part=Array.from({length:n},(_,i)=>i), root=i=>{ while(part[i]!==i) i=part[i]=part[part[i]]; return i; }; E.forEach(e=>{ part[root(e[0])]=root(e[1]); });
  const most=new Float64Array(n), h=new Float64Array(n), r=new Float64Array(n), D=new Float64Array(n), q=new Float64Array(n), z=new Float64Array(n); E.forEach(e=>{ const k=root(e[0]); most[k]=Math.max(most[k],e[2]); });
  E.forEach(e=>{ e[2]/=most[root(e[0])]; const f=e[2]*e[3]; r[e[0]]-=f; r[e[1]]+=f; D[e[0]]+=e[2]; D[e[1]]+=e[2]; });
  // Conjugate gradients, each table scaled by what it pushes.
  let rz=0, first=0; const d=new Float64Array(n); for(let i=0;i<n;i++){ z[i]=r[i]/D[i]; d[i]=z[i]; rz+=r[i]*z[i]; } first=rz; let turns=0;
  for(;turns<20*n+50&&rz>1e-22*first;turns++){ q.fill(0); E.forEach(([a,b,w])=>{ const f=w*(d[b]-d[a]); q[b]+=f; q[a]-=f; }); let dq=0; for(let i=0;i<n;i++) dq+=d[i]*q[i]; if(!(dq>0)) break;
    const s=rz/dq; let now=0; for(let i=0;i<n;i++){ h[i]+=s*d[i]; r[i]-=s*q[i]; z[i]=r[i]/D[i]; now+=r[i]*z[i]; } const k=now/rz; rz=now; for(let i=0;i<n;i++) d[i]=z[i]+k*d[i]; }
  const lo=new Float64Array(n).fill(Infinity), hi=new Float64Array(n).fill(-Infinity); for(let i=0;i<n;i++){ const k=root(i); lo[k]=Math.min(lo[k],h[i]); hi[k]=Math.max(hi[k],h[i]); }
  const of=new Map(), parts=new Map(); at.forEach((i,t)=>{ const k=root(i), span=hi[k]-lo[k], v={ms:h[i]-lo[k],span,x:0}; of.set(t,v); if(!parts.has(k)) parts.set(k,[]); parts.get(k).push(v); });
  // Its place in the rainbow: true to time, where one long wait takes most of it, or spread evenly over the tables in their
  // order, where every step of the way shows. Those as far from the inputs as each other keep one colour.
  parts.forEach(l=>{ l.sort((a,b)=>a.ms-b.ms); const same=1e-6*l[0].span; let step=0; l.forEach((v,i)=>{ if(i&&v.ms-l[i-1].ms>same) step=i; v.order=step; }); l.forEach(v=>{ v.even=step?v.order/step:0; v.time=v.span>0?v.ms/v.span:0; }); });
  let miss=0, all=0, back=0; E.forEach(([a,b,w,s])=>{ const v=w*most[root(a)]; miss+=v*(h[b]-h[a]-s)**2; all+=v*s*s; if(h[b]<h[a]) back++; });
  return p.grad={of,span:Math.max(0,...[...of.values()].map(v=>v.span)),fit:all>0?1-miss/all:1,back,cables:E.length,parts:new Set(E.map(e=>root(e[0]))).size,turns}; }
// Linked instances (nodus_graph_report.h) join the page after this one's canvases, so this one's numbers stay as they are.
// The ends of the link between them are the tables its rows stand in: here `here`, there the one that answered. One that
// another passed on is joined to that other, which is before it in the list.
function join(p){ if(p.crossing||(!p.peers?.length&&!p.connections?.length)) return; p.crossing=[];
  if(p.peers?.length) p.instances=[];
  const shown=new Set(), connections=new Map(), joined=new Map();
  const ends=(c,m)=>{ const t=c&&c.tables[m], row=t&&t.rows.find(r=>r.endsWith('.bulk.send')); if(!row) return ()=>null; const id=row.slice(0,-10);
    return kind=>{ for(const x of c.tables){ const r=x.rows.indexOf(id+kind); if(r>=0) return [x,r]; } return null; }; };
  const connect=(here,a,there,b,l=[],reported=false)=>{
    const left=here?.tables[a], right=there?.tables[b];
    if(!left||!right||left===right) return;
    const mine=ends(here,a), its=ends(there,b), n=i=>l[i]||0;
    const prior=joined.get(left);
    if(prior?.has(right)||joined.get(right)?.has(left)) return;
    const lay=(from,to,packets,bytes,refused,dropped,metered=true)=>{
      if(!from||!to||(from[0]===to[0]&&from[1]===to[1]))return false;
      p.crossing.push([from[0],to[0],from[1],to[1],[metered?3:1,metered?1:0,packets,packets,bytes,refused,dropped,0,0,0,0,0,0,0,0]]);
      return true;
    };
    const routes=[
      lay(mine('.bulk.send'),its('.bulk.receive'),n(4),n(2),n(7),0),
      lay(its('.bulk.send'),mine('.bulk.receive'),n(5),n(3),0,n(8)),
      lay(mine('.control.send'),its('.control.receive'),n(0),256*n(0),n(6),0),
      lay(its('.control.send'),mine('.control.receive'),n(1),256*n(1),0,0)
    ];
    if(!routes.some(Boolean)&&(!reported||!lay([left,0],[right,0],0,0,0,0,false))) return;
    if(!prior)joined.set(left,new Set());
    joined.get(left).add(right);shown.add(left);shown.add(right);
  };
  const collect=(graph,root)=>{
    for(const link of graph.connections||[]){
      if(!root?.tables[link.table]||(link.role!==1&&link.role!==2)||
         !/^[0-9a-f]{32}$/.test(link.connection)||/^0+$/.test(link.connection)) continue;
      if(!connections.has(link.connection)) connections.set(link.connection,[]);
      connections.get(link.connection).push({root,...link});
    }
  };
  collect(p,p.canvases[0]);
  for(const q of p.peers||[]){
    const at=p.canvases.length;
    const inst={name:q.name,run:q.run,ticks:q.ticks,link:'',q};
    q.canvases.forEach(c=>{ c.id+=at; c.tables.forEach(t=>{ t.inst=inst; t.name=q.name+'/'+t.name; t.kids=t.kids.map(k=>k+at); }); p.canvases.push(c); });
    q.wires.forEach(w=>{ w[0]+=at; w[2]+=at; p.wires.push(w); }); p.instances.push({at,inst});
    collect(q,p.canvases[at]);
  }
  for(const {at,inst} of p.instances||[]){
    const q=inst.q, by=q.via&&p.instances.find(i=>i.inst.name===q.via);
    if(q.via&&!by) continue;
    const home=p.canvases[by?by.at:0];
    const hub=((home?.tables[q.here]||{rows:[]}).rows.find(r=>r.endsWith('.bulk.send'))||'').slice(0,-10);
    inst.link=by?q.via+'/'+hub:hub;
    connect(home,q.here,p.canvases[at],q.there,q.link);
  }
  // The same opaque connection identity appears at both ends, even on links used only for work.
  p.unmatchedLinks=[];
  for(const candidates of connections.values()){
    const host=candidates.find(x=>x.role===1), dialer=candidates.find(x=>x.role===2);
    if(host&&dialer&&(host.root!==dialer.root||host.table!==dialer.table))
      connect(host.root,host.table,dialer.root,dialer.table,host.counts,true);
    else for(const end of candidates) {
      const t=end.root.tables[end.table];
      if(!shown.has(t)) p.unmatchedLinks.push(t.name.replace(/ bulk send$/,''));
    }
  }
}
// The binary tree. Inside a canvas, tables and the canvases they hold are paired round by round, the most connected
// first, so tables that talk sit on near branches. It uses only which cables exist, never their traffic: the same
// house keeps its shape between runs and settings.
)JS"
R"JS(function bitree(p){
  const links=new Map(), link=(a,b)=>{ if(a===b) return; if(!links.has(a)) links.set(a,new Map()); links.get(a).set(b,(links.get(a).get(b)||0)+1); };
  p.canvases.forEach(c=>c.edges.forEach(e=>{ const a=c.tables[e[0]],b=c.tables[e[1]]; if(a&&b){ link(a,b); link(b,a); } }));
  p.wires.forEach(w=>{ const a=p.canvases[w[0]]&&p.canvases[w[0]].tables[w[1]], b=p.canvases[w[2]]&&p.canvases[w[2]].tables[w[3]]; if(a&&b){ link(a,b); link(b,a); } });
  (p.crossing||[]).forEach(([a,b])=>{ link(a,b); link(b,a); });
  const leaves=n=>n.table?[n.table]:leaves(n.kids[0]).concat(n.kids.length>1?leaves(n.kids[1]):[]);
  function pair(items){ let nodes=items.map(n=>({n,set:leaves(n)}));
    while(nodes.length>1){ const owner=new Map(); nodes.forEach((x,i)=>x.set.forEach(t=>owner.set(t,i)));
      const weight=new Map(); nodes.forEach((x,i)=>x.set.forEach(t=>{ const m=links.get(t); if(m) m.forEach((w,o)=>{ const j=owner.get(o);
        if(j!==undefined&&j>i){ const k=i*nodes.length+j; weight.set(k,(weight.get(k)||0)+w); } }); }));
      const order=[...weight].map(([k,w])=>{ const i=Math.floor(k/nodes.length),j=k%nodes.length; return [w/Math.sqrt(nodes[i].set.length*nodes[j].set.length),i,j]; })
        .sort((x,y)=>y[0]-x[0]||x[1]-y[1]||x[2]-y[2]);
      const mate=new Array(nodes.length).fill(-1); order.forEach(([,i,j])=>{ if(mate[i]<0&&mate[j]<0){ mate[i]=j; mate[j]=i; } });
      const loose=[]; mate.forEach((m,i)=>{ if(m<0) loose.push(i); });
      for(let k=0;k+1<loose.length;k+=2){ mate[loose[k]]=loose[k+1]; mate[loose[k+1]]=loose[k]; }
      const next=[]; nodes.forEach((x,i)=>{ const j=mate[i]; if(j<0) next.push(x); else if(j>i) next.push({n:{kids:[x.n,nodes[j].n]},set:x.set.concat(nodes[j].set)}); });
      nodes=next; }
    return nodes.length?nodes[0].n:null; }
  const canvas=c=>{ const made=pair(c.tables.map(t=>{ const leaf={table:t}; const held=t.kids.map(k=>p.canvases[k]&&canvas(p.canvases[k])).filter(Boolean);
      if(!held.length) return leaf; const inner=pair(held); inner.holder=t; inner.stackSlice=!!t.supercanvasMember; inner.stackOrder=t.index; return {kids:[leaf,inner]}; }));
    if(made&&!made.table) made.canvas=c; return made; };
  if(!p.canvases.length) return null; if(!p.instances) return canvas(p.canvases[0]);
  // Each instance is a slice of its own, under its name, however few its tables.
  const all=[{at:0,inst:{name:'This instance'}}].concat(p.instances).map(i=>{ const x=canvas(p.canvases[i.at]); if(x&&!x.table) { x.holder={name:i.inst.name}; x.slice=true; } return x; }).filter(Boolean);
  const own=new Set(all), root=pair(all); (function split(x){ if(own.has(x)) return; x.apart=true; x.kids.forEach(split); })(root); root.own=all; return root; }
// Placed on a sphere. The leaves fill a band around its rim, each branch a patch of it, halved along its longer side, so
// neighbours in the tree are neighbours both along the rim and across it. Inner branches lie nearer the middle.
const BAND=.6;
function place(root){ let deep=1, base=0; const size=x=>x.size||(x.size=x.table?1:size(x.kids[0])+(x.kids[1]?size(x.kids[1]):0));
  (function walk(x,d,up){ x.up=up; x.depth=d; deep=Math.max(deep,d); if(x.kids) x.kids.forEach(k=>walk(k,d+1,x)); })(root,0,null); size(root);
  const leaf=new Map();
  function put(x,l0,l1,b0,b1){ const l=(l0+l1)/2,b=(b0+b1)/2,f=x.table?1:.9*Math.pow((x.depth-base)/Math.max(1,deep-base),.8);
    x.p=[f*Math.cos(b)*Math.cos(l),f*Math.cos(b)*Math.sin(l),f*Math.sin(b)]; if(x.table){ x.box=[l0,l1,b0,b1]; leaf.set(x.table.key,x); return; }
    if(x.kids.length<2){ put(x.kids[0],l0,l1,b0,b1); return; }
    let q=size(x.kids[0])/size(x);
    if(l1-l0>=b1-b0){ const m=l0+(l1-l0)*q; put(x.kids[0],l0,m,b0,b1); put(x.kids[1],m,l1,b0,b1); }
    else { const m=b0+(b1-b0)*q; put(x.kids[0],l0,l1,b0,m); put(x.kids[1],l0,l1,m,b1); } }
  const all=x=>put(x,-Math.PI/2,1.5*Math.PI,-BAND,BAND), own=root.own;
  // Each instance is a sphere of its own, sized by its tables: this one in the middle, its peers around it with space
  // between. The nodes that join them stay at this one's centre, so a link runs straight from centre to centre.
  if(!own||own.length<2) all(root);
  else { const most=Math.max(...own.map(size)), R=own.map(x=>Math.max(.4,Math.sqrt(size(x)/most))), gap=.6, wide=Math.max(...R.slice(1)), turn=2*Math.PI/(own.length-1);
    const away=Math.max(R[0]+gap+wide,own.length>2?(wide+gap/2)/Math.sin(turn/2):0), at=own.map((x,i)=>i?[away*Math.cos(turn*(i-1)),away*Math.sin(turn*(i-1))]:[0,0]);
    const extent=i=>R[i];
    const lo=d=>Math.min(...at.map((c,i)=>c[d]-extent(i,d))), hi=d=>Math.max(...at.map((c,i)=>c[d]+extent(i,d))), fit=2/Math.max(hi(0)-lo(0),hi(1)-lo(1)), mid=[(hi(0)+lo(0))/2,(hi(1)+lo(1))/2];
    const spot=i=>[(at[i][0]-mid[0])*fit,(at[i][1]-mid[1])*fit,0];
    own.forEach((x,i)=>{ base=x.depth; all(x); const c=spot(i), r=R[i]*fit; x.ball={c,r};
      (function pull(y){ y.on=x.ball; y.p=y.p.map((v,d)=>v*r+c[d]); if(y.kids) y.kids.forEach(pull); })(x); });
    (function join(x){ if(!x.apart) return; x.p=spot(0); x.kids.forEach(join); })(root); }
  // Only real supercanvas children form a stack. Each child keeps the same
  // band coordinates, offset along the normal to the band.
  for(const instance of own||[root]){
    const stack=[];
    (function collect(x){ if(x.stackSlice){ stack.push(x); return; } (x.kids||[]).forEach(collect); })(instance);
    if(!stack.length) continue;
    stack.sort((a,b)=>a.stackOrder-b.stackOrder);
    const {c,r}=instance.ball||{c:[0,0,0],r:1};
    const radius=.72*r, span=Math.min(1.6, .36*(stack.length-1))*r;
    const pitch=stack.length>1?span/(stack.length-1):0;
    const latitude=pitch?Math.asin(pitch/(2*radius*(1+SHELL_OFF))):BAND;
    const priorDeep=deep, priorBase=base;
    stack.forEach((slice,i)=>{
      base=slice.depth; deep=base;
      (function extent(x){ deep=Math.max(deep,x.depth); (x.kids||[]).forEach(extent); })(slice);
      put(slice,-Math.PI/2,1.5*Math.PI,-latitude,latitude);
      const center=[c[0],c[1],c[2]+(stack.length>1?(i/(stack.length-1)-.5)*span:0)];
      slice.ball={c:center,r:radius,sliceBand:latitude};
      (function move(x){
        x.on=slice.ball;
        x.p=x.p.map((value,d)=>center[d]+radius*value);
        (x.kids||[]).forEach(move);
      })(slice);
    });
    deep=priorDeep; base=priorBase;
  }
  return {root,leaf,n:leaf.size}; }
const cross=(a,b)=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]], len=a=>Math.hypot(a[0],a[1],a[2])||1;
// One path's curve: up its branch to where the two meet, down the other, pulled toward the straight line a little.
const STEPS=40;
// Inside a unit a table is asleep: drawn in toward the middle of its sphere.
const SLEEP=.26, ORIGIN={c:[0,0,0],r:1}, inward=(x,k)=>{ if(x.core) return x.p; const c=(x.on||ORIGIN).c; return x.p.map((v,d)=>v+(c[d]-v)*SLEEP*k); };
function curve(a,b,lane){ const S=STEPS, pts=[];
  if(a===b&&a.core){ const d=unitOf(a.out), t=unitOf(cross(d,[.31,.2,.93])), r=a.core*(1.5+Math.abs(lane)*.6);
    for(let i=0;i<=S;i++){ const q=i/S*2*Math.PI; pts.push(a.p.map((v,k)=>v+d[k]*r*(1-Math.cos(q))+t[k]*r*Math.sin(q))); } return pts; }
  if(a===b){ const u=a.p, c=cross([0,0,1],u), l=len(c), r=.022+Math.abs(lane)*.01;
    for(let i=0;i<=S;i++){ const q=i/S*2*Math.PI; pts.push(u.map((v,k)=>v*(1+r*(1-Math.cos(q)))+c[k]/l*r*Math.sin(q))); } return pts; }
  const up=[],down=[]; let x=a,y=b; while(x.depth>y.depth){ up.push(x); x=x.up; } while(y.depth>x.depth){ down.push(y); y=y.up; }
  while(x!==y){ up.push(x); down.push(y); x=x.up; y=y.up; }
  const c=(up.length+down.length>3?up:up.concat([x])).concat(down.reverse()).filter(v=>!v.apart), m=c.length, k=.9;   // sphere to sphere: straight, not by the nodes that join them
  const g=c.map((v,i)=>{ const f=m>1?i/(m-1):0; return v.p.map((q,d)=>k*q+(1-k)*(a.p[d]+(b.p[d]-a.p[d])*f)); });
  const at=i=>g[Math.max(0,Math.min(m-1,i))];
  for(let s=0;s<=S;s++){ const u=s/S*(m+1)-1, i=Math.min(Math.floor(u),m-1), t=u-i, w=[(1-t)**3/6,(3*t**3-6*t*t+4)/6,(-3*t**3+3*t*t+3*t+1)/6,t**3/6];
    const q=[0,0,0]; for(let j=0;j<4;j++){ const v=at(i-1+j); for(let d=0;d<3;d++) q[d]+=w[j]*v[d]; } pts.push(q); }
  pts[0]=a.p; pts[S]=b.p;
  if(lane){ const line=pts.slice(); for(let s=1;s<S;s++){ const t=line[s+1].map((v,d)=>v-line[s-1][d]), n=cross(t,line[s]), l=len(n), o=lane*.011*Math.sin(Math.PI*s/S);
    if(l>1e-7) pts[s]=line[s].map((v,d)=>v+n[d]/l*o); } }
  return pts; }
const EYE=3.4;
const EDGE_VS=`)JS"
#include "nodus_graph_edges_vs.inc"
R"JS(`;
const EDGE_FS=`precision highp float; )JS"
#include "nodus_graph_edges_fs.inc"
R"JS(`;
const NODE_GLASS_VS=`)JS"
#include "nodus_graph_node_glass_vs.inc"
R"JS(`, NODE_GLASS_FS=`precision highp float; )JS"
#include "nodus_graph_node_glass_fs.inc"
R"JS(`;
)JS"
#include "nodus_graph_unit_test_shaders.inc"
R"JS(
// The original Unit Test material takes the 16 x 8 depth field from its
// authored Posed Triangle generator. The capsid is a separate transparent pass.
function unitTestScene(gl,build){
  const link=(fragment,names)=>{
    const id=gl.createProgram();
    gl.attachShader(id,build(gl.VERTEX_SHADER,UNIT_TEST_VERTEX));
    gl.attachShader(id,build(gl.FRAGMENT_SHADER,fragment));
    gl.linkProgram(id);
    if(!gl.getProgramParameter(id,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(id));
    return {id,at:gl.getAttribLocation(id,'position'),
            u:Object.fromEntries(names.map(name=>[name,gl.getUniformLocation(id,name)]))};
  };
  const material=link(UNIT_TEST_FRAGMENT,['size','center','scale','turn','depth']);
  const shell=link(UNIT_TEST_CAPSID,['origin','radius','closure']);
  const vertices=gl.createBuffer(), texture=gl.createTexture();
  gl.bindBuffer(gl.ARRAY_BUFFER,vertices);
  gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1,3,-1,-1,3]),gl.STATIC_DRAW);
  let last=null;
  const draw=({id,at,u},set)=>{
    gl.useProgram(id); set(u);
    gl.bindBuffer(gl.ARRAY_BUFFER,vertices);
    gl.enableVertexAttribArray(at); gl.vertexAttribPointer(at,2,gl.FLOAT,false,0,0);
    gl.drawArrays(gl.TRIANGLES,0,3); gl.disableVertexAttribArray(at);
  };
  // The source ray tracer uses an eye at 3.4 and an object radius of 1.055.
  const projection=3.4*1.055/Math.sqrt(3.4**2-1.055**2);
  return (sample,x,y,r,closed,turn,dpr)=>{
    if(r<=0) return;
    const cx=x*dpr, cy=gl.drawingBufferHeight-y*dpr, radius=r*dpr;
    gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D,texture);
    if(sample!==last){
      gl.texImage2D(gl.TEXTURE_2D,0,gl.LUMINANCE,16,8,0,gl.LUMINANCE,gl.UNSIGNED_BYTE,sample);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_WRAP_S,gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_WRAP_T,gl.CLAMP_TO_EDGE);
      last=sample;
    }
    draw(material,u=>{
      gl.uniform2f(u.size,gl.drawingBufferWidth,gl.drawingBufferHeight);
      gl.uniform2f(u.center,cx,gl.drawingBufferHeight-cy);
      gl.uniform1f(u.scale,radius*(1-.10*closed)/projection);
      gl.uniformMatrix3fv(u.turn,false,turn); gl.uniform1i(u.depth,0);
    });
    if(closed>0) draw(shell,u=>{
      gl.uniform2f(u.origin,cx,cy); gl.uniform1f(u.radius,radius*.985);
      gl.uniform1f(u.closure,closed);
    });
  };
}
function nodeGlassScene(gl, build) {
  const prog=gl.createProgram();
  gl.attachShader(prog,build(gl.VERTEX_SHADER,NODE_GLASS_VS));
  gl.attachShader(prog,build(gl.FRAGMENT_SHADER,NODE_GLASS_FS));
  gl.linkProgram(prog);
  if(!gl.getProgramParameter(prog,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
  const buf=gl.createBuffer(), at=gl.getAttribLocation(prog,'position'), local=gl.getAttribLocation(prog,'local');
  const strength=gl.getAttribLocation(prog,'strength'), rainbow=gl.getAttribLocation(prog,'rainbow');
  const size=gl.getUniformLocation(prog,'size'), motion=gl.getUniformLocation(prog,'motion');
  return (w,h,phase,dots)=>{
    if(!dots.length) return;
    const points=[];
    for(const [x,y,r,opacity,spectrum] of dots) for(const [u,v] of [[-1,-1],[1,-1],[-1,1],[-1,1],[1,-1],[1,1]])
      points.push(x+r*u,y+r*v,u,v,opacity,spectrum);
    gl.useProgram(prog); gl.bindBuffer(gl.ARRAY_BUFFER,buf);
    gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(points),gl.STREAM_DRAW);
    gl.enableVertexAttribArray(at); gl.vertexAttribPointer(at,2,gl.FLOAT,false,24,0);
    gl.enableVertexAttribArray(local); gl.vertexAttribPointer(local,2,gl.FLOAT,false,24,8);
    gl.enableVertexAttribArray(strength); gl.vertexAttribPointer(strength,1,gl.FLOAT,false,24,16);
    gl.enableVertexAttribArray(rainbow); gl.vertexAttribPointer(rainbow,1,gl.FLOAT,false,24,20);
    gl.uniform2f(size,w,h); gl.uniform2f(motion,phase,0);
    gl.drawArrays(gl.TRIANGLES,0,points.length/6);
    for(const index of [at,local,strength,rainbow]) gl.disableVertexAttribArray(index);
  };
}
// What a path carries, as the shader has it: its look before and after the last change (colour, width), its beat, its flags.
const FLOW=15, EASE=1.2;   // seconds a change takes
const tweenAt=s=>{ const k=Math.min(1,s/EASE); return [k*k*(3-2*k),s,EASE*(k*k*k-k*k*k*k/2)+Math.max(0,s-EASE)]; };
const rate=x=>{ const r=(30+22*x)/(150-124*Math.max(0,Math.min(1,x/12))); return r/(1+r/8); };   // the shader's own
// From where `o` is now to a new look, beat, moving and alert. A path that stops or starts fades at the one spacing.
function flowTo(o,[e,s,E],look,x,moving,alert,phase){ const m=(a,b)=>a+(b-a)*e; if(!o) return [...look,...look,x,x,phase,moving,moving,alert,alert];
  const was=m(o[11],o[12]), x0=was>0?m(o[8],o[9]):x, f=o[10]+rate(o[8])*(s-E)+rate(o[9])*E;
  return [0,1,2,3].map(k=>m(o[k],o[k+4])).concat(look,[x0,moving?x:x0,f-Math.floor(f),was,moving,m(o[13],o[14]),alert]); }
// The picture's own things on the graphics card: the curves, which change only when the graph does, and what they carry.
function edgeScene(gl){ const build=(type,text)=>{ const s=gl.createShader(type); gl.shaderSource(s,text); gl.compileShader(s);
    if(!gl.getShaderParameter(s,gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s)); return s; };
  if(!gl.getExtension('OES_element_index_uint')) throw new Error('This browser draws too few points at once.');
  const prog=gl.createProgram(); gl.attachShader(prog,build(gl.VERTEX_SHADER,EDGE_VS)); gl.attachShader(prog,build(gl.FRAGMENT_SHADER,EDGE_FS));
  gl.linkProgram(prog); if(!gl.getProgramParameter(prog,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog)); gl.useProgram(prog);
  const uni={}; ['turn','view','size','tween','rest','motion'].forEach(k=>uni[k]=gl.getUniformLocation(prog,k));
  const buffer=(floats,parts)=>{ const b=gl.createBuffer(), at=parts.map(([k,n,o])=>[gl.getAttribLocation(prog,k),n,o]);
    return {use(){ gl.bindBuffer(gl.ARRAY_BUFFER,b); at.forEach(([k,n,o])=>{ gl.enableVertexAttribArray(k); gl.vertexAttribPointer(k,n,gl.FLOAT,false,floats*4,o*4); }); }, set(v,use){ gl.bindBuffer(gl.ARRAY_BUFFER,b); gl.bufferData(gl.ARRAY_BUFFER,v,use); }}; };
  const shape=buffer(9,[['p',3,0],['t',3,3],['way',3,6]]), carried=buffer(FLOW,[['look0',4,0],['look1',4,4],['beat',3,8],['flag',4,11]]), lit=buffer(1,[['lit',1,0]]);
  const index=gl.createBuffer(), buds=budScene(gl,build); let count=0, unitTest;
  gl.enable(gl.BLEND); gl.blendFunc(gl.ONE,gl.ONE_MINUS_SRC_ALPHA);
  return { buds, glass:nodeGlassScene(gl,build), unitTest(...args){ (unitTest??=unitTestScene(gl,build))(...args); }, shape(v,i){ shape.set(v,gl.STATIC_DRAW); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,index); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,i,gl.STATIC_DRAW); count=i.length; },
    carried(v){ carried.set(v,gl.DYNAMIC_DRAW); }, lit(v){ lit.set(v,gl.DYNAMIC_DRAW); },
    draw(w,h,dpr,cam,tween,rest,phase){ gl.viewport(0,0,w*dpr,h*dpr); gl.clearColor(0,0,0,0); gl.clear(gl.COLOR_BUFFER_BIT); gl.useProgram(prog); shape.use(); carried.use(); lit.use(); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,index); gl.uniformMatrix3fv(uni.turn,false,cam.turn);
      gl.uniform4f(uni.view,cam.x,cam.y,cam.r,cam.k); gl.uniform2f(uni.size,w,h); gl.uniform3fv(uni.tween,tween); gl.uniform4fv(uni.rest,rest); gl.uniform2f(uni.motion,phase,0); gl.drawElements(gl.TRIANGLES,count,gl.UNSIGNED_INT,0); } }; }
)JS"
R"JS(let edgeFrame=0;
// Full screen: the browser's own where it has one, and the picture alone filling the window either way (a phone's
// browser may have none).
{ const b=document.getElementById('full'), set=on=>{ document.body.classList.toggle('full',on); b.textContent=on?'Exit full screen':'Full screen'; show(); };
  if(b){ b.onclick=()=>{ const on=!document.body.classList.contains('full'), d=document.documentElement;
      if(on&&d.requestFullscreen) d.requestFullscreen().catch(()=>{}); if(!on&&document.fullscreenElement) document.exitFullscreen(); set(on); };
    document.addEventListener('fullscreenchange',()=>{ if(!document.fullscreenElement&&document.body.classList.contains('full')) set(false); }); } }
// What stays while the readings change under it: the elements, the curves, and what the viewer chose.
const kept={view:{k:1,x:0,y:0,yaw:0,pitch:.62},ui:null,shape:null,focus:null,held:false,drag:null,over:false,mayEdit:false,canEdit:false,trial:null,inside:false,side:'both',flow:new Map(),dots:new Map(),cores:new Map(),buds:new Map(),changed:performance.now()};
function stopEdges(){ cancelAnimationFrame(edgeFrame); edgeFrame=0; }
function edgeElements(){ const make=(tag,css,into)=>{ const e=document.createElement(tag); e.style.cssText=css; if(into) into.appendChild(e); return e; };
  const u={holder:make('div','position:relative;display:flex;width:100%')}; u.stage=make('div','position:relative;background:#0b0b10;cursor:grab;touch-action:none',u.holder);
  const layer=()=>make('canvas','position:absolute;left:0;top:0;width:100%;height:100%',u.stage); u.back=layer(); u.paths=layer(); u.names=layer();
  u.list=make('div','overflow:auto;background:#151518',u.holder); const bar=make('div','position:sticky;top:0;background:#1d1d22;padding:6px;display:flex;gap:6px',u.list);
  u.find=make('input','flex:1;min-width:0;background:#222;color:#ddd;border:1px solid #444;padding:3px 6px',bar); u.find.placeholder='Find a table';
  u.sort=make('select','background:#222;color:#ddd;border:1px solid #444',bar); u.rows=make('table','width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums',u.list);
  u.unitTest=make('div','padding:6px;color:#ddd;font:12px system-ui',u.list); u.unitTest.hidden=true;
  u.list.insertBefore(u.unitTest,u.rows);
  const label=make('label','display:block',u.unitTest); label.textContent='Unit Test depth';
  const file=make('input','display:block;max-width:100%',label); file.type='file'; file.accept='.json,application/json';
  u.unitTarget=make('select','max-width:100%',u.unitTest); u.unitTarget.setAttribute('aria-label','Unit Test console table');
  const clear=make('button','margin:0 5px',u.unitTest); clear.textContent='Clear';
  const status=make('span','',u.unitTest); status.setAttribute('role','status');
  file.onchange=async()=>{
    const selected=file.files[0];
    if(!selected) return;
    try {
      if(selected.size>65536) throw new Error('Choose a Unit Test depth JSON file.');
      const input=JSON.parse(await selected.text()), values=input?.stage==='prepared'?input.depth?.flat():input;
      if(file.files[0]!==selected) return;
      if(!Array.isArray(values)||values.length!==128||values.some(v=>!Number.isInteger(v)||v<0||v>255))
        throw new Error('Unit Test depth requires 128 values from 0 to 255.');
      u.unitDepth=Uint8Array.from(values); status.textContent='Recorded depth';
    } catch(error){ if(file.files[0]===selected){ u.unitDepth=null; status.textContent=error.message; } }
    u.refreshUnitTest?.();
  };
  clear.onclick=()=>{ file.value=''; u.unitDepth=null; status.textContent=''; u.refreshUnitTest?.(); };
  u.unitTarget.onchange=()=>u.refreshUnitTest?.();
  u.edit=make('div','position:absolute;left:10px;bottom:10px;display:none;gap:10px;align-items:center;flex-wrap:wrap;max-width:calc(100% - 40px);background:rgba(27,27,33,.94);border:1px solid #555;padding:8px 10px;font:12px system-ui;cursor:default',u.stage);
  ['pointerdown','pointerup','pointermove','wheel'].forEach(k=>u.edit.addEventListener(k,v=>v.stopPropagation()));
  const gl=u.paths.getContext('webgl',{alpha:true,premultipliedAlpha:true,antialias:true}); u.scene=gl&&edgeScene(gl); u.gl=gl; return u; }
// Which names are written on the picture, each on or off by itself and remembered: the tables (leaves), the canvases that
// hold them (branches), the instances with the links between them (roots), and the kits and units (buds).
const NAMES=(()=>{ const on={leaves:true,branches:true,roots:true,buds:true}; for(const k in on) try{ if(localStorage.getItem('graph names '+k)==='off') on[k]=false; }catch(e){} return on; })();
function nameSwitches(bar,before){ const box=document.createElement('span'); box.append('Names: '); const about={leaves:'tables',branches:'the canvases that hold them',roots:'instances, and the links between them',buds:'kits and units'};
  Object.keys(NAMES).forEach(k=>{ const l=document.createElement('label'), c=document.createElement('input'); c.type='checkbox'; c.checked=NAMES[k]; l.title=about[k]; l.style.marginRight='8px'; l.append(c,' '+k); box.append(l);
    c.addEventListener('change',()=>{ NAMES[k]=c.checked; try{ localStorage.setItem('graph names '+k,c.checked?'on':'off'); }catch(e){} show(); }); }); bar.insertBefore(box,before); }
// The roots, each canvas's one way in and out, packed at the middle of their instance as the nucleus of an atom: the top canvas's own in
// the middle and the others around it, on a close-packed lattice. `through`: its canvas only hands what comes in straight out again.
const isRoot=t=>t.name==='ROOT'||t.name.endsWith('/ROOT');
function nucleus(p,lay){ const by=new Map();
  p.canvases.forEach((c,i)=>c.tables.forEach((t,m)=>{ const x=isRoot(t)&&lay.leaf.get(t.key); if(!x) return; const ball=x.on||ORIGIN; if(!by.has(ball)) by.set(ball,[]);
    x.through=c.edges.some(e=>e[0]===m&&e[1]===m)&&!c.edges.some(e=>(e[0]===m)!==(e[1]===m)); by.get(ball).push(x); }));
  by.forEach((xs,ball)=>{ const count=Math.min(xs.length,graphGeometry.nodus_graph_nucleus_count());
    const extent=ball.sliceBand?Math.min(1,Math.sin(ball.sliceBand)/MIN_CORE_RADIUS):1;
    const s=graphGeometry.nodus_graph_nucleus_radius(count,ball.r*extent);
    xs.slice(0,count).forEach((x,i)=>{ const cell=[0,1,2].map(k=>graphGeometry.nodus_graph_nucleus_point(i,k));
      x.core=s; x.out=i?cell:[.6,.5,.62]; x.p=cell.map((v,k)=>ball.c[k]+v*s*.96); }); }); }
// The curves of this graph: made once, and again only when its tables or cables change.
// Which tables and cables are asleep inside a unit, and which have only just gone in or come out, is kept from one shape to
// the next, so those move and the rest stay where they are.
function shapeOf(p,paths,scene){ const bands=fusionBands(p), asleep=asleepOf(p);
  const units=groupsOf(p).filter(group=>group.unit), key=p.all.map(t=>t.supercanvasMember?t.key+':'+t.kids.join(','):'').filter(Boolean).join('|')+'\n'+p.all.length+'\n'+paths.map(e=>e.key+(e.ssbo?':ssbo':'')).join('\n')+'\n'+[...bands].map(([t,kind])=>t.key+':'+kind).join('\n')+'\n'+[...asleep].map(t=>t.key).join('\n')+'\n'+units.map(group=>group.unit.key+':'+group.tables.map(t=>t.key).join(',')).join('\n'); if(kept.shape&&kept.shape.key===key) return kept.shape;
  const was=kept.shape?kept.shape.sleepers:null, sleepers=new Set([...asleep].map(t=>t.key)), home=p.instances?p.instances[0].at:Infinity; kept.sleep=performance.now();
  const deep=t=>{ const now=sleepers.has(t.key), then=was?was.has(t.key):now; return now?(then?2:3):then?4:0; }, own=t=>t.canvas<home;
  const memberOf=new Map();
  units.forEach(group=>group.tables.forEach(table=>memberOf.set(table,group.unit)));
  const lay=place(bitree(p)); nucleus(p,lay); const N=STEPS+1, v=new Float32Array(paths.length*N*18), index=new Uint32Array(paths.length*STEPS*6), lanes={}, curves=[]; let o=0,q=0;
  paths.forEach((e,i)=>{ const pair=[e.a.key,e.b.key].sort().join('|'), j=lanes[pair]=(lanes[pair]||0)+1;
    const A=lay.leaf.get(e.a.key), B=lay.leaf.get(e.b.key), da=deep(e.a), db=deep(e.b), inside=da&&db&&own(e.a);
    // A unit's cable runs from the opening in its shell; one from a sleeping table elsewhere from where that is drawn.
    const consumed=memberOf.has(e.a)&&memberOf.get(e.a)===memberOf.get(e.b);
    const outer=bands.get(e.a)===1||bands.get(e.b)===1?1:bands.get(e.a)||bands.get(e.b)||0;
    const g=(inside?Math.max(da,db):outer)+(consumed?6:0)+(e.ssbo?12:0), end=(x,t,c,d)=>{ const o=openingOf(p,lay,t,c); return o?{p:o.p,up:o.leaf.up,depth:o.leaf.depth,on:x.on}:!inside&&(d===2||d===3)?{p:inward(x,1),up:x.up,depth:x.depth,on:x.on}:x; };
    const pts=curve(end(A,e.a,e.ca,da),e.a===e.b?end(A,e.a,e.ca,da):end(B,e.b,e.cb,db),((j-1)%2?-1:1)*Math.min(6,Math.ceil((j-1)/2))); curves.push(pts); let along=0;
    pts.forEach((c,s)=>{ const d=pts[Math.min(STEPS,s+1)].map((x,k)=>x-pts[Math.max(0,s-1)][k]), l=len(d); if(s) along+=len(c.map((x,k)=>x-pts[s-1][k]));
      for(const side of [-1,1]){ v.set([c[0],c[1],c[2],d[0]/l,d[1]/l,d[2]/l,side,along,g],o); o+=9; }
      if(s<STEPS){ const b=(i*N+s)*2; index.set([b,b+1,b+2,b+2,b+1,b+3],q); q+=6; } }); });
  scene.shape(v,index); return kept.shape={key,lay,curves,sleepers,deep,budKey:null,buds:[]}; }
// The buds, made again when the groups change; one that was there goes on from where it was.
function budding(p,scene,now){ const s=kept.shape, key=groupsOf(p).map(g=>g.key+(g.unit?'!':'')+(g.forming?g.tables.length+':'+g.forming.stage:'')).join('\n')+'#'+kitsOf(p).map(g=>g.key+':'+g.kit.stage+g.kit.handed+g.kit.lifted+g.kit.ends.map(e=>e[2]).join('')).join('\n')+'#'+(p.copies||[]).map(c=>c.name+':'+c.stage+':'+c.done+':'+c.pid).join(','); // A kit's counts change with every reading, its shape does not: the bud keeps its strips and takes the new counts and words.
  if(s.budKey===key) groupsOf(p).filter(g=>g.forming).forEach(g=>{ const b=s.buds.find(x=>x.g.key===g.key); if(b){ b.g=g; b.name=fusingName(g.forming); } });
  if(s.budKey===key) kitsOf(p).forEach(g=>{ const b=s.buds.find(x=>x.g.kit&&x.g.key===g.key); if(b){ b.g.kit=g.kit; b.name=kitName(g.kit,b.called); } });
  if(s.budKey!==key){ s.budKey=key; s.buds=budsOf(p,s.lay); budsSeen(s.buds,now); scene.buds.shape(s.buds); } return s.buds; }
// `peer`: the run this one is compared with, or null. `grad`: coloured by the work gradient instead of by traffic.
)JS"
R"JS(function renderEdges(p,peer,W,H,grad=null){ stopEdges(); const info=document.getElementById('info'), paths=pathsOf(p);
  const say=text=>{ const d=document.createElement('div'); d.textContent=text; d.style.padding='12px'; return d; };
  if(!metered(p)) return say('This run has no edge readings. Turn the edge meter on in the running graph, then reload this page.');
  if(peer) pathsOf(peer);
  if(!kept.ui||kept.ui.gl&&kept.ui.gl.isContextLost()){ kept.ui=edgeElements(); kept.shape=null; } const ui=kept.ui; if(!ui.scene) return say('This browser gave no WebGL context.');
  const side=W<560?0:Math.min(400,Math.floor(W*.32)), w=W-side, dpr=window.devicePixelRatio||1, {stage,scene,find,sort,rows,list}=ui;
  [stage,list].forEach((e,i)=>{ e.style.width=(i?side:w)+'px'; e.style.height=H+'px'; }); list.style.display=side?'':'none';
  [ui.back,ui.paths,ui.names].forEach(c=>{ const cw=Math.round(w*dpr),ch=Math.round(H*dpr); if(c.width!==cw||c.height!==ch){ c.width=cw; c.height=ch; } });
  const {lay,curves}=shapeOf(p,paths,scene), buds=budding(p,scene,performance.now()), root=lay.root, view=kept.view, calm=matchMedia('(prefers-reduced-motion: reduce)').matches;
  const top=Math.max(1,...paths.map(e=>e.pps)), topB=Math.max(1,...paths.map(e=>e.bps)), log=(v,m)=>Math.log10(1+v)/Math.log10(1+m);
  const was=e=>peer?peer.pathBy[e.key]:null;
  // Compared by bytes a second; tensor sizes and plain tokens are both counted, so a smaller payload shows as well as a rarer one.
  const ratio=e=>{ const o=was(e); return o&&o.on?Math.log10((e.bps+1)/(o.bps+1)):null; };
  const colour=e=>{ const quiet=e.link?[105,146,188]:IDLE;
    if(!e.on) return IDLE; if(!peer) return e.pps>0?mix(log(e.pps,top),TRAFFIC):quiet;
    const r=ratio(e); return r===null?ONLYB:e.pps<=0&&was(e).pps<=0?quiet:mix(.5+r/2,CHANGE); };
  const per=(STEPS+1)*2, carried=new Float32Array(paths.length*per*FLOW), lit=new Float32Array(paths.length*per);
  // Each path goes on from how it looks at this moment, so its comets keep their places and its colour eases over.
  const began=performance.now(), before=calm?[1,0,0]:tweenAt((began-kept.changed)/1000), flow=new Map(), tweenNow=now=>calm?[1,0,0]:tweenAt(Math.max(0,now-began)/1000); kept.changed=began;
  paths.forEach((e,i)=>{ const c=colour(e), idleWidth=e.link?1.2:.7, one=flowTo(kept.flow.get(e.key),before,[c[0]/255,c[1]/255,c[2]/255,e.bps>0?idleWidth+5.2*Math.pow(log(e.bps,topB),1.6):idleWidth],Math.log2(1+e.pps),e.pps>0?1:0,e.alert?1:0,(i*.618)%1); flow.set(e.key,one);
    for(let k=0;k<per;k++) carried.set(one,(i*per+k)*FLOW);
    // Along a cable the rainbow goes on from its writer's place to its reader's.
    const ga=grad&&grad.of.get(e.a), gb=grad&&grad.of.get(e.b); if(ga&&gb) for(let k=0;k<per;k++){ const s=(k>>1)/STEPS, c=mix(ga.x+(gb.x-ga.x)*s,RAINBOW).map(v=>v/255); carried.set(c,(i*per+k)*FLOW); carried.set(c,(i*per+k)*FLOW+4); } }); scene.carried(carried); kept.flow=flow;
  kept.hues=began; kept.hueAt=(i,u)=>{ const o=(i*per+2*Math.round(u*STEPS))*FLOW+4; return [carried[o],carried[o+1],carried[o+2]]; };   // the colour path i ends up with, u along it
  // The same projection as the shader's: the band's axis toward the viewer, turned about it, then tilted.
  let cam=null, flat=null, stale=true;
  function look3(){ const a=Math.cos(view.yaw),b=Math.sin(view.yaw),c=Math.cos(view.pitch),d=Math.sin(view.pitch);
    cam={turn:[a,b*c,b*d,-b,a*c,a*d,0,-d,c],x:w/2+view.x,y:H/2+view.y,r:(Math.min(w,H)/2-34)*view.k*(buds.length?.76:.92),k:view.k}; flat=null; stale=true; }
  const seen=q=>{ const m=cam.turn,x=m[0]*q[0]+m[3]*q[1]+m[6]*q[2],y=m[1]*q[0]+m[4]*q[1]+m[7]*q[2],z=m[2]*q[0]+m[5]*q[1]+m[8]*q[2],f=cam.r*EYE/(EYE-z); return [cam.x+x*f,cam.y+y*f,z]; };
  // How far the sleepers have gone in, and where a table is drawn now.
  const slept=now=>calm?1:settle((now-kept.sleep)/2200), centre=(root.own?root.own[0].ball:ORIGIN).c, liftedBy=new Map(buds.flatMap(b=>b.lifted?[...b.lifted].map(([t,to])=>[t,{b,to}]):[])),
    // A table of a unit goes up into its bud; one asleep in a shell is drawn in.
    placed=(t,x)=>{ const up=liftedBy.get(t); if(up){ const k=budStage(up.b,overlay.now||performance.now(),calm)[1], r=(up.b.up||0)*up.b.base[3]; return x.p.map((v,i)=>v+(up.to[i]+up.b.over[i]*r-v)*k); } const d=kept.shape.deep(t), k=slept(overlay.now||performance.now()); return d?inward(x,d===2?1:d===3?k:1-k):x.p; };
  const gpuTables=new Set(p.all.filter(t=>t.gpuWork));
  for(const e of paths) if(e.plugged&&e.ssbo){ gpuTables.add(e.a); gpuTables.add(e.b); }
  const capsules=capsuleSpheres(p,lay,buds);
  const capsuleFor=new Map(capsules.map(c=>[c.t,c]));
  const unitTarget=ui.unitTarget.value;
  ui.unitTest.hidden=!capsules.length;
  ui.unitTarget.replaceChildren(...capsules.map(({t})=>new Option(t.name,t.key)));
  if(capsules.some(({t})=>t.key===unitTarget)) ui.unitTarget.value=unitTarget;
  ui.refreshUnitTest=()=>{ stale=true; };
  const previousCapsules=kept.capsules||new Map(), capsuleTime=performance.now();
  const closure=(c,now)=>{ if(calm)return c.to; const fraction=Math.min(1,Math.max(0,(now-c.at)/800));
    return c.from+(c.to-c.from)*settle(fraction); };
  kept.capsules=new Map(capsules.map(({t})=>{
    const old=previousCapsules.get(t.key), to=t.capsule==='dormant'?1:0;
    return [t.key,old&&old.to===to?old:{at:capsuleTime,from:old?closure(old,capsuleTime):0,to}];
  }));
  const glassTables=p.all.filter(t=>(t.python||t.pythonCallout||gpuTables.has(t))&&lay.leaf.has(t.key));
  let focus=null; const inFocus=e=>!focus||(focus.path?focus.path===e:focus.table?e.a===focus.table||e.b===focus.table:focus.set.has(e));
  function light(){ paths.forEach((e,i)=>lit.fill((inFocus(e)?1:.06)*(typeof realDim==='function'?realDim(p,e):1),i*per,(i+1)*per)); scene.lit(lit); stale=true; }
  kept.light=light; kept.page=p;
  const o2=ui.back.getContext('2d'), n2=ui.names.getContext('2d'), own=Math.max(1e-9,...p.all.filter(t=>!t.kids.length).map(t=>t.s));
  // A table's dot eases the same way: its cost's shade and its size, before and after.
  const dotsTo=new Map(); p.all.forEach(t=>{ const o=kept.dots.get(t.key), to=[costShade(perTick(p,t)),Math.sqrt((t.kids.length?0:t.s)/own)], m=k=>o?o[k]+(o[k+2]-o[k])*before[0]:to[k]; dotsTo.set(t.key,[m(0),m(1),...to]); }); kept.dots=dotsTo;
  const cores=coresOf(p,lay), coresTo=new Map(); cores.forEach(o=>{ const w0=kept.cores.get(o.key), m=o.look.map((v,k)=>w0?w0[k]+(w0[k+6]-w0[k])*before[0]:v); coresTo.set(o.key,[...m,...o.look]); }); kept.cores=coresTo;
  let share=0;
)JS"
R"JS(  function overlay(){ stale=false; [o2,n2].forEach(g=>{ g.setTransform(dpr,0,0,dpr,0,0); g.clearRect(0,0,w,H); });
    const strands=[new Path2D(),new Path2D()]; (function branch(x,a){ if(!x.kids) return; x.kids.forEach(c=>{ const b=seen(c.p), g=strands[x.canvas||x.holder?1:0]; g.moveTo(a[0],a[1]); g.lineTo(b[0],b[1]); branch(c,b); }); })(root,seen(root.p));
    o2.lineWidth=1; o2.strokeStyle='rgba(120,120,150,.13)'; o2.stroke(strands[0]); o2.strokeStyle='rgba(150,150,190,.28)'; o2.stroke(strands[1]);
    const near=new Set(); if(focus) paths.forEach(e=>{ if(inFocus(e)){ near.add(e.a); near.add(e.b); } }); if(focus&&focus.table) near.add(focus.table);
    const room=Math.sqrt(4*Math.PI*Math.sin(BAND)/lay.n)*cam.r, used=[], dots=[];
    const label=(text,x,y,strong,keep)=>{ n2.font=(strong?'600 12px':'11px')+' system-ui,sans-serif'; const tw=n2.measureText(text).width; x=Math.max(3,Math.min(w-tw-3,strong?x-tw/2:x));
      const taken=()=>used.some(u=>Math.abs(u[1]-y)<15&&x<u[0]+u[2]+5&&u[0]<x+tw+5);
      if(keep) for(let up=0;up<32&&taken();up++) y-=17; if(taken()) return; used.push([x,y,tw]); n2.fillStyle='rgba(11,11,16,.74)'; n2.fillRect(x-3,y-8,tw+6,16); n2.fillStyle=strong?'#fff':'#ddd'; n2.fillText(text,x,y); };
    for(const {t,center,radius} of capsules){
      const [x,y,z]=seen(center), r=radius*cam.r*EYE/(EYE-z), closed=closure(kept.capsules.get(t.key),overlay.now||performance.now());
      paintSphere(o2,x,y,r,STEEL.join(','),.19);
      if(!ui.unitDepth||ui.unitTarget.value!==t.key) paintSphere(o2,x,y,r*.985,'155,105,70',.86*closed);
    }
    n2.textBaseline='middle'; p.all.forEach(t=>{ const x=lay.leaf.get(t.key), q=x&&seen(placed(t,x)); if(q&&q[0]>-40&&q[1]>-40&&q[0]<w+40&&q[1]<H+40) dots.push([t,q]); });
    const nuclei=new Map();
    dots.sort((a,b)=>a[1][2]-b[1][2]).forEach(([t,q])=>{ const n=lay.leaf.get(t.key);
      if(!n.core) return; const ball=n.on||ORIGIN;
      if(!nuclei.has(ball)) nuclei.set(ball,[]); nuclei.get(ball).push([t,q,n]); });
    const drawNucleus=ball=>{
      for(const [t,p,n] of nuclei.get(ball)||[]){
        const s=n.core*cam.r*EYE/(EYE-p[2]), k=n.through?[96,150,235]:[232,92,70], d=dotsTo.get(t.key);
        const hot=d[1]+(d[3]-d[1])*share, alpha=focus&&!near.has(t)?.2:.96;
        const g=o2.createRadialGradient(p[0]-s*.36,p[1]-s*.4,s*.05,p[0],p[1],s);
        const tone=(f,w)=>'rgba('+k.map(c=>Math.round(Math.min(255,c*f+(255-c*f)*w))).join(',')+','+alpha+')';
        g.addColorStop(0,tone(1,.72)); g.addColorStop(.35,tone(1+.3*hot,.1)); g.addColorStop(1,tone(.34,0));
        o2.fillStyle=g; o2.beginPath(); o2.arc(p[0],p[1],s,0,7); o2.fill();
      }
    };
    cores.map(o=>[o,seen(o.c)]).sort((a,b)=>a[1][2]-b[1][2]).forEach(([o,q])=>{
      const v=coresTo.get(o.key), at=k=>v[k]+(v[k+6]-v[k])*share, r=at(0)*cam.r*EYE/(EYE-q[2]), a=(.1+.55*at(4))*(focus?.5:1);
      const ink=[1,2,3].map(k=>Math.round(36+219*at(k))).join(','), shell=front=>paintSphere(o2,q[0],q[1],r,ink,a,front);
      // Paint the far side of the glass, the nucleus in depth order, then the near side.
      shell(false);
      o2.save(); o2.beginPath(); o2.arc(q[0],q[1],r,0,7); o2.clip();
      drawNucleus(o.ball);
      o2.restore(); shell(true);
      const rim=tickRing(o2,o,q,cam.r*o.r*.3*EYE/(EYE-q[2]),at(5),focus?.35:1); o.seen=[q[0],q[1]+Math.max(r,rim)];
    });
    // Child roots have their own lattice but no independent instance clock.
    for(const ball of nuclei.keys()) if(ball.sliceBand) drawNucleus(ball);
    dots.forEach(([t,q])=>{ const v=dotsTo.get(t.key), n=lay.leaf.get(t.key);
      if(n.core) return;
      const capsule=kept.capsules.get(t.key), scale=capsule?1-.78*closure(capsule,overlay.now||performance.now()):1;
      const r=(Math.min(2.4,.7+room*.03)+5*(v[1]+(v[3]-v[1])*share))*scale;
      n2.fillStyle='rgba('+(grad?grad.of.has(t)?mix(grad.of.get(t).x,RAINBOW):IDLE:mix(v[0]+(v[2]-v[0])*share,COST)).map(Math.round).join(',')+','+(focus&&!near.has(t)?.14:(kept.shape.deep(t)?.5:1)*Math.max(.22,Math.min(1,.62+.5*q[2]))).toFixed(2)+')'; n2.beginPath(); n2.arc(q[0],q[1],r,0,7); n2.fill(); });
    if(!focus&&NAMES.roots) cores.forEach(o=>{ if(cam.r>150) { label(o.name,o.seen[0],o.seen[1]+12,true,false); if(o.stack.all) label(o.stack.name,o.seen[0],o.seen[1]+29,true,false); } });
    // Mirrored tables, and each bud's own words.
    buds.forEach(b=>{ const [g,s]=budStage(b,overlay.now||performance.now(),calm), stood=b.up?plus(b.seat,b.over,b.up*b.base[3]):b.seat, at=q=>q.map((v,i)=>v+(stood[i]+(v-b.mid[i])*(b.pack||.26)-v)*s), hot=!focus||focus.table&&(b.g.unit===focus.table||b.g.tables.includes(focus.table)); if(!hot) return;
      n2.fillStyle=css(b.ink||MINT); b.dots.forEach(d=>{ if(d.born>g) return; const q=seen(at(d.p)); n2.beginPath(); n2.arc(q[0],q[1],2.4-1.2*s,0,7); n2.fill(); }); if(NAMES.buds&&(b.hint||b.g.forming||g>=.62)&&(b.g.unit||b.g.kit||b.g.copy||b.g.forming||focus||buds.length<=4)){ const q=seen(b.g.unit?stood:b.dots.length?b.mid:b.seat); label(b.name,q[0],q[1]-14,true,false); } });
    // The canvases' own names where their branches begin, the larger first; then the tables' where there is room.
    if(!focus){ const heads=[]; (function find(x){ if(x.kids){ if(x.holder) heads.push(x); x.kids.forEach(find); } })(root);
      heads.sort((a,b)=>!!b.slice-!!a.slice||b.size-a.size).forEach(x=>{ const q=seen(x.p); if(x.slice?NAMES.roots:NAMES.branches&&Math.sqrt(x.size)*room>=70) label(x.holder.name.split('/').pop().slice(0,28),q[0],q[1],true,x.slice); }); }
    // Each link once, by its own name, where it is half way.
    if(NAMES.roots&&!focus){ const told=new Set(); paths.forEach((e,i)=>{ if(!e.link) return; const to=(e.b.inst||e.a.inst), id=to.link+'|'+to.name; if(told.has(id)) return; told.add(id); const q=seen(curves[i][STEPS>>1]); label('link '+to.link,q[0],q[1]-10,false); }); }
    if(NAMES.leaves&&(room>46||near.size&&near.size<=80)) dots.reverse().forEach(([t,q])=>{ if(near.has(t)||!focus&&room>46&&q[2]>-.2) label(t.name.split('/').pop().slice(0,34),q[0]+7,q[1],false); }); }
  const settings=e=>e.link?'a link between two instances':'queue '+e.slots+(e.keep?', keeps the latest '+e.keep:', keeps all')+(e.change?', delta-only':'')+(e.delay?', delay '+e.delay:'')+', when empty: '+(EMPTY[e.empty]||e.empty);
  const reading=(e,tag)=>!e?tag+': no such path':!e.on?tag+': not metered   '+settings(e):tag+': '+metric(e.pps)+' packets/s   '+metric(e.bps)+' B/s'+(e.writes?' ('+metric(e.bytes/e.writes)+' B each)':'')+
    '   waiting '+e.mean.toFixed(1)+' of '+e.slots+' on average, full '+(100*e.fullShare).toFixed(1)+'% of ticks   refused '+e.refused+'   overwritten unread '+e.dropped+'\n'+(tag==='now'?'':tag+': ')+(e.link?'':queueText(e))+'   ['+settings(e)+']';
  function tell(){ const f=focus; if(!f){ info.textContent='Drag turns the sphere, wheel zooms, right-drag moves. Hover a path or a table; click to hold it, Escape lets go.'; return; }
    if(f.path){ const e=f.path; info.textContent=e.a.name+' '+port(e.a,e.ca)+'  ->  '+e.b.name+' '+port(e.b,e.cb)+(e.link?'  (link)':e.wire?(!e.plugged?'  (wire, pulled out)':e.joined?'  (joined wire)':'  (wire between canvases)'):'')+'\n'+
      reading(e,peer?'B':'now')+(grad?'\npushes '+metric(e.push)+' bytes/s x packets/root tick   '+ms(e.step)+' along it (wait and one run of its reader)'+(grad.of.has(e.a)&&grad.of.has(e.b)?', '+ms(Math.abs(grad.of.get(e.b).ms-grad.of.get(e.a).ms))+(grad.of.get(e.b).ms<grad.of.get(e.a).ms?' back toward the inputs':' further from the inputs'):''):'')+(peer?'\n'+reading(was(e),'A'):''); return; }
    if(f.table){ const t=f.table, of=paths.filter(e=>e.a===t||e.b===t), sum=(k,d)=>of.filter(e=>e[d]===t).reduce((a,e)=>a+e[k],0);
      info.textContent=t.name+(grad&&grad.of.has(t)?'   '+ms(grad.of.get(t).ms)+' from the inputs, of '+ms(grad.of.get(t).span):'')+'\nmode '+MODE[t.mode]+'   '+ms(perTick(p,t))+' a game tick'+(peer&&peer.byKey[t.key]?' (A: '+ms(perTick(peer,peer.byKey[t.key]))+')':'')+'   '+runsATick(p,t).toFixed(2)+' runs a game tick'+(t.runs?', '+(1e6*t.s/t.runs).toFixed(1)+' us each':'')+'   '+of.length+' paths   in '+metric(sum('pps','b'))+' packets/s '+metric(sum('bps','b'))+
        ' B/s   out '+metric(sum('pps','a'))+' packets/s '+metric(sum('bps','a'))+' B/s\n'+(()=>{ const q=of.filter(e=>e.b===t&&e.turns).sort((a,b)=>passed(b)-passed(a)), got=q.reduce((a,e)=>a+e.taken,0), out=of.filter(e=>e.a===t).reduce((a,e)=>a+e.writes,0);
        return (t.runs?'each run of its own: takes '+(got/t.runs).toFixed(2)+' packets, sends '+(out/t.runs).toFixed(2)+'   ':'')+(q.length?'worst queue: '+port(t,q[0].cb)+' '+queueText(q[0]):''); })()+'\nrows: '+t.rows.join(' | '); return; }
    info.textContent=f.set.size+' paths whose tables match'; }
  // What is looked at is kept by name, so the next readings find it again.
  function look(f,hold){ if(!f||!focus||f.table!==focus.table){ kept.inside=false; kept.side='both'; } kept.held=!!f&&!!hold; kept.focus=!f||f.set?null:f.path?{path:f.path.key}:{table:f.table.key};
    if(f&&focus&&f.path===focus.path&&f.table===focus.table&&f.set===focus.set||!f&&!focus){ if(hold&&f&&f.path&&typeof realWindow==='function') realWindow(p,f.path); return; } focus=f; if(hold&&f&&f.path&&typeof realWindow==='function') realWindow(p,f.path); light(); tell(); editor(); }
  function pick(mx,my){ let best=9, hit=null; p.all.forEach(t=>{ const x=lay.leaf.get(t.key), q=x&&seen(placed(t,x)); if(!q) return; const d=Math.hypot(q[0]-mx,q[1]-my)-q[2]*2; if(d<best){ best=d; hit={table:t}; } }); if(hit) return hit;
    if(!flat){ flat=new Float32Array(curves.length*(STEPS+1)*2); let o=0; curves.forEach(c=>c.forEach(v=>{ const q=seen(v); flat[o++]=q[0]; flat[o++]=q[1]; })); } best=6;
    paths.forEach((e,i)=>{ if(kept.held&&!inFocus(e)) return; const base=i*(STEPS+1)*2; for(let s=0;s<STEPS;s++){ const o=base+s*2,ax=flat[o],ay=flat[o+1],vx=flat[o+2]-ax,vy=flat[o+3]-ay,
      q=Math.max(0,Math.min(1,((mx-ax)*vx+(my-ay)*vy)/(vx*vx+vy*vy||1))),d=Math.hypot(ax+vx*q-mx,ay+vy*q-my); if(d<best){ best=d; hit={path:e}; } } }); return hit; }
  const spot=v=>{ const b=stage.getBoundingClientRect(); return [v.clientX-b.left,v.clientY-b.top]; };
  stage.oncontextmenu=v=>v.preventDefault();
  // Two fingers: their spread zooms about the point between them, and moving them together slides the picture.
  const down=kept.down||(kept.down=new Map()), two=()=>{ const [a,b]=[...down.values()]; return {d:Math.hypot(a.x-b.x,a.y-b.y)||1,x:(a.x+b.x)/2,y:(a.y+b.y)/2}; };
  stage.onpointerdown=v=>{ down.set(v.pointerId,{x:v.clientX,y:v.clientY}); stage.setPointerCapture(v.pointerId);
    if(down.size===2){ kept.pinch={...two(),from:{...view}}; kept.drag=null; return; }
    kept.drag={x:v.clientX,y:v.clientY,from:{...view},slide:v.button===2||v.shiftKey,moved:false}; };
  stage.onpointerup=v=>{ down.delete(v.pointerId); if(kept.pinch){ if(down.size<2) kept.pinch=null; kept.drag=null; return; }
    if(kept.drag&&!kept.drag.moved){ const hit=pick(...spot(v)); look(hit,true); editor(); } kept.drag=null; };
  stage.onpointercancel=v=>{ down.delete(v.pointerId); kept.drag=null; kept.pinch=null; };
  stage.onpointermove=v=>{ kept.over=true; if(down.has(v.pointerId)) down.set(v.pointerId,{x:v.clientX,y:v.clientY});
    const z=kept.pinch; if(z&&down.size>=2){ const n=two(), b=stage.getBoundingClientRect(), k=Math.max(.6,Math.min(30,z.from.k*n.d/z.d)), X=z.x-b.left-w/2, Y=z.y-b.top-H/2;
      view.k=k; view.x=X-(X-z.from.x)*k/z.from.k+n.x-z.x; view.y=Y-(Y-z.from.y)*k/z.from.k+n.y-z.y; look3(); return; }
    const g=kept.drag; if(g){ const dx=v.clientX-g.x,dy=v.clientY-g.y; if(Math.hypot(dx,dy)>4) g.moved=true; if(!g.moved) return;
      if(g.slide){ view.x=g.from.x+dx; view.y=g.from.y+dy; } else { view.yaw=g.from.yaw-dx/(170*Math.sqrt(view.k)); view.pitch=Math.max(-1.57,Math.min(1.57,g.from.pitch-dy/(220*Math.sqrt(view.k)))); } look3(); return; }
    if(!kept.held) look(pick(...spot(v)),false); };
  stage.onpointerleave=()=>{ kept.over=false; if(!kept.held&&!kept.drag) look(null); };
  stage.onwheel=v=>{ v.preventDefault(); const [mx,my]=spot(v), k=Math.max(.6,Math.min(30,view.k*Math.exp(-v.deltaY*.0014))), X=mx-w/2, Y=my-H/2;
    view.x=X-(X-view.x)*k/view.k; view.y=Y-(Y-view.y)*k/view.k; view.k=k; look3(); };
  window.onkeydown=v=>{ if(v.key==='Escape'){ find.value=''; look(null); fill(); } };
)JS"
R"JS(  // The same readings as a table: every number the picture encodes.
  const orders=(peer?[['d','Largest change']]:[]).concat([['bps','Bytes/s'],['pps','Packets/s'],['alert','Full or refusing'],['time','Time cost'],['queue','Queue habits']]);
  if(sort.length!==orders.length){ const old=sort.value; sort.length=0; orders.forEach(([v,t])=>sort.add(new Option(t,v))); if(orders.some(o=>o[0]===old)&&!peer) sort.value=old; }
  function fill(){ const word=find.value.trim().toLowerCase(), k=sort.value, body=[];
    let of=paths.filter(e=>e.on&&(!word||(e.a.name+' '+e.b.name).toLowerCase().includes(word))); if(k==='alert') of=of.filter(e=>e.alert);
    const delta=e=>{ const o=was(e); return e.bps-(o&&o.on?o.bps:0); };
    const value=e=>k==='d'?Math.abs(delta(e)):k==='alert'?e.refused+e.full:e[k]; of.sort((a,b)=>value(b)-value(a));
    const line=(cells,head)=>{ const r=document.createElement('tr'); cells.forEach((c,i)=>{ const d=r.insertCell(); d.textContent=c; d.style.cssText='padding:3px 6px;border-bottom:1px solid #26262c;'+(i?'text-align:right;white-space:nowrap;':'max-width:'+(side-170)+'px;overflow:hidden;text-overflow:ellipsis;')+(head?'color:#999':''); }); body.push(r); return r; };
    // Tables first: those the word finds, the shortest names first, or with no word the ones that hold the whole graph.
    p.all.filter(t=>word?t.name.toLowerCase().includes(word):t.canvas===0&&t.kids.length).sort((a,b)=>a.name.length-b.name.length).slice(0,6).forEach(t=>{ const r=line([t.name.split('/').pop(),t.kids.length?'canvas':'table','']);
      r.title=t.name; r.style.cursor='pointer'; r.onclick=()=>{ look({table:t},true); editor(); }; });
    // What the tables cost a game tick, the dearest first; a canvas's time is its tables' and is not listed again.
    if(k==='time'){ const old=t=>peer&&peer.byKey[t.key]?perTick(peer,peer.byKey[t.key]):0, leaf=p.all.filter(t=>!t.kids.length&&(!word||t.name.toLowerCase().includes(word))), v=t=>peer?perTick(p,t)-old(t):perTick(p,t);
      line(['Table, by time a game tick',peer?'change':'time','runs/tick'],true); leaf.sort((a,b)=>Math.abs(v(b))-Math.abs(v(a))).slice(0,150).forEach(t=>{ const r=line([t.name.split('/').pop()+(t.mode===3?' (Free)':''),(peer?(v(t)>=0?'+':'-'):'')+ms(Math.abs(v(t))),runsATick(p,t).toFixed(1)]);
        r.cells[0].style.boxShadow='inset 3px 0 '+css(mix(costShade(perTick(p,t)),COST)); r.title=t.name; r.style.cursor='pointer'; r.onclick=()=>{ look({table:t},true); editor(); }; }); rows.replaceChildren(...body); return; }
    // How each table takes each queue it reads, by its own runs: those that leave the most behind first.
    if(k==='queue'){ const read=of.filter(e=>e.turns); read.sort((a,b)=>passed(b)-passed(a)||b.found/b.turns-a.found/a.turns);
      line(['Reader \u2190 writer, by its own runs','waiting/run','takes/run'],true); read.slice(0,150).forEach(e=>{ const n=t=>t.name.split('/').pop(), slow=e.several>=8&&e.left>=.5*e.several, r=line([(slow?'\u26a0 ':'')+n(e.b)+' \u2190 '+n(e.a),(e.found/e.turns).toFixed(1),(e.taken/e.turns).toFixed(1)]);
        r.cells[0].style.boxShadow='inset 3px 0 '+css(slow?ALERT:colour(e)); r.title=e.b.name+' '+port(e.b,e.cb)+' <- '+e.a.name+'\n'+queueText(e); r.style.cursor='pointer'; r.onclick=()=>{ look({path:e},true); editor(); }; });
      if(!read.length) line(['No run has taken a packet yet.','','']); rows.replaceChildren(...body); return; }
    line(['Path',peer?'B/s change':'B/s','Pkt/s'],true);
    of.slice(0,150).forEach(e=>{ const n=t=>t.name.split('/').pop(), v=delta(e), r=line([(e.alert?'\u26a0 ':'')+n(e.a)+' \u2192 '+n(e.b),peer?(v>=0?'+':'-')+metric(Math.abs(v)):metric(e.bps),metric(e.pps)]);
      r.cells[0].style.boxShadow='inset 3px 0 '+css(colour(e))+(e.alert?',inset 6px 0 '+css(ALERT):''); r.title=e.a.name+' -> '+e.b.name; r.style.cursor='pointer'; r.onclick=()=>{ look({path:e},true); editor(); }; });
    if(!of.length) line([k==='alert'?'No path was full or refused a packet.':'Nothing matches.','','']); rows.replaceChildren(...body); }
)JS"
R"JS(  // What is held can be changed: a table's running, or a path's contract with the running of the tables at its ends. A
  // change is tried first: the house undoes it by itself unless it is kept. A table's change goes to it alone or to all
  // inside it too, and to the paths into them, out of them, or both.
  const RUNS=[['as the graph',-1],['Sequential',0],['Pooled',1],['Slip',2],['Free',3]];
  function editor(){ const box=ui.edit, held=kept.held&&focus&&!focus.set?focus:null, trial=kept.trial; if(!trial&&!kept.canEdit){ box.style.display='none'; box.dataset.of=''; return; }
    const of=trial?'trial':!held?'graph':held.path?'path '+held.path.key:'table '+held.table.key+kept.inside; box.style.display='flex'; if(box.dataset.of===of) return; box.dataset.of=of; box.replaceChildren();
    const add=(tag,text)=>{ const x=document.createElement(tag); if(text) x.textContent=text; if(tag!=='span'&&tag!=='label') x.style.cssText='background:#26262c;color:#eee;border:1px solid #666;font:12px system-ui;padding:3px 7px'; box.append(x); return x; };
    const post=async body=>{ try{ const r=await fetch(LIVE+'/contract',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)}), d=await r.json(); return r.ok?d:{error:d.error||'refused'}; } catch(_){ return {error:'The house did not answer'}; } };
    const again=note=>{ box.dataset.of=''; kept.note=note||''; if(kept.ui.redo) kept.ui.redo(); }, short=t=>t.name.split('/').pop();
    if(trial){ add('span','On trial: '+trial.text); const left=add('span'), clock=setInterval(()=>{ const s=Math.ceil((trial.until-performance.now())/1000); if(kept.trial!==trial) return clearInterval(clock); if(s<=0){ clearInterval(clock); kept.trial=null; again('Undone: nobody kept it.'); } else left.textContent='undone in '+s+' s'; },250);
      [['Keep it','keep'],['Undo now','undo']].forEach(([t,what])=>{ add('button',t).onclick=async()=>{ const d=await post({do:what}); kept.trial=null; again(d.error||(what==='keep'?'Kept.':'Undone.')); }; }); return; }
    // Back to the settings the house was built with: `what` is held, or nothing for the whole graph.
    const defaults=(t,what)=>{ add('button',t).onclick=async()=>{ const d=await post({do:'defaults',...(typeof what==='function'?what():what)}); if(d.error||d.state!=='trial') return again(d.error||'Already as the house was built.');
        kept.trial={text:'defaults for '+d.tables+' tables and '+d.paths+' paths',until:performance.now()+15000}; again(); }; };
    const kitPost=async body=>{ try{ const r=await fetch(LIVE+'/kit',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)}), d=await r.json(); return r.ok?d:{error:d.error||'refused'}; } catch(_){ return {error:'The house did not answer'}; } };
    // The house fusing itself (fuse_keeper.cpp): on or off, what it is doing, and each unit to be taken apart by hand.
    const itself=()=>{ const l=add('label','Fuses itself '), c=document.createElement('input'), now=add('span'); c.type='checkbox'; c.disabled=true; l.append(c); now.style.color='#aaa';
      const show=d=>{ if(box.dataset.of!==of) return; if(d.error){ now.textContent=d.error; return; } c.disabled=false; c.checked=d.on===true; now.textContent=d.on?d.now:''; }; kitPost({do:'itself'}).then(show);
      c.onchange=async()=>{ c.disabled=true; show(await kitPost({do:'itself',on:c.checked})); };
      (p.units||[]).forEach(u=>{ add('button','Take '+u[1].length+' tables apart').onclick=async()=>{ const d=await kitPost({do:'unfuse',table:u[0]}); again(d.error||'Taken apart.'); }; }); };
    if(!held){ defaults('Load all defaults',{}); itself(); add('span',kept.note||'Select a table or path to change it.').style.color='#aaa'; kept.note=''; return; }
    const theirs=[held.table,held.path&&held.path.a,held.path&&held.path.b].find(t=>t&&t.inst); if(theirs){ add('span',(held.path&&held.path.link?'The link to ':'')+theirs.inst.name+(held.path&&held.path.link?'':' is a linked instance')+': only looked at from here.').style.color='#aaa'; return; }
    const parts=[], choose=(into,k,name,options,now,odd)=>{ const l=add('label',name+' '), s=add('select'); options.forEach(([t,v])=>s.add(new Option(t,v))); if(!options.some(o=>o[1]===now)) s.add(new Option(odd?odd(now):now,now));
      s.value=now; l.append(s); parts.push(()=>{ const v=+s.value; if(v===now) return null; into[k]=v; return name.toLowerCase()+' '+s.selectedOptions[0].text; }); };
    const send=body=>{ add('button','Try for 15 s').onclick=async()=>{ const text=parts.map(f=>f()).filter(Boolean); if(!text.length){ note.textContent='Nothing is different.'; return; }
        const d=await post(body()); if(d.error){ note.textContent=d.error; return; } kept.trial={text:(held.path?short(held.path.a)+' \u2192 '+short(held.path.b):short(held.table))+(d.group?' ('+d.tables+' tables, '+d.paths+' paths)':'')+': '+text.join(', '),until:performance.now()+15000}; again(); };
      defaults('Load default',held.path?{canvas:held.path.canvas,index:held.path.index,from:held.path.a.name,to:held.path.b.name,tables:[held.path.a,held.path.b].map(place)}:()=>({group:group(held.table)}));
      const note=add('span',kept.note||''); kept.note=''; note.style.color='#aaa'; };
    // The source of what a table runs, to edit and put back into the running graph (tools/house_rows.py).
    const sources=ts=>{ if(!kept.mayEdit) return; const ids=[...new Set(ts.flatMap(t=>t.rows).filter(r=>!['IN','OUT','row'].includes(r)).map(r=>r.replace(/_ver_[^]*$/,'')))]; if(!ids.length) return; const l=add('span','Source '); ids.forEach(r=>{ const a=document.createElement('a'); a.textContent=r; a.href='/graph/row?id='+encodeURIComponent(r); a.target='_blank'; a.style.cssText='color:#8cf;margin-right:8px'; l.append(a); }); };
    const place=t=>({canvas:t.canvas,module:t.index,name:t.name}), group=t=>({...place(t),inside:kept.inside,ends:kept.side});
    // A kit (kit_records.h): the group this table is in, made one row for a linked instance, planted, handed over, taken back.
    const kitTools=t=>{ const mine=kitsOf(p).find(k=>k.tables.includes(t)), could=!mine&&groupsOf(p).find(g=>!g.inst&&!g.unit&&!g.forming&&g.tables.includes(t)); if(!mine&&!could) return;
      const l=add('span',mine?'Kit '+mine.kit.name.slice(0,8)+': ':'Its group of '+could.tables.length+': '), say=x=>again(x.error||(x.waiting?x.waiting:'')); l.style.color=mine&&mine.kit.handed?'#ffc43e':'#b0f0cc';
      if(mine){ const k=mine.kit, act=(text,what)=>{ add('button',text).onclick=async()=>say(await kitPost({do:what,link:k.worker||kept.kitLink||'',kit:k.name})); };
        if(k.stage===4&&!k.handed) act('Hand it over','hand'); if(k.handed) act('Take it back','back'); if(!k.lifted) act('Take back and lift','lift'); return; }
      const pickLink=add('select'); kitPost({do:'links'}).then(d=>{ (d.links||[]).forEach(o=>pickLink.add(new Option(o.link+' (over '+o.hub+')',o.link))); if(!pickLink.length) pickLink.add(new Option('no link offered over a hub','')); });
      add('button','Make a kit for').onclick=async()=>{ if(!pickLink.value) return; kept.kitLink=pickLink.value; const d=await kitPost({do:'make',canvas:could.tables[0].canvas,tables:could.tables.map(x=>x.index),link:pickLink.value}); if(d.error) return say(d);
        const wait=setInterval(async()=>{ const s=await kitPost({do:'state'}), j=s.job||{}; if(j.state==='building') return; clearInterval(wait); again(j.state==='planted'?'Kit '+j.kit.slice(0,8)+' planted for '+j.link+'.':(j.why||s.error||'It was not built.')); },1500); again('Building the kit...'); }; };
    if(held.table){ const t=held.table; add('span','Reading its settings...'); post({do:'read',...place(t)}).then(d=>{ if(box.dataset.of!==of) return; box.replaceChildren(); if(d.error){ add('span',d.error); return; } const now=d.set, set={}, ways={}, leave=[['leave as is',-2]];
        // Across several tables there is no one present setting, so each starts as "leave as is".
        const each=(k,name,options,odd)=>kept.inside?choose(set,k,name,leave.concat(options),-2):choose(set,k,name,options,now[k],odd);
        const pick=(name,options,now,then)=>{ const l=add('label',name+' '), s=add('select'); options.forEach(([t,v])=>s.add(new Option(t,v))); s.value=now; l.append(s); s.onchange=()=>then(s.value); };
        if(t.kids.length) pick('Change',[['only this table',0],['this and all inside it',1]],kept.inside?1:0,v=>{ kept.inside=v==='1'; again(); });
        each('mode','Run mode',RUNS); each('clock','When Free',[['as its ports allow',0],['each tick of its own canvas',1],['every 10 ms',10000],['every 100 ms',100000],['every second',1000000]].concat(followable(p,t,kept.inside,kept.cable)),v=>v<0?followed(p,v):'every '+v+' us');
        each('skip','Runs',[['every time',0],['every 2nd time',1],['every 4th time',3],['every 8th time',7],['every 60th time',59]],v=>'every '+(v+1)+' times'); each('paused','State',[['running',0],['paused',1]]);
        each('batch','Takes in one run',[['as built',0],['1',1],['2',2],['4',4],['8',8],['16',16],['64',64],['all that waits',1048576]],v=>'up to '+v);
        if(kept.inside||t.rows.some(r=>r.includes('tensor.state.library'))){ each('level','Jobs stripped for speed',[['not',0],['one level',1],['two levels',2],['three levels',3]],v=>v+' levels'); each('budget','A job back within',[['any time',0],['2 ms',2000],['4 ms',4000],['8 ms',8000],['16 ms',16000],['33 ms',33000]],v=>v+' us'); }
        if(!kept.inside&&t.kids.length) each('workers','Threads that share its tick',[['every processor',0]].concat([1,2,3,4,6,8,12,16].map(n=>[n,n])));
        each('guard','If a row fails',[['as it is',0],['pause this table',1]].concat(kept.inside?[]:t.rows.map((r,i)=>['pause it for '+r.replace(/_ver_[^]*$/,'')+' only',i+2]).filter(o=>!/for (IN|OUT|row) only/.test(o[0]))),v=>'guarding row '+(v-2));
        pick('Paths',[['inputs','in'],['outputs','out'],['inputs and outputs','both']],kept.side,v=>{ kept.side=v; });
        choose(ways,'length','Queue length',leave.concat([[1,1],[2,2],[4,4],[8,8],[16,16],[32,32],[64,64],[128,128],[256,256],[1024,1024]]),-2); choose(ways,'keep','Keep',leave.concat([['all',0],['latest 1',1],['latest 2',2],['latest 4',4]]),-2); choose(ways,'on_change','Send',leave.concat([['every packet',0],['only changes',1]]),-2);
        choose(ways,'empty','When empty',leave.concat(EMPTY.map((t,i)=>[t,i]).filter(o=>o[1]!==3)),-2);
        send(()=>({do:'group',group:group(t),set,ways})); sources([t]); kitTools(t); }); return; }
    const e=held.path, set={}, ends=[{},{}]; if(!e.a.inst) kept.cable=[e.canvas,e.index];
    if(e.slots>0){ choose(set,'length','Queue length',[[1,1],[2,2],[4,4],[8,8],[16,16],[32,32],[64,64],[128,128],[256,256],[1024,1024]],e.slots); choose(set,'keep','Keeps',[['all',0]].concat([1,2,4,8].map(n=>['latest '+n,n])),e.keep,v=>'latest '+v); choose(set,'on_change','Sends',[['every packet',0],['only changes',1]],e.change?1:0);
      choose(set,'empty','When empty',EMPTY.map((t,i)=>[t,i]),e.empty); if(e.wire) choose(set,'plugged','Wire',[['plugged in',1],['pulled out',0]],e.plugged); } else add('span','This path has no queue to change.');
    [e.a].concat(e.b===e.a?[]:[e.b]).forEach((t,i)=>choose(ends[i],'mode',short(t).slice(0,24)+' runs',RUNS,t.mode));
    send(()=>{ const body={tables:[e.a,e.b].map((t,i)=>({...place(t),set:ends[i]})).filter(x=>Object.keys(x.set).length)}; return Object.keys(set).length?{...body,canvas:e.canvas,index:e.index,from:e.a.name,to:e.b.name,set}:body; }); sources([e.a,e.b]); }
  ui.redo=editor;
  const search=()=>{ const word=find.value.trim().toLowerCase(); look(word?{set:new Set(paths.filter(e=>(e.a.name+' '+e.b.name).toLowerCase().includes(word)))}:null,true); };
  find.oninput=()=>{ fill(); search(); }; sort.onchange=fill; fill();
  const f=kept.focus, e=f&&f.path&&p.pathBy[f.path], t=f&&f.table&&p.byKey[f.table]; look3(); focus=e?{path:e}:t?{table:t}:null; light(); tell(); editor(); if(!focus&&find.value) search();
  let last=0; (function frame(now){ if(ui.gl.isContextLost()) return; if(!calm&&!kept.over&&!kept.held&&last){ view.yaw+=Math.min(.1,(now-last)/1000)*.05; look3(); } last=now;
    const tween=tweenNow(now); if(tween[0]!==share){ share=tween[0]; stale=true; } if(!calm&&buds.some(b=>budMoving(b,now,calm))) stale=true; buds.forEach(b=>{ b.flow=calm?[0,0,0,0]:budFlow(b,now); b.up=budRise(b,now,calm); }); overlay.now=now;
    for(const {t} of capsules){ const c=kept.capsules.get(t.key), closed=closure(c,now); if(c.last!==closed){c.last=closed; stale=true;} }
    const inn=slept(now); if(inn!==kept.inn){ kept.inn=inn; stale=true; } if(stale) overlay(); const phase=calm?0:(now/1000)%(2*Math.PI); scene.draw(w,H,dpr,cam,tween,[...centre,inn],phase);
    scene.buds.draw(w,H,cam,b=>[...budStage(b,now,calm),!focus||focus.table&&(b.g.unit===focus.table||b.g.tables.includes(focus.table))?1:.1],b=>{
      const capsule=capsuleFor.get(b.g.unit);
      return capsule?[...capsule.center,closure(kept.capsules.get(capsule.t.key),now)]:[0,0,0,0];
    }); if(typeof realDraw==='function') realDraw({gl:ui.gl,p,paths,curves,cam,w,h:H,inFocus,calm});
    const glass=[];
    for(const table of glassTables) {
      const [x,y]=seen(placed(table,lay.leaf.get(table.key))), opacity=table.paused ? .44 : 1;
      if(gpuTables.has(table)) glass.push([x,y,16,opacity,1]);
      if(table.python||table.pythonCallout) glass.push([x,y,table.pythonCallout?13:10,opacity,0]);
    }
    scene.glass(w,H,phase,glass);
    if(ui.unitDepth){
      const capsule=capsules.find(({t})=>t.key===ui.unitTarget.value);
      if(capsule){
        const [x,y,z]=seen(capsule.center), radius=capsule.radius*cam.r*EYE/(EYE-z);
        scene.unitTest(ui.unitDepth,x,y,radius,closure(kept.capsules.get(capsule.t.key),now),cam.turn,dpr);
      }
    }
    edgeFrame=requestAnimationFrame(frame); })(performance.now());
  return ui.holder; }
const gradeBy=()=>{ let by='even'; try{ by=localStorage.getItem('graph gradient')||by; }catch(e){} return by==='time'?'time':'even'; };
)JS"
R"JS(// On a live page a table's place in the rainbow goes on from where it was, a sixth of the way each reading: one reading's luck
// does not recolour the graph. Its milliseconds are this reading's own.
const PLACES=new Map();
const graded=p=>{ const g=gradient(p), by=gradeBy(); g.of.forEach((v,t)=>{ if(typeof LIVE==='undefined'||!p.live){ v.x=v[by]; return; } if(v.held===by) return;
  const key=by+'|'+(p.name||'')+'|'+t.key, was=PLACES.get(key); v.held=by; v.x=was===undefined?v[by]:was+(v[by]-was)/6; PLACES.set(key,v.x); }); return g; };
function otherGrade(){ try{ localStorage.setItem('graph gradient',gradeBy()==='time'?'even':'time'); }catch(e){} show(); }
function gradLegend(p){ const g=gradient(p), even=gradeBy()==='even'; return 'Work gradient: inputs <span style="display:inline-block;width:160px;height:9px;vertical-align:middle;background:linear-gradient(90deg,'+RAINBOW.map(s=>css(s[1])+' '+100*s[0]+'%').join(',')+')"></span> outputs, '+ms(g.span)+
  ' from end to end. <button onclick="otherGrade()" style="background:#26262c;color:#eee;border:1px solid #666;font:12px system-ui;padding:2px 7px;cursor:pointer">'+(even?'Colours spread evenly: show true to time':'Colours true to time: spread evenly')+'</button> A table\'s colour is its '+(even?'place in the order of ':'')+'distance from the inputs in waiting and work, solved from the graph Laplacian with every cable weighted by bytes/s x packets/root tick. '+(even?'Hover a cable or table for its milliseconds. ':'A sudden change of colour along a cable is a long wait or a slow reader. ')+g.back+' of '+g.cables+' cables run back toward the inputs (loops); the distances account for '+(100*g.fit).toFixed(0)+'% of what the cables say. Width: bytes/s. Grey: nothing moves.'; }
function edgeLegend(p,peer){ const e=pathsOf(p).filter(x=>x.on), live=e.filter(x=>x.pps>0), swatch=(stops)=>'<span style="display:inline-block;width:90px;height:9px;vertical-align:middle;background:linear-gradient(90deg,'+stops.map(s=>css(s[1])+' '+100*s[0]+'%').join(',')+')"></span>';
  const total=live.reduce((a,x)=>a+x.bps,0);
  return live.length+' of '+e.length+' metered paths moving, '+metric(total)+' B/s. '+(peer?'Bytes/s, less '+swatch(CHANGE)+' more (10x at the ends), violet only in B':'Packets/s, few '+swatch(TRAFFIC)+' many')+
    '. Width: bytes/s. Comets run from writer to reader. <span style="color:'+css(ALERT)+'">\u26a0 Red stripes</span>: full or refusing. Dots: tables, by their time a game tick, little '+swatch(COST)+' 10 ms. The clear ball in the middle is the whole instance: its size the time it takes in a tick, <span style="color:#f66">red</span> how much of it is full or refusing, <span style="color:#6e6">green</span> how near it is to 60 ticks a second, <span style="color:#69f">blue</span> its bytes a second, and more solid the more of its tables are awake. The ring around it is one tick\'s sixtieth of a second: what its tables hold the tick for is stacked along it, the largest first; past once round, in red, it cannot keep 60. Tables on their own clock are not on it. The nucleus inside it is the roots, each canvas\'s one way in and out; a <span style="color:#6096eb">blue</span> one belongs to a canvas that only hands on what it is given.'+(groupsOf(p).length?' <span style="color:'+css(MINT)+'">Buds</span>: kits, groups of tables compiled as one row for another instance, drawn as far as each has really got; a label alone is a group that could become one'+(p.joinable?' ('+p.joinable+' of '+p.all.length+' tables could join one)':'')+'. <span style="color:'+css(STEEL)+'">Steel bands</span>: one unit stands for them; a <span style="color:'+css(STEEL)+'">steel shell</span>: the tables under it are compiled into one row, which runs, and lie asleep inside, ready to go on by themselves; its openings are the cables it really has.':'')+(p.all.some(t=>t.python||t.pythonCallout)?' Blue and yellow spheres: Python rows or callouts.':'')+(p.all.some(t=>t.gpuWork)||e.some(x=>x.ssbo)?' Rainbow spheres: GPU rows and SSBO endpoints. A rainbow band marks SSBO storage.':'')+(p.all.some(t=>t.capsule)?' Thin brown shells mark dormant console tables.':'')+lookingText(p); }
)JS";
}  // namespace house_load
