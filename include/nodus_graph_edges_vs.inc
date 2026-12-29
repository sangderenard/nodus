// The edge view's vertex shader, for the page (WebGL) and the head (house/graph_view.cpp): a string literal.
// A path goes from its last look to its new one: look0, look1 are colour and width; beat is log2(1 + packets a second),
// old and new, and how far its comets had come; flag is moving and alert, old and new. tween is how much of the change is
// done, the seconds since it began, and that share summed over them, so a comet's speed changes and its place does not.
// way: the side, how far along, and 1 where a unit stands for a table at its end. A cable inside a unit is asleep, drawn in
// toward the middle of its sphere (rest.xyz) and dim: 2 already, 3 on its way (rest.w), 4 on its way back out.
// 5 is a handed-over kit. Add 6 for a FIFO carried inside its fused unit and 12 for SSBO-backed storage.
// Its speed levels off, under 8 gaps a second: past half a gap a frame it would seem to run backwards.
R"GL(attribute vec3 p,t,beat; attribute vec3 way; attribute vec4 look0,look1,flag; attribute float lit;
uniform mat3 turn; uniform vec4 view; uniform vec2 size; uniform vec3 tween; uniform vec4 rest; varying vec4 vLook,vBeat; varying vec2 vWay; varying float vLit,vHalf,vMerge,vSsbo;
vec2 seen(vec3 r){ return view.xy+r.xy*view.z*3.4/(3.4-r.z); }
float gapOf(float x){ return mix(150.,26.,clamp(x/12.,0.,1.)); }
float rate(float x){ float r=(30.+22.*x)/gapOf(x); return r/(1.+r/8.); }
void main(){ vSsbo=step(11.5,way.z); float marks=way.z-12.*vSsbo;
 float consumed=step(5.5,marks), state=marks-6.*consumed;
 float deep=state<1.5||state>4.5?0.:state<2.5?1.:state<3.5?rest.w:1.-rest.w; vec3 P=mix(p,rest.xyz,deep*.26), r=turn*P; vec4 look=mix(look0,look1,tween.x); vec2 q=seen(r), d=seen(turn*(P+t*.004))-q; float l=length(d); d=l>1e-5?d/l:vec2(1.,0.);
 float wide=look.a*.5*clamp(sqrt(view.w),1.,3.); vHalf=wide+1.6; vLook=look; vMerge=consumed>.5?2.:state>4.5?3.:state<1.5?state:0.;
 vBeat=vec4(gapOf(mix(beat.x,beat.y,tween.x)),fract(beat.z+rate(beat.x)*(tween.y-tween.z)+rate(beat.y)*tween.z),mix(flag.z,flag.w,tween.x),mix(flag.x,flag.y,tween.x));
 vWay=vec2(way.x,way.y*view.z);
 vLit=lit*mix(1.,.5,deep)*mix(.28,1.,smoothstep(-1.,.7,r.z)); q+=vec2(-d.y,d.x)*way.x*vHalf; gl_Position=vec4(q.x/size.x*2.-1.,1.-q.y/size.y*2.,0.,1.); })GL"
