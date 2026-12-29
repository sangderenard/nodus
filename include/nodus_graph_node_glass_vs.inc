// Translucent node marker, shared by F9 and the WebGL graph page.
R"GL(attribute vec2 position, local;
attribute float strength, rainbow;
uniform vec2 size;
varying vec2 q;
varying float opacity, spectrum;
void main() {
    q = local;
    opacity = strength;
    spectrum = rainbow;
    gl_Position = vec4(position.x * 2. / size.x - 1., 1. - position.y * 2. / size.y, 0., 1.);
})GL"
