// The fragment shader of a group's bud, for the page and the head: a string literal. What has not grown yet is not there;
// the tip that is growing glows. flow: where the bright heads of what goes out along it and comes back stand (0 to 1 each),
// and whether anything goes each way. Past 2 a strip is there once the bud is a unit; a tendril, between 2 and 3, as far as that has gone.
R"GL(uniform vec3 stage; uniform vec4 flow; varying vec4 vInk; varying vec2 vWay; varying float vHalf,vLit;
float head(float f){ f*=f; return f*f*f; }
void main(){ if(vWay.y<2.&&vWay.y>stage.x) discard; if(vWay.y>2.01&&vWay.y-2.>stage.y) discard; float wide=vHalf-1.6, edge=1.-smoothstep(wide-.6,wide+.7,abs(vWay.x)*vHalf), a=edge*vLit;
 float tip=stage.x<1.&&vWay.y<2.?smoothstep(stage.x-.05,stage.x,vWay.y):0.; vec3 c=mix(vInk.rgb,vec3(1.),tip*.8); a*=mix(.72,1.,tip);
 if(vWay.y<2.&&vWay.y>.5){ float m=max(flow.z*head(fract(vWay.y*11.-flow.x)),flow.w*head(fract(-vWay.y*11.-flow.y))); c=mix(c,vec3(1.),m*.9); a=max(a,edge*m*max(vLit,.45)); }
 gl_FragColor=vec4(c*a,a); })GL"
