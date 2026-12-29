// The edge view's fragment shader, for the page and the head: a string literal.
R"GL(varying vec4 vLook,vBeat; varying vec2 vWay; varying float vLit,vHalf,vMerge,vSsbo; uniform vec2 motion;
void main(){ float d=abs(vWay.x)*vHalf, wide=vHalf-1.6, body=1.-smoothstep(wide-.6,wide+.7,d); if(vLit<=0.) discard;
 // beat: the gap between comets, how far they have come, alert, moving. A comet runs from writer to reader; more
 // packets, closer and quicker.
 float s=fract(vWay.y/vBeat.x-vBeat.y), head=pow(s,5.)*(1.-smoothstep(.9,1.,s))*1.7*vBeat.w;
 // Full or refusing: red stripes across it, standing still; between them it is its own colour, as wide and as quick as ever.
 float at=fract((vWay.y+vWay.x*vHalf)/18.), stripe=vBeat.z*smoothstep(.62,.7,at)*(1.-smoothstep(.92,1.,at));
 // Steel on the unit, with two offset thin bands on an internal FIFO.
 // A handed-over kit keeps gold. One SSBO band shifts hue without tinting the basic FIFO.
 float thin1=smoothstep(.10,.13,at)*(1.-smoothstep(.19,.22,at));
 float thin2=smoothstep(.30,.33,at)*(1.-smoothstep(.39,.42,at));
 float band=(vSsbo>.5||vMerge>1.5&&vMerge<2.5)?max(thin1,thin2)*.72:
            step(.5,vMerge)*smoothstep(.1,.18,at)*(1.-smoothstep(.42,.5,at));
 vec3 metal=vMerge>2.5?vec3(1.,.77,.24):mix(vec3(.75,.81,.88),vec3(.48,.55,.66),thin2);
 vec3 hue=.59+.36*cos(vec3(0.,2.094395,4.188790)+motion.x+vWay.y*.065);
 metal=mix(metal,hue,vSsbo*thin2);
 vec3 c=mix(mix(vLook.rgb,vec3(.94,.18,.2),stripe),metal,band);
 float a=body*mix(.12,.3,vBeat.w)+body*head*.9*(1.-stripe)+max(stripe,band)*body*.65; vec3 lightC=mix(c,vec3(1.),head*.45*(1.-stripe));
 a*=vLit; gl_FragColor=vec4(lightC*a,a); })GL"
