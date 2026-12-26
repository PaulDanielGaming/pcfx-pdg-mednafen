// CRT shaders made for a 4K display: one beam and phosphor model with three sets of values
// (a TV with a slot mask, a TV with an aperture grille, a studio monitor).  They run through
// CRT_Chain (shader_crt.inc) like the presets in shader_crt_data.inc, but are plain GLSL 1.30
// written for this build, not generated.
//
//  Pass 0, "Lines" (picture width x console lines): the video signal.  Each console pixel is a
//    step smoothed by a Gaussian, the bandwidth of the connection, set as a 10-90% edge in
//    pixels of a 256-pixel line; then decoded to linear light.
//  Passes 1 and 2, "GlowH" and "Glow": the light scattered in the glass, a wide blur.
//  Pass 3: the electron beam and the phosphors.  Each line is a Gaussian spot that widens with
//    the signal, integrated over the height of each screen row, for red, green and blue on
//    their own.  The mask lights a screen subpixel only where it lies in a phosphor stripe of
//    its own colour: at 4 screen pixels to a triad that is R, RG, GB, B, evenly spaced stripes
//    on a panel with RGB subpixels.
//
// Light is kept by construction.  The beam spreads a line's light without changing its sum, and
// the mask scales the lit stripes up by as much as it takes from the dark ones; where a stripe
// is already at the panel's full brightness, the dark ones fill in instead.

enum { CRT4K_BLOB = 0x8000 };	// blob indices from here on are CRT4K_Text entries

// Calibrated values that differ between a picture smaller than 4K and one of 4K size, each with
// the preset's scanlines on and off.  At 4K the Guest presets change from two-colour stripes to
// red, green and blue ones four screen pixels to a triad (their mask 11), with brightness and
// gamma fitted again to the same flat colours, and CRT Beans takes the same 720 triads.
enum { CRT_4K_WIDTH = 2160 };	// picture width from which the 4K values are used

struct CRT_SizeValue
{
 const char* preset;
 const char* param;
 double on, off, on4k, off4k;

 double Get(bool is4k, bool scan_off) const { return is4k ? (scan_off ? off4k : on4k) : (scan_off ? off : on); }
};

static const CRT_SizeValue CRT_SizeValues[] =
{
 { "crt_guest_ntsc", "brightboost", 0.82, 0.775, 1.178, 1.137 },
 { "crt_guest_ntsc", "brightboost1", 1.74, 1.268, 2.308, 1.675 },
 { "crt_guest_ntsc", "shadowMask", 0, 0, 11, 11 },
 { "crt_guest_ntsc", "maskstr", 0.3, 0.3, 0.5, 0.5 },
 { "crt_guest_ntsc", "mcut", 1.1, 1.1, 0.9, 0.9 },
 { "crt_guest_ntsc", "gamma_out", 2.35, 2.106, 2.357, 2.114 },
 { "crt_guest", "brightboost", 1.07, 0.732, 1.211, 0.684 },
 { "crt_guest", "brightboost1", 1.88, 1.285, 2.619, 1.778 },
 { "crt_guest", "shadowMask", 0, 0, 11, 11 },
 { "crt_guest", "maskstr", 0.3, 0.3, 0.5, 0.5 },
 { "crt_guest", "mcut", 1.1, 1.1, 0.9, 0.9 },
 { "crt_guest", "gamma_out", 2.72, 2.528, 2.836, 2.869 },
 { "crt_guest_hd", "brightboost", 0.84, 0.785, 1.014, 1.05 },
 { "crt_guest_hd", "brightboost1", 1.57, 1.203, 2.125, 1.555 },
 { "crt_guest_hd", "shadowMask", 0, 0, 11, 11 },
 { "crt_guest_hd", "maskstr", 0.3, 0.3, 0.5, 0.5 },
 { "crt_guest_hd", "mcut", 1.1, 1.1, 0.9, 0.9 },
 { "crt_guest_hd", "gamma_out", 2.1, 1.894, 2.131, 1.959 },
 { "crt_beans", "DynamicMaskTriads", 550, 550, 720, 720 },
};

// The picture last drawn used the 4K values (it was of that size, with the mask on); true before
// the first one.
static std::atomic<bool> CRT_Picture4K(true);

static const CRT_SizeValue* CRT_FindSizeValue(const char* preset, const char* param)
{
 for(auto const& sv : CRT_SizeValues)
  if(!strcmp(sv.preset, preset) && !strcmp(sv.param, param))
   return &sv;

 return nullptr;
}

