// The fragment shader of a group's bud, for the page and the head: a string literal. What has not grown yet is not there;
// the tip that is growing glows.
R"GL(uniform vec3 stage; varying vec4 vInk; varying vec2 vWay; varying float vHalf,vLit;
void main(){ if(vWay.y<2.&&vWay.y>stage.x) discard; float wide=vHalf-1.6, a=(1.-smoothstep(wide-.6,wide+.7,abs(vWay.x)*vHalf))*vLit;
 float tip=stage.x<1.&&vWay.y<2.?smoothstep(stage.x-.05,stage.x,vWay.y):0.; vec3 c=mix(vInk.rgb,vec3(1.),tip*.8); a*=mix(.72,1.,tip); gl_FragColor=vec4(c*a,a); })GL"
