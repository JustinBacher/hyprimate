// Soap film a moving bubble left on the screen, drying as real film does. The liquid lies thickest
// along the strand's middle and in a few lenses, and thins to nothing at its ragged border.
// Evaporation removes the same depth everywhere, so the border dries first and the drying front
// walks inward; the colour at each point is thin-film interference at the thickness left there, so
// the colour bands march inward with the front. The last tens of nanometres reflect almost nothing
// (black film) and dewet: holes open in the thinnest parts. Nothing fades out as a whole.
uniform sampler2D filmLut;
in vec4 screenData0, screenData1;
flat in int screenKind;
#define film screenData0.xy
#define thickness screenData0.z
#define evaporated screenData0.w
#define halfWidth screenData1.x
#define seed screenData1.y
#define arcRange screenData1.zw
layout(location=0) out vec4 colour;
// Helpers every soap-film fragment program shares.
