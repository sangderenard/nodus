// Original Posed Triangle Unit Test fragment and the separate capsid pass.
R"JS(const UNIT_TEST_VERTEX=`attribute vec2 position; void main(){gl_Position=vec4(position,0.,1.);}`, UNIT_TEST_FRAGMENT=`
    precision highp float;
    uniform vec2 size, center;
    uniform float scale;
    uniform mat3 turn;
    uniform sampler2D depth;
    void main() {
      vec2 screen = (vec2(gl_FragCoord.x,size.y-gl_FragCoord.y)-center)/scale;
      vec3 ray = normalize(vec3(screen,-3.4));
      vec3 eye = vec3(0.,0.,3.4);
      float b = dot(eye,ray), discriminant = b*b-dot(eye,eye)+1.055*1.055;
      if(discriminant<=0.) discard;
      vec3 n = normalize(eye + (-b-sqrt(discriminant))*ray);
      vec3 direction = vec3(dot(turn[0],n),dot(turn[1],n),dot(turn[2],n));
      float longitude=atan(direction.y,direction.x)/6.28318530718;
      float latitude=asin(clamp(direction.z,-1.,1.))/3.14159265359+.5;
      float value=texture2D(depth,vec2(longitude+.03125,latitude*.875+.0625)).r;
      float rim=pow(1.-max(0.,dot(-ray,n)),5.);
      float sheen=pow(max(0.,dot(n,normalize(vec3(-.3,-.5,1.)))),30.);
      float alpha=.025+value*.095+.27*rim+.07*sheen;
      gl_FragColor=vec4(vec3(alpha),alpha);
    }`,
      UNIT_TEST_CAPSID=`
    precision highp float;
    uniform vec2 origin;
    uniform float radius, closure;
    void main() {
      vec2 p=(gl_FragCoord.xy-origin)/radius;
      float r=length(p);
      float edge=1.-smoothstep(.998,1.004,r);
      float tint=.11*pow(smoothstep(.82,.996,r),2.);
      float rim=.78*smoothstep(.979,.995,r);
      float inside=.16*exp(-pow((r-.981)*235.,2.));
      float key=.46+.54*clamp(dot(normalize(p+vec2(.0001)),vec2(-.55,.83))*.5+.5,0.,1.);
      vec3 brown=mix(vec3(.40,.20,.115),vec3(.73,.44,.26),key);
      float alpha=closure*edge*(tint+rim+inside);
      gl_FragColor=vec4(brown*alpha,alpha);
    }`;
)JS"
