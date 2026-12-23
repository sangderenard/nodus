// The edge view's fragment shader, for the page and the head: a string literal.
R"GL(uniform float time; varying vec4 vLook,vBeat; varying vec2 vWay; varying float vLit,vHalf;
void main(){ float d=abs(vWay.x)*vHalf, wide=vHalf-1.6, body=1.-smoothstep(wide-.6,wide+.7,d); if(vLit<=0.) discard;
 // beat: packets a second, phase, alert, moving. A comet runs from writer to reader; more packets, closer and quicker.
 float gap=mix(150.,26.,clamp(log2(1.+vBeat.x)/12.,0.,1.)), speed=30.+22.*log2(1.+vBeat.x);
 float s=fract((vWay.y-time*speed)/gap+vBeat.y), head=pow(s,5.)*(1.-smoothstep(.9,1.,s))*1.7*vBeat.w;
 // Full or refusing: red stripes across it, standing still; between them it is its own colour, as wide and as quick as ever.
 float at=fract((vWay.y+vWay.x*vHalf)/18.), stripe=vBeat.z*smoothstep(.62,.7,at)*(1.-smoothstep(.92,1.,at));
 vec3 c=mix(vLook.rgb,vec3(.94,.18,.2),stripe);
 float a=body*(vBeat.w>0.?.3:.12)+body*head*.9*(1.-stripe)+stripe*body*.65; vec3 lightC=mix(c,vec3(1.),head*.45*(1.-stripe));
 a*=vLit; gl_FragColor=vec4(lightC*a,a); })GL"
