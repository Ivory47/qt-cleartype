// Glyph vertices: Qt Quick's textmask.vert (Qt 6.12, GPL-3.0 among its
// licences) with the uniform block of cleartype.frag, which Qt's own text fragment shaders
// share the start of. Compiled by build.rs (qsb).
//
// Qt rounds each corner of a glyph's quad to the pixel grid on its own. At 150 % a glyph often
// sits exactly half a pixel off the grid, and a rounding error of a millionth then sends one
// corner down and the other up: the quad comes out a pixel wider or taller than the glyph's
// image, which (sampled per pixel) doubles one column or row of it (a bent diagonal, a heavy
// stroke). So the glyph's top left corner is rounded once, and the quad keeps the image's
// size in device pixels.
#version 440

// the quad's corner (node coordinates; the renderer may move it by the node's translation)
layout(location = 0) in vec4 vCoord;
layout(location = 1) in vec2 tCoord;
// that corner's offset from the glyph's top left corner (node coordinates)
layout(location = 2) in vec2 corner;

layout(location = 0) out vec2 sampleCoord;

// the same block as cleartype.frag's (material.cpp fills it); Qt's text fragment shaders read
// only its start, which is theirs
layout(std140, binding = 0) uniform buf {
    mat4 modelViewMatrix;
    mat4 projectionMatrix;
    vec2 textureScale;
    float dpr;
    vec4 color;
    vec4 slope;
    vec4 offset;
    vec4 tune;
    vec4 grey;
};

// far above float error at any window size, far below the gaps between layout's fractions
const float ROUNDING_BIAS = 1.0 / 64.0;

void main()
{
    sampleCoord = tCoord * textureScale;
    vec4 origin = modelViewMatrix * (vCoord - vec4(corner, 0.0, 0.0));
    // `origin` carries float error (the renderer moves merged vertices, `- corner` isn't
    // exact): a corner exactly half a pixel off, as at 150 %, must round the same way for
    // every vertex, so the threshold sits a little below the half. Layout puts things on
    // fractions like 0, 1/4, 1/3, 1/2 of a device pixel: none falls between the two.
    vec2 snapped = floor(origin.xy * dpr + 0.5 + ROUNDING_BIAS) + (mat2(modelViewMatrix) * corner) * dpr;
    gl_Position = projectionMatrix * vec4(snapped / dpr, origin.z, origin.w);
}