// The scanline switch saves the values it sets.  One saved at the other picture size becomes
// this size's; a value set by hand is kept, and so is a parameter with one value for both
// states of the switch, which is only ever saved by hand.
static double CRT_ConvertForSize(const char* preset, const char* param, double v, bool is4k)
{
 const CRT_SizeValue* sv = CRT_FindSizeValue(preset, param);

 if(sv && sv->on != sv->off)
 {
  for(bool scan_off : { false, true })
   if(fabs(v - sv->Get(!is4k, scan_off)) < 1e-6)
    return sv->Get(is4k, scan_off);
 }

 return v;
}

static const char* const CRT4K_VS = "#version 130\n\
struct LIBRA_UBO_VERTEX { mat4 MVP; };\n\
uniform LIBRA_UBO_VERTEX LIBRA_UBO_VERTEX_INSTANCE;\n\
in vec4 Position;\n\
in vec2 TexCoord;\n\
out vec2 tc;\n\
void main()\n\
{\n\
 gl_Position = LIBRA_UBO_VERTEX_INSTANCE.MVP * Position;\n\
 tc = TexCoord;\n\
}\n";

#define CRT4K_COMMON "#version 130\n\
in vec2 tc;\n\
out vec4 FragColor;\n\
vec3 ToLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }\n\
vec3 ToSRGB(vec3 l) { return mix(l * 12.92, 1.055 * pow(max(l, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), l)); }\n\
// Integral of a unit Gaussian from the centre to x standard deviations, within 0.0002.\n\
float Phi(float x) { float t = 0.5 * x * x; return 0.5 * sign(x) * sqrt(1.0 - exp(-t * (1.273240 + 0.147 * t) / (1.0 + 0.147 * t))); }\n\
vec3 Phi(vec3 x) { vec3 t = 0.5 * x * x; return 0.5 * sign(x) * sqrt(1.0 - exp(-t * (1.273240 + 0.147 * t) / (1.0 + 0.147 * t))); }\n"

static const char* const CRT4K_Lines = CRT4K_COMMON "\
struct LIBRA_UBO_FRAGMENT { vec4 SourceSize; float EDGE; };\n\
uniform LIBRA_UBO_FRAGMENT LIBRA_UBO_FRAGMENT_INSTANCE;\n\
#define P LIBRA_UBO_FRAGMENT_INSTANCE\n\
uniform sampler2D LIBRA_TEXTURE_Source;\n\
void main()\n\
{\n\
 // 2.563 standard deviations from 10% to 90%.\n\
 float s = max(P.EDGE, 0.05) / 2.563 * P.SourceSize.x / 256.0;\n\
 float x = tc.x * P.SourceSize.x;\n\
 int c = int(floor(x)), n = int(min(ceil(3.0 * s), 12.0)), h = int(P.SourceSize.x) - 1;\n\
 int y = int(tc.y * P.SourceSize.y);\n\
 vec4 sum = vec4(0.0);\n\
 float lo = Phi((float(c - n) - x) / s);\n\
 for(int i = -n; i <= n; i++)\n\
 {\n\
  float hi = Phi((float(c + i + 1) - x) / s);\n\
  sum += vec4(texelFetch(LIBRA_TEXTURE_Source, ivec2(clamp(c + i, 0, h), y), 0).rgb, 1.0) * (hi - lo);\n\
  lo = hi;\n\
 }\n\
 FragColor = vec4(ToLinear(sum.rgb / sum.a), 1.0);\n\
}\n";

static const char* const CRT4K_GlowH = CRT4K_COMMON "\
struct LIBRA_UBO_FRAGMENT { vec4 OutputSize; float GLOW_SIZE; };\n\
uniform LIBRA_UBO_FRAGMENT LIBRA_UBO_FRAGMENT_INSTANCE;\n\
#define P LIBRA_UBO_FRAGMENT_INSTANCE\n\
uniform sampler2D LIBRA_TEXTURE_Lines;\n\
void main()\n\
{\n\
 float s = max(P.GLOW_SIZE, 0.1) * P.OutputSize.x / 320.0;\n\
 vec4 sum = vec4(0.0);\n\
 for(int i = -12; i <= 12; i++)\n\
 {\n\
  float d = float(i) * s * 0.25;\n\
  sum += vec4(texture(LIBRA_TEXTURE_Lines, vec2(tc.x + d * P.OutputSize.z, tc.y)).rgb, 1.0) * exp(-0.5 * d * d / (s * s));\n\
 }\n\
 FragColor = vec4(sum.rgb / sum.a, 1.0);\n\
}\n";

