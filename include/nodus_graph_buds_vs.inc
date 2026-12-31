// The vertex shader of a group's bud, for the page and the head: a string literal. The bud is the group's own branches
// mirrored in the sphere's surface. way: the side of the strip, and when in its growth this point comes (2 and over: part of
// the small sphere around a unit, there only once it is one). stage: how far it has grown, how far it has shrunk to a
// unit, how lit it is. `mid` is the middle of the full-sized bud, `seat` where it sits once small.
R"GL(attribute vec3 p,t; attribute vec2 way; attribute vec4 ink;
uniform mat3 turn; uniform vec4 view,capsid,base; uniform vec2 size; uniform vec3 stage,mid,seat; varying vec4 vInk; varying vec2 vWay; varying float vHalf,vLit;
vec3 at(vec3 q){
 if(way.y>=2.) return q;
 // The feet stay on the host sphere as the branches stretch toward the bud.
 float flex=base.w>0.?smoothstep(1.,1.05,length(q-base.xyz)/base.w):1.;
 vec3 reduced=mix(q,seat+(q-mid)*.26,stage.y*flex);
 if(base.w>0.){
   vec3 fromBase=reduced-base.xyz;
   float distance=length(fromBase);
   if(distance>0.&&distance<base.w) reduced=base.xyz+fromBase*(base.w/distance);
 }
 return mix(reduced,capsid.xyz,capsid.w*.78*flex);
}
vec2 seen(vec3 r){ return view.xy+r.xy*view.z*3.4/(3.4-r.z); }
void main(){ vec3 r=turn*at(p); vec2 q=seen(r), d=seen(turn*at(p+t*.004))-q; float l=length(d); d=l>1e-5?d/l:vec2(1.,0.);
 vHalf=ink.a*.5*clamp(sqrt(view.w),1.,3.)*mix(1.,.6,way.y>=2.?0.:stage.y)*mix(1.,.35,capsid.w)+1.6; vInk=ink; vWay=way;
 vLit=stage.z*mix(.34,1.,smoothstep(-1.,.7,r.z))*(way.y>=2.?stage.y:1.);
 q+=vec2(-d.y,d.x)*way.x*vHalf; gl_Position=vec4(q.x/size.x*2.-1.,1.-q.y/size.y*2.,0.,1.); })GL"
