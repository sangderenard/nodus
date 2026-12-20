// The house check's time-shaded graph dump (HOUSE_RUN_GRAPH=<file.html>): every canvas of the tree as nested boxes, a
// table's box sized by the wall time spent in it and in the canvases its rows hold, shaded by its own time, with its
// mode, runs and rows, its canvas's edges and the tree's wires. One self-contained page; nothing is fetched.
#pragma once
#include "nodus_headless_abi.h"
#include <cstdio>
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
        FILE* out = std::fopen(path, "wb");
        if (!out) return false;
        std::fputs(page_head, out);
        std::fprintf(out, "const RUN_SECONDS=%.3f;\nconst CANVASES=[%s];\nconst WIRES=[%s];\n", run_seconds, list.c_str(), wires.c_str());
        std::fputs(page_tail, out);
        std::fclose(out);
        return true;
    }

    static constexpr const char* page_head = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Nodus graph, time shaded</title>
<style>
body{margin:0;font:12px system-ui,sans-serif;background:#111;color:#ddd}
#bar{padding:6px 10px;background:#1b1b1b;border-bottom:1px solid #333}
#info{white-space:pre;font:12px ui-monospace,monospace;padding:6px 10px;background:#181818;border-bottom:1px solid #333;min-height:4.5em}
svg{display:block}
.t{stroke:#000;stroke-width:.6}.free{stroke:#fff;stroke-dasharray:4 2;stroke-width:1.4}
.c{fill:none;stroke:#666;stroke-width:.8}
text{pointer-events:none;fill:#000;font-size:10px}
.link{stroke:#0ff;stroke-width:1.2;fill:none;opacity:.8}.wire{stroke:#f0f}
</style></head><body>
<div id="bar"></div><div id="info">Hover a table.</div><svg id="map"></svg>
<script>
)HTML";

    static constexpr const char* page_tail = R"HTML(
const W=window.innerWidth, H=window.innerHeight-90, svg=document.getElementById('map');
svg.setAttribute('width',W); svg.setAttribute('height',H);
const NS='http://www.w3.org/2000/svg';
let all=[]; CANVASES.forEach(c=>c.tables.forEach((t,i)=>{t.canvas=c.id;t.index=i;all.push(t);}));
const total=all.reduce((a,t)=>a+t.s,0)||1, floor=total*0.0004;
function weight(t){ if(t.w!==undefined) return t.w; let w=Math.max(t.s,floor); t.kids.forEach(k=>CANVASES[k].tables.forEach(x=>w+=weight(x))); return t.w=w; }
all.forEach(weight);
function shade(t){ const share=t.s/RUN_SECONDS; if(share<=0) return '#2a2a2a';
  const x=Math.max(0,Math.min(1,(Math.log10(share)+5)/5));   // 1e-5 .. 1 of one core
  const stops=[[0,[40,60,140]],[.4,[40,160,160]],[.65,[230,220,60]],[.85,[240,130,30]],[1,[220,30,30]]];
  for(let i=1;i<stops.length;i++) if(x<=stops[i][0]){const [a,ca]=stops[i-1],[b,cb]=stops[i],f=(x-a)/(b-a);
    return 'rgb('+ca.map((v,k)=>Math.round(v+(cb[k]-v)*f)).join(',')+')';}
  return 'rgb(220,30,30)'; }
function squarify(items,x,y,w,h,place){
  items=items.slice().sort((a,b)=>b.w-a.w); const sum=items.reduce((a,t)=>a+t.w,0); if(!sum) return;
  const scale=w*h/sum; let row=[], rest=items;
  function worst(r,side){ const s=r.reduce((a,t)=>a+t.w*scale,0); let m=0; r.forEach(t=>{const a=t.w*scale; m=Math.max(m,side*side*a/(s*s),s*s/(side*side*a));}); return m; }
  while(rest.length){ const side=Math.min(w,h); const next=rest[0];
    if(!row.length || worst(row.concat([next]),side)<=worst(row,side)){ row.push(next); rest=rest.slice(1); continue; }
    [x,y,w,h]=lay(row,x,y,w,h,scale,place); row=[]; }
  if(row.length) lay(row,x,y,w,h,scale,place); }
function lay(row,x,y,w,h,scale,place){ const s=row.reduce((a,t)=>a+t.w*scale,0);
  if(w>=h){ const cw=s/h; let cy=y; row.forEach(t=>{const ch=t.w*scale/cw; place(t,x,cy,cw,ch); cy+=ch;}); return [x+cw,y,w-cw,h]; }
  const ch=s/w; let cx=x; row.forEach(t=>{const c=t.w*scale/ch; place(t,cx,y,c,ch); cx+=c;}); return [x,y+ch,w,h-ch]; }
function draw(t,x,y,w,h){ t.box=[x,y,w,h];
  const r=document.createElementNS(NS,'rect'); r.setAttribute('x',x);r.setAttribute('y',y);r.setAttribute('width',Math.max(0,w));r.setAttribute('height',Math.max(0,h));
  r.setAttribute('fill',shade(t)); r.setAttribute('class',t.mode===3?'t free':'t'); r.onmouseenter=()=>focus(t); svg.appendChild(r);
  if(w>60&&h>12){ const tx=document.createElementNS(NS,'text'); tx.setAttribute('x',x+2); tx.setAttribute('y',y+10);
    tx.textContent=t.name.split('/').pop().slice(0,Math.floor(w/6)); svg.appendChild(tx); }
  if(t.kids.length&&w>8&&h>8){ const pad=Math.min(3,w/8,h/8), top=(w>60&&h>24)?12:pad, inner=[];
    t.kids.forEach(k=>CANVASES[k].tables.forEach(x=>inner.push(x)));
    squarify(inner,x+pad,y+top,w-2*pad,h-top-pad,draw); } }
squarify(CANVASES[0].tables,0,0,W,H,draw);
const layer=document.createElementNS(NS,'g'); svg.appendChild(layer);
function centre(t){ const b=t.box; return b?[b[0]+b[2]/2,b[1]+b[3]/2]:null; }
function focus(t){ while(layer.firstChild) layer.removeChild(layer.firstChild);
  const share=(100*t.s/RUN_SECONDS).toFixed(3), mode={'-1':'inherit (Pooled)',0:'Sequential',1:'Pooled',2:'Slip',3:'Free'}[t.mode];
  document.getElementById('info').textContent=t.name+'\nmode '+mode+'   runs '+t.runs+'   '+t.s.toFixed(4)+' s ('+share+'% of one core)   '+
    (t.runs?(1e6*t.s/t.runs).toFixed(1)+' us/run':'')+'\nrows: '+t.rows.join(' | ');
  const c=CANVASES[t.canvas], here=centre(t); if(!here) return;
  const line=(other,cls)=>{ const p=centre(other); if(!p) return; const l=document.createElementNS(NS,'line');
    l.setAttribute('x1',here[0]);l.setAttribute('y1',here[1]);l.setAttribute('x2',p[0]);l.setAttribute('y2',p[1]);l.setAttribute('class',cls); layer.appendChild(l); };
  c.edges.forEach(([a,b])=>{ if(a===t.index&&c.tables[b]) line(c.tables[b],'link'); if(b===t.index&&c.tables[a]) line(c.tables[a],'link'); });
  WIRES.forEach(([fc,fm,tc,tm])=>{ if(fc===t.canvas&&fm===t.index) line(CANVASES[tc].tables[tm],'link wire');
    if(tc===t.canvas&&tm===t.index) line(CANVASES[fc].tables[fm],'link wire'); }); }
const free=all.filter(t=>t.mode===3).length;
document.getElementById('bar').textContent=all.length+' tables in '+CANVASES.length+' canvases, '+free+' Free (dashed), '+
  total.toFixed(2)+' s of table time in a '+RUN_SECONDS.toFixed(1)+' s run. Area: time in the table and what it holds. Colour: its own share of one core, 1e-5 (blue) to 1 (red). Cyan: its edges; magenta: its wires to other canvases.';
</script></body></html>
)HTML";
};

}  // namespace house_load