static const char* const CRT4K_GlowV = CRT4K_COMMON "\
struct LIBRA_UBO_FRAGMENT { vec4 SourceSize; float GLOW_SIZE; };\n\
uniform LIBRA_UBO_FRAGMENT LIBRA_UBO_FRAGMENT_INSTANCE;\n\
#define P LIBRA_UBO_FRAGMENT_INSTANCE\n\
uniform sampler2D LIBRA_TEXTURE_Source;\n\
void main()\n\
{\n\
 float s = max(P.GLOW_SIZE, 0.1) * P.SourceSize.y / 240.0;\n\
 vec4 sum = vec4(0.0);\n\
 for(int i = -12; i <= 12; i++)\n\
 {\n\
  float d = float(i) * s * 0.25;\n\
  sum += vec4(texture(LIBRA_TEXTURE_Source, vec2(tc.x, tc.y + d * P.SourceSize.w)).rgb, 1.0) * exp(-0.5 * d * d / (s * s));\n\
 }\n\
 FragColor = vec4(sum.rgb / sum.a, 1.0);\n\
}\n";

static const char* const CRT4K_Screen = CRT4K_COMMON "\
struct LIBRA_UBO_FRAGMENT { vec4 OutputSize; vec4 OriginalSize; float BRIGHTNESS; float SCANLINES; float BEAM_DARK; float BEAM_BRIGHT; float MASK_TYPE; float MASK_STRENGTH; float TRIADS; float SLOT_STRENGTH; float LAYOUT; float GLOW; };\n\
uniform LIBRA_UBO_FRAGMENT LIBRA_UBO_FRAGMENT_INSTANCE;\n\
#define P LIBRA_UBO_FRAGMENT_INSTANCE\n\
uniform sampler2D LIBRA_TEXTURE_Lines;\n\
uniform sampler2D LIBRA_TEXTURE_Glow;\n\
vec3 Beam(int x, float y, float rowh, int lines)\n\
{\n\
 vec3 sum = vec3(0.0);\n\
 int c = int(floor(y));\n\
 for(int i = -2; i <= 2; i++)\n\
 {\n\
  vec3 v = texelFetch(LIBRA_TEXTURE_Lines, ivec2(x, clamp(c + i, 0, lines - 1)), 0).rgb;\n\
  float d = float(c + i) + 0.5 - y;\n\
  if(P.SCANLINES < 0.5)\n\
   sum += v * (Phi((d + 0.5) / 0.332) - Phi((d - 0.5) / 0.332));\n\
  else\n\
  {\n\
   vec3 s = mix(vec3(P.BEAM_DARK), vec3(P.BEAM_BRIGHT), clamp(v, 0.0, 1.0));\n\
   sum += v * (Phi((d + 0.5 * rowh) / s) - Phi((d - 0.5 * rowh) / s)) / rowh;\n\
  }\n\
 }\n\
 return sum;\n\
}\n\
void main()\n\
{\n\
 vec2 px = floor(tc * P.OutputSize.xy);\n\
 float rows = P.OutputSize.y * P.OriginalSize.w;\n\
 vec3 v = Beam(int(px.x), (px.y + 0.5) / rows, 1.0 / rows, int(P.OriginalSize.y)) * P.BRIGHTNESS;\n\
 v = min(v, vec3(1.0));\n\
 if(P.MASK_TYPE > 0.5)\n\
 {\n\
  float pitch = max(3.0, floor(P.OutputSize.x / P.TRIADS + 0.5));\n\
  float triad = floor(px.x / pitch), at = px.x - triad * pitch;\n\
  vec3 sub = (P.LAYOUT < 0.5) ? vec3(0.5, 1.5, 2.5) : vec3(2.5, 1.5, 0.5);\n\
  vec3 pos = (vec3(at) + sub / 3.0) / pitch * 3.0;	// 0 to 3 across the triad\n\
  vec3 lit = step(vec3(0.0, 1.0, 2.0), pos) * step(pos, vec3(1.0, 2.0, 3.0));\n\
  // The lit share of each colour, counted over the triad.\n\
  vec3 share = vec3(0.0);\n\
  for(float i = 0.0; i < pitch; i += 1.0)\n\
  {\n\
   vec3 q = (vec3(i) + sub / 3.0) / pitch * 3.0;\n\
   share += step(vec3(0.0, 1.0, 2.0), q) * step(q, vec3(1.0, 2.0, 3.0));\n\
  }\n\
  share /= pitch;\n\
  if(P.MASK_TYPE > 1.5)\n\
  {\n\
   // Slot mask: one bridge to a slot, slots one line apart, every other triad half a slot down.\n\
   float per = max(4.0, floor(rows + 0.5)), bar = max(1.0, floor(per / 6.0 + 0.5));\n\
   float r = mod(px.y + mod(triad, 2.0) * floor(per * 0.5), per);\n\
   float open = (r < bar) ? 1.0 - P.SLOT_STRENGTH : 1.0;\n\
   lit *= open;\n\
   share *= 1.0 - P.SLOT_STRENGTH * bar / per;\n\
  }\n\
  vec3 full = mix(v * lit / share, mix(lit, vec3(1.0), (v - share) / (1.0 - share)), step(share, v));\n\
  v = mix(v, full, P.MASK_STRENGTH);\n\
 }\n\
 v = mix(v, texture(LIBRA_TEXTURE_Glow, tc).rgb * P.BRIGHTNESS, P.GLOW);\n\
 FragColor = vec4(ToSRGB(clamp(v, 0.0, 1.0)), 1.0);\n\
}\n";

