// The house check's time-shaded graph dump (HOUSE_RUN_GRAPH=<file.html>): every canvas of the tree as nested boxes, a
// table's box sized by the wall time spent in it and in the canvases its rows hold, shaded by its own time, with its
// mode, runs and rows, its canvas's edges and the tree's wires. One self-contained page; nothing is fetched. The page
// keeps every run written to it, and any two can be shown side by side or one against the other.
#pragma once
#include "nodus_headless_abi.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace house_load {

inline std::string json_text(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += char(c);
    }
    return out + "\"";
}

struct GraphDump {
    std::map<NodusHeadlessGraph*, int> ids;
    std::string canvases;   // JSON objects, in id order

    std::string module_name(NodusHeadlessGraph* g, int32_t m) const {
        char id[256] = {};
        if (nodus_headless_module_identity(g, m, id, sizeof id) && id[0]) return id;
        return "#" + std::to_string(m);
    }
    int canvas(NodusHeadlessGraph* g) {
        const int id = int(ids.size());
        ids[g] = id;
        std::string tables;
        for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
            int32_t mode = -1;
            std::uint64_t runs = 0;
            double seconds = 0.0;
            nodus_headless_get_module_exec_mode(g, m, &mode);
            nodus_headless_get_module_timing(g, m, &runs, &seconds);
            std::string rows, kids;
            for (int32_t r = 0, count = nodus_headless_get_module_row_count(g, m); r < count; ++r) {
                GP_CanvasModuleRowInfo info{};
                char plugin[160] = {};
                nodus_headless_get_module_row(g, m, r, &info, plugin, sizeof plugin);
                rows += (rows.empty() ? "" : ",") + json_text(plugin[0] ? plugin : (info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "row"));
                if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g && !ids.count(nested))
                    kids += (kids.empty() ? "" : ",") + std::to_string(canvas(nested));
            }
            char numbers[160];
            std::snprintf(numbers, sizeof numbers, "\"mode\":%d,\"runs\":%llu,\"s\":%.6f", mode, (unsigned long long)runs, seconds);
            tables += (tables.empty() ? "" : ",") + std::string("{\"name\":") + json_text(module_name(g, m)) + "," + numbers +
                      ",\"rows\":[" + rows + "],\"kids\":[" + kids + "]}";
        }
        std::string edges;
        for (int32_t e = 0, count = nodus_headless_get_edge_count(g); e < count; ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
            edges += (edges.empty() ? "" : ",") + ("[" + std::to_string(d.a_module) + "," + std::to_string(d.b_module) + "]");
        }
        while (canvases_by_id.size() <= std::size_t(id)) canvases_by_id.emplace_back();
        canvases_by_id[std::size_t(id)] = "{\"id\":" + std::to_string(id) + ",\"tables\":[" + tables + "],\"edges\":[" + edges + "]}";
        return id;
    }
    std::vector<std::string> canvases_by_id;

    // The page keeps every run written to it: the pages already in the file stay (each a PAGES.push line between the
    // markers) and this run is added after them, labelled by HOUSE_RUN_LABEL or the time it was written.
    bool write(NodusHeadlessGraph* top, double run_seconds, const char* path) {
        canvas(top);
        std::string wires;
        for (int32_t w = 0, count = nodus_headless_wire_count(top); w < count; ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc) || !ids.count(from) || !ids.count(to)) continue;
            wires += (wires.empty() ? "" : ",") + ("[" + std::to_string(ids[from]) + "," + std::to_string(fm) + "," +
                                                     std::to_string(ids[to]) + "," + std::to_string(tm) + "]");
        }
        std::string list;
        for (const auto& c : canvases_by_id) list += (list.empty() ? "" : ",") + c;
        std::string label;
        if (const char* l = std::getenv("HOUSE_RUN_LABEL"); l && *l) label = l;
        else {
            const std::time_t now = std::time(nullptr);
            char stamp[64] = {};
            std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", std::localtime(&now));
            label = stamp;
        }
        char seconds[48];
        std::snprintf(seconds, sizeof seconds, "%.3f", run_seconds);
        const std::string page = "PAGES.push({\"label\":" + json_text(label) + ",\"run\":" + seconds + ",\"canvases\":[" + list +
                                 "],\"wires\":[" + wires + "]});\n";
        std::string kept;
        if (FILE* in = std::fopen(path, "rb")) {
            std::string old;
            char buffer[1 << 16];
            for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, in)) > 0;) old.append(buffer, n);
            std::fclose(in);
            const auto a = old.find(pages_begin), b = old.find(pages_end);
            if (a != std::string::npos && b != std::string::npos && b > a) kept = old.substr(a + std::strlen(pages_begin), b - a - std::strlen(pages_begin));
        }
        FILE* out = std::fopen(path, "wb");
        if (!out) return false;
        std::fputs(page_head, out);
        std::fputs(pages_begin, out);
        std::fputs(kept.c_str(), out);
        std::fputs(page.c_str(), out);
        std::fputs(pages_end, out);
        std::fputs(page_tail, out);
        std::fclose(out);
        return true;
    }

    static constexpr const char* pages_begin = "const PAGES=[];\n// pages begin\n";
    static constexpr const char* pages_end = "// pages end\n";

    static constexpr const char* page_head = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Nodus graph, time shaded</title>
