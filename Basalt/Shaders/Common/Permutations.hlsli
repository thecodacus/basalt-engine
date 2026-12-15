// Permutation define names, docs/design/06-Renderer.md section 6.3.3.
// Shaders.cfg passes the values (-D NAME={0,1,...}); the names below are the
// only constants a shader may compare them against. The complete list of axes
// lives in 06-Renderer.md section 6.3.3 and Tools/check_shader_permutations.py
// keeps the two files and the table in agreement.

// ALPHA_MODE: material alpha mode (06 section 6.3.3).
#define ALPHA_MODE_OPAQUE 0
#define ALPHA_MODE_MASK 1
#define ALPHA_MODE_BLEND 2

// UNLIT: 1 = output base colour times texture plus emissive, no lighting.
#define UNLIT_OFF 0
#define UNLIT_ON 1

// SHADOW_QUALITY: 0 = 3x3 PCF, 1 = PCSS (06 section 6.10.6).
#define SHADOW_QUALITY_LOW 0
#define SHADOW_QUALITY_HIGH 1

// TONEMAPPER (06 section 6.10.4).
#define TONEMAPPER_ACES 0
#define TONEMAPPER_AGX 1
#define TONEMAPPER_PBR_NEUTRAL 2
#define TONEMAPPER_LINEAR 3

// FXAA (06 section 6.10.8).
#define FXAA_OFF 0
#define FXAA_ON 1

// OVERLAY: 0 = depth-tested HDR lines, 1 = LDR overlay without depth.
#define OVERLAY_DEPTH_TESTED 0
#define OVERLAY_LDR 1

// MIP0: GTAO prefilter source (06 section 6.9).
#define MIP0_DOWNSAMPLE 0
#define MIP0_FROM_DEPTH 1

// KARIS: first bloom downsample uses the Karis average (06 section 6.10.7).
#define KARIS_OFF 0
#define KARIS_ON 1

// ID_PASS: editor icons (06 section 6.12.5).
#define ID_PASS_VISIBLE 0
#define ID_PASS_ICON 1