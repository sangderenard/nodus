// The edge view's vertex shader, for the page (WebGL) and the head (house/graph_view.cpp): a string literal.
R"GL(attribute vec3 p,t; attribute vec2 way; attribute vec4 look,beat; attribute float lit;
uniform mat3 turn; uniform vec4 view; uniform vec2 size; varying vec4 vLook,vBeat; varying vec2 vWay; varying float vLit,vHalf;
vec2 seen(vec3 r){ return view.xy+r.xy*view.z*3.4/(3.4-r.z); }
void main(){ vec3 r=turn*p; vec2 q=seen(r), d=seen(turn*(p+t*.004))-q; float l=length(d); d=l>1e-5?d/l:vec2(1.,0.);
 float wide=look.a*.5*clamp(sqrt(view.w),1.,3.); vHalf=wide+1.6; vLook=look; vBeat=beat; vWay=vec2(way.x,way.y*view.z);
 vLit=lit*mix(.28,1.,smoothstep(-1.,.7,r.z)); q+=vec2(-d.y,d.x)*way.x*vHalf; gl_Position=vec4(q.x/size.x*2.-1.,1.-q.y/size.y*2.,0.,1.); })GL"
