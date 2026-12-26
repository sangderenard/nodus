#pragma once
// The live graph page's costly part (graph_page.cpp): what the cables carry right now (edge_samples.h), drawn on the cables and in
// little windows. It is off until the viewer turns it on past its warning, every visit anew, and stops by itself when the page is
// hidden. On the graph's own machine it asks the page's row; anywhere else it asks Meowdoku, which gives it to signed-in people with
// the right to see Nodus and to nobody else. Included after the edge view, whose script calls realDraw and realDim.
namespace house_load {
inline constexpr char graph_samples_page[] = R"JS(
const REAL={on:false,scroll:realKeeps(),timer:0,feeds:new Map(),panels:[],shape:null,texture:null,prog:null,version:'',note:'',cut:0};
function realKeeps(set){ try{ if(set!==undefined) localStorage.setItem('nodus-real-scroll',set?'1':'0'); return localStorage.getItem('nodus-real-scroll')!=='0'; }catch(e){ return set!==false; } }
const REAL_KIND=['bytes','f32','f64','i8','i16','i32','i64','u8','bytes','bytes2','bytes4','bytes8','u16','u32','u64','bool','ptr'];
const realHere=['127.0.0.1','localhost','[::1]'].includes(location.hostname), realURL=realHere?'graph-data':'/api/nodus/edge-samples';
// A sample as the page keeps it: numbers in v, row after row.
function realSample(s){ const [canvas,edge,dtype,rows,cols,ch,allRows,allCols,lo,hi,lost,text]=s, raw=atob(text), n=rows*cols*ch, plain=raw.length===n, v=new Float32Array(n);
  for(let i=0;i<n;i++) v[i]=plain?raw.charCodeAt(i):lo+(hi-lo)*(raw.charCodeAt(2*i)|raw.charCodeAt(2*i+1)<<8)/65535;
  const wave=!plain&&rows<=2&&ch===1&&cols>=32; return {dtype,rows,cols,ch,allRows,allCols,lo,hi,lost,plain,v,wave,peak:Math.max(Math.abs(lo),Math.abs(hi))||1,at:performance.now()}; }
// Which instance's cable a path is: a linked one's canvases stand after this one's, or it is the whole page by itself.
function realOf(p,e){ if(!REAL.on||e.canvas<0||!(p.live||typeof feeds==='undefined'&&p===PAGES[0])) return null; let name=typeof p.here==='number'?p.name:'', canvas=e.canvas;
  (p.instances||[]).forEach(i=>{ if(e.canvas>=i.at){ name=i.inst.name; canvas=e.canvas-i.at; } }); const f=REAL.feeds.get(name); return f&&f.get(canvas+'.'+e.index)||null; }
// A cable's strip: what it carried, joined into one line that runs from its source to its reader. Each sampled packet adds a piece. Only the
// newest packet of a moment is seen, so a wave goes on from the place in the new packet that looks most like the strip's end.
const STRIP=512, STRIP_SEEN=128, STRIP_PIECE=32;
function realJoin(t,s){ const now=performance.now(), n=s.rows*s.cols, two=s.wave&&s.rows>1; if(!t||t.wave!==s.wave) t={wave:s.wave,a:new Float32Array(STRIP).fill(s.wave?0:-1),b:new Float32Array(STRIP),end:0,play:0,peak:0,gap:600,at:0,pace:0};
  if(t.at) t.gap+=(Math.max(120,Math.min(4000,now-t.at))-t.gap)*.3; t.at=now; t.peak=Math.max(s.peak,t.peak*.97); const put=(x,y)=>{ const i=t.end++%STRIP; t.a[i]=x; t.b[i]=y; }, last=(k,v)=>v[(t.end-1-k+STRIP*2)%STRIP];
  if(!REAL.scroll){ for(let j=0;j<STRIP_SEEN;j++){ const f=j/STRIP_SEEN; if(s.wave){ const c=Math.floor(f*s.cols); put(s.v[c],two?s.v[s.cols+c]:0); } else { const c=Math.floor(f*n); put(Math.abs(s.v[c*s.ch])/(s.peak||1),n<33&&j&&c!==Math.floor((j-1)/STRIP_SEEN*n)?.45:1); } } t.peak=s.peak; t.play=t.end; return t; }   // the packet as it is
  if(s.wave){ const k=Math.min(16,s.cols>>2), more=Math.min(STRIP_PIECE,s.cols-k), at=(r,i)=>s.v[r*s.cols+i]; let from=0, least=Infinity;
    if(t.end) for(let o=0;o+k+more<=s.cols;o++){ let miss=0; for(let j=0;j<k&&miss<least;j++){ const d=at(0,o+k-1-j)-last(j,t.a), q=two?at(1,o+k-1-j)-last(j,t.b):0; miss+=d*d+q*q; } if(miss<least){ least=miss; from=o; } }
    const x=t.end?last(0,t.a)-at(0,from+k-1):0, y=t.end&&two?last(0,t.b)-at(1,from+k-1):0; for(let j=0;j<more;j++){ const f=Math.max(0,1-(j+1)/9); put(at(0,from+k+j)+x*f,two?at(1,from+k+j)+y*f:0); } }
  else { const cells=Math.min(n,STRIP_PIECE), wide=Math.max(1,Math.floor(STRIP_PIECE/cells)); for(let c=0;c<cells;c++){ const m=Math.abs(s.v[Math.floor(c*n/cells)*s.ch])/(t.peak||1); for(let j=0;j<wide;j++) put(m,wide>3&&!j?.45:1); } }
  if(t.end-t.play>STRIP-STRIP_SEEN-8) t.play=t.end-STRIP_PIECE; t.pace=(t.end-t.play)/(t.gap*1.08); return t; }
const realDim=(p,e)=>realOf(p,e)?.12:1;
// Dark, then teal, then near white by size; below nothing it is amber.
const realShade=(x,signed)=>{ const m=Math.min(1,Math.abs(x)), to=signed&&x<0?[255,176,84]:[88,226,214], k=Math.pow(m,.7), w=Math.max(0,(m-.8)/.2)*.35; return [26,28,40].map((d,i)=>{ const c=d+(to[i]-d)*k; return c+(255-c)*w; }); };
const REAL_VS=`attribute vec3 p,t; attribute vec4 way; attribute vec3 kind,hue; uniform mat3 turn; uniform vec4 view; uniform vec2 size; uniform sampler2D data,runs; varying vec4 vAt; varying vec3 vHue; varying float vLit,vRow;
vec2 seen(vec3 r){ return view.xy+r.xy*view.z*3.4/(3.4-r.z); }
float past(float u){ vec4 h=texture2DLod(runs,vec2(.5,way.z),0.); return fract((h.r*65280.+h.g*255.)/65536.-u*.25); }   // the newest at the source, 128 of the strip's 512 along the cable
vec3 put(vec3 q,vec3 d,float u){ if(kind.x<.5) return q; vec3 a=normalize(cross(d,q)+vec3(1e-6)), b=normalize(cross(d,a)); vec2 s=texture2DLod(data,vec2(past(u),way.z),0.).rg*2.-1.; float ends=smoothstep(0.,.08,u)*smoothstep(0.,.08,1.-u); return q+(a*s.x+b*s.y)*.062*ends; }
void main(){ vec3 r=turn*put(p,t,way.y); float e=1./256.; vec2 q=seen(r), d=seen(turn*put(p+t*kind.y*e,t,way.y+e))-seen(turn*put(p-t*kind.y*e,t,way.y-e)); float l=length(d); d=l>1e-5?d/l:vec2(1.,0.);
 float half_=(kind.x<.5?2.3:1.05)*clamp(sqrt(view.w),1.,2.6)+1.; vAt=vec4(way.x*half_,half_-1.,way.y,0.); vRow=way.z; vHue=hue; vLit=way.w*mix(.35,1.,smoothstep(-1.,.6,r.z))*(kind.x<.5?1.:2.);
 q+=vec2(-d.y,d.x)*way.x*half_; gl_Position=vec4(q.x/size.x*2.-1.,1.-q.y/size.y*2.,0.,1.); }`;
const REAL_FS=`precision highp float; varying vec4 vAt; varying vec3 vHue; varying float vLit,vRow; uniform sampler2D data,runs;
void main(){ bool wave=vLit>1.; float lit=wave?vLit*.5:vLit, body=1.-smoothstep(vAt.y-.7,vAt.y+.6,abs(vAt.x)); vec4 h=texture2D(runs,vec2(.5,vRow)); float at=fract((h.r*65280.+h.g*255.)/65536.-vAt.z*.25); vec4 s=texture2D(data,vec2(wave?at:(floor(at*512.)+.5)/512.,vRow));
 vec3 own=mix(vHue,vec3(1.),.12);   // what a cable carries wears the colour the view gives that cable
 if(wave){ vec3 c=mix(own,vec3(1.),.35*clamp(s.g*2.-1.,0.,1.)); float a=body*lit*.95; gl_FragColor=vec4(c*a,a); return; }
 float a=body*lit*(.12+.58*s.g)*step(.01,s.b); gl_FragColor=vec4(mix(vec3(.1,.11,.15),own,s.r)*a,a); }`;
const REAL_MOST=700, REAL_STEPS=128;
function realProgram(gl){ if(REAL.prog&&REAL.prog.gl===gl) return REAL.prog; if(!gl.getParameter(gl.MAX_VERTEX_TEXTURE_IMAGE_UNITS)) return null;
  const make=(k,text)=>{ const s=gl.createShader(k); gl.shaderSource(s,text); gl.compileShader(s); if(!gl.getShaderParameter(s,gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s)); return s; }, id=gl.createProgram();
  gl.attachShader(id,make(gl.VERTEX_SHADER,REAL_VS)); gl.attachShader(id,make(gl.FRAGMENT_SHADER,REAL_FS)); gl.linkProgram(id); if(!gl.getProgramParameter(id,gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(id));
  const uni={}; ['turn','view','size','data','runs'].forEach(k=>uni[k]=gl.getUniformLocation(id,k)); const at=['p','t','way','kind','hue'].map(k=>gl.getAttribLocation(id,k));
  REAL.shape=null; REAL.texture=null; return REAL.prog={gl,id,uni,at,vb:gl.createBuffer(),hb:gl.createBuffer(),ib:gl.createBuffer(),tex:gl.createTexture(),runs:gl.createTexture()}; }
// Drawn over the paths each frame. The bands are laid again when other cables have something to show; new packets only fill the texture, and each frame moves every strip on.
function realDraw(o){ if(!REAL.on) return; const {gl,p,paths,curves,cam,w,h,inFocus,calm}=o, prog=realProgram(gl); if(!prog) return;
  const now=performance.now(), gone=Math.min(1000,now-(REAL.drew||now)); REAL.drew=now; let list=paths.map((e,i)=>[e,i,realOf(p,e)]).filter(x=>x[2]); if(list.length>REAL_MOST) list=list.sort((a,b)=>b[0].bps-a[0].bps).slice(0,REAL_MOST).sort((a,b)=>a[1]-b[1]); if(!list.length) return;
  const key=REAL.version+'|'+list.length; let rows=1; while(rows<list.length) rows*=2; const lit=e=>inFocus(e)?1:.08, shape=kept.shape.key+'#'+list.map(x=>x[1]+(x[2].wave?'w':'b')+(lit(x[0])<1?'-':'')).join();
  if(REAL.shape!==shape){ REAL.shape=shape; const N=REAL_STEPS+1, v=new Float32Array(list.length*N*2*13), x=new Uint32Array(list.length*REAL_STEPS*6); let a=0,b=0;
    list.forEach(([e,i,s],k)=>{ const c=curves[i], m=c.length-1; let long=0; for(let j=0;j<m;j++) long+=len(c[j+1].map((q,d)=>q-c[j][d]));
      for(let j=0;j<N;j++){ const u=j/REAL_STEPS, f=Math.min(m-1,Math.floor(u*m)), g=u*m-f, q=c[f].map((z,d)=>z+(c[f+1][d]-z)*g), t=c[Math.min(m,f+2)].map((z,d)=>z-c[Math.max(0,f-1)][d]), l=len(t)||1;
        for(const side of [-1,1]){ v.set([...q,t[0]/l,t[1]/l,t[2]/l,side,u,(k+.5)/rows,lit(e),s.wave?1:0,long,0],a); a+=13; }
        if(j<REAL_STEPS){ const z=(k*N+j)*2; x.set([z,z+1,z+2,z+2,z+1,z+3],b); b+=6; } } });
    gl.bindBuffer(gl.ARRAY_BUFFER,prog.vb); gl.bufferData(gl.ARRAY_BUFFER,v,gl.DYNAMIC_DRAW); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,prog.ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,x,gl.DYNAMIC_DRAW); REAL.count=x.length; REAL.texture=null; REAL.hues=null; }
  if(REAL.hues!==kept.hues){ REAL.hues=kept.hues; const N=REAL_STEPS+1, c=new Float32Array(list.length*N*6); let a=0; list.forEach(([e,i])=>{ for(let j=0;j<N;j++){ const q=kept.hueAt(i,j/REAL_STEPS); c.set(q,a); c.set(q,a+3); a+=6; } }); gl.bindBuffer(gl.ARRAY_BUFFER,prog.hb); gl.bufferData(gl.ARRAY_BUFFER,c,gl.DYNAMIC_DRAW); }
  gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D,prog.tex);
  if(REAL.texture!==key){ REAL.texture=key; const d=new Uint8ClampedArray(STRIP*rows*4); list.forEach(([e,i,s],k)=>{ const t=s.strip, g=127/(t.peak||1); for(let j=0;j<STRIP;j++){ const z=(k*STRIP+j)*4; d[z+3]=255;
        if(t.wave){ d[z]=127.5+g*t.a[j]; d[z+1]=127.5+g*t.b[j]; } else if(t.a[j]>=0){ d[z]=40+215*Math.pow(t.a[j],.7); d[z+1]=255*t.b[j]; d[z+2]=255; } } });
    gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,STRIP,rows,0,gl.RGBA,gl.UNSIGNED_BYTE,new Uint8Array(d.buffer)); [[gl.TEXTURE_MIN_FILTER,gl.LINEAR],[gl.TEXTURE_MAG_FILTER,gl.LINEAR],[gl.TEXTURE_WRAP_S,gl.REPEAT],[gl.TEXTURE_WRAP_T,gl.CLAMP_TO_EDGE]].forEach(q=>gl.texParameteri(gl.TEXTURE_2D,...q)); }
  const runs=new Uint8Array(rows*4); list.forEach(([e,i,s],k)=>{ const t=s.strip; if(calm) t.play=t.end; else if(t.moved!==now){ t.moved=now; t.play=Math.min(t.end,t.play+t.pace*gone); }
    const q=Math.floor((t.play-.5+STRIP)%STRIP/STRIP*65536); runs[k*4]=q>>8; runs[k*4+1]=q&255; });
  gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D,prog.runs); gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,1,rows,0,gl.RGBA,gl.UNSIGNED_BYTE,runs); [[gl.TEXTURE_MIN_FILTER,gl.NEAREST],[gl.TEXTURE_MAG_FILTER,gl.NEAREST],[gl.TEXTURE_WRAP_S,gl.CLAMP_TO_EDGE],[gl.TEXTURE_WRAP_T,gl.CLAMP_TO_EDGE]].forEach(q=>gl.texParameteri(gl.TEXTURE_2D,...q)); gl.activeTexture(gl.TEXTURE0);
  gl.useProgram(prog.id); gl.uniformMatrix3fv(prog.uni.turn,false,cam.turn); gl.uniform4f(prog.uni.view,cam.x,cam.y,cam.r,cam.k); gl.uniform2f(prog.uni.size,w,h); gl.uniform1i(prog.uni.data,0); gl.uniform1i(prog.uni.runs,1);
  gl.bindBuffer(gl.ARRAY_BUFFER,prog.vb); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,prog.ib); [[3,0],[3,3],[4,6],[3,10]].forEach(([n,f],i)=>{ gl.enableVertexAttribArray(prog.at[i]); gl.vertexAttribPointer(prog.at[i],n,gl.FLOAT,false,52,f*4); });
  gl.bindBuffer(gl.ARRAY_BUFFER,prog.hb); gl.enableVertexAttribArray(prog.at[4]); gl.vertexAttribPointer(prog.at[4],3,gl.FLOAT,false,0,0);
  gl.drawElements(gl.TRIANGLES,REAL.count,gl.UNSIGNED_INT,0); }
)JS"
R"JS(// ---- the little windows ----
const realNumber=v=>!isFinite(v)?'-':Math.abs(v)>=1e5||v&&Math.abs(v)<1e-3?v.toExponential(2):String(+v.toPrecision(4));
function realPaint(w,s){ const c=w.canvas, W=c.width, H=c.height, g=c.getContext('2d'), n=s.rows*s.cols; g.fillStyle='#0b0b10'; g.fillRect(0,0,W,H);
  if(s.rows>2||s.ch>1){ const k=document.createElement('canvas'); k.width=s.cols; k.height=s.rows; const q=k.getContext('2d'), d=q.createImageData(s.cols,s.rows), top=s.plain?1:255/s.peak;
    for(let i=0;i<n;i++){ const x=s.ch>=3?[0,1,2].map(j=>Math.max(0,s.v[i*s.ch+j]*top)):realShade(s.v[i*s.ch]/s.peak,!s.plain&&s.lo<0); d.data.set([x[0],x[1],x[2],255],i*4); }
    q.putImageData(d,0,0); g.imageSmoothingEnabled=s.ch===3&&s.rows>24; const z=Math.min(W/s.allCols,H/s.allRows)||1, a=Math.max(8,s.allCols*z), b=Math.max(8,s.allRows*z); g.drawImage(k,(W-a)/2,(H-b)/2,a,b); return; }
  if(!s.wave){ const top=s.peak, zero=!s.plain&&s.lo<0?H/2:H-3; for(let i=0;i<n;i++){ const x=s.v[i]/top, y=x*(zero-4); g.fillStyle='rgb('+realShade(x,s.lo<0).map(Math.round)+')'; g.fillRect(i*W/n+.5,Math.min(zero,zero-y),Math.max(1,W/n-1.5),Math.max(1.5,Math.abs(y))); } return; }
  g.strokeStyle='#2a2a34'; g.beginPath(); g.moveTo(0,H/2); g.lineTo(W,H/2); g.stroke();
  for(let r=s.rows-1;r>=0;r--){ g.strokeStyle=r?'#ffb054':'#58e2d6'; g.lineWidth=2; g.beginPath(); for(let i=0;i<s.cols;i++){ const y=H/2-s.v[r*s.cols+i]/s.peak*(H/2-6); i?g.lineTo(i*W/(s.cols-1),y):g.moveTo(0,y); } g.stroke(); } }
