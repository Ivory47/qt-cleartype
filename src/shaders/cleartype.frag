// ClearType text: the glyph's coverage per subpixel
// corrected as DirectWrite does before blending (enhanced contrast, then the gamma
// correction), so the text has the weight Windows' own text has; in the monitor's subpixel
// order, and mixed with greyscale's correction by the monitor's ClearType level. The maths is
// `blend.rs`, which computes the per-colour values and tests the same steps; keep the
// two in step. The blend itself stays Qt's (text colour as the blend constant, one minus
// source): this writes the corrected coverage per channel. Compiled by build.rs (qsb).
#version 440

layout(location = 0) in vec2 sampleCoord;
layout(location = 0) out vec4 fragColor;

layout(binding = 1) uniform sampler2D _qt_texture;

layout(std140, binding = 0) uniform buf {
    mat4 modelViewMatrix;
    mat4 projectionMatrix;
    vec2 textureScale;
    float dpr;
    // the text colour, premultiplied; its alpha (times the opacity) scales the coverage
    vec4 color;
    // blend.rs `TextBlend`: per channel, the gamma correction's slope (xyz) and offset (xyz);
    // offset.w is the enhanced contrast for this colour
    vec4 slope;
    vec4 offset;
    // x: ClearType level (1 colour, 0 grey); y: 1 when red and blue trade places
    vec4 tune;
    // greyscale's correction: x contrast, y slope, z offset
    vec4 grey;
};

// DirectWrite's correction: contrast k, then the gamma correction
vec3 correct(vec3 a, float k, vec3 slope, vec3 offset)
{
    a = a * (k + 1.0) / (a * k + 1.0);
    return a + a * (1.0 - a) * (slope * a + offset);
}

void main()
{
    vec3 a = texture(_qt_texture, sampleCoord).rgb;
    if (tune.y > 0.5)
        a = a.bgr;
    vec3 colour = correct(a, offset.w, slope.xyz, offset.xyz);
    vec3 avg = vec3((a.r + a.g + a.b) / 3.0);
    vec3 mono = correct(avg, grey.x, vec3(grey.y), vec3(grey.z));
    a = clamp(mix(mono, colour, tune.x), 0.0, 1.0);
    fragColor = vec4(a, (a.r + a.g + a.b) / 3.0) * color.a;
}