static const char* const CRT4K_Text[] = { CRT4K_VS, CRT4K_Lines, CRT4K_GlowH, CRT4K_GlowV, CRT4K_Screen };

static const CRT_PassDesc CRT4K_Passes[4] =
{
 { CRT4K_BLOB + 0, CRT4K_BLOB + 1, "Lines", 1, CRT_WRAP_EDGE, 0, CRT_FMT_RGBA16F, 0, CRT_SCALE_VIEWPORT, 1.0f, CRT_SCALE_SOURCE, 1.0f },
 { CRT4K_BLOB + 0, CRT4K_BLOB + 2, "GlowH", 1, CRT_WRAP_EDGE, 0, CRT_FMT_RGBA16F, 0, CRT_SCALE_ABSOLUTE, 320.0f, CRT_SCALE_SOURCE, 1.0f },
 { CRT4K_BLOB + 0, CRT4K_BLOB + 3, "Glow", 1, CRT_WRAP_EDGE, 0, CRT_FMT_RGBA16F, 0, CRT_SCALE_SOURCE, 1.0f, CRT_SCALE_SOURCE, 1.0f },
 { CRT4K_BLOB + 0, CRT4K_BLOB + 4, "", 0, CRT_WRAP_EDGE, 0, CRT_FMT_RGBA8, 0, CRT_SCALE_VIEWPORT, 1.0f, CRT_SCALE_VIEWPORT, 1.0f },
};

#define CRT4K_PARAMS(n, bright, edge, dark, wide, mask, mstr, triads, slot, glow, gsize) \
static const CRT_ParamDesc n[] = \
{ \
 { "SCANLINES", 1.0f }, { "BRIGHTNESS", bright }, { "EDGE", edge }, { "BEAM_DARK", dark }, { "BEAM_BRIGHT", wide }, \
 { "MASK_TYPE", mask }, { "MASK_STRENGTH", mstr }, { "TRIADS", triads }, { "SLOT_STRENGTH", slot }, { "LAYOUT", 0.0f }, \
 { "GLOW", glow }, { "GLOW_SIZE", gsize }, \
};

CRT4K_PARAMS(CRT4K_ParamsTV,      0.95f, 0.85f, 0.22f, 0.42f, 2.0f, 0.80f, 720.0f, 0.6f, 0.06f, 4.0f)
CRT4K_PARAMS(CRT4K_ParamsGrille,  0.95f, 0.85f, 0.21f, 0.41f, 1.0f, 0.80f, 720.0f, 0.6f, 0.05f, 4.0f)
CRT4K_PARAMS(CRT4K_ParamsMonitor, 0.95f, 0.60f, 0.16f, 0.38f, 1.0f, 0.75f, 960.0f, 0.6f, 0.03f, 3.0f)
#undef CRT4K_PARAMS

static const CRT_PresetDesc CRT4K_Presets[3] =
{
 { "crt_4k_tv", CRT4K_Passes, 4, CRT4K_ParamsTV, 12, nullptr, 0 },
 { "crt_4k_grille", CRT4K_Passes, 4, CRT4K_ParamsGrille, 12, nullptr, 0 },
 { "crt_4k_monitor", CRT4K_Passes, 4, CRT4K_ParamsMonitor, 12, nullptr, 0 },
};
