
layout(location=0) out vec4 colour;
vec4 over(vec4 a, vec4 b) { return a + b * (1.0 - a.a); }
// Helpers every soap-film fragment program shares.
