// A small soap bubble: a thin water film around air. It neither lenses nor tints what lies behind
// it; most light passes through both walls. What makes it visible is the light its walls reflect:
// the thin-film reflectance (Airy, from the shared lookup table) of the local film thickness at
// the local viewing angle, under the same broad illumination as the window's membrane. The rim
// is therefore not a stroke but where the walls are seen at grazing angles; the colour follows the
// drained, slowly swirling thickness field. Detail the bubble's projected size cannot resolve is
// filtered, not removed: unresolved fringes average to their mean reflectance, sub-pixel
// highlights widen into fainter ones, and the grazing rim is averaged over the pixel it covers.
uniform sampler2D filmLut;
in vec2 pixel, centre, anchor, squash;
in vec4 params;
in vec4 filmData;
layout(location=0) out vec4 colour;
// Helpers every soap-film fragment program shares.