const realTitle=e=>e.a.name.split('/').pop()+' \u2192 '+e.b.name.split('/').pop();
function realWindow(p,e){ if(!realOf(p,e)||REAL.panels.some(w=>w.key===e.key)) return; const box=document.createElement('div'), at=REAL.panels.length;
  box.className='real-window'; box.style.cssText='position:fixed;right:'+(12+(at%2)*276)+'px;bottom:'+(12+Math.floor(at/2)*188)+'px;width:264px;background:#17171d;border:1px solid #3c3c48;border-radius:6px;font:11px system-ui;color:#ddd;z-index:5;box-shadow:0 4px 18px rgba(0,0,0,.5)';
  const head=document.createElement('div'), name=document.createElement('span'), shut=document.createElement('button'), canvas=document.createElement('canvas'), foot=document.createElement('div');
  head.style.cssText='display:flex;gap:6px;align-items:center;padding:5px 6px 5px 9px;cursor:move;touch-action:none'; name.style.cssText='flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-weight:600'; name.textContent=name.title=realTitle(e);
  shut.textContent='\u00d7'; shut.title='Close this window'; shut.style.cssText='background:none;border:0;color:#bbb;font-size:16px;cursor:pointer;line-height:1;padding:2px 6px'; canvas.width=528; canvas.height=220; canvas.style.cssText='display:block;width:100%;height:110px'; foot.style.cssText='padding:5px 9px;color:#aaa;min-height:28px';
  head.append(name,shut); box.append(head,canvas,foot); document.body.append(box); const w={key:e.key,box,name,canvas,foot,shown:null}; shut.onclick=()=>{ box.remove(); REAL.panels=REAL.panels.filter(x=>x!==w); };
  let drag=null; head.onpointerdown=v=>{ if(v.target===shut) return; const r=box.getBoundingClientRect(); drag=[v.clientX-r.left,v.clientY-r.top]; head.setPointerCapture(v.pointerId); }; head.onpointerup=()=>drag=null;
  head.onpointermove=v=>{ if(drag){ box.style.left=Math.max(0,Math.min(innerWidth-60,v.clientX-drag[0]))+'px'; box.style.top=Math.max(0,Math.min(innerHeight-40,v.clientY-drag[1]))+'px'; box.style.right=box.style.bottom='auto'; } };
  REAL.panels.push(w); if(REAL.panels.length>6){ REAL.panels[0].box.remove(); REAL.panels.shift(); } realWindows(p); }
