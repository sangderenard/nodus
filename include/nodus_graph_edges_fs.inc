// The edge view's fragment shader, for the page and the head: a string literal.
R"GL(varying vec4 vLook,vBeat; varying vec2 vWay; varying float vLit,vHalf,vGold;
void main(){ float d=abs(vWay.x)*vHalf, wide=vHalf-1.6, body=1.-smoothstep(wide-.6,wide+.7,d); if(vLit<=0.) discard;
 // beat: the gap between comets, how far they have come, alert, moving. A comet runs from writer to reader; more
 // packets, closer and quicker.
 float s=fract(vWay.y/vBeat.x-vBeat.y), head=pow(s,5.)*(1.-smoothstep(.9,1.,s))*1.7*vBeat.w;
 // Full or refusing: red stripes across it, standing still; between them it is its own colour, as wide and as quick as ever.
 float at=fract((vWay.y+vWay.x*vHalf)/18.), stripe=vBeat.z*smoothstep(.62,.7,at)*(1.-smoothstep(.92,1.,at));
 // A unit stands for a table at its end: gold bands, in the part of the beat that is never red.
 float band=vGold*smoothstep(.1,.18,at)*(1.-smoothstep(.42,.5,at));
 vec3 c=mix(mix(vLook.rgb,vec3(.94,.18,.2),stripe),vec3(1.,.77,.24),band);
 float a=body*mix(.12,.3,vBeat.w)+body*head*.9*(1.-stripe)+max(stripe,band)*body*.65; vec3 lightC=mix(c,vec3(1.),head*.45*(1.-stripe));
 a*=vLit; gl_FragColor=vec4(lightC*a,a); })GL"
