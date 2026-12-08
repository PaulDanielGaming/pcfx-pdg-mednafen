#ifndef __MDFN_DRIVERS_SHADER_H
#define __MDFN_DRIVERS_SHADER_H

#include <map>
#include <string>

enum ShaderType
{
	SHADER_NONE = 0,
	SHADER_SCALE2X,
	SHADER_SABR,
        SHADER_AUTOIP,
	SHADER_AUTOIPSHARPER,
	SHADER_IPSHARPER,
        SHADER_IPXNOTY,
        SHADER_IPXNOTYSHARPER,
        SHADER_IPYNOTX,
        SHADER_IPYNOTXSHARPER,

	SHADER_GOAT,

	SHADER_RAVU,

	// CRT presets (shader_crt.inc), in the order of CRT_Presets[].
	SHADER_CRT_GUEST_NTSC,
	SHADER_CRT_GUEST,
	SHADER_CRT_GUEST_HD,
	SHADER_CRT_EASYMODE,
	SHADER_CRT_BEANS,
};

static INLINE bool ShaderIsCRT(ShaderType t) { return t >= SHADER_CRT_GUEST_NTSC && t <= SHADER_CRT_BEANS; }

struct ShaderParams
{
	float goat_hdiv;
	float goat_vdiv;
	float goat_tp;
	enum
	{
	 GOAT_MASKPAT_BORG = 0,
	 GOAT_MASKPAT_GOATRON,
	 GOAT_MASKPAT_GOATRONPRIME,
	 GOAT_MASKPAT_SLENDERMAN,
	};
	unsigned goat_pat;
	bool goat_slen;
	bool goat_fprog;

	// Parameter overrides for the selected CRT preset, "name=value" pairs separated by spaces or
	// commas (the *.shader.crt_*.params settings).  Empty keeps the preset's own values.
	std::string crt_params;
};

// Setting-name stems of the CRT presets, in ShaderType order from SHADER_CRT_GUEST_NTSC.
static const char* const CRT_PresetNames[] = { "crt_guest_ntsc", "crt_guest", "crt_guest_hd", "crt_easymode", "crt_beans" };

// Each preset's parameters with the build's calibrated defaults (built-in menu).
unsigned CRT_PresetParamCount(unsigned which);
const char* CRT_PresetParamName(unsigned which, unsigned index);
float CRT_PresetParamDefault(unsigned which, unsigned index);

class OpenGL_Blitter;
class CRT_Chain;
class OpenGL_Blitter_Shader
{
 public:

 OpenGL_Blitter_Shader(OpenGL_Blitter *in_oblt, ShaderType pixshader, const ShaderParams& in_params);
 ~OpenGL_Blitter_Shader();

 void ShaderBegin(const int gl_screen_w, const int gl_screen_h, const MDFN_Rect *rect, const MDFN_Rect *dest_rect, int tw, int th, int orig_tw, int orig_th, unsigned rotated);
 void ShaderEnd(void);
 bool ShaderNeedsBTIP(void);
 bool ShaderNeedsProperIlace(void);

 // Shaders that render intermediate passes off screen before the final draw (RAVU).
 bool IsMultiPass(void) const { return OurType == SHADER_RAVU; }
 // Called after the frame is uploaded to src_tex.  Runs the off-screen passes, then leaves the
 // result bound on texture unit 0 with the final program active, and returns the result's used
 // and allocated sizes for the final quad's texture coordinates.
 void RunPrePasses(GLuint src_tex, unsigned w, unsigned h, unsigned tw, unsigned th, unsigned* out_w, unsigned* out_h, unsigned* out_tw, unsigned* out_th);

 // CRT presets run their whole pass chain, including the draw into dest_rect, from RunCRT().
 bool IsCRT(void) const { return ShaderIsCRT(OurType); }
 void RunCRT(GLuint src_tex, unsigned w, unsigned h, unsigned tw, unsigned th, const MDFN_Rect* dest_rect);

 private:

 struct CompiledShader
 {
  GLhandleARB v, f, p;
  bool v_valid, f_valid, p_valid;
 };

 enum { CSP_COUNT = 8 };

 void Cleanup(void);
 void SLP(GLhandleARB moe);
 void CompileShader(CompiledShader &s, const char *vertex_prog, const char *frag_prog);

 ShaderType OurType;
 CompiledShader CSP[CSP_COUNT];
 OpenGL_Blitter* const oblt;

 const ShaderParams params;

 void UpdateGoatMask(const unsigned rotated);
 unsigned GoatMaskLastRot;

 // RAVU state.  CSP[0..2] are the three in-between passes, CSP[3] interleaves them into the
 // 2x picture and CSP[4] scales the 2x picture to the window.
 enum { RAVU_INT11 = 0, RAVU_INT10, RAVU_INT01, RAVU_2X, RAVU_TEX_COUNT };
 GLuint RAVU_FBO;
 GLuint RAVU_Tex[RAVU_TEX_COUNT];
 GLuint RAVU_LutTexID;
 unsigned RAVU_IntTW, RAVU_IntTH;	// allocated (power-of-2) size of the in-between textures
 unsigned RAVU_OutTW, RAVU_OutTH;	// allocated (power-of-2) size of the 2x texture
 void RAVU_Init(void);
 void RAVU_Cleanup(void);
 void RAVU_DrawTarget(GLuint target_tex, unsigned w, unsigned h);

 CRT_Chain* CRT;
};

#endif