function realWindows(p){ if(!p) return; REAL.panels.forEach(w=>{ const e=pathsOf(p)&&p.pathBy[w.key], s=e&&realOf(p,e); if(!s||s===w.shown) return; w.shown=s; realPaint(w,s);
  w.foot.textContent=(s.plain&&!s.dtype?s.allCols+' bytes a packet':(s.allRows>1||s.ch>1?s.allRows+' \u00d7 ':'')+s.allCols+(s.ch>1?' \u00d7 '+s.ch:'')+' '+(REAL_KIND[s.dtype]||'')+(s.cols<s.allCols||s.rows<s.allRows?(s.wave?', its first '+s.cols:', '+s.rows+' \u00d7 '+s.cols+' of it'):''))+'   '+(s.plain?'':realNumber(s.lo)+' to '+realNumber(s.hi))+(s.lost?'   '+s.lost+' not finite':'')+(s.wave&&s.rows>1?'   blue in phase, amber quadrature':''); }); }
// A feed with a picture in it shows it without being asked, once; closed, it stays closed until real data is turned on again. Of several
// pictures it is the one that moves: what the feed's screen gets now, a player's eyes or, while nobody plays, a creature's.
function realPictures(p){ if(!p||!pathsOf(p)) return; REAL.shownFor=REAL.shownFor||new Map(); const id=p.label, shown=Object.values(p.pathBy||{}).filter(e=>{ const s=realOf(p,e); return s&&s.ch===3&&s.rows>24; }).sort((a,b)=>b.pps-a.pps), e=shown[0]; if(!e) return;
  let w=REAL.shownFor.get(id); if(w){ const now=p.pathBy[w.key]; if(REAL.panels.includes(w)&&e.key!==w.key&&e.pps>0&&!(now&&now.pps>0)){ w.key=e.key; w.shown=null; w.name.textContent=w.name.title=realTitle(e); } return; }
  realWindow(p,e); w=REAL.panels.find(w=>w.key===e.key); if(!w) return; REAL.shownFor.set(id,w); const s=realOf(p,e), wide=Math.min(innerWidth-24,480);
  w.box.style.width=wide+'px'; w.canvas.width=Math.max(480,s.cols); w.canvas.height=Math.round(w.canvas.width*s.allRows/s.allCols); w.canvas.style.height=Math.round(wide*s.allRows/s.allCols)+'px'; w.shown=null; }
