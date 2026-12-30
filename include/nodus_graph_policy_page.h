#pragma once
// The live graph page's administrator controls (graph_page.cpp): how an instance on the page fuses and encapsidates itself
// (instance_policy.h). The button is there only for somebody Meowdoku has signed in as an administrator, and Meowdoku asks that
// again of every order (POST /api/nodus/graph-policy); the row that serves this page takes no order at all. An order for a
// linked instance is left with the one that looks at it, and its answer is asked for until it is there.
namespace house_load {
inline constexpr char graph_policy_page[] = R"JS(
if(typeof LIVE!=='undefined') (async()=>{
  let me=null; try{ const r=await fetch('/api/whoami',{cache:'no-store',signal:AbortSignal.timeout(5000)}); if(r.ok) me=await r.json(); }catch(_){}
  const may=me&&me.signed_in&&(me.capabilities||[]).includes('account_manage'); if(!may) return;
  const make=(tag,css,into,text)=>{ const e=document.createElement(tag); if(css) e.style.cssText=css; if(text!==undefined) e.textContent=text; if(into) into.append(e); return e; };
  const LOOK='background:#26262c;color:#eee;border:1px solid #666;border-radius:4px;font:13px system-ui;padding:5px 9px';
  const open=make('button',LOOK,null,'Fusing and encapsidation'); open.id='policy'; document.getElementById('bar').insertBefore(open,document.getElementById('legend'));
  const box=make('div','position:fixed;right:8px;bottom:8px;z-index:10;width:min(440px,calc(100vw - 16px));box-sizing:border-box;max-height:72vh;overflow:auto;background:#1b1b20;color:#ddd;border:1px solid #555;border-radius:8px;padding:10px 12px;font:13px system-ui;box-shadow:0 4px 24px #000a',document.body);
  box.hidden=true; box.id='policy-panel';
  const top=make('div','display:flex;gap:8px;align-items:center;margin-bottom:8px',box), which=make('select',LOOK+';flex:1;min-width:0',top), again=make('button',LOOK,top,'Look again'), shut=make('button',LOOK,top,'Close');
  which.title='The instance these controls are for'; const note=make('div','color:#aaa;min-height:1.4em;margin-bottom:6px',box), body=make('div','',box); note.setAttribute('role','status');
  // The instances on the page, each by the way to it from the one that serves the page: none, its name, or the name of the one between.
  const ways=()=>{ const p=feeds.get('live')?.page||feeds.get('live')?.reading, out=[['This instance (the one that serves this page)',[]]]; for(const o of p&&p.peers||[]) out.push([o.name+(o.via?' (through '+o.via+')':''),o.via?[o.via,o.name]:[o.name]]); return out; };
  let told='';
  const fill=()=>{ const all=ways(), say=JSON.stringify(all); if(say===told) return; told=say; const was=which.value; which.replaceChildren(...all.map(([t,w])=>new Option(t,JSON.stringify(w)))); if([...which.options].some(o=>o.value===was)) which.value=was; };
  const post=async order=>{ const r=await fetch('/api/nodus/graph-policy',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({order}),signal:AbortSignal.timeout(20000)}), d=await r.json().catch(()=>({})); if(!r.ok) throw Error(d.error||'refused ('+r.status+')'); return d; };
  const rest=ms=>new Promise(f=>setTimeout(f,ms));
  // {done, said} of an order for the instance at the end of `way`.
  const ask=async(way,order)=>{ if(!way.length) return post(order); const last=way[way.length-1], before=way.slice(0,-1), left=await ask(before,'at '+last+'\n'+order); if(!left.done) return left;
    const n=(/^asked (\d+)/.exec(left.said)||[])[1]; if(!n) return {done:false,said:left.said};
    for(let i=0;i<60;++i){ await rest(300); const now=await ask(before,'at '+last+'\nanswer '+n); if(!now.done) return now; const m=/(?:^|\n)answered (\d+) ([01])\n?([^]*)$/.exec(now.said); if(m&&m[1]===n) return {done:m[2]==='1',said:m[3]}; }
    return {done:false,said:'it has not answered yet'}; };
  const read=said=>{ const s={fusing:'none',able:false,now:'',numbers:[],fused:[],capsules:[],could:[],periods:[]}; for(const l of said.split('\n')){ const w=l.split(' ');
      if(w[0]==='fusing') s.fusing=w[1]; else if(w[0]==='able') s.able=w[1]==='1'; else if(w[0]==='now') s.now=l.slice(4); else if(w[0]==='number') s.numbers.push([w[1],+w[2]]);
      else if(w[0]==='fused') s.fused.push({at:w[1]+' '+w[2],tables:+w[3],name:w.slice(4).join(' ')});
      else if(w[0]==='periods') s.periods=[+w[1],+w[2],+w[3]]; else if(w[0]==='could') s.could.push({at:w[1]+' '+w[2],name:w.slice(3).join(' ')});
      else if(w[0]==='made'){ const c=s.capsules.find(c=>c.at===w[1]+' '+w[2]); if(c){ c.made=true; c.says=w.slice(3).join(' '); } }
      else if(w[0]==='capsule') s.capsules.push({at:w[1]+' '+w[2],state:w[3],awake:w[4]==='awake',ms:[+w[5],+w[6],+w[7]],name:w.slice(8).join(' ')}); } return s; };
  const NUMBERS={quiet:'Seconds unchanged before it plans',look:'Seconds a timing takes at least',patience:'Seconds a timing takes at most',rest:'Seconds averaged at rest',shift:'Percent the average must move to try again',gain:'Percent a group must promise',slack:'Percent slower one may be and stay',least:'Fewest tables worth one row',own:'Try one row off the tick (0 or 1)',faster:'Percent faster ticks must come for that'};
  const STATE={dormant:'asleep',waking:'waking',running:'awake',failed:'failed'};
  let turn=0;
  const head=text=>make('div','font-weight:600;margin:10px 0 4px;color:#fff',body,text), row=()=>make('div','display:flex;gap:6px;align-items:center;flex-wrap:wrap;margin:4px 0',body);
  const act=(into,text,order,sure)=>{ const b=make('button',LOOK,into,text); b.onclick=()=>{ if(sure&&!confirm(sure)) return; tell(order); }; return b; };
  const count=(into,value,least)=>{ const i=make('input',LOOK+';width:86px',into); i.type='number'; i.min=least; i.value=value; return i; };
  const draw=s=>{ body.replaceChildren(); let r;
    if(which.value!=='[]'){ const name=which.selectedOptions[0].text; r=row(); make('span','flex:1;color:#aaa',r,'Running'); act(r,'Stop it','stop','Stop '+name+'? The program ends and stays off until somebody starts it again.').style.color='#ff8a8a'; }
    head('Fusing');
    r=row(); make('span','flex:1;min-width:140px',r,s.fusing==='on'?'On: '+(s.now||'at work'):s.fusing==='off'?'Off. What is fused stays fused.':'This graph has never fused itself.');
    if(s.fusing==='on') act(r,'Switch off','fusing off'); else { const b=act(r,'Switch on','fusing on'); b.disabled=!s.able; if(b.disabled) b.style.opacity=.4; }
    if(!s.able) make('div','color:#aaa',body,'It was started without a Nodus checkout to compile with, so it cannot fuse itself.');
    r=row(); make('span','flex:1;min-width:140px',r,s.fused.length?s.fused.length+' fused rows, made of '+s.fused.reduce((a,f)=>a+f.tables,0)+' tables':'Nothing is fused.');
    if(s.fused.length) act(r,'Take all apart','fusing apart','Take every fused row apart? The tables run as they were made'+(s.fusing==='on'?', until it fuses them again.':'.'));
    if(s.fused.length){ const d=make('details','',body); make('summary','cursor:pointer;color:#aaa',d,'Each fused row'); s.fused.forEach(f=>{ const l=make('div','display:flex;gap:6px;align-items:center;margin:3px 0',d); make('span','flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap',l,f.name+' ('+f.tables+' tables)').title=f.name; if(s.could.some(c=>c.at===f.at)) act(l,'Encapsidate','capsules on at '+f.at); act(l,'Take apart','fusing apart '+f.at); }); }
    if(s.numbers.length&&s.able){ const d=make('details','',body), fields=[]; make('summary','cursor:pointer;color:#aaa',d,'How it decides'); s.numbers.forEach(([name,value])=>{ const l=make('label','display:flex;gap:6px;align-items:center;margin:3px 0',d); make('span','flex:1',l,NUMBERS[name]||name); fields.push([name,value,count(l,value,0)]); });
      make('button',LOOK,d,'Use these').onclick=()=>{ const lines=fields.filter(([,v,i])=>i.value!==''&&+i.value!==v).map(([n,,i])=>'fusing set '+n+' '+Math.round(+i.value)); if(lines.length) tell(lines.join('\n')); else note.textContent='Nothing is different.'; }; }
    head('Encapsidation'); make('div','color:#aaa;margin-bottom:4px',body,'A fused network or a table of one row runs as a program of its own: less often as traffic drops, not at all when idle, again when input comes.');
    const LIMITS={fast:['Busy: a run at most every','ms while input comes'],slow:['Quiet: a run at least every','ms while nothing comes'],idle:['Asleep after','ms without input or output']};
    const periods=(into,ms,at)=>{ const f=['fast','slow','idle'].map((n,k)=>{ const l=make('label','display:flex;gap:6px;align-items:center;color:#aaa;margin:3px 0',into); make('span','flex:1',l,LIMITS[n][0]); const i=count(l,ms[k],1); make('span','flex:1',l,LIMITS[n][1]); return [n,ms[k],i]; });
      make('button',LOOK,into,'Set').onclick=()=>{ const v=f.map(([,,e])=>Math.round(+e.value)); if(!v.every(x=>x>0)||v[0]>v[1]||v[1]>v[2]){ note.textContent='They must rise: busy, quiet, asleep.'; return; } const lines=f.filter(([,was,],k)=>v[k]!==was).map(([n])=>'capsules set '+n+' '+v[['fast','slow','idle'].indexOf(n)]+at); if(lines.length) tell(lines.join('\n')); else note.textContent='Nothing is different.'; }; };
    if(s.periods.length){ const d=make('details','margin:4px 0',body); d.open=!s.capsules.length; make('summary','cursor:pointer;color:#aaa',d,'Periods for every one here, and the next ones'); periods(d,s.periods,''); }
    if(s.could.length){ r=row(); const pick=make('select',LOOK+';flex:1;min-width:0',r); pick.title='A table that can be encapsidated'; pick.append(...s.could.map(c=>new Option(c.name+(s.fused.some(f=>f.at===c.at)?' (fused)':''),c.at))); make('button',LOOK,r,'Encapsidate').onclick=()=>tell('capsules on at '+pick.value);
      if(s.fused.some(f=>s.could.some(c=>c.at===f.at))) act(row(),'Encapsidate every fused row','capsules on'); }
    if(!s.capsules.length){ make('div','color:#aaa',body,s.could.length?'Nothing is encapsidated yet.':'Nothing here can be encapsidated. A table of several rows is fused first.'); return; }
    if(s.capsules.length>1){ r=row(); make('span','flex:1',r,'All '+s.capsules.length); act(r,'Sleep when idle','capsules auto'); act(r,'Keep awake','capsules awake'); act(r,'Sleep now','capsules rest'); if(s.capsules.some(c=>c.made)) act(r,'Undo all','capsules off'); }
    s.capsules.forEach(c=>{ const d=make('div','border-top:1px solid #333;padding:6px 0',body), at=' at '+c.at; make('div','',d,c.name+': '+(STATE[c.state]||c.state)+(c.awake?', kept awake':', sleeps when idle')).style.color=c.state==='failed'?'#ff8a8a':'#ddd';
      const b=make('div','display:flex;gap:6px;flex-wrap:wrap;margin:4px 0',d); if(c.state==='failed') act(b,'Start again','capsules again'+at); act(b,c.awake?'Sleep when idle':'Keep awake',(c.awake?'capsules auto':'capsules awake')+at); if(c.state!=='dormant') act(b,'Sleep now','capsules rest'+at); if(c.made) act(b,'Undo','capsules off'+at); if(c.says) make('div','color:#aaa;font-size:12px',d,c.says);
      periods(d,c.ms,at); }); };
  const tell=async order=>{ const mine=++turn, way=JSON.parse(which.value||'[]'), asks=order==='say'; note.textContent=asks?'Asking it...':'Telling it...'; body.style.opacity=.5; body.style.pointerEvents='none';
    let got; try{ got=await ask(way,order); }catch(e){ got={done:false,said:e.message}; } if(mine!==turn) return; body.style.opacity=1; body.style.pointerEvents='';
    if(!got.done){ note.textContent='Not done: '+got.said; if(asks) body.replaceChildren(); return; }
    if(order==='stop'){ note.textContent='It is stopping. It leaves this page in a few seconds.'; body.replaceChildren(); return; }
    note.textContent=asks?'':'Done.'; draw(read(got.said)); if(!asks&&/^capsules/.test(order)){ await rest(1500); if(mine===turn) tell('say'); } };
  open.onclick=()=>{ box.hidden=!box.hidden; if(box.hidden) return; fill(); const f=[selA.value,selB.value].find(k=>/^peer:/.test(k)); if(f){ const [via,name]=JSON.parse(f.slice(5)), w=JSON.stringify(via?[via,name]:[name]); if([...which.options].some(o=>o.value===w)) which.value=w; } tell('say'); };
  shut.onclick=()=>{ box.hidden=true; ++turn; }; again.onclick=()=>{ fill(); tell('say'); }; which.onfocus=fill; which.onchange=()=>tell('say');
})();
)JS";
} // namespace house_load
