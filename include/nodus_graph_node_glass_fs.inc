// Blue and yellow swirls evaluated on the sphere in 3D, without a longitude seam.
R"GL(varying vec2 q;
varying float opacity, spectrum;
uniform vec2 motion;
void main() {
    float r = length(q);
    if (r > 1.) discard;
    vec3 n = vec3(q, sqrt(max(0., 1. - r*r)));
    float ribbon = .5 + .5 * sin(dot(n, vec3(7., 5., 4.)) + 2. * sin(dot(n, vec3(-2., 5., 3.)) - motion.x));
    vec3 ink = mix(vec3(.22,.53,.92), vec3(1.,.83,.26), smoothstep(.44,.69,ribbon));
    vec3 hue = .59 + .36 * cos(vec3(0.,2.094395,4.188790) + motion.x +
                                dot(n,vec3(5.,-4.,5.)) + 1.5 * ribbon);
    ink = mix(ink,hue,spectrum);
    float alpha = (.105 + .53 * pow(r, 4.)) * (1. - smoothstep(.91, 1., r));
    alpha *= opacity;
    gl_FragColor = vec4(alpha * ink, alpha);
})GL"