// ---- on and off ----
function realTold(text,bad){ REAL.note=text; const n=document.getElementById('real-note'); if(n){ n.textContent=text; n.style.color=bad?'#ff9a8a':'#aaa'; } }
async function realTurn(){ if(!REAL.on) return; let wait=250; try{ if(document.hidden) wait=1000; else { const r=await fetch(realURL+'?columns=256&have='+REAL.version,{cache:'no-store',credentials:'same-origin'});
      if(r.status===401||r.status===403){ realSwitch(false); return realTold(r.status===401?'Sign in to SpeakToMe first, then turn this on here.':'Your account has no right to see Nodus data.',true); }
      if(r.status===200){ const all=await r.json(); REAL.version=r.headers.get('X-Graph-Version')||String(Date.now()); let n=0; REAL.cut=0; all.feeds.forEach(f=>{ const kept_=REAL.feeds.get(f.name)||new Map(); f.samples.forEach(s=>{ const key=s[0]+'.'+s[1], now=realSample(s), was=kept_.get(key); now.strip=realJoin(was&&was.strip,now); kept_.set(key,now); }); REAL.feeds.set(f.name,kept_); n+=kept_.size; REAL.cut+=f.left_out; });
        if(kept.light&&REAL.lit!==n){ REAL.lit=n; kept.light(); } realPictures(kept.page); realWindows(kept.page); realTold('Real packets on '+n+' cables. Click a cable for its window.'+(REAL.cut?' '+REAL.cut+' did not fit.':'')); }
      else if(r.status!==204&&r.status!==202) throw new Error(r.status); REAL.missed=0; } }catch(e){ REAL.missed=(REAL.missed||0)+1; if(REAL.missed>2){ realTold('No data just now.',true); wait=2000; } }
  if(REAL.on) REAL.timer=setTimeout(realTurn,wait); }