<style>
body{margin:0;font:12px system-ui,sans-serif;background:#111;color:#ddd}
#bar{padding:6px 10px;background:#1b1b1b;border-bottom:1px solid #333;display:flex;gap:14px;align-items:center;flex-wrap:wrap}
#bar select{background:#222;color:#ddd;border:1px solid #444;font:12px system-ui}
#legend{color:#aaa}
#info{white-space:pre;font:12px ui-monospace,monospace;padding:6px 10px;background:#181818;border-bottom:1px solid #333;min-height:4.5em}
#maps{display:flex}
svg{display:block}
.t{stroke:#000;stroke-width:.6}.free{stroke:#fff;stroke-dasharray:4 2;stroke-width:1.4}
text{pointer-events:none;fill:#000;font-size:10px}
.cap{fill:#ddd;font-size:12px}
.link{stroke:#0ff;stroke-width:1.2;fill:none;opacity:.8}.wire{stroke:#f0f}
</style></head><body>
<div id="bar">
 <label>A <select id="a"></select></label>
 <label>B <select id="b"></select></label>
 <label>View <select id="view"><option value="a">A</option><option value="ab">A beside B</option><option value="diff">B against A</option></select></label>
 <span id="legend"></span>
</div>
<div id="info">Hover a table.</div><div id="maps"></div>
<script>
)HTML";

    static constexpr const char* page_tail = R"HTML(
const NS='http://www.w3.org/2000/svg', MODE={'-1':'inherit (Pooled)',0:'Sequential',1:'Pooled',2:'Slip',3:'Free'};
// Each page: its tables flattened, keyed by name (a repeated name gets #2, #3 ...) so pages can be matched.
PAGES.forEach(p=>{ p.all=[]; p.byKey={}; const seen={};
  p.canvases.forEach(c=>c.tables.forEach((t,i)=>{ t.canvas=c.id; t.index=i; seen[t.name]=(seen[t.name]||0)+1;
    t.key=seen[t.name]>1?t.name+' #'+seen[t.name]:t.name; p.all.push(t); p.byKey[t.key]=t; }));
  p.total=p.all.reduce((a,t)=>a+t.s,0)||1; });
const selA=document.getElementById('a'), selB=document.getElementById('b'), selV=document.getElementById('view');
PAGES.forEach((p,i)=>{ const text=(i+1)+'. '+p.label+' ('+p.run.toFixed(1)+' s)';
  selA.add(new Option(text,i)); selB.add(new Option(text,i)); });
selA.value=Math.max(0,PAGES.length-2); selB.value=PAGES.length-1;
if(PAGES.length>1) selV.value='diff';
function ramp(x,stops){ x=Math.max(0,Math.min(1,x));
  for(let i=1;i<stops.length;i++) if(x<=stops[i][0]){const [a,ca]=stops[i-1],[b,cb]=stops[i],f=(x-a)/(b-a||1);
    return 'rgb('+ca.map((v,k)=>Math.round(v+(cb[k]-v)*f)).join(',')+')';}
  return 'rgb('+stops[stops.length-1][1].join(',')+')'; }
const HEAT=[[0,[40,60,140]],[.4,[40,160,160]],[.65,[230,220,60]],[.85,[240,130,30]],[1,[220,30,30]]];
const SPLIT=[[0,[40,110,230]],[.5,[70,70,70]],[1,[230,50,40]]];
function share(t,p){ return t.s/p.run; }
function heat(t,p){ const s=share(t,p); return s<=0?'#2a2a2a':ramp((Math.log10(s)+5)/5,HEAT); }
// B against A: each table of B coloured by how its share of one core changed; blue less, red more, grey the same
// (a factor of 10 either way is the end of the scale); violet: a table only B has.
function change(t,p,other){ const o=other.byKey[t.key]; if(!o) return 'rgb(170,80,220)';
  const a=share(o,other)+1e-7, b=share(t,p)+1e-7; return ramp(.5+Math.log10(b/a)/2,SPLIT); }
function render(p,w,h,colour,caption,peer){
  const svg=document.createElementNS(NS,'svg'); svg.setAttribute('width',w); svg.setAttribute('height',h);
  const floor=p.total*0.0004, boxes=new Map();
  const weight=t=>{ if(t.w!==undefined) return t.w; let x=Math.max(t.s,floor); t.kids.forEach(k=>p.canvases[k].tables.forEach(c=>x+=weight(c))); return t.w=x; };
  p.all.forEach(t=>{ delete t.w; }); p.all.forEach(weight);
  const top=caption?16:0;
  if(caption){ const c=document.createElementNS(NS,'text'); c.setAttribute('x',4); c.setAttribute('y',12); c.setAttribute('class','cap'); c.textContent=caption; svg.appendChild(c); }
  const layer=document.createElementNS(NS,'g');
  function lay(row,x,y,w,h,scale,place){ const s=row.reduce((a,t)=>a+t.w*scale,0);
    if(w>=h){ const cw=s/h; let cy=y; row.forEach(t=>{const ch=t.w*scale/cw; place(t,x,cy,cw,ch); cy+=ch;}); return [x+cw,y,w-cw,h]; }
    const ch=s/w; let cx=x; row.forEach(t=>{const c=t.w*scale/ch; place(t,cx,y,c,ch); cx+=c;}); return [x,y+ch,w,h-ch]; }
  function squarify(items,x,y,w,h,place){
    items=items.slice().sort((a,b)=>b.w-a.w); const sum=items.reduce((a,t)=>a+t.w,0); if(!sum||w<=0||h<=0) return;
    const scale=w*h/sum; let row=[], rest=items;
    const worst=(r,side)=>{ const s=r.reduce((a,t)=>a+t.w*scale,0); let m=0; r.forEach(t=>{const a=t.w*scale; m=Math.max(m,side*side*a/(s*s),s*s/(side*side*a));}); return m; };
    while(rest.length){ const side=Math.min(w,h), next=rest[0];
      if(!row.length||worst(row.concat([next]),side)<=worst(row,side)){ row.push(next); rest=rest.slice(1); continue; }
      [x,y,w,h]=lay(row,x,y,w,h,scale,place); row=[]; }
    if(row.length) lay(row,x,y,w,h,scale,place); }
  function draw(t,x,y,w,h){ boxes.set(t,[x,y,w,h]);
    const r=document.createElementNS(NS,'rect'); r.setAttribute('x',x);r.setAttribute('y',y);r.setAttribute('width',Math.max(0,w));r.setAttribute('height',Math.max(0,h));
    r.setAttribute('fill',colour(t)); r.setAttribute('class',t.mode===3?'t free':'t'); r.onmouseenter=()=>focus(t); svg.appendChild(r);
    if(w>60&&h>12){ const tx=document.createElementNS(NS,'text'); tx.setAttribute('x',x+2); tx.setAttribute('y',y+10);
      tx.textContent=t.name.split('/').pop().slice(0,Math.floor(w/6)); svg.appendChild(tx); }
    if(t.kids.length&&w>8&&h>8){ const pad=Math.min(3,w/8,h/8), head=(w>60&&h>24)?12:pad, inner=[];
      t.kids.forEach(k=>p.canvases[k].tables.forEach(c=>inner.push(c)));
      squarify(inner,x+pad,y+head,w-2*pad,h-head-pad,draw); } }
  squarify(p.canvases[0].tables,0,top,w,h-top,draw);
  svg.appendChild(layer);
  const centre=t=>{ const b=boxes.get(t); return b?[b[0]+b[2]/2,b[1]+b[3]/2]:null; };
  function describe(t,q,tag){ if(!t) return tag+': not in this page';
    return tag+': mode '+MODE[t.mode]+'   runs '+t.runs+'   '+t.s.toFixed(4)+' s ('+(100*share(t,q)).toFixed(3)+'% of one core)   '+
      (t.runs?(1e6*t.s/t.runs).toFixed(1)+' us/run':''); }
  function focus(t){ while(layer.firstChild) layer.removeChild(layer.firstChild);
    let text=t.name+'\n'+describe(t,p,caption?caption.split(' ')[0]:'this');
    if(peer) text+='\n'+describe(peer.byKey[t.key],peer,'other');
    document.getElementById('info').textContent=text+'\nrows: '+t.rows.join(' | ');
    const c=p.canvases[t.canvas], here=centre(t); if(!here) return;
    const line=(other,cls)=>{ const q=centre(other); if(!q) return; const l=document.createElementNS(NS,'line');
      l.setAttribute('x1',here[0]);l.setAttribute('y1',here[1]);l.setAttribute('x2',q[0]);l.setAttribute('y2',q[1]);l.setAttribute('class',cls); layer.appendChild(l); };
    c.edges.forEach(([a,b])=>{ if(a===t.index&&c.tables[b]) line(c.tables[b],'link'); if(b===t.index&&c.tables[a]) line(c.tables[a],'link'); });
    p.wires.forEach(([fc,fm,tc,tm])=>{ if(fc===t.canvas&&fm===t.index) line(p.canvases[tc].tables[tm],'link wire');
      if(tc===t.canvas&&tm===t.index) line(p.canvases[fc].tables[fm],'link wire'); }); }
  return svg; }
function summary(p){ return p.all.length+' tables, '+p.canvases.length+' canvases, '+p.all.filter(t=>t.mode===3).length+' Free, '+
  p.total.toFixed(2)+' s of table time in '+p.run.toFixed(1)+' s'; }
function show(){ const maps=document.getElementById('maps'); maps.innerHTML='';
  const A=PAGES[+selA.value], B=PAGES[+selB.value], v=selV.value, W=window.innerWidth, H=window.innerHeight-100;
  const legend=document.getElementById('legend');
  if(v==='a'){ maps.appendChild(render(A,W,H,t=>heat(t,A),'',null));
    legend.textContent='A: '+summary(A)+'. Area: time in the table and what it holds. Colour: its share of one core, 1e-5 (blue) to 1 (red). Dashed: Free.'; }
  else if(v==='ab'){ maps.appendChild(render(A,W/2-2,H,t=>heat(t,A),'A '+A.label,B)); maps.appendChild(render(B,W/2-2,H,t=>heat(t,B),'B '+B.label,A));
    legend.textContent='A: '+summary(A)+'.  B: '+summary(B)+'. Same colour scale both sides.'; }
  else { maps.appendChild(render(B,W,H,t=>change(t,B,A),'',A));
    const gone=A.all.filter(t=>!B.byKey[t.key]).length;
    legend.textContent='B laid out by its own time, coloured by its change from A: blue less, grey the same, red more (10x at the ends); violet only in B. '+gone+' of A\'s tables are not in B.'; } }
[selA,selB,selV].forEach(s=>s.onchange=show); window.onresize=show; show();
</script></body></html>
)HTML";
};

}  // namespace house_load