function realSwitch(on){ REAL.on=on; REAL.shownFor=null; clearTimeout(REAL.timer); REAL.feeds.clear(); REAL.version=''; REAL.lit=0; REAL.shape=null; REAL.texture=null; const b=document.getElementById('real-switch'); if(b){ b.textContent=on?'Turn real data off':'Real data\u2026'; b.style.background=on?'#6b2a22':''; b.style.color=on?'#fff':''; } const lines=document.getElementById('real-lines'); if(lines) lines.style.display=on?'':'none';
  if(!on){ REAL.panels.forEach(w=>w.box.remove()); REAL.panels=[]; realTold(''); if(kept.light) kept.light(); } else { realTold('Asking for packets\u2026'); realTurn(); } }
if(typeof LIVE!=='undefined'){ const hold=document.getElementById('hold')||[...document.querySelectorAll('button')].find(b=>/reading as A/.test(b.textContent)), b=document.createElement('button'), note=document.createElement('span'), ask=document.createElement('dialog');
  b.id='real-switch'; b.type='button'; b.textContent='Real data\u2026'; if(hold) b.style.cssText=hold.style.cssText; b.style.marginLeft='8px'; note.id='real-note'; note.style.cssText='margin-left:8px;font-size:12px;color:#aaa';
  ask.style.cssText='background:#1b1b21;color:#eee;border:2px solid #e0523c;border-radius:8px;max-width:440px;padding:18px 20px;font:14px/1.45 system-ui';
  ask.innerHTML='<div style="font-size:19px;font-weight:700;color:#ff8a72;margin-bottom:8px">\u26a0 This slows the system down</div><p style="margin:0 0 10px">Real data copies packets out of the running graph, several times a second, for as long as this page shows them. Everything the graph does gets slower while it is on, for everybody.</p><p style="margin:0 0 14px">Cables then show what they carry: signals as their waveform, other packets as a ribbon of their values. It works for signed-in people with Nodus access and changes no settings.</p><form method="dialog" style="display:flex;gap:8px;justify-content:flex-end"><button value="no" style="padding:6px 12px">Leave it off</button><button value="yes" style="padding:6px 12px;background:#b23a26;color:#fff;border:0;border-radius:4px">Turn it on</button></form>';
  const lines=document.createElement('button'), say=()=>{ lines.textContent=REAL.scroll?'Lines: scrolling':'Lines: packets'; lines.setAttribute('aria-pressed',REAL.scroll); }; lines.id='real-lines'; lines.type='button'; lines.style.cssText=b.style.cssText; lines.style.display='none'; say();
  lines.title='Scrolling joins what a cable carries into one moving line. Packets shows each sampled packet whole.'; lines.onclick=()=>{ REAL.scroll=!REAL.scroll; realKeeps(REAL.scroll); REAL.feeds.forEach(f=>f.forEach(s=>s.strip=realJoin(null,s))); REAL.texture=null; say(); };
  ask.addEventListener('close',()=>{ if(ask.returnValue==='yes') realSwitch(true); }); b.onclick=()=>REAL.on?realSwitch(false):(ask.returnValue='',ask.showModal()); document.body.append(ask);
  if(hold&&hold.parentNode){ hold.after(b); b.after(lines); lines.after(note); } else { document.body.prepend(b,lines,note); } }

// ---- what is on the page, for an instance that rests until it is watched; and an address that opens one feed ----
if(typeof LIVE!=='undefined'&&typeof feeds!=='undefined'){ const asked=(()=>{ try{ return decodeURIComponent(location.hash.slice(1)); }catch(_){ return ''; } })(); let told='', opened=!asked, offered=!asked;
  const sayLook=()=>{ if(document.hidden) return; const ids=new Set(!feeds.size&&asked?['peer:'+JSON.stringify(['',asked])]:selV.value==='a'||selV.value==='edgesa'||selV.value==='edgeworka'?[selA.value]:selV.value==='b'||selV.value==='edges'||selV.value==='edgework'?[selB.value]:[selA.value,selB.value]);
    told=[...ids].join(); ids.forEach(id=>{ let look=id==='home'?'here':id==='live'?'all':''; if(id.startsWith('peer:')) look='feed:'+JSON.parse(id.slice(5)).pop(); if(look) fetch(LIVE+'?look='+encodeURIComponent(look),{cache:'no-store'}).catch(()=>{}); }); };
  const open_=()=>{ const id=[...feeds].find(([k,f])=>k.startsWith('peer:')&&f.title.toLowerCase()===asked.toLowerCase()); if(!id) return; opened=true; selA.value=selB.value=id[0]; if(selV.value==='edgesa') selV.value='edgeworka'; selA.dispatchEvent(new Event('change')); };   // one feed by itself opens in the work gradient's colours, which hold still
  setInterval(()=>{ if(!opened) open_(); if(opened&&!offered&&!document.querySelector('dialog[open]')){ offered=true; if(!REAL.on) document.getElementById('real-switch').click(); }
    const now=[selV.value,selA.value,selB.value].join(); if(now!==sayLook.now){ sayLook.now=now; sayLook(); } },500); setInterval(sayLook,4000); sayLook(); document.addEventListener('visibilitychange',sayLook);
  addEventListener('hashchange',()=>location.reload()); }
)JS";
}  // namespace house_load
